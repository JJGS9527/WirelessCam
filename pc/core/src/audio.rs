//! PC microphone through WASAPI (shared mode): device list, a capture thread, live levels and
//! recording to a WAV file with the PC clock time of the samples (record.rs).

use std::path::PathBuf;
use std::sync::Arc;
use std::sync::atomic::{AtomicU32, Ordering};
use std::sync::mpsc::{Receiver, TryRecvError};
use std::time::{Duration, Instant};

use serde_json::json;
use windows::Win32::Devices::FunctionDiscovery::PKEY_Device_FriendlyName;
use windows::Win32::Foundation::{CloseHandle, HANDLE};
use windows::Win32::Media::Audio::{
    AUDCLNT_BUFFERFLAGS_SILENT, AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK, DEVICE_STATE_ACTIVE,
    IAudioCaptureClient, IAudioClient, IMMDevice, IMMDeviceEnumerator, MMDeviceEnumerator, WAVEFORMATEX,
    WAVEFORMATEXTENSIBLE, eCapture, eConsole,
};
use windows::Win32::Media::KernelStreaming::WAVE_FORMAT_EXTENSIBLE;
use windows::Win32::Media::Multimedia::{KSDATAFORMAT_SUBTYPE_IEEE_FLOAT, WAVE_FORMAT_IEEE_FLOAT};
use windows::Win32::System::Com::StructuredStorage::{PropVariantClear, PropVariantToStringAlloc};
use windows::Win32::System::Com::{
    CLSCTX_ALL, COINIT_MULTITHREADED, CoCreateInstance, CoInitializeEx, CoTaskMemFree, CoUninitialize, STGM_READ,
};
use windows::Win32::System::Threading::{AvSetMmThreadCharacteristicsW, CreateEventW, WaitForSingleObject};
use windows::core::{HSTRING, PWSTR, w};

use crate::engine::Shared;
use crate::record::{self, Recording};

/// Live levels in dBFS: peak and RMS for the left and right channel, updated every 50 ms.
pub struct Levels {
    values: [AtomicU32; 4],
}

impl Default for Levels {
    fn default() -> Self {
        let silent = (-100f32).to_bits();
        Levels { values: [AtomicU32::new(silent), AtomicU32::new(silent), AtomicU32::new(silent), AtomicU32::new(silent)] }
    }
}

impl Levels {
    /// [peak L, peak R, RMS L, RMS R]
    pub fn get(&self) -> [f32; 4] {
        [0, 1, 2, 3].map(|i| f32::from_bits(self.values[i].load(Ordering::Relaxed)))
    }

    fn set(&self, peak: [f32; 2], rms: [f32; 2]) {
        for (i, v) in [peak[0], peak[1], rms[0], rms[1]].into_iter().enumerate() {
            self.values[i].store(v.to_bits(), Ordering::Relaxed);
        }
    }

    fn silence(&self) {
        self.set([-100.0; 2], [-100.0; 2]);
    }
}

pub fn to_db(amplitude: f32) -> f32 {
    if amplitude <= 1e-5 { -100.0 } else { 20.0 * amplitude.log10() }
}

/// Collects samples and publishes levels once per window.
pub struct Meter {
    window: usize,
    count: usize,
    peak: [f32; 2],
    sum_sq: [f64; 2],
}

impl Meter {
    pub fn new(sample_rate: u32) -> Meter {
        Meter { window: (sample_rate / 20).max(1) as usize, count: 0, peak: [0.0; 2], sum_sq: [0.0; 2] }
    }

    /// Feeds one frame (left, right). Returns (peak dB, RMS dB) when a window is complete.
    pub fn push(&mut self, l: f32, r: f32) -> Option<([f32; 2], [f32; 2])> {
        for (c, v) in [l, r].into_iter().enumerate() {
            self.peak[c] = self.peak[c].max(v.abs());
            self.sum_sq[c] += f64::from(v) * f64::from(v);
        }
        self.count += 1;
        if self.count < self.window {
            return None;
        }
        let n = self.count as f64;
        let out = (
            [to_db(self.peak[0]), to_db(self.peak[1])],
            [to_db((self.sum_sq[0] / n).sqrt() as f32), to_db((self.sum_sq[1] / n).sqrt() as f32)],
        );
        self.count = 0;
        self.peak = [0.0; 2];
        self.sum_sq = [0.0; 2];
        Some(out)
    }
}

