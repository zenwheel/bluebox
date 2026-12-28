#!/bin/sh
# Blue Box's Linux packages, built and tried in containers (Docker): an Arch
# package (.pkg.tar.zst, from packaging/arch/PKGBUILD with makepkg, as an
# AUR user would build it), Debian/Ubuntu packages (.deb, from
# packaging/debian with dpkg-buildpackage) and a static apt repository of
# them.  What a package installs is packaging/linux/install.sh's.
#
#   sh scripts/linux/package.sh tarball          the source tarball, from the working tree
#   sh scripts/linux/package.sh arch             the Arch package (and the AUR's PKGBUILD and .SRCINFO)
#   sh scripts/linux/package.sh deb [SUITE...]   .debs for the suites (default: noble)
#   sh scripts/linux/package.sh repo [SUITE...]  the apt repository of the .debs built
#   sh scripts/linux/package.sh test-arch        install, run, remove in a clean Arch container
#   sh scripts/linux/package.sh test-deb [SUITE...]  the same from the repository, clean Debian/Ubuntu
#   sh scripts/linux/package.sh all [SUITE...]   tarball, arch, deb, repo and both tests
#   sh scripts/linux/package.sh publish DIR      copy what is built into a web folder (below)
#
# Suites: noble (Ubuntu 24.04), resolute (Ubuntu 26.04), stonking (Ubuntu
# 26.10) and trixie (Debian 13), each built with swift:6.4.2-SUITE
# (stonking, which has none, on ubuntu:26.10 with swift.org's 26.04
# toolchain); a .deb is for the suite it was built on (its ICU and GTK
# versions), so each carries its suite in its version (…-1~noble).
#
# Versions come from `git describe`: v0.2-638-gdabe1f03 is 0.2.r638.gdabe1f03
# for Arch and 0.2+git638.gdabe1f03 for Debian; a tag alone, its number.  The
# source tarball is the working tree as git sees it (uncommitted changes to
# tracked files included, with a warning; untracked files left out).
#
# Environment:
#   BLUEBOX_PKG_OUT     the output folder (default build/packages):
#                         src/bluebox-VERSION.tar.gz
#                         aur/bluebox/PKGBUILD, .SRCINFO   what would go to the AUR
#                         arch/ARCH/bluebox-VERSION-1-ARCH.pkg.tar.zst (and .sig,
#                           and arch/bluebox-archive-keyring.gpg, when signed)
#                         deb/SUITE/bluebox_VERSION-1~SUITE_ARCH.deb
#                         apt/  pool/, dists/SUITE/..., the keyring, bluebox-SUITE.sources
#                         test/  what the tests saw (logs, screenshots)
#   BLUEBOX_PKG_ARCH    amd64 or arm64 (default the Docker machine's): the
#                       platform built for; amd64 on an arm64 Mac runs emulated
#   BLUEBOX_PKG_PREFIX  the images' and volumes' name prefix (default bluebox-pkg)
#   BLUEBOX_LINUX_JOBS  compile jobs at once (default 4; see linux.sh)
#   BLUEBOX_APT_KEY     an armoured secret key file to sign the repository
#                       with (InRelease, Release.gpg) and the Arch packages
#                       (a detached .pkg.tar.zst.sig beside each, so pacman -U
#                       of a URL can verify it); its public half is written as
#                       apt/bluebox-archive-keyring.gpg and arch/bluebox-archive-keyring.gpg
#   BLUEBOX_APT_URL     where the repository is served, for its sources files
#                       (default https://www.zenwheel.com/software/bluebox/apt)
#   BLUEBOX_APT_TEST_KEY=1  sign with a throwaway key made in the container
#                       instead, for trying the signed repository; never publish it
#                       (neither set: the repository is unsigned, [trusted=yes])
#   BLUEBOX_CORPUS      read-only at /corpus in the tests (default ~/VAM/corpus)
#   BLUEBOX_PKG_PROGRAM a classic program (a folder or file under the corpus or
#                       BLUEBOX_PKG_PROGRAMS) the tests run headless and in a window
#   BLUEBOX_PKG_PROGRAMS a folder mounted read-only at /programs in the tests
#
# publish DIR copies into DIR, the folder served as the PKGBUILD's url and
# BLUEBOX_APT_URL's parent (the site's static/software/bluebox): the source
# tarball, which the PKGBUILD downloads; apt/ (pool/ added to, dists/ and
# the sources files replaced); and arch/, the Arch packages with their .sig
# signatures and keyring.  It refuses an unsigned apt repository, or an Arch
# package with no .sig beside it, unless BLUEBOX_PUBLISH_UNSIGNED=1.
#
# Building fetches what it needs (images, packages, Swift, SwiftPM's
# dependencies); the tests' checks run with no network.  Nothing is uploaded.

