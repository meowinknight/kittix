# code key

what every source file does and how the pieces talk to each other. all of this is new or
changed in update 6 (the pixel gui + mouse); the shell / filesystem / disk code in
`kernel.c` is unchanged.

## files

| file | what it is |
|------|------------|
| `src/boot.s` | multiboot entry, stack, and the tiny interrupt stubs: irq0 (timer), **irq1 (keyboard) + irq12 (mouse)** which just call `ps2_irq()` |
| `src/kernel.c` | the shell: vfs, users, ata disks, pit timer, commands, login. the old text-mode wm was removed from here |
| `src/kernel.h` | what the kernel's files share (structs, globals, function prototypes) |
| `src/clock.c` | the battery clock, milliseconds since 1970, 64-bit division |
| `src/io.h` | **new.** `inb/outb/inw/outw/inl/outl` + integer types, shared by all files |
| `src/mem.c` | **new.** `memcpy/memset/memmove/memcmp` (the compiler may call these on its own) |
| `src/disk.c` | **new.** every disk as one list in 4 kb blocks: ata (driver in kernel.c) + nvme (polling driver here), mbr/gpt partition scan, `lsblk` |
| `src/kfs.c` | **new.** kittix storage: snapshots of the vfs + users in two crc-checked slots, autosave only on change, `mkkfs` (with the "looks formatted" refusals) and `sync` |
| `src/net.c` | **new.** e1000-family ethernet driver (polled), arp, ipv4, icmp echo, dhcp client, `ping` |
| `src/sha256.c` | **new.** sha-256, for password hashes (`pw_set` / `pw_check` in kernel.c) |
| `src/gfx.h / gfx.c` | **new.** the display: switches its mode, back buffer, mouse cursor sprite, the console on a uefi framebuffer. no drawing: that is `desktop/draw.c` |
| `src/font8x16.c` | **new.** terminus 8x16 bitmap font, ascii 32..126 (generated, see `tools/gen_font.py`) |
| `src/input.h / input.c` | **new.** interrupt-driven ps/2 keyboard + mouse: ring buffers, scancode + packet decoding |
| uefi console | `gfx_use_boot_fb()` reads the framebuffer from the multiboot info; kernel.c then points `vga_buffer` at a ram copy and `update_cursor()` calls `gfx_con_draw()`, which repaints changed cells scaled into the framebuffer. `gfx_open()` uses that framebuffer as-is when it exists |
| `src/rm_int10.asm` | **new.** real-mode trampoline: drops to real mode to call bios int 10h (vesa) and comes back; `build.py` embeds it as `rm_int10_blob.h`, gfx.c copies it to 0x7000. used when there's no bochs vbe (real hardware) |
| `src/syscalls.h` | the system calls: all that programs, and so the desktop, have of the kernel |
| `src/wmhost.h / wmhost.c` | the session a window manager runs in (`wm`, and at boot): screen, pointer, keys and other programs as events, f10, the phone remote (`remote_frame_make()`). `/etc/wm.conf` is read here |
| `src/wmcalls.c` | the system calls only a whole desktop needs: login, files, shell, downloads, photos, packages. checks everything the program passes; nothing before login |
| `desktop/wm.c` | the desktop: windows, panel, menu, apps, mouse handling, main loop |
| `desktop/os.h / os.c` | the desktop's side of the system calls: its own memory allocator, a copy of the file tree, downloads |
| `desktop/draw.c`, `gfx.h` | drawing: clipping, shapes, images, text |
| `desktop/js*.c`, `jpeg.c`, `png.c`, `font_data.h`, `cat_logo.h` | the javascript engine, image decoders, fonts and the cat |
| `desktop/PKGINFO`, `desktop.ld` | the package's version (raise it with every change), and where it is loaded |
| `programs/kittix_wm.h`, `repository/src/tile/tile.c` | what a small window manager includes, and a tiling one (package `tile`) |
| `desktop/web_style.h` | the browser's css: rules, selectors, and the style of one element (`web_style()`). part of wm.c |
| `desktop/web_layout.h` | the browser's layout: the tree of boxes, where they and their lines go (`web_lay()`), drawing, what is under the mouse. part of wm.c |
| `tools/gen_font.py` | turns a linux console `.psf` font into `font8x16.c` (only needed to change the font) |
| `build.py` | compiles every `src/*.c` into the kernel, `desktop/*.c` into the package `desktop` (`desktop.kpkg`), `programs/*.c` into `/bin` |

## gfx.c and desktop/draw.c: how pixels get on screen

