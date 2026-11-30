# STATUS — Blur Android Evolved

Last update: 2026-11-30. Only facts backed by evidence are listed; nothing
below claims gameplay.

## Milestones

| Milestone | State | Evidence |
|---|---|---|
| M0 Audit | done | `docs/BLUR_BINARY_REPORT.md`, `docs/SOURCE_PROVENANCE.md`, `docs/LICENSE_AUDIT.md`, `docs/NFS_REUSE_AUDIT.md` |
| M1 Recompilation | in progress | 97,526 functions lifted, 0 lift failures, 2,617 data-decoding entries excluded, ~64 sites with unimplemented rare opcodes (pmuludq, fisttp, ficom, fbld...) |
| M2 Windows host | in progress | builds and links (MSVC x86, 38.8M lines, image base moved to 0x30000000); boots from OEP, binds 1,094 imports, runs CRT static initializers and enters the SecuROM-VM; VM handler sequence verified identical to the original code running natively (oracle) up to the VM exit; fixing the VM's `ret`-as-jump exit |
| M3–M5 First frame, menus, race on host | not started | |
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

## Open blockers / risks

1. Catalog memory: the first run paged the host (8.8 GB). Rerun with a
   slotted instruction model and a 6 GB guard.
2. Guest C++ exception dispatch is not implemented (fatal report if thrown).
3. Redmi Note 8 has 3.7 GB RAM; Blur's PC footprint is large — memory
   budget must be measured on device.

## Next steps

1. Finish catalog → lift → compile Windows host → first boot logs.
2. Fix boot failures (unlifted targets, missing imports) until the first frame.
