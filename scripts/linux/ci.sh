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
#
# swift test is stopped, and fails, after BLUEBOX_TEST_TIMEOUT (default 3h,
# as timeout(1) reads it), and inside it a test still running after
# BLUEBOX_TEST_HANG_MINUTES (default 20) ends the run with its name: a hung
# test fails the step instead of holding it for ever.  A build or test
# killed (SIGKILL, as the kernel's out-of-memory killer does, or a
# compiler's crash) is said to be so: fewer jobs want less memory.
#
# Under Rosetta (x86_64 emulated on an Arm Mac, BLUEBOX_LINUX_PLATFORM=
# linux/amd64) Swift's crash backtraces are off unless SWIFT_BACKTRACE is
# set: there a crashed process's other threads aren't stopped, and it can
# end while swift-backtrace still reads it, which then waits for ever with
# the run's output open, so swift test never ends.  A crash ends the run
# at once, by its signal.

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

# killed LOG: says so when LOG shows a process killed by a signal (the
# compiler or linker, the out-of-memory killer's SIGKILL most often), which
# SwiftPM may report as no more than "Build failed".
killed() {
	if grep -E -i -n 'signal (9|11)|killed|terminated by signal|SIGKILL|SIGSEGV|out of memory|Cannot allocate memory' "$1" >&2; then
		echo "ci.sh: a process was killed (the lines above); with SIGKILL (9) it is most often out of memory: fewer jobs (BLUEBOX_LINUX_JOBS) or more memory" >&2
	fi
	if command -v dmesg >/dev/null 2>&1 && dmesg 2>/dev/null | grep -i -E 'out of memory|oom-kill' | tail -3 | grep . >&2; then
		echo "ci.sh: the kernel's out-of-memory killer ran (the lines above)" >&2
	fi
	free -m 2>/dev/null >&2 || true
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
		if ! grep -q 'error: [^B]' "$log"; then
			echo "ci.sh: it printed no error of its own; again with one job, verbose, for the reason:" >&2
			if swiftpm build "$@" -j 1 -v >"$log.again" 2>&1; then
				echo "ci.sh: with one job it built: the jobs at once most likely ran out of memory (BLUEBOX_LINUX_JOBS)" >&2
			else
				grep -E -n -B2 -A10 'error:|signal|[Kk]illed' "$log.again" | tail -60 >&2
				killed "$log.again"
			fi
		fi
		killed "$log"
		exit 1
	fi
	if grep -n 'warning:' "$log" >"$logs/$name.warnings"; then
		echo "ci.sh: swift build $* printed warnings:" >&2
		cat "$logs/$name.warnings" >&2
		exit 1
	fi
}

# rosetta: true when this is x86_64 run by Rosetta (its own processor
# name in /proc/cpuinfo).
rosetta() {
	[ "$(uname -m)" = x86_64 ] && grep -q '^vendor_id.*VirtualApple' /proc/cpuinfo 2>/dev/null
}

# run_tests ARGS...: swift test ARGS, within BLUEBOX_TEST_TIMEOUT.
run_tests() {
	limit=${BLUEBOX_TEST_TIMEOUT:-3h}
	# No crash backtraces under Rosetta unless asked for (the heading says why).
	if [ -z "${SWIFT_BACKTRACE+set}" ] && rosetta; then
		SWIFT_BACKTRACE=enable=no
		export SWIFT_BACKTRACE
		echo "ci.sh: x86_64 under Rosetta: Swift's crash backtraces off (SWIFT_BACKTRACE=enable=no)" >&2
	fi
	status=0
	timeout -k 1m "$limit" swift test --scratch-path "$scratch" ${BLUEBOX_LINUX_JOBS:+-j "$BLUEBOX_LINUX_JOBS"} "$@" || status=$?
	case $status in
	0) ;;
	124 | 137)
		echo "ci.sh: swift test ran past $limit (BLUEBOX_TEST_TIMEOUT) and was stopped: a test hangs" >&2
		exit 1
		;;
	*)
		echo "ci.sh: swift test failed ($status)" >&2
		exit 1
		;;
	esac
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
test) run_tests "$@" ;;
state-map) state_map ;;
completions) sh scripts/linux/completions-check.sh "$scratch/release/bluebox" ;;
all)
	build release -c release
	sh scripts/linux/completions-check.sh "$scratch/release/bluebox"
	build tests --build-tests
	run_tests
	state_map
	;;
*)
	sed -n '2,/^$/s/^# \{0,1\}//p' "$0" >&2
	exit 2
	;;
esac
