#!/bin/sh
# Blue Box built, tested and run on Linux in a container (M12), headless.
#
#   sh scripts/linux/linux.sh image          build the image (scripts/linux/Dockerfile)
#   sh scripts/linux/linux.sh build          swift build -c release
#   sh scripts/linux/linux.sh build-tests    swift build --build-tests
#   sh scripts/linux/linux.sh test [ARGS]    swift test [ARGS], e.g. --filter MemoryTests
#   sh scripts/linux/linux.sh all            image, build, build-tests, test
#   sh scripts/linux/linux.sh cups-test      the printing tests, with a CUPS server inside
#   sh scripts/linux/linux.sh virgl-test     the GPU presenter's tests on Mesa's virgl driver,
#                                            as in a virtual machine (virgl-test.sh), after
#                                            build-tests
#   sh scripts/linux/linux.sh saver-test MODULES [PART...]  the screen saver on X11 with
#                                            xscreensaver, sway, mutter and kwin (saver-test.sh)
#   sh scripts/linux/linux.sh keys-test PROGRAM [wayland|x11] [BUSY_MS]
#                                            the keyboard against a slow desktop: a program
#                                            polling it, under mutter or Xvfb, GTK's main
#                                            thread kept busy (keys-test.sh; PROGRAM under
#                                            the scratch folder, /scratch/...)
#   sh scripts/linux/linux.sh shell          a shell in the container
#   sh scripts/linux/linux.sh run ARGS       .build/release/bluebox ARGS, no network
#   sh scripts/linux/linux.sh gui ARGS       the same on an X server in memory (Xvfb), where
#                                            `bluebox run` shows its GTK window (xrun.sh)
#   sh scripts/linux/linux.sh web-test [x11|wayland]  Get Software (bluebox web) against a
#                                            local web server (scripts/web-test.py), after
#                                            build: on Xvfb, or on GNOME's mutter without a
#                                            display (IMAGE-mutter, made once as keys-test's)
#   sh scripts/linux/linux.sh state-map [--check]  Linux's state map, from the debug build
#   sh scripts/linux/linux.sh ci [STEP...]   the CI's steps (scripts/linux/ci.sh: all, or
#                                            build, build-tests, test, state-map) in a clean
#                                            swift:6.4.2-noble, as GitHub runs them
#
# The repository is mounted read-only at /src; the build products are kept
# in a Docker volume (one per checkout, named from its path), never in the
# host's .build, so the macOS build is left as it is.
#
# For `run`, the corpus (BLUEBOX_CORPUS, default ~/VAM/corpus, if there) is
# mounted read-only at /corpus and BLUEBOX_LINUX_SCRATCH (default the
# current folder) read-write at /scratch, which is also the program's HOME
# (/scratch/home). The container has no network at all.
#
#   sh scripts/linux/linux.sh run run /scratch/Copy/Program --headless
#
# BLUEBOX_LINUX_JOBS (default 4) is how many compile jobs run at once;
# more want more memory than Docker Desktop's default 8 GB.
#
# BLUEBOX_TEST_TIMEOUT (default 3h) stops test, all and ci's swift test,
# failed; inside it a test still running after BLUEBOX_TEST_HANG_MINUTES
# (default 20) ends the run, naming the test.
#
# BLUEBOX_LINUX_PLATFORM (e.g. linux/amd64) runs `ci` for another processor,
# emulated, in a volume of its own, which `state-map` then reads: each
# processor has its own state map.  x86_64 under Rosetta tests with Swift's
# crash backtraces off (ci.sh says why); SWIFT_BACKTRACE, if set, is passed
# on instead.
#
#   BLUEBOX_LINUX_PLATFORM=linux/amd64 sh scripts/linux/linux.sh ci build-tests
#   BLUEBOX_LINUX_PLATFORM=linux/amd64 sh scripts/linux/linux.sh state-map
#
# Docker is found on the PATH, else in ~/.docker/bin (Docker Desktop);
# DOCKER names another one.
#
# BLUEBOX_LINUX_SOUND=1 runs test, run, gui and shell with a PipeWire server in
# the container (scripts/linux/pipewire.sh: a null sink and source), so
# the sound tests that want one run, and `run --sound host` plays to it.

set -eu

