#!/usr/bin/env python3
"""Command-line client for the WirelessCam phone app (used to test the phone side).

Protocol: see docs/protocol.md. Only the Python standard library is needed.

Examples (replace 192.0.2.x and <PIN> with the address and code on the phone)
  python tools/wcam_client.py discover
  python tools/wcam_client.py --phone 192.0.2.227 --pin <PIN> info
  python tools/wcam_client.py --phone 192.0.2.227 preview --seconds 10 --out preview.h264
  python tools/wcam_client.py --phone 192.0.2.227 set "{\"zoom\": 3}"
  python tools/wcam_client.py --phone 192.0.2.227 photo --download out
  python tools/wcam_client.py --phone 192.0.2.227 record --seconds 10 --download out
  python tools/wcam_client.py --phone 192.0.2.227 files
  python tools/wcam_client.py --phone 192.0.2.227 selftest --out out --ffprobe path\\to\\ffprobe.exe

The token received when pairing with --pin is saved in tools/.wcam_tokens.json and reused.
"""

import argparse
import ipaddress
import re
import json
import os
import queue
import socket
import struct
import subprocess
import sys
import threading
import time
import urllib.error
import urllib.request
import urllib.parse

from tool_paths import find_media_tool

CONTROL_PORT = 47801
HTTP_PORT = 47802
DISCOVERY_PORT = 47803
TOKEN_FILE = os.path.join(os.path.dirname(os.path.abspath(__file__)), ".wcam_tokens.json")
# Default phone address: environment variable WCAM_PHONE or the file tools/.wcam_phone.txt.
PHONE_FILE = os.path.join(os.path.dirname(os.path.abspath(__file__)), ".wcam_phone.txt")

FRAME_JSON = 1
FRAME_VIDEO = 2


def load_tokens():
    try:
        with open(TOKEN_FILE, "r", encoding="utf-8") as f:
            return json.load(f)
    except (OSError, ValueError):
        return {}


def save_token(host, token):
    tokens = load_tokens()
    tokens[host] = token
    with open(TOKEN_FILE, "w", encoding="utf-8") as f:
        json.dump(tokens, f, indent=2)


class PhoneError(Exception):
    pass


class NoRedirect(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, *args, **kwargs):
        return None


# The phone is the endpoint, not the computer's configured HTTP proxy.
DIRECT_HTTP = urllib.request.build_opener(urllib.request.ProxyHandler({}), NoRedirect())


def phone_file(name):
    if not name or re.search(r'[\\/:*?"<>|\x00-\x1f]', name) or name[-1] in " .":
        raise ValueError("Expected a single file name from the phone")
    return "/files/" + urllib.parse.quote(name, safe="")


