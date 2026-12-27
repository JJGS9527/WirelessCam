//! Core logic of the wireless camera PC app, called from the C++ app through a C interface.
//! The C declarations are in `include/wcam_core.h`; keep both in sync.
//!
//! Strings cross the boundary as UTF-8. Strings returned by Rust are owned by Rust and must be
//! released with `wcam_str_free`.

use std::ffi::{c_char, c_void};

pub mod align;
pub mod audio;
pub mod clock;
pub mod engine;
pub mod h264;
pub mod http;
pub mod net;
mod panel;
pub mod record;
pub mod render;
pub mod script;
pub mod store;
pub mod wav;

/// A UTF-8 string owned by Rust.
#[repr(C)]
pub struct WcamStr {
    pub ptr: *mut u8,
    pub len: usize,
}

impl WcamStr {
    fn from_string(s: String) -> Self {
        let bytes = s.into_bytes().into_boxed_slice();
        let len = bytes.len();
        WcamStr { ptr: Box::into_raw(bytes) as *mut u8, len }
    }
}

/// Version of the core library, as a NUL-terminated static string.
#[unsafe(no_mangle)]
pub extern "C" fn wcam_core_version() -> *const c_char {
    concat!(env!("CARGO_PKG_VERSION"), "\0").as_ptr() as *const c_char
}

/// Releases a string returned by this library. Safe to call with a null pointer.
///
/// # Safety
/// `s` must come from this library and must not be used or freed again afterwards.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn wcam_str_free(s: WcamStr) {
    if !s.ptr.is_null() {
        // SAFETY: ptr/len were produced by Box::into_raw on a Box<[u8]> of exactly len bytes.
        unsafe { drop(Box::from_raw(std::ptr::slice_from_raw_parts_mut(s.ptr, s.len))) };
    }
}

/// Reads a teleprompter script from a .txt or .docx file.
///
/// Returns 0 and the text in `*out` on success. On failure returns non-zero and a Chinese error
/// message for the user in `*out`. Either way `*out` must be released with `wcam_str_free`.
///
/// # Safety
/// `path` must point to `path_len` readable bytes (UTF-8, no terminator needed) and `out` must be
/// a valid pointer to write to.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn wcam_read_script(path: *const u8, path_len: usize, out: *mut WcamStr) -> i32 {
    if path.is_null() || out.is_null() {
        return -1;
    }
    // SAFETY: the caller guarantees path points to path_len readable bytes.
    let path_bytes = unsafe { std::slice::from_raw_parts(path, path_len) };
    let result = std::panic::catch_unwind(|| {
        let path = std::str::from_utf8(path_bytes).map_err(|_| "文件路径有误。".to_string())?;
        script::read_script(std::path::Path::new(path))
    });
    let (code, text) = match result {
        Ok(Ok(text)) => (0, text),
        Ok(Err(message)) => (1, message),
        Err(_) => (2, "读取文稿时出现内部错误。".to_string()),
    };
    // SAFETY: the caller guarantees out is valid for writes.
    unsafe { out.write(WcamStr::from_string(text)) };
    code
}

// ---------------------------------------------------------------------------------------------
// The core: phone connection and microphone (see engine.rs).

/// Starts the core. `data_dir` (UTF-8, may be null) is where `state.json` is kept. `wake` is
/// called from a core thread when events are waiting (the app then calls `wcam_core_next_event`
/// on its own thread); `video` is called on the network thread for every preview frame.
///
/// # Safety
/// `data_dir` must point to `data_dir_len` bytes or be null. `user` must stay valid, and the
/// callbacks callable from any thread, until `wcam_core_stop` returns.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn wcam_core_start(
    data_dir: *const u8,
    data_dir_len: usize,
    user: *mut c_void,
    wake: Option<engine::WakeFn>,
    video: Option<engine::VideoFn>,
) -> *mut engine::Core {
    let dir = if data_dir.is_null() {
        None
    } else {
        // SAFETY: guaranteed by the caller.
        let bytes = unsafe { std::slice::from_raw_parts(data_dir, data_dir_len) };
        std::str::from_utf8(bytes).ok().map(std::path::PathBuf::from)
    };
    let started = std::panic::catch_unwind(|| engine::Core::start(dir, user, wake, video));
    match started {
        Ok(c) => Box::into_raw(Box::new(c)),
        Err(_) => std::ptr::null_mut(),
    }
}

