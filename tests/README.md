# kittix 1.0 tests

everything here ran in qemu on windows, on throwaway disk images, on 13 december 2026. nothing in this
file ran on physical hardware. "pass" means the result was checked on screen (qemu screenshots) or
by a tool, not assumed.

## the tools

- `tests/qemu_drive.py`: types, clicks and takes screenshots in a qemu started with
  `-qmp tcp:127.0.0.1:4444,server,nowait`.
- `tests/kfs_tool.py <disk.img> <op>`: reads and damages kittix storage on a disk image: `show`
  (both saves, checked), `corrupt-newest`, `bad-header-newest`, `bad-record-newest` (valid checksum, bad
  contents), `torn-older`, `corrupt-both`, `bad-super`.
- `tests/repo/`: a signed test repository (`repo=https://raw.githubusercontent.com/meowinknight/kittix/main/tests/repo`
  in `/etc/pkg.conf`). good packages: `kxtest` (crash and isolation checks), `bigdata` (3 mb), `lsclone`,
  `cyca`/`cycb` (a cycle), `needsghost` (missing dependency). broken ones, made by
  `tools/make_test_cases.py`: `evil`, `evil2`, `wrongarch`, `toobig`, `badsum`, `rollback`, `notkpkg`, `cut`.
- `tests/web/js.html`: the browser's javascript test page; serve it with
  `python -m http.server 8000 --bind 127.0.0.1 --directory tests/web` and open `http://10.0.2.2:8000/js.html`
  in kittix. it prints "N passed, M failed". `css.html` and `linked.html` (with `linked.css`) test styles: each line says how it should look.
- `tests/js/`: the javascript engine on the host: `clang -m32 -Isrc -Idesktop tests/js/host.c desktop/js.c desktop/js_lib.c -o js_host.exe`,
  then `js_host.exe tests/js/engine.js` (136 checks).

typical qemu lines (add `-display none` for a headless run):

```
qemu-system-i386 -m 2G -vga std -cdrom kittix.iso -boot d -nic user,model=e1000,hostfwd=tcp:127.0.0.1:8080-:80 -drive file=disk.img,format=raw,if=ide -qmp tcp:127.0.0.1:4444,server,nowait
qemu-system-x86_64 -m 2G -vga std -drive if=pflash,format=raw,readonly=on,file=edk2-x86_64-code.fd -cdrom kittix.iso -qmp ...
```

## results

### packages and repository

