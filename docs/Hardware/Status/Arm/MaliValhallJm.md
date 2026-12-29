# Arm Mali Valhall with the job manager (G57, G68, G77, G78, G78AE): state of the driver unit

The unit `src/Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm` (manifest `Driver.unit`, name `MaliValhallJm`, namespace
`hardware::mali_valhall_jm`) is written from [docs/Hardware/Arm/MaliValhallJm.md](../../Arm/MaliValhallJm.md) and its companions
(Descriptors, Formats, Counters). It is built into the AArch64 image only (`arch: aarch64`: every v9 Mali sits in an Arm SoC). Its
dependency on the Mali shader instruction set unit (`src/Hardware/GraphicsProcessingUnit/Arm/MaliIsa`, wave 1) starts with the compute
and draw items and of the 3D device (`needs:` line of Driver.unit); the Bifrost sibling (same wave) is used only through its document. The
checklist is done or recorded as open gaps: rework pass 1 wrote the fullscreen job (D12) and the `IGraphicsDevice` backend (D11), and
rework pass 2 added a shading model (`tests/FakeMaliValhallJmShading.hpp`) that runs the compiled Valhall programs through the MaliIsa
unit's instruction model and rasterizes triangles, so the 3D device's drawn pixels are checked against a CPU reference.
The checklist below is the plan and the record. Everything is checked against a register and memory model written
from the document (`tests/FakeMaliValhallJmGpu.hpp`) by the same agent as the driver. **Nothing in it has run on a Mali GPU, and no QEMU
machine models one.**

## Checklist

In bring-up order. `[x]` done and tested, `[ ]` remaining, `[gap]` an open gap with its cause (section "Open gaps").

### Generated tables (companion files)

- [x] T1 `generate_tables.py`: every register of section 5 (GPU control, job control and the slot block, MMU and the address-space
  block), the GPU_COMMAND, JS_COMMAND and AS_COMMAND values, the JS_CONFIG, JS_XAFFINITY and AS_TRANSCFG fields
  (`MaliValhallJmRegisters.hpp`)
- [x] T2 the exception codes of 5.4 with their names, ranges expanded (`MaliValhallJmRegisters.hpp`, `exception_name()`)
- [x] T3 every enumeration, structure field (bit, width, storage rule) and job aggregate of MaliValhallJm.Descriptors.md
  (`MaliValhallJmDescriptors.hpp`), and the field writer/reader on views (`MaliValhallJmPack.*`)
- [x] T4 the Pixel Format words, binding flags and blendable formats of MaliValhallJm.Formats.md
- [x] T5 the counter names and positions of MaliValhallJm.Counters.md (G77 and G78 layouts)

### Identification (sections 1, 5.1, 7.2, 16)

- [x] I1 GPU_ID decoding (arch major/minor/rev, product major, version major/minor/status), the 0xF00F product mask, MT8188's 0x9093,
  refusal of anything that is not arch 9
- [x] I2 errata per product and revision (kbase table of section 16, status variants, the "highest listed version below" fallback,
  software-model parts), the always-reported errata
- [x] I3 features per product (section 16; L2_CONFIG on G78, G68, G78AE), counter layout (G77 or G78), tile buffer
- [x] I4 feature-register decoding of 7.2 (L2 slices, bus width, bin size, levels, AFBC, cores and core ID range, threads, workgroup,
  tasks, registers, TLS instances, thread-group split), THREAD_FEATURES in the JM layout with the implementation technology
- [x] I5 the devicetree table (generic, MT8188, MT8192, MT8370 power domains and flags; FORCE_AARCH64_PGTABLE; supply names)

### Bring-up (sections 4, 6, 7)

- [x] B1 platform resources in the probe order of 7.1 (power domains, resets, core clock, `bus`, `bus_ace`, `mali` supply), rollback,
  `Unsupported` taken as "left as the firmware set it"
- [x] B2 MMIO window (16 KiB; 128 KiB on G78AE) and the three named interrupts `job`, `mmu`, `gpu`
- [x] B3 soft reset: mask 0, clear RESET_COMPLETED, SOFT_RESET, poll bit 8 (10 us, 10 ms), HARD_RESET fallback (100 us, 10 ms), clear all,
  mask 0x00010081 (the documented 0x00030081 without CLEAN_CACHES_COMPLETED: see "Decisions")
- [x] B4 configuration after every reset (7.4 step 1, 5.1): SHADER_CONFIG = VAR_ALGORITHM (written only when a bit is needed),
  TILER_CONFIG read and written back, L2_MMU_CONFIG limit fields cleared per product (kbase), JM_CONFIG IDVS group size 15 keeping bits
  2..8 as read, then COHERENCY_ENABLE
- [x] B5 coherency selection (7.2 step 5, kbase rules: none, `dma-coherent` = ACE-Lite, `system-coherency` override checked against
  COHERENCY_FEATURES)
- [x] B6 power on: core-group mask (7.4 step 2), L2 (20 ms), shader cores (20 ms), tiler (1 ms); READY polled
- [x] B7 power off: shader (2 ms), tiler (2 ms), L2 (2 ms) with PWRTRANS polled; TTRX_921 L2 clean-and-invalidate before any shader
  power-down; GPU2017_1336 keeps the L2 up whenever the GPU is up on G77/G57
- [x] B8 core stacks under driver control (JM_CONFIG bit 8; STACK_PWRON/PWROFF; 7.4 "Core stacks"), off by default as in kbase
- [x] B9 full device reset (7.6): soft reset, power on, MMU reset, job IRQ clear and mask, counters re-enabled

### Interrupts (sections 6, 14)

- [x] Q1 the `gpu` handler: fault record (GPU_FAULTSTATUS, address, MULTIPLE_FAULT; decoded with `exception_name()`,
  `access_type_name()`, `decode_fault_source()`), mask 0 until the next reset, PERFCNT_SAMPLE_COMPLETED counted, clear with the status
  read; ignores an unpowered GPU, a status of 0 (shared line) and all-ones (dead device)
- [x] Q2 the `job` handler: top half masks JOB_IRQ_MASK, deferred part (10.3) completes, signals, unmasks and re-checks RAWSTAT
  (`MaliValhallJmJobManager::interrupt_routine()`, `work_routine()`), tested with a real `DeferredWork` thread
- [x] Q3 the `mmu` handler: top half masks and signals the `DeferredWork`, deferred part (9.5) — both written and tested
  (`handle_interrupt()`, `process_faults()`); the `DeferredWork` wiring and its test come with registration (U1)
- [x] Q4 polling without interrupt lines and without a thread (`DeferredWork::pump`), lines ignored while suspended — the job manager's
  part is done and tested (`poll()`, `MaliValhallJmJobPumpTest` without threads); the device-level wiring comes with registration (U1)