| piece | what it does |
|-------|--------------|
| `find_lfb()` | scans pci bus 0 for qemu/bochs vga (1234:1111) or virtualbox (80ee:beef); bar0 = framebuffer address |
| `bga_write/bga_read` | the bochs vbe registers on ports 0x1ce/0x1cf (resolution, depth, enable) |
| `gfx_open()` | saves text-mode state, sets the requested WxH (default 1024x768, max 1920x1080) x32, turns the linear framebuffer on |
| `vga_regs_save/restore` | **why exiting works:** enabling vbe rewrites the standard vga registers and disabling doesn't undo it, so we snapshot them first and write them back on `gfx_close()` |
| `vga_font_io` | the text font lives in vga plane 2, which the framebuffer overwrites; saved before, restored after |
| `gfx_w/gfx_h`, `gfx_set_mode()`, `gfx_mode_ok()` | runtime resolution; `gfx_set_mode` switches live and reverts on failure |
| `bb[]` | the back buffer (8 mb, sized for 1920x1080). all drawing goes here first |
| `gfx_clip_push/pop` | clip rectangle stack; every primitive only touches pixels inside it |
| `gfx_fill / hline / vline / frame / line / bevel / vgradient` | rectangles, lines, raised bevels, gradients |
| `gfx_text / text_font / text_mono / glyph` | smooth text: lato (`font_ui`, `font_bold`, `font_med`, `font_big`) and cascadia mono (8x16 cells), glyphs in `font_data.h` |
| `gfx_rrect16 / ring16 / line16` | smooth (anti-aliased) rounded rectangles, circles and thick lines in 1/16 pixel, for the icons |
| `gfx_mask / blend / blit / mix` | the cat logo (a scaled coverage mask), see-through fills, copying the wallpaper |
| `gfx_text / gfx_text_scaled / gfx_glyph` | 8x16 font drawing (`gfx_none` as background = transparent) |
| `gfx_present(x,y,w,h)` | copies one rectangle of the back buffer to the screen, then redraws the cursor |
| `gfx_cursor(x,y,shape)` | moves the software cursor: restores the old spot from the back buffer, draws the sprite at the new one. shapes: arrow + 4 resize cursors |

## input.c: keyboard and mouse

| piece | what it does |
|-------|--------------|
| `ps2_irq()` | runs on irq1/irq12: drains the 8042, sorts bytes into the keyboard ring or the mouse ring (status bit 5 = "from the mouse") |
| `input_open()` | enables the aux port, turns on both irqs in the controller, turns on the scroll wheel (rates 200, 100, 80, then id 3 = 4-byte packets), tells the mouse to stream packets, unmasks irq1 + irq12 |
| `input_close()` | masks the irqs, stops the mouse, hands the controller back so the text shell's polling keyboard code works again |
| `input_key()` | pops scancodes, tracks shift/ctrl/alt, returns `wk_alt_tab` / `wk_alt_up`, ascii / `KEY_*` / `wk_f(n)` / `wk_cf(n)` / `wk_sf(n)` / `wk_ctrl_s` / `wk_ctrl(c)` / `wk_shift(KEY_*)` |
| `input_mouse()` | assembles 3- or 4-byte packets (re-syncs on bit 3), returns dx, dy (down = positive), the button bits and the wheel `dz` (usb mice feed the same path) |

## the vfs (kernel.c)

| piece | what it does |
|-------|--------------|
| `vfs_lookup(path)` | resolves absolute / relative / `~` paths with `.` and `..`; `find_node` is a wrapper |
| `resolve_parent`, `ensure_path` | split a path into (directory, leaf); `mkdir -p` |
| `user_home(idx)` | `/root` or `/home/<name>`, created on demand and marked `sys` |
| `vfs_can_write / vfs_can_delete` | superuser: yes; others: only under their home or `/tmp`; `sys` nodes (the standard dirs, homes) can never be removed/renamed/moved |
| `fs_populate()` | builds the standard tree at boot (`/bin /etc /dev ...`) plus `/etc/*` files and `/dev/<disk>` files |
| `fs_sync_etc()` | regenerates `/etc/passwd` after useradd / usermod |
| `vfs_tree / vfs_mv / vfs_cp` | the new `tree`, `mv`, `cp` commands |

## desktop/wm.c: the desktop

