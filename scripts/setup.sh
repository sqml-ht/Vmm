#!/usr/bin/env bash
# Checks this machine and installs everything the project needs. Safe to re-run.
#   SKIP_INSTALL=1 ./scripts/setup.sh     only run the checks
set -u
cd "$(dirname "$0")/.."

FAILED=0
ok()   { echo "  [ OK ] $1"; }
bad()  { echo "  [FAIL] $1"; FAILED=1; }
note() { echo "  [ .. ] $1"; }

SUDO=""
[ "$(id -u)" -ne 0 ] && SUDO="sudo"

if [ "${SKIP_INSTALL:-0}" != "1" ]; then
    echo "== Installing dependencies =="
    $SUDO apt-get update -qq || bad "apt-get update failed"
    $SUDO apt-get install -y build-essential gcc make git gdb strace procps \
        cpu-checker qemu-system-x86 libncurses-dev pkg-config \
        || bad "package installation failed"
fi

echo "== Checking the toolchain =="
for t in gcc ld objcopy make git pgrep; do
    command -v "$t" >/dev/null 2>&1 && ok "$t found" || bad "$t missing"
done
[ -f /usr/include/ncurses.h ] && ok "ncurses headers" || bad "ncurses headers missing (sudo apt install libncurses-dev)"
[ -f /usr/include/linux/kvm.h ] && ok "linux/kvm.h header" || bad "kvm.h missing (sudo apt install linux-libc-dev)"

echo "== Checking KVM =="
VIRT="$(systemd-detect-virt 2>/dev/null || true)"
if [ -n "$VIRT" ] && [ "$VIRT" != "none" ]; then
    note "running inside a virtual machine ($VIRT): nested virtualization must be enabled"
fi
[ "$(grep -Ec '(vmx|svm)' /proc/cpuinfo)" -gt 0 ] && ok "CPU virtualization flag (vmx/svm)" \
    || bad "no vmx/svm flag: enable VT-x/AMD-V in the BIOS (or nested virtualization)"
lsmod 2>/dev/null | grep -q '^kvm' && ok "KVM kernel modules loaded" \
    || bad "KVM modules not loaded (sudo modprobe kvm_intel  or  kvm_amd)"
[ -e /dev/kvm ] && ok "/dev/kvm exists" || bad "/dev/kvm is missing"
if [ -r /dev/kvm ] && [ -w /dev/kvm ]; then
    ok "/dev/kvm is usable without sudo"
else
    bad "no access to /dev/kvm: sudo usermod -aG kvm \$USER, then log out and back in"
fi

echo
if [ "$FAILED" -eq 0 ]; then
    echo "Everything looks good. Next:  ./scripts/test.sh   then   ./run.sh --dashboard"
else
    echo "Some checks failed - fix the [FAIL] lines above and run this script again."
    exit 1
fi
