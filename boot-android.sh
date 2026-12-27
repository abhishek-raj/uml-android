#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"
base=$PWD
kernel=$base/build/binder
work=$base/build/android
mkdir -p "$work"/{run,share}
cd "$work"
export PATH="$PREFIX/bin:$PATH"
umask 077
exec 9>boot.lock
flock -n 9 || { echo "Another guest is using this image" >&2; exit 1; }

mode=
for option in "$@"; do
    case $option in
        --viewer|--surface|--prepare) [[ -z $mode ]] || exit 2; mode=$option ;;
        *) echo "Usage: bash boot-android.sh [--prepare|--viewer|--surface]" >&2; exit 2 ;;
    esac
done
if [[ ! -f root.img ]]; then
    python3 "$base/android/fetch.py"
    truncate -s 3G root.img.part
    "$PREFIX/bin/mkfs.ext4" -q -F -m 0 -d android.tar.gz root.img.part
    mv root.img.part root.img
fi
install_guest() {
    if debugfs -R "cat $2" root.img 2>/dev/null | cmp -s - "$1"; then
        return
    fi
    debugfs -w -R "rm $2" root.img 2>/dev/null
    debugfs -w -R "write $1 $2" root.img
    debugfs -R "cat $2" root.img | cmp - "$1"
}
if [[ ! -f .prepared || root.img -nt .prepared || "$base/android/boot-probe.rc" -nt .prepared || "$base/android/display.sh" -nt .prepared ]]; then
    install_guest "$base/android/display.sh" /system/bin/uml-display.sh
    install_guest "$base/android/boot-probe.rc" /system/etc/init/uml-boot-probe.rc
    touch .prepared
fi
if [[ $mode == --prepare ]]; then exit 0; fi
viewer=()
limit=${BOOT_TIMEOUT:-480}
fps=${UML_FPS:-10}
display=${UML_DISPLAY:-mirror}
format=${UML_FORMAT:-shm}
case $mode in
    --viewer|--surface)
        viewer=("$mode")
        limit=${VIEWER_TIMEOUT:-1800}
        fps=${UML_FPS:-60}
        if [[ $mode == --surface ]]; then
            display=mirror
            format=shm
        fi
        ;;
esac
[[ $fps =~ ^[1-9][0-9]{0,2}$ ]] || { echo "Invalid UML_FPS" >&2; exit 2; }
[[ $display == mirror || $display == legacy ]] || { echo "Invalid UML_DISPLAY" >&2; exit 2; }
[[ $format == shm || $format == jpeg || $format == raw ]] || { echo "Invalid UML_FORMAT" >&2; exit 2; }
mirror=0
sdk=${ANDROID_JAR:-${ANDROID_HOME:-$HOME/android-sdk}/platforms/android-36/android.jar}
if (( ${#viewer[@]} )) && [[ $display == mirror ]]; then
    src=$base/android/GuestDisplay.java
    if [[ -f .mirror && -f uml-display.jar && ! $src -nt .mirror ]]; then
        install_guest "$work/uml-display.jar" /system/framework/uml-display.jar
        mirror=1
    elif [[ -f $sdk ]] && command -v javac >/dev/null && command -v d8 >/dev/null; then
        mkdir -p classes
        javac --release 11 -classpath "$sdk" -d classes "$src"
        d8 --min-api 31 --lib "$sdk" --output uml-display.jar classes/GuestDisplay.class
        install_guest "$work/uml-display.jar" /system/framework/uml-display.jar
        touch .mirror .prepared
        mirror=1
    elif [[ $format == shm ]]; then
        echo "Shared memory requires javac, d8 and $sdk. Install them or select UML_DISPLAY=legacy." >&2
        exit 1
    else
        echo "Missing javac, d8 or $sdk; using screencap." >&2
    fi
fi
grep -qx 'CONFIG_PAGE_SIZE_4KB=y' "$kernel/kernel.config" || {
    echo "Rebuild with bash build-kernel.sh for 4 KiB Android 12 binaries." >&2
    exit 1
}

# The system disk is always disposable.
overlay=$(mktemp -d "$work/boot.XXXXXXXX")
mkdir "$overlay/share"
cleanup() {
    rm -f "$overlay/disk.cow" "$overlay/share/"{frame.png,next.png,frame.jpg,frame.rgba,next.frame,raw,event,next,active,stats,stats.tmp,redraw}
    rmdir "$overlay/share" "$overlay"
}
trap cleanup EXIT
shm=0
if (( mirror )); then
    case $format in
        shm)
            if ! "$kernel/libvmlinux.so" --help 2>&1 | grep 'uml_display_fd=' >/dev/null; then
                echo 'Rebuild with bash build-kernel.sh for shared memory, or set UML_FORMAT=jpeg.' >&2
                exit 1
            fi
            shm=1
            viewer+=(--shm)
            ;;
        raw) touch "$overlay/share/raw" ;;
    esac
fi
ulimit -c 0
python3 -Bu "$base/android/monitor.py" "$overlay/share" "$limit" "${viewer[@]}" -- \
    "$kernel/libvmlinux.so" \
    "mem=${UML_RAM_MB:-1024}M" "seccomp=${UML_SECCOMP:-auto}" "ncpus=${UML_CPUS:-2}" umid=android \
    "uml_dir=$work/run" "hostfs=$overlay/share" \
    "stub_exe=$kernel/libuml-stub.so" "ubd0=$overlay/disk.cow,$work/root.img" \
    root=/dev/ubda rootfstype=ext4 rw con=null con0=null,fd:1 ssl=null \
    panic=1 printk.devkmsg=on ignore_loglevel init=/init -- qemu=1 androidboot.hardware=redroid \
    androidboot.use_memfd=1 androidboot.redroid_gpu_mode=guest \
    androidboot.redroid_width=480 androidboot.redroid_height=800 \
    androidboot.redroid_dpi=160 "androidboot.redroid_fps=$fps" \
    "androidboot.uml_viewer=$(( ${#viewer[@]} > 0 ))" "androidboot.uml_mirror=$mirror" \
    "androidboot.uml_shm=$shm"
