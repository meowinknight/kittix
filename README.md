# Kittix

Small 32-bit x86 hobby OS (multiboot kernel, optional Limine ISO).

## Kittix 2.0

2.0 finishes the first two stages of [ROADMAP.md](ROADMAP.md). the desktop got a clipboard, drag and drop,
file search, remembered windows and icons, shortcuts you choose, screenshots and better notifications; the ide got
tabs, find and replace, completion, projects, a terminal, search in files and clearer compiler errors; and there
are `git`, help inside kittix (`about:help`), browser history, keyboard layouts, setting the clock, a time zone,
accent colours, startup applications, mouse acceleration, and restart and shut down. tested in qemu, not on a real pc.

## Kittix 1.0

kittix 1.0 is a small operating system that boots on its own, runs a graphical desktop, keeps your
files, gets online, compiles its own programs and installs software from its own signed repository:

- boots on its own: bios or uefi, from the iso or installed to the efi partition (`build.bat`), or
  to a whole disk with its own boot sector (`installtod`, bios only)
- a graphical desktop: windows, a dock, an applications menu, files, notepad, photos, games. it is a
  separate program (the package `desktop`), not part of the kernel: take it away and kittix is a text system
- programs run apart from the kernel: each in its own paged memory, checked at every system call
- keeps your files: kittix storage on a partition (`mkkfs`, `sync`), saved with checksums in two copies
- networking and a web browser: dhcp, dns, tcp, https with certificate checks, html, css and javascript
- compiles its own programs: `cc hello.c -o hello`, and the compiler compiles itself
- its own package manager, `pkg`, with a desktop window (applications > packages)
- installs and updates software from its own signed online repository (`repository/` in this repo)

how it was tested, and what passed, is in [tests/README.md](tests/README.md); the checklist for
each objective is in [REPORT.md](REPORT.md). the package format is specified in
[docs/kpkg.md](docs/kpkg.md). what comes next is in
[ROADMAP.md](ROADMAP.md). every test ran in qemu (bios and uefi); none of the 1.0 tests ran on
physical hardware.

## Windows (native, no WSL/MSYS2)

Install once, in PowerShell:

    winget install Python.Python.3.12
    winget install LLVM.LLVM
    winget install NASM.NASM
    winget install SoftwareFreedomConservancy.QEMU

Open a NEW terminal, then in this folder:

    python build.py

It builds `kittix.bin` and boots it directly in QEMU with a blank 256 MB disk
(`test_target.img`) for testing installtod. The script also looks in the default install
folders, so PATH edits are usually unnecessary.

On Windows, `build.bat` builds `kittix.iso` and installs Kittix to this PC's EFI partition.
`run-vm.bat` boots `kittix.iso` in a QEMU virtual machine with UEFI firmware, without installing
anything; `run-vm.bat bios` boots it the old BIOS way. Both scripts work with a double-click.

## Optional: bootable ISO

    python build.py --iso

Needs xorriso (MSYS2: `pacman -S xorriso`) and a Limine binary release unpacked into
`.\limine` or pointed to by `LIMINE_DIR`.

## UEFI

The ISO boots on UEFI machines too (Limine's `BOOTX64.EFI`). UEFI has no text mode, so the
kernel asks Limine for a framebuffer and draws its 80x25 console into it, scaled up and
centred. `wm` then runs at the firmware's screen size (no live resolution change; screens
bigger than 1920x1080 show a centred 1920x1080 desktop). BIOS boots still use real text mode
(`textmode: yes` in `limine.conf`).

    python build.py --uefi

builds the ISO and boots it in qemu's bundled 64-bit UEFI firmware. The kernel now loads at
16 MB instead of 1 MB, because UEFI firmware often reserves memory below that. The default run
boots `kittix-qemu.bin`, a copy with the framebuffer request cleared, since qemu's `-kernel`
loader refuses it.

## Linux / macOS

Install clang, lld, nasm, qemu, python (plus xorriso + limine for `--iso`), then
`./build.sh`.

## kernel and desktop are separate

