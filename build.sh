#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# macOS build. Needs only the Xcode Command Line Tools.
#   build/link-helper                         terminal version, used by the tests
#   build/PatternAgents Link Helper.app       menu bar app
#   dist/PatternAgents-Link-Helper-mac.zip    what people download
set -euo pipefail
cd "$(dirname "$0")"

LINK_REPO=https://github.com/Ableton/link.git
LINK_COMMIT=$(cat LINK_COMMIT)
SDK=build/ableton-link
NAME="PatternAgents Link Helper"
VERSION=$(cat VERSION)

mkdir -p build dist
if [ "$(cat "$SDK/.git/shallow" 2>/dev/null || true)" != "$LINK_COMMIT" ] ||
  [ ! -f "$SDK/modules/asio-standalone/include/asio/version.hpp" ]; then
  echo "Fetching Ableton Link $LINK_COMMIT"
  rm -rf "$SDK"
  git init -q "$SDK"
  git -C "$SDK" remote add origin "$LINK_REPO"
  git -C "$SDK" fetch -q --depth 1 origin "$LINK_COMMIT"
  git -C "$SDK" checkout -q --detach FETCH_HEAD
  git -C "$SDK" submodule update -q --init --depth 1 modules/asio-standalone
fi

# These definitions mirror the SDK's cmake_include/*.cmake; recheck them when moving the pin.
ASIO="$SDK/modules/asio-standalone/include"
ASIO_VERSION=$(awk '$1 == "#define" && $2 == "ASIO_VERSION" { print $3 }' "$ASIO/asio/version.hpp")
ASIO_NAMESPACE="link_asio_$((ASIO_VERSION / 100000))_$((ASIO_VERSION / 100 % 1000))_$((ASIO_VERSION % 100))"

# Name the SDK's libc++ explicitly: Command Line Tools upgrades can leave a partial
# usr/include/c++/v1 behind that shadows it ("'cstddef' file not found").
LIBCXX="$(xcrun --sdk macosx --show-sdk-path)/usr/include/c++/v1"

compile() {
  xcrun --sdk macosx clang++ -std=c++17 -O2 -DNDEBUG -arch arm64 -arch x86_64 \
    -mmacosx-version-min=11.0 -Wall -Wextra -nostdinc++ -isystem "$LIBCXX" "$@"
}
compile -c src/server.cpp -o build/server.o \
  -DLINK_PLATFORM_UNIX=1 -DLINK_PLATFORM_MACOSX=1 \
  -DASIO_STANDALONE=1 -DASIO_NO_TYPEID=1 -DASIO_VERSION_NAMESPACE="$ASIO_NAMESPACE" \
  -isystem "$SDK/include" -isystem "$ASIO"
compile -c src/protocol.cpp -o build/protocol.o
compile src/main.cpp build/server.o build/protocol.o -Wl,-x -o build/link-helper

APP="build/$NAME.app"
rm -rf "$APP"
mkdir -p "$APP/Contents/MacOS" "$APP/Contents/Resources"
compile -fobjc-arc src/app_mac.mm build/server.o build/protocol.o -framework Cocoa -Wl,-x \
  -o "$APP/Contents/MacOS/$NAME"
sed "s/@VERSION@/$VERSION/" src/Info.plist >"$APP/Contents/Info.plist"
cp assets/app.icns "$APP/Contents/Resources/"
codesign --force --sign - "$APP" # Ad hoc: Apple silicon requires a signature. Not notarized.

STAGE="build/stage/$NAME"
ZIP=dist/PatternAgents-Link-Helper-mac.zip
SOURCE=$(git describe --always --dirty --abbrev=40 --exclude '*')
rm -rf build/stage build/unzipped "$ZIP"
mkdir -p "$STAGE"
ditto "$APP" "$STAGE/$NAME.app"
cp assets/READ-ME-FIRST-mac.txt "$STAGE/READ ME FIRST.txt"
cp LICENSE.md "$STAGE/LICENSE.txt"
sed "s/@BUILD@/version $VERSION, source commit $SOURCE, Link commit $LINK_COMMIT/" THIRD-PARTY-NOTICES.txt \
  >"$STAGE/THIRD-PARTY-NOTICES.txt"
ditto -c -k --norsrc --noextattr --keepParent "$STAGE" "$ZIP"

# The zip is what ships, so check that.
ditto -x -k "$ZIP" build/unzipped
UNZIPPED="build/unzipped/$NAME/$NAME.app"
codesign --verify --deep --strict "$UNZIPPED"
xcrun lipo "$UNZIPPED/Contents/MacOS/$NAME" -verify_arch arm64 x86_64
echo "Built $ZIP ($VERSION)"
