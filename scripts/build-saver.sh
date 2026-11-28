#!/bin/sh
# Build "Blue Box After Dark.saver", the macOS screen saver that runs After
# Dark modules in Blue Box, into a folder (default .build/saver): a
# universal bundle, for Apple silicon and Intel Macs (BLUEBOX_SAVER_ARCHS
# names others, e.g. "arm64" alone for a quicker build).
#
#   scripts/build-saver.sh [out-folder]
#
# To install it, double-click the .saver (System Settings offers to install
# it for this user) or copy it to ~/Library/Screen Savers; then choose it in
# System Settings > Screen Saver and use Options... to pick a module.
set -eu

root=$(cd "$(dirname "$0")/.." && pwd)
out=${1:-$root/.build/saver}
name="Blue Box After Dark"
version=$(git -C "$root" describe --always --dirty 2>/dev/null || echo dev)

archs=${BLUEBOX_SAVER_ARCHS:-arm64 x86_64}
set --
for a in $archs; do
	set -- "$@" --arch "$a"
done
swift build -c release --product bluebox --package-path "$root"
icontool=$(swift build -c release --show-bin-path --package-path "$root")/bluebox
swift build -c release --product BlueBoxSaver --package-path "$root" "$@"
bin=$(swift build -c release --show-bin-path --package-path "$root" "$@")

saver="$out/$name.saver"
rm -rf "$saver"
mkdir -p "$saver/Contents/MacOS" "$saver/Contents/Resources"
cp "$bin/libBlueBoxSaver.dylib" "$saver/Contents/MacOS/$name"
install_name_tool -id "@loader_path/$name" "$saver/Contents/MacOS/$name"
for a in $archs; do
	lipo "$saver/Contents/MacOS/$name" -verify_arch "$a" || { echo "build-saver: no $a code in the bundle" >&2; exit 1; }
done

cat > "$saver/Contents/Info.plist" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
	<key>CFBundleDevelopmentRegion</key>
	<string>en</string>
	<key>CFBundleExecutable</key>
	<string>$name</string>
	<key>CFBundleIdentifier</key>
	<string>org.bluebox.afterdark-saver</string>
	<key>CFBundleInfoDictionaryVersion</key>
	<string>6.0</string>
	<key>CFBundleName</key>
	<string>$name</string>
	<key>CFBundlePackageType</key>
	<string>BNDL</string>
	<key>CFBundleShortVersionString</key>
	<string>1.0</string>
	<key>CFBundleVersion</key>
	<string>$version</string>
	<key>LSMinimumSystemVersion</key>
	<string>13.0</string>
	<key>NSPrincipalClass</key>
	<string>BlueBoxAfterDarkView</string>
	<key>NSHumanReadableCopyright</key>
	<string>Blue Box. After Dark modules are their authors'.</string>
</dict>
</plist>
EOF

# System Settings' thumbnail: Blue Box's icon on black.
icons=$(mktemp -d)
trap 'rm -rf "$icons"' EXIT INT TERM
"$icontool" make-iconset "$icons/Blue Box.iconset" >/dev/null
sips -Z 50 "$icons/Blue Box.iconset/icon_128x128.png" --out "$icons/small.png" >/dev/null
sips -p 58 90 --padColor 000000 "$icons/small.png" --out "$saver/Contents/Resources/thumbnail.png" >/dev/null
sips -Z 100 "$icons/Blue Box.iconset/icon_128x128@2x.png" --out "$icons/large.png" >/dev/null
sips -p 116 180 --padColor 000000 "$icons/large.png" --out "$saver/Contents/Resources/thumbnail@2x.png" >/dev/null
rm -rf "$icons"

# Signed for this Mac only (no identity): the screen saver host loads
# bundles that aren't signed by a developer (it disables library validation).
codesign --force --sign - "$saver"
echo "$saver"
