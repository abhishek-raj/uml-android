#!/usr/bin/env bash
# Fetch Termux's Android build of virglrenderer for the app's graphics check.
# It has libepoxy built in and depends only on Android's own libraries.
set -euo pipefail
cd "$(dirname "$0")"
export PATH="$PREFIX/bin:$PATH"
deb=virglrenderer-bin_1.3.0-3_aarch64.deb
digest=d181b1f318fa23fa7826b476a6a11ca7892f345643f4de1df9b66f1f55face5b
mirror=${TERMUX_MIRROR:-https://packages.termux.dev/apt/termux-main}
out=$PWD/build/virgl
mkdir -p "$out/licenses"
if ! echo "$digest  $out/$deb" | sha256sum -c --status 2>/dev/null; then
    curl -fL --max-time 180 -o "$out/$deb.part" "$mirror/pool/main/v/virglrenderer-bin/$deb"
    echo "$digest  $out/$deb.part" | sha256sum -c -
    mv "$out/$deb.part" "$out/$deb"
fi
work=$(mktemp -d "$TMPDIR/virgl.XXXXXXXX")
trap 'rm -rf "$work"' EXIT
dpkg-deb -x "$out/$deb" "$work"
files=$work/data/data/com.termux/files/usr
install -m755 "$files/libexec/virglrenderer/libvirglrenderer.so" "$out/"
install -m644 "$files"/include/virgl/*.h "$out/"
install -m644 "$files"/share/doc/virglrenderer/COPYING-* "$out/licenses/"
echo "$out/libvirglrenderer.so"
