# Arm Mali Midgard (T600 to T880): state of the driver unit

The unit `src/Hardware/GraphicsProcessingUnit/Arm/MaliMidgard` (manifest `Driver.unit`, name `MaliMidgard`, namespace
`hardware::mali_midgard`) is written from [docs/Hardware/Arm/MaliMidgard.md](../../Arm/MaliMidgard.md) and its companion files
(Registers, Descriptors, Formats, Counters, Errata). It is built into the AArch64 image only (`arch: aarch64`: every Midgard part is in an
Arm SoC) and needs the Mali shader instruction set unit (`src/Hardware/GraphicsProcessingUnit/Arm/MaliIsa`). Implementation pass 6, the
last, is finished: every item of the checklist below is done, and what could not be done is listed under Open gaps and Integration
requests with its cause (above all: the 3D device exists in host builds only until `IGraphicsDevice.hpp` can be compiled for AArch64). Everything is checked against register
and memory models written from the document (`tests/FakeMaliMidgard*.hpp`), written by the same agent as the driver. **Nothing in it has
run on a Mali GPU, and no QEMU machine models one.**

## Checklist

In bring-up order. `[x]` done and tested, `[ ]` remaining, `[gap]` an open gap with its cause (section "Open gaps").

### Generated tables (companion files)

- [x] T1 `generate_registers.py`: register offsets, per-slot and per-AS blocks, command values, interrupt bits and field constants from
  MaliMidgard.Registers.md (`MaliMidgardRegisters.hpp`)
- [x] T2 the exception-code table (code, name, class) from MaliMidgard.Registers.md (`MaliMidgardTables.cpp`)
- [x] T3 the product table of section 1.1, the kbase revision table and the issues per revision from MaliMidgard.Errata.md, the mainline
  revision sets from MaliMidgard.Registers.md, the feature flags of both companions (`MaliMidgardTables.*`, `MaliMidgardIssues.hpp`)
- [x] T4 every descriptor field (word, bit, width) and every enum of MaliMidgard.Descriptors.md, v4 and v5 (`MaliMidgardDescriptors.hpp`)
- [x] T5 the format words, uses and blendable formats of MaliMidgard.Formats.md (`MaliMidgardFormatTables.cpp`, 292 formats, 43 blendable;
  `MaliMidgardFormats.*`: lookup, use rules with TEXTURE_FEATURES_0 and the v4/v5 limits, RAW internal and write-back formats, swizzles)
- [x] T6 the counter names and positions of MaliMidgard.Counters.md (`MaliMidgardCounterTables.cpp`, 1277 counters of the eight models)

### Identification (sections 1, 5.1, 16)

- [x] I1 GPU_ID decoding (product, major, minor, status), the 0x6956 legacy id, the 0xF000 rule, architecture v4/v5, refusal of unknown ids
- [x] I2 errata selection: exact match against Arm's revision table first, the mainline rule (exact, then the last status-cleared match)
  for unknown revisions, the common set (9435)
- [x] I3 per-product properties: tile buffer sizes, hierarchical or flat tiling, MSAA limit (T760 before r1p0: 8), feature flags
- [x] I4 feature register decoding (5.1): L2, TILER, MEM, MMU, THREAD_* with the kbase defaults, TEXTURE_FEATURES_0..2, JSn_FEATURES, core
  count and core-id range, core groups, threads per core per shader register count

### Bring-up (sections 4, 6, 7)

- [x] B1 platform resources in the panfrost order (power domain, resets, core clock, "bus", "bus_ace", "mali" supply), rollback on failure,
  `Unsupported` taken as "left as the firmware set it"; runtime suspend switches the power domain only (`MaliMidgardPlatform.*`)
- [x] B2 soft reset: GPU_IRQ_MASK = 0, CLEAR = RESET_COMPLETED, SOFT_RESET, poll bit 8 (10 us, 10 ms), HARD_RESET fallback (100 us, 10 ms),
  clear all, mask 0x00030081
- [x] B3 feature registers read in the documented order; COHERENCY_FEATURES not read (taken as ACE-Lite)
- [x] B4 DMA mask from MMU_FEATURES[15:8], coherency mode from `dma-coherent`
- [x] B5 core mask: all cores with one core group, the first group's cores otherwise; the L2 slices to power
- [x] B6 quirk registers in order: SHADER_CONFIG (only if non-zero), TILER_CONFIG read-modify-write (always), JM_CONFIG (T860/T880 r2p0+),
  Meson GXM PWR_KEY then PWR_OVERRIDE1
