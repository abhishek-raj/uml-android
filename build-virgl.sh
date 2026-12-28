#!/usr/bin/env bash
# Build virglrenderer for Android, and the guest's virtual GPU that uses it.
set -euo pipefail
cd "$(dirname "$0")"
export PATH="$PREFIX/bin"
base=$PWD
out=$base/build/virgl
toolchain=${NDK:-$HOME/android-sdk/ndk/27.2.12479018}/toolchains/llvm/prebuilt/linux-x86_64
runtime=$toolchain/lib/clang/18/lib/linux/aarch64
mkdir -p "$out/licenses"
stamp=$(cat build-virgl.sh android/virgl.patch | sha256sum)
fetch() {
    if ! echo "$2  $out/$1" | sha256sum -c --status 2>/dev/null; then
        curl -fsSL --max-time 180 -o "$out/$1.part" "$3"
        echo "$2  $out/$1.part" | sha256sum -c -
        mv "$out/$1.part" "$out/$1"
    fi
}
if [[ $(cat "$out/.stamp" 2>/dev/null) != "$stamp" ]]; then
    fetch virglrenderer.tar.gz 065bc56e89e6f631f96101cd62eba0748e48eb888b434edc86e89d05395e76f3 \
        https://gitlab.freedesktop.org/virgl/virglrenderer/-/archive/1.3.0/virglrenderer-1.3.0.tar.gz
    fetch libepoxy.tar.gz a7ced37f4102b745ac86d6a70a9da399cc139ff168ba6b8002b4d8d43c900c15 \
        https://github.com/anholt/libepoxy/archive/refs/tags/1.5.10.tar.gz
    if [[ ! -x $out/tools/bin/meson ]]; then
        python3 -m venv "$out/tools"
        "$out/tools/bin/pip" install -q meson==1.13.1 PyYAML==6.0.5
    fi
    rm -rf "$out/src"
    mkdir -p "$out/src/subprojects/libepoxy"
    tar -xzf "$out/virglrenderer.tar.gz" --strip-components=1 -C "$out/src"
    tar -xzf "$out/libepoxy.tar.gz" --strip-components=1 -C "$out/src/subprojects/libepoxy"
    patch --batch --forward -d "$out/src" -p1 < android/virgl.patch
    cat > "$out/android.cross" <<EOF
[binaries]
c = ['clang', '--target=aarch64-linux-android29', '--sysroot=$toolchain/sysroot',
     '--start-no-unused-arguments', '-L$runtime', '--end-no-unused-arguments']
ar = 'llvm-ar'
strip = 'llvm-strip'
pkg-config = 'false'
[host_machine]
system = 'android'
cpu_family = 'aarch64'
cpu = 'aarch64'
endian = 'little'
EOF
    (
        # Some build scripts start with #!/usr/bin/env.
        export PATH="$out/tools/bin:$PATH" LD_PRELOAD="$PREFIX/lib/libtermux-exec.so"
        # One rejected drawing command must not end an app's graphics.
        meson setup "$out/src/build" "$out/src" --cross-file "$out/android.cross" \
            -Dplatforms=egl -Dbuildtype=release -Dcheck-gl-errors=false \
            -Dc_link_args=-Wl,-z,max-page-size=16384
        ninja -C "$out/src/build" -j"${JOBS:-2}" src/libvirglrenderer.so
    )
    llvm-strip --strip-unneeded -o "$out/libvirglrenderer.so" "$out/src/build/src/libvirglrenderer.so"
    install -m644 "$out/src/src/virglrenderer.h" "$out/src/build/src/virgl-version.h" "$out/"
    install -m644 "$out/src/COPYING" "$out/licenses/COPYING-virglrenderer"
    install -m644 "$out/src/subprojects/libepoxy/COPYING" "$out/licenses/COPYING-libepoxy"
    rm -rf "$out/src"
    echo "$stamp" > "$out/.stamp"
fi
if [[ ! -x $out/gpu_device || android/gpu_device.c -nt $out/gpu_device ||
      android/virgl.h -nt $out/gpu_device || $out/.stamp -nt $out/gpu_device ]]; then
    clang --target=aarch64-linux-android29 --sysroot="$toolchain/sysroot" -L"$runtime" \
        -fPIE -pie -O2 -Wall -Wextra -Werror -Wl,-z,max-page-size=16384 \
        -I"$out" android/gpu_device.c -o "$out/gpu_device"
fi
echo "$out/gpu_device"
