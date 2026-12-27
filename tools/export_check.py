#!/usr/bin/env python3
"""Independent check of an exported video (step 5). Needs numpy and the FFmpeg in tools\\ffmpeg.

  export_check.py OUT.mp4 FILE:IN:OUT [FILE:IN:OUT ...]   (the clips given to the export)

For every clip, the same way the export snaps cuts (to the first frame at or after the time):
  - picture: each frame of the result is compared with the source frame (PSNR on 640 px wide
    copies). Copied frames are identical (inf); re-encoded ones come close (about 40 dB and up);
    a frame from the wrong time would show far lower values;
  - sound: the result's sound is lined up against the source's main sound (sample correlation),
    the offset should be 0 ms.
Also decodes the whole result with FFmpeg and reports any decoding error.
Last line: CHECK ok|failed frames=<n> min_psnr=<x> max_sound_offset_ms=<y> decode_errors=<n>
"""
import json
import os
import re
import subprocess
import sys

import numpy as np

from tool_paths import find_media_tool

FFMPEG = find_media_tool('ffmpeg')
FFPROBE = find_media_tool('ffprobe')
RATE = 48000


def frame_times(path):
    out = subprocess.run([FFPROBE, '-v', 'error', '-select_streams', 'v:0', '-show_entries',
                          'packet=pts_time', '-of', 'csv=p=0', path], capture_output=True, check=True).stdout
    t = sorted(float(x) for x in out.decode().split() if x.strip() and x.strip() != 'N/A')
    return [x - t[0] for x in t]


def info(path):
    out = subprocess.run([FFPROBE, '-v', 'error', '-show_entries',
                          'stream=index,codec_type,codec_name,codec_tag_string,width,height,duration,nb_frames:'
                          'stream_side_data=rotation', '-of', 'json', path], capture_output=True, check=True).stdout
    return json.loads(out)['streams']


def duration_of(path, times):
    for s in info(path):
        if s['codec_type'] == 'video' and s.get('duration'):
            return float(s['duration'])
    return times[-1] + (times[-1] - times[-2])


def snap(times, end, t):
    for i, x in enumerate(times):
        if x >= t - 1e-4:
            return i
    return len(times)


def sound(path):
    pcm = subprocess.run([FFMPEG, '-v', 'error', '-i', path, '-map', '0:a:0', '-ac', '1', '-ar', str(RATE),
                          '-f', 'f32le', '-'], capture_output=True, check=True).stdout
    return np.frombuffer(pcm, dtype='<f4').astype(np.float64)


def offset_ms(a, b, max_ms=50):
    """Lag of b against a in ms by sample cross-correlation (positive: b is late)."""
    n = min(a.size, b.size)
    if n < RATE // 10:
        return 0.0, 0.0
    a, b = a[:n] - a[:n].mean(), b[:n] - b[:n].mean()
    size = 1 << int(np.ceil(np.log2(2 * n)))
    c = np.fft.irfft(np.fft.rfft(b, size) * np.conj(np.fft.rfft(a, size)), size)
    m = int(max_ms * RATE / 1000)
    lags = np.concatenate([c[-m:], c[:m + 1]])
    k = int(np.argmax(lags)) - m
    norm = np.sqrt(np.dot(a, a) * np.dot(b, b))
    return k * 1000.0 / RATE, (float(lags.max()) / norm if norm > 0 else 0.0)


def psnr(out, start, length, src, src_in):
    graph = (f'[0:v]trim=start={start - 0.001:.6f}:end={start + length - 0.001:.6f},setpts=PTS-STARTPTS,scale=640:-2[a];'
             f'[1:v]trim=start={src_in - 0.001:.6f}:end={src_in + length - 0.001:.6f},setpts=PTS-STARTPTS,scale=640:-2[b];'
             f'[a][b]psnr=stats_file=-')
    r = subprocess.run([FFMPEG, '-v', 'error', '-noautorotate', '-i', out, '-noautorotate', '-i', src,
                        '-filter_complex', graph, '-f', 'null', '-'], capture_output=True)
    vals = []
    for line in r.stdout.decode(errors='replace').splitlines():
        m = re.search(r'psnr_avg:(\S+)', line)
        if m:
            vals.append(float('inf') if m.group(1) == 'inf' else float(m.group(1)))
    return vals


def main():
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    out = sys.argv[1]
    clips = []
    for spec in sys.argv[2:]:
        path, a, b = spec.rsplit(':', 2)
        clips.append((path, float(a), float(b)))
    print('result:', ' | '.join(f"{s['codec_type']} {s.get('codec_name')} {s.get('codec_tag_string')} "
                                 f"{s.get('width', '')}x{s.get('height', '')} {s.get('duration')} s "
                                 f"{s.get('nb_frames')} frames rot {[d.get('rotation') for d in s.get('side_data_list', [])]}"
                                 for s in info(out)))
    out_sound = sound(out)
    start, total_frames, worst_psnr, worst_off = 0.0, 0, float('inf'), 0.0
    for k, (path, a, b) in enumerate(clips):
        times = frame_times(path)
        end = duration_of(path, times)
        i0 = snap(times, end, a)
        i1 = len(times) if b >= end - 1e-4 else snap(times, end, b)
        t0 = times[i0]
        t1 = times[i1] if i1 < len(times) else end
        length = t1 - t0
        vals = psnr(out, start, length, path, t0)
        src_sound = sound(path)
        o = out_sound[int(round(start * RATE)) + 480:int(round((start + length) * RATE)) - 480]
        s = src_sound[int(round(t0 * RATE)) + 480:int(round(t1 * RATE)) - 480]
        off, corr = offset_ms(s, o)
        finite = [v for v in vals if v != float('inf')]
        print(f'clip {k + 1}: {os.path.basename(path)} {t0:.3f}-{t1:.3f} s ({i1 - i0} frames) at {start:.3f} s: '
              f'{len(vals)} frames compared, {len(vals) - len(finite)} identical, '
              f'lowest PSNR {min(finite) if finite else float("inf"):.1f} dB; sound offset {off:+.2f} ms (corr {corr:.2f})')
        if len(vals) != i1 - i0:
            print(f'  frame count differs: {len(vals)} compared, {i1 - i0} expected')
            worst_psnr = 0
        worst_psnr = min([worst_psnr] + finite)
        worst_off = max(worst_off, abs(off))
        total_frames += i1 - i0
        start += length
    # The file's own time base: with the default one FFmpeg's null output complains about the
    # phone's uneven frame times (also for the original recordings).
    decode = subprocess.run([FFMPEG, '-v', 'error', '-i', out, '-fps_mode', 'passthrough', '-enc_time_base', 'demux',
                          '-f', 'null', '-'], capture_output=True)
    err = decode.stderr.decode(errors='replace')
    errors = [l for l in err.splitlines() if l.strip()]
    for l in errors[:5]:
        print('  decode:', l)
    ok = total_frames > 0 and worst_psnr >= 35 and worst_off <= 1.0 and not errors and decode.returncode == 0
    print(f'CHECK {"ok" if ok else "failed"} frames={total_frames} min_psnr={worst_psnr:.1f} '
          f'max_sound_offset_ms={worst_off:.2f} decode_errors={len(errors)}')
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())
