#!/bin/sh
# Regenerate the Win32 icon with Inkscape 0.92 and ImageMagick 6.
set -eu
cd "$(dirname "$0")"
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
set --
for size in 16 18 20 24 28 32 40 48 64 128 256; do
    inkscape -z -w "$size" -e "$work/$size.png" slate.svg >/dev/null
    set -- "$@" "$work/$size.png"
done
convert "$@" slate.ico
