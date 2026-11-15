#!/bin/bash
# Build the C++ engine, run its unit tests, then run one real experiment.
# Run as root inside WSL2 / Linux:
#   bash scripts/run.sh                 # congestion scenario (fault at +40 s)
#   bash scripts/run.sh loss            # link-loss scenario  (fault at +40 s)
#   bash scripts/run.sh transient       # congestion appears at +40 s, disappears at +120 s
#   bash scripts/run.sh interactive     # 30 min, you inject faults from the dashboard
#   bash scripts/run.sh dashboard       # only the dashboard (browse finished runs)
# The dashboard is served on http://localhost:8090 (WSL2 forwards it to Windows).
set -e
set -o pipefail      # a failing unit_tests / experiment must not be hidden by `| tail` / `| grep`
# engine/ : run_in_wsl.ps1 copies this script to /tmp (to strip CRs) and passes the real path
HERE="${ARE_ENGINE_DIR:-$(cd "$(dirname "$0")/.." && pwd)}"
SCEN="${1:-congestion}"
BUILD=/root/are_build
RESULTS="$(dirname "$HERE")/results/$SCEN"

start_dashboard() {
  if ! pgrep -f "dashboard/server.py" >/dev/null; then
    setsid nohup python3 "$HERE/dashboard/server.py" --port 8090 \
      > /tmp/are_dashboard.log 2>&1 < /dev/null &
    sleep 1
  fi
  echo "dashboard: http://localhost:8090"
}

if [ "$SCEN" = dashboard ]; then
  pkill -f "dashboard/server.py" 2>/dev/null || true
  echo "dashboard: http://localhost:8090  (Ctrl+C to stop)"
  exec python3 "$HERE/dashboard/server.py" --port 8090
fi

echo "== train regressor (only if missing) =="
[ -f "$HERE/models/v3/regressor.json" ] || python3 "$HERE/ml/train_regressor.py"

echo "== build =="
cmake -S "$HERE" -B "$BUILD" -DCMAKE_BUILD_TYPE=Release >/dev/null || { echo "BUILD FAILED: cmake configure" >&2; exit 1; }
cmake --build "$BUILD" -j"$(nproc)" || { echo "BUILD FAILED: compilation errors above" >&2; exit 1; }

echo "== unit tests (+ scipy cross-check) =="
"$BUILD/unit_tests" 2>/dev/null | python3 "$HERE/tests/check_stats.py" | tail -1

start_dashboard

echo "== experiment: $SCEN =="
cd "$HERE"
case "$SCEN" in
  loss)
    ARGS="--scenario loss --udp-mbps 6 --loss-pct 15 --duration 240 --congest-at 40" ;;
  interactive)
    ARGS="--scenario interactive --udp-mbps 6 --duration 1800" ;;
  transient)
    ARGS="--scenario transient --udp-mbps 14 --congest-for 80 --duration 330 --congest-at 40" ;;
  *)
    ARGS="--scenario congestion --udp-mbps 14 --duration 300 --congest-at 40" ;;
esac
python3 -u testbed/run_experiment.py $ARGS --results "$RESULTS" | grep -v '_intervals'
python3 testbed/make_report.py "$RESULTS"
echo "report: $RESULTS/report.html"
