# UML Android

Build and boot a separate ARM64 Linux kernel inside Termux on an unrooted
Android phone. This is a feasibility test for running an Android guest, **not
a bootable Android ROM or an APK**. It boots a small static `/init`, probes
the guest, then powers it off. It does not replace the phone's kernel.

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

Tested on an ARM64 Galaxy S24 FE with Android 17 and Termux. Use internal
Termux storage with several GiB free. The host tools target Android API 34.
The compiler runs on ARM64; only the headers and static libraries from the
Linux NDK r27c package are used, not its x86 executables.

```sh
pkg install bash clang lld llvm make bison flex bc perl file python \
  patch curl tar gzip cpio coreutils termux-exec
export NDK="$HOME/android-sdk/ndk/27.2.12479018"
bash build-kernel.sh
bash probe.sh
```

Set `JOBS` to change the default three build jobs. The build keeps its source
and object cache in `build/native/` and publishes `libvmlinux.so` and
`libuml-stub.so` in `build/binder/`. Both are executables. `bash build-kernel.sh
--check-patches` checks the upstream patches without compiling the kernel.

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
