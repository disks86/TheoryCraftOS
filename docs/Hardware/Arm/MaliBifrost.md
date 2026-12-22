# Arm Mali Bifrost (G31, G51, G52, G71, G72, G76)

Hardware reference for the Arm Mali Bifrost GPUs driven through the job manager (JM) interface: architecture version 6
(Mali-G71, Mali-G72) and version 7 (Mali-G31, Mali-G51, Mali-G52, Mali-G76). It covers the register interface, power and reset,
the MMU and its page tables, job chains and their descriptors, the tiler heap, indexed-vertex (IDVS) jobs, the framebuffer and
texture descriptors, and the per-chip quirks.

Companion files:

- [MaliBifrost.Registers.md](MaliBifrost.Registers.md): every register with offset, access and fields; the exception codes.
- [MaliBifrost.Descriptors.md](MaliBifrost.Descriptors.md): every in-memory descriptor (jobs, draws, shaders, textures,
  samplers, framebuffer, render targets, tiler) as v6 and v7 bit layouts, and every enumeration (formats, job types, modes).
- [MaliBifrost.Counters.md](MaliBifrost.Counters.md): the performance counter layout of each chip.

Related documents: [MaliMidgard.md](MaliMidgard.md) (the v4/v5 predecessor, same job manager), [MaliValhallJm.md](MaliValhallJm.md)
(the v9 successor with the same job manager and a new descriptor set), [MaliValhallCsf.md](MaliValhallCsf.md) (v10+ command stream
front-end), [MaliShaderIsa.md](MaliShaderIsa.md) (the instruction sets; Bifrost is in
[MaliShaderIsa.Bifrost.md](MaliShaderIsa.Bifrost.md)), [MaliUtgard.md](MaliUtgard.md)
and [EthosU.md](EthosU.md).

## Contents