like linux, kittix is a kernel, and a desktop is something you add. `kittix.bin` is the kernel with the text
shell, drivers, files, network and `pkg`: no windows, fonts, browser or image decoders in it. started by itself
it asks for a login on the text screen and gives you the shell. the desktop is one program, `/usr/bin/desktop`,
from the package `desktop` (source in `desktop/`). it runs in user mode like any program and reaches the kernel
only through system calls, so if it crashes you are back at the text shell.

- the iso and `build.bat` put the desktop's package next to the kernel (`desktop.kpkg`, a multiboot module);
  the kernel installs it at boot when it is missing or older. without storage that happens at every boot.
- `sudo pkg remove desktop` gives you the kernel alone; it stays removed until a newer one comes with the iso.
  `sudo pkg refresh` and `sudo pkg install desktop` bring it back, and `wm` starts it.
- it updates by itself, like every package: `sudo update`.
- coming from 1.0.9 or older through `sudo update`, you get only the new kernel: install the desktop once with
  the two commands above (a text login says so too). `build.bat` and the iso have both.
- whole-disk installs (`installtod`) have only the kernel: install the desktop the same way.
- the desktop needs 192 mb of ram (scripts in web pages 384 mb). with less you get the text shell.
- other desktops can take its place: see window managers below.

## desktop (`wm`): graphics + mouse

**desktop extras.** drag a window to the left or right screen edge to fill that half, or to the
top to maximize (a blue preview shows where it lands). hold alt and press tab to pick a window
from live thumbnails; let go of alt to switch. click the clock for a calendar (< and > change the
month). right-click the desktop for a quick menu (terminal, files, photos, wallpaper, tile, task
manager). the scroll wheel scrolls the file manager, web pages and the photos grid. small
notifications show at the top right (welcome, wallpaper changed, phone connected). the
applications menu has two new apps: a **calculator** (mouse or keyboard: digits, + - * / = ,
backspace, esc clears; 6 decimals) and a **task manager** (uptime, memory, every window with an
"end" button; click a row to jump to it).

**photos.** the photos app (desktop icon or applications menu) shows the .jpg and .png pictures
it finds on fat partitions (the top folder, `/pictures`, and `/EFI/limine/pictures`): a grid of
thumbnails, click one to see it big (arrow keys: next / previous), and "set as wallpaper" (also
on the login screen; "cat wallpaper" goes back). put pictures in this project's `pictures` folder:
`build.bat` copies what fits onto the efi partition (it is small, often 100 mb), `run-vm.bat`
gives them to the vm as a disk (`tools/makefat.py`). phone photos are turned the right way up
(exif). baseline jpeg only, not progressive; up to about 30 megapixels.

**phone remote.** type `remote` in a terminal: it prints an address and a 6-digit pin. open the
address in a phone's browser on the same network, enter the pin, and the page shows the desktop
live: tap to click, drag to drag, type in its text box (plus esc, tab, enter, arrows). it only
works while the desktop runs; `remote off` stops it, and 20 wrong pins lock it until you run
`remote` again. in `run-vm.bat`'s vm, open http://localhost:8080 on this pc instead.

when graphics are available, kittix boots to a graphical login screen (the wallpaper, a big clock,
the cat, a user name and a password field and a log in button: click a field or use tab / enter to
move between them, enter or the button logs in, esc clears). logging in opens the desktop. without graphics it asks at the text `login:` prompt instead.

all text is smooth (anti-aliased): lato for the desktop, cascadia mono for terminals. both are under
the sil open font license (`assets/fonts`); `tools/makefont.ps1` turns them into `desktop/font_data.h`.

from the text console, run `wm` (or `wm 1920x1080`, any `WxH` from 640x480 up to 1920x1080 that fits video memory; the last size used is remembered). it switches the display to 32-bit colour and starts a
a dark, modern xfce-style desktop: a top panel (the kittix cat opens the applications menu,
then one button per window, a desktop switcher, the clock and the user), a teal wallpaper
with the cat, launcher icons on the left, windows with round corners and soft shadows, and a
see-through dock at the bottom (show desktop, terminal,
files, web browser, control center, notepad). leaving it (F10 or applications > logout) puts
the normal text console back. the cat picture is `assets/cat.jpg`; `desktop/cat_logo.h` is made from it.

