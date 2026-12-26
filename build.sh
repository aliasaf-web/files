#!/bin/sh
# Build the real Debian package: files_1.10_all.deb
set -e

ROOT="$(cd "$(dirname "$0")" && pwd)"
OUT="${1:-$ROOT}"
PKG="$ROOT/pkg"
mkdir -p "$OUT"

rm -rf "$PKG"
mkdir -p "$PKG/DEBIAN" \
         "$PKG/usr/bin" \
         "$PKG/usr/share/applications" \
         "$PKG/usr/share/icons/hicolor/scalable/apps" \
         "$PKG/usr/share/doc/files"

# Application
install -m 0755 "$ROOT/files" "$PKG/usr/bin/files"

# Desktop entry and icons
install -m 0644 "$ROOT/files.desktop" "$PKG/usr/share/applications/files.desktop"
install -m 0644 "$ROOT/files.svg" "$PKG/usr/share/icons/hicolor/scalable/apps/files.svg"
for size in 32 48 64 128 256; do
    if [ -f "$ROOT/files-$size.png" ]; then
        mkdir -p "$PKG/usr/share/icons/hicolor/${size}x${size}/apps"
        install -m 0644 "$ROOT/files-$size.png" "$PKG/usr/share/icons/hicolor/${size}x${size}/apps/files.png"
    fi
done

# Control metadata
cat > "$PKG/DEBIAN/control" <<'EOF'
Package: files
Version: 1.10
Section: utils
Priority: optional
Architecture: all
Conflicts: files-app
Replaces: files-app
Depends: python3 (>= 3.11), python3-gi, gir1.2-gtk-3.0, adwaita-icon-theme, gnome-themes-extra-data, hicolor-icon-theme, gvfs, gvfs-daemons, gvfs-backends, udisks2, shared-mime-info, xdg-utils
Maintainer: aliasaf-web <aliasaf-web@users.noreply.github.com>
Homepage: https://github.com/aliasaf-web/files
Vcs-Git: https://github.com/aliasaf-web/files.git
Vcs-Browser: https://github.com/aliasaf-web/files
Description: Simple native file manager for Debian
 A lightweight GTK 3 file manager built on GIO and GVfs, named "Files".
 .
 Includes icon and detail views, breadcrumb navigation, location bar,
 folder search, hidden-file toggle, clipboard and drag-and-drop with
 text/uri-list interoperability, file properties with editable permissions,
 bookmarks, a Bin (Trash) with restore and empty, and live detection of
 USB sticks and other removable drives with safe unmount and eject.
EOF

cat > "$PKG/DEBIAN/postinst" <<'EOF'
#!/bin/sh
set -e
if command -v update-desktop-database >/dev/null 2>&1; then
    update-desktop-database /usr/share/applications >/dev/null 2>&1 || true
fi
if command -v update-icon-caches >/dev/null 2>&1; then
    update-icon-caches /usr/share/icons/hicolor >/dev/null 2>&1 || true
elif command -v gtk-update-icon-cache >/dev/null 2>&1; then
    gtk-update-icon-cache -f -t /usr/share/icons/hicolor >/dev/null 2>&1 || true
fi
EOF
chmod 0755 "$PKG/DEBIAN/postinst"

cat > "$PKG/DEBIAN/postrm" <<'EOF'
#!/bin/sh
set -e
case "$1" in
    remove|purge|disappear)
        if command -v update-desktop-database >/dev/null 2>&1; then
            update-desktop-database -q /usr/share/applications >/dev/null 2>&1 || true
        fi
        if command -v update-icon-caches >/dev/null 2>&1; then
            update-icon-caches /usr/share/icons/hicolor >/dev/null 2>&1 || true
        elif command -v gtk-update-icon-cache >/dev/null 2>&1; then
            gtk-update-icon-cache -f -t /usr/share/icons/hicolor >/dev/null 2>&1 || true
        fi
        ;;
esac
EOF
chmod 0755 "$PKG/DEBIAN/postrm"

cat > "$PKG/usr/share/doc/files/copyright" <<'EOF'
Format: https://www.debian.org/doc/packaging-manuals/copyright-format/1.0/
Upstream-Name: files
Source: https://github.com/aliasaf-web/files

Files: *
Copyright: 2026 aliasaf-web
License: GPL-3+
 This program is free software: you can redistribute it and/or modify
 it under the terms of the GNU General Public License as published by
 the Free Software Foundation, either version 3 of the License, or
 (at your option) any later version.
 .
 This program is distributed in the hope that it will be useful,
 but WITHOUT ANY WARRANTY; without even the implied warranty of
 MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 GNU General Public License for more details.
 .
 On Debian systems, the complete text of the GNU General Public
 License version 3 can be found in /usr/share/common-licenses/GPL-3.
EOF

dpkg-deb --root-owner-group --build "$PKG" "$OUT/files_1.10_all.deb"
echo "Built: $OUT/files_1.10_all.deb"
