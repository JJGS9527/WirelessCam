//! Network side of the phone protocol (docs/protocol.md): frames, discovery, the control
//! connection with hello/welcome and ping/pong.

use std::io::{self, Read, Write};
use std::net::{IpAddr, Ipv4Addr, SocketAddr, TcpStream, UdpSocket};
use std::time::{Duration, Instant};

use serde_json::{Value, json};

mod bonjour;

pub const CONTROL_PORT: u16 = 47801;
pub const HTTP_PORT: u16 = 47802;
pub const DISCOVERY_PORT: u16 = 47803;
pub const FRAME_JSON: u8 = 1;
pub const FRAME_VIDEO: u8 = 2;
const MAX_FRAME: usize = 16 * 1024 * 1024;

pub fn write_frame(w: &mut impl Write, kind: u8, payload: &[u8]) -> io::Result<()> {
    let mut buf = Vec::with_capacity(5 + payload.len());
    buf.extend_from_slice(&((payload.len() + 1) as u32).to_be_bytes());
    buf.push(kind);
    buf.extend_from_slice(payload);
    w.write_all(&buf)
}

pub fn read_frame(r: &mut impl Read) -> io::Result<(u8, Vec<u8>)> {
    let mut head = [0u8; 5];
    r.read_exact(&mut head)?;
    let len = u32::from_be_bytes([head[0], head[1], head[2], head[3]]) as usize;
    if len < 1 || len > MAX_FRAME {
        return Err(io::Error::new(io::ErrorKind::InvalidData, format!("bad frame length {len}")));
    }
    let mut payload = vec![0u8; len - 1];
    r.read_exact(&mut payload)?;
    Ok((head[4], payload))
}

/// A video frame payload: flags, presentation time (phone BOOTTIME, µs) and H.264 data.
pub fn parse_video(payload: &[u8]) -> Option<(u8, i64, &[u8])> {
    if payload.len() < 9 {
        return None;
    }
    let pts = i64::from_be_bytes(payload[1..9].try_into().ok()?);
    Some((payload[0], pts, &payload[9..]))
}

// ---------------------------------------------------------------------------------------------
// Discovery

#[derive(Clone, Debug, PartialEq)]
pub struct Found {
    pub ip: String,
    pub name: String,
    pub hint: String,
    pub control_port: u16,
    pub version: String,
}

/// Public, installation-specific routing key. It is not authentication.
pub fn pairing_hint(name: &str, value: &Value) -> String {
    if let Some(id) = value["pairingHint"].as_str().filter(|s| s.len() == 12 && s.bytes().all(|b| b.is_ascii_hexdigit())) {
        return format!("android:{}", id.to_ascii_lowercase());
    }
    // iOS already publishes a generated name via Bonjour and UDP.
    if name.strip_prefix("iPhone-").is_some_and(|s| s.len() == 6 && s.bytes().all(|b| b.is_ascii_hexdigit())) {
        return name.to_owned();
    }
    String::new()
}

/// Parses a discovery reply. None if it is not from the wireless camera app.
pub fn parse_reply(data: &[u8], from: IpAddr) -> Option<Found> {
    let v: Value = serde_json::from_slice(data).ok()?;
    if v["service"].as_str()? != "wirelesscam" {
        return None;
    }
    let name = v["name"].as_str().unwrap_or_default();
    Some(Found {
        ip: from.to_string(),
        name: name.to_owned(),
        hint: pairing_hint(name, &v),
        control_port: v["controlPort"].as_u64().and_then(|p| u16::try_from(p).ok()).unwrap_or(CONTROL_PORT),
        version: v["version"].as_str().unwrap_or_default().to_string(),
    })
}

/// Directed broadcast address of every IPv4 network the PC is on (for 192.0.2.32/24 that is
/// 192.0.2.255). Sending there leaves through that network's adapter even when a VPN or
/// proxy adapter owns the default route, which is where 255.255.255.255 would go.
pub fn broadcast_addresses() -> Vec<Ipv4Addr> {
    let mut addresses: Vec<_> = ipv4_interfaces().into_iter().map(|(_, broadcast)| broadcast).collect();
    addresses.sort();
    addresses.dedup();
    addresses
}

