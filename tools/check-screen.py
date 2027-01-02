"""Windows integration checks for screen recording. All media and project data are isolated.

--background-window records an animated card without moving or clicking the cursor.
--capture-own-window opts into native mouse testing. --take replays a previous test.
Both recording modes verify a *unique* test card PID before any preview.
The desktop and other windows are never selected, microphones and system audio stay off.
"""
from __future__ import annotations

import argparse
import ctypes
import json
import math
from pathlib import Path
import runpy
import shutil
import struct
import subprocess
import time
import uuid

ROOT = Path(__file__).resolve().parents[1]
LocalView = runpy.run_path(str(ROOT / "tools" / "check-panel.py"))["LocalView"]


def until(condition, timeout=18, message="condition"):
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        result = condition()
        if result:
            return result
        time.sleep(.035)
    raise AssertionError(f"Timeout waiting for {message}")


def state(view, test, timeout=18, message="app state"):
    def current():
        data = view.frame()
        return data if test(data) else None
    return until(current, timeout, message)


def idle():
    info = (ctypes.c_uint32 * 2)(8, 0)
    if not ctypes.windll.user32.GetLastInputInfo(ctypes.byref(info)):
        return False
    elapsed = (ctypes.windll.kernel32.GetTickCount() - info[1]) & 0xffffffff
    return elapsed >= 30_000


def enter(view, width, height):
    view.w, view.h = width, height
    init = view.frame()
    assert init["mode"] == "offline" and not init["recording"] and not init["busy"]
    assert view.keypress(54, shift=True)["page"] == 6
    view.frame(force=True)


def finish(view):
    if view.proc.poll() is None:
        s = view.frame()
        if s.get("screenRecording"):
            view.keypress(27)
        if s["modal"]:
            view.keypress(27)
        state(view, lambda x: not x["busy"], timeout=40)
        view.close()


def text(view, value):
    assert view.frame()["text"]
    view.frame(events=[["text", str(value)]])
    assert not view.keypress(13)["modal"], "input validation failed"


def click_drag(view, start, end, shift=False, steps=8):
    def event(kind, x, y):
        p = view.point(kind, x, y)
        p[4] = shift
        return p
    view.frame(events=[event("down", *start)])
    for i in range(steps):
        x, y = (a + (b-a) * (i+1)/steps for a, b in zip(start, end))
        view.frame(events=[event("move", x, y)])
    return view.frame(events=[event("up", *end)])


