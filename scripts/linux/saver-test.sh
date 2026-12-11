#!/bin/sh
# The screen saver on Linux desktops (ScreenSaverDaemon.swift, idlewatch.c,
# x11hack.c), tried without a display: run in the container by
# `sh scripts/linux/linux.sh saver-test MODULES [PART...]`, MODULES a folder
# of After Dark modules (the user's own: none are in the repository) under
# /scratch, the results (logs and screenshots) in /scratch/saver-test.
#
# The parts (all of them when none are named):
#   x11      Xvfb and openbox: the xscreensaver hack on the root window and
#            in a small window; the hack installed as the packages install it
#            and run by xscreensaver itself (its line put in ~/.xscreensaver
#            by --install-xscreensaver --write, xscreensaver-command
#            -activate and -deactivate), and xscreensaver-settings' preview; the daemon on MIT-SCREEN-SAVER,
#            woken by xdotool's pointer, stopped by GNOME's lock signal;
#            --status, --stop-daemon, the autostart entry.
#   shell    the shell's Screen Saver page: its delay, and its switch
#            writing the autostart entry and starting the daemon, then
#            removing it and stopping the daemon.
#   sway     sway's headless backend (wlroots): the daemon on Wayland's
#            ext-idle-notify-v1, woken by sway's own pointer.
#   mutter   GNOME's mutter headless (when the image has it): the daemon on
#            org.gnome.Mutter.IdleMonitor, activity from its ResetIdletime.
#   kwin     KDE's kwin_wayland --virtual (when the image has it): the daemon
#            on ext-idle-notify-v1, activity from KDE's SimulateUserActivity,
#            the real lock (org.freedesktop.ScreenSaver Lock) taking the
#            saver down.
# (GNOME Shell itself and Plasma's whole session want systemd-logind and
# more than a container has: their lock signals are sent by hand here.)
# The parts run as a user of their own (xscreensaver refuses root), each on
# a session bus of its own.  The exit status is the number of failures.

set -u

bb=${BLUEBOX:-/build/release/bluebox}
out=/scratch/saver-test
user=saver
home=/home/$user

