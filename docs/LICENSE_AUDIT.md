# License audit

Audit date: 2026-11-29.

| Repository | License found | Verdict for this project |
|---|---|---|
| uKER/BlurRebuilt | none; contains `code/mercury`, `code/amax` (Bizarre Creations engine/game source, described by the repository itself as leaked) and `code/vendor/demonware` (proprietary SDK) | **Excluded.** No file, snippet or generated artifact from it is incorporated. |
| xharshvardhan/blur-macos | none; branch of BlurRebuilt | **Excluded**, same reason. |
| sp00nznet/pcrecomp | MIT (`LICENSE`), plus blast-zlib and ymfm BSD-3 under `LICENSES/` | Allowed; retain the MIT notice. |
| codepdbh/nfsmwpc-recompiled, nfsu2-recompiled, nfsu1-recompiled | no license file; authored by the project owner (codepdbh) | Allowed for this project by the owner. Third-party parts inside them keep their own licenses (DXVK zlib, libadrenotools BSD-2, WidescreenFix notice). |
| codepdbh/nfsmw-android | GPL-3.0 | Copying files would make the combined work GPL-3.0; prefer the PC ports. |
| dxvk-native 1.9.2b | zlib; bundled Wine headers LGPL-2.1+ | Allowed with notices. |
| libadrenotools | BSD-2-Clause | Allowed with notice. |

## Distribution rule

The repository and any public release contain **only** project-authored code
and permissively licensed third-party code. Code translated from Blur.exe,
d3dx9_42.dll or binkw32.dll is proprietary: it is regenerated locally from the
user's own files and must not be published. An APK that links it is for the
owner's personal use; see README for the bring-your-own-game build flow.
