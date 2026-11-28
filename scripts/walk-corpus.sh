#!/bin/sh
# Walk every corpus program's menus (bluebox run --walk-menus) with the
# heaps checked after every Toolbox call, several at a time, each in a
# home of its own and from a copy of its folder (the walk saves and
# exports; the corpus is never written), and rank what went wrong.  A
# binary built with AddressSanitizer (swift build --sanitize=address)
# also catches Blue Box's own memory errors.
#
# usage: sh scripts/walk-corpus.sh <census dir> <work dir> [bluebox binary] [jobs]
#   The census dir holds corpus/ and census_list.txt (paths under corpus/,
#   one a line).  Writes <work dir>/walk.tsv (program, how it ended, the
#   last step: a menu item or, with no menu bar, a button, a target or a
#   key; items chosen; a note when the program entered the debugger, which
#   logs and goes on: "debugger entered N times at P places (last: ...)")
#   and <work dir>/report.txt (the failures by kind,
#   most first; a program with no menu bar that was walked as a window of
#   buttons or as a game drawing on, or that runs only in the background,
#   ends "menu walk finished" too, one whose screen was walked "screen walk
#   finished", one with nothing on the screen "menu walk found no menu bar
#   or window"; then, as notes, how many programs entered the debugger);
#   each run's output is kept in <work dir>/logs/.  A screen
#   walk's step that ended the program is avoided in a run again.
#   HEAPCHECK=n checks the heaps every nth call (default 1; 0 for none),
#   CODECHECK=n checks a PowerPC program's code for changes every nth
#   call (default 0, none),
#   WALK_TIMEOUT=s gives each run s seconds (default 600), MAX=n instructions
#   (default 24000000000), NOWALK=1 leaves the programs alone (no walk),
#   SHOTS=1 keeps each run's last screen in logs/ (its name, .png),
#   SILENT_SOUND= (empty) runs without the silent sound handler, which by
#   default takes every sound as a window's host would and plays nothing,
#   BLUEBOX_SERIALS=file the user's serials (default ~/VAM/serials.tsv in
#   the real home, as each run has a home of its own; empty for none),
#   whose values a walk types into a registration and never logs.
set -eu
LC_ALL=C
export LC_ALL
# timeout (coreutils), where Homebrew puts it.
PATH="$PATH:/opt/homebrew/bin:/usr/local/bin"
export PATH

dir=${1:?usage: walk-corpus.sh <census dir> <work dir> [bluebox binary] [jobs]}
work=${2:?usage: walk-corpus.sh <census dir> <work dir> [bluebox binary] [jobs]}
root=$(cd "$(dirname "$0")/.." && pwd)
# The release binary where SwiftPM puts it (.build/release is a link that
# a full build may leave out).
bin=${3:-${BLUEBOX:-"$(cd "$root" && swift build -c release --show-bin-path)/bluebox"}}
jobs=${4:-8}
BLUEBOX_SERIALS=${BLUEBOX_SERIALS-$HOME/VAM/serials.tsv}
export BLUEBOX_SERIALS
mkdir -p "$work/logs" "$work/homes"

# A copy of a program's folder in the home, where the run is to find it
# (printed): under the two folders above it, holding copies of the files
# in them, and of the folders beside its own (where there are at most 8),
# as a library its package keeps there is found (cfm.c), the corpus root
# not passed.  The folders are called
# "up" and the program's own "copy", as it always was in the walk: the
# names don't matter to the search, and iShell Editor's own path code
# overwrites its code where a folder in its path has a dot in its name.
# An application package's keep theirs (Contents/MacOS), and the folders
# beside MacOS are copied too, where its libraries are (Frameworks,
# Libraries).
# Remove a run's home: a program may have locked files in it (SetFLock
# is the host file's locked flag, which rm can't pass).
remove_home() {
	if command -v chflags >/dev/null 2>&1 && [ -e "$1" ]; then
		chflags -R nouchg "$1" 2>/dev/null || :
	fi
	rm -rf "$1"
}

