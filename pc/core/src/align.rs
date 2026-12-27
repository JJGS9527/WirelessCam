//! Lining up the PC microphone recording with the phone's video.
//!
//! 1. Clock model: the recording knows when (PC clock) its samples were captured (record.rs), the
//!    clock sync knows "phone MONOTONIC − PC clock" over time, and the video's time 0 is phone
//!    MONOTONIC `t0MonoNs`. Together: which PC sample belongs to video time v, as a line
//!    `frame(v) = a + b·v` (b is a little off the sample rate when the clocks drift).
//! 2. Sound: the phone also recorded the sound with its own microphone. Matching the loudness
//!    envelopes of both recordings in windows across the take corrects the clock model's
//!    constant error (device latencies) and, for long takes, its drift.
//!
//! Envelopes are 2000 values a second: speech band (one-pole high-pass 150 Hz, low-pass 4 kHz),
//! absolute value, averaged over 0.5 ms.

use std::path::Path;

use serde_json::{Value, json};

use crate::wav::WavReader;

pub const ENV_RATE: f64 = 2000.0;

/// Streaming envelope of a mono signal.
pub struct Envelope {
    hp_a: f32,
    lp_b: f32,
    hp_in: f32,
    hp_out: f32,
    lp: f32,
    acc: f32,
    count: u32,
    /// Samples consumed and values produced: value k covers samples up to (k + 1)·rate / 2000.
    n: u64,
    emitted: u64,
    rate: u64,
}

impl Envelope {
    pub fn new(rate: u32) -> Envelope {
        let dt = 1.0 / f64::from(rate.max(1));
        let rc_hp = 1.0 / (2.0 * std::f64::consts::PI * 150.0);
        let rc_lp = 1.0 / (2.0 * std::f64::consts::PI * 4000.0);
        Envelope {
            hp_a: (rc_hp / (rc_hp + dt)) as f32,
            lp_b: (dt / (rc_lp + dt)) as f32,
            hp_in: 0.0,
            hp_out: 0.0,
            lp: 0.0,
            acc: 0.0,
            count: 0,
            n: 0,
            emitted: 0,
            rate: u64::from(rate.max(1)),
        }
    }

    pub fn push(&mut self, samples: &[f32], out: &mut Vec<f32>) {
        for &x in samples {
            self.hp_out = self.hp_a * (self.hp_out + x - self.hp_in);
            self.hp_in = x;
            self.lp += self.lp_b * (self.hp_out - self.lp);
            self.acc += self.lp.abs();
            self.count += 1;
            self.n += 1;
            if self.n * (ENV_RATE as u64) / self.rate > self.emitted {
                out.push(self.acc / self.count as f32);
                self.acc = 0.0;
                self.count = 0;
                self.emitted += 1;
            }
        }
    }
}

/// `frame(v) = a + b·v`: the PC recording's frame (fractional) for video time v in seconds.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Mapping {
    pub a: f64,
    pub b: f64,
}

/// Least-squares line y = c0 + c1·x. None with fewer than two distinct x.
fn line_fit(pts: &[(f64, f64)]) -> Option<(f64, f64)> {
    let n = pts.len() as f64;
    if pts.len() < 2 {
        return None;
    }
    let mx = pts.iter().map(|p| p.0).sum::<f64>() / n;
    let my = pts.iter().map(|p| p.1).sum::<f64>() / n;
    let sxx: f64 = pts.iter().map(|p| (p.0 - mx) * (p.0 - mx)).sum();
    if sxx <= 0.0 {
        return None;
    }
    let sxy: f64 = pts.iter().map(|p| (p.0 - mx) * (p.1 - my)).sum();
    let c1 = sxy / sxx;
    Some((my - c1 * mx, c1))
}

/// Line fit, then again without points further than `tol` from the first line.
fn robust_fit(pts: &[(f64, f64)], tol: f64) -> Option<(f64, f64)> {
    let (c0, c1) = line_fit(pts)?;
    let kept: Vec<(f64, f64)> = pts.iter().copied().filter(|p| (p.1 - (c0 + c1 * p.0)).abs() <= tol).collect();
    if kept.len() >= 2 && kept.len() < pts.len() { line_fit(&kept) } else { Some((c0, c1)) }
}