here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/../.." && pwd)
image=${BLUEBOX_LINUX_IMAGE:-bluebox-linux:6.4.2}
sum=$(printf '%s' "$repo" | cksum | cut -d ' ' -f 1)
platform=${BLUEBOX_LINUX_PLATFORM:-}
volume=${BLUEBOX_LINUX_VOLUME:-bluebox-linux-build-$sum${platform:+-${platform##*/}}}
corpus=${BLUEBOX_CORPUS:-$HOME/VAM/corpus}
scratch=${BLUEBOX_LINUX_SCRATCH:-$(pwd)}
jobs=${BLUEBOX_LINUX_JOBS:-4}
# The PipeWire wrapper (empty: none), in the repository mounted at /src.
pw=
[ "${BLUEBOX_LINUX_SOUND:-}" = 1 ] && pw=/src/scripts/linux/pipewire.sh

if [ -z "${DOCKER:-}" ]; then
	if command -v docker >/dev/null 2>&1; then
		DOCKER=docker
	elif [ -x "$HOME/.docker/bin/docker" ]; then
		# Its credential helper is beside it and must be on the PATH too.
		PATH=$HOME/.docker/bin:$PATH
		export PATH
		DOCKER=docker
	else
		echo "linux.sh: no docker on the PATH or in ~/.docker/bin" >&2
		exit 1
	fi
fi

# swift ARGS...: the Swift toolchain in the container, in the package.
# A few compile jobs at a time: the test target's Swift, compiled in many
# jobs at once, outgrows Docker Desktop's usual 8 GB and stops its VM.
swift_in() {
	"$DOCKER" run --rm -i \
		-v "$repo:/src:ro" -v "$volume:/build" -w /src \
		"$image" ${pw:+sh "$pw"} swift "$@" --scratch-path /build -j "$jobs"
}

# test_in ARGS...: swift test ARGS in the container, stopped (and failed)
# after BLUEBOX_TEST_TIMEOUT (default 3h); a test still running after
# BLUEBOX_TEST_HANG_MINUTES (default 20) ends the run with its name.
test_in() {
	status=0
	"$DOCKER" run --rm -i -e BLUEBOX_TEST_HANG_MINUTES \
		-v "$repo:/src:ro" -v "$volume:/build" -w /src \
		"$image" ${pw:+sh "$pw"} timeout -k 1m "${BLUEBOX_TEST_TIMEOUT:-3h}" \
		swift test "$@" --scratch-path /build -j "$jobs" || status=$?
	case $status in
	0) ;;
	124 | 137)
		echo "linux.sh: swift test ran past ${BLUEBOX_TEST_TIMEOUT:-3h} (BLUEBOX_TEST_TIMEOUT) and was stopped: a test hangs" >&2
		exit 1
		;;
	*) exit "$status" ;;
	esac
}

build_image() {
	"$DOCKER" build -t "$image" "$here"
}

# This image with GNOME's mutter put in (BLUEBOX_LINUX_MUTTER_IMAGE, default
# IMAGE-mutter), made once: its name in $mutter.
mutter_image() {
	mutter=${BLUEBOX_LINUX_MUTTER_IMAGE:-$image-mutter}
	if ! "$DOCKER" image inspect "$mutter" >/dev/null 2>&1; then
		printf 'FROM %s\nRUN apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends mutter && rm -rf /var/lib/apt/lists/*\n' "$image" |
			"$DOCKER" build -t "$mutter" -
	fi
}

cmd=${1:-all}
[ $# -gt 0 ] && shift

case $cmd in
image)
	build_image
	;;
build)
	swift_in build -c release "$@"
	;;
build-tests)
	swift_in build --build-tests "$@"
	;;
test)
	test_in "$@"
	;;
all)
	build_image
	swift_in build -c release
	swift_in build --build-tests
	test_in "$@"
	;;
