"""Exercise the native timeline and inspect the *pixels* sent to the sidebar.

Uses two generated silent clips, no existing project, microphone, network camera
or user footage. Run tools/build-pc.cmd first. The default only requires the
bundled FFmpeg. Pass --large to exercise the 2880x2160 phone format.
"""
import argparse
import bisect
import json
from pathlib import Path
import runpy
import struct
import subprocess
import tempfile
import time

from tool_paths import find_media_tool

CHECK = runpy.run_path(str(Path(__file__).with_name("check-panel.py")))
BUILD = CHECK["BUILD"]
WIDTH, HEIGHT = 880, 1070


def fixture(path, offset, large, vfr):
    # White guard bars and 12 binary squares across the middle of each frame.
    # The two sources use different offsets, including at the very same PTS.
    pixels = bytearray()
    for n in range(240):
        bits = [235 if (n + offset) & (1 << i) else 18 for i in range(12)]
        pixels.extend(bytes([235, 18] + bits + [18, 235]) * 12)
    shape = "2880:2160" if large else "960:720"
    filters = f"scale={shape}:flags=neighbor,format=yuv420p"
    if vfr:
        filters += ",setpts=N+floor(N/7)"
    subprocess.run([find_media_tool("ffmpeg"), "-loglevel", "error", "-f", "rawvideo",
                    "-pix_fmt", "gray", "-s", "16x12", "-r", "30", "-i", "pipe:0",
                    "-vf", filters, "-fps_mode", "vfr", "-c:v", "libopenh264",
                    "-g", "30", "-b:v", "8M", "-an", path], input=pixels, check=True)
    data = subprocess.check_output([find_media_tool("ffprobe"), "-loglevel", "error",
                                    "-select_streams", "v:0", "-show_entries", "packet=pts_time",
                                    "-of", "json", path])
    pts = sorted(float(p["pts_time"]) for p in json.loads(data)["packets"])
    assert len(pts) == 240
    if vfr:
        assert any(b - a > .05 for a, b in zip(pts, pts[1:]))
    return pts


def project(folder, large):
    timestamps, codes, takes = [], [], []
    data = folder / "project"
    data.mkdir()
    sources = []
    for offset in (0, 512):
        path = folder / f"counter-{offset}.mp4"
        sources.append((path, offset, fixture(path, offset, large, bool(offset))))
    # Less than one pixel per frame at fit zoom. Include repeated source
    # ranges, a variable-rate cut and non-keyframe in/out points.
    for i in range(19):
        path, offset, pts = sources[i % 2]
        first, end = 37, 151
        start = sum(t["length"] for t in takes)
        for n in range(first, end):
            timestamps.append(start + pts[n] - pts[first])
            codes.append(n + offset)
        takes.append({"file": path.name, "path": str(path), "in": pts[first],
                      "length": pts[end] - pts[first], "srcLength": pts[-1] + 1/30,
                      "audio": "mute"})
    (data / "timeline.json").write_text(json.dumps(dict(version=2, playhead=0, selection=0,
                                                        media=[], takes=takes)), encoding="utf-8")
    return timestamps, codes


def read_code(buffer):
    # Central scanline of the 4:3 picture in the default 880x1070 layout.
    values = [buffer[4*(WIDTH*230 + int(376 + (i+.5)*380/16))] for i in range(16)]
    if values[0] < 128 or values[-1] < 128:
        return None
    return sum(int(v > 128) << i for i, v in enumerate(values[2:14]))


