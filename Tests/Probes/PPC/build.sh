#!/bin/sh
# Build the PowerPC probe apps (CFM) with Retro68.
#
# usage: Tests/Probes/PPC/build.sh [TARGET...]
#   With no TARGET, builds every PowerPC probe in the tree.  Named targets
#   (e.g. PPCBBProbe_APPL PPCTextColor_APPL) build just those.
#   RETRO68   Retro68 build dir (default: ../classic-oracle/Retro68-build next
#             to the repo). Must contain toolchain/powerpc-apple-macos.
#
# Output: .cache/ppc-probes/<Probe>/<Probe>.bin (MacBinary).
set -eu

root=$(cd "$(dirname "$0")/../../.." && pwd)
retro=${RETRO68:-$(cd "$root/.." && pwd)/classic-oracle/Retro68-build}
toolchain=$retro/toolchain/powerpc-apple-macos/cmake/retroppc.toolchain.cmake
build=$root/.cache/ppc-probes

if [ ! -f "$toolchain" ]; then
	echo "build.sh: no Retro68 PowerPC toolchain at $retro (set RETRO68)" >&2
	exit 1
fi

cmake -S "$root/Tests/Probes/PPC" -B "$build" \
	-DCMAKE_TOOLCHAIN_FILE="$toolchain" -DCMAKE_BUILD_TYPE=Release >/dev/null
if [ "$#" -gt 0 ]; then
	for target do
		cmake --build "$build" --target "$target"
	done
else
	cmake --build "$build"
fi

for bin in "$build"/*/*.bin; do
	case $bin in
	*.code.bin | *.rsrc.bin) ;;
	*) echo "built $bin" ;;
	esac
done