set -eu

here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/../.." && pwd)
out=${BLUEBOX_PKG_OUT:-$repo/build/packages}
prefix=${BLUEBOX_PKG_PREFIX:-bluebox-pkg}
jobs=${BLUEBOX_LINUX_JOBS:-4}
corpus=${BLUEBOX_CORPUS:-$HOME/VAM/corpus}
apturl=${BLUEBOX_APT_URL:-https://www.zenwheel.com/software/bluebox/apt}

# Swift for the Arch image: swift.org's Ubuntu 24.04 tarball of the release
# the other builds use.
swift=6.4.2
swiftdl=https://download.swift.org/swift-$swift-release

find_docker() {
	if [ -n "${DOCKER:-}" ]; then
		return
	fi
	if command -v docker >/dev/null 2>&1; then
		DOCKER=docker
	elif [ -x "$HOME/.docker/bin/docker" ]; then
		# Its credential helper is beside it and must be on the PATH too.
		PATH=$HOME/.docker/bin:$PATH
		export PATH
		DOCKER=docker
	else
		echo "package.sh: no docker on the PATH or in ~/.docker/bin" >&2
		exit 1
	fi
}

# swift_tarball UBUNTU SUFFIX: swift.org's toolchain for that Ubuntu
# release (24.04), SUFFIX -aarch64 for arm64 and empty for amd64.
swift_tarball() {
	v=$(echo "$1" | tr -d .)
	echo "$swiftdl/ubuntu$v$2/swift-$swift-RELEASE/swift-$swift-RELEASE-ubuntu$1$2.tar.gz"
}

# The platform: Debian's name (amd64, arm64), Arch's (x86_64, aarch64),
# the Arch image's base, pinned (see packaging/docker/Dockerfile.arch), and
# Swift's tarball for it.
platform() {
	debarch=${BLUEBOX_PKG_ARCH:-}
	if [ -z "$debarch" ]; then
		case $("$DOCKER" info --format '{{.Architecture}}') in
		aarch64 | arm64) debarch=arm64 ;;
		*) debarch=amd64 ;;
		esac
	fi
	case $debarch in
	arm64)
		pkgarch=aarch64
		archbase=menci/archlinuxarm@sha256:c5a017e07f04c489909addc8e9c4cf931dd854102c61c1fb28f3204f9a145e08
		swifturl=$(swift_tarball 24.04 -aarch64)
		;;
	amd64)
		pkgarch=x86_64
		archbase=archlinux@sha256:0324bd70c1c4b19f8fbaf4e3e288445ca85fda2b511567e8696e6c395e6c6917
		swifturl=$(swift_tarball 24.04 '')
		;;
	*)
		echo "package.sh: BLUEBOX_PKG_ARCH is amd64 or arm64" >&2
		exit 2
		;;
	esac
	dockerplatform=linux/$debarch
}

# The versions, from git describe.
versions() {
	desc=$(git -C "$repo" describe --tags --always --match 'v[0-9]*' 2>/dev/null || echo 0)
	desc=${desc#v}
	case $desc in
	*-*-g*)
		base=${desc%%-*}
		rest=${desc#*-}
		count=${rest%%-*}
		hash=${rest#*-}
		archver=$base.r$count.$hash
		debver=$base+git$count.$hash
		;;
	*-*)
		echo "package.sh: cannot read the version from '$desc'" >&2
		exit 1
		;;
	[0-9]*)
		archver=$desc
		debver=$desc
		;;
	*)
		# No tag: a count and the commit.
		archver=0.r$(git -C "$repo" rev-list --count HEAD).g$desc
		debver=0+git$(git -C "$repo" rev-list --count HEAD).g$desc
		;;
	esac
	tarball=$out/src/bluebox-$archver.tar.gz
}

