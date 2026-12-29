# AMD GFX9 (Vega 10/12/20, Raven, Picasso, Raven2, Renoir, Green Sardine, Arcturus, Aldebaran): state of the driver unit

The unit `src/Hardware/GraphicsProcessingUnit/AMD/Vega` (manifest `Driver.unit`, name `AmdGfx9`, registered as `amd-gfx9` through
`hardware::amd_gfx9::register_amd_gfx9`, built for every architecture) is written from [docs/Hardware/AMD/Vega.md](../../AMD/Vega.md)
and its companions (`Vega.KernelRegisters.md`, `Vega.GoldenRegisters.md`, and later `Vega.Structures.md`, `Vega.SwizzleEquations.md`,
`Vega.Ras.md`, `Vega.Mi300.md`, `Vega.Mi300Registers.md`). It builds on the wave 1 unit `AmdgpuCore` (`needs`): the register access
(`AmdCoreMmio`), the SR-IOV RLCG path (`AmdCoreRlcg`) and the IP version type. The other wave 1 units it will use (FirmwarePspSmu,
AtomBios, DisplayCore, GcnShaderIsa, VideoCodecs) are written against their documents in later passes.

Pass 1 built the bottom of the stack: the generated register and golden tables, chip identification and every per-chip fact the
document gives as a table (sections 1, 4, 5.3, 6.5, 8.1, 8.3, 9.1, 9.3, 10.12, 11.8, 11.9, 15.1, 15.2, 15.5, 15.6), the graphics-core
register layer of sections 6 and 7.5-7.7 (selections, RLC path, safe mode, GPU clock, golden application, constants init, CP and RLC
halt/start, soft reset, GFXOFF exit), and the registered probe instance (identification, external revision, GB_ADDR_CONFIG, VRAM
size). No engine is brought up yet. **Nothing has run on hardware or in QEMU.** The tests compare the code with register models
written from the same document, so they show agreement with the document, not with silicon.

Pass 2 added the common block (7.1, 7.1a, with the NBIO parts of 10.4, 15.2 and 15.6: `AmdGfx9Nbio`), the interrupt handler (14.1-14.3
and the VF PSP register path of 13.2a: `AmdGfx9Ih`), the CP interrupt enables of 14.4 / 7.5 step 8 (`AmdGfx9Gc::set_cp_interrupt`) and
the READ_MMR_REG register source of 6.4 / 17 (`AmdGfx9ReadMmr`). These are classes the bring-up will call; the registered probe does not
yet run them (no GMC, PSP or SMU yet, so no engine can be started).

Pass 4 added surface addressing and metadata (11.3-11.7 with Vega.SwizzleEquations.md): the swizzle modes, block dimensions, the
surface size, alignment and mip layout, the element address and the pipe-bank XOR (`AmdGfx9Swizzle`), and the metadata equations of
every graphics configuration with the metadata surface size and key address, the scan-out DCC rules, the CMASK slice grouping and the
GFX9 format modifiers (`AmdGfx9Metadata`). The address rules reproduce all 476 data equations of the companion on all six
configurations; the metadata equations were checked to give every 256-byte data block (every 8 x 8 tile for HTILE and CMASK) its own
key, which showed the aligned Vega 12 tables to be wrong (G-V12META).

Pass 5 added the command processor queues (10.1-10.3, 10.5, 10.6, 10.8, 10.9: `AmdGfx9Cp`, with the MQD layout generated from
Vega.Structures.md into `AmdGfx9Structures.hpp`), SDMA 4 (13.1, 13.1.1-13.1.3: `AmdGfx9Sdma`) and the graphics clock gating, power
gating and LBPW of 15.2 / 15.3 / 7.7 steps 6 and 8 (`AmdGfx9GfxPower`). These are still classes the bring-up will call; the registered
probe does not run them yet (no PSP, so no microcode, so no engine can be started).

Pass 6 added the clear-state buffer and the graphics ring preamble (7.9: `AmdGfx9ClearState`, the extents generated into
`AmdGfx9ClearStateTable.hpp` by `generate_clear_state.py`), the RLC side of the bring-up (7.7 steps 1-10 as one sequence, the RLC v2.1
save/restore list of 7.10, the direct PFP / CE / ME / MEC / RLC microcode loads of 7.11 with the gfx v1.0 and RLC v2.x header parsers:
`AmdGfx9Rlc`), the graphics-core fini of 7.12 (`AmdGfx9GfxFini`) and the Aldebaran specifics of 15.4 (power brake, SQ watchdog, wave
register reads, debug traps of the older parts, SQ_CONFIG1: `AmdGfx9Aldebaran`, registers in `AmdGfx9Gc942Registers.hpp`). Still
classes for the bring-up; nothing new runs from the probe.

Wave 2 pass 1 (the reviewer's list) added section 18 steps 1 and 2 to the probe instance: the Renoir / Green Sardine discovery check
against 4.2 (`AmdGfx9Discovery`, A5), the doorbell BAR and the frame-buffer BAR at the size the Resizable BAR capability reports
(`bar_bytes_from_rebar`), CPU access to all of VRAM through that aperture and MM_INDEX (`AmdGfx9VramAccess`), the pre-OS display state
read through DisplayCore's register map (`AmdGfx9PreOs`), the VBIOS reservation of 9.9, the MC windows, a VRAM heap, the GART table in
VRAM and a GTT of DMA buffers bound through it (`AmdGfx9Memory`, A8 / D3), and FirmwarePspSmu's view of the GPU (`AmdGfx9FwDevice`:
segment bases, SMN, HDP, GTT buffers) with the 15.7 temperature on Vega 10/12/20 (part of F4). The unit now `needs` FirmwarePspSmu and
DisplayCore too. The probe still writes no register on a part with a Resizable BAR capability (the GART table is cleared through the
aperture); without one it writes MM_INDEX / MM_DATA. The engine bring-up (P1) waits for the PSP load (F3).

