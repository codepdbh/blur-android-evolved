# Blur.exe — binary report (M0)

Analysis date: 2026-11-29. Tools: `tools/pe_report.py`, `scripts/analyze_binary.py`
(pefile 2024, capstone 5). The original file is only read; every derived
artifact lives under `work/` (ignored by Git).

## Reference executable

| Field | Value |
|---|---|
| File | `blur/Blur.exe` |
| Size | 28,898,304 bytes |
| SHA-256 | `6832d82378a6e857515d4294788dcfdae913d78e8cad5c5fe74fbbec17824594` |
| Format | PE32, i386 (`Machine=0x14C`), GUI subsystem |
| Linker | MSVC 9.0 (Visual Studio 2008), CRT `Microsoft.VC90.CRT 9.0.21022.8` (DLL) |
| ImageBase | `0x00400000` (no relocation directory: fixed base) |
| SizeOfImage | `0x01CCE000` |
| Header timestamp | `0x5629E29A` (2015-10-24) — later than the 2010 build; see below |
| Entry point (header) | `0x01FC9000` — SecuROM wrapper stub inside `.8thSin` |
| Original entry point | `0x00D44515` — MSVC9 `mainCRTStartup` (`call __security_init_cookie; jmp __tmainCRTStartup @0xD44255`) |
| Version resource | none |
| Build path strings | `Z:\buildagent\workspace\Bizarre\Blur\Release_PC\Game\code\{Mercury,Amax}\...` |

### Sections

| Name | VA | Virtual size | Raw size | Flags | Entropy |
|---|---:|---:|---:|---|---:|
| .text | 0x00401000 | 0xA51873 | 0xA52000 | code, RX | 6.42 |
| .rdata | 0x00E53000 | 0x1180D4 | 0x119000 | R | 5.70 |
| .data | 0x00F6C000 | 0x2ECCF0 | 0x1AF000 | RW | 6.17 |
| .tls | 0x01259000 | 0x11 | 0x1000 | RW | 0.00 |
| .rsrc | 0x0125A000 | 0xFFC | 0x1000 | R | 6.37 |
| .8thSin | 0x0125B000 | 0xE73000 | 0xE73000 | code, RWX | 6.60 |

TLS directory at `0x00F61D08`: raw data `0x01259000..0x01259010`, index slot
`0x0124D46C`, callbacks array `0x00E62B54`.

## Protection state

* The retail game is wrapped by **SecuROM 7.42** (`E:\vfdev_7_42\SecuROM_DRM\Wrapper\wrapper.pdb`,
  `SecuROM User Access Service (V7)`, PA activation URLs).
* This copy is a **post-unwrap image**: `.text`, `.rdata` and `.data` are
  plaintext (84,829 int3 padding runs, MSVC CRT located, 95 RTTI type
  descriptors), and the original IAT at `0x00E53000` contains values bound to a
  specific Windows session (`0x77DBxxxx`), i.e. it was dumped from memory.
  Names for 445 of its slots are still provided by the (relocated) import
  directory at RVA `0x01CCD0FF`.
* `.8thSin` (14.4 MB) contains the wrapper and game functions moved out of
  `.text` by the protection. 1,607 `.text` function entries are 6-byte stubs
  `jmp dword [slot]` through a pointer table at `0x01EF5BEC..0x01EF9A34`;
  785 slots point back into `.text`, 822 into `.8thSin`.
* Residual obfuscation: 2,208 `push A; push B; ret` sequences (an obfuscated
  `call B` returning to A, followed by 4–16 junk bytes) in `.text` and
  `.8thSin`; counter "triggers" (`dec dword [ctr]; je ...`) in moved functions.
* Four original IAT slots are hooked by the wrapper (GetProcAddress,
  FreeLibrary, LoadLibraryA, TerminateProcess). The port binds them by name to
  its own implementations; the wrapper is never executed.

`scripts/analyze_binary.py` writes `work/blur.analysis.exe`, the lifting input,
with three equivalence-preserving rewrites: entry → OEP; `push A; push B; ret`
→ `call B; jmp A; nop`; slot stubs → `jmp rel32` to the slot value. It records
every rewrite in `work/deobfuscation.json`.

> The project does not distribute, crack or replace Blur.exe. The rewrites
> exist only in the local analysis copy, derived from the owner's file.

## Imports (21 DLL entries, deduplicated)

