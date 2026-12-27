//! Producing the PC microphone sound on the video's timeline: output frame n (at `out_rate`) is
//! the recording at frame `a + b·n/out_rate` (align.rs), read with windowed-sinc interpolation.
//! Before the recording starts and after it ends the output is silent.

use std::path::Path;

use crate::wav::WavReader;

const HALF: usize = 16; // taps on each side
const PHASES: usize = 256;

/// Windowed-sinc kernel: for each phase, 2·HALF taps (normalized to a gain of 1).
struct Kernel {
    taps: Vec<f32>, // (PHASES + 1) × 2·HALF
}

impl Kernel {
    fn new(cutoff: f64) -> Kernel {
        let width = 2 * HALF;
        let mut taps = vec![0f32; (PHASES + 1) * width];
        for p in 0..=PHASES {
            let frac = p as f64 / PHASES as f64;
            let row = &mut taps[p * width..(p + 1) * width];
            let mut sum = 0.0;
            for (i, t) in row.iter_mut().enumerate() {
                // Tap i is input sample (n − HALF + 1 + i) for position n + frac.
                let x = (i as f64 - (HALF as f64 - 1.0)) - frac;
                let sinc = if x.abs() < 1e-9 { 1.0 } else { (std::f64::consts::PI * cutoff * x).sin() / (std::f64::consts::PI * x) };
                // Blackman window over ±HALF.
                let w = x / HALF as f64;
                let win = if w.abs() >= 1.0 { 0.0 } else { 0.42 + 0.5 * (std::f64::consts::PI * w).cos() + 0.08 * (2.0 * std::f64::consts::PI * w).cos() };
                let v = sinc * win;
                *t = v as f32;
                sum += v;
            }
            if sum.abs() > 1e-9 {
                for t in row.iter_mut() {
                    *t = (f64::from(*t) / sum) as f32;
                }
            }
        }
        Kernel { taps }
    }
}

pub struct Renderer {
    wav: WavReader,
    channels: usize,
    kernel: Kernel,
    /// Input frame of output frame `done`: a + step·done.
    a: f64,
    step: f64,
    done: u64,
    total: u64,
    buf: Vec<f32>,
    buf_start: i64,
    buf_frames: usize,
}

const BLOCK: usize = 65_536;

impl Renderer {
    /// `a`, `b`: the mapping (recording frames at video time 0, and per video second).
    pub fn open(path: &Path, a: f64, b: f64, out_rate: u32, out_frames: u64) -> std::io::Result<Renderer> {
        let wav = WavReader::open(path)?;
        let channels = usize::from(wav.channels());
        let step = b / f64::from(out_rate.max(1));
        // Shrinking (step > 1) needs a lower cutoff against aliasing.
        let cutoff = 0.95 * (1.0 / step).min(1.0);
        Ok(Renderer {
            wav,
            channels,
            kernel: Kernel::new(cutoff),
            a,
            step,
            done: 0,
            total: out_frames,
            buf: Vec::new(),
            buf_start: i64::MIN / 2,
            buf_frames: 0,
        })
    }

    pub fn channels(&self) -> usize {
        self.channels
    }

    /// Makes input frames [first, first + count) available in the buffer.
    fn ensure(&mut self, first: i64, count: usize) -> std::io::Result<()> {
        if first >= self.buf_start && first + count as i64 <= self.buf_start + self.buf_frames as i64 {
            return Ok(());
        }
        let len = BLOCK.max(count);
        self.buf.resize(len * self.channels, 0.0);
        self.buf.fill(0.0);
        // The part of the block that exists in the file.
        let frames = self.wav.frames() as i64;
        let (lo, hi) = (first.max(0), (first + len as i64).min(frames));
        if hi > lo {
            let off = ((lo - first) as usize) * self.channels;
            let n = ((hi - lo) as usize) * self.channels;
            self.wav.read(lo as u64, &mut self.buf[off..off + n])?;
        }
        self.buf_start = first;
        self.buf_frames = len;
        Ok(())
    }

