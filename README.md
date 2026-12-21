# minivm: a KVM-based virtual machine monitor

A small **hypervisor (virtual machine monitor) written in C** for Linux. It uses the
kernel's KVM interface to run a 64-bit guest directly on the CPU with hardware
virtualization, and it provides everything the guest needs from the outside: RAM,
a serial console, a virtual disk and a platform device.

On top of the core VMM it adds the features that make the hypervisor visible:

- **Live dashboard**: guest console, VM-exit statistics and a **real-time memory heatmap**
  (which guest pages are being written right now).
- **Snapshot and restore**: freeze the whole VM into a file, kill it, resume it later
  exactly where it stopped.
- **Statistics**: exits by reason, per-port I/O counts, exit rate, time spent in the guest
  versus in the VMM, disk and serial traffic; optional JSON output.
- **Scripts and automated tests** for setup, build, run, reset and regression testing.

Stack: **C** (VMM and guest), **shell scripts** (tooling), ncurses (dashboard).

---

## Quick start

Requirements: Ubuntu (or any Linux) running **directly on hardware** (or with nested
virtualization), a CPU with Intel VT-x or AMD-V, and a user in the `kvm` group.

```bash
./scripts/setup.sh          # install dependencies and check KVM access
./scripts/test.sh           # automated tests (boots the guest several times)
./run.sh                    # build + create disk + start the VM
./run.sh --dashboard        # same, with the live dashboard
```

Leave the VM with the guest command `halt`, or press **Ctrl-]** at any time.
A statistics report is printed when the VM ends.

---

## Using it

### Command line

```
./build/vmm [options] [guest.bin]
  -g, --guest FILE       guest binary to run (or give it as the last argument)
  -d, --disk FILE        disk image for the virtual disk (scripts/mkdisk.sh creates one)
  -m, --mem MiB          guest RAM size, 8..1024 (default 16)
  -s, --snapshot FILE    where snapshots are saved (default snapshot.vmsnap)
  -r, --restore FILE     resume a VM from a snapshot (guest binary not needed)
      --dashboard        live ncurses dashboard (needs a terminal of at least 80x24)
      --no-stats         do not print the statistics report on exit
      --stats-json FILE  also write the statistics as JSON
  -h, --help
```

`./run.sh` passes extra arguments through, for example `./run.sh --dashboard --mem 64`.

### The guest shell

The guest is a tiny 64-bit program (written in C, no OS, no libc). Its shell understands:

| Command | What it does |
|---|---|
| `help` | list the commands |
| `echo <text>` | print text |
| `info` | RAM size, disk size, VM exits so far, commands run |
| `disk info` | disk size |
| `disk write <n> <text>` | write text into sector *n* |
| `disk read <n>` | read sector *n* back (data persists in `images/disk.img`) |
| `memtest [pages]` | write and verify a pattern over guest RAM (fast) |
| `ps` | list tasks: ID, name, state, times scheduled (RUNS), work done |
| `spawn [name]` | start a background counter task |
| `kill <id>` | stop a background task |
| `sched demo [steps]` | three tasks take turns, one step each (round robin) |
| `memwalk [pages]` | touch pages one by one, slowly, so the heatmap visibly sweeps |
| `snapshot` | save the whole VM |
| `halt` | stop the VM |

### Dashboard keys

| Key | Action |
|---|---|
| any key | goes to the guest shell |
| **F2** | take a snapshot |
| **Ctrl-]** | quit the VM |

Heatmap colours: **red** = written within the last ~0.25 s, **yellow** < 1 s,
**green** < 3 s, **blue** = older, `.` = never written.

### Snapshots

```bash
./run.sh --dashboard             # ...work in the guest, then type 'snapshot' (or press F2)
# Ctrl-] to kill the VM
./scripts/restore.sh --dashboard # resumes exactly where the guest stopped
./scripts/snapshot.sh            # from another terminal: ask a running VMM to snapshot
./scripts/snapinfo.sh            # readable report of a snapshot file (CPU, memory, checksum)
```

