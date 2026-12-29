# Intel Xe2 and Xe3 (Lunar Lake, Battlemage, Panther Lake, Wildcat Lake, Nova Lake, Crescent Island): state of the driver unit

The unit `src/Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3` (manifest `Driver.unit`, name `IntelXe2`, namespace `hardware::intel_xe2`) is
the wave 2 family unit for Intel graphics IP 20, 30 and 35 with their media IP. It is written from
[docs/Hardware/Intel/Xe2Xe3.md](../../Intel/Xe2Xe3.md) and its companions, and is built on the wave 1 units MemoryAndSubmission
(`IntelMem`: forcewake wells, `GMD_ID` decode), GuCHuC (`IntelUc`), DisplaySkylakeAndLater and ExecutionUnitIsa; XeHPG (same wave) is
read as a document only. It is built for the x86-64 and AArch64 images (`arch: x86_64 aarch64`: the integrated parts are x86 only,
Battlemage and Crescent Island cards also sit in Arm machines). It has no registration line yet: the PCI registration and the upper
interfaces (M items) come after the GT bring-up they depend on. **It has never run on hardware**, and no QEMU machine has an Intel GPU:
everything is checked against register models written from the document.

State: implementation pass 6 of 6 (the last of this wave). Pass 1 wrote the checklist below and did A1 to A6, B1, B2, B5, C3, C4, C6 and E1, E2 (the
generated register header, identification, register access, forcewake, the pcode mailbox, clocks, topology fuses with the steering
targets, the compute slice assignment, local and stolen memory). Pass 2 did B3, B4, E3, E9, E10, F1 and F7 (MCR steering, saved
register lists and whitelist slots, the GGTT, PAT, MOCS, the generated packet tables of the Commands companion with the MI,
`MI_MATH`, `PIPE_CONTROL` and copy-engine encoders). Pass 3 did C5, C7, E4, E6, E7, E8, E11 and J1 to J3 (engine defaults and the
idle-delay workarounds, the workaround-tied GT steps, the per-process page tables with their own walker, the page-reclaim list and
pool, cached page tables, the access-counter decode, the TD and L2 flushes, the interrupt reset, enables and handler), plus the
predicates of the device and GT workarounds of 16.1 and 16.2 that those sections use (part of L2). Pass 4 did L1, F2, F3, F5 and F6
(the generated workaround, tuning and whitelist tables evaluated into the lists, the context buffer layout, the image skeletons and
creation values of every class, the indirect ring state page, the descriptor, the ring prologue, the sequence buffer, every per-job ring
form with the migration job and the fake watchdog) and the batches of F4 (the workaround batch, the default-image job with its
read-modify-writes and the 3D state of 14019789679). Pass 5 did D1 to D5 (the UcPlatform of each GT for the wave 1 GuC/HuC/GSC
library, the files and minimum versions of 8.1, the GuC workaround KLVs and the multi-queue switch of 8.2 checked row by row against
IntelUc, the GuC reset of 8.3 through IntelUc's loader on a per-GT register view, the GSC-load wells of 8.4, Battlemage late binding),
J4 (hardware errors), K2 (RC6 and power gating), K5 (the driver's FLR), K8 (the on-card flash) and the full GT reset of 15.4 step 3.
Pass 6 did K6 (survivability mode at boot and at run time), K9 (the I2C controller and the AMC alert) and the device side of K1
(capabilities, the ring-frequency table, the platform rules as values; the SLPC limits themselves wait for D6). The unit check passes
(29 sources, 0 warnings on both architectures, 21 tests).

Independent review after pass 6: the unit check (`--clean`) passes; over 60 register offsets, fields and constants of 6.5, 9.2, 14.1,
15.1, 15.2, 15.5, 15.6, 15.9 and the Registers companion were compared with the code and agree; the survivability and I2C threaded
tests also pass under `-fsanitize=thread` (built by hand in `build/hosttmp/xe2-tsan`). One change: an I2C interrupt whose SMBus status
reads 0 now re-enables INTx too (15.9: "anything else re-enables INTx"), where it had left INTx disabled. The unit is not complete:
the unticked items below are implementable from the document and still missing. K7 also needs the reply layouts of pcode commands
0x25, 0x7C and 0x7D, which the document does not give (gap "Thermal and monitoring").

Rework after the review, pass 1: C1, C2, D6 and E5 are done. `IntelXe2Device` runs 7.1 steps 1 to 22 with an undo for every step
(survivability at step 5, `GU_CNTL` bit 7, identification, GGTT with its scratch page, flat CCS and memory probes, the GTs, `FUSE2`
bit 2); `IntelXe2Gt` runs 7.1 step 11 and 7.2 steps 1 to 20 for one GT, the restart sequence after a reset or resume, and owns the
GT's `UcGuc` as its `IUcGucOwner` (ADS engines and register lists, golden sizes, the GuC's hardware configuration for the steering
targets, the GT reset of 15.4 steps 1 to 4 and step 5's reload, event routing, a worker for the GuC's reset, log and GSC requests,
wedging); `IntelXe2Tlb` sends the requests of 9.4 through each GT's GuC with tickets and waits, and is the GGTT's GuC-TLB path;
`IntelXe2UcGgtt` and `IntelXe2UcForcewake` give the GuC library its memory and wells. The jobs the GT needs from submission (golden
images, the migration context, re-registration) go through `IXe2GtClient`, which the submission backend (F9) will implement. The unit
check passes (33 sources, 0 warnings on both architectures, 25 tests).

Rework after the review, pass 2: E12, G2, G3 and G4 are done. `IntelXe2Migrate` builds the private migration VM of 9.8 (local memory
identity-mapped at 256 GiB, 48 reserved level-0 tables that `IntelXe2PageTable::reserve_tables` pins, the tables mapped into the VM
themselves, a zeroed CCS source) and the two batches of one migration job (window entries in `MI_STORE_DATA_IMM` of at most 0x1FE
qwords, then `MEM_COPY`, `MEM_SET` and the CCS save, restore and clear of 10.7); the test runs the update batch through a command-streamer
model over the walker model. `IntelXe2Surface` lays surfaces out as 11.1 does (tiling and alignment tables, the Tile4 and Tile64
swizzles and the mip-tail table generated by `generate_surface_tables.py`, the mip-tail start rules, placement, QPitch, the
surface-state fields, the multisample layouts, HiZ and MCS); `IntelXe2RenderState` has `RESOURCE_BARRIER` with Mesa's rules and
workaround 18037648410, the URB limits, the prefetch padding and the VRT register blocks. The unit check passes (36 sources, 0
warnings on both architectures, 28 tests).

## Checklist

In bring-up order. Section numbers are those of Xe2Xe3.md. An item is ticked only when the document's behaviour is implemented in full,
covered by a host test (exact register sequences, every timeout, all-ones devices, failure paths, truncation and bit flips for parsers)
and listed in `Driver.unit`.

### A. Identification (1, 3.1, 4, 5)

- [x] A1 `generate_registers.py`: `IntelXe2Registers.hpp` from Xe2Xe3.Registers.md (every plain, engine-relative and indexed register
      with its fields and named values, the constants; complex macro forms reported and skipped).
- [x] A2 Platforms and PCI IDs (1.2): every device ID with its platform and subplatform (Battlemage G21), the class rule (VGA class,
      Crescent Island by ID alone), the IDs bound only when forced (Crescent Island, Nova Lake P), Mesa's extra 0xE215 refused.
- [x] A3 Per-platform properties (1.5) and Mesa's view (1.6: `verx10`, ray tracing per device ID, prefetch padding, shared-local-memory
      limits, compute work-group thread limit, shader-compiler stepping from the PCI revision).
