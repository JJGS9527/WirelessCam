//! Loopback transport for the optional Codex view. The HTTP worker never touches
//! a HWND, the camera, or a file supplied by a browser. Input is independent
//! of the bounded frame stream so a slow reader cannot stall the UI.
mod stream;
use crate::WcamStr;
use std::sync::atomic::{AtomicBool, AtomicUsize, Ordering};
use std::sync::{Arc, mpsc};
use std::thread;
use std::time::{Duration, Instant};
use tiny_http::{Header, Method, Request, Response, Server};

const MAX_INPUT: usize = 96 * 1024;
const FRESH: Duration = Duration::from_secs(3);

#[derive(Clone, Copy)]
struct Wake(extern "C" fn(u32), u32);

#[derive(Default)]
struct Reply {
    packet: Vec<u8>,
    pixels: Vec<u8>,
}

struct Input {
    when: Instant,
    body: Vec<u8>,
    buffer: Option<Vec<u8>>,
    captured: bool,
    reply: mpsc::SyncSender<Reply>,
}

pub struct Panel {
    stop: Arc<AtomicBool>,
    rx: mpsc::Receiver<Input>,
    pending: Option<Input>,
    worker: Option<thread::JoinHandle<()>>,
}

fn matches(req: &Request, name: &'static str, value: &str) -> bool {
    let mut entries = req.headers().iter().filter(|h| h.field.equiv(name));
    entries.next().is_some_and(|h| h.value.as_str() == value) && entries.next().is_none()
}

fn send(req: Request, status: u16, mime: &str, data: Vec<u8>) {
    let mut res = Response::from_data(data)
        .with_status_code(status)
        .with_chunked_threshold(usize::MAX);
    for (name, value) in [
        ("Content-Type", mime),
        ("Cache-Control", "no-store"),
        ("X-Content-Type-Options", "nosniff"),
        ("Referrer-Policy", "no-referrer"),
        ("X-Frame-Options", "DENY"),
        ("Cross-Origin-Resource-Policy", "same-origin"),
        (
            "Permissions-Policy",
            "camera=(), microphone=(), geolocation=()",
        ),
        (
            "Content-Security-Policy",
            "default-src 'self'; connect-src 'self'; img-src 'self' blob: data:; object-src 'none'; frame-ancestors 'none'; form-action 'none'; base-uri 'none'",
        ),
    ] {
        res.add_header(Header::from_bytes(name, value).expect("constant HTTP header"));
    }
    let _ = req.respond(res);
}

fn fail(req: Request, status: u16) {
    send(req, status, "text/plain", vec![]);
}

fn serve(
    server: Server,
    host: String,
    key: String,
    stop: Arc<AtomicBool>,
    tx: mpsc::SyncSender<Input>,
    wake: Wake,
) {
    let origin = format!("http://{host}");
    let streams = Arc::new(AtomicUsize::new(0));
    while !stop.load(Ordering::Acquire) {
        let mut req = match server.recv_timeout(Duration::from_millis(100)) {
            Ok(Some(r)) => r,
            Ok(None) => continue,
            Err(_) => break,
        };
        if !req.remote_addr().is_some_and(|a| a.ip().is_loopback()) || !matches(&req, "Host", &host)
        {
            fail(req, 403);
            continue;
        }
        if req.method() == &Method::Get {
            let (mime, body): (&str, &[u8]) = match req.url() {
                "/" => (
                    "text/html; charset=utf-8",
                    include_bytes!("../../panel/index.html"),
                ),
                "/panel.js" => (
                    "text/javascript; charset=utf-8",
                    include_bytes!("../../panel/panel.js"),
                ),
                "/panel.css" => (
                    "text/css; charset=utf-8",
                    include_bytes!("../../panel/panel.css"),
                ),
                _ => {
                    fail(req, 404);
                    continue;
                }
            };
            send(req, 200, mime, body.to_vec());
            continue;
        }
        if req.method() != &Method::Post
            || !matches!(req.url(), "/view" | "/frames")
            || !matches(&req, "Origin", &origin)
            || !matches(&req, "X-WirelessCam-Session", &key)
            || !matches(&req, "Content-Type", "application/json")
        {
            fail(req, 403);
            continue;
        }
        let Some(n) = req.body_length().filter(|n| *n > 0 && *n <= MAX_INPUT) else {
            fail(req, 413);
            continue;
        };
        let mut body = vec![0; n];
        if req.as_reader().read_exact(&mut body).is_err() {
            fail(req, 400);
            continue;
        }
        let Ok(serde_json::Value::Object(data)) = serde_json::from_slice(&body) else {
            fail(req, 400);
            continue;
        };
        if req.url() == "/frames" {
            if !data.is_empty() {
                fail(req, 400);
            } else if streams.load(Ordering::Acquire) >= 2 {
                fail(req, 503);
            } else {
                stream::start(req, tx.clone(), wake, stop.clone(), streams.clone());
            }
            continue;
        }
        // Once the UI thread has accepted a mode switch it may need to
        // close the player, commit the project and rebuild the device.
        // Never extend the time an unconsumed mouse or key event can live.
        let switching = matches!(
            data.get("action").and_then(|v| v.as_str()),
            Some("live" | "offline" | "demo" | "desktop" | "panel")
        );
        let timeout = if switching {
            Duration::from_secs(24)
        } else {
            FRESH + Duration::from_secs(1)
        };
        let (reply, rx) = mpsc::sync_channel(1);
        if tx
            .try_send(Input {
                when: Instant::now(),
                body,
                buffer: None,
                captured: false,
                reply,
            })
            .is_err()
        {
            fail(req, 503);
            continue;
        }
        (wake.0)(wake.1);
        match rx.recv_timeout(timeout) {
            Ok(data) => send(req, 200, "application/octet-stream", data.packet),
            Err(_) => fail(req, 503),
        }
    }
}

