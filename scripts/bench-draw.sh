#!/bin/sh
# M18's drawing benchmark: corpus programs whose time goes to QuickDraw
# (CopyBits, DrawPicture, text and fills more than their own code) run
# headless for a fixed number of instructions by two builds, the one
# measured and a reference (the C paths as they were: a build of the
# commit before the work), each in a home of its own made fresh for
# every run, the reference first.  Each run's screen is saved at the end,
# and the two builds' screens and stop lines compared: the speed counts
# only when both are the same.  Prints a line per program with the
# processor seconds (user + system, steadier than the wall clock on a
# loaded host; the best of the runs) of each build and the speed-up.
#
# usage: sh scripts/bench-draw.sh <corpus dir> <work dir> <reference binary> [binary] [runs]
#   The corpus dir is the corpus's root (~/VAM/corpus).  Programs are
#   cloned into the work dir and run from there.  BENCH_ONLY=text runs
#   only the programs whose path has text in it.  Exits 1 when a screen
#   or stop line differs.
set -eu

corpus=${1:?usage: bench-draw.sh <corpus dir> <work dir> <reference binary> [binary] [runs]}
work=${2:?usage: bench-draw.sh <corpus dir> <work dir> <reference binary> [binary] [runs]}
ref=${3:?usage: bench-draw.sh <corpus dir> <work dir> <reference binary> [binary] [runs]}
root=$(cd "$(dirname "$0")/.." && pwd)
bin=${4:-"$root/.build/release/bluebox"}
runs=${5:-3}
mkdir -p "$work"

# One run: prints the processor seconds; the screen goes to <out>.png and
# the stop line to <out>.stop.
run() {
	b=$1
	app=$2
	cpu=$3
	max=$4
	out=$5
	home="$work/home"
	rm -rf "$home"
	mkdir -p "$home"
	snap=$((max - 1000))
	HOME="$home" /usr/bin/time -p "$b" run "$app" "--$cpu" --headless --census --max "$max" \
		--keys "wait:$snap,snap:$out.png" > "$out.log" 2>&1 || true
	# (The reason only: where a waiting program's last wait ends varies
	# from run to run by a few instructions.)
	grep -a -m 1 -E '^stopped:|^instruction limit' "$out.log" | sed 's/ after [0-9]* instructions.*$//' > "$out.stop" || true
	LC_ALL=C awk '/^user/ { u = $2 } /^sys/ { s = $2 } END { printf "%.2f", u + s }' "$out.log"
}

# The best of <runs> runs.
best() {
	b=$1
	shift
	t=
	i=0
	while [ "$i" -lt "$runs" ]; do
		x=$(run "$b" "$@")
		if [ -z "$t" ] || [ "$(echo "$x < $t" | bc)" -eq 1 ]; then
			t=$x
		fi
		i=$((i + 1))
	done
	printf '%s' "$t"
}

status=0
tref=0
tnew=0
while IFS='|' read -r cpu max rel; do
	case $cpu in '' | '#'*) continue ;; esac
	case $rel in *"${BENCH_ONLY:-}"*) ;; *) continue ;; esac
	name=$(basename "$rel")
	src="$corpus/$(dirname "$rel")"
	dir="$work/apps/$(printf '%s' "$rel" | cksum | cut -d ' ' -f 1)"
	if [ ! -d "$dir" ]; then
		mkdir -p "$dir"
		cp -cR "$src/" "$dir/" 2> /dev/null || cp -R "$src/" "$dir/"
	fi
	app="$dir/$name"
	a=$(best "$ref" "$app" "$cpu" "$max" "$work/ref")
	b=$(best "$bin" "$app" "$cpu" "$max" "$work/new")
	same=same
	if ! cmp -s "$work/ref.png" "$work/new.png" || ! cmp -s "$work/ref.stop" "$work/new.stop"; then
		same=DIFFERS
		status=1
		cp "$work/ref.png" "$work/$name.ref.png" 2> /dev/null || true
		cp "$work/new.png" "$work/$name.new.png" 2> /dev/null || true
	fi
	tref=$(echo "$tref + $a" | bc)
	tnew=$(echo "$tnew + $b" | bc)
	printf '%s\t%s s reference, %s s now\t%sx\t%s\t%s\n' "$cpu" "$a" "$b" \
		"$(echo "scale=2; $a / $b" | bc)" "$same" "$name"
done <<'EOF'
# cpu|instructions|path under the corpus
68k|1500000000|shareware_games_s.zip/shareware_games_s.zip/shareware_games_s/Sim Tower.sit ƒ/Sim Tower/SimTower Demo
68k|300000000|shareware_games_s.zip/shareware_games_s.zip/shareware_games_s/Sail Away ƒ.sit ƒ/Sail Away ƒ/Sail Away
68k|1500000000|shareware_games_m.zip/shareware_games_m.zip/shareware_games_m/MacFormat Floppy Archive.sit ƒ/MacFormat Floppy Archive/MacFormat 1 /Lemmings ƒ/Lemmings
68k|1500000000|ClassicMacSurvivalKit.sit/ClassicMacSurvivalKit/ClassicMacSurvivalKit/Fun/Prince Of Persia.img.sit ƒ/Prince Of Persia/Prince of Persia
68k|1500000000|shareware_games_s.zip/shareware_games_s.zip/shareware_games_s/Snavely 1.0.5.sit ƒ/Snavely 1.0.5 ƒ/Snavely 1.0.5/Snavely! 1.0.5
EOF
printf 'all\t%s s reference, %s s now\t%sx\n' "$tref" "$tnew" "$(echo "scale=2; $tref / $tnew" | bc)"
exit "$status"