### Host cache maintenance and counters (15.4, 15.5)

- [x] C1 CLEAN_CACHES / CLEAN_INV_CACHES, completion polled in GPU_IRQ_RAWSTAT (10 us, 100 ms) and cleared by the waiter only
- [x] C2 cycle counter: reference-counted CYCLE_COUNT_START/STOP, 64-bit reads HI, LO, HI with retry (CYCLE_COUNT, TIMESTAMP)
- [x] C3 performance-counter sessions (buffer size, enable, dump with the clean on non-ACE, disable, reset during a session)

### Memory management (section 9)

- [x] M1 Mali LPAE page tables (TRANSTAB mode bits, MEMATTR 0x88/0x8D/0x88, leaf type 1 at every level, R/W/XN bits, outer
  shareable when coherent) on `driver::PageTableBuilder`, 4 KiB pages and 2 MiB blocks
- [x] M2 AArch64 4 KiB page tables (TRANSCFG ADRMODE 6, INA_BITS, PTW attributes; MEMATTR from the MAIR rule of 9.2; AF, AP, SH, XN)
- [x] M3 the lock region of 9.3 (width from fls64, minimum 32 KiB) and the AS command sequences: wait for AS_ACTIVE (10 us, 100 ms),
  enable (lock all, FLUSH_MEM, TRANSTAB, MEMATTR, TRANSCFG, UPDATE), disable (TRANSCFG unmapped), flush after map (FLUSH_PT) and unmap
  (FLUSH_MEM)
- [x] M4 GPU address spaces (contexts): VA allocator 32 MiB .. VA limit, placement rules of 9.4 (executable buffers within 16 MiB and
  away from 4 GiB boundaries, 2 MiB alignment for large buffers), map and unmap with the flush on the hardware AS
- [x] M5 hardware AS assignment with reuse, first free and LRU stealing of an idle AS (9.1), user counts
- [x] M6 heap buffers: 2 MiB rounding, no pages at first, grown 2 MiB at a time on translation faults (9.5)
- [x] M7 MMU fault handling (9.5): lowest AS first, FAULTSTATUS/ADDRESS, clear, heap growth or fault report and AS disabled, faulty AS
  left masked until reused
- [x] M8 fault source IDs (5.5): core ID, uTLB, requester names
- [x] M9 image layouts of 9.6 (linear, 16x16 U-interleaved order, AFBC header/body sizes, CRC)

### Job submission (section 10)

- [x] J1 job descriptors: header encoding, null, write value, cache flush jobs; chain rules of 10.5 (index, Dependency 2 for tiling
  jobs, barrier)
- [x] J2 submission through the NEXT registers (10.2): JS_COMMAND_NEXT idle check, AS, affinity, JS_CONFIG (AS, priority 8, flushes,
  chain flag, flush reduction), LATEST_FLUSH_ID, START; JS_FEATURES checked per job type
- [x] J3 completion (10.3): done and failed bits, JS_STATUS, NOP to the queued chain, JOB_IRQ_JS_STATE merged completions, restart of the
  queued chain, a fence timeline per slot
- [x] J4 timeouts (10.4, 15.3): 500 ms per job, soft stop of all slots, wait for idle (10 us, 10 ms), full reset, resubmission; reset after
  JOB_BUS_FAULT on TTRX_3076 parts and after an AS command timeout
- [x] J5 context teardown: NOP the queued chain, HARD_STOP_0/1 by chain flag

### Firmware (section 8)

- [x] F1 parser of the TTRX_3485 workaround blob (header, info, blob descriptors; every offset and size checked) with truncation and
  bit-flip tests
- [x] F2 the dummy-job sequence (masks saved, SHADER_PWRON, WAIT_POWERUP, SERIALIZE runs, LOGICAL_SHADER_POWER once after each reset)
  through `IShaderPowerOn` in `MaliValhallJmGpuControl::power_on()`; the probe refusal on affected revisions (Erratum::Ttrx3485) without the
  blob is part of U2, where the firmware is requested

### Rendering and compute state (section 11)

- [x] D1 Shader Environment, Shader Program (three IDVS variants), resource tables with handles (tables 0..11, 61, 62)
- [x] D2 Local Storage: TLS size and total, WLS size, instances and total
- [x] D3 compute job (workgroup size, merging, task axis, counts); test against the model
- [x] D4 framebuffer descriptor, tile size rule of 11.8, colour buffer allocation, sample-position buffer (`MaliValhallJmFramebuffer.*`)
- [x] D5 fragment job and clear (bounding box in tiles, framebuffer pointer tags); clears run on the model
- [x] D6 tiler heap and context, hierarchy mask of 11.9 (`MaliValhallJmTiler.*`)
- [x] D7 malloc vertex job, Draw record, pixel-kill/ZS-update rules, attribute descriptors (POT and NPOT divisors), varyings in table 61 (`MaliValhallJmDraw.*`)
- [x] D8 blend descriptors, the A + B x C equation mapping, opaque mode, blend constant, RGB1 (`MaliValhallJmBlend.*`)
- [x] D9 textures, planes (generic, ASTC, AFBC, chroma), samplers (mirrored compare, anisotropy, round-to-nearest-even) (`MaliValhallJmTexture.*`)
- [x] D10 frame shaders (colour and depth preload through pre-frame DCDs) (`MaliValhallJmFrameShaders.*`)
- [x] D11 `graphics::IGraphicsDevice` backend over the MaliIsa Valhall compiler (`MaliValhallJmGraphicsDevice.*`, offered by the
  instance as `graphics_device()` outside AArch64): buffers and images on the device's own GPU context, TGSI programs compiled with the
  viewport transform appended, pipelines, command buffers turned into malloc vertex jobs (slot 1) and a fragment job (slot 0) with the
  colour and depth preloads; tested on the model (`MaliValhallJmGraphicsDeviceTest`): clears written to memory, every job walked and
  checked, and with the shading model the compiled position, varying, fragment and colour-preload programs run and triangles are
  rasterized: interpolated colours, push constants in both stages, the viewport transform (whole target and offset viewports), scissor,
  culling with both front faces, indexed and instanced draws, the LessEqual depth test and the depth written back, source-over blending,
  nearest and bilinear textures in both channel orders, the Intersect colour preload keeping the pixels around a draw, and two targets
  with one and with two colour outputs, all compared pixel by pixel with a CPU reference
- [x] D12 fullscreen job (type 12, 11.5): `add_fullscreen_job`, the fullscreen vertex array (`write_fullscreen_vertices`), walked and
  checked by the model (`MaliValhallJmDrawTest`)

