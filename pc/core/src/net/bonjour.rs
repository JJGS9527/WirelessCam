//! A one-shot DNS-SD query for *our* service. An ephemeral source port requests
//! a unicast response (RFC 6762 §6.7), without owning Windows' mDNS port.
//! We only accept the sender itself as a peer. No DNS-provided address or port
//! is passed to the connection manager.
use super::{CONTROL_PORT, Found};
use std::net::{Ipv4Addr, UdpSocket};

pub(super) const PORT: u16 = 5353;
pub(super) const GROUP: Ipv4Addr = Ipv4Addr::new(224, 0, 0, 251);
const SERVICE: &[u8] = b"\x0c_wirelesscam\x04_tcp\x05local\0";

pub(super) fn ask(sock: &UdpSocket, id: u16, interfaces: &[(Ipv4Addr, Ipv4Addr)]) {
    use std::os::windows::io::AsRawSocket;
    use windows::Win32::Networking::WinSock::{IP_MULTICAST_IF, IPPROTO_IP, SOCKET, setsockopt};
    let packet = query(id);
    let _ = sock.set_multicast_ttl_v4(255);
    let mut sent = false;
    for (local, _) in interfaces {
        // SAFETY: sock remains open and the IPv4 address is four network-order
        // bytes, copied by Winsock for this synchronous socket option.
        let selected = unsafe {
            setsockopt(
                SOCKET(sock.as_raw_socket() as usize),
                IPPROTO_IP.0,
                IP_MULTICAST_IF,
                Some(&local.octets()),
            )
        };
        if selected == 0 && sock.send_to(&packet, (GROUP, PORT)).is_ok() {
            sent = true;
        }
    }
    if !sent {
        let _ = sock.send_to(&packet, (GROUP, PORT));
    }
}

fn query(id: u16) -> Vec<u8> {
    let mut out = id.to_be_bytes().to_vec();
    out.extend_from_slice(&[0, 0, 0, 1, 0, 0, 0, 0, 0, 0]);
    out.extend_from_slice(SERVICE);
    out.extend_from_slice(&[0, 12, 0, 1]); // PTR, IN
    out
}

fn u16_at(b: &[u8], at: usize) -> Option<u16> {
    Some(u16::from_be_bytes(b.get(at..at + 2)?.try_into().ok()?))
}

// Keep labels separate. A literal dot in a service instance isn't a delimiter.
fn labels<'a>(b: &'a [u8], pos: &mut usize) -> Option<Vec<&'a [u8]>> {
    let mut here = *pos;
    let mut jumped = false;
    let mut left = 255usize;
    let mut result = Vec::new();
    for _ in 0..32 {
        let n = *b.get(here)?;
        match n {
            0 => {
                if !jumped {
                    *pos = here + 1;
                }
                return Some(result);
            }
            1..=63 => {
                left = left.checked_sub(n as usize + 1)?;
                let end = here + 1 + n as usize;
                result.push(b.get(here + 1..end)?);
                here = end;
            }
            192..=255 => {
                let ptr = (u16_at(b, here)? & 0x3fff) as usize;
                if ptr < 12 || ptr >= here {
                    return None;
                }
                if !jumped {
                    *pos = here + 2;
                }
                here = ptr;
                jumped = true;
            }
            _ => return None,
        }
    }
    None
}

fn service(parts: &[&[u8]]) -> bool {
    parts.len() == 3
        && parts[0].eq_ignore_ascii_case(b"_wirelesscam")
        && parts[1].eq_ignore_ascii_case(b"_tcp")
        && parts[2].eq_ignore_ascii_case(b"local")
}

fn instance<'a>(parts: &[&'a [u8]]) -> Option<&'a str> {
    if parts.len() != 4 || !service(&parts[1..]) {
        return None;
    }
    let name = std::str::from_utf8(parts[0]).ok()?;
    // Android registers this service on the WLAN. Its label is a discovery hint only.
    if let Some(suffix) = name.strip_prefix("WirelessCam-") {
        return (suffix.len() == 12 && suffix.bytes().all(|c| c.is_ascii_hexdigit())).then_some(name);
    }
    if name.strip_prefix("WirelessCam ").is_some_and(|model| !model.trim().is_empty()) {
        return Some(name); // earlier Android builds used the model as the instance label
    }
    let suffix = name.strip_prefix("iPhone-")?;
    (suffix.len() == 6 && suffix.bytes().all(|c| c.is_ascii_hexdigit())).then_some(name)
}

pub(super) enum Reply {
    IPhone(Found),
    AndroidProbe,
}