fn median(mut v: Vec<f64>) -> f64 {
    v.sort_by(|a, b| a.partial_cmp(b).unwrap_or(std::cmp::Ordering::Equal));
    let n = v.len();
    if n == 0 {
        0.0
    } else if n % 2 == 1 {
        v[n / 2]
    } else {
        (v[n / 2 - 1] + v[n / 2]) / 2.0
    }
}

/// The clock model. `points`: (frame, PC ns) from the recording; `clock`: (PC ns, offset ns,
/// round trip ns) from the clock sync, offset = phone MONOTONIC − PC clock.
pub fn clock_mapping(points: &[(u64, i64)], rate: u32, clock: &[(i64, i64, i64)], t0_mono_ns: i64) -> Option<Mapping> {
    let (&(f_first, ns0), rate) = (points.first()?, f64::from(rate.max(1)));
    // PC clock -> recording frame. Gaps were filled with silence, so this is one line.
    let frame_pts: Vec<(f64, f64)> = points.iter().map(|&(f, ns)| ((ns - ns0) as f64, f as f64)).collect();
    let (f0, per_ns) = match robust_fit(&frame_pts, 0.005 * rate) {
        Some((c0, c1)) if c1 > 0.0 => (c0, c1),
        _ => (f_first as f64, rate / 1e9),
    };
    // Phone − PC clock over time: the best (shortest round trip) exchange in every 10 s.
    let mut best: Vec<(i64, i64, i64)> = Vec::new();
    for &(at, off, rtt) in clock.iter().filter(|c| c.2 >= 0) {
        let bin = at.div_euclid(10_000_000_000);
        match best.iter_mut().find(|b| b.0.div_euclid(10_000_000_000) == bin) {
            Some(b) if rtt < b.2 => *b = (at, off, rtt),
            Some(_) => {}
            None => best.push((at, off, rtt)),
        }
    }
    if best.is_empty() {
        return None;
    }
    let t_ref = best[0].0;
    let span = best.iter().map(|b| b.0).max().unwrap_or(0) - best.iter().map(|b| b.0).min().unwrap_or(0);
    let (o0, drift) = if best.len() >= 3 && span >= 30_000_000_000 {
        let pts: Vec<(f64, f64)> = best.iter().map(|b| ((b.0 - t_ref) as f64, (b.1 - best[0].1) as f64)).collect();
        match robust_fit(&pts, 3e6) {
            // More than 500 ppm is not clock drift but bad samples.
            Some((c0, c1)) if c1.abs() < 5e-4 => (best[0].1 as f64 + c0, c1),
            _ => (best.iter().min_by_key(|b| b.2).map_or(0, |b| b.1) as f64, 0.0),
        }
    } else {
        (best.iter().min_by_key(|b| b.2).map_or(0, |b| b.1) as f64, 0.0)
    };
    // PC time of video time v: pc = m − o0 − drift·(pc − t_ref), m = t0 + v·1e9.
    let pc_of = |v: f64| -> f64 { (t0_mono_ns as f64 + v * 1e9 - o0 + drift * t_ref as f64) / (1.0 + drift) };
    let frame_of = |v: f64| f0 + per_ns * (pc_of(v) - ns0 as f64);
    let a = frame_of(0.0);
    Some(Mapping { a, b: frame_of(1000.0) / 1000.0 - a / 1000.0 })
}

/// One matched window: at video time `v`, the sound says the PC frame is `lag_s` seconds later
/// than the mapping predicted; `score` is the normalized correlation (0..1).
#[derive(Clone, Copy, Debug)]
pub struct Match {
    pub v: f64,
    pub lag_s: f64,
    pub score: f32,
}