if [ "${1:-}" != --as-user ]; then
	modules=${1:?usage: saver-test.sh MODULES [x11|shell|sway|mutter|kwin]...}
	shift
	[ $# -gt 0 ] || set -- x11 shell sway mutter kwin
	rm -rf "$out"
	mkdir -p "$out"
	id "$user" >/dev/null 2>&1 || useradd -m "$user"
	lib=$home/.local/share/bluebox/library
	mkdir -p "$lib"
	cp -R "$modules" "$lib/After Dark Files"
	chown -R "$user:" "$home"
	chmod 777 "$out"
	# The xscreensaver hack as the packages install it (packaging/linux/install.sh).
	install -m 644 /src/packaging/linux/bluebox-afterdark.xml /usr/share/xscreensaver/config/
	ln -sf "$bb" /usr/libexec/xscreensaver/bluebox-afterdark
	fails=0
	for part do
		rt=/tmp/rt-$part
		rm -rf "$rt"
		mkdir -m 700 "$rt"
		chown "$user:" "$rt"
		setpriv --reuid="$user" --regid="$user" --init-groups \
			env -i HOME="$home" PATH="$PATH" XDG_RUNTIME_DIR="$rt" LANG=C.UTF-8 BLUEBOX="$bb" \
			dbus-run-session -- sh "$0" --as-user "$part" >"$out/$part.txt" 2>&1
		n=$?
		cat "$out/$part.txt"
		fails=$((fails + n))
	done
	echo "saver-test: $fails failed"
	exit "$fails"
fi

part=$2
fails=0
pids=

ok() { echo "PASS $part: $1"; }
no() {
	echo "FAIL $part: $1"
	fails=$((fails + 1))
}
# expect FILE TEXT SECONDS [COUNT]: TEXT in FILE (COUNT times) within SECONDS.
expect() {
	n=0
	while [ "$(grep -c -- "$2" "$1" 2>/dev/null)" -lt "${4:-1}" ]; do
		n=$((n + 1))
		if [ "$n" -gt $(($3 * 10)) ]; then
			no "\"$2\" in $(basename "$1")${4:+ ($4 times)}"
			return 1
		fi
		sleep 0.1
	done
	ok "\"$2\" in $(basename "$1")${4:+ ($4 times)}"
}
# colours PNG: how many colours it has.
colours() { convert "$1" -format %k info: 2>/dev/null || echo 0; }
# drawn PNG WHAT: more than two colours (a module's frame, not black).
drawn() {
	c=$(colours "$1")
	if [ "$c" -gt 2 ]; then ok "$2 ($c colours)"; else no "$2 ($c colours)"; fi
}
alive() { kill -0 "$1" 2>/dev/null; }
# gone PID SECONDS WHAT
gone() {
	n=0
	while alive "$1"; do
		n=$((n + 1))
		if [ "$n" -gt $(($2 * 10)) ]; then
			no "$3"
			return 1
		fi
		sleep 0.1
	done
	ok "$3"
}
bg() {
	"$@" &
	pids="$pids $!"
}
finish() {
	# shellcheck disable=SC2086 # the list is words
	kill $pids 2>/dev/null
	exit "$fails"
}
# The saver's processes the daemon started (bluebox screensaver ... --fullscreen).
saver_pids() { pgrep -f -- "screensaver .*--all-displays" || true; }
socket_wait() {
	n=0
	while [ ! -S "$1" ]; do
		n=$((n + 1))
		[ "$n" -gt 150 ] && return 1
		sleep 0.1
	done
}
# daemon_round LOG WAKE...: the saver after the delay (6 s), woken by WAKE
# (a command), then started again.
daemon_round() {
	log=$1
	shift
	expect "$log" "started the saver" 15 || return
	sleep 5
	"$@"
	expect "$log" "the saver ended" 10 || return
	expect "$log" "started the saver" 15 2
}

case $part in
x11)
	bg Xvfb :7 -screen 0 1024x768x24 -nolisten tcp
	socket_wait /tmp/.X11-unix/X7 || { no "Xvfb started"; finish; }
	DISPLAY=:7
	GDK_BACKEND=x11
	export DISPLAY GDK_BACKEND
	bg openbox
	sleep 1

	# The hack on the root window, then ended as xscreensaver ends it.
	"$bb" screensaver --xscreensaver --root >"$out/hack-root.log" 2>&1 &
	hack=$!
	sleep 10
	xwd -root -silent | convert xwd:- "$out/hack-root.png"
	drawn "$out/hack-root.png" "the hack drew on the root window"
	kill -TERM "$hack"
	gone "$hack" 3 "the hack ended at SIGTERM"

	# In a small window given by ID (xscreensaver-settings' preview).
	"$bb" screensaver --xscreensaver --window-id 0x1 >"$out/hack-badid.log" 2>&1
	if grep -q "no window" "$out/hack-badid.log"; then
		ok "a window that isn't there is said"
	else
		no "a window that isn't there is said"
	fi

	# A window smaller than 640 by 480 (xscreensaver-settings' preview):
	# the Mac screen twice its size, shrunk to fit.
	xlogo -geometry 320x240+600+500 &
	logo=$!
	sleep 2
	# (Into the logo's own window, inside its frame.)
	top=$(xdotool search --onlyvisible --class xlogo | head -n 1)
	win=$(xwininfo -children -id "$top" | awk '/^ +0x/ { print $1; exit }')
	"$bb" screensaver --xscreensaver --window-id "$win" >"$out/hack-preview.log" 2>&1 &
	hack=$!
	sleep 10
	xwd -id "$win" -silent | convert xwd:- "$out/hack-preview.png"
	drawn "$out/hack-preview.png" "the hack drew in a preview window, shrunk"
	if grep -q "window 320x240, the Mac screen 2 times" "$out/hack-preview.log"; then
		ok "the preview's Mac screen is twice its size"
	else
		no "the preview's Mac screen is twice its size"
	fi
	kill -TERM "$hack"
	gone "$hack" 3 "the preview's hack ended at SIGTERM"
	kill "$logo"

	# xscreensaver itself: the line added, the hack chosen, the screen blanked.
	printf 'mode:\t\tone\nselected:\t0\nlock:\t\tFalse\nfade:\t\tFalse\nunfade:\t\tFalse\nsplash:\t\tFalse\ntimeout:\t1:00:00\nprograms:\t\\\n\t\t\t\t  maze --root\t\t\t\t    \\n\n' >"$HOME/.xscreensaver"
	"$bb" screensaver --install-xscreensaver --write >"$out/install-xscreensaver.log" 2>&1
	if grep -q '"Blue Box After Dark".*/usr/libexec/xscreensaver/bluebox-afterdark --root' "$HOME/.xscreensaver"; then
		ok "--install-xscreensaver --write"
	else
		no "--install-xscreensaver --write"
	fi
	"$bb" screensaver --install-xscreensaver >>"$out/install-xscreensaver.log" 2>&1
	cp "$HOME/.xscreensaver" "$out/xscreensaver.txt"
	xscreensaver --no-splash >"$out/xscreensaver.log" 2>&1 &
	xs=$!
	pids="$pids $xs"
	sleep 3
	xscreensaver-command -activate >>"$out/xscreensaver.log" 2>&1
	sleep 12
	xwd -root -silent | convert xwd:- "$out/xscreensaver.png"
	drawn "$out/xscreensaver.png" "xscreensaver ran the hack"
	hackp=$(pgrep -f -- "bluebox-afterdark --root" | head -n 1)
	if [ -n "$hackp" ] && tr '\0' '\n' <"/proc/$hackp/environ" | grep -q '^XSCREENSAVER_WINDOW='; then
		ok "the hack had XSCREENSAVER_WINDOW"
	else
		no "the hack had XSCREENSAVER_WINDOW"
	fi
	xscreensaver-command -deactivate >>"$out/xscreensaver.log" 2>&1
	if [ -n "$hackp" ]; then gone "$hackp" 5 "xscreensaver ended the hack"; fi
	# xscreensaver-settings, its preview of the hack chosen (a picture to look at).
	xscreensaver-settings >"$out/xscreensaver-settings.log" 2>&1 &
	settings=$!
	sleep 12
	xwd -root -silent | convert xwd:- "$out/xscreensaver-settings.png"
	kill "$settings" 2>/dev/null
	kill "$xs" 2>/dev/null
	sleep 1

	# The daemon on MIT-SCREEN-SAVER: started after 6 s idle, woken by
	# the pointer (two moves: the first is where it is first seen).
	"$bb" screensaver --install-autostart >"$out/autostart.log" 2>&1
	f=$HOME/.config/autostart/local.bluebox.ScreenSaver.desktop
	# (desktop-file-validate is the CI's, deps.sh --ci.)
	if [ -f "$f" ] && { ! command -v desktop-file-validate >/dev/null || desktop-file-validate "$f" >>"$out/autostart.log" 2>&1; }; then
		ok "the autostart entry"
	else
		no "the autostart entry"
	fi
	cp "$f" "$out/" 2>/dev/null
	log=$out/daemon-x11.log
	BLUEBOX_GTK_SNAP=$out/daemon-x11-window.png BLUEBOX_GTK_SNAP_AFTER=5 \
		"$bb" screensaver --daemon --delay 0.1 --verbose >"$log" 2>&1 &
	daemon=$!
	pids="$pids $daemon"
	expect "$log" "idle time from x11" 5
	if expect "$log" "started the saver" 15; then
		sleep 6
		xwd -root -silent | convert xwd:- "$out/daemon-x11.png"
		drawn "$out/daemon-x11.png" "the daemon's saver drew full screen"
		if "$bb" screensaver --daemon >"$out/second-daemon.log" 2>&1; then
			no "a second daemon was refused"
		else
			ok "a second daemon was refused"
		fi
		xdotool mousemove 10 10
		sleep 0.5
		xdotool mousemove 500 400
		expect "$log" "the saver ended" 10
		expect "$log" "started the saver" 15 2
		# GNOME's lock (as gnome-shell signals it): the saver goes.
		gdbus emit --session --object-path /org/gnome/ScreenSaver \
			--signal org.gnome.ScreenSaver.ActiveChanged true
		expect "$log" "stopping the saver" 5
		expect "$log" "the saver ended" 10 2
	fi
	"$bb" screensaver --status >"$out/status.log" 2>&1
	if grep -q "daemon: running" "$out/status.log"; then ok "--status"; else no "--status"; fi
	"$bb" screensaver --remove-autostart >>"$out/autostart.log" 2>&1
	if [ ! -f "$f" ]; then ok "--remove-autostart"; else no "--remove-autostart"; fi
	gone "$daemon" 3 "--remove-autostart stopped the daemon"
	if [ -z "$(saver_pids)" ]; then ok "no saver left"; else no "no saver left"; fi
	;;
