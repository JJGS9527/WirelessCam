"""Smoke-test the local panel with the real renderer and an isolated session."""
import argparse
import http.client
import json
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
import time
import urllib.parse


ROOT = Path(__file__).resolve().parents[1]
BUILD = ROOT / "pc" / "build"


class Frames:
    """Read the same authenticated, length-framed stream as the sidebar."""
    def __init__(self, view, origin=None, key=None, payload=b"{}", expected=200):
        self.conn = http.client.HTTPConnection(view.conn.host, view.conn.port, timeout=10)
        self.conn.request("POST", "/frames", payload, {
            "Content-Type": "application/json", "Origin": origin or view.origin,
            "X-WirelessCam-Session": key or view.key,
        })
        self.response = self.conn.getresponse()
        assert self.response.status == expected, (self.response.status, expected)
        if expected == 200:
            assert self.response.chunked
            assert self.response.getheader("Cache-Control") == "no-store"
        else:
            assert not self.response.read()
        self.shape = None
        self.seq = -1

    def read(self, pixels=None):
        length = struct.unpack("<I", self.response.read(4))[0]
        assert 4 <= length <= 18*1024*1024
        data = self.response.read(length)
        assert len(data) == length
        offset = 4 + struct.unpack_from("<I", data)[0]
        meta = json.loads(data[4:offset])
        assert meta["stream"] == 1 and meta["seq"] > self.seq
        self.seq = meta["seq"]
        rects = []
        shape = (meta["pw"], meta["ph"])
        size = length - offset
        while offset < length:
            x, y, w, h = struct.unpack_from("<4H", data, offset)
            assert w and h and x+w <= shape[0] and y+h <= shape[1]
            offset += 8
            assert data[offset+3] == 255
            rects.append((x, y, w, h))
            if pixels is not None:
                assert len(pixels) == shape[0] * shape[1] * 4
                for row in range(h):
                    src = offset + row * w * 4
                    dst = ((y + row) * shape[0] + x) * 4
                    pixels[dst:dst + w * 4] = data[src:src + w * 4]
            offset += w*h*4
        assert offset == length
        if shape != self.shape and not meta["desktop"]:
            # A second viewer can receive the new workspace dimensions in a
            # metadata-only update. Keep its old canvas until actual pixels arrive.
            if self.shape is None or rects:
                assert rects == [(0, 0, *shape)], ("Missing full first image", self.shape, shape, rects[:2])
                self.shape = shape
        return meta, size, rects

    def close(self):
        self.response.close()
        self.conn.close()

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.close()


class LocalView:
    def __init__(self, exe, folder, demo=True, iphone=False):
        self.work = folder
        self.state = folder / "project"
        self.media = folder / "media"
        self.media.mkdir(exist_ok=True)
        self.session = self.state / "panel-session.json"
        args = [exe, "--panel", "--data-dir", self.state, "--media-dir", self.media]
        if demo:
            args.append("--demo-iphone" if iphone else "--demo")
        self.proc = subprocess.Popen(args, cwd=exe.parent)
        try:
            until = time.monotonic() + 45
            while time.monotonic() < until and self.proc.poll() is None:
                time.sleep(.1)
                try:
                    data = json.loads(self.session.read_text(encoding="utf-8"))
                    if data["pid"] == self.proc.pid and data.get("url"):
                        break
                # Windows may still have the session file exclusively open
                # between its creation and the launcher's first flush.
                except (FileNotFoundError, PermissionError, json.JSONDecodeError):
                    pass
            else:
                raise RuntimeError(f"Panel did not start (code {self.proc.poll()})")
            url = urllib.parse.urlsplit(data["url"])
            assert url.hostname == "127.0.0.1" and len(url.fragment) == 64
            self.origin = "http://" + url.netloc
            self.key = url.fragment
            self.conn = http.client.HTTPConnection(url.hostname, url.port, timeout=30)
            self.w, self.h = 880, 1070
        except Exception:
            self.proc.terminate()
            self.proc.wait(timeout=10)
            raise

    def get(self, path):
        self.conn.request("GET", path)
        result = self.conn.getresponse()
        return result.status, result.read()

    def post(self, payload, expected=200, origin=None, key=None):
        headers = {"Content-Type": "application/json", "Origin": origin or self.origin,
                   "X-WirelessCam-Session": key or self.key}
        self.conn.request("POST", "/view", json.dumps(payload, ensure_ascii=False).encode("utf-8"), headers)
        response = self.conn.getresponse()
        raw = response.read()
        assert response.status == expected, (expected, response.status)
        return raw

    def frame(self, shot="", events=None, action="", scale=1.0, force=False):
        body = dict(events=events or [], action=action, fresh=force, w=self.w, h=self.h, scale=scale)
        raw = self.post(body)
        pos = 4 + struct.unpack_from("<I", raw)[0]
        state = json.loads(raw[4:pos])
        image = raw[pos:]
        if shot:
            assert image.startswith(b"\xff\xd8") and image.endswith(b"\xff\xd9"), state
            (self.work / (shot + ".jpg")).write_bytes(image)
        return state

    def point(self, kind, x, y):
        return [kind, x/self.w, y/self.h, False, False]

    def click(self, x, y):
        return self.frame(events=[self.point("down", x, y), self.point("up", x, y)])

    def keypress(self, vk, ctrl=False, shift=False):
        return self.frame(events=[["key", vk, ctrl, shift]])

    def close(self):
        try:
            assert self.frame(action="quit")["quit"]
            assert self.proc.wait(timeout=20) == 0
            assert not json.loads(self.session.read_text(encoding="utf-8"))["url"]
        finally:
            self.conn.close()
            if self.proc.poll() is None:
                self.proc.terminate()
                self.proc.wait(timeout=10)