/// Normalized cross-correlation of `p` with `q[start + lag ..]` for lags in -s..=s. Missing
/// samples (outside q) count as not matching.
fn ncc(p: &[f32], q: &[f32], start: i64, s: i64) -> Vec<f32> {
    let w = p.len();
    let pm = p.iter().map(|&x| f64::from(x)).sum::<f64>() / w as f64;
    let pc: Vec<f64> = p.iter().map(|&x| f64::from(x) - pm).collect();
    let pn = pc.iter().map(|x| x * x).sum::<f64>().sqrt();
    let mut out = vec![0f32; (2 * s + 1) as usize];
    if pn <= 0.0 {
        return out;
    }
    for (idx, lag) in (-s..=s).enumerate() {
        let off = start + lag;
        if off < 0 || off as usize + w > q.len() {
            continue;
        }
        let qs = &q[off as usize..off as usize + w];
        let qm = qs.iter().map(|&x| f64::from(x)).sum::<f64>() / w as f64;
        let (mut dot, mut qq) = (0.0f64, 0.0f64);
        for (a, &b) in pc.iter().zip(qs) {
            let bc = f64::from(b) - qm;
            dot += a * bc;
            qq += bc * bc;
        }
        if qq > 0.0 {
            out[idx] = (dot / (pn * qq.sqrt())) as f32;
        }
    }
    out
}

/// Matches the phone envelope against the PC envelope in windows across the take.
/// `phone_start_s`: video time of the phone envelope's first value. `pc_rate`: the PC
/// recording's sample rate (the mapping is in its frames). `search_s`: how far from the mapping
/// to look.
pub fn match_windows(pc_env: &[f32], phone_env: &[f32], phone_start_s: f64, pc_rate: u32, m: Mapping, search_s: f64) -> Vec<Match> {
    let len = phone_env.len();
    let win = (6.0 * ENV_RATE) as usize;
    let s = (search_s * ENV_RATE).round() as i64;
    let starts: Vec<usize> = if len <= win {
        if len < (1.5 * ENV_RATE) as usize { Vec::new() } else { vec![0] }
    } else {
        let count = ((len as f64 / ENV_RATE / 10.0) as usize + 1).clamp(2, 30);
        (0..count).map(|i| i * (len - win) / (count - 1)).collect()
    };
    let w = win.min(len);
    let peak_env = phone_env.iter().copied().fold(0f32, f32::max);
    let mut out = Vec::new();
    for j0 in starts {
        let p = &phone_env[j0..j0 + w];
        // Quiet windows say nothing.
        let mean = p.iter().sum::<f32>() / w as f32;
        let var = p.iter().map(|x| (x - mean) * (x - mean)).sum::<f32>() / w as f32;
        if var.sqrt() < peak_env * 0.02 {
            continue;
        }
        let v0 = phone_start_s + j0 as f64 / ENV_RATE;
        // Where the mapping puts this window in the PC envelope (index units).
        let predicted = (m.a + m.b * v0) / f64::from(pc_rate) * ENV_RATE;
        let base = predicted.round() as i64;
        let c = ncc(p, pc_env, base, s);
        let (best_i, &best) = c.iter().enumerate().max_by(|a, b| a.1.total_cmp(b.1)).expect("lags");
        if best < 0.35 {
            continue;
        }
        // A clear peak: nothing comparable further than 100 ms away (speech repeats itself).
        let excl = (0.1 * ENV_RATE) as usize;
        let second = c
            .iter()
            .enumerate()
            .filter(|(i, _)| i.abs_diff(best_i) > excl)
            .map(|(_, &x)| x)
            .fold(f32::MIN, f32::max);
        if second > 0.8 * best || best_i == 0 || best_i + 1 == c.len() {
            continue;
        }
        let (y0, y1, y2) = (f64::from(c[best_i - 1]), f64::from(best), f64::from(c[best_i + 1]));
        let den = y0 - 2.0 * y1 + y2;
        let frac = if den.abs() > 1e-12 { (0.5 * (y0 - y2) / den).clamp(-0.5, 0.5) } else { 0.0 };
        let lag_idx = (best_i as i64 - s) as f64 + frac + (base as f64 - predicted);
        out.push(Match { v: v0 + w as f64 / 2.0 / ENV_RATE, lag_s: lag_idx / ENV_RATE, score: best });
    }
    out
}