| piece | what it does |
|-------|--------------|
| layout enum | pixel sizes: 24px taskbar, 40px panel, 4px window border, 20px title bar, button/menu/icon positions |
| `struct Win` | one window: outer pixel rect, saved rect (for maximize), minimized flag, desktop number, a character-cell grid, terminal line buffer, notepad text, control center page |
| z-order | `wm_order[]` is back-to-front; the last visible window on the current desktop has focus |
| `inv() / inv_all()` | mark a rectangle dirty. `render()` repaints only the dirty union and presents only that |
| `render()` | desktop, windows back-to-front, taskbar, panel, menu |
| `draw_win()` | bevelled frame, gold/grey title bar, mini icon, 3 buttons, sunken client area |
| `draw_cells()` | terminal + notepad: draws the cell grid with the bitmap font, blinking cursor, notepad status bar and save button |
| `draw_info()` | control center, drawn with pixels (sidebar + 5 pages) |
| `term_*` | terminal windows: programs run beside the desktop (`prog_event()` gets their text and pictures); everything else goes to the kernel's shell (`os_shell()`) |
| `note_*` | notepad: wrapped text with a cursor (`note_next()` is the wrapping rule, `note_splice()` every change), ctrl+s or the save button writes `note.txt` |
| `clip_*` / `sel_*` / `txt_*` | the clipboard: `clip_key()` sees every key before the window does, `sel_mouse()` selects, `txt_splice()` changes notepad's and the ide's text, `clip_box()` is the one-line box being typed in |
| `ide_*` | ide: text buffer, undo log, colours; builds with `/bin/cc` as a task whose output goes to `ide_out` |
| `hx_*` / `hex_*` | hex viewer, drawn straight from the file |
| `win_at() / win_hit()` | which window is under the pointer, and which part (title, buttons, edges, corners, client) |
| `on_press()` | routes a left click: open menu > panel > taskbar > window > desktop icon |
| `on_motion()` | while dragging: moves or resizes, enforces min size, keeps windows on the desktop, dirties old + new rect |
| `is_double()` | double-click detection (40 ticks = 400 ms) |
| `cursor_shape()` | picks the resize cursor when hovering a window edge |
| `wm_handle_key()` | all the old function-key shortcuts |
| desktop extras | `notify()` toasts, `snap_*` edge snapping, `sw_*` alt+tab switcher (thumbnails drawn into `fx_mem`), `cal_*` calendar, `ctx_*` desktop right-click menu, `wm_wheel()` scroll wheel; hooked in through `extras_draw/press/key/tick` |
| `calc_*` | calculator: 64-bit fixed point with 6 decimals, `sdiv64()` does the division (no libgcc) |
| `draw_tasks()` | task manager: uptime, memory bars, every window with an end button |
| `tick()` | twice a second: clock, cursor blink, control center refresh |
| file manager | `fm_collect/fm_goto/fm_layout/fm_delete/fm_commit`, `draw_files`, `files_press/drag/key`; windows remember nodes as `(pointer, gen)` so deleted/reused vfs nodes are detected (`vfs_create`, `vfs_delete`, node free list in kernel.c) |
| `wm_set_res()` | live resolution change: clamps windows, re-maximizes maximized ones |
| `photos_*`, `ph_*`, `draw_photos()` | the photos app: thumbnails made one per loop (`photos_poll`), the big view cached per size, exif turns in `ph_px`, `wall_photo_make` for a photo wallpaper |
| `login()` | the graphical login screen at boot (wallpaper, clock, cat, two fields); the kernel checks the password |
| `desktop()` | builds the first windows, then the loop: events in, render, wait |

## the loop in one picture

```
kernel   irq1/irq12 -> ps2_irq -> rings -> input_key / input_mouse -> event queue, pointer   (wmhost.c, host_run)
                                                                          |
         screen <- gfx_put <- SYS_WM_SHOW                          SYS_WM_EVENT
--------------------------------|-----------------------------------------|-------------------- ring 0 / ring 3
desktop                   gfx_present <- render() <- inv() marks dirty <- wm handlers        (wm.c, desktop)
```

## net.c: the phone remote

| name | what it does |
|---|---|
| `cmd_remote()` | `remote [off]`: brings the network up, makes a 6-digit pin, turns the server on |
| `srv_in()` / `net_serve()` | port 80: up to 4 connections, one request each; replies leave through a 20-segment sliding window |
| `srv_page` | the phone page: a canvas fed from `/f`, taps to `/p`, keys to `/k` |

## fat.c

| name | what it does |
|---|---|
| `pics_find()` / `pic_read()` | read-only fat16/32 with long names: lists and loads the pictures for the photos app |
