# Arm Mali Midgard (T600 to T880, architecture v4 and v5)

This document describes the Arm Mali "Midgard" GPUs as a driver sees them: how a chip is identified, its register window, how it
is reset and powered, the job manager that runs chains of job descriptors from memory, the MMU and its page-table format, the
descriptors that make up a draw, a compute dispatch and a render pass (tiler context, polygon list, framebuffer descriptors), the
texture and surface layouts (u-interleaved tiling, AFBC), the interrupts, the recovery paths and the per-chip quirks. Midgard has no
firmware and no display engine; the job manager is programmed directly through MMIO and every piece of work is a linked list of
descriptors in GPU-visible memory.

The Midgard shader instruction set (the VLIW bundles that the shader cores execute, blend shaders included) is described in
[MaliShaderIsa.md](MaliShaderIsa.md). The register-level interface of the GPU control, job and MMU blocks is shared with Bifrost,
whose job-manager parts are described in [MaliBifrost.md](MaliBifrost.md); [MaliValhallJm.md](MaliValhallJm.md) and
[MaliValhallCsf.md](MaliValhallCsf.md) cover the later generations, and [MaliUtgard.md](MaliUtgard.md) the earlier, unrelated
Mali-400 family. The Ethos-U NPU is in [EthosU.md](EthosU.md).

Companion files (generated tables):

- [MaliMidgard.Registers.md](MaliMidgard.Registers.md): the full register map (GPU control, job slots, MMU address spaces) with field
  layouts, command values, the exception-code table, the errata table per model and revision, and the feature flags per model.
- [MaliMidgard.Descriptors.md](MaliMidgard.Descriptors.md): every enum and every in-memory descriptor (job header, job payloads,
  draw, renderer state, attributes, textures, samplers, framebuffer descriptors, render targets, tiler context) with word and bit
  positions, for v4 and v5.
- [MaliMidgard.Formats.md](MaliMidgard.Formats.md): the 22-bit pixel format word, the format/swizzle per API format and which uses
  (vertex, texture, render target, depth) each supports, and the blendable render-target formats.
- [MaliMidgard.Counters.md](MaliMidgard.Counters.md): the performance-counter dump format (block order on v4 and v5, block
  header, enable-mask granularity) and the counter names and positions inside each block for every Midgard product (T600, T620,
  T720, T760, T820, T830, T860, T880), with Arm's and Mesa's names side by side.
- [MaliMidgard.Errata.md](MaliMidgard.Errata.md): Arm's own revision table (every known GPU_ID of every Midgard product), the
  issues listed for each revision and the feature flags per product, from Arm's kernel driver.

## 1. Scope and identification

### 1.1 Chips

Midgard spans two architecture revisions. Version 4 ("v4") is the first generation; version 5 ("v5") adds multiple render
targets, AFBC, ASTC, job-chain disambiguation and a larger tile buffer.

| Marketing name | Product id (GPU_ID[31:16]) | Arch | Tile buffer colour / depth (bytes) | Hierarchical tiling | Max MSAA | Device-tree compatible |
|---|---|---|---|---|---|---|
| Mali-T604, T600 | 0x6956 (handled as 0x0600) | v4 | 4096 / 4096 | yes | 4x | `arm,mali-t604` |
| Mali-T622, T624, T628 | 0x0620 | v4 | 4096 / 4096 | yes | 8x | `arm,mali-t624`, `arm,mali-t628` |
| Mali-T720 | 0x0720 | v4 | 4096 / 4096 | no (flat) | 4x | `arm,mali-t720` |
| Mali-T760 | 0x0750 | v5 | 8192 / 8192 | yes | 8x/16x | `arm,mali-t760` |
| Mali-T820 | 0x0820 | v5 | 8192 / 8192 | no (flat) | 4x | `arm,mali-t820`, `amlogic,meson-gxm-mali` |
| Mali-T830 | 0x0830 | v5 | 8192 / 8192 | no (flat) | 4x | `arm,mali-t830` |
| Mali-T860 | 0x0860 | v5 | 8192 / 8192 | yes | 8x/16x | `arm,mali-t860` |
| Mali-T880 | 0x0880 | v5 | 8192 / 8192 | yes | 8x/16x | `arm,mali-t880` |

Notes:

- The T760 reports product id 0x0750, not 0x0760.
- The T600/T604 reports the legacy id 0x6956; treat it as 0x0600 before any table lookup.
- "Max MSAA" 4x means the part supports at most 4 samples per pixel. The other v4 part (T620) accepts 8 samples; the other v5
  parts accept 8 and 16 (the 16x sample grid exists only on v5). A T760 before r1p0 (GPU_ID[15:12] = 0) is limited to 8 samples:
  16x MSAA does not work correctly there. Two samples per pixel are never offered on Midgard. Whether a given count fits also
  depends on the tile-buffer bytes of the format (11.8).
- None of the Midgard parts supports anisotropic filtering.
- The number of shader cores (1 to 16) varies per SoC integration; read it from SHADER_PRESENT. Some configurations have two
  core groups, each with its own L2 slice (L2_PRESENT has two bits); see 15.1 for how that limits the usable cores.

### 1.2 GPU_ID decoding

GPU_ID (offset 0x0000) splits as follows:

| Bits | Field | Meaning |
|---|---|---|
| [31:16] | Product id | Table above |
| [15:12] | Major revision | rN |
| [11:4] | Minor revision | pN |
| [3:0] | Status | Release status (0 for production parts; 1 marks the T600 "r0p0_15dev0" engineering sample) |

The revision used to look up errata is GPU_ID[15:0], read as `(major << 12) | (minor << 4) | status`. The errata of a part are the
union of the set common to all models (issue 9435), the model's base set and at most one revision set. To pick the revision set,
walk the model's revision list (Registers companion, "Errata sets per model and revision") in order: an entry whose stored
revision equals GPU_ID[15:0] wins at once; otherwise every entry whose stored revision equals GPU_ID[15:0] with the status nibble
cleared becomes the candidate, the last such entry winning. An entry stored with a non-zero status (T600 r0p0_15dev0, 0x0001) can
therefore only match exactly. If no entry matches, only the common and base sets apply. A product id that is not in the table is
not a Midgard part: refuse to bind.

That is the rule of the mainline Linux driver. Arm's own driver (kbase r18p0, 2.) instead requires an exact match of the whole
32-bit GPU_ID against its revision table and refuses a Midgard part whose revision is not listed; it knows 34 revisions, listed
with their issue sets in [MaliMidgard.Errata.md](MaliMidgard.Errata.md). The two tables disagree on one entry: Arm's table
gives T760 r0p1_50rel0 status 9 (GPU_ID 0x07500019), while mainline stores it with status 0, the same value as r0p1, so in
mainline only a T760 r0p1 with a non-zero status that has no exact entry reaches it. Arm's T760 r0p0 to r0p3 parts all carry
status 1. A new driver should match exactly against Arm's table first and fall back to the mainline rule for unknown
revisions.

Product ids with any bit of 0xF000 set belong to Bifrost and later (their architecture is in bits [15:12]); for those, compare
only the bits in 0xF00F. All Midgard ids have [15:12] = 0, so this never applies here, but a driver that shares code with Bifrost
must apply the rule.

### 1.3 Architecture version

The architecture is not stored in a register on Midgard. Derive it from the product id: 0x0600, 0x0620 and 0x0720 are v4;
0x0750, 0x0820, 0x0830, 0x0860 and 0x0880 are v5. The differences that matter to a driver:

| Area | v4 (T600, T620, T720) | v5 (T760, T820, T830, T860, T880) |
|---|---|---|
| Framebuffer descriptor | Single-target (SFBD), fixed 16x16 tiles, one colour target | Multiple-target (MFBD), variable tile size, up to 8 render targets, ZS/CRC extension, tagged pointer |
| Fragment job payload | 16 bytes | 32 bytes, optional tile-enable map |
| Blend state | One blend equation and constant inside the renderer state | One 16-byte blend descriptor per render target after the renderer state |
| AFBC | Not available | Textures and render targets |
| ASTC | Not available | Format values 20 to 23 |
| Job-chain disambiguation | No: stop commands cannot pick one of the two chains of a slot, so the reference queues only one chain per slot | Yes: JOB_CHAIN_FLAG and stop commands 4 to 7; the reference queues two chains per slot (current and NEXT) |
| Compute job | Has an 8-byte padding section at byte 184 | No padding section |
| Tile buffer | 4 KiB colour and 4 KiB depth, used whole | 8 KiB colour and 8 KiB depth; half is the normal budget so tiles can be double-buffered |
| Colour writeback formats | Raw formats named by channel count and width | Raw formats named by size (RAW8 to RAW2048) |

## 2. Sources

Linux (commit 21eda3ea, 7.4-rc7):

- `drivers/gpu/drm/panfrost/panfrost_regs.h`: register offsets and fields.
- `drivers/gpu/drm/panfrost/panfrost_gpu.c`: model table, feature probing, reset, quirk registers, power sequencing, cycle counter.
- `drivers/gpu/drm/panfrost/panfrost_features.h`, `panfrost_issues.h`: feature flags and errata per model.
- `drivers/gpu/drm/panfrost/panfrost_job.c`: job slot programming, interrupts, stopping and reset.
- `drivers/gpu/drm/panfrost/panfrost_mmu.c`: address-space programming, lock regions, TLB maintenance, heap growth on fault.
- `drivers/gpu/drm/panfrost/panfrost_device.c`, `panfrost_device.h`, `panfrost_drv.c`: bring-up order, exception names, DT matching,
  ioctls, runtime power management.
- `drivers/gpu/drm/panfrost/panfrost_perfcnt.c`, `panfrost_devfreq.c`: performance counters, frequency scaling.
- `drivers/iommu/io-pgtable-arm.c`: the Mali LPAE page-table format.
- `include/uapi/drm/panfrost_drm.h`: the kernel-to-user interface.

Mesa (commit 3a97c266, 27.0.0-devel):

- `src/panfrost/genxml/v4.xml`, `v5.xml`, `common.xml`: descriptor and enum definitions (source of the Descriptors companion).
- `src/panfrost/model/pan_model.c`, `pan_model.h`: per-product tile-buffer sizes and quirks.
- `src/panfrost/lib/pan_props.c`, `pan_props.h`, `lib/kmod/panfrost_kmod.c`: decoding of the feature registers.
- `src/panfrost/lib/pan_jc.h`: job-chain construction and dependency rules.
- `src/panfrost/lib/pan_tiler.c`, `pan_encoder.h`, `pan_scratch.c`: polygon-list sizing, hierarchy masks, invocation packing,
  instancing divisors, stack sizes.
- `src/panfrost/lib/pan_desc.c`, `pan_desc.h`: framebuffer descriptors, tile-size selection, fragment job payload, local storage.
- `src/panfrost/lib/pan_texture.c`, `pan_layout.c`, `pan_mod.c`, `pan_afbc.h`, `src/panfrost/shared/pan_tiling.c`: texture
  descriptors, surface layout, u-interleaved tiling, AFBC.
- `src/panfrost/lib/pan_format.c`, `pan_format.h`: pixel formats (source of the Formats companion).
- `src/panfrost/lib/pan_blend.c`, `pan_shader.h`: fixed-function blending, shader pointers in the renderer state.
- `src/gallium/drivers/panfrost/pan_jm.c`, `pan_cmdstream.c`, `pan_device.c`, `pan_screen.c`, `pan_resource.c`: how the
  descriptors are combined into batches, per-model limits (MSAA, depth formats), the v5 tile-enable map.
- `src/panfrost/compiler/midgard/midgard_quirks.h`: shader-compiler quirks per product id.
- `src/panfrost/perf/database/hardwarelayout/Mali-T720.xml`, `Mali-T760.xml`, `Mali-T830.xml`, `Mali-T880.xml`, `meson.build`,
  `lib/kmod/panfrost_kmod.c`: performance-counter names and block layout (source of the Counters companion).
- `include/drm-uapi/drm_fourcc.h`: AFBC modifier bits (solid colour, split, wide blocks).

Linux device trees (same commit): `arch/arm/boot/dts/samsung/exynos5250.dtsi`, `exynos5420.dtsi`,
`arch/arm/boot/dts/rockchip/rk3288.dtsi`, `arch/arm64/boot/dts/arm/juno-base.dtsi`, `arch/arm64/boot/dts/exynos/exynos5433.dtsi`,
`exynos7.dtsi`, `exynos7870.dtsi`, `arch/arm64/boot/dts/amlogic/meson-gxm.dtsi`, `arch/arm64/boot/dts/allwinner/sun50i-h6.dtsi`,
`arch/arm64/boot/dts/rockchip/rk3399-base.dtsi`: the interrupt wiring of every Midgard integration in mainline (section 4).

Arm's own kernel driver for Midgard, "kbase", release r18p0-01rel0, as shipped in the Rockchip vendor kernel
(`rockchip-linux/drivers/gpu/arm/midgard`). Facts taken from it are marked "kbase" where they appear:

- `mali_midg_regmap.h`: register offsets and fields that panfrost does not define (TEXTURE_FEATURES, JSn_FEATURES, GPU_STATUS,
  JOB_IRQ_JS_STATE, JOB_IRQ_THROTTLE, JS_XAFFINITY(_NEXT), AS_TRANSTAB modes, AS_MEMATTR values, L2_MMU_CONFIG, PRFCNT modes).
- `mali_kbase_gpuprops.c`, `mali_kbase_gpuprops_types.h`: decoding of L2_FEATURES, TILER_FEATURES, MEM_FEATURES, THREAD_FEATURES,
  core groups, the 24-bit program counter.
- `mali_kbase_hw.c`, `mali_base_hwconfig_issues.h`, `mali_base_hwconfig_features.h`, `mali_kbase_gpu_id.h`: revision table,
  issue and feature sets (source of the Errata companion).
- `backend/gpu/mali_kbase_pm_driver.c`, `mali_kbase_config_defaults.h`: reset, quirk registers, bus limits, timeouts.
- `backend/gpu/mali_kbase_jm_hw.c`, `mali_kbase_jm_rb.c`, `mali_kbase_js_affinity.c`, `mali_kbase_js_backend.c`: job slots,
  interrupt counting, core-group affinity, stop and reset paths and their errata workarounds.
- `backend/gpu/mali_kbase_mmu_hw_direct.c`, `mali_kbase_mmu.c`, `mali_kbase_mmu_mode_lpae.c`: address-space commands, fault
  handling, LPAE entries.
- `mali_kbase_core_linux.c`, `mali_kbase_mem.c`, `mali_kbase_mem.h`: GPU address placement, shader-code alignment, VA width.
- `mali_kbase_replay.c`: the tiler-context fields and the job rewriting used for errata 11020 and 11024.
- `mali_kbase_vinstr.c`, `mali_kbase_gator_api.c`, `mali_kbase_gator_hwcnt_names.h`: performance-counter dump layout and counter
  names (Counters companion).
- `platform/rk/mali_kbase_config_rk.c`: the Rockchip power-up order.

Arm kbase for Bifrost from the same tree (`rockchip-linux/drivers/gpu/arm/bifrost`: `hw_access/mali_kbase_hw_access_regmap.h`,
`hw_access/regmap/mali_kbase_regmap_jm_macros.h`, `hwcnt/mali_kbase_hwcnt_gpu.c`): the same registers under their later names, used where the Midgard release says nothing (GPU_STATUS
bits 6 and 8, the performance-counter enable granularity).

## 3. Hardware overview

A Midgard GPU is a set of blocks behind one register window and one or three interrupt lines:

- **GPU control**: identification and feature registers, reset, cache maintenance, the power controller for shader cores, the
  tiler and the L2 slices, performance counters, cycle counter and timestamp.
