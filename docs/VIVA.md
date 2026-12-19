# Viva questions and answers

Short answers you can say out loud. Know the *why* behind each one.

**1. What is a hypervisor / virtual machine monitor?**
Software that creates and runs virtual machines. Mine is a normal Linux process that uses KVM
(part of the Linux kernel) to run guest code on the real CPU. (People argue about whether KVM is
"type 1" or "type 2", because the host kernel itself becomes the hypervisor; I would just
describe how it works.)

**2. What is KVM and what does your program do versus the kernel?**
KVM is a kernel module that turns Linux into a hypervisor by using the CPU's virtualization
extensions (Intel VT-x, AMD-V). The kernel runs the guest's instructions on the CPU. My
program, running in user space, sets up memory and the vCPU and emulates the devices.
We communicate through `ioctl` calls on `/dev/kvm`.

**3. What is a VM exit?**
When the guest does something the hardware will not handle on its own, such as an `in`/`out`
port instruction or `hlt`, the CPU stops running the guest and returns control to the host.
`KVM_RUN` then returns to my VMM with the reason. I handle it and call `KVM_RUN` again.

**4. Emulation versus virtualization: what is the difference?**
In emulation (like a pure software emulator) every guest instruction is interpreted by software.
With hardware virtualization, almost all guest instructions run directly on the CPU at full
speed. Only the sensitive ones, like device access, cause exits. My project *virtualizes the CPU
and emulates the devices*.

**5. How does the guest get memory?**
My VMM allocates ordinary memory with `mmap` and tells KVM to treat it as the guest's physical
RAM. Because it is just memory in my process, I can read and write guest RAM directly. That
makes the disk transfer, the heatmap and snapshots simple.

**6. Why is the guest in 64-bit long mode, and how did you get it there?**
A real PC goes from real mode to protected mode to long mode, with firmware running each step.
A VMM can skip that: KVM lets me write the CPU state directly. I build a GDT with a 64-bit code
segment and identity-mapped page tables, then set `CR4.PAE`, `EFER.LME` and `CR0.PG`, so the
guest starts already in 64-bit mode.

**7. What are the page tables for?**
Long mode requires paging. I map each virtual address to the same physical address (identity
mapping) using 2 MiB pages, so the guest can use plain pointers.

**8. How does the serial port work?**
It emulates a 16550 UART at port `0x3F8`. The guest writes a byte to send it and reads the
status register (`0x3FD`) to learn whether it can send or whether a key has arrived. Each of
those is a VM exit that my code serves.

**9. How does the disk work?**
The guest writes a sector number and a buffer address to the disk's ports, then a command.
My VMM copies 512 bytes between the host file and guest RAM, which is the same idea as DMA. It
also checks the sector and address are in range, so a faulty guest cannot touch host memory.

**10. Why are there so many exits, and how would you reduce them?**
The guest polls the serial status register for every character. Real systems use interrupts
and paravirtual devices (virtio) that batch work, so far fewer exits are needed. That is my
main "future work" item.

**11. How does the memory heatmap work?**
I register guest RAM with `KVM_MEM_LOG_DIRTY_PAGES`. KVM then write-protects pages and records
which ones the guest writes. `KVM_GET_DIRTY_LOG` returns and clears that bitmap. I poll it four
times a second and colour each page by how long ago it was last written.

**12. How do snapshot and restore work?**
I save the vCPU registers (general, segment/control, FPU, MSRs, pending events), the non-zero
pages of guest RAM, and the disk device registers, plus a checksum. To restore, I load the RAM
and write the saved CPU state back with the matching `KVM_SET_*` calls, then call `KVM_RUN`.

**13. What is `immediate_exit` and why did you use it?**
At the moment of an I/O exit the CPU can be in the middle of the instruction. Saving registers
then could replay it or lose a value. Setting `immediate_exit` and calling `KVM_RUN` makes KVM
finish the pending I/O and return without running the guest, so the state I save is clean.

**14. What is not included in a snapshot?**
The disk image's contents (a separate host file), pending keystrokes and the terminal contents.
Also, I have one vCPU and no interrupt controller, which keeps the CPU state simple.

**15. How is it thread-safe?**
Two threads: the main one runs the vCPU, and the dashboard thread draws and reads keys. Shared
data is limited to atomic counters, a mutex-protected console buffer and a keyboard queue. To
quit, the dashboard thread sends a signal to the main thread, which makes `KVM_RUN` return.

**16. What would you add next?**
Interrupts and a timer (in-kernel interrupt controller), virtio-blk for the disk, multiple vCPUs
(one host thread each), and a boot path for Linux or another OS.

**17. How does this compare with QEMU?**
QEMU with KVM does the same job, with far more devices and features. Mine is a small, readable
version that shows the core mechanics: setup, the exit loop, device emulation, dirty tracking
and snapshots.
