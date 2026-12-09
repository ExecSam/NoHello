@echo off
rem Runs the testhost against the NOHELLO_TESTHOST build of the CP, unelevated.
rem   run_testhost.cmd <scratch-data-dir> [python.exe] [cycles]
setlocal EnableExtensions
set "HERE=%~dp0"
if "%~1"=="" (echo usage: run_testhost.cmd ^<data-dir^> [python.exe] [cycles] & exit /b 2)
set "DATADIR=%~f1"
set "PY=%~2"
if "%PY%"=="" for /f "delims=" %%P in ('py -3 -c "import sys;print(sys.executable)" 2^>nul') do set "PY=%%P"
if "%PY%"=="" (echo python not found; pass it as arg 2 & exit /b 2)
set "CYCLES=%~3"
if "%CYCLES%"=="" set "CYCLES=5"
if not exist "%DATADIR%" mkdir "%DATADIR%"
set "INI=%DATADIR%\test.ini"
> "%INI%" echo [NoHello]
>>"%INI%" echo Username=%USERNAME%
>>"%INI%" echo Domain=.
>>"%INI%" echo Password=Fake-Test-Passw0rd!
>>"%INI%" echo PythonExe=%PY%
>>"%INI%" echo EnginePath=%HERE%fake_engine.py
>>"%INI%" echo TimeoutSec=5
>>"%INI%" echo Enabled=1
>>"%INI%" echo DataDir=%DATADIR%
"%HERE%..\bin\x64\Release\testhost.exe" "%HERE%..\bin\x64\Release\NoHelloCP_test.dll" "%INI%" %CYCLES%
exit /b %ERRORLEVEL%
