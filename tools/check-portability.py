"""Scan source candidates in a Git checkout. Never echo a matched line or credential."""
from pathlib import Path
import hashlib
import re
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
# Files that must never be copied from a development machine into a source release.
PRIVATE = re.compile(
    r"(?i)(?:^|/)(?:local\.properties|\.wcam_[^/]+|\.env(?:\.(?!example$)[^/]+)?|"
    r"(?:key|signing|keystore)\.properties|(?:jobs|prompt|timeline|panel-session|state|installation)\.json.*|"
    r"(?:build|target|publish|captures|录制文件|DerivedData|xcuserdata|\.work|probe-output)/.*|"
    r"[^/]+\.(?:apk|aab|ipa|keystore|jks|pfx|pem|key|p8|p12|mobileprovision|exe|dll|pdb|log|mp4|mov|wav|m4a|hevc|h264|zip|7z))$"
)
PATTERNS = {
    "machine path": r"(?i)(?<![\w])(?:[a-z]:[\\/]|/(?:Users|home|Volumes|mnt)/[^\s/]+/|\\\\[^\\\s]+\\(?:Users|Share)\\)",
    "private IPv4": r"(?<![\w.])(?:10\.\d{1,3}|192\.168|172\.(?:1[6-9]|2\d|3[01]))(?:\.\d{1,3}){2}(?![\d.])",
    "LAN address literal": r"(?:IPv4Addr|Ipv4Addr)::new\(\s*(?:10,|192,\s*168,|172,\s*(?:1[6-9]|2\d|3[01]),)",
    "personal network name": r"(?i)\b(?:ssid|bssid)\b\s*[:=]\s*[\"'][\w\- .:]{3,}[\"']",
    "session link": r"https?://(?:localhost|127\.0\.0\.1):\d+/#\w{18,}",
    "embedded URL credentials": r"(?i)https?://[^\s/@:]+:[^@\s/]+@",
    "possible secret": r"(?:gh[pousr]_[a-zA-Z0-9]{30,}|github_pat_[a-zA-Z0-9_]{40,}|AKIA[A-Z0-9]{16}|"
                       r"sk-(?:proj-)?[a-zA-Z0-9_-]{30,}|-----BEGIN (?:EC |OPENSSH |RSA )?PRIVATE KEY-----)",
    "local repository credentials": r"(?i)(?:https?://|ssh://)[^/\s]*(?:oauth2|x-access-token|x-token-auth)[^/\s]*@",
    "explicit pairing code": r"--pin(?:\s+|=)\d{6}\b",
    "local build override": r"(?i)(?:check-revoke\s*=\s*false|CARGO_HTTP_CHECK_REVOKE\s*=\s*false|"
                            r"ffmpeg-n\d+\.\d+-latest-win64-lgpl-shared-\d+\.\d+)",
}
RULES = [(name, re.compile(pattern)) for name, pattern in PATTERNS.items()]
# Binary inputs are checked separately from text; these hashes identify the reviewed upstream files.
HASHES = {
    "android/gradle/wrapper/gradle-wrapper.jar": "3b8a25775a69158b5ad2b1d17a80a88dc7b40a352a73eb27d06c612a7ce68e98",
    "android/app/src/main/assets/face/face_detection_short_range.tflite": "3bc182eb9f33925d9e58b5c8d59308a760f4adea8f282370e428c51212c26633",
    "android/app/src/main/assets/face/face_landmark.tflite": "1055cb9d4a9ca8b8c688902a3a5194311138ba256bcc94e336d8373a5f30c814",
    "android/app/src/androidTest/assets/astronaut.png": "88431cd9653ccd539741b555fb0a46b61558b301d4110412b5bc28b5e3ea6cb5",
}
IGNORED = [
    ".env", "tools/.wcam_tokens.json", "tools/.wcam_phone.txt", "android/local.properties",
    "android/release.jks", "ios/signing.p12", "recordings/clip.mp4", "state.json", "jobs.json.bak",
    "timeline.json", "prompt.json", "panel-session.json", "录制文件/照片.jpg", "tools/ffmpeg/bin/ffmpeg.exe",
]


def git(*args, data=None):
    return subprocess.check_output(["git", *args], cwd=ROOT, input=data)


def check():
    if not (ROOT / ".git").exists():
        sys.exit("Run this check from a Git clone of WirelessCam.")
    candidates = git("ls-files", "--cached", "--others", "--exclude-standard", "-z")
    issues = []
    count = 0
    for raw in sorted(set(candidates.split(b"\0")) - {b""}):
        name = raw.decode("utf8")
        file = ROOT / name
        if PRIVATE.search(name):
            issues.append(f"private file: {name}")
            continue
        if file.is_symlink() or not file.resolve().is_relative_to(ROOT):
            issues.append(f"external file: {name}")
            continue
        if not file.is_file():
            continue  # Deleted locally, still present in the index.
        count += 1
        data = file.read_bytes()
        if name in HASHES and hashlib.sha256(data).hexdigest() != HASHES[name]:
            issues.append(f"verify an upstream checksum before replacing {name}")
        if file.suffix.lower() in (".png", ".jpg", ".jar", ".tflite", ".docx", ".doc"):
            continue
        encoding = "gbk" if name == "pc/tests/fixtures/稿子-gbk.txt" else "utf-8-sig"
        try:
            lines = data.decode(encoding).splitlines()
        except UnicodeDecodeError:
            issues.append(f"review unrecognized binary or encoding: {name}")
            continue
        for n, line in enumerate(lines, 1):
            for label, pattern in RULES:
                if pattern.search(line):
                    issues.append(f"{name}:{n} {label}")
    missing = [path for path in HASHES if not (ROOT / path).is_file()]
    issues.extend(f"missing dependency: {name}" for name in missing)
    paths = b"\0".join(name.encode("utf8") for name in IGNORED) + b"\0"
    ignored = set(git("check-ignore", "--no-index", "--stdin", "-z", data=paths).split(b"\0"))
    issues.extend(f"not ignored: {name}" for name in IGNORED if name.encode("utf8") not in ignored)
    if issues:
        print("\n".join(issues))
        sys.exit(f"{len(issues)} issue(s). Review before publishing.")
    print(f"PASS {count} source candidates, {len(IGNORED)} ignore checks, {len(HASHES)} dependency hashes")


if __name__ == "__main__":
    check()