/// # Safety
/// key is 64 readable bytes of random ASCII hex. port is a writable u16.
/// wake is a static function taking a UI thread id, never a window pointer.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn wcam_panel_start(
    key: *const u8,
    port: *mut u16,
    wake: extern "C" fn(u32),
    thread_id: u32,
) -> *mut Panel {
    if key.is_null() || port.is_null() {
        return std::ptr::null_mut();
    }
    let token = unsafe { std::slice::from_raw_parts(key, 64) };
    if !token.iter().all(u8::is_ascii_hexdigit) {
        return std::ptr::null_mut();
    }
    let token = String::from_utf8_lossy(token).into_owned();
    let Ok(server) = Server::http("127.0.0.1:0") else {
        return std::ptr::null_mut();
    };
    let Some(addr) = server.server_addr().to_ip() else {
        return std::ptr::null_mut();
    };
    let (tx, rx) = mpsc::sync_channel(3);
    let stop = Arc::new(AtomicBool::new(false));
    let flag = stop.clone();
    let Ok(worker) = thread::Builder::new()
        .name("wcam-local-panel".into())
        .spawn(move || {
            serve(
                server,
                addr.to_string(),
                token,
                flag,
                tx,
                Wake(wake, thread_id),
            )
        })
    else {
        return std::ptr::null_mut();
    };
    unsafe { port.write(addr.port()) };
    Box::into_raw(Box::new(Panel {
        stop,
        rx,
        pending: None,
        worker: Some(worker),
    }))
}

/// # Safety
/// panel is the returned handle, used from only the UI thread. out is writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn wcam_panel_read(panel: *mut Panel, out: *mut WcamStr) -> i32 {
    if panel.is_null() || out.is_null() {
        return 0;
    }
    let p = unsafe { &mut *panel };
    if p.pending.is_some() {
        return 0;
    }
    let mut input = loop {
        let Ok(next) = p.rx.try_recv() else { return 0 };
        if next.when.elapsed() < FRESH {
            break next;
        }
    };
    let kind = if input.buffer.is_some() { 2 } else { 1 };
    let data = std::mem::take(&mut input.body).into_boxed_slice();
    p.pending = Some(input);
    let len = data.len();
    unsafe {
        out.write(WcamStr {
            ptr: Box::into_raw(data) as *mut u8,
            len,
        })
    };
    kind
}

/// # Safety
/// Only the UI thread may write this buffer, until the next buffer/send/stop.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn wcam_panel_buffer(panel: *mut Panel, size: usize) -> *mut u8 {
    if panel.is_null() || size == 0 || size > 2305 * 1921 * 4 {
        return std::ptr::null_mut();
    }
    let Some(input) = (unsafe { &mut *panel }).pending.as_mut() else {
        return std::ptr::null_mut();
    };
    let Some(bytes) = input.buffer.as_mut() else {
        return std::ptr::null_mut();
    };
    bytes.resize(size, 0);
    input.captured = true;
    bytes.as_mut_ptr()
}

/// # Safety
/// meta is readable UTF-8 JSON; jpeg (if nonempty) points to valid JPEG bytes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn wcam_panel_send(
    panel: *mut Panel,
    meta: *const u8,
    meta_len: usize,
    jpeg: *const u8,
    len: usize,
) {
    if panel.is_null() || meta.is_null() {
        return;
    }
    let p = unsafe { &mut *panel };
    let Some(input) = p.pending.take() else {
        return;
    };
    let mut data = Vec::with_capacity(4 + meta_len + len);
    data.extend_from_slice(&(meta_len as u32).to_le_bytes());
    data.extend_from_slice(unsafe { std::slice::from_raw_parts(meta, meta_len) });
    if !jpeg.is_null() && len > 0 {
        data.extend_from_slice(unsafe { std::slice::from_raw_parts(jpeg, len) });
    }
    let mut pixels = input.buffer.unwrap_or_default();
    if !input.captured {
        // Keep capacity in the stream even for a metadata-only update.
        pixels.clear();
    }
    let _ = input.reply.try_send(Reply {
        packet: data,
        pixels,
    });
}

/// # Safety
/// panel is null or a handle returned by start. Call exactly once per handle.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn wcam_panel_stop(panel: *mut Panel) {
    if !panel.is_null() {
        let mut p = unsafe { Box::from_raw(panel) };
        p.stop.store(true, Ordering::Release);
        p.pending = None;
        // A stalled local client must not block shutdown. The worker only
        // owns Rust data, never a pointer to a destroyed C++ window.
        if let Some(w) = p.worker.take() {
            for _ in 0..12 {
                if w.is_finished() {
                    let _ = w.join();
                    break;
                }
                thread::sleep(Duration::from_millis(10));
            }
        }
    }
}
