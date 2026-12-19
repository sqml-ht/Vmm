#!/usr/bin/env bash
# Show a snapshot in a readable form.  Usage: ./scripts/snapinfo.sh [snapshot-file]
set -euo pipefail
cd "$(dirname "$0")/.."
[ -x build/vmm ] || ./scripts/build.sh
exec ./build/vmm --inspect "${1:-images/snapshot.vmsnap}"
