#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"
base=$PWD
kernel=8897487c52233cd00cf2850008ca068892f1ae91
transport=6583cfc35e2d0ecbed860b41c407ddb110583ab7

mkdir -p build
if [[ ${1:-} == --check-patches ]]; then
    work=$(mktemp -d "$base/build/kernel.XXXXXXXX")
else
    source ./toolchain.sh
    export TOOLCHAIN=$toolchain
    if $phone; then export LD_PRELOAD="$PREFIX/lib/libtermux-exec.so"; fi
    work=$base/build/native
    mkdir -p "$work"
fi
cd "$work"
if [[ ${1:-} != --check-patches ]]; then
    exec 8>kernel-build.lock
    flock -n 8 || { echo "Another kernel build is using $work." >&2; exit 1; }
    if [[ -f .parallel-active ]]; then
        echo "Interrupted parallel probe build. Restore the patched sources before continuing." >&2
        exit 1
    fi
fi
if [[ ! -f .patched ]]; then
    mkdir -p linux haven
    curl -fsSL "https://codeload.github.com/abhishek-raj/uml-transport/tar.gz/$transport" |
        tar -xz --strip-components=1 -C haven
    if [[ ${1:-} == --check-patches ]]; then
        for path in arch/um/os-Linux/skas/process.c arch/um/os-Linux/main.c arch/um/drivers/vector_kern.c \
                    arch/arm64/um/Kconfig arch/um/drivers/Makefile arch/um/drivers/Kconfig arch/um/os-Linux/mem.c \
                    arch/arm64/um/shared/sysdep/faultinfo.h arch/arm64/um/shared/sysdep/mcontext.h \
                    arch/arm64/um/vdso/Makefile arch/arm64/um/vdso/vdso.lds.S arch/arm64/um/vdso/vma.c \
                    arch/um/include/shared/os.h arch/um/os-Linux/time.c kernel/locking/mutex.c \
                    mm/Makefile mm/shmem.c mm/memory.c arch/arm64/um/Makefile arch/arm64/net/bpf_jit_comp.c \
                    arch/um/include/shared/skas/skas.h arch/um/include/shared/skas/stub-data.h \
                    arch/um/kernel/skas/stub_exe.c arch/um/os-Linux/start_up.c \
                    arch/um/os-Linux/smp.c \
                    arch/arm64/um/asm/processor.h arch/arm64/um/signal.c \
                    arch/um/include/shared/skas/mm_id.h arch/um/kernel/skas/mmu.c arch/um/kernel/trap.c \
                    arch/um/include/asm/tlbflush.h arch/um/include/asm/pgtable.h arch/um/kernel/skas/process.c arch/um/include/asm/pgalloc.h arch/um/include/asm/mmu.h arch/um/include/asm/pgtable-4level.h \
                    arch/um/os-Linux/process.c arch/um/os-Linux/internal.h arch/um/kernel/skas/uaccess.c arch/um/kernel/tlb.c arch/um/kernel/time.c \
                    arch/um/kernel/smp.c arch/um/kernel/reboot.c arch/um/os-Linux/skas/mem.c; do
            curl -fsSL --create-dirs -o "linux/$path" \
                "https://raw.githubusercontent.com/abhishek-raj/linux-um-arm64/$kernel/$path"
        done
    else
        curl -fsSL "https://codeload.github.com/abhishek-raj/linux-um-arm64/tar.gz/$kernel" |
            tar -xz --strip-components=1 -C linux
    fi
    for name in stub-execve-fallback android-app-compat vector-napi-budget; do
        patch --batch --forward -d linux -p1 < "haven/$name.patch"
    done
    touch .patched
fi
if [[ ! -f .mmap-patched ]]; then
    patch --batch --forward -d linux -p1 < "$base/android/uml-mmap.patch"
    touch .mmap-patched
fi
if [[ ! -f .display-patched ]]; then
    patch --batch --forward -d linux -p1 < "$base/android/uml-display.patch"
    touch .display-patched
