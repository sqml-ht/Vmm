#!/usr/bin/env bash
# Resumes the VM from a snapshot. Extra arguments go to the VMM, e.g.
#   ./scripts/restore.sh --dashboard
#   ./scripts/restore.sh images/other.vmsnap      (first argument = snapshot file)
set -euo pipefail
cd "$(dirname "$0")/.."
SNAP="images/snapshot.vmsnap"
if [ $# -gt 0 ] && [[ "$1" != -* ]]; then SNAP="$1"; shift; fi
[ -f "$SNAP" ] || { echo "No snapshot at $SNAP - take one first (type 'snapshot' in the guest)."; exit 1; }
./scripts/build.sh >/dev/null
./scripts/mkdisk.sh >/dev/null
exec ./build/vmm --disk images/disk.img --snapshot "$SNAP" --restore "$SNAP" "$@"
