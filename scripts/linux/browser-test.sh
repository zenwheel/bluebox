#!/bin/sh
# bluebox browser on Linux, tried end to end on an X server in memory
# (linux.sh gui: Xvfb, openbox), after `sh scripts/linux/linux.sh build`:
#
#   sh scripts/linux/browser-test.sh SCRATCH PROGRAM [CREATOR]
#
# PROGRAM is a classic application (its ._ sidecar beside it, if it has
# one), copied into a library of the browser's own in SCRATCH (its HOME is
# SCRATCH/home), beside a document of its creator (CREATOR, default ttxt:
# SimpleText's) made here and a host file.  Pass a program that went through the network filter: the
# container has no network, but the rule is the same.
#
# The browser's steps (BLUEBOX_BROWSER_DRIVE): the folder as icons, a list
# and columns (the program's own icon, the preview column); Get Info; a
# document duplicated, renamed in place, aliased, moved to the Trash (the
# freedesktop.org Trash, its sidecar beside it) and put back; a new folder;
# a classic file dropped into it (a copy, sidecar and all) and a host file
# dropped in from outside (moved); a tab; icons put in places by hand (kept
# in the classic file's Finder information and the browser's list, Clean
# Up, a real drag by xdotool); the list's folders opened in place;
# spring-loaded folders (the driver's, and a real drag held over a folder);
# the preview; the document opened, which starts the program in its own
# bluebox run, and another, which that run is handed.  Then the files are
# checked.  The screenshots are in SCRATCH/shots.

set -u

