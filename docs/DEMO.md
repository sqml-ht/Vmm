# Demo guide

A five-minute live demo, the checklist before it, and the plan if something breaks.

## Before you present (10 minutes earlier)

- [ ] Plugged into power; terminal font large (try 16 pt); window about 120x35 or full screen.
- [ ] `./scripts/test.sh` passes ("Failed: 0").
- [ ] `./scripts/reset.sh` run (clean disk, no old snapshot).
- [ ] `./run.sh --dashboard` started once to warm up, then quit with Ctrl-].
- [ ] A backup recording exists and is on the laptop (see below).
- [ ] Notifications turned off; no other VMs running.
- [ ] You have logged out and back in since joining the `kvm` group (access check passes).

## Script (about 5 minutes)

**1. Set the scene (30 s)**

> "Most projects here simulate an operating system. Mine is the layer underneath: a hypervisor
> that runs real code on the real CPU, using the Linux KVM interface."

Run: `./run.sh --dashboard`

**2. Show the dashboard (45 s)**

Point at the three panels: guest console, VM statistics, memory heatmap.

> "The guest is a 64-bit program I wrote in C. It has no OS and no libc. Every time it touches
> hardware, the CPU stops it and hands control to my code. That is a VM exit. The counter you
> see climbing is that."

Type `help`, then `info`, then `info` again.

> "The exit count went up just by printing text, because every character is a port write the
> VMM has to emulate."

**3. The heatmap (60 s)**

Type `memwalk 2000`.

> "This heatmap is real guest memory. KVM tells me which pages the guest wrote, four times a
> second. Red is the last quarter-second, then yellow, green and blue as it ages."

Wait for the sweep to finish, then type `memtest 1000`.

> "memtest runs at native speed, so it finishes in a blink, but the blue trail stays."

**4. The disk (45 s)**

Type `disk write 1 hello viva` then `disk read 1`.

> "The guest writes a sector number and a memory address to my virtual disk's ports. My VMM
> copies the data between guest RAM and a file on the host."

Point at the Disk line in the statistics panel.

**5. Snapshot and restore (90 s), the finale**

Type `snapshot`. Point at the footer message with the size.

> "That saved the CPU registers and every non-zero page of guest memory to a file."

Press **Ctrl-]**. Statistics print.

> "The VM is gone. Now I resume it."

Run: `./scripts/restore.sh --dashboard`

The guest prints "RESTORED from a snapshot". Type `info`.

> "Same session, same command counter. It continues exactly where it stopped."

**6. Close (30 s)**

> "What it can't do yet: multiple CPUs, interrupts, virtio, or boot another OS. Those are the
> next steps. What it shows is how a hypervisor actually works: the VM exit loop, device
> emulation, memory tracking and state capture."

## If something goes wrong

| Problem | Do this |
|---|---|
| Dashboard looks garbled | Press Ctrl-], run `reset` in the terminal, start again. |
| "Terminal too small" | Enlarge the window or lower the font size. |
| `/dev/kvm` permission error | Log out and back in; check `groups` shows `kvm`. |
| Restore fails | Say so plainly, and play the recorded demo for that part. |
| Everything fails | Play the backup recording and talk over it. |

## Recording a backup

Record the whole demo once, on the same laptop, before presenting.

**Terminal recording** (works well with the dashboard, small files):
```bash
sudo apt install asciinema
asciinema rec demo.cast        # run the demo, then type exit
asciinema play demo.cast       # replay it anywhere
```

**Video** (easiest for slides): use the screen recorder built into Ubuntu
(Ctrl+Alt+Shift+R on GNOME, or the Screenshot tool) and record the terminal window.

## Tips

- Practise twice, with a timer. Three minutes of live demo plus talking is enough.
- If asked "why does the VMM use 99% of the time?": the shell is idle, waiting for a key, so
  the VMM is waiting in `poll()`. Run `memwalk` first if you want busier numbers.
- Say what you did not build before someone asks. It reads as understanding, not weakness.
