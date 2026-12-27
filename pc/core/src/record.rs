//! Recording the PC microphone into a WAV file, with the PC clock time of its samples so the
//! sound can be lined up with the phone's video afterwards (see align.rs).
//!
//! Next to `x.wav` goes `x.wav.json` (rewritten every 10 s and at the end):
//! `{"rate", "channels", "frames", "points": [[frame, pcNs], ...], "gaps"}` where every point says
//! when (PC clock, ns) that frame was captured; there is about one point a second.

use std::path::PathBuf;
use std::time::{Duration, Instant};

use serde_json::{Value, json};

use crate::clock;
use crate::wav::WavWriter;

/// Silence is inserted for gaps longer than this (device unplugged, driver glitches).
const GAP_NS: i64 = 20_000_000;

pub struct Recording {
    pub id: String,
    path: PathBuf,
    writer: Option<WavWriter>,
    points: Vec<(u64, i64)>,
    next_point_ns: i64,
    /// PC clock time just after the last packet (to find gaps).
    last_end_ns: Option<i64>,
    gaps: u32,
    error: Option<String>,
    last_saved: Instant,
}

impl Recording {
    pub fn new(id: String, path: PathBuf) -> Recording {
        Recording {
            id,
            path,
            writer: None,
            points: Vec::new(),
            next_point_ns: i64::MIN,
            last_end_ns: None,
            gaps: 0,
            error: None,
            last_saved: Instant::now(),
        }
    }

    /// A packet of `samples` (interleaved, `channels` per frame) whose first frame was captured
    /// at `start_ns` on the PC clock.
    pub fn packet(&mut self, rate: u32, channels: u16, start_ns: i64, samples: &[f32]) {
        if self.error.is_some() || channels == 0 || rate == 0 {
            return;
        }
        if self.writer.is_none() {
            if let Some(dir) = self.path.parent() {
                let _ = std::fs::create_dir_all(dir);
            }
            match WavWriter::create(&self.path, rate, channels) {
                Ok(w) => self.writer = Some(w),
                Err(e) => {
                    self.error = Some(format!("无法保存电脑录音（{e}）"));
                    return;
                }
            }
        }
        let w = self.writer.as_mut().expect("created above");
        if w.rate() != rate || w.channels() != channels {
            self.error = Some("录音时麦克风换了，电脑录音只录到这里。".into());
            return;
        }
        let frames = (samples.len() / usize::from(channels)) as u64;
        let mut force_point = self.points.is_empty();
        if let Some(end) = self.last_end_ns {
            let gap = start_ns - end;
            if gap > GAP_NS {
                // Keep the file in step with time: the missing part becomes silence.
                let missing = (gap as i128 * i128::from(rate) / 1_000_000_000) as u64;
                if w.write_silence(missing).is_err() {
                    self.error = Some("保存电脑录音时出错（磁盘满了？）".into());
                    return;
                }
                self.gaps += 1;
                force_point = true;
            }
        }
        if force_point || start_ns >= self.next_point_ns {
            self.points.push((w.frames(), start_ns));
            self.next_point_ns = start_ns + 1_000_000_000;
        }
        for frame in samples.chunks_exact(usize::from(channels)) {
            if w.write_frame(frame).is_err() {
                self.error = Some("保存电脑录音时出错（磁盘满了？）".into());
                return;
            }
        }
        self.last_end_ns = Some(start_ns + (frames as i128 * 1_000_000_000 / i128::from(rate)) as i64);
        if self.last_saved.elapsed() >= Duration::from_secs(10) {
            self.last_saved = Instant::now();
            self.save_timing();
        }
    }

    fn timing(&self) -> Value {
        let (rate, channels, frames) = self.writer.as_ref().map_or((0, 0, 0), |w| (w.rate(), w.channels(), w.frames()));
        json!({"rate": rate, "channels": channels, "frames": frames, "points": self.points, "gaps": self.gaps})
    }

    fn timing_path(&self) -> PathBuf {
        let mut p = self.path.clone().into_os_string();
        p.push(".json");
        PathBuf::from(p)
    }

    fn save_timing(&self) {
        let _ = std::fs::write(self.timing_path(), self.timing().to_string());
    }

