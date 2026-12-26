# Files — a simple native file manager for Debian 13

A lightweight GTK 3 + GIO/GVfs file manager packaged as a real `.deb`.
Display name: **Files**. Command: `files`. Version: **1.10**.

## Install

```sh
sh build.sh          # produces files_1.10_all.deb
sudo apt install ./files_1.10_all.deb
```

The package declares `Conflicts: files-app`, so apt automatically removes the
`files-app` package if it owns `/usr/bin/files`. This package registers
`inode/directory` in its desktop entry; if another file manager remains your
default, set it with `xdg-mime default files.desktop inode/directory`.

Launch **Files** from the applications menu, or run `files` in a terminal.

## Features

- **Places**: Home, Desktop, Documents, Downloads, Music, Pictures, Videos (from XDG user dirs), **Bin** (Trash, with Restore / Empty Bin), **Computer** (filesystem roots and all mounts, including `/bin` via `/usr/bin` on usrmerged Debian 13).
- **Bookmarks**: reads `~/.config/gtk-3.0/bookmarks`; `Ctrl+D` to add/remove (atomic writes).
- **Devices**: USB sticks, SD cards, optical drives and other removable volumes appear and vanish live via `Gio.VolumeMonitor`; unmount/eject buttons and right-click menu.
- **Views**: icon grid and detail list (Name, Size, Type, Modified, Permissions), sortable columns with preserved sort order, breadcrumb path bar, `Ctrl+L` location entry with completion, `Ctrl+F` recursive search, `Ctrl+H` hidden files.
- **Operations**: open with default app / Open With, New Folder (`Ctrl+N`), New Empty File, Rename (`F2`), Cut/Copy/Paste (`Ctrl+X/C/V`) with `text/uri-list` clipboard interoperability, drag and drop, Move to Bin (`Delete`), permanent delete (`Shift+Delete`, symlink-safe), Restore from Bin, Properties with editable POSIX permissions, Open in Terminal.
- **Icons**: system MIME icons and grid-view image thumbnails; the app itself ships a folder-based icon (folder in front of a background folder) in `hicolor` (SVG + 32/48/64/128/256 PNG sizes).

## Dependencies (Debian 13 / trixie)

`python3`, `python3-gi`, `gir1.2-gtk-3.0`, `adwaita-icon-theme`, `gnome-themes-extra-data`, `hicolor-icon-theme`, `gvfs`, `gvfs-daemons`, `gvfs-backends`, `udisks2`, `shared-mime-info`, `xdg-utils`.

## Rebuild

```sh
sh build.sh [output-directory]
```

The script stages `pkg/` and runs `dpkg-deb --build`. Requires only `dpkg-deb`.

## Changes in 1.10

Two follow-up audit fixes on 1.9:
- **`run_bg()` always dispatches its completion callback on the GTK main thread**, even when the window is destroyed mid-operation, and the DnD `finished()` callback is idempotent and exception-safe — so a `Gdk.DragContext` always receives `context.finish()` instead of hanging unfinished.
- **Inaccessible CLI file arguments** now fall back to the file's parent folder when `query_info()` fails, instead of trying to navigate to the file URI itself.

## Changes in 1.9

Independent audit fixes ([FILES_AUDIT_1_8_INDEPENDENT.md](../FILES_AUDIT_1_8_INDEPENDENT.md)):
- **Recursive folder copy/paste and drag-and-drop**: `copy_tree()` copies directory trees via GIO without following symlinks; cross-filesystem cut/move of folders falls back to copy + delete when `g_file_move()` returns `G_IO_ERROR_WOULD_RECURSE`.
- **Cut clipboard** is now cleared only when every cut item succeeded, so partial failures leave valid sources on the clipboard.
- **Recursive search** uses `Gio.FileQueryInfoFlags.NOFOLLOW_SYMLINKS`, a visited-folder set, and a directory cap to prevent symlink cycles and UI freezes.
- **Background operations** no longer refresh or show error dialogs on a destroyed window.
- `build.sh [output-directory]` now creates the output directory if missing.
- **Relative location-bar paths** (e.g. `Documents`, `../Pictures`) resolve against the current folder or home directory.
- The **Eject button** is insensitive on unmounted, non-ejectable devices, and status is only reported when something was actually unmounted/ejected.
- **`files /path/to/file.txt`** now opens the parent folder and selects the file instead of just opening the parent.

## Changes in 1.8

- Fixed eject/unmount on USB sticks: `unmount_with_operation()` and `eject_with_operation()` were called with the completion callback in the `cancellable` argument (4 args instead of 5), so unmount/eject never completed. Eject now unmounts all mounted volumes on the drive and then calls `drive.eject_with_operation()` with the correct arguments, navigating away if the open folder was on that device.

## Changes in 1.7

