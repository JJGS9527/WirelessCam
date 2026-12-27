//! PC clock (the performance counter, same as the C++ side) and the phone clock estimate.

use std::collections::VecDeque;
use std::sync::OnceLock;

use windows::Win32::System::Performance::{QueryPerformanceCounter, QueryPerformanceFrequency};

/// Nanoseconds from the performance counter. The C++ app uses the same counter.
pub fn now_ns() -> i64 {
    static FREQ: OnceLock<i64> = OnceLock::new();
    let freq = *FREQ.get_or_init(|| {
        let mut f = 0i64;
        // SAFETY: f is a valid out pointer.
        let _ = unsafe { QueryPerformanceFrequency(&mut f) };
        f.max(1)
    });
    let mut c = 0i64;
    // SAFETY: c is a valid out pointer.
    let _ = unsafe { QueryPerformanceCounter(&mut c) };
    ((c as i128) * 1_000_000_000 / (freq as i128)) as i64
}

/// One ping/pong exchange.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Sample {
    pub at_ns: i64,
    pub rtt_ns: i64,
    /// Phone MONOTONIC minus PC clock.
    pub offset_ns: i64,
}

/// Estimates "phone MONOTONIC − PC clock" from ping/pong exchanges. The exchange with the
/// shortest round trip in the last minute gives the best estimate.
#[derive(Default)]
pub struct ClockSync {
    samples: VecDeque<Sample>,
}

impl ClockSync {
    const WINDOW_NS: i64 = 60_000_000_000;
    const MIN_SAMPLES: usize = 5;

    /// t0 = PC send time, t1 = phone receive, t2 = phone reply, t3 = PC receive.
    pub fn add(&mut self, t0: i64, t1: i64, t2: i64, t3: i64) -> Sample {
        let s = Sample { at_ns: t3, rtt_ns: (t3 - t0) - (t2 - t1), offset_ns: ((t1 - t0) + (t2 - t3)) / 2 };
        self.samples.push_back(s);
        while self.samples.len() > Self::MIN_SAMPLES
            && self.samples.front().is_some_and(|f| t3 - f.at_ns > Self::WINDOW_NS)
        {
            self.samples.pop_front();
        }
        s
    }

    pub fn best(&self) -> Option<Sample> {
        self.samples.iter().copied().filter(|s| s.rtt_ns >= 0).min_by_key(|s| s.rtt_ns)
    }

    pub fn clear(&mut self) {
        self.samples.clear();
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn clock_is_monotonic() {
        let a = now_ns();
        let b = now_ns();
        assert!(b >= a && a > 0);
    }

    #[test]
    fn offset_from_symmetric_exchange() {
        let mut c = ClockSync::default();
        // Phone clock is 1000 ns ahead; 100 ns each way; phone takes 10 ns to reply.
        let s = c.add(0, 1100, 1110, 210);
        assert_eq!(s.rtt_ns, 200);
        assert_eq!(s.offset_ns, 1000);
        // A slower exchange does not replace the better one.
        c.add(1_000, 2_600, 2_610, 1_810);
        assert_eq!(c.best().unwrap().offset_ns, 1000);
    }

    #[test]
    fn old_samples_expire() {
        let mut c = ClockSync::default();
        c.add(0, 50, 50, 10); // rtt 10, offset 45
        for i in 1..=10 {
            let t = i * 20_000_000_000i64;
            c.add(t, t + 2_000, t + 2_000, t + 100); // rtt 100, offset 1950
        }
        assert_eq!(c.best().unwrap().offset_ns, 1950);
    }
}
