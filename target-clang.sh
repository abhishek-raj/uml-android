#!/bin/sh
# Kbuild passes a GNU target; UML's userspace objects need the Android ABI.
exec clang "$@" --target=aarch64-linux-android30 --sysroot="$TOOLCHAIN/sysroot" \
    --start-no-unused-arguments -L"$TOOLCHAIN/lib/clang/18/lib/linux/aarch64" \
    --end-no-unused-arguments
