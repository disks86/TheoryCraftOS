# Hardware documentation

Reference documents for writing drivers without reading another driver's source. Each document describes one device family: its
registers, how they are accessed, the order things must happen in, the firmware it needs and the formats it consumes.

The documents are organised as `docs/Hardware/<Vendor>/<Device>.md`. A device that needs more room has companion files next to it,
named `<Device>.<Topic>.md` (for example `AdrenoA6xx.Registers.md`, a register table generated from the machine-readable register
database). Subsystems shared by several devices of one vendor (firmware loaders, display engines, video BIOS, shader instruction
sets) have a document of their own in the vendor's folder, and the device documents link to it.

## Where the facts come from

The documents were written from these source trees, read at these commits:

| Tree | Commit | Version |
|------|--------|---------|
| Mesa (`gitlab.freedesktop.org/mesa/mesa`, `main`) | `3a97c266f80c1b2851ef3390827b0e915b8802db` | 27.0.0-devel |
| Linux (`git.kernel.org`, `torvalds/linux`, `master`) | `21eda3ea57c561749b61dfd15776c6da0dd9dc74` | 7.4-rc7 |

Each document lists, under **Sources**, the files it was written from, so a statement can be checked or refreshed against a later
version. The documents state facts about the hardware (offsets, bit fields, values, sequences, formats) in their own words and
tables; they do not reproduce source code.

A statement that could not be confirmed from the sources is marked **(unverified)**, and each document ends with an **Open gaps**
section listing what it does not cover. Nothing here has been checked against real hardware unless the document says so.

## Scope

Every hardware GPU (and NPU) family that Mesa has a driver for, together with the Linux kernel driver that Mesa driver sits on.
Kernel-only display controllers, and hardware Mesa no longer drives (Radeon R100/R200, Intel i8xx 3D, NVIDIA before NV30 3D), are
out of scope except where a covered device shares their logic.

## Document template

Every device document uses these sections, in this order, leaving out only those that do not apply to the device:

1. **Scope and identification**: the chips covered; PCI IDs, device-tree compatibles, chip-ID registers and how to decode them;
   revisions and how they differ.
2. **Sources**: the Mesa and Linux files the document was written from.
3. **Hardware overview**: the blocks of the device and how they connect.
4. **Bus resources**: BARs and MMIO regions, interrupts, clocks, resets, regulators, power domains.
5. **Register reference**: every register a driver touches: offset, width, access, fields (bit range, meaning, values), reset
   value where known. Long tables go in a generated `<Device>.Registers.md`.
6. **Access patterns**: how registers are reached (direct, indexed/indirect, through a mailbox, forcewake or power gating first),
   required ordering, locking, delays, polling with timeouts.
7. **Initialization**: the ordered bring-up sequence, with every register write, value, wait and failure check.
8. **Firmware**: file names, container formats, how each image is validated and loaded, and the protocol spoken with it afterwards.
9. **Memory management**: address spaces, page-table and PTE formats, TLB flushes, buffer placement and tiling/layout rules.
10. **Command submission**: ring or queue layout, packet encodings, contexts and context switching, synchronisation, fences.
11. **Rendering and compute state**: the pipeline state the hardware consumes, draw and compute commands, texture and surface
    layouts, the shader instruction set and calling conventions (or a link to the vendor's ISA document).
12. **Display**: the display engine, if the same driver owns it: planes, pipes, encoders, PLLs, link training, hot plug.
13. **Video and other engines**: codecs, copy engines, NPUs.
14. **Interrupts**: sources, status/mask/ack registers, the handling order.
15. **Power, clocks, thermal, reset**: frequency scaling, power gating, suspend/resume, hang detection and recovery.
16. **Quirks and workarounds**: per chip and revision, with the condition that triggers each.
17. **Kernel-to-user interface**: the ioctls and parameters the Linux driver exposes, for reference when designing ours.
18. **Implementation checklist**: the order to bring a new driver up in, and what to test at each step.
19. **Open gaps**: what the document does not cover, and what is marked unverified.

## Index

See [Index.md](Index.md).
