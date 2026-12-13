@echo off
rem Boots kittix.iso in a QEMU virtual machine (nothing is installed on this PC).
rem   run-vm.bat          UEFI firmware, like a modern PC
rem   run-vm.bat bios     old-style BIOS boot
rem Builds the ISO first if there isn't one (run build.bat to rebuild after changes).
setlocal
cd /d "%~dp0"

set "QEMU_DIR=C:\Program Files\qemu"
if not exist "%QEMU_DIR%\qemu-system-x86_64.exe" (
    for %%q in (qemu-system-x86_64.exe) do set "QEMU_DIR=%%~dp$PATH:q"
)
if not exist "%QEMU_DIR%\qemu-system-x86_64.exe" (echo QEMU not found: install it from qemu.org. & pause & exit /b 1)

set "PY=python"
where py >nul 2>nul && set "PY=py -3"
if exist kittix.iso goto run
%PY% build.py --iso --no-run
if errorlevel 1 (echo. & echo BUILD FAILED - see messages above. & pause & exit /b 1)

:run

rem ps/2 keyboard and mouse (usb in UEFI qemu sits above 4 GB, out of kittix's reach), an
rem e1000 network card on qemu's built-in NAT (port 8080 here reaches kittix's `remote` server:
rem http://localhost:8080), the spare disk for trying installtod/mkkfs, and the pictures folder
rem as a fat32 disk for the photos app
set "ARGS=-m 2G -vga std -cdrom kittix.iso -boot d -nic user,model=e1000,hostfwd=tcp:127.0.0.1:8080-:80"
if exist test_target.img set "ARGS=%ARGS% -drive file=test_target.img,format=raw,if=ide"
%PY% tools\makefat.py pictures pictures.img >nul
if exist pictures.img set "ARGS=%ARGS% -drive file=pictures.img,format=raw,if=ide"

if /i "%~1"=="bios" (
    "%QEMU_DIR%\qemu-system-i386.exe" %ARGS%
) else (
    "%QEMU_DIR%\qemu-system-x86_64.exe" %ARGS% -drive "if=pflash,format=raw,readonly=on,file=%QEMU_DIR%\share\edk2-x86_64-code.fd"
)
if errorlevel 1 pause
