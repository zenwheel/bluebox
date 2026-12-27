#!/bin/sh
# What bluebox shell on Linux does with a program besides launching it,
# tried end to end on an X server in memory (linux.sh gui: Xvfb, openbox,
# a session bus of its own), after `sh scripts/linux/linux.sh build`:
#
#   sh scripts/linux/shell-features-test.sh SCRATCH PROGRAM IMAGE MODULE...
#
# PROGRAM is a classic application and each MODULE an After Dark module
# (with their ._ sidecars beside them, if they have them), copied into a
# library of the shell's own in SCRATCH (its HOME is SCRATCH/home); IMAGE
# is a System disk image to import fonts from.  Pass programs that went
# through the network filter: the container has no network, but the rule
# is the same.
#
# The shell's steps (BLUEBOX_SHELL_DRIVE): PROGRAM launched; through its
# row's menu suspended (the run greyed, its panel showing), resumed,
# brought to the front, a save point made and gone back to (Super-Alt-
# Ctrl-S and -R, the shell's keys), broken into MacsBug (the console, a
# command typed, Go), then hibernated; its page with the snapshot; resumed from it and
# hibernated again; the Hibernated Snapshots page; the tray's menu read
# over D-Bus (no tray host here) and one of its items chosen; Show in
# Files (no file manager here: the fallback); fonts imported from IMAGE;
# the screen saver page and a module run in a window, then over the whole
# display, each woken by the mouse; PROGRAM moved to the Trash.  Beside
# it, the whole display is drawn when the steps ask, with the window that
# has the focus.  The screenshots are in SCRATCH/shots.

set -u