def capture(view, test_exe, folder, background=False, interrupt=False):
    if not background and not idle():
        raise RuntimeError("Local mouse/keyboard in use. Leave it idle for 30 seconds and retry.")
    card = folder / ("wcam-card-" + uuid.uuid4().hex[:12])
    mode = "--fixture-background" if background else "--fixture"
    fixture = subprocess.Popen([test_exe, card, mode], cwd=test_exe.parent)
    try:
        until(lambda: (card / "ready").exists(), message="test card")
        enter(view, 1440, 900)
        assert view.keypress(ord("F"), ctrl=True)["modal"], "source filter unavailable"
        text(view, card.name)
        meta = view.frame()
        assert meta["screenFilteredWindow"] == fixture.pid, "refusing ambiguous source"
        assert not meta["liveView"] and not meta["screenWindow"]
        assert view.click(102, 151)["screenWindow"] == fixture.pid
        state(view, lambda m: m["liveView"], message="Windows capture preview")
        if interrupt:
            assert background
            assert view.keypress(120)["screenRecording"]  # F9
            assert not view.keypress(27)["screenRecording"]
            assert not list(view.media.rglob("*.mp4*")), "cancelled countdown must not save media"
            assert view.keypress(120)["screenRecording"]
            state(view, lambda m: m["screenTime"] >= 1 and m["screenRecording"], 12, "source loss test")
            (card/"close").touch()
            meta = state(view, lambda m: m["screenEdit"] and not m["busy"], 12, "auto-save on closed source")
            raw, = (view.media / "屏幕录制").glob("*.mp4")
            data = metadata(raw)
            assert data["fps"] == 60 and not data["mic"] and not data["system"]
            assert not list(view.media.rglob("*.writing"))
            assert meta["takes"] == 0 and 1 <= meta["screenDuration"] < 5
            assert Path(str(raw)+".mouse").is_file()
            print("PASS F9, cancel countdown, source closed while recording, recovered",
                  round(meta["screenDuration"]*data["fps"]), "frames and opened editor", flush=True)
            return raw
        # Show the actual target, keep system/mic audio off and select 60 fps.
        view.frame("01-window", force=True)
        view.click(1290, 484)
        view.click(1290, 566)
        # F9 and the red record button share one path, including the countdown.
        meta = view.click(535, 667)
        assert meta["screenRecording"], "red record button"
        assert not view.frame(action="quit")["quit"], "must protect active recording"
        assert view.keypress(51, shift=True)["page"] == 6, "recording cannot be abandoned"
        meta = state(view, lambda m: m["screenTime"] > .05 and m["screenRecording"], 12, "recording started")
        assert meta["screenWindow"] == fixture.pid and meta["takes"] == 0
        if not background:
            if not idle():
                raise RuntimeError("User input detected before test clicks.")
            (card / "drive-mouse").touch()
        started = time.monotonic()
        zooms = []
        while not (card / "completed").exists():
            assert not (card / "interrupted").exists(), "mouse moved or test card covered"
            assert time.monotonic() - started < 12
            s = view.frame()
            assert s["screenRecording"] and s["screenWindow"] == fixture.pid
            if background and s["screenTime"] >= 7.2:
                break
            zooms.append(s["screenZoom"])
            time.sleep(.075)
        if not background:
            assert max(zooms) > 1.35 and (card / "completed").read_text() == "2"
        view.click(535, 667)
        meta = state(view, lambda m: m["screenEdit"] and not m["busy"], 20, "automatic curve editor")
        assert meta["takes"] == 0 and meta["screenDuration"] > 6.5
        raw, = (view.media / "屏幕录制").glob("*.mp4")
        data = json.loads(Path(str(raw) + ".screen.json").read_text(encoding="utf8"))
        assert data["fps"] == 60 and data["mic"] is False and data["system"] is False
        blob = Path(str(raw) + ".mouse").read_bytes()
        assert blob[:8] == b"WCMOUSE1"
        events = list(struct.iter_unpack("<QHHhBB", blob[8:]))
        clicks = [e for e in events if e[4] == 1]
        print("Frame slots without a new Windows picture:", data.get("staticFrames"),
              "late encoding slots:", data.get("lateFrames"),
              "earlier pictures discarded:", data.get("skippedFrames"), flush=True)
        if not background:
            assert len(events) > 24 and len(clicks) == 2
            assert clicks[0][1] < 16500 and clicks[1][1] > 49100
            assert len(data["curves"][0]["keys"]) >= 4
        print(f'PASS {mode}, {data["width"]} x {data["height"]}, {data["fps"]} fps, '
              f'{data["duration"]:.3f}s, {len(events)} events, {len(clicks)} clicks, no timeline changes', flush=True)
        return raw
    finally:
        if card.is_dir():
            (card / "close").touch(exist_ok=True)
        try:
            fixture.wait(6)
        except subprocess.TimeoutExpired:
            fixture.terminate()
            fixture.wait(12)


def metadata(raw):
    return json.loads(Path(str(raw) + ".screen.json").read_text(encoding="utf8"))


def media_info(exe, path):
    ff = Path((exe.parent / "ffmpeg-dir.txt").read_text(encoding="utf8").strip())
    out = subprocess.check_output([ff / "bin" / "ffprobe.exe", "-v", "error", "-show_streams", "-of", "json", path])
    return json.loads(out)["streams"]


def output_fps(data):
    return 60 if data["fps"] == 30 and data.get("smoothOutput", True) else data["fps"]


def verify_windows_player(exe, raw):
    """Verify both a silent source and a rendered MP4 with the native decoders."""
    data = metadata(raw)
    final, = (raw.parent / "成片").glob("*.mp4")
    for path, has_audio in ((raw, False), (final, data["clickGain"] > 0)):
        frames = round(data["duration"] * (data["fps"] if path == raw else output_fps(data)))
        subprocess.run([exe, "--mfcheck", path], cwd=exe.parent, timeout=60, check=True)
        report = json.loads(Path(str(path) + ".mf.json").read_text(encoding="utf8"))
        assert report["ok"] and report["videoFrames"] == frames, report
        assert (report["audioSamples"] > 0) == has_audio, report
    print("PASS Windows Media Foundation decoded every source and delivery frame", flush=True)


def load_take(view, raw):
    enter(view, 1440, 900)
    view.click(435, 48)
    return state(view, lambda x: x["screenEdit"] and not x["busy"], message="read take")


