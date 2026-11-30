# STATUS — Blur Android Evolved

Last update: 2026-11-30. Only facts backed by evidence are listed; nothing
below claims gameplay.

## Milestones

| Milestone | State | Evidence |
|---|---|---|
| M0 Audit | done | `docs/BLUR_BINARY_REPORT.md`, `docs/SOURCE_PROVENANCE.md`, `docs/LICENSE_AUDIT.md`, `docs/NFS_REUSE_AUDIT.md` |
| M1 Recompilation | in progress | 103,001 functions lifted (catalog reseeded from code immediates: 31,158 seeds), 0 lift failures, 3,050 data-decoding entries excluded, 4,411 SecuROM store chunks inlined, ~64 sites with unimplemented rare opcodes (pmuludq, fisttp, ficom, fbld...) |
| M2 Windows host | in progress | builds and links (MSVC x86, image base 0x30000000); boots from OEP through the CRT initializers and the SecuROM-VM (real VirtualAlloc), guest static TLS per thread, worker threads, DirectInput, Bink, opens the .pak archives (root, root_streaming, shaders-speed, gamedata, boot), creates the D3D9 device, verifies the RSA signature of `gamedata.pak` and mounts it, and keeps presenting frames (145 frames in a 120 s run) until it reaches an excluded function (see blockers) |
| M3–M5 First frame, menus, race on host | in progress | the host plays the intro movies (Bink), shows the title screen rendered by the engine (394 draws/frame) and, driven by the virtual pad, the first UI screen (welcome + autosave notice); that UI is laid out wrong (overlapping, oversized elements, transition frozen) and does not advance - no menu yet |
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
* `BLUR_PAD=<script>` - virtual XInput pad 0, e.g.
  `A@45000,START@55000:300,LT=255@70000:2000` (ms since start).
* `BLUR_SHOT_DIR=<abs dir> BLUR_SHOT_FRAMES=600,1200` - BMP of the render
  target right before those frames' Present.
* Direct/indirect call tracer: configure with
  `-DBLUR_CALLTRACE_GEN="recomp_0139;recomp_0140"` (those generated files
  are rebuilt with a logging `RECOMP_CALL`/`RECOMP_ICALL`), run with
  `BLUR_CALLTRACE=<lo>-<hi>`: every call made by a function in that range is
  logged with its arguments and returned eax. This found the RSA bug below.

## Fixed lifter bugs found on the host (2026-11-30)

* `rep movs` was lifted as `memmove`. With an overlapping forward copy
  (destination starting inside the source) the CPU spreads the first element;
  MSVC uses that as a zero-fill. libtommath's Montgomery reduction zeroes its
  work array that way, so RSA results came out unreduced
  (`mp_unsigned_bin_size(result)` 0x84 > 0x80), the signature of
  `gamedata.pak` failed, the archive was not mounted, no XT data loaded and
  the game crashed in the empty `RLDatabase`. Fixed in pcrecomp
  (`recomp_rep_movs`, element-wise on harmful overlap); 2,468 sites.
* Jump tables were read past their end: the reader skipped one non-code
  slot and took the next one, so `0x005CE690` got foreign code (with `aad`)
  and was excluded as junk. The reader now uses the `cmp idx, N / ja`
  range check in front of the `jmp` (exactly N+1 entries).

## Open blockers / risks

0. **Current stop (host):** the first UI screen after the title (welcome +
   autosave notice) renders with a broken layout and a frozen transition,
   and pad presses no longer advance it; the save system (CreateFileW /
   FindFirstFileW / SHGetSpecialFolderPathW, now logged) is never called.
   The widescreen layer patches nothing, so this is a lifted-code bug
   (suspect: float/SSE math in the UI animation). The native oracle
   (`BLUR_NATIVE=1`) crashes before rendering and cannot be compared.
   Fixed today: empty `RLDatabase` (`rep movs`), excluded `0x005CE690`
   (jump-table overrun), missing `0x00B69400` (tail-called function lost
   to data seeds).
   Native-range bisection stays unusable: native ranges hang, and every
   hung test process stays stuck in kernel teardown (3 such processes,
   ~45 MB each, until the next reboot).
1. Catalog memory: the first run paged the host (8.8 GB). Rerun with a
   slotted instruction model and a 6 GB guard.
2. Guest C++ exception dispatch is not implemented (fatal report if thrown).
3. Redmi Note 8 has 3.7 GB RAM; Blur's PC footprint is large — memory
   budget must be measured on device.

## Next steps

1. Find the mis-lifted UI animation/layout code and reach the menus.
2. Then a race (virtual pad script), then the Android build.
3. Android: build the APK with the real lifted code and test on the Redmi.
