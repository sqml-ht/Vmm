// Snapshot / restore of a single-vCPU VM.
//
// File layout (little endian):
//   header   : "MVMSNAP1", u32 version, u32 trigger, u64 mem_size
//   chunks   : { char tag[4]; u32 len; payload[len] } ...
//     REGS SREG FPU_ MPST EVNT XCRS   vCPU state (raw KVM structs)
//     MSRS                            array of struct kvm_msr_entry
//     DISK                            4 x u32 disk device registers
//     RAM_                            sparse RAM: { u64 first_page, u64 count, pages... }...
//                                     terminated by { ~0, 0 }; all-zero pages are skipped
//     END_                            u64 FNV-1a checksum of every payload above
#include "snapshot.h"
#include "stats.h"
#include "vmm.h"

#include <errno.h>
#include <linux/kvm.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

volatile sig_atomic_t g_snapshot_requested;
volatile uint32_t g_snapshot_status;

#define MAGIC        "MVMSNAP1"
#define VERSION      1
#define PAGE         4096ull
#define MAX_CHUNK    4096          // fixed-size chunks are tiny; reject anything larger
#define RUN_END      (~0ull)

struct header { char magic[8]; uint32_t version, trigger; uint64_t mem_size; };
struct chunk_hdr { char tag[4]; uint32_t len; };
struct run_hdr { uint64_t first, count; };

// Model-specific registers worth saving for a 64-bit guest (EFER lives in SREG).
static const uint32_t msr_list[] = {
    0x10,        // IA32_TSC
    0x174, 0x175, 0x176,                            // SYSENTER cs/esp/eip
    0xC0000081, 0xC0000082, 0xC0000083, 0xC0000084, // STAR, LSTAR, CSTAR, SFMASK
    0xC0000102,                                     // KERNEL_GS_BASE
};
#define NMSRS (sizeof msr_list / sizeof msr_list[0])

// ---------------------------------------------------------------- checksum
static uint64_t fnv = 1469598103934665603ull;
static void fnv_reset(void) { fnv = 1469598103934665603ull; }
static void fnv_update(const void *p, size_t n) {
    const uint8_t *b = p;
    uint64_t h = fnv;
    while (n--) { h ^= *b++; h *= 1099511628211ull; }
    fnv = h;
}

// ---------------------------------------------------------------- helpers
static double ms_now(void) { return (double)now_ns() / 1e6; }

static int page_is_zero(const uint8_t *p) {
    const uint64_t *w = (const uint64_t *)p;
    for (int i = 0; i < (int)(PAGE / 8); i++) if (w[i]) return 0;
    return 1;
}

static int put(FILE *f, const void *p, size_t n) { return fwrite(p, 1, n, f) == n ? 0 : -1; }

static int put_chunk(FILE *f, const char tag[4], const void *data, uint32_t len) {
    struct chunk_hdr h;
    memcpy(h.tag, tag, 4);
    h.len = len;
    if (put(f, &h, sizeof h) || put(f, data, len)) return -1;
    fnv_update(data, len);
    return 0;
}

int snapshot_quiesce(int vcpu_fd, void *kvm_run) {
    struct kvm_run *run = kvm_run;
    run->immediate_exit = 1;               // "return to me without running the guest"
    int rc = ioctl(vcpu_fd, KVM_RUN, 0);   // ... but first finish any pending port I/O
    int err = errno;
    run->immediate_exit = 0;
    return (rc < 0 && err == EINTR) || rc == 0 ? 0 : -1;
}

