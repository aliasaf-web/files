# Files

A native C file manager for Debian 13 on AMD64, built with GTK 4, libadwaita and GIO.

Download the .deb from [Releases](https://github.com/aliasaf-web/files/releases/latest). In the download folder, install or upgrade with the command shown on the release page. The package is named `aliasaf-files` so it can coexist with other file managers. Launch **Files** or run `aliasaf-files`.

## Using Files

- Double-click to open. Right-click an item for Open With, rename, properties and archive actions. Select multiple items with Ctrl or Shift.
- Drag within Files to move on the same filesystem or copy between filesystems. Hold Ctrl to copy or Shift to request a move. Drops from other applications copy. Drop on a sidebar folder to use it as the destination.
- Copy into the same directory to make a numbered duplicate. For name conflicts choose Skip, Keep Both, Cancel or Replace (regular files only). Failed and skipped items from an internal cut remain available for another paste. Press Escape to clear a cut.
- The progress bar counts top-level items and tracks current file progress. Cancelling stops remaining work. Completed items are kept. For cross-device moves that require copying, Files publishes the copy before trashing the source. If Trash is unavailable, the original remains and Files reports the error. Verify the copy before emptying Trash.
- Delete sends items to Trash. Open Trash and choose Restore Selected to recover items. Empty Trash permanently removes everything in Trash after confirmation, including hidden and filtered items. Cancel is the default. Shift+Delete permanently removes selected items after confirmation. Ctrl+Z attempts to restore the last set moved to Trash in this session. If multiple entries share the same original path, use Restore Selected manually.
- Search matches names in the current folder. Image previews load for local images under 32 MiB supported by GdkPixbuf.
- Choose a ZIP name when compressing. Extraction creates a separate folder beside the archive. Both commands use Debian’s bsdtar.
- Choose System, Light or Dark under Appearance. View preferences and bookmarks are saved in `$XDG_CONFIG_HOME/aliasaf-files.ini` (normally `~/.config/aliasaf-files.ini`).
- Removable drives and Trash use the desktop session’s GIO/GVfs services. Open in Terminal launches the system terminal in the current local directory.

| Shortcut | Action |
| --- | --- |
| Ctrl+T / Ctrl+W | New tab / close tab (middle-click folders for a new tab) |
| Alt+Left / Right / Up | Back / forward / parent |
| Ctrl+L / Ctrl+F / Esc | Edit path / search / leave search |
| Ctrl+1 / Ctrl+2 | Grid / list |
| Ctrl+H / Ctrl+D | Toggle hidden files / bookmark |
| Ctrl+Shift+N | New folder |
| Ctrl+A / X / C / V | Select all / cut / copy / paste |
| F2 / Delete / Alt+Enter | Rename / trash / properties |
| Ctrl+Z / Shift+Delete | Undo last move to Trash / confirm permanent deletion |
| F5 | Reload |

## Build

On Debian 13 AMD64 with a desktop session:

```sh
sudo apt install build-essential pkg-config libadwaita-1-dev desktop-file-utils
sh package.sh
sudo apt install ./out/aliasaf-files_$(cat VERSION)_amd64.deb
aliasaf-files --self-test
```

The workflow installs the package in a fresh Debian container and runs a graphical smoke test under Xvfb plus ZIP and Trash round trips in a temporary home directory. Increment VERSION for a new release. A build with an existing tag leaves the published files intact.
