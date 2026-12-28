//! The core: a manager thread that finds and connects to the phone, the connection's reader and
//! writer threads, the microphone thread, a file transfer thread, and the event queue the C++
//! app reads.

use std::collections::VecDeque;
use std::ffi::c_void;
use std::net::{Shutdown, TcpStream};
use std::path::PathBuf;
use std::sync::atomic::{AtomicBool, AtomicI64, Ordering};
use std::sync::mpsc::{self, Receiver, RecvTimeoutError, Sender};
use std::sync::{Arc, Mutex};
use std::thread::JoinHandle;
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};

use serde_json::{Value, json};

use crate::audio::{self, AudioCmd, Levels};
use crate::clock::{self, ClockSync};
use crate::http;
use crate::net::{self, ConnectError, FRAME_JSON, FRAME_VIDEO, Found};
use crate::store::Store;

pub type WakeFn = unsafe extern "C" fn(user: *mut c_void);
pub type VideoFn =
    unsafe extern "C" fn(user: *mut c_void, data: *const u8, len: usize, pts_us: i64, capture_pc_ns: i64, flags: u32);

const CLIENT: &str = concat!("WirelessCam PC ", env!("CARGO_PKG_VERSION"));
const MAX_EVENTS: usize = 4000;

struct Callbacks {
    user: *mut c_void,
    wake: Option<WakeFn>,
    video: Option<VideoFn>,
}

// SAFETY: the C++ side promises its callbacks may be called from any thread.
unsafe impl Send for Callbacks {}
unsafe impl Sync for Callbacks {}

/// State shared by all threads.
pub struct Shared {
    events: Mutex<VecDeque<String>>,
    cb: Callbacks,
    pub levels: Levels,
    clock: Mutex<ClockSync>,
    /// Best estimate of phone MONOTONIC − PC clock, valid when `offset_valid`.
    offset_ns: AtomicI64,
    offset_valid: AtomicBool,
    /// Phone BOOTTIME − MONOTONIC (preview timestamps are BOOTTIME).
    boot_minus_mono_ns: AtomicI64,
    /// The connected phone's file server, for the transfer thread.
    http: Mutex<Option<(u64, http::Target)>>,
    quitting: AtomicBool,
}

impl Shared {
    fn new(cb: Callbacks) -> Self {
        Self {
            events: Mutex::new(VecDeque::new()),
            cb,
            levels: Levels::default(),
            clock: Mutex::new(ClockSync::default()),
            offset_ns: AtomicI64::new(0),
            offset_valid: AtomicBool::new(false),
            boot_minus_mono_ns: AtomicI64::new(0),
            http: Mutex::new(None),
            quitting: AtomicBool::new(false),
        }
    }

    pub fn emit(&self, v: Value) {
        self.emit_text(v.to_string());
    }

    fn emit_text(&self, text: String) {
        let first = {
            let mut q = self.events.lock().unwrap();
            q.push_back(text);
            while q.len() > MAX_EVENTS {
                q.pop_front();
            }
            q.len() == 1
        };
        if first {
            if let Some(wake) = self.cb.wake {
                // SAFETY: the C++ side keeps `user` valid until the core is stopped.
                unsafe { wake(self.cb.user) };
            }
        }
    }

    pub fn next_event(&self) -> Option<String> {
        self.events.lock().unwrap().pop_front()
    }

    pub fn log(&self, message: impl Into<String>) {
        self.emit(json!({"type": "log", "message": message.into()}));
    }

    /// PC clock time of a phone BOOTTIME timestamp, or 0 while the clocks are not synchronized.
    fn boot_to_pc_ns(&self, boot_us: i64) -> i64 {
        if !self.offset_valid.load(Ordering::Relaxed) {
            return 0;
        }
        let mono = boot_us * 1000 - self.boot_minus_mono_ns.load(Ordering::Relaxed);
        mono - self.offset_ns.load(Ordering::Relaxed)
    }

    fn video(&self, data: &[u8], pts_us: i64, flags: u8) {
        if let Some(video) = self.cb.video {
            let pc = self.boot_to_pc_ns(pts_us);
            // SAFETY: data is valid for the duration of the call; see emit_text for `user`.
            unsafe { video(self.cb.user, data.as_ptr(), data.len(), pts_us, pc, u32::from(flags)) };
        }
    }

    fn reset_clock(&self) {
        self.clock.lock().unwrap().clear();
        self.offset_valid.store(false, Ordering::Relaxed);
    }
}

enum Cmd {
    Discover,
    Connect { ip: String, pin: String },
    Disconnect,
    Send(Value),
    Forget(String),
    Quit,
    // From the manager's helper threads:
    Discovered(Vec<Found>),
    ConnectDone { attempt: u64, ip: String, name: String, result: Result<(TcpStream, Value), ConnectError>, by_user: bool },
    Lost { id: u64, message: String, bye: bool },
}