Wave 2 pass 2 (the reviewer's list, F3 first since P1 needs it) added the PSP image plan (`AmdGfx9PspLoad`): every firmware file of
8.1 parsed (the RLC parser now also reads the v2.1 restore-list images), the part of each file that becomes each driver microcode ID,
the firmware buffer layout and copy, and the PSP loader options per chip, checked end to end through FirmwarePspSmu's
`AmdFwPspLoader` against its PSP model. The device does not run the load yet (P1).

Wave 2 pass 6 added the memory RAS of 9.8 and 9.2 (`AmdGfx9UmcRas`, `AmdGfx9PcsRas`, D10): UMC error counters, error addresses with
page retirement, the Aldebaran SMU ECC table and poison mode, and the XGMI / WAFL PCS status registers. Classes for the bring-up; the
device does not call them yet (P1).

## Parts

| Section of the document | File | Host test | State |
|---|---|---|---|
| Vega.KernelRegisters.md: every register and field (686 rows: GC, SDMA 4.x, MMHUB 9.4.1, ATHUB, OSSSYS 4.2, SMUIO, PWR, MP, DF), MMIO column checked against the segment bases | `AmdGfx9Registers.hpp` (generated by `generate_registers.py`) | AmdGfx9GoldenTest | complete |
| Vega.GoldenRegisters.md: the 28 golden tables (340 entries), SDMA rows resolved by register name | `AmdGfx9Golden.hpp` (generated) | AmdGfx9GoldenTest | complete; the clear-state extents are generated by `generate_clear_state.py` (G6) |
| 1.1-1.3 chips, IDs, revisions, IP versions; 4.2 bases; 4.3 doorbells; 5.3 GB_ADDR_CONFIG; 6.5 table order; 8.1 file names; 8.3 version gates; 8.4 table sizes; 9.1/9.3 memory parameters; 10.12 SDMA doorbells; 11.8 GDS; 11.9 user-mode limits and flags; 15.1 clock; 15.2 gating sets; 15.5 GFXOFF quirks; 15.6 reset method | `AmdGfx9Chip.hpp/.cpp` | AmdGfx9ChipTest | complete |
| 13.2a MMSCH 1.0 descriptor table and mailbox start (Vega 10 VF) | `AmdGfx9Mmsch.hpp/.cpp` | AmdGfx9MmschTest | complete against a command model; not yet called by the device (I1, P1) |
| 6.1 selections, 6.2 RLC path, 6.3 safe mode, 6.4 GPU clock, 6.5 golden apply, 7.5 step 3/4 constants, 7.6 CP halt, 7.7 steps 2/4/10, 11.8 CU discovery, 15.5 GFXOFF exit poll, 15.6 soft reset | `AmdGfx9Gc.hpp/.cpp` | AmdGfx9GcTest (threads), AmdGfx9GoldenTest | complete against `tests/FakeAmdGfx9Gpu.hpp` |
| 7.1 common block, 7.1a NBIO 7.4 registers and PCIE_BIF RAS, 10.4 MMIO HDP flush and ring bits, 15.2 NBIO 6.1 MG/LS, 15.6 aborted-S3 resume and the doorbell interrupt | `AmdGfx9Nbio.hpp/.cpp` | AmdGfx9NbioTest (threads) | complete against `tests/FakeAmdGfx9Smn.hpp` and the BAR model; gaps G-BIFCG, G-HDPSDMA, G-NBIO25 |
| 14.1-14.3 IH 4.x (both variants), 13.2a PSP PROG_REG for IH_RB_CNTL* on a VF | `AmdGfx9Ih.hpp/.cpp` | AmdGfx9IhTest (threads) | complete against the BAR, doorbell and write-back models; gap G-IHPULSE, G-SOFTRING |
| 14.4 CP interrupt enables, 7.5 step 8 | `AmdGfx9Gc.cpp` (`set_cp_interrupt`, `enable_cp_fault_interrupts`) | AmdGfx9GcTest | complete; gap G-CPFAULT |
| 6.4 / 17 READ_MMR_REG allow list, cached GB_ADDR_CONFIG / DB_DEBUG2 | `AmdGfx9ReadMmr.hpp/.cpp` (AmdgpuCore `IReadMmrSource`) | AmdGfx9ReadMmrTest (threads) | complete |
| 7.2 steps 1-5, 9.1 GART, 9.2 XGMI, 9.4 MTYPE / PTE flags, 9.6 PASID flush, 9.7 fault IV, 10.4 HDP invalidate, 15.2 HDP LS, HDP RAS counter | `AmdGfx9Gmc.hpp/.cpp` (`AmdGfx9Gmc`, `AmdGfx9Gart`, `IGmcPlatform`) | AmdGfx9GmcTest (threads) | complete against the BAR model; VGA, SMU and UMC steps through `IGmcPlatform` (D5, D10); gaps G-VGAREG, G-HDPFIELDS |
| 9.5 hub programming, 9.6 CPU and ring flush, 9.7 fault status, 9.10 MMHUB clock gating | `AmdGfx9Hub.hpp/.cpp`, `AmdGfx9Hubs.hpp` (generated: GFXHUB 1.0/1.1, MMHUB 1.0, MMHUB 9.4.1 with the second Arcturus hub) | AmdGfx9GmcTest (threads, layouts checked against AmdgpuCore's `kGfxhub1_0` / `kMmhub1_0`) | complete for GFXHUB and MMHUB 1.0 / 9.4.1; gaps G-MMHUB17, G-DAGBRV, G-MMHUB94CG |
| hub engine model | `tests/FakeAmdGfx9Hub.hpp`: an invalidation engine on the BAR model (semaphore grant/hold/release, REQ sets ACK, deaf and never-grant modes, overlap and unheld-request counters) | - | - |
| SMN model | `tests/FakeAmdGfx9Smn.hpp`: the SMN space behind PCIE_INDEX2/PCIE_DATA2, write-one-to-clear registers, write and read logs | - | - |
| 11.3 swizzle modes, 11.4 block dimensions, 11.5 surface size, alignment, mip tail, mip-chain layout, epitch, 11.6 element address (thin, thick, MSAA, XOR, PRT, mip tail), per-surface and per-slice pipe-bank XOR | `AmdGfx9Swizzle.hpp/.cpp` | AmdGfx9SwizzleTest (every data equation of Vega.SwizzleEquations.md section 3 on every configuration of section 2, hand-worked layouts, every element of every mip at a distinct address) | complete; decisions D13-D17, gap G-256BMIP |
| Vega.SwizzleEquations.md section 4: the 924 metadata equations (DCC 2D / 3D, HTILE, CMASK) of the six configurations | `AmdGfx9MetaEquations.hpp` (generated by `generate_swizzle.py`, which also writes the test oracle `tests/data/AmdGfx9/AmdGfx9DataEquations.inc` from sections 2 and 3) | AmdGfx9MetadataTest, AmdGfx9SwizzleTest | complete |
| 11.7 metadata: equation choice, metadata pipe bits, metadata surface size, key address with the pipe-bank XOR, scan-out DCC rules, constant encode, CMASK slice grouping, format modifiers | `AmdGfx9Metadata.hpp/.cpp` | AmdGfx9MetadataTest (one key per data block for every configuration, element size, sample count, alignment, with and without mips, thick) | complete; decisions D18-D20, gaps G-METAMIP, G-METAHARVEST, G-V12META |
| Vega.Structures.md: v9_mqd, v9_mqd_allocation, v9_sdma_mqd, the CE/DE IB state and v9_gfx_meta_data (word indices, sizes, nested sizes) | `AmdGfx9Structures.hpp` (generated by `generate_structures.py`, which checks contiguous rows, the "Size:" lines and repeated fields) | AmdGfx9CpTest | complete |
| 10.1 queue placement and SET_RESOURCES mask, 10.3 graphics ring start, 10.5 MQD build / restore, 10.6 KIQ HQD init and fini, MAP_QUEUES / SET_RESOURCES through AmdgpuCore's KIQ, 10.8 soft recovery, compute queue reset and VMID reset, 10.9 wave limit packets | `AmdGfx9Cp.hpp/.cpp` | AmdGfx9CpTest (threads) | complete against `tests/FakeAmdGfx9Kiq.hpp`; decisions D21-D24; B6 needs R2 |
| KIQ model | `tests/FakeAmdGfx9Kiq.hpp`: a KIQ on the BAR and doorbell models that runs NOP, WRITE_DATA (register and memory), COPY_DATA (register to memory) and records SET_RESOURCES, MAP_QUEUES and UNMAP_QUEUES, writes the read pointer back, and can hang | - | - |
| 13.1 SDMA 4: phase quantum, client IDs and ring IDs, queue resume (gfx and page), bare-metal start with direct load, VF order, Arcturus utilisation counter, APU SMU power requests, 13.1.1 MG / LS, 13.1.2 power gating, 13.1.3 fini, trap enable, idle | `AmdGfx9Sdma.hpp/.cpp` (`ISdmaPowerControl` for the SMU owner) | AmdGfx9SdmaTest | complete against the BAR model; decisions D25-D27, gap G-SDMAPGDEF |
| 15.2 MGCG, 3D CGCG, CGCG in safe mode; 7.7 step 6 / 15.3 jump table and power-gating parameters; 15.3 run-time power gating with the GFXOFF order; 7.7 step 8 / 15.3 LBPW and the 11.8 always-on CU masks | `AmdGfx9GfxPower.hpp/.cpp` | AmdGfx9GfxPowerTest | complete against the BAR model; decisions D28-D30 |
| 7.9 clear-state buffer (CSB) and the graphics ring preamble (CP_MAX_CONTEXT, CP_DEVICE_ID, SET_BASE, SET_UCONFIG_REG VGT_INDEX_TYPE) | `AmdGfx9ClearState.hpp/.cpp`, `AmdGfx9ClearStateTable.hpp` (generated by `generate_clear_state.py`, which checks that the rows cover every extent without a hole) | AmdGfx9ClearStateTest | complete |
| 7.7 RLC resume (steps 1-10), 7.10 save/restore list, 7.11 direct loads, gfx v1.0 / RLC v2.x headers | `AmdGfx9Rlc.hpp/.cpp` | AmdGfx9RlcTest (truncation and header bit flips, exact 7.10 sequence, the resume per chip) | complete; decisions D31, D34 |
| 7.12 graphics-core fini and suspend (steps 1-7) | `AmdGfx9GfxFini.hpp/.cpp` | AmdGfx9GfxFiniTest (per-queue HQD banks, the KIQ model) | complete; decision D32 |
| 15.4 power brake, SQ watchdog, wave register reads, debug traps (GC 9.0-9.4.1), 7.5 step 3.9 SQ_CONFIG1 | `AmdGfx9Aldebaran.hpp/.cpp`, `AmdGfx9Gc942Registers.hpp`, `AmdGfx9Gc.cpp` | AmdGfx9AldebaranTest | complete; decision D33, gaps G-SQTIMEOUT, G-GDBG942 |
| registration, `IGpuProbe`, section 18 steps 1-2 | `AmdGfx9Registration.cpp`, `AmdGfx9Device.hpp/.cpp` | AmdGfx9RegistrationTest (apertures, pre-OS display per display IP, GART table through the aperture and MM_INDEX, GTT and firmware buffers, temperature, resume after VRAM loss, every allocation failing, Aldebaran, Renoir discovery good / wrong base / unreadable) | identification, memory placement and probe; no engine bring-up yet (P1) |
| 18 step 1, 4.2: Renoir / Green Sardine IP discovery check | `AmdGfx9Discovery.hpp/.cpp` | AmdGfx9DiscoveryTest (every block removed, every base off by one, too few segments, wrong GC, version report, every truncation, every bit flip with and without resealed checksums, threads) | complete; decision D35 |
| 4.1, 9.1, 9.9: VRAM access, BAR size, VBIOS reservation, VRAM heap, GART table in VRAM, GTT | `AmdGfx9VramAccess.hpp/.cpp`, `AmdGfx9Memory.hpp/.cpp`, `AmdGfx9Gmc.cpp` (`AmdGfx9Gart::attach_vram`) | AmdGfx9MemoryTest (aperture / MM_INDEX split, bounds, PTE half order, rebar walk with loops and huge sizes, reservation per chip, heap, GTT failure paths, quarantine, restore, threads) | complete; decision D37, gap G-VRAMVIEW, request R3 |
| 9.9 pre-OS display state | `AmdGfx9PreOs.hpp/.cpp` (DisplayCore register map) | AmdGfx9RegistrationTest | complete for DCE 12 / 12.1 and DCN 1.0 / 1.0.1 / 2.1; decision D36, gap G-SCL0 |
| 8.1, 8.2, FirmwarePspSmu.md 7.2 step 10 / 8.6.1: the PSP image plan, firmware buffer and loader options | `AmdGfx9PspLoad.hpp/.cpp`, RLC v2.1 lists in `AmdGfx9Rlc.cpp` | AmdGfx9PspLoadTest (Vega 10 bare metal and VF, Arcturus, Raven, Green Sardine, Aldebaran, Renoir refused, every missing file, bad parts, truncation at every length, header bit flips, buffer copy, options, a Vega 20 load through `AmdFwPspLoader`) | complete for the plan; the device run is P1; decisions D38, D39, gap G-PSP1200 |
| FirmwarePspSmu's `IAmdFwDevice`, 15.7 temperature | `AmdGfx9FwDevice.hpp/.cpp` | AmdGfx9RegistrationTest | segment bases, SMN, HDP, GTT buffers, CTF_TEMP on Vega 10/12/20; VRAM-only buffers refused (G-VRAMVIEW); SMU-metrics temperature open (F4) |
| VRAM and discovery models | `tests/FakeAmdGfx9Vram.hpp` (sparse VRAM behind a BAR 0 aperture and MM_INDEX / MM_INDEX_HI / MM_DATA, a store log with the path taken, power loss), `tests/FakeAmdGfx9Discovery.hpp` (a checksummed discovery binary from a list of entries, the 4.2 Renoir entries) | - | - |
| 15.8, Vega.Ras.md: GFX RAS counters, UTC counters, Aldebaran error status and MMHUB 1.7 counters, GDS clear | `AmdGfx9Ras.hpp/.cpp`, `AmdGfx9RasTables.hpp` (generated by `generate_ras.py` from Vega.Ras.md) | AmdGfx9RasTest (table counts and rows, every SE / instance read once per chip, clear on read vs 0 write, UTC preamble / restore and WRITE_COUNTERS, Aldebaran instance decode, hit names, short hit list, GCEA / UTC / MMEA status clears, MMHUB query and reset, chips without RAS, missing GC segment 1 and MMHUB base, GDS clear packet / register order / time-out / refusals, two threads) | counters and GDS clear complete; GPR init and fault cleaner open (G-RASSHADERS); decision D40 |
| 9.8 UMC RAS (UMC 6.1.1, 6.1.2, 6.7.0), 9.2 XGMI / WAFL PCS RAS | `AmdGfx9UmcRas.hpp/.cpp` (`AmdGfx9UmcRas`, `AmdGfx9PcsRas`, `IUmcPlatform`) | AmdGfx9UmcRasTest (addresses and channel tables of all three chips and both dies, both conversions with every hash, the 16 pages, STATUST0 rules, RSMU index mode order, init per chip select, the query order and clears, Arcturus messages and refusal, short record list, CPU-attached part, ECC table v1 / v2 with every truncation and bit flips, poison mode, PCS layouts and masks, dead device, unusable SMN pair, four threads) against `tests/FakeAmdGfx9Umc.hpp` | complete; decision D41; not yet called by the device (P1) |
| 1.5, Vega.Mi300.md 1-2 and the doorbell / routing parts: GC 9.4.3 / 9.4.4 / 9.5.0 identification, XCC / AID partitions, doorbell layout 1 | `AmdGfx9Mi300Topology.hpp/.cpp` | AmdGfx9Mi300TopologyTest | complete for O1; the bring-up of sections 3-9 is O2 |
| UMC model | `tests/FakeAmdGfx9Umc.hpp`: the SMN space behind PCIE_INDEX2/PCIE_DATA2 with one EccErrCnt per chip select selected by EccErrCntSel, an access log, a dead mode | - | - |
| test model | `tests/FakeAmdGfx9Gpu.hpp`: the 512 KiB register BAR (a `RegisterModel`) with GRBM_GFX_INDEX-banked RB/CU/serdes registers, GRBM_GFX_CNTL-banked SH_MEM registers, a safe-mode acknowledge that can be turned off, the GPU clock latch; a test allocator with failure injection | - | - |

The probe maps BAR 5 (512 KiB, 4.1) and reads the NBIO strap (RCC_DEV0_EPF0_STRAP0, segment 2 index 0x0F, 0x11 on NBIO 7.4.0/7.4.1,
0x15 on Aldebaran) for the revision that tells Raven2 from Raven and Picasso (decision D1), and RCC_CONFIG_MEMSIZE (index 0xC3) for the
video memory size. It then maps BAR 2 (4 KiB: every doorbell of 4.3) and BAR 0 (at the Resizable BAR size, capped at VRAM), checks the
Renoir / Green Sardine discovery table, reads the pre-OS display, reserves the 9.9 frame buffer from VRAM offset 0, places the MC
windows (7.2 steps 1-4), allocates and clears the GART table in VRAM, and creates the GTT. It writes no register when BAR 0 is mapped.
Aldebaran's MMHUB 1.7 is in no companion (G-MMHUB17), so its probe places no VRAM.

## Decisions

- D1 Two revisions. `rev_id` is STRAP_ATI_REV_ID (bits 27:24 of RCC_DEV0_EPF0_STRAP0, 1.2): it decides Raven2 (>= 8, 1.1), the
  external revision (1.2), the Raven VM geometry (9.3) and the dropped ASIC reset (15.6). `pci_revision` is the configuration-space byte:
  it decides the Picasso AM4 RLC image (0xC8-0xCF, 0xD8-0xDF), the Vega 10 ACG SMC image (0xC0/0xC1/0xC3) and the GFXOFF quirk boards
  (15.5), whose values only fit in a byte. Vega.md calls both "PCI revision"; the split follows from the value ranges.
- D2 The unit keeps its own base table (`bases()`, from 4.2) instead of AmdgpuCore's fixed tables: 4.2 says MP1 is 0x16000 on every chip
  and lists NBIO with four segments (0x0, 0x14, 0xD20, 0x10400), where the AmdgpuCore table has MP1 0x16200 for Vega 10/12/Raven and NBIO
  with three segments (integration request R1).
- D3 Golden SDMA rows are resolved by the register name (engine from `SDMAn_`, index from the SDMA0 register of the kernel table), not by
  the MMIO column, which repeats 0x0629C for the engines 2 to 7 of `sdma_arct` and `sdma_aldebaran` (gap G8). The generator checks the MMIO
  column for engines 0 and 1 against both SDMA1 bases (0x1460, 0x1860) and fails on any other disagreement.
- D4 Safe-mode enter fails without counting when the RLC does not acknowledge in 100 ms; a call made while the RLC is stopped counts
  (so that its exit pairs) but sends nothing (6.3 step 1).
- D5 The Raven GFXOFF-exit poll has no timeout in the reference driver (15.5); this unit stops after a limit (1 s by default) and returns
  a timeout instead of hanging the caller.

- D6 The NBIO programming is the unit's own (`AmdGfx9Nbio`, register indices of 7.1 / 7.1a checked against the NBIO 6.1 / 7.0 / 7.4
  sections of AmdgpuCore.Registers.md) instead of AmdgpuCore's `AmdCoreNbio`: the latter's `kNbio61` / `kNbio70` / `kNbio74` layouts
  have no RCC_DOORBELL_APER_EN, no SDMA1 range on 7.4, no SDMA engine 2-7 ranges, no MMSCH1 and none of the Aldebaran moves.
- D7 The IH is the unit's own (`AmdGfx9Ih`), on AmdgpuCore's `decode_iv`, `AmdCoreIrqTable` and `AmdCoreWriteback`: `AmdCoreIh` /
  `AmdCoreIhRing` follow AmdgpuCore.md 14 (OSSSYS 6: the retry CAM doorbell at ih + 2, one enable sequence, every write pointer from
  memory), where 14.1-14.3 put the CAM at ih + 3, read rings 1 and 2's write pointer from their register, enable the Vega 20 variant with
  three writes and send a VF's IH_RB_CNTL* writes to the PSP.
- D8 Self-interrupts (client 0, source 0, ring ID 1 or 2 on ring 0) are consumed by the IH and make it process that ring; they are not
  passed to the dispatch table. Rings 1 and 2 are processed only on such a request.
- D9 A VF's NBIO ranges: the SDMA ranges (7.1 step 4) and the IH range (14.2 step 5) are not written on a VF; the self-ring, the
  doorbell aperture and the HDP remap follow 7.1 (the remap is skipped on a VF).

- D10 The hub programming is the unit's own (`AmdGfx9Hub`, register layouts generated from the kernel register companion and the MMHUB
  1.0 section of AmdgpuCore.Registers.md) instead of AmdgpuCore's `AmdCoreVmHub`. Gap list against `AmdCoreVmHub` with `kGfxhub1_0` /
  `kMmhub1_0`: no MMHUB 9.4.1 layout (segment 1, second hub at +0x3000 dwords) and no third hub; no CG registers of 9.10; the VF rules
  of 9.5 (aperture kept on Vega 10, L2 and identity aperture skipped) are not expressed; VM_L2_CNTL3 / CNTL4 are not built from the 9.5
  reset values with the translate-further bank / BIGK sizes; the last-256-KiB aperture bug of Raven2 / Renoir / Green Sardine and the
  PDB0 values are absent; the semaphore and dummy-read rules of 9.6 (MMHUB only, never on a VF / Picasso / Aldebaran; GFXHUB below 9.4.2)
  and the Vega 20 hive heavyweight flush are absent; FAULT_STATUS is read without the dummy read of 9.7. The generator checks every
  register and field the code uses against both tables (and the test compares the layouts field by field with AmdgpuCore's).
- D11 GART entries that are not bound are 0 (not VALID); with `*_PROTECTION_FAULT_ENABLE_DEFAULT` set (the default of 9.5), an access
  there is redirected to the dummy page. 9.1 does not say what unbind writes; the dummy-page PTE would hide a stray access instead of
  reporting it.
- D12 What other owners do inside 7.2 step 5 goes through `IGmcPlatform`: the legacy VGA release (the display owner, M1; the registers
  are in no Vega companion, G-VGAREG), the SMU's MMHUB power-gating request (F3/F4) and the UMC RAS init (D10 item). `hw_init` stops at
  the first failing step and returns which kind failed; it refuses to start (writing nothing) when a hub cannot be programmed (Aldebaran).

- D13 (11.5 step 1) The 32-element pad applies to single-mip, single-sample 2D surfaces in the D and R modes: the document says "a display or
  rotated surface" and the mode is what the address rules see.
- D14 (11.5 steps 5, 9) The mip tail is used only when the surface has more than one mip (a single small mip is one whole block); mip 0 is in
  the tail when its size fits the tail dimensions of step 5; any later first tail mip comes from the prediction of step 9.
- D15 (11.5 step 7) The padding of step 7 is applied as written (with three or more mips outside the tail and RoundHalf = 1 it reserves a
  block even when the surface has no mip 3); the extents of the step 9 positions are a floor, and the only rule for a Z-major thick chain,
  for which step 7 gives no padding.
- D16 (11.5 step 4) Linear mips share the mip-0 pitch and are stacked vertically (the chain height is the sum of the mip heights).
- D17 (11.6) Slice and sample sizes: thick and 3D surfaces are single-sample; R modes are refused for 16-byte elements (the R micro block of
  11.6 does not cover a 4 x 4 block); 3D surfaces in R or 256-byte modes are refused (no 3D form, 11.3, companion section 3).
- D18 (11.7) A mipmapped surface's metadata is addressed in mip-chain coordinates: the mip's position of 11.5 step 9 times the block size
  plus the element's coordinate. The DCC injectivity test passes with this for every configuration.
- D19 (11.7) The modifier's PIPE field is log2 pipes and RB is log2 of all RBs (SEs x RBs per SE); both are set only on DCC modifiers;
  PIPE_XOR_BITS and BANK_XOR_BITS are those of the mode's block (11.6). The field layout is the table of Navi1x.md 11.12.
- D20 (11.7) `display_dcc` follows Mesa's policy as 11.7 states it (APU, 4-byte elements, one RB renders unaligned DCC directly, more
  than 4 CUs retile, else none); it is a policy for the display owner (M1), not a hardware limit.

