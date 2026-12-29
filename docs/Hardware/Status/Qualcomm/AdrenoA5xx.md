# Qualcomm Adreno A5xx: state of the driver unit

The unit `src/Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx` (manifest `Driver.unit`, name `AdrenoA5xx`, namespace
`hardware::adreno_a5xx`) drives the fifth Adreno generation (A505 to A540, Snapdragon MSM8937 to MSM8998). It is built for the AArch64
kernel image (`arch: aarch64`) and links the wave 1 units `AdrenoCommandStream` and `Ir3` (`needs:`), the first for PM4 framing, the ring, memptrs, the CP
firmware container, `CP_ME_INIT`, the protect-entry encoding, the A5xx submission sequence and the preemption-record layout, the second for the shader compiler, the CP_LOAD_STATE4 code load,
the private-memory sizing and the A3xx-A5xx completion of the output map. It is
written from [docs/Hardware/Qualcomm/AdrenoA5xx.md](../../Qualcomm/AdrenoA5xx.md) and its companions `.Registers.md`, `.Enums.md`,
`.Packets.md` and `.Formats.md`. **Nothing in it has run on hardware or in QEMU**: it is checked against host tests on the shared register
model (`tests/RegisterModel.hpp`), a virtual clock and fake memory, which are a reading of the same document.

State after wave 2, implementation pass 1: the `graphics::IGraphicsDevice` (J8) is done (`AdrenoA5xxGraphicsDevice`, with the rasterizer,
viewport, scissor, constant and stream-out-buffer helpers in `AdrenoA5xxRaster`), and `AdrenoA5xxRegistration` offers it as
`graphics_device()` once started. Buffers and images live in the GPU address space (`AdrenoA5xxGpuBuffer`, laid out by `compute_layout`),
shader modules are compiled by `compile_shader`, pipelines are built from `AdrenoA5xxProgram` and `AdrenoA5xxPipelineState` and checked by
emitting their state once, and command buffers become one job per frame: a draw IB (clears as draws, then the draws with the state that
changed) called from the sysmem or GMEM pass of `AdrenoA5xxRender`, submitted with `AdrenoA5xxDevice::submit` and waited for. Every checklist
item is done or recorded as a gap; the 3D device is not built on AArch64 (R9).

State after implementation pass 6: the shader program state (J3) is done (`AdrenoA5xxProgram`): TGSI compiled by the ir3 backend for the
chip, the stage facts read from its metadata, the 64 shared instruction units placed (both, the FS alone, the VS alone, neither; compute
preloaded up to 32 units), the HLSQ/SP stage registers with the constants in units of 4 vec4 (FS after the VS), private memory, the
CP_LOAD_STATE4 preloads (indirect through ir3, or inline), the varying linkage with the r0.x entries the A3xx-A5xx hang quirk needs, flat and
point-sprite modes, clip and cull distances, the FS system values and outputs, the vertex fetch, the stream-out programme and the compute
program with `HLSQ_CS_CNTL_0`. Only the `graphics::IGraphicsDevice` (J8) remained.

State after implementation pass 5: the command-stream side of rendering and compute (J1, J2, J4-J7) is done as stream builders over
`adreno_cs::StreamWriter`: the restore state, the sysmem and GMEM passes with bins, VSC pipes and the binning pass, fast clears, restores and
resolves, the LRZ clear and 2D copies (`AdrenoA5xxRender`), textures, samplers, border colours, SSBOs and UBOs through `CP_LOAD_STATE4`
(`AdrenoA5xxDescriptors`), draws and compute dispatches (`AdrenoA5xxDraw`), depth, stencil, LRZ and blending (`AdrenoA5xxPipelineState`)
and queries (`AdrenoA5xxQuery`). The shader program state through the Ir3 unit (J3) and the `graphics::IGraphicsDevice` over it all (J8)
remain. After pass 4 the unit was **registered** (`register: hardware::adreno_a5xx::register_adreno_a5xx`, description `adreno-a5xx`,
kind `Gpu`, devicetree compatible `qcom,adreno`) and offers `probe()` (identification) upward; the 3D device (`graphics_device()`, J1-J8)
remains. Pass 4 added the registration with the SMMU context bank and the node description (K1), the kernel-to-user parameters over the
`adreno_cs` UAPI (K2) and frequency scaling (K3). Before that, passes 1 and 2 (generated tables, chip catalogue and identification, clock gating, static
init, GPMU firmware and power init, resume/suspend, interrupts, surface and LRZ layout, crash dump, power sequences, firmware loading, rings
and the CP start) and pass 3 (the GPU address space over the `adreno_cs` SMMU tables (E1), the submission sequence with fences and
retirement (F4), the preemption state machine with its watchdog (F5), the zap shader with MDT parsing and the PAS calls (D3), the hang
check (H1), and the device `AdrenoA5xxDevice` that ties them together: start/stop, the interrupt line with deferred work and polling
(G3), runtime suspend after the idle delay (B5), recovery with blame, soft reset, power cycle, full init and resubmission (H2), system
suspend and resume, and the debugfs reset) were done.

## Checklist

In bring-up order. `[x]` done and tested, `[ ]` remaining, `[gap]` recorded under Open gaps with its cause.

### A. Tables and identification (1, 5, companions)
- [x] A1 Generator `generate_tables.py`: every register of the Registers companion (offsets, arrays with stride and count, fields, the six
      descriptor layouts) into `AdrenoA5xxRegisters.hpp`; the 48 enums and the 15 performance-counter groups into `AdrenoA5xxEnums.hpp`;
      the 69 type-7 opcodes, 34 events, 44 payload layouts and payload enums into `AdrenoA5xxPackets.hpp`; the format table into
      `AdrenoA5xxFormats.hpp`. Row counts checked by the script; spot values checked by AdrenoA5xxChipTest.
- [x] A2 Chip catalogue (1): chip IDs (A530 has two), GMEM, SP cores, default highest bank bit, register file, wave granularity; the
      quirks of 16 as flags; CP firmware, GPMU and zap image names; autosuspend delay; ring count; CP queue sizes and `PC_DBG_ECO_CNTL`
      primitive-buffer sizes (7 step 11, 12); clock-gating variant (15); VBIF XIN mask (15). (The `CP_ME_INIT` workaround dword comes from
      `adreno_cs::a5xx_ucode_workarounds` at F2.)
- [x] A3 Device-tree identification (1): `qcom,adreno-XYZ.W`, `qcom,adreno-%08x`, the `qcom,chipid` property (big-endian cell); exact
      match against the catalogue, unknown IDs refused.
- [x] A4 Speed bins (1): the bin byte to the `opp-supported-hw` mask (0x80 without the cell), OPP filtering and the fast rate (highest
      enabled point), voltage of the fast rate for the AGC message.
- [x] A5 Highest bank bit (9): the per-SoC table keyed by the machine compatible; an SMEM value in range wins; A510 on MSM8956/8976
      without one refuses to start (Linux BUGs) with a status text instead.
- [gap] A6 OPP table and speed-bin fuse read from the devicetree (`operating-points-v2` children, `nvmem-cells`) through `IPlatformBus`.

