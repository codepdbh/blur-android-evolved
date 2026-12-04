@echo off
rem Builds bink_harness.exe (x86) into build-bink-harness\ from the lifted d3dx9_42
rem in recomp\gen_bink. Diagnostic only.
call "C:\Program Files (x86)\Microsoft Visual Studio\2019\BuildTools/VC/Auxiliary/Build/vcvarsall.bat" x86 >nul 2>nul
set ROOT=%~dp0..\..
set RT=%ROOT%\work\pcrecomp\runtime
set GEN=%ROOT%\recomp\gen_bink
if not exist "%ROOT%\build-bink-harness" mkdir "%ROOT%\build-bink-harness"
cd /d "%ROOT%\build-bink-harness"
cl /nologo /c /Od /w /MP4 /DRECOMP_FLAT_MEMORY /DRECOMP_STRICT_ICALL /D_CRT_SECURE_NO_WARNINGS ^
  /Dbink_recomp_dispatch_table=recomp_dispatch_table /Dbink_recomp_dispatch_count=recomp_dispatch_count ^
  /I"%ROOT%\runtime\common" /I"%RT%\recomp32" /I"%RT%\native32" /I"%GEN%" ^
  "%GEN%\bink_recomp_0*.c" "%GEN%\bink_recomp_dispatch.c" ^
  "%ROOT%\tools\bink_harness\bink_harness.c" "%RT%\native32\native32.c" "%RT%\recomp32\image_loader.c" "%RT%\recomp32\recomp_trace.c"
if errorlevel 1 exit /b 1
link /nologo /OUT:bink_harness.exe /BASE:0x30000000 /DYNAMICBASE:NO /LARGEADDRESSAWARE /STACK:0x1000000 /SUBSYSTEM:CONSOLE *.obj user32.lib kernel32.lib
exit /b %errorlevel%
