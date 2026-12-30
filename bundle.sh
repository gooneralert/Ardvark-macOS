#!/bin/bash
# Build, sign and update Ardvark.app and Ardvark Launcher.app.
# Uses the existing local "Noxium Local Signing" certificate (see signing.sh)
# when it exists, so the app signature stays the same across rebuilds and
# macOS keeps permissions. Falls back to ad-hoc signing if the certificate is
# missing (the permissions will then need to be granted again after rebuilds).
set -e

cd "$(dirname "$0")"
source ./signing.sh

[[ -d /tmp/noxium-tools/node/bin ]] && export PATH="/tmp/noxium-tools/node/bin:$PATH"
[[ -d "$HOME/.local/opt/node26/bin" ]] && export PATH="$HOME/.local/opt/node26/bin:$PATH"
[[ -d /tmp/noxium-tools/cargo/bin ]] && export PATH="/tmp/noxium-tools/cargo/bin:$PATH"
[[ -d /tmp/cmake-tool/cmake-3.31.6-macos-universal/CMake.app/Contents/bin ]] && export PATH="/tmp/cmake-tool/cmake-3.31.6-macos-universal/CMake.app/Contents/bin:$PATH"
[[ -d /tmp/noxium-tools/rustup ]] && export RUSTUP_HOME=/tmp/noxium-tools/rustup
[[ -d /tmp/noxium-tools/cargo ]] && export CARGO_HOME=/tmp/noxium-tools/cargo

if [[ "${1:-}" != "--skip-build" ]]; then
    (cd backend && cmake --build build --parallel 4)
    (cd frontend && npm run build)
    (cd frontend/src-tauri && cargo build --release --features tauri/custom-protocol)
    (cd launcher/src-tauri && cargo build --release --features tauri/custom-protocol)
fi

identity="$(ardvark_identity)"
app="Ardvark.app"
launcher="Ardvark Launcher.app"

codesign --force --sign "$identity" --entitlements entitlements.plist backend/build/backend
codesign --verify --strict backend/build/backend

# Stop a running Ardvark or Launcher before replacing their binaries, so the
# files on disk and the running processes never use different signatures.
# The Noxium patterns also stop processes left from the old app names.
pkill -f 'Ardvark.app/Contents/MacOS/' 2>/dev/null || true
pkill -f 'Noxium.app/Contents/MacOS/' 2>/dev/null || true
pkill -f 'Ardvark Launcher.app/Contents/MacOS/' 2>/dev/null || true
pkill -f 'Noxium Launcher.app/Contents/MacOS/' 2>/dev/null || true
sleep 1

mkdir -p "$app/Contents/MacOS" "$app/Contents/Resources"
install -m 755 backend/build/backend "$app/Contents/MacOS/backend.new"
install -m 755 frontend/src-tauri/target/release/ardvark "$app/Contents/MacOS/ardvark.new"
mv -f "$app/Contents/MacOS/backend.new" "$app/Contents/MacOS/backend"
mv -f "$app/Contents/MacOS/ardvark.new" "$app/Contents/MacOS/ardvark"
# Both apps share the launcher artwork. icon.icns is the fallback for macOS 15
# and earlier. Assets.car gives macOS 26+ the flat icon without the system's
# Liquid Glass restyle of legacy .icns icons. To rebuild it from the Icon
# Composer source (actool, or the pure-Rust accord replacement):
#   actool/accord --compile out --platform macosx --minimum-deployment-target 11.0 \
#     --app-icon AppIcon launcher/src-tauri/icons/AppIcon.icon
# then copy out/Assets.car to launcher/src-tauri/icons/Assets.car.
install -m 644 frontend/src-tauri/icons/icon.icns "$app/Contents/Resources/icon.icns"
install -m 644 launcher/src-tauri/icons/Assets.car "$app/Contents/Resources/Assets.car"

codesign --force --sign "$identity" --entitlements entitlements.plist "$app/Contents/MacOS/backend"
codesign --force --sign "$identity" "$app/Contents/MacOS/ardvark"
codesign --force --sign "$identity" "$app"
codesign --verify --strict "$app"

echo "Signed Ardvark.app with identity: $identity"

# Standalone launcher: sign Roblox and launch Ardvark, kept next to Ardvark.app.
mkdir -p "$launcher/Contents/MacOS" "$launcher/Contents/Resources"
install -m 755 launcher/src-tauri/target/release/ardvark-launcher "$launcher/Contents/MacOS/ardvark-launcher.new"
mv -f "$launcher/Contents/MacOS/ardvark-launcher.new" "$launcher/Contents/MacOS/ardvark-launcher"
install -m 644 launcher/src-tauri/icons/icon.icns "$launcher/Contents/Resources/icon.icns"
install -m 644 launcher/src-tauri/icons/Assets.car "$launcher/Contents/Resources/Assets.car"

codesign --force --sign "$identity" "$launcher/Contents/MacOS/ardvark-launcher"
codesign --force --sign "$identity" "$launcher"
codesign --verify --strict "$launcher"

echo "Signed Ardvark Launcher.app with identity: $identity"
