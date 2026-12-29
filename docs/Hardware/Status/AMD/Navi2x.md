# AMD Navi 2x (GC 10.3, RDNA 2): state of the driver unit

The unit `src/Hardware/GraphicsProcessingUnit/AMD/Navi2x` (manifest `Driver.unit`, name `AmdNavi2x`, registered as `amd-navi2x`
through `hardware::amd_navi2x::register_amd_navi2x`, built for every architecture) is written from
[docs/Hardware/AMD/Navi2x.md](../../AMD/Navi2x.md) and its companions (`KernelRegisters`, `GoldenRegisters`, `ClearState`,
`ProductNames`). It links the wave 1 units `AmdgpuCore` (`needs`: register access with the PCIE fallback, IP discovery loading and
parsing, the mode-1 sequence) and `FirmwarePspSmu` (`needs`: the SMU mailbox, the swsmu back ends, bring-up, metrics, thermal, BACO
and mode-1/mode-2 messages, the PSP register map). Where the document points to Navi1x.md (same wave), the code follows [Navi1x.md](../../AMD/Navi1x.md) and nothing is taken
from the Navi1x folder.

Pass 1 built the bottom of the stack: the generated register, PCI ID, product name, golden, clear-state and cleaner-shader tables;
chip identification from the discovery table and every per-chip fact the later passes select on (sections 1, 3, 4.2, 5.2, 8, 9.1, 12,
13, 15.1 to 15.3, 16); the graphics-core register steps before the command processor (instance and queue selection, RLC safe mode,
golden registers, GRBM CAM, constants and harvest maps, RLC PSP bring-up, CP halt and KIQ selection, binner workaround, power brake);
the clear-state buffer and ring stream and the cleaner-shader helpers; the NBIO 7.2/7.3/7.5 sequences of the APUs. The registered
instance identifies the chip and offers an `IGpuProbe` (name, revisions, product, video memory); no engine is driven yet.

Pass 2 added the memory controller of section 9 and the NBIO common init of the discrete chips: a hub class for GFXHUB 2.1, MMHUB 2.1
and MMHUB 2.3 (GART enable, fault defaults, TLB flush on engine 17 with the MMHUB semaphore, page-table binding, fault decode with
the client tables, UTCL2 harvest, halt, mode-2 save and restore, MMHUB clock gating), HDP 5.0 / 5.2 (init, flush through the remap page
or directly, read-cache invalidation, memory power modes, gating) and ATHUB gating, the PTE and PDE encoders, the GMC enable order of 9.3
with S0ix resume and rollback, the UMC 8.7 ECC path of Navi 21, and NBIO 2.3 / 3.3 (`PCIE_CONFIG_CNTL`, remap, doorbells, self-ring,
FB access, interrupt control, the doorbell-interrupt clear after BACO, bus-interface gating). Identification now also keeps the MMHUB,
HDP and ATHUB bases of the discovery table.

