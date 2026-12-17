#!/bin/sh
# The GPU presenter's tests (PresentTests, SmoothDragTests, and the 3D
# frames shown on the GPU in RAVETests and OpenGLTests) drawn through
# virgl, as on a virtual machine with a virtio-gpu (UTM, QEMU, GNOME
# Boxes): Mesa's virgl driver (GALLIUM_DRIVER=virpipe) sends the drawing to
# virglrenderer's vtest server, which draws it with OpenGL ES on the
# "host" (llvmpipe here), once in OpenGL 3.2 core and once in OpenGL ES 3
# (the API GTK takes there), with the screen shader's float form (the
# default), then in OpenGL ES 3 with its int form.  Run in the container by
# `sh scripts/linux/linux.sh virgl-test`, in the package (/src), the build
# in /build.
#
#   sh scripts/linux/virgl-test.sh JOBS [swift test ARGS...]

set -eu

jobs=${1:-4}
[ $# -gt 0 ] && shift

if ! command -v virgl_test_server >/dev/null 2>&1; then
	echo "virgl-test.sh: no virgl_test_server (virgl-server) in this image" >&2
	exit 1
fi
tmp=$(mktemp -d)
sock=/tmp/.virgl_test # (the server's and Mesa's own)
virgl_test_server --use-egl-surfaceless --use-gles >"$tmp/vtest.log" 2>&1 &
server=$!
trap 'kill "$server" 2>/dev/null' EXIT
n=0
while [ ! -S "$sock" ] && [ "$n" -lt 50 ]; do
	n=$((n + 1))
	sleep 0.1
done

status=0
for run in 0-float 1-float 1-int; do
	es=${run%-*}
	log=$tmp/test-$run.log
	if ! LIBGL_ALWAYS_SOFTWARE=1 GALLIUM_DRIVER=virpipe BLUEBOX_PRESENT_GL_ES=$es \
		BLUEBOX_PRESENT_GL_SHADER=${run#*-} BLUEBOX_DEBUG_HOST=1 swift test --scratch-path /build -j "$jobs" \
		--filter 'PresentTests|SmoothDragTests|ShownOnTheGPU' "$@" >"$log" 2>&1; then
		status=1
	fi
	# Drawn by virgl, or the tests proved nothing.
	if ! grep -q 'present: GL vendor .*renderer virgl' "$log"; then
		echo "virgl-test.sh: the presenter didn't draw through virgl (ES $es, ${run#*-} form)" >&2
		status=1
	fi
	grep -E 'present: GL vendor|present: the screen.s shader|probe:|Executed|Test run with|error:|✘' "$log" | sort -u
done
exit "$status"
