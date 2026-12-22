#!/bin/sh
# SPDX-License-Identifier: MIT
# Rebuild the bundled guest library on x86-64 with Qt 5 development tools.
# The target application supplies its own Qt at runtime.
set -eu
cd "$(dirname "$0")/.."
CXX=${CXX:-g++}
MOC=${MOC:-moc}
case "$("$CXX" -dumpmachine)" in
    x86_64-*) ;;
    *) echo "An x86-64 guest compiler is required" >&2; exit 1 ;;
esac
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
name=libwemeet_portal_shim.so.1
src=src/wemeet_portal_shim.cpp
if [ -z "${QT_INCLUDES:-}" ]; then
    QT_INCLUDES=$(pkg-config --cflags-only-I Qt5Core Qt5DBus)
fi
"$MOC" $QT_INCLUDES "$src" -o "$tmp/wemeet_portal_shim.moc"
"$CXX" -I"$tmp" $QT_INCLUDES -fPIC -O2 -std=c++17 -Wall -Wextra -shared \
    -Wl,-z,defs -Wl,-soname,"$name" -o "$tmp/$name" "$src" \
    -l:libQt5DBus.so.5 -l:libQt5Core.so.5 -ldl
strip --strip-unneeded "$tmp/$name"
install -m 755 "$tmp/$name" "x64lib/$name"