def exercise(view, timestamps, codes):
    def post(*events):
        data = view.post(dict(w=WIDTH, h=HEIGHT, inputOnly=True, events=list(events)))
        assert struct.unpack_from("<I", data)[0] + 4 == len(data)
        return json.loads(data[4:])

    def pointer(kind, x, ctrl=True, y=789):
        return [kind, x/WIDTH, y/HEIGHT, ctrl, False]

    view.frame(force=True)
    view.keypress(51, shift=True)  # Edit workspace
    pixels = bytearray(WIDTH * HEIGHT * 4)
    with CHECK["Frames"](view) as frames:
        def visible(index, seconds=2, original=False):
            until = time.perf_counter() + seconds
            while True:
                m, _, _ = frames.read(pixels)
                code = read_code(pixels)
                expected = timestamps[index]
                if abs(m["time"] - expected) < .0001 and abs(m["videoTime"] - expected) < .0001:
                    assert code == codes[index], ("wrong source picture", index, code, codes[index])
                    if not original or not m["videoProxy"]:
                        return m
                if time.perf_counter() > until:
                    raise AssertionError(("missed picture", index, m["time"], m["videoTime"], code))

        state = visible(0, 25)
        assert state["takes"] == 19 and not state["playing"]
        pps = (WIDTH - 120 - 24) / state["length"]
        # Wait for all sources to be probed, including a second matching PTS.
        view.keypress(40)
        visible(114, 20)
        view.keypress(36)
        visible(0)

        # Do not release until forward and reverse steps have crossed a cut.
        post(pointer("down", 120))
        delays = []
        for i in [*range(1, 135), *range(133, 62, -1)]:
            x = 120 + 3*i
            started = time.perf_counter()
            state = post(pointer("move", x))
            assert abs(state["time"] - timestamps[i]) < .0001, (i, state["time"], timestamps[i])
            visible(i)
            delays.append(1000 * (time.perf_counter() - started))
        # The final pointer position only arrives in the release message.
        post(pointer("up", 120 + 3*64))
        visible(64, original=True)
        print(f"PASS  {len(delays)} frame steps, source cut, reverse, release. "
              f"p95 {sorted(delays)[int(.95*len(delays))]:.1f} ms", flush=True)

        # Normalized coordinates are eventually floats. Crossing x=256
        # changes their precision; a whole step must not disappear.
        anchor = round(120 + timestamps[64] * pps) + .000009
        post(pointer("down", anchor))
        for step in [*range(1, 46), *range(44, -1, -1)]:
            x = anchor + 3*step
            current = post(pointer("move", x))
            assert abs(current["time"] - timestamps[64+step]) < .0001, (step, current["time"])
        post(pointer("up", anchor))
        visible(64, original=True)
        print("PASS  fractional playhead grab and direction change", flush=True)

        # Keep the pointer moving at 30 source frames/s without waiting
        # for each seek. A decoder which only updates on release fails here.
        for direction in (1, -1):
            first = 64 if direction == 1 else 100
            x = 120 + timestamps[first] * pps
            post(pointer("down", x))
            seen = set()
            began = time.perf_counter()
            sent = 0
            while time.perf_counter() - began < 1.2:
                elapsed = time.perf_counter() - began
                if sent < 36 and elapsed >= sent / 30:
                    sent += 1
                    move = pointer("move", x + direction*sent*3)
                    post(move, move, move)
                m, _, _ = frames.read(pixels)
                i = bisect.bisect_left(timestamps, m["videoTime"] - .0001)
                if 0 < direction*(i-first) <= 36:
                    assert abs(timestamps[i] - m["videoTime"]) < .0001
                    assert read_code(pixels) == codes[i]
                    seen.add(i)
            post(pointer("up", x + direction*36*3))
            visible(first + 36*direction, original=True)
            assert len(seen) >= 4, ("frozen during drag", direction, seen, sent)
            print(f"PASS  direction {direction:+d}, {len(seen)}/{sent} distinct pictures before release", flush=True)

        # An unchanged mouse X must not interrupt a seek. Move horizontally
        # between clips at fit zoom while sending many redundant events.
        def at(i):
            return 120 + (timestamps[i] + .002) * pps

        # Grabbing the red stem over the picture track must scrub, not
        # accidentally reorder the clip underneath the pointer.
        post(pointer("down", 120 + timestamps[64] * pps, False, 875))
        post(pointer("move", at(92), False, 875))
        visible(92)
        post(pointer("up", at(92), False, 875))
        assert visible(92, original=True)["takes"] == 19
        print("PASS  playhead stem over video track", flush=True)

        for i in (305, 1117, 845, 487, 21):
            x = at(i)
            post(pointer("down", x, False))
            post(*[pointer("move", x, False)]*25)
            visible(i, original=True)
            post(["cancel"])
            visible(i, original=True)
        assert not post()["playing"]
        post(["key", 39])
        visible(22)
        post(["key", 37])
        visible(21)
        print("PASS  moves within one frame, cancel, keyboard steps", flush=True)

        # Faster than a display refresh. Only the final position must survive.
        x = 120 + timestamps[21] * pps
        post(pointer("down", x, False))
        for i in range(12):
            post(*[pointer("move", at((i*131+j*37) % 2000), False) for j in range(12)])
        post(pointer("up", at(1350), False))
        visible(1350, original=True)
        # A late prefetch/decode must not replace the final frame.
        end = time.monotonic() + .35
        while time.monotonic() < end:
            frame, _, _ = frames.read(pixels)
            assert abs(frame["videoTime"] - timestamps[1350]) < .0001
            assert not frame["videoProxy"]
            assert read_code(pixels) == codes[1350]
        print("PASS  high-rate drag, exact landing and no stale picture", flush=True)

        # The small position bar in the preview must use the same frame
        # boundaries as the timeline, even when no move precedes button-up.
        def slider(kind, x):
            current = post(pointer(kind, x, False, 389))
            i = bisect.bisect_left(timestamps, current["time"] - .0001)
            assert i < len(timestamps) and abs(timestamps[i] - current["time"]) < .0001
            visible(i, original=kind == "up")
            return i

        start = slider("down", 439)
        middle = slider("move", 500)
        landing = slider("up", 450)
        assert 0 < start < landing < middle
        print("PASS  preview position bar and final pointer sample", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path, default=BUILD/"RelWithDebInfo"/"WirelessCam.exe")
    parser.add_argument("--large", action="store_true")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="check-scrub-", dir=BUILD) as tmp:
        folder = Path(tmp)
        timestamps, codes = project(folder, args.large)
        view = CHECK["LocalView"](args.exe.resolve(), folder, False)
        try:
            exercise(view, timestamps, codes)
        finally:
            try:
                view.frame(events=[["cancel"]])
            finally:
                view.close()


if __name__ == "__main__":
    main()
