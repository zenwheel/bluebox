#!/bin/sh
# The Ubuntu packages Blue Box builds, tests and runs with on Linux, in one
# list: scripts/linux/Dockerfile's image installs them with this script, and
# so does the CI (.github/workflows/linux.yml) in swift:6.4.2-noble.  Run as
# root in an Ubuntu 24.04 image that has Swift (swift:6.4.2-noble).
#
#   sh scripts/linux/deps.sh          everything below but the CI's own
#   sh scripts/linux/deps.sh --ci     everything, and what the CI's checks
#                                     want: python3 and LLVM's dwarfdump for
#                                     scripts/state-map.py, desktop-file-utils
#                                     and shared-mime-info for `bluebox install`
#
# (The packages' own builds take theirs from packaging/debian/control and
# packaging/arch/PKGBUILD.)

set -eu

# The core's libraries, and Mesa (EGL, OpenGL and its llvmpipe software
# renderer) for the 3D renderer (r3d_gl.c), which draws offscreen without a
# display, and virglrenderer's vtest server, which Mesa's virgl driver
# (virpipe) draws through as on a virtual machine's virtio-gpu, for the GPU
# presenter's tests there (scripts/linux/virgl-test.sh); libjpeg-turbo and libpng for the host's still images: QuickTime's
# JPEG, PNG and JPEG translated and exported, screen saver backdrops
# (hostjpeg.c, hostimage_linux.c).
core='
	libegl-dev
	libegl-mesa0
	libgl1-mesa-dri
	virgl-server
	libicu-dev
	libjpeg-turbo8-dev
	libopengl-dev
	libpng-dev
	libsqlite3-dev
	zlib1g-dev
'

# The GTK host (HostGTK): GTK 4, and for trying it without a display, an X
# server in memory (Xvfb) with a window manager (openbox), a Wayland
# compositor without a display (weston's headless backend), xdotool to
# drive them and xwd and ImageMagick for screenshots of them; gdbus, to
# read the shell's tray icon on the session bus; librsvg's image loader,
# which draws the icon theme's SVG icons (the browser's toolbar and
# sidebar), as a desktop has it.  The screen saver (ScreenSaverDaemon.swift,
# idlewatch.c, x11hack.c): Xlib and its MIT-SCREEN-SAVER extension
# (libXss) for X sessions' idle time and the xscreensaver hack's drawing,
# libwayland-client for Wayland's ext-idle-notify-v1; xscreensaver and sway
# (a wlroots compositor with a headless backend, which has
# ext-idle-notify-v1) to try them, with xwininfo (x11-utils) to find a
# window to draw in (scripts/linux/saver-test.sh).  The desktop portal
# (xdg-desktop-portal, with GTK's backend) for GtkFileDialog's file chooser
# portal, which the file dialogs use where a desktop has one (xrun.sh's
# BLUEBOX_X_PORTAL).  WebKitGTK 6.0 (GTK 4's) for Get Software's web
# window (gtkweb.c), linked like GTK itself, and GNOME Keyring, a Secret
# Service for its remembered sign-ins in the tests (xrun.sh's
# BLUEBOX_X_KEYRING).
gtk='
	libgtk-4-dev
	libwebkitgtk-6.0-dev
	libx11-dev
	libxss-dev
	libxi-dev
	libwayland-dev
	xscreensaver
	sway
	x11-utils
	librsvg2-common
	xvfb
	xauth
	x11-apps
	xdotool
	openbox
	imagemagick
	weston
	libglib2.0-bin
	xdg-desktop-portal
	xdg-desktop-portal-gtk
	gnome-keyring
'

# Sound (linuxsnd): PipeWire's headers for the host sound wrapper
# (Sources/HostSound, which loads libpipewire when it runs), and a PipeWire
# daemon, its session manager and pw-cat, so BLUEBOX_LINUX_SOUND=1 runs with
# a sound server whose default sink plays to nowhere.
sound='
	libpipewire-0.3-dev
	pipewire
	pipewire-bin
	wireplumber
	dbus-daemon
'

