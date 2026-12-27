"""Live phone framing check. Requires PyAV, Pillow, NumPy and a paired camera.

Close the desktop client first. This temporarily opens the real camera/mic.
Frames are inspected in memory. Only new files acknowledged by this session
are removed. The original settings and the pre-existing media are checked.
"""
import argparse
import io
import json
import re
import time

import av
import numpy as np
from PIL import Image, ImageOps

import wcam_client as wcam


def check(condition, detail):
    if not condition:
        raise RuntimeError(detail)


def sample(frame):
    return frame.reformat(160, 90, format="gray").to_ndarray().astype(float)


def check_ratio(w, h, ratio):
    if ratio != "native":
        x, y = map(int, ratio.split(":"))
        check(x * h == y * w, f"Expected {ratio}, got {w}x{h}")


def check_bars(image, aspect):
    # Aspect is the source divided by destination width:height.
    if aspect > 1:
        aspect, image = 1 / aspect, image.T
    edge = int(image.shape[1] * (1 - aspect) * .4)
    if edge:
        check(max(np.mean(image[:, :edge]), np.mean(image[:, -edge:])) < 6, "missing margins")


def examine(clip, preview, plan, fps):
    with av.open(io.BytesIO(clip)) as src:
        stream = src.streams.video[0]
        check(stream.codec_context.name == plan["codec"], "unexpected bitstream codec")
        timestamps = []
        images = []
        for index, frame in enumerate(src.decode(stream)):
            if not index:
                angle = (-frame.rotation) % 360
                width, height = frame.width, frame.height
            timestamps.append(frame.time)
            if index < 8:
                images.append(sample(frame))
    check(len(timestamps) > 8, "missing video")
    check(angle == plan["rotation"], f"MP4 angle {angle}, expected {plan['rotation']}")
    check((width, height) == (plan["width"], plan["height"]), "encoder shape changed")
    check(len(timestamps) == plan["videoFrames"], "lost pictures while decoding")
    steps = np.diff(timestamps)
    check(np.min(steps) > 0, "non-monotone video samples")
    with av.open(io.BytesIO(preview), format="h264") as src:
        live = []
        for _, frame in zip(range(8), src.decode(video=0)):
            check(frame.width * height == frame.height * width, "preview and recording aspect mismatch")
            live.append(sample(frame))
    check(live, "undecodable preview")
    best = min(np.mean(np.abs(a-b)) for a in live for b in images)
    iw = plan.get("frameInputWidth", 16)
    ih = plan.get("frameInputHeight", 9)
    aspect = (ih/iw if (angle - plan["sourceRotation"]) % 180 else iw/ih) / (width / height)
    bars = plan["frameFit"] == "fit" and abs(aspect - 1) > .01
    if bars:
        for img in (live[0], images[0]):
            check_bars(img, aspect)
    if angle % 180:
        width, height = height, width
    check_ratio(width, height, plan.get("frameRatio", "native"))
    if "frameInputWidth" in plan:
        sw, sh = (ih, iw) if plan["sourceRotation"] % 180 else (iw, ih)
        k = (min if plan["frameFit"] == "fit" else max)(width / sw, height / sh)
        check(k <= 1.0, "recording enlarged the source")
        check((width, height) == (plan["recordWidth"], plan["recordHeight"]), "display dimensions")
        sample_size = (min(sw, int(width / k + 1e-6)), min(sh, int(height / k + 1e-6)))
        active_size = (min(width, int(sw * k + 1e-6)), min(height, int(sh * k + 1e-6)))
        check(sample_size == (plan["sampleWidth"], plan["sampleHeight"]), "input rectangle")
        check(active_size == (plan["imageWidth"], plan["imageHeight"]), "active area")
        print(f"input {iw}x{ih}, sample {sample_size}, scale {k:.5f}, active {active_size}")
    rate = 1 / np.mean(steps)
    print(f"MP4 {plan['codec']} {width}x{height} {len(timestamps)} frames, {rate:.2f}/{fps} fps, "
          f"max gap {max(steps)*1000:.1f}ms, preview MAE {best:.1f}/255, "
          f"lock OK, {'bars OK' if bars else 'fill'}")
    check(rate >= fps * .8, "slow video")


