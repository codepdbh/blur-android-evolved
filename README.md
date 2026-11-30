# Blur Android Evolved

**English** · [Español](README.es.md) · [Português](README.pt.md)

Static recompilation of the **PC version** of *Blur* (Bizarre Creations, 2010)
to native code — first a Windows validation host, then **Android ARM64** with
Vulkan. Part of the *Android Evolved* family by codepdbh, after the
Need for Speed Underground 1/2 and Most Wanted ports.

> **Status: early development. The game is not playable yet.** See
> [STATUS.md](STATUS.md) for verified progress and open blockers.

This is **not** an emulator, Wine, Box64 or a streaming client: every function
of the user's own `Blur.exe` is translated ahead of time from x86 to C with
[pcrecomp](https://github.com/sp00nznet/pcrecomp) (with the NFS ports' patch
series) and compiled natively.

## No game files, no game code

* The repository contains only project code and permissively licensed
  third-party code. You need your own PC copy of Blur.
* Translated code from `Blur.exe`, `d3dx9_42.dll` and `binkw32.dll` is
  regenerated locally from your files and is never committed or published.
* Projects based on the leaked Blur source code (BlurRebuilt, blur-macos) are
  **not** used. See [docs/SOURCE_PROVENANCE.md](docs/SOURCE_PROVENANCE.md) and
  [docs/LICENSE_AUDIT.md](docs/LICENSE_AUDIT.md).

## Layout

```
scripts/      analysis, deobfuscation, catalog, lift, builds
recomp/       config (overrides, hooks, seeds); gen*/ is local-only output
runtime/      Windows validation host and shared guest runtime pieces
android/      Android app: launcher, touch controls, Win32 HLE runtime, D3D9→Vulkan (DXVK)
docs/         binary report, audits, compatibility, drivers
tools/        small analysis helpers
work/         local only: analysis copies, catalogs, logs, prepared dependencies
```

## Building

See [BUILD.md](BUILD.md).

## Credits

pcrecomp by sp00nznet (MIT) · DXVK native (zlib) · libadrenotools (BSD-2) ·
NFS Android Evolved infrastructure by codepdbh. *Blur* is a trademark of
Activision; this project is not affiliated with Activision or Bizarre Creations.
