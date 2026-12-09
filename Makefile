# Shortcuts for the Swift package commands in the README.
#   make        build bluebox (release) and build/Blue Box.app
#   make test   run the tests
#   make clean  remove the build products and build/Blue Box.app
#   make release VERSION=1.2
#               build, sign and zip a release (scripts/release.sh); with
#               NOTARY_PROFILE set in the environment, also notarize it,
#               update releases/appcast.xml and tag the commit v1.2 (not
#               pushed), the version the Linux packages then take
#   make packages
#               build the Linux packages in Docker (scripts/linux/package.sh):
#               the Arch .pkg.tar.zst and .debs for SUITES (default noble
#               trixie), for ARCH (amd64 or arm64; default Docker's own, and
#               amd64 on an Apple silicon Mac runs emulated), and the apt
#               repository of the .debs, in build/packages; the repository is
#               signed with BLUEBOX_APT_KEY (an armoured secret key file) when
#               it is set in the environment, unsigned otherwise

.PHONY: all test clean release packages

SUITES = noble trixie

all:
	sh scripts/make-app.sh

test:
	swift test

clean:
	swift package clean
	rm -rf build

release:
	@if [ -z "$(VERSION)" ]; then \
		echo "usage: make release VERSION=<version>   (notarizes when NOTARY_PROFILE is set)" >&2; \
		exit 2; \
	fi
	sh scripts/release.sh "$(VERSION)"

packages:
	sh scripts/linux/package.sh tarball
	BLUEBOX_PKG_ARCH="$(ARCH)" sh scripts/linux/package.sh arch
	BLUEBOX_PKG_ARCH="$(ARCH)" sh scripts/linux/package.sh deb $(SUITES)
	sh scripts/linux/package.sh repo $(SUITES)
