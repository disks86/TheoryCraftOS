# Arm Mali Bifrost (job manager): state of the driver unit

The unit `src/Hardware/GraphicsProcessingUnit/Arm/MaliBifrost` (manifest `Driver.unit`, name `MaliBifrost`, registered as
`mali-bifrost` through `hardware::mali_bifrost::register_mali_bifrost`, `DriverKind::Gpu`, arch `aarch64`, namespace
`hardware::mali_bifrost`) drives the Bifrost GPUs Mali-G71, G72 (architecture v6), G31, G51, G52 and G76 (v7). It is written from
[docs/Hardware/Arm/MaliBifrost.md](../../Arm/MaliBifrost.md) and its companions [Registers](../../Arm/MaliBifrost.Registers.md),
[Descriptors](../../Arm/MaliBifrost.Descriptors.md) and [Counters](../../Arm/MaliBifrost.Counters.md), under the contract of
[DriverArchitecture.md](../../DriverArchitecture.md). After six implementation passes and an independent review it binds the device-tree compatibles of
section 1, brings the SoC side up, identifies and resets the GPU, powers it, runs job chains on the two job slots Linux uses with a
fence timeline per slot (completion by interrupt or polling, faults, stops, the 500 ms timeout with the reset procedure), manages
GPU address spaces (both page-table formats, binding and stealing, heap growth on MMU faults, fatal faults), autosuspends after
50 ms and follows system suspend. It runs a performance-counter session (enable, sample, disable, re-enable after every reset) with
the dump layout of every chip, takes panfrost-format crash dumps on chain timeouts and fatal MMU faults, and computes the
invocation, padded-instance, sample-position, TLS/WLS and tiler-context/heap state of section 11, and builds the attribute-buffer, texture,
sampler and blend descriptors of section 11 from the pixel formats and image layouts (linear, u-interleaved, sparse AFBC, CRC) of sections 9
and 11, the compute, vertex, tiler and IDVS jobs with their Primitive and dependency scoreboard, and the framebuffer descriptor of a render
pass (tile size, tile-buffer offsets, CRC and empty-tile rules, ZS/CRC extension, render targets, clear colours) with its fragment job. Upward it offers `IGpuProbe`
(identification) and `shader_backend()` (the MaliIsa unit's `MaliIsaBifrostBackend` for the GPU_ID read at start, through
`needs: src/Hardware/GraphicsProcessingUnit/Arm/MaliIsa`) and `graphics_device()` (`MaliBifrostGraphicsDevice`: TGSI vertex and fragment
programs compiled by that back end, renderer state, render passes run as a vertex / tiler chain then a fragment job) on hosts other than
AArch64; the AArch64 image offers no `graphics_device()` because the interface has float members (IR4). Blend shaders are an open gap
(D11s, IR5). It is in the aarch64 kernel image once `MaliBifrost` is in `Units.list` (integration request
IR2). It is complete against the device models `tests/FakeMaliBifrostGpu.hpp`, `tests/FakeMaliBifrostJobManager.hpp` and `tests/FakeMaliBifrostCounters.hpp` only.
**Nothing in it has run on a Mali GPU, and there is no QEMU machine with one.**

## Parts

