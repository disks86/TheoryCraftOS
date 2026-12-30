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
Wave 2, implementation pass 1 (2026-12-30): K4 split into K4a (everything of 13.4 that needs no GuC: `IntelXeHpgSriov.hpp/.cpp`,
IntelXeHpgSriovTest, VF detection at start in `IntelXeHpgDevice`) and K4b (the GuC part); K1b split and its AVC part (K1b1,
`IntelXeHpgVideoAvc.hpp/.cpp`, IntelXeHpgVideoAvcTest: the long-format AVC picture and slice commands with the phantom slice) done.
Items left: E2b, G4b, I5b, J1, K1b2 to K1b6, K2b, K3b2, K4b.
Wave 2, implementation pass 2 (2026-12-30): K1b2 (long-format HEVC decode on one VDBOX: `IntelXeHpgVideoHevc.hpp/.cpp`,
IntelXeHpgVideoHevcTest) done; scalable HEVC decode split out as K1b2s (blocked on the document). Items left: E2b, G4b, I5b, J1, K1b2s,
K1b3 to K1b6, K2b, K3b2, K4b.
Wave 2, implementation pass 3 (2026-12-30): K1b3 split from K1b4; K1b3 (VP9 decode on one VDBOX: `IntelXeHpgVideoVp9.hpp/.cpp`,
IntelXeHpgVideoVp9Test) done. Items left: E2b, G4b, I5b, J1, K1b2s, K1b4 to K1b6, K2b, K3b2, K4b.
Wave 2, implementation pass 4 (2026-12-30): K1b4 (AV1 decode on one VDBOX: `IntelXeHpgVideoAv1.hpp/.cpp`, IntelXeHpgVideoAv1Test;
`XeHpgVideoFrame::pipe_mode_select` takes `reinitialize` for the per-tile picture state) done; every VD_CONTROL_STATE now sets
the VDBOX pipeline clock-gate disable bit on Meteor Lake / Arrow Lake (Wa_16021867713, as Mesa does); the MFX command-table errors that
block K1b5 recorded under Open gaps. Items left: E2b, G4b, I5b, J1, K1b2s, K1b5, K1b6, K2b, K3b2, K4b.
Wave 2, implementation pass 5 (2026-12-30): K1b6 split into K1b6a (the VEBOX of section 9 without the SFC), K1b6b (the SFC),
K1b6c (VDENC encode) and K1b6d (the video interface of contract 4.5); K1b6a done: the VEBOX commands and state structures of
`XeHPG.CommandsVebox.md` generated with their default images (new `generate_vebox.py` → `IntelXeHpgVeboxTables.hpp`), the state
block builders and the frame (`IntelXeHpgVebox.hpp/.cpp`, IntelXeHpgVeboxTest). K1b6b is blocked on the document (Open gaps).
Items left: E2b, G4b, I5b, J1, K1b2s, K1b5, K1b6b to K1b6d, K2b, K3b2, K4b.
Wave 2, implementation pass 6 (2026-12-30): K1b6d split into K1b6d1 (H.264 decode through contract 4.5 over an engine interface) and
K1b6d2 (the engine behind it on XeHpgScheduler, and the HEVC / VP9 / AV1 sessions); K1b6d1 done: the stream-to-command translation of
H.264 (`IntelXeHpgVideoAvcStream.hpp/.cpp`: SPS / PPS / slice header and the system's reference marking into the K1b1 parameters, frame
stores in slot order with the second-field rule) and the `IVideoDecoder` / `IVideoCodecDevice` session over `IXeHpgVideoEngine`
(`IntelXeHpgVideoSession.hpp/.cpp`, IntelXeHpgVideoSessionTest with `tests/FakeIntelXeHpgVideoEngine.hpp`). Found and fixed by the new
test in K1b1: the second field of a frame may reference its own frame's first field (the destination surface; it was refused as
"predicting from itself"), and a slice may carry the inferred weight 2^7 = 128 of an entry without coded weights (it was refused as
out of range). K1b6c is blocked on the document (Open gaps). Items left: E2b, G4b, I5b, J1, K1b2s, K1b5, K1b6b, K1b6c, K1b6d2, K2b,
K3b2, K4b.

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
- [x] K1b1 Long-format AVC decode (section 3, `IntelXeHpgVideoAvc.hpp/.cpp`): `emit_avc_picture` (MFX_PIPE_MODE_SELECT for AVC VLD
      long format with the pre- or post-deblocking output, through the frame's MFX_WAITs; MFX_SURFACE_STATE NV12 with the chroma row;
      MFX_PIPE_BUF_ADDR_STATE with the destination, the intra and deblocking row stores and 16 frame stores, an empty slot on the first
      present one's surface; MFX_IND_OBJ_BASE_ADDR_STATE with the upper bound; MFX_BSP_BUF_BASE_ADDR_STATE; MFD_AVC_PICID_STATE without
      remapping; MFX_AVC_IMG_STATE from the SPS / PPS / picture; MFX_QM_STATE four times with the scaling lists de-zig-zagged to raster
      order; MFX_AVC_DIRECTMODE_STATE with the MV buffers and the POC list, the current picture's pair by structure) and
      `emit_avc_slices` (a phantom slice from macroblock 0 when the first slice starts later; per slice MFX_AVC_REF_IDX_STATE for each
      list in use, MFX_AVC_WEIGHTOFFSET_STATE for explicit weights, MFX_AVC_SLICE_STATE with the MFX slice type, QP, filter offsets,
      MBAFF positions, the next slice's position or the picture height for the last, the implicit 5 / 5 denominators, and
      MFD_AVC_BSD_OBJECT with the first macroblock's byte and bit offset). Every input is checked against H.264 and the command fields
      before anything is written; a short writer gets NoSpace with nothing written. `avc_slice_dwords` sizes the slice batch.
      IntelXeHpgVideoAvcTest (every picture dword of a P frame by hand, P with phantom, weighted B and I slices by hand, bottom / top
      field and MBAFF, pre-deblocking output, every refusal with nothing written, short writers at both steps, 3000 random slice
      lists whose accepted ones write exactly `avc_slice_dwords`).
- [x] K1b2 HEVC long-format decode on one VDBOX (section 4, `IntelXeHpgVideoHevc.hpp/.cpp`): `emit_hevc_picture`
      (HCP_PIPE_MODE_SELECT for HEVC decode through the frame's MFX_WAITs; HCP_SURFACE_STATE for the decoded picture and the references
      with the surface format of the chroma format and bit depth (NV12, P010, P016, YUY2, Y210, AYUV, Y410, Y416), the Cb row and the
      default alpha; HCP_PIPE_BUF_ADDR_STATE with the decoded picture, the twelve row / tile / column stores sized by `hevc_buffer_size`,
      the current MV buffer, eight reference surfaces and collocated MV buffers (an empty slot on the first present one's);
      HCP_IND_OBJ_BASE_ADDR_STATE with the bitstream's page and upper bound; 20 HCP_QM_STATE with the scaling lists (or flat lists)
      turned from the up-right diagonal scan to raster order and their DC values; HCP_PIC_STATE from the SPS / PPS and their range
      extensions with the chroma QP offset lists; HCP_TILE_STATE with explicit or uniform tile positions and their two MSBs) and
      `emit_hevc_slices` (per slice segment HCP_SLICE_STATE with the slice's and the next slice's CTB positions, the dependent segment's
      original start, QP and filter offsets, low delay from the reference POCs, the collocated reference (repeated by later I and
      non-TMVP slices from the first inter TMVP slice); HCP_REF_IDX_STATE per list with the POC distances and the long-term bits;
      HCP_WEIGHTOFFSET_STATE per list with the derived chroma offsets of H.265 7-56 and the high-precision MSB bytes; HCP_BSD_OBJECT; a
      segment spanning several tiles cut into one piece per tile at its entry points, with or without wavefronts). Every input is
      checked against H.265 and the command fields before anything is written; a short writer gets NoSpace with nothing written.
      `hevc_picture_dwords` / `hevc_slice_dwords` size the batches. IntelXeHpgVideoHevcTest (every picture dword of an 8-bit 4:2:0
      picture by hand, scaling lists, the range-extension fields of a 4:2:2 10-bit picture, the packed surface formats, tile positions
      explicit / uniform up to 20 x 22 tiles of 16384 x 16384 with the MSBs, a weighted B slice by hand, chroma-offset clipping, a
      segment over six tiles with and without wavefronts, slices inside tiles and the tile-scan order, dependent segments and the
      collocated rule, 65 refusals with nothing written, short writers at both steps, 3000 random slice lists whose accepted ones write
      exactly `hevc_slice_dwords`). Not done and recorded under Open gaps: SCC, extended precision processing, 4:0:0 and separate colour
      planes (Unsupported); scalable multi-VDBOX decode is K1b2s.
- [ ] K1b2s Scalable HEVC decode over several VDBOXes (section 4.6: VD_CONTROL_STATE pipe lock, HCP_PIPE_MODE_SELECT multi-engine mode,
      the virtual tile column split). Blocked on the document: it does not give the Multi-Engine Mode / Pipe Work Mode values or the
      per-pipe protocol (see Open gaps); the frame layer's `scalable_pipe` (K1a) is ready for it.
- [x] K1b3 VP9 decode on one VDBOX (section 5): `XeHpgVp9Decoder` in `IntelXeHpgVideoVp9.hpp/.cpp`. `init` takes the decoder's
      buffers (four 2 KiB probability contexts and the segment-ID and zero-MV buffers with CPU views, the two MV buffers, the eight row
      stores, each checked against `vp9_buffer_size` for the largest picture, 64-byte aligned, below 2^48 and not overlapping) and writes
      the default probabilities into every context; `prepare` handles the frame contexts on the CPU before the frame (reset of every or
      the named context for keyframes, error resilience and reset_frame_context 2 / 3; the intra-only frame's keyframe tables lent into
      context 0 and given back by `complete`; the default inter tables put back after a frame that reset them; the segmentation tree and
      prediction probabilities of a new map, defaults on a context's first use without one; the segment map cleared on intra frames,
      error resilience and a size change) and plans the frame (MV buffers taking turns, the zero buffer as collocated MVs after an intra
      frame or a size change, previous MVs only without error resilience or scaling); `emit` writes HCP_PIPE_MODE_SELECT (VP9) between the
      frame's MFX_WAITs, HCP_SURFACE_STATE for the picture and the three references (NV12 / P010 / P016, AYUV / Y410 / Y416), the
      HCP_PIPE_BUF_ADDR_STATE, HCP_IND_OBJ_BASE_ADDR_STATE, HCP_VP9_SEGMENT_STATE once or for all eight segments (dequantizer steps from
      the VP9 tables of all three bit depths and the 4 x 2 loop filter levels with the reference and mode deltas), HCP_VP9_PIC_STATE (the
      frame flags, scale factors and sizes of the references, header sizes, bit depth and chroma) and HCP_BSD_OBJECT; `complete` takes
      the frame's state after the engine wrote back its adapted probabilities. Every input is checked against the VP9 specification
      (profile, bit depth and subsampling, intra-only and error-resilience rules, tile column limits, the reference scaling limits 2x down
      / 16x up, segment feature ranges, header sizes) and the command fields before anything is written; NoSpace with nothing written for
      a short writer. IntelXeHpgVideoVp9Test (both probability images byte by byte at every table, every dword of a keyframe and of an
      inter frame with eight segments by hand, segment values at 8, 10 and 12 bits with clamping, every kind of context reset against a
      model of the engine's write-back, the segmentation probability copies, size changes and scale factors, 4:4:4 12-bit, 39 picture
      refusals, 16 buffer refusals, 10 frame refusals and 11 emit refusals with nothing changed, writers one dword short, 3000 random
      frames whose accepted ones write exactly `vp9_picture_dwords`). Not done and recorded under Open gaps: 4:2:2 and 4:4:0 (Unsupported),
      scalable VP9 over several VDBOXes (as K1b2s), the uncompressed and compressed header parser (the caller's, contract 4.5 / K1b6).
- [x] K1b4 AV1 decode on one VDBOX (section 6): `XeHpgAv1Decoder` in `IntelXeHpgVideoAv1.hpp/.cpp`. `init` takes the internal
      buffers of 6.1 (indices 2 to 34, each checked against `av1_buffer_size` for the largest frame, bit depth and tile layout of the
      stream) and the four default CDF table sets, and empties the eight reference slots; `emit` checks the sequence and frame header
      against AV1 (profile, bit depth, order hint bits, frame-type rules for refresh, error resilience and the primary reference, intra BC
      with screen content tools and no superres, the quantizer, delta-q and delta-lf rules, segment feature ranges and the map rules
      without a primary reference, no loop filter / CDEF / restoration in coded-lossless or intra-BC frames, 4x4 transforms when lossless,
      CDEF strengths within cdef_bits, restoration unit sizes, global motion types and the identity's defaults, warp parameters that fit
      16 bits, skip-mode frames, the tile layout against the frame's superblocks and MAX_TILE_WIDTH), the references against the slots
      (valid, the same bit depth and tiling, the 2x / 16x size limits) and the target against what the frame still reads or what a
      surviving slot holds, then writes for every tile the picture state again (VD_CONTROL_STATE initialization through the frame's new
      `reinitialize` pipe-mode select, AVP_PIPE_MODE_SELECT, AVP_SURFACE_STATE for the destination, the eight slots of an inter frame and
      the intra-BC picture, AVP_PIPE_BUF_ADDR_STATE, AVP_IND_OBJ_BASE_ADDR_STATE, AVP_PIC_STATE, AVP_INTER_PRED_STATE, AVP_SEGMENT_STATE
      once or for all eight segments) and the tile's AVP_INLOOP_FILTER_STATE (with the superres x_step_qn / x0_qn of its column),
      AVP_TILE_CODING (tile groups, first / last flags, the context-update tile) and AVP_BSD_OBJECT. The decoder derives the start CDFs
      (the default set for base_q_idx or the primary reference's saved tables), the segment map to stream in (the primary reference's,
      if of this size, else the zero-map flag) or out, the sign bias and reference side, the motion-field projection mask of 7.9, the
      reference sizes and scale factors and the lossless segments; `complete` performs the reference update of 7.20 for
      refresh_frame_flags, `cancel` drops an emitted frame, `show_existing_key_frame` refreshes every slot from a key frame's.
      IntelXeHpgVideoAv1Test (every dword of a two-tile key frame by hand, the picture state of two inter frames with a coded and a kept
      segment map, sign bias, side, projection mask, a rotate-zoom warp and skip mode by hand, superres steps of two tile columns for luma
      and chroma by hand, a superres inter frame's scale factors, segment states with negative deltas, quantizer matrices and a lossless
      segment, tile coding over six tiles in two groups, the slots after each frame, frame-end update off, show_existing_frame, intra BC,
      10-bit P010, 53 key-frame and 20 inter-frame header refusals, 8 buffer refusals, 17 target and 8 reference refusals with nothing
      written or changed, writers one dword short and exact, 3000 bit-flipped headers whose accepted ones write exactly
      `av1_frame_dwords`). Not done and recorded under Open gaps: film grain, profiles 1 and 2 and monochrome (Unsupported), the default
      CDF tables' content and layout (the caller's), large-scale tile, scalable AV1 (as K1b2s), the header parser (the caller's).
- [ ] K1b5 JPEG, MPEG-2 and VP8 decode (section 7) on MFX. Not started.
- [ ] K1b6 VEBOX and SFC, encode and the video interface; split in wave 2 pass 5:
  - [x] K1b6a The VEBOX of section 9 without the SFC (`IntelXeHpgVebox.hpp/.cpp`, generated tables `IntelXeHpgVeboxTables.hpp` from
        `XeHPG.CommandsVebox.md` by `generate_vebox.py`): every command and state structure with its fields (address fields InPlace,
        qword rows as one field), the named values, the four command headers (DWord Length = length - 2) and each state structure's
        default image (the value the document lists; every field that lists several values, or none where one is needed, settled by
        the generator's RESOLVED table, which the generator requires to be complete), the 133-dword IECP block layout checked against
        each block's length, the HDR, vertex and gamma table layouts. `vebox_default_image`, `vebox_apply_fields` (every field checked
        before any is written), `build_vebox_dndi_state` (defaults with chroma DN, progressive DN, top field first, MCDI),
        `build_vebox_iecp_state` (every block's defaults at its offset, then STD/STE, ACE, TCC, ProcAmp with brightness s7.4 /
        contrast u4.7 / sin-cos s7.8, the back-end and front-end CSC with s2.16 coefficients in 19 bits, the alpha from state; all
        checked first, nothing written on a refusal), `build_vebox_gamma_identity` (the identity curve the document names);
        `vebox_surface_state` (20 formats to their SurfaceFormat, interleaved chroma for NV12 / P010 / P016, the chroma row of planar
        formats, width / height / pitch minus one, the alignment of each format with and without DI, linear pitch in 64-byte steps and
        tiled in 128, no chroma row for packed formats); `emit_vebox_frame` (the VEBOX 0 aux-table pair on Meteor Lake / Arrow Lake,
        the status start tag, VEBOX_STATE with DN / DI / first frame / DI output / temporal filter / IECP / gamut expansion and
        compression and its position, the state MOCS and the five state pointers, both VEBOX_SURFACE_STATEs, VEB_DI_IECP over the whole
        width with the control bits, address and priority of each of the nine surfaces it uses, MI_FLUSH_DW with an optional fence,
        MI_FLUSH_DW, the end tag, MI_BATCH_BUFFER_END; the surfaces each function needs required, an output of the input's size, every
        address 4 KiB aligned below 2^48; whole or nothing); `read_vebox_status`. IntelXeHpgVeboxTest (headers, positions and the
        default images of TCC, STD/STE, DN/DI, ProcAmp, capture pipe and gamut control by hand; the IECP layout; every builder by
        hand with its refusals and limits; VEBOX_SURFACE_STATE of NV12, YUY2 Tile4 and 14 more formats with 18 refusals; every dword
        of a DN + DI + IECP frame on DG2 and of a colour-conversion frame with the aux table and a fence on Meteor Lake; 30 job rules
        and 9 setup rules with nothing written; a writer short at every length; the status slot with every bit flip).
  - [ ] K1b6b The SFC behind the VEBOX or an even VDBOX (section 9 step 4). Blocked on the document: SFC_STATE's SFC Pipe Mode and
        Output Surface Format Type have no values, and SFC_AVS_STATE / SFC_AVS_LUMA_COEFF_TABLE give lengths that do not match their
        bodies (Open gaps). `VeboxJob` refuses scaling (an output of another size) until then.
  - [ ] K1b6c Encode with VDENC (section 8; CQP needs no HuC, BRC runs in the HuC firmware: G4b). Blocked on the document:
        `XeHPG.CommandsVideo.md` gives VDENC_CMD1, VDENC_CMD2, VDENC_CMD3 and VDENC_AVC_IMG_STATE largely as opaque "Values" arrays
        without the meaning of their fields, and section 8 lists the command order only (Open gaps). Not started; the codec device
        reports no encoder (`create_encoder()` returns null).
  - [x] K1b6d1 H.264 decode through the `IVideoCodecDevice` / `IVideoDecoder` interface of contract 4.5, over an engine interface
        (`IXeHpgVideoEngine`: memory with CPU and GPU addresses, one batch run on a VCS to its end):
        `IntelXeHpgVideoAvcStream.hpp/.cpp` turns the system's H.264 parser and reference marking (`H264StreamParser`, `h264::Dpb`) into
        the K1b1 parameters: `avc_picture_from_stream` (Unsupported for 4:2:2 / 4:4:4, slice groups and lossless; range checks of every
        field; the effective scaling lists in bitstream order), `avc_frame_stores` (the reference slots as frame stores in slot order,
        the current frame's slot only for a second field, long-term and per-field use; NoSpace above 16) and `avc_slice_from_stream`
        (slice offsets in the bitstream, the first-macroblock bit offset byte-aligned for CABAC, qp delta, deblocking offsets, the
        lists through the store map with field parity, explicit weights only where the PPS asks for them, inferred weights 2^denom).
        `IntelXeHpgVideoSession.hpp/.cpp`: `XeHpgAvcDecoder` (Annex B or avcC input; skips to the first IDR / I picture; frame_num gaps
        with the previous reference's samples, as the system decoder does; one batch per picture with the long-format commands into a
        linear NV12 surface and its motion buffer per slot; the status slot read after the run: a failed run gives a mid-grey picture
        and is counted, an error flag is counted and the picture kept, a dead engine fails the session; output in display order
        through the system DPB, converted to the configured format; Full while output waits; reset and flush) and
        `XeHpgVideoCodecDevice` (H.264 decode up to 4096 x 4096 on a source of engines, `IXeHpgVideoEngines`; the engine is closed
        with the session). IntelXeHpgVideoSessionTest: the translation by hand with every refusal; 22 streams of `tests/data` (I, P,
        B, pyramid, CAVLC and CABAC, custom matrices, PCM, field pictures, PAFF, MBAFF, PAFF + MBAFF, monochrome, POC types 1 and 2,
        long-term references, MMCO, frame_num gaps of both kinds) on DG2 and the Meteor Lake media GT, every
        picture byte-equal to the system's CPU decoder, through a model engine that decodes each batch from nothing but its addresses,
        order counts and reference lists and checks every list entry against the CPU decoder's; avcC input; I420, NV12 and BGRA
        output; a failed run, an error flag, a missing end tag, a dead engine, every allocation failing in turn, packets before the
        IDR, reset, truncated and bit-flipped packets of a CAVLC and a CABAC MBAFF stream (no access outside the engine's memory); the
        codec device. Before contract 4.5 sees it the device needs integration request 29.
  - [ ] K1b6d2 The `IXeHpgVideoEngines` over XeHpgScheduler (a Video-class context per session in its own PPGTT, `DmaBuffer`s mapped
        into it, the batch as a job with a fence; as `XeHpgObjects::make_migrate_context` does for the copy engine) and its wiring
        (integration request 29); HEVC, VP9 and AV1 sessions over K1b2 to K1b4 with their stream parsers. Not started.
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
- [x] K4a The parts of 13.4 that need no GuC (`IntelXeHpgSriov.hpp/.cpp`): `detect_virtual_function` (`VF_CAP_REG` 0x1901f8 bit 0,
      all-ones Dead), called by `IntelXeHpgDevice::start` on parts with SR-IOV (a VF is refused at Identify with Unsupported: it needs
      the relay of K4b), `sriov_total_vfs` (ATS-M only, at most 63), the GGTT VF field (bits 11:2: `ggtt_vf_entry`, `ggtt_entry_vf`,
      `assign_ggtt_to_vf` through `IntelMemGgtt::bind_raw`), the LMTT formats (37-bit: root pointer bits 36:16, page pointer bits 36:21,
      65536 entries; 35-bit: 34:16 and 34:21, 16384 entries) with their encoders and decoders, `lmem_cfg_value`, and `XeHpgLmtt` (the
      64-entry directory in 64 KiB-aligned CPU-visible local memory, cleared; `enable` / `disable` of LMEM_CFG with read-back; `assign`
      of 2 MiB chunks to a VF with the page table written and filled with zero entries before the root entry is published, read back,
      undone on failure; `release`, `translate`, `shutdown`). IntelXeHpgSriovTest (encodings by hand, the GGTT through IntelMemGgtt with
      its scratch neighbours, an independent walk of the written tables for both widths, a full 65536-entry table, stale local memory,
      a dead and a stuck window, LMEM_CFG that does not stick, NoSpace, four threads assigning and releasing); IntelXeHpgDeviceTest
      (an ATS-M VF and a dead VF_CAP_REG at start).
- [ ] K4b The GuC part of 13.4: the VF provisioning KLVs (GGTT range, local memory, contexts, doorbells per VF) and the PF / VF relay,
      and with them any VF that runs, the VF BAR (resizable BAR 9) and enabling VFs in the SR-IOV capability. Needs the GuC of G4b.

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
| `XeHPG.VideoProgramming.md` 3 (K1b1) | `IntelXeHpgVideoAvc.hpp/.cpp` | IntelXeHpgVideoAvcTest (every dword by hand, every refusal and short writer, random slice lists) | AVC long format complete; other codecs open |
| `XeHPG.VideoProgramming.md` 3, contract 4.5 (K1b6d1) | `IntelXeHpgVideoAvcStream.hpp/.cpp`, `IntelXeHpgVideoSession.hpp/.cpp` | IntelXeHpgVideoSessionTest (with `tests/FakeIntelXeHpgVideoEngine.hpp`: 22 streams byte-equal to the CPU decoder on two platforms, every list entry checked, every failure path) | H.264 decode session complete over the engine interface; the scheduler engine and the other codecs (K1b6d2) open |
| `XeHPG.VideoProgramming.md` 5 (K1b3) | `IntelXeHpgVideoVp9.hpp/.cpp` | IntelXeHpgVideoVp9Test (probability images, every picture dword by hand, context resets, every refusal and short writer, random frames) | VP9 on one VDBOX complete; 4:2:2 / 4:4:0 and scalable VP9 open |
| `XeHPG.VideoProgramming.md` 6 (K1b4) | `IntelXeHpgVideoAv1.hpp/.cpp` | IntelXeHpgVideoAv1Test (every dword of a key frame, inter-frame picture state, superres steps by hand, slots, every refusal and short writer, bit-flipped headers) | AV1 on one VDBOX complete; film grain, 4:4:4 / 4:2:2 / 12-bit / monochrome, large-scale tile and scalable AV1 open |
| `XeHPG.VideoProgramming.md` 4 (K1b2) | `IntelXeHpgVideoHevc.hpp/.cpp` | IntelXeHpgVideoHevcTest (every picture dword by hand, tiles, a weighted B slice by hand, tile splitting, every refusal and short writer, random slice lists) | HEVC long format on one VDBOX complete; scalable decode (K1b2s) open |
| `XeHPG.CommandsVebox.md` | `generate_vebox.py`, `IntelXeHpgVeboxTables.hpp` (generated) | IntelXeHpgVeboxTest (headers, positions, default images by hand) | generated |
| `XeHPG.VideoProgramming.md` 9 (K1b6a) | `IntelXeHpgVebox.hpp/.cpp` | IntelXeHpgVeboxTest (state builders and every frame dword by hand, every refusal and short writer, the status slot) | VEBOX without the SFC complete; SFC (K1b6b) blocked on the document |
| 13.4 (K4a) | `IntelXeHpgSriov.hpp/.cpp` | IntelXeHpgSriovTest (encodings by hand, independent table walk, dead / stuck windows, four threads) | K4a complete; GuC part (K4b) open |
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
| AVC field values the document leaves open (K1b1) | Section 3 lists the commands and their order but not every field's value. Taken from the public Linux media driver and Mesa's anv video code (read as facts, not copied): DecoderShortFormatMode 1 = long; SurfaceFormat 4 (PLANAR_420_8) with InterleaveChroma and TileWalk 1; FrameHeight = FrameHeightInMbs - 1 and FrameSize = width x that, also for a field; EntropyCodingSyncEnable carries the CABAC flag; TrellisQuantizationChromaDisable set in decode; MFX_QM_STATE select 0 to 3 = intra 4x4, inter 4x4, intra 8x8, inter 8x8 with the 4x4 lists Y, Cb, Cr in raster order; the MFX_AVC_REF_IDX_STATE entry (bit 0 bottom, 4:1 frame store, 5 field, 6 long term, 0x80 unused); WEIGHTOFFSET as weight 15:0 / offset 31:16 per Y, Cb, Cr; the slice type map {P, B, I} = {0, 1, 2}; implicit B denominators 5 / 5; RoundIntra 5 (enabled) and RoundInter 2; the BSD inline dwords (error control bits, FixPrevMbSkipped, I-slice concealment); the current picture's POC pair (frame top / bottom, top field top / top, bottom field 0 / bottom); empty frame stores pointed at a present one. All to be confirmed on hardware. |
| Scaling-list fall-back of AVC (K1b1) | `AvcPictureParams::scaling` takes the effective lists (after the fall-back rules of H.264 7.4.2.1.1); the parser that builds them is the caller's (contract 4.5, K1b6). Mesa's MFX_QM_STATE skips the 8x8 matrices without transform_8x8_mode; this unit always writes all four as section 3 lists four (harmless: the hardware reads them only for 8x8 transforms). |
| HEVC field values the document leaves open (K1b2) | Section 4 lists the commands and their order but not every value. Taken from the public Linux media driver, intel-vaapi-driver and Mesa's anv video code (read as facts, not copied): HCP_QM_STATE matrices in raster order, the 20 commands ordered size, then intra / inter, then Y / Cb / Cr with 32x32 for Y only, flat lists 16 with DC 16; with PCM off the PCM sizes min 0 / max min(CTB - 3, 2) and depths 7 / 7; LoopFilterEnable carries loop_filter_across_tiles (inferred 1 without tiles); TopField = not bottom; the collocated and current "is I slice" bits left 0; the surface formats per chroma format and bit depth (NV12 4, P010 13, P016 14, YUY2 0, Y210 / Y216 8, AYUV 2, Y410 10, Y416 12); surface IDs 0 (decoded) and 5 (reference); default alpha 0xffff, 0xfff0 at 12 bits; tiled resource mode TILEF 3; the bitstream base aligned down and the upper bound up to 4 KiB; the reference entry's tb = POC difference clamped to -128..127, weighted-prediction bits 0, unused entries 0; the weight-offset MSB byte layout. All to be confirmed on hardware. |
| HCP_SLICE_STATE bits missing from the document (K1b2) | `XeHPG.CommandsVideo.md` does not list dword 3 bit 25 (LastSliceOfTileColumn) or dword 7 bit 0 (DependentSliceDueToTileSplit), which the media driver sets when a slice segment spans several tiles; they are written as constants in `IntelXeHpgVideoHevc.hpp` (`kHcpSliceLastSliceOfTileColumnBit`, `kHcpSliceDependentDueToTileSplitBit`) instead of in the generated table. The cutting rule (first piece: header + header emulation bytes + entry 0 + 1; later pieces with slice header length 0) and the rule that the first slice starts at CTB 0 come from the same source. To be added to the document and confirmed on hardware. |
| HEVC screen content coding (K1b2) | The document has no HCP_PALETTE_INITIALIZER_STATE and no SCC fields in HCP_PIC_STATE for this generation; `emit_hevc_picture` returns Unsupported for an SCC picture. |
| HEVC extended precision, 4:0:0 and separate colour planes (K1b2) | HCP_PIC_STATE has no extended_precision_processing field, and the document gives no surface format or chroma setting for 4:0:0 or separate colour planes; such pictures return Unsupported rather than being decoded wrongly. |
| Scalable HEVC decode (K1b2s) | Section 4.6 names the VD_CONTROL_STATE pipe lock and multi-VDBOX decode, but the document gives neither the HCP_PIPE_MODE_SELECT Multi-Engine Mode / Pipe Work Mode values nor the per-pipe protocol (which pipe takes which virtual tile columns, how the pipes are synchronised); not implemented until the document gives them. |
| VP9 probability buffer layout and context rules (K1b3) | Section 5 names the probability buffer but not its layout or how the four frame contexts are kept. Taken from Mesa's anv VP9 decode (read as facts, not copied): the 2048-byte image (tx at 0 in the order 8x8, 16x16, 32x32 with 52 padding bytes; coefficients at 64, 396 bytes per transform size, plane / reference / band with three contexts in band 0; skip at 1664; the inter region 1667 to 2009: inter mode, switchable filter, intra-inter, compound, single and compound reference, luma mode, partition, the MV tables in the order joints, both components' sign / classes / class0 / bits, both components' class0_fp and fp, both components' class0_hp and hp, 47 padding bytes, chroma mode; segmentation tree and prediction probabilities at 2010); an intra frame's image with the keyframe partition and chroma tables and the rest of the inter region zero; the reset rules; the previous frame's type as LastFrameType; the scale factors (reference size << 14) / size; frame sizes rounded up to 8; motion-compensation scaling always enabled; adaptation off with error resilience or frame-parallel mode. All to be confirmed on hardware. |
| VP9 deviations from the reference (K1b3) | Mesa copies and resets contexts on the GPU in the frame's batch and tracks them lazily; this unit writes the contexts through their CPU views in `prepare` / `complete` instead. It keeps two MV buffers taking turns and a zero buffer (instead of copies), gives the current MV buffer an address also for intra frames, writes every segment's filter levels 0 when the frame level is 0 (libvpx skips the loop filter; Mesa zeroes two), scales the filter deltas by the frame level as libvpx does (the specification's per-segment shift would differ when a segment's level crosses 32), and clears the segmentation-probability copy marks on a context reset. To be confirmed on hardware with conformance streams. |
| VP9 4:2:2 / 4:4:0 and scalable VP9 (K1b3) | The document gives HCP surface formats only for 4:2:0 and 4:4:4; such frames return Unsupported. Scalable VP9 (HCP_TILE_CODING over several VDBOXes) is blocked like K1b2s. |
| VP9 previous-MV use is the caller's (K1b3) | `use_prev_frame_mvs` comes from the caller (the specification's condition also needs the last frame's show_frame and intra_only, which the parser has); the decoder only clears it after an error-resilient, scaled or size-changed frame. |
| AV1 facts the document leaves open (K1b4) | Section 6 lists the AVP commands and their order but not how their fields follow from the AV1 header. Taken from Mesa's anv AV1 decode and the media driver's AV1 packets (read as facts, not copied) and the AV1 specification: the surface IDs (destination 0, the eight slots 6 to 13 with the current frame as slot 0, intra BC 14) and formats (PLANAR_420_8 4, P010 13); the AVP_PIPE_BUF_ADDR_STATE slot 0 as the frame itself and the key frame's empty references; intra BC writing and reading the destination (both references, the loop filters being off with it); the four default CDF sets chosen by base_q_idx (20 / 60 / 120); the CDF table size of 15104 bytes; the slot's saved CDFs being its start tables when frame-end update is off; FrameWidth as the superres-downscaled width with SuperResUpscaledFrameWidthMinus1 and denominator 8 without superres; bit depth idc, 4:2:0 = 1; UseCDEF = not coded lossless, enable_cdef, no intra BC; IntraOnlyFlag for key and intra-only frames; temporal update cleared in intra frames; PreSkipSegId and LastActiveSegId; the sign-bias and reference-side bits; the motion-field projection mask in libaom's order with its stack of 3; the warp parameter transform and 16-bit packing; the reference sizes (upscaled widths) and scale factors ((size << 14) + half) / size, zero in intra frames; the reference order hints and the saved order hints of LAST .. ALTREF (an intra frame saves zero hints: the specification keeps stale ones, which no projection reads); SEGMENT_STATE's skip and global-MV flags written from the feature data as both references do (always 0, the mask carries the bits); the QM level 15 for lossless segments or no matrices; CDEF strengths as (primary << 2) + the coded secondary; the restoration unit size as lr_unit_shift + 1 and the same-chroma-size flag as lr_uv_shift 0 with chroma restoration; x_step_qn / x0_qn per tile column (7.16 with the media driver's per-column advance); TgTileNum counted within the tile group; FirstTileInAFrame left 0 as both references do; one back-end pipe. All to be confirmed on hardware with conformance streams. |
| AV1 picture state per tile written inline (K1b4) | The document runs the picture state from a second-level batch per tile; this unit writes the same commands inline before every tile (as Mesa does), VD_CONTROL_STATE initialization included. Mesa also puts MI_FORCE_WAKEUP and an MI_FLUSH_DW with video-pipeline cache invalidation before every tile; the document does not, and neither does this unit. |
| AV1 default CDF tables (K1b4) | The content and hardware layout of the four default CDF sets are not in the document. The caller writes them into the buffers `init` takes; nothing in this unit produces them. |
| AV1 film grain, profiles 1 and 2, monochrome, large-scale tile (K1b4) | AVP_FILM_GRAIN_STATE is not in the document and Mesa says the AVP before Xe2 has no film grain (it would be a shader pass): apply_grain returns Unsupported. The document's AVP surface formats are 4:2:0 8- and 10-bit only: profiles 1 and 2 (4:4:4, 4:2:2, 12-bit) and monochrome return Unsupported. The large-scale tile mode (an external decoder mode, not in a normal header) is not offered. Scalable AV1 over several VDBOXes is blocked like K1b2s. |
| Wa_16021867713 in the batch (K1b4) | The workaround table names it for media 13.00 (the kernel's VDBOX clock-gating register) and Mesa also sets VDBOX Pipeline Architecture Clockgate Disable in every VD_CONTROL_STATE / AVP_VD_CONTROL_STATE it writes on Meteor Lake and Arrow Lake; `XeHpgVideoFrame` does the same for every codec. The document does not say whether the batch bit is needed besides the register; to be confirmed on hardware. |
| AVP_INTER_PRED_STATE element 7 lies past the command (K1b4) | The command table gives eight Saved Order Hints arrays but the command is 15 dwords, so array 7 (dword 15) is outside it; only arrays 0 to 6 (LAST .. ALTREF) are written, as both references do. |
| MFX JPEG / MPEG-2 / VP8 command tables wrong (blocks K1b5) | XeHPG.CommandsVideo.md gives lengths and layouts for the MFX decode commands that do not match the fields they list: MFX_MPEG2_PIC_STATE is stated as 2 dwords with a fixed DWord Length 0 but its fields run to dword 11 (the media driver's command is 52 bytes, 13 dwords); MFX_VP8_PIC_STATE is stated as 2 dwords (the real one is 38); MFX_VP8_BSP_BUF_BASE_ADDR_STATE as 2 (32); MFX_JPEG_HUFF_TABLE_STATE as 831 (53); MFX_VP8_PIC_STATE from dword 7 on is the encoder's layout (a clamp q-index and quantizer values 1 to 3) rather than the decoder's; the JPEG AC_BITS element is given as 15:0 for an 8-bit element. `IntelXeHpgVideoCommandTables.hpp` carries these lengths as the document states them (kDwords 2, 2, 2 and 831), so commands built from it would be malformed; K1b5 needs the document's tables corrected (or a length-correction table with its reasons in `generate_commands.py`) first. |
| VEBOX default images (K1b6a) | `XeHPG.CommandsVebox.md` lists the values of the media driver's enumerations; for 38 state fields it lists several (or none where the structure needs one). `generate_vebox.py`'s RESOLVED table settles each with the value the DG2 constructor writes (`mhw_vebox_hwcmd_xe_hpm.cpp`, its raw DWn.Value words decoded field by field; read as facts, not copied): InvSkinTypesMargin 20 (not 1638), B3U 200, Hueb1 8, Hues0Dark 299, Satfactor1-6 220, DenoiseHistoryIncrease 8, Compressionlineshift 3, Xvyccdecencenable 1, DN/DI MaximumValue 2^26 - 1, and 0 for the SAD weights and every enumeration. Three single values of the document differ from that constructor and the document's are used: Satp1 122 (constructor 0), Satb1 1016 (0), TemporalGneEnable 1 (0). The DG2 IECP block's constructor also overrides some block defaults (InvMarginVyl 3300, InvSkinTypesMargin 1638, B3U 140, Hues0Dark 256, Hues1Dark 0, LaceHistogramSize 1, Satfactor 160, the gamut CmS / AG / AB / RS / CmI / RI); the document has none of this, so `build_vebox_iecp_state` writes the per-structure defaults and the caller changes what it wants with `vebox_apply_fields`. All to be confirmed on hardware. |
| VEBOX field encodings the document leaves open (K1b6a) | Taken from the media driver (Xe_XPM / gen12 `SetVeboxSurfaces`, `AdjustBoundary`, the Xe_HPM VEBOX_STATE / VEB_DI_IECP setters; read as facts, not copied): VEBOX_SURFACE_STATE Width, Height, Surface Pitch and Derived Surface Pitch as value - 1 (the derived pitch is the surface's own); a linear pitch in 64-byte steps (MHW_VEBOX_LINEAR_PITCH); the processed size aligned per format (NV12 width 2, height 2 or 4 with DI; packed 4:2:2 width 2, height 2 with DI; AYUV and Y416 width 2), which this unit refuses instead of rounding up, and also applies to P010 / P016 (the media driver does not) and to P21x width; interleaved chroma for NV12 / P010 / P016 only, the chroma row in YOffsetForU; the format map (YUY2 0, VYUY 1, YVYU 2, UYVY 3, NV12 4, AYUV 5, Y21x 6, RGB10A2 7, RGBA8 8, Y416 9, P21x 10, Y8 11, P01x 12, RGBA16 13, Y16 15, Y410 16, BGRA8 17); StateSurfaceControlBits as the MOCS index << 1 (the media driver's MEMORY_OBJECT_CONTROL_STATE dword); VEB_DI_IECP EndingX as width - 1 from StartingX 0, and the output range (dword 24) left 0 on one VEBOX; tiled pitches in 128-byte steps (the unit's own rule: a Tile4 row is 128 bytes; the document gives none). To be confirmed on hardware. |
| VEBOX surfaces the document leaves open (K1b6a) | Section 9 lists the surfaces VEB_DI_IECP carries but not which a function needs; the unit requires the current input always, the previous input for DN / DI except on the first frame, both STMM surfaces for DI, the denoised output for DN, the current output unless DN runs alone, the previous output for DI unless only the current frame is output, and the statistics output for DN / DI (the media driver always gives one). The sizes of the statistics, STMM and histogram surfaces are not in the document and are the caller's. A state block whose function is off may be 0 (whether the hardware reads it then is not documented). |
| VEBOX features not offered (K1b6a) | The camera pipe (Bayer input, demosaic, vignette, hot-pixel filtering, the capture-pipe white balance), LACE (its LUT layout is not in the document), HDR / FP16 / the 3D LUT / forward gamma (VEBOX_HDR_STATE is given but not how its tables are computed or which VEBOX_STATE bits go with it), and splitting a frame over several VEBOXes (section 9 says only "a column range when the work is split"; the media driver's overlap rule is not in the document): `VeboxJob` has no way to ask for them. |
| IECP state of 133 dwords (K1b6a) | `XeHPG.md` 19 names the 115 / 133-dword question as a hardware test; the unit uses the 133-dword layout the document gives (and the Meteor Lake header agrees with) and refuses a 115-dword block. |
| VDENC command contents missing (blocks K1b6c) | `XeHPG.CommandsVideo.md` gives VDENC_CMD1, VDENC_CMD2, VDENC_CMD3 and VDENC_AVC_IMG_STATE mostly as arrays of "Values" dwords without the meaning of the fields in them, and `XeHPG.VideoProgramming.md` 8.1 / 8.2 give only the order of the commands. An encoder built from that would program dwords whose meaning is unknown; VDENC encode is not implemented until the document describes them. |
| First-macroblock offset of MFD_AVC_BSD_OBJECT (K1b6d1) | Section 3 does not say whether the byte offset of the slice data counts the bytes as stored (emulation-prevention bytes included) or the unescaped payload, nor that CABAC slice data starts at the next byte boundary (cabac_alignment_one_bit). The session gives the offset in stored bytes with the bit offset in 2:0, and for CABAC the next byte boundary, as the public Linux media driver and Mesa do (facts, not copied). The model engine of IntelXeHpgVideoSessionTest decodes from the slice bytes the BSD objects name, so it checks the bytes but not this offset; to be confirmed on hardware. |
| What the model engine of IntelXeHpgVideoSessionTest takes from outside the batch (K1b6d1) | The batch names frame stores by address and order count only. The model keeps its own reference marking from the slice headers of the slices the batch names, to give the CPU decoder each store's FrameNum / LongTermFrameIdx and the fields used, and recognises a frame of a frame_num gap by its content (the samples of an earlier reference). It cannot say whether the hardware would decode a damaged picture as the CPU decoder does, and after a picture the session could not run (an allocation failure) its marking differs from the session's: those runs check only that nothing outside the engine's memory is read or written. |
| SFC values missing (blocks K1b6b) | `XeHPG.CommandsVideo.md` gives SFC_STATE's SFC Pipe Mode, VD/VE Input Ordering Mode and Output Surface Format Type without values, SFC_AVS_STATE as 4 dwords with a 48-dword body (the structures companion gives the body 3 dwords) and SFC_AVS_LUMA_COEFF_TABLE as 129 dwords with a body of dwords 1-132; and the SFC lock / pipe select protocol beside the VEBOX is not described. The SFC is not implemented until the document gives them. |
| LMTT after a change (K4a) | 13.4 does not say how the hardware is told that an LMTT entry changed (no invalidation register is given). `XeHpgLmtt` writes the page table before the root entry and assigns only VFs that are not running; a reassignment of a running VF waits for K4b (the GuC flushes on VF provisioning). |
| VF memory contents (K4a) | `XeHpgLmtt::assign` maps the caller's 2 MiB chunks; it does not clear them. Clearing a VF's memory before it is handed over (so a VF never sees another's data) is the provisioning step of K4b. |
| GGTT VF field through bind_raw (K4a) | wave 1's `ggtt_encode` refuses `GgttPage::vf` on `GgttFormat::Discrete`, so `assign_ggtt_to_vf` writes whole entries through `IntelMemGgtt::bind_raw` (integration request 28). |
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

The unit builds and passes its check without any of these. Requests 1 to 16, 20, 21, 23 and 28 are to the wave 1 unit
`Intel/MemoryAndSubmission`; 18 and 26 to `Intel/GuCHuC`; the rest to the integration (DRM layer, codec registry, test runner).
Elsewhere in this file "integration request N" means RN.

### R1: DG2 local-memory size from SG_TILE_ADDR_RANGE(0)
- File: `src/Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStolen.cpp` (the DG2 local-memory size)
- Change: read the size from `SG_TILE_ADDR_RANGE(0)` (`0x1083a0`, size bits 17:8 and offset bits 7:1, GiB) as XeHPG.md 9.1 does,
  instead of `XEHP_TILE0_ADDR_RANGE` (`0x4900` bits 15:8).
- Why: the wave 1 value disagrees with XeHPG.md 9.1.
- Without it: the unit uses its own probe (`probe_local_memory`, IntelXeHpgMemoryTest); IntelMemStolen's size is not used.

### R2: MCR semaphore timeout of 10 ms
- File: `IntelMemMcr.hpp` (`IntelMemMcr::kSemaphoreTimeoutUs`)
- Change: 100 ms to 10 ms (XeHPG.md 6.3: the steering semaphore is held at most 10 ms).
- Why: a stuck semaphore is detected ten times later than the document allows.
- Without it: steered accesses work; only the timeout differs (IntelXeHpgTopologyTest).

### R3: DG2 implicit steering defaults
- File: `IntelMemMcr.cpp` (`IntelMemMcr::start`)
- Change: write `0x02000000` (slice 0, subslice 2) to `0xfd0` and `0xfd8` as XeHPG.md 6.3 does, instead of a read-modify-write of the
  selectors and a `0xfdc` default chosen by a score; both to be checked against item D3.
- Why: the implicit steering target differs from the document's.
- Without it: the unit checks its steering itself (`check_steering`, IntelXeHpgTopologyTest).

### R4: Forcewake reset value
- File: `IntelMemForcewake.cpp` (the start clear, `kResetGen12`)
- Change: either write `0xffff0000` (XeHPG.md 6.2) or have the document corrected to `0xefff0000` (bit 12, the fallback-ack bit, kept).
- Why: the two disagree; one of them is wrong.
- Without it: the unit uses the wave 1 sequence; request registers and acknowledges otherwise match 6.2 for DG2 and both Meteor Lake GTs
  (IntelXeHpgEnginesTest).

### R5: GuC save/restore list into the ADS
- File: `src/Hardware/GraphicsProcessingUnit/Intel/GuCHuC` (the ADS `UcMmioReg` list)
- Change: take the list this unit builds (`guc_save_restore_list`: offset, masked flag and steering target per register) when item G4
  wires the unit to GuCHuC.
- Why: the GuC restores these registers after an engine reset.
- Without it: no GuC runs on this unit yet (G4b); IntelXeHpgWorkaroundsTest checks the list.

### R6: GGTT invalidation through GUC_TLB_INV_CR
- File: `IntelMemGgtt.hpp` / `IntelMemTlb.cpp` (`IntelMemTlb::invalidate_ggtt`, IntelMemGgtt's internal flush)
- Change: on graphics 12.00 and later with the GuC not running, write `GUC_TLB_INV_CR` (`0xcee8`) = 1 on each GT (XeHPG.md 9.3); give
  IntelMemGgtt's flush a hook for it.
- Why: `invalidate_ggtt(wc_mapping=false, guc_running=false)` writes nothing on 12.55 and later.
- Without it: the unit calls its own `invalidate_ggtt()` after every IntelMemGgtt update (IntelXeHpgGttTest).

### R7: PAT multicast on Meteor Lake
- File: `IntelMemPat.cpp` (`IntelMemPat::program`)
- Change: for 12.70 to 12.74, write the primary GT plainly and multicast on the media GT (XeHPG.md 9.5); today it does the opposite.
- Why: the PAT of one GT is programmed through the wrong path.
- Without it: the unit writes the PAT itself (`program_pat`, IntelXeHpgGttTest).

### R8: DG2 scanout PAT index
- File: `IntelMemPat.cpp` (`IntelMemPat::index_for(DG2, DisplayWriteThrough)`)
- Change: return 1 (write-combining) for scanout and write-combined mappings (XeHPG.md 9.5) instead of 2 (write-through).
- Why: the wave 1 index disagrees with the document.
- Without it: the unit's `pat_index(PatUse::Scanout)` gives 1 (IntelXeHpgGttTest).

### R9: MI_SEMAPHORE_WAIT register-poll encoder
- File: `IntelMemCommands.hpp/.cpp` (`IntelMemCommands::semaphore_wait`)
- Change: add `semaphore_wait_register(offset, value, compare)` for the register-poll form (bit 16), 4 dwords as XeHPG.Commands.md
  gives, next to the 5-dword token form.
- Why: the aux-table and job waits of XeHPG.md 9.9 / 10.4 poll a register.
- Without it: the unit encodes it itself (`kMiSemaphoreWaitRegisterPollHeader`, IntelXeHpgSubmissionTest).

### R10: Tile-master interrupts leave GFX_MSTR_IRQ bit 31 alone
- File: `IntelMemInterrupts.cpp` (`enable()`, `enable_master()`, `fast_check()`)
- Change: an `InterruptConfig::tile_master` flag for graphics 12.10 and later that leaves GFX_MSTR_IRQ bit 31 alone (the family unit
  enables `0x190008`).
- Why: on the tile path the write lands on a write-one-to-clear status register.
- Without it: the engine part works (IntelXeHpgInterruptsTest); one extra write of bit 31 reaches GFX_MSTR_IRQ at enable.

### R11: RC6 and power-gating bits per GT
- File: `IntelMemRc6.cpp` (`pg_enable_value()` and the `Guc` column)
- Change: on a two-GT device the render bit goes to the GT with the render / compute engines and the media bits to the GT with the video
  engines (XeHPG.md 15.3); in the GuC column the RC registers are not written (15.1).
- Why: both GTs get every bit today, and the GuC column writes RC_CONTROL bit 18.
- Without it: the unit does both itself (`enable_power_gating`, `rc6_hand_to_guc`, IntelXeHpgPowerTest).

### R12: Wa_22011100796 on ATS-M
- File: `IntelMemReset.cpp` (`IntelMemReset::reset_gen6_full`)
- Change: apply the workaround for `Platform::AtsM` as well as `Platform::Dg2`.
- Why: ATS-M is DG2 silicon (PLATFORM(DG2) includes it).
- Without it: `XeHpgGtReset::reset_gt` applies it for ATS-M (IntelXeHpgResetTest).

### R13: The 12.55 / 12.70 steps in the xe ring job
- File: `IntelMemExeclistEngine` / the wave 1 job framing
- Change: add the steps of XeHPG.md 10.4: the aux invalidation on Meteor Lake, the HDC and tile-cache flushes, Wa_14016712196's
  depth-cache PIPE_CONTROL, the DG2 compute GuC tail.
- Why: jobs built by the wave 1 framing miss them.
- Without it: the unit builds the whole job itself (`emit_job`, IntelXeHpgSubmissionTest) and uses the wave 1 port only for ELSP writes.

### R14: Context priority in the descriptor
- File: `IntelMemContext.cpp` (`encode_descriptor`)
- Change: a priority argument for bits 10:9 (XeHPG.md 10.1).
- Why: the encoder always writes the default (1, normal).
- Without it: `context_descriptor` uses normal priority; GuC-less submission cannot use the other levels.

### R15: DG2 steering of 0xf000-0xffff
- File: `IntelMemSteeringTables.hpp` / `IntelMemMcr::read_target`
- Change: put the implicit row 0xf000-0xffff before the MSLICE row (or end MSLICE at 0xefff): XeHPG.md 6.3 makes it implicit (steered
  by 0xfd0 / 0xfd8 / 0xfe0, never terminated).
- Why: IntelMemMcr steers it to the MSLICE instance.
- Without it: reads still reach a live instance; `check_steering` reports the five probes (IntelXeHpgTopologyTest) and `read_mcr` reads
  them plainly.

### R16: TSan builds of the threaded tests
- File: `tests/run_host_tests.sh` (the TSan list)
- Change: also build IntelXeHpgSubmissionTest, IntelXeHpgDeviceTest, IntelXeHpgInterruptsTest, IntelXeHpgLocalMemoryTest,
  IntelXeHpgPowerTest, IntelXeHpgOaTest, IntelXeHpgSchedulerTest, IntelXeHpgObjectsTest and IntelXeHpgVmTest with `-fsanitize=thread`
  (sources as `scripts/driver_units.py test-command --unit src/Hardware/GraphicsProcessingUnit/Intel/XeHPG <Test>` prints them, plus
  `src/Hardware/Bus/Pci/PciMsi.cpp`).
- Why: the threaded tests should run under TSan in every check, not only by hand.
- Without it: they were run under TSan by hand (see How to check).

### R17: Display entry for the device unit (item J1)
- File: `DisplaySkylakeAndLater` / `IntelDg2Display`
- Change: an entry that takes what `IntelXeHpgDevice` exposes (the identity with display version 13 on DG2 and 14 on Meteor Lake /
  Arrow Lake, BAR 0, the GGTT `ggtt()`, the display bit of the interrupt tree of 14.2, the opregion flag) instead of probing the
  function itself.
- Why: `IntelXeHpgInstance::display()` can return the display only through it.
- Without it: no display on this unit (J1).

### R18: Build GuCHuC for every architecture
- File: `src/Hardware/GraphicsProcessingUnit/Intel/GuCHuC/Driver.unit` (`arch: x86_64 aarch64`)
- Change: `arch: all`, so that this unit, which needs it for 8.2 to 8.4, can go back to `arch: all`.
- Why: riscv64 and loongarch64 boards with a PCIe slot can carry an Arc card.
- Without it: this unit is built for x86_64 and aarch64 only.

### R19: User pages for userptr binds (17.2, item N2b3)
- File: the DRM layer's process memory; the interface is `IXeHpgUserPages` (`IntelXeHpgVm.hpp`)
- Change: implement it (pin the 4 KiB pages of a user range for device access and report their bus addresses, unpin them, tell whether
  the process's mapping of a pinned range changed since: an MMU notifier sequence) and pass it to `XeHpgVms`.
- Why: userptr binds need the user's pages.
- Without it: userptr binds are Unsupported; IntelXeHpgVmTest covers the unit's side with a model.

### R20: Read-only PPGTT maps on 12.55 to 12.74
- File: `IntelMemPpgtt.cpp` (`IntelMemPpgtt::map`)
- Change: accept `read_only` on 12.55 to 12.74 (XeHPG.md 9.4 has the writable bit 1, which xe clears for
  DRM_XE_VM_BIND_FLAG_READONLY).
- Why: it refuses `read_only` from graphics version 11.
- Without it: the unit refuses read-only binds (Unsupported) instead of passing the flag through.

### R21: Splitting a block entry in PageTableBuilder
- File: `src/Hardware/Driver/` (`driver::PageTableBuilder`)
- Change: a way to replace a block entry by a table mapping the same pages (fill the table, then one store of the directory entry).
- Why: part of a 2 MiB leaf could then be unmapped without the rest going to the scratch page, so user VMs can use 2 MiB leaves
  (XeHPG.md 18 step 14).
- Without it: user mappings use 64 KiB and 4 KiB pages (correct, more TLB misses).

### R22: Process memory for user fences and hang replay (17.2, item N2b4)
- File: the DRM layer; the interface is `IXeHpgProcessMemory` (`IntelXeHpgXeBackend.hpp`)
- Change: implement it (a reference to the calling process's address space taken on the ioctl's thread, reads and writes of it from a
  kernel thread, its release) and pass it to `XeHpgXeBackend`.
- Why: user fences and hang-replay states live in process memory.
- Without it: bind user fences and hang-replay states are EOPNOTSUPP, and the user fences of sync-only EXECs are counted lost
  (`counters().user_fences_lost`: `user_fence_after` cannot report the failure). IntelXeHpgXeBackendTest covers the unit's side.

### R23: MADVISE's PAT attribute
- File: `IntelMemXeSubmit.cpp` (`IIntelMemXeBackend::invalidate_range`)
- Change: pass the new PAT index (or the attribute) with the range.
- Why: `XeHpgVms` remaps at the next EXEC with the PAT index the mapping was bound with.
- Without it: mappings the unit maps again at the next EXEC keep the PAT index they were bound with.

### R24: Wiring of the xe side (integration)
- File: the DRM layer
- Change: once the device runs (after `record_default_contexts`), make `XeHpgScheduler`, `XeHpgObjects`, `XeHpgVms` and
  `XeHpgXeBackend`, start their workers, make `IntelMemXeDevice` with `xe_device_config()` and `make_xe_facts`, call
  `attach_user_fence_events(&device.user_fence_events())`; `object_backing` serves mmap().
- Why: the xe uAPI reaches the device only through it.
- Without it: the xe backend runs only in its tests.

### R25: Wiring of the i915 side (integration, item N2b5)
- File: the DRM layer; `IntelMemI915Gem` for PRIME
- Change: make `XeHpgI915Device::create` with an `XeHpgI915Config` (system memory totals, the `IXeHpgUserPages` of R19 for
  GEM_USERPTR, the sync-file table `IIntelMemSyncFiles`, a fence waiter for syncobj waits), start its worker, open one `XeHpgI915File`
  per file and serve mmap() of system objects from `object_backing`. PRIME: a pages path in `IntelMemI915Gem` (the exporter's DMA
  addresses handed to `IIntelMemI915GemBackend::get_pages`, or a new `import_object` call).
- Why: the i915 uAPI reaches the device only through it; imported objects have no backing today.
- Without it: the i915 backend runs only in IntelXeHpgI915BackendTest; imported objects are refused (EINVAL).

### R26: GuC option disable_scheduler
- File: `IntelUcGuc.cpp` (`UcGucOptions`, `UcGucInterrupts`)
- Change: an option that sets `UcBootOptions::disable_scheduler` (GUC_CTL_FEATURE bit 14). Also: `UcGucInterrupts` writes 0x190038 /
  0x1900E8 through the GT's register space, so the media GT's space must add the 0x380000 offset only below 0x40000 (XeHPG.md 7.1).
- Why: this unit loads the GuC for SLPC, HuC authentication and the hwconfig table while it keeps submitting through execlists.
- Without it: G4b, E2b, K2b and K4b are not built (a loaded GuC would take over scheduling and stop the execlist submission of H).

### R27: The OBSERVATION ioctl
- File: the wave 1 xe ioctl table (MemoryAndSubmission.UapiXe.md) and the DRM layer
- Change: hand `observation_type`, `observation_op` and `param` with the caller to the device (OA type 0; EU stall type 1 returns
  EOPNOTSUPP until a unit implements it), and expose the stream fds the unit returns.
- Why: the OA stream of K3b2 is opened through it.
- Without it: K3b2 is not built; the OA interface runs only in IntelXeHpgOaUapiTest.

### R28: GGTT VF field on discrete parts
- File: `IntelMemGgtt.cpp` (`ggtt_encode`)
- Change: accept `GgttPage::vf` on `GgttFormat::Discrete` for ATS-M (13.4: the owning VF in bits 11:2 of a GGTT entry).
- Why: VF ranges could then be bound through `IntelMemGgtt::bind`.
- Without it: `assign_ggtt_to_vf` writes entries it encodes itself through `bind_raw` (IntelXeHpgSriovTest).

### R29: Registering the video codec device
- File: the video codec registry of contract 4.5 (`SystemVideoCodecs`), or a hook in `driver::DriverHost`
- Change: an add and remove call a device unit can make at bind and unbind, and the `XeHpgVideoCodecDevice` of each bound device added.
  `IntelXeHpgDevice` creates it over its scheduler once K1b6d2 gives it an `IXeHpgVideoEngines`.
- Why: the H.264 session is reached by the system only through the registry.
- Without it: the session runs only in IntelXeHpgVideoSessionTest.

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
`python3 -I src/Hardware/GraphicsProcessingUnit/Intel/XeHPG/generate_surfaces.py`,
`python3 -I src/Hardware/GraphicsProcessingUnit/Intel/XeHPG/generate_video.py` and
`python3 -I src/Hardware/GraphicsProcessingUnit/Intel/XeHPG/generate_vebox.py`.

Tests: IntelXeHpgDeviceTest, IntelXeHpgRegistrationTest, IntelXeHpgPlatformTest, IntelXeHpgTopologyTest, IntelXeHpgGuTest, IntelXeHpgMemoryTest, IntelXeHpgMocsTest,
IntelXeHpgWorkaroundsTest, IntelXeHpgEnginesTest, IntelXeHpgBlitTest, IntelXeHpgAuxTableTest, IntelXeHpgGttTest, IntelXeHpgPciTest,
IntelXeHpgLocalMemoryTest, IntelXeHpgInterruptsTest, IntelXeHpgPowerTest, IntelXeHpgResetTest, IntelXeHpgSubmissionTest,
IntelXeHpgDefaultContextTest, IntelXeHpgRenderStateTest, IntelXeHpgPipeline3dTest, IntelXeHpgRayTracingTest, IntelXeHpgSurfaceTest, IntelXeHpgUapiTest,
IntelXeHpgOaTest, IntelXeHpgOaUapiTest, IntelXeHpgFirmwareTest, IntelXeHpgSchedulerTest, IntelXeHpgObjectsTest, IntelXeHpgVmTest,
IntelXeHpgXeBackendTest, IntelXeHpgI915BackendTest, IntelXeHpgVideoTest, IntelXeHpgPxpTest, IntelXeHpgSriovTest,
IntelXeHpgVideoAvcTest, IntelXeHpgVideoSessionTest, IntelXeHpgVideoHevcTest, IntelXeHpgVideoVp9Test, IntelXeHpgVideoAv1Test, IntelXeHpgVeboxTest.
All link `tests/HostThreads.cpp` and the system H.264 decoder sources (the session's sources are in every test of the unit);
IntelXeHpgLocalMemoryTest (four threads, pass 3), IntelXeHpgInterruptsTest (a handler thread and three waiter threads) and
IntelXeHpgPowerTest (four energy readers) were also built with `-fsanitize=thread` instead of `address,undefined` (clean, pass 4; the
only TSan notes are `-Wtsan` warnings about `atomic_thread_fence` in the wave 1 file IntelMemI915Gem.cpp).
IntelXeHpgSubmissionTest (four threads) and IntelXeHpgDeviceTest (the deferred-work thread half) were built the same way in the second
round (sources from `scripts/driver_units.py test-command`, plus `src/Hardware/Bus/Pci/PciMsi.cpp`, output under
`build/hosttmp/IntelXeHpg/tsan/`): no ThreadSanitizer reports. Both were built and run under TSan again on 2026-12-28 (third round,
pass 1): clean. IntelXeHpgOaTest (four reader threads) was built and run under TSan on 2026-12-29 (fourth round, pass 4): clean.
The TSan list of `tests/run_host_tests.sh` is not this unit's to edit:
integration request 16.

Independent review after pass 6 (2026-12-30): `--clean` check passed again (43 sources, 0 warnings on x86_64 and aarch64, all 41
tests passed); all six generators rerun with no difference to the committed headers; the integration requests rewritten in the
contract's section 9 format (R1 to R29, numbering kept).

Last check (wave 2, implementation pass 6, 2026-12-30): the full check of the 40 earlier tests passed at the start of the pass
(41 sources); after the H.264 session was added, the full check of all 41 tests with the two new sources:

```
compile x86_64: ok (43 sources, 0 warnings)
compile aarch64: ok (43 sources, 0 warnings)
test IntelXeHpgVideoSessionTest: passed
(and the 40 other tests: passed)
driver-unit-check: IntelXeHpg passed
```
(riscv64 and loongarch64 are no longer built: see integration request 18.) IntelXeHpgSchedulerTest and IntelXeHpgObjectsTest (four threads
each, the scheduler's worker thread) were built and run under TSan the same way (output under `build/hosttmp/IntelXeHpg/tsan/`):
no ThreadSanitizer reports.
