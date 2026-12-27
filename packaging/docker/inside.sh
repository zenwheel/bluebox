#!/bin/sh
# The container side of scripts/linux/package.sh: run in its build and test
# images, with the repository read-only at /src and the output folder at
# /out.  Not for running by hand.
#
#   inside.sh arch-build ARCHVER ARCH       makepkg (as the user builder)
#   inside.sh deb-build ARCHVER DEBVER SUITE  dpkg-buildpackage
#   inside.sh repo SUITE...                 the apt repository in /out/apt
#   inside.sh test deb|arch RESULTS         the checks, after the image's install

set -eu

# arch-build: the AUR's files and the package, as an AUR user makes it.
arch_build() {
	archver=$1
	arch=$2
	mkdir -p ~/work
	cd ~/work
	cp /out/aur/bluebox/PKGBUILD .
	cp "/out/src/bluebox-$archver.tar.gz" .
	# (written aside and renamed: the other architecture's build may be
	# writing the same file at the same time, under make -j)
	makepkg --printsrcinfo >"/out/aur/bluebox/.SRCINFO.$arch"
	mv "/out/aur/bluebox/.SRCINFO.$arch" /out/aur/bluebox/.SRCINFO
	# swift is in /opt/swift, not a pacman package: no dependency check
	# (the image has installed the rest from the PKGBUILD's own lists).
	# (Arch Linux ARM's makepkg.conf makes .pkg.tar.xz; Arch's, .zst.)
	PKGEXT=.pkg.tar.zst makepkg -f --nodeps --noconfirm
	cp ./*.pkg.tar.zst "/out/arch/$arch/"
	# A detached signature beside each package, so `pacman -U URL` (which
	# also fetches URL.sig) can verify it.  Signed with the apt
	# repository's key (/key.asc, mounted from BLUEBOX_APT_KEY); its public
	# half is written as bluebox-archive-keyring.gpg for a client (and the
	# arch test) to trust.  No key: the packages are left unsigned.
	if [ -f /key.asc ]; then
		GNUPGHOME=$(mktemp -d)
		export GNUPGHOME
		gpg --batch --import /key.asc
		fpr=$(gpg --batch --with-colons --list-secret-keys | awk -F: '/^fpr/ { print $10; exit }')
		for p in /out/arch/"$arch"/bluebox-[0-9]*.pkg.tar.zst; do
			gpg --batch --yes -u "$fpr" --detach-sign --no-armor -o "$p.sig" "$p"
		done
		# (written aside and renamed: the other architecture's build may be
		# writing the same file at the same time, under make -j)
		gpg --batch --export "$fpr" >"/out/arch/.keyring.$arch"
		mv "/out/arch/.keyring.$arch" /out/arch/bluebox-archive-keyring.gpg
		rm -rf "$GNUPGHOME"
	fi
	for p in ./bluebox-[0-9]*.pkg.tar.zst; do
		echo "== $p"
		pacman -Qip "$p"
		echo "== namcap"
		namcap "$p" || true
		echo "== files"
		pacman -Qlpq "$p"
	done >"/out/arch/$arch/info.txt" 2>&1
}

# deb-build: in a fixed place, so that SwiftPM's folder (BLUEBOX_SCRATCH, a
# volume) serves the next build of the suite too.
deb_build() {
	archver=$1
	debver=$2
	suite=$3
	rm -rf /work
	mkdir -p /work/bluebox
	cd /work/bluebox
	tar -xzf "/out/src/bluebox-$archver.tar.gz" --strip-components=1
	cp -R packaging/debian debian
	maint=$(sed -n 's/^Maintainer: //p' debian/control)
	{
		printf 'bluebox (%s-1~%s) %s; urgency=medium\n\n' "$debver" "$suite" "$suite"
		printf '  * Built from %s.\n\n' "$archver"
		printf ' -- %s  %s\n' "$maint" "$(date -R)"
	} >debian/changelog
	dpkg-buildpackage -b -us -uc
	cd /work
	for f in ./*.deb ./*.ddeb ./*.buildinfo ./*.changes; do
		if [ -e "$f" ]; then
			cp "$f" "/out/deb/$suite/"
		fi
	done
	for d in ./bluebox_*.deb; do
		echo "== $d"
		dpkg-deb --info "$d"
		echo "== contents"
		dpkg-deb --contents "$d"
		echo "== lintian"
		lintian --no-tag-display-limit "$d" || true
	done >"/out/deb/$suite/info-$(dpkg --print-architecture).txt" 2>&1
}

# repo: pool/main/b/bluebox/ holds every suite's .debs (their versions say
# their suite, ~noble), dists/SUITE/main/binary-ARCH/Packages(.gz) list a
# suite's, dists/SUITE/Release sums them; InRelease and Release.gpg sign it
# with /key.asc's key, or a throwaway one (BLUEBOX_APT_TEST_KEY), or not at all.
repo() {
	apt=/out/apt
	rm -rf "$apt"
	mkdir -p "$apt/pool/main/b/bluebox"
	for suite in "$@"; do
		cp /out/deb/"$suite"/bluebox_*.deb "$apt/pool/main/b/bluebox/"
	done
	cd "$apt"
	apt-ftparchive packages pool/main >/tmp/all-packages
	for suite in "$@"; do
		archs=
		for deb in pool/main/b/bluebox/bluebox_*~"$suite"_*.deb; do
			a=$(dpkg-deb -f "$deb" Architecture)
			case " $archs " in
			*" $a "*) ;;
			*) archs="$archs $a" ;;
			esac
		done
		archs=${archs# }
		for a in $archs; do
			dir=dists/$suite/main/binary-$a
			mkdir -p "$dir"
			# The paragraphs whose file is this suite's and architecture's.
			awk -v want="~${suite}_$a.deb" '
				BEGIN { RS = ""; ORS = "\n\n" }
				{
					n = split($0, line, "\n")
					for (i = 1; i <= n; i++)
						if (line[i] ~ /^Filename: / && substr(line[i], length(line[i]) - length(want) + 1) == want)
							print
				}' /tmp/all-packages >"$dir/Packages"
			gzip -9nkf "$dir/Packages"
		done
		apt-ftparchive \
			-o APT::FTPArchive::Release::Origin=BlueBox \
			-o APT::FTPArchive::Release::Label=BlueBox \
			-o APT::FTPArchive::Release::Suite="$suite" \
			-o APT::FTPArchive::Release::Codename="$suite" \
			-o APT::FTPArchive::Release::Architectures="$archs" \
			-o APT::FTPArchive::Release::Components=main \
			-o APT::FTPArchive::Release::Description="Blue Box for $suite" \
			release "dists/$suite" >/tmp/Release
		mv /tmp/Release "dists/$suite/Release"
	done
	GNUPGHOME=$(mktemp -d)
	export GNUPGHOME
	key=
	if [ -f /key.asc ]; then
		gpg --batch --import /key.asc
	elif [ -n "${BLUEBOX_APT_TEST_KEY:-}" ]; then
		gpg --batch --passphrase '' --quick-gen-key \
			'Blue Box TEST ONLY (throwaway, never publish)' ed25519 sign 1d
	fi
	key=$(gpg --batch --with-colons --list-secret-keys 2>/dev/null | awk -F: '/^fpr/ { print $10; exit }')
	if [ -n "$key" ]; then
		gpg --batch --export "$key" >bluebox-archive-keyring.gpg
		for suite in "$@"; do
			gpg --batch --yes -u "$key" --clearsign -o "dists/$suite/InRelease" "dists/$suite/Release"
			gpg --batch --yes -u "$key" -abs -o "dists/$suite/Release.gpg" "dists/$suite/Release"
		done
		signed='Signed-By: /usr/share/keyrings/bluebox-archive-keyring.gpg'
	else
		signed='Trusted: yes'
	fi
	rm -rf "$GNUPGHOME"
	# What a user puts in /etc/apt/sources.list.d as bluebox.sources (with
	# the keyring in /usr/share/keyrings), naming BLUEBOX_APT_URL: one for each
	# suite, since a suite's .debs are built against its own libraries and
	# apt would take the newer-sorting suite's from a list of them all.
	rm -f bluebox.sources bluebox-*.sources
	for suite in "$@"; do
		printf '%s\n' 'Types: deb' "URIs: ${BLUEBOX_APT_URL:-https://REPOSITORY-HOST/apt}" "Suites: $suite" \
			'Components: main' "$signed" >"bluebox-$suite.sources"
	done
	find . -type f | sort
}

# test: with no network, after the image installed the package through
# the system's package manager.  What was installed; its libraries all
# found; the desktop entry valid; the MIME types known; the icon loadable;
# `bluebox` answering; the shell's window on Xvfb, its WM_CLASS its entry's;
# a program (PROGRAM, if given) run headless and in a window, its WM_CLASS
# bluebox.desktop's; then the package removed and its files gone.
fail=0
check() { # what, command...
	what=$1
	shift
	if "$@"; then
		echo "ok: $what"
	else
		echo "FAILED: $what"
		fail=1
	fi
}

# The shells find bluebox's tab completion where the package put it:
# bash-completion loads it on demand, zsh's compinit from its fpath.
bash_finds_completion() {
	# shellcheck disable=SC2016 # the script is bash's
	bash -c '. /usr/share/bash-completion/bash_completion
		if declare -F _comp_load >/dev/null; then _comp_load bluebox; else _completion_loader bluebox; fi
		complete -p bluebox' 2>&1 | grep -q ' _bluebox bluebox$'
}
zsh_finds_completion() {
	# shellcheck disable=SC2016 # the script is zsh's
	zsh -f -c 'autoload -Uz compinit; compinit -u -d /tmp/zcompdump; [[ ${_comps[bluebox]} == _bluebox ]]'
}

# The WM_CLASS of each top-level window on $DISPLAY.
window_classes() {
	xwininfo -root -children | awk '$1 ~ /^0x/ { print $1 }' | while read -r w; do
		xprop -id "$w" WM_CLASS 2>/dev/null | grep -v 'not found' || true
	done
}

run_test() {
	kind=$1
	res=$2
	mkdir -p "$res"
	echo "== installed"
	cat /var/log/bluebox-install.log
	if [ "$kind" = deb ]; then
		files=$(dpkg -L bluebox)
		licences=/usr/share/doc/bluebox/licenses
		zsh_completions=/usr/share/zsh/vendor-completions
	else
		files=$(pacman -Qlq bluebox)
		licences=/usr/share/licenses/bluebox
		zsh_completions=/usr/share/zsh/site-functions
	fi
	printf '%s\n' "$files" >"$res/files.txt"
	ls -l /usr/bin/bluebox
	ldd /usr/bin/bluebox >"$res/ldd.txt" 2>&1
	check "every library found" sh -c "! grep -q 'not found' '$res/ldd.txt'"
	check "desktop entry valid" desktop-file-validate /usr/share/applications/bluebox.desktop
	check "the shell's desktop entry valid" desktop-file-validate /usr/share/applications/local.bluebox.Shell.desktop
	check "the shell's entry runs bluebox shell" grep -qx 'Exec=bluebox shell' /usr/share/applications/local.bluebox.Shell.desktop
	check "MIME types registered" grep -qx 'application/x-compactpro' /usr/share/mime/types
	check "*.cpt is Compact Pro" grep -q 'application/x-compactpro:\*\.cpt' /usr/share/mime/globs2
	icon=/usr/share/icons/hicolor/scalable/apps/bluebox.svg
	check "icon installed" test -s "$icon"
	check "both entries name the icon" sh -c "grep -qx 'Icon=bluebox' /usr/share/applications/bluebox.desktop &&
		grep -qx 'Icon=bluebox' /usr/share/applications/local.bluebox.Shell.desktop"
	# GNOME's loaders (glycin) know an SVG by its first 256 bytes only.
	check "icon reads as SVG by its first bytes" sh -c "head -c 256 '$icon' | grep -q '<svg '"
	if command -v gdk-pixbuf-csource >/dev/null 2>&1; then
		check "icon loads (gdk-pixbuf)" sh -c "gdk-pixbuf-csource --raw '$icon' >/dev/null 2>'$res/icon-load.txt'"
	fi
	check "bash completion installed" test -s /usr/share/bash-completion/completions/bluebox
	check "zsh completion installed" test -s "$zsh_completions/_bluebox"
	check "fish completion installed" test -s /usr/share/fish/vendor_completions.d/bluebox.fish
	check "bash finds its completion" bash_finds_completion
	check "zsh finds its completion" zsh_finds_completion
	check "licences installed" test -d "$licences/Fonts"
	# The man page, installed and compressed by the package system (both
	# gzip it), found by man and rendering.
	check "man page installed" test -f /usr/share/man/man1/bluebox.1.gz
	check "man -w bluebox resolves" sh -c "man -w bluebox | grep -q '/man1/bluebox\.1'"
	check "man bluebox renders" sh -c "man bluebox 2>/dev/null | grep -q BLUEBOX"
	bluebox >"$res/usage.txt" 2>&1 || true
	check "bluebox answers (usage)" grep -q 'bluebox run' "$res/usage.txt"
	# The shell's window says the app ID its entry is named for (the
	# dock's match: X11's WM_CLASS here, Wayland's app ID the same).
	HOME=/tmp/shell-home
	export HOME
	mkdir -p "$HOME"
	Xvfb :8 -screen 0 1024x768x24 -nolisten tcp >/dev/null 2>&1 &
	x=$!
	sleep 3
	DISPLAY=:8 bluebox shell >"$res/shell.log" 2>&1 &
	b=$!
	sleep 15
	DISPLAY=:8 window_classes >"$res/shell-classes.txt"
	check "the shell's window is local.bluebox.Shell's" grep -q '"local.bluebox.Shell"' "$res/shell-classes.txt"
	kill "$b" 2>/dev/null || true
	wait "$b" 2>/dev/null || true
	kill "$x" 2>/dev/null || true
	if [ -n "${PROGRAM:-}" ]; then
		# A copy (the corpus is read-only), with its sidecar.
		HOME=/tmp/home
		export HOME
		mkdir -p "$HOME" /tmp/prog
		name=$(basename "$PROGRAM")
		cp "$PROGRAM" "/tmp/prog/$name"
		if [ -f "$(dirname "$PROGRAM")/._$name" ]; then
			cp "$(dirname "$PROGRAM")/._$name" "/tmp/prog/._$name"
		fi
		app=/tmp/prog/$name
		# It stops at the instruction limit (--max's 50 million), which
		# is an exit status of 1: what counts is where it stopped.
		timeout 300 bluebox run "$app" --headless \
			--keys "wait:40000000,snap:$res/headless.png" >"$res/headless.log" 2>&1 || true
		check "headless run waits for input" grep -q 'waiting for input' "$res/headless.log"
		check "headless snapshot" test -s "$res/headless.png"
		Xvfb :7 -screen 0 1024x768x24 -nolisten tcp >/dev/null 2>&1 &
		x=$!
		sleep 3
		DISPLAY=:7 bluebox run "$app" >"$res/window.log" 2>&1 &
		b=$!
		sleep 20
		DISPLAY=:7 xwd -root -silent >"$res/window.xwd"
		DISPLAY=:7 window_classes >"$res/window-classes.txt"
		check "window run still running" kill -0 "$b"
		check "the run's window is bluebox.desktop's" grep -q '= "bluebox", "bluebox"$' "$res/window-classes.txt"
		check "window screenshot" test -s "$res/window.xwd"
		kill "$b" 2>/dev/null || true
		wait "$b" 2>/dev/null || true
		kill "$x" 2>/dev/null || true
	fi
	echo "== removing"
	if [ "$kind" = deb ]; then
		DEBIAN_FRONTEND=noninteractive apt-get purge -y bluebox
	else
		# Only the package (-Rns would take shared-mime-info with it,
		# before its hook could forget our types).
		pacman -R --noconfirm bluebox
	fi
	left=$(printf '%s\n' "$files" | while read -r f; do if [ -f "$f" ] || [ -L "$f" ]; then echo "$f"; fi; done)
	check "no file left" test -z "$left"
	if [ -n "$left" ]; then
		printf '%s\n' "$left"
	fi
	check "MIME types gone" sh -c "! grep -qx 'application/x-compactpro' /usr/share/mime/types"
	return "$fail"
}

cmd=$1
shift
case $cmd in
arch-build) arch_build "$@" ;;
deb-build) deb_build "$@" ;;
repo) repo "$@" ;;
test) run_test "$@" ;;
*)
	echo "inside.sh: unknown command $cmd" >&2
	exit 2
	;;
esac
