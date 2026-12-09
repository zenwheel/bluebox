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
#               trixie), for both arm64 and amd64 (ARCH=arm64 or ARCH=amd64
#               for one; the one that isn't Docker's own runs emulated, several
#               times slower), and the apt repository of the .debs, in
#               build/packages; the repository is
#               signed with BLUEBOX_APT_KEY (an armoured secret key file) when
#               it is set in the environment, unsigned otherwise
#   make publish-packages [SITE=folder]
#               copy what make packages built (the source tarball, apt/ and
#               arch/) into the site's folder for www.zenwheel.com/software/
#               bluebox (default ~/Developer/zenwheel-site/static/software/
#               bluebox); then deploy the site.  The repository must be signed.

.PHONY: all test clean release packages publish-packages

SUITES = noble trixie
ARCH = arm64 amd64
SITE = $(HOME)/Developer/zenwheel-site/static/software/bluebox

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
	for a in $(ARCH); do \
		BLUEBOX_PKG_ARCH=$$a sh scripts/linux/package.sh arch && \
		BLUEBOX_PKG_ARCH=$$a sh scripts/linux/package.sh deb $(SUITES) || exit 1; \
	done
	sh scripts/linux/package.sh repo $(SUITES)

publish-packages:
	sh scripts/linux/package.sh publish "$(SITE)"
