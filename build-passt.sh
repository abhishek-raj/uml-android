#!/usr/bin/env bash
# Build passt, which gives the guest internet access without root.
set -euo pipefail
cd "$(dirname "$0")"
base=$PWD
source ./toolchain.sh
passt=3a890a678fbeb930d41274c0258c1905f43cc068
transport=6583cfc35e2d0ecbed860b41c407ddb110583ab7
work=$(mktemp -d "$TMPDIR/passt.XXXXXXXX")
trap 'rm -rf "$work"' EXIT
git clone -q https://passt.top/passt "$work/src"
cd "$work/src"
git checkout -q "$passt"
curl -fsSL -o passt-uml.patch \
    "https://raw.githubusercontent.com/abhishek-raj/uml-transport/$transport/passt/passt-uml.patch"
git apply passt-uml.patch
# The app needs a phone with 4 KiB pages, like the guest kernel.
cc="clang --target=aarch64-linux-android29 --sysroot=$toolchain/sysroot"
cc+=" --start-no-unused-arguments -L$runtime --end-no-unused-arguments"
# Bionic's allocator and network hooks can make these at any time.
libc_calls="getrlimit prlimit64 mmap munmap madvise mprotect prctl futex getrandom getpid gettid"
make CC="$cc -include $base/passt-bionic.h -DHOST_PAGE_SIZE=4096" \
    EXTRA_SYSCALLS="$libc_calls" VERSION="${passt:0:7}-uml" passt
install -Dm755 passt "$base/build/passt/passt"
install -Dm644 -t "$base/build/passt/licenses" LICENSES/GPL-2.0-or-later.txt LICENSES/BSD-3-Clause.txt
git archive --format=tar.gz --prefix="passt-${passt:0:7}/" --add-file=passt-uml.patch \
    -o "$base/build/passt/passt-source.tar.gz" "$passt"
echo "$base/build/passt/passt"
