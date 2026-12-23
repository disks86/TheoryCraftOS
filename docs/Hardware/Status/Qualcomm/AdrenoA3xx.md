# Adreno A3xx (A305, A305B, A306, A306A, A320, A330): state of the driver unit

The unit `src/Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx` (manifest `Driver.unit`, name `AdrenoA3xx`, registered as
`adreno-a3xx`, namespace `hardware::adreno_a3xx`, built into the AArch64 kernel image only) drives the Adreno 3xx GPUs of the Qualcomm
APQ8064, MSM8226, MSM8916, MSM8917 and MSM8974 SoCs. It is written from [docs/Hardware/Qualcomm/AdrenoA3xx.md](../../Qualcomm/AdrenoA3xx.md)
and its companions (`.Registers.md`, `.Commands.md`, `.Formats.md`), and builds on the wave 1 unit AdrenoCommandStream (`needs:`) for
PM4 framing, the ring, firmware images, protection entries, `CP_ME_INIT`, the hang check and the kernel's submit sequence. It is
complete only against host models written from the same document. **It has never run on hardware, and no QEMU machine has an Adreno.**

Implementation pass 5 of at most 6, then an independent review. State: every checklist item is done and tested against the models, or recorded as an open gap with
its cause. The tables, identification, resources, firmware, bring-up, submission, interrupt, hang recovery, power, registration, MSM
parameters, OCMEM and memory layout; of rendering, the batch state restore, private memory, constants, vertex fetch, draws, the GMEM bin /
VSC pipe math, program state (linked from the Ir3 compiler's metadata), rasterizer / depth / stencil / blend state, user clip planes,
textures, samplers, border colours, occlusion queries, the format rules, GMEM rendering (binning pass, per-bin registers, resolve, restore,
bypass, the A320 workaround), and the 3D device (`graphics::IGraphicsDevice`, K11) with `graphics_device()` (L2). The 3D device is
compiled for host builds only: the interface header has float members the AArch64 kernel (`-mgeneral-regs-only`) cannot compile, so the
AArch64 image offers no `graphics_device()` (open gap, integration request R5).

## Checklist

In bring-up order, derived from section 18 and every other section of the document. `[x]` done and tested, `[ ]` remaining, `[gap]`
recorded under Open gaps with its cause.

### A. Tables (companions)
- [x] A1 `generate_tables.py`: every register (443), array, bit field, descriptor field and enum of `.Registers.md` into
      `AdrenoA3xxRegisters.hpp`; the A3xx opcodes (53), events (19), payload fields and enums of `.Commands.md` into
      `AdrenoA3xxPackets.hpp`; the 188 rows of `.Formats.md` into `AdrenoA3xxFormatTable.hpp`.

### B. Identification and resources (1, 4)
- [x] B1 Chip table (1.1): chip IDs, GPU ID (revn), GMEM size, SP count, GMEM in OCMEM, firmware names; lookup by exact chip ID.
- [x] B2 Chip ID from the compatible string (1.2): `qcom,adreno-XYZ.W`, `amd,imageon-XYZ.W`, `qcom,adreno-XXXXXXXX`, the legacy
      `qcom,chipid` property; generic compatibles `qcom,adreno`, `qcom,adreno-3xx`, `amd,imageon`, `qcom,kgsl-3d0`.
- [x] B3 Revision classes (1.3): patch level 0, A320, A306/A306A, A330v2.
- [x] B4 Bus resources (4): the `kgsl_3d0_reg_memory` window (by name, else the first), the `kgsl_3d0_irq` line, the clock names per chip
      with `core_clk` accepted for `core`, optional `mem` / `bus` clocks, optional `vdd` / `vddcx` supplies, the power domain, the
      `gfx-mem` / `ocmem` interconnect paths when listed, the IOMMU reference required.
- [x] B5 Operating points (4): the `operating-points` (v1) property; the A320 450 MHz default; failure for other chips without a table.
- [x] B6 MSM_PARAM values (17) in `AdrenoA3xxParams`: GPU ID, GMEM size (0 when OCMEM could not be allocated), chip ID, max frequency,
      GMEM base 0x100000, PP_PGTABLE 0, faults, suspends through the shared AdrenoCs `get_param`; TIMESTAMP / VA_START / VA_SIZE and the
      later-generation parameters refused with EINVAL; SET_PARAM SYSPROF (level 2 holds the GPU powered, counted over files, released on
      close) and EN_VM_BIND refused. The A305B speed bin is a [gap].

### C. Firmware (8)
- [x] C1 Names per chip (8.1), lookup `qcom/<name>` then `<name>`, both images kept for resume; version dwords (PM4 dword 1, PFP dword 5).

### D. Bring-up (7)
- [x] D1 VBIF tables per chip in the document's order (7 step 3); a chip that matches no row is refused.
- [x] D2 RBBM and cache setup in order (step 4): busy mask, hysteresis, AHB, RBBM_CTL, hang detection, UCHE line size, RBBM_CLOCK_CTL and
      RBBM_GPR0_CTL per chip, RB_GMEM_BASE_ADDR with OCMEM, perf counters, interrupt mask 0x0231ef22.
- [x] D3 Ring and memptrs reset with the fence clamp (step 5), CP_RB_CNTL 0x0800020c and CP_RB_BASE (step 6).
- [x] D4 CP_PROTECT_CTRL = 7 and the 13 entries of 5.4 (step 7), each checked against the encoding rule.
- [x] D5 CP_DEBUG, ME and PFP microcode through the ports, CP_QUEUE_THRESHOLDS per chip, CP_ME_CNTL = 0 (steps 8-12).
- [x] D6 CP_ME_INIT and the idle wait (step 13: RPTR == WPTR, then RBBM_STATUS.GPU_BUSY clear, 1 s each); a failure halts the ME
      again. The interrupt line is attached only after the first initialisation succeeded.

### E. Submission (10)
- [x] E1 Kernel ring sequence per job (10.4) through AdrenoCs `emit_submit` (IB calls with a type-2 NOP, SCRATCH_REG2, HLSQ_FLUSH, WFI,
      CACHE_FLUSH_TS with IRQ), context-restore and IB-target rules, one ring of 32 KB, at most 8 jobs in flight (submit waits up to 1 s
      for a slot).
- [x] E2 Fences: `FenceTimeline` signalled in order from the memptrs fence; retire on interrupt bit 20 or by polling.
- [x] E3 Indirect buffers checked before submission (dword aligned, 32-bit addresses, non-empty, IB2 nesting left to the CP).

### F. Interrupts (14)
- [x] F1 Fast routine: read RBBM_INT_0_STATUS, return false when no enabled bit is set, write it to RBBM_INT_CLEAR_CMD, hand over to
      deferred work; polling when the line cannot be attached.
- [x] F2 Error bits 8-11, 16, 21, 25 treated as fatal for the running job: recovery at once (the document's design choice); bits 1 and 5
      counted; CP_HW_FAULT and CP_PROTECT_STATUS read for the report.

### G. Hang detection and recovery (15.4)
- [x] G1 Hang check every 250 ms with progress detection over CP_IB1/IB2 base and size, at most 3 extra periods (AdrenoCs). It runs
      from `tick()`, which `wait()`, `submit()` and `service()` call (no timer service exists for units; see Open gaps).
- [x] G2 Diagnosis: CP_SCRATCH_REG0..7 and the register dump ranges of 5.5 (context ranges twice, VBIF ranges).
- [x] G3 Recovery: RBBM_SW_RESET_CMD 1, read back, 0; power cycle; full re-init; hung job failed; later jobs resubmitted; ring positions
      reset and the fence slot clamped to the last submitted number.

### H. Power (15)
- [x] H1 Power-on order (15.1, 7 step 1): supplies, power domain, core rate, clocks, bus clock, bandwidth vote; undone in reverse on failure.
- [x] H2 VBIF halt (15.3): mask 0x3f (0x7 on A306/A306A), poll HALT_CTRL1 up to 1 s, then 0; a timeout refuses the power-down.
- [x] H3 Power-off order (15.1): idle wait, VBIF halt, bus clock, clocks, core parked at 27 MHz, supplies, power domain; full re-init next.
- [x] H4 Runtime suspend after 66 ms without work; resume with the full initialisation; system suspend waits up to 1 s for work.
- [x] H5 Busy counter RBBM_PERFCTR_RBBM_1 (LO then HI) and the load over a sampling period; operating point choice and bandwidth vote
      (rate * 8 bytes per second).

### I. OCMEM (9.5, A330 / A305B)
- [x] I1 OCMEM block (`AdrenoA3xxOcmem`): HW_VERSION / HW_PROFILE decoding, macro and region states (half-size last region), PSGSC_CTL /
      REGION_MODE_CTL writes, GFX_MPU window, free (CLK_OFF, wide, window 0, clocks off), every failure reported by name.
- [x] I2 GMEM from OCMEM at start (the `sram` phandle, else the first enabled `qcom,msm8974-ocmem` / `qcom,msm8226-ocmem` node; size a
      multiple of 64 KB), RB_GMEM_BASE_ADDR = offset >> 14; without OCMEM the GPU still runs (command streams), `status()` says why and
      MSM_PARAM_GMEM_SIZE is 0. The secure-monitor paths are a [gap].

### J. Memory (9)
- [x] J1 GPU address space (`AdrenoA3xxMemory`): the kernel range [max(16 MB, aperture start), min(end, 4 GiB)); the alignment of every
      object kind of 9.2 (ring, IB, shader code, constants, colour, VSC, private memory, border colours, textures, vertex/index, queries),
      GMEM depth 4 KB / buffer 16 KB; `GpuBuffer` below 4 GiB refusing addresses outside the range; an address allocator for the IOMMU
      case (R1).
- [x] J2 Surface layout (`AdrenoA3xxLayout`, 9.3): pitch alignment, levels, layer sizes (arrays and cubes keep level 0 size 4 KB aligned,
      the 3D rule with the 0xf000 limit), tiled heights; refusals for sizes, levels, layers, blocks and overflow.

### K. Rendering (11)
- [x] K1 Batch state restore (11.2) with the A320 RMW and the patch-level-0 dummy draw (`AdrenoA3xxState`).
- [x] K2 Program state (11.3): BUFFER/CACHE decision, HLSQ/SP/VPC registers, VS outputs, FS MRT outputs, flat and point-sprite modes,
      the binning-pass program; shader code through the Ir3 unit (`shader_info_from` reads the compiler's metadata; AdrenoA3xxProgramTest
      links shaders compiled by the real ir3 compiler for an A320). Packing decisions are [gap]s.
- [x] K3 Private memory (11.4: plan and SP_xS_PVT_MEM registers) and constants (11.5: direct, indirect with the 8-vec4 rule and the WFI
      of 16, address tables padded with 0xffffffff, HLSQ_FLUSH).
- [x] K4 Vertex fetch (11.6) with SWITCHNEXT before system values and the dummy slot.
- [x] K5 Rasterizer, depth, stencil, blending (11.7), with the viewport, scissors, depth clamp, polygon offset, RENDER_CONTROL and BIN_WIDTH.
- [x] K6 Textures, samplers, mip addresses, border colours (11.8); mirror-clamp on NPOT textures and stencil texturing are refused ([gap]).
- [x] K7 Draws (11.9): initiator (index sizes split over bits 11/13, instances - 1, VIS_CULL), index range with the bias saturating,
      restart, the patch-level-0 dummy draw and HLSQ_CONST_VSPRESV_RANGE_REG before each draw (16).
- [x] K8a GMEM bin layout (steps 1-4 with the GMEM placement), VSC pipe assignment, bin index in pipe, the binning decision, the per-batch
      VSC registers and the per-bin PC_VSTREAM_CONTROL / CP_SET_BIN_DATA / CP_SET_BIN (`AdrenoA3xxBins`).
- [x] K8b GMEM batches (`AdrenoA3xxGmem`, 11.10): the plan (bins, GMEM placement, binning decision) with every framebuffer refusal; the
      binning pass (steps 1-12) with the A320 dummy resolve-pass draw before and after it (16); per bin RB_MODE_CONTROL, restore, RB_DEPTH /
      RB_STENCIL INFO and PITCH, bin selection, RB_MRT[n].BUF_INFO / BUF_BASE in TILE_32X32, SP_FS_IMAGE_OUTPUT, window offset and screen
      scissor, the rendering stream, resolve; the resolve per buffer (RB_COPY_CONTROL / DEST_*, DEPTH32_RESOLVE for Z32F); the restore per
      buffer (texture coordinates by CP_MEM_WRITE, UCHE invalidated, the blit program linked for the buffer's format, depth and stencil through
      their colour views, Z32F through a gl_FragDepth shader); bypass rendering with GMEM_BYPASS and BIN_WIDTH = the colour pitch in pixels; the
      query base at the start of each bin (11.12); bins in serpentine order. AdrenoA3xxGmemTest runs whole batches on a GMEM model.
- [x] K9 Occlusion queries (11.12), user clip planes, point sprites, dual-source blending, primitive restart, instancing (18 item 12).
- [x] K10 Formats (11.13) and the FS output-format exceptions (table properties derived by `generate_tables.py`).
- [x] K11 `graphics::IGraphicsDevice` (`AdrenoA3xxGraphicsDevice.hpp/.cpp`) over the above: buffers, images (B8G8R8A8 / R8G8B8A8 colour,
      D32Float depth; linear, one level), TGSI vertex and fragment modules compiled by the ir3 unit into GPU memory, pipelines (vertex inputs
      from the VS metadata, culling, winding, depth compare, blending per target with the constant), command buffers recorded by
      `graphics::CommandRecorder`. At submit each render pass becomes GMEM batches: the clear as a solid-program RECTLIST (11.11), every draw
      with all its state recorded into the rendering stream (VIS_CULL use) and, with hardware binning, into the binning stream with the binning
      program; the blit and depth-blit programs of the restore compiled at initialize(), the blit vertex buffer filled; bypass when there is no
      GMEM; a pass split into several batches when a stream is full. Each batch is one ring job, waited for; `service()` is called at every
      submit (and the waits run it). AdrenoA3xxGraphicsDeviceTest runs the jobs on a render model (`tests/FakeAdrenoA3xxRender.hpp`, with the
      ir3 interpreter `tests/FakeAdrenoA3xxShader.hpp`) and compares the pixels.

### L. Upper interface and registration (DriverArchitecture 3.14, 4)
- [x] L1 `AdrenoA3xxRegistration.cpp`: description, factory that refuses a non-A3xx chip ID, the instance (start, stop, suspend, resume,
      status texts), `probe()`.
- [x] L2 `graphics_device()`: the device is made after the GPU started (GMEM size 0 when an A330 / A305B got none from OCMEM) and destroyed
      before it stops; host builds only (R5). AdrenoA3xxRegistrationTest.

## Parts

| Section of the document | File | Host test | State |
|---|---|---|---|
| Companion tables | `AdrenoA3xxRegisters.hpp`, `AdrenoA3xxPackets.hpp`, `AdrenoA3xxFormatTable.hpp` (generated by `generate_tables.py`) | AdrenoA3xxCatalogTest | complete |
| 1 identification, 4 resources, 7 per-chip values, 8.1 firmware names, 16 per-chip quirks | `AdrenoA3xxCatalog.hpp/.cpp` | AdrenoA3xxCatalogTest | complete |
| 7 bring-up steps 3-13, 5.4 protection | `AdrenoA3xxInit.hpp/.cpp` | AdrenoA3xxInitTest | complete against the GPU model |
| 8 firmware | `AdrenoA3xxFirmware.hpp/.cpp` | AdrenoA3xxInitTest | complete |
| 4 resources, 7 step 1, 15.1-15.3 power and VBIF halt | `AdrenoA3xxPower.hpp/.cpp` | AdrenoA3xxGpuTest, AdrenoA3xxRegistrationTest | complete |
| 15.4 hang check and recovery (over AdrenoCs) | `AdrenoA3xxHang.hpp/.cpp` | AdrenoA3xxGpuTest, AdrenoA3xxGpuThreadTest | complete |
| 10 submission, 14 interrupts, 15 power states and frequency, 5.5 register dump | `AdrenoA3xxGpu.hpp/.cpp` | AdrenoA3xxGpuTest (kernel stubs: no deferred thread, everything pumped), AdrenoA3xxGpuThreadTest (host threads) | complete against the GPU model |
| registration, `probe()` | `AdrenoA3xxRegistration.hpp/.cpp` | AdrenoA3xxRegistrationTest | complete |
| GPU model | `tests/FakeAdrenoA3xxGpu.hpp`, `tests/FakeAdrenoA3xxRig.hpp`, `tests/FakeAdrenoA3xxFirmware.hpp` | all of the above | executes the ring and IBs (type 0 with protection, CP_MEM_WRITE, CP_EVENT_WRITE, CP_WAIT_FOR_IDLE, CP_NOP, CP_ME_INIT, IB calls one level deep), raises INT_0 bits 9, 10, 16, 20, models SW reset, the VBIF halt, the busy counter, a hung CP; `run_ib` hands the jobs to the render model |
| 17 MSM parameters, SYSPROF | `AdrenoA3xxParams.hpp/.cpp` | AdrenoA3xxParamsTest | complete |
| 9.5 OCMEM | `AdrenoA3xxOcmem.hpp/.cpp`, used by `AdrenoA3xxRegistration.cpp` | AdrenoA3xxOcmemTest (OCMEM register model `tests/FakeAdrenoA3xxOcmem.hpp`, A330 start through the registry) | complete against the model |
| 9.1, 9.2 address space and alignment | `AdrenoA3xxMemory.hpp/.cpp` | AdrenoA3xxLayoutTest | complete |
| 9.3 surface layout | `AdrenoA3xxLayout.hpp/.cpp` | AdrenoA3xxLayoutTest | complete |
| 11.2, 11.4, 11.5, 11.6, 11.9, 16 state streams | `AdrenoA3xxState.hpp/.cpp` | AdrenoA3xxStateTest (PM4 decoder `tests/FakeAdrenoA3xxStream.hpp`) | complete |
| 11.10 bins and VSC pipes | `AdrenoA3xxBins.hpp/.cpp` | AdrenoA3xxStateTest, AdrenoA3xxGmemTest | complete |
| 11.10 binning pass, per-bin registers, resolve, restore, bypass; 16 A320 binning workaround | `AdrenoA3xxGmem.hpp/.cpp` | AdrenoA3xxGmemTest (GMEM model `tests/FakeAdrenoA3xxGmem.hpp`: resolves, restores and the rendering stream's writes on real bytes; blit shaders compiled by the ir3 compiler for an A320) | complete against the model |
| 11.3 program state | `AdrenoA3xxProgram.hpp/.cpp` (needs the Ir3 unit) | AdrenoA3xxProgramTest | complete |
| 11.7 rasterizer, depth, stencil, blend; user clip planes | `AdrenoA3xxRaster.hpp/.cpp` | AdrenoA3xxRasterTest | complete |
| 11.8 textures, samplers, border colours | `AdrenoA3xxTexture.hpp/.cpp` | AdrenoA3xxTextureTest | complete |
| 11.12 occlusion queries | `AdrenoA3xxQuery.hpp/.cpp` | AdrenoA3xxRasterTest | complete |
| 11.13 formats, 16 render-target rules | `AdrenoA3xxFormats.hpp/.cpp` over the generated `AdrenoA3xxFormatTable.hpp` | AdrenoA3xxTextureTest | complete |
| upper interface (`graphics::IGraphicsDevice`), `graphics_device()` | `AdrenoA3xxGraphicsDevice.hpp/.cpp`, `AdrenoA3xxRegistration.cpp` | AdrenoA3xxGraphicsDeviceTest (render model `tests/FakeAdrenoA3xxRender.hpp` running the jobs' streams, ir3 interpreter `tests/FakeAdrenoA3xxShader.hpp`), AdrenoA3xxRegistrationTest | complete against the model; host builds only (R5) |

Register offsets in this unit are dword offsets as the document gives them; `IRegisterSpace` accesses use offset * 4.

## Never run on hardware

No A3xx board is available and no QEMU machine models an Adreno. Everything is checked against `tests/FakeAdrenoA3xxGpu.hpp`, a model of the
GPU's registers, CP and interrupt written from the same document. Only the AArch64 kernel image builds the unit (`arch: aarch64`); it is
reached through the devicetree (`FdtPlatformBus`) when `Units.list` names it. On hardware look first at the instance's `status()`:
"no firmware: qcom/a300_pm4.fw" (no file system on AArch64 yet, see gaps), "bring-up: CP not idle" (microcode or ring wrong), "VBIF halt
timed out".

## Open gaps

| Gap | Cause |
|---|---|
| The SoC IOMMU in front of the GPU (MSM IOMMU v0 on APQ8064, the qcom SMMU on MSM8916/8917) is not programmed; GPU addresses are bus addresses | The document describes no IOMMU programming (9.1 says only that one is required). The unit requires the `iommus` reference and drives the GPU through `AdrenoA3xxGpuMemory` with GPU address = bus address, which works only while the IOMMU is in bypass. Integration request R1. |
| `operating-points-v2` tables are not read | `IPlatformBus` exposes only devices (nodes with `compatible`); OPP entries are child nodes without one. With a v2 table the unit uses the `core` clock's current rate as its only point and says so in `status()`. Integration request R2. |
| RBBM_HW_VERSION / HW_RELEASE / HW_CONFIGURATION are not read | Their encoding is unknown (1.2, 19); identification is from the devicetree. |
| CP_ME_INIT payload, firmware header dword, microcode RAM sizes | Unverified in the document (8, 19): the values are sent unchanged and no size limit beyond the image container's is applied. |
| Field meanings of RBBM_AHB_CTL1, RBBM_RBBM_CTL, RBBM_GPR0_CTL, RBBM_INTERFACE_HANG_INT_CTL, CP_PROTECT_CTRL, the VBIF registers, the upper bits of CP_QUEUE_THRESHOLDS 0x003e2008 | Unknown (19): the values are written as given, in the given order. |
| No firmware on AArch64 today | `services.firmware` is null on images without a file system (DriverArchitecture 3.5, 12): `start()` fails with "no firmware: qcom/a300_pm4.fw". |
| Interrupt error bits stop the job and recover at once | The kernel only logs them (14); the document names immediate recovery as the better design (14), which the unit follows. |
| The register dump reads the second context bank (0x2400 ...) as the kernel does | Its meaning is unverified (3, 19). |
| Everything is checked against a model written from the document | No hardware, no QEMU machine. |
| The hang check, runtime suspend and frequency choice run only when someone waits, submits or calls `service()` | There is no timer service in `DriverServices`. The 3D device calls `service()` at every submit and waits for every job it submits (the wait runs the checks), so no job is in flight between calls; an idle GPU is suspended at the next submit or present, not after 66 ms. |
| The frequency policy (up at >= 90 % load, down at <= 30 %, one point per 50 ms sample) is this unit's choice | The document gives only the busy counter and that the rate is set on the SoC clock controller (15.2). |
| The A305B speed bin is not reported (MSM_PARAM_CHIP_ID carries the chip ID only; the speed bin reads 0) | The speed bin comes from a QFPROM fuse (17); there is no nvmem / fuse service in `DriverServices` and the document gives no fuse address. |
| Parameters of later generations (e.g. MSM_PARAM_PRIORITIES beyond the shared set, HIGHEST_BANK_BIT, MACROTILE_MODE, UCHE_TRAP_BASE) are refused with EINVAL | Section 17 lists none of them for A3xx, and the Linux kernel refuses them on A3xx. |
| OCMEM secure-monitor calls (restore security configuration, lock / unlock) are not made; REGION_MODE_CTL and GFX_MPU_START/END are written directly | The document gives no call IDs (9.5). On firmware that owns OCMEM locking the direct writes may be ignored and the GPU then faults on GMEM access. |
| OCMEM PSGSC_CTL[i] at 0x3c + 4 * i | The stride is unverified (9.5); only region 0 matters on MSM8226; MSM8974 regions 1 and 2 may be at the wrong address. |
| OCMEM INTERLEAVING (HW_PROFILE bit 17) is decoded but not used | The document gives no meaning for interleaved layouts. |
| The OCMEM `core` clock is set to "its minimum rate" by asking for 1 Hz | The clock service has no "round to minimum" call; the clock controller rounds up to its lowest rate. |
| Cube maps are laid out like arrays of 6 faces | 9.3 does not describe a separate cube rule; tiled heights are not rounded to a power of two for cubes, as the document says. |
| Bin layout: when a bin is already 32 pixels in the direction the rule of 11.10 step 2 would grow, the other direction grows instead | Without this the document's rule loops forever for areas that are only one bin tall or wide; with it the result is the same whenever the document's rule ends. |
| The AArch64 image has no 3D device: `AdrenoA3xxGraphicsDevice.cpp` is empty there and `graphics_device()` is not offered (`ADRENO_A3XX_GRAPHICS_DEVICE`, as the A2xx and VivGc units do) | `src/Graphics/Graphics3D/IGraphicsDevice.hpp` has float members (viewports, clear values, blend constants, sampler LODs); the AArch64 kernel is built with `-mgeneral-regs-only`. The device itself computes only with softfloat. Integration request R5. |
| The 3D device offers triangle lists, 4 colour targets of B8G8R8A8 / R8G8B8A8 (linear, one level), D32Float depth without stencil, Float1-4 vertex attributes, 16 textures with nearest / linear and repeat / clamp-to-edge, blending with the constant | The other `DeviceInfo` features (lines, instancing, queries, stencil, mipmaps, other formats, address modes, compute, storage, MSAA, depth bias, clip distances) are not offered: their feature bits stay clear and the device refuses them (`GdFailure::Unsupported`, null pipelines and images). The emitters below support several of them (queries, stencil, instancing, user clip planes); wiring each one into the device is further work. |
| Each submit waits for its jobs | Simplest correct ordering with the resource lifetimes of `IGraphicsDevice` (buffers may be rewritten right after submit); no pipelining between frames. |
| Each VSC pipe gets a 32 KB visibility-stream buffer | The document gives no size rule for the pipe data (11.10); 32 KB holds the streams of this unit's 64 K-dword binning stream limit. |
| Push constants go to CONST[0..] of both stages, up to each program's constlen | DriverArchitecture leaves the constant mapping to the device; the ir3 compiler maps CONST[i] to c[i] in both stages. |
| The blit vertex attributes are fetched with WRITEMASK 0xf and CONSTFILL, relying on CONSTFILL supplying 0, 0, 1 for the components the format lacks | 11.6 names CONSTFILL without saying what it fills; the blit shaders read a vec4 position (w must be 1). |
| The render model judges winding (GRAS_SU_MODE_CONTROL.FRONT_CW) in window coordinates, y down, and interpolates a 2-vertex RECTLIST's varying x along x and y along y | The document does not say which orientation FRONT_CW refers to or how a rect list interpolates; to be checked on hardware. |
| Resolve and restore draw a RECTLIST of 2 auto-indexed vertices with VFD_INDEX_MIN 0 / MAX 2 | 11.10 says 2 vertices for the resolve (and the A320 workaround uses indices 2 and 1), while 11.9 describes a rect list as 3 vertices; the blit vertex buffer holds 3 positions so either reading fetches valid data. |
| Per bin, GRAS_SC_CONTROL = RENDERING_PASS is written before the rendering stream, and RB_MODE_CONTROL is written again after a restore | The document's per-bin steps do not restore them, but the previous bin's resolve leaves RESOLVE_PASS and the restore draws with MRT 0. |
| The restore writes RB_WINDOW_OFFSET = 0 and GRAS_SU_MODE_CONTROL = 0, and restores one buffer per draw through RB_MRT[0] | The document's screen and window scissor (0, 0)-(w - 1, h - 1) are bin-local, which needs a zero window offset after the previous bin set one; culling left by the rendering stream must not drop the rectangle; one texture per draw keeps the blit program to one sampler. |
| The 32-bit float depth restore writes RB_MRT[0].CONTROL = 0 (no colour write) | 11.10 gives only the depth registers of that draw. |
| The resolve's RB_COPY_DEST_INFO.SWAP follows the per-bin rule (WZYX for a TILE_4X4 destination, else the format's swap); the A320 workaround's scratch destination has COMPONENT_ENABLE 0xf, ENDIAN_NONE, WZYX | The document names the fields without these values. |
| The texture coordinates of a restore are made visible with CACHE_FLUSH, CP_WAIT_FOR_IDLE, then the UCHE invalidation of 9.4 | 11.10 says only "flush/invalidate UCHE". |
| "CP_NOP x4" of the binning pass step 12 is one CP_NOP with 4 zero dwords | As 11.2 step 13 spells it. |
| Bypass rendering refuses depth and stencil buffers | 11.10 describes bypass for colour targets only (RB_MRT registers); the upper layer uses GMEM rendering when depth or stencil is bound. |
| GMEM contents are modelled linear in the tests | TILE_32X32's swizzle is undocumented (19); the model checks that restore, rendering and resolve agree on each buffer's base and pitch. |
| Varyings are packed as one contiguous component range per FS input (from its first to its last read component), not compacted further | The ir3 compiler places FS input i component c at location 8 + 4i + c; the document's packed slots are honoured within that range. Up to 31 components (TOTALVSOUTVAR is 5 bits): more is refused with TooManyVaryings. |
| INITIALOUTSTANDING counts the ij, frag-coord and face system values; an unbound MRT reads regid 0xfc and RB_MRT CONTROL 0 | The document gives the fields but not these values (11.3, 19). |
| gl_FragCoord and gl_FrontFacing inputs are wired in the registers but cannot be produced yet | The ir3 compiler refuses FS POSITION / FACE inputs (Unsupported); ShaderInfo fields exist for when it does. |
| Point-sprite coordinates are chosen by `sprite_coord_enable` (a mask of FS GENERIC inputs) | TGSI has no PCOORD semantic in `gcn::TgsiSemantic`; the upper layer passes the mask. |
| The binning-pass program keeps the normal HLSQ_CONTROL values | 11.3 lists only the SP/VPC differences for the binning variant. |
| An empty scissor is encoded as TL (1, 1), BR (0, 0) | The document says only that the scissor is inclusive; an empty one needs BR < TL. |
| Mirror-clamp on non-power-of-two textures is refused (MirrorClampNpot) | 16 says it only works on power-of-two textures; the substitute other drivers use is not in the document. |
| Stencil (S8_UINT) texturing is refused | 11.8 gives no texture path for the separate stencil. |
| The sampler CLAMPENABLE bit is left 0; texture SWAP is 0 with the channel order expressed in the swizzle | Neither is described for sampling (11.8, 19). |
| Arrays and cubes set DEPTH = layers - 1 and LAYERSZ1; 3D sets DEPTH, LAYERSZ1 and LAYERSZ2 (low 4 bits of the last level's layer size in 4 KB) | The document gives the fields without their exact encoding for cubes and the LAYERSZ2 width. |
| Integer border colours put the low 16 bits at bytes 16-23 | The border entry's 16-bit integer half is not described beyond its position. |
| Depth textures sample as (X, 0, 0, 1); compressed formats get bytes per block from a table in `generate_tables.py` | Formats.md lists the formats without these properties. |
| Occlusion queries sum the four RB sample counters (0, 4, 8, 12) of the 128-byte sample | 11.12 gives the layout; the counter count per GPU is not confirmed. |

## Integration requests

### R1: an IOMMU service for SoC GPUs behind a system IOMMU
- File: src/Hardware/Driver/ (a new shared interface, e.g. `IIommuDomain` in `DriverRegistry.hpp`'s `DriverServices`), or a Support unit
  for the MSM IOMMU v0 / qcom SMMU.
- Change: `DriverServices::iommu` with `attach(const PlatformDevice&, const PlatformReference& iommus)`, `map(iova, physical, bytes, flags)`,
  `unmap(iova, bytes)`, `aperture()`; the unit's `AdrenoA3xxGpuMemory` then maps through it instead of using bus addresses.
- Why: the GPU's AXI port is behind the SoC IOMMU (9.1); the A3xx document does not describe how to program it.
- Without it: the unit works only where the firmware left the IOMMU in bypass; AdrenoA3xxGpuTest covers the unit's side (every GPU address
  comes from `AdrenoA3xxGpuMemory`).

### R2: reading child nodes of a devicetree node (operating-points-v2)
- File: src/Hardware/Driver/PlatformDevice.hpp (`IPlatformBus`), src/Hardware/Driver/FdtPlatformBus.cpp
- Change: `[[nodiscard]] virtual bool child_property(uint32_t phandle, uint32_t nth_child, StringView name, ConstByteView* out) const`
  (false past the last child), so a unit can walk the OPP table its `operating-points-v2` phandle names (`opp-hz`, `opp-microvolt`).
- Why: section 4: the highest operating point is the run rate; MSM8916/8917/8974 publish only v2 tables.
- Without it: v1 tables are read; with a v2 table the `core` clock's current rate is used (status says so). AdrenoA3xxCatalogTest covers
  the v1 parser.

### R3: AdrenoCsFault.hpp and AdrenoCsInit.hpp both define `adreno_cs::CpPipe`
- File: src/Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsInit.hpp (line 70) and AdrenoCsFault.hpp (line 75).
- Change: one definition (the Fault one has `Count` and the DDE names), included by both.
- Why: no file can include AdrenoCsCp.hpp (which includes AdrenoCsInit.hpp) and AdrenoCsFault.hpp together.
- Without it: this unit keeps the hang check and recovery in AdrenoA3xxHang.cpp, a translation unit that includes only AdrenoCsFault.hpp, behind
  its own interface (AdrenoA3xxHang.hpp).

### R4: the unit in the AArch64 image
- File: src/Hardware/Driver/Units.list
- Change: add `src/Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx`.
- Why: so that the AArch64 kernel image registers `hardware::adreno_a3xx::register_adreno_a3xx`.
- Without it: the unit is built and tested only by `scripts/driver-unit-check.sh`.

### R5: an IGraphicsDevice the AArch64 kernel can compile
- File: src/Graphics/Graphics3D/IGraphicsDevice.hpp (and GraphicsTypes.hpp), or the AArch64 kernel flags (cmake/).
- Change: either float-free interface types (bit patterns or fixed point for viewports, clear values, blend constants, sampler LODs,
  depth bias), or FP/SIMD enabled for the files of 3D devices in the AArch64 kernel with the FP state saved on context switch.
- Why: the A3xx exists only on AArch64 SoCs; its 3D device is complete but compiles only in host builds.
- Without it: the AArch64 image runs the GPU (command streams, power, hang recovery) without `graphics_device()`; the device is tested on the
  host (AdrenoA3xxGraphicsDeviceTest).

## How to check

```
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx --clean
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx --test AdrenoA3xxGpuTest
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx --no-compile --test AdrenoA3xxGraphicsDeviceTest
```

Tests (all host tests, ASan and UBSan, built from the manifest): AdrenoA3xxCatalogTest, AdrenoA3xxInitTest, AdrenoA3xxGpuTest (kernel
stubs: no deferred-work thread, everything pumped), AdrenoA3xxGpuThreadTest (host threads: submitters, waiters, `service()` and the
interrupt routine at once), AdrenoA3xxRegistrationTest, AdrenoA3xxParamsTest, AdrenoA3xxOcmemTest, AdrenoA3xxLayoutTest,
AdrenoA3xxStateTest, AdrenoA3xxProgramTest, AdrenoA3xxRasterTest, AdrenoA3xxTextureTest, AdrenoA3xxGmemTest,
AdrenoA3xxGraphicsDeviceTest. AdrenoA3xxGpuThreadTest was also built with `-fsanitize=thread` instead of `address,undefined` (review pass,
2026-12-23, output in `build/hosttmp/AdrenoA3xx/tsan/`): passed with no ThreadSanitizer report (the compiler's only remark is `-Wtsan` on
the `__atomic_thread_fence` in AdrenoCs's `WptrDoorbell::ring`, a shared file).

On real hardware look first at the driver registry's listing of the `adreno-a3xx` instance (the unit writes no log line of its own) and at
its `status()` text: "not started", "no firmware: qcom/...", "no power: <step> <status>", "bring-up: ...", "running...", "suspended"
(see "Never run on hardware").

Last result (review pass after pass 5, 2026-12-23; the review limited VFD element sizes to the 5-bit SHIFTCNT field, 31 bytes):

```
compile aarch64: ok (20 sources, 0 warnings)
test AdrenoA3xxCatalogTest: passed
test AdrenoA3xxInitTest: passed
test AdrenoA3xxGpuTest: passed
test AdrenoA3xxGpuThreadTest: passed
test AdrenoA3xxRegistrationTest: passed
test AdrenoA3xxParamsTest: passed
test AdrenoA3xxOcmemTest: passed
test AdrenoA3xxLayoutTest: passed
test AdrenoA3xxStateTest: passed
test AdrenoA3xxProgramTest: passed
test AdrenoA3xxRasterTest: passed
test AdrenoA3xxTextureTest: passed
test AdrenoA3xxGmemTest: passed
test AdrenoA3xxGraphicsDeviceTest: passed
driver-unit-check: AdrenoA3xx passed
```
