#!/bin/sh
# Host test of the portable core: fetch a real route from the OSRM demo
# server (or use the JSON file given), drive along it and print every
# announcement; then repeat with the car leaving the route at km 30.
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
TMP=${TMPDIR:-/tmp}/navclient-test
mkdir -p "$TMP"
ROUTE=${1:-}
if [ -z "$ROUTE" ]; then
  ROUTE=$TMP/route.json
  curl -sSf -m 40 -A "4nsf-navclient-test/0.1" -o "$ROUTE" \
    "https://router.project-osrm.org/route/v1/driving/10.7865,52.4227;13.3889,52.5170?steps=true&geometries=polyline6&overview=full"
fi
${HOSTCC:-cc} -O1 -g -Wall -fsanitize=address,undefined -o "$TMP/host_test" \
  "$HERE/../json.c" "$HERE/../route.c" "$HERE/../guide.c" "$HERE/host_test.c" -lm
cp "$ROUTE" "$TMP/a.json"; cp "$ROUTE" "$TMP/b.json"       # the parser works in place
"$TMP/host_test" "$TMP/a.json" > "$TMP/drive.txt"
grep -c "SAY:" "$TMP/drive.txt" | sed 's/^/announcements: /'
tail -2 "$TMP/drive.txt"
grep -q "^arrived" "$TMP/drive.txt" || { echo "FAIL: did not arrive"; exit 1; }
"$TMP/host_test" "$TMP/b.json" 30 | tail -2 > "$TMP/off.txt"; cat "$TMP/off.txt"
grep -q "OFF ROUTE" "$TMP/off.txt" || { echo "FAIL: deviation not detected"; exit 1; }
echo "PASS (full log: $TMP/drive.txt)"
