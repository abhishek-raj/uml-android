#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"
base=$PWD
kernel=$base/build/binder
work=$base/build/android
mkdir -p "$work"/{run,share}
cd "$work"
export PATH="$PREFIX/bin:$PATH"
exec 9>boot.lock
flock -n 9 || { echo "Another guest is using this image" >&2; exit 1; }

if [[ ! -f root.img ]]; then
    python3 "$base/android/fetch.py"
    truncate -s 3G root.img.part
    "$PREFIX/bin/mkfs.ext4" -q -F -m 0 -d android.tar.gz root.img.part
    mv root.img.part root.img
fi
rc=/system/etc/init/uml-boot-probe.rc
if [[ ! -f .prepared || root.img -nt .prepared || "$base/android/boot-probe.rc" -nt .prepared ]]; then
    debugfs -w -R "rm $rc" root.img 2>/dev/null
    debugfs -w -R "write $base/android/boot-probe.rc $rc" root.img
    debugfs -R "cat $rc" root.img | cmp - "$base/android/boot-probe.rc"
    touch .prepared
fi
if [[ ${1:-} == --prepare ]]; then exit 0; fi
grep -qx 'CONFIG_PAGE_SIZE_4KB=y' "$kernel/kernel.config" || {
    echo "Rebuild with bash build-kernel.sh for 4 KiB Android 12 binaries." >&2
    exit 1
}

# Keep all guest writes in a fresh disposable overlay, even on timeout.
overlay=$(mktemp -d "$work/boot.XXXXXXXX")
trap 'rm -f "$overlay/disk.cow"; rmdir "$overlay"' EXIT
ulimit -c 0
timeout -k 10 "${BOOT_TIMEOUT:-480}" "$kernel/libvmlinux.so" \
    mem=1024M "seccomp=${UML_SECCOMP:-auto}" "ncpus=${UML_CPUS:-2}" umid=android \
    "uml_dir=$work/run" "hostfs=$work/share" \
    "stub_exe=$kernel/libuml-stub.so" "ubd0=$overlay/disk.cow,$work/root.img" \
    root=/dev/ubda rootfstype=ext4 rw con=null con0=null,fd:1 ssl=null \
    panic=1 printk.devkmsg=on ignore_loglevel init=/init -- qemu=1 androidboot.hardware=redroid \
    androidboot.use_memfd=1 androidboot.redroid_gpu_mode=guest \
    androidboot.redroid_width=480 androidboot.redroid_height=800 \
    androidboot.redroid_dpi=160 androidboot.redroid_fps=10 \
    2>&1 | python3 -u "$base/android/monitor.py"
