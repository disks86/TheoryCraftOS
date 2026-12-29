# NVIDIA Fermi (NVC0, GF100 to GF119): state of the driver unit

The unit `src/Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi` (manifest `Driver.unit`, name `NvFermi`, namespace `hardware::nv_fermi`)
is the device-family unit for the Fermi GPUs. It is written from [docs/Hardware/Nvidia/NVC0Fermi.md](../../Nvidia/NVC0Fermi.md) and its
companions (`NVC0Fermi.InitLists.md`, `.GoldenContext.md`, `.ContextMethods.md`, `.Methods3D.md`, `.MethodsOther.md`,
`.TextureHeaders.md`, `.Tables.md`, `.Video.md`). It builds on the wave 1 units VideoBios (`NvVbios`), DisplayEvo (`NvEvo`),
MemoryAndFifo (`NvMemFifo`), ShaderIsa (`NvIsa`) and Falcon (`NvFalcon`); NV50Tesla is a sibling of the same wave and is used through its
document only. Built for every kernel image (`arch: all`): Fermi boards are PCIe cards. **It has never run on hardware**: everything is
checked against register models written from the document.

Implementation pass 6 of 6 (the last) is done, followed by an independent review (PCOUNTER, K7, added there). Wave 2 then started
over with a reviewer's list of what is still missing; wave 2 pass 1 is done: DEVINIT for boards that were not POSTed (C6,
`NvFermiVbios`), the driving tier of the device (steps 5, 6 and 8 of 7.1 composed: the BAR1/BAR2 spaces, instance memory and PFIFO with
channels, mappings and fences), the interrupt path with a fast routine, deferred work, polling and MSI (D9), the device lock that puts
`NvFermiFifo` and `NvFermiMemory` out of reach of concurrent callers (with a threaded test run under TSan), the re-POST after a suspend
(part of K8) and the board model grown to match (part of M3). Pass 1: the generated tables (A1), identification (A2 to A6), the PCIe side of the bus (B2,
B3), the master-control bring-up (C1 to C5, C8) and the small interrupt units (D2, D3 and the PBUS, PRIVRING and PTIMER handlers). Pass 2:
the POST test and the VPLL programming through NvVbios (C6 test part, C7), the PMC interrupt tree (D1), the block-linear layout (E10), the
PGRAPH topology, floor-sweeping, init sequence steps 1-16 and ZBC (H1-H4), and the macro engine encoder and simulator (I3). Pass 3: the class-method and TIC/TSC generator (A1b), the texture header and
sampler encoders with the pool, bind and invalidate streams (I2), the PGRAPH interrupt with every trap unit and FECS (D6), the copy-engine
and PMU Falcon interrupts (D8), the LTC and comptag code with the L2 controls (E4), and the copy-engine (built-in firmware) and M2MF
streams (I4, I5 M2MF part). Pass 4: the BAR layout and sizing (B1), and the whole memory side of section 9 (E1-E3, E5-E9, E11):
partitions and VRAM size, the memory type, the MMU control, page tables with compression through NvMemFifo, TLB invalidate and the double
BAR flush, the BAR1/BAR2 spaces with their bindings, instance memory and VRAM allocation, both DMA-object forms, GDDR5 training
(`NvFermiFb`, `NvFermiMemory`). Pass 5: the whole of section 10 with its interrupts (F1-F7, D4, D5, D7): PFIFO init, channels with RAMFC,
USERD and their own address space, the GPFIFO ring and the kernel push buffer, the double-buffered runlist, the software object, fences
through host semaphores with a `FenceTimeline` per channel, the PFIFO interrupt of 14.3 with PBDMA and MMU faults, and the recovery of
10.11 with the forced-fault path (`NvFermiFifo`). The registration and device composition, firmware, golden context, 3D setup, display,
clocks and video are still open. Also in pass 5: the temperature sensor, the fan tachometer and PWM of both forms and the GF117/GF119 GPIO and I2C generation (K4-K6,
`NvFermiTherm`), and `INvFermiUnitInterruptHandler` now has a protected non-virtual destructor (DriverArchitecture.md 8: the kernel has no
operator delete).
Pass 6: the clocks of 15.2 and 15.3, read and programmed (K1, K2, `NvFermiClock`), the voltage through the VID GPIOs (K3, `NvFermiVolt`),
the FECS/GPCCS loader for both firmware kinds with the csdata upload, the FECS host interface and the PGRAPH reset recovery (G2, G3, H7,
`NvFermiFecs`), the display identification and resources through NvEvo (J1, `NvFermiDisplay`), and the registration with a probe-tier
device (M1, M2, `NvFermiDevice`, `NvFermiRegistration`, the board model `tests/FakeNvFermiGpu.hpp`). The unit now registers itself
(`register:` line) and, on a POSTed Fermi board, identifies the chip, takes every engine out of reset with the interrupt trees disarmed,
sets up PBUS, PRIVRING, PTIMER and the PCIe mirror, and reads the fuses, memory size, temperature sensor and clocks: the probe reports
the name, VRAM and temperature. It does not drive the GPU yet (no PFIFO, PGRAPH, display or `graphics_device()` from the instance): the
parts for that are tested but the composition (C9) and the firmware images (G6) are the open work.

## Checklist

Derived from section 18 of the document and from every other section, in bring-up order. `[x]` = implemented and tested by a host test,
`[ ]` = not done yet, `[gap]` = cannot be done, with the cause under "Open gaps".

### A. Tables and identification (sections 1, 5; companions)

- [x] A1 `generate_tables.py` writes `NvFermiTables.hpp` from the companions: the PCI device IDs with names and the chip of each source
      (Tables 2), the PGRAPH MMIO init lists and their per-chip composition (InitLists), the golden-context register lists `hub`, `gpc_0`,
      `zcull`, `gpc_1`, `tpc`, `ppc` per chip (GoldenContext), the icmd and mthd lists per chip (ContextMethods). Row and write counts
      checked against the counts the companions state.
- [x] A1b `generate_classes.py` writes `NvFermiClasses.hpp`: the method constants, fields and named values of FERMI_A/B/C, FERMI_COMPUTE_A/B,
      FERMI_TWOD_A, M2MF, GF100_CHANNEL_GPFIFO and NVIDIA's FERMI_DMA (Methods3D, MethodsOther; derived classes through a using-directive,
      checked to only add or widen fields), and the TIC (both versions) and TSC words with value lists (TextureHeaders). Method counts,
      added/changed counts, field overlap and the TIC v1/v2 identity of words 0-6 checked by the script.
- [x] A2 Chip from BOOT0 (1.1, 1.2): chipset, revision, the validity bit, Fermi range; code name, NVC0/NVD0 family, GR implementation,
      per-chip units of 1.4 (FB, PCI, GPIO/I2C, PRIVRING, therm, volt, copy engines, display style, PMU), graphics classes per GR
      implementation, the full unit counts of 1.5, VP4/VP5, MSI re-arm register.
- [x] A3 BOOT1 byte order (1.2): read, switch for a big-endian host, read back and check.
- [x] A4 Reference crystal from the straps 0x101000 (1.3).
- [x] A5 PCI ID lookup: name, chip by range, by envytools, by pci.ids; 0x109a/0x109b disagreement visible (Tables 2, section 19).
- [x] A6 PCI match rules (1): vendor 0x10de, class 0x03 with sub-classes 0x00 and 0x02, the Fermi device ranges of 1.5.

