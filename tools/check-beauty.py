"""Validate the Android shader, preview encoder and recorder on an isolated AVD.

Install the debug and androidTest APKs on a disposable emulator first. Do not
grant audio permission. The default test uses only a synthetic colour chart.
--emulated-camera additionally exercises the controller. Use it only on a
disposable AVD started with -camera-back emulated and no microphone.
"""
import argparse
import json
from pathlib import Path
import re
import statistics
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[1]
PKG = "com.mg.wirelesscam"


def validate(ffmpeg, path):
    # Keep every encoded picture, including irregularly paced AVD output.
    raw = subprocess.check_output([
        ffmpeg, "-v", "error", "-threads", "2", "-i", path, "-vf",
        "scale=16:12:flags=area,settb=1/30,setpts=N", "-pix_fmt", "rgb24",
        "-enc_time_base", "1:30", "-fps_mode", "passthrough", "-f", "rawvideo", "-"
    ], timeout=90)
    stride = 16*12*3
    assert len(raw) % stride == 0
    def rgb(offset, x):
        pos = offset + (6*16+x)*3
        return tuple(raw[pos:pos+3])
    rows = [(rgb(offset,3),rgb(offset,12)) for offset in range(0,len(raw),stride)]
    assert len(rows) >= 44, f"{path.name} too few pictures {len(rows)}"
    assert all(sum(a) > 120 and sum(b) > 200 for a,b in rows), "black frame"
    assert all(max(abs(b[i]-rows[0][1][i]) for i in range(3)) <= 6 for _,b in rows), "blue changed"
    samples = [tuple(round(statistics.mean(ch)) for ch in zip(*(a for a,_ in rows[i+2:i+9])))
               for i in (0,12,24,36)]
    base, bright, rosy, restored = samples
    assert bright[1] >= base[1]+17 and rosy[0] >= base[0]+10, samples
    assert max(abs(a-b) for a,b in zip(base,restored)) <= 6, samples
    print(f"PASS {path.name}  {len(rows)} pictures, no black, original/light/rosy/restored {samples}")
    return samples


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--serial", required=True, help="dedicated emulator-NNNN")
    parser.add_argument("--emulated-camera", action="store_true",
                        help="also test Camera2 on an AVD with an emulated camera and camera permission")
    args = parser.parse_args()
    assert re.fullmatch(r"emulator-[0-9]+",args.serial), "Only disposable emulators"
    from tool_paths import find_adb, find_media_tool
    adb = find_adb()
    ffmpeg = find_media_tool("ffmpeg")
    ffprobe = find_media_tool("ffprobe")

    def device(*command, timeout=45):
        return subprocess.check_output([adb,"-s",args.serial,*command], timeout=timeout)

    assert device("shell","getprop","ro.hardware").strip() in (b"ranchu",b"goldfish")
    extra = ["-e", "camera", "emulated"] if args.emulated_camera else []
    report = device("shell","am","instrument","-w","-r","-e","encode","true",*extra,
                    f"{PKG}.test/{PKG}.BeautyChecks",timeout=240).decode("utf-8","replace")
    if args.emulated_camera:
        assert "Camera2 " in report and "direct mode restored" in report, report
    match = re.search(r"encoded=(VID_[0-9_]+[.]mp4) frames=([0-9]+)",report)
    assert match and "report=PASS" in report and "INSTRUMENTATION_CODE: -1" in report, report
    print(report.splitlines()[0])
    with tempfile.TemporaryDirectory(prefix="beauty-") as folder:
        video = Path(folder)/match[1]
        preview = Path(folder)/"preview.h264"
        for path in (video,preview):
            path.write_bytes(device("exec-out","run-as",PKG,"cat","cache/chart/"+path.name))
        pkt = subprocess.check_output([ffprobe,"-v","error","-select_streams","v:0","-show_entries",
            "packet=pts_time","-of","json",video], timeout=60)
        pts = [float(p["pts_time"]) for p in json.loads(pkt)["packets"]]
        assert len(pts) == int(match[2]) and all(b>a for a,b in zip(pts,pts[1:])), "bad MP4 timestamps"
        a,b = validate(ffmpeg,video),validate(ffmpeg,preview)
        assert max(abs(y-z) for p,q in zip(a,b) for y,z in zip(p,q)) <= 7, "outputs differ"
        print("PASS monotonic MP4 and matching preview colour response")


if __name__ == "__main__":
    main()