- Fixed live USB hot-plug: `Gio.VolumeMonitor` signal callbacks were inline lambdas capturing the window and got garbage-collected shortly after startup, so newly plugged devices didn't appear until restarting Files. Callbacks are now kept alive and disconnected on window destroy.
- Fixed "Device ... is already mounted" error when clicking a device: sidebar actions now resolve the current volume/mount from `Gio.VolumeMonitor` by URI/UUID/name and open an existing mount directly instead of trying to mount it again.
- Fixed eject on USB sticks: the ⏏ button now always uses `drive.eject_with_operation()` with a parented `Gtk.MountOperation` (unmounting first if needed), instead of calling unmount on an unmounted device.

## Changes in 1.6

- Fixed clicking unmounted USB sticks / memory cards in Devices: `Gio.Volume.mount()` was called with the completion callback in the `cancellable` argument, so the device never mounted or opened. It now passes a `Gtk.MountOperation` with the parent window and the callback in the correct position, and navigates to the mounted folder (this also fixes `set_parent()` in unmount).
- The ⏏ button on an unmounted device now ejects it safely instead of showing "Device is not mounted"; unmounted volumes are also tracked on their sidebar row so eject/right-click actions work before mounting.

## Changes in 1.5

- Added `gnome-themes-extra-data` to package dependencies so the `Adwaita-dark` GTK 3 theme stylesheet is installed automatically — dark mode works out of the box on desktop spins that select `Adwaita-dark` (e.g. Tessera), in addition to stock Debian GNOME.

## Changes in 1.4

- Fixed right-click menu actions: GTK emits `deactivate` before `GtkMenuItem::activate`, so deferred menu destruction until after the action completes ([RUNTIME_AUDIT_REPORT.md](../RUNTIME_AUDIT_REPORT.md)).
- Enabled drag/rubber-band selection in both icon and detail views (`GTK_SELECTION_MULTIPLE`, `set_rubber_banding(True)`), and switched drag sources to `enable_model_drag_source()` so GTK's generic button-1 drag gesture cannot steal blank-area rubber-band drags; also fixes `Ctrl+A` in grid view while preserving file DnD.
- Fixed permanent delete of folders in the Bin and Empty Bin: GVfs allows only a direct top-level `delete()` on `trash:///` items, no recursion into trashed folders.
- Follows the desktop light/dark theme via the freedesktop Settings portal (`org.freedesktop.appearance color-scheme`) with live `SettingChanged` updates and GSettings fallback.

## Changes in 1.3

- Documentation audit against Debian Policy, GTK 3/GIO/GVfs, freedesktop Desktop Entry / Menu / Icon Theme / Trash / XDND specs: [DOCS_AUDIT_REPORT.md](../DOCS_AUDIT_REPORT.md).
- Fixed **Restore from Bin**: `trash::orig-path` is a GIO `BYTE_STRING` attribute; now read via `get_attribute_byte_string()` (previously `get_attribute_string()` always returned `None`), recreate missing parent folders, and reject unsafe/relative restore paths.
- Packaging: added `Replaces: files-app` beside `Conflicts: files-app` (Debian Policy §7.4), fixed `postrm` to cover `remove|purge|disappear` and prefer Debian's `update-icon-caches`, removed source-only `Rules-Requires-Root` from binary control, dropped unused `X-GNOME-UsesNotifications` desktop key, and added a 256×256 icon.
- Interop: generic `text/uri-list` / bookmark URI scheme parsing (GVfs `smb://`, `mtp://`, etc. and `#` comments), `Gtk.SelectionData.set_uris()` for drag sources, explicit `__gpointer__` C pointer resolution for the clipboard, and capability-gated/memory-clean context menus.
- Changed the application icon to a **folder icon** (background folder kept, foreground document replaced by a second folder).

## Changes in 1.2

- Fixed right-click context menus (files and sidebar): call `menu.show_all()` and `popup_at_pointer()` so menus actually appear.
- Fixed free-space status bar: use GIO attribute `filesystem::free` instead of nonexistent `filesystem::free-size`.

## Changes in 1.1

- Fixed `Ctrl+L` location bar and search submission (removed conflicting global Return shortcut).
- Made permanent delete / Empty Bin symlink-safe (`NOFOLLOW_SYMLINKS`).
- Added real `text/uri-list` clipboard ownership for interop with other file managers, and moved clipboard clearing to the GTK main thread.
- Fixed search item count, sort-order preservation, oversized list thumbnails, duplicate/invalid context-menu entries, file paths in the location bar, `file://` path completion, drag-and-drop completion reporting, mount query error handling, drive hot-plug signals, truncated folder-size indication, and non-atomic bookmark writes.
- Updated Debian metadata (`Conflicts: files-app`, `Homepage`, `Vcs-*`, maintainer) and namespaced the D-Bus application ID to `io.github.aliasaf_web.files`.

## License

GPL-3+ — see the copyright file generated by `build.sh` into `DEBIAN/copyright`.
