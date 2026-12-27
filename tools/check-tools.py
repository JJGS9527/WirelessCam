"""Smoke tests with throwaway tokens and a loopback server. No phone or real SDK needed."""
import json
import os
from pathlib import Path
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import shutil
import subprocess
import tempfile
from threading import Thread
import unittest
from unittest.mock import patch
from urllib.error import HTTPError

import tool_paths
import wcam_client

TOOLS = Path(__file__).resolve().parent
PS = shutil.which("powershell.exe")


class Tools(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory(prefix="wirelesscam tools ")
        self.addCleanup(work.cleanup)
        self.root = Path(work.name)
        self.sdk = self.root / "自定义 SDK"
        (self.sdk / "bin").mkdir(parents=True)
        (self.sdk / "platform-tools").mkdir()
        self.scripts = self.root / "tools"
        self.scripts.mkdir()

    def run_script(self, script, *args, env=None, success=True):
        shutil.copy2(TOOLS / script, self.scripts / script)
        result = subprocess.run([PS, "-NoProfile", "-ExecutionPolicy", "Bypass", "-File",
                                 self.scripts / script, *args], capture_output=True, timeout=60, env=env)
        self.assertEqual(result.returncode == 0, success, result.stderr.decode("utf8", "replace"))
        return result.stdout.decode("utf8", "replace").strip()

    def test_media(self):
        exe = self.sdk / "bin" / ("ffprobe.exe" if os.name == "nt" else "ffprobe")
        exe.touch()
        with patch.dict(os.environ, FFMPEG_DIR=str(self.sdk)):
            self.assertEqual(wcam_client.find_ffprobe(), exe.resolve())
            self.assertIsNone(tool_paths.find_media_tool("ffmpeg", optional=True))
            if PS:
                found = self.run_script("get-ffmpeg-dev.ps1", "-Tool", "ffprobe", "-ForCMake")
                self.assertEqual(Path(found), exe)
                self.run_script("get-ffmpeg-dev.ps1", "-NoDownload", success=False)

    @unittest.skipUnless(PS, "Windows setup")
    def test_sdk(self):
        exe = self.sdk / "platform-tools/adb.exe"
        exe.touch()
        env = os.environ.copy()
        env.pop("ANDROID_HOME", None)
        env.pop("ANDROID_SDK_ROOT", None)
        for name in ("ANDROID_HOME", "ANDROID_SDK_ROOT"):
            value = self.run_script("android-tools.ps1", env=dict(env, **{name: str(self.sdk)}))
            self.assertEqual(Path(value), exe)
        props = self.root / "android/local.properties"
        props.parent.mkdir()
        value = str(self.sdk).replace("\\", "\\\\").replace(":", "\\:")
        props.write_text(f"sdk.dir={value}\n", encoding="utf8")
        self.assertEqual(Path(self.run_script("android-tools.ps1", env=env)), exe)

    def test_filename(self):
        for invalid in ("..", ".", "dir\\file.mp4", "dir/file.mp4", "name:stream", "bad\nheader", ""):
            with self.assertRaises(ValueError):
                wcam_client.phone_file(invalid)
        self.assertEqual(wcam_client.phone_file("clip #1.mp4"), "/files/clip%20%231.mp4")

    def test_direct_http(self):
        received = []

        class MockPhone(BaseHTTPRequestHandler):
            def log_message(self, *args):
                pass

            def do_GET(self):
                received.append((self.path, self.headers.get("X-Wcam-Token")))
                if self.path.endswith("/redirect"):
                    self.send_response(302)
                    self.send_header("Location", "/wrong")
                    self.end_headers()
                    return
                self.send_response(200)
                self.send_header("Content-Length", "3")
                self.end_headers()
                self.wfile.write(b"abc")

        with ThreadingHTTPServer(("127.0.0.1", 0), MockPhone) as mock:
            thread = Thread(target=mock.serve_forever, daemon=True)
            thread.start()
            try:
                port = mock.server_port
                client = wcam_client.Client.__new__(wcam_client.Client)
                client.host = "127.0.0.1"
                client.token = "temporary"
                with patch.object(wcam_client, "HTTP_PORT", port):
                    with self.assertRaises(HTTPError):
                        client.http("GET", "/files/redirect")
                    path, size, _ = client.download("clip #1.mp4", self.root)
                    self.assertEqual((size, Path(path).read_bytes()), (3, b"abc"))
                self.assertEqual(received, [("/files/redirect", "temporary"), ("/files/clip%20%231.mp4", "temporary")])
                if PS:
                    tokens = {"192.0.2.1": "other", "127.0.0.1": "selected"}
                    (self.scripts / ".wcam_tokens.json").write_text(json.dumps(tokens), encoding="utf8")
                    options = ("-Phone", client.host, "-Port", str(port))
                    out = self.run_script("speedtest.ps1", *options)
                    self.assertNotIn("selected", out)
                    self.assertEqual(received[-1], ("/files/test100.bin", "selected"))
                    self.run_script("speedtest.ps1", *options, "-Name", "redirect", success=False)
                    self.run_script("speedtest.ps1", "-Phone", "127.0.0.2", "-Port", str(port), success=False)
                    self.assertEqual(len(received), 4)
                    self.assertEqual(received[-1], ("/files/redirect", "selected"))
            finally:
                mock.shutdown()
                thread.join(timeout=5)


if __name__ == "__main__":
    unittest.main(verbosity=2)
