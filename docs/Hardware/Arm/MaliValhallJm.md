# Arm Mali Valhall with the job manager (architecture v9: G57, G68, G77, G78)

This document describes the first Valhall generation of Arm Mali GPUs, the ones that are still driven through the **job manager**
(JM): the host writes the address of a chain of job descriptors into a hardware job slot, and the GPU walks the chain. The register
interface, MMU and power control are those of Midgard and Bifrost; what changed with Valhall is the shader core (a new instruction
set), and with it most of the in-memory descriptors: resource tables, standalone shader program descriptors, the separate
depth/stencil descriptor, plane-based textures and the **malloc IDVS** vertex path that replaces the vertex job plus tiler job pair.
From v10 on, Valhall moved to the command-stream frontend; that is [MaliValhallCsf.md](MaliValhallCsf.md).

Companion files:

- [MaliValhallJm.Descriptors.md](MaliValhallJm.Descriptors.md): every enum, structure and job aggregate of the v9 descriptor format
  (field positions, widths, encodings and defaults), generated from Mesa's v9 descriptor database.
- [MaliValhallJm.Formats.md](MaliValhallJm.Formats.md): the 22-bit Pixel Format word, every uncompressed, YUV and compressed format
  with its encoding and binding flags, and the blendable (render-target) format table.
- [MaliValhallJm.Counters.md](MaliValhallJm.Counters.md): the performance-counter block layouts for the G77 and G78 counter sets.

Related documents: [MaliBifrost.md](MaliBifrost.md) (v6/v7, the same job manager with the Bifrost descriptors),
[MaliMidgard.md](MaliMidgard.md) and [MaliMidgard.Registers.md](MaliMidgard.Registers.md) (the job-manager register map shared by
Midgard, Bifrost and v9 Valhall), [MaliValhallCsf.md](MaliValhallCsf.md) (v10 and later, including the page-table format),
[MaliShaderIsa.md](MaliShaderIsa.md) with [MaliShaderIsa.Valhall1.md](MaliShaderIsa.Valhall1.md),
[MaliShaderIsa.Valhall2.md](MaliShaderIsa.Valhall2.md) and [MaliShaderIsa.ValhallEnums.md](MaliShaderIsa.ValhallEnums.md) (the
Valhall shader instruction set), and [MaliUtgard.md](MaliUtgard.md).

## 1. Scope and identification

### Chips

| Product | Arm code name | Product model (arch_major.product_major) | GPU_ID[31:16] | Linux (panfrost) | Mesa (Gallium panfrost, PanVK) | Notes |
|---------|---------------|------------------------------------------|--------------:|------------------|--------------------------------|-------|
| Mali-G77 | tTRx | 9.0 (masked 0x9000) | 0x90?0, arch_minor 0 | not in the model table, probe fails | not in the model table | First Valhall product; kbase revisions r0p0, r0p1, r0p2 |
| Mali-G57 | tNAx | 9.1 (masked 0x9001) | 0x9001 (arch_rev 0 on the chips Mesa lists) | "g57", revision r0p0 listed | product 9.0.1, name "G57", counters "G77" | kbase revisions r0p0, r0p1 |
| Mali-G78 | tBEx | 9.2 (masked 0x9002) | 0x92?2, arch_minor 2 | not in the model table | not in the model table | kbase revision table r0p0, r0p1, r1p0 (r1p1 has an erratum list of its own in `mali_base_hwconfig_issues.h`, but the table never selects it: an r1p1 part falls back to r1p0, whose list is identical) |
| Mali-G57 (MediaTek MT8192) | - | product_major 3 | 0x9003 | listed separately | product 9.0.3, name "G57", counters "G77" | Non-standard ID reported by MT8192; not in kbase's table |
| Mali-G57 MC3 (MediaTek MT8188) | - | product_major 3 | 0x9093 | listed, but see below | product 9.0.3 after decoding | arch_rev field is 9 |
| Mali-G68 | lBEx ("lite" tBEx) | 9.4 (masked 0x9004) | 0x92?4, arch_minor 2 | "g68" (table entry 0x9004, matched after masking), revisions r1p0 and r1p1 | product 9.2.4, name "G68", counters "G78" | Shares tBEx's feature set; kbase revisions r1p0, r1p1 |
| Mali-G78AE | tBAx | 9.5 (masked 0x9005) | 0x9E45 in kbase's software model (arch 9.14.4) | not in the model table | not in the model table | Automotive variant with GPU partitioning (PTM registers, 5.1); kbase revisions r0p0, r0p1, r0p2 |

The code names, product models, product-to-name mapping and revision lists come from Arm's own kernel driver ("kbase", Bifrost/Valhall
JM release g29p1 as shipped in rockchip-linux `drivers/gpu/arm/bifrost/`: `mali_kbase_core_linux.c` product-name table,
`mali_kbase_hw.c` issue table, `backend/gpu/mali_kbase_model_dummy.c` software-model GPU_IDs). kbase identifies a model only by
arch_major and product_major (GPU_ID bits 31:28 and 19:16; `mali_kbase_gpuprops.c` builds the model number from those two fields
alone); arch_minor and arch_rev select the register map (section 5) but not the model. The named product constants themselves live
in kbase's uAPI header, which the rockchip-linux tree does not carry; the product_major of tTRx (0), tBEx (2) and tBAx (5) is read
from the software model, which pairs each code name with a GPU_ID, and that of lBEx (4) and tNAx (1) agrees with Linux panfrost and
Mesa. The arch_minor values 0 for tTRx/tNAx, 2 for tBEx and 14 for tBAx are from kbase's software model (and match its v9.0, v9.2 and
v9.14 register maps); kbase has no software model for lBEx, and its arch_minor of 2 comes from Mesa's model table (product 9.2.4)
together with kbase giving lBEx the tBEx feature set, which includes L2_CONFIG, a v9.2 register; the arch_rev nibble of G77, G78 and G68 silicon is not given by any source ("?" above). The
software model reports tTRx and tNAx with arch_rev 8 (0x9080, 0x9081), which shows that arch_rev is not fixed per product.

Only G57 and G68 are supported by the open drivers. G77, G78 and G78AE share the architecture and descriptor format, so everything
below applies to them; their errata differ (section 16). Both counter sets are present in Mesa, which uses the G77 layout for G57 and
the G78 layout for G68.

### GPU_ID decoding

GPU_ID (offset 0x000) is a 32-bit register:

| Bits | Field | Meaning |
|------|-------|---------|
| 31:28 | arch_major | 9 for every chip in this document |
| 27:24 | arch_minor | 0 for G77 and G57, 2 for G78 and G68, 14 for G78AE (kbase); selects the register map |
| 23:20 | arch_rev | 0 on the G57/G68 chips Mesa lists, 9 on MT8188; not fixed per product (kbase's model uses 8) |
| 19:16 | product_major | 0 G77, 1 G57, 2 G78, 3 G57 (MT8192 and MT8188), 4 G68, 5 G78AE (kbase for 0, 2, 5) |
| 15:12 | version_major | the "rN" of the revision |
| 11:4 | version_minor | the "pN" of the revision |
| 3:0 | version_status | engineering status, ignored when matching |

The upper half (bits 31:16) is the product ID, the lower half the revision. Mesa's product number for its model table is
`(arch_major << 16) | (arch_minor << 8) | product_major`, so arch_rev does not take part in the match. An arch_major of 0xF would
mean the newer 64-bit ID layout, which only v15 uses.

The Linux driver matches the product ID after masking: when bits 15:12 of the 16-bit product ID are non-zero (true for every v9
chip), it keeps only bits 15:12 and 3:0 (mask 0xF00F), then compares with its table. For MT8188 this turns 0x9093 into 0x9003, so
the MT8188 chip matches the MT8192 entry, and the separate 0x9093 entry is never reached. The revision is matched first exactly, then
with the status bits cleared; a revision that is not listed gets the model's base feature and issue sets.

### Device-tree compatibles

| Compatible | Power domains | Flags | Notes |
|------------|---------------|-------|-------|
| `arm,mali-valhall-jm` | at most one, unnamed | none | Generic; regulator supply "mali" |
| `mediatek,mt8188-mali` | 3, named core0..core2 | clocks off and regulator off in system suspend; forces the AArch64 page-table format | G57 MC3 |
| `mediatek,mt8192-mali` | 5, named core0..core4 | as MT8188 | G57 MC5 |
| `mediatek,mt8370-mali` | 2, named core0, core1 | as MT8188 | G57 |
| `allwinner,sun50i-h616-mali` | at most one | clocks and reset handled in runtime PM | Not a v9 chip (the H616 has a Bifrost Mali-G31); shown only as the other user of the runtime-PM variant |
| `renesas,r9a09g047-mali`, `renesas,r9a08g046-mali` | at most one | runtime-PM clock/reset handling (clocks off and resets asserted in runtime suspend) | Not v9 chips: the binding (`Documentation/devicetree/bindings/gpu/arm,mali-bifrost.yaml`) and the SoC device trees (`arch/arm64/boot/dts/renesas/r9a08g046.dtsi`, `r9a09g047.dtsi`) pair them with the `arm,mali-bifrost` fallback, so they carry Bifrost GPUs; listed only as users of the runtime-PM variant |

Device trees normally list `arm,mali-valhall-jm` as the fallback after the SoC compatible.

### Identification registers

Everything a driver needs to size its data structures is read once after reset: GPU_ID, the FEATURES registers (L2, tiler, memory,
MMU, thread, texture 0..3, JS 0..15, AFBC, coherency) and the PRESENT masks (shader, tiler, L2, stack, AS, JS). Section 5 lists them;
section 7.2 gives the values Mesa derives from them. CORE_FEATURES (0x008) and THREAD_TLS_ALLOC (0x310) are not part of the v9
register map (kbase removes them for arch 9.0 and later, see 5.1), although Linux panfrost still reads them.

## 2. Sources

Linux 7.4-rc7 (commit 21eda3ea):

- `drivers/gpu/drm/panfrost/panfrost_regs.h`: register offsets and fields.
- `drivers/gpu/drm/panfrost/panfrost_gpu.c`: model table, reset, quirks, power on/off, cache flush, cycle counter.
- `drivers/gpu/drm/panfrost/panfrost_features.h`, `panfrost_issues.h`: per-model feature and erratum sets.
- `drivers/gpu/drm/panfrost/panfrost_job.c`, `panfrost_job.h`: job slots, submission, interrupts, timeouts, reset.
- `drivers/gpu/drm/panfrost/panfrost_mmu.c`, `panfrost_mmu.h`: address spaces, page tables, faults, heap growth.
- `drivers/gpu/drm/panfrost/panfrost_device.c`, `panfrost_device.h`: probe order, exception names, runtime PM, suspend.
- `drivers/gpu/drm/panfrost/panfrost_drv.c`: compatibles, ioctls, parameters, JM contexts.
- `drivers/gpu/drm/panfrost/panfrost_devfreq.c`: frequency scaling.
- `drivers/gpu/drm/panfrost/panfrost_perfcnt.c`: performance-counter dumps.
- `drivers/gpu/drm/panfrost/panfrost_gem.c`, `panfrost_gem_shrinker.c`: buffer objects and their placement.
- `drivers/gpu/drm/panfrost/panfrost_dump.c`, `include/uapi/drm/panfrost_drm.h`: user interface and core dumps.
- `drivers/iommu/io-pgtable-arm.c`: the Mali LPAE and AArch64 page-table formats.

Mesa 27.0.0-devel (commit 3a97c266):

- `src/panfrost/genxml/v9.xml`, `common.xml`: the v9 descriptor database (source of the Descriptors and Formats companions).
- `src/panfrost/model/pan_model.c`, `pan_model.h`: model table, tile-buffer sizes, rates.
- `src/panfrost/lib/pan_props.c`, `pan_props.h`: how feature registers are decoded.
- `src/panfrost/lib/pan_jc.h`: job-chain building rules.
- `src/panfrost/lib/pan_desc.c`, `pan_desc.h`, `pan_fb.c`: framebuffer, render-target, tiler and TLS descriptors.
- `src/panfrost/lib/pan_texture.c`, `pan_layout.c`, `pan_layout.h`, `pan_mod.c`, `pan_afbc.h`, `pan_image.h`: texture
  descriptors and image layouts.
- `src/panfrost/lib/pan_format.c`, `pan_format.h`: format tables.
- `src/panfrost/lib/pan_blend.c`: fixed-function blend equations.
- `src/panfrost/lib/pan_earlyzs.c`: early/late depth-stencil selection.
- `src/panfrost/lib/pan_samples.c`: sample-position buffer.
- `src/panfrost/lib/pan_encoder.h`, `pan_scratch.c`, `pan_tiler.c`: TLS sizing, tiler hierarchy.
- `src/panfrost/lib/kmod/panfrost_kmod.c`: the kernel interface as Mesa uses it, including the counter dump layout.
- `src/panfrost/shared/pan_tiling.c`: the 16x16 U-interleaved tiling order.
- `src/panfrost/genxml/decode_jm.c`: job-chain decoder (field meanings).
- `src/gallium/drivers/panfrost/pan_jm.c`, `pan_cmdstream.c`, `pan_fb_preload.c`, `pan_device.c`, `pan_context.h`: how a Gallium
  driver builds v9 jobs and descriptors.
- `src/panfrost/perf/`: counter definitions.
- `src/panfrost/vulkan/panvk_vX_blend.c`: blend-shader address rules.
- `src/panfrost/compiler/pan_nir.h`, `pan_nir_lower_vs_outputs.c`, `pan_nir_lower_tex.c`: resource tables 61 and 62.

Linux 7.4-rc7, read in a later pass:

- `drivers/gpu/drm/tyr/regs.rs`: the Rust Mali driver's register definitions (written for v10+ CSF GPUs; the GPU-control and MMU
  registers it shares with v9 give field widths that panfrost's header leaves open: L2_FEATURES, TILER_FEATURES, MEM_FEATURES,
  GPU_STATUS, AS_TRANSCFG).
- `Documentation/devicetree/bindings/gpu/arm,mali-bifrost.yaml`, `arch/arm64/boot/dts/renesas/`: Renesas compatibles.

Arm's kernel driver (kbase), JM build of release g29p1 as shipped in the rockchip-linux tree (`drivers/gpu/arm/bifrost/`, read-only
copy under `reference/rockchip-linux`, commit 77168c8d). Its uAPI headers (`include/uapi/gpu/arm/bifrost/`) are not in that sparse
tree. Facts marked "kbase" in this document come from these files:

- `mali_kbase_core_linux.c`: product names, coherency selection from the device tree, native protected-mode operations.
- `mali_kbase_hw.c`, `mali_base_hwconfig_features.h`, `mali_base_hwconfig_issues.h`: per-model feature and erratum sets for tTRx,
  tNAx, tBEx, lBEx, tBAx.
- `hw_access/regmap/mali_kbase_regmap_jm_enums.h`, `mali_kbase_regmap_jm.c`, `mali_kbase_regmap_jm_macros.h`,
  `hw_access/mali_kbase_hw_access_regmap.h`: the versioned register map (v6.0 to v9.14) and register fields.
- `backend/gpu/mali_kbase_pm_driver.c`, `mali_kbase_pm_backend.c`, `mali_kbase_l2_mmu_config.c`, `mali_kbase_cache_policy_backend.c`:
  reset, quirk registers, power state machine, L2/MMU limits, coherency enable, errata TTRX_921 and GPU2017_1336.
- `backend/gpu/mali_kbase_jm_hw.c`, `mali_kbase_jm_rb.c`, `mali_kbase_js_backend.c`, `mali_kbase_js.c`: slot submission, completion,
  JOB_IRQ_JS_STATE, protected-mode transitions, slot selection, erratum 9435.
- `mali_kbase_dummy_job_wa.c`, `.h`: the TTRX_3485 dummy-job workaround and its blob format.
- `mmu/mali_kbase_mmu_hw_direct.c`, `mmu/backend/mali_kbase_mmu_jm.c`, `mmu/mali_kbase_mmu_faults_decoder*.{c,h}`,
  `mmu/backend/mali_kbase_mmu_faults_decoder_luts_jm.c`: lock region, flush commands, MEMATTR, fault source IDs.
- `mali_kbase_gpuprops.c`, `backend/gpu/mali_kbase_gpuprops_backend.c`: feature-register decoding, core groups, L2 configuration.
- `hwcnt/mali_kbase_hwcnt_gpu.{c,h}`, `hwcnt/backend/mali_kbase_hwcnt_backend_jm.c`, `hwcnt/backend/mali_kbase_hwcnt_backend_csf.c`:
  counter block headers and enable-bit mapping.
- `mali_kbase_config_defaults.h`, `mali_kbase_defs.h`, `Kconfig`: scheduler timeouts, reset timeout, erratum 1485982 options.
- `backend/gpu/mali_kbase_model_dummy.c`: software-model register values for each product.
- `platform/meson/mali_kbase_runtime_pm.c`: the only PWR_OVERRIDE1 write (Amlogic, not v9); `device/mali_kbase_device.c`:
  snoop-control SMC properties.