class Client:
    """One control connection: JSON messages, preview video and clock sync."""

    def __init__(self, host, pin=None, token=None, port=CONTROL_PORT):
        self.host = host = str(ipaddress.IPv4Address(host))
        self.sock = socket.create_connection((host, port), timeout=5)
        self.sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        self.send_lock = threading.Lock()
        self.events = queue.Queue()
        self.backlog = []
        self.video_cb = None
        self.video_frames = 0
        self.video_bytes = 0
        self.closed = False
        self.best_rtt_ns = None
        self.offset_ns = None  # phone monotonic - PC perf_counter
        token = token if token is not None else ("" if pin else load_tokens().get(host, ""))
        self.send({"type": "hello", "token": token or "", "pin": pin or "", "client": "wcam_client.py"})
        typ, payload = self._read_frame()
        msg = json.loads(payload.decode("utf-8")) if typ == FRAME_JSON else {}
        if msg.get("type") == "error":
            raise PhoneError("%s: %s" % (msg.get("code"), msg.get("message")))
        if msg.get("type") != "welcome":
            raise PhoneError("unexpected first message")
        if msg.get("token") and msg.get("token") != token:
            save_token(host, msg["token"])
        self.token = msg.pop("token", None) or token
        self.welcome = msg
        self.sock.settimeout(None)
        threading.Thread(target=self._read_loop, daemon=True).start()
        threading.Thread(target=self._ping_loop, daemon=True).start()

    # -- wire

    def send(self, obj):
        data = json.dumps(obj).encode("utf-8")
        frame = struct.pack(">IB", len(data) + 1, FRAME_JSON) + data
        with self.send_lock:
            self.sock.sendall(frame)

    def _recv_exact(self, n):
        buf = bytearray()
        while len(buf) < n:
            chunk = self.sock.recv(n - len(buf))
            if not chunk:
                raise ConnectionError("connection closed by the phone")
            buf += chunk
        return bytes(buf)

    def _read_frame(self):
        (length,) = struct.unpack(">I", self._recv_exact(4))
        if length < 1 or length > 16 * 1024 * 1024:
            raise ConnectionError("bad frame length %d" % length)
        typ = self._recv_exact(1)[0]
        return typ, self._recv_exact(length - 1)

    def _read_loop(self):
        try:
            while not self.closed:
                typ, payload = self._read_frame()
                if typ == FRAME_JSON:
                    msg = json.loads(payload.decode("utf-8"))
                    if msg.get("type") == "pong":
                        self._on_pong(msg)
                    else:
                        self.events.put(msg)
                elif typ == FRAME_VIDEO:
                    flags = payload[0]
                    (pts,) = struct.unpack(">q", payload[1:9])
                    data = payload[9:]
                    self.video_frames += 1
                    self.video_bytes += len(data)
                    cb = self.video_cb
                    if cb:
                        cb(flags, pts, data)
        except Exception as e:  # noqa: BLE001 - report and stop
            if not self.closed:
                self.events.put({"type": "_closed", "message": str(e)})

    def _ping_loop(self):
        i = 0
        while not self.closed:
            i += 1
            try:
                self.send({"type": "ping", "id": i, "t0": time.perf_counter_ns()})
            except OSError:
                return
            time.sleep(1.0)

    def _on_pong(self, msg):
        t3 = time.perf_counter_ns()
        t0, t1, t2 = int(msg["t0"]), int(msg["t1"]), int(msg["t2"])
        rtt = (t3 - t0) - (t2 - t1)
        if self.best_rtt_ns is None or rtt < self.best_rtt_ns:
            self.best_rtt_ns = rtt
            self.offset_ns = ((t1 - t0) + (t2 - t3)) // 2

    def close(self):
        self.closed = True
        # Wake the receiver even if the blocking recv() still owns the socket.
        try:
            self.sock.shutdown(socket.SHUT_RDWR)
        except OSError:
            pass
        try:
            self.sock.close()
        except OSError:
            pass

    # -- helpers

    def wait_for(self, types, timeout=10.0, pred=None, errors=True):
        """Next message whose type is in `types` (and matches `pred`). Raises on phone errors.

        Other messages (except status/device/settings updates) are kept and returned by drain()."""
        if isinstance(types, str):
            types = (types,)
        deadline = time.time() + timeout
        while True:
            left = deadline - time.time()
            if left <= 0:
                raise TimeoutError("no %s within %.0f s" % ("/".join(types), timeout))
            try:
                msg = self.events.get(timeout=left)
            except queue.Empty:
                continue
            t = msg.get("type")
            if t == "_closed":
                raise ConnectionError(msg.get("message"))
            if errors and t == "error":
                raise PhoneError("%s: %s" % (msg.get("code"), msg.get("message")))
            if t in types and (pred is None or pred(msg)):
                return msg
            if t not in ("status", "device", "settings", "previewFormat"):
                self.backlog.append(msg)

    def drain(self):
        out = self.backlog
        self.backlog = []
        while True:
            try:
                out.append(self.events.get_nowait())
            except queue.Empty:
                return out

    def latest_status(self, wait=1.5):
        """Most recent status message within `wait` seconds."""
        end = time.time() + wait
        last = None
        while time.time() < end:
            try:
                msg = self.events.get(timeout=max(0.01, end - time.time()))
            except queue.Empty:
                break
            if msg.get("type") == "status":
                last = msg
            elif msg.get("type") == "error":
                raise PhoneError("%s: %s" % (msg.get("code"), msg.get("message")))
        return last

    def set(self, settings, timeout=15.0):
        self.send({"type": "set", "settings": settings})
        return self.wait_for("settings", timeout=timeout)["settings"]

    # -- HTTP

    def http(self, method, path, timeout=30):
        req = urllib.request.Request("http://%s:%d%s" % (self.host, HTTP_PORT, path), method=method)
        req.add_unredirected_header("X-Wcam-Token", self.token)
        return DIRECT_HTTP.open(req, timeout=timeout)

    def list_files(self):
        with self.http("GET", "/files") as r:
            return json.loads(r.read().decode("utf-8"))["files"]

    def download(self, name, out_dir):
        os.makedirs(out_dir, exist_ok=True)
        path = os.path.join(out_dir, name)
        t0 = time.time()
        with self.http("GET", phone_file(name), timeout=60) as r, open(path, "wb") as f:
            total = 0
            while True:
                chunk = r.read(1024 * 1024)
                if not chunk:
                    break
                f.write(chunk)
                total += len(chunk)
        dt = max(time.time() - t0, 1e-6)
        return path, total, total / dt

    def delete(self, name):
        with self.http("DELETE", phone_file(name)) as r:
            return json.loads(r.read().decode("utf-8"))

    def log(self):
        with self.http("GET", "/log") as r:
            return r.read().decode("utf-8", "replace")


# ---------------------------------------------------------------------------- utilities


def discover(timeout=2.0):
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
    s.settimeout(0.3)
    s.sendto(b"WCAM_DISCOVER", ("255.255.255.255", DISCOVERY_PORT))
    found = {}
    end = time.time() + timeout
    while time.time() < end:
        try:
            data, addr = s.recvfrom(2048)
        except socket.timeout:
            continue
        try:
            found[addr[0]] = json.loads(data.decode("utf-8"))
        except ValueError:
            pass
    return found


def jpeg_size(path):
    """(width, height) from the first SOF marker of a JPEG file."""
    with open(path, "rb") as f:
        data = f.read()
    i = 2
    while i < len(data) - 9:
        if data[i] != 0xFF:
            i += 1
            continue
        marker = data[i + 1]
        if marker in (0xC0, 0xC1, 0xC2):
            h, w = struct.unpack(">HH", data[i + 5:i + 9])
            return w, h
        if marker in (0xD8, 0x01) or 0xD0 <= marker <= 0xD7:
            i += 2
            continue
        (seglen,) = struct.unpack(">H", data[i + 2:i + 4])
        i += 2 + seglen
    return None


def find_ffprobe():
    return find_media_tool("ffprobe", optional=True)


def ffprobe(exe, path):
    out = subprocess.run(
        [exe, "-v", "error", "-show_streams", "-show_format", "-count_frames", "-of", "json", path],
        capture_output=True, text=True, timeout=300,
    )
    if out.returncode != 0:
        raise RuntimeError(out.stderr.strip())
    return json.loads(out.stdout)