ci)
	# The CI's steps (.github/workflows/linux.yml) as it runs them: Swift's
	# own image, deps.sh --ci's packages put in, then ci.sh's steps (all of
	# them, or those named), the build in the volume.
	# shellcheck disable=SC2016 # the script is the container's
	"$DOCKER" run --rm -i ${platform:+--platform "$platform"} \
		-v "$repo:/src:ro" -v "$volume:/build" -w /src \
		-e BLUEBOX_SCRATCH=/build -e BLUEBOX_LINUX_JOBS="$jobs" -e BLUEBOX_TEST_TIMEOUT -e BLUEBOX_TEST_HANG_MINUTES \
		-e SWIFT_BACKTRACE \
		swift:6.4.2-noble sh -c 'sh scripts/linux/deps.sh --ci >/tmp/deps.log 2>&1 || { cat /tmp/deps.log; exit 1; }
		[ $# -gt 0 ] || set -- all
		for step do sh scripts/linux/ci.sh "$step" || exit; done' ci "$@"
	;;
cups-test)
	# The printing tests with a CUPS server in the container whose one
	# queue writes a file, never a printer (cups-test.sh); no network.
	"$DOCKER" run --rm -i --network none \
		-v "$repo:/src:ro" -v "$volume:/build" -w /src \
		"$image" sh scripts/linux/cups-test.sh "$jobs" "$@"
	;;
virgl-test)
	# PresentTests and SmoothDragTests drawn through virgl: Mesa's virgl
	# driver against virglrenderer's vtest server on a GLES host (llvmpipe),
	# the path of a virtual machine's virtio-gpu (virgl-test.sh); no network.
	"$DOCKER" run --rm -i --network none \
		-v "$repo:/src:ro" -v "$volume:/build" -w /src \
		"$image" sh scripts/linux/virgl-test.sh "$jobs" "$@"
	;;
saver-test)
	# The screen saver on desktops without a display (saver-test.sh): X11
	# with xscreensaver, sway, and GNOME's mutter and KDE's kwin_wayland when
	# the image has them (BLUEBOX_SAVER_IMAGE: this image with them put in);
	# MODULES, a folder of After Dark modules under the scratch folder
	# (/scratch/...); no network.
	"$DOCKER" run --rm -i --network none \
		-v "$repo:/src:ro" -v "$volume:/build:ro" -v "$scratch:/scratch" -w /scratch \
		"${BLUEBOX_SAVER_IMAGE:-$image}" sh /src/scripts/linux/saver-test.sh "$@"
	;;
keys-test)
	# keys-test.sh in this image with GNOME's mutter put in (built once,
	# as IMAGE-mutter); results in the scratch folder's keys-*; no network.
	[ $# -ge 1 ] || { echo "usage: sh scripts/linux/linux.sh keys-test PROGRAM [wayland|x11] [BUSY_MS]" >&2; exit 2; }
	mutter_image
	mkdir -p "$scratch/home"
	"$DOCKER" run --rm -i --network none -e HOME=/scratch/home -e SETTLE -e MAX_MS -e BLUEBOX_RAW_KEYS \
		-v "$repo:/src:ro" -v "$volume:/build:ro" -v "$scratch:/scratch" -w /scratch \
		"$mutter" sh /src/scripts/linux/keys-test.sh "/scratch/keys-${2:-wayland}-${3:-0}" "$@"
	;;
web-test)
	# Get Software (bluebox web) end to end on Xvfb against a web server of
	# its own on 127.0.0.1 (scripts/web-test.py), after build; no network.
	# WebKit's web processes run without bubblewrap's sandbox, which has no
	# namespaces to make in a container.  With GNOME Keyring in the image
	# (deps.sh), its Secret Service on a session bus of the run's own keeps
	# a remembered sign-in for a second process (xrun.sh's BLUEBOX_X_KEYRING).
	# wayland: the same on mutter (xrun.sh's BLUEBOX_GUI=mutter), keys typed
	# through its RemoteDesktop; results in the scratch folder's web-test-wayland.
	case ${1:-x11} in
	x11) web_image=$image gui=x11 out=/scratch/web-test ;;
	wayland)
		mutter_image
		web_image=$mutter gui=mutter out=/scratch/web-test-wayland
		;;
	*) echo "usage: sh scripts/linux/linux.sh web-test [x11|wayland]" >&2; exit 2 ;;
	esac
	"$DOCKER" run --rm -i --network none -e WEBKIT_DISABLE_SANDBOX_THIS_IS_DANGEROUS=1 -e BLUEBOX_X_KEYRING=1 \
		-e BLUEBOX_GUI="$gui" -v "$repo:/src:ro" -v "$volume:/build:ro" -v "$scratch:/scratch" -w /scratch \
		"$web_image" sh /src/scripts/linux/xrun.sh python3 -I /src/scripts/web-test.py /build/release/bluebox "$out"
	;;