def edit(view, exe, raw):
    original = raw.read_bytes()
    data = metadata(raw)
    duration = data["duration"]
    fps = data["fps"]
    click_times = [t/1e6 for t,x,y,d,a,r in struct.iter_unpack(
        "<QHHhBB", Path(str(raw)+".mouse").read_bytes()[8:]) if a in (1,2,3,8)]
    assert len(click_times) >= 2, "the test take needs two clicks"
    media = media_info(exe, raw)
    assert int(media[0]["nb_frames"]) == round(duration*fps)
    assert len(media) == 1, "expected a silent source"
    # Regenerate once using the current build, even for a previous build's take.
    view.click(1262, 500)
    view.keypress(ord("S"), True)
    # At 1440 x 900 these coordinates are independent of Windows DPI.
    x0, x1 = 225, 1422
    to_x = lambda t: round(x0+(x1-x0)*t/duration)
    def settle(t):
        def precise(s):
            return abs(s["screenTime"]-t) <= 1.1/fps and abs(s["videoTime"]-s["screenTime"]) < .6/fps
        return state(view, precise, 5, f"seek {t:.3f}")
    view.click(to_x(click_times[0]), 601)
    assert settle(click_times[0])["screenZoom"] > 1
    view.frame("02-first-click", force=True)
    view.keypress(39)
    settle(click_times[0] + 1/fps)
    view.keypress(37)
    settle(click_times[0])
    # Continuous playback with a live consumer, then seek to non-monotonic frames.
    view.keypress(32)
    lag = []
    frames = set()
    start = time.monotonic()
    while time.monotonic()-start < 1.3:
        m = view.frame()
        lag.append(abs(m["screenTime"]-m["videoTime"]))
        frames.add(m["videoTime"])
        time.sleep(.008)
    view.keypress(32)
    assert len(frames)>8 and sorted(lag)[int(len(lag)*.9)] < .24, (len(frames), max(lag))
    print(f"PASS preview: {len(frames)} different frames, 90th-percentile time error "
          f"{1000*sorted(lag)[int(len(lag)*.9)]:.0f} ms", flush=True)
    for f in [.85, .25, .95, .1, .48]:
        view.click(to_x(duration*f), 530)
        settle(duration*f)
    s = click_drag(view, (to_x(.48*duration), 532), (to_x(.4*duration), 532), steps=16)
    pos = s["screenTime"]
    s = settle(duration*.4)
    old = s["screenZoom"]
    assert s["takes"] == 0
    assert view.click(1332, 153)["modal"]
    text(view, "1.23")
    assert abs(view.frame()["screenZoom"]-1.23) < .002
    view.keypress(ord("Z"), True)
    assert abs(view.frame()["screenZoom"]-old)<.002
    view.keypress(ord("Y"), True)
    assert abs(view.frame()["screenZoom"]-1.23)<.002
    view.keypress(ord("L"))
    view.keypress(46)
    assert abs(view.frame()["screenZoom"]-1.23)<.002, "delete ignored on locked key"
    view.keypress(ord("S"), True)
    def current_key():
        return min(metadata(raw)["curves"][0]["keys"], key=lambda k: abs(k[0]-pos))
    assert current_key()[3] and current_key()[8]
    view.keypress(ord("L"))
    view.click(1170, 315)
    view.keypress(ord("S"), True)
    assert current_key()[2] == 0
    view.click(1265, 315)
    view.keypress(ord("S"), True)
    assert current_key()[2] == 1
    view.click(1377, 315)
    view.keypress(ord("S"), True)
    assert current_key()[2] == 2
    keys = metadata(raw)["curves"][0]["keys"]
    i = keys.index(current_key())
    handle_x = to_x(pos+(keys[i+1][0]-pos)*keys[i][6])
    handle_y = round(700-(keys[i][1]-1)*80)
    click_drag(view, (handle_x, handle_y), (handle_x-15, handle_y-19))
    view.keypress(ord("S"), True)
    key = current_key()
    assert key[7]>.09 and key[6] < 1/3, key
    view.frame("03-bezier", force=True)
    print("PASS scrub, exact value, undo/redo, lock, delete protection and Bezier handles", flush=True)
    view.keypress(ord("L"))
    click_drag(view, (to_x(pos-.58), 530), (to_x(pos+.59), 530), shift=True)
    view.keypress(ord("S"), True)
    before = metadata(raw)
    view.keypress(ord("R"))
    view.keypress(ord("S"), True)
    after = metadata(raw)
    assert current_key()[3] and abs(current_key()[1]-1.23)<.001
    for a, b in zip(before["curves"], after["curves"]):
        assert all(k in b["keys"] for k in a["keys"] if k[3] or k[8])
    view.keypress(27)
    view.frame("04-timeline", force=True)
    view.w,view.h = 612,860
    view.frame()
    view.frame("05-compact", force=True)
    view.click(57,527)
    view.click(56,584)
    view.keypress(ord("K"))
    view.keypress(ord("S"), True)
    assert metadata(raw)["curves"][3]["keys"], "pointer track"
    view.keypress(ord("Z"), True)
    view.keypress(ord("S"), True)
    assert not metadata(raw)["curves"][3]["keys"]
    assert not view.keypress(51,shift=True)["screenEdit"]
    assert view.frame()["takes"]==0 and raw.read_bytes()==original
    print("PASS local regeneration, pointer lane, compact editing, isolated original and timeline", flush=True)


