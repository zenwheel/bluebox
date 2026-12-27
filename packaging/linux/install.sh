#!/bin/sh
# What a Linux package of Blue Box installs, in one place: the Arch package
# (packaging/arch/PKGBUILD's package()) and the Debian one
# (packaging/debian/rules) both stage their files with it.
#
#   sh packaging/linux/install.sh DESTDIR BINARY [LICENCES]
#
# DESTDIR is the staging root, BINARY the built bluebox (its GTK 4 host is
# in it), LICENCES where under DESTDIR the licence texts go (default
# usr/share/licenses/bluebox, Arch's place; Debian's rules give
# usr/share/doc/bluebox/licenses beside its copyright file).
#
# Installed under /usr: bin/bluebox; the desktop entries: the shell's, the
# "Blue Box" in the applications menu (applications/local.bluebox.Shell.desktop,
# running `bluebox shell`), and the one that opens classic programs,
# archives and disk images (applications/bluebox.desktop); the
# MIME types it names that freedesktop.org.xml lacks (mime/packages/
# bluebox.xml); the icon (icons/hicolor/scalable/apps/bluebox.svg); the
# xscreensaver hack (libexec/xscreensaver/bluebox-afterdark and
# xscreensaver/config/bluebox-afterdark.xml); the section-1 man page
# (share/man/man1/bluebox.1, which each package system compresses itself);
# the README; and the licences of Blue Box and of what is built into it (the
# LGPL MACE and FFmpeg decoders, SGI's tessellator, the bitmap fonts'
# faces, the word lists).
#
# Files another branch adds (a GUI helper, data the program reads at run
# time) go here, so both packages get them.

set -eu

if [ $# -lt 2 ] || [ $# -gt 3 ]; then
	echo "usage: sh packaging/linux/install.sh DESTDIR BINARY [LICENCES]" >&2
	exit 2
fi
dest=$1
bin=$2
licences=${3:-usr/share/licenses/bluebox}
root=$(cd "$(dirname "$0")/../.." && pwd)
here=$root/packaging/linux

install -d "$dest/usr/bin" "$dest/usr/share/applications" "$dest/usr/share/mime/packages" \
	"$dest/usr/share/icons/hicolor/scalable/apps" "$dest/usr/share/man/man1" \
	"$dest/usr/share/doc/bluebox" "$dest/$licences/Fonts"
install -m 755 "$bin" "$dest/usr/bin/bluebox"
# Debugging information out, the symbol table kept: hibernation reads the
# binary's own .symtab (each file's statics, branch linuxhib), so neither
# package system's strip (which drops it) is used.  llvm-objcopy (Swift's
# toolchain has it) where there is one: GNU strip 2.46 refuses the
# attributes lld writes on aarch64.
if command -v llvm-objcopy >/dev/null 2>&1; then
	llvm-objcopy --strip-debug "$dest/usr/bin/bluebox"
else
	objcopy --strip-debug "$dest/usr/bin/bluebox"
fi
install -m 644 "$here/bluebox.desktop" "$dest/usr/share/applications/bluebox.desktop"
install -m 644 "$here/local.bluebox.Shell.desktop" "$dest/usr/share/applications/local.bluebox.Shell.desktop"
install -m 644 "$here/bluebox.xml" "$dest/usr/share/mime/packages/bluebox.xml"
install -m 644 "$here/bluebox.svg" "$dest/usr/share/icons/hicolor/scalable/apps/bluebox.svg"
# The man page (man bluebox); each package system compresses it: makepkg's
# zipman gzips it, Debian's dh_compress does for anything under share/man.
install -m 644 "$here/bluebox.1" "$dest/usr/share/man/man1/bluebox.1"
install -m 644 "$root/README.md" "$dest/usr/share/doc/bluebox/README.md"
# The screen saver as an xscreensaver hack: bluebox-afterdark (a link to
# bluebox, which takes the name as `screensaver --xscreensaver`) and its
# description for xscreensaver-settings (ScreenSaverDaemon.swift).
install -d "$dest/usr/libexec/xscreensaver" "$dest/usr/share/xscreensaver/config"
ln -sf ../../bin/bluebox "$dest/usr/libexec/xscreensaver/bluebox-afterdark"
install -m 644 "$here/bluebox-afterdark.xml" "$dest/usr/share/xscreensaver/config/bluebox-afterdark.xml"

install -m 644 "$root/LICENSE" "$dest/$licences/LICENSE"
install -m 644 "$root/Sources/MACE/COPYING.LGPLv2.1" "$dest/$licences/MACE-COPYING.LGPLv2.1"
install -m 644 "$root/Sources/FFDecoders/COPYING.LGPLv2.1" "$dest/$licences/FFDecoders-COPYING.LGPLv2.1"
install -m 644 "$root/Sources/GLUTess/LICENSE.FreeB" "$dest/$licences/GLUTess-LICENSE.FreeB"
install -m 644 "$root/Resources/Words/LICENSE.txt" "$dest/$licences/Words-LICENSE.txt"
# The fonts' sources, readmes and licences (Resources/Fonts/README.md says
# which face is under which), without the strikes themselves.
(cd "$root/Resources/Fonts" && find . -type f ! -name '*.bdf' ! -name '*.rs') | while read -r f; do
	install -d "$dest/$licences/Fonts/$(dirname "$f")"
	install -m 644 "$root/Resources/Fonts/$f" "$dest/$licences/Fonts/$f"
done