the gui uses a bochs-vbe display when there is one (qemu's default `-vga std`, which
`build.py` uses, bochs, virtualbox). on real hardware it falls back to the video bios (vesa vbe
via int 10h), so boot in legacy bios / csm mode, not uefi; the size must be one the bios
offers in 32-bit colour (1024x768 almost always is). booted through uefi, it uses the
framebuffer the firmware set up (see the uefi section above). in the qemu window, click once to capture the mouse and press
ctrl+alt+g to release it.

### the file system

the vfs lives in memory. without kittix storage (below) it is rebuilt at every boot. boot creates:

```
/            bin  boot  dev  etc  home  mnt  root  sbin  tmp  usr  var
/etc         hostname  os-release  motd  issue  passwd (generated, no passwords)
/dev         one file per detected ata disk (model + size)
/home/<name> one home per user, made by `sudo useradd`; root's is /root
/usr         bin  share            /var   log (boot.log)  tmp
```

paths work in every command and the file manager: absolute (`/etc/motd`), relative (`docs/a`, `../x`)
and `~` (your home). the prompt shows `~` at home and `/` at the root. you start in your home after login.

- `ls [path]`, `cd [path]` (no path = home), `cat`, `rm`, `touch`, `mkdir [-p] <path>`
- `tree [path]` draws a directory tree, `mv <from> <to>` moves/renames, `cp <from> <to>` copies a file or a folder
- the top-level system folders (and homes) can't be removed, renamed or moved by anyone
- superusers may change anything else; normal users may only create/edit/delete inside their home and `/tmp`
  (shell, `>` redirection, viw, notepad and the file manager all obey this)

### keeping files across reboots (kittix storage)

give kittix a partition once and it keeps every file, folder and user there: saved after every
shell command and every few seconds in the desktop (only when something changed), loaded at boot.
`/tmp` and `/dev` still start fresh. ide disks (qemu, vms) and nvme ssds (most laptops) work.

1. `lsblk` lists disks and partitions, e.g. `nvme0p4: 1024 MB, basic data`
2. `sudo mkkfs nvme0p4` erases that partition and makes it kittix storage (type the name again to confirm)
3. `sync` saves right away and says how much was written

on a laptop that also runs windows: in Disk Management, shrink a volume, create a new partition in
the freed space and pick "do not format". 64 MB is plenty. mkkfs refuses anything that looks formatted
(ntfs, fat, exfat, bitlocker, ext, luks, a partition table) and the efi, microsoft-reserved and
recovery partitions. a blank disk with no partition table (like a fresh qemu image) can be used whole.

each save goes into the older of two copies and is checked with a crc, so losing power mid-save
keeps the previous save. passwords are stored as salted sha-256 hashes, never as text.

### networking (`ping`, web browser)

`ping <ip or name> [count]`, e.g. `ping 1.1.1.1` or `ping google.com`. the first network use brings
the card up and gets an address and dns server by dhcp. in the desktop kittix keeps answering arp and
pings sent to it the whole time (in the text shell only while it waits for an answer). names are looked
up with a random port and id each time, kept for as long as the answer allows (30 s to 10 min), and if
the router's dns server stays quiet kittix asks 1.1.1.1, then 8.8.8.8. needs a wired intel e1000-family card (qemu's default, the onboard
ethernet of many laptops) or a realtek rtl8125 (2.5 gbe on many desktop boards). no wi-fi.

