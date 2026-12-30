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

Wave 2 pass 8 (implementation pass 2) removed the GMC hooks that kept the device from starting its engines: the legacy VGA release
of 7.2 step 5.2 (`release_legacy_vga` in `AmdGfx9PreOs`, the registers placed below DisplayCore's D1VGA_CONTROL, decision D43,
G-VGAREG closed), the APU SMU (`AmdGfx9ApuSmu`: the Raven powerplay mailbox and the Renoir swsmu mailbox through FirmwarePspSmu, the
MMHUB power-gating request of 7.2 step 5.3, the SDMA power requests of 13.1.2 handed to the bring-up, the GFXOFF control of 15.5),
and the UMC counter initialisation of 9.8 (`AmdGfx9UmcRas::init`, which no longer needs the Arcturus SMU object). With a firmware
source the device now starts the bring-up of section 18 on Vega 10, Vega 12, Vega 20, Raven, Picasso, Raven2 and Arcturus; Renoir /
Green Sardine stop at the PSP (G-PSP1200) and Aldebaran at its MMHUB (G-MMHUB17). No device-level run of the whole bring-up against a
PSP model exists yet, and none of it has met hardware.

Wave 2 implementation pass 3 (J6): GFXOFF in the bring-up. The platform's `gfxoff_setup` (after every microcode load) says whether
GFXOFF may be used and gives the SMU owner's control; the bring-up then programs the GFXOFF power-gating set in the RLC resume (7.7
step 6 with the CP jump tables of 8.4, the 15.3 parameters), gates after clock gating (15.3 runtime, GFXOFF re-allowed last, 18 step
10) and ungates first in fini, suspend and the unwinding of a failed step. The device applies the 15.5 board quirks, the 8.3 RLC rule
with the Raven kicker and the Raven 1 SMU firmware rule (FirmwarePspSmu.md 7.6 step 4), for which it reads GetSmuVersion on the Raven
family before the firmware files (it also chooses `raven_kicker_rlc.bin`, which the device never asked for before).

Wave 2 implementation pass 4 (G12): the kernel packets of 10.7 that AmdgpuCore's writer does not form as Vega.md gives them
(`AmdGfx9Packets`: the RELEASE_MEM fence with TC_MD_ACTION_EN, ACQUIRE_MEM, the pipeline sync, the per-ring register write control,
register waits and write-then-wait with the 8.3 fallback, the 9.6 VM flush with PFP_SYNC_ME, the GDS switch, the GDS wave-ID reset
before a compute IB, INDIRECT_BUFFER_CONST, CONTEXT_CONTROL with the CE RAM load, the NOP rule and the 256-dword alignment, the frame
budget), the ring part of the 10.8 graphics queue reset, the CE / DE metadata and the graphics ring preemption of 10.9, and the
cleaner-shader packet with its gates of 10.10 (the shader binary itself is not in the document: G-CLEANERBIN). The section 16 debug RLC
settings are a bring-up option (`BringUpParams::debug_rlc`).

Wave 2 implementation pass 5 (N1, the memory width of 9.8): the device reads the video BIOS (`AmdGfx9Vbios`, through the AtomBios
unit, which the unit now `needs`): the copy at VRAM offset 0 (aperture or MM_INDEX; on a posted discrete GPU and on every APU) or the
SMUIO ROM port of the chip's SMUIO version (discrete), in the amdgpu order of AtomBios.md 7.1.1. From it come the BIOS_SCRATCH base, the
firmware capability, the boot clocks and the memory type and width (IntegratedSystemInfo on an APU, VRAM_Info with the BIOS_SCRATCH_4
module on a discrete board); without a width the DF 3.6 HBM channel count x 128 bits is used, and a Vega 10 VF assumes 2048 bits. The
opened image stays with the device for the later items that need it (the POST after a reset of K3, the power-play table of F4).

Wave 2 implementation pass 6 (K3): the full resets of 15.6 (`AmdGfx9Reset`, `AmdGfx9Device::reset_asic`). Mode 1 runs AmdgpuCore's
MODE1 sequence with the PSP form of FirmwarePspSmu.md 15.9 (`AmdFwPsp::mode1_reset`, kept over the fini), around it the PCI
configuration snapshot (the header and the Resizable BAR sizes, which a reset puts back to their defaults) and the ATOM engine-hung
flag; mode 2 sends the APU SMU's DeviceDriverReset / GfxDeviceDriverReset with 2 (`AmdGfx9ApuSmu::mode2_reset`). The device then POSTs
with the VBIOS it kept (ATOM asic_init v2.1 through its own `IAmdAtomHost`), decides VRAM loss (always after mode 1, by the GART-table
magic after mode 2), rebuilds the GART table, binds the GTT again and runs the bring-up again with the firmware loaded `in_reset`. The
Raven rule of 15.6 drops the request untouched. BACO, the discrete SMU start of F4 and everything that hangs on it are recorded as the
gap G-SMUVRAM (every SMU table of every GFX9 chip is VRAM-only in FirmwarePspSmu's tables, and the shared layer gives no CPU view of
VRAM, R3). The reset has run against models of each step, not at device level against a PSP model (the same open test as P1).

