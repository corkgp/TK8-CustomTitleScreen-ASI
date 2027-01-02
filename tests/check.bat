@echo off
cd /d "%~dp0.."
if not exist build mkdir build
if exist build\check rmdir /s /q build\check
for /f "usebackq delims=" %%v in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath`) do call "%%v\VC\Auxiliary\Build\vcvars64.bat" >nul
cl /nologo /std:c++20 /O2 /EHa /MT /bigobj /D_CRT_SECURE_NO_WARNINGS /I minhook /Fobuild\check.obj /Febuild\check.exe tests\check.cpp minhook\libMinHook.x64.lib /link /INCREMENTAL:NO /LTCG || exit /b 1
