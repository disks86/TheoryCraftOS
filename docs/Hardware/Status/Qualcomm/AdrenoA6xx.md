# Qualcomm Adreno A6xx (A610 to A690, A702/A704): state of the driver unit

The unit `src/Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx` (manifest `Driver.unit`, name `AdrenoA6xx`, namespace
`hardware::adreno_a6xx`) is written from [docs/Hardware/Qualcomm/AdrenoA6xx.md](../../Qualcomm/AdrenoA6xx.md) and its companions
`.Registers.md`, `.Tables.md`, `.CpAndDescriptors.md`, `.Formats.md` and `.Kgsl.md`. It is built for the AArch64 kernel image
(`arch: aarch64`) and links the wave 1 library units AdrenoCommandStream (`hardware::adreno_cs`: PM4, ring, CP bring-up pieces, SMMU address
spaces, submission sequences, fault decoding) and AdrenoGmu (`hardware::adreno_gmu`: the GMU, its firmware, power cycle, clock gating, bus halt,
LLC, fuses, SQE upload, zap decision), and the Ir3 unit (`hardware::adreno_ir3`: the shader compiler, the stage registers and linkage) through `needs:`; the
tests also link `TgsiParse.cpp` and `SoftFloat.cpp`, which the compiler uses. **Nothing in it has run on hardware or in QEMU** (no Snapdragon board, and no QEMU
machine models an Adreno); everything is checked against host tests on the shared register model and device models written from the documents.

Wave 2, pass 1 (the review's defects list): the state capture (B2, B3: `AdrenoA6xxSnapshot`, the Tables.md section 5 lists generated into
`AdrenoA6xxSnapshotTables.hpp`, run in recovery step 1), per-process TTBR0 address spaces (E3: `AdrenoA6xxInstance::open_process_space`), the
KGSL-only A616, A620 and A662 catalog rows (A6) and CP_LPAC_PROG_FIFO_SIZE generated instead of hand-typed. Wave 2, pass 2: the A612 RGMU
(K3: `AdrenoA6xxRgmuPower`, the RGMU image, the OOB vote, the RGMU fault through the device's recovery; KGSL's `qcom,gpu-rgmu` binding).
Wave 2, pass 3: the MSM render-node file (I4a: `AdrenoA6xxFile`, every ioctl of 17.1-17.5). Wave 2, the pass after it: PERFCNTR_CONFIG (I5:
`AdrenoA6xxPerfcntrs`, the counter reservations and the global sample stream with its sampling thread, programmed by the device at every
power-up). Wave 2, pass 4: the per-draw 3D state (I4b-1: `AdrenoA6xxState`, the program state of Ir3-compiled shaders, raster, depth,
stencil, blend, viewport, vertex buffers, texture loads, constants and draws) and the instance's `shader_backend()` (the Ir3 compiler, a new
`needs:` on the Ir3 unit). Wave 2, pass 6 (the last): the GMU power side (H2, D2, E4: `AdrenoA6xxGmuPower` for the A630 family and the HFI v2 parts, tested against
the AdrenoGmu firmware model; the instance still stops GMU parts for want of cmd-db and GMU memory providers), D3 recorded as a gap. Wave 2, pass 5: the graphics device (I4b-2: `AdrenoA6xxGraphicsDevice` with `AdrenoA6xxFramebuffer`, one GPU job
per render pass, GMEM bins or sysmem, binning with the VSC overflow retry), offered by the instance as `graphics_device()` on host builds.

Wave 1: implementation pass 6 of at most 6 (the last), then an independent review (which added the threaded test). The unit is not complete: the checklist below shows what is done and what remains, each open
item with its cause under Open gaps. Pass 6 added the render pass (`AdrenoA6xxRenderPass`: the bin preamble, the GMEM pass with the hardware
binning pass, its VSC setup and overflow check, the per-bin loop with CP_SET_BIN_DATA5, the visibility-predicated IBs and the RM6 markers, and the
sysmem pass, J8), the performance counters (`AdrenoA6xxPerfCounters`, with the 16 groups and 543 countables generated from CpAndDescriptors.md
into `AdrenoA6xxPerfCounterTable.hpp`, K1) and the `speed_bin` fuse read at start from the device-tree blob (`AdrenoA6xxSpeedBin`, C6). Pass 5 added the
command-stream half of the user-space library: the shared pieces (`AdrenoA6xxCommandStream`: the stream device, the events of 11.8 with
their value rule, the barrier in flush order, the section 16 blit brackets, the draw-state groups with their pass masks, the state restore of
11.1, RB_CCU_CNTL after CP_WAIT_FOR_IDLE, compute dispatch, the other section 16 decisions), the 2D engine (`AdrenoA6xxBlit`: fills, scaled
copies, buffer copies, the IFMT and fill-colour encoding with integer float conversions), LRZ (`AdrenoA6xxLrz`: layout, fast-clear flag cover,
buffer registers, fast / partial / 2D-engine clears, the per-draw rules) and the resolve event (`AdrenoA6xxResolve`). The generator now also
writes the `>> N` shift of every shifted register field (`k<Reg>_<Field>Shr`) and a per-code channel table (`formats::kHwChannels`). Pass 4 added the
first half of the user-space library: the format table generated from Formats.md with its override rules (`AdrenoA6xxFormat`), the
device-table properties resolved per row (A5), surface layouts with UBWC metadata, planar YUV and the TILE6_3 address swizzle with CPU
tiling copies (`AdrenoA6xxLayout`), the texture / buffer / sampler / UBO descriptors with the descriptor fields generated from
CpAndDescriptors.md (`AdrenoA6xxDescriptors`), and the GMEM bin layout, VSC pipes and CCU placement (`AdrenoA6xxGmem`). Pass 3 added the
driver registration (`register_adreno_a6xx`, description `adreno-a6xx` on `qcom,adreno`), the instance that maps the windows, locates and
programs SMMU context bank 0, loads the SQE, powers a GMU-wrapper part (A610/A619-holi/A702 class) and runs the device core with its
interrupt line, the `IGpuProbe`, the wrapper power (`AdrenoA6xxWrapperPower`, H3) and the section 17 parameters. A part with a full GMU
(A615 and up) is matched but its start fails with "GMU parts: no RPMh command database or GMU memory provider" (R5, R6). Pass 2 added the GPU memory, the SQE load, the interrupt handler and
fault decoders, and the running device core (`AdrenoA6xxGpu`: submission, retirement, hang check, recovery, suspend and resume) behind a power
interface (`IAdrenoA6xxPower`) whose GMU and wrapper implementations are H2/H3.

## Checklist

In bring-up order. `[x]` done and tested, `[ ]` remaining, `[gap]` recorded under Open gaps with its cause. Section numbers are those of
AdrenoA6xx.md.

### A. Tables and identification (1, 4, 5, companions)
- [x] A1 Generator `generate_tables.py`: every register of the A6XX GPU space, CX_MISC and CX_DBGC with offsets, array strides and fields
      (`AdrenoA6xxRegisters.hpp`); the HWCG tables, the GBIF list, the four CP protect tables, the Mesa device table with its property
      templates resolved, the "magic" register values and the UBWC table per SoC (`AdrenoA6xxTables.hpp`). Row counts asserted. Fields the
      companion marks `(>> N)` get a `k<Reg>_<Field>Shr = N` constant (75 fields); the format table carries `formats::kHwChannels` (kind,
      channel count and widths of each of the 131 hardware codes, from their names).
- [x] A2 Catalog (1.2, 1.3, 7.3, 15.4): the 18 Linux catalog rows (chip ids, machine limits, revn, GMEM, quirk bits, zap image,
      gmu_cgc_mode, prim_fifo_threshold, speed-bin tables), the Linux CGC triple rule, matching with machine compatibles (SoC entry first,
      then the entry with no machine), the A702 test on the catalog entry (A704 alike), the link to `adreno_gmu::ChipInfo`.
- [x] A3 Per-chip value rules of 7.2/7.3: bus interface, QoS register, UCHE GMEM range and GMEM base, ROQ thresholds, memory pool, hang mask,
      CP_CHICKEN_DBG, UCHE_CMDQ_CONFIG, bicubic table, protect table, HWCG table and RBBM_CLOCK_CNTL target, VA range (9.1), cached-coherent
      (9.3), idle-frequency clamp (16).
- [x] A4 Device-tree probe (18.1, `AdrenoA6xxProbe`): chip id from `compatible`/`qcom,chipid` (adreno_gmu::chip_id_from_compatible),
      machine compatibles (the root node), catalog match, `qcom,gmu` phandle and node kind (GMU / wrapper / RGMU) checked against the chip,
      the A619 "holi", MMU-500 test on the `iommus` provider, register regions by name (unnamed: first), interrupt, `speed_bin` cell, UBWC
      row (none: the probe fails, as Linux). The `zap-shader` child and `operating-points-v2` are read where they are used (D3, I1).
- [x] A5 Mesa device-table lookup for the user-space library: `user_device(revn, chip_id)` gives the row (GPU id, or chip id with the
      speed-bin wildcard) and its properties with the templates and override() applied in order (`tables::kDeviceProperties`, generated:
      65 properties; sizes in bytes, CCU fractions, decimals in thousandths). Tested per template and override (AdrenoA6xxFormatTest).
- [x] A6 A616 (0x06010600, any patch), A620 (0x06020000, any patch) and A662 (0x06060201, only on a node whose GPU compatible is
      `qcom,adreno-gpu-a662`) from AdrenoA6xx.Kgsl.md, each with its own adreno_gmu::ChipInfo row (the AdrenoGmu catalog has none of them):
      KGSL firmware names, GMEM, CGC triple and protect/HWCG/GBIF tables of the Linux part whose tables they share (A615, A621, A660); the
      KGSL hang, ROQ and CGC-delay values are not used (decision, Open gaps). `find_chip` and `node_chip` take the GPU node's compatibles.
      A605, A608 and A613 stay out: no public source (gap).

### B. Access patterns (6)
- [x] B1 Fenced writes and 64-bit counter reads used from the unit: CP_RB_WPTR through adreno_cs::WptrDoorbell with the GMU AHB fence status
      on GMU parts (6.2; a lost write starts recovery), the always-on counter through adreno_gmu::read_timestamp (CP_ALWAYS_ON_COUNTER on the
      A610 family).
- [x] B2 (`AdrenoA6xxSnapshot`) Cluster reads through CP_APERTURE_CNTL_CD = (cluster << 8) | (ctx << 4) | ctx for both contexts, with
      RB_SUB_BLOCK_SEL_CNTL_CD RAC (0) / RBP (9) on the RB rows; the HLSQ debug aperture with HLSQ_DBG_READ_SEL = (state_type + 2 x ctx) << 8
      for the debug-AHB clusters, the HLSQ lists and the shader banks ((type << 8) | bank); the selects are restored. Indexed CP pairs:
      SQE_STAT 0x33, DRAW_STATE 0x100 (own reader), SQE_UCODE_DBG 0x8000, ROQ_DBG from CP_ROQ_THRESHOLDS_2 >> 14, MEM_POOL_DBG 0x2060 with
      the pool-freeze rule (adreno_gmu CpDebug). The a650 VPC_PS and a660 FE rules (Open gaps). AdrenoA6xxSnapshotTest.
