#!/bin/bash
# Live mode helper (root, inside WSL2). Called by engine/run_live.ps1.
#   bash run_live.sh ENGINE_DIR build            # build the engine (incl. live_engine)
#   bash run_live.sh ENGINE_DIR fields           # tshark -e list for the Windows capture
#   bash run_live.sh ENGINE_DIR run RESULTS LOCAL_IPS SECONDS ACCESS_MBPS IFACE PYTHON
set -e
HERE="$1"; shift
BUILD=/root/are_build

case "$1" in
  build)
    cmake -S "$HERE" -B "$BUILD" -DCMAKE_BUILD_TYPE=Release >/dev/null
    cmake --build "$BUILD" -j"$(nproc)" 2>&1 | grep -E "error|warning" || true
    test -x "$BUILD/live_engine" && echo "build ok"
    ;;
  fields)
    "$BUILD/live_engine" --tshark-fields
    ;;
  run)
    RESULTS="$2"; LOCAL="$3"; SECS="$4"; ACCESS="$5"; IFACE="$6"; PY="$7"
    mkdir -p "$RESULTS"
    # (re)start the dashboard so it serves the current code
    pkill -f "[d]ashboard/server.py" 2>/dev/null || true
    setsid nohup python3 "$HERE/dashboard/server.py" --port 8090 > /tmp/are_dashboard.log 2>&1 < /dev/null &
    cd "$HERE"
    exec "$BUILD/live_engine" config/live.json --results "$RESULTS" --local "$LOCAL" \
         --duration "$SECS" --access-mbps "$ACCESS" --iface "$IFACE" --python "$PY"
    ;;
  *)
    echo "usage: $0 ENGINE_DIR build|fields|run ..." >&2; exit 1 ;;
esac