def check_stream(view):
    for options in [dict(key="bad", expected=403),
                    dict(origin="http://example.invalid", expected=403),
                    dict(payload=b'{"action":"quit"}', expected=400)]:
        Frames(view, **options).close()
    with Frames(view) as frames:
        first, size, _ = frames.read()
        assert size == 8 + first["pw"] * first["ph"] * 4
        # Exercise a control round trip over a second socket during streaming.
        msg = view.post(dict(w=813, h=901, scale=1.25, inputOnly=True, events=[["key", 112]]))
        assert len(msg) == struct.unpack_from("<I", msg)[0] + 4
        assert json.loads(msg[4:])["modal"]
        for _ in range(90):
            new, size, _ = frames.read()
            if new["modal"] and frames.shape == (1017, 1127):
                break
        else:
            raise AssertionError("Live resize not delivered")
        assert view.post(dict(w=813, h=901, scale=1.25, inputOnly=True, events=[["key", 27]]))
        for _ in range(90):
            meta, size, _ = frames.read()
            if not meta["modal"] and 0 < size < meta["pw"]*meta["ph"]*4:
                break
        else:
            raise AssertionError("No delta after dismissing modal")
    with Frames(view) as frames:
        meta, _, _ = frames.read()
        assert not meta["modal"]
    print("PASS  stream authentication, full/delta images, control, resize and reconnect", flush=True)


