# UML Android roadmap

Keep the IDs stable when changing priorities. Check **Done** (`[x]`) only when
the named feature works end to end. For partial progress, add a note below
the table with the relevant ID, commit and remaining work. See the
[README](README.md) for setup, supported devices and verification commands.

- **Priority:** P0 = immediate, P1 = high, P2 = medium, P3 = research.
- **Difficulty:** 1/10 = straightforward, 5/10 = substantial engineering,
  10/10 = research-level work. Estimates are not guarantees of feasibility.
- **Done:** `[ ]` = open or partially implemented; `[x]` = complete.

## How we work on it

- Update this file with every feature commit: **Done**, or a progress note.
- Use quick checks while developing: stop as soon as one short run shows which is
  faster, and don't average. Repeat runs only to catch rare failures. Exact gains
  are measured at the end by building specific commits (#24), without other load
  on the phone.
- A new test must also be seen to fail, on the old code or a deliberately broken
  build, before its pass counts.
- Review every change before its commit, and keep commits separate.
- Don't edit `build-kernel.sh` or the cached sources while a build is running.

## Known kernel bugs

Found on 1 January 2027. They affect the kernel in APKs built before
`android/uml-smp-mm.patch`, which fixes them. "Before" and "after" are results of
the same test on the old and the fixed kernel, added up over the versions of the
patch. A `[~]` fix is in the code, but no test has shown the bug.

| Fixed | Bug | Before | After |
|:---:|---|---|---|
| [x] | `mremap()` over a region that is alone in its 1 GiB leaves the old, freed pages accessible. One thread is enough | 2,555 of 2,555 pages | 0 |
| [x] | Kernel panic when a system call writes to memory that another thread discards | 1 of 2 runs | 0 of 13 |
| [x] | The guest freezes when the host kills a stub while its mappings change | 2 of 2 runs | 0 of 540 kills |
| [x] | A bus error ends the program's stub instead of raising `SIGBUS`, and the guest panics if that was `init` | Every run | Delivered |
| [x] | A thread can still write through its old mapping after `fork()`; the same gap could corrupt pages being swapped out | 1 of 50 rounds, once | 0 of 650 |
| [~] | Discarded pages can stay mapped after their page table was freed, or when `munmap()` and another flush overlap | Found in review only | Not reproduced |
| [x] | `SIGBUS` reports the address of an earlier page fault | Found in review only | Correct address |
| [x] | The kernel's changes to futex words are not atomic: updates from another CPU get lost, and a failed exchange can count as done, which leaves a priority-inheritance lock waiting | 3 of 3 runs | 0 of 9 runs |
| [x] | In ptrace mode, the guest panics when a program loses its stub | 3 of 3 runs | 0 of 90 kills |
| [~] | In ptrace mode, a stub that dies while its mappings change can leave memory locks held | Found in review only | 0 of 90 kills |
| [~] | A failed stub start leaves a freed entry in the list of address spaces | Found in review only | Not tested |

Still open:

- Android ends guests that exceed its child process limit (`Trimming phantom
  processes` in logcat), seen while Android 16 booted. Turn on "Disable child
  process restrictions" before using a guest.
- Commit `d642800` can't build the parallel kernel. Use `141388d` or later for it.
  From 0.24 on, it is part of the normal kernel, as `uml_lanes=1`.

## Proposed milestones

| Milestone | Focus | Primary outcome |
|---|---|---|
| 0.24 | Kernel memory and stability fixes, Alpine input, clipboard and streaming | Released state of the work so far |
| 0.25 | Programs that use several cores | A multicore setting, tested with the desktops and Android |
| 0.26 | External storage and disk management | Keep guest disks off internal storage |
| 0.27 | Headless Linux and terminal | Offer a practical alternative to PRoot |
| 0.28 | Performance and resource management | Improve sustained everyday performance |
| 0.29 | Remote desktop and iPad | Use Android as a portable Linux workstation |
| 0.30 | Hardware and seamless integration | Bring guest apps and devices closer to the Android desktop |

The three longer-term engineering priorities are external disks (#1),
same-process multicore execution (#12) and Vulkan acceleration (#62).

## Immediate priorities

| ID | Done | Priority | Feature | Difficulty | Benefit |
|---:|:---:|:---:|---|:---:|---|
| 1 | [ ] | P0 | External SSD guest disk support | 5/10 | Store and run guests on a physical external drive |
| 2 | [ ] | P0 | Android file picker integration for disk images | 4/10 | Access USB drives through the Storage Access Framework |
| 3 | [ ] | P0 | Guest export, import and migration | 4/10 | Move environments between devices |
| 4 | [ ] | P0 | Headless Linux mode | 4/10 | Run a persistent guest without desktop overhead |
| 5 | [ ] | P0 | Integrated terminal emulator | 5/10 | Provide a Termux-like shell experience |
| 6 | [ ] | P0 | Termux CLI integration | 4/10 | Install, launch and manage guests from a shell |
| 7 | [ ] | P0 | Live memory ballooning | 7/10 | Adjust usable guest RAM while running |
| 8 | [ ] | P0 | Storage usage and disk management | 3/10 | Identify and reclaim unused space |
| 9 | [ ] | P0 | Guest disk expansion | 5/10 | Increase storage without reinstalling |
| 10 | [ ] | P0 | Crash recovery and filesystem checking | 6/10 | Protect persistent guest data |

**Progress:** #1: `1378b22` booted an ext4 image on Android's `noexec`
emulated storage using an inherited descriptor. Physical USB storage and
file picker providers remain unverified. #4: a headless boot probe exists,
not a general-purpose headless distribution. #7: free-page reporting and
pressure trims return memory within a fixed boot-time ceiling, not a live
balloon that adjusts usable capacity.

## Performance and efficiency

| ID | Done | Priority | Feature | Difficulty | Benefit |
|---:|:---:|:---:|---|:---:|---|
| 11 | [ ] | P1 | Complete asynchronous GPU fence synchronization | 8/10 | Reduce blocking GPU waits |
| 12 | [ ] | P1 | Same-process multicore execution | 10/10 | Accelerate browsers, compilers and threaded apps |
| 13 | [ ] | P1 | Adaptive CPU scheduling | 6/10 | Make better use of Exynos performance cores |
| 14 | [ ] | P1 | Dynamic vCPU adjustment | 8/10 | Scale processing capacity on demand |
| 15 | [ ] | P1 | Background guest throttling | 4/10 | Reduce heat and battery use when minimized |
| 16 | [ ] | P1 | Guest pause and resume without shutdown | 6/10 | Preserve running apps while idle |
| 17 | [ ] | P1 | Adaptive refresh rate | 5/10 | Avoid unnecessary rendering |
| 18 | [ ] | P1 | Shared-buffer rendering for ReDroid | 8/10 | Extend Alpine graphics improvements to Android guests |
| 19 | [ ] | P1 | Guest page-fault optimization | 9/10 | Reduce application startup time |
| 20 | [ ] | P1 | Filesystem I/O batching | 7/10 | Speed up compilation and package installation |
| 21 | [ ] | P1 | Adaptive zram sizing | 6/10 | Adjust compressed swap capacity under pressure |
| 22 | [ ] | P1 | CPU, RAM, FPS and latency dashboard | 4/10 | Identify bottlenecks during normal use |
| 23 | [ ] | P1 | Thermal-aware performance profiles | 5/10 | Sustain performance without overheating |
| 24 | [ ] | P1 | Reproducible commit-to-commit benchmarks | 4/10 | Quantify gains and regressions between revisions |

**Progress:** #11: `0b6fabc` defers consumer fence waits; producer waits remain.
#12: `4761233` adds a baseline; the kernel option `uml_lanes=1` runs one lane
per guest CPU for a multithreaded process. It is off by default and has no app
setting yet. Android 16 boots with it and passes its service checks. The boot
times say nothing about speed: 110 and 168 s with it, 66 and 178 s without, on a
phone that got hot and ran out of battery. Compare again on a cool, charged
phone. The invalidation in `2f8e66f` did not work, and its test could not fail;
both are replaced. The current version passed 8 four-CPU stress runs with its
threads on all four CPUs; the stress runs of earlier versions kept the six
mapping threads on one CPU and prove less. `android/bench_threads.py` runs real
programs on both kernels. In quick runs on a warm phone, with each kernel at its
best number of threads, the parallel kernel was 0.7x to 2.8x as fast; `pigz`
gained in every run, `zstd` lost in two of four. Entering guest code no longer
makes extra host calls when nothing is pending. Every lane has its own copy of
the mappings and drops pages that another lane maps for the first time, and
everything after 64 ranges. Next: lanes that are threads of one host process and
share its mappings, for 0.25. Also open: whether programs with one thread get
slower, why a stub once died by itself (not seen again), persistent disks,
desktop and Android apps, and an app setting. #17: `6abe431` reduces idle stream
refreshes. #21: `3bb41b3` sizes Alpine zram at startup only. #22: `8a01688` and
`83fc13b` show live RAM and trim counters. #24: `5ae3d16` adds quick development
checks; use full runs for final comparisons.

## Desktop usability and integration

| ID | Done | Priority | Feature | Difficulty | Benefit |
|---:|:---:|:---:|---|:---:|---|
| 25 | [ ] | P1 | Live resolution resizing | 7/10 | Resize without rebooting |
| 26 | [ ] | P1 | Automatic guest orientation changes | 6/10 | Follow physical device rotation |
| 27 | [ ] | P1 | Native Android keyboard integration | 5/10 | Support Gboard, SwiftKey and Unicode input |
| 28 | [ ] | P1 | Multitouch gestures | 6/10 | Enable pinch, zoom and multi-finger interaction |
| 29 | [ ] | P1 | Trackpad mode | 4/10 | Provide precise desktop pointer control |
| 30 | [ ] | P1 | Bidirectional file sharing | 5/10 | Exchange files between Android and Linux |
| 31 | [ ] | P1 | Larger clipboard transfers | 4/10 | Remove the current 2 KiB text limit |
| 32 | [ ] | P1 | Image clipboard support | 5/10 | Copy screenshots and artwork |
| 33 | [ ] | P1 | Drag and drop between Android and Linux | 6/10 | Move files between apps |
| 34 | [ ] | P1 | Host-to-guest localhost forwarding | 5/10 | Open guest development servers on Android |
| 35 | [ ] | P1 | Guest-to-host localhost forwarding | 5/10 | Access Termux services from Linux |
| 36 | [ ] | P1 | IPv6 networking | 5/10 | Improve network compatibility |
| 37 | [ ] | P1 | Android notification integration | 5/10 | Display guest notifications on the phone |
| 38 | [ ] | P1 | Samsung DeX optimization | 5/10 | Improve desktop use on external monitors |
| 39 | [ ] | P1 | External monitor selection | 5/10 | Choose an independent guest display |
| 40 | [ ] | P1 | Improved Material-style UI and guest management | 4/10 | Simplify guest setup, navigation and management |

**Progress:** #25-26: `b619f35` provides boot-time sizing and a landscape
viewer, not live guest rotation. #27: `4a67cae` handles physical keyboard
events. #31: `f9cbce4` transfers plain text on demand. #40: `edf9516`
redesigned the launcher; broader guest management is still open.

## Remote desktop and iPad integration

| ID | Done | Priority | Feature | Difficulty | Benefit |
|---:|:---:|:---:|---|:---:|---|
| 41 | [ ] | P1 | Actual iPad browser compatibility testing | 4/10 | Validate the viewer on the target iPad |
| 42 | [ ] | P1 | Remote audio streaming | 6/10 | Play guest audio on the viewing device |
| 43 | [ ] | P1 | Low-latency WebRTC transport | 8/10 | Improve interactive streaming |
| 44 | [ ] | P1 | Secure device pairing and QR connection | 6/10 | Simplify authenticated connections |
| 45 | [ ] | P1 | Adaptive streaming bitrate | 6/10 | Handle changing Wi-Fi conditions |
| 46 | [ ] | P1 | H.265 hardware encoding | 5/10 | Reduce bandwidth on compatible devices |
| 47 | [ ] | P1 | Native Swift viewer for iPad | 7/10 | Improve playback and input integration |
| 48 | [ ] | P1 | Apple Pencil pressure and tilt forwarding | 7/10 | Support drawing applications in Linux |
| 49 | [ ] | P1 | iPad resolution negotiation | 5/10 | Match the iPad's 2160x1620 display |
| 50 | [ ] | P1 | Remote clipboard synchronization | 5/10 | Exchange clipboard contents across devices |
| 51 | [ ] | P1 | Remote file transfer | 5/10 | Move projects between iPad and Samsung |
| 52 | [ ] | P1 | Simultaneous local and remote viewing | 7/10 | Use both displays without disconnecting |

**Progress:** #41: `b6321a5` and `a8e237d` added browser video and input.
The transport was exercised on Android, not in an actual iPad browser.
#52: the local viewer currently stops the remote stream.

## Hardware virtualization

| ID | Done | Priority | Feature | Difficulty | Benefit |
|---:|:---:|:---:|---|:---:|---|
| 53 | [ ] | P2 | USB serial passthrough | 6/10 | Support Arduino and embedded development |
| 54 | [ ] | P2 | USB mass-storage passthrough | 7/10 | Allow Linux to manage attached drives directly |
| 55 | [ ] | P2 | Generic USB device passthrough | 9/10 | Use standard Linux USB drivers |
| 56 | [ ] | P2 | USB webcam and HDMI capture support | 9/10 | Receive live video input |
| 57 | [ ] | P2 | Android camera to virtual V4L2 | 7/10 | Support Linux conferencing applications |
| 58 | [ ] | P2 | Virtual ALSA microphone | 5/10 | Enable voice input and conferencing |
| 59 | [ ] | P2 | Lower-latency audio playback | 6/10 | Improve gaming and multimedia |
| 60 | [ ] | P2 | Hardware video decoding | 8/10 | Improve video playback efficiency |
| 61 | [ ] | P2 | Hardware video encoding exposed to the guest | 8/10 | Support OBS and screen recording inside Linux |
| 62 | [ ] | P2 | Vulkan through Mesa Venus | 9/10 | Support modern GPU applications |
| 63 | [ ] | P2 | Xclipse-specific graphics integration | 9/10 | Improve Samsung GPU utilization |
| 64 | [ ] | P2 | Accelerometer and gyroscope forwarding | 5/10 | Support sensor-aware apps |
| 65 | [ ] | P2 | GPS forwarding | 4/10 | Enable location-aware apps |
| 66 | [ ] | P2 | Battery and charging information | 3/10 | Show native guest power indicators |
| 67 | [ ] | P2 | Bluetooth service bridging | 8/10 | Connect supported Bluetooth peripherals |
| 68 | [ ] | P2 | Game controller forwarding | 5/10 | Support gaming input |

**Progress:** #54 differs from #1: passing through a whole device is not
the same as opening one image file. #61: the host can encode a guest screen,
but guest applications do not have an encoder API yet.

## Linux distributions and development

| ID | Done | Priority | Feature | Difficulty | Benefit |
|---:|:---:|:---:|---|:---:|---|
| 69 | [ ] | P2 | Debian support | 5/10 | Broad package compatibility |
| 70 | [ ] | P2 | Ubuntu support | 5/10 | Familiar development environment |
| 71 | [ ] | P2 | Arch Linux ARM support | 5/10 | Rolling-release packages |
| 72 | [ ] | P2 | Fedora support | 6/10 | Modern development stack |
| 73 | [ ] | P2 | Custom root filesystem import | 6/10 | Run user-provided distributions |
| 74 | [ ] | P2 | OCI image support | 6/10 | Reuse container images |
| 75 | [ ] | P2 | Full systemd compatibility | 7/10 | Run standard Linux services |
| 76 | [ ] | P2 | Docker and Podman integration | 6/10 | Develop and run containers |
| 77 | [ ] | P2 | Docker Compose support | 5/10 | Run multi-service environments |
| 78 | [ ] | P2 | SSH server integration | 4/10 | Enable remote development |
| 79 | [ ] | P2 | VS Code and code-server profiles | 4/10 | Provide a ready-to-use IDE |
| 80 | [ ] | P2 | GitHub Copilot CLI integration | 3/10 | Support AI-assisted development |
| 81 | [ ] | P2 | Desktop environment selection | 5/10 | Choose XFCE, LXQt, Phosh or another desktop |
| 82 | [ ] | P2 | x86-64 application translation | 8/10 | Run additional desktop software |
| 83 | [ ] | P2 | Wine integration | 8/10 | Run compatible Windows applications |
| 84 | [ ] | P2 | Local LLM runtime integration | 6/10 | Run inference offline |

## VM management

| ID | Done | Priority | Feature | Difficulty | Benefit |
|---:|:---:|:---:|---|:---:|---|
| 85 | [ ] | P2 | Multiple independent guests per distribution | 4/10 | Separate work environments |
| 86 | [ ] | P2 | Copy-on-write disk snapshots | 6/10 | Create inexpensive restore points |
| 87 | [ ] | P2 | Instant guest cloning | 5/10 | Create disposable environments |
| 88 | [ ] | P2 | Incremental backups | 6/10 | Improve recovery efficiency |
| 89 | [ ] | P2 | Sparse image compaction and TRIM | 7/10 | Return unused disk space |
| 90 | [ ] | P2 | Concurrent guest execution | 7/10 | Run multiple operating systems at once |
| 91 | [ ] | P2 | Guest-to-guest virtual networking | 6/10 | Support local development clusters |
| 92 | [ ] | P2 | Guest resource quotas | 5/10 | Limit resource exhaustion |
| 93 | [ ] | P2 | Automated guest startup profiles | 4/10 | Launch selected services automatically |
| 94 | [ ] | P2 | Per-guest permissions | 5/10 | Control access to host resources |
| 95 | [ ] | P2 | 16 KiB Android host page support | 9/10 | Support newer Android devices |

## Research

| ID | Done | Priority | Feature | Difficulty | Benefit |
|---:|:---:|:---:|---|:---:|---|
| 96 | [ ] | P3 | Full VM RAM snapshots | 10/10 | Restore running programs instantly |
| 97 | [ ] | P3 | Linux apps as independent Android windows | 9/10 | Provide a WSLg-like experience |
| 98 | [ ] | P3 | Native Wayland-to-Android compositor | 9/10 | Integrate guest graphics with Android |
| 99 | [ ] | P3 | Rootless external-image filesystem runtime | 10/10 | Run from an image without a guest kernel |
| 100 | [ ] | P3 | Guest NPU acceleration | 10/10 | Accelerate AI inference |

## Completed baseline

These capabilities predate the roadmap. Keep them separate from the more
advanced work above so a related prototype doesn't close an unfinished item.

| Done | Capability | Scope |
|:---:|---|---|
| [x] | Rootless ARM64 UML execution | Separate Linux kernel without unlocking the phone |
| [x] | Multicore guest execution | Parallelism across processes |
| [x] | Android 12, Android 16 and Alpine Linux | ReDroid and Alpine with Phosh |
| [x] | VirGL graphics acceleration | Experimental OpenGL ES |
| [x] | Shared GPU buffers | Alpine scanout |
| [x] | Configurable boot-time resolutions | Alpine, up to 1920x1080 |
| [x] | Physical keyboard and mouse support | Alpine guest input |
| [x] | Bidirectional text clipboard | Explicit transfers up to 2 KiB |
| [x] | ALSA audio output | Alpine playback through Android |
| [x] | Hardware H.264 encoding | Host-side guest display encoding |
| [x] | Local video streaming and interactive browser transport | Loopback video and guest input |
| [x] | Free-page memory reclamation | Released guest blocks can be reused |
| [x] | Pressure-driven cache trimming | Bounded requests and live counters |
| [x] | Optional LZ4 compressed swap | Alpine, disabled by default |
| [x] | External-image boot verification | Emulated `noexec` storage, not physical USB |
| [x] | Quick development benchmarks | Short GPU and viewer checks |
