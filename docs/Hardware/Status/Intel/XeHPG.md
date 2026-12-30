# Intel Xe-HPG / Xe-LPG (DG2 Arc Alchemist, ATS-M, Meteor Lake, Arrow Lake): state of the driver unit

The unit `src/Hardware/GraphicsProcessingUnit/Intel/XeHPG` (manifest `Driver.unit`, name `IntelXeHpg`, namespace
`hardware::intel_xehpg`) is the wave 2 family unit for graphics IP 12.55 (DG2, ATS-M) and 12.70 / 12.71 / 12.74 with media 13.00
(Meteor Lake, Arrow Lake). It is written from [docs/Hardware/Intel/XeHPG.md](../../Intel/XeHPG.md) and its companions
(`XeHPG.Registers.md`, `XeHPG.Commands*.md`, `XeHPG.Structures.md`, `XeHPG.VideoProgramming.md`, `XeHPG.Workarounds.md`), on top of the
wave 1 unit `Intel/MemoryAndSubmission` (`hardware::intel_mem`: forcewake, uncore, steering, pcode, stolen probe, GGTT, PPGTT, PAT,
TLB, execlists, context images, interrupts, RC6/RPS, reset, the GT bring-up order), and in later passes `Intel/GuCHuC`,
`Intel/DisplaySkylakeAndLater` and `Intel/EuIsa`. What it adds is what the document has beyond those: identification of the 38 PCI IDs and
the GMD_ID decode, the SoC ("GU") glue of the discrete cards (driver FLR, boot firmware wait, local-memory ready), fuse decoding and
steering targets, local and stolen memory layout, the MOCS tables, and (in later passes) workarounds, engine defaults, CCS mode, flat CCS
and copy services, the aux table, the render/compute state, interrupts and hardware errors, power and resets, and the registration.

The unit needs `Intel/MemoryAndSubmission` and, since the fourth round's pass 6, `Intel/GuCHuC` (8.2 to 8.4). `Intel/GuCHuC` builds for
x86-64 and AArch64 only, so the unit's arch line followed (`arch: x86_64 aarch64`; it was `all`): the discrete DG2 and ATS-M are PCI cards
that riscv64 and loongarch64 boards could carry too (integration request 18).
**It has never run on hardware**, and no QEMU machine has an Intel GPU: everything is checked against register models written from the
document.

Implementation pass 6 of 6. Pass 1 wrote this checklist, the register generator (`generate_registers.py`), identification (A1 to A6),
the SoC glue (B2 to B5), fuse decoding and steering (D2, D3, E1), the reference clock (D4), the memory layout (C1, C2), the MOCS
tables (C6) and the device model the tests use (`tests/FakeIntelXeHpgGt.hpp`). Pass 2 added the forcewake wiring (D1), the workaround
generator and the GT, engine, context, whitelist and user-space workarounds (F1 to F4), the engine list and engine defaults (G1) and
the compute engines with CCS mode (G2). Pass 3 added the PCI function (B1), the local-memory allocator (C3), the GGTT, PPGTT and
PAT rules (C4, C5), TLB invalidation by register (C7), the aux table (C8) and the flat-CCS blits (C9). Pass 4 added the interrupts
of both GTs on the tile master path with the hardware error reporting of the discrete parts (L1, L2), RC6 on the host and under the
GuC (M1), the frequency readouts and SLPC (M2), power gating (M3), engine and GT reset (M4), the hardware monitor (M5) and with it the
users of the pcode power setup (B6). Pass 5 added the command generator (`generate_commands.py`, every command and structure of
`XeHPG.Commands.md`, `XeHPG.Commands3D.md` and `XeHPG.Structures.md` as field constants, and the 3D state header list of
`XeHPG.Workarounds.md` section 3) with a field packer (`IntelXeHpgCommandBuilder.hpp`), the context images of 10.1 checked against
the wave 1 `IntelMemLogicalContext` (H1), the execlist port and the ring job of 10.4 with every flush, the aux invalidation and the DG2
compute GuC tail (H3), the indirect context and per-context batches of 10.5 (H4), and the default context recording of 10.2 (H2).
Pass 6 added the registers of the structures companion to the command generator (`rg::`), the context initialization batches of
11.2 for every engine class (I1), the CFE_STATE / COMPUTE_WALKER / STATE_BASE_ADDRESS / 3DSTATE_BTD / PIPELINE_SELECT encoders of 11.3,
11.4 and 11.5 (I2), the Tile4 / Tile64 swizzles, the mip tail and the surface rules of 11.6 with a generator over the document's tables
(`generate_surfaces.py`, I4), and the cross-check of `IntelMemMcr`'s steering against 6.3 with the unit's own steered read (D5).
The second round added the registration and bring-up (N1), suspend / resume (M6) and the SFC lock at reset (part of K1). The third
round, pass 1, put the ray tracing structures (I3) into the manifest with their test; pass 2 added what user space is told (17.1,
N2a: `IntelXeHpgUapi.hpp/.cpp` and `IntelXeHpgDevice::uapi_inputs`, checked through the wave 1 xe and i915 query handlers); pass 3
recorded the default context of every engine class at bring-up through the direct execlist port (N1b), with an execlist / CSB model
of the board (`tests/FakeIntelXeHpgExeclist.hpp`). Items left: E2, G3, G4, I5, J1, the codec and VEBOX part of K1, K2 to K4, N2b.
The fourth round, pass 4, added the OA stream engine of 13.3 (K3a, `IntelXeHpgOa.hpp/.cpp`); its user-space side (K3b) waits for
N2b.
The fourth round, pass 5, added the 3D notes of 11.7 (I5a, `IntelXeHpgPipeline3d.hpp/.cpp`: the mesh pipeline, URB allocation,
TBIMR, VFG / TE, CPS, draws and indirect draws with the user-space workarounds that act on them).
The fourth round, pass 6, added the firmware facts of 8.2 to 8.4 over the GuCHuC unit (`IntelXeHpgFirmware.hpp/.cpp`): the GuC unit's
platform description per GT, the WOPCM plan and programming (G3), the GUC_CTL_WA bits and workaround KLVs of 8.3 checked against what
the GuC unit builds (G4a), and the hwconfig table decoded, checked against the fuses and applied (E2a).
An independent review after pass 6 (2026-12-29) re-ran the clean check, compared about 100 register offsets, field positions and
constants of sections 5.3, 6.2, 6.3, 7.4 to 7.6, 8.2 to 8.4, 9.1, 14, 15.1 to 15.5 and the register companion with the code (no
difference found), and added `[[nodiscard]]` to `XeHpgDrawState::before_primitive` / `after_primitive` and `decode_internal_child`.
Items left: E2b, G4b, I5b, J1, the codec and VEBOX part of K1, K2, K3b, K4, N2b.
The fifth round, pass 1, split N2b and added its first two layers: the execlist scheduler of exec queues and jobs (N2b1,
`IntelXeHpgScheduler.hpp/.cpp`) and the buffer storage with the 17.3 guarantees through a kernel migrate context on the copy engine
(N2b2, `IntelXeHpgObjects.hpp/.cpp`), both run on a new command streamer model of the board (`tests/FakeIntelXeHpgGpu.hpp`, used by
the execlist model when a test calls `FakeXeHpgBoard::execute_commands()`). The device gained `engine_status_page`, `uncore`, `mcr`,
an engine-interrupt listener called outside its locks, and the engines a reset took (`reset_engine(..., affected)`).
Items left: E2b, G4b, I5b, J1, the codec and VEBOX part of K1, K2, K3b, K4, N2b3 to N2b5.
The fifth round, pass 2, added the third layer: the user address spaces and binds of 17.2 (N2b3, `IntelXeHpgVm.hpp/.cpp`) with the
TLB invalidation of 9.8 on every engine of every GT, userptr ranges through a pinning interface the DRM layer is to provide
(`IXeHpgUserPages`, integration request 19), and the new status `Fault` (EFAULT). `XeHpgObjectInfo` gained `may_be_local` /
`prefer_local`.
Items left: E2b, G4b, I5b, J1, the codec and VEBOX part of K1, K2, K3b, K4, N2b4, N2b5.
The fifth round, pass 3, added the fourth layer: the xe backend (N2b4, `IntelXeHpgXeBackend.hpp/.cpp`) with the hang-replay
state in the scheduler (`XeHpgContextDesc::replay`, `read_image`), `XeHpgVms::invalidate_range` and the count of `revalidate`.
Items left: E2b, G4b, I5b, J1, the codec and VEBOX part of K1, K2, K3b, K4, N2b5.
The fifth round, pass 4, added the last layer: the i915 backends (N2b5, `IntelXeHpgI915Backend.hpp/.cpp`: the GEM, bind, VM and
submission backends of the wave 1 i915 ioctls over N2b1 to N2b3). The scheduler gained jobs made of the caller's commands
(`XeHpgJobDesc::payload`, emitted in place of the batch start), caller-made fences, a pre-merged wait, job slots reserved ahead
(`reserve_job` / `release_job`), the three ban policies of i915 contexts (`XeHpgBanPolicy`, per-context guilty / innocent counts, a
guilty context that is not banned resumes after the failed job) and `ring_state`. The execlist model now honours the CS MMIO remap
bit of the context image's LRI headers, so that a context made from another engine's default image (one per class, 10.4.4) runs:
before this, a batch on VCS2 or VECS1 of DG2 never ran in the model.
Items left: E2b, G4b, I5b, J1, the codec and VEBOX part of K1, K2, K3b, K4.
Pass 5 split K3b and added its first half, the xe observation interface without a running stream (K3b1, `IntelXeHpgOaUapi.hpp/.cpp`):
the OA units of the query, the report formats as the interface encodes them, metric sets (ADD_CONFIG / REMOVE_CONFIG with the register
check) and the STREAM_OPEN and stream CONFIG properties with every rule of the open. G4b (and with it E2b, K2 and K4) was looked at
first and is blocked: the GuCHuC unit loads the GuC with its scheduler on and has no option to turn it off, which this unit needs while
it submits through execlists (integration request 26); GuC submission itself is a unit of its own size. Items left: E2b, G4b, I5b, J1,
the codec and VEBOX part of K1, K2, K3b2, K4.
Pass 6 split the codec part of K1 and added its first layer, the decode frame layer of `XeHPG.VideoProgramming.md` sections 1 to 7
(K1a, `IntelXeHpgVideo.hpp/.cpp`): the 107 video commands of `XeHPG.CommandsVideo.md` generated into
`IntelXeHpgVideoCommandTables.hpp` (generate_commands.py), the register, buffer and AVP tables of the programming companion generated
into `IntelXeHpgVideoTables.hpp` (new generate_video.py), the VDBOX register addressing, the per-codec frame plans, the common frame
wrapper with its status slot and decoding, the HuC stream-to-long run of short-format HEVC and the internal buffer sizes of AVC, HEVC,
VP9 and AV1. Items left: E2b, G4b, I5b, J1, K1b (the per-codec picture and slice encoders, encode, VEBOX and the video interface), K2,
K3b2, K4.
An independent review after pass 6 (2026-12-29) re-ran the clean check, compared the video registers, VD_CONTROL_STATE /
VD_PIPELINE_FLUSH / MFX_WAIT / MI_FORCE_WAKEUP bits and the 4.1, 5.1 and 6.1 tables and formulas with the code (no difference found),
added `[[nodiscard]]` to the OA stream's private register helpers, the four `start_worker()` and `XeHpgGu::from_pcode`, and split K2:
the parts of 13.2 that need no running GSC (K2a, `IntelXeHpgPxp.hpp/.cpp`, IntelXeHpgPxpTest) are done. Items left: E2b, G4b, I5b,
J1, K1b, K2b, K3b2, K4.

## Checklist

Section numbers are those of the hardware document. An item is ticked only when the document's behaviour for it is implemented in
full and covered by a host test (exact register sequences, every timeout, all-ones devices, failure paths). Bring-up order (section 18).

### A. Identification (1, 7.1 step 1)

- [x] A1 PCI device IDs of 1.2: all 38, with die (G10/G11/G12) and the Meteor Lake / Arrow Lake U and H groups; unknown IDs refused.
- [x] A2 DG2 revision to graphics and display stepping (1.3), with the next-higher rule and a "future" stepping above the table.
- [x] A3 Meteor Lake / Arrow Lake GMD_ID (`0xd8c`, `0x380d8c`, display `0x510a0`): architecture, release and stepping; 12.70/12.71 on
      Meteor Lake, 12.71/12.74 on Arrow Lake, media 13.00, display 14.0 or none; all-ones (dead) and wrong versions refused.
- [x] A4 Display version and presence: 13.0 on DG2, none on ATS-M, 14.0 from the display GMD_ID on Meteor Lake / Arrow Lake.
- [x] A5 Per-family facts and limits of 1.4 (discrete, local memory, flat CCS or aux table, media GT, GSC, SR-IOV, PXP, CCS count,
      PAT and MOCS sizes, uncached and display MOCS, prefetch sizes, 64 KiB local pages, DMA bits) and the firmware names of 8.1.
- [x] A6 `generate_registers.py` → `IntelXeHpgRegisters.hpp` from `XeHPG.Registers.md`: offsets, engine-relative and indexed registers,
      fields (32 and 64 bit), values, and the register table with MCR / masked / VF-accessible flags.

### B. Bus resources and SoC glue (4, 7.1, 15.4, 15.5)

- [x] B1 BARs (4.1): BAR 0 (64-bit, at least 16 MiB, registers 0-4 MiB, the GGTT from 8 MiB), BAR 2 (64-bit prefetchable: local memory
      on DG2, the stolen window beyond its first 8 MiB on Meteor Lake) sized with decoding off and put back, D0 entry through the PM
      capability with the 10 ms recovery, memory decoding and bus mastering, the 46-bit DMA limit of 4.4 (`IntelXeHpgPci`). A BAR 2
      resize is the PCI layer's (open gaps).
- [x] B2 Driver-initiated FLR (15.4): skip when GU_CNTL_PROTECTED bit 31, three 3 s phases, the GU_DEBUG status bit cleared before and
      after; Busy, Timeout per step and Dead reported.
- [x] B3 Boot firmware wait on the discrete parts (7.1 step 4, 15.5): DGFX_PCODE_STATUS (`0x7e`) every 10 ms for up to 3 minutes, a busy
      or timed-out mailbox retried, rejected command reported, link downgrade bit reported, then GU_CNTL bit 7 (LMEM_INIT).
- [x] B4 Tile count (7.1 step 5, `0x101800` bits 15:8 + 1): one tile, more refused as Unsupported.
- [x] B5 Device-level Wa_22010954014 (16.1): SGSI_SIDECLK_DIS in XEHP_CLOCK_GATE_DIS on DG2 / ATS-M, read back.
- [x] B6 Pcode power setup (15.5): the I1 limit read and written (`read_i1_limit`/`write_i1_limit`), in milliamps or milliwatts through
      `XeHpgHwmon::read_i1`/`write_i1` (10.6 fixed point, bit 31 watts, out-of-range refused); the min-frequency table is never written
      on this family (no shared LLC, 15.5).