- [x] A4 IP versions (1.3): `GMD_ID` of both GTs decoded, the graphics and media version tables with names and features (indirect ring
      state, uncorrectable-error reporting, multi-queue, no render engine, no access counters, eight copy engines), steppings, the Nova
      Lake P platform stepping from the PCI revision, the display `GMD_ID` at 0x510A0, the Xe2 base features (1.4).
- [x] A5 Engines (3.1): the engine table (class, instance, MMIO base, GT, forcewake domain), the class numbers for hardware, GuC and the
      user interface, the IP's engine list per version (bcs0 and bcs8 only before 35, no rcs0 on 35.11).
- [x] A6 The `IntelMemDevice` for the wave 1 units (platform, versions, revision).

### B. Register access (6)

- [x] B1 Plain access (6.1): the media GT displacement, the 64-bit read rule (upper, lower, upper; at most 5 tries), the back-off poll
      (10 us doubling, capped at 100 ms and at the time left, one last read), the atomic poll, workaround 15015404425 (four dummy writes of
      0 to 0x130030 before every read on Lunar Lake and on Panther Lake below media B0).
- [x] B2 Forcewake (6.2) through `IntelMemForcewake`: the Xe2 request/acknowledge pairs of both GTs, wake with the 50 ms timeout,
      release, reference counts, all-ones means dead; the domain of each engine.
- [x] B3 Steering (6.3): range tables for 20.xx/30.xx, 35.10, 35.11 and the media GT checked against `IntelMemMcr`'s tables (or own
      tables where they differ), the semaphore protocol (10 us, proceed on timeout), steered read, multicast and unicast write, the
      multicast resting state; `CS_MMIO_GROUP_INSTANCE_SELECT` encoding. (The steering *targets* are done in C4.)
- [x] B4 Saved register lists (6.4): GT, engine and context lists of (register, clear, set, read-back mask), applied as masked writes or
      read-modify-write through steering, re-applied after reset and resume; whitelist slots of `RING_FORCE_TO_NONPRIV(i)` (access mode in
      bits 29:28, range bits, unused slots = `RING_NOPID`).
- [x] B5 Pcode mailbox (6.5): busy check, data words, command word, 10 ms default wait, the error codes, the request-and-wait loop (1 ms
      tries, 10 us doubling pause, 3 ms base, the 50 ms busy-wait retry), the discrete ready wait (0x7E, 180 s), `PCODE_SCRATCH(0)`
      decode (boot status, breadcrumb version, FDO mode, history/overflow/auxiliary flags; 15.6), `BMG_PCIE_CAP`.

### C. Initialization (7)

