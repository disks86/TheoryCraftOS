# AMD GFX8 (Volcanic Islands, Polaris): state of the driver unit

The unit `src/Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris` (manifest `Driver.unit`, name `AmdPolaris`, registered as
`amd-polaris` through `hardware::amd_polaris::register_amd_polaris`, built for every architecture) is written from
[docs/Hardware/AMD/VolcanicIslandsPolaris.md](../../AMD/VolcanicIslandsPolaris.md) and its companion files. It links the wave 1 unit
`FirmwarePspSmu` (`needs`: firmware container parsing, the SMU 7 SMC indirect space and mailbox) and `AtomBios` (the video BIOS
interpreter: ASIC_Init, the scratch plan, the GFX info table, the hardware-assisted I2C). Pass 1 built the bottom of the
stack: the generated register, field, interrupt-source, doorbell, CP-structure, PCI ID, golden-register, tile-mode and clear-state
tables; chip identification with every per-chip fact of sections 1, 4 and 11.6; every register access path of section 6 (the indirect
spaces, the instance selections, RLC safe mode, the RLC SERDES commands, the SMC mailbox, golden sequences); the firmware names and
container formats of section 8 with the RLC save/restore list processing of 8.5 and the SMU 7 table of contents of 8.3; the memory
facts of 7.2 and the address configuration of 7.4.2; the steps of 7.0 and 7.1 (disabled-ROM read, the reset decision, the 16.1 board
quirks, the common block); the GMC golden tables and the address map of 7.2 step 2 (7.8 step 2 on Topaz). Pass 2 added the memory
management of section 9 (GART placement and VM sizing, the enable and disable sequences, PTE/PDE encoding, the GART table, TLB and PASID
flushes, PRT, fault decode and acknowledge, per-process two-level page tables over `PageTableBuilder`, VMID allocation; the Topaz form of
7.8 step 4), the interrupt ring of section 14 in both bring-up forms with its handling loop and decoders, and the command encoders: PM4
(10.2 to 10.4, 10.6, 10.8, 9.4 from a ring) and SDMA (13.1), generated from the Commands companion by `generate_packets.py`. The
registered instance identifies the chip and offers an `IGpuProbe` (name, video memory, temperature); no engine is started yet: the
GART, the IH ring and the rings that the encoders feed are not yet brought up by `AmdPolarisDevice` (checklist I7 onwards). Pass 3
added the SDMA engines of section 13.2 (bring-up in the SDMA 3 and SDMA 2.4 forms, doorbell, register and SR-IOV polled pointer
publishing, the ring and IB tests, context switching with the phase quantum, stop, trap interrupt, soft reset, busy bits, fenced
submission from several threads), the SMU 7 firmware load of 8.3 (firmware buffer, table of contents and scratch in GART memory, the
message sequence and the status poll), the SMU 8 firmware load of Carrizo and Stoney through `FirmwarePspSmu`'s `AmdFwSmu8`, and the
direct system clock gating of 15.4. Pass 4 added the graphics block below the CP (`AmdPolarisGfx`: the constants of 7.4.2, the
render backends with the default and harvested raster configuration of 7.4.3 and 7.4.4, the RLC stop, reset, power-gating set-up and
start of 7.4.5 in its three forms with the CP jump-table buffer, the clear-state stream of 7.4.6, the interrupt enables of 14.3) and the
command processor (`AmdPolarisCp`: ring memory, fenced submission with padding, the 10.7 pointer publishing, the 10.6 queue assignment
and KIQ choice, the 10.5 MQD with its direct commit and deactivation, the graphics ring bring-up and start stream, the KIQ, the compute
rings mapped through the KIQ, the ring and IB tests of 10.8, the end-of-pipe and privileged-fault interrupts, the 7.6 shutdown). Pass 5
added the MC firmware, gating, resets, ASPM, BACO and the Carrizo GPR initialisation. Pass 6 wired the device: the firmware set read
before anything is written (`AmdPolarisFirmwareSet`), the video BIOS from the ROM with ASIC_Init and the Polaris 10 regulator writes
(`AmdPolarisBios`, through the AtomBios unit), the reset on init, the common block with ASPM, bus mastering and MSI (polling without it),
and the engines in the order of section 18 (`AmdPolarisEngines`: GMC, MC firmware, GART, IH, SMC start and firmware load, graphics block,
CP, SDMA, IB tests, late init, gating), with suspend / resume (15.7: MQDs restored verbatim, the GART table kept in system memory), the
15.6 recovery with step 8 (pending fences reported failed) on a privileged fault, and stop. The wave 2 review added the 10.9 SR-IOV metadata and the COND_EXEC guard to the 10.3 job encoder, the GFX8 surface rules of 9.7
(`AmdPolarisSurface`), the 13.3 codec clocks (`AmdPolarisCodecClocks`), and serialised the interrupt processing with the recovery. **Nothing has run on hardware or in QEMU.** The tests compare the code with
register models written from the same document, so they show agreement with the document, not with silicon.

## Parts