### C. Memory (9)

- [x] C1 Local memory of DG2 / ATS-M (9.1): LMEM_INIT, SG_TILE_ADDR_RANGE(0) size and offset, flat-CCS base (through MCR), GSM, DSM, the
      WOPCM at the top, the nesting of 3.1 checked, small-BAR (CPU-visible) limit, stolen memory inside BAR 2.
- [x] C2 Stolen memory of Meteor Lake / Arrow Lake (9.2): GGMS = 3, GMS codes, WOPCM, BAR 2 + 8 MiB, the GSC PSMI clip (Wa_14019821291)
      through the media GT; reserved codes refused.
- [x] C3 A local-memory allocator over [0, ccs_base) with 64 KiB pages, the CPU-visible region for CPU access only (failing early), other
      buffers above it first, page retirement (9.1 step 5, 9.4; `XeHpgLocalMemory`, thread-safe, TSan run).
- [x] C4 GGTT rules of 9.3 through `IntelMemGgtt` (`ggtt_config`: 4 GiB, scratch page in local memory on DG2, GuC range
      [4 MiB, `0xfee00000`), uncached GTT; `ggtt_placement` with 64 KiB local granularity; `ggtt_entry` with the device-memory and PAT bits;
      `invalidate_ggtt`: `GUC_TLB_INV_CR` on each GT before the GuC runs, the GuC's request through `IXeHpgGucTlb` afterwards).
- [x] C5 PPGTT of 9.4 through `IntelMemPpgtt` (48-bit, four levels, scratch page, PS64 with 64 KiB local pages, never compact tables, 4 KiB
      local mappings refused), PAT of 9.5 (DG2 4 entries, Meteor Lake 5 with L4 policies, the media GT copy) programmed and read back.
- [x] C6 MOCS tables of 9.6: DG2 LNCF table of 63 indices, Meteor Lake global and L3 tables of 16, on both GTs; programmed multicast and
      read back.
- [x] C7 TLB invalidation by register (9.8) for the awake engines of each GT through `IntelMemTlb` (`invalidate_engine_tlbs`), the GuC TLB
      through C4's `invalidate_ggtt`.
- [x] C8 Aux translation table of Meteor Lake (9.9): the 12.70 table format (1 MiB granules, 4 KiB CCS, 2 KiB L1 tables), the per-engine
      base and invalidation registers, the context setup (base pairs per engine class) and the invalidation sequence (LRI with MMIO remap,
      `MI_SEMAPHORE_WAIT` register poll) (`XeHpgAuxTable`).
- [x] C9 Flat CCS (9.7): `XY_CTRL_SURF_COPY_BLT`, `XY_FAST_COPY_BLT`, `XY_FAST_COLOR_BLT` (every field), `MI_FLUSH_DW` brackets,
      8 MiB requests and 1024-block commands, CCS save / restore / copy / clear, the migrate identity map (`IntelXeHpgBlit`).

### D. Access patterns (6)

- [x] D1 Forcewake wiring for this family (6.2) through `IntelMemForcewake` with the fused engine mask of E1 on both GTs; the GT,
      RENDER, VDBOX, VEBOX and GSC wells (`forcewake_config`, `check_forcewake` against the registers of 6.2, `expected_domains`).
- [x] D2 MCR replication types of 6.3 for DG2 and both Meteor Lake GTs (DG2 implicit ranges winning the MSLICE overlap).
- [x] D3 Steering targets of 6.3 (DSS with hwconfig DSS per group, DG2 L3BANK / MSLICE / LNCF, Meteor Lake L3BANK and media OADDRM), the
      batch-buffer steering value of `CS_MMIO_GROUP_INSTANCE_SELECT`, and the `SteerTopology` given to `IntelMemMcr`.
- [x] D4 Reference clock (7.4): crystal code, CTC shift, timestamp frequency, tick / nanosecond conversion.
- [x] D5 A cross-check of `IntelMemMcr`'s steering choices with D3 (`check_steering`: the first, middle and last offset of every range
      of 6.3 per GT, the first eight differences kept, offsets without a live instance counted) and the unit's own steered read
      (`read_mcr`: plain for plain and implicit offsets, the D3 target otherwise). On DG2 the one difference is 0xf000-0xffff, which
      `IntelMemMcr` steers as MSLICE where 6.3 makes it implicit (integration request 15); both Meteor Lake GTs agree everywhere. The
      bring-up (N1) runs it once per GT.

### E. Topology and firmware tables (7.5, 8.4)

- [x] E1 Fuses (7.5): video engines from `0x9140` (`0x389140` on the media GT) within the platform's possible engines, geometry and
      compute DSS, EU pairs, L3 banks (DG2 and Meteor Lake patterns), CCS per quadrant, GSCCS only with its firmware; read through the
      uncore, dead device refused.
- [x] E2a The hwconfig table (8.4) decoded and checked (`IntelXeHpgFirmware.hpp/.cpp`): the whole blob validated through the GuCHuC
      unit's walker (`uc_hwconfig_valid`) before any key is read, every key of 8.4 decoded (first entry wins, an entry without a value
      reads 0), Wa_18040209780 (the Meteor Lake / Arrow Lake GS thread count not used, 312); `check_hwconfig` against the fuses of E1
      (live DSS within key 70 or key 2, EUs per DSS within key 71 or key 3, the highest live DSS inside max slices x DSS per slice, the
      engines of each class within the table's counts, an L3 bank on when the table gives a bank size; the first failing key with both
      values); `apply_hwconfig` gives D3 its DSS per group (key 70 / key 1); `limits_3d` the thread and URB limits from the table or 1.4.
      IntelXeHpgFirmwareTest (every key, every cut of the blob, every bit flipped, each maximum one below the fused count).
- [ ] E2b Fetching the table at bring-up (`intel_uc::UcHwconfig::fetch` on the primary GT once the GuC runs, then E2a, the blob kept for
      `uapi_inputs`). Needs the running GuC of G4b.

### F. Workarounds (7.2, 7.3, 16)

- [x] F1 Generator over `XeHPG.Workarounds.md` with stepping and platform conditions (`generate_workarounds.py` →
      `IntelXeHpgWorkaroundTables.hpp`: 73 register rules from the xe table and the i915 rows that add to it, 50 default-context
      headers of 10.2, 70 user-space workarounds); every i915 row is either mapped to rules or recorded as covered, or the generator
      stops.
- [x] F2 GT workarounds and tunings applied and verified (7.3): masked writes, full writes, read-modify-write (steered read, multicast
      write through `IntelMemMcr` for replicated registers), the read-back pass with each rule's mask, Dead / Invalid / NoWake with the
      failing register; merged per register with conflicts refused; the save/restore list for the GuC (7.2) with masked and steering
      flags (`guc_save_restore_list`).
- [x] F3 Engine and context workarounds, the register whitelist (12 FORCE_TO_NONPRIV slots, unused ones on RING_NOPID read-only). The
      16.1 rows that are register writes are in these lists; the rows that are not (reset order, context-restore batches, the default
      context, the scratch page, GuC flags, small BAR, 64 KiB mapping) are carried by the items of the sections they name (M4, H2, H4,
      C4, C5, G4, C3).
- [x] F4 User-space side workarounds (16.2) as facts for the user-mode driver (`mesa_platform`, `user_workaround_applies`,
      `find_user_workaround`).

### G. Engines and firmware (7.6, 7.7, 8)

- [x] G1 Engine list and register bases for both GTs (5.2), engine defaults (7.6): HWSTAM, HWS_PGA (read back), GFX_MODE, RING_CMD_CCTL
      with the uncached MOCS, GSCCS PSMI_CTL / PWRCTX_MAXCNT, BLIT_CCTL on the context list; the engine's well held for the sequence.
- [x] G2 Enabling the compute engines and CCS mode (7.7, 10.6): RCU_MODE on the first render/compute engine, DG2 fixed mode with the
      round-robin slice assignment, 1/2/4 engines (n must divide the slice count), exposed engines in the engine list.
- [x] G3 WOPCM layout (8.2) through the GuCHuC unit (`plan_wopcm`, `program_wopcm`, `guc_addressable`): the GuCHuC unit's WOPCM size
      (4 MiB) and hardware-context area (36 KiB) for each GT checked against 8.2 (and its 16 KiB GuC and 8 KiB stack reserves by
      `static_assert`), the layout computed with `uc_wopcm_compute` / validated with `uc_wopcm_valid`, or programmed with
      `uc_wopcm_program` (GUC_WOPCM_SIZE and DMA_GUC_WOPCM_OFFSET written once and read back, a locked layout taken and checked); the
      GuC's GGTT range [WOPCM size, 0xfee00000) with no wrap-around. IntelXeHpgFirmwareTest (DG2 and both Meteor Lake GTs, with and
      without a HuC image, images too large, a locked layout too small, registers that do not take the write, a dead device). The call
      at load time is part of G4b.
- [x] G4a GuC parameters of 8.3 (`uc_platform`, `expected_guc_wa_flags`, `expected_guc_klvs`, `check_guc_parameters`): the GuCHuC
      unit's `UcPlatform` filled from this unit's identity and each GT's fuses (DG2 and ATS-M as its DG2 platform, G11 dies, steppings
      converted, render and compute engines, the media GT); the GUC_CTL_WA bits (DUAL_QUEUE, PRE_PARSER, CONTEXT_ISOLATION on G11,
      HOLD_CCS_SWITCHOUT, ENABLE_TSC_CHECK_ON_RC6) and the ADS workaround KLVs (0x9002, 0x900b with GuC 70.44+, both without data) worked
      out from 8.3 per GT and compared with what `uc_workaround_flags` and `uc_build_workaround_klvs` build: they agree on DG2-G10,
      DG2-G11, ATS-M150, ATS-M75 and both GTs of Meteor Lake and Arrow Lake H, with GuC 70.40 and 70.53 (IntelXeHpgFirmwareTest).
- [ ] G4b Loading and running the GuC on each GT (two GuCs on Meteor Lake: 7.1 step 15, the ADS with `guc_save_restore_list`,
      `program_wopcm`, GuC submission instead of execlists, SLPC through the running GuC) and the HuC through the GSC (HECI on DG2, the
      GSC firmware on Meteor Lake), with the firmware files of 8.1.

### H. Submission (10)

- [x] H1 LRC image layout of 12.55 / 12.70 (10.1) through `IntelMemContextImage`.
- [x] H2 Default context recording (10.2) with context workarounds.
- [x] H3 Execlist port without GuC (10.3), ring command sequences and flushes (10.4).
- [x] H4 Workaround batches at context restore (10.5).

### I. Render and compute (11)