# Speech (linuxspeech): speech-dispatcher, which the Speech Manager's
# speechd backend opens at run time (libspeechd, LGPL, through dlopen;
# nothing links it), with eSpeak NG as its synthesizer.  There is no sound
# card: speech-dispatcher plays to ALSA's null device (below), so the tests
# hear its index marks and ends and nothing else.
speech='
	speech-dispatcher
	speech-dispatcher-espeak-ng
	espeak-ng
'

# Printing (linuxprint): cairo draws the pages into PDF, fontconfig finds
# the URW clones of the LaserWriter's 35 fonts (Helvetica is Nimbus Sans),
# libcups sends jobs to the host's printers.  The tests also want a CUPS
# server (a queue that writes a file, never a printer) and poppler's
# pdftotext and pdfinfo, to read the PDFs back; pdftoppm draws a PDF's
# raster pages for `bluebox airprint print`.  Avahi's Bonjour compatibility
# library is the AirPrint device's Bonjour (AirPrint.swift opens it at run
# time; with no Avahi daemon, as in a container, it finds nothing).
print='
	libcairo2-dev
	libcups2-dev
	fontconfig
	fonts-urw-base35
	cups
	poppler-utils
	libavahi-compat-libdnssd1
'

# Music and MIDI (linuxmidi): FluidSynth, which HostSound opens at run time
# (libfluidsynth, LGPL, through dlopen) as the General MIDI synthesizer of
# QuickTime's music and the MIDI Manager, with the General MIDI SoundFont it
# looks for (FluidR3_GM.sf2 in /usr/share/sounds/sf2); and ALSA's sequencer
# library for the MIDI Manager's host ports (libasound, also opened at run
# time; a container has no /dev/snd/seq, so no ports).
music='
	libfluidsynth-dev
	fluid-soundfont-gm
	libasound2-dev
'

# Archives: unar unpacks StuffIt, Compact Pro and BinHex for bluebox import
# (Ingest.swift; ShellTests' ArchiveImport, skipped without it).
archives='
	unar
'

# The host video and sound decoders (hostvideo_gst.c): GStreamer 1.0's
# headers and libraries to build (gstreamer-1.0, gstreamer-app-1.0 and
# gstreamer-video-1.0 from the -dev packages), and the decoding plugins to
# run with -- the base set (appsrc, appsink, decodebin, videoconvert,
# audioconvert, jpegdec), good and bad (parsers), and libav's avdec_*, which
# decode H.264, MPEG-4, H.263, MP3 and AAC, the codecs QuickTime leans on
# that Blue Box has none of its own for.  Which codecs are claimed at run
# time follows which of these decoders are installed (hostvideo_supported).
video='
	libgstreamer1.0-dev
	libgstreamer-plugins-base1.0-dev
	gstreamer1.0-plugins-base
	gstreamer1.0-plugins-good
	gstreamer1.0-plugins-bad
	gstreamer1.0-libav
'

# The CI's checks: scripts/state-map.py (python3, and dwarfdump from LLVM,
# put on the PATH by that name below; the toolchain's own LLVM has no
# dwarfdump), checking what `bluebox install` writes, and the shells that
# load `bluebox completions` (completions-check.sh).
ci='
	python3
	llvm-18
	desktop-file-utils
	shared-mime-info
	bash-completion
	zsh
	fish
'

all="$core $gtk $sound $speech $print $music $archives $video"
case ${1:-} in
--ci) all="$all $ci" ;;
'') ;;
*)
	echo "usage: sh scripts/linux/deps.sh [--ci]" >&2
	exit 2
	;;
esac

apt-get update
# shellcheck disable=SC2086 # the lists are words
DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends $all
rm -rf /var/lib/apt/lists/*

conf=/etc/speech-dispatcher/speechd.conf
if [ -f "$conf" ] && ! grep -q '^AudioALSADevice "null"' "$conf"; then
	printf '%s\n' 'AudioOutputMethod "alsa"' 'AudioALSADevice "null"' >>"$conf"
fi
if [ "${1:-}" = --ci ] && ! command -v dwarfdump >/dev/null 2>&1; then
	ln -s /usr/lib/llvm-18/bin/llvm-dwarfdump /usr/local/bin/dwarfdump
fi