make_source() {
	versions
	mkdir -p "$out/src"
	# The working tree's tracked files: a commit of them that no branch or
	# stash names (git stash create leaves the stash list alone).
	tree=$(git -C "$repo" stash create 2>/dev/null || true)
	if [ -n "$tree" ]; then
		echo "package.sh: note: the working tree has uncommitted changes; they are in the tarball" >&2
	else
		tree=HEAD
	fi
	git -C "$repo" archive --format=tar.gz --prefix="bluebox-$archver/" -o "$tarball" "$tree"
	echo "$tarball"
}

need_source() {
	versions
	if [ ! -f "$tarball" ]; then
		make_source >/dev/null
	fi
}

# The image ($1 tag, $2 Dockerfile, more: build arguments), for the platform.
image() {
	tag=$1
	file=$2
	shift 2
	"$DOCKER" build --platform "$dockerplatform" -t "$tag" -f "$repo/packaging/docker/$file" "$@" "$repo/packaging"
}

# A container of the image $1 on the platform, the repository read-only at
# /src and the output folder at /out, running packaging/docker/inside.sh
# with the rest of the arguments; docker run's options before them in
# $runopts.
inside() {
	img=$1
	shift
	# shellcheck disable=SC2086 # runopts are words
	"$DOCKER" run --rm --platform "$dockerplatform" -v "$repo:/src:ro" -v "$out:/out" ${runopts:-} \
		"$img" sh /src/packaging/docker/inside.sh "$@"
}

