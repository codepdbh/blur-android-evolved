# Reuse audit — NFS Android Evolved ports → Blur

Sources (all by codepdbh, reused with the author's authorization; read-only
checkouts under `references/`): nfsmwpc-recompiled (MW 2005 PC, D3D9 — the
closest relative of Blur), nfsu2-recompiled (shared infrastructure, pcrecomp
patches, DXVK Android port), nfsu1-recompiled, nfsmw-android (GPL-3.0,
Xbox 360 recompilation — different architecture, not reused as code).

Status legend: **adopted** (in this repo, adapted), **linked** (used from the
read-only checkout at build time), **pending** (planned, not yet adapted),
**n/a**.

| Component | Origin | Files | License | Adaptation for Blur | Status |
|---|---|---|---|---|---|
| pcrecomp patch series 0001–0014 (SSE/MMX lifter, strict ICALL, backedge, native32 hooks, x87 window, local regs, hooks) | nfsu2 `patches/pcrecomp` | 14 patches | MIT (pcrecomp) | Applied on pcrecomp `35548b8d` → `work/pcrecomp` branch `blur-patched` | adopted |
| Lift driver (catalog with basic blocks, chunked C output, dispatch table, import names) | nfsmwpc `scripts/run_lift.py` | `scripts/run_lift.py` | author | Multi-section code range (`blur_pe.py`), config under `recomp/config`, `blur_guest.h` include | adopted |
| Data/code seed discovery | nfsmwpc `scripts/{data,code}_seeds.py` | `scripts/` | author | Same; plus SecuROM slot-table seeds from `analyze_binary.py` | adopted |
| x87 compare-flag fix | nfsmwpc `scripts/mw_lifter.py` | `scripts/blur_lifter.py` | author | Extended with in-place guest setjmp | adopted |
| Module preparation (relocate DLL to guest base, export seeds) | nfsmwpc `scripts/prepare_module.py` | — | author | For `d3dx9_42.dll` and `binkw32.dll` | pending |
| Windows validation host (launcher reservation, game thread, watchdog, oracle mode) | nfsmwpc `src/host/main.c` | `runtime/host/main.c` | author | Blur span 0x1CCE000, OEP entry, `blur/` root | adopted |
| Crash report, loud failures | nfsmwpc `src/runtime/nfs_runtime.c` | `runtime/host/blur_runtime.c` | author | Code ranges `.text` + `.8thSin` | adopted |
| Win32 shims, D3D9 trace, native ranges, logging, profiler | nfsu2 `src/{shims,runtime,platform,host}` | copied at configure time | author | `NFSU2`→`BLUR` identity substitution, no edits to nfsu2 | linked |
| DXVK native 1.9.2b Android port (ARM64 intrinsics, WSI, BC fallback, pipeline cache, guest COM bridge) | nfsu2 `ports/dxvk_android` | `work/dxvk-source` (prepared) | zlib / LGPL headers | Shader headers generated with NDK glslc (`scripts/dxvk_shaders.py`) instead of glslangValidator | adopted (prepared) |
| libadrenotools + driver import (ZIP validation, Turnip) | nfsu2 `third_party/libadrenotools`, nfsmwpc `GpuDrivers.java`, `DriverArchive.java`, `vulkan_driver.cpp` | `android/` | BSD-2 / author | Package rename | adopted (copied, untested) |
| Android guest runtime (Win32 HLE: kernel, threads, files, msvcrt, network, window, input, audio, modules) | nfsmwpc `android/app/src/main/cpp/guest_*.inc` | `android/app/src/main/cpp/` | author | Paths `C:\blur`, Blur.exe, MSVCR90 coverage, XInput, d3dx9_42/binkw32 modules, guest setjmp | pending (copied) |
| D3D9 → DXVK bridge, DXT decode/shadow, vertex formats | nfsmwpc `d3d9_bridge.cpp`, `dxt_*.h` | `android/...` | author | Validate Blur's SM3 shaders, render targets | pending (copied) |
| Audio mixer/resampler (DirectSound → AAudio), frame pacer | nfsmwpc `audio_*.h`, `frame_pacer.h`, `guest_audio.inc` | `android/...` | author | Blur uses DSound 8 via its own mixer | pending (copied) |
| Touch controls, gamepad filtering (MediaTek sensor fix), launcher, diagnostics ZIP, GPU probe/advice, languages ES/EN/PT | nfsmwpc `java/...` | `android/app/src/main/java/com/androidevolved/blur/` | author | Blur actions (powers fire/back, cycle), new theme, Blur language marker | pending (copied, renamed) |
| Widescreen/HUD hooks | nfsmwpc `widescreen.c` (ThirteenAG notice) | — | author + notice | MW addresses do not apply; Blur needs its own analysis | n/a (re-derive) |
| server.dll / ABK sound-bank modules | nfsmwpc | — | author | MW-specific | n/a |