- The older Midgard kbase in the same tree (`drivers/gpu/arm/midgard/`, which already lists tTRx): `mali_kbase_gpuprops.c` (core
  groups from L2_PRESENT, JM THREAD_FEATURES layout), `backend/gpu/mali_kbase_js_affinity.c` (XAFFINITY and tiler-only affinity),
  `backend/gpu/mali_kbase_jm_hw.c` (START_MMU for erratum 10649), `backend/gpu/mali_kbase_pm_driver.c` (JM_CONFIG throttle fields),
  `mali_base_hwconfig_features.h`, `mali_base_hwconfig_issues.h`.

Further mainline files read in the same pass: Linux `drivers/gpu/drm/panfrost/panfrost_gpu.c` (`panfrost_gpu_amlogic_quirk`,
JM_CONFIG throttle and coherency override), Mesa `src/panfrost/compiler/bifrost/valhall/valhall.h` and `bifrost_compile.c`
(immediate resource-table operands).

kbase differs from Linux panfrost in several places (coherency selection, read-modify-write of the configuration registers,
page-table format, reset timeouts); each difference is stated where it applies, together with what panfrost does.

## 3. Hardware overview

A v9 GPU contains:

- **GPU control**: identification, global interrupt, soft and hard reset, cache maintenance, the cycle counter and timestamp,
  performance-counter control, and the power controller for the shader cores, tiler, L2 slices and core stacks.
- **Job manager**: three job slots (JS0..JS2; JS_PRESENT says how many exist). Each slot has a current and a "next" register set, so
  one chain can be queued behind the running one. The job manager reads job descriptors from GPU memory, resolves the dependencies
  between jobs of a chain, and splits compute and vertex work into tasks for the shader cores. Fragment jobs are split into 16x16
  tiles.
- **Shader cores**: one bit per core in SHADER_PRESENT (gaps are possible). Each core runs the Valhall instruction set, 16-wide
  warps, and has a tile buffer for fragment work (16 KiB colour and 8 KiB depth per core on G57 and G68 per Mesa's model table;
  Mesa budgets half of each, 8 KiB and 4 KiB, so that two tiles can be pipelined, see 11.8).
- **Tiler**: bins primitives into a hierarchy of tile sizes. With malloc IDVS the tiler also allocates the memory for the shaded
  vertices from the tiler heap, so no per-draw varying buffers are allocated by software.
- **L2 cache**: one or more slices (MEM_FEATURES), shared by all cores. Coherency with the CPU is either none, ACE-Lite (the GPU
  snoops the CPU) or full ACE.
- **MMU**: up to 16 address spaces (AS_PRESENT; typically 8), each with its own page table. A job runs in the address space named in
  its slot configuration.

Work is submitted as job chains:

- A **fragment chain** (one fragment job per render pass, or one per layer) runs on JS0.
- A **vertex/tiler/compute chain** runs on JS1: compute jobs, malloc-vertex (IDVS) jobs, tiler jobs, fullscreen jobs, cache-flush
  and write-value jobs.
- JS2 is compute-only and unused by the Linux driver. kbase puts a compute-only job on JS2 only when the GPU has exactly two core
  groups and the job asks for the second one, or when user space names the slot explicitly (`kbase_js_get_slot`); with the single
  core group of every v9 part, JS2 stays idle there too.

The tiler output of JS1 is consumed by the fragment chain on JS0; ordering between the two chains is the kernel's business
(dependencies between submissions), not the hardware's.

### Differences from Bifrost (v6/v7)

The register interface, interrupts, power control and MMU are the same as Bifrost. The changes are all in memory:

| Area | Bifrost (v6/v7) | Valhall JM (v9) |
|------|-----------------|-----------------|
| Vertex processing | Separate vertex (compute) job writing varyings to buffers, then a tiler job | One **malloc vertex** job (IDVS): the tiler allocates vertex packets from the heap, runs the position shader, culls, then runs the varying shader only for visible vertices |
| Shader state | Renderer State Descriptor (RSD) with shader, depth/stencil, blend and multisample state | Standalone 32-byte **Shader Program** descriptors; draw state lives in the **Draw** (DCD) record; a separate 32-byte **Depth/stencil** descriptor |
| Resource binding | Separate pointers to attribute, attribute-buffer, uniform, texture and sampler arrays | **Resource tables**: one array of 16-byte Resource entries, each pointing to an array of 32-byte descriptors; shaders address a resource as (table, index) |
| Uniforms | Uniform buffer descriptors and push constants through the RSD | Fast-access uniforms (FAU) pointer and count in the Shader Environment; UBOs are Buffer descriptors |
| Textures | Texture descriptor plus surface pointers, one per level/layer/face | Texture descriptor plus 32-byte **plane descriptors** that carry the layout (generic, ASTC, AFBC, chroma) |
| Blend | Blend descriptors read by fixed function and by the blend shader | Blend descriptors read only by the shader's BLEND instruction; blend shaders are called with a 32-bit PC |
| Thread storage | TLS pointer in full | TLS base stored >> 8 in a packed descriptor with an address mode |
| Fullscreen work | Tiler job with a full-screen quad | **Fullscreen job** type (12) with a fixed vertex array |
| Varyings in the fragment shader | Attribute descriptors pointing at varying buffers | Attribute type "Vertex packet" in hardware-controlled table 61 |
| Coverage | Alpha-to-coverage separate | Alpha-to-coverage counts as "shader modifies coverage" |
| Job header | 64-bit descriptor flag in word 4 | No such flag; the job type field starts at bit 1 |
| Tile size | Up to 32x32 on some parts | Effective tile size at most 16x16 (256 pixels) |

## 4. Bus resources

| Resource | Detail |
|----------|--------|
| MMIO | One region (first `reg` entry), 16 KiB of registers: GPU control at 0x0000, job control at 0x1000, MMU at 0x2000. On G78AE the partition-manager registers sit at 0x1FFC0..0x1FFE8 (5.1), so its window must cover at least 128 KiB (kbase register map v9.14) |
| Interrupts | Three, looked up by name: `job`, `mmu`, `gpu`. All are level interrupts that stay asserted while (RAWSTAT & MASK) is non-zero |
| Clocks | The core clock (first, unnamed); optional `bus`; optional `bus_ace` |
| Resets | Optional array of resets, deasserted before the clocks are enabled |
| Regulators | Per compatible: `mali` for the generic and MediaTek entries (older MediaTek bindings also had `sram`); skipped when an OPP table supplies the voltage |
| Power domains | 0 or 1 for the generic compatible; several named domains on MediaTek (core0..coreN), attached by name with a device link each |
| OPP | Optional operating-point table; an optional nvmem cell `speed-bin` selects supported OPPs |
| DMA mask | The PA width from MMU_FEATURES[15:8] |
| Coherency | `dma-coherent` in the device tree selects ACE if COHERENCY_FEATURES has the ACE bit, else ACE-Lite; otherwise "none" |

## 5. Register reference

All registers are 32 bits wide. 64-bit values are split into _LO at the given offset and _HI at offset + 4. The full map shared with
Midgard and Bifrost is in [MaliMidgard.Registers.md](MaliMidgard.Registers.md); the tables here list everything a v9 driver uses.

### 5.1 GPU control (0x0000)