the desktop has a **web browser** (desktop icon, the dock, or the applications menu): type an address or words to search
for, press enter, click blue links, `<` goes back. http and https both work: https uses
[bearssl](https://bearssl.org) (tls 1.2, in `third_party/bearssl`) and checks every site's certificate
against mozilla's list of trusted authorities (`third_party/certs/cacert.pem`, from curl.se; build.py
turns it into `src/ca_roots.c`, so replace that file to update the list). searches go to
[duckduckgo](https://html.duckduckgo.com/html/)'s version without javascript; clicking a result goes
straight to the site.
pages run their **javascript** with kittix's own interpreter (`desktop/js.c`, `desktop/js_lib.c`, written from scratch,
no outside code): scripts can read and change the page (getElementById, querySelector, innerHTML, classList,
style, createElement, ...), handle clicks, keys and form submits, and use timers and localStorage. numbers are
fixed point (about 6 digits after the point), scripts see all sizes as 0, there is no canvas, and scripts
can't fetch from the network. `about:console` shows what scripts logged and their errors. scripts need 384 mb of ram.
pages load in the background (the desktop keeps running) and may use all free ram. jpeg images are
shown, and png; other formats (gif, webp, svg) show their alt text.
pages are laid out with real fonts, sizes and colours: margins, borders, backgrounds, tables, floats, flex rows,
grids (with named areas), and boxes that scroll by themselves (mouse wheel over them). styles come from tags, style="" attributes, `<style>` blocks
and up to 24 linked `.css` files. selectors can use tags, `.class`, `#id`, `[attr]`, `:not()`, `:first-child`, inside (`div p`)
and directly inside (`ul > li`), and `var()` works; rules with `+`, `~` or other pseudo-classes are skipped.
`@media` sees the width of the window when the page was loaded. western european letters show; other scripts show as `?`.
cookies are kept until kittix restarts and only go back to the site that set them.
the buttons left of the address are back, forward, reload, the start page (it lists your bookmarks) and
bookmark (kept in `~/bookmarks.txt`). `about:history`, also a link on the start page, lists the pages you opened, the newest first
(kept in `~/history.txt`, about 32 kb of them), and can forget them. ctrl+f finds words in the page (enter = next), ctrl+l goes to the
address, ctrl+r reloads, ctrl+d bookmarks. forms work: click a field (or press tab) and type, enter or a button sends it; checkboxes,
radio buttons and dropdowns. plain http:// sends form data unencrypted;
https:// encrypts it.

### date and time

`date` shows the pc's clock and `sudo date 2026-12-17 14:30` sets it (other systems on the pc use the same clock). the
desktop can show another time zone: control center > information.

### restart and shut down

applications > restart and > shut down, or `reboot` and `shutdown` in a terminal. both save everything to kittix storage first
(if there is one) and stop when that fails; `reboot now` and `shutdown now` go on anyway. where acpi can't turn the pc off,
kittix says so: hold the power button then.

### help

applications > help (or `about:help` in the web browser) shows this text inside kittix, from "desktop" on, with a list of
its chapters; it needs no network. ctrl+f finds words in it. in a terminal, `help -C` lists the commands.

### ide

applications > ide, or double-click a `.c` or `.h` file: a code editor for c with line numbers, colours,
auto-indent, undo and find. **run** saves, compiles with `cc` and starts the program in a terminal; if there is
an error, the cursor goes to its line. keys: ctrl+s save, ctrl+b build, ctrl+r run, ctrl+z undo, ctrl+f find, ctrl+h find and replace,
ctrl+g search every text file in the open file's folder and below (enter: next result, or click one; build errors can be clicked too),
ctrl+o open (up to 8 files, each in a tab), ctrl+w close a tab, ctrl+tab next tab,
ctrl+o open (type a path, enter; a new name makes a new file). closing the window keeps the text. one file at
a time. (in the text console, `viw` is the editor.)

### copy and paste

ctrl+c copies, ctrl+x cuts, ctrl+v pastes and ctrl+a selects everything, with one clipboard for all windows.
select text by dragging the mouse in notepad, the ide, a terminal or a web page, or with shift + the arrow keys (home, end, pgup, pgdn)
in notepad and the ide. in a box with one line (address, search, file name, the command you are typing) nothing needs selecting: copy
and cut take the whole box. pasting several lines into such a box or a terminal's command line puts them on one line and never presses
enter for you. a program running in a terminal gets pasted text as typed keys, up to 1000 characters.

### hex viewer

applications > hex viewer, the "hex" button in the file manager, or double-click a file that isn't text: shows
the bytes of any file, read-only. type a path to open it, or a hex offset to jump there, then press enter.
click a byte or use the arrow keys to see its value as 8, 16 and 32 bits.

### games

two games on the desktop and in the applications menu. **snake**: arrow keys steer, eat the red squares, don't hit
the walls or yourself; p pauses, enter starts again. **mines**: click to open a square, right-click to
mark a mine; numbers count the mines next to a square; enter starts a new game. best scores last
until you log out.

### mouse

