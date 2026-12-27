#!/bin/bash
# Run locally on a Mac with Xcode and the iOS SDKs installed. No signing or upload.
set -euo pipefail
cd "$(dirname "$0")"
root="$PWD"
out="$root/build/check"
mkdir -p "$out"
xcodebuild -version
plutil -lint WirelessCam/Info.plist WirelessCam/PrivacyInfo.xcprivacy
xcrun --sdk macosx swiftc -sdk "$(xcrun --sdk macosx --show-sdk-path)" \
  -swift-version 5 -D WCAM_TEST_DOUBLES -parse-as-library WirelessCam/Core/*.swift \
  WirelessCam/Camera/{CameraEngine,CameraCommands,CameraFrames}.swift Tests/*.swift -o "$out/CoreChecks"
"$out/CoreChecks"
xcrun --sdk macosx clang++ -std=c++17 -I Tests/CPU -Wno-unknown-attributes \
  -Wno-ignored-attributes Tests/check-shader.cpp -o "$out/ShaderChecks"
"$out/ShaderChecks"
if command -v ffmpeg >/dev/null && command -v python3 >/dev/null; then
  python3 Tests/check-preview.py "$out/CoreChecks"
else
  echo "SKIP optional H.264 round trip (requires python3 and ffmpeg)"
fi
build_target() {
  local sdk="$1" variant="$2" destination="$3"
  xcodebuild -project "$root/WirelessCam.xcodeproj" -scheme WirelessCam \
    -derivedDataPath "$out/DerivedData" -configuration "$variant" -sdk "$sdk" \
    -destination "$destination" CODE_SIGNING_ALLOWED=NO CODE_SIGNING_REQUIRED=NO \
    build
  local app="$out/DerivedData/Build/Products/$variant-$sdk/WirelessCam.app"
  for name in WirelessCam Info.plist Assets.car default.metallib PrivacyInfo.xcprivacy; do
    test -s "$app/$name" || { echo "Missing $name in $app" >&2; exit 1; }
  done
  echo "PASS $variant $sdk unsigned app"
}
build_target iphonesimulator Debug "generic/platform=iOS Simulator"
build_target iphoneos Release "generic/platform=iOS"
echo "Build checks finished. Test camera, network and timing on a signed physical device."