struct Conn {
    id: u64,
    stream: TcpStream,
    writer: Sender<Vec<u8>>,
    closing: Arc<AtomicBool>,
    threads: Vec<JoinHandle<()>>,
}

impl Conn {
    fn close(self) {
        self.closing.store(true, Ordering::Relaxed);
        let _ = self.stream.shutdown(Shutdown::Both);
        drop(self.writer);
        for t in self.threads {
            let _ = t.join();
        }
    }

    fn send(&self, v: &Value) -> bool {
        let mut frame = Vec::new();
        let _ = net::write_frame(&mut frame, FRAME_JSON, v.to_string().as_bytes());
        self.writer.send(frame).is_ok()
    }
}

enum Transfer {
    Download { file: String, dest: PathBuf },
    Delete { file: String },
    List,
}

pub struct Core {
    tx: Sender<Cmd>,
    audio_tx: Sender<AudioCmd>,
    transfer_tx: Option<Sender<(u64, Transfer)>>,
    manager: Option<JoinHandle<()>>,
    audio: Option<JoinHandle<()>>,
    transfer: Option<JoinHandle<()>>,
    pub shared: Arc<Shared>,
    store: Arc<Mutex<Store>>,
}

impl Core {
    /// Starts the core. `data_dir` holds `state.json`; None keeps nothing on disk (tests).
    pub fn start(data_dir: Option<PathBuf>, user: *mut c_void, wake: Option<WakeFn>, video: Option<VideoFn>) -> Core {
        let shared = Arc::new(Shared::new(Callbacks { user, wake, video }));
        let store = Arc::new(Mutex::new(Store::load(data_dir.as_deref())));
        let (tx, rx) = mpsc::channel();
        let (audio_tx, audio_rx) = mpsc::channel();
        let mic = store.lock().unwrap().mic_device.clone();
        let audio = {
            let shared = shared.clone();
            std::thread::Builder::new().name("wcam-audio".into()).spawn(move || audio::run(shared, audio_rx, mic)).ok()
        };
        let manager = {
            let (shared, store, tx2) = (shared.clone(), store.clone(), tx.clone());
            std::thread::Builder::new()
                .name("wcam-manager".into())
                .spawn(move || Manager::new(shared, store, tx2).run(rx))
                .ok()
        };
        let (transfer_tx, transfer_rx) = mpsc::channel();
        let transfer = {
            let shared = shared.clone();
            std::thread::Builder::new().name("wcam-transfer".into()).spawn(move || transfer_loop(shared, transfer_rx)).ok()
        };
        Core { tx, audio_tx, transfer_tx: Some(transfer_tx), manager, audio, transfer, shared, store }
    }

    /// Handles a command from the app (JSON, see lib.rs).
    pub fn command(&self, text: &str) {
        let Ok(v) = serde_json::from_str::<Value>(text) else {
            self.shared.log(format!("bad command: {text}"));
            return;
        };
        let s = |k: &str| v[k].as_str().unwrap_or_default().to_string();
        let cmd = match v["cmd"].as_str().unwrap_or_default() {
            "discover" => Cmd::Discover,
            "connect" => Cmd::Connect { ip: s("ip"), pin: s("pin") },
            "disconnect" => Cmd::Disconnect,
            "send" => Cmd::Send(v["msg"].clone()),
            "forget" => Cmd::Forget(s("ip")),
            "micDevice" => {
                let id = s("id");
                {
                    let mut st = self.store.lock().unwrap();
                    st.mic_device = id.clone();
                    st.save();
                }
                let _ = self.audio_tx.send(AudioCmd::Select(id));
                return;
            }
            "micRefresh" => {
                let _ = self.audio_tx.send(AudioCmd::Refresh);
                return;
            }
            "recordAudio" => {
                let _ = self.audio_tx.send(AudioCmd::StartRecord { id: s("id"), path: PathBuf::from(s("path")) });
                return;
            }
            "stopAudio" => {
                let _ = self.audio_tx.send(AudioCmd::StopRecord { id: s("id") });
                return;
            }
            "download" | "deleteFile" | "listFiles" => {
                let job = match v["cmd"].as_str().unwrap_or_default() {
                    "download" => Transfer::Download { file: s("file"), dest: PathBuf::from(s("dest")) },
                    "deleteFile" => Transfer::Delete { file: s("file") },
                    _ => Transfer::List,
                };
                if let Some(t) = &self.transfer_tx {
                    // Commands can wait behind a long transfer. Never replay them on the next phone.
                    let session = v["connectionId"].as_u64().unwrap_or_else(|| {
                        self.shared.http.lock().unwrap().as_ref().map_or(0, |(id, _)| *id)
                    });
                    let _ = t.send((session, job));
                }
                return;
            }
            other => {
                self.shared.log(format!("unknown command: {other}"));
                return;
            }
        };
        let _ = self.tx.send(cmd);
    }

