@echo off
rem Builds NoHelloCP.dll (shipping), NoHelloCP_test.dll (NOHELLO_TESTHOST) and testhost.exe.
rem Release, x64, /MT static CRT (LogonUI must not need a VC++ runtime), /W4 /WX.
setlocal EnableExtensions
set "HERE=%~dp0"
set "VCVARS="
if exist "%ProgramFiles%\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" set "VCVARS=%ProgramFiles%\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
if not defined VCVARS if exist "%ProgramFiles(x86)%\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" set "VCVARS=%ProgramFiles(x86)%\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
if not defined VCVARS for %%E in (Community Professional Enterprise) do if not defined VCVARS if exist "%ProgramFiles%\Microsoft Visual Studio\2022\%%E\VC\Auxiliary\Build\vcvars64.bat" set "VCVARS=%ProgramFiles%\Microsoft Visual Studio\2022\%%E\VC\Auxiliary\Build\vcvars64.bat"
if not defined VCVARS (echo ERROR: vcvars64.bat for VS 2022 not found & exit /b 1)

call "%VCVARS%" >nul || (echo ERROR: vcvars64 failed & exit /b 1)

set "OUT=%HERE%bin\x64\Release"
set "OBJ=%HERE%obj\x64\Release"
for %%D in ("%OUT%" "%OBJ%\ship" "%OBJ%\test" "%OBJ%\host") do if not exist "%%~D" mkdir "%%~D"

set "CFLAGS=/nologo /c /std:c++17 /W4 /WX /permissive- /EHsc /O2 /MT /GS /guard:cf /sdl /Zi /utf-8 /DUNICODE /D_UNICODE /DWIN32 /D_WINDOWS /DNDEBUG /D_WIN32_WINNT=0x0A00"
set "LFLAGS=/nologo /DEBUG /OPT:REF /OPT:ICF /DYNAMICBASE /NXCOMPAT /HIGHENTROPYVA /GUARD:CF /MACHINE:X64"
set "LIBS=advapi32.lib secur32.lib ole32.lib user32.lib gdi32.lib uuid.lib kernel32.lib"
set "SRCS="%HERE%Dll.cpp" "%HERE%NoHelloProvider.cpp" "%HERE%NoHelloCredential.cpp" "%HERE%helpers.cpp""

echo [rc] resource.rc
pushd "%HERE%"
rc /nologo /fo "%OBJ%\resource.res" resource.rc || (popd & exit /b 1)
popd

echo [cl] NoHelloCP.dll (shipping)
cl %CFLAGS% /Fo"%OBJ%\ship\\" /Fd"%OBJ%\ship\vc.pdb" %SRCS% || exit /b 1
link %LFLAGS% /DLL /DEF:"%HERE%NoHelloCP.def" /OUT:"%OUT%\NoHelloCP.dll" /PDB:"%OUT%\NoHelloCP.pdb" "%OBJ%\ship\*.obj" "%OBJ%\resource.res" %LIBS% || exit /b 1

if /i "%~1"=="ship" goto :done

echo [cl] NoHelloCP_test.dll (NOHELLO_TESTHOST - never deploy)
cl %CFLAGS% /DNOHELLO_TESTHOST /Fo"%OBJ%\test\\" /Fd"%OBJ%\test\vc.pdb" %SRCS% || exit /b 1
link %LFLAGS% /DLL /DEF:"%HERE%NoHelloCP.def" /OUT:"%OUT%\NoHelloCP_test.dll" /PDB:"%OUT%\NoHelloCP_test.pdb" "%OBJ%\test\*.obj" "%OBJ%\resource.res" %LIBS% || exit /b 1

echo [cl] testhost.exe
cl %CFLAGS% /Fo"%OBJ%\host\\" /Fd"%OBJ%\host\vc.pdb" "%HERE%testhost\testhost.cpp" || exit /b 1
link %LFLAGS% /SUBSYSTEM:CONSOLE /OUT:"%OUT%\testhost.exe" /PDB:"%OUT%\testhost.pdb" "%OBJ%\host\testhost.obj" %LIBS% || exit /b 1

:done
echo Build OK: %OUT%
exit /b 0
