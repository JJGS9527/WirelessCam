//! A small HTTP/1.1 client for the phone's file server (docs/protocol.md "HTTP 接口"): list,
//! download with resume (Range) and delete. Plain TCP on the local network, one request per
//! connection ("Connection: close"), like the server.

use std::fs::{File, OpenOptions};
use std::io::{self, BufRead, BufReader, Read, Write};
use std::net::{IpAddr, SocketAddr, TcpStream};
use std::path::Path;
use std::sync::atomic::{AtomicBool, Ordering};
use std::time::{Duration, Instant};

use serde_json::Value;

/// Where the phone's file server is and how to get in.
#[derive(Clone, Debug, PartialEq)]
pub struct Target {
    pub ip: String,
    pub port: u16,
    pub token: String,
}

#[derive(Debug, PartialEq)]
pub enum HttpError {
    /// Could not talk to the phone (worth retrying later).
    Network(String),
    /// The phone answered with this status.
    Status(u16),
    /// Something on the PC side (disk).
    Local(String),
    Cancelled,
}

impl HttpError {
    /// Chinese message for the user.
    pub fn message(&self) -> String {
        match self {
            HttpError::Network(m) => m.clone(),
            HttpError::Status(401) => "手机拒绝了请求（配对已失效），请重新配对。".into(),
            HttpError::Status(404) => "手机上已经没有这个文件了。".into(),
            HttpError::Status(409) => "手机还在写这个文件。".into(),
            HttpError::Status(s) => format!("手机回复了错误（{s}）。"),
            HttpError::Local(m) => m.clone(),
            HttpError::Cancelled => "已取消。".into(),
        }
    }

    /// Whether trying again later can help.
    pub fn retry(&self) -> bool {
        matches!(self, HttpError::Network(_) | HttpError::Status(409) | HttpError::Status(500..=599))
    }
}

struct Response {
    status: u16,
    content_length: Option<u64>,
    /// Total size from "Content-Range: bytes a-b/total".
    range_total: Option<u64>,
    body: BufReader<TcpStream>,
}

/// Only names the phone makes (letters, digits, "_", "-", ".") are sent; others are escaped.
fn escape(name: &str) -> String {
    let mut out = String::new();
    for b in name.bytes() {
        if b.is_ascii_alphanumeric() || b == b'_' || b == b'-' || b == b'.' {
            out.push(b as char);
        } else {
            out.push_str(&format!("%{b:02X}"));
        }
    }
    out
}

fn net_err(e: io::Error) -> HttpError {
    HttpError::Network(crate::net::describe_io(&e))
}

fn request(t: &Target, method: &str, path: &str, extra: &str) -> Result<Response, HttpError> {
    let ip: IpAddr = t.ip.parse().map_err(|_| HttpError::Network(format!("地址不对：{}", t.ip)))?;
    let stream = TcpStream::connect_timeout(&SocketAddr::new(ip, t.port), Duration::from_secs(3)).map_err(net_err)?;
    stream.set_read_timeout(Some(Duration::from_secs(15))).map_err(net_err)?;
    stream.set_write_timeout(Some(Duration::from_secs(15))).map_err(net_err)?;
    let _ = stream.set_nodelay(true);
    let head = format!(
        "{method} {path} HTTP/1.1\r\nHost: {}:{}\r\nX-Wcam-Token: {}\r\n{extra}Connection: close\r\n\r\n",
        t.ip, t.port, t.token
    );
    (&stream).write_all(head.as_bytes()).map_err(net_err)?;
    let mut body = BufReader::with_capacity(256 * 1024, stream);
    let mut line = String::new();
    body.read_line(&mut line).map_err(net_err)?;
    let status = line
        .split_whitespace()
        .nth(1)
        .and_then(|s| s.parse::<u16>().ok())
        .ok_or_else(|| HttpError::Network("手机的回复有误。".into()))?;
    let (mut content_length, mut range_total) = (None, None);
    loop {
        line.clear();
        if body.read_line(&mut line).map_err(net_err)? == 0 {
            break;
        }
        let l = line.trim_end();
        if l.is_empty() {
            break;
        }
        if let Some((k, v)) = l.split_once(':') {
            let (k, v) = (k.trim().to_ascii_lowercase(), v.trim());
            if k == "content-length" {
                content_length = v.parse().ok();
            } else if k == "content-range" {
                range_total = v.rsplit('/').next().and_then(|s| s.parse().ok());
            }
        }
    }
    Ok(Response { status, content_length, range_total, body })
}