/// Stops the core and frees it. No callbacks are made after this returns.
///
/// # Safety
/// `core` must come from `wcam_core_start` (or be null) and not be used afterwards.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn wcam_core_stop(core: *mut engine::Core) {
    if !core.is_null() {
        // SAFETY: created by Box::into_raw in wcam_core_start.
        let c = unsafe { Box::from_raw(core) };
        let _ = std::panic::catch_unwind(std::panic::AssertUnwindSafe(move || c.stop()));
    }
}

/// Sends a command (UTF-8 JSON):
/// `{"cmd":"discover"}`, `{"cmd":"connect","ip":"…","pin":"…"}`, `{"cmd":"disconnect"}`,
/// `{"cmd":"send","msg":{…phone command…}}`, `{"cmd":"forget","ip":"…"}`,
/// `{"cmd":"micDevice","id":"…"}` (empty = Windows default), `{"cmd":"micRefresh"}`.
///
/// # Safety
/// `core` must be a live core; `json` must point to `len` bytes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn wcam_core_command(core: *mut engine::Core, json: *const u8, len: usize) {
    if core.is_null() || json.is_null() {
        return;
    }
    // SAFETY: guaranteed by the caller.
    let (c, bytes) = unsafe { (&*core, std::slice::from_raw_parts(json, len)) };
    if let Ok(text) = std::str::from_utf8(bytes) {
        let _ = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| c.command(text)));
    }
}

/// Takes the next event (UTF-8 JSON) into `*out`. Returns 1 if there was one (free it with
/// `wcam_str_free`), 0 if the queue is empty.
///
/// # Safety
/// `core` must be a live core and `out` writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn wcam_core_next_event(core: *mut engine::Core, out: *mut WcamStr) -> i32 {
    if core.is_null() || out.is_null() {
        return 0;
    }
    // SAFETY: guaranteed by the caller.
    let c = unsafe { &*core };
    match c.shared.next_event() {
        Some(text) => {
            // SAFETY: out is writable.
            unsafe { out.write(WcamStr::from_string(text)) };
            1
        }
        None => 0,
    }
}

/// Current microphone levels in dBFS: peak left, peak right, RMS left, RMS right.
///
/// # Safety
/// `core` must be a live core and `out` must have room for 4 floats.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn wcam_core_mic_levels(core: *mut engine::Core, out: *mut f32) {
    if core.is_null() || out.is_null() {
        return;
    }
    // SAFETY: guaranteed by the caller.
    let c = unsafe { &*core };
    let levels = c.shared.levels.get();
    for (i, v) in levels.into_iter().enumerate() {
        // SAFETY: out has room for 4 floats.
        unsafe { out.add(i).write(v) };
    }
}

/// The PC clock used for all timestamps (performance counter, nanoseconds).
#[unsafe(no_mangle)]
pub extern "C" fn wcam_now_ns() -> i64 {
    clock::now_ns()
}

// ---------------------------------------------------------------------------------------------
// Lining up the PC recording with the phone's video (align.rs, render.rs).

/// New envelope state for a mono signal at `rate` (2000 values a second). Free it with
/// `wcam_env_free`.
#[unsafe(no_mangle)]
pub extern "C" fn wcam_env_new(rate: u32) -> *mut align::Envelope {
    Box::into_raw(Box::new(align::Envelope::new(rate)))
}

/// Feeds `n` mono samples; writes up to `cap` envelope values to `out` and returns how many.
/// `cap` should be at least n / (rate / 2000) + 2.
///
/// # Safety
/// `env` from `wcam_env_new`; `samples` has `n` floats; `out` has room for `cap` floats.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn wcam_env_push(env: *mut align::Envelope, samples: *const f32, n: usize, out: *mut f32, cap: usize) -> usize {
    if env.is_null() || samples.is_null() || out.is_null() {
        return 0;
    }
    // SAFETY: guaranteed by the caller.
    let (e, s) = unsafe { (&mut *env, std::slice::from_raw_parts(samples, n)) };
    let mut v = Vec::new();
    e.push(s, &mut v);
    let count = v.len().min(cap);
    // SAFETY: out has room for cap floats.
    unsafe { std::ptr::copy_nonoverlapping(v.as_ptr(), out, count) };
    count
}

/// # Safety
/// `env` from `wcam_env_new` (or null), not used afterwards.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn wcam_env_free(env: *mut align::Envelope) {
    if !env.is_null() {
        // SAFETY: created by Box::into_raw in wcam_env_new.
        drop(unsafe { Box::from_raw(env) });
    }
}

