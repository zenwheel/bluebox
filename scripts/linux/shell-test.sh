#!/bin/sh
# bluebox shell on Linux, tried end to end on an X server in memory (linux.sh
# gui: Xvfb, openbox), after `sh scripts/linux/linux.sh build`:
#
#   sh scripts/linux/shell-test.sh SCRATCH PROGRAM ARCHIVE IMPORTED
#
# PROGRAM is a classic application (with its ._ sidecar beside it, if it
# has one), copied into a library of the shell's own in SCRATCH (its HOME
# is SCRATCH/home); ARCHIVE is dropped on the shell's window to import it,
# and IMPORTED is the name of the application it holds. Pass programs that
# went through the network filter: the container has no network, but the
# rule is the same.
#
# The shell's steps (BLUEBOX_SHELL_DRIVE): its pages drawn; a picker, a
# switch and a text field of PROGRAM's settings changed, and one of the
# defaults'; PROGRAM launched (its own `bluebox run`, in a window of its
# own) while the shell stays up; ARCHIVE dropped and imported; a copy of
# PROGRAM put in the library behind its back, which it must notice; the
# System Folder the run made listed.  Beside it, xdotool types into the
# search field (Ctrl+F) and quits with Ctrl+Q, and the whole display is
# drawn while the program runs.
# Then Settings.json is checked.  The screenshots are in SCRATCH/shots.

set -u

if [ $# -ne 4 ]; then
	echo "usage: sh scripts/linux/shell-test.sh SCRATCH PROGRAM ARCHIVE IMPORTED" >&2
	exit 2
fi
here=$(cd "$(dirname "$0")" && pwd)
scratch=$(mkdir -p "$1" && cd "$1" && pwd)
program=$2
archive=$3
imported=$4
name=$(basename "$program")
library=$scratch/home/.local/share/bluebox/library

rm -rf "${scratch:?}/home" "${scratch:?}/shots" "${scratch:?}/in"
mkdir -p "$library/$name ƒ" "$scratch/shots" "$scratch/in"
cp "$program" "$library/$name ƒ/$name"
sidecar=$(dirname "$program")/._$name
[ -f "$sidecar" ] && cp "$sidecar" "$library/$name ƒ/._$name"
cp "$archive" "$scratch/in/"
base=$(basename "$archive")
[ -f "$(dirname "$archive")/._$base" ] && cp "$(dirname "$archive")/._$base" "$scratch/in/"

cat >"$scratch/drive.txt" <<EOF
wait 3
snap /scratch/shots/01-defaults.png
select system
snap /scratch/shots/02-system-folder.png
select $name
snap /scratch/shots/03-app.png
set depth 8
toggle timing on
text userName Shell Test
text speechVoices Victoria=female2
snap /scratch/shots/04-app-edited.png
click launch
wait-running $name
wait 12
snap /scratch/shots/05-running.png
drop /scratch/in/$base
wait-import
expect-app $imported
select $imported
snap /scratch/shots/06-imported.png
select defaults
set scale 2.0
snap /scratch/shots/07-defaults-edited.png
expect-app $name Copy
select $name Copy
snap /scratch/shots/08-library-changed.png
select system
snap /scratch/shots/10-system-folder-after-run.png
snap /scratch/ready-for-keys.png
wait 60
quit
EOF

# Beside the shell: the display while the program runs, then real keys.
cat >"$scratch/keys.sh" <<'EOF'
shot() { xwd -root -silent | convert xwd:- "png:$1"; }
waitfor() {
	n=0
	while [ ! -s "$1" ]; do
		n=$((n + 1))
		[ "$n" -gt 1200 ] && return 1
		sleep 0.1
	done
	sleep 1
}
waitfor /scratch/shots/05-running.png && shot /scratch/shots/05-display-running.png
# The library changed behind the shell's back: a copy of the program.
waitfor /scratch/shots/07-defaults-edited.png || exit 1
lib=/scratch/home/.local/share/bluebox/library
name=$(cat /scratch/name.txt)
mkdir "$lib/Copy ƒ"
[ -f "$lib/$name ƒ/._$name" ] && cp "$lib/$name ƒ/._$name" "$lib/Copy ƒ/._$name Copy"
cp "$lib/$name ƒ/$name" "$lib/Copy ƒ/$name Copy"
waitfor /scratch/ready-for-keys.png || exit 1
win=$(xdotool search --onlyvisible --name '^Blue Box$' | head -n 1)
xdotool windowactivate --sync "$win"
[ "$(xdotool getactivewindow)" = "$win" ] || echo "keys: the shell's window is not the active one" >&2
xdotool key ctrl+f
sleep 0.5
xdotool type --delay 80 "$(cat /scratch/search.txt)"
sleep 1.5
shot /scratch/shots/09-display-search-typed.png
echo "keys: Ctrl+Q" >&2
xdotool key ctrl+q
EOF
printf '%s' "$imported" | cut -c 1-3 >"$scratch/search.txt"
printf '%s' "$name" >"$scratch/name.txt"
rm -f "$scratch/ready-for-keys.png"

BLUEBOX_LINUX_SCRATCH=$scratch BLUEBOX_SHELL_DRIVE=/scratch/drive.txt BLUEBOX_X_DRIVE=/scratch/keys.sh \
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
settings=$library/Settings.json
check "the shell exited 0" [ "$status" -eq 0 ]
check "every step went" sh -c "! grep -q 'step failed' '$scratch/shell.log'"
check "the keys went to the shell" sh -c "! grep -q 'not the active one' '$scratch/shell.log'"
check "Ctrl+Q quit it (before the last step)" sh -c "! grep -q 'step: quit' '$scratch/shell.log'"
check "it launched the program" grep -q "shell: Launched $name" "$scratch/shell.log"
check "it imported the archive" grep -q "shell: Imported $base" "$scratch/shell.log"
check "the sidebar listed what it imported" grep -q "step: select $imported" "$scratch/shell.log"
check "it saw the library change" grep -q "step: select $name Copy" "$scratch/shell.log"
check "Settings.json: depth 8" grep -q '"depth" : 8' "$settings"
check "Settings.json: accurate timing" grep -q '"timing" : "accurate"' "$settings"
check "Settings.json: user name" grep -q '"userName" : "Shell Test"' "$settings"
check "Settings.json: speech voices" grep -q '"speechVoices" : "Victoria=female2"' "$settings"
check "Settings.json: the defaults' scale" grep -q '"scale" : 2' "$settings"
for f in 01-defaults 02-system-folder 03-app 04-app-edited 05-running 05-display-running 06-imported \
	07-defaults-edited 08-library-changed 10-system-folder-after-run 09-display-search-typed; do
	check "screenshot $f" test -s "$scratch/shots/$f.png"
done
echo "log: $scratch/shell.log; screenshots: $scratch/shots"
exit "$fail"