def summarize_probe(info):
    fmt = info.get("format", {})
    parts = ["%.2f s" % float(fmt.get("duration", 0)), "%.1f MB" % (int(fmt.get("size", 0)) / 1e6)]
    for s in info.get("streams", []):
        if s.get("codec_type") == "video":
            rot = ""
            for sd in s.get("side_data_list", []) or []:
                if "rotation" in sd:
                    rot = " rot=%s" % sd["rotation"]
            parts.append("video %s %sx%s %s fps, %s frames%s" % (
                s.get("codec_name"), s.get("width"), s.get("height"),
                s.get("avg_frame_rate"), s.get("nb_read_frames"), rot))
        elif s.get("codec_type") == "audio":
            parts.append("audio %s %s Hz %s ch" % (s.get("codec_name"), s.get("sample_rate"), s.get("channels")))
    return ", ".join(parts)


def fraction(text):
    try:
        a, b = text.split("/")
        return float(a) / float(b) if float(b) else 0.0
    except (ValueError, AttributeError):
        return 0.0


def preview_fps(c, settings_list, seconds=4.0):
    """Preview frame rate (and camera fps from status) for each settings object."""
    for s in settings_list:
        c.set(s)
        time.sleep(1.5)
        n = {"frames": 0, "first": None, "last": None}

        def on_video(flags, pts, data):
            n["frames"] += 1
            if n["first"] is None:
                n["first"] = pts
            n["last"] = pts

        c.video_cb = on_video
        st = c.latest_status(seconds) or {}
        c.video_cb = None
        dur = (n["last"] - n["first"]) / 1e6 if n["frames"] > 1 else 0
        fps = (n["frames"] - 1) / dur if dur > 0 else 0
        print("%-50s preview %5.1f fps | camera %s fps, exposure %s ns, frame %s ns, iso %s" % (
            json.dumps(s), fps, st.get("fps"), st.get("exposureNs"), st.get("frameDurationNs"), st.get("iso")), flush=True)


def omit_matrix(c, seconds=4.0):
    """With stabilization off the camera slowed to ~5 fps: leave out one group of request keys at a time."""
    c.set({"mode": "video", "videoWidth": 1920, "videoHeight": 1080, "fps": 30, "codec": "h264", "zoom": 1.0,
           "stabilization": False, "exposureMode": "auto", "wbMode": "auto"}, timeout=25)
    groups = [[], ["eis"], ["focal"], ["crop"], ["focal", "crop"], ["af"], ["mode"], ["ae", "aeComp", "aeLock"],
              ["awb", "awbLock"], ["flash"], ["fps"], []]
    for g in groups:
        c.send({"type": "debugOmit", "groups": g})
        time.sleep(1.5)
        n = {"frames": 0, "first": None, "last": None}

        def on_video(flags, pts, data):
            n["frames"] += 1
            if n["first"] is None:
                n["first"] = pts
            n["last"] = pts

        c.video_cb = on_video
        st = c.latest_status(seconds) or {}
        c.video_cb = None
        dur = (n["last"] - n["first"]) / 1e6 if n["frames"] > 1 else 0
        fps = (n["frames"] - 1) / dur if dur > 0 else 0
        print("omit %-32s preview %5.1f fps | camera %s fps" % (",".join(g) or "(nothing)", fps, st.get("fps")), flush=True)
    c.send({"type": "debugOmit", "groups": []})


def long_test(c, seconds, out_dir, settings):
    """One long recording: frame rate over time, phone temperature, then check the file."""
    os.makedirs(out_dir, exist_ok=True)
    s = c.set(dict(settings, mode="video", zoom=1.0, stabilization=False), timeout=25)
    print("settings: %sx%s %s %d fps, %s bit/s" % (s["videoWidth"], s["videoHeight"], s["codec"], s["fps"], s["bitrate"] or "auto"), flush=True)
    time.sleep(2)
    c.drain()
    c.send({"type": "recordStart"})
    started = c.wait_for("recordStarted", timeout=10)
    t0 = time.time()
    status, device = {}, {}
    last_print = 0
    while time.time() - t0 < seconds:
        try:
            msg = c.events.get(timeout=0.5)
        except queue.Empty:
            continue
        if msg.get("type") == "status":
            status = msg
        elif msg.get("type") == "device":
            device = msg
        elif msg.get("type") == "error":
            print("  ERROR:", msg, flush=True)
        if time.time() - last_print >= 15:
            last_print = time.time()
            print("  t=%4.0fs camera %s fps, %.0f MB written | battery %s%% %s C thermal %s, free %.1f GB" % (
                time.time() - t0, status.get("fps"), status.get("recordBytes", 0) / 1e6, device.get("battery"),
                device.get("batteryTempC"), device.get("thermal"), device.get("freeBytes", 0) / 1e9), flush=True)
    c.send({"type": "recordStop"})
    fin = c.wait_for("recordFinished", timeout=30)
    dur = fin["durationUs"] / 1e6
    print("finished %s: %.1f MB, %.1f s, %d frames = %.2f fps, start delay %s ms" % (
        fin["file"], fin["bytes"] / 1e6, dur, fin["videoFrames"], (fin["videoFrames"] - 1) / dur, started.get("startDelayMs")), flush=True)
    path, size, speed = c.download(fin["file"], out_dir)
    print("download: %.1f MB at %.1f MB/s" % (size / 1e6, speed / 1e6), flush=True)
    if size != fin["bytes"]:
        raise PhoneError("Incomplete download. Original retained on phone.")
    exe = find_ffprobe()
    if exe:
        print("ffprobe:", summarize_probe(ffprobe(exe, path)), flush=True)
    c.delete(fin["file"])
    c.delete(fin["sidecar"])