if [ $# -lt 2 ] || [ $# -gt 3 ]; then
	echo "usage: sh scripts/linux/browser-test.sh SCRATCH PROGRAM [CREATOR]" >&2
	exit 2
fi
here=$(cd "$(dirname "$0")" && pwd)
scratch=$(mkdir -p "$1" && cd "$1" && pwd)
program=$2
creator=${3:-ttxt}
name=$(basename "$program")
library=$scratch/home/.local/share/bluebox/library
folder="$name ƒ"
in=/scratch/home/.local/share/bluebox/library/$folder
trash=/scratch/home/.local/share/Trash

rm -rf "${scratch:?}/home" "${scratch:?}/shots" "${scratch:?}/in"
mkdir -p "$library/$folder" "$scratch/shots" "$scratch/in"
[ -f "$program" ] && cp "$program" "$library/$folder/$name"
sidecar=$(dirname "$program")/._$name
[ -f "$sidecar" ] && cp "$sidecar" "$library/$folder/._$name"

# A document of the program's: "Letter", a TEXT file of its creator (an
# AppleDouble sidecar with Finder information alone).
printf 'Dear reader,\r' >"$library/$folder/Letter"
{
	printf '\000\005\026\007\000\002\000\000'
	printf '\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000'
	printf '\000\001\000\000\000\011\000\000\000\046\000\000\000\040'
	printf 'TEXT%s' "$creator"
	printf '\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000'
} >"$library/$folder/._Letter"
printf 'plain text\n' >"$scratch/in/notes.txt"
printf 'dropped while sprung open\n' >"$scratch/in/moved.txt"
# A folder with a folder in it, a document in each.
mkdir -p "$library/$folder/Stuff/Deeper"
for doc in "Stuff/Inner Note" "Stuff/Deeper/Deeper Note"; do
	printf 'Inside\r' >"$library/$folder/$doc"
	cp "$library/$folder/._Letter" "$library/$folder/$(dirname "$doc")/._$(basename "$doc")"
done
# The container's GTK finds no icon theme of its own: Adwaita's, as a
# desktop would have.
mkdir -p "$scratch/home/.config/gtk-4.0"
printf '[Settings]\ngtk-icon-theme-name=Adwaita\n' >"$scratch/home/.config/gtk-4.0/settings.ini"

cat >"$scratch/drive.txt" <<EOF
wait 2
snap /scratch/shots/01-library.png
go $in
expect $name
expect Letter
select $name
wait 2
snap /scratch/shots/02-icons.png
view list
snap /scratch/shots/03-list.png
view columns
wait 1
snap /scratch/shots/04-columns.png
view icons
select Letter
do info
wait 1
shot /scratch/shots/05-info.png
do duplicate
expect Letter copy
select Letter copy
rename Renamed Letter
expect Renamed Letter
expect-file $in/._Renamed Letter
select Renamed Letter
do alias
expect Renamed Letter alias
select Renamed Letter
do trash
expect-gone Renamed Letter
expect-file $trash/files/Renamed Letter
expect-file $trash/files/._Renamed Letter
expect-file $trash/info/Renamed Letter.trashinfo
do new-folder
expect untitled folder
drop $in/untitled folder|$in/Letter|$in/._Letter
expect-file $in/untitled folder/._Letter
drop-move $in|/scratch/in/notes.txt
expect notes.txt
view list
select notes.txt|Letter|Renamed Letter alias
snap /scratch/shots/06-after.png
do new-tab
wait 1
go $trash/files
expect Renamed Letter
snap /scratch/shots/07-trash-tab.png
select Renamed Letter
do put-back
expect-file $in/._Renamed Letter
go $in
expect Renamed Letter
view icons
wait 1
move Letter|350|280
expect-at Letter|350|280
expect-place Letter|160|200
move notes.txt|420|385
expect-at notes.txt|420|385
snap /scratch/shots/08-icons-placed.png
go $library
go $in
expect-at Letter|350|280
expect-at notes.txt|420|385
do clean-up
expect-at Letter|348|252
expect-place Letter|144|199
xdrag Letter|112|-120
expect-at Letter|460|132
snap /scratch/shots/09-icon-dragged.png
select Renamed Letter
key right
expect-selected Renamed Letter alias
view list
expand Stuff
expect Inner Note
expand Deeper
expect Deeper Note
do refresh
wait 1
expect Deeper Note
snap /scratch/shots/10-list-open.png
collapse Stuff
view icons
hover Stuff
wait 1
expect-location $in/Stuff
snap /scratch/shots/11-sprung.png
hover-end
wait 1
expect-location $in
hover Stuff
wait 1
expect-location $in/Stuff
drop-move $in/Stuff|/scratch/in/moved.txt
wait 1
expect moved.txt
expect-location $in/Stuff
go $in
xhold notes.txt|Stuff|3
wait 1.5
expect-location $in/Stuff
shot /scratch/shots/12-held-sprung.png
wait 3
expect-location $in
expect notes.txt
xhold notes.txt|Stuff|2|drop
wait 4
expect-location $in/Stuff
expect notes.txt
expect-file $in/Stuff/notes.txt
go $in
select Letter
do preview
expect-preview
wait 2
shot /scratch/shots/13-preview.png
do preview
select $name
do preview
wait 4
shot /scratch/shots/14-preview-program.png
do preview
select Letter
open
wait 20
shot /scratch/shots/15-opened.png
select Renamed Letter
open
wait 8
shot /scratch/shots/16-handed.png
quit
EOF

BLUEBOX_BROWSER_DRIVE=/scratch/drive.txt BLUEBOX_LINUX_SCRATCH=$scratch \
	sh "$here/linux.sh" gui browser "$in" 2>&1 | tee "$scratch/browser.log"
status=0
grep -q 'step failed' "$scratch/browser.log" && status=1

check() {
	if [ -e "$1" ]; then
		echo "ok: $1"
	else
		echo "missing: $1"
		status=1
	fi
}
check "$library/$folder/._Renamed Letter"
check "$library/$folder/._Renamed Letter alias"
check "$library/$folder/untitled folder/._Letter"
check "$library/$folder/Stuff/notes.txt"
check "$library/$folder/Stuff/moved.txt"
[ -e "$scratch/in/notes.txt" ] && {
	echo "not moved: $scratch/in/notes.txt"
	status=1
}
grep -q 'launched' "$scratch/browser.log" || {
	echo "the document did not open"
	status=1
}
grep -q 'handed 1 document' "$scratch/browser.log" || {
	echo "the second document was not handed to the run"
	status=1
}
ls "$scratch/shots"
exit "$status"