- **Job manager (JM)**: three job slots. Each slot runs one chain of jobs at a time and can hold a second chain queued in its NEXT
  registers. Slot 0 runs fragment jobs, slot 1 runs vertex, tiler and compute jobs, slot 2 is a second compute slot that the
  reference driver does not use. A job chain is a singly linked list of job descriptors in GPU memory; each job has an index
  and up to two dependencies on earlier jobs of the same chain.
- **Shader cores**: 1 to 16 identical cores (SHADER_PRESENT bitmap, possibly sparse). Each runs vertex, compute and fragment
  threads. A core contains the arithmetic pipes, the load/store pipe, the texture pipe and the tile buffer. Fragment work is done
  one screen tile at a time in the on-chip tile buffer, which is written back to memory at the end of the tile.
- **Tiler**: one unit (TILER_PRESENT). For each tiler job it reads the transformed vertex positions written by the preceding vertex
  job, assembles primitives, culls them and bins them into a polygon list (per-tile lists of primitives), optionally at several
  bin sizes (hierarchical tiling). Fragment jobs then walk the polygon list tile by tile.
- **L2 cache**: one or more slices (L2_PRESENT, one per core group). All GPU memory traffic goes through it.
- **MMU**: translates GPU virtual addresses for every block through up to eight address spaces (AS_PRESENT), each with its own
  page table in the Mali LPAE format. Every job chain runs in one address space selected by JS_CONFIG.

The flow of one render pass:

1. A **vertex job** (type 5) runs the vertex shader once per vertex and instance and writes the varyings, including the position,
   to buffers described by attribute-buffer records.
2. A **tiler job** (type 7) depends on the vertex job; it reads positions, assembles and bins primitives into the polygon list
   named by the framebuffer descriptor's tiler context.
3. A **fragment job** (type 9), submitted later in slot 0, names a framebuffer descriptor. For every tile in its bounding box it
   reads the polygon list, rasterises, runs the fragment shader described by each draw's renderer state, blends in the tile buffer
   and writes the tile out to the colour/depth/stencil surfaces.

Compute dispatches are compute jobs (type 4) in slot 1. Write-value jobs (type 2) store a constant, the cycle counter or a
timestamp to memory and are used to zero the polygon-list header. Cache-flush jobs (type 3) exist in the descriptor set but are not
used by the reference driver on Midgard.

## 4. Bus resources

- **MMIO**: one region, the first memory resource of the device-tree node. All registers lie below 0x4000; 16 KiB is enough (the
  per-AS block for AS 7 ends at 0x25FF, the per-slot block for slot 2 at 0x197F, the implementation registers at 0x0F0F).
- **Interrupts**: three lines, named in the device tree "job", "mmu" and "gpu". Each stays asserted while its STATUS register
  (RAWSTAT AND MASK) is non-zero. Every Midgard node in the mainline device trees (Exynos 5250, 5420, 5433, 7 and 7870, RK3288,
  RK3399, Juno, Meson GXM, Allwinner H6) wires the three as separate GIC SPIs with trigger type level-high, and none shares a
  line with another device or with each other. The panfrost and kbase drivers both request the lines as shareable, so a handler
  must return "not mine" when its block's STATUS reads 0, and must also ignore its line while the GPU is suspended (registers may
  not be readable then).
- **Clocks**: the core clock (the first, unnamed clock of the node), and optionally "bus" and "bus_ace" (both are simply enabled
  with the core clock). Frequency scaling acts on the core clock.
- **Regulators**: "mali" (GPU supply) for every Midgard compatible. (The two-supply "mali" + "sram" and multi-domain MediaTek
  bindings of the same Linux driver belong to Bifrost parts, not to Midgard.) The reference enables the supply after the clocks
  and after frequency-scaling setup; when the device tree has an operating-point table, the OPP layer drives the regulator instead.
  It must be on before the first register access.
- **Resets**: an optional array of reset lines; deassert all of them before touching registers.
- **Power domains**: zero or one for the Midgard compatibles (`arm,mali-t604` ... `arm,mali-t880`, `amlogic,meson-gxm-mali`); it
  must be on while the GPU is in use.
- **DMA**: the GPU masters memory through its MMU. The physical address width is MMU_FEATURES[15:8] bits; use it as the DMA mask.
  If the device tree marks the device `dma-coherent`, table walks and accesses snoop the CPU caches (ACE-Lite), otherwise all
  shared memory must be write-combined or explicitly cleaned.

## 5. Register reference

All registers are 32 bits, little-endian, at the offsets below from the start of the window; the full table with every field is in
[MaliMidgard.Registers.md](MaliMidgard.Registers.md). Summary of the register blocks:

| Range | Block | Contents |
|---|---|---|
| 0x0000-0x00FF | GPU control | GPU_ID, feature registers, GPU interrupt, GPU_COMMAND, fault status, power key, performance counters, cycle counter, timestamp, thread limits, texture and job-slot features |
| 0x0100-0x026F | Power control | PRESENT, READY, PWRON, PWROFF, PWRTRANS, PWRACTIVE bitmaps for shader cores (0x100 + n), tiler (0x110 + n) and L2 (0x120 + n) |
| 0x0F00-0x0F0F | Implementation configuration | JM_CONFIG, SHADER_CONFIG, TILER_CONFIG, L2_MMU_CONFIG |
| 0x1000-0x1017 | Job control | Job interrupt RAWSTAT/CLEAR/MASK/STATUS, JS_STATE, THROTTLE |
| 0x1800 + 0x80 n | Job slot n (n = 0..2) | HEAD, TAIL, AFFINITY, CONFIG, COMMAND, STATUS, and the *_NEXT copies |
| 0x2000-0x200F | MMU control | MMU interrupt RAWSTAT/CLEAR/MASK/STATUS |
| 0x2400 + 0x40 n | Address space n (n = 0..7) | TRANSTAB, MEMATTR, LOCKADDR, COMMAND, FAULTSTATUS, FAULTADDRESS, STATUS |

The power-control bitmaps are 64-bit (LO at the base offset, HI at +4) and all follow the same scheme:

| Block | PRESENT (RO) | READY (RO) | PWRON (WO) | PWROFF (WO) | PWRTRANS (RO) | PWRACTIVE (RO) |
|---|---|---|---|---|---|---|
| Shader cores | 0x100 | 0x140 | 0x180 | 0x1C0 | 0x200 | 0x240 |
| Tiler | 0x110 | 0x150 | 0x190 | 0x1D0 | 0x210 | 0x250 |
| L2 | 0x120 | 0x160 | 0x1A0 | 0x1E0 | 0x220 | 0x260 |

A bit in PWRON/PWROFF requests that unit's transition; PWRTRANS shows units still changing; READY shows units powered.

Registers that exist only on later generations and must not be relied on for Midgard: AFBC_FEATURES (0x04C), COHERENCY_FEATURES
and COHERENCY_ENABLE (0x300, 0x304), THREAD_TLS_ALLOC (0x310), the core-stack bitmaps (0xE00-0xE4F), AS_TRANSCFG and AS_FAULTEXTRA
(AS + 0x30 to + 0x3F), JS_FLUSH_ID_NEXT and LATEST_FLUSH_ID (flush reduction). Treat Midgard as having COHERENCY_FEATURES =
bit 0 (ACE-Lite only), no flush reduction, no TLS-allocation limit (use THREAD_MAX_THREADS), AFBC present exactly on v5.

### 5.1 Feature registers a driver decodes

| Register | Decoding |
|---|---|
| L2_FEATURES (0x004) | Line size = 1 << bits [7:0] bytes, associativity = bits [15:8], cache size = 1 << bits [23:16] bytes, external bus width = 1 << bits [31:24] bits (kbase; Mesa reads the bus width from [27:24]) |
| TILER_FEATURES (0x00C) | Bin size = 1 << bits [5:0] bytes (kbase; Mesa masks [4:0]); maximum hierarchy levels = bits [11:8] |
| MEM_FEATURES (0x010) | L2 slices = bits [11:8] + 1 (T760 and later; earlier parts read 0); bit 0 (kbase GROUPS_L2_COHERENT) = the cores of one L2 slice are coherent through it, otherwise each core is coherent only with itself (15.1) |
| MMU_FEATURES (0x014) | VA bits = bits [7:0]; PA bits = bits [15:8] |
| THREAD_MAX_THREADS (0x0A0) | Threads per core; 0 means 256 |
| THREAD_MAX_WORKGROUP_SIZE (0x0A4) | Largest workgroup; 0 means the threads-per-core value above |
| THREAD_MAX_BARRIER_SIZE (0x0A8) | Largest barrier group |
| THREAD_FEATURES (0x0AC) | kbase: work registers per core = bits [15:0] (0 means 1024), max tasks per core = bits [23:16] (0 means 4), thread-group split = bits [29:24] (0 means 10), implementation technology = bits [31:30] (1 silicon, 2 FPGA, 3 software model). Mesa instead reads tasks per core from bits [31:24] (the later CSF layout) and treats 0 as 1, and when bits [15:0] read 0 it assumes 4 x THREAD_MAX_THREADS registers per core on v4/v5. Follow kbase, whose layout is the job-manager one |
| TEXTURE_FEATURES_0..2 (0x0B0-0x0B8) | Bit n of register k = Format enum value 32k + n can be sampled (kbase); Mesa uses register 0 to gate the compressed formats (ETC2, BC, ASTC). TEXTURE_FEATURES_3 is a Bifrost register (texture orders) that the Midgard kbase does not read |
| JSn_FEATURES (0x0C0 + 4n) | Bit t set = slot n accepts job type t (1 null, 2 write value, 3 cache flush, 4 compute, 5 vertex, 6 geometry, 7 tiler, 8 fused, 9 fragment; kbase) |
| SHADER_PRESENT (0x100) | Core count = popcount; core-id range = index of the highest set bit + 1 |
| L2_PRESENT (0x120) | Number of core groups = popcount |

Threads that fit on a core depend on the shader's register count: a Midgard shader uses 4, 8 or 16 work registers (round the
count up to a power of two, at least 4). Threads per core = min(THREAD_MAX_THREADS, registers per core / that rounded count).

## 6. Access patterns

- **Direct MMIO only.** Every register is reached with a plain aligned 32-bit load or store; there are no index/data pairs, no
  mailbox and no firmware in between. Both panfrost and Arm's kbase use only 32-bit accesses; no source describes what a byte or
  16-bit access does, so never issue one (section 19).
- **Powered state.** The register window is readable as soon as the clocks, regulators and power domains are on and the resets are
  deasserted. The shader cores, tiler and L2 power up separately through the power controller (section 7); jobs and MMU commands
  need the L2 powered (MMU commands are only issued while the device is runtime-active).
- **64-bit registers.** Counters and addresses are split in LO/HI halves. Write LO then HI for addresses, as panfrost and kbase both
  do (the halves only take effect at the following command write: START, UPDATE, PRFCNT_SAMPLE); no source says whether the
  other order would work. For the free-running CYCLE_COUNT and TIMESTAMP read HI, then LO, then HI again, and repeat if the two HI reads
  differ.
- **Interrupt acknowledge.** Write the bits to clear into the block's CLEAR register; RAWSTAT shows unmasked state, STATUS shows
  RAWSTAT AND MASK. Writing a 0 bit has no effect.
- **Polling.** Every wait has a time limit. The reference limits, which a new driver can reuse:

| Wait | Condition | Poll step | Limit |
|---|---|---|---|
| Soft reset done | GPU_IRQ_RAWSTAT bit 8 set | 10 us | 10 ms |
| Hard reset done (fallback) | GPU_IRQ_RAWSTAT bit 8 set | 100 us | 10 ms |
| L2 power-up | L2_READY_LO equals the requested mask | 10 us | 20 ms |
| Shader cores power-up | SHADER_READY_LO equals the requested mask | 10 us | 20 ms |
| Tiler power-up | TILER_READY_LO equals TILER_PRESENT_LO | 10 us | 1 ms |
| Shader/tiler/L2 power-down | the block's PWRTRANS_LO reads 0 | 1 us | 2 ms each |
| AS command done | AS_STATUS bit 0 (AS_ACTIVE) reads 0 | 10 us | 100 ms |
| Job slots drained before reset | JOB_IRQ_JS_STATE has no active bit (ignoring slots with a pending RAWSTAT bit) | 10 us | 10 ms |
| Performance-counter cache clean | CLEAN_CACHES_COMPLETED interrupt | interrupt | 1 s |
| Job execution watchdog | chain did not complete | timer | 500 ms per job |

- **Ordering with memory.** Descriptors, page tables and shader binaries written by the CPU must be visible to the GPU before the
  register write that makes the GPU use them: for non-coherent integrations, write-combined mappings plus a write barrier, or a cache
  clean of the written lines; then the MMIO write. Page-table entries in particular must be visible before AS_TRANSTAB is written
  and before an AS flush that should pick them up.
- **Locking.** Each job slot's NEXT registers form one unit: write HEAD_NEXT, AFFINITY_NEXT, CONFIG_NEXT and only then
  COMMAND_NEXT = START, under one lock per device. Each address space's LOCKADDR/COMMAND/STATUS sequence is likewise one unit and
  must not interleave with another command on the same AS.

## 7. Initialization

Bring-up order for one device:

1. Attach and enable the power domains, deassert the resets, enable the core clock and the optional "bus" and "bus_ace" clocks,
   set up the operating points, then enable the "mali" (and if present "sram") regulators. This is the panfrost order. Arm's
   Rockchip platform code (kbase `platform/rk/mali_kbase_config_rk.c`) instead enables the clock, then the regulator, and only
   then the power domain (through runtime power management), and notes that the GPU supply must be on before the power domain.
   Both orders work on their boards; the order the GPU itself requires is not documented beyond "supply before domain".
2. Map the register window.
3. **Soft reset** the GPU:
   1. Write GPU_IRQ_MASK = 0.
   2. Write GPU_IRQ_CLEAR = 0x100 (RESET_COMPLETED).
   3. Write GPU_COMMAND = 0x01 (SOFT_RESET).
   4. Poll GPU_IRQ_RAWSTAT bit 8 (10 us step, 10 ms limit).
   5. If it did not set: write GPU_COMMAND = 0x02 (HARD_RESET) and poll bit 8 again (100 us step, 10 ms). If that also fails, the
      device is unusable.
   (kbase does the same with the interrupt instead of polling: it unmasks only RESET_COMPLETED, waits up to 500 ms for the
   interrupt, and if RAWSTAT bit 8 is set but no interrupt arrived it stops with "interrupt not reaching the CPU", a useful
   check of the interrupt wiring; only if bit 8 is clear does it fall back to HARD_RESET, again with 500 ms.)
   6. Write GPU_IRQ_CLEAR = 0x00030781 (every GPU interrupt bit).
   7. Write GPU_IRQ_MASK = 0x00030081: GPU_FAULT (bit 0), MULTIPLE_GPU_FAULTS (bit 7), PRFCNT_SAMPLE_COMPLETED (bit 16) and
      CLEAN_CACHES_COMPLETED (bit 17). Reset and power-change interrupts are polled, not taken.
4. **Read the identification and feature registers** in this order: L2_FEATURES, CORE_FEATURES, TILER_FEATURES, MEM_FEATURES,
   MMU_FEATURES, THREAD_FEATURES, THREAD_MAX_THREADS, THREAD_MAX_WORKGROUP_SIZE, THREAD_MAX_BARRIER_SIZE, TEXTURE_FEATURES_0..3,
   AS_PRESENT, JS_PRESENT, JSn_FEATURES for each present slot, SHADER/TILER/L2 PRESENT (LO and HI), GPU_ID. Do not read
   COHERENCY_FEATURES on Midgard; take it as 0x1 (ACE-Lite only). Look up the product id and revision (1.2); refuse unknown ids.