def append(view, exe, raw):
    initial = load_take(view, raw)
    assert initial["takes"] == 0
    edited = metadata(raw)
    assert any(k[3] and abs(k[1]-1.23)<.001 for k in edited["curves"][0]["keys"])
    # Cancel a render first. Do not import anything into the project.
    assert view.keypress(ord("E"), ctrl=True)["busy"]
    view.keypress(27)
    s = state(view, lambda m: not m["busy"])
    assert s["page"]==6 and s["takes"]==0
    folder = raw.parent/"成片"
    assert not list(folder.glob("*.writing")) and not list(folder.glob("*.mp4"))
    view.click(1368,500)
    state(view, lambda m: m["page"] == 3 and not m["busy"] and m["takes"]==1, 90, "render + import")
    final, = folder.glob("*.mp4")
    streams = media_info(exe, final)
    assert streams[0]["codec_name"]=="h264"
    assert int(streams[0]["nb_frames"])==round(edited["duration"]*output_fps(edited))
    assert float(streams[0]["duration"]) > 6.5
    assert streams[0]["width"]*edited["zoom"] <= edited["width"]+.01
    assert streams[0]["height"]*edited["zoom"] <= edited["height"]+.01
    view.frame("06-appended", force=True)
    print(f'PASS reopened project, render cancellation, {streams[0]["width"]} x {streams[0]["height"]} '
          f'and {streams[0]["nb_frames"]} frames, appended once', flush=True)


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe",type=Path,default=ROOT/"pc/build/RelWithDebInfo/WirelessCam.exe")
    parser.add_argument("--check-dir",type=Path,help="Build folder with checks and ffmpeg-dir.txt when testing an installed copy")
    parser.add_argument("--mf",action="store_true",help="Additionally check the raw and rendered files with Media Foundation")
    source=parser.add_mutually_exclusive_group()
    source.add_argument("--capture-own-window",action="store_true")
    source.add_argument("--background-window",action="store_true",help="Real UI capture of an animated test card without moving or clicking the pointer")
    source.add_argument("--take",type=Path,help="Raw test card MP4 from WirelessCamScreenChecks")
    opts=parser.parse_args()
    exe=opts.exe.resolve(strict=True)
    test=((opts.check_dir or exe.parent)/"WirelessCamScreenChecks.exe").resolve(strict=True)
    folder=ROOT/"pc/build/screen-qa"/("ui-"+uuid.uuid4().hex[:8])
    folder.mkdir(parents=True)
    print(folder,flush=True)
    subprocess.run([test,folder/"unit"],check=True,cwd=test.parent)
    if not (opts.capture_own_window or opts.background_window or opts.take):
        return
    v=LocalView(exe,folder,False)
    try:
        if opts.capture_own_window or opts.background_window:
            raw=capture(v,test,folder,opts.background_window)
        else:
            output=v.media/"屏幕录制"
            output.mkdir()
            raw=output/opts.take.name
            for suffix in ("",".mouse",".screen.json"):
                shutil.copyfile(str(opts.take)+suffix,str(raw)+suffix)
            load_take(v,raw)
        if opts.background_window:
            # A covered window must still produce advancing pictures.
            ff=Path((test.parent/"ffmpeg-dir.txt").read_text(encoding="utf8").strip())/"bin"/"ffmpeg.exe"
            frames=subprocess.check_output([ff,"-v","error","-i",raw,"-vf","fps=6,scale=160:90",
                                            "-pix_fmt","gray","-f","rawvideo","-"])
            assert len(frames) >= 35*14400
            differences=[sum(abs(x-y) for x,y in zip(frames[n:n+14400],frames[n-14400:n]))
                         for n in range(14400,len(frames),14400)]
            assert sum(x>500 for x in differences)>=20, "static capture"
            print("PASS advancing frames in Windows Graphics Capture of a covered window",flush=True)
            v.click(717,530)
            state(v,lambda m: m["videoTime"]>1)
            assert v.click(1332,153)["modal"]
            text(v,"1.23")
            v.keypress(ord("L"))
            v.keypress(ord("S"),True)
            v.frame("02-background-curves",force=True)
        else:
            edit(v,test,raw)
    finally:
        finish(v)
    v=LocalView(exe,folder,False)
    try:
        append(v,test,raw)
    finally:
        finish(v)
    if opts.mf:
        verify_windows_player(exe,raw)
    if opts.background_window:
        lost = folder / "source-loss"
        lost.mkdir()
        v = LocalView(exe, lost, False)
        try:
            capture(v, test, lost, background=True, interrupt=True)
        finally:
            finish(v)


if __name__=="__main__":
    main()