#[derive(Clone, Debug, PartialEq)]
pub struct MicDevice {
    pub id: String,
    pub name: String,
}

pub enum AudioCmd {
    /// Device id to use; empty = the Windows default microphone.
    Select(String),
    Refresh,
    Quit,
    /// Start writing the microphone to `path` (WAV) until StopRecord with the same id.
    StartRecord { id: String, path: PathBuf },
    StopRecord { id: String },
}

/// Handles a command. Returns how the current capture has to end, if it has to.
fn on_cmd(cmd: AudioCmd, shared: &Shared, selected: &mut String, rec: &mut Option<Recording>) -> Option<End> {
    match cmd {
        AudioCmd::Quit => {
            if let Some(r) = rec.take() {
                shared.emit(r.finish());
            }
            Some(End::Quit)
        }
        AudioCmd::Select(id) => {
            *selected = id;
            Some(End::Restart)
        }
        AudioCmd::Refresh => Some(End::Restart),
        AudioCmd::StartRecord { id, path } => {
            if let Some(old) = rec.take() {
                shared.emit(old.finish());
            }
            shared.log(format!("recording the microphone to {}", path.display()));
            *rec = Some(Recording::new(id, path));
            None
        }
        AudioCmd::StopRecord { id } => {
            if rec.as_ref().is_some_and(|r| r.id == id) {
                if let Some(r) = rec.take() {
                    shared.emit(r.finish());
                }
            }
            None
        }
    }
}

struct Com;

impl Com {
    fn init() -> Com {
        // SAFETY: balanced by CoUninitialize in Drop on the same thread.
        let _ = unsafe { CoInitializeEx(None, COINIT_MULTITHREADED) };
        Com
    }
}

impl Drop for Com {
    fn drop(&mut self) {
        // SAFETY: matches CoInitializeEx in init().
        unsafe { CoUninitialize() };
    }
}

fn take_pwstr(p: PWSTR) -> String {
    if p.is_null() {
        return String::new();
    }
    // SAFETY: p is a NUL-terminated string allocated by COM; freed right after copying.
    let s = unsafe { p.to_string() }.unwrap_or_default();
    unsafe { CoTaskMemFree(Some(p.0 as *const _)) };
    s
}

fn device_id(d: &IMMDevice) -> String {
    // SAFETY: plain COM call.
    unsafe { d.GetId() }.map(take_pwstr).unwrap_or_default()
}

fn device_name(d: &IMMDevice) -> String {
    // SAFETY: COM calls; the PROPVARIANT is cleared after use.
    unsafe {
        let Ok(store) = d.OpenPropertyStore(STGM_READ) else { return String::new() };
        let Ok(mut value) = store.GetValue(&PKEY_Device_FriendlyName) else { return String::new() };
        let name = PropVariantToStringAlloc(&value).map(take_pwstr).unwrap_or_default();
        let _ = PropVariantClear(&mut value);
        name
    }
}

/// Active capture devices and the id of the default one.
fn list_devices(e: &IMMDeviceEnumerator) -> (Vec<MicDevice>, String) {
    let mut out = Vec::new();
    // SAFETY: plain COM calls.
    unsafe {
        if let Ok(coll) = e.EnumAudioEndpoints(eCapture, DEVICE_STATE_ACTIVE) {
            for i in 0..coll.GetCount().unwrap_or(0) {
                if let Ok(d) = coll.Item(i) {
                    out.push(MicDevice { id: device_id(&d), name: device_name(&d) });
                }
            }
        }
    }
    let default = unsafe { e.GetDefaultAudioEndpoint(eCapture, eConsole) }.map(|d| device_id(&d)).unwrap_or_default();
    (out, default)
}

