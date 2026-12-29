# NVIDIA Kepler (NVE0, GK104-GK208B): state of the driver unit

The unit `src/Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler` (manifest `Driver.unit`, name `NvKepler`, namespace
`hardware::nv_kepler`) will drive the discrete Kepler GPUs of table 1.1: GK104, GK106, GK107, GK110, GK110B, GK208B and GK208 (GK20A
belongs to the Tegra unit and is refused here). It is written from [docs/Hardware/Nvidia/NVE0Kepler.md](../../Nvidia/NVE0Kepler.md) and
its companions (GrInit, GrContext, Methods3D, MethodsOther, PciIds, Video, MemoryReclock). It is built for every kernel image
(`arch: all`: the cards sit on PCIe on every architecture), so it uses no floating point. **It has never run on hardware**; everything is
checked against register models written from the same document.

Implementation pass 1 is done: the generated tables (GrInit, GrContext, PciIds), the chip description with every per-chip fact of the
document, identification and the crystal strap, the early bring-up of 7.1 and 7.3 (endianness, PRIV ring timing, PCIe speed, extended
tags, MC enable and interrupt masks, leaf disarm and re-arm, unit reset, MSI re-arm), fuses and speedo, the PRIV ring interrupt, PTIMER
(7.4 step 1, alarm interrupt) and the L2 cache side of 7.4 step 4 (unit counts, tag RAM sizing and base, LTC init, CBC clear, ZBC L2
tables, L2 flush/invalidate, LTC interrupt). The unit is a library so far: it has no `register` line until the registration (U) exists.

Implementation pass 2 is done: the generated method and QMD constants (A3), the PBUS interrupt (B8), the PGRAPH unit counts and the
PBDMA probe (B9), the FB BLCG lists (C6), PGOB off through the Falcon unit (G1), the PGRAPH init steps 1-23 of 7.5 with the table
loaders, ICMD port and method injector (G3), the idle wait (G4), floorsweeping, tiles, zcull and SM IDs (G5), the PGRAPH ZBC tables
(G6), the register side of the golden context (G8 steps 1-4 and 7), the buffer and attribute-distribution registers with the mmio list
builder (parts of G2 and G9), the software method SET_SHADER_EXCEPTIONS, the whole PGRAPH interrupt of 14.4 (I2), and PGRAPH BLCG and
ELCG (K4). Everything that needs a channel, a firmware or another unit's service (B1, B5, C3-C5, C12, C13, D, E, G7, the rest of G2, G8
and G9, H, J, M) is still open.

Implementation pass 3 is done: the PTOP engines and the PMC dispatch of both leaves (B5, I1), the RAM probe, the FB init steps 3.2-3.4
and the BAR bind through MemoryAndFifo (C3, C5, part of C12), the PFIFO bring-up (D1), the whole PFIFO interrupt of 14.3 with PBDMA and
MMU-fault handling and ENGINE_STATUS (D3), the copy-engine interrupt (E2), and the sensor, fan, tachometer and PWM-voltage part of K2.
The unit now also needs the MemoryAndFifo unit. Still open: channels and runlists (D2) and everything that needs them (C12 page tables,
C13, E1, G2, G7-G9, H), the VBIOS-dependent parts (B1, C4, K1, the rest of K2), display (J), recovery and power management (I4, I5, K5,
K6), video (L1) and the registration (M).

Implementation pass 4 is done: instance memory (the 1 MiB-aligned heap, bootstrapped through PRAMIN, then reached through BAR2, which
maps the heap linearly) with the BAR1 and BAR2 page tables built in VRAM (C12), the channel VM with per-mapping compression tags and
the CBC clear on allocate and free (C13), channels, TSGs and runlists with the empty runlists of 7.8 step 6, the USERD area in BAR1,
RAMFC, preempt and the GPFIFO submission (D2), and the KEPLER_DMA_COPY_A encoder with a copy and semaphore release run end to end on
the models (E1). Open: everything that needs a firmware or another unit's service (B1, C4, F2, G7, the rest of G2, G8 and G9, H, J,
K1, the rest of K2, K5, K6, L1), recovery and the remaining interrupt sources (I4, I5) and the registration (A9, M).

Implementation pass 5 is done: FECS/GPCCS load and start with NVIDIA's images through `NvFalconGr` (G7), the golden context on a
temporary channel with steps 5, 6, 8 and 9 (G8), the global buffers mapped into each channel's VM (G2) and the per-channel context with
its mmio list and header (G9), all in `NvKeplerGrEngine`; and `NvKeplerDevice`, the whole bring-up of 7 and 18 in order (identify,
the posted test, PRIV ring, PCIe, PTOP, MC, PBUS, PTIMER, VRAM, FB, LTC and tag RAM, instance memory with BAR1/BAR2, PFIFO, PGOB,
PGRAPH with or without the context firmware, the sensor), undone completely on every failure, with the PMC dispatch serviced by
`poll()`. Open: the PCI registration that creates `NvKeplerDevice` (A9, M1), devinit of an unposted board (B1), and the rest as listed.

Implementation pass 6 is done: the PCI registration (A9, M1: `NvKeplerRegistration.cpp`, `register: hardware::nv_kepler::register_nv_kepler`,
five die ranges, the BAR walk of section 4, `NvKeplerInstance` as `IDriverInstance` and `IGpuProbe` with an MSI line on x86-64 or
polling elsewhere, one mutex around the device and a threaded test also run under TSan), the channel error recovery of 15.7 with the
context-switch-timeout MMU-fault trigger and the BAR rebind of 14.3 (I5, `NvKeplerRecovery.cpp`), and the GPIO/AUX interrupt of 14.5
(I4, `NvKeplerGpio`). Suspend and resume are a full stop and start (part of K6). Open: everything that needs the VideoBios unit (B1, C4,
K1, the rest of K2, K5), the PMU program (F2), the upper graphics interface (H1-H3), display (J), video (L1) and the uAPI (M2).

Review pass 7 (independent reviewer): the posted test of 7.2 now uses the VideoBios unit's `posted_state` (0x02240c bit 1 with the VGA
CRTC 0x00 / 0x1a fall-back when a display engine exists; a third `needs:` line), and the PCIe link speed change of 15.1a is written
(`nvk_pcie_set_speed`, K5), and the device applies ELCG when clock gating is on and undoes it at stop (15.5, 15.8 step 5). The VideoBios, DisplayEvo and ShaderIsa units of wave 1 all exist and are finished, so B1 (devinit), C4,
K1, the rest of K2, J1/J2 and H2 are no longer blocked by a missing unit: they are open work of this unit, not gaps (see the checklist).

Wave 2, implementation pass 1: the VBIOS side through the VideoBios unit. `NvKeplerVbios` shadows the image (PRAMIN, PROM, ACPI _ROM,
or a platform copy) and parses BIT, the init and memory tokens, P pointers, DCB, CCB, GPIO and connector tables and the RAMCFG slot;
`nvk_devinit` runs the boot scripts and the output (IED) scripts of an unposted board, forced on resume after a power cut (B1, the
devinit part of K6); `nvk_ram_init` runs the gk104 rammap scripts and uploads the GDDR5 training patterns (C4); `NvKeplerClock`
reads, computes and programs the eight clock domains in the seven stages of 15.1 (K1); `NvKeplerVolt` chooses the voltage mode and sets
and reads GPIO VID and PWM voltage (K2); `NvKeplerDevice::set_performance_level` ties them together (perf entry, boost, voltage map with
speedo and temperature, voltage up before and down after the clocks, PCIe speed); and `NvKeplerUapiDevice` answers GETPARAM through
MemoryAndFifo's uAPI (M2). New tests: `NvKeplerVbiosTest` (`tests/FakeNvKeplerVbios.hpp`, a synthetic Kepler image built with the
VideoBios unit's `FakeNvVbiosImage.hpp`), `NvKeplerClockTest`, `NvKeplerVoltTest`; `NvKeplerDeviceTest` covers devinit, RAM init,
levels and GETPARAM in the bring-up.

Wave 2, implementation pass 2: the compute launch of 11.7 (H1, `NvKeplerComputeMethods`): the compute class bring-up per channel, the
QMD 00_06 builder, SEND_PCAS and the indirect grid patch through a copy channel, run end to end on the models (`NvKeplerComputeTest`).

Wave 2, implementation pass 3: suspend and resume with every software object kept (K6): the instance heap saved through BAR2 and
PRAMIN and restored in the order that brings BAR2 back, the channels preempted, unbound and rebound in their places, PGRAPH restarted with
the golden image kept, and the driver instance keeping the device across the sleep with fall-backs to a full stop and a fresh start.

Wave 2, implementation pass 4: the PMU transport (F2, `NvKeplerPmu`: 8.3's boot through the Falcon unit's legacy PMU, the queues,
the interrupt of 8.3 "Receiving" from the routing word, MEMX scripts and the training result) and the video falcons (L1 bring-up,
`NvKeplerVideo`: 8.4 steps 1-7 with both firmware forms, the 5.6 init values, the interrupt, shutdown and the per-channel context of
10.3), both started by `NvKeplerDevice` after PGRAPH with their PMC bits enabled only while they run, stopped at suspend and stop and
booted again at resume. New tests: `NvKeplerPmuTest`, `NvKeplerVideoTest`, `NvKeplerDeviceAuxTest` with an independent falcon and
PMU-program model (`tests/FakeNvKeplerFalcon.hpp`).

Wave 2, implementation pass 5: the VBIOS half of the display (part of J1): `NvKeplerDisplayBios`, the `INvEvoBios` the DisplayEvo unit
asks for, answering from NvKeplerVbios's tables (DCB outputs with the unused entries left out and eDP from the connector table, GPIO,
CCB, the IED scripts of a mode set with their head, OR and link context and the strictly-below clock rule, the VPLLs through the PLL
limits table with the GF100 writes, LVDS panel data from the flat-panel strap, the DAC load values, the DP table's info, scripts,
link-compare list and drive levels), and a check of the Kepler facts of section 12 against the DisplayEvo unit (J2 part): the class
numbers of every Kepler chipset, the GK104 HDMI form, and the HDMI enable / infoframe / GCP / ACR / control / disable sequence on all
four heads at 0x690000 + head x 0x400. New tests: `NvKeplerDisplayBiosTest` (`tests/FakeNvKeplerDisplayVbios.hpp`, a synthetic image
with every display table, with a single-bit flip of each table byte and truncated copies) and `NvKeplerHdmiTest`. The display
bring-up itself (instance block, core channel, the display device, PDISP interrupt and hot-plug) is still open.

