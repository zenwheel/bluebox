# Blue Box on Linux, headless: the image scripts/linux/linux.sh builds and
# runs the package in. Swift's official image, pinned to the release the
# macOS build uses, with the libraries the core links.
FROM swift:6.4.2-noble

RUN apt-get update \
	&& DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
		libicu-dev \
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
