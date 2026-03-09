@echo off
setlocal

set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if exist "%VSWHERE%" goto :find_vs
echo ERROR: vswhere.exe not found. Please install Visual Studio 2026.
exit /b 1

:find_vs
"%VSWHERE%" -latest -version "[18.0,19.0)" -prerelease -property installationPath > "%TEMP%\_snap7_vspath.tmp" 2>nul
set /p VS_PATH=<"%TEMP%\_snap7_vspath.tmp"
del "%TEMP%\_snap7_vspath.tmp" 2>nul

if defined VS_PATH goto :find_msbuild
echo ERROR: Visual Studio 2026 not found.
exit /b 1

:find_msbuild
set "MSBUILD=%VS_PATH%\MSBuild\Current\Bin\MSBuild.exe"
if exist "%MSBUILD%" goto :do_build
echo ERROR: MSBuild.exe not found at: %MSBUILD%
exit /b 1

:do_build
set "SOLUTION=%~dp0build\windows\VS2022\VS2022.sln"
set FAILED=0

echo Building with: %MSBUILD%
echo.

call :build Release x64 || set FAILED=1
call :build Release x86 || set FAILED=1
call :build Debug   x64 || set FAILED=1
call :build Debug   x86 || set FAILED=1

echo.
if %FAILED%==1 (
    echo One or more configurations failed.
    exit /b 1
)
echo All configurations built successfully.
exit /b 0

:build
echo [%1^|%2]
"%MSBUILD%" "%SOLUTION%" /p:Configuration=%1 /p:Platform=%2 /m /nologo /v:m
if errorlevel 1 (
    echo FAILED: %1^|%2
    exit /b 1
)
exit /b 0
