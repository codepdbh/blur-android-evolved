# Source provenance

Every component of Blur Android Evolved and where it comes from. "Ships" means
it is compiled into the distributable APK or committed to this repository.

| Component | Origin | Ships | Notes |
|---|---|---|---|
| Game logic (lifted C) | Generated locally from the **user's own Blur.exe** by pcrecomp | APK built by the user only; never committed | Proprietary Activision/Bizarre code in translated form: the public repository contains only the scripts that regenerate it |
| D3DX 9 (lifted C) | Generated locally from the user's `d3dx9_42.dll` (Microsoft DirectX runtime) | Same as above | Not redistributable; regenerated per user |
| Bink runtime (lifted C) | Generated locally from the game's `binkw32.dll` (RAD Game Tools) | Same as above | Not redistributable |
| Analysis/deobfuscation scripts | Written for this project | Yes | `scripts/` |
| Lift driver, seed scripts, x87 flag fix | codepdbh/nfsmwpc-recompiled (author's own project) | Yes | Adapted copies, see headers |
| pcrecomp + NFS patches 0001–0014 | sp00nznet/pcrecomp (MIT) at `35548b8d`, patches from codepdbh/nfsu2-recompiled | Tool + runtime headers | `work/pcrecomp` branch `blur-patched` |
| pcrecomp patches for Blur 0001–0018 | Written for this project, on top of the NFS series | Yes | `recomp/patches/` |
| Android runtime (Win32 HLE, D3D9 bridge, audio, input, launcher) | codepdbh NFS ports (author's own) | Yes | Adapted per subsystem; see NFS_REUSE_AUDIT.md |
| DXVK native 1.9.2b + Android patches | Joshua-Ashton/dxvk-native (zlib) via nfsu2 `ports/dxvk_android` | Yes (binary in APK) | Wine-derived headers LGPL-2.1+ |
| DXVK patches for Blur 0001–0012 | Written for this project, on top of the Android patches | Yes | `android/dxvk/` |
| libadrenotools | bylaws/libadrenotools (BSD-2-Clause) | Yes (arm64) | No driver bundled |
| App icon `icono.png` | Supplied by the project author | Yes | |
| **BlurRebuilt** (uKER) | Built on the **leaked Bizarre Creations source** (its AGENTS.md: "tools shipped with the leaked source") plus the proprietary Demonware SDK; no license file | **No** | Not used as code. Not copied. Consulted only for its own high-level documentation where explicitly cited |
| **blur-macos** (xharshvardhan) | Fork of BlurRebuilt (same leaked source) | **No** | Same restriction |
| nfsmw-android | codepdbh, GPL-3.0, Xbox 360 recompilation (ReXGlue) | Only ideas/UI patterns if reused | Different architecture (Xbox 360); GPL obligations apply to any copied file |