if [ $# -lt 4 ]; then
	echo "usage: sh scripts/linux/shell-features-test.sh SCRATCH PROGRAM IMAGE MODULE..." >&2
	exit 2
fi
here=$(cd "$(dirname "$0")" && pwd)
scratch=$(mkdir -p "$1" && cd "$1" && pwd)
program=$2
image=$3
shift 3
name=$(basename "$program")
library=$scratch/home/.local/share/bluebox/library

copy() { # file folder
	cp "$1" "$2/"
	[ -f "$(dirname "$1")/._$(basename "$1")" ] && cp "$(dirname "$1")/._$(basename "$1")" "$2/"
	return 0
}

rm -rf "${scratch:?}/home" "${scratch:?}/shots" "${scratch:?}/in"
mkdir -p "$library/$name ƒ" "$library/After Dark Files" "$scratch/shots" "$scratch/in"
copy "$program" "$library/$name ƒ"
for m do copy "$m" "$library/After Dark Files"; done
# A hard link where it can be (a CD's image is large).
ln "$image" "$scratch/in/" 2>/dev/null || cp "$image" "$scratch/in/"
base=$(basename "$image")
module=$(basename "$1")

cat >"$scratch/drive.txt" <<EOF
wait 3
expect-app $name
select $name
snap /scratch/shots/01-app.png
choose open $name
wait-registered $name
wait 10
xshot /scratch/shots/02-running.png
expect-tray $name
present
wait 1
menu $name
xshot /scratch/shots/03-menu-running.png
choose suspend $name
wait-suspended $name
wait 1
xshot /scratch/shots/04-suspended.png
snap /scratch/shots/05-app-suspended.png
choose suspend $name
wait-resumed $name
choose front $name
wait 2
xshot /scratch/shots/06-front.png
select $name
savepoint
wait-savepoint $name
wait 1
xshot /scratch/shots/06b-savepoint.png
restore
wait 3
xshot /scratch/shots/06c-restored.png
choose debugger $name
wait 3
xshot /scratch/shots/07-macsbug.png
wait 4
choose hibernate $name
wait-hibernated $name
wait 1
select defaults
select $name
snap /scratch/shots/08-hibernated.png
present
wait 1
menu $name
xshot /scratch/shots/09-menu-hibernated.png
choose open $name
wait-registered $name
wait 10
xshot /scratch/shots/10-resumed.png
click hibernate
wait-hibernated $name
select snapshots
wait 3
snap /scratch/shots/11-snapshots.png
xshot /scratch/shots/12-tray-request.png
wait 2
choose reveal $name
wait 3
fonts /scratch/in/$base
wait-said Fonts from
snap /scratch/shots/13-fonts.png
select screensaver
snap /scratch/shots/14-screensaver.png
click saverwindow:/scratch/home/.local/share/bluebox/library/After Dark Files/$module
wait 20
xshot /scratch/shots/15-saver-window.png
wait 8
click saverfull:/scratch/home/.local/share/bluebox/library/After Dark Files/$module
wait 20
xshot /scratch/shots/16-saver-full.png
wait 8
select $name
click delete
wait 1
xshot /scratch/shots/17-delete-asked.png
confirm
wait-gone $name
snap /scratch/shots/18-deleted.png
quit
EOF

# Beside the shell: the display when a step asks for it (with the name of
# the window that has the focus), keys for MacsBug, the mouse for the
# screen saver, and the tray's menu over D-Bus.
cat >"$scratch/beside.sh" <<'EOF'
shot() { xwd -root -silent | convert xwd:- "png:$1"; }
focus() { xdotool getactivewindow getwindowname 2>/dev/null || echo "(none)"; }
tray() {
	item=$(gdbus call --session --dest org.freedesktop.DBus --object-path /org/freedesktop/DBus \
		--method org.freedesktop.DBus.ListNames | tr ',' '\n' | tr -d " '[]()" | grep '^org.kde.StatusNotifierItem-' | head -n 1)
	echo "tray: $item"
	[ -n "$item" ] || return
	gdbus call --session --dest "$item" --object-path /StatusNotifierItem \
		--method org.freedesktop.DBus.Properties.Get org.kde.StatusNotifierItem Title
	gdbus call --session --dest "$item" --object-path /StatusNotifierItem \
		--method org.freedesktop.DBus.Properties.Get org.kde.StatusNotifierItem Menu
	gdbus call --session --dest "$item" --object-path /MenuBar --method com.canonical.dbusmenu.AboutToShow 0
	sleep 1
	layout=$(gdbus call --session --dest "$item" --object-path /MenuBar --method com.canonical.dbusmenu.GetLayout -- 0 -1 '[]')
	echo "tray layout: $layout"
	# The item that says Open Blue Box, clicked.
	open=$(printf '%s\n' "$layout" | grep -o "([0-9]*, {[^}]*'label': <'Open Blue Box'>" | grep -o '^([0-9]*' | tr -d '(')
	echo "tray: Open Blue Box is item $open"
	[ -n "$open" ] && gdbus call --session --dest "$item" --object-path /MenuBar \
		--method com.canonical.dbusmenu.Event "$open" clicked '<"">' 0
	gdbus call --session --dest "$item" --object-path /StatusNotifierItem \
		--method org.kde.StatusNotifierItem.Activate 0 0
}
n=0
while [ "$n" -lt 3000 ]; do
	for r in /scratch/shots/*.request; do
		[ -e "$r" ] || continue
		f=${r%.request}
		case $f in
		*tray-request.png) tray >>/scratch/tray.txt 2>&1 ;;
		*macsbug.png)
			win=$(xdotool search --name '^MacsBug' | head -n 1)
			xdotool windowactivate --sync "$win" 2>/dev/null
			xdotool type --delay 40 "ip"
			xdotool key Return
			sleep 1.5
			;;
		esac
		shot "$f"
		echo "$(basename "$f"): focus on $(focus)" >>/scratch/focus.txt
		rm -f "$r"
		case $f in
		*macsbug.png)
			xdotool type --delay 40 "g"
			xdotool key Return
			;;
		*saver-*.png)
			for i in 1 2 3 4 5; do
				xdotool mousemove 400 400 && sleep 0.3 && xdotool mousemove 700 500 && sleep 0.7
			done
			;;
		esac
	done
	n=$((n + 1))
	sleep 0.1
done
EOF
rm -f "$scratch/tray.txt" "$scratch/focus.txt"

BLUEBOX_LINUX_SCRATCH=$scratch BLUEBOX_SHELL_DRIVE=/scratch/drive.txt BLUEBOX_X_DRIVE=/scratch/beside.sh BLUEBOX_X_DBUS=1 \
	sh "$here/linux.sh" gui shell >"$scratch/shell.log" 2>&1
status=$?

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
log=$scratch/shell.log
check "the shell exited 0" [ "$status" -eq 0 ]
check "every step went" sh -c "! grep -q 'step failed' '$log'"
check "it was suspended and resumed" grep -q "step: wait-resumed $name" "$log"
check "MacsBug stopped it" grep -q "07-macsbug.png: focus on MacsBug" "$scratch/focus.txt"
check "Bring to Front gave it the focus" sh -c "grep '06-front.png' '$scratch/focus.txt' | grep -q '$name'"
check "it hibernated, twice" sh -c "[ \$(grep -c 'is hibernated: opening it resumes it' '$log') -eq 2 ]"
check "the shell made a save point" grep -q "^save point: " "$log"
check "the shell went back to the save point" grep -q "^restored: " "$log"
check "the tray's menu listed it" grep -q "label': <'$name'>" "$scratch/tray.txt"
check "the tray's Open Blue Box was clicked" grep -q "Open Blue Box is item [0-9]" "$scratch/tray.txt"
check "Show in Files fell back to the folder" grep -q "shell: no file manager showed the items; opening /scratch/home/.local/share/bluebox/library/$name ƒ" "$log"
check "fonts were imported" grep -q "shell: Fonts from $base" "$log"
check "the screen saver ran" grep -q "step: xshot /scratch/shots/16-saver-full.png" "$log"
check "it went to the Trash" sh -c "ls '$scratch/home/.local/share/Trash/files' | grep -q '$name'"
check "the Trash can put it back" sh -c "grep -q '^Path=' '$scratch/home/.local/share/Trash/info/$name.trashinfo'"
for f in 01-app 02-running 03-menu-running 04-suspended 05-app-suspended 06-front 06b-savepoint 06c-restored \
	07-macsbug 08-hibernated \
	09-menu-hibernated 10-resumed 11-snapshots 13-fonts 14-screensaver 15-saver-window 16-saver-full \
	17-delete-asked 18-deleted; do
	check "screenshot $f" test -s "$scratch/shots/$f.png"
done
echo "log: $log; tray: $scratch/tray.txt; focus: $scratch/focus.txt; screenshots: $scratch/shots"
exit "$fail"
