@echo off
rem Builds d3d12.dll (meshemu proxy, T1 instrumented copy) into .\out
call "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
cd /d "%~dp0"
if not exist out mkdir out
ml64 /nologo /c /Fo out\stubs.obj stubs.asm || exit /b 1
cl /nologo /c /O2 /MT /EHsc /std:c++17 /W3 /DNDEBUG /DWIN32_LEAN_AND_MEAN /Fo:out\proxy.obj proxy.cpp || exit /b 1
link /nologo /DLL /OUT:out\d3d12.dll /DEF:d3d12.def out\proxy.obj out\stubs.obj kernel32.lib user32.lib || exit /b 1
echo built out\d3d12.dll