def check_overlap(view):
    # A reconnect can overlap the preceding stream. Require a real full
    # image at each new resolution on both clients, even if one is slow.
    with Frames(view) as frames, Frames(view) as second:
        frames.read()
        second.read()
        for width in (894, 910, 813):
            view.post(dict(w=width, h=935, scale=1.25, inputOnly=True, events=[]))
            size = ((width * 5 + 3) // 4, 1169)
            for _ in range(45):
                frames.read()
                second.read()
                if frames.shape == second.shape == size:
                    break
            else:
                raise AssertionError(("Resize missing on overlapping clients", size, frames.shape, second.shape))
    print("PASS  full images on resize for two overlapping clients", flush=True)


def check_prompt_motion(view, first_line_end):
    # Read actual image deltas. A clock and progress bar can advance while the text stands still.
    pixels = bytearray(view.w * view.h * 4)
    samples = []
    with Frames(view) as frames:
        deadline = time.monotonic() + 8
        while time.monotonic() < deadline:
            state, _, _ = frames.read(pixels)
            assert state["promptPlaying"] and state["promptOverlayVisible"]
            fraction = state["promptProgress"] / first_line_end
            if fraction >= .55:
                break
            if samples and fraction - samples[-1][0] < .08:
                continue
            # The second sentence may wrap at its comma. Sample its center, below line one.
            ys = []
            for y in range(127, 149):
                start = (y * view.w + 330) * 4
                ys.extend(y for i in range(start, start + 180 * 4, 4) if min(pixels[i:i+3]) > 125)
            assert ys, "No text found in the preview"
            samples.append((fraction, sum(ys) / len(ys)))
            if fraction >= .32:
                break
    assert len(samples) >= 3 and samples[0][1] - samples[-1][1] > 3, samples
    assert all(a[1] > b[1] for a, b in zip(samples, samples[1:])), samples


def check_prompt_overlay(view):
    # Use the actual hit targets at the smallest supported sidebar size.
    assert (view.w, view.h) == (612, 860)
    assert not view.frame()["promptOverlay"]
    assert view.click(575, 48)["promptOverlayVisible"]
    line = view.point("wheel", 420, 130)
    first_line_end = view.frame(events=[line + [-1]])["promptProgress"]
    assert first_line_end > 0
    assert view.frame(events=[line + [1]])["promptProgress"] == 0
    drag = [view.point("down", 573, 132), view.point("move", 573, 275), view.point("up", 573, 275)]
    assert view.frame(events=drag)["promptOverlayY"] == 1
    view.frame("01-prompt-drag", force=True)
    reset = [view.point(k, 573, 180) for k in ("down", "up", "down", "up")]
    assert view.frame(events=reset)["promptOverlayY"] == 0
    assert view.click(274, 130)["promptPlaying"]
    check_prompt_motion(view, first_line_end)
    paused = view.click(274, 130)
    assert not paused["promptPlaying"] and paused["promptProgress"] > 0
    assert view.frame("01-prompt-paused", force=True)["promptProgress"] == paused["promptProgress"]
    assert not view.click(582, 451)["promptOverlayVisible"]  # photo
    assert view.click(536, 451)["promptOverlayVisible"]      # video
    assert not view.keypress(ord("3"), shift=True)["promptOverlayVisible"]
    assert view.keypress(ord("2"), shift=True)["promptOverlayVisible"]
    assert view.click(40, 14)["promptOverlayVisible"]  # hide the dock
    assert not view.keypress(ord("P"))["promptOverlay"]
    assert not view.click(40, 14)["promptOverlayVisible"]
    print("PASS  live prompter overlay, wheel, drag, camera modes and hidden dock", flush=True)


def check_prompt_sentences(view):
    # One unbroken paragraph. Stepping one line must land at each original UTF-16 offset,
    # even after DirectWrite relayout at a different width. Only the last line means 100%.
    assert (view.w, view.h) == (612, 860)
    assert view.click(151, 47)["text"]
    view.keypress(ord("A"), ctrl=True)
    sentences = ["你好。", "开拍吗？", "他说：“开始吧！”", "放大1.25倍。", "比例16:9。", "好！"]
    text = "".join(sentences)
    view.frame(events=[["text", text]])
    assert not view.keypress(27)["text"]
    assert view.keypress(ord("P"))["promptOverlayVisible"]
    view.frame("01-prompt-sentences", force=True)
    for i, (w, h, x, y) in enumerate([(612, 860, 420, 130), (920, 980, 540, 148)]):
        view.w, view.h = w, h
        assert view.frame(force=True)["promptOverlayVisible"]
        step = view.point("wheel", x, y)
        positions = [len("".join(sentences[:n])) / (len(text) + 1) for n in range(len(sentences) - 1)]
        positions.append(1)
        if i:
            positions.reverse()
        assert abs(view.frame()["promptProgress"] - positions[0]) < .00001
        for expected in positions[1:]:
            position = view.frame(events=[step + [1 if i else -1]])["promptProgress"]
            assert abs(position - expected) < .00001, (w, expected, position)
    assert not view.keypress(ord("P"))["promptOverlay"]
    view.w, view.h = 612, 860
    view.frame(force=True)
    print("PASS  sentence layout, quotation marks, decimals, ratio and shared reading position", flush=True)


def check_framing(view):
    """Exercise the compact Codex controls and real status readout on the synthetic phone."""
    assert (view.w, view.h) == (612, 860)
    assert view.frame()["mode"] == "demo"

    def settled(**expected):
        until = time.monotonic() + 4
        while True:
            state = view.frame()
            if all(state.get(k) == v for k, v in expected.items()):
                return
            if time.monotonic() > until:
                raise AssertionError((expected, {k: state.get(k) for k in expected}))
            time.sleep(.06)

    settled(zoom=1, frameRatio="native")
    view.click(475, 240)
    settled(zoom=1.01)
    view.click(387, 240)
    settled(zoom=1)
    wheel = view.point("wheel", 429, 240)
    view.frame(events=[wheel + [.5], wheel + [.5]])
    settled(zoom=1.01)
    view.frame(events=[wheel + [-1]])
    settled(zoom=1)
    for x, ratio, w, h in [(484,"1:1",2160,2160), (535,"4:3",2880,2160), (578,"3:4",1620,2160),
                           (390,"16:9",3840,2160), (450,"9:16",1206,2144), (330,"native",3840,2160)]:
        view.click(x, 575)
        pw = 720 if ratio == "1:1" else 960 if ratio in ("4:3","3:4") else 1280
        settled(frameRatio=ratio, recordWidth=w, recordHeight=h, previewWidth=pw, previewHeight=720,
                rotation=90 if ratio in ("9:16","3:4") else 0)
        if ratio == "1:1":
            view.frame("framing-compact", force=True)
    print("PASS  compact frame sizes, five presets, buttons and fractional zoom wheel", flush=True)


def check_iphone(view):
    """Hit both camera segments in the smallest stacked Codex layout."""
    assert (view.w, view.h) == (612, 860)
    state = view.frame(force=True)
    assert state["mode"] == "demo" and state["page"] == 2 and not state["canSwitchCamera"]

    def select(x, y, switch, front):
        state = view.click(x, y)
        until = time.monotonic() + 4
        while (state["canSwitchCamera"], state["frontCamera"]) != (switch, front):
            if time.monotonic() > until:
                raise AssertionError(("iPhone panel selector", x, y, state))
            time.sleep(.05)
            state = view.frame()
        assert state["mode"] == "demo" and state["canPhoto"] and state["canFaceShape"]
        assert state["hasTorch"] == state["manualFocus"] == (not front)

    select(516, 546, True, False)
    view.frame("iphone-compact", force=True)
    select(516, 576, True, True)
    view.frame("iphone-front", force=True)
    select(377, 576, True, False)
    view.w, view.h = 880, 1070
    view.frame("iphone-panel", force=True)
    view.w, view.h = 612, 860
    view.frame(force=True)
    select(377, 546, False, False)
    print("PASS  compact iPhone controls, front/back capabilities and Android restore", flush=True)


def check_beauty(view):
    """Only the synthetic phone is permitted to receive Record in these checks."""
    view.w, view.h = 910, 935
    start = view.frame(force=True)
    assert start["mode"] == "demo" and start["canBeauty"] and not start["beauty"]
    view.click(788, 385)
    look = view.click(781, 449)
    assert look["beauty"] and (look["smooth"], look["bright"], look["rosy"]) == (46, 44, 16)
    assert 82 <= view.click(823, 480)["smooth"] <= 88
    skin = view.frame("beauty", force=True)
    assert skin["canFaceShape"]
    keys = ("slim", "eyes", "nose", "chin")

    def values(meta):
        return tuple(meta[k] for k in keys)

    assert values(view.click(865, 420)) == (0, 0, 0, 0)
    last = (0, 0, 0, 0)
    for i, (x, y) in enumerate([(805, 476), (760, 505), (711, 533), (698, 560)]):
        meta = view.click(x, y)
        current = values(meta)
        assert (current[i] < 0 if i == 3 else current[i] > 0), (i, current)
        assert all(last[j] == current[j] for j in range(4) if j != i), (last, current)
        assert all(meta[k] == skin[k] for k in ("smooth", "bright", "rosy"))
        last = current
    view.frame("face", force=True)
    assert values(view.click(872, 505)) == (last[0], 0, last[2], last[3]), "Per-slider reset"
    positive = view.click(800, 560)
    assert positive["chin"] > 0
    reset = view.click(852, 449)
    assert values(reset) == (0, 0, 0, 0) and reset["smooth"] == skin["smooth"]
    view.click(840, 420)

    def recording(expected):
        stop = time.monotonic() + 5
        while time.monotonic() < stop:
            state = view.frame()
            assert state["mode"] == "demo"
            if state["recording"] == expected:
                return state
            time.sleep(.06)
        raise AssertionError("Simulated camera did not change state")

    view.click(775, 337)
    recording(True)
    assert view.click(604, 420)["beauty"], "Recording must lock the pipeline switch"
    view.click(864, 420)
    adjusted = view.click(765, 505)
    assert adjusted["recording"] and adjusted["eyes"] > 0
    view.click(840, 420)
    warm = view.click(850, 450)
    assert warm["eyes"] == adjusted["eyes"], (values(warm), values(adjusted))
    assert warm["recording"] and (warm["smooth"], warm["bright"], warm["rosy"]) == (32, 24, 43)
    off = view.click(621, 450)
    assert values(off) == (0, 0, 0, 0)
    assert off["recording"] and off["beauty"] and (off["smooth"], off["bright"], off["rosy"]) == (0, 0, 0)
    view.click(775, 337)
    recording(False)
    assert not view.click(605, 420)["beauty"]
    assert not view.click(876, 383)["canBeauty"], "Still photo must not claim a video effect"
    assert view.click(833, 383)["canBeauty"]
    view.click(788, 385)
    print("PASS  skin, 4 facial sliders, signed chin, single/group reset, recording and photo mode", flush=True)


def check(exe, work, media=None):
    view = LocalView(exe, work)
    try:
        if media:
            shutil.copyfile(media, view.media / "横屏.mp4")
        for path, filename in [("/", "index.html"), ("/panel.js", "panel.js"), ("/panel.css", "panel.css")]:
            status, body = view.get(path)
            assert status == 200 and view.key.encode() not in body
            assert body == (ROOT / "pc" / "panel" / filename).read_bytes(), "Rebuild the embedded panel assets"
        assert view.get("/panel-session.json")[0] == 404
        view.post({}, expected=403, origin="http://example.invalid")
        view.post({}, expected=403, key="invalid")
        print("PASS  local assets and access checks", flush=True)
        time.sleep(.8)
        capture = view.frame("01-capture", force=True)
        assert capture["mode"] == "demo" and not capture["desktop"]
        assert capture["page"] == 2 and capture["takes"] == 2
        check_stream(view)
        check_beauty(view)
        check_overlap(view)
        assert view.frame(action="offline")["mode"] == "offline"
        assert view.frame(action="demo")["mode"] == "demo"
        time.sleep(.8)
        view.w, view.h = 612, 860
        compact = view.frame("01-compact", force=True)
        assert (compact["w"], compact["h"]) == (view.w, view.h)
        assert view.click(306, 836)["page"] == 3
        view.frame("01-compact-edit", force=True)
        view.keypress(112)
        assert view.frame("01-compact-help", force=True)["modal"]
        assert not view.keypress(27)["modal"]
        assert view.click(225, 836)["page"] == 2
        check_prompt_overlay(view)
        check_prompt_sentences(view)
        check_framing(view)
        check_iphone(view)
        view.w, view.h = 686, 1130
        view.frame("01-tall", force=True)
        print("PASS  compact panel, page navigation and shortcuts", flush=True)
        view.w, view.h = 1440, 840
        view.frame("02-wide", force=True)
        state = view.keypress(ord("3"), shift=True)
        assert state["page"] == 3, state
        view.frame("03-edit", force=True)
        view.w, view.h = 812, 924
        view.frame("04-narrow", force=True, scale=1.25)
        view.keypress(36)
        state = view.keypress(39)
        assert abs(state["time"] - 1/30) < .0001
        view.keypress(39, shift=True)
        cut = view.keypress(ord("S"))
        assert cut["takes"] == 3 and cut["selected"] == 1, cut
        view.frame("05-split", force=True)
        assert view.frame(force=True)["takes"] == 3
        restored = view.keypress(ord("Z"), ctrl=True)
        assert restored["takes"] == 2 and abs(restored["time"] - 31/30) < .001
        view.keypress(112)
        assert view.frame("06-shortcuts", force=True)["modal"]
        assert not view.keypress(27)["modal"]
        print("PASS  native input, frames, undo and reconnect", flush=True)
        assert view.frame(action="live")["mode"] == "demo"  # requires explicit consent
        pending = view.state / "jobs.json"
        sentinel = b'{"jobs":[],"check":"offline-must-not-write-the-transfer-queue"}'
        pending.write_bytes(sentinel)
        real = view.frame(action="offline")
        assert not real["connected"] and real["mode"] == "offline" and real["takes"] == 0, real
        view.frame("07-offline", force=True)
        # The prompter stays in the first column in the compact layout.
        assert view.click(174, 49)["text"]
        view.keypress(ord("A"), ctrl=True)
        view.frame(events=[["text", "第一句，无线相机。"], ["key", 13], ["text", "第二句，侧栏提词。"]])
        assert not view.keypress(27)["text"]
        view.keypress(ord("S"), ctrl=True)
        draft = json.loads((view.state / "prompt.json").read_text(encoding="utf-8"))
        assert "第二句，侧栏提词。" in draft["documents"][0]
        print("PASS  pointer hit-testing, Chinese text and saved prompter draft", flush=True)
        view.keypress(ord("1"), shift=True)
        view.frame("08-pool", force=True)
        view.w, view.h = 612, 860
        view.frame("08-compact-pool", force=True)
        view.w, view.h = 812, 924
        view.frame(force=True)
        if media:
            until = time.monotonic() + 30
            while not view.frame()["sourceReady"]:
                assert time.monotonic() < until, "Source monitor did not load"
                time.sleep(.1)
            pos = view.keypress(39, shift=True)
            assert abs(pos["sourceHead"] - 1) < .0001, pos
            view.keypress(ord("I"))
            view.keypress(39, shift=True)
            marked = view.keypress(ord("O"))
            assert abs(marked["sourceOut"] - marked["sourceIn"] - 61/60) < .0001, marked
            view.w, view.h = 612, 860
            view.frame("08-compact-range", force=True)
            view.frame(events=[view.point("down", 298, 399), view.point("move", 313, 710)])
            view.frame("08-compact-drag", events=[view.point("move", 340, 732)])
            canceled = view.frame(events=[["cancel"]])
            assert canceled["takes"] == 0 and canceled["page"] == 1
            view.w, view.h = 812, 924
            view.frame(force=True)
            view.frame(events=[view.point("down", 317, 462), view.point("move", 334, 789)])
            view.frame("08-insertion",events=[view.point("move", 395, 760)])
            state = view.frame(events=[view.point("up", 395, 760)])
            assert state["takes"] == 1 and state["page"] == 3, state
            assert abs(state["length"] - 61/60) < .0001, state
            view.keypress(32)
            until = time.monotonic() + 15
            while view.frame()["time"] <= 0:
                assert time.monotonic() < until, "Timeline did not start"
                time.sleep(.08)
            playing = view.frame("08-play",force=True)
            assert playing["time"] > 0, playing
            if playing["playing"]:
                view.keypress(32)
            print("PASS  drag selected range from right-hand media pool and play", flush=True)
        view.keypress(ord("5"), shift=True)
        view.frame("09-deliver", force=True)
        assert view.frame(action="desktop")["desktop"]
        assert not view.frame(action="panel")["desktop"]
        assert view.frame("10-reattached", force=True)["page"] == 5
        if media:
            assert view.frame()["takes"] == 1
        assert view.frame(action="demo")["mode"] == "demo"
        active = view.frame(action="offline")
        assert active["mode"] == "offline" and active["takes"] == int(bool(media))
        assert pending.read_bytes() == sentinel
        assert "第二句，侧栏提词。" in json.loads((view.state / "prompt.json").read_text(encoding="utf-8"))["documents"][0]
        view.frame("11-restored",force=True)
        print("PASS  offline session, docking and mode isolation", flush=True)
    finally:
        view.close()
    print("PASS  graceful exit", flush=True)
    iphone_dir = work / "iphone-launch"
    iphone_dir.mkdir()
    view = LocalView(exe, iphone_dir, iphone=True)
    try:
        until = time.monotonic() + 8
        while True:
            state = view.frame()
            assert state["mode"] == "demo" and not state["desktop"]
            if state["canSwitchCamera"] and state["canPhoto"]:
                break
            if time.monotonic() > until:
                raise AssertionError("iPhone launch did not select the iPhone control set")
            time.sleep(.1)
        assert not state["recording"] and not state["frontCamera"]
        view.frame("iphone-panel", force=True)
    finally:
        view.close()
    print("PASS  direct iPhone demo launch in an isolated panel", flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path, default=BUILD / "RelWithDebInfo" / "WirelessCam.exe")
    parser.add_argument("--media", type=Path, help="The 3-second 60 fps test source from check-editor.py")
    opt = parser.parse_args()
    folder = Path(tempfile.mkdtemp(prefix="panel-check-", dir=BUILD))
    print("Panel checks", folder, flush=True)
    check(opt.exe.resolve(strict=True), folder, opt.media)