| action | what it does |
|--------|--------------|
| click a window | focus + raise it |
| drag a title bar | move the window |
| drag an edge or corner | resize (cursor changes shape) |
| double-click a title bar | maximize / restore |
| title bar buttons | minimize, maximize, close |
| taskbar button | raise a window; click the focused one to minimize; click a minimized one to restore |
| double-click a desktop icon | launch terminal / file manager / control center / notepad |
| drag a desktop icon | move it (remembered); right-click the desktop > line up icons puts them back |
| the cat (applications), dock | open the menu, start programs |
| desktop switcher (4 boxes, top right) | switch virtual desktop |
| control center sidebar | pick a page |
| notepad [save] button / ctrl+s | save to the file it was opened from (or `~/note.txt` for a new note) |
| control center > display | click a resolution button to change the screen size live |

windows open where the last one of their kind was, at the same size (maximized too), also after a restart if there is
kittix storage.

notifications show at the top right for 5 seconds (10 if a click on them opens something) and stay while the mouse is
on them; the x closes one. the latest six are listed under the calendar (click the clock).

### file manager (F12, or the folder launcher)

folder tree on the left, icon or list view on the right, toolbar: up, home, new dir, new file, rename, delete, view, hex, find.
find (ctrl+f) lists everything with those letters in its name, in this folder and all folders below it, as you type.
properties (ctrl+p or the right-click menu) says what a file, a folder or a selection is, how big it is with
everything in it, and what you may do with it.
ctrl + click, shift + click, a box drawn around files, ctrl+a or shift + arrows select several; esc selects none.
ctrl+c, ctrl+x and ctrl+v copy, cut and paste files and whole folders between folders and windows (a name that is
taken gets a number: `a-2.txt`), and so does the right-click menu; pasted into a text window they are paths.
files can be dragged: onto a folder or another file manager window moves them (hold ctrl to copy), onto a terminal types
their paths, onto notepad, the ide or the hex viewer opens them; esc cancels.
double-click opens a folder, a `.c` file in the ide, a file that isn't text in the hex viewer, others in notepad. keys: arrows, home/end, pgup/pgdn, enter = open, backspace = up,
delete = delete (asks to confirm). deleting something other windows are using is safe: they fall back to `/` or
show "(file was deleted)".

### keyboard

`keyboard` lists the layouts (us, uk, de, fr, es, dvorak) and `sudo keyboard de` chooses one, also for the next boot. the right
alt types the third character of a key where the layout has one. letters with marks can't be typed yet, and passwords are
typed with the new layout too.

the keys for windows and programs can be changed in control center > shortcuts (F1 to F12 except F10, or ctrl+alt and a
letter). these are the ones it starts with:

| key | action |
|-----|--------|
| F1  | focus next window |
| F2  | new terminal (runs normal shell commands, pipes, `>` and `>>` work) |
| F3  | new control center |
| F9  | new notepad (ctrl+s saves `note.txt`) |
| F4  | close focused window (`exit` also closes a terminal) |
| F5 / F6 | move / resize with arrow keys, enter or esc to finish |
| F7  | maximize / restore |
| F8  | tile all windows on this desktop |
| F11 | applications menu (up/down, enter, esc) |
| Ctrl+Alt+W / I / P / C / T / K / H | web browser / ide / photos / calculator / task manager / packages / hex viewer |
| Ctrl+F1..F4 | switch to desktop one..four |
| Shift+F1..F4 | send the focused window to desktop one..four |
| Print Screen | a screenshot, saved as `~/screenshot-1.png`; with Alt the window in front, with Shift a box drawn with the mouse |
| F10 | quit back to the text shell |

switching desktops turns a 3d cube with a desktop on each side, and windows zoom and fade
in and out. both are drawn in software from two screen snapshots (with the wallpaper, 24 mb of ram;
with less than 88 mb free the effects are skipped and the wallpaper is a plain gradient).

inside a terminal window, `viw`, `su`, `passwd` and `installtod` are refused because
they take over the whole text screen; run them after leaving `wm`.

see `CODE_KEY.md` for a map of the source files and what each part does.

### programs