fn emit_devices(shared: &Shared, devices: &[MicDevice], default: &str, selected: &str, active: Option<(&MicDevice, u32, u16)>) {
    let list: Vec<_> = devices.iter().map(|d| json!({"id": d.id, "name": d.name, "isDefault": d.id == default})).collect();
    let (active_id, active_name, rate, channels) = match active {
        Some((d, r, c)) => (d.id.as_str(), d.name.as_str(), r, c),
        None => ("", "", 0, 0),
    };
    shared.emit(json!({
        "type": "micDevices", "devices": list, "selected": selected,
        "activeId": active_id, "activeName": active_name, "sampleRate": rate, "channels": channels,
    }));
}

/// How a capture session ended.
enum End {
    Quit,
    Restart,
    Failed(String),
}

pub fn run(shared: Arc<Shared>, rx: Receiver<AudioCmd>, mut selected: String) {
    // Survives device restarts: an unplugged and replugged microphone continues the same file.
    let mut rec: Option<Recording> = None;
    let _com = Com::init();
    let mut task = 0u32;
    // SAFETY: registers this thread with the multimedia scheduler for glitch-free capture.
    let _ = unsafe { AvSetMmThreadCharacteristicsW(w!("Audio"), &mut task) };
    // SAFETY: plain COM call.
    let enumerator: IMMDeviceEnumerator = match unsafe { CoCreateInstance(&MMDeviceEnumerator, None, CLSCTX_ALL) } {
        Ok(e) => e,
        Err(e) => {
            shared.emit(json!({"type": "micError", "message": format!("无法使用麦克风（{e}）。")}));
            return;
        }
    };
    loop {
        let (devices, default) = list_devices(&enumerator);
        let wanted = if selected.is_empty() || !devices.iter().any(|d| d.id == selected) { default.clone() } else { selected.clone() };
        let Some(device) = devices.iter().find(|d| d.id == wanted).cloned() else {
            emit_devices(&shared, &devices, &default, &selected, None);
            shared.levels.silence();
            // No microphone: look again every two seconds.
            match wait_cmd(&shared, &rx, Duration::from_secs(2), &mut selected, &mut rec) {
                Some(End::Quit) => return,
                _ => continue,
            }
        };
        match capture(&shared, &enumerator, &rx, &device, &devices, &default, &mut selected, &mut rec) {
            End::Quit => return,
            End::Restart => continue,
            End::Failed(msg) => {
                shared.levels.silence();
                shared.emit(json!({"type": "micError", "message": msg}));
                if let Some(End::Quit) = wait_cmd(&shared, &rx, Duration::from_secs(2), &mut selected, &mut rec) {
                    return;
                }
            }
        }
    }
}

/// Waits up to `d` for a command and handles it.
fn wait_cmd(shared: &Shared, rx: &Receiver<AudioCmd>, d: Duration, selected: &mut String, rec: &mut Option<Recording>) -> Option<End> {
    match rx.recv_timeout(d) {
        Ok(cmd) => on_cmd(cmd, shared, selected, rec),
        Err(std::sync::mpsc::RecvTimeoutError::Disconnected) => on_cmd(AudioCmd::Quit, shared, selected, rec),
        Err(_) => None,
    }
}

struct EventHandle(HANDLE);

impl Drop for EventHandle {
    fn drop(&mut self) {
        // SAFETY: the handle came from CreateEventW.
        let _ = unsafe { CloseHandle(self.0) };
    }
}

