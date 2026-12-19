# Building Blur Android Evolved

Everything derived from game files is produced locally under `work/` and
`recomp/gen*/` and is ignored by Git.

## Requirements

* Windows 10/11 x64, Visual Studio 2022 with the MSVC x86 toolset (host build).
* Python 3.11+ with `pefile`, `capstone`, `Pillow`.
* Android SDK (platform 35, CMake 3.31.6), NDK 28.2.13676358, Android
  Studio's JBR 21 (Gradle 8.9 does not run on JDK 25).
* Your PC copy of Blur in `blur/` (with `Blur.exe`, `cache/`, `levels/`, `UI/`).
* `d3dx9_42.dll` (and `D3DCompiler_42.dll`) from your Windows `SysWOW64`
  (DirectX June 2010 runtime).

## 1. Reference checkouts (read-only)

```bash
mkdir -p references work
git clone https://github.com/codepdbh/nfsu2-recompiled references/nfsu2-recompiled
git clone https://github.com/codepdbh/nfsmwpc-recompiled references/nfsmwpc-recompiled
# pcrecomp at the base the NFS patch series was written against
git clone https://github.com/sp00nznet/pcrecomp work/pcrecomp
git -C work/pcrecomp checkout -b blur-patched 35548b8d0
git -C work/pcrecomp am ../../references/nfsu2-recompiled/patches/pcrecomp/*.patch
git -C work/pcrecomp am ../../recomp/patches/*.patch   # Blur fixes on top
```

## 2. Analysis, catalog and lift

```bash
python scripts/analyze_binary.py blur/Blur.exe work
python scripts/data_seeds.py work/blur.analysis.exe work/seeds_data.json --merge work/wrapper_seeds.json
python -u scripts/run_lift.py catalog work/blur.analysis.exe work/seeds_data.json work/catalog.json
python -u scripts/run_lift.py lift work/blur.analysis.exe work/catalog.json recomp/gen
```

The catalog stops itself if it commits more than `BLUR_MEM_LIMIT_GB`
(default 6 GB) so it cannot page the machine.

DLL modules for Android (lifted at fixed guest bases):

```bash
mkdir -p work/modules
cp /c/Windows/SysWOW64/d3dx9_42.dll /c/Windows/SysWOW64/D3DCompiler_42.dll blur/binkw32.dll work/modules/
python scripts/prepare_module.py work/modules/d3dx9_42.dll 0x02200000 work/modules/d3dx9_42.analysis.dll work/modules/d3dx_seeds.json
python scripts/prepare_module.py work/modules/binkw32.dll  0x02400000 work/modules/binkw32.analysis.dll  work/modules/bink_seeds.json
python -u scripts/run_lift.py catalog work/modules/d3dx9_42.analysis.dll work/modules/d3dx_seeds.json work/modules/d3dx_catalog.json --seeds-only
python -u scripts/run_lift.py lift work/modules/d3dx9_42.analysis.dll work/modules/d3dx_catalog.json recomp/gen_d3dx --prefix d3dx_
python -u scripts/run_lift.py catalog work/modules/binkw32.analysis.dll work/modules/bink_seeds.json work/modules/bink_catalog.json --seeds-only
python -u scripts/run_lift.py lift work/modules/binkw32.analysis.dll work/modules/bink_catalog.json recomp/gen_bink --prefix bink_
```

Then the passes for the Android build, over all the modules at once (about 9
minutes). Each rewrites the generated files in place and runs once per lift, in
this order:

```bash
GEN="recomp/gen recomp/gen_bink recomp/gen_crt recomp/gen_d3dc recomp/gen_d3dx"
CONST=$(for f in android/app/src/main/cpp/*.{cpp,inc} runtime/common/*.c recomp/config/{hooks,overrides}.txt; do echo --const $f; done)
python work/pcrecomp/tools/lift/state_flow.py --image blur/Blur.exe --image work/blur.analysis.exe $CONST $GEN
python work/pcrecomp/tools/lift/addressing.py $GEN
python work/pcrecomp/tools/lift/clean_regs.py $GEN
```

`clean_regs.py` leaves out the store of a register that has not changed since
the last call. To check it in the running game, define `RECOMP_CHECK_CLEAN` at
the top of `android/app/src/main/cpp/arm64_guest.h`: every store left out is
then compared, and a difference logs "Register N not clean".

To check them against the unmodified lift (kept in another directory) on a
connected ARM64 phone, with the game's own code:

```bash
python scripts/difftest_lift.py <dir before> recomp/gen <work dir> <ndk> <adb> 9000
```

## 3. Windows validation host

```powershell
powershell -File scripts/build_windows.ps1 -Jobs 6
build/Blur-Recompiled.exe --windowed
```

## 4. DXVK for Android

```bash
git clone --branch native-1.9.2b https://github.com/Joshua-Ashton/dxvk-native.git work/dxvk-native
python references/nfsu2-recompiled/ports/dxvk_android/prepare.py work/dxvk-native work/dxvk-source
(cd work/dxvk-source && for p in ../../android/dxvk/*.patch; do patch -p1 --binary < "$p"; done)
python scripts/dxvk_shaders.py work/dxvk-source
```

## 5. Android APK

```powershell
$env:JAVA_HOME="C:\Program Files\Android\Android Studio\jbr"
cd android; .\gradlew.bat assembleDebug
```