Wave 2, implementation pass 6: the display bring-up (J1, J2, `NvKeplerDisplay`): instance block, sync and push buffers in the instance
heap, the RAMHT and ctxdmas, `NvEvoEngine` and the core channel, capabilities, outputs, supervisor and interrupt handling, the scanout
through BAR1, `NvEvoOutputEngine` and `NvEvoDisplayDevice` with the firmware's heads taken over, hot plug from the DCB connectors,
started and stopped by `NvKeplerDevice` (PDISP dispatch, GPIO edges, suspend, resume, stop) and offered by `NvKeplerInstance::display()`.
The unit now also needs the DisplayEvo unit (a fourth `needs:` line). New test: `NvKeplerDisplayTest`. Open: the 3D class and shader
binaries (H2), the upper graphics interface (H3) and the video decode protocol (L3).

## Checklist

Derived from section 18 and from every other section of the document, in bring-up order. `[x]` = implemented and tested by a host test,
`[ ]` = not done yet, `[gap]` = cannot be done, with the cause under "Open gaps".

### A. Tables and identification (1, 4, 11.1, 16; companions GrInit, GrContext, PciIds, Methods3D, MethodsOther)

- [x] A1 `generate_tables.py` writes `NvKeplerGrTables.hpp` from GrInit.md and GrContext.md: every init, PGRAPH BLCG and FB BLCG
      block (310 rows), every context block (1796 rows: hub, GPC, zcull, TPC, PPC, icmd, method defaults with their class), and each
      chip's lists in the document's order; the script refuses to write when a count or a list reference does not match
- [x] A2 the same script writes `NvKeplerPciIds.hpp` from PciIds.md: 121 device IDs with their die range and envytools flag, 17
      subsystem-specific names, the five HDMI audio function IDs
- [x] A3 method and QMD constants of Methods3D.md and MethodsOther.md generated by the same script into `NvKeplerMethods.hpp`: KEPLER_A
      and KEPLER_B 3D, GPFIFO A/B, KEPLER_COMPUTE_A/B, 0xa040/0xa140, 0xa0b5, and 0x902d from NVC0Fermi.MethodsOther.md (Kepler keeps
      Fermi's 2D class); the B classes are their base with the Added / Removed / Changed tables applied; 1818 methods with every field
      and named value, arrays as functions of their indices; QMD 00_06 fields of both compute classes (226); the script stops on a
      count mismatch, an unknown base method or a malformed row
- [x] A4 chip description from the chipset (table 1.1, block-version table, 7.5, 7.8, 10.1, 11.1, 11.2, 12, 15.4, 16): die, name, family,
      firmware prefix, GR/FIFO/PMU builds, every class number, channel count and mask, TSG, MC variants (UNK260, GK20A interrupt
      layout), DPCD auto-mode, FB variant, PBDMA timeout write, PPCs per GPC, bundle CB size, token limit, GPM FIFO depth, FECS
      exception configuration, SM tweaks, golden-context 0x419eb0 bit 12, 0x419f78 clear, SM and SPA versions, CWD counters, the 15.4
      PRIV workaround values, the per-chip pack lists
- [x] A5 identification (1.2, 7.1): BOOT_0 chipset and revision, card-type group, all-ones = device lost, GK20A refused
- [x] A6 crystal strap (1.2): 13.5 / 14.318 / 27 / 25 MHz from strap bits 6 and 22; all-ones refused
- [x] A7 product names: device ID plus subsystem override, die range check against the identified chip
- [x] A8 firmware names (8.1): `nouveau/<prefix>_<name>` and the unprefixed form, bounded output buffer
- [x] A9 `PciMatch` table and the PCI driver description for the registry: class 0x03, vendor 0x10de, the five die ranges (GK107
      0x0fc0-0x0fff, GK110 0x1000-0x103f, GK104 0x1180-0x11bf, GK106 0x11c0-0x11ff, GK208 0x1280-0x12bf) as aligned masks, with
      `static_assert`s that every `kNvKeplerPciIds` row lies in its die's range; name "nv-kepler", kind Gpu, priority 1

### B. Early bring-up (7.1-7.3, 5.1, 5.8, 15.2, 15.6; checklist 1-4)

- [x] B0 BOOT_1 endianness switch (1.2): write 0x01000001 when non-zero, then it must read 0; device lost otherwise
- [x] B1 posted test and devinit (7.2) through the VideoBios unit (`NvKeplerVbios.cpp`): the image is shadowed with `choose_shadow`
      (PRAMIN, PROM, ACPI _ROM, a platform copy), BIT opened, the init, memory and P tokens, DCB, CCB, GPIO, connector tables and the
      RAMCFG slot parsed; `nvk_devinit` takes the posted test (`posted_state`), and on an unposted board (or forced) runs the boot
      scripts with `NvVbiosScriptInterpreter` (the VGA, GK104 GPIO and bit-bang I2C hosts), then the IED output scripts, inside
      `NvVbiosPreInit` (VGA unlock and lock). The device runs it after identification: device lost fails the start; no image or no
      script table on an unposted board is refused as "devinit: no VBIOS image: no firmware"; a failing script as "devinit: boot
      scripts: bad firmware". A posted board without an image is still driven (nothing in it is needed for the bring-up). Tested in
      `NvKeplerVbiosTest` (sources, truncation and bit flips, out of memory, dead device, every step) and `NvKeplerDeviceTest`
- [x] B2 PRIV ring timing (7.3): the seven read-modify-writes of the low 18 bits, in order
- [x] B3 PCIe (7.3, 15.1a): version 2 test (0x02241c bit 0), speed controls (0x08c1c0 bit 2), cap / max / target decode, raise the
      advertised cap (with 0x02241c bit 7) and the target to the maximum, never lower; bad encodings refused
- [x] B4 PCI extended tags (7.3): 0x80 bit 8 when advertised, else clear 0x41c bits 6:5
- [x] B5a MC (7.3, 14.1): PMC_ENABLE = all ones read back, leaf masks cleared then set, both leaves enabled; disarm/re-arm; unit
      reset and enable (15.6) with read-backs; MSI re-arm by byte write to PCI 0x68
- [x] B5 PTOP (5.3, 7.1 step 4) through the MemoryAndFifo unit's decoder (`nvk_ptop_read`): GR, CE0-CE2 (also the instanced type
      0x13), MSVLD, MSPDEC, MSPPP, MSENC with base, runlist, engine id, PMC interrupt and enable bit and MMU fault id; other types
      counted and ignored, duplicates dropped, a truncated last chain kept as such; refused (BadState) when GR is missing or not on bit
      12, when an engine's interrupt bit is a fixed source of table 5.1a or shared, or a reset bit is PFIFO's or PMU's fixed bit
- [x] B6 fuses (15.2): fuse window with both enables saved, set and restored; speedo (0x122634 = 0, fuse 0x3a8, 0x122634 = 0x41)
- [x] B7 PRIV ring interrupt (14.2): status words, hub/ROP/GPC error records bounded by the station counts, acknowledge and 2 s wait
- [x] B8 PBUS init and interrupt (14.2): status & enable, the no-response / PRIV ring / timeout faults decoded from 0x9084 (address bits
      23:2, write bit) and 0x9088, 0x9084 cleared, acknowledged; any other pending bit masked off in 0x1140 (see decisions)
- [x] B9 PBDMA count (7.6: 0x204 all ones, read back, old value restored) and the unit counts of 7.5 discovery and 7.6: GPCs, ROPs,
      TPCs per GPC, zcull banks, PPC TPC masks, checked against this unit's limits

### C. Timer, memory, LTC, MMU and BARs (7.4, 9; checklist 5)

- [x] C1 PTIMER (7.4 step 1): numerator/denominator/multiplier for a 31.25 MHz tick from any crystal (16-bit coefficients, 8-bit
      multiplier), programming order, time load high-then-low, torn-read retry of the 64-bit time
- [x] C2 PTIMER alarm and interrupt (14.2)
- [x] C3 VRAM size and heaps through the MemoryAndFifo unit's detector (`nvk_vram_detect`): per-FBP sums over enabled FBPAs, linear
      and mixed boards (upper heap at lcomm + 0x2_0000_0000, neither compressible nor scanout), the 256 KiB and 1 MiB reservations