shell)
	"$DOCKER" run --rm -it \
		-v "$repo:/src:ro" -v "$volume:/build" -w /src \
		"$image" ${pw:+sh "$pw"} bash
	;;
run)
	set -- --network none -e HOME=/scratch/home \
		-v "$repo:/src:ro" -v "$volume:/build:ro" -v "$scratch:/scratch" -w /scratch \
		"$image" ${pw:+sh "$pw"} /build/release/bluebox "$@"
	mkdir -p "$scratch/home"
	if [ -d "$corpus" ]; then
		"$DOCKER" run --rm -i -v "$corpus:/corpus:ro" "$@"
	else
		"$DOCKER" run --rm -i "$@"
	fi
	;;
gui)
	# The GTK host without a display: Xvfb in the container (xrun.sh).
	# BLUEBOX_GTK_SNAP*, BLUEBOX_GTK_QUIT_AFTER and BLUEBOX_GTK_ZOOM (HostGTK.swift),
	# BLUEBOX_SHELL_DRIVE (bluebox shell's steps, ShellGTK.swift) and
	# BLUEBOX_X_SHOT*, _DRIVE, _DBUS and _PORTAL (xrun.sh) are passed in.
	set -- --network none -e HOME=/scratch/home \
		-e BLUEBOX_GTK_SNAP -e BLUEBOX_GTK_SNAP_AFTER -e BLUEBOX_GTK_QUIT_AFTER -e BLUEBOX_GTK_ZOOM \
		-e BLUEBOX_X_SHOT -e BLUEBOX_X_SHOT_AFTER -e BLUEBOX_X_DRIVE -e BLUEBOX_GUI -e BLUEBOX_DEBUG_HOST -e GSK_RENDERER \
		-e BLUEBOX_SHELL_DRIVE -e BLUEBOX_X_DBUS -e BLUEBOX_X_PORTAL -e GDK_DEBUG -e BLUEBOX_BROWSER_DRIVE -e BLUEBOX_BROWSER_MODE \
		-v "$repo:/src:ro" -v "$volume:/build:ro" -v "$scratch:/scratch" -w /scratch \
		"$image" ${pw:+sh "$pw"} sh /src/scripts/linux/xrun.sh /build/release/bluebox "$@"
	mkdir -p "$scratch/home"
	if [ -d "$corpus" ]; then
		"$DOCKER" run --rm -i -v "$corpus:/corpus:ro" "$@"
	else
		"$DOCKER" run --rm -i "$@"
	fi
	;;
state-map)
	# Hibernation: the C targets' ELF objects of the debug build
	# (after build-tests or test), copied out of the volume, read on this
	# host by scripts/state-map.py, which makes (or with --check checks)
	# Sources/Toolbox/statemap_linux_<processor>_gen.c from them.  It wants python3,
	# dwarfdump and objdump on this host (Xcode's, or LLVM's).
	out=${TMPDIR:-/tmp}/bluebox-linux-statemap
	rm -rf "$out"
	mkdir -p "$out"
	"$DOCKER" run --rm -v "$volume:/build:ro" "$image" sh -c \
		'cd /build/out/Intermediates.noindex/bluebox.build/Debug-linux-* &&
		tar cf - CCore-t.build/Objects-normal CPU68K-t.build/Objects-normal CPUPPC-t.build/Objects-normal ForkStore-t.build/Objects-normal Toolbox-t.build/Objects-normal' |
		tar xf - -C "$out"
	python3 -I "$repo/scripts/state-map.py" "$@" "$out"
	;;
*)
	echo "usage: sh scripts/linux/linux.sh [image|build|build-tests|test [ARGS]|all|cups-test [ARGS]|virgl-test|saver-test MODULES [PART...]|keys-test PROGRAM [wayland|x11] [BUSY_MS]|web-test [x11|wayland]|shell|run ARGS|gui ARGS|state-map [--check]|ci [STEP...]]" >&2
	exit 2
	;;
esac