def watch(c, seconds):
    """Prints preview fps, camera fps and phone temperature every 2 seconds."""
    n = {"frames": 0}

    def on_video(flags, pts, data):
        n["frames"] += 1

    c.send({"type": "keyframe"})
    c.video_cb = on_video
    start = time.time()
    last_frames, last_t = 0, start
    device = {}
    status = {}
    while time.time() - start < seconds:
        end = time.time() + 2.0
        while time.time() < end:
            try:
                msg = c.events.get(timeout=max(0.01, end - time.time()))
            except queue.Empty:
                break
            if msg.get("type") == "status":
                status = msg
            elif msg.get("type") == "device":
                device = msg
            elif msg.get("type") in ("error", "bye", "_closed"):
                print("  event:", msg, flush=True)
        now = time.time()
        fps = (n["frames"] - last_frames) / (now - last_t)
        last_frames, last_t = n["frames"], now
        print("t=%5.1fs preview %5.1f fps | camera %s fps | battery %s%% %s C thermal %s" % (
            now - start, fps, status.get("fps"), device.get("battery"), device.get("batteryTempC"), device.get("thermal")), flush=True)
    c.video_cb = None


def flag_matrix(c, seconds=4.0):
    """Rebuild the phone's pipeline with diagnostic variations and measure the preview frame rate."""
    c.set({"mode": "video", "videoWidth": 1920, "videoHeight": 1080, "fps": 30, "codec": "h264", "zoom": 1.0,
           "stabilization": False, "exposureMode": "auto", "wbMode": "auto"}, timeout=25)
    sets = [[], ["plainPreview"], ["plainRecorder"], ["noRecorder"], ["noJpeg"], ["jpegVideoSize"],
            ["plainPreview", "plainRecorder", "jpegVideoSize"], []]
    for flags in sets:
        c.send({"type": "debugFlags", "flags": flags})
        time.sleep(3.0)
        n = {"frames": 0, "first": None, "last": None}

        def on_video(flags_, pts, data):
            n["frames"] += 1
            if n["first"] is None:
                n["first"] = pts
            n["last"] = pts

        c.send({"type": "keyframe"})
        c.video_cb = on_video
        st = c.latest_status(seconds) or {}
        c.video_cb = None
        dur = (n["last"] - n["first"]) / 1e6 if n["frames"] > 1 else 0
        fps = (n["frames"] - 1) / dur if dur > 0 else 0
        print("flags %-48s preview %5.1f fps | camera %s fps" % (",".join(flags) or "(none)", fps, st.get("fps")), flush=True)
    c.send({"type": "debugFlags", "flags": []})


def lens_matrix(c):
    """Which lens switches make the camera fail? Each case is a list of settings applied in order."""
    cases = [
        ("eis off: 0.6 -> 1.0", [{"stabilization": False, "zoom": 0.6}, {"zoom": 1.0}]),
        ("eis on: 0.6 -> 2.0", [{"stabilization": True, "zoom": 0.6}, {"zoom": 2.0}]),
        ("eis on: 0.6 -> eis off -> 1.0 -> eis on", [{"stabilization": True, "zoom": 0.6}, {"stabilization": False}, {"zoom": 1.0}, {"stabilization": True}]),
        ("eis on: 1.0 -> 0.6", [{"stabilization": True, "zoom": 1.0}, {"zoom": 0.6}]),
        ("eis on: 0.6 -> 1.0", [{"stabilization": True, "zoom": 0.6}, {"zoom": 1.0}]),
    ]
    c.set({"mode": "video", "videoWidth": 1920, "videoHeight": 1080, "fps": 30, "codec": "h264", "zoom": 1.0}, timeout=25)
    for label, steps in cases:
        c.drain()
        failed = None
        for s in steps:
            c.send({"type": "set", "settings": s})
            end = time.time() + 2.0
            while time.time() < end and not failed:
                try:
                    msg = c.events.get(timeout=0.2)
                except queue.Empty:
                    continue
                if msg.get("type") == "error":
                    failed = msg.get("message")
            if failed:
                break
        print("%-4s %-45s %s" % ("FAIL" if failed else "OK", label, failed or ""), flush=True)
        if failed:
            time.sleep(8)
            c.drain()
    c.set({"stabilization": True, "zoom": 1.0})


def photo_matrix(c, out_dir):
    """Which settings make a photo in video mode fail? One photo per combination."""
    os.makedirs(out_dir, exist_ok=True)
    cases = [
        {"stabilization": False, "zoom": 1.0},
        {"stabilization": True, "zoom": 1.0},
        {"stabilization": False, "zoom": 0.6},
        {"stabilization": True, "zoom": 0.6},
        {"stabilization": False, "zoom": 3.0},
    ]
    c.set({"mode": "video", "videoWidth": 1920, "videoHeight": 1080, "fps": 30, "codec": "h264"}, timeout=25)
    for case in cases:
        c.set(case)
        time.sleep(1.5)
        c.drain()
        c.send({"type": "photo"})
        try:
            msg = c.wait_for("photoTaken", timeout=12)
            path, size, _ = c.download(msg["file"], out_dir)
            c.delete(msg["file"])
            print("OK   %-45s %s %s %.0f ms" % (case, os.path.basename(path), jpeg_size(path), msg.get("ms", 0)), flush=True)
        except Exception as e:  # noqa: BLE001
            print("FAIL %-45s %s" % (case, e), flush=True)
            # Give the phone time to reopen the camera.
            time.sleep(6)
            c.drain()
    c.set({"stabilization": True, "zoom": 1.0})