fn read_body(mut r: Response, limit: usize) -> Result<Vec<u8>, HttpError> {
    let mut out = Vec::new();
    let n = r.content_length.unwrap_or(limit as u64).min(limit as u64);
    (&mut r.body).take(n).read_to_end(&mut out).map_err(net_err)?;
    Ok(out)
}

/// One file on the phone.
#[derive(Clone, Debug, PartialEq)]
pub struct PhoneFile {
    pub name: String,
    pub size: u64,
    pub modified_ms: i64,
    pub busy: bool,
}

pub fn list(t: &Target) -> Result<Vec<PhoneFile>, HttpError> {
    let r = request(t, "GET", "/files", "")?;
    if r.status != 200 {
        return Err(HttpError::Status(r.status));
    }
    let body = read_body(r, 8 * 1024 * 1024)?;
    let v: Value = serde_json::from_slice(&body).map_err(|_| HttpError::Network("手机的文件列表有误。".into()))?;
    Ok(v["files"]
        .as_array()
        .map(|a| {
            a.iter()
                .map(|f| PhoneFile {
                    name: f["name"].as_str().unwrap_or_default().to_string(),
                    size: f["size"].as_u64().unwrap_or(0),
                    modified_ms: f["modified"].as_i64().unwrap_or(0),
                    busy: f["busy"].as_bool().unwrap_or(false),
                })
                .collect()
        })
        .unwrap_or_default())
}

pub fn delete(t: &Target, name: &str) -> Result<(), HttpError> {
    let r = request(t, "DELETE", &format!("/files/{}", escape(name)), "")?;
    match r.status {
        200 | 404 => Ok(()), // already gone is fine
        s => Err(HttpError::Status(s)),
    }
}

