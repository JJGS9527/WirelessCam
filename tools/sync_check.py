#!/usr/bin/env python3
"""Sync check for a merged recording (step 4). Needs numpy and the FFmpeg in tools\\ffmpeg.

  sync_check.py ticks OUT.wav
      Writes a 24 s test sound: short ticks at uneven times (played on the PC speaker while
      recording, so both microphones hear the same events).
  sync_check.py compare ORIGINAL MERGED
      ORIGINAL: the phone's video as downloaded (kept in <save folder>\\.work when the PC app
                runs with WCAM_KEEP_WORK=1); its sound comes from the phone's microphone.
      MERGED:   the finished video; its sound comes from the PC microphone.
      Both sounds are put on the video's time line (from the first frame) and compared in 2 s
      windows; prints MERGED - ORIGINAL per window (positive: the PC sound comes late). Windows
      where the two sounds match well (any loud sound in the room, the ticks help) are used.
      Last line: SYNC windows=<n> median_ms=<x> spread_ms=<y> whole_ms=<z> whole_match=<r>
"""
import json
import subprocess
import sys
import wave

import numpy as np

from tool_paths import find_media_tool

RATE = 48000
FFMPEG = find_media_tool('ffmpeg')
FFPROBE = find_media_tool('ffprobe')
TICKS = [1.0, 2.3, 3.1, 4.9, 6.2, 7.0, 8.8, 10.1, 11.5, 12.2, 14.0, 15.7, 16.4, 18.3, 19.0, 20.6]
MIN_MATCH = 0.6  # windows whose envelopes correlate less than this are too quiet to measure


def make_ticks(path):
    x = np.zeros(24 * RATE)
    t = np.arange(int(0.06 * RATE)) / RATE
    rng = np.random.default_rng(1)
    tick = (np.sin(2 * np.pi * 1000 * t) + np.sin(2 * np.pi * 2500 * t)
            + 0.5 * rng.standard_normal(t.size)) * np.exp(-t / 0.012)
    tick /= np.abs(tick).max()
    for s in TICKS:
        i = int(s * RATE)
        x[i:i + tick.size] += tick
    with wave.open(path, 'wb') as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(RATE)
        w.writeframes((x * 0.8 * 32767).astype('<i2').tobytes())


def streams(path):
    out = subprocess.run([FFPROBE, '-v', 'error', '-show_entries',
                          'stream=index,codec_type,codec_name,sample_rate,start_time,duration',
                          '-of', 'json', path], capture_output=True, check=True).stdout
    return json.loads(out)['streams']


def sound(path):
    """The first sound track as mono float at RATE, and where its first sample sits relative
    to the first video frame (seconds)."""
    info = streams(path)
    v = [s for s in info if s['codec_type'] == 'video']
    a = [s for s in info if s['codec_type'] == 'audio']
    if not v or not a:
        sys.exit(f'{path}: needs a video and a sound track')
    start = float(a[0].get('start_time', 0)) - float(v[0].get('start_time', 0))
    pcm = subprocess.run([FFMPEG, '-v', 'error', '-i', path, '-map', '0:a:0', '-ac', '1',
                          '-ar', str(RATE), '-f', 'f32le', '-'], capture_output=True, check=True).stdout
    return np.frombuffer(pcm, dtype='<f4').astype(np.float64), start, a[0], v[0]


def envelope(x):
    """High-passed (removes hum and rumble) magnitude, max over 1 ms: one value per ms."""
    hp = np.diff(x, prepend=x[:1])
    hp = np.abs(hp)
    n = hp.size // 48
    return hp[:n * 48].reshape(n, 48).max(axis=1)


def best_lag(a, seg, max_lag):
    """Normalised cross-correlation of a against seg (= the other track from max_lag ms before
    to max_lag ms after a); returns (lag in ms, positive: seg is late; correlation)."""
    a = a - a.mean()
    na = np.linalg.norm(a)
    scores = np.full(2 * max_lag + 1, -2.0)
    for k in range(scores.size):
        b = seg[k:k + a.size]
        b = b - b.mean()
        nb = np.linalg.norm(b)
        if na > 0 and nb > 0:
            scores[k] = float(np.dot(a, b)) / (na * nb)
    k = int(np.argmax(scores))
    frac = 0.0
    if 0 < k < scores.size - 1:
        l, c, r = scores[k - 1], scores[k], scores[k + 1]
        d = l - 2 * c + r
        if d != 0:
            frac = 0.5 * (l - r) / d
    return k - max_lag + frac, scores[k]


def window_lags(eo, em, win=2000, hop=1000, max_lag=200):
    """Lag of em against eo in 2 s windows (1 ms steps), for windows where they match well."""
    n = min(eo.size, em.size)
    found = []
    for s in range(max_lag, n - win - max_lag, hop):
        lag, r = best_lag(eo[s:s + win], em[s - max_lag:s + win + max_lag], max_lag)
        found.append((s / 1000.0, lag, r))
    return found


def compare(original, merged):
    xo, so, ao, vo = sound(original)
    xm, sm, am, vm = sound(merged)
    print(f'original: {ao["codec_name"]} {ao.get("sample_rate")} Hz, sound starts {so * 1000:+.1f} ms '
          f'from the first frame, video {float(vo.get("duration", 0)):.3f} s')
    print(f'merged:   {am["codec_name"]} {am.get("sample_rate")} Hz, sound starts {sm * 1000:+.1f} ms '
          f'from the first frame, video {float(vm.get("duration", 0)):.3f} s')
    eo, em = envelope(xo), envelope(xm)
    # Put both on the video's time line (1 value per ms from the first frame).
    def place(env, start):
        shift = int(round(start * 1000))
        if shift >= 0:
            return np.concatenate([np.zeros(shift), env])
        return env[-shift:]
    eo, em = place(eo, so), place(em, sm)
    good = []
    for t, lag, r in window_lags(eo, em):
        mark = ''
        if r >= MIN_MATCH:
            good.append(lag)
            mark = '  used'
        print(f'  {t:6.1f}-{t + 2:4.1f} s   merged - original = {lag:+6.1f} ms   match {r:.2f}{mark}')
    n = min(eo.size, em.size)
    whole, r = best_lag(eo[300:n - 300], em[:n], 300)
    if good:
        d = np.array(good)
        print(f'SYNC windows={d.size} median_ms={np.median(d):+.1f} spread_ms={d.max() - d.min():.1f} '
              f'whole_ms={whole:+.1f} whole_match={r:.2f}')
    else:
        print(f'SYNC windows=0 median_ms=nan spread_ms=nan whole_ms={whole:+.1f} whole_match={r:.2f} '
              f'(too quiet to measure)')


def main():
    if len(sys.argv) == 3 and sys.argv[1] == 'ticks':
        make_ticks(sys.argv[2])
    elif len(sys.argv) == 4 and sys.argv[1] == 'compare':
        compare(sys.argv[2], sys.argv[3])
    else:
        sys.exit(__doc__)


if __name__ == '__main__':
    main()
