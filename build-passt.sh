#!/usr/bin/env bash
# Build passt, which gives the guest internet access without root.
set -euo pipefail
cd "$(dirname "$0")"
base=$PWD
export PATH="$PREFIX/bin:$PATH"
passt=3a890a678fbeb930d41274c0258c1905f43cc068
transport=6583cfc35e2d0ecbed860b41c407ddb110583ab7
work=$(mktemp -d "$TMPDIR/passt.XXXXXXXX")
trap 'rm -rf "$work"' EXIT
git clone -q https://passt.top/passt "$work/src"
cd "$work/src"
git checkout -q "$passt"
curl -fsSL "https://raw.githubusercontent.com/abhishek-raj/uml-transport/$transport/passt/passt-uml.patch" |
    git apply
page=$(python3 -c 'import os; print(os.sysconf("SC_PAGE_SIZE"))')
make CC="clang -include $base/passt-bionic.h -DHOST_PAGE_SIZE=$page" VERSION="${passt:0:7}-uml" passt
install -Dm755 passt "$base/build/passt/passt"
echo "$base/build/passt/passt"