Programs are separate executables that run on top of Kittix. Each one is a single C file in `programs/`. `build.py` compiles it, and Kittix copies the result into `/bin` at every boot. To run one, type its name in a terminal, for example `guess` or `stopwatch` (`hello` is now a package: `sudo pkg install hello`). A path such as `/home/me/thing` works too.

- In the desktop, up to 4 programs run at the same time, each started from its own terminal window. Typing in a program's window goes to that program, and closing the window ends it.
- Protection: programs run in user mode (ring 3) with paging on. Each one gets its own 16 MB of memory and can't reach the kernel, the hardware or another program. Try `crash`, `crash ports` or `crash zero`: Kittix stops the program and keeps running.
- Programs reach the kernel only through `int 0x80` system calls (`src/syscalls.h`): print, keys, sleep, time, read and write files, clear the screen, random numbers. `programs/kittix.h` wraps them for C.
- The timer takes a busy program off the CPU after 10 ms, so one stuck in a loop can't freeze Kittix.
- Graphical programs: in the desktop, a program can open its own window (`open_window`), draw into a pixel array and show it (`present`), and read the mouse over the window (`mouse`). Examples: `paint` (draw with the mouse; 1-8 pick a colour) and `pong` (up and down arrows, against the computer). Run from the text shell, they say they need the desktop.
- To write a new program, add `programs/name.c` with `#include "kittix.h"` and a `main`, then rebuild.
- Limits: up to 16 programs at once (as many as half the free RAM holds), 16 MB of memory per program. files grow as big as file memory allows (a quarter of the free RAM, up to 1 GB). system programs live in `/bin` (replaced at every boot); installed software goes in `/usr/bin`, which boot never touches.

### window managers (`wm <name>`)

Any program can be the window manager; the desktop is just the one that starts at boot. For a small tiling one, leave the desktop (F10), then `sudo pkg refresh`, `sudo pkg install tile` and `wm tile` (F2 or just typing starts a program, F1 or a click picks a window, F3 makes it the big one, F4 closes it, F10 leaves). `wm` alone starts the desktop again.

- A window manager is an ordinary program: protected like the others, compiled the same way and installable with `pkg`. If it crashes, or hangs and you press F10, you are back at the text shell with the reason on the screen.
- It uses extra system calls (`SYS_WM_...` in `src/syscalls.h`): the screen, keys and mouse as events, starting and ending programs, and their text and pictures; a whole desktop also gets more memory, the file list, the shell, downloads, photos and packages. Programs that aren't the window manager get -1 from all of them, and it can do only what the logged-in user may.
- A package that installs `/usr/bin/desktop` is started at boot, before anyone has logged in: it has to show a login screen (`SYS_WM_LOGIN`). Until somebody logs in, the kernel refuses it files, programs, commands and the network.
- To write one, start from `repository/src/tile/tile.c` (about 200 lines, with `programs/kittix_wm.h`). `desktop/` is the big example.
- It uses the screen size and mouse speed last set in the desktop. `remote` shows whichever one runs.

### packages (`pkg`)

software you add lives in packages: `.kpkg` files that `pkg` downloads from the kittix repository (or
takes from a file you have), checks, installs into `/usr/bin` (programs)
or `/usr/share` (data), and can remove again. what is installed is listed in `/var/lib/pkg/` and saved
with your files by kittix storage.

```
sudo pkg refresh                             get the list of packages (its signature is checked)
pkg search cat                               find packages
sudo pkg install catfact                     download and install it, and what it needs (catfacts)
sudo update                                  update everything: packages and kittix itself
sudo pkg update                              refresh, then show what has a newer version
sudo pkg upgrade                             install every newer version (and a newer kittix)
sudo pkg clean                               delete downloaded packages from /var/cache/pkg
cc hello.c -o greet                          compile a program
pkg make greet 1.0 greet says hello          package it: greet-1.0.kpkg
sudo pkg install greet-1.0.kpkg              install it (then just type greet)
pkg list                                     what is installed
pkg info greet                               version, files, what it needs and what needs it
pkg verify                                   checks every installed file against its checksum
sudo pkg remove greet                        removes it (refuses if another package needs it; -f forces)
```

