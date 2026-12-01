# Blur · Android Evolved

**English** · [Español](README.es.md) · [Português](README.pt.md)

A native **ARM64 Android** port of the PC version of *Blur* (Bizarre
Creations, 2010), built by **static recompilation** of the player's own
`Blur.exe`, with Direct3D 9 rendered through **DXVK on Vulkan**.
Part of the *Android Evolved* family by codepdbh, after the Need for Speed
Underground 1/2 and Most Wanted ports.

> **Not an emulator.** No Wine, Box64, QEMU, streaming or WASM: every
> function of the game is translated ahead of time from x86 to C and compiled
> natively for the device.

---

## Status

Only verified facts; details and evidence in [STATUS.md](STATUS.md).

| | Windows validation host | Android (Redmi Note 8, Adreno 610) |
|---|---|---|
| Boot, intro movies, title | ✅ | ✅ boots to the D3D9 device, shaders, input, audio setup |
| Front end (menus, career) | ✅ driven by a virtual pad | 🚧 |
| Race | ✅ full race: 3 laps, results, car selection | 🚧 |
| Performance | 16–36 fps in a race (threaded runtime) | 🚧 |

The game is **not playable on Android yet**. The current work is the Win32
HLE layer the lifted code needs on Android and the threaded runtime there.

## How it works

```
Blur.exe (your copy)
   │  analysis copy, SecuROM wrapper unwrapped statically
   ▼
catalog ─► pcrecomp lifter ─► ~100,000 C functions   (generated locally, never committed)
   │                                │
   │        d3dx9_42 · msvcr90 · binkw32 lifted the same way (your copies)
   ▼                                ▼
Windows host (native32, MSVC x86)        Android (arm64, clang)
 · runs the lifted code next to the        · Win32 HLE: files, threads, sockets,
   real Windows DLLs                          input, audio (AAudio), windows
 · differential tests against Unicorn     · D3D9 → DXVK → Vulkan, Turnip/driver manager
```

* **pcrecomp** (MIT) lifts each x86 function to C; this project carries a
  patch series on top of it ([recomp/patches](recomp/patches)): exact
  `rep movs`, jump-table bounds, narrow-operand flags, x87/SSE fixes, MSVC
  register-ABI math helpers, and a **threaded runtime** in which every guest
  thread has its own registers and runs on its own core.
* Correctness is checked instruction by instruction: every instruction form
  used by the game is run through the lifter and through Unicorn and compared.
* The Android launcher (ES/EN/PT) checks the game files, picks the language,
  manages Vulkan drivers (libadrenotools) and graphics options.

## What you need

* Your own **PC copy of Blur** (the folder with `Blur.exe`, `UI/`, `cache/`,
  `levels/`), plus `d3dx9_42.dll` (DirectX runtime) and `msvcr90.dll`
  (VC++ 2008 runtime) from your Windows installation.
* For building: Windows with MSVC (x86) and CMake, Python 3 with `pefile`,
  `capstone` (and `unicorn` for the tests), Android SDK + NDK 28, JDK 17–21.

See **[BUILD.md](BUILD.md)** for the full pipeline.

## No game files, no game code

* This repository holds **only project code** and permissively licensed
  third‑party code.
* Code translated from `Blur.exe`, `d3dx9_42.dll`, `msvcr90.dll` and
  `binkw32.dll` is generated **locally** from your own files and is never
  committed or published; neither are game data, keys or APKs containing it.
* Projects based on the leaked Blur source (BlurRebuilt, blur-macos) are
  **not** used. See [docs/SOURCE_PROVENANCE.md](docs/SOURCE_PROVENANCE.md)
  and [docs/LICENSE_AUDIT.md](docs/LICENSE_AUDIT.md).

## Layout

```
scripts/      analysis, catalog, lift, Windows build
recomp/       config (overrides, seeds), pcrecomp patch series; gen*/ is local output
runtime/      Windows validation host and shared guest runtime pieces
android/      launcher, touch/gamepad input, Win32 HLE runtime, D3D9 → Vulkan (DXVK)
tools/        analysis helpers, d3dx differential harness
docs/         binary report, provenance and license audits
```

## Credits

[pcrecomp](https://github.com/sp00nznet/pcrecomp) by sp00nznet (MIT) ·
DXVK native (zlib) · libadrenotools (BSD-2) · Unicorn and Capstone for
testing · NFS Android Evolved infrastructure by codepdbh.

*Blur* is a trademark of Activision. This is an unofficial fan project, not
affiliated with or endorsed by Activision or Bizarre Creations. You must own
the game to use it.