/// Works out where the PC recording belongs on the video's timeline. `params` (UTF-8 JSON):
/// {"wav", "t0MonoNs", "clock": [[atNs, offsetNs, rttNs], ...], "phoneStartS", "fallbackT0PcNs"};
/// `phone_env`: the envelope of the phone's own sound track. The result (JSON, see align.rs) goes
/// to `*out` (free with `wcam_str_free`). Returns 0 when it worked.
///
/// # Safety
/// `params` points to `len` bytes, `phone_env` to `env_len` floats (or is null with 0), `out` is
/// writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn wcam_align(params: *const u8, len: usize, phone_env: *const f32, env_len: usize, out: *mut WcamStr) -> i32 {
    if params.is_null() || out.is_null() {
        return -1;
    }
    // SAFETY: guaranteed by the caller.
    let (p, env) = unsafe {
        (
            std::slice::from_raw_parts(params, len),
            if phone_env.is_null() { &[][..] } else { std::slice::from_raw_parts(phone_env, env_len) },
        )
    };
    let result = std::panic::catch_unwind(|| {
        let v: serde_json::Value = serde_json::from_slice(p).unwrap_or_default();
        align::align(&v, env)
    })
    .unwrap_or_else(|_| serde_json::json!({"ok": false, "message": "对齐声音时出现内部错误。"}));
    let ok = result["ok"].as_bool() == Some(true);
    // SAFETY: out is writable.
    unsafe { out.write(WcamStr::from_string(result.to_string())) };
    if ok { 0 } else { 1 }
}

/// Opens the PC recording `path` (UTF-8) for reading on the video's timeline: output frame n is
/// recording frame a + b·n/out_rate. `out_frames` frames in total. `*channels` gets the channel
/// count. Null on failure.
///
/// # Safety
/// `path` points to `len` bytes; `channels` is writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn wcam_render_open(
    path: *const u8,
    len: usize,
    a: f64,
    b: f64,
    out_rate: u32,
    out_frames: u64,
    channels: *mut u32,
) -> *mut render::Renderer {
    if path.is_null() {
        return std::ptr::null_mut();
    }
    // SAFETY: guaranteed by the caller.
    let bytes = unsafe { std::slice::from_raw_parts(path, len) };
    let Ok(p) = std::str::from_utf8(bytes) else { return std::ptr::null_mut() };
    match render::Renderer::open(std::path::Path::new(p), a, b, out_rate, out_frames) {
        Ok(r) => {
            if !channels.is_null() {
                // SAFETY: channels is writable.
                unsafe { channels.write(r.channels() as u32) };
            }
            Box::into_raw(Box::new(r))
        }
        Err(_) => std::ptr::null_mut(),
    }
}

/// Reads up to `frames` frames (interleaved) into `out`; returns how many (0 at the end or on
/// a read error).
///
/// # Safety
/// `r` from `wcam_render_open`; `out` has room for frames × channels floats.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn wcam_render_read(r: *mut render::Renderer, out: *mut f32, frames: usize) -> usize {
    if r.is_null() || out.is_null() {
        return 0;
    }
    // SAFETY: guaranteed by the caller.
    let r = unsafe { &mut *r };
    let ch = r.channels();
    // SAFETY: out has room for frames × channels floats.
    let buf = unsafe { std::slice::from_raw_parts_mut(out, frames * ch) };
    r.read(buf).unwrap_or(0)
}

/// # Safety
/// `r` from `wcam_render_open` (or null), not used afterwards.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn wcam_render_close(r: *mut render::Renderer) {
    if !r.is_null() {
        // SAFETY: created by Box::into_raw in wcam_render_open.
        drop(unsafe { Box::from_raw(r) });
    }
}

fn give_bytes(out: *mut WcamStr, bytes: Vec<u8>) {
    let b = bytes.into_boxed_slice();
    let len = b.len();
    // SAFETY: the callers check that out is writable.
    unsafe { out.write(WcamStr { ptr: Box::into_raw(b) as *mut u8, len }) };
}