### B. Bus resources (4)

- [x] B1 BAR layout: BAR0 length from the BAR, BAR1 aperture, the instance BAR index 2 or 3 (`nvf_bar_layout`, and `nvf_size_bars`
      sizing through `IPciBus` with decoding off; `NvFermiFb`).
- [x] B2 PCI configuration mirror (4.2): extended tags (PCIe only), current and maximum link speed, link speed change, 0x02241c version and
      full-speed bit (set at init when running at 5 GT/s and on every change).
- [x] B3 MSI re-arm per chip (4.2: mirror 0x704 on GF100/GF104/GF110/GF114, 0x068 on the others).
- [gap] B4 BAR5 I/O window (4.1): not used by nouveau; the shared layer has no I/O-port service.
- [gap] B5 Legacy VGA ranges (4.1): not used; the unit drives the GPU through BAR0 only.

### C. Master control and early bring-up (5.1, 5.2, 7.1-7.4, 15.1)

- [x] C1 PMC: all engines out of reset (0x000200 = 0xffffffff), unit reset (clear, read back, set, read back) and hold/release with the
      enable and interrupt bit tables of 15.1 and 14.1. (The PBDMA enable 0x000204 belongs to F1, PFIFO init.)
- [x] C2 PBUS: init (0x1100 = 0xffffffff, 0x1140 = 0xe) and the interrupt handler of 14.9 (fault record, clear, disable unknown bits).
- [x] C3 PRIVRING: init per chip (7.3, GF100-GF116 and GF117/GF119 forms) and the interrupt handler of 14.8 (hub, ROP and GPC station
      records, acknowledge and wait).
- [x] C4 PTIMER: programming from the crystal (7.4 algorithm), 64-bit time read with the retry, alarm arm and the interrupt of 14.10.
- [x] C5 Fuses: the read sequence through 0x022400/0x021000 (5.2), the engine fuses of 0x022500 (7.2), speedo (0x1cc, GF117 0x3a8, 15.4)
      and the thermal calibration fuse (0x1a8, 15.6).
- [x] C6 POST check (7.2: 0x02240c bit 1, VGA CRTC 0x00/0x1a) and DEVINIT through `NvVbios` when the board was not POSTed
      (`nvf_needs_post`; `NvFermiVbios::load` shadows the image from PRAMIN, the PROM window, ACPI _ROM, the PCI ROM BAR or the
      platform copy by VideoBios.md section 6's choice and opens BIT, the init table, DCB, CCB, GPIO and connector tables;
      `nvf_devinit` runs VideoBios.md section 7: the CRTC unlock, the boot scripts with the PLL context, IED script 0 on the outputs,
      the lock, the GPIO reset). The device runs it before step 3 of 7.1, and again on resume from suspend (`resume_action` gives Post
      for Fermi). No image, no init table, a failing script, a dead bus and out of memory are refused before the engines are touched;
      every truncation and bit flip of a boot image is handled (NvFermiDeviceTest). See the open gap on non-VPLL PLL opcodes.
- [x] C7 VPLL programming of DEVINIT (7.2) with the fractional-N calculation (15.3): `nvf_vpll_set` over NvVbios `pll_calc_gt215`
      (fractional) and `program_pll` (Gf100); the 148.5 MHz / 27 MHz case worked by hand from 15.3 step 5 matches the writes of 7.2.
- [x] C8 The 0x000260 gate (written 0 before and 1 after firmware loads and golden-context generation).
- [ ] C9 The bring-up order of 7.1 as one sequence with rollback (`NvFermiDevice::start`). Done: steps 1-4 with DEVINIT, the read-only
      parts of 5 and 7, and the driving tier when the kernel lends BAR1's start and maps the instance BAR (BAR2): the MMU, BAR1/BAR2
      spaces, instance memory and comptag RAM (`NvFermiMemory`), PFIFO with channels, mappings, VRAM allocation, submissions and
      fences (`NvFermiFifo`), then the interrupts; a failure at any step undoes the earlier ones (engine enables, trees, line, every
      allocation; checked at every allocation index). Without BAR1 or the instance mapping the device stays in the probe tier. Open:
      step 7 (PGRAPH with firmware and golden context (H3 step 17, H5, H6), the copy engines (G1), the display (J2), the PMU (G5)) and
      what sits on them (I1, I5-I8).

### D. Interrupts (14)

- [x] D1 PMC tree (14.1): disarm both, read 0x100/0x104, dispatch, re-arm; 0x640 holds only the handled units, 0x644 stays 0; MSI re-arm.
- [x] D2 GPIO and AUX (14.7, 0x00e054/0x00e074, 0x00e06c); the handled-unit mask for 0x000640 (`nvf_pmc_handled_mask`): PTHERM, PBFB
      and PFFB never armed, CE/PMU/PDISP/video bits only where present (14.1, 14.6, 14.7).
- [x] D3 LTC (14.6, 9.7): per LTC and slice status, reasons, write-back.
- [x] D4 PFIFO (14.3): every bit of the table (BIND with its code, PIO, SCHED with the CTXSW_TIMEOUT path, CHSW, FB_FLUSH_TIMEOUT, LB,
      DROPPED_MMU_FAULT, MMU_FAULT, PBDMA, RUNLIST, ENGINE with the non-stall fields), unknown bits written back and disabled, the
      non-stall enable on demand (`NvFermiFifo::interrupt`, `set_non_stall`). The unit's own handler, not `nvmf_gf100_pfifo_intr` (see
      Decisions).
- [x] D5 PBDMA (10.7): faulting method, EMPTY_SUBC as a software method, the error report, 0x0c0 = 0x80600008, fatal bits queue the
      channel for recovery.
- [x] D6 PGRAPH (14.4): status bits, ILLEGAL_MTHD 0x1528, DATA_ERROR names, every trap unit (dispatch, M2MF, CCACHE, shader, unk6, macro,
      SKED masked, GPC with PROP/ZCULL/CCACHE/ESETUP/TPC, TPC with TEX/MP/POLY/L1C/MPC, ROP), MP warp and global errors, continue
      (`nvf_gr_interrupt`; the channel recovery it asks for is F7).
- [x] D7 MMU faults (14.5): the record through `nvmf_read_fault_unit` with the Fermi names of 14.5 (units, reasons, hub and GPC
      clients), forced-fault recognition and its end (trigger cleared, SCHED_ERROR on again), BAR1 / BAR3 rebind, PEEPHOLE touch, the
      channel found from the instance address and queued with the faulting engine.
- [x] D8 Falcon interrupts (14.2): copy-engine error decode, PMU access fault / message / debug with the start/stop enables
      (`NvFermiFalconInterrupt`), FECS for the built-in and NVIDIA firmware (in `nvf_gr_interrupt`).
