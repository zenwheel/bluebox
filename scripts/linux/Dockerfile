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