| test | result |
|---|---|
| refresh, search, install, run, list, upgrade, remove, reboot (official repository, `hello`) | pass (1.0) |
| system update: `pkg update` reports kittix 9.9.9 (`tests/repo/system.db`), `update` writes it to a throwaway fat32 image with `/EFI/LIMINE/KITTIX.BIN`; checked outside kittix: new file byte for byte, both fat copies equal, old clusters freed, other files intact, no lost clusters | pass (1.0.5). booting the updated partition with uefi not tried |
| packages window: the kittix row shows 9.9.9 after "refresh list", "update" writes it (image checked the same way), then the row says to restart; notice at the next login; no efi install: refused with advice; `pkg clean` keeps the list | pass (1.0.6) |
| path outside /usr (`/usr/bin/../../etc/passwd`, `/etc/evil2`) | refused before writing |
| wrong architecture (arm) | refused |
| file claims 2 gb, download shorter than claimed | refused ("cut short") |
| checksum mismatch | refused |
| html page instead of a package | refused ("not a kittix package") |
| download doesn't match the signed list | refused |
| dependency cycle cyca -> cycb -> cyca | refused, names the cycle |
| missing dependency | refused ("no package called ghost") |
| package named like a built-in command (`ls`) | refused (bug found: it used to win over the command; fixed) |
| file used as both a file and a folder | refused before writing (bug found: it failed mid-install with a wrong "out of memory" message; fixed) |
| http repository, unknown host, 404, server not answering, no network link | refused with a clear message; the previous list kept |
| power off right after an install, and 1 s into one | installed and verified, or nothing half-installed |
| not enough room in kittix storage (2 mb disk) | refused up front (bug found: it installed and then couldn't save; fixed) |
| write a c program inside kittix (`echo ... > meow.c`, `>>`), `cc`, `pkg make`, `pkg install`, run, `sync` | pass (bug found: the shell had no `>>`; added) |
| packages window: search, install, remove, update button (0.9 -> 1.0), result lines | pass |
| packages window: download progress | the line appears ("downloading: 0 kb"); qemu's network finished the 3 mb within one screenshot, so the count climbing was not seen |
| login notice "1 package update" | pass |

### processes

| test | result |
|---|---|
| null pointer, kernel read, kernel write, another program's memory | "program crashed: page fault", desktop keeps running |
| bad pointers, bad strings, unknown system calls (999, -1) | the call returns -1, program keeps running |
| window drawing with a bad buffer | refused, program keeps running |
| 11 mb allocation | pass |
| endless loop plus two busy programs | all run; task manager "end" stopped the loop |
| gui program: closing its window ends it | pass |
| window manager calls (`kxtest wm`) from a normal program, in the desktop and in the text shell | all refused |
| the same calls from a real window manager (`wm kxtest wm`) with bad pointers, sizes, places, program numbers, file names and photos | all refused, a good one draws the right pixels |
| the same before login (`sudo cp /usr/bin/kxtest /usr/bin/desktop`, restart): files, programs, commands, network, wrong passwords | all refused, then the text login |
| the kernel without the desktop: no module at all, after `pkg remove desktop` and a restart, 128 mb of ram | text login and shell, `wm` says how to get one |
| the desktop as a package (1.1.0): terminal, programs, files, notepad, ide, hex, photos, packages, browser with scripts and https, remote, 192 mb to 2 gb, bios and uefi | pass |
| a window manager that crashes (`wm crash`), ends at once (`wm paint`) or hangs (`wm kxtest loop`, then f10) | back at the text shell with the reason, the desktop starts afterwards |
| `wm tile`: text, picture, crashing, endless and 3000-line programs side by side, keys, clicks, drawing in paint, 1024x768 and 1920x1080 | pass, no text lost |

### storage

| test | result |
|---|---|
| file, folder, edit, new user survive a hard power off | pass |
| newest save corrupt / bad header / valid checksum but bad contents | older save loaded, warning at login and in `sync` (bug found: it was silent; fixed) |
| both saves damaged | defaults, nothing saved over them, `sync` explains (bug found: it said "no saved files yet" and overwrote them; fixed) |
| storage from another version | not used, warning (bug found: silent; fixed) |
| torn older save | newest loaded; the next save repaired the slot |
| disk write errors (qemu blkdebug) | "saving FAILED", saves intact afterwards |
| full disk | handled |
| power off at 0.02 to 3 s | saves take milliseconds, so no power off landed inside one; the torn write was simulated with kfs_tool instead |

### booting

| test | result |
|---|---|
| bios, iso (limine), with storage | pass |
| uefi, iso, no disk, no network | pass (1280x800 desktop) |
| uefi, iso, with storage, network link down | pass |
| `installtod` onto a blank 64 mb image, then boot from that disk alone | pass (bug found: the boot sector staged the whole kernel below 1 mb, which no longer fits since the kernel passed ~576 kb: the installed disk showed garbage. it now loads straight to 16 mb) |
| `mkkfs` refuses the installed disk, makes storage on a second blank disk, file survives a reboot | pass |
| `build.bat` install to a real pc's efi partition | not tested for 1.0.1 |

### network and browser

| test | result |
|---|---|
| dhcp, ping the router, ping a name, unknown name | pass |
| dns after 75 s idle; random port and id per query; repeated name from the cache; router's dns server silent (qemu `dns=` pointing nowhere) falls back to 1.1.1.1 | pass (1.0.4). answering the router's arp checks while idle could not be tested: qemu's network never sends them |
| https://example.com | pass, no script error (bug found: top-level script functions weren't on `window`, so `element.addEventListener` was undefined and every page using it failed; fixed). other scripts show as `???` |
| expired and self-signed certificates | refused with a clear message |
| stylesheets (`tests/web/css.html`: tag, class, id, comma lists, comments, later rule wins, inline wins, skipped combinators and @media) | 12 of 12 lines as described (1.0.2) |
| linked stylesheets (`tests/web/linked.html`: descendant and child rules, specificity, `!important`, `rgb()`, `@media` widths, turning a style off, a missing file) | every line as described (1.0.7) |
| browser: back, forward, start page, bookmark added and listed after a reboot, find (next, not found), a wikipedia article with its stylesheets | pass (1.0.7; bug found: the address of a `<script src>` was read after its memory was reused; fixed) |
| layout (`tests/web/layout.html`: flex, floats, grids with areas and spans, lists, tables, form controls, a box that scrolls by itself, hidden parts; no line may say FAIL) | as described (1.0.8) |
| real sites: wikipedia (Cat, 58 images), github (this repository), bbc news, hacker news, lite.cnn.com, python.org with its search form, duckduckgo | readable and usable (1.0.8). old.reddit.com asks for a login, wiki.osdev.org has a bot check |
| browser: scroll bar drag, wheel, dropdown, `#part` links, back to the old place, maximize, a submit button whose click handler changes the page | pass (1.0.8) |
| after the network change in 1.0.8: `sudo update` to the 9.9.9 test kernel on a throwaway image (checked byte for byte), a 3 mb package | pass (1.0.8) |
| plain http page with javascript (`tests/web/js.html`) | 14 passed, 0 failed (bug found: `parentElement` of a list item added after others was wrong; fixed) |
| no network card / link down | clear message in the browser, ping and pkg |
| remote desktop (`remote`, `curl http://127.0.0.1:8080`) | page served; wrong pin 403; right pin a 1024x768 frame |

### file manager (from 1.1.2)

| what | result |
|---|---|
| several files: ctrl + click, shift + click, a box with the mouse, ctrl+a, shift + arrow, delete four at once | pass (1.1.2) |
| copy and paste three items (a folder too) in the same folder: numbered names; cut a file into a folder that has one with that name; a folder cut into itself is refused; right-click menu; paths pasted into a terminal | pass (1.1.3) |
| drag and drop: a file onto a folder, onto the folder tree with ctrl (copy), onto a terminal (its path), three items to another file manager | pass (1.1.4) |
| find: results follow the typing, capitals ignored, open a result, go to its folder, delete a folder together with a file in it, esc | pass (1.1.5) |
| properties of a text file, a program, a folder, three items and `/` | pass (1.1.6) |
| `cp` of a folder, `mv` of a folder into itself (refused) | pass (1.1.3) |

### desktop (from 1.1.7)

| what | result |
|---|---|
| a file manager moved and resized, a maximized notepad, two terminals: same places after leaving the desktop and starting it again (`/etc/wm.conf`) | pass (1.1.7). not tried across a reboot with kittix storage |
| desktop icons: dragged, dropped on another one (lands beside it), kept after restarting the desktop, lined up again | pass (1.1.8) |
| notifications: closed with the x, staying under the mouse, click opens packages, the list under the calendar and its clear | pass (1.1.9) |
| screenshots: screen, window, box; opened from the notification and the file manager, listed in photos, used as wallpaper. the png writer was also run on the host and read back with python's zlib, checksums included | pass (1.1.10). print screen on a usb keyboard not tried |
| shortcuts: ctrl+alt+c, terminal moved to ctrl+alt+x and F2 given to the ide, one cleared, the keys shown in the applications menu, kept after restarting the desktop, defaults | pass (1.1.11) |

### clipboard (1.1.1)

| what | result |
|---|---|
| notepad: shift + arrows, mouse selection, cut, paste twice, ctrl+a, typing over a selection, wheel, 630 kb of text | pass |
| ide: mouse and keyboard selection, replace by typing and by pasting, undo of each in one step, paste until the 1 mb limit | pass |
| terminal: several lines selected with the mouse, pasted into the ide; several lines pasted into the command line stay on one line and don't run | pass |
| `guess`: two pasted lines arrive as two guesses, its ctrl+c still reaches it | pass |
| browser: page selected by mouse and ctrl+a, links as text, cut and paste in a form field, address copied | pass |
| hex viewer and ide path boxes: cut in one, pasted in the other | pass |

### ide (from 1.1.12)

| what | result |
|---|---|
| find and replace: one, all (also with a longer text that contains the old one), undone in one step, capitals count, not found | pass (1.1.12) |
| tabs: three files, switching keeps text, cursor and undo, opening one that is open goes to its tab, closing with unsaved changes asks, a binary file is refused, the last tab closes the window, build in a second tab | pass (1.1.13) |
| search in files: results in two files, enter goes from one to the next (opening a tab), click on a result, wheel in the list, nothing found; a build error clicked | pass (1.1.14) |
| completion: names from the file, the library and keywords; down + tab takes the second, esc closes the list, up then moves the cursor, nothing offered after `//`, list above the word on the last line, ctrl+z takes a completion back | pass |
| project: ctrl+n makes one, another file added, unsaved files saved by the build, an error in another file opens it, click on a file and on the configuration, run with `args` | pass |
| terminal in the ide (ctrl+t): starts in the file's folder, commands, a program that asks, one with a window (paint), select + copy + paste, ctrl+r runs there, `exit`, closing the ide ends what runs in it | pass |

### ide and hex viewer (1.0.7)

| test | result |
|---|---|
| ide: new file, auto-indent, build error moves to its line, undo, run twice (the old run window closes), find, unsaved changes asked about once, text kept when the window closes and after F10 | pass |
| hex viewer: open by path, by double-click, jump to an offset, bad offset, end of file, click a byte | pass |
| packages window: scroll to the end, then install clicks the right row | pass |

### 2.0: what 1.1.21 to 1.1.29 added, run in qemu

those versions were released compiled but not run (their notes below say so). before 2.0 they were run in qemu (bios, e1000):

| test | result |
|---|---|
| control center: the startup, display (accent colours) and information (time zone) pages draw | pass |
| purple accent clicked: selections and the menu turn purple; time zone + three times: the panel clock is 1:30 ahead of `date`; startup: file manager ticked. all three in `/etc/wm.conf` | pass |
| `date`, `sudo date 2027-02-28 23:59` (shown at once, panel too), `sudo date 2027-02-29 10:00` refused | pass |
| `keyboard`; `sudo keyboard de`: y and z swap, `/` types `-`; `sudo keyboard uk` in the text shell: `\` types `#` | pass |
| `about:help`: the chapter list, a chapter link jumps to its chapter | pass |
| example.com, then `about:history` lists it; "forget all of it" empties it | pass |
| applications menu: help, restart and shut down are there; shut down turns qemu off (acpi) | pass |
| `reboot` in the text shell restarts | pass |
| not tested: the dns repair of 1.1.29 (it needs a network that stops answering), turning off on uefi, a real pc | |

### network that went quiet (1.1.29)

compiled, but not run: not in qemu and not on a real pc. the report it answers ("dns server did not answer" some time after the start) was not reproduced.

### browser history (1.1.28)

the code that keeps the list was checked on windows (a page opened again moves to the top, the oldest go when it is full). the rest was compiled, but not run: not in qemu and not on a real pc.

### setting the clock (1.1.27)

checked on windows with a pretend clock chip: every hour of 2000 to 2099 in its four modes, and ten things that are no date. the rest was compiled, but not run: not in qemu and not on a real pc.

### restart and shut down (1.1.26)

the search for the sleep type in the acpi tables was checked on windows, with the tables of the pc this is written on (found: 5). the rest was compiled, but not run: not in qemu and not on a real pc.

### keyboard layouts (1.1.25)

checked on windows: every layout can type all of ascii, and "us" gives the same characters as before. the rest was compiled, but not run: not in qemu and not on a real pc.

### help (1.1.24)

the page's html was checked on windows (tags balanced, every chapter in the list). the rest was compiled, but not run: not in qemu and not on a real pc.

### accent colours (1.1.23)

compiled, but not run: not in qemu and not on a real pc.

### time zone (1.1.22)

the date arithmetic was checked on windows against python's datetime (every day of 2000 to 2099, every zone). the rest was compiled, but not run: not in qemu and not on a real pc.

### startup applications (1.1.21)

compiled, but not run: not in qemu and not on a real pc.

### mouse acceleration (1.1.20)

| test | result |
|---|---|
| control center > display: acceleration on, then 60 counts in steps of 10 (ps/2 mouse in qemu) | 210 pixels instead of 120 |

### git (1.1.19)

`programs/git.c` was also built on windows against a small stand-in for `kittix.h`, to compare it with the real git.

| test | result |
|---|---|
| repositories it made (two commits, a branch, a deleted file, a 200 kb binary), checked with `git fsck --full`, `git status`, `git log`, `git diff` elsewhere | no complaints, the same changes |
| clones of octocat/Hello-World, octocat/Spoon-Knife and antirez/kilo (`--full` too), checked with `git fsck --full` | no complaints |
| a repository over 4 mb, one that isn't there, an address that is no repository | said so |
| in kittix: init, status, add, commit, log, clone, diff, branch, checkout, in a terminal, the ide's terminal and the text shell | pass |
| closing the terminal while it clones, then cloning again | pass |

### compiler

| test | result |
|---|---|
| `cd /src; cc cc.c -o cc1; ./cc1 cc.c -o cc2; cmp cc1 cc2` | same (52946 bytes in 1.1.17) |
| `./cc2 hello.c -o h3; ./h3` | runs |
| `./cc2 cctest.c`, run | all ok |
| errors: an unknown name on the line before, a missing `;`, a misspelt function (did you mean 'print'?), no main | the right line and column, the line shown with a `^` under the place |
| `cc project.conf`, `cc project.conf release`, a configuration that isn't there, an error in the second file | both programs built with their own defines, the others explained |
| the same error in the ide | the cursor goes to the line and column |
