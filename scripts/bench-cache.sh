#!/bin/sh
# Launch times with the translation cache: for each program, a run with an
# empty cache (cold), again with the cache it left (warm), from a copy of
# the program in another folder (moved), and with a fresh cache filled by
# bluebox pretranslate first (aot), each from a fresh copy of the same home.
# Also a run without the JIT, whose end state (stop, instruction count,
# registers) the others should match.
#
# usage: sh scripts/bench-cache.sh <bluebox> <work dir> <list file>
#   list file: lines of  arch<TAB>max instructions<TAB>application path
set -eu

bin=${1:?usage}
work=${2:?usage}
list=${3:?usage}
mkdir -p "$work"

state() {
	grep -E '^(instruction limit|stopped:|pc |d0 |a0 |PowerPC|r[0-9])' "$1" |
		sed 's/\(sr [0-9A-F][0-9A-F][0-9A-F]\)[0-9A-F]/\1x/' || true
}

# run <name> <app> <arch> <max> [options...]: wall seconds; output in $work/<name>.txt
run() {
	name=$1
	app=$2
	arch=$3
	max=$4
	shift 4
	rm -rf "$work/run-home"
	cp -cR "$work/home" "$work/run-home"
	env HOME="$work/run-home" /usr/bin/time -p "$bin" run "$app" "--$arch" --headless --max "$max" "$@" \
		> "$work/$name.txt" 2> "$work/$name.err" || true
	awk '/^real/ { printf "%.2f", $2 }' "$work/$name.err"
}

# The JIT line's translation time and blocks from the cache.
jitinfo() {
	sed -n 's/^jit ([a-z0-9]*): \([0-9]*\) blocks translated (\([0-9]*\) from the cache) in \([0-9.]*\) ms.*/\3ms \2\/\1/p' \
		"$1" | tr '\n' ' '
}

printf '%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n' arch program interp cold warm moved "aot(+pretranslate)" state
while IFS='	' read -r arch max app; do
	case $arch in '' | '#'*) continue ;; esac
	prog=$(basename "$app")
	rm -rf "${work:?}/home" "${work:?}/cache" "${work:?}/moved"
	mkdir -p "$work/home"
	HOME="$work/home" "$bin" run "$app" "--$arch" --headless --max 1000 --no-jit > /dev/null 2>&1 || true
	ti=$(run interp "$app" "$arch" "$max" --no-jit)
	tc=$(run cold "$app" "$arch" "$max" --jit --jit-cache "$work/cache")
	tw=$(run warm "$app" "$arch" "$max" --jit --jit-cache "$work/cache")
	mkdir -p "$work/moved"
	cp -cR "$(dirname "$app")" "$work/moved/folder"
	tm=$(run moved "$work/moved/folder/$prog" "$arch" "$max" --jit --jit-cache "$work/cache")
	rm -rf "$work/cache"
	tp=$(env HOME="$work/home" /usr/bin/time -p "$bin" pretranslate "$app" "--$arch" --jit-cache "$work/cache" \
		2>&1 > "$work/pre.txt" | awk '/^real/ { printf "%.2f", $2 }')
	ta=$(run aot "$app" "$arch" "$max" --jit --jit-cache "$work/cache")
	same=same
	state "$work/interp.txt" > "$work/interp.state"
	for f in cold warm moved aot; do
		state "$work/$f.txt" > "$work/$f.state"
		cmp -s "$work/interp.state" "$work/$f.state" || same="DIFFERS($f)"
	done
	printf '%s\t%s\t%ss\t%ss %s\t%ss %s\t%ss %s\t%ss(+%ss) %s\t%s\n' "$arch" "$prog" "$ti" "$tc" "$(jitinfo "$work/cold.txt")" \
		"$tw" "$(jitinfo "$work/warm.txt")" "$tm" "$(jitinfo "$work/moved.txt")" "$ta" "$tp" \
		"$(jitinfo "$work/aot.txt")" "$same"
	sed -n 's/^pretranslated: /	pretranslated: /p' "$work/pre.txt"
done < "$list"