class PhoneCheck:
    def __init__(self, client):
        self.c = client
        welcome = client.welcome
        check(not welcome.get("recording"), "Recording in progress")
        check(welcome.get("capabilities", {}).get("canFrameMode"), "Requires framing support")
        self.original = welcome["settings"]
        self.previous = {item["name"] for item in client.list_files()}
        self.ours = set()
        self.touched = set()

    def own(self, name, suffix):
        pattern = r"(VID|IMG)_[0-9_]+\." + suffix
        check(re.fullmatch(pattern, name) and name not in self.previous, "Unrecognized media")
        self.ours.add(name)

    def read(self, name):
        check(name in self.ours, "Expected a fresh result")
        with self.c.http("GET", "/files/" + name) as response:
            return response.read()

    def cleanup(self):
        for name in list(self.ours):
            check(self.c.delete(name)["deleted"] == name, "Test media removal failed")
            self.ours.remove(name)

    def setup(self, patch):
        self.touched.update(patch)
        if "frameRatio" in self.original:
            self.touched.add("frameRatio")
        self.c.drain()
        self.c.send({"type": "set", "settings": patch})
        actual = self.c.wait_for("settings", timeout=22)["settings"]
        for key, value in patch.items():
            check(actual.get(key) == value, "Setting not accepted: " + key)
        source = actual["rotation"]
        expected = {"landscape": 0, "portrait": 90}.get(actual["frameMode"])
        status = self.c.wait_for("status", timeout=12, pred=lambda s:
             (source < 0 or source == s.get("sourceRotation")) and
             (expected is None or expected == s["rotation"]) and not s["recording"])
        time.sleep(.65)
        print(f"{actual['mode']} {actual['frameMode']} {actual['frameFit']} "
              f"{'gravity' if source < 0 else 'manual'} {status['sourceRotation']} -> {status['rotation']}")
        return status

    def record(self, mode, fit, rotation, width=1920, fps=30, seconds=2.6, ratio="native", codec="h264"):
        patch = dict(mode="video", videoWidth=width, videoHeight=width*9//16,
                     fps=fps, codec=codec, rotation=rotation, frameMode=mode, frameFit=fit)
        if "frameRatio" in self.original:
            patch["frameRatio"] = ratio
        status = self.setup(patch)
        c = self.c
        c.drain()
        capture = []
        def video(flags, pts, data):
            if capture or flags & 1:
                capture.append((pts, data))
        c.video_cb = video
        c.send({"type": "keyframe"})
        recording = False
        locked = False
        try:
            c.send({"type": "recordStart"})
            recording = True
            started = c.wait_for("recordStarted", timeout=12)
            check(started["file"] not in self.previous, "Unexpected filename")
            start = time.monotonic()
            time.sleep(.35)
            c.send({"type":"set", "settings":{"frameMode":"auto"}})
            answer = c.wait_for(("error", "settings"), timeout=3, errors=False)
            locked = answer.get("code") == "busy"
            time.sleep(max(0, seconds - (time.monotonic()-start)))
        finally:
            c.video_cb = None
            if recording:
                c.send({"type": "recordStop"})
                finished = c.wait_for("recordFinished", timeout=25)
                self.own(finished["file"], "mp4")
                check(finished["sidecar"] == finished["file"][:-4]+".json", "Sidecar mismatch")
                self.own(finished["sidecar"], "json")
        check(finished["file"] == started["file"], "Wrong take")
        check(finished.get("frameRatio", "native") == ratio, "Unexpected frame ratio")
        check(locked and finished["frameMode"] == mode and finished["frameFit"] == fit, "Unlocked recording")
        check(finished["sourceRotation"] == started["sourceRotation"], "Pose changed during take")
        check(len(capture) >= 5, "Insufficient live preview")
        hz = (len(capture)-1)*1e6 / (capture[-1][0] - capture[0][0])
        print(f"live {len(capture)} frames, {hz:.2f} fps")
        meta = json.loads(self.read(finished["sidecar"]))
        check(all(meta[k] == finished[k] for k in ("frameMode", "frameFit", "sourceRotation", "rotation")),
              "Sidecar mismatch")
        if "recordWidth" in finished:
            for k in ("recordWidth", "recordHeight", "sampleWidth", "sampleHeight", "imageWidth",
                      "imageHeight", "frameInputWidth", "frameInputHeight"):
                check(meta[k] == started[k] == finished[k] == status.get(k), f"{k} changed")
        data = self.read(finished["file"])
        self.cleanup()
        examine(data, b"".join(buf for _,buf in capture), finished, fps)

    def photo(self, mode, fit, rotation, photo_mode=True, ratio="native"):
        patch = dict(mode="photo" if photo_mode else "video",
                     frameMode=mode, frameFit=fit, rotation=rotation)
        if "frameRatio" in self.original:
            patch["frameRatio"] = ratio
        status = self.setup(patch)
        c = self.c
        c.send({"type": "photo"})
        event = c.wait_for("photoTaken", timeout=26)
        self.own(event["file"], "jpg")
        data = self.read(event["file"])
        self.cleanup()
        with Image.open(io.BytesIO(data)) as image:
            w, h = image.size
            if image.getexif().get(274, 1) in (5, 6, 7, 8):
                w, h = h, w
            check_ratio(w, h, ratio)
            image.draft("RGB", (640,480))
            oriented = ImageOps.exif_transpose(image)
            if ratio != "1:1":
                check((w > h) == (mode == "landscape"), "Wrong JPEG orientation")
            if fit == "fit":
                source = 4/3 if photo_mode else 16/9
                if status.get("frameInputHeight"):
                    source = status["frameInputWidth"] / status["frameInputHeight"]
                if event["sourceRotation"] % 180:
                    source = 1 / source
                check_bars(np.asarray(oriented.convert("L").resize((128,128))), source / (w/h))
        print("JPEG %dx%d, %dms, EXIF OK" % (w,h,event["ms"]))

    def native_zoom(self):
        self.setup(dict(zoom=1.0))

    def zoom(self):
        self.touched.add("zoom")
        widths = []
        for hundredth in (100, 101, 102, 103, 111, 112):
            self.c.drain()
            self.c.send({"type": "set", "settings": {"zoom": hundredth/100}})
            self.c.wait_for("settings", pred=lambda e: e["settings"]["zoom"] == hundredth/100)
            for _ in range(2):
                status = self.c.wait_for("status", pred=lambda s: s["zoom"] == hundredth/100)
            widths.append(status.get("cropWidth"))
        print("0.01 zoom accepted, reported sensor crop widths", widths)

    def run(self, cases):
        try:
            for case in cases:
                getattr(self, case[0])(*case[1:])
        finally:
            try:
                if self.touched:
                    patch = {k: self.original[k] for k in self.touched}
                    self.c.drain()
                    self.c.send({"type":"set", "settings":patch})
                    self.c.wait_for("settings", timeout=24, errors=False, pred=lambda e:
                        all(e["settings"].get(k) == v for k,v in patch.items()))
                    print("Restored camera settings")
            finally:
                self.cleanup()
                check(self.previous == {f["name"] for f in self.c.list_files()}, "Media list changed")
                print("Media list unchanged")


