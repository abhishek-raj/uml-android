#!/usr/bin/env bash
set -euo pipefail
if [[ -n ${UML_SOUND:-} ]]; then UML_SOUND=$(realpath "$UML_SOUND"); fi
cd "$(dirname "$0")"
base=$PWD
kernel=$base/build/binder
export PATH="$PREFIX/bin:$PATH"
umask 077

mode=
storage=
version=12
gpu=0
for option in "$@"; do
    case $option in
        --android16) version=16 ;;
        --gpu) gpu=1 ;;
        --viewer|--surface|--prepare) [[ -z $mode ]] || exit 2; mode=$option ;;
        --persistent|--disposable) [[ -z $storage ]] || exit 2; storage=$option ;;
        *) echo "Usage: bash boot-android.sh [--android16] [--gpu] [--prepare|--viewer|--surface] [--persistent|--disposable]" >&2; exit 2 ;;
    esac
done
if [[ -z $storage ]]; then
    storage=--disposable
    if [[ $version == 12 && ( $mode == --viewer || $mode == --surface ) ]]; then storage=--persistent; fi
fi

work=$base/build/android
if [[ ${UML_RECLAIM:-0} == 1 ]]; then export UML_RAM_MEMFD=1; fi
size=3G
checks=()
if [[ $version == 16 ]]; then
    if [[ $storage != --disposable ]]; then
        echo "Android 16 supports only disposable boots." >&2
        exit 2
    fi
    work=$base/build/android-16
    size=4G
    checks=(--verify16)
    export UML_RAM_MEMFD=1
    if [[ $mode == --viewer || $mode == --surface ]]; then
        if [[ ${UML_DISPLAY:-direct} != direct || ${UML_FORMAT:-shm} != shm ]]; then
            echo "Android 16 viewers need UML_DISPLAY=direct and UML_FORMAT=shm." >&2
            exit 2
        fi
        UML_RAM_MB=${UML_RAM_MB:-1536}
    fi
fi
if (( gpu )); then
    if [[ ${UML_DISPLAY:-direct} != direct || ${UML_FORMAT:-shm} != shm ]]; then
        echo "--gpu needs UML_DISPLAY=direct and UML_FORMAT=shm." >&2
        exit 2
    fi
    bash "$base/build-virgl.sh"
    export UML_RAM_MEMFD=1
fi
mkdir -p "$work"/{run,share}
cd "$work"
exec 9>boot.lock
flock -n 9 || { echo "Another guest is using this image" >&2; exit 1; }

if [[ ! -f root.img ]]; then
    python3 "$base/android/fetch.py" "$version"
    truncate -s "$size" root.img.part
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
if [[ $version == 16 ]]; then
    install_guest "$base/android/verify16.rc" /system/etc/init/uml-verify16.rc
    install_guest "$base/android/verify16.sh" /system/bin/uml-verify16.sh
fi
if [[ ! -f .prepared || root.img -nt .prepared || "$base/android/boot-probe.rc" -nt .prepared || "$base/android/display.sh" -nt .prepared || "$base/android/install.sh" -nt .prepared ]]; then
    install_guest "$base/android/display.sh" /system/bin/uml-display.sh
    install_guest "$base/android/install.sh" /system/bin/uml-install.sh
    install_guest "$base/android/boot-probe.rc" /system/etc/init/uml-boot-probe.rc
    touch .prepared
fi
bluetooth=${UML_BLUETOOTH:-0}
[[ $bluetooth == 0 || $bluetooth == 1 ]] || { echo "Invalid UML_BLUETOOTH" >&2; exit 2; }
if [[ $bluetooth == 1 ]]; then
    echo '<permissions/>' > bluetooth.xml
else
    echo '<permissions><unavailable-feature name="android.hardware.bluetooth"/></permissions>' > bluetooth.xml
fi
chmod 644 bluetooth.xml  # system_server is not root; debugfs copies the mode.
install_guest "$work/bluetooth.xml" /system/etc/permissions/uml-bluetooth.xml
if [[ -n ${UML_SOUND:-} ]]; then
    if [[ ! -f audio.so || "$base/android/audio_uml.c" -nt audio.so ]]; then
        toolchain=${NDK:-$HOME/android-sdk/ndk/27.2.12479018}/toolchains/llvm/prebuilt/linux-x86_64
        clang --target=aarch64-linux-android30 --sysroot="$toolchain/sysroot" \
            -L"$toolchain/lib/clang/18/lib/linux/aarch64" -shared -fPIC -O2 -fvisibility=hidden \
            -Wall -Wextra -Werror "$base/android/audio_uml.c" -llog -o audio.so
        chmod 644 audio.so
    fi
    install_guest "$work/audio.so" /vendor/lib64/hw/audio.primary.uml.so
