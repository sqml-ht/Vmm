#ifndef SNAPSHOT_H
#define SNAPSHOT_H
#include <signal.h>
#include <stdint.h>

// 0 = none, 1 = the guest asked for it (port 0x630), 2 = external (F2 / SIGUSR2).
extern volatile sig_atomic_t g_snapshot_requested;
// What the guest reads from port 0x634 right after asking: 1 = saved, 2 = just
// restored from a snapshot, 3 = failed.
extern volatile uint32_t g_snapshot_status;

struct snap_info {
    uint64_t mem_size;
    uint64_t nonzero_pages;
    uint64_t file_bytes;
    uint32_t trigger;
    double   ms;
};

// Pause-point helper: completes any half-finished port I/O so the vCPU state
// is clean. Must be called before snapshot_save().
int snapshot_quiesce(int vcpu_fd, void *kvm_run);

int snapshot_save(const char *path, int vcpu_fd, const uint8_t *mem, uint64_t mem_size,
                  uint32_t trigger, struct snap_info *info);

// Reads only the header: how much RAM does this snapshot need?
int snapshot_peek(const char *path, uint64_t *mem_size);

// Loads guest RAM and the vCPU/device state. Returns 0 on success.
int snapshot_restore(const char *path, int vcpu_fd, uint8_t *mem, uint64_t mem_size,
                     struct snap_info *info);

// Prints a readable report of a snapshot file (no KVM needed). Returns 0 if valid.
int snapshot_inspect(const char *path);

#endif