fi
if [[ ! -f .reclaim-patched ]]; then
    patch --batch --forward -F0 -d linux -p1 < "$base/android/uml-reclaim.patch"
    touch .reclaim-patched
fi
if [[ ! -f .cache-fault-patched ]]; then
    patch --batch --forward -d linux -p1 < "$base/android/uml-cache-fault.patch"
    touch .cache-fault-patched
fi
if [[ ! -f .clock-patched ]]; then
    patch --batch --forward -d linux -p1 < "$base/android/uml-clock.patch"
    touch .clock-patched
fi
if [[ ! -f .turnstile-patched ]]; then
    patch --batch --forward -d linux -p1 < "$base/android/uml-turnstile.patch"
    sha256sum < "$base/android/uml-turnstile.patch" > .turnstile-patched
elif ! sha256sum < "$base/android/uml-turnstile.patch" | cmp -s - .turnstile-patched; then
    echo "Cached turnstile patch differs. Rebuild with a fresh build/native directory." >&2
    exit 1
fi
# Android 16 libcutils checks ashmem ioctls on memfds before using them.
shim=https://android.googlesource.com/kernel/common/+/refs/tags/ASB-2026-02-02_17-6.18/mm
mkdir -p android-shim
(
    cd android-shim
    while read -r digest file; do
        if [[ ! -f $file ]] || ! echo "$digest  $file" | sha256sum -c --status; then
            curl -fsSL "$shim/$file?format=TEXT" | base64 -d > "$file.part"
            echo "$digest  $file.part" | sha256sum -c -
            mv "$file.part" "$file"
        fi
        install -C -m644 "$file" ../linux/mm/
    done < "$base/android/ashmem.sha256"
)
if [[ ! -f .ashmem-patched ]]; then
    patch --batch --forward -d linux -p1 < "$base/android/uml-ashmem.patch"
    touch .ashmem-patched
fi
if [[ ! -f .bpf-patched ]]; then
    patch --batch --forward -F0 -d linux -p1 < "$base/android/uml-bpf.patch"
    touch .bpf-patched
fi
if [[ ! -f .close-range-patched ]]; then
    patch --batch --forward -d linux -p1 < "$base/android/uml-close-range.patch"
    touch .close-range-patched
fi
if [[ ! -f .pac-patched ]]; then
    patch --batch --forward -d linux -p1 < "$base/android/uml-pac.patch"
    touch .pac-patched
fi
if [[ ! -f .nested-patched ]]; then
    patch --batch --forward -d linux -p1 < "$base/android/uml-nested.patch"
    touch .nested-patched
fi
if [[ ! -f .map-limit-patched ]]; then
    patch --batch --forward -d linux -p1 < "$base/android/uml-map-limit.patch"
    touch .map-limit-patched
fi
if [[ ! -f .smp-mm-patched ]]; then
    patch --batch --forward -F0 -d linux -p1 < "$base/android/uml-smp-mm.patch"
    sha256sum < "$base/android/uml-smp-mm.patch" > .smp-mm-patched
elif ! sha256sum < "$base/android/uml-smp-mm.patch" | cmp -s - .smp-mm-patched; then
    echo "Cached SMP memory patch differs. Rebuild with a fresh build/native directory." >&2
    exit 1
fi
python3 "$base/android/uml-bpf.py"
install -C -m644 "$base/android/uml_display.c" linux/arch/um/drivers/uml_display.c
install -C -m644 "$base/android/uml_reclaim.c" linux/arch/um/drivers/uml_reclaim.c
install -C -m644 "$base/android/uml_desktop.c" linux/arch/um/drivers/uml_desktop.c
install -C -m644 "$base/android/uml_sound.c" linux/arch/um/drivers/uml_sound.c
install -C -m644 "$base/android/uml_mailbox.h" linux/arch/um/drivers/uml_mailbox.h
if [[ ${1:-} == --check-patches ]]; then
    patch --dry-run --batch --forward -F0 -d linux -p1 < "$base/android/uml-parallel-probe.patch"
    exit 0
