# roadmap

where kittix goes from 1.x to 6.x. each stage is the work done during one major version: everything in
stage 1 happens in the 1.x releases, and finishing it makes 2.0. stage 6 is what 6.0 and later are for.

| stage | versions | theme | items |
|---|---|---|---|
| 1 | 1.0 -> 2.0 | everyday desktop comfort (highest priority) | 11 |
| 2 | 2.0 -> 3.0 | ide and developer experience | 10 |
| 3 | 3.0 -> 4.0 | system settings | 9 |
| 4 | 4.0 -> 5.0 | file and application ecosystem | 9 |
| 5 | 5.0 -> 6.0 | browser | 10 |
| 6 | 6.0 and later | general polish | 9 |

a ticked box is done. "today" says what kittix 1.1.0 already has of an item.

## 1.0 -> 2.0: everyday desktop comfort

- [ ] system-wide clipboard (copy, cut, paste). first: several items below and in stage 2 need it
- [ ] drag and drop between windows
- [ ] file manager: select several files
- [ ] file manager: copy, cut and paste
- [ ] file search
- [ ] better file properties dialog. today: name and size in the status bar
- [ ] desktop icons that can be rearranged
- [ ] window positions and sizes that are remembered
- [ ] configurable keyboard shortcuts
- [ ] better notifications, with dismiss buttons. today: plain notices
- [ ] screenshots and screen capture

## 2.0 -> 3.0: ide and developer experience

- [ ] clipboard in the ide (needs the clipboard from stage 1)
- [ ] several open files, in tabs
- [ ] find and replace. today: find
- [ ] better compiler diagnostics
- [ ] code completion
- [ ] project folders and build configurations
- [ ] integrated terminal
- [ ] search across source files
- [ ] git client
- [ ] better documentation viewer

## 3.0 -> 4.0: system settings

- [ ] one settings application. today: the control center, mostly information
- [x] display configuration that is remembered (`/etc/wm.conf`; needs kittix storage)
- [ ] mouse sensitivity and acceleration. today: mouse speed, no acceleration
- [ ] keyboard layout selection
- [ ] date, time and timezone settings
- [ ] user accounts in a window. today: `useradd`, `usermod` and `passwd`
- [ ] startup applications
- [ ] power management, and shutdown / restart menus
- [ ] configurable themes, fonts and accent colours. today: the wallpaper

## 4.0 -> 5.0: file and application ecosystem

- [ ] archive manager (zip, tar, ...)
- [ ] pdf viewer
- [ ] better text editor
- [ ] image viewer improvements
- [ ] music player (needs sound drivers first: kittix has no audio yet)
- [ ] application launchers and desktop shortcuts. today: packages can add themselves to the applications menu
- [ ] package downloads in the background. today: the desktop waits
- [ ] update notifications. today: a notice at login, from the last refresh; kittix doesn't check by itself
- [ ] package rollback and version history

## 5.0 -> 6.0: browser

- [ ] several tabs
- [ ] download manager
- [ ] history. today: back and forward only
- [ ] password manager (needs passwords encrypted on disk)
- [ ] better bookmarks. today: a list on the start page
- [ ] browser settings
- [ ] cookies that survive a restart. today: kept until kittix restarts
- [ ] better javascript compatibility
- [ ] more image formats. today: jpeg and png
- [ ] better font and unicode support

## 6.0 and later: general polish

- [ ] consistent context menus
- [ ] tooltips wherever they help
- [ ] better error dialogs
- [ ] progress bars for long operations
- [ ] undo where practical. today: in the ide
- [ ] consistent icons
- [ ] better accessibility
- [ ] first-boot setup wizard
- [ ] welcome application and interactive tutorial
