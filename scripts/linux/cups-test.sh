#!/bin/sh
# Inside the Linux container (linux.sh cups-test): a CUPS server of its own
# whose one queue, BlueBoxTest, writes each job to a file and never reaches
# a printer, then the printing tests against it.
#
#   sh scripts/linux/cups-test.sh JOBS [swift test ARGS]

set -eu

jobs=${1:-2}
[ $# -gt 0 ] && shift
out=/tmp/bluebox-cups
mkdir -p "$out"
chmod 777 "$out"

# The queue's backend: the job's document, as it was sent (a raw queue has
# no filters), written to the file its device URI names. (CUPS's own file:
# device wrote nothing for a raw queue here.)
cat >/usr/lib/cups/backend/bbfile <<'EOF'
#!/bin/sh
if [ $# -eq 0 ]; then
	echo 'direct bbfile "Unknown" "Blue Box test file"'
	exit 0
fi
f=${DEVICE_URI#bbfile:}
if [ $# -ge 6 ]; then cat "$6" >"$f.part"; else cat >"$f.part"; fi
chmod 644 "$f.part"
mv "$f.part" "$f"
EOF
chmod 755 /usr/lib/cups/backend/bbfile

cupsd
n=0
until lpstat -r 2>/dev/null | grep -q 'is running'; do
	n=$((n + 1))
	if [ "$n" -gt 20 ]; then
		echo "cups-test.sh: cupsd did not start" >&2
		exit 1
	fi
	sleep 1
done
lpadmin -p BlueBoxTest -E -v "bbfile:$out/out.pdf" 2>/dev/null
lpstat -v

BLUEBOX_TEST_CUPS_QUEUE=BlueBoxTest BLUEBOX_TEST_CUPS_FILE=$out/out.pdf \
	swift test --scratch-path /build -j "$jobs" --filter 'CUPS|Printing|AirPrint|PrintOwnDriver' "$@"
