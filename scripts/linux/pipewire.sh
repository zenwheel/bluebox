#!/bin/sh
# A PipeWire server for the command given, in the container (linux.sh
# runs its commands through this when BLUEBOX_LINUX_SOUND=1): a session
# bus, pipewire and wireplumber, with a null sink as the default output
# ("Null output", playing to nowhere) and a virtual source as the default
# input ("Null input", which hears what is played to it), then COMMAND.
#
#   sh scripts/linux/pipewire.sh COMMAND [ARGS]
#
# What the run plays can be recorded from the sink's monitor, and sound
# can be played into the source for the run to record, from another shell:
#
#   pw-record -P '{ stream.capture.sink=true }' out.wav
#   pw-play --target bluebox-null-source in.wav

set -eu

if [ -z "${BLUEBOX_PIPEWIRE_INNER:-}" ]; then
	BLUEBOX_PIPEWIRE_INNER=1
	export BLUEBOX_PIPEWIRE_INNER
	exec dbus-run-session -- sh "$0" "$@"
fi

XDG_RUNTIME_DIR=${XDG_RUNTIME_DIR:-$(mktemp -d /tmp/bluebox-xdg.XXXXXX)}
XDG_CONFIG_HOME=$XDG_RUNTIME_DIR/config
export XDG_RUNTIME_DIR XDG_CONFIG_HOME
chmod 700 "$XDG_RUNTIME_DIR"
mkdir -p "$XDG_CONFIG_HOME/pipewire/pipewire.conf.d"
cat >"$XDG_CONFIG_HOME/pipewire/pipewire.conf.d/bluebox-null.conf" <<'EOF'
context.objects = [
	{ factory = adapter
		args = {
			factory.name = support.null-audio-sink
			node.name = "bluebox-null"
			node.description = "Null output"
			media.class = Audio/Sink
			audio.position = [ FL FR ]
			monitor.channel-volumes = true
		}
	}
	{ factory = adapter
		args = {
			factory.name = support.null-audio-sink
			node.name = "bluebox-null-source"
			node.description = "Null input"
			media.class = Audio/Source/Virtual
			audio.position = [ MONO ]
		}
	}
]
EOF

log=$XDG_RUNTIME_DIR/pipewire.log
pipewire >"$log" 2>&1 &
pw=$!
# wireplumber links streams to the default nodes; it wants the server up.
i=0
while [ ! -S "$XDG_RUNTIME_DIR/pipewire-0" ] && [ $i -lt 50 ]; do
	sleep 0.1
	i=$((i + 1))
done
wireplumber >>"$log" 2>&1 &
wp=$!
# Ready when the session manager has chosen the null sink as the default.
i=0
while ! wpctl inspect @DEFAULT_AUDIO_SINK@ 2>/dev/null | grep -q bluebox-null && [ $i -lt 50 ]; do
	sleep 0.1
	i=$((i + 1))
done
trap 'kill "$wp" "$pw" 2>/dev/null || true' EXIT
status=0
"$@" || status=$?
exit "$status"