    /// Fills `out` (interleaved) and returns the number of frames; 0 at the end.
    pub fn read(&mut self, out: &mut [f32]) -> std::io::Result<usize> {
        let ch = self.channels;
        let want = ((out.len() / ch) as u64).min(self.total - self.done) as usize;
        let width = 2 * HALF;
        for i in 0..want {
            let pos = self.a + self.step * (self.done + i as u64) as f64;
            let n = pos.floor();
            let frac = pos - n;
            let first = n as i64 - (HALF as i64 - 1);
            self.ensure(first, width)?;
            let pf = frac * PHASES as f64;
            let p = (pf as usize).min(PHASES - 1);
            let t = (pf - p as f64) as f32;
            let (k0, k1) = (&self.kernel.taps[p * width..(p + 1) * width], &self.kernel.taps[(p + 1) * width..(p + 2) * width]);
            let base = ((first - self.buf_start) as usize) * ch;
            for c in 0..ch {
                let mut acc = 0f32;
                for j in 0..width {
                    let k = k0[j] + (k1[j] - k0[j]) * t;
                    acc += k * self.buf[base + j * ch + c];
                }
                out[i * ch + c] = acc;
            }
        }
        self.done += want as u64;
        Ok(want)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::wav::WavWriter;

    #[test]
    fn follows_the_mapping() {
        let path = std::env::temp_dir().join(format!("wcam-render-{}.wav", std::process::id()));
        let rate = 48_000.0;
        let f = 1000.0; // Hz
        let mut w = WavWriter::create(&path, 48_000, 1).unwrap();
        for i in 0..48_000 * 3 {
            w.write_frame(&[(2.0 * std::f64::consts::PI * f * i as f64 / rate).sin() as f32 * 0.5]).unwrap();
        }
        w.finish().unwrap();
        // Start 0.25 s into the recording, recording frames run 100 ppm faster than output frames.
        let (a, b) = (12_000.37, 48_000.0 * (1.0 + 1e-4));
        let mut r = Renderer::open(&path, a, b, 48_000, 48_000 * 2).unwrap();
        let mut out = vec![0f32; 48_000 * 2];
        let mut got = 0;
        while got < out.len() {
            let n = r.read(&mut out[got..]).unwrap();
            if n == 0 {
                break;
            }
            got += n;
        }
        assert_eq!(got, 96_000);
        let mut worst = 0f64;
        for (n, &y) in out.iter().enumerate().skip(100).step_by(37) {
            let pos = a + b / rate * n as f64;
            let expect = (2.0 * std::f64::consts::PI * f * pos / rate).sin() * 0.5;
            worst = worst.max((f64::from(y) - expect).abs());
        }
        assert!(worst < 2e-3, "worst error {worst}");
        std::fs::remove_file(&path).unwrap();
    }

    #[test]
    fn silent_outside_the_recording() {
        let path = std::env::temp_dir().join(format!("wcam-render2-{}.wav", std::process::id()));
        let mut w = WavWriter::create(&path, 48_000, 2).unwrap();
        for _ in 0..4_800 {
            w.write_frame(&[0.5, -0.5]).unwrap();
        }
        w.finish().unwrap();
        // Video starts 0.1 s before the recording does.
        let mut r = Renderer::open(&path, -4_800.0, 48_000.0, 48_000, 14_400).unwrap();
        let mut out = vec![0f32; 14_400 * 2];
        assert_eq!(r.read(&mut out).unwrap(), 14_400);
        assert!(out[..4_000 * 2].iter().all(|&x| x == 0.0));
        assert!((out[7_000 * 2] - 0.5).abs() < 1e-3 && (out[7_000 * 2 + 1] + 0.5).abs() < 1e-3);
        assert!(out[10_000 * 2..].iter().all(|&x| x.abs() < 1e-6));
        assert_eq!(r.read(&mut out).unwrap(), 0);
        std::fs::remove_file(&path).unwrap();
    }
}
