# UML Android

Run a second Android, or a Linux desktop, in an app on your phone. No root, no
unlocked bootloader and no changes to the phone.

The app starts its own Linux 7.2 kernel (User-Mode Linux) as an ordinary program.
On it runs **Android 12**, **Android 16** (experimental) or **Alpine Linux** with the
Phosh desktop (experimental), with sound, internet access and drawing on the phone's
GPU. [Install a release](#install-a-release), or build everything on the phone in
Termux.

![Android 16's home screen and apps, and Firefox on Alpine Linux](docs/guests.png)

**This is experimental.** It was developed on a Galaxy S24 FE. Keep nothing in a guest
that you can't lose.

See the [development roadmap](ROADMAP.md) for priorities, difficulty estimates and completion status.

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
- **[The passt authors](https://passt.top/passt)** for passt, which connects the
  guest to the internet without root (GPL-2.0-or-later). `build-passt.sh`
  pins its commit and applies Haven's patch. `passt-bionic.h` adapts it to
  Android's libc. The source is fetched from passt.top, not from a fork.
- **Google and the Android Common Kernel contributors** for the
  [memfd ashmem shim](https://android.googlesource.com/kernel/common/+/refs/tags/ASB-2026-02-02_17-6.18/mm/memfd-ashmem-shim.c)
  (GPL-2.0). `build-kernel.sh` checks the three source files against
  `android/ashmem.sha256` and limits the compatibility ioctls to guest memfds.
- **[ReDroid contributors](https://github.com/remote-android/redroid-doc)**
  for the [Android 12 ARM64-only container image](https://hub.docker.com/r/redroid/redroid)
  built on the Android Open Source Project. `android/fetch.py` pins the
  image layer by SHA-256. The image is downloaded separately, not included here.

This repository adds the on-phone Termux build integration, Bionic host
header fixes, Binder configuration, a correction to Haven's compatibility
checker, a UML shared display driver, and the guest init, storage and timing
probes. It does not contain the upstream source trees. Its
[releases](https://github.com/abhishek-raj/uml-android/releases) contain compiled
kernels and the app.

The kernel and stub are GPL-2.0-only with the Linux syscall exception
([COPYING](https://github.com/abhishek-raj/linux-um-arm64/blob/8897487c52233cd00cf2850008ca068892f1ae91/COPYING)).
Haven's patches and the derived checker patch are subject to
[GPL version 2](https://github.com/abhishek-raj/uml-transport/blob/6583cfc35e2d0ecbed860b41c407ddb110583ab7/LICENSE).
The build fetches the pinned revisions from the forks, not moving upstream
branches. Keep the corresponding sources and license notices with any
redistributed kernel builds.

## License

Copyright (C) 2026-2027 abhishek-raj. This repository is licensed under the
[GNU General Public License, version 2 only](LICENSE), like the Linux kernel.
`android/virgl.patch` is under virglrenderer's MIT license. Downloaded and bundled
components keep their own licenses. The app includes the texts.

## Install a release

Download `uml-android-VERSION.apk` from
[Releases](https://github.com/abhishek-raj/uml-android/releases) on an ARM64 phone
with Android 10 or newer and 4 KiB memory pages. Install new versions over the old
one: uninstalling erases the guests. See [Standalone app](#standalone-app).

## Make a release

Set `android:versionName` and raise `android:versionCode` in
`app/AndroidManifest.xml`, commit, then push a matching tag:

```sh
git tag v0.14
git push origin v0.14
```

`.github/workflows/release.yml` builds everything on GitHub, boots the kernel on an
ARM64 machine to run the guest checks, signs the app and publishes the release. Start
the workflow by hand on GitHub to build and test without publishing; its
`test-only.apk` has a throwaway signature and cannot update an installed app.

`sign-app.sh` uses the release key in `~/.android/release`. GitHub has a copy in the
`release` environment's secrets, which only `v*` tags can use. `lineage.bin` lets that
key update apps signed with the debug key used before 0.14. After that, builds signed
with a debug key cannot replace the app.

## Build on the phone

Tested on an ARM64 Galaxy S24 FE with Android 17 and Termux. Phones with kernels
older than 5.9 lack `close_range`; `android/uml-close-range.patch` works around
that. The app also works on a Galaxy S20 FE 5G with Android 13 and kernel 4.19.
This guest
requires a 4 KiB host page size (`getconf PAGE_SIZE` must print `4096`). Use internal
Termux storage with several GiB free. The host tools target Android API 34.
The compiler runs on ARM64; only the headers and static libraries from the
Linux NDK r27c package are used, not its x86 executables.

```sh
pkg install bash clang lld llvm make bison flex bc perl file python \
  git patch curl tar gzip cpio coreutils termux-exec e2fsprogs util-linux
export NDK="$HOME/android-sdk/ndk/27.2.12479018"
bash build-kernel.sh
bash build-passt.sh
bash probe.sh
```

Set `JOBS` to change the default three build jobs. The build keeps its source
and object cache in `build/native/` and publishes `libvmlinux.so` and
`libuml-stub.so` in `build/binder/`. Both are executables. `bash build-kernel.sh
--check-patches` checks the upstream patches without compiling the kernel.

On an x86_64 Linux PC, the same scripts use the NDK's own compiler. Set `NDK` to NDK
r27c, and install `clang` for the programs that run during the build.

## Persistent user data

On Android 12, `--surface` and `--viewer` share the same persistent `/data` by default.
Android 16 is always disposable and rejects `--persistent`.
Apps, settings, and internal user files live in
`~/.local/share/uml-android/userdata.img`, a private sparse ext4 image with
a 3 GiB capacity. It grows as data is written. It is outside `build/` and
is not part of the Git repository. Clearing Termux's app data removes it.
This is not an encrypted or isolated environment for sensitive data.

```sh
bash boot-android.sh --surface              # keep apps and settings
bash boot-android.sh --viewer --disposable  # isolated temporary session
bash boot-android.sh --persistent           # headless boot using saved data
```

Headless runs are disposable unless explicitly marked `--persistent`.
The system disk always uses a temporary overlay. Persistent boots attach
the second disk before Android init; a failed mount stops the boot instead
of silently using fresh data. This is a fresh boot, not a RAM snapshot.

Use **Stop** or Ctrl+C and wait for `/data remounted read-only` and the
launcher to exit before copying the image for a backup. The timeout uses
the same stop path. UML syncs and remounts the guest block filesystems
read-only before halting. This protects the filesystem but does not give
every Android app a graceful shutdown; save your work first. After a host
kill the launcher runs `e2fsck -p` to replay the journal and refuses to
reformat a damaged image. Keep enough free phone storage for disk growth.

## Standalone app

`bash build-app.sh` packages UML, passt and a small setup guest as
`build/app/uml-android.apk`, an 11 MB app that needs neither Termux nor root to
run. Build the kernel and passt first. It runs `build-virgl.sh`, which
builds virglrenderer 1.3.0 from pinned sources with `android/virgl.patch` and needs
`ninja` and a Python virtual environment with Meson; the licenses are in the app's
assets. It needs the tools listed above plus
`aapt2`, `d8`, `apksigner`, a JDK, `zip` and the `android-36` platform JAR.

- **Check this phone** boots a tiny guest inside the app for a few seconds.
- **Check graphics (experimental)** tests whether the phone's GPU can draw for a
  guest. It sends VirGL commands to
  [virglrenderer](https://gitlab.freedesktop.org/virgl/virglrenderer) in a
  separate process, checks the pixels, draws straight into an Android screen
  buffer, and times both at 1080x2340. The times leave out Mesa in the guest and
  the trip out of UML, so real apps are slower.
- **Version** selects Android 12 (default) or experimental Android 16 while
  stopped. Switching does not download anything. Each version retains its own
  system, `/data`, RAM and CPU settings. Existing Android 12 installs keep their
  original files and preferences.
- **Set up** downloads the selected ReDroid layer from Docker Hub, checks its
  hash and unpacks it. Android 12 needs 2,800 MiB free (578 MiB download);
  Android 16 needs 3,200 MiB free (700 MiB download) and defaults to 1.5 GiB RAM.
  For offline setup, place `layer.tar.gz` (12) or `layer-16.tar.gz` (16) in
  `/sdcard/Android/data/dev.rajab.umlapp/files/` with adb. The external copy
  is not removed after import.
- **Start** runs Android as a foreground service, so it continues while the app
  is minimized. **Stop** saves `/data` before halting.
- **Memory limit** sets the guest RAM ceiling. **Automatic** picks 1 to 3 GiB at
  each start. Its baseline is a quarter of total RAM or half of available memory,
  whichever is smaller, with a 1 GiB floor. With reclaim on and no low-memory
  warning, it can allow up to a third of RAM if available memory leaves at least
  768 MiB or Android's low-memory threshold plus 384 MiB, whichever is larger.
  The launcher samples the guest RAM file's allocated blocks and Linux's
  available memory every three seconds while visible. Backing is not total
  app memory and can include swapped pages. GPU buffers are separate.
- **Reclaim unused RAM** (on by default) lets the guest return free blocks of
  at least 64 KiB to Android. Linux isolates the blocks from its allocator
  before UML removes the backing from the RAM file. They can be allocated again
  without rebooting. The app also checks Android's available memory every ten
  seconds. Within 128 MiB of the low-memory threshold, it requests a guest
  cache trim. If Android reports low memory it can retry twice, at least 30
  seconds apart. It rearms above 384 MiB of headroom. The launcher shows the
  cumulative guest cache freed, not current host memory savings. **Trim guest
  cache** requests the same operation manually. The guest targets up to 16 MiB
  per request when it has enough inactive file cache, without requesting swap.
  Actual reclaimed blocks vary; reopening cached files can be slower.
  This does not change the boot-time ceiling. A busy guest can still use its
  full limit. Disable it to compare page-fault costs. Termux launches opt in
  with `UML_RECLAIM=1`.
- **Compressed swap** (Alpine only, off by default) creates a guest LZ4 zram
  swap device at startup. Its logical size is one quarter of the guest limit,
  capped at 512 MiB. It uses guest RAM as pages are compressed, not a swap file
  on the phone. It may prevent an out-of-memory kill for compressible workloads
  but costs CPU time and doesn't increase the guest RAM limit. The launcher
  shows logical swap usage, not the compressed size.
- **CPU cores** sets one to four virtual CPUs. The default is two. Threads of the
  same guest app still take turns, so more cores only help when several apps or
  services are busy.
- **Resolution** selects Alpine's monitor at the next boot, from 480x800 (default)
  to 1920x1080. Landscape modes request a landscape viewer. Larger modes use
  more RAM and graphics bandwidth. Android guests stay at 480x800.
  A physical keyboard sends key presses and releases to Alpine while the guest
  window has focus. Back and the phone's volume controls stay with Android.
  Mouse motion follows the scaled display, with left, right and middle buttons
  and horizontal and vertical scrolling. Losing focus releases held buttons.
  **Copy** transfers up to 2 KiB of plain UTF-8 text in the chosen direction
  between Android and Alpine's Wayland clipboard. Paste separately. Nothing is
  synchronized in the background. The first boot after updating needs internet
  to install `wl-clipboard` if it is missing.
- **CPU waiting** appears with two or more virtual CPUs. **Standard** keeps
  the original behavior. **Sleep** skips optimistic spinning when threads of
  one guest process contend for its UML userspace lock. This may save CPU time
  but can cost frames while scrolling. It does not suspend the guest, change
  other mutexes, or affect the separate `seccomp_spin` setting.
- **Graphics** is **Fast** by default, which draws on the CPU. **Compatible** is
  the older and slower screen path, for Android 12 only. **GPU (experimental)** draws on the phone's GPU, as described
  [below](#drawing-on-the-gpu-experimental). If the GPU can't start, Android draws
  on the CPU for that session and the app says so. If the GPU helper stops later,
  the app saves `/data` and stops Android.
- All graphics modes send touches and keys through a shared queue. A socket
  wakes the guest; it skips superseded drag positions without writing event files.
- **Reset** erases only the selected guest's data. **Remove** also deletes
  its system. Stop the guest before changing versions.

**Install an app from this phone…** appears while Android runs. It takes an APK, or an
`.apks`, `.apkm` or `.xapk` bundle of split APKs. The extra data files in some `.xapk`
bundles are not copied, and `.apks` files made directly by bundletool do not work. The included browser cannot download files.

The app keeps its own copy of everything in private storage and does not share
data with guests started from Termux. Uninstalling it deletes both guests. Run
one Android guest at a time: each can use 1 GiB of RAM or more.

Android 12 and newer allow 32 child processes across all apps and kill the oldest
ones beyond that. A guest uses 50 to 75, and its network helper is the oldest. The app
mentions this once before starting. Not every phone enforces the limit. To turn it off:

- **Android 14 and newer:** turn on **Disable child process restrictions** in
  Developer options. Turning Developer options off undoes that.
- **Android 12L and 13:** in Developer options, open **Feature flags** and turn off
  `settings_enable_monitor_phantom_procs`, if the phone shows it. Otherwise use adb,
  which also works on newer versions:
  `adb shell settings put global settings_enable_monitor_phantom_procs false`
- **Android 12.0:** `adb shell "device_config set_sync_disabled_for_tests persistent;
  device_config put activity_manager max_phantom_processes 2147483647"`

For tests, adb can control the last selected version without the screen. The first start also runs
setup, including the download, without asking:

```sh
adb shell am start-foreground-service -n dev.rajab.umlapp/.GuestService
adb shell am startservice -n dev.rajab.umlapp/.GuestService -a stop
adb logcat -s UmlGuest
```

## How frames reach the screen

The standalone app uses three shared frame buffers. UML draws into one, the
app holds one for display (including after a surface is recreated), and the
middle slot holds the newest submission. An `eventfd` wakes the renderer when
a frame becomes available. If the app falls behind, newer frames replace
unread ones instead of queuing them. This costs about 3 MiB extra per guest.
The Termux viewers still use the single-frame request protocol.

ReDroid's display driver never combines the guest's layers, such as an app and
its status bar. `android/hwcomposer_uml.c` wraps that driver, copies or blends
simple full-width layers itself and writes each frame to `/dev/uml-display`.
Android's software OpenGL still draws the rest, such as scaling animations.

Previously the screen was mirrored, so Android drew every frame with OpenGL.
Switching between that and the new path within one boot, on a throttled phone,
gave 15.6 and 25.9 screen updates a second while scrolling Settings. On Android 12,
if the wrapper can't start, the guest mirrors the screen. `UML_DISPLAY=mirror`
selects that too. Android 16 requires the direct driver.

## How sound reaches the phone

The app plays the guest's sound as media, so the phone's volume keys and
headphones apply. `android/audio_uml.c` wraps ReDroid's own driver, which only
pretends to play, and writes the same 44.1 kHz stereo samples to
`/dev/uml-audio`. The kernel passes them to the app through a pipe holding 93 ms.
Android waits while the pipe is full, so the phone's clock sets the pace. If nobody
reads the pipe, Android keeps time by itself.

Sound arrives roughly a fifth of a second late. Android is told about the delay so
that video players can allow for it, but games will notice it. There is no
microphone, and the guest does not pause other apps' music.

The Termux viewers are silent. To check the sound there, record it as raw 44.1 kHz
stereo 16-bit samples:

```sh
UML_SOUND=sound.pcm bash boot-android.sh --viewer
```

The recording has silence where the phone would have run out of sound. On a Galaxy
S24 FE, test tones played on Android 12 and 16 had no gaps, even while scrolling.
With two guests running at once, one test crackled.

## Native Android screen

UML Display is a small companion APK, not a standalone VM. Termux boots the
guest. The app shows its screen without a browser and forwards live touches,
long presses and the navigation buttons only to the guest. The screen stays
awake while the connected app is visible.

```sh
# In Termux, with the Android SDK and kernel built as above:
bash build-surface.sh
adb install -r build/surface/uml-display.apk
UML_RAM_MB=768 bash boot-android.sh --surface
```

Install the APK once (and after changing the companion). Without ADB, use
`termux-open build/surface/uml-display.apk` and follow Android's installer.
The build needs `aapt2`, `apksigner`, `zip`, `javac`, `d8` and the SDK jar.
The launcher opens UML Display with a new per-boot session. Starting the app
alone does not start a guest. Wait for **Live**; the first boot can take
several minutes. Use **Stop** or Ctrl+C in Termux to end the session.

`--surface` requires the RAM-backed UML display driver and uses a persistent
loopback connection instead of HTTP. The host app only connects to 127.0.0.1.
Termux sends one raw RGBA frame at a time from the display mailbox. Android
scales the 480x800 surface. No frame files, image codec or WebView are used.
Switching away pauses requests, not the VM; the same 30-minute viewer limit
applies. The guest still renders in software.

## Browser viewer

```sh
UML_RAM_MB=768 bash boot-android.sh --viewer
```

This opens a loopback-only page on the same phone. If Android blocks the
browser launch, open the printed URL manually. Keep the per-session URL
private: it controls the guest. Set `UML_OPEN=0` to skip automatic opening.
Wait for the launcher before tapping or swiping. The controls below the
screen send Back, Home, Recents and Wake to **the guest only**.

The default viewer builds `android/GuestDisplay.java` with `javac`, `d8` and
`$ANDROID_HOME/platforms/android-36/android.jar` (override with `ANDROID_JAR`).
The helper runs inside ReDroid, not on the phone's Android framework. In the
file formats, or with `UML_DISPLAY=mirror`, it
mirrors the guest's 480x800 display into an ImageReader, skips unchanged
pixels and publishes the latest requested frame. A separate input thread
handles gestures. The browser waits for new frames instead of downloading
the same image repeatedly. The bridge uses per-boot hostfs, not host ADB.

The default `UML_FORMAT=shm` uses an anonymous RAM-backed display buffer.
Rebuild the UML kernel with `bash build-kernel.sh` if upgrading from a
file-based viewer. The host creates a per-boot `memfd`, passes it to UML,
and maps it in the viewer. A guest-only `/dev/uml-display` driver accepts
one complete 480x800 RGBA frame at a time. The browser gets an immutable
snapshot over loopback HTTP. This avoids frame files, not all memory copies.

In this mode UML also backs guest RAM with a separate anonymous `memfd`
instead of its usual temporary file. The Android image, disposable disk
overlay, logs, and small input and benchmark commands still use storage.
This is not a guarantee of zero physical writes or of any particular flash
lifespan. The viewer fails rather than silently saving frames to disk if
the shared transport cannot start.

For compatibility, explicitly opt into a file-backed transport:

```sh
UML_FORMAT=jpeg UML_RAM_MB=768 bash boot-android.sh --viewer
```

`UML_FORMAT=raw` writes 1,536,000 bytes per changed frame through hostfs.
JPEG writes smaller files. In file modes only, missing tools or a helper
exit trigger the PNG `screencap` fallback with `cmd input`. Set
`UML_DISPLAY=legacy` to force that path. All modes use software
rendering; busy guest apps can still stall. This is not GPU acceleration.

Use Stop or Ctrl+C in Termux to end the session. Closing the tab
pauses frame requests but does not stop UML. The default viewer timeout is
30 minutes (`VIEWER_TIMEOUT` in seconds).

## Measuring display throughput

The viewer requests 60 Hz by default. `UML_FPS` changes the requested rate;
the headless test still defaults to 10 Hz. The guest reports SurfaceFlinger's
refresh period in nanoseconds. A 16,666,666 ns period does **not** imply 60
distinct frames per second. Capture uses ImageReader notifications and the
browser requests the next frame as soon as the previous request finishes.

The benchmark only measures the mirrored path. Start a disposable viewer from the project directory without
opening the browser. Keep the local URL in the ignored `build/` directory.

```sh
UML_DISPLAY=mirror UML_OPEN=0 UML_RAM_MB=768 bash boot-android.sh --viewer --disposable >build/viewer.log 2>&1
```

In a second Termux session, wait for `uml-display: mirror ready` in
`build/android/boot.log`, then run:

```sh
python3 android/benchmark.py <build/viewer.log
```

The benchmark draws a moving bar on a guest Surface in 15-second runs.
For a quick development check, `python3 android/benchmark.py --quick <build/viewer.log`
samples just the current transport for three seconds. Use a guest built with the
updated viewer. `bash probe.sh --gpu --quick` keeps the guest pixel checks but
shortens GPU timing loops. Omit `--quick` for comparisons between commits.
Shared mode measures mirror only, then shared delivery twice. File mode
measures mirror only, JPEG, raw, raw, JPEG to compare formats in reverse order.
To shorten or reorder it, pass modes as arguments, e.g.
`python3 android/benchmark.py mirror shm <build/viewer.log`.
The original viewer format is restored afterwards. Buffer submissions can be
dropped before composition; HTTP receipt does not measure browser decoding
or physical screen presentation. Keep other viewer clients closed and stop
the guest after the test.

## Android boot test

After building the current kernel, run `bash boot-android.sh` in Termux
for the headless test.
The first run needs Python 3.11+ and Termux's `mkfs.ext4` with tar import.
It downloads a 578 MiB layer, verifies it, and creates a sparse 3 GiB
ext4 image with a guest-only init probe. Use `bash boot-android.sh --prepare`
to prepare the image without starting the guest.

### Drawing on the GPU (experimental)

`bash boot-android.sh --gpu --viewer` runs Android 12, or 16 with `--android16`,
using ReDroid's Mesa driver on a virtual GPU, which `android/gpu_device.c` runs on
the phone's real one. In the app, choose **Graphics: GPU (experimental)**. It is off
by default.

On Android 12, scrolling Settings on the S24 FE for 20 seconds, twice in each of three alternating
pairs of fresh boots, gave 25 to 40 screen updates a second with the GPU and 2 to 19
without it. The phone was warm and Android was still busy after booting, so expect a
smaller gap once it settles.

- OpenGL ES only. Vulkan still runs on the CPU.
- Each finished frame is copied back from the GPU, which is affordable at 480x800
  but would not be at the phone's full resolution.
- If the GPU helper stops, the guest stops with it.
- YouTube in Android 12's WebView browser drew and played correctly with 1.5 GB of
  guest memory. With 1 GB Android ran out of memory and the page did not load fully.
- Tested on Samsung's Xclipse 940 only, from Termux. Android 16 drew its home
  screen, app drawer and quick settings correctly in five boots in a row, but its
  speed was not compared.

For experimental **Android 16** on Termux, rebuild the kernel, then choose one:

```sh
bash boot-android.sh --android16              # headless service check
bash boot-android.sh --android16 --viewer     # local browser
bash boot-android.sh --android16 --surface    # UML Display companion
```

This uses the pinned ReDroid 16 64-only
ARM64 layer (700 MiB) and a separate sparse 4 GiB disk in `build/android-16/`
(about 1.6 GiB allocated after unpacking). Allow extra space for the temporary
overlay. Termux never attaches Android 12's data to Android 16. Termux's
Android 16 changes are discarded at shutdown; the standalone app keeps them.

The test waits for SDK 36 to finish booting, checks netd, its pinned allowlist
filter and SurfaceFlinger, and checks the Ethernet address when networking is
enabled. Headless boots stop there (`BOOT_TIMEOUT` defaults to 660 seconds).
Interactive boots keep running, use 1.5 GiB RAM by default, and require the
shared-memory direct display. Android 16 uses `InputManagerGlobal` because the
guest helper runs outside an application. Wait for the launcher and
`uml-display: direct input ready` in `build/android-16/boot.log` before interacting.
The screen may stay blank for several minutes during a cold boot. The guest
allows longer service startup timeouts, which can also delay detection of hangs.

The default is two virtual CPUs, 1 GiB guest RAM and software rendering
at 480x800. The kernel supports up to four CPUs (`UML_CPUS=4`); UML's
ptrace fallback uses one. ART JIT needs `android/uml-cache-fault.patch`:
without it, UML treats cache maintenance on read/execute code as a write
and kills Zygote. `bash probe.sh --jit` checks this. Rebuild older kernels
before booting. The guest also selects the 64-bit `dex2oat`, because this
image lacks the 32-bit one Android uses by default. The first boot of a
fresh `/data` can take longer while Android compiles system components.
`android/uml-mmap.patch` enables Linux's generic top-down
mmap randomization and the sysctls Android init expects.

Android 16's networking loader needs native eBPF programs. `android/uml-bpf.py`
adapts the pinned Linux `arch/arm64/net/bpf_jit_comp.c` for an ordinary
ARM64 process: userspace addresses, portable atomics and kernel helper calls
instead of privileged CPU registers. It uses UML's instruction-cache flush.
Classic BPF stays interpreted. Trampolines, exception fixups, private stacks
and arenas are not supported by this backend. The kernel keeps the interpreter
available and lets the guest enable JIT compilation via its sysctl.

UML runs on every host core except the slowest cluster when at least four
faster cores remain. In rotated launches within the same boot on the
development phone, this was faster and used less CPU than all cores. Set
`UML_HOST_CPUS` to a list such as `4-9`, or `all` to let Android choose.
Android clears this choice whenever switching apps moves Termux to another
CPU group, so the monitor restores it within about a second.
Using only two cores was slower.

Each side of a guest system call waits actively for up to 100 microseconds
before it sleeps. Set `UML_SPIN_US` to change this, or to `0` to always sleep.
It has no effect under UML's ptrace fallback.

With two or more virtual CPUs, UML does not tell a process running on another
CPU that its memory mappings changed. The process can use an old mapping until
it next enters the kernel, normally within 10 ms. No resulting fault has been
seen, but `UML_CPUS=1` avoids the possibility at a cost in speed.

## Guest internet

After `build-passt.sh`, guests have internet access as an Ethernet network at
`10.0.2.15`, using IPv4 and Termux's DNS servers. Set `UML_NET=0` for an
offline guest. The kernel needs the options in `network.config`, so rebuild
older kernels. Nothing can connect in to the guest, and it cannot reach
services that listen only on the phone's `localhost`. It **can** reach other
devices on your local network, and phone services that listen on all
interfaces, such as Termux's `sshd`. The image includes a basic browser, WebView Browser
Tester. Its Chromium version is old, so avoid sensitive logins.

## Host tuning

Bluetooth is off by default: ReDroid only has a simulated controller, and
its Bluetooth app crash-loops here. Set `UML_BLUETOOTH=1` to enable it.
Neither setting can reach the phone's Bluetooth hardware.

The test waits up to `BOOT_TIMEOUT` seconds (default 480). The success
marker in `build/android/boot.log` is `uml-android: sys.boot_completed=1`.
The monitor then halts UML via its local management socket and discards
the system overlay. Only `--persistent` retains headless `/data`.
No host ADB bridge or display is configured.
Boot completion does not verify that the UI renders correctly.

`probe.sh` defaults to the local build. Without it, the script downloads
Haven's checksum-pinned baseline from its original GitHub release, which
lacks Binder and is **expected to fail**. The baseline is optional and is
not needed to build or boot the custom kernel. Set `UML_DIR` to an absolute
path containing another matching kernel and stub to test those instead.

## What the probes establish

- `bash probe.sh --threads`: compares one worker with two processes and
  two threads pinned to separate guest CPUs. It checks the results, TLS and
  repeated replacement of a shared virtual address. It then revokes, discards,
  forks and remaps memory while sibling threads use it. Timing is a quick sample,
  not a guaranteed speedup.
- `bash probe.sh --threads --parallel`: the same with `uml_lanes=1`, a kernel option
  that lets threads of one program run at the same time. It is off by default, and
  the app doesn't offer it yet. Each multithreaded process gets one lane per guest
  CPU, created on first use. A lane has its own host process, register state and
  signal stack, and maps the same guest physical pages. The check includes 8,192
  atomic handoffs between two threads, also after fork and exec. If a lane can't be
  created, threads share the first one, which can fail it. `UML_LANES=1` turns the
  option on for the other probes and for `boot-android.sh`. Busy threads gain. What it
  does to Android's speed is not known yet.
- `python3 -B android/bench_threads.py [CPUS] [--swap]`: times `pigz`, `xz`, `7z`
  and `zstd` in a RAM-only Alpine guest with and without lanes and checks their
  output. `--swap` runs with lanes first. Downloads about
  7 MB once. One run is a quick sample.
- `UML_SECCOMP=off bash probe.sh --threads`: the same checks in ptrace mode, which
  has a single guest CPU, so throughput is not compared.
- `bash probe.sh --stub-loss [--parallel]`: kills the host process of 30 busy
  guest programs, one after the other. Each loss may only end that program.
- `bash probe.sh`: boot with 128 MiB of guest RAM, mount BinderFS and query
  `BINDER_VERSION` on `binder`, `hwbinder` and `vndbinder`. Protocol 8 was
  observed on all three. This does not test Android framework startup or
  cross-process Binder transactions.
- `bash probe.sh --disk`: also requires `mkfs.ext4` (e2fsprogs). Writes to a
  disposable 64 MiB ext4 image, flushes it, remounts read-only and verifies
  the data. This tests a local file, not USB storage.
- `bash probe.sh --root-disk /path/to/directory`: creates a disposable 32 MiB
  image there, passes its open descriptor to UML and boots `/init` directly
  from the ext4 image, without an initramfs. Use an existing writable directory
  visible to Termux, never a disk device. A pass on `/sdcard` tests emulated
  storage only, not an attached USB drive or a file picker provider.
- `bash probe.sh --shm`: boots the small guest with anonymous RAM, checks
  that partial writes and premature overwrites fail, and verifies every byte
  of the shared frame in the host without starting Android. Also checks input
  queue wraparound, move coalescing and waking a blocked guest reader.
- `bash probe.sh --jit`: writes code as ART's JIT does, flushes and runs it
  through a read/execute mapping, and checks that real writes still fault.
- `bash probe.sh --ashmem`: checks Android's size, name and protection ioctls
  on a guest memfd, including refusal to restore write access.
- `bash probe.sh --uffd`: checks the user-mode-only userfaultfd interface used
  by Android 16 ART. Populates one page and checks that a missing page signals
  `SIGBUS` in a guest child process.
- `bash probe.sh --bpf`: enables the guest JIT, checks a socket filter's
  native code length, runs it and verifies the CPU helper's result.
- `bash probe.sh --events`: checks the app's frame notifications, idle waits,
  latest-frame delivery and preservation of the displayed buffer.
- `bash probe.sh --keyboard`: checks evdev keys, mouse position, scrolling,
  modifier and button release on cancellation, and 1280x720 touch bounds.
- `bash probe.sh --clock`: checks that clock reads stay in the guest process,
  agree with system calls while other processes read them, and stay correct
  after setting the time and after idling.
- `uml_desktop` on the kernel command line shows the app's screen, touches and sound as an
  ordinary DRM monitor, touchscreen and ALSA sound card. Alpine Linux with Phosh and Firefox ran on
  them unmodified. The app offers this as Alpine Linux. `linux/init.sh` starts it.
  With `uml_desktop=gpu`, virtio-gpu brings the monitor instead, and `gpu_device` copies each
  finished picture to the app's screen. The app uses this for Alpine with **Graphics: GPU**.
  Alpine also offers **Graphics: Shared GPU buffers**. The GPU helper and screen share
  three Android hardware buffers, using the same latest-frame mailbox as CPU frames.
  A GPU blit copies the scanout texture into a slot and a second blit presents it
  to the window. Both sides wait for GPU completion before recycling slots. This
  avoids CPU readback on compatible frames, not all GPU copies. Unsupported frames
  and devices fall back to the shared CPU framebuffer. The graphics check measures
  the first blit, not end-to-end display latency.
  With Alpine running in this mode, close the viewer and choose **Check H.264
  encoder** on the launcher. It sends a guest frame straight to a hardware
  encoder surface, reports the codec and keyframe size, and discards the result.
  It does not capture the phone screen, save a recording or open a network port.
  **Start local H.264 stream** instead serves the guest's video (no audio or
  remote input) to one player at a time. Open the displayed URL in a player
  that supports raw H.264, such as `ffplay -fflags nobuffer -flags low_delay
  -f h264 'URL'`. It binds only to `127.0.0.1`; on another device, forward
  that same port through an authenticated SSH connection to the phone first.
  The URL grants access; keep it private. Opening the guest screen, stopping the
  stream or shutting down the guest invalidates it. Each new stream gets a new URL.
  **Start browser viewer with input** creates a separate, interactive session.
  Open its URL in a browser with WebCodecs H.264 decoding on localhost (or over
  the same SSH tunnel). Click the canvas to focus it for physical keyboard
  input. Touch, mouse buttons and wheel events control the Linux desktop.
  Anyone with that URL and local access can view and control the guest. Use
  video-only mode when you don't want to allow input. Both modes send a
  periodic refresh instead of continually encoding an unchanged desktop.
  The newest viewer replaces the previous one, so reloading the page reconnects.
  An animated page in Firefox showed 16-59 frames per second this way on a Galaxy S24 FE, and
  4-14 on the CPU.
- `bash probe.sh --maps`: uses more pages than the host allows mappings per process
  (65,530), as a large web page does, and checks their contents.
- `bash probe.sh --nested`: runs a second UML inside the first and repeats the
  Binder check in it. Further options go to the inner one, such as `--bench`.
  A system call in the inner guest took about 0.4 ms, a thousand times longer than
  in the outer one, so this is an experiment and not a way to run Android. Long
  checks such as `--clock` can run out of time. It works on phones, which have 39-bit
  addresses, but the inner guest hangs on a host with 48-bit ones.
- `bash probe.sh --zram`: swaps stamped pages into a small guest-only zram
  device, checks compression and verifies the page contents on swap-in.
- `bash probe.sh --reclaim`: measures allocated blocks in the host's UML RAM
  memfd as the guest fills, frees and refills a working set. Checks live pages
  on both sides and zero-fill on reuse. This isn't total app RSS.
- `bash probe.sh --memory`: stamps 6,000 pages of memory and of an ext4 file,
  then checks each one through copy-on-write, odd-sized unmaps, moves and
  reloads. It also truncates a shared file while another process writes to it.
  Prints how many page faults that took. Set `UML_CPUS=2` to test both CPUs.
- `bash probe.sh --gpu`: gives the small guest a virtual GPU and draws on the
  phone's real one. `android/gpu_device.c` is the host side: it receives
  virtio-gpu commands over vhost-user, reads them straight from guest memory and
  runs them through virglrenderer. The guest checks the picture's pixels and
  prints the time for an empty round trip, a busy 1080x2340 frame and copying a
  frame back. On the S24 FE a frame took 7.5 ms, against 6.7 ms for the same
  drawing without a guest.
- `android/oldhost.c`: runs a command as an older phone would, with every
  system call added after Linux 4.19 missing. `--trap` makes `close_range` raise
  `SIGSYS` instead. It does not imitate other old-kernel differences:

  ```sh
  clang -O2 -o build/oldhost android/oldhost.c
  build/oldhost bash probe.sh --jit
  build/oldhost bash boot-android.sh --disposable
  ```
- `bash probe.sh --bench`: compare integer arithmetic, raw `getpid` calls,
  page faults, pipe round trips and process creation
  in the same executable natively and under UML. CPU clock changes affect
  timings. These are not Android app performance measurements.

The last guest console log is in `build/boot.log`. Generated files stay
under `build/` and are excluded from Git.