    /// Stops all threads. No callbacks are made after this returns.
    pub fn stop(mut self) {
        self.shared.quitting.store(true, Ordering::Relaxed);
        let _ = self.tx.send(Cmd::Quit);
        let _ = self.audio_tx.send(AudioCmd::Quit);
        self.transfer_tx = None; // ends the transfer thread once its current job stops
        for t in [self.manager.take(), self.audio.take(), self.transfer.take()].into_iter().flatten() {
            let _ = t.join();
        }
    }
}

fn now_ms() -> i64 {
    SystemTime::now().duration_since(UNIX_EPOCH).map(|d| d.as_millis() as i64).unwrap_or(0)
}

/// Extra addresses to ask during discovery, from WCAM_DISCOVER_EXTRA (comma separated; tests).
fn extra_targets() -> Vec<String> {
    std::env::var("WCAM_DISCOVER_EXTRA")
        .map(|v| v.split(',').map(|s| s.trim().to_string()).filter(|s| !s.is_empty()).collect())
        .unwrap_or_default()
}

struct Manager {
    shared: Arc<Shared>,
    store: Arc<Mutex<Store>>,
    tx: Sender<Cmd>,
    conn: Option<Conn>,
    next_id: u64,
    // A disconnect or a newer request invalidates any handshake still running on another thread.
    connecting: Option<u64>,
    discovering: bool,
    /// Connect by itself to a paired phone, and reconnect after the connection drops.
    auto: bool,
    /// Addresses that asked for a pairing code; not tried automatically until the user acts.
    need_pin: Vec<String>,
    // An explicit click on a remembered, currently offline phone waits for its installation
    // to reappear. Never dial its former address or silently switch to a different phone.
    requested_hint: Option<String>,
    found: Vec<Found>,
    next_discovery: Instant,
    rounds: u32,
    helpers: Vec<JoinHandle<()>>,
}

impl Manager {
    fn new(shared: Arc<Shared>, store: Arc<Mutex<Store>>, tx: Sender<Cmd>) -> Manager {
        Manager {
            shared,
            store,
            tx,
            conn: None,
            next_id: 1,
            connecting: None,
            discovering: false,
            auto: true,
            need_pin: Vec::new(),
            requested_hint: None,
            found: Vec::new(),
            next_discovery: Instant::now(),
            rounds: 0,
            helpers: Vec::new(),
        }
    }

    fn run(mut self, rx: Receiver<Cmd>) {
        self.state("searching", "", "");
        loop {
            if self.conn.is_none() && self.connecting.is_none() && !self.discovering && Instant::now() >= self.next_discovery {
                self.start_discovery();
            }
            let wait = self.next_discovery.saturating_duration_since(Instant::now()).max(Duration::from_millis(50));
            match rx.recv_timeout(wait.min(Duration::from_secs(1))) {
                Ok(Cmd::Quit) | Err(RecvTimeoutError::Disconnected) => break,
                Ok(cmd) => self.handle(cmd),
                Err(RecvTimeoutError::Timeout) => {}
            }
            self.helpers.retain(|h| !h.is_finished());
        }
        if let Some(c) = self.conn.take() {
            c.close();
        }
        for h in self.helpers.drain(..) {
            let _ = h.join();
        }
    }

    fn state(&self, state: &str, ip: &str, message: &str) {
        self.shared.emit(json!({"type": "connState", "state": state, "ip": ip, "message": message}));
    }

    fn start_discovery(&mut self) {
        self.discovering = true;
        self.rounds += 1;
        let mut extra = extra_targets();
        extra.extend(self.store.lock().unwrap().phones.iter().map(|p| p.ip.clone()));
        let tx = self.tx.clone();
        let shared = self.shared.clone();
        if let Ok(h) = std::thread::Builder::new().name("wcam-discover".into()).spawn(move || {
            let found = net::discover(&extra, Duration::from_millis(1200)).unwrap_or_else(|e| {
                shared.log(format!("discovery failed: {e}"));
                Vec::new()
            });
            let _ = tx.send(Cmd::Discovered(found));
        }) {
            self.helpers.push(h);
        } else {
            self.discovering = false;
            self.next_discovery = Instant::now() + Duration::from_secs(3);
            self.shared.log("无法启动手机搜索线程。");
        }
    }

