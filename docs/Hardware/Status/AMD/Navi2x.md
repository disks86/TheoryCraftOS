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
Wave 2c, pass 1 added the graphics-core block (`AmdNavi2xGcBlock`, L2): the clear-state and cleaner-shader buffers in VRAM, the KIQ,
two graphics and up to eight compute rings with their MQD, backup and EOP pages in GTT, 7.3 steps 1 to 10 in order (golden, cleaner
shader by the firmware gate, CAM, constants, the RLC's PSP bring-up over the clear-state buffer, the CP with KIQ, SET_RESOURCES,
MAP_QUEUES, clear state and ring tests, the binner workaround, the power brake, the fault interrupts), the IB test of every graphics and
compute ring, the end-of-pipe interrupts, GFX clock and power gating, S3 and the S0ix rules of 15.7, the Van Gogh shutdown order. The
bring-up places it after the SMU and before SDMA (`BringUpConfig::gc`) and attaches its write-back page; AmdNavi2xBringUpTest runs it on
Navi 21 with the PSP, the PMFW model and the model command processor reading through the bring-up's real GART entries.
Wave 2, second round, pass 2 wired the SMU's ECC table into the 9.7 decoder (`AmdNavi2xSmu::read_ecc_info` moves `ECCINFO` into
the driver table, `query_ecc` decodes it and falls back to the UMC registers only on a `NotSupported` answer), added the power-play
table of the discrete chips (`AmdNavi2xPowerPlay`: the source rule of FirmwarePspSmu 7.3 step 6 / 8.8, the smu_11_0_7 container, the
PPTable with its board section overlaid from smc_dpm_info 4.9, the SMU start inputs; layouts generated from the companions) and the
video BIOS (`AmdNavi2xVbios`: the VRAM copy, the PCI expansion ROM and the SMUIO ROM port in the amdgpu order, firmware_info 3.3).
These are the inputs `AmdNavi2xDevice::start()` needs to run the bring-up (L3), which is still open.
Wave 2, second round, pass 3 wired the device to the engines (L3, implemented; end-to-end success not yet shown by a test):
`AmdNavi2xDevice::start()` is now `identify()` (the old probe), the windows (`AmdNavi2xPciBars`: BAR 0 sized from the Resizable BAR
control or the PCI sizing probe and mapped up to the VRAM size, or an APU's carve-out mapped uncached; BAR 2 for the doorbells) and
`AmdNavi2xEngines`: PCI enable, the firmware segment bases, the video BIOS and its post (ASIC_Init 2.1 after the PSP bootloader, discrete
chips that are not posted), the SMU, the reset before init (mode 1 through the SMU, then the post again), the power-play table from the
SMU file and the VBIOS, the PSP (built in its own file by `make_navi2x_psp`, R2, with the TA hooks for RAP and secure display), the GC
and SDMA blocks with the CP/SDMA firmware versions the PSP read, and `AmdNavi2xBringUp` through late init. Every refusal names the
step or the missing file in `status()`, gives everything back and restores the PCI command register (AmdNavi2xEnginesTest).
Wave 2, second round, pass 5 put the VCN / JPEG block into the device: `AmdNavi2xEngines` builds `AmdNavi2xVcnBlock` when the
identification leaves a VCN instance (cg/pg flags of 15.3, the Steam Deck rule of 13 over `EnginesConfig::system_firmware_version`,
GB_ADDR_CONFIG read from the BAR at every engine start because the GC block's golden registers may rewrite it), passes it to the
bring-up with the bus window, and names the block's refusing step in `status()`. AmdNavi2xEnginesTest now acknowledges hub flushes
and gives the whole Navi 21 firmware set, so a device start runs every software init (VCN included) and stops at the PSP's firmware
step; with heap DMA memory it stops at the VCN's bus-window check.
Wave 2, third round, pass 3 put the display into the bring-up and the device: `AmdNavi2xDisplayBlock` (an `amd_core::IAmdBlock` of
group `kDisplay` in the slot between the SMU and the graphics core, `BringUpConfig::display`) takes the PSP block's DMCUB file and
sOS version (`IAmdNavi2xPspBlock::dmcub_file()` / `psp_version()`, through the bring-up's `display_platform()`), allocates the DMCUB
buffer and the watermark table in VRAM, starts `AmdNavi2xDisplayEngine` in phase 2 after the PMFW is up, is suspended first and resumed
last by the sequencer (15.7 step 2, for S3 and S0ix alike), and stops and frees in the teardown. `AmdNavi2xEngines` builds it on DCN
3.0.0 (Navi 21 / 22) from the VBIOS's dce_info clocks and displayobjectinfo paths with the AtomBios interpreter ASIC_Init uses; the
APUs and DCN 3.0.2 / 3.0.3 (R13) start without it. The engine flushes the HDP between filling the watermark table and the PMFW's
transfer (`IDisplayWriteFlush`).

Wave 2, fourth round, pass 4 ran a whole Navi 21 bring-up with the VCN / JPEG block on the PSP and PMFW models (L2 complete) and fixed
the bug it found: the VCN ring tests now run inside the power manager's use, so with DPG each encode ring test is preceded by the pause
that programs the rings (before, the second resume refused the encode ring as full). The open-gaps row on direct loading now gives its
cause (no GFX10.3 chip loads without the PSP), and I2 records a teardown hazard found on the way (an engine whose stop fails keeps
running while its memory is given back).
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
| 9.7: UMC 8.7 ECC (Navi 21) | `AmdNavi2xUmc.hpp/.cpp` | AmdNavi2xUmcTest | complete (register path and SMU-table decoder) |
| 9.7, FirmwarePspSmu 6.8: the SMU ECC table (`ECCINFO` into the driver table) and the query with its register fallback | `AmdNavi2xSmu.cpp` (`read_ecc_info`), `AmdNavi2xEcc.hpp/.cpp` | AmdNavi2xEccTest | complete against FirmwarePspSmu's PMFW model (every status bit flipped) |
| FirmwarePspSmu 7.3 step 6, 8.8, 15.7; TablesSmu9to12 companion; AtomBios smc_dpm_info 4.9: power-play table (source rule, container, PPTable, board overlay, SMU start inputs) | `AmdNavi2xPowerPlay.hpp/.cpp`, `AmdNavi2xPowerPlayLayouts.hpp` (generated by `generate_tables.py`) | AmdNavi2xPowerPlayTest | complete (truncation at every length, bit flips; the SMU starts on the result); container offsets from the reference (open gap) |
| 15.6; AtomBios.md 5.2, 7.1, 7.2: video BIOS (VRAM copy, expansion ROM, SMUIO ROM port, amdgpu order, firmware_info) | `AmdNavi2xVbios.hpp/.cpp` | AmdNavi2xVbiosTest | complete for the sources a driver reaches; ATRM, VFCT and the platform ROM need R8 |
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
| 11.7: draw, indirect and multi-draw, dispatch, `SET_UCONFIG_REG_INDEX`, event indices, `VGT_DRAW_PAYLOAD_CNTL`; 10.1 / 16: the draw-time workarounds (SQ_NON_EVENT after a primitive-restart change, instance packing off for adjacency draws under a query, VGT_FLUSH on a legacy-GS cut-mode change, CMASK images padded to whole fragments on CP microcode < 28) | `AmdNavi2xDraw.hpp/.cpp` | AmdNavi2xCommandTest | complete except `SET_PREDICATION` / `DISPATCH_TASKMESH` (open gap) |
| 11.8: GCR words, barrier sequence (end-of-pipe event, RELEASE_MEM, WAIT_REG_MEM, partial flushes, ACQUIRE_MEM / PFP_SYNC_ME), non-power-of-two TCC rules, metadata pipe alignment | `AmdNavi2xBarrier.hpp/.cpp` | AmdNavi2xCommandTest | complete |
| 11.9: SQTT start / stop per SE, RB-harvest idle-wait workaround, info record by COPY_DATA, `CP_PERFMON_CNTL` | `AmdNavi2xThreadTrace.hpp/.cpp` | AmdNavi2xCommandTest | complete |
| 11.10: BVH descriptor, node pointers, node layouts, results, `IMAGE_BVH(64)_INTERSECT_RAY` operands | `AmdNavi2xRayTracing.hpp/.cpp` | AmdNavi2xRayTracingTest (encoded by the GcnShaderIsa assembler) | complete |
| 11.11: VRS rates, combiners, `GE_VRS_RATE`, `PA_CL_VRS_CNTL`, `DB_VRS_OVERRIDE_CNTL`, exports, HTILE encoding, driver HTILE, per-chip workarounds | `AmdNavi2xVrs.hpp/.cpp` | AmdNavi2xRayTracingTest | complete |
| 17: INFO facts (device state, IP blocks, CP firmware, video caps) | `AmdNavi2xInfo.hpp/.cpp` | AmdNavi2xInfoTest | complete for the facts; the `IAmdInfoDevice` object open (K3) |
| 17, AmdgpuCore.md 17.1: the render node's `IAmdInfoDevice` (attach / detach with the answers in progress drained, READ_MMR_REG allow list of Navi1x.md 11.11 at the discovered bases with the GFXOFF hold, FW_VERSION table, GDS, sensors over the Sienna Cichlid metrics and the SVI register, pstate clocks, VIDEO_CAPS), the facts builder, and the engines' live half (`InfoHost`: clock counter, ready rings, memory, VRAM-lost count, register reads, GFXOFF holds, metrics copy) | `AmdNavi2xInfoDevice.hpp/.cpp`; `AmdNavi2xEngines.cpp` (`attach_info`, `InfoHost`), `AmdNavi2xSmu.cpp` (`copy_metrics`), `AmdNavi2xDevice.hpp` (`info_device()`) | AmdNavi2xInfoDeviceTest (threads, through AmdgpuCore's `amd_info_ioctl`), AmdNavi2xSmuTest | complete for the discrete chips; APU sensors and the PCIe masks open (gaps); the engines' half runs only after a whole start (L3) |
| 9.1, 9.2, 9.5 (device side): MC location and windows, GART table in VRAM, scratch and dummy pages, VRAM and GTT buffers (`IFwMemory`), GART TLB flush over both hubs, GART restore after lost VRAM, shut-down | `AmdNavi2xGpuMemory.hpp/.cpp` | AmdNavi2xGpuMemoryTest (threads) | complete; used by `AmdNavi2xBringUp` |
| 9.1 (pre-OS frame buffer), AmdgpuCore.md 9.2 step 4, DisplayCore.md 4: D1VGA_CONTROL, HUBP0 viewport height, HUBPREQ0 pitch at the discovered display bases | `AmdNavi2xPreOsFramebuffer.hpp/.cpp`, generated `AmdNavi2xDisplayRegisters.hpp` | AmdNavi2xGpuMemoryTest, AmdNavi2xIdentifyTest | complete; measured by `AmdNavi2xEngines` before the bring-up |
| 7.1 step 4, 7.2, 7.2.1, 9.1, 9.3, 14.1, 14.2, 15.3 (blocks COMMON, GMC, IH): bring-up through `amd_core::AmdCoreBringUp`, write-back page, IB pools, self-ring, gating, reset magic, suspend / resume, teardown | `AmdNavi2xBringUp.hpp/.cpp` | AmdNavi2xBringUpTest | complete for these three blocks; run by the device through `AmdNavi2xEngines` (L3) |
| 7.1 step 4, 8, 15.7, 18 item 5 (blocks PSP and SMU): PSP block (`IAmdNavi2xPspBlock`, kept apart from the SMU's headers, R2), SMU block nested in the bring-up, firmware step, S3 / S0ix, failure rollback | `AmdNavi2xFirmwareBlock.hpp`, `AmdNavi2xPspBlock.hpp/.cpp`, `AmdNavi2xBringUp.hpp/.cpp` | AmdNavi2xBringUpTest (with `tests/AmdNavi2xBringUpPspSide.cpp`) | complete for these two blocks against FirmwarePspSmu's PSP and PMFW models |
| 7.1 step 4, 7.3-7.10, 10.1, 10.2, 14.4, 15.4, 15.7, 18 items 6 and 8 (block GC): buffers, the 7.3 order, CP start with ring tests, IB tests, EOP interrupts, gating, S3, S0ix, Van Gogh stop, failure rollback | `AmdNavi2xGcBlock.hpp/.cpp`, `AmdNavi2xBringUp.hpp/.cpp` | AmdNavi2xGcBlockTest, AmdNavi2xBringUpTest | complete against the CP model (`tests/FakeAmdNavi2xCp.hpp`, with `power_cycle()` for S3 and a GART translation in the bring-up test) and FirmwarePspSmu's PSP and PMFW models |
| 13, 18 items 9-10, 15.3, 15.7; VideoCodecs.md 7.1, 7.8, 9.2, 15.2-15.5, 18 items 3-9 and 12 (block VCN / JPEG): VCN 3.0 / 3.1 per instance (static or DPG start, indirect SRAM through the PSP or the LMA window, the Steam Deck quirk), JPEG 3.0 on instance 0, decode / encode / JPEG rings in DMA memory behind the bus window, ring and IB tests, SMU power messages, idle power-down and DPG pause (VideoCodecs' power manager), S3 / S0ix with the VCPU buffer saved, interrupt routing, failure rollback | `AmdNavi2xVcn.hpp/.cpp`; `AmdNavi2xSmu.cpp` (`set_vcn_power`, `set_jpeg_power`), `AmdNavi2xGpuMemory.cpp` (`place_bus_window`), `AmdNavi2xPspBlock.cpp` (VCN image, TMR address, SRAM load), `AmdNavi2xBringUp.cpp` (slot 8, `vcn_platform()`) | AmdNavi2xVcnBlockTest (threads), AmdNavi2xSmuTest, AmdNavi2xGpuMemoryTest, AmdNavi2xBringUpTest | complete against the VCN 3.0 model (`tests/FakeAmdNavi2xVcn.hpp`); built by the engines and run in the device's bring-up (AmdNavi2xEnginesTest); the codec device is not attached (I2) |
| 12, DisplayCore.md 7.2 steps 2, 3, 5, 12.1, 12.5, 12.15, 12.16, 15.1 (VBIOS side of the display): command tables over the AtomBios interpreter, display clocks, board links and HPD pins | `AmdNavi2xDisplayVbios.hpp/.cpp` | AmdNavi2xDisplayVbiosTest | complete against AtomBios's image builder |
| 12, DisplayCore.md 7.2, 8.1, 12.15, 14, 15.1, 15.6 (display engine, DCN 3.0.x discrete): identity, DMCUB start, 7.2 hooks (DENTIST read-back, watermark ranges through DALSMC with the HDP flush), HPD pins, interrupts, vblank, suspend / resume | `AmdNavi2xDisplayEngine.hpp/.cpp` | AmdNavi2xDisplayEngineTest (threads; ThreadSanitizer clean) | complete for DCN 3.0.0; DCN 3.0.2 / 3.0.3 wait for R13; no mode set yet (I1) |
| 7.1 step 4, 12, 15.7, 18 item 10 (block display): DMCUB file and PSP version from the PSP block, DMCUB buffer and watermark table in VRAM, start after the SMU, display-first suspend and display-last resume (S3 and S0ix), teardown, failure rollback | `AmdNavi2xDisplayBlock.hpp/.cpp`; `AmdNavi2xBringUp.cpp` (slot 5, `display_platform()`), `AmdNavi2xPspBlock.cpp` / `AmdNavi2xPspOwner.cpp` (`dmcub_file`, `psp_version`), `AmdNavi2xEngines.cpp` (`build_display`) | AmdNavi2xDisplayBlockTest (threads; ThreadSanitizer clean), AmdNavi2xBringUpTest, AmdNavi2xEnginesTest | complete against DisplayCore's DMCUB and DALSMC models and FirmwarePspSmu's PSP and PMFW models |
| registration, `IGpuProbe` | `AmdNavi2xRegistration.cpp`, `AmdNavi2xDevice.hpp/.cpp` | AmdNavi2xDeviceTest, AmdNavi2xEnginesTest | identification, windows and the engines in `start()`; temperature from the SMU while running |
| 4, 7.1, 15.1, AtomBios 7.6 (device start): BAR sizing probe and Resizable BAR size; VBIOS, post, SMU, reset before init, power-play, PSP owner with TA hooks, GC/SDMA/VCN blocks with the bus window, the bring-up; stop / suspend / resume / temperature | `AmdNavi2xPciBars.hpp/.cpp`, `AmdNavi2xEngines.hpp/.cpp`, `AmdNavi2xPspOwner.cpp`; `tests/AmdNavi2xEnginesFiles.cpp` (the firmware set, in its own file for R2) | AmdNavi2xEnginesTest | each step and refusal through every software init to the PSP's firmware step; a whole successful start not yet modelled (L3) |
| test models | `tests/FakeAmdNavi2xNbio.hpp` (RSMU port pair and SMN pair with access logs); `tests/FakeAmdNavi2xUmc.hpp` (UMC 8.7 ECC registers of 8 x 2 channels behind the SMN pair); `tests/FakeAmdNavi2xGpu.hpp` (AmdgpuCore's `FakeAmdCoreDevice` and `DiscoveryBuilder` with the 1.3 versions and 4.2 bases, a PCI bus, a register-space source, a failing allocator); `tests/FakeAmdNavi2xCp.hpp` (command processor model: KIQ started from the HQD registers, legacy rings, PM4 interpreter of the kernel packets, `MAP_QUEUES` from the MQD, per-queue hangs, dropped writes and fences); `tests/FakeAmdNavi2xSmu.hpp` (an `AmdNavi2xSmu` on FirmwarePspSmu's `FakeAmdFwGpu`/`FakeAmdFwSmu`, unchanged, and `SmuPrimed`, the answers of a PMFW that comes up); `tests/FakeAmdNavi2xPspFiles.hpp` (made-up firmware files of a chip row, the PSP hooks); `tests/FakeAmdNavi2xPspSide.hpp` with `tests/AmdNavi2xBringUpPspSide.cpp` (a Navi 21 PSP block on `FakeAmdFwPsp`, in its own file because of R2); `tests/FakeAmdNavi2xDisplay.hpp` (the DCN 3.0 board: DisplayCore's register answers, DMCUB and DALSMC models, a recording VBIOS, a DMCUB file and two links); `tests/FakeAmdNavi2xVcn.hpp` (VCN 3.0 instances over the BAR: VCPU boot, LMI, PGFSM fields, DPG pause acknowledge; a ring front end behind every ring; VRAM behind `IFwMemory`; an `IVcnPlatform` recording the SMU and PSP calls) | - | - |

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
  the PSP (D1). The probe's `temperature_millicelsius()` asks the SMU through `AmdNavi2xEngines` while the engines run (-1 otherwise).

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
  single-bit flip. The table is fetched through the SMU of D2 (`AmdNavi2xSmu::read_ecc_info`, `query_ecc`; AmdNavi2xEccTest).
- [x] E10 The kernel's GPU memory (9.1, 9.2, Navi1x.md 9.3 step 1, AmdgpuCore.md 9.2), the first piece of the device bring-up:
  `GCMC_VM_FB_LOCATION_BASE` / `_TOP` / `GCMC_VM_FB_OFFSET` read (all-ones, a window smaller than VRAM, top below base refused), the MC
  windows through AmdgpuCore's placement with the chip's GART size (512 MiB discrete, 1 GiB APU, plus the SMU buffer), the pre-OS frame
  buffer kept at the bottom and the discovery table's 64 KiB at the top, the GART table and the VRAM scratch page zeroed in CPU-visible
  VRAM, the system dummy page, the `HubConfig` with the physical PDE, VRAM and GTT buffers for the PSP/SMU (`IFwMemory`) with the
  9.2 GART entries, HDP flush after every BAR 0 write and the VMID 0 TLB flush of both hubs (MMHUB, then GFXHUB) after every GART
  change, nothing left bound when a flush is not acknowledged; every failure path and four threads (AmdNavi2xGpuMemoryTest).
  `AmdNavi2xBringUp` (L1) calls it, and the device reaches it through `AmdNavi2xEngines` (L3). Wave 2d pass 1: the pre-OS frame
  buffer's size is measured (9.1, `AmdNavi2xPreOsFramebuffer`): `D1VGA_CONTROL.D1VGA_MODE_ENABLE` gives the 9 MiB VGA allocation, else
  HUBP0's viewport height x HUBPREQ0's pitch x 4, at the display IP's segment bases from the discovery table (kept in
  `Navi2xIdentity::dcn_bases`), the DCN 3.0 / 3.1 places generated from DisplayCore's companions (`AmdNavi2xDisplayRegisters.hpp`,
  every diff section checked by the script); AmdgpuCore's `stolen_vram` then applies 9.2 step 4 (nothing on a VF or a headless part,
  nothing when less than 8 MiB would be left, the part beyond 9 MiB kept right after it). The engines measure it after the post and the
  reset and before the bring-up (`EnginesStep::kPreOsFb` when the registers read all ones); the fixed 32 MiB reserve is gone. Tested
  (AmdNavi2xGpuMemoryTest): the VGA case without reading the pipe, a 3840 x 2160 surface with the registers' other fields set, a small
  surface, nothing scanned out, the field maximum against the 8 MiB rule, VF and headless with no reads, a short base list and dead
  registers.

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
  multi-draw and dispatch packets with `SET_UCONFIG_REG_INDEX` gated on ME feature 26, and the draw-time rules of 16 (SQ_NON_EVENT,
  `DISABLE_INSTANCE_PACKING`, the legacy-GS cut-mode VGT_FLUSH, CMASK image padding; review pass) (AmdNavi2xCommandTest). Wave 2d pass 1: `SET_PREDICATION`
  (clear, Z-pass, primitive count, 64-bit and 32-bit boolean with the ME feature 32 gate, draw-if-visible, no-wait, continue; 16-byte
  aligned 48-bit address; bad ops, addresses and continue-on-clear refused) and `DISPATCH_TASKMESH_GFX` / `_DIRECT_ACE` /
  `_INDIRECT_MULTI_ACE` (the indirect form with the zero-count gate of 11.7: an indirect count refused and a zero count skipped below
  MEC 100, or 18 on Raphael / Mendocino; SH register offsets, stride and addresses checked), word by word (AmdNavi2xCommandTest). The
  layouts are GFX11's (open gaps).
- [x] H4 GCR words at their ACQUIRE_MEM and RELEASE_MEM places, the barrier sequence, the non-power-of-two TCC table, metadata pipe
  alignment (AmdNavi2xCommandTest).
- [x] H5 SQTT start and stop per SE with an active CU, the idle wait on Navi 23/24/Rembrandt and harvested Van Gogh, the info record,
  `CP_PERFMON_CNTL` never stopping SQ counters (AmdNavi2xCommandTest).
- [x] H6 BVH descriptor, node pointers with sign extension, node layouts and results, the intersect instructions' operands, encoded by
  GcnShaderIsa's assembler for GFX10.3 (and refused on GFX10.1) (AmdNavi2xRayTracingTest).
- [x] H7 VRS rates, combiners, registers, encodings, driver HTILE and the per-chip workarounds (AmdNavi2xRayTracingTest).
- [ ] H8 The `graphics_device` path through GcnShaderIsa (needs the device to run the full bring-up and submission; not reached).

### I. Display and video (12, 13)

- [ ] I1 DCN 3.0 / 3.1 through DisplayCore with the DMCUB image of A7 and the pipe count of A8. Done (wave 2d pass 2;
  AmdNavi2xDisplayVbiosTest, AmdNavi2xDisplayEngineTest, threads): the manifest needs DisplayCore. `AmdNavi2xDisplayVbios`, DisplayCore's
  `IAmdDisplayVbios` over the AtomBios interpreter (enabledisppowergating 2.1, dig1transmittercontrol 1.6, setpixelclock 1.7,
  setdceclock 2.1 DISPCLK from GCK_DFS, `ATOM_S6_ACC_MODE` in BIOS_SCRATCH_6), the display clocks of dce_info (crystal, DP PHY
  reference, DENTIST VCO with the 3.6 GHz default) and the board's links from displayobjectinfo 1.4 (UNIPHY A..F to PHY 0..5, DIG n on
  PHY n, encoder mode per connector, HPD pin through gpio_pin_lut and `DC_GPIO_HPD_A`). `AmdNavi2xDisplayEngine` for the discrete DCN
  3.0 / 3.0.2 / 3.0.3: the identity (discovery bases over the default segments), the DMCUB file parsed and laid out, the windows and boot
  of 8.1 with the PSP-loaded inst_const and the PSP version in SCRATCH15, the 7.2 steps 1 to 15 with the unit's hooks (DENTIST DISPCLK /
  DPPCLK read back, the DCN 3.0 dGPU watermark ranges sent through the DALSMC mailbox: UCLK level 0, the 128-byte WatermarksExternal_t
  table, SetDalDramAddrHigh/Low, TransferTableDram2Smu TABLE_WATERMARKS), then each link's HPD pin with its connector's debounce and
  the HPD (and, for DP, HPD RX) interrupts; interrupt decode and acknowledge, vblank (VUPDATE_NO_LOCK), stop (STOP_FW, reset), suspend
  and resume (section 7 again). Every failure leaves no pin or interrupt on and the DMCUB disabled. Full starts are tested on DCN 3.0
  (Navi 21/22); DCN 3.0.2 and 3.0.3 stop in DisplayCore's bring-up on its own register tables (R13), and the test pins that refusal.
  Wave 2, third round, pass 3: the engine as a bring-up block and the 15.7 display phase (`AmdNavi2xDisplayBlock`, see L2 and the
  summary; AmdNavi2xDisplayBlockTest, AmdNavi2xBringUpTest, AmdNavi2xEnginesTest), built by the engines on DCN 3.0.0 from the VBIOS's
  dce_info and displayobjectinfo (a VBIOS without them is refused as "display tables refused"); the watermark table is HDP-flushed
  before the PMFW reads it. ThreadSanitizer: AmdNavi2xDisplayEngineTest and AmdNavi2xDisplayBlockTest clean.
  Open: mode set and `display()` (FramebufferGpu over DisplayCore's stream / plane programming), the display block on DCN 3.0.2 /
  3.0.3 (left out of the device until R13), the APU display (DCN 3.0.1 / 3.1.x: the APU display mailbox and its clock tables; the
  engine refuses them as NotSupported), eDP panels (DisplayCore's `AmdDisplayPanel` takes the panel facts the unit does not read yet).
- [ ] I2 VCN 3.x and JPEG 3.0 through VideoCodecs (AmdVcn*, AmdVcnAv1Decoder) with the capability lists of A8 and the Steam Deck
  indirect-SRAM quirk (13). Done (pass 4; AmdNavi2xVcnBlockTest, threads): `AmdNavi2xVcnBlock`, an `amd_core::IAmdBlock` of group
  `kMm` in the bring-up's slot after SDMA (`BringUpConfig::vcn`, needs the firmware blocks and `bus_window`). Software init per VCN
  instance listed and not harvested: the VCPU buffer in VRAM (`vcn_layout` with PSP loading), fw_shared bound and filled, the DPG
  SRAM page when the chip has VCN DPG and the SRAM is indirect, a test page, the decode ring, two encode rings (none on 3.0.33) and on
  instance 0 the JPEG 3.0 ring (not on Navi 24 or with instance 0 harvested), every ring in DMA memory checked against the bus window.
  Hardware init: PowerUpVcn (discrete: argument `0x10000 x instance`, only with MM_DPM_PG; APUs: 0, always), the VCN 3.0 start with
  the image the PSP placed (TMR address from the PSP report), static or DPG (records loaded by the PSP as VCN0_RAM / VCN1_RAM, or
  through the LMA window on the Steam Deck firmware of `vcn_indirect_sram`), PowerUpJpeg and the JPEG start, VideoCodecs' power
  manager attached to every ring, the ring tests (decode `UVD_SCRATCH9`, encode END, JPEG `UVD_JPEG_PITCH`), then the IB tests of
  18 item 8 (decode create and destroy messages; the encode session create and close on each encode ring when the firmware reports an
  encoder interface; the JPEG pitch IB read back). Idle power-down after 1 s once late init turned power gating on (`poll()`), the
  engine started again by the next submission, the DPG pause around encode work (the encode rings follow the pause's zero pointers).
  Suspend (S3 and S0ix alike, 15.7 step 3): the rings drained, the engines stopped, PowerDownJpeg / PowerDownVcn, the VCPU buffer
  saved; resume puts it back (fw_shared filled again when nothing was saved), starts the engines and tests every ring. Interrupts
  through VideoCodecs' `route_interrupt`. Failure paths: a VF (MMSCH), a version that is not VCN 3.x, no instance, no VCN image, no
  bus window or a ring outside it, every VRAM, host and DMA allocation, SMU refusals (VCN and JPEG), no TMR address, a refused SRAM
  load, a VCPU that never boots, a JPEG tile that never powers up, stalled decode and encode rings, a JPEG IB that never writes, a
  dead device, an engine that will not stop at suspend (the earlier instances resumed again), a resume that cannot power up; each
  leaves every engine stopped, every power-up given back and, after the software teardown, no memory held. Pass 5: the device passes the block to the
  bring-up (`AmdNavi2xEngines::build_blocks`: built when `vcn_present_mask` is not 0, `EnginesConfig::video` on; the 15.3 flags; the
  Steam Deck rule over `EnginesConfig::system_firmware_version`; `bus_window` set with it), `VcnBlockConfig::gb_addr_config_from_register`
  reads GB_ADDR_CONFIG at the discovered GC base at every engine start (all ones refused as `kStart` / `RegisterFault` before any VCN
  write; AmdNavi2xVcnBlockTest, also across suspend / resume with a changed value), and the boot log names the VCN step that refused
  (AmdNavi2xEnginesTest: the block's software init runs in the device start; heap DMA memory above the window is refused as
  "ring outside the bus window"). The device passes no system firmware version yet: `DriverServices` has no SMBIOS (R12), so indirect
  SRAM stays on, which is wrong only on Steam Deck firmware F7A0113 / F7A0114. Open: the upper `IVideoCodecDevice` (VideoCodecs' `AmdVideoCodecDevice` over the decode ring with work memory, and
  `video_codec()` of the probe), the capability lists through it, and a VF's VCN through the MMSCH (VideoCodecs.md 7.10). Wave 2
  pass 5 (fixes the pass-4 finding): an engine whose stop refuses (VideoCodecs' stop answers Busy: a ring that never drains, an LMI
  that never reports clean, a JPEG tile that never gates) is halted by force on the teardown paths (a failed hardware init or resume,
  `hw_fini`) before the software teardown gives its memory back (`AmdNavi2xVcnInstance::stop_or_halt` / `halt_engines`: 15.4 steps 3
  to 6 without their waits, STALL_ARB_UMC, VCPU_DIS, BLK_RST, CLK_EN off, the LMI_UMC / LMI / VCPU soft resets, UVD_STATUS 0; with DPG
  the pause request and UVD_PG_MODE taken back first; JPEG held in its JMI soft reset; the tiles gated without a wait; the SMU
  power-downs sent; `forced_halts()` counts them). The idle power-down and suspend still leave an instance that would not stop running,
  so a later stop can retry. The next start clears the VCPU soft reset the halt left (the start sequence clears only the LMI resets).
  AmdNavi2xVcnBlockTest `test_forced_halt`: a static and a DPG engine that will not stop at the teardown, a failed hardware init whose
  rollback stop refuses and a second hardware init that runs afterwards, a JPEG stop refusal, a failed resume; each ends with every
  VCPU held, every power-up given back and no memory held.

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
  (GFXHUB left enabled at suspend, PSP neither suspended nor reloaded, the SMU's S0ix plan) done in AmdNavi2xBringUpTest; the display
  phase (display first at suspend, last at resume, for S3 and S0ix) done in AmdNavi2xDisplayBlockTest and AmdNavi2xBringUpTest; every
  block of 7.1 step 4 now has its S3 / S0ix rule in the sequencer (GC and SDMA kept in S0ix, VCN with the VCPU buffer saved). Open: the
  user-memory side of 15.7 (VRAM buffers of user-mode clients evicted before S3, fences of the GFX rings left pending in S0ix): no user
  buffer object or scheduler exists yet (H8, K3).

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
- [x] L2 The blocks after IH. Done (AmdNavi2xBringUpTest, Navi 21 on FirmwarePspSmu's PSP and PMFW models): PSP and SMU, given by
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
  init before software init, a dead device. GC (wave 2c pass 1; AmdNavi2xGcBlockTest, and in AmdNavi2xBringUpTest on Navi 21 after
  the SMU and before SDMA): `AmdNavi2xGcBlock` given by the caller in `BringUpConfig::gc` (refused without the firmware blocks), its
  rings on the bring-up's write-back page (attached after the GMC's hardware init, detached before the page goes). Software init: the
  clear-state buffer and a 256-byte-aligned cleaner-shader page in VRAM; the KIQ ring (1024 words), two graphics rings (2048 words,
  open gaps) and 1-8 compute rings (1024 words) and one 8 KiB page per queue (MQD, backup, EOP) plus an IB-test page in GTT. Hardware
  init, 7.3 in order: golden (not on a VF), the cleaner shader copied when the 7.10 gate is met and its address in SET_RESOURCES (0
  otherwise), CAM (APUs and VFs untouched), constants over the discovery GC record, the clear-state buffer written and the RLC's PSP
  bring-up pointed at it (the RLC-SMU handshake off when no GFXOFF vote is attached or on a VF), the ring objects, fences and KIQ, the
  CP start of 7.7 with the ring tests, the Navi 21 binner workaround, the power brake (not on a VF), the fault interrupts; then the IB
  test of every graphics and compute ring and the end-of-pipe enables of graphics pipes 0/1 and the used compute pipes. Gating: GFX
  clock gating per the flags, power gating as the GFXOFF vote (with the APU RLC sequence), refusals counted. S3: interrupts off, the
  CP stop (compute reset, graphics preempt, both engines halted), rings and slots given back; resume runs the whole hardware init.
  S0ix (15.7 steps 1-3, 6): GFXOFF allowed at once when power gating was off (the vote taken back at resume), no register touched,
  gating left as it was. Van Gogh: the stop un-gates power (GFXOFF disallowed) before the first unmap. Legacy `CP_RB0/1` rings as an
  option. Failure paths: every allocation of software init, no write-back page or doorbell BAR, the ring objects, the RLC autoload, a
  KIQ that does not answer (before the ring tests: engines halted again), a ring whose test fails (the started queues unmapped), an IB
  test, a dead device; each leaves no ring and no write-back slot, and the software teardown no buffer. In the bring-up: a graphics
  ring that fails its test stops the sequence at block 5 with `kGc`, SDMA never starts, the PSP is suspended again. The VCN / JPEG
  block takes slot 8 (`BringUpConfig::vcn`, I2) with the bus window placed in the GMC's software init (`BringUpConfig::bus_window`,
  refused on a VF; the IH ring stays in the moved GART window) and `vcn_platform()` forwarding to the SMU, the PSP block and the
  windows; a whole bring-up with the VCN block on the PSP and PMFW models is not yet run (the PSP side's files have no VCN image).
  Display (wave 2, third round, pass 3; AmdNavi2xBringUpTest, AmdNavi2xDisplayBlockTest): `AmdNavi2xDisplayBlock` in slot 5
  (`BringUpConfig::display`, refused without the firmware blocks): software init after the PSP's (its DMCUB file and sOS version
  through `display_platform()`), the DMCUB buffer and the watermark table in the GPU memory's VRAM; hardware init in phase 2 after the
  SMU (the watermark transfer is checked to come after the PMFW bring-up), suspended first and resumed last (also for S0ix, 15.7 step
  3), its VRAM given back in the teardown; a DMCUB that never boots stops the bring-up at block 5 with `kDisplay`, the PSP suspended
  again and nothing allocated. The list of 7.1 step 4 is now complete for the blocks GFX10.3 has (COMMON, GMC, IH, PSP, SMU, display,
  GC, SDMA, VCN / JPEG). Wave 2, fourth round, pass 4 (AmdNavi2xBringUpTest `test_vcn_block`): a whole Navi 21 bring-up with the VCN
  block on the PSP and PMFW models. The model PSP places both VCN images (LOAD_IP_FW VCN / VCN1 answered with a TMR address) and loads
  the DPG SRAM records (VCN0_RAM / VCN1_RAM: Navi 21 starts with DPG and indirect SRAM); the PMFW reports MM_DPM_PG (with the VCLK / DCLK
  levels its bring-up then reads), so PowerUpVcn (argument `0x10000 x instance`) and PowerUpJpeg go out after EnableAllSmuFeatures; the
  VCN 3.0 model of FakeAmdNavi2xVcn.hpp (now a reusable `VcnHardware` on any register model) runs on the rig's BAR at the discovered
  bases, the rings in DMA memory below the bus window, the VCPU buffer in the bring-up's VRAM, GB_ADDR_CONFIG read from the register.
  Checked: every ring and IB test, JPEG_PITCH, S3 (power-down messages, the images loaded again, every ring tested again), S0ix (no
  image loaded again), the teardown with balanced power messages and nothing allocated; a JPEG IB test that fails (block 8 refused with
  `kVcn` at phase 2 before instance 1 starts, instance 0 down, the PSP suspended again, nothing allocated) and a PSP that reports no
  image address. This run found a unit bug, fixed: the ring tests ran outside the power manager's use, so with DPG the encode ring
  tests ran unpaused on rings the DPG start does not program (VideoCodecs.md 15.3); the second resume then found the hardware read
  pointer where the first test had left it and refused the ring as full. `AmdNavi2xVcnInstance::ring_test_in_use` now wraps every
  ring test in `begin_use` / `end_use` as every submission is (AmdNavi2xVcnBlockTest `test_dpg`: three suspend / resume cycles, each
  pausing and programming the encode rings at 0; it fails without the fix). The fake discovery tables now give VCN instance 0 the two
  segments of 4.2 (`0x7800`, `0x7E00`; they had been read as two instances) and instance 1 its own pair.
- [ ] L3 `AmdNavi2xDevice` running the bring-up in `start()`. Done (pass 3; AmdNavi2xEnginesTest, AmdNavi2xDeviceTest): BAR 0
  sized from the Resizable BAR control or the BAR sizing probe (decoding off during the probe, BAR and command put back; I/O,
  unassigned, 64-bit BAR 5, bad index and a gone device refused) and mapped up to the VRAM size, an APU's carve-out at
  `GCMC_VM_FB_OFFSET << 24` mapped uncached, BAR 2 mapped for the doorbells (at most 8 MiB), the shader-array count and topology from
  the discovery GC record; `AmdNavi2xEngines`: PCI enable, the firmware segment bases, the VBIOS (VRAM copy through MM_INDEX, ROM BAR,
  ROM port) with its scratch plan, ASIC_Init 2.1 on a discrete chip whose BIOS_SCRATCH_7 bit 9 is clear (after the PSP bootloader;
  refused when it never comes up), the SMU setup with the VBIOS scratch base, the reset before init on a discrete chip whose PSP has
  run (mode 1 through the SMU, the PCI configuration saved and restored, ASIC_Init again and the hung flag cleared), the SMU file and the
  power-play table, the PSP through `make_navi2x_psp` (TA hooks: HDCP/DTM started, RAP INITIALIZE, secure-display QUERY_TA), the CP and
  SDMA firmware versions pushed into the GC and SDMA blocks after the PSP's software init, the bring-up through late init; `stop()`,
  `suspend()` / `resume()` (S3, ASIC_Init again on resume when the post was lost) and the temperature through the engines; refusals
  name the step or the missing file, give everything back and restore the PCI command register (each step tested, and every
  allocation failing in turn). Pass 5: the VCN / JPEG block joins the start (I2), and with the hubs acknowledging and the chip's
  whole firmware set the test start runs every block's software init and stops at the PSP's firmware step, everything given back.
  Wave 2, third round, pass 3: the display block joins the start on DCN 3.0.0 (`build_display`: the display identity, dce_info clocks,
  displayobjectinfo links with DC_GPIO_HPD_A at the display's segment 2, the shared AtomBios interpreter, the VBIOS command-table
  adapter, the engine and the block; AmdNavi2xEnginesTest shows its software init runs in the device start after the PSP's, with a
  DMCUB file DisplayCore refuses named in the status, and a VBIOS without the display tables refused before the bring-up).
  Pass 6: the start ends by attaching the INFO device (`EnginesStep::kInfo` when its facts are refused); suspend detaches it first (and
  attaches it again when the suspend fails), resume counts lost VRAM from the reset magic and attaches again, stop detaches first.
  Open: a test of a whole successful start, which needs one board model with the PSP, PMFW, hub, CP and
  SDMA responders on the device's own register BAR and GART (FirmwarePspSmu's PSP model keeps its memory in its own GPU object, so it
  cannot serve the bring-up's GART; AmdNavi2xBringUpTest covers the bring-up itself with that model); MSI delivery (L4).
- [ ] L4 MSI for the IH. The engines start the IH with `BringUpConfig::msi = false` (14.2: the dummy-read path of a legacy line):
  `IInterruptLines::allocate_message_line` gives a vector but not the architecture's message address, and the unit has no portable
  way to form it (integration request R10).

### K. Upper interfaces (17)

- [x] K1 `IGpuProbe` identification (A10).
- [x] K2 INFO facts of 17. Done (AmdNavi2xInfoTest): `AmdNavi2xInfo` builds the chip part of `AmdInfoDeviceState` from the C4
  topology and the A facts (identity, external revision, family, APU, SE/SA, RB mask, per-SE/SA CU bitmaps that show a harvested SA,
  CU count, TCC count and disable mask, MALL size, 1024 VGPRs, wave size, 100 MHz counter, 8 contexts, tile steering 0), the GFX /
  SDMA / VCN / JPEG blocks of HW_IP_INFO (no JPEG on Navi 24), FW_VERSION of ME/PFP/MEC, and the VIDEO_CAPS lists of 13 in the UAPI
  form; checked against the 1.1 captures and through AmdgpuCore's `build_device_info`. Pass 6 (AmdNavi2xInfoDeviceTest, every query
  through AmdgpuCore's `amd_info_ioctl`): `AmdNavi2xInfoDevice`, the `IAmdInfoDevice` of the device. `attach()` takes the facts and a
  live host and refuses a second attach, a chip without SDMA (no MMR list) and codec lists longer than 8; `detach()` waits for the
  answers between `runtime_resume()` and `runtime_put()` and gives back a GFXOFF hold still taken (three querying threads against 200
  detach / attach cycles). Answers: ACCEL_WORKING, TIMESTAMP (15.2 counter, 0 when unreadable), HW_IP_INFO / COUNT (GFX 10.3, SDMA 5.2,
  VCN, JPEG; ready rings; no UVD / VCE / VPE; no user-queue slots on GC 10.3), FW_VERSION (ME / PFP / MEC with MEC2 = MEC, SDMA per
  instance, SMC, VCN; zeros for images GC 10.3 has not), GDS 64 KiB / 64 GWS / 16 OA, VRAM_GTT / MEMORY from the host, VRAM_LOST_COUNTER,
  DEV_INFO from the facts, READ_MMR_REG (the 19 registers of Navi1x.md 11.11 at the GC 10.3 locations from the discovered bases,
  SDMA1 only with a second instance, the SE / SA selection not applied because no entry is per instance on this SoC, GB_ADDR_CONFIG
  answered from GC init, GFXOFF held around the reads and a refused hold not given back), SENSOR (GFX_SCLK with the 15 % deep-sleep
  rule, GFX_MCLK = CurrClock[UCLK], GPU_TEMP = edge, GPU_LOAD, GPU_AVG_POWER in mW, VDDGFX from SMUSVI0_TEL_PLANE0 of FirmwarePspSmu
  15.4, the stable / peak pstate clocks; VDDNB and GPU_INPUT_POWER EINVAL as on the reference; all three Sienna Cichlid metrics
  layouts; a refused transfer, a short table, a missing SVI register and conversion overflow refused), VIDEO_CAPS (13's lists, AV1
  only with instance 0); CRTC, VCE clocks, UVD handles, RAS, UQ_FW_AREAS answer as for a device without them. `build_info_facts`
  (tested: Navi 21 whole and with VCN 0 harvested, no DPM with the boot clocks, no VCN, the refusals) adds the VM layout (48 bits,
  2 MiB fragments), the DPM clock range, the VBIOS memory type and width (AtomBios vram_info / integrated_info). The engines attach it
  after late init and after every resume and detach it before suspend and stop (`InfoHost`: the clock counter, ready rings, memory
  from the GPU memory's free VRAM and GART pages, the VRAM-lost count of the reset magic at resume, register reads, the SMU's GFXOFF
  holds and `copy_metrics`, the SVI register on the discrete chips); `AmdNavi2xDevice::info_device()` hands it out. The
  engines' half has only run in code review because no test reaches a whole start (L3 rest, a test gap, not a missing behaviour). Wave 2d pass 1: FW_VERSION gives every image
  the PSP loaded: `AmdNavi2xPsp::file_versions()` (RLC and its SRLC / SRLG / SRLS restore lists, RLCP / RLCV on RLC v2.3+, sOS from a v1
  or v2 container, ASD, the TAs of the container (RAS, HDCP, DTM, RAP and XGMI / secure display where present), TOC and CAP, DMCUB,
  VCN, the CP images with their feature versions, SDMA with its feature version) is passed through the version sink to the engines and
  into `build_info_facts` (`InfoFactsInput::files`); SMC stays the running PMFW's version (AmdNavi2xPspTest: Navi 21 v2 files, a v1 sOS
  container, Van Gogh with TOC / ASD extension words and RLC v2.3, before init and after release; AmdNavi2xInfoDeviceTest: the facts
  with and without the file versions). Wave 2 pass 5: the PCI Express masks of DEV_INFO (`AmdNavi2xPcieLink`, `pcie_masks` over
  `IPciBus`: the parent bridge found by its secondary bus number among the listed functions, the board's own ATI switch skipped to its
  upstream port, LNKCAP2's speed vector or LNKCAP's speed, LNKCAP's width, the cumulative CAIL halves, the root-bus and unknown-side
  defaults), passed by the engines into `build_info_facts` (`InfoFactsInput::pcie_gen_mask` / `pcie_mlw_mask`). AmdNavi2xPcieLinkTest:
  the register decoding, a gen 4 x16 and a gen 3 x8 slot behind the board's switch, a GPU under the root port, another vendor's switch,
  an ATI downstream port without an upstream port, an APU on the root bus, a switch with no bridge above it, a root port without the
  capability or gone, a version 1 capability, a GPU without the capability, an empty bus; AmdNavi2xInfoDeviceTest: the masks through
  `build_device_info`'s gen and lane answers. Wave 2 pass 6 (last pass): the APU sensors. `InfoSensorReader::init(backend, layout)`
  takes the MP1 back end (`InfoDeviceFacts::smu_backend`, from `navi2x_smu_backend` in `build_info_facts`) with the layout the SMU
  reports and resolves the fields in the FirmwarePspSmu companions: Van Gogh legacy (`SmuMetrics_legacy_t`, driver interface < 3) and
  current (`SmuMetrics_t`, Current / Average halves), the Yellow Carp class (13.0.1 / 13.0.3 / 13.0.8) and 13.0.5 (`SmuMetrics_t`).
  GFX_SCLK / GFX_MCLK from GfxclkFrequency / MemclkFrequency, GPU_TEMP from GfxTemperature in hundredths cut to whole degrees, GPU_LOAD
  GfxActivity / 100 (whole percent in Van Gogh's current table), the socket powers in mW (Van Gogh's Average half for the average
  power, the Current half for the input power; the legacy table and the 13.0.x tables have one reading, and on 13.0.x it is the input
  power, which the INFO query's fallback answers for GPU_AVG_POWER), VDDGFX (Voltage[2] on Van Gogh, Voltage[0] on 13.0.x) and VDDNB
  (Voltage[1]) from the metrics; Sienna Cichlid keeps the SVI register for VDDGFX. The APUs' pstate sensors answer 0 (they keep no pstate
  table). AmdNavi2xInfoDeviceTest `test_apu_sensors`: each of the four layouts through `amd_info_ioctl` (every sensor, the avg-to-input
  fallback, a decoy in the wrong voltage slot, sub-degree and 0xFFFF temperatures, a refused transfer, copies truncated after the first
  field and empty, a Van Gogh firmware switching layouts, a layout the back end does not write), the pairs `init` refuses, and a bit
  flip of every bit of a Yellow Carp table (bounded readings, no wrap).
- [ ] K3 Display and render interfaces once I1 and F1 exist.

## Never run on hardware

Everything. No Navi 2x board or Ryzen APU with RDNA 2 graphics has been used. The order and values of every write follow the document,
and the register models were written from the same document.

## Open gaps

Each row: what is open or assumed, and its cause with what the unit does instead.

| Gap | Cause |
|---|---|
| **The context-0 page-table base: physical or MC address.** | Navi1x.md 9.3 step 1 says `CONTEXT0_PAGE_TABLE_BASE_ADDR` is the GART table's physical address with VALID; AmdgpuCore.md 9.6 says "its MC address with VALID set". The two differ by `fb_start` on a discrete chip (the MC address of VRAM offset 0 is `FB_BASE << 24`, its physical address `FB_OFFSET << 24`, 0 there). The code follows Navi1x.md (`AmdNavi2xGpuMemory::hub_config`: `FB_OFFSET << 24` + the table's VRAM offset). The scratch page (`SYSTEM_APERTURE_DEFAULT_ADDR`) is given the same way. A hardware run settles it; AmdgpuCore.md should then be corrected. |
| **The pre-OS frame buffer (9.1) is measured from DCN registers that only the documents describe.** | `AmdNavi2xPreOsFramebuffer` reads `D1VGA_CONTROL` (segment 1 `0x000C`), `HUBP0_DCSURF_PRI_VIEWPORT_DIMENSION` (segment 2 `0x05EA`) and `HUBPREQ0_DCSURF_SURFACE_PITCH` (segment 2 `0x0607`) at the display IP's discovery bases, generated from DisplayCore's DCN 3.0 / 3.1 companions. Three readings: DisplayCore.md calls PITCH "pitch - 1" while 9.1 multiplies the field as it is (the code follows 9.1: height x PITCH x 4); the VGA case keeps 9 MiB (AmdgpuCore.md 9.2 step 4, the 8 MiB VGA emulation and 1 MiB frame buffer); pipe 0 is taken as the primary pipe. No board has been read. The measurement replaces the former fixed 32 MiB reserve. |
| **The counts the harvest maps are built over.** | Navi2x.md 7.5 says to decode `GB_ADDR_CONFIG` "as on GFX10" (shader engines = `1 << NUM_SHADER_ENGINES`, backends per SE = `1 << NUM_RB_PER_SE`), but the RX 6800 capture of 1.1 reads `GB_ADDR_CONFIG` `0x00000444` (both fields 0, so 1 SE with 1 RB) on a 4 SE x 4 RB chip whose RB mask is `0xFF0F`. The code therefore builds the SA, RB and WGP maps over the discovery table's GC record (`gc_num_se`, `gc_num_sa_per_se`, `gc_num_rb_per_se`, CUs per SA) and keeps the register decode as `gb_shader_engines` / `gb_rb_per_se`. A hardware read of the table and the register on one chip settles it. |
| **`PCIE_CNTL2` light-sleep bit positions.** | Navi2x.md 7.2.1 names `MST_MEM_LS_EN` and `REPLAY_MEM_LS_EN` without positions; bits 18 and 19 are taken from AmdgpuCore.Registers.md (same register, segment 5 offset `0x42001C`). |
| **Safe-mode golden entries.** | The GFX10 rule writes `PA_SC_BINNER_EVENT_CNTL_3`, `PA_SC_ENHANCE`, `PA_SC_ENHANCE_1` and `SH_MEM_CONFIG` entries in RLC safe mode; no GFX10.3 table has one, so the path is tested with made-up entries only. |
| **Section 19 items** | (segment bases of GC 10.3.6/10.3.7, Mendocino VCN version, GC 10.3.7 RLC-busy bit, Van Gogh UTCL2 harvest location, CAM on the APUs, RB mask of a fused-off SA, power-brake disable) are hardware tests; the code follows the documented behaviour (bases and versions from the table; the CAM left alone on the APUs; no power-brake disable path). |
| **`GCVM_L2_CNTL3` reset value.** | 9.3 gives the bank-select and BigK fields but not the rest of the register; the code changes those fields by read-modify-write and keeps the other bits as the hardware left them. |
| **MMHUB engine semaphore and ACK spacing.** | The companion lists `ENG0_SEM`, `ENG0_REQ`, `ENG0_ACK` and `ENG1_REQ` only; the SEM and ACK registers of engine 17 are placed with the REQ spacing (2.1: 1 dword, 2.3: 8 dwords). A hardware read settles it. |
| **MMHUB 2.1 has no FB-location rows** | in the companion, so the MMHUB 2.1 path does not write `MMMC_VM_FB_LOCATION_BASE/TOP`; MMHUB 2.3 writes them on a VF as 9.3 says. |
| **Mode-2 restore order.** | 15.1 lists the saved registers; the restore writes globals, then per-VMID registers, then the FB location (`>> 24`), then the L1 TLB control last. This order is a reading of the document, not a hardware result. |
| **SDMA kernel-ring size.** | Navi2x.md 10.3 gives no size for the SDMA kernel ring; `AmdNavi2xSdmaBlock` uses the 1024-dword kernel ring size of 7.7 (a power of two `RB_SIZE` takes). |
| **SMU ECC table.** | The 9.7 decoder takes the table's 16 entries in instance-major, channel-minor order (a reading of the document). |
| **HDP 5.2 deep sleep and shut down** | are offered by `set_memory_power` but the chip flags of A8 carry only the light-sleep switch; the caller picks the mode. |
| **AmdgpuCore's `AmdCoreVmHub`** | is not used: its page-table pair and engine strides are fixed (2 and 1 dwords) and cannot express MMHUB 2.3. The unit has its own hub class with distances taken from the generated rows; a stride parameter in AmdCoreVmHub would let the two share code (integration note below). |
| **NBIO 2.3 ASPM field positions.** | The SMN addresses and bit positions of the ASPM registers (`PCIE_LC_CNTL`, `_CNTL2/3/6/7`, `DEVICE_CNTL2`, `PCIE_LTR_CAP`, `EP_PCIE_TX_LTR_CNTL`, `NBIF_MGCG_CTRL_LCLK`) are not in Navi2x.md; they come from Navi1x.md 15.5 and AmdgpuCore.Registers.md. A hardware read settles them. |
| **Temperature in the probe.** | Answered by the SMU once `start()` has run the engines; before that, and while suspended, -1 (IGpuProbe's "unknown"). |
| **Memory training not offered.** | The PSP's memory-training hook answers `NotSupported`: training needs the training-data area in VRAM, whose place and size Navi2x.md and FirmwarePspSmu.md do not give. The PSP then runs without it (the firmware's own training from the post stays in effect). |
| **RAS TA not requested.** | The PSP request leaves RAS off (no RAS block exists in the unit); the RAP and secure-display TAs answer their documented first commands, HDCP and DTM are left loaded for the display (I1). |
| **VBIOS from VRAM through MM_INDEX.** | The engines read the VRAM copy through `MM_INDEX`/`MM_DATA` rather than a BAR 0 register window (correct, slower: 64 K register pairs for the 256 KiB image). |
| **GFX clock-gating details read from the document's text:** | the FGCG override bit of `RLC_CGTT_MGCG_OVERRIDE` is touched by MGCG only when the FGCG flag is set; `RLC_CGCG_CGLS_CTRL(_3D)` is changed field by field (threshold `0x36`, delay `0xF`, the enables) instead of a whole-register write; the SDMA clock overrides are bits 31:26 of `SDMA0_CLK_CTRL`. Hardware reads settle them. |
| **Thermal range** | of the bring-up comes from `AmdNavi2xPowerPlay::smu_inputs()`: minimum -273 C (no lower alert) and the container's `software_shutdown_temp` as the maximum (FirmwarePspSmu 15.7 gives the rule, not the container field). |
| **The smu_11_0_7 power-play container is not in any document** | (Navi1x.md's is SMU 11.0's, a different layout). The positions the unit reads come from the reference driver's `smu_v11_0_7_pptable.h` (read only to settle this fact; no code copied): format revision 15, `table_size` (u16, the offset of the embedded PPTable) at 0x05, `platform_caps` (u32: HARDWAREDC 0x4, BACO 0x8, MACO 0x10) at 0x11, `thermal_controller_type` at 0x15, `software_shutdown_temp` (u16) at 0x1C. Also from the reference: the SMU firmware file's table is the same container (not a bare PPTable), and the board section copied from smc_dpm_info is I2cControllers to the end of BoardReserved (the companions confirm both spans are 0x124 bytes; a generated `static_assert` keeps them equal). The reference also has a board quirk for one 0x73DF subsystem that no document names; it is not applied. A hardware VBIOS dump settles all of these. |
| **The power-play source when the firmware file lacks the ID.** | 8.8 names the SMU file's table for a non-zero pptable ID; when the file has no entry with that ID the unit reports `kNoTable` instead of falling back to the VBIOS table. |
| **VBIOS sources.** | The VRAM copy reads through the frame-buffer window when the device passes one and through MM_INDEX/MM_DATA otherwise (AmdgpuCore 6.4: the same bytes). The expansion ROM window is sized by the register read-back and capped at 16 MiB; the copy is byte 2 x 512 bytes of the first image. ATRM, VFCT and the platform ROM read nothing (R8). The VBIOS is not posted by the unit: every GC 10.3 board is posted by its option ROM or the system firmware before the OS runs; ASIC_Init after a reset is L3's. |
| **APU MALL and GFX power-up messages** | of the bring-up are not documented for Van Gogh / Yellow Carp; only `PowerUpVcn` and `PowerUpJpeg` are sent (argument 0), where the back end has them. |
| **PSP mode 1** | is used only when the SMU does not offer the message (`NotSupported`); an SMU that refuses or fails is reported and the PSP is not tried, so one reset never runs twice. |
| **Facts taken from the reference driver (the document leaves them open; checked on no hardware):** | CE/PFP/ME go to the PSP as the whole payload, MEC1/MEC2 as the payload minus `jt_size` dwords with the jump tables as their own images; the RLC v2.1 to v2.4 extension layouts (13, 4, 8 and 10 words: list sizes, offsets from the file start, IRAM/DRAM, RLCP/RLCV, tap delays); on Navi 21's VF (MP0 11.0.7) RLC G, the restore lists and SMC are left to the host and autoload follows MEC2; the DMCUB PSP image is `inst_const_bytes` from the payload start, not rounded to a page; GPA mode off sets bit 3 of CPC/CPG_PSP_DEBUG (Navi1x.md says "override"). Other VF MP0 versions are not described: the unit uses the bare-metal list for them. |
| **DMCUB parser.** | DisplayCore has its own DMCUB image parser, which the display engine uses; the PSP path still uses the unit's small `dmcub_psp_image` (it reads only the PSP header). DisplayCore is linked with the unit now, so the PSP path could move to DisplayCore's parser in a later pass. |
| **Direct loading is not wired into an init path.** | The document names no chip that loads directly: the PSP loads firmware on every GFX10.3 chip (8; 14.2 step 1 "with the PSP loading firmware (all GFX10.3 chips)"), and on a discrete chip on bare metal the SMC image is only loaded by the PSP, so a device start without the PSP cannot bring the SMU up (the bring-up refuses it with `kSmuImage`). Direct loading is therefore only a debug load type, which the device does not offer. `AmdNavi2xDirectLoad` (GPA override after the SMU, RLC before CP, SDMA) stays as the tested sequence for such an option (AmdNavi2xDirectLoadTest, register model only). |
| **Mode-2 sequence order.** | 15.1 gives bus mastering off before the configuration save; the code follows that order (AmdgpuCore's mode 1 saves first). A failed save gives bus mastering back and resets nothing. |
| **SMU ECC query.** | Only a `NotSupported` answer (no table in the back end, or the firmware refusing the transfer) falls back to the UMC registers (9.7); any other SMU failure is reported as `kSmuFailed` without touching the registers, so a hung PMFW is not masked by a register read that would race it. Only Sienna Cichlid lists `ECCINFO` among the GC 10.3 back ends. |
| **SDMA 5.2 count widths.** | The Packets companion gives `COPY_LINEAR` and `CONSTANT_FILL` counts as [21:0] (the SDMA 5.0 width), while Navi2x.md 10.3 gives the 5.2 limits (copy `0x3FFFFF00`, fill 1 GiB) that need 30 bits. The writer uses [29:0] for both, so the limits of 10.3 can be expressed. A hardware copy above 4 MiB settles it. |
| **SDMA `PTEPDE` generate layout** | is taken from Navi1x.md (the companion lists the header only); the count is taken as 19 bits. |
| **SDMA kernel cache flush range.** | `GCR_REQ` for the kernel flush is written with base and size 0 (the whole cache); the document gives the control word `0xC3A1` but no range. |
| **Sub-window copies with the cache-policy extension** | (linear and tiled `COPY_*_SUB_WIND`) are not written: the companion's dword positions of their CP fields overlap `SRC_ADDR_HI`. They are user-mode packets (H items); the kernel paths do not need them. |
| **SDMA as a virtual function.** | 10.3 says the VF variant differs, without listing which steps the host owns; the code skips the soft reset and the phase quanta, and halts and turns context switching off around each ring as the document's VF order says. |
| **SDMA restart after a reset** | resumes with read pointer = write pointer = the write pointer seen before the freeze, the reading of "restoring the saved pointers" that does not replay a half-done packet. |
| **GFXOFF vote of the Van Gogh workaround** | goes through `ISdmaPlatform::set_gfxoff_allowed`; the platform forwards it to `AmdNavi2xSmu::hold_gfxoff`/`release_gfxoff`: wired in pass 6 through `AmdNavi2xBringUp::sdma_platform()` (tested on the Navi 21 bring-up with the PMFW model; the Van Gogh SMU back end in a full bring-up is not modelled, the block test covers the vote order). |
| **Clock counter upper half.** | Navi1x.md says the upper half has 24 valid bits on GFX10; 15.2 says the counter is 64 bits. The code keeps all 32 upper bits as read. |
| **`CP_VMID_RESET` after a graphics queue reset** | is left as written: the document does not say whether the driver clears it. |
| **IH rings 1 and 2.** | 14.1 says only ring 0 is used in hardware; the unit accepts rings 1 and 2 but no engine routes interrupts there. |
| **CP facts taken from the reference driver** | (the documents leave them open): ring 1 gets a bare `CLEAR_STATE` (no preamble) after ring 0's clear-state stream; the `SET_RESOURCES` queue mask has 4 queues per pipe on GC 10.3 (bit = MEC x 16 + pipe x 4 + queue); the KIQ takes the first queue of pipe 3 that no compute ring uses; teardown unmaps compute queues with action 1 (reset) and graphics queues with action 0 (preempt); the compute queues are mapped before the graphics queues, then the clear state is sent. |
| **MQD defaults.** | Navi1x.md 10.2 says to start from the registers' reset values; the code reads `CP_HQD_PQ_CONTROL`, `CP_HQD_PERSISTENT_STATE`, `CP_HQD_IB_CONTROL`, `CP_HQD_PQ_DOORBELL_CONTROL`, `CP_GFX_HQD_CNTL`, `CP_GFX_MQD_CONTROL`, `CP_GFX_HQD_QUANTUM` and `CP_RB_DOORBELL_CONTROL` under the queue's selection before writing the MQD. |
| **No doorbell range for MQD graphics rings.** | The document gives `CP_RB_DOORBELL_RANGE_LOWER/UPPER` only for the legacy path; the MQD path writes none. |
| **Graphics ring size.** | A 1024-word graphics ring cannot hold the clear-state stream (about 950 words) with the 256-word padding; the tests use 2048-word graphics rings and `start` pads to the ring end first when the stream would wrap. |
| **Write-pointer poll address** | is written masked `& ~3` (dword aligned); Navi2x.Packets.md 3.1 names the field [31:3]. With an 8-byte write-back slot both agree. |
| **Clear-state submission on ring 0** | builds the stream in place in the ring (pads to the end first when it would wrap). |
| **RLC_PG_DELAY_3.** | The KernelRegisters companion gives `CGCG_ACTIVE_BEFORE_CGPG` [7:0], Navi2x.md 15.4 says the APU RLC reads 16 bits; the code writes the whole register as `0x4E20`. |
| **Display watermark ranges (from the reference; DisplayCore.md 15.1 and FirmwarePspSmu.md give the messages, not the values).** | DCN 3.0 dGPU: set A (clock range), C (dummy p-state) and D (MALL) cover DCEFCLK 0..0xFFFF MHz and UCLK from the lowest DPM level (GetDpmFreqByIndex(UCLK, 0)) to 0xFFFF; set B is unused. The table is Sienna Cichlid's WatermarksExternal_t (128 bytes: WatermarkRow[2][4] of 12 bytes, rows [WM_DCEFCLK][set] with WmSetting = set and Flags = the kind) and TABLE_WATERMARKS = 1. A level above 0xFFFF MHz is refused. |
| **The PSP version the DMCUB is told (taken from the reference).** | DisplayCore.md 8.1 step 7 writes "PSP version & 0x001100FF" into DMCUB_SCRATCH15 without saying which version; the reference passes the sOS firmware version. `AmdNavi2xPspBlock::psp_version()` gives the sOS FW_VERSION answer (`file_versions()`, the header version of a v1 container or the sOS descriptor's of a v2 one). |
| **The DMCUB buffer is not HDP-flushed after DisplayCore fills it.** | DisplayCore's `AmdDisplayDmub::start` copies the windows (inst_const, bss, the VBIOS) and releases the DMCUB in one call, with no hook between the two; the CPU writes go through BAR 0 and the HDP (9.4). The watermark table, which the unit fills itself, is flushed before the PMFW reads it. Integration request R14 asks DisplayCore for the hook. |
| **The display needs the VBIOS's display tables.** | `build_display` refuses the start ("display tables refused") when dce_info or displayobjectinfo is missing or malformed: without them the DCCG reference and the board's links are unknown. Every atomfirmware VBIOS of a discrete GC 10.3 board carries both (AtomBios.md 12.5, 12.16). |
| **The display block is left out on DCN 3.0.2 / 3.0.3.** | DisplayCore's bring-up refuses them on its own register tables (R13); including the block would stop the whole device start on Navi 23 / 24. The display stays as the firmware left it there, and the other blocks start. With R13 applied, `build_display` takes those versions too (one condition). |
| **Display start readings (no hardware check).** | Audio (7.2 step 9) writes nothing at start-up: every endpoint register of 12.11 is programmed per stream. setdceclock is used for DISPCLK only; the document gives no reference-source flag for DPREFCLK, so that request is refused (BadArgument). setpixelclock's encoder object is the displayobject.h UNIPHY id of the PHY pair. No DCN 3.0 boot option of 8.1 step 6 applies (they are DCN 3.1+ and 3.5+). The HPD pins are enabled after the bring-up (its `hpd_pins` = 0) so each gets its connector's debounce first. |
| **Implementable parts not yet written** | (cause: not reached by the passes so far, not a hardware or document limit; the unit offers no such interface instead of a partial one): the rest of the display (I1: mode set and `display()`, the APU display of DCN 3.0.1 / 3.1.x, eDP panels), the 3D device (H8: `graphics_device()` over GcnShaderIsa, K3; the section 16 rules and 11.x emitters have no caller), the upper video device (I2 rest: `video_codec()` over VideoCodecs, also blocked by R11, and the VF VCN through MMSCH of VideoCodecs.md 7.10), the user-memory side of 15.7 (J5 rest, after H8), and a test of a whole successful device start (L3 rest: needs a board model with PSP, PMFW, hub, CP and SDMA responders behind one BAR and the GART). |
| **VCN forced halt readings (no hardware check).** | 15.4 lists the halt's writes only as part of the waited stop; the forced halt writes steps 3 to 6 without the waits and adds VCPU_DIS and BLK_RST (VCN 4's additions, which VideoCodecs' 3.0 stop writes too). With DPG it clears `NJ_PAUSE_DPG_REQ` and `UVD_PG_MODE` (and STALL_DPG_POWER_UP) before the halt so that the firmware's dynamic power-up does not undo it; the document gives no forced DPG stop. A JPEG 3.0 decoder that refused its stop is held by its JMI soft reset, which the refused stop had already written. |
| **GC block readings (wave 2c pass 1, no hardware check):** | the teardown and S3 suspend do not stop the RLC (7.6 gives the stop as a primitive but neither 7.3 nor 15.7 puts it in the shutdown; the PSP-loaded RLC is the firmware's); an IB test that fails fails the block's hardware init like a ring test (18 item 8: every ring is tested before the device is used); the clear-state buffer is in VRAM (7.6 does not say where; the RLC reads it like the cleaner shader of 7.10, which is VRAM); the cleaner shader and the clear-state buffer are written again at every hardware init (VRAM is not kept across S3); the S0ix GFXOFF vote of 15.7 step 1 is taken back on resume only when power gating was off before (the reference's request count is not described); "GFXOFF is going to be used" (7.6) is read as "a GFXOFF vote (the SMU) is attached and the function is not a VF"; legacy graphics rings also use their doorbells (7.7 step 3 allows both). The end-of-pipe enables are turned on once the IB tests passed (the tests poll their fences). |
| **Bring-up platform steps with nothing of their own on GFX10.3** | (L1): `allocate_firmware_buffer` (the PSP block stages its own buffer in `AmdNavi2xPsp::init`), `finish_init` (no XGMI; RAS data, schedulers and SDMA copy functions belong to later blocks) and `restore_partition_mode` (no compute partitions before GC 9.4.3) return success without writing anything; `load_smu_firmware` is never called while the PSP block is absent and refuses if it were. COMMON has no clock gating: 15.3 lists no BIF MGCG/LS for any GFX10.3 chip. The IB pools are allocated as AmdgpuCore.md 7.3 step 2 says but have no user until the GC and SDMA blocks join (L2). |
| **GART after S3.** | The GART table lives in VRAM; a resume other than S0ix writes every entry back from the record of live GTT buffers. Contents of VRAM buffers are not saved across a suspend (their owners re-create them: the PSP and SMU reload, the rings restart); evicting user VRAM to system memory is part of J5's orchestration. |
| **INFO fields the document does not give:** | `cu_ao_mask` / `cu_ao_bitmap` (which CUs are always on), `ce_ram_size`, the GS table and primitive-buffer depths, `max_gs_waves_per_vgt`, `gc_double_offchip_lds_buf`, and the TCP, SQC, GL1 and GL2 cache sizes (the discovery GC record AmdgpuCore decodes has no such fields, and 17 does not list them) are not set by `info_device_state`; they stay as the caller filled them (0). The CU bitmap index is [SE][SA] (GFX10.3 has at most 4 SEs x 2 SAs, so no SE folds). |
| **Registers 11.x names that the Registers companion does not list:** | `GE_VRS_RATE` is defined from 11.11 (uconfig `0x3098C`, RATE_X [1:0], RATE_Y [5:4]); `COMPUTE_STATIC_THREAD_MGMT_SE0..3` are not written by the preamble (no offset in the companion); `GCR_GENERAL_CNTL` is only named (`kGcrGeneralCntlMmio` = `0x09F80`), nothing writes it. |
| **CMASK image padding (16, waCmaskImageSyncs).** | The document says "CP microcode < 28" without naming the image; the caller passes the version it compares (`cmask_image_allocation_bytes`), the ME microcode version being the natural choice. The section 16 draw rules are decision functions and emitters only: no graphics device calls them yet (H8). |
| **`SET_PREDICATION` and `DISPATCH_TASKMESH` layouts.** | Navi2x.md and its Packets companion give no layout (11.7 gives only the 32-bit predication and zero-count gates). The emitters (`AmdNavi2xDraw`) take the GFX11 layouts of Navi3x.Commands.md, assumed equal on GFX10.3: SET_PREDICATION pred_bool [8], hint [12], pred_op [18:16] (4 = 32-bit Vulkan predication, refused below ME feature 32), continue [31], a 16-byte aligned 48-bit address; DISPATCH_TASKMESH_GFX `0x4D`, DIRECT_ACE `0xAA`, INDIRECT_MULTI_ACE `0xAD` (an indirect count is refused and a zero count skipped where 11.7's MEC gate says zero-count dispatches hang). No microcode has run them. |
| **ACQUIRE_MEM engine select.** | The document gives the 7-dword body but not the position of the engine-select bit; it is written as bit 31 of the first payload dword. Navi1x.md's kernel flush form gives `COHER_SIZE_HI` as `0xFFFFFF`, 11.10 as `0xFF`; the field is [7:0], so `0xFF` is written. |
| **RB+ reads-destination rule.** | The factors that make a blend read the destination are taken as DST_ALPHA, 1-DST_ALPHA, DST_COLOR and 1-DST_COLOR (so SRC_ALPHA_SATURATE's own rule is reachable); holes get no opt-disable bits and unused slots are blend-disabled. |
| **`DB_RMI_L2_CACHE_CONTROL` ZPCPSD policy** | is left 0 (LRU): 11.5 does not name it among the stream/NOA surfaces. |
| **Readings of 11.1-11.3 (no hardware check):** | the minimum good CUs per SA is taken over the active SAs only; the off-chip work-group count uses that minimum and all SEs; the NGG/legacy `VGT_FLUSH` is Navi 21 only; NGG padding comes from the caller's scratch LDS; late allocation's CU_EN goes to `SPI_SHADER_PGM_RSRC3_GS`. |
| **Ray-tracing node layouts.** | Box and triangle node dword positions are written as 11.10 gives them; no shader has traversed them. |
| **GcnShaderIsa in the ray-tracing test only.** | The unit uses GcnShaderIsa's operand and instruction types (headers only, no link dependency), so it does not list it under `needs`; AmdNavi2xRayTracingTest links the assembler (and the GCN/RDNA3 compiler sources its shader back end refers to) explicitly to check the encoding. |
| **The bus window (a reading of AmdgpuCore.md 9.2).** | VideoCodecs' `AmdVideoRing` allocates its rings and fence slots itself and gives the engines their bus addresses, while VMID 0 of GC 10.3 reaches system memory only through the GART (no AGP aperture in 9.2's placement). `place_bus_window` therefore opens an identity AGP aperture (`AGP_BASE` 0, `AGP_BOT` 0, `AGP_TOP` just below VRAM in 16 MiB units, at least 4 GiB) and moves the GART above VRAM where best fit had put it below, which departs from step 3's "larger gap" rule. A ring above the window is refused at software init (`kBusWindow`). A hardware run checks that the engines reach the rings this way; R11 asks VideoCodecs for the cleaner path (rings from the family unit's GTT). |
| **The SMU's VCN and JPEG power messages (from the reference, Navi2x.md 13 and FirmwarePspSmu.md name the messages only).** | Sienna Cichlid (Navi 21-24): `PowerUpVcn` / `PowerDownVcn` with argument `0x10000 x instance`, `PowerUpJpeg` / `PowerDownJpeg` with 0, sent only while the MM_DPM_PG feature is enabled (otherwise the PMFW keeps the engines powered and nothing is sent). Van Gogh, Yellow Carp and 13.0.5: argument 0 for every instance, no feature gate. |
| **The Steam Deck quirk's source string.** | 13 names the firmware versions F7A0113 / F7A0114; that they are the SMBIOS BIOS version string (type 0) of the Steam Deck with VCN 3.0.2 is from the reference. `vcn_indirect_sram(chip, vcn, string)` takes the string; the device has no SMBIOS access yet, so it does not pass one (the indirect SRAM stays on, I2). |
| **VCN clock gating.** | VCN 3.0's medium-grain clock gating is the dynamic mode the start programs from the MGCG flag and the stop's re-gating; the block records `set_clock_gating` and has no separate late step (as VideoCodecs' sequences have none). |
| **Encoder interface for the encode IB test.** | The session create / close IBs are sent only when the firmware word reports an encoder interface (VideoCodecs.md 8.3); old-format firmware gets the ring tests only. |
| **loongarch64 compile notes.** | The loongarch64 compiler prints "triple-implied ABI conflicts with provided target-abi 'lp64s'" for every compile; it comes from the kernel's flags for that architecture, not from the unit's code (other units show the same). |
| **INFO facts looked up in the reference (pass 6, not in the document).** | GDS of GC 10.3: 64 KiB, 64 GWS, 16 OA (gfx10 GDS init). The READ_MMR_REG list matches Navi1x.md 11.11; the reference marks none of its entries as read per shader engine, so the request's SE / SA selection selects nothing. Sensors of the Sienna Cichlid class: GPU_TEMP is the edge temperature (the reference's GPU_TEMP and EDGE_TEMP are one value); GFX_SCLK is AverageGfxclkFrequencyPostDs at most 15 % busy, PreDs above; GFX_MCLK is CurrClock[PPCLK_UCLK]; GPU_AVG_POWER is AverageSocketPower in watts; VDDGFX is the SVI telemetry register; VDDNB and GPU_INPUT_POWER are not reported. The stable pstate clocks are 1825 / 1000 MHz (MP1 11.0.7, 11.0.11), 1950 / 676 (11.0.12), 2200 / 1000 (11.0.13); the peaks are the highest DPM levels. JPEG takes the VCN's version on these chips. A Navi2x.md section 17 table would make these document facts. |
| **APU INFO sensors (the field choices are from the reference's read_sensor of vangogh, yellow_carp and smu_v13_0_5; FirmwarePspSmu.md has the layouts, not which field answers which sensor).** | Van Gogh: GfxclkFrequency, MemclkFrequency, GfxTemperature / 100 x 1000, GfxActivity / 100 in the legacy table but as it stands in the current one, CurrentSocketPower (legacy) or Average.CurrentSocketPower (current) as the average power, Current.CurrentSocketPower as the input power, Voltage[2] VDDGFX, Voltage[1] VDDNB. Yellow Carp class and 13.0.5: the same clocks and temperature, GfxActivity / 100, CurrentSocketPower as the input power only (no average power: the INFO query falls back to it), Voltage[0] VDDGFX, Voltage[1] VDDNB. The powers are taken as milliwatts (the reference passes them unscaled to a query that divides by 1000). One departure: on Van Gogh's legacy table the reference answers GPU_INPUT_POWER with UINT_MAX (no such field, read as success); the unit answers EINVAL instead of a value that is not a reading. The APUs keep no pstate table (the reference's APU back ends fill none), so the four pstate sensors answer 0 as the reference does. No APU has been read. |
| **DEV_INFO PCI Express masks (the rule is from the reference; Navi2x.md 17 names the fields only).** | The CAIL masks combine the link device's capabilities (the GPU, or the upstream port of the board's ATI switch: an ATI downstream port above the GPU under an ATI or AMD upstream port) with its link partner's (the port above). A function with no bridge above it reports the defaults (platform gen 1-2, ASIC gen 1-3; platform x1/x2/x4/x8/x16, no ASIC width); an unreadable side gets ASIC gen 1-3 / platform gen 1-2 and x1/x2/x4/x8/x16. Departures: the reference uses the slowest current link speed on the path to the root instead of the partner's capability on hosts where it turns dynamic link switching off (some Intel CPUs; the unit does not know the host CPU and always takes the partner); a 64 GT/s capability counts as gen 5 here where the reference's chain falls through to gen 1; a passed-through function on the root bus is treated like an APU (the unit has no passthrough flag). The parent is found by scanning `IPciBus`'s functions for the bridge whose secondary bus is the child's (AmdgpuCore's `parent_bridge` is private). |
| **FW_VERSION values (taken from the reference; the document gives the query, not where each number comes from).** | PSP v1 files (ASD, TOC, CAP, a v1 sOS): version = the header's ucode_version, feature = the first dword after the common header; the v2 sOS descriptor and the TA descriptors: version = feature = the descriptor's fw_version; DMCUB: the header's version, feature 0; SMC from the running PMFW. `AmdNavi2xPsp::file_versions()` builds them; the TAs not in the container (XGMI and secure display on most chips) and MES / UVD stay 0. |

## Integration requests

### R14: an HDP flush hook in DisplayCore's DMCUB start

- File: src/Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayDmub.hpp / .cpp (`DmubStartParams`, `AmdDisplayDmub::start`).
- Change: an optional callback (for example `void (*flush)(void*)` with a context pointer, or a small interface) called after the
  windows are filled (8.1 steps 1 to 3) and before the DMCUB is released.
- Why: the buffer is in VRAM, written by the CPU through BAR 0; the HDP's write path must be flushed before the DMCUB reads it (Navi2x.md
  9.4). The family unit has the flush (`IFwMemory::hdp_flush`), DisplayCore does not.
- Without it: the DMCUB is released right after the copy; on hardware the first instructions could be read before the HDP drained.
  The unit passes `AmdNavi2xDisplayBlock`'s flush to the engine for the watermark table already (`DisplayEngineSetup::flush`).

### R13: DisplayCore's DCN 3.0.2 and 3.0.3 register tables

- File: src/Hardware/GraphicsProcessingUnit/AMD/DisplayCore (generate_registers.py / AmdDisplayRegisterTables.cpp, AmdDisplayInit.cpp).
- Change: (a) the DCN 3.0.2 table lists six `HUBP{n}_DCHUBP_CNTL` instances while 3.0.2 has five pipes (five DPP, MPCC, OPP and OTG
  instances); `AmdDisplayInit::reset_pipes` takes the pipe count from `DCHUBP_CNTL` and fails at DPP 5 with MissingRegister. Either the
  table drops HUBP 5 or reset_pipes takes the smaller of the HUBP and DPP counts. (b) the DCN 3.0.3 table has no `DC_IP_REQUEST_CNTL` and
  no `DOMAIN{n}_PG_*` registers, and `allow_power_gating` returns MissingRegister when they are absent; it should skip power gating
  where the version has none (as `gate()` already does per domain).
- Why: with them, `AmdNavi2xDisplayEngine` starts Navi 23 / 24 (Beige Goby) displays as it starts Navi 21 / 22 ones.
- Without it: the engine's start on those chips fails at the bring-up step with MissingRegister and leaves the hardware quiet
  (AmdNavi2xDisplayEngineTest `test_other_dcn30_versions`, which then needs its expectation changed to a successful start), so
  `AmdNavi2xEngines::build_display` leaves the display block out on Navi 23 / 24 (one version check to drop once R13 is in).

### R12: the SMBIOS BIOS version for the units

- File: src/Hardware/Driver/DriverRegistry.hpp (`DriverServices`) and the driver host that fills it.
- Change: a `const SmbiosInfo* smbios` (src/Hardware/Firmware/Smbios.hpp, what `system_smbios()` returns) in `DriverServices`.
- Why: Navi2x.md 13 / 16 turn the VCN's indirect SRAM off on the Steam Deck system firmware F7A0113 and F7A0114; the unit cannot reach
  `system_smbios()` (contract 3: no globals). With it, `AmdNavi2xDevice` sets `EnginesConfig::system_firmware_version` from
  `smbios->bios_version`, and `vcn_indirect_sram` (tested in AmdNavi2xVcnBlockTest) does the rest.
- Without it: indirect SRAM stays on, which the document says fails to probe the VCN on those two firmware versions only.

### R11: VideoCodecs as a dependency of the family units

- `needs: src/Hardware/VideoCodec/AMD/VideoCodecs` is the right manifest line for the VCN block, but `@needs` then links all 46
  sources of the AmdVideo library into every test of the unit, and `AmdVideoCodecDevice.cpp`, the bridges and the encode sessions
  need the software codecs, `VideoFrameBuffer` and `crypto::Hasher`, which no unit provides (the link fails with 92 undefined
  symbols; `--gc-sections` does not help). Until one of these exists the manifest names the 17 library sources the block uses in each
  `test:` line instead of the `needs` line, and the kernel link needs AmdVideo in `Units.list` (Navi1x and R600R700 need it already):
  (a) VideoCodecs splits the codec device, bridges and sessions into a unit of their own (or its manifest gains their non-unit
  sources), or (b) `scripts/driver_units.py` gets a test group for a single needed unit. Then the unit adds the `needs` line and the
  tests go back to `@unit @needs @driver`.
- `AmdVideoRing::init` allocates its ring and fence memory and hands the engines bus addresses; a variant taking a ring buffer and
  fence slot that the family unit allocated (GTT, GART-mapped, with its MC address) would let the unit drop the bus window (open gaps).

### R10: the message address of an allocated MSI line

`driver::IInterruptLines::allocate_message_line` returns the line number and the vector; programming PCI MSI (`PciMsi::enable`) also
needs the message address (x86: `0xFEE00000 | apic_id << 12`; ARM: the GIC ITS doorbell; RISC-V: the IMSIC page). A `MessageLine`
field with the address and data to program would let `AmdNavi2xEngines` set `BringUpConfig::msi = true` (L4). Until then the IH uses
the legacy-line path, which is correct but slower.

The unit builds and passes `scripts/driver-unit-check.sh` without any of these applied.

### R1: call `register_amd_navi2x` from the driver host
- File: the driver host's GPU registration list (where the other GPU units' `register:` functions are called; the manifest's
  `register:` line names it).
- Change: call `hardware::amd_navi2x::register_amd_navi2x(registry)` with the other GPU units, and link the unit's sources together
  with its `needs` units `AmdgpuCore`, `FirmwarePspSmu` and `AmdAtom` (AtomBios) wherever AmdNavi2x is linked.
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

### R8: ACPI and the platform ROM for the VBIOS sources
- File: src/Hardware/Driver/DriverRegistry.hpp (`DriverServices`).
- Change: a service that evaluates a device's ACPI method with integer arguments and returns its buffer (ATRM), finds an ACPI table by
  signature (VFCT), and hands over the ROM image the boot firmware kept for a PCI function (the UEFI PCI I/O `RomImage`).
- Why: AtomBios.md 7.1.1 puts ATRM and VFCT before the VRAM copy, and on laptops with a switchable GPU they are the only source.
- Without it: `AmdNavi2xVbiosSources` reads nothing for those three sources and the next one is tried; AmdNavi2xVbiosTest covers it.

### R9: an out-of-memory status in FirmwarePspSmu's `SmuStatus`
- File: src/Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmu.hpp (`SmuStatus`).
- Change: add `OutOfMemory`.
- Why: `AmdNavi2xSmu::setup_driver_table` cannot allocate the driver table and has no status that says so.
- Without it: it returns `InvalidArgument` for that case, the nearest existing status; callers treat any non-Ok answer as a failed
  bring-up, so nothing proceeds on the missing table.

Test models used unchanged from other units: DisplayCore's `tests/FakeAmdDisplayDmub.hpp`, `tests/FakeAmdDisplaySmu.hpp` and `tests/FakeAmdDisplayVbios.hpp`; `tests/RegisterModel.hpp`; VideoCodecs' `tests/FakeAmdVideoRingDevice.hpp` (the ring front end behind every VCN and JPEG ring); FirmwarePspSmu's `tests/FakeAmdFwGpu.hpp`, `tests/FakeAmdFwSmu.hpp`,
`tests/FakeAmdFwPsp.hpp`; AtomBios's `tests/FakeAmdAtomImage.hpp` (the image builder); AmdgpuCore's `tests/FakeAmdCorePci.hpp`, `tests/FakeAmdCoreDevice.hpp`, `tests/FakeAmdCoreDiscovery.hpp`.
A change of their interface needs a matching change in `tests/FakeAmdNavi2xGpu.hpp` and `tests/FakeAmdNavi2xSmu.hpp`.

## Last check

`scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/AMD/Navi2x --clean` (2026-12-30, review after wave 2 pass 6), one
run over every source and all 36 tests of the manifest, after the review's two edits (`kIhChickenGfx103Index` now taken from the
generated `IH_CHICKEN_Sienna_Cichlid` row with a `static_assert`; the descriptor packers' copy helper takes the word array by
reference instead of a pointer and a count). `generate_tables.py`, run into a scratch folder, reproduces all seven generated headers
byte for byte.

```
compile x86_64: ok (54 sources, 0 warnings)
compile aarch64: ok (54 sources, 0 warnings)
compile riscv64: ok (54 sources, 0 warnings)
compile loongarch64: ok (54 sources, 108 warnings)   (all 108: "triple-implied ABI conflicts with provided target-abi 'lp64s'", the toolchain note of open gaps)
test AmdNavi2x*Test: passed (36 of 36)
driver-unit-check: AmdNavi2x passed
```

ThreadSanitizer (2026-12-30): AmdNavi2xDisplayEngineTest and AmdNavi2xDisplayBlockTest clean (built with the check's flags, ASan /
UBSan replaced by `-fsanitize=thread`, run under `setarch -R`; build/hosttmp/AmdNavi2x/tsan/run.sh).

ThreadSanitizer (2026-12-29): AmdNavi2xInfoDeviceTest, AmdNavi2xGfxTest, AmdNavi2xSmuTest, AmdNavi2xGpuMemoryTest, AmdNavi2xMemoryTest,
AmdNavi2xSdmaTest, AmdNavi2xCpTest and AmdNavi2xVcnBlockTest clean. The first run of AmdNavi2xVcnBlockTest reported a race in the test
model (`FakeVram::hdp_flush` counted flushes of both instances' threads in a plain integer); the count is atomic now.

## How to check

```
python3 -I src/Hardware/GraphicsProcessingUnit/AMD/Navi2x/generate_tables.py   # after a change of a companion
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/AMD/Navi2x --clean
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/AMD/Navi2x --no-compile --test AmdNavi2xCommandTest   # one test
```

The 36 tests are the `test:` lines of `Driver.unit` (tests/AmdNavi2x*Test.cpp). Threaded (several host threads against one object): AmdNavi2xDisplayEngineTest, AmdNavi2xDisplayBlockTest, AmdNavi2xGfxTest,
AmdNavi2xMemoryTest, AmdNavi2xSdmaTest, AmdNavi2xCpTest, AmdNavi2xSmuTest, AmdNavi2xGpuMemoryTest, AmdNavi2xVcnBlockTest and
AmdNavi2xInfoDeviceTest. All ten were also built with `-fsanitize=thread` (the check script's flags with ASan/UBSan replaced, run
under `setarch -R`): eight in the review pass of 2026-12-29, the two display tests on 2026-12-30 (results under "Last check").

On real hardware look first at the boot-log line of the probe (`AmdNavi2xDevice::status()`): it names the engines step that refused
(`EnginesStep`, with the bring-up error or the missing firmware file), then at `AmdNavi2xEngines::info_status()` for the INFO attach.
The unit reaches a kernel image only through R1 (no image registers it yet).
