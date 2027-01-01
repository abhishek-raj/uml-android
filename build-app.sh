#!/usr/bin/env bash
# Package UML and its helpers as one app that does not need Termux to run.
set -euo pipefail
cd "$(dirname "$0")"
source ./toolchain.sh
sdk=${ANDROID_JAR:-${ANDROID_HOME:-$HOME/android-sdk}/platforms/android-36/android.jar}
ndk=$toolchain
out=$PWD/build/app
rm -rf "$out"/{classes,dex,apk,guest}
mkdir -p "$out"/{classes,dex,guest,setup} "$out"/apk/{assets/guest,lib/arm64-v8a} "$out"/check/dev
lib=$out/apk/lib/arm64-v8a
if grep -aq 'uml_parallel_probe=' build/binder/libvmlinux.so; then
    echo "The experimental parallel probe is not an app kernel." >&2
    exit 1
fi

for option in USERFAULTFD BPF_JIT PAGE_REPORTING ZRAM ZRAM_BACKEND_LZ4; do
    grep -qx "CONFIG_${option}=y" build/binder/kernel.config || {
        echo "Rebuild the UML kernel with bash build-kernel.sh for Android 16 ($option)." >&2
        exit 1
    }
done
if ! grep -aq 'uml-reclaim: pressure trim' build/binder/libvmlinux.so; then
    echo "Rebuild the UML kernel with bash build-kernel.sh for free page reporting." >&2
    exit 1
fi
if ! grep -aq 'uml_ready_fd=' build/binder/libvmlinux.so; then
    echo "Rebuild the UML kernel with bash build-kernel.sh for event-driven display." >&2
    exit 1
fi
if ! grep -aq 'mutex.turnstile_spin' build/binder/libvmlinux.so; then
    echo "Rebuild the UML kernel with bash build-kernel.sh for CPU waiting options." >&2
    exit 1
fi
if ! grep -aq 'Checking close_range' build/binder/libvmlinux.so; then
    echo "Rebuild the UML kernel with bash build-kernel.sh for phones with older kernels." >&2
    exit 1
fi
if ! grep -qx CONFIG_DRM_VIRTIO_GPU=y build/binder/kernel.config; then
    echo "Rebuild the UML kernel with bash build-kernel.sh for GPU graphics." >&2
    exit 1
fi
if ! grep -aq 'uml_size=' build/binder/libvmlinux.so; then
    echo "Rebuild the UML kernel with bash build-kernel.sh for selectable resolutions." >&2
    exit 1
fi
if ! grep -aq 'UML mouse' build/binder/libvmlinux.so; then
    echo "Rebuild the UML kernel with bash build-kernel.sh for Alpine mouse input." >&2
    exit 1
fi
if ! grep -aq 'uml_audio_fd=' build/binder/libvmlinux.so; then
    echo "Rebuild the UML kernel with bash build-kernel.sh for sound." >&2
    exit 1
fi
install -m755 build/binder/libvmlinux.so build/binder/libuml-stub.so "$lib/"
install -m755 build/passt/passt "$lib/libpasst.so"
clang --target=aarch64-linux-android29 --sysroot="$ndk/sysroot" \
    -L"$ndk/lib/clang/18/lib/linux/aarch64" -shared -fPIC -O2 -Wall -Wextra -Werror \
    -Wl,-z,max-page-size=16384 app/native.c -landroid -llog -lEGL -lGLESv3 -lnativewindow -o "$lib/libumlapp.so"