| DLL | Count | Port strategy |
|---|---:|---|
| KERNEL32 | 208 | HLE (threads, sync, files, memory, TLS, time) |
| MSVCR90 | 204 | HLE CRT (incl. `_setjmp3`/`longjmp`, `_CxxThrowException`, `__CxxFrameHandler3`, `_beginthreadex`, SSE2 libm) |
| USER32 | 88 | HLE window/message subset |
| ADVAPI32 | 48 | Registry emulation, Crypt* (hash/random), wrapper-only service APIs |
| WS2_32 / WSOCK32 | 32 / 6 | BSD sockets adapter (LAN later) |
| binkw32 (game dir) | 17 | Lift the user's `binkw32.dll` as a module, or a Bink decoder |
| d3dx9_42 | 16 | Lift the user's `d3dx9_42.dll` (incl. `D3DXCompileShader`) as a module |
| GDI32 | 11 | Minimal stubs |
| dbghelp | 9 | Crash-reporting only: inert |
| SHELL32 / SHLWAPI | 8 / 6 | Path helpers, save folder |
| d3d9 | 2 | `Direct3DCreate9` → DXVK native (D3D9 → Vulkan) |
| XINPUT1_3 | 2 (ordinals 2, 3: XInputGetState/SetState) | Android gamepads |
| DSOUND | 2 (ordinals 2, 11: DirectSoundCreate8, DirectSoundEnumerate) | AAudio mixer |
| DINPUT8 | 1 | Keyboard/mouse (DeX), touch → keys |
| ole32, PSAPI, IPHLPAPI, COMCTL32, VERSION | 3/2/1/1/3 | Stubs |

The complete list is generated in `work/binary.json`.

## Engine and middleware (from strings)

* Bizarre Creations **Mercury** engine + **Amax** game layer (actor system,
  crowd system, audio app interface, XML).
* **Lua 5.1.4** (front end and game logic scripts, `Screens\Intro\BizarreSplash.lua`).
* zlib 1.2.1/1.2.2, IJG libjpeg, OpenSSL (Demonware), Dinkumware STL.
* **Demonware** online services (`blur-pc-live.*.demonware.net`) — retired;
  community replacement (Amax Emu) is out of scope until offline play is stable.
* Audio: wave banks (XACT-style "Bank version / wavebank reader"), DirectSound output.
* Rendering: Direct3D 9 with D3DX effects (`*.fx` names, 268 references),
  shader profiles `vs_2_0`, `vs_3_0`, `ps_3_0`; precompiled shader pack
  `cache/shaders-speed.pak`; runtime `D3DXCompileShader` import.
* Video: Bink 1 (`UI/movies/*.bik`, 31 files).
* Physics: proprietary (per-level `.levelphysics`); no PhysX import (the
  `PhysX` redistributable in `_Redist` is not referenced by the executable;
  the `PHYSXCOR.DLL` string belongs to SecuROM's blacklist).

## Game data inventory (7.87 GB, 127 files)

| Path | Content |
|---|---|
| `Blur.exe`, `binkw32.dll` | executable, Bink runtime |
| `Spanish.txt` | language marker (rename to english/french/italian/german.txt) |
| `cache/*.pak` (7) | `boot`, `gamedata` (+`.sig`), `gamedata_boot` (+`.sig`), `lut_rampak`, `root`, `root_streaming`, `shaders-speed` |
| `levels/<track>/Level.{level,levelphysics,levelrender,levelstream}` (19 levels) | tracks incl. multiplayer variants and `showroom` |
| `UI/movies/*.bik` (31) | intro, tutorials, boss videos, credits |
| `_Redist` | vcredist 2008 x86, DirectX web setup, PhysX 9.17 (not needed) |
| `Docs` | readme/license HTML |

`cache/gamedata.pak` is dated 2017 while the other paks are 2010; it is
paired with `gamedata.sig`. Whether the game verifies the signature is to be
determined during bring-up.

## Required user-supplied runtime DLLs (not redistributable)

* `d3dx9_42.dll` (and `D3DCompiler_42.dll` if D3DX loads it) from the user's
  Windows `SysWOW64` — DirectX June 2010 runtime.
* `binkw32.dll` — already in the game folder.

## Language selection (for the EN/ES switch requirement)

At startup a routine around `0x0073D2B2` walks a table of 14 language names
(`English`, `Spanish`, ... at `0x00EA147C..0x00EA1500`), formats `"%s.txt"`
(`0x00EA1D20`) for each, and asks the engine file system (`0x004FDA30`,
vtable slot +8) whether that file exists. The first hit is the UI language
index. The port therefore selects the language without touching the user's
files: the virtual file layer reports only the marker chosen in the launcher
(or in the in-game overlay, which restarts the game process) as existing.