// Keep the interface address alongside the directed broadcast address. Windows
// otherwise sends the Bonjour question only on the default route (often a VPN).
fn ipv4_interfaces() -> Vec<(Ipv4Addr, Ipv4Addr)> {
    use windows::Win32::Foundation::ERROR_BUFFER_OVERFLOW;
    use windows::Win32::NetworkManagement::IpHelper::{
        GAA_FLAG_SKIP_ANYCAST, GAA_FLAG_SKIP_DNS_SERVER, GAA_FLAG_SKIP_MULTICAST, GET_ADAPTERS_ADDRESSES_FLAGS,
        GetAdaptersAddresses, IF_TYPE_SOFTWARE_LOOPBACK, IP_ADAPTER_ADDRESSES_LH,
    };
    use windows::Win32::NetworkManagement::Ndis::IfOperStatusUp;
    use windows::Win32::Networking::WinSock::{AF_INET, SOCKADDR_IN};

    let flags = GET_ADAPTERS_ADDRESSES_FLAGS(GAA_FLAG_SKIP_ANYCAST.0 | GAA_FLAG_SKIP_MULTICAST.0 | GAA_FLAG_SKIP_DNS_SERVER.0);
    let mut size: u32 = 32 * 1024;
    let mut buf: Vec<u64> = Vec::new();
    for _ in 0..4 {
        buf = vec![0u64; (size as usize).div_ceil(8)];
        // SAFETY: buf is at least `size` bytes, 8-byte aligned.
        let ret = unsafe {
            GetAdaptersAddresses(AF_INET.0 as u32, flags, None, Some(buf.as_mut_ptr() as *mut IP_ADAPTER_ADDRESSES_LH), &mut size)
        };
        if ret == ERROR_BUFFER_OVERFLOW.0 {
            continue;
        }
        if ret != 0 {
            return Vec::new();
        }
        let mut out = Vec::new();
        let mut adapter = buf.as_ptr() as *const IP_ADAPTER_ADDRESSES_LH;
        while !adapter.is_null() {
            // SAFETY: the list lives in buf and is linked by Next pointers filled in by Windows.
            let a = unsafe { &*adapter };
            if a.OperStatus == IfOperStatusUp && a.IfType != IF_TYPE_SOFTWARE_LOOPBACK {
                let mut unicast = a.FirstUnicastAddress;
                while !unicast.is_null() {
                    // SAFETY: as above.
                    let u = unsafe { &*unicast };
                    let sa = u.Address.lpSockaddr;
                    // SAFETY: lpSockaddr points to a SOCKADDR of the family it declares.
                    if !sa.is_null() && unsafe { (*sa).sa_family } == AF_INET {
                        let sin = unsafe { &*(sa as *const SOCKADDR_IN) };
                        let addr = u32::from_be(unsafe { sin.sin_addr.S_un.S_addr });
                        let prefix = u32::from(u.OnLinkPrefixLength);
                        if (8..=30).contains(&prefix) {
                            let mask = u32::MAX << (32 - prefix);
                            out.push((Ipv4Addr::from(addr), Ipv4Addr::from((addr & mask) | !mask)));
                        }
                    }
                    unicast = u.Next;
                }
            }
            adapter = a.Next;
        }
        out.sort();
        out.dedup();
        return out;
    }
    let _ = buf;
    Vec::new()
}