    fn start_connect(&mut self, ip: String, pin: String, by_user: bool) {
        let device = self.found.iter().find(|f| f.ip == ip);
        let name = device.map(|f| f.name.clone()).unwrap_or_default();
        let port = device.map_or(net::CONTROL_PORT, |f| f.control_port);
        let hint = device.map_or("", |f| f.hint.as_str());
        let token = if pin.is_empty() {
            self.store.lock().unwrap().paired(&ip, &name, hint).map(|p| p.token.clone()).unwrap_or_default()
        } else {
            String::new()
        };
        let attempt = self.next_id;
        self.next_id += 1;
        self.connecting = Some(attempt);
        self.state("connecting", &ip, "");
        let tx = self.tx.clone();
        if let Ok(h) = std::thread::Builder::new().name("wcam-connect".into()).spawn(move || {
            let result = net::connect(&ip, port, &token, &pin, CLIENT);
            let _ = tx.send(Cmd::ConnectDone { attempt, ip, name, result, by_user });
        }) {
            self.helpers.push(h);
        } else {
            self.connecting = None;
            self.next_discovery = Instant::now() + Duration::from_secs(3);
            self.state("searching", "", "无法启动连接线程，稍后重试。");
        }
    }

    fn phones_event(&self) {
        let store = self.store.lock().unwrap();
        let mut list: Vec<Value> = self
            .found
            .iter()
            .map(|f| {
                json!({"ip": f.ip, "name": f.name, "version": f.version, "online": true,
                       "paired": store.paired(&f.ip, &f.name, &f.hint).is_some()})
            })
            .collect();
        for p in &store.phones {
            if !self.found.iter().any(|f| f.ip == p.ip || (!f.hint.is_empty() && f.hint == p.hint)) {
                list.push(json!({"ip": p.ip, "name": p.name, "version": "", "online": false, "paired": true}));
            }
        }
        self.shared.emit(json!({"type": "phones", "phones": list}));
    }

    fn handle(&mut self, cmd: Cmd) {
        match cmd {
            Cmd::Discover => {
                self.next_discovery = Instant::now();
            }
            Cmd::Connect { ip, pin } => {
                if let Some(c) = self.conn.take() {
                    c.close();
                    self.shared.reset_clock();
                    *self.shared.http.lock().unwrap() = None;
                    self.shared.emit(json!({"type": "disconnected", "byUser": true}));
                }
                self.need_pin.retain(|x| *x != ip);
                self.auto = true;
                self.requested_hint = None;
                if pin.is_empty() && !self.found.iter().any(|f| f.ip == ip) {
                    let st = self.store.lock().unwrap();
                    self.requested_hint = st.phones.iter()
                        .find(|p| p.ip == ip && !p.hint.is_empty())
                        .map(|p| p.hint.clone());
                }
                if self.requested_hint.is_some() {
                    self.connecting = None;
                    self.next_discovery = Instant::now();
                    self.state("searching", "", "正在查找已配对手机的当前地址…");
                } else {
                    self.start_connect(ip, pin, true);
                }
            }
            Cmd::Disconnect => {
                self.requested_hint = None;
                self.auto = false;
                self.connecting = None;
                if let Some(c) = self.conn.take() {
                    c.close();
                    self.shared.reset_clock();
                    *self.shared.http.lock().unwrap() = None;
                    self.shared.emit(json!({"type": "disconnected", "message": "已断开连接。", "byUser": true}));
                }
                self.state("idle", "", "");
                self.next_discovery = Instant::now();
            }
            Cmd::Send(msg) => {
                let sent = self.conn.as_ref().is_some_and(|c| c.send(&msg));
                if !sent {
                    self.shared.emit(json!({"type": "error", "code": "offline", "message": "还没有连接手机。"}));
                }
            }
            Cmd::Forget(ip) => {
                let mut st = self.store.lock().unwrap();
                let hint = self.found.iter().find(|f| f.ip == ip).map_or("", |f| f.hint.as_str());
                st.forget(&ip, hint);
                if self.requested_hint.as_ref().is_some_and(|id| !st.phones.iter().any(|p| p.hint == *id)) {
                    self.requested_hint = None;
                }
                st.save();
                drop(st);
                self.phones_event();
            }
            Cmd::Discovered(found) => {
                self.discovering = false;
                self.found = found;
                self.phones_event();
                self.next_discovery = Instant::now() + Duration::from_secs(3);
                if self.conn.is_some() || self.connecting.is_some() || !self.auto {
                    return;
                }
                // Connect by itself to a phone we have a token for.
                let target = {
                    let st = self.store.lock().unwrap();
                    self.found
                        .iter()
                        .filter(|f| !self.need_pin.contains(&f.ip))
                        .filter(|f| self.requested_hint.as_ref().is_none_or(|id| *id == f.hint))
                        .filter_map(|f| st.paired(&f.ip, &f.name, &f.hint).map(|p| (p.last_ms, f)))
                        .max_by_key(|(last, _)| *last)
                        .map(|(_, f)| f.ip.clone())
                        // Only old clients lack an installation hint. Do not override a conflicting reply.
                        .or_else(|| {
                            st.last()
                                .filter(|_| self.requested_hint.is_none())
                                .filter(|p| p.hint.is_empty() && self.rounds % 2 == 0 && !self.need_pin.contains(&p.ip))
                                .filter(|p| !self.found.iter().any(|f| f.ip == p.ip))
                                .map(|p| p.ip.clone())
                        })
                };
                match target {
                    Some(ip) => self.start_connect(ip, String::new(), false),
                    None if self.requested_hint.is_some() => {
                        self.state("searching", "", "正在等待这台手机上线，请打开手机端。")
                    }
                    None => self.state("searching", "", ""),
                }
            }
            Cmd::ConnectDone { attempt, ip, name, result, by_user } => {
                if self.connecting != Some(attempt) {
                    return;
                }
                self.connecting = None;
                match result {
                    Ok((stream, welcome)) => self.connected(ip, name, stream, welcome),
                    Err(ConnectError::Refused { code, message }) => {
                        if code == "auth" || code == "pin_required" {
                            if !self.need_pin.contains(&ip) {
                                self.need_pin.push(ip.clone());
                            }
                            self.shared.emit(json!({"type": "needPin", "ip": ip, "name": name, "code": code, "message": message,
                                                    "wrongPin": by_user && code == "auth"}));
                        } else {
                            self.shared.emit(json!({"type": "connectFailed", "ip": ip, "message": message, "byUser": by_user}));
                        }
                        self.state("searching", "", "");
                        self.next_discovery = Instant::now() + Duration::from_secs(3);
                    }
                    Err(ConnectError::Network(message)) => {
                        if by_user {
                            self.shared.emit(json!({"type": "connectFailed", "ip": ip, "message": message, "byUser": true}));
                        }
                        self.state("searching", "", "");
                        self.next_discovery = Instant::now() + Duration::from_secs(1);
                    }
                }
            }
            Cmd::Lost { id, message, bye } => {
                if self.conn.as_ref().is_none_or(|c| c.id != id) {
                    return; // an older connection
                }
                if let Some(c) = self.conn.take() {
                    c.close();
                }
                self.shared.reset_clock();
                *self.shared.http.lock().unwrap() = None;
                // Another computer took over: do not fight over the phone.
                self.auto = !bye;
                self.shared.emit(json!({"type": "disconnected", "message": message, "byUser": false, "bye": bye}));
                self.state(if bye { "idle" } else { "searching" }, "", &message);
                self.next_discovery = Instant::now() + Duration::from_millis(500);
            }
            Cmd::Quit => {}
        }
    }

