#!/bin/sh
# Run a command with the host's network taken away, so nothing it starts can
# reach the internet (or anything off the machine).  A conservative backstop
# for walking programs that could not be vetted for network safety by path
# alone -- above all applications found INSIDE a disk image, whose names the
# path-based network filter cannot see until the image is opened (see
# ~/VAM/handover/netprogs/vet-image.sh).  Blue Box has no offline run mode of
# its own: a classic program's MacTCP, Open Transport, Comm Toolbox or AFP
# call reaches a real host through one of the host's sockets, ungated.  This
# denies those sockets from outside the emulator, so the deny holds whatever
# the program does.
#
# usage: sh scripts/net-deny.sh <command> [args...]
#   macOS:  the command runs under a sandbox that denies all network access
#           (sandbox-exec; local files, pipes and everything else stay).
#   Linux:  the command runs in a new, empty network namespace with no
#           interfaces up (unshare -rn), so no address is reachable.
#   In a container, prefer the runtime's own switch (docker/podman run
#   --network none); it needs no privilege and cannot be undone from inside.
#
# Exit status is the command's.  Fails (2) if no deny mechanism is available,
# rather than running the command with the network still open.
set -eu

[ $# -ge 1 ] || {
	echo "usage: sh net-deny.sh <command> [args...]" >&2
	exit 2
}

case $(uname -s) in
Darwin)
	# A profile that allows everything but network access.  Written to a
	# temp file because sandbox-exec -p rejects a profile with newlines on
	# some releases.
	prof=$(mktemp -t netdeny) || exit 2
	trap 'rm -f "$prof"' EXIT INT TERM
	cat >"$prof" <<-'EOF'
		(version 1)
		(allow default)
		(deny network-outbound)
		(deny network-inbound)
		(deny network-bind)
	EOF
	exec sandbox-exec -f "$prof" "$@"
	;;
Linux)
	command -v unshare >/dev/null 2>&1 || {
		echo "net-deny: no unshare; run in a --network none container instead" >&2
		exit 2
	}
	# -r maps the caller to root inside the namespace so a network
	# namespace can be made without real privilege; -n gives it no
	# interfaces (not even loopback up), so nothing off the process is
	# reachable.
	exec unshare -rn "$@"
	;;
*)
	echo "net-deny: no network-deny mechanism known for $(uname -s)" >&2
	exit 2
	;;
esac