shell)
	# The shell's Screen Saver page: the delay chosen, the switch on (the
	# autostart entry written, the daemon started) and off again.
	bg Xvfb :8 -screen 0 1024x900x24 -nolisten tcp
	socket_wait /tmp/.X11-unix/X8 || { no "Xvfb started"; finish; }
	DISPLAY=:8
	GDK_BACKEND=x11
	export DISPLAY GDK_BACKEND
	bg openbox
	sleep 1
	printf '%s\n' "wait 4" "select screensaver" "wait 2" "set saver.delay 1" "set saver.every 1" "toggle saver.daemon on" \
		"wait 8" "toggle saver.daemon off" "wait 3" >"$out/shell-steps.txt"
	BLUEBOX_NO_TRAY=1 BLUEBOX_SHELL_DRIVE=$out/shell-steps.txt "$bb" shell >"$out/shell.log" 2>&1 &
	shell=$!
	sleep 11
	xwd -root -silent | convert xwd:- "$out/shell-saver-page.png"
	f=$HOME/.config/autostart/local.bluebox.ScreenSaver.desktop
	if [ -f "$f" ]; then ok "the switch wrote the autostart entry"; else no "the switch wrote the autostart entry"; fi
	if "$bb" screensaver --status | grep -q "daemon: running"; then
		ok "the switch started the daemon"
	else
		no "the switch started the daemon"
	fi
	gone "$shell" 30 "the shell's steps ran"
	if [ ! -f "$f" ]; then ok "the switch removed the entry"; else no "the switch removed the entry"; fi
	if "$bb" screensaver --status | grep -q "daemon: not running"; then
		ok "the switch stopped the daemon"
	else
		no "the switch stopped the daemon"
	fi
	j="$HOME/.local/share/bluebox/Screen Saver.json"
	cp "$j" "$out/" 2>/dev/null
	if grep -q '"delay" : 2' "$j" && grep -q '"every" : 2' "$j"; then
		ok "the page's delay and turns kept in Screen Saver.json"
	else
		no "the page's delay and turns kept in Screen Saver.json"
	fi
	;;