- D21 (10.6) A KIQ whose HQD does not go inactive within 100 ms of the dequeue request stops `kiq_init` with kTimeout (nothing more is
  written); `kiq_fini` instead forces CP_HQD_ACTIVE = 0, finishes the sequence and still returns kTimeout, so a shutdown leaves the
  queue off.
- D22 (10.6) MAP_QUEUES carries ME = MEC - 1 (0 for MEC1, 1 for MEC2) as 10.6 says; `QueuePlace.me` is the GRBM_GFX_CNTL MEID (1 or 2).
- D23 SET_RESOURCES is built by AmdgpuCore's KIQ, which also sets UNMAP_LATENCY (bits 23:16 of dword 1); 10.6 lists only the queue mask
  and the VMID mask. The test checks the 10.6 fields (mask 0xE000FFFF) and leaves the latency to AmdgpuCore.
- D24 (10.9) The wave-limit defaults written when the limit is lifted (0x07FFFFFF graphics, 0x7F compute) are those of Vega.Mi300.md 8.6,
  the only place that gives them; Vega.md 10.9 names the registers but not the values.
- D25 (13.1) The context-switch extras (PUB_DUMMY_REG2 on SDMA 4.2.2 with firmware 14 or newer, SDMA0_UTCL1_TIMEOUT) are written only when
  context switching is turned on; turning it off clears AUTO_CTXSW_ENABLE only.