5. Set the DMA mask to MMU_FEATURES[15:8] bits. Select the coherency mode: if the integration is DMA-coherent, ACE-Lite; otherwise
   none (all sharing is explicit). Midgard has no COHERENCY_ENABLE register to program.
6. Compute the core mask (section 15.1): all of SHADER_PRESENT if there is one core group, otherwise only the cores of the first
   core group.
7. **Apply the quirk registers** (section 16), in this order:
   1. SHADER_CONFIG: build the value from the errata; write it only if it is non-zero.
   2. TILER_CONFIG: read it, set bit 0 if erratum T76X_3953 applies, write it back (always written).
   3. JM_CONFIG: on T860/T880 with GPU_ID[15:0] >= 0x2000, write 0x000001F8; otherwise leave it.
   (kbase writes all four registers after every reset: SHADER_CONFIG and JM_CONFIG with the value it read when no rule applies,
   and L2_MMU_CONFIG with its two AXI ID limit fields set to the platform's limits, 0 = no limit by default, and
   ALLOW_SNOOP_DISPARITY when the GPU is fully ACE coherent. The result equals panfrost's except where a platform sets a bus
   limit; see the Registers companion.)
   4. Last, on the Amlogic Meson GXM integration (T820, `amlogic,meson-gxm-mali`): write PWR_KEY = 0x2968A819, then
      PWR_OVERRIDE1 = 0x00200FFF (bits [11:0] and bit 21 set; the bits are undocumented).
8. **Power up**, in this order (each write is to the _LO half; Midgard has at most 16 cores):
   1. Write L2_PWRON_LO = L2_PRESENT_LO AND core-group mask; poll L2_READY_LO until equal (20 ms).
   2. Write SHADER_PWRON_LO = SHADER_PRESENT_LO AND core mask; poll SHADER_READY_LO until equal (20 ms).
   3. Write TILER_PWRON_LO = TILER_PRESENT_LO; poll TILER_READY_LO until equal (1 ms).
   A timeout here is reported but the reference continues; a robust driver should treat it as a failed bring-up.
9. **MMU**: write MMU_IRQ_CLEAR = 0xFFFFFFFF and MMU_IRQ_MASK = 0xFFFFFFFF. No address space is bound yet; each is bound (9.4) when
   a context first submits work. (The reference relies on the reset of step 3 to leave every AS inactive and does not program
   the AS registers here.)
10. **Job manager**: write JOB_IRQ_CLEAR = 0x00070007 and JOB_IRQ_MASK = 0x00070007 (DONE and FAILED for slots 0 to 2).
11. Optionally start performance counters (15.4) and the cycle counter.

Resume from suspend repeats steps 3, 7, 8, 9 and 10 (a full reset): the GPU loses all state when it is powered down, and the
driver forgets every AS binding (contexts are rebound on their next submission).

## 8. Firmware

Midgard runs no firmware. The job manager, MMU and power controller are fixed-function and are programmed directly through MMIO.

## 9. Memory management

### 9.1 Address spaces

The GPU has up to eight address spaces (bit n of AS_PRESENT set = AS n exists; no source lists the count per part, read it).
Each job chain
names its AS in JS_CONFIG bits [3:0]; performance-counter dumps name theirs in PRFCNT_CONFIG bits [7:4]. A driver gives each GPU
context (process) its own page table and binds it to a free AS when the context submits work:

1. If the context already holds an AS, reuse it (move it to the front of an LRU list). If that AS was marked faulty by the MMU
   interrupt handler (14.3), first write MMU_IRQ_CLEAR = (1 << as) | (1 << (16 + as)), drop it from the faulty set, write
   MMU_IRQ_MASK = NOT faulty set, and enable the AS again (9.4).
2. Otherwise take the lowest AS number not yet allocated, if its bit is set in AS_PRESENT, and enable it for the context (9.4).
3. If none is free, take the least recently used AS whose context has no job (and no performance-counter session) holding it,
   unbind that context and enable the AS for the new one. The enable sequence starts with FLUSH_MEM, so no state of the old
   context survives.
4. If every AS is held, the reference fails the submission with a "busy" error instead of waiting.

The reference kernel (not user space) chooses every buffer's GPU address, from the range 32 MiB (0x0200_0000) to 4 GiB
(0x1_0000_0000), keeping the low 32 MiB unmapped so that small null-pointer offsets fault. MMU_FEATURES[7:0] gives the largest
usable VA width; the page-table walker always uses four levels whatever that width is. No source lists the value per part.
Arm's kbase marks T720, T820 and T830 with the feature "33BIT_VA" and limits the GPU address range of a 64-bit process to 33 bits (8 GiB) on
them, while on the other parts it requires MMU_FEATURES[7:0] to cover the CPU's whole user address width (39 or more bits on
64-bit kernels), refusing the context otherwise; a 32-bit process always gets 32 bits plus its 16 MiB executable zone
(`mali_kbase_mem.c`). The 32 MiB to 4 GiB range above fits every
part.

### 9.2 Page-table format (Mali LPAE)

Midgard uses its own variant of the ARMv7/ARMv8 long-descriptor format ("Mali LPAE"); the AArch64 format of Bifrost does not exist
here.

- 4 KiB granule, 64-bit entries, 512 entries per table, always four levels (level 0 to level 3) whatever the VA size. Level 0 is
  indexed by VA[47:39], level 1 by VA[38:30], level 2 by VA[29:21], level 3 by VA[20:12].
- Input addresses up to 48 bits, output addresses up to 40 bits.
- Page sizes: 4 KiB (level-3 leaf), 2 MiB (level-2 block). Panfrost uses these two; Arm's kbase maps only 4 KiB pages at level
  3 and never writes a block entry. A 1 GiB block at level 1 fits the format, but no driver writes one and no source says the
  walker accepts it, so do not use it.

Entry layout:

| Bits | Table entry (levels 0-2) | Leaf entry (block at level 1-2, page at level 3) |
|---|---|---|
| [1:0] | 0b11 = table | 0b01 = block or page (at every level, including level 3; standard LPAE uses 0b11 for level-3 pages) |
| [4:2] | ignored | AttrIndx: index into AS_MEMATTR (0 = default/non-cacheable, 1 = cacheable, 2 = device) |
| 5 | ignored | 0 |
| 6 | ignored | Read permission (1 = readable) |
| 7 | ignored | Write permission (1 = writable) |
| [9:8] | ignored | Shareability: always 0b10 (outer shareable, meaning "outside the GPU") |
| 10 | ignored | Access flag: panfrost leaves it 0; kbase defines the bit (its Bifrost AArch64 mode uses it) but does not set it in LPAE mode either |
| 11 | ignored | 0 (the reference sets the non-global bit only in other formats) |
| [39:12] | Next-level table physical address | Output physical address (bits [20:12] zero for a 2 MiB block) |
| [52:40] | 0 | 0 |
| [54:53] | 0 | Execute-never: 0b11 = no execute (set for buffers that must not hold shader code) |
| [63:55] | 0 | 0 |

An entry with bits [1:0] = 0b00 is invalid and causes a translation fault. A read-only mapping sets bit 6 only; a write-only
mapping is not used. There are no user/privileged distinctions. The reference maps every buffer (heap chunks included) readable,
writable and with AttrIndx 1, so a 4 KiB page entry is `PA | 0x2C5` (0x1 valid, 0x4 AttrIndx 1, 0x40 read, 0x80 write, 0x200
outer shareable), plus `0x0060_0000_0000_0000` (bits 54:53) for a non-executable buffer; a 2 MiB block entry at level 2 has the
same low bits. A table entry is `next-level table PA | 0x3`.

Table walks are made through the L2. For a non-coherent integration the CPU must clean each modified table line to memory before
the GPU may walk it; for a coherent integration set AS_TRANSTAB.SHARE_OUTER so the walk snoops.

### 9.3 Address-space registers

For an AS in table mode:

- AS_TRANSTAB = level-0 table physical address OR 0x4 (READ_INNER) OR 0x3 (ADRMODE = table), plus 0x10 (SHARE_OUTER) when walks
  are coherent. The table must be 4 KiB aligned.
- AS_MEMATTR = 0x0000_0000_0088_8D88: entry 0 = 0x88 (implementation-defined policy, used as "non-cacheable"), entry 1 = 0x8D
  (write-allocate cacheable), entry 2 = 0x88 (device; never needed by a GPU driver). This is mainline's value. Arm's kbase
  programs 0x0000_008D_884D_4F48 instead (entries 0x48 implementation defined, 0x4F force cache all, 0x4D write-allocate,
  0x88 and 0x8D their outer forms) and maps ordinary memory with entry 2 (0x4D), or entry 4 (0x8D) for memory shared coherently
  over ACE (Registers companion, AS_MEMATTR). Both work on the same parts; follow mainline.
- AS_LOCKADDR: base of a region aligned to its size, OR (log2(size) - 1) in bits [5:0]; the smallest region is 32 KiB.

### 9.4 Address-space commands

Every command follows the same pattern:

1. Wait until AS_STATUS bit 0 reads 0 (10 us step, 100 ms limit). A timeout means the GPU is hung: schedule a full reset.
2. For every command except UNLOCK, first lock the affected region:
   1. Compute `width = max(fls64(start XOR (end - 1)), 15) - 1`, where fls64 is the 1-based index of the highest set bit and
      [start, end) the byte range. This is the smallest naturally aligned power-of-two region (at least 32 KiB) that covers it.
   2. Write AS_LOCKADDR = (start AND NOT((1 << width) - 1)) OR width (the region size is 2^(width + 1); bits [5:0] hold width).
   3. Write AS_COMMAND = 0x2 (LOCK).
3. Write AS_COMMAND with the command.
4. Wait until AS_STATUS bit 0 reads 0 again.

Sequences built from it:

- **Enable an AS** (bind a page table):
  1. FLUSH_MEM (0x5) over the whole address range (lock region covering 0 to 2^64) so nothing of the previous context stays
     cached.
  2. Write AS_TRANSTAB_LO/HI and AS_MEMATTR_LO/HI. Panfrost also writes AS_TRANSCFG = 0 (legacy mode), which only exists on
     parts with the AArch64 MMU feature; Arm's kbase writes AS_TRANSCFG only on such parts, never on Midgard. Skip the write.
  3. Write AS_COMMAND = 0x1 (UPDATE) and wait for AS_STATUS bit 0 to clear.
- **Disable an AS**: FLUSH_MEM over the whole range, then AS_TRANSTAB = 0, AS_MEMATTR = 0 (and the Bifrost TRANSCFG = 1,
  unmapped), then UPDATE. TRANSTAB = 0 selects ADRMODE 0, "unmapped", in which every access faults; kbase disables an AS the
  same way (it writes only the mode bits).
- **After changing page-table entries** of a bound AS (map or unmap), issue FLUSH_PT (0x4) over the changed VA range, so the L2 is
  flushed and the TLB entries of that range are dropped. Skip it while the GPU is powered off (the AS is reprogrammed on power-up).
  On T600 the same command value 4 is documented as FLUSH; it behaves the same way for this purpose.
- **Before freeing pages** that were mapped, the unmap plus FLUSH_PT must complete first.

FLUSH_MEM is the heavier command: it waits for all outstanding memory accesses and flushes the L1 caches as well as the L2.

### 9.5 Growable (heap) buffers and page faults

A page fault interrupt can be used to grow a buffer on demand, which is how the tiler heap works (10.6). On an MMU interrupt for AS
n with exception type 0xC0 to 0xC7 (translation fault, `(type AND 0xF8) == 0xC0`), if the faulting address lies in a buffer marked
growable:

1. Round the fault address down to 2 MiB (growable buffers are 2 MiB aligned and a multiple of 2 MiB long).
2. If that 2 MiB chunk is already backed, the fault is a repeat (several faults for one address can arrive before the walk sees
   the new entries; erratum 9630 on T600 r0p0_15dev0): treat it as handled.
3. Otherwise allocate backing for the chunk (512 pages), map it with no-execute, read/write permission and AttrIndx 1.
4. Issue FLUSH_PT over that 2 MiB range.
5. The interrupt bit was already cleared before the handling (14.3); the stalled access is retried and the job continues.

Any other fault, or a fault outside a growable buffer, is fatal for that address space (14.3).

### 9.6 Buffer placement rules

- **Shader code** (any buffer mapped without execute-never) is placed by the reference kernel under three rules: it must not start
  on a 4 GiB boundary (the page at a multiple of 4 GiB is skipped), it must not end exactly at one (the allocator stops the
  usable range one page earlier), and it must not cross one.
  If the next 4 GiB boundary is 16 MiB or less after the candidate start, the buffer is moved to start one page past that
  boundary. Follow the rules for every executable buffer, blend shaders included.
  Arm's kbase is stricter: it reports the shader program counter as 24 bits wide (`KBASE_GPU_PC_SIZE_LOG2`,
  `mali_kbase_gpuprops_types.h`) and places every executable buffer whose GPU address equals its CPU address at an address
  aligned to 2^24 = 16 MiB (`mali_kbase_core_linux.c`, the shared-address allocator); if that start, or the end, falls on a
  4 GiB boundary it moves the buffer down by another 16 MiB. Executable buffers must be GPU read-only and cannot grow on
  fault (`mali_kbase_mem.c`). 32-bit processes get a dedicated 16 MiB executable zone at 0x1_0100_0000 to 0x1_01FF_FFFF
  (`mali_kbase_mem.h`). The link between the 24-bit program counter and the 16 MiB alignment is kbase's; that a shader
  buffer larger than 16 MiB would then fail is an inference no source states (unverified). A new driver should apply
  kbase's placement (16 MiB alignment, no 4 GiB boundary at either end), which satisfies mainline's rule as well.
  Why the 4 GiB boundary itself must be avoided at the start and end is not stated.
- **Workgroup-local storage** (WLS) must be 4 KiB aligned and must not cross a 4 GiB boundary (its upper 32 address bits are
  constant across the region).
- **Descriptors**: job descriptors, renderer state, framebuffer descriptors and render targets are 64-byte aligned; texture
  descriptors 64 bytes; attribute buffer records 32 bytes; attribute records 8 bytes; samplers 32 bytes; uniform buffer records 8
  bytes; viewport 32 bytes (alignments from the Descriptors companion).
- **Polygon list** and **tiler heap**: see 10.6.
- **Surfaces**: base 64-byte aligned when the driver chooses it (AFBC: header 64-byte aligned on v5), see 11.6; for imported
  linear and u-interleaved surfaces Mesa requires only the format alignment (9.7).

### 9.7 Surface layouts

Midgard reads and writes three layouts. The layout of a surface is given by the "Block Format" field of a render target or by the
"Texel ordering" field of a texture descriptor.

| Layout | Block Format value | Texture Layout value | Use |
|---|---|---|---|
| Linear | 2 | 2 | Any; row stride free (aligned as below) |
| U-interleaved 16x16 tiles | 0 | 1 | Textures, render targets, depth/stencil |
| Tiled linear | 1 | n/a | Named in the Block Format enum only; no driver writes it and no source describes its layout (section 19) |
| AFBC (v5 only) | 3 | 12 | Compressed textures and render targets |

**Linear**: pixel (x, y) at `base + y * row_stride + x * bytes_per_pixel`. When Mesa chooses the layout it rounds the row
stride and the level offset up to a multiple of 64 bytes, which its comment gives as a cache-line performance choice. For an
imported (externally laid out) linear or u-interleaved surface, which it both samples and renders to, Mesa requires only that
the row stride and the base offset be multiples of the format's alignment on v4/v5 (`pan_layout.h`
`pan_linear_or_tiled_row_align_req`, `pan_mod.c`): the component size when every component has the same power-of-two size
of 8 bits or more, otherwise the pixel size rounded up to a power of two, the block size for compressed formats, and the
plane's block size for planar formats; and the stride must cover the width. Use 64 bytes for surfaces the driver lays out
itself.

