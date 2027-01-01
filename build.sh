#!/bin/sh
# Builds an unsigned PlaWin.ipa. Needs macOS with Xcode.
set -eu
rm -rf build
mkdir -p build/Payload/PlaWin.app
SDK=$(xcrun --sdk iphoneos --show-sdk-path)
TARGET=arm64-apple-ios16.0
xcrun --sdk iphoneos clang -target $TARGET -isysroot "$SDK" -O2 -c Core/plawin.c -o build/plawin.o
xcrun --sdk iphoneos swiftc -target $TARGET -sdk "$SDK" -O -parse-as-library \
  -import-objc-header Core/plawin.h App/PlaWinApp.swift build/plawin.o \
  -o build/Payload/PlaWin.app/PlaWin
cp App/Info.plist build/Payload/PlaWin.app/
(cd build && zip -qr PlaWin.ipa Payload)
echo "build/PlaWin.ipa"
