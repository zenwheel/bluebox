#!/bin/sh
# The shells' tab completion for bluebox in a Linux package, made by the
# built bluebox itself (`bluebox completions`, from its command table) and
# put where the distribution's bash, zsh and fish look: the Arch package
# (packaging/arch/PKGBUILD's package()) and the Debian one
# (packaging/debian/rules) both stage them with it.
#
#   sh packaging/linux/completions.sh DESTDIR BINARY ZSHDIR
#
# bash: usr/share/bash-completion/completions/bluebox; zsh: ZSHDIR/_bluebox
# (Debian's usr/share/zsh/vendor-completions, Arch's
# usr/share/zsh/site-functions); fish:
# usr/share/fish/vendor_completions.d/bluebox.fish.

set -eu

if [ $# -ne 3 ]; then
	echo "usage: sh packaging/linux/completions.sh DESTDIR BINARY ZSHDIR" >&2
	exit 2
fi
dest=$1
bin=$2
zsh=$3

install -d "$dest/usr/share/bash-completion/completions" "$dest/$zsh" "$dest/usr/share/fish/vendor_completions.d"
"$bin" completions bash >"$dest/usr/share/bash-completion/completions/bluebox"
"$bin" completions zsh >"$dest/$zsh/_bluebox"
"$bin" completions fish >"$dest/usr/share/fish/vendor_completions.d/bluebox.fish"
chmod 644 "$dest/usr/share/bash-completion/completions/bluebox" "$dest/$zsh/_bluebox" \
	"$dest/usr/share/fish/vendor_completions.d/bluebox.fish"