- D26 (13.1.2) An APU's SDMA needs the SMU to power it up before init. Without an `ISdmaPowerControl` the start is refused (kNoPowerControl)
  and a refused power-up gives kPowerFailed; nothing is written in either case. Fini asks the SMU to power it down again.
- D27 (13.1) A VF never loads SDMA microcode (the host does) and runs the order of 13.1 for a VF: context switch off, queues stopped,
  engines halted, then per engine SEM_WAIT_FAIL_TIMER_CNTL, the queues and UTC L1, then context switching on and un-halt; no power gating.
- D28 (15.2) The clock-gating writes are made only when the value changes, and a chip whose set lacks a feature gets no write for it. A VF
  writes nothing and answers kOk: the host owns clock gating.
- D29 (15.3) GFX pipeline power gating and static / dynamic per-CU power gating (steps 4-5) are in no chip's power-gating set of 15.2, so
  they are not written. The GFXOFF calls stay paired: an ungate disallows GFXOFF before the first write, a gate re-allows it last, also
  when safe mode fails.
- D31 (7.10, 7.11) The gfx v1.0 and RLC v2.0 / v2.1 header layouts (the 4-byte fields after the 32-byte common header, in the order
  of VolcanicIslandsPolaris.md 8.2, with v2.1 adding the direct register-list length first, FirmwarePspSmu.md 8.3) come from those
  documents: Vega.md says only "from the firmware header". The unit parses them itself (AmdgpuCore has the common header and the MES
  image only) and checks every offset and size against the file.
- D32 (7.12 step 4) Before an APU mode-2 reset only the HQDs that are active are asked to dequeue, and the request is written back to 0
  afterwards (the reset keeps the HQD registers, step 5); one that stays active for 100 ms is forced off (CP_HQD_ACTIVE = 0) and counted.
- D33 (15.4) The power brake writes GC_THROTTLE_CTRL whole ("other fields 0") and changes only PWRBRK_STALL_EN in GC_THROTTLE_CTRL1 and
  PWRBRK_END_STEP in the indirect PWRBRK_STALL_PATTERN_CTRL (read, modify, write), since 15.4 says nothing of their other fields.
- D34 (7.7 step 5) Whether the RLC is "v2.1" is the RLC file's header minor version, also when the PSP loads the RLC: the save/restore
  list (GC 9.2.1, Raven2) and SRM_ENABLE depend on it, so `resume` needs the parsed RLC file on bare metal in every case.
- D35 (18 step 1, 1.3, 4.2) Renoir and Green Sardine: a discovery table that lacks a block the unit or its dependencies address (GC,
  SDMA0, MMHUB, ATHUB, HDP, OSSSYS, NBIF0 as NBIO, MP0, MP1, SMUIO, THM, CLK, DF, UMC 0/1, UVD, DMU, ISP), lists fewer bases than 4.2,
  or has a base that differs, or a GC other than 9.3.0, refuses the device. The other 1.3 versions are "derived" for these chips, so a
  difference is reported (`DiscoveryCheck::version_mismatches`) without refusing.
- D36 (9.9) On DCE 12 / 12.1 the size of the pre-OS frame buffer is taken from the primary surface extent of DCP0 (GRPH_X_END -
  GRPH_X_START by GRPH_Y_END - GRPH_Y_START) because SCL0_VIEWPORT_SIZE, which 9.9 names, is in no companion (G-SCL0). The surface is at
  least the viewport, so the reservation is never smaller than 9.9's. D1VGA_CONTROL is DisplayCore's DVgaControl instance 1.
- D37 (4.1, 9.1) BAR 0 is mapped only at the size the device reports in its Resizable BAR capability (the PCI interface has no BAR size
  query, R3); without the capability every VRAM access goes through MM_INDEX. A GART PTE is written high word first when it becomes
  valid and low word first when it becomes invalid, so the walker never sees a VALID entry with a stale half. A GTT buffer whose unbind or
  TLB flush fails on release is kept (quarantined), never handed back to the allocator while the GPU may still reach it.
- D30 (11.8, 15.3) RLC_PG_ALWAYS_ON_CU_MASK is written per SH (selected through GRBM_GFX_INDEX) with the first two active CUs of that SH;
  RLC_LB_ALWAYS_ACTIVE_CU_MASK is written once with SE 0 / SH 0's candidates (`CuInfo::always_on_lb_mask`), as 11.8 gives one mask.
- D38 (8.2, FirmwarePspSmu.md 8.3) The RLC v2.1 restore-list images: 8.3 lists "version, feature version, size and offset of the
  save/restore list CNTL, GPM and SRM images" without byte positions. The unit reads them as three groups {version, feature version, size
  in bytes, offset in bytes from the file start} at bytes 108-155 (the order of 8.3, one group per image), and only from a header whose
  `header_size_bytes` is at least 156; a shorter v2.1 header has no lists. The PSP gets the three images only when all three are present
  (8.2 loads them as one set with the RLC); a list that does not lie inside the file refuses the file. Units and order were checked
  against the reference driver's `rlc_firmware_header_v2_1` (read only, nothing copied); the document should give the byte layout.
- D39 (8.1, 8.2) Under SR-IOV ("the host loads everything except what the VF must load itself") the VF sends every engine image of its
  plan, and the PSP answers "not supported" for those the host owns (FirmwarePspSmu.md 6.4, which the loader accepts on a VF); only the
  SMU image, which belongs to the host, is left out (and its file is not needed). The `_cap` image (Vega 10, Aldebaran) is sent on a VF
  only and is optional. The PSP takes the SDMA, SMC and CAP images as the payload of their common header (8.6.1 gives no other part);
  SDMA files must have header major 1 (SDMA v1.x, 8.3).
- D40 (Vega.Ras.md 4-6) The Arcturus UTC preamble writes 0 to every count register, the 4K one included: the companion notes that the
  reference driver clears the 2M count twice and never the 4K one, which reads as a slip; the procedure the companion states is
  followed. The Aldebaran UTC ECC status registers are written 0x3 only when they read non-zero ("non-zero means an error was
  latched; writing 0x3 clears them"); GCEA_ERR_STATUS and the six MMEAn_ERR_STATUS are written back with CLEAR_ERROR_STATUS for every
  instance, as the companion says. MMEAn_ERR_STATUS n is at 0x0411 + 0x140 x n, the stride of the MMEA counter blocks of the
  companion's table (checked by a static_assert on the generated table). A SED field, given in the companion's SEC column, counts as
  correctable; a field given only in the DED column as uncorrectable. The GDS clear takes the GDS size from 11.8 (`gds_info`).
- D41 (9.8, 9.2) UMC channel registers are built on dword 0x14000 for all three chips: the Vega 20 and Aldebaran UMC segment 0 base and
  Arcturus' segment 1 (its segment 0 is 0x132C0 with a 0x20 instance stride, which cannot carry the 0x40000 instance stride of 9.8, while
  segment 1 steps by exactly 0x40000 per instance; AmdgpuCore.IpBlocks.md). The RSMU register is RSMU base 0x12000 (AmdgpuCore.IpBlocks.md,
  Vega 20 and Arcturus) + 0x0D91. Selecting a chip select is a read-modify-write of EccErrCntCsSel (and EccErrInt = 1 on UMC 6.1);
  EccErrCntEn is left as found. STATUST0 is written 0 whenever it read non-zero (after the address, if any, was taken), and an all-ones
  64-bit STATUST0 is a lost device (kDeviceLost, nothing counted from it). A DF C-state message the SMU refuses on Arcturus is reported
  in `UmcQuery::df_cstate_failed` and the query still runs, as the reference driver only warns. The ECC table path masks the address
  words with ErrorAddr [55:0] like the register path, refuses a table shorter than its 32 entries before counting anything, and gives
  a version-2 correctable address as one log record (converted, not expanded to 16 pages: it is not retired). The PCS counts are
  `popcount` of the status (after the Aldebaran mask) and the layout's error-bit mask; the mask register is read only for a status that
  is non-zero. The two short 9.8 channel-index tables are typed into `AmdGfx9UmcRas.cpp` (44 rows of 4 or 8) rather than generated.

## Checklist

Bring-up order of section 18, with every other section of the document placed where the bring-up needs it. `[x]` done and tested on
the host, `[ ]` open, `[gap]` recorded below as an open gap.

### A. Identification and bus (1, 4, 18.1-18.2)

- [x] A1 Generated register tables from Vega.KernelRegisters.md (686 rows, MMIO checked) and golden tables from Vega.GoldenRegisters.md
  (28 tables, 340 entries), by `generate_registers.py`.
- [x] A2 Chip identification by PCI ID (all 41 IDs of 1.1) and strap revision (Raven/Picasso/Raven2, Renoir/Green Sardine), strap index
  per NBIO version.
- [x] A3 External revision and family (1.2, 17); IP versions per chip (1.3); display and video IP per chip.
- [x] A4 Segment bases of 4.2 for every chip (Arcturus MMHUB segments, Arcturus/Aldebaran SDMA engines in segment 1, Renoir extra
  segments).
- [x] A5 Renoir / Green Sardine: parse the on-chip IP discovery table (AmdgpuCore `load_discovery`) and check it against the expected
  bases of 4.2 before use (`AmdGfx9Discovery`, the device refuses a mismatch; AmdGfx9DiscoveryTest, AmdGfx9RegistrationTest).