fn capture(
    shared: &Shared,
    enumerator: &IMMDeviceEnumerator,
    rx: &Receiver<AudioCmd>,
    dev: &MicDevice,
    devices: &[MicDevice],
    default: &str,
    selected: &mut String,
    rec: &mut Option<Recording>,
) -> End {
    let fail = |what: &str, e: windows::core::Error| End::Failed(format!("麦克风“{}”无法使用（{what}：{e}）。", dev.name));
    // SAFETY: COM calls on this thread's apartment; the mix format is freed at the end.
    unsafe {
        let device = match enumerator.GetDevice(&HSTRING::from(dev.id.as_str())) {
            Ok(d) => d,
            Err(e) => return fail("打开设备", e),
        };
        let client: IAudioClient = match device.Activate(CLSCTX_ALL, None) {
            Ok(c) => c,
            Err(e) => return fail("激活", e),
        };
        let fmt_ptr = match client.GetMixFormat() {
            Ok(p) => p,
            Err(e) => return fail("读取格式", e),
        };
        let fmt: WAVEFORMATEX = std::ptr::read_unaligned(fmt_ptr);
        let tag = u32::from(fmt.wFormatTag);
        let sub_format = if tag == WAVE_FORMAT_EXTENSIBLE {
            let ext: WAVEFORMATEXTENSIBLE = std::ptr::read_unaligned(fmt_ptr as *const WAVEFORMATEXTENSIBLE);
            let guid = ext.SubFormat; // copied out: the struct is packed
            Some(guid)
        } else {
            None
        };
        let is_float = tag == WAVE_FORMAT_IEEE_FLOAT || sub_format == Some(KSDATAFORMAT_SUBTYPE_IEEE_FLOAT);
        let channels = usize::from(fmt.nChannels.max(1));
        let bits = fmt.wBitsPerSample;
        let rate = fmt.nSamplesPerSec;
        let result = (|| -> Result<End, End> {
            client
                .Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK, 200_000, 0, fmt_ptr, None)
                .map_err(|e| fail("初始化", e))?;
            let event = EventHandle(CreateEventW(None, false, false, None).map_err(|e| fail("创建事件", e))?);
            client.SetEventHandle(event.0).map_err(|e| fail("设置事件", e))?;
            let cap: IAudioCaptureClient = client.GetService().map_err(|e| fail("获取采集接口", e))?;
            client.Start().map_err(|e| fail("开始采集", e))?;
            emit_devices(shared, devices, default, selected, Some((dev, rate, channels as u16)));
            let mut meter = Meter::new(rate);
            let mut next_check = Instant::now() + Duration::from_secs(2);
            // For the log: what the first two seconds delivered (tells a muted device from a quiet room).
            let (mut frames_total, mut frames_flagged, mut max_amp, mut reported) = (0u64, 0u64, 0f32, false);
            // Recorded channels: mono stays mono, more than two are cut to the first two.
            let rec_channels: u16 = if channels > 1 { 2 } else { 1 };
            let mut rec_buf: Vec<f32> = Vec::new();
            let end = loop {
                let cmd_end = match rx.try_recv() {
                    Ok(cmd) => on_cmd(cmd, shared, selected, rec),
                    Err(TryRecvError::Disconnected) => on_cmd(AudioCmd::Quit, shared, selected, rec),
                    Err(TryRecvError::Empty) => None,
                };
                if let Some(e) = cmd_end {
                    break e;
                }
                let _ = WaitForSingleObject(event.0, 100);
                let mut lost = false;
                loop {
                    let frames_ready = match cap.GetNextPacketSize() {
                        Ok(n) => n,
                        Err(_) => {
                            lost = true; // device unplugged or reconfigured
                            break;
                        }
                    };
                    if frames_ready == 0 {
                        break;
                    }
                    let mut data: *mut u8 = std::ptr::null_mut();
                    let mut frames = 0u32;
                    let mut flags = 0u32;
                    let mut qpc = 0u64;
                    if cap.GetBuffer(&mut data, &mut frames, &mut flags, None, Some(&mut qpc)).is_err() {
                        lost = true;
                        break;
                    }
                    let start_ns = record::packet_start_ns(qpc, frames, rate);
                    rec_buf.clear();
                    let silent = flags & (AUDCLNT_BUFFERFLAGS_SILENT.0 as u32) != 0 || data.is_null();
                    frames_total += u64::from(frames);
                    if silent {
                        frames_flagged += u64::from(frames);
                    }
                    for f in 0..frames as usize {
                        let (l, r) = if silent { (0.0, 0.0) } else { frame_values(data, f, channels, bits, is_float) };
                        max_amp = max_amp.max(l.abs()).max(r.abs());
                        if let Some((peak, rms)) = meter.push(l, r) {
                            shared.levels.set(peak, rms);
                        }
                        if rec.is_some() {
                            rec_buf.push(l);
                            if rec_channels == 2 {
                                rec_buf.push(r);
                            }
                        }
                    }
                    let _ = cap.ReleaseBuffer(frames);
                    if let Some(r) = rec.as_mut() {
                        r.packet(rate, rec_channels, start_ns, &rec_buf);
                    }
                }
                if lost {
                    std::thread::sleep(Duration::from_millis(300));
                    break End::Restart;
                }
                if Instant::now() >= next_check {
                    next_check = Instant::now() + Duration::from_secs(2);
                    if !reported {
                        reported = true;
                        shared.log(format!(
                            "microphone \"{}\": {rate} Hz, {channels} ch, {bits} bit{}; first 2 s: {frames_total} frames, \
                             {frames_flagged} marked silent, highest level {:.1} dBFS",
                            dev.name,
                            if is_float { " float" } else { "" },
                            to_db(max_amp)
                        ));
                    }
                    // Device unplugged, or the Windows default changed while we follow it.
                    let (now_devices, now_default) = list_devices(enumerator);
                    if now_devices.as_slice() != devices || (selected.is_empty() && now_default != default) {
                        break End::Restart;
                    }
                }
            };
            let _ = client.Stop();
            Ok(end)
        })();
        CoTaskMemFree(Some(fmt_ptr as *const _));
        match result {
            Ok(end) | Err(end) => end,
        }
    }
}