- [x] C4 gk104 RAM init (7.4 step 3, `nvk_ram_init`): the RAMCFG strap (0x101000) picks the rammap entry, its scripts run through
      `gk104_run_rammap_scripts` with the interpreter, then the GDDR5 training patterns are uploaded with `gk104_upload_training`
      (DDR3, other and unknown memory types skip training, as the document's reference does); a missing slot or bad table is
      BadFirmware, a missing rammap pointer NoFirmware, 0x10f65c all ones device lost. The device runs it before the FB init when an
      image is loaded; a failure refuses the start as "RAM init: <status>". Tested in `NvKeplerVbiosTest` (the exact write order of the
      GDDR5 path) and `NvKeplerDeviceTest`
- [x] C5 FB init 7.4 steps 3.2-3.4 (`nvk_fb_init`): flush page 0x100c10 (256-byte aligned, below 2^40), the FB BLCG list when clock
      gating is on, the big-page bit 0x100c80 bit 0 (128 KiB default, 64 KiB on request) through `nvmf_set_flush_page` / `nvmf_mmu_setup`
- [x] C6 FB BLCG lists (15.5): `nvk_fb_blcg` writes the gk104 or gk110 list (GK208 uses gk110's); the FB init sequence (C5) calls it
- [x] C7 LTC unit counts (7.4 step 4.1, 7.6): partitions minus disabled ones, slices per LTC, device-lost and bad-state refusals
- [x] C8 tag RAM (9.7): tag count with the 2^17 / 2^16 cap and 64 rounding, alignment, margin, size, base
- [x] C9 LTC init (7.4 step 4.3): 0x17e8d8, 0x17e000, tag base, 128 KiB big-page bit, in order
- [x] C10 CBC clear (7.4 step 4.4) with one 2 s budget across every LTC and slice
- [x] C11 L2 flush and invalidate (5.7)
- [x] C12 BAR1/BAR2 (7.4 step 5, 9.1, 9.2, 9.5): the bind and unbind (`nvk_bar_bind`: instance block PDB and limit, 0x001704/0x001714 =
      0x80000000 | block >> 12, bit 30 for a halved BAR2, two flushes of 0x070000, Timeout) and `NvKeplerInstmem`: a heap aligned to
      1 MiB; its first MiB written through the PRAMIN window (0x001700 = heap >> 16) to hold the BAR2 instance block and the page
      tables that map the whole heap linearly from BAR2 offset 0; then BAR2 bound and every later object reached through it; the BAR1
      instance block and its page tables from the heap; BAR TLB invalidate (type 5, 0x100cb8/0x100cbc, the two 0x100c80 waits) after
      each change; BAR1 mappings of VRAM in 4 KiB pages (`bar1_map`, `bar1_unmap`, `bar1_view`); every object and table given back at
      stop; Timeout, OutOfMemory and BadArgument paths tested on GK104, GK110 and GK208 with both big-page sizes
- [x] C13 compression tags per mapping (9.3, 9.7): `NvKeplerTagPool` over MemoryAndFifo's tag allocator, tags counted from the
      mapping rounded up to 128 KiB (one per 64 KiB or 128 KiB big page, 9.3), the CBC clear of the range on allocate and on free
      (0x17e8cc/0x17e8d0/0x17e8c8 = 4, the per-slice poll), the PTE tag field; tags only for VRAM in big pages with a compressed kind,
      either the mapping's own or an object's (first tag = object tag + offset >> 17); released after the TLB invalidate on unmap

### D. FIFO and channels (7.8, 10; checklist 7, 8)

- [x] D1 PFIFO bring-up (7.8) through `nvmf_gk104_fifo_init` (`nvk_fifo_init`): PBDMA probe and mask, per-PBDMA INTR_STALL / INTR_0 /
      INTR_1 enables, GK208's TIMEOUT 0x000f4240, 0x002a04, USERD base 0x10000000 | BAR1 >> 12, 0x002100 / 0x002140 = 0x7fffffff, the
      PTOP engines; the two documents' channel counts cross-checked (`nvk_memfifo_chip`). Step 6 (empty runlists) is D2
- [x] D2 channels and TSGs (10.1-10.6): `NvKeplerFifoManager` (7.8 steps 4 and 6: the USERD area of channels x 512 bytes mapped
      through BAR1 and named in 0x002254, two runlist buffers per engine runlist, every runlist committed empty), runlist submit
      (0x002270/0x002274, 10 s wait on 0x002284 + rl * 8 bit 20), preempt of a channel or a TSG (0x002634, 10 s), block and fault clear,
      TSGs with their header word (count, timeslice timeout and scale, id) on GK110 and GK208 and refused on GK104, the runlist rebuilt
      with TSGs in id order and their channels first, then plain channels; `NvKeplerChannel`: instance block, RAMFC (table 10.2, all
      words), the channel VM (9.4), GPFIFO ring and push buffer mapped in it, the USERD slot cleared through BAR1, bind, enable, runlist;
      destroy in the order disable, preempt, runlist, unbind, free, with a preempt or runlist timeout keeping the channel's memory until
      a later destroy succeeds; engine context pointers (10.3); submission with the GPFIFO entry of 10.6, the BAR flush and GP_PUT, the
      push buffer reused after the host drained it (2 s wait); every bad argument refused before anything is written, out-of-memory
      undone
- [x] D3 PFIFO, PBDMA and MMU-fault interrupts (14.3, `nvk_fifo_intr`, written from the Kepler table): BIND_ERROR with code names,
      PIO_ERROR, SCHED_ERROR (CTXSW_TIMEOUT to the receiver), CHSW_ERROR written back, FB_FLUSH_TIMEOUT, LB_ERROR, DROPPED_MMU_FAULT,
      MMU_FAULT per unit (decoded by MemoryAndFifo, names cross-checked against 14.3's tables; BAR1/BAR2 re-bind requested, IFB
      0x001718 rewritten), PBDMA (software method, fatal mask 0xc67fe000, METHOD0 = 0x80600008, INTR_0 and INTR_1 acknowledged, the
      0x0025a0 bit written), RUNLIST and non-stall events; unnamed bits masked and acknowledged; ENGINE_STATUS with the owner rule of 5.4a

### E. Copy engines (13.1, 14.6; checklist 9)

- [x] E1 copy engines (13.1): bring-up is their PMC_ENABLE bit only (7.9, done in B5a); `NvKeplerCeMethods` writes the 0xa0b5
      stream (SET_OBJECT, physical targets, offsets, pitches, line length and count, remap, block-linear surfaces, semaphore, LAUNCH_DMA
      with every field) and refuses each launch-error condition of 13.1 before writing; a group that does not fit is taken back whole.
      `NvKeplerCeTest` runs a channel on CE0's runlist end to end: a three-line pitch copy with a four-word semaphore release and the
      host fence (semaphore release and NON_STALL_INTERRUPT), then a one-word IADD release, executed by an independent host and
      copy-engine model (`tests/FakeNvKeplerHost.hpp`) and checked by the CPU (bytes, semaphore words, GP_GET)
- [x] E2 CE interrupts (14.6, `nvk_ce_intr`): status & enable, BLOCKPIPE / NONBLOCKPIPE, LAUNCHERR code read and +0xf14 cleared,
      every pending bit acknowledged, the launch-error names of 13.1

### F. PMU (8.3, 14.5; checklist 10)

- [gap] F1 PMU program: no NVIDIA Kepler PMU firmware interface is published and nouveau's is its own design (see Open gaps)
- [x] F2 PMU falcon reset and load of a supplied image, queues, MEMX transport through the Falcon unit (`NvKeplerPmu.cpp`,
      `NvKeplerPmuEngine`): boot steps 1-8 of 8.3 through `NvFalconLegacyPmu` (0x10a014 = 0xffff and the 0x10a04c idle wait only when
      PMC_ENABLE bit 13 is set, the bit-13 reset, the 0x10a10c & 0x6 scrub wait, DMEM then IMEM with a tag every 64 words, DMACTL / ENTRY
      / CPUCTL, 0x10a4d0 then 0x10a4dc, 0x10a010 = 0xe0), every failure leaving 0x10a014 = 0x60; sending and calls (mutex owner 1, the
      full queue at tail == head ^ 8 as Timeout, other processes' messages to a sink); the interrupt of 8.3 "Receiving" with pending =
      0x10a008 & 0x10a01c & ~(0x10a01c >> 16) (the memory fault with and without 0x10a16c bit 31, the message drain under owner 2 with
      0x10a004 = 0x40, the debug print, everything else acknowledged); MEMX INFO / script under owner 3 / EXEC with merged WR32s and WAIT and
      DELAY on their own and no VBLANK on Kepler; the training result of step 6; shutdown 0x10a014 = 0x60. `NvKeplerDevice` boots it when
      the configuration carries a program (`pmu_code`, `pmu_data`), enables PMC bit 24 only then, services it from `poll()`, stops it at
      suspend and stop and boots it again at resume; a program that does not boot leaves the device running (`pmu_status()`). Tested in
      `NvKeplerPmuTest` and `NvKeplerDeviceAuxTest`. No program exists to give it (F1)

### G. PGRAPH (7.5-7.7, 8.2, 11; checklist 11)

- [x] G1 PGOB off (15.4): GK104 family checks fuse 0x31c bit 0 itself (the Falcon unit's fuse window differs, R1), then
      `nv_falcon_pgob` with the chip's PRIV workaround values; GK110/GK208 the 0x0205xx table; poll timeouts counted
- [x] G2 PGRAPH discovery and the global buffers per channel (11.2): the counts, the buffer sizes (page pool, bundle CB, attribute CB),
      every buffer register with its alignment and range checks (`nvk_gr_write_buffers`); the buffers allocated once in VRAM (page
      aligned) and mapped into each channel's VM, page pool and bundle privileged, attribute CB not (`nvk_gr_map_buffers`)
- [x] G3 the PGRAPH init of 7.5, steps 1-23, in order: FIFO access off, MMU scratch, idle wait, BLCG, the per-chip init packs, ZBC,
      zcull, GPC/TPC/ROP interrupt enables, the FECS exception configuration for NVIDIA's or nouveau's firmware, SM tweaks, FIFO access
      on; refusals for bad scratch addresses and a failing idle wait. Step 24 (FECS/GPCCS start) is G7
- [x] G4 idle wait (7.7): 0x400700 with PMC_ENABLE bit 12, 0x40060c and the engine's context-switch bit; 2 s; device lost on all ones
- [x] G5 floorsweeping, screen tiles, zcull and SM IDs (11.6): row offset, tile map, SM numbering, zcull init, the seven floorsweep
      steps with the ROP mapping and alpha/beta tables (see decisions)
- [x] G6 ZBC tables, PGRAPH side (11.8): the default colours and depths, every other entry with format 0, colour and depth writes
- [x] G7 FECS/GPCCS load and start through `NvFalconGr` with NVIDIA's `fuc409c/d`, `fuc41ac/d` files (8.2): names with the chip
      prefix first, then without; `NoFirmware` naming the missing file; an image too large for IMEM/DMEM is `BadFirmware`; MC_UNK260
      around the uploads except GK208; the size queries (context, zcull, PM) with the watchdog
- [x] G8 golden context (11.5): steps 1-4 (front-end power, FECS reset, the SCC RAM init and the unit enables), step 5 (a temporary
      channel with a privileged 0x80000 + context-size buffer and the GR pointer at +0x80000), step 6 (BIND_POINTER and the header
      words), step 7 (the context lists, ICMD bundles with GO_IDLE waits, method defaults, the 0x419eb0 tweak, the floorsweep and buffer
      registers, restore on failure), step 8 (WFI_GOLDEN_SAVE, 0x409b00 bit 31 cleared) and step 9 (the image copied out, the channel
      destroyed); the golden image is kept across a restart while the context size stays the same
- [x] G9 per-channel context (`NvKeplerGrContext`): the mmio list builder (`NvKeplerMmioList`, overflow refused) with the buffer and
      attribute distribution registers of 11.3 in a privileged 0x1000 buffer; the context from the golden image with the NVIDIA-firmware
      header words (0xf4, 0xf8, 0x10 pair count, 0x14/0x18 list VA, 0x1c-0x2c); bound as the channel's GR context; destroy only after the
      channel is gone; and the software method 0x1528 (10.9, `nvk_gr_software_method`, called from the PGRAPH interrupt)

### H. Compute and 3D (11.4, 11.7, 11.9; checklist 12)

- [x] H1 compute launch (11.7, `NvKeplerComputeMethods.cpp`): SET_OBJECT with the chip's compute class (0xa0c0 / 0xa1c0) on a
      PGRAPH subchannel; the per-channel set-up of step 1 in the document's order (TEMP_ADDRESS, NON_THROTTLED and THROTTLED A/B/C with
      scratch / SM count rounded down to 0x8000 and MAX_SM_COUNT 0xff, the 0xff << 24 and 0xfe << 24 windows, CODE_ADDRESS, the chip's
      SPA version (optional), on GK110+ the 64 CWD counters 63..0 with VALUE 0x380 and SERIALIZE); the QMD 00_06 of step 2 with every
      field the step names plus the semaphore releases, bank mapping, sampler index, throttled and the high local size, each value
      checked against its field width and the limits (grid Y/Z and block 1-65535, shared memory rounded to 0x100 within the 16/32/48
      KiB split, eight constant buffers of at most 64 KiB, 256-byte aligned); SEND_PCAS_A / SEND_SIGNALING_PCAS_B = 3 and SERIALIZE
      (step 3); the indirect grid of step 4 patched by two copy-engine copies (8 bytes to QMD + 48, 4 bytes to QMD + 54) whose second
      releases a semaphore the compute channel acquires. Tested in `NvKeplerComputeTest`: every QMD bit at the table's positions,
      every refusal with nothing written, GK104 and GK110 set-up streams, full push buffers taken back whole, and end to end a
      compute channel on PGRAPH's runlist and a copy channel on CE0's run by `FakeNvKeplerHost` (which now records the QMD a
      compute launch schedules), the indirect launch held at its acquire until the copy engine patched the grid
- [ ] H2 3D class bring-up, clear and draw; shader backend through the ShaderIsa unit (SM30/SM35)
- [ ] H3 `IGraphicsDevice` on top of channels, copy, compute and 3D

### I. Interrupts and recovery (14, 15.7; checklist 6, 13)

- [x] I1 PMC dispatch of both leaves (14.1, table 5.1a, `nvk_pmc_dispatch`): disarm with read-back, INTR & INTR_MASK per leaf, each
      unit's bits (fixed table bits and PTOP engine bits) to its handler in a fixed order, a unit without a handler and a bit nobody owns
      taken out of INTR_MASK, re-arm, MSI re-arm; the INTR_MASK values of 7.3 step 4 (`nvk_pmc_sources`). GK208 uses the same layout
- [x] I2 PGRAPH interrupt (14.4): trapped method, class and channel; NOTIFY, ILLEGAL_MTHD with SET_SHADER_EXCEPTIONS handled, ILLEGAL_CLASS,
      DATA_ERROR with names, FECS for both firmwares (mailbox decode and watchdog for nouveau's), front-end traps (DISPATCH, M2MF,
      CCACHE, UNK6, MACRO with PC and opcode, SKED and the others), GPC traps down to ROP-in-GPC, unit 0x1028, TPC (TEX, MP, SM warp
      and global errors), ROP traps per ROP; bits nobody names reported and acknowledged; at most 48 events, the rest still
      acknowledged; FIFO access on at the end
- [x] I3 LTC interrupt (14.2): per pending LTC and slice, status read and written back, names of every bit
- [x] I4 FB, GPIO/AUX, thermal, PMU and display sources (14.2, 14.5): GPIO (both line halves, edges per line kept for the display
      side) and AUX handled, status & enable written back (`NvKeplerGpio`); PTHERM is polled as 14.5 says; PFB has no status registers
      in any source (nouveau only reports it), so it stays masked in INTR_MASK (14.1: only handled sources are enabled); PDISP is
      unmasked while the display runs (J1); the PMU (bit 24) and the video engines are enabled while they run (F2, L1)
- [x] I5 recovery (15.7, 14.3 steps 2-4): channel error recovery in 15.7's order (runlist blocked, the channel or its whole TSG
      disabled and taken off, preempt, the runlist's PBDMAs idle, every engine of the runlist that holds the owner and is busy,
      faulted or switching reset through PMC_ENABLE, runlist rewritten, fault cleared, runlist allowed, update waited for), PGRAPH
      initialised again and FECS restarted after a PGRAPH reset; the context-switch timeout's fault trigger (0x2a30) with SCHED_ERROR
      masked until the triggered fault arrives; the BAR1/BAR2 rebind with two flushes; triggered by fatal PBDMA errors, MMU faults and
      context-switch timeouts from the device's dispatch

### J. Display (12; checklist 14)

- [x] J1 GF119-style EVO bring-up and modeset through the DisplayEvo unit, Kepler class numbers (`NvKeplerDisplay`): the VBIOS side
      (`NvKeplerDisplayBios`, now also the hot-plug GPIO index of a connector); the chipset identified through DisplayEvo (EVO2 with
      ctxdmas, else Unsupported); the 64 KiB instance block (64 KiB aligned), the 4 KiB core sync buffer and the 4 KiB core push
      buffer allocated in the instance heap through `NvKeplerInstmem`, written through BAR2 and flushed; `NvEvoInstance` with the
      RAMHT and the three GF119 ctxdmas (SYNCBUF 0xf0000000 over the sync buffer, VRAM 0xf0000001 over all VRAM, the framebuffer
      0xfb000000 over the scanout) bound for the core channel; `NvEvoEngine` init (INST, supervisor interrupts, the head/DAC/SOR
      counts, no heads: Unsupported); the core channel's user area and push buffer, DMA started, the notifier and GET_CAPABILITIES
      read into DisplayEvo's caps; the outputs, the supervisor stage and sink and `NvEvoIrq`; the boot state; the scanout (32 MiB, else
      16 or 8 MiB, 1 MiB aligned in [first VRAM heap start, tag RAM)) mapped through BAR1 and cleared; `NvEvoOutputEngine` with its
      parts (CCB links, DDC EDID source, the VBIOS output list) and `NvEvoDisplayDevice` taking over the heads the firmware lit. Every
      DCB connector with a hot-plug pin is watched by `NvEvoHotplug`. `NvKeplerDevice` starts it after the auxiliary engines
      (`NvKeplerDeviceConfig::display`, on by default in `NvKeplerInstanceOptions`), unmasks PDISP (0x04000000) only once it runs,
      dispatches PDISP to `NvKeplerDisplay::interrupt` (`NvEvoIrq` fast path and pump) and the GPIO edges of `NvKeplerGpio` to
      hot plug (connectors looked at again, or a takeover tried again when nothing was lit), stops it at suspend (PDISP masked first),
      starts it again at resume and its abandon path, and stops it first at stop. A display that cannot start (no VBIOS: NoFirmware;
      no outputs, switched off: Unsupported; a timeout) leaves the GPU running without it; only DeviceLost and OutOfMemory fail the
      device. `NvKeplerInstance::display()` offers the `IGraphicsProcessingUnit`. Tests: `NvKeplerDisplayTest` (FakeNvEvoDisplay
      with an EVO2 method model, VRAM and BAR1 model and the real instance memory: objects, RAMHT walk, INST, ctxdma words compared
      with DisplayEvo's encoder, push word, the methods, caps, the 1920x1080 takeover, scanout fall-backs, hot plug, PDISP and a lost
      device, the failure at each allocation, a stuck VBIOS, a stuck core channel, unanswered caps, BAR1 refusing, bad configs, and
      the whole device on FakeNvKeplerBoard with a board-side EVO2 core model that finds the sync buffer through INST, RAMHT and the
      ctxdma: PDISP in INTR_MASK, the dispatch, the HPD edge, suspend and resume, stop; switched off, no VBIOS, no engine)
- [x] J2 HDMI infoframes (0x690000 block), audio function IDs: the 0x690000 block of section 12 checked against DisplayEvo's GK104
      form on all four heads (AVI with its five words, the vendor frame in the generic block, the GCP clearing AV mute, the ACR word of
      table 12a, the control inside 0x401f007f written last, the disable, every refusal; `NvKeplerHdmiTest`); the audio function IDs
      are generated (`kNvKeplerHdmiAudioIds`); the mode set that writes them is DisplayEvo's `NvEvoOutputEngine`, now run by J1

### K. Power, clocks and thermal (15; checklist 15)

- [x] K1 clocks (15.1, `NvKeplerClock.cpp`): reading every domain (VCO A/B with fN, the 0x137000 PLLs, the source and post dividers,
      the 0x132000 memory PLL), the choice for a wanted frequency (the exact sources 27/100/108 MHz, the source divider, the post
      divider, the PLL search with the VBIOS PLL limits and the reference read from 0x137120/0x137140, the better of divider and PLL),
      and the seven programming stages with their masks (switch to the bypass, disable the PLLs, program, wait for lock (2 s), switch
      back, enable, post dividers). `NvKeplerDevice::set_performance_level` drives a perf entry (P v0x40) with its boost limits; the
      memory clock is kept (K3). Tested in `NvKeplerClockTest` (hand-computed frequencies and the exact write list, lock timeout, stuck
      select, dead device) and `NvKeplerDeviceTest`
- [x] K2 thermal, fans, voltage (15.2): the sensor set-up gated by fuse 0x1a8 with the 20 ms settle, the temperature, the PTHERM
      shutdown, the fan PWM unit of a GPIO line and its enable, PWM 0/1 and the PTHERM PWM, the tachometer (`NvKeplerTherm`); and
      `NvKeplerVolt.cpp`: the mode chosen from the VBIOS voltage table and the DCB GPIO functions (PWM when the table is a PWM table
      and VID_PWM exists, a mismatch reported otherwise, GPIO VID), GPIO VID set (smallest voltage at or above the wish among the VIDs
      whose bits have a GPIO, lines driven and latched) and get (lines sensed, ranged or entry maps), PWM set and get, and the
      level's voltage from the voltage map with speedo and temperature, raised before and lowered after the clocks. Tested in
      `NvKeplerVoltTest`. The threshold interrupts stay out: the document marks them untested on Kepler (section 19)
- [gap] K3 memory reclock (15.3): needs MEMX, which needs a PMU program (F1)
- [x] K4 clock gating (15.5): PGRAPH BLCG lists (init step 5), ELCG on (bits 15:8, 0x020288/0x02028c, bits 7:0) and off per engine;
      with `clock_gating` the device turns ELCG on for every engine PTOP lists after PGRAPH and puts it back to RUN (0x54) at stop
      before the MC leaves are disarmed (15.8 step 5), tested in `NvKeplerDeviceTest`
- [x] K5 PCIe link speed change (15.1a, `nvk_pcie_set_speed`): the wanted speed limited to the cap (0x08c1c0 bits 17:16) and the
      link-control target (config 0xa8), nothing written when the link (config 0x88 bits 19:16) is already there; then 0x08c040: 500 ms
      wait for LTSSM idle and directive normal, target speed (bits 19:18) and the current width (bits 22:20) written until they read
      back, directive = change speed, 500 ms wait, link status checked; ten attempts, then the current speed written back and Timeout.
      The GP106-only steps (ASPM through XVE 0x150, XP_DL_MGR safe timing) are left out (the document marks them unconfirmed on
      Kepler, section 19). Tested in `NvKeplerBootTest` (raise, lower, cap and target limits, x8/x4 widths, no training, stuck LTSSM,
      no speed controls, device lost). Nothing calls it yet: a speed change belongs to a performance-level change (K1)
- [x] K6 suspend and resume (15.8), with every software object kept: `NvKeplerDevice::suspend` waits for every PTOP engine to be idle
      (ENGINE_STATUS, 2 s) and for PGRAPH (7.7), disarms both leaves, then `NvKeplerFifoManager::suspend` (`NvKeplerSuspend.cpp`,
      nvgpu's steps 2 and 5 as the document recommends): every live channel disabled, preempted (a TSG once) so FECS saves its context,
      its runlist submitted without it (one update per runlist), then every bound channel unbound (CHAN_INST = 0); PGRAPH's falcons
      released (`NvKeplerGrEngine::suspend`, the 8.11 reset); PMU interrupts masked (0x10a014 = 0x60) and the PTHERM shutdown writes;
      `NvKeplerInstmem::suspend` copies the heap outside the bootstrap area through BAR2 (the three PGRAPH global buffers of 11.2 left
      out as "contents lost"), unbinds BAR2, copies the bootstrap area (BAR2's block and tables) through PRAMIN, unbinds BAR1; devinit
      is marked for the next start; ELCG back to RUN and the leaves disarmed. A failing step (busy engines, a preempt or runlist update
      that never finishes, no system memory for the copy, a flush timeout, no PRAMIN window) starts the units already stopped again and
      the device keeps running. `resume` runs 7.2-7.4 step 1 again (devinit forced), checks the chip, VRAM size, LTCs and PGRAPH units
      are the same, redoes the RAM and FB init, the LTC init with the same tag base and a CBC clear of every tag, restores the instance
      memory (bootstrap area through PRAMIN, BAR2, the rest through BAR2 with the lost objects zeroed, flush, BAR1), runs 7.8 steps 1-5
      again and binds, enables and lists every channel in its old place, initialises PGRAPH in full and restarts FECS/GPCCS with the
      golden image kept. A failure stops the device. `NvKeplerInstance` keeps the device across the sleep (line detached, MSI off, PCI
      command put back; on resume decoding and bus mastering back on and the BARs checked), falls back to a full stop when the device
      refuses ("suspended, state lost: ...") and to a fresh start when the kept state cannot be resumed. Channel calls (create, submit,
      bind_context, destroy) are refused while suspended. Tested in `NvKeplerInstmemTest` (a heap wiped between suspend and resume, the
      restore order checked by the VRAM model resolving BAR2 through the restored tables, every refusal), `NvKeplerChannelTest` (TSG
      and plain channels, a preempt timeout undoing the suspend, a recovered channel not rebound), `NvKeplerDeviceTest` (a GR channel
      with its context and a copy channel surviving a wiped heap and continuing; busy engines, out of memory, another chip, a dead
      device) and `NvKeplerRegistrationTest` (two sleeps with the state kept, the state-lost fallback, an unposted board refused).
      Compression tags are cleared at resume: the compressed surfaces they described were in VRAM, which the memory manager above this
      unit saves and restores itself (an uncompressed copy). nvgpu's cancelling of completion-notifier work has no counterpart here
      (this unit runs no such work).

### L. Video (13.2, 8.4; checklist 16)

- [x] L1 MSVLD/MSPDEC/MSPPP bring-up through `NvFalconLegacyEngine` (`NvKeplerVideo.cpp`): 8.4 steps 1-7 with the files of 8.1
      (`nouveau/nvXX_fucYYY` as a self-bootstrapping image copied into instance memory 256-byte aligned, flushed, and fetched with 0x618 =
      0x114, 0x11c = 0, 0x110 = address >> 8, 0x114 = 0, 0x118 = 0x6610; else the `d` / `c` pair through the PIO ports with the rest of
      DMEM zeroed), the boot-ROM wait of a secret falcon below version 4, the start of step 6 and the 5.6 values (+0x010 = +0x01c =
      0xfff2), PTOP's PMC_ENABLE bit required set, the interrupt of 8.4 / 14.6 (routed bits, the channel from +0x050, halt and engine
      bits, all acknowledged), shutdown (+0x048 &= ~3, +0x014 = all ones) and the 256-byte per-channel context mapped non-privileged with
      its pointer at 0x270 / 0x250 / 0x260 (10.3, `NvKeplerVideoContext`). `NvKeplerDevice` starts every engine PTOP lists when the
      firmware is there (`video_status()`, `video_missing()` otherwise), enables its PTOP interrupt bit only then and services it from
      `poll()`; stopped at suspend and stop, started again at resume. Tested in `NvKeplerVideoTest` and `NvKeplerDeviceAuxTest`. Only
      the falcon models have run this; NVIDIA's decode firmware is not available here (open gap)
- [ ] L3 the decode protocol of NVE0Kepler.Video.md (the VP5 method interface, picture parameters, bitstream and slice buffers, the
      MSVLD / MSPDEC / MSPPP submission order) on video channels with `NvKeplerVideoContext`; belongs with the upper interface (H3)
- [gap] L2 MSENC: no source describes its methods or firmware protocol

### M. Registration and user interface (17)

- [x] M1 `NvKeplerRegistration.cpp`, `IDriverInstance` (`NvKeplerInstance`), probe of the PCI function (BARs sized with decoding off and
      restored, memory decoding and bus mastering on, BAR0 lent or mapped, PRAMIN/BAR1/BAR2 windows mapped), `register` line; MSI on
      x86-64 through `PciMsi`, polling where no message line exists; one `kernel::Mutex` around the device, the fast interrupt routine
      lock-free
- [x] M2 nouveau uAPI GETPARAM values (17, `NvKeplerUapi.cpp`): `NvKeplerUapiDevice` implements `INvMemFifoUapiDevice` and calls
      `nvmf_uapi_getparam`: vendor 0x10de, the PCI device ID, bus type 2, FB_SIZE the VRAM size, AGP_SIZE 0, CHIPSET_ID, GRAPH_UNITS
      GPCs | TPCs << 8 | ROPs << 32, PTIMER_TIME (all ones is Enodev), VRAM_BAR_SIZE the BAR1 size, VRAM_USED the tag RAM and the
      instance heap; Enodev while the device is not running. Tested in `NvKeplerDeviceTest`. The other ioctls belong to the user
      interface layer above (H3)

## Parts

| Section of the document | File | Host test | State |
|---|---|---|---|
| Companion tables (GrInit, GrContext, PciIds, Methods3D, MethodsOther, Fermi 2D) | `generate_tables.py` writing `NvKeplerGrTables.hpp`, `NvKeplerPciIds.hpp`, `NvKeplerMethods.hpp` | `NvKeplerTablesTest`, `NvKeplerMethodsTest` | complete |
| 1, 4, 8.1, 10.1, 11.1, 12, 15.4, 16 (chip facts) | `NvKeplerChip.hpp/.cpp`, `NvKeplerStatus.hpp`, `NvKeplerRegisters.hpp` | `NvKeplerChipTest` | complete |
| 7.1, 7.3, 14.1 (MC), 14.2 (PRIV ring, PBUS), 15.1a (link speed), 15.2 (fuses, speedo), 15.6 | `NvKeplerBoot.hpp/.cpp` | `NvKeplerBootTest` | complete against the register model |
| 5.1, 5.3, 7.1 step 4, 7.3 step 4, 14.1 (PTOP engines, PMC dispatch) | `NvKeplerEngines.hpp/.cpp` | `NvKeplerEnginesTest` (`tests/FakeNvKeplerPtop.hpp`) | complete against the register model |
| 7.4 step 1, 14.2 (PTIMER) | `NvKeplerTimer.hpp/.cpp` | `NvKeplerTimerTest` | complete against the register model |
| 7.4 steps 2, 3.2-3.4, 5 (RAM probe, FB init, BAR bind) | `NvKeplerFb.hpp/.cpp` (on MemoryAndFifo) | `NvKeplerFbTest` | complete against the register model |
| 7.2, 7.4 step 3 (VBIOS, devinit, gk104 RAM init) | `NvKeplerVbios.hpp/.cpp` (on VideoBios) | `NvKeplerVbiosTest` (`tests/FakeNvKeplerVbios.hpp`) | complete against the register model and a synthetic image |
| 15.1 (clocks) | `NvKeplerClock.hpp/.cpp` | `NvKeplerClockTest` | complete against the register model; memory clock kept (K3) |
| 15.2 (voltage) | `NvKeplerVolt.hpp/.cpp` | `NvKeplerVoltTest` | complete against the register model |
| 17 (GETPARAM) | `NvKeplerUapi.hpp/.cpp` (on MemoryAndFifo) | `NvKeplerDeviceTest` | complete against the models |
| 7.4 step 5, 9.1, 9.2, 9.5 (instance memory, BAR1 and BAR2 page tables) | `NvKeplerInstmem.hpp/.cpp`, `NvKeplerViewRegisters.hpp` | `NvKeplerInstmemTest` (`tests/FakeNvKeplerVram.hpp`) | complete against the VRAM and register models |
| 9.2-9.4, 9.7 (channel VM, compression tags) | `NvKeplerVm.hpp/.cpp` | `NvKeplerVmTest` | complete against the VRAM and register models |
| 7.8 steps 4 and 6, 10.1-10.6 (channels, TSGs, runlists, submission) | `NvKeplerChannel.hpp/.cpp` | `NvKeplerChannelTest` | complete against the VRAM and register models |
| 13.1, 10.7, 10.8 (KEPLER_DMA_COPY_A) | `NvKeplerCeMethods.hpp/.cpp` | `NvKeplerCeTest` (`tests/FakeNvKeplerHost.hpp`) | complete against the models |
| 7.4 step 4, 5.7, 9.7, 11.8 (L2), 14.2 (LTC) | `NvKeplerLtc.hpp/.cpp` | `NvKeplerLtcTest` | complete against the register model; per-mapping tags open (C13) |
| 5.4, 7.8, 14.3 (PFIFO bring-up and interrupt, ENGINE_STATUS) | `NvKeplerFifo.hpp/.cpp` (on MemoryAndFifo) | `NvKeplerFifoTest` | complete against the register model |
| 13.1, 14.6 (copy-engine interrupt) | `NvKeplerCopy.hpp/.cpp` | `NvKeplerCopyTest` | complete against the register model |
| 7.5, 7.6, 11.2, 11.3, 11.6 (PGRAPH counts, floorsweeping, buffers, mmio list) | `NvKeplerGrTopology.hpp/.cpp` | `NvKeplerGrTopologyTest` | complete against the register model; per-channel buffer mapping open (G2) |
| 7.5 steps 1-23, 7.7, 11.5 steps 1-4 and 7, 11.8 | `NvKeplerGrInit.hpp/.cpp` | `NvKeplerGrInitTest` | complete against the register model |
| 7.5 step 24, 8.2, 11.2, 11.3, 11.5 steps 5, 6, 8, 9 (FECS/GPCCS, golden context, per-channel context) | `NvKeplerGrEngine.hpp/.cpp` (on Falcon) | `NvKeplerGrEngineTest` (`tests/FakeNvKeplerFecs.hpp`) | complete against the VRAM, register and FECS models |
| 7, 14.1, 18 (the device bring-up, PMC dispatch, performance levels) | `NvKeplerDevice.hpp/.cpp` | `NvKeplerDeviceTest` | complete against the models |
| 10.9, 14.4 (PGRAPH interrupt) | `NvKeplerGrIntr.hpp/.cpp` | `NvKeplerGrIntrTest` | complete against the register model |
| 15.4, 15.5 (PGOB, BLCG, ELCG) | `NvKeplerPower.hpp/.cpp` (on Falcon) | `NvKeplerPowerTest` | complete against the register model |
| 5.9, 15.2 (sensor, fans, tachometer, PWM voltage) | `NvKeplerTherm.hpp/.cpp` | `NvKeplerThermTest` | complete; threshold interrupts left out (K2) |
| 14.3 steps 2-4, 15.7 (recovery) | `NvKeplerRecovery.cpp` (members of `NvKeplerFifoManager`), `NvKeplerInstmem::rebind`, `NvKeplerDevice` | `NvKeplerRecoveryTest` | complete against the VRAM, register and FECS models |
| 5.8, 14.5 (GPIO and AUX interrupt) | `NvKeplerGpio.hpp/.cpp` | `NvKeplerGpioTest` | complete against the register model |
| 4, 17 (PCI function, registration, driver instance) | `NvKeplerPci.hpp/.cpp`, `NvKeplerInstance.hpp/.cpp`, `NvKeplerRegistration.cpp` | `NvKeplerRegistrationTest`, `NvKeplerInstanceThreadTest` (`tests/FakeNvKeplerBoard.hpp`) | complete against the PCI, register and interrupt models |
| 11.7 (compute launch, QMD 00_06) | `NvKeplerComputeMethods.hpp/.cpp` | `NvKeplerComputeTest` (`tests/FakeNvKeplerHost.hpp`) | complete against the models |
| 15.8 (suspend and resume with the state kept) | `NvKeplerSuspend.cpp` (FIFO side), `NvKeplerInstmem` (heap save and restore), `NvKeplerGrEngine::suspend`, `NvKeplerDevice`, `NvKeplerInstance` | `NvKeplerInstmemTest`, `NvKeplerChannelTest`, `NvKeplerDeviceTest`, `NvKeplerRegistrationTest` | complete against the VRAM, register and FECS models |
| 8.3, 14.5 (PMU boot, queues, interrupt, MEMX) | `NvKeplerPmu.hpp/.cpp` (on Falcon), `NvKeplerDevice` | `NvKeplerPmuTest`, `NvKeplerDeviceAuxTest` (`tests/FakeNvKeplerFalcon.hpp`) | complete against the falcon and PMU-program models; no program to load (F1) |
| 5.6, 7.9, 8.4, 10.3, 13.2, 14.6 (video falcon bring-up, interrupt, context) | `NvKeplerVideo.hpp/.cpp` (on Falcon), `NvKeplerDevice` | `NvKeplerVideoTest`, `NvKeplerDeviceAuxTest` | complete against the falcon and VRAM models; decode protocol open (L3) |
| 12 (display VBIOS tables: DCB, GPIO, CCB, IED, VPLL, LVDS, DAC load, DP) | `NvKeplerDisplayBios.hpp/.cpp` (on VideoBios, for DisplayEvo) | `NvKeplerDisplayBiosTest` (`tests/FakeNvKeplerDisplayVbios.hpp`) | complete against a synthetic image |
| 12 (class numbers, the 0x690000 HDMI block) | DisplayEvo's `NvEvoChip`, `NvEvoHdmi` | `NvKeplerHdmiTest` | checked |
| 12 (display bring-up, core channel, takeover, modeset, PDISP, hot plug) | `NvKeplerDisplay.hpp/.cpp` (on DisplayEvo), `NvKeplerDevice`, `NvKeplerInstance` | `NvKeplerDisplayTest` | complete against the EVO2 and VRAM models |
| 11.4, 11.9, 15.3 | none yet | none | open (checklist) |
| Upper interface (`IGraphicsDevice`) | none yet | none | open (H3) |

Tests share `tests/FakeNvKeplerCheck.hpp` (CHECK, chip descriptions, the BAR0 model size) and `tests/FakeNvKeplerPtop.hpp` (a PTOP table
encoded from 5.3's field layout, independently of the MemoryAndFifo decoder), `tests/FakeNvKeplerVram.hpp` (VRAM with the PRAMIN, BAR2
and BAR1 windows resolved the way 9.1 and 9.5 describe them, and a page-table walker written from 9.2's tables) and
`tests/FakeNvKeplerHost.hpp` (the host's GPFIFO fetch, method decode and semaphores, and the 0xa0b5 pitch copy). The unit needs the Falcon unit (PGOB) and the MemoryAndFifo
unit (PTOP decoder, FIFO init, fault decode, VRAM probe, flush page, big-page setup, BAR binding) and the VideoBios unit (the posted
test, the VBIOS tables) and the DisplayEvo unit (the display engine, J1): four `needs:` lines.

## Never run on hardware

Nothing in this unit has run on a Kepler board. The sequences are checked only against register models written from the same
document, so a misreading of the document would be repeated in both. The decisions below are this unit's reading where the document
leaves room; each is the first thing to confirm on a board:

- BOOT_1 must read 0 after the swap write, otherwise the device is treated as lost.
- Posted test: 0x02240c reading all ones is a lost device (checked before `posted_state`, which would read bit 1 as set).
- PCIe: the cap and target are only raised; nothing is done when 0x08c1c0 bit 2 (speed controls) is clear.
- MSI re-arm is one byte write at PCI 0x68 (section 6's rule against sub-word accesses is for BAR0 registers).
- LTC count: 0x022438 minus the bits of 0x022554 below that count (the document leaves FBP and FBPA masks close together).
- CBC clear: one 2 s budget for all slices, not 2 s each.
- PBUS: only the three fault bits are decoded and acknowledged; any other pending bit is masked off in 0x1140 so it cannot storm.
- PGRAPH interrupt: a bit the document does not name is reported as `Unknown` and acknowledged.
- Floorsweeping: the document leaves these open, and the unit follows the Linux driver (read only to settle the fact, not copied):
  the zcull 0x418980 words cover 32 tiles in four words and use only tiles below the TPC total; the tile map is a stable sort by TPC
  count that stops at the TPC total; alpha/beta gives all TPCs of a PPC to one side (gk104 algorithm), one word per four GPCs; the TPC
  total must be below 32 (the ROP mapping's shift loop), which every Kepler part meets (GK110: 15).
- PGOB on the GK104 family: the fuse is read with both fuse-window enables (15.2) before the Falcon unit's sequence runs.
- PTOP: an engine whose PMC interrupt bit is one of table 5.1a's fixed sources, or that shares its bit with another engine, makes the
  table BadState (the dispatch could not tell the sources apart). A GR record without the interrupt field gets PGRAPH's bit 12.
- PMC dispatch: a pending unit whose handler answers "no handler" and a bit no unit owns are taken out of that leaf's INTR_MASK (14.1:
  only handled sources stay enabled). The MSI re-arm is written only when something was pending (a shared INTx/MSI that was not ours
  is left alone).
- FIFO init: the write order is MemoryAndFifo's 7.8 (0x002a04 before the per-PBDMA loop); NVE0Kepler.md 7.8 lists 0x002a04 after it.
  The two are independent registers; the test checks MemoryAndFifo's order.
- PFIFO interrupt: written here, not taken from MemoryAndFifo's GF100-TU10x handler, because that handler differs from NVE0Kepler.md
  14.3 in three places (see integration request R3). A PBDMA bit for a PBDMA the probe did not find is only acknowledged.
- PWM limits: the PTHERM PWM divider and duty are 13 bits (5.9); PWM 0/1 take any value below the latch bit 31 (the document gives no
  width).
- Instance memory: the PRAMIN window (0x001700) stays on the heap's first MiB for the driver's life; nothing else in the unit moves it.
  BAR1 maps VRAM in 4 KiB pages only (see the next point).
- Large and small pages in one page directory entry: NVE0Kepler.md 9.2 says a large-page entry of 0x2 makes the GPU ignore the small
  page entries (fault), and 0 makes it use the small table; MemoryAndFifo's walker writes 0x2 meaning "use the small table" (R4). To
  stay correct under either reading, the channel VM gives small pages the lower half of its 40-bit space (from 0x20000 up to 2^39) and
  big pages the upper half, so no directory entry ever covers both sizes.
- Compression tags: tags are counted from the mapping rounded up to 128 KiB, then one per big page (9.3), not by MemoryAndFifo's
  `tags_for` (R5); an object's tags at an offset start at its first tag + (offset >> 17) for both big-page sizes, as 9.3 writes it.
- Channels: the bind (0x800000) is written before the runlist field (0x800004 read-modify-write), MemoryAndFifo's order;
  NVE0Kepler.md 10.1 lists the read-modify-write first. Both are written before the enable bit.
- Runlist and preempt waits are 10 s, from NVE0Kepler.md 10.4 and 10.5; MemoryAndFifo uses 2 s. The runlist entries are written here
  (channel: word 0 = id; TSG header: count << 26 | timeout << 18 | scale << 14 | 0x2000 | id), not from MemoryAndFifo's TSG flag (R2).
- A channel whose preempt or runlist update times out is left as it is (still bound, still holding its memory, or taken off the
  runlist but kept); a later destroy finishes the job. Nothing the hardware may still read is ever given back.
- Concurrency: `NvKeplerInstmem`, `NvKeplerVm`, `NvKeplerFifoManager` and `NvKeplerChannel` take no locks; `NvKeplerInstance` holds one
  `kernel::Mutex` around the whole device (start, stop, the deferred interrupt work, the temperature read, counters), and the fast
  interrupt routine only reads PMC_INTR and disarms without it. `NvKeplerInstanceThreadTest` runs a reader thread against 300
  interrupts serviced on a real deferred-work thread; it also passed under `-fsanitize=thread` (built by hand from
  `driver_units.py test-command`). When the upper interface (H3) lets several threads submit, channel submission goes through the
  same lock or gets its own.
- PCI: BARs are sized with memory decoding off and the BAR and command registers restored; BAR0 must be at least 16 MiB, BAR1 is the
  VRAM aperture and BAR2 is the first memory BAR after it (reported at index 3 on 64-bit BARs). BAR1 is mapped up to 256 MiB and BAR2
  up to the 32 MiB instance heap.
- Interrupts: an MSI message line only on x86-64 (`PciMsi` is built only into that image); elsewhere, or when no line can be
  attached, the instance polls the PMC dispatch from `service()`, which the temperature read calls. PMC_INTR reading all ones is
  handled as device lost ("device lost" status, no further register access).
- Suspend and resume: suspend is the full stop and resume the full start; a board that reads as not posted after resume is refused
  until devinit (B1) exists.
- Recovery: an engine is reset when its ENGINE_STATUS names the recovered channel or TSG (ID, or NEXT_ID while loading) and it is
  busy, faulted or switching; an idle engine whose last owner was the channel is left alone. The runlist is written once without
  waiting, the fault cleared and the runlist allowed, and only then is the update waited for (a blocked runlist may not finish its
  update). A channel in a TSG takes the whole TSG with it. A preempt or PBDMA timeout is noted and the recovery goes on, since the
  engine reset ends both. A recovered channel stays off the runlist and refuses submission until it is destroyed. At most 16
  recoveries are queued per interrupt pass; more are counted as dropped. PGRAPH is initialised again and FECS restarted after any
  PGRAPH reset; if that fails the device keeps running without PGRAPH and `status()` says so.
- Context-switch timeout: each engine that is busy and switching gets the fault trigger 0x100 | fault id, with its runlist blocked
  around the write and SCHED_ERROR (0x2140 bit 8) masked until the triggered fault arrives; then the trigger is cleared, the interrupt
  enabled again, and the engine's owner recovered.
- PMU: the boot, queues and MEMX are the Falcon unit's code; 8.3 and Falcon.md 7.7 / 8.9 give the same sequence. The interrupt is
  computed here from the routing word (0x10a01c), as 8.3 writes it, because the Falcon unit's PMU service uses the interrupt mask
  (0x10a018) instead; the two agree when the program routes every enabled bit to the host. 8.3 step 2's read-back of 0x000200 after the
  reset is not made (the Falcon unit's reset is a read-modify-write without a further read). The PMC_ENABLE read-back has no consequence
  for the PMU's state. TRAIN commands in a script are not offered (the Falcon unit keeps them for the GT215 firmware; the gk104 reclock
  script does not use them); the training result is read with INFO(TRAIN). A device's PMU program must stay valid while the device
  exists (`NvKeplerDeviceConfig::pmu_code`). A PMU that fails to boot is not fatal: the device runs without it.
- Video falcons: a video engine is started only when PTOP lists it and its PMC_ENABLE bit (PTOP's, else the Falcon unit's fixed one)
  reads set; nothing is written before the firmware is found. The self-bootstrap copy stays allocated while the engine runs. A missing
  or failing video engine is not fatal; only a lost device or no memory for the engine object ends the start.
- GPIO: edges are acknowledged and handed to the display's hot plug; the hot-plug lines enabled are those of the DCB connector table
  (`NvKeplerDisplayBios::hotplug_index`: the lowest pin of the connector's hot-plug mask).
- Display (`NvKeplerDisplay`): the instance block, sync and push buffers live in the instance heap (VRAM reached through BAR2), so the
  engine reads them where the driver wrote them; the scanout is VRAM below the tag RAM, mapped through BAR1 with kind 0 (pitch) and
  cleared. Only the core channel is created; base, overlay and cursor channels are not, since the display device scans out the core
  surface. Vblank and exception events of `NvEvoIrq` are counted (`interrupts()`) and an all-ones status is a lost device; nothing
  else consumes them yet. A takeover that finds no lit head leaves the display running and tries again at the next hot-plug edge.
- Copy engine: requests that would raise LAUNCHERR (13.1) are refused before writing; a remapped line counts pixels, so its bytes on
  each side are pixels x components x component bytes. Reductions are allowed on one-word semaphores only.
- PGRAPH contexts: the context size from FECS must be non-zero (a zero answer is the query's `Timeout`), 4 KiB aligned and at most
  4 MiB (`BadFirmware` otherwise). Only the NVIDIA-firmware path is built (nouveau's own falcon programs may not be copied). The
  global buffers are page aligned and rounded to 4 KiB. A restart keeps the golden image when the size is unchanged and refuses a new
  size while contexts are alive. A context is destroyed only after its channel (`BadState` before).
- Device: an unposted board is posted with the VBIOS boot scripts; without an image it is refused (`NoFirmware`, "devinit: no VBIOS
  image") before anything but the VGA lock is written. On resume devinit is forced when an image is loaded and its `resume_action` is
  Post. A loading failure other than device lost and out of memory leaves the board without an image.
- Clocks: the source-divider path (dsrc 3) keeps the current VCO select bit 8, so a domain never switches VCO behind the PLL's back;
  the fN term is summed in 16 bits as the register is; 27000 kHz is the crystal bypass the document names. A level that asks for a
  voltage on a board whose regulator cannot be set is refused (`Unsupported`) before any clock is touched.
- GETPARAM: AGP_SIZE is 0 (PCIe board, no AGP aperture); VRAM_USED is the tag RAM plus the instance heap, the VRAM the device holds. The instance heap is min(BAR2, 32 MiB) at the top of the first VRAM heap, 1 MiB aligned, with the tag RAM right
  below it. Missing or bad context firmware, and FECS refusing the golden save, leave the device running with PGRAPH but no contexts
  (`status()` names the reason); out of memory and device lost fail the start. A failure at any step restores PMC_ENABLE, disarms both
  PMC leaves and gives back all memory. `NvKeplerDevice` takes no lock; its owner serializes start, stop and poll.
- Compute: SERIALIZE (11.7 steps 1 and 3) is written as WAIT_FOR_IDLE (0x0110): the document names SERIALIZE without an offset and
  WAIT_FOR_IDLE is the 0xa0c0 method that waits for earlier work. Constant buffers are required to be 256-byte aligned (the QMD field
  is a full 32-bit address; the document gives no alignment). The QMD resume fields stay 0, and the indirect patch's 4-byte copy to
  offset 54 writes the high half of Z (0 for any legal Z) into the low half of CTA_RASTER_WIDTH_RESUME, as the document's offsets
  imply. The indirect patch runs on a copy-engine channel synchronised by a semaphore, since the document does not say whether method
  data may continue into a following GPFIFO entry (which an inline-to-memory patch from the compute channel would need).
- Display VBIOS (`NvKeplerDisplayBios`): the LVDS panel data come from the record of the flat-panel strap (0x101000 bits 27:24),
  whatever the DCB entry's "use straps" bit says, because `INvEvoBios::lvds_panel` has no pixel clock to apply the EDID rule with;
  the dual-link transition clock is passed on and the DisplayEvo unit compares the clock with it. A table or script the image gets
  wrong answers BadArgument (DisplayEvo has no firmware status); a script stopping on a service the board lacks answers Unsupported.
  The link-compare list is read for at most four entries (no terminator, four DP rates); entries past the list's real end read the
  bytes that follow, which the DisplayEvo walk never reaches because the last entry is 1.62 Gb/s. The VPLL fall-back limits are used
  only for a board without a PLL limits table, as `set_pll` does; a table that lacks the VPLL's entry gives none.
- Method tables: KEPLER_B is generated with 564 methods although Methods3D.md says 563: KEPLER_A has 562 rows and the Added table
  two, none removed. The script holds the correction in `COUNT_CORRECTIONS` and stops if the document's number changes.

## Open gaps

- PMU program (F1, and with it K3 memory reclock): NVIDIA's Kepler PMU firmware interface is not documented (section 19), and nouveau's
  PMU firmware is its own design that may not be copied. Without a PMU program there is no MEMX, so memory reclock is unavailable; the
  board stays at its boot memory clock.
- FECS/GPCCS firmware (G7): nouveau's built-in falcon programs are its own design; the unit loads NVIDIA's `nouveau/<prefix>_fuc409c`,
  `fuc409d`, `fuc41ac`, `fuc41ad` files when present; without them PGRAPH runs with no contexts and the device's status names the
  missing file. Only the FECS model has run these sequences; real NVIDIA images have not.
- Video decode firmware (L1) must come from NVIDIA's driver (`nouveau/nvXX_fuc084`, `fuc085`, `fuc086` or their `d` / `c` pairs, 8.1);
  without the files the engines stay off and `video_missing()` names the file. Only the falcon models have run the bring-up. MSENC (L2)
  has no public protocol.
- gk104 RAM init (C4): the rammap script count and pointers are the Linux driver's guesses (section 19); only a synthetic image has
  run them.
- Voltage threshold interrupts (K2): the document marks them untested on Kepler (section 19); left out.
- QMD 01_07 is not used; the unit builds 00_06 QMDs only (section 19).
- Suspend with busy channels (15.8, section 19): the preempt-and-rebind follows nvgpu (GK20A); whether a compute job preempted at suspend
  completes after a real power cycle on a discrete Kepler is untested, as is whether the PGRAPH global buffers' contents must survive
  (they are treated as lost, as nouveau allocates them, and zeroed at resume).

## Integration requests

### R1: the Falcon unit's PGOB fuse read opens both fuse-window enables
- File: src/Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconPower.cpp (the PGOB fuse read before the GK104-family sequence)
- Change: around the read of fuse 0x31c, also set 0x022400 bit 11 (besides 0x021000 bit 0) and restore both enables afterwards, as
  NVE0Kepler.md 15.2 gives the fuse window.
- Why: with only 0x021000 bit 0 open the fuse may read 0 and PGOB would be skipped on a board that needs it.
- Without it: nothing breaks here; this unit reads the fuse itself with both enables (`NvKeplerPower`, `NvKeplerPowerTest`) before
  calling `nv_falcon_pgob`. Other callers of the Falcon unit's PGOB get the one-enable read.

### R2: MemoryAndFifo gives GK208/GK208B channel groups
- File: src/Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoChip.cpp (`nvmf_describe_chip`)
- Change: `chip.tsg = (g == G::Kepler && (chipset == 0xf0 || chipset == 0xf1 || chipset == 0x106 || chipset == 0x108)) || g >= G::Maxwell;`
  (or reconcile MemoryAndFifo.md with NVE0Kepler.md's block-version table and 10.1).
- Why: NVE0Kepler.md gives GK208/GK208B TSGs; MemoryAndFifo sets them only on 0xf0/0xf1.
- Without it: nothing breaks here; this unit takes TSG support from its own chip description and writes the runlist entries itself
  (`NvKeplerChannelTest`).

### R3: MemoryAndFifo's PFIFO interrupt follows NVE0Kepler.md 14.3 on Kepler
- File: src/Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoInterrupt.cpp (`nvmf_gf100_pfifo_intr`)
- Change: on Kepler (a) reset PBDMA METHOD0 to 0x80600008 instead of 0x80400008, (b) write BIT(n) to 0x0025a0 after servicing PBDMA n,
  (c) report and acknowledge PIO_ERROR, FB_FLUSH_TIMEOUT and LB_ERROR instead of masking them; or reconcile MemoryAndFifo.md 5.8/14.4
  with NVE0Kepler.md 14.3.
- Why: the two documents differ in these three places.
- Without it: this unit uses its own `nvk_fifo_intr` (`NvKeplerFifoTest`), so the Kepler path is right; only other users of
  MemoryAndFifo's handler on Kepler see the differences.

### R4: the large-page "use the small table" marker of the page directory
- File: src/Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoPageFormat.cpp (the address-space walker) and
  docs/Hardware/Nvidia/MemoryAndFifo.md
- Change: reconcile the documents; if NVE0Kepler.md 9.2 is right (large-page entry 0x2 makes the GPU ignore the small entries, 0 uses
  the small table), write 0 where the walker writes 0x2 for a small-page range.
- Why: one of the two documents is wrong; a VM that mixes page sizes in one directory entry faults under the other reading.
- Without it: this unit keeps small pages in the lower and big pages in the upper half of each VM, so it never depends on the marker
  (`NvKeplerVmTest`); other users of the walker that mix sizes would fault.

### R5: compression-tag count for 64 KiB big pages
- File: src/Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoVram.cpp (`NvMemFifoTagAllocator::tags_for`)
- Change: round the mapping up to 128 KiB, then one tag per big page (NVE0Kepler.md 9.3).
- Why: for 64 KiB big pages `tags_for` gives a different count.
- Without it: nothing breaks here; this unit counts tags itself (`nvk_tags_for`, `NvKeplerVmTest`) and uses the allocator for ranges only.

### R6: list the unit so its registration is built into the kernel
- File: src/Hardware/Driver/Units.list
- Change: add the unit (`python3 -I scripts/driver_units.py integrate src/Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler --apply`).
  `PciMsi.cpp` is in the x86-64 image only, so the unit uses it only under `__x86_64__`; if `PciMsi` is built for the other images later,
  the `#if` in `NvKeplerInstance.cpp` can go.
- Why: `register_nv_kepler` exists only once the unit is listed.
- Without it: no Kepler board is driven in the kernel; the registration is covered by `NvKeplerRegistrationTest`.

### R7: the Falcon unit's PMU interrupt uses the routing word
- File: src/Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconLegacyPmu.cpp (`NvFalconLegacyPmu::service_interrupts`)
- Change: compute the pending bits as IRQSTAT & IRQDEST & ~(IRQDEST >> 16) (`NvFalcon::interrupt_pending()`), as NVE0Kepler.md 8.3
  "Receiving" step 1 and the falcon's own interrupt routine do, instead of IRQSTAT & IRQMASK.
- Why: a bit the program routes to itself (IRQDEST bits 31:16) is the falcon's, not the host's; acknowledging it from the host takes it
  away from the PMU program.
- Without it: nothing breaks here; this unit computes the pending bits itself (`NvKeplerPmuEngine::service`, `NvKeplerPmuTest`) and uses
  the Falcon unit only for the queue reads.

Note (MemoryAndFifo unit): its runlist and preempt waits are 2 s where NVE0Kepler.md 10.4 and 10.5 give 10 s; this unit uses its own
register sequences with 10 s.

## How to check

```
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler --clean
```

Last result (wave 2, implementation pass 5): `compile x86_64/aarch64/riscv64: ok (33 sources, 0 warnings)`, `compile loongarch64: ok (33 sources, 66 warnings)` (the toolchain ABI note, two per source), all thirty-three tests passed (`NvKeplerDisplayBiosTest` and `NvKeplerHdmiTest` new). Before that (wave 2, implementation pass 4): see the end of this section. Earlier result (wave 2, implementation pass 1): `compile x86_64/aarch64/riscv64: ok (28 sources, 0 warnings)`, `compile loongarch64: ok
(28 sources, 56 warnings)` (all 56 are the toolchain's "triple-implied ABI conflicts with provided target-abi 'lp64s'" note, two per
source, printed for every unit's loongarch64 compile by the check script's flags, not from this unit's code), all twenty-eight tests
passed. `NvKeplerInstanceThreadTest` was also built by hand with `-fsanitize=thread` (sources
and flags from `python3 -I scripts/driver_units.py test-command`, output under `build/hosttmp/NvKepler/tsan`) and passed with no
report. Since pass 6 every test links `@driver` and `src/Hardware/Bus/Pci/PciMsi.cpp`, because the unit's registration uses them. Wave 2, implementation pass 4: `compile x86_64/aarch64/riscv64: ok (32 sources, 0 warnings)`, `compile loongarch64: ok (32 sources, 64
warnings)` (the same toolchain ABI note, two per source), all thirty-one tests passed (`NvKeplerPmuTest`, `NvKeplerVideoTest` and
`NvKeplerDeviceAuxTest` new). One test by name:
`scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler --test NvKeplerFifoTest`. After editing GrInit.md,
GrContext.md, PciIds.md, Methods3D.md, MethodsOther.md or NVC0Fermi.MethodsOther.md, run `python3 -I generate_tables.py` in the unit
folder.
