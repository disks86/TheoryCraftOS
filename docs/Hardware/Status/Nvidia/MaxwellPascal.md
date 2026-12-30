# NVIDIA Maxwell and Pascal (GM10x, GM20x, GP10x): state of the driver unit

The unit `src/Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal` (manifest `Driver.unit`, name `NvMaxwell`, namespace
`hardware::nv_maxwell`) is the wave 2 family unit for the Maxwell and Pascal GPUs GM107, GM108, GM200, GM204, GM206, GP100, GP102, GP104,
GP106, GP107 and GP108, and carries the GM20B and GP10B (Tegra X1/X2) differences that the Tegra unit builds on. It is written from
[docs/Hardware/Nvidia/MaxwellPascal.md](../../Nvidia/MaxwellPascal.md) and its companions (PciIds, GrInit, Methods3D, MethodsOther,
Descriptors, KindTables, Firmware), on top of the wave 1 units VideoBios (`hardware::nv_vbios`), Falcon (`hardware::nv_falcon`),
MemoryAndFifo (`hardware::nv_memfifo`), DisplayEvo (`hardware::nv_evo`) and ShaderIsa (`hardware::nv_isa`). It is built for every kernel
image (`arch: all`: the discrete GPUs sit on PCIe on every architecture). It is registered (`register:
hardware::nv_maxwell::register_nv_maxwell`): the instance brings a board up to the probe stage (identification, MC, privring, VBIOS and
devinit, FB, LTC, the memory stage with VRAM management, the MMU set-up and BAR1/BAR2, PFIFO with USERD and its interrupts, the VPR
scrub, the ACR when linux-firmware's files are there (pass 5), the copy-engine interrupts (pass 6), thermal, interrupts) and offers
`probe()` and `shader_backend()`; since wave 2c pass 4 it also runs PGRAPH (init, FECS/GPCCS start, the golden context kept across
suspend, the ZBC tables reloaded) when the context-switch firmware can be started; since wave 2 implementation pass 2 (second round) it
also runs the display through the DisplayEvo unit (stage `Display`, between the copy engines and PGRAPH) and offers it as `display()`
when the board's VBIOS has a DCB and the kernel maps BAR1; since wave 2 implementation pass 3 (second round) it runs command
submission (`NvMaxwellSubmission`, stage `Channels`: graphics and copy channels with fences, the validator, the fault and hang
recovery, kept over suspend), which the instance owns; since wave 2 implementation pass 4 (second round) it offers `graphics_device()`:
the 3D device `NvMaxwellGraphicsDevice` over that submission (Q6; not on AArch64, R5). **It has never
run on hardware**; everything is checked against register models written from the document.

State: wave 2d implementation pass 1: the GM107/GM108 clocks, voltage and performance levels of section 15 (O4: NvMaxwellClock,
NvMaxwellVolt, NvMaxwellPerf, offered by the device as `perf()` / `set_performance_level()`). Before it: wave 2 implementation pass 6 of
the second round (the board's display engine and the display coming up inside the device,
the PMU devinit of an unposted GM200+ board at device level: S1 done), after pass 5 of the second round (the ACR success path and GM200+ PGRAPH at device level, Q1; the board's PMU /
SEC2 models, S1; the Pascal 3D device and the instance's `graphics_device()` through DriverHost, Q6), after the passes below. Done in pass 1: the generated tables (A1, A2), the chip description (A3, A4, A5), MC (B1-B4),
the privring (C1-C4), the LTC (F1-F6) and the PGRAPH topology and floorsweeping values (L1-L4). Done in pass 2: posting and fuses
(D1-D3), the bundle and method-default ports and the GR idle wait (L7, L14), the ZBC GR tables and their manager (L12), the copy-engine
interrupt (M1), thermal and fan (O1-O3). Done in pass 3: the generated kind tables (A6), the frame buffer (E1-E4: size and heaps, the
GP106 scrub wait, mixed density, the GP100 RAM scripts, the MMU set-up of 7.4 steps 4-8), the instance-block root (G1), the TLB
invalidate (G3), BAR1/BAR2 (G4) and the Pascal replayable fault buffer (G5). Done in pass 4: the address space with the unit's page-table
and compression rules (G2) and the PFIFO bring-up with the PTOP engine list and USERD (K1-K3). Done in pass 5: channels, TSGs, runlists, preempt and the
scheduler (K4), the PFIFO and PBDMA interrupts with the MMU fault decode and the channel recovery (K5), the firmware register lists (L6)
and the PGRAPH interrupts (L13). Done in pass 6: the VPR scrub (H1), the PGRAPH init of 7.9 with the VBIOS P0260 table and the GM107 GR
script (L5), the FECS/GPCCS start after the ACR and with nouveau's firmware format and csdata (L8), the global context buffers with the
patch list and the attribute setup (L9), and the per-channel context image and instance pointer (L11). Wave 2 review passes (at most 6):
pass 1 added the ACR secure boot with the SEC2 and Tegra PMU RTOS (I1-I6, J1-J3, the ACR restart of P1) and fixed the fault-buffer
disable order and the hand-rolled interrupt masks of MC. Implementation pass 1 of wave 2c: the golden context (L10), the generated class
methods and descriptor tables (A3'), the probe-stage device with its instance, registration, interrupts, shader backend and suspend /
resume (Q1-Q3, Q5, Q4 and Q7 in part), and the board model (S1, probe-stage registers). Implementation pass 2 of wave 2c: the memory
stage of the device (`NvMaxwellMemory`, part of Q1: VRAM allocator, flush page, debug buffers, the MMU set-up of 7.4 steps 4-8, the tag
store and LTC set-up of 7.5, BAR1 / BAR2 bound to instance blocks in VRAM written through PRAMIN) with NvMaxwellMemoryTest.
Implementation pass 3 of wave 2c: the PFIFO and VPR stages of the device (part of Q1: USERD in its own BAR1 window, `nvmaxwell_fifo_init`,
the VPR scrub on the NVDEC falcon PTOP names, PFIFO allowed in the stall tree and its interrupts serviced), the board model's PFIFO,
PTOP, VPR and MMU_CTRL registers (S1), and a fix of BAR1's linear view (it was empty on every real heap layout, see Decisions).
Implementation pass 4 of wave 2c: the PGRAPH stage of the device (`NvMaxwellPgraph`, stage `Gr`, part of Q1 and Q7): the topology, the
firmware, `nvmaxwell_gr_init` with the VBIOS tables, the FECS/GPCCS start (after `NvMaxwellSecureBoot::boot_gr` on ACR chips), the
GR address space with the three global buffers and the generation channel in coherent system memory, the golden context kept by the
instance across suspend (`NvMaxwellPgraphKept`) with the ZBC manager that reloads its tables, the PGRAPH interrupt joined to the stall
tree and serviced; the board model's GR registers, the Falcon unit's FECS/GPCCS model on the board's BAR0, nouveau's mailbox and a BIT
image in the PROM window (S1); NvMaxwellDeviceGrTest; the g84 thermal alarm registers recorded as a gap. Wave 2 implementation pass 2
(second round): the display (N1-N3, Q4 `display()`, part of Q1): `NvMaxwellDisplayBios` (the VBIOS's DCB, GPIO, CCB, connector, IED,
DP, LVDS and DAC-load tables and scripts as DisplayEvo's `INvEvoBios`), `NvMaxwellDisplayEngine` (section 12's classes checked against
DisplayEvo's identification, the objects in one VRAM block, ctxdmas, engine init, core channel, capabilities, boot state, takeover,
scanout area, hot plug, the PMC DISP and GPIO/I2C bits), `NvMaxwellBar1DisplayMemory` (BAR1 windows carved below USERD for the CPU's
view), the device's `Display` stage and the instance's BAR1 mapper; NvMaxwellDisplayTest and NvMaxwellDeviceDisplayTest with a
synthetic display VBIOS (`tests/FakeNvMaxwellDisplayVbios.hpp`). Wave 2 implementation pass 3 (second round): command submission
(most of Q6, the rest of Q7): `NvMaxwellSubmission` with graphics channels (the four classes of 1.3 bound on subchannels 0-3, the Maxwell
texture headers selected, a context image per channel from the kept golden image with the patch list for the global buffers of 11.2)
and copy channels (subchannel 4, on the copy engine's runlist), every channel in a TSG of its own, all its memory coherent system memory
in one shared address space, the runlists in VRAM after the USERD array; fences as 16-byte semaphore releases with a non-stall
interrupt, waited for by polling; a validator of the GF100 method stream; MMU faults (by instance), fatal PBDMA errors, PGRAPH traps
(0x409b00) and hangs (the job timeout) recover the channel through `nvmaxwell_fifo_recover`, with the engine reset through PMC and GR
brought up again from the kept golden image; ZBC entries and client mappings passed through; the device's stage `Channels` attaches
it on every start (the channels back on the hardware, the runlists resubmitted) and detaches it on stop; the host model
`tests/FakeNvMaxwellHost.hpp` (S1) and NvMaxwellSubmissionTest. See the checklist.

## Checklist

Section numbers are those of the hardware document; "18.n" is item n of its implementation checklist. `[x]` = implemented in full and
covered by a host test (exact register sequences, every timeout, all-ones devices, failure paths), `[ ]` = not done yet, `[gap]` = cannot
be done here, with the cause under "Open gaps". Items are in bring-up order (section 7). "Reuse" names the wave 1 code an item is built on.

### A. Tables and identification (1, companions; 18.1)

- [x] A1 `generate_tables.py` writes `NvMaxwellPciIds.hpp` from MaxwellPascal.PciIds.md: the nouveau table, its subsystem table, NVIDIA's
      base table and its subsystem table (row counts checked against the companion's own counts: 147 base, 162 subsystem entries).
- [x] A2 the same script writes `NvMaxwellGrLists.hpp` from MaxwellPascal.GrInit.md: every MMIO list of the PGRAPH init, the hub, GPC,
      ZCULL, TPC and PPC context lists, the bundle (icmd) list and the method-default lists (B097, 902D, ...), in document order.
- [x] A3' the same script writes `NvMaxwellMethods.hpp` (every method of the 3D classes B097/B197/C097/C197, the compute classes
      B0C0/B1C0/C0C0/C1C0, the copy classes B0B5/C0B5/C1B5 and the channel classes B06F/C06F, with fields and named values; the classes
      the companions give as differences are written out in full; the GPFIFO entry and method-header formats) and
      `NvMaxwellDescriptors.hpp` (QMD 1.7 and 2.1, the five TIC layouts for Maxwell and Pascal, TSC for Maxwell and Pascal). Counts are
      checked against the companions' own (599/571/607/619 3D methods, 173/181/190/193 compute, 35/35/39 copy, 65 channel definitions;
      114/110 QMD fields, 60/56/31/51/47 TIC fields), every descriptor field is checked to lie in its stated dword, removals must match.
      NvMaxwellMethodsTest compares rows read by hand from the companions (offsets, arrays, fields, values, diffs, a method header).
- [x] A3 chip description from PMC_BOOT_0 (1.1, 1.3): chip, family, Tegra, SM version, every block variant of table 1.3 (MC, BAR,
      devinit, FB, LTC, MMU, fault buffer, privring, therm, clocks, PMU, SEC2, ACR, FIFO, GR), copy-engine mask, NVDEC/NVENC masks, the
      engine classes (3D, compute, 2D, inline-to-memory, copy, channel, channel group, display core), TSG requirement.
- [x] A4 GR topology maxima of 1.3 and the per-chip GR constants of 11.2 (page pool, bundle buffer, bundle_min_gpm_fifo_depth,
      bundle_token_limit, attrib/alpha/gfxp sizes), tpc_per_gpc of 7.8 step 9, shared memory per SM and SMs per TPC (11.6).
- [x] A5 crystal strap (1.2), product name lookup by device and subsystem ID (PciIds), and the expected die of an ID (informational).
- [x] A6 `generate_tables.py` writes `NvMaxwellKinds.hpp` from MaxwellPascal.KindTables.md (counts checked against the companion: 88
      valid / 68 compressed for GM107/GM108, 90 / 68 for GM200+; every fallback is itself an uncompressed kind); the host test compares
      both tables entry by entry with MemoryAndFifo's `kinds::kGf100` / `kinds::kGm200`. The kind choice is the unit's own
      (`nvmaxwell_choose_kind`, see Decisions): no host compression on the Pascal dGPUs, system memory on GP10B.

### B. Bus and MC (4, 5.1, 6, 7.1, 16; 18.2)

- [x] B1 MC init (7.1 steps 1-2): PMC_ENABLE all-ones with read-back, GP10B ELPG enable, every interrupt blocked per scheme.
- [x] B2 interrupt allow / arm / hold-off per scheme (GK20A-style masks 0x640 and arm 0x140 with the read-back; Pascal EN_SET/EN_CLEAR),
      the interrupt service frame (hold off, read leaves 0 and 1, hand each unit its bits, re-arm with the saved masks), the decode of the
      PMC_INTR bits into units with the PTOP engine bits.
- [x] B3 MSI re-arm per chip (4): config byte 0x68 = 0xff through the BAR0 mirror (GM107..GM206), dword 0x704 = 0 (Pascal), none on
      Tegra.
- [x] B4 unit reset through PMC_ENABLE with read-back (6): disable / hold / enable for any unit bit, the GP107/GP108 50 ms GR reset
      quirk (16); an all-ones PMC_ENABLE counts as a lost device only when PMC_BOOT_0 reads all-ones too.

### C. Privring (5.4, 7.3, 14.1; 18.4)

- [x] C1 GM107 (GK104 scheme) start-up: the seven masked writes (mask 0x0003ffff); GM200..GP108 none (VBIOS devinit sets it up).
- [x] C2 GM20B ring start-up (TRIM bypass divider, PMC bit 5 off / 20 us / on / 20 us, SLCG, command 4, DECODE_CONFIG 2 with read-back,
      the three MASTER_CONFIG timeouts) and GP10B (SLCG, command 4, DECODE_CONFIG, PTIMER PRI_TIMEOUT).
- [x] C3 interrupt handler: status 0 and 1, the HUB / FBP / GPC station error words of every station named by the status, PRI timeout
      save registers, acknowledge (command 2, poll bits 5:0 for 2 s), GM20B ring reset when status 0 bits 2:0 are set.
- [x] C4 PRI error values (0xbadf....) and all-ones (dead GPU) recognised by every read the unit makes.

### D. Posting and fuses (7.2; 18.3)

- [x] D1 posted decision (reuse `nv_vbios::posted_state`; resume forces a post), engine fuses 0x021c00 / 0x021c04 (reuse
      `read_engine_fuses`) applied to the copy-engine and display masks.
- [x] D2 GM107/GM108 host devinit through the VBIOS script interpreter (reuse NvVbios scripts).
- [x] D3 GM200+ PMU devinit (reuse `nv_vbios::run_pmu_devinit` with the Falcon unit's PMU as its reset): the PMU reset of the chip
      (PMC bit 0x2000 on GM200..GP100, falcon 0x3c0 on GP102+, then the 0x10a10c scrub wait), completion by mailbox bit 13 (7.2 step 6
      allows either test), PRE_OS started only when posted in this boot.

### E. FB and RAM (7.4, 9.1; 18.5)

- [x] E1 RAM size and heaps (reuse `nvmf_detect_vram`, through a read watch that reports a PRI error or a dead read before anything
      MemoryAndFifo concluded from it), GP106 hardware scrub wait (0x100b20 bit 0, 100 us / 2 s); GM20B and GP10B report no VRAM.
- [x] E2 mixed-density boards: MIXED_MEM_DENSITY (0x100800 bit 4, masked); the two heaps (the upper one at lcomm + 64 GiB without
      compression or scan-out) keep displayable and compressed surfaces in the lower region through MemoryAndFifo's VRAM allocator
      (checked in the host test).
- [x] E3 GP100 RAM scripts from the VBIOS memory clock table (header >= 0x15 bytes, every script pointer read first, each script into its
      own shadow set of 0x9a065c bits 7:4 skipping the active one, the field restored also on failure, the three final writes), with
      truncation and bit-flip runs over the table.
- [x] E4 the MMU set-up of 7.4 steps 4-8 in the document's order: flush page, GM200+ debug buffers and size field, Pascal remapper off,
      big page mode (GM200+ per space keeps bit 0), GP100-only HSMMU copies. The unit's own sequence instead of `nvmf_mmu_setup` (see
      Decisions); GM107 gives the PGRAPH debug buffer words (`nvmaxwell_gm107_debug_word`) for the PGRAPH init (L5).

### F. LTC (5.6, 7.5, 9.3, 11.5; 18.6)

- [x] F1 LTC count per chip (GM107 fuses, GM200+ 0x12006c), slices per LTC, CBC_PARAM decode (comptags per line, line size), Pascal
      CBC_PARAM2 and TSTG_INFO_1.
- [x] F2 compression tag store sizing: Maxwell (9.3: tag lines from the VRAM size, 16/17-bit limit, alignment, margin, base) and the
      GP10B form (7.5: 64 KiB per line, GOBs per line, slices, the base alignment); Pascal dGPUs refuse (no base rule, 19).
- [x] F3 per-chip LTC init writes (GM107: count, base, 128 KiB big-page bit; GM200/GM20B: base; GP100..GP108: none; GP10B: the three
      counts and the SMMU stream ID).
- [x] F4 CBC clear (chunks of at most 16384 lines, every slice polled for 2 s), CBC invalidate after the base, L2 invalidate and
      flush-dirty (0x070004 / 0x070010, 2 s), host flush (0x070000 bit 1).
- [x] F5 LTC interrupt: pending LTC mask (0x17c / 0x1c0), every slice's cause bits decoded and written back.
- [x] F6 ZBC LTC tables: colour, depth, GP102+ stencil (index 1..15, index 0 reserved).

### G. MMU and BARs (9; 18.7, 18.8)

- [x] G1 instance-block PDB word per chip (reuse `nvmf_pdb_word` / `nvmf_bind_instance_pdb`, with the unit's own checks first):
      aperture, volatile for coherent system memory, big page bit 11 (refused on GM107/GM108, required on Pascal), VER2 bit 10, replay
      bits (Pascal only), limit; the address-space limits (`nvmaxwell_space_config`: 40 / 49 bits, 64 KiB only on Pascal).
- [x] G2 page tables v1 and v2 (`NvMaxwellAddressSpace` on MemoryAndFifo's `NvMemFifoAddressSpace`): the mode / big page rules of 9.1
      (GM107 global modes only, Pascal per space 64 KiB), the root through `nvmaxwell_instance_pdb`, the kind from `nvmaxwell_choose_kind`
      before the walker, tag ranges checked against the tag store and the field width (16 bits with USE_FULL_COMP_TAG_LINE, 17, GP10B 18),
      the CBC clear of 9.3 step 3 before the map, GM20x 64 KiB pages with bit 60 from bit 16 of the physical address (NVIDIA's rule; a
      placement where two pages would share a line half falls back to the uncompressed kind), GM107 one line per big page, GM20B and GP10B
      tags in system memory written by the unit into the PTE high half (GP10B below 2^40 only, no tags on 2 MiB pages), Pascal 2 MiB pages,
      GM200+ sparse regions, preallocation, the space's TLB invalidate; tables zeroed before the walker fills them (R2), no VRAM tables
      or pages on Tegra; allocation failure at every index of both the allocator and the table memory.
- [x] G3 TLB invalidate: the host flush of 9.4 step 1 (`nvmaxwell_host_flush`), then `nvmf_tlb_invalidate` (free slot, PDB low/high,
      trigger, empty poll) through the read watch, so a PRI error or a dead GPU during a wait is not reported as a timeout; the Pascal
      replay (start, cancel global) and cancel-targeted invalidates of 5.7.
- [x] G4 BAR1 / BAR2 bind and unbind with the pending-bit waits (the unit's own: `nvmf_gf100_bar_bind` refuses Tegra), GM20B/GP10B BAR1
      only, the whole BAR set-up (root, host flush, bind), BAR fault recovery (0x001718 written with its own value).
- [x] G5 Pascal replayable fault buffer (the unit's own, see Decisions): sizing from 0x002a78 (read only), enable with the BAR2 virtual
      (dGPU) or physical (GP10B) address, PMC bit 9 allowed / blocked, the Pascal entry decoder of 5.7, the consumer loop (GET to PUT,
      wrap, valid bits cleared, GET written once, an entry not written yet left for the next run), the type, access and client names
      of 5.7 and 14.3; truncation, bit-flip and random-index runs.

### H. VPR (7.6; 18.9)

- [x] H1 GP102..GP108 VPR scrub (`nvmaxwell_vpr_scrub` on `NvFalconVpr`): the unit's own query first (the file is read only when VPR is
      locked), `nvidia/<chip>/nvdec/scrubber.bin` read and parsed as HS v1, a writable copy for the signature patch, NVDEC configured from
      the PTOP engine list (falcon base, reset bit), the Falcon unit's scrub with its queries before and after, `locked` reported after a
      failure (asked again) so the device keeps the top of VRAM unused; Ok without touching anything on the other chips.

### I. ACR secure boot (8.1-8.7; 18.10)

- [x] I1 firmware files per chip (`NvMaxwellSecureBoot::prepare` through `nv_falcon_read_firmware`), read through `IFirmwareSource`;
      the missing name reported (`missing()`), the SEC2 `-1` / plain sets never mixed. GM107/GM108 `fuc409c/d`, `fuc41ac/d` are read by
      `NvMaxwellGrStart` (L10 part).
- [x] I2 LS images (split FECS/GPCCS images assembled from the boot loader, inst and data files; desc.bin images for SEC2 and the Tegra
      PMU) with the derived sizes (8.2), through the Falcon unit's parsers.
- [x] I3 HS images: headers, debug/production signature by the falcon's debug register, patching (8.3), a fresh copy before every run.
- [x] I4 WPR image (8.4: headers, lazy flags per falcon, LSB headers, the boot-loader descriptors into the WPR) and its placement
      (8.5: GM200 one 0x40000-aligned granule, GP102+ shadow half below the WPR; Tegra blob checked against the carve-out first).
- [x] I5 ACR instance block (from the device's `INvMaxwellAcrMemory`), HS load on the PMU (GM200, GP100, Tegra) or SEC2
      (GP102..GP108), the WPR check through 0x100cd4; a failed load leaves the state `Failed` and a new `load()` may follow.
- [x] I6 HS unload (`unload()`, for shutdown and suspend): GM200/GP100 mailbox 0, GP102 family 0x1d with `unload_bl`; Tegra has no
      unload image (the carve-out stays protected).

### J. RTOS (8.8; 18.11)

- [x] J1 SEC2 RTOS (GP102..GP108): start after the HS load, init message, BOOTSTRAP_FALCON for FECS then GPCCS (`boot_gr()`), the
      interrupt service (`service()`: SWGEN0 messages, a halt turns the state `Failed`), through `NvFalconRtos`.
- [x] J2 Tegra PMU RTOS: `nv_pmu_args`, INIT_WPR_REGION, BOOTSTRAP_FALCON (GM20B: FECS) / BOOTSTRAP_MULTIPLE_FALCONS (GP10B: FECS and
      GPCCS, no VA mask, WPR address 0).
- [x] J3 SEC2 UNLOAD before the HS unload (`unload()`).

### K. PFIFO (7.7, 10, 14.3, 14.4; 18.12)

- [x] K1 PFIFO init (`nvmaxwell_fifo_init` around `nvmf_gk104_fifo_init`, whose writes are the 7.7 sequence in order, checked with
      `wrote_exactly`): channel count (GM107 2048, GM200+ 0x002008, 1..4096), PBDMA count (GM107 0x000204 probe with the restore, GM200+
      0x002004), PBDMA interrupts and TIMEOUT 0x000f4240, 0x002100 / 0x002140; every read watched (a PRI error whose low byte would pass
      for a PBDMA count is reported as such), and 0x002140 written 0 on every failure after the sequence began.
- [x] K2 PTOP engine list (`nvmaxwell_fifo_engines` on NvMemFifoTopology): GR, CE (Maxwell types 1-3, Pascal 0x13 with instance), NVDEC,
      NVENC (0x0e with instance, 0x0f instance 1), SEC2, each with runlist, engine number, PMC interrupt and reset bits, fault ID, falcon
      base; GR and (GP102..GP108) SEC2 with its base required; duplicates and collisions with the fixed PMC bits of 5.1 and fixed fault
      units of 14.3 refused; the Pascal bits compared with `gp100-msi-intr.txt` (a different bit is used and reported); CEs the fuses
      report absent reported; other types ignored and counted.
- [x] K3 USERD: channels x 0x200 at a 4 KiB-aligned BAR1 offset that must fit the BAR1 aperture, 0x002254 = 0x10000000 | offset >> 12.
- [x] K4 channels in TSGs (mandatory on Pascal), RAMFC of 10.1, runlists with the Pascal runq bit, submit, preempt, enable / disable:
      `nvmaxwell_channel_prepare` (RAMFC through `nvmf_ramfc`, Pascal privileged CONFIG, the PDB through `nvmaxwell_bind_instance`, the
      USERD words cleared), bind / enable / disable / unbind, preempt of a channel or TSG, runlist submit, GPFIFO entries and the kick;
      `NvMaxwellScheduler` (runlists double-buffered, TSG headers with timeslice, Pascal runq rule, 63 channels per TSG, open with every
      step undone on failure, close that runs every step, kill, lookups) under a kernel::Mutex, tested on four threads (also under TSan).
- [x] K5 PFIFO interrupts with the Maxwell / Pascal MMU fault decode, PBDMA interrupts with the NOP replacement, recovery:
      `nvmaxwell_fifo_intr` (every cause of 14.3, fault units read and acknowledged per unit with the forced-fault bit, BAR1/BAR2 faults
      signalled, PBDMA software methods of subchannels 5-7 walked over the four method slots, NOP and PB_HEADER reset, INTR_1, unknown
      bits masked), `nvmaxwell_fifo_recover` (block, disable, preempt, kill, PBDMA idle, engine reset through hooks, resubmit, fault clear,
      unblock), the ctxsw-timeout forced faults. The decoder is cross-checked against MemoryAndFifo's `nvmf_decode_fault_unit`; the
      handler is the unit's own (see the decisions).

### L. PGRAPH (7.8-7.10, 11; 18.13)

- [x] L1 topology read (7.8): GPC count, ROP count per chip, TPCs per GPC, PPC TPC masks and counts, ppc_tpc_min / max, all-ones and
      out-of-range counts refused.
- [x] L2 SM list (TPC-major order, one entry per TPC: the SM IDs of 7.8 are per TPC, GP100's two SMs per TPC are counted by
      `sm_per_tpc`), screen tile map (the GM200+ fixed tables for 2/8, 4/16, 6/24 and the general algorithm with the row offset rule).
- [x] L3 floorsweeping values (7.8 program steps 1-11): SM IDs, TPCs per GPC words, ROP mapping words with d0/d1, GM107 alpha/beta
      masks, the distribution skip table, 0x406500, 0x405b00, TPC mask 0x4041c4, the SM ID config of GM200 and Pascal, the SWDX PES mask
      value; steps 1-10 as one ordered write list (`NvMaxwellRegWrites`); the SWDX write itself belongs to the PGRAPH init (L5).
- [x] L4 ZCULL words (7.9 step 8).
- [x] L5 PGRAPH init sequence (7.9, `nvmaxwell_gr_init`): dGPU steps 1-23 in order (GP107/GP108 GR reset first, GPC MMU per chip, the
      built-in or `sw_nonctx` list, idle, P0260, PE master, ZCULL, LTC/FBP copies, the GM107 script with 0x619444 kept, SWDX PES mask, the
      exception enables of steps 13-22 per chip, the ZBC tables with their defaults) and the GM20B order; every input, the list, the VBIOS
      tables and the ZCULL words checked before the first write; BIT 'P' P0260 (`nvmaxwell_read_p0260`, truncation and bit-flip runs) and
      the GM107 script table (`nvmaxwell_read_gr_script`); FECS exception values (`nvmaxwell_gr_fecs_exceptions`). Step 24 is L8.
- [x] L6 firmware register lists `sw_nonctx`, `sw_ctx`, `sw_bundle_init`, `sw_method_init` (8.1) with truncation and bit-flip tests:
      paths per chip (none on GM107/GM108, which use the generated lists), parse with every rule, loader, list writer.
- [x] L7 bundle port and method-default port (11.1).
- [x] L8 FECS/GPCCS start (7.10, `nvmaxwell_gr_start` on `NvFalconGr`): NVIDIA firmware once the ACR has bootstrapped what it manages
      (`acr_done`; FECS everywhere, GPCCS except GM20B, whose `gr/gpccs_inst.bin` / `gpccs_data.bin` are loaded by PIO), CPUCTL or the
      alias, the 0x409800 handshake, watchdog 0x7fffffff, context / ZCULL / PM sizes; GM107/GM108 with nouveau's format: the files
      `nouveau/nv<chipset>_fuc409c/d`, `_fuc41ac/d` (`nvmaxwell_gr_read_firmware`) and the csdata of 7.10 built at compile time from the
      generated lists (`kNvMaxwellGm107Csdata`: hub, gpc_0 + gpc_1, tpc, ppc), checked word by word against an encoder in the test. The
      ACR boot itself is I5 / J1 / J2.
- [x] L9 global context buffers (11.2, `NvMaxwellGrContext`): page pool, bundle and attribute buffer sizes per scheme (Maxwell, GP100 with
      GP10B, GP102+ with gfxp), the patch writes 1-4 with every alignment and 2^40 check, the three attribute setups worked out by hand in
      the test for GM204, GP100 and GP104 (and the GM20B bundle depth), the 4 KiB MMIO patch list (`NvMaxwellPatchList`, all or nothing).
- [x] L10 golden context (7.10, `NvMaxwellGrGolden`): the FE power and FECS reset, the context pointer and instance bind (NVIDIA method
      3 with the image words, or nouveau's 0x409840 / push 1 / 0x409800 handshake), the "main" generation in the dGPU order (lists, idle,
      0x404154 saved and cleared, buffers, unit enables, floorsweeping, bundles, method defaults, the GM107 / GM200 / all-but-GP10B /
      GP102 fixups) and in the GM20B order, the idle timeout always restored, the save (method 9 or nouveau's 0x409b04 / 0x409000), the
      copy to system memory, the instance unbound on every path. NvMaxwellGrGoldenTest: both orders word by word, 16 bad inputs with zero
      writes, every handshake failure, a dead GPU and the allocation failure.
- [x] L11 per-channel context: golden copy with the main-image magic checked (NVIDIA firmware), the header words of both firmwares
      (`nvmaxwell_gr_context_header`), instance +0x210 / +0x214 bind and unbind (`nvmaxwell_gr_bind_context`); nothing written on a failure.
- [x] L12 ZBC GR tables (11.5): Maxwell write port, Pascal direct tables, GP102+ stencil; the table manager that keeps GR and LTC equal
      and reloads on resume.
- [x] L13 PGRAPH interrupts (14.2) with SET_SHADER_EXCEPTIONS (11.6) and the trapped-method read-out: every cause and trap unit of
      NVE0Kepler.md 14.4, GPC / TPC / SM traps bounded by the topology, FECS with nouveau's error codes, 0x400500 last.
- [x] L14 wait for GR idle (11.4).

### M. Copy engines (13.1; 18.14)

- [x] M1 CE interrupt status per scheme (GM107..GM206 0x104904.., Pascal 0x10440c..), launch error codes, clear.

### N. Display (12; 18.15)

- [x] N1 the display engine through NvEvo with the GM107 / GM200 / GP100 / GP102 classes and channel-control schemes
      (`NvMaxwellDisplayEngine`, pass 2 of the second round): section 12's table (`nvmaxwell_display_classes`: GM107_DISP 0x9470 / core
      0x947d on GM107 and GM108, GM200_DISP 0x9570 / 0x957d on GM200..GM206, GP100_DISP 0x9770 / 0x977d, GP102_DISP 0x9870 / 0x987d on
      GP102..GP108, with the GK110 base and GK104 overlay, overlay-immediate and cursor classes; none on the Tegra parts) must agree with
      DisplayEvo's identification of the same chipset, EVO2 with ctxdmas and the same push-register scheme, or the display is refused
      (Unsupported). Then DisplayEvo.md 7.3 / 7.5: one 128 KiB VRAM block (instance block 64 KiB aligned at +0, sync buffer at +64 KiB,
      core push buffer at +68 KiB), RAMHT reset, the SYNCBUF / VRAM / framebuffer ctxdmas bound for the core channel, the host flush
      before INST, the engine init, the core channel started on its VRAM push buffer, SET_CONTEXT_DMA_NOTIFIER and GET_CAPABILITIES, the
      boot state, the takeover of the heads the VBIOS lit on a 32 / 16 / 8 MiB scanout area, and hot plug on every DCB connector with a
      hot-plug pin. Every failing step undoes the earlier ones (`step()` names it). NvMaxwellDisplayTest (GM107 lit, GM204 and GP104 dark,
      every failure path).
- [x] N2 GM107 DP training patterns (0x61c110 / 0x61c12c), GM200 DP drive per lane, HDMI 2.0 scrambling (0x61c5bc) and the GM200 SOR
      routing words (0x612308 / 0x612388): DisplayEvo's `NvEvoDpSor`, `NvEvoHdmi` and `NvEvoOutputs` select them from the chip the unit
      hands them (`NvEvoOutputEngine` and `NvEvoSuperStage` over `nv_evo_identify_chipset` of the same chipset, checked in N1), and
      DisplayEvo's NvEvoDpTest / NvEvoOutputTest / NvEvoModesetTest check the words on these chips. The unit adds no register of its own
      here; its tests check that the engine and the stage are built for the chip (classes, push scheme) and run on the board's VBIOS.
- [x] N3 HD-audio presence (0x08a15c, falling back to 0x101034 on GM200 and 0x10ebb0 >> 8 on GP100 / GP102: DisplayEvo's
      `NvEvoOutputs::hda_sors`, NvEvoOutputTest), the GP102 channel start-up (the push word at 0x611494 + 0x10 x channel instead of
      0x610494, checked in NvMaxwellDisplayTest on GP104 against GM107 / GM204) and the channel error words (a core exception acknowledged
      with 0x90000000 at 0x6111f0 on GP104 and 0x6101f0 on GM204, counted by the engine; NvMaxwellDisplayTest).

### O. Thermal and fan (15; 18.16)

- [x] O1 temperature (GM107..GM206 0x020400 with fuse 0x0212a8; Pascal 0x020460), sensor set-up and the 20 ms settle.
- [x] O2 GM107 fan tachometer set-up and PWM fan control (0x10eb10..0x10eb24); shutdown of the thermal interrupts.
- [x] O3 Tegra thermal slowdown (0x020798, 0x020700.., 0x0202c8..), engine idle filters.
- [x] O4 GM107/GM108 core clocks and voltage (15: "GM107/GM108 use the Kepler clock and voltage code"; table 1.3 Clocks = GK104;
      NVE0Kepler.md 15.1-15.2; VideoBios.PerfTables.md 2-4, 7, 8). Done in wave 2d pass 1:
      - `NvMaxwellClock`: every read path of 15.1 (VCOs 0x00e800 / 0x00e820 with P forced to 1, the domain PLLs 0x137000 + idx x 0x20 of
        domains 0, 1, 2, 7 with their references 0x137120 / 0x137140, the dividers 0x137160 / 0x1371d0 with the crystal, 100 MHz and
        108 MHz sources, the select 0x137100, domains 7..15 on PLL 0x1370e0 or their divider, the post-divider 0x137250 with the PLL- and
        divider-path fields, the memory PLLs 0x132020 (fN of 0x132030) / 0x132000 (P in bit 28) chosen by 0x1373f4); the divider and PLL
        searches (P from vco_max, the M range from the input limits, N rounded, the smallest error), the choice between the paths (PLL
        only for mask 0xff87, the divider on a tie) with the PLL limits of the VBIOS PLL table by register; and the seven programming
        stages with their masks (0x7f, 0x7f, 0xff80, 0xff, 0xff80, 0x7f, 0xff80), the PLL lock wait (bit 17) and the select waits (2 s).
      - `NvMaxwellVolt`: the mode choice (PWM only with a PWM table and the VID_PWM GPIO 0x81, the mismatch fallback), PWM
        (0x020340 = 27648000 / frequency, 0x020344 = 0x80000000 | ceil duty, read back), GPIO VID (the VID functions' lines, the smallest
        table voltage at or above the request, sensing and mapping back), the speedo fuse (0x122634 = 0, fuse 0x3a8, 0x122634 = 0x41),
        the regulator from the VBIOS voltage and GPIO tables.
      - `NvMaxwellPerf`: the P-states of the perf table 0x40 with the boost clamp of the core domains, the cstep clock states the
        regulator can reach, the voltage map at the speedo and temperature, and a level change in the order of 15.1: voltage up, clocks,
        voltage down. The memory clock stays at its boot clock (7.4 step 9 / 15.3 gap) and the voltage never goes below the boot voltage
        (Decisions).
      - The device (stage Thermal): reads the levels on GM107/GM108 at start, reclocks nothing by itself; `set_performance_level()` with
        the sensor's temperature. Other chips: `perf_missing()` "no open clock control" (GM200+ gap below; the Tegra clocks belong to
        the Tegra unit).
      Tests: NvMaxwellClockTest (read paths, searches, choice, stage order and masks, round trip calc -> program -> read, timeouts, PRI
      errors, dead GPU), NvMaxwellPerfTest (regulator modes, speedo, VBIOS config, P-states and clock states, voltage order, floor,
      failure paths, bit flips over the tables), NvMaxwellDevicePostTest (GM200+ refuses), and (independent review after wave 2d pass 1)
      NvMaxwellDevicePerfTest: the started GM107 device on the board model with a VBIOS carrying BIT 'P' v2 (perf, voltage, vmap,
      cstep), BIT 'C' v2 with a PLL limits table that lists the gpc PLL, and a DCB whose GPIO table names the VID lines: the levels
      offered, nothing reclocked at start, the speedo read, level 1 raising the voltage on the VID lines before any clock register,
      gpc at 621 MHz on its PLL with the VBIOS limits (coefficients 3/69/1, select bit 0), the other domains on their dividers, the
      memory untouched, level 0 lowering the voltage after the clocks, bad levels refused with nothing written, stop() dropping the
      levels; a speedo of 0 (no voltage scaling, nothing written) and a PRI-error speedo read (boot clocks kept, reason named).

### P. Quirks (16; 18.17)

- [x] P1 every row of section 16 applied where its section is implemented (GR reset GP107/GP108 in B4, 0x000260 never written, remapper,
      HSMMU copies, fixed tile tables in L2, SM order in L2, VPR, ACR restart, helper invocation loads, compression fallback).
      Checked inside the started device in pass 4 of the second round (NvMaxwellGraphicsDeviceTest `quirks`): on GM107 over the whole
      start, PGRAPH, the channels and a 3D submission, 0x000260 is never written, PMC_ENABLE keeps GR on (no GP107/GP108 reset), 0x419f78
      bit 3 is cleared (helper invocation loads), the remapper and the HSMMU copies are not touched; on GP104 the remapper bit is
      cleared, 0x000260 and the HSMMU copies untouched. The other rows are checked where the device runs them: the GP107/GP108 GR reset
      (`nvmaxwell_gr_reset_quirk`, called by `nvmaxwell_gr_init`; NvMaxwellMcTest, NvMaxwellGrInitTest: the board model runs PGRAPH on
      GM107 only, see S1), the GP100 HSMMU copies and the remapper of the memory stage (NvMaxwellMemoryTest), the fixed tile tables and
      the SM order (NvMaxwellGrTopologyTest, used by the PGRAPH stage), the VPR scrub stage (NvMaxwellVprTest, NvMaxwellDeviceCeTest),
      the ACR restart (NvMaxwellSecureBootTest, NvMaxwellDeviceAcrTest), the Pascal compression fallback (NvMaxwellAddressSpaceTest). The
      GM20B row (0x100ce4 without ACR) does not apply: the unit always runs GM20B with ACR (Open gaps).

### Q. Device and upper interfaces (17; contract 3, 4)

- [x] Q1 the device class (`NvMaxwellDevice`, `NvMaxwellPci`, `NvMaxwellVbios`): done for the probe stage of 7 (the BAR walk of section 4
      with sizing under decode off, BAR0 through `driver_register_space`, PMC_BOOT_0 with Kepler / Volta / Tegra / dead chips refused before
      any write, MC and privring, the VBIOS shadow and tables, the posted test and devinit, the engine fuses, FB size and mixed density, the
      GP100 RAM scripts, LTC, thermal and the GM107 fan tachometer), every step undone on failure (PMC_ENABLE back, tree disarmed).
      Done in wave 2c pass 2: the memory stage (`NvMaxwellMemory`, stage `Bars`): MemoryAndFifo's VRAM allocator over the heaps, the
      flush page (a device page below 2^40), the two debug buffers of the big page size in VRAM, `nvmaxwell_fb_mmu_init` (GM107 global
      128 KiB, GM20x per space with 128 KiB spaces, Pascal per space 64 KiB), the tag store in VRAM with `nvmaxwell_tag_base` and
      `nvmaxwell_ltc_init` (none on the Pascal dGPUs), BAR1 (linear view of VRAM) and BAR2 (tables preallocated) with page tables in
      coherent system memory (`NvMaxwellSystemTables`) and 4 KiB instance blocks in VRAM written whole through the PRAMIN window and
      flushed before the bind; stop() unbinds BAR2 then BAR1 and gives everything back.
      Done in wave 2c pass 3: the PFIFO stage (stage `Fifo`, 7.7 steps 1-7): the channel count, USERD (channels x 0x200 rounded to
      2 MiB, in VRAM, mapped at a 2 MiB-aligned BAR1 window at the top of BAR1's linear view, the BAR1 TLB invalidated), then
      `nvmaxwell_fifo_init` (PBDMAs, PTOP engine list, 0x002254, interrupts) and PFIFO allowed in the stall tree; service() runs
      `nvmaxwell_fifo_intr` (with no channel yet: MMU faults recorded, BAR faults acknowledged through 0x001718, unknown bits masked,
      software methods not claimed, PBDMA errors counted). The VPR stage (7.6) on GP102..GP108 with the NVDEC falcon from PTOP: a VPR
      that stays locked (no scrubber.bin, a failed scrub) fails the start with every step undone. stop() writes 0x002140 = 0, gives
      the BAR1 window back to the linear view and frees USERD.
      Done in wave 2 pass 4: the ACR's memory (`NvMaxwellAcrMemory`, the `INvMaxwellAcrMemory` of 8.5 / 8.6 step 2 over the memory stage):
      the WPR area in VRAM with its alignment checked, the image written through the PRAMIN window with unaligned head and tail bytes
      merged (read, merge, write), the ACR address space (chip format and big page, tables in coherent system memory), HS copies in
      coherent system memory mapped at 4 KiB pages from 1 MiB with a guard page each and a TLB invalidate per map, the 4 KiB instance
      block in VRAM written whole, release() giving everything back (one invalidate, no writes to a dead GPU).
      Done in wave 2 pass 5: the ACR stage of the device (stage `Acr`, 7 step 6, 8.6 steps 1-4): `NvMaxwellSecureBoot` over
      `NvMaxwellAcrMemory` prepared after the VPR stage (files, WPR image in VRAM, ACR space, HS copies) and loaded (HS load on the PMU or
      SEC2 with the WPR check, the SEC2 RTOS on GP102..GP108, its PTOP interrupt bit allowed and passed to `service()`, a halted RTOS
      blocked); GM107 / GM108 skip it; a board without the files runs without PGRAPH (`acr_missing()` names the first missing file,
      nothing kept, no falcon written); any other failure fails the start after the unload was tried; stop() runs SEC2 UNLOAD and
      ucode_unload (`last_acr_unload()`) before the memory stage goes. NvMaxwellDeviceAcrTest.
      Done in wave 2 pass 6: the copy-engine stage (stage `Ce`, 7 step 7, 13.1, 14.1 "log, clear"): every CE that PTOP lists with an
      interrupt bit and that the chip's CE mask after the fuses has (GM107's PTOP CE1 is left masked and never read); a status the
      firmware left is cleared at the start (a PRI-error or dead read fails the start with everything undone); the PTOP bits join the
      stall tree; service() logs and clears each CE in its scheme (Maxwell launch error cleared with 0, Pascal code read only), counts
      launch errors and bits 13.1 does not name, and passes a bad read up without writing. NvMaxwellDeviceCeTest (GM107, GM204, GP104).
      Done in wave 2c pass 4: the PGRAPH stage (stage `Gr`, 7 step 8 after the CEs: 7.8, 7.9, 7.10, 11.2, 14.2; `NvMaxwellPgraph`):
      the topology, the firmware (nouveau's files on GM107 / GM108, the register lists on GM200+), `nvmaxwell_gr_init` with the VBIOS
      P0260 table and GR script (GM107 / GM200 need the VBIOS image) and the scripts environment, the FECS/GPCCS start (ACR chips first
      boot them through `NvMaxwellSecureBoot::boot_gr`), the GR address space (the memory stage's format and big page) with the page
      pool, bundle and attribute buffers and the context buffer mapped from 1 MiB with a guard page each, the generation channel's 4 KiB
      instance block bound to that space, the golden context generated once and kept, the PGRAPH PTOP bit joined to the stall tree and
      `nvmaxwell_gr_intr` run by service(). A board that cannot run PGRAPH (no ACR, no GR files, no VBIOS image) runs without it and
      says why (`gr_missing()`, the status line); any other failure fails the start with every step undone. NvMaxwellDeviceGrTest (GM107
      end to end, the kept image, the skip paths, three handshake failures, out of memory at every allocation).
      Done in wave 2 pass 2 of the second round: the display stage (stage `Display`, 7 step 7 after the CEs and before PGRAPH): the VBIOS's
      display tables (`NvMaxwellDisplayBios`), BAR1 windows for the CPU's view of the display's VRAM (`NvMaxwellBar1DisplayMemory`,
      carved downward from the USERD window), `NvMaxwellDisplayEngine`; its PMC bits (DISP, GPIO/I2C) join the stall tree and service()
      hands them to the display. It is skipped, with `display_missing()` saying why, when switched off (`display = false`), on a chip
      without an EVO display, without a DCB in the VBIOS, or without a CPU view of BAR1; any failing step of its start leaves the GPU
      running without it (everything given back, the step and status named), a lost GPU or a PRI error fails the start. stop() takes it
      down before the ACR and the memory stage. NvMaxwellDeviceDisplayTest (the skip paths; a start that reaches GET_CAPABILITIES on the
      board, which has no display engine model, and gives every window and block back; the BAR1 window allocator by itself).
      Pass 6 of the second round: the display comes up inside the device on the board's display engine
      (`tests/FakeNvMaxwellBoardDisplay.hpp`, S1). NvMaxwellDeviceDisplayTest `comes_up` (GM107, GM204, GP104, dark): the stage
      succeeds, `display_device()` runs, INST names the object block that a BAR1 window below USERD maps, the core channel runs on its
      push buffer there (the GP102 push register on GP104), SET_CONTEXT_DMA_NOTIFIER and GET_CAPABILITIES decoded from it, the display's
      PMC bits in the stall tree; `service()` hands a core channel exception to the display, acknowledged in the scheme's word
      (0x6101f0 / 0x6111f0), and a hot-plug edge; `stop()` takes the core channel down and turns the edges off, and a second device
      start brings it up again; `comes_up_lit` (GM107, head 0 lit by the VBIOS, a 1080p monitor on DCB output 0): the head taken over
      and shown from the 32 MiB scanout area in its own BAR1 window; `core_never_starts`: the GPU runs on without the display and keeps
      nothing of it. The PMU devinit of an unposted GM200+ board at device level (7.2, D3 inside the device): NvMaxwellDevicePostTest
      on GM204 (PMC_ENABLE bit 0x2000 reset) and GP104 (falcon 0x3c0 reset): DEVINIT loaded and run, completion by 0x10a040 bit 13,
      PRE_OS loaded and started, all before the first FB register, the device running, 0x000260 never written; a resume runs it again
      though 0x02240c says posted, a cold start of the posted board leaves the PMU alone; a VBIOS without PRE_OS; no BIT 'I', no BIT
      'p' and no DEVINIT entry refused before any PMU write; a DEVINIT that never completes fails the start after the 2 s wait with the
      PMU reset again and the board as it was.
      Wave 2 implementation pass 5 of the second round: the HS load success path and the GM200+ PGRAPH path at device level, on the
      board's PMU / SEC2 HS models (`tests/FakeNvMaxwellAcr.hpp`, S1). NvMaxwellDeviceAcrTest: GM204 (HS load on the PMU, v0 descriptor)
      and GP104 (on SEC2, v1 descriptor with the shadow copy, then the SEC2 RTOS) load, keep the WPR region the HS image reports inside
      the WPR area, find the image in VRAM where the instance block's ACR space says, unload on stop (SEC2 UNLOAD, HS unload) and load
      again on a restart; a WPR region that disagrees with the device's and a failing HS mailbox fail the start after the unload; a
      failing unload is reported (`last_acr_unload()`); a halted RTOS is blocked (EN_CLEAR) once. NvMaxwellDeviceGrTest
      `test_gp104_end_to_end`: GP104 PGRAPH through the ACR (BOOTSTRAP_FALCON for FECS, then GPCCS), the register lists, the FECS methods,
      the golden image (with its magic) kept. The devinit (7.2) now refuses an unposted board whose image has no BIT 'I' with
      `NoFirmware` ("not posted and no init table in the VBIOS"), before any script or PMU write, instead of `BadArgument`; the GM107 host
      devinit of an unposted board, at start and on resume, runs in NvMaxwellRegistrationTest `unposted_board`.
- [x] Q2 interrupts: a message line through `allocate_message_line`, the fast routine (`claim_interrupt`: the PMC leaves against the
      allowed masks, delivery held off, no lock), the thread half on DeferredWork under the instance mutex, the MSI re-arm only when the
      message is programmed, polling (service() and every probe read) when no line or no message. PRIVRING, LTC, THERM, PFIFO and (pass 6)
      the copy engines are the units allowed at this stage. NvMaxwellRegistrationTest and NvMaxwellInstanceThreadTest (three threads, 300 alarms, under ASan/UBSan).
- [x] Q3 `NvMaxwellRegistration.cpp`: vendor 0x10de, class 0x03, device IDs 0x1340..0x1d7f as six aligned blocks (compile-time checked to
      cover every PciIds row), the factory refusing missing services and platform devices, priority 1, `IDriverInstance`.
- [x] Q4 `probe()` (IGpuProbe: name from the PciIds tables, VRAM size, temperature); `display()` (pass 2 of the second round): the
      device's `NvEvoDisplayDevice` while the device runs and its display came up, null otherwise; the instance lends the device a CPU
      view of BAR1 through the register mapper (`NvMaxwellBar1Mapper`: each range mapped once and kept, as the mapper keeps it) or the
      options' aperture.
- [x] Q5 `shader_backend()`: `NvIsaPreVoltaBackend` for the chip's generation (`generation_for_chipset`), only while the device runs.
- [x] Q6 `graphics_device()`: channels, objects of 1.3, ZBC, software methods, faults reported (17). Done in pass 3 of the second round:
      everything below the adapter, in `NvMaxwellSubmission` (owned by the instance, lent to the device as `config.submission`, stage
      `Channels` after `Gr`): `open()` of a graphics channel (needs PGRAPH and the golden image; Unsupported otherwise) or a copy channel
      (CE n of PTOP), IDs 1..64, each in a TSG of its own (1.3; Pascal requires it), instance block, GPFIFO ring and push ring, context
      buffer, fence semaphores, the GR global buffers and the page tables all in coherent system memory under one address space of
      256 GiB (v1 with the space's big page, v2 on Pascal), mapped privileged where 11.2 needs it, with a guard page after each
      buffer; the objects of 1.3 bound by the kernel (3D, compute, inline-to-memory, 2D on subchannels 0-3, copy on 4) and
      SET_SELECT_MAXWELL_TEXTURE_HEADERS written TRUE on 3D (0x0f10) and compute (0x0218) (11.6); `submit()` validates the GF100
      stream (no SET_OBJECT, no software subchannels 5-7, no END_PB_SEGMENT, no engine method on an unbound subchannel, no run from the
      host range into the engine's, no truncated header), copies it into the push ring and kicks GP_PUT (10.4); fences are 16-byte
      SEMAPHORE releases after wait-for-idle plus NON_STALL_INTERRUPT, `wait()` / `finished()` poll the semaphore; `map()` / `unmap()`
      put client memory into the space; `add_zbc_*()` go to the kept ZBC manager (11.5); the device forwards MMU faults (by instance),
      fatal PBDMA errors (including a DEVICE interrupt: there is no software object, see Open gaps), PGRAPH traps, illegal methods and
      classes and data errors (by 0x409b00) to the submission, which recovers the channel in `service()` (14.3: `nvmaxwell_fifo_recover`
      with the device's engine reset hook: PMC reset bit of PTOP, GR brought up again from 7.9 with the kept golden image), marks it
      dead with the error kept and fails its fences; a `wait()` past the 2 s job timeout reports a hang, recovered the same way.
      Pass 4 of the second round: the adapter, `NvMaxwellGraphicsDevice` (`graphics::IGraphicsDevice`, made by the instance's
      `graphics_device()` at the first call while the device runs with PGRAPH and channels, dropped before the device stops or
      suspends). Over one graphics and one copy channel (the first CE PTOP lists): coherent buffers mapped pitch kind and read in place;
      B8G8R8A8Unorm / R8G8B8A8Unorm colour images (colour target A8R8G8B8 0xcf / A8B8G8R8 0xd5) and D32Float depth (ZF32), Texture2D,
      one level, block-linear with one-GOB blocks, mapped with GENERIC_16BX2 (0xfe) and ZF32 (0x7b, see Open gaps) kinds through the new
      `kind` argument of `NvMaxwellSubmission::map`; `write_pixels` / `read_pixels` through a pitch staging buffer and a copy-engine
      LAUNCH_DMA (pitch to block-linear and back), so the CPU never needs the GOB swizzle; vertex and fragment programs from TGSI through
      `NvIsaPreVoltaBackend`, placed by `place_program` in one 1 MiB code segment (SET_PROGRAM_REGION, the last 0x800 bytes unused),
      programs whose local memory exceeds 2 KiB per thread refused; the local-memory buffer sized as NVC0Fermi 11.5 step 5;
      pipelines with every `VertexFormat` (COMPONENT_BIT_WIDTHS / NUMERICAL_TYPE / SWAP_R_AND_B), eight vertex streams with per-instance
      streams and step rates (SET_VERTEX_STREAM_INSTANCE_A / FREQUENCY, the first instance's element as the stream start), the blend
      state (OGL factors and operations, the blend constant, the write mask), depth test / write / compare, cull and front face, and
      every unsupported field of `GraphicsPipelineDesc` refused; command buffers (`graphics::CommandRecorder`) translated into one GF100
      stream per `submit()`: the pass's targets, surface clip and CLEAR_SURFACE clears, viewport (scale and offset computed with
      `emulation::softfloat`) and scissor, the pipeline's state, the vertex streams and limits, push constants and texture handles as
      inline LOAD_CONSTANT_BUFFER (c[1], c[2]; the driver's base vertex / instance in c[0]), fresh TIC / TSC entries per bind in the
      pools (TEXHEAD_BL or its Pascal form, TSC with filters, anisotropy, address modes and the border colour), BEGIN / DRAW_VERTEX_ARRAY
      or DRAW_INDEX_BUFFER / END once per instance (INSTANCE_ID FIRST then SUBSEQUENT); a stream larger than one submission, or more
      binds than the pools hold, is run in parts. `submit()` waits for the fence; a channel the recovery marked dead is reopened with
      its initial state on the next call. `present()` copies the image to the display device (`display()`) and presents it. Features:
      blend state, instancing, lines and points, every vertex format, the address modes, separate filters, sampler state; limits 16
      attributes, 16 varyings, 16 texture units, 1 colour target, 8 vertex buffers, 4 KiB of push constants. Everything else the
      interface makes optional (compute, queries, stencil, MRT, multisampling, mipmaps, other formats, copies and resolves) is not
      offered, and commands that need it are refused (`GdFailure::Unsupported`). NvMaxwellGraphicsDeviceTest runs it on the GM107
      board with the host model and an engine model of LAUNCH_DMA and CLEAR_SURFACE (`tests/FakeNvMaxwellEngines.hpp`): set-up and
      its method stream, refused configurations, the pixel round trip with the bytes checked in the block-linear surface, clears seen
      by `read_pixels`, presentation, the full method stream of a textured, blended, instanced draw and of an indexed line draw (TIC /
      TSC contents decoded with the generated field tables), refused shaders, pipelines and command buffers (each leaving the device
      usable), the pools running over, a faulted channel reopened, a hung engine, and memory running out at every allocation of the
      set-up. Writing the test found a bug in the submission: a new channel reused its ID's fence slot with the value a closed channel
      left there, so its first fences read as passed before the host ran them; `open()` now clears the slot (NvMaxwellSubmissionTest
      `test_faults` checks it). Pass 5 of the second round: `pascal` runs it on the GP104 board (ACR, SEC2 RTOS, v2 page tables, class
      0xc197 on subchannel 0, the Pascal copy class on 4): a pixel round trip, a textured draw whose TIC entry is decoded with the
      Pascal TEXHEAD_BL table (ADDRESS_BITS48TO32 included) and a clear read back; `instance` runs it through DriverHost (Q7).
- [x] Q7 suspend / resume / shutdown (15, 8.6): done for the probe stage (suspend tears everything down, resume starts again with the
      devinit forced, a board whose VBIOS cannot be read is refused); pass 5: SEC2 UNLOAD and the HS unload run on every stop/suspend
      and the ACR is prepared and loaded again on resume (VRAM did not survive). Pass 4: the golden image and the ZBC manager are kept by
      the instance (`NvMaxwellPgraphKept`, freed on a stop or a failed first start, kept over suspend); the next start uses the image
      when FECS reports the same size (else generates again) and reloads every ZBC entry, the defaults only on the first start. Pass 3
      of the second round: the channels (`NvMaxwellSubmission`) are kept by the instance over suspend (released on stop and on a failed
      first start); a stop detaches them (each disabled, preempted, taken off its runlist and unbound, what was in flight failed), and
      the next start's `Channels` stage puts every live channel back (RAMFC written again, bound, its objects bound again) and submits
      the runlists again (15). Checked by NvMaxwellSubmissionTest `test_resume` with a stop and a new device start over the same
      submission, and since pass 5 of the second round by NvMaxwellGraphicsDeviceTest `instance`: the instance bound through DriverHost
      (BAR1 through the kernel's register mapper), its `graphics_device()` made once, used, dropped by suspend and made again after a
      real resume whose forced devinit runs the board's init scripts.

### S. Models

- [x] S1 `tests/FakeNvMaxwellBoard.hpp`: the PCI function and a BAR0 model written from the document (sections 1.2, 4, 5.1, 5.4-5.6,
      7.1-7.5, 15) driving the probe-stage bring-up through the registry; pass 3 added PFIFO (5.8, 7.7: PBDMA count, channels, runlists),
      PTOP (5.3: GR and three CEs on Maxwell; GR, two CEs, SEC2 and NVDEC on Pascal; an ignored MSPDEC record), VPR (`lock_vpr()`) and
      MMU_CTRL's invalidate slots. Pass 4: the board embeds the Falcon unit's `FakeNvGpu` (its BAR0 and clock), and `model_gr()` adds the
      GR topology registers, the FE power switch, FECS/GPCCS (`FakeNvFalconGr`, read only) and nouveau's mailbox of 7.10;
      `install_vbios()` puts a BIT image built with the VideoBios unit's `FakeNvVbiosImage.hpp` into the PROM window. The ACR file set of the tests is shared in
      `tests/FakeNvMaxwellFirmware.hpp` (pass 5, moved out of NvMaxwellSecureBootTest).
      Pass 2 of the second round: `tests/FakeNvMaxwellDisplayVbios.hpp`, a display VBIOS written from VideoBios.md 6 (DCB 4.1 with a
      TMDS and a DP output, CCB 4.1 PMGR entries, GPIO 4.1 with the two hot-plug lines, connector table 0x40), used on DisplayEvo's
      model and in the board's PROM window (the board's display engine: pass 6 below).
      Pass 3 of the second round: `tests/FakeNvMaxwellHost.hpp`, the host (PFIFO scheduler and PBDMA) written from 9.1, 9.2, 10.1-10.4,
      14.3, 14.4 and NVE0Kepler.md 10.7-10.8: channel RAM bind / enable / disable, runlist submit read from VRAM (TSG headers checked,
      Pascal channels outside a TSG and instances that differ from channel RAM are violations), RAMFC read from the instance block, its
      own v1 / v2 page-table walk, GPFIFO entries and the GF100 method stream executed (SET_OBJECT checked against the runlist's classes,
      semaphore release and acquire, non-stall interrupt, engine methods logged with their class), MMU faults on HOST0 and PBDMA errors
      raised; it runs on the board's virtual clock.
      Pass 4 of the second round: the host takes an engine model (`engine`, with `gpu_memory()` for the channel's space) and clears a
      channel's halt when the channel is enabled again (a recovered channel's ID reused); `tests/FakeNvMaxwellEngines.hpp` models the
      copy class's LAUNCH_DMA (pitch and one-GOB block-linear surfaces) and the 3D class's CLEAR_SURFACE of colour target 0 and the
      ZF32 depth target, recording what it was asked for and refusing other block sizes.
      Pass 5 of the second round: `tests/FakeNvMaxwellAcr.hpp`, the PMU and (GP102+) SEC2 as the Falcon unit's `FakeNvFalcon` on the
      board, with an HS model written from 8.5-8.8 (the boot-loader descriptor in DMEM, the instance block bound through the falcon's
      context bind word, the ACR space walked, the flcn_acr_desc read, the WPR query register 0x100cd4 answered, the WPR header list
      checked in VRAM, the mailbox written; assumptions H1-H5 in its header) and the SEC2 RTOS through the Falcon unit's
      `FakeNvFalconRtos` (BOOTSTRAP_FALCON, UNLOAD); `tests/FakeNvMaxwellWalk.hpp`, the v1 / v2 page-table walk moved out of the host
      model, with big-page tables (v1 PDE low half, v2 PD0 bytes 0..7) added; `FakeNvMaxwellBoard::pramin_vram()` (VRAM rebuilt from
      the PRAMIN writes), the golden image's magic written by NVIDIA's FECS firmware model (`golden_save_image`), `unpost()` and an
      init table in `install_vbios(true)` (one INIT_ZM_REG that sets 0x02240c bit 1); `FakeNvMaxwellBar1Mapper` in FakeNvMaxwellHost.hpp
      (BAR1 through the register mapper, backed by the host's VRAM where BAR1's page tables map a contiguous run); `add_gr_lists()` in
      FakeNvMaxwellFirmware.hpp.
      Pass 6 of the second round: `tests/FakeNvMaxwellBoardDisplay.hpp`, the board's display engine: BAR0 0x610000..0x6fffff routed to
      DisplayEvo's engine model (`tests/FakeNvEvoDisplay.hpp`, read only) for the board's chipset, every other offset the board's BAR0,
      given to the device as its BAR0; the core channel's push buffer found by the VRAM address of the push word (0x610494 or, on
      GP102+, 0x611494) in the CPU view of the BAR1 window that maps it (`BoardDisplayAperture` plus the device's BAR1 translation),
      GET_CAPABILITIES and UPDATE answered in the notifier of the sync buffer 64 KiB into the INST block (DisplayEvo 7.3 / 7.5, 9.4),
      four heads and SORs, `light()` for a head the VBIOS left lit (1080p60 on SOR 0); its assumptions are in its header.
      `tests/FakeNvMaxwellPmuDevinit.hpp`, an unposted GM200+ board's PMU devinit: a VBIOS with BIT 'I' (v1, 0x1c bytes: the devinit
      tables and boot scripts) and BIT 'p' (v2: the falcon application table with DEVINIT and PRE_OS descriptors of 7.2 step 2, the
      argument block of step 5 inside DEVINIT's data), and the PMU (the Falcon unit's `FakeNvFalcon`, read only, with the chip's
      reset) whose DEVINIT checks every byte the host loaded (IMEM boot and secure main code, DMEM data, tables and scripts at the
      argument slots, 0x10a040 = 0x5000), sets 0x02240c bit 1 and halts with mailbox bit 13, unless told never to complete; PRE_OS
      checked the same way; any other start passed on (for the ACR's HS model on the same PMU) or reported.

## Parts

| Section of the document | File | Host test | State |
|---|---|---|---|
| Companions PciIds, GrInit | `generate_tables.py` -> `NvMaxwellPciIds.hpp`, `NvMaxwellGrLists.hpp` (generated) | NvMaxwellChipTest | complete |
| 5 registers (prose tables) | `NvMaxwellRegisters.hpp` | every test | the registers of the parts done so far |
| 1.1-1.3, 11.2 constants, 11.6 | `NvMaxwellChip.hpp/.cpp` | NvMaxwellChipTest | complete |
| 4, 5.1, 7.1, 16 GR reset | `NvMaxwellMc.hpp/.cpp` | NvMaxwellMcTest | complete |
| 5.4, 7.3, 14.1 privring | `NvMaxwellPrivring.hpp/.cpp` | NvMaxwellPrivringTest | complete |
| 5.6, 7.5, 9.3, 11.5 LTC side | `NvMaxwellLtc.hpp/.cpp` | NvMaxwellLtcTest | complete |
| Companion KindTables | `generate_tables.py` -> `NvMaxwellKinds.hpp` (generated) | NvMaxwellMmuTest | complete |
| 5.5, 7.4 frame buffer and MMU set-up | `NvMaxwellFb.hpp/.cpp` | NvMaxwellFbTest | complete (needs MemoryAndFifo, VideoBios) |
| 9.1, 9.3, 9.4, 5.7 invalidates | `NvMaxwellMmu.hpp/.cpp` | NvMaxwellMmuTest | complete except the page tables (G2) |
| 5.7, 14.3 replayable fault buffer | `NvMaxwellFaultBuffer.hpp/.cpp` | NvMaxwellFaultBufferTest | complete |
| - | `NvMaxwellMemFifo.hpp/.cpp` | NvMaxwellFbTest, NvMaxwellMmuTest | the chip description for MemoryAndFifo, its wait result, the read watch |
| 7.8, 7.9 step 8 | `NvMaxwellGrTopology.hpp/.cpp` | NvMaxwellGrTopologyTest | complete |
| 9.1-9.3 address spaces, page tables, compression tags | `NvMaxwellAddressSpace.hpp/.cpp` | NvMaxwellAddressSpaceTest | complete (needs MemoryAndFifo) |
| 5.3, 5.8, 7.7 PFIFO init, PTOP engines, USERD | `NvMaxwellFifo.hpp/.cpp` | NvMaxwellFifoTest | complete |
| 10.1-10.3 channels, TSGs, runlists, preempt | `NvMaxwellChannel.hpp/.cpp` | NvMaxwellChannelTest | complete (needs MemoryAndFifo) |
| 14.3, 14.4, 15.7 of NVE0Kepler PFIFO / PBDMA interrupts, MMU faults, recovery | `NvMaxwellFifoIntr.hpp/.cpp` | NvMaxwellFifoIntrTest | complete (needs MemoryAndFifo) |
| 8.1 firmware register lists | `NvMaxwellGrFirmware.hpp/.cpp` | NvMaxwellGrFirmwareTest | complete |
| 14.2, 11.6 PGRAPH interrupts | `NvMaxwellGrIntr.hpp/.cpp` | NvMaxwellGrIntrTest | complete |
| 7.2 posting and fuses | `NvMaxwellDevinit.hpp/.cpp` | NvMaxwellDevinitTest | complete (needs VideoBios, Falcon) |
| 11.1 bundle / method-default ports, 11.4 GR idle | `NvMaxwellGrPorts.hpp/.cpp` | NvMaxwellGrPortsTest | complete |
| 11.5 ZBC GR side and table manager | `NvMaxwellZbc.hpp/.cpp` | NvMaxwellZbcTest | complete |
| 7.6 VPR scrub | `NvMaxwellVpr.hpp/.cpp` | NvMaxwellVprTest | complete (needs Falcon) |
| 7.9 PGRAPH init, VBIOS P0260 and GR script | `NvMaxwellGrInit.hpp/.cpp` | NvMaxwellGrInitTest | complete except GP10B (gap) |
| 7.10 FECS/GPCCS start, csdata | `NvMaxwellGrStart.hpp/.cpp` | NvMaxwellGrStartTest | complete except the golden context (L10) |
| 8.1-8.8 ACR secure boot, SEC2 and Tegra PMU RTOS | `NvMaxwellSecureBoot.hpp/.cpp` | NvMaxwellSecureBootTest, NvMaxwellDeviceAcrTest | complete; the device (Q1) supplies the memory |
| 11.2 global context buffers, patch list, context image, instance pointer | `NvMaxwellGrContext.hpp/.cpp` | NvMaxwellGrContextTest | complete |
| 7 step 4, 7.4 steps 4-8, 7.5 steps 2-3, 9.4 the device's memory stage | `NvMaxwellMemory.hpp/.cpp` | NvMaxwellMemoryTest, NvMaxwellRegistrationTest | complete |
| 8.5, 8.6 step 2 the ACR's memory (WPR area, ACR space, HS copies, instance block) | `NvMaxwellAcrMemory.hpp/.cpp` | NvMaxwellAcrMemoryTest, NvMaxwellDeviceAcrTest | complete; the device creates it in its ACR stage (Q1) |
| - | `NvMaxwellFalconStatus.hpp` | NvMaxwellVprTest | the Falcon unit's status in the unit's terms |
| 13.1 copy engines | `NvMaxwellCe.hpp/.cpp` | NvMaxwellCeTest | complete |
| 15 thermal and fan | `NvMaxwellTherm.hpp/.cpp` | NvMaxwellThermTest | complete |
| 15 clocks and voltage (GM107/GM108, Kepler code of NVE0Kepler.md 15.1-15.2) | `NvMaxwellClock.hpp/.cpp`, `NvMaxwellVolt.hpp/.cpp`, `NvMaxwellPerf.hpp/.cpp` (`tests/FakeNvMaxwellPerf.hpp`) | NvMaxwellClockTest, NvMaxwellPerfTest, NvMaxwellDevicePerfTest, NvMaxwellDevicePostTest | complete (O4); memory reclock an open gap; GM200+ an open gap |
| - | `NvMaxwellStatus.hpp`, `NvMaxwellPoll.hpp` | every test | the unit's status codes, the dead / PRI-error read check, the register wait, the masked write with the BOOT0 dead check |
| 7.10 golden context | `NvMaxwellGrGolden.hpp/.cpp` | NvMaxwellGrGoldenTest | complete |
| Companions Methods3D, MethodsOther, Descriptors | `generate_tables.py` -> `NvMaxwellMethods.hpp`, `NvMaxwellDescriptors.hpp` (generated) | NvMaxwellMethodsTest | complete |
| 4 PCI function | `NvMaxwellPci.hpp/.cpp` | NvMaxwellRegistrationTest | complete |
| VideoBios 6 (shadow, tables, script environment) | `NvMaxwellVbios.hpp/.cpp` | NvMaxwellRegistrationTest | complete; unposted GM107 boards run the init scripts (`unposted_board`), unposted GM204 / GP104 boards the PMU devinit (NvMaxwellDevicePostTest) |
| 7 bring-up, 14.1 dispatch, 17 probe | `NvMaxwellDevice.hpp/.cpp` | NvMaxwellRegistrationTest, NvMaxwellDeviceAcrTest, NvMaxwellDeviceCeTest, NvMaxwellDeviceGrTest, NvMaxwellDeviceDisplayTest, NvMaxwellDevicePostTest, NvMaxwellSubmissionTest | complete (Q1): every stage of 7, the ACR and GM200+ PGRAPH included |
| 12 with VideoBios 6 / 12: the display tables and scripts | `NvMaxwellDisplayBios.hpp/.cpp` | NvMaxwellDisplayTest, NvMaxwellDeviceDisplayTest | complete (needs VideoBios, DisplayEvo) |
| 12, DisplayEvo 6.3, 6.5, 7.3, 7.5, 12.13.2: the display engine, BAR1 windows | `NvMaxwellDisplay.hpp/.cpp` | NvMaxwellDisplayTest, NvMaxwellDeviceDisplayTest | complete (needs DisplayEvo) |
| 7 step 8, 7.8-7.10, 11.2, 14.2, 15 the device's PGRAPH stage and kept state | `NvMaxwellPgraph.hpp/.cpp` | NvMaxwellDeviceGrTest | complete |
| 10, 11.2, 11.5, 11.6, 14.3, 14.4, 15, 17 command submission: channels, objects, fences, validator, recovery | `NvMaxwellSubmission.hpp/.cpp` | NvMaxwellSubmissionTest | complete (the new channel's fence slot cleared since pass 4) |
| 1.3, 9.5.5, 11.5, 11.6, 17; Methods3D, MethodsOther, Descriptors; ShaderIsa 7, 9 the 3D device | `NvMaxwellGraphicsDevice.hpp/.cpp`, `NvMaxwellInstance::graphics_device()` | NvMaxwellGraphicsDeviceTest (engine model `tests/FakeNvMaxwellEngines.hpp`) | complete for the features it offers (Q6); compute and the other optional features not offered |
| contract 3.11, 3.14 | `NvMaxwellInstance.hpp/.cpp`, `NvMaxwellRegistration.cpp` | NvMaxwellRegistrationTest, NvMaxwellInstanceThreadTest | probe stage, `display()` |

## Never run on hardware

No Maxwell or Pascal GPU was driven, and QEMU models no NVIDIA GPU. Every sequence is checked against register models written from the
document. The kernel reaches the unit through `NvMaxwellRegistration.cpp`; a kernel image binds it to a Maxwell / Pascal function and
runs the probe stage, which reads the VBIOS and the sensors and leaves the engines alone.

## Open gaps

| Gap | Cause |
|---|---|
| Every value in the document | Nothing was run on hardware (document section 19, "Needs a hardware test"). |
| Compression on the Pascal dGPUs (GP100..GP108) | No source says who programs the tag store base there (19). `nvmaxwell_tag_plan` answers Unsupported for them (and `nvmaxwell_ltc_init` refuses a base); mappings use the uncompressed fallback kinds, as nouveau does. GP10B uses the nvgpu form of 7.5. |
| NVDEC / NVENC decoding and encoding | No firmware exists in linux-firmware (8.1, 19). Only the VPR scrubber runs on NVDEC. |
| GP10B compressed pages above 2^40, and on 2 MiB pages | The PTE v2 tag field (53:36) shares bits with the system-memory address (bits 53:8), and a 2 MiB PTE has one tag field for 32 tag lines. nvgpu's GP10B rule (9.3) leaves both open; such mappings use the uncompressed kind. |
| GM20x 64 KiB compressed pages whose physical bit 16 differs from their offset's | With NVIDIA's rule (9.2) two pages of one 128 KiB line would select the same half. The unit maps them with the uncompressed kind (reported in `NvMaxwellMapping::compressed`). |
| GP106: the write-violation bit of the MMU privilege-level mask | 7.4 says nvgpu clears "the write-violation bit of the MMU priv-level mask" on GP106 but names no register or bit, so nothing is written. Needs the register from the document (19). |
| GP10B PGRAPH init | 7.9 gives the dGPU steps and the GM20B order only; `nvmaxwell_gr_init` answers Unsupported on GP10B. The GP10B sequence belongs with the Tegra unit (Tegra.md) or needs a GP10B list in this document (19). |
| Size of a VPR region the scrubber could not release | 7.6 says the top of VRAM stays unused but gives no size; `nvmaxwell_vpr_scrub` reports `locked`, and the device (Q1) cannot carve out an exact range until the document names the VPR range registers of GP102+. |
| GM107/GM108 context-switch firmware | nouveau's own FECS/GPCCS firmware is compiled into nouveau and is not a file; the unit loads the optional files `nouveau/nv117_fuc409c/d`, `fuc41ac/d` of 8.1 and reports NoFirmware without them. Writing an own falcon firmware is outside the document. |
| GM20B GPC MMU without ACR | Tegra.md adds 0x100ce4 = 0xffffffff with a read-back when GM20B runs without ACR; 7.9 does not, and the unit always runs GM20B with ACR (NVIDIA firmware), so the write is not made. |
| g84 thermal alarm registers on GM107..GP108 (0x020480 / 0x020484, 0x0204c0, 0x0204c4) | 15 says nouveau programs none of them on these chips and nvgpu none on GP106, and 19 lists whether they still work as a hardware test. The unit names them (`kThermAlarm*` in NvMaxwellTherm.hpp), programs no threshold and polls the sensor like nouveau. EVT_EXT_THERM (0x020700 + 4 x event) is done for the Tegra slowdown (O3). |
| Software objects (NVIF_CLASS_SW_GF100: methods on subchannels 5-7) | Neither the document nor its companions name a software class or its methods (1.3 lists the hardware classes only; the software method 0x1528 of L13 is PGRAPH's). The submission binds no software object, its validator refuses methods on subchannels 5-7, and a PBDMA DEVICE interrupt (a method the host could not route) is a channel error that recovers the channel. Needs the class and its methods in the document (19). |
| Fences older than the last 32 failures | `FenceTimeline` remembers the last 32 failed fences (Hardware/Driver/Fence.hpp); a channel has at most 32 submissions in flight, so every fence its failure abandons answers Failed, but a fence waited for after 32 later failures answers Done. |
| The depth kind of the 3D device (0x7b) | MemoryAndFifo.Tables.md lists 0x7b as a valid uncompressed kind (the fallback of 0x86-0x89) but names no kind; that 0x7b is ZF32 comes from Mesa's gm107 `dev_mmu.h` (read-only reference, nothing copied). Needs the kind names in the document (19). |
| Units of the copy class's block-linear surface fields | MethodsOther.md gives the fields of SET_SRC/DST_WIDTH and ORIGIN but not their units; the device gives widths and X in bytes, as NVK's copy code does (read-only reference). LINE_LENGTH_IN is in bytes with MULTI_LINE_ENABLE. Needs a hardware test (19). |
| The GOB layout inside a block-linear surface | No document gives the swizzle of the 64-byte by 8-row GOB. The device never touches block-linear bytes from the CPU (pixels go through the copy engine); the size of a surface with one-GOB blocks is taken as ceil(bytes per row / 64) x 64 x ceil(rows / 8) x 8 (MemoryAndFifo 9.5.5 names the GOB size only). The engine model of the test lays bytes out row by row inside a GOB. |
| SET_GLOBAL_BASE_VERTEX_INDEX | Methods3D.md lists it without a description; the device writes the draw's vertex offset there for an indexed draw (0 otherwise), and the programs also get it in c[0][0]. Needs a hardware test. |
| Texture levels, LOD bias and LOD clamps | Descriptors.md gives TSC's MIN/MAX_LOD_CLAMP and the bias fields without their number formats, and TEXHEAD's level fields without the level layout of a block-linear mip chain. The device offers one-level images only and refuses a sampler whose bias or minimum LOD could change the choice between two different filters. |
| The 3D device on AArch64 | `Graphics3D/IGraphicsDevice.hpp` needs floating-point registers that the AArch64 kernel is built without (`-mgeneral-regs-only`); the device file is empty there and `graphics_device()` answers null (R5). |
| GDDR5 memory reclock on GM107 and GM20x (7.4 step 9) | 7.4 points to the Kepler RAM code; NVE0Kepler.md 15.3 runs it as a MEMX script on the PMU, which needs nouveau's own PMU program (not a file; the Kepler unit lists the same gap, K3). The boot memory clock is kept. |
| The voltage-map temperature without a sensor reading | `set_performance_level()` passes the sensor's temperature (15) to the voltage map's mode-1 entries; on a GM107/GM108 whose fuse 0x0212a8 says the sensor is unusable it passes 0 degrees C. No document says what a driver should use then; needs a hardware test (19). |
| The PLL limits of the domain PLLs 0x137000 / 0x137020 / 0x137040 / 0x1370e0 | 15.1 takes them from the VBIOS PLL limits table by register; no real GM107 image was available, so whether its table lists them is untested. A domain whose PLL the table does not list stays on the divider path. |
| dGPU clocks, voltage and fan on GM200..GP108 | The PMU firmware NVIDIA uses is not available (15, 19); the boot clocks are used and the VBIOS PRE_OS application keeps the fans under control. |

### Decisions taken by the unit

| Decision | Why |
|---|---|
| GP106 takes the GP104 GR variant and constants (topology maxima 6/5/3, tpc_per_gpc 5, the GP102/GP104 row of 11.2) | Table 1.3 lists the GR variants as "GP102/GP104/GP104/GP107", and the tables of 1.3, 7.8 and 11.2 have no GP106 row. Settled from nouveau's chip table (`nv136` uses `gp104_gr`; read-only reference, nothing copied). |
| GM108 has neither NVDEC nor NVENC | Table 1.3 writes "1 / 0x3 (GM108: none)"; nouveau's `nv118` entry lists neither engine (read-only reference). |
| Poll intervals: 10 us for waits up to 20 ms, 100 us for the 2 s waits | The document gives only the timeouts. |
| Command submission is owned by the instance and attached by the device on each start | 15 loses every engine's state on suspend, but the system memory a channel lives in survives; keeping the channels in the instance lets a client's channel IDs and fences stay valid over a suspend, and the stage resubmits the runlists. |
| Every channel memory in coherent system memory, one shared address space, runlists in VRAM after USERD | A per-client space needs a client model the contract does not define yet; one space keeps the GR global buffers (11.2) mapped once. 10.2 puts runlists in VRAM or non-coherent memory; the USERD block already sits in VRAM behind the CPU's BAR1 view, so its spare tail holds them. |
| The 3D device's images are block-linear with one-GOB blocks, its pixel transfers synchronous copy-engine copies | A pitch colour target cannot be combined with a depth target (the 3D class drops the depth buffer when a colour target is pitch-linear, as Mesa's nvc0 state validation does), so targets must be block-linear; one-GOB blocks need no tiling choice per size, and the copy engine moves pixels between a pitch staging buffer and the surface, so no CPU code depends on the unknown GOB swizzle. |
| The 3D device's descriptors are fresh TIC / TSC entries per bind and per submission, the pools invalidated at each submission's start | No descriptor cache to keep coherent with destroyed images; 256 entries per submission, a larger command buffer runs in parts. |
| Push constants and texture handles as inline constant-buffer loads | LOAD_CONSTANT_BUFFER is ordered with the draws in the stream, so one buffer serves every draw of a submission, and the CPU never writes memory a running draw reads. |
| Fences by polling the semaphore (1 ms) rather than waking on the non-stall interrupt | The interrupt carries no channel; the poll bounds the latency the same way and works on a polled device. A job older than 2 s (the document's poll limit) is a hang. |
| GM107/GM108 levels never take the voltage below the boot voltage | The memory reclock (15.3) is an open gap, so the memory keeps its boot clock whatever the level names; the boot voltage is the one known to carry it. A level whose voltage map value is lower runs at the boot voltage (`NvMaxwellPerfReport::floored`). |
| The divider path's fixed source is the strap's crystal | 15.1 writes "27000" (the 27 MHz boards); a 25 MHz board's dsrc 0 runs at 25 MHz, so the exact-source test compares with the crystal the strap names. |
| The VCO source keeps bit 8 of the current source word | 15.1 writes dsrc = 3 after computing from the VCO "from the current source register"; keeping bit 8 keeps that VCO (0xe820) selected, so the result is the one computed. |
| Domains 7..15: divider path from the source with bit 8 cleared; PLL path only when the source already reads bits 1:0 = 3 | No stage writes their source or source divider (stage 1 is 0x7f), stage 3 clears bit 8 and stage 7 sets only bits 30 and 8; the reading of 15.1 takes the PLL path only for bits 1:0 = 3. The calculation gives what the stages leave in the hardware. |
| Domains 8..15 on the PLL path take PLL 0x1370e0 as the level leaves it | 15.1 says "the hubk06 frequency of the same level"; the unit uses hubk06's new PLL output (before its post-divider), 0 when hubk06 goes to its divider (stage 4 disables the PLL), or the PLL as it runs when hubk06 is not in the level. |
| Stage 5 writes the post-divider with its enable bit (masks 0x80003f00 / 0x8000003f) | 15.1's masks (0x3f00 / 0x3f) leave bit 31 as it was, which would make the field written take effect only when the firmware had already enabled the divider; mdiv carries bit 31 exactly when a division is wanted. |
| Domains 0..6 keep their post-divider | Stage 5 runs for 7..15 only (15.1 says 0-6 "get their post-divider through the divider or PLL setting alone"); the calculation applies the post-divider those domains have now. |
| 0x132020's fN term is summed in 16 bits | 15.1 gives fN as a 16-bit field and (fN + 4096); the sum is taken in the field's 16 bits (fN = 0xf000 gives no fraction). |
| The speedo fuse is read directly at 0x0214a8 | The fuse block of these chips is read at 0x021100 + offset without the Kepler enable dance, as the sensor fuse 0x0212a8 of 15 is. |
| The validator refuses SET_OBJECT, subchannels 5-7 and END_PB_SEGMENT | The kernel binds the objects (a client could otherwise bind any class on GR's runlist), no software object exists, and END_PB_SEGMENT would end the entry before the fence. |
| A read of 0xffffffff in any poll ends it with DeviceLost; a 0xbadf.... value with PrivError | A register never reads all-ones; PRI errors read as 0xbadf.... (6). |
| Privring acknowledge: poll the command register's bits 5:0 for 2 s every 20 us | nouveau waits 2 s, nvgpu 100 x 20 us; the longer bound with nvgpu's interval. |
| GM20B ring reset on a privring fault repeats the whole start-up of 7.3 | 14.1 says "reset the ring (7.3)". |
| GM20B ring start-up writes 0x1200a8 = 0 (SLCG) before command 4, as GP10B does | 7.3 step 3: nvgpu loads the privring SLCG setting just before the start command; 5.4 gives the field. |
| An all-ones PMC_ENABLE is a lost device only when PMC_BOOT_0 is all-ones too | 7.1 writes 0xffffffff to PMC_ENABLE, so a live chip may read it back as all-ones; PMC_BOOT_0 never does. |
| A PRI error is a value whose top 16 bits are 0xbadf | Section 6 gives the pattern as "0xbadf....". |
| The golden-context generation channel's instance block and context buffer are in coherent system memory; the instance word target is 2 (0x20000000, coherent) | 7.10 gives only the VRAM form of the word; `nvmaxwell_gr_golden` reads and writes both through CPU views, and the target codes are MemoryAndFifo's (VRAM 0, coherent 2, non-coherent 3). The page pool, bundle and attribute buffers are in coherent system memory too (11.2 allows any target). |
| PGRAPH is skipped, not failed, without the ACR, the GR files or (GM107 / GM200) the VBIOS image | The rest of the device is still useful (probe, display later); the reason is in `gr_missing()` and the status line, as the ACR's missing file is. |
| The golden image and the ZBC manager are kept by the instance, not by the device | The device is rebuilt on every resume; the image does not depend on VRAM (it lives in system memory) and 15 asks for the ZBC tables to be reloaded. A different chipset, firmware kind or context size makes the image useless and it is generated again. |
| The MSI re-arm of GM107..GM206 is a byte write at 0x088068 | Section 4 names a config byte; a 32-bit write would also change the three bytes beside it. |
| ZCULL bank words take tiles i + j < tpc_total only; the tile loop stops at tpc_total | 7.9 step 8 leaves open what tiles past tpc_total contribute (tile_nr may be up to 32). nouveau's `gf117_gr_init_zcull` stops at tpc_total (read-only reference, nothing copied); with that bound the tiles past tpc_total are never read, so the tile loop need not fill them. |
| The GM107 alpha/beta loop keeps "the lowest `abits` set bits" as 7.8 step 4 says, by removing set bits from the bottom | `abits` is always all or none of a PPC's TPCs, so the result does not depend on which bits are kept. |
| tpc_per_gpc: GP106 5 (GP104 GR), GP108 3 (as GP107) | 7.8 step 9 lists GM200, GP100, GP102, GP104, GP107, GP10B and GM20B only. |
| ZBC stencil on the LTC side on GP102..GP108 and GP10B | 11.5 says "GP102+"; GP10B (0x13b) comes after GP102 and has the GP102 PGRAPH ZBC layout. |
| Masked writes (`nvmaxwell_update`) treat an all-ones old value as a lost device only when PMC_BOOT_0 is all-ones too | Thermal and ZBC registers may legitimately hold all-ones. |
| Pascal TSENSE (0x020460) gives a reading only with bit 29 set; bits 16:3 are a signed 14-bit value in 1/32 degree | 15 names the fields; a state of "shadow only" (bit 30 without 29) is taken as no reading, as nouveau does (read-only reference). |
| A GM107..GM206 temperature above 0xffff degrees is refused (BadArgument) | Overflow guard on the x1000 conversion; no real reading comes near it. |
| The thermal interrupt shutdown is done on every dGPU with a thermal block | 15 gives it for the family without a chip list. |
| Fan RPM = (0x00e728 & 0xffff) x 30 while 0x00e720 bit 0 is set | The pulse rule of NVE0Kepler.md 15.2, which 15 refers to. |
| Tegra slowdown: CLK_TIMING(0) bit 16 enables gradual slowdown; GATE_CTRL idle filter exponent bits 12:8, mantissa 15:13; EVT and table registers written whole; FECS and HUBMMU idle filters written 0 | The document names the registers but not these fields; settled from nvgpu's `therm_gm20b` / `therm_gp10b` (read-only reference, nothing copied). |
| Engine idle filters only on GM20B, GP10B (exp 9, mant 2) and GP106 (exp 2, mant 1); Unsupported elsewhere | 15 gives values for those chips only. |
| CE interrupt: every status bit is written back, the mask is only reported, the Pascal launch error register is not cleared | 13.1 clears by writing the status; it names a clear of the launch error only on Maxwell (write 0). |
| ZBC Maxwell port: the four data words are written only when the format is not 0; format, index and trigger always | A format of 0 disables the entry, which needs no data. |
| ZBC entries keep the GR (ds) and LTC (l2) words apart | NVC0Fermi.md 11.8, which 11.5 refers to, gives both words per entry. |
| ZBC defaults: four colours (ZERO, UNORM_ONE, RF32 0.0, RF32 1.0) and two depths (FP32 0.0, 1.0); no stencil defaults | The NVC0Fermi.md 11.8 defaults; the document gives none for stencil. Stencil formats are accepted as 1..0x7f (the field width), since no format is named. |
| 0x40020c (bundle data high) is never written | The generated bundle lists are 32-bit. |
| The PMU devinit completion waits for mailbox bit 13 only | 7.2 step 6 says either test works; the VideoBios unit's `run_pmu_devinit` uses bit 13. |
| The posted decision reads 0x02240c once itself (dead / PRI check), then asks `nv_vbios::posted_state` | The VideoBios function returns no error, so a lost device would look like "needs devinit". |
| The MMU set-up of 7.4 steps 4-8 is the unit's own sequence, not `nvmf_mmu_setup` | MemoryAndFifo copies the HSMMU registers on every Pascal chip (7.4 step 8 says GP100 only) and clears bit 0 of 0x100c80 in the per-space mode (9.1: bit 0 unchanged). |
| GM200+ debug buffer size field = min(size >> 16, 2); buffers of at least 4 KiB, 4 KiB aligned, never peer memory, never VRAM on Tegra | 7.4 step 5 gives the field; the alignment is that of the register's address field. |
| The flush page must be 256-byte aligned and below 2^40 | 0x100c10 holds address >> 8 (7.4 step 4). |
| GP100 HSMMU copies read the four values back from the registers just written | 7.4 step 8 says "the same four values". |
| A compressed kind with `tags` keeps compression on GM107..GM206 and GM20B in VRAM, on GP10B in system memory, only for pages of 64 KiB or more; never on the Pascal dGPUs | 9.2 (big pages only), 9.3 (Pascal dGPUs: open base rule, 19; GP10B per nvgpu). MemoryAndFifo's `nvmf_choose_kind` would keep compression on the Pascal dGPUs, so the unit decides first. |
| BAR binds are written by the unit (`nvmaxwell_bar_bind`), not `nvmf_gf100_bar_bind` | MemoryAndFifo refuses Tegra, but 9.4 binds BAR1 on GM20B/GP10B the same way. |
| BAR bind waits poll only the pending bits of that BAR (1:0 or 3:2) | 9.4 steps 1 and 2. |
| The replayable fault buffer is the unit's own, not MemoryAndFifo's GP100 buffer | MemoryAndFifo writes the entry count register (5.7: read only, read to size the buffer) and decodes entries with the Volta layout; 5.7 gives the Pascal layout. |
| Fault buffer enable: GET = PUT (0 when PUT is past the buffer), then 0x002a74, then 0x002a70 with bit 0, then PMC bit 9; disable: PMC bit 9 off first, then bit 0 cleared; the buffer counts as off only once the clear was written (a PRI error on the read leaves it on) | 5.7 gives the registers but no order; the interrupt is allowed only once the buffer is live and blocked before it stops. |
| The consumer stops at an entry between GET and PUT whose valid bit is still clear, and continues there next time; GET is written once per run | 5.7: hardware sets the valid bit when it writes the entry. |
| At most 2^20 fault buffer entries (32 MiB) | A sanity bound on the RO count register; the hardware sizes are far smaller. |
| A TLB invalidate root must be 4 KiB aligned and inside the system-memory DMA range (40 bits, Pascal 47) | 9.1 address bits. |
| A cancel-targeted invalidate takes client <= 0x3f and GPC <= 0x1f | The 6-bit and 5-bit fields of the invalidate type (bits 14:9, 19:15). |
| Compressed GM20B/GP10B pages: mapped by MemoryAndFifo with the uncompressed kind, then each PTE's high half (kind and tag) rewritten by the unit | MemoryAndFifo keeps compression for VRAM only (`nvmf_choose_kind`) and its v2 encoder refuses a tag with a system-memory address; both fields lie in bits 63:32, so one 32-bit store moves a valid entry between two consistent states. The unit finds the PTE through the PD0 entry and its own record of the tables it handed out. |
| Tag lines per mapping: GM107 one per big page, GM20x one per 128 KiB, GP10B one per 64 KiB; the range first..last must lie inside the tag store and the PTE field | 9.2 and 9.3. |
| PFIFO: a PTOP record that reads as data but which MemoryAndFifo's init refuses (no PBDMA, a truncated chain) is BadTopology; any all-ones or 0xbadf.... read during the sequence is DeviceLost / PrivError, even when MemoryAndFifo took it for data | MemoryAndFifo checks only for all-ones. |
| PFIFO engine checks: engine numbers, PMC bits, reset bits and fault IDs unique; PMC bits clear of the fixed units of 5.1 (Pascal also 9 and 31); fault IDs clear of the fixed fault units of 14.3 | Otherwise the interrupt decode (B2) and the fault decode (K5) could not tell the owners apart. |
| A Pascal engine bit that differs from gp100-msi-intr.txt is used as PTOP gives it and reported in `unexpected_interrupts` | 5.1: "PTOP should match"; 5.3: take the PTOP value. |
| Channel bind order: runlist bits of 0x800004 first, then 0x800000 = bound bit, target (VRAM 0, coherent 2, non-coherent 3) and instance >> 12; then the runlist is submitted, then the channel enabled; undo in reverse | NVE0Kepler.md 10.x order, which 10.2 refers to; the target values are those of MemoryAndFifo's descriptor. |
| RAMFC through `nvmf_ramfc`, plus 0xf4 = 0x100 for a privileged Pascal channel | 10.1 gives the same words; the Pascal CONFIG word is not in MemoryAndFifo. |
| USERD: the ten words 0x40, 0x44, 0x48, 0x4c, 0x50, 0x58, 0x5c, 0x60, 0x88, 0x8c are cleared | 10.1 lists them; MemoryAndFifo also clears 0x54, which 10.1 does not name. |
| TSG IDs below the channel count; a Pascal channel takes runq 0 or 1 only from a PBDMA serving its runlist, a Maxwell channel runq 0 | 10.2; PTOP gives the PBDMAs per runlist. |
| Runlists double-buffered; the buffer is flipped after a submit that completed or timed out | A timed-out submit may still be read by the hardware, so its buffer is not reused next. |
| Closing a channel continues after a preempt timeout (disable, preempt, remove, commit, unbind), returning the first failure | A channel that cannot be preempted must still leave the runlist. |
| A method-list index above 0xfff is refused; the `sw_ctx` index word is counted (non-zero ones reported) but not used | 8.1 gives method addresses as index << 2 inside a 16 KiB class window; the ctx index has no use in the document. |
| The PFIFO interrupt handler is the unit's own, not `nvmf_gf100_pfifo_intr` | MemoryAndFifo does not acknowledge 0x0025a0, writes only METHOD0's NOP and does not walk the four method slots for software methods (14.4). |
| PBDMA NOP word 0x80400008 (METHOD0 valid, NOP), PB_HEADER reset 0x60400000 | 14.4 and NVE0Kepler.md 14.3. |
| BAR1/BAR2 faults (units 4, 5) are signalled for `nvmaxwell_bar_fault_recover`; IFB faults are only reported | 14.3 names the BAR recovery; IFB has none. |
| "Mark the engine faulted" of the recovery: an engine whose status word has bit 30 set, or that holds the group, is reset through `INvMaxwellRecoveryHooks` | The engine reset sequence (PMC bit, falcon restart, GR golden reload) belongs to Q1 and L8-L10. |
| SET_SHADER_EXCEPTIONS is applied for the 3D (low byte 0x97) and compute (0xc0) classes only; other illegal methods go to the software objects and are only reported when nobody takes them | 11.6 and NVE0Kepler.md 14.4 (the channel is not killed). |
| PGRAPH init: every input, the sw_nonctx list, the VBIOS tables and the ZCULL words are checked before the first write; a failure part way leaves GR for a PMC reset | 7.9 has no undo; a GR reset is the only way back to a known state. |
| P0260 of another version than 0x10, or a GR script table of another version or a header below 8, is not used (Ok, nothing written) | 7.9 steps 6 and 11 give the layout for those versions only. The GR script table's header length is taken from byte +1, as in P0260. |
| 0x619444 is saved and restored around the GM107 script only on chips with a display engine | It is a display register; GM108 has no display. |
| ZBC at step 23: the defaults are added when the manager holds no entry, then every entry is loaded again | After a GR reset the tables do not hold what the manager remembers (11.5, 15). |
| Masked writes of 7.9 (0x400500, 0x503018, 0x408850/0x408958, 0x40584c, 0x419cc0, 0x419c9c) keep the bits the register list left | "Masked write" / "bit n = 1" in 7.9. |
| Nouveau's firmware (0x409c24 = 0x000e0001) is accepted on GM107/GM108 and GM200..GM206, refused on GM20B and Pascal | 7.9 step 14 names it for GM107/GM200 only. |
| GP10B takes GP100's attribute buffer formula and setup | 11.2 lists GP10B with GP100's constants and gives no own formula. |
| A golden image used with NVIDIA firmware must carry 0x600dc0de at 0xfc | The context header table of 11.2 names the main-image magic; a local per-GPC image (0xad0becab) or garbage is refused (BadFirmware). |
| csdata for GM107: hub, gpc_0 + gpc_1, tpc, ppc; the zcull context list is not uploaded | 7.10 names exactly these lists and their slots. |
| VPR: the unit queries 0x100cd0 itself before the Falcon unit's own two queries | So that `scrubber.bin` is read only when VPR is locked (7.6 step 1 "nothing to do"). |
| LTC limits: at most 16 LTCs of at most 16 slices; GR limits: 8 GPCs, 8 TPCs per GPC, 3 PPCs, 31 TPCs in all | The register windows of 5.6 and 5.9 (slice stride 0x200 in an LTC stride of 0x2000; TPC stride 0x800 in a GPC stride of 0x8000), the 64-bit alpha/beta masks of 7.8 step 4 (8 bits per GPC), and the ROP mapping shift of step 3, which never ends from 32 TPCs on. Larger counts are refused as BadTopology. |
| ACR: the WPR header's lazy_bootstrap is set by the unit after the Falcon unit's builder: 1 for FECS/GPCCS when an RTOS boots them (GP102..GP108 SEC2, Tegra PMU), 0 for the RTOS itself and on GM200/GP100 | 8.4 step 3; the Falcon builder takes one value per chip (`lazy_bootstrap` is false for both secure-boot generations). |
| ACR: LS images in the order RTOS, FECS, GPCCS; the WPR image is kept in memory and written into place on every load | 8.4 lists no order; the ACR firmware rewrites the WPR on a load, and a restart (section 16) or a resume needs the original image. |
| ACR: the memory comes from the device through `INvMaxwellAcrMemory` (WPR area, CPU-visible HS copies mapped in the ACR VM, the ACR instance block 4 KiB aligned) | The ACR address space is built with the unit's address-space code (G1-G3) by the device (Q1); the secure-boot code only needs the addresses. |
| ACR on GM200/GP100: the first `boot_gr()` after a load uses the FECS/GPCCS the HS load started; every later one unloads and loads again | Section 16, "ACR restart": the HS load is the only way to restart them without an RTOS. |
| GP10B BOOTSTRAP_MULTIPLE_FALCONS with use_va_mask 0 and WPR address 0 | 8.8 gives the fields; 0 keeps the physical WPR the ACR set up. |
| Interrupt masks of `NvMaxwellMc` kept in a two-word lock-free mask (`AtomicMask`), not `Synchronized<T>` | `end_service` runs in the fast interrupt routine, which must not take a `SpinLock`. Kept after the wave 2c review's note: the alternative is a lock in interrupt context. |
| Golden context: the patch-list region at the start of the context (CB_RESERVED) is `kGrPatchListBytes` (4 KiB) | 7.10 binds the context at VA + CB_RESERVED but gives no size; 11.2 sizes the MMIO patch list at 4 KiB, which is what the reserved area holds. |
| Golden context: the instance word takes only the VRAM / system-memory target bits 29:28 | 7.10 gives only the VRAM form of the word (0x80000000 \| target \| address >> 12). |
| GP10B golden context runs in the dGPU order | 7.10 gives the dGPU order and the GM20B order only; GP10B is listed with the dGPUs for the fixups. |
| A resume always runs the devinit | 15: 0x02240c bit 1 and the devinit state do not survive the power loss, so the posted test cannot be trusted after a suspend; a board whose VBIOS cannot be read is refused rather than started unposted. |
| The device names a product with NVIDIA's table first, then nouveau's, then the chip name, with the vendor prefixed only where the table does not spell it | The PciIds companion's two tables differ in that (NVIDIA's carries "NVIDIA "). |
| The device allows PRIVRING, LTC and THERM only in the stall tree until the engines run | An allowed bit with no handler would fire again forever; the others stay masked in the tree (7.1 step 3). |
| BAR page tables in coherent system memory; BAR instance blocks in VRAM | 5.2 gives BAR*_BLOCK as bit 31 and address bits 27:0 only (no target field), so the block is VRAM; the PDB word carries the tables' aperture (9.1), so the tables can be system memory, which the CPU writes directly before any BAR is bound. |
| Instance blocks are built in a CPU copy and written whole (1024 words) through the PRAMIN window, then a host flush (0x070000) before the bind | VRAM handed out may hold an earlier user's data; MemoryAndFifo 6.1 gives the window as the CPU's path to VRAM before BAR2. |
| BAR1 maps its aperture 1:1 onto VRAM [0, n), n = the aperture or, on a mixed board, the end of the lower heap if smaller, with the largest pages that fit | Before the bind, BAR1 is the firmware's linear view of VRAM (the EFI console draws through it); binding BAR1 to an empty space would cut it off. See R3. Pass 3 fixed n: it was taken only from a heap starting at VRAM 0, but MemoryAndFifo's heaps start after the 256 KiB VGA reserve, so BAR1 mapped nothing on any real layout (NvMaxwellMemoryTest `heap_after_vga_reserve`). |
| USERD gets its own VRAM block, mapped in a 2 MiB-aligned window taken from the top of BAR1's linear view | The VRAM allocator hands out blocks from anywhere in VRAM, mostly above the BAR1 aperture, so "USERD at its own offset" did not hold; the console sits at the bottom of VRAM, so the top of the view is the part least likely to be on screen. 2 MiB on both ends because unmap() refuses to cut a page and the linear view uses 2 MiB pages on Pascal. |
| PTOP is read (in `nvmaxwell_fifo_init`) before the VPR scrub, although 7 lists the scrub (step 5) before PFIFO (step 7) | 7.6 step 2 runs the scrubber on NVDEC, whose falcon base only PTOP gives (5.3). |
| A VPR that stays locked fails the start | 7.6: the top of VRAM cannot be used then, and the VRAM allocator already owns it. |
| BAR2 tables are preallocated for the whole aperture at 4 KiB pages | 9.4 maps instance memory through BAR2 from the paths that must not fail for want of memory (channel set-up, recovery). |
| GM20x spaces use 128 KiB big pages (per-space mode) | 9.2: with 128 KiB pages one tag line covers one big page, so no compressed placement falls back (the GM20x 64 KiB case of G2). Pascal must use 64 KiB (9.1). |
| The memory stage refuses BAR apertures that are not powers of two, below 1 MiB or past the chip's VA bits | PCI apertures are powers of two; 9.1 gives the 40 / 49 address bits. |
| The display runs before PGRAPH (stage `Display` between `Ce` and `Gr`) | 7 lists "PFIFO, copy engines, display" as step 7 and PGRAPH as step 8; a board whose PGRAPH cannot run (no ACR files) still gets its display. |
| The display's VRAM is reached by the CPU through BAR1 windows carved below the USERD window, each 2 MiB aligned, mapped onto its own VRAM block with the pitch kind, the linear view put back on release | The VRAM allocator hands out blocks anywhere in VRAM, mostly above BAR1's linear view; the scanout area and the push buffer must be written by the CPU. Windows are carved from the top downward (below USERD) for the reason USERD is: the console sits at the bottom. At most four windows. |
| The display's instance block, sync buffer and core push buffer share one 128 KiB VRAM block | DisplayEvo.md 6.5 / 6.3: 64 KiB instance block, 4 KiB sync and push buffers; one allocation and one BAR1 window. Push buffers in VRAM avoid the GP10x rule of DisplayEvo.md 16 (a push buffer in system memory must lie below 2^40). |
| The flat-panel strap is read from 0x001800 bits 3:0 | VideoBios.md: GM10x and later move the strap from 0x101000 bits 27:24 (`NvMaxwellDisplayBios::lvds_panel`). |
| GPIO edges come through DisplayEvo's `NvEvoIrq` with the GPIO block (PMC bit 0x00200000), not through a GPIO handler of the unit | 5.1 gives the GPIO/I2C bit beside DISP; DisplayEvo's interrupt reads and acknowledges 0x00dc00 / 0x00dc80 and hands the edges to the hot-plug decode in its deferred routine. |
| Section 12's classes are compared with DisplayEvo's identification, and a mismatch refuses the display | Two documents describe the same table; the unit uses DisplayEvo's sequences, so a disagreement is a document error that must not be run. |
| The deferred display routine is stopped first in the engine's teardown, and the counters it updates are atomic | With a kernel thread, NvEvoIrq's deferred routine runs the hot-plug refresh outside the device's lock; it must be over before the display device goes. |
| The fault-buffer disable checks the 0x002a70 read before clearing its state | The wave 2c review listed this as open; it was already in place from review pass 1 (NvMaxwellFaultBufferTest covers it). |

## Integration requests

### R7: an upper interface for GPU performance levels
- File: `src/Hardware/GraphicsProcessingUnit/Multi/GpuProbe.hpp` (or a new interface beside it), contract section 4.
- What: section 4 of the contract has no interface through which the kernel or a user could list a GPU's performance levels and
  choose one. The unit offers them on the device (`NvMaxwellDevice::perf()`, `set_performance_level()`, GM107 / GM108), but
  `NvMaxwellInstance` has no upper interface to pass them through, so nothing outside the unit's tests can change a level.
- Wanted: e.g. `IGpuProbe::performance_levels()` / `set_performance_level(index)` (levels with their clocks and voltage), which the
  instance would serve under its mutex.
- Without it: the GPU runs at the clocks and voltage the VBIOS boot left, as before O4; nothing is reclocked.

### R6: MemoryAndFifo accepts a pre-Volta TSG timeslice scale above 3
- File: `src/Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoRunlist.cpp` (`nvmf_runlist_entry`, the Kepler..Pascal TSG
  header branch).
- Change: before building the pre-Volta header word, refuse `item.timeslice.scale > 3` (return false); keep `timeslice_ok`'s
  `scale <= 0xf` for the Volta form, whose scale field is 4 bits wide.
- Why: MaxwellPascal.md 10.2 (and NVE0Kepler.md) give the scale in TSG header bits 15:14; `scale << 14` with a scale of 4..15 sets
  bits 17:16 of the header, which the document does not define.
- Without it: the unit refuses such a scale itself in `NvMaxwellScheduler::create_tsg` (NvMaxwellChannelTest `test_scheduler_maxwell`), so its
  runlists are correct; other callers of MemoryAndFifo are not protected.

### R5: a 3D device on AArch64
- File: `src/Graphics/Graphics3D/IGraphicsDevice.hpp` (and the AArch64 kernel's flags in `cmake/`).
- What: the interface passes `float` values (viewports, clear colours, blend constants, sampler LODs) in its structures; the AArch64
  kernel is built with `-mgeneral-regs-only`, so the header cannot be used there. The unit's `NvMaxwellGraphicsDevice` reads those
  floats only as bit patterns (`emulation::softfloat`), so it would build once the header did (floats in the structures stored as
  bit patterns, or the FP registers allowed and saved for this code).
- Without it: on AArch64 `graphics_device()` answers null; `display()`, `shader_backend()` and the submission work as elsewhere.

### R4: IFirmwareSource cannot report running out of memory

- What: `IFirmwareSource::read()` (src/Hardware/Driver/FirmwareSource.hpp) answers only true or false, so a file whose buffer cannot grow
  reads as a missing file. The device then runs without the ACR and names the file as missing (NvMaxwellDeviceAcrTest `out_of_memory`)
  instead of failing with OutOfMemory.
- Wanted: a status result (found / missing / out of memory / too large) from `read()` and `read_first()`.
- Until then: the unit's behaviour is safe (nothing is kept, PGRAPH is not offered); only the reason in the status is wrong.

### R1: loongarch64 build flags make the compiler driver warn on every source
- File: `cmake/` (the toolchain or flag setup that `build-loongarch64` is configured with), as the Falcon unit's request R2.
- What: the loongarch64 compiles print "triple-implied ABI conflicts with provided target-abi 'lp64s', using target-abi" twice per
  source (72 warnings for the 36 sources). The warning is about the build's flags, not about the unit's code.
- Without it: the unit compiles for loongarch64 (the driver uses `lp64s` as intended); x86_64, aarch64 and riscv64 compile with 0
  warnings.

### R2: MemoryAndFifo's v2 walker skips a fresh PD0 entry whose stale memory has bit 0 set
- File: `src/Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoAddressSpace.cpp` (`NvMemFifoAddressSpace::write_dual`, called
  from `fill_upper` for a new table).
- Change: in `fill_upper`, write the empty dual entry without the `two_mib()` test (a table being filled holds no 2 MiB page yet), e.g.
  pass a `fresh` flag to `write_dual` that skips `if (two_mib(dual, index)) return true;`.
- Why: `INvMemFifoTableMemory::allocate_table` says the content may be anything; with stale memory whose bytes have bit 0 set (the
  unit's test poisons tables with 0xcd) `two_mib()` takes the garbage for a 2 MiB PTE, the PD0 entry is never written, and the GPU
  walks garbage (found by NvMaxwellAddressSpaceTest).
- Without it: the unit zeroes every table before handing it to the walker (`NvMaxwellAddressSpace::Tables::allocate_table`), so its
  spaces are correct; other users of MemoryAndFifo with non-zeroed table memory are not.

### R3: the boot framebuffer's VRAM range for the GPU drivers
- File: `src/Hardware/Driver/` (DriverServices or DriverBindContext): the physical range of the firmware framebuffer, when it lies in one
  of the function's BARs.
- What: the unit keeps BAR1's linear view of VRAM so the firmware console keeps drawing (less the 2 MiB-aligned USERD window at the top
  of the view), but its VRAM allocator does not know which VRAM the console occupies, so a buffer it hands out (debug buffers, tag store, instance blocks) may overlap the console and show up as
  garbage on screen until a display driver takes over. With the range the allocator would `reserve()` it.
- Without it: only the picture of the firmware console can be disturbed; the GPU's own structures are unaffected.

## How to check

```bash
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal --clean
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal --no-compile --test NvMaxwellLtcTest
```

Wave 2d pass 1 (O4) added NvMaxwellClock, NvMaxwellVolt and NvMaxwellPerf (sources), NvMaxwellClockTest and NvMaxwellPerfTest
(`tests/KernelStubs.cpp` with the VideoBios unit's PLL, ROM, perf, power, P-state, GPIO, DCB-table and BIT-directory files;
`tests/FakeNvMaxwellPerf.hpp`), and checks of the device's `perf()` / `perf_missing()` / `set_performance_level()` in
NvMaxwellDeviceCeTest (GM107, GM204) and NvMaxwellDevicePostTest (GM200+). Result: x86_64, aarch64 and riscv64 compile the 41 sources
with 0 warnings, loongarch64 with 82 (the build's flags, R1); all 40 tests pass; `driver-unit-check: NvMaxwell passed`.

Independent review after wave 2d pass 1: the `--clean` check passed (x86_64, aarch64 and riscv64 compile the 41 sources with 0
warnings, loongarch64 with 82, the build's flags, R1; all 40 tests pass); `generate_tables.py` left every generated header unchanged.
The review compared the O4 registers, fields and constants (15.1: 0x00e800 / 0x00e820, 0x132000 / 0x132020 / 0x132030 with P in bit
28, 0x137000 + idx x 0x20, 0x137100, 0x137120 / 0x137140, 0x137160 / 0x1371d0, 0x137250 with the 13:8 / 5:0 fields, 0x137320 /
0x137330, 0x1373f4 selects 1 / 2, the VBIOS positions of the domain table, masks 0xff87 and the seven stage masks, the PLL bits 0, 2, 4
and the lock bit 17, dsrc 0x00030000 / 2 / 3 and 0x40000100, div 2..65; 15.2: 0x122634 = 0 / 0x41 around fuse 0x3a8) and the
thermal registers of 15 with the documents, found the device-level path of O4 untested (the board's VBIOS had no performance table)
and added NvMaxwellDevicePerfTest (`tests/FakeNvMaxwellPerf.hpp` split into `write_perf_tables()` and `model_clocks_and_gpio()` for
it), which passes; it also added R7 (no upper interface reaches the levels). Then `--no-compile --test NvMaxwellDevicePerfTest --test
NvMaxwellPerfTest`: both pass; 41 tests in all.

Independent review after pass 6 of the second round: the `--clean` check passed (x86_64, aarch64, riscv64 0 warnings, loongarch64 76
from R1; all 38 tests pass); `generate_tables.py` left every generated header unchanged. The review limited the TSG timeslice scale to
the 2-bit field of 10.2 (`kTsgTimesliceScaleMax`, R6 for MemoryAndFifo) and re-ran NvMaxwellChannelTest, NvMaxwellSubmissionTest and
NvMaxwellFifoIntrTest (pass), and found O4 (GM107/GM108 clocks and voltage) neither done nor listed.

Pass 6 of the second round added NvMaxwellDevicePostTest (HostThreads, `@unit @needs @driver`, on the board model with
`tests/FakeNvMaxwellPmuDevinit.hpp`) and, in NvMaxwellDeviceDisplayTest, `comes_up`, `comes_up_lit` and `core_never_starts` on
`tests/FakeNvMaxwellBoardDisplay.hpp`; no source of the unit changed. Result: the full check (x86_64, aarch64 and riscv64 compile the
38 sources with 0 warnings, loongarch64 with 76, the build's flags, R1; the 37 earlier tests pass, NvMaxwellDeviceDisplayTest in its
new form), then `--no-compile --test NvMaxwellDevicePostTest --test NvMaxwellDeviceDisplayTest`: both pass; 38 tests in all.

Previous result (pass 5 of the second round): x86_64, aarch64 and riscv64 compile the 38 sources with 0 warnings, loongarch64 with 76
(the build's flags, R1); the 37 tests pass; `driver-unit-check: NvMaxwell passed`.

Tests: NvMaxwellGraphicsDeviceTest (pass 4 of the second round, `tests/HostThreads.cpp` with every unit it needs, like
NvMaxwellSubmissionTest; it takes a test name as its argument to run one test: initialize, configurations, pixels, clear, draw,
pipelines, commands, pools, dead, memory, pascal, instance), NvMaxwellGrInitTest (pass 6, `tests/HostThreads.cpp` with the VideoBios unit for the BIT, ROM and interpreter and its
`tests/FakeNvVbiosImage.hpp`), NvMaxwellGrContextTest (pass 6, `tests/KernelStubs.cpp`), NvMaxwellVprTest and NvMaxwellGrStartTest (pass 6,
on the Falcon unit's `tests/FakeNvFalcon.hpp` / `tests/FakeNvFalconGr.hpp`, read only), NvMaxwellChannelTest and NvMaxwellFifoIntrTest (pass 5, `tests/HostThreads.cpp` with MemoryAndFifo; the channel test also ran under
TSan by hand, clean), NvMaxwellGrFirmwareTest and NvMaxwellGrIntrTest (pass 5), NvMaxwellAddressSpaceTest and NvMaxwellFifoTest (pass 4, `tests/HostThreads.cpp` with MemoryAndFifo), NvMaxwellChipTest, NvMaxwellMcTest (with a test of allow()/block() racing the interrupt service frame on five threads),
NvMaxwellPrivringTest, NvMaxwellLtcTest, NvMaxwellGrTopologyTest, NvMaxwellThermTest, NvMaxwellCeTest, NvMaxwellGrPortsTest,
NvMaxwellZbcTest, NvMaxwellFaultBufferTest, all linked with `tests/KernelStubs.cpp`; NvMaxwellDevinitTest, NvMaxwellFbTest and
NvMaxwellMmuTest, linked with `tests/HostThreads.cpp` and the VideoBios, Falcon and MemoryAndFifo units (`@needs`). NvMaxwellDevinitTest
and NvMaxwellFbTest build their VBIOS images with the VideoBios unit's `tests/FakeNvVbiosImage.hpp`; NvMaxwellFbTest uses
`tests/DmaArena.hpp` for MemoryAndFifo's VRAM allocator.

Independent review after pass 6: the `--clean` check passed again with the result below; NvMaxwellMcTest and NvMaxwellChannelTest
were also built by hand with `-fsanitize=thread` (in `build/hosttmp/`) and ran clean; `generate_tables.py` left the three generated
headers byte for byte unchanged; about 120 register offsets, fields, constants (5.1-5.9, 7.3, 7.5, 9.3, 11.2, 13.1, 14.3) and the
11.2 patch and attribute sequences were compared with the document and agree. The items under "Remaining" are still open.

Wave 2c implementation pass 1 added NvMaxwellGrGoldenTest (HostThreads, on `tests/FakeNvGpu`-style models and the Falcon unit's
`tests/FakeNvFalconGr.hpp`, read only), NvMaxwellRegistrationTest (KernelStubs, `@unit @needs @driver`, on `tests/FakeNvMaxwellBoard.hpp`),
NvMaxwellInstanceThreadTest (HostThreads, three threads) and NvMaxwellMethodsTest. The shader backend pulls in
`src/Hardware/GraphicsProcessingUnit/AMD/Gcn/TgsiParse.cpp` and `src/Emulation/SoftFloat.cpp`, which the ShaderIsa unit's own tests
list the same way.

Wave 2c implementation pass 3 added to NvMaxwellRegistrationTest the PFIFO checks of the bring-up (PBDMAs, USERD inside BAR1,
0x002100 / 0x002140, 0x002140 = 0 after stop, VPR queried on GP102+ only), `pfifo_interrupts` (a BAR2 MMU fault and an unknown bit) and
`fifo_and_vpr_failures` (PTOP without GR, 8192 channels, GP104 with VPR locked and no scrubber, GM204 never reading VPR); and
`heap_after_vga_reserve` to NvMaxwellMemoryTest.

Wave 2c implementation pass 2 added NvMaxwellMemoryTest (HostThreads, `@needs`, on `tests/DmaArena.hpp`; VRAM reconstructed from the
PRAMIN writes of the log) and the memory-stage checks of NvMaxwellRegistrationTest.

Wave 2 implementation pass 4 added NvMaxwellAcrMemoryTest (HostThreads, `@needs`, on `tests/DmaArena.hpp` and the memory stage; VRAM
reconstructed from the PRAMIN writes of the log) and made `NvMaxwellMemory::write_vram_bytes`, `read_vram32` and `write_instance_block`
public for it.

Wave 2 implementation pass 5 added NvMaxwellDeviceAcrTest (HostThreads, `@unit @needs @driver`, on the board model and
`tests/FakeNvMaxwellFirmware.hpp`): GM107 without an ACR, GM204 / GP104 without files, the HS load failing on the PMU (GM204) and SEC2
(GP104) with the unload tried and everything given back, the WPR image written through PRAMIN, a truncated ucode_load.bin, and memory
running out at every allocation of a GP104 start.

Wave 2 implementation pass 3 of the second round added NvMaxwellSubmissionTest (HostThreads, `@unit @needs @driver`, on the board
model with PGRAPH and nouveau's files, and the host model `tests/FakeNvMaxwellHost.hpp`): GM107 graphics and copy channels and a GP104
copy channel (v2 page tables, TSGs), 300 submissions round the rings, the validator with truncation and bit flips, an MMU fault, a
foreign fault, a fatal PBDMA error, a PGRAPH trap with GR reset and restarted from the kept image, a hang, a stop and a new start
over the same submission, ZBC and mappings, memory running out at every allocation of `open()` and of the start, two threads
submitting and waiting at once, and the board left as it was after `release()`.

Wave 2 implementation pass 6 added NvMaxwellDeviceCeTest (HostThreads, `@unit @needs @driver`, on the board model, whose CE status
words are write-one-to-clear after `model_ce_status()`; the board's `ce_interrupts()` gives the CE bits the device must allow, which
NvMaxwellRegistrationTest now expects in the stall tree too).

Wave 2c implementation pass 4 added NvMaxwellDeviceGrTest (HostThreads, `@unit @needs @driver`, on the board model with
`model_gr()` and `install_vbios()`).

Wave 2 implementation pass 2 of the second round added the manifest line `needs: src/Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo`
and, on every test that links `@needs`, the sources DisplayEvo uses and does not carry (`AMD/HdmiInfoframe.cpp`, `AMD/I2cEdid.cpp`,
`Font8x16.cpp`, `FramebufferGpu.cpp`, `Monitor/Edid.cpp`, as DisplayEvo's own tests list them). New tests: NvMaxwellDisplayTest
(HostThreads, `@unit @needs @driver`, on DisplayEvo's `tests/FakeNvEvoDisplay.hpp`, read only, the real `NvMaxwellVbios` over the
synthetic image of `tests/FakeNvMaxwellDisplayVbios.hpp` and a host-memory `INvMaxwellDisplayMemory`) and NvMaxwellDeviceDisplayTest
(HostThreads, `@unit @needs @driver`, on the board model with that image in the PROM window and a host-memory BAR1 view).

Last check (wave 2 implementation pass 2 of the second round, full, after the display): 36 sources, 35 host tests; the two display
tests were run again after their last edit.

```
compile x86_64: ok (36 sources, 0 warnings)
compile aarch64: ok (36 sources, 0 warnings)
compile riscv64: ok (36 sources, 0 warnings)
compile loongarch64: ok (36 sources, 72 warnings)      <- the build's flags, R1
test NvMaxwellChipTest .. NvMaxwellDeviceGrTest: passed (33 tests)
test NvMaxwellDisplayTest: passed
test NvMaxwellDeviceDisplayTest: passed
driver-unit-check: NvMaxwell passed
```

Earlier check (wave 2c implementation pass 4): the full check passed every compile and 32 of 33 tests; NvMaxwellDeviceAcrTest expected the
"without the ACR firmware" status line, which the PGRAPH change had replaced; after the fix NvMaxwellDeviceAcrTest and
NvMaxwellDeviceGrTest were run again and the four compiles (which also saw the NvMaxwellTherm.hpp constants added during the run).

```
compile x86_64: ok (34 sources, 0 warnings)
compile aarch64: ok (34 sources, 0 warnings)
compile riscv64: ok (34 sources, 0 warnings)
compile loongarch64: ok (34 sources, 68 warnings)      <- the build's flags, R1
test NvMaxwellChipTest .. NvMaxwellDeviceGrTest: passed (32 of 33 tests in the full run; NvMaxwellDeviceAcrTest passed after the fix)
test NvMaxwellDeviceAcrTest: passed
test NvMaxwellDeviceGrTest: passed
driver-unit-check: NvMaxwell passed
```

Earlier check (wave 2 implementation pass 6, full, after the copy-engine stage): 33 sources, 32 host tests.

```
compile x86_64: ok (33 sources, 0 warnings)
compile aarch64: ok (33 sources, 0 warnings)
compile riscv64: ok (33 sources, 0 warnings)
compile loongarch64: ok (33 sources, 66 warnings)      <- the build's flags, R1
test NvMaxwellChipTest .. NvMaxwellDeviceCeTest: passed (32 tests)
driver-unit-check: NvMaxwell passed
```

Earlier check (wave 2 implementation pass 5): the full check at the start of the pass passed (33 sources, 31 tests, run while the device
change was being written: the compile already saw it); after the change the compile of 33 sources and the four tests that touch it
(NvMaxwellDeviceAcrTest, NvMaxwellSecureBootTest, NvMaxwellRegistrationTest, NvMaxwellInstanceThreadTest) were run again.

```
compile x86_64: ok (33 sources, 0 warnings)
compile aarch64: ok (33 sources, 0 warnings)
compile riscv64: ok (33 sources, 0 warnings)
compile loongarch64: ok (33 sources, 66 warnings)      <- the build's flags, R1
test NvMaxwellDeviceAcrTest: passed
test NvMaxwellSecureBootTest: passed
test NvMaxwellRegistrationTest: passed
test NvMaxwellInstanceThreadTest: passed
driver-unit-check: NvMaxwell passed
```

Earlier check (wave 2c implementation pass 3, full): 32 sources, 29 host tests.

```
compile x86_64: ok (32 sources, 0 warnings)
compile aarch64: ok (32 sources, 0 warnings)
compile riscv64: ok (32 sources, 0 warnings)
compile loongarch64: ok (32 sources, 64 warnings)      <- the build's flags, R1
test NvMaxwellChipTest .. NvMaxwellMethodsTest: passed (29 tests)
driver-unit-check: NvMaxwell passed
```

Earlier check (wave 2c implementation pass 2, full): 32 sources, 29 host tests.

```
compile x86_64: ok (32 sources, 0 warnings)
compile aarch64: ok (32 sources, 0 warnings)
compile riscv64: ok (32 sources, 0 warnings)
compile loongarch64: ok (32 sources, 64 warnings)      <- the build's flags, R1
test NvMaxwellChipTest .. NvMaxwellMethodsTest: passed (29 tests, NvMaxwellMemoryTest new)
driver-unit-check: NvMaxwell passed
```

Earlier check (wave 2c implementation pass 1, full): 31 sources, 28 host tests.

```
compile x86_64: ok (31 sources, 0 warnings)
compile aarch64: ok (31 sources, 0 warnings)
compile riscv64: ok (31 sources, 0 warnings)
compile loongarch64: ok (31 sources, 62 warnings)      <- the build's flags, R1
test NvMaxwellChipTest .. NvMaxwellMethodsTest: passed (28 tests)
driver-unit-check: NvMaxwell passed
```

Previous check (review pass 1, full): 25 sources, 24 host tests. NvMaxwellSecureBootTest (review pass 1) runs on the Falcon unit's
`tests/FakeNvFalcon.hpp` and `tests/FakeNvFalconRtos.hpp` (read only), with `tests/HostThreads.cpp`; its rig shows the GP102..GP108 PMU
bind status at 0x0dc (8.7 step 2), which the Falcon model keeps behind ICD only.

```
compile x86_64: ok (25 sources, 0 warnings)
compile aarch64: ok (25 sources, 0 warnings)
compile riscv64: ok (25 sources, 0 warnings)
compile loongarch64: ok (25 sources, 50 warnings)      <- the build's flags, R1
test NvMaxwellChipTest .. NvMaxwellGrStartTest: passed (23 tests)
test NvMaxwellSecureBootTest: passed
driver-unit-check: NvMaxwell passed
```

## Remaining

After wave 2d pass 1 every checklist item is done or an open gap with its cause (see Open gaps). What stays open:

- O4 is done (wave 2d pass 1). Every checklist item is done or an open gap with its cause.

- The optional parts of the 3D device that `graphics::IGraphicsDevice` lets a device leave out and Q6 does not offer (compute dispatch
  through the compute class and QMD v1.7, stencil, several colour targets, more formats, multisampling, copies and queries). The
  device does not advertise them and refuses commands that need them with `GdFailure::Unsupported`; none is blocked by a gap except
  mip levels (Open gaps).
- The software objects on subchannels 5-7 (Open gaps: the document names no software class).
- Nothing has run on hardware (document section 19).
- Integration requests R1-R7 (R1 is the cause of the loongarch64 warnings; R7: without an upper interface for performance levels
  nothing outside the unit can choose a level).

`generate_tables.py` rewrites the generated headers in place; running it must leave them unchanged.