1. [Scope and identification](#1-scope-and-identification)
2. [Sources](#2-sources)
3. [Hardware overview](#3-hardware-overview)
4. [Bus resources](#4-bus-resources)
5. [Register reference](#5-register-reference)
6. [Access patterns](#6-access-patterns)
7. [Initialization](#7-initialization)
8. [Firmware](#8-firmware)
9. [Memory management](#9-memory-management)
10. [Command submission](#10-command-submission)
11. [Rendering and compute state](#11-rendering-and-compute-state)
12. [Display](#12-display)
13. [Video and other engines](#13-video-and-other-engines)
14. [Interrupts](#14-interrupts)
15. [Power, clocks, thermal, reset](#15-power-clocks-thermal-reset)
16. [Quirks and workarounds](#16-quirks-and-workarounds)
17. [Kernel-to-user interface](#17-kernel-to-user-interface)
18. [Implementation checklist](#18-implementation-checklist)
19. [Open gaps](#19-open-gaps)

## 1. Scope and identification

### Chips

| Product | Arch (major.minor) | Linux product id (GPU_ID[31:16] & 0xF00F) | Mesa product id (arch major, arch minor, product major) | Linux model name |
|---|---|---|---|---|
| Mali-G71 | v6 | 0x6000 | (6, 0, 0) | g71 |
| Mali-G72 | v6 | 0x6001 | (6, 2, 1) | g72 |
| Mali-G51 | v7 | 0x7000 | (7, 0, 0) | g51 |
| Mali-G76 | v7 | 0x7001 | (7, 2, 1) | g76 |
| Mali-G52 | v7 | 0x7002 | (7, 2, 2) | g52 |
| Mali-G52 r1 | v7 | 0x7002 | (7, 4, 2) | g52 |
| Mali-G31 | v7 | 0x7003 | (7, 0, 3) | g31 |

Arm's own driver (kbase) and its errata lists use internal codenames: TMIX = G71, THEX = G72, TSIX = G51, TNOX = G76,
TGOX = G52, TDVX = G31 (kbase `mali_kbase_core_linux.c` product-name table and `mali_kbase_hw.c` revision tables).

Both drivers also accept Valhall JM parts (Mali-G57 0x9001/0x9003/0x9093, Mali-G68 0x9004) through the same register interface;
those are described in [MaliValhallJm.md](MaliValhallJm.md).

### Reading GPU_ID

GPU_ID (offset 0x0000, read-only) has this layout:

| Bits | Field | Notes |
|---|---|---|
| 31:28 | Architecture major | 6 or 7 for Bifrost. Mesa derives its "arch" (`PAN_ARCH`) from this field. |
| 27:24 | Architecture minor | |
| 23:20 | Architecture revision | |
| 19:16 | Product major | |
| 15:12 | Version major (rN) | |
| 11:4 | Version minor (pM) | |
| 3:0 | Version status | Engineering release status; 0 on production silicon. |

Decoding rules:

- Linux splits GPU_ID into a 16-bit product id (bits 31:16) and a 16-bit revision (bits 15:0). For Bifrost and later (any id with
  bits 15:12 of the product id non-zero) it compares only the bits selected by 0xF00F, i.e. architecture major and product major,
  so that the architecture minor and revision fields do not split one product into several.
- Mesa forms a product key `arch_major << 16 | arch_minor << 8 | product_major` and looks it up exactly; that is how it tells
  Mali-G52 (7.2.2) from Mali-G52 r1 (7.4.2), which differ in tile-buffer size.
- A revision rNpM with status s is `N << 12 | M << 4 | s`. A per-revision quirk list applies when the revision matches exactly,
  or when it matches with the status nibble cleared.

### Per-chip model data

Tile-buffer sizes and throughput figures used by the user-mode driver (Mesa `model/pan_model.c`):

| Model | Colour tile buffer (bytes) | Depth tile buffer (bytes) | Pixels/clk | Texels/clk | FMA/clk | Anisotropic filtering |
|---|---|---|---|---|---|---|
| G71 | 4096 | 4096 | 1 | 1 | 12 | not supported |
| G72 | 8192 | 4096 | 1 | 1 | 12 | from r0p3 |
| G51 | 8192 | 8192 | 2 | 2 | 12 | from r1p1 |
| G31 | 8192 | 8192 | 2 | 2 | 8 | all revisions |
| G76 | 16384 | 8192 | 2 | 2 | 24 | all revisions |
| G52 | 16384 | 8192 | 2 | 2 | 24 | all revisions |
| G52 r1 | 8192 | 8192 | 2 | 2 | 24 | all revisions |

The rates are per shader core, from Arm's datasheets as Mesa records them. Mesa uses the counter layout of G52 for G52 r1.

Fallbacks Mesa uses when the kernel does not report a value: maximum threads per core 384 on v6 and 768 on v7 (Mesa notes G31 is
really 512); registers per core = max threads x 64 on v6 and x 32 on v7.

### Feature table (Linux `panfrost_features.h`)

| Feature | G71 | G72 | G51 | G52 | G76 | G31 | Meaning |
|---|---|---|---|---|---|---|---|
| JOBCHAIN_DISAMBIGUATION | yes | yes | yes | yes | yes | yes | JS_CONFIG bit 11 and the conditional stop commands work, so two chains may be queued per slot |
| PWRON_DURING_PWROFF_TRANS | yes | yes | yes | yes | yes | yes | A power-on may be issued while a power-off is still in transition (not used by Linux) |
| XAFFINITY | yes | yes | yes | yes | yes | yes | JS_XAFFINITY exists (not written by Linux) |
| THREAD_GROUP_SPLIT | yes | yes | yes | yes | yes | yes | The Invocation thread-group-split field is honoured |
| FLUSH_REDUCTION | yes | yes | yes | yes | yes | yes | LATEST_FLUSH_ID / JS_FLUSH_ID_NEXT / JS_CONFIG bit 14 |
| PROTECTED_MODE | yes | yes | yes | yes | yes | yes | Protected (secure) rendering exists; not used by Linux |
| PROTECTED_DEBUG_MODE | no | yes | yes | yes | yes | yes | Not used by Linux |
| AARCH64_MMU | yes | yes | yes | yes | yes | yes | AS_TRANSCFG accepts the AArch64 4K page-table format |
| COHERENCY_REG | yes | yes | yes | yes | yes | yes | COHERENCY_FEATURES/ENABLE exist |
| IDVS_GROUP_SIZE | no | no | no | yes | yes | no | JM_CONFIG[21:16] IDVS group size is programmed |
| TLS_HASHING | no | no | no | no | yes | yes | SHADER_CONFIG bit 17 must be set |
| 3BIT_EXT_RW_L2_MMU_CONFIG | no | no | no | no | yes | yes | L2_MMU_CONFIG uses 3-bit read/write limit fields |

Arm's kbase driver gives TLS_HASHING (g29p1 `mali_base_hwconfig_features.h`) and the 3-bit L2_MMU_CONFIG layout (g29p1
`backend/gpu/mali_kbase_l2_mmu_config.c`, a per-product table, not a feature bit) to G52 and G76, not to G31 and G76: in kbase
G31 (TDVX, product 7.3 = Linux 0x7003) has neither TLS hashing nor IDVS, while G52 (TGOX, product 7.2 = Linux 0x7002) has both,
plus the CORE_FEATURES and THREAD_TLS_ALLOC registers (product codes from the kbase user-API header `gpu/mali_kbase_gpu_id.h`). The same G31/G52 swap appears in the errata (TGOX_R1_1234, section 16): Linux attaches to G31 what
kbase attaches to the part whose codename is TGOX, i.e. G52. kbase is Arm's own driver and its codename tables are consistent
with each other; mainline Linux (and Mesa, which reads the kernel's view) follows the Linux table. A driver that wants to be safe
on both readings can set TLS_HASH_ENABLE on G31, G52 and G76 only after testing each on hardware (see Open gaps).
kbase also lists PROTECTED_DEBUG_MODE for every Bifrost part except G71, as Linux does.

### Device-tree compatibles

The Linux driver binds to these compatibles. The generic Bifrost string is `arm,mali-bifrost`; SoC strings carry quirks.

| Compatible | Supplies | Power domains | PM features | Other |
|---|---|---|---|---|
| `arm,mali-bifrost` | `mali` | 1 optional | none | |
| `amlogic,meson-g12a-mali`, `amlogic,meson-gxm-mali` | `mali` | none | none | PWR_OVERRIDE1 vendor quirk |
| `renesas,r9a08g046-mali`, `renesas,r9a09g047-mali` | `mali` | 1 | runtime clock and reset control | |
| `allwinner,sun50i-h616-mali` | `mali` | 1 | runtime clock and reset control | |
| `mediatek,mt8183-mali` | `mali`, `sram` | `core0`-`core2` | none (old binding, no DVFS) | |
| `mediatek,mt8183b-mali` | `mali` | `core0`-`core2` | clock off and regulator off in system suspend | |
| `mediatek,mt8186-mali` | `mali` | `core0`, `core1` | clock off, regulator off | |
| `mediatek,mt8188-mali` | `mali` | `core0`-`core2` | clock off, regulator off | forces AArch64 page tables |
| `mediatek,mt8192-mali` | `mali` | `core0`-`core4` | clock off, regulator off | forces AArch64 page tables |
| `mediatek,mt8370-mali` | `mali` | `core0`, `core1` | clock off, regulator off | forces AArch64 page tables |

The same driver also binds `arm,mali-t604` to `arm,mali-t880` (Midgard) and `arm,mali-valhall-jm`. The Amlogic entries are listed
before the generic ones so that they win. "Power domains: none/1" means a single domain (or none) attached by the platform core;
the named lists are attached explicitly and the device-tree count must match exactly.

GPU behind each SoC compatible:

| SoC (compatible) | GPU | Source |
|---|---|---|
| Amlogic G12A / GXM | Mali-T820 (GXM, Midgard), Mali-G31 and Mali-G52 | Linux driver comments; all need the PWR_OVERRIDE1 value |
| MediaTek MT8183 (`mt8183-mali`, `mt8183b-mali`) | Mali-G72 MP3 | LKML review of the 2023 MT8186 panfrost series |
| MediaTek MT8186 | Mali-G52 MC2 2EE (two cores, two execution engines each) | Same LKML series |
| MediaTek MT8188 | Mali-G57 MC3, product id 0x9093 (Valhall) | Linux |
| MediaTek MT8192 | Mali-G57, product id 0x9003 (Valhall) | Linux |
| MediaTek MT8370 | Valhall: its device tree pairs `mediatek,mt8370-mali` with `arm,mali-valhall-jm` | Linux `mt8370.dtsi` and binding |
| Allwinner H616 (`sun50i-h616-mali`) | Mali-G31 MP2 | LKML "drm/panfrost: enable G31 on H616" series (2025) |
| Renesas RZ/G3E (`r9a09g047-mali`) | Mali-G52 | LKML RZ/G3E GPU patches (2025) |
| Renesas RZ/G3L (`r9a08g046-mali`) | Mali-G31 | LKML RZ/G3L GPU patches (2026: binding patch and "arm64: dts: renesas: r9a08g046: Add Mali-G31 GPU node"); register window 0x108B0000, size 0x10000, four interrupts `job`, `mmu`, `gpu`, `event` |

The Linux binding `arm,mali-bifrost.yaml` also lists SoC compatibles that the driver does not match itself; it binds them through
the generic `arm,mali-bifrost` string that follows (MT8365, RTD1619, R9A07G044/054, R9A09G056/057, PX30, RK3562, RK3568, RK3576,
Exynos 850); read GPU_ID on those. The AArch64 page-table quirk in the table above
is therefore a Valhall concern in practice. It is refused (probe fails) if the GPU lacks the AARCH64_MMU feature.

## 2. Sources

Linux 21eda3ea (7.4-rc7):

- `drivers/gpu/drm/panfrost/panfrost_regs.h`: register offsets and bit fields.
- `drivers/gpu/drm/panfrost/panfrost_gpu.c`: reset, feature probing, quirk registers, power sequencing, cache maintenance.
- `drivers/gpu/drm/panfrost/panfrost_features.h`, `panfrost_issues.h`: per-model features and errata.
- `drivers/gpu/drm/panfrost/panfrost_job.c`, `panfrost_job.h`: job slots, submission, interrupt handling, reset.
- `drivers/gpu/drm/panfrost/panfrost_mmu.c`: address spaces, lock regions, MMU commands, fault handling, heap growth.
- `drivers/iommu/io-pgtable-arm.c`: the Mali LPAE page-table format.
- `drivers/gpu/drm/panfrost/panfrost_device.c`, `panfrost_device.h`: bring-up order, runtime PM, exception codes.
- `drivers/gpu/drm/panfrost/panfrost_drv.c`, `include/uapi/drm/panfrost_drm.h`: compatibles, ioctls and parameters.
- `drivers/gpu/drm/panfrost/panfrost_gem.c`: buffer placement rules.
- `drivers/gpu/drm/panfrost/panfrost_perfcnt.c`, `panfrost_devfreq.c`, `panfrost_dump.c`: counters, DVFS, crash dumps.

Mesa 3a97c266 (27.0.0-devel):

- `src/panfrost/genxml/v6.xml`, `v7.xml`: descriptor layouts (expanded in the Descriptors companion).
- `src/panfrost/model/pan_model.c`, `pan_model.h`: GPU_ID decoding and per-model data.
- `src/panfrost/lib/pan_props.c`, `pan_props.h`: decoding of the feature registers, tile-buffer budgets.
- `src/panfrost/lib/pan_desc.c`, `pan_desc.h`: framebuffer, render target, tiler context and local storage emission.
- `src/panfrost/lib/pan_fb.c`: tile-size selection.
- `src/panfrost/lib/pan_jc.h`: job-chain construction and scoreboarding.
- `src/panfrost/lib/pan_encoder.h`, `pan_scratch.c`: workgroup packing, stack sizing.
- `src/panfrost/lib/pan_samples.c`: sample-position tables.
- `src/panfrost/lib/pan_texture.c`, `pan_format.c`, `pan_format.h`: texture descriptors, surface payloads, pixel format encoding.
- `src/panfrost/lib/pan_layout.c`, `pan_mod.c`, `pan_afbc.h`, `src/panfrost/shared/pan_tiling.c`: image layouts, AFBC, u-interleaved tiling.
- `src/panfrost/lib/kmod/panfrost_kmod.c`: how user mode reads the kernel parameters.
- `src/panfrost/lib/pan_props.h`, `pan_layout.h`, `pan_mod.c`: tile-buffer budgets, row-stride and AFBC level sizing rules.
- `src/gallium/drivers/panfrost/pan_jm.c`, `pan_cmdstream.c`, `pan_device.c`: how draws, compute dispatches, attribute buffers,
  fragment jobs and the shared tiler heap are built.
- `src/panfrost/vulkan/jm/*.c` (panvk, built for v6 and v7): the same job types used from Vulkan (Write Value jobs for queries
  and events, Null jobs, indirect dispatch placeholders).
- `src/panfrost/perf/database/hardwarelayout/Mali-G*.xml`: counter layouts.
- `include/uapi/drm/drm_fourcc.h` (Linux): the AFBC sparse layout rule.

Arm Mali kbase driver (Arm's own kernel driver, GPL), as shipped in the Rockchip kernel tree:

- Release g29p1-12eac0 (`drivers/gpu/arm/bifrost`): `hw_access/regmap/mali_kbase_regmap_jm.c`, `regmap_jm_macros.h`,
  `hw_access/mali_kbase_hw_access_regmap.h` (register map per architecture, field values); `mali_base_hwconfig_features.h`,
  `mali_base_hwconfig_issues.h`, `mali_kbase_hw.c` (features and errata per product and revision);
  `backend/gpu/mali_kbase_pm_driver.c`, `mali_kbase_l2_mmu_config.c`, `mali_kbase_cache_policy_backend.c` (reset, quirk
  registers, coherency, protected mode, power); `backend/gpu/mali_kbase_jm_hw.c`, `mali_kbase_jm_rb.c`, `mali_kbase_js_backend.c`
  (submission, completion, errata handling); `mmu/mali_kbase_mmu_hw_direct.c`, `mmu/backend/mali_kbase_mmu_jm.c`,
  `mmu/mali_kbase_mmu_mode_aarch64.c`, `mmu/mali_kbase_mmu_faults_decoder.h` (MMU commands, MEMATTR, fault source ids);
  `mali_kbase_reg_track.c`, `mali_kbase_mem.c` (executable-memory placement); `mali_kbase_gpuprops.c` (feature decoding);
  `hwcnt/mali_kbase_hwcnt_gpu.c`, `.h`, `backend/gpu/mali_kbase_instr_backend.c` (counters); the dummy software model
  (`backend/gpu/mali_kbase_model_dummy.c`) for default register values, used only where marked as model values.
- Release r18p0-01rel0 (`drivers/gpu/arm/midgard`): `mali_midg_regmap.h` (register comments for JOB_INT_JS_STATE,
  JOB_INT_THROTTLE, JS_XAFFINITY, MEMATTR constants), `mali_midg_coherency.h`.
- Rockchip kbase user-API tree (`include/uapi/gpu/arm/bifrost`): `gpu/mali_kbase_gpu_id.h` (product codes TGOX = 7.2,
  TDVX = 7.3), `gpu/mali_kbase_gpu_coherency.h` (coherency protocol numbers 0, 1, 31).
- Linux `Documentation/devicetree/bindings/gpu/arm,mali-bifrost.yaml`: SoC compatibles and the optional `event` interrupt.
- kbase device-tree binding text `Documentation/devicetree/bindings/gpu/arm,mali-midgard.txt` (ChromiumOS linux-mtk tree): the
  `idvs-group-size`, `quirks_*` properties and the IDVS group-size meaning.

Web (read by hardware and document name only): LKML threads on panfrost support for MT8183/MT8186 (2023), Allwinner H616 G31
(2025), Renesas RZ/G3E and RZ/G3L (2025, 2026; the RZ/G3L device-tree node patch, lkml 2606.0/09000), and the 2022 panfrost RFC thread on the IDVS group size
(lkml.iu.edu/hypermail/linux/kernel/2201.1/00460.html).

## 3. Hardware overview

A Bifrost GPU is one memory-mapped register window and three interrupt lines in front of these blocks:

- **Job manager.** Fetches job chains from memory and dispatches them. It has three job slots (JS0 to JS2). Each slot runs one
  chain at a time and holds a second chain queued in its `_NEXT` registers. Linux uses slot 0 for fragment jobs and slot 1 for
  everything else (vertex, tiler, compute, indexed-vertex, write-value, cache-flush); slot 2 is described in the driver as the
  compute-only slot and is never used.
- **Shader cores.** Up to 32 per chip on Bifrost (SHADER_PRESENT; only the low word is used by Linux). Each core executes the
  Bifrost instruction set in clauses and has its own tile buffer for fragment work. Cores are powered individually.
- **Tiler.** One per GPU (TILER_PRESENT = 1). Vertex positions from tiler or IDVS jobs are binned into a hierarchical polygon list
  in the tiler heap; fragment jobs then consume that list tile by tile.
- **L2 cache.** One or more slices (MEM_FEATURES[11:8] + 1) shared by all cores; L2_PRESENT has one bit per core group. All
  supported Bifrost parts have a single core group.
- **MMU.** Translates GPU virtual addresses for every block. It has up to 16 address spaces (AS_PRESENT); each job slot selects
  one through JS_CONFIG. Page tables use either the Mali LPAE format or the standard AArch64 4K stage-1 format.
- **Power controller.** PWRON/PWROFF/READY/PWRTRANS registers per domain (L2, tiler, shader cores, core stacks).
- **Performance counters.** A sampling block that dumps 64 counters per block into memory.

The architecture has no firmware and no ring buffer: every piece of work is a linked list of job descriptors in GPU memory, and
the CPU starts a list by writing its address into a job slot.

The data path of a frame:

1. Vertex shading: a VERTEX job (type 5, laid out like a compute job) running the vertex shader over all vertices, followed by a
   TILER job (type 7) that reads the positions and bins primitives; or one INDEXED_VERTEX job (type 10) that runs the position
   shader only for referenced vertices, bins them, and runs a secondary (varying) shader. All of these go to slot 1 in one chain.
2. Fragment shading: one FRAGMENT job (type 9) per render pass on slot 0. It walks the tile grid, reads the polygon list, runs the
   fragment and blend shaders into the tile buffer, and writes the tile out (with optional CRC transaction elimination and AFBC
   compression).

## 4. Bus resources

| Resource | Details |
|---|---|
| MMIO | First memory resource of the device-tree node. All registers lie below 0x2800; map at least 16 KiB. |
| Interrupts | Three, named `job`, `mmu` and `gpu` in the device tree. Linux requests them as shared lines. The binding allows a fourth, `event` (required by the binding for `renesas,r9a07g044/r9a07g054/r9a08g046/r9a09g047/r9a09g056/r9a09g057-mali`); the binding calls it only "event interrupt", Linux never requests it, and that it is the line behind the EVENT_IRQ registers of [section 14](#14-interrupts) is **(unverified)**. |
| Clocks | The core clock (first, unnamed or `core`), optional `bus`, optional `bus_ace`. All are enabled at probe. |
| Reset | Optional reset line, de-asserted at probe; asserted in runtime suspend on SoCs with runtime clock control. |
| Regulators | `mali` (and `sram` on the old MediaTek MT8183 binding). |
| Power domains | One generic domain, or several named per SoC (`core0` to `core4` on MediaTek). |
| OPP table | `operating-points-v2` for DVFS; an optional nvmem cell `speed-bin` selects supported OPPs. |
| Coherency | `dma-coherent` in the device tree makes the GPU IO-coherent (see [Coherency](#memory-attributes-and-coherency)). |
| DMA mask | The physical address width from MMU_FEATURES[15:8]. |

## 5. Register reference

The full register map with every field is in [MaliBifrost.Registers.md](MaliBifrost.Registers.md). This section summarises the
layout and the registers a driver needs most.

| Range | Block |
|---|---|
| 0x0000-0x0FFF | GPU control: identification, features, GPU interrupts, commands, faults, counters, power, coherency, configuration |
| 0x1000-0x1FFF | Job control: job interrupts at 0x1000-0x1014, job slot n at 0x1800 + 0x80 * n |
| 0x2000-0x27FF | MMU: MMU interrupts at 0x2000-0x200C, address space n at 0x2400 + 0x40 * n |

### Feature registers and their decoding

| Register | Offset | Decoding used by the drivers |
|---|---|---|
| L2_FEATURES | 0x004 | External bus width in bits = 1 << bits [27:24] (Linux comments call the field [31:24]; Mesa reads 4 bits); L2 size = 1 << bits [23:16] bytes and cache line size = 1 << bits [7:0] bytes (kbase) |
| TILER_FEATURES | 0x00C | Bin size in bytes = 1 << bits [4:0]; maximum hierarchy levels = bits [11:8] (Mesa requires at least 2) |
| MEM_FEATURES | 0x010 | L2 slices = bits [11:8] + 1; bit 0 = core groups are L2-coherent |
| MMU_FEATURES | 0x014 | VA bits = bits [7:0]; PA bits = bits [15:8] |
| THREAD_MAX_THREADS | 0x0A0 | Threads per core (0 means "use the per-architecture default") |
| THREAD_MAX_WORKGROUP_SIZE | 0x0A4 | Threads per workgroup (0: same as max threads) |
| THREAD_FEATURES | 0x0AC | Linux/Mesa: bits [15:0] registers per core; bits [31:24] maximum concurrent tasks per core (at least 1). kbase splits the upper half differently ([THREAD_FEATURES](MaliBifrost.Registers.md#thread_features)) |
| TEXTURE_FEATURES(0) | 0x0B0 | Bit n set: the compressed texture format with Mali format index n is supported |
| AFBC_FEATURES | 0x04C | AFBC is available when this reads 0 (no source decodes the bits) |
| CORE_FEATURES | 0x008 | G52 (kbase): bits [3:0] = execution engines per core |
| COHERENCY_FEATURES | 0x300 | Bit 0 ACE-Lite, bit 1 ACE |
| THREAD_TLS_ALLOC | 0x310 | Thread-local-storage instances per core to allocate (0: use max threads) |
| SHADER/TILER/L2_PRESENT | 0x100/0x110/0x120 | Bitmaps of present units |

The thread count a shader can run per core is `min(max_threads, registers_per_core / R)` where R is 32 if the shader uses at most
32 registers and 64 otherwise.

### Implementation-specific configuration registers

| Register | Offset | What Linux writes on Bifrost |
|---|---|---|
| JM_CONFIG | 0xF00 | G71 with COHERENCY_FEATURES == ACE only: (bit ACE_LITE \| bit ACE) << 2 = 0x0000000C. G52 and G76: IDVS group size 0xF << 16 = 0x000F0000. Written only if non-zero. |
| SHADER_CONFIG | 0xF04 | G31 and G76: bit 17 TLS_HASH_ENABLE (0x00020000). Written only if non-zero. |
| TILER_CONFIG | 0xF08 | Read-modify-write; bit 0 set only for G71 r0p0 status 1 (issue T76X_3953). |
| L2_MMU_CONFIG | 0xF0C | Not written. |

What kbase writes instead (after every reset, each by read-modify-write, `kbase_pm_hw_issues_detect`/`_apply`):

| Register | kbase value |
|---|---|
| JM_CONFIG | G71 forced coherency as above (kbase's expression gives 0x4, see [JM_CONFIG](MaliBifrost.Registers.md#jm_config-fields)); bit 8 MANUAL_POWER_CONTROL when the `corestack_driver_control` option is on (default off); IDVS group size from the DT property `idvs-group-size` (default 0xF, maximum 0x3F) on parts with the IDVS_GROUP_SIZE feature (G52, G76). A DT `quirks_gpu` value replaces all of it. |
| SHADER_CONFIG | TLS_HASH_ENABLE on parts with TLS_HASHING (kbase: G52, G76); DT `quirks-sc` replaces it. |
| TILER_CONFIG | bit 0 for T76X_3953; DT `quirks-tiler` replaces it. |
| L2_MMU_CONFIG | Read limits and write limits set to 0 (no limit) in the product's field positions (3-bit on G52 and G76 in kbase), plus ALLOW_SNOOP_DISPARITY (bit 23) when the coherency is ACE; DT `quirks-mmu` replaces it. |

A driver that follows mainline writes the Linux values; the kbase L2_MMU_CONFIG value only clears limit fields to their "no
limit" encoding, so writing it is harmless on parts whose reset value already is 0.

## 6. Access patterns

- All registers are 32-bit and accessed directly; there is no indirect window, no forcewake and no mailbox.
- 64-bit counters (CYCLE_COUNT, TIMESTAMP) are read HI, LO, HI; if the two HI values differ, read again.
- Multi-word registers that configure one thing (JS_HEAD_NEXT, AS_TRANSTAB, AS_MEMATTR, AS_TRANSCFG) are written LO then HI and
  take effect only when the matching command (JS_COMMAND_NEXT = START, AS_COMMAND = UPDATE) is written.
- Power bitmap registers are written as the LO word only by Linux (Bifrost has no more than 32 shader cores).
- Register access requires the GPU to be powered and clocked; Linux holds a runtime-PM reference around every hardware access and
  only reads LATEST_FLUSH_ID when the device is active (it returns 0 otherwise, which forces a full flush).

Polling with timeouts used by Linux:

| Wait | Register and condition | Poll interval | Timeout |
|---|---|---|---|
| Soft reset done | GPU_INT_RAWSTAT bit 8 set | 10 us | 10 ms |
| Hard reset done | GPU_INT_RAWSTAT bit 8 set | 100 us | 10 ms |
| L2 power-on | L2_READY_LO == requested mask | 10 us | 20 ms |
| Shader power-on | SHADER_READY_LO == requested mask | 10 us | 20 ms |
| Tiler power-on | TILER_READY_LO == TILER_PRESENT | 10 us | 1 ms |
| Shader power-off | SHADER_PWRTRANS_LO == 0 | 1 us | 2 ms |
| Tiler power-off | TILER_PWRTRANS_LO == 0 | 1 us | 2 ms |
| L2 power-off | L2_PWRTRANS_LO == 0 | busy loop | 2 ms |
| MMU command idle | AS_STATUS bit 0 clear | 10 us | 100 ms |
| Soft-stop of all slots during reset | JOB_INT_JS_STATE bits of slots without a pending interrupt all clear | 10 us | 10 ms |
| Cache clean for counters | GPU_INT CLEAN_CACHES_COMPLETED interrupt | interrupt | 1 s |

A timeout on an MMU command means the GPU hung; Linux schedules a full reset.

Locking in Linux: one lock serialises all MMU commands across address spaces (the AS allocator and every LOCK/FLUSH/UPDATE
sequence); one lock covers the per-slot job bookkeeping and the job interrupt handler; reset takes a writer lock that excludes
everything else.

## 7. Initialization

Bring-up order (Linux `panfrost_device_init` and `panfrost_gpu_init`):

1. Attach the power domains (one, or the SoC's named list) and link them to the device.
2. De-assert the optional reset line.
3. Enable the core clock, then the optional `bus` and `bus_ace` clocks.
4. Set up DVFS (OPP table, optional speed bin) and enable the regulators. With the old MT8183 binding (two regulators) DVFS is
   not set up.
5. Map the register window.
6. **Soft reset**: write GPU_INT_MASK = 0; write GPU_INT_CLEAR = 0x100 (RESET_COMPLETED); write GPU_CMD = 1 (SOFT_RESET); poll
   GPU_INT_RAWSTAT bit 8 every 10 us for up to 10 ms. If it does not set, write GPU_CMD = 2 (HARD_RESET) and poll every 100 us
   for up to 10 ms; if that also fails, give up. Then write GPU_INT_CLEAR = 0x30781 (all seven defined bits) and
   GPU_INT_MASK = 0x30081 (FAULT, MULTIPLE_FAULT, PERFCNT_SAMPLE_COMPLETED, CLEAN_CACHES_COMPLETED).
7. **Read features**: GPU_ID, L2/CORE/TILER/MEM/MMU_FEATURES, THREAD_*, TEXTURE_FEATURES(0..3), AFBC_FEATURES, JS_FEATURES(i)
   for i below popcount(JS_PRESENT),
   AS_PRESENT, JS_PRESENT, SHADER/TILER/L2/STACK_PRESENT (LO and HI), THREAD_TLS_ALLOC. Read COHERENCY_FEATURES if the model has
   COHERENCY_REG (all Bifrost parts), else assume ACE-Lite only. Look up the model and revision to get the feature and errata sets;
   an unknown product id fails the probe.
8. Choose coherency: NONE (31) if the device tree does not say `dma-coherent`; otherwise ACE (1) if COHERENCY_FEATURES bit 1 is
   set, else ACE-Lite (0) if bit 0 is set, else NONE with a warning. Linux records the choice but does not write
   COHERENCY_ENABLE. kbase writes COHERENCY_ENABLE = the chosen protocol (0, 1 or 31) after every reset, before any job runs
   (`kbase_cache_set_coherency_mode`), and, when the chosen protocol is ACE, switches it to ACE-Lite before entering protected
mode (the reset that leaves protected mode writes the chosen protocol again). Write it: the register
   exists on every Bifrost part (COHERENCY_REG), and kbase, Arm's driver, never relies on its reset value. Its reset value is not
   documented by any source.
9. Set the DMA mask to MMU_FEATURES[15:8] bits.
10. Install the GPU interrupt handler.
11. **Power on** (also run after every reset and runtime resume):
    1. Program the quirk registers ([section 5](#implementation-specific-configuration-registers)), then the vendor quirk
       (Amlogic: write PWR_KEY = 0x2968A819, then PWR_OVERRIDE1 = 0x00200FFF).
    2. Compute the core mask: if L2_PRESENT == 1, all cores. Every Bifrost part has a single core group (kbase sets up one
       coherent group equal to SHADER_PRESENT and steers work to slot 2 only when there are two groups), so the mask is always
       SHADER_PRESENT. Linux's formula for several L2 bits, `~(L2_PRESENT - 1) & (L2_PRESENT - 2)`, is for Midgard parts and is
       never reached on Bifrost.
    3. Write L2_PWRON_LO = L2_PRESENT & mask; poll L2_READY_LO for the same value (10 us, 20 ms).
    4. Write SHADER_PWRON_LO = SHADER_PRESENT & mask; poll SHADER_READY_LO (10 us, 20 ms).
    5. Write TILER_PWRON_LO = TILER_PRESENT; poll TILER_READY_LO (10 us, 1 ms).
    Failures are logged but not fatal.
12. **MMU**: request the `mmu` interrupt; write MMU_INT_CLEAR = 0xFFFFFFFF and MMU_INT_MASK = 0xFFFFFFFF. No address space is
    programmed until a job needs one.
13. **Job manager**: request the `job` interrupt; write JOB_INT_CLEAR = 0x00070007 and JOB_INT_MASK = 0x00070007 (done and error
    bits of slots 0 to 2). Create one scheduler queue per slot, allowing two chains in flight per slot when the model has
    JOBCHAIN_DISAMBIGUATION, else one.
14. Performance counters (allocated only when enabled), then the memory manager.
15. Enable runtime PM with a 50 ms autosuspend delay.

kbase differences worth copying (`backend/gpu/mali_kbase_pm_driver.c`): it waits up to 500 ms (RESET_TIMEOUT) for
RESET_COMPLETED with only that interrupt unmasked; if the interrupt never arrives but GPU_INT_RAWSTAT shows bit 8 set, the
interrupt line is miswired. A soft-reset timeout is followed by a hard reset. After a reset it checks that GPU_STATUS bit 7
(PROTECTED_MODE_ACTIVE) reads 0. On G71 (TMIX_8463) it waits for L2_PWRTRANS to read 0 before issuing the reset. On platforms
with a CCI interconnect it disables CCI snooping through a platform firmware call before resetting (board specific).

## 8. Firmware

None. Bifrost JM GPUs execute job descriptors directly; there is no microcontroller, no firmware image and no protocol to set up.

## 9. Memory management

### Address spaces

Each address space (AS) n has TRANSTAB, MEMATTR, TRANSCFG, LOCKADDR, COMMAND, STATUS and fault registers at 0x2400 + 0x40 * n.
A job runs in the AS named in bits [3:0] of its JS_CONFIG. The hardware has fewer address spaces than a system has GPU contexts,
so Linux binds contexts to address spaces on demand:

1. When a job is submitted, if its context already owns an AS, take another reference and move it to the front of an LRU list.
   If that AS was disabled by an unhandled fault, clear its two MMU interrupt bits (MMU_INT_CLEAR = (1 << n) | (1 << (n + 16))),
   restore MMU_INT_MASK to all bits except still-faulty address spaces, and enable the AS again.
2. Otherwise take the lowest free AS that AS_PRESENT allows. If none is free, steal the least recently used AS whose reference
   count is zero (there is always one, since at most two jobs per slot and one counter session hold references).
3. Enable the AS for the context (below). The reference is dropped when the job completes.

**Enable an AS**: lock and flush the whole address space (LOCKADDR covering 0 to 2^64-1, then AS_COMMAND = FLUSH_MEM, wait for
AS_STATUS bit 0 to clear); write TRANSTAB LO/HI, MEMATTR LO/HI, TRANSCFG LO/HI; write AS_COMMAND = UPDATE and wait.

**Disable an AS** (after a fatal fault): FLUSH_MEM over the whole space as above; write TRANSTAB = 0, MEMATTR = 0,
TRANSCFG_LO = 1 (UNMAPPED), TRANSCFG_HI = 0; AS_COMMAND = UPDATE. Jobs still running in that AS then fault and terminate.

### MMU command sequence

Every command other than UNLOCK is preceded by a lock of the affected range:

1. Wait for AS_STATUS bit 0 (AS_ACTIVE) to read 0.
2. Compute the lock region: the smallest naturally aligned power-of-two block containing [start, end). Let `w = max(fls64(start
   XOR (end - 1)), 15) - 1` (fls64 = index of the highest set bit plus one; 15 = log2 of the 32 KiB minimum). LOCKADDR =
   (start with bits [w-1:0] cleared) | w. Write LOCKADDR LO/HI and AS_COMMAND = LOCK (2).
3. Wait for AS_ACTIVE to clear, write the operation (FLUSH_PT = 4 after a page-table change; FLUSH_MEM = 5 before changing the
   table base), and wait for AS_ACTIVE to clear again.

The flush command ends the lock: kbase, on every architecture before 12 (all of Bifrost), issues LOCK then FLUSH_PT or FLUSH_MEM
and no UNLOCK, and states that the flush cleans L2 and releases the locked range so that the MMU resumes; Linux does the same.
UNLOCK (3) is used alone, after writing LOCKADDR, to release a range without flushing; kbase uses it when a fault on an address
that was already mapped by another fault (a duplicate) must be retried. Before issuing a flush, clear the address space's
pending MMU interrupt, because the flush restarts stalled transactions in other address spaces too (kbase). If AS_ACTIVE never
clears, treat the MMU as hung and reset the GPU.

After mapping or unmapping pages, Linux issues the lock + FLUSH_PT sequence over the changed range, but only if the context
currently owns an AS and the GPU is powered (a context that is not bound will get a full flush when it is enabled again).

### Mali LPAE page-table format (default)

Used on every Bifrost part unless the SoC forces the AArch64 format. TRANSCFG = 0 (ADRMODE LEGACY); the walk mode is in TRANSTAB.

- Always a four-level table with 4 KiB granules, starting at level 0, whatever the VA width: level 0 indexes VA[47:39], level 1
  VA[38:30], level 2 VA[29:21], level 3 VA[20:12]. Each table is 4 KiB of 512 eight-byte entries. Input addresses up to 48 bits
  and output addresses up to 40 bits are supported.
- Linux uses 4 KiB pages (level 3) and 2 MiB blocks (level 2); 1 GiB blocks at level 1 are also valid for the format.
- TRANSTAB = physical address of the level-0 table | 0x4 (READ_INNER) | 0x3 (ADRMODE table walk), plus 0x10 (SHARE_OUTER) when
  the page-table walk is coherent. The empty level-0 table must be visible in memory (write barrier) before TRANSTAB is written.
- MEMATTR = 0x0000000000888D88: byte 0 = 0x88 (used for non-cached mappings), byte 1 = 0x8D (cached mappings), byte 2 = 0x88.

Entry format (64 bits):

| Bits | Leaf entry (page or block) | Table entry |
|---|---|---|
| 1:0 | 1 at every level, including level 3 (this differs from AArch64, where a level-3 page is 3) | 3 |
| 4:2 | AttrIndx: index into MEMATTR (1 for cached, 0 for non-cached) | 0 |
| 6 | Read permission | 0 |
| 7 | Write permission | 0 |
| 9:8 | Shareability: Linux always writes 2 (outer shareable) | 0 |
| 10 | Access flag: not used (left 0) | 0 |
| 47:12 | Physical address of the page or block | Physical address of the next table |
| 54:53 | 3 = execute never | 0 |

Linux maps every buffer as readable, writable and cached, so a 4 KiB executable page entry is `PA | 0x2C5` and a non-executable
one is `PA | 0x2C5 | 0x0060000000000000`. Invalid entries are 0. When the walk is not coherent, the CPU must clean each written
entry from its cache before the GPU can see it.

### AArch64 4K format (MediaTek MT8188, MT8192, MT8370)

The standard ARMv8 stage-1 format (Linux `ARM_64_LPAE_S1`) with:

- TRANSTAB = table base (low 4 bits must be zero).
- TRANSCFG = ADRMODE 6 (AARCH64_4K) | INA_BITS(55 - VA bits) at bit 6 | PTW_MEMATTR write-back (2 << 24) | PTW_RA (bit 30), plus
  PTW_SH outer shareable (2 << 28) if the walk is coherent.
- MEMATTR built from the CPU-style MAIR values (the eight MAIR bytes map to the eight MEMATTR bytes in order). For each byte,
  with outer = bits [7:4] and inner = bits [3:0]: if outer bits [1:0] are not both zero, outer bit 2 is set and inner bit 2 is set
  (inner and outer write-back), write MEMTYPE write-back (2 << 6) | ALLOC_SEL explicit (3 << 2) | write-allocate (bit 0) = inner
  bit 0 | read-allocate (bit 1) = inner bit 1, plus SHARE = Midgard inner (0 << 4) when the GPU is not coherent or CPU inner
  (1 << 4) when it is. Anything else (write-through, non-cacheable, device) becomes non-cacheable (1 << 6) | explicit with no
  allocation (3 << 2) | Midgard inner, i.e. 0x4C. (Midgard-inner shareability is used without coherency because the hardware
  does not allow inner/outer shareable write-back memory when coherency is off.)

Arm's kbase g29p1 has no Mali LPAE code at all: its JM build programs every Bifrost address space in this AArch64 4K format
(`mmu/backend/mali_kbase_mmu_jm.c`, `mmu/mali_kbase_mmu_hw_direct.c`). Its TRANSCFG is ADRMODE 6 | PTW_MEMATTR write-back
(2 << 24) | PTW_RA (bit 30), plus PTW_SH outer shareable (2 << 28) whenever a coherency protocol (ACE-Lite or ACE) is selected;
INA_BITS is left 0. Its MEMATTR is the six-entry set in [AS_MEMATTR byte](MaliBifrost.Registers.md#as_memattr-byte). Every
Bifrost part has the AARCH64_MMU feature (Linux table above), so the AArch64 format is usable on all of them; mainline Linux
keeps the Mali LPAE format unless the SoC quirk asks otherwise.

### Memory attributes and coherency

- MEMATTR bytes are described in [AS_MEMATTR byte](MaliBifrost.Registers.md#as_memattr-byte). Bifrost has no true non-cacheable
  type in the LPAE format; 0x88 means "write-back with the implementation-defined allocation policy".
- Without IO coherency, the GPU's shareability "inner" domain covers only the GPU cores; CPU caches must be cleaned or invalidated
  by software around GPU access, and Linux maps buffers write-combined for the CPU.
- With IO coherency (ACE-Lite or ACE), PTE shareability outer reaches the CPU domain and buffers may be mapped cached for the CPU.

### GPU virtual address space layout (Linux policy)

- Each context gets VA range 32 MiB to 4 GiB.
- What Arm's driver does for the same rules (kbase `mali_kbase.h`, `mali_kbase_reg_track.c`, `mali_kbase_mem.c`): executable
  allocations are aligned to 2^(program-counter bits) = 16 MiB (KBASE_GPU_PC_SIZE_LOG2 = 24) and are moved up by one alignment
  step whenever they would start or end exactly on a 4 GiB boundary; a context can also confine all executable memory to an
  EXEC_VA zone of at most 4 GiB. Thread-local storage is kept inside one 4 GiB region (flag SAME_4GB_PAGE) and may never be
  executable, matching the Local Storage rule in section 11. Neither driver states why an executable buffer may not touch a 4 GiB
  boundary; the rule is a hardware constraint taken on trust from both drivers.
- Buffers are placed by a range allocator with these rules:
  - Executable buffers must not cross a 16 MiB boundary, because the shader program counter is 24 bits wide (Linux states this
    in `panfrost_gem.c`). Linux enforces it by aligning each executable buffer to its own size, assuming executable buffers are
    smaller than 16 MiB. In addition, an executable buffer must not start or end exactly on a 4 GiB boundary (its first page is
    moved one page up, its last page one page down), must not cross a 4 GiB boundary (the end is clamped below the next one), and
    if its start lies 16 MiB or less below a 4 GiB boundary it is moved to one page above that boundary.
  - Non-executable buffers of 2 MiB or more are aligned to 2 MiB so that block mappings can be used.
- Heap buffers (flag HEAP) are non-executable, rounded up to 2 MiB, never CPU-mapped, and start with no physical memory.

### Growable heap (tiler heap) and fault-driven allocation

The tiler writes its polygon list into a buffer described by the Tiler Heap descriptor. Linux backs this buffer lazily:

1. The MMU raises a page fault for the AS (MMU_INT_RAWSTAT bit n). Read AS_FAULTSTATUS and AS_FAULTADDRESS LO/HI, then write
   MMU_INT_CLEAR = (1 << n) | (1 << (n + 16)) before handling it.
2. Exception type = FAULTSTATUS[7:0]. If only the fault bit (not the bus-error bit n + 16) is set and `(type & 0xF8) == 0xC0`
   (a translation fault at any level), and the address falls in a heap buffer of that context:
   1. Round the address down to 2 MiB.
   2. Allocate 512 pages (2 MiB) of physical memory for that chunk, map them at that address read/write/cached/no-execute, and
      flush the range (lock + FLUSH_PT).
   3. If the 2 MiB chunk was already mapped (a second fault on it), do nothing more. The faulting access is retried by the
      hardware once the mapping is flushed, and the job continues. (Unmapping a heap buffer later skips chunks never backed.)
3. Otherwise the fault is fatal: mark the AS faulty, disable it, and keep its interrupt bits masked until a
   new job rebinds the AS. The job sees a fault status and fails.

Mesa allocates one 128 MiB heap buffer per device for all contexts and shares it: base = bottom = start, top = start + size.
Because the heap is reused for each frame, the tiler chain and the fragment chain of one render pass must not be interleaved with
those of another context; Mesa takes a device-wide lock across the two submissions.

### Image layouts

All images used by the GPU follow one of these layouts. Offsets and strides are programmed in the surface descriptors
([Surface With Stride](MaliBifrost.Descriptors.md#surface-with-stride),
[Multiplanar Surface](MaliBifrost.Descriptors.md#multiplanar-surface),
render targets).

**Linear.** Rows of pixels in order; row stride aligned as below. Mip levels follow each other; slice offsets are aligned to 64
bytes. The array (layer) stride is aligned to 64 bytes and the total size to 4096.

Minimum row-stride (and plane offset) alignment the hardware accepts, for linear and u-interleaved images (Mesa
`pan_linear_or_tiled_row_align_req`, applied when importing buffers with a given pitch):

- v7: 64 bytes, except 16 bytes for the 8-bit YUV formats (packed 4:2:0 RGB, the 4:2:2 interleaved G8B8_G8R8 / B8G8_R8G8, all
  2- and 3-plane 8-bit 4:2:0 and 4:2:2 layouts, and the 10-bit-in-16 X6G10_X6B10X6R10 4:2:0 two-plane format) and 1 byte for the
  packed 10-bit YUV formats (R10G10B10 4:2:0 packed, R10_G10B10 4:2:0 and 4:2:2).
- v6: multi-planar formats align to the plane's block size rounded up to a power of two; compressed formats to the block size
  rounded up to a power of two; formats whose channels are all the same size, a multiple of 8 bits and a power of two align to
  one channel (e.g. 1 for RGBA8, 4 for RGBA32F); any other format (packed, mixed channel sizes) to its pixel size rounded up to a
  power of two. (Mesa's implementation of the mixed-size test examines only the first channel, so a format whose channels are
  whole bytes of different widths gets the first channel's size; which value the hardware truly needs there is **(unverified)**.)

When Mesa chooses the layout itself it uses at least 64 bytes for the row stride, the slice offset and the surface stride.

**U-interleaved 16x16 (texture layout "Tiled").** The image is cut into 16x16-pixel tiles (16x16 blocks for block-compressed
formats). Tiles are stored row by row; inside a tile the 256 pixels are stored in a fixed space-filling order. For pixel (x, y)
inside the tile (0..15 each), with bits x3..x0 and y3..y0, the index of the pixel inside the tile has these bits, from bit 7 down
to bit 0:

    y3, x3^y3, y2, x2^y2, y1, x1^y1, y0, x0^y0

The byte offset of a pixel is `tile_row * row_stride + tile_col * 256 * Bpp + index * Bpp`, where row_stride is the size of one
row of tiles (256 * Bpp * tiles per row, aligned up to 64 bytes) and Bpp is the bytes per pixel (or per compressed block). The
surface stride (one layer, sample or depth slice) is row_stride times the number of tile rows. For Z24S8 images the depth and
stencil parts share one 32-bit word per pixel.

**AFBC (Arm Frame Buffer Compression).** Supported when AFBC_FEATURES reads 0.

- The image is split into superblocks of 16x16 pixels, or 32x8 ("wide"); 64x4 superblocks exist only for the chroma planes of
  multi-planar YUV formats and never with split-block mode.
- A header area holds one 16-byte header per superblock, then a body area holds the compressed payloads. The header area and
  the body are each aligned to 128 bytes on v6 and v7 (4096 when the headers are tiled). Header rows have a 16-byte alignment on
  v6 and v7.
- Header contents: bytes 0-3 are the offset of the superblock payload from the start of the header area; the remaining 12 bytes
  hold sixteen 6-bit sizes of the 4x4 subblocks (a size of 1 means the subblock is stored uncompressed). On v7 a first subblock
  size of 0 means the superblock is a solid colour, stored in the header itself.
- Payload size = sum of the subblock sizes (an uncompressed subblock counts as its uncompressed size), rounded up to 16 bytes.
  With the sparse or tiled modifier every superblock gets a fixed payload slot of its uncompressed size (superblock pixels x
  bytes per pixel of the plane) rounded up to 128 bytes. Mesa sizes every AFBC level as: header area = (superblocks per header
  row x superblock rows) x 16 bytes, where the width and height are first aligned to the superblock (or, with tiled headers, the
  superblock tile); body offset = header area aligned to the header alignment; layer (surface) stride = body offset + superblock
  count x slot size. Sparse layout (Linux `drm_fourcc.h`, AFBC_FORMAT_MOD_SPARSE): superblock k (in header order, i.e. the order
  of the headers) has its payload at a predefined place, slot k of the body, each slot being the uncompressed superblock size
  rounded up to 128 bytes; so payload of superblock k = body start + k x slot size. Readers must still follow the payload offset
  stored in each header, which the GPU writes accordingly.
- Tiled headers (v7 only): headers are grouped in 8x8 superblock tiles (4x4 for formats wider than 32 bits per pixel); the
  header row stride counts a whole row of such tiles.
- Split-block mode (v6+), YTR colour transform (RGB and RGBA only), and the variants are selected by flags in the surface pointer
  (see [AFBC surface flags](#afbc-and-astc-pointer-tags)).
- Format restrictions on v7: luminance/alpha formats (L8, A8, I8, L8A8) cannot be AFBC-compressed; 16-bit-per-channel and
  R11G11B10/S8 compression appear only on later architectures.
- Only sparse AFBC can be a render target.

**Transaction elimination (CRC).** A render target may have a CRC buffer holding 8 bytes per 16x16 tile. The hardware prefetches
checksums by 32x32-pixel regions, so the tile grid is rounded up to whole 32x32 regions: tiles across = 2 x ceil(width / 32), tiles
down = 2 x ceil(height / 32), row stride = tiles across x 8 rounded up to 64 bytes, size = row stride x tiles down. Mesa places the
buffer after level 0 of the image, 64-byte aligned, preceded by a 64-byte header area. The fragment job compares the tile's CRC
with the stored one and skips the write if they match (see [Framebuffer descriptor](#framebuffer-descriptor)).

## 10. Command submission

### Jobs and job chains

A job is a 64-byte-aligned descriptor in GPU memory that starts with a 32-byte [Job Header](MaliBifrost.Descriptors.md#job-header),
followed by a type-specific payload. Job types (header word 4 bits [7:1]):

| Type | Name | Payload | Slot used by Linux/Mesa |
|---|---|---|---|
| 1 | Null | none | 1 |
| 2 | Write value | [Write Value Job Payload](MaliBifrost.Descriptors.md#write-value-job-payload) | 1 |
| 3 | Cache flush | [Cache Flush Job Payload](MaliBifrost.Descriptors.md#cache-flush-job-payload) | 1 |
| 4 | Compute | [Compute Job](MaliBifrost.Descriptors.md#compute-job): Invocation, Parameters, Draw | 1 (dispatches, transform feedback) |
| 5 | Vertex | same layout as the compute job | 1 (vertex shading for non-IDVS draws) |
| 7 | Tiler | [Tiler Job](MaliBifrost.Descriptors.md#tiler-job), 256 bytes | 1 |
| 9 | Fragment | [Fragment Job](MaliBifrost.Descriptors.md#fragment-job) | 0 |
| 10 | Indexed vertex (IDVS) | [Indexed Vertex Job](MaliBifrost.Descriptors.md#indexed-vertex-job), 384 bytes | 1 |

Type 0 ("not started") is the value a job has before the hardware ran it; Mesa uses it as a placeholder that another job patches
into a real type (indirect dispatch). Types 6 (geometry) and 8 (fused) are listed by the hardware enumeration but not used.

Header fields that matter for scheduling:

- **Index** (word 4 bits [31:16]): a number unique within the chain, starting at 1.
- **Dependency 1 / Dependency 2** (word 5): indices of jobs in the same chain that must complete first (0 = none). Dependencies
  must refer to jobs that appear earlier in the chain.
- **Barrier** (bit 8): the job waits until all earlier jobs of the chain have finished.
- **Suppress prefetch** (bit 11): the job manager must not prefetch the next job (used when an earlier job writes this job's
  descriptor, e.g. indirect dispatch).
- **Next** (words 6-7): the next job of the chain, or 0 at the end.
- **Exception Status / First Incomplete Task / Fault Pointer** (words 0-3): written back by the hardware with the job's final
  status (an [exception code](MaliBifrost.Registers.md#exception-codes) in the low 8 bits), unless JS_CONFIG bit 15 disables
  write-back.
- **Is 64b** (bit 0): must be 1.

Scoreboarding rules Mesa follows when building a chain (the order in which jobs are linked through Next):

1. Every job gets the next index.
2. Every job that uses the tiler (tiler, indexed-vertex) takes Dependency 2 = index of the previous tiler-using job, so that all
   primitives reach the tiler in submission order.
3. A tiler job that consumes a vertex job's output takes Dependency 1 = that vertex job's index.
4. Compute dispatches set Barrier.
5. Unlike Midgard, Bifrost needs no write-value job to clear the polygon list before the first tiler job: Mesa omits the job on
   v6+ and the tiler builds the list from the Tiler Context and Tiler Heap descriptors alone. How the hardware initialises the
   list (and what it writes to the Tiler Context State words) is not documented by any source; follow Mesa's descriptor
   contents exactly.

A render pass is submitted as two chains: the vertex/tiler/compute chain on slot 1, then a chain containing one fragment job on
slot 0. Mesa submits them back to back with the same buffer list; the kernel treats every listed buffer as written, so the
fragment chain waits for the first chain through those implicit buffer dependencies. The fragment job's header has Index 1.

### Slot programming (submission)

To start a chain on slot js (offsets in [Job slot registers](MaliBifrost.Registers.md#job-slot-registers)):

1. Read JS_COMMAND_NEXT(js); it must be 0 (the `_NEXT` registers are free). Linux allows at most two chains per slot (one running,
   one queued) when JOBCHAIN_DISAMBIGUATION is present, else one.
2. Bind the context's address space (section 9); its number goes into JS_CONFIG bits [3:0].
3. Write JS_HEAD_NEXT_LO/HI = GPU VA of the first job.
4. Write JS_AFFINITY_NEXT_LO/HI = shader cores to use (Linux: SHADER_PRESENT).
5. Write JS_CONFIG_NEXT = AS number | THREAD_PRI(8) (8 << 16) | START_FLUSH_CLEAN_INVALIDATE (3 << 8) |
   END_FLUSH_CLEAN_INVALIDATE (3 << 12) | ENABLE_FLUSH_REDUCTION (bit 14, if the model has it) | JOB_CHAIN_FLAG (bit 11, set to
   the low bit of a per-slot sequence number when the model has disambiguation, so consecutive chains alternate).
6. If flush reduction is enabled, write JS_FLUSH_ID_NEXT = the value of LATEST_FLUSH_ID read when the job was created (before its
   buffers were prepared). The start flush is skipped if no cache flush happened since then.
7. Write JS_COMMAND_NEXT = 1 (START).

When the running chain of a slot completes, the hardware starts the queued one without waiting for software.

kbase (`kbase_job_hw_submit`) differs in details: it waits with a timeout for JS_COMMAND_NEXT to read 0; it writes
JS_AFFINITY_NEXT = 0 for a chain that uses only the tiler and the full core mask otherwise; it skips the start flush when the
previous chain on the GPU belonged to the same context and the job asked for it; it sets DISABLE_DESCRIPTOR_WR_BK (bit 15) for
jobs in protected mode; it writes JS_FLUSH_ID_NEXT before JS_COMMAND_NEXT. THREAD_PRI is always 8 in both drivers. Neither
driver writes JS_XAFFINITY_NEXT.

### Completion and errors

Completion is reported in JOB_INT_RAWSTAT: bit js = a chain on slot js finished successfully, bit js + 16 = it failed. The
handling algorithm (Linux `panfrost_jm_handle_irq`), which copes with both queued chains finishing before the interrupt is serviced:

1. Read status = JOB_INT_RAWSTAT. While status is non-zero:
   1. For each slot with its done bit set, retire the oldest in-flight chain of that slot (a second done bit in a later pass
      retires the second chain).
   2. For each slot with its error bit set, write JS_COMMAND_NEXT(js) = 0 (NOP) to cancel the queued chain, and retire the oldest
      chain as failed.
   3. Write JOB_INT_CLEAR = status. Writing CLEAR samples JOB_INT_JS_STATE for those slots; record JS_STATE & (0x10001 << js)
      for each slot in status. Bit js of JS_STATE means the slot's current chain is still active, bit js + 16 that its queued
      chain has not started (kbase register description); kbase counts the chains finished by one interrupt as (chains
      submitted to the slot) - bit js - bit js + 16.
   4. Re-read JOB_INT_RAWSTAT and loop; this closes the race where the second chain fails between the read and the clear.
2. For each slot that had events and no failure, if a chain is still recorded as in flight but JS_STATE shows the slot idle,
   that chain also finished (the hardware moved on without a second interrupt); retire it as done.
3. For a failed chain, read JS_STATUS(js) (and JS_HEAD, JS_TAIL for logs):
   - 0x03 STOPPED (after a soft stop): the chain can be resumed; set its restart address to JS_TAIL and resubmit later.
   - 0x04 TERMINATED (after a hard stop): cancelled.
   - Above 0x3F: a fault; fail the chain with an error. On parts with issue TTRX_3076 (Valhall G57, not Bifrost), a JOB_BUS_FAULT
     (0x48) also requires a GPU reset.
4. kbase handling of two status quirks: a status of NOT_STARTED (0) reported together with the error bit is treated as
   TERMINATED; a chain that was hard-stopped but reports STOPPED is treated as TERMINATED (G71 issue TMIX_8438). After a soft
   stop, if JS_TAIL differs from JS_HEAD, kbase replaces the completion code with UNKNOWN (0x7F).
5. After a failure, the chain that was queued behind it was cancelled in step 1.2: if it has already completed its work
   (no restart address), finish it as cancelled; otherwise, if no reset is pending, restart it with JS_COMMAND_NEXT(js) = 1.

### Stopping chains

- JS_COMMAND(js) = 2 (SOFT_STOP) stops at the next job boundary; JS_STATUS becomes STOPPED and JS_TAIL holds the job to resume
  from. Because the compute end-point has a four-deep task queue (issue 9435, every model), a soft stop completes only after up
  to four tasks finish.
- JS_COMMAND(js) = 3 (HARD_STOP) aborts immediately; status TERMINATED. On G71 (TMIX_8438) a hard stop that follows a soft stop
  closely can report STOPPED; treat that as TERMINATED (kbase does).
- Commands 4 to 7 apply the soft/hard stop only if the running chain's JOB_CHAIN_FLAG equals 0 (4, 5) or 1 (6, 7). Linux uses
  HARD_STOP_0/1 to kill exactly the chain belonging to a context being destroyed without touching the other chain in the slot.

### Timeouts

Linux gives each chain 500 ms. On expiry it first synchronises with the interrupt handler and re-checks completion (a late
interrupt is not a hang); otherwise it records a crash dump and runs the reset procedure ([Reset and recovery](#reset-and-recovery)).

### Context priorities

Linux exposes LOW, MEDIUM and HIGH context priorities as software scheduler priorities; HIGH needs CAP_SYS_NICE or DRM
master (otherwise EACCES). The hardware THREAD_PRI field is always written as 8.

## 11. Rendering and compute state

The bit layouts of every descriptor named here are in [MaliBifrost.Descriptors.md](MaliBifrost.Descriptors.md). Shaders are
Bifrost machine code ([MaliShaderIsa.md](MaliShaderIsa.md)); the [Renderer State](MaliBifrost.Descriptors.md#renderer-state)
descriptor points at them.

### Draw descriptor

Every compute, tiler and indexed-vertex job embeds one or two 128-byte [Draw](MaliBifrost.Descriptors.md#draw) descriptors with
pointers to: the Renderer State (shader, properties), uniform buffers, push uniforms (FAU), textures, samplers, attribute buffers
and attributes, varying buffers and varyings, the position buffer, the viewport, the occlusion query result and the thread storage
([Local Storage](MaliBifrost.Descriptors.md#local-storage)) descriptor.

### Invocation encoding (compute and vertex work)

The [Invocation](MaliBifrost.Descriptors.md#invocation) descriptor packs the dispatch size as bit fields: thread coordinates and
workgroup coordinates are concatenated into one 32-bit counter (`Invocations`), and the shifts say where each field starts.

Encoding a dispatch of (wx, wy, wz) workgroups of (sx, sy, sz) threads (Mesa `pan_pack_work_groups_compute`):

1. Pack the values `sx-1, sy-1, sz-1, wx-1, wy-1, wz-1` one after another from bit 0, each in `ceil(log2(value + 1))` bits
   (zero bits for a value of 0); `Size Y shift`, `Size Z shift`, `Workgroups X/Y/Z shift` are the starting bit of the
   corresponding field, and `Invocations` is the packed word.
2. Thread group split: for compute dispatches the `Workgroups X shift`; for vertex work 2 (the "minimum efficient" value).
3. The Compute Job Parameters `Job Task Split` = sum over the three local sizes of `ceil(log2(size + 1))`.

A non-instanced vertex job of n vertices uses `Invocations = n - 1`, all shifts 0 except `Workgroups Z shift = 32`, split 2. An
instanced draw packs 1 x n x instances workgroups of 1 x 1 x 1 threads with the rule above, `Workgroups Z shift = 32` when there
is at most one instance, and split 2. Job Task Split is 5 in the vertex job's Parameters and 6 in the tiler or IDVS Primitive.

Instanced draws lay vertices out with a padded per-instance vertex count p (stored in the [Draw](MaliBifrost.Descriptors.md#draw)
`Instance Size` field as `(2 * odd + 1) << shift`, and used as the attribute divisor). Mesa computes p from the vertex count c
(first rounded up to a multiple of 4 for IDVS, so each instance's 16-byte positions start on a 64-byte line):

1. c < 10: p = c. c < 20: p = c rounded up to even.
2. Otherwise let h = bit length of c, n = h - 4 and t = the top four bits of c (`(c >> n) & 0xF`); by bits 2:1 of t:
   0 gives p = 9 << n if bit 0 of t is 0, else 5 << (n + 1); 1 gives 3 << (n + 2); 2 gives 7 << (n + 1); 3 gives 1 << (n + 4).

Varying buffers are then sized for p x instances vertices.

### Attribute buffers and instancing

Vertex attributes are read through an array of 16-byte [Attribute Buffer](MaliBifrost.Descriptors.md#attribute-buffer) records
(pointer, stride, size, type, divisor fields) and an array of [Attribute](MaliBifrost.Descriptors.md#attribute) records (buffer
index, format word, byte offset). Rules Mesa follows on v6/v7:

- Attribute buffer pointers must be 64-byte aligned: use `base & ~63` as the pointer, enlarge the size by `base & 63`, and add
  `base & 63` to the byte offset of every attribute that reads the buffer.
- Non-instanced draw (one instance): type 1D, the plain stride; a per-instance attribute gets stride 0.
- Instanced draw, per-vertex attribute: type 1D Modulus with Divisor = p (the padded vertex count, stored in the 8-bit
  shift/odd form `(2 * odd + 1) << shift` in bits [63:56] of the record: shift in bits [60:56], odd in bits [63:61]; every value
  the rounding rule above produces fits this form),
  so the index wraps every p vertices.
- Instanced draw, per-instance attribute with divisor d: let D = p x d. If D is a power of two (or 0), type 1D POT Divisor with
  `Divisor R = log2(D)` (0 when D is 0). Otherwise type 1D NPOT Divisor, which takes two consecutive records starting at an even
  index: the first holds pointer, stride, size, `Divisor R = floor(log2(D))` and `Divisor E`; the second is an
  [Attribute Buffer Continuation NPOT](MaliBifrost.Descriptors.md#attribute-buffer-continuation-npot) with `Divisor Numerator`
  and `Divisor` = d. The magic numbers: with r = floor(log2(D)), f0 = 2^(32 + r) + floor(D / 2), q = floor(f0 / D),
  rem = f0 - q x D; numerator = q - 2^31 (32 bits), E = 1 if rem > floor(D / 2) else 0.
- A per-instance attribute's offset is reduced by stride x (index offset start) when the draw has a non-zero first index and more
  than one instance, and increased by `base_instance x stride / d` for a base instance.
- After the last used record, Bifrost needs one all-zero Attribute Buffer record to stop the attribute prefetcher.
- Attributes the shader reads but the application did not bind get the format CONSTANT with swizzle 0000, so they read zero.
- Images and texel buffers read through the attribute path take two records each (image) or one (texel buffer), placed after the
  vertex buffers at an even index.

### Tiler jobs and IDVS

**Separate vertex and tiler jobs**: a Vertex job runs the vertex shader for every vertex and writes positions and varyings to
memory; a Tiler job then reads indices and positions, culls, and bins primitives. The Tiler job contains the
[Primitive](MaliBifrost.Descriptors.md#primitive) descriptor (draw mode, index type, index count - 1, index buffer address, base
vertex offset, primitive restart, provoking vertex, depth clip), the Primitive Size (fixed point size or per-vertex array), a
pointer to the Tiler Context, and a Draw for the fragment stage.

**Indexed-vertex (IDVS) job, type 10, 384 bytes**: replaces both. Layout: Header @0, Invocation @32, Primitive @40,
Primitive Size @64, Tiler pointer @72, padding @80, Fragment Draw @128, Vertex Draw @256. The hardware shades only the vertices
that indices reference, with the position shader from the Vertex Draw; when the Primitive's `Secondary Shader` bit is set it also
runs a varying shader for vertices of visible primitives. The JM_CONFIG IDVS group size (G52, G76) sets how many IDVS tasks
are sent to a shader core together: groups of (field + 1), so the default 0xF means 16 (kbase DT binding; valid values 0 to
0x3F; discussed in the 2022 panfrost RFC on LKML). Mesa uses IDVS when the compiler split the vertex shader into position and
varying parts.

Provoking vertex: for line primitives Mesa sets `First provoking vertex` and selects the provoking vertex through the Draw's
`Flat Shading Vertex` instead.

### Tiler context and heap

The tiler pointer in each tiler/IDVS job (and the Framebuffer Parameters `Tiler` field of the fragment job) points to a 192-byte
[Tiler Context](MaliBifrost.Descriptors.md#tiler-context) shared by all jobs of the render pass:

| Field | Value |
|---|---|
| Polygon List | not set by Mesa on Bifrost |
| Hierarchy Mask | see below |
| Sample Pattern | the [Sample Pattern](MaliBifrost.Descriptors.md#sample-pattern) of the render pass |
| FB Width/Height | render-pass size in pixels (stored minus one) |
| Heap | address of the 32-byte [Tiler Heap](MaliBifrost.Descriptors.md#tiler-heap) descriptor |
| Weights, State | zero (Mesa). The genxml names the fields only; no source documents the weights or which State words the hardware writes, so leave them zero |

Tiler Heap: Size = heap size (4096-aligned), Base = Bottom = heap start, Top = heap end.

**Hierarchy mask selection** (bit i enables binning level i, where level 0 bins are 16x16 pixels and each level doubles the bin
size in both directions):

1. Let `levels = TILER_FEATURES[11:8]`. If levels < 8, start from this table indexed by levels:
   `[0x00, 0x80, 0x82, 0xA2, 0xAA, 0xEA, 0xEE, 0xFE]` and treat levels as 8; otherwise start from `(1 << levels) - 1`.
2. Let `last = bit length of ceil(max(width, height) / 16)`. If last > levels, shift the mask left by `last - levels` so that the
   coarsest enabled level covers the whole framebuffer.
3. If a tile size is given, clear the levels whose bins are smaller than the tile (Mesa's gallium driver passes no tile size).
4. Compute the bins pointer size: level 0 has ceil(w/16) x ceil(h/16) bins, each next level halves both counts (rounding up),
   for 12 levels; sum the bins of enabled levels, round up to a multiple of 8, and multiply by 8 bytes. While this is not smaller
   than the heap size, clear the lowest remaining level (clear bits 0..k for increasing k).
5. At least one level must stay enabled on Bifrost.

### Framebuffer descriptor

The fragment job's [payload](MaliBifrost.Descriptors.md#fragment-job-payload) holds the tile bounds (minimum and maximum tile
coordinates, i.e. pixel bounds shifted right by 4) and a tagged pointer to the framebuffer descriptor
([Framebuffer pointer](MaliBifrost.Descriptors.md#framebuffer-pointer)): bit 0 = 1, bit 1 = ZS/CRC extension present, bits [5:2]
= render target count - 1, bits [63:6] = address >> 6.

Memory layout of the framebuffer descriptor (64-byte aligned):

| Offset | Size | Content |
|---|---|---|
| 0 | 64 | [Framebuffer Parameters](MaliBifrost.Descriptors.md#framebuffer-parameters) |
| 64 | 64 | padding (zero) |
| 128 | 64 | [ZS CRC Extension](MaliBifrost.Descriptors.md#zs-crc-extension), only if present |
| 128 or 192 | 64 per RT | [Render Target](MaliBifrost.Descriptors.md#render-target) descriptors, at least one |

Framebuffer Parameters as Mesa fills them on v6/v7:

- Sample Locations: address of the 256-byte sample-position block of the pattern in use (below).
- Pre Frame 0/1 and Post Frame modes with the Frame Shader DCDs pointer (an array of Draw descriptors run before/after the tiles,
  used to preload attachments). A pre-frame mode of INTERSECT is changed to ALWAYS when any render target uses clean-tile write.
- Width/Height (minus one), bounding box in pixels, Effective Tile Size (log2 of pixels per tile), Tie-Break Rule (rule
  "-180 out, 0 in" for 16x MSAA so edge samples are covered; otherwise "-180 in, 0 out"), Render Target Count, Color Buffer
  Allocation (bytes of tile buffer per RT, multiple of 1024), Z Internal Format (D24 if there is no depth surface), Z/S clear
  values, Z/S write enables, sample count and pattern, Has ZS CRC Extension, CRC read/write enables, and on v7 only Empty Tile
  Read/Write Enable.
- Tiler: the Tiler Context address.

**Tile size selection** (Mesa `pan_select_tile_size`):

1. Colour budget = the model's colour tile-buffer size, halved on v7 (v6 must always double-buffer tiles, v7 can trade
   pipelining for a larger tile). Depth budget likewise from the depth tile-buffer size.
2. Bytes per pixel = sum over render targets of (tile-buffer bytes per sample x samples): 4 bytes for blendable UNORM/sRGB and
   YUV formats; the format size rounded up to a power of two for float and non-blendable formats; 4 x samples for a missing RT.
   Depth uses 4 bytes per sample.
3. Tile pixels = colour budget >> ceil(log2(colour bytes per pixel)), and no more than depth budget >> ceil(log2(depth bytes)).
4. On v7 only: if the result is below 16 pixels, or below 32x32 while downscaling, double it (disable pipelining).
5. Clamp to 256 pixels (16x16), the Bifrost maximum.
6. Color Buffer Allocation = colour bytes per pixel x tile pixels, rounded up to 1024.

Render targets: each RT's Internal Buffer Offset is the running sum of the previous RTs' (tile-buffer bytes x tile pixels x
samples). An unused RT slot is still described: internal format RGBA8, dithering on, clean-tile write per the CRC state, and on
v7 writeback block format u-interleaved.

**CRC / transaction elimination rules**: CRC is used only with 16x16 tiles; on v6 with several RTs only if the RTs' write size
per tile fits in 1600 bytes (v6 computes the CRC over all RTs; v7 names one RT in the CRC descriptor); AFBC targets can use CRC
only if their superblock fits inside the tile block. The CRC buffer must hold valid checksums before CRC read is enabled: either from a
previous full-frame pass with CRC write, or, on v7, zero-filled (Mesa initialises it that way).

Which RT carries the CRC (v7 `CRC Render Target` field): the first eligible RT whose CRC buffer already holds valid checksums,
otherwise the first eligible RT; an RT whose CRC buffer is not yet valid may be chosen only when the pass covers the whole
framebuffer (so that every checksum gets written). The CRC buffers of every other RT become invalid after the pass. Enabling:

1. CRC buffer valid: CRC read and CRC write enable.
2. Not valid, v7, CPU-visible buffer: zero the buffer, then CRC read and write (a zero checksum never matches, see below).
3. Not valid otherwise (and on v6): only for a full-frame pass, CRC write only, with clean-tile write forced on that RT so every
   tile is written and gets a checksum.

**Empty tile elimination** (v6+): Empty Tile Write Enable = CRC write; Empty Tile Read Enable = CRC read and exactly one RT (an
empty tile skips the whole tile for all RTs). On v6 it is used only with one RT. On v7 the `CRC Clear Color` (64 bits) is what the
GPU stores as the checksum of a tile no primitive touched; Mesa builds it so that it can never equal a real checksum or zero:
bit 63 is left 0 (the GPU sets bit 63 in ordinary checksums), bit 62 is set, bits [61:16] are a 46-bit hash of the clear colours
(for each cleared RT i and channel c: `clear[c] * prime[c] * (i + 1)` XORed together, primes 16381, 16369, 16363, 16361), bits
[15:0] are 0. A matching stored value lets a cleared tile skip both its preload and its write.

**Clean-tile write**: a tile is written back even if nothing was drawn when its RT (or Z/S) is cleared, or when the target is AFBC
and either tile dimension is smaller than the AFBC superblock (a partly written superblock would be corrupt).

**Issue TSIX-2033** (every Bifrost part): forcing clean-tile writes breaks pre-frame shaders in INTERSECT mode. When any colour,
depth or stencil target has clean-tile write enabled, program the pre-frame mode as ALWAYS instead of INTERSECT (INTERSECT is
only a hint, so this costs performance, not correctness).

**AFBC render targets**: on v7, when the AFBC superblock is larger than the tile block, set the reverse issue order bit in the
target descriptor so that tiles sharing a superblock do not race; v6 has no such bit, and such configurations may corrupt.

### Sample positions

The sample-position buffer holds one 256-byte block per pattern, indexed by the Sample Pattern value; the Framebuffer Parameters
and the Tiler Context point at the block in use. Each block is 64 entries of (u16 x, u16 y): entries 0-31 are the sample
positions, entry 32 is the pixel origin, the rest are zero. Coordinates are in 1/256 pixel from the pixel's top-left corner:
`value = (offset_in_sixteenths + 8) * 16`, where offset_in_sixteenths is the position relative to the pixel centre in 1/16 pixel.
The origin entry is (128, 128).

| Pattern | Value | Positions (x, y) in 1/16 pixel from the centre |
|---|---|---|
| Single sampled | 0 | (0, 0) |
| Ordered 4x | 1 | (-4,-4) (4,-4) (-4,4) (4,4) |
| Rotated 4x | 2 | (-2,-6) (6,-2) (-6,2) (2,6) |
| D3D 8x | 3 | (1,-3) (-1,3) (5,1) (-3,-5) (-5,5) (-7,-1) (3,7) (7,-7) |
| D3D 16x | 4 | (1,1) (-1,-3) (-3,2) (4,-1) (-5,-2) (2,5) (5,3) (3,-5) (-2,6) (0,-7) (-4,-6) (-6,4) (-8,0) (7,-4) (6,7) (-7,-8) |

Mesa uses pattern 0 for 1 sample, 2 (rotated) for 4 samples, 3 for 8 and 4 for 16.

### Thread-local and workgroup-local storage

The [Local Storage](MaliBifrost.Descriptors.md#local-storage) descriptor (pointed to by each Draw's Thread Storage field):

- **TLS** (spilling and stack): `TLS Size = ceil(log2(ceil(bytes_per_thread / 16)))` (0 if none). The TLS buffer must hold
  `npot(align16(bytes_per_thread)) x tls_instances_per_core x core_id_range` bytes, where tls_instances_per_core is
  THREAD_TLS_ALLOC (or THREAD_MAX_THREADS if that reads 0) and core_id_range = highest set bit of SHADER_PRESENT + 1 (holes in the
  core mask count). With TLS hashing (G31, G76) SHADER_CONFIG bit 17 must be set.
- **WLS** (compute shared memory): size = npot(max(bytes, 128)); `WLS Size Scale = log2(size) + 1`; WLS Instances = log2 of the
  instance count, or the NO_WORKGROUP_MEM encoding when there is none. The base must be 4 KiB aligned and the buffer must not cross
  a 4 GiB boundary. Instances = min(npot(wx) x npot(wy) x npot(wz), npot(workgroups_per_task x max_tasks_per_core)), where
  workgroups_per_task = ceil((max_threads / max_tasks) / threads_per_workgroup); total size = size x instances x core_id_range.
  If fewer instances than workgroups are given, the hardware holds workgroups back until an instance is free.

### Pixel format encoding

A Mali pixel format word (used in textures, attributes, blend descriptors) is:

| Bits | v6 | v7 |
|---|---|---|
| 11:0 | Swizzle: four 3-bit channel selectors R, G, B, A at bits 0, 3, 6, 9 ([Channel](MaliBifrost.Descriptors.md#channel)) | [RGB Component Order](MaliBifrost.Descriptors.md#rgb-component-order) enumeration |
| 19:12 | Format index ([Format](MaliBifrost.Descriptors.md#format)) | Format index |
| 20 | sRGB | sRGB |

YUV formats on v7 use bits [2:0] YUV swizzle, bit 3 chroma swap, bits [11:9] chroma siting, and the format index at bit 12.
v7 has no RRRR-style replicate orders for depth/stencil sampling; Mesa composes an X-replicating swizzle into the view instead.

Blend descriptor formats on v6+ also carry the memory format with "AU"/"PU" variants (alpha-unpremultiplied and premultiplied
tile-buffer conversions). Compressed formats (ETC2, EAC, ASTC, BC) are enabled per TEXTURE_FEATURES(0) bit.

### Textures and samplers

[Texture](MaliBifrost.Descriptors.md#texture) descriptor (32 bytes): dimension, format word, width/height (and depth for 3D, or
sample count otherwise), swizzle, texel ordering (linear, u-interleaved "tiled", or AFBC), level count, array size, minimum and
maximum LOD, and a pointer to the surface array. Each surface entry is a 16-byte
[Surface With Stride](MaliBifrost.Descriptors.md#surface-with-stride) (pointer, row stride, surface stride); on v7, 2- and 3-plane
YUV images use a [Multiplanar Surface](MaliBifrost.Descriptors.md#multiplanar-surface) entry per surface instead.

Surface array order:

- v7: for each layer (cube faces count as layers), for each sample, for each mip level, one entry.
- v6: for each layer (cube maps: each cube is one layer and the array size is divided by 6), for each level, for each face, for each
  sample, one entry.
- 3D textures have one entry per level; the depth comes from the texture's Depth field and the surface stride.

Surface pointer and strides:

- Linear and u-interleaved: pointer = base + level offset + layer x array stride + sample x surface stride (3D: + slice x surface
  stride); row stride and surface stride as in [Image layouts](#image-layouts).
- AFBC: pointer = header address of the level and layer, row stride = header row stride, surface stride = header plus body size of
  one layer (used by the hardware for range checking on v7).

#### AFBC and ASTC pointer tags

The low bits of a surface pointer carry flags (the surface addresses are aligned so these bits are free):

- AFBC ([AFBC Surface Flag](MaliBifrost.Descriptors.md#afbc-surface-flag)): YTR (colour transform used), on v6+ PREFETCH (Mesa
  always sets it), WIDE_BLOCK (32x8 superblocks), SPLIT_BLOCK; on v7 TILED_HEADER and CHECK_PAYLOAD_RANGE (set for every
  dimension except 3D, whose surface stride does not cover the body).
- ASTC: the block size, using the [ASTC 2D Dimension](MaliBifrost.Descriptors.md#astc-2d-dimension) codes as
  `height_code << 3 | width_code`, or for 3D blocks the [ASTC 3D Dimension](MaliBifrost.Descriptors.md#astc-3d-dimension) codes as
  `depth << 4 | height << 2 | width`. On v7 narrow (8-bit) ASTC decoding of non-sRGB data is selected with the ASTC_2D_NARROW /
  ASTC_3D_NARROW format.

Format restriction on v7 with AFBC: only some component orders are allowed. Mesa splits any order into an allowed "pre" order
(RGBA, RGB1, RRRR, RRR1, RRRA, 000A, 0001, 0000) and a bijective "post" swizzle, uses the pre order (switching RGB and BGR
formats when needed) and composes the post swizzle into the view swizzle; sampler border colours are then pre-swizzled with the
inverse.

[Sampler](MaliBifrost.Descriptors.md#sampler) (32 bytes): filters, wrap modes, LOD clamp and bias, compare function (Mesa flips
the comparison sense), seamless cube, border colour; on v6+ mipmap mode NONE exists, round-to-nearest-even should be cleared for
nearest filtering to get floor() behaviour, and anisotropic filtering uses LOD algorithm ANISOTROPIC with a maximum anisotropy
(only on models and revisions listed in section 1).

### Blending

Per render target, a 16-byte [Blend](MaliBifrost.Descriptors.md#blend) descriptor: word 0 flags (sRGB, load destination, round to
framebuffer precision = not dithered, alpha-to-one) and the fixed-function blend constant; word 1 the
[Blend Equation](MaliBifrost.Descriptors.md#blend-equation); words 2-3 the [Internal Blend](MaliBifrost.Descriptors.md#internal-blend)
with mode OFF, OPAQUE, FIXED_FUNCTION or SHADER.

- Blend shaders are given by the low 32 bits of their address only: they must lie in the same 4 GiB region as the fragment shader.
  The return address offset is passed for v6/v7.
- In fixed-function mode the conversion memory format must use component order RGBA, not RGB1, on v7.
- Fixed-function blending of SRC = DST_ALPHA, DST = 1 - DST_ALPHA into a target without alpha must be programmed as opaque
  (the hardware gets it wrong otherwise).
- MSAA with a blend shader needs per-sample shading for the whole fragment shader and the sample id preloaded.

### Renderer state notes

When no fragment shader is needed, Mesa uses properties: shader modifies coverage, allow forward pixel kill (both directions), ZS
update FORCE_EARLY, and overdraw alpha flags set. Bifrost has no native point sprites; the `point sprite coord origin max y`
property selects the gl_PointCoord orientation.

## 12. Display

Not applicable: the GPU has no display engine. Scan-out is done by the SoC's own display controller, which reads the
buffers the GPU renders (linear, u-interleaved or AFBC, see [Image layouts](#image-layouts)).

## 13. Video and other engines

Not applicable: the GPU has no video codec, copy engine or NPU. Copies and blits are done with compute or fragment jobs.

## 14. Interrupts

Three lines, each with RAWSTAT / CLEAR / MASK / STAT registers (STAT = RAWSTAT & MASK):

| Line | Registers | Bits |
|---|---|---|
| gpu | 0x020-0x02C | 0 FAULT, 7 MULTIPLE_FAULT, 8 RESET_COMPLETED, 9 POWER_CHANGED, 10 POWER_CHANGED_ALL, 16 PERFCNT_SAMPLE_COMPLETED, 17 CLEAN_CACHES_COMPLETED |
| job | 0x1000-0x100C | bit js: slot js done; bit js + 16: slot js failed |
| mmu | 0x2000-0x200C | bit n: page fault in AS n; bit n + 16: bus error in AS n |

Handling order and rules:

- **GPU**: read GPU_FAULT_STATUS and GPU_INT_STAT. On FAULT or MULTIPLE_FAULT, log FAULT_STATUS (exception code in bits 7:0,
  access type in 9:8, source id in 31:16) and FAULT_ADDRESS, and mask all GPU interrupts (GPU_INT_MASK = 0) to avoid an interrupt
  storm. Deliver PERFCNT_SAMPLE_COMPLETED and CLEAN_CACHES_COMPLETED to their waiters. Write GPU_INT_CLEAR = STAT.
- **Job**: the hard handler checks JOB_INT_STAT, writes JOB_INT_MASK = 0 and defers to a thread; the thread runs the loop in
  [Completion and errors](#completion-and-errors) until RAWSTAT reads 0, then restores JOB_INT_MASK = 0x00070007.
- **MMU**: the hard handler checks MMU_INT_STAT, writes MMU_INT_MASK = 0 and defers; the thread takes the lowest AS with a pending
  bit (`ffs(status | status >> 16) - 1`), reads AS_FAULTSTATUS/FAULTADDRESS, writes MMU_INT_CLEAR for both of that AS's bits, then
  either grows the heap or disables the AS (section 9). It loops over the remaining bits and re-reads RAWSTAT (ignoring faulty
  address spaces), and finally sets MMU_INT_MASK = ~faulty_mask.
- During runtime suspend each handler first masks its line (MASK = 0) and waits for running handlers to finish; handlers ignore
  interrupts while the device is marked suspended (the lines are shared).

AS_FAULTSTATUS fields: exception type [7:0] (codes 0xC0-0xEF, see [Exception codes](MaliBifrost.Registers.md#exception-codes)),
access type [9:8] (0 atomic, 1 execute, 2 read, 3 write), bit 10 decoder fault (1) or slave fault (0), source id [31:16]
(core id, uTLB and requester fields in [Fault source id](MaliBifrost.Registers.md#fault-source-id)).

JOB_INT_THROTTLE (0x1014) delays the external job interrupt by the programmed number of GPU cycles without delaying
JOB_INT_STAT; no driver programs it, so leave it at 0. The EVENT_IRQ registers (0x1020-0x102C) and the per-slot EVENT registers
appear in kbase's register map but are used by no driver; leave them masked.

## 15. Power, clocks, thermal, reset

### Power domains inside the GPU

Power-on order is L2, then shader cores, then tiler; power-off order is shader cores, tiler, then L2. Values and timeouts are in
sections 6 and 7. The core stack registers (0xE00-0xE44, from G72 on) are normally driven by the SoC's power domain controller:
Linux never touches them, and kbase writes STACK_PWRON/STACK_PWROFF (a stack bitmap) only when its `corestack_driver_control`
option is on, in which case it also sets JM_CONFIG bit 8 and powers the stacks on before the shader cores and off after them.

kbase errata in power management: on parts with GPU2017_1336 (every Bifrost part in kbase's lists) kbase keeps L2 powered while
the GPU is powered (a build option instead lowers the GPU clock while L2 powers up); on parts with TTRX_921 (every Bifrost part) it
cleans and invalidates L2 (GPU_CMD = 8) before powering shader cores off, because cache-line evictions can be lost otherwise.
Linux implements neither.

### Runtime PM

- Autosuspend after 50 ms idle. Runtime suspend is refused while any job is in flight.
- Suspend: stop DVFS, mask and synchronise the job, MMU and GPU interrupts, power off the GPU domains (section 6); on SoCs with
  runtime clock control (Renesas, Allwinner H616) also disable the clocks and assert the reset.
- Resume: de-assert reset and enable clocks if they were turned off, then perform a full device reset (soft reset, power on,
  MMU reset, job interrupt enable, counter reset) and resume DVFS. All address space bindings are forgotten, so every context
  re-programs its AS on its next job.
- System suspend first forces a runtime suspend, then on MT8183b, MT8186, MT8188, MT8192 and MT8370 disables the clocks and drops
  the OPP (which turns the regulators off). System resume, in the opposite order: set the fastest OPP (restoring the supply),
  enable the clocks, then force a runtime resume (which performs the full device reset above).

### DVFS

Linux uses the `simple_ondemand` governor with an up-threshold of 45 % busy and a down-differential of 5 %, a 50 ms polling period,
busy time measured from job submission to completion, the device-tree OPP table (filtered by the optional `speed-bin` nvmem
cell), and registers a thermal cooling device for it.

### Cache maintenance

- Chains normally clean and invalidate the GPU caches at start and end through JS_CONFIG; with flush reduction the start flush
  is skipped when no flush happened since JS_FLUSH_ID_NEXT was sampled.
- Explicit: GPU_CMD = 7 (clean) or 8 (clean and invalidate), then wait for GPU_INT CLEAN_CACHES_COMPLETED. Linux uses this after a
  performance counter sample on non-coherent systems (ACE-Lite or none) so the CPU sees the dump.
- Cache Flush jobs (type 3) can do the same from a chain.

### Reset and recovery

Triggered by a job timeout, an MMU command timeout (AS_ACTIVE stuck), or a fault that needs a reset:

1. Stop accepting submissions. Write JOB_INT_MASK = 0 and wait for the interrupt handler to finish.
2. For every slot: JS_COMMAND_NEXT = 0 (NOP) to drop the queued chain, then JS_COMMAND = 2 (SOFT_STOP).
3. Poll JOB_INT_JS_STATE every 10 us for up to 10 ms until no slot is active, ignoring slots that already have an interrupt
   pending in RAWSTAT.
4. Run the job interrupt loop once more to collect completions; forget all remaining in-flight chains.
5. Device reset: soft reset (with hard-reset fallback), power on, MMU reset (forget all AS bindings, MMU_INT_CLEAR = MMU_INT_MASK
   = 0xFFFFFFFF), JOB_INT_CLEAR = 0x00070007, performance counter reset.
6. Resubmit the chains that had not completed (a soft-stopped chain restarts from its saved TAIL), then JOB_INT_MASK = 0x00070007.

### Protected mode

Not used by Linux. kbase's sequence (`backend/gpu/mali_kbase_jm_rb.c`, `mali_kbase_pm_driver.c`):

Enter:

1. Disable performance counters.
2. Power shader cores and L2 off through a power override.
3. On an ACE system, wait for L2 to be off, then set COHERENCY_ENABLE = ACE-Lite (0).
4. On parts with TGOX_R1_1234 (section 16), power L2 on again under an override reference and wait until it is on.
5. Write GPU_CMD = 9 (SET_PROTECTED_MODE), or call the platform's protected-mode callback (a secure monitor may own the switch).
   GPU_STATUS bit 7 then reads 1.
6. Run the protected jobs with JS_CONFIG bit 15 (DISABLE_DESCRIPTOR_WR_BK) set.

Exit: power L2 off, then soft-reset the GPU (the only way out of protected mode), check that GPU_STATUS bit 7 reads 0, restore
the coherency mode and re-enable counters. Protected memory itself is a platform (TrustZone) matter that no source describes.

### Performance counters

1. Enable (the dump buffer must be mapped in an address space that is bound, section 9): write GPU_INT_CLEAR = 0x10000
   (PERFCNT_SAMPLE_COMPLETED); GPU_CMD = 3 (PERFCNT_CLEAR); bind the AS and keep a reference on it; start the cycle counter
   (GPU_CMD = 5, reference-counted together with jobs that request it); write PRFCNT_JM_EN, PRFCNT_SHADER_EN, PRFCNT_MMU_L2_EN and
   PRFCNT_TILER_EN = 0xFFFFFFFF (in that order); then PERFCNT_CFG = AS << 4 | SETSEL(counterset) << 8 | 1 (mode MANUAL; 0 is OFF,
   2 is TILE). Counter sets 0 and 1 exist on Bifrost (the SETSEL field is written only on Bifrost and later). kbase
   (`backend/gpu/mali_kbase_instr_backend.c`) writes the enables its client asked for rather than all ones, and orders it
   differently: wait for GPU_STATUS bit 2 (PRFCNT_ACTIVE) to clear, write PERFCNT_CFG = AS << 4 | set << 8 | 0 (OFF), wait
   for PRFCNT_ACTIVE again, write PERFCNT_BASE, the JM, shader, MMU/L2 and tiler enables, then PERFCNT_CFG again with mode
   MANUAL; disable is a wait for PRFCNT_ACTIVE to clear, then PERFCNT_CFG = 0.
2. Sample: write PERFCNT_BASE_LO/HI = the dump buffer GPU VA; GPU_INT_CLEAR = 0x30000 (CLEAN_CACHES_COMPLETED and
   PERFCNT_SAMPLE_COMPLETED); GPU_CMD = 4 (PERFCNT_SAMPLE). When PERFCNT_SAMPLE_COMPLETED arrives: if the selected coherency is
   ACE the dump is complete; otherwise (ACE-Lite or none) issue GPU_CMD = 7 (CLEAN_CACHES) and the dump is complete when
   CLEAN_CACHES_COMPLETED arrives. Linux waits at most 1 s. GPU_STATUS bit 2 (PRFCNT_ACTIVE) reads 1 while a sample is in progress.
3. Dump buffer size = (L2 slices + fls(SHADER_PRESENT) + 2) blocks x 64 counters x 4 bytes, where L2 slices = MEM_FEATURES[11:8]
   + 1 (cores missing from a sparse SHADER_PRESENT still get a block; kbase lays out the buffer the same way, so Mesa's
   popcount-based reading is wrong for sparse masks). The first four values of each block are a header. Layout per chip in
   [MaliBifrost.Counters.md](MaliBifrost.Counters.md).
4. Disable: PERFCNT_CFG = 0 (OFF), then PRFCNT_JM_EN, PRFCNT_SHADER_EN, PRFCNT_MMU_L2_EN, PRFCNT_TILER_EN = 0; stop the cycle
   counter (GPU_CMD = 6 when its last user goes) and release the AS reference.
5. A GPU reset loses the counter configuration and all AS bindings: after the reset Linux re-runs the register part of step 1
   (AS bind, cycle counter, enables, PERFCNT_CFG), reports the interrupted sample to user mode as "retry", and only if that
   re-enable fails marks the session dead.

### Crash dumps

On a timeout Linux writes a device coredump (format version 1.0): a sequence of objects, each with a 2000-byte header (four u32:
magic 0x464E4150 "PANF", type, file size, file offset; then a 1984-byte type-specific union: for REG the job chain address u64,
GPU_ID, major, minor u32 and BO count u64; for BOMAP a valid flag, the BO's GPU VA and two data words), of types REG (0: a list
of (register offset, value) u32 pairs including GPU_ID,
the feature registers, the present and ready bitmaps, the job slot and AS registers), BOMAP (1), BO (2) and TRAILER (3). This
is a Linux convention, not a hardware format.

## 16. Quirks and workarounds

| Issue | Chips | Condition | Effect and workaround | Linux status |
|---|---|---|---|---|
| 9435 | all | always | The compute end-point has a 4-deep task queue; a soft stop completes only after up to four tasks finish. kbase: soft-stop timeouts would have to be 4x longer for OpenCL conformance, so it runs its scheduling (soft-stop) timer only when at least two compute contexts or at least one graphics context are active. | Listed, no code (kbase implements) |
| TMIX_8463 | G71 | all revisions | L2 must not be in a power transition when the GPU is reset; busy-wait (bounded by the cache-clean timeout) for L2_PWRTRANS to read 0 before resetting. | Listed, no code (kbase implements) |
| TMIX_8438 | G71 | all revisions | A hard stop issued shortly after a soft stop can report STOPPED instead of TERMINATED; treat STOPPED after a hard stop as TERMINATED. | Listed, no code (kbase implements) |
| T76X_3953 | G71 | r0p0 status 1 ("05dev0", revision 0x0001) | Tiler clock gating stalls the GPU: set TILER_CONFIG bit 0. | Implemented |
| G71 coherency | G71 | COHERENCY_FEATURES reads ACE only | Write JM_CONFIG = 0xC to force-advertise ACE-Lite and ACE. | Implemented |
| TGOX_R1_1234 | Linux: G31 r1p0; kbase: TGOX (G52) r1p0 | entering protected mode | L2 must be powered on (and kept on through an override reference) before GPU_CMD = SET_PROTECTED_MODE is written. | Listed, no code (protected mode unused); kbase implements |
| TLS hashing | Linux: G31, G76; kbase: G52, G76 | always | SHADER_CONFIG bit 17 (TLS_HASH_ENABLE) must be set. | Implemented |
| GPU2017_1336 | all (kbase) | always | kbase keeps L2 powered whenever the GPU is powered (or slows the clock during L2 power-up). Meaning of the erratum not stated. | Not listed by Linux |
| TTRX_921 | all (kbase) | shader core power-off | Clean and invalidate L2 before powering shader cores off (evictions can be lost). | Not listed by Linux |
| IDVS group size | G52, G76 | always | JM_CONFIG IDVS group size = 0xF. | Implemented |
| Amlogic power override | Amlogic G12A/GXM SoCs | compatible string | Write PWR_KEY = 0x2968A819, then PWR_OVERRIDE1 = 0x00200FFF (meaning undocumented), at every power-on. | Implemented |
| MediaTek page tables | MT8188, MT8192, MT8370 (MT8188/MT8192 are Valhall G57) | compatible string | Use the AArch64 4K page-table format instead of Mali LPAE. | Implemented |
| Tiler heap sharing | all | user mode | One heap per device: tiler and fragment chains of different contexts must not interleave. | Mesa lock |
| TSIX-2033 | all Bifrost | clean-tile write enabled on any target | Pre-frame shader mode INTERSECT breaks; use ALWAYS instead. | Mesa |
| v6 pipelining | G71, G72 | always | Tiles must be double-buffered: the tile size must fit in the full colour budget without disabling pipelining. | Mesa |
| v6 CRC with MRT | G71, G72 | several RTs | CRC covers all RTs; allowed only if their per-tile write size is at most 1600 bytes. | Mesa |
| v6 AFBC tile order | G71, G72 | superblock larger than the tile block | No reverse-issue-order bit: possible corruption when tiles share a superblock. | Mesa warns |
| v7 AFBC component orders | v7 | AFBC textures | Only some component orders allowed; decompose and compose a swizzle. | Mesa |
| v7 fixed-function RGB1 | v7 | fixed-function blend | Use RGBA, not RGB1, as the conversion component order. | Mesa |
| Blend shader address | v6, v7 | blend shaders | Blend shader must share the upper 32 address bits with the fragment shader. | Mesa |
| DST_ALPHA blending | v6, v7 | target without alpha | Program SRC=DST_ALPHA, DST=1-DST_ALPHA, ADD as opaque. | Mesa |
| Executable placement | all | executable buffers | Never cross a 16 MiB boundary (24-bit PC) or a 4 GiB boundary; no start/end on a 4 GiB boundary, not within 16 MiB below one; Linux aligns to the size, kbase to 16 MiB. | Linux, kbase |

### kbase errata lists per revision

kbase (`mali_base_hwconfig_issues.h`, revision mapping in `mali_kbase_hw.c`) attaches these issue numbers. "+" marks the
difference from the row above it.

| Part | Revisions | Issues |
|---|---|---|
| G71 (TMIX) | r0p0 status 1 (0x0001) | 9435, 10682, 11054, T76X_3953, TMIX_7891, TMIX_8042, TMIX_8133, TMIX_8138, TMIX_8206, TMIX_8343, TMIX_8463, TMIX_8456, TMIX_8438, TSIX_2033, TTRX_921, GPU2017_1336, TITANHW_2710, GPU2022PRO_148, TITANHW_2938 |
| G71 | r0p0 (0x0002), r0p1 (0x0010) | as above with TMIX_7940 instead of T76X_3953 |
| G72 (THEX) | r0p0 to r0p2 (incl. status 1) | 9435, 10682, 11054, TMIX_7891, TMIX_8042, TMIX_8133, TSIX_2033, TTRX_921, GPU2017_1336, TITANHW_2710, GPU2022PRO_148, TITANHW_2938 |
| G72 | r0p3 | as above without 11054 |
| G51 (TSIX) | r0p0, r0p1 | 9435, 11054, TMIX_8133, TSIX_1116, TSIX_2033, TSIX_1792, TTRX_921, GPU2017_1336, TTRX_3464, TITANHW_2710, GPU2022PRO_148, TITANHW_2938 |
| G51 | r1p0 | as above without TSIX_1792 |
| G51 | r1p1 | as r1p0 without 11054 |
| G31 (TDVX) | r0p0 | 9435, TMIX_8133, TSIX_1116, TSIX_2033, TTRX_921, GPU2017_1336, TTRX_3464, TITANHW_2710, GPU2022PRO_148, TITANHW_2938 |
| G76 (TNOX) | r0p0 | the G31 list + TNOX_1194, KRAKEHW_2321 |
| G52 (TGOX) | r0p0 | the G31 list + TNOX_1194, KRAKEHW_2321 |
| G52 | r1p0 | the G31 list + TGOX_R1_1234, KRAKEHW_2321 |

kbase code acts on 9435, T76X_3953, TMIX_8463, TMIX_8438, TGOX_R1_1234, TTRX_921 and GPU2017_1336 (described above); TSIX_2033 is
handled in user mode (section 11); TITANHW_2938 is used only by CSF (Valhall and later) code. For 10682, 11054, TMIX_7891,
TMIX_7940, TMIX_8042, TMIX_8133, TMIX_8138, TMIX_8206, TMIX_8343, TMIX_8456, TSIX_1116, TSIX_1792, TNOX_1194, TTRX_3464,
TITANHW_2710, GPU2022PRO_148 and KRAKEHW_2321 no kernel code exists in the tree examined; their effects are handled (if at all) in
Arm's closed user-mode driver and are not documented.

## 17. Kernel-to-user interface

Linux panfrost driver version 1.7. Ioctls (DRM command base + number):

| Nr | Name | Direction | Argument (fields in order, with sizes) |
|---|---|---|---|
| 0x00 | SUBMIT | W | jc u64 (first job VA), in_syncs u64 (array of syncobj handles), in_sync_count u32, out_sync u32, bo_handles u64, bo_handle_count u32, requirements u32 (bit 0 FS: fragment slot; bit 1 CYCLE_COUNT: keep the cycle counter running), jm_ctx_handle u32, pad u32 |
| 0x01 | WAIT_BO | W | handle u32, pad u32, timeout_ns s64 (absolute) |
| 0x02 | CREATE_BO | RW | size u32, flags u32 (1 NOEXEC, 2 HEAP, 4 WB_MMAP), handle u32 (out), pad u32, offset u64 (out GPU VA) |
| 0x03 | MMAP_BO | RW | handle u32, flags u32, offset u64 (out fake mmap offset) |
| 0x04 | GET_PARAM | RW | param u32, pad u32, value u64 (out) |
| 0x05 | GET_BO_OFFSET | RW | handle u32, pad u32, offset u64 (out GPU VA) |
| 0x06 | PERFCNT_ENABLE | W | enable u32, counterset u32 (debug interface) |
| 0x07 | PERFCNT_DUMP | RW | buf_ptr u64, state u32 (out flags: 1 session dead, 2 interrupted by reset), pad u32 |
| 0x08 | MADVISE | RW | handle u32, madv u32 (0 WILLNEED, 1 DONTNEED), retained u32 (out) |
| 0x09 | SET_LABEL_BO | RW | handle u32, pad u32, label u64 (string pointer) |
| 0x0A | JM_CTX_CREATE | RW | handle u32 (out), priority u32 (0 LOW, 1 MEDIUM, 2 HIGH) |
| 0x0B | JM_CTX_DESTROY | RW | handle u32, pad u32 |
| 0x0C | SYNC_BO | RW | ops u64 (array of {handle u32, type u32 (0 flush, 1 flush and invalidate), offset u32, size u32}), op_count u32, pad u32 |
| 0x0D | QUERY_BO_INFO | RW | handle u32, extra_flags u32 (out: bit 0 imported), create_flags u32 (out), pad u32 |

Buffer flag rules: HEAP requires NOEXEC and forbids WB_MMAP; heap sizes are rounded up to 2 MiB; heap buffers cannot be
CPU-mapped. Without IO coherency, buffers are mapped write-combined for the CPU unless WB_MMAP is given.

GET_PARAM values: 0 GPU_PROD_ID, 1 GPU_REVISION, 2 SHADER_PRESENT, 3 TILER_PRESENT, 4 L2_PRESENT, 5 STACK_PRESENT, 6 AS_PRESENT,
7 JS_PRESENT, 8 L2_FEATURES, 9 CORE_FEATURES, 10 TILER_FEATURES, 11 MEM_FEATURES, 12 MMU_FEATURES, 13 THREAD_FEATURES,
14 MAX_THREADS, 15 THREAD_MAX_WORKGROUP_SZ, 16 THREAD_MAX_BARRIER_SZ, 17 COHERENCY_FEATURES, 18-21 TEXTURE_FEATURES0-3,
22-37 JS_FEATURES0-15, 38 NR_CORE_GROUPS, 39 THREAD_TLS_ALLOC, 40 AFBC_FEATURES, 41 SYSTEM_TIMESTAMP, 42 SYSTEM_TIMESTAMP_FREQUENCY,
43 ALLOWED_JM_CTX_PRIORITIES (bitmask of allowed priorities), 44 SELECTED_COHERENCY (0 ACE-Lite, 1 ACE, 31 none). Most return the
register of the same name unmodified.

At most 64 JM contexts per open file. A SUBMIT with the FS requirement goes to slot 0, any other to slot 1.

## 18. Implementation checklist

1. **Probe and identify.** Map the registers, enable clocks/regulators/power domains, soft reset (hard-reset fallback), read
   GPU_ID and the feature registers, match the model table, write COHERENCY_ENABLE. Test: GPU_ID decodes to the expected product;
   SHADER_PRESENT, L2_PRESENT, AS_PRESENT, JS_PRESENT, JS_FEATURES(0..2) are plausible (record them: the per-chip values are not
   published); reset completes on cold boot and after a second reset; GPU_STATUS bit 7 reads 0 after reset.
2. **Power.** Program the quirk registers, power L2, shader cores, tiler; power off in reverse order. Test: READY equals the
   requested bitmaps; PWRTRANS returns to 0; repeated cycles work.
3. **Interrupts.** Wire all three lines with mask/clear handling. Test: CLEAN_CACHES via GPU_CMD = 8 raises the GPU interrupt.
4. **MMU.** Build Mali LPAE tables (or AArch64 where required), bind one AS, run the LOCK + FLUSH_PT sequence after updates. Test:
   map one page, run a Write Value job that stores an immediate to it, read it back; then access an unmapped address and check
   the MMU fault interrupt, AS_FAULTSTATUS (translation fault 0xC0-0xC3) and AS_FAULTADDRESS.
5. **Job submission.** Submit single-job chains (Null, Write Value) on slot 1 through the `_NEXT` registers; handle done/error
   bits, two queued chains per slot with the chain flag, and JS_STATE. Test: back-to-back chains with only one interrupt; a chain
   with a bad descriptor reports a fault code in JS_STATUS and does not wedge the slot; soft and hard stop.
6. **Address-space juggling.** More contexts than address spaces, LRU stealing, re-enable after fault. Test: 20 contexts
   alternating submissions.
7. **Growable heap.** Map a heap buffer with no pages and grow it in 2 MiB steps on translation faults. Test: a tiler job on a
   large frame faults and completes.
8. **Compute.** Upload a Bifrost shader, Renderer State, Local Storage, Draw, Invocation; run a compute job. Test: a shader writing
   its global invocation id; workgroup-local memory; spilling (TLS) with TLS hashing on G31/G76.
9. **Vertex/tiler/fragment.** Build the framebuffer descriptor (parameters, render target), tiler context and heap, a compute job
   for vertex shading, a tiler job, a fragment job on slot 0 after the tiler chain. Test: one clear-coloured triangle in a linear
   render target; then u-interleaved and AFBC targets; then MSAA with each sample pattern.
10. **IDVS.** Indexed-vertex jobs with and without a secondary shader. Test: an indexed mesh with gaps in the index range.
11. **Textures and blending.** Linear, u-interleaved, AFBC (with each flag) and compressed textures; fixed-function and shader
    blending.
12. **Reset and timeouts.** An endless job chain (a job whose Next points to itself) must be stopped by the 500 ms timeout and the
    reset sequence; work submitted afterwards must run.
13. **Runtime PM and DVFS.** Autosuspend after idle, resume with a full reset; OPP changes under load.
14. **Counters.** Enable, sample, check the block layout against [MaliBifrost.Counters.md](MaliBifrost.Counters.md) (GPU_ACTIVE
    increases while a job runs; header value 2 of each block equals the enable mask).
15. **Errata.** On G71, wait for L2_PWRTRANS = 0 before reset (TMIX_8463) and treat STOPPED after a hard stop as TERMINATED
    (TMIX_8438). Decide the TLS-hashing set (section 1) on the chips at hand.
16. **Protected mode** (only if the platform provides secure memory): the enter and exit sequences of section 15.

## 19. Open gaps

Each entry says what is unknown, what was searched, and what would settle it. Sources searched for every entry: Linux, Mesa,
kbase g29p1 and r18p0 (Rockchip tree and its uAPI headers), mesa-amber, igt-gpu-tools, the Linux bindings, the web.

### Needs a hardware test

The sources document the expected behaviour; only a run on hardware can confirm it.

- **Nothing here was checked on real hardware.** Settled only by running the checklist of section 18 on each chip.
- JOB_INT_JS_STATE: bit js = current chain active, bit js + 16 = queued chain waiting (kbase register description and kbase's
  completion counting).
- JOB_INT_THROTTLE delays only the external interrupt line, not JOB_INT_STAT (kbase r18p0 description).
- JS_XAFFINITY bit 0 enable, bit 8 tiler, bit 16 L2 (kbase r18p0 and g29p1 headers); unused by all drivers.
- FLUSH_PT/FLUSH_MEM release the lock taken by LOCK on Bifrost (kbase states it; Linux and kbase rely on it).
- The L2_MMU_CONFIG 2-bit and 3-bit limit encodings (kbase `mali_kbase_config_defaults.h`).
- The IDVS group size meaning (tasks per group = value + 1) and its effect on G52 and G76.
- Sparse AFBC: the GPU places superblock k's payload in slot k of the body (Linux `drm_fourcc.h`).
- STACK_PWRON/PWROFF are writable (kbase) rather than read-only (Linux header) on G72 and later.
- Protected-mode entry and exit (kbase sequence, section 15), including TGOX_R1_1234 on whichever of G31/G52 r1p0 has it.
- The SoC-to-GPU table of section 1 (from LKML threads and device-tree patches): confirm by reading GPU_ID on each SoC.
- **JM_CONFIG FORCE_COHERENCY_FEATURES value.** Linux writes 0xC; kbase r18p0 and g29p1 both write 0x4 (protocol numbers 0 | 1
  shifted by 2; section 5 and the Registers companion). Neither gives the field width. Experiment on a G71 whose
  COHERENCY_FEATURES reads ACE only: write each value and read COHERENCY_FEATURES back.
- **G31/G52 disagreement** for TLS_HASHING, the 3-bit L2_MMU_CONFIG layout and TGOX_R1_1234 (Linux: G31; kbase: G52, by
  product code 7.2). Mainline follows Linux. Experiment: on G31 and G52 run a spilling shader with TLS_HASH_ENABLE on and off;
  write 7 to L2_MMU_CONFIG bits 14:12 and read back.
- **v6 linear row-stride alignment** for formats with whole-byte channels of different widths: Mesa tests only the first
  channel. A driver can stay safe by aligning to the whole pixel size. Experiment on G71/G72: import linear images of such a
  format with strides aligned to the first channel only and to the pixel size, and compare sampling results.
- **What an absent core's counter block contains** for a sparse core mask (its position is settled). Experiment: a chip with a
  sparse SHADER_PRESENT.

### No public source

- **Meaning of most errata.** 10682, 11054, TMIX_7891/7940/8042/8133/8138/8206/8343/8456, TSIX_1116/1792, TNOX_1194, TTRX_3464,
  TITANHW_2710, GPU2022PRO_148, KRAKEHW_2321, GPU2017_1336: kbase lists them without kernel code or description; their handling,
  if any, is in Arm's closed user-mode driver. Not settable by experiment without Arm's errata notices.
- **Counter sets 1 and 2 and SHADER_CONFIG ALT_COUNTERS.** kbase confirms set 1 exists only for the shader-core and memory-system
  blocks on JM parts but names no counters. Experiment: sample set 1 under a known workload and correlate.

### Not needed by a driver

The hardware detail is unknown, but a driver works without it, as stated for each.

- **PWR_OVERRIDE0/1 fields.** Only the Amlogic value 0x00200FFF is known, and it is the only value any driver writes.
- **AFBC_FEATURES bits.** Drivers only test the register for zero.
- **AS_TRANSCFG INA_BITS and OUTA_BITS widths.** Start bits 6 and 14 are known; Linux writes INA_BITS = 55 - VA bits and kbase
  writes 0, and both work.
- **JS_CONFIG THREAD_PRI width.** Linux and kbase only ever write 8.
- **TLS hashing scheme.** Only the enable bit is known; Mesa sizes the TLS buffer the same way with or without hashing.
- **Tiler Context State words, Tiler Weights, and the polygon-list initialisation** on v6+. Mesa leaves them zero and the
  hardware initialises the list itself; the genxml names the fields only.
- **Per-chip AS_PRESENT and JS_FEATURES values.** A driver reads the registers; only kbase's software model gives values
  (8 address spaces; JS_FEATURES 0x20E/0x1FE/0x7E).
- **EVENT_IRQ and per-slot EVENT registers, GPU_USER_IN/OUT, REVIDR, the stage-2 MMU block, the binding's `event` interrupt:**
  present in kbase's map or the binding, used by no driver; leave them masked or unused.
- **Reset value of COHERENCY_ENABLE.** A driver writes the register after every reset (section 7), as kbase does.
- **Why executable memory must keep off 4 GiB boundaries.** Both Linux and kbase enforce the rule (section 9); the reason is
  not stated anywhere, and following the rule is enough.
- **Fault source-id core-id to unit mapping** for Bifrost. kbase decodes it only for architecture 9 and later; the id is used
  only in fault reports.

Display and video are not gaps: the GPU has neither (sections 12 and 13).
