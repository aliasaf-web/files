# Files

A native C file manager for Debian 13 on AMD64, built with GTK 4, libadwaita and GIO.

Download the .deb from [Releases](https://github.com/aliasaf-web/files/releases/latest). In the download folder, install or upgrade with the command shown on the release page. The package is named `aliasaf-files` so it can coexist with other file managers. Launch **Files** or run `aliasaf-files`.

## Using Files

- Double-click to open. Right-click an item for Open With, rename, properties and archive actions. Select multiple items with Ctrl or Shift.
- Drag to copy. Use Cut and Paste inside Files to move. Existing names stop a batch. Earlier operations and partial copies can remain. Moving directories between different filesystems may require copying, verifying, then trashing the originals.
- Delete sends items to Trash. Open Trash and choose Restore Selected to recover items. Empty Trash permanently removes everything in Trash after confirmation, including hidden and filtered items. Cancel is the default.
- Search matches names in the current folder. Image previews load for local images under 32 MiB supported by GdkPixbuf.
- ZIP compression uses the first selected name. Extraction creates a separate folder beside the archive. Both commands use Debian’s bsdtar.
- Choose System, Light or Dark under Appearance. View preferences and bookmarks are saved in `$XDG_CONFIG_HOME/aliasaf-files.ini` (normally `~/.config/aliasaf-files.ini`).
- Removable drives and Trash use the desktop session’s GIO/GVfs services. Open in Terminal launches the system terminal in the current local directory.

| Shortcut | Action |
| --- | --- |
| Ctrl+T / Ctrl+W | New tab / close tab |
| Alt+Left / Right / Up | Back / forward / parent |
| Ctrl+L / Ctrl+F / Esc | Edit path / search / leave search |
| Ctrl+1 / Ctrl+2 | Grid / list |
| Ctrl+H / Ctrl+D | Toggle hidden files / bookmark |
| Ctrl+Shift+N | New folder |
| Ctrl+A / X / C / V | Select all / cut / copy / paste |
| F2 / Delete / Alt+Enter | Rename / trash / properties |
| F5 | Reload |

## Build

On Debian 13 AMD64 with a desktop session:

```sh
sudo apt install build-essential pkg-config libadwaita-1-dev desktop-file-utils
sh package.sh
sudo apt install ./out/aliasaf-files_$(cat VERSION)_amd64.deb
aliasaf-files --self-test
```

The workflow installs the package in a fresh Debian container and runs a graphical smoke test under Xvfb. Increment VERSION for a new release. A build with an existing tag leaves the published files intact.