/// The correction from the matched windows: lag(v) = c + d·v seconds, how many were used, and
/// the RMS residual in seconds. None when no window matched.
pub fn fit_matches(ms: &[Match]) -> Option<(f64, f64, usize, f64)> {
    if ms.is_empty() {
        return None;
    }
    let lags: Vec<f64> = ms.iter().map(|m| m.lag_s).collect();
    let med = median(lags.clone());
    // Windows that disagree with the majority by more than 20 ms matched the wrong thing.
    let good: Vec<(f64, f64)> = ms.iter().filter(|m| (m.lag_s - med).abs() < 0.02).map(|m| (m.v, m.lag_s)).collect();
    if good.is_empty() {
        return None;
    }
    let span = good.iter().map(|p| p.0).fold(f64::MIN, f64::max) - good.iter().map(|p| p.0).fold(f64::MAX, f64::min);
    let rms = |c: f64, d: f64, pts: &[(f64, f64)]| -> f64 {
        (pts.iter().map(|p| (p.1 - c - d * p.0).powi(2)).sum::<f64>() / pts.len() as f64).sqrt()
    };
    if good.len() >= 3 && span >= 30.0 {
        if let Some((c, d)) = robust_fit(&good, 0.003) {
            let r = rms(c, d, &good);
            if d.abs() < 5e-4 && r < 0.003 {
                return Some((c, d, good.len(), r));
            }
        }
    }
    let c = median(good.iter().map(|p| p.1).collect());
    Some((c, 0.0, good.len(), rms(c, 0.0, &good)))
}

/// Mono mix and envelope of a whole WAV file.
pub fn wav_envelope(path: &Path) -> std::io::Result<(Vec<f32>, u32, u64)> {
    let mut r = WavReader::open(path)?;
    let (ch, rate, frames) = (usize::from(r.channels()), r.rate(), r.frames());
    let mut env = Envelope::new(rate);
    let mut out = Vec::with_capacity((frames as f64 / f64::from(rate.max(1)) * ENV_RATE) as usize + 16);
    let block = 48_000usize;
    let mut buf = vec![0f32; block * ch];
    let mut mono = vec![0f32; block];
    let mut pos = 0u64;
    while pos < frames {
        let n = (frames - pos).min(block as u64) as usize;
        r.read(pos, &mut buf[..n * ch])?;
        for (i, m) in mono[..n].iter_mut().enumerate() {
            *m = buf[i * ch..(i + 1) * ch].iter().sum::<f32>() / ch as f32;
        }
        env.push(&mono[..n], &mut out);
        pos += n as u64;
    }
    Ok((out, rate, frames))
}

fn timing_points(wav: &Path) -> Vec<(u64, i64)> {
    let mut p = wav.as_os_str().to_owned();
    p.push(".json");
    let Ok(text) = std::fs::read(&p) else { return Vec::new() };
    let Ok(v) = serde_json::from_slice::<Value>(&text) else { return Vec::new() };
    v["points"]
        .as_array()
        .map(|a| a.iter().filter_map(|p| Some((p[0].as_u64()?, p[1].as_i64()?))).collect())
        .unwrap_or_default()
}

