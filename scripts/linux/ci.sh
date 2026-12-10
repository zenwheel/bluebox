#!/bin/sh
# The Linux CI's steps (.github/workflows/linux.yml), run in the repository
# inside swift:6.4.2-noble once scripts/linux/deps.sh --ci has installed
# its packages; `sh scripts/linux/linux.sh ci` runs the same in a clean
# container here.
#
#   sh scripts/linux/ci.sh build         swift build -c release, no warnings
#   sh scripts/linux/ci.sh build-tests   swift build --build-tests, no warnings
#   sh scripts/linux/ci.sh test [ARGS]   swift test [ARGS]
#   sh scripts/linux/ci.sh state-map     scripts/state-map.py --check on the debug build
#   sh scripts/linux/ci.sh completions   the release build's tab completion loaded in bash,
#                                        zsh and fish (completions-check.sh)
#   sh scripts/linux/ci.sh all           all of them, in that order
#
# A build fails on any warning (SwiftPM's, Swift's, clang's or the
# linker's), as the macOS build is kept free of them.  The tests that want
# what the CI has not (the corpus, raw sockets, a sound or print server)
# skip themselves; `bluebox install`'s files are checked by its tests with
# desktop-file-validate and update-mime-database (DesktopInstallTests).
#
# BLUEBOX_SCRATCH is SwiftPM's folder (default .build), BLUEBOX_LINUX_JOBS
# its compile jobs at once (default SwiftPM's, one per CPU).

set -eu

repo=$(cd "$(dirname "$0")/../.." && pwd)
cd "$repo"
scratch=${BLUEBOX_SCRATCH:-$repo/.build}
logs=${TMPDIR:-/tmp}/bluebox-ci
mkdir -p "$logs"

swiftpm() {
	sub=$1
	shift
	swift "$sub" --scratch-path "$scratch" ${BLUEBOX_LINUX_JOBS:+-j "$BLUEBOX_LINUX_JOBS"} "$@"
}

# build NAME ARGS...: swift build ARGS, its output kept in NAME.log; fails
# if the build does, or if it printed a warning.
build() {
	name=$1
	shift
	log=$logs/$name.log
	rm -f "$log.status"
	{ swiftpm build "$@" || echo "$?" >"$log.status"; } 2>&1 | tee "$log"
	if [ -f "$log.status" ]; then
		echo "ci.sh: swift build $* failed ($(cat "$log.status"))" >&2
		exit 1
	fi
	if grep -n 'warning:' "$log" >"$logs/$name.warnings"; then
		echo "ci.sh: swift build $* printed warnings:" >&2
		cat "$logs/$name.warnings" >&2
		exit 1
	fi
}

state_map() {
	# The C targets' objects of the debug build (build-tests or test).
	set -- "$scratch"/out/Intermediates.noindex/bluebox.build/Debug-linux*
	if [ ! -d "$1" ]; then
		echo "ci.sh: no debug build in $scratch (build-tests first)" >&2
		exit 1
	fi
	python3 -I scripts/state-map.py --check "$1"
}

cmd=${1:-all}
[ $# -gt 0 ] && shift
case $cmd in
build) build release -c release "$@" ;;
build-tests) build tests --build-tests "$@" ;;
test) swiftpm test "$@" ;;
state-map) state_map ;;
completions) sh scripts/linux/completions-check.sh "$scratch/release/bluebox" ;;
all)
	build release -c release
	sh scripts/linux/completions-check.sh "$scratch/release/bluebox"
	build tests --build-tests
	swiftpm test
	state_map
	;;
*)
	sed -n '2,/^$/s/^# \{0,1\}//p' "$0" >&2
	exit 2
	;;
esac