    fn connected(&mut self, ip: String, found_name: String, stream: TcpStream, mut welcome: Value) {
        self.requested_hint = None;
        let model = welcome["device"]["model"].as_str().map(str::to_string).unwrap_or(found_name);
        let hint = net::pairing_hint(&model, &welcome);
        // A known PC gets its token back in welcome; if not, the stored one is still valid.
        let token = welcome["token"]
            .as_str()
            .filter(|t| !t.is_empty())
            .map(str::to_string)
            .or_else(|| self.store.lock().unwrap().paired(&ip, &model, &hint).map(|p| p.token.clone()))
            .unwrap_or_default();
        {
            let mut st = self.store.lock().unwrap();
            if !token.is_empty() {
                st.remember(&model, &ip, &hint, &token, now_ms());
            }
            st.save();
        }
        self.need_pin.retain(|x| *x != ip);
        if let Some(b) = welcome["bootMinusMonoNs"].as_i64() {
            self.shared.boot_minus_mono_ns.store(b, Ordering::Relaxed);
        }
        self.shared.reset_clock();
        let id = self.next_id;
        self.next_id += 1;
        let closing = Arc::new(AtomicBool::new(false));
        let (wtx, wrx) = mpsc::channel::<Vec<u8>>();
        let mut threads = Vec::new();
        match (stream.try_clone(), stream.try_clone()) {
            (Ok(reader), Ok(writer)) => {
                let (shared, tx, closing2) = (self.shared.clone(), self.tx.clone(), closing.clone());
                if let Ok(h) = std::thread::Builder::new()
                    .name("wcam-reader".into())
                    .spawn(move || read_loop(reader, shared, tx, closing2, id))
                {
                    threads.push(h);
                }
                let (shared, tx, closing2) = (self.shared.clone(), self.tx.clone(), closing.clone());
                if let Ok(h) = std::thread::Builder::new()
                    .name("wcam-writer".into())
                    .spawn(move || write_loop(writer, wrx, shared, tx, closing2, id))
                {
                    threads.push(h);
                }
            }
            _ => {
                self.shared.emit(json!({"type": "connectFailed", "ip": ip, "message": "无法建立连接。", "byUser": false}));
                return;
            }
        }
        if threads.len() != 2 {
            Conn { id, stream, writer: wtx, closing, threads }.close();
            self.state("searching", "", "连接线程未能启动，稍后重试。");
            self.next_discovery = Instant::now() + Duration::from_secs(3);
            return;
        }
        let http_port = welcome["ports"]["http"].as_u64().and_then(|p| u16::try_from(p).ok()).unwrap_or(net::HTTP_PORT);
        *self.shared.http.lock().unwrap() = Some((id, http::Target { ip: ip.clone(), port: http_port, token: token.clone() }));
        if let Some(obj) = welcome.as_object_mut() {
            obj.insert("type".into(), json!("connected"));
            obj.insert("connectionId".into(), json!(id));
            obj.insert("ip".into(), json!(ip));
            obj.remove("token");
        }
        self.shared.emit(welcome);
        self.state("connected", &ip, "");
        self.conn = Some(Conn { id, stream, writer: wtx, closing, threads });
    }
}

