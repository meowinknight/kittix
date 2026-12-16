# install-windows.ps1 - installs kittix next to windows on a uefi pc.
#
# copies limine (the bootloader) and kittix.bin into \EFI\limine on the efi system partition
# and adds a "Kittix" entry to the firmware boot menu. windows stays the default: pick Kittix
# from the boot menu (f12 on thinkpads). nothing else on the disk is touched.
#
# run from the repo folder in an ADMINISTRATOR powershell, after `python build.py --iso --no-run`:
#     powershell -ExecutionPolicy Bypass -File .\tools\install-windows.ps1
# undo everything:
#     powershell -ExecutionPolicy Bypass -File .\tools\install-windows.ps1 -Uninstall
param([switch]$Uninstall)
$ErrorActionPreference = 'Stop'

$me = [Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()
if (-not $me.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) { throw 'run this in an administrator PowerShell' }
if ($env:firmware_type -ne 'UEFI') { throw 'this PC boots in legacy BIOS mode; boot kittix from the USB stick instead' }

$repo = Split-Path -Parent $PSScriptRoot
$efi = Join-Path $repo 'iso_root\EFI\BOOT\BOOTX64.EFI'
$kernel = Join-Path $repo 'kittix.bin'
if (-not $Uninstall -and -not ((Test-Path $efi) -and (Test-Path $kernel))) { throw 'build first: python build.py --iso --no-run' }

# mount the efi system partition on a free drive letter
$letter = ([char[]](90..71) | Where-Object { -not (Test-Path "${_}:\") } | Select-Object -First 1)
if (-not $letter) { throw 'no free drive letter to mount the EFI system partition' }
$esp = "${letter}:"
mountvol $esp /S
if ($LASTEXITCODE -ne 0) { throw 'could not mount the EFI system partition' }
try {
    $dir = "$esp\EFI\limine"
    $idFile = "$dir\kittix-bcd-id.txt"
    if ($Uninstall) {
        if (Test-Path $idFile) {
            $id = (Get-Content $idFile).Trim()
            bcdedit /delete $id | Out-Null
            Write-Host "removed boot entry $id"
        }
        if (Test-Path $dir) { Remove-Item -Recurse -Force $dir; Write-Host "removed $dir" }
        Write-Host 'kittix uninstalled.'
        return
    }

    New-Item -ItemType Directory -Force $dir | Out-Null
    Copy-Item $efi "$dir\BOOTX64.EFI" -Force
    Copy-Item $kernel "$dir\kittix.bin" -Force
    Copy-Item (Join-Path $repo 'desktop.kpkg') "$dir\desktop.kpkg" -Force
    "timeout: 3`n`n/Kittix`n    protocol: multiboot`n    path: boot():/EFI/limine/kittix.bin`n    module_path: boot():/EFI/limine/desktop.kpkg`n" |
        Set-Content -Encoding ascii "$dir\limine.conf"

    # the project's pictures folder, for kittix's photos app. the efi partition is small (often 100 mb):
    # copy what fits, keeping 8 mb free, and mirror the folder (pictures removed here go there too)
    $pics = Join-Path $repo 'pictures'
    if (Test-Path "$dir\pictures") { Remove-Item -Recurse -Force "$dir\pictures" }
    $files = @(Get-ChildItem $pics -File -ErrorAction SilentlyContinue | Where-Object { $_.Extension -match '^\.(jpe?g|png)$' })
    if ($files.Count) {
        New-Item -ItemType Directory -Force "$dir\pictures" | Out-Null
        $free = (New-Object System.IO.DriveInfo "$esp\").AvailableFreeSpace - 8MB
        $copied = 0; $skipped = 0
        foreach ($f in $files) {
            if ($f.Length -le $free) { Copy-Item $f.FullName "$dir\pictures\" -Force; $free -= $f.Length; $copied++ } else { $skipped++ }
        }
        Write-Host "pictures: copied $copied to the efi partition" -NoNewline
        if ($skipped) { Write-Host ", $skipped did not fit (it is small: shrink them, or use fewer)" } else { Write-Host '' }
    }

    if (Test-Path $idFile) {
        Write-Host "updated kittix in $dir (boot entry already exists)"
    } else {
        # a copy of the windows boot manager's firmware entry, pointed at limine instead
        $out = bcdedit /copy '{bootmgr}' /d 'Kittix'
        $id = [regex]::Match(($out -join ' '), '\{[0-9a-fA-F-]{36}\}').Value
        if (-not $id) { throw "bcdedit did not create an entry: $out" }
        bcdedit /set $id path '\EFI\limine\BOOTX64.EFI' | Out-Null
        bcdedit /set '{fwbootmgr}' displayorder $id /addlast | Out-Null
        Set-Content -Encoding ascii $idFile $id
        Write-Host "installed kittix to $dir and added boot entry $id"
    }
    Write-Host 'reboot, press F12 (thinkpad) for the boot menu and pick Kittix. secure boot must be off.'
} finally {
    mountvol $esp /D
}