### B. Resources and power (4, 7 "Power on", 15)
- [x] B1 Power on: GX domain (or nothing on the RPM-rail SoCs), supplies `vdd`/`vddcx`, core clock to the fast rate, `rbbmtimer` 19.2 MHz,
      every named clock of the SoC's list, the `gfx-mem` bandwidth vote; rollback on failure.
- [x] B2 Power off: core clock parked at 27 MHz, clocks, supplies, domain, bandwidth 0.
- [x] B3 Resume, A5xx part (15): small parts `RBBM_CLOCK_CNTL` = 0x55, clock gating on, bits 7:0 cleared; A530/A540 RB/CCU then SP domain
      through the GPMU with the 3 us settle and 20 us polls; a timeout fails resume.
- [x] B4 Suspend, A5xx part (15): VBIF XIN halt with the chip's mask and the 1 s poll, `RBBM_BLOCK_SW_RESET_CMD` on A510/A530; the
      read-pointer shadows are zeroed by the device (F1).
- [x] B5 Runtime power management: autosuspend after 66/250 ms idle (`AdrenoA5xxDevice::poll`), power up with the full init before the
      next submit; the read-pointer shadows zeroed at power down.

### C. Register initialisation (5, 7 steps 1-25, 15)
- [x] C1 Clock-gating table, three variants, table order (small-chip UCHE order CNTL2, CNTL3, CNTL4, CNTL), A540 GPMU delay/hysteresis,
      `RBBM_CLOCK_CNTL`, `RBBM_ISDB_CNT`; on and off.
- [x] C2 Static init steps 1-25 with every chip condition, in the kernel's order; hbb check (>= 13).
- [x] C3 `CP_PROTECT` table (18 entries of 5) through `adreno_cs::protect_entry_old`, checked against the document's values.