/// Everything together (the C interface wcam_align). params: {"wav", "t0MonoNs", "clock":
/// [[atNs, offsetNs, rttNs], ...], "phoneStartS", "fallbackT0PcNs", "learnedLagMs"}.
/// `learnedLagMs`: what the sound said about the clock model in earlier takes (the microphones'
/// own delays, which no clock sees); applied to the clock model before the sound is matched, so
/// a quiet take gets it too. The result's lagMs is always against the bare clock model.
pub fn align(params: &Value, phone_env: &[f32]) -> Value {
    let wav = Path::new(params["wav"].as_str().unwrap_or_default());
    let (pc_env, rate, frames) = match wav_envelope(wav) {
        Ok(x) => x,
        Err(e) => return json!({"ok": false, "message": format!("读不了电脑录音（{e}）")}),
    };
    let points = timing_points(wav);
    let clock: Vec<(i64, i64, i64)> = params["clock"]
        .as_array()
        .map(|a| a.iter().filter_map(|c| Some((c[0].as_i64()?, c[1].as_i64()?, c[2].as_i64()?))).collect())
        .unwrap_or_default();
    let t0 = params["t0MonoNs"].as_i64().unwrap_or(0);
    let mut method = "clock";
    let mut guess = if t0 != 0 { clock_mapping(&points, rate, &clock, t0) } else { None };
    let mut search = 0.5;
    if guess.is_none() {
        // No clock sync: start from when the PC heard that the recording had started, and look
        // further around it.
        let Some(&(f0, ns0)) = points.first() else {
            return json!({"ok": false, "message": "电脑录音没有时间信息。"});
        };
        let t0_pc = params["fallbackT0PcNs"].as_i64().unwrap_or(ns0);
        guess = Some(Mapping { a: f0 as f64 + (t0_pc - ns0) as f64 * f64::from(rate) / 1e9, b: f64::from(rate) });
        method = "start";
        search = 2.0;
    }
    let mut m = guess.expect("set above");
    let clock_based = method == "clock";
    let mut learned_ms = 0.0;
    if clock_based {
        learned_ms = params["learnedLagMs"].as_f64().unwrap_or(0.0);
        if !learned_ms.is_finite() || learned_ms.abs() > 200.0 {
            learned_ms = 0.0;
        }
        m.a += learned_ms / 1000.0 * f64::from(rate);
    }
    let phone_start = params["phoneStartS"].as_f64().unwrap_or(0.0);
    let matches = match_windows(&pc_env, phone_env, phone_start, rate, m, search);
    let (mut lag_ms, mut drift_ppm, mut used, mut residual_ms) = (learned_ms, 0.0, 0usize, 0.0);
    if let Some((c, d, n, r)) = fit_matches(&matches) {
        m = Mapping { a: m.a + c * f64::from(rate), b: m.b + d * f64::from(rate) };
        method = if d != 0.0 { "sound" } else if clock_based { "sound+clock" } else { "sound+start" };
        lag_ms = learned_ms + c * 1000.0;
        drift_ppm = d * 1e6;
        used = n;
        residual_ms = r * 1000.0;
    }
    json!({
        "ok": true, "a": m.a, "b": m.b, "rate": rate, "frames": frames, "method": method,
        "windows": matches.len(), "used": used, "lagMs": lag_ms, "learnedMs": learned_ms, "driftPpm": drift_ppm,
        "residualMs": residual_ms, "clockBased": clock_based,
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    fn rnd(seed: &mut u64) -> f32 {
        *seed = seed.wrapping_mul(6364136223846793005).wrapping_add(1442695040888963407);
        ((*seed >> 40) as f32 / (1u64 << 24) as f32) * 2.0 - 1.0
    }

    /// Speech-like test sound: noise in syllables of 80–300 ms with pauses, 48 kHz.
    fn speech(seconds: f64, seed: &mut u64) -> Vec<f32> {
        let n = (seconds * 48_000.0) as usize;
        let mut out = Vec::with_capacity(n);
        let (mut left, mut level) = (0usize, 0f32);
        while out.len() < n {
            if left == 0 {
                let pause = rnd(seed) > 0.4;
                left = (48_000.0 * if pause { 0.05 + 0.1 * (rnd(seed) + 1.0) } else { 0.08 + 0.11 * (rnd(seed) + 1.0) }) as usize;
                level = if pause { 0.005 } else { 0.2 + 0.15 * rnd(seed) };
            }
            out.push(level * rnd(seed));
            left -= 1;
        }
        out
    }

    /// `x` as heard `delay_s` later by a microphone whose clock runs `ppm` fast: output sample i
    /// is x at time (i / 48000) / (1 + ppm·1e-6) − delay.
    fn shifted(x: &[f32], delay_s: f64, ppm: f64, len: usize) -> Vec<f32> {
        (0..len)
            .map(|i| {
                let t = i as f64 / 48_000.0 / (1.0 + ppm * 1e-6) - delay_s;
                let pos = t * 48_000.0;
                let k = pos.floor();
                let f = (pos - k) as f32;
                let k = k as i64;
                let at = |j: i64| if j >= 0 && (j as usize) < x.len() { x[j as usize] } else { 0.0 };
                at(k) * (1.0 - f) + at(k + 1) * f
            })
            .collect()
    }

    fn env(x: &[f32]) -> Vec<f32> {
        let mut e = Envelope::new(48_000);
        let mut out = Vec::new();
        e.push(x, &mut out);
        out
    }

    #[test]
    fn envelope_has_2000_values_a_second() {
        assert_eq!(env(&vec![0.1; 48_000]).len(), 2000);
        let mut e = Envelope::new(44_100);
        let mut out = Vec::new();
        e.push(&vec![0.1; 44_100], &mut out);
        assert_eq!(out.len(), 2000);
    }

    #[test]
    fn clock_mapping_follows_both_clocks() {
        let rate = 48_000u32;
        // The microphone runs 20 ppm fast against the PC clock; recording frame 0 at PC 10 s.
        let points: Vec<(u64, i64)> = (0..120)
            .map(|i| ((f64::from(i) * 48_000.0 * (1.0 + 20e-6)) as u64, 10_000_000_000 + i64::from(i) * 1_000_000_000))
            .collect();
        // Phone clock is 5 s ahead of the PC clock and gains 30 ppm.
        let clock: Vec<(i64, i64, i64)> = (0..120)
            .map(|i| {
                let at = 10_000_000_000 + i64::from(i) * 1_000_000_000;
                let off = 5_000_000_000 + ((at - 10_000_000_000) as f64 * 30e-6) as i64;
                (at, off + if i % 7 == 3 { 9_000_000 } else { 0 }, if i % 7 == 3 { 40_000_000 } else { 4_000_000 })
            })
            .collect();
        // Video starts at phone time 17 s, about PC 12 s: 2 s into the recording.
        let m = clock_mapping(&points, rate, &clock, 17_000_000_000).unwrap();
        // Exactly: phone = pc + 5 s + 30e-6·(pc − 10 s), solved for pc.
        let pc0 = (17e9 - 5e9 + 30e-6 * 10e9) / (1.0 + 30e-6);
        let expect_a = (pc0 - 10e9) * 48_000.0 * (1.0 + 20e-6) / 1e9;
        assert!((m.a - expect_a).abs() < 1.0, "{m:?} vs {expect_a}");
        // One video second = 1/(1+30e-6) PC seconds = 48000·(1+20e-6)/(1+30e-6) frames.
        let expect_b = 48_000.0 * (1.0 + 20e-6) / (1.0 + 30e-6);
        assert!((m.b - expect_b).abs() < 0.05, "{m:?} vs {expect_b}");
    }

    #[test]
    fn sound_finds_the_offset_and_the_drift() {
        let mut seed = 7;
        let truth = speech(95.0, &mut seed);
        // Phone: the original, quieter, with some echo and noise.
        let phone: Vec<f32> = truth
            .iter()
            .enumerate()
            .map(|(i, &x)| 0.3 * x + if i >= 900 { 0.1 * truth[i - 900] } else { 0.0 } + 0.003 * rnd(&mut seed))
            .collect();
        // PC: starts 2 s before the video, hears it 23.4 ms later, its clock 60 ppm fast.
        let delay = 2.0 + 0.0234;
        let pc = shifted(&truth, delay, 60.0, (100.0 * 48_000.0) as usize);
        let pc: Vec<f32> = pc.iter().map(|&x| x + 0.002 * rnd(&mut seed)).collect();
        // The clock model is 80 ms off and knows no drift.
        let guess = Mapping { a: (2.0 + 0.08) * 48_000.0, b: 48_000.0 };
        let ms = match_windows(&env(&pc), &env(&phone), 0.0, 48_000, guess, 0.5);
        assert!(ms.len() >= 5, "{ms:?}");
        let (c, d, used, r) = fit_matches(&ms).unwrap();
        // Truth: frame(v) = (v + delay)·48000·(1 + 60e-6).
        let true_a = delay * 48_000.0 * (1.0 + 60e-6);
        let true_b = 48_000.0 * (1.0 + 60e-6);
        let a = guess.a + c * 48_000.0;
        let b = guess.b + d * 48_000.0;
        assert!((a - true_a).abs() < 48.0, "a {a} vs {true_a} (c {c}, used {used}, rms {r})"); // 1 ms
        assert!((b - true_b).abs() < 0.5, "b {b} vs {true_b}"); // 10 ppm
    }

    #[test]
    fn short_take_gets_a_constant_correction() {
        let mut seed = 11;
        let truth = speech(8.0, &mut seed);
        let pc = shifted(&truth, 1.0 + 0.0412, 0.0, (10.0 * 48_000.0) as usize);
        let guess = Mapping { a: 1.0 * 48_000.0, b: 48_000.0 };
        let ms = match_windows(&env(&pc), &env(&truth), 0.0, 48_000, guess, 0.5);
        let (c, d, _, _) = fit_matches(&ms).unwrap();
        assert_eq!(d, 0.0);
        assert!((c - 0.0412).abs() < 0.001, "{c}");
    }

    #[test]
    fn silence_matches_nothing() {
        let quiet = vec![0f32; 48_000 * 10];
        let guess = Mapping { a: 0.0, b: 48_000.0 };
        let ms = match_windows(&env(&quiet), &env(&quiet), 0.0, 48_000, guess, 0.5);
        assert!(fit_matches(&ms).is_none());
    }

    #[test]
    fn learned_lag_moves_a_quiet_take() {
        // 10 s of silence recorded from PC 10 s on; phone clock = PC clock + 5 s; video at PC 12 s.
        let wav = std::env::temp_dir().join(format!("wcam-align-{}.wav", std::process::id()));
        let mut w = crate::wav::WavWriter::create(&wav, 48_000, 1).unwrap();
        w.write_silence(480_000).unwrap();
        w.finish().unwrap();
        let points: Vec<Value> = (0..10).map(|i| json!([i * 48_000, 10_000_000_000i64 + i * 1_000_000_000])).collect();
        let mut timing = wav.clone().into_os_string();
        timing.push(".json");
        std::fs::write(&timing, json!({"points": points}).to_string()).unwrap();
        let clock: Vec<Value> = (0..10).map(|i| json!([10_000_000_000i64 + i * 1_000_000_000, 5_000_000_000i64, 4_000_000])).collect();
        let params = |learned: f64| {
            json!({"wav": wav.to_string_lossy(), "t0MonoNs": 17_000_000_000i64, "clock": clock, "learnedLagMs": learned})
        };
        let phone = vec![0f32; 20_000];
        let plain = align(&params(0.0), &phone);
        let moved = align(&params(-35.0), &phone);
        let wild = align(&params(900.0), &phone);
        let _ = std::fs::remove_file(&wav);
        let _ = std::fs::remove_file(&timing);
        assert_eq!(plain["method"], "clock");
        assert!((plain["a"].as_f64().unwrap() - 96_000.0).abs() < 1.0, "{plain}");
        assert!((moved["a"].as_f64().unwrap() - (96_000.0 - 0.035 * 48_000.0)).abs() < 1.0, "{moved}");
        assert_eq!(moved["lagMs"].as_f64(), Some(-35.0));
        // Nonsense from the history is ignored.
        assert_eq!(wild["learnedMs"].as_f64(), Some(0.0));
    }
}
