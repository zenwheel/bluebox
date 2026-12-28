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
#               resolute stonking trixie), for both arm64 and amd64 (ARCH=arm64
#               or ARCH=amd64 for one; the one that isn't Docker's own runs
#               emulated, several times slower), and the apt repository of
#               the .debs, in build/packages; the repository is
#               signed with BLUEBOX_APT_KEY (an armoured secret key file) when
#               it is set in the environment, unsigned otherwise.  The Arch
#               package and each .deb are built PARALLEL at a time (default
#               3, about 3.5 GB of Docker's memory; each compiles 4 files at
#               once, BLUEBOX_LINUX_JOBS), each into its own log in
#               build/packages/logs
#   make probe  build the classic-Mac oracle probe apps with Retro68
#               (Tests/Probes/{,PPC/}build.sh): BBProbe.bin (68k) for the
#               SE/30, and PPCBBProbe.bin and PPCTextColor.bin (PowerPC) for
#               the PowerBook G4, the 603e and SheepShaver.  RETRO68 is the
#               Retro68 build dir (default ../classic-oracle/Retro68-build).
#               The .bin files (MacBinary) land in .cache/{probes,ppc-probes};
#               copy them to the machines and run them (Oracle/README.md)
#   make publish-packages [SITE=folder]
#               copy what make packages built (the source tarball, apt/ and
#               arch/) into the site's folder for www.zenwheel.com/software/
#               bluebox (default ~/Developer/zenwheel-site/static/software/
#               bluebox); then deploy the site.  The repository must be signed.

.PHONY: all test clean release packages publish-packages probe

SUITES = noble resolute stonking trixie
ARCH = arm64 amd64
PARALLEL = 3
PKGOUT = $(if $(BLUEBOX_PKG_OUT),$(BLUEBOX_PKG_OUT),build/packages)
# One build each, both architectures side by side for each suite so the
# emulated one starts early: pkg-arch-ARCH, pkg-deb-SUITE-ARCH.
PKGBUILDS = $(foreach a,$(ARCH),pkg-arch-$(a)) \
	$(foreach s,$(SUITES),$(foreach a,$(ARCH),pkg-deb-$(s)-$(a)))
SITE = $(HOME)/Developer/zenwheel-site/static/software/bluebox

all:
	sh scripts/make-app.sh

probe:
	sh Tests/Probes/build.sh BBProbe_APPL
	sh Tests/Probes/PPC/build.sh PPCBBProbe_APPL PPCTextColor_APPL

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
	mkdir -p "$(PKGOUT)/logs"
	$(MAKE) -j$(PARALLEL) $(PKGBUILDS)
	sh scripts/linux/package.sh repo $(SUITES)

# pkgbuild NAME COMMAND: COMMAND's output in NAME's log; the log's end if
# it fails.
pkgbuild = log="$(PKGOUT)/logs/$(1).log"; \
	echo "packages: $(1) (log $$log)"; \
	start=$$(date +%s); \
	if $(2) >"$$log" 2>&1; then \
		echo "packages: $(1) done in $$(($$(date +%s) - start)) s"; \
	else \
		tail -20 "$$log"; echo "packages: $(1) FAILED, see $$log"; exit 1; \
	fi

pkg-arch-%:
	@$(call pkgbuild,arch-$*,BLUEBOX_PKG_ARCH=$* sh scripts/linux/package.sh arch)

pkg-deb-%:
	@$(call pkgbuild,deb-$*,BLUEBOX_PKG_ARCH=$(word 2,$(subst -, ,$*)) sh scripts/linux/package.sh deb $(word 1,$(subst -, ,$*)))

publish-packages:
	sh scripts/linux/package.sh publish "$(SITE)"