A snapshot stores the vCPU state, the non-zero pages of guest RAM, the disk
device registers and a checksum. The disk image itself stays a separate host file.

---

## Architecture

```mermaid
flowchart LR
    subgraph USER["Host user space: the vmm process"]
        direction TB
        LOOP["Run loop<br/>KVM_RUN, then handle the exit"]
        SER["Serial UART<br/>0x3F8"]
        DSK["Paravirtual disk<br/>0x600"]
        PLT["Platform device<br/>0x620 .. 0x634"]
        STAT["Statistics"]
        SNAP["Snapshot / restore"]
        DASH["Dashboard thread<br/>ncurses"]
        LOOP --- SER & DSK & PLT
        LOOP --- STAT
        LOOP --- SNAP
        DASH -. reads .-> STAT
        DASH -. keys .-> SER
    end
    KVM["KVM (Linux kernel)<br/>/dev/kvm"]
    CPU["CPU with VT-x / AMD-V"]
    GUEST["Guest: 64-bit C shell"]
    FILE[("disk.img<br/>snapshot.vmsnap")]

    LOOP <-- "ioctl" --> KVM
    KVM <--> CPU
    CPU <--> GUEST
    DSK --- FILE
    SNAP --- FILE
```

```
   Guest (ring 0, 64-bit)          Host
 +-----------------------+   +-------------------------------+
 |  shell.c / lib.c      |   |  vmm  (user space)            |
 |  in/out instructions  |   |   run loop -> device models   |
 +-----------+-----------+   +---------------+---------------+
             | VM exit                       | ioctl(KVM_RUN)
             v                               v
 +-------------------------------------------------------------+
 |  KVM kernel module  --  runs the guest on the CPU (VT-x)    |
 +-------------------------------------------------------------+
```

### How it works

1. The VMM opens `/dev/kvm`, creates a VM, and maps ordinary host memory as the
   guest's physical RAM (`KVM_SET_USER_MEMORY_REGION`).
2. It creates one vCPU, builds a GDT and identity-mapped page tables in guest RAM,
   and sets the control registers so the guest **starts directly in 64-bit long mode**.
3. `KVM_RUN` executes guest code at full hardware speed until the guest does something
   the hardware cannot handle by itself, such as an `in`/`out` port instruction or `hlt`.
   That is a **VM exit**.
4. The VMM looks at *why* the guest stopped, emulates the device involved, and calls
   `KVM_RUN` again. Everything in this project is a case in that loop.

### Port map (guest-visible hardware)

| Ports | Device | Purpose |
|---|---|---|
| `0x3F8` to `0x3FF` | 16550-style serial UART | console; LSR at `0x3FD` (bit 0 = data ready, bit 5 = can send) |
| `0x600` | disk: sector | sector number |
| `0x604` | disk: buffer address | guest-physical address of the 512-byte buffer (DMA-style) |
| `0x608` | disk: command | write 1 = read sector, 2 = write sector |
| `0x60C` | disk: status | 0 = OK, otherwise an error code |
| `0x610` | disk: capacity | number of sectors |
| `0x620` | platform: RAM size | MiB |
| `0x624` | platform: exit counter | VM exits so far |
| `0x630` | platform: snapshot control | write 1 to request a snapshot |
| `0x634` | platform: snapshot status | 1 = saved, 2 = just restored, 3 = failed |

### Guest memory map

| Address | Contents |
|---|---|
| `0x0500` | GDT (null, 64-bit code, data) |
| `0x2000` / `0x3000` / `0x4000` | page tables: PML4 / PDPT / PD (2 MiB pages, identity-mapped) |
| `0x10000` | guest program (code, data, bss) |
| `2 MiB` up to `RAM - 2 MiB` | free area used by `memtest` / `memwalk` |
| top of RAM | stack (grows down; the VMM sets `RSP` to the end of RAM) |

### Threads

