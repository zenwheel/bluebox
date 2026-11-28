#!/bin/sh
# Build the native SDK's samples (docs/SDK.md) and run each headless with a
# script, saving screenshots on the way: SDKTextEdit (C: typing, selecting,
# Copy and Paste, Speak Selection, the About box; then printing a file it
# is sent in Print Documents to a PDF), SDKSketch (Swift: drawing in
# colours, printed to a PDF) and SDKFetch (C: HTTP downloads from a web server
# started here on 127.0.0.1, saved through Standard File and compared with
# what was served).  Speech is logged, not spoken.
#
# usage: sh scripts/sdk-samples.sh [output folder]   (default .build/sdk-samples)
set -eu

root=$(cd "$(dirname "$0")/.." && pwd)
out=${1:-$root/.build/sdk-samples}
mkdir -p "$out"
cd "$root"
swift build -c release --product SDKTextEdit >/dev/null
swift build -c release --product SDKSketch >/dev/null
swift build -c release --product SDKFetch >/dev/null
bin=$(swift build -c release --show-bin-path)

# The editor's window is at 30,50 (global); its text starts at 34,54.  A
# second click within the double-click time (a tenth of a second here is a
# million instructions) would select a word: the waits keep them apart.
keys="wait:2000000,click:500/330,return,text:Typed into a classic TextEdit record by a native program."
keys="$keys,wait:300000,snap:$out/textedit-typed.png"
keys="$keys,wait:6000000,down:36/62,move:150/62,move:262/62,up:262/62"
keys="$keys,wait:300000,snap:$out/textedit-selection.png,menu:131/1"
keys="$keys,cmd-c,wait:6000000,click:500/330,return,cmd-v,wait:300000,snap:$out/textedit-pasted.png"
keys="$keys,menu:128/1,wait:1000000,snap:$out/textedit-about.png,return,wait:300000"
"$bin/SDKTextEdit" --headless --instructions 60000000 --speech-record "$out/speech.txt" --keys "$keys" \
	>"$out/textedit.txt"

# Print Documents at launch (as the Finder's Print): the file opened,
# printed through the Printing Manager to a PDF file, and the editor quits.
printf 'Printed by a native program\nthrough the classic Printing Manager.\n' >"$out/notes.txt"
rm -f "$out/notes.pdf"
"$bin/SDKTextEdit" --headless --instructions 60000000 --print "$out/notes.txt" --print-to "$out/notes.pdf" \
	>"$out/textedit-print.txt"
if [ -s "$out/notes.pdf" ]; then
	echo "SDKTextEdit: Print Documents printed notes.txt to notes.pdf"
else
	echo "SDKTextEdit: nothing printed (see $out/textedit-print.txt)" >&2
	exit 1
fi

# The sketch's window is at 16,44; its palette's swatches 34 wide from 24,50.
keys="wait:1500000,down:120/160,move:180/200,move:260/230,move:340/210,up:400/170"
keys="$keys,click:174/59,down:150/300,move:250/330,move:330/360,up:420/380"
keys="$keys,click:208/59,text:6,down:470/110,move:480/220,move:520/300,up:560/330"
keys="$keys,click:242/59,text:2,down:60/420,move:120/380,move:200/430,move:280/380,move:360/430,up:440/390"
keys="$keys,wait:300000,snap:$out/sketch.png,cmd-p,wait:300000,menu:128/1,wait:300000"
rm -f "$out/sketch.pdf"
"$bin/SDKSketch" --headless --instructions 40000000 --print-to "$out/sketch.pdf" --keys "$keys" >"$out/sketch.txt"
if [ -s "$out/sketch.pdf" ]; then
	echo "SDKSketch: printed the drawing to sketch.pdf (the Carbon Printing Manager's session calls)"
else
	echo "SDKSketch: nothing printed (see $out/sketch.txt)" >&2
	exit 1
fi

# SDKFetch: a web server on a free port of 127.0.0.1 serving a temporary
# folder, a download of each kind (a Content-Length, a redirect, a chunked
# body), each saved where --file-answer says and compared with the file.
www=$(mktemp -d "${TMPDIR:-/tmp}/sdkfetch.XXXXXX")
server=
cleanup() {
	if [ -n "$server" ]; then
		kill "$server" 2>/dev/null || :
	fi
	rm -rf "$www"
}
trap cleanup EXIT INT TERM
mkdir "$www/site"
head -c 300000 /dev/urandom >"$www/site/data.bin"
printf 'Hello from the web server, as SDKFetch saw it.\n' >"$www/site/hello.txt"
python3 -I "$root/scripts/sdk-fetch-server.py" "$www/site" "$www/port" 2>"$out/fetch-server.txt" &
server=$!
tries=0
while [ ! -s "$www/port" ]; do
	tries=$((tries + 1))
	if [ "$tries" -gt 20 ]; then
		echo "sdk-samples: the web server did not start" >&2
		exit 1
	fi
	sleep 1
done
port=$(cat "$www/port")
fetch() { # name url-path served-file
	rm -f "$out/fetched-$1" "$out/._fetched-$1"
	"$bin/SDKFetch" --headless --instructions 200000000 --file-answer "$out/fetched-$1" \
		--keys "wait:1500000,snap:$out/fetch-$1-start.png,cmd-g" "http://127.0.0.1:$port$2" --quit \
		>"$out/fetch-$1.txt"
	if cmp -s "$www/site/$3" "$out/fetched-$1"; then
		echo "SDKFetch $1: the same as served"
	else
		echo "SDKFetch $1: differs from what was served (see $out/fetch-$1.txt)" >&2
		exit 1
	fi
}
fetch plain /data.bin data.bin
fetch redirect /redirect/hello.txt hello.txt
fetch chunked /chunked/data.bin data.bin
# The window when a download is done, and the About box.
"$bin/SDKFetch" --headless --instructions 60000000 --file-answer "$out/fetched-shown" \
	--keys "wait:1500000,cmd-g,wait:6000000,snap:$out/fetch-done.png,menu:128/1,wait:1000000,snap:$out/fetch-about.png,return" \
	"http://127.0.0.1:$port/data.bin" >"$out/fetch-shown.txt"
# https is refused with a message.
"$bin/SDKFetch" --headless --instructions 8000000 --keys "wait:1500000,cmd-g,wait:1000000,snap:$out/fetch-https.png" \
	"https://127.0.0.1:$port/data.bin" >"$out/fetch-https.txt" || :
grep -q "https needs TLS" "$out/fetch-https.txt" || { echo "SDKFetch: https was not refused" >&2; exit 1; }

for f in textedit-typed textedit-selection textedit-pasted textedit-about sketch fetch-done fetch-about fetch-https; do
	echo "$out/$f.png"
done