copy_folder() {
	from=$1
	to=$2/pkg
	package=
	if [ "$(basename "$from")" = MacOS ] && [ "$(basename "$(dirname "$from")")" = Contents ]; then
		package=1
	fi
	up=$from
	for _ in 1 2; do
		up=$(dirname "$up")
		[ "$up" != "$dir/corpus" ] && [ "$up" != "$dir" ] || break
		to=$to/up
	done
	if [ -n "$package" ]; then
		to=$(dirname "$to")/Contents/MacOS
	else
		to=$to/copy
	fi
	mkdir -p "$(dirname "$to")"
	cp -cR "$from" "$to" 2>/dev/null || cp -R "$from" "$to"
	up=$from
	at=$(dirname "$to")
	while [ "$at" != "$2/pkg" ]; do
		up=$(dirname "$up")
		for f in "$up"/* "$up"/.[!.]*; do
			[ -f "$f" ] || continue
			cp -c "$f" "$at/" 2>/dev/null || cp "$f" "$at/"
		done
		at=$(dirname "$at")
	done
	if [ -n "$package" ]; then
		for f in "$(dirname "$from")"/*; do
			[ -d "$f" ] && [ "$f" != "$from" ] || continue
			cp -cR "$f" "$(dirname "$to")/" 2>/dev/null || cp -R "$f" "$(dirname "$to")/"
		done
	else
		# The folders beside the program's, where it has at most 8: the
		# Code Fragment Manager looks in them too (PatchDance's "ToolBox
		# 3.0", QuarkXPress's "Items for System Folder").
		up=$(dirname "$from")
		n=0
		for f in "$up"/*; do
			[ -d "$f" ] && n=$((n + 1))
		done
		if [ "$up" != "$dir/corpus" ] && [ "$up" != "$dir" ] && [ "$n" -le 8 ]; then
			for f in "$up"/*; do
				[ -d "$f" ] && [ "$f" != "$from" ] || continue
				cp -cR "$f" "$(dirname "$to")/" 2>/dev/null || cp -R "$f" "$(dirname "$to")/"
			done
		fi
	fi
	printf '%s\n' "$to"
}

# One program: its line of walk.tsv.  With a second argument, that one of
# the applications an archive holds (--app).
walk_one() {
	rel=$1
	app=${2:-}
	key=$(printf '%s%s' "$rel" "${app:+ $app}")
	name=$(printf '%s' "$key" | tr '/ ' '__')
	# Paths the mapping makes the same ("sys7 v4-8/..." and "sys7_v4-8/...")
	# would share a home and log, and parallel runs delete each other's
	# copy: those names are kept apart by the path's checksum.
	if [ -f "$work/ambiguous.txt" ] && grep -Fqx -- "$name" "$work/ambiguous.txt"; then
		name=${name}_$(printf '%s' "$key" | cksum | cut -d ' ' -f 1)
	fi
	# A file name has at most 255 bytes: a long one shortened, kept apart
	# from others by its checksum.
	if [ "$(printf '%s' "$name" | wc -c)" -gt 200 ]; then
		name=$(printf '%s' "$name" | tr -c 'A-Za-z0-9._-' '_' | cut -c1-160)_$(printf '%s' "$name" | cksum | cut -d ' ' -f 1)
	fi
	home="$work/homes/$name"
	log="$work/logs/$name.txt"
	# A clone where the file system makes them (APFS: no space, no time).
	folder=$(dirname "$dir/corpus/$rel")
	if [ ! -d "$folder" ]; then
		printf '%s\tnot in corpus/ (inside an archive)\t\t0\n' "$rel"
		return
	fi
	# NOWALK: the program left alone, to tell its own quits from the walk's.
	walk=--walk-menus
	[ -z "${NOWALK:-}" ] || walk=--census
	# A step of a screen walk (a program with no menu bar) that ended the
	# program: the run again from a fresh copy without it, up to three
	# times (runs go the same way each time, so it gets as far again);
	# the run before kept if this one found nothing more to do.
	avoid=
	tries=0
	while :; do
		remove_home "$home"
		copy=$(copy_folder "$folder" "$home")
		status=0
		set -- "$copy/$(basename "$rel")" --headless --census "$walk" --max "${MAX:-24000000000}"
		[ -z "$app" ] || set -- "$@" --app "$app"
		[ -z "${SHOTS:-}" ] || set -- "$@" --screenshot "$work/logs/$name.png"
		while IFS= read -r step; do
			[ -z "$step" ] || set -- "$@" --walk-avoid "$step"
		done <<-EOF
			$avoid
		EOF
		HOME="$home" BLUEBOX_SILENT_SOUND="${SILENT_SOUND-1}" BLUEBOX_HEAPCHECK="${HEAPCHECK-1}" BLUEBOX_CODECHECK="${CODECHECK-0}" ASAN_OPTIONS=detect_leaks=0 timeout "${WALK_TIMEOUT:-600}" \
			"$bin" run "$@" >"$log" 2>&1 || status=$?
		remove_home "$home"
		if [ "$tries" -gt 0 ] && grep -a -q '^stopped: menu walk found no menu bar' "$log"; then
			mv "$log.before" "$log"
			status=0
			break
		fi
		rm -f "$log.before"
		if [ -n "${NOWALK:-}" ] || [ "$tries" -ge 3 ] || ! grep -a -q '^stopped: ExitToShell' "$log"; then
			break
		fi
		quit=$(grep -a -E '^walk: (menu|button|target|key) ' "$log" | tail -n 1 |
			sed -n -E 's/^walk: target.* at ([0-9]+,[0-9]+) \(.*/\1/p; s/^walk: (key [^(]*) \(screen.*/\1/p')
		[ -n "$quit" ] || break
		avoid=$(printf '%s\n%s' "$avoid" "$quit")
		cp "$log" "$log.before"
		tries=$((tries + 1))
	done
	if grep -q 'ERROR: AddressSanitizer' "$log"; then
		end="host memory error: $(grep -m 1 'ERROR: AddressSanitizer' "$log" | sed 's/.*AddressSanitizer: //' | cut -c1-80)"
	elif [ "$status" -ge 128 ] || [ "$status" -eq 124 ]; then
		end="host exit $status"
	else
		# How the run stopped; a "bluebox:" line only when there is none
		# (others are notes, such as pages a headless run did not print).
		# A grep that finds nothing must not end the run under set -e,
		# which would leave the program out of walk.tsv.
		end=$(grep -a -m 1 -E '^stopped:|^instruction limit|^several applications' "$log" || true)
		[ -n "$end" ] || end=$(grep -a -m 1 '^bluebox:' "$log" || true)
		end=$(printf '%s\n' "$end" | sed -E 's/ after [0-9]+ instructions//; s/\(pc [0-9A-F]+\)//' | cut -c1-120)
	fi
	# An archive of several applications: each of them in turn, by its
	# path inside the archive (names alone can be the same).
	if [ -z "$app" ] && grep -q '^several applications' "$log"; then
		sed -n '/^several applications/,$ s/^  //p' "$log" | while IFS= read -r one; do
			walk_one "$rel" "$one"
		done
		return
	fi
	step=$(grep -a -E '^walk: (menu|button|target|key)' "$log" | tail -n 1 | sed 's/^walk: //')
	items=$(grep -a -c '^walk: menu' "$log" || true)
	note=$(grep -a -m 1 '^debugger entered ' "$log" | sed 's/, went on//' | tr -d '\t' | cut -c1-160 || true)
	printf '%s\t%s\t%s\t%s\t%s\n' "$rel${app:+ [$app]}" "${end:-none}" "${step:-}" "$items" "$note"
}

# One program, the fifth argument: what each of the parallel runs below does.
if [ $# -ge 5 ]; then
	walk_one "$5"
	exit 0
fi

# The names two or more paths map to (see walk_one).
grep -v '^$' "$dir/census_list.txt" | tr '/ ' '__' | sort | uniq -d >"$work/ambiguous.txt"

# Each path as an argument of its own (xargs -I would stop at the first
# path over 255 bytes, leaving the rest unwalked).
grep -v '^$' "$dir/census_list.txt" | while IFS= read -r rel; do
	printf '%s\0' "$rel"
done | xargs -0 -n 1 -P "$jobs" sh "$0" "$dir" "$work" "$bin" "$jobs" >"$work/walk.tsv" || true

# The failures by kind: host errors, damaged heaps or code, missing routines,
# CPU faults, then the rest; walks that finished or reached the limit
# waiting for input are fine.
cut -f2 "$work/walk.tsv" | sed -E 's/^(host memory error: [^ ]+ [^ ]+).*/\1/; s/^(heap damaged by [^ ]+).*/\1/; s/^(code changed by [^ ]+).*/\1/; s/^(stopped: unimplemented: [^ ]+).*/\1/; s/^(stopped: library not found: .*) \(for [^)]*\).*/\1/; s/^(stopped: menu walk stuck in a dialog).*/\1/' |
	grep -v -E 'menu walk finished|screen walk finished|waiting for input|not in corpus' | sort | uniq -c | sort -rn >"$work/report.txt" || true
# Notes, not failures: the programs that entered the debugger (Debugger,
# DebugStr, SysBreak), which logged it and went on.
noted=$(cut -f5 "$work/walk.tsv" | grep -c '^debugger entered' || true)
if [ "$noted" -gt 0 ]; then
	{
		printf '\nnotes (not failures):\n'
		printf '%7d entered the debugger and went on\n' "$noted"
		cut -f1,5 "$work/walk.tsv" | grep -a "$(printf '\t')debugger entered" | sed 's/^/        /'
	} >>"$work/report.txt"
fi
printf '%s programs, %s finished their walk, %s entered the debugger\n' "$(wc -l <"$work/walk.tsv" | tr -d ' ')" \
	"$(grep -c -E 'menu walk finished|screen walk finished' "$work/walk.tsv" || true)" "$noted"