fi
if [[ $mode == --prepare ]]; then exit 0; fi
disk=()
init=/init
persistent=0
if [[ $storage == --persistent ]]; then
    persistent=1
    state=$HOME/.local/share/uml-android
    mkdir -p "$state"
    exec 8>"$state/userdata.lock"
    flock -n 8 || { echo "Persistent /data is already in use" >&2; exit 1; }
    data=$state/userdata.img
    if [[ ! -e $data ]]; then
        tmp=$(mktemp "$state/new.XXXXXXXX")
        trap 'rm -f "$tmp"' EXIT
        truncate -s 3G "$tmp"
        mkfs.ext4 -q -F -m 0 -L userdata "$tmp"
        mv -n "$tmp" "$data"
        trap - EXIT
    fi
    # Replay the ext4 journal after interruption. Never reformat an existing image.
    e2fsck -p "$data" || {
        status=$?
        if (( status != 1 )); then echo "Check failed: $data (exit $status)" >&2; exit 1; fi
    }
    if [[ ! -f userdata-init || "$base/android/userdata-init.c" -nt userdata-init ]]; then
        ndk=${NDK:-$HOME/android-sdk/ndk/27.2.12479018}
        toolchain=$ndk/toolchains/llvm/prebuilt/linux-x86_64
        clang --target=aarch64-linux-android30 --sysroot="$toolchain/sysroot" \
            -L"$toolchain/lib/clang/18/lib/linux/aarch64" -static -Os -Wall -Wextra -Werror \
            "$base/android/userdata-init.c" -o userdata-init
    fi
    install_guest "$work/userdata-init" /uml-init
    init=/uml-init
    disk=("ubd1=$data")
    echo "Persistent /data: $data"
fi
viewer=()
limit=${BOOT_TIMEOUT:-480}
if [[ $version == 16 ]]; then limit=${BOOT_TIMEOUT:-660}; fi
fps=${UML_FPS:-10}
display=${UML_DISPLAY:-direct}
format=${UML_FORMAT:-shm}
case $mode in
    --viewer|--surface)
        viewer=("$mode")
        limit=${VIEWER_TIMEOUT:-1800}
        fps=${UML_FPS:-60}
        if [[ $mode == --surface ]]; then
            [[ $display == mirror ]] || display=direct
            format=shm
        fi
        ;;