- [x] I1 Context initialization batch (11.2): render (PIPELINE_SELECT 3D, the non-pipelined 3D state with the standard sample
      positions, CS_CHICKEN1 / FF_MODE2 / CHICKEN_RASTER_1 / CHICKEN_RASTER_2 / L3SQCREG5 and COMMON_SLICE_CHICKEN3 with shared border
      colours, the aux table base on Meteor Lake / Arrow Lake, the base addresses with their flushes, 3DSTATE_BTD with ray tracing, the
      five binding table pointers, the null coarse-pixel surface, STATE_COMPUTE_MODE with the Meteor Lake throttle, mesh and task off,
      CFE_STATE with 112 threads per DSS, 3DSTATE_3D_MODE on Arrow Lake H), compute (with Wa_14015782607 on DG2 and the ATS-M
      invalidations, CS_CHICKEN1 at the engine's own base), copy and video (the aux table base where there is one);
      `build_context_init_batch`, a failed build leaves the writer failed.
- [x] I2 CFE_STATE / COMPUTE_WALKER encoders (11.3), STATE_BASE_ADDRESS (11.4): the walker with its interface descriptor (SLM and
      preferred SLM codes, sampler count code, threads per group, barriers), the execution mask, post sync and inline data, systolic mode
      only on DG2 / ATS-M / Arrow Lake H; the indirect group counts (MI_LOAD_REGISTER_MEM of GPGPU_DISPATCHDIMX/Y/Z); STATE_BASE_ADDRESS
      with every base, size, MOCS, the L1 cache control and the bindless sizes, 3DSTATE_BINDING_TABLE_POOL_ALLOC, the flushes before and
      the invalidation after (instruction cache on G11, Wa_16013000631); PIPELINE_SELECT with the switch flushes (Wa_16013063087 on DG2);
      3DSTATE_BTD with the size code, the dispatch-timeout split and the scratch offset (the BTD part of I3).
- [x] I3 Ray tracing structures (11.5) (`IntelXeHpgRayTracing.hpp/.cpp`): BINDLESS_SHADER_RECORD and the 32-byte shader binding
      table handles with the local-argument offsets, RT_DISPATCH_GLOBALS, the scratch layout (hot zones, hardware and software ray
      stacks) and the ray query buffer, the DSS / stack-ID / stack / hot-zone addressing, the raygen trampoline launch (group shape,
      inline parameters, COMPUTE_WALKER), the BVH format (internal nodes with the conservative 8-bit quantization in integer arithmetic
      on the IEEE-754 bit patterns, quad, procedural and instance leaves, the primitive leaf descriptor), MemRay, MemHit, the traversal
      stack (decoded and re-encoded bit-exactly), hit commit, ray query start / end, the trace-ray and bindless spawn / retire messages
      and the hit shader type of the bindless payload; every encoder checks each field and writes all or nothing
      (IntelXeHpgRayTracingTest, internal nodes also against random boxes).
- [x] I4 Tile4 / Tile64 layout with the mip tail and the compression rules (11.6): the swizzles of all 13 Tile64 layouts and Tile4
      (generated from the document), tile shapes, surface addresses, mip-tail slot offsets and the start level as Mesa chooses it, the
      alignment, valign and scratch pitch encodings, the allowed aux usages and which carry an aux address, buffer alignments (local
      memory, Tile64, Wa_22015614752, 1 MiB on aux-map parts), the copy-engine rule for compressed depth / stencil / HiZ.
- [x] I5a Mesh shading, TBIMR and the other 3D notes of 11.7 (`IntelXeHpgPipeline3d.hpp/.cpp`): 3DSTATE_TASK_CONTROL / MESH_CONTROL
      (a disabled stage written as zeros), TASK_SHADER / MESH_SHADER (Local X Maximum, threads per group and the execution mask from the
      group size and SIMD width, the SLM and preferred-SLM codes of 11.3, systolic mode only on DG2 / ATS-M / Arrow Lake H, Maximum
      Primitive Count n - 1, the index formats and topologies of the table), both _DATA commands, MESH_DISTRIB, TASK_REDISTRIB,
      SBE_MESH, CLIP_MESH, 3DMESH_1D / 3DMESH_3D; 3DSTATE_URB_ALLOC_VS/HS/DS/GS/TASK/MESH with the minimum and maximum entries of 1.4 and
      `urb_kib_per_slice` (hwconfig key 68, else 768 KiB), the Wa_16014390852 reset after a task shader (six zero allocations in the
      workaround's order and the post-sync PIPE_CONTROL, DG2 / ATS-M); 3DSTATE_TBIMR_TILE_PASS_INFO with the tile counts that cover a
      render target, the null pixel-shader 3DSTATE_CONSTANT_ALL every part needs; 3DSTATE_VFG (RR_STRICT with tessellation, RR_FREE
      without; instance granularity by Wa_14019166699; threshold disable by Wa_14014851047) and 3DSTATE_TE (distribution off,
      RR_STRICT by Wa_22012699309, off with the primitive ID by Wa_14015055625; factors as IEEE bits, non-negative and finite); the CPS
      control buffer and its 8x8 extent; `XeHpgDrawState`: geometry and mesh stages never on together (a task shader needs the mesh
      shader), the last 3DSTATE_DS sent again before each tessellated draw (Wa_22018402687, all parts), a PIPE_CONTROL after every third
      3DPRIMITIVE (Wa_16014538804, DG2 / ATS-M), indirect draws through EXECUTE_INDIRECT_DRAW on Arrow Lake H (count buffer, max count,
      argument format, MOCS) and elsewhere through MI_LOAD_REGISTER_MEM of the 3DPRIM registers (and MI_LOAD_REGISTER_IMM of a zero base
      vertex for a non-indexed draw), each whole draw sequence checked for room first. IntelXeHpgPipeline3dTest (every dword by hand
      from the field tables, the workaround choices on DG2-G10, DG2-G11, ATS-M, Meteor Lake H and Arrow Lake H, every refusal, every
      writer too short).
- [ ] I5b The upper `IGraphicsDevice` interface (contract 4.3, `IntelXeHpgGraphicsDevice.*`). Needs the buffer objects, VMs and exec
      queues of N2b and a shader backend for this ISA (`Intel/EuIsa`, contract 4.4).

### J. Display (12)

- [ ] J1 Display presence and wiring to `DisplaySkylakeAndLater` / `IntelDg2Display` (version 13 and 14), the framebuffer path.

### K. Video and other engines (13)

- [ ] K1 SFC lock handling at reset, codec programming per `XeHPG.VideoProgramming.md` (13.1), VEBOX.
      Done (wave 2 pass 1 of the second round): the SFC forced lock of 13 / 15.4 step 3 at engine reset, through `IntelMemReset` and
      checked on the DG2 registers in IntelXeHpgDeviceTest (VCS0: lock `base + 0x88c`, in use / ack bits 0 / 1 of `base + 0x890`,
      GDRST bit 5 | 17; VECS0: `base + 0x201c` / `0x2018` / `0x2014`, GDRST 13 | 17; an SFC that never acknowledges: Timeout, no
      GDRST write, the lock cleared; a fused-off SFC (HSW_PAVP_FUSE1 bit 24 + n) is not locked). Open: codec programming and VEBOX,
      split into K1a and K1b.
- [x] K1a The decode frame layer of `XeHPG.VideoProgramming.md` sections 1 to 7 (`IntelXeHpgVideo.hpp/.cpp`): every command of
      `XeHPG.CommandsVideo.md` generated (`IntelXeHpgVideoCommandTables.hpp`, namespace `vcmd`: headers, every field, embedded
      structures, arrays, plain fields wider than 64 bits as dword ranges) and the section 1 registers, the 4.1 and 5.1 cache-line
      tables and the 38 AVP buffers of 6.1 generated (`IntelXeHpgVideoTables.hpp`, generate_video.py); `vdbox_register` (absolute
      offsets on VCS n as commands use them) and `vdbox_register_mmio` (+0x380000 on the media GT); `video_frame_plan` for AVC, MPEG-2,
      JPEG, VP8, HEVC, VP9 and AV1 (the MI_FORCE_WAKEUP well, the pipe, VD_CONTROL_STATE or AVP_VD_CONTROL_STATE, the
      VD_PIPELINE_FLUSH bits, the status registers); `XeHpgVideoFrame`, the frame wrapper of section 2 (MI_FORCE_WAKEUP with both
      masks, the aux-table pairs on Meteor Lake / Arrow Lake, the status start tag, VD_CONTROL_STATE initialization once, every
      pipe-mode select between two MFX_WAIT with its header and length checked, scalable-mode pipe lock / unlock, the end: memory
      implicit flush, VD_PIPELINE_FLUSH, MI_FLUSH_DW with an optional fence, the status registers by MI_STORE_REGISTER_MEM, MI_FLUSH_DW,
      the end tag, MI_BATCH_BUFFER_END; steps out of order NotReady, every step whole or not at all); the HuC stream-to-long run of
      section 4 (HUC_IMEM_STATE, HUC_PIPE_MODE_SELECT between MFX_WAITs, HUC_IND_OBJ_BASE_ADDR_STATE, HUC_VIRTUAL_ADDR_STATE with up to
      16 regions, HUC_DMEM_STATE to 0x2000, HUC_STREAM_OBJECT and HUC_START per slice, VD_PIPELINE_FLUSH; VCS0 only, HUC_STATUS and
      HUC_STATUS2 stored after the codec's registers); `read_video_status` (the tags, MFX_ERROR_FLAG & 0xfbff, MFX_MB_COUNT 15:0,
      HCP_DEC_STATUS 31:18, HCP_CABAC_STATUS & 0x0879, the CRCs, AVP_DEC_ERROR_STATUS, HUC_STATUS bit 15, HUC_STATUS2 bit 6, all-ones
      Dead); the internal buffer sizes of AVC (3), HEVC (4.1, every buffer), VP9 (5.1) and AV1 (6.1, every class). IntelXeHpgVideoTest
      (every dword of an AVC frame on DG2, a short-format HEVC frame with S2L and the aux table on Meteor Lake and an AV1 frame by hand;
      every argument and order rule; a writer one dword short at every step; the status slot of every codec with every single-bit flip;
      the sizes by hand from the formulas).
- [ ] K1b The rest of 13.1: the picture, slice and tile encoders of each decode codec (sections 3 to 7: MFX_*, HCP_*, AVP_* state
      from the codec's parameters, phantom slices, second-level slice batches), encode with VDENC (section 8, HuC BRC), VEBOX and SFC
      (section 9, `XeHPG.CommandsVebox.md`), and the `IVideoCodecDevice` / `IVideoDecoder` / `IVideoEncoder` interface of contract 4.5
      over XeHpgScheduler, with the HuC firmware of G4b for S2L and BRC.
- [x] K2a The parts of 13.2 that need no running GSC (`IntelXeHpgPxp.hpp/.cpp`, added by the independent review after the fifth
      round's pass 6): KCR_INIT's masked "allow display writes" value for init and teardown, the KCR_SIP session bit, the KCR event
      decoding (bits 1 to 3, unknown bits reported), CRYPTO_RSVD_INTR_ENABLE / _MASK with the events in bits 31:16 and the lower half
      kept; the session-selection commands of steps 1 to 6 and the termination of step 7 (CRYPTO_KEY_EXCHANGE, MFX_WAIT), and a
      termination batch over several sessions with MI_BATCH_BUFFER_END (Meteor Lake / Arrow Lake only, sessions below 32, no session
      twice, all or nothing); the GSC PXP messages of API 4.3 (INIT_SESSION with arbitrary-session mode, INVALIDATE_STREAM_KEY) and the
      reply parser (header length, 64 KiB limit, API version unless the reply is the API version error, command, length field equal to
      the bytes received) with the status codes of 13.2. IntelXeHpgPxpTest (every dword and byte by hand, every refusal, a writer short
      at every length, every truncation and every bit flip of a reply).
- [ ] K2b PXP sessions on Meteor Lake (13.2): the prerequisites (GSC proxy, HuC authenticated through the GSC), INIT_SESSION through
      GSC_HECI_CMD_PKT and the KCR_SIP poll, termination on the interrupt, at suspend and on request (the K2a batch on a VCS, KCR_SIP
      inactive, KCR_GLOBAL_TERMINATE, INVALIDATE_STREAM_KEY), the key instance that refuses buffers and queues of an older key, and the
      PXP answers of the xe / i915 interfaces. Needs the running GSC of G4b.
- [x] K3a OA streams (13.3) (`IntelXeHpgOa.hpp/.cpp`): the six report formats with unit, counter select, size and header width; the
      OAG unit and the three OAM units of the Meteor Lake / Arrow Lake media GT (SAG 0x13000, SCMI 0 0x14000, SCMI 1 0x14800 through the
      media uncore); the probe quiesce (OACONTROL 0, MMIO trigger disabled); `XeHpgOaStream::open` with steps 2 to 9 in order
      (Wa_1508761755 on 12.55 multicast and masked, OA_DEBUG with clock ratio, context-switch reports, size select and MMIO trigger,
      OAGLBCTXCTRL with the timer exponent, SQCNT1 bits 30 / 29, the per-context OAR / OAC registers by MI_LOAD_REGISTER_IMM in the target
      context with the CCS select written first, the metric set in LRI batches and the 500 us, status / head / buffer / tail in that
      order with the size code and select, the buffer zeroed, OACONTROL by read-modify-write); `read` (OASTATUS bits 6, 2, 1, 0 cleared
      and reported instead of data, the tail cut to whole reports and walked back over unlanded headers, whole reports copied across
      the buffer end, headers or whole reports zeroed, the head written; a tail outside the buffer is Dead), `available`, `trigger`,
      `close` (OACONTROL's used bits cleared and the enable bit waited 50 ms, OA_TLB_INV_CR on 12.55 / 12.70, the debug, timer,
      context, NOA and SQCNT1 settings and the DOP bits undone; every step runs, the first failure returned). A failure in open undoes
      what it did. IntelXeHpgOaTest (register order, wrap with a 192-byte format, a unit that does not stop, failures at every stage,
      four reader threads).
- [x] K3b1 The xe observation interface without a running stream (`IntelXeHpgOaUapi.hpp/.cpp`): `xe_oa_units` (OAG id 0 on GT 0 with
      the render and compute engines by logical instance; on Meteor Lake / Arrow Lake OAM id 1 on GT 1 with the video and video
      enhancement engines; capabilities BASE, SYNCS, OA_BUFFER_SIZE, WAIT_NUM_REPORTS, OAM, OA_UNIT_GT_ID; each GT's OA timestamp
      frequency), the format values (type | counter select << 8) and the MPEC formats only on Meteor Lake, the formats each unit type
      takes; `XeHpgOaConfigs` (ADD_CONFIG: perfmon while observation_paranoid is on, the UUID in 8-4-4-4-12 form and only once
      (EADDRINUSE), every (address, value) pair checked against the registers a metric set may write, lowest free id from 1;
      REMOVE_CONFIG; a stream keeps the set it holds); `parse_xe_oa_open` (the extension chain of at most 16 links, every property's
      limits, the default unit, queues only on OAG and not parallel, the privilege rule, no-preempt only with a queue, the engine on
      the unit, the format the unit takes, a period only with sampling, the buffer size and the report count against it, syncs with
      their array, the metric set) and `parse_xe_oa_config_change` (only the set and the syncs). IntelXeHpgOaUapiTest (every refusal,
      reads that fail at every place including a register list that runs off mapped memory part-way, both platforms, four threads
      adding and removing sets).
- [ ] K3b2 The running stream behind the interface: the OA buffer allocated and pinned in the GGTT, the batch runner
      (`IXeHpgOaBatchRunner`) on the request's engine through `XeHpgScheduler`, the stream fd (read, poll, ENABLE / DISABLE / CONFIG /
      STATUS / INFO, the syncs signalled after a configuration), one stream per unit (EBUSY), i915 perf open / add config over the same
      layer, and `xe_oa_units` wired into `make_xe_facts` (left out until streams open, so the query does not report OA that cannot
      run). Needs integration request 27 (the OBSERVATION ioctl reaching this unit).
- [ ] K4 SR-IOV on ATS-M (13.4). Implementable without the GuC and not written yet: the VF detection (`VF_CAP_REG` bit 0), the GGTT
      entries with the owning VF in bits 11:2, the two-level LMTT (64-entry root directory, page tables of one entry per 2 MiB, the
      35-bit and 37-bit pointer fields) built in 64 KiB-aligned local memory and enabled through `LMEM_CFG`. Needs the GuC of G4b:
      the VF provisioning KLVs and the relay, and with them any VF that runs.

### L. Interrupts (14)

- [x] L1 Enabling (14.1) and the handler (14.2) for both GTs (`IntelXeHpgInterrupts` over `IntelMemInterrupts`): tile master off first
      and on last, enables 0 / masks all-ones, PCU and GU_MISC blocks masked and cleared twice, GFX_MSTR_IRQ written back last; engine
      enables and masks (GuC events 0, execlists 0/3/8/11), the shared GuC enable and the split GuC mask (primary 31:16, media 15:0,
      read-modify-write), GU_MISC GSE for the opregion; the top half (tile bits, GFX_MSTR_IRQ read and written back, all-ones = not
      reachable, master left off) and the thread half (both banks with the selector / identity handshake under one lock, the 100 us
      identity poll, GU_MISC IIR, the display handler without the lock, master on last). The MSI / MSI-X vector is the PCI layer's
      (`allocate_message_line()`, wired at registration, N1).
- [x] L2 Hardware error reporting of DG2 / ATS-M (14.3): bits 26 to 28, DEV_ERR_STAT of each severity read and written back, blank
      registers, the CSC firmware failure (FirmwareFailed, the master left off, enable() refused afterwards), errors latched before load
      collected by reset(); counts per severity; nothing read on the integrated parts.

### M. Power, clocks, reset (15)

- [x] M1 RC6 (15.1): host control (RC_IDLE_HYSTERSIS 0x3b9aca, then RC_CONTROL bits 31 | 28 | 18, forcewake held) and disable
      (RC_CONTROL and RC_STATE 0), the GuC hand-over ("setup PC GuC-RC", 0x3004, firmware or host control) without touching the RC
      registers, the "in RC6 now" state (MTL_MIRROR_TARGET_WP1 12:9 per GT, GT_CORE_STATUS 2:0 on DG2), the residency counters of both GTs
      through `IntelMemRc6` (media C6 at its plain offset, wraps accumulated).
- [x] M2 Frequency readouts and SLPC (15.2): RP0 / RP1 / RPn / RPe / RPa of DG2 (50 MHz) and both Meteor Lake GTs (50/3 MHz, the
      0x138xxx registers at plain offsets), the current frequency; `XeHpgSlpc`: the shared data zeroed with its size, RESET with the GGTT
      address, RUNNING waited 5 ms then 1 s more (Timeout, or Invalid for the error state), bounds within RPn..RP0 with parameter 28
      before parameter 6, strategies and power profile, then GuC RC; later bounds and profile only while running; soft limits from the
      task-state query.
- [x] M3 Power gating (15.3): POWERGATE_ENABLE per GT (render where the render / compute engines are, media plus HCP / MFX of each
      video engine where they are), the hysteresis 25 first when the GuC does not manage power, disable, the domain status, the media slice
      of each video engine.
- [x] M4 Engine and GT reset (15.4) through `IntelMemReset` (`XeHpgGtReset`): the GDRST bits of 15.4 checked against it, the engine
      reset in its order with the catastrophic-error path and each timeout, the engines a render-domain reset takes with it, the full
      reset with Wa_22011100796 on DG2 and ATS-M, the xe (5 ms) and i915 (2 ms twice below 12.70) waits, the Meteor Lake GTs each through
      its own GDRST and the media GT's GSC handshake (or the GSC-idle form). The per-GT re-initialization after a full reset is the
      bring-up of N1.
- [x] M5 Thermal and energy (15.6) on DG2 / ATS-M (`XeHpgHwmon`): power / energy / time units, the package power SKU, the energy counter
      accumulated over wraps (thread-safe), package and local-memory temperature, GT voltage, power limit 1 with its time window, written
      with a read-modify-write of bits 15:0; Unsupported on Meteor Lake / Arrow Lake.
- [x] M6 Suspend and resume (15.7) in `IntelXeHpgDevice::suspend()` / `resume()`: wells held, RC6 and power gating off, interrupts
      off, wells released and every forcewake request withdrawn; on resume the boot firmware wait and the device workaround again (no
      FLR), the scratch page cleared again, the GGTT rewritten from its shadow and invalidated, the per-GT initialization (forcewake,
      steering, PAT, workarounds, MOCS, engine defaults and status pages, CCS mode), interrupts, power; a failed resume leaves the
      device stopped and quiet. IntelXeHpgDeviceTest clears the registers and the GGTT between the two (D3cold) and checks each value
      is back; IntelXeHpgRegistrationTest goes through `DriverHost::suspend_all` / `resume_all`.

### N. Registration and user interface (17)

- [x] N1 Driver registration and the bring-up of 7.1 (`IntelXeHpgRegistration.cpp`, `IntelXeHpgInstance.hpp/.cpp`,
      `IntelXeHpgDevice.hpp/.cpp`): `register_intel_xehpg` (manifest `register:` line) with one PCI match per row of 1.2 built from
      `kDevices` at compile time (vendor 0x8086, display class), a factory that refuses a context without allocator, time, PCI or a
      register source; the instance (status text naming the failed step, `probe()` with the part name, memory and temperature,
      suspend / resume / stop). `IntelXeHpgDevice::start()` runs 7.1 in order: PCI function (D0, decode, bus master), the BAR 0
      register and GGTT windows, identification (GMD_ID on Meteor Lake), FLR and boot firmware on DG2 / ATS-M, the device
      workaround, the tile count, per GT forcewake (fuses read with a provisional domain set first), steering, then the memory probe
      (after steering: the flat-CCS base is an MCR register), PAT, the GGTT with a cleared scratch page (64 KiB local memory through
      BAR 2 on DG2, a system page on Meteor Lake), the engine list with the CCS mode, the GT workarounds, MOCS, engine defaults,
      status pages and engine workarounds, the CCS mode, interrupts (MSI through `allocate_message_line` when the function has the
      capability and a destination is known, else polling) and power (power gating, host RC6), wells released. Every failure
      leaves bus mastering, the tile master, MSI, RC6, power gating and every forcewake request off and gives every allocation back
      (checked for every step and for allocation failure at every index). `stop()` is the unload of 15.4 (driver FLR on DG2 /
      ATS-M); `reset_gt()` / `reset_engine()` redo the per-GT / per-engine initialization after a reset (the "after a full reset"
      gap). Not in this item: the default context of step 18 (item N1b below), GuC / HuC (G4), the display (J1).
- [x] N1b 7.1 step 18 (10.2, 10.3): `IntelXeHpgDevice::record_default_contexts()` runs after the interrupts (step 17) and before power
      (step 19), as `DeviceStep::DefaultContext`. For each GT and each engine class it has (the GSC engine excepted: it runs only the
      GSC firmware's commands, 13), on the class's first engine: one block of system memory bound into the GGTT and flushed (an empty
      PML4: the recording runs only GGTT commands; the recording context's image of the layout's size, its ring, the batch; the idle
      context's image and ring); `XeHpgDefaultContextRecorder::prepare` (restore inhibit, the batch of steps 2 and 3, the ring with the
      privileged MI_BATCH_BUFFER_START); the idle context of 10.3 (two MI_NOOPs, software context ID 0, `idle_context_descriptor`);
      `IntelMemExeclistEngine` on the engine's status page with its CSB reset; `run_default_context_recording`: the recording context
      submitted (a fresh software ID) and waited for until it switched out complete and the engine is idle, then the idle context the
      same way, one context at a time, each within `kRecordingTimeoutUs` (1 s); the template captured into the GT's per-class slot
      (`default_context()`), the GGTT range given back and flushed, the memory freed. A switch that never comes is Timeout, a context
      that leaves without completing is Invalid (nothing captured), and either fails start() at that step with everything undone. The
      templates survive GT resets and suspend / resume (copies in system memory) and are not recorded again; `uapi_inputs` reports the
      recording, so i915 GETPARAM HAS_CONTEXT_ISOLATION answers 0x1F. IntelXeHpgDeviceTest checks on DG2-G10 and Meteor Lake (both GTs)
      that each class is recorded once on its first engine (two loads: the recording descriptor with a software ID of 1 to 65534, then
      ID 0, both valid and privileged, different images), that the batch loaded every masked or full-value register of the class's
      context list with its value, and that the template equals the register state the model saved; a silent RCS0, a preempted CCS0 and
      a silent media VECS0 fail at the step with nothing left on; allocation failure at every index includes the step's allocations.
      Model assumption (`FakeIntelXeHpgExeclist.hpp`): the model runs MI_LOAD_REGISTER_IMM only and keeps the loaded registers at
      dword 0x300 of the register state, standing in for the engine state the hardware saves in a layout the document does not give.
- [x] N2a Information user space needs (17.1) (`IntelXeHpgUapi.hpp/.cpp`, `IntelXeHpgDevice::uapi_inputs`): the facts the wave 1 xe
      DEVICE_QUERY (`intel_mem::XeDeviceFacts`) and i915 GETPARAM / QUERY (`intel_mem::I915DeviceFacts`) answer from, filled from the
      running device: PCI device ID and revision; GT 0 main and GT 1 media with the GMD_ID versions and stepping on Meteor Lake /
      Arrow Lake (0 on DG2 / ATS-M) and the timestamp clock of 7.4; the engines of both GTs in class order (render, copy, video,
      video enhancement, compute) with per-class, per-GT xe instances, i915 uabi instances across GTs, the engine register bases, the
      i915 HEVC / SFC capabilities of 13 (HEVC on every VCS, SFC on even VCS and every VECS), the GSC engine left out; system memory
      (instance 0, 4 KiB) and the usable local memory below the flat-CCS store (xe instance 1 with 64 KiB pages, its CPU-visible
      part; i915 class 1 with unallocated sizes from the allocator); 64 KiB alignment and the VRAM flag on DG2 / ATS-M, 48 VA bits;
      xe topology masks (geometry DSS, compute DSS, L3 banks, EUs per DSS) and the i915 topology (one slice of 32 subslices of 16 EUs,
      geometry subslices); the OA clock of 13 (Wa_14015568240 / Wa_18013179988: the crystal), checked against the wave 1
      `oa_timestamp_frequency` for every crystal and shift. What is not running is reported absent: no hwconfig (E2), no GuC
      submission or versions and HuC ENODEV (G4), PXP ENODEV (K2), no OA units (K3b2), no EU stall; context isolation is reported
      once the default contexts are recorded (N1b). IntelXeHpgUapiTest brings up DG2-G10 and Meteor Lake on the board model and reads every
      answer back through `xe_device_query`, `i915_getparam_value` and `i915_query`; every refused input (no identity, missing or
      half GTs, a media GT on DG2, local memory on Meteor Lake or none on DG2, a clock not read, a GT of the wrong kind) leaves empty
      facts.
- [x] N2b Objects and operations (17.2) and the kernel guarantees (17.3): the family's `intel_mem::IIntelMemXeBackend` and its i915
      counterpart. Split in the fifth round:
  - [x] N2b1 Exec queues and submission on the direct execlist ports (`IntelXeHpgScheduler.hpp/.cpp`, 10.1 to 10.4, 15.4): contexts
        made from the recorded default image with their ring, indirect-context batch and (copy engine) per-context batch, bound into
        the GGTT; jobs written into the ring once their waits signal (10.4, sequence number in the PPHWSP), a standalone fence per job;
        three priority levels, lite restore, a software timeslice; a job past its timeout resets the engine through the device (GT
        reset as fallback), bans the guilty context and replays the innocent ones; destroying a context on the hardware preempts it
        with the idle context of 10.3. IntelXeHpgSchedulerTest runs real batches on every engine class of DG2 and on both GTs of
        Meteor Lake on the command streamer model `tests/FakeIntelXeHpgGpu.hpp` (driven from the execlist model), checks ordering,
        waits, priorities, a 600-job ring wrap, user fences, a hang with ban and an innocent context, allocation failure at every
        index, and four submitting threads with the worker thread.
  - [x] N2b2 Buffer storage and the 17.3 guarantees (`IntelXeHpgObjects.hpp/.cpp`, 9.1, 9.7): system objects zeroed by the CPU and
        written back; local objects (64 KiB pages, CPU-visible on request) cleared by the migrate context on BCS0 (XY_FAST_COLOR_BLT
        of the main surface, the flat CCS cleared from zeroed CCS bytes in 8 MiB requests) before anyone sees them; eviction to system
        memory with XY_FAST_COPY_BLT and the CCS saved, restore into new pages with the CCS restored; deferred backing; purgeable
        advice and purging. IntelXeHpgObjectsTest checks on the model, whose local memory starts with stale bytes and stale CCS, that
        new and reused pages read zero in both, that an evicted and restored object keeps its bytes and its CCS, the placements and
        their refusals, Meteor Lake without local memory, allocation failure at every index, and four threads.
  - [x] N2b3 Address spaces and binds for user space (`IntelXeHpgVm.hpp/.cpp`, 9.4, 9.5, 9.8, 17.2): one `IntelMemPpgtt` per VM with
        `ppgtt_options` (four levels, scratch page: Wa_22014953428), fault-mode VMs refused (Unsupported); binds of the wave 1
        `XeBindStep` list: map an object (local memory with 64 KiB PS64 pages and the device-memory bit, system memory with 4 KiB pages,
        the PAT index checked against 9.5's four / five entries, the 64 KiB rule of 9.1 for any object that may live in local memory,
        deferred storage taken at the first bind, purged objects refused), map userptr (pinned at bind time through `IXeHpgUserPages`
        so that an unmapped range fails the call with Fault, mapped page by page in contiguous runs), null mappings (bit 9), unmap of
        any range (only the cut entries leave the table; the pieces keep their offsets), map over a mapped range replaces it,
        prefetch (eviction to system memory or restore to local memory through `XeHpgObjects` after every mapping of the object in
        every VM went to the scratch page and the TLBs were invalidated; this VM's mappings mapped again, the others by
        `revalidate`; userptr ranges re-pinned when changed); each bind after its waits, in order within its bind queue (other queues
        go ahead), applied at once when nothing waits, else by `process()` or the worker; a step that fails puts the VM back as it was
        (only the differing mappings touched, no allocation) and fails the fence; after a bind that removed or changed present
        entries, the 9.8 registers of every engine of both GTs (IntelMemTlb: every domain held, multicast and masked forms, 4 ms)
        before the fence signals and before pins go back; a failed invalidation holds the pins, objects and page tables until one
        succeeds (`object_busy`, `held_pins`); `repin_userptrs` (EXEC step 4: changed ranges pinned and mapped again, an unmapped one
        left on the scratch page with Fault); `unbind_object_pages` / `revalidate` for eviction by the caller; `destroy_vm` fails
        waiting binds and invalidates before the pins go. IntelXeHpgVmTest (DG2 and Meteor Lake on the board and command streamer
        models: GPU writes through local, system, userptr and null mappings and into the scratch page of a hole, the TLB register
        writes, every refusal, waits and queues, the worker, remap and munmap of user pages, an invalidation that never completes,
        prefetch both ways with the other VM revalidated, allocation failure at every index of a bind with the VM unchanged, four
        threads; also run under TSan by hand).
  - [x] N2b4 The `IIntelMemXeBackend` over N2b1 to N2b3 (`IntelXeHpgXeBackend.hpp/.cpp`, `xe_device_config`, 17.2, 17.3, 10.5):
        GEM_CREATE's placement mask to XeHpgObjects (local first, NEEDS_VISIBLE_VRAM, DEFER_BACKING; PXP ENODEV: no session, K2);
        when local memory is full for a local-only object, purgeable objects purged (mappings to the scratch page first) and movable
        objects that no VM maps evicted with their CCS, oldest first, else ENOSPC; objects freed only once `object_busy` clears
        (a doomed list that `process()` empties; its room reserved so destroy cannot fail); VMs (fault mode EINVAL) with the reserved
        page of 10.5 at 2^48 - 4 KiB on 12.55 to 12.71 (the copy engine's restore blit target, as i915 reserves one per address
        space: maps / prefetches over it EINVAL, unmaps clipped, MADVISE leaves it); binds per bind queue (queue / VM checked);
        the bind's user fence written by `process()` into the binding process's memory through `IXeHpgProcessMemory` (integration
        request 22), then `IntelMemXeUserFenceEvents::notify()`; `user_fence_after` the same way; exec queues as scheduler contexts on
        the least-loaded engine of the logical mask (logical instances as 17.1 numbers them), priority, timeslice, no job timeout for
        long-running VMs, the hang-replay state read from the caller's memory over the default image after the status page
        (`XeHpgContextDesc::replay`, `hang_replay_bytes`: 13 pages render / compute, 1 otherwise, the reference's sizes for
        graphics below 20); width above 1 EOPNOTSUPP, groups and PXP ENODEV, the state-cache fix EOPNOTSUPP (all need the GuC or
        another generation); EXEC with `revalidate` (MADVISE's zapped mappings and moved objects mapped again), the ring's TLB
        invalidation when the VM changed since the queue's last job, the GPU-written user fence and its notify; queue status with
        banned / reset for the guilty queue and the GPU-hang ban reason; ECANCELED for a banned queue; MADVISE through the new
        `XeHpgVms::invalidate_range`. No engine-group mode switch is needed: no VM takes page faults on this family.
        IntelXeHpgXeBackendTest drives the wave 1 `IntelMemXeFile` ioctls over the board and command streamer models (DG2 and
        Meteor Lake media GT: batches through the PPGTT, both kinds of user fences read back by WAIT_USER_FENCE, a lost process, no
        process interface, the reserved page, every create_queue refusal, virtual-engine placement, a hang with ban / EIO /
        ECANCELED, a long-running queue past three timeouts, hang replay with EFAULT / ENOMEM / EOPNOTSUPP, MADVISE then exec,
        eviction and purging in a 16 MiB local memory, a mapped object freed after its unmap, allocation failure at every index,
        four threads with the three workers).
  - [x] N2b5 The i915 counterpart (`IntelXeHpgI915Backend.hpp/.cpp`, `i915_gem_config`, `i915_pat_index`, 17.2, 17.3, 10.5, 15.4):
        `XeHpgI915Device` implements `IIntelMemI915GemBackend`, `IIntelMemI915BindBackend` and `IIntelMemI915VmBackend` and owns the
        wave 1 `IntelMemI915Gem`, `IntelMemI915Bindings` and `IntelMemSyncObjects` with the facts of `make_i915_facts`;
        `XeHpgI915File` is one open file (contexts, objects, syncobjs, EXECBUFFER2) and the `IIntelMemI915Submission` of its
        execbuffers. Objects: GEM_CREATE / CREATE_EXT placements to XeHpgObjects with deferred backing (pages at first use, local
        first, CPU-visible unless the placement allows only local memory), ENOSPC for a full local memory made room in by evicting the
        oldest movable object that no address space binds, put_pages with DONTNEED purging, userptr objects pinned through
        `IXeHpgUserPages` (PROBE pins and unpins; read-only ENODEV: the PPGTT cannot map read-only, integration request 20), the
        relocation / parser copies of system and userptr objects through the CPU; GEM_MMAP, set_tiling, set_caching, fences and the
        GTT aperture refused as i915 refuses them from 12.55 (EOPNOTSUPP / ENODEV), the whole GGTT reported as the kernel's. VMs:
        `create_vm` per context or VM_CREATE with the reserved page of 10.5 at 2^48 - 4 KiB on 12.55 to 12.71 (the VM's total ends
        below it); binds of soft-pinned and placed objects as XeHpgVms map steps with the PAT index of the object's cache level (9.5:
        DG2 none 3, LLC 0, WT 2; Meteor Lake none 2, LLC 3, WT 1), unbinds clipped to the space. Submission: one hardware context per
        i915 context and engine in that context's VM, a virtual engine placed on its least-loaded sibling at its first request, the
        execbuffer's MI_BATCH_BUFFER_START as the job's payload between the scheduler's flushes and breadcrumbs, the ring's TLB
        invalidation when the VM changed since the hardware context's last job, waits merged and the scheduler's job slot reserved in
        `emit` so that `queue` cannot fail; priorities to three levels; hangs: the guilty request's fence fails, the context is banned
        at once when not recoverable, never when not bannable, otherwise at a second guilty hang within `kI915FastHangUs` (EIO from
        then on), GET_RESET_STATS counts guilty and innocent hangs and the device's resets (the latter for CAP_SYS_ADMIN only); a
        closed non-persistent context's requests cancelled; hardware contexts collected once nobody holds their i915 context (and
        those of an execbuffer that failed before queuing). IntelXeHpgI915BackendTest drives the wave 1 ioctls over the board and
        command streamer models: DG2 batches through the PPGTT writing local memory, the PAT index and page size of each mapping,
        the reserved page, the copy, video (both, by BSD ring), enhance and compute engines, an engine map with a load-balanced
        virtual engine, the three ban policies with GET_RESET_STATS, non-persistent and persistent contexts with a file closed under
        running work, userptr writes and refusals, MADVISE with the shrinker, eviction in a 16 MiB local memory, Meteor Lake's media
        GT, every refusal of the backends, the scheduler's job reservation, allocation failure at every index, four threads with the
        three workers.

## Parts

| Section of the document | File | Host test | State |
|---|---|---|---|
| `XeHPG.Registers.md` | `generate_registers.py`, `IntelXeHpgRegisters.hpp` (generated) | IntelXeHpgPlatformTest (table checks) | generated |
| 1.2 to 1.4, 7.1 step 1, 8.1 names | `IntelXeHpgPlatform.hpp/.cpp`, `IntelXeHpgStatus.hpp` | IntelXeHpgPlatformTest | complete |
| 6.3, 7.4, 7.5 | `IntelXeHpgTopology.hpp/.cpp` | IntelXeHpgTopologyTest | complete against the device model |
| 7.1 steps 3 to 5, 15.4 FLR, 15.5, Wa_22010954014 | `IntelXeHpgGu.hpp/.cpp` | IntelXeHpgGuTest | complete against the device model |
| 9.1, 9.2 | `IntelXeHpgMemory.hpp/.cpp` | IntelXeHpgMemoryTest | complete against the device model |
| 9.6 | `IntelXeHpgMocs.hpp/.cpp` | IntelXeHpgMocsTest | complete against the device model |
| `XeHPG.Workarounds.md` sections 1 to 4 | `generate_workarounds.py`, `IntelXeHpgWorkaroundTypes.hpp`, `IntelXeHpgWorkaroundTables.hpp` (generated) | IntelXeHpgWorkaroundsTest (table checks) | generated |
| 7.2, 7.3, 16 | `IntelXeHpgWorkarounds.hpp/.cpp` | IntelXeHpgWorkaroundsTest | complete against the device model |
| 5.2, 6.2, 7.6, 7.7, 10.6 | `IntelXeHpgEngines.hpp/.cpp` | IntelXeHpgEnginesTest | complete against the device model |
| 4.1, 4.3, 4.4 | `IntelXeHpgPci.hpp/.cpp` | IntelXeHpgPciTest (with `tests/FakeIntelXeHpgPci.hpp`) | complete against the configuration-space model |
| 9.1 allocation policy | `IntelXeHpgLocalMemory.hpp/.cpp` | IntelXeHpgLocalMemoryTest (threads; also run under TSan) | complete |
| 9.3, 9.4, 9.5, 9.8 | `IntelXeHpgGtt.hpp/.cpp` | IntelXeHpgGttTest | complete against the device model |
| 9.7 | `IntelXeHpgBlit.hpp/.cpp` | IntelXeHpgBlitTest | complete (dwords worked out by hand from the field tables) |
| 9.9 | `IntelXeHpgAuxTable.hpp/.cpp` | IntelXeHpgAuxTableTest (an independent table walker) | complete |
| 14.1 to 14.3 | `IntelXeHpgInterrupts.hpp/.cpp` | IntelXeHpgInterruptsTest (with `tests/FakeIntelXeHpgIrq.hpp`; threads; also run under TSan) | complete against the interrupt model |
| 15.1 to 15.3, 15.5, 15.6 | `IntelXeHpgPower.hpp/.cpp` | IntelXeHpgPowerTest (a GuC double running the SLPC shared data; threads; also run under TSan) | complete against the device model |
| 15.4 | `IntelXeHpgReset.hpp/.cpp` | IntelXeHpgResetTest (with `tests/FakeIntelXeHpgReset.hpp`) | complete against the reset model |
| `XeHPG.Commands.md`, `XeHPG.Commands3D.md`, `XeHPG.Structures.md` (structures), `XeHPG.Workarounds.md` section 3 | `generate_commands.py`, `IntelXeHpgCommandTables.hpp` (generated), `IntelXeHpgCommandBuilder.hpp` | IntelXeHpgSubmissionTest (headers and fields by hand) | generated |
| 10.1, 10.3, 10.4, 10.5 | `IntelXeHpgSubmission.hpp/.cpp` | IntelXeHpgSubmissionTest (exact dwords of every job and batch; four threads for the software IDs) | complete against the device model |
| 10.2 | `IntelXeHpgDefaultContext.hpp/.cpp` | IntelXeHpgDefaultContextTest; the run on the port in IntelXeHpgDeviceTest | complete against the board model |
| `XeHPG.Structures.md` registers | `generate_commands.py` (`rg::` in `IntelXeHpgCommandTables.hpp`) | IntelXeHpgRenderStateTest (register values by hand) | generated |
| 11.2, 11.3, 11.4, 3DSTATE_BTD of 11.5 | `IntelXeHpgRenderState.hpp/.cpp` | IntelXeHpgRenderStateTest (exact dwords by hand; every batch cut at every length) | complete |
| 11.5 | `IntelXeHpgRayTracing.hpp/.cpp` | IntelXeHpgRayTracingTest (by hand and random internal nodes) | complete |
| 11.7, Workarounds.md section 4 rows of the 3D pipeline | `IntelXeHpgPipeline3d.hpp/.cpp` | IntelXeHpgPipeline3dTest (exact dwords by hand; every refusal and short writer) | complete (I5a); IGraphicsDevice (I5b) open |
| 11.6 | `generate_surfaces.py`, `IntelXeHpgSurfaceTables.hpp` (generated), `IntelXeHpgSurface.hpp/.cpp` | IntelXeHpgSurfaceTest (swizzles against the document's bit strings over every coordinate) | complete |
| 6.3 cross-check | `IntelXeHpgTopology.hpp/.cpp` (`check_steering`, `read_mcr`) | IntelXeHpgTopologyTest | complete against the device model |
| 8.2, 8.3, 8.4 | `IntelXeHpgFirmware.hpp/.cpp` (over the GuCHuC unit) | IntelXeHpgFirmwareTest | complete (E2a, G3, G4a); fetch at bring-up and loading (E2b, G4b) open |
| `XeHPG.CommandsVideo.md` | `generate_commands.py`, `IntelXeHpgVideoCommandTables.hpp` (generated) | IntelXeHpgVideoTest (headers by hand) | generated |
| `XeHPG.VideoProgramming.md` 1, 4.1, 5.1, 6.1 tables | `generate_video.py`, `IntelXeHpgVideoTables.hpp` (generated) | IntelXeHpgVideoTest (table checks) | generated |
| 13.1, `XeHPG.VideoProgramming.md` 1 to 7 (K1a) | `IntelXeHpgVideo.hpp/.cpp` | IntelXeHpgVideoTest (exact dwords by hand, every refusal and short writer, bit flips of the status slot) | K1a complete; K1b open |
| 13.2 (K2a) | `IntelXeHpgPxp.hpp/.cpp` | IntelXeHpgPxpTest (dwords and bytes by hand, truncation and bit flips of a reply) | K2a complete; sessions (K2b) open |
| 13.3 | `IntelXeHpgOa.hpp/.cpp` | IntelXeHpgOaTest (OA unit model, a batch runner double that runs the LRIs; four reader threads) | complete against the device model; user-space side K3b open |
| 13.3, 17.2 | `IntelXeHpgOaUapi.hpp/.cpp` | IntelXeHpgOaUapiTest (fake user memory, both platforms, four threads) | K3b1 complete; the stream behind it (K3b2) open |
| 17.1 | `IntelXeHpgUapi.hpp/.cpp`, `IntelXeHpgDevice::uapi_inputs` | IntelXeHpgUapiTest (through the wave 1 xe / i915 query handlers) | complete against the board model |
| 4.2, 7.1, 15.4 unload, 15.7, the per-GT initialization after a reset | `IntelXeHpgDevice.hpp/.cpp` | IntelXeHpgDeviceTest (with `tests/FakeIntelXeHpgBoard.hpp`; the thread half in its own thread; also run under TSan) | complete against the board model |
| Registration, instance, probe | `IntelXeHpgRegistration.cpp`, `IntelXeHpgInstance.hpp/.cpp` | IntelXeHpgRegistrationTest (`DriverHost` bind, suspend_all, resume_all, stop_all) | complete against the board model |
| Whole card for the device tests (configuration space with an optional MSI capability, BAR 0, GGTT, BAR 2 pages, interrupt lines, DMA arena) | `tests/FakeIntelXeHpgBoard.hpp` | (used by the two tests above) | assumptions listed in its header |
| Execlist port and CSB of every engine (10.3, 12.50 CSB format; runs LRI batches, saves the image) | `tests/FakeIntelXeHpgExeclist.hpp` | (used by the board) | assumptions listed in its header |
| 10.1 to 10.4, 15.4 job timeout (N2b1) | `IntelXeHpgScheduler.hpp/.cpp` | IntelXeHpgSchedulerTest (command streamer model; four submitting threads and the worker) | complete against the board model |
| 9.1, 9.7, 17.3 storage (N2b2) | `IntelXeHpgObjects.hpp/.cpp` | IntelXeHpgObjectsTest (local memory and CCS of the model start stale; four threads) | complete against the board model |
| 9.4, 9.5, 9.8, 17.2 address spaces and binds (N2b3) | `IntelXeHpgVm.hpp/.cpp` | IntelXeHpgVmTest (fake user pages; four threads and the worker; also run under TSan) | complete against the board model |
| 17.2, 17.3, 15.4 i915 backends (N2b5) | `IntelXeHpgI915Backend.hpp/.cpp` | IntelXeHpgI915BackendTest (through the wave 1 i915 ioctls; four threads and the workers) | complete against the board model |
| 17.2, 17.3 xe backend (N2b4) | `IntelXeHpgXeBackend.hpp/.cpp` | IntelXeHpgXeBackendTest (through the wave 1 xe ioctls; four threads and the workers) | complete against the board model |
| Command streamer of every engine (ring and batches in the GGTT / PPGTT, MI and blitter commands, local memory and flat CCS store) | `tests/FakeIntelXeHpgGpu.hpp` | (used by the board through `execute_commands()`) | assumptions listed in its header |
| BAR 0 device model (forcewake wells of both GTs, pcode mailbox, FLR, steering semaphore, fuses, memory registers) | `tests/FakeIntelXeHpgGt.hpp` | (used by the tests above) | assumptions listed in its header |

## Never run on hardware

Nothing in this unit has run on a DG2, ATS-M, Meteor Lake or Arrow Lake GPU. QEMU has no Intel GPU model; the device model in the tests
is written from the document. The unit registers itself (`register:` in its manifest) and is reached by a kernel image once the
manifest is integrated; no machine at hand has one of these GPUs.

## Open gaps

| Gap | Cause |
|---|---|
| xe backend (N2b4): local memory is made room in only by purging and by evicting objects that no VM maps; a mapped object is not evicted under pressure, and an evicted object goes back to local memory only by a prefetch bind | eviction of a mapped object must wait for the jobs that use it; their fences are the DRM layer's (`IntelMemXeObject::fences`), which the backend interface does not hand over |
| xe backend (N2b4): the top 4 KiB of every VM is the kernel's on 12.55 to 12.71 (EINVAL for binds there) although the xe query reports 48 VA bits | 10.5 needs a reserved page in the context's address space for the copy engine's restore blit; the xe interface has no way to report a smaller VM |
| xe backend (N2b4): a sync-only user fence whose process memory cannot be reached is dropped (counted) | `IIntelMemXeBackend::user_fence_after` returns nothing (and integration request 22) |
| xe backend (N2b4): no fault reports reach the VM fault logs | page-fault reports come from the GuC (G4b) |
| i915 backends (N2b5): a context that is bannable is banned at its second guilty hang within 120 s (`kI915FastHangUs`) | the document gives no ban policy; the period is the reference driver's (i915 `CONTEXT_FAST_HANG_JIFFIES`), to be checked against the hardware documentation. The client-level ban score of i915 (a file banned after repeated hangs) is not kept: `IntelMemI915File::set_banned` is never called |
| i915 backends (N2b5): an I915_EXEC_FENCE_SUBMIT dependency waits for the other request to finish, not to start | the direct execlist ports (10.3) give no event when a request starts on another engine; waiting longer is never wrong, only slower. Batches of a parallel (bonded) submission run on their engines without a start-together guarantee for the same reason (without the GuC, IntelMemI915File already allows only one sibling per slot) |
| i915 backends (N2b5): the kernel's copies (relocations, the command parser) of an object in local memory are ENODEV | on 12.55 and later relocations are refused and the parser is not used, so wave 1 never asks for them on this family; BAR 2 covers only part of local memory (9.1, small BAR) |
| i915 backends (N2b5): an imported (PRIME) object has no backing here | wave 1's `IntelMemI915Gem::make_imported` keeps the exporter's pages and never calls `init_object`; the backend refuses an imported object in every call (EINVAL: it is never mistaken for one of its own objects whatever its token), so an imported object cannot be bound or run (integration request 25) |
| i915 backends (N2b5): local memory is made room in only by evicting objects that no address space binds; DONTNEED objects are purged only when the shrinker or put_pages asks | eviction of a bound object needs the bindings' eviction of idle VMAs (`IntelMemI915AddressSpace::evict_idle`), which the GEM layer calls only from its own paths |
| i915 backends (N2b5): put_pages of an object that keeps its pages leaves its storage in place | there is no swap; the storage goes with the object |
| ATS-M dies | 1.1 says ATS-M150 is a G10 and ATS-M75 a G11 die; the unit uses those dies' stepping tables for 0x56C0/0x56C2 (G10) and 0x56C1 (G11). |
| DG2 display stepping between rows | 1.3 gives the "next higher" rule for graphics steppings only; the unit applies it to the display table too. |
| Arrow Lake 0x7D67 / 0xB640 | Placed in the Arrow Lake U group (1.2 lists them without H). |
| Revisions above every row | A revision above the last row is a "future" stepping (`Stepping::kFuture`); workarounds bounded by a stepping treat it as later than all. |
| Meteor Lake PSMI clip | 9.2 does not say in which address space GSCPSMI_BASE is given; the unit compares it with the stolen range as seen at BAR 2 + 8 MiB. |
| Flat-CCS size | 9.1 gives the CCS base but no expected ratio; the unit only checks that the regions nest (3.1) and reports the size. |
| Tick conversion range | `ticks_to_ns` holds while the result fits 64 bits (about 584 years); not checked for larger tick values. |
| MOCS read-back | 9.6 does not say these registers read back; the unit reads them back (steered) and treats a difference as Invalid. |
| Workaround conditions by GT | The companion gives graphics and media version ranges without naming the GT. The unit matches graphics-version terms only on the GT that carries the graphics IP, media-version terms on the GT that carries the media IP (the one GT of DG2, the media GT of Meteor Lake), and the DG2 / ATS-M platform terms only on the primary GT. |
| Context rules without an engine class | Applied to every engine class; the companion lists them under the render context but gives no class. |
| Execlist scheduling without the GuC | Until G4b loads the GuC, submission is the direct execlist port of 10.3 (one context per engine at a time). Priorities (three levels), the timeslice (`kDefaultTimesliceUs`, 1 ms) and the job timeout (`kJobTimeoutUs`, 5 s) are the unit's choices: 10 and 15.4 give the mechanism, not the values. |
| Virtual-engine queues | A queue that may run on several engines of a class is bound to one engine (instance given at creation); load balancing across engines is not done. |
| Migrate context | One copy at a time, the caller waits (`kMigrateTimeoutUs`, twice the job timeout so that a hung copy is reset first). Blits treat memory as linear 32 bpp rows of 16 KiB; 256 MiB per job. |
| Command streamer model | `tests/FakeIntelXeHpgGpu.hpp` executes the commands the unit emits as the document describes them; untested against hardware (see "Never run on hardware"). |
| xe and i915 rows together | The unit takes the union of section 1 (xe) and the section 2 (i915) rows that add bits, merged per register; a bit wanted 0 and 1 is refused as Invalid (none in the current tables, checked for every device, stepping, GT and engine). |
| Early Meteor Lake | "Early" is graphics 12.70-12.71 with stepping before B0, as the section 2 rows bound it. |
| Unused whitelist slots | 7.3 does not say what to write in unused FORCE_TO_NONPRIV slots; the unit points them read-only at the engine's RING_NOPID (`base + 0x94`). |
| Bits taken from the reference trees | The document names these workarounds but not every bit; resolved from the reference drivers and to be checked against the hardware documentation: ROW_CHICKEN4 THREAD_EX_ARB_MODE bits 3:2 = 2 (ATS-M tuning), SAMPLER_MODE bit 3 (14017066071), CACHE_MODE_SS bit 3 (22015279794). |
| Forcewake reset value | 6.2 writes `0xffff0000` to clear every request at start; `IntelMemForcewake` writes `kResetGen12` = `0xefff0000` (bit 12, the fallback-ack bit, kept). The unit uses the wave 1 sequence (see the integration requests). |
| CCS mode changes at run time | 10.6 allows 1, 2 or 4 engines chosen by the administrator, which needs an idle GT and a GT reset; the unit plans the mode at bring-up, changing it later belongs to the reset item (M4). |
| Engine defaults on a dead device | HWS_PGA reading all ones after the write is Dead; any other difference is Invalid. |
| BAR 2 resize | 4.1 names no Resizable BAR request for the physical function (only the VF BAR of 13.4); a resize needs bridge windows reassigned by the PCI layer. The unit takes BAR 2 as assigned and limits CPU access to it (small BAR, 9.1). |
| 39-bit DMA | The pass 1 checklist named a 39-bit mask for Meteor Lake; 4.4 gives 46 bits for the family, which the unit uses. |
| XY_CTRL_SURF_COPY_BLT alignment | 9.7 gives no address alignment. The unit requires 64 KiB for an indirect end (one CCS block per 64 KiB of main surface) and 256 bytes for a direct end (one block), and refuses direct-to-direct (no CCS operation of 9.7 has it). |
| CCS flushes | i915 brackets the copy with MI_FLUSH_DW (CCS + LLC) before and after, xe flushes once after an indirect destination; the unit always emits both (the superset). |
| XY_FAST_COLOR_BLT pitch | 9.7 gives "pitch - 1" for the linear targets the kernel uses; the unit uses the same encoding for tiled targets (XeHPG.Commands.md gives no unit). The surface width / height / depth fields are taken as the command's raw field values. |
| Identity map tail | 9.7 says xe uses 4 KiB entries for the unaligned end; local memory must be mapped with 64 KiB pages (9.1), so the unit maps a 64 KiB-aligned end with PS64 pages and only a non-64 KiB remainder with 4 KiB pages. Pages use the default (write-back) PAT index. |
| Aux table walker coherence | The unit cleans every table entry it writes (dma_clean); 9.9 does not say whether the aux walker snoops CPU caches. Freed CCS pages need emit_aux_invalidate first (`needs_invalidate()`); empty tables are kept until shutdown. |
| PAT on Meteor Lake | 9.5: plain registers on the primary GT, multicast on the media GT (the Linux xe driver's `xelpg_pat_ops` agrees). `IntelMemPat::program` does the opposite, so the unit writes the PAT itself and only checks IntelMemPat's table values (integration request 7). |
| DG2 scanout PAT | 9.5 says index 1 (write-combining) for scanout; `IntelMemPat::index_for(DisplayWriteThrough)` gives 2 on DG2. The unit's `pat_index(PatUse::Scanout)` gives 1 (integration request 8). |
| Master enable on the tile path | `IntelMemInterrupts::enable()` ends by writing GFX_MSTR_IRQ bit 31, the master enable of the integrated (pre-12.10) path; 14.1 uses the tile master on every part of this family and xe only writes GFX_MSTR_IRQ back with what it read. On the tile path the write lands on a write-one-to-clear status register; the unit enables the tile master itself, last (integration request 10). |
| Tile bits | 14.2 writes the tile bits back "to clear them"; the interrupt model treats them as a level of GFX_MSTR_IRQ (one tile). |
| PCU interrupt block | 14 lists the PCU IMR/IIR/IER but names no event the driver uses: the unit masks, disables and clears it at reset and never enables it (RPS events go through the GuC's SLPC). |
| Hardware error details | 14.3: the per-unit GT and SoC error registers are not known to exist on DG2; the unit reports and clears the source bits only. Source bits other than 0, 16, 17 are reported raw. |
| SLPC shared data | XeHPG.md 15.2 says "one page"; GuCHuC.md 15.1 gives an 8 KiB buffer with `size` = 8192 and the task state at 128. The unit uses the 8 KiB layout. |
| SLPC bounds | GuCHuC.md 15.1 step 4 queries the GuC's own limits and lowers its maximum to RP0; XeHPG.md 15.2 sets the bounds directly. The unit always sets both bounds (checked within RPn..RP0), so the GuC's default never stays above RP0; limits set by a user before a GT reset are the caller's to pass to `start()` again. |
| 50/3 MHz rounding | The document gives `raw * 50 / 3`; the unit rounds to the nearest MHz. |
| RC6 and power gating in IntelMemRc6 | Its xe form writes POWERGATE_ENABLE with render and media on every GT, its GuC form writes RC_CONTROL bit 18; 15.3 splits the bits by GT and 15.1 leaves the RC registers to the GuC. The unit programs RC6, power gating and the GuC hand-over itself and uses IntelMemRc6 only for the residency counters (integration request 11). |
| Wa_22011100796 on ATS-M | `IntelMemReset` applies it to `Platform::Dg2` only; ATS-M is DG2 silicon (PLATFORM(DG2) includes it), so `XeHpgGtReset` resets each engine domain itself before the full reset there (integration request 12). |
| Engine stop wait | 15.4 waits 1 ms for the streamer to idle; `IntelMemReset` waits 1 ms busy and then 10 ms more and goes on with the reset either way (counted in its report). |
| After a full reset | 15.4 redoes the per-GT initialization of 7.1: `IntelXeHpgDevice::reset_gt()` does it (forcewake, steering, PAT, workarounds, MOCS, engines, interrupts, power). A CCS-mode change at run time still needs an administrator interface (17). |
| Own bring-up instead of IntelMemGt | `IntelMemGt`'s PAT and stolen-memory steps are wrong for this family (integration requests 1 and 7) and it has no hooks for the DG2 GU steps, the local-memory probe after steering or the tile master; `IntelXeHpgDevice` runs 7.1 itself with the wave 1 pieces (forcewake, uncore, MCR, pcode, TLB, GGTT). |
| Memory probe after steering | 7.1 lists the memory probe at step 6, before forcewake and steering (7, 8); the flat-CCS base (9.1) is an MCR register and the Meteor Lake PSMI clip is read on the media GT, so the unit probes memory after step 8. |
| Execlists, host RC6 | Until G4 wires the GuC (step 15 of 7.1), the device submits through execlists (interrupt enables of 14.1 in execlist form), enables RC6 from the host (15.1) and leaves the frequency to pcode: no SLPC. |
| MSI destination | 4.2 does not say whether the parts use MSI or MSI-X; the device uses the PCI MSI capability when the function has one, and polls (`poll()`) otherwise or when the boot core's APIC id is not known (host builds). MSI-X is not tried. |
| Status pages | 7.1 step 14 gives each engine a status page in the GGTT; the device places them in one system-memory buffer (one 4 KiB page per engine, cached PAT) above the WOPCM and below the GuC's GGTT limit. |
| DG2 scratch page | 9.3 asks for a 64 KiB scratch page in local memory; it is allocated CPU-visible and cleared through a 64 KiB BAR 2 window with 8-byte writes, again on resume. |
| Energy counter all-ones | A counter reading all-ones is a valid value once per wrap; the unit tells a dead device by the unit register read before it. |
| Power limit writes | The microwatt value is rounded down to a power unit; the time window is never written (15.6 leaves it alone unless it is being changed, and nothing changes it). |
| Local-memory allocator | One contiguous range per allocation, first fit, at most 2048 ranges per region and 256 retired pages; xe's buddy allocator (9.1) also allows scattered buffers, which the unit does not need. |
| Per-context pointer bit 2 | 10.1 gives the per-context batch pointer as address \| valid (bit 0); the kernels also set bit 2. The image check accepts bit 2 and the unit does not set it. |
| Last LRI of 0x0c8 in the render image | The render image ends with an LRI whose header the unit accepts with or without bit 12 (10.1 does not say); register dwords of the image's LRIs are compared on the low 12 bits only (engine-relative). |
| Indirect context batch: command buffer control | 10.5 reloads "RING_CMD_CCTL"; the wave 1 slot (`context_cmd_buf_cctl_slot`) and the reference drivers reload `RING_CMD_BUF_CCTL` (`base + 0x84`), not `RING_CMD_CCTL` (`base + 0xc4`). The unit reloads `0x84` from the image slot (`kCmdBufCctl`); to be checked against the hardware documentation. |
| L3 flush bit 27 below 12.70 | i915 sets PIPE_CONTROL dword 1 bit 27 in the job flush on DG2; 10.4 does not list it and the companion names bit 27 "Protected Memory Disable". Not set. |
| xe per-context batch | xe's per-context batch saves the ENGINE_ID / timestamp-active state on some parts; 10.5 gives no registers or offsets for it, so the per-context batch carries only the steps 10.5 names (it is built only when one is needed). |
| GuC tail placement | 10.5 gives the DG2 compute tail (MI_ATOMIC to PPHWSP+0x540 and the semaphore wait) without its place in the ring job; the unit puts it after MI_ARB_ON_OFF enable (10.4 step 13) and before the final MI_ARB_CHECK. |
| MI_ATOMIC with inline data | 10.5 gives operand dwords 3 to 10; the unit emits the 11-dword form with DWord Length 9 (the companion gives no length for the inline-data form). |
| MI_STORE_DATA_IMM qword | The companion gives the 4-dword form; the user fence writes a qword with the 5-dword form (DWord Length 3, Store Qword bit 21). |
| CFE_STATE scratch encoding | The companion gives the Scratch Space Buffer field as bits 31:10 with no unit; the current Mesa drivers take a 64-byte aligned surface-state offset shifted right by 6. To be used by I2 and checked against the hardware documentation. |
| 3DSTATE_SO_BUFFER (index n) | `XeHPG.Workarounds.md` section 3 lists "3DSTATE_SO_BUFFER (index n)"; the generator maps it to the companion's `3DSTATE_SO_BUFFER_INDEX_0` to `_3` (sub-opcodes 0x60 to 0x63). |
| Default image start | 10.2 step 5 copies the image "from the PPHWSP on"; `IntelMemGoldenContext::capture` copies everything after the status page (the register state on), and every context gets a fresh PPHWSP from `create_from_golden`. The unit uses the wave 1 capture. |
| Sample positions | 11.2 names `3DSTATE_SAMPLE_PATTERN` without positions; the unit writes the standard 1x, 2x, 4x and 8x positions of Gen8Broadwell.md 11.2 (the ones Gen12XeLP.md calls standard) and leaves 16x zero: no document gives the 16x positions. User space that uses 16x MSAA must program its own pattern. |
| Context initialization values the document leaves open | 3DSTATE_MULTISAMPLE is written zero (one sample, centre); PIPELINE_SELECT enables media sampler DOP clock gating for 3D and GPGPU; CFE_STATE's walkers, over-dispatch and fused-EU fields stay 0 in the batch; 3DSTATE_3D_MODE is written only on Arrow Lake H (no other bit is named). |
| Compute initialization PIPE_CONTROL | 11.2 says the compute batch has "PIPE_CONTROL ... as for render" before STATE_BASE_ADDRESS; the unit uses the render one (CS stall, render-target cache flush) on the compute engine too. |
| CS_CHICKEN1 on the compute engine | Written at the compute engine's own base + 0x580 (the companion gives the register per engine); the render batch uses 0x2580. |
| Pipeline switch flushes | 11.3 says "PIPE_CONTROL flushes" without the bits; the unit flushes the render-target, depth, HDC and untyped data-port caches with a CS stall. |
| CFE_STATE / 3DSTATE_BTD scratch | Both take a 64-byte aligned surface-state offset written as offset >> 6 (11.5 says so for 3DSTATE_BTD; the CFE_STATE gap above). |
| COMPUTE_WALKER barriers | 11.3: Number Of Barriers 1 when barriers are used; the separate Barrier Enable bit is left 0. |
| Heap sizes | STATE_BASE_ADDRESS sizes are written as the page count (11.4 "size in 4 KiB pages", no bias given); a pool address of 0 points the binding table pool at the surface heap with its page count. |
| Tile64 samples beyond the tile | 8x and 16x MSAA keep two sample bits in the tile and "the remaining samples are in further tiles" (11.6) without the order: `tile64_address` refuses those samples. |
| Media compression formats | 11.6 says to take the compression format from "the media table", which the document does not give; the unit encodes no compression format (user space chooses it). |
| Mip-tail compressible limit | With the slot-0 areas of 11.6 and at most 15 levels, the 11-level limit for compressible 2D surfaces never changes the start level; it is applied all the same. |
| xe topology mask widths | 17.1 names the masks but not their lengths; the unit reports the widths of the fuse values: geometry and compute DSS 4 bytes (one 32-bit fuse register each), L3 banks 8 bytes, EUs per DSS 4 bytes (the doubled EU-pair mask in the low 16 bits). User space reads `num_bytes`. The media GT has no DSS, EU or L3 fuses and reports no masks. |
| i915 topology shape | 17.1 says "slice/subslice/EU masks" without the shape for 12.55+; the unit reports one slice of 32 subslices (the DSS of the 32-bit fuse registers) with 16 EUs each (eight EU-pair fuse bits), as the Linux i915 driver does for this family (taken from the reference tree, to be checked against Mesa on hardware). |
| i915 video capabilities | 13 says even VCS instances carry the full feature set and the SFC sits on even VCS and on VECS; HCP (HEVC) is listed for VCS without an instance rule, so every VCS reports HEVC and only even ones SFC. |
| EU stall | Not in the document for this family; the xe driver offers EU stall sampling from PVC and graphics 20 on (reference tree), so the unit reports it unsupported (the query answers ENODEV). |
| Media C6 PERF_REVISION | i915 reports PERF_REVISION 6 on early Meteor Lake media steppings when the firmware left media C6 on; the unit cannot see that firmware setting and leaves `media_c6_before_c0` false. |
| DG2 steering of 0xf000-0xffff | 6.3 makes it implicit (never terminated); IntelMemMcr steers it to the MSLICE instance. A steered read of a live instance returns the same data, so reads through IntelMemMcr work; `read_mcr` reads it plainly (integration request 15). |
| OA counter size and B/C report | 13.3 tells OACONTROL to take the format's "report B/C and counter size" but gives no value per format; the xe driver's format table (reference tree) leaves both 0 for every format of this family, and so does the unit. |
| OA landed reports | 13.3 treats a report with ID and timestamp both 0 as not landed; the xe driver waits until both are nonzero. The unit follows the document. |
| OA partial reports and wrap | 13.3 does not say that the tail moves in 64-byte steps or that a 192 / 320-byte report crosses the buffer end; resolved from the xe driver: the tail is cut back to whole reports, a report is copied in two parts at the end, and when the buffer is not a multiple of the report size the whole report is zeroed (its slot moves from lap to lap). A tail outside the buffer means a dead or reset device. |
| OA waits | 13.3 gives 50 ms for the enable bit; the OA TLB wait has no time in the document, the unit uses the xe driver's 50 ms. |
| OA buffer overflow | 13.3 reports the status bits to the consumer and says nothing more; the xe driver also reinitializes the buffer after an overflow. The unit reports and goes on (the consumer may close and open again). |
| OA metric-set validation | 13.3 says the metric set is a list supplied by user space and names no allowed register ranges. `oa_config_register_valid` takes the ranges of the xe driver (read as facts, not code): EU_PERF_CNTL0-6; the B counters 0xdc48, 0xdd00-0xdd48, 0x2b2c, 0xd900-0xd97c, 0xdc00-0xdc44 and the OAM ones 0x393000-0x39307c, 0x393200-0x39323c (on every part, as xe does); the NOA multiplexer 0xd00-0xd04, 0xd0c-0xd2c, 0x9840, 0x9884-0x9888 plus 0x20cc below 12.70 or 0x38d100-0x38d114 from 12.70. Values are not checked (xe checks none). |
| OA units in the xe query | 13.3 lists three OAM units on the Meteor Lake media GT (SAG, SCMI0, SCMI1); the xe interface exposes only the SAG one (id 1, type OAM) and reserves the GSC engine, so `xe_oa_units` does the same. The capability bits and the limits of the properties (16 links, exponent 31, 1024 syncs, 16 MiB default buffer, perfmon under observation_paranoid, EADDRINUSE for a second UUID, ENODEV for an unknown set in CONFIG) come from the xe driver; MemoryAndSubmission.UapiXe.md gives the structures and values only. |
| OA on the media GT | SQCNT1, RPM_CONFIG1 and OA_TLB_INV_CR are written on the stream's own GT (the media GT's copies for an OAM stream), as the xe driver does; 13.3 does not say which GT. The OA_TLB_INV_CR rule (graphics 12.70 and earlier) is applied by graphics version on both GTs. OAMERT (in the register companion) is not used: 13.3 does not list it for this family. |
| OA debug on close | 13.3 says to undo the debug settings; the unit returns OA_DEBUG to the probe state (only the MMIO trigger disabled) and OAGLBCTXCTRL to 0. |
| URB, TBIMR, mesh pitch and CPS units | 11.7 and the command tables give these fields without a unit or encoding (URB entry size and starting addresses, the TBIMR batch size, the mesh per-vertex / per-primitive pitches, the CPS surface pitch, width, height and surface type); the encoders take them in the field's own encoding and check only the field width, and `emit_urb_allocation` cannot check a layout against the URB size per slice. |
| TBIMR tile size | 11.7 says the tile pass information is needed for every render target size but not how to choose the tile rectangle or batch size (Mesa derives it from BSpec 68436); the caller chooses them and the unit computes the tile counts that cover the target. |
| Mesh and task maxima | Local X Maximum and Maximum Primitive Count are written as n - 1 (the field names say "maximum"; Mesa's encoder agrees for the primitive count). |
| 3DPRIM register order | 11.7 gives "0x2430 and up"; the unit takes the registers in the order of 3DPRIMITIVE's dwords 2 to 6 (vertex count 0x2430, start vertex 0x2434, instance count 0x2438, start instance 0x243C, base vertex 0x2440; the last confirmed by Mesa's register name). The indirect argument layouts are those of Vulkan / Direct3D (16 and 20 bytes). |
| Mesh indirect without unrolling | The registers 3DMESH_1D / 3DMESH_3D read with Indirect Parameter Enable are not in the document; on DG2, ATS-M and Meteor Lake an indirect mesh draw, a count buffer and a multi-draw are refused as Unsupported (Arrow Lake H does them through EXECUTE_INDIRECT_DRAW). |
| VFG "geometry distribution off" | Wa_14015055625 also asks for geometry distribution off with the primitive ID; 3DSTATE_VFG has only RR_STRICT and RR_FREE, so only the TE distribution is turned off. |
| DUAL_QUEUE on Meteor Lake / Arrow Lake | 8.3 lists DUAL_QUEUE for DG2 (Wa_22011391025) only; GuCHuC.md 7.3 also sets it on a GT of graphics 12.70 or later that has compute engines, and the GuCHuC unit does so. The unit expects that on the Meteor Lake / Arrow Lake primary GT (it has CCS0). |
| Wa_14014475959 on Meteor Lake | 8.3 says i915 also sets HOLD_CCS_SWITCHOUT on Meteor Lake A-steppings; the unit follows xe (DG2 only), as the GuCHuC unit does. |
| GuC platform of ATS-M | The GuCHuC unit has no ATS-M platform; ATS-M is passed as its DG2 platform (PLATFORM(DG2) includes ATS-M, 1.1), with `dg2_g11` for the Flex 140. |
| Hwconfig engine counts | 8.4 names keys 23 to 27 "number of ... engines" without saying whether fused-off engines count; `check_hwconfig` only requires the fused-on engines not to exceed them. The L3 check only requires a live bank when the table gives a bank size (8.4 has no bank-count key). |
| GS threads on Meteor Lake / Arrow Lake | Wa_18040209780 gives a GS maximum of 312 and says the table's 336 is ignored; the unit uses 312 on these parts whatever the table says, and with no table too. |
| Architectures | The GuCHuC unit is built for x86_64 and aarch64 only, and a needed unit must be built for the same architectures, so this unit's manifest is `arch: x86_64 aarch64` (it was `all`) since it links the GuCHuC unit (integration request 18). |
| Video commands of odd length | `XeHPG.CommandsVideo.md` gives HCP_PAK_OBJECT, HCP_RDOQ_STATE and HCP_VP9_PAK_OBJECT a length shorter than their field rows and no fixed DWord Length; the generator takes them as variable length (kDwords 0), so an encoder must set the length. They are encode commands that no code of this unit emits yet. |
| VD_PIPELINE_FLUSH bits the programming companion leaves open | Section 6 gives AVP done and AVP flush for AV1; the unit also waits for the VD command parser, as the media driver's AV1 packet does (reference tree, `decode_av1_packet.cpp`). Section 5 gives VP9 no bits; it runs on the HCP pipe and takes HEVC's (HEVC done, HEVC flush, parser done). Section 4 says "wait for HuC done, flush HuC" after the S2L run, but VD_PIPELINE_FLUSH has no HuC bits; the unit uses HEVC done, HEVC flush and parser done, the bits the media driver uses after its HuC runs (`decode_huc_prob_update_packet.cpp`). |
| HUC_STREAM_OBJECT for the S2L | Section 4 says only "the slice data"; the unit sets HuC processing, the HuC bitstream, the start-code search for 00 00 01 and emulation-prevention removal, no stream-out, as the media driver's S2L packet does (reference tree, `decode_huc_s2l_packet.cpp`). The DMEM parameter block and the 16 regions are the caller's: their layout belongs to the HuC firmware, which the document does not describe. |
| MEMORYADDRESSATTRIBUTES MOCS | The structure gives a 7-bit MOCS field without saying whether it holds the index or index << 1; the HuC encoders take the field's value (0 to 127) from the caller. |
| Video status decoding | AVP_DEC_ERROR_STATUS has no error mask in the document; the unit treats any non-zero value as an error and reports no block count. The VP8 path's concealed-macroblock count is not read (section 1: the sources disagree between MFX_MB_COUNT 15:0 and 31:18). An HCP frame with a non-zero errored-CTB count is reported as an error. The HuC error mask 0xfffe of section 4 is not used (the document cannot say which register it covers). An S2L run whose HUC_STATUS2 does not report the firmware loaded is an error. |
| Video picture size bound | The document gives no maximum picture size; the buffer-size functions refuse pictures over 16384 pixels on a side (`kVideoMaxDimension`), which keeps every product inside 64 bits. HEVC bit depths 8 to 12 and AV1 8 and 10 bits only (the 6.1 table has no 12-bit columns); HEVC monochrome is refused for the buffers whose cache-line tables have no row for it (intra and SAO), sized for the others. |
| AV1 encode-only buffers | 6.1 gives the tile-size, tile-statistics, CU stream-out and SSE buffers "in bytes before the final multiplication by 64", which can be read either way; they are not computed until encode (K1b) is built and can be checked against the media driver on hardware. |
| PXP command lengths | 13.2 gives MFX_WAIT, MI_SET_APPID and CRYPTO_KEY_EXCHANGE each "followed by a zero dword" and MI_FLUSH_DW "with the immediate-data length" and three (or two) more dwords; the unit writes MI_FLUSH_DW with DWord Length 2 (four dwords) and CRYPTO_KEY_EXCHANGE with DWord Length 0 (the command is not in `XeHPG.CommandsVideo.md`), as the steps count the dwords. MI_SET_APPID's application-type bit 7 is left 0 (13.2 names only bits 6:0). |
| PXP sessions below 32 | The stream ID has 16 session bits and MI_SET_APPID 7, but KCR_SIP has one bit per session; the unit refuses sessions from 32 on, so that every session it starts can be polled. |
| PXP reply status | 13.2 says the reply is "the header with a status" without its place; the unit reads it at dword 2, where a request has the stream ID. INIT_SESSION's protection mode is refused unless 2, the only mode the document names. NEW_HUC_AUTH is left to G4b (13.2 does not give the width of its size field). |
| Default batch register limit | One MI_LOAD_REGISTER_IMM holds at most 126 register pairs; a context list longer than that is refused as BadArgument (the longest current list has far fewer). |
| 2 MiB and 1 GiB leaves in user VMs | Not used: `driver::PageTableBuilder` cannot replace a block entry by a table in one store, so unmapping part of a 2 MiB leaf would put the rest of it on the scratch page for a moment while the GPU may use it. User mappings use 64 KiB (local) and 4 KiB (system, userptr) pages: correct, but more TLB misses for large buffers (integration request 21). |
| Read-only binds | 9.4 has a writable bit, but `IntelMemPpgtt::map` refuses `read_only` from graphics version 11; the unit returns Unsupported for DRM_XE_VM_BIND_FLAG_READONLY (integration request 20). |
| Userptr pages | Pinned through `IXeHpgUserPages`, which the DRM layer does not provide yet (integration request 19); without it userptr binds are Unsupported. Tested only with the test's model of the process's memory. |
| Fault-mode VMs | Refused (Unsupported): the document gives this family no recoverable page-fault reporting (unmapped addresses hit the scratch page, 9.4); CPU-address mirror bindings are refused with it. |
| Moving a busy object | `unbind_object_pages`, prefetch and the caller's evict / restore assume no job uses the object; the bind's waits (or the caller, N2b4) must carry the object's fences. |
| A TLB invalidation that never completes | The bind fails and what it took out (pins, objects, a destroyed VM's tables) is held until an invalidation succeeds; no GT reset is started for it. |
| DRM_XE_VM_BIND_FLAG_DUMPABLE / IMMEDIATE | Accepted without effect on the page tables: IMMEDIATE only matters for fault-mode VMs (binds here are always made at once), DUMPABLE marks ranges for a device core dump, which this unit does not write. |

## Integration requests

Requests to the wave 1 unit `Intel/MemoryAndSubmission` (this unit builds and passes without them):

1. DG2 local-memory size: `IntelMemStolen` takes it from `XEHP_TILE0_ADDR_RANGE` (`0x4900` bits 15:8); XeHPG.md 9.1 reads
   `SG_TILE_ADDR_RANGE(0)` (`0x1083a0`, size bits 17:8 and offset bits 7:1, GiB). This unit uses its own probe (`probe_local_memory`).
2. MCR semaphore wait: `IntelMemMcr::kSemaphoreTimeoutUs` is 100 ms; XeHPG.md 6.3 says up to 10 ms.
3. DG2 implicit steering defaults: XeHPG.md 6.3 writes `0x02000000` (slice 0, subslice 2) to `0xfd0` and `0xfd8`; `IntelMemMcr::start`
   does a read-modify-write of those selectors and chooses the `0xfdc` default by a score. Both should be checked against D3.
4. Forcewake start: `IntelMemForcewake` clears the requests with `0xefff0000`; XeHPG.md 6.2 says `0xffff0000`. Either the document or
   the wave 1 value should be corrected (the request registers and acknowledges otherwise match 6.2 for DG2 and both Meteor Lake GTs,
   checked by IntelXeHpgEnginesTest).
5. GuC save/restore list: this unit builds the list (`guc_save_restore_list`, offset, masked flag and steering target per register);
   `Intel/GuCHuC` should take it into its ADS `UcMmioReg` list when item G4 wires the unit to GuCHuC.

6. GGTT invalidation: `IntelMemTlb::invalidate_ggtt(wc_mapping=false, guc_running=false)` writes nothing on 12.55 and later, while
   XeHPG.md 9.3 writes `GUC_TLB_INV_CR` (`0xcee8` bit 0) on each GT before the GuC is up and asks the GuC once it runs. This unit uses
   its own `invalidate_ggtt()` after IntelMemGgtt updates; IntelMemGgtt's internal flush should take a hook for it (file
   `IntelMemGgtt.hpp`/`IntelMemTlb.cpp`, change: write `0xcee8` = 1 on 12.00+ when the GuC is not running).
7. PAT multicast on Meteor Lake: `IntelMemPat::program` (`IntelMemPat.cpp`) multicasts on the primary GT from 12.50 and writes the media
   GT plainly; for 12.70-12.74 it must write the primary GT plainly and multicast on the media GT (XeHPG.md 9.5). This unit writes the PAT
   itself (`program_pat`), so it works without the change.
8. DG2 scanout PAT index: `IntelMemPat::index_for(DG2, DisplayWriteThrough)` returns 2 (write-through); XeHPG.md 9.5 uses index 1
   (write-combining) for scanout and write-combined mappings.
9. `MI_SEMAPHORE_WAIT` register-poll mode: `IntelMemCommands::semaphore_wait` has no register-poll form (bit 16) and uses the 5-dword
   token form on 12.00+, while XeHPG.Commands.md gives 4 dwords. This unit encodes the register-poll wait of 9.9 / 10.4 itself
   (`kMiSemaphoreWaitRegisterPollHeader`); a `semaphore_wait_register(offset, value, compare)` encoder in IntelMemCommands would let it
   use the shared one.

10. Tile-master interrupts: `IntelMemInterrupts` (`IntelMemInterrupts.cpp`, `enable()` / `enable_master()` / `fast_check()`) should
    take an `InterruptConfig::tile_master` flag for graphics 12.10 and later that makes it leave GFX_MSTR_IRQ bit 31 alone (the family
    unit enables 0x190008). Without it the engine part works (IntelXeHpgInterruptsTest) and one extra write of bit 31 reaches
    GFX_MSTR_IRQ at enable.
11. `IntelMemRc6` (`IntelMemRc6.cpp`, `pg_enable_value()` and the `Guc` column): on a two-GT device the render bit belongs to the GT
    with the render / compute engines and the media bits to the GT with the video engines (XeHPG.md 15.3); in the GuC column the RC
    registers should not be written (15.1). This unit does both itself (`enable_power_gating`, `rc6_hand_to_guc`).
12. `IntelMemReset::reset_gen6_full` (`IntelMemReset.cpp`): apply Wa_22011100796 for `Platform::AtsM` as well as `Platform::Dg2`.
    `XeHpgGtReset::reset_gt` does it for ATS-M meanwhile (IntelXeHpgResetTest).
13. The xe flavour ring job (`IntelMemExeclistEngine` / the wave 1 job framing) has none of the 12.55 / 12.70 steps of XeHPG.md 10.4
    (the aux invalidation on Meteor Lake, the HDC and tile-cache flushes, Wa_14016712196's depth-cache PIPE_CONTROL, the DG2 compute
    GuC tail). This unit builds the whole job itself (`emit_job`) and uses the wave 1 port only for the ELSP writes.
14. `encode_descriptor` (`IntelMemContext.cpp`): XeHPG.md 10.1 gives the priority in bits 10:9; the wave 1 encoder always writes the
    default (1, normal), which `context_descriptor` uses. A priority argument would let GuC-less submission use the other levels.
15. `IntelMemMcr`'s DG2 table (`IntelMemSteeringTables.hpp` / `IntelMemMcr::read_target`): XeHPG.md 6.3 makes 0xf000-0xffff implicit
    (steered by 0xfd0 / 0xfd8 / 0xfe0, never terminated) where it overlaps MSLICE 0xe900-0xffff; IntelMemMcr steers it to the MSLICE
    instance. Change: put the implicit row 0xf000-0xffff before the MSLICE row (or end MSLICE at 0xefff). Without it: reads through
    IntelMemMcr still reach a live instance; `check_steering` reports the five probes (IntelXeHpgTopologyTest) and `read_mcr` reads
    them plainly.

16. TSan set (`tests/run_host_tests.sh`): build IntelXeHpgSubmissionTest, IntelXeHpgDeviceTest, IntelXeHpgInterruptsTest,
    IntelXeHpgLocalMemoryTest, IntelXeHpgPowerTest, IntelXeHpgOaTest, IntelXeHpgSchedulerTest, IntelXeHpgObjectsTest and IntelXeHpgVmTest with `-fsanitize=thread` too (sources as `scripts/driver_units.py test-command
    --unit src/Hardware/GraphicsProcessingUnit/Intel/XeHPG <Test>` prints them, plus `src/Hardware/Bus/Pci/PciMsi.cpp`).
17. Display (item J1): `IntelXeHpgDevice` exposes the identity (display version 13 on DG2, 14 on Meteor Lake / Arrow Lake), BAR 0,
    the GGTT (`ggtt()`), the display bit of the interrupt tree (14.2) and the opregion flag; the display unit (`DisplaySkylakeAndLater`
    / `IntelDg2Display`) needs an entry that takes those instead of probing the function itself, so that `IntelXeHpgInstance::display()`
    can return it.

18. `Intel/GuCHuC` (`Driver.unit`, `arch: x86_64 aarch64`): build it for every architecture (`arch: all`), so that this unit, which now
    needs it for 8.2 to 8.4, can go back to `arch: all` (riscv64 and loongarch64 boards with a PCIe slot can carry an Arc card). Until
    then this unit is built for x86_64 and aarch64.

19. User pages for userptr binds (17.2, item N2b3): the DRM layer's process memory gives `IXeHpgUserPages` (`IntelXeHpgVm.hpp`):
    pin the 4 KiB pages of a user range for device access and report their bus addresses (get_user_pages), unpin them, and tell
    whether the process's mapping of a pinned range changed since (an MMU notifier sequence). Pass it to `XeHpgVms`; until then
    userptr binds are Unsupported.
20. `IntelMemPpgtt::map` (`IntelMemPpgtt.cpp`): accept `read_only` on 12.55 to 12.74 (XeHPG.md 9.4 has the writable bit 1, which
    the xe driver clears for DRM_XE_VM_BIND_FLAG_READONLY); this unit then passes the flag through instead of refusing it.
21. `driver::PageTableBuilder`: a way to replace a block entry by a table that maps the same pages (fill the table, then one store of
    the directory entry), so that part of a 2 MiB leaf can be unmapped without the rest going to the scratch page; then user VMs
    can use 2 MiB leaves (XeHPG.md 18 step 14).

22. Process memory for user fences and the hang-replay state (17.2, item N2b4): the DRM layer gives `IXeHpgProcessMemory`
    (`IntelXeHpgXeBackend.hpp`): a reference to the calling process's address space taken on the ioctl's thread (mmgrab), reads and
    writes of it from a kernel thread (kthread_use_mm + copy_to_user / copy_from_user), and its release. Pass it to
    `XeHpgXeBackend`; until then bind user fences and hang-replay states are EOPNOTSUPP and the user fences of sync-only EXECs are
    counted lost (`counters().user_fences_lost`): `user_fence_after` has no way to report the failure.
23. MADVISE's PAT attribute (`IIntelMemXeBackend::invalidate_range`, `IntelMemXeSubmit.cpp`): the backend is told only the range, so
    the mappings it maps again at the next EXEC keep the PAT index they were bound with. Change: pass the new PAT index (or the
    attribute) with the range, so that `XeHpgVms` can remap with it (the reference rebinds with the VMA's new `pat_index`).
24. Wiring (integration): the DRM layer makes `XeHpgScheduler`, `XeHpgObjects`, `XeHpgVms` and `XeHpgXeBackend` once the device runs
    (after `record_default_contexts`), starts their workers, makes `IntelMemXeDevice` with `xe_device_config()` and the facts of
    `make_xe_facts`, and calls `attach_user_fence_events(&device.user_fence_events())`; `object_backing` serves mmap().

25. Wiring of the i915 side (integration, item N2b5): the DRM layer makes `XeHpgI915Device::create` with an `XeHpgI915Config`
    (system memory totals, `IXeHpgUserPages` of integration request 19 for GEM_USERPTR, the sync-file table `IIntelMemSyncFiles`
    and a fence waiter for syncobj waits), starts its worker, opens one `XeHpgI915File` per file and serves mmap() of system objects
    from `object_backing`. PRIME: imported objects need a pages path in `IntelMemI915Gem` (the exporter's DMA addresses handed to
    `IIntelMemI915GemBackend::get_pages` or a new `import_object` call) before this unit can bind them.

26. GuCHuC (`UcGucOptions`, `IntelUcGuc.cpp`): an option that sets `UcBootOptions::disable_scheduler` (GUC_CTL_FEATURE bit 14) so
    that this unit can load the GuC for SLPC, HuC authentication and the hwconfig table while it keeps submitting through execlists
    (G4b, then E2b, K2, K4). Without it the loaded GuC takes over scheduling and the execlist submission of H stops working. Also:
    `UcGucInterrupts` writes 0x190038 / 0x1900E8 through the GT's register space, so the media GT's space must add the 0x380000 offset
    only below 0x40000 (XeHPG.md 7.1); this unit's media `IRegisterSpace` will do so when G4b is built.
27. The OBSERVATION ioctl (xe, MemoryAndSubmission.UapiXe.md) reaching the device unit: the wave 1 xe ioctl table has no entry for
    it. The DRM layer should hand `observation_type`, `observation_op` and `param` with the caller to the device (OA type 0 only;
    EU stall type 1 returns EOPNOTSUPP until a unit implements it), and expose stream fds the unit returns. Needed by K3b2.

## How to check

```bash
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Intel/XeHPG --clean
```

compiles the unit with the kernel flags of every architecture whose compiler is installed and runs its host tests under ASan and UBSan.
One test by name: `scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Intel/XeHPG --test IntelXeHpgGuTest`.
Regenerate the generated headers after a change of the documents:
`python3 -I src/Hardware/GraphicsProcessingUnit/Intel/XeHPG/generate_registers.py`,
`python3 -I src/Hardware/GraphicsProcessingUnit/Intel/XeHPG/generate_workarounds.py`,
`python3 -I src/Hardware/GraphicsProcessingUnit/Intel/XeHPG/generate_commands.py` (also the video commands),
`python3 -I src/Hardware/GraphicsProcessingUnit/Intel/XeHPG/generate_surfaces.py` and
`python3 -I src/Hardware/GraphicsProcessingUnit/Intel/XeHPG/generate_video.py`.

Tests: IntelXeHpgDeviceTest, IntelXeHpgRegistrationTest, IntelXeHpgPlatformTest, IntelXeHpgTopologyTest, IntelXeHpgGuTest, IntelXeHpgMemoryTest, IntelXeHpgMocsTest,
IntelXeHpgWorkaroundsTest, IntelXeHpgEnginesTest, IntelXeHpgBlitTest, IntelXeHpgAuxTableTest, IntelXeHpgGttTest, IntelXeHpgPciTest,
IntelXeHpgLocalMemoryTest, IntelXeHpgInterruptsTest, IntelXeHpgPowerTest, IntelXeHpgResetTest, IntelXeHpgSubmissionTest,
IntelXeHpgDefaultContextTest, IntelXeHpgRenderStateTest, IntelXeHpgPipeline3dTest, IntelXeHpgRayTracingTest, IntelXeHpgSurfaceTest, IntelXeHpgUapiTest,
IntelXeHpgOaTest, IntelXeHpgOaUapiTest, IntelXeHpgFirmwareTest, IntelXeHpgSchedulerTest, IntelXeHpgObjectsTest, IntelXeHpgVmTest,
IntelXeHpgXeBackendTest, IntelXeHpgI915BackendTest, IntelXeHpgVideoTest, IntelXeHpgPxpTest. All link `tests/HostThreads.cpp`;
IntelXeHpgLocalMemoryTest (four threads, pass 3), IntelXeHpgInterruptsTest (a handler thread and three waiter threads) and
IntelXeHpgPowerTest (four energy readers) were also built with `-fsanitize=thread` instead of `address,undefined` (clean, pass 4; the
only TSan notes are `-Wtsan` warnings about `atomic_thread_fence` in the wave 1 file IntelMemI915Gem.cpp).
IntelXeHpgSubmissionTest (four threads) and IntelXeHpgDeviceTest (the deferred-work thread half) were built the same way in the second
round (sources from `scripts/driver_units.py test-command`, plus `src/Hardware/Bus/Pci/PciMsi.cpp`, output under
`build/hosttmp/IntelXeHpg/tsan/`): no ThreadSanitizer reports. Both were built and run under TSan again on 2026-12-28 (third round,
pass 1): clean. IntelXeHpgOaTest (four reader threads) was built and run under TSan on 2026-12-29 (fourth round, pass 4): clean.
The TSan list of `tests/run_host_tests.sh` is not this unit's to edit:
integration request 16.

Last check (independent review after the fifth round's pass 6, 2026-12-29): the full clean check, all 34 tests passed:

```
compile x86_64: ok (35 sources, 0 warnings)
compile aarch64: ok (35 sources, 0 warnings)
test IntelXeHpgVideoTest: passed
test IntelXeHpgPxpTest: passed
driver-unit-check: IntelXeHpg passed
```
(riscv64 and loongarch64 are no longer built: see integration request 18.) IntelXeHpgSchedulerTest and IntelXeHpgObjectsTest (four threads
each, the scheduler's worker thread) were built and run under TSan the same way (output under `build/hosttmp/IntelXeHpg/tsan/`):
no ThreadSanitizer reports.
