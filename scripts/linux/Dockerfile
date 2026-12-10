# Blue Box on Linux, headless: the image scripts/linux/linux.sh builds and
# runs the package in. Swift's official image, pinned to the release the
# macOS build uses, with the libraries the core links, and Mesa (EGL,
# OpenGL and its llvmpipe software renderer) for the 3D renderer
# (r3d_gl.c), which draws offscreen without a display; libjpeg-turbo for
# QuickTime's JPEG (hostjpeg.c).
FROM swift:6.4.2-noble

RUN apt-get update \
	&& DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
		libegl-dev \
		libegl-mesa0 \
		libgl1-mesa-dri \
		libicu-dev \
		libjpeg-turbo8-dev \
		libopengl-dev \
		libsqlite3-dev \
		zlib1g-dev \
	&& rm -rf /var/lib/apt/lists/*

# The GTK host (HostGTK): GTK 4, and for trying it without a display, an
# X server in memory (Xvfb) with a window manager (openbox), a Wayland
# compositor without a display (weston's headless backend), xdotool to
# drive them and xwd and ImageMagick for screenshots of them.
RUN apt-get update \
	&& DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
		libgtk-4-dev \
		xvfb \
		xauth \
		x11-apps \
		xdotool \
		openbox \
		imagemagick \
		weston \
	&& rm -rf /var/lib/apt/lists/*

# Sound (linuxsnd): PipeWire's headers for the host sound wrapper
# (Sources/HostSound, which loads libpipewire when it runs), and a PipeWire
# daemon, its session manager and pw-cat, so BLUEBOX_LINUX_SOUND=1 runs
# with a sound server whose default sink plays to nowhere.
RUN apt-get update \
	&& DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
		libpipewire-0.3-dev \
		pipewire \
		pipewire-bin \
		wireplumber \
		dbus-daemon \
	&& rm -rf /var/lib/apt/lists/*

# Speech (linuxspeech): speech-dispatcher, which the Speech Manager's
# speechd backend opens at run time (libspeechd, LGPL, through dlopen;
# nothing links it), with eSpeak NG as its synthesizer.  The container has
# no sound card: speech-dispatcher plays to ALSA's null device, so the
# tests hear its index marks and ends and nothing else.
RUN apt-get update \
	&& DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
		speech-dispatcher \
		speech-dispatcher-espeak-ng \
		espeak-ng \
	&& rm -rf /var/lib/apt/lists/* \
	&& printf '%s\n' 'AudioOutputMethod "alsa"' 'AudioALSADevice "null"' \
		>>/etc/speech-dispatcher/speechd.conf

# Printing (linuxprint): cairo draws the pages into PDF, fontconfig finds
# the URW clones of the LaserWriter's 35 fonts (Helvetica is Nimbus Sans),
# libcups sends jobs to the host's printers. The tests also want a CUPS
# server (a queue that writes a file, never a printer) and poppler's
# pdftotext and pdfinfo, to read the PDFs back.
RUN apt-get update \
	&& DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
		libcairo2-dev \
		libcups2-dev \
		fontconfig \
		fonts-urw-base35 \
		cups \
		poppler-utils \
	&& rm -rf /var/lib/apt/lists/*

# Music and MIDI (linuxmidi): FluidSynth, which HostSound opens at run time
# (libfluidsynth, LGPL, through dlopen) as the General MIDI synthesizer of
# QuickTime's music and the MIDI Manager, with the General MIDI SoundFont
# it looks for (FluidR3_GM.sf2 in /usr/share/sounds/sf2); and ALSA's
# sequencer library for the MIDI Manager's host ports (libasound, also
# opened at run time; the container has no /dev/snd/seq, so no ports).
RUN apt-get update \
	&& DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
		libfluidsynth-dev \
		fluid-soundfont-gm \
		libasound2-dev \
	&& rm -rf /var/lib/apt/lists/*