### Power, protected mode and the rest (sections 15, 16)

- [x] P1 runtime suspend and resume (refuse while busy, masks, power off; full reset on resume), `suspend()`/`resume()`
- [gap] P2 frequency scaling (on-demand governor of 15.1 through `set_operating_point`)
- [x] P3 protected mode entry and exit (15.7)
- [x] P4 erratum 9435 rule for the soft-stop timer; TTRX_3076 reset

### Upper interface and registration

- [x] U1 `MaliValhallJmRegistration.cpp`: compatibles, the factory, the instance, `status()` texts
- [x] U2 `IGpuProbe` (`probe()`)

## Parts

| Section of the document | File | Host test | State |
|-------------------------|------|-----------|-------|
| 5 Registers, 5.4 exception codes | `generate_tables.py`, `MaliValhallJmRegisters.hpp` | `MaliValhallJmModelTest` | complete |
| Descriptors companion | `generate_tables.py`, `MaliValhallJmDescriptors.hpp`, `MaliValhallJmPack.*` | `MaliValhallJmPackTest` | fields complete; users in later passes |
| 1, 7.2, 16 identification | `MaliValhallJmModel.*` | `MaliValhallJmModelTest` | complete |
| 7.3 to 7.5, 14 (gpu line), 15.4, 15.5 cycle counter | `MaliValhallJmGpuControl.*` | `MaliValhallJmGpuControlTest` | complete against the model |
| 9 Memory management | `MaliValhallJmMmu.*` | `MaliValhallJmMmuTest` | complete against the model (image layouts remain) |
| 10.5 chain building and checking | `MaliValhallJmChain.*` | `MaliValhallJmJobManagerTest` | complete against the model |
| 10.2 to 10.4, 15.3 job slots | `MaliValhallJmJobManager.*` | `MaliValhallJmJobManagerTest`, `MaliValhallJmJobPumpTest` | complete against the model |
| 8 TTRX_3485 workaround | `MaliValhallJmDummyJob.*`, `MaliValhallJmMmu.*` (`map_fixed`) | `MaliValhallJmDummyJobTest` | complete against the model (no real blob) |
| Formats companion | `generate_tables.py`, `MaliValhallJmFormatTables.hpp`, `MaliValhallJmFormats.*` | `MaliValhallJmFormatsTest` | complete (306 formats, 47 blendable) |
| Counters companion, 15.5 sample layout | `generate_tables.py`, `MaliValhallJmCounterTables.hpp`, `MaliValhallJmCounters.*` | `MaliValhallJmFormatsTest` | complete (299 names, G77 and G78 layouts) |
| 9.6 image layouts | `MaliValhallJmImageLayout.*` | `MaliValhallJmImageLayoutTest` | complete for linear, U-interleaved, AFBC, CRC; YUV planes are laid out by the caller and given to the texture (D9) |
| 11.1 to 11.4, 11.10, 10.5 compute | `MaliValhallJmShaderState.*` | `MaliValhallJmShaderStateTest` | complete; compute dispatches run on the model |
| 11.8 framebuffer, tile size, clears, 10.5 fragment job | `MaliValhallJmFramebuffer.*`, `MaliValhallJmScratch.hpp` | `MaliValhallJmRenderStateTest` | complete; fragment-only clears run on the model |
| 11.9 tiler heap and context | `MaliValhallJmTiler.*` | `MaliValhallJmRenderStateTest`, `MaliValhallJmDrawTest` | complete; the model checks the context a malloc vertex job names but bins nothing |
| 11.7 blending | `MaliValhallJmBlend.*` | `MaliValhallJmRenderStateTest` | fixed function, opaque, shader mode; fixed-function and opaque blends drawn by the shading model; the 3D device emits no blend shaders (equations that need one are refused) |
| 11.4 attributes and varyings, 11.5 malloc vertex job, 11.6 Draw record, Depth/stencil, pixel kill | `MaliValhallJmDraw.*` | `MaliValhallJmDrawTest` | complete; malloc vertex jobs are walked and checked on the model (no vertex shaded, nothing binned) |
| 11.11 textures, planes, buffer textures, null descriptor; 9.6 samplers | `MaliValhallJmTexture.*` | `MaliValhallJmTextureTest`, `MaliValhallJmDrawTest` | complete; an RGBA8 texture is read by the model's preload program |
| 11.8 frame shaders (pre-frame 0/1, post-frame), preload Depth/stencil and Blend | `MaliValhallJmFrameShaders.*` | `MaliValhallJmDrawTest` | complete; the colour preload runs on the model (linear and U-interleaved texture into a linear target) |
| 11.5 fullscreen job | `MaliValhallJmDraw.*` | `MaliValhallJmDrawTest` | complete; walked and checked on the model (nothing rasterized) |
| 11.12, 11.13 graphics device backend | `MaliValhallJmGraphicsDevice.*`, `MaliValhallJmRegistration.cpp` | `MaliValhallJmGraphicsDeviceTest` | complete against the model: every job walked, the compiled programs run and triangles rasterized by the shading model, drawn pixels compared with a CPU reference |
| 15.7 protected mode | `MaliValhallJmGpuControl.*`, `MaliValhallJmJobManager.*`, `MaliValhallJmDevice.*`, `MaliValhallJmMmu.*` | `MaliValhallJmJobManagerTest`, `MaliValhallJmDeviceTest`, `MaliValhallJmMmuTest` | GPU side complete against the model |
| 1, 4, 7.1 devicetree table, probe order, window, lines, properties | `MaliValhallJmPlatform.*` | `MaliValhallJmDeviceTest` | complete against the fake board |
| 7.6 full reset, 14 (mmu line through the device), 15.2 runtime PM, 15.5 counter sessions, 9435 | `MaliValhallJmDevice.*` | `MaliValhallJmDeviceTest`, `MaliValhallJmDevicePumpTest` | complete against the model |
| Registration, `IGpuProbe` | `MaliValhallJmRegistration.cpp` | `MaliValhallJmDeviceTest` | complete; registry line in Driver.unit |
| Device model | `tests/FakeMaliValhallJmGpu.hpp` | used by the tests above | GPU control, MMU, job slots, a job executor (null, write value, cache flush, compute through a test program, fragment jobs without primitives: the descriptor walked and checked, clear values written to linear and U-interleaved RGBA8/RAW colour, D32 and S8; frame-shader Draw records checked and a colour preload test program that copies an RGBA8 texture into render target 0; malloc vertex and fullscreen jobs walked and checked), protected mode with its entry rules, counter samples written through the AS |
| Shading model | `tests/FakeMaliValhallJmShading.hpp` (on `tests/FakeMaliIsaValhallCore.hpp` of the MaliIsa unit) | `MaliValhallJmGraphicsDeviceTest`, `MaliValhallJmDrawTest` (its refusals) | runs the position and varying programs of malloc vertex jobs per vertex (attributes from the Attribute and Buffer descriptors, FAU words, the position FIFO and varying stores), assembles triangle lists, strips and fans (restart honoured), culls by facing, bins into the Tiler Context; the fragment job marks the tiles reached, runs compiled pre-frame shaders (Always, Early ZS always, Intersect) and the fragment program per covered pixel (perspective-correct varyings, depth from the Draw record's clamps, textures RGBA8/BGRA8 nearest and bilinear with the wrap modes and border), the depth test of the Depth/stencil descriptor, and Opaque and Fixed-Function blends into RGBA8 tile buffers, written back by the GPU model for dirty tiles |
| Board model | `tests/FakeMaliValhallJmBoard.hpp` | `MaliValhallJmDeviceTest` | devicetree node, resources whose state powers the GPU (power lost = reset), lines, firmware files |

## Decisions

- CLEAN_CACHES_COMPLETED is left out of GPU_IRQ_MASK and polled. kbase guards the clean command and its interrupt routine with one
  spinlock; without that lock a routine that read GPU_IRQ_STATUS for one clean can clear the next clean's bit with the stale value, and
  that clean then never completes (the host test with an interrupt thread and four cleaning threads hit this). Polling the raw bit, which
  only `clean_caches()` clears, has no such race. `kGpuIrqDocumentedMask` keeps the documented value.
- VA placement (9.4): executable mappings come from [32 MiB, 4 GiB - 16 MiB), each aligned to its size rounded up to a power of two
  (so it never crosses a 16 MiB boundary and the 4 GiB line is never near); every other mapping, and every heap, comes from [4 GiB, VA
  limit), 2 MiB-aligned when it is 2 MiB or more. A GPU with fewer than 33 VA bits is refused (none exists among the v9 parts).
- Buffers of 2 MiB or more whose virtual and physical addresses agree modulo 2 MiB are mapped with level-2 blocks; heaps grow by one
  2 MiB block per translation fault, zeroed and cleaned to memory before they are mapped.
- The MMU's deferred part reads MMU_IRQ_RAWSTAT without the bits of faulty address spaces (the top half has masked the line, so
  MMU_IRQ_STATUS reads 0 there); after the loop MMU_IRQ_MASK is all bits except those of faulty address spaces. A faulty AS is disabled
  (TRANSCFG unmapped) and is cleared and programmed afresh when it is next acquired.
