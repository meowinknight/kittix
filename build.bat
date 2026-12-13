@echo off
rem Windows entry point: builds kittix.iso, then installs Kittix to this PC's EFI partition
rem (boot it with F12 -> Kittix). Requires Python 3 plus LLVM, NASM, xorriso, Limine on PATH.
rem See README.md for install steps. Extra arguments go to build.py.
where py >nul 2>nul
if %errorlevel%==0 (py -3 "%~dp0build.py" --iso --no-run %*) else (python "%~dp0build.py" --iso --no-run %*)
if errorlevel 1 (echo. & echo BUILD FAILED - see messages above. & pause & exit /b 1)

rem installing touches the EFI partition, which needs admin: ask for it if we don't have it
net session >nul 2>nul
if %errorlevel%==0 (
    powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0tools\install-windows.ps1"
) else (
    rem the elevated window closes when done, so it pauses on failure and hands back the exit code
    powershell -NoProfile -Command "$p = Start-Process powershell -Verb RunAs -Wait -PassThru -ArgumentList '-NoProfile','-ExecutionPolicy','Bypass','-Command','try { & ''%~dp0tools\install-windows.ps1'' } catch { $_; pause; exit 1 }'; exit $p.ExitCode"
)
if errorlevel 1 echo. & echo INSTALL FAILED - see messages above.
pause
