#!/usr/bin/env bash
# Asks a running VMM to take a snapshot (from another terminal). Same as F2 in the dashboard.
set -euo pipefail
PID="$(pgrep -x vmm | head -n1 || true)"
[ -n "$PID" ] || { echo "No running vmm process found."; exit 1; }
kill -USR2 "$PID"
echo "Snapshot requested from vmm (pid $PID)."