- Lock region (9.3): the base is aligned to the whole region (2^(width + 1) bytes), as 5.3 and kbase have it, not only to 2^width as
  the formula of 9.3 reads; the two differ only when the range is below the 32 KiB minimum and bit 14 of its start is set.
- An AS_ACTIVE timeout sets `reset_needed()`; the job manager's recovery consumes it through the `IJobManagerHooks::full_reset()` hook,
  which the device (B9) implements.
- JS_CONFIG END_FLUSH is 3 (clean and invalidate) as section 10.2 gives for Linux; kbase uses 1 in some configurations.
- JS_STATE is latched by a write of 0 to JOB_IRQ_CLEAR while waiting for idle after a soft stop (10 us steps, 10 ms).
- Job types 10..12 need the tiler bit (7) of JS_FEATURES; a slot without a required bit refuses the chain (`SubmitError::SlotRefuses`).
- A chain is retried at most twice after a timeout (`kMaxChainTimeouts`), then failed. Timeouts are checked from submit, wait, poll and
  the deferred part; there is no watchdog thread.
- JOB_IRQ_MASK is enabled even when polling (the routine re-checks RAWSTAT after unmasking, which emulates the level trigger).
- Lock order for jobs: the job manager's mutex before the MMU's; the reset hook is called with the job manager's mutex held.
- TTRX_3485: each payload of the blob is copied into its own DMA buffer and mapped read, write and execute at its fixed address in a
  private context (`MaliValhallJmVm::map_fixed`; the fixed address stays reserved). Without LOGICAL_SHADER_POWER every SHADER_PWRON write
  becomes the sequence; with it, the sequence runs once on all present cores after each reset and later power-ons are plain writes.
- Core stacks under driver control (B8) are off unless `GpuConfig::manual_stack_power` (or a `jm_config` override with bit 8) asks for
  them; otherwise bits 2..8 of JM_CONFIG are left as read after reset, even when bit 8 reads set.
- Lock order: the MMU's fault mutex, then a VM's mutex, then the MMU's mutex. A VM's destructor detaches it under the fault mutex, so the
  deferred part never uses a VM that is going away.

