#!/bin/bash
set -e

cd "$(dirname "$0")"
git submodule update --init --recursive -- deps
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 1

source ../signing.sh
identity="$(ardvark_identity)"
codesign --force --sign "$identity" --entitlements ../entitlements.plist build/backend
codesign --verify --strict build/backend