| Section of the document | File | Host test | State |
|---|---|---|---|
| KernelRegisters companion (registers, fields, sources, doorbells, `vi_mqd` and friends) | `AmdPolarisRegisters.hpp` (generated by `generate_tables.py`) | AmdPolarisChipTest | complete |
| 1.2 PCI IDs, GoldenRegisters companion (golden, tile, clear-state tables) | `AmdPolarisTables.hpp` (generated by `generate_tables.py`) | AmdPolarisChipTest, AmdPolarisAccessTest | complete |
| 1 chips, revisions, variants, constants; 4 bus resources; 7.2 memory facts; 7.4.2 address configuration; 11.6 limits; 17 family | `AmdPolarisChipId.hpp`, `AmdPolarisChip.hpp/.cpp` | AmdPolarisChipTest | complete |
| 6.1 indirect spaces, 6.2 instance selection, 6.3 safe mode, 6.4 SERDES, 6.5 SMC messages, 6.7 golden sequences | `AmdPolarisAccess.hpp/.cpp` | AmdPolarisAccessTest (threads) | complete against `tests/FakeAmdPolarisGpu.hpp` |
| 7.0 (ROM, reset decision), 7.1 (common block), 16.1 (board quirks) | `AmdPolarisEarly.hpp/.cpp` | AmdPolarisEarlyTest | complete; the posting is `AmdPolarisBios`, ASPM `AmdPolarisAspm` |
| 7.0 step 2 video BIOS, AtomBios.md 7.4 to 7.6 posting, 1.4 GFX info, 16.1 regulator writes | `AmdPolarisBios.hpp/.cpp` (an `IAmdAtomHost` over the register BAR and the configuration space) | AmdPolarisEnginesTest (ROM read, counts, post when not posted / not when posted / always after a reset, the regulator parameter space, truncation and bit flips, no tables) | complete; APU images (ACPI) are a gap |
| 8.1 the firmware set of a chip | `AmdPolarisFirmwareSet.hpp/.cpp` | AmdPolarisEnginesTest (every image, each one missing, truncation of each, bit flips, MEC without jump table, the SMC image, allocation failures) | complete |
| 18 bring-up order, 7.6, 15.6 step 8, 15.7 | `AmdPolarisEngines.hpp/.cpp` | AmdPolarisEnginesTest (the whole bring-up against the GPU, CP and SDMA models; recovery; suspend with VRAM cleared and resume; stop; each step's failure; out of memory at every allocation; restart) | complete |
| 7.2 steps 1 and 2, 7.8 GMC 7.4 steps 1 and 2 | `AmdPolarisGmc.hpp/.cpp` | AmdPolarisEarlyTest | golden tables and address map; MC firmware in `AmdPolarisMcFirmware` |
| 8.1 names, 8.2 containers, 8.3 table of contents, 8.5 save/restore lists, 7.4.5 jump-table size | `AmdPolarisFirmware.hpp/.cpp` | AmdPolarisFirmwareTest | complete (parsers with truncation and bit-flip cases) |
| 9.1 to 9.6 GART and VM, 7.6 VM disable, 7.8 step 4 (Topaz GMC 7.4 GART) | `AmdPolarisVm.hpp/.cpp` | AmdPolarisVmTest (threads, every allocation failure) | complete; started by `AmdPolarisEngines` |
| 14 interrupt ring (both forms), 14.2 sources, 14.4 SQ word, 7.8 Iceland IH | `AmdPolarisIh.hpp/.cpp` | AmdPolarisIhTest (a device thread producing entries) | complete; started by `AmdPolarisEngines` |
| Commands companion sections 1 and 3 | `AmdPolarisPackets.hpp` (generated by `generate_packets.py`) | AmdPolarisPm4Test | complete |
| 10.2 to 10.4, 10.6, 10.8, 9.4 PM4 encoder; 10.4 `SQ_CMD` kill and GPU clock; 10.3 steps 1 to 6 with the 10.9 SR-IOV CE/DE metadata | `AmdPolarisPm4.hpp/.cpp` | AmdPolarisPm4Test (every packet word by word, every writer size, the plain and chained metadata, a guarded preemptible job) | complete (the encoder; no SR-IOV guest submits through it yet, L1) |
| 9.7 surface layout: tile and macro-tile words, macro-tile size, macro mode index, DCC sizing, MSAA DCC padding, Fiji DCC pipe workaround, metadata base alignment, TC-compatible nibble address | `AmdPolarisSurface.hpp/.cpp` | AmdPolarisSurfaceTest (single-threaded: hand-computed cases from the document's steps, every refusal) | complete for the GFX8 rules of 9.7; the GFX6/7 computation 9.7 refers to (SouthernSeaIslands.md 9.8 to 9.10) is not in this unit, see the gaps |
| 13.1 SDMA packet sequences, SDMA 3.x and 2.4 forms | `AmdPolarisSdmaPackets.hpp/.cpp` | AmdPolarisPm4Test | complete |
| 13.2 SDMA engines (bring-up, both forms, pointer publishing, tests, context switch, stop, reset, interrupts, submission) | `AmdPolarisSdma.hpp/.cpp`, `AmdPolarisGartBuffer.hpp/.cpp` (GPU memory mapped through the GART, shared-dword helpers) | AmdPolarisSdmaTest (exact register sequences of every form, an engine model executing the packets, 4 threads submitting) | complete; started by `AmdPolarisEngines` |
| 8.3 SMU 7 firmware load (steps 2 to 7) | `AmdPolarisSmu7Load.hpp/.cpp` | AmdPolarisSmu7LoadTest (layout, TOC as the SMC reads it, every message, every failure) | complete; started by `AmdPolarisEngines` |
| 8.3 / FirmwarePspSmu.md 8.6 SMU 8 firmware load (Carrizo, Stoney) | `AmdPolarisSmu8Load.hpp/.cpp` | AmdPolarisSmu8LoadTest (layout, boot-up job, messages, MEC pointing, every failure) | complete; started by `AmdPolarisEngines` |
| 13.3 codec clocks (UVD VCLK/DCLK, VCE ECLK; discrete CG_*CLK and APU GNB_CLKn forms) | `AmdPolarisCodecClocks.hpp/.cpp` | AmdPolarisCodecClocksTest (addresses and masks of both forms, kept bits, the VCLK-then-DCLK order, VCE's wait before and after, the 100 x 10 ms limit, Topaz without engines, bad dividers) | complete; not called until K2 |
| 15.4 system clock gating by direct writes (Fiji, Carrizo, Stoney) | `AmdPolarisClockGating.hpp/.cpp` | AmdPolarisGatingTest (every register and bit, write-on-change, other chips untouched) | complete; started by `AmdPolarisEngines` |
| 7.4.2 constants, 7.4.3 / 7.4.4 render backends and raster configuration, 7.4.5 RLC with the jump-table buffer, 7.4.6 clear state, 14.3 enables | `AmdPolarisGfx.hpp/.cpp` | AmdPolarisGfxTest (exact write orders against SE/SH- and SRBM-banked registers, harvesting by hand, every refusal, the SERDES timeout) | complete; started by `AmdPolarisEngines` |
| 7.4.7 CP start, 7.6 shutdown, 10.1 rings, 10.5 MQD, 10.6 KIQ and compute queues, 10.7 publishing, 10.8 tests, 14.3 CP interrupts | `AmdPolarisCp.hpp/.cpp` | AmdPolarisCpTest (a CP model running the PM4 of every ring, seven chips, every failure, an allocation failure at every index, 4 threads submitting) | complete; started by `AmdPolarisEngines` |
| 8.4 MC firmware load (Tonga and Polaris forms), the SR-IOV skip | `AmdPolarisMcFirmware.hpp/.cpp` | AmdPolarisPowerTest (both forms word by word, the running and SR-IOV skips, a bad image, the training timeout) | complete; started by `AmdPolarisEngines` |
| 15.1 gating defaults, 15.2 graphics power gating (APU and Polaris 11/12/VegaM forms), 15.3 graphics clock gating (direct and SMC forms), 15.4 system gating through the SMC | `AmdPolarisGfxGating.hpp/.cpp` | AmdPolarisPowerTest (features per chip, both PG forms with safe mode, the direct MGCG/CGCG write orders, the SMC request words and messages, SR-IOV, two threads) | complete; started by `AmdPolarisEngines` |
| 15.6 graphics soft reset (steps 1 to 7), MC soft reset | `AmdPolarisReset.hpp/.cpp` (with `AmdPolarisCp::stop(..., for_reset)`) | AmdPolarisPowerTest (idle test, a stuck queue, the pulse order and delays, MC bits on APUs and discrete parts, the reprogram) | complete; step 8 (re-init) in `AmdPolarisEngines::recover_graphics` |
| 15.5 PCIe ASPM (phases 1 and 2, L1 sub-states, the training rule) | `AmdPolarisAspm.hpp/.cpp` | AmdPolarisPowerTest (both phases, sub-states, write-if-changed, chips without ASPM) | complete; started by `AmdPolarisEngines` |
| Baco companion (tables), 7.0 reset method, BACO enter/exit/reset, PCI configuration reset | `AmdPolarisBacoTables.hpp` (generated by `generate_baco.py`), `AmdPolarisBaco.hpp/.cpp` | AmdPolarisBacoTest (a BACO handshake model, every table, a full cycle on six chips, every failure, the configuration reset) | complete; re-posting after the reset in `AmdPolarisDevice` |
| 16.2 Carrizo GPR initialisation, EDC counters | `AmdPolarisGprInit.hpp/.cpp` (GFX8 shader words from GcnShaderIsa.md) | AmdPolarisGprInitTest (instruction words, register table, IB layout, the three dispatches as the CP model records them, EDC writes, every refusal and failure) | complete; started by `AmdPolarisEngines` |
| registration, `IGpuProbe`, the device (4, 7.0, 7.1, 15.7, 18) | `AmdPolarisRegistration.cpp`, `AmdPolarisDevice.hpp/.cpp` | AmdPolarisRegistrationTest (probe-only), AmdPolarisDeviceTest (BARs, firmware first, ROM, reset on init and ASIC_Init, regulator board, bus master and MSI, polling, suspend / resume / dead device, stop restoring the command bits, every failure, out of memory) | complete for the engines of checklist A to I, M, N |
| test model | `tests/FakeAmdPolarisBoard.hpp` (pass 6: synthetic firmware files and video BIOS, the GPU, CP and SDMA models wired to the driver's own GART, a ticker playing the SMC's part of 8.3), `tests/FakeAmdPolarisGpu.hpp` (with the IH overflow-clear behaviour), `tests/FakeAmdPolarisVram.hpp` (VRAM through the FB BAR): the register BAR with the PCIE, SMC, MP0PUB, DIDT, GC_CAC, UVD, MC I/O, SQ, RLC scratch and SRM spaces, GRBM/SRBM banked registers, the RLC safe-mode and SERDES handshakes, an SMC mailbox firmware; `tests/FakeAmdPolarisSdma.hpp` (an SDMA engine executing NOP, WRITE, COPY, CONST_FILL, FENCE, TRAP, POLL_REGMEM, INDIRECT and SRBM_WRITE from GART memory, the doorbell BAR, the register-published Topaz form, SR-IOV polling); `tests/FakeAmdPolarisCp.hpp` (a CP executing the PM4 of the graphics ring, recording DISPATCH_DIRECT with its SH registers and shader, the KIQ and MAP_QUEUES-mapped compute queues from GART memory, with the halts, the doorbell enables and range, MQD checks, fences and end-of-pipe interrupts, and the dequeue handshake) | - | - |

### Existing code (the row of the contract says EXISTING DRIVER): gap list

The tree already drives one GFX8 part, the Radeon RX Vega M of the Intel "Kaby Lake G" package, through `AMD/AmdVegaM` with
`AmdGfx8`, `AmdGfx8Compute`, `AmdGfx8Firmware`, `AmdGmc8`, `AmdIh3`, `AmdSdma3`, `AmdSmu7Ucode`, `AmdVegaDraw`, `AmdDce11`,
`AmdSecondaryGpu` and `Graphics/Graphics3D/Vega`. Against this document:

| Existing piece | What it covers | What the document has beyond it |
|---|---|---|
| `AmdGfx8` | VegaM golden registers, constants, RLC reset/start, ring 0 start, clear state, ring test, soft reset | every other chip's golden, tile and raster tables; RLC safe mode; SERDES with the Stoney rule; RLC power-gating set-up and save/restore lists (8.5); graphics-ring doorbell; interrupts; idle waits before halting; GPR workaround (16.2); clock and power gating (15.2, 15.3) |
| `AmdGfx8Compute` | KIQ and compute rings on VegaM, MQD init/commit | the Tonga EOP erratum, the per-chip queue spread (Polaris 11, Stoney, Topaz), MEC doorbell-range rule, QUERY_STATUS, user queues (Kfd companion) |
| `AmdGmc8`, `AmdIh3`, `AmdSdma3` | VegaM memory controller, GART, IH ring (Tonga form), SDMA 3.1 rings | MC firmware (8.4), VRAM type rules, Topaz GMC 7.4, the Carrizo/Stoney/Topaz IH form, SDMA 2.4, PRT (9.5), fault decode (9.6), per-process VMs (9.4), phase quantum, SR-IOV pointer polling |
| `AmdSmu7Ucode`, `AmdGfx8Firmware` | the SMU 7 firmware load for VegaM | Topaz jump-table entries, SR-IOV sizes, SMU 8 (APUs), the `_2` image names, MC images |
| `AmdVegaM`, `AmdVegaDraw`, `Vega` | VegaM bring-up, a 3D device | the other chips |

All of them are written against `IVcnRegisters` (a dword register interface), `IClock` and fixed VegaM configuration. The unit does
not change them (contract section 1): it is written against `driver::IRegisterSpace` and `driver::ITimeSource` for the whole family,
keeps its own tables generated from the document, and leaves `AmdVegaM` as it is. Whether `AmdVegaM` should later be replaced by this
unit for device 694C/694E/694F is integration request R1.

## Checklist

Bring-up order of section 18, with every other section of the document placed where the bring-up needs it. `[x]` done and tested on
the host, `[ ]` open, `[gap]` recorded below as an open gap.

### A. Identification and bus (1, 4, 11.6, 17, 18.1)

- [x] A1 Generated tables: KernelRegisters companion (2143 registers with fields, 111 interrupt sources, doorbells, the CP structures),
      58 PCI IDs (1.2), 53 golden tables (vi, gfx, gmc, sdma 3, sdma 2.4, SR-IOV guest), 7 tile-table groups, 885 clear-state values.
- [x] A2 Identify by device ID with the 67FF revision override (1.2); per-chip block versions (1.1), APU, MEC count, SDMA engines,
      display/UVD/VCE versions, SMU generation, MC firmware presence, the Mesa family order.
- [x] A3 Silicon revision (`PCIE_EFUSE4.STRAP_BIF_ATI_REV_ID`; APU SMC 0xC0014044 bits 12:9), external revision (1.3), variants
      Bristol Ridge, P20, P30, P21, P31, P23, P22.
- [x] A4 Constants (1.4) for the fixed chips and from the BIOS GFX info for Polaris and VegaM; 11.6 limits (waves per SIMD, LDS banks,
      L2 per channel, RB+, ETC2, sparse, TC-compatible HTILE, SGPR rule); 9.1 GART size; 17 family numbers.
- [x] A5 Bus resources (4): BAR numbers, VRAM size from `CONFIG_MEMSIZE` with the garbage rule, the doorbell slots, the reference
      clock rule, 40-bit DMA.
- [x] A6 Registration (`amd-polaris`, every ID of 1.2), start: map BAR 5, refuse all-ones, read the identification; `IGpuProbe` with
      name, video memory and temperature; stop, suspend, resume.
- [ ] A7 Resizable BAR (4): sequence through the PCI resizable-BAR capability (needs a BAR-resize service: integration request R2).

### B. Register access (5, 6, 18.3)

- [x] B1 Indirect spaces with their own locks: SMC (discrete `SMC_IND_INDEX_11` with auto-increment, APU `MP0PUB`), PCIE (index and
      data read back), UVD context (9-bit index), DIDT, GC_CAC, MC I/O debug, SQ (index word builder), RLC GPM scratch and SRM ARAM
      (auto-incrementing writes).
- [x] B2 ROM read through SMC `ROM_INDEX` / `ROM_DATA` (6.1).
- [x] B3 Instance selection: `GRBM_GFX_INDEX` (broadcast restore 0xE0000000) and `SRBM_GFX_CNTL` (restore 0) under one mutex each.
- [x] B4 RLC safe mode enter/exit (6.3), with the "RLC running and any CG/PG feature" condition.
- [x] B5 RLC SERDES idle wait and command (6.4), the Stoney mask rule.
- [x] B6 SMC messages (6.5) through the `FirmwarePspSmu` SMU 7 / SMU 8 mailbox.
- [x] B7 Golden-register sequences (6.7) under the `GRBM_GFX_INDEX` mutex; the per-chip table lists of 7.1, 7.2, 7.4.1, 13.2, 13.5.

### C. BIOS, posting and the decision to reset (7.0, 18.2)

- [x] C1 Disabled-ROM read (save `BUS_CNTL`, `D1/D2VGA_CONTROL`, `VGA_RENDER_CONTROL`, SMC `ROM_CNTL`; enable; read through the SMC
      ROM pair; restore, also on failure).
- [x] C2 "Needs reset on init": Apple with `FB_BASE` 0, the quirk table (16.1), SMC already running.
- [x] C3 Post through `ASIC_Init` (AtomBios unit's interpreter) when not posted, and always after the reset on init; the scratch
      registers and the FB scratch plan (AtomBios.md 7.5); the kernel block placed below the BIOS's VRAM reservations.

### D. Common block (7.1, 15.4, 15.5)

- [x] D1 System clock-gating table per chip, doorbell aperture on (7.1) and off (7.6).
- [x] D2 PCIe ASPM phases 1 and 2 (15.5) with the L1 sub-state detection, the P22/Polaris 12 training rule.
- [x] D3 System clock gating by direct writes (15.4: BIF, HDP, ROM, DRM, MC, SDMA) for Fiji, Carrizo, Stoney.

### E. Memory controller (7.2, 7.8, 8.4, 9, 18.4, 18.5, 18.12)

- [x] E1 VRAM size, type (`MC_SEQ_MISC0`, 0xA71 on Fiji and VegaM), channel width and count; row size (discrete and APU forms).
- [x] E2 GMC golden tables and the address map (`mc_program`), both idle waits, VGA lock-out, SR-IOV aperture.
- [x] E3 MC firmware load Tonga and Polaris (8.4), the SR-IOV skip; the Polaris 12 `_32` selection (name rule done in G1).
- [x] E4 GART placement and VM sizing (9.1) (gaps: placement details, RAM rounding).
- [x] E5 GART and VM enable (9.2) and disable (7.6).
- [x] E6 PTE/PDE encoding (9.3) and the GART table (gap: PDE bits of system-memory tables).
- [x] E7 TLB flush, PASID flush (9.4); ring forms in `pm4_vm_flush` / `sdma_vm_flush`.
- [x] E8 PRT enable/disable (9.5).
- [x] E9 Fault decode and acknowledge (9.6).
- [x] E10 Per-process two-level tables over `PageTableBuilder`, VMID allocation.
- [x] E11 Topaz GMC 7.4 (7.8): steps 1 and 2 (pass 1), 4 and 5 (`gart_enable` Topaz form, 256 MiB GART); step 3, `topaz_mc.bin`, is E3.
- [x] E12 Surface layout (9.7): macro mode index, DCC sizing and padding, Fiji pipe workaround, metadata alignment, TC-compatible
      metadata address (`AmdPolarisSurface`). The shared GFX6/7 address computation is a gap (below).

### F. Interrupts (14, 18.6)

- [x] F1 IH ring bring-up, both forms (Tonga/Fiji/Polaris/VegaM and Carrizo/Stoney/Topaz).
- [x] F2 Handling: write-back pointer, overflow rule, entry decode, read-pointer update; `pending()` / `process()` serve both an MSI
  handler and polling; the device attaches an MSI line with a deferred-work thread, or polls.
- [x] F3 Source dispatch (14.2), SQ interrupt word decode (14.4), EDC source read.

### G. Firmware (8, 18.7)

- [x] G1 File names: `<chip>_<image>.bin`, Polaris `_2` first, optional MEC2, MC selection with kickers and the Polaris 12 `_32` rule.
- [x] G2 Containers: common header, gfx v1.0 (through `FirmwarePspSmu`), rlc v2.0, sdma v1.0/v1.1, mc v1.0, smc v1.0; feature gates.
- [x] G3 SMU 7 table of contents (8.3 step 2): entry order and IDs, flags, SR-IOV sizes, the MEC jump-table entry, load masks.
- [x] G4 SMU 7 load sequence (8.3 steps 3 to 7: soft register, DRAM address messages, `LoadUcodes`, status poll) with firmware memory.
- [x] G5 SMU 8 load (Carrizo, Stoney) through `FirmwarePspSmu`'s `AmdFwSmu8`.
- [x] G6 RLC save/restore lists (8.5): format parse, unique selectors, block starts, limits; register upload sequence.
- [x] G7 CP jump-table buffer size (7.4.5).

### H. SDMA (13.1, 13.2, 7.8, 18.8)

- [x] H1 Packet builders (13.1 table), burst NOP, IB and ring padding, the SDMA 3 NOP before FENCE / POLL_REGMEM (none on SDMA 2.4).
- [x] H2 Bring-up, ring test, stop, soft reset, trap interrupt, busy bits.
- [x] H3 Context switching and phase quantum.
- [x] H4 SDMA 2.4 for Topaz; SR-IOV pointer polling.

### I. Graphics and compute (7.4, 7.6, 10, 14.3, 18.9 to 18.11)

- [x] I1 Golden tables per chip, Polaris 10 `CG_ACLK_CNTL`.
- [x] I2 Constants (7.4.2): tile tables, CU discovery and always-on mask, `SH_MEM_*` per VMID, KFD VMIDs, GDS, FIFO, SPI arbitration.
- [x] I3 Render backends, default and harvested raster configuration (7.4.3, 7.4.4).
- [x] I4 RLC stop, reset, power-gating set-up, start (7.4.5); jump-table buffer fill.
- [x] I5 Clear-state buffer (7.4.6).
- [x] I6 PM4 encoder (10.2) with the set-register ranges and padding.
- [x] I7 Graphics ring bring-up and start stream (7.4.7 step 3).
- [x] I8 MQD build, direct commit (Tonga erratum), direct deactivate; KIQ queue choice, `RLC_CP_SCHEDULERS`.
- [x] I9 KIQ packets: `SET_RESOURCES`, `MAP_QUEUES`, `UNMAP_QUEUES`, `QUERY_STATUS` (encoders; their use is I10).
- [x] I10 Compute ring assignment, MEC doorbell range, `CP_PQ_STATUS`, mapping.
- [x] I11 Ring tests and IB tests (10.8).
- [x] I12 Ring operations (10.4): fences of each ring, pipeline sync, HDP flush, cache flush, GDS switch, wave limit, `SQ_CMD` kill,
      GPU clock counter, VM flush from the ring.
- [x] I13 IB execution sequence (10.3) with context control, CE IBs, `SWITCH_BUFFER`, `COND_EXEC` (the SR-IOV guard and
  metadata are I16).
- [x] I14 Interrupt enables (14.3).
- [x] I15 Shutdown (7.6).
- [x] I16 SR-IOV CE/DE metadata (10.9) and the COND_EXEC guard of 10.3 step 1 in `pm4_graphics_job` (plain and chained-IB forms).

### J. Rendering and compute state (11, 18.13, 18.14, Descriptors companion)

- [ ] J1 `graphics_device()` over the GcnShaderIsa unit's GFX8 backend: preamble (11.2), draws (11.3), compute dispatch (11.4), CP DMA
      (11.5), descriptors and barriers (Descriptors companion).

### K. Display, video, audio co-processor (12, 13.3, 13.4)

- [ ] K1 Display through the DisplayCore unit (DCE 10 / 11 / 11.2 / 11.22), `DMIF_ADDR_CALC`.
- [ ] K2 UVD/VCE through the VideoCodecs unit (open). The codec clocks of 13.3, both forms, are done (`AmdPolarisCodecClocks`,
      AmdPolarisCodecClocksTest); the BIOS divider query and the call belong to the codec wiring.
- [ ] K3 ACP (13.4): path selection, reset/clock sequences, SRAM banks, DMA engine and descriptors.

### L. SR-IOV guest (13.5)

- [ ] L1 Detection, mailbox send/receive, the guest state machine, guest golden tables.

### M. Power and reset (15, 18.16, 18.17, 18.19)

- [x] M1 Graphics clock gating, direct sequences (Fiji, Carrizo, Stoney) and through the SMC (Tonga, Polaris).
- [x] M2 Graphics power gating (15.2), Carrizo/Stoney and Polaris 11/12/VegaM forms.
- [x] M3 Graphics soft reset (15.6), MC soft reset.
- [x] M4 BACO (Baco companion) and the PCI configuration reset.
- [x] M5 Suspend and resume (15.7) of every driven block: MQDs restored verbatim, the GART table saved to system memory, the post test
      again on resume; the 15.6 recovery (step 8) on a privileged fault with the pending fences reported failed.

### N. Quirks (16)

- [x] N1 Carrizo GPR initialisation (16.2), EDC counters.
- [x] N2 Polaris 10 board voltage-regulator I2C writes (through the BIOS's hardware-assisted I2C, after every post); the reset-on-init
      quirks drive the whole-device reset (gap: the two documents disagree on line and slave).

### O. Compute scheduler, debug, profiling (Kfd, Debug, PerfCounters companions; 18.20, 18.21)

- [ ] O1 User compute queues (HIQ, `MAP_PROCESS`, `RUN_LIST`, CWSR sizing).
- [ ] O2 Wave dumps through `SQ_IND_*`, performance counters, thread trace.

## Never run on hardware

Everything. No GFX8 card or APU is attached to the test machines here, and QEMU emulates none of these chips. The unit is validated
against `tests/FakeAmdPolarisGpu.hpp` and the register models in the tests, written from the document. On x86-64 the kernel reaches
the unit through `GpuPool::bind_native_drivers()` and `DriverHost::bind_pci` once the unit is listed in `Units.list`; the AArch64 and
RISC-V images get it too (`arch: all`) but bind no PCI devices there today.

## Open gaps

| Gap | Cause |
|---|---|
| J1, K1, K2, K3, L1, O1, O2 | not reached in the six passes and the review of wave 2: the unit brings the engines up and keeps them running, but offers no `graphics_device()`, display, video, audio co-processor, SR-IOV guest or user compute queues yet. J1 is built on the GcnShaderIsa unit's GFX8 back end (`AMD/GcnIsa`), K1 on the DisplayCore unit's DCE 10/11 path (`AMD/DisplayCore`) and K2 on the VideoCodecs unit (`VideoCodec/AMD/VideoCodecs`); all three wave 1 units are in the tree now (earlier passes found the GcnIsa and VideoCodecs folders empty), so these parts are implementable and are the next work for this unit, not hardware-blocked gaps. |
| A7 Resizable BAR | `IPciBus` offers neither BAR sizes nor a resize (request R2). |
| COND_EXEC skip range (10.3 step 1, 10.9) | the document gives the guard's skip count as "the number of following dwords" without saying where the skipped part ends; `pm4_graphics_job` patches it to cover everything after the guard up to the fence, so the fence of a skipped job is still written and its waiters are released. The guard precedes the VM flush (the document's order); a skipped VM flush is the caller's to repeat. |
| DE metadata per IB (10.9) | 10.3 step 4 emits the DE metadata "first" for a preemptible IB; the unit writes it before every preemptible draw-engine IB of a job, and the CE metadata once, before CONTEXT_CONTROL, for every SR-IOV job. No SR-IOV guest (L1) uses this yet. |
| GFX6/7 surface computation (9.7) | 9.7 says the pixel-to-address mapping, the GFX6/7 macro-tile adjustments, the HTILE / CMASK / FMASK sizes and the GFX6/7 metadata alignment are those of SouthernSeaIslands.md 9.8 to 9.10, unchanged. They belong to the SouthernSeaIslands unit's document (a sibling of the same wave); this unit implements only the GFX8 differences 9.7 lists, and `meta_base_alignment` takes the GFX6/7 value as an argument. Nothing in this unit lays out surfaces until J1. |
| Undefined `MICRO_TILE_MODE_NEW` values 5 to 7 | not defined by the documents and in no table; `decode_tile_mode` reads them as Display. |
| Codec clock dividers (13.3) | "Dividers come from the BIOS clock-divider query": `AmdPolarisCodecClocks` takes the post divider as an argument; which `ComputeMemoryEnginePLL` result field carries it for these BIOS revisions is not stated, so the query is left to the codec wiring (K2), where the VideoCodecs unit's clock request is known. |
| MSAA DCC padding bound | `dcc_padded_pitch` gives up (empty) after 2^20 pixels of pitch growth, which no real surface needs; addrlib's own bound is not documented. |
| VRAM CPU window | BAR 0 has no size in `IPciBus` (R2): the unit maps min(VRAM, 256 MiB) from BAR 0's base, the smallest BAR 0 any GFX8 board has. The GART table and the MC scratch page sit at the top of that window (64 KiB aligned), below any VRAM block the video BIOS reserves (AtomBios.md 7.5). |
| Whole-device reset method | BACO needs the PowerPlay table's BACO capability, whose place in the Tonga PowerPlay table the documents do not give: the unit always uses the PCI configuration reset of 15.6 when the reset on init is needed (every discrete GFX8 part supports it). |
| Polaris 10 regulator line and slave | VolcanicIslandsPolaris.md 16.1 says line 0x10, slave 0x96; AtomBios.md 16 says slave 0x10 (8-bit form) on line id 0x96, the order of the reference driver's call (consulted only to settle this). The unit uses AtomBios.md's (`kPolaris10RegulatorWrites`); 16.1 should be corrected. |
| KIQ re-start | 10.5 builds the KIQ MQD from the current `CP_HQD_PQ_RPTR`; after an earlier start that register holds the old queue's pointer while the new ring starts at 0. The unit deactivates the KIQ's HQD (10.5 "deactivating a queue directly", drain) before building its MQD, which leaves the pointers at 0. |
| Fence sequence wrap | the 32-bit fence sequences of the rings are compared as plain numbers (a wrap after 2^32 submissions is not handled). |
| Interrupt thread and direct engine calls | the deferred-work thread processes the IH ring and runs the 15.6 recovery on a privileged fault; `process_interrupts()`, `recover_graphics()` and `counters()` take the engines' interrupt mutex, so a caller of `poll()` or `recover_graphics()` on another thread is serialised with the thread (the review's TSan run of AmdPolarisDeviceTest found the race this closes). suspend and stop first stop that thread (`publish(false)` waits for a run in progress); a direct `poll()` caller must not race `stop()` itself, as the engines are freed there. |
| `MTYPE`, `SH_MEM_CONFIG` enum values | 7.4.2 and 10.5 name `MTYPE_UC`, `MTYPE_NC`, `ALIGNMENT_MODE_UNALIGNED` and `ADDRESS_MODE_HSA64` without their numbers; taken from the reference tree's `gfx_8_0_enum.h` (NC 1, CC 2, UC 3; UNALIGNED 3; HSA64 2). |
| `RLC_CSIB_LENGTH` unit | 7.4.5 does not say whether the length is in bytes or dwords; the reference driver writes the clear-state size in dwords, and the unit does the same. |
| CP jump-table buffer layout | 7.4.5 gives the buffer size but not the layout; the unit copies each image's jump table (CE, PFP, ME, MEC, MEC2 on Carrizo; four on Stoney) whole and back to back, as the reference driver does. |
| CP ring size | 10.1 gives no size; the unit uses 64 KiB per ring (`kCpRingBytes`) and accepts 4 KiB to 2 MiB powers of two. A ring smaller than the 7.4.7 start stream (padded to 1024 dwords) fails the start with TooLong. |
| Harvested raster with no backend reported | 7.4.4 harvests when the enable mask differs from the full mask; a mask of 0 (every backend reported off, which no real part has) is treated as "not harvested" and the default is broadcast. |
| "Current register values" in the MQD | 10.5 builds `cp_hqd_*` fields "from the current register values"; the unit reads the whole register block of the selected queue and sets the table's fields on top, keeping the other bits. |
| Queue write-back slots | 10.5's `vi_mqd_allocation` has `wptr_poll_mem` and `rptr_report_mem` slots; the unit points the queues at each ring's own write-back page (read pointer at 0, write-pointer shadow at 8, fence at 16, IB-test slot at 24) and fills only the allocation's CU and RB masks. |
| GRBM_STATUS2 idle value | 7.6 waits for "GRBM_STATUS2 reads 0x8 (RLC idle)"; the unit compares the whole register with 0x8. |
| Privileged-fault recovery | 14.3: sources 184 and 185 are counted and the ring ID kept (`AmdPolarisCp::last_fault_ring`); `process_interrupts()` runs the whole-graphics recovery (15.6 steps 1 to 8) on any new fault rather than a per-queue reset, as 15.6 gives no per-queue form for the kernel rings. A failed recovery leaves the rings stopped and `stage()` naming the step. |
| CP model | the tests' CP runs the packets at once and to the published pointer, and does not check reserved bits; see the assumptions at the top of `tests/FakeAmdPolarisCp.hpp`. |
| SDMA ring size | 13.2 gives no size; the unit uses 256 KiB per engine (`kSdmaRingBytes`) and accepts 4 KiB to 1 MiB powers of two. |
| Phase quantum above the field range | 13.2 halves the quantum into VALUE (16 bits) and UNIT (4 bits) until it fits; a quantum that needs a unit above 15 is clamped to VALUE 0xFFFF, UNIT 15. |
| Golden register 0x70 of SDMA | the document calls it the "pipe-count field", but the mask it gives covers `PIPE_INTERLEAVE_SIZE`; the unit writes the mask and value as given. |
| SDMA 2.4 register offsets (Topaz) | 13.2 describes the differences of SDMA 2.4 (no doorbell, no context switch steps, register-published write pointer) but no register list; the unit assumes the SDMA 3 offsets. |
| SDMA IB test | 13.2 names an IB test without a pattern; the unit applies the 10.8 pattern (WRITE of 0xDEADBEEF over 0xCAFEDEAD from an IB with VMID 0, then a fence). |
| SR-IOV doorbell register | under SR-IOV the doorbell offset is still written, with ENABLE 0, as the polled pointer is used. |
| SMU 7 jump table 2 | 8.3 does not say where CP_MEC_JT2 points; Linux (`amdgpu_cgs.c`, consulted only for this) uses MEC1's jump table for both on VI. The unit does the same. The MEC entry's size is the code before the jump table (`jt_offset * 4`), and the jump table starts at ALIGN(MEC ucode size, page) after the MEC image, from the same source. |
| SMU 7 scratch and storage sizes | not in the document; taken from the reference tree (`smu7_smumgr.c`: 200 pages of SMU scratch; `gfx_v8_0.c`: 64 pages of MEC storage under SR-IOV). |
| SMU 7 TOC and scratch memory | the reference driver keeps them in VRAM; the unit places them in GART memory (system memory), which the SMC reads through the same GPU address space. |
| SMC start and lock | the SMC firmware start is done by `FirmwarePspSmu`; the SMU 8 load runs `AmdFwSmu8` under the unit's SMC pair lock (`AmdPolarisAccess::smc_pair_mutex`), as `AmdFwSmu8` takes only its own lock for the MP0PUB pair. |
| SMU 8 jump table 2 and SDMA1 on Stoney | not loaded (FirmwarePspSmu.md 8.6.2); on Carrizo CP_MEC_JT2 points at MEC1's jump table, as on SMU 7. |
| DRM light sleep register | 15.4 gives dword 0x157A bit 0 with no register name; the unit writes it as an MMIO dword. 15.1 lists DRM LS among the defaults of Tonga and Polaris only (through the SMC), so on Carrizo and Stoney it is available but off by default. |
| PDE bits for page tables in system memory | 9.3 gives a PDE as table address \| Valid. The per-process tables live in system memory (`DmaBuffer`), so the unit also sets System and Snooped in the PDE, as it does in a PTE that points at system memory; whether the GFX8 walker reads those PDE bits is not stated. |
| Page directory reached through the GART | the directory and tables are system memory; the page-table base register gets the directory's GART address (it is mapped into the GART on `initialize`). |
| GART placement details (9.1) | "the larger free hole" is read as: below VRAM from 0, or above VRAM from the top of the 40-bit space; the hole above VRAM starts at the next 4 GiB boundary. A tie goes above. |
| VM size from RAM (9.1) | RAM is rounded up to whole GiB before the 3x rule. |
| `reserved_top` of the per-process address space | the document leaves the reserved top range open; the unit reserves 0x402000 bytes (the CSA and the top guard) and the bottom 64 KiB. |
| Unused GART entries | point at the dummy page (Valid, System, Snooped, R/W/X) rather than 0, so a stray access reads the dummy page instead of faulting. |
| Fragment field | always 0: no fragment computation for contiguous ranges (a performance gap, not a correctness one). |
| `MCCLIENT` byte order in 9.6 | decoded most-significant byte first as four ASCII characters. |
| Carrizo-form IH fields | 14.1 names `ENABLE_INTR`, `MC_VMID`, `RPTR_REARM` and `WPTR_OVERFLOW_ENABLE` without bit positions for the `oss_3_0_1` registers; the positions (IH_CNTL bits 0, 4, 28:25; IH_RB_CNTL bit 16) were taken from the reference tree's `oss_3_0_1_sh_mask.h`. |
| Topaz VM register offsets | 7.8 says GMC 7.4 uses the `gmc_7_1` headers; the unit assumes the VM register offsets equal the GMC 8 ones it generates (7.8 says the GMC 8 code was derived from them). Only `VM_L2_CNTL4` is skipped on Topaz, as 7.8 step 4 does not write it. |
| Carrizo-form IH write-back | the write pointer goes to its own 4 KiB page mapped into the GART (the document says "ring in GTT" only). |
| `process()` per-call bound | at most two rings' worth of entries per call, so a stuck overflow bit cannot hold the CPU; the rest is taken on the next call. |
| `SET_CONTEXT_REG` range | 10.2 gives bytes 0x28000 to 0x29FFF (dwords up to 0xA7FF); `vid.h` in the Commands companion ends it at 0xA400. The unit accepts the document's range. |
| `GDS_COMPUTE_MAX_WAVE_ID` (dword 0x3348) | above the `SET_CONFIG_REG` range of 10.2, but 10.3 writes it with `SET_CONFIG_REG`; `pm4_reset_wave_id` builds that packet without the range check. |
| Engine of the VM-flush wait | 9.4 does not say which engine runs the `WAIT_REG_MEM` delay; the unit uses PFP on the graphics ring (as the pipeline sync does) and ME elsewhere. |
| `CPC_INT_STATUS` write of the KIQ fence | 10.4 gives no control word; the unit uses register destination with write-confirm. The driver polls KIQ fences (10.4), so the form is not used by default. |
| `GEN_PTEPDE` entry count | the Commands companion has no layout for this packet; the 13.1 sequence is followed and the count is limited to 0x7FFFF entries per packet (the width of the count word is not given). |
| SMU 7 table-of-contents entry size | Section 8.3 says 24 bytes per entry, but its own field list (u16, u16, five u32, u16, u16) adds up to 28. The Linux header `smu_ucode_xfer_vi.h` (`struct SMU_Entry`, consulted only to settle this) has the 28-byte layout of the field list; the unit uses 28 (`kTocEntryBytes`). The document should be corrected. |
| TOC `flags` of the MEC jump-table entries | 8.3 gives flags 1 "for the RLC and MEC entries"; whether CP_MEC_JT1 / JT2 count as MEC entries is not stated. The unit sets 1 for RLC_G (10) and CP_MEC (6) only. |
| Topaz MC image | 8.1 lists MC images for Tonga and Polaris only, 7.8 loads `topaz_mc.bin`; the unit follows 7.8 (Topaz has an MC image). |
| ROM read path | 7.0 step 2 enables the ROM and "reads the ROM"; with no PCI expansion-ROM mapping in `IPciBus`, the read goes through the SMC `ROM_INDEX` / `ROM_DATA` pair of 6.1. |
| APU temperature | the document gives no SMU 8 temperature register: `temperature_millicelsius()` answers -1 on Carrizo and Stoney. The discrete reading is FirmwarePspSmu.md 15.4 (`CG_MULT_THERMAL_STATUS.CTF_TEMP`). |
| Resizable BAR (A7) | `IPciBus` offers no BAR resize; request R2 |
| The register BAR window is mapped as 256 KiB | `IPciBus::memory_bar` gives a base and no size; every register the document names lies below byte 0x40000 |
| Video BIOS of APUs (7.0 step 2) | comes from ACPI (VFCT); the unit reads no ACPI table itself |
| SMC clock-gating request masks | 15.3 / 15.4 say the Tonga and Polaris gating goes "through the SMC" but give no request word layout; the block masks (3D CG 0x200000, 3D LS 0x400000, RLC LS 0x800000, CP LS 0x1000000, BIF MGCG 0x400 and the rest) and the block-to-mask mapping were taken from the reference tree's `smu7_clockpowergating.c` and `smu74.h` (consulted only for these numbers). |
| `CPM_CONTROL.REFCLK_XSTCLK_ENABLE` | 15.5 names the field without a position; bit 22 was taken from the reference `bif_5_0_sh_mask.h`. |
| Clock gating under SR-IOV | 15.3 does not say; a virtual function changes no gating (the host owns it), and the functions return Done without writes. |
| Safe mode in clock gating | 15.3 wraps the direct sequences in RLC safe mode; the SMC form sends messages only and enters no safe mode. |
| MGCG disable overrides | 15.3 lists the override bits to set when disabling; the unit sets all four (`RLC_CGTT_MGCG_OVERRIDE` bits 0, 1, 2, 5) in one write. |
| MC firmware training timeout | 8.4 polls TRAIN_DONE without a failure rule; a timeout is reported (`TrainingTimeout`) but treated as non-fatal by `mc_firmware_ok`, as memory may still work at the BIOS settings. |
| Display blanking before the MC reset | 15.6 stops the display controllers before an MC soft reset; the display is another unit, so `mc_soft_reset` leaves it to the caller. |
| BACO model | the test models the BACO_CNTL handshakes and the SMC GCK pair from the Baco companion's tables only (which bits the hardware sets after which write); the timing of real hardware is not modelled. |
| Bus mastering after a failed configuration reset | if CONFIG_MEMSIZE does not come back, bus mastering stays off (the device is unusable) and the error is returned. |
| Carrizo GPR shaders | 16.2 allows any shader that writes all 64 VGPRs (or all allocated SGPRs); the unit encodes its own from GcnShaderIsa.md (VOP1 v_mov_b32, SOP1 s_mov_b32, s_waitcnt, s_endpgm with GFX8 opcodes), checked against the encodings but never run on a GPU. The GPU-reset rule (set the ring's preemption condition and flush HDP first) is the device wiring's. |
| The model's behaviour (safe-mode acknowledge, SERDES idle, SMC firmware answers) | written from the document; see the assumptions at the top of `tests/FakeAmdPolarisGpu.hpp` |

## Integration requests

### R1: decide between `AmdVegaM` and this unit for the Vega M
- File: `src/Hardware/GraphicsProcessingUnit/AMD/AmdGpuGenerations.cpp` (the row 0x694C..0x694F, "Polaris family, Kaby Lake-G", by
  which the existing AMD path picks `AmdVegaM`)
- Change: once this unit drives the graphics engine (checklist I), drop 694C/694E/694F from the existing table so `DriverHost::bind_pci`
  offers them to `amd-polaris`.
- Why: both cover the Vega M; only one may own the device.
- Without it: the existing driver keeps the Vega M; this unit binds the other GFX8 chips (it registers the Vega M IDs as well, and the
  pool offers it only adapters its own table left without a driver).

### R2: a BAR-resize service on `IPciBus`
- File: `src/Hardware/Bus/Pci/IPciBus.hpp`
- Change: `virtual bool resize_bar(PciAddress, uint8_t bar, uint64_t bytes)` (default false) that disables decoding, writes the
  resizable-BAR control and re-assigns the window, keeping other BARs; and `virtual uint64_t bar_size(PciAddress, uint8_t)`.
- Why: section 4's resizable-BAR step, and mapping the register BAR by its real size.
- Without it: BAR 0 stays at the size the firmware gave; the unit never needs more than the CPU window for its own work.

## How to check

```
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris --clean
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris --test AmdPolarisChipTest
python3 -I src/Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/generate_tables.py   # after a document change
python3 -I src/Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/generate_packets.py  # after a Commands companion change
python3 -I src/Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/generate_baco.py     # after a Baco companion change
```

Tests (pass 6 adds AmdPolarisEnginesTest and AmdPolarisDeviceTest, the whole bring-up against the board model): AmdPolarisChipTest (single-threaded), AmdPolarisSurfaceTest (single-threaded, review pass), AmdPolarisCodecClocksTest (review pass), AmdPolarisAccessTest (threads on the pair locks and the GRBM selection),
AmdPolarisFirmwareTest (parsers with truncation and bit-flip cases), AmdPolarisRegistrationTest, AmdPolarisEarlyTest, AmdPolarisVmTest
(GART and VM spaces from several threads, every allocation failure), AmdPolarisIhTest (a device thread producing entries while the
driver consumes them), AmdPolarisPm4Test (PM4 and SDMA packets word by word, every writer size, the clock counter from threads),
AmdPolarisSdmaTest (an engine model, 4 threads submitting), AmdPolarisSmu7LoadTest, AmdPolarisSmu8LoadTest, AmdPolarisGatingTest,
AmdPolarisGfxTest, AmdPolarisCpTest (a CP model, 4 threads submitting to the graphics and compute rings), AmdPolarisPowerTest (MC
firmware, gating, resets, ASPM; two threads), AmdPolarisBacoTest (a BACO handshake model), AmdPolarisGprInitTest (the CP model).

ThreadSanitizer (pass 3): every test except AmdPolarisChipTest (single-threaded) was built with `-fsanitize=thread` into
`build/hosttmp/AmdPolaris/tsan` and passed with no report: AmdPolarisSdmaTest, AmdPolarisVmTest, AmdPolarisIhTest, AmdPolarisPm4Test,
AmdPolarisAccessTest, AmdPolarisSmu7LoadTest, AmdPolarisSmu8LoadTest, AmdPolarisGatingTest, AmdPolarisRegistrationTest,
AmdPolarisFirmwareTest, AmdPolarisEarlyTest. Pass 4: AmdPolarisCpTest and AmdPolarisGfxTest, built the same way, passed with no
report.

Review pass (wave 2): AmdPolarisEnginesTest, AmdPolarisDeviceTest and AmdPolarisPm4Test built with `-fsanitize=thread` into
`build/hosttmp/AmdPolaris/tsan`. AmdPolarisDeviceTest first reported a data race in `process_interrupts()` (the MSI thread and a `poll()`
on the test thread); after the interrupt mutex was added all three pass with no report.

Last check (review pass): `driver-unit-check: AmdPolaris passed`; 29 sources compiled for x86_64, aarch64 and riscv64 with 0 warnings,
loongarch64 with 58, all of them the toolchain's "triple-implied ABI conflicts with provided target-abi 'lp64s'" note (twice per source,
for any unit, not from the code); 21 tests passed under ASan and UBSan.

On real hardware, look first at the boot-log line of the instance: its name ("AMD Polaris 10 ...") and status ("identified", or the
step that failed).