# ---------------------------------------------------------------------------- self test


class SelfTest:
    def __init__(self, client, out_dir, ffprobe_exe):
        self.c = client
        self.out = out_dir
        self.ffprobe = ffprobe_exe
        self.results = []
        os.makedirs(out_dir, exist_ok=True)

    def check(self, name, ok, detail=""):
        self.results.append((name, bool(ok), detail))
        print("  [%s] %s  %s" % ("PASS" if ok else "FAIL", name, detail), flush=True)

    def step(self, title):
        print("\n== %s" % title, flush=True)

    def safe(self, fn, *args):
        """Runs one test; a failure is recorded and the next test still runs."""
        try:
            fn(*args)
        except (ConnectionError, OSError) as e:
            self.check(fn.__name__, False, "connection lost: %s" % e)
            raise
        except Exception as e:  # noqa: BLE001
            self.check(fn.__name__, False, "%s: %s" % (type(e).__name__, e))
            time.sleep(8)  # the phone reopens the camera after a camera error
            self.c.drain()

    def run(self):
        c = self.c
        w = c.welcome
        self.step("connect")
        caps = w.get("capabilities", {})
        print("  device:", w.get("device"))
        print("  video options:", [(o["width"], o["height"], o["codec"], o["fps"]) for o in caps.get("videoOptions", [])])
        print("  photo sizes:", [(p["width"], p["height"]) for p in caps.get("photoSizes", [])])
        print("  zoom: wide=%s tele=%s max=%s" % (caps.get("wideZoom"), caps.get("teleZoom"), caps.get("maxZoom")))
        self.check("welcome has capabilities and settings", "settings" in w and "videoOptions" in caps)
        start_settings = dict(w.get("settings", {}))

        base = {"mode": "video", "videoWidth": 1920, "videoHeight": 1080, "fps": 30, "codec": "h264", "bitrate": 0,
                "zoom": 1.0, "focusMode": "continuous", "exposureMode": "auto", "evIndex": 0, "aeLock": False,
                "wbMode": "auto", "awbLock": False, "torch": False, "rotation": -1, "stabilization": False}
        c.set(base, timeout=20)
        time.sleep(1.0)

        self.safe(self.test_preview, "preview_1080p30.h264", 5.0)
        self.safe(self.test_lenses)
        self.safe(self.test_stabilization)
        self.safe(self.test_manual_controls)
        self.safe(self.test_focus)
        self.safe(self.test_record, "1080p30 H.264", {"videoWidth": 1920, "videoHeight": 1080, "fps": 30, "codec": "h264"}, 6)
        self.safe(self.test_record_lens_switch)
        self.safe(self.test_record, "4K30 H.265", {"videoWidth": 3840, "videoHeight": 2160, "fps": 30, "codec": "hevc"}, 10)
        self.safe(self.test_record, "4K30 H.264", {"videoWidth": 3840, "videoHeight": 2160, "fps": 30, "codec": "h264"}, 6)
        self.safe(self.test_record, "1080p60 H.264", {"videoWidth": 1920, "videoHeight": 1080, "fps": 60, "codec": "h264"}, 5)
        self.safe(self.test_record, "4K60 H.265", {"videoWidth": 3840, "videoHeight": 2160, "fps": 60, "codec": "hevc"}, 5)
        self.safe(self.test_record, "1080p120 H.264", {"videoWidth": 1920, "videoHeight": 1080, "fps": 120, "codec": "h264"}, 4)
        self.safe(self.test_photo_mode)

        self.step("restore settings")
        keep = {k: start_settings[k] for k in start_settings if k in base}
        keep.update({"mode": "video", "videoWidth": 1920, "videoHeight": 1080, "fps": 30, "codec": "h264", "zoom": 1.0})
        c.set(keep, timeout=20)
        self.check("settings restored", True)

        print("\n== summary")
        failed = [r for r in self.results if not r[1]]
        print("  %d checks, %d failed" % (len(self.results), len(failed)))
        for name, _, detail in failed:
            print("  FAIL:", name, detail)
        return not failed

    def test_preview(self, name, seconds):
        self.step("preview stream")
        c = self.c
        path = os.path.join(self.out, name)
        stats = {"frames": 0, "keys": 0, "bytes": 0, "first": None, "last": None}
        f = open(path, "wb")

        def on_video(flags, pts, data):
            stats["frames"] += 1
            stats["bytes"] += len(data)
            if flags & 1:
                stats["keys"] += 1
            if stats["first"] is None:
                stats["first"] = pts
            stats["last"] = pts
            f.write(data)

        c.send({"type": "keyframe"})
        c.video_cb = on_video
        time.sleep(seconds)
        c.video_cb = None
        f.close()
        dur = (stats["last"] - stats["first"]) / 1e6 if stats["frames"] > 1 else 0
        fps = (stats["frames"] - 1) / dur if dur > 0 else 0
        kbps = stats["bytes"] * 8 / seconds / 1000
        self.check("preview frames arrive", stats["frames"] > 0, "%d frames, %d keyframes" % (stats["frames"], stats["keys"]))
        self.check("preview about 30 fps", 25 <= fps <= 32, "%.1f fps, %.0f kbit/s" % (fps, kbps))
        if c.offset_ns is not None:
            print("  clock sync: best rtt %.1f ms" % (c.best_rtt_ns / 1e6))
        if self.ffprobe:
            try:
                info = ffprobe(self.ffprobe, path)
                v = [s for s in info["streams"] if s.get("codec_type") == "video"][0]
                self.check("preview decodes", int(v.get("nb_read_frames", 0)) > 0,
                           "%s %sx%s, %s frames" % (v.get("codec_name"), v.get("width"), v.get("height"), v.get("nb_read_frames")))
            except Exception as e:  # noqa: BLE001
                self.check("preview decodes", False, str(e))

    def photo(self, label):
        c = self.c
        c.send({"type": "photo"})
        msg = c.wait_for("photoTaken", timeout=15)
        path, size, _ = c.download(msg["file"], self.out)
        wh = jpeg_size(path)
        final = os.path.join(self.out, "%s_%s" % (label, msg["file"]))
        os.replace(path, final)
        c.delete(msg["file"])
        return msg, final, wh

    def test_lenses(self):
        self.step("lenses and zoom")
        c = self.c
        for zoom, lens in ((0.6, "wide"), (0.8, "wide"), (1.0, "main"), (2.0, "main"), (3.0, "tele"), (6.0, "tele"), (0.6, "wide"), (1.0, "main")):
            try:
                c.set({"zoom": zoom})
                time.sleep(1.5)
                st = c.latest_status(1.0) or {}
                msg, path, wh = self.photo("zoom%.1f" % zoom)
                self.check("zoom %.1f uses %s lens" % (zoom, lens), st.get("lens") == lens,
                           "status lens=%s, photo %s %s (%.0f ms)" % (st.get("lens"), os.path.basename(path), wh, msg.get("ms", 0)))
            except PhoneError as e:
                self.check("zoom %.1f" % zoom, False, str(e))
                time.sleep(8)
                c.drain()
        c.set({"zoom": 1.0})

    def test_stabilization(self):
        self.step("stabilization on, with lens switches and photos")
        c = self.c
        c.set({"stabilization": True, "zoom": 1.0})
        time.sleep(1.5)
        errors = []
        seq = [0.6, 1.0, 3.0, 0.6, 2.0, 0.8, 1.0, 0.6, 1.0]
        for z in seq:
            try:
                c.set({"zoom": z})
                c.latest_status(2.0)
                self.photo("eis_zoom%.1f" % z)
            except PhoneError as e:
                errors.append("zoom %.1f: %s" % (z, e))
                time.sleep(8)
                c.drain()
        self.check("%d lens switches + photos with stabilization, no camera errors" % len(seq), not errors, "; ".join(errors))
        c.set({"stabilization": False, "zoom": 1.0})

    def test_manual_controls(self):
        self.step("manual exposure and white balance")
        c = self.c
        c.set({"exposureMode": "manual", "iso": 200, "shutterNs": 10_000_000})
        time.sleep(1.2)
        st = c.latest_status(1.0) or {}
        self.check("manual ISO 200, 1/100 s", st.get("iso") == 200 and abs(st.get("exposureNs", 0) - 10_000_000) < 200_000,
                   "iso=%s exposure=%s ns" % (st.get("iso"), st.get("exposureNs")))
        c.set({"iso": 1600, "shutterNs": 1_000_000})
        time.sleep(1.2)
        st = c.latest_status(1.0) or {}
        self.check("manual ISO 1600, 1/1000 s", st.get("iso") == 1600 and abs(st.get("exposureNs", 0) - 1_000_000) < 50_000,
                   "iso=%s exposure=%s ns" % (st.get("iso"), st.get("exposureNs")))
        c.set({"exposureMode": "auto", "evIndex": 2})
        time.sleep(1.0)
        c.set({"evIndex": 0})

        c.set({"wbMode": "manual", "wbKelvin": 3000})
        time.sleep(4.0)  # first use calibrates (about 2 s)
        g3000 = (c.latest_status(1.0) or {}).get("wbGains")
        c.set({"wbKelvin": 7000})
        time.sleep(1.5)
        g7000 = (c.latest_status(1.0) or {}).get("wbGains")
        ok = bool(g3000 and g7000 and g3000[1] > g7000[1] and g3000[0] < g7000[0])
        self.check("manual colour temperature changes the gains", ok, "3000K gains=%s, 7000K gains=%s" % (g3000, g7000))
        c.set({"wbMode": "daylight"})
        time.sleep(1.0)
        c.set({"wbMode": "auto"})

        c.set({"torch": True})
        time.sleep(1.0)
        c.set({"torch": False})
        self.check("torch on/off accepted", True)

    def test_focus(self):
        self.step("focus")
        c = self.c
        c.send({"type": "tapFocus", "x": 0.5, "y": 0.5})
        state = None
        end = time.time() + 4
        while time.time() < end:
            st = c.latest_status(0.5)
            if st:
                state = st.get("afState")
                if state in ("locked", "failed"):
                    break
        self.check("tap to focus finishes", state in ("locked", "failed"), "afState=%s" % state)
        c.send({"type": "resetFocus"})
        c.wait_for("settings", timeout=5)
        c.set({"focusMode": "manual", "focusDistance": 2.0})
        time.sleep(1.2)
        st = c.latest_status(1.0) or {}
        self.check("manual focus 2 diopters (50 cm)", abs(st.get("focusDistance", -1) - 2.0) < 0.05, "focusDistance=%s" % st.get("focusDistance"))
        c.set({"focusMode": "continuous"})

    def record(self, seconds, actions=None):
        """Records, downloads the MP4 and sidecar, deletes them on the phone. Returns (mp4, sidecar dict, started msg)."""
        c = self.c
        c.drain()
        c.send({"type": "recordStart"})
        started = c.wait_for("recordStarted", timeout=10)
        t0 = time.time()
        for at, action in (actions or []):
            while time.time() - t0 < at:
                time.sleep(0.05)
            action()
        while time.time() - t0 < seconds:
            time.sleep(0.05)
        c.send({"type": "recordStop"})
        fin = c.wait_for("recordFinished", timeout=20)
        mp4, size, rate = c.download(fin["file"], self.out)
        side, _, _ = c.download(fin["sidecar"], self.out)
        with open(side, "r", encoding="utf-8") as f:
            sidecar = json.load(f)
        c.delete(fin["file"])
        c.delete(fin["sidecar"])
        print("  downloaded %s: %.1f MB at %.1f MB/s" % (fin["file"], size / 1e6, rate / 1e6))
        return mp4, sidecar, started

    def verify_video(self, label, mp4, sidecar, fps, width, height, seconds):
        dur = sidecar.get("durationUs", 0) / 1e6
        frames = sidecar.get("videoFrames", 0)
        measured = (frames - 1) / dur if dur > 0 else 0
        self.check("%s length" % label, abs(dur - seconds) < 1.5, "%.2f s for %d s requested" % (dur, seconds))
        self.check("%s frame rate" % label, measured >= fps * 0.93, "%d frames = %.1f fps (target %d)" % (frames, measured, fps))
        self.check("%s phone audio" % label, sidecar.get("phoneAudio") and sidecar.get("audioFrames", 0) > 0,
                   "audioFrames=%s firstAudioUs=%s" % (sidecar.get("audioFrames"), sidecar.get("firstAudioUs")))
        if self.ffprobe:
            try:
                info = ffprobe(self.ffprobe, mp4)
                v = [s for s in info["streams"] if s.get("codec_type") == "video"][0]
                ok = int(v["width"]) == width and int(v["height"]) == height
                self.check("%s file plays (ffprobe)" % label, ok, summarize_probe(info))
            except Exception as e:  # noqa: BLE001
                self.check("%s file plays (ffprobe)" % label, False, str(e))

    def test_record(self, label, settings, seconds):
        self.step("record " + label)
        c = self.c
        try:
            s = c.set(dict(settings, mode="video", zoom=1.0), timeout=25)
        except PhoneError as e:
            self.check("%s settings accepted" % label, False, str(e))
            return
        if s["fps"] != settings["fps"] or s["videoWidth"] != settings["videoWidth"] or s["codec"] != settings["codec"]:
            self.check("%s supported" % label, False, "phone chose %sx%s %s %d fps" % (s["videoWidth"], s["videoHeight"], s["codec"], s["fps"]))
            return
        time.sleep(1.5)
        try:
            mp4, sidecar, started = self.record(seconds)
        except Exception as e:  # noqa: BLE001
            self.check("%s recording" % label, False, str(e))
            return
        print("  start delay %s ms, rotation %s" % (started.get("startDelayMs"), started.get("rotation")))
        self.verify_video(label, mp4, sidecar, settings["fps"], settings["videoWidth"], settings["videoHeight"], seconds)

    def test_record_lens_switch(self):
        self.step("record 1080p30 while switching lenses")
        c = self.c
        c.set({"mode": "video", "videoWidth": 1920, "videoHeight": 1080, "fps": 30, "codec": "h264", "zoom": 1.0}, timeout=25)
        time.sleep(1.5)
        actions = [
            (2.0, lambda: c.send({"type": "set", "settings": {"zoom": 0.6}})),
            (4.0, lambda: c.send({"type": "set", "settings": {"zoom": 3.0}})),
            (6.0, lambda: c.send({"type": "photo"})),
            (7.0, lambda: c.send({"type": "set", "settings": {"zoom": 1.0}})),
        ]
        try:
            mp4, sidecar, _ = self.record(9, actions)
        except Exception as e:  # noqa: BLE001
            self.check("lens switch recording", False, str(e))
            return
        self.verify_video("lens switch", mp4, sidecar, 30, 1920, 1080, 9)
        photos = [m for m in c.drain() if m.get("type") == "photoTaken"]
        for p in photos:
            path, _, _ = c.download(p["file"], self.out)
            os.replace(path, os.path.join(self.out, "during_recording_" + p["file"]))
            c.delete(p["file"])
        self.check("photo while recording", len(photos) == 1, "%d photo(s)" % len(photos))

    def test_photo_mode(self):
        self.step("photo mode")
        c = self.c
        caps = c.welcome.get("capabilities", {})
        for size in caps.get("photoSizes", []):
            s = c.set({"mode": "photo", "photoWidth": size["width"], "photoHeight": size["height"], "zoom": 1.0}, timeout=25)
            time.sleep(2.0)
            msg, path, wh = self.photo("photo%dx%d" % (size["width"], size["height"]))
            self.check("photo %dx%d" % (size["width"], size["height"]), wh == (size["width"], size["height"]) or wh == (size["height"], size["width"]),
                       "jpeg %s, %.1f MB, %.0f ms, rotation %s" % (wh, msg["bytes"] / 1e6, msg.get("ms", 0), msg.get("rotation")))
        c.set({"mode": "video"}, timeout=25)