sway)
	mkdir -p "$HOME/.config/sway"
	printf 'output HEADLESS-1 resolution 1024x768\n' >"$HOME/.config/sway/config"
	WLR_BACKENDS=headless WLR_RENDERER=pixman WLR_LIBINPUT_NO_DEVICES=1 sway >"$out/sway.log" 2>&1 &
	pids="$pids $!"
	socket_wait "$XDG_RUNTIME_DIR/wayland-1" || { no "sway started"; finish; }
	WAYLAND_DISPLAY=wayland-1
	GDK_BACKEND=wayland
	SWAYSOCK=$(ls "$XDG_RUNTIME_DIR"/sway-ipc.*.sock)
	export WAYLAND_DISPLAY GDK_BACKEND SWAYSOCK
	log=$out/daemon-sway.log
	BLUEBOX_GTK_SNAP=$out/daemon-sway-window.png BLUEBOX_GTK_SNAP_AFTER=5 \
		"$bb" screensaver --daemon --delay 0.1 --verbose >"$log" 2>&1 &
	daemon=$!
	pids="$pids $daemon"
	expect "$log" "idle time from wayland" 5
	# shellcheck disable=SC2329 # daemon_round calls it
	move() {
		swaymsg seat - cursor move 10 10 >/dev/null
		sleep 0.5
		swaymsg seat - cursor move 300 200 >/dev/null
	}
	daemon_round "$log" move
	expect "$log" "active" 1
	sleep 2
	[ -f "$out/daemon-sway-window.png" ] && drawn "$out/daemon-sway-window.png" "the saver's window under sway"
	"$bb" screensaver --stop-daemon >/dev/null 2>&1
	gone "$daemon" 3 "--stop-daemon"

	# A second display: --all-displays makes each one of the Mac's, a
	# fullscreen window on each output.
	swaymsg create_output >/dev/null
	swaymsg output HEADLESS-2 resolution 640x480 >/dev/null
	BLUEBOX_GTK_SNAP=$out/sway-two-first.png BLUEBOX_GTK_SNAP_AFTER=5 \
		"$bb" screensaver "Fish!" --fullscreen --all-displays >"$out/sway-two.log" 2>&1 &
	two=$!
	sleep 8
	swaymsg -t get_tree >"$out/sway-two-tree.json"
	kill "$two"
	if grep -q "2 displays, .*1024x768.*640x480" "$out/sway-two.log"; then
		ok "two outputs, two of the Mac's displays"
	else
		no "two outputs, two of the Mac's displays"
	fi
	# (Windows have a process ID in sway's tree; outputs and workspaces don't.)
	n=$(grep -c '"pid":' "$out/sway-two-tree.json")
	if [ "$n" -ge 2 ]; then ok "a window on each output ($n)"; else no "a window on each output ($n)"; fi
	;;