pub(super) fn reply(b: &[u8], from: Ipv4Addr, id: u16) -> Option<Reply> {
    if from.is_unspecified()
        || from.is_multicast()
        || from.is_broadcast()
        || from.is_loopback()
        || u16_at(b, 0)? != id
        || u16_at(b, 2)? & 0xfa0f != 0x8000
    {
        return None;
    }
    let questions = u16_at(b, 4)?;
    let n = usize::from(u16_at(b, 6)?) + usize::from(u16_at(b, 8)?) + usize::from(u16_at(b, 10)?);
    if questions > 4 || !(1..=96).contains(&n) {
        return None;
    }
    let mut pos = 12;
    for _ in 0..questions {
        labels(b, &mut pos)?;
        pos += 4;
    }
    let mut names = Vec::new();
    let mut servers = Vec::new();
    for _ in 0..n {
        let owner = labels(b, &mut pos)?;
        let kind = u16_at(b, pos)?;
        let inet = u16_at(b, pos + 2)? & 0x7fff == 1;
        let alive = b.get(pos + 4..pos + 8)? != [0; 4];
        let length = usize::from(u16_at(b, pos + 8)?);
        pos += 10;
        let end = pos.checked_add(length)?;
        if end > b.len() {
            return None;
        }
        if inet && alive {
            match kind {
                12 if service(&owner) => {
                    let data = labels(b, &mut pos)?;
                    if pos == end
                        && let Some(name) = instance(&data)
                    {
                        names.push(name);
                    }
                }
                33 if length > 6 && u16_at(b, pos + 4)? == CONTROL_PORT => {
                    pos += 6;
                    let host = labels(b, &mut pos)?;
                    if pos == end
                        && host.len() >= 2
                        && host.last()?.eq_ignore_ascii_case(b"local")
                        && let Some(name) = instance(&owner)
                    {
                        servers.push(name);
                    }
                }
                _ => {}
            }
        }
        pos = end;
    }
    let name = names.into_iter().find(|x| servers.contains(x))?;
    if name.starts_with("WirelessCam") {
        return Some(Reply::AndroidProbe);
    }
    Some(Reply::IPhone(Found {
        ip: from.to_string(),
        name: name.to_owned(),
        hint: super::pairing_hint(name, &serde_json::Value::Null),
        control_port: CONTROL_PORT,
        version: String::new(),
    }))
}

#[cfg(test)]
mod tests {
    use super::*;
    const PHONE: Ipv4Addr = Ipv4Addr::new(192, 0, 2, 8);

    fn announcement(port: u16) -> Vec<u8> {
        named_announcement(port, b"iPhone-A0B3C5")
    }

    fn named_announcement(port: u16, label: &[u8]) -> Vec<u8> {
        let mut b = query(39106);
        b[2] = 0x84;
        b[7] = 1;
        b[11] = 1;
        b.extend_from_slice(&[0xc0, 12, 0, 12, 0, 1, 0, 0, 0, 10, 0, label.len() as u8 + 3]);
        let ptr = b.len() as u8;
        b.push(label.len() as u8);
        b.extend_from_slice(label);
        b.extend_from_slice(b"\xc0\x0c");
        b.extend_from_slice(&[0xc0, ptr, 0, 33, 0, 1, 0, 0, 0, 10, 0, 17, 0, 0, 0, 0]);
        b.extend_from_slice(&port.to_be_bytes());
        b.extend_from_slice(b"\x03cam\x05local\0");
        b
    }

    #[test]
    fn android_dns_sd_only_triggers_direct_discovery() {
        for label in [b"WirelessCam-1203456789ab".as_slice(), b"WirelessCam OXF-AN00"] {
            let a = named_announcement(CONTROL_PORT, label);
            assert!(matches!(reply(&a, PHONE, 39106), Some(Reply::AndroidProbe)));
            assert!(reply(&a, PHONE, 11).is_none());
            assert!(reply(&named_announcement(80, label), PHONE, 39106).is_none());
        }
        for invalid in [b"WirelessCam-xyz".as_slice(), b"WirelessCam ", b"Other Service"] {
            assert!(reply(&named_announcement(CONTROL_PORT, invalid), PHONE, 39106).is_none());
        }
    }

    #[test]
    fn compressed_ios_service_is_local_and_on_the_expected_port() {
        let b = announcement(CONTROL_PORT);
        let Some(Reply::IPhone(result)) = reply(&b, PHONE, 39106) else { panic!("missing iPhone") };
        assert_eq!(result.name, "iPhone-A0B3C5");
        assert_eq!(result.ip, PHONE.to_string());
        assert!(reply(&b, PHONE, 13).is_none());
        assert!(reply(&announcement(443), PHONE, 39106).is_none());
        let mut other = b.clone();
        other[15] = b'x';
        assert!(reply(&other, PHONE, 39106).is_none());
        assert!(reply(&query(39106), PHONE, 39106).is_none());
        for cut in 0..b.len() {
            assert!(reply(&b[..cut], PHONE, 39106).is_none());
        }
        let mut broken = b;
        broken[12] = 0xc0;
        broken[13] = 12;
        assert!(reply(&broken, PHONE, 39106).is_none());
    }
}
