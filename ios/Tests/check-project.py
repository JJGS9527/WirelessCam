"""Validate an unpacked Xcode project. Optionally create its allow-listed source archive."""
import argparse
import hashlib
import json
import plistlib
import re
import struct
from pathlib import Path
from xml.etree import ElementTree
from zipfile import ZipFile, ZipInfo, ZIP_DEFLATED

ROOT = Path(__file__).resolve().parents[1]
APP = ROOT / "WirelessCam"
PROJECT = ROOT / "WirelessCam.xcodeproj"
SCHEME = PROJECT / "xcshareddata/xcschemes/WirelessCam.xcscheme"


def require(ok, reason):
    if not ok:
        raise RuntimeError(reason)


def check():
    pbx = (PROJECT / "project.pbxproj").read_text(encoding="utf-8")
    version = re.search(r'static let version = "([\d.]+)"', (APP / "Core/Wire.swift").read_text(encoding="utf-8"))[1]
    require(pbx.count("MARKETING_VERSION = " + version + ";") == 2, "app and wire versions differ")
    require(pbx.count("IPHONEOS_DEPLOYMENT_TARGET = 16.0;") == 2, "minimum OS differs")
    scheme = ElementTree.parse(SCHEME)
    refs = scheme.findall(".//BuildableReference")
    require(len(refs) >= 3, "missing shared scheme actions")
    target = refs[0].get("BlueprintIdentifier")
    require(all(row.get("BlueprintIdentifier") == target and row.get("BuildableName") == "WirelessCam.app"
                for row in refs), "scheme actions point at different apps")
    require(target + " /* WirelessCam */ = {\n\t\t\tisa = PBXNativeTarget;" in pbx, "scheme target missing")
    source_dirs = [APP, APP / "Core", APP / "Network", APP / "Camera", APP / "UI"]
    files = [item for folder in source_dirs for item in folder.glob("*.swift")] + [APP / "Camera/CameraKernels.metal"]
    require(len({item.name for item in files}) == len(files), "duplicate source names")
    require("Tests/" not in pbx and "CoreChecks.swift" not in pbx, "test harness linked to iOS app")
    listed = re.findall(r"/\* ([^*]+?) in Sources \*/ = \{isa = PBXBuildFile;", pbx)
    require(sorted(listed) == sorted(item.name for item in files), "sources in project do not match source tree")
    for item in files:
        require(item.name + " in Sources */," in pbx, f"missing compile entry for {item}")
    for name in ["PrivacyInfo.xcprivacy", "Assets.xcassets"]:
        require(name + " in Resources */," in pbx, f"missing app resource {name}")
    plist = plistlib.loads((APP / "Info.plist").read_bytes())
    for key in ["NSBonjourServices", "NSLocalNetworkUsageDescription", "NSCameraUsageDescription",
                "NSMicrophoneUsageDescription", "CFBundleIdentifier"]:
        require(plist.get(key), "missing Info.plist value " + key)
    require(plist["NSBonjourServices"] == ["_wirelesscam._tcp"], "incorrect local network service")
    require(not plist.get("UIBackgroundModes"), "background access not expected")
    privacy = plistlib.loads((APP / "PrivacyInfo.xcprivacy").read_bytes())
    require(privacy["NSPrivacyTracking"] is False, "unexpected tracking")
    reasons = {value for row in privacy["NSPrivacyAccessedAPITypes"] for value in row["NSPrivacyAccessedAPITypeReasons"]}
    require({"C617.1", "35F9.1", "E174.1", "85F4.1"} <= reasons, "missing API declarations")
    assets = APP / "Assets.xcassets"
    app_icon = assets / "AppIcon.appiconset"
    name = json.loads((app_icon / "Contents.json").read_bytes())["images"][0]["filename"]
    require(name == "WirelessCam.png", "unrecognized app icon")
    png = (app_icon / name).read_bytes()
    require(png.startswith(b"\x89PNG\r\n\x1a\n") and struct.unpack(">IIBB", png[16:26]) == (1024, 1024, 8, 2),
            "expected 1024x1024 opaque RGB icon")
    files += [PROJECT / "project.pbxproj", SCHEME, APP / "Info.plist", APP / "PrivacyInfo.xcprivacy",
              assets / "Contents.json", assets / "LaunchBackground.colorset/Contents.json",
              app_icon / name, app_icon / "Contents.json"]
    files += [ROOT / path for path in (
        "README.md", "check-ios.sh", "Tests/CoreChecks.swift", "Tests/Interop.swift",
        "Tests/CameraDoubles.swift", "Tests/CameraFlow.swift",
        "Tests/check-project.py", "Tests/check-preview.py", "Tests/check-shader.cpp", "Tests/CPU/metal_stdlib")]
    for item in files:
        require(item.is_file() and item.stat().st_size and ROOT in item.resolve().parents, "invalid file " + str(item))
        if item.name == "Contents.json":
            json.loads(item.read_bytes())
    require(b"\r" not in (ROOT / "check-ios.sh").read_bytes(), "Mac build script needs LF line endings")
    print(f"PASS iOS {version}, {len(listed)} compiled sources, shared scheme, permissions, privacy and RGB icon")
    return version, files


def archive(folder, version, sources):
    folder.mkdir(parents=True, exist_ok=True)
    name = f"WirelessCam-{version}-ios-source"
    output = folder / (name + ".zip")
    license_path = ROOT / "LICENSE"
    if not license_path.is_file():
        license_path = ROOT.parent / "LICENSE"
    require(license_path.is_file(), "missing GPL-3.0 license")
    with ZipFile(output, "w", compression=ZIP_DEFLATED, compresslevel=9) as package:
        license_entry = ZipInfo(name + "/LICENSE")
        license_entry.create_system = 3
        license_entry.external_attr = 0o100644 << 16
        package.writestr(license_entry, license_path.read_bytes(), compress_type=ZIP_DEFLATED)
        for source in sorted(sources):
            entry = ZipInfo(name + "/" + source.relative_to(ROOT).as_posix())
            entry.create_system = 3
            entry.external_attr = (0o100755 if source.suffix == ".sh" else 0o100644) << 16
            package.writestr(entry, source.read_bytes(), compress_type=ZIP_DEFLATED)
    with ZipFile(output) as package:
        require(len(package.namelist()) == len(sources) + 1 and package.testzip() is None, "archive verification failed")
        require(package.read(name + "/LICENSE") == license_path.read_bytes(), "license mismatch")
        for source in sources:
            require(package.read(name + "/" + source.relative_to(ROOT).as_posix()) == source.read_bytes(),
                    f"archive mismatch for {source}")
    print(f"PASS {len(sources) + 1} files, SHA256 {hashlib.sha256(output.read_bytes()).hexdigest()}  {output.name}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--package", type=Path, help="write a verified source zip to this folder")
    args = parser.parse_args()
    number, members = check()
    if args.package is not None:
        archive(args.package, number, members)