mutter)
	command -v mutter >/dev/null || { echo "SKIP mutter: not in this image"; exit 0; }
	MUTTER_DEBUG_RESET_IDLETIME=1 mutter --headless --wayland --no-x11 --virtual-monitor 1024x768 --wayland-display=wl-mutter >"$out/mutter.log" 2>&1 &
	pids="$pids $!"
	socket_wait "$XDG_RUNTIME_DIR/wl-mutter" || { no "mutter started"; finish; }
	sleep 2
	WAYLAND_DISPLAY=wl-mutter
	GDK_BACKEND=wayland
	export WAYLAND_DISPLAY GDK_BACKEND
	log=$out/daemon-mutter.log
	BLUEBOX_GTK_SNAP=$out/daemon-mutter-window.png BLUEBOX_GTK_SNAP_AFTER=5 \
		"$bb" screensaver --daemon --delay 0.1 --verbose >"$log" 2>&1 &
	daemon=$!
	pids="$pids $daemon"
	expect "$log" "idle time from gnome" 5
	# Activity as Mutter's own IdleMonitor makes it (ResetIdletime; Mutter's
	# RemoteDesktop input wants a session that outlives one gdbus call):
	# the user-active watch fires, the saver (which had no input) is
	# stopped after its moment's grace.
	# shellcheck disable=SC2329 # daemon_round calls it
	move() {
		gdbus call --session -d org.gnome.Mutter.IdleMonitor -o /org/gnome/Mutter/IdleMonitor/Core \
			-m org.gnome.Mutter.IdleMonitor.ResetIdletime >>"$out/mutter-input.log" 2>&1
	}
	daemon_round "$log" move
	expect "$log" "active" 1
	gdbus emit --session --object-path /org/gnome/ScreenSaver --signal org.gnome.ScreenSaver.ActiveChanged true
	expect "$log" "stopping the saver" 5
	[ -f "$out/daemon-mutter-window.png" ] && drawn "$out/daemon-mutter-window.png" "the saver's window under mutter"
	"$bb" screensaver --stop-daemon >/dev/null 2>&1
	gone "$daemon" 3 "--stop-daemon"
	;;
kwin)
	command -v kwin_wayland >/dev/null || { echo "SKIP kwin: not in this image"; exit 0; }
	# A copy without its file capabilities, which a container can't grant.
	cp "$(command -v kwin_wayland)" "$XDG_RUNTIME_DIR/kwin_wayland"
	"$XDG_RUNTIME_DIR/kwin_wayland" --virtual --width 1024 --height 768 --socket wl-kwin >"$out/kwin.log" 2>&1 &
	pids="$pids $!"
	socket_wait "$XDG_RUNTIME_DIR/wl-kwin" || { no "kwin started"; finish; }
	sleep 3
	WAYLAND_DISPLAY=wl-kwin
	GDK_BACKEND=wayland
	export WAYLAND_DISPLAY GDK_BACKEND
	log=$out/daemon-kwin.log
	BLUEBOX_GTK_SNAP=$out/daemon-kwin-window.png BLUEBOX_GTK_SNAP_AFTER=5 \
		"$bb" screensaver --daemon --delay 0.1 --verbose >"$log" 2>&1 &
	daemon=$!
	pids="$pids $daemon"
	expect "$log" "idle time from wayland" 5
	"$bb" screensaver --status >"$out/kwin-status.log" 2>&1
	if expect "$log" "started the saver" 15; then
		sleep 6
		# KDE's own SimulateUserActivity: does ext-idle-notify-v1 hear it?
		gdbus call --session -d org.freedesktop.ScreenSaver -o /ScreenSaver \
			-m org.freedesktop.ScreenSaver.SimulateUserActivity >/dev/null
		expect "$log" "active" 3
		expect "$log" "started the saver" 15 2
		sleep 4
		# KDE's real lock: ActiveChanged(true), the saver taken down.
		gdbus call --session -d org.freedesktop.ScreenSaver -o /ScreenSaver -m org.freedesktop.ScreenSaver.Lock >/dev/null
		expect "$log" "the desktop locked or blanked" 10
		expect "$log" "the saver ended" 10 2
	fi
	[ -f "$out/daemon-kwin-window.png" ] && drawn "$out/daemon-kwin-window.png" "the saver's window under kwin"
	"$bb" screensaver --stop-daemon >/dev/null 2>&1
	gone "$daemon" 3 "--stop-daemon"
	;;
*)
	no "no part $part"
	;;
esac
finish
