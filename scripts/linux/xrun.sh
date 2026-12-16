#!/bin/sh
# Inside the container (linux.sh gui): a display in memory and the command
# given run on it.
#
# By default an X server (Xvfb) with a window manager (openbox: title bars,
# dialogs placed over their windows), GTK on X11.  With BLUEBOX_GUI=wayland,
# a Wayland compositor instead (weston's headless backend, its desktop
# shell), GTK on Wayland.  With BLUEBOX_GUI=mutter, GNOME's mutter without
# a display (when the image has it: linux.sh's IMAGE-mutter), on a session
# bus of its own, and scripts/linux/keyinject.c built as BLUEBOX_KEYINJECT
# for keys typed through its RemoteDesktop (Get Software's tests).
#
# BLUEBOX_X_SHOT=FILE and BLUEBOX_X_SHOT_AFTER=SECONDS (default 5): the
# whole display written to FILE as a PNG that long after the command
# starts.  BLUEBOX_X_DRIVE=SCRIPT: that sh script run beside the command,
# to drive it (with xdotool, on X) and take screenshots.  BLUEBOX_X_DBUS=1:
# all of it on a session bus of its own (dbus-run-session), for what talks
# to the desktop (the shell's tray icon, Show in Files).  BLUEBOX_X_PORTAL=1:
# that and the desktop portal (xdg-desktop-portal with GTK's backend, as
# GNOME picks it), for the file dialogs' file chooser portal.
# BLUEBOX_X_KEYRING=1: that and GNOME Keyring's Secret Service on it, its
# login keyring made and unlocked with a throwaway password (in a folder of
# its own), for what keeps passwords there (Get Software's remembered
# sign-ins, by WebKitGTK's libsecret), when the image has it (deps.sh).
# The command's exit status is this script's.

set -u

[ "${BLUEBOX_X_PORTAL:-}" = 1 ] && BLUEBOX_X_DBUS=1
[ "${BLUEBOX_GUI:-}" = mutter ] && BLUEBOX_X_DBUS=1
[ "${BLUEBOX_X_KEYRING:-}" = 1 ] && BLUEBOX_X_DBUS=1
if [ "${BLUEBOX_X_DBUS:-}" = 1 ] && [ -z "${DBUS_SESSION_BUS_ADDRESS:-}" ] && command -v dbus-run-session >/dev/null 2>&1; then
	exec dbus-run-session -- sh "$0" "$@"
fi

if [ "${BLUEBOX_X_KEYRING:-}" = 1 ] && command -v gnome-keyring-daemon >/dev/null 2>&1; then
	keyring_home=$(mktemp -d)
	# The daemon prints its control socket's variable; it stays on the bus.
	eval "$(printf 'blue box' | HOME=$keyring_home XDG_DATA_HOME=$keyring_home gnome-keyring-daemon --unlock --components=secrets)"
	export GNOME_KEYRING_CONTROL
	# What runs knows there is one (scripts/web-test.py's second sign-in).
	BLUEBOX_WEB_TEST_KEYRING=1
	export BLUEBOX_WEB_TEST_KEYRING
fi