Wave 2 review pass 1 (implementation pass 1 of the second review: D8 and K4 of the reviewer's list). The fault path of 9.7 / 18 step 13
(`AmdGfx9Faults`, on AmdgpuCore's `AmdCoreFaultPath` with the order of AmdgpuCore.md 9.12): the IH offers every entry to it before the
dispatch table (`IAmdGfx9FaultSink`, with each ring's last processed timestamp for the filter), ring-0 retry faults go to the soft ring
for a worker (`drain()`), the chips without a retry CAM filter duplicates, the Vega 20 IH variant writes the CAM index to the retry-CAM
doorbell, retry faults are resolved through the owner of the process VMs (`IAmdGfx9VmOwner`: SVM restore, resolution PTE), the rest
are reported with the hub's fault status read and cleared; the bring-up turns the VM fault interrupts of every hub on in its late
init. The TLB flushes of 9.6 go through the KIQ once the bring-up runs (`AmdGfx9Gmc::attach_kiq`: the write-then-wait on engine 17
with the 8.3 fallback, INVALIDATE_TLBS for the PASID flush with the Vega 20 hive rule). Step 11 of 18 (K4): on a cold boot of a GFX
RAS chip the bring-up clears the GDS on compute ring 0 and resets the GFX counters (Aldebaran also the MMHUB 1.7 counters and the
error status); the device asks for it on Vega 20, Arcturus and Aldebaran.

Wave 2 implementation pass 2 (of the third round): F3's TA hooks and PrepareMp1ForUnload (D57). The device decides RAS from the
VBIOS (memory ECC from umc_info, SRAM ECC from the firmware capability), runs the loader with it, starts the RAS TA itself through
FirmwarePspSmu's AmdFwRasTa with the GECC step and the init flags, initialises the RAP and secure-display TAs the loader starts and
keeps HDCP / DTM for the display, and sends PrepareMp1ForUnload to the running PMFW of Vega 20 and Arcturus in a reset with RAS.

Wave 2 implementation pass 3 (of the third round): P1, the remainder of F3 and K3 at device level. AmdGfx9DeviceStartTest runs the
registered device's whole `start()` against a PSP model on the unit's BAR model (`tests/FakeAmdGfx9Psp.hpp`: the bootloader stages,
the KM ring, every command frame with its fence, MODE1_RST, read through the device's GART), synthesised firmware files
(`tests/FakeAmdGfx9Firmware.hpp`), the VRAM, SMN, hub and engine models and a VBIOS with an ASIC_Init: Vega 20 (start, stop, warm
suspend and resume, resume after a power loss, mode 1 with the POST and the VRAM loss, a PSP that goes deaf in the reset, RAS with the
RAS TA and PrepareMp1ForUnload), Vega 10, Raven (the dropped reset of 15.6) and Picasso (mode 2), and the failure paths (a missing
file, a refused ring, refused images, a bootloader that hangs, a PSP that never fences, a dead graphics ring). It found a defect:
the CP jump-table buffer of 8.4 was handed to the RLC at its GART address, but RLC_JUMP_TABLE_RESTORE holds address >> 8 in 32 bits and
the GART sits at the top of the 48-bit MC space, so every Raven-family start stopped at the RLC step; the table is now copied into VRAM
(D58).

Wave 2 implementation pass 6 (of the sixth round): the first part of O2, the MI300 blocks below the graphics core. The register
companion Vega.Mi300Registers.md is generated (`generate_mi300_registers.py`: GC 214, MMHUB 47, SDMA 78, OSSSYS 18, NBIO 37 registers
and the GFXHUB 1.2 / MMHUB 1.8 hub layouts). `AmdGfx9Mi300Mmio` resolves a register on one XCC, AID or engine from per-instance bases
(from the discovery table, with NBIO segment 8 supplied: G-MI300SEG8) and reaches the NBIO of AID 1-3 through SMN (2.1).
`AmdGfx9Mi300Hubs` programs GFXHUB 1.2 on a partition's XCCs and MMHUB 1.8 on every AID (sections 4, 5: bare metal, VF with the AGP
writes through the RLC path and the MMHUB L1 TLB through the PSP, PDB0 with and without the CPU link), both fault-default rules, both
disables, the 9.5 flush (heavyweight first, engine 17, no semaphore), the XGMI information and the framebuffer location.
`AmdGfx9Mi300Nbio` does the NBIO 7.9 common init of 1.5 / 3 step 1, every doorbell route of 7.2, the IH control, the self-ring
aperture and the HDP flush. The IH of 6.3 is `AmdGfx9Ih` itself, now built from an `IhProfile` (OSSSYS 4.4.2: rings 0 and 1, the 4.4.x
indices) with its NBIO steps behind `IAmdGfx9IhNbio` (D63); `AmdGfx9Mi300Interrupts` decodes the node ID, finds the fault hub, the CP
XCC and the SDMA engine of an entry, builds the partition bitmaps of 6.5 and releases retry-CAM entries. `AmdGfx9Mi300Sdma` is SDMA
4.4.x (7.3-7.7: golden settings, the start of both kinds, gfx-queue resume and stop, engine reset through the SMU, trap, clock gating,
idle, the HDP flush masks). The graphics core per XCC (section 8), the memory ranges and MTYPE rules (9.1-9.4) and the device wiring of
section 3 remain (O2 below).

## Parts

| Section of the document | File | Host test | State |
|---|---|---|---|
| Vega.KernelRegisters.md: every register and field (686 rows: GC, SDMA 4.x, MMHUB 9.4.1, ATHUB, OSSSYS 4.2, SMUIO, PWR, MP, DF), MMIO column checked against the segment bases | `AmdGfx9Registers.hpp` (generated by `generate_registers.py`) | AmdGfx9GoldenTest | complete |
| Vega.GoldenRegisters.md: the 28 golden tables (340 entries), SDMA rows resolved by register name | `AmdGfx9Golden.hpp` (generated) | AmdGfx9GoldenTest | complete; the clear-state extents are generated by `generate_clear_state.py` (G6) |
| 1.1-1.3 chips, IDs, revisions, IP versions; 4.2 bases; 4.3 doorbells; 5.3 GB_ADDR_CONFIG; 6.5 table order; 8.1 file names; 8.3 version gates; 8.4 table sizes; 9.1/9.3 memory parameters; 10.12 SDMA doorbells; 11.8 GDS; 11.9 user-mode limits and flags; 15.1 clock; 15.2 gating sets; 15.5 GFXOFF quirks; 15.6 reset method | `AmdGfx9Chip.hpp/.cpp` | AmdGfx9ChipTest | complete |
| 18, 8.2, 15.6 at device level: `AmdGfx9Device::start` / `stop` / `suspend` / `resume` / `reset_asic` with the PSP load, the TAs, the APU SMU and the CP table in VRAM | `AmdGfx9Device.cpp`, `AmdGfx9DeviceEngines.cpp` (`place_cp_table`, `set_vram`), `AmdGfx9BringUp.cpp` | AmdGfx9DeviceStartTest (PSP model `tests/FakeAmdGfx9Psp.hpp`, firmware files `tests/FakeAmdGfx9Firmware.hpp`; Vega 20, Vega 10, Raven, Picasso; see the pass note above) | complete against the models; decision D58 |
| 18 step 11 (15.8): the GDS clear and the RAS counter reset at cold boot | `AmdGfx9BringUp.cpp` (`step_ras_late_init`), `AmdGfx9Ras` | AmdGfx9BringUpTest (Arcturus: the DMA_DATA byte count, GDS_VMID0_SIZE set and back to 0, not again on a resume, off without `gfx_ras`, compute ring 0 dead: skipped with the counters still reset, a chip without GFX RAS) | complete; decision D56; the GPR init and fault cleaner are G-RASSHADERS |
| 18 steps 3-10, 7.1-7.12: the engine bring-up (NBIO, GMC, IH, microcode, GC constants, RLC with the CSB and the 8.4 jump tables, CP with the KIQ / graphics ring / compute MQDs and their mapping, SDMA gfx and page queues, ring tests on every ring, CP fault interrupts, the selfring aperture, clock gating), the fini of 7.12, suspend and resume | `AmdGfx9BringUp.hpp/.cpp` | AmdGfx9BringUpTest (engine model `tests/FakeAmdGfx9Engines.hpp`) | complete against the BAR, hub, SMN and engine models; GFXOFF / power gating on Raven (J6: CP table contents, RLC_JUMP_TABLE_RESTORE, the gate after the ring tests, GFXOFF allowed last and disallowed before the first fini write, suspend / resume pairs, not permitted, no control, power gating off, a missing MEC2 jump table, a gate whose safe mode fails) |
| 18 step 6 and the platform hooks: GTT arena, PSP load through FirmwarePspSmu, bus mastering, GC maxima, the GMC hooks of 7.2 step 5 (VGA release, MMHUB power gating, UMC init), the APU SMU for SDMA power | `AmdGfx9DeviceEngines.hpp/.cpp` | AmdGfx9DeviceEnginesTest (VGA release on DCE 12 / 12.1, DCN 1.0 / 1.0.1 / 2.1, read-only when already released, lost device, unidentified display; MMHUB message and refusal; UMC counters of Vega 20 and Arcturus against the UMC model; PrepareMp1ForUnload on Vega 20 / Arcturus; blocker per chip) | complete; the whole load at device level in AmdGfx9DeviceStartTest (P1); the CP table placement in VRAM (D58) |
| FirmwarePspSmu.md 7.2 steps 10 and 14, 8.9 (with Vega.md 8.1, 9.8, AtomBios.md 7.5, 9.3): the RAS decision and the RAS TA's set-up, the RAP / secure-display / HDCP / DTM initialisation of the loader's TAs, the RAS TA through AmdFwRasTa, PrepareMp1ForUnload | `AmdGfx9PspTas.hpp/.cpp`, `AmdGfx9DeviceEngines.cpp`, `AmdGfx9Smu.hpp/.cpp` (`AmdGfx9DgpuSmu`) | AmdGfx9PspTasTest (every chip's RAS decision, the flags and the GECC policy; RAP and secure display against FirmwarePspSmu's PSP model: exact INVOKE_CMD and shared-buffer words, TA failure, a PSP warning status, a PSP that never fences, every bit flip of the 0xAB answer, every short shared buffer; HDCP / DTM / RAS / XGMI), AmdGfx9SmuTest (Vega 20 0x40, Arcturus 0x2C, refused, silent, other chips) | complete; decision D57; G-GECCDEFAULT; the RAS TA inside a whole device load in AmdGfx9DeviceStartTest |
| 7.2 step 5.3, 13.1.2, 15.5, 15.6 mode 2: APU SMU messages (Raven family powerplay, Renoir family swsmu) and the GFXOFF control | `AmdGfx9Smu.hpp/.cpp` (`AmdGfx9ApuSmu`, `fw_chip`) | AmdGfx9SmuTest (chip names, mailbox per family at MP1 0x16000, PowerGateMmHub on Raven / Raven2 only, SDMA up / down, mode 2 (0x1E with 2 on both families, refused, silent, discrete), refusing and silent SMU, GFXOFF count from one, nesting, exit poll on both families with their limits, quirk board, RLC rule, unbalanced allow, GFXOFF not left, four threads with strictly alternating messages) | complete; GetSmuVersion on both families (AmdGfx9SmuTest); GFXOFF used by the bring-up (J6) |
| 15.6, AmdgpuCore.md 15.3 / 15.4, FirmwarePspSmu.md 15.9, AtomBios.md 5.1 / 7.6: mode 1 and mode 2, the PCI configuration snapshot, the ATOM host, the POST after a reset; the device's reset with the VRAM-lost check and the bring-up again | `AmdGfx9Reset.hpp/.cpp`, `AmdGfx9Device.cpp` (`reset_asic`), `AmdGfx9DeviceEngines.cpp` (`IResetFirmware`, `set_in_reset`), `AmdGfx9BringUp.cpp` (the PSP kept over a reset fini) | AmdGfx9ResetTest (snapshot against a configuration-space model: restore order, Resizable BAR size first, read-only and write-one-to-clear dwords untouched, nothing written when nothing differs, no capability, a gone device, a BAR that does not stick, a looping capability list; ATOM host byte / word / dword accesses and refusals; mode 1 order, refused PSP with the restore, memory controller that never returns, gone device, failed restore, no VBIOS; mode 2; POST with a synthetic ASIC_Init 2.1, no ASIC_Init, ASIC_Init 1.1, no firmware_info, every allocation failing), AmdGfx9BringUpTest (fini with both reset reasons keeps memory and PSP, resume after it), AmdGfx9DeviceEnginesTest (no PSP, no APU SMU), AmdGfx9RegistrationTest (no engines: refused, nothing written) | mode 1 and mode 2 complete against the models and at device level (AmdGfx9DeviceStartTest); BACO is G-SMUVRAM |
| 10.7 kernel packets, 10.8 step 2, 10.9 CE / DE metadata and preemption, 10.10 cleaner-shader packet | `AmdGfx9Packets.hpp/.cpp` (on AmdgpuCore's `AmdCorePm4Writer`, `AmdCoreRing`, `AmdCoreKiq`) | AmdGfx9PacketsTest (every packet's words, the control word per ring, the 8.3 fallback, a VM flush from the Vega 10 MMHUB and GFXHUB ring flush, GDS masks and limits per chip, IB control words with the DE metadata, fresh and resumed CE / DE payloads, the GDS backup rule, compute IB with the wave-ID reset per chip, cleaner-shader opcode and gates per chip, NOP rule at every boundary, ring alignment, the worst-case frame inside the 242 + 4 x 16 budget, refusals writing nothing, short writers, preemption against the KIQ model: success, time-out, hung KIQ, full ring, wrong ring, compute-only chip; eight threads) | complete; decisions D47-D49, gaps G-CLEANERBIN, G-IBSTATUS |
| 13.2a MMSCH 1.0 descriptor table and mailbox start (Vega 10 VF) | `AmdGfx9Mmsch.hpp/.cpp` | AmdGfx9MmschTest | complete against a command model; not yet called by the device (I1, P1) |
| 13.2, 18 step 9; VideoCodecs.md 4.2, 4.3, 7.1, 7.6, 9.2, 10.8.4, 15.2, 15.4, 18.6: VCN 1.0 / JPEG 1.0 of Raven, Picasso and Raven2 (PSP-loaded `_vcn` image, VCPU buffer and four rings in GTT, SMU PowerUpVcn / PowerDownVcn, static start with power gating and MGCG, the JPEG 1.0 ring and its 64-dword patch, decode / encode / JPEG ring tests, stop with the tiles gated, buffers kept over suspend and reset, IH routing of client 0x10) | `AmdGfx9Video.hpp/.cpp` (on VideoCodecs' `AmdVideoVcn` / `AmdVideoJpeg`), `AmdGfx9Smu.cpp` (`vcn_power`, `jpeg_power`), `AmdGfx9PspLoad.cpp` (`loads_vcn1`, UcodeId Vcn), `AmdGfx9DeviceEngines.cpp` (`IAmdGfx9VideoPlatform`, `video_inputs`), `AmdGfx9Device.cpp` (`start_video`, `stop_video`) | AmdGfx9VideoTest (VCN 1.0 model `tests/FakeAmdGfx9Vcn.hpp`), AmdGfx9SmuTest (`test_video_power`), AmdGfx9PspLoadTest (`test_vcn_image`), AmdGfx9DeviceStartTest (no file, a file with no VCN behind the BAR, a bad file) | complete for VCN 1.0 against the model; decisions D59, D60; the upper codec device is G-VIDEOSUBMIT; UVD 7 / VCE 4 and VCN 2.x are I1 |
| 13.2, 18 step 9; VideoCodecs.md 4.2, 4.3, 7.1, 7.4, 8.3, 9.2, 18.6, VideoCodecs.Sequences.md 3: UVD 7.0 of Vega 10 / 12 and UVD 7.2 of Vega 20 (both instances; PSP-loaded `_uvd` image as UVD and UVD1 from one placement, harvest fuse, VCPU buffer and three rings per instance in GTT, prepare of every instance before the first boot, decode (UVD_CONTEXT_ID) and encode ring tests, stop, buffers kept over suspend and reset, IH clients 0x10 / 0x0E) | `AmdGfx9Uvd.hpp/.cpp` (on VideoCodecs' `AmdVideoUvd7`), `AmdGfx9VideoTypes.hpp`, `AmdGfx9Video.cpp` (dispatch), `AmdGfx9PspLoad.cpp` (`loads_uvd7`, `uvd7_instances`, UcodeId Uvd / Uvd1), `AmdGfx9DeviceEngines.cpp` (`_uvd` file, `video_inputs`), `AmdGfx9Device.cpp` (`start_video` on the Vega chips) | AmdGfx9UvdTest (UVD 7 model `tests/FakeAmdGfx9Uvd.hpp`), AmdGfx9PspLoadTest (`test_uvd_image`), AmdGfx9VideoTest, AmdGfx9DeviceStartTest (`test_vega20_uvd_fails_alone`) | complete for UVD 7 decode and encode rings against the model; decisions D61, D62; VCE 4 is G-VCE4START, UVD 7 clock gating G-UVD7CG |
| 6.1 selections, 6.2 RLC path, 6.3 safe mode, 6.4 GPU clock, 6.5 golden apply, 7.5 step 3/4 constants, 7.6 CP halt, 7.7 steps 2/4/10, 11.8 CU discovery, 15.5 GFXOFF exit poll, 15.6 soft reset | `AmdGfx9Gc.hpp/.cpp` | AmdGfx9GcTest (threads), AmdGfx9GoldenTest | complete against `tests/FakeAmdGfx9Gpu.hpp` |
| 7.1 common block, 7.1a NBIO 7.4 registers and PCIE_BIF RAS, 10.4 MMIO HDP flush and ring bits, 15.2 NBIO 6.1 MG/LS, 15.6 aborted-S3 resume and the doorbell interrupt | `AmdGfx9Nbio.hpp/.cpp` | AmdGfx9NbioTest (threads) | complete against `tests/FakeAmdGfx9Smn.hpp` and the BAR model; gaps G-BIFCG, G-HDPSDMA, G-NBIO25 |
| 14.1-14.3 IH 4.x (both variants), 13.2a PSP PROG_REG for IH_RB_CNTL* on a VF | `AmdGfx9Ih.hpp/.cpp` | AmdGfx9IhTest (threads) | complete against the BAR, doorbell and write-back models; gap G-IHPULSE, G-SOFTRING |
| 14.4 CP interrupt enables, 7.5 step 8 | `AmdGfx9Gc.cpp` (`set_cp_interrupt`, `enable_cp_fault_interrupts`) | AmdGfx9GcTest | complete; gap G-CPFAULT |
| 6.4 / 17 READ_MMR_REG allow list, cached GB_ADDR_CONFIG / DB_DEBUG2 | `AmdGfx9ReadMmr.hpp/.cpp` (AmdgpuCore `IReadMmrSource`) | AmdGfx9ReadMmrTest (threads) | complete |
| 7.2 steps 1-5, 9.1 GART, 9.2 XGMI, 9.4 MTYPE / PTE flags, 9.6 PASID flush (register walk and KIQ INVALIDATE_TLBS), the per-VMID KIQ flush, 9.7 fault IV, 10.4 HDP invalidate, 15.2 HDP LS, HDP RAS counter | `AmdGfx9Gmc.hpp/.cpp` (`AmdGfx9Gmc`, `AmdGfx9Gart`, `IGmcPlatform`), `AmdGfx9Hub.cpp` (`kiq_flush`) | AmdGfx9GmcTest (threads), AmdGfx9BringUpTest (KIQ flushes: the write-then-wait words, no MMHUB semaphore, INVALIDATE_TLBS words, no register walk, a deaf ACK stalling the KIQ, MMIO again after fini, the 8.3 fallback with KIQ reads and its time-out) | complete against the BAR and engine models; VGA, SMU and UMC steps through `IGmcPlatform` (D5, D10, the device's hooks D43-D45); decision D54; gap G-HDPFIELDS |
| 9.7, 14.1 soft ring and retry CAM, 18 step 13: the VM fault path (AmdgpuCore.md 9.12) | `AmdGfx9Faults.hpp/.cpp` (on `amd_core::AmdCoreFaultPath`; `IAmdGfx9VmOwner`), `AmdGfx9Ih` (`IAmdGfx9FaultSink`, processed and last written timestamps) | AmdGfx9FaultsTest (Vega 20 CAM: ring 0 delegated and drained, ring 1 resolved in place, SVM restore, resolution PTE for compute and graphics, CAM index written every time; Vega 10 filter: window, stale, other PASID, after the window, ring 0 filtered then delegated; hub per client on Arcturus, the KFD report data, the fast path and debugger traps; no owner, not-a-fault entries, a lost device, no doorbell BAR; two threads delegating and draining), AmdGfx9BringUpTest (fault interrupts on and off, fault entries in IH ring 0 through `process_all`, the last written timestamp) | complete against the models; decision D55 |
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
| registration, `IGpuProbe`, section 18 steps 1-2 | `AmdGfx9Registration.cpp`, `AmdGfx9Device.hpp/.cpp` | AmdGfx9RegistrationTest (apertures, pre-OS display per display IP, GART table through the aperture and MM_INDEX, GTT and firmware buffers, temperature, resume after VRAM loss, every allocation failing, Aldebaran, Renoir discovery good / wrong base / unreadable) | identification, memory placement and probe; the engine bring-up with a firmware source is AmdGfx9DeviceStartTest |
| 18 step 1, 4.2: Renoir / Green Sardine IP discovery check | `AmdGfx9Discovery.hpp/.cpp` | AmdGfx9DiscoveryTest (every block removed, every base off by one, too few segments, wrong GC, version report, every truncation, every bit flip with and without resealed checksums, threads) | complete; decision D35 |
| 4.1, 9.1, 9.9: VRAM access, BAR size, VBIOS reservation, VRAM heap, GART table in VRAM, GTT | `AmdGfx9VramAccess.hpp/.cpp`, `AmdGfx9Memory.hpp/.cpp`, `AmdGfx9Gmc.cpp` (`AmdGfx9Gart::attach_vram`) | AmdGfx9MemoryTest (aperture / MM_INDEX split, bounds, PTE half order, rebar walk with loops and huge sizes, reservation per chip, heap, GTT failure paths, quarantine, restore, threads) | complete; decision D37, gap G-VRAMVIEW, request R3 |
| 9.9 pre-OS display state | `AmdGfx9PreOs.hpp/.cpp` (DisplayCore register map) | AmdGfx9RegistrationTest | complete for DCE 12 / 12.1 and DCN 1.0 / 1.0.1 / 2.1; decision D36, gap G-SCL0 |
| 8.1, 8.2, FirmwarePspSmu.md 7.2 step 10 / 8.6.1: the PSP image plan, firmware buffer and loader options | `AmdGfx9PspLoad.hpp/.cpp`, RLC v2.1 lists in `AmdGfx9Rlc.cpp` | AmdGfx9PspLoadTest (Vega 10 bare metal and VF, Arcturus, Raven, Green Sardine, Aldebaran, Renoir refused, every missing file, bad parts, truncation at every length, header bit flips, buffer copy, options, a Vega 20 load through `AmdFwPspLoader`) | complete for the plan; the device run in AmdGfx9DeviceStartTest; decisions D38, D39, gap G-PSP1200 |
| 9.8 / 16 memory width; the video BIOS (AtomBios.md 7.1.1, 7.1.2, 7.5, 9.2) | `AmdGfx9Vbios.hpp/.cpp` (on the AtomBios unit) | AmdGfx9VbiosTest (fetch order per chip, VRAM copy through the aperture and MM_INDEX, the ROM port of SMUIO 9.0.0 / 9.0.1 / 11.0.2 / 11.0.3 / 13.0.2, an un-posted GPU, no image anywhere, APU tables, module choice by BIOS_SCRATCH_4, missing and short firmware_info, scratch base outside the BAR, every truncation, every bit flip of the first 2 KiB, DF 3.6 decode of all 16 encodings, the width rule, out of memory), AmdGfx9RegistrationTest (VRAM copy on Vega 10 with no register written, ROM port and DF width on Vega 20, ROM port on Aldebaran, garbage VRAM and erased flash) | complete for the VBIOS sources this unit reaches (R5) and the DF 3.6 chips; gaps G-DFCHAN, G-DF21; decision D50 |
| FirmwarePspSmu's `IAmdFwDevice`, 15.7 temperature | `AmdGfx9FwDevice.hpp/.cpp` | AmdGfx9RegistrationTest | segment bases, SMN, HDP, GTT buffers, CTF_TEMP on Vega 10/12/20; VRAM-only buffers refused (G-VRAMVIEW); SMU-metrics temperature open (F4) |
| VRAM and discovery models | `tests/FakeAmdGfx9Vram.hpp` (sparse VRAM behind a BAR 0 aperture and MM_INDEX / MM_INDEX_HI / MM_DATA, a store log with the path taken, power loss), `tests/FakeAmdGfx9Discovery.hpp` (a checksummed discovery binary from a list of entries, the 4.2 Renoir entries) | - | - |
| 15.8, Vega.Ras.md: GFX RAS counters, UTC counters, Aldebaran error status and MMHUB 1.7 counters, GDS clear | `AmdGfx9Ras.hpp/.cpp`, `AmdGfx9RasTables.hpp` (generated by `generate_ras.py` from Vega.Ras.md) | AmdGfx9RasTest (table counts and rows, every SE / instance read once per chip, clear on read vs 0 write, UTC preamble / restore and WRITE_COUNTERS, Aldebaran instance decode, hit names, short hit list, GCEA / UTC / MMEA status clears, MMHUB query and reset, chips without RAS, missing GC segment 1 and MMHUB base, GDS clear packet / register order / time-out / refusals, two threads) | counters and GDS clear complete; GPR init and fault cleaner open (G-RASSHADERS); decision D40 |
| 9.8 UMC RAS (UMC 6.1.1, 6.1.2, 6.7.0), 9.2 XGMI / WAFL PCS RAS | `AmdGfx9UmcRas.hpp/.cpp` (`AmdGfx9UmcRas`, `AmdGfx9PcsRas`, `IUmcPlatform`) | AmdGfx9UmcRasTest (addresses and channel tables of all three chips and both dies, both conversions with every hash, the 16 pages, STATUST0 rules, RSMU index mode order, init per chip select, the query order and clears, Arcturus messages and refusal, short record list, CPU-attached part, ECC table v1 / v2 with every truncation and bit flips, poison mode, PCS layouts and masks, dead device, unusable SMN pair, four threads) against `tests/FakeAmdGfx9Umc.hpp` | complete; decision D41; not yet called by the device (P1) |
| 1.5, Vega.Mi300.md 1-2 and the doorbell / routing parts: GC 9.4.3 / 9.4.4 / 9.5.0 identification, XCC / AID partitions, doorbell layout 1 | `AmdGfx9Mi300Topology.hpp/.cpp` | AmdGfx9Mi300TopologyTest | complete for O1; the bring-up of sections 3-9 is O2 |
| Vega.Mi300Registers.md: every register and field of GC 9.4.3, MMHUB 1.8, SDMA 4.4.2, OSSSYS 4.4.2 (with the 4.2.0 index of the moved ones) and NBIO 7.9, and the GFXHUB 1.2 / MMHUB 1.8 hub layouts | `AmdGfx9Mi300Registers.hpp` (generated by `generate_mi300_registers.py`, which checks the heading counts and the hub layout members) | AmdGfx9Mi300HubTest, AmdGfx9Mi300BlocksTest | complete |
| Vega.Mi300.md 2.1: per-instance bases, the discovery copy, register resolution, the SMN path of AID 1-3 | `AmdGfx9Mi300Mmio.hpp/.cpp` | AmdGfx9Mi300HubTest (bases check, discovery copy with and without segment 8, holed XCC mask, SMN) | complete; G-MI300SEG8 (R7) |
| Vega.Mi300.md 2.2, 4, 5, 9.5: GFXHUB 1.2 per XCC, MMHUB 1.8 per AID, fault defaults, disables, the flush, XGMI, FB location | `AmdGfx9Mi300Hub.hpp/.cpp` (`AmdGfx9Mi300Hubs`, `IAmdGfx9Mi300HubPlatform`) | AmdGfx9Mi300HubTest (bare metal, VF, PDB0 with and without the CPU link, the DAGB snoop bits, both fault rules, the heavyweight-first flush, timeout, lost device, XGMI limits, 12 threads flushing) | complete against the model; not yet called by a device (O2) |
| Vega.md 1.5, Vega.Mi300.md 3 step 1, 6.3 steps 2 and 5, 7.2: NBIO 7.9 init, doorbell routes, IH control, self-ring, HDP flush | `AmdGfx9Mi300Nbio.hpp/.cpp` | AmdGfx9Mi300BlocksTest | complete against the model |
| Vega.Mi300.md 6: OSSSYS 4.4.2 IH (through `AmdGfx9Ih` and `ih_profile_mi300()`), node IDs, fault hubs, partition bitmaps, CP / SDMA entries, the retry CAM | `AmdGfx9Ih.hpp/.cpp` (`IhProfile`, `IAmdGfx9IhNbio`), `AmdGfx9Mi300Interrupts.hpp/.cpp` | AmdGfx9Mi300BlocksTest, AmdGfx9IhTest | complete against the model; decision D63 |
| Vega.Mi300.md 7.3-7.7: SDMA 4.4.x registers | `AmdGfx9Mi300Sdma.hpp/.cpp` (`IAmdGfx9Mi300SdmaPlatform` for ResetSDMA; `mi300_sdma_reset_supported` is the 7.7 gate: bare metal, MEC >= 0xB0 or 0xF on 9.5.0, SMU support) | AmdGfx9Mi300BlocksTest | complete against the model; the ring test uses the packets of 13.1 (AmdGfx9Sdma) |
| MI300 model | `tests/FakeAmdGfx9Mi300.hpp`: one BAR region per XCC (two GC segments), AID, SDMA engine, OSSSYS and the NBIO segments, with the PCIE_INDEX2 / DATA2 / INDEX2_HI pair backed by an SMN map | - | - |
| UMC model | `tests/FakeAmdGfx9Umc.hpp`: the SMN space behind PCIE_INDEX2/PCIE_DATA2 with one EccErrCnt per chip select selected by EccErrCntSel, an access log, a dead mode | - | - |
| test model | `tests/FakeAmdGfx9Gpu.hpp`: the 512 KiB register BAR (a `RegisterModel`) with GRBM_GFX_INDEX-banked RB/CU/serdes registers, GRBM_GFX_CNTL-banked SH_MEM registers, a safe-mode acknowledge that can be turned off, the GPU clock latch; a test allocator with failure injection | - | - |

The probe maps BAR 5 (512 KiB, 4.1) and reads the NBIO strap (RCC_DEV0_EPF0_STRAP0, segment 2 index 0x0F, 0x11 on NBIO 7.4.0/7.4.1,
0x15 on Aldebaran) for the revision that tells Raven2 from Raven and Picasso (decision D1), and RCC_CONFIG_MEMSIZE (index 0xC3) for the
video memory size. It then maps BAR 2 (4 KiB: every doorbell of 4.3) and BAR 0 (at the Resizable BAR size, capped at VRAM), checks the
Renoir / Green Sardine discovery table, reads the pre-OS display, reserves the 9.9 frame buffer from VRAM offset 0, places the MC
windows (7.2 steps 1-4), allocates and clears the GART table in VRAM, and creates the GTT. It writes no register when BAR 0 is mapped.
Aldebaran's MMHUB 1.7 is in no companion (G-MMHUB17), so its probe places no VRAM. With a firmware source, the probe then starts
the engine bring-up (P1) where no blocker remains.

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
- D12 What other owners do inside 7.2 step 5 goes through `IGmcPlatform`: the legacy VGA release (D43), the SMU's MMHUB power-gating request (F3/F4) and the UMC RAS init (D10 item). `hw_init` stops at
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
- D43 (7.2 step 5.2, G-VGAREG) VGA_HDP_CONTROL and VGA_RENDER_CONTROL are placed 2 and 12 dwords below DisplayCore's D1VGA_CONTROL
  (instance 1). The VGA block keeps its legacy dword layout (R600R700.Registers.md / R300.KernelRegisters.md: VGA_RENDER_CONTROL
  0x300, VGA_HDP_CONTROL 0x328, D1VGA_CONTROL 0x330), and DisplayCore puts D1VGA_CONTROL at segment 1 (0xC0) + 0x0C on DCE 12, DCN 1.0
  and DCN 2.1, which is byte 0x330 again; the fields are the legacy ones (VGA_MEMORY_DISABLE bit 4, VGA_VSTATUS_CNTL 17:16). The
  offsets 0x0A and 0x00 in segment 1 and the field positions were checked against the reference tree's dce_12_0 / dcn_1_0 /
  dcn_2_1_0 register headers (facts only, nothing copied). Each register is read and written back only when the field differs; an
  all-ones read is a lost device and stops the release (the GMC init then fails with kPlatformFailed).
- D44 (7.2 step 5.3, 13.1.2, 15.5) The APU SMU messages go through FirmwarePspSmu's mailboxes: the powerplay mailbox (rv_ppsmc numbers,
  argument register written 0) on the Raven family and the swsmu mailbox with the renoir_ppt map on the Renoir family, both at MP1
  segment 0 (0x16000) + C2PMSG_66 / 82 / 90. The SMU runs from the platform firmware on these chips (7.4), so the mailbox is resolved
  when the device's engine platform is made and nothing is sent before the GMC step. GFXOFF: the count starts at one (not allowed);
  the "disable" message is sent only if GFXOFF was allowed, the "enable" message only when the count reaches zero and the board may use
  GFXOFF (15.5 quirks, then the RLC rule of 8.3 through `set_gfxoff_permitted`). A refused "disable" leaves GFXOFF marked allowed (the
  SMU may still be in it); a "disable" whose poll times out marks it not allowed and is reported (kGfxoffNotLeft). The message and the
  poll run under the GFXOFF lock, so every `disallow_gfxoff` returns with the graphics core on.
- D45 (9.8) The UMC counter initialisation sends no SMU message on any chip (only the query is bracketed by the Arcturus DF C-state
  message), so `AmdGfx9UmcRas::init` runs without the Arcturus platform object; 7.2 step 5.7 comes before the PSP load, when the
  Arcturus SMU is not running.
- D46 (15.5, 8.3, FirmwarePspSmu.md 7.6 step 4, J6) GFXOFF in the bring-up: the device reads GetSmuVersion on Raven, Picasso and
  Raven2 before the firmware files (a refused or silent answer stops the microcode load with kSmuVersion, since the RLC image depends
  on it); the SMU firmware version is the answer >> 8 for both the kicker rule (>= 0x41E2B, 8.1) and the Raven 1 rule (< 0x1E45 keeps
  GFXOFF off), as FirmwarePspSmu.md 7.6 step 4 words it ("the firmware version is the result >> 8"). The bring-up takes the CP table
  on every chip whose GFXOFF set exists (Raven family, Renoir family), since the set is decided after the buffers; it fills the jump
  tables only when the set is used, and a missing table then refuses the RLC step. A setup that permits GFXOFF but gives no control is
  treated as not permitted. The 15.3 gate runs after clock gating and is marked on before it runs, because a gate that fails in safe
  mode has already re-allowed GFXOFF (D29): the unwinding's ungate disallows it again. Fini, suspend and the unwinding ungate before
  any other write. A VF asks for no setup and uses no power gating. `BringUpParams::power_gating` false keeps the RLC programming of
  the set but does not gate (GFXOFF never allowed).
- D47 (10.7) The GDS wave-ID reset is SET_CONFIG_REG with the register relative to the config space start (0x2000):
  GDS_COMPUTE_MAX_WAVE_ID (absolute 0x3348) gives 0x1348, above the end (0x2C00) that AmdgpuCore's packet table gives for the range, so
  the packet is formed here instead of through `set_register`. The fence of 10.7 is formed here too: AmdgpuCore's GFX9 RELEASE_MEM word
  has no TC_MD_ACTION_EN, which 10.7 lists for a full cache flush. The write-then-wait packet and the second wait of the 10.8 tail run on
  the PFP on the graphics ring (10.7 names the PFP for register writes and the second wait; the plain register wait stays on the ME);
  ENABLE_LEGACY_PIPELINE is written with event index 0 (10.8 gives none). A refused emitter writes nothing and marks the writer failed;
  a composite emitter checks its whole size first.
- D48 (10.9) The DE payload always carries the GDS backup address (CSA + CSA size - GDS size), fresh or resumed; the CSA must make that
  address page aligned and leave room for the 4 KiB metadata block in front of it, else the payload is refused (10.9 says "aligned to a
  page" without saying whether to round; with a page-aligned CSA and the GDS sizes of 11.8 no rounding is ever needed). On resume the
  saved payload is written with ib_completion_status = PREEMPTED. A preemptible non-CE IB of a VMID other than 0 is refused without its
  DE metadata. Preemption sets the conditional-execute slot to 0 ("skip") and back to 1 afterwards, and writes CP_VMID_PREEMPT = 0 also
  after a time-out or a failed KIQ request, so the ring never stays skipping; the UNMAP_QUEUES packet carries the trailing fence address
  and sequence (AmdgpuCore's PREEMPT_QUEUES_NO_UNMAP form). The trailing fence is polled every 1 us up to the usual timeout (100 ms).
- D49 (10.10, 16) The cleaner-shader packet is emitted only when the caller says a cleaner shader was installed (its address went to
  SET_RESOURCES) and the firmware gates pass; the bring-up installs none (G-CLEANERBIN), so it is never emitted today and SET_RESOURCES
  gets address 0. The debug RLC microcode settings of 16 ("only with a driver debug build option") are the bring-up option
  `debug_rlc` (off by default): after the RLC start, a build whose RLC_GPM_GENERAL_6 reads 0x108 gets RLC_GPM_TIMER_INT_3 = 0x9C4 and
  RLC_GPM_GENERAL_12 = 0x100, reported in `BringUpReport::debug_rlc_build`.
- D50 (9.8, 16, AtomBios.md 7.1.1) The VBIOS is read once in `start()`, right after the VRAM access exists and before the GART table
  is written (the image copy lies at VRAM offset 0); where no VRAM is placed (Aldebaran, an unknown pre-OS display) only the ROM port
  is tried. "Posted" for the fetch order is RCC_CONFIG_MEMSIZE != 0. The VRAM copy is checked for 55 AA in its first dword before the
  256 KiB are read, so a VRAM without an image costs one read. The ROM port writes SMUIO ROM_INDEX: the probe's "no register written"
  rule now has that exception when the VRAM copy is absent. A failed VBIOS read never stops the probe; the facts say why
  (`vbios_error`). An image whose firmware_info is missing or too short is refused (no scratch base); a missing memory table or boot
  clocks only leave those facts empty. BIOS_SCRATCH_4 is read only when all eight scratch registers lie inside the BAR (the base
  comes from the image); otherwise VRAM module 0 is used. The device binds bare-metal functions only, so the Vega 10 VF rule of 16
  is implemented (`vram_width`) but never taken by the device.
- D51 (15.6, AmdgpuCore.md 15.3, FirmwarePspSmu.md 15.9, AtomBios.md 5.1) The reset sequences. "Save the PCI configuration space"
  is the type-0 header (dwords 0-15) and the Resizable BAR control registers (a reset returns BAR 0 to its default size, and the device
  maps it at the resized size, D37). Restore writes the BAR sizes first (a BAR takes its size before its address), then header dwords
  15 down to 1 that read back different; dword 0 (IDs) and 2 (class, revision) are read-only and never written; the command dword is
  written with its status half 0 so no write-one-to-clear status bit is cleared. The restore fails when a BAR or the command's memory
  and bus-master bits do not read back as saved. The boot-loader wait of the MODE1 sequence is the C2PMSG_33 wait that
  `AmdFwPsp::mode1_reset` already makes on these PSP versions (FirmwarePspSmu.md 15.9; `post_waits_for_psp_bootloader` is false for
  every GFX9 chip of this unit), so the platform's wait answers true. Mode 2 (15.9 gives only the message) sets the engine-hung flag,
  sends DeviceDriverReset (rv_ppsmc 0x1E) / GfxDeviceDriverReset (renoir map) with 2 and checks that RCC_CONFIG_MEMSIZE does not read
  all ones; it touches no configuration space (15.9 restores it on the 13.0.6 class only). The POST after either reset is the v2.1
  ASIC_Init with memflag 0 (AmdgpuCore's `need_post` is true right after any reset), on an interpreter made for that run; it clears
  the engine-hung flag. The ATOM host reaches registers through `AmdCoreMmio` and has no PLL or MC space (AtomBios.md 6.1); a
  configuration write of less than a dword merges into the dword read back, and a write to the command half writes the status half 0.
- D52 (15.6, AmdgpuCore.md 15.4) The device's reset: refused (kNotRunning, nothing written) unless the bring-up runs, since the PSP
  and the APU SMU are the bring-up's; the Raven rule of 15.6 answers kDropped and writes nothing (the request is "dropped"; the caller
  learns it was not done instead of a success). The 15.6 table is given `smu_supports_baco = false` because BACO support is a property
  of the started SMU (G-SMUVRAM), so Vega 10/12/20 and Arcturus reset with mode 1; a forced BACO, a mode 2 on a discrete chip and a
  mode 1 on an APU are refused (kNotSupported). The reset magic is the first 64 bytes of the GART table, read just before the fini;
  after the POST VRAM counts as lost after mode 1 always and after mode 2 when the bytes differ or cannot be read
  (`vram_lost_after_reset`), and `vram_lost_count` goes up. The GART table is rebuilt and the GTT bound again after every reset (a kept
  table gets the same entries again). The fini before the reset uses kReset or kApuMode2Reset and keeps the PSP (the bring-up now calls
  `unload_microcode(true)` for every reason but unload); the bring-up's resume then reloads the firmware with `in_reset` and without
  `resume` (`AmdGfx9DeviceEngines::set_in_reset`). A failure after the fini leaves the engines stopped and names the step in status().
  The schedulers, user queues and IB tests around a reset (15.4 steps 1, 8, 9) belong to the owner of the rings.
- D53 (7.5 step 4, 9.8) The DF 3.6 hash settings (DF_CS_UMC_AON0_DfGlobalCtrl GlbHashIntlvCtl64K / 2M / 1G, `read_df_hash` in
  `AmdGfx9UmcRas`) are read once by the device when it creates the engine platform (into the UMC 6.7 address conversion) and when it
  builds the bring-up parameters (`tcp_hash_*`, written to TCP_ADDR_CONFIG on GC 9.4.1 / 9.4.2). Only DF 3.6 chips are read; an
  all-ones read or a chip without the register leaves every hash off. Before this review nothing read the register, so the TCP hash
  and the UMC 6.7 hash terms were always off.
- D54 (9.6) The KIQ flushes. The bring-up attaches its KIQ to the GMC as the last step of a successful init or resume (on a VF that
  is "at run time") and detaches it first in its fini and in the unwinding, so a flush never reaches a KIQ that is being stopped; a
  detach waits for a flush in progress (one `kernel::Mutex`, held while the KIQ is used). The per-VMID KIQ flush takes no semaphore (9.6
  says "a single write-then-wait packet"); its reference is the request word and its mask the VMID bit, so the CP waits for ACK bit
  vmid. Below the 8.3 MEC gate the flush is a KIQ register write and KIQ reads of ACK (1 us apart, the usual timeout), not MMIO, so that
  the GFXHUB is still reached while GFXOFF is on. The Vega 20 hive rule (FLUSH_TYPE 2 first) applies to both KIQ forms. Through the KIQ
  the PASID flush reports no VMID mask (the CP resolves the PASID). A KIQ that does not run the request gives `HubStatus::kKiqFailed`;
  the "reset pending ends the wait" rule of 9.6 is the reset owner's (the KIQ's own retry loop bounds the wait).
- D55 (9.7, AmdgpuCore.md 9.12, 14.1) The fault path. The IH offers each entry to the fault path before the dispatch table; rings 1 and
  2 (2 carries ring 1's overflow) count as "not ring 0" and are resolved where they are read (the IH runs from deferred work, which
  may sleep). The filter is given the timestamp of the last entry of the ring's previous pass. The filter expiry of step 7 uses the
  last written timestamp of ring 1, or of ring 0 where there is no ring 1 (the soft ring is fed from ring 0); expiries are queued and
  applied on the IH thread, which alone touches the filter (64 queued at most; more are counted as lost, and such a fault passes once
  the 5000-tick window ends). The retry-CAM doorbell (dword (ih + 3) << 1, 14.1) is written with the CAM index (src_data[2] & 0x3FF,
  9.7). UTCL2 faults read GFXHUB's status (GC 9.0-9.4.2 have one GFXHUB, whatever the IV node), VMC MMHUB0's, VMC1 MMHUB1's; a status
  that cannot be read (no such hub, a lost device) is counted. Without an `IAmdGfx9VmOwner` no VM is known: nothing is resolved and every
  fault is reported to nobody (status read and cleared, counted), which is what the hardware needs to go on; the device binds no owner
  (the VM manager is outside the unit).
- D63 (14.1-14.3; Vega.Mi300.md 6.2, 6.3) The MI300 IH is `AmdGfx9Ih`, not a second copy of it: 6.3 is 14.2 for the Vega 20 variant
  with other values. What depended on the `Chip` (the rings a chip has, the IH_CHICKEN and IH_RETRY_INT_CAM_CNTL indices, the GPA rule)
  is an `IhProfile` (`ih_profile(chip)` gives the old values; `ih_profile_mi300()` rings 0 and 1, 0x18D, 0xEA, GPA on bare metal with bus
  rings), and the NBIO steps 2 and 5 go through `IAmdGfx9IhNbio` (`AmdGfx9NbioIhSteps` wraps AmdGfx9Nbio; `AmdGfx9Mi300Nbio` implements
  it). The old constructor is unchanged, and AmdGfx9IhTest and AmdGfx9FaultsTest pass as before. The node ID of an MI300 entry is not
  the XCC (AmdgpuCore's `fault_hub` takes it as one), so `mi300_fault_hub` maps it (6.1, 6.4).
- D62 (VideoCodecs.md 4.2, 18.6; AmdgpuCore.IpBlocks.md) UVD 7 details the documents leave open. The decode ring test of 18.6 writes
  UVD_SCRATCH9, which is not in the UVD 7 register list of VideoCodecs.md 9.2; the unit seeds UVD_CONTEXT_ID (segment 1 + 0x5BD) with
  0xCAFEDEAD and has the ring write 0xDEADBEEF to it with PACKET0, padded to 16 dwords with PACKET0(UVD_NO_OP). The second Vega 20
  instance has no segment 0 in AmdgpuCore.IpBlocks.md, and its segment 1 is 0x9000 (the same as Arcturus' UVD[1] row); segment 0 is
  left without a base, so an access through it faults in the register helper instead of hitting instance 0. The UVD harvest fuse
  (UVD_PG0_CC_UVD_HARVESTING bit 1, segment 1 + 0xC7) is read per instance before anything is allocated; a fused-off instance gets no
  buffer and no write, and both fused off reports kHarvested; an all-ones read is kDeviceLost. Every instance is checked and its
  windows set (prepare, mc_resume) before the first VCPU boot, then all boot, then the rings are tested instance by instance
  (Sequences 3). Discrete Vega has no driver power gating for UVD (15.2), so no SMU message is sent and the clocks stay ungated
  (G-UVD7CG).
- D61 (8.1, 8.3, 13.2) The `_uvd` file is optional and read only on Vega 10/12/20 (`loads_uvd7`). It goes through the PSP as UcodeId Uvd
  (0x3B) and, on Vega 20, again as Uvd1 (0x3C) from the same placement (one copy of the image in the PSP buffer), after the SMC image.
  A missing file reports kNoFirmware, a file that does not parse sets `uvd_bad` (kBadFirmware) and leaves the image out of the plan;
  neither stops the PSP load. The firmware version decides the session count (8.3, `decode_uvd_version` with the Vega 20 split form):
  fewer than 40 sessions (before 1.80 on Vega 10/12) is refused as kOldFirmware, because the layout of the VCPU buffer for 40 sessions
  is what VideoCodecs.md 7.4 gives for UVD 7. A second Vega 20 instance whose image the PSP did not answer with an address is
  kNoFirmware (instance 1), unless it is harvested.
- D60 (13.2, 18 step 9; VideoCodecs.md 7.6, 15.4) The video engine is started by the device after a successful bring-up, not by
  `AmdGfx9BringUp`: the engine-part tests build the bring-up without VideoCodecs and FirmwarePspSmu, and the VCN 1.0 start needs both
  the PSP's answer (the image's TMR address) and the APU SMU. It is stopped before the 7.12 fini on every stop, suspend and reset
  (buffers kept over a suspend or reset, given back on a stop) and started again after a resume or reset. A video engine that does not
  come up is stopped again, powered down through the SMU and reported in `facts().video`; the graphics, compute and SDMA engines keep
  running, as amdgpu's IP blocks other than the common, GMC, IH, PSP, SMU, GFX and SDMA ones are not needed to drive a display or run
  compute. A start that fails after PowerUpVcn always sends PowerDownVcn.
- D59 (8.1, 13.2) The `_vcn` file is optional. Missing, the video engine reports kNoFirmware; one that does not parse (truncated, its
  payload past the end) sets `Gfx9Firmware::vcn_bad`, is left out of the PSP plan, and the video engine reports kBadFirmware; neither
  stops the PSP load of the other images. Only the chips whose video engine this unit builds (`loads_vcn1`: the Raven family) read it;
  the Renoir / Arcturus / Aldebaran VCN 2.x file is left for I1. (Since implementation pass 5 of the fifth round the Vega 10/12/20
  `_uvd` file is read the same way, D61; the `_vce` file is not, G-VCE4START.)
- D58 (8.4, 7.7 step 6, 9.1; AmdgpuCore.md 9.2) The CP table lives in VRAM. `RLC_JUMP_TABLE_RESTORE` takes the table's MC address
  >> 8 in one 32-bit register, so the table must lie below 1 TiB; the GART is placed by the "best fit" rule, which on GFX9 puts it at the
  top of the 48-bit space whenever VRAM starts low (and on the Raven family's carve-out at 0xF4_0000_0000 too, since the room above is
  larger), so a GTT address never fits. The bring-up still builds the tables in its GTT buffer, then asks the platform
  (`IAmdGfx9BringUpPlatform::place_cp_table`) for a copy the RLC can reach; the device takes one VRAM range from its heap on the first
  RLC resume, writes the words through the VRAM access (BAR or MM_INDEX), flushes the HDP (10.4) and gives `vram_start + offset`. It is
  written again on every RLC resume, so a VRAM loss in a reset needs nothing more, and freed with the engine platform. A platform that
  cannot place it stops the bring-up at the RLC step before RLC_JUMP_TABLE_RESTORE is written.
- D57 (8.1, 8.2, 9.8; FirmwarePspSmu.md 7.2 steps 10 and 14, 8.9; AtomBios.md 7.5, 9.3) The trusted applications. RAS is used on a
  RAS chip (Vega 20, Arcturus, Aldebaran) when the VBIOS reports memory ECC (umc_info, `ecc_from_umc_info`) or SRAM ECC (firmware
  capability bit 9); without a VBIOS nothing is known and RAS stays off. The loader's TA path zeroes the shared buffer and loads, so the
  RAS TA's init flags (which must be in the buffer at LOAD_TA) cannot go through it: the device masks the RAS TA out of the loader's
  `tas` and starts it right after the loader with `AmdFwRasTa` (the GECC step only with the dynamic boot configuration, capability bit
  17; then `initialize` with the flags: discrete, one XCC, no disabled channels, no NPS mode, no UMC mask, the VRAM type from the
  VBIOS memory table, poison mode from UMC 6.7 where it exists). So the RAS TA starts after HDCP, DTM, RAP and secure display instead
  of before them; nothing in FirmwarePspSmu.md makes the TAs depend on each other. A RAS TA that fails is recorded
  (`ras_ta_result`) and the bring-up goes on (step 14: logged). It is terminated before the loader's suspend (suspend, reset, unload).
  The other TAs: HDCP and DTM need nothing at load; RAP must answer INITIALIZE (method A) with success; secure display must answer
  QUERY_TA with success and 0xAB (its status pre-set to a generic failure); otherwise the loader unloads them. A non-zero PSP response
  status on these INVOKE_CMDs is a warning (6.4), the TA's status decides. PrepareMp1ForUnload (asked in a reset with RAS on MP0 11.0.2
  / 11.0.4) is sent to the PMFW the PSP loaded at the previous start, which still runs: no SMU table is needed for it.
- D56 (15.8, 18 step 11) The RAS late init runs after the late-init interrupt enables and before clock gating (amdgpu's order: late
  init, then gating), only when `BringUpParams::gfx_ras` (the device sets it on Vega 20, Arcturus and Aldebaran) and only on a cold boot:
  a resume and the re-init after a reset are not cold boots. A compute ring 0 that failed its ring test skips the GDS clear (reported)
  and the counters are still reset; a GDS clear that fails stops the bring-up (kLateInit). The counters are reset at cold boot on all
  three chips as step 11 lists them; whether a chip keeps its counts over a reboot for harvesting is not in the document, so earlier
  boots' counts are not kept.
- D42 (18, 7.5-7.8, 10.1) The bring-up (`AmdGfx9BringUp`): every buffer is allocated once by the first init and kept over a suspend;
  the IH and the rings share one write-back page; the scratch, dummy and IH ring pages are given by their bus addresses (AmdgpuCore.md
  9.6). Ring sizes: graphics, compute and SDMA 64 KiB, the KIQ 16 KiB; 8 kernel compute rings by default (10.1), ring 0 high priority
  when there is more than one. The page-queue choice (8.3) needs the SDMA firmware version, so the rings are made after step 6 and the
  IH before it. The KIQ ring test runs before the MAP_QUEUES packets (the KIQ must answer first); the graphics ring test and every SDMA
  test are fatal, a compute ring that fails is marked not ready and the bring-up goes on. The CP jump-table buffer of 8.4 is filled
  (CE, PFP, ME, MEC, then MEC2 where it has its own image) when the chip uses it. A kAbsent clock-gating kind (a sequence the documents do
  not give) is counted in the report and stays off; another failure is fatal. A first init that fails gives every buffer back; a failed
  resume keeps them. The device side (`AmdGfx9DeviceEngines`) carves the bring-up's buffers out of one 4 MiB GTT block (the bring-up
  takes some 60 buffers on Arcturus, more than the GTT's 48 slots), freed with its last piece. The GC maxima for the bring-up: the
  gpu_info.bin layout is not documented (G-GPUINFO), so the shader engines and RBs per engine come from GB_ADDR_CONFIG (5.3), one SH per
  SE (1.4), 16 CUs per SH (the 11.8 maximum; the CU discovery reads the real ones), and the discovery table's GC info on Renoir / Green
  Sardine. The doorbell aperture size is taken as the 4.1 minimum (2 MiB) because `IPciBus` gives no BAR size (R3).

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
- [x] D5 VGA disable on chips with display; MMHUB power gating request (Raven, Raven2); HDP init (HDP 4.2.1 MMHUB_GCC, 4.4.0 watermark).
  HDP init and the order in `AmdGfx9Gmc::hw_init`; the VGA release `release_legacy_vga` (decision D43) and the SMU's PowerGateMmHub
  (`AmdGfx9ApuSmu::power_gate_mmhub`, D44) through `AmdGfx9DeviceEngines` (AmdGfx9DeviceEnginesTest, AmdGfx9SmuTest).
- [x] D6 (decision D10) Hub programming of 9.5 (GFXHUB 1.0/1.1, MMHUB 1.0/9.4/1.7, Arcturus MMHUB1), system aperture with the last-256 KiB bug. MMHUB 1.7 (Aldebaran) is G-MMHUB17.
- [x] D7 TLB invalidation per VMID and by PASID, Vega 20 XGMI heavyweight flush (9.6). The ring form (`AmdGfx9Hub::ring_flush`) gives
  the words; the KIQ forms run on the bring-up's KIQ (D54).
- [x] D8 Fault handling, retry faults (9.7, 18 step 13): IV decode and hub mapping, FAULT_STATUS with the dummy read and the clear, the
  interrupt enables (now turned on by the bring-up's late init), retry configuration in the hub init, and the retry-fault path of
  AmdgpuCore.md 9.12 (`AmdGfx9Faults`: the IH's fault entries of rings 0-2, the soft ring and its worker, the filter and its expiry, the
  retry-CAM doorbell, resolution through `IAmdGfx9VmOwner`, the report; AmdGfx9FaultsTest, AmdGfx9BringUpTest; D55). The KIQ
  INVALIDATE_TLBS PASID flush and the per-VMID KIQ flush now run on the KIQ (D54). The VM manager itself (the VM by PASID, SVM ranges,
  page-table updates) is the owner's, outside the unit.
- [x] D9 PTE flags and MTYPE (9.4).
- [x] D10 UMC RAS (9.8), XGMI/WAFL PCS RAS (9.2): `AmdGfx9UmcRas` (channel addressing of UMC 6.1.1 / 6.1.2 / 6.7.0, the RSMU index
  mode, Arcturus' DF C-state messages through `IUmcPlatform`, counter init, the query with its counter reset, the error-address pass with
  both conversions, the 16 UMC 6.7 retired pages and the STATUST0 clear, the Aldebaran SMU ECC table versions 1 and 2, poison mode, the
  CPU-attached refusal) and `AmdGfx9PcsRas` (the PCS status registers of every chip, the Aldebaran masks, query and reset),
  AmdGfx9UmcRasTest, decision D41. The GMC's `IGmcPlatform::umc_init` (7.2 step 5.7) is to call `AmdGfx9UmcRas::init` when the device
  is wired (P1); the ECC table itself comes from the SMU (F3/F4). Since wave 2 pass 8 the device's `umc_init` hook runs
  `AmdGfx9UmcRas::init` (D45, AmdGfx9DeviceEnginesTest); the run-time query on Arcturus still needs the DF C-state message of the
  started SMU (F4).
- [x] D11 MMHUB clock gating (9.10). Raven medium grain is G-DAGBRV; Arcturus is G-MMHUB94CG.

### E. Interrupt handler (14)

- [x] E1 IH 4.x versions and rings (OSSSYS 4.0 vs 4.2 layouts, 14.1) on AmdgpuCore's IH code.
- [x] E2 IH init (14.2), ring read (14.3), graphics interrupt sources and enables (14.4, 7.5 step 8).
- [x] E3 IH_RB_CNTL through PSP PROG_REG on a VF (13.2a).

### F. PSP, SMU and thermal (7.4, 8, 15.7)

- [x] F1 Firmware file names per chip and engine (8.1), MEC2 presence, jump-table count and CP table size (8.4).
- [x] F2 Firmware version gates of 8.3 (CP warning, write-then-wait, cleaner shader, enlarged MEC doorbells, SDMA page queue and context
  switch, 32-bit predication, Aldebaran XNACK chaining, Raven GFXOFF RLC rule, Raven kicker).
- [x] F3 PSP start and load order (8.2) through FirmwarePspSmu. (Wave 2 implementation pass 3: the whole load at device level against
  the PSP model of `tests/FakeAmdGfx9Psp.hpp` in AmdGfx9DeviceStartTest: on Vega 20 the sysdrv and sOS bootloader stages, one KM ring,
  SETUP_TMR before the 14 LOAD_IP_FW in the PSP's ID order (SDMA0, SDMA1, CE, PFP, ME, MEC and its jump table, MEC2 and its jump table,
  RLC_G with the three v2.1 restore lists, SMC), LOAD_ASD, the TAs and, with RAS, the RAS TA; the same again after a resume, a power
  loss and a mode 1; the 12 images of the Raven family without a bootloader stage; the stop unloads every TA and destroys the ring.
  Recorded outside the unit or as gaps: the XGMI TA is the hive code's (FirmwarePspSmu.md 7.2 step 13, no hive code exists), Renoir's
  MP0 12.0.0 is G-PSP1200 (R4). Wave 2 implementation pass 2: the TA hooks and PrepareMp1ForUnload
  are done (D57): `start_loader_ta` (AmdGfx9PspTas) initialises the TAs the loader starts (RAP INITIALIZE with method A, secure-display
  QUERY_TA with the 0xAB answer, HDCP and DTM kept for the display), the RAS TA of a RAS chip whose VBIOS reports memory or SRAM ECC is
  started after the loader through FirmwarePspSmu's `AmdFwRasTa` with the GECC step and its init flags (`gfx9_ras_config`), terminated
  before the loader's suspend, and the loader now runs with `ras_enabled`; PrepareMp1ForUnload goes to the running PMFW of Vega 20
  (powerplay, 0x40) and Arcturus (swsmu arcturus map) through `AmdGfx9DgpuSmu` (AmdGfx9PspTasTest, AmdGfx9SmuTest,
  AmdGfx9DeviceEnginesTest). Earlier passes: the image plan `AmdGfx9PspLoad`: every file of 8.1 parsed, the
  part of each that becomes each microcode ID (CE/PFP/ME without the jump table, MEC1/MEC2 code and jump tables, RLC_G and the v2.1
  restore lists, SDMA per file or shared across the engines, SMC, CAP on a VF), the 4 KiB firmware-buffer layout and copy, the loader
  options per chip, and an end-to-end Vega 20 load through `amd_fw::AmdFwPspLoader` against FirmwarePspSmu's PSP model
  (AmdGfx9PspLoadTest, decisions D38, D39). Wave 2 pass 7: the device side `AmdGfx9DeviceEngines::load_microcode` reads the files of
  8.1 through the firmware source, parses and plans them, fills the firmware buffer (GTT), starts `AmdFwPsp` and loads through
  `AmdFwPspLoader` (resume: the same images again; suspend / unload: the loader's suspend), and hands the parsed images to the bring-up
  (AmdGfx9DeviceEnginesTest: no source, a missing file named, files that do not parse). Renoir's MP0 12.0.0 has no FirmwarePspSmu
  variant (G-PSP1200, R4). The XGMI TA is the hive code's on bare metal (FirmwarePspSmu.md 7.2 step 13); this driver binds no VF and
  no hive code exists yet (XGMI hives are outside the unit's bring-up, 9.2).)
- [gap] F4 Temperature for the probe through FirmwarePspSmu's THM layouts (15.7); SMU start. (Done: CTF_TEMP through `AmdFwThermal` on
  Vega 10/12 (THM 9.0) and Vega 20 (THM 11.0.2), all-ones refused; the firmware device adapter. Gap G-SMUVRAM: the discrete SMU start
  (FirmwarePspSmu.md 7.3 / 7.6) and the metrics-table temperature of the Raven family, Renoir, Arcturus and Aldebaran need SMU tables
  that FirmwarePspSmu places in VRAM only, which this unit cannot give (R3); those chips report -1, Vega 12 gets no SMU-side GFXOFF and
  BACO is never chosen.)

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
- [x] G11 Graphics ring start (10.3), write-back memory (10.2), ring tests (7.8 step 7): `AmdGfx9Cp::gfx_ring_start` (AmdGfx9CpTest);
  `AmdGfx9BringUp` allocates the 32 KiB write-back page, makes every ring on it (5 slots each, the IH's own), emits the 7.9 preamble,
  and runs `ring_test_pm4` on the KIQ (before any MAP_QUEUES, fatal), the graphics ring (fatal) and every compute ring (a failed one is
  marked not ready, 7.8 step 7). AmdGfx9BringUpTest against the engine model: all rings pass, a dead KIQ / graphics / compute ring.
- [x] G12 Kernel packets on the rings (10.7), recovery packets and queue resets (10.8), preemption (10.9), cleaner shader (10.10): soft
  recovery, compute queue reset and VMID reset step 1 of 10.8 and the wave-limit packets of 10.9 in `AmdGfx9Cp` (AmdGfx9CpTest); the
  10.7 packet set, the 10.8 step 2 tail, the CE / DE metadata and the graphics ring preemption of 10.9 and the cleaner-shader packet with
  its firmware gates in `AmdGfx9Packets` (AmdGfx9PacketsTest, decisions D47-D49). The cleaner shader binary is G-CLEANERBIN; the
  scheduler that emits a job's frame with these packets is AmdgpuCore's (AmdgpuCore.md 10).
- [x] G13 Hardware fini and suspend (7.12): the graphics-core steps 1-7 in `AmdGfx9GfxFini::fini` (AmdGfx9GfxFiniTest, decision D32);
  the blocks after it are `AmdGfx9Sdma::fini`, `AmdGfx9Gmc::gart_disable`, `AmdGfx9Ih::disable`, `AmdGfx9Nbio::hw_fini` (their own
  tests), called in that order by the device once the bring-up is wired (P1). The DCN 1.0 SDPIF save is M1.

### H. SDMA 4 (13.1)

- [x] H1 SDMA golden tables (through G1's apply), un-halt, context switch, gfx and page queues, UTC L1, ring tests:
  `AmdGfx9Sdma::start` and `resume_queue` for bare metal and a VF (AmdGfx9SdmaTest); `AmdGfx9BringUp` runs `ring_test_sdma` on every
  gfx and page queue (page queues where 8.3 says so; their doorbells in the second doorbell page, 10.12, so the device now maps 8 KiB of
  BAR 2). AmdGfx9BringUpTest: Vega 10 (2 engines, gfx + page), Arcturus (8 engines), a dead page queue.
- [x] H2 SDMA clock and power gating (13.1.1, 13.1.2), fini (13.1.3): `AmdGfx9Sdma::set_medium_grain_clock_gating`, `set_light_sleep`,
  `init_power_gating`, `fini`, AmdGfx9SdmaTest. Gap G-SDMAPGDEF.

### I. Video and others (13.2, 13.2a, 13.3)

- [ ] I1 Video per VideoCodecs.md (UVD 7 / VCE 4, VCN 1.0 / 2.x). Wave 2 implementation pass 4 of the fourth round: VCN 1.0 / JPEG 1.0
  for Raven, Picasso and Raven2 is done (`AmdGfx9Video`, D59, D60): the `_vcn` image through the PSP (UcodeId Vcn after the SMU slot),
  the VCPU buffer laid out by `vcn_layout` with the PSP holding the firmware (window 0 at the PSP's answer, offset 0), four 2 KiB rings in
  GTT (decode, two encode, JPEG with 256 bytes more for the patch), PowerUpVcn (0x0C) before the first VCN register and PowerDownVcn
  (0x0B) after the stop, the static VCN 1.0 start of 7.6 with VCN power gating and MGCG from 15.2, the JPEG 1.0 ring start and its
  64-dword patch at wptr + 512 (VideoCodecs.Sequences.md 7), the decode (SCRATCH9), encode (read pointer moves) and JPEG (JPEG_PITCH)
  ring tests of 18.6 at 1 us x 100 ms, the stop with the tiles gated, IH client 0x10 sources 124 / 119 / 120 / 126 to their rings
  (`route_video_interrupt`), and the device start / stop / suspend / resume / reset around it. AmdGfx9VideoTest runs it against a VCN 1.0
  model (`tests/FakeAmdGfx9Vcn.hpp`: PGFSM tiles, VCPU boot, LMI idle, the three ring kinds executing their test packets) on all three
  chips, with every failure (other chip, no image, bad image, each of the five allocations, a refusing SMU, tiles that never answer, a
  VCPU that never boots after ten resets, each ring that never runs, a dead device, a second start, a refused power-down) and the kept
  buffers of a suspend. Open in I1: UVD 7.0 / VCE 4.0 on Vega 10/12/20 (with the MMSCH path of I2 on a VF), VCN 2.2 on Renoir / Green
  Sardine (behind G-PSP1200 for Renoir), VCN 2.5 / 2.6 on Arcturus / Aldebaran, VCN 1.0 DPG (not used on the Raven family, 15.2), and
  the upper codec device over the rings (G-VIDEOSUBMIT).
  Wave 2 implementation pass 5 of the fifth round: UVD 7.0 on Vega 10 / 12 and UVD 7.2 on Vega 20 (both instances) is done
  (`AmdGfx9Uvd` on VideoCodecs' `AmdVideoUvd7`, D61, D62): the `_uvd` image through the PSP as UVD and UVD1, the harvest fuse, a VCPU
  buffer laid out by `uvd_layout` for 40 sessions with the PSP holding the firmware, the decode ring and both encode rings in GTT,
  every instance prepared before the first boot, the boot of 7.4 (ten tries of 100 x 10 ms), the decode and encode ring tests at
  1 us x 100 ms, the stop, buffers kept over a suspend or reset, IH clients 0x10 / 0x0E sources 124 / 119 / 120 to instance and ring
  (`route_uvd_interrupt`), and the device start after the bring-up. AmdGfx9UvdTest runs it against a UVD 7 model
  (`tests/FakeAmdGfx9Uvd.hpp`: harvest fuse, VCPU boot, UVD_STATUS, the decode ring running its PACKET0 writes, the encode rings
  moving their read pointers) on all three chips, with every failure (no image, bad image, old firmware, no UVD1 address, both
  instances harvested, a dead fuse read, each of the eight allocations, a VCPU that never boots on either instance, each of the six rings
  that never runs, a second start) and the kept buffers of a suspend; AmdGfx9DeviceStartTest runs the Vega 20 device with a `_uvd` file
  (16 LOAD_IP_FW, window 0 of each instance at the PSP's answer). Still open in I1: VCE 4.0 (G-VCE4START: VideoCodecs.md has no
  bare-metal VCE 4 start), the MMSCH path of a Vega 10 VF (I2 is built; calling it needs the VCE 4 part as well), UVD 7 clock gating
  (G-UVD7CG), VCN 2.x, and G-VIDEOSUBMIT.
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
- [x] J6 GFXOFF allow/disallow through the SMU: `AmdGfx9ApuSmu` as `IGfxoffControl` (SMU 10 / SMU 12 messages, exit poll, nesting,
  D44, GetSmuVersion), `AmdGfx9DeviceEngines::gfxoff_setup` (15.5 quirks, 8.3 RLC rule with the kicker, the Raven 1 SMU rule, the
  kicker RLC image), the bring-up's GFXOFF power-gating set, gate and ungate (D46; AmdGfx9BringUpTest, AmdGfx9DeviceEnginesTest,
  AmdGfx9SmuTest). Vega 12's SMU-side GFXOFF (15.3: GC 9.2.1 only toggles GFXOFF, feature bit 26) is wired in the bring-up
  (`gating_used`) but gets no control until the discrete SMU is started: that is F4, recorded as G-SMUVRAM.

### K. Reset and RAS (15.6, 15.8, Vega.Ras.md)

- [x] K1 Reset method per chip (15.6) and the Raven-family dropped reset rule.
- [x] K2 Graphics soft reset and RLC-only reset (15.6).
- [x] K3 Mode 1 / mode 2 / BACO sequences through AmdgpuCore and FirmwarePspSmu; BACO on a RAS chip with the doorbell interrupt off.
  Mode 1 (AmdgpuCore's MODE1 with the PSP form of FirmwarePspSmu.md 15.9) and mode 2 (the APU SMU message) with the PCI snapshot, the
  engine-hung flag, the POST through AtomBios asic_init with the kept VBIOS, the VRAM-lost check by the reset magic, the GART rebuilt
  and the bring-up again `in_reset` (`AmdGfx9Reset`, `AmdGfx9Device::reset_asic`; AmdGfx9ResetTest, AmdGfx9SmuTest,
  AmdGfx9BringUpTest, AmdGfx9DeviceEnginesTest, AmdGfx9RegistrationTest; D51, D52). BACO and its RAS doorbell-interrupt rule are
  G-SMUVRAM (BACO support and the BACO messages belong to the started discrete SMU). At device level (wave 2 implementation pass 3,
  AmdGfx9DeviceStartTest): Vega 20 and Vega 10 mode 1 through the PSP model with the configuration space restored, the memory
  controller's all-ones window, the POST, the VRAM loss counted, the GART rebuilt and the load again; a PSP that does not answer in the
  reset (kResetFailed, the device reports it and refuses the next reset); Picasso mode 2 (DeviceDriverReset 2, GFXOFF left first, no VRAM
  loss); the Raven 0x15DD request dropped with nothing written; PrepareMp1ForUnload in a Vega 20 reset with RAS.
- [gap] K4 GFX RAS: EDC init, error counters, fault cleaner, GDS clear, GPR init (15.8, Vega.Ras.md). (Done: `AmdGfx9Ras`: the counter
  query and reset of every GC counter register of Vega 20, Arcturus and Aldebaran from the generated tables, the UTC groups of both
  layouts, the Aldebaran error-status registers and MMHUB 1.7 counters, the GDS clear on a compute ring, AmdGfx9RasTest, decision D40;
  the cold-boot late init of 18 step 11 calls the GDS clear and the counter reset (`step_ras_late_init`, D56, AmdGfx9BringUpTest).
  Gap G-RASSHADERS: the GPR initialisation and the fault cleaner need shader binaries the document describes but does not give.)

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

- [gap] N1 Section 16 workarounds not covered by the items above. Every row is done except two that are recorded gaps: the DCN 1.0
  SDPIF save (G-SDPIF, its register is in no companion) and the BACO doorbell-interrupt rule (G-SMUVRAM, with BACO). (The memory width of 9.8 / 16 is done in implementation pass 5:
  `AmdGfx9Vbios` reads the VBIOS (VRAM copy or ROM port), the VRAM-info or integrated-system width, the DF 3.6 channel fallback and
  the Vega 10 VF 2048 bits (AmdGfx9VbiosTest, AmdGfx9RegistrationTest, D50; G-DFCHAN, G-DF21). Checked row by row in implementation
  pass 4: the dummy reads (B8),
  the MMHUB semaphore and the last-256-KiB aperture (D6, D7), the hive flush (D7), the GDS wave-ID reset (G12), Picasso MMHUB power
  gating (D5), GFXOFF boards, old Raven RLC and the kicker (J5, J6, F2), Picasso AM4 (F1), the dropped ASIC reset (K1), the KIQ fini
  (G9), CP_PQ_WPTR_POLL_CNTL on a VF (G13), SDMA F32 polling on a VF (H1), the VGA release (D5), the write-then-wait fallback (G12),
  the Renoir golden order (G1) and the debug RLC settings (D49) are done. The dropped Raven reset is now applied by the device's reset
  (K3, D52). Open: the DCN 1.0 SDPIF save (M1, register missing: G-SDPIF); the BACO doorbell-interrupt rule is G-SMUVRAM with BACO itself.)

### O. GC 9.4.3 and later (1.5, Vega.Mi300.md)

- [x] O1 Identification of GC 9.4.3/9.4.4/9.5.0, XCC/AID partitions, doorbell layout 1: `AmdGfx9Mi300Topology` (GC version from the
  discovery entry, external revision, SDMA image; GET_INST over the XCC/SDMA/VCN masks, AID presence from the SDMA groups, VM hub
  numbers, IH node to logical XCC; compute status/CP_HYP_XCP_CTL/capability and NPS status/capability decode, the validity,
  compatibility and auto rules, the per-XCC CP_HYP_XCP_CTL of a direct switch, the PSP 0x27 command body, the partition instance
  masks of Vega.Mi300.md 2.3 and the memory partition of a compute partition; doorbell layout 1, the NBIO 7.9 DOORBELL0/S2A routing
  words for every SDMA slot, the IH and VCN, the XCC_DOORBELL_FENCE values, the SMN address of another AID; the XCC-local packet
  register offset and the GC 9.4.3 golden values), AmdGfx9Mi300TopologyTest. Using them in a bring-up is O2.
- [x] O2a Vega.Mi300.md 2.1, 2.2, 3 step 1, 4-7 and 9.5 as blocks: the generated register companion, per-instance access with the SMN
  path, GFXHUB 1.2 / MMHUB 1.8, NBIO 7.9 init and doorbell routes, the OSSSYS 4.4.2 IH (D63) and the IV routing of 6.1-6.6, SDMA 4.4.x
  (AmdGfx9Mi300HubTest, AmdGfx9Mi300BlocksTest; wave 2 implementation pass 6 of the sixth round).
- [ ] O2 The rest of the bring-up: the graphics core per XCC (Vega.Mi300.md 8.1-8.10: constants, RLC, MEC load and partition set-up,
  KIQ and kernel queues per XCC, interrupt enables, CU masks, watchdog / idle / queue reset, clock gating), the memory ranges and MTYPE
  rules of 9.1-9.4, and the device that runs section 3 in order with these blocks (GMC, IH, PSP and SMU, GFX, SDMA). Open because the
  passes ran out, not because of a missing layer; the discovery copy needs R7 for NBIO segment 8 (G-MI300SEG8) or the device supplies
  it.

### P. Device bring-up

- [x] P1 Device wiring: the registered probe instance runs the bring-up order of section 18 with the classes above (NBIO, GMC and the
  hubs, IH, PSP and SMU (F3/F4), GC constants, RLC resume, CP resume with the KIQ and the rings, SDMA, ring tests) and the fini of 7.12
  in the order of G13. (Done: `AmdGfx9BringUp` runs steps 3-10 in order and undoes every step that ran when a later one fails; its fini
  follows G13; suspend keeps the memory and resume restores the MQDs (AmdGfx9BringUpTest). `AmdGfx9Device::start` creates it after the
  memory placement with `AmdGfx9DeviceEngines` (GTT memory, the PSP load, bus mastering, the GC maxima, the GMC hooks, the APU SMU's
  SDMA power control; decision D42), `suspend` / `resume` / `stop` call its suspend, resume and unload. Since wave 2 pass 8 no GMC
  hook refuses: with a firmware source the device starts the engines on Vega 10, Vega 12, Vega 20, Raven, Picasso, Raven2 and
  Arcturus; `facts().engine_blocker` names the reason on Renoir / Green Sardine (G-PSP1200) and Aldebaran (G-MMHUB17). Open: a
  device-level test of a whole start (and of a reset, K3) against a PSP model (the registration test has no firmware source, so it
  stops at the blocker). What it needs, found in wave 2 implementation pass 2: a PSP model on the unit's BAR model (FirmwarePspSmu's
  `tests/FakeAmdFwPsp.hpp` runs on its own `FakeAmdFwGpu` only, so a `tests/FakeAmdGfx9Psp.hpp` on `FakeAmdGfx9Gpu` with
  `resolve_psp_registers` for the offsets), GPU-address translation of the device's GTT through the GART table in the VRAM model
  (the PTEs carry the host DMA addresses), the engine model's ring resolution during `start()` (the device gives its bring-up only once
  it runs: an accessor to the bring-up object is needed), and synthesised Vega 10 / Vega 20 firmware files (the builders of
  AmdGfx9PspLoadTest plus sOS / TA containers). The SMU start of the discrete chips after the PSP load is G-SMUVRAM (F4). GFXOFF in the bring-up is done (J6).
  Wave 2 implementation pass 3: all four are built (`tests/FakeAmdGfx9Psp.hpp`, `tests/FakeAmdGfx9Firmware.hpp`, the GART
  translation in AmdGfx9DeviceStartTest, `AmdGfx9Device::bring_up_object()` / `engine_platform()`), and AmdGfx9DeviceStartTest runs the
  whole start, stop, suspend, resume and reset of the registered device on Vega 20, Vega 10, Raven and Picasso (see F3 and K3). The
  device's DMA memory comes from an arena mapped below 2 GiB in that test, because on the host a bus address is the virtual address
  and the IH dummy page must lie below 1 TiB (7.1a) inside the 44-bit DMA mask (9.1).)

## Never run on hardware

Everything. No MI300 part was available: the MI300 register access, the hub, NBIO 7.9, IH and SDMA 4.4.x sequences (O2a) have only met
`tests/FakeAmdGfx9Mi300.hpp`, whose segment bases are invented (no MI300 base table is published, Vega.Mi300.md 10). In particular the strap index per NBIO version (A2), the probe's VRAM size from RCC_CONFIG_MEMSIZE on APUs, and the RLCG
path (B3) have only been checked against register models. The NBIO SMN accesses, the PCIE_BIF RAS clearing order and the IH
enable writes of both variants (pass 2) have likewise only met the models of `tests/FakeAmdGfx9Gpu.hpp` and `tests/FakeAmdGfx9Smn.hpp`. The hub init values, the
invalidation-engine handshake (`tests/FakeAmdGfx9Hub.hpp` models the semaphore and ACK as 9.6 describes them), the XGMI and HDP writes
(pass 3) have only been compared with the document. The MMSCH 1.0 table and mailbox (I2) have only met the command model of
AmdGfx9MmschTest; no Vega 10 VF was available. The VCN 1.0 start (I1) has only met the model of `tests/FakeAmdGfx9Vcn.hpp`, which
follows VideoCodecs.md; in particular whether the PSP's LOAD_IP_FW answer carries the VCN image's TMR address on Raven firmware, the
PGFSM tile split with power gating, and the JPEG 1.0 patch position were never seen on a Raven-family board. The UVD 7 start (I1) has
only met the model of `tests/FakeAmdGfx9Uvd.hpp`; the instance-1 base 0x9000 of Vega 20, the UVD_CONTEXT_ID ring test (D62) and the
PSP's answer for UVD1 were never seen on a Vega board.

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
- G-SOFTRING (closed by D55): the 16 KiB soft ring of 14.1 is AmdgpuCore's `AmdCoreSoftIhRing` inside the fault path
  (`AmdGfx9Faults`); `AmdGfx9Ih` marks it enabled (14.2 step 9) and hands its fault entries over.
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
- G-VGAREG (closed by decision D43): 7.2 step 5.2 writes VGA_HDP_CONTROL.VGA_MEMORY_DISABLE and VGA_RENDER_CONTROL.VGA_VSTATUS_CNTL,
  but neither register's SOC15 index is in a Vega or DisplayCore document. The unit derives them from the legacy layout and
  DisplayCore's D1VGA_CONTROL (checked against the reference headers); the DisplayCore register companion should list both (DCE 12:
  segment 1 offsets 0x0A and 0x00).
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

- G-GPUINFO: the per-chip GC maxima (shader engines, SHs per SE, CUs per SH, RBs per SE) come from `gpu_info.bin` on the discrete chips
  and Raven, whose layout is in no document; the bring-up derives them from GB_ADDR_CONFIG instead (D42). The derived CU maximum (16)
  is an upper bound: the CU discovery of 11.8 masks it down to what the chip has, but the always-on CU count of 15.3 assumes it.

- G-CLEANERBIN (G12): 10.10 describes the cleaner shader (one 76-dword wave64 image for GC 9.0.1-9.4.2) and says the binary is not
  reproduced. Without the machine code there is nothing to install, so the bring-up gives SET_RESOURCES cleaner-shader address 0 and
  `AmdGfx9Packets::cleaner_shader` is never asked to emit; the document should carry the shader words.
- G-IBSTATUS (G12): 10.9 sets the DE payload's ib_completion_status to PREEMPTED on resume without giving the value. The unit uses 1
  (the reference tree's IB_COMPLETION_STATUS_PREEMPTED, read for the fact only); Vega.Structures.md should list the values.

- G-VIDEOSUBMIT (I1): the VCN 1.0 rings exist and pass their tests, but no decode or encode job is submitted: VideoCodecs' upper
  `AmdVideoCodecDevice` needs a ring object with fences and an interrupt path over this unit's GTT buffers and IH, and linking it would
  pull the software codecs into the unit (R6). Until then `AmdGfx9Device` offers no `video_codec()`; the rings are reached only by the
  ring tests. Not a hardware limit.

- G-VCE4START (I1): VideoCodecs.md gives VCE 4.0 only as the MMSCH table of a VF (13.2a, built as I2) and its register list; the
  bare-metal VCE 4.0 start (the VCPU cache windows of the encoder, its boot and status poll, its ring registers) is not in the document,
  and VideoCodecs' own status records the same (S5b). So the `_vce` file is not read, no VCE image is put in the PSP plan and the
  encoder of Vega 10/12/20 stays off; UVD 7's own encode rings are started instead. The document should give the VCE 4 start.
- G-UVD7CG (I1): Vega.md 15.2 gives no UVD clock or power gating for discrete Vega, and VideoCodecs.md has no UVD 7 clock-gating
  sequence (its MGCG sequences are for VCN). The UVD clocks are left as the boot left them (ungated). Power use only, not function.

- G-PSP1200: Vega.md 1.3 gives Renoir MP0 12.0.0, but FirmwarePspSmu's `psp_traits` knows 12.0.1 (Green Sardine) and not 12.0.0, so
  `psp_supported(Chip::kRenoir)` is false and the PSP load cannot start on Renoir (request R4). Nothing is faked: the plan reports kNoPsp
  to its caller there.

- G-DFCHAN (9.8): Vega.KernelRegisters.md gives DF_CS_UMC_AON0_DramBaseAddress0.IntLvNumChan [5:2] (DF 3.6) but not what its values
  mean. The unit decodes it as {1, 2, -, 4, -, 8, -, 16, 32, -, -, -, 2, 4, 8, -} channels (the reference driver's df_v3_6 table, read
  for the fact only; "-" names no count, and the width then stays unknown). The companion should give the encoding.
- G-DF21 (9.8): the DF 2.1 / 2.1.1 / 2.5 data fabric of Vega 10, Vega 12 and the Raven family (and Renoir's DF, known only from
  discovery) has no register in any companion, so the channel fallback of 9.8 is not available there: when the VBIOS gives no width
  the width is reported unknown (`VramWidthSource::kNone`). The companion should list the DF 1.7-driver register.

- G-GECCDEFAULT (D57): whether ECC is "enabled by default" (the GECC policy's `default_ecc_enabled`) comes from umc_info 3.3 / 4.0
  only (taken from the reference driver, which keeps it off for umc_info 3.1 / 3.2 whatever the ECC bit says); AmdAtomMemoryInfo's
  `AtomEccInfo` does not say which revision it read, and the GFX9 boards are taken to carry 3.1 / 3.2, so the unit keeps it off. With
  the dynamic boot configuration on a board that carries umc_info 3.3 with ECC on by default (possibly Aldebaran, which is blocked by
  G-MMHUB17), a GECC that is off would then stay off where the reference enables it for the next boot (a GECC that is on stays on). AtomBios's ECC reader should report the revision or the default.
- G-SMUVRAM (F4, K3, J6): every SMU table of every GFX9 chip (the powerplay tables of Vega 10/12/20 and Raven, the swsmu driver table
  of Arcturus, Renoir and Aldebaran) is VRAM-only in FirmwarePspSmu's generated tables (`TableBuffer::vram_only`,
  `PowerplayTableInfo::vram_only`), and FirmwarePspSmu's buffers need a CPU byte view (`GpuBuffer::cpu`). The shared layer maps BAR 0
  only as an `IRegisterSpace` (R3), so `AmdGfx9FwDevice` refuses `Placement::Vram` (G-VRAMVIEW) and neither `AmdFwPowerplay::allocate_tables`
  nor the swsmu driver table can be placed. Without them: no discrete SMU start (FirmwarePspSmu.md 7.3 / 7.6, the power-play table
  from the VBIOS included), no metrics-table temperature (FirmwarePspSmu.md 15.4: the Raven family, Renoir, Arcturus and Aldebaran
  report -1), no SMU-side GFXOFF on Vega 12, and no BACO (its support and messages are the started SMU's, FirmwarePspSmu.md 15.8), so
  BACO is never chosen (D52) and the RAS doorbell-interrupt rule around it has nothing to wrap. Fixed by R3.

- G-DFHASH (7.5 step 4, D53): the document says the TCP hash copies the DF 3.6 hash settings, without a condition. The unit reads
  DfGlobalCtrl on every DF 3.6 chip and uses its three bits as they are; whether the bits are meaningful only for some HBM channel
  interleave settings (IntLvNumChan) is not stated. A hardware read on Arcturus and Aldebaran should confirm.
- G-DIEID (6.5, 9.8): Aldebaran's golden die table and the UMC 6.7 channel-index table are picked by "the die ID read from SMUIO", but
  no companion gives that SMUIO register. The device uses die 0 for both (`BringUpParams::die_id`, `UmcRasParams::die_id`); the second
  die of an MI250 would get die 0's tables. Aldebaran's engines are blocked anyway (G-MMHUB17). The companion should list the register.
- G-MI300SEG8 (Vega.Mi300.md 2.1, 7.2): NBIO 7.9 uses register segment 8 (DOORBELL0_CTRL_ENTRY_n, BIFC_DOORBELL_ACCESS_EN_PF,
  BIFC_GFX_INT_MONITOR_MASK), but AmdgpuCore's `IpEntry` keeps `kMaxSegments` = 8 bases (segments 0-7), so the discovery parser
  drops it. `mi300_bases_from_discovery` takes segment 8 as an argument and fails without it (R7).
- G-SDPIF (9.9, 16, M1): DCHUBBUB_SDPIF_MMIO_CNTRL_0, which the Raven family must save before S3 and restore after it, is in no
  DisplayCore or Vega register companion (DisplayCore.RegistersDcn10Dcn20.md has the other DCHUBBUB_SDPIF registers only), so the save
  cannot be written; the companion should list it.

## Integration requests

- R7 (AmdgpuCore owner): raise `amd_core::kMaxSegments` from 8 to at least 9 (the MI300 NBIO 7.9 entry lists nine bases; segment 8
  holds the doorbell routing registers of Vega.Mi300.md 7.2), so that `mi300_bases_from_discovery` can take every base from the table
  (G-MI300SEG8). Nothing in this unit depends on the change: the device passes segment 8 in until then.

- R6 (kernel build / AmdVideo owner): `AmdGfx9Video.cpp` uses the AmdVideo library (src/Hardware/VideoCodec/AMD/VideoCodecs:
  AmdVideoCatalog, AmdVideoMemory, AmdVideoShared, AmdVideoEngine, AmdVideoDpg, AmdVideoVcn, AmdVideoJpeg, AmdVideoJpeg10Ring,
  AmdVideoPackets, AmdVideoInterrupt, and since the UVD 7 part AmdVideoUvd7 and AmdVideoFirmware). The manifest does not name it in a `needs` line, because @needs would then link the whole library
  into every device test and its codec device needs the software codecs, which no unit provides (the same as Navi2x R11); the tests list
  those sources. The kernel image must link the AmdVideo library whenever this unit is linked. Please either make it a needed unit whose
  codec-device part is optional, or link it for the AMD GPU units in the kernel build.

- R5 (shared driver layer owner): the VBIOS sources of AtomBios.md 7.1.1 that need the platform (the ACPI ATRM method and VFCT table,
  the PCI expansion ROM BAR, the ROM the platform firmware handed over) are not lent by `DriverServices`. An APU's VBIOS is normally
  found in VFCT; this unit reads only the VRAM copy (and the ROM port on discrete chips), so a board whose firmware leaves no copy in
  VRAM gives no VBIOS. Please add ACPI table access and a ROM BAR mapping to the driver contract.

- R4 (FirmwarePspSmu owner and document): Vega.md 1.3 gives Renoir MP0 12.0.0; FirmwarePspSmu.md 1.2's variant table lists 11.0.3 and
  12.0.1 as v12 but not 12.0.0 (its section 1.1 row names only 12.0.1 for the GFX9 APUs), and `psp_traits` follows it. Please settle
  which variant 12.0.0 is and add it. Until then the Renoir PSP load is refused (G-PSP1200).

- R3 (shared driver layer owner): `IPciBus` cannot tell a unit how large a BAR is, and `DriverServices` maps a BAR only as an
  `IRegisterSpace`. Please add a BAR size query (`memory_bar_size(address, index)`) and a way to map a prefetchable BAR as write-combined
  memory with a CPU byte view. Until then the unit sizes BAR 0 from the Resizable BAR capability or uses MM_INDEX (D37), and cannot give
  FirmwarePspSmu VRAM-only buffers (G-VRAMVIEW), which keeps every SMU table, and with them the discrete SMU start, the metrics
  temperature and BACO, out of reach (G-SMUVRAM).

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
python3 -I src/Hardware/GraphicsProcessingUnit/AMD/Vega/generate_mi300_registers.py   # the MI300 tables of Vega.Mi300Registers.md
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/AMD/Vega
```

Regenerate the clear-state table with `python3 -I src/Hardware/GraphicsProcessingUnit/AMD/Vega/generate_clear_state.py`, the swizzle tables with `python3 -I src/Hardware/GraphicsProcessingUnit/AMD/Vega/generate_swizzle.py` and the structure
layouts with `python3 -I src/Hardware/GraphicsProcessingUnit/AMD/Vega/generate_structures.py`.

Tests: AmdGfx9ResetTest, AmdGfx9VbiosTest, AmdGfx9PacketsTest, AmdGfx9ChipTest, AmdGfx9SwizzleTest, AmdGfx9MetadataTest (single thread, KernelStubs), AmdGfx9GoldenTest, AmdGfx9GcTest, AmdGfx9RegistrationTest, AmdGfx9NbioTest,
AmdGfx9ReadMmrTest, AmdGfx9IhTest, AmdGfx9GmcTest, AmdGfx9CpTest, AmdGfx9SdmaTest, AmdGfx9GfxPowerTest, AmdGfx9ClearStateTest, AmdGfx9RlcTest,
AmdGfx9GfxFiniTest, AmdGfx9AldebaranTest, AmdGfx9DiscoveryTest, AmdGfx9MemoryTest, AmdGfx9PspLoadTest, AmdGfx9MmschTest, AmdGfx9RasTest,
AmdGfx9Mi300TopologyTest, AmdGfx9Mi300HubTest, AmdGfx9Mi300BlocksTest, AmdGfx9UmcRasTest, AmdGfx9BringUpTest, AmdGfx9DeviceEnginesTest, AmdGfx9FaultsTest, AmdGfx9DeviceStartTest, AmdGfx9VideoTest, AmdGfx9UvdTest (single thread, KernelStubs) (HostThreads.cpp;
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

Wave 2 pass 7 (2026-12-29): AmdGfx9BringUpTest, AmdGfx9DeviceEnginesTest, AmdGfx9RegistrationTest, AmdGfx9DiscoveryTest,
AmdGfx9MemoryTest, AmdGfx9PspLoadTest, AmdGfx9RasTest and AmdGfx9Mi300TopologyTest built with `-fsanitize=thread` (the sources of
`driver_units.py test-command`, output under build/hosttmp/AmdGfx9/tsan2/): no reports. AmdGfx9BringUpTest also ran with ASan and UBSan.
Mutation: leaving the MEC halted after the MQDs (no `cp_compute_enable(true)`) made AmdGfx9BringUpTest fail (the KIQ test times out).

Independent review after wave 2 implementation pass 6 (2026-12-29): about 90 hand-typed offsets, fields and sequence steps checked
against the document (the NBIO indices and bits of 7.1 / 7.1a, the IH registers and IH_RB_CNTL fields of 14.1, the HDP flush bits of
10.4, the MQD and KIQ HQD order of 10.5 / 10.6 with RLC_CP_SCHEDULERS, the SDMA quantum encoding and UTCL1 timeout of 13.1, the 9.5
aperture and PDB0 values, the 9.7 IV decode, the 15.6 method table and the Raven rule): no disagreement. Found and fixed: nothing read
DF_CS_UMC_AON0_DfGlobalCtrl, so the 7.5 step 4 TCP hash and the 9.8 UMC 6.7 hash terms were always off (D53, `test_df_hash` in
AmdGfx9UmcRasTest). Recorded: G-DFHASH, G-DIEID, G-SDPIF. No file outside the unit's ownership is changed.

Last check (wave 2 implementation pass 6 of the sixth round, 2026-12-30): `driver-unit-check.sh` passed: compile x86_64, aarch64,
riscv64 ok (43 sources, 0 warnings), loongarch64 ok (86 toolchain notes, the triple-implied note); all 37 tests passed, the new
AmdGfx9Mi300HubTest and AmdGfx9Mi300BlocksTest included, and AmdGfx9IhTest / AmdGfx9FaultsTest unchanged after the IhProfile change
(D63). Mutation: F32 polling on bare metal instead of a VF in the SDMA 4.4.x queue resume made AmdGfx9Mi300BlocksTest fail in 3
checks. (After the check only this status file changed.)

Check before that (wave 2 implementation pass 5 of the fifth round, 2026-12-30): `driver-unit-check.sh` passed: compile x86_64, aarch64,
riscv64 ok (38 sources, 0 warnings), loongarch64 ok (76 toolchain notes, the triple-implied note); all 35 tests passed, the new
AmdGfx9UvdTest included. Mutation: never stopping the second Vega 20 instance after a failed start (`touched` only on instance 0) made
AmdGfx9UvdTest fail in 11 checks. (After the check only this status file changed.)

Check before that (wave 2 implementation pass 4 of the fourth round, 2026-12-30): `driver-unit-check.sh` passed: compile x86_64, aarch64,
riscv64 ok (37 sources, 0 warnings), loongarch64 ok (74 toolchain notes, the triple-implied note); all 34 tests passed, the new
AmdGfx9VideoTest included. Mutation: never running the VCN 1.0 stop (tiles left on) and marking the engine running before its start
succeeded made AmdGfx9VideoTest fail in 13 checks. (After the check only this status file changed.)

Check before that (wave 2 implementation pass 3 of the third round, 2026-12-30): `driver-unit-check.sh` passed: compile x86_64, aarch64,
riscv64 ok (36 sources, 0 warnings), loongarch64 ok (72 toolchain notes, the triple-implied note); all 33 tests passed, the new
AmdGfx9DeviceStartTest included. Mutations: running the reset's reload not `in_reset` (no PrepareMp1ForUnload) made
AmdGfx9DeviceStartTest fail; binding the GTT one page off made it fail in 116 checks; before D58 every Raven-family start in it stopped
at the RLC step. (After the check only a comment at the top of `AmdGfx9Device.hpp` changed.)

Check before that (wave 2 review pass 1, 2026-12-30): `driver-unit-check.sh` passed: compile x86_64, aarch64, riscv64 ok (35 sources, 0
warnings), loongarch64 ok (70 toolchain notes, the triple-implied note); all 31 tests passed. Mutations: reporting every fault as
ring 1 (no soft-ring hand-over) made AmdGfx9FaultsTest fail; a KIQ write-then-wait with the VMID bit as reference made
AmdGfx9BringUpTest fail.

Check before that (this review, 2026-12-29): `driver-unit-check.sh --clean` passed: compile x86_64, aarch64, riscv64 ok (34 sources, 0
warnings), loongarch64 ok (68 toolchain notes); all 30 tests passed.

Check before that (wave 2 implementation pass 6, 2026-12-29): compile x86_64, aarch64, riscv64 ok (34 sources, 0 warnings), loongarch64 ok
(68 toolchain notes); all 30 tests passed. Mutation: writing the command dword back whole (status half included) in the PCI restore
made AmdGfx9ResetTest fail.

Check before that (wave 2 implementation pass 5, 2026-12-29): compile x86_64, aarch64, riscv64 ok (33 sources, 0 warnings), loongarch64 ok
(66 toolchain notes); all 29 tests passed. Mutation: reading the VRAM copy with the dword order swapped (offset ^ 4) made
AmdGfx9VbiosTest fail.

Check before that (wave 2 implementation pass 4, 2026-12-29): compile x86_64, aarch64, riscv64 ok (32 sources, 0 warnings), loongarch64 ok
(64 toolchain notes); all 28 tests passed. Mutation: dropping TC_MD_ACTION_EN from the full-flush fence made AmdGfx9PacketsTest fail.

Check before that (wave 2 implementation pass 3, 2026-12-29): compile x86_64, aarch64, riscv64 ok (31 sources, 0 warnings), loongarch64 ok
(62 toolchain notes); all 27 tests passed. Mutation: dropping the ungate from `AmdGfx9BringUp::fini` made AmdGfx9BringUpTest fail
(GFXOFF never disallowed, the gate's RLC_PG_CNTL bits left set).

Check before that (wave 2 pass 7, 2026-12-29): compile x86_64, aarch64, riscv64 ok (30 sources, 0 warnings), loongarch64 ok (60 toolchain
notes); all 26 tests passed.

Check before that (wave 2 pass 6, 2026-12-29): compile x86_64, aarch64, riscv64 ok (28 sources, 0 warnings), loongarch64 ok (56 toolchain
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