### D. Firmware (8)
- [x] D1 PM4/PFP: `qcom/<name>` then `<name>`, header dword not loaded, copied into GPU buffers (read-only), `CP_WHERE_AM_I` detection;
      a missing file fails start with the name (`AdrenoA5xxFirmware::missing()`, shown by the instance's `status()`); the GPMU IB in a read-only
      buffer, a GPMU image failing its checks leaves no IB (not fatal); release for the debug reset.
- [x] D2 GPMU `.fw2` container: every check of 8 (size, count, image ID 2, header length), the load IB of PKT4 chunks of at most 127
      dwords at `GPMU_INST_RAM_BASE + offset`, the buffer size `(n + n / 127 + 1) * 4`; truncation and bit-flip tests.
- [x] D3 Zap shader (8): node and `firmware-name`, the per-chip image name, MDT (ELF32) parsing with the `.bNN` segments, the reserved
      region fit and copy, PAS `auth_and_reset(13)` / `set_remote_state(0, 13)`, "not supported" remembered, the A506 CPZ retention.
      (`AdrenoA5xxZap`, through `IAdrenoA5xxSecureWorld`; the platform implementation over SCM is an integration request.)

### E. Memory (9)
- [x] E1 GPU address space through `adreno_cs` SMMU (one space, from max(16 MiB, aperture start)); kernel buffers mapped as section 9
      lists them (microcode read-only, preemption records privileged, counters unprivileged). (`AdrenoA5xxAddressSpace`, a single TTBR0
      table: see Open gaps.)
- [x] E2 Surface layout (9): pitch and height alignment, mip levels, linear small levels, layer-first arrays and cubes, 3D slices; LRZ
      buffer size and offsets.

### F. CP bring-up and submission (7 steps 26-38, 10)
- [x] F1 Rings (4, A510 1, 1 without `CP_WHERE_AM_I`), memptrs, rptr shadow, preemption records (64 KiB + 64) with fallback to one ring.
- [x] F2 Steps 26-34: instruction bases, `CP_RB_BASE`/`CP_RB_CNTL` 0x0800020C, `CP_RB_RPTR_ADDR`, preemption records and
      `CP_CONTEXT_SWITCH_SMMU_INFO`, `RBBM_INT_0_MASK`, `CP_PFP_ME_CNTL` = 0, `CP_ME_INIT`, the idle wait with `RBBM_STATUS` and
      `MISC_HANG_DETECT`.
- [x] F3 Steps 35-38: GPMU power init (I), A530 `STAT_EVENT`, secure exit, preemption start.
- [x] F4 Submission sequence of 10 (the unit's own `emit_a5xx_submit`, see Open gaps), the `CP_WHERE_AM_I` cadence, fences, retire on
      `CP_CACHE_FLUSH_TS`, the debug copy-into-ring mode, refused submits leave nothing behind.
- [x] F5 Preemption state machine (10): trigger, completion on `CP_SW`, 10 s watchdog, ABORT/FAULTED.

### G. Interrupts (14)
- [x] G1 Decoding: `RBBM_INT_0_STATUS` bits, the mask 0x1190037E, `RBBM_AHB_ERROR_STATUS`, `CP_INTERRUPT_STATUS` causes with the
      opcode read (`CP_PFP_STAT`), `CP_PROTECT_STATUS`, `CP_AHB_FAULT` access types, `CP_HW_FAULT`.
- [x] G2 The handling order of 14 as one routine over the registers (clear without bit 1, AHB error at its source then bit 1, CP error,
      hang unless `RBBM_STATUS3` bit 24, UCHE OOB, droop, fence, preemption), with the suppressed-errors mode.
- [x] G3 Interrupt line through `IInterruptLines`, deferred work, polling when `attach()` fails.

### H. Hang detection, recovery, state capture (15)
- [x] H1 Software hang check (500 ms, progress through `CP_IB1/IB2` and `RBBM_PERFCTR_SP_0`, 3 extra periods).
- [x] H2 Recovery: scratch registers kept (`last_scratch()`), the hung submit blamed, `RBBM_SW_RESET_CMD` 1 / read / 0, power cycle and
      full init, retire, resubmission; a failing recovery leaves the device `Lost`.
- [x] H3 Crash-dump script (15): register-write, register-read and end entries; the HLSQ aperture blocks; the AHB ranges and GPMU ranges;
      the run with the 10 ms poll, refused while the SMMU stall bit is set, clock gating off around it.

### I. GPMU (8, 15)
- [x] I1 AGC message (8): A530 4 payload dwords, A540 36 with the LM and level configuration, the write order, voltage 0 without an OPP
      at the fast rate.
- [x] I2 GPMU power init (15): A530 sequence table and limits management, A540 voltage/threshold, power-collapse registers, the load IB
      run through an interface to the ring, `GPMU_WFI_CONFIG`, `GPMU_CM3_SYSRESET`, the 25 us `0xBABEFACE` poll (not fatal),
      `GPMU_GENERAL_1`, A530 limits-management enable; skipped steps without an IB.

### J. Rendering and compute (11)
- [x] J1 Restore state (11) per chip (the quirk-dependent `RB_DBG_ECO_CNTL`, `SP_DBG_ECO_CNTL`, `HLSQ_DBG_ECO_CNTL` (A540 only),
  `VPC_DBG_ECO_CNTL`, the hbb fields of `RB_MODE_CNTL`/`TPL1_MODE_CNTL`), the draw-state disable, the UCHE and LRZ flushes.
- [x] J2 Sysmem pass; GMEM pass with bins (16 KiB GMEM alignment, 1024 limit, CCU layout per chip), restore (bypass mem2gmem) and
  resolve (MSAA resolve, depth/stencil); binning pass with up to 16 VSC pipes of 15 bins and `CP_SET_BIN_DATA5` per bin.
- [x] J3 Shader program state (VS/FS/CS, instruction memory placement, linkage) through the Ir3 unit: `compile_shader` (ir3 backend),
  `stage_from_binary`, `place_instructions`, `link_varyings` (with `complete_legacy_output_map`), `fragment_state_of`,
  `emit_graphics_program`, `emit_vertex_fetch`, `emit_stream_out`, `emit_compute_program` (`HLSQ_CS_CNTL_0/1`, `HLSQ_UPDATE_CNTL` 0x1f00000).
- [x] J4 Texture/sampler descriptors (2D, arrays, cubes, 3D, MSAA, mip views, texel buffers), border colours (the 128-byte entry with
  every format slot), SSBO/UBO loads and indirect tables (`CP_LOAD_STATE4`).
- [x] J5 Draws (auto index and DMA, 8/16/32-bit), the two indirect draws, `CP_DRAW_AUTO`, compute dispatch direct and indirect.
- [x] J6 Depth/stencil and alpha test, LRZ (state machine, buffer, clear), blend, MSAA, fast clears, 2D blits (buffer and same-format image copies).
- [x] J7 Queries (occlusion, timestamp, time elapsed, primitives, performance counters with the kernel's reserved counter refused).
- [x] J8 `graphics::IGraphicsDevice` over J1-J7 (`AdrenoA5xxGraphicsDevice`, `AdrenoA5xxRaster`): `IBuffer` (vertex, index and
  stream-output buffers in GPU memory, mapped in place) and `IImage` (B8G8R8A8/R8G8B8A8 with mip levels, D32Float as Z32F with the separate S8
  plane; linear layout) through `IAdrenoA5xxGpuMap`; `IShaderModule` through `compile_shader`; `IPipeline` from `emit_graphics_program`,
  `link_varyings`, `emit_vertex_fetch` (step rates, step rate 0 as 0xFFFFFFFF), `emit_stream_out`, `emit_blend` (independent blending, logic
  ops), `emit_depth_stencil` and the rasterizer state that owns `PC_PRIMITIVE_CNTL` (`STRIDE_IN_VPC`, last provoking vertex, primitive restart)
  and `GRAS_SU_CNTL` (culling, front face, line width); command buffers recorded as draw IBs inside the sysmem or GMEM pass, with
  `AdrenoA5xxDescriptors` (textures, samplers, the border-colour table in an upload area), `AdrenoA5xxDraw` and `AdrenoA5xxQuery` (occlusion
  across frames, timestamps in nanoseconds, frequency, disjoint after `interrupt_clock()` or a recovery/runtime suspend); sysmem (and every)
  clear done as a draw of a built-in quad program; stream-output buffer base, size (the bound end) and offset per draw, the filled offset kept
  with the buffer and only whole primitives that fit counted; submission and fences through `AdrenoA5xxDevice::submit`/`wait`; a full draw IB
  runs the frame and goes on in another that loads the targets; `DeviceInfo` with only the complete features; `graphics_device()` from the
  registration instance. Host tests AdrenoA5xxGraphicsDeviceTest (on the device, the CP ring model and the stream decoder) and AdrenoA5xxRasterTest.

### K. Upper interface and registration
- [x] K1 `AdrenoA5xxRegistration.cpp`: devicetree match `qcom,adreno` (other generations' nodes and unknown A5xx IDs are left to the next
      unit), the node description (chip ID, register region, interrupt, the `iommus` SMMU and its kind, the machine's highest bank bit), the SMMU's
      power domain and clocks, context bank 0 located from `SMMU_IDR1` and programmed for the GPU address space (again at resume), the device,
      `status()` naming the failed step, start/stop/suspend/resume, `probe()`; every start failure undone, memory failure at every allocation.
- [x] K2 Kernel-to-user parameters (17) through `adreno_cs` UAPI (`AdrenoA5xxParams`): every A5xx `MSM_PARAM_*` value, TIMESTAMP from the
      always-on counter (powering the GPU up), FAULTS and SUSPENDS from the device, SYSPROF 2 holding off runtime suspend per file, EN_VM_BIND
      refused.
- [x] K3 Frequency scaling (15) (`AdrenoA5xxFrequency`): `RBBM_PERFCTR_RBBM_0` busy cycles against the always-on counter every 50 ms, the
      governor over the speed-bin-filtered OPP table, rate/voltage and bandwidth through `AdrenoA5xxPower::set_level`, back to the old level on a
      refusal, the fast rate after every power-up. On the machine the table has one point until A6 (gap), so nothing changes there.

### L. Not applicable
- [x] L1 Display (12) and video (13): not part of this GPU (MDP5 and Venus are other devices); nothing to implement.

## Parts

| Section of the document | File | Host test | State |
|---|---|---|---|
| Companions (registers, enums, counters, packets, formats) | `AdrenoA5xxRegisters.hpp`, `AdrenoA5xxEnums.hpp`, `AdrenoA5xxPackets.hpp`, `AdrenoA5xxFormats.hpp` (generated by `generate_tables.py`) | AdrenoA5xxChipTest (test_tables) | complete |
| 1 chips, identification, speed bins; 7 per-chip values; 9 highest bank bit; 16 quirks | `AdrenoA5xxChip.hpp/.cpp` | AdrenoA5xxChipTest | complete (A6 remaining) |
| 15 clock gating; 7 steps 1-25; 5 protect table | `AdrenoA5xxHwInit.hpp/.cpp` | AdrenoA5xxHwInitTest | complete |
| 15 resume and suspend (the GPU's part) | `AdrenoA5xxHwInit.hpp/.cpp` | AdrenoA5xxHwInitTest | complete |
| 8 GPMU firmware, AGC message; 15 GPMU power init | `AdrenoA5xxGpmu.hpp/.cpp` | AdrenoA5xxGpmuTest | complete |
| 14 interrupts | `AdrenoA5xxInterrupts.hpp/.cpp` | AdrenoA5xxInterruptsTest | complete (the line is attached by the device, G3) |
| 9 surface and LRZ layout | `AdrenoA5xxLayout.hpp/.cpp` | AdrenoA5xxLayoutTest | complete |
| 15 state capture tables (HLSQ aperture blocks, GPMU and AHB ranges) | `AdrenoA5xxDumpTables.hpp` (generated by `generate_tables.py`) | AdrenoA5xxCrashDumpTest (test_tables) | complete |
| 15 crash-dump script and run | `AdrenoA5xxCrashDump.hpp/.cpp` | AdrenoA5xxCrashDumpTest (fake crash dumper `tests/FakeAdrenoA5xxCrashDumper.hpp`) | complete |
| 9 GPU buffers (allocate, clean, map with flags) | `AdrenoA5xxMemory.hpp/.cpp` (`IAdrenoA5xxGpuMap`, `AdrenoA5xxGpuBuffer`) | every test below (fake `tests/FakeAdrenoA5xxGpuMap.hpp`) | complete; the SMMU implementation of the map is E1 |
| 4 and 7 power on/off; 15 autosuspend timer | `AdrenoA5xxPower.hpp/.cpp` | AdrenoA5xxPowerTest | complete (runtime PM in the device, B5; `set_level` for K3) |
| 8 CP microcode and GPMU firmware loading | `AdrenoA5xxFirmware.hpp/.cpp` | AdrenoA5xxFirmwareTest | complete |
| 7 probe steps 5-6, init 26 and 31; 10 rings and preemption records | `AdrenoA5xxRings.hpp/.cpp` | AdrenoA5xxRingsTest | complete |
| 7 steps 26-38, wait for idle, preemption start; 10 WPTR rules | `AdrenoA5xxCp.hpp/.cpp` | AdrenoA5xxCpTest (fake CP fetch `tests/FakeAdrenoA5xxCp.hpp`) | complete |
| 9 GPU address space (SMMU tables, context bank) | `AdrenoA5xxAddressSpace.hpp/.cpp` | AdrenoA5xxAddressSpaceTest | complete |
| 10 submission sequence, fences, retire, preemption; 15 recovery steps of the scheduler | `AdrenoA5xxSubmit.hpp/.cpp` | AdrenoA5xxSubmitTest (multi-ring CP model `tests/FakeAdrenoA5xxRingCp.hpp`) | complete |
| 15 hang check, scratch registers, soft reset | `AdrenoA5xxHang.hpp/.cpp` | AdrenoA5xxHangTest | complete |
| 8 zap shader (MDT, segments, PAS) | `AdrenoA5xxZap.hpp/.cpp` | AdrenoA5xxZapTest (fake secure world `tests/FakeAdrenoA5xxSecureWorld.hpp`) | complete |
| 7 probe and init as one device; 14 line and deferred work; 15 runtime PM, recovery, suspend | `AdrenoA5xxDevice.hpp/.cpp` | AdrenoA5xxDeviceTest, AdrenoA5xxDeviceThreadsTest (threads, also under TSan) | complete |
| 1, 4, 7 probe steps 1-4 on the device tree, 9 the SMMU context bank; the registry entry, the instance and the probe | `AdrenoA5xxRegistration.hpp/.cpp` | AdrenoA5xxRegistrationTest (board `tests/FakeAdrenoA5xxBoard.hpp`: the CP model reaches memory only through an SMMU model walking the unit's tables) | complete against the models; OPP, nvmem and zap child nodes not readable (gaps) |
| 17 kernel-to-user parameters | `AdrenoA5xxParams.hpp/.cpp` | AdrenoA5xxRegistrationTest, AdrenoA5xxFrequencyTest | complete |
| 15 frequency scaling | `AdrenoA5xxFrequency.hpp/.cpp`, `AdrenoA5xxPower::set_level` | AdrenoA5xxFrequencyTest | complete (one point on the machine until A6) |
| 11 restore state, flushes, sysmem/GMEM/binning passes, clears, resolves, LRZ clear, 2D copies | `AdrenoA5xxRender.hpp/.cpp` | AdrenoA5xxRenderTest (stream decoder `tests/FakeAdrenoA5xxStream.hpp`) | complete |
| 11 textures, samplers, border colours, SSBO, UBO, `CP_LOAD_STATE4` | `AdrenoA5xxDescriptors.hpp/.cpp` | AdrenoA5xxDescriptorsTest | complete |
| 11 draws, indirect draws, compute dispatch | `AdrenoA5xxDraw.hpp/.cpp` | AdrenoA5xxDrawTest | complete |
| 11 depth, stencil, alpha test, LRZ, blending | `AdrenoA5xxPipelineState.hpp/.cpp` | AdrenoA5xxPipelineStateTest | complete |
| 11 queries and performance counters | `AdrenoA5xxQuery.hpp/.cpp` | AdrenoA5xxDrawTest (test_queries) | complete |
| 11 shader program state through ir3: stages, placement, preloads, linkage, FS system values and outputs, vertex fetch, stream-out, compute | `AdrenoA5xxProgram.hpp/.cpp` | AdrenoA5xxProgramTest (shaders compiled by the ir3 unit for an A530) | complete |
| 11 viewport, scissors, rasterizer (`GRAS_SU_CNTL`, `PC_PRIMITIVE_CNTL`, `GRAS_CL_CNTL`), constants, stream-out buffer bindings, sampler LOD | `AdrenoA5xxRaster.hpp/.cpp` | AdrenoA5xxRasterTest | complete |
| 11 `graphics_device()`: the 3D device over J1-J7 | `AdrenoA5xxGraphicsDevice.hpp/.cpp`, `AdrenoA5xxRegistration` | AdrenoA5xxGraphicsDeviceTest (A512 on `FakeAdrenoA5xxRingCp`, IBs decoded with `FakeAdrenoA5xxStream`), AdrenoA5xxRegistrationTest | complete against the models; not on AArch64 (R9) |

The instance owns, in this order of destruction: the 3D device (its buffers unmapped first), the parameters, the device (which unmaps its buffers through the address space), the address
space, the context bank and its register windows, then the SMMU's resources. Runtime suspend powers only the GPU down; the SMMU stays powered while
the device runs and is switched off (and its bank programmed again on resume) only at system suspend.

Every register offset in this unit is a **dword offset** as the document gives it; `IRegisterSpace` accesses use offset × 4 (`reg::byte`).

## Never run on hardware

No A5xx board and no QEMU machine with an Adreno are available. Everything is checked against the document through host tests: the
register model, a virtual clock and fake memory, and for the registration an SMMU model that walks the page tables the unit builds. Only the
AArch64 kernel image builds the unit (`arch: aarch64`); there `arch::driver_units_bringup` starts it from the `FdtPlatformBus` once the folder
is in `Units.list`. That kernel has no firmware source (no file system), so the boot-log line will read `no firmware: qcom/a530_pm4.fw` until one
exists.

## Open gaps

| Gap | Cause |
|---|---|
| Register reads of a powered-down block (or SP/RB domain) | Not documented (6, 19); the unit never reads them outside the power-on window. |
| `CP_PROTECT_CNTL` = 7 and `CP_ME_INIT` dword 0 = 0x2F are written without knowing their bits | The document gives only the values (19). |
| GPMU sequence registers 0xB9A1-0xB9BA, 0xB8xx, 0xACxx are written as values only | Their meaning is not documented (15, 19). |
| The AGC "max power" 5448 is sent as given | Its unit (mW) is a guess of the document (8). |
| The GPMU protocol after the initial message is not used | Unknown (8, 19); frequency changes do not inform the GPMU, as in Linux. |
| The highest bank bit from SMEM is taken from the caller (`highest_bank_bit(machine, smem_hbb)`) | This OS has no SMEM (shared memory) driver; without it the per-SoC table is used, and A510 on MSM8956/8976 cannot start (9). |
| A510 without a highest bank bit refuses to start | Linux halts the kernel (BUG) there; the unit returns an error instead (9, 16). |
| `TILE5_3` micro-tile arrangement and UBWC are not implemented | Not described (9, 19); the layout functions give sizes and pitches only. |
| The preemption record beyond its header and the counter-area layout | CP-internal (10, 19). |
| A540 `RBBM_CLOCK_DELAY_GPMU` with gating off is written 0 | The document says "(0 when off)" after both GPMU values (15); read as applying to both. |
| A VBIF halt timeout at suspend is reported (`PowerStatus::VbifTimeout`) and the remaining steps still run | The document gives the 1 s poll but no failure action (15); power collapse follows either way. |
| A GPMU image larger than the 0x1000-dword instruction RAM (0x8800 to 0x9800) is refused (`GpmuImageError::TooLarge`) | The document gives no size limit (8); a longer image would be written into the data RAM. |
| Levels under 16 pixels wide in a tiled surface are not height-aligned | The document aligns "tiled levels" and the last level of linear surfaces only (9); a linear level inside a tiled surface fits neither rule. |
| Surfaces with more than 16 bytes per sample, or a cpp that is not a power of two (RGB 3/6/12-byte formats), are refused by `compute_layout` | The document gives the pitch alignment as `log2(cpp)` only (9); such formats are not laid out until it is known how Mesa aligns them. |
| The crash-dump buffer (1 MiB) is mapped read-write, unprivileged | The document gives its size and layout but not its mapping attributes (15). |
| The `opp-level` of an OPP is not passed to the platform | `IResourceControl::set_operating_point` takes rate and voltage only; on MSM8998/SDM630 the rail level is left to the platform's OPP handling. |
| Ring and memptrs buffers are not write-combined | `IAdrenoA5xxGpuMap` flags (from `adreno_cs`) have no memory-type attribute; buffers are cleaned to memory after each CPU write instead (dma_clean). |
| A6 (OPP children and the speed-bin nvmem cell from the devicetree) | `IPlatformBus` reaches only nodes with a `compatible` property; OPP child nodes and nvmem cells have none. The decoders take the values from the caller (integration request below). |
| A failed unmap while falling back to one ring fails the ring creation (`RingsStatus::OutOfMemory`) with the buffer kept | The document gives no action for a failing unmap; freeing memory still mapped into the GPU would be unsafe. |
| Wait for idle after a `CP_CONTEXT_SWITCH_YIELD` reads `CP_RB_RPTR` instead of the shadow | Section 7 says to wait on the shadow when `CP_WHERE_AM_I` is supported, but the preemption start flushes without it, so the shadow is stale; section 10 makes `CP_RB_RPTR` the active ring's read pointer. The unit waits on the shadow only when the flush wrote it. |
| Model assumptions of the fakes (`FakeAdrenoA5xxCrashDumper`, `FakeAdrenoA5xxCp`, `FakeAdrenoA5xxRingCp`, `FakeAdrenoA5xxSecureWorld`) | How the CP tells crash-script writes from reads, when it updates the read pointer, when a requested switch happens and what it saves and restores, and how the secure world answers, are not documented; the assumptions are listed at the top of each fake. AdrenoA5xxDeviceTest power-cycles the CP model when the power domain goes off. |
| The GPU address space is one TTBR0 table over [16 MiB, 4 GiB - 4 KiB) (`adreno_cs` `SpaceKind::Single32`), not "to the aperture end" | The `adreno_cs` space kinds are Single32 (32-bit) and Kernel (the TTBR1 half, whose addresses lie above the A5xx UCHE trap base); neither is a TTBR0 table with the full input size. Buffers above 4 GiB GPU addresses are not needed by the kernel's own buffers (integration request). |
| The submission stream is emitted by the unit (`emit_a5xx_submit`), not `adreno_cs::emit_submit` | Section 10 places `CP_WHERE_AM_I` after each command-buffer entry whose count of emitted IBs is a multiple of 32, 0 included, counting only the entries that were called; `adreno_cs::emit_submit` counts differently (integration request). |
| The copy-into-ring debug mode resubmits after a recovery as indirect-buffer calls, and the copied words are checked only for the ring-header framing | The document gives the copy mode for debugging only (10); after a reset the copied contents are no longer in the ring. |
| A hung submit stays in flight (`SubmitStatus::Hung`/`NotIdle`) until the device recovers, which it does before `submit()` returns | The document gives no failure action for a ring that does not accept the write (10); recovery is the action of 15. |
| The MDT hash-segment and relocatable flag bits (`p_flags` bits 24-26 = 2, bit 27), the metadata layout (headers plus hash segment) and the `init_image`/`mem_setup` PAS steps before `auth_and_reset` | Not in the document (8 names only `auth_and_reset(13)`); taken from the reference trees as facts, not code. Not checked against a real zap image or TrustZone. |
| A zap region that cannot be resolved is remembered as failing; a "not supported" answer of any PAS call is remembered | The document says "not supported" is remembered (8) but not which call gives it; the unit treats every call alike. |
| Recovery that cannot power up or resubmit leaves the device `Lost` until `stop()` | The document gives no action when the init after a reset fails (15). |
| The fast rate is the rate the firmware left on the `core` clock (read once, at the first start), and it is the only operating point: no voltage for the AGC message (0, as section 8 gives for no OPP), no bandwidth figure (the `gfx-mem` vote is 0) | A6: the OPP table's child nodes are not readable through `IPlatformBus`. A core clock at 0 or at the 27 MHz parking rate refuses the start ("no GPU frequency"). |
| The `zap-shader` child node cannot be read: the unit assumes one on the SoCs whose own SoC file carries it (MSM8953, MSM8996/APQ8096, SDM630/636/660/SDA660, section 4) and none elsewhere | Child nodes without `compatible` are not on the bus. With a zap node and no PAS implementation the start fails ("zap shader: secure monitor not ready"), so MSM8996 and SDM630/660 do not start until the SCM request is done; a board file that adds a zap node on another SoC is not seen. |
| The SMMU's stream matching (stream 0 to context bank 0, `sCR0`) is not programmed | The global SMMU set-up belongs to a system SMMU driver this OS lacks (`adreno_cs` status file); the unit takes it as the firmware left it and programs only context bank 0. |
| The SMMU context-bank location comes from `SMMU_IDR1` (PAGESIZE bit 31, NUMPAGENDXB bits 30:28, NUMCB bits 7:0) | ARM SMMU architecture as `AdrenoCommandStream.md` 9.3 uses it, not the A5xx document. |
| The SMMU node's power domain and clocks stay on while the device runs (off only at system suspend) | Not documented whether the GPU SMMU loses its bank with the GX domain; keeping its own references on keeps the bank, and the GPU's runtime suspend still drops its clocks and its own domain reference. |
| MSM8953 and MSM8976 (`qcom,msm-iommu-v2`) are refused ("IOMMU not supported") | Section 4: a different IOMMU programming model, not described in the documents. |
| The machine compatible is the root node's (the device with no node name on `FdtPlatformBus`); the highest bank bit takes the first root compatible the SoC table knows | Section 9 keys the table by the machine compatible; boards list themselves before the SoC. |
| UBWC_SWIZZLE = 7 (levels 1-3) on SoCs with a highest bank bit, 0 on MSM8956/8976; MACROTILE_MODE = 0 | The document names the parameters (17) without values; UBWC 1.0 on these SoCs is taken from the reference trees as a fact. |
| SYSPROF 2 that cannot power the GPU (device stopped or power-on failing) answers `Busy` and changes nothing | Linux's error for that case is not in the documents. |
| The frequency governor: above 90 % busy to the fastest point, 85-90 % stay, below the slowest point at or above rate x share / 88 %; a sample every 50 ms | Section 15 gives the inputs (busy cycles, always-on counter, OPP table) but no governor; the unit uses devfreq's simple on-demand rule and the msm driver's polling period, as decisions. |
| The governor runs from `AdrenoA5xxDevice::poll()` only, as do the hang check and runtime suspend | No periodic timer service in the shared layer; the owner (or `wait()`) calls `poll()`. |
| The A530/A540 GPMU path through the device (RB/CCU and SP domains at power up) is covered by AdrenoA5xxHwInitTest and AdrenoA5xxCpTest, not by AdrenoA5xxDeviceTest | The device test drives an A512; the GPMU steps are the same calls. |
| The bin size and pipe assignment are the unit's own: split the wider side until a bin is at most 1024 x 1024 and every target (each at a 16 KiB GMEM boundary) fits; pipes grown until at most 16 pipes of at most 15 bins | Section 11 gives the constraints only, not the algorithm. Bins start at the render area's origin; an area not at (0, 0) never uses the binning pass. |
| After the fast clears of a bin `RB_CLEAR_CNTL` is written 0; a MRT's array pitch in GMEM is pitch x bin height | Not stated (11); the clear bit would otherwise stay on for the draws. |
| The depth and stencil resolve formats (Z16 as R16_UNORM, Z24S8 as R8G8B8A8_UNORM, Z32F as R32_FLOAT, stencil as R8_UINT) | Section 11 names a resolve of depth and stencil but not the colour format the blitter uses; taken from the enum names. |
| A fast clear of Z32F, and any clear in the sysmem pass, is refused (`RenderError::Unsupported`) | Mesa does not fast-clear Z32F in GMEM; sysmem clears are done with draws by the caller (the 3D device, J8). |
| `GRAS_SU_CNTL` line mode BRESENHAM in the LRZ clear; `0x0cde` written 0 | Values given without meaning (11). |
| `TPL1_MODE_CNTL` 0x244 in 2D mode with the hbb at (hbb - 13) << 7 | The document gives 0x244 "\| hbb" (11); read as the same field as in the restore state. |
| 2D formats: the internal format, output type and half flag are taken per colour format from the enum names; packed formats (565, 5551, 4444, 1010102, 11_11_10) and 16-bit normalized formats are refused | Section 11 lists the 2D registers but not the format mapping. Image copies between different formats are refused. |
| Texel buffers have pitch and depth 0; `SSBO_0` base 0; the border-colour base must be 128-byte aligned; integer border colours are clamped to the channel width in the 16- and 8-bit slots | Not stated (11); the entry is 128 bytes. |
| `GRAS_LRZ_BUFFER_PITCH` in entries >> 5; `FC_ENABLE` is never set; LRZ is invalidated when the depth direction changes with writes, or a shader writes depth, until the next clear | The document gives the LRZ rules as Mesa's; the direction tracking is the unit's reading of them. |
| The Z test is LATE_Z when the shader writes depth, kills or reads the fragment's depth, EARLY_Z otherwise | Section 11 lists the three conditions; no LRZ-specific Z mode is used. |
| Blending sets both `BLEND` and `BLEND2` in `RB_MRT_CONTROL`; the ROP code is COPY when no logic op | The two bits are not described separately (11). |
| `VFD_INDEX_OFFSET` and `VFD_INSTANCE_START_OFFSET` are written before each draw | The vertex and instance offsets are not in the draw packet (11); these are the registers the document names. |
| An indirect dispatch writes global sizes 0 in `HLSQ_CS_NDRANGE`; `HLSQ_CS_CNTL_0` is left to the shader state (J3) | The CP fills the sizes from the indirect buffer (not stated). |
| Performance-counter countables are limited to 0xFF | The select field width is not in the Registers companion. |
| `CP_SET_RENDER_MODE` is emitted with 5 dwords and `CP_SET_BIN_DATA5` with 5 | Section 11 gives these lengths; the packet table lists 8 for the render mode (the A5xx form without the extra dwords is used). |
| The order of the program registers (stage registers, preloads, output map, VPC, FS system values, FS outputs, then `HLSQ_UPDATE_CNTL`) | Section 11 lists the registers and the closing writes but not their order; the unit writes each block once, in this order. |
| `CONSTOBJECTOFFSET` and `HLSQ_xS_CONSTLEN` in units of 4 vec4; VS + FS constants are refused above the 512 vec4 of the shared space | Section 11 gives the unit and the shared space; the per-stage limit (448, compute 192) is the ir3 document's. |
| `THREADSIZE` (and `HLSQ_CONTROL_0_REG` FS/CS thread size) is TWO_QUADS unless the caller asks for FOUR_QUADS | The ir3 metadata carries no double-wave choice for A5xx and section 11 says only that FOUR_QUADS is the double wave size. |
| Position, point size and each clip-distance vec4 take a 4-aligned location after the FS inputs; `STRIDE_IN_VPC` = highest written location + 1; `PSIZELOC` = 0xff without a point size | Section 11 says they are appended after the FS inputs but not how they are aligned, nor the value without a point size. |
| Each FS-read location no VS output feeds gets its own `r0.x` entry (`adreno_ir3::complete_legacy_output_map`); more than 31 entries (`SP_PRIMITIVE_CNTL.VSOUT` is 5 bits) are refused | Section 11 and the ir3 document (11.4) require the entries; the entry granularity is ir3's. |
| Point-sprite replacement codes 1 = S, 2 = T, 3 = 1 - T; the sprite's z and w are interpolated ZERO and ONE | Section 11 lists "point sprite S, T, 1-T" without values; taken in that order. |
| `GRAS_VS_CL_CNTL` gets the clip and cull masks separately, `VPC_CLIP_CNTL` and `PC_CLIP_CNTL` their union | Section 11 says "with the clip and cull distance masks" only. The parsed TGSI form has no clip-distance semantic, so only outputs a caller describes by hand use them. |
| `PC_PRIMITIVE_CNTL.STRIDE_IN_VPC` is not written by the program state but by the rasterizer state (`emit_rasterizer`, J8) from `Linkage::stride` | Not in section 11 (only `VPC_CNTL_0` is); the register also holds the provoking vertex and primitive restart. |
| Stream-out: `CP_CONTEXT_REG_BUNCH` payload taken as (register, value) pairs; `VPC_SO_BUF_CNTL` `BUFn_STREAM` = 1 for an enabled buffer and `STREAM_ENABLE` bit 0; `VPC_SO_BUFFER_STRIDE` in dwords; one `VPC_SO_PROG` entry per two locations from entry 0 | The document names the packet and registers only; the bit meaning follows the older register database (`BUF0`..`BUF3`, `ENABLE`, reference trees), the stride unit is not given. The buffer bases, sizes and offsets are bound with the buffers (J8). |
| `HLSQ_CS_CNTL_0` `UNK0`/`UNK1` = 0xfc | Unnamed fields (Registers companion). |
| The compute program writes `HLSQ_CONTROL_0_REG` = 0x880 with the CS thread size (FS thread size TWO_QUADS) and leaves the graphics stage configs as they were | The register holds both thread sizes; section 11 does not say what a compute batch writes for the graphics stages. |
| `HWSTACKSIZEPERTHREAD` = 0; private memory sized by `adreno_ir3::private_memory` (1024 fibers per SP on A5xx) | The ir3 compiler emits no calls; section 11 gives the 1024-fiber sizing. |
| `PIXLODENABLE` is set when the FS samples a texture; `VFD_DECODE_STEP_RATE` = 1 for non-instanced elements | Section 11 says "when needed" and "then the instance step rate". |
| The program state is checked against a decoder of the document and shaders from the ir3 unit, not run | No A5xx hardware or emulator. |
| The 3D device's viewport is offset (x + w/2, y + h/2, min) and scale (w/2, h/2, max - min) with `GRAS_CL_CNTL.ZERO_GB_SCALE_Z` (depth 0..1); the Z clamp is [min(min, max), max(min, max)]; the guardband registers are not written | Section 11 names the registers but not the transform; Vulkan's convention (the interface's) is assumed for `ZERO_GB_SCALE_Z`. |
| `GRAS_SU_CNTL.FRONT_CW` is taken as "clockwise as the window shows it (y down)", and `PC_PRIMITIVE_CNTL.PROVOKING_VTX_LAST` alone selects the provoking vertex | The field meanings come from their names only. |
| `VPC_SO_BUFFER_SIZE` is the end of the bound range in bytes from the base and the GPU stops writing there; the device counts only the primitives that fit every used buffer (`stream_out_fit`) and keeps the filled offset itself | The document names the registers (11) without the unit or the overflow behaviour; the device does not read back the hardware's write pointer (`VPC_SO_FLUSH_BASE` is not used). |
| `rasterized_stream` -1 (stream output without rasterization) is a scissor at (0x7FFF, 0x7FFF), outside every target, and so is a draw whose scissor or viewport covers no pixel | No "rasterizer discard" bit is named in the document; the stream-out stage still runs. Other streams than 0 are refused. |
| Missing vertex components are filled as (0, 0, 0, 1) by the fetcher; `Bgrx8Unorm` (no vertex form) is refused, so `kFeatureVertexFormats` is not offered | The Formats companion has no B8G8R8X8 vertex format. |
| `CP_LOAD_STATE4` `DST_OFF` for constants is the vec4 index from the stage's own constants (VS and FS each from c0); constants are loaded in chunks of 32 vec4 | The document gives the field, not whether it is stage-relative. |
| The 3D device offers no compute, multisampling, rasterizer state (`kFeature2RasterizerState`: fill modes, depth bias, depth clip off), layered or mipmapped targets, storage or constant buffers, dual-source blending or texel views of other formats; pipelines and commands that use them are refused | Compute: the TGSI parser cannot express compute programs (R7). Multisampling: the render layer programs the MSAA registers (J6), but the GMEM resolve of a multisampled target is given only as "(or `MSAA_RESOLVE`)" (11) and layered GMEM not at all. Rasterizer state: the Registers companion names `GRAS_SU_POLY_OFFSET_SCALE/OFFSET/OFFSET_CLAMP`, `GRAS_SU_CNTL.POLY_OFFSET` and `PC_RASTER_CNTL.POLYMODE_*`, but not the unit the hardware applies the constant offset in (the interface's r per depth format) nor how a polygon mode treats edges the clipper made, which the interface defines; implementing them from the field names alone would give an unverifiable result (reviewer note: the next candidate to add once hardware or an emulator can check it). Every such pipeline is refused rather than half-done, and the features are not advertised. |
| Images are linear (no `TILE5_3`, no UBWC) and only B8G8R8A8Unorm, R8G8B8A8Unorm and D32Float(+S8) are created | Tiling is not described (gap above); other formats would need their CPU pixel conversion. |
| One job per frame, waited for before `submit()` returns; a draw IB of 64 Ki dwords, an upload area of 256 KiB | The interface's `submit()` is synchronous (results read back); the sizes are the unit's choices. |
| The 3D device is checked on the CP ring model, which records IB calls but does not execute them: nothing draws, and query results stay 0 | No A5xx hardware or emulator. |
| The stream builders are checked by a decoder of the same document (`FakeAdrenoA5xxStream`), not by a GPU | No A5xx hardware or emulator; whether the GPU renders the result is not known. |

## Integration requests

### R1: child nodes without `compatible` through `IPlatformBus` (OPP table, nvmem cell, zap-shader node)
- File: src/Hardware/Driver/PlatformDevice.hpp (`IPlatformBus`), src/Hardware/Driver/FdtPlatformBus.* and tests/FakePlatformBus.hpp
- Change: add `[[nodiscard]] virtual uint32_t child_count(const PlatformDevice& device) const` and
  `[[nodiscard]] virtual bool child_property(const PlatformDevice& device, uint32_t child, StringView name, ConstByteView* out) const` (plus the
  child's node name), and resolve a phandle to a node without `compatible` (`operating-points-v2` table, the `nvmem-cells` target with its
  `reg`, the `memory-region` of the `zap-shader` child) so that its properties can be read.
- Why: A6 (the OPP table with `opp-hz`, `opp-microvolt`, `opp-supported-hw`, `opp-peak-kBps`, and the speed-bin fuse cell) and the zap node
  (`firmware-name`, `memory-region`) live in nodes the bus does not list.
- Without it: the unit runs at the rate the firmware left on the `core` clock as its only operating point, the speed bin is 0x80, and the zap
  node is assumed per SoC (Open gaps). The decoders (`opp_enabled`, `fast_rate`, `speed_bin_mask`, `ZapNode`) are covered by AdrenoA5xxChipTest,
  AdrenoA5xxFrequencyTest and AdrenoA5xxZapTest with values given by the caller.

### R2: a TTBR0 address-space kind with the full input size in `adreno_cs`
- File: src/Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsSmmu.hpp (`SpaceKind`, `va_range`) and its .cpp
- Change: add `SpaceKind::Single` ("one TTBR0 space of `ias` bits, from max(16 MiB, aperture start) to 2^ias minus the last page"), handled by
  `va_range` and the table builder like `Single32` with the wider range.
- Why: section 9 gives the A5xx space as one TTBR0 table to the aperture end (36-bit input on the A5xx SMMU).
- Without it: `SpaceKind::Single32` ([16 MiB, 4 GiB - 4 KiB)); enough for the kernel's own buffers. AdrenoA5xxAddressSpaceTest covers the unit's side.

### R3: the A5xx `CP_WHERE_AM_I` cadence in `adreno_cs::emit_submit`
- File: src/Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsSubmit.hpp/.cpp (`emit_submit`)
- Change: for the A5xx family, emit `CP_WHERE_AM_I` after each command-buffer entry whose count of called (emitted) IBs is a multiple of 32,
  0 included, counting only entries that were called (section 10 "Submission sequence").
- Why: the unit could then drop its own `emit_a5xx_submit`.
- Without it: the unit emits the sequence itself; AdrenoA5xxSubmitTest checks it word by word.

### R4: an SCM PAS implementation of `IAdrenoA5xxSecureWorld`
- File: a new platform source (Qualcomm SCM), wired where the registration builds the instance (`AdrenoA5xxRegistration.cpp` takes it through
  `A5xxDeviceConfig::secure`)
- Change: implement `pas_available`, the init image, memory setup, `auth_and_reset(13)` and `set_remote_state` over the SCM calls, and resolve
  the zap node's reserved region to physical memory.
- Why: D3 loads the zap shader only through this interface.
- Without it: a SoC with a zap node (MSM8996, SDM630/660) does not start ("zap shader: secure monitor not ready"); AdrenoA5xxZapTest covers
  the unit's side against `tests/FakeAdrenoA5xxSecureWorld.hpp`.

### R5: a system ARM SMMU-v2 driver (or a platform flag that the firmware set the stream mapping)
- File: a new platform driver (system SMMU), or a field of the platform description read by `AdrenoA5xxRegistration.cpp`
- Change: reset the SMMU and route the GPU's stream 0 to context bank 0 (SMR/S2CR, `sCR0`).
- Why: the unit programs only context bank 0.
- Without it: the unit relies on the firmware's stream mapping; AdrenoA5xxRegistrationTest covers the bank programming.

### R6: one `adreno_cs::CpPipe`
- File: src/Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsInit.hpp and AdrenoCsFault.hpp
- Change: both declare `enum class CpPipe` with different enumerators; rename one (for example `FaultPipe` in AdrenoCsFault.hpp) or move one
  definition into a shared header.
- Why: no file can include both headers.
- Without it: the unit keeps the protect programming (AdrenoA5xxHwInit.cpp) and the opcode read (AdrenoA5xxInterrupts.cpp) in separate files.

### R7: clip-distance, compute and stream-out declarations in `gcn::TgsiParse`
- File: src/Hardware/GraphicsProcessingUnit/AMD/Gcn/TgsiParse.hpp/.cpp
- Change: parse `DCL OUT[n], CLIPDIST`, `PROPERTY CS_FIXED_BLOCK_WIDTH/HEIGHT/DEPTH` with compute declarations, and `SO` stream-output
  declarations into the parsed form.
- Why: the program state (J3) handles clip distances, stream-out and compute programs, but the compiler input cannot express them.
- Without it: only hand-built stage descriptions use those paths (AdrenoA5xxProgramTest).

### R8: wire the unit's 3D device into `RenderNode` (once J8 exists)
- File: src/Graphics/RenderNode.hpp (`RenderNode::build_accelerated`)
- Change: take `GpuNode::unit->graphics_device()` when a unit offers one (contract 4.3).
- Why: the only path from the pool to a unit's 3D device.
- Without it: nothing reaches the A5xx from the desktop; the unit offers `graphics_device()` (J8, on non-AArch64 builds; see R9) but no caller takes it.

### R9: the 3D device on AArch64 (floating-point registers in the kernel, or an interface without `float`)
- File: the AArch64 kernel's compile flags (cmake, `-mgeneral-regs-only`) and src/Graphics/Graphics3D/IGraphicsDevice.hpp, CommandRecorder.hpp
- Change: either let driver units use the FP/SIMD registers with the kernel saving them (as the x86-64 kernel does), or make the interface carry
  its float fields (viewport, clear values, blend constant, sampler LODs) as bit patterns.
- Why: the interface headers declare `float` members, which `-mgeneral-regs-only` rejects; the unit itself never computes in floating point
  (`emulation::softfloat` and bit patterns).
- Without it: `AdrenoA5xxGraphicsDevice.hpp` is empty on AArch64 (`ADRENO_A5XX_GRAPHICS_DEVICE` undefined) and the registration offers no
  `graphics_device()` there, which is the only architecture the manifest builds the unit for; the device is checked by the x86-64 host tests.

## How to check

```
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx --clean
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx --test AdrenoA5xxChipTest
```

Tests: AdrenoA5xxChipTest (catalogue, identification and the generated tables), AdrenoA5xxHwInitTest, AdrenoA5xxGpmuTest,
AdrenoA5xxInterruptsTest, AdrenoA5xxLayoutTest, AdrenoA5xxCrashDumpTest, AdrenoA5xxPowerTest, AdrenoA5xxFirmwareTest, AdrenoA5xxRingsTest,
AdrenoA5xxCpTest, AdrenoA5xxAddressSpaceTest, AdrenoA5xxSubmitTest, AdrenoA5xxHangTest, AdrenoA5xxZapTest, AdrenoA5xxDeviceTest,
AdrenoA5xxRegistrationTest (through `DriverHost`), AdrenoA5xxFrequencyTest, AdrenoA5xxRenderTest, AdrenoA5xxDescriptorsTest,
AdrenoA5xxDrawTest (draws, dispatches, queries), AdrenoA5xxPipelineStateTest, AdrenoA5xxProgramTest, AdrenoA5xxRasterTest,
AdrenoA5xxGraphicsDeviceTest run single-threaded with
`tests/KernelStubs.cpp` (the deferred work is pumped). AdrenoA5xxDeviceThreadsTest runs with real threads (`tests/HostThreads.cpp`): four
submitters, one per ring (preemption under load), an interrupt-line thread, the deferred work's own thread, a housekeeping thread calling
`poll()`, a reader taking the always-on counter and toggling SYSPROF 2, and a running clock (runtime suspend and power-up race with
submissions); the second run stops the CP in the middle of a burst and checks the recovery. It was also built with `-fsanitize=thread` instead
of `address,undefined` (sources from `python3 -I scripts/driver_units.py test-command AdrenoA5xxDeviceThreadsTest --unit <unit folder>`,
output under `build/hosttmp/AdrenoA5xx/tsan/`) and run three times: no report, both runs passed.

On real hardware look first at the boot-log line of the instance: `running: chip 0x0503000x, 4 rings, interrupts, core clock as the firmware
left it`, or the failed step (`no firmware: qcom/a530_pm4.fw`, `zap shader: secure monitor not ready (no PAS service)`, `SMMU: ...`,
`IOMMU not supported ...`, `no GPU frequency: ...`).

Last check (wave 2, implementation pass 1): `scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx`:
`compile aarch64: ok (27 sources, 0 warnings)`, all 25 tests passed (AdrenoA5xxRasterTest, AdrenoA5xxGraphicsDeviceTest and
AdrenoA5xxDeviceThreadsTest included), `driver-unit-check: AdrenoA5xx passed`. `kMaxRenderTargets`, declared by both `AdrenoA5xxRender.hpp` and
`AdrenoA5xxProgram.hpp`, moved to `AdrenoA5xxLimits.hpp` so that a file can include both.

Earlier check (review after pass 6): `scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx --clean`:
`compile aarch64: ok (25 sources, 0 warnings)`, all 23 tests passed (AdrenoA5xxDeviceThreadsTest included), `driver-unit-check: AdrenoA5xx
passed`. The review also fixed the power-down handshake with the fast interrupt routine (`powered_` / `in_routine_` are now sequentially
consistent on both sides: with release/acquire the store and the following load could be reordered and the routine could touch the registers
after power-down) and made `interrupt_attached()`, `recoveries()` and `runtime_suspends()` atomic reads, since `poll()`/`wait()` and the
owner read them without the device mutex.

Remaining: nothing of the checklist; the open gaps and integration requests R1-R9 above (above all R8, the path from `RenderNode` to
`graphics_device()`, and R9, the 3D device on AArch64). Regenerate the tables with `python3 -I src/Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/generate_tables.py`.
