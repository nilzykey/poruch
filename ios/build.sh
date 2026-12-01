#!/bin/bash
# Builds the core and the app without code signing. usage: build.sh iphoneos|iphonesimulator
set -euo pipefail
cd "$(dirname "$0")"
SDK=$1
cmake -S ../core -B build/core-$SDK -DCMAKE_SYSTEM_NAME=iOS -DCMAKE_OSX_SYSROOT=$SDK -DCMAKE_OSX_ARCHITECTURES=arm64 \
  -DCMAKE_OSX_DEPLOYMENT_TARGET=17.0 -DCMAKE_BUILD_TYPE=Release > /dev/null
cmake --build build/core-$SDK -j4 --target poruch_core rnnoise_static opus | tail -3
mkdir -p build/lib-$SDK
find build/core-$SDK -name '*.a' -exec cp {} build/lib-$SDK/ \;
xcodegen generate
xcodebuild -project Poruch.xcodeproj -scheme Poruch -configuration Release -sdk $SDK -arch arm64 \
  -derivedDataPath build/dd CODE_SIGNING_ALLOWED=NO build > build/xcode.log || { grep -E "error:" -A3 build/xcode.log | head -60; exit 1; }
grep -E "warning:.*Sources" build/xcode.log | sort -u | head -20 || true
