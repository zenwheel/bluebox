#!/bin/sh
# The open compatibility reports on GitHub (issues labelled compat-report,
# made by `bluebox report --submit` from .github/ISSUE_TEMPLATE/
# compat-report.yml), grouped by creator, version, option and value, each
# group with its count, issue numbers and reasons and the matrix row it
# proposes (Swift source for the option's table in
# Sources/BlueBoxHost/Compatibility.swift).  Read-only: it never changes
# an issue or the repository; rows go in by hand once approved (then
# regenerate docs/OPTIONS.md).
#
# The option, value and reason are the issue form's fields (as the
# reporter may have edited them), the program's identity the report's
# JSON block.  The row is made by `bluebox report --row` (BLUEBOX, else
# this tree's release build); without one, the row the report carried.
#
# usage: sh scripts/compat-reports.sh [--from FILE]
#   --from FILE (or COMPAT_REPORTS_JSON=FILE) reads saved output of
#   gh issue list --json number,title,body instead of asking GitHub.
set -eu

root=$(cd "$(dirname "$0")/.." && pwd)
repo=zenwheel/bluebox
from=${COMPAT_REPORTS_JSON:-}
if [ "${1:-}" = "--from" ]; then
	[ $# -ge 2 ] || {
		echo "usage: sh scripts/compat-reports.sh [--from FILE]" >&2
		exit 2
	}
	from=$2
fi
command -v jq >/dev/null 2>&1 || {
	echo "compat-reports: needs jq" >&2
	exit 2
}

if [ -n "$from" ]; then
	issues=$(cat "$from")
else
	command -v gh >/dev/null 2>&1 || {
		echo "compat-reports: needs gh (or --from FILE)" >&2
		exit 2
	}
	issues=$(gh issue list --repo "$repo" --label compat-report --state open --limit 500 \
		--json number,title,body)
fi

bluebox=${BLUEBOX:-$root/.build/release/bluebox}

# One line a group: its count, issues and reasons, and the first report
# with the form's fields merged in.
groups=$(printf '%s\n' "$issues" | jq -c '
	def field($name):
		(.body // "") as $b
		| (try ($b | capture("### " + $name + "[ \t]*\r?\n[ \t\r\n]*(?<v>[\\s\\S]*?)\\s*(\n### |$)").v) catch null)
		| if . == null or . == "_No response_" or . == "" then null else . end;
	[ .[]
	  | . as $issue
	  | (try ((.body // "") | capture("```json\\s*(?<j>[\\s\\S]*?)```").j | fromjson) catch null) as $r
	  | select($r != null)
	  | ($r
	     | .option = (($issue | field("Option")) // .option)
	     | .value = (($issue | field("Value")) // .value)
	     | .reason = (($issue | field("Why")) // .reason)) as $m
	  | select($m.option != null and $m.value != null)
	  | { n: $issue.number, report: $m,
	      key: [$m.creatorCode, ($m.version // "none"), $m.option, $m.value] } ]
	| group_by(.key)
	| map({ count: length, issues: map(.n), reasons: (map(.report.reason // "") | unique),
	        report: .[0].report })
	| sort_by(-.count)
	| .[]')

[ -n "$groups" ] || {
	echo "no open compatibility reports"
	exit 0
}

printf '%s\n' "$groups" | while IFS= read -r g; do
	printf '%s\n' "$g" | jq -r '
		"\(.count) report\(if .count == 1 then "" else "s" end) (#\(.issues | map(tostring) | join(", #"))): "
		+ "\(.report.program) [\(.report.creator)] \(.report.version // "no version"): "
		+ "\(.report.option) \(.report.value)",
		(.reasons[] | select(. != "") | "  why: \(.)")'
	if [ -x "$bluebox" ]; then
		printf '%s\n' "$g" | jq '.report' | "$bluebox" report --row | sed 's/^/  /' ||
			echo "  (no row: bluebox report --row refused it)"
	else
		# The report's own row: from its option and value before any edit on the issue.
		printf '%s\n' "$g" | jq -r '"  (the report'"'"'s row, before edits on the issue; build bluebox for the edited one)",
			(.report.row // "(no row in the report)" | "  " + gsub("\n"; "\n  "))'
	fi
	echo
done