build_arch() {
	platform
	need_source
	img=$prefix-arch-$pkgarch
	image "$img" Dockerfile.arch --build-arg "BASE=$archbase" --build-arg "SWIFT_URL=$swifturl"
	# The AUR's files: the PKGBUILD with this version and the tarball's sum
	# (and .SRCINFO, made from it in the container).
	mkdir -p "$out/aur/bluebox" "$out/arch/$pkgarch"
	# makepkg will not run as root, so inside.sh builds as the image's
	# unprivileged `builder`, whose uid need not be the host uid that owns
	# /out (on a CI runner it is not): let it write the package, the
	# .SRCINFO and (when signing) the keyring back here.
	chmod 0777 "$out/aur/bluebox" "$out/arch" "$out/arch/$pkgarch"
	sum=$(shasum -a 256 "$tarball" 2>/dev/null || sha256sum "$tarball")
	sum=${sum%% *}
	# (written aside and renamed: the other architecture's build may be
	# reading it at the same time, under make -j)
	sed -e "s/^pkgver=.*/pkgver=$archver/" -e "s/^sha256sums=.*/sha256sums=('$sum')/" \
		"$repo/packaging/arch/PKGBUILD" >"$out/aur/bluebox/PKGBUILD.$pkgarch"
	mv "$out/aur/bluebox/PKGBUILD.$pkgarch" "$out/aur/bluebox/PKGBUILD"
	rm -f "$out/arch/$pkgarch"/*.pkg.tar.zst "$out/arch/$pkgarch"/*.pkg.tar.zst.sig
	runopts="-e BLUEBOX_JOBS=$jobs"
	# Sign the packages with the apt repository's key, if given, so
	# `pacman -U URL` can verify them: inside.sh writes URL.sig beside each
	# and exports the public key as arch/bluebox-archive-keyring.gpg.
	if [ -n "${BLUEBOX_APT_KEY:-}" ]; then
		key=$(cd "$(dirname "$BLUEBOX_APT_KEY")" && pwd)/$(basename "$BLUEBOX_APT_KEY")
		runopts="$runopts -v $key:/key.asc:ro"
	fi
	start=$(date +%s)
	inside "$img" arch-build "$archver" "$pkgarch"
	echo "package.sh: arch ($pkgarch) built in $(($(date +%s) - start)) s" >&2
	ls -l "$out/arch/$pkgarch"
}

build_deb() {
	platform
	need_source
	[ $# -gt 0 ] || set -- noble
	for suite in "$@"; do
		img=$prefix-deb-$suite-$debarch
		case $suite in
		# Ubuntu 26.10, which Swift has no image for: 26.04's toolchain
		stonking)
			suffix=
			[ "$debarch" = amd64 ] || suffix=-aarch64
			image "$img" Dockerfile.deb --build-arg "SUITE=$suite" --build-arg BASE=ubuntu:26.10 \
				--build-arg "SWIFT_URL=$(swift_tarball 26.04 "$suffix")"
			;;
		*) image "$img" Dockerfile.deb --build-arg "SUITE=$suite" ;;
		esac
		rm -f "$out/deb/$suite"/*_"$debarch".* "$out/deb/$suite/info-$debarch.txt"
		mkdir -p "$out/deb/$suite"
		start=$(date +%s)
		# SwiftPM's folder in a volume: the next build of this suite
		# compiles only what changed.
		runopts="-v $prefix-deb-$suite-$debarch:/cache -e BLUEBOX_SCRATCH=/cache/build -e DEB_BUILD_OPTIONS=parallel=$jobs" \
			inside "$img" deb-build "$archver" "$debver" "$suite"
		echo "package.sh: deb ($suite, $debarch) built in $(($(date +%s) - start)) s" >&2
		ls -l "$out/deb/$suite"
	done
}

# The apt repository (inside.sh repo has its layout), made in the first
# suite's build image (apt-ftparchive, gpg).
build_repo() {
	platform
	if [ $# -eq 0 ]; then
		# shellcheck disable=SC2046 # the suites built, one word each
		set -- $(cd "$out/deb" 2>/dev/null && ls)
	fi
	if [ $# -eq 0 ]; then
		echo "package.sh: no .debs in $out/deb: run package.sh deb first" >&2
		exit 1
	fi
	runopts="-e BLUEBOX_APT_TEST_KEY=${BLUEBOX_APT_TEST_KEY:-} -e BLUEBOX_APT_URL=$apturl"
	if [ -n "${BLUEBOX_APT_KEY:-}" ]; then
		key=$(cd "$(dirname "$BLUEBOX_APT_KEY")" && pwd)/$(basename "$BLUEBOX_APT_KEY")
		runopts="$runopts -v $key:/key.asc:ro"
	fi
	inside "$prefix-deb-$1-$debarch" repo "$@"
}

# The checks (inside.sh test) in the test image, with no network; what they
# saw in test/NAME.
run_test() { # kind, image, name
	mkdir -p "$out/test/$3"
	runopts="--network none"
	if [ -n "${BLUEBOX_PKG_PROGRAMS:-}" ]; then
		runopts="$runopts -v $BLUEBOX_PKG_PROGRAMS:/programs:ro"
	elif [ -d "$corpus" ]; then
		runopts="$runopts -v $corpus:/corpus:ro"
	fi
	runopts="$runopts -e PROGRAM=${BLUEBOX_PKG_PROGRAM:-}"
	status=0
	inside "$2" test "$1" "/out/test/$3" >"$out/test/$3/test.log" 2>&1 || status=$?
	cat "$out/test/$3/test.log"
	return "$status"
}

test_arch() {
	platform
	img=$prefix-arch-test-$pkgarch
	"$DOCKER" build --platform "$dockerplatform" -t "$img" -f "$repo/packaging/docker/Dockerfile.test" \
		--build-arg KIND=arch --build-arg "BASE=$archbase" --build-arg "ARCH=$pkgarch" "$out"
	run_test arch "$img" "arch-$pkgarch"
}

test_deb() {
	platform
	[ $# -gt 0 ] || set -- noble
	for suite in "$@"; do
		case $suite in
		noble) base=ubuntu:24.04 ;;
		resolute) base=ubuntu:26.04 ;;
		stonking) base=ubuntu:26.10 ;;
		*) base=debian:$suite ;;
		esac
		img=$prefix-deb-test-$suite-$debarch
		"$DOCKER" build --platform "$dockerplatform" -t "$img" -f "$repo/packaging/docker/Dockerfile.test" \
			--build-arg KIND=deb --build-arg "BASE=$base" --build-arg "SUITE=$suite" "$out"
		run_test deb "$img" "deb-$suite-$debarch"
	done
}

# publish DIR: what is built, into the web folder DIR.
publish() {
	dir=${1:-}
	if [ -z "$dir" ] || [ ! -d "$dir" ]; then
		echo "package.sh: publish needs the folder the site serves the packages from" >&2
		exit 2
	fi
	# The tarball the built PKGBUILD downloads, whatever the commit now is.
	pkgbuild=$out/aur/bluebox/PKGBUILD
	built=$(sed -n 's/^pkgver=//p' "$pkgbuild" 2>/dev/null || true)
	tarball=$out/src/bluebox-$built.tar.gz
	if [ -z "$built" ] || [ ! -f "$tarball" ] || [ ! -d "$out/apt/dists" ]; then
		echo "package.sh: build first (make packages): no $pkgbuild, its tarball or $out/apt" >&2
		exit 1
	fi
	for rel in "$out"/apt/dists/*/Release; do
		if [ ! -f "${rel%/Release}/InRelease" ] && [ -z "${BLUEBOX_PUBLISH_UNSIGNED:-}" ]; then
			echo "package.sh: $out/apt is not signed (build with BLUEBOX_APT_KEY; BLUEBOX_PUBLISH_UNSIGNED=1 publishes it anyway)" >&2
			exit 1
		fi
	done
	if grep -q 'REPOSITORY-HOST' "$out"/apt/*.sources 2>/dev/null; then
		echo "package.sh: $out/apt's sources files have no host: run package.sh repo again" >&2
		exit 1
	fi
	cp "$tarball" "$dir/"
	mkdir -p "$dir/apt/pool" "$dir/arch"
	cp -R "$out/apt/pool/." "$dir/apt/pool/"
	rm -rf "$dir/apt/dists"
	cp -R "$out/apt/dists" "$dir/apt/dists"
	rm -f "$dir"/apt/*.sources "$dir/apt/bluebox-archive-keyring.gpg"
	for f in "$out"/apt/*.sources "$out/apt/bluebox-archive-keyring.gpg"; do
		if [ -f "$f" ]; then cp "$f" "$dir/apt/"; fi
	done
	for f in "$out"/arch/*/*.pkg.tar.zst; do
		[ -f "$f" ] || continue
		if [ ! -f "$f.sig" ] && [ -z "${BLUEBOX_PUBLISH_UNSIGNED:-}" ]; then
			echo "package.sh: $f has no signature beside it; pacman -U of its URL would fail fetching the .sig. Build with BLUEBOX_APT_KEY to sign the packages, or set BLUEBOX_PUBLISH_UNSIGNED=1 to publish them unsigned." >&2
			exit 1
		fi
		cp "$f" "$dir/arch/"
		[ -f "$f.sig" ] && cp "$f.sig" "$dir/arch/"
	done
	if [ -f "$out/arch/bluebox-archive-keyring.gpg" ]; then
		cp "$out/arch/bluebox-archive-keyring.gpg" "$dir/arch/"
	fi
	cp "$pkgbuild" "$dir/arch/PKGBUILD"
	echo "published into $dir:"
	(cd "$dir" && find "$(basename "$tarball")" apt arch -type f | sort)
}

cmd=${1:-}
[ $# -gt 0 ] && shift
case $cmd in
tarball)
	make_source
	;;
arch)
	find_docker
	build_arch
	;;
deb)
	find_docker
	build_deb "$@"
	;;
repo)
	find_docker
	build_repo "$@"
	;;
test-arch)
	find_docker
	test_arch
	;;
test-deb)
	find_docker
	test_deb "$@"
	;;
all)
	find_docker
	make_source
	build_arch
	build_deb "$@"
	build_repo "$@"
	test_arch
	test_deb "$@"
	;;
publish)
	publish "$@"
	;;
*)
	sed -n '2,/^$/s/^# \{0,1\}//p' "$0" >&2
	exit 2
	;;
esac