- [x] B3 Crash-dumper scripts (adreno_gmu CrashDumper: 16-byte entries, SCRIPT_BASE/CNTL, STATUS bit 1 polled every 100 us for 10 ms)
      grouped per cluster and context, HLSQ cluster and context, and shader bank, run again on a new script when full; any refusal or
      failure (timeout, SMMU stall, not initialised) makes the CPU read what was planned and the rest. The plain lists (A660, VBIF or GBIF,
      the GMU CX/GX, the part's GPU CC and RSCC lists on GMU parts), the GX and CX debug buses (SEL_A..D, TRACE_BUF2 then TRACE_BUF1, the
      block's entry count, 0x100 at most) and the A630 VBIF test bus. Recovery step 1 captures before the SQE halt (`last_snapshot()`); the
      dumper buffer is allocated at the first fault. Out of memory at every allocation, GX off and the dumper failures tested.

### C. Initialization (7)
- [x] C1 UBWC (7.5): per-SoC table lookup, derived values, the five register values, swizzle mask and macrotile mode for user space,
      "none" (A702/A704).
- [x] C2 CP protect programming (7.4) with 32- and 48-slot tables (adreno_cs::program_protect assumes 32 slots on A6xx: integration request R1).
- [x] C3 hw_init steps 1-28 (7.2) as exact register write orders per chip: OOB vote, bus-halt release, secure-video, ADDR_MODE, HWCG,
      GBIF QSB, QoS, VBIF gate, busy mask, UCHE trap/write-through/GMEM range/filter/ways, ROQ, LPAC FIFO, memory pool, primitive FIFO,
      AHB/perf counters, UBWC, hang timer, UCHE client PF, bicubic weights, GMU busy counter, protect, chicken bits, CMDQ, APRIV, interrupt mask.
- [x] C4 hw_init steps 29-37 (CP start): aperture call, ring reset with the fence clamp, SQE base, ring base, CP_RB_CNTL, RPTR shadow,
      SQE start, CP_ME_INIT (Linux form), idle wait, leaving secure mode (zap: CP_SET_SECURE_MODE 0; no zap: RBBM_SECVID_TRUST_CNTL = 0),
      CP halted again on any failure.
- [x] C5 Step 38: OOB released (adreno_gmu::end_gpu_init), and the vote released on every failure path after step 1.
- [x] C6 Speed bin (7.1 step 2, `AdrenoA6xxSpeedBin`): the `speed_bin` cell found in the device-tree blob the bus was built from
      (driver::uefi_device_tree, or the blob a test hands to `use_device_tree`): the GPU node located by name and compatible, `nvmem-cell-names`
      and `nvmem-cells` walked with each provider's `#nvmem-cell-cells`, the cell's `reg` and `bits` in its QFPROM provider's window, the bytes
      read one by one through `driver_register_space` and given to adreno_gmu::read_speed_bin with the catalog's table; `chip_id_parameter`
      (MSM_PARAM_CHIP_ID bits 47:32). A named cell that cannot be read fails the start, as Linux fails the probe. Truncated properties, bad
      phandles, cells outside the window, bad bit fields and bit flips of the reference list tested (AdrenoA6xxSpeedBinTest; the start with fuse
      values 206 and 99 and every failure in AdrenoA6xxRegistrationTest). The OPP table is still not read, so the bin's `supported_hw` mask
      selects nothing yet (Open gaps).
- [gap] C7 KGSL start order and values (7.6): the mainline driver follows Linux (7.2); KGSL's differences are recorded, not implemented.

### D. Firmware (8)
- [x] D1 SQE (`AdrenoA6xxFirmware`, `load_sqe`): lookup `qcom/<name>` then `<name>`, the image split, the version rules of the four images
      (adreno_gmu::AdrenoGmuSqe), the read-only GPU buffer cleaned to memory; truncation, bit flips and allocation failures tested. The
      user-mode firmware helper of 8.1 is a gap.
- [x] D2 GMU firmware through the AdrenoGmu power cycle (`AdrenoA6xxGmuPower::prepare`, 8.2): `qcom/<name>` then `<name>`; the A630 family's
      raw ITCM image (a630_gmu.bin, a619_gmu.bin: at most 32 KiB, whole dwords), the block image of every later part with its memory requests
      backed and revalidated; the HFI queue table in v1 (A630 family) or v2; the RSCC and PDC (the host-programmed PDC sequencer before the
      A650). The A612's RGMU image is K3. Tested in AdrenoA6xxGmuTest; not reachable from the instance until cmd-db and the GMU memory have
      providers (Open gaps "GMU parts do not start", R5, R6).
- [gap] D3 Zap shader (8.3) through adreno_gmu::AdrenoGmuZap and `IAdrenoGmuSecureWorld` (PAS 13, once per boot). No secure-world provider
      exists in the tree or in `DriverServices`, and the SCM PAS loader is outside this unit (R5); Open gaps "Zap shader".

### E. Memory (9)
- [x] E1 GPU buffers (`AdrenoA6xxGpuMemory`): `IAdrenoGmuGpuMemory` over the kernel address space (TTBR1), page-rounded, zeroed and cleaned,
      read-only, privileged and cached-coherent (HAS_CACHED_COHERENT only) mappings, 64 buffers, unmap before free (memory kept when the unmap
      fails). The CPU view is cacheable with explicit clean/invalidate, not write-combined (gap).
- [x] E2 Ring (32 KiB, GPU read-only) and memptrs page (`AdrenoA6xxRingMemory`), both privileged with HW_APRIV (9.2); the RPTR shadow is
      memptrs.rptr; `zero_shadow` for suspend.
- [x] E3 Per-process address spaces (`AdrenoA6xxInstance::open_process_space` / `close_process_space`): an adreno_cs Process space
      (from 4 GiB, 4 GiB or 2^IAS - 4 GiB, kernel-managed or VM_BIND-managed after EN_VM_BIND), the first one puts bank 0 in split mode
      (EPD0 clear, TTBR0 = its table, ASID 0), later ones are installed per submit by the CP (10.4, `AdrenoA6xxSubmission::ttbr0`); the
      last one closed takes the bank back to the kernel table alone. The file gets VA_START/VA_SIZE and vm_exists. Spaces kept across a
      stop flush through the instance (no bank: nothing cached) and put the new bank in split mode at the next start.
      AdrenoA6xxRegistrationTest.
- [x] E4 System cache (9.6) through adreno_gmu::AdrenoGmuLlc in `AdrenoA6xxGmuPower`: slices activated at the end of every power-up
      (steps 1-4, the MMU-500 choice from the configuration) and deactivated first at every power-down and recovery (step 5); none on wrapper
      parts. Tested in AdrenoA6xxGmuTest with the LLCC model; on a real board it waits for an `IAdrenoGmuLlcc` provider (R6).

### F. Submission (10)
- [x] F1 Submit sequence (10.2) through adreno_cs::emit_submit with the A6xx registers (RBBM_PERFCTR_CP(0), CP_SCRATCH(2)), written with
      adreno_cs::submit_to_ring (CP_WHERE_AM_I where the policy keeps a shadow), 8 submits in flight with a 1 s wait for room (`AdrenoA6xxGpu`).
- [x] F2 Page-table switch (10.4) with RBBM_PERFCTR_SRAM_INIT_CMD/STATUS, only when the context changes (and again after recovery).
- [x] F3 Fence retire on CP_CACHE_FLUSH_TS from memptrs.fence through adreno_cs::AdrenoCsRingSchedule, one driver::FenceTimeline fence per
      submit, in order; `wait()` pumps the device.
- [x] F4 Hang detection (`AdrenoA6xxHang`): every 250 ms while work is in flight, adreno_cs::AdrenoCsHangCheck with the IB1/IB2 progress
      snapshot and 3 extra periods; RBBM_HANG_DETECT as well (G2).
- [x] F5 Idle (10.5): `AdrenoA6xxIdle` as the `ICpIdleTest` of hw_init, stop and suspend.
- [gap] F6 Preemption (10.7, 10.8): one ring as in Linux; the multi-ring protocol is recorded as an open gap.

### G. Interrupts (14)
- [x] G1 RBBM_INT_0 bit layout and the hw_init mask 0x03d0e242 (14.1, 7.2 step 28).
- [x] G2 Handler (14.2, `AdrenoA6xxInterrupts`): the routine (keep-alive, AHB fence, status read and RBBM_INT_CLEAR_CMD) and the deferred half
      (hang-detect rule with the SMMU stall, the four reported errors, retire, CP_SW, keep-alive off); wrapper parts touch no GMU register.
      `AdrenoA6xxGpu::interrupt_routine` for an interrupt line, `poll()` without one.
- [x] G3 CP_HW_ERROR decoding: CP_INTERRUPT_STATUS through adreno_cs, the opcode (CP_SQE_STAT_ADDR = 1, CP_SQE_STAT_DATA), CP_HW_FAULT,
      CP_PROTECT_STATUS (register, read or write).
- [x] G4 Page-fault decoding (14.3): FSYNR1 block through adreno_cs::decode_fault_block, the client names of both layouts (A660 family:
      mid 1 names the excluded client), FSYNR0, CP_SCRATCH[4..7].

### H. Power, reset (15)
- [x] H1 HWCG (15.4) with the Linux CGC triples of this document (the AdrenoGmu catalog has KGSL's for A615 and SM7150 A618: integration
      request R2) and this companion's HWCG tables.
- [x] H2 GMU parts (`AdrenoA6xxGmu.hpp/.cpp`, `AdrenoA6xxGmuPower`, an `IAdrenoA6xxPower`): prepare (the GPU and GMU tables from the OPPs with
      the speed-bin filter and PERF_TABLE's 16/4 limits, ACD only once the AOSS took "ACD on", the GX/CX ARC votes and the fixed or generated
      bandwidth table from cmd-db, the GMU buffers), power_up through adreno_gmu::AdrenoGmuPowerCycle::resume (legacy HFI v1 with INIT and the
      debug buffer on the A630 family, v2 elsewhere; the `hfi` and `gmu` lines attached by name, polled without them), power_down (slumber,
      forced off when hung; on the A630 family the BOOT_SLUMBER request released first when hw_init did not run), force_off (recover with the
      CX collapse wait), poll_fault (watchdog bite, CM3 fault, once per hang), DCVS (HFI vote or the legacy DCVS OOB), and the OOB object hw_init
      votes through. The device core passes the A630's held BOOT_SLUMBER to hw_init (`boot_slumber_held`) and reports step 38
      (`gpu_initialized`). AdrenoA6xxGmuTest (A630, A650, A623: a failure at every prepare and resume step undone, a thousand cycles balanced),
      AdrenoA6xxGpuTest. The instance cannot build one yet: cmd-db and the GMU's IOMMU stream have no provider in `DriverServices` (R5, R6;
      Open gaps "GMU parts do not start"), and the OPP table is not on the bus (R4).
