@echo off
rem Builds d3dx_harness.exe (x86) into build-harness\ from the lifted d3dx9_42
rem in recomp\gen_d3dx. Diagnostic only.
call "C:\Program Files (x86)\Microsoft Visual Studio\2019\BuildTools/VC/Auxiliary/Build/vcvarsall.bat" x86 >nul 2>nul
set ROOT=%~dp0..\..
set RT=%ROOT%\work\pcrecomp\runtime
set GEN=%ROOT%\recomp\gen_d3dx
if not exist "%ROOT%\build-harness" mkdir "%ROOT%\build-harness"
cd /d "%ROOT%\build-harness"
cl /nologo /c /Od /w /MP4 /DRECOMP_FLAT_MEMORY /DRECOMP_STRICT_ICALL /D_CRT_SECURE_NO_WARNINGS ^
  /Dd3dx_recomp_dispatch_table=recomp_dispatch_table /Dd3dx_recomp_dispatch_count=recomp_dispatch_count ^
  /I"%ROOT%\runtime\common" /I"%RT%\recomp32" /I"%RT%\native32" /I"%GEN%" ^
  "%GEN%\d3dx_recomp_0*.c" "%GEN%\d3dx_recomp_dispatch.c" ^
  "%ROOT%\tools\d3dx_harness\d3dx_harness.c" "%RT%\native32\native32.c" "%RT%\recomp32\image_loader.c" "%RT%\recomp32\recomp_trace.c"
if errorlevel 1 exit /b 1
link /nologo /OUT:d3dx_harness.exe /BASE:0x30000000 /DYNAMICBASE:NO /LARGEADDRESSAWARE /STACK:0x1000000 /SUBSYSTEM:CONSOLE *.obj user32.lib kernel32.lib
exit /b %errorlevel%
