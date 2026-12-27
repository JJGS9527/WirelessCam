"""Local developer tools. Never download software from the test clients."""
import os
from pathlib import Path
import re
import shutil

TOOLS = Path(__file__).resolve().parent


def find_media_tool(name, *, optional=False):
    suffix = ".exe" if os.name == "nt" else ""
    exe = name + suffix
    sdk = os.getenv("FFMPEG_DIR")
    if sdk:
        candidates = [Path(sdk) / "bin" / exe]
    else:
        def ranking(path):
            match = re.match(r"ffmpeg-n([\d.]+)-", path.parents[1].name)
            version = tuple(map(int, match[1].split("."))) if match else ()
            return ("-lgpl-shared-" in path.parents[1].name, version, str(path))

        candidates = sorted((TOOLS / "ffmpeg").glob(f"*/bin/{exe}"), key=ranking, reverse=True)
        system = shutil.which(name)
        if system:
            candidates.append(Path(system))
    for path in candidates:
        if path.is_file():
            return path.resolve()
    if not optional:
        raise FileNotFoundError(f"Cannot find {name}. Check FFMPEG_DIR, tools/ffmpeg or PATH.")
    return None


def find_adb():
    if os.name == "nt":
        import subprocess
        result = subprocess.check_output([
            "powershell.exe", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File",
            str(TOOLS / "android-tools.ps1"), "-Tool", "adb",
        ], encoding="utf-8")
        return result.strip()
    for key in ("ANDROID_HOME", "ANDROID_SDK_ROOT"):
        if os.getenv(key):
            candidate = Path(os.environ[key]) / "platform-tools" / "adb"
            if candidate.is_file():
                return str(candidate)
    if adb := shutil.which("adb"):
        return adb
    raise FileNotFoundError("Set ANDROID_HOME or add adb to PATH.")