- Probe order (7.1): power domains (by name `core0..` on the MediaTek variants, else the node's single domain), every reset released,
  the first clock as the core clock, then `bus` and `bus_ace`, then the `mali` supply. The supply is always enabled at its present
  voltage: the unit reads no OPP table (P2). A step that answers `Unsupported` is recorded as left to the firmware and the bring-up goes
  on; any other failure undoes the steps already done in reverse order. Unnamed resets can be addressed only once (the resource
  interface names resources by string), so a node with several unnamed resets has only the first released.
- Without platform resource control every step is left to the firmware; the GPU must then already be powered (else soft reset times
  out and start() fails cleanly).
- Lines: `interrupt-names` job/mmu/gpu, else three unnamed lines in binding order (job, mmu, gpu as in the Linux binding); a node
  without lines, or a line that cannot be attached, is polled from wait()/poll().
- The register window must be at least 16 KiB, and 128 KiB on G78AE (refused otherwise, `StartError::WindowTooSmall`).
- Full reset (7.6): GPU control soft reset and configuration, MMU reset (interrupts cleared and unmasked, AS programmed afresh), then the
  power-on (so that the TTRX_3485 sequence, which runs in its own GPU context, finds the MMU ready), the cycle counter restarted when it
  had users, the counter session re-programmed, then JOB_IRQ clear and mask. A reset requested while runtime-suspended answers true: the
  resume does the reset. A failed reset marks the device lost; every queued chain fails and submit answers `DeviceLost`.
- Runtime PM (15.2): autosuspend after 50 ms without submissions, checked from poll() and the housekeeping thread (10 ms) with a
  try-lock; refused while chains are queued or on the hardware and while a counter session is active. Suspend masks JOB, MMU and GPU
  interrupts to 0 and powers shader, tiler and L2 off; a submission resumes (full reset). Lines that fire while suspended are not
  claimed.
- System suspend: runtime suspend, then on the MediaTek variants clocks and the supply off (supply back first at resume). A refused
  runtime suspend fails the system suspend with "running: busy, not suspended".
- Counters (15.5): one session at a time, in its own GPU context (its AS is held for the session), buffer
  (L2 slices + core ID range + 2) x 64 x 4 bytes, all enable masks all ones, PRFCNT_CONFIG = (AS << 4) | (set << 8) | MANUAL; a dump is
  PERFCNT_SAMPLE, its interrupt (polled when the gpu line is not attached), a clean when coherency is not ACE, 1 s in all; a full reset
  during the dump answers `Interrupted`.
- HW_ISSUE_9435: when every queued and running chain is compute-only (context types 1..4) from one GPU context, the job timeout is 4x
  (2 s) instead of the soft-stop timer kbase disables; with chains from two contexts it is the plain 500 ms.
- Protected mode (15.7): a chain with `ChainSubmission::protected_mode` waits until every slot is empty, then the device turns counters
  off, powers the GPU off (L2 included), drops ACE to ACE-Lite, writes SET_PROTECTED_MODE and polls GPU_STATUS bit 7 (10 us steps,
  1 ms), then powers on. Protected chains get DISABLE_DESCRIPTOR_WR_BK. Normal chains then wait; when no protected chain is left the exit
  is L2 off and the full reset (which restores ACE and the counter session). Chains of one mode run before the other mode is entered only
  while no chain of the other mode is the oldest one queued on some slot, so neither mode starves. A refused entry (`Unsupported`)
  fails every queued protected chain; a failed exit marks the device lost.
- GPU2017_1336 with ACE coherency: protected mode is refused (`ProtectedResult::Unsupported`), as kbase does.
- Fault addresses in protected mode are reported (and heaps grown) only when GPU_STATUS bit 8 (PROTECTED_DEBUG_MODE) is set.
- Render targets: blendable formats use the internal and writeback formats of the table; every other colour format is written RAW with
  internal RAWn (next power of two of the pixel bits) and writeback RAWn (the exact bits).
- Shader state: every writer fills a scratch copy and commits it only when all fields are accepted, so a refusal leaves memory as it was.
  The compute payload's task increment is 1 on axis Z; merging is allowed unless the shader uses barriers or shared memory. TLS address
  mode is Packed. The resource table tables follow Mesa's Gallium numbering (UBO 0, attribute 1, attribute buffer 2, sampler 3, texture 4,
  image 5, SSBO 6).
- Framebuffer (11.8): the tile buffer counts 4 bytes per pixel for a blendable non-float format and the next power of two of the pixel
  bytes otherwise; each target's internal buffer offset is the sum of the earlier targets' bytes per pixel x samples x tile pixels. The tile
  size takes half of each tile buffer as the document says, the budgets of `ModelInfo`. A target with nothing bound is an RGBA8 target
  with Write Enable off. The Z internal format is D24 without depth. Pre-frame mode Intersect becomes Always when some target or ZS is
  cleared (a clean tile is written then and the intersect test would skip it). The 16x tie-break rule is -180 out / 0 in, every other count
  -180 in / 0 out. Multisampled writeback is Layered; a single-sampled target of a multisampled pass is resolved (Average); depth may not
  be resolved. Clean Tile Write Enable is set exactly when that target is cleared. Disabled frame shader modes need no Draw records.
- Render-target swizzle: memory slot i takes the channel the Formats companion's component order names at position i (memory order), X
  as 1; luminance-alpha (L8A8) writes R and A, alpha-only writes A, luminance R.
- Clear colours: `pack_clear_raw` replicates a RAW pixel (1, 2, 3, 4, 6, 8, 12 or 16 bytes) across the 128 bits; `pack_clear_unorm` packs
  UNORM16 channels into the internal format's tile-buffer layout ({integer, fraction} bits per channel), without dithering rounded to the
  integer bits (half to even), with dithering the fraction bits kept; alpha reads one without alpha bits. Float and integer clears are the caller's raw pixel.
- Tiler (11.9): the heap descriptor covers the whole buffer (bottom = base, top = base + size, 4 KiB granularity, 2 MiB dynamic chunks,
  128 MiB by default); the context's polygon list may be 0 (the GPU uses the heap); weights and hardware state are zero. The hierarchy
  mask follows 11.9 including the table for fewer than eight levels and dropping the finest level while the bins do not fit below the heap.
- Blend (11.7): an equation maps to A + B x C when the two factors are equal (A 0, B src +/- dst, C the factor), one is zero (A 0 or the
  negated other side), or they are a factor and its inverse (A dst, B src - dst); MIN, MAX, dual source, saturate in colour and factors
  that need two products answer `StateError::Unsupported` (a blend shader is needed). Float targets accept only zero, one, source alpha
  and its inverse, and the two inverse-colour special cases. A constant is used only when every channel it reaches holds the same value;
  the field is the constant in the target's channel bits, left-aligned. A replace of all four channels is Opaque mode.
- Attributes (11.4): always 1D with Offset Enable set; per-instance with divisor 1 or a power of two uses the POT form (shift = ctz), other
  divisors the NPOT form with the magic multiplier of 11.4 (r, d and e computed as the document gives them, checked by hand for 3, 5,
  7 and 2^32 - 1 in the test); divisor 0 (every instance reads element 0) is written as the POT form with stride 0. Attribute buffers are in table 2.
  Varyings are VertexPacket attributes of table 61 at 1024 + slot; the packet stride is the attribute stride + 16 (11.5).
- Depth/stencil (11.6): depth cull follows the depth test; with the stencil test off the masks are zero and the functions Always; depth
  and stencil come from the shader when it writes them. `depth_stencil_writes` counts a stencil op as a write only with a non-zero mask.
- Pixel kill and ZS update (11.6): the document's rules, plus Mesa's forward-pixel-kill rule (a fragment may kill earlier ones only when
  it is opaque, does not read the tile buffer, has no side effects, does not discard or modify coverage, and depth is not written late).
- Malloc vertex job: the position environment uses IDVS variant [1] for triangles and lines and [0] for points, the varying environment
  [2]; rotating primitives are off for lines and with flat shading; a shader-written point size selects the FP16 point-size array, else
  the primitive size word holds the fixed size (1.0 by default).
- Textures (11.11): planes are written layer-outer, level-inner (and all samples of a level through the slice stride); slice stride is
  set only for 3D or multisampled images; cube views take a multiple of six layers and array size / 6; multi-plane YUV doubles the array
  size; Depth for 3D, else Sample Count; texel interleave unless linear (always for block-compressed); the minimum LOD is relative to the
  first level and the maximum is (levels - 1) x 256. AFBC planes: prefetch 1, header slice size = the level's header bytes, header slice
  stride the surface stride only for 3D. ASTC: decode wide unless sRGB, HDR for the FLOAT families. Storage images: identity swizzle,
  one level. Everything is computed and checked before a byte is written, so a refusal leaves memory unchanged.