    /// Closes the file; the event for the app ("audioRecorded").
    pub fn finish(mut self) -> Value {
        let mut frames = 0;
        let (mut rate, mut channels) = (0, 0);
        if let Some(w) = self.writer.take() {
            rate = w.rate();
            channels = w.channels();
            match w.finish() {
                Ok(f) => frames = f,
                Err(e) => self.error = Some(format!("保存电脑录音时出错（{e}）")),
            }
        }
        let timing = json!({"rate": rate, "channels": channels, "frames": frames, "points": self.points, "gaps": self.gaps});
        let _ = std::fs::write(self.timing_path(), timing.to_string());
        let seconds = if rate > 0 { frames as f64 / f64::from(rate) } else { 0.0 };
        let mut ev = json!({
            "type": "audioRecorded", "id": self.id, "path": self.path.to_string_lossy(),
            "frames": frames, "rate": rate, "channels": channels, "seconds": seconds, "gaps": self.gaps,
        });
        if frames == 0 && self.error.is_none() {
            self.error = Some("电脑没有录到声音（麦克风没有声音数据）。".into());
        }
        if let Some(e) = self.error {
            ev["error"] = json!(e);
        }
        ev
    }
}

/// PC clock time of a packet's first frame: the QPC position from WASAPI (100 ns units), or
/// "now minus the packet length" when the driver does not give one.
pub fn packet_start_ns(qpc_100ns: u64, frames: u32, rate: u32) -> i64 {
    if qpc_100ns > 0 {
        (qpc_100ns as i64).saturating_mul(100)
    } else {
        clock::now_ns() - (i64::from(frames) * 1_000_000_000 / i64::from(rate.max(1)))
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::wav::WavReader;

    #[test]
    fn records_with_timing_and_fills_gaps() {
        let path = std::env::temp_dir().join(format!("wcam-rec-{}.wav", std::process::id()));
        let mut r = Recording::new("t1".into(), path.clone());
        let rate = 48_000;
        let ms = 1_000_000i64;
        // 10 ms packets: 480 frames of stereo.
        let packet = vec![0.5f32; 960];
        let t0 = 5_000 * ms;
        for i in 0..150 {
            r.packet(rate, 2, t0 + i * 10 * ms, &packet); // 1.5 s
        }
        // 100 ms gap, then more.
        for i in 0..10 {
            r.packet(rate, 2, t0 + 1_600 * ms + i * 10 * ms, &packet);
        }
        let ev = r.finish();
        assert!(ev.get("error").is_none(), "{ev}");
        assert_eq!(ev["gaps"], 1);
        // 150 + 10 packets of 480 frames, plus 100 ms of silence.
        assert_eq!(ev["frames"], 160 * 480 + 4_800);
        let timing: Value = serde_json::from_slice(&std::fs::read(format!("{}.json", path.display())).unwrap()).unwrap();
        let points = timing["points"].as_array().unwrap();
        assert_eq!(points[0], json!([0, t0]));
        assert_eq!(points[1], json!([48_000, t0 + 1_000 * ms]));
        // After the gap: the first frame after the silence, at its real time.
        assert_eq!(points.last().unwrap(), &json!([150 * 480 + 4_800, t0 + 1_600 * ms]));
        let wav = WavReader::open(&path).unwrap();
        assert_eq!(wav.frames(), 160 * 480 + 4_800);
        std::fs::remove_file(&path).unwrap();
        std::fs::remove_file(format!("{}.json", path.display())).unwrap();
    }

    #[test]
    fn format_change_ends_the_recording() {
        let path = std::env::temp_dir().join(format!("wcam-rec2-{}.wav", std::process::id()));
        let mut r = Recording::new("t2".into(), path.clone());
        r.packet(48_000, 1, 1_000_000_000, &[0.1; 480]);
        r.packet(44_100, 1, 1_010_000_000, &[0.1; 441]);
        let ev = r.finish();
        assert_eq!(ev["frames"], 480);
        assert!(ev["error"].as_str().unwrap().contains("换了"));
        std::fs::remove_file(&path).unwrap();
        std::fs::remove_file(format!("{}.json", path.display())).unwrap();
    }

    #[test]
    fn qpc_positions_become_nanoseconds() {
        assert_eq!(packet_start_ns(12_345, 480, 48_000), 1_234_500);
        let now = clock::now_ns();
        let est = packet_start_ns(0, 480, 48_000);
        assert!((est - (now - 10_000_000)).abs() < 50_000_000);
    }
}