// ---------------------------------------------------------------- save
int snapshot_save(const char *path, int vcpu, const uint8_t *mem, uint64_t mem_size,
                  uint32_t trigger, struct snap_info *info) {
    double t0 = ms_now();
    char tmp[4096];
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *f = fopen(tmp, "wb");
    if (!f) { perror(tmp); return -1; }
    int rc = -1;
    fnv_reset();

    struct header h = { .version = VERSION, .trigger = trigger, .mem_size = mem_size };
    memcpy(h.magic, MAGIC, 8);
    if (put(f, &h, sizeof h)) goto out;

    // ---- vCPU state ----
    struct kvm_regs regs;            struct kvm_sregs sregs;       struct kvm_fpu fpu;
    struct kvm_mp_state mp;          struct kvm_vcpu_events ev;    struct kvm_xcrs xcrs;
    if (ioctl(vcpu, KVM_GET_REGS, &regs) < 0)        { perror("KVM_GET_REGS"); goto out; }
    if (ioctl(vcpu, KVM_GET_SREGS, &sregs) < 0)      { perror("KVM_GET_SREGS"); goto out; }
    if (ioctl(vcpu, KVM_GET_FPU, &fpu) < 0)          { perror("KVM_GET_FPU"); goto out; }
    if (ioctl(vcpu, KVM_GET_MP_STATE, &mp) < 0)      { perror("KVM_GET_MP_STATE"); goto out; }
    if (ioctl(vcpu, KVM_GET_VCPU_EVENTS, &ev) < 0)   { perror("KVM_GET_VCPU_EVENTS"); goto out; }
    if (put_chunk(f, "REGS", &regs, sizeof regs) || put_chunk(f, "SREG", &sregs, sizeof sregs) ||
        put_chunk(f, "FPU_", &fpu, sizeof fpu)   || put_chunk(f, "MPST", &mp, sizeof mp) ||
        put_chunk(f, "EVNT", &ev, sizeof ev)) goto out;
    if (ioctl(vcpu, KVM_GET_XCRS, &xcrs) == 0 && put_chunk(f, "XCRS", &xcrs, sizeof xcrs)) goto out;

    struct { struct kvm_msrs hdr; struct kvm_msr_entry e[NMSRS]; } m;
    memset(&m, 0, sizeof m);
    m.hdr.nmsrs = NMSRS;
    for (unsigned i = 0; i < NMSRS; i++) m.e[i].index = msr_list[i];
    if (ioctl(vcpu, KVM_GET_MSRS, &m) != (int)NMSRS) { fprintf(stderr, "snapshot: cannot read all MSRs\n"); goto out; }
    if (put_chunk(f, "MSRS", m.e, sizeof m.e)) goto out;

    // ---- device state ----
    uint32_t disk[4];
    disk_get_state(disk);
    if (put_chunk(f, "DISK", disk, sizeof disk)) goto out;

    // ---- RAM: pass 1 sizes the chunk, pass 2 writes only non-zero pages ----
    uint64_t npages = mem_size / PAGE, nruns = 0, nz = 0;
    for (uint64_t p = 0; p < npages; p++) {
        if (page_is_zero(mem + p * PAGE)) continue;
        nz++;
        if (p == 0 || page_is_zero(mem + (p - 1) * PAGE)) nruns++;
    }
    uint64_t ram_len = (nruns + 1) * sizeof(struct run_hdr) + nz * PAGE;
    if (ram_len > 0xFFFFFFFFull) { fprintf(stderr, "snapshot: RAM image too large\n"); goto out; }
    struct chunk_hdr ch = { .tag = {'R','A','M','_'}, .len = (uint32_t)ram_len };
    if (put(f, &ch, sizeof ch)) goto out;
    for (uint64_t p = 0; p < npages; ) {
        if (page_is_zero(mem + p * PAGE)) { p++; continue; }
        uint64_t q = p;
        while (q < npages && !page_is_zero(mem + q * PAGE)) q++;
        struct run_hdr r = { p, q - p };
        if (put(f, &r, sizeof r) || put(f, mem + p * PAGE, (q - p) * PAGE)) goto out;
        fnv_update(&r, sizeof r);
        fnv_update(mem + p * PAGE, (q - p) * PAGE);
        p = q;
    }
    struct run_hdr end = { RUN_END, 0 };
    if (put(f, &end, sizeof end)) goto out;
    fnv_update(&end, sizeof end);

    // ---- trailer: checksum ----
    struct chunk_hdr eh = { .tag = {'E','N','D','_'}, .len = 8 };
    if (put(f, &eh, sizeof eh) || put(f, &fnv, 8)) goto out;

    if (fflush(f) != 0 || fsync(fileno(f)) != 0) { perror("snapshot flush"); goto out; }
    if (info) {
        info->mem_size = mem_size; info->nonzero_pages = nz; info->trigger = trigger;
    }
    rc = 0;
out:
    if (info && rc == 0) info->file_bytes = (uint64_t)ftell(f);
    fclose(f);
    if (rc == 0 && rename(tmp, path) != 0) { perror("snapshot rename"); rc = -1; }
    if (rc != 0) unlink(tmp);
    if (info) info->ms = ms_now() - t0;
    return rc;
}

// ---------------------------------------------------------------- restore
static int read_header(FILE *f, struct header *h, const char *path) {
    if (fread(h, sizeof *h, 1, f) != 1 || memcmp(h->magic, MAGIC, 8) != 0) {
        fprintf(stderr, "error: '%s' is not a valid snapshot (bad magic)\n", path);
        return -1;
    }
    if (h->version != VERSION) {
        fprintf(stderr, "error: snapshot version %u is not supported (need %d)\n", h->version, VERSION);
        return -1;
    }
    uint64_t mib = h->mem_size >> 20;
    if ((h->mem_size & 0xFFFFF) || mib < MIN_MEM_MIB || mib > MAX_MEM_MIB) {
        fprintf(stderr, "error: snapshot has an invalid RAM size\n");
        return -1;
    }
    return 0;
}

