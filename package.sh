#!/bin/sh
set -eu
test "$(dpkg --print-architecture)" = amd64
version=$(cat VERSION)
root=$(mktemp -d)
trap 'rm -rf "$root"' EXIT
mkdir -p "$root/DEBIAN" "$root/usr/bin" "$root/usr/share/applications" out
cc -std=gnu11 -Os -Wall -Werror=implicit-function-declaration -Werror=incompatible-pointer-types \
  $(dpkg-buildflags --get CFLAGS) $(dpkg-buildflags --get CPPFLAGS) \
  src/files.c -o "$root/usr/bin/aliasaf-files" $(pkg-config --libs --cflags libadwaita-1) $(dpkg-buildflags --get LDFLAGS)
strip "$root/usr/bin/aliasaf-files"
desktop="$root/usr/share/applications/io.github.aliasaf_web.Files.desktop"
cat >"$desktop" <<EOF
[Desktop Entry]
Name=Files
Comment=Browse and manage folders
Type=Application
Icon=system-file-manager
Exec=aliasaf-files %U
Terminal=false
Categories=System;FileManager;
MimeType=inode/directory;
StartupNotify=true
EOF
desktop-file-validate "$desktop"
cat >"$root/DEBIAN/control" <<EOF
Package: aliasaf-files
Version: $version
Architecture: amd64
Maintainer: aliasaf-web <360633034+aliasaf-web@users.noreply.github.com>
Section: utils
Priority: optional
Depends: libc6 (>= 2.41), libgtk-4-1 (>= 4.18), libadwaita-1-0 (>= 1.7), libglib2.0-0t64 (>= 2.84), libgdk-pixbuf-2.0-0, gvfs, gvfs-backends, libarchive-tools, adwaita-icon-theme, x-terminal-emulator
Description: Lightweight GTK file manager for Debian 13
EOF
chmod 755 "$root"
dpkg-deb --root-owner-group --build "$root" "out/aliasaf-files_${version}_amd64.deb"