/// Asks every reachable network "who is a wireless camera?" and collects replies for `wait`.
/// `extra` are addresses asked directly (the last phone, or test addresses).
pub fn discover(extra: &[String], wait: Duration) -> io::Result<Vec<Found>> {
    let sock = UdpSocket::bind("0.0.0.0:0")?;
    sock.set_broadcast(true)?;
    sock.set_read_timeout(Some(Duration::from_millis(100)))?;
    let interfaces = ipv4_interfaces();
    let mut targets: Vec<IpAddr> = interfaces.iter().map(|(_, b)| IpAddr::V4(*b)).collect();
    targets.push(IpAddr::V4(Ipv4Addr::BROADCAST));
    targets.extend(extra.iter().filter_map(|s| s.parse::<IpAddr>().ok()));
    targets.sort();
    targets.dedup();
    for t in &targets {
        // Unreachable networks fail here; the others still get the packet.
        let _ = sock.send_to(b"WCAM_DISCOVER", SocketAddr::new(*t, DISCOVERY_PORT));
    }
    // Android and iOS both advertise via Bonjour. When broadcast is filtered or a DHCP
    // address changed, confirm Android installations by unicast to the responder itself.
    let request_id = sock.local_addr()?.port();
    bonjour::ask(&sock, request_id, &interfaces);
    let mut found: Vec<Found> = Vec::new();
    let mut probed = Vec::new();
    let end = Instant::now() + wait;
    let mut buf = [0u8; 8192];
    while Instant::now() < end {
        match sock.recv_from(&mut buf) {
            Ok((n, from)) => {
                let reply = match from.ip() {
                    IpAddr::V4(ip) if from.port() == bonjour::PORT => match bonjour::reply(&buf[..n], ip, request_id) {
                        Some(bonjour::Reply::IPhone(phone)) => Some(phone),
                        Some(bonjour::Reply::AndroidProbe) => {
                            // Never treat the service label as a paired peer or a destination.
                            if probed.len() < 32 && !probed.contains(&ip) && !found.iter().any(|f| f.ip == ip.to_string()) {
                                probed.push(ip);
                                let _ = sock.send_to(b"WCAM_DISCOVER", (ip, DISCOVERY_PORT));
                            }
                            None
                        }
                        None => None,
                    },
                    _ => parse_reply(&buf[..n], from.ip()),
                };
                if let Some(f) = reply {
                    if let Some(old) = found.iter_mut().find(|x| x.ip == f.ip) {
                        if old.version.is_empty() && !f.version.is_empty() { *old = f; }
                    } else {
                        found.push(f);
                    }
                }
            }
            Err(e) if matches!(e.kind(), io::ErrorKind::WouldBlock | io::ErrorKind::TimedOut) => {}
            // Windows reports ICMP "port unreachable" from a unicast target as a receive error.
            Err(_) => {}
        }
    }
    Ok(found)
}

// ---------------------------------------------------------------------------------------------
// Control connection

#[derive(Debug)]
pub enum ConnectError {
    /// Could not reach the phone (message for the user).
    Network(String),
    /// The phone refused: code is "auth", "pin_required" or "too_many".
    Refused { code: String, message: String },
}

/// Opens the control connection and does the hello/welcome handshake.
pub fn connect(ip: &str, port: u16, token: &str, pin: &str, client: &str) -> Result<(TcpStream, Value), ConnectError> {
    let addr: IpAddr = ip.parse().map_err(|_| ConnectError::Network(format!("地址不对：{ip}")))?;
    let net_err = |e: io::Error| ConnectError::Network(describe_io(&e));
    let mut stream = TcpStream::connect_timeout(&SocketAddr::new(addr, port), Duration::from_millis(2500)).map_err(net_err)?;
    stream.set_nodelay(true).map_err(net_err)?;
    stream.set_read_timeout(Some(Duration::from_secs(5))).map_err(net_err)?;
    stream.set_write_timeout(Some(Duration::from_secs(5))).map_err(net_err)?;
    let hello = json!({"type": "hello", "token": token, "pin": pin, "client": client});
    write_frame(&mut stream, FRAME_JSON, hello.to_string().as_bytes()).map_err(net_err)?;
    loop {
        let (kind, payload) = read_frame(&mut stream).map_err(net_err)?;
        if kind != FRAME_JSON {
            continue;
        }
        let msg: Value = serde_json::from_slice(&payload)
            .map_err(|_| ConnectError::Network("手机回复的内容有误。".into()))?;
        match msg["type"].as_str() {
            Some("welcome") => {
                // The phone sends status several times a second; ten quiet seconds mean it is gone.
                stream.set_read_timeout(Some(Duration::from_secs(10))).map_err(net_err)?;
                return Ok((stream, msg));
            }
            Some("error") => {
                return Err(ConnectError::Refused {
                    code: msg["code"].as_str().unwrap_or("auth").to_string(),
                    message: msg["message"].as_str().unwrap_or("手机拒绝了连接。").to_string(),
                });
            }
            _ => {}
        }
    }
}