# ---------------------------------------------------------------------------- main


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--phone", dest="host", help="phone IP address (default: WCAM_PHONE or tools/.wcam_phone.txt)")
    ap.add_argument("--pin", help="pairing code shown on the phone (first time only)")
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("discover")
    sub.add_parser("info")
    p = sub.add_parser("preview")
    p.add_argument("--seconds", type=float, default=10)
    p.add_argument("--out", default="preview.h264")
    p = sub.add_parser("set")
    p.add_argument("json")
    p = sub.add_parser("photo")
    p.add_argument("--download")
    p = sub.add_parser("record")
    p.add_argument("--seconds", type=float, default=10)
    p.add_argument("--download")
    p = sub.add_parser("status")
    p.add_argument("--count", type=int, default=4)
    sub.add_parser("files")
    p = sub.add_parser("download")
    p.add_argument("name")
    p.add_argument("--out", default=".")
    p = sub.add_parser("delete")
    p.add_argument("name")
    sub.add_parser("log")
    p = sub.add_parser("photomatrix")
    p.add_argument("--out", default="photomatrix-out")
    sub.add_parser("lensmatrix")
    sub.add_parser("previewfps")
    p = sub.add_parser("watch")
    p.add_argument("--seconds", type=float, default=30)
    p = sub.add_parser("longtest")
    p.add_argument("--seconds", type=float, default=180)
    p.add_argument("--size", default="3840x2160")
    p.add_argument("--fps", type=int, default=30)
    p.add_argument("--codec", default="h264")
    p.add_argument("--out", default="selftest-out")
    sub.add_parser("omitmatrix")
    sub.add_parser("flagmatrix")
    p = sub.add_parser("selftest")
    p.add_argument("--out", default="selftest-out")
    p.add_argument("--ffprobe")
    a = ap.parse_args()

    if a.cmd == "discover":
        for ip, info in discover().items():
            print(ip, info)
        return 0
    if not a.host:
        a.host = os.environ.get("WCAM_PHONE", "")
    if not a.host and os.path.exists(PHONE_FILE):
        with open(PHONE_FILE, "r", encoding="utf-8-sig") as f:
            a.host = f.read().strip()
    if not a.host:
        ap.error("phone address required: --phone, WCAM_PHONE or tools/.wcam_phone.txt")
    c = Client(a.host, pin=a.pin)
    try:
        if a.cmd == "info":
            print(json.dumps(c.welcome, indent=2, ensure_ascii=False))
        elif a.cmd == "preview":
            n = {"frames": 0}
            with open(a.out, "wb") as f:
                def on_video(flags, pts, data):
                    n["frames"] += 1
                    f.write(data)
                c.send({"type": "keyframe"})
                c.video_cb = on_video
                time.sleep(a.seconds)
                c.video_cb = None
            print("%d frames written to %s" % (n["frames"], a.out))
        elif a.cmd == "set":
            print(json.dumps(c.set(json.loads(a.json)), indent=2, ensure_ascii=False))
        elif a.cmd == "photo":
            c.send({"type": "photo"})
            msg = c.wait_for("photoTaken", timeout=15)
            print(msg)
            if a.download:
                print(c.download(msg["file"], a.download))
        elif a.cmd == "record":
            c.send({"type": "recordStart"})
            print(c.wait_for("recordStarted", timeout=10))
            time.sleep(a.seconds)
            c.send({"type": "recordStop"})
            fin = c.wait_for("recordFinished", timeout=20)
            print(json.dumps(fin, indent=2, ensure_ascii=False))
            if a.download:
                print(c.download(fin["file"], a.download))
                print(c.download(fin["sidecar"], a.download))
        elif a.cmd == "status":
            for _ in range(a.count):
                print(json.dumps(c.wait_for("status", timeout=5), ensure_ascii=False))
            print(json.dumps(c.wait_for("device", timeout=5), ensure_ascii=False))
            print(json.dumps(c.welcome.get("settings"), ensure_ascii=False))
        elif a.cmd == "files":
            for f in c.list_files():
                print("%-36s %12d %s" % (f["name"], f["size"], "(recording)" if f.get("busy") else ""))
        elif a.cmd == "download":
            print(c.download(a.name, a.out))
        elif a.cmd == "delete":
            print(c.delete(a.name))
        elif a.cmd == "log":
            sys.stdout.write(c.log())
        elif a.cmd == "photomatrix":
            photo_matrix(c, a.out)
        elif a.cmd == "lensmatrix":
            lens_matrix(c)
        elif a.cmd == "watch":
            watch(c, a.seconds)
        elif a.cmd == "longtest":
            w, h = (int(x) for x in a.size.split("x"))
            long_test(c, a.seconds, a.out, {"videoWidth": w, "videoHeight": h, "fps": a.fps, "codec": a.codec})
        elif a.cmd == "omitmatrix":
            omit_matrix(c)
        elif a.cmd == "flagmatrix":
            flag_matrix(c)
        elif a.cmd == "previewfps":
            preview_fps(c, [
                {"stabilization": True},
                {"stabilization": False},
                {"stabilization": True},
                {"stabilization": False, "exposureMode": "manual", "iso": 1600, "shutterNs": 10_000_000},
                {"exposureMode": "auto"},
            ])
        elif a.cmd == "selftest":
            exe = a.ffprobe or find_ffprobe()
            print("ffprobe:", exe or "not found (file checks skipped)")
            ok = SelfTest(c, a.out, exe).run()
            return 0 if ok else 1
    finally:
        c.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