int snapshot_peek(const char *path, uint64_t *mem_size) {
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "error: cannot open snapshot '%s': %s\n", path, strerror(errno)); return -1; }
    struct header h;
    int rc = read_header(f, &h, path);
    fclose(f);
    if (rc == 0) *mem_size = h.mem_size;
    return rc;
}

int snapshot_restore(const char *path, int vcpu, uint8_t *mem, uint64_t mem_size,
                     struct snap_info *info) {
    double t0 = ms_now();
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "error: cannot open snapshot '%s': %s\n", path, strerror(errno)); return -1; }

    struct header h;
    if (read_header(f, &h, path)) { fclose(f); return -1; }
    if (h.mem_size != mem_size) {
        fprintf(stderr, "error: snapshot needs %llu MiB of RAM\n", (unsigned long long)(h.mem_size >> 20));
        fclose(f);
        return -1;
    }

    struct kvm_regs regs;  struct kvm_sregs sregs;  struct kvm_fpu fpu;
    struct kvm_mp_state mp; struct kvm_vcpu_events ev; struct kvm_xcrs xcrs;
    struct kvm_msr_entry msrs[NMSRS];
    uint32_t disk[4];
    int have_regs = 0, have_sregs = 0, have_fpu = 0, have_mp = 0, have_ev = 0, have_xcrs = 0,
        have_msrs = 0, have_disk = 0, have_ram = 0, have_end = 0;
    uint64_t nz = 0, npages = mem_size / PAGE;
    int rc = -1;
    const char *why = "truncated or corrupt snapshot file";
    fnv_reset();

    struct chunk_hdr ch;
    while (!have_end && fread(&ch, sizeof ch, 1, f) == 1) {
        if (!memcmp(ch.tag, "RAM_", 4)) {
            uint64_t consumed = 0;
            for (;;) {
                struct run_hdr r;
                if (fread(&r, sizeof r, 1, f) != 1) goto out;
                fnv_update(&r, sizeof r);
                consumed += sizeof r;
                if (r.first == RUN_END && r.count == 0) break;
                if (r.count == 0 || r.first >= npages || r.count > npages - r.first) { why = "bad RAM run"; goto out; }
                if (fread(mem + r.first * PAGE, PAGE, r.count, f) != r.count) goto out;
                fnv_update(mem + r.first * PAGE, r.count * PAGE);
                consumed += r.count * PAGE;
                nz += r.count;
            }
            if (consumed != ch.len) { why = "RAM chunk length mismatch"; goto out; }
            have_ram = 1;
            continue;
        }
        if (ch.len > MAX_CHUNK) { why = "oversized chunk"; goto out; }
        uint8_t buf[MAX_CHUNK];
        if (ch.len && fread(buf, 1, ch.len, f) != ch.len) goto out;

        if (!memcmp(ch.tag, "END_", 4)) {
            uint64_t want;
            if (ch.len != 8) goto out;
            memcpy(&want, buf, 8);
            if (want != fnv) { why = "checksum mismatch (file is corrupted)"; goto out; }
            have_end = 1;
            continue;
        }
        fnv_update(buf, ch.len);
#define TAKE(TAG, VAR, FLAG) \
        if (!memcmp(ch.tag, TAG, 4)) { if (ch.len != sizeof VAR) goto out; memcpy(&VAR, buf, sizeof VAR); FLAG = 1; continue; }
        TAKE("REGS", regs, have_regs)  TAKE("SREG", sregs, have_sregs)  TAKE("FPU_", fpu, have_fpu)
        TAKE("MPST", mp, have_mp)      TAKE("EVNT", ev, have_ev)        TAKE("XCRS", xcrs, have_xcrs)
        TAKE("MSRS", msrs, have_msrs)  TAKE("DISK", disk, have_disk)
        // unknown chunk: ignore (forward compatibility)
    }
    if (!have_end) goto out;
    if (!have_regs || !have_sregs || !have_fpu || !have_mp || !have_ev || !have_msrs || !have_ram) {
        why = "snapshot is missing required sections";
        goto out;
    }

    // ---- apply: segment/control registers first, then the rest ----
    why = "KVM refused the saved CPU state";
    if (ioctl(vcpu, KVM_SET_SREGS, &sregs) < 0)  { perror("KVM_SET_SREGS"); goto out; }
    if (ioctl(vcpu, KVM_SET_REGS, &regs) < 0)    { perror("KVM_SET_REGS"); goto out; }
    if (ioctl(vcpu, KVM_SET_FPU, &fpu) < 0)      { perror("KVM_SET_FPU"); goto out; }
    if (have_xcrs && ioctl(vcpu, KVM_SET_XCRS, &xcrs) < 0) perror("warning: KVM_SET_XCRS");
    struct { struct kvm_msrs hdr; struct kvm_msr_entry e[NMSRS]; } m;
    memset(&m, 0, sizeof m);
    m.hdr.nmsrs = NMSRS;
    memcpy(m.e, msrs, sizeof msrs);
    if (ioctl(vcpu, KVM_SET_MSRS, &m) != (int)NMSRS) fprintf(stderr, "warning: not all MSRs could be restored\n");
    if (ioctl(vcpu, KVM_SET_VCPU_EVENTS, &ev) < 0) { perror("KVM_SET_VCPU_EVENTS"); goto out; }
    if (ioctl(vcpu, KVM_SET_MP_STATE, &mp) < 0)    { perror("KVM_SET_MP_STATE"); goto out; }

    if (have_disk) {
        if (!disk_set_state(disk))
            fprintf(stderr, "warning: the disk image differs from the one the snapshot was taken with\n");
    }
    if (info) {
        info->mem_size = mem_size; info->nonzero_pages = nz; info->trigger = h.trigger;
        fseek(f, 0, SEEK_END);
        info->file_bytes = (uint64_t)ftell(f);
    }
    rc = 0;
