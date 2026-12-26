@echo off
rem Build the Windows release, for Windows 10 and 11 (x64), into build\release\:
rem   thug-pc-port-<version>-windows-x86_64\      the game, its DLLs, README.txt,
rem                                                licenses\, and game\ for the
rem                                                player's disc image
rem   thug-pc-port-<version>-windows-x86_64.zip   the same, to upload
rem   thug-pc-port-<version>-windows-x86_64.zip.sha256
rem   thug-pc-port-<version>-windows-x86_64.debug debug info (not shipped)
rem
rem Usage: scripts\release.bat   (from any shell)
rem
rem scripts\build.bat --lift-only comes first: it installs the toolchain if it
rem is missing and brings the lifted C up to date. Then
rem scripts/release/package-windows.sh compiles and packages in MSYS2's CLANG64
rem environment. Nothing from game\ goes into the release. Its build tree is
rem build\release-build-windows\.
rem
rem Environment:
rem   JOBS        compile jobs (default: Ninja's choice, from the CPU count)
rem   VERSION     the version in the release's name (default: git describe)
rem   MSYS2_ROOT  where MSYS2 is (default: C:\msys64)
setlocal EnableExtensions
set "HERE=%~dp0"

if "%~1"=="" goto lift
if /i "%~1"=="-h" goto usage
if /i "%~1"=="--help" goto usage
echo error: unknown option '%~1' (try --help)
exit /b 1

:usage
echo Usage: scripts\release.bat
echo Builds the Windows release into build\release\: a folder and a .zip of it to
echo upload, with a .sha256, and the debug info, which is not shipped.
echo Environment:
echo   JOBS        compile jobs (default: Ninja's choice)
echo   VERSION     the version in the release's name (default: git describe)
echo   MSYS2_ROOT  where MSYS2 is (default: C:\msys64)
exit /b 0

:lift
call "%HERE%build.bat" --lift-only
if errorlevel 1 exit /b 1

rem As build.bat does, whose own settings end with it.
if defined MSYS2_ROOT (set "MSYS2=%MSYS2_ROOT%") else set "MSYS2=C:\msys64"
set "MSYSTEM=CLANG64"
set "CHERE_INVOKING=1"
set "SCRIPT=%HERE%release/package-windows.sh"
set "SCRIPT=%SCRIPT:\=/%"
"%MSYS2%\usr\bin\bash.exe" -l "%SCRIPT%"
if errorlevel 1 goto fail
exit /b 0

:fail
echo.
echo error: the release was not built (see above).
exit /b 1
