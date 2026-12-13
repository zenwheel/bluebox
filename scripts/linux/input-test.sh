#!/bin/sh
# The GTK host's mouse, tried end to end on an X server in memory (linux.sh
# gui: Xvfb, openbox), after `sh scripts/linux/linux.sh build`:
#
#   sh scripts/linux/input-test.sh SCRATCH PROGRAM DOCUMENT
#
# PROGRAM (with its ._ sidecar beside it, if it has one) opens DOCUMENT, a
# text longer than its window: BBEdit Lite 3.0 and its Quickstart, say.
# Pass programs that went through the network filter: the container has no
# network, but the rule is the same.
#
# Checked: the cursor over the program's text and beside it is the
# desktop's own, as XFixes names it (the I-beam "text", the arrow
# "default"), not an image of the classic one; and the scroll wheel turned
# over the text scrolls it (GTK 4's scroll events carry no place: the
# host's took the window's top left, where no scroll bar is, and nothing
# scrolled).  The screenshots are in SCRATCH/shots; the exit status is the
# number of failures.

set -u

if [ $# -ne 3 ]; then
	echo "usage: sh scripts/linux/input-test.sh SCRATCH PROGRAM DOCUMENT" >&2
	exit 2
fi
here=$(cd "$(dirname "$0")" && pwd)
scratch=$(mkdir -p "$1" && cd "$1" && pwd)
program=$(basename "$2")
document=$(basename "$3")

copy() { # file folder
	cp "$1" "$2/"
	[ -f "$(dirname "$1")/._$(basename "$1")" ] && cp "$(dirname "$1")/._$(basename "$1")" "$2/"
	return 0
}

rm -rf "${scratch:?}/in" "${scratch:?}/shots" "${scratch:?}/home" "$scratch/result.txt"
mkdir -p "$scratch/in" "$scratch/shots"
copy "$2" "$scratch/in"
copy "$3" "$scratch/in"
printf '%s\n' "$program" >"$scratch/program.txt"

# The cursor the X server shows, by name (XFixes): built in the container.
cat >"$scratch/xcursor.c" <<'EOF'
#include <X11/Xlib.h>
#include <X11/extensions/Xfixes.h>
#include <stdio.h>
int main(void)
{
	Display *d = XOpenDisplay(NULL);
	XFixesCursorImage *c = d ? XFixesGetCursorImage(d) : NULL;
	if (!c)
		return 1;
	printf("%s %dx%d\n", c->name && *c->name ? c->name : "(image)", c->width, c->height);
	return 0;
}
EOF

cat >"$scratch/drive.sh" <<'EOF'
#!/bin/sh
out=/scratch/result.txt
PROGRAM=$(cat /scratch/program.txt)
say() { echo "$*" >>"$out"; }
shot() { xwd -root -silent | convert xwd:- "png:/scratch/shots/$1.png"; }
clang -o /tmp/xcursor /scratch/xcursor.c -lXfixes -lX11 || { say "FAIL the XFixes helper did not build"; exit; }
n=0
until win=$(xdotool search --onlyvisible --name "$PROGRAM" 2>/dev/null | head -n 1) && [ -n "$win" ]; do
	n=$((n + 1))
	[ "$n" -gt 60 ] && { say "FAIL no window named $PROGRAM"; exit; }
	sleep 0.5
done
sleep 6
eval "$(xdotool getwindowgeometry --shell "$win")"
# The text: a third of the way across, two thirds down; beside it, the
# window's left edge, outside the program's document window.
tx=$((X + WIDTH / 3)) ty=$((Y + HEIGHT * 2 / 3))
xdotool mousemove "$tx" "$ty"
sleep 1
over=$(/tmp/xcursor)
case $over in
text*) say "ok the I-beam over the text is the desktop's ($over)" ;;
*) say "FAIL over the text the cursor is $over, not the desktop's I-beam" ;;
esac
xdotool mousemove "$((X + 8))" "$((Y + HEIGHT / 2))"
sleep 1
over=$(/tmp/xcursor)
case $over in
default*|left_ptr*) say "ok the arrow beside the text is the desktop's ($over)" ;;
*) say "FAIL beside the text the cursor is $over, not the desktop's arrow" ;;
esac
xdotool mousemove "$tx" "$ty"
sleep 1
shot before
for i in 1 2 3 4 5 6; do
	xdotool click 5
	sleep 0.2
done
sleep 2
shot after
if [ "$(compare -metric AE /scratch/shots/before.png /scratch/shots/after.png null: 2>&1 | cut -d ' ' -f 1)" != 0 ]; then
	say "ok six notches of the wheel down scrolled the text"
else
	say "FAIL the wheel scrolled nothing"
fi
say done
EOF

BLUEBOX_LINUX_SCRATCH=$scratch BLUEBOX_X_DRIVE=/scratch/drive.sh BLUEBOX_GTK_QUIT_AFTER=40 \
	sh "$here/linux.sh" gui run "/scratch/in/$program" "/scratch/in/$document" >"$scratch/run.log" 2>&1 || true
if [ ! -f "$scratch/result.txt" ]; then
	echo "FAIL the drive did not run (see $scratch/run.log)"
	exit 1
fi
cat "$scratch/result.txt"
grep -q '^done' "$scratch/result.txt" || echo "FAIL the drive did not finish"
fails=$(grep -c '^FAIL' "$scratch/result.txt")
grep -q '^done' "$scratch/result.txt" || fails=$((fails + 1))
exit "$fails"