- YUV textures: the caller gives each plane's base, row stride and size (rows 16-byte aligned, 1 for the packed 10-bit R10_G10B10
  formats); the two chroma planes of a three-plane format go into one chroma 2-plane descriptor and must share the stride and size. The
  two `_PACKED` formats (AFBC only), AFBC YUV and mipmapped YUV answer `Unsupported` or `BadArguments`.
- Buffer textures: a 1D texture over one Buffer descriptor (Structure type, stride the block bytes, the format word as conversion), at
  most 65536 elements (the Width field).
- Samplers: compare functions are mirrored (the GPU compares the other way round); without compare the function is Never; round to
  nearest even off only when both filters are nearest; anisotropy above 1 selects the anisotropic LOD algorithm and performance
  trilinear; LODs and the bias are saturated to their fields; integer array indices are clamped.
- Frame shaders (11.8): 384 bytes of three Draw records (pre-frame 0, pre-frame 1, post-frame; a missing one zero, its mode Never).
  Each record forces early kill and update unless it writes depth/stencil (then late), may be killed, may kill only as the colour
  preload, takes every sample (mask 0xFFFF) and maximum Z 1.0, and keeps Clean Fragment Write unless asked. A ZS preload must write
  depth/stencil. The preload Depth/stencil descriptor is Always with shader-sourced depth and stencil replace (depth cull off); the preload
  blend is opaque.
- Fullscreen job (11.5, type 12): the caller gives the draw mode and vertex count (default a triangle strip of 4) and the vertex array
  contents; the array is the full 2048 bytes (64 vertices of 32 bytes, positions first, texture coordinates from byte 1024), the scissor
  array is disabled, and the Draw record must have the vertex packet flag clear (the model faults it otherwise, DATA_INVALID).
- Graphics device (D11): one arena of 8 MiB per device holds the jobs (1 MiB of malloc vertex jobs, 4 KiB for the fragment chain) and
  every descriptor of the pass that is being submitted; the next pass reuses it, so submit() runs each pass to completion (vertex chain
  on slot 1, waited for, then the fragment chain on slot 0, waited for) before it records the next one. A pass that does not fit fails
  `TooLarge`; passes are not split. Shader code lives in a 1 MiB executable buffer (128-byte aligned programs, reclaimed when no module
  and no pipeline is left); a pipeline copies the compiled programs it uses, so modules may be destroyed while it lives. A fragment
  program is compiled again for a pipeline with more than one target (ShaderOptions::color_targets).
- Graphics device viewport: the tiler takes positions in framebuffer coordinates. Every vertex program gets, before its END, the
  transform x' = x/w * sx + ox, y' = y/w * sy + oy, z' = z/w * sz + oz, w' = 1/w with (sx, sy, sz) = (w/2, h/2, max - min) and (ox, oy, oz) =
  (x + w/2, y + h/2, min) of the bound viewport (the whole target when none is set) in CONST[30] and CONST[31]; push constants are
  CONST[0..29] (480 bytes). Depth clamps (Draw record minimum/maximum Z) are the viewport's depth range. Float arithmetic on the
  interface's values goes through `emulation::softfloat`.
- Graphics device state: depth test LessEqual (no kFeatureBlendState), source-over blending as the fixed-function equation, no stencil,
  multisampling, depth bias, wide or smooth lines, point sprites, geometry or tessellation stages, stores or queries (refused, not
  ignored); vertex attributes Float1 to Float4 only (the back end loads attributes as f32); a pass that does not clear its colour loads
  it with a TGSI pre-frame program (TEX of each target at the fragment position with an unnormalized nearest sampler, mode Intersect)
  compiled when first needed; a depth target that is not cleared uses Z Preload Enable. Texture units bind B8G8R8A8/R8G8B8A8 images
  with nearest or linear filtering (no mip filter, compare, anisotropy, custom border or reductions: refused). present() answers false
  (`Unsupported`): Valhall has no display engine.
- The job manager's `shutdown()` at stop: interrupts masked, NOP and HARD_STOP of busy slots, chains failed as terminated, the manager
  then lost (no further submission).

## Never run on hardware

No board with a G57, G68, G77 or G78 is available, and no QEMU machine models a Mali GPU. Everything is validated against the hardware
document through `tests/FakeMaliValhallJmGpu.hpp`, which was written from the document by the same agent as the driver. The AArch64
kernel reaches the unit through the devicetree (`arm,mali-valhall-jm` and the three MediaTek compatibles) through the `register:` line
of Driver.unit; that path has run only in the host test's registry.

## Open gaps