a `.kpkg` is a text header, a blank line, then the files' bytes back to back (the format is
described at the top of `src/pkg.c`). each file is listed as `file=<path> <length> <sha-256>`.
installing is all or nothing: the format, paths (only under `/usr`, no `..`), sizes, checksums,
architecture (`i686` or `any`), dependencies, conflicts with other packages or existing files and
free memory are all checked before anything is written, and if memory runs out part way every file
goes back to how it was. a program can't take the name of a built-in one in `/bin`. removing a package
deletes only its own files, and keeps any you changed since, and says which dependencies nothing
needs any more.

**the repository.** `/etc/pkg.conf` names it (`repo=https://...`, made with the official one on first
use; it must be https). its `repo.db` lists each package with its size and sha-256 and ends with a
`sig=` line: an ecdsa p-256 signature of the rest by the kittix repository key. the public half is
built into kittix (`src/pkg.c`), so pkg knows the list is the official one (authenticity) and that
each download is exactly the package it lists (integrity). a list with a wrong signature is never
used, a download that doesn't match is never installed, and an https address that redirects to
plain http is refused. downloads are kept in `/var/cache/pkg/`.

**on the desktop.** applications > packages opens a window with every package installed or in the
repository (scroll with the wheel or up / down): install, remove, refresh list and upgrade all (it runs pkg, so the same checks apply; the
desktop waits while it downloads). a package can add itself to the applications menu with a
`.desktop` file (`Name=` and `Exec=`) in `/usr/share/applications/`; choosing it runs the program in
a new terminal.