fi
if [[ ${1:-} == --parallel-probe ]]; then
    experiment=$base/android/uml-parallel-probe.patch
    patch --dry-run --batch --forward -F0 -d linux -p1 < "$experiment"
    touch .parallel-active
    patch --batch --forward -F0 -d linux -p1 < "$experiment"
    trap 'patch --batch -R -F0 -d linux -p1 < "$experiment" && rm -f .parallel-active' EXIT
fi
export TREE="$work/linux" O="$work/out" ART="$work/artifacts"
mkdir -p "$O" "$ART"
install -m755 "$base/target-clang.sh" "$work/target-clang"
# Programs that run during the build are for this machine, not for Android.
if $phone; then
    host=(HOSTCC=clang HOSTCXX=clang++
        HOSTCFLAGS="--target=aarch64-linux-android34 -I$base/host-include")
else
    host=(HOSTCC=/usr/bin/clang HOSTCXX=/usr/bin/clang++)
fi
kbuild=(make -C "$TREE" O="$O" ARCH=um SUBARCH=arm64 LLVM=1
    CC="$work/target-clang" "${host[@]}"
    -j"${JOBS:-3}")
if [[ ! -f "$O/.configured" || "$base/binder.config" -nt "$O/.configured" || "$base/network.config" -nt "$O/.configured" || "$base/gpu.config" -nt "$O/.configured" || .mmap-patched -nt "$O/.configured" || .bpf-patched -nt "$O/.configured" ]]; then
    "${kbuild[@]}" defconfig
    bash "$TREE/scripts/config" --file "$O/.config" -e STATIC_LINK -e UML_NET_VECTOR \
        -d DEBUG_INFO_DWARF_TOOLCHAIN_DEFAULT -e DEBUG_INFO_NONE
    bash "$TREE/scripts/kconfig/merge_config.sh" -m -O "$O" "$O/.config" \
        "$TREE/tools/um-arm64/config/docker.config" "$base/binder.config" "$base/network.config" "$base/gpu.config"
    "${kbuild[@]}" olddefconfig
    touch "$O/.configured"
fi
# The default "linux" alias uses a hard link, which Android disallows.
"${kbuild[@]}" vmlinux
cp "$O/vmlinux" "$ART/linux-bionic"
cp "$O/arch/um/kernel/skas/stub_exe" "$ART/stub_exe_bionic"
python3 haven/tools/um-arm64/harness/patch-glibc-seccomp.py "$ART/linux-bionic"
patch --batch -p1 -d haven -o "$work/check-syscalls.py" \
    < "$base/check-syscall-number.patch"
python3 "$work/check-syscalls.py" "$ART/linux-bionic"
while IFS= read -r setting; do
    grep -Fxq "$setting" "$O/.config" || { echo "Missing: $setting" >&2; exit 1; }
done < <(grep -hv '^# [^C]' "$base/binder.config" "$base/network.config" "$base/gpu.config")
if [[ ${1:-} == --parallel-probe ]]; then
    install -Dm755 "$ART/linux-bionic" "$base/build/parallel/libvmlinux.so"
    install -Dm755 "$ART/stub_exe_bionic" "$base/build/parallel/libuml-stub.so"
    exit 0
fi
if grep -aq 'uml_parallel_probe=' "$ART/linux-bionic"; then
    echo "Refusing to package an experimental parallel kernel." >&2
    exit 1
fi
install -Dm755 "$ART/linux-bionic" "$base/build/binder/libvmlinux.so"
install -Dm755 "$ART/stub_exe_bionic" "$base/build/binder/libuml-stub.so"
install -m644 "$O/.config" "$base/build/binder/kernel.config"
install -Dm644 linux/COPYING "$base/build/binder/licenses/COPYING-linux"
install -m644 linux/LICENSES/preferred/GPL-2.0 "$base/build/binder/licenses/GPL-2.0"
install -m644 linux/LICENSES/exceptions/Linux-syscall-note "$base/build/binder/licenses/"
