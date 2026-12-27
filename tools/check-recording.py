"""Inspect a local phone MP4 for timing gaps. No phone connection or upload.

Usage: python tools/check-recording.py PATH.mp4 [--decode]
Only --decode reads video pixels, at low resolution in memory. This utility
reports observations; a gap in variable-rate media can be intentional.
"""
import argparse
import json
from pathlib import Path
import statistics
import subprocess

from wcam_client import find_ffprobe


def timing(pts):
    # H.264 B pictures can be stored out of display order.
    pts = sorted(pts)
    result = {"packets": len(pts)}
    if len(pts) < 2:
        return result
    gaps = [(b-a) * 1000 for a, b in zip(pts, pts[1:])]
    median = statistics.median(gaps)
    p95 = statistics.quantiles(gaps, n=20, method="inclusive")[-1] if len(gaps) > 1 else gaps[0]
    long = [round(t-pts[0], 4) for t, gap in zip(pts, gaps) if gap > median * 1.5]
    span = pts[-1]-pts[0]
    result.update(firstPtsMs=round(pts[0]*1000, 3), spanSeconds=round(span, 6),
                  rate=round((len(pts)-1)/span, 3) if span > 0 else None,
                  medianMs=round(median, 3), p95Ms=round(p95, 3), maxMs=round(max(gaps), 3),
                  duplicatePts=gaps.count(0), longGaps=len(long), firstGapPositionsSec=long[:10])
    return result


def decode(ffmpeg, path):
    # Retimestamp only for raw output, keeping every decoded picture. Original
    # timing comes from ffprobe. A fixed, small frame size bounds memory use.
    cmd = [ffmpeg, "-nostdin", "-v", "error", "-xerror", "-threads", "2",
           "-filter_threads", "1", "-protocol_whitelist", "file", "-f", "mov",
           "-i", path, "-map", "0:v:0", "-an", "-vf",
           "scale=160:90:flags=area,settb=1/30,setpts=N", "-pix_fmt", "rgb24",
           "-enc_time_base", "1:30", "-fps_mode", "passthrough", "-f", "rawvideo", "-"]
    count = same = black = 0
    previous = None
    size = 160*90*3
    with subprocess.Popen(cmd, stdout=subprocess.PIPE) as p:
        while frame := p.stdout.read(size):
            if len(frame) != size:
                raise RuntimeError("Incomplete picture from FFmpeg")
            count += 1
            same += frame == previous
            black += max(frame) <= 6
            previous = frame
        if p.wait() or not count:
            raise RuntimeError("Video decoding failed")
    return dict(decodedPictures=count, identicalAdjacentThumbnails=same, darkThumbnails=black)


def inspect(path, pixels):
    probe = find_ffprobe()
    if not probe:
        raise RuntimeError("FFprobe not found. Check FFMPEG_DIR, tools/ffmpeg or PATH.")
    probe = Path(probe)
    if not path.is_file():
        raise FileNotFoundError(path)
    output = subprocess.check_output([
        probe, "-v", "error", "-protocol_whitelist", "file", "-f", "mov",
        "-show_entries", "stream=index,codec_type,codec_name,width,height:packet=stream_index,pts_time",
        "-of", "json", path
    ], timeout=300)
    src = json.loads(output)
    report = []
    found_video = False
    for stream in src.get("streams", []):
        if stream["codec_type"] not in ("video", "audio"):
            continue
        pts = [float(packet["pts_time"]) for packet in src.get("packets", [])
               if packet["stream_index"] == stream["index"] and "pts_time" in packet]
        row = {**stream, **timing(pts)}
        if stream["codec_type"] == "video" and not found_video:
            if not pts:
                raise RuntimeError("Video track has no timestamps")
            if pixels:
                row.update(decode(probe.with_name("ffmpeg" + probe.suffix), path))
            found_video = True
        report.append(row)
    if not found_video:
        raise RuntimeError("No video track")
    return report


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("file", type=Path)
    parser.add_argument("--decode", action="store_true", help="decode first video track and compare 160x90 thumbnails")
    options = parser.parse_args()
    try:
        print(json.dumps(inspect(options.file.resolve(), options.decode), indent=2))
    except (OSError, RuntimeError, subprocess.SubprocessError, ValueError) as exc:
        parser.error(str(exc))