esac
[[ $fps =~ ^[1-9][0-9]{0,2}$ ]] || { echo "Invalid UML_FPS" >&2; exit 2; }
[[ $display == direct || $display == mirror || $display == legacy ]] || { echo "Invalid UML_DISPLAY" >&2; exit 2; }
[[ $format == shm || $format == jpeg || $format == raw ]] || { echo "Invalid UML_FORMAT" >&2; exit 2; }
mirror=0
sdk=${ANDROID_JAR:-${ANDROID_HOME:-$HOME/android-sdk}/platforms/android-36/android.jar}
if (( ${#viewer[@]} )) && [[ $display != legacy ]]; then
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
if [[ $format != shm ]]; then display=mirror; fi
if (( mirror )) && [[ $display == direct ]]; then
    if [[ ! -f hwcomposer.so || "$base/android/hwcomposer_uml.c" -nt hwcomposer.so ]]; then
        toolchain=${NDK:-$HOME/android-sdk/ndk/27.2.12479018}/toolchains/llvm/prebuilt/linux-x86_64
        clang --target=aarch64-linux-android30 --sysroot="$toolchain/sysroot" \
            -L"$toolchain/lib/clang/18/lib/linux/aarch64" -shared -fPIC -O2 -fvisibility=hidden \
            -Wall -Wextra -Werror "$base/android/hwcomposer_uml.c" -llog -o hwcomposer.so
    fi
    chmod 644 hwcomposer.so
    install_guest "$work/hwcomposer.so" /vendor/lib64/hw/hwcomposer.uml.so
fi
grep -qx 'CONFIG_PAGE_SIZE_4KB=y' "$kernel/kernel.config" || {
    echo "Rebuild with bash build-kernel.sh for 4 KiB Android binaries." >&2
    exit 1
}

# The system disk is always disposable. Persistent /data is a separate device.
overlay=$(mktemp -d "$work/boot.XXXXXXXX")
mkdir "$overlay/share"
cleanup() {
    rm -f "$overlay/disk.cow" "$overlay/wake" "$overlay/share/"{frame.png,next.png,frame.jpg,frame.rgba,next.frame,raw,event,next,active,stats,stats.tmp,result,result.part}
    rm -rf "$overlay/share/install"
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
            if [[ $display == direct ]]; then shm=2; fi
            viewer+=(--shm)
            ;;
        raw) touch "$overlay/share/raw" ;;
    esac
fi
# UML hands work between processes constantly, so waking slow cores is costly.
# Skip the slowest cluster, unless that leaves too few cores for two vCPUs.
fast_cpus() {
    local cpu freq slowest='' list=() fast=()
    for cpu in /sys/devices/system/cpu/cpu[0-9]*; do
        freq=$(cat "$cpu/cpufreq/cpuinfo_max_freq" 2>/dev/null) || return 0
        list+=("${cpu##*cpu}:$freq")
        if [[ -z $slowest ]] || (( freq < slowest )); then slowest=$freq; fi
    done
    for cpu in "${list[@]}"; do
        if (( ${cpu#*:} > slowest )); then fast+=("${cpu%:*}"); fi
    done
    if (( ${#fast[@]} >= 4 )); then (IFS=,; echo "${fast[*]}"); fi
}
spin=${UML_SPIN_US:-100}
[[ $spin =~ ^[0-9]{1,6}$ ]] || { echo "Invalid UML_SPIN_US" >&2; exit 2; }
pin=()
keep=()
host_cpus=${UML_HOST_CPUS:-}
if [[ -z $host_cpus ]]; then
    host_cpus=$(fast_cpus)
    # Android may restrict a background Termux to the slow cores.
    if [[ -n $host_cpus ]] && ! taskset -c "$host_cpus" true 2>/dev/null; then host_cpus=; fi
fi
if [[ -n $host_cpus && $host_cpus != all ]]; then
    pin=(taskset -c "$host_cpus")
    keep=("--cpus=$host_cpus")
    echo "Host CPUs: $host_cpus"
fi
net=()
if [[ ${UML_NET:-1} == 1 ]]; then
    if [[ -x $base/build/passt/passt ]]; then
        net=("--passt=$base/build/passt/passt")
    else
        echo "No guest network. Run bash build-passt.sh to add it." >&2
    fi
fi
# UML holds this lock itself, so it shows a persistent guest that outlived its
# script and still needs its management socket to stop safely.
lock=$HOME/.local/share/uml-android/userdata.lock
if [[ $storage != --persistent && -e $lock ]] && ! flock -n "$lock" true; then
    echo "A persistent guest is still running" >&2
    exit 1
fi
# A stale PID file can make UML pick another name for its management socket.
rm -rf run
mkdir run
ulimit -c 0
if [[ -n ${UML_SOUND:-} ]]; then net+=("--sound=$UML_SOUND"); fi
graphics=(androidboot.redroid_gpu_mode=guest)
if (( gpu )); then
    graphics=(androidboot.redroid_gpu_mode=host androidboot.redroid_gpu_node=/dev/dri/renderD128)
    net+=("--gpu=$base/build/virgl")
    disk+=("virtio_uml.device=$work/run/gpu.sock:16")
fi
python3 -Bu "$base/android/monitor.py" "$overlay/share" "$limit" "$storage" "${checks[@]}" "${viewer[@]}" "${keep[@]}" "${net[@]}" -- \
    "${pin[@]}" "$kernel/libvmlinux.so" "${disk[@]}" \
    "mem=${UML_RAM_MB:-1024}M" "uml_reclaim=${UML_RECLAIM:-0}" "uml_lanes=${UML_LANES:-0}" "seccomp=${UML_SECCOMP:-auto}" "seccomp_spin=$spin" "ncpus=${UML_CPUS:-2}" umid=android \
    "uml_dir=$work/run" "hostfs=$overlay/share" \
    "stub_exe=$kernel/libuml-stub.so" "ubd0=$overlay/disk.cow,$work/root.img" \
    root=/dev/ubda rootfstype=ext4 rw con=null con0=null,fd:1 ssl=null \
    panic=1 printk.devkmsg=on ignore_loglevel "init=$init" -- qemu=1 androidboot.hardware=redroid \
    androidboot.use_memfd=1 "${graphics[@]}" \
    androidboot.redroid_width=480 androidboot.redroid_height=800 \
    androidboot.redroid_dpi=160 "androidboot.redroid_fps=$fps" \
    "androidboot.uml_bluetooth=$bluetooth" \
    "androidboot.uml_viewer=$(( ${#viewer[@]} > 0 ))" "androidboot.uml_mirror=$mirror" \
    "androidboot.uml_shm=$shm" "androidboot.uml_persistent=$persistent"
