# UML Android

Build and boot a separate ARM64 Linux kernel inside Termux on an unrooted
Android phone. Boot ReDroid 12 in a local browser viewer, run a headless
boot test, or use a small static `/init` probe. None replaces the phone's kernel.

## Credits and source provenance

- **Linux and User-Mode Linux contributors**, and **Oleksii Zakharov
  ([@zalexdev](https://github.com/zalexdev)) and contributors** for the
  [ARM64 UML port](https://github.com/zalexdev/linux-um-arm64), Bionic
  build support, guest stub and Docker kernel configuration.
  [Pinned kernel source in our fork](https://github.com/abhishek-raj/linux-um-arm64/tree/8897487c52233cd00cf2850008ca068892f1ae91)
  (tag `uml-android-8897487c5223`).
- **[@GlassOnTin](https://github.com/GlassOnTin) and the Haven contributors**
  for [uml-transport](https://github.com/GlassOnTin/uml-transport): the
  `stub-execve-fallback`, `android-app-compat` and `vector-napi-budget`
  patches, Android build recipe, compatibility tools and the original
  `uml-guest-10` baseline binaries.
  [Pinned transport source in our fork](https://github.com/abhishek-raj/uml-transport/tree/6583cfc35e2d0ecbed860b41c407ddb110583ab7)
  (tag `uml-android-6583cfc35e2d`).
- **[ReDroid contributors](https://github.com/remote-android/redroid-doc)**
  for the [Android 12 ARM64-only container image](https://hub.docker.com/r/redroid/redroid)
  built on the Android Open Source Project. `android/fetch.py` pins the
  image layer by SHA-256. The image is downloaded separately, not included here.

This repository adds the on-phone Termux build integration, Bionic host
header fixes, Binder configuration, a correction to Haven's compatibility
checker, and the guest init, storage and timing probes. It does not contain
the upstream source trees or distribute compiled kernels.

The kernel and stub are GPL-2.0-only with the Linux syscall exception
([COPYING](https://github.com/abhishek-raj/linux-um-arm64/blob/8897487c52233cd00cf2850008ca068892f1ae91/COPYING)).
Haven's patches and the derived checker patch are subject to
[GPL version 2](https://github.com/abhishek-raj/uml-transport/blob/6583cfc35e2d0ecbed860b41c407ddb110583ab7/LICENSE).
The build fetches the pinned revisions from the forks, not moving upstream
branches. Keep the corresponding sources and license notices with any
redistributed kernel builds.

## Build on the phone

Tested on an ARM64 Galaxy S24 FE with Android 17 and Termux. This guest
requires a 4 KiB host page size (`getconf PAGE_SIZE` must print `4096`). Use internal
Termux storage with several GiB free. The host tools target Android API 34.
The compiler runs on ARM64; only the headers and static libraries from the
Linux NDK r27c package are used, not its x86 executables.

```sh
pkg install bash clang lld llvm make bison flex bc perl file python \
  patch curl tar gzip cpio coreutils termux-exec e2fsprogs util-linux
export NDK="$HOME/android-sdk/ndk/27.2.12479018"
bash build-kernel.sh
bash probe.sh
```

Set `JOBS` to change the default three build jobs. The build keeps its source
and object cache in `build/native/` and publishes `libvmlinux.so` and
`libuml-stub.so` in `build/binder/`. Both are executables. `bash build-kernel.sh
--check-patches` checks the upstream patches without compiling the kernel.

## Interactive Android home screen

```sh
UML_RAM_MB=768 bash boot-android.sh --viewer
```

This opens a loopback-only page on the same phone. If Android blocks the
browser launch, open the printed URL manually. Keep the per-session URL
private: it controls the guest. Set `UML_OPEN=0` to skip automatic opening.
Wait for the launcher before tapping or swiping. The controls below the
screen send Back, Home, Recents and Wake to **the guest only**.

The guest captures PNG frames on demand with `screencap` and uses `cmd input`
for gestures. The bridge uses a per-boot hostfs directory, not host ADB.
Software rendering and repeated screen captures can take several seconds per
update. Use Stop or Ctrl+C in Termux to end the session. Closing the tab
pauses frame requests but does not stop UML. The default viewer timeout is
30 minutes (`VIEWER_TIMEOUT` in seconds). All guest changes are discarded.

## Android boot test

After building the current kernel, run `bash boot-android.sh` in Termux
for the headless test.
The first run needs Python 3.11+ and Termux's `mkfs.ext4` with tar import.
It downloads a 578 MiB layer, verifies it, and creates a sparse 3 GiB
ext4 image with a guest-only init probe. Use `bash boot-android.sh --prepare`
to prepare the image without starting the guest.

The default is two virtual CPUs, 1 GiB guest RAM and software rendering
at 480x800. The kernel supports up to four CPUs (`UML_CPUS=4`); UML's
ptrace fallback uses one. ART JIT is disabled in the guest because Zygote
faulted during JIT cache maintenance. The kernel patch enables Linux's
generic top-down mmap randomization and the sysctls Android init expects.

The test waits up to `BOOT_TIMEOUT` seconds (default 480). The success
marker in `build/android/boot.log` is `uml-android: sys.boot_completed=1`.
The monitor then halts UML via its local management socket and discards
the writable overlay. This is not a graceful Android shutdown. No guest
changes persist. No network adapter, host ADB bridge or display is configured.
Boot completion does not verify that the UI renders correctly.

`probe.sh` defaults to the local build. Without it, the script downloads
Haven's checksum-pinned baseline from its original GitHub release, which
lacks Binder and is **expected to fail**. The baseline is optional and is
not needed to build or boot the custom kernel. Set `UML_DIR` to an absolute
path containing another matching kernel and stub to test those instead.

## What the probes establish

- `bash probe.sh`: boot with 128 MiB of guest RAM, mount BinderFS and query
  `BINDER_VERSION` on `binder`, `hwbinder` and `vndbinder`. Protocol 8 was
  observed on all three. This does not test Android framework startup or
  cross-process Binder transactions.
- `bash probe.sh --disk`: also requires `mkfs.ext4` (e2fsprogs). Writes to a
  disposable 32 MiB ext4 image, flushes it, remounts read-only and verifies
  the data. This tests a local file, not USB storage.
- `bash probe.sh --bench`: compare integer arithmetic and raw `getpid` calls
  in the same executable natively and under UML. CPU clock changes affect
  timings. These are not Android app performance measurements.

The last guest console log is in `build/boot.log`. Generated files stay
under `build/` and are excluded from Git.