- [x] B7 power-up L2, shader cores, tiler with their polls; a timeout fails the bring-up
- [x] B8 MMU interrupts cleared and unmasked, job interrupts cleared and unmasked
- [x] B9 the interrupt-wiring check of section 7 (RAWSTAT set but no interrupt) when the gpu line is attached
  (`MaliMidgardControl::check_interrupt_wiring`, through an `IGpuInterruptWitness` the device's fast routine provides)

### Power and clocks (section 15)

- [x] P1 power-down: shader, tiler, L2 with PWRTRANS polls (1 us, 2 ms; L2 without delay); full PRESENT bitmaps
- [x] P2 v4: wait for PWRTRANS to clear before powering up again (no PWRON_DURING_PWROFF_TRANS)
- [x] P3 cycle counter use count (CYCLE_COUNT_START/STOP), HI-LO-HI reads of CYCLE_COUNT and TIMESTAMP
- [x] P4 runtime suspend 50 ms after the last job, refused while chains are queued; masks in the order JOB, MMU, GPU, then power down and only the power domain off; never during a counter session
  (`MaliMidgardDevice`; the fast routines count themselves in and out so the GPU loses power only once none is inside)
- [x] P5 resume on the next submission: power domain, then the full reset sequence; every AS binding forgotten, counters marked
  interrupted; a domain that does not come back refuses the submission and stays suspended, a GPU that does not come back is lost;
  system suspend (refused while chains still run after 500 ms) turns every platform resource off, resume turns them on again
- [x] P6 frequency scaling: busy time from job accounting every 50 ms, on-demand policy (45 % up, 40 % down) through the operating points
  (`MaliMidgardDvfs.*`: the legacy `operating-points` table of the node, sorted and checked; the highest point at start; see the gaps for
  how far a step goes and for operating-points-v2)

### Memory management (section 9)

- [x] M1 the Mali LPAE format on PageTableBuilder: four levels, 4 KiB pages at level 3 (bits [1:0] = 01), `PA | 0x2C5`, execute-never
  bits 54:53, table entries `PA | 0x3`, entries cleaned to memory on non-coherent integrations (the format also reads 2 MiB level-2
  blocks; the address space maps 4 KiB pages only)
- [x] M2 the AS command pattern: wait AS_ACTIVE (10 us, 100 ms), lock region (width rule, 32 KiB minimum), command, wait; a timeout reports a
  hung GPU
- [x] M3 enable an AS (FLUSH_MEM over everything, TRANSTAB with READ_INNER and ADRMODE and SHARE_OUTER when coherent, MEMATTR 0x888D88,
  UPDATE; no TRANSCFG), disable an AS (FLUSH_MEM, TRANSTAB = 0, MEMATTR = 0, UPDATE)
- [x] M4 FLUSH_PT over the changed range after map and unmap (through `IAddressSpaceFlush`; a failed flush is reported as
  `kFlushFailed`, and unmap still completes so the pages can be freed)
- [x] M5 GPU address space: VA range 32 MiB to 4 GiB, the executable placement rules (16 MiB alignment, no 4 GiB boundary at start or end,
  not crossing one), non-executable buffers with execute-never
- [x] M6 AS allocation: reuse with LRU, lowest free, eviction of an idle context, "busy" when every AS is held, faulty AS re-enabled with its
  interrupt bits cleared; the device's `IAddressSpaceFlush` (FLUSH_PT on the bound AS under the MMU lock, skipped while powered off)
- [x] M7 growable heap buffers: 2 MiB chunks backed on a translation fault, repeat faults treated as handled, FLUSH_PT over the chunk
- [x] M8 MMU interrupt: top half, bottom half (lowest AS first, FAULTSTATUS and FAULTADDRESS, CLEAR, growth or fatal fault), faulty set
  and MMU_IRQ_MASK = NOT faulty
- [x] M9 kbase MMU errata: 9630 (UNLOCK twice after lock-and-flush on T600 r0p0_15dev0), 6367 (FLUSH and the 1000-cycle drain on T600),
  8245 (soft reset before switching to unmapped), 8316 (4-page granularity and the 5 ms UNLOCK)

### Job manager (sections 10, 14.2, 15.5)

- [x] J1 job header, write-value, cache-flush and fragment payload encoders from the generated descriptor fields (`MaliMidgardPack.hpp`,
  `MaliMidgardJobs.*`; the header rules of 10.3 checked, read-back of the status words)
- [x] J2 chain submission: COMMAND_NEXT free, HEAD/AFFINITY/CONFIG_NEXT, START; START_MMU (10649), JOB_CHAIN_FLAG alternating (v5), one
  chain per slot on v4, two on v5
- [x] J3 job interrupt top and bottom half: FAILED with NOP of the queued chain, DONE, CLEAR and JS_STATE sampling, the second finished
  chain, restart of the cancelled chain, re-enable
- [x] J4 stopping: soft and hard stop, v5 flag-matched stops, killing a context's chains; TMIX_8438 and 10673 status corrections
- [x] J5 completion fences, the 500 ms watchdog, the full reset path of 15.5 (stop, drain poll 10 ms, collect, guilty and innocent,
  reset, resubmit; `MaliMidgardJobManager::begin_reset`/`end_reset`, orchestrated by `MaliMidgardDevice` with the MMU reset and the
  GPU-fault reset of 14.4)
- [x] J6 kbase job errata: 10883 re-examination, 10817/10959 TILE_RANGE_FAULT as DONE, 10969 clamp and rerun, 6787 clean-invalidate after a
  failed chain, 8401/9510 and T76X_3542 soft reset after a hard stop, 8394/8408 stop restrictions, 8987 compute on slot 2
- [x] J10 kbase 11020/11024 render-pass replay (16): on the parts with the issue, a fragment chain whose job header shows
  DATA_INVALID_FAULT from the polygon-list reader (source id 0x03) or JOB_WRITE_FAULT is replayed by the 3D device: the part is built
  again (every status word 0, a fresh tiler context with its heap pointer and hierarchy mask), its vertex/tiler chain runs again,
  then the fragment chain; at most 15 attempts (`MaliMidgardGraphicsDevice::run_draws`, `MaliMidgardGraphicsDeviceTest` test_replay)
- [x] J7 render-pass chain building (10.3): indices, the reserved write-value index, tiler ordering, compute barriers, the fragment chain
  (`MaliMidgardChain.*`)
- [x] J8 GPU interrupt (14.4): faults (mask until reset), PRFCNT_SAMPLE_COMPLETED then CLEAN_CACHES, CLEAN_CACHES_COMPLETED
  (`MaliMidgardGpuInterrupt.*`)
- [x] J9 core groups for compute (15.1, kbase): slot 2 on two-group parts, XAFFINITY tiler-only chains, core 0 on v4, 10676 clean

### Rendering and compute state (section 11)

- [x] D1 invocation packing, job task split, compute and vertex jobs (11.2) (`MaliMidgardDraw.*`, `MaliMidgardMath.hpp`)
- [x] D2 attribute and attribute-buffer records, instancing (padded count, POT/NPOT divisors, vertex and instance ID records) (11.3)
  (`MaliMidgardAttributes.*`)
- [x] D3 varyings, position, point size and the Primitive section (11.4) (`MaliMidgardAttributes.*`, `MaliMidgardDraw.*`; the Draw
  descriptor, v4 and v5)
- [x] D4 tiler context: hierarchical and flat sizing, the disabled form, CPU initialisation of an empty polygon list, the growable
  128 MiB heap (10.6) (`MaliMidgardTiler.*`; the heap is per context, see the gaps)
- [x] D5 SFBD (v4) and MFBD (v5): parameters, tagged pointer, ZS/CRC extension, render targets, tile-size selection, tile-enable map (11.8)
  (`MaliMidgardFramebuffer.*`)
- [x] D6 local storage: TLS and WLS sizing and placement (11.9) (`MaliMidgardLocalStorage.*`)
- [x] D7 texture descriptors and surface lists, samplers (compare flip, wrap modes), ASTC and AFBC tags, TEXTURE_FEATURES_0 gating (11.5)
  (`MaliMidgardTexture.*`)
- [x] D8 renderer state (v4, v5) and v5 blend descriptors from the shader metadata of MaliIsa (11.6) (`MaliMidgardRendererState.*`: the
  shader half from `midgard_target` words, vertex/compute and fragment RSDs, depth, stencil, multisample, alpha test, depth bias, the v4
  words 14-15 and the v5 Blend array with the legacy word, blend shaders, a draw without a fragment shader)
- [x] D9 fixed-function blend translation and its limits, destination alpha on targets without alpha, blend shader need (11.7) (`MaliMidgardBlend.*`)
- [x] D10 surface layouts: linear, u-interleaved addressing and strides, CRC buffer, AFBC header and body (9.7, 11.11) (`MaliMidgardSurface.*`)
- [x] D11a a render pass in GPU memory (10.3, 10.6, 11.1 to 11.8): `MaliMidgardPass.*` lays out every descriptor of a pass of draws in a
  CPU-visible arena from the D1-D10 encoders and D8 (RSDs, vertex inputs with the vertex/instance-ID records 16/17, varying buffers and
  records in the MaliIsa record layout, the fragment special records, position and point-size buffers, viewport, uniform buffer, push
  uniforms, textures, samplers, the vertex/tiler chain with its write-value job, the polygon list, the FBD, the fragment chain); a pass
  without draws with the CPU-initialised list. `shader_backend()` is G1
- [x] D11b the `graphics::IGraphicsDevice` of the unit (`MaliMidgardGraphicsDevice.*`): one context (its own `MaliMidgardAddressSpace`):
  buffers (vertex, index) and images (B8G8R8A8/R8G8B8A8 colour, sampled and presentable, with their texture descriptor after the pixels;
  D32 depth targets) in DMA memory mapped into it; shader modules (TGSI vertex and fragment) compiled by `MaliIsaMidgardBackend` into an
  executable region mapped once (9.6 placement), a fragment program compiled again for pipelines with more than one target; pipelines
  (vertex inputs per attribute, varying link check, culling and winding, depth, fixed-function blend through `blend::translate_target`,
  one blend constant); command buffers (`CommandRecorder`) turned into D11a passes: push words resolved from `ShaderBinary::uniforms`
  (CONST components, literals, the viewport rows), CONST rows copied into a uniform buffer, textures and samplers (filters, wraps
  including border colours, LOD range and bias), the index range read from the index buffer, per-instance buffers from `first_instance`,
  viewport and scissor, clear colour and depth; a pass larger than the draw limit, the data region or the arena runs in parts (the later
  parts preload the targets; an arena that fills halves the part; a draw that fits no empty region is `TooLarge`); each part is a
  vertex/tiler chain then a fragment chain through `MaliMidgardDevice::submit`, waited for; `present()` blits to the display;
  `graphics_device()` of the instance. **Host builds only** (`MALI_MIDGARD_GRAPHICS_DEVICE`, the Adreno A3xx pattern): the AArch64 image
  cannot compile `IGraphicsDevice.hpp` (integration request); everything inside computes floats through `emulation::softfloat` so that
  nothing changes when the header can be built

### Performance counters (section 15.4, Counters companion)

- [x] C1 dump buffer size (v4, v5), block order, enable registers, PRFCNT_CONFIG, 8186 order, sampling with the cache clean, stop
  (`MaliMidgardCounters.*`; the interrupt path of J8 calls `handle_gpu_interrupt`)

### Registration and upper interfaces (DriverArchitecture.md 3.14, 4)

- [x] G1 `MaliMidgardRegistration.cpp`: the compatibles of section 1.1, the factory, start/stop/suspend/resume, status texts, `shader_backend()` (MaliIsaMidgardBackend for the product)
- [x] G2 the three interrupt lines by name, `DeferredWork`, polling when a line cannot be attached or no thread can be started
- [x] G3 `IGpuProbe` (`probe()`): name, status, no VRAM (unified memory), no temperature sensor (15.6)

### Sections with nothing to drive

- [x] N1 firmware (section 8), display (12), video and other engines (13), thermal sensor (15.6): Midgard has none; the unit offers no
  `display()` and no `video_codec()`
- [x] N2 the panfrost ioctl interface (section 17): **decision: not implemented.** It is the Linux DRM user interface of Mesa's panfrost
  driver (`DRM_IOCTL_PANFROST_SUBMIT`, `CREATE_BO`, `MMAP_BO`, `GET_PARAM`, `WAIT_BO`, `MADVISE`, perfcnt), not a hardware interface: this
  OS's programs reach the GPU through `graphics::IGraphicsDevice` (D11b), which the OpenGL, Vulkan and Direct3D layers drive, and the
  Linux compatibility layer has no DRM render node for it to sit behind. Should the Linux layer ever expose `/dev/dri/renderD*` to run
  an unmodified Mesa, the ioctls map onto parts that exist: CREATE_BO/MMAP_BO onto `MaliMidgardAddressSpace::map` of DMA memory, SUBMIT
  onto `MaliMidgardDevice::submit` with its fence, GET_PARAM onto `Identity` and `Features`, PERFCNT onto `MaliMidgardCounters`

## Parts

| Section of the document | File | Host test | State |
|---|---|---|---|
| Companion tables | `generate_registers.py`, `MaliMidgardRegisters.hpp`, `MaliMidgardDescriptors.hpp`, `MaliMidgardIssues.hpp`, `MaliMidgardTables.*`, `MaliMidgardFormatTables.cpp`, `MaliMidgardCounterTables.cpp` | `MaliMidgardIdentityTest`, `MaliMidgardFormatsTest`, `MaliMidgardCountersTest` | all five companions generated |
| 1, 5.1, 16 identification, features, errata | `MaliMidgardIdentity.*` | `MaliMidgardIdentityTest` | complete against the companion tables |
| 4, 7 step 1, 15.3 platform resources | `MaliMidgardPlatform.*` | `MaliMidgardPlatformTest` | complete against `tests/FakeResourceControl.hpp` |
| 6, 7, 15.2, 15.4 reset, wiring check, features, quirks, power, cycle counter | `MaliMidgardControl.*` | `MaliMidgardControlTest` | complete against `tests/FakeMaliMidgardGpu.hpp` |
| 9.1 to 9.6 page tables, AS commands, address placement, heap buffers, 8316 granule | `MaliMidgardMmu.*` | `MaliMidgardMmuTest`, `MaliMidgardMmuManagerTest` | complete against the model |
| 9.1, 9.4, 9.5, 14.3, 16 AS allocation, flush, MMU interrupt, MMU errata | `MaliMidgardMmuManager.*` | `MaliMidgardMmuManagerTest` (with four threads) | complete against the model |
| 10.3 job descriptors without shader state | `MaliMidgardPack.hpp`, `MaliMidgardJobs.*` | `MaliMidgardJobsTest` | complete |
| 10.1, 10.2, 10.4, 14.2, 15.1, 15.5, 16 chain submission, job interrupt, stops, watchdog, reset steps, job errata, core groups | `MaliMidgardJobManager.*` | `MaliMidgardJobManagerTest` (with threads) | complete against the model |
| 14.4 GPU interrupt, cache clean | `MaliMidgardGpuInterrupt.*` | `MaliMidgardJobManagerTest` | complete against the model |
| 4, 7, 15.3, 15.4, 15.5 the device: lines, thread half, polling, resets, runtime and system suspend, DVFS | `MaliMidgardDevice.*`, `MaliMidgardDvfs.*` | `MaliMidgardDeviceTest` (with threads) | complete against the model and the fakes |
| 1.1, DriverArchitecture 3.14, 4 registration, probe | `MaliMidgardRegistration.*` | `MaliMidgardDeviceTest` (through `DriverHost`) | complete |
| Formats companion | `MaliMidgardFormats.*` | `MaliMidgardFormatsTest` | complete; used by D5, D7 |
| 10.3, 11.2, 11.3, 11.4 invocations, compute, vertex and tiler jobs, Draw and Primitive, attributes, varyings, chain building | `MaliMidgardMath.hpp`, `MaliMidgardDraw.*`, `MaliMidgardAttributes.*`, `MaliMidgardChain.*` | `MaliMidgardDrawTest` | complete; the shader-state pointers come from D8 |
| 10.6, 11.7, 11.9, 9.7, 11.11 tiler context, blend translation, local storage, surface layouts | `MaliMidgardTiler.*`, `MaliMidgardBlend.*`, `MaliMidgardLocalStorage.*`, `MaliMidgardSurface.*` | `MaliMidgardRenderStateTest` | complete (the blend table is checked by evaluating every factor pair) |
| 11.6 renderer state, v5 Blend array | `MaliMidgardRendererState.*` | `MaliMidgardRendererStateTest` (with programs compiled by MaliIsa) | complete; words checked against hand-computed bit positions |
| 10.3, 10.6, 11.1 to 11.8 a pass in GPU memory | `MaliMidgardPass.*` (`ChainBuilder::reset` added) | `MaliMidgardPassTest` | complete: the arena walked from the chain heads; every arena size below the need refused |
| 9, 10.3, 10.6, 11, 16 (11020/11024 replay) the 3D device (`graphics::IGraphicsDevice`) | `MaliMidgardGraphicsDevice.*`, `MaliMidgardRegistration.cpp` (`graphics_device()`) | `MaliMidgardGraphicsDeviceTest` (a completer thread plays the GPU), `MaliMidgardDeviceTest` (through `DriverHost`) | complete in host builds; AArch64 waits for the header (integration request) |
| 11.5, 11.8 framebuffer descriptors, textures, samplers | `MaliMidgardFramebuffer.*`, `MaliMidgardTexture.*` | `MaliMidgardFramebufferTest` | complete; golden words from the field tables |
| 15.4, Counters companion performance counters | `MaliMidgardCounters.*` | `MaliMidgardCountersTest` | complete against the model |
| Device model | `tests/FakeMaliMidgardGpu.hpp` | all | GPU control, power controller, MMU commands and faults, page-table walker, performance-counter dumps, the three job slots |

## Never run on hardware

No Midgard board is attached to this machine and no QEMU machine models a Mali GPU, so everything above has only met the register and
memory model in `tests/FakeMaliMidgardGpu.hpp`, written from the hardware document by the same agent that wrote the driver (the contract
asks for an independent author where possible; no second agent was available in this pass). The AArch64 kernel will reach the unit through
`arch::driver_units_bringup` and the devicetree once the integrator lists it (the `register:` line names `register_mali_midgard`).

## Open gaps

| Gap | Cause |
|---|---|
| The device model and the driver were written by the same agent | No second agent in this workflow; the model lists its assumptions at the top of `tests/FakeMaliMidgardGpu.hpp` |
| Mainline revision sets are keyed by hand in `generate_registers.py` (the revision column of the Registers companion is prose); the issue lists are read from the table | The companion gives ranges in words ("r0p1 (0x0010-0x001F)"); the keys follow section 1.2 |
| Errata selection: exact kbase match first, mainline rule second (section 1.2's recommendation); T760 r0p1_50rel0 is 0x07500019 as kbase says | Document 19: "needs a hardware test" |
| THREAD_FEATURES decoded with the kbase layout ([23:16] tasks per core) | Document 5.1 and 19: Mesa reads [31:24]; unverified on hardware |
| Power-up timeouts fail the bring-up (the reference only reports them) | Section 7 step 8: "a robust driver should treat it as a failed bring-up" |
| Platform order: power domain before the supply (panfrost); Arm's Rockchip code turns the supply on first | The document does not say which one the GPU needs (section 19) |
| `inverse_swizzle`: channels a format does not produce read as constant 0, alpha as constant 1 | The Formats companion gives the forward swizzle only; this is the GL/Vulkan rule, not checked on hardware |
| The device model's performance-counter dump content (block b, counter n reads `(b << 8) \| n`; header word 2 = the enable mask) | Invented so that the layout and the reader can be checked; only the layout comes from the Counters companion |
| 6367: the 1000-cycle drain is bounded at 10 ms; without a cycle source (the device has not given one) the flush reports failure and a reset is requested | kbase waits on the cycle counter with no bound; a hung counter must not hang the flush |
| 8245: a bus fault requests a GPU reset and leaves the AS as it is instead of switching it to unmapped | Section 16: the switch to unmapped is only safe after the soft reset on those parts; the reset path (J5) re-enables every bound AS |
| A flush of a faulty AS is skipped (the space reports success) | The AS is disabled; its mappings are not visible to the GPU until the context submits again, which re-enables the AS with the current tables |
| After a NOP of JS_COMMAND_NEXT, JS_HEAD_NEXT reading non-zero is taken as "the slot did not take the chain" | kbase's eviction check; the document does not state it. The model is written to the same reading |
| A slot is assumed to take no NEXT chain after a failure until its FAILED bit is cleared | Implied by the document's NOP-then-restart after a failure (14.2), not stated; the model follows it |
| The cache clean of 14.4 is bounded at 1 s (poll every 10 us); a clean that does not complete turns a DONE chain into a fault and requests a reset | The document gives no bound |
| DVFS step size: above 45 % load the highest point; below 40 % the lowest point with at least current x load / 42.5 % | The document gives only the thresholds; this is the shape of Linux's simple_ondemand governor |
| Only the legacy `operating-points` property is read; an `operating-points-v2` table (child nodes of a separate node) is not | `IPlatformBus` gives the device's own properties only; see the integration requests. Without a table the clock stays as the firmware set it |
| A GPU that does not come back from a reset or a resume is marked lost; nothing tries again until the unit is restarted | The document gives no recovery beyond the full reset |
| Runtime suspend is decided by the housekeeping poll (every 5 ms), so it happens 50 to 55 ms after the last chain | Section 15.3 says 50 ms; the poll period is the 8316 UNLOCK period |
| Heap growth needs one 2 MiB contiguous block per chunk (below 4 GiB when the AS cannot address more) | DmaBuffer gives contiguous memory only; a fragmented system fails the growth and the job faults (kbase uses scattered pages) |
| The tiler heap is a growable 128 MiB buffer per context, not one heap shared by the device | Section 10.6 describes a shared heap; a per-context heap keeps contexts from seeing each other's polygon lists (a fault in one never corrupts another) at the cost of address space |
| One attribute buffer per varying | The document allows interleaving; separate buffers keep the record strides independent of the shader's varying set |
| Colour internal formats other than RAW give 4 tile-buffer bytes per sample in the tile-size selection | The Formats companion gives the tile-buffer size of the RAW formats only |
| Sample patterns: 4x rotated grid, 8x and 16x the D3D grids; the 16x tie-break rule is "-180 out, 0 in" | The document names the patterns but not which one the APIs need; these are the D3D/GL standard positions |
| The "unload enable" bits of render targets and the ZS target are left 0 | Undocumented meaning (Descriptors companion) |
| YUV render targets are not offered | The colour-conversion constants are undocumented |
| ZS and S targets use MSAA mode Multiple when the pass has more than one sample | The document does not say whether Layered applies to ZS; Multiple is the stored-per-sample form |
| Clean-pixel write is set on cleared colour targets on v4 and v5 alike | 11.8 states it for the SFBD; taken to apply to the MFBD render targets too |
| AFBC is offered for the format names of the AFBC table only (UNORM and SRGB names); a texture of another format with AFBC is refused | The AFBC companion table lists those names only |
| Instance ID records for power-of-two instance divisors carry shift and E = 0; vertex ID records an offset of 0 | The document gives the record layout but not the values for these cases; the values follow the attribute-buffer rules |
| v4 SFBD: a RAW colour target uses internal format value 0 (Raw Value); RAW formats wider than 32 bits on v4 are refused | The v4 internal-format field is 3 bits wide |
| Sampler without mip filtering: mipmap mode nearest with maximum LOD = minimum LOD | Midgard has no "mipmapping off" mode (11.5) |
| RSD properties the document leaves open, taken from the reference driver (Mesa panfrost, read for these facts only): depth source "shader" when the shader writes depth, else "fixed function"; force early-z when the shader neither discards nor writes depth/stencil nor has side effects, alpha-to-coverage is off and the alpha test always passes (or the program asks for early tests); a discarding shader with neither a depth/stencil test nor an occlusion query marked "reads tile buffer" instead of "contains discard"; work registers raised to 8 with a blend shader; "shader depth range fixed" always set; near/far discard = depth clipping; stencil words "always pass" when the test is off | Section 11.6 lists the fields without these rules; unverified on hardware |
| A draw without a fragment shader: shader pointer 0x1, one work register, depth source fixed function, early-z forced | The reference's form; the document does not describe it |
| Forward pixel kill and thread balancing (RSD) left 0 | Undocumented meaning; 0 is what the reference writes on Midgard |
| The depth-bias words take the API's values as given (no scaling for the depth format); the 3D device refuses pipelines with a depth bias | The document gives no unit for "Depth units" (the reference doubles the GL units); unverified, so not offered through `IGraphicsDevice` |
| No Midgard blend shaders are compiled: the RSD takes a blend shader address, but nothing produces one, so a target that needs one (non-blendable formats, logic ops, min/max, dual source, the other limits of 11.7) is refused by `encode_fragment` | The MaliIsa unit has no blend-shader generator for Midgard; see the integration requests |
| Fragment special varying records: fragment coordinate and point coordinate as fp32 vec4, front facing as 32-bit signed | The document names the special values (11.3) but not the record formats; these are the reads the MaliIsa back end does (LD_VARY.f32, LD_VARY.s32) |
| The varying buffers of a draw live in the pass arena, sized for its invocations (padded count x instances when instanced) | Section 11.4 says only that the vertex job writes them and the tiler job reads them |
| The 3D device is not in the AArch64 image: `graphics_device()` returns null there | `IGraphicsDevice.hpp` takes `float` parameters, which clang refuses under `-mgeneral-regs-only`; see the integration requests. The device itself uses no FP registers |
| 3D device clear colours: each RGBA8 render target's clear words hold the colour as unorm8 R, G, B, A from the low byte, the same in all four words | The document names "RT Clear" (128 bits) without its layout for an internal format |
| 3D device front face: counter-clockwise is judged in framebuffer memory order (y down), the order the tiler sees after the viewport transform | Section 11.4 names the bit without saying in which space it is judged; unverified on hardware |
| 3D device per-instance buffers of instanced draws start `vertex_start` elements lower, because the hardware adds Offset Start to per-instance indices too | Taken from the reference driver (Mesa panfrost, read for this fact only); section 11.3 does not say it |
| 3D device: shaders that read gl_VertexID with a first vertex other than 0 (or a base vertex), and gl_InstanceID with a first instance other than 0, are refused (`Unsupported`) | The special records count invocations from 0 (11.3); the interface's values include the offsets, and no record field adds them |
| 3D device: no MSAA, stencil, mipmaps, texture arrays or cubes, depth textures, logic ops, depth bias, storage or constant buffers, queries, compute, stream output; colour formats B8G8R8A8/R8G8B8A8 only | Not offered in `DeviceInfo::features`, and refused at create time; they need the blend-shader generator (logic ops, other formats) or are not written yet (a coherent part of the interface is finished instead) |
| 3D device: every part is waited for before the next one is built (one pass arena, one data region) | Simplest correct order; a ring of arenas would let the CPU build the next part while the GPU draws |
| 11020/11024 replay: the vertex jobs run again instead of being turned into null jobs, and the replay lives in the 3D device (the only builder of render passes in this OS), not in the job manager | kbase nulls them because their output already exists; running them again writes the same varyings. The job manager cannot rebuild a chain it did not lay out. Like the 3D device it exists in host builds only until R2; only the fake GPU has seen it (no T600/T620/T760 r0p0-r0p2 here) |
| 3D device: sampler border colours are given in sampled RGBA order | The document does not say whether the border colour is swizzled with the texture |

## Integration requests

### R1: operating-points-v2 tables for platform devices
- File: `src/Hardware/Driver/PlatformDevice.hpp` (or `IPlatformBus` in the same folder)
- Change: give a platform device the parsed `operating-points-v2` table its `operating-points-v2` phandle names: a list of
  `{uint64_t hz; uint32_t microvolts;}` read from the child nodes (`opp-hz`, `opp-microvolt`) of the referenced node, empty when the
  property is absent; or, more generally, a call that returns a phandle-referenced node's child nodes and their properties.
- Why: P6 (frequency scaling, 15.4) on boards that describe the GPU's operating points only with `operating-points-v2` (RK3399, Meson
  GXM); `IPlatformBus` gives the device's own properties only.
- Without it: the legacy `operating-points` property is read and scaled (`MaliMidgardDeviceTest`); with only a v2 table the clock stays
  as the firmware set it and `scaling()` is false.

### R2: `IGraphicsDevice.hpp` usable in the AArch64 kernel
- File: `src/Graphics/Graphics3D/IGraphicsDevice.hpp`
- Change: carry the `float` parameters and fields (blend constants, viewport, depth bias, sampler LODs and border colours, clear values)
  as IEEE bit patterns (`uint32_t`), or build the files that implement the interface without `-mgeneral-regs-only` in a context where
  the kernel saves the FP registers (the Vivante unit's R4 asks the same).
- Why: D11b. This unit is built for AArch64 only, where clang refuses the header; `MaliMidgardGraphicsDevice.*` is compiled only
  under `MALI_MIDGARD_GRAPHICS_DEVICE` (host tests).
- Without it: the 3D device exists in host builds only (`MaliMidgardGraphicsDeviceTest`), and `graphics_device()` returns null in the
  AArch64 image. The device computes every float through `emulation::softfloat`, so nothing in it changes once the header compiles.

### R3: a Midgard blend-shader generator in the MaliIsa unit
- File: `src/Hardware/GraphicsProcessingUnit/Arm/MaliIsa/` (a new entry point next to `MaliIsaMidgardBackend`)
- Change: compile a blend state (equation, factors, logic op, render-target format conversion) into a Midgard blend shader ending in
  the blend writeout, returning its code and its first tag.
- Why: D8/D11b. Render targets of non-blendable formats, logic ops, min/max with factors, dual-source blending and the other limits
  of 11.7 need a blend shader; the RSD and the v5 Blend array already take its address.
- Without it: such targets are refused by `rsd::encode_fragment` (`MaliMidgardRendererStateTest`) and the 3D device does not offer
  logic ops or formats other than B8G8R8A8/R8G8B8A8.

### R4: MaliIsa's manifest lists the sources its Midgard back end needs
- File: `src/Hardware/GraphicsProcessingUnit/Arm/MaliIsa/Driver.unit`
- Change: add `source:` lines for `src/Hardware/GraphicsProcessingUnit/AMD/Gcn/TgsiParse.cpp` and `src/Emulation/SoftFloat.cpp` (or
  the integrator lists them once for every image that has MaliIsa).
- Why: `MaliIsaMidgardBackend.cpp` calls into both; a kernel image with MaliMidgard but without the GCN unit would not link.
- Without it: `MaliMidgardDeviceTest` and `MaliMidgardGraphicsDeviceTest` name both files themselves; the kernel link depends on another
  unit pulling them in.

## How to check

```
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Arm/MaliMidgard --clean
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Arm/MaliMidgard --test MaliMidgardControlTest
```

Tests: `MaliMidgardIdentityTest`, `MaliMidgardControlTest`, `MaliMidgardMmuTest`, `MaliMidgardFormatsTest`, `MaliMidgardCountersTest`,
`MaliMidgardMmuManagerTest`, `MaliMidgardPlatformTest`, `MaliMidgardJobsTest`, `MaliMidgardJobManagerTest`, `MaliMidgardDeviceTest`,
`MaliMidgardDrawTest`, `MaliMidgardRenderStateTest`, `MaliMidgardFramebufferTest`, `MaliMidgardRendererStateTest`, `MaliMidgardPassTest`,
`MaliMidgardGraphicsDeviceTest`. The address-space manager is the first part with shared
state (the MMU interrupt against map, bind and release); `MaliMidgardMmuManagerTest` runs four contexts on two address spaces with a fault
thread. Failure paths covered: AS command timeouts, every allocation of heap growth failing in turn, a failure at each platform step,
truncated and bit-flipped job headers, counter dumps and operating-point tables, chains that fail, hang, are
killed or are refused, a reset that does not complete, a power domain or a GPU that does not come back from suspend, a platform that refuses
an operating point, interrupt lines that do not reach the CPU or cannot be attached, every descriptor encoder refusing bad alignment,
short output, out-of-range fields and combinations the hardware does not allow, leaving its output untouched. `MaliMidgardJobManagerTest` and `MaliMidgardDeviceTest`
submit from two threads against a completing thread (the device test with its DeferredWork and housekeeping threads).
`MaliMidgardGraphicsDeviceTest` runs the 3D device on a real `MaliMidgardDevice` with a completer thread that reads each chain through
the model's page-table walker (job types and order, RSD shader pointers, push words, attribute buffers, texture and sampler, viewport and
scissor, index range, render target and clear words, depth target), and covers the refusals of every create call, bad passes and draws,
a chain that faults (and the next submit after the reset), the 11020/11024 replay (one and two replays, the fifteen-attempt limit, a
DATA_INVALID_FAULT from another unit and a part without the erratum not replayed, fresh status words on every attempt), passes split by the draw limit, the data region and the arena, a draw too
large for an empty region, every allocation of `initialize()` failing in turn, and that all GPU memory goes back.

The threaded tests (`MaliMidgardMmuManagerTest`, `MaliMidgardJobManagerTest`, `MaliMidgardDeviceTest`, `MaliMidgardGraphicsDeviceTest`)
were also built with `-fsanitize=thread` (sources and flags from `python3 -I scripts/driver_units.py test-command <Test> --unit
src/Hardware/GraphicsProcessingUnit/Arm/MaliMidgard`, output under `build/hosttmp/MaliMidgard/tsan/`) and ran clean (review pass).

On a board, look first at the unit's status text in the boot log (`MaliMidgardDevice::status()`: the product and revision, or the step
that failed, such as "the L2 did not power up" or "gpu interrupt not reaching the CPU"), then at `wiring()` and `polled()`.

Last check (review pass, after the 11020/11024 replay): `compile aarch64: ok (28 sources, 0 warnings)`, the sixteen tests passed
(`MaliMidgardGraphicsDeviceTest`: 278 checks), `driver-unit-check: MaliMidgard passed`.
