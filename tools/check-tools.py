"""Smoke tests with throwaway tokens and a loopback server. No phone or real SDK needed."""
import hashlib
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
from zipfile import ZipFile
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

    @unittest.skipUnless(PS, "Windows setup")
    def test_download_verifies_before_extracting(self):
        # Substitute curl only inside a throwaway PowerShell process. Exercise the
        # same checks used by CMake without a network connection or a real SDK.
        for script in ("archive-tools.ps1", "get-ffmpeg-dev.ps1"):
            shutil.copy2(TOOLS / script, self.scripts / script)
        version = "9.2"
        name = f"ffmpeg-n{version}-latest-win64-lgpl-shared-{version}"
        archive = self.root / "test.zip"
        with ZipFile(archive, "w") as package:
            for item in ("include/libavcodec/avcodec.h", "lib/avcodec.lib", "bin/ffmpeg.exe"):
                package.writestr(name + "/" + item, b"test data")
        digest = hashlib.sha256(archive.read_bytes()).hexdigest()
        mock = self.root / "test.ps1"
        mock.write_text(r"""
$ErrorActionPreference = 'Stop'
$env:FFMPEG_DIR = $null
function curl.exe {
    $global:LASTEXITCODE = 0
    if ($args[-1] -like 'https://api.github.com/*') {
        return '{"assets":[{"name":"' + $env:ARCHIVE + '.zip","digest":"sha256:' + $env:DIGEST + '"}]}'
    }
    if ($args[-3] -ne '-o') { throw 'Unexpected download request' }
    [IO.File]::Copy((Join-Path $PSScriptRoot 'test.zip'), $args[-2])
}
& (Join-Path $PSScriptRoot 'tools\get-ffmpeg-dev.ps1') -ForCMake
""", encoding="ascii")
        sdk = self.scripts / "ffmpeg" / name
        for checksum in ("0" * 64, digest):
            result = subprocess.run([PS, "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", mock],
                                    env=dict(os.environ, ARCHIVE=name, DIGEST=checksum),
                                    capture_output=True, timeout=60)
            self.assertEqual(result.returncode == 0, checksum == digest, result.stderr[:300])
            self.assertEqual((sdk / "bin/ffmpeg.exe").is_file(), checksum == digest)
            self.assertFalse(list(sdk.parent.glob(".download-*")))
            if checksum != digest:
                self.assertIn(b"SHA-256 mismatch", result.stderr)
            else:
                self.assertEqual(Path(result.stdout.decode("utf8").strip()), sdk)

    @unittest.skipUnless(PS, "Windows emulator")
    def test_emulator_download_rejects_bad_image(self):
        for script in ("archive-tools.ps1", "get-emulator-image.ps1"):
            shutil.copy2(TOOLS / script, self.scripts / script)
        # A valid ZIP with the right directory structure still needs the pinned digest.
        with ZipFile(self.root / "test.zip", "w") as package:
            package.writestr("x86_64/system.img", b"truncated SDK image")
        mock = self.root / "test.ps1"
        mock.write_text(r"""
$ErrorActionPreference = 'Stop'
function curl.exe {
    $global:LASTEXITCODE = 0
    if ($args[-3] -ne '-o') { throw 'Unexpected download request' }
    [IO.File]::Copy((Join-Path $PSScriptRoot 'test.zip'), $args[-2])
}
& (Join-Path $PSScriptRoot 'tools\get-emulator-image.ps1')
""", encoding="ascii")
        result = subprocess.run([PS, "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", mock],
                                capture_output=True, timeout=60)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn(b"SHA-256 mismatch", result.stderr)
        root = self.root / "pc/build/android-emu"
        self.assertFalse(list(root.glob(".download-*")))
        self.assertFalse(list(root.rglob("system.img")))

    @unittest.skipUnless(PS, "Windows emulator")
    def test_emulator_ownership(self):
        avd = self.root / "avd" / "wcam31.avd"
        avd.mkdir(parents=True)
        image = avd / "userdata-qemu.img"
        image.write_bytes(b"preserve existing data")
        marker = self.root / "stopped"
        # Mock the AVD path and console. No real emulator, SDK, or ADB server.
        (self.scripts / "android-tools.ps1").write_text(r"""
param([string]$Tool)
if ($Tool -eq 'link') { return $env:TEST_ROOT }
if ($Tool -eq 'adb') { return (Join-Path $PSScriptRoot 'mock-adb.ps1') }
throw 'Unexpected tool'
""", encoding="ascii")
        (self.scripts / "mock-adb.ps1").write_text(r"""
switch ($args -join ' ') {
    '-s emulator-5564 emu avd path' { $env:TEST_AVD; 'OK'; exit 0 }
    '-s emulator-5564 emu kill' {
        [IO.File]::WriteAllText((Join-Path $env:TEST_ROOT 'stopped'), 'yes')
        exit 0
    }
    default { throw 'Unexpected console command' }
}
""", encoding="ascii")
        script = "prepare-emulator.ps1"
        env = dict(os.environ, TEST_ROOT=str(self.root), WCAM_EMULATOR_PORT="5564",
                   TEST_AVD=str(self.root / "another checkout" / avd.name))
        self.run_script(script, env=env)
        self.assertEqual(image.read_bytes(), b"preserve existing data")
        self.run_script(script, "-Stop", env=env, success=False)
        self.assertFalse(marker.exists())
        env["TEST_AVD"] = str(avd)
        self.run_script(script, "-Stop", env=env)
        self.assertEqual(marker.read_bytes(), b"yes")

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