- [x] C1 Device bring-up order (7.1 steps 1 to 22) as an orchestrator with an undo for each step; discrete pcode wait and survivability
      decision (step 5), `GU_CNTL` bit 7 (step 6), pre-production detection (`FUSE2` bit 2, step 22). (`IntelXe2Device`; enabling the
      PCI function, mapping the BARs and installing the interrupt line are M1's, the display probe of step 8 H1's, the memory managers
      of step 16 F9's, the SoC remapper and system controller of step 17 J5/J7's, the optional parts of step 21 M1's: see the gaps.)
- [x] C2 GT initialisation (7.2 steps 1 to 20) and the restart sequence after a reset or a resume that lost state. (`IntelXe2Gt`;
      steps 17 and 19 call the submission backend through `IXe2GtClient`; step 16 does not apply without page faults.)
- [x] C3 Clocks (7.3): `RPM_CONFIG0` crystal and shift, the reference clock in Hz, the timestamp base per crystal (integer units),
      invalid codes.
- [x] C4 Topology (7.4): Xe-core masks per version (three or four words), EU mask, L3 bank mask per version (20, 30, 35; none on the
      media GT of 30+), engines from the fuses (vcs, vecs, ccs, bcs1 to bcs8 from 35, rcs0, gsccs0), and the steering targets of 6.3
      (Xe-core, L3 bank, node, SQIDI/PSMI, GPMXMT, instance 0, GAM1) with n from the GuC table or 4.
- [x] C5 Engine defaults (7.5): `RING_CMD_CCTL` MOCS overrides, `RING_HWSTAM`, `GFX_MODE` (bit 3, bit 13 with MSI-X), `CSFE_CHICKEN1`
      from 20.01, `RCU_MODE` once; timing defaults; the idle-delay adjustment of workarounds 16023105232 and 14025941587.
- [x] C6 Compute slice assignment (7.6): `CCS_MODE` from the fused compute engines and k, the divisibility rule, `RCU_MODE` fixed slice
      mode before 35.
- [x] C7 The GT steps tied to workarounds (7.2 steps 4, 5, 9, 10): 16023588340 (`CG_DIS_CNTLBUS`, `XEHPC_L3CLOS_MASK(3)`, cleared at
      unload and suspend), one-way coherency for compressed pages (30+ with flat CCS), `XEHP_FUSE4` bit 20 (thread-group preemption),
      14026539277 (`L2COMPUTESIDECTRL`). (`XEHP_FUSE4` bit 20 is decoded by C4's topology; the steps run from C2's sequence.)

### D. Firmware (8)

- [x] D1 Firmware files and minimum versions per platform (8.1), the same GuC image on both GTs, HuC and GSC on the media GT.
      (`uc_platform()` fills IntelUc's UcPlatform per GT; `firmware_files()`, `check_guc_release()`; the test checks IntelUc's
      candidates for every platform and GT against the table.)
- [x] D2 The GuC workaround KLVs of 8.2 and the multi-queue feature key, from the IP versions and the GuC version (against `IntelUc`'s
      KLV builder; the predicates are this unit's), workaround 16023683509. (The 8.2 table is written out in the test and compared
      with IntelUc's list for every graphics and media IP, four steppings each, nine GuC releases, PSMI and multi-queue on and off, both
      GTs: over 10000 combinations, no difference; the boot-parameter forms of 16023683509 and of multi-queue below 70.66 likewise.)
- [x] D3 GuC reset with workaround 14025883347 (8.3): quiesce, then `GDRST` bit 3 with the 5 ms poll. (IntelUc's `UcLoader::reset_guc`
      on `IntelXe2GtRegisters`, the per-GT view; tested on both GTs of every platform against the GuC model: order, skips, both
      logged-only time-outs, the `GDRST` time-out, a dead device.)
- [x] D4 GSC firmware load with all primary-GT wells held (workaround 14018094691, 8.4). (`IntelXe2GscLoadHold`.)
- [x] D5 Battlemage late binding (8.5): fan count from pcode (0x7D/4), the file name, the 4 KiB limit, the `$FPT`/`$CPD`/manifest version
      parse (through `IntelUcLateBind` where it already parses), the MEI framing v1/v2 (8.5.1) behind `IUcLateBindMei`.
      (`IntelXe2LateBind`: the pcode adapter, the capability word, the suspend wait and the D3cold re-push. The MEI client itself is
      integration request R1.)
- [x] D6 One `UcGuc` per GT with this unit's `IUcGucOwner` (engine discovery, golden sizes, the ADS register lists, GT reset, context
      re-registration, event routing). (`IntelXe2Gt`; re-registration and submission events are handed to `IXe2GtClient`, the GSC load
      waits for `attach_gsc()` from the GSC engine's owner.)

### E. Memory (9)

- [x] E1 Local memory (9.1): `SG_TILE_ADDR_RANGE(t)`, the flat-CCS base from `XE2_FLAT_CCS_BASE_RANGE_LOWER/UPPER` times the node count,
      rounded to 4 KiB, the `GSMBASE` check (a violation is a firmware error here), the usable size without flat CCS, small BAR.
- [x] E2 Stolen memory (9.1): WOPCM size codes, discrete DSM (`DSMBASE`, tile size, 1 MiB rounding, BAR 2 reach), integrated (`GGC` GTT
      code 3 and size codes, DSM at 8 MiB, usable size, workaround 14019821291 with `GSCPSMI_BASE`, BAR 2 fit).
- [x] E3 GGTT (9.2): entry encoding (present, device memory, VF, address, PAT bits 52/53, PAT 0 to 3 only), BAR 0 + 8 MiB, usable range
      WOPCM to 0xFEE00000, scratch fill with write-back PAT, invalidation (`VF_CAP_REG`, then GuC TLB or `PVC_GUC_TLB_INV_DESC1/0`),
      workaround 22019338487 (dummy `GMD_ID` write every 1100 / 63 entries).
- [x] E4 Per-process page tables (9.3): the leaf and table entry formats, five levels, huge pages, 64 KiB groups and compact tables,
      null entries and scratch tables. (Built on the unit's own walker, not a `PageTableBuilder` format: see the open gaps.)
- [x] E5 TLB invalidation requests (9.4): the operation word, the GuC-TLB, full and range forms, range normalisation (power of two,
      alignment, the 16 MiB rule), the "no sequence number" value, context-based invalidation rules. (`IntelXe2Tlb` over IntelUc's
      `UcTlbInvalidator` on each GT's CT channel, with the page-reclaim pair of 9.4.1; it is the GGTT's `IXe2GucTlb`.)
- [x] E6 Page-reclaim list (9.4.1, Nova Lake P): entry encoding, the 511 limit, the abandon rules, the 1 MiB pool. (Sending the list
      with `PAGE_RECLAMATION` is a GuC action and goes with E5/F9.)
- [x] E7 Cached page tables (9.4.2) and workaround 16029380221.
- [x] E8 Access-counter descriptor decode (9.4.3).
- [x] E9 PAT (9.5): the tables for 20.xx/30.xx (28 entries on 20.01), 35.10, 35.11, the special entries per GT and part, programming on
      both GTs, the driver's indices, the user PAT index rules.
- [x] E10 MOCS (9.6): the table per platform, the driver's uncached and write-back indices, programming on both GTs.
- [x] E11 Cache flushes (9.7): `VF_CAP_REG` serialising write, TD flush (300 us), L2 flush with workaround 16023588340 (1 ms, shared
      lock), the frequency cap around the TD flush.
- [x] E12 Kernel copies and clears (9.8): the migration VM (identity map at 256 GiB, 48 reserved table pages), 8 MiB / 4 MiB chunks,
      the PTE update batch, the copy and clear command choice. (`IntelXe2Migrate`; the batches go into a ring through
      `emit_migration_job` of F6. Submitting them, and choosing the PAT indices per buffer, is F9's.)

### F. Submission (10)

- [x] F1 Command encoders (10.1): the MI commands with their flags, `MI_MATH` ALU words, `PIPE_CONTROL` with every bit.
- [x] F2 Context memory layout (10.2): ring, per-process status page offsets, image sizes per class and version, indirect ring state,
      indirect context and workaround batch pages; the sequence-number buffer.
- [x] F3 Context image (10.3): the `MI_LOAD_REGISTER_IMM` skeletons of every class, the values at creation, the memory-interrupt and
      queue-timestamp positions, the context descriptor, the first ring content (and the state-cache-fix property).
- [ ] F4 Workaround batch and default image (10.4), with the RMW job of `MI_MATH` and workaround 14019789679. Pass 4: both batches
      are built and tested (`write_wa_batch`, `emit_default_image_job`, `emit_explicit_3d_state`). Still to come: running the job on
      each class's first engine and keeping the image as the class's golden one, which needs the submission backend (F9).
- [x] F5 Indirect ring state page (10.5) and when it may be used.
- [x] F6 Per-job ring contents (10.6) for render/compute, video, copy/GSC, migration jobs, the fake watchdog.
- [x] F7 Copy-engine commands (10.7): `XY_FAST_COLOR_BLT`, `XY_FAST_COPY_BLT` (Y-type bits), `MEM_COPY` mode choice, `MEM_SET`,
      `XY_CTRL_SURF_COPY_BLT`.
- [ ] F8 Multi-queue (10.8).
- [ ] F9 GuC submission backend over `IntelUc` (context registration, tail updates, sequence numbers, user interrupts, bans), and the
      `IIntelMemXeBackend` of `IntelMem` (objects, VMs, exec queues, jobs).

### G. Rendering and compute (11)

- [ ] G1 Start-of-context state (11.2) per engine class, `STATE_SYSTEM_MEM_FENCE_ADDRESS`, `MI_MEM_FENCE`.
- [x] G2 Surface layout (11.1): tiling rules, Tile4 and Tile64 swizzles, mip tails and the start-level rule, miplevel placement, QPitch,
      alignment fields, multisample layouts, HiZ and MCS sizing. (`IntelXe2Surface`, tables generated by `generate_surface_tables.py`;
      X tiling is refused with `NoAlignment`, see the gaps.)
- [x] G3 `RESOURCE_BARRIER` encoding and Mesa's selection rules (workaround 18037648410). (`IntelXe2RenderState`)
- [x] G4 VRT register blocks (11.6), URB limits (11.5), prefetch padding. (`IntelXe2RenderState`; the field positions are checked
      against the generated xe3 packets.)
- [ ] G5 Xe3 and Xe3P state differences (11.3, 11.4).
- [ ] G6 `graphics_device()`: an `IGraphicsDevice` over the engines with the ExecutionUnitIsa backend.

### H. Display (12)

- [ ] H1 The display engine through DisplaySkylakeAndLater; compressed scanout rules (12.1); the TD flush before a discrete flip; the
      Lunar Lake console-framebuffer rule.

### I. Video and other engines (13)

- [ ] I1 Video decode and enhancement engines, HuC, parallel submission, media power wells (13).
- [ ] I2 Video codec sequences of 13.1 (VVC long format, AQM, AV1 film grain and 4:4:4) and `video_codec()`.
- [ ] I3 OA units, formats, stream open/read/close, per-context counters, configuration whitelist (13.2).
- [ ] I4 EU stall sampling (13.3).

### J. Interrupts (14)

- [x] J1 Reset and install (14.2). (Registering the handler with the OS is M1's, the display interrupts H1's.)
- [x] J2 Engine and GuC interrupt enables (14.3).
- [x] J3 The handler (14.4): master, tile, GT words, the selector/identity handshake, dispatch by class and instance. (The sources of
      step 5 are handed to the sink: hardware errors J4, MERT J7, display H1.)
- [x] J4 Hardware errors (14.5.1 to 14.5.4): `DEV_ERR_STAT`, the CSC errors, the GT and SoC trees, the scan at load.
      (`IntelXe2HwError`; the runtime-survivability work a CSC error asks for goes to `IXe2HwErrorSink`, carried out by K6.)
- [ ] J5 RAS counters and the Crescent Island system-controller path (14.5.5, 14.5.6).
- [ ] J6 Memory-based interrupt pages (14.6) with `IntelUcMemirq`.
- [ ] J7 SoC remapper, Battlemage PMT telemetry, device UID, MERT errors and LMTT invalidation (14.7).

### K. Power, reset (15)

- [ ] K1 Frequency (15.1): capabilities, the ring-frequency table, SLPC limits, the 1200 MHz minimum, the 22019338487 caps. Pass 6:
      `IntelXe2Frequency` reads the capabilities and the actual frequency of both GTs, sends the ring-frequency table, and gives the
      floor, the start-up clamps and the GGTT-restore caps as values. Still to come: applying them through IntelUc's `UcSlpc`, which
      needs the GuC transport of D6.
- [x] K2 RC6 and power gating (15.2). (`IntelXe2Power`: GuC RC6 through `IXe2GucRc`, the take-back, the manual enable, C-state and
      residency, `POWERGATE_ENABLE` per GT with 14020316580, its status. When each runs is C2's and K3's.)
- [ ] K3 Suspend and resume (15.3), runtime suspend. Rework pass 1: the GT and device parts of system suspend and resume without a
      power loss (GuC stopped and reloaded, power gating, `CG_DIS_CNTLBUS`, the restart sequence, interrupts). Still to come: the
      GGTT restore after D3cold (the device refuses that resume and is re-probed), runtime suspend, memory eviction with F9.
- [ ] K4 GT reset and hang recovery (15.4), wedging. Pass 5: step 3 (`gt_full_reset`, `GDRST` bit 0, 5 ms). Rework pass 1: steps 1
      to 5 through `IntelXe2Gt` (`reset()`, and the GuC's reset requests on the GT's worker) and wedging of a GT whose reset fails.
      Still to come: engine hang detection and the per-context reset of the GuC backend (F9).
- [x] K5 Function-level reset through the driver (15.5). (`function_level_reset`, against the FLR model.)
- [x] K6 Survivability mode (15.6). (`IntelXe2Survivability`: the boot check of 7.1 step 5 with the decision of 15.6, what may run
      in each state, the change to runtime survivability from a CSC error (`IXe2HwErrorSink`) or a Crescent Island RAS report, the
      wedge with vendor-specific recovery. The RAS report itself is J5's.)
- [ ] K7 Thermal and monitoring through pcode (15.7).
- [x] K8 On-card flash (15.8). (`IntelXe2Nvm` against `tests/FakeIntelXe2Nvm.hpp`; handing the regions to a storage interface is M1's.)
- [x] K9 I2C controller and the AMC alert (15.9). (`IntelXe2I2c`: endpoint record, config-space power, interrupt reset and enable,
      the handler, the register rules for the shared `DesignWareI2c`, the AMC request and reply with the wedge. Registering the bus
      and the controller with the OS is M1's; the bus speed is gap R2.)

### L. Workarounds (16)

- [x] L1 Generated workaround, tuning and whitelist tables from Xe2Xe3.Workarounds.md with their conditions, evaluated per GT and engine
      into the lists of B4.
- [ ] L2 Device-level workarounds (16.1) and the sequence workarounds of 16.2 not covered by their sections. Pass 3: the predicates
      (`IntelXe2Quirks`: device workarounds 15015404425, 22019338487 display, 14022085890, 14026539277, the Crescent Island MERT ones;
      GT workarounds of both GTs by graphics or media version and stepping) and the sequences of C5, C7, E7, E11. Still to come: the
      rest of the sequences with their sections (D2 to D4, F4, K1).

### M. Upper interfaces and registration

- [ ] M1 `IntelXe2Registration.cpp`: the PCI matches of A2, the factory, the instance (start, stop, suspend, resume, status).
- [ ] M2 `probe()` (`IGpuProbe`): name, VRAM, temperature.
- [ ] M3 `display()` / `panel()` through the display unit.
- [ ] M4 `shader_backend()` (ExecutionUnitIsa) and `graphics_device()` (G6).
- [ ] M5 The xe user interface (17) through `IntelMem`'s `IntelMemXeDevice` with this unit's backend.

### N. Device models

- [ ] N1 `tests/FakeIntelXe2Device.hpp`: a BAR 0 model of both GTs written from the document, with an assumptions block. Started in
      pass 1 (forcewake wells with immediate, delayed and missing acknowledges, `GMD_ID`, the pcode mailbox); still to come with their
      items: interrupts, GuC status, GDRST. Pass 2 added the steering semaphore and selector with replicated registers read per
      group/instance (protocol errors counted), and the GGTT as 8-byte registers. Pass 3 added the interrupt registers (GT words,
      selector/identity handshake with delayed and never-valid identities, master and tile words) and the separate page-table walker
      `tests/FakeIntelXe2PageWalker.hpp` (9.3, with its own assumptions block). Pass 5 added the GuC status, boot hash, idle-flow and
      `GDRST` model of each GT (8.3) and the FLR registers (15.5), and the separate flash model `tests/FakeIntelXe2Nvm.hpp` (15.8).

## Parts

| Section of the document | File | Host test | State |
|---|---|---|---|
| Registers companion | `generate_registers.py`, `IntelXe2Registers.hpp` | IntelXe2PlatformTest (spot checks of generated values) | complete |
| 1.1 to 1.6, 3.1 identification, engines | `IntelXe2Platform.hpp/.cpp` | IntelXe2PlatformTest | complete |
| 6.1 plain access, 15015404425 | `IntelXe2Mmio.hpp/.cpp` | IntelXe2MmioTest (threads) | complete against the register model |
| 6.2 forcewake | `IntelXe2Forcewake.hpp/.cpp` over `IntelMemForcewake` | IntelXe2MmioTest | complete against the register model |
| 6.5 pcode, 15.6 scratch decode | `IntelXe2Pcode.hpp/.cpp` | IntelXe2PcodeTest (threads) | complete against a pcode model |
| 7.3 clocks, 7.4 topology, 6.3 steering targets, 7.6 compute slices | `IntelXe2Topology.hpp/.cpp` | IntelXe2TopologyTest | complete |
| 9.1 local and stolen memory | `IntelXe2Memory.hpp/.cpp` | IntelXe2MemoryTest | complete against the register model |
| 6.3 steering protocol and range tables | `IntelXe2Steering.hpp/.cpp` (tables of `IntelMemSteeringTables.hpp`, checked against 6.3) | IntelXe2SteeringTest (threads) | complete against the register model |
| 6.4 saved register lists, `RING_FORCE_TO_NONPRIV` | `IntelXe2RegisterList.hpp/.cpp` | IntelXe2SteeringTest | complete; the lists' contents come with L1 |
| 9.5 PAT, 9.6 MOCS | `generate_cache_tables.py`, `IntelXe2CacheTables.hpp`, `IntelXe2Cache.hpp/.cpp` | IntelXe2CacheTest | complete against the register model |
| 9.2 GGTT | `IntelXe2Ggtt.hpp/.cpp` | IntelXe2GgttTest (threads) | complete against the register model |
| Commands companion | `generate_commands.py`, `IntelXe2CommandTables.hpp` (283 Xe2, 11 Xe3, 21 Xe3P packets) | IntelXe2CommandsTest (cross-checks against 10.1) | complete |
| 10.1 MI, `MI_MATH`, `PIPE_CONTROL`; 10.7 copy commands | `IntelXe2Commands.hpp/.cpp` | IntelXe2CommandsTest | complete |
| 16.1, 16.2 predicates | `IntelXe2Quirks.hpp/.cpp` | IntelXe2GtSetupTest | predicates complete; sequences with their sections |
| 7.5 engine defaults, timeouts, idle delay | `IntelXe2EngineSetup.hpp/.cpp` | IntelXe2GtSetupTest | complete against the register model |
| 7.2 steps 4, 5, 10 and the undo | `IntelXe2GtSteps.hpp/.cpp` | IntelXe2GtSetupTest | complete against the steering model |
| 9.7 flushes | `IntelXe2Flush.hpp/.cpp` | IntelXe2GtSetupTest (threads) | complete against the register model |
| 9.3 page tables, 9.4.2 | `IntelXe2PageTable.hpp/.cpp` | IntelXe2PageTableTest (walker model, every allocation failure) | complete |
| 9.4.1 reclaim list and pool | `IntelXe2PageReclaim.hpp/.cpp` | IntelXe2PageTableTest (threads) | complete; the GuC action with E5/F9 |
| 9.4.3 access counters | `IntelXe2AccessCounter.hpp/.cpp` | IntelXe2PageTableTest (truncation, every bit flip) | complete |
| 14.1 to 14.4 interrupts | `IntelXe2Interrupts.hpp/.cpp` | IntelXe2InterruptsTest (threads) | complete against the interrupt model |
| Workarounds companion, 16 | `generate_workarounds.py`, `IntelXe2WorkaroundTables.hpp` (81 rules), `IntelXe2Workarounds.hpp/.cpp` | IntelXe2WorkaroundsTest (threads, applied against the steering model) | complete; device-level sequences with their sections (L2) |
| 10.2, 10.3, 10.5 contexts; 10.4 workaround batch | `IntelXe2Context.hpp/.cpp` | IntelXe2ContextTest | complete |
| 10.6 job forms; 10.4 default-image job | `IntelXe2Jobs.hpp/.cpp` | IntelXe2ContextTest (steering model for replicated reads) | complete; submitting them is F9 |
| 8.1 to 8.5 firmware | `IntelXe2Firmware.hpp/.cpp`, `IntelXe2GtRegisters` in `IntelXe2Mmio.hpp` | IntelXe2FirmwareTest (threads) | complete; one `UcGuc` per GT is D6 |
| 14.5.1 to 14.5.4 hardware errors | `IntelXe2HwError.hpp/.cpp` | IntelXe2HwErrorTest (threads) | complete against the register model |
| 15.2 RC6 and power gating, 15.4 step 3, 15.5 FLR | `IntelXe2Power.hpp/.cpp` | IntelXe2PowerTest | complete against the register model |
| 15.8 on-card flash | `IntelXe2Nvm.hpp/.cpp` | IntelXe2NvmTest (threads, bit flips of the descriptor) | complete against the flash model |
| 15.6 survivability | `IntelXe2Survivability.hpp/.cpp` | IntelXe2SurvivabilityTest (threads) | complete against the pcode model |
| 15.9 I2C and AMC | `IntelXe2I2c.hpp/.cpp` (over `Bus/I2c/DesignWareI2c`) | IntelXe2I2cTest (threads, truncation and bit flips of the reply, a DesignWare model) | complete against the register model; bus speed R2 |
| 15.1 frequency (device side) | `IntelXe2Frequency.hpp/.cpp` | IntelXe2FrequencyTest | complete; SLPC through IntelUc with D6 |
| 9.4 TLB invalidation through the GuC | `IntelXe2Tlb.hpp/.cpp` | IntelXe2TlbTest (threads, CT model) | complete against the CT model |
| The GuC library's memory and wells | `IntelXe2Uc.hpp/.cpp` | IntelXe2UcTest (threads, every allocation failure) | complete against the register model |
| 7.1 step 11, 7.2, 15.3/15.4 per GT, the GuC owner | `IntelXe2Gt.hpp/.cpp` | IntelXe2GtTest (GuC, CT and device models joined) | complete; jobs through `IXe2GtClient` (F9) |
| 7.1 device bring-up | `IntelXe2Device.hpp/.cpp` | IntelXe2DeviceTest (both GTs with two GuC models) | complete; see gaps for steps 1, 8, 16, 17, 21 |
| 9.8 kernel copies and clears; reserved tables of 9.3 | `IntelXe2Migrate.hpp/.cpp`, `IntelXe2PageTable::reserve_tables` | IntelXe2MigrateTest (walker model, a command-streamer model running the update batch, every allocation failure, every batch size too small) | complete; submission is F9 |
| 11.1 surface layout | `generate_surface_tables.py`, `IntelXe2SurfaceTables.hpp`, `IntelXe2Surface.hpp/.cpp` | IntelXe2SurfaceTest (every swizzle a permutation, table cells, bit flips of the description) | complete; X tiling and deep 3D Tile64 see gaps |
| 11.1 `RESOURCE_BARRIER`, 11.5 URB, 11.6 prefetch and VRT | `IntelXe2RenderState.hpp/.cpp` | IntelXe2RenderStateTest (fields against the generated packets) | complete |
| everything else | | | not started (checklist) |

## Never run on hardware

Nothing of this unit has run on an Intel GPU, and no QEMU machine models one. Every part is checked against register models written
from the document. No kernel image reaches the unit yet: it has no registration line until M1, and it is not in `Units.list`.

## Open gaps

| Gap | Cause |
|---|---|
| Migration VM layout | 9.8 fixes the identity map (256 GiB) and the 48 reserved tables but not where the rest sits. The unit maps the reserved tables themselves at 1 GiB (so the update batch writes them through the VM with `MI_STORE_DATA_IMM`, the batch itself running from the GGTT), a zeroed 8 KiB CCS source at 1 GiB + 1 MiB, and the window the tables map at 2 GiB, split into source (20 tables), destination (20) and CCS data (8). Where Linux keeps them was not looked up. |
| Migration identity map pages | 9.8 says "1 GiB (or 2 MiB) entries" without the rule; the unit maps with the largest pages that fit (1 GiB, then 2 MiB, then smaller for a size that is not 2 MiB aligned). The tables live in system memory (`DmaBuffer`), not in local memory. |
| CCS clear | 9.8 allows "a CCS copy from a zeroed source or, with the indirect access type, a write of zeros"; the unit always copies from its zeroed direct source to the indirect destination (the form 10.7 gives). |
| Linear row pitch | 11.1 gives no row-pitch alignment for linear surfaces beyond the image alignment (128 bytes across); the unit uses that. |
| X tiling layout | 11.1 allows X tiling for 2D (legacy display) but gives neither its tile nor its alignment; `tile_extent` and `image_alignment` refuse it (`NoAlignment`) rather than use undocumented values. |
| 3D Tile64 deeper than one tile | 11.1 says the depth coordinate enters the swizzle; it does not say how depth beyond one tile's r extent is laid out. The unit treats each tile-deep group of depth slices as an array slice of `array pitch` rows (QPitch rounded up to the tile height, as step 3 asks for tiled 3D surfaces). |
| Barrier stage rule order | 11.1 lists "drop geometry when colour is signalled" before "replace pixel by colour when GPGPU is signalled"; the unit applies them in that order, so geometry survives a signal of GPGPU, pixel and geometry. Mesa's order was not looked up. |
| Nova Lake S: which device IDs report graphics 30.04 and which 30.05 | Not stated by any source (document 19.4); the unit reads `GMD_ID` and treats both alike, as the document says. |
| Forcewake protocol | `IntelMemForcewake` (wave 1) waits for the acknowledge to read clear before it requests, and tries the gen 9 fallback bit on a timeout; Xe2Xe3.md 6.2 only requests and polls. The extra steps do not change a successful wake (the acknowledge is clear while the well is not requested) and only run when the wake would otherwise have failed; the unit uses the shared class rather than a second protocol. |
| Atomic poll | 6.1 says the atomic variant "busy-waits instead of sleeping". The unit uses the same back-off through `ITimeSource::delay_us`, which spins below 50 us in the kernel; a longer step may sleep there. Callers in interrupt context poll with steps of at most 10 us (`poll_atomic` caps each step at 10 us). |
| Timestamp base | 7.3 gives 83.333, 52.083 and 80 ns. The kernel has no floating point on AArch64: the unit stores them in picoseconds (83333, 52083, 80000) and converts with integers. |
| Pcode reply-loop busy retry | 6.5 says Linux retries the request-and-wait loop for 50 ms "busy-waiting with preemption disabled"; the unit runs the second loop through `ITimeSource` with 10 us steps (no preemption control exists for a unit). |
| `GSMBASE` check | Linux only asserts that the flat-CCS area lies below `GSMBASE`; the document says a new driver should treat a violation as a firmware error, which the unit does (`probe_local_memory` returns `FirmwareError`). |
| Workaround 15015404425 on Wildcat Lake | 6.1 names Lunar Lake and Panther Lake; 1.1 says Wildcat Lake is handled as Panther Lake, so the unit applies the dummy writes to Wildcat Lake below media B0 too (harmless writes to a dummy register). Whether Linux's platform check includes it is not stated. |
| Discrete ready wait pause | 6.5 gives the 180 s bound for command 0x7E but not the pause between tries; the unit uses the request loop's pause (10 us doubling), capped at the 100 ms poll step of 6.1. |
| Postcode history | 15.6 says word 1 holds "eight 8-bit postcodes", which a 32-bit word cannot; the unit decodes four from word 1 (newest in the low byte) and keeps the overflow word (2) raw. |
| Steered reads in the memory probe | `probe_local_memory` reads the flat-CCS range (0x8800, an instance-0 register of 6.3) through `IXe2SteeredRead`, implemented by `IntelXe2Steering` since pass 2. |
| Steering resting state | 6.3 asks for the multicast selector value at rest; the unit writes it at `init` under the semaphore (the semaphore is taken for every selector change, including the first). |
| MOCS on the media GT | `0x384000` lies in a media instance-0 range of 6.3, so the media table is written through the steering object like the primary one (a multicast write). |
| PAT 35.10 ATS entry | 9.5 lists the ATS value for 20/30 and 35.11 only; 35.10 is taken to use the 20/30 value 0x0F. |
| User PAT indices | 9.5 does not say whether an index below the table size that the table does not list may be bound; the unit checks every index below the count (`OutOfRange` above it) with the coherency and compression rules of 9.5, so an unlisted entry is judged by the value programmed into it. |
| Workaround 22019338487 on two GTs | When both the graphics and the media condition hold the unit counts against the primary GT's 1100 (one counter per GGTT, the stricter media value is used only when the media GT alone is affected). No listed part has both. |
| Saved list fast path | An entry whose clear mask is all ones is written without a read (nothing of the old value survives); verification still reads it back. |
| Whitelist merging | Two requests for one register merge to read/write access when their access modes differ, keep the larger range, and conflict when one denies and the other allows. |
| GGTT reservations | `reserve` takes a range for the life of the GGTT (`RangeAllocator::reserve` cannot be undone); GGTT contents after a resume that lost them are rewritten by K3, and the frequency caps of workaround 22019338487 during that restore are K1. |
| Per-process page tables (E4) | 9.3 requires the compact 32-entry tables for 64 KiB local-memory pages; `PageTableBuilder` (shared) has one table size per level, so the unit has its own table code (`IntelXe2PageTable`), with tables in a `Hive` of 4 KiB DMA buffers. |
| Compact table choice | 9.3 does not say when a compact table is used rather than 64 KiB groups in a normal table. Resolved from the Linux tree (fact only): a compact table only when the mapping covers the whole 2 MiB range with 64 KiB-aligned local memory; otherwise groups (bit 8) where the aligned 64 KiB block lies wholly inside the mapping. |
| Table-entry bit 11 | Not used on Xe2 table entries (resolved from the Linux tree); the unit never sets it. |
| Null scratch entries | Present, writable, null bit, the write-back PAT index (`null_pat_index`). Linux also sets the device-memory bit on discrete parts; the document does not, so the unit does not. Not tried on hardware. |
| 64 KiB local memory | 9.3 is ambiguous whether local memory must be mapped in 64 KiB units on every part; the unit makes it an option (`require_64k_device`, default off). |
| Reclaim abandon rules | The rules for tables that are skipped or covered whole do not arise: the unit's unmap descends into every table and lists every page (a 1 GiB page abandons the list as unsupported, 512 pages as full). |
| Access-counter region base | 9.4.3 does not state the alignment of the region base; it is not checked. |
| Idle-delay workaround order | 7.5 gives 14025941587 (minimum 5 us) and 16023105232 (below the maximum count); when both apply the unit applies 14025941587 first and 16023105232 wins (resolved from the Linux tree, fact only). |
| TD-flush frequency cap | 9.7 caps the frequency at 2600 MHz around the TD flush under 22019338487 (graphics); that condition holds only on 20.01, where the L2 flush of 16023588340 replaces the TD flush, so no listed part reaches the cap. It is implemented and tested through `IXe2FrequencyCap`; a failure to cap is counted and the flush goes ahead. |
| Interrupt handler concurrency | 14.4 does not say how polling and the interrupt routine share the handler; the selector/identity handshake must not interleave, so one handler runs at a time and a second caller returns at once (the running one handles what is pending). |
| Identity poll | 14.4 says about 100 us at most; the unit polls on `now_us` (never sleeping, interrupt context) and also stops after 4096 reads, so a stopped clock cannot hang it. A source whose identity never becomes valid is counted and dropped; the GT word is still cleared. |
| TLB invalidation requests (E5) | `IntelUc` (GuCHuC, wave 1) already builds the operation word and normalises ranges as 9.4 does; `IntelXe2Tlb` uses it rather than a second copy. |
| TLB done time-out | 9.4 derives the wait for a done message from the transport's queue depth without a value; `IntelXe2Tlb` waits 1 s by default (`kTlbDoneTimeoutUs`, the caller may choose). A GGTT invalidation whose GuC path times out does not fall back to MMIO (the request may still be in flight). |
| GuC blocks in device memory | IntelUc asks for some blocks in `DeviceLocal` memory; `IntelXe2UcGgtt` gives system memory for them on every part until the local-memory manager of F9 exists (correct, but slower for the GuC on discrete parts). `Stolen` blocks come from `IXe2StolenMemory` when one is given. |
| Golden image sizes | 10.2 gives the image size per class; the ADS needs the size with the per-process status page and the register-state size. The unit gives the status page, the image pages (`context_image_pages`) and the indirect ring state page where used, and 4096 bytes of register state (the status page's reading of GuCHuC.md 10.4). Not tried on hardware. |
| ADS engine base | The ADS gets each engine's base as 3.1 lists it (without the media GT displacement): the GuC addresses its own GT's registers. |
| Restart order | 7.2's last paragraph puts MOCS, the engine lists and the compute slices between the upload and the start of the firmware. IntelUc uploads and starts in one call, so the unit programs them before the upload (still before the start, which is what the rule protects). |
| L2FLUSH_OPT, PXP | GuCHuC.md leaves the ADS's `L2FLUSH_OPT` and PXP control to the family; Xe2Xe3.md does not name them, so both are off. |
| Order of 7.2 step 1 | The GuC object is made after the fuses are read (step 2): its `UcPlatform` needs the number of compute engines. Nothing reads the WOPCM layout earlier. |
| Device bring-up: steps the unit does not run | Step 1's PCI enable and bus mastering, step 3's BAR mapping and step 19's handler installation are the registration's (M1, not written); step 8's display probe is the display unit's (H1: only the version expected for the platform is recorded); step 16 probes the regions but the memory managers are the backend's (F9); step 17 runs the error scan only (SoC remapper and system controller are J5/J7); step 21's NVM, I2C, late binding, OA and display are started by M1 and their items. The GGTT is set up before the GTs' early init (step 13 before 11): it needs nothing from them. |
| Stolen memory errors | A stolen-memory probe that fails (invalid WOPCM code, base out of range, does not fit BAR 2) leaves the device without stolen memory, as 9.1 allows; an invalid WOPCM code still fails the GGTT step, since the GuC's floor is unknown then. |
| Resume after D3cold | The GGTT entries are lost with power and the unit keeps no copy of them; `IntelXe2Device::resume(true)` refuses (DeviceStep::Ggtt) and the owner re-probes. Restoring in place is K3's, with the memory backend that owns the objects behind the entries. |
| Survivability and removal | The FLR of 7.1 step 14 runs only for a device that was brought up, not in survivability mode (the device waits for a firmware flash) nor after a failed probe. |
| Workaround rule reading | `generate_workarounds.py` reads the seven tables of the companion (stopping at the user-space part) and resolves each bit name through the Registers companion: the register's own field first, else a unique definition anywhere; it fails on anything it cannot read rather than guessing. A graphics IP condition matches only on the primary GT, a media IP condition only on the media GT, "device whose media IP is" on either; steppings are [from, until). Workarounds are added before tunings. |
| Workaround facts taken from the Linux tree (facts only, no code) | The companion leaves these open: the OA trigger whitelist entries are deny entries and the MERT group's third entry is its tail pointer; the discontiguous Xe-core rule (a group of Xe-cores with a hole below its highest present one); "first render or compute engine" is the lowest-numbered of rcs0 and ccs* present. |
| Context control at creation | 10.3 gives restore inhibit for a fresh image. For a context created from the golden image the unit writes the bit's mask with value 0 (restore the saved state); this is the unit's reading, not a stated value. |
| Context image facts taken from the Linux tree (facts only) | Each skeleton slot holds the register as engine base plus offset (with the engine-relative bit set as 10.3 says); the memory-interrupt `MI_LOAD_REGISTER_MEM` uses three dwords (0x50 to 0x52), and its report-pointer load names two registers, three with MSI-X (`CS_INT_VEC`); indirect ring state is used on the primary GT only; ring sizes from 4 KiB to 2 MiB (powers of two). |
| Workaround 14019789679 packet list | 10.4 names the 3D state to emit but not the packets. The list (50 packets, the order the context saves them) and the vertex-element count (34 elements, 69 dwords) are facts from the Linux tree; the lengths are the Commands companion's. The companion gives `3DSTATE_HS` 8 dwords where Linux emits 9; the unit uses the companion's 8 (not tried on hardware). |
| Migration update batch | 10.6 says the page-table update batch of a migration job starts from the GGTT; Linux starts both batches with the PPGTT bit set. The unit follows the document (`update_batch_ppgtt` false by default, settable). |
| Wildcat Lake in IntelUc | 1.1 says Wildcat Lake is handled as Panther Lake and 8.1 gives it the Panther Lake files; IntelUc's own table lists no file for its `WildcatLake` id. The unit passes Wildcat Lake to IntelUc as `PantherLake`, which gives it the files of 8.1 (and IntelUc's Panther Lake SLPC duty-cycle steps, which Xe2Xe3.md does not mention). |
| GuC minimum version | 8.1 calls 70.53.0 etc. the minimum; IntelUc accepts an older minor of the same major as "below recommended". `check_guc_release()` refuses it (`BelowMinimum`); the owner of D6 applies it to the release IntelUc read. |
| Media sub-IP flags | 1.3 says the `GMD_ID` sub-IP flags are not used by the driver; GuCHuC.md 7.1 step 6.2 uses them on a media GT of version 35 for the page-fault queues. `uc_platform()` passes them from the media `GMD_ID` (`Xe2UcOptions::media_gmd_id`). |
| Late binding: MEI client | The CSC's MEI late-binding client (`IUcLateBindMei`) does not exist in the OS (integration request R1); until it does `IntelXe2LateBind::push` is never given one and the fan table is not sent. |
| Late binding after a failure | IntelUc ends pushing for the boot after any failure; a resume from D3cold then reports NotLoaded rather than retrying (8.5 does not say whether to retry). |
| Hardware errors: SG trees | 14.5.3 and 14.5.4 are walked on a part with RAS counters reporting through the SG unit; no platform of this unit is one (Battlemage only clears, Crescent Island uses the system controller), so the trees run only in the test (mode `Trees`). Whether Battlemage implements the registers is 19.5's open question. |
| Hardware errors at load | 14.5.4 says the scan at load runs on discrete parts; the unit runs it for Battlemage (the SG path) and not for Crescent Island, whose errors come through the system controller (J5). |
| Media power gate | 15.2 enables the media power gate when "the GT has any video engine"; the unit counts vcs and vecs engines as video engines (a media GT with only vecs gets the bit). |
| Media C-state | 15.2 names `GT_CORE_STATUS` (0x138060) for the C-state; the media GT's state is read from its copy of `MTL_MIRROR_TARGET_WP1` (0x380C60 bits 12:9, 15.1) with the same encoding (0 C0, 3 C6). |
| Erase-done bit | 15.8 says "write back to clear" for debug bit 23; the register (0x101018, `GU_DEBUG`) also holds the FLR completion bit, so the unit writes bit 23 alone. |
| Flash region of one block | 15.8: "a base not below the limit means the region is absent", so a region of a single 4 KiB block (base equal to limit) reads as absent. Followed as written. |
| Flash write semantics | The flash model stores written values; NOR program semantics (bits only cleared) are not modelled, so the tests do not show that a write needs an erase first. |
| Survivability on a dead device | 15.6 enters the mode on boot status 4 or 7; an all-ones `PCODE_SCRATCH(0)` decodes as status 7. The unit fails the probe instead when the ready wait reports a dead mailbox (all-ones), and reads no scratch word. |
| Survivability: I2C interrupt | 15.6 starts the I2C controller without its interrupt in boot survivability; for runtime survivability it says nothing, and the unit leaves the running interrupt on. |
| Survivability: virtual function | 7.1 says steps 5 on are for a physical function; the unit neither waits for pcode nor enters the mode on a VF (15.6: "never on a virtual function"). |
| I2C bus speed (request R2) | 15.9 asks for fast-mode plus (1 MHz). The shared `DesignWareI2c` takes 100 or 400 kHz only and computes its clock counts from the controller's input clock, which no source gives for this controller. Until R2, M1 (not written yet) is to run the bus in fast mode (400 kHz) with the counts the firmware left in the registers, passed as explicit `Config` counts (the host test drives `DesignWareI2c` at 400 kHz over `IntelXe2I2cRegisters`). Not tried on hardware. |
| I2C register facts from the Linux tree (facts only) | 15.9 says "standard DesignWare registers": the slave-address register (0x08), the SMBus interrupt status, mask and clear registers (0xC8, 0xCC, 0xD4) and the alert bit (10) are the DesignWare databook's offsets as Linux's `designware_i2c.h` names them; the disable wait (100 polls of 25 us, then the write goes ahead) is Linux's. |
| AMC reply checks | 15.9 says the reply carries "the same 7-byte header"; like Linux the unit checks only that the header's length byte is not 0 and that the 4-byte message matches the request, then the error byte. A reason other than 1 to 5 is logged as unknown and does not wedge. The alert work runs from a thread (it waits 20 ms); INTx stays disabled until it ends. |
| Ring-frequency table | 15.1 says to send the table at start-up. Linux sends it only on parts with an LLC, which no platform of this unit is (`has_llc` is not set for any of them), so on Linux pcode never receives it here. The unit follows the document; its result is reported, and an error is not fatal (Linux only warns). Data word f << 16 | f for each 50 MHz step (the ring ratio equals the GT ratio, a fact from the Linux tree). Not tried on hardware. |
| Thermal and monitoring (K7) | 15.7 and 6.5 name the pcode commands (0x25 thermal info with sub-commands 0 to 2, 0x7C power setup, 0x7D fan speed) and the Registers companion their sub-command numbers, but neither gives the reply layouts (which bits of `PCODE_DATA0/1` hold which sensor, the power units, the CRI sentinel value). Not implemented; needs those layouts added to the document. |
| Physical function only | The unit drives the physical function; the "not on a VF" conditions of the workarounds are always true here. |

## Integration requests

### R1: an MEI client for the Battlemage CSC late-binding interface

- Needed by: `IntelXe2LateBind::push` / `resume` (8.5 step 4, 8.5.1).
- What: an implementation of `hardware::intel_uc::IUcLateBindMei` (GuCHuC's interface, its own request R11) over the CSC's HECI 1 at
  BAR 0 + 0x373000: `bound()`, the two clients by UUID (MKHI `e2c2afa2-3817-4d19-9d95-06b16b588a5d`, late binding
  `4ed87243-3980-4d8e-b1f9-6fb7c0148c4d`), their MTU, send and receive with the 3 s time-outs.
- Until then: the fan table is loaded and checked but never pushed; nothing else depends on it.

### R2: fast-mode plus in the shared DesignWare I2C master

- Needed by: `IntelXe2I2c` (15.9 "Clock: fast-mode plus (1 MHz)").
- What: `DesignWareI2c::Config::bus_hz = 1000000` (fast-mode plus: the fast-speed field with the fast-mode-plus counts), and a way to
  keep the clock counts the firmware programmed when the input clock is not known.
- Until then: the bus runs in fast mode (400 kHz) with the counts read from the controller (open gap "I2C bus speed").

The unit now also links GuCHuC (`needs:` in `Driver.unit`); that is a manifest dependency, not a request.

## How to check

```
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3 --clean
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3 --test IntelXe2PlatformTest
python3 -I src/Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/generate_registers.py    # regenerate IntelXe2Registers.hpp
```

Regenerate the tables with `generate_registers.py`, `generate_cache_tables.py`, `generate_commands.py` and `generate_workarounds.py` (all run with
`python3 -I` from any folder).

Tests: IntelXe2PlatformTest, IntelXe2MmioTest (threads), IntelXe2PcodeTest (threads), IntelXe2TopologyTest, IntelXe2MemoryTest,
IntelXe2SteeringTest (threads), IntelXe2CacheTest, IntelXe2GgttTest (threads), IntelXe2CommandsTest, IntelXe2GtSetupTest (threads),
IntelXe2PageTableTest (threads), IntelXe2InterruptsTest (threads), IntelXe2WorkaroundsTest (threads), IntelXe2ContextTest,
IntelXe2FirmwareTest (threads), IntelXe2HwErrorTest (threads), IntelXe2PowerTest, IntelXe2NvmTest (threads),
IntelXe2SurvivabilityTest (threads), IntelXe2I2cTest (threads), IntelXe2FrequencyTest, IntelXe2TlbTest (threads), IntelXe2UcTest
(threads), IntelXe2GtTest (a worker thread), IntelXe2DeviceTest. The GT and device tests join `FakeIntelXe2Device` with GuCHuC's
`FakeIntelUcGuc` and `FakeIntelUcCtGuc` through a routing register space in the test (`GMD_ID` read-only there). The device models are
`tests/FakeIntelXe2Device.hpp`, `tests/FakeIntelXe2PageWalker.hpp` and `tests/FakeIntelXe2Nvm.hpp` (their assumptions are listed at
their tops).