Pass 3 added submission and interrupts: the generated SDMA packet layouts and MQD words of the Packets companion, an SDMA 5.2 packet
writer with the cache-policy extension and the 30-bit counts, the SDMA engine (start of up to four instances with `LLC_NOALLOC` and the
`UTCL1_PAGE` policies, 64-bit doorbells and their NBIO ranges, the VF variant, kernel submission per instance under a lock, ring test,
trap interrupt enable, stop, freeze-based reset and preempt, the Van Gogh direct write-pointer path with its GFXOFF hold, the SDMA MQD),
the graphics soft-reset plan and pulse and the compute and graphics queue resets of 10.2, the GPU clock counter read of 15.2, and the
OSSSYS 5.2 IH bring-up over AmdgpuCore's IH (with `IH_CHICKEN` at its GFX10.3 location), the NBIO side of it, the 14.4 source
classification with Navi 21's SDMA 2/3 client IDs and the CP fault-interrupt enables of 7.3 step 10. Identification now also keeps the
OSSSYS bases.
Pass 5 added the power side of 15: GFX clock gating (MGCG, CGCG/CGLS, 3D CGCG/CGLS, FGCG in safe mode, the idle interrupts) and SDMA
clock gating and light sleep with their firmware gates; NBIO 2.3 ASPM (Navi1x.md 15.5 steps 1 to 15); the SMU over FirmwarePspSmu (the
firmware device over the discovery table and the NBIO SMN pair, the back end per MP1 version, versions, the driver table, the bring-up
with this chip's hooks: DPM level tables, the APU VCN/JPEG power-up, the thermal range; metrics sensors and temperature; the GFXOFF vote
with CPU-access holds; mode 1, mode 2, MP1 notices and the suspend plan); and the whole-chip resets (method choice, mode 1 over
AmdgpuCore's sequence with the PSP bootloader wait, mode 2 with the GFXHUB halt, save and restore, BACO with the RAS doorbell rule, PCI
reset, the reset-before-init test). Identification now also keeps the MP0 and THM versions.
Wave 2, pass 1 added the rendering and compute state of section 11 as pure functions and PM4 emitters over the generated pipeline
registers of the Registers companion (1910 registers, 4389 fields, 93 enumerations): the preamble with CU masks and late allocation,
NGG and off-chip parameters, shader limits, RB+ and the MALL cache-control bits, buffer/image/sampler descriptors with `LLC_NOALLOC` and
`BIG_PAGE`, draw and dispatch packets, GCR barriers with the non-power-of-two L2 rules, SQ thread trace and `CP_PERFMON_CNTL`, BVH
descriptors, nodes and the intersect instructions (through the GcnShaderIsa assembler's types), and VRS. A failed PSP `init` now gives
the host-side file copies back at once.
Wave 2, pass 2 added the kernel's GPU memory (E10): the MC location read, the windows, the GART table and scratch page in VRAM, the
dummy page, VRAM and GTT buffers as the `IFwMemory` the PSP and SMU take, and the GART TLB flush over both hubs.
Wave 2, pass 3 added the first device bring-up blocks (`AmdNavi2xBringUp`): COMMON, GMC and IH as `IAmdBlock`s driven by AmdgpuCore's
sequencer, with the platform steps between them (write-back page, IB pools, reset magic), late gating per 15.3, suspend / resume with
the GART written back after lost VRAM, and teardown of whatever a failed step reached. The GPU memory gained `restore_gart` and
`shut_down`.
Wave 2, pass 4 put the firmware blocks into the bring-up list after IH: the PSP (`AmdNavi2xPspBlock`: files and firmware buffer in
software init, FirmwarePspSmu 7.2 as the sequencer's firmware step, suspend / resume / teardown) and the SMU (driver table in software
init, the PMFW bring-up in phase 2, the S3 and S0ix suspend plans, resume, features off at teardown), with the sequencer told the PSP
loads firmware and `load_smu_firmware` checking that the PSP put the SMU image in on a discrete chip. S0ix (15.7) now leaves the PSP
alone both ways and the GFXHUB enabled at suspend. `AmdNavi2xPsp::release` and `AmdNavi2xSmu::release_driver_table` give their
buffers back in the blocks' software teardown.
**Nothing has run on hardware or in QEMU.** The tests compare the code with register models written from the same document, so they
show agreement with the document, not with silicon.

## Parts

| Section of the document | File | Host test | State |
|---|---|---|---|
| KernelRegisters companion: 713 registers of ten blocks with fields, at their GFX10.3 locations | `AmdNavi2xRegisters.hpp` (generated by `generate_tables.py`) | AmdNavi2xChipTest | complete |
| 1.1 PCI IDs, ProductNames, GoldenRegisters, ClearState (extents, 921 values, cleaner shader) | `AmdNavi2xTables.hpp` (generated) | AmdNavi2xChipTest, AmdNavi2xClearStateTest | complete |
| 1, 3, 8, 9.1, 12, 13, 15.1-15.3, 16: chips, revisions, selectors, firmware names and gates, video caps, reset, CG/PG flags, quirk switches | `AmdNavi2xChip.hpp/.cpp` | AmdNavi2xChipTest | complete |
| 1.2, 1.3, 4.2, 5.2, 15.2: identification from the discovery table, bases, SDMA instance addressing, VCN harvest | `AmdNavi2xIdentify.hpp/.cpp` | AmdNavi2xIdentifyTest | complete |
| 6, 6.1, 7.3-7.9 (register part): selections, safe mode, golden, CAM, constants, RLC, CP halt, KIQ, binner WA, power brake | `AmdNavi2xGfx.hpp/.cpp` | AmdNavi2xGfxTest (threads) | complete against the register model |
| 7.6, 7.7, 7.10: clear-state buffer and ring stream, cleaner shader buffer, address and packet | `AmdNavi2xClearState.hpp/.cpp` | AmdNavi2xClearStateTest | complete (decoded packet by packet; truncation) |
| 7.2.1 NBIO 7.2/7.3/7.5 | `AmdNavi2xNbio72.hpp/.cpp` | AmdNavi2xNbio72Test | complete against `tests/FakeAmdNavi2xNbio.hpp` |
| 9.3, 9.5, 9.6, 15.1, 15.4 (MMHUB part): GFXHUB 2.1, MMHUB 2.1 / 2.3 | `AmdNavi2xHub.hpp/.cpp` | AmdNavi2xMemoryTest (threads) | complete against the register model |
| 9.4, 15.4 (HDP, ATHUB): HDP 5.0 / 5.2, ATHUB gating | `AmdNavi2xHdp.hpp/.cpp` | AmdNavi2xMemoryTest | complete against the register model |
| 9.2: PTE / PDE encoding (`NOALLOC` bit 58, PRT, MTYPE, fragment, huge pages) | `AmdNavi2xPte.hpp` | AmdNavi2xMemoryTest | complete |
| 9.3: GMC enable order, S0ix resume, rollback, disable | `AmdNavi2xGmc.hpp/.cpp` | AmdNavi2xMemoryTest | complete against the register model |
| 9.7: UMC 8.7 ECC (Navi 21) | `AmdNavi2xUmc.hpp/.cpp` | AmdNavi2xUmcTest | register path complete; SMU-table decoder complete, its fetch not wired (open gap) |
| 7.2, 15.5: NBIO 2.3 / 3.3 common init and ASPM | `AmdNavi2xNbio23.hpp/.cpp` | AmdNavi2xNbio23Test | complete against the register model |
| 15.4: GFX MGCG/CGCG/CGLS/3D/FGCG, SDMA clock gating and light sleep | `AmdNavi2xClockGating.hpp/.cpp` | AmdNavi2xClockGatingTest | complete against the register model |
| 8, 15.4, 15.6, 15.7, 16 (SMU part): firmware device, back end per MP1, bring-up hooks, DPM tables, sensors, GFXOFF vote and holds, SMU resets, suspend plan | `AmdNavi2xSmu.hpp/.cpp` | AmdNavi2xSmuTest (threads) | complete against FirmwarePspSmu's PMFW model |
| 15.1, 9.3: mode 1 (SMU, else PSP), mode 2, BACO, PCI reset, method choice, reset before init | `AmdNavi2xReset.hpp/.cpp`, `AmdNavi2xPspReset.hpp` | AmdNavi2xChipResetTest | complete against the models |
| 8, 8.3, 8.6.1, 7.3 step 3: PSP load of every image per chip row (SOS/TOC/TA/ASD, CAP on the VF, SMC, CP, RLC parts, SDMA, VCN, DMCUB), firmware buffer, TA list, suspend and resume, PSP mode 1 | `AmdNavi2xPsp.hpp/.cpp` | AmdNavi2xPspTest | complete against FirmwarePspSmu's PSP model |
| 8.3 (file layouts the FirmwarePspSmu parsers leave open): RLC v2.0-v2.4 parts, DMCUB PSP image | `AmdNavi2xFirmwareFiles.hpp/.cpp` | AmdNavi2xPspTest (truncation, bit flips) | complete |
| 7.3 step 3, Navi1x.md 7.6, 7.8, 10.8: direct loading (GPA override, RLC, PFP/CE/ME/MEC instruction caches, SDMA per instance) | `AmdNavi2xDirectLoad.hpp/.cpp` | AmdNavi2xDirectLoadTest | complete against the register model (file forms: every truncation and header bit flips) |
| Packets companion 2.1, 2.2, 3.2: SDMA opcodes, GCR bits, 47 packet layouts (697 fields), SDMA MQD words | `AmdNavi2xSdmaPackets.hpp` (generated) | AmdNavi2xSdmaTest | complete |
| 10.3 (packets): SDMA 5.2 writer with the cache-policy extension, limits, HDP flush per instance, VM flush, padding, ring wrap | `AmdNavi2xSdmaWriter.hpp/.cpp` | AmdNavi2xSdmaTest | complete |
| 10.3 (engine), Navi1x.md 10.8: SDMA 5.2 start / stop / reset / preempt, doorbells, VF variant, Van Gogh, MQD, trap enable | `AmdNavi2xSdma.hpp/.cpp` | AmdNavi2xSdmaTest (threads) | complete against the register model; the GFXOFF vote goes through `AmdNavi2xSmu` |
| 10.2, Navi1x.md 10.7: soft-reset plan and pulse, idle wait, compute and graphics queue resets | `AmdNavi2xGfxReset.hpp/.cpp` | AmdNavi2xResetTest | complete against the register model |
| 15.2: GPU clock counter | `AmdNavi2xClock.hpp/.cpp` | AmdNavi2xResetTest | complete |
| 14.2, 14.4, 7.3 step 10: IH OSSSYS 5.2 over AmdCoreIh, NBIO side, source classification, CP fault and EOP enables | `AmdNavi2xIrq.hpp/.cpp` | AmdNavi2xIrqTest | complete against the register model |
| Packets companion 1, 3.1, 3.3: PM4 opcodes, graphics and compute MQD word numbers | `AmdNavi2xCpPackets.hpp` (generated) | AmdNavi2xCpTest | complete |
| 7.7, 10.1, 10.2, 6, 4.1; Navi1x.md 7.9, 9.5, 10.2-10.7: KIQ (MQD, register commit), compute and graphics MQDs, `SET_RESOURCES`, `MAP_QUEUES`, legacy `CP_RB0/1`, clear state, ring and IB tests, graphics preemption, stop (Van Gogh order), HDP and VM flush packets, KIQ hub flush | `AmdNavi2xCp.hpp/.cpp` | AmdNavi2xCpTest | complete against the CP model |
| 6, 7.6: virtual-function register access (direct, RLCG with `RLC_SPARE_INT_0` on GC 10.3.0, KIQ in runtime mode) | `AmdNavi2xVfAccess.hpp/.cpp` | AmdNavi2xCpTest | complete against the register model |
| 15.4: graphics power gating (APU RLC PG in safe mode around the GFXOFF vote, discrete vote) and the Van Gogh shutdown hook | `AmdNavi2xGfxPower.hpp/.cpp` | AmdNavi2xCpTest (threads) | complete; `AmdNavi2xSmu` is the `IGfxoffControl` it votes through |
| Registers companion: 1910 pipeline registers (config, SH, context, uconfig) with 4389 fields and 93 enumerations | `AmdNavi2xPipeRegisters.hpp` (generated by `generate_tables.py`), `AmdNavi2xPipeWrite.hpp` (SET_*_REG and whole type-3 packets) | AmdNavi2xRenderStateTest, AmdNavi2xCommandTest | complete |
| 11.3, 11.1, 11.2: preamble (51 registers), PS CU masks, late allocation, `GE_PC_ALLOC`, off-chip parameters, NGG/legacy stage selection, NGG sub-group sizing, shader resource limits | `AmdNavi2xShaderState.hpp/.cpp`, `AmdNavi2xPreamble.hpp/.cpp` | AmdNavi2xRenderStateTest | complete (stream replayed into a register map; refusals) |
| 11.4, 11.5: RB+ down-conversion, blend optimisation, `SX_*` registers, `CB_RMI_GL2_CACHE_CONTROL` / `DB_RMI_L2_CACHE_CONTROL`, `LLC_NOALLOC`, big-page rule | `AmdNavi2xRenderTarget.hpp/.cpp` | AmdNavi2xRenderStateTest | complete |
| 11.6: buffer, image and sampler descriptors (MALL bits, Navi 23 / Van Gogh / Rembrandt read-descriptor rule) | `AmdNavi2xDescriptors.hpp/.cpp` | AmdNavi2xCommandTest | complete (field widths checked) |
| 11.7: draw, indirect and multi-draw, dispatch, `SET_UCONFIG_REG_INDEX`, event indices, `VGT_DRAW_PAYLOAD_CNTL` | `AmdNavi2xDraw.hpp/.cpp` | AmdNavi2xCommandTest | complete except `SET_PREDICATION` / `DISPATCH_TASKMESH` (open gap) |
| 11.8: GCR words, barrier sequence (end-of-pipe event, RELEASE_MEM, WAIT_REG_MEM, partial flushes, ACQUIRE_MEM / PFP_SYNC_ME), non-power-of-two TCC rules, metadata pipe alignment | `AmdNavi2xBarrier.hpp/.cpp` | AmdNavi2xCommandTest | complete |
| 11.9: SQTT start / stop per SE, RB-harvest idle-wait workaround, info record by COPY_DATA, `CP_PERFMON_CNTL` | `AmdNavi2xThreadTrace.hpp/.cpp` | AmdNavi2xCommandTest | complete |
| 11.10: BVH descriptor, node pointers, node layouts, results, `IMAGE_BVH(64)_INTERSECT_RAY` operands | `AmdNavi2xRayTracing.hpp/.cpp` | AmdNavi2xRayTracingTest (encoded by the GcnShaderIsa assembler) | complete |
| 11.11: VRS rates, combiners, `GE_VRS_RATE`, `PA_CL_VRS_CNTL`, `DB_VRS_OVERRIDE_CNTL`, exports, HTILE encoding, driver HTILE, per-chip workarounds | `AmdNavi2xVrs.hpp/.cpp` | AmdNavi2xRayTracingTest | complete |
| 17: INFO facts (device state, IP blocks, CP firmware, video caps) | `AmdNavi2xInfo.hpp/.cpp` | AmdNavi2xInfoTest | complete for the facts; the `IAmdInfoDevice` object open (K3) |
| 9.1, 9.2, 9.5 (device side): MC location and windows, GART table in VRAM, scratch and dummy pages, VRAM and GTT buffers (`IFwMemory`), GART TLB flush over both hubs, GART restore after lost VRAM, shut-down | `AmdNavi2xGpuMemory.hpp/.cpp` | AmdNavi2xGpuMemoryTest (threads) | complete; used by `AmdNavi2xBringUp` |
| 7.1 step 4, 7.2, 7.2.1, 9.1, 9.3, 14.1, 14.2, 15.3 (blocks COMMON, GMC, IH): bring-up through `amd_core::AmdCoreBringUp`, write-back page, IB pools, self-ring, gating, reset magic, suspend / resume, teardown | `AmdNavi2xBringUp.hpp/.cpp` | AmdNavi2xBringUpTest | complete for these three blocks; not yet called by the device (L3) |
| 7.1 step 4, 8, 15.7, 18 item 5 (blocks PSP and SMU): PSP block (`IAmdNavi2xPspBlock`, kept apart from the SMU's headers, R2), SMU block nested in the bring-up, firmware step, S3 / S0ix, failure rollback | `AmdNavi2xFirmwareBlock.hpp`, `AmdNavi2xPspBlock.hpp/.cpp`, `AmdNavi2xBringUp.hpp/.cpp` | AmdNavi2xBringUpTest (with `tests/AmdNavi2xBringUpPspSide.cpp`) | complete for these two blocks against FirmwarePspSmu's PSP and PMFW models |
| registration, `IGpuProbe` | `AmdNavi2xRegistration.cpp`, `AmdNavi2xDevice.hpp/.cpp` | AmdNavi2xDeviceTest | identification and probe only (temperature unknown until D2) |
| test models | `tests/FakeAmdNavi2xNbio.hpp` (RSMU port pair and SMN pair with access logs); `tests/FakeAmdNavi2xUmc.hpp` (UMC 8.7 ECC registers of 8 x 2 channels behind the SMN pair); `tests/FakeAmdNavi2xGpu.hpp` (AmdgpuCore's `FakeAmdCoreDevice` and `DiscoveryBuilder` with the 1.3 versions and 4.2 bases, a PCI bus, a register-space source, a failing allocator); `tests/FakeAmdNavi2xCp.hpp` (command processor model: KIQ started from the HQD registers, legacy rings, PM4 interpreter of the kernel packets, `MAP_QUEUES` from the MQD, per-queue hangs, dropped writes and fences); `tests/FakeAmdNavi2xSmu.hpp` (an `AmdNavi2xSmu` on FirmwarePspSmu's `FakeAmdFwGpu`/`FakeAmdFwSmu`, unchanged, and `SmuPrimed`, the answers of a PMFW that comes up); `tests/FakeAmdNavi2xPspFiles.hpp` (made-up firmware files of a chip row, the PSP hooks); `tests/FakeAmdNavi2xPspSide.hpp` with `tests/AmdNavi2xBringUpPspSide.cpp` (a Navi 21 PSP block on `FakeAmdFwPsp`, in its own file because of R2) | - | - |

The register BAR (BAR 5) is mapped as 512 KiB: `IPciBus` gives no BAR size, and the HDP remap page of 7.2 step 3 is the last page below
`0x80000`; everything beyond goes through `PCIE_INDEX2`/`PCIE_DATA2` (AmdCoreMmio).

## Checklist

Bring-up order of section 18, with every other section placed where the bring-up needs it. `[x]` done and tested on the host, `[ ]`
open, `[gap]` recorded below as an open gap.

### A. Identification (1, 3, 4, 8, 12, 13, 15, 16, 18.1)

- [x] A1 Generated tables from the companions (registers with segment/index/MMIO and fields; moved registers at their GFX10.3 places;
  "GFX10.1 only" rows left out; golden tables with counts checked; clear-state extents and totals checked; cleaner shader; PCI IDs;
  product names). The generator stops on any row it cannot parse.
- [x] A2 Chip from the GC version and from the PCI ID (listed and seen IDs), family numbers, APU flag, per-chip limits of 3
  (pc_lines, binning count, GL2 per channel, MALL, user-mode L3 fallback), SDMA counts, GART size.
- [x] A3 Revision strap at the location of the NBIO version, external revision (offsets, `0x1681` = `0x20`), user-mode ranges.
- [x] A4 Navi 22 VCN instance 1 harvest quirk (also applied by AmdgpuCore's harvest decoder; both agree).
- [x] A5 Sequence selectors by IP version (HDP, MMHUB sequences and fault-client tables, NBIO, NBIO 7.x variants, SMUIO, OSSSYS, IH GPA
  chicken), reset method by MP1 version.
- [x] A6 Identification from the discovery table: refuses missing blocks and versions 1.3 does not list; GC and SMUIO bases from the
  table; SDMA instance addressing of 5.2 (instances 2, 3 in GC segment 2; hypervisor registers); clock counter words of 15.2.
- [x] A7 Firmware names of 8 (graphics images, SDMA, PSP SOS/TOC/TA/ASD/CAP, SMU, VCN by version, DMCUB by DCN and GC) and the gates of
  7.10, 8, 11.1 (cleaner shader, SDMA MGCG/LS, 32-bit predication, task-mesh zero count).
- [x] A8 Display pipes by DCN (12), video capability lists by VCN with the instance-0 harvest case (13), JPEG presence, CG/PG feature
  flags (15.3), behaviour switches of 6.1, 7.5, 9.3, 11 and 16.
- [x] A9 Product names (display only).
- [x] A10 Registration (one pattern per listed and seen ID, display class, priority 1) and the `IGpuProbe` instance: BAR 5, discovery
  from VRAM, identification, revisions, product, VRAM size; failure paths (services, BAR, mapping, every allocation, dead device,
  no table, GC 10.1 table, resume of a dead device).

### B. Register access (6)

- [x] B1 `GRBM_GFX_INDEX` and `GRBM_GFX_CNTL` selections as scoped objects with a lock each, restoring broadcast / 0 (two threads).
- [x] B2 RLC safe mode: skipped when the RLC is off or nothing is gated; enter 3, poll `CMD` 1 us / 100 ms, exit 1 (also after a
  time-out); dead device.
- [x] B3 GRBM CAM (6.1): discrete-only probe with `0xDEADBEEF`, restore through the alias or directly, the seven pairs in order with
  the discovered bases; APUs and VFs untouched.
- [x] B4 NBIO 7.x RSMU port pair (index write, read-back, data access, read-back after a write) and SMN for `RCC_DEV2_EPF0_STRAP2`.
- [x] B5 Register access through a ring (6): write-then-wait packet pair of the VM flush (GFXHUB and MMHUB 2.3 with the semaphore),
  HDP flush per ring kind, KIQ register read / write and the KIQ hub flush on engine 17.
- [x] B6 RLC-guarded writes of a Navi 21 virtual function (`RLC_SPARE_INT_0`, 7.6; `RLC_SPARE_INT` on the other GC 10.3 versions)
  through AmdgpuCore's `vf_route` and `AmdCoreRlcg`, registers checked against the unit's table; KIQ path in runtime mode; RLC errors
  and time-out; bare metal stays direct.

### C. Common and graphics-core init (7)

- [x] C1 NBIO 2.3 / 3.3 common init of the discrete chips (7.2 after Navi1x.md 7.2: revision, memory size, `PCIE_CONFIG_CNTL` written
  only on change, HDP remap or direct flush, doorbell aperture, SDMA/IH/VCN doorbell ranges with argument checks, self-ring aperture,
  FB access, IH interrupt control, the NBIO 3.3.0 doorbell-interrupt clear after BACO, the doorbell-interrupt disable around a BACO
  reset; dead device). ASPM programming is part of J5 (done).
- [x] C2 NBIO 7.2/7.3/7.5 (7.2.1): revision, init registers (written only on change), strap clear on 7.3.0/7.5.1, HDP remap (or direct
  flush), FB access, doorbell aperture and ranges, self-ring aperture, interrupt control, CPM MGCG and light sleep per variant.
- [x] C3 Golden registers (7.4): the chip's tables, mask rule, safe-mode entries (none of the GFX10.3 tables has one), discovered bases.
- [x] C4 Constants (7.5): `GRBM_CNTL`, `GB_ADDR_CONFIG` decode with packers, SA mask, RB map and WGP map with the per-chip skip rules,
  TCC disable masks, `DB_RING_CONTROL`, `SH_MEM_CONFIG`/`SH_MEM_BASES` per VMID, trap configuration, GDS clears.
- [x] C5 RLC (7.6): stop, reset, start (handshake bit), CSB pointer, SPM VMID, SRM, PSP autoload wait; the CSB stream itself.
- [x] C6 Cleaner shader (7.10): image copy, 256-byte alignment, `SET_RESOURCES` address dwords, `RUN_CLEANER_SHADER` packet, firmware
  gate. (Placing it in VRAM and passing it to the KIQ belongs to C7.)
- [x] C7 CP (7.7): halts, KIQ on ME 1 pipe 3 (first free queue), KIQ MQD and register commit (Navi1x.md 10.3 with the dequeue of an
  active queue and the VF variant), compute released before and graphics after the commit, `SET_RESOURCES` (queue mask, cleaner
  shader), compute MQDs with 2048-byte EOP spread over four pipes (ring 0 high priority), MQD graphics rings on both pipes (doorbells
  `0x8B`, `0x8C`) or the legacy `CP_RB0/1` path, clear state on ring 0 after `CP_MAX_CONTEXT`/`CP_DEVICE_ID`, refusals before any write.
- [x] C8 Navi 21 binner workaround (7.8) and power brake (7.9).
- [x] C9 Privileged-register, privileged-instruction and bad-opcode interrupts (7.3 step 10, 14.4): `CP_INT_CNTL_RING0/1` and
  `CP_ME1_PIPE0-3_INT_CNTL` (PRIV_REG and OPCODE_ERROR; the compute pipes have no PRIV_INSTR enable), plus the end-of-pipe enable.
- [x] C10 Direct firmware loading path (7.3 step 3, GPA override off): GPA_OVERRIDE set in CPC then CPG only with the SMU running; the RLC
  (CSB, stop, CGCG/PG off, microcode at 0x2000, version, CSB again, SPM VMID, start); PFP/CE/ME/MEC through 4 KiB-aligned VRAM
  buffers with the cache invalidated (50 ms, all-ones as a lost device), BASE_CNTL fields with the other bits kept, the jump table
  through the port; SDMA per instance in the segment-1 hypervisor block (AmdNavi2xDirectLoadTest). The PSP path stays the normal one.
- [x] C11 Van Gogh shutdown order (un-gate PG, then disable the queues; 7.3): `stop` refuses to run without the hook on Van Gogh;
  `AmdNavi2xGfxPower` is the hook.

### D. Firmware (8)

- [x] D1 PSP: SOS + TA (discrete), TOC + TA/ASD (APUs), CAP on Navi 21 SR-IOV, then every image (through FirmwarePspSmu's
  `AmdFwPspLoader`): files read per chip row (missing required file, bad header, size mismatch each reported with the file), SMC, CP
  with MEC jump tables, RLC v2.x parts, SDMA per instance, VCN by harvest, DMCUB when a display exists; the staged firmware buffer
  (GTT, VRAM on the VF); TA list (RAP, secure display, RAS with RAS, HDCP/DTM with a display); memory training on discrete parts;
  suspend and resume; PSP mode 1 as the fallback of J3 when the SMU does not offer the message (AmdNavi2xPspTest,
  AmdNavi2xChipResetTest).
- [x] D2 SMU (through FirmwarePspSmu): the firmware device over the discovery table (two instances x eight segments, MP0/MP1/THM/SMUIO
  /GC/NBIO...) and the NBIO SMN pair (all-ones when refused); the back end per MP1 version (11.0.7/11/12/13 Sienna Cichlid, 11.5.0/2
  Van Gogh, 13.0.1/3/8 Yellow Carp, 13.0.5); refusals (other family, no mailbox); `pmfw_running`; versions and driver-interface check;
  the driver table; the bring-up and resume with the hooks (DPM level tables of GFX/SOC/UCLK/FCLK/DCEF/VCLK/DCLK, fine-grained first and
  last, counts above 16 refused; APU VCN/JPEG power-up; thermal range from the caller; thermal interrupts on THM 11.0.2); metrics
  sensors with the 1 ms cache and the edge temperature in millidegrees, refused transfers. The SMU firmware image itself is loaded by
  the PSP (D1), and the probe's `temperature_millicelsius()` is wired once the device runs the bring-up (open gap).

### E. Memory (9)

- [x] E1 GFXHUB 2.1 at the GFX10.3 offsets (9.3): system aperture, AGP, FB location, GART context 0 (the size is the caller's GART
  window of A2), L1 TLB, L2 with the bank/BigK fields of the chip, contexts 1-15, fault defaults, VMID 0 flush; the virtual-function
  subset; every register resolved before the first write; disable.
- [x] E2 UTCL2 harvest write on Van Gogh and Rembrandt (9.3), GFXHUB only, before the GFXHUB enable.
- [x] E3 MMHUB 2.1 / 2.3 (9.3) with their own register strides (2.3 repeats per-context and per-engine registers every 8 dwords), the
  enable order (harvest, GFXHUB, MMHUB, HDP init and flush, fault defaults MM then GFX, VMID 0 flush MM then GFX), S0ix resume without
  the GFXHUB steps, rollback of what was enabled when a step fails.
- [x] E4 PTE `NOALLOC` bit 58, PRT, MTYPE, fragment, huge-page and translate-further bits; GART and PDE encoders; level indices (9.2).
- [x] E5 TLB invalidation on engine 17 with the MMHUB semaphore (always given back, also on an ACK time-out), one flush at a time per
  hub (four threads), page-table binding with address checks (9.5).
- [x] E6 Fault decode (address, VMID, CID, read/write, retry) with the GFXHUB and per-MMHUB client tables (9.6); ack.
- [x] E7 GFXHUB halt before a reset (fault defaults off, contexts 1-15 emptied, `EA_BUSY` drain with a time-out) and the mode-2 save and
  restore of every GFXHUB register in the restore order of 15.1.
- [x] E8 HDP 5.0 / 5.2 (9.4): init, flush through the remap page or the direct register with the 5.2 posting read, read-cache
  invalidation, light sleep / deep sleep / shut down with the overrides, medium-grain gating; ATHUB MGCG/LS (refused on a VF).
- [x] E9 UMC 8.7 ECC on Navi 21 (9.7): counter init on all 16 channels, correctable and uncorrectable counts, the page address with the
  LSB rule and the channel-index table, status clear, counter reset, dead device; the SMU ECC-table decoder with truncation and every
  single-bit flip. Fetching that table through the SMU of D2 is not wired yet (open gap).
- [x] E10 The kernel's GPU memory (9.1, 9.2, Navi1x.md 9.3 step 1, AmdgpuCore.md 9.2), the first piece of the device bring-up:
  `GCMC_VM_FB_LOCATION_BASE` / `_TOP` / `GCMC_VM_FB_OFFSET` read (all-ones, a window smaller than VRAM, top below base refused), the MC
  windows through AmdgpuCore's placement with the chip's GART size (512 MiB discrete, 1 GiB APU, plus the SMU buffer), the pre-OS frame
  buffer kept at the bottom and the discovery table's 64 KiB at the top, the GART table and the VRAM scratch page zeroed in CPU-visible
  VRAM, the system dummy page, the `HubConfig` with the physical PDE, VRAM and GTT buffers for the PSP/SMU (`IFwMemory`) with the
  9.2 GART entries, HDP flush after every BAR 0 write and the VMID 0 TLB flush of both hubs (MMHUB, then GFXHUB) after every GART
  change, nothing left bound when a flush is not acknowledged; every failure path and four threads (AmdNavi2xGpuMemoryTest).
  `AmdNavi2xBringUp` (L1) calls it; `AmdNavi2xDevice` does not yet (L3).

### F. Submission (10)

- [x] F1 Two graphics rings and the compute rings; ring tests of every ring (a failed ring marked not ready) and IB tests on graphics
  and compute rings (wrong value and missing fence), graphics preemption by `UNMAP_QUEUES` action 3 (10.1, 10.2). A start that fails
  before the ring tests marks every ring not ready and halts both engines again (review pass).
- [x] F2 SDMA 5.2 start for up to four instances with `LLC_NOALLOC` in `SDMA0_UTCL1_PAGE` (10.3): soft-reset pulse per instance, un-halt,
  `AUTO_CTXSW`, phase quanta, the 11 ring steps, 64-bit doorbells `0x100`/`0x10A`/`0x114`/`0x11E` with their NBIO ranges (SIZE 20), the
  VF variant, stop, freeze-based reset with the `STATUS1` fallback, preempt, ring test, kernel submission per instance (four threads).
  A start that fails at any instance stops every instance it had started, the failing one included (review pass).
- [x] F3 SDMA cache-policy packets and limits (CPV + 3-bit policy on copy, write, fence, poll, fill, timestamp; copy `0x3FFFFF00`, fill 1
  GiB); Van Gogh write-pointer workaround (direct `RB_WPTR` with GFXOFF held until idle); SDMA MQD of 130 words (10.3).
- [x] F4 Soft reset plan (bit 26 `RLC_BUSY` of `GRBM_STATUS2`, never bit 24) and per-queue resets (10.2): RLC stop, halts, set / read
  back / 50 us / clear / read back / 50 us; compute queue (dequeue 2, SPI queue reset, `CP_HQD_ACTIVE`), graphics queue (`CP_VMID_RESET`
  under broadcast, `CP_GFX_HQD_ACTIVE`). Using the plan in recovery belongs to J3 and F1.

### G. Interrupts (14)

- [x] G1 IH OSSSYS 5.2 bring-up with doorbell and self-interrupt update; `IH_CHICKEN` GPA on direct loading (14.2): AmdgpuCore's
  `AmdCoreIh` with the OSSSYS 5 layout, `IH_CHICKEN` moved to `0x048B4` on 5.0.3/5.2.0/5.2.1 (absent on the others), IH doorbell `0x178`
  x 2, NBIO 2.3/3.3 and 7.x interrupt control with the dummy page and the IH doorbell range (a refused range turns the IH off again),
  bus mastering, `RB_USED_INT_THRESHOLD` = 0 on rings 1 and 2 also when they are not used, the `IH_CLK_CTRL` overrides.
- [x] G2 Source table (14.4: SDMA traps and the other SDMA sources by instance with clients `0x01`/`0x05` on Navi 21 only, CP end of
  pipe, privileged faults, generic, KIQ fence, ECC, VM faults by hub with the retry bit, DF ECC, IH self) and servicing (14.3, AmdCoreIh's
  `process_all` with an `AmdCoreIrqTable`). Attaching handlers to the sources is the work of the engines that own them (F1, I1, I2).

### H. Rendering and compute state (11)

- [x] H1 State preamble (51 registers in one stream, every register once), PS CU masks over the weakest active SA, late allocation
  (none at 2 CUs or with scratch, x10 with culling, 127 at most, CU 1 off), `GE_PC_ALLOC`, `VGT_HS_OFFCHIP_PARAM`, the Navi 21 NGG/legacy
  `VGT_FLUSH`, `VGT_SHADER_STAGES_EN` with `PRIMGEN_PASSTHRU_NO_MSG` per chip, NGG sub-group sizing with the GFX10.3 minimum of 29 ES
  vertices, resource limits (AmdNavi2xRenderStateTest).
- [x] H2 RB+ (down-conversion table, epsilon, 9995 write mask, blend optimisation, holes, dual source) and the MALL bits of the
  cache-control registers, descriptors and BVH (AmdNavi2xRenderStateTest).
- [x] H3 Buffer, image and sampler descriptors with `LLC_NOALLOC`/`BIG_PAGE` and the read-descriptor write-compress rule; draw, indirect,
  multi-draw and dispatch packets with `SET_UCONFIG_REG_INDEX` gated on ME feature 26 (AmdNavi2xCommandTest). `SET_PREDICATION` and
  `DISPATCH_TASKMESH` are open gaps (layouts not documented).
- [x] H4 GCR words at their ACQUIRE_MEM and RELEASE_MEM places, the barrier sequence, the non-power-of-two TCC table, metadata pipe
  alignment (AmdNavi2xCommandTest).
- [x] H5 SQTT start and stop per SE with an active CU, the idle wait on Navi 23/24/Rembrandt and harvested Van Gogh, the info record,
  `CP_PERFMON_CNTL` never stopping SQ counters (AmdNavi2xCommandTest).
- [x] H6 BVH descriptor, node pointers with sign extension, node layouts and results, the intersect instructions' operands, encoded by
  GcnShaderIsa's assembler for GFX10.3 (and refused on GFX10.1) (AmdNavi2xRayTracingTest).
- [x] H7 VRS rates, combiners, registers, encodings, driver HTILE and the per-chip workarounds (AmdNavi2xRayTracingTest).
- [ ] H8 The `graphics_device` path through GcnShaderIsa (needs the device to run the full bring-up and submission; not reached).

### I. Display and video (12, 13)

- [ ] I1 DCN 3.0 / 3.1 through DisplayCore with the DMCUB image of A7 and the pipe count of A8.
- [ ] I2 VCN 3.x and JPEG 3.0 through VideoCodecs (AmdVcn*, AmdVcnAv1Decoder) with the capability lists of A8 and the Steam Deck
  indirect-SRAM quirk (13).

### J. Power and reset (15)

- [x] J1 Clock gating sequences (15.4) per the flags of A8: MMHUB MGCG/LS, HDP and ATHUB (AmdNavi2xMemoryTest), NBIO 2.3 and 7.x
  bus-interface MGCG/LS (C1, C2), GFX MGCG (with MGLS and the RLC/CP memory light sleep), CGCG/CGLS, 3D CGCG/CGLS and FGCG in RLC safe
  mode with the enable and disable orders and the idle interrupts, flags 0 on a Navi 21 VF; SDMA clock gating and light sleep per
  instance with the firmware gates (AmdNavi2xClockGatingTest). Every change is written only when it changes a bit.
- [x] J2 Power gating: RLC PG with `RLC_PG_DELAY_3` hysteresis on the APUs in safe mode and the order against the GFXOFF vote
  (AmdNavi2xCpTest, four threads); the vote itself through `AmdNavi2xSmu` (Allow/DisallowGfxOff sent on change only, the first vote
  always, CPU-access holds counted, refused messages leave the state unchanged; four threads in AmdNavi2xSmuTest).
- [x] J3 Mode 1 (discrete), mode 2 (APUs), BACO and PCI resets with the sequence of 15.1: method from the MP1 row and the module option;
  GFXHUB halt first (and the mode-2 save and restore); mode 1 through AmdgpuCore's sequence with Mode1Reset and the PSP bootloader wait of
  the chip's MP0 version; mode 2's seven steps, a refused message reported while the sequence goes on; BACO with the doorbell interrupt
  off under RAS; the reset-before-init test of `C2PMSG_81`; every failure path (AmdNavi2xChipResetTest).
- [x] J4 Clock counter read (15.2; words already in A6): upper / lower / upper with the lower half read again after a carry; 10 ns ticks.
- [ ] J5 NBIO 2.3 ASPM (15.5, Navi1x.md steps 1 to 15, removable and LTR variants, disable) done ([x] in AmdNavi2xNbio23Test); the SMU
  side of S3/S0ix (suspend plan, feature disable, MP1 notices) done in AmdNavi2xSmu; the bring-up's S0ix rules for the blocks it has
  (GFXHUB left enabled at suspend, PSP neither suspended nor reloaded, the SMU's S0ix plan) done in AmdNavi2xBringUpTest; open: the orchestration of 15.7 over every engine
  (needs the device to run the whole bring-up, F1/E/G together, and the display and video blocks of I).

### L. Device bring-up (7.1, 18)

- [x] L1 Blocks COMMON, GMC and IH (7.1 step 4, 18 items 2 to 4) as `amd_core::IAmdBlock`s driven by `amd_core::AmdCoreBringUp`
  (AmdNavi2xBringUpTest, Navi 21 and Raphael from their discovery tables): COMMON = NBIO 2.3 / 3.3 revision check, ASPM when asked
  (bare metal only), init registers, HDP remap or direct flush, doorbell aperture; NBIO 7.x also FB access; late: the self-ring
  aperture (refused without the doorbell BAR address); after BACO the NBIO 3.3.0 doorbell-interrupt clear. GMC = MC location, windows,
  `AmdNavi2xGpuMemory::init` in software init; the 9.3 enable order with the memory's `hub_config` and the GART TLB adapter attached in
  hardware init; S0ix resume without the GFXHUB steps; other resumes write every GART entry back first (`restore_gart`). IH = ring 0
  of 256 KiB in GTT (GART-addressed, 14.1 with PSP loading), its write-pointer slot in the write-back page, 14.2 with MSI or the dummy
  read, bus mastering. Platform steps: the write-back page (32 KiB GTT) after the GMC's hardware init, the IB pools (1 MiB, 128 KiB,
  512 KiB GTT), the reset magic (first 64 bytes of the GART table) and the check for its loss. Late gating per 15.3 and the VF rule
  (MMHUB MGCG and 2.3 LS, HDP MGCG and LS, ATHUB, IH). Teardown order: IH, GMC (hubs off), COMMON (apertures closed), then the
  buffers and the GPU memory's dummy page. Failure paths: bad configuration, dead NBIO, FB location all-ones or too small, no room
  for the table in the CPU view, a hub that never acknowledges, no DMA memory for the IB pools, unsupported OSSSYS, no bus master, late
  init without the doorbell BAR, calls out of order; each leaves nothing enabled or allocated.
- [ ] L2 The blocks after IH. Done (AmdNavi2xBringUpTest, Navi 21 on FirmwarePspSmu's PSP and PMFW models): PSP and SMU, given by
  the caller in `BringUpConfig::firmware` (both or neither; a PSP prepared for the other kind of function is refused). The sequencer
  is told the PSP loads firmware: PSP software init reads and stages the files (the step 3 buffer), its hardware init is the
  firmware step after phase 1 (the IH is up at the first PSP command, no SMU message goes out during the load); `load_smu_firmware`
  loads nothing (the PSP loaded the SMU image itself; APU: system firmware; VF: the host) and fails with `kSmuImage` if the PSP's
  report lacks it on a discrete chip on bare metal (a defensive check: the PSP requires the SMC file there, so the tests cannot reach
  it). SMU: driver table in software init, versions and the PMFW bring-up of FirmwarePspSmu 7.3 in phase 2 (the AmdgpuCore.md 7.3
  step 6 place of SMC, rather than inside `load_smu_firmware` as the pass-3 note had it). Suspend: S3 sends the SMU's 15.10 plan
  (`DisableAllSmuFeatures` on Sienna Cichlid) and the PSP's suspend of 7.2; S0ix (15.7 step 3) leaves the PSP alone both ways and
  uses the S0ix plan; resume loads the PSP again and restarts the SMU (with the S0ix shortcut). Teardown: SMU features off, PSP
  suspended, the firmware buffer and the driver table given back. Failure paths: a missing file (software init, block 3), a refused
  KM ring (firmware step), an SMU that does not answer (phase 2, block 4; the loaded PSP is suspended again), an SMU refusing the
  suspend; each leaves nothing enabled or allocated. SDMA (pass 6; AmdNavi2xSdmaBlockTest, and in AmdNavi2xBringUpTest on Navi 21
  after the PSP and SMU): `AmdNavi2xSdmaBlock` given by the caller in `BringUpConfig::sdma` (refused without the firmware blocks), placed
  after the SMU. Software init: a 1024-dword kernel ring and a slot page (read pointer, write pointer, ring-test slot) per instance in
  GTT; hardware init: the 10.3 start, the ring test of every instance, the Van Gogh GFXOFF hold given back once the test ring is idle,
  the trap interrupt; gating: SDMA MGCG and light sleep per the flags and the firmware gates of 8; S3: trap off and the stop, resume
  starts and tests again; S0ix (15.7 steps 2, 3, 6): neither the gating nor the engines are touched in either direction. The bring-up's
  `sdma_platform()` gives the NBIO doorbell range (2.3: per instance; 7.x: instance 0 only) and turns the GFXOFF hold into the SMU's
  CPU-access holds (only holds the SMU took are released; refusals counted). Failure paths: no memory at each allocation, a ring test
  that never completes (the bring-up fails at block 5 with `kSdma`, the PSP suspended again, nothing allocated), a refused doorbell
  range (this found and fixed a rollback gap in `AmdNavi2xSdma::start`: the instances after the failing one stayed un-halted), hardware
  init before software init, a dead device. Open: the GC block (`AmdNavi2xGfx` / `AmdNavi2xCp` exist as engines, not yet as an
  `IAmdBlock`: golden registers, CAM, constants, RLC, KIQ and rings, ring/IB tests, in the GC place before SDMA), and the display, VCN
  and JPEG blocks (I1 / I2).
- [ ] L3 `AmdNavi2xDevice` running the bring-up in `start()`: BAR 0 mapped (its size from the Resizable BAR control or the BAR
  sizing probe), BAR 2 mapped for the doorbells, the shader-array count from the discovery GC record, and `stop()` / `suspend()` /
  `resume()` through it. Waits for L2: the blocks of L1 alone enable the GART and the IH and nothing that uses them.

### K. Upper interfaces (17)

- [x] K1 `IGpuProbe` identification (A10).
- [ ] K2 INFO facts of 17. Done (AmdNavi2xInfoTest): `AmdNavi2xInfo` builds the chip part of `AmdInfoDeviceState` from the C4
  topology and the A facts (identity, external revision, family, APU, SE/SA, RB mask, per-SE/SA CU bitmaps that show a harvested SA,
  CU count, TCC count and disable mask, MALL size, 1024 VGPRs, wave size, 100 MHz counter, 8 contexts, tile steering 0), the GFX /
  SDMA / VCN / JPEG blocks of HW_IP_INFO (no JPEG on Navi 24), FW_VERSION of ME/PFP/MEC, and the VIDEO_CAPS lists of 13 in the UAPI
  form; checked against the 1.1 captures and through AmdgpuCore's `build_device_info`. Open: the `IAmdInfoDevice` object itself
  (memory heaps, rings, runtime PM, sensors) needs the device bring-up of K3.
- [ ] K3 Display and render interfaces once I1 and F1 exist.

## Never run on hardware

Everything. No Navi 2x board or Ryzen APU with RDNA 2 graphics has been used. The order and values of every write follow the document,
and the register models were written from the same document.

## Open gaps

- **The context-0 page-table base: physical or MC address.** Navi1x.md 9.3 step 1 says `CONTEXT0_PAGE_TABLE_BASE_ADDR` is the GART
  table's physical address with VALID; AmdgpuCore.md 9.6 says "its MC address with VALID set". The two differ by `fb_start` on a
  discrete chip (the MC address of VRAM offset 0 is `FB_BASE << 24`, its physical address `FB_OFFSET << 24`, 0 there). The code
  follows Navi1x.md (`AmdNavi2xGpuMemory::hub_config`: `FB_OFFSET << 24` + the table's VRAM offset). The scratch page
  (`SYSTEM_APERTURE_DEFAULT_ADDR`) is given the same way. A hardware run settles it; AmdgpuCore.md should then be corrected.
- **The size of the pre-OS frame buffer.** 9.1 gives the rule (`D1VGA_CONTROL.D1VGA_MODE_ENABLE`, else viewport height x pitch x 4 of
  the primary pipe), but neither register is in the KernelRegisters companion: they are DCN registers (DisplayCore, I1). Until I1,
  the caller of `AmdNavi2xGpuMemory::init` passes the size it knows (`reserved_low`); the device has none to pass yet.

- **The counts the harvest maps are built over.** Navi2x.md 7.5 says to decode `GB_ADDR_CONFIG` "as on GFX10" (shader engines =
  `1 << NUM_SHADER_ENGINES`, backends per SE = `1 << NUM_RB_PER_SE`), but the RX 6800 capture of 1.1 reads `GB_ADDR_CONFIG`
  `0x00000444` (both fields 0, so 1 SE with 1 RB) on a 4 SE x 4 RB chip whose RB mask is `0xFF0F`. The code therefore builds the SA,
  RB and WGP maps over the discovery table's GC record (`gc_num_se`, `gc_num_sa_per_se`, `gc_num_rb_per_se`, CUs per SA) and keeps the
  register decode as `gb_shader_engines` / `gb_rb_per_se`. A hardware read of the table and the register on one chip settles it.
- **`PCIE_CNTL2` light-sleep bit positions.** Navi2x.md 7.2.1 names `MST_MEM_LS_EN` and `REPLAY_MEM_LS_EN` without positions; bits 18
  and 19 are taken from AmdgpuCore.Registers.md (same register, segment 5 offset `0x42001C`).
- **Safe-mode golden entries.** The GFX10 rule writes `PA_SC_BINNER_EVENT_CNTL_3`, `PA_SC_ENHANCE`, `PA_SC_ENHANCE_1` and
  `SH_MEM_CONFIG` entries in RLC safe mode; no GFX10.3 table has one, so the path is tested with made-up entries only.
- **Section 19 items** (segment bases of GC 10.3.6/10.3.7, Mendocino VCN version, GC 10.3.7 RLC-busy bit, Van Gogh UTCL2 harvest
  location, CAM on the APUs, RB mask of a fused-off SA, power-brake disable) are hardware tests; the code follows the documented
  behaviour (bases and versions from the table; the CAM left alone on the APUs; no power-brake disable path).
- **`GCVM_L2_CNTL3` reset value.** 9.3 gives the bank-select and BigK fields but not the rest of the register; the code changes those
  fields by read-modify-write and keeps the other bits as the hardware left them.
- **MMHUB engine semaphore and ACK spacing.** The companion lists `ENG0_SEM`, `ENG0_REQ`, `ENG0_ACK` and `ENG1_REQ` only; the SEM and
  ACK registers of engine 17 are placed with the REQ spacing (2.1: 1 dword, 2.3: 8 dwords). A hardware read settles it.
- **MMHUB 2.1 has no FB-location rows** in the companion, so the MMHUB 2.1 path does not write `MMMC_VM_FB_LOCATION_BASE/TOP`;
  MMHUB 2.3 writes them on a VF as 9.3 says.
- **Mode-2 restore order.** 15.1 lists the saved registers; the restore writes globals, then per-VMID registers, then the FB location
  (`>> 24`), then the L1 TLB control last. This order is a reading of the document, not a hardware result.
- **SDMA kernel-ring size.** Navi2x.md 10.3 gives no size for the SDMA kernel ring; `AmdNavi2xSdmaBlock` uses the 1024-dword kernel
  ring size of 7.7 (a power of two `RB_SIZE` takes).
- **SMU ECC table.** The 9.7 decoder takes the table's 16 entries in instance-major, channel-minor order (a reading of the document).
- **HDP 5.2 deep sleep and shut down** are offered by `set_memory_power` but the chip flags of A8 carry only the light-sleep switch;
  the caller picks the mode.
- **AmdgpuCore's `AmdCoreVmHub`** is not used: its page-table pair and engine strides are fixed (2 and 1 dwords) and cannot express
  MMHUB 2.3. The unit has its own hub class with distances taken from the generated rows; a stride parameter in AmdCoreVmHub would let
  the two share code (integration note below).
- **NBIO 2.3 ASPM field positions.** The SMN addresses and bit positions of the ASPM registers (`PCIE_LC_CNTL`, `_CNTL2/3/6/7`,
  `DEVICE_CNTL2`, `PCIE_LTR_CAP`, `EP_PCIE_TX_LTR_CNTL`, `NBIF_MGCG_CTRL_LCLK`) are not in Navi2x.md; they come from Navi1x.md 15.5 and
  AmdgpuCore.Registers.md. A hardware read settles them.
- **Temperature in the probe.** `AmdNavi2xSmu::temperature_millicelsius()` reads the edge temperature from the metrics table, but the
  registered `IGpuProbe` instance does not run the SMU bring-up (it needs the driver-table memory in VRAM and the PSP of D1), so the
  probe still answers -1 (IGpuProbe's "unknown").
- **GFX clock-gating details read from the document's text:** the FGCG override bit of `RLC_CGTT_MGCG_OVERRIDE` is touched by MGCG only
  when the FGCG flag is set; `RLC_CGCG_CGLS_CTRL(_3D)` is changed field by field (threshold `0x36`, delay `0xF`, the enables) instead of a
  whole-register write; the SDMA clock overrides are bits 31:26 of `SDMA0_CLK_CTRL`. Hardware reads settle them.
- **Thermal range** of the bring-up comes from the caller (the power-play table's limits); the unit does not parse the pptable.
- **APU MALL and GFX power-up messages** of the bring-up are not documented for Van Gogh / Yellow Carp; only `PowerUpVcn` and `PowerUpJpeg`
  are sent (argument 0), where the back end has them.
- **PSP mode 1** is used only when the SMU does not offer the message (`NotSupported`); an SMU that refuses or fails is reported and
  the PSP is not tried, so one reset never runs twice.
- **Facts taken from the reference driver (the document leaves them open; checked on no hardware):** CE/PFP/ME go to the PSP as the
  whole payload, MEC1/MEC2 as the payload minus `jt_size` dwords with the jump tables as their own images; the RLC v2.1 to v2.4
  extension layouts (13, 4, 8 and 10 words: list sizes, offsets from the file start, IRAM/DRAM, RLCP/RLCV, tap delays); on Navi 21's VF
  (MP0 11.0.7) RLC G, the restore lists and SMC are left to the host and autoload follows MEC2; the DMCUB PSP image is `inst_const_bytes`
  from the payload start, not rounded to a page; GPA mode off sets bit 3 of CPC/CPG_PSP_DEBUG (Navi1x.md says "override"). Other VF
  MP0 versions are not described: the unit uses the bare-metal list for them.
- **DMCUB parser.** DisplayCore has its own DMCUB image parser; the unit's small `dmcub_psp_image` avoids pulling DisplayCore's sources
  into the PSP path. One shared parser would be better once DisplayCore is linked with the unit (I1).
- **Direct loading is not wired into an init path.** Every GFX10.3 chip uses the PSP; `AmdNavi2xDirectLoad` is there for the
  load-type option and bring-up and is tested only against the register model. Its order (GPA override after the SMU, RLC before CP)
  is the caller's.
- **Mode-2 sequence order.** 15.1 gives bus mastering off before the configuration save; the code follows that order (AmdgpuCore's mode 1
  saves first). A failed save gives bus mastering back and resets nothing.
- **SMU ECC table fetch.** The 9.7 decoder and the SMU message path both exist now, but the fetch between them (the `ECCINFO` table
  transferred into the driver table, then `decode_smu_table`) is not wired yet, so the decoder still has no caller in the unit.
- **SDMA 5.2 count widths.** The Packets companion gives `COPY_LINEAR` and `CONSTANT_FILL` counts as [21:0] (the SDMA 5.0 width), while
  Navi2x.md 10.3 gives the 5.2 limits (copy `0x3FFFFF00`, fill 1 GiB) that need 30 bits. The writer uses [29:0] for both, so the
  limits of 10.3 can be expressed. A hardware copy above 4 MiB settles it.
- **SDMA `PTEPDE` generate layout** is taken from Navi1x.md (the companion lists the header only); the count is taken as 19 bits.
- **SDMA kernel cache flush range.** `GCR_REQ` for the kernel flush is written with base and size 0 (the whole cache); the document
  gives the control word `0xC3A1` but no range.
- **Sub-window copies with the cache-policy extension** (linear and tiled `COPY_*_SUB_WIND`) are not written: the companion's dword
  positions of their CP fields overlap `SRC_ADDR_HI`. They are user-mode packets (H items); the kernel paths do not need them.
- **SDMA as a virtual function.** 10.3 says the VF variant differs, without listing which steps the host owns; the code skips the
  soft reset and the phase quanta, and halts and turns context switching off around each ring as the document's VF order says.
- **SDMA restart after a reset** resumes with read pointer = write pointer = the write pointer seen before the freeze, the reading of
  "restoring the saved pointers" that does not replay a half-done packet.
- **GFXOFF vote of the Van Gogh workaround** goes through `ISdmaPlatform::set_gfxoff_allowed`; the platform forwards it to
  `AmdNavi2xSmu::hold_gfxoff`/`release_gfxoff`: wired in pass 6 through `AmdNavi2xBringUp::sdma_platform()` (tested on the Navi 21
  bring-up with the PMFW model; the Van Gogh SMU back end in a full bring-up is not modelled, the block test covers the vote order).
- **Clock counter upper half.** Navi1x.md says the upper half has 24 valid bits on GFX10; 15.2 says the counter is 64 bits. The code
  keeps all 32 upper bits as read.
- **`CP_VMID_RESET` after a graphics queue reset** is left as written: the document does not say whether the driver clears it.
- **IH rings 1 and 2.** 14.1 says only ring 0 is used in hardware; the unit accepts rings 1 and 2 but no engine routes interrupts there.
- **CP facts taken from the reference driver** (the documents leave them open): ring 1 gets a bare `CLEAR_STATE` (no preamble) after
  ring 0's clear-state stream; the `SET_RESOURCES` queue mask has 4 queues per pipe on GC 10.3 (bit = MEC x 16 + pipe x 4 + queue);
  the KIQ takes the first queue of pipe 3 that no compute ring uses; teardown unmaps compute queues with action 1 (reset) and graphics
  queues with action 0 (preempt); the compute queues are mapped before the graphics queues, then the clear state is sent.
- **MQD defaults.** Navi1x.md 10.2 says to start from the registers' reset values; the code reads `CP_HQD_PQ_CONTROL`,
  `CP_HQD_PERSISTENT_STATE`, `CP_HQD_IB_CONTROL`, `CP_HQD_PQ_DOORBELL_CONTROL`, `CP_GFX_HQD_CNTL`, `CP_GFX_MQD_CONTROL`, `CP_GFX_HQD_QUANTUM`
  and `CP_RB_DOORBELL_CONTROL` under the queue's selection before writing the MQD.
- **No doorbell range for MQD graphics rings.** The document gives `CP_RB_DOORBELL_RANGE_LOWER/UPPER` only for the legacy path; the
  MQD path writes none.
- **Graphics ring size.** A 1024-word graphics ring cannot hold the clear-state stream (about 950 words) with the 256-word padding;
  the tests use 2048-word graphics rings and `start` pads to the ring end first when the stream would wrap.
- **Write-pointer poll address** is written masked `& ~3` (dword aligned); Navi2x.Packets.md 3.1 names the field [31:3]. With an
  8-byte write-back slot both agree.
- **Clear-state submission on ring 0** builds the stream in place in the ring (pads to the end first when it would wrap).
- **RLC_PG_DELAY_3.** The KernelRegisters companion gives `CGCG_ACTIVE_BEFORE_CGPG` [7:0], Navi2x.md 15.4 says the APU RLC reads 16
  bits; the code writes the whole register as `0x4E20`.
- **H8, display and video (I), the S3/S0ix orchestration (J5 rest), the `IAmdInfoDevice` object and the upper interfaces (K2 rest, K3), the later bring-up blocks (L2, L3) and the device wiring** (SMU
  ECC fetch, probe temperature, direct loading in an init path, the SDMA GFXOFF vote) need the device to run the whole bring-up; they
  remain open (not reached).
- **Bring-up platform steps with nothing of their own on GFX10.3** (L1): `allocate_firmware_buffer` (the PSP block stages its own
  buffer in `AmdNavi2xPsp::init`), `finish_init` (no XGMI; RAS data, schedulers and SDMA copy functions belong to later blocks) and
  `restore_partition_mode` (no compute partitions before GC 9.4.3) return success without writing anything; `load_smu_firmware` is
  never called while the PSP block is absent and refuses if it were. COMMON has no clock gating: 15.3 lists no BIF MGCG/LS for any
  GFX10.3 chip. The IB pools are allocated as AmdgpuCore.md 7.3 step 2 says but have no user until the GC and SDMA blocks join (L2).
- **GART after S3.** The GART table lives in VRAM; a resume other than S0ix writes every entry back from the record of live GTT
  buffers. Contents of VRAM buffers are not saved across a suspend (their owners re-create them: the PSP and SMU reload, the rings
  restart); evicting user VRAM to system memory is part of J5's orchestration.
- **INFO fields the document does not give:** `cu_ao_mask` / `cu_ao_bitmap` (which CUs are always on), `ce_ram_size`, the GS table
  and primitive-buffer depths, `max_gs_waves_per_vgt`, `gc_double_offchip_lds_buf`, and the TCP, SQC, GL1 and GL2 cache sizes (the
  discovery GC record AmdgpuCore decodes has no such fields, and 17 does not list them) are not set by `info_device_state`; they stay
  as the caller filled them (0). The CU bitmap index is [SE][SA] (GFX10.3 has at most 4 SEs x 2 SAs, so no SE folds).
- **Registers 11.x names that the Registers companion does not list:** `GE_VRS_RATE` is defined from 11.11 (uconfig `0x3098C`, RATE_X
  [1:0], RATE_Y [5:4]); `COMPUTE_STATIC_THREAD_MGMT_SE0..3` are not written by the preamble (no offset in the companion);
  `GCR_GENERAL_CNTL` is only named (`kGcrGeneralCntlMmio` = `0x09F80`), nothing writes it.
- **`SET_PREDICATION` and `DISPATCH_TASKMESH`** have no documented packet layout (11.7 gives only the 32-bit predication and
  zero-count gates of A7); no emitter exists for them.
- **ACQUIRE_MEM engine select.** The document gives the 7-dword body but not the position of the engine-select bit; it is written as
  bit 31 of the first payload dword. Navi1x.md's kernel flush form gives `COHER_SIZE_HI` as `0xFFFFFF`, 11.10 as `0xFF`; the field is
  [7:0], so `0xFF` is written.
- **RB+ reads-destination rule.** The factors that make a blend read the destination are taken as DST_ALPHA, 1-DST_ALPHA, DST_COLOR and
  1-DST_COLOR (so SRC_ALPHA_SATURATE's own rule is reachable); holes get no opt-disable bits and unused slots are blend-disabled.
- **`DB_RMI_L2_CACHE_CONTROL` ZPCPSD policy** is left 0 (LRU): 11.5 does not name it among the stream/NOA surfaces.
- **Readings of 11.1-11.3 (no hardware check):** the minimum good CUs per SA is taken over the active SAs only; the off-chip work-group
  count uses that minimum and all SEs; the NGG/legacy `VGT_FLUSH` is Navi 21 only; NGG padding comes from the caller's scratch LDS;
  late allocation's CU_EN goes to `SPI_SHADER_PGM_RSRC3_GS`.
- **Ray-tracing node layouts.** Box and triangle node dword positions are written as 11.10 gives them; no shader has traversed them.
- **GcnShaderIsa in the ray-tracing test only.** The unit uses GcnShaderIsa's operand and instruction types (headers only, no link
  dependency), so it does not list it under `needs`; AmdNavi2xRayTracingTest links the assembler (and the GCN/RDNA3 compiler sources
  its shader back end refers to) explicitly to check the encoding.
- **loongarch64 compile notes.** The loongarch64 compiler prints "triple-implied ABI conflicts with provided target-abi 'lp64s'"
  for every compile; it comes from the kernel's flags for that architecture, not from the unit's code (other units show the same).

## Integration requests

The unit builds and passes `scripts/driver-unit-check.sh` without any of these applied.

### R1: call `register_amd_navi2x` from the driver host
- File: the driver host's GPU registration list (where the other GPU units' `register:` functions are called; the manifest's
  `register:` line names it).
- Change: call `hardware::amd_navi2x::register_amd_navi2x(registry)` with the other GPU units, and link the unit's sources together
  with its `needs` units `AmdgpuCore` and `FirmwarePspSmu` wherever AmdNavi2x is linked.
- Why: the unit registers its PCI patterns (display class, priority 1) only through that call.
- Without it: no Navi 2x device is bound in the kernel image; every host test of the unit still runs (AmdNavi2xDeviceTest covers
  the registration and the probe).

### R2: define `amd_fw::kMode1WaitUs` once in FirmwarePspSmu
- File: src/Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwPsp.hpp (line 225) and AmdFwSmuPower.hpp (line 43).
- Change: keep one definition of `inline constexpr uint64_t kMode1WaitUs = 500'000;` (for example in AmdFwSmuPower.hpp) and have
  AmdFwPsp.hpp include it, or rename one of them (`kPspMode1WaitUs`).
- Why: both headers define the same name in `amd_fw`, so no translation unit can include the PSP and the SMU headers together.
- Without it: the unit works around it with small interfaces, so that no file includes both: `AmdNavi2xPspReset.hpp` (the reset path
  does not include AmdFwPsp.hpp) and `AmdNavi2xFirmwareBlock.hpp` (the bring-up, which holds the SMU, reaches the PSP block in
  `AmdNavi2xPspBlock.cpp` only through it; the bring-up test builds its PSP half in `tests/AmdNavi2xBringUpPspSide.cpp`).
  AmdNavi2xChipResetTest and AmdNavi2xBringUpTest cover both. With R2 applied the PSP block could become a nested block like the SMU's.

### R3: GFX10.3 location of `IH_CHICKEN` in AmdgpuCore's OSSSYS 5 layout
- File: src/Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRegisterTables.hpp (`reg::kIhOsssys5`).
- Change: add a variant layout (for example `kIhOsssys52`) identical to `kIhOsssys5` except `chicken` = `{0, 0x018D}` (MMIO
  `0x048B4`, OSSSYS 5.0.3 / 5.2.0 / 5.2.1), and absent on the other OSSSYS 5.2 versions.
- Why: `kIhOsssys5` has `IH_CHICKEN` at `0x018C` (`0x048B0`, the GFX10.1 location).
- Without it: the unit copies the layout and moves the register (`AmdNavi2xIrq.cpp`); AmdNavi2xIrqTest covers it.

### R4: queues per pipe as a parameter of AmdgpuCore's `kiq_queue_bit`
- File: src/Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCorePm4.hpp (`kiq_queue_bit`, line 111).
- Change: `constexpr uint32_t kiq_queue_bit(uint32_t mec, uint32_t pipe, uint32_t queue, uint32_t queues_per_pipe = 8)` returning
  `mec * 4 * queues_per_pipe + pipe * queues_per_pipe + queue`.
- Why: GC 10.3 has 4 queues per pipe (Navi2x.md 7.7); the fixed 8 gives a wrong `SET_RESOURCES` queue mask.
- Without it: the unit builds its own mask (`compute_queue_mask_bit`); AmdNavi2xCpTest covers it.

### R5 (optional): per-hub strides in AmdgpuCore's `AmdCoreVmHub`
- File: src/Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreVmHub.hpp.
- Change: a context-pair distance and an engine distance in the hub description instead of the fixed 2 and 1 dwords.
- Why: MMHUB 2.3 repeats its per-context and per-engine registers every 8 dwords.
- Without it: the unit keeps its own hub class (`AmdNavi2xHub`); AmdNavi2xMemoryTest covers it.

### R6 (optional): SDMA 5.2 layouts in AmdgpuCore's `AmdCoreSdmaWriter`
- File: src/Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreSdma.hpp (`AmdCoreSdmaWriter`).
- Change: a 5.2 variant with the 30-bit copy/fill counts and the cache-policy (CPV/CP) fields of Navi2x.md 10.3.
- Why: only the SDMA 5.0 layouts exist there.
- Without it: the unit has its own writer (`AmdNavi2xSdmaWriter`); AmdNavi2xSdmaTest covers it.

### R7 (question for AmdgpuCore): `WR_CONFIRM` in `AmdCoreKiq::write_register`
- File: src/Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreKiq.cpp.
- Change: none yet; Navi1x.md describes the KIQ register write with bit 16 only, AmdCoreKiq also sets `WR_CONFIRM` with one-address
  mode. A hardware run settles which is right.
- Why / without it: the unit uses AmdCoreKiq unchanged; AmdNavi2xCpTest covers the unit's side.

Test models used unchanged from other units: FirmwarePspSmu's `tests/FakeAmdFwGpu.hpp`, `tests/FakeAmdFwSmu.hpp`,
`tests/FakeAmdFwPsp.hpp`; AmdgpuCore's `tests/FakeAmdCorePci.hpp`, `tests/FakeAmdCoreDevice.hpp`, `tests/FakeAmdCoreDiscovery.hpp`.
A change of their interface needs a matching change in `tests/FakeAmdNavi2xGpu.hpp` and `tests/FakeAmdNavi2xSmu.hpp`.

## Last check

`scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/AMD/Navi2x --clean` (2026-12-29, wave 2 review after pass 6):

```
compile x86_64: ok (40 sources, 0 warnings)
compile aarch64: ok (40 sources, 0 warnings)
compile riscv64: ok (40 sources, 0 warnings)
compile loongarch64: ok (40 sources, 80 warnings)   (toolchain ABI notes only, see open gaps)
test AmdNavi2xChipTest: passed
test AmdNavi2xGfxTest: passed
test AmdNavi2xClearStateTest: passed
test AmdNavi2xNbio72Test: passed
test AmdNavi2xIdentifyTest: passed
test AmdNavi2xDeviceTest: passed
test AmdNavi2xMemoryTest: passed
test AmdNavi2xUmcTest: passed
test AmdNavi2xNbio23Test: passed
test AmdNavi2xSdmaTest: passed
test AmdNavi2xResetTest: passed
test AmdNavi2xIrqTest: passed
test AmdNavi2xCpTest: passed
test AmdNavi2xClockGatingTest: passed
test AmdNavi2xSmuTest: passed
test AmdNavi2xChipResetTest: passed
test AmdNavi2xPspTest: passed
test AmdNavi2xDirectLoadTest: passed
test AmdNavi2xRenderStateTest: passed
test AmdNavi2xCommandTest: passed
test AmdNavi2xRayTracingTest: passed
test AmdNavi2xInfoTest: passed
test AmdNavi2xGpuMemoryTest: passed
test AmdNavi2xBringUpTest: passed
test AmdNavi2xSdmaBlockTest: passed
driver-unit-check: AmdNavi2x passed
```

TSan (contract 7): AmdNavi2xGfxTest, AmdNavi2xMemoryTest, AmdNavi2xCpTest (before wave 2) and AmdNavi2xSmuTest and AmdNavi2xSdmaTest (again in the wave 2 review, after the SMU GFXOFF holds and the SDMA start fix) were built with the manifest's sources and `-fsanitize=thread` in place of `address,undefined` (output in `build/hosttmp/AmdNavi2x-tsan/`): all pass with no ThreadSanitizer report. The other tests start no threads.

## How to check

```
python3 -I src/Hardware/GraphicsProcessingUnit/AMD/Navi2x/generate_tables.py   # after a change of a companion
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/AMD/Navi2x
```