out:
    if (rc != 0) fprintf(stderr, "error: cannot restore '%s': %s\n", path, why);
    fclose(f);
    if (info) info->ms = ms_now() - t0;
    return rc;
}

// ---------------------------------------------------------------- inspect
// Human-readable report of a snapshot file (needs no /dev/kvm).
#define INSPECT_MAX_STRINGS 8
#define INSPECT_MIN_LEN     12

static void inspect_scan(const uint8_t *p, size_t n, char found[][72], int *nfound, char *cur, size_t *curlen) {
    for (size_t i = 0; i < n; i++) {
        uint8_t c = p[i];
        if (c >= 32 && c < 127) {
            if (*curlen < 70) cur[(*curlen)++] = (char)c;
            else (*curlen)++;                     // keep counting, text is cut at 70
        } else {
            if (*curlen >= INSPECT_MIN_LEN && *nfound < INSPECT_MAX_STRINGS) {
                size_t k = *curlen < 70 ? *curlen : 70;
                int dup = 0;
                for (int j = 0; j < *nfound; j++)
                    if (strlen(found[j]) == k && !memcmp(found[j], cur, k)) dup = 1;
                if (!dup) {
                    memcpy(found[*nfound], cur, k);
                    found[*nfound][k] = 0;
                    (*nfound)++;
                }
            }
            *curlen = 0;
        }
    }
}

int snapshot_inspect(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "error: cannot open snapshot '%s': %s\n", path, strerror(errno)); return 1; }
    fseek(f, 0, SEEK_END);
    long fsize = ftell(f);
    fseek(f, 0, SEEK_SET);

    struct header h;
    if (read_header(f, &h, path)) { fclose(f); return 1; }

    struct kvm_regs regs;  struct kvm_sregs sregs;
    uint32_t disk[4] = {0};
    int have_regs = 0, have_sregs = 0, have_disk = 0, have_end = 0, ok = 0;
    uint64_t nz = 0, runs = 0, npages = h.mem_size / PAGE;
    uint64_t first_run[6], run_len[6];
    char found[INSPECT_MAX_STRINGS][72];
    int nfound = 0;
    char cur[80];
    size_t curlen = 0;
    const char *why = "truncated or corrupt snapshot file";
    fnv_reset();

    struct chunk_hdr ch;
    while (!have_end && fread(&ch, sizeof ch, 1, f) == 1) {
        if (!memcmp(ch.tag, "RAM_", 4)) {
            uint64_t consumed = 0;
            static uint8_t page[PAGE];
            for (;;) {
                struct run_hdr r;
                if (fread(&r, sizeof r, 1, f) != 1) goto done;
                fnv_update(&r, sizeof r);
                consumed += sizeof r;
                if (r.first == RUN_END && r.count == 0) break;
                if (r.count == 0 || r.first >= npages || r.count > npages - r.first) { why = "bad RAM run"; goto done; }
                if (runs < 6) { first_run[runs] = r.first; run_len[runs] = r.count; }
                runs++;
                for (uint64_t i = 0; i < r.count; i++) {
                    if (fread(page, PAGE, 1, f) != 1) goto done;
                    fnv_update(page, PAGE);
                    inspect_scan(page, PAGE, found, &nfound, cur, &curlen);
                }
                consumed += r.count * PAGE;
                nz += r.count;
            }
            if (consumed != ch.len) { why = "RAM chunk length mismatch"; goto done; }
            continue;
        }
        if (ch.len > MAX_CHUNK) { why = "oversized chunk"; goto done; }
        uint8_t buf[MAX_CHUNK];
        if (ch.len && fread(buf, 1, ch.len, f) != ch.len) goto done;
        if (!memcmp(ch.tag, "END_", 4)) {
            uint64_t want;
            if (ch.len != 8) goto done;
            memcpy(&want, buf, 8);
            ok = (want == fnv);
            have_end = 1;
            continue;
        }
        fnv_update(buf, ch.len);
        if (!memcmp(ch.tag, "REGS", 4) && ch.len == sizeof regs)   { memcpy(&regs, buf, sizeof regs);   have_regs = 1; }
        if (!memcmp(ch.tag, "SREG", 4) && ch.len == sizeof sregs)  { memcpy(&sregs, buf, sizeof sregs); have_sregs = 1; }
        if (!memcmp(ch.tag, "DISK", 4) && ch.len == sizeof disk)   { memcpy(disk, buf, sizeof disk);    have_disk = 1; }
    }