- [x] A6 Doorbell layouts of 4.3 (Vega 10 and Vega 20 layouts), dword/BAR conversions, SDMA page-queue doorbells (10.12), IH doorbell
  range size per NBIO (7.1 step 5).
- [x] A7 Registration (one pattern per device ID, display class) and the probe instance: BAR 5 mapping, strap and memsize reads, dead
  device refusal, resume re-check.
- [x] A8 Map BAR 2 (doorbells) and BAR 0 (VRAM aperture, at the Resizable BAR size; MM_INDEX for the rest); reserve the VBIOS frame
  buffer (9.9) from the pre-OS display read through DisplayCore (D36, D37; AmdGfx9MemoryTest, AmdGfx9RegistrationTest).
- [x] A9 GB_ADDR_CONFIG values and decode (5.3), read from the register on GC 9.3.0/9.4.x.

### B. Register access (5, 6)

- [x] B1 SOC15 addressing of GC, SDMA engines, MMHUB, ATHUB, SMUIO, PWR (4.2) with refusal of missing segments.
- [x] B2 GRBM_GFX_INDEX and GRBM_GFX_CNTL selections as scoped, locked objects restoring broadcast / 0 (6.1); threads test.
- [x] B3 RLC path for a VF (6.2) through AmdCoreRlcg (legacy GC write), plain MMIO on bare metal; refusal and timeout reported.
- [x] B4 RLC safe mode with nesting and timeout (6.3).
- [x] B5 GPU clock counter: RLC capture with GFXOFF held off; Renoir SMUIO TSC upper-lower-upper (6.4).
- [ ] B6 GC 9.0.1 VF clock read through the KIQ COPY_DATA (6.4), with the KIQ (G9). Blocked on R2: AmdgpuCore's `AmdCoreKiq` has
  register read and write but no 64-bit COPY_DATA from the GPU clock (source 9), and a second writer on the KIQ ring would race its lock.
- [x] B7 Read-register query allow list and cached GB_ADDR_CONFIG / DB_DEBUG2 (6.4, 17.2).
- [x] B8 Dummy read before VM_L2_PROTECTION_FAULT_STATUS and after the invalidate request below GC 9.4.2 (6.4, 9.6, 9.7).

### C. NBIO common block (7.1, 7.1a)

- [x] C1 NBIO 6.1 PCIE_CONFIG_CNTL / PCIE_CI_CNTL init over SMN; NBIO 7.4.4 BACO_CNTL clear.
- [x] C2 HDP flush remap (0x7F000 with 4 KiB pages, not on a VF).
- [x] C3 Doorbell aperture enable; SDMA doorbell ranges (engines 2-7 indices on NBIO 7.4, Aldebaran engine 4).
- [x] C4 IH doorbell range (with A6 sizes); self-ring aperture (NBIO 6.1, 7.4); fini/suspend disable.
- [x] C5 NBIO 7.4 registers of 7.1a (BIF_FB_EN, BIF_DOORBELL_INT_CNTL, BIF_INTR_CNTL, GPU_HDP_FLUSH_REQ/DONE).
- [x] C6 PCIE_BIF RAS (7.1a): status read, counting, clearing, interrupt path without the BIF ring.
- [x] C7 Aborted-S3 resume reset (7.1, 15.6).

### D. Memory controller and hubs (7.2, 9)

- [x] D1 FB location / offset, VRAM size, XGMI node offset (9.2 registers per chip).
- [x] D2 GART size, DMA mask, VM geometry, first KFD VMID, apertures (9.1, 9.3) as chip facts.
- [x] D3 GART table allocation and the page-table layout (translate-further PDE rules of 9.3): `AmdGfx9Gart` over memory the caller
  provides or in VRAM (`attach_vram`, allocated from `AmdGfx9VramHeap` by the device), kernel PTEs, bind/unbind with range and address
  checks, the context geometry, the GTT on top of it (AmdGfx9GmcTest, AmdGfx9MemoryTest, AmdGfx9RegistrationTest).
- [x] D4 MMHUB/ATHUB golden tables applied in the GMC order (7.2 step 5.1) through AmdGfx9Gc::apply_golden_step.
- [ ] D5 VGA disable on chips with display; MMHUB power gating request (Raven, Raven2); HDP init (HDP 4.2.1 MMHUB_GCC, 4.4.0 watermark).
  (Done: HDP init, the order and the `IGmcPlatform` calls. Open: the VGA write itself (G-VGAREG, with M1) and the SMU message (F3/F4).)
- [x] D6 (decision D10) Hub programming of 9.5 (GFXHUB 1.0/1.1, MMHUB 1.0/9.4/1.7, Arcturus MMHUB1), system aperture with the last-256 KiB bug. MMHUB 1.7 (Aldebaran) is G-MMHUB17.
- [x] D7 TLB invalidation per VMID and by PASID, Vega 20 XGMI heavyweight flush (9.6). The ring form (`AmdGfx9Hub::ring_flush`) gives
  the words; the KIQ PASID packet waits for G9.
- [ ] D8 Fault handling, retry faults (9.7). (Done: IV decode and hub mapping, FAULT_STATUS with the dummy read and the clear, the
  interrupt enables, retry configuration in the hub init. Open: the retry-fault path (CAM, soft ring, G-SOFTRING), which needs the VM
  manager of G10.)
- [x] D9 PTE flags and MTYPE (9.4).
- [x] D10 UMC RAS (9.8), XGMI/WAFL PCS RAS (9.2): `AmdGfx9UmcRas` (channel addressing of UMC 6.1.1 / 6.1.2 / 6.7.0, the RSMU index
  mode, Arcturus' DF C-state messages through `IUmcPlatform`, counter init, the query with its counter reset, the error-address pass with
  both conversions, the 16 UMC 6.7 retired pages and the STATUST0 clear, the Aldebaran SMU ECC table versions 1 and 2, poison mode, the
  CPU-attached refusal) and `AmdGfx9PcsRas` (the PCS status registers of every chip, the Aldebaran masks, query and reset),
  AmdGfx9UmcRasTest, decision D41. The GMC's `IGmcPlatform::umc_init` (7.2 step 5.7) is to call `AmdGfx9UmcRas::init` when the device
  is wired (P1); the ECC table itself comes from the SMU (F3/F4).
- [x] D11 MMHUB clock gating (9.10). Raven medium grain is G-DAGBRV; Arcturus is G-MMHUB94CG.

### E. Interrupt handler (14)

- [x] E1 IH 4.x versions and rings (OSSSYS 4.0 vs 4.2 layouts, 14.1) on AmdgpuCore's IH code.
- [x] E2 IH init (14.2), ring read (14.3), graphics interrupt sources and enables (14.4, 7.5 step 8).
- [x] E3 IH_RB_CNTL through PSP PROG_REG on a VF (13.2a).

### F. PSP, SMU and thermal (7.4, 8, 15.7)

- [x] F1 Firmware file names per chip and engine (8.1), MEC2 presence, jump-table count and CP table size (8.4).
- [x] F2 Firmware version gates of 8.3 (CP warning, write-then-wait, cleaner shader, enlarged MEC doorbells, SDMA page queue and context
  switch, 32-bit predication, Aldebaran XNACK chaining, Raven GFXOFF RLC rule, Raven kicker).
- [ ] F3 PSP start and load order (8.2) through FirmwarePspSmu. (Done: the image plan `AmdGfx9PspLoad`: every file of 8.1 parsed, the
  part of each that becomes each microcode ID (CE/PFP/ME without the jump table, MEC1/MEC2 code and jump tables, RLC_G and the v2.1
  restore lists, SDMA per file or shared across the engines, SMC, CAP on a VF), the 4 KiB firmware-buffer layout and copy, the loader
  options per chip, and an end-to-end Vega 20 load through `amd_fw::AmdFwPspLoader` against FirmwarePspSmu's PSP model
  (AmdGfx9PspLoadTest, decisions D38, D39). Open: running it from the device (the firmware buffer and the PSP object, the TA hooks with
  FirmwarePspSmu's RAS / XGMI TA classes, PrepareMp1ForUnload through the SMU) as part of P1; Renoir's MP0 12.0.0 has no FirmwarePspSmu
  variant (G-PSP1200, R4).)
- [ ] F4 Temperature for the probe through FirmwarePspSmu's THM layouts (15.7); SMU start. (Done: CTF_TEMP through `AmdFwThermal` on
  Vega 10/12 (THM 9.0) and Vega 20 (THM 11.0.2), all-ones refused; the firmware device adapter. Open: Raven family, Renoir, Arcturus and
  Aldebaran read the temperature from the SMU metrics table, which needs the SMU started after the PSP load (F3); they report -1.)

### G. Graphics core (7.5-7.12, 10.1-10.10)

- [x] G1 Golden tables in the order of 6.5 per chip (Aldebaran die table, VF skip, RLC-path registers).
- [x] G2 Constants init: GRBM_CNTL.READ_TIMEOUT, active RB mask, CU discovery with user masks and always-on masks, SH_MEM per VMID, GDS/
  GWS/OA clears, SQ_CONFIG (Arcturus), TCP hash (7.5 steps 3-4, 11.8).
- [x] G3 SQ_CONFIG1.DISABLE_XNACK_CHECK_IN_RETRY_DISABLE on Aldebaran with MEC >= 98 (7.5 step 3.9): index 0x37A and bit 12 from 15.4
  (`AmdGfx9Gc942Registers.hpp`), `AmdGfx9Gc::init_sq_config`, AmdGfx9AldebaranTest.
- [x] G4 CP graphics and MEC halt/start words with the 50 us wait (7.6).
- [x] G5 RLC stop (serdes waits, GUI-idle interrupts off), RLC start, CSB address registers (7.7 steps 2, 4, 10).
- [x] G6 Clear-state buffer build and preamble (7.9) from the clear-state extents of Vega.GoldenRegisters.md: `generate_clear_state.py`,
  `AmdGfx9ClearState`, AmdGfx9ClearStateTest.
- [x] G7 RLC v2.1 save/restore list (7.10), jump table restore and power-gating parameters (7.7 steps 5-6, 15.3), LBPW (7.7 step 8),
  RLC_SPM_MC_CNTL (step 9), the whole RLC resume of 7.7: `AmdGfx9Rlc::resume`, `load_save_restore_list`, AmdGfx9RlcTest (decision D34).
- [x] G8 Direct microcode load without PSP (7.11, 7.7 step 7): `AmdGfx9Rlc::load_gfx_microcode`, `load_mec_microcode`,
  `load_rlc_microcode`, the header parsers (decision D31), AmdGfx9RlcTest.
