#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"
if [[ ${1:-} == --root-disk ]]; then
    target=$(realpath "${2:?Pass a writable test directory}")
fi
work="$PWD/build"
[[ ${UML_SPIN_US:-100} =~ ^[0-9]{1,6}$ ]] || { echo "Invalid UML_SPIN_US" >&2; exit 2; }
mkdir -p "$work"/{root/dev,share,run}
cd "$work"
fetch() {
    if [[ ! -e $1 ]]; then
        curl -fLsS --max-time 180 -o "$1.part" \
            "https://github.com/GlassOnTin/uml-transport/releases/download/uml-guest-10/$1"
        echo "$2  $1.part" | sha256sum -c -
        mv "$1.part" "$1"
    fi
    echo "$2  $1" | sha256sum -c -
    chmod 700 "$1"
}
if [[ ${1:-} == --threads || ${1:-} == --stub-loss ]] && [[ ${2:-} == --parallel ]]; then
    UML_DIR=$work/parallel
    [[ -x $UML_DIR/libvmlinux.so ]] || { echo "Run bash build-kernel.sh --parallel-probe first." >&2; exit 1; }
fi
if [[ -z ${UML_DIR:-} && -x $work/binder/libvmlinux.so ]]; then
    UML_DIR=$work/binder
fi
if [[ -z ${UML_DIR:-} ]]; then
    fetch libvmlinux.so 246d84a1401438b14766f5a70f1f11b67f8e9eb29d8cabff4922c6c7c774ab6c
    fetch libuml-stub.so 83f51f7c45133daa135b595562b09c5e2829f1d0f1e00b7fce2a7695370781fc
    UML_DIR=$work
fi
ndk=${NDK:-$HOME/android-sdk/ndk/27.2.12479018}
toolchain=$ndk/toolchains/llvm/prebuilt/linux-x86_64
clang --target=aarch64-linux-android30 --sysroot="$toolchain/sysroot" \
    -L"$toolchain/lib/clang/18/lib/linux/aarch64" \
    -static -Os -Wall -Wextra -Werror ../init.c ../android/gpu_guest.c -o root/init
(cd root && printf 'dev\ninit\n' | cpio -o -H newc --owner=0:0) > init.cpio
disk=()
args=()
initrd=$work/init.cpio
memory=128M
limit=${UML_LIMIT:-45}
launcher=()
if [[ ${1:-} == --root-disk ]]; then
    export UML_RAM_MEMFD=1
    launcher=(python3 -B ../android/probe_root_disk.py "$target")
fi
if [[ ${1:-} == --reclaim ]]; then export UML_RECLAIM=1; fi
if [[ ${UML_RECLAIM:-0} == 1 ]]; then
    export UML_RAM_MEMFD=1
fi
if [[ ${1:-} == --shm || ${1:-} == --events || ${1:-} == --keyboard ]]; then
    args=(-- "$1")
    launcher=(python3 -B ../android/probe_display.py)
fi
if [[ ${1:-} == --gpu ]]; then
    bash ../build-virgl.sh
    export UML_RAM_MEMFD=1
    socket=$work/run/gpu.sock
    rm -f "$socket"
    virgl/gpu_device "$work/virgl/libvirglrenderer.so" "$socket" > gpu.log 2>&1 &
    helper=$!
    trap 'kill "$helper" 2>/dev/null || true' EXIT
    for _ in {1..100}; do [[ -S $socket ]] && break; sleep .05; done
    disk=("virtio_uml.device=$socket:16")
    args=(-- --gpu)
    if [[ ${2:-} == --quick ]]; then args+=(--quick); fi
fi
if [[ ${1:-} == --nested ]]; then
    args=(-- "$@")
    memory=400M
    initrd=$(mktemp -d "$work/nested.XXXXXXXX")
    nested=$initrd
    trap 'rm -rf "$nested"' EXIT
    mkdir "$initrd/dev"
    cp root/init init.cpio "$initrd/"
    cp "$UML_DIR/libvmlinux.so" "$initrd/vmlinux"
    cp "$UML_DIR/libuml-stub.so" "$initrd/stub"
    (cd "$initrd" && printf '%s\n' dev init init.cpio vmlinux stub |
        cpio -o -H newc --owner=0:0) > "$initrd/all.cpio"
    initrd+=/all.cpio
fi
if [[ ${1:-} == --reclaim ]]; then
    memory=160M
    args=(-- --reclaim)
    launcher=(python3 -B ../android/probe_reclaim.py)
