# STATUS — Blur Android Evolved

Last update: 2026-11-29. Only facts backed by evidence are listed; nothing
below claims gameplay.

## Milestones

| Milestone | State | Evidence |
|---|---|---|
| M0 Audit | done | `docs/BLUR_BINARY_REPORT.md`, `docs/SOURCE_PROVENANCE.md`, `docs/LICENSE_AUDIT.md`, `docs/NFS_REUSE_AUDIT.md` |
| M1 Recompilation | in progress | 95,144 functions lifted, 0 failures (previous pass); re-cataloguing after finding 2,328 more disguised calls |
| M2 Windows host | in progress | builds and links (MSVC x86, 35M lines); boots from OEP, binds 1,094 imports (0 unresolved), runs CRT static initializers; stops at a stack imbalance caused by `push A; jmp B` obfuscation (fixed in the analysis copy, re-lift pending) |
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

## Open blockers / risks

1. Catalog memory: the first run paged the host (8.8 GB). Rerun with a
   slotted instruction model and a 6 GB guard.
2. Guest C++ exception dispatch is not implemented (fatal report if thrown).
3. Redmi Note 8 has 3.7 GB RAM; Blur's PC footprint is large — memory
   budget must be measured on device.

## Next steps

1. Finish catalog → lift → compile Windows host → first boot logs.
2. Fix boot failures (unlifted targets, missing imports) until the first frame.
