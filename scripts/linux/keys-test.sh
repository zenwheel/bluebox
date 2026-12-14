#!/bin/sh
# The GTK host's keyboard against a slow desktop, in the container
# (linux.sh keys-test): a program that polls the keyboard (GetKeys or the
# KeyMap: Tristan's flippers, Space Junkie's ship) is shown, keys are
# pressed and let go of at set times, quick taps among them, and its
# --log keys says when it saw each.
#
#   sh scripts/linux/keys-test.sh OUT PROGRAM [wayland|x11] [BUSY_MS]
#
# wayland: GNOME's mutter without a display (the keys through its
# RemoteDesktop API); x11: Xvfb with openbox (XTEST).  BUSY_MS keeps GTK's
# main thread busy that long every 16 ms (BLUEBOX_GTK_BUSY), as a desktop
# drawn in software does: the keys must still come at once.  The program
# has SETTLE seconds (default 25) to start polling first.
#
# Printed: each tap's time to the program (GetKeys or the KeyMap showing
# it) and how long it saw it held, a histogram, the worst; the exit status
# is the number of failures: a tap never seen, one seen more than
# MAX_MS (default 40) late, or a key held 60 ms or more seen held for less
# than half its time.  Files in OUT: the program's log, the keys sent.

set -u

if [ $# -lt 2 ]; then
	echo "usage: sh scripts/linux/keys-test.sh OUT PROGRAM [wayland|x11] [BUSY_MS]" >&2
	exit 2
fi
out=$1 program=$2 backend=${3:-wayland} busy=${4:-0}
if [ "$backend" = wayland ] && [ -z "${DBUS_SESSION_BUS_ADDRESS:-}" ]; then
	exec dbus-run-session -- sh "$0" "$@"
fi
here=$(cd "$(dirname "$0")" && pwd)
bb=${BLUEBOX:-/build/release/bluebox}
mkdir -p "$out"
rm -f "$out/log.txt" "$out/inject.txt"

# shellcheck disable=SC2046 # pkg-config's flags are words
clang -O1 -o /tmp/keyinject "$here/keyinject.c" $(pkg-config --cflags --libs gio-2.0 x11) -ldl ||
	{ echo "FAIL keyinject did not build"; exit 1; }

XDG_RUNTIME_DIR=$(mktemp -d)
export XDG_RUNTIME_DIR
pids=
if [ "$backend" = wayland ]; then
	command -v mutter >/dev/null || { echo "SKIP: no mutter in this image"; exit 0; }
	mutter --headless --wayland --no-x11 --virtual-monitor 1280x1024 --wayland-display=wl-keys >"$out/server.log" 2>&1 &
	pids=$!
	n=0
	while [ ! -S "$XDG_RUNTIME_DIR/wl-keys" ]; do
		n=$((n + 1))
		[ "$n" -gt 100 ] && { echo "FAIL mutter did not start"; exit 1; }
		sleep 0.1
	done
	WAYLAND_DISPLAY=wl-keys GDK_BACKEND=wayland
	export WAYLAND_DISPLAY GDK_BACKEND
	inject="/tmp/keyinject --mutter"
else
	Xvfb :8 -screen 0 1280x1024x24 -nolisten tcp >"$out/server.log" 2>&1 &
	pids=$!
	DISPLAY=:8 GDK_BACKEND=x11
	export DISPLAY GDK_BACKEND
	sleep 1
	openbox >/dev/null 2>&1 &
	pids="$pids $!"
	inject=/tmp/keyinject
fi
sleep 1

BLUEBOX_GTK_BUSY=$busy "$bb" run "$program" --log keys >"$out/log.txt" 2>&1 &
pids="$pids $!"
sleep "${SETTLE:-25}"

# A Shift first (mutter's virtual keyboard is made at the first key, and
# that key is lost), then 60 taps of 15 to 150 ms on Z, X, / and Shift,
# 120 to 500 ms apart, and a key held a second and a half.
# shellcheck disable=SC2046,SC2086 # the steps are words
$inject $(awk 'BEGIN {
	srand(7); split("44 45 53 42", k, " ")
	printf "tap:42:50 sleep:1500"
	for (i = 0; i < 60; i++)
		printf " tap:%d:%d sleep:%d", k[int(rand() * 4) + 1], 15 + int(rand() * 136), 120 + int(rand() * 381)
	print " tap:44:1500"
}') >"$out/inject.txt" || { echo "FAIL keyinject"; exit 1; }
sleep 2
# shellcheck disable=SC2086
kill $pids 2>/dev/null
wait 2>/dev/null

# The taps against what the program saw: the first GetKeys or KeyMap line
# with the key's ADB code after its press, and the first after that
# without it.
awk -v max="${MAX_MS:-40}" '
BEGIN { adb[44] = 6; adb[45] = 7; adb[53] = 44; adb[42] = 56 }
FNR == NR {
	if ($1 == "inject") { n++; t[n] = $2; dir[n] = $3; code[n] = $4 }
	next
}
$1 == "keys" && ($3 == "getkeys" || $3 == "keymap") {
	m++; lt[m] = $2; ln[m] = ""
	for (i = 5; i <= NF; i++) ln[m] = ln[m] " " $i " "
}
END {
	fails = 0; taps = 0
	for (i = 2; i <= n; i++) {          # the first, a Shift, made the keyboard
		if (dir[i] != "down") continue
		for (j = i + 1; j <= n && !(dir[j] == "up" && code[j] == code[i]); j++);
		next_press = (j + 1 <= n) ? t[j + 1] : t[j] + 3
		held = (t[j] - t[i]) * 1000; a = " " adb[code[i]] " "
		seen = ""; gone = ""
		for (k = 1; k <= m; k++) {
			if (lt[k] < t[i] - 0.002 || lt[k] >= next_press) continue
			if (seen == "" && index(ln[k], a)) seen = lt[k]
			else if (seen != "" && gone == "" && !index(ln[k], a)) gone = lt[k]
		}
		taps++
		if (seen == "") {
			printf "key %d held %4.0f ms: never seen  FAIL\n", code[i], held
			fails++; continue
		}
		lat = (seen - t[i]) * 1000; if (lat < 0) lat = 0
		shown = gone == "" ? -1 : (gone - seen) * 1000
		bad = lat > max || (held >= 60 && shown >= 0 && shown < held / 2)
		printf "key %d held %4.0f ms: seen after %3.0f ms, held %4.0f ms%s\n", code[i], held, lat, shown, bad ? "  FAIL" : ""
		fails += bad
		if (lat > worst) worst = lat
		if (lat < 5) h1++; else if (lat < 10) h2++; else if (lat < 20) h3++; else if (lat < 35) h4++; else if (lat < 50) h5++; else if (lat < 100) h6++; else h7++
	}
	printf "%d taps: 0-5 ms %d, 5-10 %d, 10-20 %d, 20-35 %d, 35-50 %d, 50-100 %d, 100+ %d; worst %.0f ms; %d failures\n",
		taps, h1, h2, h3, h4, h5, h6, h7, worst, fails
	exit fails > 125 ? 125 : fails
}' "$out/inject.txt" "$out/log.txt"
