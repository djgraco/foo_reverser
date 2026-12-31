#!/usr/bin/env bash
# Build the SDK and the universal component with the same Xcode workspace
# structure as the pinned SDK sample. Run only on a macOS build host.
set -euo pipefail
cd "$(dirname "$0")/.."
[[ "$(uname -s)" == Darwin ]] || { echo "macOS is required." >&2; exit 1; }
xcodebuild -version
[[ "$(xcodebuild -version)" == "Xcode 26"* ]] || { echo "Xcode 26 is required." >&2; exit 1; }
sdk_url='https://www.foobar2000.org/downloads/SDK-2026-12-03.7z'
sdk_sha='76c028ca824ef3ffd8f1339ea98c9cceebfce7f47aa5416ae0cdee7277e26150'
archive='.sdk-download/SDK-2026-12-03.7z'
mkdir -p .sdk-download build/macos
if [[ ! -f "$archive" ]]; then
    curl --fail --location --retry 3 "$sdk_url" --output "$archive.partial"
    mv "$archive.partial" "$archive"
fi
printf '%s  %s\n' "$sdk_sha" "$archive" | shasum -a 256 -c -
if command -v 7zz >/dev/null; then sevenzip=7zz
elif command -v 7z >/dev/null; then sevenzip=7z
else echo '7-Zip (7zz or 7z) is required.' >&2; exit 1
fi
"$sevenzip" x "$archive" "-o$PWD/sdk" -y
test -f sdk/foobar2000/SDK/foobar2000_SDK.xcodeproj/project.pbxproj
version="$(python3 -c 'from scripts.package_macos import component_version; print(component_version())')"
xcodebuild -workspace foo_reverser.xcworkspace -scheme foo_reverser \
    -configuration Release -derivedDataPath "$PWD/build/macos/DerivedData" \
    -destination 'generic/platform=macOS' ARCHS='arm64 x86_64' ONLY_ACTIVE_ARCH=NO \
    MACOSX_DEPLOYMENT_TARGET=11.0 MARKETING_VERSION="$version" \
    CODE_SIGN_IDENTITY=- CODE_SIGNING_REQUIRED=NO build
bundle="build/macos/DerivedData/Build/Products/Release/foo_reverser.component"
binary="$bundle/Contents/MacOS/foo_reverser"
test -x "$binary"
lipo -verify_arch x86_64 arm64 "$binary"
for arch in x86_64 arm64; do
    nm -arch "$arch" -gU "$binary" | grep -E '[[:space:]]_foobar2000_get_interface$'
done
# Ad-hoc signing is not Developer ID signing or notarization.
codesign --force --sign - "$bundle"
python3 -m scripts.package_macos pack --bundle "$bundle"
codesign --verify --strict --verbose=2 "$bundle"