done:
    fclose(f);
    if (!have_end) { fprintf(stderr, "error: '%s': %s\n", path, why); return 1; }

    printf("Snapshot: %s\n", path);
    printf("-------------------------------------------------------------\n");
    printf("  Format        MVMSNAP1 version %u\n", h.version);
    printf("  File size     %.1f KiB\n", fsize / 1024.0);
    printf("  Checksum      %s\n", ok ? "OK (file is intact)" : "BAD (file is corrupted)");
    printf("  Taken by      %s\n", h.trigger == 1 ? "the guest ('snapshot' command)"
                                 : h.trigger == 2 ? "the user (F2 or kill -USR2)" : "unknown");
    printf("\nMemory\n");
    printf("  Guest RAM     %llu MiB (%llu pages)\n", (unsigned long long)(h.mem_size >> 20), (unsigned long long)npages);
    printf("  Saved pages   %llu non-zero (%.1f KiB) in %llu runs; all-zero pages are skipped\n",
           (unsigned long long)nz, nz * 4.0, (unsigned long long)runs);
    printf("  Space saved   file is %.1f%% of the RAM size\n", 100.0 * fsize / (double)h.mem_size);
    for (uint64_t i = 0; i < runs && i < 6; i++)
        printf("    run %llu: 0x%08llx .. 0x%08llx  (%llu pages)\n", (unsigned long long)i,
               (unsigned long long)(first_run[i] * PAGE),
               (unsigned long long)((first_run[i] + run_len[i]) * PAGE - 1), (unsigned long long)run_len[i]);
    if (runs > 6) printf("    ... %llu more runs\n", (unsigned long long)(runs - 6));

    if (have_regs && have_sregs) {
        int lm = (sregs.efer & 0x400) != 0, pg = (sregs.cr0 & 0x80000000u) != 0;
        printf("\nCPU (single vCPU)\n");
        printf("  Mode          %s, paging %s\n", lm ? "64-bit long mode" : "not long mode", pg ? "on" : "off");
        printf("  RIP           0x%016llx   (next instruction)\n", (unsigned long long)regs.rip);
        printf("  RSP           0x%016llx   (stack)\n", (unsigned long long)regs.rsp);
        printf("  RFLAGS        0x%016llx\n", (unsigned long long)regs.rflags);
        printf("  RAX 0x%016llx  RBX 0x%016llx\n", (unsigned long long)regs.rax, (unsigned long long)regs.rbx);
        printf("  RCX 0x%016llx  RDX 0x%016llx\n", (unsigned long long)regs.rcx, (unsigned long long)regs.rdx);
        printf("  CR0 0x%llx  CR3 0x%llx (page tables)  CR4 0x%llx  EFER 0x%llx\n",
               (unsigned long long)sregs.cr0, (unsigned long long)sregs.cr3,
               (unsigned long long)sregs.cr4, (unsigned long long)sregs.efer);
    }
    if (have_disk)
        printf("\nDisk device\n  sector register %u, buffer address 0x%x, status %u, capacity %u sectors\n",
               disk[0], disk[1], disk[2], disk[3]);

    printf("\nText found in guest memory\n");
    if (!nfound) printf("  (none)\n");
    for (int i = 0; i < nfound; i++) printf("  \"%s\"\n", found[i]);
    return ok ? 0 : 1;
}
