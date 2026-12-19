#!/usr/bin/env bash
# Puts the demo back to a clean state: blank disk, no old snapshot. Run before presenting.
set -euo pipefail
cd "$(dirname "$0")/.."
rm -f images/snapshot.vmsnap
./scripts/mkdisk.sh images/disk.img 2048 --force
echo "Demo state reset."