CASES = [
    ("record", "portrait", "fill", -1),
    ("record", "landscape", "fit", 90),
    ("record", "portrait", "fit", 0),
    ("record", "landscape", "fill", 270),
    ("photo", "portrait", "fill", 0),
    ("photo", "landscape", "fit", 90),
]


RATIOS = [("landscape", "1:1"), ("landscape", "4:3"), ("portrait", "3:4"),
          ("landscape", "16:9"), ("portrait", "9:16")]
RATIO_CASES = [("record", mode, "fill", -1, 1920, 30, 2.2, ratio) for mode,ratio in RATIOS] + [
    ("photo", mode, "fill", -1, True, ratio) for mode,ratio in RATIOS]


def quality_cases(caps):
    """More demanding profiles are opt-in and only requested when advertised."""
    def supported(width, fps, codec="h264"):
        return any(o["width"] == width and o["codec"] == codec and fps in o["fps"]
                   for o in caps["videoOptions"])
    cases = []
    if supported(3840, 30):
        cases += [("record", m, "fill", -1, 3840, 30, 3.0, r) for m,r in RATIOS]
        cases += [("record", "landscape", "fill", 90, 3840, 30, 3.0, "16:9"),
                  ("record", "portrait", "fill", 0, 3840, 30, 3.0, "9:16"),
                  ("record", "landscape", "fit", 90, 3840, 30, 3.0, "16:9")]
    if supported(1920, 60):
        cases += [("record", "landscape", "fill", 90, 1920, 60, 3.0, "16:9")]
    if supported(3840, 60, "hevc"):
        cases += [("record", "landscape", "fill", 90, 3840, 60, 3.0, "16:9", "hevc")]
    if supported(1920, 120):
        cases += [("record", "landscape", "fill", 90, 1920, 120, 3.0, "16:9")]
    return cases


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", required=True)
    parser.add_argument("--run", action="store_true", required=True, help="Allow real capture on this idle device")
    parser.add_argument("--quality", action="store_true", help="Also exercise available 4K and 60 fps modes")
    args = parser.parse_args()
    peer = wcam.Client(args.host)
    try:
        caps = peer.welcome["capabilities"]
        extra = []
        if caps.get("frameRatios"):
            extra = RATIO_CASES + (quality_cases(caps) if args.quality else []) + [("zoom",)]
        PhoneCheck(peer).run([("native_zoom",)] + CASES + extra)
    finally:
        peer.close()