| Section of the document | File | Host test | State |
|---|---|---|---|
| Registers companion (all tables) | `generate_registers.py`, `MaliBifrostRegisters.hpp` (generated, `--check`) | `MaliBifrostModelTest` (spot checks) | complete |
| Descriptors companion (53 enumerations, 61 structures, 7 aggregates, v6 and v7) | `generate_descriptors.py`, `MaliBifrostDescriptors.hpp` (generated, `--check`) | `MaliBifrostDescriptorTest` | complete (tables); the rendering parts that use them are D1-D14 |
| Descriptor packing (field encodings, bit packing) | `MaliBifrostDescriptorPack.hpp/.cpp` | `MaliBifrostDescriptorTest` (every encoding, bounds, truncation, bit flips) | complete |
| 1 Identification, 16 errata | `MaliBifrostModel.hpp/.cpp` | `MaliBifrostModelTest` | complete |
| 1 Device-tree compatibles, 4 bus resources, 7 steps 1-5 | `MaliBifrostPlatform.hpp/.cpp` | `MaliBifrostPlatformTest` | complete against `FakeResourceControl`; DVFS is a gap (P10) |
| 5 Feature and configuration registers, 7 steps 7-8 | `MaliBifrostProperties.hpp/.cpp` | `MaliBifrostModelTest` | complete |
| 7 step 6, 15 power domains, cache maintenance, cycle counter, 14 "gpu" line | `MaliBifrostGpuControl.hpp/.cpp` | `MaliBifrostGpuControlTest` | complete against the model |
| 9 page-table formats, MMU commands | `MaliBifrostMmu.hpp/.cpp` | `MaliBifrostMmuTest` | complete against the model |
| 9 GPU virtual address layout, buffers, growable heap | `MaliBifrostVm.hpp/.cpp` | `MaliBifrostVmTest` | complete |
| 9 address spaces, 14 "mmu" line | `MaliBifrostAddressSpaces.hpp/.cpp` | `MaliBifrostVmTest`, `MaliBifrostDeviceTest` | complete against the model |
| 10 jobs (header, Null, Write value, Cache flush) | `MaliBifrostJobs.hpp/.cpp` | `MaliBifrostDescriptorTest`, `MaliBifrostDeviceTest` (run by the model) | complete |
| 10 slot programming, completion, stops, 14 "job" line | `MaliBifrostJobSlots.hpp/.cpp` | `MaliBifrostDeviceTest`, `MaliBifrostDeviceThreadTest` | complete against the model; soft-stop UNKNOWN rule is a gap |
| 10 timeouts, 15 reset and recovery, runtime PM, system suspend | `MaliBifrostDevice.hpp/.cpp` | `MaliBifrostDeviceTest`, `MaliBifrostDeviceThreadTest` | complete against the model |
| Registration, `IGpuProbe`, `shader_backend()` | `MaliBifrostRegistration.hpp/.cpp` | `MaliBifrostPlatformTest` (through `DriverRegistry` and `DriverHost`; a fragment program compiled through the instance's back end) | complete; `graphics_device()` is the `IGraphicsDevice` row below (host build only: IR4) |
| Counters companion (856 counters of six chips) | `generate_counters.py`, `MaliBifrostCounterTables.hpp` (generated, `--check`) | `MaliBifrostCountersTest` | complete |
| 15 performance counters (steps 1 to 5), 17 PERFCNT_ENABLE / PERFCNT_DUMP semantics | `MaliBifrostCounters.hpp/.cpp`, `MaliBifrostDevice` (`counters_*`) | `MaliBifrostCountersTest` | complete against `tests/FakeMaliBifrostCounters.hpp`; the DRM ioctls are IR1 |
| 15 crash dumps | `MaliBifrostCrashDump.hpp/.cpp`, `MaliBifrostDevice` (`copy_crash_dump`) | `MaliBifrostCrashDumpTest` | complete (format facts the document leaves open: see the gaps) |
| 11 invocation encoding, padded instance count, sample positions, TLS/WLS | `MaliBifrostDispatch.hpp/.cpp` | `MaliBifrostDispatchTest` | complete |
| 11 tiler context and heap, hierarchy mask | `MaliBifrostTiler.hpp/.cpp` | `MaliBifrostDispatchTest` | complete |
| 11 pixel formats (every `graphics::Format` and `VertexFormat`, v6 swizzles and v7 orders, AFBC order split, capabilities) | `MaliBifrostFormats.hpp/.cpp` | `MaliBifrostFormatsTest` | complete |
| 9 image layouts (linear, u-interleaved order, sparse AFBC with wide blocks and tiled headers, CRC buffer, row-stride alignment) | `MaliBifrostImageLayout.hpp/.cpp` | `MaliBifrostFormatsTest` | complete |
| 11 attribute buffers and instancing (1D, modulus, POT/NPOT divisors, corrections, terminator, CONSTANT, texel buffers, images) | `MaliBifrostAttributes.hpp/.cpp` | `MaliBifrostAttributesTest` | complete |
| 11 textures (surface arrays of both architectures, AFBC flags, ASTC tags) and samplers | `MaliBifrostTexture.hpp/.cpp` | `MaliBifrostFormatsTest` | complete |
| 11 blending (OFF, OPAQUE, FIXED_FUNCTION, conversion, constant) | `MaliBifrostBlend.hpp/.cpp` | `MaliBifrostBlendTest` (every accepted equation checked numerically) | complete for the fixed-function unit; blend shaders are D11s |
| 10/11 compute, vertex, tiler and IDVS jobs (Primitive, Primitive Size, draw modes, provoking vertex, dependency scoreboard) | `MaliBifrostTilerJobs.hpp/.cpp` | `MaliBifrostTilerJobsTest` | complete |
| 11 framebuffer descriptor (tile size, Internal Buffer Offsets, CRC and empty-tile rules, TSIX-2033, ZS/CRC extension, render targets), fragment job | `MaliBifrostFramebuffer.hpp/.cpp` | `MaliBifrostFramebufferTest` | complete |
| 11 clear colours in the tile-buffer / pixel form | `MaliBifrostClear.hpp/.cpp`, `generate_srgb.py`, `MaliBifrostSrgbTable.hpp` (generated, `--check`) | `MaliBifrostFramebufferTest` (against host float arithmetic) | complete |
| 11 renderer state (Shader descriptor, properties v6 / v7, early / late rules, depth, stencil, multisample, preload with the FAU count, blend descriptors), Draw, Viewport, Uniform Buffer, push uniforms, varying plan and records | `MaliBifrostRendererState.hpp/.cpp` | `MaliBifrostRendererStateTest` | complete |
| 11 pass assembly (descriptor arena, vertex / tiler chain, tiler heap and context, framebuffer and fragment job) | `MaliBifrostPass.hpp/.cpp` | `MaliBifrostRendererStateTest` | complete |
| 11 shaders: TGSI compiled by `mali_isa::MaliIsaBifrostBackend`, metadata checks, the executable code heap | `MaliBifrostShader.hpp/.cpp` | `MaliBifrostRendererStateTest` (real programs for G52, G76, G71) | complete; blend shaders are D11s (IR5) |
| `IGraphicsDevice` (buffers, images, modules, pipelines, command buffers, submit, present) | `MaliBifrostGraphicsDevice.hpp/.cpp` (not on AArch64: IR4), `graphics_device()` in `MaliBifrostRegistration.cpp` | `MaliBifrostGraphicsDeviceTest` | complete for the features `info()` reports; see the gaps |
| Models | `tests/FakeMaliBifrostGpu.hpp`, `tests/FakeMaliBifrostJobManager.hpp`, `tests/FakeMaliBifrostCounters.hpp` | all | written from the document; assumptions at the top of each |

Structural decisions a reader needs first:

- **One lock per device.** `MaliBifrostDevice` serializes every register sequence, the queues, the contexts and the address spaces
  with one `kernel::Mutex`. The fast routines of the three lines (`job_line`, `mmu_line`, `MaliBifrostGpuControl::interrupt_routine`)
  take no lock: they read STAT, mask their line and signal a `driver::DeferredWork`, whose routine takes the lock, services, unmasks
  and starts what is queued. A housekeeping thread calls `poll()` every 10 ms for the timeouts and the autosuspend. Without threads
  (or without a line) `poll()` does all of it and `wait()` calls `poll()`.
- **Fence order.** Chains of a slot can end out of order (a soft-stopped chain is resubmitted from JS_TAIL after the chain queued
  behind it), but `FenceTimeline` is signalled in order: every chain keeps an entry in a per-slot ring from submission until it ends,
  and entries leave from the front. The last 32 failures of each slot keep their reason (`chain_failure()`).
- **Two slots.** Only JS0 (fragment) and JS1 (everything else) are used, as Linux and Mesa do; JS2 (compute-only) is idle.
- **Address spaces** are bound when a chain starts (lowest free, else the least recently used one without references), forgotten on
  runtime suspend and reset, and a fatal fault disables the address space and masks its interrupt bits until a new chain binds it.

## Never run on hardware

Everything. The sequences, the completion loop, the fault handler and the recovery are checked against the device models only:
the models execute Null, Write value and Cache flush jobs from real page tables in DMA memory, but no shader, tiler or fragment job
runs. No board with a Bifrost GPU is attached to the test machine, and QEMU emulates no Mali GPU. On an aarch64 kernel the unit is
reached through the device tree (`FdtPlatformBus`) once it is in `Units.list`. Section 19 "Needs a hardware test" of the document
lists what a first run must confirm; this unit depends on the L2_MMU_CONFIG limit encodings, FLUSH_PT/FLUSH_MEM ending the lock,
JS_STATE sampling at JOB_INT_CLEAR, the behaviour of a queued chain after a failure (see the gaps), the JM_CONFIG forcing value and
the G31/G52 reading.

The 3D device is checked the same way: `MaliBifrostGraphicsDeviceTest` runs its passes on the model and reads back every descriptor
the jobs point at, but the model runs no shader, tiler or fragment work, so **no pixel drawn by this device has been compared with a
reference**. A first run on a board must draw a known scene (clear, one triangle, a textured quad, a blended quad, a pass split in
parts) and compare the pixels with the software device.

## Open gaps

| Gap | Cause |
|---|---|
| P10 DVFS (`operating-points-v2`, `speed-bin`, the `simple_ondemand` governor) | The OPP table is a separate device-tree node with child nodes; `IPlatformBus::property` reads properties of the device's own node only, so the table cannot be read (integration request IR3). The GPU runs at the clock rate the firmware set; no `set_operating_point` call is made. |
| X1 protected mode | Needs secure memory and a secure-world interface, which no platform in scope offers. The GPU is never put into protected mode; a reset that leaves GPU_STATUS bit 7 set fails the device. |
| U5 the Linux panfrost DRM interface (section 17) | Needs a DRM device layer outside the unit (integration request IR1). |
| Soft-stop UNKNOWN rule (section 10 step 4: kbase replaces the code with UNKNOWN when JS_TAIL differs from JS_HEAD after a soft stop) | The document does not say which head is compared (the chain's or the register after the stop) nor what the caller does with UNKNOWN. The unit treats every STOPPED chain as resumable from JS_TAIL (a JS_TAIL of 0: finished). |
| Queued chain after a failure (section 10 step 5, "if it has already completed its work") | The document gives no register that says so. The unit restarts the cancelled `_NEXT` chain (COMMAND_NEXT = START) when JS_STATE shows the slot idle and no reset is pending; the model holds such a chain until the driver starts or drops it. |
| The fourth line `event` (Renesas bindings) | Linux never requests it and the document marks its meaning unverified; the unit does not attach it. |
| G31/G52 reading | Linux gives TLS hashing, the 3-bit L2_MMU_CONFIG layout and TGOX_R1_1234 to G31, kbase to G52. `Reading::Linux` is the default (the platform part never switches it); settled only by the experiment of section 19. |
| JM_CONFIG force-coherency value | Linux writes 0xC, kbase 0x4; the unit writes Linux's 0xC. Needs the G71 experiment of section 19. |
| Unlisted revisions | No rule in the document; the nearest older listed revision is used and `revision_listed = false` is reported. |
| AArch64 descriptor bits beyond the document | AF, AP, SH and PXN/UXN follow the Arm stage-1 format; the MAIR (0x44, 0xFF) is the unit's own choice, converted by the document's MEMATTR rule. |
| Lock region for the whole space | The rule is followed literally and capped at 2^48; the document does not say how the hardware treats a region past the input space. |
| TMIX_8463 wait bound | kbase busy-waits without a bound; the unit polls every 10 us for at most 1 s and resets anyway. |
| Chain timeout bound when a context is destroyed | The document gives none; `destroy_context` waits up to twice the 500 ms chain timeout for its hard-stopped chains, then resets the GPU. Recoveries without a completed chain in between are limited to four before the device is declared lost (the unit's choice). |
| Model assumptions | Each model lists them at its top: reset state, power timing, AS_STATUS, chain timing, what a failed chain leaves in `_NEXT`, stalls on translation faults and their retry after FLUSH_PT, stops taking effect at once. |
| Errata without description (section 19 "No public source") | Recorded in the errata table, not acted on. |
| Performance | Nothing measured; the per-chain cost on the host is dominated by the model. |
| PERFCNT_DUMP "interrupted by reset" flag | Section 17 names the flag, section 15 step 5 says Linux reports "the interrupted sample" as retry. Samples run under the device lock, so no reset can fall inside one; the unit sets `perfcnt::kStateInterrupted` on the first dump after any reset (or system resume) since the session was enabled or last dumped (the counters restarted from zero), and still samples. |
| A sample that never completes | Linux returns -ETIMEDOUT after 1 s; nothing says whether the GPU is then reset. The unit returns `CounterError::TimedOut` and resets nothing; the session stays open. |
| Counter set 1 and the absent core's block | Section 19 (no source names set 1's counters; an absent core's block contents are unknown). `CounterDump` reads every block by position; the counter model writes zeros for an absent core (its assumption). |
| Crash-dump file layout | The document gives the header words and union fields but not their arrangement. The unit writes all headers first (REG, BOMAP, one BO per buffer, TRAILER), then the payloads in the same order, with "file offset" the payload's absolute offset; the unions take natural C alignment (REG: buffer count at union offset 24; BO: GPU VA at 8). BOMAP holds the bus address of every 4 KiB page; a BO's two data words are the index of its first page in BOMAP and its page count. |
| Which buffers a crash dump holds | Linux dumps the job's BOs; `Submission` carries no buffer list (the panfrost BO list arrives with IR1/U4), so the unit dumps every buffer of the chain's context (heaps chunk by chunk, unbacked chunks left out), up to the unit's limit of 64 MiB per dump (buffers past it are left out and the REG count says how many are in). Dumps are also taken after a fatal MMU fault (job chain 0), the unit's reading of "fatal error" in the checklist. |
| Hierarchy mask details | Step 3 ("clear the levels whose bins are smaller than the tile") is read as bin side (16 << level) below the larger tile side. Step 4 sums 12 levels while the field has 13 bits: bit 12 is kept but not counted, as written. A part with 0 levels gets mask 0, reported as not fitting. |
| Local Storage fields the document leaves open | `WLS Size Base` and `TLS Initial Stack Pointer Offset` are written 0 (the document gives no value; Mesa's state is not described). |
| Pixel-format facts the document leaves open | Taken from Mesa's format table (`pan_format.c`, read only to settle them): the v7 component order of a memory order is the order of the same name (BGRA memory is order BGRA), formats with fewer channels use RGB1 on v7 (missing channels read 0, alpha 1) and an explicit R001 / RG01 swizzle on v6; v6 samples depth as R32F RRRR, v7 as Z32 with the replication in the view; A8 is R8 with 000R on v6. The tile-buffer form of each format (internal / writeback format, PU for undithered and AU for dithered conversions, RGBA8 TB and RGB10A2 TB) and the Bifrost blendable set (8-bit UNORM/sRGB, RGB565, RGBA4, RGB5A1, RGB10A2; no float formats before v9) come from the same table. The AFBC-capable set (R8, RG8, RGBA8/BGRA8, RGB565, RGBA4, RGB5A1, RGB10A2) is Mesa's AFBC mode table; the document gives only the exclusions. |
| Render-target formats without a power-of-two tile-buffer form | The 96-bit formats and R9G9B9E5 are sampled and read as attributes but not offered as render targets (`renderable` false, no `kFormatRenderTarget`). |
| AFBC images the document gives no layout for | Several samples, and 3D images with tiled headers, are refused (`LayoutError::Unsupported`); CRC buffers only for single-layer images. |
| Blend equation semantics | The document names the Blend Function operands but not how the unit combines them. The unit uses `A + B x C` (with the negate and invert bits), the form Mesa's packing implies; every equation the solver accepts is checked numerically against `src x S op dst x D` in `MaliBifrostBlendTest`. Needs the hardware test of section 19 like everything else. |
| Blend constant encoding | `trunc(c x (2^n - 1)) << (16 - n)` with n the widest channel of the format (Mesa); the document names the 16-bit field only. One constant serves both equations: different values in the referenced, written channels need a blend shader (D11s). |
| Blend Alpha Zero NOP / Alpha One Store | Optimisation hints; written 0 (always correct, possibly slower). |
| Per-instance attributes and the base instance | The document's rule (offset + base_instance x stride / d) is Mesa's OpenGL behaviour; the graphics interface defines element = first_instance + n / step_rate. The unit follows the interface (base_instance x stride) and keeps the document's rule behind `AttributeDraw::divide_base_instance`. A divisor of 0 reads the base instance's element in every instance (stride 0). |
| Sampler LOD conversion | 8.8 values are truncated toward zero from the IEEE bits (no float in the AArch64 kernel); NaN gives 0. Round-to-nearest-even is cleared when either filter is nearest. |
| Clear-colour packing | The document says the clear colour is "in the tile buffer's format". The layout per internal format (integer and fraction bits: RGBA8 8.0, RGB10A2 10.0, RGBA8_TB with 2 alpha bits 8.2, RGBA4 4.4, RGB565 5.5/6.4/5.5, RGB5A1 5.5/1.1; dithered targets keep the fraction, others shift the rounded integer up), the word repeated into all four Color words, and raw (non-blendable) formats holding the memory pixel repeated to 128 bits were settled from Mesa (`pan_clear.c`, read only). Integer clears are truncated toward zero and saturated (the graphics interface gives the values as floats). sRGB is encoded from a generated table of binary32 thresholds; at an exact code boundary it may differ from a float `powf` by one code. |
| v7 CRC clear colour | The document names the field; the hash (XOR over cleared targets and words of `{16381, 16369, 16363, 16361}[word] x word x (target + 1)`, packed as `(1 << 46 \| hash) << 16`) is Mesa's. |
| AFBC render-target row stride | Bifrost counts it in superblocks (header row bytes / (16 x header tile size)), Mesa's reading; `Chunk Size` and `Body Size` are Midgard fields and stay 0. |
| Empty-tile elimination | Section 11 allows it on v7 with several targets (write only) but says v6 has it only with one; the unit follows that split. |
| v6 CRC buffer with several targets | One CRC covers all targets and lives in render target 0's buffer; the 1600-byte write budget per tile is checked as Σ block bytes x tile pixels x samples. A CRC buffer that is not valid is only written on a full-frame pass (a partial pass would leave stale checksums). |
| Framebuffer fields left 0 | Z/S Unload (the pass never reads back what it wrote), v6 ZS Preload Base, Tile Buffer Size override; `Dithered Clear` equals the target's dithering. Unused render-target slots take the clean-tile write bit of the CRC (so their tiles never leave stale data a CRC would match). |
| AFBC depth with a separate stencil plane | The AFBC ZS body (extension bytes 32-39) overlaps the S target base; the combination is refused (`BadDepth`). |
| Flat Shading Vertex | Read as the provoking vertex: 1 for the first vertex, 0 for the last (lines always first). |
| Tile width and height from the pixel count | The document gives the pixel count only; the unit uses width = 2^ceil(log2/2), height = 2^floor(log2/2) (16 x 16, 16 x 8, 8 x 8, ...). |
| Job scoreboard size | `JobScoreboard` holds at most 4096 jobs per chain (the unit's limit: a 512-byte bitmap of vertex jobs that tiler jobs may depend on; the 16-bit index allows 65535). |
| D11s blend shaders | The fixed-function unit cannot do Min/Max with factors, dual-source factors, source-alpha-saturate on colour, two different constants, or blending of non-blendable formats. Those need a blend shader, and the MaliIsa unit has no Bifrost blend-shader generator (contract 4.4: the family unit does not encode instructions; IR5). The writers return `StateError::NeedsBlendShader`, and `create_graphics_pipeline` refuses such a state (dual source is refused up front). |
| No shader-executing model | The pixel results of the 3D device are untested (see "Never run on hardware"). |
| Viewport transform | The back end stores the clip-space position unchanged in varying record 0. The unit relies on the tiler applying the viewport (Viewport descriptor min/max X/Y and Z range) and the perspective divide, as the document's descriptor fields imply; not confirmed on hardware. |
| Blend descriptor placement | The document does not say where the Blend descriptors go. The unit puts one 16-byte descriptor per target right after the 64-byte Renderer State (Mesa's layout). |
| Draw.textures | Read as an array of 32-byte Texture descriptors indexed by the TEXC texture index (Mesa's reading); the document gives the pointer only. |
| Pixel-kill / ZS-update / forward pixel kill with a shader | Strong-early with an opaque program, force-late when it discards, writes depth or uses alpha-to-coverage; forward-pixel-kill only when not late and the targets are opaque; to-be-killed unless it writes depth (Mesa's rules; the document lists the fields only). |
| Loading colour targets | Bifrost has no colour preload enable. A pass that does not clear, and every part after the first of a split pass, loads its targets with a pre-frame shader (Frame Shader DCD 0, Pre Frame 0 = Always): a TGSI program compiled by the back end that samples each target at its pixel centre with a nearest, unnormalised sampler. Depth uses Z Preload. Not confirmed on hardware. |
| Vertex and instance IDs | The back end preloads them counted from 0 (r61 / r62). A draw whose shader reads them is refused (`Unsupported`) when its first vertex (or lowest index) or first instance is not 0, where the interface wants the offset included. |
| Indexed draws | The tiler's Base Vertex Offset is minus the lowest index, so an index addresses the varying buffers from the vertex job's first invocation (Offset start = the lowest index plus the vertex offset); the unit reads the index buffer on the CPU for the range. The document does not spell out the addition; Mesa's reading. |
| 3D device features | `info()` offers blend state, independent blend, eight targets, instancing, lines and points, address modes, Float1-Float4 attributes from eight buffers, sixteen textures of the two colour formats, 512 bytes of push constants. Not offered (refused with `Unsupported` or a null object): stencil, MSAA, depth textures, depth bias, logic ops, mipmaps, arrays and 3D textures, other vertex and image formats, compute, geometry and tessellation, stream output, storage, queries, copies. Compute in particular: `MaliIsaBifrostBackend::supports()` takes vertex and fragment programs only, so there is no compute program to dispatch (IR5); the compute job and its descriptors (D6) are ready for it. The rest are later work on the same descriptors. |
| Cycle counter across a reset | A reset stops the cycle counter (the GPU model now does so too); the unit writes CYCLE_COUNT_START again after every reset while it has users (counter sessions, chains requeued with the cycle-counter requirement). |

## Integration requests

### IR1: the Linux panfrost DRM interface
- File: the DRM layer of the Linux compatibility subsystem (`src/Linux`, not yet present for GPUs)
- Change: a DRM render node for platform GPUs whose ioctls (CREATE_BO, MMAP_BO, SUBMIT with syncobjs, WAIT_BO, MADVISE,
  GET_PARAM) call the unit's `IGraphicsDevice` once U4 exists; PERFCNT_ENABLE / PERFCNT_DUMP call `MaliBifrostDevice::counters_enable` /
  `counters_dump` / `counters_disable` (already there), and a device-coredump node hands out `copy_crash_dump`
- Why: section 17; Mesa's panfrost driver talks to this interface
- Without it: native graphics through `IGraphicsDevice` only (when U4 is done); Linux programs see no Mali GPU

### IR2: put the unit into the aarch64 image
- File: `src/Hardware/Driver/Units.list`
- Change: add the line `src/Hardware/GraphicsProcessingUnit/Arm/MaliBifrost` (the manifest already has `register: hardware::mali_bifrost::register_mali_bifrost`)
- Why: so that the kernel binds the compatibles of section 1 at boot
- Without it: the unit is built and tested by the unit check only; `MaliBifrostPlatformTest` covers the registration through `DriverRegistry` and `DriverHost`

### IR3: read another device-tree node's properties and children
- File: `src/Hardware/Driver/PlatformDevice.hpp` (`IPlatformBus`), `src/Hardware/Driver/FdtPlatformBus.cpp`, `tests/FakePlatformBus.hpp`
- Change: `[[nodiscard]] virtual bool node_property(uint32_t phandle, StringView name, ConstByteView* out) const` and
  `virtual uint32_t child_phandles(uint32_t phandle, ArrayView<uint32_t> out) const` (FDT: the node with that phandle; ACPI: false / 0),
  or a shared OPP-table reader in `src/Hardware/Driver/` returning `{hertz, microvolts, supported-hw}` rows
- Why: DVFS (section 15) needs the `operating-points-v2` table, a separate node with one child per operating point
- Without it: P10 stays open; the GPU runs at the firmware's clock

### IR4: a float-free 3D interface for the AArch64 kernel
- File: `src/Graphics/Graphics3D/IGraphicsDevice.hpp` (and the structures it uses)
- Change: carry the float members (viewport, clear values, blend constants, sampler LODs and borders, depth bias) as IEEE binary32 bit
  patterns or fixed point in the kernel build, so that `-mgeneral-regs-only` code can include it
- Why: the AArch64 kernel is built without FP registers; `MaliBifrostGraphicsDevice` (like the MaliMidgard, Adreno and Vivante devices)
  compiles only where floats are allowed, and the unit handles every float as its bit pattern already (`emulation::softfloat`)
- Without it: no `graphics_device()` in the AArch64 image (U4 is done for the host build only); `shader_backend()` and the GPU work

### IR5: Bifrost blend shaders and compute programs in MaliIsa
- File: `src/Hardware/GraphicsProcessingUnit/Arm/MaliIsa` (`MaliIsaBifrostBackend` or a sibling)
- Change: generate a blend shader from a blend equation, the target's format and the constant (the BLEND return convention of section 11),
  with its code and metadata as for `compile()`; and compile TGSI compute programs (`ShaderBackendStage::Compute`: workgroup and local IDs,
  shared memory, barriers) with the target words the compute job needs
- Why: D11s and compute in D14; the family unit may not encode instructions itself
- Without it: the blend states listed under D11s are refused, and the 3D device offers no compute

## How to check

```
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Arm/MaliBifrost --clean
scripts/driver-unit-check.sh src/Hardware/GraphicsProcessingUnit/Arm/MaliBifrost --no-compile --test MaliBifrostDeviceTest
python3 src/Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/generate_registers.py --check
python3 src/Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/generate_descriptors.py --check
python3 src/Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/generate_counters.py --check
python3 src/Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/generate_srgb.py --check
```

Last run (review, 2026-12-23, `--clean`): `compile aarch64: ok (28 sources, 0 warnings)`, all eighteen tests passed (`driver-unit-check: MaliBifrost passed`), the four generators `--check` ok; the two threaded tests also pass under TSan.

The check builds the 28 sources with the aarch64 kernel flags (no warnings allowed; `MaliBifrostGraphicsDevice.cpp` is empty there) and runs the eighteen host tests with ASan and
UBSan. Every test that links `@unit` also links `@needs` (the MaliIsa unit, for the shader back end of the registration) with
`TgsiParse.cpp` and `SoftFloat.cpp`:

| Test | Covers | Threads |
|---|---|---|
| `MaliBifrostModelTest` | GPU_ID, models, features, errata, feature registers, coherency, configuration values | yes (HostThreads) |
| `MaliBifrostGpuControlTest` | reset (soft, hard, never, protected mode), power on/off per domain, TMIX_8463, TTRX_921, cache clean, cycle counter, the "gpu" routine, three threads | yes |
| `MaliBifrostMmuTest` | both entry formats, the builder, setup values, MAIR rule, lock region, flush/enable/disable as exact writes, a hung MMU | yes |
| `MaliBifrostDescriptorTest` | generated tables, every encoding, bit packing bounds, the three kernel jobs byte for byte, truncation and bit flips | no |
| `MaliBifrostVmTest` | placement rule, layout, heap growth, out of memory at every allocation, PA width, binding and stealing, the fault handler (growth, already backed, fatal, bus error, dead window, quiet) | no |
| `MaliBifrostDeviceTest` | bring-up and its failures (out of memory at every allocation), chains that run, exact slot programming and chain flag, two chains per slot and the queue limit, job faults, heap growth, fatal MMU faults, soft stop and resubmission, the timeout and reset, a GPU deaf to stops, a failing reset (lost), context destruction with conditional hard stops, autosuspend, system suspend, interrupt-driven completion | single-threaded (KernelStubs) |
| `MaliBifrostDeviceThreadTest` | four submitting threads with heap faults, the housekeeping thread, deferred work, interrupts from the clock thread, autosuspend in between; with and without lines | yes |
| `MaliBifrostCountersTest` | the generated tables, the dump layout (sparse cores, several L2 slices, cores above bit 31), the reader's bounds (every truncation, bit flips), the exact enable / sample / disable sequences, ACE and non-coherent samples, GPU_ACTIVE following the jobs run, busy / owner / counter-set rules, a sample that never completes, the re-enable after a chain-timeout reset and after system suspend, a dead session, the session keeping the GPU awake, the owner's destruction, out of memory | single-threaded (KernelStubs) |
| `MaliBifrostCrashDumpTest` | the object layout byte for byte, the size limit, out of memory, every truncation and header bit flip, the register list (no write-only register read, nothing written), dumps taken by the device on a timeout (before the reset) and after a fatal MMU fault (with a grown heap chunk) | single-threaded |
| `MaliBifrostDispatchTest` | invocation fields and their 32-bit limit, a decode of many dispatches, vertex work, the job task split, the padded vertex count (exact values and its invariants), the sample-position buffer byte for byte, TLS/WLS sizes and the Local Storage descriptor, the hierarchy mask (levels table, shift, tile, heap fit) and the Tiler Heap / Tiler Context descriptors, refusals leaving descriptors untouched | no |
| `MaliBifrostFormatsTest` | the pixel format word bit for bit on v6 and v7, every graphics format (index, sRGB, sizes against the graphics interface), v7 orders and the AFBC split, capabilities from TEXTURE_FEATURES(0), every vertex format, the u-interleaved order (the document's bits, a bijection), linear / u-interleaved / AFBC (wide, tiled headers) / CRC layouts with exact numbers, row-stride alignment on both architectures, every refusal; Texture descriptors and surface arrays (cube arrays in both orders, a view of some levels and layers, multisampled arrays, 3D, AFBC flags and post swizzle, depth on v7), ASTC tags, Samplers and the 8.8 conversions against float arithmetic, truncated views | no |
| `MaliBifrostAttributesTest` | NPOT magic numbers checked as a divider over 32-bit inputs, plain / modulus / POT / NPOT / divisor-0 records and their indices, pointer alignment, first-index and base-instance offsets (both rules), terminator and untouched bytes past it, CONSTANT, texel-buffer and image records, every refusal and every short view | no |
| `MaliBifrostBlendTest` | every factor pair and operation the solver accepts evaluated against `src x S op dst x D` (colour and alpha), the common equations accepted and the impossible ones refused, the blend constant, and the descriptor: OFF, OPAQUE, FIXED_FUNCTION, targets without alpha, the DST_ALPHA rule, AU/PU and the v7 RGBA rule, register formats, constants, NeedsShader cases, invalid targets, short views writing nothing | no |
| `MaliBifrostTilerJobsTest` | draw modes on both architectures, the provoking vertex, the Primitive bit for bit and its round trip, refusals leaving bytes untouched, truncation and bit flips on the reader, Primitive Size, the compute / vertex / tiler / IDVS job layouts, the scoreboard (barriers, dependencies, the 4096 limit) and the fragment job header | no |
| `MaliBifrostFramebufferTest` | clear colours against host float arithmetic (UNORM rounding, sRGB table, dithered fractions, RGB565 / RGBA4 / RGB5A1 / RGB10A2, f16 / f32 / integer / normalized raw pixels, R11G11B10F against a search of every code), tile sizes worked by hand on G31 / G52 / G71 budgets (MSAA, eight targets, missing targets, doubling, downscaling), every CRC rule (valid, zero-fill, write-only with clean tiles and TSIX-2033, partial passes, several targets, AFBC superblocks, small tiles, v6's budget), the CRC clear colour against the hash, the descriptor bit for bit (parameters, ZS / S / CRC extension, linear, u-interleaved and AFBC targets, unused slots, 16x tie-break), the tagged pointer, the fragment job, every refusal and short view | no |
| `MaliBifrostRendererStateTest` | real programs compiled for G52, G76 and G71 taken into a `ShaderProgram` (attributes, FAU slots, flags) with every metadata refusal and bit flip and truncated TGSI, the code heap (alignment, the 16 MiB rule, a full heap, release), push uniforms (literals, constants, rows past the block, refusals), the Renderer State bit for bit on v6 and v7 (shader descriptor, properties and wait bits, early / late rules, depth bias, multisample and depth, stencil, preload with the uniform count, blend descriptors, every refusal), Draw / Viewport / Uniform Buffer with every alignment rule, the varying plan and records, the pass builder (chain walked in memory, tiler pointer, fragment job, no-draw pass, refusals, a full arena that rewinds) | no |
| `MaliBifrostGraphicsDeviceTest` | bring-up (out of memory at every allocation leaves nothing), buffers and images (pixel round trips in both byte orders, every refusal), shader modules and pipelines (every refusal, a pipeline with its own fragment program for three targets), passes run on the model (vertex and tiler on slot 1, fragment on slot 0) with every descriptor read back through the page tables (programs, attributes, push uniforms, viewport and scissor, framebuffer size and clear), indexed instanced draws, a 200-draw pass split in parts that load the targets with the pre-frame shader, a pass that does not clear, textures and samplers, present, and every submit failure (foreign or failed recordings, bad passes, bad draws, unsupported topology, a faulting chain and recovery) | single-threaded |
| `MaliBifrostPlatformTest` | the compatible table, bring-up order and undo at every step, resources left to the firmware, MediaTek power domains and system suspend, runtime clock and reset control, the node's lines and properties, the unit through `DriverRegistry`/`DriverHost` (start, probe, suspend, resume, stop, failures) | single-threaded |

`MaliBifrostDeviceThreadTest` and `MaliBifrostGpuControlTest` were also built with `-fsanitize=thread` (same sources and flags, output in `build/hosttmp/MaliBifrostTsan/`) and pass with no report (review, 2026-12-23). On real hardware look first at the boot-log line of the instance: its status reads
`running: Arm Mali-<model> MP<n> (Bifrost), interrupts|polled[, AArch64 page tables][, IO-coherent][, resources left to the firmware]`,
or `no power: <step> <status>` / `not started: <reason>`.

## Checklist

In bring-up order (document section 18). `[x]` done and tested, `[ ]` remaining, `[gap]` an open gap with its cause (above).

### Identification (document sections 1, 5, 16)

- [x] I1 register header generated from the Registers companion (`generate_registers.py --check`)
- [x] I2 descriptor header generated from the Descriptors companion (`generate_descriptors.py --check`): every structure with its v6
  and v7 layouts, every enumeration, the aggregates; the packer for the five field encodings
- [x] I3 GPU_ID decoding
- [x] I4 model table under both readings, per-chip model data
- [x] I5 errata table per revision
- [x] I6 feature registers in the order of section 7 step 7, defaults, refusal of unusable parts
- [x] I7 coherency choice
- [x] I8 derived values

### Platform resources (sections 4, 7)

- [x] R1 device-tree compatibles of section 1 with their quirks (Amlogic PWR_OVERRIDE1, Renesas/Allwinner runtime clock and reset,
  MediaTek named power domains, `sram` on MT8183, system-suspend clocks, AArch64 page tables forced on MT8188/MT8192/MT8370 and
  refused without AARCH64_MMU)
- [x] R2 bring-up order: power domains, reset released, core clock then `bus`/`bus_ace`, supplies, register window (16 KiB) through
  `driver_register_space`; undo on failure; NotFound/Unsupported left to the firmware
- [x] R3 the three interrupts by name (unnamed: job, mmu, gpu in order), polling when one is missing or refused, detach on stop
- [x] R4 kbase device-tree overrides read (`quirks_gpu`, `quirks-sc`, `quirks-tiler`, `quirks-mmu`, `idvs-group-size`) and `dma-coherent`

### Reset, power and caches (sections 5, 7, 15)

- [x] P1 reset
- [x] P2 configuration registers after every reset
- [x] P3 COHERENCY_ENABLE after every reset
- [x] P4 power on
- [x] P5 power off
- [x] P6 cache maintenance
- [x] P7 cycle counter
- [x] P8 runtime PM: 50 ms autosuspend (not while chains are queued or running, or the cycle counter is held), lines quiet, domains
  off, platform clocks/reset per SoC; resume with a full reset and reprogramming; address-space bindings forgotten
- [x] P9 system suspend and resume through `IDriverInstance::suspend`/`resume` (chains finish first; MediaTek clocks and supply)
- [gap] P10 DVFS (OPP table not readable through `IPlatformBus`: IR3)

### Interrupts (section 14)

- [x] Q1 "gpu" line fast routine
- [x] Q2 "job" line: fast routine masks and defers; completion loop with done/failed bits, CLEAR, JS_STATE, re-read; mask restored
- [x] Q3 "mmu" line: fast routine masks and defers; per-AS faults lowest first, bus errors, heap growth or disable, mask without the
  faulty address spaces
- [x] Q4 quiet and masked on runtime suspend, reset and stop; detached on stop

### Memory management (section 9)

- [x] M1 Mali LPAE format
- [x] M2 AArch64 4K format
- [x] M3 lock region and the flush sequence
- [x] M4 enable and disable an address space
- [x] M5 address-space binding: per-context page tables, lowest free, LRU stealing, re-enable after a fault
- [x] M6 GPU virtual address layout (32 MiB to 4 GiB, executable zone with the 16 MiB / 4 GiB rule, 2 MiB alignment for data),
  physical address width checked
- [x] M7 map and unmap with LOCK + FLUSH_PT on the bound address space (nothing when unbound or unpowered)
- [x] M8 fault handling and the growable heap (2 MiB chunks on translation faults, already-backed races, fatal otherwise)

### Job submission (section 10)

- [x] J1 job header and the Null, Write value and Cache flush payloads
- [x] J2 slot programming through `_NEXT` (AS, THREAD_PRI 8, start/end flush, flush reduction with LATEST_FLUSH_ID, chain flag),
  two chains per slot with disambiguation
- [x] J3 completion loop
- [x] J4 failure classification (fault codes, TERMINATED, NOT_STARTED with error, TMIX_8438)
- [x] J5 soft and hard stop, conditional hard stops by chain flag
- [x] J6 500 ms timeout and reset recovery (late interrupt check, soft-stop and quiesce, reset, resubmission of the innocent chains)
- [x] J7 a `FenceTimeline` per slot, signalled in order, with the failure reason of the last 32 failures (the `IGraphicsDevice`
  submission API is part of D14)

### Rendering and compute (section 11)

- [x] D1 invocation encoding (compute and vertex work), the padded per-instance vertex count
- [x] D2 attribute buffers and instancing (1D, 1D Modulus by p, POT and NPOT divisors with the magic numbers and continuation, 64-byte pointers,
  first-index and base-instance offsets, the zero terminator, CONSTANT for unbound inputs, texel-buffer and image records)
- [x] D3 tiler jobs and IDVS (compute, vertex, tiler and IDVS job payloads, Primitive and Primitive Size, dependency scoreboard)
- [x] D4 tiler context and heap, hierarchy mask
- [x] D5 framebuffer descriptor (tile size, tile-buffer offsets, CRC / empty tiles, ZS/CRC extension, render targets, clear colours, fragment job)
- [x] D6 sample positions (the buffer and the pattern per sample count)
- [x] D7 thread-local and workgroup-local storage (sizes and the Local Storage descriptor)
- [x] D8 pixel formats (format word on v6 and v7, every graphics image and vertex format, tile-buffer forms, AFBC order split, capabilities with
  TEXTURE_FEATURES(0))
- [x] D9 image layouts (linear, u-interleaved 16 x 16 order, sparse AFBC 16 x 16 / 32 x 8 with tiled headers, CRC buffer, imported row strides)
- [x] D10 textures and samplers (Texture descriptor, surface arrays in both orders, AFBC flags and the v7 order split, ASTC tags, Sampler with
  8.8 LODs, flipped compare, anisotropy, border pre-swizzle)
- [x] D11 blending through the fixed-function unit (OFF, OPAQUE, FIXED_FUNCTION, the equation solver, conversion, constant, load destination)
- [gap] D11s blend shaders (no Bifrost blend-shader generator in MaliIsa: IR5) for what the fixed-function unit cannot do (Min/Max, dual source, colour source-alpha-saturate, two constants,
  blending or masked writes of non-blendable formats): `write_blend` reports `BlendMode::NeedsShader` and such pipelines are refused
- [x] D12 renderer state and job assembly
- [x] D13 shaders compiled through MaliIsa's Bifrost back end
- [x] D14 `IGraphicsDevice` (buffers, draw, present, submission; compute and the other unoffered features are listed in the gaps; host build only: IR4)

### Counters, protected mode, diagnostics (section 15)

- [x] C1 counter enable, sample, clear, disable, and the re-enable after a reset
- [x] C2 dump layout per block (generated from the Counters companion; fls-based shader blocks)
- [x] C3 counter interface for user mode: `counters_enable` / `counters_dump` / `counters_disable` with the PERFCNT_ENABLE / PERFCNT_DUMP
  semantics of section 17 (one session, owner, counter sets 0 and 1, state flags); the ioctls themselves are IR1
- [gap] X1 protected mode
- [x] X2 crash dump (registers of every block on a chain timeout and a fatal MMU fault, panfrost format 1.0)

### Unit integration

- [x] U1 `DriverDescription` registration (`mali-bifrost`, the compatibles of R1, `DriverKind::Gpu`)
- [x] U2 `IGpuProbe` (name from the model and core count, status, start, resume, VRAM 0, temperature -1: no sensor of its own)
- [x] U3 `shader_backend()` returning MaliIsa's Bifrost back end
- [x] U4 `graphics_device()` (host build; the AArch64 image needs IR4)
- [gap] U5 the Linux panfrost user interface (IR1)
