# STATUS — Blur Android Evolved

Last update: 2026-11-30. Only facts backed by evidence are listed; nothing
below claims gameplay.

## Milestones

| Milestone | State | Evidence |
|---|---|---|
| M0 Audit | done | `docs/BLUR_BINARY_REPORT.md`, `docs/SOURCE_PROVENANCE.md`, `docs/LICENSE_AUDIT.md`, `docs/NFS_REUSE_AUDIT.md` |
| M1 Recompilation | in progress | 103,001 functions lifted (catalog reseeded from code immediates: 31,158 seeds), 0 lift failures, 3,050 data-decoding entries excluded, 4,411 SecuROM store chunks inlined, ~64 sites with unimplemented rare opcodes (pmuludq, fisttp, ficom, fbld...) |
| M2 Windows host | in progress | builds and links (MSVC x86, image base 0x30000000); boots from OEP through the CRT initializers and the SecuROM-VM (real VirtualAlloc), guest static TLS per thread, worker threads, DirectInput, Bink, opens the .pak archives (root, root_streaming, shaders-speed, gamedata, boot), creates the D3D9 device and presents frame 1 (clear only, 0 draws); then stops on a null read in the race-logic database (see blockers) |
| M3–M5 First frame, menus, race on host | in progress | first `Present` reached on the host (empty frame); no menu yet |
| M6 Android build | in progress | `libblur_android.so` compiles and links for arm64 (DXVK + Win32 HLE + lifted d3dx9_42 / msvcr90 / binkw32) with a placeholder for Blur.exe; Java launcher compiles |
| M7–M12 | not started | |

## Environment

* Host: Windows 11, 12 threads, 23 GB RAM, MSVC 17.14 (VS 2022 Community),
  CMake, Android SDK (build-tools 35–37, platforms 34–36.1), NDK 28.2 / 29.0,
  JDK 25, Python 3.14 (pefile, capstone, lief).
* Device: Redmi Note 8 (ginkgo, Snapdragon 665, Adreno 610), Android 17 /
  SDK 37 custom ROM, 3.7 GB RAM, 1080x2340, arm64-v8a. USB debugging
  authorized. Game data copied to `/sdcard/blur` (7.3 GB).

## Key findings

* Blur.exe is a post-unwrap SecuROM 7.42 memory image. Game code lives in
  `.text` and in the wrapper section `.8thSin`; 2,208 obfuscated
  `push/push/ret` calls and 1,607 slot stubs are rewritten in the local
  analysis copy. OEP `0x00D44515`.
* BlurRebuilt and blur-macos are built on leaked Bizarre source: excluded.
* Blur needs features the NFS ports did not: guest `setjmp/longjmp` (Lua),
  guest C++ exceptions (`_CxxThrowException`, 8 throw sites via one thunk),
  MSVCR90 as an import DLL (204 functions), XInput, `d3dx9_42`
  (incl. `D3DXCompileShader`), Bink as a DLL.

## SecuROM-VM (found 2026-11-30)

* 675 distinct VM bytecode programs (`push <bytecode>; call 0x0134EE00`),
  at least some of them virtualized API calls (e.g. 0x00401496 =
  `VirtualAlloc(NULL, size, MEM_COMMIT, PAGE_READWRITE)`).
* The dispatcher (crack-supplied, 0x01FC9100) writes a 6-byte CPUID stub
  into each of its 10 contexts and calls it; answered natively after a byte
  check (`runtime/common/blur_securom_vm.c`).
* VM exit is `popfd; popal; ret` to a pushed target: lifted as a checked
  ret-as-jump for code >= 0x01FC9000 (`scripts/blur_lifter.py`).
* Diagnostic oracle: `BLUR_NATIVE=1 BLUR_VM_TRACE=<dir>` logs the native
  handler sequence; the same variable without BLUR_NATIVE logs the lifted one
  (`runtime/host/blur_vm_trace.c`, Windows only).

## Host diagnostics (Windows, all opt-in)

* `BLUR_WATCH_ICALL=<va>[,..]` — log indirect calls to up to 4 guest
  addresses with current ecx and arguments.
* `BLUR_CRASH_DUMP=<va>:<len>[,..]` — add guest memory to the crash report.
* `BLUR_NATIVE_RANGE=<lo>-<hi>` — bisection: run that guest range as the
  original code; unlifted targets reached from it run natively too (logged).
* `BLUR_INSTANCE_TAG=<x>` — test runs use mutex `BlurMutex.<x>`: a test
  process stuck in kernel teardown keeps `BlurMutex` alive, and Blur then
  exits from WinMain at once (seen 2026-11-30; it also made the native
  oracle look like it "exits 0").
* FILE log now includes ReadFile / CreateFileMappingA / MapViewOfFile;
  BOOT log records exit/ExitProcess/TerminateProcess with the caller.

## Open blockers / risks

0. **Current stop (host):** `sub_004811A0` reads entry 0 of the
   `RLDatabase` registry (global 0x01133220), which is empty because no XT
   data was loaded: the XT loader (0x00B97C90 -> 0x00BCE070 -> 0x00BCDEE0)
   queues 18 files (`gamedata\Xt\Amax.bin`, `RLDatabase.bin`, ...) and every
   VFS open (vtable 0x00EFAA08 slot 0 = 0x00CB4D30) returns NULL, while opens
   of `graphics\...`, `Ui\...` and `cache/gamedata.sig` succeed. So the
   contents of `gamedata.pak` are not reachable: `gamedata.pak` and
   `gamedata_boot.pak` are the signed archives (header flags `02 01`, a
   128-byte `.sig` each); only 256 KB of gamedata.pak is read. Next: the
   archive constructor 0x00CB61B0 called by the mount 0x00CB1400
   (TOC read / signature check) - a lifter bug in its bignum or hash code is
   the main suspect. Native-range bisection is not usable here: native
   ranges hang (spin-waits under the machine lock) and every hung test
   process stays stuck in kernel teardown (3 such processes, ~45 MB each).
1. Catalog memory: the first run paged the host (8.8 GB). Rerun with a
   slotted instruction model and a 6 GB guard.
2. Guest C++ exception dispatch is not implemented (fatal report if thrown).
3. Redmi Note 8 has 3.7 GB RAM; Blur's PC footprint is large — memory
   budget must be measured on device.

## Next steps

1. Bisect the RLDatabase stop to the mis-lifted function and fix the lifter.
2. Continue until menus render (draw calls > 0), then a race.
3. Android: build the APK with the real lifted code and test on the Redmi.