- [x] H3 GMU-wrapper parts (15.2) through adreno_gmu::AdrenoGmuWrapperPower; A619-holi SPTPRAC (`AdrenoA6xxWrapperPower`): resume steps 1-4
      in order, suspend with the GBIF halt (the holi's RBBM_GPR0_CNTL halt first), undo at every failing step, SPTPRAC failure powers
      down; force_off asks the domain provider for the CX collapse (Unsupported without one: gap). No LLC on wrapper parts (9.6).
- [x] H4 Bus halt (15.5, adreno_gmu::halt_bus with GX) and soft reset (adreno_gmu::software_reset; none on A610) in the recovery of wrapper
      and RGMU-class parts; GMU parts halt inside their power cycle (H2).
- [x] H5 Recovery (15.6) through adreno_cs::recover: SQE halt while GX is on, bus halt and reset, forced power-off and power-up, hw_init, the
      hung submit's fence failed, earlier ones retired, later ones written again; a failed power-up loses the device and fails every fence.
      Step 1 captures the state first (B3).
- [x] H6 Suspend/resume: idle wait, power down, RPTR shadow zeroed (no preemption records with one ring); resume powers up and runs hw_init.
- [x] H7 Thermal (15.7): no sensor in the GPU block; the probe reports no temperature (-1).

### I. Upper interfaces and registration (17, contract 3.14, 4)
- [x] I1 `AdrenoA6xxRegistration.cpp`: `qcom,adreno` description, factory, instance with start/stop/suspend/resume. The factory declines
      nodes without an A6xx chip id (another generation's unit takes them) and builds an instance for an A6xx node that is wrong in another way,
      whose start names the reason ("bad node: ..."). Start: windows, SMMU bank 0 (gaps below), speed bin (C6), SQE, UBWC, wrapper
      power at the core clock's rate, device core, interrupt line (polled if refused). Out-of-memory at every allocation tested.
- [x] I2 `IGpuProbe` (identification "Qualcomm Adreno A610", status "identified", VRAM 0, no temperature); null while not started.
- [x] I3 User-space parameters of section 17 (GPU_ID, GMEM_SIZE, CHIP_ID, MAX_FREQ, TIMESTAMP, GMEM_BASE, PRIORITIES, FAULTS, SUSPENDS,
      VA_START/SIZE, HIGHEST_BANK_BIT, UBWC_SWIZZLE, MACROTILE_MODE, UCHE_TRAP_BASE) in `AdrenoA6xxParams` and
      `AdrenoA6xxInstance::get_param`. VA_START/VA_SIZE answer EINVAL until the file has a per-process space (E3, `open_process_space`);
      the UBWC values ENOENT without a UBWC configuration; RAYTRACING/HAS_PRR/AQE 0 (A7xx only).
- [x] I4a MSM render-node file (`AdrenoA6xxFile`, AdrenoCommandStream.md 17.1-17.5; `AdrenoA6xxInstance::open_file`): GET_PARAM/SET_PARAM
      (len rules, COMM/CMDLINE copies up to 4096 bytes, SYSPROF with its no-suspend hold, the VM created for VA_START, EN_VM_BIND after it EBUSY),
      GEM_NEW (lowest free handle, every flag, cached-coherent only with I/O coherency, zeroed contiguous backing), GEM_INFO (all eight
      operations with pad/len checks, ENOENT, ETOOSMALL, soft-pin EBUSY/ENOSPC, DRM mmap offsets from 4 GiB and `mmap_acquire`), GEM_CPU_PREP
      (read/write rules, NOSYNC EBUSY, absolute deadlines, cache invalidate), GEM_CPU_FINI (clean), GEM_MADVISE, GEM_CLOSE, GEM_SUBMIT (bo and
      command arrays, per-queue fence numbers cyclic or FENCE_SN_IN, the file's TTBR0 and context id, CPU cache cleaning, retry on a full queue,
      fence fds and syncobjs in and out through `IAdrenoA6xxSync`, every errno), WAIT_FENCE, SUBMITQUEUE_NEW/CLOSE/QUERY (priority to ring,
      VM_BIND queues, per-queue fault counts), VM_BIND (inline op or array with a stride, every op check, remap and partial unmap with object
      references kept by the bindings, EPIPE after a failed op). Objects freed only after the file's last fence at their release. Tests:
      AdrenoA6xxFileTest (every path above, out-of-memory, 6000 random structures), AdrenoA6xxFileThreadsTest (four submitters, a churn thread
      and a signaller on one file), and the end-to-end file submit on the device model in AdrenoA6xxRegistrationTest.
- [x] I4b-1 The per-draw state the device builds its draw-state groups from (`AdrenoA6xxState.hpp/.cpp`, 11.2 PROG, VTXSTATE, VBO, CONST,
      FS_TEX, RASTERIZER, ZSA, BLEND, SCISSOR, BLEND_COLOR): `A6xxPm4Sink` (the Ir3 unit's sink as type-4/type-7 packets, masked writes merged
      with a kept base); `emit_program` (SP_MODE_CNTL base, SP_UPDATE_CNTL, HS/DS/GS off, both stages' registers and loads through the Ir3
      helpers, VFD_FETCH_INSTR / STEP_RATE / VFD_CNTL_0 / VFD_DEST_CNTL, vertex and instance id, the output map with the position after the
      last varying and the point size after it, VPC_VS_CNTL / PC_VS_CNTL, no layer, view or clip outputs, VPC_PS_CNTL and the transfer masks,
      interpolation modes, SP_PS_WAVE_CNTL, fragment inputs, prefetch and outputs with COLOR0_WRITES_ALL, SP_xS_TSIZE); `emit_raster` (GRAS_CL_CNTL
      with depth clip or clamp, cull and winding, line and point size, depth with a write alone as an ALWAYS test, the Z mode of both planes,
      stencil with or without a separate back face); `emit_blend` (every factor of the enum, its holes refused, ROP COPY, BLEND_READS_DEST,
      independent blend, the constant); `emit_viewport` (GRAS_CL_VIEWPORT[0], both Z-clamp copies, the viewport and screen scissors, empty
      rectangles, the 14-bit limit); `emit_vertex_buffers` (unused buffers SIZE 0); `emit_textures` (SB6_FS_TEX tables, bases, TSIZE);
      `emit_constants`; `emit_draw` (CP_DRAW_INDX_OFFSET auto-index and DMA forms, VIS_CULL, the base vertex and first instance). Every input is
      checked before anything is written. The instance offers `shader_backend()` (`make_shader_backend`, null for chips the Ir3 unit lacks).
      AdrenoA6xxStateTest (A610 and A660 programs from the Ir3 backend decoded packet by packet, every refusal leaving the stream empty, the
      writer failing at every allocation), AdrenoA6xxRegistrationTest (the backend compiling for the A6xx encodings, gone after stop).
- [x] I4b-2 `graphics::IGraphicsDevice` (`AdrenoA6xxGraphicsDevice.hpp/.cpp`, `AdrenoA6xxFramebuffer.hpp/.cpp`): buffers (vertex and
      index, CPU view cleaned at unmap), images (B8G8R8A8/R8G8B8A8 colour with mip levels, TILE6_3 when the SoC's UBWC row gives the bank
      swizzle and linear otherwise; D32 depth TILE6_3 with an optional S8 plane; CPU pixels through `slice_offset`/`tiled_offset`, red and
      blue swapped where the colour swap is WZYX), TGSI vertex and fragment modules compiled by the Ir3 backend (code in its own GPU buffer),
      pipelines (Float1-4 attributes on 8 slots with instancing and step rates, cull, front face, depth, stencil with separate back faces,
      per-target blend with constants, 1-8 targets, up to 16 textures), command buffers of `graphics::CommandRecorder`. submit() makes one job
      per render pass in one GPU arena: the framebuffer registers (RB_MRT, depth, stencil, SRGB, MSAA off, RB_RENDER_CNTL), the draw-state
      groups of 11.2 (PROG and PROG_BINNING, RAST, BLEND, LRZ off, SCISSOR with the viewport computed through `emulation::softfloat`, VBO,
      CONST, FS_TEX with the descriptor tables) bound at the first draw and later only when changed, the draws, then `emit_gmem_pass` (bins
      from `bin_layout` over the whole GMEM; loads of what is not cleared, CCU_RESOLVE clears with `resolve_clear_value`, stores; binning with
      the VSC streams and the visibility save area when there are draws and enough bins) or, when the attachments do not fit or sysmem is
      asked for, `emit_sysmem_pass` with 2D-engine clears. A job that does not fit the arena is built again in one twice the size (to 64 MiB);
      a VSC overflow grows the pitches (kept for later passes) and runs the pass again, at most 4 times. present() copies to the display.
      Everything the device does not offer is refused with a `GdFailure` (layers, levels, multisample, other stages, stores, fill modes,
      dual-source blend, address modes other than repeat/clamp/mirror, comparisons, custom borders, sampling an image being drawn into).
      The instance makes the device at start() for chips with device-table and Ir3 rows and frees it at stop(); AArch64 kernel builds have
      none (open gaps, R10). AdrenoA6xxGraphicsDeviceTest (`tests/FakeAdrenoA6xxGraphics.hpp`: the CP walking the arena's IBs, draw-state
      groups applied per render mode at each draw, CCU_RESOLVE between a GMEM array and the registered surfaces, CP_BLIT fills, a reported
      VSC overflow), AdrenoA6xxRegistrationTest (start with the device, out of memory at every allocation of start).
- [x] I5 PERFCNTR_CONFIG (AdrenoCommandStream.md 17.6, `AdrenoA6xxPerfStream.hpp/.cpp`; the file's ioctl 0x0E, whose value is the stream's
      descriptor): the kernel's 15 groups (no RBBM; CP and SP without counter 0, the kernel's), names compared as 16-byte C strings; every check
      in Linux's order (flags, stride, group count, pointers, perfmon Perm, a stream's groups, period and 128 MiB limit, no period or buffer
      without STREAM, Busy for a second stream, min(stride, 32) bytes per group read with Fault, pad, unknown and duplicate names, more countables
      than the group has, the countables pointer rule of each mode); E2BIG reported after every group with UPDATE writing each short group's
      available count back; per-file reservations (without STREAM, shared, a new configuration replaces the file's, released at postclose)
      against the stream's counters taken from the end of each group; the stream's buffer of at least one sample plus a byte, its descriptor
      through `IAdrenoA6xxSync::open_perf_stream` (EMFILE without one). Samples (timestamp, sequence, zero, one u64 per countable in ioctl order)
      from the counter registers under the device lock while powered, gated on memptrs.perfcntr_fence = the select fence; the select programming
      (type-4 writes from the group's stream counters, CP_MEM_WRITE of the fence) written to the ring by AdrenoA6xxGpu at every power-up and on
      configure; power-down and a full FIFO restart the sequence; the page-table switch keeps the counters while the stream is open. Reads of one
      contiguous FIFO run (blocking or EAGAIN), poll, release joining the sampling thread; polled sampling without a thread.
      `adreno_cs::uapi::validate_perfcntr` is not used: its checks differ from Linux's (Open gaps). AdrenoA6xxPerfStreamTest, AdrenoA6xxPerfStreamThreadsTest.

### J. User-space library (9.4, 11)
- [x] J1 Format table (`AdrenoA6xxFormatTable.hpp`, generated: 131 hardware codes, 4 swaps, 4 depth formats, 292 API rows with block size,
      planes and flags) and `choose_format` with every rule of Formats.md section 2: WZYX on tiled/UBWC unless mutable, linear A1R5G5B5 /
      A1B5G5R5 / Y8 sampling, D24S8 as colour (with and without UBWC) and on the 2D engine, R9G9B9E5 not renderable, no BPTC on A702/A704,
      no ASTC *_FLOAT without ASTC HDR, GMEM TILE6_2 + WZYX, depth formats and separate stencil (AdrenoA6xxFormatTest).
- [x] J2 Surface layout (9.4, `layout_surface`, `layout_planar`): linear (chosen and imposed pitch), TILE6_3 with the cpp-1 / R8G8 / cpp-2
      exceptions, last-level row alignment, linear fallback below 16 texels and tile_all, layer-first arrays, 3D slice shrinking and
      MIN_LAYERSZ, UBWC metadata (with and without mip levels, 4 KiB levels, every eligibility rule per part), planar NV12 / 3-plane / P010,
      every refusal (AdrenoA6xxLayoutTest, values worked out by hand).
- [x] J3 TILE6_3 address swizzle (`tile_addressing`, `tiled_offset`): the in-block bit order, the 4- and 8-channel macrotile XOR terms, the
      bank swizzle (levels 1-3, the o = 1 rule), CPU copies to and from a tiled level with bounds checks; hand values, a bijection check over
      every cpp, bank bit, swizzle level set, channel mode and stride, and a round trip (AdrenoA6xxLayoutTest).
- [x] J4 Descriptors (11.11, `AdrenoA6xxDescriptors`, fields generated as `AdrenoA6xxDescriptorFields.hpp`): texture (tiled, fallback level,
      UBWC with layers, cube, 3D, MSAA, mutable, sRGB, LOD clamp), planar YUV, texel / storage buffers (64-byte base with the texel offset,
      non-power-of-two elements, both range emulations), sampler (signed LOD bias, every field range), UBO (AdrenoA6xxDescriptorsTest).
- [x] J5 GMEM (`AdrenoA6xxGmem`): CCU placement and the RB_CCU_CNTL value in sysmem and GMEM mode, usable GMEM per pass kind (11.4), the bin
      layout of 11.3 steps 1-5 (retries, neighbours, page alignment, planar YUV alignment and UV buffer, unbound slots, separate stencil),
      VSC pipes and VSC_PIPE_CONFIG values, the binning decision (AdrenoA6xxGmemTest: hand cases and a sweep over parts and sizes). Writing
      RB_CCU_CNTL after CP_WAIT_FOR_IDLE belongs to the command stream (J7).
- [x] J6 LRZ (11.6, `AdrenoA6xxLrz`): layout with the MSAA scaling, the 32-block alignment, the one-blit limit and the register-field limits;
      the fast-clear buffer (flag pitch per layer, the 512-byte cover, the first uncovered byte per layer, metadata offset); GRAS_LRZ_BUFFER_*,
      FAST_CLEAR_BUFFER_BASE and VIEW_INFO; the clear (GRAS_LRZ_CNTL FC_ENABLE / DISABLE_ON_WRONG_DIR, LRZ_CLEAR, the uncovered rows or the whole
      buffer through the 2D engine with the cache bracket, the flag area set to ones after a normal clear, LRZ_FLUSH); the per-draw
      GRAS_LRZ_CNTL / RB_LRZ_CNTL / Z_MODE with the pass tracker (write disables, invalidation on direction flips and depth-written blending,
      the QCTDD05884411 LATE_Z case) (AdrenoA6xxLrzTest).
- [x] J7 Command-stream pieces (`AdrenoA6xxCommandStream`, `AdrenoA6xxBlit`, `AdrenoA6xxResolve`): the state restore of 11.1 register by
      register with the magic set; the draw-state groups of 11.2 with the pass masks of its table; RB_CCU_CNTL after CP_WAIT_FOR_IDLE (11.4);
      resolves, loads and clears through CCU_RESOLVE with the clear colour packed per swap and the averaging rule (11.7); the events of 11.8 with
      the time-stamp rule and the barrier in flush order with the clean-before-invalidate refusal; the 2D engine of 11.9 (prologue, fill, copy
      with scaling, filter and sample averaging, buffer copy, Z24S8 aspects, IFMT and fill encodings); compute dispatch of 11.10 (direct and
      indirect); the section 16 quirks (blit_wfi_quirk, QCTDD04536579 bracket, QCTDD05884411, indirect_draw_wfm_quirk, the two binning
      quirks, draw_auto stride, early-preamble SP_PS_CNTL_0, TPL1_UNKNOWN_B605 off on A702) (AdrenoA6xxCommandStreamTest, AdrenoA6xxBlitTest,
      AdrenoA6xxResolveTest).
- [x] J8 Binning and per-bin passes (11.5, `AdrenoA6xxRenderPass`): GRAS_SC_BIN_CNTL / RB_CNTL values (`bin_cntl`, LRZ feedback on parts that
      have it); the bin preamble (static-state IB, CCU placement, the VSC_CHANNEL_VISIBILITY copy); the GMEM pass steps 2-7 (state restore, the
      bin-preamble amble, LRZ flush, prologue, the three invalidates, skip-IB2 global/local, CCU in GMEM mode, buffers) with the binning pass
      (VSC setup through adreno_cs::vsc_layout, RM6_BIN_VISIBILITY, FS disabled, VFD_RENDER_MODE BINNING_PASS, the binning IB, the overflow
      check) and the per-bin loop (window offset, RB_RESOLVE_CNTL_3, CP_SET_BIN_DATA5, the loads, draws and stores behind CP_REG_TEST /
      CP_COND_REG_EXEC on the bin's visibility bit, RM6_BIN_RENDER_START/END); the end of pass (LRZ, CCU resolve time stamp); the sysmem pass with
      its clear bracket and end events; the VSC size after an overflow (`vsc_layout_after_job`). Bins validated against the pipes (each bin in
      exactly one pipe). Decoded packet by packet, refusals, overflow bit flips and the layouts of every part (AdrenoA6xxRenderPassTest).

### K. Optional (18 items 14, 15)
- [x] K1 Performance counters (`AdrenoA6xxPerfCounters`): 16 groups and 543 countables generated from CpAndDescriptors.md with their counter
      and select registers checked against the Registers companion; lookup by id and name; an allocator sharing a counter among users of the
      same countable, CP counter 0 pinned to PERF_CP_ALWAYS_COUNT; the select (after CP_WAIT_FOR_IDLE) and the 64-bit read or accumulate
      through CP_REG_TO_MEM (AdrenoA6xxPerfCountersTest).
- [gap] K2 IFPC with the A6xx power-up list (KGSL lists not in the document; adreno_gmu gap).
- [x] K3 RGMU support for A612 (`AdrenoA6xxRgmuPower` over adreno_gmu::AdrenoGmuRgmuPower), wired for an RGMU node with KGSL's binding
      (`qcom,gpu-rgmu`; `GpuDescription::kgsl_rgmu`, `driven_power`): the `a612_rgmu.bin` image (`load_rgmu_firmware`: both lookups, raw ITCM
      image check), the boot of 15.2 steps 1-8 (CX, `gmu` at 200 MHz, the node's clocks, retention, ITCM, interrupt enables, fence range, BCL,
      PCC start and its 100 ms init wait, error interrupts unmasked), the `kgsl_oob` / `kgsl_rgmu` lines attached by name (polled without them),
      the OOB vote of hw_init through the RGMU (set 16, release 24), 7.6 item 8 (RBBM_BLOCK_GX_RETENTION_CNTL = 0x7fb, RBBM_INT_2_MASK = 0x10),
      fenced writes and keep-alive as on GMU parts, slumber on suspend (BCL off, GBIF arbiter halt, retention 0, clocks and CX off), the firmware
      error (GMU2HOST bit 24) handled as a GMU fault: halt on fault at once (interrupts masked, PCC_CTRL = 0, fence allow), then the recovery of
      15.6 (bus halt and software reset as on wrapper parts, slumber, CX collapse, boot). Linux's binding (`qcom,adreno-rgmu[-612.0]`) keeps
      Linux's wrapper path. IFPC stays off (K2). AdrenoA6xxRgmuTest, the A612 cases of AdrenoA6xxHwInitTest, AdrenoA6xxGpuTest (hang recovery
      and power faults), AdrenoA6xxProbeTest and AdrenoA6xxRegistrationTest (life cycle, fault recovery, missing and bad image, init timeout,
      resource failure, every allocation refused once).

## Parts

| Section of the document | File | Host test | State |
|---|---|---|---|
| Registers companion | `AdrenoA6xxRegisters.hpp` (generated by `generate_tables.py`, which also writes the format table and the descriptor fields) | AdrenoA6xxCatalogTest | complete |
| Tables companion 1-4 (HWCG, GBIF, protect, Mesa device table, magic registers, UBWC per SoC) | `AdrenoA6xxTables.hpp` (generated) | AdrenoA6xxCatalogTest | complete |
| 1.2, 1.3, 7.3, 9.1, 9.3, 15.4 values, 16 conditions | `AdrenoA6xxCatalog.hpp/.cpp` | AdrenoA6xxCatalogTest | complete for the Linux catalog |
| 7.5 UBWC | `AdrenoA6xxUbwc.hpp/.cpp` | AdrenoA6xxUbwcTest | complete |
| 7.2, 7.4, 15.4, 14.1 mask | `AdrenoA6xxHwInit.hpp/.cpp` | AdrenoA6xxHwInitTest (`tests/FakeAdrenoCsCp.hpp`, the AdrenoCs CP model) | complete against the register model and the CP model |
| 18 item 1 device-tree probe | `AdrenoA6xxProbe.hpp/.cpp` | AdrenoA6xxProbeTest (`tests/FakePlatformBus.hpp`) | complete for identification; zap child and OPP table at their users |
| 9.2, 9.3 GPU buffers, ring memory; 8.1 SQE; 17 CHIP_ID | `AdrenoA6xxMemory.hpp/.cpp`, `AdrenoA6xxFirmware.hpp/.cpp` | AdrenoA6xxMemoryTest | complete |
| 14.1-14.3 | `AdrenoA6xxInterrupts.hpp/.cpp` | AdrenoA6xxInterruptsTest | complete |
| 10.3, 15.6 hang check and recovery | `AdrenoA6xxHang.hpp/.cpp` (own file: CpPipe clash, R3) | AdrenoA6xxGpuTest | complete for one ring |
| 6.2, 10.1-10.5, 14.2, 15.1, 15.2, 15.5, 15.6, 18 items 4-11 | `AdrenoA6xxGpu.hpp/.cpp` | AdrenoA6xxGpuTest (`tests/FakeAdrenoA6xxGpu.hpp`), AdrenoA6xxGpuThreadsTest (real threads, also run under TSan) | complete behind `IAdrenoA6xxPower` |
| 15.2, 15.5 suspend, 15.6 step 3 (wrapper parts) | `AdrenoA6xxPower.hpp/.cpp` | AdrenoA6xxPowerTest | complete for wrapper parts |
| 7.1 steps 3-5, 8.2, 9.6, 15.1, 15.6 step 3 (GMU parts) | `AdrenoA6xxGmu.hpp/.cpp` (`AdrenoA6xxGmuPower`), `boot_slumber_held` / `gpu_initialized` in `IAdrenoA6xxPower` | AdrenoA6xxGmuTest (`tests/FakeAdrenoA6xxGmu.hpp`: the AdrenoGmu firmware model, cmd-db, LLCC, AOSS, domains, lines), AdrenoA6xxGpuTest | complete; not reachable from the instance (R5, R6) |
| 15.2 "RGMU", 7.6 item 8, 8.1 RGMU image (A612, KGSL binding) | `AdrenoA6xxRgmuPower` in `AdrenoA6xxPower.hpp/.cpp`, `load_rgmu_firmware` in `AdrenoA6xxFirmware`, `driven_power` in `AdrenoA6xxProbe` | AdrenoA6xxRgmuTest (`tests/FakeAdrenoGmuRgmu.hpp`), AdrenoA6xxHwInitTest, AdrenoA6xxGpuTest, AdrenoA6xxRegistrationTest | complete without IFPC (K2) |
| 17 | `AdrenoA6xxParams.hpp/.cpp` | AdrenoA6xxParamsTest | complete |
| 6.4-6.6, 15.6 step 1, Tables.md 5 | `AdrenoA6xxSnapshotTables.hpp` (generated), `AdrenoA6xxSnapshot.hpp/.cpp` | AdrenoA6xxSnapshotTest (`tests/FakeAdrenoA6xxSnapshot.hpp`: banked registers, HLSQ aperture, indexed ports, debug buses, VBIF test bus and a crash dumper that runs scripts), AdrenoA6xxGpuTest | complete |
| 9.1 per-process spaces | `open_process_space` in `AdrenoA6xxRegistration` | AdrenoA6xxRegistrationTest | complete |
| Formats.md, 11.11 formats; Tables.md 3 properties | `AdrenoA6xxFormatTable.hpp` (generated), `AdrenoA6xxFormat.hpp/.cpp`, `user_device` in `AdrenoA6xxCatalog` | AdrenoA6xxFormatTest | complete |
| 9.4 layouts, swizzle | `AdrenoA6xxLayout.hpp/.cpp` | AdrenoA6xxLayoutTest | complete (never compared with hardware) |
| 11.11, CpAndDescriptors.md descriptors | `AdrenoA6xxDescriptorFields.hpp` (generated), `AdrenoA6xxDescriptors.hpp/.cpp` | AdrenoA6xxDescriptorsTest | complete except UBWC planar textures (gap) |
| 9.5, 11.3, 11.4 | `AdrenoA6xxGmem.hpp/.cpp` | AdrenoA6xxGmemTest | complete (register writes in J7) |
| Contract 3.14, 4; 7.1; 9.1 bank 0; 15.7 | `AdrenoA6xxRegistration.hpp/.cpp` | AdrenoA6xxRegistrationTest (FakePlatformBus, register models, FakeResourceControl, FakeInterruptLines, DmaArena, the A6xx CP model) | complete for wrapper parts and the A612 RGMU; GMU parts wait for R5/R6 |
| 11.1, 11.2, 11.4 write, 11.8, 11.10, 16 | `AdrenoA6xxCommandStream.hpp/.cpp` | AdrenoA6xxCommandStreamTest (`tests/FakeAdrenoA6xxStream.hpp`: the stream decoded through the PM4 header decoder) | complete |
| 11.9, 16 blit quirks | `AdrenoA6xxBlit.hpp/.cpp`, `formats::kHwChannels` (generated) | AdrenoA6xxBlitTest | complete except planar YUV sources and 9_9_9_E5 fills (gaps) |
| 11.6 | `AdrenoA6xxLrz.hpp/.cpp` | AdrenoA6xxLrzTest | complete |
| 11.7 | `AdrenoA6xxResolve.hpp/.cpp` | AdrenoA6xxResolveTest | complete |
| 11.5 | `AdrenoA6xxRenderPass.hpp/.cpp` | AdrenoA6xxRenderPassTest | complete |
| 11 (the device), RB_MRT / depth / stencil registers | `AdrenoA6xxGraphicsDevice.hpp/.cpp`, `AdrenoA6xxFramebuffer.hpp/.cpp`, `graphics_device()` in `AdrenoA6xxRegistration` | AdrenoA6xxGraphicsDeviceTest, AdrenoA6xxRegistrationTest | complete on host builds (AArch64: R10); draws never shaded (model) |
| 11.2 group bodies (program, raster, ZSA, blend, viewport, VBO, FS_TEX, constants, draws); Ir3 linkage | `AdrenoA6xxState.hpp/.cpp`; `shader_backend()` / `make_shader_backend` in `AdrenoA6xxRegistration` | AdrenoA6xxStateTest, AdrenoA6xxRegistrationTest | complete |
| 18 item 14, CpAndDescriptors.md countables | `AdrenoA6xxPerfCounterTable.hpp` (generated), `AdrenoA6xxPerfCounters.hpp/.cpp` | AdrenoA6xxPerfCountersTest | complete |
| AdrenoCommandStream.md 17.6 PERFCNTR_CONFIG | `AdrenoA6xxPerfStream.hpp/.cpp`, `perfcntr_config` in `AdrenoA6xxFile`, the select programming and sampling in `AdrenoA6xxGpu`, `perfcntr_fence` in `AdrenoA6xxRingMemory` | AdrenoA6xxPerfStreamTest (fake device, the file, the A610 device core with the CP model's CP_MEM_WRITE), AdrenoA6xxPerfStreamThreadsTest | complete for wrapper parts (GMU parts: IFPC gap below) |
| 4.2, 7.1 step 2 | `AdrenoA6xxSpeedBin.hpp/.cpp`, `read_speed_bin_fuse` in `AdrenoA6xxRegistration` | AdrenoA6xxSpeedBinTest (`tests/FdtBuilder.hpp`), AdrenoA6xxRegistrationTest | complete |
| Everything else | - | - | remaining (checklist) |

Every register offset in this unit is a **dword offset** as the document gives it; `IRegisterSpace` accesses use offset x 4.

## Never run on hardware

No Adreno GPU and no QEMU machine with one is available. Everything is checked against the document through host tests: the shared register
model, the AdrenoCommandStream CP model (`tests/FakeAdrenoCsCp.hpp`: consumes the ring on CP_RB_WPTR writes and decodes the packets) for
hw_init, this unit's running-GPU model (`tests/FakeAdrenoA6xxGpu.hpp`: the CP writing CACHE_FLUSH_TS fences and raising
CP_CACHE_FLUSH_TS, IB registers, a submit that hangs, the bus-halt acknowledges), the AdrenoGmu firmware model for the OOB votes, and a
virtual clock. The unit is in no kernel image until the integrator lists it; it is built for AArch64 only.

## Open gaps

| Gap | Cause |
|---|---|
| A605, A608, A613 | No public source gives their chip ids, firmware or tables (document 19). |
| A616, A620, A662 (KGSL-only parts) | Added from AdrenoA6xx.Kgsl.md with unit-local adreno_gmu::ChipInfo rows (the AdrenoGmu catalog has none; integration request). Decision: each takes the Linux rules of the part whose tables it shares (A616: A615; A620: A621; A662: A660, matched only with its `qcom,adreno-gpu-a662` compatible because chip id 6.6.2.1 is no Linux part); KGSL's own hang, ROQ and CGC-delay values are not used. |
| KGSL start order (7.6) | The document says the mainline driver follows Linux (7.2); KGSL's values are recorded there, not used. |
| Preemption (10.7, 10.8) | Linux runs one ring on A6xx; the KGSL multi-ring protocol is not implemented. The device core runs ring 0 only; CP_SW is decoded and ignored. |
| CP_LPAC_PROG_FIFO_SIZE offset | 7.2 step 15 writes it on A660-family parts, but the A6xx Registers companion does not list it. `generate_tables.py` now takes the offset (0x0b34) from AdrenoA7xx.Registers.md (same CP block; it also matches the KGSL a6xx register header of the reference tree) into `AdrenoA6xxRegisters.hpp`, and fails if the A6xx companion ever lists it. The companion should list it. |
| Snapshot cluster numbering | Main document 6.4 numbers the clusters NONE 0, FE 1 ... PS 6 (the Mesa enum); Tables.md section 5 numbers them FE 0 ... PS 5, VPC_PS 6, NONE 7. The Linux a6xx_gpu_state.h of the reference tree uses the Tables numbering, and so does the unit. |
| Snapshot rules not in the document | Taken from the Linux state capture of the reference tree: the FE row at 0x9807 is read on the a660 family only; the PS row without a select (0x9200...) is read as VPC_PS on the a650 family; a660_registers only on the a660 family; the A621 GPU CC list on the A621, the A623's on the A623, the A6xx list elsewhere; the GMU lists only on GMU parts (and the GX block only with GX on); the VBIF test bus writes TEST_BUS2_CTRL0 = 0 before the TEST_BUS1 XIN-core reads. |
| No UBWC row for a SoC (SM4350 and others) | The document's UBWC table has no row; Linux fails the probe there (qcom_ubwc_config_get_data), fact taken from the reference tree. The unit does the same (`ProbeError::NoUbwcConfig`), so SM4350 "holi" A619 does not start (its instance reports "bad node: no UBWC configuration for this SoC"). |
| Mesa device table match when revn is 0 | The document's table matches GPU ids; for chips without a revn the GPU id is derived from the chip id (Mesa fd_dev_gpu_id, fact from the reference tree). |
| MEM_POOL write order, busy counter on wrapper parts | Taken from the reference tree where the document leaves the order open: CP_MEM_POOL_SIZE before CP_MEM_POOL_DBG_ADDR, and the GMU busy counter (step 23) on all parts. |
| CP_PROTECT array length | The Registers companion lists CP_PROTECT as 32 entries; section 7.4 gives 48 slots on A650-class parts. The unit uses 48 (`kProtectSlotsMax`); the companion should be corrected. |
| CP_PROTECT_CNTL written twice | `adreno_cs::bring_up_cp` writes CP_PROTECT_CNTL 0xb again (with an empty table) after this unit's own protect programming; harmless (same value), removed by R1. |
| A612: which binding runs the RGMU | Linux drives the A612 on its `qcom,adreno-rgmu` node through the wrapper callbacks (no firmware, no OOB); KGSL runs the RGMU on its `qcom,gpu-rgmu` node. The unit follows the binding: KGSL's runs the RGMU (K3), Linux's stays on the wrapper path. Whether the RGMU firmware also works on a Linux-style node is open (AdrenoGmu.md 15.12). The Linux path's differences for an RGMU node (fenced writes, GMU idle check, keep-alive, preemption start; AdrenoGmu.md 15.12) are not followed: that node is driven exactly as a wrapper part. |
| A612 RGMU state capture | The GMU lists of Tables.md 5 (GMU CX/GX, GPU CC, RSCC) are those of a full GMU; KGSL's RGMU register dump is not in the document, so the capture of an RGMU part reads the GPU lists only. |
| A612 RGMU line names | The RGMU node's lines are found by KGSL's names `kgsl_oob` and `kgsl_rgmu`; a node that names neither is polled from the device's poll and deferred paths. |
| Per-draw state values the document leaves open | `AdrenoA6xxState` decides: SP_MODE_CNTL starts from CONSTANT_DEMOTION_ENABLE with ISAMMODE_GL (the field is in the companion, its value for GL/Vulkan texel rules is not stated); for block SB6_FS_TEX the sampler table is loaded as ST6_SHADER and the texture table as ST6_CONSTANTS (the companion lists the enums, not which table is which); lines 1 pixel wide and points 1 pixel (no wide lines or point-size ranges offered); the first vertex provokes (PC_CNTL 0); 64-fiber fragment waves. |
| hw_init's CP model | The CP model of the tests is AdrenoCommandStream's, written by that unit from its document, not an independent reading of this one. |
| Write-combined CPU mapping (8.1, 9.2) | The kernel has no write-combined mapping for DMA memory through `driver::DmaBuffer`; the unit maps buffers cacheable and cleans them after CPU writes (`clean_at`, `Ring::commit`, `Memptrs::clean`) and invalidates before reads. Same visibility, more cache maintenance. |
| AHB fence wait in the interrupt routine | 14.2 step 1 polls GMU_AO_AHB_FENCE_CTRL every 1 us for 100 us; an interrupt routine may not wait on the time source, so the routine re-reads it up to 100 times (`kFenceSpinReads`) and, if it stays closed, claims the interrupt without reading the status (it stays pending and comes again), keeping the keep-alive on. The deferred half does steps 3-8. |
| `speed_bin` nvmem cell (7.1 step 2) | Read from the device-tree blob (driver::uefi_device_tree), not through `driver::IPlatformBus`, which has no cell reader (R4). The GPU node is found in the blob by its name and first compatible (`PlatformDevice::node` is the bus's own index, not an FDT offset); a blob with no such node, or with two, fails the start ("the device tree is not the bus's"). The nvmem provider is assumed to be a memory-mapped fuse block (QFPROM) whose `reg` is its window, as on every A6xx SoC; a provider behind another bus is not handled. The cell is read one byte at a time; QFPROM reads are not known to need a wider access. The bin's `supported_hw` mask is kept but selects no OPP (the OPP table is not read yet). |
| User-mode firmware helper (8.1) | The third SQE lookup of the document (the user-mode helper) has no counterpart in the kernel; `driver::IFirmwareSource` is the system firmware folder. `load_sqe` tries `qcom/<name>` and `<name>`. |
| CP_HW_ERROR does not start recovery | 14.2 step 5 only decodes and reports it; the stopped CP is then caught by RBBM_HANG_DETECT or the software hang check, as in Linux. |
| Snapshot consumer | The capture is kept in the device (`last_snapshot()`); nothing writes it out yet (no devcoredump-like facility in the kernel). |
| Graphics device on AArch64 (I4b-2) | `graphics::IGraphicsDevice` and its descriptor structures hold floats, which the AArch64 kernel is built without (`-mgeneral-regs-only`), so `AdrenoA6xxGraphicsDevice.hpp/.cpp` compile to nothing there (`ADRENO_A6XX_GRAPHICS_DEVICE`) and the instance offers no `graphics_device()` on the only architecture an A6xx exists on. The device itself uses no floating point (soft-float for viewports, LOD and clear values). Request R10. |
| Graphics device: what the model cannot show | AdrenoA6xxGraphicsDeviceTest checks clears, loads and stores pixel by pixel and the registers each draw sees, but the model does not run shaders: no drawn pixel was ever checked. LRZ is always off (no LRZ buffer). Features not offered (refused): multisampling, layered and mip-level targets, compute, queries, copies, storage, tessellation and geometry, stream output, UBWC compression of images (TILE6_3 without flags), sRGB, wide formats. AdrenoA6xxGpuMemory's 64 buffers bound the resources a device can hold (each buffer, image plane and shader one). |
| RB_MRT[i].PITCH / ARRAY_PITCH shift | AdrenoA6xx.Registers.md calls both "whole register: uint"; the device writes bytes >> 6 (16 and 29 bits), as every other A6xx pitch register is encoded and as the register database the document came from has it. The document should say so. |
| Sysmem clears and the render mode | After the 2D clears of a sysmem pass `emit_sysmem_pass` sets RM6_DIRECT_RENDER again before the draws (the 2D engine leaves the CP in RM6_BLIT2DSCALE, and the draw-state groups' SYSMEM bit is matched against the render mode); 11.5 does not list this step. |
| No GPU scheduler in front of the ring (I4a) | A submit's in-fences (fence fd, syncobjs) are waited for inside GEM_SUBMIT before the job is written; VM_BIND ops run inside the ioctl after their in-fences and hand back an out fence that is already signalled. Linux returns at once and its scheduler waits. The order the GPU sees is the same; a process that submits work whose in-fence only a later ioctl of the same thread would signal blocks (DRM refuses wait-before-submit syncobjs anyway). Queue priorities map to ring p / 3 (one ring) but there is never a backlog for the scheduler priority to order. |
| CPU_PREP in VM_BIND mode | The submits of a VM_BIND file list no buffers, so the file cannot tell which object a submit used: every object waits for the file's last submit. Linux attaches the fences to the VM's reservation object with BOOKKEEP usage; whether its CPU_PREP waits on those for NO_SHARE objects is not in the document. Waiting longer is never wrong, only slower. |
| GEM backing is physically contiguous | `driver::DmaBuffer` hands out one block per object, so a large GEM object needs that much contiguous device memory (ENOMEM otherwise); there is no scatter-gather page allocator for GPU objects. VM_BIND `physical_run` therefore answers one run per object. |
| No GPU memory shrinker | GEM_MADVISE stores the advice; nothing purges DONTNEED objects, so `retained` is always 1 (true: the backing still exists). |
| MSM_PREP_BOOST / MSM_WAIT_FENCE_BOOST | Accepted; the unit runs the GPU at one operating point (no DCVS: the OPP table is not reachable, R4), so there is no clock to raise. |
| Errno values outside adreno_cs::uapi::Err | EIO, ENOSPC, ETIMEDOUT, ETOOSMALL and EMFILE are returned as `msm_errno::k*` casts of the enum, ENXIO and EAGAIN as `perfcntr::k*`, until R8 adds them. |
| Facts from the reference tree (I4a) | Where AdrenoCommandStream.md 17 is silent, from the Linux msm driver (facts, code not copied): GET_PARAM needs len 0 and SET_PARAM len 0 except COMM/CMDLINE (at most PAGE_SIZE); GEM_INFO refuses a non-zero pad, a non-zero len for the immediate operations (MMAP_OFFSET, IOVA, SET_IOVA, GET_FLAGS) and answers ENOENT for an unknown handle; SET_NAME turns non-printable characters into '_'; GET_NAME/GET_METADATA answer ETOOSMALL for a short buffer and the length alone without a pointer; SET_IOVA at another address drops the mapping and answers EBUSY; SUBMITQUEUE_CLOSE of id 0 or an unknown id ENOENT; GEM_SUBMIT and VM_BIND on an unknown queue ENOENT; syncobj entries read min(stride, 16) bytes, in-syncobj flags only RESET, out-syncobj flags 0, an unknown out syncobj EINVAL; kernel-chosen fence numbers cycle through 1..INT_MAX and a user fence number in use is EINVAL; WAIT_FENCE on an untracked fence returns 0 and running out of time ETIMEDOUT; CPU_PREP with no time left EBUSY. |
| File context ids | `open_file` numbers files from 16 upward (wrapping after 2^32 - 16 opens); AdrenoA6xxGpu skips the page-table switch when the same context id ran last, so two live files sharing an id after a wrap could skip a switch. |
| System cache (E4) on a board | Only GMU parts have the LLC slices (9.6); `AdrenoA6xxGmuPower` activates them through an `IAdrenoGmuLlcc` that no unit provides through `DriverServices` yet (R6), and GMU parts do not start (above). |
| Render-pass points (J8, 11.5) | Decided here where the document is silent: the bin grid starts at the render area's origin; bins are visited pipe by pipe and row by row inside a pipe, the bit in VSC_CHANNEL_VISIBILITY being the bin's index in its pipe ((y - pipe y) x pipe w + (x - pipe x)); every per-bin RM6 marker carries the uses-GMEM flag; binning step 11 also writes VFD_RENDER_MODE back to RENDERING_PASS and the caller's RB_RENDER_CNTL (step 1 set FS_DISABLE); a GMEM pass without hardware binning writes the same rendering bin-control value; sysmem fast clears are bracketed by CCU colour and depth flushes before and after; the local skip-IB2 value 0 after the global 1 follows the document as written. Step 5.4 says the draw and primitive stream pitches are
multiples of 0x4000, but AdrenoCommandStream's `vsc_layout` starts from pitches of 0x440 and 0x1040 (rounding only estimates to 0x4000), so the
pass checks dword alignment and the 64-byte limit slack only. |
| Performance-counter points (K1) | A select is written after CP_WAIT_FOR_IDLE (the document gives no ordering rule); reads copy both halves with one CP_REG_TO_MEM to an 8-byte aligned target; CP_LOAD_STATE-style batch selects are not used. The allocator is single-owner. The IFPC power-up list that would keep selects across power collapse is K2's gap. |
| OPP table not reachable (7.1, 15.2 step 1) | The `operating-points-v2` table is a child of the GPU node without a compatible; `driver::IPlatformBus` lists only nodes with one, so the unit cannot read the OPP levels (or match them against the speed bin). It uses the core clock's current rate (`IResourceControl::clock_rate`) as the only OPP; start fails with "no GPU frequency" when that rate is 0. MAX_FREQ is that rate. Request R4. |
| Zap shader (8.3, D3) | The `zap-shader` child (memory-region, firmware-name) could now be read from the blob as C6 does, but no `IAdrenoGmuSecureWorld` (the SCM PAS loader) exists in the tree or in `DriverServices` (R5): the unit passes no secure world and skips the aperture call; parts that need a zap shader cannot leave secure mode yet. `DriverServices::firmware_call` is the bare SMCCC conduit; the PAS protocol and the MDT loader belong to a Qualcomm SoC support unit. |
| SMMU context bank location (9.1) | The document gives the bank registers, not where bank 0 sits in the SMMU window. The unit reads SMMU_IDR1 (offset 0x4: PAGESIZE bit 31, NUMPAGENDXB 30:28, NUMCB 7:0) and places the banks at 2^(NUMPAGENDXB+1) pages, global space 1 at page 1: facts of the ARM SMMU v2 architecture, not of the document. The input-address size is fixed at 48 bits (IDR2 not read). |
| SMMU global setup | Stream matching (SMR, S2CR, CBAR) is left as the boot firmware programmed it, as in AdrenoCommandStream; the unit only programs bank 0. A board whose firmware leaves the GPU stream unmapped faults on the first access. |
| A612 on Linux's RGMU binding | Driven as a wrapper part (1.2, the a610 family): the node's `cx`/`gx` domains and `gmu` clock are assumed to be there; no RGMU firmware is loaded. With KGSL's binding the RGMU runs (K3). |
| CX collapse after force-off (15.6 step 3) | `IAdrenoGmuDomains` (wait for the CX GDSC to collapse) has no provider in `DriverServices`; without one `AdrenoA6xxWrapperPower::force_off` reports Unsupported and does not wait. Request R5. |
| Bank programmed after stop | `stop()` frees the kernel table and the bank's memory but leaves bank 0's TTBR1 pointing at it while the GPU is off (the bank is in the SMMU, not the GPU block); the next start reprograms it. Nothing uses the bank while the GPU is unpowered. |
| Format sizes (J1) | Formats.md lists hardware codes, not sizes: block bytes, block size, component count and planes come from the API format names (bit widths spelled out; ETC/DXT/RGTC/LATC/BPTC 4 x 4 blocks of 8 or 16 bytes; ASTC 16 bytes) in `generate_tables.py`. |
| Format-implied swizzles | The document gives no default swizzle per API format (L8 -> XXX1 and so on); descriptors take the final SWIZ values from the caller. X24S8 sampling as Z24_UINT_S8_UINT (Mesa, has_z24uint_s8uint) is not in the document and not done: the table's 8_8_8_8_UINT is used. |
| Layout points the document leaves open (J2) | Decided from the Mesa layout code (facts from the reference tree, code not copied): the 16/32-row height alignment applies to tiled levels only; the last level's 4-row alignment to every layout; arrays are layer-first with the layer size aligned to 4096; the 3D slice size is minified in both dimensions (>> 2 per level; the document says "halve") and freezes when the pitch stops halving, the aligned height does not fit or the size leaves 4 KiB alignment; UBWC metadata of a level exists only for TILE6_3 levels, the level pitch is align(minify(meta_w0), 64) and rows align(minify(meta_h0), 16 or 64); a UBWC level's pixel data ends 4 KiB aligned; a tiled request with a non-power-of-two cpp or cpp above 64 is laid out linear; a tiled image whose level 0 is narrower than 16 texels uses the linear rules (base alignment 64); no UBWC for 1-byte non-YUV formats without has_8bpp_ubwc, packed 4:2:2, P010-class and 3-plane formats. |
| TILE6_3 swizzle on hardware | 9.4 says the algorithm comes from Mesa's CPU tiling code only; the bijection test proves it is a permutation of the macrotile rows, not that it matches the GPU (document section 19). |
| Descriptor points (J4) | From the reference tree: UBO SIZE counts 16-byte vec4s; MIN_LAYERSZ is the last level's slice size (a value beyond the 4-bit field is refused for views of several levels and written masked for one-level views, as Mesa does); MIN_LOD_CLAMP is stored relative to the base level; MUTABLEEN only on TILE6_3 levels; the swap follows the image's tiling, the tile mode the base level's; the texel-buffer base steps down by 64 bytes at most twice for element sizes that do not divide the misalignment. A planar texture with UBWC metadata is refused (Unsupported): the multi-plane descriptor has no per-plane metadata address in the document. MIPLVLS is not a multi-plane field, so planar views have one level. |
| GMEM points (J5) | The sysmem depth cache uses the FULL size (no property gives a sysmem fraction). A GMEM-mode cache offset inside a 4 KiB page (the 2 KiB depth cache of the 132 KiB / 128 KiB parts) is rounded down to the page, the unit of RB_CCU_CNTL's offset fields. The UV buffer of a planar target follows colour buffer 0. When 11.3 step 2 would grow a dimension already at its minimum bin size the other one grows; both minimal and still too big: DoesNotFit. More bins per pipe than VSC_PIPE_CONFIG's 6-bit W/H: TooLarge. CONCURRENT_RESOLVE is the caller's: no property says which parts support it. |
| 2D-engine points (J7, 11.9) | Decided from Turnip (facts from the reference tree, code not copied): the IFMT follows the widest channel of the destination (4/5/8 bits UNORM8 or INT8; 10/11 bits FLOAT16 or INT16; 16 bits FLOAT16 for floats, INT16 for integers, FLOAT32 for normalized; 32 bits FLOAT32 or INT32); UNORM8_SRGB for sRGB destinations; UNORM8 for Z24S8 (and SNORM8 through UNORM8 with the sign-extended code); FLOAT16 for 9_9_9_E5 copies; SP_A2D_OUTPUT_INFO HALF_PRECISION for 16-bit float and 11_11_10 sources, its type UINT/SINT/FLOAT by the destination, 10_10_10_2_UNORM_DEST output as 16_16_16_16_FLOAT; IS_SRC_YUV for Z24_UNORM_S8_UINT_AS_R8G8B8A8 copies; inclusive rectangle maxima; fill colours: FLOAT16 as the half rounded toward zero, FLOAT32 normalized as the float of code / max rounded to nearest, Z24S8 as (d, d >> 8, d >> 16, s); Z24S8 depth-only writes blend colour ONE/ZERO and alpha ZERO/ONE, stencil-only the opposite; QCTDD04536579 waits for idle again before clearing bit 24. Not done: planar YUV sources (the YUV conversion bits are not in the document) and 9_9_9_E5 fills (no per-channel encoding): both refused. |
| LRZ points (J6, 11.6) | From Turnip: A6xx fast-clears only to depth 0.0 and 1.0 (other values take the 2D-engine clear); the uncovered rows of a partial fast clear are cleared after LRZ_FLUSH and a UCHE clean, in rows of 2048 bytes; after a normal clear the flag area is filled with ones; Z_WRITE_ENABLE carries the depth-write state; DIR_WRITE with depth writes on direction-tracking parts; EQUAL, NEVER and depth-unwritten ALWAYS/NOT_EQUAL or direction changes skip LRZ for the draw instead of invalidating; stencil that may kill disables LRZ writes for the rest of the pass. GRAS_LRZ_BUFFER_BASE alignment 256 bytes is this driver's choice (the array-pitch unit); the document gives none. GRAS_LRZ_DEPTH_VIEW is not in the Registers companion, so the metadata's saved depth view is reserved but never written by the CP path here. |
| Resolve points (J7, 11.7) | The packing of clear colours above 32 bits (channel by channel into DW1..DW3), Z24S8 as depth in 23:0 and stencil in 31:24, sample 0 for integer and depth MSAA stores, and leaving the system-buffer registers unwritten on a pure GMEM clear are this driver's readings (Turnip packs through util_format, same layout). RB_RESOLVE_WINDOW_OFFSET and RB_RESOLVE_CNTL_3 are per-bin state (J8). |
| Command-stream points (J7) | From Turnip where the document is silent: compute writes SP_CS_KERNEL_GROUP_X/Y/Z = 1 and the global size as local x groups; the border-colour table base is 128-byte aligned; the time-stamp events write to a caller-given scratch target. |
| PERFCNTR_CONFIG facts from the reference tree (I5) | AdrenoCommandStream.md 17.6 gives the structures, the stream's checks and the sample layout, not the rest; from the Linux msm driver (facts, code not copied): the kernel's group list is the a6xx counter description without RBBM, with CP counter 0 and SP counter 0 reserved; a configuration without STREAM is a per-file reservation (no countables pointer, no period, no buffer size) and with STREAM a single global stream (EBUSY for a second); a stream's counters come from the end of each group; the available count is the group's counters minus the stream's (for a reservation) or minus the largest reservation of any file (for the stream); a duplicate group, an nr_countables above the group's counters and a missing countables pointer are EINVAL (not EFAULT); E2BIG is reported after the whole group array; the buffer must be larger than one sample; samples need memptrs.perfcntr_fence to equal the select fence, a full FIFO drops the sample and restarts the sequence, reads return one contiguous run and EAGAIN for a zero-length or empty non-blocking read; while a stream is open the page-table switch skips the counter SRAM reset. The countables are written to the select registers as given (not checked against the countable lists), as Linux does. |
| PERFCNTR_CONFIG differences | `adreno_cs::uapi::validate_perfcntr` (AdrenoCommandStream) answers EFAULT for a missing countables pointer, counts free counters without the reservation/stream split and has no duplicate, one-sample-buffer or non-STREAM rules, so the unit does these checks itself and only reuses the structure parsers. Groups with no countables are not programmed (Linux emits an empty type-4 write). Without a thread (early boot, KernelStubs) samples are taken when a read or poll finds one due, not by a timer; a sampling thread waits on the time source's microseconds, so a period below 1 us is sampled every microsecond. A select programming the ring refuses (ring full for 1 s) leaves the stream without samples until the next power-up. On GMU parts Linux holds IFPC off around each sample (`sysprof_setup`, the performance-counter OOB of AdrenoA6xx.md 15); GMU parts do not start here (H2), so this is not done. |
| GMU parts do not start | Their power side is written and tested (`AdrenoA6xxGmuPower`, H2, D2, E4), but it needs the RPMh command database (votes, RSC addresses) and the GMU's own IOMMU stream (`IAdrenoGmuMemory`), and neither has a provider in `DriverServices` (R5, R6); the GPU node's OPP table is not on the bus either (R4). Start therefore stops at "GMU parts: no RPMh command database or GMU memory provider" before loading anything. Once the providers exist, `make_power` builds an `AdrenoA6xxGmuPower` from them, calls `prepare()`, hands `oob()` to the device core and `set_fault_notify(AdrenoA6xxGpu::power_fault_routine)`. The AOSS, LLCC, secure world and domain provider are optional there (ACD off, no system cache, software fuse, collapse Unsupported). |
| GMU power on hardware | AdrenoA6xxGmuTest runs against the AdrenoGmu unit's firmware model, not a GMU: the boot handshake, the HFI exchange and the RSC are that model's reading of AdrenoGmu.md. The test board adds one behaviour of its own: the firmware leaves its slumber state (RPMH_POWER_STATE 0) when the legacy GX-rail request writes BOOT_SLUMBER_OPTION = 0, so the idle wait of the next slumber can pass. Warm boots (TCM retention) are never taken: always cold, as KGSL does. |

## Integration requests

### R1: `adreno_cs::program_protect` with 48-slot A6xx tables
- File: src/Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsInit.hpp/.cpp, AdrenoCsGeneration.cpp (A6xx `protect_count`)
- Change: give `program_protect` a `slots` parameter (count_max: 32 on a630_protect, 48 on a650/a660/a690_protect) used for the size check and
  the last slot, instead of `cp_registers(A6xx).protect_count` = 32.
- Why: AdrenoA6xx.md 7.4 writes the last entry to slot 47 on 48-slot tables; with 32 the a650-family tables (39, 41, 35 entries) are refused.
- Without it: the A6xx unit programs the protect table itself (`AdrenoA6xxHwInit`, `program_protect_table`), tested by AdrenoA6xxHwInitTest.

### R2: Linux CGC delay/hysteresis for A615 and SM7150 A618 in the AdrenoGmu catalog
- File: src/Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuCatalog.cpp (rows 0x06010500 and 0x06010800 `qcom,sm7150`)
- Change: none required by this unit; noted for the AdrenoGmu owner. AdrenoA6xx.md 15.4 (the mainline rule) gives 0x10111/0x5555 to A615
  (revn 615) and to the SM7150 A618 (no revn); the AdrenoGmu catalog gives them KGSL's 0x111/0x555.
- Why: one source of truth for the CGC triple.
- Without it: the A6xx unit passes a copy of the `ChipInfo` with its own triple (`AdrenoA6xxChip::cgc`) to `adreno_gmu::set_clock_gating`.

### R3: `adreno_cs::CpPipe` defined twice
- File: src/Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsInit.hpp and AdrenoCsFault.hpp
- Change: one definition of `CpPipe` (the two have different enumerators: Init's `Dde0, Dde1`, Fault's `DdeBr, DdeBv, Count`), or a rename of one.
- Why: no translation unit can include both headers, and the device core needs hw_init (AdrenoCsCp.hpp includes AdrenoCsInit.hpp) and the hang
  check and recovery (AdrenoCsFault.hpp). The A3xx and A5xx units report the same clash.
- Without it: the unit keeps every use of AdrenoCsFault.hpp in `AdrenoA6xxHang.cpp` and `AdrenoA6xxInterrupts.cpp`, behind headers that name
  neither (`AdrenoA6xxHangMonitor` holds the adreno_cs hang check through a `UniquePointer` to a declared type).

### R4: child nodes and nvmem cells through `driver::IPlatformBus`
- File: src/Hardware/Driver/PlatformBus.hpp (and the device-tree bus behind it)
- Change: a way to iterate a node's child nodes without a compatible and read their properties (the GPU's `operating-points-v2` table with
  `opp-hz`, `opp-level`, `opp-supported-hw`; the `zap-shader` child's `memory-region` and `firmware-name`), and to read the bytes of an
  nvmem cell referenced by `nvmem-cells` (`speed_bin`). AdrenoA3xx asks for the same child-node access (its R2).
- Why: AdrenoA6xx.md 7.1 steps 1-2 and 8.3; without them the OPP table, the speed bin and the zap shader cannot be used.
- Without it: the core clock's current rate is the only OPP and no zap shader is loaded. The speed bin no longer waits for this request: the
  unit reads the cell from the device-tree blob itself (C6); a bus-level cell reader would replace `AdrenoA6xxSpeedBin`'s blob walk.

### R5: `IAdrenoGmuDomains` and `IAdrenoGmuSecureWorld` providers in `DriverServices`
- File: src/Hardware/Driver/DriverServices.hpp and the platform's power-domain / SCM support unit
- Change: services that give the GDSC collapse wait (`force_off_and_wait`, `synchronized_off`) and the SCM calls (PAS, aperture) to a GPU unit.
- Why: AdrenoA6xx.md 15.6 step 3 (wait for CX to collapse before power-up) and 8.3 (zap shader).
- Without it: force_off reports Unsupported and recovery powers up without the wait; no secure-world calls.

### R6: `IAdrenoGmuLlcc`, cmd-db and AOSS providers in `DriverServices`
- File: src/Hardware/Driver/DriverServices.hpp and the Qualcomm SoC support unit (LLCC, cmd-db, AOSS QMP)
- Change: services a GPU unit can reach for the LLCC slice activation (`IAdrenoGmuLlcc`), the cmd-db lookups and the AOSS messages that the
  AdrenoGmu power cycle takes.
- Why: AdrenoA6xx.md 9.6 (system cache) and 15.1-15.3 (GMU parts); AdrenoA7xx leaves the same pointers null.
- Without it: GMU parts (A615 and up) do not start, and no part uses the system cache.

### R8: EIO, ENOSPC, ETIMEDOUT, ETOOSMALL, ENXIO, EAGAIN and EMFILE in `adreno_cs::uapi::Err`
- File: src/Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsUapi.hpp (and `err_name`)
- Change: add `Io = 5`, `NoSpace = 28`, `TimedOut = 110`, `TooSmall = 525`, `NoDevice = 6`, `Again = 11`, `MFile = 24` (the last three for
  PERFCNTR_CONFIG and its stream: no counter state, an empty non-blocking read, no descriptor).
- Why: the MSM ioctls return them (AdrenoCommandStream.md 17: WAIT_FENCE and CPU_PREP time out; GET_NAME/GET_METADATA with a short buffer;
  SET_IOVA over a mapped range; a lost GPU).
- Without it: `AdrenoA6xxFile.hpp` defines them as `msm_errno::k*` casts of the enum (same values, `err_name` does not know them).

### R9: route the MSM render node to `AdrenoA6xxInstance::open_file`
- File: src/Process/LinuxRenderNode.hpp/.cpp (or the render-node layer for platform GPUs), and the integrator's node registration
- Change: for a started AdrenoA6xx instance, open one `AdrenoA6xxFile` per open of the render node, dispatch DRM_IOCTL_MSM_* (command numbers
  0x00-0x0E, structure sizes `msm_args::k*`) to `AdrenoA6xxFile::ioctl` after copying the structure in (and back for RW ones; the `value`
  out-parameter is the ioctl's return, PERFCNTR_CONFIG's stream descriptor), DRM_IOCTL_GEM_CLOSE
  to `close_handle`, mmap of a GEM offset to `mmap_acquire`/`mmap_release`, and provide `IAdrenoA6xxUserMemory` (copy from/to the process)
  and `IAdrenoA6xxSync` (the process's sync files and DRM syncobjs, waiting on and exporting `driver::FenceTimeline` fences, and
  `open_perf_stream`: an anonymous "[msm_perfcntrs]" file whose read, poll and release call `AdrenoA6xxPerfcntrs::stream_read`,
  `stream_readable` and `stream_release`; O_NONBLOCK as `nonblock`; every stream closed before the instance stops). CAP_PERFMON and
  CAP_SYS_RAWIO decide `perfmon_capable` and `privileged`.
- Why: AdrenoA6xx.md 17; Mesa freedreno/turnip open the render node and use these ioctls.
- Without it: the file layer is reached only from the host tests.

### R10: Graphics3D interfaces in the AArch64 kernel
- File: the AArch64 kernel build (cmake/, the flags of src/Graphics/Graphics3D users) or src/Graphics/Graphics3D/IGraphicsDevice.hpp
- Change: either let the AArch64 kernel build the Graphics3D device layer with floating point enabled (and the FP/SIMD state saved for the
  threads that use it), or give `graphics::IGraphicsDevice`'s float fields (viewport, clear values, sampler LOD, blend constants) an
  integer-bit form that compiles under `-mgeneral-regs-only`.
- Why: AdrenoA6xx GPUs exist only on AArch64 SoCs; `AdrenoA6xxGraphicsDevice` (and the A7xx unit's) are compiled out there.
- Without it: the device runs only in host tests; the kernel's A6xx instance offers the render node and the shader backend but no
  `graphics_device()`.

### R7: the KGSL-only parts in the AdrenoGmu catalog
- File: src/Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuCatalog.cpp
- Change: rows for the A616 (0x06010600), A620 (0x06020000) and A662 (0x06060201) as AdrenoA6xx.Kgsl.md gives them.
- Why: AdrenoA6xx.md 1.2 and the Kgsl companion; `adreno_gmu::find_chip` does not know these chip ids.
- Without it: the unit keeps its own adreno_gmu::ChipInfo rows for them (`kGmuA616`, `kGmuA620`, `kGmuA662` in AdrenoA6xxCatalog.cpp), reached
  through `ChipEntry::gmu`.

## How to check

```
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx --clean
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx --test AdrenoA6xxHwInitTest
python3 -I src/Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/generate_tables.py    # regenerates the six generated headers
```

Tests: AdrenoA6xxCatalogTest, AdrenoA6xxUbwcTest, AdrenoA6xxHwInitTest, AdrenoA6xxProbeTest, AdrenoA6xxMemoryTest, AdrenoA6xxInterruptsTest,
AdrenoA6xxGpuTest, AdrenoA6xxPowerTest, AdrenoA6xxParamsTest, AdrenoA6xxRegistrationTest, AdrenoA6xxFormatTest, AdrenoA6xxLayoutTest,
AdrenoA6xxDescriptorsTest, AdrenoA6xxGmemTest, AdrenoA6xxCommandStreamTest, AdrenoA6xxBlitTest, AdrenoA6xxLrzTest, AdrenoA6xxResolveTest,
AdrenoA6xxRenderPassTest, AdrenoA6xxPerfCountersTest, AdrenoA6xxSpeedBinTest, AdrenoA6xxSnapshotTest, AdrenoA6xxRgmuTest, AdrenoA6xxGpuThreadsTest,
AdrenoA6xxFileTest, AdrenoA6xxFileThreadsTest, AdrenoA6xxPerfStreamTest, AdrenoA6xxPerfStreamThreadsTest, AdrenoA6xxStateTest,
AdrenoA6xxGraphicsDeviceTest, AdrenoA6xxGmuTest. All but the three threaded tests run single-threaded (`tests/KernelStubs.cpp`). AdrenoA6xxGpuThreadsTest (`tests/HostThreads.cpp`) runs the
device core with its DeferredWork thread, four submitter threads (240 fences, all completed in sequence order), a reader of the always-on
counter, a thread that suspends and resumes the GPU 20 times meanwhile, and a stop() while another thread pumps the device, on the A610, A630
and A650. It was also built with `-fsanitize=thread` instead of address/undefined (same sources and flags as the manifest line, output in
build/hosttmp/AdrenoA6xx-tsan/) and run three times: no ThreadSanitizer report. AdrenoA6xxPerfStreamThreadsTest runs the stream's sampling
thread on the real clock (200 us periods) with a blocking reader reassembling 400 samples, two pollers, three files reserving and dropping
counters, and a power thread losing and restoring power under the device lock; then release while sampling, and the destructor with a stream
left open. It too was built with `-fsanitize=thread` (build/hosttmp/AdrenoA6xx-tsan/) and run four times: no ThreadSanitizer report.

Last run (wave 2, review after pass 6, with --clean): "compile aarch64: ok (30 sources, 0 warnings)", all 31 tests passed under ASan and UBSan, "driver-unit-check:
AdrenoA6xx passed".

On real hardware look first at the instance's status text (`identified`, then the start failure reason, such as "GMU power cycle not
available" on GMU parts or "bad node: ..."), and at `last_init()` (the hw_init step that failed) for a wrapper part.
