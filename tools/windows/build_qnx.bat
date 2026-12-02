@echo off
rem Build VacuumSeed for QNX 8.0 on a Windows host.
rem Assumes QNX SDP 8.0 in %USERPROFILE%\qnx800 (the QNX Software Center default).
setlocal
cd /d "%~dp0\..\.."
call "%USERPROFILE%\qnx800\qnxsdp-env.bat" > nul
make QNX=1 ARCH=x86_64 > build_qnx.log 2>&1
echo make exit code %ERRORLEVEL% >> build_qnx.log
type build_qnx.log
