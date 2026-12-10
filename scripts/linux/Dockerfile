# Blue Box on Linux, headless: the image scripts/linux/linux.sh builds and
# runs the package in.  Swift's official image, pinned to the release the
# macOS build uses, with the packages scripts/linux/deps.sh lists (the one
# list, which the CI installs too): the core's libraries and Mesa, GTK 4
# with X and Wayland servers to try it without a display, PipeWire,
# speech-dispatcher, cairo and CUPS.
FROM swift:6.4.2-noble

COPY deps.sh /tmp/deps.sh
RUN sh /tmp/deps.sh && rm /tmp/deps.sh