/// Left and right sample of frame `f` (mono is used for both).
///
/// # Safety
/// `data` must hold at least `f + 1` frames of `channels` samples of `bits` bits.
unsafe fn frame_values(data: *const u8, f: usize, channels: usize, bits: u16, is_float: bool) -> (f32, f32) {
    let sample = |c: usize| -> f32 {
        let i = f * channels + c;
        // SAFETY: guaranteed by the caller.
        unsafe {
            match (is_float, bits) {
                (true, 32) => std::ptr::read_unaligned((data as *const f32).add(i)),
                (false, 16) => f32::from(std::ptr::read_unaligned((data as *const i16).add(i))) / 32768.0,
                (false, 32) => std::ptr::read_unaligned((data as *const i32).add(i)) as f32 / 2_147_483_648.0,
                (false, 24) => {
                    let p = data.add(i * 3);
                    let v = i32::from_le_bytes([0, *p, *p.add(1), *p.add(2)]);
                    v as f32 / 2_147_483_648.0
                }
                _ => 0.0,
            }
        }
    };
    let l = sample(0);
    let r = if channels > 1 { sample(1) } else { l };
    (l, r)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn decibels() {
        assert_eq!(to_db(1.0), 0.0);
        assert!((to_db(0.5) + 6.0206).abs() < 0.001);
        assert_eq!(to_db(0.0), -100.0);
    }

    #[test]
    fn meter_windows() {
        let mut m = Meter::new(48_000); // 2400 frames per window
        let mut out = None;
        for i in 0..2400 {
            let v = if i % 2 == 0 { 0.5 } else { -0.5 };
            out = m.push(v, 0.0);
        }
        let (peak, rms) = out.expect("a full window");
        assert!((peak[0] + 6.02).abs() < 0.01);
        assert!((rms[0] + 6.02).abs() < 0.01);
        assert_eq!(peak[1], -100.0);
        assert!(m.push(0.1, 0.1).is_none(), "a new window starts");
    }

    #[test]
    fn sample_formats() {
        let floats: [f32; 4] = [0.25, -0.5, 1.0, 0.0];
        let (l, r) = unsafe { frame_values(floats.as_ptr() as *const u8, 1, 2, 32, true) };
        assert_eq!((l, r), (1.0, 0.0));
        let ints: [i16; 2] = [16384, -32768];
        let (l, r) = unsafe { frame_values(ints.as_ptr() as *const u8, 0, 2, 16, false) };
        assert_eq!((l, r), (0.5, -1.0));
        let mono: [i16; 1] = [-16384];
        let (l, r) = unsafe { frame_values(mono.as_ptr() as *const u8, 0, 1, 16, false) };
        assert_eq!((l, r), (-0.5, -0.5));
    }

    #[test]
    #[ignore = "needs a microphone; run with --ignored"]
    fn lists_devices() {
        let _com = Com::init();
        let e: IMMDeviceEnumerator = unsafe { CoCreateInstance(&MMDeviceEnumerator, None, CLSCTX_ALL) }.unwrap();
        let (devices, default) = list_devices(&e);
        for d in &devices {
            println!("{} | {}{}", d.name, d.id, if d.id == default { " (default)" } else { "" });
        }
    }
}