The **main thread** runs the vCPU. In dashboard mode a second thread owns the terminal
(keyboard input and all drawing). They share atomic counters, a mutex-protected console
buffer and a keyboard queue. Pressing Ctrl-] makes the dashboard thread signal the
main thread, which interrupts `KVM_RUN` so the VM stops immediately.

### Memory heatmap

With `--dashboard`, guest RAM is registered with `KVM_MEM_LOG_DIRTY_PAGES`. Four times
a second the dashboard calls `KVM_GET_DIRTY_LOG`, which returns (and clears) a bitmap of
the pages the guest wrote. Each page keeps an "age" counter that maps to a colour.
Writes made by the VMM itself (such as the disk transfer into the guest buffer) are not
tracked, only guest writes.

### Snapshot file format

`header ("MVMSNAP1", version, trigger, RAM size)`, then chunks `REGS SREG FPU_ MPST EVNT XCRS MSRS DISK RAM_ END_`.
RAM is stored sparsely (all-zero pages are skipped). `END_` holds an FNV-1a checksum of
every payload, so truncated or corrupted files are rejected. Before saving, the VMM
completes any half-finished port I/O (`immediate_exit` + `KVM_RUN`) so the saved CPU
state is consistent.

---

## Project layout

```
vmm/        the hypervisor (runs on the host)
  vmm.c       KVM setup, long-mode setup, run loop, CLI, platform device
  serial.c    UART emulation, keyboard handling
  disk.c      paravirtual disk
  stats.c     counters, report, JSON
  dashboard.c ncurses dashboard (console, stats, heatmap)
  snapshot.c  snapshot / restore
guest/      the program that runs inside the VM (shell, tiny libc, scheduler in sched.c)
  start.S     entry stub     linker.ld   memory layout
  lib.c       serial I/O, printf, line editor, string helpers
  shell.c     the mini shell
scripts/    setup.sh  build.sh  run.sh  mkdisk.sh  reset.sh  test.sh
            snapshot.sh  restore.sh  snapinfo.sh
run.sh      one-command launcher
```

## Testing

`./scripts/test.sh` builds everything, then checks: command-line handling, the guest
shell, disk persistence across VM restarts, the `--mem` option, snapshot and restore
(including state surviving a restore), and the statistics (via `--stats-json`).
It needs a working `/dev/kvm`.

## The guest scheduler

`guest/sched.c` is a small **cooperative round-robin scheduler** inside the guest. Every task
has its own 8 KiB stack and a saved stack pointer. `yield()` picks the next READY task after
the current one and calls `ctx_switch`, a few lines of assembly that push the callee-saved
registers, swap stacks and return into the other task. The shell is task 0 and yields while
it waits for a key, so background tasks run whenever you are idle. Tasks keep their state in
guest RAM, so they survive a snapshot and restore.

It is *cooperative*: a task runs until it yields. Preemption would need timer interrupts.

## Limitations and future work

- **Cooperative scheduling only.** Tasks switch when they call `yield()`. A timer interrupt
  would allow preemption.

- **One vCPU.** Multi-vCPU support needs one host thread per vCPU and locking in the devices.
- **No interrupts or timer.** The guest polls devices (this is why most exits are serial
  status reads). An in-kernel interrupt controller (`KVM_CREATE_IRQCHIP`) would remove that.
- **Disk is not virtio.** It is a simple custom device; virtio-blk would be the standard choice
  and would cut the number of exits per transfer.
- **Snapshots do not include disk contents**, pending keystrokes or the terminal contents.
- **No live migration**, but the snapshot format is a first step towards it.
- **Cannot boot Linux or another OS yet.** That needs a boot protocol (BIOS or Linux boot
  protocol), a memory map and more devices.

## References

- Using the KVM API (LWN): https://lwn.net/Articles/658511/
- Linux KVM API documentation: https://docs.kernel.org/virt/kvm/api.html
- kvm-hello-world: https://github.com/dpw/kvm-hello-world