/// Short Chinese description of a network error.
pub fn describe_io(e: &io::Error) -> String {
    match e.kind() {
        io::ErrorKind::TimedOut | io::ErrorKind::WouldBlock => "手机没有响应。".into(),
        io::ErrorKind::ConnectionRefused => "手机上的无线相机没有打开。".into(),
        io::ErrorKind::ConnectionReset | io::ErrorKind::ConnectionAborted => "连接被手机断开了。".into(),
        io::ErrorKind::UnexpectedEof => "连接被手机关闭了。".into(),
        _ => format!("网络错误：{e}"),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn frame_round_trip() {
        let mut buf = Vec::new();
        write_frame(&mut buf, FRAME_JSON, br#"{"type":"ping"}"#).unwrap();
        assert_eq!(&buf[..5], &[0, 0, 0, 16, 1]);
        let (kind, payload) = read_frame(&mut buf.as_slice()).unwrap();
        assert_eq!(kind, FRAME_JSON);
        assert_eq!(payload, br#"{"type":"ping"}"#);
    }

    #[test]
    fn rejects_bad_frames() {
        assert!(read_frame(&mut [0u8, 0, 0, 0, 1].as_slice()).is_err());
        assert!(read_frame(&mut [0x7fu8, 0, 0, 0, 1].as_slice()).is_err());
        assert!(read_frame(&mut [0u8, 0, 0, 5, 1, 1].as_slice()).is_err()); // truncated
    }

    #[test]
    fn parses_video_payload() {
        let mut p = vec![1u8];
        p.extend_from_slice(&1_234_567i64.to_be_bytes());
        p.extend_from_slice(&[0, 0, 0, 1, 0x65]);
        let (flags, pts, data) = parse_video(&p).unwrap();
        assert_eq!((flags, pts, data), (1, 1_234_567, &[0u8, 0, 0, 1, 0x65][..]));
        assert!(parse_video(&[1, 2, 3]).is_none());
    }

    #[test]
    fn parses_discovery_reply() {
        let ip: IpAddr = "192.0.2.227".parse().unwrap();
        let r = br#"{"service":"wirelesscam","name":"OXF-AN00","controlPort":47801,"httpPort":47802,"version":"0.2.0"}"#;
        let f = parse_reply(r, ip).unwrap();
        assert_eq!(f, Found { ip: "192.0.2.227".into(), name: "OXF-AN00".into(), hint: String::new(), control_port: 47801, version: "0.2.0".into() });
        assert!(parse_reply(br#"{"service":"other"}"#, ip).is_none());
        assert!(parse_reply(b"garbage", ip).is_none());
        let phone = br#"{"service":"wirelesscam","name":"Phone","pairingHint":"019283ABCDEF"}"#;
        assert_eq!(parse_reply(phone, ip).unwrap().hint, "android:019283abcdef");
        assert_eq!(pairing_hint("iPhone-9AD348", &Value::Null), "iPhone-9AD348");
        assert!(pairing_hint("Phone", &json!({"pairingHint":"invalid"})).is_empty());
    }

    #[test]
    fn finds_broadcast_addresses() {
        // Every PC that runs the tests has at least one network; addresses end in .255 for /24.
        for a in broadcast_addresses() {
            assert!(!a.is_loopback());
        }
    }
}