/// The ids in an H.264 SPS, PPS or slice NAL unit (no start code): -1 where the unit has none.
/// `cabac`: a PPS's entropy_coding_mode_flag. Returns 0, or -1 for a broken unit.
///
/// # Safety
/// `nal` points to `len` bytes; the outputs are writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn wcam_h264_ids(nal: *const u8, len: usize, sps: *mut i32, pps: *mut i32, cabac: *mut i32) -> i32 {
    if nal.is_null() || sps.is_null() || pps.is_null() || cabac.is_null() {
        return -1;
    }
    // SAFETY: guaranteed by the caller.
    let n = unsafe { std::slice::from_raw_parts(nal, len) };
    let Ok(ids) = h264::ids(n) else { return -1 };
    let v = |x: Option<u32>| x.map_or(-1, |x| x as i32);
    // SAFETY: guaranteed by the caller.
    unsafe {
        sps.write(v(ids.sps_id));
        pps.write(v(ids.pps_id));
        cabac.write(ids.cabac.map_or(-1, i32::from));
    }
    0
}

/// The NAL unit (no start code) with new ids (see h264::renumber; CAVLC slices only) in *out
/// (free it with wcam_str_free). Returns 0, or -1 for a broken unit.
///
/// # Safety
/// `nal` points to `len` bytes; `out` is writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn wcam_h264_renumber(nal: *const u8, len: usize, sps_id: u32, pps_id: u32, out: *mut WcamStr) -> i32 {
    if nal.is_null() || out.is_null() {
        return -1;
    }
    // SAFETY: guaranteed by the caller.
    let n = unsafe { std::slice::from_raw_parts(nal, len) };
    match h264::renumber(n, sps_id, pps_id) {
        Ok(b) => {
            give_bytes(out, b);
            0
        }
        Err(_) => -1,
    }
}

/// An avcC record with one more SPS and PPS (NAL units without start code), in *out.
///
/// # Safety
/// The pointers point to their lengths in bytes; `out` is writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn wcam_avcc_with(
    avcc: *const u8,
    len: usize,
    sps: *const u8,
    sps_len: usize,
    pps: *const u8,
    pps_len: usize,
    out: *mut WcamStr,
) -> i32 {
    if avcc.is_null() || sps.is_null() || pps.is_null() || out.is_null() {
        return -1;
    }
    // SAFETY: guaranteed by the caller.
    let (a, s, p) = unsafe {
        (std::slice::from_raw_parts(avcc, len), std::slice::from_raw_parts(sps, sps_len), std::slice::from_raw_parts(pps, pps_len))
    };
    match h264::avcc_with(a, &[s.to_vec()], &[p.to_vec()]) {
        Ok(b) => {
            give_bytes(out, b);
            0
        }
        Err(_) => -1,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn ffi_round_trip() {
        let dir = std::env::temp_dir().join(format!("wcam-ffi-test-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let file = dir.join("文稿.txt");
        std::fs::write(&file, "你好\r\n世界").unwrap();
        let path = file.to_str().unwrap();
        let mut out = WcamStr { ptr: std::ptr::null_mut(), len: 0 };
        let code = unsafe { wcam_read_script(path.as_ptr(), path.len(), &mut out) };
        assert_eq!(code, 0);
        let text = unsafe { std::str::from_utf8(std::slice::from_raw_parts(out.ptr, out.len)).unwrap().to_owned() };
        assert_eq!(text, "你好\n世界");
        unsafe { wcam_str_free(out) };

        let missing = dir.join("missing.txt");
        let missing = missing.to_str().unwrap();
        let mut out = WcamStr { ptr: std::ptr::null_mut(), len: 0 };
        let code = unsafe { wcam_read_script(missing.as_ptr(), missing.len(), &mut out) };
        assert_eq!(code, 1);
        unsafe { wcam_str_free(out) };
        std::fs::remove_dir_all(&dir).unwrap();

        let version = unsafe { std::ffi::CStr::from_ptr(wcam_core_version()) };
        assert_eq!(version.to_str().unwrap(), env!("CARGO_PKG_VERSION"));
    }

    /// Prints what the default microphone delivers for two seconds (peak and RMS, dBFS).
    #[test]
    #[ignore = "needs a microphone; run with --ignored --nocapture"]
    fn mic_levels() {
        let core = engine::Core::start(None, std::ptr::null_mut(), None, None);
        let (mut peak, mut rms) = (-100f32, -100f32);
        for _ in 0..60 {
            std::thread::sleep(std::time::Duration::from_millis(50));
            let l = core.shared.levels.get();
            peak = peak.max(l[0]).max(l[1]);
            rms = rms.max(l[2]).max(l[3]);
        }
        println!("microphone over 3 s: highest peak {peak:.1} dBFS, highest RMS {rms:.1} dBFS");
        while let Some(e) = core.shared.next_event() {
            if e.contains("microphone") || e.contains("mic") {
                println!("{e}");
            }
        }
        core.stop();
    }
}