- [x] G9 KIQ on MEC2 pipe 1 queue 0, SET_RESOURCES, MAP/UNMAP_QUEUES, KIQ fini (10.6), on AmdgpuCore's KIQ: `AmdGfx9Cp::kiq_init`,
  `kiq_fini`, `map_kernel_queues`, AmdGfx9CpTest (exact HQD sequences, the RLCG path on a VF, a stuck dequeue, a hung KIQ).
- [x] G10 MQD layout (10.5, Vega.Structures.md) and kernel compute queues: `AmdGfx9Structures.hpp`, `AmdGfx9Cp::init_mqd`, the
  placement of 10.1, AmdGfx9CpTest.
- [ ] G11 Graphics ring start (10.3), write-back memory (10.2), ring tests (7.8 step 7). (Done: `AmdGfx9Cp::gfx_ring_start`, AmdGfx9CpTest.
  Open: the bring-up that allocates the write-back slots and runs AmdgpuCore's `ring_test_pm4` on every ring.)
- [ ] G12 Kernel packets on the rings (10.7), recovery packets and queue resets (10.8), preemption (10.9), cleaner shader (10.10). (Done:
  soft recovery, compute queue reset and VMID reset of 10.8, the wave-limit packets of 10.9, AmdGfx9CpTest. Open: the 10.7 packet set
  beyond AmdgpuCore's writer, the preemption sequence and the cleaner shader.)
- [x] G13 Hardware fini and suspend (7.12): the graphics-core steps 1-7 in `AmdGfx9GfxFini::fini` (AmdGfx9GfxFiniTest, decision D32);
  the blocks after it are `AmdGfx9Sdma::fini`, `AmdGfx9Gmc::gart_disable`, `AmdGfx9Ih::disable`, `AmdGfx9Nbio::hw_fini` (their own
  tests), called in that order by the device once the bring-up is wired (P1). The DCN 1.0 SDPIF save is M1.

### H. SDMA 4 (13.1)

- [ ] H1 SDMA golden tables (through G1's apply), un-halt, context switch, gfx and page queues, UTC L1, ring tests. (Done:
  `AmdGfx9Sdma::start` and `resume_queue` for bare metal and a VF, AmdGfx9SdmaTest. Open: the bring-up running AmdgpuCore's
  `ring_test_sdma` on every queue.)
- [x] H2 SDMA clock and power gating (13.1.1, 13.1.2), fini (13.1.3): `AmdGfx9Sdma::set_medium_grain_clock_gating`, `set_light_sleep`,
  `init_power_gating`, `fini`, AmdGfx9SdmaTest. Gap G-SDMAPGDEF.

### I. Video and others (13.2, 13.2a, 13.3)

- [ ] I1 Video per VideoCodecs.md (UVD 7 / VCE 4, VCN 1.0 / 2.x).
- [x] I2 MMSCH 1.0 descriptor table for a Vega 10 VF (13.2a). `AmdGfx9MmschTable` writes the 8-dword header and the UVD 7.0
  (steps 1-8, PSP and driver-loaded windows, the instance-0 OFFSET0 quirk, harvested instance skipped whole) and VCE 4.0 (steps 1-6)
  lists in either append order; `mmsch_start` programs VCE_MMSCH_VF_CTX_ADDR/VMID/SIZE, clears RESP, has the ring owner zero the
  UVD encode ring's write pointer and doorbell (`IMmschRingReset`), writes HOST = 0x10000001 and polls RESP 1000 x 10 us
  (kTimeout; kDeviceLost on an all-ones read). AmdGfx9MmschTest runs the lists through a model of the four command types and checks
  the register state they leave, the exact header and encodings, every truncated buffer size, bit flips of the command type, bad
  ring sizes/addresses/firmware sizes, other chips, and the start's order, alignment, late answer, time-out and dead device. Calling
  it from the device (a Vega 10 VF's video hw_init) belongs to I1 and P1. Gap G-MMSCHVCE.
- [gap] I3 ISP 2.0 (Raven family): no public documentation (13.3, 19).

### J. Power and clocks (15)

- [x] J1 Reference clock rule (15.1), clock-gating and power-gating sets per chip (15.2).
- [x] J2 Graphics clock-gating sequences MGCG, 3D CGCG, CGCG inside safe mode (15.2): `AmdGfx9GfxPower::set_clock_gating` and the three
  single sequences, AmdGfx9GfxPowerTest. NBIO 6.1 MG and LS: AmdGfx9Nbio, AmdGfx9NbioTest. HDP LS: AmdGfx9Gmc::set_hdp_light_sleep,
  AmdGfx9GmcTest. MMHUB MG/LS: D11.
- [x] J3 Graphics power gating on Raven family and Renoir (15.3): `AmdGfx9GfxPower::init_power_gating`, `set_power_gating`,
  AmdGfx9GfxPowerTest (decision D29).
- [x] J4 Aldebaran specifics (15.4): power brake, SQ watchdog (config, the per-CU walk, the driver's wave-slot rule), wave register
  reads, debug traps of the older parts: `AmdGfx9Aldebaran`, AmdGfx9AldebaranTest (decision D33). The GC 9.4.2 debug traps are
  G-GDBG942; which status bit is which wave is G-SQTIMEOUT.
- [x] J5 GFXOFF use, quirk boards, the exit poll (15.5).
- [ ] J6 GFXOFF allow/disallow through the SMU.

### K. Reset and RAS (15.6, 15.8, Vega.Ras.md)

- [x] K1 Reset method per chip (15.6) and the Raven-family dropped reset rule.
- [x] K2 Graphics soft reset and RLC-only reset (15.6).
- [ ] K3 Mode 1 / mode 2 / BACO sequences through AmdgpuCore and FirmwarePspSmu; BACO on a RAS chip with the doorbell interrupt off.
- [ ] K4 GFX RAS: EDC init, error counters, fault cleaner, GDS clear, GPR init (15.8, Vega.Ras.md). (Done: `AmdGfx9Ras`: the counter
  query and reset of every GC counter register of Vega 20, Arcturus and Aldebaran from the generated tables, the UTC groups of both
  layouts, the Aldebaran error-status registers and MMHUB 1.7 counters, the GDS clear on a compute ring, AmdGfx9RasTest, decision D40.
  Open: the GPR initialisation and the fault cleaner, whose shader binaries the document describes but does not give (G-RASSHADERS);
  calling the GDS clear and the counter reset from the cold-boot bring-up is P1.)

### L. User interface and rendering (11, 17)

- [x] L1 User-mode limits and flags of 11.9, GDS/GWS/OA sizes of 11.8.
- [gap] L2 Device-info values of 17 through AmdgpuCore's `IAmdInfoDevice::device_state` (`AmdInfoDeviceState`): 17 gives the family,
  the external revision, GB_ADDR_CONFIG, the CU bitmap and the always-on mask, the GDS sizes and the read-register list (all
  implemented: A3, A9, G2, L1, B7), but not wave_front_size, max_gprs, max_texture_channel_caches, gs_vgt_table_depth,
  gs_prim_buffer_depth, max_gs_threads, double_offchip_lds_buf, ce_ram_size or the cache sizes the structure also carries (G-DEVINFO).
- [x] L3 Swizzle modes, block dimensions, mip layout and element address (11.3-11.6, Vega.SwizzleEquations.md): `AmdGfx9Swizzle`,
  AmdGfx9SwizzleTest. 256-byte modes with mips: G-256BMIP.
- [x] L4 Metadata DCC/HTILE/CMASK/FMASK (11.7): `AmdGfx9Metadata`, AmdGfx9MetadataTest (FMASK is a swizzled data surface, addressed by
  L3; its CMASK is the CMASK equation). Open gaps G-METAMIP, G-METAHARVEST, G-V12META. The image-descriptor words of 11.7 are built by
  user-mode drivers, never by the kernel, and are not part of this unit.

### M. Display (12)

- [ ] M1 DCE 12 / DCN 1.0 / DCN 2.1 through DisplayCore; DCN 1.0 SDPIF save/restore over S3 (9.9).

### N. Quirks (16)

- [ ] N1 Section 16 workarounds not covered by the items above.

### O. GC 9.4.3 and later (1.5, Vega.Mi300.md)

- [x] O1 Identification of GC 9.4.3/9.4.4/9.5.0, XCC/AID partitions, doorbell layout 1: `AmdGfx9Mi300Topology` (GC version from the
  discovery entry, external revision, SDMA image; GET_INST over the XCC/SDMA/VCN masks, AID presence from the SDMA groups, VM hub
  numbers, IH node to logical XCC; compute status/CP_HYP_XCP_CTL/capability and NPS status/capability decode, the validity,
  compatibility and auto rules, the per-XCC CP_HYP_XCP_CTL of a direct switch, the PSP 0x27 command body, the partition instance
  masks of Vega.Mi300.md 2.3 and the memory partition of a compute partition; doorbell layout 1, the NBIO 7.9 DOORBELL0/S2A routing
  words for every SDMA slot, the IH and VCN, the XCC_DOORBELL_FENCE values, the SMN address of another AID; the XCC-local packet
  register offset and the GC 9.4.3 golden values), AmdGfx9Mi300TopologyTest. Using them in a bring-up is O2.
- [ ] O2 Bring-up of Vega.Mi300.md sections 3-9.

### P. Device bring-up

- [ ] P1 Device wiring: the registered probe instance runs the bring-up order of section 18 with the classes above (NBIO, GMC and the
  hubs, IH, PSP and SMU (F3/F4), GC constants, RLC resume, CP resume with the KIQ and the rings, SDMA, ring tests) and the fini of 7.12
  in the order of G13. Needs F3 (no microcode without the PSP) and A8 (no write-back, ring or MQD memory without the VRAM aperture).

## Never run on hardware

Everything. In particular the strap index per NBIO version (A2), the probe's VRAM size from RCC_CONFIG_MEMSIZE on APUs, and the RLCG
path (B3) have only been checked against register models. The NBIO SMN accesses, the PCIE_BIF RAS clearing order and the IH
enable writes of both variants (pass 2) have likewise only met the models of `tests/FakeAmdGfx9Gpu.hpp` and `tests/FakeAmdGfx9Smn.hpp`. The hub init values, the
invalidation-engine handshake (`tests/FakeAmdGfx9Hub.hpp` models the semaphore and ACK as 9.6 describes them), the XGMI and HDP writes
(pass 3) have only been compared with the document. The MMSCH 1.0 table and mailbox (I2) have only met the command model of
AmdGfx9MmschTest; no Vega 10 VF was available.

## Open gaps

- G-GDS: GC 9.3.0 (Renoir, Green Sardine) is missing from the GDS table of 11.8. The reference driver falls through to its default
  case (64 KiB, GDS_COMPUTE_MAX_WAVE_ID 0x7FF); that value is used and should be added to the document.
- G-RAVENVM: 9.3 gives "as set by the size" for the later Raven revisions and then says they keep three levels; the unit uses 3 levels
  with translate-further. A hardware run (or the document owner) should confirm.
- G-MEC2SJT: 8.1 says GC 9.4.2 loads no separate MEC2 image, but also names `aldebaran_sjt_mec2.bin` for Aldebaran under SR-IOV. The
  unit loads no MEC2 image on Aldebaran (VF or not).
- G-PCLINES: 11.9 gives no parameter-cache line count for Arcturus and Aldebaran (no graphics pipe); the unit reports 0.
- G8 (companion): `sdma_arct` and `sdma_aldebaran` repeat MMIO 0x0629C for every engine-2-and-up row, and `sdma_aldebaran` has the row
  "SDMA3 | SDMA2_UTCL1_TIMEOUT". The register name is used (D3); the companion should be corrected.
- I3 ISP 2.0: no public register documentation (Vega.md 19).
- G-BIFCG: 15.2 gives the BIF (NBIO) medium-grain clock gating and light sleep sequences only for NBIO 6.1, while the clock-gating
  flags of Vega 20 and the Raven family include BIF MGCG/LS (and Picasso, Raven2, Renoir BIF LS). `set_medium_grain_clock_gating` /
  `set_light_sleep` return kAbsent on NBIO 7.0 and 7.4 rather than writing registers the document does not name.
- G-HDPSDMA: 10.4 says an SDMA ring's HDP flush waits on SDMA0's bit << engine, but 7.1a reserves GPU_HDP_FLUSH_REQ/DONE bits 12-20 for
  the firmware, which is where Arcturus engines 2-7 and Aldebaran engines 2-4 would land. `hdp_flush_bit` refuses engines 2 and up; the
  document should say which bit those engines use.
- G-NBIO25: 1.3 derives NBIO 2.5.0 for Renoir and says the NBIO 7.0 init clears bit 23 of `RCC_DEV0_EPF6_STRAP4` only for it, while 7.1
  step 1 says NBIO 7.0 does nothing "for these chips". The register's index is in no companion; the unit writes nothing on Renoir.
- G-MMSCHVCE: 13.2a's VCE step 5 entry (RMW VCE_STATUS mask JOB_BUSY, data ~JOB_BUSY) is written with the words exactly as listed;
  under the (old & mask) | data rule it sets every bit but JOB_BUSY, the mirror of the bare-metal start. Which reading the MMSCH
  applies needs a Vega 10 VF (document section 19). The register dword offsets in the command headers are absolute (segment base +
  offset), the reading of "register dword offset" with the bases of 4.2; this also needs a VF to confirm.
- G-MMSCH61: 7.1 step 4 lists BIF_MMSCH0_DOORBELL_RANGE at 0x1D3 without a version, but the NBIO 6.1 register list of
  AmdgpuCore.Registers.md has no such register; `set_mmsch_doorbell_range` returns kAbsent on NBIO 6.1 (Vega 10 VF video, I2).
- G-IHPULSE: 14.3 says to "pulse" WPTR_OVERFLOW_CLEAR after an overflow; 13.2a calls the PSP-routed form a "0-then-1 pulse". The unit
  writes 1 then 0 (the field is a write-one clear, and leaving it 1 would hide the next overflow); the enable step of the Vega 20 variant
  writes 0, 1, 0 as 14.2 step 8 says.
- G-SOFTRING: the 16 KiB soft ring of 14.1 (faults re-queued by software) belongs to the retry-fault path (D8 of 9.7, not yet written);
  `AmdGfx9Ih` only marks it enabled (14.2 step 9).
- G-CPFAULT: 7.5 step 8 / 14.4 do not say whether the bad-opcode and privileged-register enables are also set on the MEC1 pipes; the unit
  sets them on CP_INT_CNTL_RING0 only (and nothing on Arcturus / Aldebaran, which have no graphics ring). `set_cp_interrupt` can set
  them per MEC1 pipe when the compute bring-up (G10) needs it.
- G-RASPOLL: the PCIE_BIF RAS interrupt routine (7.1a step 4) reaches SMN through the PCIE pair, whose lock may sleep; it is meant for the
  deferred part of the interrupt path, not the fast routine.
- G-MMHUB17: Aldebaran's MMHUB 1.7 registers are in no companion (Vega.KernelRegisters.md has MMHUB 9.4.1 only, AmdgpuCore.Registers.md
  MMHUB 1.0). `hub_layout` returns null for it, every hub call answers kAbsent and `AmdGfx9Gmc::hw_init` refuses Aldebaran before writing
  anything. Vega.md 9.5 gives only the MMHUB 1.7 differences (VM_L2_PROTECTION_FAULT_CNTL2 0xB88, VM_L2_CNTL4 0xB97, the DAGB snoop
  override 0x5E / 0x5F with stride 0x80); the context, aperture, L1 TLB, L2 and invalidation-engine indices the other steps need are
  in no document, so a layout cannot be built from those three. The companion needs the MMHUB 1.7 rows.
- G-DAGBRV: 9.10 says Raven uses DAGB0_CNTL_MISC2_RV for medium-grain gating, whose index is in no companion; medium grain answers kAbsent
  on the Raven family (light sleep, ATC_L2_MISC_CG only, works).
- G-MMHUB94CG: the clock-gating flags of Arcturus include MC MGCG/LS, but 9.10 describes MMHUB 1.0 only and MMHUB 9.4.1 has no
  ATC_L2_MISC_CG / DAGB rows in the companion; both calls answer kAbsent there.
- G-HDPFIELDS: 7.2 step 5.4 names HDP_MISC_CNTL.FLUSH_INVALIDATE_CACHE, HDP_MISC_CNTL.READ_BUFFER_WATERMARK and
  HDP_MMHUB_CNTL.HDP_MMHUB_GCC without their bit positions. Bits 0, 15:14 and 1 were taken from the HDP 4.0 register header of the
  reference tree; the companion should list them.
- G-VGAREG: 7.2 step 5.2 writes VGA_HDP_CONTROL.VGA_MEMORY_DISABLE and VGA_RENDER_CONTROL.VGA_VSTATUS_CNTL, but neither register's SOC15
  index is in a Vega document. The step is `IGmcPlatform::release_legacy_vga`, for the display owner (M1).
- G-IHLUT: the OSSSYS 4.x IH_VMID_0_LUT (PASID per VMID for the IH, 9.6 / 14) is in no companion; the PASID flush walks ATHUB's
  ATC_VMID0_PASID_MAPPING instead, which 9.6 names.
- G-UMCECC: the MCUMC control register indices for the Vega 10/12 ECC interrupt are not given (9.8 covers only UMC 6.1.1 / 6.1.2 /
  6.7.0, which D10 implements). Vega 10 and Vega 12 therefore get no UMC ECC interrupt setup; `AmdGfx9UmcRas::supported` is false
  for them.

- G-256BMIP: the mip-tail offsets of 11.5 step 5 (MipTailOffset256B[i + 20 - n] x 256) do not fit a 256-byte block (n = 8 gives
  offsets of 768 bytes and more), and the document gives no other placement for the mips of a 256-byte mode. `compute_layout` returns
  kUnsupported for a 256-byte mode with more than one mip.
- G-METAMIP: 11.7 gives metadata equations "with mips" but not the coordinate a mip inside the mip tail takes in them (the tail mips
  share one block at byte offsets, with no 2D position). `meta_address` returns kUnsupported for a tail mip; the mips outside the tail
  use mip-chain coordinates (D18).
- G-METAHARVEST: the metadata equations of Vega 20 and Renoir are generated for one GB_ADDR_CONFIG (4 SEs x 4 RBs, 1 SE x 2 RBs); a
  board whose register reports fewer SEs or RBs needs equations the companion does not have. `meta_config` returns nothing for such a
  value, so no metadata is described rather than a wrong layout.
- G-V12META (companion): every aligned (pipe- and RB-aligned) metadata equation of Vega 12 (GC 9.2.1) in Vega.SwizzleEquations.md 4.2
  maps two different data blocks to one key: x4 and y4 occur in it only as x4 ^ y4 (for example DCC 4 B, 1 sample, no mips: the 8 x 8
  blocks at (16, 0) and (0, 16) share key 0). Every other configuration, and the unaligned Vega 12 tables, give each block its own key.
  The aligned Vega 12 equations are refused (`find_meta_equation` returns null) until the companion's generator is fixed;
  AmdGfx9MetadataTest keeps the collision as a check so that a corrected companion makes it fail.

- G-SQTIMEOUT (J4): 15.4 and 19 leave open which bit of SQ_TIMEOUT_STATUS belongs to which SIMD and wave (the header gives one 32-bit
  WAVE_TIMEOUT field; the driver tests (i << 1) & status). `timeout_wave_slots` implements the driver's rule and says so; the report
  itself (which CUs timed out, the status value) does not depend on it. Needs the hardware experiment of section 19.
- G-GDBG942 (J4): the GC 9.4.2 debug-trap registers (SPI_GDBG_PER_VMID_CNTL, SPI_GDBG_TRAP_DATA0/1) have no index in any Vega document:
  Vega.KernelRegisters.md is the GC 9.0 layout (0x11D3 is SPI_GDBG_TRAP_MASK there), Vega.Mi300Registers.md gives
  SPI_GDBG_PER_VMID_CNTL for GC 9.4.3 only and no TRAP_DATA registers. `init_debug_traps` answers kBadArgument on Aldebaran.
- G-DEVINFO (L2): the DEV_INFO values listed under L2 are in no Vega document; the companion should give them per chip (the reference
  driver's gfx config).
- G-SCL0: 9.9 sizes the DCE 12 pre-OS reservation from SCL0_VIEWPORT_SIZE, whose index is in no Vega or DisplayCore companion. The unit
  uses the DCP0 surface extent (D36); the register should be added to a companion.
- G-VRAMVIEW: FirmwarePspSmu asks for `Placement::Vram` buffers (SR-IOV and XGMI private buffers, VRAM-only SMU tables) with a CPU view;
  the shared layer gives no CPU byte view of BAR 0 (R3), so the unit refuses them. Gtt and VramOrGtt buffers are served from the GTT.
- G-SDMAPGDEF: 13.1.2 has the power-gating init keep SDMA0_POWER_CNTL's ON_OFF_CONDITION_HOLD_TIME and ON_OFF_STATUS_DURATION_TIME at
  their defaults, but the document does not give the default values. `init_power_gating` leaves those fields as the register holds them
  (the reset values) and sets only PG_CNTL_ENABLE and CTXEMPTY_INT_ENABLE.

- G-RASSHADERS (K4): 15.8 describes the GPR-initialisation shaders (VGPR 38 / 548 dwords, SGPR 14 dwords; Aldebaran 133 / 121 / 89 /
  565 dwords) and the 6-dword fault-cleaner shader by what they do, and says the binaries are not reproduced. Without the machine code
  (or an encoding companion for the GFX9 shader ISA to assemble it from) the dispatches cannot be built, so `AmdGfx9Ras` has no GPR
  init or fault cleaner; the document should carry the shader words (or the assembly and the encodings).

- G-PSP1200: Vega.md 1.3 gives Renoir MP0 12.0.0, but FirmwarePspSmu's `psp_traits` knows 12.0.1 (Green Sardine) and not 12.0.0, so
  `psp_supported(Chip::kRenoir)` is false and the PSP load cannot start on Renoir (request R4). Nothing is faked: the plan reports kNoPsp
  to its caller there.

## Integration requests

- R4 (FirmwarePspSmu owner and document): Vega.md 1.3 gives Renoir MP0 12.0.0; FirmwarePspSmu.md 1.2's variant table lists 11.0.3 and
  12.0.1 as v12 but not 12.0.0 (its section 1.1 row names only 12.0.1 for the GFX9 APUs), and `psp_traits` follows it. Please settle
  which variant 12.0.0 is and add it. Until then the Renoir PSP load is refused (G-PSP1200).

- R3 (shared driver layer owner): `IPciBus` cannot tell a unit how large a BAR is, and `DriverServices` maps a BAR only as an
  `IRegisterSpace`. Please add a BAR size query (`memory_bar_size(address, index)`) and a way to map a prefetchable BAR as write-combined
  memory with a CPU byte view. Until then the unit sizes BAR 0 from the Resizable BAR capability or uses MM_INDEX (D37), and cannot give
  FirmwarePspSmu VRAM-only buffers (G-VRAMVIEW).

- R1 (AmdgpuCore owner): `kBasesVega10` gives MP1 at 0x16200; Vega.md 4.2 (MP1 note) says the SMU mailbox is at 0x16000 on Vega 10/12
  and Raven. The same table gives NBIO three segments {0x14, 0xD20, 0x10400} where Vega.md 4.2 has four {0x0, 0x14, 0xD20, 0x10400}, if
  the segment numbers of `kNbio61` (for example RCC_CONFIG_MEMSIZE as Reg{2, 0xC3}) count from the Vega.md list, they would resolve to
  0x10400 + index through that table instead of 0xD20 + index. Please check both; this unit does not depend on them (D2).

- R2 (AmdgpuCore owner): the GC 9.0.1 VF clock read of Vega.md 6.4 needs a KIQ COPY_DATA from source 9 (GPU clock) with COUNT_SEL
  (64 bits) into a write-back slot, waited for under the KIQ's lock. `AmdCoreKiq` offers 32-bit register reads and writes only. Please
  add `read_gpu_clock_counter(uint64_t* out)` (or a way to run a caller-built packet under the lock and wait for its fence); B6 is
  written once it exists.

## How to check

```
python3 -I src/Hardware/GraphicsProcessingUnit/AMD/Vega/generate_registers.py   # regenerate the tables (fails on a companion error)
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/AMD/Vega
```

Regenerate the clear-state table with `python3 -I src/Hardware/GraphicsProcessingUnit/AMD/Vega/generate_clear_state.py`, the swizzle tables with `python3 -I src/Hardware/GraphicsProcessingUnit/AMD/Vega/generate_swizzle.py` and the structure
layouts with `python3 -I src/Hardware/GraphicsProcessingUnit/AMD/Vega/generate_structures.py`.

Tests: AmdGfx9ChipTest, AmdGfx9SwizzleTest, AmdGfx9MetadataTest (single thread, KernelStubs), AmdGfx9GoldenTest, AmdGfx9GcTest, AmdGfx9RegistrationTest, AmdGfx9NbioTest,
AmdGfx9ReadMmrTest, AmdGfx9IhTest, AmdGfx9GmcTest, AmdGfx9CpTest, AmdGfx9SdmaTest, AmdGfx9GfxPowerTest, AmdGfx9ClearStateTest, AmdGfx9RlcTest,
AmdGfx9GfxFiniTest, AmdGfx9AldebaranTest, AmdGfx9DiscoveryTest, AmdGfx9MemoryTest, AmdGfx9PspLoadTest, AmdGfx9MmschTest, AmdGfx9RasTest,
AmdGfx9Mi300TopologyTest, AmdGfx9UmcRasTest (HostThreads.cpp;
AmdGfx9SdmaTest and AmdGfx9GfxPowerTest use one thread, the others real threads). One test: `scripts/driver-unit-check.sh
src/Hardware/GraphicsProcessingUnit/AMD/Vega --test AmdGfx9IhTest`. AmdGfx9NbioTest, AmdGfx9ReadMmrTest, AmdGfx9IhTest and AmdGfx9GcTest
were also built with `-fsanitize=thread` (the sources of `python3 -I scripts/driver_units.py test-command <Test> --unit
src/Hardware/GraphicsProcessingUnit/AMD/Vega`, output under build/hosttmp/AmdGfx9/tsan/) on 2026-12-23: no reports. AmdGfx9GmcTest
likewise (pass 3): no reports. A mutation of the hive SNOOPED rule made AmdGfx9GmcTest fail, as it should.

Review (after pass 6, 2026-12-23): `AmdGfx9Gc::cp_gfx_enable` now returns the RLC-path status (`[[nodiscard]]`) instead of
dropping it, and its callers pass it on (`AmdGfx9GfxFini::fini` steps 3 and 6, `start_gfx_preamble`, `load_gfx_microcode`);
`AmdGfx9GfxFini::fini` and `deactivate_all_hqds` are `[[nodiscard]]`. The generators were run again: every generated header and
`tests/data/AmdGfx9/` came out byte-identical. AmdGfx9CpTest, AmdGfx9GfxFiniTest, AmdGfx9RlcTest, AmdGfx9AldebaranTest and
AmdGfx9GcTest were built with `-fsanitize=thread` (build/hosttmp/AmdGfx9/tsan/): no reports (GCC notes that it cannot model the
acquire fence of `AmdGfx9Ih::read_wptr`).

Review after wave 2 pass 6 (2026-12-29): `driver-unit-check.sh --clean` passed (28 sources, 0 warnings on x86_64 / aarch64 / riscv64,
the 56 loongarch64 toolchain notes; all 24 tests). AmdGfx9UmcRasTest built with `-fsanitize=thread` (build/hosttmp/AmdGfx9/tsan/): no
reports. Checked against the document: the 9.8 UMC geometry, field positions, channel tables, both conversions and the 16 pages, the
9.2 PCS addresses and both error-bit masks, 6.3 safe mode, 7.6 CP halt words and the 50 us wait, 7.7 step 7 address, the 13.2a mailbox,
the 9.5 VM_L2_CNTL3 reset value and some 40 register offsets and fields of the generated tables. G-UMCECC reworded (D10 is done; only
the Vega 10/12 ECC interrupt is open), the Parts table gained the Mi300 topology row and the test list the four newer tests.

Last check (wave 2 pass 6, 2026-12-29): compile x86_64, aarch64, riscv64 ok (28 sources, 0 warnings), loongarch64 ok (56 toolchain
notes); all 24 tests passed. Mutation: dropping the UMC 6.1 ErrorCodeExt = 6 condition of the correctable rule made AmdGfx9UmcRasTest
fail.

Check before that (wave 2 pass 2, 2026-12-28): compile x86_64, aarch64, riscv64 ok (24 sources, 0 warnings), loongarch64 ok (48 toolchain
notes); all 20 tests passed. Mutation: sending the whole CE / PFP / ME payload (jump table included) made AmdGfx9PspLoadTest fail.

Check before that (wave 2 pass 1, 2026-12-23): compile x86_64, aarch64, riscv64 ok (23 sources, 0 warnings), loongarch64 ok (46 toolchain
notes, below); all 19 tests passed. The engine-part tests list the unit's sources without the device files and AmdgpuCore's sources
explicitly, so they do not compile DisplayCore and FirmwarePspSmu; AmdGfx9RegistrationTest uses `@unit @needs`.

Check before that (pass 6, 2026-12-23): compile x86_64, aarch64, riscv64 ok (18 sources, 0 warnings), loongarch64 ok (36 toolchain notes,
below); all 17 tests passed. Mutation: writing the indirect register itself instead of its index in
7.10 step 3 made AmdGfx9RlcTest fail.

Previous check (pass 5, 2026-12-23): compile x86_64, aarch64, riscv64 ok (14 sources, 0 warnings), loongarch64 ok (28 toolchain notes,
below); all 13 tests passed. Mutations made the new tests fail: MQD KMD_QUEUE cleared (9 checks of AmdGfx9CpTest), the GFXOFF order of
15.3 reversed with the GC 9.2.1 CPF rule inverted (8 checks of AmdGfx9GfxPowerTest), and F32 polling on bare metal instead of a VF (7
checks of AmdGfx9SdmaTest).

Previous check (pass 4, 2026-12-23): compile x86_64, aarch64, riscv64 ok (11 sources, 0 warnings), loongarch64 ok (22 toolchain notes,
below); all ten tests passed. A mutation of the 2D fold of 11.6 (no reverse) made 414 equation checks of AmdGfx9SwizzleTest fail.

The loongarch64 compile reports the toolchain's "triple-implied ABI conflicts with provided target-abi 'lp64s'" note twice per source;
it comes from the build flags of every unit, not from this code.
