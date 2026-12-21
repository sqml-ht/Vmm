#!/usr/bin/env bash
# Automated tests: CLI checks, then boots the guest, feeds it commands through
# stdin and checks both the guest output and the VMM statistics.
set -uo pipefail
cd "$(dirname "$0")/.."
./scripts/build.sh >/dev/null || exit 1

IMG="$(mktemp /tmp/vmm-test-XXXXXX.img)"
JSON="$(mktemp /tmp/vmm-stats-XXXXXX.json)"
SNAP="$(mktemp /tmp/vmm-snap-XXXXXX.vmsnap)"
trap 'rm -f "$IMG" "$JSON" "$SNAP" "$SNAP.junk"' EXIT
dd if=/dev/zero of="$IMG" bs=512 count=64 status=none

PASS=0; FAIL=0
check() {  # check <name> <expected-substring> <output>
    if grep -qF -- "$2" <<<"$3"; then echo "  [PASS] $1"; PASS=$((PASS+1))
    else echo "  [FAIL] $1 (expected: $2)"; FAIL=$((FAIL+1)); fi
}
check_re() {  # check_re <name> <regex> <output>
    if grep -qE -- "$2" <<<"$3"; then echo "  [PASS] $1"; PASS=$((PASS+1))
    else echo "  [FAIL] $1 (expected /$2/)"; FAIL=$((FAIL+1)); fi
}
# vm '<input>' [extra vmm options...]   (stats report hidden, JSON kept in $JSON)
vm() {
    local input="$1"; shift
    printf "$input" | timeout 30 ./build/vmm --disk "$IMG" --no-stats \
        --stats-json "$JSON" "$@" build/guest.bin 2>&1
}

echo "== command line =="
OUT=$(./build/vmm --help 2>&1);                          check "--help works"           "usage:" "$OUT"
OUT=$(./build/vmm --mem 2 build/guest.bin 2>&1);         check "--mem too small"        "between 8 and 1024" "$OUT"
OUT=$(./build/vmm --mem abc build/guest.bin 2>&1);       check "--mem not a number"     "between 8 and 1024" "$OUT"
OUT=$(./build/vmm 2>&1);                                 check "missing guest"          "no guest binary" "$OUT"
OUT=$(./build/vmm /nonexistent.bin 2>&1);                check "unreadable guest"       "cannot read guest" "$OUT"
OUT=$(./build/vmm --disk /nonexistent.img build/guest.bin 2>&1)
check "missing disk image"      "cannot open disk image" "$OUT"

OUT=$(./build/vmm --dashboard build/guest.bin </dev/null 2>&1)
check "--dashboard needs a TTY"  "needs an interactive terminal" "$OUT"

echo "garbage, not a snapshot" > "$SNAP.junk"
OUT=$(./build/vmm --restore "$SNAP.junk" 2>&1);          check "bad snapshot rejected"  "not a valid snapshot" "$OUT"
OUT=$(./build/vmm --restore /nonexistent.vmsnap 2>&1);   check "missing snapshot"       "cannot open snapshot" "$OUT"

echo "== guest shell =="
OUT=$(vm 'echo hello world\nhalt\n')
check "boots and echoes"        "hello world" "$OUT"
check "halts cleanly"           "guest halted cleanly" "$OUT"

OUT=$(vm 'disk write 5 persistent data\nhalt\n')
check "disk write"              "wrote" "$OUT"
OUT=$(vm 'disk read 5\nhalt\n')                 # a brand-new VMM process
check "disk survives restart"   "sector 5: persistent data" "$OUT"
OUT=$(vm 'disk read 9999\nhalt\n')
check "bad sector rejected"     "sector out of range" "$OUT"
OUT=$(vm 'bogus\nhalt\n')
check "unknown command"         "unknown command" "$OUT"

echo "== memory size (--mem) =="
OUT=$(vm 'info\nhalt\n')
check "default RAM is 16 MiB"   "RAM        : 16 MiB" "$OUT"
OUT=$(vm 'memtest 512\nhalt\n')
check "memtest passes"          "512 pages verified, 0 errors" "$OUT"
OUT=$(vm 'memwalk 50\nhalt\n')
check "memwalk runs"            "memwalk: done" "$OUT"
OUT=$(vm 'sched demo 2\nps\nhalt\n')
check "scheduler: round robin"    "task A: step 1 of 2" "$OUT"
check "scheduler: tasks finish"   "demo finished" "$OUT"
OUT=$(vm 'spawn worker\nps\nkill 1\nps\nhalt\n')
check "scheduler: spawn"          "spawned task 1" "$OUT"
check "scheduler: kill"           "killed task 1" "$OUT"
OUT=$(vm 'memtest 5000\nhalt\n')
check "16 MiB limits memtest"   "pages must be 1..3072" "$OUT"
OUT=$(vm 'info\nmemtest 5000\nhalt\n' --mem 32)
check "--mem 32 reaches guest"  "RAM        : 32 MiB" "$OUT"
check "--mem 32 allows more"    "5000 pages verified, 0 errors" "$OUT"

echo "== snapshot and restore =="
rm -f "$SNAP"
OUT=$(vm 'echo before\nsnapshot\nhalt\n' --snapshot "$SNAP")
check "guest requests snapshot" "snapshot saved" "$OUT"
check "VMM reports it"          "Snapshot saved" "$OUT"
[ -s "$SNAP" ] && { echo "  [PASS] snapshot file written"; PASS=$((PASS+1)); } || { echo "  [FAIL] snapshot file written"; FAIL=$((FAIL+1)); }
OUT=$(printf 'info\nhalt\n' | timeout 30 ./build/vmm --disk "$IMG" --no-stats --restore "$SNAP" 2>&1)
check "restore resumes the guest"  "RESTORED from a snapshot" "$OUT"
check "guest state survived"       "commands run: 3" "$OUT"
check "restore finishes cleanly"   "guest halted cleanly" "$OUT"
OUT=$(./build/vmm --mem 32 --restore "$SNAP" 2>&1);      check "--mem must match snapshot" "conflicts with the snapshot" "$OUT"

echo "== statistics =="
vm 'disk write 7 x\ndisk read 7\ndisk read 7\nhalt\n' >/dev/null
check_re "JSON: exits counted"     '"exits_total": [1-9][0-9]*' "$(cat "$JSON")"
check_re "JSON: IO exits"          '"IO": [1-9][0-9]*'          "$(cat "$JSON")"
check    "JSON: exactly 1 HLT"     '"HLT": 1'                   "$(cat "$JSON")"
check    "JSON: 1 disk write"      '"disk_writes": 1,'          "$(cat "$JSON")"
check    "JSON: 2 disk reads"      '"disk_reads": 2,'           "$(cat "$JSON")"
check    "JSON: 1024 bytes read"   '"disk_read_bytes": 1024,'   "$(cat "$JSON")"
check    "JSON: no unhandled I/O"  '"unhandled_io": 0,'         "$(cat "$JSON")"
OUT=$(printf 'halt\n' | timeout 30 ./build/vmm --disk "$IMG" build/guest.bin 2>&1)
check "report printed by default" "VM statistics" "$OUT"
check "report lists exit reasons" "Exits by reason" "$OUT"
check "report lists ports"        "serial line status" "$OUT"

echo
echo "Passed: $PASS  Failed: $FAIL"
[ "$FAIL" -eq 0 ]
