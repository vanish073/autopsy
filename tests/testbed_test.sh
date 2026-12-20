#!/bin/sh
# A two-second run of the testbed with a fault in 5% of the requests. The
# server, the client and the fault switch must all tell the same story.
#
#   testbed_test.sh <directory with server and loadgen>
set -eu
bin=$1
tools=$(cd "$(dirname "$0")/../tools" && pwd)
dir=$(mktemp -d)
server=
trap '[ -z "$server" ] || kill "$server" 2>/dev/null || true; rm -rf "$dir"' EXIT

"$bin/server" --port 7171 --until-idle --inject sleep=20ms@5% --truth "$dir/truth" &
server=$!
"$bin/loadgen" --port 7171 --rate 500 --seconds 2 --out "$dir/client"
wait "$server"
server=
python3 "$tools/check_testbed.py" "$dir/truth" "$dir/client" 5 20

# The marker functions Autopsy attaches to must exist under their plain names.
for name in request_start request_end; do
    nm "$bin/server" | grep -q " T $name\$" || { echo "FAILED: no symbol $name"; exit 1; }
done

# Malformed faults must be refused, not ignored.
for bad in sleep=50ms sleep=50ms@0% sleep=50ms@101% sleep=50ms@1%x sleep=nanms@1% sleep=-5ms@1% bogus=5ms@1% bogus@1% \
    fsync=5ms@1% fsync@0% fsync@5%x sleep@1% call=5ms@1% call@0% ''; do
    status=0
    "$bin/server" --inject "$bad" >/dev/null 2>&1 || status=$?
    [ "$status" -eq 2 ] || { echo "FAILED: --inject '$bad' gave exit $status"; exit 1; }
done
echo "testbed_test: ok"