| Offset | Name | Access | Meaning |
|-------:|------|--------|---------|
| 0x000 | GPU_ID | RO | Section 1 |
| 0x004 | L2_FEATURES | RO | [7:0] log2 of the cache line size in bytes, [15:8] associativity, [23:16] log2 of the cache (slice) size in bytes, [31:24] log2 of the external bus width in bits (tyr `regs.rs`; kbase reads [7:0] and [23:16] the same way). Mesa reads only bits 27:24 of the bus-width field. On G78/G68 [23:16] after reset is the largest size L2_CONFIG may request |
| 0x008 | CORE_FEATURES | - | Not in the v9 map (kbase removes it from arch 9.0 on; it exists on v7.2 and returns on v10). Mesa only reads it from v10 on |
| 0x00C | TILER_FEATURES | RO | [5:0] log2 bin size in bytes (6 bits per tyr `regs.rs`; Mesa reads only [4:0], which is enough for the values seen: kbase's model uses 0x809, bin size 512 bytes), [11:8] maximum hierarchy levels |
| 0x010 | MEM_FEATURES | RO | Bit 0: core groups are coherent through L2; bit 1: coherent super group (tyr, kbase); [11:8] L2 slice count minus 1 |
| 0x014 | MMU_FEATURES | RO | [7:0] VA bits, [15:8] PA bits |
| 0x018 | AS_PRESENT | RO | Bit n: address space n exists |
| 0x01C | JS_PRESENT | RO | Bit n: job slot n exists |
| 0x020 | GPU_IRQ_RAWSTAT | RO | Raw interrupt bits (section 14) |
| 0x024 | GPU_IRQ_CLEAR | WO | Write 1 to clear |
| 0x028 | GPU_IRQ_MASK | RW | Enable mask |
| 0x02C | GPU_IRQ_STATUS | RO | RAWSTAT & MASK |
| 0x030 | GPU_COMMAND | WO | Command (table below) |
| 0x034 | GPU_STATUS | RO | Bit 0 GPU active, bit 1 power manager active, bit 4 page fault active (bits 0, 1, 4 from tyr `regs.rs`, written for CSF parts); bit 2 performance counters active; bit 6 cycle counter active; bit 7 protected mode active; bit 8 GPU_DBG_ENABLED, the state of the debug-enable (DBGEN) input (bits 2, 6, 7, 8 from kbase, which uses them on v9) |
| 0x038 | LATEST_FLUSH_ID | RO | Counter that increases with each cache flush; used for flush reduction |
| 0x03C | GPU_FAULT_STATUS | RO | [7:0] exception type, [9:8] access type, [31:16] source ID (decoded as in 5.5). tyr also defines bit 10 address valid, bit 11 JASID valid and [15:12] JASID for CSF parts; no JM source uses those bits |
| 0x040 | GPU_FAULT_ADDRESS_LO/HI | RO | Faulting address (0x040, 0x044); kbase reports it as a physical address |
| 0x048 | L2_CONFIG | RW | G78, G68, G78AE only (kbase register map v9.2 and later, feature L2_CONFIG): [23:16] requested log2 L2 size (kbase accepts 10, 1 KiB, up to the L2_FEATURES[23:16] reset value), [31:24] hash function index (kbase's module parameter accepts only 0x8..0xF; its `l2-hash` device-tree property is taken as given). Takes effect only while the L2 is powered off. Panfrost never writes it |
| 0x04C | AFBC_FEATURES | RO | Zero means AFBC is supported (Mesa's reading) |
| 0x050 | PWR_KEY | WO | Write 0x2968A819 to unlock PWR_OVERRIDE0/1 |
| 0x054 | PWR_OVERRIDE0 | RW | Overrides for the GPU's internal power manager (kbase and panfrost name it only that way). No driver writes it; kbase only prints it in its hang dump. Field layout not public (section 19) |
| 0x058 | PWR_OVERRIDE1 | RW | As above. The only writes in any source are for Amlogic SoCs with Mali-T820, G31 or G52 (not v9): Linux panfrost (`panfrost_gpu_amlogic_quirk`) and kbase's Meson platform file (`platform/meson/mali_kbase_runtime_pm.c`) write PWR_KEY then PWR_OVERRIDE1 = 0x00200FFF after every reset, a vendor value whose bits neither explains. No v9 integration in the sources needs it |
| 0x060 | PRFCNT_BASE_LO/HI | RW | Counter dump address (0x060, 0x064) |
| 0x068 | PRFCNT_CONFIG | RW | [3:0] mode (0 off, 1 manual, 2 tile), [7:4] address space, [9:8] counter set select |
| 0x06C | PRFCNT_JM_EN | RW | Per-counter enable bits for the job-manager block |
| 0x070 | PRFCNT_SHADER_EN | RW | For the shader-core blocks |
| 0x074 | PRFCNT_TILER_EN | RW | For the tiler block |
| 0x07C | PRFCNT_MMU_L2_EN | RW | For the memory-system blocks |
| 0x090 | CYCLE_COUNT_LO/HI | RO | GPU cycle counter (0x090, 0x094), running while enabled by command 5 |
| 0x098 | TIMESTAMP_LO/HI | RO | System timestamp (0x098, 0x09C) |
| 0x0A0 | THREAD_MAX_THREADS | RO | Maximum threads per core (0 means use the default, 512 on v9 in Mesa) |
| 0x0A4 | THREAD_MAX_WORKGROUP_SIZE | RO | |
| 0x0A8 | THREAD_MAX_BARRIER_SIZE | RO | |
| 0x0AC | THREAD_FEATURES | RO | JM layout per kbase: [15:0] registers per core, [23:16] maximum task queue entries, [29:24] maximum thread-group split, [31:30] implementation technology (0 unspecified, 1 silicon, 2 FPGA, 3 software model). Mesa reads [15:0] (0 means max_threads x 32) and takes "maximum tasks per core" from [31:24]; see the note below |
| 0x0B0 + 4n | TEXTURE_FEATURES_n (n 0..3) | RO | Bit per compressed texture format (index = format number; see [MaliValhallJm.Formats.md](MaliValhallJm.Formats.md)) |
| 0x0C0 + 4n | JS_FEATURES_n (n 0..15) | RO | Job types each slot accepts: bit 1 null, 2 write value, 3 cache flush, 4 compute, 5 vertex, 6 geometry, 7 tiler, 8 fused, 9 fragment (kbase) |
| 0x100 | SHADER_PRESENT_LO/HI | RO | Present shader cores |
| 0x110 | TILER_PRESENT_LO/HI | RO | Present tilers |
| 0x120 | L2_PRESENT_LO/HI | RO | Present L2 slices |
| 0x140 | SHADER_READY_LO/HI | RO | Powered and ready |
| 0x150 | TILER_READY_LO/HI | RO | |
| 0x160 | L2_READY_LO/HI | RO | |
| 0x180 | SHADER_PWRON_LO/HI | WO | Write 1 bits to power on |
| 0x190 | TILER_PWRON_LO/HI | WO | |
| 0x1A0 | L2_PWRON_LO/HI | WO | |
| 0x1C0 | SHADER_PWROFF_LO/HI | WO | Write 1 bits to power off |
| 0x1D0 | TILER_PWROFF_LO/HI | WO | |
| 0x1E0 | L2_PWROFF_LO/HI | WO | |
| 0x200 | SHADER_PWRTRANS_LO/HI | RO | Transition in progress |
| 0x210 | TILER_PWRTRANS_LO/HI | RO | |
| 0x220 | L2_PWRTRANS_LO/HI | RO | |
| 0x240 | SHADER_PWRACTIVE_LO/HI | RO | Currently doing work |
| 0x250 | TILER_PWRACTIVE_LO/HI | RO | |
| 0x260 | L2_PWRACTIVE_LO/HI | RO | |
| 0x280 | REVIDR | RO | Implementation revision (kbase map from v6.2; no driver interprets it) |
| 0x300 | COHERENCY_FEATURES | RO | Bit 0 ACE-Lite supported, bit 1 ACE supported |
| 0x304 | COHERENCY_ENABLE | RW | 0 ACE-Lite, 1 ACE, 31 none. It selects only the protocol for coherency messages on the interconnect, not whether the MMU treats memory as coherent (tyr). kbase writes it after every reset (7.2); Linux panfrost never writes it |
| 0x310 | THREAD_TLS_ALLOC | - | Not in the v9 map (kbase removes it from arch 9.0 on, and reads it only on tGOx). Linux panfrost still reads it and Mesa uses max_threads when it reads 0 |
| 0x400 | GPU_USER_IN | RO | Integration inputs (kbase register list; no driver uses them) |
| 0x500 | GPU_USER_OUT | RW | Integration outputs (as above) |
| 0xE00 | STACK_PRESENT_LO/HI | RO | Core stacks |
| 0xE10 | STACK_READY_LO/HI | RO | |
| 0xE20 | STACK_PWRON_LO/HI | WO | |
| 0xE30 | STACK_PWROFF_LO/HI | WO | |
| 0xE40 | STACK_PWRTRANS_LO/HI | RO | |
| 0xF00 | JM_CONFIG | RW | Job-manager configuration (below) |
| 0xF04 | SHADER_CONFIG | RW | Shader-core configuration (below) |
| 0xF08 | TILER_CONFIG | RW | Bit 0 clock-gate override |
| 0xF0C | L2_MMU_CONFIG | RW | L2 and MMU configuration (below) |

GPU_COMMAND values:

| Value | Command | Completion |
|------:|---------|------------|
| 1 | SOFT_RESET | RESET_COMPLETED interrupt bit |
| 2 | HARD_RESET | RESET_COMPLETED |
| 3 | PERFCNT_CLEAR | |
| 4 | PERFCNT_SAMPLE | PERFCNT_SAMPLE_COMPLETED |
| 5 | CYCLE_COUNT_START | |
| 6 | CYCLE_COUNT_STOP | |
| 7 | CLEAN_CACHES | CLEAN_CACHES_COMPLETED |
| 8 | CLEAN_INV_CACHES | CLEAN_CACHES_COMPLETED |
| 9 | SET_PROTECTED_MODE | Enter protected mode (15.7); GPU_STATUS bit 7 then reads 1. Leaving protected mode takes a reset (kbase) |

kbase merges two pending cache commands by taking the larger command number, so a clean-and-invalidate (8) absorbs a clean (7).

SHADER_CONFIG bits used on v9: 3 ALT_COUNTERS, 4 OVERRIDE_FWD_PIXEL_KILL, 6 SDC_DISABLE_OQ_DISCARD, 16 LS_ALLOW_ATTR_TYPES (the same
bit is also named LS_PAUSEBUFFER_DISABLE), 17 TLS_HASH_ENABLE, 18 LS_ATTR_CHECK_DISABLE, 25 ENABLE_TEXGRD_FLAGS, 29 VAR_ALGORITHM
(set by the TTRX_2968/TTRX_3162 workaround). kbase reads SHADER_CONFIG and ORs the quirk bits into the reset value; Linux panfrost
writes the quirk bits alone.

JM_CONFIG bits: 0 TIMESTAMP_OVERRIDE, 1 CLOCK_GATE_OVERRIDE, 2 JOB_THROTTLE_ENABLE, [8:3] throttle limit (maximum 0x3F), and
[21:16] IDVS_GROUP_SIZE (maximum 0x3F; the driver writes 0xF). kbase additionally defines bit 8 MANUAL_POWER_CONTROL, set when the
driver rather than the power-domain controller powers the core stacks (7.4); it overlaps the top bit of the throttle limit. The
throttle fields are programmed only on Midgard: Linux panfrost writes the maximum limit (0x3F << 3) on T860/T880 r2p0 and later, and
the Midgard kbase in rockchip-linux (`drivers/gpu/arm/midgard/backend/gpu/mali_kbase_pm_driver.c`) builds bits 0, 1, 2 and [8:3] from
a `jm_config` device-tree array on the same parts. The "force coherency features" field starts at bit 2 and holds a
COHERENCY_FEATURES override. Both drivers write it only for Mali-G71 (tMIx) when its COHERENCY_FEATURES reads ACE only, and they
disagree on the value: Linux panfrost writes the feature bitmask BIT(ACE-Lite) | BIT(ACE) = 3, setting bits 2 and 3; kbase
(`kbase_set_gpu_quirks`) ORs the two protocol numbers, 0 | 1 = 1, and sets bit 2 alone. So bits 2..8 carry different meanings on
different products, and neither driver writes any of them on v9 (unless kbase is told to power the core stacks itself, bit 8).
A v9 driver leaves bits 2..8 as read after reset. kbase reads JM_CONFIG once at probe and ORs in its bits; it also takes the IDVS
group size from the device-tree property `idvs-group-size` (default 0xF; a value above 0x3F is reported and replaced by the
default).

L2_MMU_CONFIG bits: 23 ALLOW_SNOOP_DISPARITY (kbase sets it whenever the selected coherency is ACE). The bus-transaction limits
depend on the product (kbase `mali_kbase_l2_mmu_config.c`):

| Products | Read limit field | Write limit field | Encoding |
|----------|------------------|-------------------|----------|
| G77 (tTRx), G57 (tNAx) | [12:7], 6 bits | [17:13], 5 bits | kbase writes 0 into both fields; the meaning of non-zero values is not given by any source; that 0 means "no limit" follows the older encodings by analogy (unverified) |
| G78 (tBEx), G68 (lBEx), G78AE (tBAx) | [10:5], 6 bits | [16:12], 5 bits | As above |
| Bifrost tGOx, tNOx | [14:12], 3 bits | [17:15], 3 bits | 0 = 32 IDs, 1 = 28, 2 = 24, 3 = 20, 4 = 16, 5 = 12, 6 = 8, 7 = 4 |
| Older parts | [25:24] | [27:26] | 0 no limit (32 IDs), 1 one eighth (4), 2 a quarter (8), 3 a half (16) |

kbase reads the register, clears the two limit fields of the product and writes 0 into them (its default, named "unrestricted"
for the products whose encoding it documents) unless the device tree supplies a complete `quirks-mmu` value. kbase writes the four
configuration registers after every reset in the order SHADER_CONFIG, TILER_CONFIG, L2_MMU_CONFIG, JM_CONFIG, followed by
COHERENCY_ENABLE (`kbase_pm_init_hw`). Linux panfrost's 2-bit definitions at [25:24]/[27:26] therefore do not apply to v9, and its
3-bit masks are those of tGOx/tNOx. No v9 erratum writes this register.

kbase also lets the device tree replace each of the four configuration values outright (`quirks-gpu` for JM_CONFIG, `quirks-sc`,
`quirks-tiler`, `quirks-mmu`; the underscore spellings are accepted too). The register map for v9.0 has no JOB_IRQ_THROTTLE
(5.2), CORE_FEATURES or THREAD_TLS_ALLOC; v9.2 adds L2_CONFIG; v9.14 (G78AE) adds the partition-manager window: PTM_ID at
0x1FFC0, PTM_AW_IRQ_RAWSTAT 0x1FFC4, _CLEAR 0x1FFC8, _MASK 0x1FFCC, _STATUS 0x1FFD0, _INJECTION 0x1FFD4, PTM_OUTGOING_MESSAGE_STATUS
0x1FFE0, PTM_INCOMING_MESSAGE0/1 0x1FFD8/0x1FFDC and PTM_OUTGOING_MESSAGE0/1 0x1FFE4/0x1FFE8. kbase names the access-window
interrupt bits (`mali_kbase_regmap_jm_macros.h`): 0 message, 1 invalid access, 2 GPU, 3 job, 4 MMU, 5 event. It uses the window
only through Arm's separate arbiter module, whose interface header and message format are not in the public tree; a driver that
owns the whole GPU (no partitioning) does not touch these registers.

**THREAD_FEATURES disagreement.** kbase decodes the JM layout as [23:16] task queue and [29:24] thread-group split, and its software
model builds the v9 values that way (registers 0x6000, task queue 4, split 0). Mesa's kernel interface takes bits 31:24 as the
maximum tasks per core, which on JM covers the split field and the implementation-technology bits (on silicon, technology 1 makes
those bits read 0x40 or more). Mesa's reading is exactly the layout kbase uses for CSF parts (v10 and later: [21:0] registers,
[23:22] implementation technology, [31:24] task queue; `mali_kbase_gpuprops.c`), applied to every architecture; kbase switches to
the JM layout above for JM builds, and the older Midgard kbase in the same tree decodes it the same JM way. kbase also depends on
[31:30] on JM parts: it reads the implementation technology there and, when it is 3 (software model), skips the GPU_ID erratum
lookup (`mali_kbase_hw.c`). A new v9 driver should use the JM layout. Section 19 lists the check on hardware.

### 5.2 Job control (0x1000)

| Offset | Name | Access | Meaning |
|-------:|------|--------|---------|
| 0x1000 | JOB_IRQ_RAWSTAT | RO | Bit n: slot n finished a chain; bit 16 + n: slot n failed |
| 0x1004 | JOB_IRQ_CLEAR | WO | Write 1 to clear; writing also latches JOB_IRQ_JS_STATE |
| 0x1008 | JOB_IRQ_MASK | RW | |
| 0x100C | JOB_IRQ_STATUS | RO | RAWSTAT & MASK |
| 0x1010 | JOB_IRQ_JS_STATE | RO | Bit n: slot n has a chain in its current registers that is still running; bit 16 + n: slot n still has a chain waiting in its NEXT registers. Sampled when CLEAR is written. kbase computes the number of chains a slot finished as (chains it had submitted) - bit n - bit (16 + n) |
| 0x1014 | JOB_IRQ_THROTTLE | - | Interrupt throttling on older parts; not in the v9 register map (kbase removes it from arch 9.0 on) |
| 0x1020 | EVENT_IRQ_RAWSTAT | RW | Event interrupt block, the counterpart of the per-slot JS_EVENT registers (kbase register list v6.0 and later, still present in v9; no JM driver reads or enables it) |
| 0x1024 | EVENT_IRQ_CLEAR | WO | As above |
| 0x1028 | EVENT_IRQ_MASK | RW | As above; leave 0 |
| 0x102C | EVENT_IRQ_STATUS | RO | As above |

Slot n registers are at 0x1800 + 0x80 x n:

| Offset | Name | Access | Meaning |
|-------:|------|--------|---------|
| +0x00 | JS_HEAD_LO/HI | RO | Address of the job being executed |
| +0x08 | JS_TAIL_LO/HI | RO | Address to resume from after a soft stop |
| +0x10 | JS_AFFINITY_LO/HI | RO | Cores the current chain may use |
| +0x18 | JS_CONFIG | RO | Configuration of the current chain |
| +0x1C | JS_XAFFINITY | RO | Extended affinity of the current chain (bits below) |
| +0x20 | JS_COMMAND | WO | Command for the current chain |
| +0x24 | JS_STATUS | RO | Exception code of the current or last chain (section 5.4) |
| +0x30 | JS_FLUSH_ID | RO | Flush ID the current chain was submitted with (kbase register list) |
| +0x34 | JS_EVENT_0 | RW | Event registers of the slot (kbase register list; no JM driver uses them) |
| +0x38 | JS_EVENT_1 | RW | As above |
| +0x3C | JS_EVENT_MASK | RW | As above |
| +0x40 | JS_HEAD_NEXT_LO/HI | RW | First job of the next chain |
| +0x48 | JS_TAIL_NEXT_LO/HI | RW | (kbase register list; not written by any driver) |
| +0x50 | JS_AFFINITY_NEXT_LO/HI | RW | Shader-core mask for the next chain |
| +0x58 | JS_CONFIG_NEXT | RW | Configuration of the next chain |
| +0x5C | JS_XAFFINITY_NEXT | RW | Extended affinity of the next chain (not written by Linux or kbase) |
| +0x60 | JS_COMMAND_NEXT | RW | Write START to queue; reads non-zero while a chain is queued |
| +0x70 | JS_FLUSH_ID_NEXT | RW | LATEST_FLUSH_ID sampled when the chain was built |
| +0x7C | JS_EVENT_MASK_NEXT | RW | (kbase register list; not used) |

JS_XAFFINITY bits (kbase `mali_kbase_regmap_jm_macros.h`): bit 0 XAFFINITY_ENABLE, bit 8 TILER_ENABLE, bit 16 CACHE_ENABLE. Neither
Linux nor kbase writes JS_XAFFINITY_NEXT, so chains run with the reset value. What the reset value does is stated by the Midgard kbase
in rockchip-linux (`drivers/gpu/arm/midgard/backend/gpu/mali_kbase_js_affinity.c`), which lists the XAFFINITY feature for tTRx too:
on hardware with XAFFINITY the tiler is enabled by default, so a chain that needs only the tiler may run with a shader-core affinity
of 0; on hardware without it the driver had to add shader core 0 to the affinity of any chain that uses the tiler. The current
kbase does the same: affinity 0 for a chain that only uses the tiler (no fragment or compute work), otherwise the powered, available
cores of SHADER_PRESENT. A driver therefore never needs to write JS_XAFFINITY_NEXT; what bits 0 and 16 change when written is not
described by any source and no driver depends on it.

JS_CONFIG / JS_CONFIG_NEXT:

| Bits | Field | Meaning |
|------|-------|---------|
| 3:0 | ADDRESS_SPACE | MMU address space the chain runs in |
| 9:8 | START_FLUSH | 0 none, 1 clean, 2 FLUSH_INV_SHADER_OTHER (feature present on all v9 parts; see 15.4), 3 clean and invalidate the caches before starting |
| 10 | START_MMU | Leave 0. The current kbase and Linux never set it. The Midgard kbase in rockchip-linux (`drivers/gpu/arm/midgard/backend/gpu/mali_kbase_jm_hw.c`) set it only on parts with erratum BASE_HW_ISSUE_10649, which its issue tables give to T60x, T62x and T72x revisions alone, so it is a workaround bit for early Midgard and not used on v9 |
| 11 | JOB_CHAIN_FLAG | Tag that distinguishes this chain from the previous one in the same slot; used by HARD_STOP_0/1 |
| 13:12 | END_FLUSH | 0 none, 1 clean, 3 clean and invalidate after the chain |
| 14 | ENABLE_FLUSH_REDUCTION | Skip the start flush if no flush happened since JS_FLUSH_ID_NEXT was sampled |
| 15 | DISABLE_DESCRIPTOR_WR_BK | The GPU does not write the job headers back (status, fault pointer). kbase sets it for every protected-mode chain and for the TTRX_3485 dummy job, whose descriptors must stay unchanged |
| 23:16 | THREAD_PRI | Thread priority (Linux and kbase write 8) |

kbase's flush choices: START_FLUSH = 3 normally; when user space asks to skip the start flush, START_FLUSH = 0 unless the previous
chain on the slot came from another context, in which case 2 (FLUSH_INV_SHADER_OTHER) on v9. END_FLUSH = 1 (clean only) on parts
with CLEAN_ONLY_SAFE, which includes every v9 part, or 0 when user space asks to skip it; Linux panfrost always uses 3 for both.

JS_COMMAND values: 0 NOP, 1 START, 2 SOFT_STOP, 3 HARD_STOP, 4 SOFT_STOP_0, 5 HARD_STOP_0, 6 SOFT_STOP_1, 7 HARD_STOP_1. The "_0"
and "_1" variants act only if the running chain's JOB_CHAIN_FLAG is 0 or 1; they let a driver stop exactly the chain it means
without racing against the next one starting (feature JOBCHAIN_DISAMBIGUATION).

### 5.3 MMU (0x2000)

| Offset | Name | Access | Meaning |
|-------:|------|--------|---------|
| 0x2000 | MMU_IRQ_RAWSTAT | RO | Bit n: page fault in AS n; bit 16 + n: bus fault in AS n |
| 0x2004 | MMU_IRQ_CLEAR | WO | |
| 0x2008 | MMU_IRQ_MASK | RW | |
| 0x200C | MMU_IRQ_STATUS | RO | |

Address space n is at 0x2400 + 0x40 x n:

| Offset | Name | Access | Meaning |
|-------:|------|--------|---------|
| +0x00 | AS_TRANSTAB_LO/HI | RW | Page-table root (format depends on TRANSCFG, section 9) |
| +0x08 | AS_MEMATTR_LO/HI | RW | Eight attribute bytes, selected by the PTE attribute index |
| +0x10 | AS_LOCKADDR_LO/HI | RW | Region for LOCK and the flush commands |
| +0x18 | AS_COMMAND | WO | 0 NOP, 1 UPDATE, 2 LOCK, 3 UNLOCK, 4 FLUSH_PT, 5 FLUSH_MEM |
| +0x1C | AS_FAULTSTATUS | RO | [7:0] exception type, [9:8] access type, bit 10 decoder (set) or slave (clear) fault, [31:16] source ID |
| +0x20 | AS_FAULTADDRESS_LO/HI | RO | |
| +0x28 | AS_STATUS | RO | Bit 0 AS_ACTIVE: a command is still running |
| +0x30 | AS_TRANSCFG_LO/HI | RW | Translation configuration (below) |
| +0x38 | AS_FAULTEXTRA_LO/HI | RO | Extra fault information (not used) |

Access type in FAULTSTATUS[9:8]: 0 atomic, 1 execute, 2 read, 3 write.

AS_TRANSCFG (64-bit):

| Bits | Field | Values |
|------|-------|--------|
| 3:0 | ADRMODE | 0 legacy (Mali LPAE, TRANSTAB carries the mode), 1 unmapped, 2 identity, 6 AArch64 4 KiB granule, 8 AArch64 64 KiB granule |
| 10:6 | INA_BITS | Input address restriction, written as 55 - VA bits for AArch64; the effective input size is min(hardware VA bits, 55 - INA_BITS). Width 5 bits per tyr `regs.rs` |
| 18:14 | OUTA_BITS | Output address restriction, 5 bits (tyr); Linux, kbase and tyr leave it 0 |
| 22 | SL_CONCAT | Start-level concatenation |
| 25:24 | PTW_MEMATTR | 1 non-cacheable, 2 write-back for page-table walks |
| 29:28 | PTW_SH | 0 non-shareable, 2 outer, 3 inner shareable |
| 30 | PTW_RA | Read-allocate page-table walks |
| 33 | DISABLE_HIER_AP | |
| 34 | DISABLE_AF_FAULT | |
| 35 | WXN | Writable implies execute-never |
| 36 | XREADABLE | Readable pages may be executed (tyr's description; panfrost only names the bit). No driver sets it |
| 63:60 | PTW_PBHA | Page-based hardware attributes for table walks (tyr; CSF parts, not used on v9) |

AS_LOCKADDR (kbase `mali_kbase_mmu_hw_direct.c`, `mali_kbase_hw_access_regmap.h`): [5:0] region size as log2(bytes) - 1, from 14
(32 KiB, the smallest region: one 64-byte MMU cache line holds eight 8-byte entries) up to 47 (256 TiB); [11:6] reserved on JM (CSF
parts use [9:6] as FLUSH_SKIP_LEVELS); [63:12] base address, aligned to the region size.

AS_MEMATTR byte encoding (one byte per attribute index, index i at bits 8i+7:8i):

| Bits | Field | Values |
|------|-------|--------|
| 1:0 | Explicit allocation policy | Bit 0 write-allocate, bit 1 read-allocate (used when bits 3:2 = 3) |
| 3:2 | Allocation mode | 2 implementation-defined, 3 explicit |
| 5:4 | Shareability | 0 GPU inner (Midgard inner), 1 CPU inner, 2 CPU inner with shader coherency |
| 7:6 | Memory type | 0 shared, 1 non-cacheable, 2 write-back, 3 fault |

### 5.4 Exception codes

These appear in JS_STATUS, in the job header's exception status, in GPU_FAULT_STATUS and AS_FAULTSTATUS.

| Code | Name | Code | Name |
|-----:|------|-----:|------|
| 0x00 | OK | 0x58 | DATA_INVALID_FAULT |
| 0x01 | DONE | 0x59 | TILE_RANGE_FAULT |
| 0x02 | INTERRUPTED | 0x5A | ADDR_RANGE_FAULT |
| 0x03 | STOPPED (soft stop; resume from JS_TAIL) | 0x5B | IMPRECISE_FAULT |
| 0x04 | TERMINATED (hard stop) | 0x60 | OUT_OF_MEMORY |
| 0x05 | KABOOM | 0x61 | OUT_OF_MEMORY_AFBC |
| 0x06 | EUREKA | 0x7F | UNKNOWN |
| 0x08 | ACTIVE | 0x80 | DELAYED_BUS_FAULT |
| 0x40 | JOB_CONFIG_FAULT | 0x88 | GPU_SHAREABILITY_FAULT |
| 0x41 | JOB_POWER_FAULT | 0x89 | SYSTEM_SHAREABILITY_FAULT |
| 0x42 | JOB_READ_FAULT | 0x8A | GPU_CACHEABILITY_FAULT |
| 0x43 | JOB_WRITE_FAULT | 0xC0..0xC4 | TRANSLATION_FAULT at level 0..4 |
| 0x44 | JOB_AFFINITY_FAULT | 0xC7 | TRANSLATION_FAULT_IDENTITY |
| 0x48 | JOB_BUS_FAULT | 0xC8..0xCB | PERMISSION_FAULT level 0..3 |
| 0x50 | INSTR_INVALID_PC | 0xD0..0xD3 | TRANSTAB_BUS_FAULT level 0..3 |
| 0x51 | INSTR_INVALID_ENC | 0xD8..0xDB | ACCESS_FLAG level 0..3 |
| 0x52 | INSTR_TYPE_MISMATCH | 0xE0..0xE3 | ADDRESS_SIZE_FAULT_IN level 0..3 |
| 0x53 | INSTR_OPERAND_FAULT | 0xE4..0xE7 | ADDRESS_SIZE_FAULT_OUT level 0..3 |
| 0x54 | INSTR_TLS_FAULT | 0xE8..0xEB | MEMORY_ATTRIBUTE_FAULT level 0..3 |
| 0x55 | INSTR_BARRIER_FAULT | 0xEC..0xEF | MEMORY_ATTRIBUTE_NONCACHE level 0..3 |
| 0x56 | INSTR_ALIGN_FAULT | | |

Codes up to 0x3F are not faults. A code above 0x3F in JS_STATUS means the chain failed.

### 5.5 Fault source IDs

The source ID in AS_FAULTSTATUS[31:16] and GPU_FAULT_STATUS[31:16] names the unit that made the faulting access. For arch_major
below 14 (all v9 parts; kbase compares the product model with model 14.0) it is laid out as follows (kbase `mmu/mali_kbase_mmu_faults_decoder.h` and the generated tables for
arch_major 9 in `mali_kbase_mmu_faults_decoder_luts.c` and `backend/mali_kbase_mmu_faults_decoder_luts_jm.c`):

| Source-ID bits | Field |
|----------------|-------|
| 15:9 | Core ID (table below) |
| 8 | uTLB ID: for a shader core, 1 means the access came from the load/store cache; for the tiler, 1 means the polygon-list writer and 0 any other tiler unit |
| 7:4 | Internal requester inside the core (tables below) |

| Core ID | Unit |
|--------:|------|
| 0..31 | Shader core n |
| 41 | L2 slice 3 |
| 43 | L2 slice 2 |
| 45 | L2 slice 1 |
| 46 | Performance-monitor block (PMB) |
| 47 | L2 slice 0 |
| 51 | Tiler |
| 55 | MMU |
| 62 | Job manager |

Shader-core requesters with uTLB 0, by the short names kbase prints: reads 0 "ic", 1 "adc", 4 "scm", 5 "vl", 6 "plr", 7 "fsdc", 8
"lsc", 9 "cse", 10 "tb", 11 "tmdi", 12 "tmu0", 13 "tmu1", 14 "tma0", 15 "tma1"; writes 0 "pcb", 8 "lsc", 10 "tb". Job-manager
requesters: 0 "js" (job slots), 1 "pcm". kbase uses these only to print the fault, and the source does not spell the abbreviations
out (by analogy with other Mali documents "lsc" is the load/store cache, "tb" the tile buffer and "ic" the instruction cache; the
rest are left as names).

## 6. Access patterns

- All registers are reached directly through the MMIO window with 32-bit accesses. No indexing, mailbox or forcewake is needed, but
  the GPU must be powered (runtime-PM resumed, clocks on, reset deasserted) before any access.
- 64-bit counters (CYCLE_COUNT, TIMESTAMP) are read HI, LO, HI and retried if the two HI reads differ.
- Polling is by reading the register in a loop with a short delay; the timeouts used by Linux are listed with each sequence. Every
  timeout is an error that ends in a GPU reset.
- MMU commands must not be issued while AS_STATUS bit 0 is set; wait for it first (10 us steps, 100 ms timeout in Linux). LOCK
  takes the region from AS_LOCKADDR, which must be written first.
- The job IRQ status must be cleared before reading JOB_IRQ_JS_STATE, because the clear latches the state.
- The JS_*_NEXT registers of a slot may be written only when JS_COMMAND_NEXT reads 0 (nothing queued).
- Power control: write PWRON/PWROFF masks, then poll READY (for power on) or PWRTRANS (for power off). Only the LO words are written
  on parts with fewer than 32 cores.
- The three interrupt lines are handled by three independent handlers. The job and MMU handlers mask their own source in the top
  half and re-enable it when the threaded part finishes; the GPU handler runs entirely in the top half (section 14).
- All three lines may be shared (Linux requests them as shared), so a handler first checks its STATUS register and returns "not
  mine" when it reads 0, and ignores the line while the device is runtime-suspended.

## 7. Initialization

### 7.1 Probe order

1. Attach power domains (by name when there is more than one) and link them to the device.
2. Deassert the resets, enable the core clock, then the optional bus clocks.
3. Set up frequency scaling and OPPs; if there is no OPP table, enable the regulators directly.
4. Map MMIO.
5. GPU init (7.2), MMU init (enable the `mmu` interrupt; section 9), job-manager init (enable the `job` interrupt; section 10),
   performance-counter init.
6. Enable runtime PM with a 50 ms autosuspend delay.

### 7.2 GPU init

1. **Soft reset** (7.3).
2. Read the identification registers: GPU_ID, L2/TILER/MEM/MMU/THREAD/AFBC/COHERENCY features, TEXTURE_FEATURES_0..3,
   JS_FEATURES_0..15, THREAD_MAX_THREADS, THREAD_MAX_WORKGROUP_SIZE, THREAD_MAX_BARRIER_SIZE, SHADER/TILER/L2/STACK PRESENT,
   AS_PRESENT, JS_PRESENT. (Linux panfrost also reads CORE_FEATURES and THREAD_TLS_ALLOC, which are not in the v9 map; see 5.1.)
3. Look up the model and revision; build the feature and erratum sets (section 16).
4. Set the DMA mask from MMU_FEATURES[15:8].
5. Select the coherency mode and program it. The two drivers choose differently:
   - Linux panfrost: `dma-coherent` selects ACE if COHERENCY_FEATURES has the ACE bit, else ACE-Lite; otherwise none. It only records
     the choice (reported as SELECTED_COHERENCY, and used to decide whether counter dumps need a cache clean) and never writes
     COHERENCY_ENABLE.
   - kbase (`kbase_device_coherency_init`, `kbase_cache_set_coherency_mode`): default none; `dma-coherent` means ACE-Lite; a
     `system-coherency` property (0 ACE-Lite, 1 ACE, 31 none) overrides it, must be 0 when `dma-coherent` is present, and must name a
     protocol in COHERENCY_FEATURES (ACE-Lite is treated as supported whenever ACE is). kbase writes the chosen value to
     COHERENCY_ENABLE after every reset, right after the configuration registers (7.4 step 1), and switches to ACE-Lite before
     entering protected mode (15.7).
   A driver should follow kbase and write COHERENCY_ENABLE after each reset, since its reset value is not documented (section 19).
   On full-ACE systems kbase also asks the platform to turn the interconnect's snoops on and off around GPU power (an SMC whose
   function IDs come from the device-tree properties `snoop-enable-smc` and `snoop-disable-smc`; snoops are disabled before every
   reset); this is SoC integration, not a GPU register.
6. Request the `gpu` interrupt.
7. **Power on** (7.4).

Values Mesa derives from the registers:

| Value | Derivation |
|-------|------------|
| L2 slices | MEM_FEATURES[11:8] + 1 |
| External bus width (bits) | 1 << L2_FEATURES[27:24] |
| Tiler bin size | 1 << TILER_FEATURES[4:0] |
| Tiler maximum levels | TILER_FEATURES[11:8] |
| AFBC supported | AFBC_FEATURES == 0 |
| Compressed formats | TEXTURE_FEATURES_0 bitmask |
| Core count | popcount(SHADER_PRESENT) |
| Core ID range | index of the highest set bit of SHADER_PRESENT, plus 1 |
| Threads per core | THREAD_MAX_THREADS, or 512 if zero |
| Maximum threads per workgroup | THREAD_MAX_WORKGROUP_SIZE, or threads per core if zero |
| Maximum tasks per core | max(THREAD_FEATURES[31:24], 1) |
| Registers per core | THREAD_FEATURES[15:0], or threads x 32 if zero |
| TLS instances per core | THREAD_TLS_ALLOC, or threads per core if zero. On v9 the register is not in the map (kbase uses the thread count), so use threads per core |
| Maximum thread-group split | THREAD_FEATURES[29:24] (kbase JM layout; 0 on v9 in kbase's model) |

### 7.3 Soft reset

1. Write GPU_IRQ_MASK = 0 and clear RESET_COMPLETED (bit 8) in GPU_IRQ_CLEAR.
2. Write GPU_COMMAND = 1 (SOFT_RESET).
3. Poll GPU_IRQ_RAWSTAT bit 8, 10 us steps, 10 ms timeout.
4. On timeout, write GPU_COMMAND = 2 (HARD_RESET) and poll again (100 us steps, 10 ms). A second timeout fails the probe.
5. Clear all GPU interrupt bits, then set GPU_IRQ_MASK = FAULT | MULTIPLE_FAULT | PERFCNT_SAMPLE_COMPLETED | CLEAN_CACHES_COMPLETED
   (0x00030081). RESET_COMPLETED and the power interrupts stay masked because they are polled.

kbase does the same with interrupts instead of polling: it unmasks only RESET_COMPLETED, writes SOFT_RESET and waits up to 500 ms
(RESET_TIMEOUT); if the interrupt never arrives but GPU_IRQ_RAWSTAT bit 8 is set it reports a broken interrupt line and fails; if
neither, it writes HARD_RESET and waits another 500 ms. Its normal interrupt mask afterwards is FAULT | MULTIPLE_FAULT |
RESET_COMPLETED | POWER_CHANGED_ALL | PRFCNT_SAMPLE_COMPLETED (plus POWER_CHANGED_SINGLE in debug builds), with
CLEAN_CACHES_COMPLETED enabled while a clean is pending. Leaving protected mode always goes through this reset.

### 7.4 Power on

1. Apply the configuration quirks (section 16). On G57 and G68 this means: write SHADER_CONFIG = 0x20000000 (VAR_ALGORITHM only;
   the register is written, not read-modified, and only when some bit is needed), read TILER_CONFIG and write it back unchanged, and
   write JM_CONFIG = 0x000F0000 (IDVS group size 15).
2. Choose the cores: if L2_PRESENT has one bit, use all of SHADER_PRESENT. Otherwise (several core groups) only the first group is
   used: core mask = ~(l2_present - 1) & (l2_present - 2) applied to SHADER_PRESENT (this is how Linux selects the first group).
3. Write L2_PWRON_LO = L2_PRESENT & mask; poll L2_READY_LO for the same value (10 us steps, 20 ms timeout).
4. Write SHADER_PWRON_LO = SHADER_PRESENT & mask; poll SHADER_READY_LO (10 us, 20 ms).
5. Write TILER_PWRON_LO = TILER_PRESENT; poll TILER_READY_LO (10 us, 1 ms).

**Core groups.** A core group is the set of shader cores behind one L2 instance. The Midgard-era kbase (rockchip-linux
`drivers/gpu/arm/midgard/mali_kbase_gpuprops.c`) builds the groups from L2_PRESENT when MEM_FEATURES bit 0 says the groups are L2
coherent (from SHADER_PRESENT otherwise): with first_set[n] the n-th set bit of L2_PRESENT, group n's core mask is
(first_set[n+1] - 1) & ~(first_set[n] - 1), so group n owns the shader-core bit positions from L2 bit n up to just below L2 bit n+1.
Linux's expression for the first group is the same formula for n = 0 written for a mask whose lowest bit is set. kbase
for Bifrost and Valhall reports a single coherent group whose core mask is the whole of SHADER_PRESENT (its affinity code says so in
a comment in `backend/gpu/mali_kbase_jm_hw.c`), and uses the number of L2 bits only for the JS2 rule (section 3). The L2 *slice* count of a v9 part is MEM_FEATURES[11:8] + 1, while
L2_PRESENT normally has one bit, so v9 drivers power all cores.

**Core stacks.** By default the stacks are powered by the GPU's power-domain controller together with their cores, and drivers do
not touch STACK_PWRON/PWROFF (kbase module parameter `corestack_driver_control`, off unless kbase is built with
`CONFIG_MALI_CORESTACK`; Linux panfrost never writes them). When a
platform's power-domain controller integration is faulty, kbase sets JM_CONFIG bit 8 (MANUAL_POWER_CONTROL) and powers the stacks
itself: after the L2 is ready, write STACK_PWRON = STACK_PRESENT (all stacks, always), wait until STACK_PWRTRANS is clear and
STACK_READY equals STACK_PRESENT, then power the shader cores; on power-down the stacks go off after the cores.

**kbase power state machine** (`backend/gpu/mali_kbase_pm_driver.c`), for comparison: L2 (and tiler) on first; shader cores only
once the L2 is ready; with erratum TTRX_921 (all v9 parts) an L2 clean-and-invalidate (GPU_COMMAND 8, wait for
CLEAN_CACHES_COMPLETED) before any shader-core power-down; before powering only some cores down, wait until no chain is running or
queued (an internal erratum, GPU2017-861); with erratum GPU2017_1336 (G77, G57) the L2 stays powered whenever the GPU is powered
(section 16). With the TTRX_3485 workaround the shader-core power-on write is replaced by the dummy-job sequence (section 8).

The PWRON_DURING_PWROFF_TRANS feature means a power-on may be issued while a power-off is still in transition.

### 7.5 Power off

1. Write SHADER_PWROFF_LO = SHADER_PRESENT; poll SHADER_PWRTRANS_LO until 0 (1 us steps, 2 ms timeout).
2. Write TILER_PWROFF_LO = TILER_PRESENT; poll TILER_PWRTRANS_LO until 0 (1 us steps, 2 ms timeout).
3. Write L2_PWROFF_LO = L2_PRESENT; poll L2_PWRTRANS_LO until 0 (continuous polling, 2 ms timeout).

A timeout is only logged by Linux; the next resume performs a full reset (7.6) anyway.

### 7.6 Full device reset

Used after a timeout or fatal fault, and on runtime resume:

1. Soft reset (7.3).
2. Power on (7.4).
3. MMU reset: forget every address-space assignment, write MMU_IRQ_CLEAR = 0xFFFFFFFF and MMU_IRQ_MASK = 0xFFFFFFFF.
4. Write JOB_IRQ_CLEAR for all slot bits; enable JOB_IRQ_MASK if interrupts are wanted.
5. Re-enable the performance counters if a session was active.

## 8. Firmware

The job manager is fixed-function hardware; there is no microcontroller and no firmware to load for normal operation. Two exceptions:

- Protected-mode entry and exit can be delegated to platform code (kbase's `PLATFORM_PROTECTED_CALLBACKS`, for SoCs where a secure
  monitor owns the transition); kbase's built-in path uses GPU_COMMAND 9 and a reset (15.7).
- On parts with erratum TTRX_3485 (G77 r0p0 and r0p1, G57 r0p0, G78 r0p0, G68 r1p0) kbase can load a **workaround blob**, firmware
  file `valhall-1691526.wa`, distributed by Arm with its driver releases (not in linux-firmware, whose `arm/mali/` directory only
  holds CSF firmware for arch 10.8 and later). It contains a pre-built job chain and the memory it needs; the driver maps it and runs
  it as described below. Its contents are not public (section 19).

**Blob format** (kbase `mali_kbase_dummy_job_wa.c`; all fields little-endian, offsets from the start of the file):

| Structure | Offset | Size | Field |
|-----------|-------:|-----:|-------|
| Header | 0 | 2 | Signature 0x4157 ("WA") |
| | 2 | 2 | Version, must be 2 |
| | 4 | 4 | Offset of the info block |
| Info (version 2) | +0 | 8 | GPU virtual address of the first job of the chain |
| | +8 | 4 | Job slot to run it on |
| | +12 | 4 | Offset of the first blob descriptor |
| | +16 | 8 | Flags (below) |
| Blob descriptor | +0 | 8 | GPU virtual address to map the payload at (page aligned) |
| | +8 | 4 | Payload size in bytes |
| | +12 | 4 | Mapping flags (kbase memory flags) |
| | +16 | 4 | Offset of the payload in the file |
| | +20 | 4 | Offset of the next blob descriptor, 0 for the last |

Flags: bit 0 SERIALIZE (run the chain once per shader core, with an affinity of that core alone), bit 1 WAIT_POWERUP (wait until
SHADER_READY shows the requested cores before starting), bit 2 LOGICAL_SHADER_POWER (see step 6); any other flag bit makes kbase reject
the file. Every offset, and each payload's offset plus size, must lie inside the file, and each payload address must be page
aligned; the driver creates a private context with address space for the blob, maps each payload at its fixed address (size
rounded up to whole pages, the descriptor's mapping flags plus "fixed address") and copies it in. kbase treats the blob as
mandatory on affected parts: if the file is missing or malformed, probe fails (except on Arm's Juno board, where the workaround is
skipped).

**Running the dummy job** (whenever shader cores are to be powered on):

1. Mask the GPU and job interrupts (save the masks).
2. Write SHADER_PWRON = the cores to power. With WAIT_POWERUP, poll SHADER_READY until all of them are ready (10 us steps, 10 ms
   timeout).
3. For each run (once with all cores, or once per core with SERIALIZE): JS_HEAD_NEXT = chain address, JS_AFFINITY_NEXT = the
   core mask, JS_CONFIG_NEXT = DISABLE_DESCRIPTOR_WR_BK | the blob context's address space, JS_COMMAND_NEXT = START.
4. Poll JOB_IRQ_RAWSTAT (10 us steps, 100 tries) for the slot's done bit (n) or failed bit (16 + n); write it to JOB_IRQ_CLEAR. Only
   the done bit counts as success.
5. With LOGICAL_SHADER_POWER: write SHADER_PWROFF = the same cores, poll until SHADER_READY and SHADER_PWRTRANS no longer show
   them (10 us steps, 10 ms each), and clear all GPU interrupt bits. Then restore the interrupt masks.
6. Without LOGICAL_SHADER_POWER, this sequence replaces the plain SHADER_PWRON write every time the cores are powered on. With
   LOGICAL_SHADER_POWER it runs once on all present cores each time the GPU is powered up after a reset (step 5 powers them off
   again), and later power-ons are plain writes.

kbase does not allow the core mask to change at run time while the workaround is active.

## 9. Memory management

### 9.1 Address spaces

Each open file (GPU context) gets its own page table. Hardware address spaces (AS_PRESENT, usually 8) are assigned on demand when a
job is submitted:

1. If the context already holds an AS, reuse it and move it to the front of the LRU list.
2. Else take the first free AS in AS_PRESENT.
3. Else take the least-recently-used AS whose user count is zero; disable it and give it to the new context.
4. Enable the AS (9.4) with the context's page table.

The AS number goes into JS_CONFIG_NEXT[3:0]. A user count per AS is raised for each running job and lowered when it ends.

### 9.2 Page-table formats

Two formats exist; the choice is made per device:

**Mali LPAE ("legacy", ADRMODE 0)**: the default for G57/G68 in Linux.

- Four levels, 4 KiB granule, up to 48-bit input and 40-bit output addresses.
- TRANSTAB = root table PA | 3 (table mode) | bit 2 (inner read allocate) | bit 4 (outer shareable, only when coherent).
- TRANSCFG = 0.
- MEMATTR: index 0 = 0x88, index 1 = 0x8D, index 2 = 0x88 (other bytes 0). Index 1 (write-back, implementation allocate, explicit
  read/write allocate) is used for normal cached memory.
- Table descriptor: type 3. Leaf (block or page) descriptor: type 1 at **every** level, including the last; standard LPAE uses 3 at
  the last level.
- Leaf bits: [4:2] attribute index, bit 6 readable, bit 7 writable, [9:8] shareability (2 = outer), [47:12] output address, bits 53
  and 54 execute-never (both set for no-execute). There is no access flag.

**AArch64 4 KiB (ADRMODE 6)**: forced on MT8188, MT8192 and MT8370 (Linux flag FORCE_AARCH64_PGTABLE), and the only choice on v10+.

- TRANSTAB = root table PA.
- TRANSCFG = PTW_MEMATTR write-back (2 << 24) | PTW_RA (bit 30) | ADRMODE 6 | INA_BITS = 55 - VA bits (at bit 6), plus PTW_SH outer
  shareable (2 << 28) when the GPU is coherent.
- MEMATTR is derived byte by byte from the CPU MAIR attributes (outer = MAIR byte bits 7:4, inner = bits 3:0). If outer bits 1:0
  are 0, or outer bit 2 is 0, or inner bit 2 is 0 (not write-back on both sides, or device memory), the byte becomes non-cacheable
  (1 << 6) | GPU inner (0 << 4) | explicit allocation with neither allocate bit (3 << 2) = 0x4C. Otherwise it becomes write-back
  (2 << 6) | explicit allocation (3 << 2) | write-allocate = inner bit 0 | read-allocate = inner bit 1, with shareability "GPU inner"
  (0 << 4) when the GPU is not coherent or "CPU inner" (1 << 4) when it is.
- PTEs are standard AArch64 stage-1 descriptors (see [MaliValhallCsf.md](MaliValhallCsf.md) section 9.1).
- kbase uses this format for every v9 part (it has no LPAE code path any more): TRANSCFG = ADRMODE 6 | PTW_MEMATTR write-back | PTW_RA,
  plus PTW_SH outer shareable whenever the selected coherency is not "none"; TRANSTAB = root PA (bits 63:4 valid, 16-byte aligned).
  Its MEMATTR bytes are: index 0 = 0x88 (write-back, implementation-defined allocation), 1 = 0x8F (write-back, explicit read and
  write allocate), 2 = 0x8D (write-back, explicit write allocate), 3 = 0x88, 4 = 0x8D, 5 = 0x4C (non-cacheable); index 3 and 4 are
  used for "outer coherent" buffers on ACE systems (kbase `mali_kbase_mem.h`, `mmu/backend/mali_kbase_mmu_jm.c`). kbase writes
  TRANSCFG, then TRANSTAB, then MEMATTR, then UPDATE.

Mappings use 4 KiB pages and 2 MiB blocks.

### 9.3 AS sequences

Every AS command is preceded by waiting for AS_STATUS bit 0 to clear (10 us, 100 ms; a timeout schedules a GPU reset).

**Lock region**: for a range [start, end), width = max(fls64(start XOR (end - 1)), 15) - 1, where fls64 is the 1-based index of
the highest set bit (so the minimum region is 32 KiB). AS_LOCKADDR = (start with bits width-1..0 cleared) | width; the region covers
2^(width + 1) bytes. Then AS_COMMAND = LOCK.

**Enable**:
1. Lock the whole VA range and issue FLUSH_MEM; wait.
2. Write AS_TRANSTAB, AS_MEMATTR, AS_TRANSCFG (LO and HI each).
3. AS_COMMAND = UPDATE; wait.

**Disable**: the same with TRANSTAB = 0, MEMATTR = 0 and TRANSCFG = 1 (unmapped), then UPDATE. Any job still running in the AS
faults and stops.

**After map or unmap**: lock the changed range, then AS_COMMAND = FLUSH_PT (flush the TLB and page-table walk caches for the
region; with the region locked, accesses to it stall); wait. FLUSH_PT and FLUSH_MEM release the lock themselves: kbase's comments
in `mmu/mali_kbase_mmu_hw_direct.c` say that these commands unlock implicitly, and its flush path (`kbase_mmu_hw_do_flush`) is LOCK,
wait, FLUSH_PT or FLUSH_MEM, wait, with no UNLOCK; Linux does the same. UNLOCK (3) is needed only after a LOCK that is not followed by a flush command, for
example when kbase flushes the caches through GPU_COMMAND instead: LOCK, wait, GPU_COMMAND CLEAN_INV_CACHES and wait for
CLEAN_CACHES_COMPLETED, then UNLOCK, wait. FLUSH_PT flushes the page-table caches and the L2; FLUSH_MEM also flushes the shader
cores' load/store caches (kbase uses FLUSH_MEM when the mapping change removed pages, FLUSH_PT otherwise).

### 9.4 Virtual-address layout and placement

- Each context has a VA space from 32 MiB to 4 GiB in Linux (the first 32 MiB are reserved); Mesa asks for 32 MiB to 2^48 and is
  clamped to what the kernel allows.
- Executable buffers must not cross a 16 MiB boundary, because the shader program counter only increments its low 24 bits; Linux
  aligns each executable buffer to its own size (assuming it is smaller than 16 MiB) to guarantee this. Linux also keeps them from
  starting or ending exactly on a 4 GiB boundary and from crossing one: if the free space below the next 4 GiB boundary is 16 MiB or
  less, the buffer is placed after that boundary.
- Non-executable buffers of 2 MiB or more are aligned to 2 MiB so that 2 MiB blocks can be used.
- **Heap buffers** (the tiler heap): size rounded up to 2 MiB, mapped with no pages at all; they must be non-executable and not
  write-back mapped for the CPU. Each translation fault in a heap is served by mapping the next 2 MiB (section 9.5).

### 9.5 MMU faults and heap growth

The `mmu` interrupt handler:

1. Mask the MMU interrupt.
2. Loop while MMU_IRQ_STATUS (page bits | bus bits >> 16) is non-zero: take the lowest AS n; read AS_FAULTSTATUS and
   AS_FAULTADDRESS; write MMU_IRQ_CLEAR with bits n and 16 + n.
3. If only the page-fault bit is set and (exception type & 0xF8) == 0xC0 (a translation fault at any level), and the address lies in
   a heap buffer: allocate and map the 2 MiB-aligned chunk containing the address, flush the AS (9.3), and continue. The job is not
   affected; it retries the access.
4. Otherwise report the fault (exception name, access type, source ID, address), mark the AS faulty and disable it, which makes
   every job in the AS fail with a fault status. A faulty AS is re-enabled with fresh state on its next use, after its interrupt
   bits are cleared and unmasked.
5. At the end write MMU_IRQ_MASK = all bits except those of faulty address spaces.

### 9.6 Image layouts

The layouts below are what Mesa uses and the hardware reads through the plane descriptors.

**Linear**: row stride aligned to 64 bytes (16 bytes for some YUV formats, 1 for 10-bit packed YUV), surfaces stacked by layer and
depth, image offsets aligned to 64 bytes.

**16x16 U-interleaved ("tiled")**: the image is cut into 16x16-pixel tiles (4x4 blocks for block-compressed formats). Tiles are
stored row by row; inside a tile the 256 elements are stored along a space-filling curve where the element index bits, from most to
least significant, are y3, x3^y3, y2, x2^y2, y1, x1^y1, y0, x0^y0. Row stride = tile bytes x tiles per row (aligned to 64); surface
stride = row stride x tile rows, aligned to 64.

**AFBC** (Arm Frame Buffer Compression): a header of 16 bytes per superblock, followed by the body. Superblocks are 16x16, 32x8
(wide) or 64x4. Header rows are aligned to 16 bytes, or, with the "tiled headers" modifier, to 1024 bytes (formats up to 32 bits per
pixel) or 256 bytes (wider). Header and body alignment is 128 bytes, or 4096 bytes with tiled headers. The AFBC plane descriptor
carries the superblock size, YUV transform, split block, tiled headers, prefetch (Mesa sets 1), compression mode, header row stride,
slice size and stride (see the AFBC Plane structure in [MaliValhallJm.Descriptors.md](MaliValhallJm.Descriptors.md)). Wide
superblocks are rendered as 16-pixel-high render blocks.

**CRC** (transaction elimination): 8 bytes per 16x16 tile, grouped in 32x32 regions, stride aligned to 64 bytes.

General rules: array stride aligned to 64 bytes; whole image data size aligned to 4 KiB.

## 10. Command submission

### 10.1 Job slots

| Slot | Use in Linux | Job types |
|------|--------------|-----------|
| JS0 | Fragment chains (submit flag FS) | Fragment |
| JS1 | Everything else | Compute, malloc vertex, tiler, fullscreen, write value, cache flush, null |
| JS2 | Not used | Compute only |

Each slot holds two chains: the running one (JS_HEAD/JS_CONFIG/...) and the queued one (JS_*_NEXT). When the running chain ends, the
queued one starts at once.

### 10.2 Submitting a chain

1. Check that JS_COMMAND_NEXT reads 0.
2. Get an address space for the context (9.1).
3. Write JS_HEAD_NEXT_LO/HI = address of the first job.
4. Write JS_AFFINITY_NEXT_LO/HI = SHADER_PRESENT (Linux writes the whole present mask, even when only the first core group is
   powered).
5. Write JS_CONFIG_NEXT = AS number | THREAD_PRI(8) | START_FLUSH clean+invalidate (3 << 8) | END_FLUSH clean+invalidate (3 << 12)
   | JOB_CHAIN_FLAG (alternating per chain in the slot: the low bit of a per-slot sequence number) | ENABLE_FLUSH_REDUCTION.
6. Write JS_FLUSH_ID_NEXT = LATEST_FLUSH_ID read when the job was queued (0 if the GPU was off then; this forces the flush).
7. Write JS_COMMAND_NEXT = 1 (START).

### 10.3 Completion

The `job` interrupt top half reads JOB_IRQ_STATUS and masks the job interrupt; the threaded part loops:

1. For each slot with its done bit: the running job completed; signal its fence.
2. For each slot with its error bit: write JS_COMMAND_NEXT = NOP (so the queued chain does not start), read JS_STATUS and handle it:
   STOPPED (0x03) means a soft stop: the job can be resumed by submitting again from JS_TAIL; TERMINATED (0x04) means it was hard
   stopped (cancelled); anything above 0x3F is a fault: report it, and schedule a reset if the error needs one (section 16).
3. Write JOB_IRQ_CLEAR with the handled bits, then read JOB_IRQ_JS_STATE. A slot that is not active but still has a job recorded as
   running has finished it (the done interrupt was merged); treat it as done.
4. After an error, if no reset is pending, restart the queued chain by writing JS_COMMAND_NEXT = START again.
5. Re-read JOB_IRQ_RAWSTAT; repeat until it is 0, then unmask.

kbase (`backend/gpu/mali_kbase_jm_hw.c`) counts completions instead: the chains a slot finished since the last interrupt are the
chains it had submitted minus JOB_IRQ_JS_STATE bit n minus bit 16 + n (5.2). Because the failed bit and JS_STATE can race, a slot
whose done bit is set, that is no longer active and has no failed bit, gets its failed bit re-read from JOB_IRQ_RAWSTAT before the
chain is reported as successful. After a soft stop kbase checks JS_TAIL against JS_HEAD: a chain stopped exactly at a job boundary
reports JS_TAIL = JS_HEAD; any other value is treated as an unknown state.

### 10.4 Timeouts, stops and context teardown

- Each job has a 500 ms timeout. On expiry: mask job interrupts; for each slot write JS_COMMAND_NEXT = NOP and JS_COMMAND =
  SOFT_STOP; poll JOB_IRQ_JS_STATE until all slots are idle (10 us, 10 ms); process the remaining interrupts; do a full device reset
  (7.6); resubmit the jobs that were not finished.
- Destroying a context with jobs on the GPU: if its job is queued, write JS_COMMAND_NEXT = NOP; if it is running, write JS_COMMAND =
  HARD_STOP_0 or HARD_STOP_1 according to the job's chain flag.

### 10.5 Job descriptors and chains

Every job is a 128-byte-aligned record starting with the 32-byte **Job Header** (full layout in
[MaliValhallJm.Descriptors.md](MaliValhallJm.Descriptors.md#job-header)):

- Exception status and first incomplete task: written by the GPU (zero them before submission).
- Fault pointer: written by the GPU on a fault.
- Type [7:1] of word 4: 0 not started, 1 null, 2 write value, 3 cache flush, 4 compute, 7 tiler, 9 fragment, 10 indexed vertex, 11
  malloc vertex, 12 fullscreen.
- Barrier: wait for all earlier jobs in the chain to complete.
- Suppress prefetch; relax dependency 1/2.
- Index (16 bits): this job's number in the chain; Dependency 1 and 2: indices of jobs that must complete first (0 = none).
- Next: 64-bit address of the next job (0 ends the chain).

Rules Mesa follows when building a chain:

- Give every job index = ++counter, starting at 1.
- Order the tiling jobs (tiler, malloc vertex, fullscreen, indexed vertex) strictly: each gets Dependency 2 = the previous tiling job,
  because they share one tiler context. Unlike Bifrost, v9 needs no write-value job to initialise the tiler.
- Compute jobs that depend on earlier work set Barrier.
- An indirect dispatch or draw is done by a preceding compute job that patches the real job; the patched job is created with type 0
  (not started) and the patching job writes the final type and parameters.

**Compute job** (type 4): header, then the Compute Payload: workgroup size X/Y/Z (stored minus 1), allow merging workgroups (set
when the shader uses no barriers and no shared memory), task increment (1) and task axis (Z), workgroup counts and offsets, and a
**Shader Environment** (below).

**Fragment job** (type 9): payload with the bounding box in 16-pixel tile units (draw extent >> 4), tile render order, an optional
tile-enable map, and the framebuffer pointer. The pointer's low 6 bits are tags: bit 0 must be 1, bit 1 says a ZS/CRC extension
follows the framebuffer descriptor, bits [5:2] hold the render-target count minus 1.

**Write value job** (type 2) writes zero, an 8, 16, 32 or 64-bit immediate, the cycle counter or the system timestamp to
memory; **cache flush job** (type 3) cleans and/or invalidates the job-manager, tiler, shader-core and L2 caches from within a
chain.

### 10.6 Synchronisation

There are no hardware semaphores in the JM model. Ordering within a chain comes from job dependencies and barriers. Ordering between
chains (the vertex/tiler chain feeding a fragment chain, or one batch after another) is done by the kernel scheduler, which starts a
chain only after its input fences are signalled. Cache coherency between chains is handled by the start and end flushes in JS_CONFIG
(with flush reduction to skip redundant ones).

## 11. Rendering and compute state

Every descriptor named here is laid out field by field in [MaliValhallJm.Descriptors.md](MaliValhallJm.Descriptors.md); formats are in
[MaliValhallJm.Formats.md](MaliValhallJm.Formats.md). This section explains how the pieces fit and what values a driver puts in them.
The shader instruction set and its register conventions are in [MaliShaderIsa.md](MaliShaderIsa.md).

### 11.1 Shader Environment

A 64-byte record embedded in compute payloads, in the Draw record, and in the malloc-vertex job (position and varying shaders):

| Field | Meaning |
|-------|---------|
| Attribute offset | Offset added to vertex attribute fetches (0 normally) |
| FAU count | Number of 64-bit fast-access-uniform entries (ceil(32-bit push words / 2)) |
| Resources | Pointer to the resource table, with the table entry count in the low bits (pointer is 64-byte aligned, count padded to 4) |
| Shader | Pointer to the Shader Program descriptor |
| Thread storage | Pointer to the Local Storage descriptor |
| FAU | Address of the push-constant (FAU) array |

### 11.2 Shader Program descriptor

32 bytes, 32-byte aligned:

- Type = Shader; Stage: 1 compute, 2 fragment, 3 vertex.
- For fragment shaders, coverage bitmask type GL; "requires helper threads" when the shader needs derivatives or helper invocations.
- For vertex shaders, a warp limit: "half" for the position variant, "full" for the varying variant.
- Flush-to-zero mode, suppress NaN/Inf.
- Register allocation: 2 = 32 work registers per thread, 0 = 64 work registers (more registers halve the thread count; threads =
  min(max threads, registers per core / registers per thread)).
- Preload mask: which of r48..r63 the hardware fills before the shader starts (the bits above 48 of the compiler's preload set).
- Binary: the shader's start address (subject to the 16 MiB rule in 9.4).

A vertex shader compiled for IDVS gets three consecutive descriptors: [0] position shader for points (and general use), [1] position
shader for non-point primitives, whose binary starts at the "no point size" offset, [2] the varying shader, whose binary starts at the
secondary offset. The malloc-vertex job's position environment points at [0] for points and [1] otherwise; its varying environment
points at [2].

### 11.3 Resource tables

A resource table is an array of 16-byte **Resource** entries, 64-byte aligned, with the entry count padded to a multiple of 4. Entry
fields: address (56 bits), "contains descriptors" (set), and size in bytes (descriptor count x 32). Each entry points to an array of
32-byte descriptors of one kind: Buffer (UBOs, SSBOs, vertex buffers), Attribute, Sampler, Texture (with its planes), or images.

A shader names a resource with a handle (table << 24) | index. The table numbers are a convention between compiler and driver, not
fixed by hardware, except for two high numbers:

- Table 61 is the vertex packet of the current IDVS draw. A position or varying shader stores its outputs through the handle
  (61, 0) (index 1 from v12 on), and the fragment shader reads its varyings through Attribute descriptors that name table 61 (11.4)
  (Mesa `compiler/pan_nir_lower_vs_outputs.c`).
- Table 62 gives a shader access to the descriptors themselves: the handle (62, t) reads the descriptor array of table t as a
  buffer, so a shader can load fields of a texture or buffer descriptor (Mesa `compiler/pan_nir.h`, used by `pan_nir_lower_tex.c`
  for arch 9 and later).

Instruction encoding limits which tables a shader can name with an immediate operand: the table field of the immediate forms is 4
bits, holding tables 0..11 as themselves and tables 60..63 as 12..15, and the resource index is limited (below 1024 for texture and
sampler handles, below 256 for the buffer-address instruction); a handle with any other table, or a larger index, must be passed in
a register (Mesa `compiler/bifrost/valhall/valhall.h` `va_is_valid_const_table` and `va_res_fold_table_idx`,
`bifrost_compile.c`, `pan_nir_lower_tex.c`). A driver that keeps its tables in 0..11 lets the compiler use the immediate forms. No
source reserves further resource tables. Mesa's Gallium driver uses: 0 UBOs, 1 attributes, 2 attribute buffers, 3 samplers, 4 textures, 5
images, 6 SSBOs. At least one sampler is always present, even for shaders that use none.

### 11.4 Buffers, attributes and varyings

- UBOs and SSBOs: Buffer descriptor (type Buffer, buffer type Simple) with address and size.
- Vertex buffers: Buffer descriptor with address = buffer base + offset and size = buffer size - offset.
- Vertex attributes (table 1, buffers in table 2): Attribute descriptor with format, buffer index, offset, stride, frequency. Per-vertex
  data: attribute type 1D with offset enable. Instanced data with a power-of-two divisor: type "POT divisor" with the shift
  ctz(divisor). Other divisors: type "NPOT divisor" with a magic multiplier: r = floor(log2(d)), f0 = 2^(32 + r) + d/2, fi = f0 / d,
  ff = f0 - fi x d; divisor_d = fi - 2^31, divisor_r = r, divisor_e = (ff > d/2).
- Fragment-shader varyings: Attribute descriptors with attribute type "Vertex packet" (6), table 61, frequency vertex, buffer index 0,
  offset = 1024 + the varying's slot offset, attribute stride = total varying size per vertex, packet stride = varying size + 16.

### 11.5 Malloc IDVS (malloc vertex job, type 11)

The malloc vertex job (384 bytes) is the v9 draw call. Layout (byte offsets):

| Offset | Part | Content |
|-------:|------|---------|
| 0 | Header | Job header |
| 32 | Primitive | Draw mode, index type (0 none, 1 u8, 2 u16, 3 u32), point-size array format (FP16 when the vertex shader writes point size), allow rotating primitives (off for lines and with flat shading), low/high depth cull (= depth clip enabled), secondary shader (set when there is a varying shader), primitive restart (fixed restart index only), base vertex offset (index bias for indexed draws, else the first vertex), instance offset, index count |
| 48 | Instance count | |
| 52 | Allocation | Vertex packet stride and vertex attribute stride (below) |
| 56 | Tiler | Pointer to the Tiler Context |
| 104 | Scissor | min/max X/Y in pixels |
| 112 | Primitive size | Fixed point size/line width, or the address of a per-vertex size array |
| 120 | Indices | Index buffer address |
| 128 | Draw | The 128-byte Draw record (11.6) |
| 256 | Position | Shader Environment of the position shader |
| 320 | Varying | Shader Environment of the varying shader |

How it works: the tiler fetches vertices in **packets of 64**. For each packet it allocates memory from the tiler heap, runs the
position shader, which writes a 16-byte position per vertex (a block of 64 x 16 = 1024 bytes at the start of the packet), assembles
and culls primitives, bins the survivors, and then runs the varying shader for the vertices that are still referenced, writing the
varyings after the position block. The fragment shader reads them back through table 61 (11.4). Allocation values: with varyings,
packet stride = varying size + 16 and attribute stride = varying size; without varyings, 16 and 0.

**Tiler job** (type 7, 256 bytes: header 0, primitive 32, instance count 48, vertex count 52, tiler 56, scissor 104, primitive size
112, indices 120, draw 128) is the variant without vertex shading: the tiler takes positions from the draw record's vertex array and
runs no shader environments. Mesa's v9.xml defines it, but no Mesa v9 path emits it (Gallium emits it only for v6/v7 preload jobs
and asserts that v9 has none, and PanVK is not built for v9). **Indexed vertex** (type 10) is the Bifrost IDVS job; v9.xml lists the
type number but defines no v9 layout, and Mesa emits it only for v6/v7. A v9 driver uses the malloc vertex job for every draw. The
**fullscreen job** (type 12, 128 bytes)
draws a full-screen rectangle: Primitive (with scissor array disabled), a pointer to a Draw record, the tiler context and a scissor.
Its vertex array is 64 vertices of 32 bytes each, positions first and texture coordinates at offset 1024, 64-byte aligned.

### 11.6 Draw record (DCD)

128 bytes, 64-byte aligned:

- Flags 0: allow forward pixel kill (to kill / to be killed), pixel kill operation and ZS update operation (Pixel Kill: 0 force early,
  2 weak early, 3 force late), allow primitive reorder, overdraw alpha 0/1, clean fragment write, primitive barrier, evaluate per
  sample, aligned line ends, occlusion query mode, front face CCW, cull front/back, multisample enable, shader modifies coverage,
  alpha-to-coverage (and invert), scissor to bounding box.
- Flags 1: sample mask (16 bits), render-target write mask (8 bits).
- Vertex array: packet flag (set for IDVS), pointer (>> 6), strides (fullscreen jobs).
- Minimum and maximum Z (viewport depth range, used for clamping).
- Depth/stencil: pointer to the 32-byte Depth/stencil descriptor (depth function, stencil front/back ops, masks and reference, depth
  bias units/factor/clamp, depth clamp mode and source).
- Blend count and Blend pointer (stored >> 4) to the array of 16-byte Blend descriptors, one per render target.
- Occlusion: address of the occlusion-query counter.
- Shader: the fragment Shader Environment.

Choosing the pixel-kill and ZS-update modes (Mesa's rules, which reflect the hardware's requirements):

- The update must be late if the shader writes depth or stencil, or uses alpha-to-coverage, or changes coverage (writes the sample
  mask or discards) while depth/stencil is written or an occlusion query is active, or reads the depth/stencil tile buffer.
- The kill must be late if the shader writes depth/stencil or has side effects (stores to memory).
- Otherwise use weak early when the depth/stencil test always passes, else force early. An explicit "early fragment tests" in the
  shader forces both early.
- Without a fragment shader: force early for both and allow all forward pixel kill.
- "Shader modifies coverage" must be set when the shader writes the sample mask, can discard, or alpha-to-coverage is on.

### 11.7 Blend

Blend descriptors are 16 bytes. Word 0: load destination, alpha to one, enable, sRGB, round to framebuffer precision (off when
dithering), and a 16-bit blend constant (the constant scaled to the render target's bit depth and left-aligned in 16 bits). Word 1:
the fixed-function equation. Words 2-3: the internal blend: mode (off, shader, opaque, fixed function), and for fixed function the
render-target index, the number of components (4), and the register/memory conversion format; for a blend shader its PC. The mode
field is bits 1:0 of word 2: 0 shader, 1 opaque, 2 fixed function, 3 off. The blend shader PC is the low 32 bits of the shader
address (16-byte aligned), stored >> 4 in word 3 bits 31:4. Because only 32 address bits are stored, the upper 32 bits come from
the fragment shader that calls the blend shader, so both must lie in the same 4 GiB region. This holds for v9 as for Bifrost: the
field is 32 bits wide in v9.xml, Gallium writes the truncated address for v9, and PanVK's common blend code
(`vulkan/panvk_vX_blend.c`) asserts the same-4 GiB rule, together with 16-byte alignment of the blend shader and 8-byte alignment
of the fragment shader's return address, for every architecture it builds.

The equation is computed per colour channel group (RGB and alpha) as A + B x C:

- A: 1 zero, 2 source, 3 destination; may be negated.
- B: 0 source minus destination, 1 source plus destination, 2 source, 3 destination; may be negated.
- C: 1 zero, 2 source, 3 destination, 4 source x 2, 5 source alpha, 6 destination alpha, 7 constant; may be inverted (1 - C).
- Bits [11:0] RGB, [23:12] alpha, [31:28] colour write mask.

An API equation src x Fs (op) dst x Fd maps onto this when one factor is zero or one, when Fs = Fd, when Fs and Fd are a factor and its
inverse, or for the 2 x src x dst case; other combinations need a blend shader. Opaque mode (plain store) is used when all channels
are written and the equation is a replace. For a format whose component order is RGB1, fixed-function blending must be told RGBA.

The BLEND instruction in the fragment shader reads these descriptors; fixed function does not run on its own.

### 11.8 Framebuffer descriptor

The framebuffer descriptor (64-byte aligned) is: 64 bytes of Framebuffer Parameters, 64 bytes of padding, then the optional 32-byte
ZS/CRC extension, then one 64-byte Render Target descriptor per colour target. Key fields:

- Pre-frame shaders 0 and 1 and post-frame shader modes, with a pointer to an array of three Draw records (pre 0, pre 1, post).
  These are used to preload colour (pre 0) and depth/stencil (pre 1) from memory; Mesa uses the "early ZS always" mode for the ZS
  preload on v9 and "intersect" for colour.
- Frame argument: 64 bits passed to frame shaders (Mesa passes the layer index); internal layer index.
- Sample locations: pointer to the sample-position buffer (below).
- Width, height (minus 1), bounding box in pixels.
- Sample count (log2), sample pattern, tie-break rule, effective tile size (log2 of pixels per tile), first provoking vertex, point
  sprite origin, render-target count (minus 1), colour buffer allocation (bytes per tile, stored >> 10).
- Depth/stencil: clear values, write/preload/unload enables, Z internal format (D24 by default), "has ZS/CRC extension".
- CRC read/write enables, empty-tile read/write.
- Tiler: pointer to the Tiler Context.

**Tile size**: start from half the tile buffer (8 KiB colour and 4 KiB depth on G57/G68, half of the 16 KiB and 8 KiB, so that two
tiles can be in flight): tile size in pixels = colour budget >> ceil(log2(tile-buffer bytes per pixel summed over all colour targets,
times the sample count)), also limited by the depth budget >> ceil(log2(ZS bytes per pixel)). If the result is below 16 pixels, or a
render target is being downscaled and the result is below 32 x 32, double it (this gives up pipelining and uses the other half of the
tile buffer). Clamp it to 16 x 16 = 256 pixels on v9. Colour buffer allocation = bytes per pixel x tile size, rounded up to a
multiple of 1024.

**Sample positions**: a buffer of one 256-byte table per sample pattern, the tables stored in Sample Pattern enum order (0 single,
1 ordered 4x, 2 rotated 4x, 3 D3D 8x, 4 D3D 16x), so pattern p's table is at byte offset 256 x p. Each table is 32 (x, y) pairs of
unsigned 16-bit values (x first) in 1/256 pixel from the pixel's top-left corner, indexed by sample number, then at pair 32 the
pixel origin (the centre, 128, 128), then zero padding up to 64 pairs. Unused sample slots are zero. The Framebuffer Parameters
"Sample Locations" field points at the table of the framebuffer's pattern (buffer base + 256 x pattern; Mesa uploads the whole
buffer once per device). The same address is what a shader reads gl_SamplePosition from. Positions, as offsets from the pixel
centre in 1/16 pixel (stored value = (offset + 8) x 16):

| Pattern | Samples 0, 1, 2, ... (x, y) |
|---------|------------------------------|
| Single | (0, 0) |
| Ordered 4x | (-4, -4), (4, -4), (-4, 4), (4, 4) |
| Rotated 4x (used for 4x MSAA) | (-2, -6), (6, -2), (-6, 2), (2, 6) |
| D3D 8x | (1, -3), (-1, 3), (5, 1), (-3, -5), (-5, 5), (-7, -1), (3, 7), (7, -7) |
| D3D 16x | (1, 1), (-1, -3), (-3, 2), (4, -1), (-5, -2), (2, 5), (5, 3), (3, -5), (-2, 6), (0, -7), (-4, -6), (-6, 4), (-8, 0), (7, -4), (6, 7), (-7, -8) |

Mesa maps sample counts to patterns as 1 single, 4 rotated 4x, 8 D3D 8x, 16 D3D 16x; 2x MSAA has no pattern on v9.

### 11.9 Tiler context and heap

**Tiler heap descriptor** (32 bytes): type Buffer, buffer type "tiler heap", chunk size (2 MiB), partitioning, size, base, bottom
(= base) and top (= base + size). Mesa allocates one 128 MiB growable heap per device and shares it, since only one vertex/tiler chain
runs at a time. The kernel grows it on translation faults (9.5).

**Tiler context** (192 bytes, 64-byte aligned): polygon-list pointer, hierarchy mask, sample pattern, first provoking vertex,
framebuffer width and height (minus 1), layer count and offset, heap pointer, weights, and 64 bytes of hardware state (zero it).

Hierarchy mask (13 bits): each bit enables one bin size, bit 0 the finest (16 x 16 pixels) and each following bit twice the size in
each dimension. This assignment is Mesa's: it sizes the bin-pointer array that way (step 3), and kbase never touches the tiler
context; no other source states it (section 19 lists the test). The finest level matches the 16 x 16 effective tile size (section
16), and TILER_FEATURES[5:0] reads 9 (512-byte bins) in kbase's model. Mesa computes it
from L = TILER_FEATURES[11:8] (maximum levels):

1. If L < 8: mask = the fixed table entry for L (1: 0x80, 2: 0x82, 3: 0xA2, 4: 0xAA, 5: 0xEA, 6: 0xEE, 7: 0xFE) and set L = 8 (the
   top bit of these masks is always bit 7). Otherwise mask = (1 << L) - 1.
2. n = number of significant bits of ceil(max(width, height) / 16). If n > L, shift the mask left by n - L, so the coarsest enabled
   level covers the whole framebuffer.
3. Bin-pointer array size for a mask = (sum over enabled levels i of bins_x(i) x bins_y(i), rounded up to a multiple of 8) x 8 bytes,
   where bins_x(0) = ceil(width / 16), bins_y(0) = ceil(height / 16) and each following level halves both, rounding up.
4. While that size is not below the tiler heap size (Mesa passes 128 MiB), clear the finest remaining enabled level (clear bits
   0..k-1 for k = 1, 2, ...).

### 11.10 Thread and workgroup storage

The **Local Storage** descriptor (32 bytes, 64-byte aligned):

- TLS size: log2 of the per-thread stack size in 16-byte units (ceil(log2(ceil(size / 16)))), 0 for no stack.
- TLS base pointer (stored >> 8; base 4 KiB aligned) and TLS address mode "packed".
- Total TLS memory = next power of two of (per-thread size rounded to 16) x THREAD_TLS_ALLOC x core ID range.
- WLS (shared memory for compute): base pointer (4 KiB aligned, must not cross a 4 GiB boundary); size = next power of two of
  max(size, 128) encoded as size scale = log2 + 1 with size base 0; instances = number of workgroups per core that may hold workgroup
  memory at once, encoded as log2 (the special value 0x80000000, encoded as 31, means no workgroup memory). If fewer instances are
  given than workgroups are dispatched, the hardware holds workgroups back until an instance is free. Mesa uses min(number of
  workgroups rounded to a power of two, next power of two of (workgroups per task x maximum tasks per core)), where workgroups per
  task = ceil((threads per core / maximum tasks per core) / threads per workgroup). Total WLS = instances x size x core ID range.

### 11.11 Textures and samplers

A texture is a 32-byte **Texture** descriptor followed by its **plane** descriptors (32 bytes each):

- Texture: dimension (1D/2D/3D/cube), format (22-bit Pixel Format word: format in [19:12], component order in [11:0], sRGB bit 20 -
  see [MaliValhallJm.Formats.md](MaliValhallJm.Formats.md)), swizzle, width and height (minus 1), levels (minus 1), sample count,
  texel interleave (set unless the image is linear, and always for compressed formats), minimum LOD (max(0, min_lod - first level)),
  maximum LOD (levels - 1), array size and depth, and the pointer to the first plane.
- Planes are ordered by layer, then sample (always one per layer on v9: all samples of a layer share one plane), then level. Two- and
  three-plane YUV formats use two entries per surface; for three planes the second entry is a "chroma 2-plane" descriptor with two
  pointers.
- Plane types: generic (clump format and ordering - linear or U-interleaved - with base, row stride, surface stride and size),
  ASTC 2D/3D (block dimensions and decode mode), AFBC (fields listed in 9.6), chroma 2-plane, null.
- Clump format: a special value for ETC, BC, depth/stencil and luminance/alpha formats, otherwise "raw" by bytes per pixel.
- Storage images use an identity swizzle and one level.
- Buffer textures: plane is a Buffer of type "structure" with stride = bytes per element and a conversion format.
- An unbound texture is a Null Descriptor.

Samplers are 32-byte descriptors: filters, mipmap mode, LOD bias/clamps, wrap modes, compare function, border colour, maximum
anisotropy (minus 1; anisotropic filtering is available on all G57/G68 revisions per Mesa), and seamless cube maps. Rules Mesa
applies:

- The hardware evaluates the shadow comparison with its operands in the opposite order from GL and Vulkan, so the API function is
  mirrored before encoding: LESS and GREATER swap, LEQUAL and GEQUAL swap, the others stay. With comparison disabled, write NEVER.
- When both the minifying and the magnifying filter are nearest, clear "round to nearest even" (OpenCL floor semantics).
- Maximum anisotropy above 1: write it and select the anisotropic LOD algorithm; the mipmap mode is then "performance trilinear"
  instead of "trilinear" for a linear mip filter. A mip filter of "none" uses mipmap mode None.

### 11.12 Shader calling conventions

- Fragment frame shaders receive the framebuffer's frame argument in r62-r63.
- Preloaded registers are r48..r63 as selected by the preload mask; their meaning (vertex ID, instance ID, workgroup and invocation
  IDs, sample ID, coverage) is listed in [MaliShaderIsa.md](MaliShaderIsa.md).
- Push constants are FAU entries addressed from the shader.

## 12. Display

Not applicable. Mali GPUs have no display engine; scan-out is done by the SoC's display controller, which can read AFBC surfaces
written by the GPU when it supports them.

## 13. Video and other engines

Not applicable. There is no video codec or copy engine in the GPU.

## 14. Interrupts

| Line | Status / mask / clear | Bits |
|------|-----------------------|------|
| gpu | GPU_IRQ_* (0x020..0x02C) | 0 GPU_FAULT, 7 MULTIPLE_GPU_FAULTS, 8 RESET_COMPLETED, 9 POWER_CHANGED_SINGLE, 10 POWER_CHANGED_ALL, 16 PERFCNT_SAMPLE_COMPLETED, 17 CLEAN_CACHES_COMPLETED |
| job | JOB_IRQ_* (0x1000..0x100C) | n: slot n done; 16 + n: slot n failed |
| mmu | MMU_IRQ_* (0x2000..0x200C) | n: page fault in AS n; 16 + n: bus fault in AS n |

GPU interrupt handling (in the top half, no threaded part):

1. Read GPU_FAULT_STATUS, then GPU_IRQ_STATUS; if the status is 0, the interrupt is not ours.
2. If FAULT or MULTIPLE_FAULT is set: read GPU_FAULT_ADDRESS_LO/HI and report the fault (exception type = GPU_FAULT_STATUS[7:0],
   decoded with the table in 5.4); MULTIPLE_FAULT means further faults were lost. Then write GPU_IRQ_MASK = 0: Linux leaves all GPU
   interrupts masked until the next soft reset (7.3) restores the mask.
3. On PERFCNT_SAMPLE_COMPLETED, continue the counter dump (15.5); on CLEAN_CACHES_COMPLETED, wake the waiter of the cache clean.
4. Write GPU_IRQ_CLEAR with the status value read in step 1.

Job and MMU handling is in sections 10.3 and 9.5. Both mask their line in the hard handler and unmask at the end of the threaded
handler (the MMU handler leaves faulty address spaces masked).

## 15. Power, clocks, thermal, reset

### 15.1 Frequency scaling

Linux uses the simple on-demand governor with a 45 % up threshold, 5 % down differential and 50 ms polling. Utilisation is measured as
the time any job slot is busy. An OPP change sets the clock and, through the OPP table, the regulator.

### 15.2 Runtime suspend and resume

- Suspend: refuse if any job is queued or running; mask the job, MMU and GPU interrupts; power off (7.5); then, on SoCs with the
  runtime-PM flag, disable the clocks and assert the resets.
- Resume: deassert resets and enable clocks (runtime-PM flag), full device reset (7.6) with interrupts enabled, resume frequency
  scaling.
- System suspend: runtime suspend, then on MediaTek also disable the clocks and turn off the regulator (dropping the OPP). On resume
  the fastest OPP is set before the GPU is used.

### 15.3 Hang detection and recovery

Section 10.4: a 500 ms per-job timeout, soft stop of all slots, full device reset, resubmission. A fault that leaves the GPU in a bad
state (JOB_BUS_FAULT with TTRX_3076, or an AS command timeout) also triggers the reset.

### 15.4 Cache maintenance from the host

Write GPU_COMMAND = CLEAN_CACHES (7) or CLEAN_INV_CACHES (8) and wait for CLEAN_CACHES_COMPLETED (bit 17). Jobs normally rely on the
JS_CONFIG start/end flushes instead.

CLEAN_ONLY_SAFE (a feature of every v9 part) means that the end-of-chain flush may be a clean without invalidate: kbase submits
chains with END_FLUSH = 1 on such parts and END_FLUSH = 3 elsewhere (`kbase_job_hw_submit`). Its next chain still starts with a
clean-and-invalidate (or FLUSH_INV_SHADER_OTHER after a context switch), which removes any stale lines. Linux panfrost does not test
the feature and always uses 3. kbase's vector-dump debug build clears FLUSH_REDUCTION on CLEAN_ONLY_SAFE parts; its note says the
architecture specification is ambiguous about flush reduction in that case.

START_FLUSH = 2 (FLUSH_INV_SHADER_OTHER) is the cheaper start flush kbase uses only between chains of different contexts when user
space asked to skip the start flush; kbase also forgets the last context on a slot whenever the L2 powers on, so the first chain
after that needs no such flush. kbase uses mode 2 exactly where parts without the feature get a full clean-and-invalidate (a
chain from another context), so it is enough for context isolation; which caches it invalidates and which it leaves alone is not
described beyond the mode's name, which points at the shader-core caches.

### 15.5 Cycle counter and performance counters

- Cycle counter: reference-counted; the first user writes GPU_COMMAND = CYCLE_COUNT_START, the last CYCLE_COUNT_STOP. A job submitted
  with the CYCLE_COUNT requirement keeps it running.
- Performance counters (one session at a time):
  1. Allocate a dump buffer of (L2 slices + core ID range + 2) x 64 counters x 4 bytes (L2 slices = MEM_FEATURES[11:8] + 1) and map it
     in the session's address space.
  2. Enable: take an address space for the session's context (9.1) and keep it referenced for the session; start the cycle counter
     (reference-counted); write PRFCNT_JM_EN = PRFCNT_SHADER_EN = PRFCNT_MMU_L2_EN = PRFCNT_TILER_EN = 0xFFFFFFFF, then PRFCNT_CONFIG =
     (AS << 4) | (counter set << 8) | 1 (manual). The counter-set field is written on v9 (Linux treats every ID of 0x1000 and above
     as Bifrost-style).
  3. Dump: write PRFCNT_BASE_LO/HI = the buffer's GPU address (written before every sample), clear GPU IRQ bits 16 and 17, write
     GPU_COMMAND = PERFCNT_SAMPLE (4) and wait for PERFCNT_SAMPLE_COMPLETED; if the selected coherency is not ACE, then write
     CLEAN_CACHES (7) and wait for CLEAN_CACHES_COMPLETED before reading. Timeout 1 s.
  4. Disable: PRFCNT_CONFIG = 0 (mode off), all four enables 0, release the cycle counter and the address space.
  5. A GPU reset during a session re-enables the counters afterwards (7.6); the sample in flight is reported as interrupted.
- Dump layout: blocks of 64 counters x 4 bytes in the order job manager, tiler, one memory-system block per L2 slice, then one block
  per shader core index 0 .. core ID range - 1 (absent cores leave a zero block). Mesa's sample layout follows this order. Counter
  meanings per block are in [MaliValhallJm.Counters.md](MaliValhallJm.Counters.md).
- Block header and enable bits (kbase `hwcnt/mali_kbase_hwcnt_gpu.h`, `mali_kbase_hwcnt_gpu.c`; the layout kbase calls v5, used by
  all JM GPUs from Midgard on): each 64-entry block starts with 4 header entries followed by 60 counters. Header entry 2 holds the
  block's enable mask, in the same format as the PRFCNT_*_EN registers (kbase records it as the block's enable-mask offset in both
  its JM and CSF back ends, reads it from hardware samples on CSF, and overwrites it with the client's own enable mask before a dump
  buffer is handed to user space). Bit k of a PRFCNT_*_EN register enables the group of four entries 4k..4k+3 (kbase converts its
  per-entry enable maps to and from the registers that way), so bit 0 covers the header group and bit 1 the first counter group.
  kbase gives no meaning to header entries 0, 1 and 3, and Arm's counter layout files in Mesa (`src/panfrost/perf/database/hardwarelayout/Mali-G77.xml`, `Mali-G78.xml`) start at index 4; Mesa itself
  overwrites entries 0 and 1 with a timestamp of its own.

### 15.6 Thermal

No thermal sensor or throttling in the GPU; thermal limits are applied by the SoC through devfreq cooling.

### 15.7 Protected mode

Linux panfrost does not use protected mode. kbase (`backend/gpu/mali_kbase_jm_rb.c`, `mali_kbase_pm_driver.c`,
`mali_kbase_core_linux.c`) runs chains marked protected as follows; whether the SoC also restricts the GPU's memory accesses in this
mode is a matter for the platform's secure firmware and is not described.

Entering, before the first protected chain:

1. Wait until no chain is running or queued on any slot.
2. Disable the performance counters (they must be off in protected mode).
3. Let the shader cores and the L2 power down. If the selected coherency is ACE, wait until the L2 is fully off (READY and PWRTRANS
   clear) and then select ACE-Lite (COHERENCY_ENABLE = 0): the GPU must not take part in full coherency while protected, so that no
   protected data can be snooped out. Without ACE there is no wait.
4. Issue GPU_COMMAND = SET_PROTECTED_MODE (9), unless a platform callback takes over the transition. GPU_STATUS bit 7 reads 1 while
   protected mode is active. The L2 and cores power on again through the normal sequence when the protected chain is submitted.
   (Only the Bifrost erratum TGOX_R1_1234 needs the L2 powered before the command; no v9 part has it.)
5. Submit the protected chains with JS_CONFIG bit 15 (DISABLE_DESCRIPTOR_WR_BK) set.

Leaving, before the next normal chain:

1. Wait until the protected chains have finished; power the L2 off.
2. Reset the GPU (soft reset with the hard-reset fallback, 7.3); this is the only way out of protected mode. GPU_STATUS bit 7 must
   read 0 afterwards (kbase warns otherwise).
3. Reprogram the configuration registers and coherency as after any reset, then re-enable the performance counters.

PROTECTED_DEBUG_MODE (all v9 parts): a fault that happens in protected mode reports its address only if GPU_STATUS bit 8 (debug
enabled) is set; otherwise the fault registers carry no usable address, and kbase reports a protected-mode fault without it.

## 16. Quirks and workarounds

Feature set of G57 and G68 (all revisions): JOBCHAIN_DISAMBIGUATION, PWRON_DURING_PWROFF_TRANS, XAFFINITY, FLUSH_REDUCTION,
PROTECTED_MODE, PROTECTED_DEBUG_MODE, COHERENCY_REG, AARCH64_MMU, IDVS_GROUP_SIZE, CLEAN_ONLY_SAFE. Not present: TLS_HASHING,
THREAD_GROUP_SPLIT. kbase's feature lists (`mali_base_hwconfig_features.h`) give every v9 part FLUSH_REDUCTION, PROTECTED_DEBUG_MODE,
IDVS_GROUP_SIZE, CLEAN_ONLY_SAFE and FLUSH_INV_SHADER_OTHER, and G78, G68 and G78AE additionally L2_CONFIG (5.1).

Erratum sets per product and revision (kbase `mali_base_hwconfig_issues.h`; Linux panfrost lists only G57 and G68, with fewer
entries):

| Erratum | G77 r0p0, r0p1 | G77 r0p2 | G57 r0p0 | G57 r0p1 | G78 r0p0 | G78 r0p1, r1p0, r1p1 | G68 r1p0 | G68 r1p1 | G78AE r0p0..r0p2 |
|---------|:-:|:-:|:-:|:-:|:-:|:-:|:-:|:-:|:-:|
| 9435 | x | x | x | x | x | x | x | x | x |
| TTRX_2968_TTRX_3162 | x | x | x | x | x | x | x | x | x |
| TTRX_921 | x | x | x | x | x | x | x | x | x |
| TTRX_3076 | x | x | x | x | | | | | |
| GPU2017_1336 | x | x | x | x | | | | | |
| TTRX_3485 | x | | x | | x | | x | | |
| KRAKEHW_2151 | x | x | x | x | x | x | x | x | |
| KRAKEHW_2321 | | | | | x | x | x | x | x |
| TSIX_2033, TTRX_1337, TTRX_3414, TTRX_3083, TTRX_3470, TTRX_3464, TITANHW_2710, GPU2022PRO_148, TITANHW_2938 | x | x | x | x | x | x | x | x | x |

kbase's revision tables also list extra status values: G77 r0p0 status 3 and r0p1 status 1, G57 r0p0 status 3..5 and r0p1 status
1, G78 r0p0 status 3, G78AE r0p0 status 1 and 2, each with the set of its revision. A version that is not in the table gets the set
of the highest listed version below it; in Arm's customer builds that fallback is taken only when major and minor revision match,
and with no match at all kbase refuses the GPU as unknown. So a G78 r1p1 gets the (identical) r1p0 set in development builds and is
refused by customer builds of this release. The errata in the last row and KRAKEHW_2151/2321 have no action in the JM driver (TITANHW_2938 is handled only
on CSF parts with GPU sleep); they are listed so that a driver can report them.

| Erratum / feature | Chips | Condition | Workaround |
|-------------------|-------|-----------|------------|
| HW_ISSUE_9435 | all | always | Long-running compute jobs: kbase runs its soft-stop scheduling timer only when at least two compute contexts, or at least one non-compute context, are active, so a single compute context is never soft-stopped by the timer. Its note explains that otherwise the timeouts would have to be four times longer to pass OpenCL conformance. Linux panfrost has no action |
| TTRX_921 | all v9 | always | Before any shader core powers down, clean and invalidate the L2 (GPU_COMMAND 8) and wait for CLEAN_CACHES_COMPLETED (kbase power state machine). Linux panfrost has no action |
| GPU2017_1336 (Arm erratum 1485982) | G77, G57 | all revisions | The L2 must not power down at full GPU clock. kbase's default workaround keeps the L2 powered whenever the GPU is on (it goes off only for a GPU power-down or reset), which on platforms with full ACE coherency rules out protected mode. The alternative (Kconfig option) lowers the GPU clock before each L2 power-down, to the frequency named by the device-tree property `opp-mali-errata-1485982` in the OPP table, or else the lowest OPP, and restores it afterwards |
| TTRX_2968_TTRX_3162 | all v9 | all revisions | Set SHADER_CONFIG bit 29 (VAR_ALGORITHM) at power on |
| TTRX_3076 | G77, G57 | all revisions | A JOB_BUS_FAULT (for example from an occlusion-query write) can hang later fragment jobs: reset the GPU after any JOB_BUS_FAULT |
| TTRX_3485 | G77 r0p0/r0p1, G57 r0p0, G78 r0p0, G68 r1p0 | those revisions | Run the dummy job from Arm's workaround blob whenever shader cores power on (section 8). Linux lists the erratum but does not implement it |
| IDVS_GROUP_SIZE | all v9 | feature present | Write JM_CONFIG = 0xF << 16 (Linux: a plain write; kbase: read-modify-write, size from the device tree) |
| L2_MMU_CONFIG limits | all v9 | always | kbase clears the product's outstanding-read and -write limit fields (5.1); Linux panfrost writes nothing for v9 |
| TILER_CONFIG | all | always | Read TILER_CONFIG and write it back with the quirk bits (none on v9) |
| MT8188 ID | MT8188 | GPU_ID 0x9093 | Matches the MT8192 entry after masking |
| MediaTek page tables | MT8188, MT8192, MT8370 | always | Use the AArch64 page-table format instead of Mali LPAE |
| Fixed-function blend RGB1 | all | component order RGB1 | Program RGBA in the blend conversion |
| Effective tile size | v9 | always | Never exceed 16 x 16 pixels per tile |

## 17. Kernel-to-user interface

The Linux panfrost driver exposes these ioctls (DRM command base + number):

| Number | Ioctl | Argument | Notes |
|-------:|-------|----------|-------|
| 0x00 | SUBMIT | jc (first job address), in_syncs pointer and count, out_sync, bo_handles pointer and count, requirements (1 FS = fragment slot, 2 CYCLE_COUNT), jm_ctx_handle, pad | One chain per call |
| 0x01 | WAIT_BO | handle, pad, timeout_ns (absolute, signed) | Waits for all fences on the BO |
| 0x02 | CREATE_BO | size, flags (1 NOEXEC, 2 HEAP, 4 WB_MMAP), out handle, pad, out GPU offset | HEAP requires NOEXEC |
| 0x03 | MMAP_BO | handle, flags (must be 0), out offset | Offset for mmap on the DRM file |
| 0x04 | GET_PARAM | param, pad, out value | Table below |
| 0x05 | GET_BO_OFFSET | handle, pad, out GPU VA | |
| 0x06 | PERFCNT_ENABLE | enable, counter set | Needs the `unstable_ioctls` module parameter |
| 0x07 | PERFCNT_DUMP | buffer pointer, out state (bit 0 session dead, bit 1 interrupted by reset), pad | Same |
| 0x08 | MADVISE | handle, madv (0 WILLNEED, 1 DONTNEED), out retained | Purgeable BOs |
| 0x09 | SET_LABEL_BO | handle, pad, label pointer (max 4096 bytes, NULL clears) | Debug name |
| 0x0A | JM_CTX_CREATE | out handle, priority (0 low, 1 medium, 2 high; high needs CAP_SYS_NICE or DRM master) | Up to 64 per file; handle 0 is the default context |
| 0x0B | JM_CTX_DESTROY | handle, pad | Stops the context's jobs |
| 0x0C | SYNC_BO | ops pointer, op count, pad; each op: handle, type (0 flush, 1 flush and invalidate CPU caches), offset, size | For WB-mapped BOs on non-coherent systems |
| 0x0D | QUERY_BO_INFO | handle, out extra flags (bit 0 imported), out create flags, pad | |

GET_PARAM values, in order from 0: PROD_ID, REVISION, SHADER_PRESENT, TILER_PRESENT, L2_PRESENT, STACK_PRESENT, AS_PRESENT,
JS_PRESENT, L2_FEATURES, CORE_FEATURES, TILER_FEATURES, MEM_FEATURES, MMU_FEATURES, THREAD_FEATURES, MAX_THREADS,
THREAD_MAX_WORKGROUP_SZ, THREAD_MAX_BARRIER_SZ, COHERENCY_FEATURES, TEXTURE_FEATURES0..3, JS_FEATURES0..15, NR_CORE_GROUPS,
THREAD_TLS_ALLOC, AFBC_FEATURES, SYSTEM_TIMESTAMP, SYSTEM_TIMESTAMP_FREQUENCY, ALLOWED_JM_CTX_PRIORITIES, SELECTED_COHERENCY.

Core dumps (devcoredump after a hang) start with the magic 0x464E4150 ("PANF"), version 1.0, followed by typed sections: registers
(offset/value pairs), the BO map, BO contents and a trailer.

## 18. Implementation checklist

1. **Probe**: map MMIO, enable clocks/resets/regulators/power domains, read GPU_ID and match the model. Test: the IDs and FEATURES
   values print and match Mesa's expectations (core count, L2 slices).
2. **Reset and power**: soft reset with the hard-reset fallback, quirks, COHERENCY_ENABLE after every reset, L2/shader/tiler power on
   and off, the TTRX_921 L2 flush before shader power-down and the GPU2017_1336 L2 rule on G77/G57 (section 16). Test: READY equals
   PRESENT; PWRTRANS returns to 0 on power off; a second reset works.
3. **Interrupts**: three handlers, masks as in 7.3. Test: CLEAN_CACHES completes through the interrupt.
4. **MMU**: page-table allocator in the Mali LPAE format (and AArch64 for MediaTek), AS assignment with LRU stealing, lock/flush
   sequences. Test: map a buffer, run a write-value job that stores to it, read the value back; unmap and check that a job faults with
   a translation fault and the AS recovers.
5. **Job slots**: submission through the NEXT registers, completion, error handling, chain flags. Test: a null job chain and a
   write-value chain on JS1; a deliberately bad job pointer reports JOB_READ_FAULT and the next job still runs.
6. **Timeouts and reset**: soft stop, full reset, resubmit. Test: an endless compute shader is stopped and the GPU keeps working.
7. **Heap growth**: heap buffers grown in 2 MiB steps on translation faults. Test: a draw with many primitives grows the heap.
8. **Compute**: resource table, shader program, local storage, compute job. Test: a shader that writes its global invocation ID to an
   SSBO; then shared memory and barriers; then a shader with spilling (TLS).
9. **Fragment-only clear**: framebuffer descriptor with a clear colour, fragment job. Test: the render target holds the clear value;
   then tiled and AFBC targets.
10. **Malloc IDVS draw**: tiler heap and context, position/varying shaders, draw record, blend, fragment job. Test: one triangle;
    then indexed, instanced (POT and NPOT divisors), points with point size, lines; depth/stencil; MSAA 4x.
11. **Textures**: linear, U-interleaved, AFBC, compressed formats (checking TEXTURE_FEATURES), cube and array, mipmaps.
12. **Frame shaders**: colour and depth preload through pre-frame DCDs.
13. **Power management and counters**: runtime suspend/resume under load, devfreq, cycle counter, performance-counter dumps.
14. **Conformance**: run dEQP/CTS through the Mesa driver on top of the new kernel driver.

## 19. Open gaps

Searched for every entry below: Linux panfrost and tyr (mainline 7.4-rc7), Mesa (Gallium panfrost, PanVK, genxml v9.xml, the
compiler, the perf database), Arm's kbase driver (g29p1 JM build in rockchip-linux, including its software GPU model, its arbiter
glue and its platform files), the older Midgard kbase and the Valhall (CSF) kbase in the same tree, linux-firmware (`arm/mali/`),
the Linux device-tree bindings, and Arm's public product pages for G77/G78. Display, video and engine sections do not apply (12, 13);
section 8 covers the only firmware blob. Each remaining gap is classified below.

**Not needed by a driver** (the hardware has the detail, but a driver works without it; the document says what to do instead):

- **GPU_ID arch_rev of G77, G78, G68 and G78AE silicon.** kbase and Linux both match a product without this nibble (section 1),
  and kbase's software model uses different values (8, 4), so it is not fixed per product. Needed only for printing.
- **PWR_OVERRIDE0/1 field layout.** No v9 integration in any source writes these registers; the only known write is a vendor value
  for Amlogic Midgard/Bifrost parts (5.1). Leave them at their reset value.
- **What JS_XAFFINITY bits 0 and 16 change when written.** No driver writes JS_XAFFINITY_NEXT; the reset value enables the tiler
  for every chain, which is all a driver needs (5.2).
- **JM_CONFIG bits 2..8 on v9.** The bits mean throttle control on Midgard and a coherency-features override on tMIx, and bit 8 is
  MANUAL_POWER_CONTROL in kbase; no driver writes bits 2..7 on v9 (5.1). Leave them as read after reset.
- **COHERENCY_ENABLE reset value.** Every reset is followed by a write of the selected protocol (7.2), so the reset value never
  matters to a driver that follows this document.
- **Performance-counter header entries 0, 1 and 3.** Neither kbase nor Mesa interprets them (Mesa overwrites 0 and 1 with its own
  timestamp); counters start at entry 4 (15.5).
- **Which caches FLUSH_INV_SHADER_OTHER leaves alone.** kbase uses it only where it would otherwise use a full clean-and-invalidate
  between contexts (15.4); a driver that always uses START_FLUSH = 3 never needs it.
- **Indexed vertex job (type 10) layout on v9.** v9.xml defines no v9 layout and no v9 driver emits it; the malloc vertex job covers
  every draw (11.5).
- **GPU_FAULT_STATUS bits 10..15 on JM parts.** tyr defines them for CSF parts only; JM drivers decode [7:0], [9:8] and [31:16] and
  read the address registers regardless (14).
- **Encoding of non-zero L2_MMU_CONFIG limit values on v9.** kbase only ever writes 0 into the v9 fields (5.1); a driver does the
  same.

**No public source:**

- **Contents of the TTRX_3485 workaround blob** (`valhall-1691526.wa`): its file format and how the driver runs it are known
  (section 8), but the job chain inside is Arm's, distributed only with Arm's driver releases, and not in linux-firmware. Affects
  G77 r0p0/r0p1, G57 r0p0, G78 r0p0 and G68 r1p0 only; kbase refuses to probe those parts without it.
- **Partition-manager message protocol (G78AE).** Register offsets and interrupt bits are known (5.1); the message format lives in
  Arm's separate arbiter module, which is not public. Not needed when one driver owns the whole GPU.

**Needs a hardware test** (behaviour is recorded from a source, see the list below): the THREAD_FEATURES layout on v9 silicon (5.1:
kbase's JM layout versus Mesa's CSF-style reading), the hierarchy-mask level sizes (11.9, Mesa's reading only), and the items in the
list below.

### Needs a hardware test

Behaviour a source documents, but which has not been seen on a v9 chip by this project (nothing in this document has been tested on
real hardware):

1. GPU_ID of a G77, G78 or G68 board: read GPU_ID and compare with section 1 (expected arch_minor 0 for G77, 2 for G78/G68;
   product_major 0, 2, 4).
2. THREAD_FEATURES on silicon: read it on a G57 or G68; bits [31:30] should read 1 (silicon) if kbase's JM layout is right, and
   [23:16] the task-queue size.
3. L2_FEATURES and TILER_FEATURES field widths (tyr's layout): check that L2_FEATURES[7:0] gives 6 (64-byte lines) and that
   TILER_FEATURES[5:0] and [4:0] agree.
4. GPU_STATUS bits 0, 1 and 4 (tyr's CSF definitions): read GPU_STATUS during a job (bit 0 set), during a power transition (bit 1)
   and with an unhandled page fault (bit 4).
5. L2_MMU_CONFIG limit fields: read the register after reset on a G57 (fields [12:7]/[17:13]) and a G68 ([10:5]/[16:12]) and confirm
   that writing 0 to them changes nothing that a job can observe.
6. Implicit unlock: lock a region, issue FLUSH_PT, then check that a job touching the region proceeds without an UNLOCK (9.3).
7. INA_BITS / OUTA_BITS widths: set INA_BITS so that only 39 VA bits are valid and check that an access above 2^39 faults.
8. Hierarchy-mask level sizes: render with only bit 0 enabled and then only bit 1 enabled, with a framebuffer of known size, and
   compare the polygon-list memory used with Mesa's bin-count formula.
9. Protected-mode entry and exit (15.7) on a board whose secure firmware allows it: GPU_STATUS bit 7 after GPU_COMMAND 9, and clear
   after the reset.
10. TTRX_3485 on a G57 r0p0 or G68 r1p0: compare stability with and without the workaround blob, if Arm's file can be obtained.
11. HW_ISSUE_9435: a single long-running compute context must not be soft-stopped by the scheduler timer; measure how long OpenCL
    conformance kernels run.
12. JS_XAFFINITY: read JS_XAFFINITY after reset (bit 8 expected set if the tiler is enabled by default, 5.2) and run a tiler-only
    chain with a shader-core affinity of 0.