**U-interleaved** (DRM modifier ARM_16X16_BLOCK_U_INTERLEAVED): the surface is cut into 16x16-pixel tiles (16x16 compression
blocks for block-compressed formats, that is 4x4 tiles of blocks when the blocks are 4x4 pixels). Tiles are stored row by row; a
tile occupies `256 * bytes_per_pixel` contiguous bytes and the row stride covers `ceil(width / 16)` tiles. Within a tile the
position of pixel (x, y), with x and y the low four bits of the coordinates, is the 8-bit index built from the bits of x and y as

| Index bit | 7 | 6 | 5 | 4 | 3 | 2 | 1 | 0 |
|---|---|---|---|---|---|---|---|---|
| Source | y3 | x3 XOR y3 | y2 | x2 XOR y2 | y1 | x1 XOR y1 | y0 | x0 XOR y0 |

and the byte address is

```
tile_base = base + (y >> 4) * row_stride + (x >> 4) * 256 * bytes_per_pixel
address   = tile_base + index(x & 15, y & 15) * bytes_per_pixel
```

For block-compressed textures the same rule applies to block coordinates within a 4x4 block tile (only bits 0 and 1 of each
coordinate, index bits [3:0]); the tile holds 16 blocks. Rules for the stride:

- Row stride = `ceil(width / 16) * 256 * bytes_per_pixel` (bytes of one row of tiles), rounded up to a multiple of 64 bytes and of
  the format's alignment (the component size, or the pixel size for formats with an odd pixel size, or the block size for compressed
  formats).
- Surface stride (one mip level of one layer) = row stride * ceil(height / 16).
- Each mip level starts 64-byte aligned; each array layer (and cube face) is a whole set of levels placed `array_stride` apart,
  array_stride a multiple of 64 bytes; the whole image is rounded up to 4 KiB.

**CRC buffer** (transaction elimination, optional): placed after level 0 of a render target, 64-byte header then 8 bytes per 16x16
tile, row stride aligned to 64 bytes. The hardware compares the CRC of each new tile with the stored one and skips the write-back
when they match.

**AFBC** (v5 only): see 11.7.

## 10. Command submission

### 10.1 Job slots

The job manager has three slots (JS_PRESENT = 0x7). Each slot executes one job chain at a time ("current") and can hold one more
in its NEXT registers, which it starts by itself as soon as the current chain finishes. Usage on Midgard:

| Slot | Runs | Notes |
|---|---|---|
| JS0 | Fragment jobs | One fragment job per render pass (or per layer) |
| JS1 | Vertex, tiler, compute, write-value jobs | The "vertex/tiler/compute" chain of a render pass, and compute dispatches |
| JS2 | Compute jobs | Exists, not used by panfrost (JS2_FEATURES describes what it accepts); kbase uses it as below |

JSn_FEATURES (0x0C0 + 4n) is a bitmap of the job types a slot accepts: bit t set means job type t (10.3) is accepted (kbase).

Arm's kbase uses the third slot only on parts with two core groups: compute work that must stay coherent within one core group
runs on slot 1 with the cores of group 0 or on slot 2 with the cores of group 1, so the two groups work in parallel. Slots 1 and 2
must then never be given overlapping core masks (a job on one could block the other inside a core). On parts with erratum 8987
(T600 r0p0_15dev0) slot 2 must never run at the same time as slots 0 and 1, and kbase sends all compute work there
(`mali_kbase_js_affinity.c`, `mali_kbase_jm_rb.c`). The fragment chain of a render pass
must not start before the vertex/tiler chain that fills its polygon list has finished: the reference submits them as two kernel
jobs with an implicit dependency, and serialises all tiler work of all contexts because they share one tiler heap (10.6).

### 10.2 Starting a chain

To queue a chain whose first job descriptor is at GPU address `head`, in address space `as`:

1. Make sure JS_COMMAND_NEXT reads 0 (the NEXT slot is free). Without job-chain disambiguation (v4), the reference also waits until
   the slot has no current chain: the NEXT registers exist on v4 too, but a stop command there cannot tell the two chains apart,
   so a context could not be stopped without hitting the other chain.
2. Write JS_HEAD_NEXT_LO/HI = head.
3. Write JS_AFFINITY_NEXT_LO/HI = the core mask (normally all usable shader cores; the reference uses the full SHADER_PRESENT here).
4. Write JS_CONFIG_NEXT:
   - bits [3:0] = as;
   - START_FLUSH = 3 (clean and invalidate caches before) and END_FLUSH = 3 (clean and invalidate after): 0x3300;
   - THREAD_PRIORITY = 8 (bits 16 and up): 0x0008_0000;
   - START_MMU (bit 10) on parts with erratum 10649 (T600, T620, T720);
   - JOB_CHAIN_FLAG (bit 11) on v5: alternate it between consecutive chains of the same slot (the reference uses the low bit of a
     per-slot sequence number), so that a later stop command can target exactly one of the two chains.
   Typical value on v5: 0x0008_3300 | (seq & 1) << 11 | as.
5. Write JS_COMMAND_NEXT = 0x1 (START).

The GPU moves the NEXT chain to "current" when the slot is idle; HEAD then shows the job being executed.

Queue depth per slot is two chains (current plus NEXT); the reference uses both on v5 and only one on v4 (step 1). A watchdog per
chain catches hangs (the reference uses 500 ms).

### 10.3 Job descriptors and chains

A job chain is a linked list of job descriptors in GPU memory. Every job starts with a 32-byte **job header** (Descriptors
companion, "Job Header"):

| Bytes | Field | Use |
|---|---|---|
| 0-3 | Exception status | Written by the GPU: the job's final status (exception code, 0x01 DONE on success) |
| 4-7 | First incomplete task | Written by the GPU when a job is stopped part-way |
| 8-15 | Fault pointer | Written by the GPU: the faulting address for a failed job |
| 16 | bit 0 Is 64b (always 1), bits [7:1] job type | Job Type enum: 1 null, 2 write value, 3 cache flush, 4 compute, 5 vertex, 6 geometry, 7 tiler, 8 fused, 9 fragment |
| 17 | bit 0 (8) barrier, bit 1 (9) invalidate cache, bit 3 (11) suppress prefetch, bit 4 (12) enable texture mapper, bit 6 (14) relax dependency 1, bit 7 (15) relax dependency 2 | Execution control |
| 18-19 | Index | 1-based index of this job inside the chain (0 = no index) |
| 20-21 | Dependency 1 | Index of a job that must complete first (0 = none) |
| 22-23 | Dependency 2 | Second dependency (0 = none) |
| 24-31 | Next | GPU address of the next job descriptor, 0 at the end of the chain |

The job manager walks the chain through Next and may run jobs out of order and in parallel, except that a job never starts before
the jobs named by its dependencies have completed, and a job with the barrier bit waits for every earlier job. The header is
followed by the job payload; the whole descriptor is 64-byte aligned:

| Job | Size | Layout |
|---|---|---|
| Write value | 44 bytes (allocate 64) | Header; at 32: target address (8 bytes), at 40: type (1 cycle counter, 2 system timestamp, 3 zero) |
| Cache flush | 40 bytes (allocate 64) | Header; at 32: flags (clean/invalidate for shader-core LS and other caches, job manager, tiler, L2) |
| Compute / vertex | 184 bytes (v5), 192 (v4) | Header; Invocation at 32; Parameters at 40 (job task split in word 0 bits [29:26]); Draw at 64 (120 bytes); v4 only: 8 bytes of zero padding at 184 |
| Tiler | 192 bytes | Header; Invocation at 32; Primitive at 40 (24 bytes); Draw at 64; Primitive Size at 184 (fixed point size as a float, or the address of a per-vertex point-size array) |
| Fragment | 48 bytes (v4), 64 (v5) | Header; payload at 32: tile bounds, framebuffer pointer (v5: tile-enable map) |

**Rules for a render pass chain on Midgard** (what the reference builds and the hardware needs):

1. Assign indices 1, 2, 3, ... in the order jobs are added; links follow the same order.
2. The first tiler job of a chain reserves the next index for a write-value job, before taking its own index.
3. Every tiler job has dependency 2 = the index of the previous tiler job in the chain, or the reserved write-value index if it is
   the first. Tiler jobs are thereby strictly ordered, which keeps the polygon list in draw order.
4. Each draw is a vertex job (type 5) followed by a tiler job (type 7) whose dependency 1 is the vertex job's index.
5. When the chain is complete, prepend the write-value job: type 2, the reserved index, Next = the old first job, payload address =
   the polygon list, type 3 (zero). It clears the start of the polygon-list header before any tiler job writes it. No source
   says how many bytes a "zero" write-value job writes on Midgard (the later v6 descriptors replace it by immediate writes of
   8 to 64 bits); it is at least the first 8 (section 19).
6. Compute jobs (type 4) carry the barrier bit, so they are ordered against everything before them.
7. The fragment job is a chain of its own (index 1, no dependencies) submitted to slot 0 after the vertex/tiler chain completes.

### 10.4 Completion, errors and stopping

A finished chain raises JOB_IRQ bit j (DONE) for slot j; a chain that stopped with an exception raises bit 16+j (FAILED) and JS_STATUS
holds the code (Registers companion, "Exception codes"). Codes 0x01 to 0x3F are not faults: 0x03 STOPPED means a soft stop took
effect and the chain can resume at JS_TAIL; 0x04 TERMINATED means a hard stop. Codes 0x40 and above are faults.

Because a slot dequeues its NEXT chain without waiting for the interrupt to be acknowledged, one interrupt can stand for two finished
chains. Interrupt handling (14.2) therefore samples JOB_IRQ_JS_STATE: if a slot has no failure, still has a chain recorded as queued
by the driver, and JS_STATE reports neither a current nor a queued chain for it, that chain has finished too.

After a FAILED interrupt, the reference writes JS_COMMAND_NEXT = 0 (NOP) to cancel the chain queued behind the failed one, reports
the failed job, and later restarts the cancelled chain by writing JS_COMMAND_NEXT = 1 (START) again (its HEAD/AFFINITY/CONFIG_NEXT
values are still in place) unless that chain's context was destroyed in the meantime.

**Stopping**: SOFT_STOP (2) stops at a job boundary and leaves JS_TAIL pointing to the next job to run; HARD_STOP (3) abandons the
chain. On v5, SOFT_STOP_0/1 and HARD_STOP_0/1 (4 to 7) act only if the running chain's JOB_CHAIN_FLAG matches, so a driver can stop
the chain of one context without hitting a chain of another that has just been promoted from NEXT. To kill a context's work:

