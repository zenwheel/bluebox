#!/bin/sh
# bluebox's tab completion (`bluebox completions`, Completions.swift) in
# the shells themselves: bash with bash-completion, zsh after compinit and
# fish each load their script without a word on standard error, and a few
# completions come out right (bash's _bluebox run as bash runs it, zsh's
# with compadd and _files standing in for the completion system's, fish's
# through complete -C).  scripts/linux/ci.sh's completions step; wants
# bash-completion, zsh and fish (deps.sh --ci).
#
#   sh scripts/linux/completions-check.sh BLUEBOX

set -eu

if [ $# -ne 1 ]; then
	echo "usage: sh scripts/linux/completions-check.sh BLUEBOX" >&2
	exit 2
fi
bin=$(cd "$(dirname "$1")" && pwd)/$(basename "$1")
t=$(mktemp -d "${TMPDIR:-/tmp}/bluebox-completions.XXXXXX")
trap 'rm -rf "$t"' EXIT
mkdir -p "$t/bin" "$t/zsh" "$t/home" "$t/lib/Games" "$t/empty"
ln -s "$bin" "$t/bin/bluebox"
PATH=$t/bin:$PATH
HOME=$t/home
BLUEBOX_LIBRARY=$t/lib
export PATH HOME BLUEBOX_LIBRARY
bluebox completions bash >"$t/bluebox.bash"
bluebox completions zsh >"$t/zsh/_bluebox"
bluebox completions fish >"$t/bluebox.fish"
# A program in the library: an AppleDouble sidecar whose Finder type is APPL.
{
	printf '\000\005\026\007\000\002\000\000'
	printf '\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000'
	printf '\000\001\000\000\000\011\000\000\000\046\000\000\000\040'
	printf 'APPLBBzz'
	printf '\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000\000'
} >"$t/lib/Games/._Space Game"
: >"$t/lib/Games/Space Game"
cd "$t/empty"

fail=0
expect() { # what want got
	if [ "$3" = "$2" ]; then
		echo "ok: $1"
	else
		echo "FAILED: $1: got \"$3\", want \"$2\""
		fail=1
	fi
}
quiet() { # what file: nothing was said on standard error
	if [ -s "$2" ]; then
		echo "FAILED: $1:"
		cat "$2"
		fail=1
	else
		echo "ok: $1"
	fi
}
# The completions, sorted, on one line.
oneline() { sort | tr '\n' ' ' | sed 's/ $//'; }

# bash: with bash-completion loaded first, as a login shell has it.
bash_complete() { # words... (the last is the one being completed)
	# shellcheck disable=SC2016 # the script is bash's
	bash -c '. /usr/share/bash-completion/bash_completion; . "$0"
		COMP_WORDS=("$@"); COMP_CWORD=$((${#COMP_WORDS[@]} - 1)); _bluebox
		printf "%s\n" "${COMPREPLY[@]}"' "$t/bluebox.bash" "$@" 2>>"$t/bash.err" | oneline
}
expect "bash: a command" "run" "$(bash_complete bluebox ru)"
expect "bash: --depth's values" "1 16 2 32 4 8" "$(bash_complete bluebox run --depth '')"
expect "bash: a program in the library" "Space Game" "$(bash_complete bluebox run Spa)"
expect "bash: set's settings" "scale screen" "$(bash_complete bluebox set 'Space Game' depth 8 sc)"
expect "bash: a setting's values" "accurate default fast" "$(bash_complete bluebox set 'Space Game' timing '')"
expect "bash: no macOS-only command" "" "$(bash_complete bluebox brow)"
expect "bash: snapshots' words" "delete list thumbnail" "$(bash_complete bluebox snapshots '')"
quiet "bash loads it" "$t/bash.err"

# zsh: compinit finds it in fpath and registers it; _bluebox run with
# compadd and _files standing in, so what it offers can be read.
# shellcheck disable=SC2016 # the script is zsh's
zsh -f -c 'fpath=("$1" $fpath); autoload -Uz compinit; compinit -u -d "$2/zcompdump"
	[[ ${_comps[bluebox]} == _bluebox ]] || print -u2 "compinit did not register _bluebox"
	autoload +X _bluebox' zsh "$t/zsh" "$t" 2>"$t/zsh.err" || echo "exit $?" >>"$t/zsh.err"
quiet "zsh loads it (compinit)" "$t/zsh.err"
zsh_complete() { # words... (the last is the one being completed)
	# shellcheck disable=SC2016 # the script is zsh's
	zsh -f -c 'autoload -Uz compinit; compinit -u -d "$2/zcompdump"; source "$1"; shift 2
		compadd() {
			while (( $# )); do
				case $1 in
				--) shift; print -l -- "$@"; return ;;
				-a) print -l -- "${(@P)2}"; return ;;
				esac
				shift
			done
		}
		_files() { : }
		words=("$@"); CURRENT=$#; _bluebox' zsh "$t/zsh/_bluebox" "$t" "$@" 2>>"$t/zsh.err" | oneline
}
expect "zsh: --depth's values" "1 16 2 32 4 8" "$(zsh_complete bluebox run --depth '')"
expect "zsh: a program in the library" "Space Game" "$(zsh_complete bluebox run Spa)"
expect "zsh: a setting's values" "accurate default fast" "$(zsh_complete bluebox set 'Space Game' timing '')"
expect "zsh: snapshots' words" "delete list thumbnail" "$(zsh_complete bluebox snapshots '')"
quiet "zsh runs it" "$t/zsh.err"

# fish: its syntax, then complete -C as the command line would ask.
fish -n "$t/bluebox.fish" 2>"$t/fish.err" || echo "fish -n: exit $?" >>"$t/fish.err"
quiet "fish -n" "$t/fish.err"
fish_complete() { # the command line
	# shellcheck disable=SC2016 # the script is fish's
	fish -c 'source $argv[1]; complete -C $argv[2]' "$t/bluebox.fish" "$1" 2>>"$t/fish.err" | cut -f 1 | oneline
}
expect "fish: a command" "run" "$(fish_complete 'bluebox ru')"
expect "fish: --depth's values" "1 16 2 32 4 8" "$(fish_complete 'bluebox run --depth ')"
expect "fish: a program in the library" "Space Game" "$(fish_complete 'bluebox run Spa')"
expect "fish: set's settings" "scale screen" "$(fish_complete "bluebox set 'Space Game' depth 8 sc")"
expect "fish: a setting's values" "accurate default fast" "$(fish_complete "bluebox set 'Space Game' timing ")"
quiet "fish runs it" "$t/fish.err"

exit "$fail"