bash build-virgl.sh
install -m755 build/virgl/libvirglrenderer.so "$lib/"
install -m755 build/virgl/gpu_device "$lib/libuml-gpu-device.so"
mkdir -p "$out/apk/assets/licenses"
install -m644 build/{virgl,binder,passt}/licenses/* "$out/apk/assets/licenses/"
clang --target=aarch64-linux-android29 --sysroot="$ndk/sysroot" \
    -L"$ndk/lib/clang/18/lib/linux/aarch64" -fPIE -pie -O2 -Wall -Wextra -Werror \
    -Wl,-z,max-page-size=16384 -Ibuild/virgl app/gpu.c -lEGL -lGLESv3 -lnativewindow \
    -o "$lib/libuml-gpu.so"
clang --target=aarch64-linux-android30 --sysroot="$ndk/sysroot" \
    -L"$ndk/lib/clang/18/lib/linux/aarch64" -static -Os -Wall -Wextra -Werror \
    init.c android/gpu_guest.c -o "$out/check/init"
(cd "$out/check" && printf 'dev\ninit\n' | cpio --quiet -o -H newc --owner=0:0) > "$out/apk/assets/check.cpio"

clang --target=aarch64-linux-android30 --sysroot="$ndk/sysroot" \
    -L"$ndk/lib/clang/18/lib/linux/aarch64" -static -O2 -Wall -Wextra -Werror \
    app/setup.c -lz -o "$out/setup/init"
(cd "$out/setup" && echo init | cpio --quiet -o -H newc --owner=0:0) > "$out/apk/assets/setup.cpio"
truncate -s 3G "$out/empty.img"
mkfs.ext4 -q -F -m 0 "$out/empty.img"
python3 app/sparse.py "$out/empty.img" "$out/apk/assets/empty.bin"
rm "$out/empty.img"

guest=$out/apk/assets/guest
cp app/alpine.html "$out/apk/assets/alpine.html"
clang --target=aarch64-linux-android30 --sysroot="$ndk/sysroot" \
    -L"$ndk/lib/clang/18/lib/linux/aarch64" -static -Os -Wall -Wextra -Werror \
    android/userdata-init.c -o "$guest/uml-init"
clang --target=aarch64-linux-android30 --sysroot="$ndk/sysroot" \
    -L"$ndk/lib/clang/18/lib/linux/aarch64" -shared -fPIC -O2 -fvisibility=hidden \
    -Wall -Wextra -Werror android/hwcomposer_uml.c -llog -o "$guest/uml-hwcomposer.so"
clang --target=aarch64-linux-android30 --sysroot="$ndk/sysroot" \
    -L"$ndk/lib/clang/18/lib/linux/aarch64" -shared -fPIC -O2 -fvisibility=hidden \
    -Wall -Wextra -Werror android/audio_uml.c -llog -o "$guest/uml-audio.so"
cp android/display.sh "$guest/uml-display.sh"
cp android/install.sh "$guest/uml-install.sh"
cp linux/init.sh "$guest/uml-alpine.sh"
cp android/boot-probe.rc "$guest/uml-boot-probe.rc"
echo '<permissions><unavailable-feature name="android.hardware.bluetooth"/></permissions>' \
    > "$guest/uml-bluetooth.xml"
javac -Xlint:-options --release 11 -classpath "$sdk" -d "$out/guest" android/GuestDisplay.java
d8 --min-api 31 --lib "$sdk" --output "$guest/uml-display.jar" "$out"/guest/*.class
# The app reinstalls these files into an existing system disk when they change.
(cd "$guest" && cat uml-* | sha256sum | cut -c1-16) > "$out/version"
mv "$out/version" "$guest/version"

aapt2 link -I "$sdk" --manifest app/AndroidManifest.xml -A "$out/apk/assets" -o "$out/unsigned.apk"
javac -Xlint:-options --release 11 -classpath "$sdk" -d "$out/classes" app/src/*.java
d8 --min-api 29 --lib "$sdk" --output "$out/dex" "$out"/classes/dev/rajab/umlapp/*.class
(cd "$out/dex" && zip -q ../unsigned.apk classes.dex)
(cd "$out/apk" && zip -qr ../unsigned.apk lib)
bash sign-app.sh "$out/unsigned.apk" "$out/uml-android.apk"