| Gap | Cause |
|-----|-------|
| Errata of a revision the kbase table does not list | Decided: the set of the highest listed version below it (kbase's development-build rule, section 16); kbase's customer builds would refuse the part |
| MT8192/MT8188 (product_major 3) errata | Not in kbase's table; the unit gives it the G57 sets by version (Linux lists it as G57) |
| Software-model parts (THREAD_FEATURES[31:30] = 3) | kbase skips the GPU_ID erratum lookup; the unit then reports only the errata common to every revision of the product |
| Tile buffer of G77 and G78 | Mesa's model table gives 16 KiB colour / 8 KiB depth for G57 and G68 only; the unit assumes the same for G77/G78 |
| Timeout of a host cache clean | The document gives none (only the 1 s counter-dump timeout); the unit waits 100 ms and reports a timeout as an error that asks for a reset |
| AArch64 MEMATTR | Derived from the host MAIR of MaliValhallCsf.md 9.1 (the io-pgtable MAIR), the rule of 9.2; kbase's fixed bytes are not used |
| THREAD_FEATURES layout on silicon | Section 19 of the document: kbase's JM layout is used, not checked on hardware |
| L2_MMU_CONFIG limit fields | Cleared to 0 as kbase does; the meaning of 0 on v9 is unverified (document 5.1) |
| Width of a "zero" write-value job | The document gives none; the unit assumes 64 bits and requires natural alignment for every width |
| Workaround blob mapping flags | The kbase memory flags of a blob descriptor are not described; payloads are mapped read/write/execute |
| Arm's real `valhall-1691526.wa` | Not public; the parser is tested only on blobs built in the test from the format of section 8 |
| Core-stack power timeouts | Not in the document; the shader cores' timeouts (20 ms on, 2 ms off) are used |
| Frequency scaling (P2) | `IPlatformBus` reaches the `operating-points-v2` table only by phandle and offers no way to walk its `opp-*` child nodes, so the unit cannot read frequencies and voltages; needs an OPP accessor in the platform bus (integration request below). The GPU runs at the firmware's clock |
| Several unnamed resets | Resources are named by string; only the first unnamed reset is released (decision above) |
| Protected memory (P3) | The GPU side of 15.7 is done; allocating protected (secure) memory needs a TEE or secure-heap interface below the driver, which does not exist, and no platform protected-mode callback is called (the document names none for these SoCs). A protected chain runs on ordinary memory |
| Protected-mode acknowledgement time | The document gives none; the unit polls 1 ms |
| AFBC body size | The document leaves it open; Mesa's rule is used (each superblock its uncompressed size, 128-aligned with tiled headers). Mesa's extra 64-byte CRC header is not in the document and not used |
| Linear YUV layouts | Row alignment of linear multi-plane YUV is not given in 9.6; `layout::compute` refuses them, and the texture takes each plane's base, stride and size from the caller (Mesa's 16-byte rule is checked) |
| Texture details from Mesa | The document leaves open the clump table (special formats, YUV clumps), the plane order, when the slice stride is set, the AFBC header slice size/stride and prefetch, cube array size / 6 and the YUV x2, Depth against Sample Count, and ASTC decode wide; taken from Mesa's Valhall texture code (facts only, written afresh), never checked on silicon |
| AFBC textures that are multisampled, YUV, depth/stencil or three-plane | Mesa does not use them on v9 and the document gives no layout; refused (`Unsupported`) |
| Frame-shader record values | The flags of the pre/post-frame Draw records, the preload Depth/stencil values and the mode fix-up (Intersect for a colour preload, Early ZS Always for depth) are Mesa's (panvk), not in the document |
| Forward pixel kill rule | 11.6 names the flags but not when a fragment may kill earlier ones; Mesa's rule is used |
| Attribute divisor 0 | Not in 11.4; written as the POT form with stride 0 (every instance reads element 0) |
| Drawing on silicon | No Mali board: the drawn pixels are checked only on the shading model, which was written from the document by the same agent as the driver and runs the programs through the MaliIsa unit's instruction model (also not checked on silicon) |
| What the shading model does not draw | Lines, points, adjacency, polygons and quads are counted, not rasterized (the 3D device's line and point draws are checked at the descriptor level only); flat varyings are interpolated like the others; the stencil test, multisampling, blend shaders, AFBC and RAW tile buffers are counted as unmodelled; triangles behind the eye are dropped, not clipped; the fullscreen job is walked, not rasterized. The model's own assumptions (program extent: up to the first .end; instance ID from 0 with Instance offset added to instanced elements; NPOT divisor arithmetic; counter-clockwise as seen on screen with +y down for "Front face CCW"; centres on edges by the top-left rule instead of the Tie-Break Rule; UNORM8 rounding half up) are listed in the header |
| Viewport transform in the vertex program | The document does not say in which space the tiler takes positions. Mesa's Bifrost/Valhall compiler lowers the viewport transform into the vertex shader (framebuffer x, y, depth-range z, 1/w); the unit does the same (decision above). Checked on the shading model (whole-target and offset viewports, depth range), which takes positions in that space by the same reading; unverified on silicon |
| Varyings beyond GENERIC[15] in the 3D device | The back end reads varyings at 256 bytes and above through Attribute descriptors in resource table 61, which the unit's resource tables cannot reach (60 entries); fragment programs that read COLOR, FOG or GENERIC[16..31] are refused (`Unsupported`), and the device offers 16 varyings |
| Vertex formats other than 32-bit float | The back end loads attributes as f32 with no conversion; kFeatureVertexFormats is not offered |
| 3D device on AArch64 | `graphics::IGraphicsDevice` has float members the AArch64 kernel (`-mgeneral-regs-only`) cannot compile; the device file is empty there and the instance offers no `graphics_device()` (integration request R2) |
| Resource word count | The document gives the count in the low bits of the table pointer; with 64-byte alignment and padding to 4 the unit limits a table to 60 entries |
| TLS base pointer encoding | 11.10 says "stored >> 8", the Descriptors companion has a plain 48-bit address; the companion is followed (base 4 KiB aligned either way) |
| WLS instances | The document gives no rule; Mesa's (min of the dispatch and of the per-core task capacity, powers of two) is used |
| Tile-buffer bytes per pixel, internal offsets, intersect fix, clean-tile write, tie-break and MSAA writeback modes | 11.8 leaves these open; taken from Mesa's Valhall framebuffer code (facts only, written afresh) and never checked on silicon |
| Clear packing of the tile-buffer layouts | The document does not give the bit layout of the internal formats; the {integer, fraction} layout is Mesa's |
| Blend restrictions on float targets, one constant per equation, constant scaling | Not in the document; Mesa's rules are used |
| Blend conversion word | The unit uses the target's plain pixel format word (`formats::blend_conversion_word`); Mesa uses dithered "AU/PU" variants for some formats, which the Formats companion does not list |
| Size of the ZS/CRC extension | The main document says 32 bytes, the Descriptors companion lays out 64; the companion is followed (the model walks 64) |
| Tile-enable map alignment and layout | Not in the document; the fragment job takes the address and row stride as given (1..255 bytes) |
| Fragment work on silicon | The model clears and runs a colour preload: no primitives, no AFBC writeback, no MSAA resolve |
| Compute with compiled code | The compute job is tested only with the model's test program: the MaliIsa Valhall back end compiles no compute programs (TGSI has none), and the 3D device offers no compute (kFeatureCompute off), so no compiled compute code exists to run |
| Fullscreen job vertices | The document gives no draw mode, vertex count or vertex contents for the fullscreen rectangle; the caller supplies them (decision above). The model checks the job but rasterizes nothing |
| Tiler job (type 7, 11.5) | Not written: the document says no v9 path emits it (the malloc vertex job covers every draw); its layout is generated only |
| Section 17 (Linux panfrost ioctls) | Not applicable: this OS reaches the GPU through the interfaces of the contract's section 4, not a DRM uAPI; the GET_PARAM values are all read (`RawFeatures`) |
| CLEAN_CACHES through the interrupt (18.3) | Polled instead (see "Decisions"); the interrupt bit is never unmasked |

## Integration requests

### R1: an OPP-table accessor on the platform bus, for frequency scaling (P2)
- File: src/Hardware/Driver/PlatformDevice.hpp (`IPlatformBus`), with its implementations in `FdtPlatformBus.cpp` and `AcpiPlatformBus.cpp`
  and the test double `tests/FakePlatformBus.hpp`
- Change: a call that, for a node's `operating-points-v2` phandle, lists the table's `opp-*` child nodes with their `opp-hz` (64-bit) and
  `opp-microvolt` (one or three cells) values, for example `bool operating_points(const PlatformDevice&, ArrayView<OperatingPoint> out,
  uint32_t* count) const` with `struct OperatingPoint { uint64_t hz; uint32_t microvolt; }`; a node without a table answers count 0.
- Why: section 15.1 (on-demand governor through `IResourceControl::set_operating_point`) needs the frequencies and voltages; the bus
  reaches the table only by phandle and cannot walk its children.
- Without it: the GPU runs at the clock and voltage the firmware left; the `mali` supply is enabled at its present voltage (7.1 step 3
  without OPPs, tested in `MaliValhallJmDeviceTest`). Nothing else depends on it.

### R2: a float-free 3D device interface on AArch64
- File: src/Graphics/Graphics3D/IGraphicsDevice.hpp (and the AArch64 kernel's compiler flags, or a fixed-point view of the interface)
- Change: let the AArch64 kernel compile `graphics::IGraphicsDevice` (its `float` members of Viewport, SamplerDesc, RenderPassBegin,
  DepthBias, PointState and the software-device function types), for example by building the 3D stack with floating-point registers
  enabled in that part of the kernel, or by an integer/bit-pattern form of those members.
- Why: the unit's device (D11) is written against the interface and works on the host; the kernel image it is built for cannot include
  the interface.
- Without it: on AArch64 the unit drives the GPU (probe, jobs, compute, the state writers) but offers no `graphics_device()`.

## How to check

```
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm --clean
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm --test MaliValhallJmMmuTest
```

Tests: `MaliValhallJmPackTest`, `MaliValhallJmModelTest`, `MaliValhallJmGpuControlTest`, `MaliValhallJmMmuTest`,
`MaliValhallJmJobManagerTest`, `MaliValhallJmJobPumpTest` (the same test without threads, `-DMALI_JM_NO_THREADS`),
`MaliValhallJmDummyJobTest`, `MaliValhallJmDeviceTest` and `MaliValhallJmDevicePumpTest` (the device test without threads),
`MaliValhallJmFormatsTest` (formats and counters), `MaliValhallJmImageLayoutTest`, `MaliValhallJmShaderStateTest` and
`MaliValhallJmRenderStateTest` (tiler, framebuffer, fragment job, blend, clears on the model), `MaliValhallJmTextureTest` (textures,
planes, YUV, buffer textures, samplers), `MaliValhallJmDrawTest` (attributes, varyings, depth/stencil, pixel kill, Draw record,
malloc vertex jobs, fullscreen jobs and frame shaders, on the model; the shading model's refusals) and `MaliValhallJmGraphicsDeviceTest` (the
3D device on the model, drawn pixels through the shading model).

On real hardware look first at the instance's status text: `running: Mali-G57, <n> cores, interrupts` (or `polled`, `some lines polled`,
`TTRX_3485 workaround`, `clocks and power left to the firmware`) on success; otherwise the start error (`no power: <step>: <status>`,
`reset timed out`, `not a Valhall JM GPU`, `power on failed`, `no workaround blob: valhall-1691526.wa`) names the step that failed. The probe's name is `Arm Mali-G57 r0p1` and
so on, from GPU_ID; compare it and the core count with section 1 and with "Needs a hardware test" item 1 of the document.

Review pass (after rework pass 2): `lock_region()` aligned the base only to half the region when a range smaller than 32 KiB started
with bit 14 set (now aligned to the region, test cases added); a failed `push_back` while loading the TTRX_3485 blob freed the payload's
buffer while it was still mapped (now unmapped first). The generated headers were regenerated from the companions and are unchanged;
about 90 register offsets, fields, constants, timeouts and sequence steps were compared with sections 5, 7, 8, 9, 10 and 11.4 and the
Descriptors companion. `scripts/driver-unit-check.sh ... --clean`: compile aarch64 ok (21 sources, 0 warnings), all sixteen tests passed.

Review pass (after pass 6): the GPU-fault and MMU-fault records (seqlocks read by `last_fault()`) now store their fields with release
and load them with acquire, so neither side can see a half-written record on AArch64 (relaxed accesses allowed the reorder); a GCC
false-positive `-Wmaybe-uninitialized` in `MaliValhallJmBlend.cpp` was removed. `scripts/driver-unit-check.sh ... --clean`: compile
aarch64 ok (20 sources, 0 warnings), all fifteen tests passed. A manual `-fsanitize=thread` build of `MaliValhallJmGpuControlTest`,
`MaliValhallJmMmuTest`, `MaliValhallJmJobManagerTest` and `MaliValhallJmDeviceTest` (the threaded tests) passed with no reports and no
build warnings.

Result of rework pass 2 (D11's drawn pixels): `scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm`: compile
aarch64 ok (21 sources, 0 warnings); all sixteen tests passed under the check's sanitizers. The driver needed no change: the programs it
compiles, the viewport transform, the attribute, varying, blend, depth and texture descriptors and the colour preload produced the
reference pixels on the first run of the shading model. `FakeMaliValhallJmGpu.hpp`'s fragment job now keeps tile buffers (colour RGBA8,
D32 depth with Z Preload Enable read in) that the shading model draws into and that are written back for dirty tiles.

Result of rework pass 1 (D12 and D11): `scripts/driver-unit-check.sh ... --clean`: compile aarch64 ok (21 sources, 0 warnings); all
sixteen tests passed under the check's sanitizers, `MaliValhallJmGraphicsDeviceTest` among them. Every `@unit` test line now also takes
`@needs` (the MaliIsa unit) with the TGSI parser and soft-float, which the 3D device links against on the host.

Result of pass 6: compile aarch64 ok (20 sources, 0 warnings); all fifteen tests passed under the check's sanitizers.

Result of pass 5: compile aarch64 ok (17 sources, 0 warnings); all thirteen tests passed under the check's sanitizers.

Result of pass 4: compile aarch64 ok (14 sources, 0 warnings); all twelve tests passed under the check's sanitizers.
A manual ThreadSanitizer build of `MaliValhallJmDeviceTest` and `MaliValhallJmJobManagerTest` reported no races.

Earlier result (pass 2): compile aarch64 ok (7 sources, 0 warnings); all seven tests passed under the check's sanitizers. A manual
ThreadSanitizer build (build/hosttmp/MaliValhallJm/tsan) of `MaliValhallJmJobManagerTest`, `MaliValhallJmMmuTest` and
`MaliValhallJmGpuControlTest` reported no races.