shot() {
	if [ -n "${WAYLAND_DISPLAY:-}" ]; then
		# weston-screenshooter writes wayland-screenshot-TIME.png here.
		dir=$(mktemp -d)
		(cd "$dir" && weston-screenshooter) && mv "$dir"/*.png "$1"
		rm -rf "$dir"
	else
		xwd -root -silent | convert xwd:- "png:$1"
	fi
}

if [ "${BLUEBOX_GUI:-x11}" = mutter ]; then
	command -v mutter >/dev/null 2>&1 || { echo "xrun.sh: no mutter in this image" >&2; exit 1; }
	XDG_RUNTIME_DIR=$(mktemp -d)
	export XDG_RUNTIME_DIR
	here=$(cd "$(dirname "$0")" && pwd)
	# shellcheck disable=SC2046 # pkg-config's flags are words
	clang -O1 -o "$XDG_RUNTIME_DIR/keyinject" "$here/keyinject.c" $(pkg-config --cflags --libs gio-2.0 x11) -ldl ||
		{ echo "xrun.sh: keyinject did not build" >&2; exit 1; }
	BLUEBOX_KEYINJECT=$XDG_RUNTIME_DIR/keyinject
	export BLUEBOX_KEYINJECT
	mutter --headless --wayland --no-x11 --virtual-monitor 1280x1024 --wayland-display=wayland-bb >"$XDG_RUNTIME_DIR/mutter.log" 2>&1 &
	server=$!
	n=0
	while [ ! -S "$XDG_RUNTIME_DIR/wayland-bb" ]; do
		n=$((n + 1))
		if [ "$n" -gt 100 ]; then
			echo "xrun.sh: mutter did not start" >&2
			cat "$XDG_RUNTIME_DIR/mutter.log" >&2
			exit 1
		fi
		sleep 0.1
	done
	WAYLAND_DISPLAY=wayland-bb
	GDK_BACKEND=wayland
	export WAYLAND_DISPLAY GDK_BACKEND
elif [ "${BLUEBOX_GUI:-x11}" = wayland ]; then
	XDG_RUNTIME_DIR=$(mktemp -d)
	export XDG_RUNTIME_DIR
	weston --backend=headless --renderer=pixman --width=1280 --height=1024 \
		--socket=wayland-bb --debug >/dev/null 2>&1 &
	server=$!
	n=0
	while [ ! -S "$XDG_RUNTIME_DIR/wayland-bb" ]; do
		n=$((n + 1))
		if [ "$n" -gt 100 ]; then
			echo "xrun.sh: weston did not start" >&2
			exit 1
		fi
		sleep 0.1
	done
	WAYLAND_DISPLAY=wayland-bb
	GDK_BACKEND=wayland
	export WAYLAND_DISPLAY GDK_BACKEND
else
	display=:7
	Xvfb "$display" -screen 0 1280x1024x24 -nolisten tcp >/dev/null 2>&1 &
	server=$!
	n=0
	while [ ! -S /tmp/.X11-unix/X7 ]; do
		n=$((n + 1))
		if [ "$n" -gt 100 ]; then
			echo "xrun.sh: Xvfb did not start" >&2
			exit 1
		fi
		sleep 0.1
	done
	DISPLAY=$display
	GDK_BACKEND=x11
	export DISPLAY GDK_BACKEND
	if command -v openbox >/dev/null 2>&1; then
		openbox >/dev/null 2>&1 &
		sleep 1
	fi
fi

if [ "${BLUEBOX_X_PORTAL:-}" = 1 ]; then
	# Started by the bus when first asked, with the display, as on GNOME.
	dbus-update-activation-environment DISPLAY="${DISPLAY:-}" WAYLAND_DISPLAY="${WAYLAND_DISPLAY:-}" \
		GDK_BACKEND="$GDK_BACKEND" XDG_RUNTIME_DIR="${XDG_RUNTIME_DIR:-}" XDG_CURRENT_DESKTOP=GNOME
	n=0
	until gdbus call --session --dest org.freedesktop.portal.Desktop \
		--object-path /org/freedesktop/portal/desktop \
		--method org.freedesktop.DBus.Properties.Get \
		org.freedesktop.portal.FileChooser version >/dev/null 2>&1; do
		n=$((n + 1))
		if [ "$n" -gt 50 ]; then
			echo "xrun.sh: the desktop portal did not start" >&2
			break
		fi
		sleep 0.2
	done
fi

"$@" &
pid=$!
if [ -n "${BLUEBOX_X_SHOT:-}" ]; then
	(
		sleep "${BLUEBOX_X_SHOT_AFTER:-5}"
		shot "$BLUEBOX_X_SHOT"
	) &
fi
if [ -n "${BLUEBOX_X_DRIVE:-}" ]; then
	sh "$BLUEBOX_X_DRIVE" &
fi
wait "$pid"
status=$?
kill "$server" 2>/dev/null
exit "$status"