**publishing packages** (maintainer): a package's source is a folder `repository/src/<name>/` with a
`PKGINFO` (`version=`, `desc=`, optional `depends=` and `optdepends=`), a `<name>.c` (built into
`/usr/bin/<name>`) and/or a `share/` folder (installed into `/usr/share/<name>/`), plus an optional
`<name>.desktop` for the applications menu. `python build.py
--repo` builds every package, writes `repository/repo.db` and signs it with the private key in
`~/.kittix/repo-signing-key.txt`, which never goes into git. commit and push `repository/` and every
kittix sees it (github's cdn can take a few minutes). raise `version=` to publish an update.

### installing

- **try it without installing:** `run-vm.bat` (uefi) or `run-vm.bat bios` boots `kittix.iso` in qemu.
  `kittix.iso` also boots from a cd or a usb stick written with any image writer.
- **next to windows (uefi):** `build.bat` builds the iso and copies kittix into this pc's efi
  partition; pick kittix from the firmware's boot menu (often f12). windows is not changed.
- **a whole disk (bios):** boot the iso, leave the desktop (f10) and run `sudo installtod ata0-master`
  (`lsblk` names the disks). it erases that disk and writes kittix's own boot sector and kernel
  there; it asks three times first. it only knows ide disks on the first ide channel and bios boot.
- then make kittix storage (see "keeping files across reboots") so your files and packages are kept.

### updating

`sudo update` does it all: it gets the package list, upgrades your packages, and if there is a newer
kittix it puts it in place for the next restart. `sudo pkg update` only shows what is new. in the desktop,
the packages window has kittix as its first row, with an "update" button when a newer one is out
(`sudo pkg upgrade kittix` does the same), and a notice at login tells about new versions. both know what
the last refresh found: kittix doesn't check by itself, so click "refresh list" now and then.

kittix itself (one file, `kittix.bin`, with the kernel and `/bin`) comes from the repository's
`system.db`, signed with the same key as the package list. its checksum is checked, then it is written to
free space on the efi partition and read back, and only then does `\EFI\limine\kittix.bin` switch to it,
so a power cut part way leaves the old kittix bootable. this only works for kittix installed next to
windows (`tools/install-windows.ps1`); on a usb stick or cd, download the new `kittix.iso` instead. your
kittix storage, and the packages saved in it, carry over.

### supported hardware

- an x86 pc or vm (kittix runs in 32-bit mode), bios or 64-bit uefi (through limine). the 1.0 tests
  used 768 mb to 2 gb of ram; the desktop needs 192 mb, scripts in web pages 384 mb
- disks: ide/ata and nvme. no usb storage, no sata ahci in ahci mode.
- network: intel e1000 family and realtek rtl8125 wired cards. no wi-fi.
- input: ps/2 keyboard and mouse, and usb keyboards and mice through xhci (plugged in at boot)
- screen: vga text mode, bochs vbe (qemu, bochs, virtualbox), vesa on real bios pcs, and the
  firmware framebuffer on uefi

### known limitations

- 32-bit, one cpu core, no sound, no usb storage, no wi-fi, no unicode font (other scripts show as `?`)
- the browser reads most sites made of pages (wikipedia, github, news), but has no `fetch`, a subset of
  javascript, and no `position: absolute`, gif, webp, svg or video. sites that are built by their own
  javascript (google search, for one) don't work, and some sites turn it away with a bot check
- the desktop waits while pkg downloads (the packages window shows how much has arrived)
- a command's output in a desktop terminal is cut at 256 kb, and the desktop lists up to 32,000 files
- packages are 32-bit kittix programs and data only; the system itself is updated by a new iso
- kittix storage keeps the whole file tree in ram, so it is limited by memory (a quarter of free ram,
  up to 1 gb), and saves rewrite the whole tree
- `installtod` disks boot with bios only and must be the first ide disk
- the c compiler has no floats, unions, switch or function pointers

### recovery

- **storage damaged:** each save goes into the older of two copies. if the newest is damaged, kittix
  loads the older one and says so at login and in `sync`. if both are damaged it starts with defaults
  and does not save over them; `sudo mkkfs` the partition again to start over (that erases it).
- **storage from another kittix version:** it is not used or written, and kittix says so at login.
- **a package broke something:** `pkg verify` checks every installed file; `sudo pkg remove <name>`
  takes it away again, and `sudo pkg install <name>` puts back a clean copy.
- **a program hangs:** close its window, or end it in the task manager (applications > task manager).
- **kittix won't start from the efi partition:** pick windows (or your usual system) in the firmware
  boot menu; kittix only adds its own files and boot entry.
- **forgot root's password:** boot the iso without your storage disk (defaults: root / root), then
  copy your files off, or `mkkfs` it again.

### git

`git` keeps the history of a folder. Its repositories are real ones: copy the folder to another computer and the git there can use it.

```
git clone github.com/antirez/kilo     the newest version; --full gets the history too
cd kilo
git status
git diff
git add .
git commit -m what changed            no quotes needed
git log
```

There are also `init`, `restore`, `branch`, `checkout` and `config user.name`; `git` alone lists them. There is no push, pull or merge yet, only public repositories can be cloned, a repository can be 4 mb, and files whose names are over 31 letters are left out.

### the c compiler

`cc` is a C compiler that runs inside Kittix (`programs/cc.c`). It compiles straight to x86 machine code and writes a Kittix program, with no assembler or linker. Example sources are in `/src`:

```
cd /src
cc mandel.c
./mandel
```

The samples are `hello.c`, `primes.c`, `mandel.c` (click to zoom), `life.c` and `cctest.c`, the compiler's own test. Write your own in the ide (applications > ide), or in notepad and compile it the same way.

- Supported: int, char, void, pointers, arrays, structs (`.`, `->`, arrays of structs), enums, functions, globals, static locals, if/else, while, do, for, break, continue, every C operator, strings, casts, sizeof, `#define NAME value`. The Kittix library (print, getkey, open_window, present, mouse, fill_rect, RGB...) is built in.
- Not supported: unions, switch, floats, function pointers, macros with arguments, copying structs or passing them by value. `unsigned` is treated as `int`.

Several files make one program: `cc main.c draw.c -o game`. The files share all names, `static` ones too, and a variable has to be in an earlier file than its use (functions don't). A project is a folder with a `project.conf`, which `cc project.conf [configuration]` builds; ctrl+n in the ide makes one:

```
files = main.c draw.c
args = level1             what the ide runs it with
[debug]                   lines from here on: only for this configuration
out = debug
define = DEBUG=1          like #define in every file
[release]
out = release
define = DEBUG=0
```

The compiler can compile itself. Its own source is in `/src/cc.c`:

```
cd /src
cc cc.c -o cc1        the compiler builds itself
./cc1 cc.c -o cc2     the new compiler builds itself again
cmp cc1 cc2           same (52946 bytes): it reproduces itself exactly
./cc2 cctest.c        and the copy works like the original
```
