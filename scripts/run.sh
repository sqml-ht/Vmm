#!/usr/bin/env bash
# Builds everything and starts the VM. Extra arguments go to the VMM, e.g.
#   ./run.sh --dashboard --mem 64
# Quit with Ctrl-] or the guest's 'halt' command. Statistics print on exit.
# Snapshots (guest command 'snapshot', or F2 in the dashboard) go to images/snapshot.vmsnap
set -euo pipefail
cd "$(dirname "$0")/.."
./scripts/build.sh
./scripts/mkdisk.sh
exec ./build/vmm --disk images/disk.img --snapshot images/snapshot.vmsnap \
                 --guest build/guest.bin "$@"