#[cfg(test)]
mod manager_tests {
    use super::*;

    fn manager() -> Manager {
        let shared = Arc::new(Shared::new(Callbacks { user: std::ptr::null_mut(), wake: None, video: None }));
        Manager::new(shared, Arc::new(Mutex::new(Store::load(None))), mpsc::channel().0)
    }

    #[test]
    fn moved_android_reconnects_on_a_new_address() {
        // Exercise the real hello/welcome handshake without a microphone, LAN, or user state.
        let mut m = manager();
        let (tx, rx) = mpsc::channel();
        m.tx = tx;
        let old = "192.0.2.75";
        let id = "android:123456789abc";
        m.store.lock().unwrap().remember("Phone", old, id, "test-pairing", 1);
        let peer = std::net::TcpListener::bind(("127.0.0.1", 0)).unwrap();
        let mut moved = net::parse_reply(
            br#"{"service":"wirelesscam","name":"Phone","pairingHint":"123456789ABC"}"#,
            "127.0.0.1".parse().unwrap(),
        ).unwrap();
        moved.control_port = peer.local_addr().unwrap().port();
        let other = Found { ip: old.into(), hint: "android:abababababab".into(), ..moved.clone() };
        m.handle(Cmd::Discovered(vec![other.clone()]));
        assert!(m.connecting.is_none(), "same model at the old address must not receive a credential");
        m.handle(Cmd::Discovered(vec![other, moved]));
        assert!(m.connecting.is_some());
        peer.set_nonblocking(true).unwrap();
        let limit = Instant::now() + Duration::from_secs(4);
        let mut phone = loop {
            match peer.accept() {
                Ok((stream, _)) => break stream,
                Err(e) if e.kind() == std::io::ErrorKind::WouldBlock && Instant::now() < limit => {
                    std::thread::sleep(Duration::from_millis(10));
                }
                Err(e) => panic!("no connection to the rediscovered phone: {e}"),
            }
        };
        phone.set_read_timeout(Some(Duration::from_secs(3))).unwrap();
        let (kind, bytes) = net::read_frame(&mut phone).unwrap();
        assert_eq!(kind, FRAME_JSON);
        let hello: Value = serde_json::from_slice(&bytes).unwrap();
        assert_eq!(hello["type"], "hello");
        assert_eq!(hello["token"], "test-pairing");
        assert_eq!(hello["pin"], "");
        net::write_frame(&mut phone, FRAME_JSON,
            br#"{"type":"welcome","device":{"model":"Phone"},"pairingHint":"123456789abc"}"#).unwrap();
        m.handle(rx.recv_timeout(Duration::from_secs(4)).unwrap());
        assert!(m.conn.is_some());
        {
            let st = m.store.lock().unwrap();
            assert_eq!(st.phones.len(), 1);
            assert_eq!(st.phones[0].ip, "127.0.0.1");
            assert_eq!(st.phones[0].hint, id);
        }
        m.handle(Cmd::Disconnect);
    }

    #[test]
    fn refind_offline_phone_waits_for_that_installation_only() {
        let mut m = manager();
        let old = "192.0.2.8";
        let id = "android:123456789abc";
        m.store.lock().unwrap().remember("Phone", old, id, "one", 1);
        m.store.lock().unwrap().remember("Phone", "192.0.2.9", "android:abcdabcdabcd", "two", 2);
        m.handle(Cmd::Connect { ip: old.into(), pin: String::new() });
        assert_eq!(m.requested_hint.as_deref(), Some(id));
        assert!(m.connecting.is_none());
        m.handle(Cmd::Discovered(vec![Found {
            ip: "127.0.0.1".into(), name: "Phone".into(), hint: "android:abcdabcdabcd".into(),
            control_port: 1, version: String::new(),
        }]));
        assert!(m.connecting.is_none());
        m.handle(Cmd::Disconnect);
        assert!(m.requested_hint.is_none());
        assert!(!m.auto);
    }

    #[test]
    fn queued_file_work_cannot_switch_to_a_different_phone() {
        let m = manager();
        let target = http::Target { ip: "127.0.0.1".into(), port: 1, token: String::new() };
        *m.shared.http.lock().unwrap() = Some((4, target.clone()));
        assert_eq!(transfer_target(&m.shared, 4), Some(target.clone()));
        assert_eq!(transfer_target(&m.shared, 3), None);
        *m.shared.http.lock().unwrap() = None;
        assert_eq!(transfer_target(&m.shared, 4), None);
        *m.shared.http.lock().unwrap() = Some((5, target));
        assert_eq!(transfer_target(&m.shared, 4), None);
    }

    fn late_reply(attempt: u64) -> Cmd {
        Cmd::ConnectDone {
            attempt,
            ip: "127.0.0.1".into(),
            name: String::new(),
            result: Err(ConnectError::Refused { code: "pin_required".into(), message: String::new() }),
            by_user: true,
        }
    }

    #[test]
    fn disconnect_rejects_late_handshake() {
        let mut m = manager();
        m.connecting = Some(3);
        m.handle(Cmd::Disconnect);
        m.handle(late_reply(3));
        assert!(!m.auto && m.connecting.is_none() && m.need_pin.is_empty());
        assert!(m.shared.next_event().unwrap().contains("idle"));
        assert!(m.shared.next_event().is_none());
    }

    #[test]
    fn only_current_attempt_can_request_pairing() {
        let mut m = manager();
        m.connecting = Some(4);
        m.handle(late_reply(3));
        assert_eq!(m.connecting, Some(4));
        assert!(m.shared.next_event().is_none());
        m.handle(late_reply(4));
        assert!(m.connecting.is_none());
        assert!(m.shared.next_event().unwrap().contains("needPin"));
    }
}

fn read_loop(mut stream: TcpStream, shared: Arc<Shared>, tx: Sender<Cmd>, closing: Arc<AtomicBool>, id: u64) {
    let mut bye = false;
    let message = loop {
        match net::read_frame(&mut stream) {
            Ok((FRAME_VIDEO, payload)) => {
                if let Some((flags, pts, data)) = net::parse_video(&payload) {
                    shared.video(data, pts, flags);
                }
            }
            Ok((FRAME_JSON, payload)) => {
                let Ok(text) = String::from_utf8(payload) else { continue };
                let Ok(v) = serde_json::from_str::<Value>(&text) else { continue };
                match v["type"].as_str().unwrap_or_default() {
                    "pong" => pong(&shared, &v),
                    "bye" => {
                        bye = true;
                        let m = v["message"].as_str().unwrap_or("手机已经连到另一台电脑。").to_string();
                        shared.emit_text(text);
                        break m;
                    }
                    _ => shared.emit_text(text),
                }
            }
            Ok(_) => {}
            Err(e) => break net::describe_io(&e),
        }
    };
    if !closing.load(Ordering::Relaxed) {
        let _ = tx.send(Cmd::Lost { id, message, bye });
    }
}

fn pong(shared: &Shared, v: &Value) {
    let t3 = clock::now_ns();
    let (Some(t0), Some(t1), Some(t2)) = (v["t0"].as_i64(), v["t1"].as_i64(), v["t2"].as_i64()) else { return };
    if let Some(b) = v["bootMinusMonoNs"].as_i64() {
        shared.boot_minus_mono_ns.store(b, Ordering::Relaxed);
    }
    let best = {
        let mut c = shared.clock.lock().unwrap();
        c.add(t0, t1, t2, t3);
        c.best()
    };
    if let Some(b) = best {
        shared.offset_ns.store(b.offset_ns, Ordering::Relaxed);
        shared.offset_valid.store(true, Ordering::Relaxed);
        // This exchange on its own too: the app keeps them while recording to follow the drift
        // between the two clocks.
        let rtt = (t3 - t0) - (t2 - t1);
        let offset = ((t1 - t0) + (t2 - t3)) / 2;
        shared.emit(json!({"type": "clock", "offsetNs": b.offset_ns, "bestRttNs": b.rtt_ns, "rttNs": rtt,
                           "atNs": t3, "sampleOffsetNs": offset}));
    }
}

fn write_loop(mut stream: TcpStream, rx: Receiver<Vec<u8>>, shared: Arc<Shared>, tx: Sender<Cmd>, closing: Arc<AtomicBool>, id: u64) {
    use std::io::Write;
    let mut ping_id = 0u64;
    let mut next_ping = Instant::now();
    loop {
        let frame = match rx.recv_timeout(next_ping.saturating_duration_since(Instant::now())) {
            Ok(f) => f,
            Err(RecvTimeoutError::Timeout) => {
                ping_id += 1;
                next_ping = Instant::now() + Duration::from_secs(1);
                let ping = json!({"type": "ping", "id": ping_id, "t0": clock::now_ns()});
                let mut f = Vec::new();
                let _ = net::write_frame(&mut f, FRAME_JSON, ping.to_string().as_bytes());
                f
            }
            Err(RecvTimeoutError::Disconnected) => return,
        };
        if let Err(e) = stream.write_all(&frame) {
            if !closing.load(Ordering::Relaxed) {
                shared.log(format!("send failed: {e}"));
                let _ = tx.send(Cmd::Lost { id, message: net::describe_io(&e), bye: false });
            }
            return;
        }
    }
}

fn transfer_target(shared: &Shared, id: u64) -> Option<http::Target> {
    shared.http.lock().unwrap().as_ref().filter(|(current, _)| id == *current).map(|(_, target)| target.clone())
}

/// Downloads and deletions, one at a time, on the connected phone's file server.
fn transfer_loop(shared: Arc<Shared>, rx: Receiver<(u64, Transfer)>) {
    while let Ok((id, job)) = rx.recv() {
        if shared.quitting.load(Ordering::Relaxed) {
            break;
        }
        let target = transfer_target(&shared, id);
        let cancel = &shared.quitting;
        match job {
            Transfer::Download { file, dest } => {
                let Some(t) = target else {
                    shared.emit(json!({"type": "download", "file": file, "state": "failed", "retry": true,
                                       "message": "还没有连接手机。"}));
                    continue;
                };
                let part = {
                    let mut p = dest.clone().into_os_string();
                    p.push(".part");
                    PathBuf::from(p)
                };
                if let Some(dir) = dest.parent() {
                    let _ = std::fs::create_dir_all(dir);
                }
                let have = std::fs::metadata(&part).map(|m| m.len()).unwrap_or(0);
                if have > 0 {
                    shared.log(format!("resuming {file} from {have} bytes"));
                }
                let started = Instant::now();
                let r = http::download(&t, &file, &part, cancel, |done, total| {
                    shared.emit(json!({"type": "download", "file": file, "state": "progress", "bytes": done, "total": total}));
                });
                match r.and_then(|size| {
                    std::fs::rename(&part, &dest).map(|_| size).map_err(|e| http::HttpError::Local(format!("保存文件时出错：{e}")))
                }) {
                    Ok(size) => {
                        let secs = started.elapsed().as_secs_f64().max(0.001);
                        let fetched = size.saturating_sub(have);
                        shared.log(format!("downloaded {file}: {size} bytes, {fetched} of them in {secs:.1} s ({:.1} MB/s)",
                                           fetched as f64 / secs / 1e6));
                        shared.emit(json!({"type": "download", "file": file, "state": "done", "path": dest.to_string_lossy(),
                                           "bytes": size}));
                    }
                    Err(e) => {
                        if e != http::HttpError::Cancelled {
                            shared.log(format!("download of {file} failed: {e:?}"));
                        }
                        shared.emit(json!({"type": "download", "file": file, "state": "failed", "retry": e.retry(),
                                           "message": e.message()}));
                    }
                }
            }
            Transfer::Delete { file } => {
                let r = match target {
                    Some(t) => http::delete(&t, &file),
                    None => Err(http::HttpError::Network("还没有连接手机。".into())),
                };
                match r {
                    Ok(()) => shared.emit(json!({"type": "deleted", "file": file, "ok": true})),
                    Err(e) => shared.emit(json!({"type": "deleted", "file": file, "ok": false, "retry": e.retry(),
                                                 "message": e.message()})),
                }
            }
            Transfer::List => {
                let r = match target {
                    Some(t) => http::list(&t),
                    None => Err(http::HttpError::Network("还没有连接手机。".into())),
                };
                match r {
                    Ok(files) => {
                        let list: Vec<Value> = files
                            .iter()
                            .map(|f| json!({"name": f.name, "size": f.size, "modified": f.modified_ms, "busy": f.busy}))
                            .collect();
                        shared.emit(json!({"type": "phoneFiles", "files": list, "connectionId": id}));
                    }
                    Err(e) => shared.emit(json!({"type": "phoneFiles", "error": e.message()})),
                }
            }
        }
        if shared.quitting.load(Ordering::Relaxed) {
            break;
        }
    }
}
