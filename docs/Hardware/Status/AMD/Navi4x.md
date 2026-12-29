# AMD Navi 4x (GC 12.0.0 Navi 44, GC 12.0.1 Navi 48; RDNA 4): state of the driver unit

The unit `src/Hardware/GraphicsProcessingUnit/AMD/Navi4x` (manifest `Driver.unit`, name `AmdNavi4x`, namespace
`hardware::amd_navi4x`, built for every architecture) is written from [docs/Hardware/AMD/Navi4x.md](../../AMD/Navi4x.md) and its
companions. It needs the wave 1 units AmdgpuCore (discovery table, IP versions, firmware-name type), FirmwarePspSmu (common and
graphics v2 firmware headers) and AtomBios (VBIOS fetch, image, interpreter, ASIC_Init). Navi3x (same wave) is used only through its document.

Pass 1 built the bottom of the stack: the generated register table (every register of the KernelRegisters companion plus the PCIE_LC
registers of 15.3) and the IMU register RAM table, identification, firmware names and feature gates, the firmware parsers, register
access by (block, segment, index) with the RSMU path beyond the window, the banked selections, RLC safe mode, SMUIO, and the register
sequences of the GFX bring-up (7.3, 7.6, 8.3, 8.4, 8.5), NBIF/HDP/PCIE (4, 6.5, 7.1, 7.2, 14.2 step 2, 15.3). Pass 2 added the debugger wave reads and the user-readable register list (6.4, 15.6), memory management (9.1-9.5: VRAM and
GART placement, the GART in the frame-buffer aperture, both hubs, the engine 17 flush, faults, per-process page tables) and the
interrupt handler (14.1-14.3 on top of `amd_core::AmdCoreIh`). Pass 3 added the device instance and its registration (checklist B1,
B2: BARs, discovery, identification, the 7.1 reset inputs; the unit now has a `register:` line), the doorbell aperture enable (C3),
the device-info facts for the user interface (H7, part), the clear-state buffer (F10) and the queue descriptors (G2). Pass 4 added the firmware placement of the two non-PSP load paths (F13 direct load of PFP, ME, MEC, MES and SDMA;
F14 the RLC backdoor autoload buffer) and the SDMA kernel rings (H1: 7.5 queue 0 on both engines, stop, idle, soft reset, the ring in
GART-mapped system memory, the ring, indirect-buffer and preemption sequences of 10.6/10.7). Pass 5 added the command-processor
queues (`AmdNavi4xCp`): the kernel queues without MES (F16: the KIQ on the MEC and graphics ring 0 through CP_RB0), the MES pipe
sequences and both MES pipes brought up as 7.4 orders them with and without the unified firmware (G1), MES submission and the KIQ
packets on top of amd_core's MES and KIQ (G3), and the PM4 kernel rings with their framing, fences, ring and indirect-buffer tests
(G4). Pass 6 added the queue and pipe recovery of 15.4 (`AmdNavi4xReset`, and the SDMA form in `AmdNavi4xSdma`): the five register
forms inside RLC safe mode, the MES RESET message for kernel rings, the descriptor restored from a saved copy with the ring cleared, the
ring mapped again and tested; and the compute-unit bitmap of DEV_INFO from the 7.6 topology (H7, part). A review pass added the SDMA 7.0 packet forms that amd_core's SDMA 6 writer cannot emit (10.6/13.3: the 8-dword copy with the compression dword, the fill with "compress", PTEPDE GEN, GCR) and `submit_words` to put them on a kernel ring. Pass 7 added the PSP load path (F1, `AmdNavi4xPsp`): the amd_fw device of the unit
(segments, SMN, HDP flush, GTT buffers at any power-of-two alignment through the GART), the GC 12 images in the firmware buffer with their
microcode IDs, the 14.0.5 TOC file, the file set of 8.1, and the whole FirmwarePspSmu v14 load (bootloader, ring, reservation queries,
LOAD_TOC, every LOAD_IP_FW, AUTOLOAD_RLC), suspend, resume and stop. Pass 8 (wave 2c) joined the pieces into the bring-up (F15, `AmdNavi4xEngines`): one call per load path (PSP,
RLC backdoor autoload, direct load) that brings up the common blocks, GART, IH, PSP, the graphics core (7.3 steps 1-11), MES, the kernel
graphics ring and up to four compute rings (mapped through MES and tested), both SDMA engines and clock gating, in the 7.2 order, with
its exact reverse and every failure undone; end-of-pipe interrupts complete the fences of the ring they name; 15.5 suspend and resume of
every block (H4b) with the GART table kept across the loss of video memory and the 7.1 S3 check. `start()` now runs it with the files
of the firmware source (contract 12: a missing file fails start() and names it) and, on x86-64, attaches an MSI to the IH; the video BIOS
and the reset (B4), display and video (H6) and the 3D interface (H7b) are still open. Implementation pass 2 of wave 2 added
LSDMA 7.0 (13.2: the PIO copy and fill cut into 26-bit pieces, memory power with the other 15.1 gating; `AmdNavi4xLsdma`) and the 15.8
memory error reporting (`AmdNavi4xRas`: the RAS decision, the UMC 8.14 counters through SMN with their init and query, the DF ECC
interrupt running the query, the ATHUB fatal-error event checked after every IH pass); SMN moved into `AmdNavi4xMmio` so that the PSP
device and the UMC share one lock on the index/data pair. Implementation pass 3 added the SMU (F2, `AmdNavi4xSmu`): FirmwarePspSmu's
swsmu start (7.3 steps 2-12) on MP1 14.0.2/14.0.3 with the 15.7 tables in video memory, the combined power-play table read and parsed
(`AmdNavi4xSmuTables.hpp`, generated from Navi4x.SmuInterface.md), the DPM tables of seven clocks, THM 14.0.2 thermal range, cached
metrics (the device's `temperature_millicelsius()`), the 15.10 suspend, resume, unload and the mode-1 reset message; it is step 5 of the
bring-up, and power management on the direct and backdoor paths now runs when the PSP already started the PMFW. Implementation pass 4
added the video BIOS and the mode-1 reset of 7.1 / 15.4 (B4, `AmdNavi4xVbios`, on the wave 1 AtomBios unit): the VBIOS is read before
every bring-up, and a card whose security OS is alive is reset through the SMU debug mailbox and posted by ASIC_Init before the bring-up.
Implementation pass 5 added the INFO answers of section 17 (H7b, `AmdNavi4xInfo`, the device's `amd_core::IAmdInfoDevice` from
`AmdNavi4xDevice::info()`): blocks and rings, every firmware version, memory with the kernel's pinned buffers, DEV_INFO with the counter
clock, DPM range and memory type of the video BIOS, the SENSOR readings of the 15.7 metrics table (`AmdNavi4xSmu::metric`,
`pstate_clocks`, offsets generated from Navi4x.SmuInterface.md), READ_MMR_REG, VBIOS, RAS, the 13.1 codec table and the VRAM-lost
counter; every start, stop, suspend, resume and query now takes one life-cycle lock. Implementation pass 6 added the 15.9 detection of an
SR-IOV virtual function (H5c, part): `RCC_IOV_FUNC_IDENTIFIER` read through `amd_core::detect_virtualization` into the device facts and
DEV_INFO's `sriov_vf` / `passthrough`; a VF is identified only (no VBIOS read, no 7.1 reset, no engines, no S3 check), since the VF
bring-up itself is still open.
**Nothing has run on hardware or in QEMU** (QEMU has no Navi 4x model). The tests compare the code with a register model
written from the same document, so they show agreement with the document, not with silicon.

## Parts

| Section of the document | File | Host test | State |
|---|---|---|---|
| KernelRegisters companion (584 rows, 9 blocks) + 15.3 PCIE_LC (6) | `AmdNavi4xRegisters.hpp` (generated by `generate_registers.py`) | all | complete |
| 8.5 IMU register RAM (77 entries) | `AmdNavi4xTables.hpp` (generated by `generate_registers.py` from the 8.5 table) | AmdNavi4xImuTest | complete |
| 1 identification, 3 limits, 8.1 names, kicker rule, feature gates | `AmdNavi4xIdentify.hpp/.cpp` | AmdNavi4xIdentifyTest | complete |
| 8.1 headers: RS64 (gfx v2.0), MES v1.0, IMU v1.0, SDMA v3.0, RLC v2.0-2.2 | `AmdNavi4xFirmware.hpp/.cpp` | AmdNavi4xFirmwareTest (truncation, bit flips) | complete |
| 4 register addressing, RSMU; 6.1 GRBM_GFX_CNTL; 6.2 GRBM_GFX_INDEX; 6.3 safe mode; 6.6 SMUIO; 6.8 time-outs | `AmdNavi4xMmio.hpp/.cpp` | AmdNavi4xMmioTest (threads) | complete |
| 4 doorbell layout | `AmdNavi4xDoorbell.hpp` | AmdNavi4xNbifTest, AmdNavi4xGfxTest | complete |
| 7.3 steps 2-5, 7, 11; 7.3.1; 7.3.2 steps 1, 3-5; 7.6; 8.3 start addresses; 15.1 graphics clock gating | `AmdNavi4xGfx.hpp/.cpp` | AmdNavi4xGfxTest | register sequences complete (callers in checklist F) |
| 4 S2A doorbell routing, HDP remap/flush, self-ring; 6.5 HDP power; 7.1 SOS check; 7.2 strap; 14.2 step 2; 15.3 ASPM | `AmdNavi4xNbif.hpp/.cpp` | AmdNavi4xNbifTest | complete against the model |
| 8.3 IMU and RLC direct load, 8.4 steps 4-5, 8.5 | `AmdNavi4xImu.hpp/.cpp` | AmdNavi4xImuTest | complete against the model |
| 6.4 SQ_IND_INDEX/DATA wave reads; 15.6 user-readable registers (READ_MMR_REG source) | `AmdNavi4xDebug.hpp/.cpp` | AmdNavi4xDebugTest (threads) | complete against the model |
| 9.3 hub enable/disable (GFXHUB 12.0, MMHUB 4.1.0), 9.4 engine 17 flush, 9.5 fault status and client names, 15.1 MMHUB/ATHUB gating, IH VMID-PASID table | `AmdNavi4xVmHub.hpp/.cpp` | AmdNavi4xMemoryTest (threads) | complete against the model |
| 9.1 VRAM location and plan, 9.2 GART and page-table format, VRAM allocator, per-process address spaces | `AmdNavi4xMemory.hpp/.cpp` | AmdNavi4xMemoryTest (allocation failure at every index) | complete against the model |
| 14.1-14.3 IH rings 0 and 1, NBIF steps, dispatch to an `IAmdNavi4xIrqSink`, interrupt line or polling, suspend/resume; 15.1 IH clock gating | `AmdNavi4xInterrupts.hpp/.cpp` | AmdNavi4xInterruptsTest | complete against the model |
| 2, 7.1 inputs, 17 device facts: BAR sizing and mapping, discovery, identification, S3 resume check; the bring-up from `start()`, MSI on x86-64, suspend/resume of the engines | `AmdNavi4xDevice.hpp/.cpp` | AmdNavi4xDeviceTest (every start error, allocation failure at every index, the whole bring-up against the card model, a missing file named, suspend/resume, a security OS alive across the sleep) | complete against the model |
| 7.2 order, 7.3 steps 1-11 per load path, 7.4 in place, 7.5, 15.1 gating, 15.5 suspend/resume, 14.3 end-of-pipe routing to the rings' fences | `AmdNavi4xEngines.hpp/.cpp` | AmdNavi4xEnginesTest (the three load paths, unified and separate MES, every missing file named, a bad file, refused configurations, a failure in every block undone, allocation failure at every point, suspend/resume with the GART table lost, reset needed on resume, interrupts serviced while two threads submit) | complete against the model |
| 18.1 registration: three device ids, the AMD display class with a discovery check | `AmdNavi4xRegistration.cpp` | AmdNavi4xDeviceTest (through `DriverHost`) | complete |
| 7.3.3 clear-state buffer (6 extents, 62 registers) | `AmdNavi4xClearStateTables.hpp` (generated from Structures.md section 5), `AmdNavi4xClearState.hpp/.cpp` | AmdNavi4xClearStateTest | complete against the model |
| 10.3 queue descriptors (v12 gfx, compute, SDMA) | `AmdNavi4xMqdTables.hpp` (generated from Structures.md section 1), `AmdNavi4xMqd.hpp/.cpp` | AmdNavi4xMqdTest (every refusal) | complete |
| 8.3 direct load (PFP, ME, MEC, MES, SDMA: VRAM placement and register sequences), 8.4 backdoor autoload (TOC, buffer size, copies, TOC dword, boot loader, start with and without DPM) | `AmdNavi4xUcode.hpp/.cpp` | AmdNavi4xUcodeTest (every cache poll timing out, buffers given back on every failure, TOC truncation and bit flips) | complete against the model (callers in F15) |
| 7.5 SDMA queue 0, stop, idle, soft reset, trap; 10.1 SDMA ring advance; 10.6 preemption; 10.7 SDMA ring and IB tests | `AmdNavi4xSdma.hpp/.cpp` | AmdNavi4xSdmaTest (a fake engine executing NOP/WRITE/INDIRECT/FENCE, wrap-around, full ring, threads) | complete against the model (called from the bring-up in F15) |
| 7.3.4 KIQ on the MEC and graphics ring 0 without a queue manager; 7.4 MES pipes (disable, start addresses, enable, KIQ pipe HQD, version, unmapped and aggregated doorbells, scheduler stop, the whole bring-up with SET_HW_RSRC(_1), the scheduler queue mapping and the status query); 10.1/10.2 PM4 kernel rings (256-dword padding, shadow and 64-bit doorbell, RELEASE_MEM and KIQ fences); 10.3 ring descriptors; 10.4 MES commands; 10.5 MAP/UNMAP_QUEUES; 10.7 ring and IB tests | `AmdNavi4xCp.hpp/.cpp` | AmdNavi4xCpTest (fake CP and MES engines reading the rings through the unit's GART, every refused configuration, allocation failure at every point, a failed and a silent MES, threads) | complete against the model (called from the bring-up in F15) |
| 15.4 queue and pipe resets (compute, graphics, SDMA queue; graphics and compute pipe), recovery of kernel rings (register form or MES RESET, restore from the saved descriptor, remap, ring test) | `AmdNavi4xReset.hpp/.cpp`, `AmdNavi4xResetStatus.hpp`, SDMA in `AmdNavi4xSdma.hpp/.cpp`, `AmdNavi4xCpRing::restore_after_reset`, `AmdNavi4xMes::reset_kernel_ring` | AmdNavi4xResetTest (every poll timing out, the mutex busy and stuck, every refusal, safe mode refused, MES too old and failing), AmdNavi4xSdmaTest | complete against the model |
| 10.6 / 13.3 SDMA 7.0 packet forms: 8-dword linear copy with CPV and the compression-control dword (DCC moves), constant fill with "compress", PTEPDE GEN, GCR request (the full flush), runs cut at 2^30 bytes; `AmdNavi4xSdmaRing::submit_words` puts them on a ring | `AmdNavi4xSdmaPackets.hpp/.cpp`, `AmdNavi4xSdma.cpp` | AmdNavi4xSdmaTest (every field, every refusal, a fake engine executing them, padding, wrap-around, full ring) | complete against the model |
| 7.2 step 4, 8.1, 8.2: PSP load on MP0 14.0.2/3/5 through FirmwarePspSmu's v14 `AmdFwPsp` / `AmdFwPspLoader`; amd_fw device of the unit; GC 12 microcode IDs in the firmware buffer (8.6.1); 14.0.5 TOC file; the PSP file set (kicker, unified MES, optional TA) | `AmdNavi4xPsp.hpp/.cpp` | AmdNavi4xPspTest (a PSP model reading the unit's GART: stages, ring, commands and the image bytes each LOAD_IP_FW points at; every missing image; refused ring; silent bootloader; command warnings; allocation failure at every point; 14.0.5 TOC truncation and bit flips) | complete against the model (called from the bring-up in F15) |
| 13.2 LSDMA 7.0 PIO copy and constant fill (pieces of at most 0x3FFFFFC bytes, PIO_CONTROL 0, idle and FIFO-empty polls, every error bit), 15.1 LSDMA memory power | `AmdNavi4xLsdma.hpp/.cpp` (memory power called by `AmdNavi4xEngines` with the other gating) | AmdNavi4xRasTest (the register sequence, piece splitting, every refusal with nothing written, busy, a piece timing out, each error bit, four threads sharing the engine), AmdNavi4xEnginesTest | complete against the model |
| 15.8 RAS on MP0 14.0.3 bare metal, UMC 8.14 counter init and query through SMN (2 channels per instance, the discovery table's instance count, the strides of 15.8), DF ECC interrupt, ATHUB fatal-error event (enable, check after every IH pass, clear, one reset request) | `AmdNavi4xRas.hpp/.cpp`, `AmdNavi4xEngines` (`ras_up`, `ring_pass_done`), `AmdNavi4xMmio::smn_read32/smn_write32` | AmdNavi4xRasTest (layout refusals, read-then-write-back order, totals, UMC queries and other SMN users on four threads), AmdNavi4xEnginesTest (counters set up in the bring-up, the ECC interrupt queries, the fatal event requests the reset, RAS off by configuration) | complete against the model (the mode-1 reset it requests is B4) |
| 15.7, 15.10, FirmwarePspSmu 7.3 on MP1 14.0.2/14.0.3: PMFW check (MP1 FIRMWARE_FLAGS through SMN), driver/tool/metrics tables in video memory (CPU copies synced at the HDP flush and invalidate), the combined power-play table (TABLE_COMBO_PPTABLE) read and checked (size, structure size, caps, shutdown temperature, overdrive and fan-control masks), PPTable_t sent back, swsmu start with the SCPM and display choices, DPM tables of GFX/SOC/U/F/V/D/DCEF clocks (1-16 levels, fine-grained flag), THM 14.0.2 range (0 to the table's software shutdown), metrics through `AmdFwMetricsReader` cached 1 ms, PrepareMp1ForUnload at stop, no message at suspend (15.10), start again at resume, mode-1 reset through the debug mailbox (1 s wait); 7.2 step 5 in the bring-up | `AmdNavi4xSmu.hpp/.cpp` (`AmdNavi4xSmuDevice`, `parse_powerplay`, `AmdNavi4xSmu`), `AmdNavi4xSmuTables.hpp` (generated), `AmdNavi4xEngines` (`smu_up`, `smu()`), `AmdNavi4xDevice::temperature_millicelsius` | AmdNavi4xSmuTest (message order, tables, upload, DPM tables, thermal registers, metrics cache, every failing message, unsupported MP1, no PMFW, truncated and bit-flipped power-play tables, allocation failures, suspend/resume/mode-1, four threads reading sensors), AmdNavi4xEnginesTest (PSP path, backdoor with DPM, no PMFW, refused features, suspend/resume), AmdNavi4xDeviceTest (temperature) | complete against the model (see open gaps) |
| 17 INFO answers: HW_IP_INFO/COUNT blocks and rings, FW_VERSION of every image (8.1 headers, MES version words, PMFW, PSP sOS/TOC/TA), counters and VRAM_LOST, VRAM_GTT/MEMORY with pinned kernel buffers, GDS zeros, READ_MMR_REG, DEV_INFO (topology, counter clock, DPM range or boot clocks, umc_info memory type and width, TRUNCATE_COORD_MODE), UQ_FW_AREAS, VBIOS, SENSOR (15.7 metrics: clocks with the deep-sleep rule, edge temperature, load, socket power, VDDGFX, stable/peak clocks), RAS_ENABLED_FEATURES, VIDEO_CAPS (13.1) | `AmdNavi4xInfo.hpp/.cpp`, `AmdNavi4xSmu::metric/pstate_clocks`, `AmdNavi4xSmuTables.hpp` (metrics and DriverReportedClocks offsets, generated), `AmdNavi4xVram::usage`, `AmdNavi4xGart::pages_in_use`, `PspVersions` | AmdNavi4xInfoTest (tables, the VBIOS facts with gfx_info and umc_info, an identification-only device, the whole bring-up through `amd_info_ioctl`: FW_VERSION, every sensor and the deep-sleep switch, DEV_INFO bytes, the MMR list, suspend refusing hardware queries, the VRAM-lost counter, four threads querying across suspend/resume, answers after stop) | complete against the model (see open gaps) |
| 17 compute-unit bitmap, active count and backend mask from the 7.6 topology | `fill_cu_info`, `AmdNavi4xDevice::device_state(out, topology)` | AmdNavi4xDeviceTest | complete |
| test model | `tests/FakeAmdNavi4xCp.hpp`: the GART read through the unit's own table; a command processor executing NOP, SET_UCONFIG_REG, WRITE_DATA, RELEASE_MEM, INDIRECT_BUFFER, MAP/UNMAP_QUEUES and checking the 256-dword granule; a MES pipe answering 64-dword frames, RESET included (or failing a chosen opcode with the 10.4 error word) | - | - |
| test model | `tests/FakeAmdNavi4xPsp.hpp`: the MP0 14 PSP on the register model: bootloader (C2PMSG_35/36, sOS sign of life in 81 and 58), KM ring create/destroy (64, 69-71), command frames run on the C2PMSG_67 write (command buffer and fence through the unit's GART, LOAD_TOC sizes the TMR); `tests/FakeAmdNavi4xFirmware.hpp`: made-up RS64, MES, IMU, SDMA, RLC v2.x, SMC, `_sos` v2.0 and 14.0.5 TOC files and a firmware source by name | - | - |
| test model | `tests/FakeAmdNavi4xEngines.hpp`: the whole card for the bring-up (the register answers of every poll, the PSP model, both MES pipes or the KIQ as a PM4 ring, a command processor behind every kernel ring doorbell, an SDMA engine executing NOP/WRITE/INDIRECT/FENCE/TRAP, all through the unit's GART found lazily) and the 8.1 files of a Navi 48 | - | - |
| test model | `tests/FakeAmdNavi4xSmu.hpp`: the MP1 14.0.2 PMFW on the register model: the 14.0.2 message numbers on the resolved mailbox and debug mailbox, FIRMWARE_FLAGS through the SMN pair, table addresses, Smu2Dram of the combined table and metrics into video memory, Dram2Smu of PPTable_t, feature masks, DPM levels, failing and silent messages; a power-play image builder; `FakeNavi4xMachine::attach_smu` | - | model |
| test model | `tests/FakeAmdNavi4xBoard.hpp`: a PCI function (BAR sizing semantics, command register, Resizable BAR capability) with the three BAR windows and a discovery table in VRAM, for the device tests | - | - |
| test model | `tests/FakeAmdNavi4xGpu.hpp`: the 512 KiB register BAR (a `RegisterModel`) with made-up segment bases, three blocks beyond the window, and the RSMU index/data pair modelled with a logged far store; `tests/FakeAmdNavi4xVram.hpp`: the CPU-visible frame-buffer BAR as bounds-checked memory | - | - |

## Checklist

Bring-up order of section 18, with every other section placed where the bring-up needs it. `[x]` done and tested on the host, `[ ]`
open, `[gap]` recorded below as an open gap.

### A. Tables, identification, register access (1, 3, 4, 5, 6, 18.1)

- [x] A1 Generator `generate_registers.py`: every row of Navi4x.KernelRegisters.md (584, count asserted) with fields, the six PCIE_LC
      registers of 15.3, and the 77-entry IMU register RAM list parsed from the 8.5 table (count, names and patches asserted).
- [x] A2 Chip from the GC version (12.0.0 Navi 44, 12.0.1 Navi 48, nothing else), external revision (+0x40 / +0x50) and the user-space
      ranges, silicon revision from `RCC_STRAP0_RCC_DEV0_EPF0_STRAP0`, product names of section 1 ("AMD Unknown" otherwise).
- [x] A3 Section 3 limits (rings, contexts, VMIDs, EOP size, VA and DMA bits, SC FIFO sizes, compute ring count rule).
- [x] A4 Register addressing 4 x (base + index) from the discovery table (`bases_from_discovery`: required blocks named on failure),
      absent blocks read all ones and drop writes, RSMU index/data beyond the window under one lock.
- [x] A5 6.1 GRBM_GFX_CNTL selection (lock held for the whole selection, restored to 0), 6.2 GRBM_GFX_INDEX (restored to
      0xE0000000), both tested with several threads; `IGrbmSelect` adapter for the AmdgpuCore helpers.
- [x] A6 6.3 RLC safe mode (counted, 1 us polls, 100 ms time-out, leave without wait), 6.6 GPU clock counter and ROM reads, 6.8 poll
      helper timed by the `ITimeSource`.
- [x] A7 6.4 SQ_IND_INDEX / SQ_IND_DATA wave register reads (auto-increment, under a GRBM_GFX_INDEX selection).
- [x] A8 15.6 the user-readable register list (for the register-read query of 17): `AmdNavi4xUserRegisters` implements
      `amd_core::IReadMmrSource` (per-engine / per-array selection, refusals touch nothing).

### B. Device, discovery, reset decision (1, 2, 7.1, 18.1-18.2)

- [x] B1 Instance: map BAR 5, BAR 2, BAR 0 through `IPciBus`; locate and read the discovery binary (`amd_core::locate_discovery`,
      `parse_discovery`); confirm GC 12.0.x; build the segment bases; refuse a function that reads all ones; `start()` failure undoes
      everything and names the cause in `status()`.
- [x] B2 Registration (`register_amd_navi4x`, PCI matches for the three device ids of section 1 plus the AMD display class with a
      discovery check, priority over the generic probe). Named ids at priority 1; the class pattern at priority -1 and refused unless
      AmdgpuCore does not know the id and the discovery table says GC 12.0.x.
- [x] B3 7.1 decision inputs: `MPASP_SMN_C2PMSG_81` alive check and the S3 double read 100 ms apart.
- [x] B4 Video BIOS read (AtomBios) and the MODE1 reset through the SMU when B3 says so (FirmwarePspSmu). `AmdNavi4xVbios` (wave 1
      AtomBios unit, now a `needs:`): the amdgpu discrete source order of AtomBios.md 7.1.1 over the VRAM copy (first 256 KiB of BAR 0
      when RCC_CONFIG_MEMSIZE is valid), the PCI expansion ROM (probe, decoder on while read, register restored) and the SMUIO 14.0.2 ROM
      port of 7.1.2 (NBIO segment 5 `REGS_ROM_OFFSET_CTRL` through the RSMU pair: `AmdNavi4xWordSpace`); every candidate through 7.2 and
      the image parser; atomfirmware required; BIOS_SCRATCH base from firmware_info (7.5). `AmdNavi4xMode1` is amd_core::mode1_reset's
      platform: BIOS_SCRATCH_3 engine-hung flag, PCI configuration saved and restored (`AmdCorePciFunction`), bus mastering off, SMU
      debug message 2 and 1000 ms (FirmwarePspSmu 15.9), PSP bootloader wait (6.2 step 3), memory size polled. Then ASIC_Init v2.1
      (memflag 0). `AmdNavi4xDevice::start()` reads the VBIOS whenever a firmware source exists (no image: `kNoVbios`), resets when 7.1
      says so (`kReset` naming the step; a security OS still alive after the reset is refused), and `resume()` does the reset and a fresh
      bring-up when the engines' S3 check returns `kResetNeeded`. Tests: AmdNavi4xVbiosTest (sources, truncation and bit flips, post,
      every mode-1 failure), AmdNavi4xDeviceTest (reset at start and its failures, reset failure on resume).

### C. Common setup (4, 7.2 step 1, 15.3, 18.3)

- [x] C1 `RCC_DEV0_EPF2_STRAP2.STRAP_NO_SOFT_RESET_DEV0_F2` cleared (beyond the window in the model: RSMU path tested).
- [x] C2 HDP remap hole (0x80000 - 0x1000 with 4 KiB pages on a PF, none otherwise), remap registers, CPU-side HDP flush.
- [x] C3 Doorbell aperture enable (`set_doorbell_aperture`): the AmdgpuCore NBIF 6.3.1 layout has no such register, so the unit uses
      `RCC_DEV0_EPF0_RCC_DOORBELL_APER_EN` 2:0x00C0 bit 0 from the NBIO 6.3.2 table of Navi4x.Gc121Registers.md (see open gaps). Called
      from the bring-up (F15).
- [x] C4 Self-ring aperture (base low/high, EN 1, MODE 1, SIZE 0; disable writes 0).
- [x] C5 15.3 PCIe ASPM, all 12 steps with skip-if-unchanged; configuration-space steps 5 and 9 left to the caller (`ltr_supported`).
- [x] C6 Section 4 S2A doorbell routing: entries 0 and 3 whole-register, 1, 2, 4, 5 read-modify-written with range checks, disable.
- [x] C7 Video memory size from `RCC_DEV0_EPF0_RCC_CONFIG_MEMSIZE`.

### D. Memory (9, 18.4)

- [x] D1 9.1 address spaces (VRAM location from `MMMC_VM_FB_LOCATION_BASE` / `_OFFSET` and `RCC_CONFIG_MEMSIZE`, GART 512 MiB placed
      low, AGP closed through `amd_core::place_mc_windows`), GART table at the top of CPU-visible VRAM, VRAM range allocator (the
      reservation and the table kept out), scratch and dummy pages.
- [x] D2 9.2 PTE format for GC 12 (`amd_core` `kernel_pte_flags` / `user_pte_flags` / `va_fold` / `reserved_va`), `AmdNavi4xPageFormat`
      for `driver::PageTableBuilder` (4 levels of 9 bits, IS_PTE on leaves), GART map (whole list validated before anything is written)
      and unmap with the VMID 0 flush once live, per-process address spaces bound to a VMID, DCC alignment rule.
- [x] D3 9.3 hub enable steps 1-9 and disable for GFXHUB 12.0 and MMHUB 4.1.0, ATHUB and MMHUB clock gating (written locally: see
      gaps), CP_DEBUG.CPG_UTCL1_ERROR_HALT_DISABLE.
- [x] D4 9.4 TLB flush on engine 17: HDP flush first, GFXHUB skipped while the graphics core is off, MMHUB semaphore (not on a VF),
      MMHUB always legacy, acknowledge poll, release, CID2 bit 25 with read-back; time-outs, all-ones device and bad VMIDs reported.
- [x] D5 9.5 fault status decode (double read on GFXHUB, clear bit), client names of the three tables, the fault interrupts (E3).

### E. Interrupts (14, 18.5)

- [x] E1 14.2 step 2: `BIF_BX0_INTERRUPT_CNTL2` dummy page, `INTERRUPT_CNTL` bits cleared (alignment and width checked).
- [x] E2 14.2 steps 1, 3-12: IH ring 0 and ring 1 programming on OSSSYS 7.0 (through `amd_core` IH with the OSSSYS 7 layout), retry
      CAM, storm control, ring-1 filter, self-interrupt threshold; IH clock gating. Rings in system memory with bus addresses (256 KiB
      each, pointer copies after the ring), S2A entry 1 through `s2a_program_ih`, bus mastering through `IIhBusMaster`; failure at
      any step frees the rings.
- [x] E3 14.3 dispatch by client and source id (CP end of pipe ring-id decode, SDMA trap, faults, ring 1), polling without an IRQ.

### F. PSP, SMU, GFX bring-up (7.3, 8, 18.6, 18.8)

- [x] F1 8.2 PSP boot on MP0 14.0.x and the firmware loads (`AmdNavi4xPsp` on FirmwarePspSmu's v14 `AmdFwPsp` / `AmdFwPspLoader`):
      `AmdNavi4xFwDevice` (amd_fw::IAmdFwDevice: register BAR, MP0/MP1/SMUIO/GC/NBIO bases and THM/PWR from discovery, SMN through
      BIF_BX0_PCIE_INDEX/DATA under a lock, CPU cache clean + the 6.5 HDP flush, GTT buffers zeroed and mapped at the asked alignment, 32
      slots, everything given back); the plan of the firmware buffer (SDMA_RS64, RS64 PFP/ME/MEC with P0/P1 and MEC P0..P3 stacks, CP_MES(1)
      and data, IMU_I/D, RLC_G and the v2.1 restore lists / v2.2 IRAM/DRAM present, SMC, extra images of other blocks); the 14.0.5 TOC
      file instead of `_sos`; `PspFileSet` (8.1 names, kicker, unified MES, optional TA); start (parse, plan, fill, flush, init, load),
      suspend, resume (TMR kept), stop. Wired into `start()` by F15.
- [x] F2 SMU start (FirmwarePspSmu), 15.7 table set-up: `AmdNavi4xSmu` (see the parts table), 7.2 step 5 of every load path that wants
      power management, `temperature_millicelsius()` from the metrics table.
- [x] F3 7.3 step 2 autoload wait (CP_STAT 0, BOOTLOAD_COMPLETE 1, both polls time out).
- [x] F4 7.3 step 3 golden registers (revision 0 rules, skipped under emulation and on a VF).
- [x] F5 7.6 GB_ADDR_CONFIG decode, shader-array, render-backend and WGP harvesting into the CU bitmap.
- [x] F6 8.3 RS64 start addresses for PFP, ME (2 pipes) and MEC (2 or 4 pipes) with the reset pulse.
- [x] F7 7.3 step 7 SH_MEM_CONFIG / SH_MEM_BASES for every VMID, compute VMIDs with the trap enable.
- [gap] F8 7.3 step 7 `GRBM_CNTL.READ_TIMEOUT` and `DB_RING_CONTROL.COUNTER_CONTROL`: registers not in the companion.
- [x] F9 7.3.1 RLC: stop/prepare, clear-state buffer address and size, SRM enable, start (SMU handshake), soft reset.
- [x] F10 7.3.3 clear-state buffer contents from Navi4x.Structures.md section 5 (generator), allocated in VRAM, flushed through HDP,
      programmed into RLC_CSIB.
- [x] F11 7.3.2 GUI idle interrupts, CP doorbell ranges (0x458/0x7F8/0x0/0x450), PFP/ME un-halt with the CP_STAT poll, MEC
      halt/un-halt, CP_MAX_CONTEXT / CP_DEVICE_ID; 7.3 step 11 fault and end-of-pipe interrupts; GPA override.
- [x] F12 8.5 IMU register RAM with the video memory patches, terminator and RAM_VALID; 8.3 IMU load, set-up, start; RLC direct load
      (GPM, LX6 IRAM/DRAM for v2.2); 8.4 step 4 boot-loader location; 8.4 step 5 start without DPM.
- [x] F13 8.3 direct load of PFP, ME, MEC, MES, SDMA (`AmdNavi4xDirectLoad`: code and per-pipe data in 64 KiB aligned CPU-visible VRAM,
      HDP flush, instruction/data cache bases, invalidate and prime polls of 50 ms, start addresses; MES halted first, bounds, one icache
      prime after the last pipe; SDMA GPA off, prime, ICACHE_PRIMED and UCODE_INIT_DONE). Each step gives its buffers back on failure.
- [x] F14 8.4 backdoor autoload (`AmdNavi4xAutoload`): TOC file (header v1.x, `amd_fw::parse_autoload_toc` for GC 12, RLC_G_UCODE and
      RLC_TOC required), the buffer size rule, every piece in the 8.4 copy order truncated or zero-padded to its entry (the `amd_fw`
      copy refuses longer images, so the unit writes the entries itself), the TOC format dword (165 << 24 | 1), step 4 boot-loader
      location, step 5 with DPM (IMU load, set-up, start, GPA off) and without (GPM threads, RLC_ENABLE_F32).
- [x] F15 The bring-up as one call per load path (`AmdNavi4xEngines::start`) and its reverse (`stop`), with every failure undone (the
      step and the image or ring named in an `EngineReport`), wired into `AmdNavi4xDevice::start()`: 7.2 step 1 (ASPM, the strap, the
      HDP remap, the doorbell aperture), GART and both hubs, the IH with bus mastering, the PSP load (PSP path), 7.3 step 1 (backdoor:
      IMU register RAM, autoload buffer, boot loader, RLC start without DPM; direct: IMU load/set-up/start, GPA off), step 2 autoload wait
      (not on the direct path), golden registers, topology, RS64 start addresses (not direct), GFXHUB powered and flushed, SH_MEM for
      VMIDs 8-15, S2A routing, the RLC (direct: stop, prepare, GPM load, clear state, start; otherwise clear state and SRM), the CP (GUI
      idle off, the direct loads, doorbell ranges, PFP/ME and MEC un-halt, constants), MES (direct load, the unified image when present,
      else MES and MES1), the kernel graphics ring and up to four compute rings (ring i on MEC pipe i % 2, queue i / 2) built, mapped
      through MES and given their ring and IB tests, the fault and end-of-pipe interrupts, both SDMA engines (direct load, un-halt, ring
      and IB tests), 15.1 clock gating (graphics in safe mode, MMHUB, ATHUB, IH, HDP memory power), the self-ring aperture last. The IH
      dispatch completes the fences of the ring an end-of-pipe interrupt names. Direct and backdoor loads with DPM start the SMU when
      the PSP already started the PMFW (`kSmu` / `SmuStep::kNotRunning` otherwise: only the PSP loads the SMU firmware on MP1 14).
- [x] F16 7.3.4 kernel queues without MES: `kiq_program_hqd` (step 1 RLC_CP_SCHEDULERS, steps 2.1-2.8 under the queue's selection with
      the dequeue poll of an active queue, the MEC doorbell range and CP_PQ_STATUS.DOORBELL_ENABLE; see open gaps), `gfx_ring0_program`
      (steps 1-9: CP_RB0_CNTL twice 1 ms apart, pointers, base, active, doorbell control and range, constants, PFP/ME un-halt). Step 3
      (keep a copy, restore after a reset) and step 4 (MAP_QUEUES on this KIQ) are the KIQ ring's descriptor and `AmdCoreKiq` on it.

### G. MES and queues (7.4, 10, 18.9-18.10, 18.13)

- [x] G1 7.4 MES pipes (`AmdNavi4xMes::start`): RLC_CP_SCHEDULERS 0xE8, start addresses >> 2 with MES disabled, enable with the
      per-pipe reset bits (50 / 500 us), the optional event-log scratch, the KIQ pipe's queue registers, `CP_MES_GP3_LO` of both pipes,
      SET_HW_RSRC and SET_HW_RSRC_1 on the KIQ pipe (unified), CP_UNMAPPED_DOORBELL, the scheduler queue mapped by ADD_QUEUE on the KIQ
      pipe (unified) or MAP_QUEUES on the KIQ ring (not unified), SET_HW_RSRC with the VMID, HQD and doorbell masks and SET_HW_RSRC_1 from
      version 0x4B, the aggregated doorbells and CP_HQD_GFX_CONTROL, QUERY_SCHEDULER_STATUS; any failure stops MES and gives everything
      back with the step named. Rings of 8192 dwords (1024 through the generic size rule with 8 submissions), 2048-byte EOP buffers and
      descriptors in the page after each ring, three 4 KiB pages per pipe. Stop: the scheduler queue by registers (not unified), then
      MES disabled.
- [x] G2 10.3 queue descriptors (v12 gfx, compute, SDMA MQD) with the initial values; layouts generated from Structures.md section 1.
- [x] G3 10.4 MES submission through `amd_core::AmdCoreMes` on the unit's rings (completion slot, the trailing QUERY fence, the error
      word, the 2.1 s time-out, all tested against the fake MES); which pipe gets what (10.4); kernel rings mapped and unmapped
      (`map_kernel_ring` / `unmap_kernel_ring`: ADD_QUEUE / REMOVE_QUEUE with map_legacy_kq / unmap_legacy_queue on the scheduler pipe,
      or MAP_QUEUES / UNMAP_QUEUES on the KIQ pipe without unified firmware); 10.5 KIQ packets through `amd_core::AmdCoreKiq`
      (`kiq_packets()`: SET_RESOURCES, MAP/UNMAP_QUEUES, QUERY_STATUS, INVALIDATE_TLBS).
- [x] G4 10.2 PM4 framing on `AmdNavi4xCpRing` (amd_core's GFX12 writer, NOP padding to 256 dwords written before the memory is cleaned,
      the shadow then the 64-bit doorbell in dwords, rings of 512 to 2^20 dwords), fences (RELEASE_MEM with or without the end-of-pipe
      interrupt; the KIQ's WRITE_DATA fence with 0x20000000 to CPC_INT_STATUS; a refused packet still publishes its fence so no wait
      stalls), waits on amd_core's fence sequence, 10.7 ring test (SET_UCONFIG_REG, the KIQ's WRITE_DATA) and IB test (256-dword IB,
      WRITE_DATA to memory, fence). Routing the end-of-pipe interrupt (E3's ring-id decode) to a ring's `fences()->process()` is part of
      the bring-up wiring (F15, done).

### H. SDMA, power, recovery, suspend (7.5, 13, 15, 18.11-18.16)

- [x] H1 7.5 SDMA queue 0 on both engines (engine 1 at +0x600, the hypervisor range at +0x20; steps 3.1-3.10, the NBIF SDMA range
      from engine 0), UTCL1 policy, watchdog, trap enable, stop, idle test, soft reset; `AmdNavi4xSdmaRing`: the kernel ring and a
      write-back page in one DMA buffer mapped through the GART, packets through `amd_core::AmdCoreSdmaWriter` (SDMA 6 layout, which
      SDMA 7.0 uses), 16-dword padding, the shadow then the 64-bit doorbell with the pointer in bytes, ring and IB tests (10.7),
      preemption (10.6). Started by the bring-up in F15.
- [x] H1b 10.6/13.3 SDMA 7.0 packet forms (`AmdNavi4xSdmaPackets`): linear copy (8 dwords, CPV, compression control, DCC move value),
      constant fill (compress, dword size), PTEPDE GEN, GCR request with the kernel's full flush, runs cut at 2^30 bytes;
      `AmdNavi4xSdmaRing::submit_words`. amd_core's `copy`/`fill` (SDMA 6 form) must not be used on this ring.
- [x] H2 15.1 graphics clock gating enable and disable inside RLC safe mode (overrides, CGCG/CGLS and 3D controls, WPTR poll, idle
      interrupts, SDMA CGCG interrupts); nothing written when safe mode is refused.
- [x] H2b 15.1 the other blocks: ATHUB and MMHUB MGCG/LS (`set_athub_clock_gating` / `set_mmhub_clock_gating`), IH clock gating
      (`set_ih_clock_gating`), LSDMA memory power (`AmdNavi4xLsdma::set_memory_power`, LSDMA 7.0 only, skipped when unchanged), all
      switched with the graphics gating in the bring-up and off again on stop/suspend. The NBIF hooks do nothing on NBIF 6.3.1 (15.1).
- [x] H3 6.5 HDP memory power sequence (override, clear, shut-down mode, control enables).
- [x] H4a 15.4 queue and pipe resets: `reset_compute_queue` (DEQUEUE_REQUEST 2, SPI_COMPUTE_QUEUE_RESET, CP_HQD_ACTIVE poll under the
      selection), `reset_gfx_queue` (CP_GFX_INDEX_MUTEX REQUEST 1 / CLIENTID 4 until it reads back, VMID from CP_GFX_HQD_VMID for a user
      queue, GRBM_GFX_INDEX SE broadcast only, CP_VMID_RESET, mutex released until the read-back differs, CP_GFX_HQD_ACTIVE poll),
      `reset_sdma_queue` (QUEUE_RESET_REQ bit polled), `reset_gfx_pipe` (PFP/ME pipe resets set then cleared, the CP_VMID_RESET pending
      bit and CP_GFX_HQD_ACTIVE polled), `reset_compute_pipe` (MEC pipe reset, every queue's HQD_ACTIVE and DEQUEUE_REQUEST cleared, the
      instruction pointer checked against the start); all inside RLC safe mode with 1 us polls to the time-out. Recovery of kernel rings:
      MES RESET (reset_queue_only / reset_legacy_gfx) when the firmware passes the 0x8D gate, else the register form; then the fences
      forced complete, the ring cleared, the descriptor restored from its saved copy, the ring mapped again and its ring test; pipes unmap
      the other rings of the pipe first and restore and map all of them; an SDMA ring is reprogrammed from its saved pointers.
- [x] H4b 15.5 suspend (`AmdNavi4xEngines::suspend`: SDMA, kernel rings removed from MES, MES, CP and RLC as on stop, PSP suspend, IH
      off, the GART table copied to system memory, hubs off, the common blocks down) and resume (the 7.1 S3 check first: a security OS
      that kept running ends in `kResetNeeded` and everything is given back; memory size checked, common blocks, the GART table written
      back, hubs, IH, PSP resume, the graphics core again with the clear-state and loader buffers placed anew, the kernel rings restored
      from their saved descriptors, mapped again and tested, SDMA, gating, self-ring). `AmdNavi4xDevice::suspend/resume` call it.
- [x] H5a 13.2 LSDMA copy and fill (`AmdNavi4xLsdma`, reachable as `AmdNavi4xEngines::lsdma()`).
- [x] H5b 15.8 UMC 8.14 error reporting and the ATHUB fatal-error event (`AmdNavi4xRas`): set up by the bring-up when MP0 is 14.0.3
      (`EngineConfig::ras`), the ATHUB event only with `EngineConfig::ras_df` (see open gaps); counts in `EngineEvents`.
- [x] H5c-1 15.9 detection: `virtualization_caps` (`RCC_IOV_FUNC_IDENTIFIER`, NBIO 2:0xC5) into `DeviceFacts::virtualization`; a VF is
      identified only (status `identified (SR-IOV virtual function: engines not started)`), never reset at start (the host owns the PSP
      and SMU), skips the S3 check on resume; DEV_INFO `sriov_vf` / `passthrough` from the word. Test: AmdNavi4xDeviceTest
      (`test_virtual_function`: VF with firmware and a live security OS, IOV-enabled PF, all-ones register).
- [ ] H5c-2 15.9 VF bring-up: mailbox exclusive access and init data (amd_core `AmdCoreVfMailbox`), the RLCG register path for the
      host's feature word, the VF PSP ring (C2PMSG_101..103), and the per-block differences of SoC, memory, IH, SDMA, MES, GFX, SMU. Many
      blocks already take a `virtual_function` input (golden registers, HDP remap, MMHUB semaphore, RAS, KIQ HQD step 2.1, firmware set,
      queue-reset gate); nothing drives them with true yet.
- [ ] H6 Display (DisplayCore, DCN 4.0.1), VCN 5.0.0 / JPEG 5.0.0 (VideoCodecs): hand-off to those units.
- [x] H7a 17 device info: `device_state()` fills `amd_core::AmdInfoDeviceState` from identification (family 0x98, revisions, topology,
      VA bits); `fill_cu_info` / `device_state(out, topology)` add the compute-unit bitmap ([4][4], SE i and array j at
      [i % 4][j + (i / 4) * 2], two bits per WGP), the active count and the enabled render-backend mask from the 7.6 harvesting (F5).
- [x] H7b The `amd_core::IAmdInfoDevice` adapter (`AmdNavi4xInfo`, `AmdNavi4xDevice::info()`): every IAmdInfoDevice method answered
      from the running device under the device's life-cycle lock (see the parts table); tested through `amd_core::amd_info_ioctl`.
- [ ] H7c The upper 3D/compute interface (`graphics_device()`, contract section 4.3, an `IGraphicsDevice` backend for GFX12).
- [gap] H8 Section 11 (user-space 3D state) and 16 workarounds are the user-space driver's, not this kernel unit's.

## Never run on hardware

Everything. No Navi 4x board is attached to this machine and QEMU has no Navi 4x model, so only the register, GART, CP, MES, SDMA
and SMU models of the host tests have seen the code; the PMFW's answers (DPM levels, the power-play bytes) are invented. The real segment bases, the MP0/MP1 version of Navi 44 and the DF version are taken from the
discovery table at run time and were never seen (section 19); the model's bases are invented. The unit is built for every architecture
(`arch: all`); a kernel reaches it through the PCI match of `register_amd_navi4x` once integration request R1 lists the unit.

## Open gaps

| Gap | Cause |
|---|---|
| B4 VBIOS sources: ATRM, VFCT and the platform ROM are not tried (the read returns nothing for them), so a board whose only copy is in ACPI (laptops) has no VBIOS and fails `kNoVbios` | DriverServices gives a driver unit no ACPI namespace or tables (integration request R5) |
| B4 reset method: only mode 1 is done (the 15.4 default for MP1 14.0.2 / 14.0.3); BACO and mode 2 are not used at init | 15.4 names mode 1 as the default for both MP1 versions; BACO is a runtime-PM method |
| B4 VRAM-copy source: taken as "posted" whenever RCC_CONFIG_MEMSIZE is valid (AtomBios.md 7.4 rule 7), before the image (and its BIOS_SCRATCH_7) is known | the scratch test needs the image's scratch base; every candidate is still checked by 7.2 and the parser |
| PSP buffers (F1): every PSP buffer (private, ring, fence, command, firmware buffer, TA shared buffers, a TMR if LOAD_TOC on a part without a boot-time TMR asked for one) is in GTT; a request for VRAM only is refused | the unit has no CPU view of video memory (the frame-buffer BAR is a register space); MP0 14 has a boot-time TMR, so SETUP_TMR is skipped and the driver allocates no TMR. Needs a hardware check |
| PSP memory training (F1): `memory_training` is off; the GDDR6 long-training request comes from the video BIOS | the VBIOS is now read (B4), but the firmware-info / VRAM-usage fields that ask for training are not wired into `PspConfig` yet |
| PSP TAs (F1): only HDCP and DTM are asked for (with a display); RAS (MP0 14.0.3 only, 15.8), RAP and secure display are not started | RAS waits for H5; RAP and secure display have no user in the system |
| PSP image IDs (F1): Navi4x.md does not list the microcode IDs of a PSP load; SDMA v3.0 is SDMA_RS64 (FirmwarePspSmu.Enums.md section 29 maps it to SDMA_UCODE_TH0), MEC stacks P0..P3 (8.3), RLC sub-images from the v2.1/v2.2 fields; with unified MES the `_uni_mes` image is given as both CP_MES and CP_MES1 (both pipes request the unified file in the reference `amdgpu_mes.c`: a fact, not code) | document gap |
| 14.0.5 TOC file (F1): taken as a PSP firmware header v1.0 (common header, major 1) whose payload is the TOC | Navi4x.md 8.2 names the file, not its layout |
| SMU (F2): the combined power-play table is read before swsmu start's version messages (it is needed for its PPTable_t); `check_driver_if_version` answers unknown for the 15.7 version 0x2E and is only logged; one driver table buffer for every table (15.7 asks for separate buffers per table, all share one address message); video-memory buffers are reached through CPU copies synced at the HDP flush and invalidate (the unit has no CPU pointer into BAR 0); the thermal range minimum is 0 (no minimum in the table); a clock with its DPM feature off has no table (no video BIOS boot values: B4); the DPM clock-to-feature map (V/D clock to MM_DPM) is the reference's; OverridePcieParameters is not sent (the slot's link caps are not passed to the unit); SCPM is a configuration choice (`EngineConfig::scpm`, default off: the unit cannot tell whether the PSP delivered the table); `table_revision` is read, not checked; BACO is not implemented | document gaps and missing inputs; BACO waits for B4 |
| SMU on the direct and backdoor paths: the unit cannot load the SMU firmware itself (MP1 14 has no driver load), so DPM there needs a PMFW the PSP started earlier; the IMU now runs in the debug mode of discrete cards (16.3) on those paths | FirmwarePspSmu 7.3 step 1 |
| MES aggregated doorbells (F15): placed at doorbell dwords 0x400 + 2 x level, the page after the kernel's doorbell page; the doorbell BAR must be at least 8 KiB | Navi4x.md 7.4 names the registers, not where the doorbells go |
| Backdoor autoload path (F15): after the autoload, only 7.3.1 steps 4 and 5 (clear state, SRM) are done, as on the PSP path; the RLC is not stopped and loaded again | the document gives the full 7.3.1 sequence for the direct path only |
| Interrupts (F15): an MSI is attached only on x86-64 (`PciMsi`, aimed at the boot core); elsewhere the IH is polled (`service_interrupts`), and so is it on the host | the shared layer does not describe the interrupt controller's message address on the other architectures (integration request R3) |
| Suspend (H4b): video memory is taken as lost; the GART table is kept in system memory and written back, the clear-state and loader buffers are placed again, the kernel rings resume at the driver's position (amd_core's ring cannot rewind) | 15.5 does not say which VRAM contents survive |
| Kernel reservation (F15): 32 MiB of CPU-visible video memory for the GART table, clear state and loader buffers (`EngineConfig::reserved_vram`) | choice where the document is silent |
| H5c-2: the 15.9 VF bring-up is not implemented; a detected VF is identified only and its engines are left to the host | remaining work (checklist H5c-2), not a hardware limit |
| H5c-1: `RCC_IOV_FUNC_IDENTIFIER` at NBIO 2:0xC5 is taken from the reference `nbif_6_3_1_offset.h` (`regRCC_DEV0_EPF0_RCC_IOV_FUNC_IDENTIFIER`, BASE_IDX 2); a passed-through function reads as bare metal because the shared layer does not say whether a hypervisor is present | document gap (AmdgpuCore.md 7.1 step 2 says the offset is per NBIO version), resolved from the reference header (a fact, not code); hypervisor presence is not a DriverServices input |
| LSDMA (13.2): PIO_CONTROL 0 is taken to mean VMID 0 GPU addresses (neither GPA nor system); overlapping copies, fills of a length or address not a multiple of 4, and ranges past 2^48 are refused; a request is cut into pieces of 0x3FFFFFC bytes, each polled before the next; the engine must read idle and FIFO-empty before a request (else `kBusy`); a part reporting LSDMA 7.1 is treated as absent | 13.2 gives the register sequence only; the rest is choice |
| RAS coverage (15.8): which blocks RAS covers comes from the PSP or the video BIOS ECC flags, which the unit does not read (B4); the UMC counters are set up whenever MP0 is 14.0.3 and the table lists UMC entries, and the ATHUB fatal-error event only when the caller sets `EngineConfig::ras_df`. The event's mode-1 reset request is recorded (`EngineEvents::reset_requested`); the reset itself is B4. The UMC counts are kept as totals; there is no RAS core to pass them to, no error-address decoding, no bad-page retirement (UMC 8.14 has none either) | the coverage flags wait for B4; the system has no RAS core |
| UMC base (15.8): channel 0 of instance 0 is the first segment base of the discovery table's UMC instance 0 entry; the other instances are reached by the 0x40000 stride, not by their own entries' bases | 15.8 gives the strides from the channel-0 address |
| H6: display (DCN 4.0.1, DisplayCore) and VCN 5.0.0 / JPEG 5.0.0 (VideoCodecs): no `display()` and no `video_codec()` | those are other units' documents; hand-off not implemented |
| H7c: the upper 3D/compute interface (`graphics_device()`, section 4.3) | not implemented yet; no `IGraphicsDevice` for GFX12 exists in the unit |
| H7b INFO: user-queue slots are 0 and HW_IP_INFO reports no user queues | the unit offers no user-queue ioctls (section 17: 0x16-0x18) yet |
| H7b INFO: VCN/JPEG present but not valid, VCN and DMCUB firmware versions 0, no CRTC index | the video and display units' (H6) |
| H7b INFO: DEV_INFO cache geometry (TCP, SQC, GL1C sizes), MALL size, PCIe generation/width masks stay 0 | Navi4x.md gives neither the gc_info cache fields nor the MALL rule, AmdgpuCore's parser keeps neither, and the unit is not given the slot's link capabilities |
| H7b INFO facts from the reference, not the document: the deep-sleep threshold 5 % and the pre/post clock choice, GFX_MCLK = CurrClock[UCLK], GPU_TEMP = edge, AVG_POWER = AverageSocketPower, VDDGFX = AvgVoltage[VDD_GFX], no INPUT_POWER/VDDNB (EOPNOTSUPP, EINVAL through the ioctl), stable/peak from DriverReportedClocks Base/GameClockAc and the DPM tops; DEV_INFO counter clock = gfx_info golden TSC reference; memory from umc_info 4.0; GDS zero and no CP graphics shadowing on GC 12; TA versions give both words the descriptor version; the 14.0.5 TOC's feature word is the dword after the common header | document gaps, resolved from the reference (facts, not code) |
| H7b INFO RAS_ENABLED_FEATURES: UMC (and DF when the ATHUB event is on) as both the enabled blocks and the running features | no RAS TA runs (F1 gap), so there is no TA feature mask |
| H7b INFO runtime PM: no runtime power management; hardware queries return EBUSY while suspended and ENODEV without running engines | choice; the system has no runtime PM for this device |
| H8: section 11 (user-space 3D state), 16.1/16.2 workarounds | the user-space driver's, not a kernel unit's; no `IGraphicsDevice` backend yet (see H7b) |
| Page tables in system memory: per-process page tables come from `driver::PageTableBuilder` in DMA memory (directory entries SYSTEM and SNOOPED), not in VRAM; page table updates are written by the CPU, not by SDMA PTEPDE packets (9.2) | needs the VRAM allocator to back `PageTableBuilder`; the SDMA packet forms exist (`AmdNavi4xSdmaPackets`) |
| F8: `GRBM_CNTL.READ_TIMEOUT` and `DB_RING_CONTROL.COUNTER_CONTROL` (7.3 step 7) are not programmed | registers not in the KernelRegisters companion |
| Engine 17 and IH_VMID LUT offsets: the companion lists invalidation engines 0 and 1 only; engine 17 is derived (stride 1 for SEM/REQ/ACK, 2 for the range pair) and was checked against the reference register headers (GCVM 0x1646/0x1658/0x166A, MMVM 0x0586/0x0598/0x05AA). `IH_VMID_0_LUT` (OSSSYS 0x0000) and `_MM` (0x0010) come from Navi4x.Gc121Registers.md and agree with the reference headers | document gap, resolved from the reference headers (facts, not code) |
| `RCC_DEV0_EPF0_RCC_DOORBELL_APER_EN` assumed at NBIO 2:0x00C0 bit 0 (from the NBIO 6.3.2 table of Navi4x.Gc121Registers.md; Navi 4x has NBIF 6.3.1 whose neighbouring registers match) | not in the companion nor in the AmdgpuCore NBIF 6.3.1 layout; never checked on silicon |
| `CP_PQ_STATUS` (7.3.4 step 2.8) at GC segment 0 index 0x1E58, DOORBELL_ENABLE bit 1, defined locally in `AmdNavi4xCp.hpp` | named by the document but in no companion; offset from `gc_12_0_0_offset.h` / `_sh_mask.h` |
| Hubs programmed by this unit, not `amd_core::AmdCoreVmHub`: 9.3/9.4 differ from AmdgpuCore (ENABLE_RETRY_FAULT_INTERRUPT only on GFXHUB, disable also clears ENABLE_ADVANCED_DRIVER_MODEL, CNTL3/4/5 from defaults, MMHUB CID2 with read-back). A test checks the layouts equal AmdgpuCore's GFXHUB 12.0 / MMHUB 4.1 | the document's sequence differs from the shared one |
| HDP flush value: Navi4x.md 6.5 says write 1 to the remapped memory flush register; AmdgpuCore.md 6.9 says write 0 and read `RCC_CONFIG_MEMSIZE` back. The code follows AmdgpuCore.md; without a hole only the memory flush offset is known (register flush offset left 0) | the two documents disagree |
| GB_ADDR_CONFIG shader engines: 7.6 read literally gives 16 for the captured Navi 48 value 0x08200545 (section 1 says 4); topology uses the discovery GC table's counts | the document is inconsistent |
| `CC_RB_BACKEND_DISABLE.BACKEND_DISABLE` is 4 bits [7:4] in the companion while Navi 48 has 16 backends; read once, bits above the field count as enabled | per-SE reading not stated |
| SH_MEM encodings: ADDRESS_MODE 0 ("64-bit") and ALIGNMENT_MODE 3 ("unaligned") taken from GcnShaderIsa.md and Vega.md | Navi4x.md names them without values |
| RLC v2.0 header fields: the 18 fields of VolcanicIslandsPolaris.md section 8 | Navi4x.md 8.1 gives only the v2.1/v2.2 extensions |
| `PERFMON_CLOCK_STATE` left as it is by `set_gfx_clock_gating` | 15.1 does not say which value enables gating |
| Direct load (F13): ME's data cache base is `CP_GFX_RS64_DC_BASE1_LO/HI`; the data-cache base control and invalidate written once after the per-pipe loop; MEC icache base under every pipe's selection with that pipe's `CP_MEC_MDBASE`; every cache poll 50 ms; one data copy per pipe for PFP and ME; MES icache not polled (no invalidate-complete bit in the companion); both SDMA engines fetch one code buffer | document leaves these open; resolved from the reference register usage, not code |
| Autoload (F14): RLCG_SCRATCH from the RLC v2.1 GPM list and RLC_SRM_ARAM from the SRM list; buffer grown to the furthest TOC entry; space between entries not cleared; unified MES passed as pipe 0 (and pipe 1 when its TOC entry exists) | the document says only "from the v2.1 lists" |
| SDMA ring placement (H1): kernel rings and write-back pages in system memory through the GART (VMID 0); ring size the caller's (256-65536 dwords) | choice where the document is silent |
| SDMA 7.0 packet forms (10.6, 13.3): fill size code 2 (32-bit value) is taken from Navi2x.md (Navi4x.md names the field without values); the fill's CPV bit is left 0 (the document says only that copies always set it); PTEPDE GEN runs are cut at 2^19 entries (the count field width is not given; 19 bits is the PTEPDE COPY count width); GCR base and limit must be 128-byte aligned (bits 6:0 are not encoded) | document gaps |
| Command processor (F16, G1): the legacy graphics ring's doorbell index is the dword index; its range registers written with and without a doorbell; MES enable rewrites the start registers only after direct/backdoor load; one 50/500 us wait after both pipes; CP_HQD_GFX_CONTROL under the scheduler pipe's selection; the aggregated doorbells are an input (`MesStartConfig`); MAP_QUEUES of the scheduler queue uses queue type 0; the KIQ pipe's queue is built as a MES queue (dword 184 bit 15) | document leaves these open |
| HQD masks (G1): `amd_core::mes_hqd_mask` with the section 3 sizes (compute 0xC on pipes 0-1, graphics 0xFE, SDMA 0xFC); VMID masks 0xFF00 | taken from AmdgpuCore's rule (Navi3x.md 10.2) |
| Queue reset (H4a): the compute pipe reset clears the HQD registers of the kernel's 4 queues per pipe (hardware has 8) unless asked for more; a failed MES RESET is `kTimeout` and leaves the ring; after a reset the ring resumes at the driver's position, not 0 (amd_core's ring cannot rewind); the recovered ring's jobs are failed through `AmdCoreFences::force_completion`; DEV_INFO's always-on CU masks stay 0 | amd_core ring limitation; the document names no always-on units |
| Ring sizes: one empty dword separates full from empty, so a PM4 ring needs 512 dwords for one 256-dword submission and a MES ring 256; smaller rings are refused | ring convention |
| BAR handling: without a Resizable BAR capability BAR 0 is sized by the all-ones probe (decoding off around it); CPU mappings capped at 256 MiB (BAR 0), 2 MiB (BAR 5), 4 KiB of BAR 2 (the kernel doorbell page) | user doorbell pages wait for the user-queue work |
| Class-wide match: an AMD display-class function with an unknown id is taken at priority -1 when AmdgpuCore does not know the id and the discovery table reports GC 12.0.x ("AMD Unknown") | choice |
| Fault mode: retry faults off; with `stop_on_faults` contexts 1-15 return the default page and raise the interrupt | AmdgpuCore's rule for GC 12.0 |
| IH init: `amd_core::AmdCoreIh` pulses the overflow-clear bits in step 10 and names only the ring 0 doorbell for the NBIF range; the unit always programs S2A entry 1 with size 8 | shared IH differs slightly from 14.2 |
| loongarch64: 2 toolchain notices per source ("triple-implied ABI conflicts with provided target-abi 'lp64s'"), 52 for 26 sources; the other three architectures compile with 0 warnings | the kernel flags of `build-loongarch64` (integration request R2) |
| MP0/MP1 of Navi 44, segment bases, DF version | hardware checks of section 19 |

## Integration requests

### R1: list the unit in the driver unit list
- File: src/Hardware/Driver/Units.list
- Change: add the line `GraphicsProcessingUnit/AMD/Navi4x` after the AmdgpuCore and FirmwarePspSmu lines.
- Why: the unit has a `register:` line (`hardware::amd_navi4x::register_amd_navi4x`); the kernel binds it only when listed.
- Without it: the kernel does not bind Navi 4x; the host tests bind it through `DriverHost` (AmdNavi4xDeviceTest).

### R2: align the loongarch64 ABI flags
- File: the `build-loongarch64` toolchain/kernel flags (cmake/)
- Change: make the target triple and `-mabi` agree (both lp64s, or both lp64d) so clang stops printing "triple-implied ABI conflicts
  with provided target-abi 'lp64s'" for every source.
- Why: `scripts/driver-unit-check.sh` reports these notices as warnings for every unit on loongarch64.
- Without it: the unit compiles on loongarch64 with 52 toolchain notices and no warning from its own code; the other architectures
  report 0.

### R3: the MSI message address on AArch64, RISC-V and LoongArch
- File: src/Hardware/Bus/Pci/PciMsi.cpp (or a shared interrupt-controller service in src/Hardware/Driver/)
- Change: a way for a driver to obtain an MSI address and data for its device on the non-x86 interrupt controllers (GICv3 ITS, IMSIC,
  the LoongArch PCH-MSI), and the `PciMsi` source linked into those kernel images.
- Why: the unit attaches its IH interrupt only on x86-64 today (`PciMsi`, the 0xFEE00000 | id << 12 form).
- Without it: on the other architectures the IH is polled (`AmdNavi4xEngines::service_interrupts`) and fences complete only when it is
  polled.

### R5: ACPI for the VBIOS sources
- File: src/Hardware/Driver/DriverRegistry.hpp (`DriverServices`)
- Change: give drivers the ACPI VFCT table bytes and a way to call the ATRM method of the device's ACPI node.
- Why: AtomBios.md 7.1.1 tries ATRM and VFCT before the VRAM copy and the ROM; laptops often carry the discrete GPU's VBIOS only there.
- Without it: the unit reads the VRAM copy, the expansion ROM and the SMUIO ROM port only.

### R4: one definition of `amd_fw::kMode1WaitUs`
- File: src/Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwPsp.hpp and AmdFwSmuPower.hpp
- Change: define `kMode1WaitUs` once (a shared header, or distinct names per header).
- Why: both headers define it in `hardware::amd_fw`, so a source cannot include both; the unit includes AmdFwPsp.hpp and therefore
  sends PrepareMp1ForUnload and the mode-1 debug message itself instead of using `AmdFwSmuPower`.
- Without it: the unit keeps its own copy of those two steps (`AmdNavi4xSmu::stop`, `mode1_reset`).

## How to check

```bash
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/AMD/Navi4x --clean
python3 src/Hardware/GraphicsProcessingUnit/AMD/Navi4x/generate_registers.py   # regenerates the five tables from the documents
```

One test by name: `TMPDIR=$PWD/build/hosttmp/navi4x tests/run_host_tests.sh AmdNavi4xCpTest`.

Tests: AmdNavi4xRasTest (LSDMA, UMC, ATHUB event; threads), AmdNavi4xIdentifyTest, AmdNavi4xFirmwareTest (truncation and bit flips), AmdNavi4xMmioTest, AmdNavi4xGfxTest,
AmdNavi4xNbifTest, AmdNavi4xImuTest, AmdNavi4xMemoryTest, AmdNavi4xDebugTest, AmdNavi4xInterruptsTest, AmdNavi4xDeviceTest,
AmdNavi4xClearStateTest, AmdNavi4xMqdTest, AmdNavi4xUcodeTest (TOC truncation and bit flips), AmdNavi4xSdmaTest, AmdNavi4xCpTest,
AmdNavi4xEnginesTest (the whole bring-up, suspend/resume, threads),
AmdNavi4xResetTest, AmdNavi4xPspTest (TOC truncation and bit flips), AmdNavi4xSmuTest (power-play truncation and bit flips, threads),
AmdNavi4xVbiosTest (VBIOS sources, truncation and bit flips, ASIC_Init, the mode-1 sequence and its failures), AmdNavi4xInfoTest (the
section 17 answers through amd_info_ioctl, threads). With several threads: Mmio, Memory, Debug, Interrupts, Sdma, Cp, Reset; these seven were also built with
`-fsanitize=thread` (instead of address,undefined) on 2026-12-23 and ran with no ThreadSanitizer report; the threaded Engines, Ras, Smu
and Info tests were built and run the same way on 2026-12-29, also with no report.

On hardware, look first at the probe's status text: `identified`, or `identified (security OS alive: reset needed before bring-up)`
(no firmware source), `no video BIOS: ...`, `reset failed: <step>`, or the step that failed (`start()` names it); then the MP0/MP1 and segment-base checks of section 19.
