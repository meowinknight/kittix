# kittix 1.0: acceptance report

all tests ran in qemu (bios and uefi) on throwaway disk images; details and how to repeat them are in
[tests/README.md](tests/README.md). **no test in this report ran on physical hardware.**

- [x] boots independently
- [x] has a functioning graphical desktop
- [x] supports isolated userspace applications
- [x] has reliable persistent storage
- [x] has networking and a browser
- [x] has its own working package manager
- [x] can install and update software from its own repository
- [x] can compile and run its own programs

## 1. boots independently

- **implementation:** a multiboot kernel loaded at 16 mb. limine boots it from the iso (bios and
  uefi); on uefi the kernel draws into the firmware framebuffer. `build.bat` installs it to a pc's
  efi partition. `installtod` writes kittix's own one-sector bootloader and the kernel to a whole disk
  (bios); since 1.0.1 that loader reads the kernel straight to 16 mb in unreal mode.
- **files:** `src/boot.s`, `linker.ld`, `src/mbr_boot.asm`, `src/kernel.c` (`cmd_installtod`), `limine.conf`,
  `build.py`, `build.bat`, `tools/install-windows.ps1`
- **tests:** bios iso with storage; uefi iso without disk or network; uefi with storage; installtod to a
  blank image, boot from it alone, add storage on a second disk, reboot.
- **results:** all pass after one fix (installtod disks didn't boot: the loader staged the ~960 kb
  kernel below 1 mb, over video memory).
- **limits:** installtod: bios only, first ide disk. the efi install (`build.bat`) was not re-tested
  for 1.0.1.

## 2. graphical desktop

- **implementation:** a window manager in the kernel: windows, dock, applications menu, four
  desktops, file manager, notepad, photos, control center, task manager, notifications.
- **files:** `src/wm.c`, `src/gfx.c`, `src/input.c`, `src/usb.c`
- **tests:** used throughout every test below (login, menus, terminals, browser, packages window).
- **results:** pass.
- **limits:** no unicode font; software drawing only; one cpu core.

## 3. isolated userspace applications

- **implementation:** programs run in ring 3 with paging, 16 mb each, up to 16 at once; the kernel
  checks every system call's pointers; a timer preempts busy programs.
- **files:** `src/prog.c`, `src/syscalls.h`, `programs/kittix.h`, `tests/repo/src/kxtest/kxtest.c`
- **tests:** null, kernel and cross-program memory access; bad pointers, strings, system call numbers
  and window buffers; 11 mb allocation; an endless loop next to two busy programs; task manager end;
  closing a gui program's window.
- **results:** all pass; every crash stopped only the program.
- **limits:** 16 mb per program; no threads, no shared memory.

## 4. reliable persistent storage

- **implementation:** kittix storage: a superblock and two save slots, each with a header and crc-32;
  a save goes into the older slot. damaged saves fall back to the other one and say so; if both are
  damaged, nothing is saved over them.
- **files:** `src/kfs.c`, `src/disk.c`, `tests/kfs_tool.py`
- **tests:** power off after changes; each damage case of kfs_tool; write errors; a full disk; a
  2 mb disk.
- **results:** all pass after fixes (recovery was silent; with both saves damaged it overwrote them;
  a storage from another version was ignored silently).
- **limits:** the whole tree is kept in ram and every save rewrites it; a power off inside a save was
  simulated, not caught live (saves take milliseconds).

## 5. networking and a browser

- **implementation:** e1000 and rtl8125 drivers, dhcp, dns, tcp, tls 1.2 through bearssl with
  mozilla's roots, an html/css renderer and a javascript interpreter written for kittix.
- **files:** `src/net.c`, `src/tls.c`, `src/ca_roots.c`, `src/wm.c` (browser), `src/js.c`,
  `src/js_lib.c`, `tests/web/`, `tests/js/`
- **tests:** dhcp, ping, dns; https://example.com; bad certificates; the javascript test page; no card
  and no link; remote desktop with right and wrong pins; 136 engine checks on the host.
- **results:** all pass after two fixes (page scripts' top-level functions weren't on `window`,
  which broke `element.addEventListener` on every page; a list item's parent was wrong).
- **limits:** no wi-fi; no `fetch`; a subset of javascript and css; non-latin text shows as `?`.

## 6. its own package manager

- **implementation:** `pkg`: `.kpkg` packages ([docs/kpkg.md](docs/kpkg.md)), all-or-nothing installs
  checked before writing, dependencies, removal, verify, `pkg make`; a packages window with search,
  install, remove, update buttons, download progress and results.
- **files:** `src/pkg.c`, `src/wm.c` (packages window), `docs/kpkg.md`, `tools/make_test_cases.py`
- **tests:** every broken package in `tests/repo`; cycles and missing dependencies; collisions with
  built-in commands and with file/folder paths; power off during and after an install; a full disk;
  the window's search, update and progress; packaging and installing a program compiled in kittix.
- **results:** all pass after fixes (built-in command hijack, a misleading error and a late failure
  for file/folder collisions, no room check against storage, no `>>` in the shell).
- **limits:** the desktop waits while pkg runs; packages hold 32-bit kittix programs and data only.

## 7. install and update from its own repository

- **implementation:** `repo.db` signed with ecdsa p-256; the public key is built in; downloads over
  https must match the signed size and sha-256. `pkg update` / `upgrade` and the login notice.
- **files:** `src/pkg.c`, `build.py` (`--repo`), `tools/ecdsa_p256.py`, `repository/`, `tests/repo/`
- **tests:** the full workflow from the brief on the official repository (refresh, search hello,
  install hello, hello, list, upgrade, remove hello, reboot, verify) for 1.0; for 1.0.1 an update from
  0.9 to 1.0 through the window, and every refresh failure (http, bad name, 404, no answer, no link).
- **results:** pass; a failed refresh keeps the previous list.
- **limits:** the system itself is not a package: a new kittix version means a new iso.

## 8. compiles and runs its own programs

- **implementation:** `cc`, a one-pass c compiler running inside kittix that writes kittix programs
  directly.
- **files:** `programs/cc.c`, `programs/samples/`
- **tests:** `cc cc.c -o cc1; ./cc1 cc.c -o cc2; cmp cc1 cc2`; the second-stage compiler builds and
  runs hello.c; a program written in the shell, compiled, packaged and installed.
- **results:** cc1 and cc2 identical (44456 bytes); all pass.
- **limits:** no floats, unions, switch, function pointers or macros with arguments.