- [x] D9 Fast routine and deferred work; polling when no line can be attached; MSI vector through `allocate_message_line`
      (`NvFermiDevice::on_interrupt` reads 0x000100 only, says no for a shared line, disarms both trees and signals `DeferredWork`; the
      deferred work dispatches PFIFO, PBUS, PRIVRING, PTIMER, GPIO and LTC under the device lock, masks a pending unit nobody services,
      re-arms and re-arms MSI, and runs the PFIFO recovery; a GPU that reads all-ones stays disarmed. Without a line `poll()` and the
      fence wait run both halves. The registration asks for a message line and programs MSI through `PciMsi` on x86_64; elsewhere, or
      when that fails, the device polls). Tested single-threaded and with real threads (NvFermiDeviceTest, NvFermiDeviceThreadsTest).

### E. Memory (9)

- [x] E1 Frame-buffer partitions and VRAM size (9.6) including GF108 FBPAs and the mixed-memory layout; reserved first 256 KiB and last
      1 MiB (`nvf_fb_detect` over `nvmf_detect_vram`, the enabled FBPA mask for E11).
- [x] E2 Memory type from the VBIOS M0203 table (`ramcfg` strap; `nvf_ram_info` over NvVbios, DDR2/DDR3/GDDR3/GDDR5 only).
- [x] E3 Big page size (0x100c80 bit 0), system-memory flush page (0x100c10), MMU debug buffers `mmu_rd`/`mmu_wr`.
- [x] E4 LTC: layout (GF108 FBPAs included), comptag RAM sizing and `tag_base`, init writes, comptag clear with the per-slice wait, L2
      eviction tuning, L2 invalidate and flush (9.7, 5.5; `NvFermiLtc`). Allocating the comptag VRAM is E8's.
- [x] E5 GF100 page tables: PDE/PTE with both page sizes, kinds and compression with comptag lines and the uncompressed fallback (9.2,
      9.3; `NvMemFifoPageFormat`, `NvMemFifoKinds`; `NvFermiMemory::map`/`unmap`, the comptag lines cleared before use).
- [x] E6 TLB invalidate (9.2) and BAR flush (5.5, 9.5, double flush).
- [x] E7 BAR1 and BAR2 address spaces: instance blocks through PRAMIN, BAR2 tables in full before enabling, bind (9.5).
- [x] E8 Instance memory and VRAM allocation (RangeAllocator).
- [x] E9 DMA objects in the gf100 and gf119 formats (9.9).
- [x] E10 Block-linear layout (9.4): tile-mode word, Mesa's block height/depth choice, level and layer sizes, the colour GOB arrangement
      for CPU copies.
- [x] E11 GDDR5 training patterns and the training command (9.8).
- [gap] E12 Memory reclocking (9.8, 15.5 MEMX): the document does not present a working sequence (nouveau's is off by default and has a
      defect); needs hardware.

### F. PFIFO and channels (10)

- [x] F1 PFIFO init (10.2) through `nvmf_gf100_fifo_init` (exact write order checked), the USERD array in VRAM mapped through BAR1,
      the runlist halves and the fence slots in system memory.
- [x] F2 Channel: 4 KiB instance block, every RAMFC word of 10.3, page directory and limit, USERD slot cleared (10.4), the channel's
      own 40-bit address space with a VA allocator, engine context pointers for PGRAPH, MSPDEC, MSPPP, MSVLD, CE0 and CE1.