fi
if [[ ${1:-} == --stub-loss ]]; then
    UML_CPUS=${UML_CPUS:-2}
    args=(-- "$1")
    launcher=(python3 -B ../android/probe_stub_loss.py)
    if [[ ${2:-} == --parallel ]]; then
        disk=(uml_parallel_probe=1)
        export UML_RAM_MEMFD=1
    fi
fi
if [[ ${1:-} == --maps ]]; then limit=150; fi # slow without seccomp
case ${1:-} in
    --threads)
        UML_CPUS=${UML_CPUS:-2}
        args=(-- "$1")
        if [[ ${2:-} == --parallel ]]; then
            disk=(uml_parallel_probe=1)
            args+=(--parallel)
            export UML_RAM_MEMFD=1
        fi ;;
    --jit|--clock|--ashmem|--bpf|--uffd|--maps|--zram) args=(-- "$1") ;;
esac
if [[ ${1:-} == --bench ]]; then
    echo "Native Termux:"
    ./root/init --bench
    echo "UML:"
    args=(-- --bench)
fi
if [[ ${1:-} == --disk || ${1:-} == --memory ]]; then
    args=(-- "$1")
    image=$(mktemp "$work/test-disk.XXXXXXXX")
    trap 'rm -f "$image"' EXIT
    truncate -s 64M "$image"
    mkfs.ext4 -q -F "$image"
    disk=("ubd0=$image")
fi
timeout -k 3 "$limit" "${launcher[@]}" "$UML_DIR/libvmlinux.so" "mem=$memory" "uml_dir=$work/run" \
    "uml_reclaim=${UML_RECLAIM:-0}" \
    "seccomp=${UML_SECCOMP:-auto}" "seccomp_spin=${UML_SPIN_US:-100}" "ncpus=${UML_CPUS:-1}" \
    "hostfs=$work/share" "stub_exe=$UML_DIR/libuml-stub.so" \
    "initrd=$initrd" "${disk[@]}" rdinit=/init con=null con0=null,fd:1 \
    ssl=null panic=1 "${args[@]}" 2>&1 | tee boot.log
grep -q 'probe: Binder PASS' boot.log
if [[ ${1:-} == --threads ]]; then
    grep -q 'probe: threads PASS' boot.log
    if [[ ${2:-} == --parallel ]]; then grep -q 'parallel probe: two execution lanes ready' boot.log; fi
fi
if [[ ${1:-} == --stub-loss ]]; then grep -q 'probe: stub loss PASS' boot.log; fi
if [[ ${1:-} == --root-disk ]]; then grep -q 'Mounted root (ext4 filesystem)' boot.log; fi
if [[ ${1:-} == --shm ]]; then
    grep -q 'probe: display PASS' boot.log
    grep -q 'probe: input PASS' boot.log
fi
if [[ ${1:-} == --events ]]; then grep -q 'probe: events PASS' boot.log; fi
if [[ ${1:-} == --keyboard ]]; then grep -q 'probe: keyboard PASS' boot.log; fi
if [[ ${1:-} == --jit ]]; then grep -q 'probe: JIT PASS' boot.log; fi
if [[ ${1:-} == --ashmem ]]; then grep -q 'probe: ashmem PASS' boot.log; fi
if [[ ${1:-} == --bpf ]]; then grep -q 'probe: BPF PASS' boot.log; fi
if [[ ${1:-} == --uffd ]]; then grep -q 'probe: userfaultfd PASS' boot.log; fi
if [[ ${1:-} == --clock ]]; then grep -q 'probe: clock PASS' boot.log; fi
if [[ ${1:-} == --memory ]]; then grep -q 'probe: memory PASS' boot.log; fi
if [[ ${1:-} == --reclaim ]]; then grep -q 'probe: reclaim PASS' boot.log; fi
if [[ ${1:-} == --zram ]]; then grep -q 'probe: zram PASS' boot.log; fi
if [[ ${1:-} == --disk ]]; then grep -q 'probe: ext4 PASS' boot.log; fi
if [[ ${1:-} == --gpu ]]; then
    # Without a connection the helper never exits, so look at the guest first.
    grep -q 'probe: gpu PASS' boot.log || { cat gpu.log; exit 1; }
    wait "$helper" || { cat gpu.log; exit 1; }
fi
if [[ ${1:-} == --nested ]]; then
    # Both guests report here, and the inner one exits with 0 even if a check fails.
    grep -q 'probe: nested PASS' boot.log
    [[ $(grep -c 'probe: Binder PASS' boot.log) == 2 ]]
    ! grep -qE 'probe: .*(FAIL|failed)' boot.log || exit 1
fi
if [[ ${1:-} == --maps ]]; then grep -q 'probe: maps PASS' boot.log; fi