1. For each slot, if the queued (NEXT) chain belongs to the context: write JS_COMMAND_NEXT = 0 (NOP), forget its head so a later
   failure of the current chain does not restart it, and then also write JS_COMMAND = HARD_STOP_n with n = that chain's flag
   (it may have been promoted to current between the driver's bookkeeping and the NOP).
2. If the current chain belongs to the context: write JS_COMMAND = HARD_STOP_0 or HARD_STOP_1 (matching that chain's flag) on v5, or
   HARD_STOP on v4.

A stopped chain then raises FAILED with JS_STATUS 0x04 (TERMINATED). Erratum TMIX_8438 (every Midgard part): a hard stop that
closely follows a soft stop can report 0x03 (STOPPED) instead, so do not resume a STOPPED chain of a context that was killed.

A JOB_BUS_FAULT does not require a GPU reset on Midgard (that rule is for a Bifrost erratum); other faults leave the GPU usable but
the job's context is marked guilty.

Arm's kbase adds these rules, all tied to errata (section 16 and [MaliMidgard.Errata.md](MaliMidgard.Errata.md)):

- A chain that ends with NOT_STARTED (0x00) together with a FAILED interrupt was in fact terminated (issue 10673 in kbase's
  comments); a STOPPED status for a chain that was hard-stopped is reported as TERMINATED (TMIX_8438).
- After the interrupt has been handled, if JOB_IRQ_JS_STATE still shows the slot's current chain as active but JS_STATUS reads 0,
  handle the slot again (erratum 10883: the completion interrupt can be missing).
- On a dump-to-tile range fault: a soft-stopped fragment job that fails with TILE_RANGE_FAULT (0x59) on a part with 10817 or
  10959 really finished, treat it as DONE; on T600 with 10969 the tile that faulted, reported in job-header word 2 (the low word of
  the fault pointer: x in bits [11:0], y in bits [27:16]), may lie outside the job's bounding box. kbase copies it to word 1
  (the restart index), clamps x and y into the bounding box held in descriptor words 8 and 9 (fragment payload words 0 and 1,
  minimum and maximum tile, same bit layout), clears word 2, sets the status word to 0x03 STOPPED and runs the job once more
  (`mali_kbase_10969_workaround.c`, `backend/gpu/mali_kbase_jm_rb.c`).

### 10.5 Synchronisation

There is no hardware fence object. Completion is known from the job interrupt; ordering between chains on different slots is the
driver's job. Inside a chain, ordering comes from the dependency fields and the barrier bit. Cache maintenance is attached to each
chain through START_FLUSH/END_FLUSH in JS_CONFIG; the GPU_COMMAND CLEAN_CACHES/CLEAN_INV_CACHES commands are used outside job chains
(for example after a performance-counter dump). A write-value job can write the cycle counter or the system timestamp to memory for
GPU timestamps.

### 10.6 Polygon list and tiler heap

The tiler writes binned primitives into memory that the driver provides through the **tiler context** (10 words, 40 bytes), embedded
in the framebuffer descriptor at byte 192 on v4 and byte 56 on v5:

| Bytes | Field | Meaning |
|---|---|---|
| 0-3 | Polygon List Size | Size in bytes of the polygon-list body (see below) |
| 4-5 | Hierarchy Mask | Which bin sizes are active; 0x1000 = tiler disabled (hierarchical parts); 0xFFF = "user"/disabled form on flat parts; low bits otherwise |
| 8-15 | Polygon List | GPU address of the polygon-list header |
| 16-23 | Polygon List Body | Polygon List + header size |
| 24-31 | Heap Start | Start of the tiler heap |
| 32-39 | Heap End | End of the tiler heap (exclusive) |

The tiler weights (8 words after the tiler context, at byte 256 on v4 and 96 on v5) are written as zero by Mesa. Arm's kbase
(`mali_kbase_replay.c`) treats them as one 32-bit weight per enabled hierarchy level, packed in level order (the lowest enabled
level first, up to 8), with unused words zero; it only rewrites them when it changes the hierarchy mask, and then sets bit 16 of
the word that holds the mask (bytes 4-7 of the tiler context: mask in bits [12:0]). What the weights do in the tiler is not
described; zero works for every driver that uses it. kbase calls bytes 24-31 of the tiler context the "heap free" address and
resets it to a value user space supplies before rerunning a tiler chain, which implies that the tiler moves it as it
consumes the heap (an inference; no source states it).

**Hierarchical tiling** (T600, T620, T760, T860, T880). Bins exist at several sizes: level L covers (16 << L) x (16 << L) pixels,
L = 0 (16 x 16) to 8 (4096 x 4096). Bit L of the hierarchy mask enables level L. The driver picks the mask per render pass:

1. If the pass has draws but the vertex count is 0, the mask is 0 (no level enabled; the size formulas below then give 0x200 each).
   A pass with no draws at all uses the disabled form (below).
2. Otherwise, with k = 4, W x H the framebuffer size and V the vertex count (integer division):
   - `min = ceil_log2(k * W * H / V) / 2` and `max = ceil_log2(max(W, H))`; then min = MIN(min, max); then both are clamped to
     [4, 12] (log2 of 16 and of 4096 pixels);
   - mask = (0xFF << (min - 4)) AND ((1 << (max - 4 + 1)) - 1).
   (The heuristic aims for bins about the size of the average primitive; at most 8 levels are enabled, as TILER_FEATURES[11:8]
   allows.)
3. Header size = 0x40 + sum over enabled levels L of ceil(W / (16 << L)) * ceil(H / (16 << L)) * 8 bytes, rounded up to 0x200.
4. Body ("full") size = 0x40 + the same sum with 512 bytes per bin, rounded up to 0x200. This goes in Polygon List Size. (Mesa
   describes this value as the combined header and body size, yet allocates header + body; allocating both, as below, is the
   safe reading. No source says which one the hardware assumes; section 19.)
5. Allocate header + body bytes; Polygon List = start, Polygon List Body = start + header size.

**Flat tiling** (T720, T820, T830: no hierarchy). There is one bin size, chosen from the framebuffer size:

1. Bin width w = max(16, next_pow2(W / 63)); bin height h = max(16, next_pow2(H / 63)). Mesa states the intent as "fewer than
   64 bins in each direction"; no source gives the hardware limit itself.
2. Hierarchy mask = log2(w / 16) | (log2(h / 16) << 6).
3. Header and body sizes: with the bin dimensions decoded from the mask as tw = (1 << (mask AND 7)) * 8 and th = (1 << ((mask >> 6)
   AND 7)) * 8, raw = ceil(W / tw) * ceil(H / th) * bytes_per_bin (8 for the header, 512 for the body); size = 0x200 +
   floor(raw / 0x200) * 0x200 (no 0x40 prologue in flat mode). The header size is used as the body offset, the body size as
   Polygon List Size; allocate header + body. (The decode multiplies by 8 although the encoding counts in 16-pixel units, so
   the computed sizes are about four times larger than needed; this is safe. No source gives the exact size the hardware
   needs; section 19.)

**Tiler disabled** (render pass with no draws, for example a clear): hierarchy mask 0x1000 on hierarchical parts, 0xFFF on flat
parts; Polygon List Size = 512 (+4 on flat parts); Polygon List Body = Polygon List + 512; Heap Start = Heap End = Polygon List;
allocate 512 + 4 bytes. Such a pass has no vertex/tiler chain and therefore no write-value job, so the CPU initialises the polygon
list itself before submitting the fragment job:

- hierarchical parts: zero all 516 bytes;
- flat parts (T720, T820, T830): write the 32-bit value 0xA0000000 at byte 512 (the first word of the body). Mesa describes it
  only as a value the T720 needs and applies it to all flat-tiling parts; no source decodes it, since the polygon-list format
  is not described anywhere (section 19).

When the pass has draws, the polygon list buffer can stay invisible to the CPU, because the write-value job of 10.3 clears it.

**Tiler heap**: the bodies of the per-bin primitive lists overflow into the heap given by Heap Start/End. The reference uses one
128 MiB heap per device, shared by all contexts, allocated as a growable buffer (9.5): only touched 2 MiB chunks are backed, grown on
page fault. Because it is shared, tiler work of different contexts must not interleave between a tiler chain and its fragment job.
Heap exhaustion is reported as exception 0x60 (OUT_OF_MEMORY).

## 11. Rendering and compute state

All descriptors are listed field by field in [MaliMidgard.Descriptors.md](MaliMidgard.Descriptors.md); this section explains how they
fit together and the values that are not obvious from the tables.

### 11.1 The Draw descriptor

Vertex, compute and tiler jobs carry a 120-byte **Draw** descriptor at byte 64 of the job. Its pointers select every resource the
shader of that job uses:

| Field | Points to |
|---|---|
| State (bytes 56-63) | Renderer state (RSD) of the shader |
| Attributes / Attribute buffers | Attribute records (8 bytes each) and attribute-buffer records (16 bytes each) for shader inputs |
| Varyings / Varying buffers | Records for shader outputs (vertex job) or inputs (tiler job: the fragment shader's varyings) |
| Position (tiler only) | The position buffer written by the vertex job (vec4 fp32 per vertex) |
| Uniform buffers | Array of uniform-buffer records (8 bytes each) |
| Push uniforms | Uniform data read directly into registers (vec4 units) |
| Textures | Array of 64-bit pointers, one per texture unit, each to a texture descriptor (11.5) |
| Samplers | Array of 32-byte sampler descriptors |
| Viewport (tiler only) | 32-byte viewport/scissor descriptor |
| Occlusion | Occlusion-query counter address (when Occlusion query mode is not disabled) |
| Thread Storage / FBD (bytes 112-119) | The framebuffer descriptor of the batch, whose first 32 bytes are the Local Storage descriptor (11.9); on v5 the pointer carries the MFBD tag (11.8) |

Word 0 of the Draw descriptor holds the flags: four components per vertex (1), 64-bit descriptors (1), occlusion mode, front-face
winding, cull front/back, "flat shading vertex" (for lines: 0 selects the first vertex on Midgard, 1 the last; Bifrost is the
inverse), primitive
barrier, and the instancing sizes: Instance Size is the padded vertex count (11.3) written in the 8-bit "padded" encoding, 1 when not
instanced. Offset start (word 1) is the first vertex (base vertex for non-indexed draws).

### 11.2 Invocations and compute dispatch

The 8-byte **Invocation** section packs six counts into one 32-bit word with variable shifts: workgroup size X, Y, Z and workgroup
count X, Y, Z. Pack them in that order: for each value v (v >= 1) OR (v - 1) << shift into the word, then advance shift by
ceil_log2(v). Store the shift at which size Y, size Z, count X, count Y and count Z start in the five shift fields. Then:

- compute dispatch: thread group split = workgroup count X shift (required for barriers to work);
- vertex jobs: invoked as workgroup size (1, 1, 1) and counts (1, vertex count, instance count) when instanced; non-instanced draws
  write Invocations = vertex count - 1 with all shifts 0 except Workgroups Z shift = 32, and thread group split = 2 ("minimum
  efficient");
- Job Task Split in the Parameters section: 5 for vertex jobs; for compute jobs ceil_log2(size_x + 1) + ceil_log2(size_y + 1) +
  ceil_log2(size_z + 1). The Primitive section of tiler jobs has its own Job Task Split, written as 6.

Compute jobs use the same Draw descriptor with the compute shader's RSD; there is no workgroup-merging control on Midgard.

### 11.3 Vertex attributes and instancing

Each attribute record (8 bytes) names a buffer index (into the attribute-buffer array), a 22-bit pixel format (Formats companion)
and a signed byte offset (Offset enable must be 1). Each attribute-buffer record (16 bytes) holds a pointer (64-byte aligned: the low
6 bits of the record hold the type), a stride and a size in bytes. A buffer whose start is not 64-byte aligned is described from the
aligned-down address, with the remainder added to the attribute offset and to the size.

Instanced drawing runs the vertex shader over padded_count x instance_count invocations, where padded_count >= vertex_count is chosen
so the hardware divisions are cheap:

- vertex_count < 10: padded = vertex_count;
- vertex_count < 20: padded = vertex_count rounded up to even;
- otherwise take the top four bits of vertex_count (n = bit length - 4, nibble = (vertex_count >> n) AND 0xF); by bits 2..1 of the
  nibble: 0b00 gives 9 << n if bit 0 is clear, else 5 << (n + 1); 0b01 gives 3 << (n + 2); 0b10 gives 7 << (n + 1); 0b11 gives
  1 << (n + 4).

Attribute-buffer types for instanced draws:

| Data rate | Type | Divisor fields |
|---|---|---|
| Not instanced | 1 (1D) | none; a per-instance attribute uses stride 0 |
| Per vertex | 3 (1D modulus) | Divisor (padded encoding) = padded_count |
| Per instance, hw_divisor = padded_count * divisor is a power of two | 2 (1D POT divisor) | Divisor R = log2(hw_divisor) |
| Per instance, otherwise | 4 (1D NPOT divisor) + a continuation record | Divisor R = floor(log2(d)), E = rounding flag, continuation holds the magic numerator and the API divisor |

The NPOT magic numerator for d = hw_divisor: r = floor(log2 d); f0 = 2^(32 + r) + d / 2; fi = floor(f0 / d); ff = f0 - fi * d;
numerator = fi - 2^31; E = 1 if ff > d / 2 else 0. A record with a continuation must start at an even index of the buffer array.

gl_VertexID and gl_InstanceID come from special attribute-buffer records (Attribute Vertex ID, Attribute Instance ID):

- Vertex ID: instanced: Divisor R = ctz(padded_count), Divisor P = padded_count >> (R + 1); not instanced: R = 0x1F, P = 4 (the
  modulo then has no effect).
- Instance ID: not instanced or padded_count <= 1: P = 0x7FFFFFFF, R = 0x1F, E = 1 (always yields 0); padded_count a power of two:
  R = ctz(padded_count) - 1; otherwise P, R, E from the NPOT computation above.

The fragment shader's special inputs are varying-buffer records whose low byte is an Attribute Special value instead of a type:
point coordinate (33 "min Y", or 97 "max Y" when the point-coordinate origin is lower-left), front facing (38), fragment
coordinate (37).

### 11.4 Varyings, position and point size

The vertex job writes its outputs through the varying records of its Draw descriptor; the tiler job's Draw descriptor points to the
same buffers for the fragment shader. The position must be a separate buffer of fp32 vec4 values (16-byte stride), pointed to by the
tiler Draw "Position" field. A per-vertex point size, when written, is a separate buffer of fp16 values (2-byte stride); the tiler
job then sets Primitive.Point size array format = FP16 and puts the buffer address in the Primitive Size section, otherwise the
Primitive Size section holds the fixed point size as a float.

The **Primitive** section (24 bytes) of the tiler job holds the draw mode (Draw Mode enum), index type (0 none, 1 = 8-bit,
2 = 16-bit, 3 = 32-bit), index count - 1, the index buffer address, base vertex offset (index bias minus the first vertex), primitive
restart mode (implicit with the all-ones index, or explicit with Primitive Restart Index), provoking vertex (for lines always 1, the
Draw "flat shading vertex" bit then chooses), and depth culling at the near/far planes (Low/High Depth Cull).

### 11.5 Textures and samplers

A Midgard **texture descriptor** is a 32-byte header immediately followed by its surface list (the reference allocates header and
list together, 64-byte aligned). The Draw descriptor's Textures field points to an array of 64-bit pointers to such descriptors.

Header (Descriptors companion, "Texture"):

- width - 1, height - 1, depth - 1 (3D) or sample count - 1 (2D multisampled), array size - 1 (cube maps: number of cubes);
- the 22-bit format word, dimension (0 cube, 1 1D, 2 2D, 3 3D), texel ordering (Texture Layout: 1 u-interleaved, 2 linear, 12
  AFBC), surface type (3 = 64-bit pointer with strides, the only one the reference uses), levels - 1, and a 12-bit swizzle.

Surface list: one 16-byte entry per surface (pointer, row stride, surface stride), ordered by array layer, then mip level, then cube
face, then sample. For a 3D texture there is one entry per level pointing at slice 0, and the surface stride gives the slice pitch.
For multisampled surfaces the samples of a pixel are stored as consecutive surfaces surface_stride apart. Low bits of the pointer
carry a tag on v5:

- ASTC (2D): bits [2:0] block width code, bits [5:3] block height code (ASTC 2D Dimension enum: 4, 5, 6, 8, 10, 12 pixels);
  ASTC 3D: bits [1:0] width, [3:2] height, [5:4] depth (ASTC 3D Dimension enum: 3, 4, 5, 6).
- AFBC: the YTR flag (AFBC Surface Flag enum) when the colour transform was used; the surface stride must be the AFBC surface
  stride (it is used for a bounds check), the row stride the header row stride.

Texel buffers are not textures on Midgard; they are read through attribute records.

The 32-byte **sampler** holds magnify/minify nearest bits, mipmap mode (0 nearest, 2 "performance trilinear", 3 trilinear; there
is no "none" on Midgard: use nearest), normalized coordinates, LOD bias (signed 8.8), min/max LOD (unsigned 8.8), wrap modes,
compare function, seamless cube maps and four 32-bit border colour words. The compare function is evaluated with the operands in the
reverse order of OpenGL: flip LESS/GREATER and LEQUAL/GEQUAL when translating. The v4/v5 wrap mode enum includes the legacy CLAMP and
MIRRORED CLAMP modes (use them only with linear filtering; with nearest filtering clamp-to-edge is equivalent).

### 11.6 Renderer state (RSD)

The 64-byte RSD describes one shader and, for fragment shaders, the per-draw fixed-function state:

- **Shader** (16 bytes): the shader binary's GPU address with the first instruction bundle's tag in the low 4 bits (the Midgard ISA
  tags each bundle with its type; see [MaliShaderIsa.md](MaliShaderIsa.md)), and the sampler, texture, attribute and varying counts.
- **Properties** (word 4): uniform buffer count, depth source, force early-z, contains barrier/discard, has side effects (writes to
  global memory), reads the tile buffer, forward pixel kill, work register count (vertex and compute shaders), uniform count (push
  uniforms in vec4 units), stencil from shader, FP mode (the reference uses "GL, inf/NaN allowed").
- Depth bias units, factor and clamp (words 5-7).
- **Multisample, Misc** (word 8): sample mask, multisample enable, per-sample shading, depth function and write mask, near/far
  discards, and on v4 the load-destination and blend-shader bits for the single render target.
- **Stencil Mask, Misc** (word 9) and **Stencil front/back** (words 10, 11): reference value, masks, compare functions and
  operations, alpha-to-coverage, and on v4 colour write enable, sRGB and dithering of the render target.
- Alpha reference (word 12) for the fixed-function alpha test, thread balancing (word 13).
- Words 14-15: v4: either the blend shader address (with its first tag) or the blend equation (word 14) plus a float blend constant
  (word 15). v5: "legacy blend shader" address; Mesa fills it with the last non-null blend-shader address, calling it a workaround
  without saying for what, and puts the real per-target blend state in the array that follows the RSD. No other source names the
  field; follow Mesa (section 19).

On v5 the RSD is followed directly (in the same 64-byte aligned allocation) by one 16-byte **Blend** descriptor per render target
(at least one): flags (load destination, blend shader, shader contains discard, alpha-to-one, enable, sRGB, round to framebuffer
precision = not dithered), then either a blend shader address (8 bytes at byte 8) or the blend equation (word 2) and a float constant
(word 3). A disabled target gets Enable = 0.

### 11.7 Blending

Fixed-function blending evaluates, per channel group (RGB and alpha separately):

```
result = (negate A ? -A : A) + (negate B ? -B : B) * (invert C ? 1 - C : C)
```

with A one of {zero, source, destination}, B one of {source - destination, source + destination, source, destination}, C one of
{zero, source, destination, 2 x source, source alpha, destination alpha, constant}; "one" is encoded as C = zero inverted. The colour
write mask is in bits [31:28] of the equation. Translation of an API equation `src * Fs (op) dst * Fd`:

| Case | A | B | C |
|---|---|---|---|
| Fs = 0 | zero | dest (negated for subtract) | Fd |
| Fs = 1 | source (negated for reverse subtract) | dest (negated for subtract) | Fd |
| Fd = 0 | zero | source (negated for reverse subtract) | Fs |
| Fd = 1 | dest (negated for subtract) | source (negated for reverse subtract) | Fs |
| Fs = Fd | zero | source + dest, or source - dest (negated for reverse subtract) | Fs |
| Fs = 1 - Fd, add | dest | source - dest | Fs |
| Fs = 1 - Fd, reverse subtract | dest | source + dest, negated | Fs |
| Fs = 1 - Fd, subtract | dest, negated | source + dest | Fs |

Limits of the fixed-function blender on Midgard: only add, subtract and reverse subtract (no min/max); source-alpha-saturate and
dual-source factors are not available; apart from 0 and 1 the two factors must be the same factor up to inversion; destination alpha
or one minus destination alpha as the source factor is not supported; float render targets support only the factors 0, 1, source
alpha and 1 - source alpha (plus "0 + dest * (1 - src colour)" and "0 + dest * dest alpha"); the constant must be the same in every
channel it is used in, and is a
float on Midgard (Bifrost uses a UNORM). Everything else, and logic ops, need a **blend shader**: a small Midgard program run per
pixel that reads the tile buffer and writes the result; on Midgard the blend shader also converts to the render-target format. A
render target whose format is not in the blendable table (Formats companion) always needs a blend shader. A blend shader is
executable code and follows the placement rules of 9.6. (The rule that a blend shader shares the upper 32 address bits of its
fragment shader belongs to Bifrost, whose blend descriptor holds only a 32-bit program counter; the Midgard blend field holds a full
64-bit address.)

On a render target whose format has no alpha channel, rewrite every destination-alpha factor as one (and one minus destination
alpha as zero) before the translation above, for both the RGB and the alpha equation; Mesa always does this, so a target without
alpha must not be assumed to read back alpha = 1 (no source says what the tile buffer returns there; section 19). An equation
that then
reduces to "source x 1 + destination x 0" is an opaque write and needs no destination load.

### 11.8 Framebuffer descriptors

A fragment job's payload holds the tile bounding box (min/max tile column and row, that is pixel coordinates >> 4, 12 bits each,
max inclusive) and a pointer to the framebuffer descriptor.

On v5 the payload can also name a **tile-enable map** (Has Tile Enable Map, bit 31 of payload word 1; map address at payload
byte 16; row stride in bytes at byte 24, 8 bits). It is a bitmap with one bit per 32 x 32-pixel region, eight regions per byte,
rows of `align(ceil(width / 256), 64)` bytes and `ceil(height / 32)` rows; regions whose bit is 0 are skipped. The reference uses
it for partial updates (damage regions) when more than one damage rectangle is given. Region (rx, ry) is bit number
`ry * row_stride * 8 + rx` of the map, counted from bit 0 of byte 0 upward (least significant bit first within each byte).
v4 has no tile-enable map.

**v4: single-target framebuffer descriptor (SFBD)**, 320 bytes, 64-byte aligned:

| Bytes | Section |
|---|---|
| 0-31 | Local Storage (11.9) |
| 32-191 | Framebuffer Parameters (40 words) |
| 192-231 | Tiler context (10.6) |
| 232-255 | Padding (zero) |
| 256-287 | Tiler weights (zero) |
| 288-319 | Padding (zero) |

The parameters hold one colour target and the depth/stencil targets: colour internal format, sample count (log2), swizzle, colour
writeback format (v4 Color Format enum), MSAA mode, sRGB, block format (0 u-interleaved or 2 linear), dithering, clean-pixel write,
preload and write enables; downsampling scales and mode, sample layout, tie-break rule, CRC read/write; ZS block format, ZS format,
ZS preload/write; S block format, S format, S write; frame bounds (bound max = width - 1, height - 1); the CRC buffer, colour, ZS and S
writeback buffers (each a base address plus row stride, 16 bytes); and clear values (four 32-bit colour words, a float Z clear, an
8-bit stencil clear), which overlay the preload addresses. Tiles are always 16x16 on v4. The reference programs: tie-break rule
"minus 180 in, 0 out", dithering on, clean-pixel write when the target is cleared; render swizzle = inverse of the format's texture
swizzle; for formats that are not blendable, internal format RAW with a raw writeback format chosen by bits per pixel: 16 bits ->
1x16, 32 -> 1x32, 48 -> 3x16, 64 -> 2x32, 96 -> 3x32, 128 -> 4x32 (Color Format enum, v4).

**v5: multiple-render-target framebuffer descriptor (MFBD)**, 64-byte aligned:

| Bytes | Section |
|---|---|
| 0-31 | Local Storage |
| 32-55 | Framebuffer Parameters (6 words) |
| 56-95 | Tiler context |
| 96-127 | Tiler weights (zero) |
| 128-191 | ZS/CRC extension (only when present) |
| next | Render targets, 64 bytes each, 1 to 8 |

The pointer to an MFBD is tagged in its low 6 bits (the descriptor is 64-byte aligned): bit 0 = 1 (MFBD), bit 1 = ZS/CRC extension
present, bits [5:2] = render-target count - 1. This tagged value is what the fragment job payload's Framebuffer field and the Draw
descriptors' FBD field carry.

Framebuffer Parameters (v5): width - 1, height - 1, bounds (pixels), sample count (log2) and sample pattern (Sample Pattern enum:
0 single, 1 ordered 4x, 2 rotated 4x, 3 D3D 8x, 4 D3D 16x), tie-break rule, effective tile size (log2 of pixels per tile), down-
sampling scales, render-target count - 1, colour buffer allocation (bytes per tile, in 1 KiB units), stencil clear, write/preload/
unload enables for S and Z, Z internal format (0 D16, 1 D24, 2 D32; D24 when there is no depth surface), has-ZS/CRC-extension, CRC
read/write enables, Z clear (float). The reference uses tie-break "minus 180 in, 0 out" except for 16x MSAA ("minus 180 out, 0 in").

The ZS/CRC extension (64 bytes) is a union of the CRC buffer and the depth (ZS Target or AFBC ZS Target) and stencil (S Target)
surfaces. Each render target (RGB, YUV or AFBC RGB Render Target) holds: internal buffer offset (bytes into the tile buffer, units
of 16), internal format, write enable, writeback format/endianness/block format/MSAA, sRGB, dithering, swizzle, sampling mode,
clean-pixel write, preload settings, the writeback surface (base, row stride, surface stride) or for AFBC the header and body
addresses, chunk size, sparse flag and colour-transform flag, and the four 32-bit clear words.

**Tile size (v5).** The colour and depth tile buffers have a byte budget per tile: the model's tile-buffer size on v4 (4 KiB), half
of it on v5 (4 KiB of 8 KiB) so that two tiles can be in flight. Then:

1. bytes per pixel = sum over the present render targets of (tile-buffer bytes of its internal format x samples); if any target
   slot is empty (or there is none), the total is raised to at least 4 x samples (an RGBA8 dummy target);
2. tile pixels = colour budget >> ceil_log2(bytes per pixel); with depth/stencil, also at most Z budget >> ceil_log2(ZS bytes per
   pixel);
3. if that is below 16 pixels (or below 1024 when the pass downsamples), double it (pipelining is given up, the full tile buffer is
   used);
4. clamp to 256 pixels (16 x 16), the largest effective tile on Midgard;
5. colour buffer allocation = bytes per pixel x tile pixels, rounded up to 1 KiB;
6. each render target's internal buffer offset = sum of (bytes per pixel x tile pixels x samples) of the targets before it.

Discarded or missing render targets keep internal format RGBA8 and dithering on, with writes disabled. A raw (non-blendable) target
uses internal format RAW8 + (ceil_log2(bits per pixel) - 3) (RAW8 = 32 in the internal-format enum) and writeback RAWn of the same
size. CRC (transaction elimination) is used only with 16x16 tiles and a single render target on Midgard.

### 11.9 Local storage (TLS and WLS)

The first 32 bytes of the framebuffer descriptor are the Local Storage descriptor used by every job of the batch (Draw.FBD points
to it):

- **TLS** (thread-local stack, register spilling): TLS Size = ceil_log2(ceil(stack bytes per thread / 16)), 0 when no stack is
  needed; TLS Base Pointer = a buffer of next_pow2(align16(stack bytes per thread)) x threads per core x core-id range bytes
  (threads per core from THREAD_MAX_THREADS on Midgard; core-id range = highest set bit of SHADER_PRESENT + 1).
- **WLS** (workgroup-local/shared memory for compute): WLS Base Pointer (4 KiB aligned, not crossing 4 GiB); WLS Size Scale =
  log2(next_pow2(max(size, 128))) + 1 (WLS Size Base 0); WLS Instances = log2 of the number of workgroup copies of the shared
  memory per core (field stores log2); when no shared memory is used write the "no workgroup memory" encoding, instances field
  = 31 (log2 of 0x80000000). The reference computes the instance count as:
  1. threads per task = threads per core / max tasks per core (THREAD_FEATURES[31:24], 0 read as 1);
  2. workgroups per task = ceil(threads per task / workgroup invocations);
  3. per-core maximum = next_pow2(workgroups per task x max tasks per core);
  4. instances = min(next_pow2(groups X) x next_pow2(groups Y) x next_pow2(groups Z), per-core maximum); for an indirect dispatch
     (counts unknown) use the per-core maximum. If fewer instances than workgroups are provided, the hardware holds workgroups
     back until an instance is free.
  The WLS buffer is next_pow2(max(size, 128)) x instances x core-id range bytes.

### 11.10 Formats

The 22-bit pixel format word (swizzle in bits [11:0], Format enum in [19:12], sRGB in bit 20) is used by attribute records, texture
descriptors and render targets. [MaliMidgard.Formats.md](MaliMidgard.Formats.md) lists the word for every API format, which uses each
supports, and the blendable render-target formats (internal and writeback format pairs). Midgard-specific points: SNORM formats are
not renderable; I8, L8, L8A8, A8 and the alpha-only integer formats are supported as textures through swizzles; 48-bit RGB16
formats are vertex-only; R9G9B9E5 is texture-only; RGB332 exists on Midgard only; 32-bit normalized formats are texturable.

### 11.11 AFBC (v5 only)

Arm Frame Buffer Compression stores a surface as 16x16-pixel superblocks, each split into 4x4-pixel subblocks. An AFBC surface is one
buffer: a header array, then the body.

- Header: 16 bytes per superblock, in row-major superblock order (no tiled headers on Midgard). Header row stride = superblocks per
  row x 16 bytes. Bytes 0-3 hold the offset in bytes from the start of the header array to the superblock's payload; bytes 4-15 hold
  sixteen 6-bit subblock sizes (subblock 0 at bit 32 of the first 64-bit half, packed upward; size 1 means "stored uncompressed").
- Body: starts at the header size rounded up to 64 bytes (v5 alignment for both header and body); its size is at least that of the
  uncompressed surface padded to whole superblocks.
- Only 16x16 superblocks, no split blocks, no wide blocks, no tiled headers, no solid-colour encoding on v5 (solid colour is v7+).
- Compressible formats on v5 (format modes): R8, R8G8, R5G6B5, R4G4B4A4, R5G5B5A1, R8G8B8, R8G8B8A8, R10G10B10A2 and the depth
  formats that map onto them (Z16 as R8G8, Z24S8/Z24X8/Z32F as R8G8B8A8); R11G11B10, 16-bit channels and S8 are not supported. BGR
  orders are compressed as their RGB equivalents with the swizzle in the descriptor. sRGB is compressed as the linear format.
- The YTR (colour transform) flag is valid only for RGB and RGBA formats.

Render-target use: AFBC RGB Render Target with Header = surface base, Body = header + body offset, Body Size = surface stride - body
offset, chunk size 9 (Mesa's constant in a 12-bit field; no source explains the unit), Sparse = 1, YUV Transform from the
modifier. Texture use: Texel ordering = 12 (AFBC), surface
pointer = header address, tagged with the YTR flag.

Erratum T76X_3542 (in the errata sets of T760 r0p0 to r0p3; the errata description names r0p0, r0p1 and r0p1_50rel0): a fragment
job writing AFBC that is hard-stopped leaves stale encoder state, which must be cleared by a GPU soft reset. The reference lists
the erratum but does not apply this workaround.

## 12. Display

Midgard has no display engine. Scan-out is done by the SoC's own display controller, which reads linear, u-interleaved or (on
controllers that support it) AFBC buffers rendered by the GPU; buffers are shared through the operating system's buffer-sharing
mechanism with the layout described by a DRM format modifier (linear, ARM_16X16_BLOCK_U_INTERLEAVED, or AFBC 16x16 with optional YTR
and sparse flags).

## 13. Video and other engines

None. Midgard has no video codec, copy engine or NPU; copies and blits are done with fragment or compute jobs.

## 14. Interrupts

### 14.1 Sources

| Line | Status registers | Bits |
|---|---|---|
| gpu | GPU_IRQ_* (0x020-0x02C) | 0 GPU fault, 7 multiple faults, 8 reset completed, 9 power changed (one), 10 power changed (all), 16 performance-counter sample completed, 17 cache clean completed |
| job | JOB_IRQ_* (0x1000-0x100C) | bit j DONE for slot j, bit 16+j FAILED for slot j |
| mmu | MMU_IRQ_* (0x2000-0x200C) | bit n page fault in AS n, bit 16+n bus error in AS n |

Each line stays high while its STATUS (RAWSTAT AND MASK) is non-zero. Masks used in normal operation:
GPU 0x00030081, JOB 0x00070007, MMU 0xFFFFFFFF (minus address spaces marked faulty).

### 14.2 Job interrupt

Top half: read JOB_IRQ_STATUS; if zero, not ours. Write JOB_IRQ_MASK = 0 and defer the rest. Bottom half:

1. status = JOB_IRQ_RAWSTAT AND the slots of interest.
2. While status != 0:
   1. For each slot j with bit 16+j set (FAILED): write JS_COMMAND_NEXT(j) = 0 (NOP) to cancel the queued chain; read JS_STATUS(j)
      and JS_HEAD/JS_TAIL(j); remove the oldest submitted chain of slot j and record it as failed.
   2. For each slot j with bit j set (DONE) and not failed: remove the oldest submitted chain of slot j and record it as done.
   3. Write JOB_IRQ_CLEAR = status. This also samples JOB_IRQ_JS_STATE for the cleared bits; read JOB_IRQ_JS_STATE and keep the
      bits of the slots in status.
   4. status = JOB_IRQ_RAWSTAT again (a second chain may have finished meanwhile).
3. For each slot that saw an event: if a chain failed, handle the error (by JS_STATUS: 0x03 STOPPED, resume later from JS_TAIL;
   0x04 TERMINATED, cancelled; >= 0x40, report a fault to the context). Otherwise, if the driver still has a chain recorded as
   queued on that slot and JS_STATE bits j and 16+j are both 0, that chain also finished: record it as done.
4. Signal completion of every done chain.
5. For each slot where a failure cancelled the queued chain, restart it (JS_COMMAND_NEXT = START) unless its context is gone.
6. Re-enable the job interrupts: JOB_IRQ_MASK = 0x00070007 (unless a reset is pending).

JOB_IRQ_JS_STATE bit j means the slot's current chain is still active and bit 16+j that its NEXT registers still hold a queued
chain (kbase). Arm's kbase uses it to count completions: chains finished on slot j = chains submitted to the slot minus bit j minus
bit 16+j. When the snapshot shows nothing active and no FAILED bit for the slot, but RAWSTAT has meanwhile raised one, kbase leaves
the last chain on the slot to be handled in the next pass, since only the last of several finished chains can be the failed one.

### 14.3 MMU interrupt

Top half: read MMU_IRQ_STATUS; if zero, not ours; write MMU_IRQ_MASK = 0. Bottom half:

1. status = MMU_IRQ_RAWSTAT.
2. While status != 0:
   1. as = index of the lowest set bit of (status OR status >> 16); mask = bit as OR bit (16 + as).
   2. Read AS_FAULTSTATUS(as) (exception type [7:0], access type [9:8], decoder/slave [10], source id [31:16]) and
      AS_FAULTADDRESS(as).
   3. Write MMU_IRQ_CLEAR = mask.
   4. If only the page-fault bit is set and the exception type is a translation fault ((type AND 0xF8) == 0xC0), try to grow a
      heap buffer (9.5). If that succeeds, continue.
   5. Otherwise the fault is fatal for the context: mark the AS faulty (add mask to a "faulty" set), disable the AS (9.4) so its
      jobs fault out with a job error, and report the fault.
   6. status = MMU_IRQ_RAWSTAT AND NOT faulty.
3. Write MMU_IRQ_MASK = NOT faulty, so a faulty AS does not raise more interrupts.
4. When a faulty AS is later re-enabled for a new context: clear its bits with MMU_IRQ_CLEAR, remove them from the faulty set,
   write MMU_IRQ_MASK = NOT faulty, then enable the AS.

### 14.4 GPU interrupt

1. Read GPU_FAULT_STATUS and GPU_IRQ_STATUS; if STATUS is zero, not ours.
2. If GPU_FAULT or MULTIPLE_GPU_FAULTS is set: read GPU_FAULT_ADDRESS, report (exception code in GPU_FAULT_STATUS[7:0]) and write
   GPU_IRQ_MASK = 0 (no further GPU interrupts until the next reset).
3. If PRFCNT_SAMPLE_COMPLETED is set: the dump finished in the L2; unless the selected coherency is full ACE (never the case on
   Midgard, which offers ACE-Lite at most) issue GPU_COMMAND = CLEAN_CACHES so the dump reaches memory; with full ACE the dump is
   complete.
4. If CLEAN_CACHES_COMPLETED is set: the post-dump clean finished; the dump is complete.
5. Write GPU_IRQ_CLEAR = the status that was read.

## 15. Power, clocks, thermal, reset

### 15.1 Core mask and core groups

L2_PRESENT has one bit per core group. With one core group use every core in SHADER_PRESENT. With more than one, panfrost powers
and uses only the first core group: it takes the cores below the second L2 bit, computed as `NOT(l2_present - 1) AND (l2_present - 2)`
applied as the shader mask. The same mask, ANDed with L2_PRESENT, selects the L2 slices to power.

Arm's kbase uses every core group (`mali_kbase_gpuprops.c`, `mali_kbase_js_affinity.c`):

1. Core group n consists of the shader cores whose bit lies between L2_PRESENT bit n (inclusive) and the next set bit of
   L2_PRESENT (exclusive); the last group takes all remaining cores. That is, the L2_PRESENT bit positions mark where each group's
   cores start in SHADER_PRESENT.
2. User space marks each job that needs its threads to be memory-coherent with each other (OpenCL work with shared data, in
   practice) as "coherent group". Such a job runs only on the cores of one group: on slot 0, or on any part with one group, the
   cores of group 0; on a part with two groups, slot 1 gets the cores of group 0 and slot 2 those of group 1, so both groups work
   in parallel. These "coherent groups" are the L2 groups of point 1 only when MEM_FEATURES bit 0 (GROUPS_L2_COHERENT) is set;
   when it is clear kbase makes every shader core a coherent group of its own (one bit of SHADER_PRESENT each), while it still
   counts core groups as L2_PRESENT bits for the slot choice (`mali_kbase_gpuprops.c`).
3. Every other job, fragment work included, may use every available core. A chain that only uses the tiler gets affinity 0 on
   parts with the XAFFINITY feature and core 0 alone without it.
4. Erratum 10676 (T600, T620 r0p1): a chain that ran only on core group 1 does not flush its cache at the end; issue
   GPU_COMMAND = CLEAN_INV_CACHES (wait for CLEAN_CACHES_COMPLETED) before reusing its memory.
5. On parts without the XAFFINITY feature (v4) a chain that uses the tiler must have shader core 0 in its affinity.

A driver that uses only group 0, like panfrost, needs none of this.

### 15.2 Power sequencing

Power-up order is L2, then shader cores, then tiler (section 7, step 8). Power-down order is the reverse in practice:

1. Write SHADER_PWROFF_LO = SHADER_PRESENT_LO; poll SHADER_PWRTRANS_LO == 0 (1 us step, 2 ms).
2. Write TILER_PWROFF_LO = TILER_PRESENT_LO; poll TILER_PWRTRANS_LO == 0 (2 ms).
3. Write L2_PWROFF_LO = L2_PRESENT_LO; poll L2_PWRTRANS_LO == 0 (continuous polling without delay, 2 ms).

The power-off writes use the full PRESENT bitmaps, not the core-group mask used for power-up. A timeout is only reported.

v5 parts can accept a power-on request while a power-off is still in progress (feature PWRON_DURING_PWROFF_TRANS); on v4 wait for
PWRTRANS to clear before powering up again.

### 15.3 Runtime power management and suspend

The reference keeps the GPU powered while jobs are queued and suspends it 50 ms after the last job (about three frames at 60 Hz).
Suspend:

1. Refuse (and retry later) if any chain is still queued or running on any slot.
2. Mask all three interrupts (JOB_IRQ_MASK, MMU_IRQ_MASK, GPU_IRQ_MASK = 0, in that order) and wait for running handlers to finish;
   from here on the handlers must ignore their line (it may be shared).
3. Power down shader cores, tiler and L2 (15.2).
4. Platform resources: for the Midgard compatibles the reference leaves clocks and the regulator on during runtime suspend
   (only the power domain follows runtime PM); gating clocks and supplies is done only for integrations that declare it safe.

Resume: re-enable the platform resources, then run the full reset sequence (soft reset, quirks, power up, MMU interrupt clear and
unmask, job interrupt clear and unmask). No register state survives; every AS binding is forgotten and rebound on the next
submission, and an active performance-counter session is marked as interrupted.

### 15.4 Frequency scaling and counters

Frequency and voltage are platform controlled (operating-point tables in the device tree); the GPU itself has no DVFS registers. The
reference samples GPU busy time every 50 ms and uses an on-demand policy (raise the clock above 45 % load, lower it below 40 %).
Busy time comes from the driver's own job accounting.

The cycle counter runs only between GPU_COMMAND = CYCLE_COUNT_START and CYCLE_COUNT_STOP; keep a use count, start it on the first
user and stop it on the last. CYCLE_COUNT_START starts both the cycle counter and the propagation of the system timestamp, so
TIMESTAMP_LO/HI advance only while it is in force (kbase register description).

**Performance counters** (manual mode):

1. Allocate a dump buffer mapped in the address space of the context that owns the counters. Size: v4 = number of core groups x
   8 blocks x 64 counters x 4 bytes; v5 = (L2 slices + index of the highest set bit of SHADER_PRESENT + 1 + 2) x 64 x 4 bytes (one
   block each for the job manager and the tiler, one per L2 slice, one per core position including absent cores). Mesa reads the
   dump as: GPU front-end (job manager) block, tiler block, one memory-system block per L2 slice, one shader-core block per core
   (it counts cores with popcount, the kernel sizes by the highest core position; the two agree only for a dense SHADER_PRESENT).
   On v4 the dump holds eight blocks per core group: four shader-core positions, tiler, L2/MMU, a reserved block, and the job
   manager in group 0 only (Arm kbase `mali_kbase_vinstr.c`; Mesa reads v4 parts in the v5 order, which does not match). Every
   block starts with a 16-byte header whose word at byte 8 is the block's enable mask. The block formats and every counter name
   and index are in [MaliMidgard.Counters.md](MaliMidgard.Counters.md).
2. Write GPU_IRQ_CLEAR = PRFCNT_SAMPLE_COMPLETED and GPU_COMMAND = PRFCNT_CLEAR.
3. Write PRFCNT_JM_EN, PRFCNT_SHADER_EN, PRFCNT_MMU_L2_EN = 0xFFFFFFFF; PRFCNT_TILER_EN = 0 if erratum 8186 applies (T600
   r0p0_15dev0), otherwise 0xFFFFFFFF. Each enable bit b turns on counters 4b to 4b + 3 of every block of its type (Arm kbase for
   Bifrost, which converts these masks), so bits 0 to 15 cover a block.
4. Write PRFCNT_CONFIG = (as << 4) | 1 (manual). Mode 2 instead writes the counters out each time a tile finishes rendering
   (kbase); no driver uses it. Selecting the secondary counter set (SHADER_CONFIG bit 3, written before PRFCNT_CONFIG) is
   possible on Midgard, but no source lists its counter names.
5. With erratum 8186: now write PRFCNT_TILER_EN = 0xFFFFFFFF.
6. To sample: write PRFCNT_BASE_LO/HI = the buffer's GPU address, GPU_IRQ_CLEAR = PRFCNT_SAMPLE_COMPLETED | CLEAN_CACHES_COMPLETED,
   GPU_COMMAND = PRFCNT_SAMPLE; wait for completion as in 14.4 (1 s limit).
7. To stop: PRFCNT_CONFIG = 0 and all four enable registers = 0.

### 15.5 Hang detection and reset

A chain that does not complete within the watchdog time (500 ms per job in the reference), an AS command that does not finish
(AS_STATUS stays active for 100 ms), or a fault that leaves the GPU unusable triggers a full reset:

1. Stop accepting new work; write JOB_IRQ_MASK = 0.
2. For every slot: JS_COMMAND_NEXT = 0 (NOP), then JS_COMMAND = SOFT_STOP (2).
3. Poll JOB_IRQ_JS_STATE until no slot reports activity (ignoring slots whose RAWSTAT bit is already set), 10 us step, 10 ms limit.
4. Run the job-interrupt bottom half once to collect chains that completed in the meantime.
5. Mark the remaining chains as guilty (the one that timed out) or innocent (to be resubmitted).
6. Forget every chain recorded on the slots (balancing the cycle-counter and power references they held).
7. Full device reset: soft reset (with hard-reset fallback), quirks, power up, MMU interrupts cleared and unmasked with every AS
   binding forgotten (the soft reset leaves the address spaces inactive; contexts are rebound on resubmission), job interrupts
   cleared but left masked, and any performance-counter session marked as interrupted.
8. Resubmit the innocent chains, then write JOB_IRQ_MASK = 0x00070007.

Contexts whose page table faulted (14.3) are not reset; their AS stays disabled and new submissions from them fail.

Arm's kbase uses a different watchdog (`mali_kbase_config_defaults.h`, `mali_kbase_js_backend.c`): every 100 ms it checks each
running chain; after one period it soft-stops the chain (to share the GPU with other contexts), after 50 periods (5 s) it
hard-stops it, and after 55 periods (5.5 s) it resets the GPU. On parts with erratum 8408 (T600) the hard stop comes after 30 s
and the reset after 45 s, and with erratum 9435 (every Midgard part) kbase soft-stops for scheduling only when at least two
OpenCL contexts or one GLES context are active. Before a reset it waits up to 3 s for the jobs to stop. On T600 parts with
errata 8401 or 9510, and on T760 r0p0 to r0p3 with T76X_3542 when the stopped chain was a fragment chain writing AFBC, it
soft-resets the GPU after every hard stop.

### 15.6 Thermal

No thermal sensor or throttling register exists in the GPU; thermal management is done by the SoC through the operating-point
tables and the clock.

## 16. Quirks and workarounds

Per-model feature flags and errata sets are tabulated in [MaliMidgard.Registers.md](MaliMidgard.Registers.md) (sections "Hardware
errata by model" and "Feature flags per model", from mainline Linux) and, per exact revision from Arm's own driver, in
[MaliMidgard.Errata.md](MaliMidgard.Errata.md). The workarounds with an effect on the driver:

| Condition | Action |
|---|---|
| Erratum 8443 or 11035 (T600, T620 r0p1) | SHADER_CONFIG bit 16 (LS pause buffer disable) |
| Erratum 10327 (T620 r0p1) | SHADER_CONFIG bit 6 (disable occlusion-query discard) |
| Erratum 10797 (T720) | SHADER_CONFIG bit 25 (enable texture-gradient flags) |
| GPUCORE_1619 absent and product id < 0x750 (T600 except r0p0_15dev0, T620, T720) | SHADER_CONFIG bit 18 (disable attribute type check) |
| GPUCORE_1619 absent and 0x750 <= product id <= 0x880 (T760 to T880) | SHADER_CONFIG bit 16 (allow attribute types) |
| Erratum T76X_3953 (T760, T820, T830, T860, T880) | TILER_CONFIG bit 0 (tiler clock-gate override), read-modify-write |
| T860 or T880 with GPU_ID[15:0] >= 0x2000 (r2p0 and later) | JM_CONFIG = 0x3F << 3 (job throttle limit 0x3F) |
| Erratum 10649 (T600, T620, T720) | JS_CONFIG bit 10 (START_MMU) on every chain |
| Erratum 8186 (T600 r0p0_15dev0) | Enable tiler performance counters only after PRFCNT_CONFIG (15.4) |
| No job-chain disambiguation (v4) | Queue one chain per slot at a time (the NEXT registers exist, but stops cannot target one chain); plain HARD_STOP/SOFT_STOP |
| Erratum 10883 (every Midgard part) | A job-completion interrupt can be lost. The reference takes no specific action; its per-chain watchdog (15.5) is what recovers such a chain |
| Erratum 9435 (every Midgard part) | A soft stop does not complete until the compute endpoint's four queued tasks finish. No specific action in the reference beyond its 10 ms soft-stop wait |
| Erratum T76X_3542 (T760 r0p0 to r0p3) | After hard-stopping a fragment job that writes AFBC, soft-reset the GPU to clear the AFBC encoder state (described by the errata list; the reference does not implement it) |
| Amlogic Meson GXM (T820, `amlogic,meson-gxm-mali`) | PWR_KEY = 0x2968A819 then PWR_OVERRIDE1 = 0x00200FFF, before power-up and after every reset |
| T600 product id 0x6956 | Treat as 0x0600 |
| Products with max_4x_msaa (T600, T720, T820, T830) | Do not offer more than 4 samples |
| Products without hierarchical tiling (T720, T820, T830) | Flat tiler sizing and hierarchy-mask encoding (10.6) |
| v5 tile buffer | Use half the tile buffer as the per-tile budget; double the tile when it would be < 16 pixels |
| Multiple core groups | Use only the first core group (15.1) |
| Fixed-function blend using destination alpha on an RT without alpha | Replace destination alpha by one before translating (11.7) |
| Sampler compare function | Flip the comparison (11.5) |
| Lines, provoking vertex | Primitive "first provoking vertex" = 1 and Draw "flat shading vertex" chooses (inverse of Bifrost) |
| T760 before r1p0 | At most 8 samples per pixel (16x MSAA broken) |
| v4 (T600, T620, T720) | Do not offer Z16 as a depth format (fails conformance tests on T720; the reference disables it on all v4) |
| Occlusion queries without MSAA | Sum the per-core counters (one 64-bit counter per core position) and divide by 4 when the pass is single-sampled; Mesa does this on v4 and v5. No source says why the hardware counts four (presumably once per sample of a fixed 4-sample pattern; section 19) |
| Compute workgroup size | The reference advertises at most 128 invocations per workgroup: with the maximum register use only 64 threads fit, and kernels that need 128 must be compiled with fewer registers |
| Erratum 10471 (all v4) | Texture fetches with explicit gradients ignore the sampler's LOD clamps and bias: apply them in the shader |
| T600, T620 (shader compiler quirk "broken blend loads", issues 10607 and 10632) | Typed tile-buffer loads in blend shaders are broken: unpack in software |
| T600, T620, T720, T760 (compiler quirk "no upper ALU") | The upper ALU bundle tags must not be used for the writeout bundle (INSTR_INVALID_ENC otherwise) |
| T720, T820, T830 (inter-pipe register aliasing, BASE_HW_FEATURE_INTERPIPE_REG_ALIASING) | Texture output registers alias work registers r0/r1 and texture inputs alias load/store registers r26/r27: register allocation must respect it |

SHADER_CONFIG is written only when at least one of its bits is needed; TILER_CONFIG is always written back; JM_CONFIG only when
needed. The Registers companion gives the one-line description the mainline errata list carries for every issue.

Arm's kbase r18p0 implements workarounds for many of the issues that mainline lists without one. They apply to the revisions given
in [MaliMidgard.Errata.md](MaliMidgard.Errata.md):

| Issue | Parts (kbase) | kbase action |
|---|---|---|
| 6367 | T600 | Use AS command FLUSH (4) for the fault path; after a synchronous flush, wait about 1000 GPU cycles (CYCLE_COUNT advance) so the write buffer drains before memory is reused |
| 6787 | T600 | A chain that ends with any status other than DONE does not flush the cache: issue GPU_COMMAND = CLEAN_INV_CACHES and wait for CLEAN_CACHES_COMPLETED before the chain's memory is reused (also done for chains submitted without an end flush) |
| 8245 | T600 r0p0_15dev0 | Using an AS in unmapped mode requires a GPU reset afterwards: on a bus fault, or on a fatal page fault that also shows a bus fault, kbase starts the soft reset before switching the faulting AS to unmapped, so that unrelated jobs are evicted first (`mali_kbase_mmu.c`) |
| 8316 | T600 r0p0_15dev0 | kbase expects every allocation and every growth to be a multiple of 4 pages (16 KiB), so a valid and an invalid page never share a 16 KiB block; because a misbehaving job can still trigger the deadlock, from each soft stop until the stopped chain completes it issues AS_COMMAND = UNLOCK on that AS every 5 ms to force the uTLBs to reload (`mali_kbase_mmu.c`, `backend/gpu/mali_kbase_jm_hw.c`) |
| 8394 | T600 r0p0_15dev0 | Never hard-stop a tiler chain |
| 8401, 9510 | T600 | After a hard stop, soft-reset the GPU |
| 8408 | T600 | Never soft-stop a chain containing tiler jobs; use the longer watchdog times of 15.5 |
| 8987 | T600 r0p0_15dev0 | Run compute only on slot 2 and never run slot 2 at the same time as slots 0 and 1 |
| 9435 | every Midgard part | Soft-stop for scheduling only with two or more OpenCL contexts or one GLES context (15.5) |
| 9630 | T600 r0p0_15dev0 | The MMU may not re-read updated page-table entries, raising repeated faults for one address: after every lock-and-flush AS command kbase issues AS_COMMAND = UNLOCK twice to flush the MMU and uTLBs (`backend/gpu/mali_kbase_mmu_hw_direct.c`). Mainline instead treats a fault on an already-backed heap chunk as handled (9.5); doing both is safe |
| 10649 | T600, T620, T720 | JS_CONFIG.START_MMU on every chain |
| 10676 | T600, T620 r0p1 | Clean and invalidate the caches after a chain that ran only on core group 1 (15.1) |
| 10817, 10959 | T620 | A soft-stopped fragment chain that fails with TILE_RANGE_FAULT finished: report it as DONE (10.4) |
| 10883 | every Midgard part | Re-examine a slot whose JS_STATE shows an active current chain while JS_STATUS reads 0 (10.4) |
| 10969 | T600 r0p0 (status 1 and 2) | Clamp the restart tile of a soft-stopped fragment chain that failed with TILE_RANGE_FAULT and rerun it once (10.4) |
| 11020, 11024 | T600, T620 r0p1/r1p0, T760 r0p0 to r0p2 | Tile-list corruption: when a fragment chain fails with DATA_INVALID_FAULT from the polygon-list reader (fault source id 0x03) or with JOB_WRITE_FAULT, "replay" the render pass: reset every job's status word to 0, turn the vertex jobs into null jobs (their output already exists), set the barrier bit on the first job, offset the job indices, reset the tiler context's heap pointer and hierarchy mask (10.6), run the tiler chain again and then the fragment chain; at most 15 attempts (`mali_kbase_replay.c`) |
| T76X_3542 | T760 r0p0 to r0p3 | After hard-stopping a fragment chain that writes AFBC, soft-reset the GPU |
| TMIX_8438 | every Midgard part | Report STOPPED on a chain that was hard-stopped as TERMINATED |

The issues of the Errata companion that do not appear in either table have no driver action in kbase either: most concern the
shader compiler, which carries its own workarounds.

## 17. Kernel-to-user interface

The Linux panfrost driver exposes these ioctls (DRM driver commands, numbered from the DRM driver base):

| Nr | Name | Purpose |
|---|---|---|
| 0x00 | SUBMIT | Submit one job chain: `jc` (GPU address of the first job), input sync objects, one output sync object, buffer handles referenced, requirements (bit 0 FS: fragment slot, else slot 1; bit 1 CYCLE_COUNT: keep the cycle counter running), JM context handle |
| 0x01 | WAIT_BO | Wait (with timeout) until a buffer is idle |
| 0x02 | CREATE_BO | Create a buffer: size, flags (bit 0 NOEXEC, bit 1 HEAP growable, bit 2 WB_MMAP cached CPU mapping); returns handle and GPU offset. A HEAP buffer must be NOEXEC and is rounded up to 2 MiB |
| 0x03 | MMAP_BO | Get a CPU mmap offset |
| 0x04 | GET_PARAM | Read a parameter (list below) |
| 0x05 | GET_BO_OFFSET | GPU address of a buffer |
| 0x06 | PERFCNT_ENABLE | Enable/disable the performance counters for the caller (debug) |
| 0x07 | PERFCNT_DUMP | Sample and copy the counter dump to user memory (debug) |
| 0x08 | MADVISE | Mark a buffer purgeable or needed |
| 0x09 | SET_LABEL_BO | Debug label for a buffer |
| 0x0A | JM_CTX_CREATE | Create a scheduling context with a priority (low, medium, high; high needs privilege) |
| 0x0B | JM_CTX_DESTROY | Destroy a context, stopping its jobs |
| 0x0C | SYNC_BO | CPU cache maintenance on a cached buffer range |
| 0x0D | QUERY_BO_INFO | Buffer properties |

GET_PARAM parameters, in enum order from 0: GPU product id, GPU revision, shader present, tiler present, L2 present, stack present,
AS present, JS present, L2 features, core features, tiler features, mem features, MMU features, thread features, max threads, thread
max workgroup size, thread max barrier size, coherency features, texture features 0 to 3, JS features 0 to 15, number of core groups,
thread TLS alloc, AFBC features, system timestamp, system timestamp frequency, allowed JM context priorities, selected coherency.
The register-backed parameters return the raw register values read at probe time.

Each open file gets its own address space (page table); buffers are mapped at kernel-chosen GPU addresses in the range 32 MiB to
4 GiB, with the executable-buffer placement rule of 9.6. A crash-dump facility writes register and buffer contents in a container
whose magic is the ASCII string "PANF" (0x464E4150).

## 18. Implementation checklist

1. **Probe**: map registers, enable clocks/regulators/domains, deassert resets, soft reset. Read GPU_ID and the feature registers;
   check the product table and errata selection on every supported board. Test: GPU_ID decodes, reset completes, SHADER/L2/TILER
   PRESENT are sane.
2. **Power**: implement the quirk writes and the L2/shader/tiler power-up and power-down sequences. Test: READY bitmaps match the
   requested masks; repeated power cycles succeed.
3. **MMU**: page-table allocator for the Mali LPAE format, AS binding (UPDATE), lock/flush sequences, fault interrupt. Test: bind an
   AS, map a page, run a write-value job into it (step 4) and read the value back; access an unmapped page and get a translation fault
   (0xC0-0xC3) with the right address.
4. **Job manager, minimal**: submit a one-job chain with a write-value job (type 2, value type 3 zero, or 1 cycle counter) on slot 1;
   take the DONE interrupt. Test: memory written, JS_STATUS reads 0x01; deliberately bad descriptor gives FAILED and a fault code.
5. **Interrupt robustness**: two chains queued on one slot (v5), completion with a single interrupt, error with a queued chain
   behind it, soft/hard stop, the watchdog and full reset path. Test: no lost or double completions under load.
6. **Compute**: compute job with a trivial shader writing to a buffer (needs the Midgard ISA, see [MaliShaderIsa.md](MaliShaderIsa.md)),
   Local Storage, uniform buffers. Test: results match for several workgroup shapes (invocation packing).
7. **Clear-only render pass**: fragment job with an SFBD (v4) or MFBD (v5), tiler disabled, clear colour, linear then u-interleaved
   colour surface. Test: surface contents equal the clear colour; tile bounds respected.
8. **Triangle**: vertex job + tiler job + write-value job chain, polygon list and tiler heap (growable), fragment shader, RSD, viewport,
   fixed-function blending off. Test: rendered image against a reference; both hierarchical and flat tiler sizing on parts of each
   kind.
9. **Textures**: texture descriptors with surface lists, samplers, u-interleaved layout, mipmaps, cube maps, arrays, compressed formats
   gated by TEXTURE_FEATURES_0. Test: sample every layout/format against a CPU reference.
10. **Depth/stencil, MSAA, blending, multiple render targets (v5), AFBC (v5)**. Test each against reference images; check tile-size
    selection with large pixel formats and several targets.
11. **Performance counters, devfreq, runtime suspend/resume**. Test: suspend while idle, resume and render again; counters non-zero.

## 19. Open gaps

The Midgard shader ISA, blend-shader calling conventions and the shader-side ABI (uniform/varying/attribute access) are described
in [MaliShaderIsa.md](MaliShaderIsa.md), not here.

Searched for every gap below: mainline Linux (panfrost, io-pgtable-arm, the device trees), Mesa (panfrost genxml, lib, gallium
driver, compiler, perf database), Mesa Amber, Arm's kbase r18p0 for Midgard and the Bifrost and Valhall kbase in the Rockchip vendor
kernel (register map, gpuprops, hw issue and feature tables, power, job, MMU, replay, vinstr and gator sources, the Bifrost and
Valhall software-model register values, which list no Midgard part), and the other reference trees. Arm has not published a Midgard
architecture or register specification; its product errata notices for these GPUs are not public.

**Not needed by a driver.** A driver works without knowing these; the document gives the value or rule that the reference
drivers use, which is enough to program the hardware. Each is still unexplained by any public source:

- What a byte or 16-bit register access does, and whether HI may be written before LO for 64-bit pairs: drivers use only
  aligned 32-bit accesses, LO first (section 6).
- AS_PRESENT and MMU_FEATURES (address-space count, VA and PA widths) per product: a driver reads both registers (9.1); only
  kbase's 33-bit VA flag for T720, T820 and T830 is known per product.
- 1 GiB level-1 block entries in the Mali LPAE table: allowed by the format, never written by any driver; use 4 KiB and 2 MiB
  entries (9.2).
- The bit meaning of AS_MEMATTR bytes other than 0x48, 0x4D, 0x4F, 0x88 and 0x8D, and whether AS_TRANSCFG (+0x30) is decoded on
  Midgard: program mainline's value and do not write AS_TRANSCFG (9.3, 9.4).
- The width of the JS_CONFIG thread-priority field and the effect of values other than 8: both drivers write 8 (10.2).
- FAULTSTATUS source-id values other than 0x03 (the polygon-list reader): only diagnostic; the fault is handled by its exception
  code and address (14.3).
- GPU_STATUS bits other than 2 and 7, PWR_OVERRIDE0, SHADER_CONFIG bit 4, the effect of JM_CONFIG bits 0 and 1 and of
  L2_MMU_CONFIG.ALLOW_SNOOP_DISPARITY, and JOB_IRQ_THROTTLE's reset value: no driver uses them, and the Registers companion gives
  the values to write (section 7, step 7).
- TEXTURE_FEATURES_3 on Midgard: a Bifrost register that the Midgard kbase never reads; format support comes from
  TEXTURE_FEATURES_0..2 and the architecture (5.1).
- The secondary performance-counter set (SHADER_CONFIG bit 3) and header words 0, 1 and 3 of each counter block: kbase copies
  the header without interpreting it and the primary set is fully named (Counters companion).
- Erratum descriptions known only by number (11051, 11054, T76X_1909, T76X_3086, T76X_3700, T76X_3793, T76X_3960, T76X_3966,
  T76X_3979, TMIX_7891, T720_1386): kbase takes no kernel action for them, so they are presumed to concern the shader compiler.
- The "tiled linear" block format (value 1), the geometry and fused job types and the cache-flush job: defined in the
  descriptor set and used by no driver on Midgard (9.7, 10.3).
- Bit 21 of the pixel format word: write 0 (Formats companion).
- How many bytes a write-value "zero" job writes, and whether Polygon List Size means the body or header plus body: allocate
  header plus body and let the zero job clear the header, as Mesa does (10.3, 10.6).
- The exact flat-tiling sizes and bin limit, the internal format of the polygon list and tiler heap, and the meaning of the
  0xA0000000 word of an empty flat-tiling polygon list: the hardware writes and reads these itself; Mesa's (oversized) sizes and
  the fixed word are what a driver needs (10.6).
- What the tiler weights do and the meaning of tiler-context bit 16: write the weights as 0 and leave the bit clear, as Mesa
  does (10.6).
- The unit of the AFBC render-target chunk size (value 9) and the purpose of the v5 "legacy blend shader" word: use Mesa's
  values (11.6, 11.11).
- What a render target without alpha returns for destination alpha, and why single-sampled occlusion counts are four times
  too high: substitute one for destination alpha and divide the count by 4, as Mesa does (11.7, 16).
- Why executable buffers must not start or end at a 4 GiB boundary: follow the placement rule (9.6).

**Needs a hardware test** (the expected behaviour is documented above from the sources, but nothing in this document has been
checked on real hardware):

- Power-up order: panfrost enables the power domain before the GPU supply, Arm's Rockchip code the supply before the domain
  (section 7). Both work on their boards; which order the GPU itself requires is not stated. Experiment: on a board with
  separately controlled supply and domain, bring the GPU up in each order and check GPU_ID and a soft reset.
- Identification against [MaliMidgard.Errata.md](MaliMidgard.Errata.md): the exact GPU_ID values, notably the status nibbles (T760
  r0p1_50rel0 = 0x07500019) where kbase and mainline disagree (1.2).
- THREAD_FEATURES layout on any part where it reads non-zero: kbase's [23:16] tasks per core against Mesa's [31:24] (5.1).
- L2_FEATURES fields against the documented cache sizes of a few SoCs, and TILER_FEATURES bit 5 (5.1).
- TEXTURE_FEATURES_0..2 and JSn_FEATURES bit meanings (Registers companion).
- JOB_IRQ_JS_STATE (bit j current, bit 16+j queued) with two chains queued on one slot (14.2).
- JS_XAFFINITY: a tiler-only chain with JS_AFFINITY_NEXT = 0 on a v5 part (15.1).
- Interrupt wiring: the soft-reset check of section 7 (RAWSTAT set but no interrupt) on each board, and level-triggered behaviour.
- AS_MEMATTR: both the mainline value 0x888D88 and kbase's 0x8D884D4F48 on the same part (9.3).
- TIMESTAMP advancing only between CYCLE_COUNT_START and CYCLE_COUNT_STOP (15.4).
- The v4 performance-counter dump order (eight blocks per core group) and the enable-bit granularity (Counters companion).
- Use of the second core group with the kbase affinity rules on a part with two core groups (two bits in L2_PRESENT), and kbase's
  per-core coherent groups when MEM_FEATURES bit 0 is clear (15.1).
- The kbase errata workarounds of section 16 on the affected revisions, and the 16 MiB executable alignment (9.6; whether a shader
  buffer may exceed 16 MiB is unverified).
- Linear and u-interleaved row strides below 64 bytes (only the format alignment, as Mesa accepts for imported surfaces, 9.7).
