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

a ticked box is done. "today" says what kittix 1.1.26 already has of an item.

## 1.0 -> 2.0: everyday desktop comfort

- [x] system-wide clipboard (copy, cut, paste): 1.1.1
- [x] drag and drop between windows: 1.1.4
- [x] file manager: select several files: 1.1.2
- [x] file manager: copy, cut and paste: 1.1.3
- [x] file search: 1.1.5
- [x] better file properties dialog: 1.1.6
- [x] desktop icons that can be rearranged: 1.1.8
- [x] window positions and sizes that are remembered: 1.1.7
- [x] configurable keyboard shortcuts: 1.1.11
- [x] better notifications, with dismiss buttons: 1.1.9
- [x] screenshots and screen capture: 1.1.10

## 2.0 -> 3.0: ide and developer experience

- [x] clipboard in the ide: 1.1.1, with the one from stage 1
- [x] several open files, in tabs: 1.1.13
- [x] find and replace: 1.1.12
- [x] better compiler diagnostics: 1.1.15
- [x] code completion: 1.1.16
- [x] project folders: 1.1.17
- [x] integrated terminal: 1.1.18
- [x] search across source files: 1.1.14
- [x] git client: 1.1.19
- [x] better documentation viewer: 1.1.24

## 3.0 -> 4.0: system settings

- [ ] one settings application. today: the control center, mostly information
- [x] display configuration that is remembered (`/etc/wm.conf`; needs kittix storage)
- [x] mouse sensitivity and acceleration: 1.1.20
- [x] keyboard layout selection: 1.1.25
- [ ] date, time and timezone settings. today: the time zone (1.1.22)
- [ ] user accounts in a window. today: `useradd`, `usermod` and `passwd`
- [x] startup applications: 1.1.21
- [ ] power management. today: restart and shut down, as commands and in the menu (1.1.26)
- [ ] configurable themes, fonts and accent colours. today: the wallpaper, accent colours (1.1.23)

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
