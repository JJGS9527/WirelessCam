"""Measure picture cadence over loopback using an isolated offline project.

Give this a silent MP4 to avoid sound on the default output. No phone,
microphone, desktop capture or existing project is used. This measures the
native renderer/transport, not the final browser compositor.
"""
import argparse
import json
from pathlib import Path
import runpy
import shutil
import statistics
import struct
import tempfile
import time

CHECK = runpy.run_path(str(Path(__file__).with_name("check-panel.py")))
BUILD = CHECK["BUILD"]


def cadence(times):
    gaps = [(b-a)*1000 for a, b in zip(times, times[1:])]
    if len(gaps) < 2:
        return {"fps": 0, "count": len(times)}
    return dict(count=len(times), fps=round(1000/statistics.mean(gaps), 2),
                medianMs=round(statistics.median(gaps), 1),
                p95Ms=round(statistics.quantiles(gaps, n=20, method="inclusive")[-1], 1),
                worstMs=round(max(gaps), 1))


def measure(view, args):
    def post(events=(), fresh=False, controls=False):
        packet = view.post(dict(w=args.width, h=args.height, scale=args.scale, inputOnly=controls,
                                events=events, action="", fresh=fresh))
        offset = struct.unpack_from("<I", packet)[0] + 4
        return json.loads(packet[4:offset]), len(packet)-offset

    def wait_for(field, target):
        end = time.monotonic() + 45
        while time.monotonic() < end:
            state, _ = post()
            if state[field] == target:
                return state
            time.sleep(.05)
        raise RuntimeError("Timeout waiting for " + field)

    first, _ = post(fresh=True)
    use_stream = first.get("stream") == 1 and not args.snapshot
    post([["key", 49, False, True]])  # source viewer
    wait_for("sourceReady", True)
    post([["key", 13]])
    length = wait_for("takes", 1)["length"]
    assert length > args.seconds+1.7, "Please provide a longer test clip"
    post([["key", 36]])
    if args.split:
        state, _ = post(([["key", 39, False, True]] * 3 + [["key", ord("S")]]) * 3)
        assert state["takes"] == 4 and abs(state["length"]-length) < .001
        post([["key", 36]])
    time.sleep(1)
    frames = CHECK["Frames"](view) if use_stream else None
    try:
        if frames:
            frames.read()
        post([["key", 32]], controls=use_stream)
        start = time.perf_counter()
        rows = []
        while time.perf_counter()-start < args.seconds+1.3:
            if frames:
                meta, size, _ = frames.read()
            else:
                meta, size = post()
            now = time.perf_counter()-start
            if now >= 1.3 and meta["playing"]:
                rows.append((now, size, meta["time"], meta.get("videoTime")))
        end, _ = post([["key", 32]], controls=use_stream)
        assert rows and rows[-1][2] > 1 and not end["playing"], "Playback did not run"
    finally:
        if frames:
            frames.close()
    result = dict(cuts=3 if args.split else 0, mode="stream" if frames else "snapshot", scale=args.scale, width=args.width,
                  height=args.height, elapsed=round(rows[-1][0]-rows[0][0], 2),
                  clockDelta=round(rows[-1][2]-rows[0][2], 2),
                  updates=cadence([r[0] for r in rows if r[1]]),
                  meanKB=round(statistics.mean(r[1] for r in rows)*.001, 1))
    if any(r[3] is not None for r in rows):
        pictures, pts = [], None
        for now, size, _, stamp in rows:
            if size and stamp is not None and stamp >= 0 and stamp != pts:
                pictures.append(now)
                pts = stamp
        result["pictures"] = cadence(pictures)
    if args.report:
        args.report.write_text(json.dumps(dict(result=result, samples=rows), indent=2), encoding="utf-8")
    print(json.dumps(result), flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path, default=BUILD/"RelWithDebInfo"/"WirelessCam.exe")
    parser.add_argument("--media", type=Path, required=True)
    parser.add_argument("--seconds", type=float, default=7)
    parser.add_argument("--width", type=int, default=910)
    parser.add_argument("--height", type=int, default=935)
    parser.add_argument("--scale", type=float, default=1.25)
    parser.add_argument("--report", type=Path)
    parser.add_argument("--snapshot", action="store_true", help="Force the JPEG fallback")
    parser.add_argument("--split", action="store_true", help="Play across three contiguous cuts")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="bench-panel-", dir=BUILD) as folder:
        work = Path(folder)
        (work/"media").mkdir()
        shutil.copyfile(args.media, work/"media"/"fixture.mp4")
        view = CHECK["LocalView"](args.exe.resolve(), work, False)
        try:
            measure(view, args)
        finally:
            view.close()


if __name__ == "__main__":
    main()
