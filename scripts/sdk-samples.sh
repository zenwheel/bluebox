#!/bin/sh
# Build the native SDK's samples (docs/SDK.md) and run each headless with a
# script, saving screenshots on the way: SDKTextEdit (C: typing, selecting,
# Copy and Paste, Speak Selection, the About box) and SDKSketch (Swift:
# drawing in colours).  Speech is logged, not spoken.
#
# usage: sh scripts/sdk-samples.sh [output folder]   (default .build/sdk-samples)
set -eu

root=$(cd "$(dirname "$0")/.." && pwd)
out=${1:-$root/.build/sdk-samples}
mkdir -p "$out"
cd "$root"
swift build -c release --product SDKTextEdit >/dev/null
swift build -c release --product SDKSketch >/dev/null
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

# The sketch's window is at 16,44; its palette's swatches 34 wide from 24,50.
keys="wait:1500000,down:120/160,move:180/200,move:260/230,move:340/210,up:400/170"
keys="$keys,click:174/59,down:150/300,move:250/330,move:330/360,up:420/380"
keys="$keys,click:208/59,text:6,down:470/110,move:480/220,move:520/300,up:560/330"
keys="$keys,click:242/59,text:2,down:60/420,move:120/380,move:200/430,move:280/380,move:360/430,up:440/390"
keys="$keys,wait:300000,snap:$out/sketch.png,menu:128/1,wait:300000"
"$bin/SDKSketch" --headless --instructions 40000000 --keys "$keys" >"$out/sketch.txt"

for f in textedit-typed textedit-selection textedit-pasted textedit-about sketch; do
	echo "$out/$f.png"
done