- [x] F3 GPFIFO ring (10.5) through `NvMemFifoGpfifoRing` (user segments as given, the kernel's as main level), the kernel push buffer as
      a ring reclaimed by fences, the header forms of 10.6, waits bounded at 2 s.
- [x] F4 Runlist double-buffered in non-coherent system memory (target 3) with the 10 s update wait, bind/enable/disable/unbind,
      preempt, engine block/unblock, engine status.
- [x] F5 Software object (10.9): vblank semaphore address/value, arm through `INvFermiVblankRequests` and the one-shot release on the
      next vblank (0x001718, flush, 0x06000c-0x060014), 0x0600, 0x0644 (with its data check) and 0x06ac.
- [x] F6 Fences (10.10): one 16-byte slot per channel in a buffer mapped into every channel, the release (SEMAPHOREA-D, RELEASE with
      WFI, 16-byte) and NON_STALL_INTERRUPT after each submission, ACQ_GEQ with the switch for cross-channel waits, a `FenceTimeline` per
      channel, 32-bit payloads extended to 64 bits, polling wait with a pump, failed fences on kill and stop.
- [x] F7 Error recovery (10.11): block, disable, preempt, PMC pulse plus the engine's own init (`INvFermiEngineRecovery`), the runlist
      without the killed channels, fault clear, unblock, runlist wait; the context-switch timeout with forced faults.

### G. Firmware (8, 15.5)

- [ ] G1 Generic Falcon bring-up for the copy engines (8.1) through `NvFalconLegacyEngine`; CE instance index (8.5).
- [x] G2 FECS/GPCCS loading (8.2): built-in path (falcon code/data ports with the limits from HWCFG, the 0x000260 gate, the csdata
      upload of hub/gpc/tpc/ppc lists with the table start/end checked, start and wait for the context size) and the NVIDIA path
      (`nouveau/nvXX_fuc409c/d`, `fuc41ac/d` with the `nouveau/fucXXX` fallback through `IFirmwareSource`, both falcons started, the
      watchdog and the size queries) (`nvf_ctx_load`, `nvf_ctx_read_nvidia_firmware`). The built-in images themselves are G6.
- [x] G3 FECS host interface (8.3): built-in commands 1 and 2 with the CC_SCRATCH[5] error check, every NVIDIA command row with its fixed
      data and completion, the reglist bindings, nested ctxsw pause/resume, FECS reset, load detection (`NvFermiFecs`).
- [ ] G4 Video falcons with external firmware (8.5): self-bootstrapping or code/data pairs, interrupt enables.
- [ ] G5 PMU bring-up and queues (15.5) through `NvFalconLegacyPmu`; no PMU on GF117.
- [ ] G6 Firmware images the sources build from fuc assembly (FECS/GPCCS `hubgf100.fuc3`/`gpcgf100.fuc3`, CE `gf100.fuc3`, PMU): where
      they come from (see open gaps).

### H. PGRAPH (7.6, 7.7, 11.2-11.4, 11.8)

- [x] H1 Topology read (7.6): GPC/ROP counts, TPCs per GPC, GF117 PPC masks.
- [x] H2 Floor-sweeping arithmetic (11.4): SM numbering, TPC packing, SM-to-GPC table, row offset, tile map, ROP/tile words, alpha/beta
      tables with the fallback, zcull bank map, GF117 variants.
- [ ] H3 Init sequence of 7.6 steps 1-17 with the init lists. Steps 1-16 are done (`nvf_gr_init_hw`, with the idle wait of 11.3, the
      list writer and the icmd/mthd uploads and chip extras that H5 uses); step 17 waits for G2 (firmware) and H5 (golden context).
- [x] H4 ZBC (11.8): defaults, colour and depth entries, slot 0 reserved.
- [ ] H5 Golden context (11.3): front-end power, FECS reset, SCC RAM, main sequence with the golden lists, icmd and mthd uploads, idle
      wait, save for both firmware kinds.
- [ ] H6 Channel PGRAPH context (11.2): global buffers, patch list, attribute partitioning (three chip forms).
- [x] H7 PGRAPH reset recovery (7.7): the FECS halt (NVIDIA firmware; a failure is reported and the reset goes on), both falcons stopped
      and their interrupts cleared, the PGRAPH interrupt clear, the PMC pulse, init steps 1-16 and the firmware load again, the context
      size checked against the one before (`nvf_gr_reset_recover`).

### I. Classes and the upper interfaces (11.5-11.9, 13.1, 13.2, 17)

- [ ] I1 3D screen setup stream (11.5), code segment and local memory sizing.
- [x] I2 TIC/TSC encoders (11.6): every field checked against the companion's widths and named values, block-linear (all seven types),
      pitch and buffer headers, both versions, samplers in fixed point; the pool (11.5 step 7), bind and cache-invalidate streams.
- [x] I3 Macro engine (11.7): instruction encoder and a simulator for the host tests.
- [x] I4 Copy-engine method stream of the built-in firmware (13.1): surfaces (linear and tiled), FORMAT, queries, EXEC flags, valid-bit
      masks, nouveau's buffer move (`NvFermiCopy`). Loading the firmware is G1.
- [ ] I5 M2MF inline upload (13.2) is done (`nvf_m2mf_upload_methods`); the compute launch (11.9) is open.
- [ ] I6 Shader programs through `NvIsa` (11.5); `shader_backend()`.
- [ ] I7 `graphics::IGraphicsDevice` backend (`graphics_device()`).
- [ ] I8 User-facing facts of 17: GRAPH_UNITS, GETPARAM values, classes per chip, ZBC management (`NvMemFifoUapi`).

### J. Display (12)

- [x] J1 Display style per chip with the classes of table 12, display fuse 0x022500 bit 0, NvEvo's family and classes checked against the
      chip table, head/DAC/SOR/PIOR masks through `nv_evo_read_resources` (`NvFermiDisplay`).
- [ ] J2 `display()` / `IMonitorSource` through `NvEvo`.

### K. Power, clocks, thermal (15)

- [x] K1 Clock read (15.2) for every domain and the memory clock: SPPLL0/1, the MPLL and its source PLL, the domain PLLs and dividers,
      the core clock (GPC / 2), ROP absent on GF108 (`nvf_clock_read_all`).
- [x] K2 Clock programming stages 0-4 (15.2) with the PLL calculation (15.3) over NvVbios `pll_calc_gt215` and the VBIOS PLL limits: the
      path choice per domain, the divider clamp, the select and lock waits, every argument check (`nvf_clock_calc`, `nvf_clock_program`).
- [x] K3 Voltage through the VID GPIOs (15.4): the VID lines from the GPIO table, the usable mask, set/get VID, the voltage of a VID
      (ranged and entry tables), set by microvolts through NvVbios `choose_vid` (`NvFermiVolt`).
- [x] K4 Temperature (15.6) with the calibration fuse: sensor set-up and 20 ms settle, Unsupported without the fuse (`nvf_therm_init`,
      `nvf_therm_temperature`).
- [x] K5 Fan tachometer (both line placements) and PWM, GT215 style (lines 4/9/16) and GF117/GF119 style (PWM 0, PWM 1, PTHERM), with the
      clock and percent arithmetic (`NvFermiTherm`).
- [x] K6 GF117/GF119 GPIO and bit-banged I2C (15.7) through `NvVbiosGpio` / `NvVbiosI2cBitBang` with the generation from the chip table
      (`nvf_gpio_generation`: GF117 gets the GF119 form, which `nv_vbios::gpio_generation(0xd7)` would not give).
- [x] K7 PCOUNTER domains (13.5): domain addresses of the GPC, partition and hub blocks within the die counts, the four trigger
      conditions (signals and truth tables), SETFLAG/CLRFLAG, threshold, filter, CTRL (single and quad modes, counter mode, sampling
      period), halt, counter and STATE read, signal status bits, user trigger (`NvFermiPcounter`). The record modes 3 and 5 and the
      domain-set control blocks are open gaps (see below).
- [ ] K8 `suspend()` / `resume()`: suspend stops the device (PFIFO, channels, memory spaces, line, MSI) and resume runs DEVINIT again
      (VideoBios.md section 7: Fermi loses its devinit state) and starts the driving tier anew; a resume without a usable VBIOS, or with
      the GPU gone, gives everything back. Open: channels do not survive a suspend (their users see failed fences and must create them
      again) and PGRAPH contexts and the display are not saved, since they are not brought up yet (C9).

### L. Video (13.3, Video.md)

- [ ] L1 Video engines with NVIDIA's firmware only; engine contexts; classes offered only when the firmware loaded.
- [ ] L2 The command protocol of NVC0Fermi.Video.md.

### M. Registration and models

- [x] M1 `NvFermiRegistration.cpp`: PCI match built from the ID blocks of table 1.5 (both sub-classes), factory, `IDriverInstance`
      with BAR sizing, memory decoding, BAR0 through `driver_register_space`, `start()`/`stop()` rollback (command register and engine
      enables given back) and `status()`; registered by the manifest's `register:` line.
- [x] M2 `probe()` (`IGpuProbe`: name from BOOT0, VRAM from 9.6, temperature from 15.6 or -1 without the calibration fuse).
- [ ] M3 A device model of the GPU's register behaviour (`tests/FakeNvFermiGpu.hpp`) with the board harness: the PCI function, BAR0 with
      the PRAMIN window over VRAM and the PROM window over a VBIOS image (`FakeNvFermiVram.hpp`), BAR1's USERD window, the instance BAR
      through `IRegisterMapper`, three PBDMAs, and a PFIFO host that runs GPFIFO entries and executes semaphore releases; driven
      through DriverHost. Grows with the rest of C9 (PGRAPH, copy engines, display).

## Parts

| Section of the document | File | Host test | State |
|---|---|---|---|
| Companions (InitLists, GoldenContext, ContextMethods, Tables 2) | `generate_tables.py` -> `NvFermiTables.hpp` (generated, not edited by hand) | NvFermiTablesTest | complete |
| 1, 4.2, Tables 2 | `NvFermiChip.hpp/.cpp` | NvFermiChipTest | complete |
| 5.1, 5.2, 7.2-7.4, 15.1, 4.2 | `NvFermiMaster.hpp/.cpp` (PMC, PBUS, PRIVRING, PTIMER, fuses, PCIe mirror, MSI re-arm) | NvFermiMasterTest | complete against `RegisterModel` |
| 14.6-14.10 | `NvFermiUnitInterrupts.hpp/.cpp` (PBUS, PRIVRING, PTIMER, GPIO/AUX, LTC) | NvFermiMasterTest | complete against `RegisterModel` |
| 14.1, 4.2 | `NvFermiPmcInterrupt.hpp/.cpp` (arm, disarm, the routine's top half, unhandled-bit masking, MSI re-arm) | NvFermiBringupTest | complete against `RegisterModel` |
| 7.2, 15.3 | `NvFermiDevinit.hpp/.cpp` (POST test, VPLL) over NvVbios | NvFermiBringupTest | complete against `RegisterModel` |
| 7.1 step 2, VideoBios 6-7 | `NvFermiVbios.hpp/.cpp` (shadow choice, BIT and tables, DEVINIT script run, GPIO reset) | NvFermiDeviceTest | complete against `FakeNvFermiVram.hpp` with a PROM image |
| 9.4 | `NvFermiBlockLinear.hpp/.cpp` (tile mode, block choice, level/layer sizes, offsets, both GOB arrangements, copies) | NvFermiBlockLinearTest | complete |
| 5.6, 7.6, 11.4 | `NvFermiGrTopology.hpp/.cpp` (topology read, SM numbering, row offset, tile map, ROP/tile, alpha/beta, zcull, their writes) | NvFermiGrTest | complete against `RegisterModel` |
| 7.6 steps 1-16, 11.3 helpers | `NvFermiGrInit.hpp/.cpp` (idle wait, lists, icmd/mthd upload, chip extras, init sequence) | NvFermiGrTest | complete against `RegisterModel` |
| 11.8 | `NvFermiZbc.hpp/.cpp` (table, defaults, add with dedupe, write-back) | NvFermiGrTest | complete |
| 11.7, 14.4 trap bits | `NvFermiMme.hpp/.cpp` (encoder, decoder, upload/call streams, simulator with both variants) | NvFermiMmeTest | complete |
| Companions Methods3D, MethodsOther, TextureHeaders | `generate_classes.py` -> `NvFermiClasses.hpp` (generated) | NvFermiTextureTest | complete |
| 11.5 step 7, 11.6 | `NvFermiTexture.hpp/.cpp` (TIC/TSC encoders, pool/bind/invalidate streams) | NvFermiTextureTest | complete |
| 14.4, 14.2 FECS | `NvFermiGrInterrupt.hpp/.cpp` (status, software method, traps of every unit, MP errors, FECS) | NvFermiGrInterruptTest | complete against `RegisterModel` |
| 14.2, 8.5 | `NvFermiFalconInterrupt.hpp/.cpp` (CE error, PMU fault/message/debug, PMU enables) | NvFermiFalconInterruptTest | complete against `RegisterModel` |
| 9.6 partitions, 9.7, 5.5 | `NvFermiLtc.hpp/.cpp` (LTC layout, comptag plan and base, init, clear, L2 invalidate/flush) | NvFermiLtcTest | complete against `RegisterModel` |
| 13.1, 13.2 | `NvFermiCopy.hpp/.cpp` (built-in CE methods, buffer move, M2MF inline upload) | NvFermiCopyTest | complete |
| 4.1, 9.2, 9.5, 9.6, 9.8, 9.9, 5.5 | `NvFermiFb.hpp/.cpp` (BAR layout and sizing, partitions and VRAM, memory type, MMU control, TLB invalidate, BAR flush, GDDR5 training, DMA objects) | NvFermiFbTest | complete against `RegisterModel` |
| 9.2, 9.3, 9.5, 9.7 | `NvFermiMemory.hpp/.cpp` (instance memory, BAR2/BAR1 spaces and bindings, debug buffers, comptag RAM, VMs, mappings with compression) | NvFermiMemoryTest | complete against `FakeNvFermiVram.hpp` (BAR0 + PRAMIN + VRAM) |
| 10, 14.3, 14.5 | `NvFermiFifo.hpp/.cpp` (PFIFO init, channels, GPFIFO and push buffers, runlist, software object, fences, interrupt, recovery) | NvFermiFifoTest | complete against `FakeNvFermiVram.hpp` plus the PFIFO registers the test defines and a BAR1 `RegisterModel` |
| 15.6, 15.7 | `NvFermiTherm.hpp/.cpp` (sensor, tachometer, fan PWM, GPIO / I2C generation) | NvFermiThermTest | complete against a register model and NvVbios' I2C device fake |
| 15.2, 15.3 | `NvFermiClock.hpp/.cpp` (clock read, divider and PLL paths, stages 0-4) | NvFermiClockTest | complete against `RegisterModel` and a VBIOS image |
| 8.1-8.3, 7.7 | `NvFermiFecs.hpp/.cpp` (falcon ports, csdata, both loaders, FECS commands, reset recovery) | NvFermiFecsTest | complete against a FECS register model; built-in images open (G6) |
| 15.4 | `NvFermiVolt.hpp/.cpp` (VID lines, set/get, microvolt choice) | NvFermiVoltTest | complete against `RegisterModel` and a VBIOS image |
| 13.5 | `NvFermiPcounter.hpp/.cpp` (domain addresses, configure, halt, read, signals, user trigger) | NvFermiPcounterTest | complete against `RegisterModel`; record modes open |
| 12 | `NvFermiDisplay.hpp/.cpp` (display classes, fuse, NvEvo identification, resources) | NvFermiDisplayTest | identification complete; `display()` open (J2) |
| 7.1, 14 | `NvFermiDevice.hpp/.cpp` (identify, DEVINIT, PMC, PBUS, PRIVRING, PTIMER, PCIe, fuses, memory, sensor, clocks; memory spaces, PFIFO, channels, fences; fast routine, deferred work, polling; device lock) | NvFermiDeviceTest, NvFermiDeviceThreadsTest, NvFermiRegistrationTest | probe and PFIFO tiers complete; PGRAPH, CE, display, PMU open (C9) |
| 1, 4, DriverArchitecture 3.14 | `NvFermiRegistration.hpp/.cpp` (PCI patterns, factory, instance with BAR1/BAR2, MSI, suspend with re-POST, probe) | NvFermiRegistrationTest | complete against `tests/FakeNvFermiGpu.hpp` through `DriverHost` |
| everything else | | | not started |

## Never run on hardware

Nothing in this unit has run on a Fermi board. The register sequences are compared with the document by `RegisterModel` expectations
written from the document's text.

## Open gaps

| Gap | Cause |
|---|---|
| B4 BAR5 I/O window | nouveau does not use it and the shared layer has no I/O-port access service; the unit uses BAR0. |
| B5 Legacy VGA decoding | Not used by any Fermi driver in the sources; the unit never touches the VGA ranges. |
| E12 Memory reclocking | The document deliberately gives no working sequence (nouveau's is disabled by default and has the defect of section 16); it needs porting and a hardware test. The unit leaves the memory clock as the VBIOS set it. |
| 0x109a/0x109b chip | Range and envytools say GF110, pci.ids GF100 (Tables 2); the unit identifies by BOOT0 only and reports both. |
| Colour target formats | Methods3D/MethodsOther shorten the SET_COLOR_TARGET_FORMAT and SET_SU_LD_ST_TARGET_FORMAT value lists ("... 20 more", "... 21 more"): those 20-21 values are not in `NvFermiClasses.hpp`. The field itself is complete; a format outside the named ones has to be added to the companion first. |
| TIC value encoding | The companion gives the bit fields but not how sizes and LOD values are stored. Taken from Mesa's Fermi path (`nvc0_tex.c`, `nv50_state.c`) as facts: width, height and depth are stored as-is (not minus one), depth holds layers (cubes: faces / 6), the pitch field holds bytes; LOD bias is signed 4.8 fixed point, LOD clamps unsigned 4.8; Mesa's defaults (word 2 bit 12, border from the sampler, word 3 both LOD qualities high, word 6 fine spread TWO / coarse spread ONE, sampler font filter 2x2 and sRGB conversion bit) are the encoder's. Unverified on hardware. |
| Texture address alignment | The document gives no alignment for header or surface addresses; the encoder checks only the 40-bit range (the pools are checked for 32-byte entry alignment). |
| Bind groups | BIND_GROUP_* arrays have room for 8 groups (0x2400-0x24ff); the encoder allows the 5 shader-stage groups Mesa uses. |
| GF119 GPIO bit 13 | NVC0Fermi.md 15.7 calls bit 13 of 0x00d610 + line*4 "output disable (1 = input)"; VideoBios.md section 6 calls it the output enable (`!D`), and NvVbiosGpio writes it that way (likewise bit 1 of the G94 bank registers). The unit drives lines through NvVbiosGpio; which reading is right needs a hardware test or a correction of one of the documents. |
| Forced fault that never arrives | 10.11 says nothing for a context-switch timeout whose forced MMU fault does not come: SCHED_ERROR stays masked and the trigger stays set until the device is reset. Needs a hardware test. |
| TPC trap summary | 14.4 says to re-arm the TPC unit status registers; it says nothing about acknowledging TPC_UNIT(g, t, 0x508), so the handler does not write it. |
| PGRAPH channel errors | 14.4 names ILLEGAL_MTHD (not the software method) and ILLEGAL_CLASS errors on the channel; the handler also asks for recovery on DATA_ERROR and on any trap (the work of that channel faulted). FECS errors only report (14.2: a stuck switch is caught by PFIFO). |
| FECS state dump | 14.2 says "dump FECS state" without saying which registers; the report holds the status and the method record, nothing else. |
| GF108 partitions | 9.6 gives the per-FBPA disable bits; the unit counts a partition (and its LTC) as present when any of its FBPAs is enabled. |
| LTC numbering | The comptag clear waits on LTC 0 .. ltc_count - 1 (the enabled partitions renumbered); 9.7 says "every LTC c" without saying whether disabled partitions keep their number. |
| CE tile mode width | 13.1: bits 3:0 are 0xe (16-byte GOB) or anything else (64 bytes); the encoder accepts only 0 and 0xe. |
| GF117 DMA-object form | 9.9 gives the gf119 form to GF117 and GF119; NvMemFifo's `nvmf_dma_object` uses the gf100 form below chipset 0xd9 (GF117 included). The unit encodes its own objects (`nvf_dma_object`) and follows the document. |
| gf119 DMA target | 9.9 gives no target field for the gf119 form: `nvf_dma_object` encodes VRAM only and refuses system memory and the VM target there. |
| PFIFO handler | NvMemFifo's `nvmf_gf100_pfifo_intr` differs from NVC0Fermi.md on Fermi: it clears the PBDMA method with 0x80400008 (10.7 says 0x80600008), treats bits 4, 23, 24 and 27 as unknown on Fermi (masks them; 14.3 names them and says write back), and touches PEEPHOLE only on Kepler. The unit has its own handler that follows 14.3 exactly and uses NvMemFifo only for the fault-record decode. |
| PBDMA fatal mask | 10.7: "Other bits are errors; those in 0xc67fe000 are fatal". The mask contains ILLEGAL_MTHD (bit 21), so an illegal method kills the channel; EMPTY_SUBC (bit 23) is outside it. The unit applies the mask to everything left after the software method. |
| PFIFO summary bits | 14.3 gives no 0x002100 write for bits 28, 29, 30 and 31: they are taken to drop once their sources (0x00259c, 0x0025a0, 0x002a00, 0x0025a8) are acknowledged, as the document states for bit 31. |
| Forced faults | SCHED_ERROR stays masked until every forced fault has arrived (10.11 re-enables it when "the resulting MMU fault arrives"; with several engines the unit waits for all). A forced fault that never arrives leaves SCHED_ERROR off. |
| Engines of a killed channel | 10.11 "the engines the channel was using": every present engine whose status register (bits 6:0) names the channel, busy or not, plus the engine that faulted. |
| Runlist and preempt waits | 10 s for the runlist (10.8), 2 s for the preempt (no time in the document; nouveau's default). Polled every 100 us. |
| Fence payload width | The SEMAPHORE payload is 32 bits: fences are extended to 64 bits from the last signalled value (in flight < 2^31). ACQ_GEQ compares 32-bit values, so a cross-channel wait across a 2^32 wrap of the other channel's counter is wrong for one wrap (after 4 billion jobs). |
| Software object class | 10.9 names `NVIF_CLASS_SW_GF100` without a value. The unit does not need it: the software object is a per-channel flag, and every EMPTY_SUBC method of such a channel is offered to it (nouveau dispatches by channel too). |
| Channel limit in practice | Each channel's small-page table (256 KiB for 128 MiB) lives in instance memory (`NvFermiMemory`, at most 32 MiB by default): about 120 channels with the default instance size, fewer with a smaller BAR2. NoSpace beyond that. |
| GPIO generation | The unit builds NvVbiosGpio and NvVbiosI2cBitBang with the generation of the chip table (G94 or Gf119), not with `nv_vbios::gpio_generation(chipset)`, which returns G94 for GF117 (0xd7) although 15.7 gives GF117 the GF119 registers. |
| Fan PWM attach | GF117/GF119: the PTHERM PWM (select 0x00 or 0x1e) has no enable in 15.6, so attaching it writes nothing; PWM 0 and 1 get mask(0xc0, 0x40). |
| M2MF launch | 13.2 gives the order only; LAUNCH_DMA is SRC_INLINE + pitch destination (+ FLUSH_ONLY on request), the semaphore and interrupt fields 0. |
| G6 built-in firmware images | The built-in path of 8.2 needs FECS/GPCCS (and CE, PMU) images that the sources build from fuc assembly (`hubgf100.fuc3`, `gpcgf100.fuc3`, `gf100.fuc3`). The repository has no fuc assembler and the reference trees may not be copied from, so the unit has no built-in image: `nvf_ctx_load` takes the images as `NvFermiCtxImages` and is tested with made-up ones. A replacement firmware written from 8.4 and an assembler (or NVIDIA's firmware through `IFirmwareSource`, which the NVIDIA path already loads) is the open work. |
| PLL opcodes in boot scripts | NvVbios' `program_pll` for Gf100 programs only the VPLLs; a boot script that sets another PLL (INIT_PLL, INIT_PLL2 on a core or memory PLL) stops with Unsupported, and the device then reports "not posted: a VBIOS init script failed". Real Fermi boot scripts may do that; needs the PLL registers of those domains in NvVbios (VideoBios unit) and a hardware test. |
| GPIO reset after DEVINIT only | The GPIO reset of VideoBios.md section 7 step 6 runs after the driver's own script run; on a board the firmware POSTed the GPIOs stay as the firmware left them (as nouveau does). |
| Channels across suspend | A suspend destroys every channel (PFIFO and instance memory are lost with the re-POST); nothing restores them, so their users see failed fences. Saving them needs PGRAPH contexts (C9) first. |
| MSI outside x86_64 | The registration programs MSI only on x86_64 (the address form of `PciMsi`); the other architectures poll until a message-address service exists for them. |
| PCI ROM BAR / ACPI _ROM | The registration does not pass the PCI ROM BAR or the ACPI _ROM method to `NvFermiVbios` (no shared service for either); PRAMIN and the PROM window, which every Fermi board has, are used. |
| Clock stage 4 bit 31 | Stage 4 writes 0x137250 with mask 0x3f3f, leaving bit 31 as it was (15.2 gives the field but not whether bit 31 must be rewritten). Needs a hardware test. |
| PCOUNTER record modes | 13.5 lists the record block (0x1b4000: channel, start, address high, limit, position, count) without the units of the buffer fields, so CTRL modes 3 and 5 are refused (Unsupported). The domain-set control blocks (0x1b8000, 0x1bc000, 0x1be000) have no fields in the document and are not touched. SETFLAG/CLRFLAG (0x60/0x64) have no field layout either: the caller's words are written as given. Needs envytools' full register description or a hardware test. |
| GF117 display | 1.4 gives GF117 the GF119 display style, but a GF117 may have no display at all: the unit decides presence by the fuse and the head/output masks, not by the chip. |

## Decisions the document leaves open

| Point | Decision |
|---|---|
| 0x02241c bit 7 on a change to 2.5 GT/s | 4.2 says the bit is set for full speed; the unit clears it when lowering the speed, so it always follows the link. |
| 8 GT/s | Not a Fermi speed: `nvf_pcie_set_speed` returns Unsupported, as it does for 5 GT/s when the maximum is 2.5 GT/s. |
| PTIMER 64-bit read | The TIME_1/TIME_0/TIME_1 retry is bounded to 16 tries (Timeout after that) so a broken counter cannot hang the caller. |
| PRIVRING / LTC reports | Fixed-size arrays (56 station records, 32 LTC records with a dropped count): the handlers never allocate. |
| TPC count register | 7.6 says nouveau uses GPC_UNIT(g, 0x2608) unmasked; the unit keeps bits 4:0 (the field of 5.6) and refuses a count above the die's. |
| Tile map end | 11.4 step 4 "until tpc_total tiles are assigned": the unit stops at exactly tpc_total, so every entry past it stays 0xff as the section says unused entries are (a pass may not overshoot). Each GPC then gets exactly its TPC count (checked for all 776 shapes). |
| SM numbering writes | The per-GPC 0x0c08/0x0c8c writes are made once per GPC after the per-SM writes (the section lists them with the SM writes; the values are the same). |
| SM-to-GPC fuse counts | 0x022430/0x022434 above 32 GPCs / 8 TPCs (the address scheme), or covering fewer SMs than present, are refused before any write (DeviceError). |
| Method upload data | The 0x40448c "when it changed" test runs across class lists (the register holds the last value whatever the class). |
| ZBC float defaults | "Format 4 all 1.0f": the L2 words hold the float bit pattern 0x3f800000, as the 0.0 entry holds 0. |
| ZBC add | The same format and data-stream value with another L2 value is refused (BadArgument): one clear cannot have two L2 values. A full table is NoSpace (a new status value). |
| Block-linear per level | Every mip level picks its own tile mode from its own height and depth (9.4 gives the choice for "the surface"; Mesa applies it per level). Inside a block the GOBs are stacked vertically first, then in depth. |
| Block-linear limits | 16384 x 16384, 2048 deep, 2048 layers, 1-16 bytes per element, 15 levels: what the arithmetic is checked for; larger requests are BadArgument. |
| MME carry | The carry flag is bit 32 of the 33-bit result: the carry out of ADD/ADDC, the borrow of SUB/SUBB (SUBB subtracts it). Mesa's comparison form gives a different flag for ADDC with B = 0xffffffff and carry set; the unit's is the arithmetic one. ADD_IMM leaves the flag alone. |
| MME method address | 12-bit method index; an emit advances it by the increment modulo 0x1000. STATE reads shadow index (A + imm) & 0x3fff. |
| MME end-bit slot | The delay slot of an end bit is a delay slot: a branch there is DOUBLE_BRANCH (envytools only states it for branches). |
| MME macro count | No range for j in CALL_MME_MACRO(j) is given; the unit allows 128 (0x3800-0x3bff). |
| MME variants | Assignment 5 and the increment width differ between envytools and Mesa (section 19): the simulator takes the variant; the unit's own macros must avoid both. |
| PMC unhandled bits | A pending stall bit outside the handled mask is cleared from 0x000640 at once and reported (14.1: otherwise it re-fires). |
| VPLL result | NvVbios reports the frequency the fractional coefficients give; 15.3 says the function reports the requested one. They agree for exact solutions (the test case); the unit passes NvVbios's value through. |
| BAR2 page tables | Kept in coherent system memory (aperture 2, volatile) and allocated in full before the binding (9.5): the CPU writes them directly. The BAR2 instance block is written through PRAMIN (0x001700 window), then double flush, binding, bind wait, hub-only invalidate (type 5). |
| Instance memory | The top of the lower VRAM heap, 64 KiB aligned, as large as BAR2 (at most 32 MiB by default, `instance_bytes`), mapped by BAR2 from offset 0 with 4 KiB pages. BAR1's tables and block, channel VMs' tables, the debug buffers and channel blocks come from it; the kernel passes the BAR2 mapping as `instance_view`. |
| TLB scopes | Channel VMs invalidate with type 1 (every page of that directory), BAR spaces with type 5 (hub only), a global invalidate with type 3. |
| Flush failure in tables | A BAR flush that times out while instance-memory tables are written is kept as a sticky failure (`NvFermiInstanceTables::failed()`); `map` then unmaps again and reports Timeout. |
| Comptag line 0 | Usable: the tag allocator hands out lines 0 .. tags-1 of the plan; the clear covers exactly the lines given out. |
| Compression fallback | A compressed kind on 4 KiB pages, on a full comptag RAM or with compression off gets the uncompressed kind of `nvmf_choose_kind` (0xfe for 0xdd); a mapping never fails for want of tags. |
| BAR sizing | `nvf_size_bars` turns memory decoding off (keeping the status half 0 so no status bit is cleared), writes all-ones, reads, restores every BAR and the command register. |
| Divider-path VCO | Below domain 7 a divider path with source 3 runs from SPPLL0: writing src 3 clears bit 8 of 0x137100+i*4 (the SPPLL1 select), so the calculation uses SPPLL0's frequency. |
| Divider path from domain 7 | From index 7 up (HUB06, HUB01, COPY, PMU, VDEC) 15.2 gives no source choice: the divider path keeps the current source and only the divider changes. |
| Shared PLL | HUB01, COPY and VDEC have no PLL of their own: their PLL path uses HUB06's PLL (the setting given for HUB06, else the running 0x1370e0). Moving HUB06 to its dividers while one of them needs the PLL is refused (BadArgument). |
| Divider above index 2 | `nvf_clock_read_div` returns the VCO without a divider above source index 2 (15.2 lists only 0-2 with dividers). |
| csdata lists | An empty list writes nothing (not even the table end). The table start and end words read from DMEM are checked (aligned, inside the data size, room for the words) before any write: DeviceError or NoSpace. zcull is not uploaded (8.2 lists hub, gpc, tpc, ppc). |
| Reglist binding | NVIDIA command 0x31 (bind instance): 8.3 gives no shift, so the value is written raw; 0x32 takes the address >> 8 as stated. |
| Built-in command error | The built-in command reports DeviceError only when CC_SCRATCH[5] changed during the command and is nonzero (a value left from before is not this command's error). |
| PGRAPH recovery | 7.7 "stop the firmware, clear its interrupts": both falcons get the 8.1 shutdown (`mask(base + 0x048, 3, 0)`, `base + 0x014` all-ones) and their interrupt status acknowledged (`base + 0x004` all-ones), then 0x400100 and 0x409c20 all-ones. A failed HALT is reported (`halt_failed`) and the reset continues: the PMC pulse stops the firmware anyway. |
| PWM voltage | Fermi has no PWM regulator in 15.4: a PWM voltage table (version 0x50 form) is Unsupported. |
| PCOUNTER partitions | 13.5 says "partition domains at 0x1a0000 + part*0x1000" without saying whether a partition is a ROP partition or a memory controller (FBPA); the unit allows one per memory controller of table 1.5 (GF108: 2, its other chips: the same count as ROP partitions). |
| PCOUNTER hub domains | No count is given; the hub range 0x1b0000-0x1b3fff (up to the record block) holds 32 domain blocks, so 0-31 are allowed. |
| PCOUNTER programming order | 13.5 gives the registers, not an order: CTRL is halted first (mode bits 2:0 = 0), the conditions, flags, threshold and filter are written, CTRL with the mode last. |
| Probe-tier stop | `stop()` disarms the interrupt trees but leaves the engine enables: the next start (or another driver) expects the GPU as the VBIOS left it. A failed start restores the enables it found. |
| PCI patterns | The ID blocks of table 1.5 are aligned 32-ID blocks, one mask each; the registration builds them from the chip table and checks alignment (a block that is not aligned would be dropped, none is). Priority 1 over a generic NVIDIA probe. |
| Class constants of derived classes | FERMI_B/C and FERMI_COMPUTE_B take FERMI_A's / COMPUTE_A's methods through a using-directive and declare the added and changed ones; the generator refuses a change that drops or narrows a field, so no stale field leaks through. |

## Check notes

The loongarch64 compile shows two `triple-implied ABI conflicts with provided target-abi 'lp64s'` warnings per source (one per source per compile). They come from the toolchain
flags of `build-loongarch64` (other units' check logs show the same), not from this unit's sources; x86_64, aarch64 and riscv64 build with
0 warnings.

## Integration requests

### R1: NvMemFifo's Fermi PFIFO handler follows NVC0Fermi.md 14.3, 10.7 and 10.8
- File: src/Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoInterrupt.cpp (`nvmf_gf100_pfifo_intr`) and the runlist
  submit wait in NvMemFifoRunlist.cpp
- Change: for chips below Kepler, clear a PBDMA method with 0x80600008 (not 0x80400008); treat 0x002100 bits 4, 23, 24 and 27 as the
  named PIO_ERROR, FB_FLUSH_TIMEOUT, LB_ERROR and DROPPED_MMU_FAULT (log and write back, keep enabled) instead of masking them; do the
  PEEPHOLE `mask(0x001718, 0, 0)` on Fermi MMU faults too; wait 10 s (not 2 s) for the Fermi runlist update.
- Why: NvMemFifo's other Fermi users would otherwise diverge from the document; the unit could then use the shared handler.
- Without it: nothing in NvFermi is affected: `NvFermiFifo::interrupt` is the unit's own handler (NvFermiFifoTest covers every bit).

### R2: NvVbios gives GF117 the GF119 GPIO generation
- File: src/Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosGpio.cpp (`gpio_generation`)
- Change: return `NvVbiosGpioGeneration::Gf119` for chipset 0xd7 (GF117) as for 0xd9, per NVC0Fermi.md 15.7.
- Why: `gpio_generation(0xd7)` returns G94 while 15.7 gives GF117 the GF119 GPIO and I2C registers.
- Without it: NvFermi passes its own generation (`nvf_gpio_generation`, NvFermiThermTest); other callers of `gpio_generation` get the
  wrong registers on GF117. See also the bit 13 conflict under Open gaps.

## How to check

```
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi --clean
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi --test NvFermiMasterTest
```

NvFermiFifoTest links `tests/KernelStubs.cpp` with `src/Kernel/Sync.cpp` (the `FenceTimeline` lock).

NvFermiThermTest links NvVbios' GPIO and I2C sources and uses `tests/FakeNvVbiosI2c.hpp` (read only) for the I2C device.

NvFermiClockTest and NvFermiVoltTest build VBIOS images with `tests/FakeNvVbiosImage.hpp` (read only). NvFermiDisplayTest links
NvEvo's `NvEvoChip.cpp`. NvFermiRegistrationTest links the unit, `@driver`, the NvVbios and NvMemFifo sources the device uses and
`NvEvoChip.cpp` (not all of NvEvo: its display device needs the shared EDID, HDMI and framebuffer sources, which the probe tier does not
use).

Tests: NvFermiDeviceTest, NvFermiDeviceThreadsTest, NvFermiPcounterTest, NvFermiRegistrationTest, NvFermiClockTest, NvFermiFecsTest, NvFermiVoltTest, NvFermiDisplayTest, NvFermiThermTest, NvFermiFifoTest, NvFermiTablesTest, NvFermiChipTest, NvFermiMasterTest, NvFermiGrTest, NvFermiBlockLinearTest, NvFermiMmeTest, NvFermiBringupTest,
NvFermiTextureTest, NvFermiGrInterruptTest, NvFermiFalconInterruptTest, NvFermiLtcTest, NvFermiCopyTest, NvFermiFbTest,
NvFermiMemoryTest (single-threaded,
`tests/KernelStubs.cpp`; NvFermiBringupTest, NvFermiFbTest and NvFermiMemoryTest link the NvVbios and NvMemFifo sources they use; the manifest
names both units with `needs:`).

Concurrency: `NvFermiDevice` owns `NvFermiFifo` and `NvFermiMemory` and calls them only with its `kernel::Mutex` held (every public
channel, mapping and VRAM call, the deferred work); they are reachable no other way. The fast routine touches only atomics and the PMC
registers. The fence wait drops the lock between polls. `NvFermiZbc` is not used by the device yet: it goes behind the same lock with
PGRAPH (C9). NvFermiDeviceThreadsTest (tests/HostThreads.cpp, real threads: four submitters, an interrupt raiser, a reader, the
deferred-work thread) passes under ASan/UBSan in the check, and was also run under ThreadSanitizer with no report:

```
g++ -std=c++20 -O1 -g -fsanitize=thread -pthread -I src -I tests -o build/hosttmp/nvfermi-tsan/t \
    $(python3 scripts/driver_units.py test-command NvFermiDeviceThreadsTest --unit src/Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi | head -1)
```

`generate_tables.py` also writes the alpha-target table of section 11.4 (`kAlphaTargets`) from NVC0Fermi.md itself.
`generate_classes.py` writes `NvFermiClasses.hpp`; run both after a companion changes.