/// Downloads `name` into `part` (resuming what is already there), and returns the size.
/// `progress(done, total)` is called about five times a second.
pub fn download(
    t: &Target,
    name: &str,
    part: &Path,
    cancel: &AtomicBool,
    mut progress: impl FnMut(u64, u64),
) -> Result<u64, HttpError> {
    let have = std::fs::metadata(part).map(|m| m.len()).unwrap_or(0);
    let range = if have > 0 { format!("Range: bytes={have}-\r\n") } else { String::new() };
    let mut r = request(t, "GET", &format!("/files/{}", escape(name)), &range)?;
    let local = |e: io::Error| HttpError::Local(format!("保存文件时出错：{e}"));
    let (mut file, start, total) = match r.status {
        200 => {
            let total = r.content_length.ok_or_else(|| HttpError::Network("手机没有说文件有多大。".into()))?;
            (File::create(part).map_err(local)?, 0, total)
        }
        206 => {
            let total = r.range_total.ok_or_else(|| HttpError::Network("手机的回复有误。".into()))?;
            let f = OpenOptions::new().append(true).open(part).map_err(local)?;
            (f, have, total)
        }
        416 => {
            // What we have is at least as long as the file: it is complete if the sizes match.
            let total = r.range_total.unwrap_or(0);
            if total == have && total > 0 {
                return Ok(total);
            }
            let _ = std::fs::remove_file(part);
            return Err(HttpError::Network("下载的文件和手机上的不一致，重新下载。".into()));
        }
        s => return Err(HttpError::Status(s)),
    };
    let mut done = start;
    let mut buf = vec![0u8; 256 * 1024];
    let mut last = Instant::now();
    progress(done, total);
    while done < total {
        if cancel.load(Ordering::Relaxed) {
            return Err(HttpError::Cancelled);
        }
        let n = r.body.read(&mut buf).map_err(net_err)?;
        if n == 0 {
            return Err(HttpError::Network("下载中断了。".into()));
        }
        let n = n.min((total - done) as usize);
        file.write_all(&buf[..n]).map_err(local)?;
        done += n as u64;
        if last.elapsed() >= Duration::from_millis(200) {
            last = Instant::now();
            progress(done, total);
        }
    }
    file.sync_all().map_err(local)?;
    progress(done, total);
    Ok(total)
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::net::TcpListener;
    use std::sync::Arc;
    use std::sync::Mutex;

    /// A tiny server like the phone's: serves `data` with Range support; DELETE answers 200.
    fn serve(data: Vec<u8>, requests: usize, cut_after: Option<usize>) -> (u16, Arc<Mutex<Vec<String>>>) {
        let l = TcpListener::bind("127.0.0.1:0").unwrap();
        let port = l.local_addr().unwrap().port();
        let seen = Arc::new(Mutex::new(Vec::new()));
        let seen2 = seen.clone();
        std::thread::spawn(move || {
            for _ in 0..requests {
                let (s, _) = l.accept().unwrap();
                let mut r = BufReader::new(s.try_clone().unwrap());
                let mut head = String::new();
                loop {
                    let mut line = String::new();
                    r.read_line(&mut line).unwrap();
                    if line.trim().is_empty() {
                        break;
                    }
                    head.push_str(&line);
                }
                seen2.lock().unwrap().push(head.clone());
                let mut s = s;
                if head.starts_with("DELETE") {
                    s.write_all(b"HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\n{}").unwrap();
                    continue;
                }
                let start = head
                    .lines()
                    .find_map(|l| l.strip_prefix("Range: bytes="))
                    .map(|v| v.trim_end_matches('-').parse::<usize>().unwrap())
                    .unwrap_or(0);
                let part = &data[start..];
                let send = cut_after.filter(|_| start == 0).map_or(part.len(), |c| c.min(part.len()));
                let h = if start > 0 {
                    format!(
                        "HTTP/1.1 206 Partial Content\r\nContent-Length: {}\r\nContent-Range: bytes {}-{}/{}\r\n\r\n",
                        part.len(),
                        start,
                        data.len() - 1,
                        data.len()
                    )
                } else {
                    format!("HTTP/1.1 200 OK\r\nContent-Length: {}\r\n\r\n", data.len())
                };
                s.write_all(h.as_bytes()).unwrap();
                s.write_all(&part[..send]).unwrap();
            }
        });
        (port, seen)
    }

    fn target(port: u16) -> Target {
        Target { ip: "127.0.0.1".into(), port, token: "tok".into() }
    }

    #[test]
    fn downloads_and_resumes() {
        let data: Vec<u8> = (0..300_000u32).map(|i| (i % 251) as u8).collect();
        // First attempt is cut after 100 000 bytes, the second resumes from there.
        let (port, seen) = serve(data.clone(), 2, Some(100_000));
        let part = std::env::temp_dir().join(format!("wcam-http-{}.part", std::process::id()));
        let _ = std::fs::remove_file(&part);
        let cancel = AtomicBool::new(false);
        let first = download(&target(port), "VID_1.mp4", &part, &cancel, |_, _| {});
        assert!(matches!(first, Err(HttpError::Network(_))), "{first:?}");
        assert!(first.unwrap_err().retry());
        assert_eq!(std::fs::metadata(&part).unwrap().len(), 100_000);
        let mut last = (0, 0);
        let total = download(&target(port), "VID_1.mp4", &part, &cancel, |d, t| last = (d, t)).unwrap();
        assert_eq!(total, 300_000);
        assert_eq!(last, (300_000, 300_000));
        assert_eq!(std::fs::read(&part).unwrap(), data);
        let heads = seen.lock().unwrap();
        assert!(heads[0].starts_with("GET /files/VID_1.mp4 HTTP/1.1"));
        assert!(heads[0].contains("X-Wcam-Token: tok"));
        assert!(heads[1].contains("Range: bytes=100000-"));
        std::fs::remove_file(&part).unwrap();
    }

    #[test]
    fn deletes() {
        let (port, seen) = serve(Vec::new(), 1, None);
        delete(&target(port), "IMG 1.jpg").unwrap();
        assert!(seen.lock().unwrap()[0].starts_with("DELETE /files/IMG%201.jpg HTTP/1.1"));
    }

    #[test]
    fn unreachable_phone_is_a_network_error() {
        // Port 1 on localhost: nothing listens.
        let cancel = AtomicBool::new(false);
        let part = std::env::temp_dir().join("wcam-http-none.part");
        let e = download(&target(1), "x.mp4", &part, &cancel, |_, _| {}).unwrap_err();
        assert!(e.retry());
    }
}
