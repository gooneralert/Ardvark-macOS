#!/bin/bash
set -e

cd "$(dirname "$0")"
entitlements="entitlements.plist"

pkill -9 -f '/Roblox.app/Contents/MacOS/' || true
pkill -9 -f '/RobloxPlayer.app/Contents/MacOS/' || true
pkill -9 -f '/RobloxMenuBar.app/Contents/' || true
defaults delete com.roblox.RobloxPlayerChannel www.roblox.com 2>/dev/null || true

echo "Closing Roblox and signing it for use with Ardvark..."
shopt -s nullglob

sign_app() {
    local app="$1"
    echo "Signing $app"
    codesign --force --deep --sign - --entitlements "$entitlements" "$app"
    codesign --verify --deep --strict "$app"
}

signed=0

# Normal Roblox install.
for app in "/Applications/Roblox.app" "$HOME/Applications/Roblox.app"; do
    if [[ -d "$app" ]]; then
        sign_app "$app"
        signed=1
    fi
done

# Froststrap runs its own copy of Roblox from its Versions folder, not from
# /Applications/Roblox.app. Sign every copy it has.
for app in "$HOME/Library/Application Support/Froststrap/Versions"/*/RobloxPlayer.app; do
    sign_app "$app"
    signed=1
done

if [[ "$signed" -eq 0 ]]; then
    echo "No Roblox app found (normal Roblox or Froststrap)" >&2
    exit 1
fi

if [[ -f backend/build/backend ]]; then
    source ./signing.sh
    identity="$(ardvark_identity)"
    codesign --force --sign "$identity" --entitlements "$entitlements" backend/build/backend
    codesign --verify --strict backend/build/backend
fi
