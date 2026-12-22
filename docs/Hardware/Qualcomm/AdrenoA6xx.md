# Qualcomm Adreno A6xx GPU (A610 to A690, A702)

The Adreno 6xx family is the GPU of Qualcomm Snapdragon SoCs from SDM845 (2018) to SM8350 and SC8280XP. It is a tiled
renderer with on-chip tile memory (GMEM), a microcoded command processor (SQE), a unified shader core (ir3 ISA), a
GPU management unit (GMU) that owns power and clocks, and a per-process GPU MMU through the SoC's Arm SMMU. This
document describes what a driver must do to bring the GPU up, run command streams on it and lay out the memory that
the hardware reads and writes. Shared subsystems have their own documents:

- [AdrenoGmu.md](AdrenoGmu.md): the GMU (and RGMU / GMU-wrapper parts), HFI, power states, OOB votes, IFPC, DCVS.
- [AdrenoCommandStream.md](AdrenoCommandStream.md): PM4 type-4 and type-7 packets, opcodes and packet payloads.
- [Ir3ShaderIsa.md](Ir3ShaderIsa.md): the shader instruction set and shader state.
- [DisplayMdpDpu.md](DisplayMdpDpu.md): the display controller (separate block; the GPU has no display output).
- [AdrenoA5xx.md](AdrenoA5xx.md), [AdrenoA7xx.md](AdrenoA7xx.md), [AdrenoA8xx.md](AdrenoA8xx.md): the neighbouring
  generations. A7xx keeps most of the A6xx register map and adds a second command pipe (BV) and a hardware
  preemption path that the kernel enables.

Generated companion files (tables produced by scripts from the reference sources):

- [AdrenoA6xx.Registers.md](AdrenoA6xx.Registers.md): every A6xx register in the GPU space, CX_MISC, CX_DBGC and PDC
  with offset, width, usage tag and fields.
- [AdrenoA6xx.CpAndDescriptors.md](AdrenoA6xx.CpAndDescriptors.md): SQE-internal register spaces, the texture,
  sampler and UBO descriptor layouts, all enums used by register fields, and the performance-counter selectors.
- [AdrenoA6xx.Tables.md](AdrenoA6xx.Tables.md): per-chip clock-gating tables, CP protect tables, the user-mode
  device table (GMEM size, CCUs, tile alignment, magic registers), UBWC parameters per SoC, crash-dump and
  debug-bus lists.
- [AdrenoA6xx.Formats.md](AdrenoA6xx.Formats.md): hardware format codes and the API-format to hardware-format table.
- [AdrenoA6xx.Kgsl.md](AdrenoA6xx.Kgsl.md): Qualcomm's downstream KGSL driver tables (core table with A616, A620 and
  A662, feature flags, hang-detect and FIFO values, GBIF/VBIF lists) and their differences from Linux in the HWCG and
  CP protect tables.

## 1. Scope and identification

### 1.1 Chip identification

The GPU has no PCI identity. The device tree node names the chip:

- `compatible = "qcom,adreno-XYZ.W", "qcom,adreno"`: chip id = `(X << 24) | (Y << 16) | (Z << 8) | W` where X, Y,
  Z are the hundreds, tens and units digits of the model number and W is the patch level. `qcom,adreno-630.2` gives
  0x06030002.
- `compatible = "qcom,adreno-HHHHHHHH"`: the chip id written directly in hex (used for parts whose id does not
  follow the digit rule, for example `qcom,adreno-07000200` for A702).
- Legacy trees carry a `qcom,chipid` property instead.

The chip id is not readable from a GPU register on A6xx (the register database has no ID register in the A6XX
domain). A driver must take it from firmware tables: the device tree, or the ACPI tables of Windows-on-Arm laptops.
No reference source describes the ACPI form (see section 19).

Some chip ids are shared between different SoC integrations; the kernel then also matches the machine
compatible string (`qcom,sm7150`, `qcom,sm4350`, `qcom,sm6375`) and uses the first entry whose machine matches,
falling back to the entry with no machine.

### 1.2 Generations and members

The kernel groups A6xx parts into four families, which decide many init values:

| Family | Members | Typical SoC |
|---|---|---|
| GEN1 ("a630 family") | A610, A612, A615, A618, A619, A630, and A702/A704 (see below) | SM6115, SM6150, SDM670, SC7180, SM6350, SDM845 |
| GEN2 ("a640 family") | A640, A680 | SM8150, SC8180X |
| GEN3 ("a650 family") | A621, A623, A650 | SAR2130P, QCS8300, SM8250 |
| GEN4 ("a660 family"; also counted in the a650 family) | A635 (7c+ Gen 3), A660, A663, A690 | SC7280/QCM6490, SM8350, SA8775P, SC8280XP |

A702 and A704 (chip ids 0x07000200, 0x07000400) are A6xx-class parts with an A7xx-style id; both the kernel and
Mesa treat them as A6xx GEN1. They share one kernel catalog entry, and the kernel's "is A702" test compares the
first chip id of the matched catalog entry (0x07000200), not the chip id read from the device tree, so an A704
takes every A702-specific branch too (HWCG values, memory-pool size, CP_CHICKEN_DBG, hang mask, UCHE GMEM range,
microcode check). In this document "A702" therefore means A702 and A704 alike. Mesa uses one device-table entry
for both as well.

The kernel's catalog (Linux `a6xx_catalog.c`):

| GPU | Chip id(s) | Family | revn | SQE firmware | GMU firmware | GMEM | Kernel quirks | Zap image | gmu_cgc_mode | prim_fifo_threshold |
|---|---|---|---|---|---|---|---|---|---|---|
| A610 | 0x06010000 | GEN1 | 610 | a630_sqe.fw | none (GMU wrapper) | 128 KiB + 4 KiB | 4GB_VA | a610_zap.mdt | 0x00020202 | 0x00080000 |
| A612 | 0x06010200 | GEN1 | - | a630_sqe.fw | a612_rgmu.bin (RGMU, wrapper-style driver) | 128 KiB + 4 KiB | - | - | 0x00000022 | 0x00080000 |
| A615 | 0x06010500 | GEN1 | 615 | a630_sqe.fw | a630_gmu.bin | 512 KiB | 4GB_VA | a615_zap.mdt | 0x00000222 | 0x00018000 |
| A618 (SM7150) | 0x06010800 | GEN1 | - | a630_sqe.fw | a630_gmu.bin | 512 KiB | CACHED_COHERENT, 4GB_VA | a615_zap.mbn | 0x00000222 | 0x00180000 |
| A618 | 0x06010800 | GEN1 | 618 | a630_sqe.fw | a630_gmu.bin | 512 KiB | CACHED_COHERENT, 4GB_VA | - | 0x00000222 (no HWCG table) | 0x00180000 |
| A619 (SM4350) | 0x06010900 | GEN1 | 619 | a630_sqe.fw | a619_gmu.bin | 512 KiB | 4GB_VA | a615_zap.mdt | 0x00000222 | 0x00018000 |
| A619 (SM6375) | 0x06010901 | GEN1 | 619 | a630_sqe.fw | a619_gmu.bin | 512 KiB | 4GB_VA | a615_zap.mdt | 0x00000222 | 0x00018000 |
| A619 | 0x06010900 | GEN1 | 619 | a630_sqe.fw | a619_gmu.bin | 512 KiB | CACHED_COHERENT, 4GB_VA | a615_zap.mdt | 0x00000222 | 0x00018000 |
| A621 | 0x06020100 | GEN3 | - | a650_sqe.fw | a621_gmu.bin | 512 KiB | CACHED_COHERENT, HW_APRIV | a620_zap.mbn | 0x00020200 | 0x00010000 |
| A623 | 0x06020300 | GEN3 | - | a650_sqe.fw | a623_gmu.bin | 512 KiB | CACHED_COHERENT, HW_APRIV | - | 0x00020200 | 0x00010000 |
| A630 | 0x06030001, 0x06030002 | GEN1 | 630 | a630_sqe.fw | a630_gmu.bin | 1 MiB | CACHED_COHERENT, 4GB_VA | a630_zap.mdt | 0x00020202 | 0x00180000 |
| A640 | 0x06040001 | GEN2 | 640 | a630_sqe.fw | a640_gmu.bin | 1 MiB | CACHED_COHERENT, 4GB_VA | a640_zap.mdt | 0x00020202 | 0x00180000 |
| A650 | 0x06050002 | GEN3 | 650 | a650_sqe.fw | a650_gmu.bin | 1 MiB + 128 KiB | CACHED_COHERENT, HW_APRIV | a650_zap.mdt | 0x00020202 | 0x00300200 |
| A660 | 0x06060001 | GEN4 | 660 | a660_sqe.fw | a660_gmu.bin | 1.5 MiB | CACHED_COHERENT, HW_APRIV | a660_zap.mdt | 0x00020000 | 0x00300200 |
| A663 | 0x06060300 | GEN4 | - | a660_sqe.fw | a663_gmu.bin | 1.5 MiB | CACHED_COHERENT, HW_APRIV | - | 0x00020200 | 0x00300200 |
| A635 (7c+ Gen 3) | 0x06030500 | GEN4 | - | a660_sqe.fw | a660_gmu.bin | 512 KiB | CACHED_COHERENT, HW_APRIV | a660_zap.mbn | 0x00020202 | 0x00200200 |
| A680 | 0x06080001 | GEN2 | 680 | a630_sqe.fw | a640_gmu.bin | 2 MiB | CACHED_COHERENT, 4GB_VA | a640_zap.mdt | 0x00020202 | 0x00200200 |
| A690 | 0x06090000 | GEN4 | - | a660_sqe.fw | a660_gmu.bin | 4 MiB | CACHED_COHERENT, HW_APRIV | a690_zap.mdt | 0x00020200 | 0x00800200 |
| A702 / A704 | 0x07000200, 0x07000400 | GEN1 | - | a702_sqe.fw | none (GMU wrapper) | 128 KiB | HW_APRIV | a702_zap.mbn | 0x00020202 | 0x0000c000 |

Cells marked "-" are not set by the catalog; an entry with no zap image name still loads a zap shader if the
device tree's `zap-shader` node gives a `firmware-name`. A610, A612 and A702 use the GMU-wrapper code paths (A612
with its RGMU). The A623 entry also carries a bus-bandwidth BCM list for the GMU (SH0 bus width 16, MC0 bus width
4, ACV fixed with perfmode bit 3); see AdrenoGmu.md. The kernel lets the GPU clamp to its idle frequency only on
A618 (revn 618) and A635 (0x06030500), where this is known not to cause power-supply problems. Where two rows
share a chip id, the row with a matching machine compatible wins, else the row with no machine. The A619 rows on
SM4350 and SM6375 are the "holi" GMU-wrapper integrations only if their device tree points `qcom,gmu` at a wrapper node. Speed-bin tables (fuse value to OPP bin):

| GPU | Fuse value -> speed bin |
|---|---|
| A610 | 0->0, 206->1, 200->2, 157->3, 127->4 |
| A615 | 0->0, 90->0, 105->1, 146->2, 163->3 |
| A618 (SM7150) | 0->0, 128->1, 146->2, 167->3, 172->4 |
| A618 | 0->0, 169->1, 174->2 |
| A619 (SM4350) | 0->0, 138->1, 92->2 |
| A619 (SM6375) | 0->0, 190->1, 177->2 |
| A619 | 0->0, 120->4, 138->3, 169->2, 180->1 |
| A621 | 0->0, 137->1 |
| A623 | 0->0, 185->0, 127->1 |
| A640 | 0->0, 1->1 |
| A650 | 0->0, 1->1, 2->3, 3->2 |
| A663 | 0->0, 169->0, 113->1 |
| A635 | 0->0, 117->0, 129->4, 172->2, 190->1 |
| A702 | 0->0, 236->1, 178->2, 142->3 |

Parts that the Linux catalog lacks but Qualcomm's KGSL driver supports (KGSL `adreno-gpulist.h`; full rows in
AdrenoA6xx.Kgsl.md section 1):

| GPU (Mesa name) | Chip id | Family | SQE | GMU firmware | Zap | GMEM | HBB | Notes (KGSL) |
|---|---|---|---|---|---|---|---|---|
| A616 | 6.1.6.x (0x060106xx) | GEN1 | a630_sqe.fw | a630_gmu.bin (min 1.3) | a615_zap.mdt | 512 KiB | 14 | Uses every A615 table (a615 HWCG, a615 GBIF, a630 protect); KGSL counts it in the a615 family. |
| A620 | 6.2.0.x | GEN3 | a650_sqe.fw | a650_gmu.bin (min 2.0) | a620_zap.mdt | 512 KiB | 14 | a620 HWCG and protect tables (the ones Linux uses for A621/A623), APRIV, ACD; prim_fifo 0x00010000. |
| A662 (Mesa "FD644", chip id 0x06060201) | any, matched by compatible `qcom,adreno-gpu-a662` | GEN4 | a660_sqe.fw | a662_gmu.bin | a662_zap.mdt | 1.5 MiB | 15 | a660 tables; BCL and ACD; GBIF_CX_CONFIG fix-up (section 7.6). Mesa's device table notes that KGSL calls FD644 "A662". |

KGSL has no entries for A605, A608 or A613, and none of their firmware is in linux-firmware; Mesa groups A605 with
A610 and A608/A613 with A612 (GEN1 "low" parts, 128 + 4 KiB GMEM), which is the only information about them (see
section 19). On SoCs whose memory is DDR4 (KGSL reads the DDR type 7 from the flattened device tree), KGSL lowers
the HBB to 14 on A635, A662 and A660-shima and to 15 on A650 and A660; Linux takes HBB from its per-SoC UBWC table
instead (section 7.5).

### 1.3 Kernel quirk bits

| Bit | Name | Meaning |
|---|---|---|
| 0 | TWO_PASS_USE_WFI | (A5xx-era flag, not used on A6xx) |
| 1 | FAULT_DETECT_MASK | (A5xx-era flag) |
| 2 | LMLOADKILL_DISABLE | (A5xx-era flag) |
| 3 | HAS_HW_APRIV | CP_APRIV_CNTL exists: the ring buffer, its read-pointer write-back and the crash dumper run with privileged memory access, so the kernel can put the read-pointer shadow in a privileged buffer without CP_WHERE_AM_I. |
| 4 | HAS_CACHED_COHERENT | The SoC is IO-coherent for the GPU: cached-coherent buffer objects are allowed. |
| 5 | PREEMPTION | Ring preemption may be enabled. No A6xx catalog entry sets it. |
| 6 | 4GB_VA | The per-process GPU address space is limited to 4 GiB (VA start 0x100000000, size 4 GiB). |
| 7 | IFPC | Inter-frame power collapse (GMU feature; see AdrenoGmu.md). Not set on A6xx entries. |
| 8 | SOFTFUSE | Speed bin read from CX_MISC_SW_FUSE_FREQ_LIMIT_STATUS (A8xx only). |

## 2. Sources

All facts come from these files; nothing was measured on hardware.

- Linux 7.4-rc7 (commit 21eda3ea): `drivers/gpu/drm/msm/adreno/a6xx_gpu.c`, `a6xx_gpu.h`, `a6xx_catalog.c`,
  `a6xx_preempt.c`, `a6xx_gpu_state.c`, `a6xx_gpu_state.h`, `adreno_gpu.c`, `adreno_gpu.h`, `adreno_device.c`,
  `a6xx_gmu.c` (only the parts touching GPU registers), `drivers/soc/qcom/ubwc_config.c`,
  `include/linux/soc/qcom/ubwc.h`, `include/uapi/drm/msm_drm.h`, `drivers/gpu/drm/msm/msm_ringbuffer.h`,
  `msm_gpu.h`, and the device trees `arch/arm64/boot/dts/qcom/{sdm845,sm6115,sm8250,sm8350,sc8280xp,sm6350,
  agatti,kodiak,lemans,monaco,talos}.dtsi`.
- Mesa 27.0.0-devel (commit 3a97c266): register database `src/freedreno/registers/adreno/{a6xx.xml,
  a6xx_enums.xml, a6xx_descriptors.xml, a6xx_gmu.xml, a6xx_perfcntrs.xml, adreno_common.xml, adreno_pm4.xml,
  adreno_control_regs.xml, adreno_pipe_regs.xml}`; device table `src/freedreno/common/freedreno_devices.py`,
  `freedreno_dev_info.py/.h`, `freedreno_gpu_event.h`, `freedreno_lrz.h`, `fd6_gmem_cache.h`, `freedreno_ubwc.h`;
  layout library `src/freedreno/fdl/{fd6_layout.c, fd6_tiled_memcpy.cc, fd6_view.cc, fd6_format_table.c,
  freedreno_lrz_layout.h/.c}`; Gallium driver `src/gallium/drivers/freedreno/a6xx/{fd6_gmem.cc, fd6_emit.cc,
  fd6_emit.h, fd6_barrier.cc, fd6_blitter.cc, fd6_compute.cc}`, `freedreno_gmem.c`; Vulkan driver
  `src/freedreno/vulkan/tu_lrz.cc`, `tu_pass.cc` (GMEM layouts), `tu_clear_blit.cc` (2D-engine quirks, CCU-avoiding
  layout choice), `tu_device.cc`; also `src/freedreno/fdl/freedreno_layout.h`, `freedreno_lrz_layout.c`,
  `src/gallium/drivers/freedreno/a6xx/fd6_screen.cc`, `fd6_blitter.cc`, `src/freedreno/common/fd6_gmem_cache.h`, and
  Linux `drivers/gpu/drm/msm/adreno/a6xx_gpu_state.c`, `drivers/gpu/drm/msm/msm_gpu.h` (ring constants, priorities).
- Later passes also read: Mesa `src/freedreno/common/freedreno_dev_info.h` (quirk descriptions),
  `src/freedreno/vulkan/tu_cmd_buffer.cc`, `tu_pipeline.cc`, `tu_descriptor_set.cc`, `src/freedreno/fdl/fd6_view.cc`,
  `freedreno_layout.h`, `src/gallium/drivers/freedreno/a6xx/fd6_draw.cc`, `fd6_zsa.cc`, `src/freedreno/qrisc/README.rst`,
  `util.h`, `disasm.c` (SQE microcode format); Linux `drivers/firmware/qcom/qcom_scm.c` / `qcom_scm.h` (aperture call),
  `drivers/iommu/arm/arm-smmu/arm-smmu-qcom.c` (Adreno SMMU integration), `a6xx_gmu.c` and the `sm6115.dtsi` /
  `agatti.dtsi` GMU-wrapper nodes.
- **Qualcomm KGSL** (downstream, not mainline): `reference/qcom-graphics-kernel`, commit 25f92a7d (2022-11-15):
  `adreno-gpulist.h`, `adreno_a6xx.c`, `adreno_a6xx.h`, `adreno_a6xx_ringbuffer.c`, `adreno_a6xx_preempt.c`,
  `adreno_a6xx_rgmu.c`, `adreno_a6xx_gmu.c` (reset path), `adreno_a6xx_snapshot.c`, `adreno.c`, `adreno.h`,
  `adreno_dispatch.c`, `kgsl_iommu.c`, `kgsl_util.h`, and `adreno_a5xx.c` (CP_ME_INIT bit 4 payload only). Facts from it
  are marked "(KGSL)" in the text; where KGSL and Linux differ the text gives both and says that the mainline driver
  follows Linux.
- linux-firmware `qcom/` (headers inspected only): `a630_sqe.fw`, `a650_sqe.fw`, `a660_sqe.fw`, `a702_sqe.fw`.

## 3. Hardware overview

### 3.1 Blocks

| Block | Role |
|---|---|
| CP / SQE | Command processor. Fetches the ring buffer and indirect buffers (IB1, IB2, plus draw-state "SDS" buffers), decodes PM4 packets with the SQE microcode, writes registers, sends events, handles the protect table, preemption and the crash dumper. One graphics pipe on A6xx (A660 family adds an LPAC pipe: CP_LPAC_* registers; the kernel only sizes its program FIFO). |
| RBBM | Register bus, interrupt controller (RBBM_INT_0_*), status (RBBM_STATUS*), soft reset, clock control (RBBM_CLOCK_* HWCG registers), performance-counter control and the global counters (RBBM_PERFCTR_*), secure-video trust zone (RBBM_SECVID_*). |
| VSC | Visibility stream compressor: records, per bin pipe, which draws and primitives touch which bins during the binning pass. |
| PC | Primitive control: index fetch, primitive assembly, tessellation factors, stream-out control. |
| VFD | Vertex fetch and decode. |
| HLSQ / SP | Shader sequencer and shader processors (unified VS/HS/DS/GS/FS/CS); the SP count equals the CCU count (1 to 8). |
| TPL1 | Texture pipe and L1 texture cache. |
| VPC | Varying/position cache between geometry stages and the rasterizer; stream-out. |
| GRAS | Rasterizer front end: clipping, setup (SU), scan conversion (SC), low-resolution Z (LRZ). |
| RB / CCU | Render backend: depth/stencil, blending, MSAA resolve; the CCU (colour/depth cache unit) caches render-target traffic and in GMEM mode works out of GMEM. |
| GMEM | On-chip tile memory (128 KiB to 4 MiB, section 1.2). Holds bin colour/depth data; part of it is reserved as CCU cache. |
| UCHE | Unified L2 cache in front of memory for all GPU clients except CP RB fetch. |
| A2D | The 2D/blit engine (CP_BLIT), used for copies, clears and LRZ clears. |
| GBIF / VBIF | Bus interface to the SoC NoC. A630 has the older VBIF (registers at 0x3000); every other A6xx has GBIF (0x3c00). |
| GMU | A Cortex-M3 power controller with its own firmware (RGMU on A612; none on A610/A619-holi/A702, which use a "GMU wrapper" register block and kernel-controlled clocks). |
| SMMU | The SoC Arm SMMU (MMU-500 on most parts, or Qualcomm's own) translates every GPU access; context bank 0 is used for the GPU with per-process page tables switched by the CP. |

### 3.2 Rendering model

A render pass is executed in one of two modes:

- **GMEM (tiled) mode.** The render target area is split into bins (tiles) that fit GMEM. For each bin the CP
  replays the draw commands with a window offset and scissor; colour and depth stay in GMEM; at the end of the bin
  a resolve copies GMEM to memory. With hardware binning a first pass (binning pass) runs only the position part
  of the vertex shader and writes visibility streams; later per-bin passes skip draws and primitives that are not
  visible in the bin.
- **Sysmem (direct) mode.** Rendering goes straight to memory through the CCU caches; GMEM is used only as CCU
  cache. Used for small or non-draw batches, or when GMEM layout is impossible.

Draw state is supplied mostly through CP_SET_DRAW_STATE groups (IB-like buffers of register writes evaluated per
draw, with masks saying whether a group applies to the binning pass, the GMEM pass or the sysmem pass).

## 4. Bus resources

### 4.1 Register regions

| Region (DT reg-name) | Typical address | Size | Content |
|---|---|---|---|
| `kgsl_3d0_reg_memory` | 0x03d00000 (SM8250, SM8350, SC8280XP, SM6350); 0x05000000 (SDM845); 0x05900000 (SM6115) | 0x40000 | All GPU registers (dword offsets 0x00000-0x0ffff), plus the GMU register window at dword 0x1a800 and up when accessed through the GMU node. |
| `cx_mem` | GPU base + 0x9e000 (0x03d9e000, 0x0599e000, 0x0509e000) | 0x10 to 0x1000 | CX_MISC: system-cache control (SYSTEM_CACHE_CNTL_0/1). Mapped by the kernel only when the GPU is not behind an MMU-500 (on MMU-500 parts the GBIF_SCACHE registers are used instead). |
| `cx_dbgc` | GPU base + 0x61000 (0x03d61000, 0x05961000) | 0x800 | CX debug-bus controller. Optional (crash dumps only). |
| GMU node `gmu`, `rscc`, `gmu_pdc`, `gmu_pdc_seq` | 0x03d6a000 (= GPU base + 0x6a000 = dword 0x1a800), ... | | GMU, RSC and PDC; see [AdrenoGmu.md](AdrenoGmu.md). |
| GMU-wrapper node `gmu` (A610, A702, A619-holi), compatible `qcom,adreno-gmu-wrapper` | 0x0596a000 on SM6115 and QCM2290/agatti (= GPU base + 0x6a000) | 0x30000 | Not a processor: the same always-on/CX register window that the GMU node maps (dword 0x1a800-0x267ff of the GPU space), so the GMU register offsets of AdrenoGmu.md apply unchanged. The node also carries `power-domains` cx and gx. Registers the driver uses through it are listed in section 15.2. |

All registers are 32 bits wide and accessed with aligned 32-bit loads and stores. Offsets in this document and its
companions are dword indices; the byte address is base + 4 * offset.

### 4.2 Interrupts, IOMMU, power, other properties

- One level-triggered interrupt (`interrupts`; GIC SPI 300 on SDM845/SM8250/SM8350/SC8280XP, SPI 177 on SM6115).
  The GMU has its own interrupts (see AdrenoGmu.md).
- `iommus`: one or two stream ids on the GPU SMMU (`<&adreno_smmu 0 0x401>` on SM8250,
  `<&gpu_smmu 0 0xc00>, <&gpu_smmu 1 0xc00>` on SC8280XP). When the SMMU node is `arm,mmu-500` the kernel calls
  this "have_mmu500", which changes the system-cache programming (section 9.6).
- `qcom,gmu`: phandle to the GMU node; a node with compatible `qcom,adreno-gmu-wrapper` means no GMU.
- `operating-points-v2` with `opp-supported-hw` masks; `nvmem-cells = <&gpu_speed_bin>` named `speed_bin`.
- `zap-shader` child node: `memory-region` (reserved carve-out for the zap firmware) and optional
  `firmware-name`.
- Clocks: on GMU parts the GPU node has no clocks (the GMU owns them). On GMU-wrapper parts the GPU node lists
  `core` (GX GFX3D), `iface`, `mem_iface`, `alt_mem_iface`, `gmu`, `xo` and a `power-domains` entry; the driver
  enables them itself (section 15.2).
- Interconnect paths (GPU to DDR) and, on some parts, bus-bandwidth BCMs are voted by the GMU or by the OPP layer.

## 5. Register reference

The full register list is in [AdrenoA6xx.Registers.md](AdrenoA6xx.Registers.md) (952 registers valid on A6XX).
The registers a kernel driver programs are summarised here with the values it writes; field layouts follow the
companion.

| Offset | Register | Use |
|---|---|---|
| 0x00010 / 0x00011 | RBBM_VBIF_CLIENT_QOS_CNTL / RBBM_GBIF_CLIENT_QOS_CNTL | Bus QoS; written 3 (or 0, section 7.3). |
| 0x00016 / 0x00017 | RBBM_GBIF_HALT / RBBM_GBIF_HALT_ACK | GX-side bus halt request / acknowledge (bit 0). |
| 0x00018 | RBBM_GPR0_CNTL | A619-holi bus halt (writes 0x1e0 to halt, 0 to release). |
| 0x0001c | RBBM_WAIT_FOR_GPU_IDLE_CMD | Bit 0 WAIT_GPU_IDLE. |
| 0x0001f | RBBM_INTERFACE_HANG_INT_CNTL | Hang-detect timer: bit 30 enable, low bits timeout mask. |
| 0x00037 | RBBM_INT_CLEAR_CMD | Write the status bits to clear (same layout as RBBM_INT_0_MASK). |
| 0x00038 | RBBM_INT_0_MASK | Interrupt enable (section 14). |
| 0x00043 | RBBM_SW_RESET_CMD | Bit 0: 1 = assert GPU soft reset, 0 = release. |
| 0x000ae | RBBM_CLOCK_CNTL | Global clock-gating control (section 15.4). |
| 0x00201 | RBBM_INT_0_STATUS | Pending interrupts. |
| 0x00210-0x00213 | RBBM_STATUS, STATUS1-3 | Busy bits; RBBM_STATUS3 bit 24 SMMU_STALLED_ON_FAULT. |
| 0x00215 | RBBM_VBIF_GX_RESET_STATUS | A619-holi halt status (bits [7:4] = 0xf when halted). |
| 0x00400 + 2n | RBBM_PERFCTR_CP[n] (64-bit) | CP counters; counter 0 is set to "always count" and used as the CP cycle stamp. |
| 0x00500 | RBBM_PERFCTR_CNTL | 1 = counters run. |
| 0x0050b | RBBM_PERFCTR_GPU_BUSY_MASKED | Written 0xffffffff. |
| 0x0050e / 0x0050f | RBBM_PERFCTR_SRAM_INIT_CMD / _STATUS | Reinitialise counter SRAM on context switch; status bit 0 = done. |
| 0x00534 | RBBM_NC_MODE_CNTL | UBWC macrotile mode (bit 0). |
| 0x00800 | CP_RB_BASE (64-bit) | Ring buffer GPU address. |
| 0x00802 | CP_RB_CNTL | BUFSZ [5:0] = log2(size in qwords), BLKSZ [13:8] = log2(read-pointer update block in qwords), NO_UPDATE [27] = do not write back the read pointer, RPTR_WR_EN [31] (layout from the common AXXX register). |
| 0x00804 | CP_RB_RPTR_ADDR (64-bit) | Where the CP writes the read pointer (privileged shadow). |
| 0x00806 / 0x00807 | CP_RB_RPTR / CP_RB_WPTR | Read / write pointer in dwords. |
| 0x00808 | CP_SQE_CNTL | 1 = start the SQE; 3 = halt (used before reset). |
| 0x00821 | CP_HW_FAULT | Hardware-fault detail. |
| 0x00823 | CP_INTERRUPT_STATUS | CP error sources (section 14). |
| 0x00824 | CP_PROTECT_STATUS | Bits [17:0] faulting register, bit 20 = read. |
| 0x00830 | CP_SQE_INSTR_BASE (64-bit) | SQE microcode GPU address. |
| 0x00841 | CP_CHICKEN_DBG | Chicken bits (section 7.3). |
| 0x00842 | CP_ADDR_MODE_CNTL | 1 = 64-bit addressing (one such register per block). |
| 0x00844 | CP_APRIV_CNTL | Privileged-access enables: ICACHE b0, RBFETCH b1, RBPRIVLEVEL b2, RBRPWB b3, SCRATCHWT b4, CDREAD b5, CDWRITE b6. |
| 0x0084f | CP_PROTECT_CNTL | ACCESS_PROT_EN b0, ACCESS_FAULT_ON_VIOL_EN b1, LAST_SPAN_INF_RANGE b3. |
| 0x00850 + n | CP_PROTECT[n] | 32 slots on A630-class tables, 48 on A650-class (section 7.4). |
| 0x00883 + n | CP_SCRATCH[n], n < 8 | Scratch; the kernel writes the fence seqno to CP_SCRATCH[2]. |
| 0x008a0 | CP_CONTEXT_SWITCH_CNTL | Preemption trigger: STOP b0, LEVEL [7:6], USES_GMEM b8, SKIP_SAVE_RESTORE b9. |
| 0x008a1 / 0x008a3 | CP_CONTEXT_SWITCH_SMMU_INFO / _PRIV_NON_SECURE_RESTORE_ADDR (64-bit) | Preemption record pointers. |
| 0x008c1 / 0x008c2 | CP_ROQ_THRESHOLDS_1 / _2 | ROQ (prefetch queue) thresholds. |
| 0x008c3 | CP_MEM_POOL_SIZE | CP memory pool size. |
| 0x008d0 + n | CP_PERFCTR_CP_SEL[n] | Counter selects. |
| 0x00900 / 0x00902 / 0x00903 | CP_CRASH_DUMP_SCRIPT_BASE (64) / _CNTL / _STATUS | Crash dumper (section 6.5). |
| 0x00908 / 0x00909 | CP_SQE_STAT_ADDR / _DATA | Indexed SQE status. |
| 0x00928 / 0x0092a / 0x0092b / 0x0092d | CP_IB1_BASE (64) / CP_IB1_REM_SIZE / CP_IB2_BASE (64) / CP_IB2_REM_SIZE | Current IB positions. |
| 0x00948-0x0094d | CP_ROQ_AVAIL_RB/IB1/IB2/SDS/MRB/VSD | Bits [31:16] dwords queued. |
| 0x00980 / 0x00982 | CP_ALWAYS_ON_COUNTER / CP_ALWAYS_ON_CONTEXT (64-bit) | 19.2 MHz always-on counters. |
| 0x0098d | CP_AHB_CNTL | Written 1. |
| 0x00a03 | CP_APERTURE_CNTL_CD | Cluster/context aperture for debug reads. |
| 0x00e00-0x00e3c | UCHE_* | L2 configuration (section 7.3). |
| 0x03c45 / 0x03c46 | GBIF_HALT / GBIF_HALT_ACK | Bus halt request / acknowledge (bit 0 GX clients, bit 1 all). |
| 0x03080 / 0x03081 | VBIF_XIN_HALT_CTRL0 / CTRL1 | A630 bus halt: write 0xf, wait CTRL1 [3:0] = 0xf. |
| 0x08e07 | RB_CCU_CNTL | CCU cache placement in GMEM (section 11.4). |
| 0x08e08 / 0x0ae02 / 0x0b604 / 0x00e01 | RB / SP / TPL1 _NC_MODE_CNTL, UCHE_MODE_CNTL | UBWC parameters (section 7.5). |
| 0x08e50 | RB_CONTEXT_SWITCH_GMEM_SAVE_RESTORE_ENABLE | 1 = save/restore GMEM on preemption. |
| 0x09e00 | PC_DBG_ECO_CNTL | Primitive FIFO threshold (per-chip value). |
| 0x0f400 | RBBM_SECVID_TRUST_CNTL | 0 = take the GPU out of secure mode when no zap shader exists. |
| 0x0f800-0x0f810 | RBBM_SECVID_TSB_* | Secure-video trusted buffer; zeroed at init. |

GMU-space registers used by the GPU driver (dword offsets in the same space):

| Offset | Register | Use |
|---|---|---|
| 0x1a880 | GPU_GMU_GX_SPTPRAC_CLOCK_CONTROL | SP/TP retention clock control; bit 0 toggled around HWCG programming. |
| 0x1f840 | GMU_CX_GMU_POWER_COUNTER_ENABLE | 1 = power counters run. |
| 0x1f841 | GMU_CX_GMU_POWER_COUNTER_SELECT_0 | Low byte = countable for XOCLK counter 0; written 0x20 (busy). |
| 0x1f844 / 0x1f845 | GMU_CX_GMU_POWER_COUNTER_XOCLK_0_L / _H | GPU busy cycles at 19.2 MHz. |
| 0x1f888 / 0x1f889 | GMU_ALWAYS_ON_COUNTER_L / _H | 19.2 MHz always-on counter. |
| 0x1f8c3 | GMU_GMU_PWR_COL_KEEPALIVE | 1 = keep GX powered while the CPU touches registers. |
| 0x1f8c4 | GMU_PWR_COL_PREEMPT_KEEPALIVE | Keep powered during preemption. |
| 0x23b09-0x23b0b | GPU_GMU_AO_GMU_CGC_MODE_CNTL / _DELAY_CNTL / _HYST_CNTL | GMU-side clock-gating control (section 15.4). |
| 0x23b0e | GPU_GMU_AO_GPU_CX_BUSY_MASK | Written 0xff000000. |
| 0x23b10 | GMU_AO_AHB_FENCE_CTRL | Non-zero while the AHB fence blocks CPU access. |
| 0x23b13 | GMU_AHB_FENCE_STATUS | Bit 0 / bit 1: a fenced write was dropped. |
| 0x23b15 | GMU_RBBM_INT_UNMASKED_STATUS | Raw interrupt status (debug). |

## 6. Access patterns

### 6.1 Plain access

- 32-bit reads and writes. A 64-bit register is two consecutive dwords; write LO then HI. A read of a 64-bit
  counter that may carry between halves must re-read: read HI, read LO, read HI again and retry until both HI reads
  match (this is how the GMU always-on counter is read).
- Writes are posted; read the register back when the next step depends on the write having landed (the init
  sequence reads back GBIF_HALT, RBBM_GBIF_HALT and RBBM_GPR0_CNTL after writing them, and the soft-reset write).
- On GMU parts, CPU access to GX registers only works while GX is powered. Either hold a GMU OOB vote (GPU_SET,
  see AdrenoGmu.md) or use fenced writes (6.2) for registers written in hot paths (CP_RB_WPTR, preemption
  registers).

### 6.2 Fenced writes (GMU parts)

Registers behind the GMU's AHB fence may drop a write while GX is collapsing. Procedure:

1. Write the register, then issue a full memory barrier (not a posted write).
2. Poll GMU_AHB_FENCE_STATUS every iteration, for at most 1 ms. If `status & mask` is 0 the write succeeded.
   Otherwise wait 10 us, write the register again, barrier, and keep polling. The mask is bit 0 for CP_RB_WPTR and
   bit 1 for the preemption registers.
3. If 1 ms passes, write once more and poll for another 1 ms. If that also fails, the write failed
   (-ETIMEDOUT); the first timeout alone is only logged as a delay.
4. For a 64-bit fenced register, do the procedure for the LO dword, then for the HI dword.

Parts without a GMU write the register once and stop.

### 6.3 Polls and timeouts used by the reference driver

| Wait | Register / condition | Interval | Timeout |
|---|---|---|---|
| Fenced write | GMU_AHB_FENCE_STATUS & mask == 0 | continuous (10 us after each retry) | 1 ms + 1 ms |
| IRQ entry | GMU_AO_AHB_FENCE_CTRL == 0 | 1 us | 100 us |
| GPU idle | CP_RB_RPTR == CP_RB_WPTR, GMU idle, RBBM_STATUS & ~CP_AHB_BUSY_CX_MASTER == 0, no HANG_DETECT pending | spin | 1 s |
| Bus halt ack | GBIF_HALT_ACK / RBBM_GBIF_HALT_ACK / VBIF_XIN_HALT_CTRL1 / RBBM_VBIF_GX_RESET_STATUS | busy poll | 1 s each; on timeout the reference carries on with the next step without reporting it |
| Soft reset | after RBBM_SW_RESET_CMD = 1: read back, wait 1 us; keep asserted at least 100 us | | |
| Crash dumper | CP_CRASH_DUMP_STATUS bit 1 | 100 us | 10 ms |
| Debug bus | after selecting a block/index | 1 us settle | |
| CX GDSC collapse in recovery | power-domain notifier | | 1 s |
| Preemption | CP_SW interrupt after trigger | | 10 s timer |

### 6.4 Indirect and banked access

- **Cluster registers.** Context registers exist in two banks (contexts 0 and 1). To read a cluster's registers
  directly: write CP_APERTURE_CNTL_CD = (cluster_id << 8) | (ctx << 4) | ctx, then read the register offsets.
  Cluster ids (enum a6xx_cluster): NONE 0, FE 1, SP_VS 2, PC_VS 3, GRAS 4, SP_PS 5, PS 6. For the RB registers of
  the PS cluster, first write RB_SUB_BLOCK_SEL_CNTL_CD to select the RAC (0) or RBP (9) sub-block.
- **HLSQ debug aperture.** Write HLSQ_DBG_READ_SEL (0x0d000) = (state_type + 2 * ctx) << 8; then read register R
  through HLSQ_DBG_AHB_READ_APERTURE + (R - block_base / 4), where the state types and block bases are listed in
  AdrenoA6xx.Tables.md section 5.
- **Indexed CP debug pairs.** Write an index to the ADDR register, read DATA repeatedly (auto-increment):
  CP_SQE_STAT (0x33 dwords), CP_DRAW_STATE (0x100), CP_SQE_UCODE_DBG (0x8000), CP_ROQ_DBG (size from
  CP_ROQ_THRESHOLDS_2 >> 14), CP_MEM_POOL_DBG (0x2060). Reading the memory pool needs the pool frozen: on the
  a650 family set CP_CHICKEN_DBG bit 2 for the read; on others write CP_MEM_POOL_SIZE = 0, read, then restore it
  (dword 0x2000 of the dump holds the pool size and then reads 0; substitute the saved size there).

### 6.5 Crash dumper

The CP can execute a small register-copy script, which reads registers that the CPU cannot reach directly (cluster
and HLSQ state) without halting the GPU:

1. Allocate a buffer (the kernel uses 1 MiB). The script lives at offset 0, the data area at offset 8192.
2. The script is a list of 16-byte entries (two u64):
   - write: `[value, (reg << 44) | (1 << 21) | 1]`
   - read: `[target_gpu_address, (reg << 44) | dword_count]`
   - end: `[0, 0]`
3. Write CP_CRASH_DUMP_SCRIPT_BASE = script address, CP_CRASH_DUMP_CNTL = 1.
4. Poll CP_CRASH_DUMP_STATUS bit 1 every 100 us for up to 10 ms; then write CP_CRASH_DUMP_CNTL = 0.
5. The SQE must be running and the dumper needs privileged access (CP_APRIV_CNTL CDREAD/CDWRITE on APRIV parts).

### 6.6 Debug bus

1. Program the GX DBGC (0x00600 block) once: CFG_DBGBUS_CNTLT = SEGT 0xf ([31:28]); CFG_DBGBUS_CNTLM = ENABLE 0xf
   ([27:24]); IVTL_0..3 = 0; BYTEL_0 = 0x76543210; BYTEL_1 = 0xfedcba98; MASKL_0..3 = 0. Program the CX DBGC
   (`cx_dbgc` region) the same way.
2. To read one entry: write the same value `(block << 8) | index` to CFG_DBGBUS_SEL_A, _B, _C and _D; wait 1 us;
   read CFG_DBGBUS_TRACE_BUF2 then TRACE_BUF1 (two dwords per entry).
3. Each block has 0x100 entries. Block ids and the block lists per chip are in AdrenoA6xx.Tables.md section 5.
4. A630 VBIF test bus (no GBIF): set VBIF_CLKON FORCE_ON_TESTBUS; write VBIF_TEST_BUS1_CTRL0 = 0 and
   VBIF_TEST_BUS_OUT_CTRL = 1; for the two AXI arbiters write TEST_BUS2_CTRL0 = 1 << (i + 16) and read 16 entries
   each; for the five XIN AXI ports write 1 << i and read 18 entries each; then on TEST_BUS1 for the four XIN cores
   write 1 << i and read 12 entries each. For each entry write the index to the CTRL1 register and read
   VBIF_TEST_BUS_OUT. Restore VBIF_CLKON afterwards.

## 7. Initialization

### 7.1 Order of operations

1. Read the chip id, family and per-chip tables (section 1.2, AdrenoA6xx.Tables.md).
2. Read the speed-bin fuse (`speed_bin` nvmem cell, little-endian u32). Map it through the speed-bin table; the
   OPP supported-hw mask is `1 << bin`. An unknown fuse value, or a catalog entry without a speed-bin table, falls
   back to mask `1 << 0`. When the device tree has no `speed_bin` cell at all, no supported-hw mask is set and every
   OPP is usable; any other read error aborts probe. Report 0xffff to user space when no fuse exists or it reads 0.
3. Load firmware (section 8): SQE into a GPU buffer, GMU firmware into the GMU (AdrenoGmu.md).
4. Power up: GMU parts start the GMU and wait for it (AdrenoGmu.md); GMU-wrapper parts set the OPP, enable the
   power domains and clocks (section 15.2).
5. Activate the system-cache slices (section 9.6).
6. Run the hardware init sequence (7.2) with the GMU OOB GPU_SET vote held.

### 7.2 Hardware init sequence

All writes are to the GPU register space unless marked GMU.

1. GMU parts: take the OOB GPU_SET vote (keeps GX on while the CPU programs it).
2. Release bus halts:
   - A619 without GMU ("holi"): GBIF_HALT = 0 and read it back; RBBM_GPR0_CNTL = 0 and read it back.
   - Every other part with GBIF (all but A630): GBIF_HALT = 0, read back; RBBM_GBIF_HALT = 0, read back.
3. RBBM_SECVID_TSB_CNTL = 0. A619-holi: enable SPTPRAC (AdrenoGmu.md).
4. RBBM_SECVID_TSB_TRUSTED_BASE (64-bit) = 0; RBBM_SECVID_TSB_TRUSTED_SIZE = 0.
5. Select 64-bit addressing in every block: write 1 to CP_ADDR_MODE_CNTL, VSC_ADDR_MODE_CNTL, GRAS_ADDR_MODE_CNTL,
   RB_ADDR_MODE_CNTL, PC_ADDR_MODE_CNTL, HLSQ_ADDR_MODE_CNTL, VFD_ADDR_MODE_CNTL, VPC_ADDR_MODE_CNTL,
   UCHE_ADDR_MODE_CNTL, SP_ADDR_MODE_CNTL, TPL1_ADDR_MODE_CNTL and RBBM_SECVID_TSB_ADDR_MODE_CNTL.
6. Enable hardware clock gating (section 15.4).
7. A610, A612, A702: GBIF_QSB_SIDE0..3 = 0x00071620 each. (GMU parts with a `gbif_cx` list write the same four
   values earlier, from the GMU start sequence, before the GMU boots: A621, A623, A650, A660, A663, A635, A690.)
8. Bus QoS: A610/A612/A702 and the a640 and a650 families: RBBM_GBIF_CLIENT_QOS_CNTL = 3. All others (A615, A618,
   A619, A630): RBBM_VBIF_CLIENT_QOS_CNTL = 3.
9. A630: VBIF_GATE_OFF_WRREQ_EN = 0x00000009.
10. RBBM_PERFCTR_GPU_BUSY_MASKED = 0xffffffff.
11. UCHE trap and write-through: with trap_base = 0x0001fffffffff000, write UCHE_WRITE_RANGE_MAX (64-bit) =
    trap_base + 0xfc0, UCHE_TRAP_BASE (64-bit) = trap_base, UCHE_WRITE_THRU_BASE (64-bit) = trap_base.
12. Except the a650 family (GEN3 and GEN4) and A702: UCHE_GMEM_RANGE_MIN (64-bit) = 0x00100000 and
    UCHE_GMEM_RANGE_MAX (64-bit) = 0x00100000 + GMEM size - 1. (This is the GPU address at which GMEM appears to
    shaders; user space is told GMEM_BASE = 0x100000 on these parts and 0 on GEN3/GEN4.)
13. UCHE_FILTER_CNTL = 0x804; UCHE_CACHE_WAYS = 0x4.
14. CP_ROQ_THRESHOLDS_2 / CP_ROQ_THRESHOLDS_1: a640 and a650 families 0x02000140 / 0x8040362c; A610/A612/A702
    0x00800060 / 0x40201b16; others 0x010000c0 / 0x8040362c.
15. a660 family (GEN4): CP_LPAC_PROG_FIFO_SIZE = 0x00000020.
16. CP_MEM_POOL_SIZE: A610 and A612 48 (and CP_MEM_POOL_DBG_ADDR = 47); A702 64 (CP_MEM_POOL_DBG_ADDR = 63);
    others 128.
17. If the chip has a prim_fifo_threshold (all catalog entries do): PC_DBG_ECO_CNTL = that value.
18. CP_AHB_CNTL = 1; RBBM_PERFCTR_CNTL = 1; CP_PERFCTR_CP_SEL[0] = PERF_CP_ALWAYS_COUNT (value 0).
19. UBWC configuration (section 7.5).
20. RBBM_INTERFACE_HANG_INT_CNTL = (1 << 30) | mask, mask = 0xcfffff on A612, 0x4fffff on A690, 0x3fffff on
    A619, 0x3ffff on A610 and A702, 0x1fffff otherwise.
21. UCHE_CLIENT_PF = (1 << 7) | 1 (enables page-fault client reporting; the low 3 bits later identify the UCHE
    client of a fault, section 14.3).
22. a650 family: TPL1_BICUBIC_WEIGHTS_TABLE[0..4] = 0, 0x3fe05ff4, 0x3fa0ebee, 0x3f5193ed, 0x3f0243f0.
23. GMU space: GPU_GMU_AO_GPU_CX_BUSY_MASK = 0xff000000; GMU_CX_GMU_POWER_COUNTER_SELECT_0 low byte = 0x20 (keep
    the other bits); GMU_CX_GMU_POWER_COUNTER_ENABLE = 1.
24. CP protect table (section 7.4).
25. a660 family: CP_CHICKEN_DBG = 0x00028801 on A690, 0x1 on the others; then RBBM_GBIF_CLIENT_QOS_CNTL = 0.
    A702: CP_CHICKEN_DBG = 1 << 24.
26. UCHE_CMDQ_CONFIG: A690 0x90; A660 and A663 0x66906.
27. HW_APRIV parts: CP_APRIV_CNTL = (1 << 6) | (1 << 5) | (1 << 3) | (1 << 2) | (1 << 1) (CDWRITE, CDREAD, RBRPWB,
    RBPRIVLEVEL, RBFETCH).
28. RBBM_INT_0_MASK = CP_AHB_ERROR | RBBM_ATB_ASYNCFIFO_OVERFLOW | CP_HW_ERROR | CP_IB2 | CP_IB1 | CP_RB |
    CP_CACHE_FLUSH_TS | RBBM_ATB_BUS_OVERFLOW | RBBM_HANG_DETECT | UCHE_OOB_ACCESS | UCHE_TRAP_INTR
    (= bits 1, 6, 9, 13, 14, 15, 20, 22, 23, 24, 25: value 0x03d0e242).
29. Common ring setup: if the secure monitor offers the "set GPU SMMU aperture" call, ask it to set the aperture to
    context bank 0 (a failure is only logged). For every ring: reset the software write position to the start of
    the ring and set memptrs.rptr = 0. memptrs.fence is kept (so fences from before the reset stay retired), but if
    it holds a value newer than the last seqno the kernel emitted, it is clamped down to that seqno.
30. CP_SQE_INSTR_BASE (64-bit) = GPU address of the SQE image.
31. CP_RB_BASE (64-bit) = ring 0 address.
32. CP_RB_CNTL = BUFSZ log2(32768 / 8) = 12 | BLKSZ log2(32 / 8) = 2 << 8, i.e. 0x0000020c; on parts without
    HW_APRIV also set NO_UPDATE (bit 27): 0x0800020c.
33. If a read-pointer shadow exists (HW_APRIV parts, or firmware with CP_WHERE_AM_I): CP_RB_RPTR_ADDR (64-bit) =
    shadow address for ring 0; zero the shadow words.
34. Preemption hardware init (section 10.7). This step does nothing when only one ring exists, which is the
    default on every A6xx part (no catalog entry sets the PREEMPTION quirk); it runs only if preemption is forced on
    (the kernel's `enable_preemption=1` module parameter gives 4 rings).
35. CP_SQE_CNTL = 1 (start the microcode).
36. Send CP_ME_INIT (opcode 0x48) with 8 dwords: 0x0000002f, 0x00000003 (multiple hardware contexts),
    0x20000000 (error detection), 0, 0 (no header dump), 0 (no workarounds), 0, 0. Kick the ring (CP_RB_WPTR) and wait
    for idle (1 s). The first dword is a mask of which optional fields follow; the field meanings are named in KGSL's
    `a6xx_cp_init_cmds` and listed in section 7.6 (KGSL sends mask 0x16f and three more fields).
37. Leave secure mode:
    - If the zap shader loads (section 8.3), send CP_SET_SECURE_MODE (0x66) with payload 0, kick, wait for idle.
    - If the device has no zap shader node (or the platform has no secure monitor), write
      RBBM_SECVID_TRUST_CNTL = 0 directly.
    - Any other zap failure aborts init.
38. GMU parts: drop the OOB GPU_SET vote (and on legacy GMU firmware also the BOOT_SLUMBER vote).

### 7.3 Per-chip value summary

| Item | A610/A612 | A702 | A615/A618/A619 | A630 | A640/A680 | A621/A623/A650 | A660/A663/A635/A690 |
|---|---|---|---|---|---|---|---|
| Bus interface | GBIF | GBIF | GBIF | VBIF | GBIF | GBIF | GBIF |
| QoS register (value) | GBIF 3 | GBIF 3 | VBIF 3 | VBIF 3 | GBIF 3 | GBIF 3 | GBIF 3, then 0 |
| UCHE GMEM range | yes | no | yes | yes | yes | no | no |
| ROQ thresholds 2/1 | 0x00800060/0x40201b16 | same as A610 | 0x010000c0/0x8040362c | 0x010000c0/0x8040362c | 0x02000140/0x8040362c | 0x02000140/0x8040362c | 0x02000140/0x8040362c |
| CP_MEM_POOL_SIZE | 48 | 64 | 128 | 128 | 128 | 128 | 128 |
| Bicubic table | no | no | no | no | no | yes | yes |
| CP_CHICKEN_DBG | - | 1 << 24 | - | - | - | - | 1 (A690 0x28801) |
| UCHE_CMDQ_CONFIG | - | - | - | - | - | - | A660/A663 0x66906, A690 0x90, A635 not written |

### 7.4 CP register protection

The protect table stops user command streams from touching kernel-owned registers. Program it at every init:

1. CP_PROTECT_CNTL = ACCESS_PROT_EN | ACCESS_FAULT_ON_VIOL_EN | LAST_SPAN_INF_RANGE (bits 0, 1, 3: 0xb).
2. For i = 0 .. count - 2: write the table entry i to CP_PROTECT[i]. (An all-zero slot means no protection and may
   be skipped.)
3. Write the last table entry to CP_PROTECT[count_max - 1] (slot 31 on 32-slot tables, 47 on 48-slot tables). With
   LAST_SPAN_INF_RANGE this entry covers its base register to the end of the register space.

Entry encoding: bits [17:0] base register, bits [30:18] (count - 1) masked to 14 bits, bit 31 = block reads too.
The per-chip tables are in AdrenoA6xx.Tables.md section 2. The kernel's own command stream can reach protected
registers only between CP_SET_PROTECTED_MODE 0 and CP_SET_PROTECTED_MODE 1, which only the ring (privileged) may
issue.

### 7.5 UBWC programming

Inputs (per SoC, AdrenoA6xx.Tables.md section 4): the UBWC encoder version, the highest bank bit (HBB, at least 13)
and flags. Derived values:

- hbb = HBB - 13; hbb_lo = hbb & 3; hbb_hi = hbb >> 2.
- ubwc_mode = 1 only for UBWC 1.0; min_acc_len_64b = 1 only for UBWC 1.0.
- amsbc = 1 for UBWC 3.0 and later; rgb565_predicator = 1 for UBWC 4.0 and later.
- Swizzle levels: UBWC 1.0 enables levels 1, 2 and 3; later versions enable levels 2 and 3 unless the SoC flags
  disable them; no UBWC enables none. level2_swizzling_dis = 1 when level 2 is not enabled.
- uavflagprd_inv = 2 on the a650 family (GEN3/GEN4), else 0.
- macrotile mode = 1 for UBWC 3.1 and later (encoder version >= 0x30010000).

Writes:

1. RB_NC_MODE_CNTL = level2_swizzling_dis << 12 | rgb565_predicator << 11 | hbb_hi << 10 | amsbc << 4 |
   min_acc_len_64b << 3 | hbb_lo << 1 | ubwc_mode.
2. TPL1_NC_MODE_CNTL = level2_swizzling_dis << 6 | hbb_hi << 4 | min_acc_len_64b << 3 | hbb_lo << 1 | ubwc_mode.
3. SP_NC_MODE_CNTL = level2_swizzling_dis << 12 | hbb_hi << 10 | uavflagprd_inv << 4 | min_acc_len_64b << 3 |
   hbb_lo << 1 | ubwc_mode.
4. UCHE_MODE_CNTL = min_acc_len_64b << 23 | hbb_lo << 21.
5. RBBM_NC_MODE_CNTL = macrotile mode.

The same HBB, swizzle mask (level bits: level 1 = bit 0, level 2 = bit 1, level 3 = bit 2) and macrotile mode are
given to user space (section 17), which needs them for the UBWC and tiled layouts (section 9.4).

### 7.6 How Qualcomm's KGSL driver starts the GPU (differences from 7.2)

Source: KGSL `adreno_a6xx.c` (`a6xx_start`, `a6xx_patch_pwrup_reglist`, `a6xx_send_cp_init`, `a6xx_rb_start`),
`adreno_a6xx_ringbuffer.c`, `adreno-gpulist.h`. The mainline driver follows section 7.2; this section is what the
vendor driver does, and is where it explains values that 7.2 only lists.

**Start order (KGSL).**

1. ADDR_MODE_CNTL writes, then the per-chip GBIF/VBIF list (AdrenoA6xx.Kgsl.md section 3).
2. If the GPU node has the boolean property `qcom,gpu-quirk-limit-uche-gbif-rw`: UCHE_GBIF_GX_CONFIG (0x00e3a) =
   0x010200f9. (KGSL quirks are device-tree properties, not per-chip constants; the name says the write limits the
   UCHE's outstanding reads/writes towards the GBIF, the field layout is not given.)
3. RBBM_PERFCTR_GPU_BUSY_MASKED, UCHE trap/write-through, and the UCHE GMEM range only when the core's
   `uche_gmem_alignment` is non-zero (1 MiB on GEN1/GEN2, 0 on GEN3/GEN4: the same split as 7.2 step 12).
4. UCHE_FILTER_CNTL = 0x804, UCHE_CACHE_WAYS = 4, ROQ thresholds (the three value pairs of 7.2 step 14, but chosen
   by KGSL's revision number: 0x02000140/0x8040362c when the revision number is 640 or higher, the A610/A612 pair
   on those two, else 0x010000c0/0x8040362c; so KGSL gives A620, A621 and A635 (revision numbers 620, 621, 635) the
   smaller A630 pair, where Linux gives them the a650-family pair; the mainline driver follows Linux),
   CP_LPAC_PROG_FIFO_SIZE 0x20 on A660/A635/A662, CP_MEM_POOL_SIZE 48 (DBG_ADDR 47) on A610/A612 else 128.
   KGSL's comment on the ROQ values: the ROQ is twice as large on A640/A680 as on A630. The ROQ field layout (in
   quad-dwords: the register value is the dword position divided by 4) is in Mesa's register database:
   CP_ROQ_THRESHOLDS_1 [7:0] MRB start, [15:8] VSD start, [23:16] IB1 start, [31:24] IB2 start;
   CP_ROQ_THRESHOLDS_2 [8:0] SET_DRAW_STATE start (Mesa notes that bit 8 belonging to it is a guess), [31:16] total
   ROQ size.
5. PC_DBG_ECO_CNTL = prim_fifo_threshold (KGSL values differ: A630/A615/A616/A618/A619 0x00018000, A640 0x00200000,
   A680 0x00400000, A650/A660/A662 0x00300000, A635 0x00200000; Linux uses its own values in 1.2, e.g. A640
   0x00180000, A680 0x00200200). KGSL names the field only as the primitive FIFO threshold.
6. CP_AHB_CNTL = 1: KGSL documents this as setting the AHB default slave response to ERROR (an AHB access that no
   slave claims gets an error response).
7. RBBM_PERFCTR_CNTL = 1; GMU_CX_GMU_POWER_COUNTER_SELECT_1 low byte = 4 (selects the IFPC counter on XOCLK4).
8. A612 with RGMU: RBBM_BLOCK_GX_RETENTION_CNTL (0x00050) = 0x7fb and RBBM_INT_2_MASK (0x0003a) = 0x10 (CP IPC
   interrupt).
9. UBWC: from DT `qcom,min-access-length` (32 default, 64 sets the MAL bit) and `qcom,ubwc-mode` (1 = UBWC 1.0
   sets mode 1; 3 sets AMSBC; 4 sets AMSBC and the RGB565 predicator), HBB from the core table (DDR4 override in
   1.2). A680 also writes RBBM_NC_MODE_CNTL = 1. KGSL writes no level-2 swizzle-disable bit (Linux does, 7.5).
10. RBBM_INTERFACE_HANG_INT_CNTL = (1 << 30) | hang_detect_cycles, with KGSL's per-core values (AdrenoA6xx.Kgsl.md:
    0xcfffff on A630/A615/A616/A640/A650/A660/A680, 0x3fffff on A612/A618/A619, 0x3ffff on A610/A620/A621/A635/A650v2/
    A660-shima/A662). Linux's values (7.2 step 20) differ; both are timer reload counts in GPU cycles.
11. UCHE_CLIENT_PF = (1 << 7) | 1; the a650-family bicubic weights.
12. PC_DBG_ECO_CNTL bit 8 ("TWOPASSUSEWFI") when the GPU node has `qcom,gpu-quirk-two-pass-use-wfi`, and bit 9
    ("vccCacheSkipDis", disables the TSE skip / VCC cache skip) when the core has `disable_tseskip` (A620, A621,
    A640, A650, A660, A635, A662, A680). Linux sets neither bit.
13. RB_CONTEXT_SWITCH_GMEM_SAVE_RESTORE = 1 when preemption is enabled (KGSL enables it; 10.8).
14. GMU CX busy mask, power counter 0 select 0x20 and enable (as 7.2 step 23).
15. CP protect table. KGSL's tables differ from Linux in three ranges (AdrenoA6xx.Kgsl.md section 4): KGSL's slot 9
    starts at 0x008d0 (Linux 0x008de); KGSL's A620 table protects 0x1c800-0x1e7ff and its A660 table 0x1c400-0x1e3ff
    (Linux has neither); and KGSL masks the (count - 1) field to 13 bits (Linux 14).
16. Last-level cache (LLCC) slice ids as 9.6. Without an MMU-500: CX_MISC_SYSTEM_CACHE_CNTL_0 = 3. KGSL's comment
    splits this value into four fields (read no-allocate override enable, read no-allocate, write no-allocate
    override enable, write no-allocate) and says 3 leaves the read fields 0 (lines are allocated on a read miss) and
    sets both write fields (no allocation on a write miss); it does not give the bit position of each field. With an
    MMU-500 KGSL writes neither this register nor the page-table-walker slice id, which the boot firmware (XBL)
    programs through a NoC override.
17. A662: GBIF_CX_CONFIG (0x03c00) read-modify-write, field [7:6] = 1 and field [9:8] = 1 (KGSL gives no meaning).
18. A660 family: CP_CHICKEN_DBG = 1 and GBIF QoS = 0; UCHE_CMDQ_CONFIG = 0x66906 except on A635, which KGSL
    describes as selecting dual command queues and disabling the "almost full" back-pressure. KGSL's snapshot code
    names CP_CHICKEN_DBG bit 2 "StabilizeMVC" (set while dumping state).
19. CP_APRIV_CNTL on APRIV parts.
20. Secure video range: with a secure MMU, RBBM_SECVID_TSB_CNTL = 0, TRUSTED_BASE = the secure address-space base,
    TRUSTED_SIZE [31:12] = size / 4 KiB (with `qcom,gpu-quirk-secvid-set-once`: only on the first start).
21. HWCG last (Linux enables it first). KGSL's HWCG step also writes GMU_CX_GMU_WFI_CONFIG (0x1f802) = 2 on A620,
    A640 and A650 (0 on the others) and sets UCHE_GBIF_GX_CONFIG [18:16] = 2 when gating is on, 0 when off ("GBIF L2
    CGC"). It skips the SPTPRAC clock toggle on A610/A612 and on A619-holi uses a read-modify-write of bit 0. CGC
    mode/delay/hysteresis (KGSL): A612 0x22/0x11/0x55; A615, A616, A618, A619 0x222/0x111/0x555 for every member,
    whatever its revn; A621/A662 mode 0x20200, A660 and A635 0x20000, others 0x20202, all with delay 0x10111 and
    hysteresis 0x5555. (Linux gives A635 mode 0x20202.)
    KGSL's HWCG table values match Linux except a630 RBBM_CLOCK_CNTL_SP0..3 (KGSL 0x02222222, Linux 0x22222222) and
    a615 RBBM_CLOCK_CNTL_CCU0 (KGSL 0x00002220, Linux 0x00002020) (AdrenoA6xx.Kgsl.md section 2).
22. Patch the power-up register list (below), release the GBIF halt.

**Power-up register list (KGSL, IFPC and preemption).** A one-page privileged buffer whose address CP_ME_INIT
passes; the SQE replays it after inter-frame power collapse (IFPC) and after preemption, so registers lost with GX
power are restored by the CP itself.

| Byte offset | Content |
|---|---|
| 0 | u32 gpu_req, u32 cpu_req, u32 turn (a CPU/GPU spin lock, Peterson style) |
| 12 | u16 list_length: number of dwords after the 16-byte header, so the last dword is at 16 + 4 * (length - 1) |
| 14 | u16 list_offset: dword index where the preemption-only part starts (16 + 4 * offset) |
| 16 | (register, value) pairs |

Pair order: first the IFPC-only registers (CP_CHICKEN_DBG, CP_DBG_ECO_CNTL, CP_PROTECT_CNTL, CP_PROTECT[0..31],
CP_AHB_CNTL, and CP_PROTECT[32..47] on the a650 family); list_offset is their dword count. Then the registers both
IFPC and preemption restore: the ADDR_MODE_CNTL registers except CP's, UCHE write range/trap/write-through, UCHE
GMEM range, UCHE_FILTER_CNTL, UCHE_CACHE_WAYS, UCHE_MODE_CNTL, the RB/TPL1/SP NC_MODE registers, PC_DBG_ECO_CNTL,
RB_CONTEXT_SWITCH_GMEM_SAVE_RESTORE, UCHE_GBIF_GX_CONFIG, UCHE_CLIENT_PF; a615 family adds UCHE_GBIF_GX_CONFIG, a650
family the five bicubic weights and UCHE_CMDQ_CONFIG; then the bus QoS register (VBIF on A630, else GBIF); last
RBBM_PERFCTR_CNTL = 1, which must stay last. Values are read back from the registers when the list is patched.
Performance-counter select writes are inserted before the final PERFCTR_CNTL entry under the lock: set cpu_req = 1,
turn = 0, spin (up to 1 s) while gpu_req is set and turn is 0, edit, then cpu_req = 0.

**CP_ME_INIT (KGSL).** 11 dwords including the header. Dword 1 is the field mask; each set bit adds payload dwords
in bit order:

| Bit | Field | Payload (KGSL value) |
|---|---|---|
| 0 | Multiple hardware contexts: whether contexts may run at once or are serialized | 1 dword: 3 |
| 1 | Error detection control (KGSL: "enables register protection mode") | 1 dword: 0x20000000 |
| 2 | Header dump (reserved) | 2 dwords: address 0, 0 |
| 3 | Default reset state for PFP and ME | none |
| 4 | Draw-call filter range | not set by any A6xx driver. KGSL's A5xx CP_ME_INIT builder (`adreno_a5xx.c`, same bit numbering) places 2 dwords here when the bit is set: start of the range, then end of the range (inclusive); it never sets the bit either, so the A6xx layout is unconfirmed (section 19) |
| 5 | Microcode workaround mask | 1 dword: 0 |
| 6 | Operation mode | 1 dword: 2 (KGSL says this field can turn off saving performance counters across preemption; Linux's A7xx init sends the same 2 with that comment) |
| 7 | Register init list | not used by KGSL or Linux; payload size not given in any source |
| 8 | Register init list with spin lock | 3 dwords: power-up list address LO, HI, then 0 (KGSL A6xx); Linux's A7xx init sends bit 31 set in the third dword, meaning the CP reads the registers from the list |

KGSL's mask is 0x16f (bits 0-3, 5, 6, 8). Linux's 0x2f (bits 0-3, 5) gives the 8-dword form of 7.2 step 36.

**Ring start (KGSL).** Fill the 32 KiB ring with 0xaa and zero the read-pointer shadow; preemption start (10.8);
CP_RB_RPTR_ADDR; CP_RB_CNTL = (2 << 8) | log2(4096) (0x20c; plus bit 27 without APRIV); CP_RB_BASE; CP_SQE_INSTR_BASE;
CP_SQE_CNTL = 1; CP_ME_INIT; wait 2 s for idle; zap or SET_SECURE_MODE 0 (or SECVID_TRUST_CNTL = 0); then with
preemption: CP_SET_PROTECTED_MODE 0 (non-APRIV parts), CP_SET_PSEUDO_REG PRIV_NON_SECURE_SAVE_ADDR and
PRIV_SECURE_SAVE_ADDR for ring 0, protected mode 1, CP_CONTEXT_SWITCH_YIELD 0, 0, 0, 0.

## 8. Firmware

### 8.1 SQE microcode

- Files: `a630_sqe.fw` (A610-A619, A630, A640, A680), `a650_sqe.fw` (A621, A623, A650), `a660_sqe.fw` (A635, A660,
  A663, A690), `a702_sqe.fw` (A702/A704). Looked up as `qcom/<name>` first, then `<name>`, then through the
  user-mode firmware helper.
- Format: a little-endian dword stream. The first dword of the file is a header and is not loaded; the remaining
  `size - 4` bytes are copied into a GPU-read-only, write-combined buffer whose GPU address goes to
  CP_SQE_INSTR_BASE. The SQE fetches the image itself when CP_SQE_CNTL is set to 1. The microcode's internal format
  is described in AdrenoCommandStream.md.
- Version check (on the loaded image, i.e. after dropping the header dword; buf[n] is dword n of the image):
  - a630_sqe.fw: accept when `(buf[0] & 0xf) == 0xa && (buf[2] & 0xf) >= 1` or when `(buf[0] & 0xfff) >= 0x190`.
    Those versions also support CP_WHERE_AM_I, so the driver may keep a read-pointer shadow. Older images are
    refused (they have a known bug and no CP_WHERE_AM_I).
  - a650_sqe.fw: accept when `(buf[0] & 0xfff) >= 0x095`; older images are refused.
  - a660_sqe.fw and a702_sqe.fw: always accepted.
- Image layout (Mesa `src/freedreno/qrisc/README.rst`, `util.h`, `disasm.c`; checked against the headers of the
  linux-firmware files listed in section 2). File dword 0 is the header the kernel drops (0 in all four files). Image
  dword 0 (file dword 1) is an instruction-sized NOP whose bits [23:12] carry the firmware id and whose low 12 bits
  are the version the kernel checks: 0x6ee = a630_sqe (file value 0x016ee207), 0x6dd = a650_sqe (0x016dd112),
  0x6dc = a660_sqe (0x016dc112), 0x7aa = a702_sqe (0x017aa049). Image dword 1 is a NOP whose low 16 bits give the
  dword index of the packet jump table (one entry per PM4 type-7 opcode, 128 entries, each the instruction index of
  that opcode's handler). The top byte 0x01 marks these as NOPs in the A6xx encoding.
- Processor (Mesa qrisc README): a 32-bit RISC core with 32 general registers, MIPS-style branch delay slots, call
  and return with a hardware stack, and three register spaces: GPU registers (written through a per-cluster queue on
  A6xx), SQE control registers (0x000-0x0ff private, 0x100-0x17f scratch, 0x200-0x27f shared with the LPAC/BV
  processors) and SQE state reached with sread/swrite. Packet payload is read from a `$data` FIFO; memory and
  register reads return through `$memdata` / `$regdata`. Register writes from command-stream data go through
  `$usraddr`, which is checked against CP_PROTECT; `$addr` is unchecked, and its bit 18 stops auto-increment. On
  a660_sqe.fw the LPAC microcode is bundled into the same image and the SQE starts it by writing
  CP_LPAC_SQE_INSTR_BASE (Mesa `qrisc/emu.c` models this boot step).

### 8.2 GMU firmware

`a630_gmu.bin`, `a619_gmu.bin`, `a621_gmu.bin`, `a623_gmu.bin`, `a640_gmu.bin`, `a650_gmu.bin`, `a660_gmu.bin`,
`a663_gmu.bin`, and `a612_rgmu.bin` for the RGMU. Format and load procedure: [AdrenoGmu.md](AdrenoGmu.md).

### 8.3 Zap shader (secure world)

The zap shader is a signed image that the secure world (TrustZone) loads to put the GPU into a known non-secure
state. Procedure:

1. Find the `zap-shader` child node. No node: the device has no zap shader; use RBBM_SECVID_TRUST_CNTL = 0 instead
   (7.2 step 37).
2. Take its reserved memory region (physical address and size).
3. File name: the node's `firmware-name` if present, else the catalog name (`aXXX_zap.mdt` or `.mbn`, section
   1.2), looked up under `qcom/` like the SQE.
4. The file is a Qualcomm MDT/MBN split ELF. Compute the loaded size from its program headers; it must fit the
   reserved region.
5. Map the region write-combined, load the segments into it (the MDT loader), then ask the secure monitor to
   authenticate and start it with peripheral id (PAS id) 13.
6. Load only once per boot; later inits only send CP_SET_SECURE_MODE 0.

## 9. Memory management

### 9.1 GPU virtual addressing

- The GPU issues 64-bit virtual addresses (after the ADDR_MODE_CNTL writes) that the SMMU translates. The kernel
  uses a split address space: kernel-owned buffers (ring, SQE, memstore, preemption records) in the TTBR1 half and
  per-process page tables in TTBR0, both in SMMU context bank 0.
- Per-process switch is done by the CP (section 10.4) with CP_SMMU_TABLE_UPDATE.
- User address range: always starts at 0x100000000. Size: 4 GiB on 4GB_VA parts (0x100000000 to 0x1ffffffff);
  on the others `2^IAS - 4 GiB`, where IAS is the input-address size of the SMMU's TTBR1 page-table configuration
  (48 bits on the usual configurations, so the range ends at 2^48 - 1); 4 GiB again if the SMMU driver does not
  expose its TTBR1 configuration. TTBR0 and TTBR1 have the same size; address bit 48 selects TTBR1 (kernel).
- UCHE_TRAP_BASE (0x0001fffffffff000) is a reserved address: shader accesses to it trap (UCHE_TRAP_INTR); user
  space is told this value.

**SMMU integration (Linux `arm-smmu-qcom.c`, `qcom_scm.c`).**

1. The GPU is the master with stream id 0 on the GPU SMMU (`qcom,adreno-smmu`); it always gets context bank 0, every
   other master (for example the GMU) gets banks 1 and up. Bank 0 is what the CP reprograms with
   CP_SMMU_TABLE_UPDATE, so the GPU must own it.
2. Split page tables: for that bank only, when the SMMU is in AArch64 stage-1 format and is not the MSM8996
   `qcom,msm8996-smmu-v2`, the kernel table is built for TTBR1 (upper half). TTBR0 starts disabled (TCR.EPD0 set).
   Enabling per-process tables clears EPD0 and EPD1, merges the TTBR0 table's TCR fields and writes TTBR0 with the
   bank's ASID; disabling restores the original TCR. Only possible when split tables are already on (EPD1 clear).
3. SCTLR of the GPU bank always has HUPCF (hit-under-previous-context-fault, so later transactions keep flowing
   after a fault) and CFCFG (stall on fault) only while stall-on-fault is enabled.
4. Secure-monitor aperture call, made at every GPU start on A6xx and later when available: SiP service 0x0c (MP),
   command 0x1b (CP_SMMU_APERTURE_ID), four arguments: `0xffff0000 | context_bank` (bank in bits [7:0]; the kernel
   passes bank 0), then 0xffffffff three times. Availability is tested first with the SCM "is call available"
   query; failure is only logged. KGSL (`kgsl_iommu.c`, `adreno.c`) makes the call (through its own SCM wrapper) for
   its user context bank on every A6xx and later part, once at probe after enabling TTBR0 and again when restoring
   from hibernation (not at every GPU start), retries once when the monitor answers busy, and reports that the
   aperture must be set for per-process page tables to work. Neither source says what the monitor programs; the
   arguments are as above.
5. MMU-500 parts (`arm,mmu-500` in the SMMU compatible) and Qualcomm SMMU-v2 parts differ for the GPU only in the
   system-cache programming (9.6); on `qcom,smmu-500` + `qcom,adreno-smmu` (except SM8250) Linux also offers the
   partially-resident-region (PRR) bit and address, which A6xx does not use.

### 9.2 Privileged buffers

Buffers the CP writes on the kernel's behalf (read-pointer shadow, memstore, preemption records, crash-dump
buffer) must be mapped privileged. On HW_APRIV parts, CP_APRIV_CNTL lets the ring fetch and the read-pointer
write-back use privileged access. On parts without it, the read-pointer write-back is disabled (CP_RB_CNTL
NO_UPDATE) and, if the firmware supports it, the kernel emits CP_WHERE_AM_I into the ring to have the CP write the
read pointer into the shadow.

Memory-pointer block per ring (kernel layout): u32 rptr, u32 fence, u32 bv_rptr, u32 bv_fence (A7xx), then 64
entries of `{u64 cpcycles_start, cpcycles_end, alwayson_start, alwayson_end}`, then u64 ttbr0, u32 context_idr,
u32 perfcntr_fence.

### 9.3 Cache coherency

- Default GPU buffers are mapped write-combined on the CPU. Parts with HAS_CACHED_COHERENT (every A6xx entry except A610,
  A612, A615, the A619 rows for SM4350/SM6375, and A702) may also map buffers cached and IO-coherent.
- GPU-side caches (UCHE, CCU, LRZ cache) are maintained with events (section 11.8), never by the CPU.

### 9.4 Surface layouts

**Tile modes.** TILE6_LINEAR (0), TILE6_2 (2; used inside GMEM), TILE6_3 (3; the normal tiled layout in memory).

In all layouts cpp is the bytes per pixel multiplied by the sample count, and cpp_shift = log2(cpp) (for
non-power-of-two cpp, the log2 of the next power of two). Let `A = pitchalign + 6`; then `pitch0 =
align(nblocksx(width0) * cpp, 2^A)` and the pitch of level L is `align(minify(pitch0, L), 2^A)` (the alignment
applies to every level, not only level 0).

**Linear layout.** Base alignment 64 bytes. pitchalign = cpp_shift for driver-chosen layouts. For a layout whose
pitch is imposed from outside (imported buffer), pitchalign = cpp_shift - 2 when cpp > 4, else 0, and the imposed
pitch must be a multiple of 2^A.

**Tiled (TILE6_3) layout.** Base alignment 4096. Height alignment 16 rows (32 for 1-byte-per-pixel and R8G8).
pitchalign = cpp_shift, except 1 for cpp 1 and R8G8 and 2 for cpp 2. The last mip level's height in blocks is
aligned to 4 (the 16 x 4 GMEM load/store granularity may over-fetch). 3D textures: level 0 layer size is aligned to
4096; following levels halve the layer size while the pitch still halves, the height alignment holds and the size
stays 4 KiB aligned; afterwards the layer size stays fixed (MIN_LAYERSZ in the descriptor).

**Linear fallback inside a tiled layout.** A mip level whose width is below 16 texels is stored linear (TILE6_LINEAR,
with the same pitch rule) even in a TILE6_3 image, unless the image is "tile all" (descriptor TILE_ALL). Tile all is
forced for depth/stencil formats (the hardware has no linear depth/stencil) and for UBWC images on parts without the
UBWC linear-mipmap fallback (everything but GEN4). An image whose level 0 is narrower than 16 texels gets no UBWC
and, unless it is depth/stencil, is laid out linear throughout. (GEN3/GEN4 hardware can also measure the threshold
in blocks rather than texels, TPL1_DBG_ECO_CNTL LINEAR_MIPMAP_FALLBACK_IN_BLOCKS, but the reference drivers leave it
off, so the threshold is 16 texels.)

**Address swizzle inside a TILE6_3 surface.** Memory is organised in 256-byte blocks:

| Bytes per pixel | Block (pixels) |
|---|---|
| 1 | 32 x 8 |
| 2 | 32 x 4 (R8G8: 16 x 8) |
| 4 | 16 x 4 |
| 8 | 8 x 4 |
| 16 | 4 x 4 |
| 32 | 4 x 2 |
| 64 | 2 x 2 |

Inside a block the pixel offset bits are interleaved: bit 0 = x0, bit 1 = y0, bit 2 = x1, bit 3 = y1, bits 4-6 =
x2..x4, bit 7 = y2 (for blocks whose width or height is smaller, the unused coordinate bits are absent). Blocks are
grouped into 4 x 4 macrotiles. For block coordinates (bx, by) inside the macrotile grid:

- x term = ((bx & 1) * 0b111) ^ (for cpp < 16: (bx & 0b010) in 4-channel mode, (bx & 0b110) in 8-channel mode;
  else 0) ^ ((bx >> 1) << 3), shifted left 8.
- y term = ((by & 1) * 0b110) ^ (((by >> 1) & 1) * 0b011) ^ (8-channel mode and cpp < 16: (by & 0b100)), shifted
  left 8, ORed with `(by & bank_mask) << bank_shift`.
- Byte offset of a pixel = ((xterm ^ yterm) >> 8) * 256 + macrotile_row * macrotile_stride * 2 * 8 * 256 + pixel
  offset * cpp, where macrotile_stride = pitch / (4 * block_width * cpp) and a row of macrotiles spans
  macrotile_stride * 4096 bytes.
- Bank swizzle: bank_shift = HBB - 3. bank_mask (used shifted left by 2) has bit 0 set when swizzle level 2 is on
  and stride is a multiple of 2^(HBB - 12 + o), bit 1 when level 3 is on and stride is a multiple of
  2^(HBB - 11 + o), bit 2 when level 1 is on and stride is a multiple of 2^(HBB - 10 + o), with o = 1 for 1-byte and
  R8G8 formats, else 0.
- "8-channel mode" is the macrotile mode from section 7.5 (UBWC 3.1+); otherwise 4-channel.

This algorithm comes from Mesa's CPU tiling code, which is used to upload and read back tiled images; no other
source (KGSL, the register database) describes the tiled layout. A hardware check is listed in section 19.

**UBWC.** UBWC (bandwidth compression) stores a metadata ("flag") plane before the pixel data:

- Compression block size (pixels) by bytes per pixel: 1, 2, 4 -> 16 x 4; 8 -> 8 x 4; 16 -> 4 x 4; 32 -> 4 x 2;
  larger: no UBWC. R8G8 and the UV plane of NV12: 16 x 8. Y8 and the Y plane: 32 x 8. MSAA with at most 2 bytes per
  sample: 2x -> 8 x 4, 4x -> 4 x 4, 8x -> 4 x 2.
- Metadata: one byte per block. Meta width = align(ceil(width / block_w), 64); meta height = align(ceil(height /
  block_h), 16), or with mip levels align to 64 after rounding width and height to powers of two. Meta slice size =
  align(meta_pitch * meta_height, 4096). Every level's metadata is 4 KiB aligned.
- The whole metadata area (all levels, layers) precedes the pixel data; pixel offsets are shifted by
  ubwc_layer_size * layers.
- UBWC surfaces always use TILE6_3 for every level when the part lacks the linear-mipmap fallback (all but GEN4);
  depth/stencil always uses tiling for all levels. No UBWC for 3D images with mip levels or for non-power-of-two
  pixel sizes.
- Multi-plane: Y metadata, Y pixels, UV metadata, UV pixels.
- Some formats share compression compatibility classes (for example R8G8B8A8 UNORM/SRGB, with SNORM/INT joining when
  the part's UBWC treats UNORM, SNORM and INT alike); reinterpreting a UBWC surface across classes requires
  decompression.

### 9.5 GMEM

GMEM is not CPU-visible. Its use is set per render pass:

- Colour and depth bin buffers start at offsets aligned to `num_ccu * 4 KiB` (the GMEM page alignment) and are laid
  out cbuf[0..n], then depth, then separate stencil, each `cpp * bin_w * bin_h` bytes.
- The top of GMEM holds the CCU caches in GMEM mode; whether bin buffers may overlap them depends on the pass
  (section 11.4).
- On GEN1/GEN2 the shader-visible GMEM aperture is at GPU address 0x100000 (UCHE_GMEM_RANGE); on GEN3/GEN4 it is
  at 0.

### 9.6 System cache (LLCC)

When the SoC's last-level cache controller offers a GPU slice (and optionally a page-table-walker slice):

1. Activate the slices and read their slice ids (SCID, 5 bits). GMU-wrapper parts (no RPMh) have no system cache;
   skip this section on them.
2. cntl1 = scid | scid << 5 | scid << 10 | scid << 15 | scid << 20; without an MMU-500, also OR the HTW SCID << 25.
3. a660 family: read-modify-write GBIF_SCACHE_CNTL0: field [14:10] = GPU SCID, set bit 8.
4. Without MMU-500: CX_MISC_SYSTEM_CACHE_CNTL_1 = cntl1, and set CX_MISC_SYSTEM_CACHE_CNTL_0 bits [3:0] = 3 (in the
   `cx_mem` region). With MMU-500: read-modify-write GBIF_SCACHE_CNTL1 bits [24:0] = cntl1.
5. Deactivate the slices on suspend.

## 10. Command submission

### 10.1 Ring buffer

- One ring by default on every A6xx part (4 rings only when preemption is forced on, section 10.7). Size 32 KiB;
  CP_RB_CNTL as in 7.2 step 32. The read-pointer shadow buffer holds one u32 per ring (ring n at offset 4n).
- The write pointer is in dwords, modulo 8192. Write it to CP_RB_WPTR with a fenced write (6.2, mask bit 0).
- The read pointer is in CP_RB_RPTR, or in the privileged shadow when CP_RB_RPTR_ADDR is set.
- Packets are PM4 type 4 (register writes) and type 7 (opcodes); encodings in AdrenoCommandStream.md.

### 10.2 Submit sequence (kernel ring contents per job)

1. If the job's address space differs from the ring's current one: page-table switch (10.4).
2. CP_REG_TO_MEM (0x3e) of RBBM_PERFCTR_CP[0] (64-bit) and of CP_ALWAYS_ON_CONTEXT (64-bit) into the stats slot
   (start stamps).
3. CP_EVENT_WRITE (0x46) PC_CCU_INVALIDATE_DEPTH (0x18) and PC_CCU_INVALIDATE_COLOR (0x19).
4. For each command buffer of type CMD_BUF, and for a CTX_RESTORE_BUF only when the submitting context differs
   from the ring's current one (IB_TARGET_BUF entries are never emitted): CP_INDIRECT_BUFFER (0x3f) with address
   LO, HI and size in dwords. After every 32 IBs,
   on parts with CP_WHERE_AM_I and without APRIV, emit CP_WHERE_AM_I (0x62) with the shadow address so the read
   pointer stays current.
5. CP_REG_TO_MEM of the same two counters into the end stamps.
6. Write the fence seqno to CP_SCRATCH[2] (type-4 write).
7. CP_EVENT_WRITE (4 dwords) with EVENT = CACHE_FLUSH_TS (0x04) and IRQ (bit 31) set, followed by the 64-bit fence
   address (memptrs.fence) and the seqno. When the caches are flushed the CP writes the seqno and raises
   CP_CACHE_FLUSH_TS.
8. Kick: CP_WHERE_AM_I if applicable, then update CP_RB_WPTR (fenced).

### 10.3 Completion and hang detection

- CP_CACHE_FLUSH_TS interrupt: read memptrs.fence and retire all jobs with a seqno at or below it.
- Memory-pointer block per ring (the reference layout, a software convention shared with the packets above): u32
  rptr @0, u32 fence @4, u32 bv_rptr @8, u32 bv_fence @12 (A7xx), then 64 submit-statistics slots of four u64 (CP
  cycles start/end, always-on counter start/end) @16, u64 ttbr0, u32 context_idr, u32 perfcntr_fence.
- Hang check: a 500 ms timer per GPU; on parts with progress detection (A6xx has it) the period is halved and a
  job that shows CP progress gets up to 3 extra periods, so a job may run for (250 ms x 4) = 1 s before recovery.
- Hang detect: the RBBM hang timer (RBBM_INTERFACE_HANG_INT_CNTL) raises RBBM_HANG_DETECT. Ignore it when
  RBBM_STATUS3.SMMU_STALLED_ON_FAULT is set (an SMMU fault stalled the GPU and is handled separately). Otherwise
  mask all interrupts (RBBM_INT_0_MASK = 0) and start recovery (15.6).
- Software hang check: a periodic timer compares the fence. Before declaring a hang, check progress: sample CP_IB1_BASE,
  CP_IB1_REM_SIZE, CP_IB2_BASE, CP_IB2_REM_SIZE, adding CP_ROQ_AVAIL_IB1 >> 16 and CP_ROQ_AVAIL_IB2 >> 16 to the
  remaining sizes; if any differs from the previous sample, the CP is advancing and the job is given more time.

### 10.4 Page-table switch (per-process GPU MMU)

Emitted only when the job's context sequence number differs from the ring's current one:

1. CP_SET_PROTECTED_MODE (0x5f) 0 (allow writes to protected registers). Skipped together with step 2 when system
   profiling asks to keep performance counters.
2. Type-4 write RBBM_PERFCTR_SRAM_INIT_CMD = 1 (reset counter SRAM so one process cannot read another's counters).
3. CP_SMMU_TABLE_UPDATE (0x53), 4 dwords: TTBR0 LO; TTBR0 HI | ASID << 16 (field layout in AdrenoCommandStream.md);
   CONTEXTIDR = 0; CONTEXTBANK = 0.
4. CP_MEM_WRITE (0x3d) to memptrs.ttbr0: TTBR0 LO, TTBR0 HI, context seqno.
5. CP_EVENT_WRITE CACHE_INVALIDATE (0x31) (invalidate UCHE).
6. Unless step 2 was skipped: CP_WAIT_REG_MEM (0x3c), function "write then compare equal" on
   RBBM_PERFCTR_SRAM_INIT_STATUS, reference 1, mask 1, then CP_SET_PROTECTED_MODE 1.

### 10.5 Idle

The GPU is idle when CP_RB_RPTR == CP_RB_WPTR, the GMU reports idle (GMU parts), `RBBM_STATUS &
~CP_AHB_BUSY_CX_MASTER` is 0 and RBBM_INT_0_STATUS has no HANG_DETECT. Poll for up to 1 s.

### 10.6 Busy and time stamps

- Busy cycles: GMU_CX_GMU_POWER_COUNTER_XOCLK_0 (64-bit, 19.2 MHz) after counter select 0x20 (7.2 step 23).
- GPU time: GMU_ALWAYS_ON_COUNTER (64-bit, read HI/LO/HI); parts without a GMU read CP_ALWAYS_ON_COUNTER.

### 10.7 Preemption in Linux (hardware support; not enabled for A6xx by the mainline kernel)

A6xx has the ring-preemption hardware used on A7xx. No Linux A6xx catalog entry enables it; the following is the
shared A6xx/A7xx Linux code. Qualcomm's KGSL does enable preemption on A6xx and its full protocol is in 10.8, which
is the reference for A6xx; differences are noted there.

- Rings: preemption needs more than one ring. With one ring (the A6xx default) none of the steps below is done.
- Per ring, a privileged, write-combined preemption record of 4192 KiB (unless the catalog gives another size; no
  A6xx entry does), zero-filled, and a 4 KiB privileged, GPU-read-only SMMU-info buffer. One 4 KiB privileged,
  GPU-read-only buffer holds the KMD postamble. (A 64-byte per-ring "preemption counter" area is defined by the
  kernel but not allocated or used in this version: the record's counter field and the COUNTER pseudo-register are
  0.)
- Record header (offset 0): u32 magic 0xAE399D6E, u32 info, u32 errno, u32 data, u32 cntl, u32 rptr, u32 wptr, u32
  pad, u64 rptr_addr, u64 rbase, u64 counter, u64 bv_rptr_addr (48 bytes; the rest of the record belongs to the
  CP). At hardware init the kernel writes magic, info = errno = data = 0, cntl = the CP_RB_CNTL default value
  (0x20c, without NO_UPDATE), rptr = wptr = 0, rptr_addr = that ring's read-pointer shadow address, rbase = ring
  address, counter = 0, bv_rptr_addr = the ring's memptrs bv_rptr address (an A7xx field; harmless on A6xx).
- SMMU info (offset 0): u32 magic 0x241350d5, u32 pad, u64 ttbr0, u32 asid, u32 context_idr, u32 context_bank. At
  allocation the kernel writes magic, ttbr0 = the kernel address space's TTBR0, asid = 0xdecafbad, context_idr = 0.
- Hardware init: write the record headers as above; CP_CONTEXT_SWITCH_SMMU_INFO (64-bit) = 0 (no page-table switch);
  RB_CONTEXT_SWITCH_GMEM_SAVE_RESTORE_ENABLE = 1; state = NONE; current ring = ring 0.
- After CP_ME_INIT on a ring-0 start with more than one ring: CP_SET_PROTECTED_MODE 0, the pseudo-register and
  amble packets below, a CP_CONTEXT_SWITCH_YIELD, kick and wait for idle.
- Trigger (when the highest-priority non-empty ring is not the current one): move state NONE -> START (if that
  fails a preemption is already in flight); copy the target ring's last TTBR0 and CONTEXTIDR (memptrs) into its SMMU
  info and its current write pointer into record.wptr; take GMU_PWR_COL_PREEMPT_KEEPALIVE = 1; fenced 64-bit
  writes (mask bit 1) of CP_CONTEXT_SWITCH_SMMU_INFO = target SMMU-info address and
  CP_CONTEXT_SWITCH_PRIV_NON_SECURE_RESTORE_ADDR = target record address; start a 10 s watchdog; state =
  TRIGGERED; fenced write CP_CONTEXT_SWITCH_CNTL = LEVEL 1 (bits [7:6]) | SKIP_SAVE_RESTORE | USES_GMEM | STOP
  (= 0x341). If no other ring needs to run, only refresh CP_RB_WPTR of the current ring.
- Completion: the CP raises CP_SW. Move TRIGGERED -> PENDING, stop the watchdog. If CP_CONTEXT_SWITCH_CNTL still
  has STOP set, the preemption faulted: state FAULTED and full recovery. Otherwise make the target ring current,
  write its CP_RB_WPTR (fenced) if submissions arrived meanwhile, state NONE, drop
  GMU_PWR_COL_PREEMPT_KEEPALIVE, and evaluate again. A watchdog expiry in TRIGGERED also means FAULTED.
- Per-submit packets. Note that the reference kernel's A6xx submit sequence (10.2) emits none of the following;
  only its A7xx submit sequence does, and the A6xx path triggers preemption only from the CP_CACHE_FLUSH_TS
  interrupt. Forcing preemption on with Linux on A6xx therefore runs with an incomplete protocol; KGSL's A6xx
  submit sequence (10.8) shows the packets A6xx needs. In the A7xx-style sequence each submit sets
  CP_SET_PSEUDO_REG (0x56) with three dwords per entry
  (id, address LO, HI):
  SMMU_INFO = 0 (the kernel writes the SMMU info itself), NON_SECURE_SAVE_ADDR = this ring's record,
  NON_PRIV_SAVE_ADDR = 0, COUNTER = 0. Then CP_SET_AMBLE (0x55): postamble address LO, HI, and dword 2 = length in
  dwords | type KMD_AMBLE. The postamble re-inits the counter SRAM: CP_REG_RMW (RBBM_PERFCTR_SRAM_INIT_CMD, AND
  mask 0, OR value 1) followed by CP_WAIT_REG_MEM ("write then compare equal", RBBM_PERFCTR_SRAM_INIT_STATUS,
  reference 1, mask 1, delay 0), 11 dwords in all. When system profiling asks to keep counters, the postamble is
  disabled by overwriting its first dword with a CP_NOP header whose count covers the remaining dwords; it is
  rebuilt when profiling ends. Every job ends with CP_CONTEXT_SWITCH_YIELD (0x6b): 0, 0 (no address to write on
  completion), 1, 0 (no interrupt), and the kernel then evaluates a trigger.
- States: NONE 0, START 1, FINISH 2, TRIGGERED 3, FAULTED 4, PENDING 5. "In preemption" means any state other than
  NONE and FINISH; while in preemption CP_RB_WPTR updates are deferred (flag the ring and write it at completion).
- Suspend and recovery zero every whole preemption record (the next hardware init rewrites the headers).

### 10.8 Submission and preemption in Qualcomm's KGSL driver

Source: KGSL `adreno_a6xx_ringbuffer.c`, `adreno_a6xx_preempt.c`, `adreno_a6xx.c`, `adreno.h`. KGSL enables
preemption on every A6xx core whose feature list has PREEMPTION (all but A650 v1 and A635, AdrenoA6xx.Kgsl.md
section 1), with 4 rings of 32 KiB. This is the vendor's working A6xx protocol; the mainline kernel does not use it.

**Context and page-table switch (KGSL).** Emitted on every context switch, as a kernel command batch that runs with
protected mode off (CP_SET_PROTECTED_MODE 0 before, 1 after). Steps 1-6 only when the context's page table differs
from the ring's current one (steps 2-5 are left out when the new table is the default kernel page table); step 7
always:

1. Unless performance counters are being kept: type-4 RBBM_PERFCTR_SRAM_INIT_CMD = 1.
2. CP_SMMU_TABLE_UPDATE with 3 dwords: TTBR0 LO, TTBR0 HI (ASID included by the IOMMU layer), context id. (Linux
   sends 4 dwords, 10.4.)
3. Non-APRIV parts: CP_WAIT_FOR_IDLE, CP_WAIT_FOR_ME, type-4 CP_MISC_CNTL (0x00840) = 1, so the following
   CP_MEM_WRITE to a privileged buffer is allowed.
4. CP_MEM_WRITE of TTBR0 LO, HI and context id into the ring's scratch record (preemption reads them back).
5. Non-APRIV parts: CP_WAIT_FOR_IDLE, CP_WAIT_FOR_ME, CP_MISC_CNTL = 0.
6. If step 1 ran: CP_WAIT_REG_MEM (function 3 = equal), RBBM_PERFCTR_SRAM_INIT_STATUS, reference 1, mask 1, delay 0.
7. CP_NOP with a context-switch identifier, CP_MEM_WRITE of the context id to the ring's and the global
   memstore "current context", CP_EVENT_WRITE 0x31 (CACHE_INVALIDATE).

**Per-submit sequence (KGSL).**

1. CP_NOP with a start identifier.
2. With preemption: CP_SET_PSEUDO_REG entries SMMU_INFO = 0 (the kernel keeps the SMMU info itself), PRIV_NON_SECURE_SAVE_ADDR =
   this ring's record, PRIV_SECURE_SAVE_ADDR = this ring's secure record, NON_PRIV_SAVE_ADDR = the context's user
   record (192 KiB, allocated per context; this entry is left out for kernel-internal submits with no context),
   COUNTER = the ring's 4 KiB performance-counter save area. Then, for context submits only, CP_MEM_WRITE of the
   user-record address into the preemption scratch slot of this ring (index = ring id), and, when performance
   counters are not being kept, CP_SET_AMBLE (0x55): postamble address LO, HI, dword (type KMD = 3) << 20 | length
   in dwords (bits [19:0]). The postamble lives at scratch u64 index 100 and holds CP_REG_RMW
   RBBM_PERFCTR_SRAM_INIT_CMD (AND 0, OR 1) and CP_WAIT_REG_MEM (3, STATUS, 0, 1, 1, 0).
3. CP_SET_MARKER 0x101 (IFPC disabled while the job runs).
4. CP_MEM_WRITE of the timestamp to the start-of-pipe slots.
5. CP_SET_SECURE_MODE 1 for secure jobs; CP_SET_PROTECTED_MODE 0 before and 1 after the payload for kernel-internal
   command batches that must write protected registers (the page-table switch above is one).
6. The CP_INDIRECT_BUFFER packets (or CP_INDIRECT_BUFFER_PFE for profiling).
7. CP_EVENT_WRITE CACHE_FLUSH_TS with IRQ to the context's end-of-pipe timestamp, plus a CACHE_FLUSH_TS without
   IRQ to the ring's timestamp (internal commands: one event, with IRQ, to the ring's).
8. CP_SET_MARKER 0x100 (IFPC allowed again); optional CP_WAIT_FOR_IDLE; CP_SET_SECURE_MODE 0 after secure jobs.
9. With preemption: CP_MEM_WRITE 0, 0 to the current ring's scratch slot, then CP_CONTEXT_SWITCH_YIELD 0, 0, 1, 0.
10. Non-APRIV parts, synchronous submits only: CP_WHERE_AM_I to refresh the read-pointer shadow.

**Preemption records (KGSL).** Per ring: a privileged record of 2112 KiB (2496 KiB on A660, A635 and A662), 16 KiB
aligned, plus a secure record of the same size. Linux uses 4192 KiB (10.7). The header is the same (magic
0xAE399D6E, info, errno, data, cntl, rptr, wptr, pad, rptr_addr, rbase, counter; KGSL has no bv_rptr_addr). SMMU
info: magic 0x241350D5, ttbr0 = default page table, asid 0xDECAFBAD, context_idr 0; CP_CONTEXT_SWITCH_SMMU_INFO
(64-bit) = its address when per-process page tables are used.

**Trigger (KGSL).**

1. State NONE -> START; choose the highest-priority ring with work. Same ring or none: only refresh CP_RB_WPTR,
   state NONE.
2. Copy the target's TTBR0/CONTEXTIDR from scratch into the SMMU info and its write pointer into record.wptr.
3. Keep GX powered: on A660, A635 and A662 GMU_PWR_COL_PREEMPT_KEEPALIVE (0x1f8c4) = 1; on the other GMU parts set
   bit 1 of GMU_AO_SPARE_CNTL (0x23b16). Parts without a GMU skip this.
4. Fenced writes (6.2, WRITEDROPPED1 mask) of CP_CONTEXT_SWITCH_PRIV_NON_SECURE_RESTORE_ADDR LO (0x008a3) and HI,
   CP_CONTEXT_SWITCH_PRIV_SECURE_RESTORE_ADDR LO/HI (0x008a5/0x008a6) = the target's secure record, and
   CP_CONTEXT_SWITCH_NON_PRIV_RESTORE_ADDR LO/HI (0x008a7/0x008a8) = the user-record address from the target's
   scratch slot. (Linux writes only the SMMU info and the non-secure restore address.)
5. Start a 10 s watchdog; state TRIGGERED; fenced write CP_CONTEXT_SWITCH_CNTL = level << 6 | 1, plus bit 9
   (skip save/restore) and bit 8 (use GMEM): KGSL defaults level 1, both bits set, giving 0x341 as in Linux. A failed
   fenced write is a GMU fault and starts recovery.

**Completion (KGSL).** On CP_SW: TRIGGERED -> PENDING. If CP_CONTEXT_SWITCH_CNTL bit 0 is still set, state COMPLETE
and let the dispatcher worker re-check (assumed to be a race); the worker treats it as a fault if it persists.
Otherwise drop the keep-alive, stop the watchdog, read CP_CONTEXT_SWITCH_LEVEL_STATUS (0x008ab) for tracing, make
the target ring current, write its CP_RB_WPTR, state NONE, and trigger again. States: NONE, START, TRIGGERED,
FAULTED, PENDING, COMPLETE.

## 11. Rendering and compute state

This section describes what a user-mode driver (or a kernel that builds command streams itself) emits. Register
fields are in the companions; packet payloads in AdrenoCommandStream.md.

### 11.1 Command-stream start (state restore)

Every command buffer must assume nothing about GPU state (another process may have run). At the start:

1. CP_SET_MODE (0x63) 0.
2. CP_EVENT_WRITE PC_CCU_INVALIDATE_COLOR, PC_CCU_INVALIDATE_DEPTH, CACHE_INVALIDATE.
3. SP_UPDATE_CNTL with all stage-state, UAV, shared-const bits set and bindless mask 0x1f (invalidate shader state
   caches).
4. CP_WAIT_FOR_IDLE (0x26).
5. Static registers (written once per command stream):
   - Non-context registers (plain type-4 writes; CP_CONTEXT_REG_BUNCH cannot write these and would hit CP_PROTECT):
     the per-chip "magic" registers (AdrenoA6xx.Tables.md section 3), SP_NC_MODE_CNTL_2 (F16_NO_INF = 0),
     VPC_LB_MODE_CNTL = 0, PC_CONTEXT_SWITCH_GFX_PREEMPTION_MODE = 0, SP_PERFCTR_SHADER_MASK = 0x3f,
     TPL1_UNKNOWN_B605 = 0x44 (not on A702), HLSQ_UNKNOWN_BE00 = 0x80, HLSQ_UNKNOWN_BE01 = 0, HLSQ_SHARED_CONSTS =
     0, VPC_UNKNOWN_9211 = 0, GRAS_SC_SCREEN_SCISSOR_CNTL = 0.
   - Context registers: SP_GFX_USIZE, TPL1_PS_ROTATION_CNTL, SP_UNKNOWN_A9A8, VFD_MODE_CNTL (vertex and instance
     set), PC_RAST_STREAM_CNTL, RB_MODE_CNTL = 0x10, GRAS_LRZ_PS_INPUT_CNTL, GRAS_LRZ_PS_SAMPLEFREQ_CNTL,
     GRAS_MODE_CNTL = 2, RB_UNKNOWN_8818..881E, RB_UNKNOWN_88F0, VPC_REPLACE_MODE_CNTL, VPC_ROTATION_CNTL,
     VPC_SO_OVERRIDE (disable), VPC_RAST_STREAM_CNTL, PC_STEREO_RENDERING_CNTL, TPL1_PS_SWIZZLE_CNTL,
     GRAS_SU_CONSERVATIVE_RAS_CNTL, GRAS_SU_VS_SIV_CNTL, GRAS_SC_CNTL (CCUSINGLECACHELINESIZE = 2),
     VPC_UNKNOWN_9210, SP_REG_PROG_ID_3 (line-length and foveation regids = 0xfc), VFD_RENDER_MODE =
     RENDERING_PASS, VFD_STEREO_RENDERING_CNTL, VPC_SO_CNTL, GRAS_LRZ_CNTL, RB_LRZ_CNTL, RB_DEPTH_PLANE_CNTL,
     GRAS_SU_DEPTH_PLANE_CNTL, all zero unless a value is given. VFD_VERTEX_BUFFER[0..31].SIZE = 0 (so stale
     vertex-buffer addresses from another process are never fetched). TPL1_GFX_BORDER_COLOR_BASE and
     TPL1_CS_BORDER_COLOR_BASE = the border-colour table. PC_DGEN_SU_CONSERVATIVE_RAS_CNTL = 0. On parts with early
     preamble (GEN3): SP_PS_CNTL_0 = 0 (see quirks).
   - CP_SET_DRAW_STATE with DISABLE_ALL_GROUPS (drop draw-state groups inherited from earlier IBs).
6. CCU placement for sysmem (11.4).

The magic register values are the proprietary driver's chicken bits and must match the table. The sources name
only a few of their fields (register database): PC_MODE_CNTL [4:0] is a primitive-fetch depth (higher is faster),
bit 5 serializes the primitive pipeline (slower, once used against vertex corruption); GRAS_DBG_ECO_CNTL bit 11
LRZCACHELOCKDIS; SP_CHICKEN_BITS bit 1 EOLM_ENABLE (waves may be released once all invocations signal end of local
memory). KGSL does not write any of these registers, and no source names the other bits (section 19).

### 11.2 Draw-state groups

CP_SET_DRAW_STATE (0x43) takes 3 dwords per group: header (COUNT in dwords, flags, GROUP_ID), address LO, HI. The
header's enable flags say in which passes the CP executes the group: BINNING (binning pass), GMEM (per-bin render
passes), SYSMEM (direct rendering); DISABLE removes the group; DISABLE_ALL_GROUPS clears all. Mesa's group ids and
masks:

| Id | Group | Passes |
|---|---|---|
| 0 | PROG_CONFIG | all |
| 1 | PROG | GMEM, SYSMEM |
| 2 | PROG_BINNING | BINNING |
| 3 | PROG_INTERP | GMEM, SYSMEM |
| 4 | PROG_FB_RAST | all |
| 5 | LRZ | all |
| 6 | VTXSTATE | all |
| 7 | VBO | all |
| 8 | CONST | all |
| 9 | DRIVER_PARAMS | all |
| 10 | PRIMITIVE_PARAMS | all |
| 11-15 | VS/HS/DS/GS/FS_TEX (11 also CS_TEX) | FS_TEX: GMEM, SYSMEM; others all |
| 16 | RASTERIZER | all |
| 17 | ZSA | all |
| 18 | BLEND | all |
| 19 | SCISSOR | all |
| 20 | BLEND_COLOR | all |
| 21 | SAMPLE_LOCATIONS | all |
| 22 | SO | all |
| 23-27 | VS/HS/DS/GS/FS_BINDLESS (23 also CS_BINDLESS) | FS_BINDLESS: GMEM, SYSMEM; others all |
| 28 | PRIM_MODE_SYSMEM | SYSMEM, BINNING |
| 29 | PRIM_MODE_GMEM | GMEM |

The group ids are a software convention; the hardware limit is 32 groups (max_draw_states).

### 11.3 GMEM bin layout algorithm

Inputs (Mesa's Gallium driver): the render area, which on A6xx is always the whole framebuffer (origin 0, 0;
draws outside a bin are skipped by the visibility stream instead); the bytes per pixel of every colour buffer,
depth buffer and separate stencil buffer, each multiplied by the sample count (colour buffers in GMEM are
super-sampled; an unbound colour slot counts 4 bytes); the usable GMEM size (see 11.4); the chip's
tile_align_w/h, tile_max_w/h and number of VSC pipes (AdrenoA6xx.Tables.md section 3). A two-plane YUV render
target that is the only colour buffer gets a second GMEM buffer of the same cpp for the UV plane, which needs only
half the bin's rows.

1. Start with nbins_x = nbins_y = 1. Increase nbins_x until `align(ceil(width / nbins_x), align_w) <= tile_max_w`;
   same for height with tile_align_h. align_w is the larger of tile_align_w and, for planar YUV targets, the LCM of
   tile_align_w and 64 / cpp.
2. Layout: bin_w = align(ceil(width / nbins_x), align_w), bin_h = align(ceil(height / nbins_y), tile_align_h); if
   either exceeds tile_max the layout fails. Recompute nbins_x = ceil(width / bin_w), nbins_y = ceil(height /
   bin_h) (alignment can make one bin superfluous). Allocate buffers as in 9.5 with page alignment num_ccu * 4 KiB
   (each base rounded up to that alignment; colour buffers in order, then depth, then stencil). If the end of the
   last buffer exceeds the usable GMEM, increase nbins_x when nbins_y > nbins_x, else nbins_y, and retry.
3. Try the neighbours (nbins_x - 1, nbins_y + 1) and (nbins_x + 1, nbins_y - 1): use one if it gives fewer bins and
   fits.
4. Pipes: tpp_x = tpp_y = 1; while ceil(nbins_y / tpp_y) > pipes, tpp_y += 2; while ceil(nbins_y / tpp_y) *
   ceil(nbins_x / tpp_x) > pipes, tpp_x += 1. Assign pipes left to right, top to bottom, each covering up to tpp_x x
   tpp_y bins (VSC_PIPE_CONFIG[i] = X, Y, W, H in bins).
5. Use hardware binning only when tpp_x * tpp_y <= 32, there are at least 2 bins and the batch has draws.

### 11.4 CCU placement in GMEM

RB_CCU_CNTL places the CCU colour and depth caches in GMEM. Write it after CP_WAIT_FOR_IDLE (it needs the pipeline
idle on A6xx):

- Sizes: depth cache = num_ccu * per-CCU depth size; colour cache = num_ccu * per-CCU colour size (64 KiB each per
  CCU on most parts, 8 KiB on A605-A613 and A702).
- Sysmem mode: depth at offset 0, colour right after it; colour cache size FULL; depth cache size from the chip's
  sysmem fraction.
- GMEM mode: colour cache at `gmem_size - colour_size / 2^frac` and depth cache below it at `colour_offset -
  depth_size / 2^frac` (frac: QUARTER = 2 on most parts, HALF = 1 for colour on A605-A613 and A702). The cache size
  fields carry the fraction (FULL 0, HALF 1, QUARTER 2, EIGHTH 3).
- Offsets are written as: [20:12] DEPTH_OFFSET = (offset & 0x1fffff) >> 12, bit 7 DEPTH_OFFSET_HI = offset >> 21;
  [31:23] COLOR_OFFSET, bit 9 COLOR_OFFSET_HI likewise; GMEM_FAST_CLEAR_DISABLE (bit 0) set when the part has no
  GMEM fast clear (A605-A613); CONCURRENT_RESOLVE (bit 2) as the part supports.
- In GMEM mode the CCU caches overlap the top of GMEM. A pass whose bins are written back only with CCU_RESOLVE
  events (11.7) may use the whole GMEM for bin buffers: Mesa's Gallium driver and Turnip's "full" layout both do.
  A pass that writes memory through the CCU while bins are live (a CP_BLIT or 3D-path store or resolve from GMEM,
  for example an MSAA resolve of a format the resolve event cannot average, an unaligned store, a stencil-only
  S8 store, a custom resolve) must keep its bin buffers below the colour cache offset, and below the depth cache
  offset as well when depth/stencil is resolved through the CCU. Turnip chooses this "avoid CCU" layout per render
  pass; Gallium does not. By the rule above, a Gallium pass that resolves with CP_BLIT while bins reach into the
  colour-cache area can have its bin contents overwritten by the CCU; no source says Gallium avoids that case, so a
  new driver should follow Turnip (a hardware test is listed in section 19).

### 11.5 Binning and per-bin rendering

Per render pass in GMEM mode (Mesa's order):

1. LRZ clears (11.6) into the prologue.
2. State restore (11.1). CP_SET_AMBLE BIN_PREAMBLE with static registers and the GMEM CCU placement; the preamble
   also restores VSC_CHANNEL_VISIBILITY[0..31] from memory with CP_MEM_TO_REG.
3. LRZ_FLUSH event; prologue IB; cache invalidate (11.1 step 2).
4. CP_SKIP_IB2_ENABLE_GLOBAL 0, CP_SKIP_IB2_ENABLE_LOCAL 1; RB_CCU_CNTL for GMEM; depth/stencil buffer, MRT and MSAA
   registers.
5. Hardware binning pass (when used):
   1. VPC_SO_OVERRIDE = disable stream-out override (false); GRAS_SC_BIN_CNTL / RB_CNTL (bin size, RENDER_MODE =
      BINNING_PASS, BUFFERS_LOCATION = BUFFERS_IN_GMEM), VFD_RENDER_MODE and RB_RESOLVE_CNTL_3 bin size; RB_RENDER_CNTL
      with FS_DISABLE.
   2. Full-render-area scissor; CP_SET_MARKER (0x65) RM6_BIN_VISIBILITY; CP_SET_VISIBILITY_OVERRIDE (0x64) 1;
      CP_SET_MODE 1; CP_WAIT_FOR_IDLE.
   3. VFD_RENDER_MODE = BINNING_PASS.
   4. VSC setup: VSC_BIN_SIZE (width >> 5, height >> 4), VSC_EXPANDED_BIN_CNTL (NX, NY bin counts),
      VSC_PIPE_CONFIG[0..31], VSC_PIPE_DATA_PRIM_BASE / STRIDE / LENGTH and VSC_PIPE_DATA_DRAW_BASE / STRIDE / LENGTH
      (stride = pitch, length = pitch - 64), VSC_SIZE_BASE. Draw and primitive stream pitches are multiples of 0x4000;
      the draw-stream buffer holds pipes * pitch bytes followed by a 4-byte size word per pipe.
   5. CP_EVENT_WRITE VSC_BINNING_START (0x2c).
   6. RB_WINDOW_OFFSET and TPL1_WINDOW_OFFSET = 0.
   7. The draw IBs (with LRZ state).
   8. CP_SET_DRAW_STATE DISABLE_ALL_GROUPS; CP_EVENT_WRITE VSC_BINNING_END (0x2d); cache flush; CP_WAIT_FOR_IDLE;
      CP_WAIT_FOR_ME.
   9. Overflow check: for each pipe, CP_COND_WRITE5 (0x45) "write if greater or equal" comparing
      VSC_PIPE_DATA_DRAW_SIZE[i] (and PRIM_SIZE[i]) against pitch - 64, writing `1 + pitch` (draw) or `3 + pitch`
      (primitive) to an overflow word in memory; CP_WAIT_MEM_WRITES. After the job the CPU checks the word and
      doubles the pitch for later passes if it overflowed.
   10. CP_SET_VISIBILITY_OVERRIDE 0; CP_SET_MODE 0.
   11. VPC_SO_OVERRIDE = true (stream-out happens only once); bin size with RENDER_MODE = RENDERING_PASS and, on
       parts with LRZ feedback, LRZ_FEEDBACK_ZMODE_MASK = EARLY_Z_LATE_Z, otherwise FORCE_LRZ_WRITE_DIS;
       CP_SKIP_IB2_ENABLE_GLOBAL 1; CP_REG_TO_MEM of VSC_CHANNEL_VISIBILITY[0..31] to memory.
   Without hardware binning: CP_SET_VISIBILITY_OVERRIDE 1, VPC_SO_OVERRIDE false, bin size RENDERING_PASS.
6. For each bin:
   1. CP_SET_MARKER RM6_BIN_RENDER_START (with uses-GMEM flag); scissor to the bin (GRAS_SC_WINDOW_SCISSOR_TL/BR,
      GRAS_A2D_SCISSOR_TL/BR); window offset (RB_WINDOW_OFFSET, RB_RESOLVE_WINDOW_OFFSET, SP_WINDOW_OFFSET,
      TPL1_WINDOW_OFFSET) = bin origin.
   2. With binning: CP_WAIT_FOR_ME; CP_SET_MODE 0; CP_SET_BIN_DATA5 (0x2f) with VSC size = pipe w * h, bin index within
      the pipe, draw-stream address = base + pipe * pitch, size address = base + pipes * pitch + pipe * 4, primitive
      stream address; CP_SET_VISIBILITY_OVERRIDE 0.
   3. Loads (GMEM restore) as conditional IB (11.7), clears, the draw IB.
   4. CP_SET_MARKER RM6_BIN_END_OF_DRAWS (with binning); CP_SET_DRAW_STATE DISABLE_ALL_GROUPS;
      CP_SKIP_IB2_ENABLE_LOCAL 0; CP_SET_MARKER RM6_BIN_RESOLVE; stores (resolves, 11.7) as conditional IB;
      CP_SET_MARKER RM6_BIN_RENDER_END.
7. End: GRAS_LRZ_CNTL ENABLE; LRZ_FLUSH; CP_EVENT_WRITE PC_CCU_RESOLVE_TS (blit cache clean).

Conditional IB for a bin: CP_REG_TEST (0x39) on VSC_CHANNEL_VISIBILITY[pipe] bit = bin index within the pipe
(skip-wait-for-ME set), then CP_COND_REG_EXEC (0x47) "predicate test" over 4 * n dwords of CP_INDIRECT_BUFFER
packets, so bins with no visible primitives skip loads and stores.

Sysmem mode: LRZ clears, state restore, LRZ_FLUSH, prologue; CP_SET_MARKER RM6_DIRECT_RENDER; scissor to the
framebuffer; PC tessellation buffer (PC_TESS_BASE, then CP_WAIT_FOR_IDLE); window offsets 0; bin size with
BUFFERS_IN_SYSMEM; VPC_SO_OVERRIDE false; CP_SKIP_IB2_ENABLE_GLOBAL 0, LOCAL 1; CP_SET_VISIBILITY_OVERRIDE 1;
buffers; RB_CCU_CNTL for sysmem; draws. Fast clears in sysmem are 2D-engine clears bracketed by CCU flushes. At the
end flush and invalidate CCU colour and depth, invalidate UCHE, flush caches, CP_WAIT_FOR_IDLE,
CP_SKIP_IB2_ENABLE_GLOBAL 0, LRZ_FLUSH.

### 11.6 LRZ (low-resolution Z)

LRZ is a coarse depth buffer, one 16-bit value per 8 x 8 pixel block (after multiplying width and height for
MSAA: 2x doubles height, 4x doubles both, 8x doubles width and quadruples height), that GRAS uses to reject
fragments before the full depth test.

- Layout: lrz_pitch = align(ceil(width / 8), 32) blocks, lrz_height = align(ceil(height / 8), 32); layer size =
  pitch * height * 2 bytes; the buffer holds one layer per array layer. Buffer address in GRAS_LRZ_BUFFER_BASE;
  GRAS_LRZ_BUFFER_PITCH pitch field = lrz_pitch * 2 bytes, array pitch = layer size; GRAS_LRZ_VIEW_INFO base layer,
  layer count, mip level.
- Fast-clear buffer (GEN3/GEN4 with fast clear or direction tracking): placed after the LRZ data, 512 bytes of flag
  bits (one bit per 128 bytes of LRZ data, each layer's bits at a 64-byte aligned pitch of align(layer_size >> 7, 512)
  / 8), followed by metadata: u8 direction-tracking state, u8 pad, u32 saved GRAS_LRZ_DEPTH_VIEW (6 bytes).
  Direction values: 0 disabled, 1 LESS, 2 GREATER, 3 not set. When the flag area would exceed 512 bytes only the
  covered prefix is fast-cleared; the rest needs a normal clear. Address in GRAS_LRZ_FAST_CLEAR_BUFFER_BASE.
- If `(lrz_height * layers - 1) >> 14` is non-zero the LRZ buffer cannot be cleared in one blit; Mesa disables LRZ.
- Clear without fast clear: 2D-engine fill of the LRZ buffer as a lrz_pitch x (lrz_height * layers) FMT6_16_UNORM
  linear surface with the depth clear value (CP_BLIT BLIT_OP_SCALE), bracketed by sysmem CCU placement,
  CP_SET_MARKER RM6_BLIT2DSCALE, cache clean, and afterwards a CCU colour flush and UCHE invalidate (the clear goes
  through the CCU, LRZ is read through UCHE).
- Fast clear / direction reset (GEN3+): GRAS_LRZ_CNTL ENABLE with FC_ENABLE and/or DISABLE_ON_WRONG_DIR, then
  CP_EVENT_WRITE LRZ_CLEAR (0x25) and LRZ_FLUSH (LRZ_FLUSH_INVALIDATE 0x26). LRZ_CLEAR with FC_ENABLE clears the
  flag bits; with DISABLE_ON_WRONG_DIR it resets the stored direction to "not set".
- Per draw: GRAS_LRZ_CNTL (ENABLE, LRZ_WRITE, GREATER, Z_WRITE_ENABLE (here meaning "LRZ test"), Z_BOUNDS_ENABLE,
  FC_ENABLE, DIR, DIR_WRITE, DISABLE_ON_WRONG_DIR), RB_LRZ_CNTL ENABLE, RB_DEPTH_PLANE_CNTL and
  GRAS_SU_DEPTH_PLANE_CNTL Z_MODE (EARLY_Z 0, LATE_Z 1, EARLY_Z_LATE_Z 2).
- Software rules (all generations): disable LRZ writes when blending reads the destination, alpha-to-coverage is on
  or colour channels are masked; invalidate LRZ when the depth function direction flips (LESS/LEQUAL vs
  GREATER/GEQUAL) or when depth is written with blending on; choose LATE_Z when depth testing is off or when the
  shader can discard and depth or occlusion queries are active without valid LRZ; EARLY_Z_LATE_Z for discard with
  valid LRZ; EARLY_Z otherwise.
- Flush LRZ (LRZ_FLUSH event) before switching to another LRZ buffer: the LRZ cache can return stale data from the
  previous buffer.

### 11.7 Resolves, loads and clears (CCU_RESOLVE)

The RB moves data between GMEM and memory with resolve events:

- RB_RESOLVE_OPERATION: TYPE (STORE 0, STORE_AND_CLEAR 1, CLEAR 2, LOAD 3), SAMPLE_0 (take sample 0 instead of
  averaging; used for integer and depth formats), DEPTH, CLEAR_MASK [7:4].
- RB_RESOLVE_CNTL_0 (YUV plane id), RB_RESOLVE_SYSTEM_BUFFER_INFO (tile mode, UBWC flag, samples, swap, format),
  _BASE, _PITCH, _ARRAY_PITCH, RB_RESOLVE_GMEM_BUFFER_BASE (GMEM offset), RB_RESOLVE_SYSTEM_FLAG_BUFFER_BASE /
  _PITCH (UBWC metadata), RB_RESOLVE_CLEAR_COLOR_DW0..3 for clears. Blit scissor RB_RESOLVE_CNTL_1/_2 = (0, 0) to
  (align(width, 16) - 1, align(height, 4) - 1).
- Then CP_EVENT_WRITE CCU_RESOLVE (0x1e).
- Clear colours are packed in the WZYX component order of the format (swap the API colour by the format's swap
  first); depth/stencil clears pack the depth (and stencil) value; separate stencil uses FMT6_8_UINT.
- Resolve events can average MSAA samples only for unsigned-normalised and small integer formats: not for SNORM,
  sRGB, YUV, channels wider than 10 bits (all float formats), R8G8, 4444, 5551/1555 or Z24S8; those need a 2D-engine
  resolve per bin.

### 11.8 Events and cache maintenance

CP_EVENT_WRITE dword 0: EVENT [7:0], TIMESTAMP bit 30 (write a value to the following address), IRQ bit 31. Event
codes used on A6xx:

| Event | Code | Writes a value | Use |
|---|---|---|---|
| CACHE_FLUSH_TS | 0x04 | yes | Flush UCHE to memory (also the fence/clean event) |
| WRITE_PRIMITIVE_COUNTS | 0x09 | no | Stream-out counters |
| START/STOP_PRIMITIVE_CTRS | 0x0b / 0x0c | no | |
| START/STOP_FRAGMENT_CTRS | 0x0d / 0x0e | no | |
| START/STOP_COMPUTE_CTRS | 0x0f / 0x10 | no | |
| FLUSH_SO_0..3 | 0x11-0x14 | no | |
| ZPASS_DONE | 0x15 | no | Occlusion query sample |
| RB_DONE_TS | 0x16 | yes | Time stamp after RB work |
| PC_CCU_INVALIDATE_DEPTH / _COLOR | 0x18 / 0x19 | no | Invalidate CCU |
| PC_CCU_RESOLVE_TS | 0x1a | yes | Clean the blit (resolve) cache |
| PC_CCU_FLUSH_DEPTH_TS / _COLOR_TS | 0x1c / 0x1d | yes | Clean CCU depth / colour |
| CCU_RESOLVE | 0x1e | no | Execute the programmed resolve |
| LRZ_CLEAR | 0x25 | no | |
| LRZ_FLUSH_INVALIDATE | 0x26 | no | LRZ flush |
| VSC_BINNING_START / _END | 0x2c / 0x2d | no | |
| CACHE_INVALIDATE | 0x31 | no | Invalidate UCHE |
| DEBUG_LABEL | 0x3f | no | Marker (used where no real event exists) |

Events that write a value take 4 dwords (header, address LO, HI, value); others 1.

Rules:

- Flush the CCU before invalidating it: invalidating a CCU that still holds data does not work. Flush order for a
  barrier: CCU colour clean, CCU depth clean, CCU colour invalidate, CCU depth invalidate, UCHE clean, UCHE
  invalidate, then CP_WAIT_MEM_WRITES, CP_WAIT_FOR_IDLE, CP_WAIT_FOR_ME as needed.
- Render-target writes go through the CCU; texture and buffer reads through UCHE and TPL1. After rendering to an
  image that is then sampled: CCU clean, UCHE invalidate.
- A6xx with the QCTDD04536579 quirk (A630): before a 2D blit wait for idle and set RB_DBG_ECO_CNTL bit 24 with
  CP_REG_RMW; clear it after.

### 11.9 2D engine (A2D)

Copies, fills and format conversions use CP_BLIT (0x2c) with BLIT_OP_SCALE (3):

1. Before the first blit: clean and invalidate CCU colour and depth; CP_SET_MARKER RM6_BLIT2DSCALE; RB_CCU_CNTL for
   sysmem.
2. RB_A2D_BLT_CNTL and GRAS_A2D_BLT_CNTL (same value): ROTATE, SOLID_COLOR (fill), COLOR_FORMAT, SCISSOR,
   IS_SRC_YUV, MASK, IFMT (internal format class: UNORM8, UNORM8_SRGB, FLOAT16, FLOAT32, INT8/16/32 ...),
   LINEAR_YUV.
3. SP_A2D_OUTPUT_INFO: half precision, output type (UINT, SINT or FLOAT), colour format (10_10_10_2_UNORM_DEST
   becomes 16_16_16_16_FLOAT; planar YUV becomes 8_8_8_8_UNORM), sRGB, mask 0xf.
4. RB_A2D_PIXEL_CNTL: pixel op (disabled, or blending to update only depth or only stencil of Z24S8).
5. Source (copy): TPL1_A2D_SRC_TEXTURE_INFO, _SIZE, _BASE, _PITCH (and flag buffer for UBWC); fill: RB_A2D_CLEAR_COLOR
   DW0..3.
6. Destination: RB_A2D_DEST_BUFFER_INFO (format, tile mode, swap), _BASE, _PITCH (and flag buffer).
7. Rectangles: GRAS_A2D_SRC_XMIN/XMAX/YMIN/YMAX, GRAS_A2D_DEST_TL/BR.
8. CP_EVENT_WRITE DEBUG_LABEL; (RB_DBG_ECO bit 24 on QCTDD04536579 parts); CP_BLIT BLIT_OP_SCALE.

Buffer copies: 1-byte format, source and destination addresses aligned down to 64 bytes with the remainder as the
x offset, at most 0x4000 - 0x40 bytes per blit.

### 11.10 Compute

Compute state: SP_CS_CONFIG, SP_CS_CONST_CONFIG, SP_CS_WGE_CNTL, SP_CS_WIE_CNTL_0/1, SP_PS_WAVE_CNTL thread size,
SP_CS_CNTL_1, SP_CS_NDRANGE_0..6 (local size, global size, global offsets), SP_CS_KERNEL_GROUP_X/Y/Z, shader
instructions (CP_LOAD_STATE6_FRAG for CS). Dispatch with CP_EXEC_CS (0x33): 0, groups x, y, z; or
CP_EXEC_CS_INDIRECT with an address. CP_SET_MARKER RM6_COMPUTE identifies compute work. Shader encoding:
Ir3ShaderIsa.md.

### 11.11 Descriptors

Texture, image and buffer descriptors are 16 dwords; samplers 4; UBO descriptors 2. Full layouts in
AdrenoA6xx.CpAndDescriptors.md. Construction rules:

- Dword 0: TILE_MODE, SRGB, FMT (AdrenoA6xx.Formats.md), SAMPLES (log2), SWAP, SWIZ_X..W, MIPLVLS = levels - 1;
  CHROMA_MIDPOINT_X/Y for YUV.
- Dword 1: WIDTH, HEIGHT, MUTABLEEN.
- Dword 2: PITCHALIGN = the pitchalign of section 9.4 (i.e. A - 6, where the pitch is aligned to 2^A bytes), PITCH
  (bytes, of the view's base level), TYPE (1D 0, 2D 1, CUBE 2, 3D 3, BUFFER 4; storage cubes use 2D).
- Dword 3: ARRAY_PITCH (layer size >> 12), TILE_ALL (all levels tiled), FLAG (UBWC), MIN_LAYERSZ (3D).
- Dwords 4-5: base address (bits [31:5] in dword 4, high bits in dword 5) and DEPTH (layers, cube faces / 6, or 3D
  depth).
- Dword 6: MIN_LOD_CLAMP, or PLANE_PITCH for multi-plane, or LOG2_PHASES / DILATION for weight tables.
- Dwords 7-8: UBWC metadata address (or plane 1 address); dword 8 also FILTER_SIZE for weight tables.
- Dword 9: FLAG_BUFFER_ARRAY_PITCH [16:0] = metadata layer size in bytes >> 6 (64-byte units), or plane 2 low.
  The register database's field definition shifts its argument right by 4, and every Mesa caller passes the size
  already shifted right by 2, so the stored value is bytes >> 6. The same holds for the render-target flag-buffer
  ARRAY_PITCH fields ([28:11], the database shifts by 7; Mesa passes size >> 2, so the stored unit is 512 bytes),
  which RB_DEPTH_FLAG_BUFFER_PITCH, the colour flag-buffer pitches and the resolve flag-buffer pitch share. Dword 10: FLAG_BUFFER_PITCH [6:0] = metadata pitch in bytes
  (one byte per compression block, 64-aligned) >> 6, FLAG_BUFFER_LOGW / LOGH [11:8] / [15:12] = ceil(log2(ceil(width
  / block_w))) and likewise for height (base-level size), or plane 2 high.
- Texel buffers: base aligned down to 64 bytes and STARTOFFSETTEXELS = misalignment / element size; WIDTH =
  elements & 0x7fff, HEIGHT = elements >> 15; STRUCTSIZETEXELS; TYPE BUFFER. When Mesa's D3D12-style buffer range
  emulation is on (Turnip `enable_ssbo_emulation`), it also stores E = byte size << 6 in dwords 7-8 through the
  FLAG_LO/FLAG_HI fields: dword 7 = E & 0x07ffffe0 (FLAG_LO is bits [31:5]; Mesa keeps only E bits [26:5], so
  dword 7 bits [26:6] hold size bits [20:0]) and dword 8 bits [16:0] = E >> 26 (size bits [36:20]; size bit 20
  appears in both dwords). It stores the unaligned 64-bit address in dwords 11-12. Turnip's emulated texel buffers
  encode E = `(elements | offset_in_texels << 30) << 6` in dwords 7-8 the same way instead. The hardware side is the ir3 instruction RESBASE (cat6, opcode 0b001100, Mesa `isa/ir3-cat6.xml`):
  it returns to the shader, as two components, the value held in the descriptor's FLAG_LO/FLAG_HI fields, and 0
  when the descriptor's element count is 0. So dwords 7-8 of a buffer descriptor are a hardware-readable 64-bit
  field whose content software chooses; the shader uses it for bounds checks. Mesa's `freedreno_layout.h` names
  dwords 7 and 11 as the two places this emulation fills; both overlap UBWC flag-buffer fields that buffers do not
  use, and no source names an instruction that returns dwords 11-12. Mesa gives an empty buffer WIDTH 1 so that RESBASE still
  returns the stored value.
- GMEM surfaces are TILE6_2 with WZYX swap.

## 12. Display

The GPU has no display engine. Scan-out is done by the MDP/DPU block: [DisplayMdpDpu.md](DisplayMdpDpu.md). Shared
buffers must agree on the tile mode and UBWC parameters (section 7.5, 9.4).

## 13. Video and other engines

None in this block. Video decode/encode is the separate Venus/Iris block.

## 14. Interrupts

### 14.1 RBBM_INT_0 sources

Bits of RBBM_INT_0_STATUS / _MASK / RBBM_INT_CLEAR_CMD (A6XX variant):

| Bit | Name | Bit | Name |
|---|---|---|---|
| 0 | RBBM_GPU_IDLE | 15 | CP_RB |
| 1 | CP_AHB_ERROR | 17 | CP_RB_DONE_TS |
| 6 | RBBM_ATB_ASYNCFIFO_OVERFLOW | 18 | CP_WT_DONE_TS |
| 7 | RBBM_GPC_ERROR | 20 | CP_CACHE_FLUSH_TS |
| 8 | CP_SW | 22 | RBBM_ATB_BUS_OVERFLOW |
| 9 | CP_HW_ERROR | 23 | RBBM_HANG_DETECT |
| 10 | CP_CCU_FLUSH_DEPTH_TS | 24 | UCHE_OOB_ACCESS |
| 11 | CP_CCU_FLUSH_COLOR_TS | 25 | UCHE_TRAP_INTR |
| 12 | CP_CCU_RESOLVE_TS | 26, 27 | DEBBUS_INTR_0, _1 |
| 13 | CP_IB2 | 30 | ISDB_CPU_IRQ |
| 14 | CP_IB1 | 31 | ISDB_UNDER_DEBUG |

### 14.2 Handler

1. GMU parts: GMU_GMU_PWR_COL_KEEPALIVE = 1 (keep GX up while reading). Poll GMU_AO_AHB_FENCE_CTRL == 0 every 1 us
   for up to 100 us; on timeout skip this interrupt.
2. status = RBBM_INT_0_STATUS; write status to RBBM_INT_CLEAR_CMD.
3. RBBM_HANG_DETECT: section 10.3.
4. CP_AHB_ERROR, RBBM_ATB_ASYNCFIFO_OVERFLOW, RBBM_ATB_BUS_OVERFLOW, UCHE_OOB_ACCESS: report.
5. CP_HW_ERROR: read CP_INTERRUPT_STATUS:
   - bit 0 OPCODE_ERROR: write CP_SQE_STAT_ADDR = 1, read CP_SQE_STAT_DATA = the offending opcode.
   - bit 1 UCODE_ERROR.
   - bit 2 HW_FAULT_ERROR: read CP_HW_FAULT.
   - bit 4 REGISTER_PROTECTION_ERROR: CP_PROTECT_STATUS bits [17:0] register, bit 20 read (else write).
   - bit 5 AHB_ERROR, bit 6 VSD_PARITY_ERROR, bit 7 ILLEGAL_INSTR_ERROR.
6. CP_CACHE_FLUSH_TS: retire completed jobs (10.3) and, with preemption, try to trigger one.
7. CP_SW: preemption completion (10.7).
8. GMU_GMU_PWR_COL_KEEPALIVE = 0.

### 14.3 GPU page faults

SMMU context faults arrive through the IOMMU driver. Decode the faulting master from the SMMU FSYNR1 low byte
(mid): 0 CP, 4 CCU, 6 CDP prefetch, 7 GMU; 1, 2 and 3 are UCHE clients, refined with UCHE_CLIENT_PF:

- A660 family: client = UCHE_CLIENT_PF & 0x7f. With mid 3 it names the client (0 VFD, 1 SP, 2 VSC, 3 VPC, 4 HLSQ,
  5 PC, 6 LRZ, 7 TP); with mid 1 it names the one client the access did not come from; otherwise just "UCHE".
- Other A6xx: mid 3: client = UCHE_CLIENT_PF & 7 with the same names (0-6); mid 2: TP if that value is 0, else TP or
  VFD; mid 1: some UCHE client.
- Other mid values: unknown.

On a fault the reference kernel also reads CP_SCRATCH[4..7] for diagnostics. While the SMMU stalls on a fault,
RBBM_STATUS3.SMMU_STALLED_ON_FAULT is set and the hang detector must be ignored.

## 15. Power, clocks, thermal, reset

### 15.1 GMU parts

Power, GX/CX rails, clocks, frequency (DCVS), bus bandwidth and IFPC are the GMU's job:
[AdrenoGmu.md](AdrenoGmu.md). The GPU driver must:

- hold an OOB GPU_SET vote while programming registers outside the fenced set;
- use fenced writes for CP_RB_WPTR and preemption registers;
- clear the read-pointer shadow and reset preemption records on suspend (the GPU state is lost).

### 15.2 GMU-wrapper parts (A610, A619-holi, A702)

Resume:

1. Find the OPP for the target frequency (ceil) and set it (core clock and bus bandwidth, with voltage).
2. Enable the wrapper device's runtime power and the GX power domain.
3. Enable the GPU clocks (`core`, `iface`, `mem_iface`, `alt_mem_iface`, `gmu`, `xo`) and the wrapper clocks.
4. A619-holi: enable SPTPRAC.
5. Activate the system cache, then run hw_init.

Suspend:

1. Deactivate the system cache.
2. Halt the bus (15.5) with GX going off.
3. A619-holi: disable SPTPRAC.
4. Disable clocks, release the GX domain, drop the OPP, release the wrapper device.
5. Zero the read-pointer shadow; reset preemption records.

**Wrapper register window (Linux `a6xx_gmu.c`, `a6xx_gpu.c`; DT `sm6115.dtsi`, `agatti.dtsi`).** The wrapper node's
`gmu` region is the same register window a GMU node maps (section 4.1), so registers keep their GMU-space offsets.
There is no processor, firmware, HFI, fence or OOB vote: Linux skips the AHB fence, keep-alive and GMU idle checks on
wrapper parts. Registers the GPU driver uses through it:

| Offset | Register | Use on wrapper parts |
|---|---|---|
| 0x1a880 | GPU_GMU_GX_SPTPRAC_CLOCK_CONTROL | HWCG steps 4 and 6 (bit 0; not on A610/A702). |
| 0x1a881 | GMU_GX_SPTPRAC_POWER_CONTROL | A619-holi SPTPRAC: 0x778000 = power on, then poll GMU_SPTPRAC_PWR_CLK_STATUS until (value & 0x38) == 0x28 (1 us steps, 100 us); 0x778001 = power off, then poll for bit 2 (100 us steps, 10 ms). |
| 0x1f8d0 | GMU_SPTPRAC_PWR_CLK_STATUS | SPTPRAC and GX power state, as above. |
| 0x24403 | GPU_CC_GX_GDSCR | Bit 11 (retention) set before SPTPRAC power-off. |
| - | GMU AO CGC_MODE/DELAY/HYST, GPU_CX_BUSY_MASK, CX POWER_COUNTER_SELECT_0/1 and ENABLE | HWCG (15.4) and 7.2 step 23, unchanged. |

Offsets of the AO/CX registers are in AdrenoA6xx.Registers.md and AdrenoGmu.md.

**RGMU (A612; KGSL `adreno_a6xx_rgmu.c`).** Linux's catalog lists A612 with `a612_rgmu.bin` but drives it through
the wrapper callbacks; KGSL runs the RGMU, a Cortex-M3 with no HFI queues. Device-tree resources: interrupts
`kgsl_oob` and `kgsl_rgmu`, regulators `vddcx` and `vdd`, clocks `core`, `gmu` (200 MHz), `apb_pclk`. Boot:

1. CX GDSC on, clocks on. Write all ones to GMU2HOST_INTR_CLR and GMU_AO_HOST_INTERRUPT_CLR; GMU2HOST_INTR_MASK =
   ~0xff000000 (bits 24-31 unmasked); GMU_AO_HOST_INTERRUPT_MASK = ~(1 << 3).
2. GMU_GENERAL_7 (0x1f9cc) = 1 (keep the TCM contents across power collapse).
3. Copy the firmware dwords, unchanged, into the RGMU instruction TCM at GMU-space dword 0x1b400 and up.
4. With IFPC: GMU_PWR_COL_INTER_FRAME_HYST (0x1f8c1) = 0x000a1680 and GMU_PWR_COL_INTER_FRAME_CTRL (0x1f8c0) = 1.
5. RGMU_CX_INTR_GEN_EN (0x1f80f) = 0x20060; GMU_AO_INTERRUPT_EN (0x23b03) = 0x8; HOST2GMU_INTR_EN_2 (0x1f999) =
   0x00ff0000; HOST2GMU_INTR_EN_3 (0x1f99a) = 0xff000000.
6. GMU_AHB_FENCE_RANGE_0 (0x23b11) = 0x80a008a0; GMU_AO_AHB_FENCE_CTRL = 0 (allow all writes).
7. With BCL: GPU_GMU_AO_GPU_LM_GLM_HW_CRC_DISABLE (0x23b82) = 0.
8. RGMU_CX_PCC_CTRL (0x1f838) = 0, then 1 (start the core); poll RGMU_CX_PCC_INIT_RESULT (0x1f839) bit 0 for up to
   100 ms. The firmware version is then in GMU_GENERAL_0 (0x1f9c5).

OOB request n (0 = GPU, 1 = performance counters): HOST2GMU_INTR_SET (0x1f994) = 1 << (n + 16); poll
GMU2HOST_INTR_INFO (0x1f992) for that bit up to 100 ms; write it to GMU2HOST_INTR_CLR (0x1f991). Release: SET =
1 << (n + 24). GX is on when GMU_SPTPRAC_PWR_CLK_STATUS bit 6 is clear; entering IFPC waits up to 100 ms for bit 6.
Interrupts: GMU_AO_HOST_INTERRUPT_STATUS (0x23b05) bit 3 = fence error; GMU2HOST_INTR_INFO bit 24 = error message
from the firmware, treated as an RGMU fault. Slumber: RBBM_BLOCK_GX_RETENTION_CNTL = 0, GBIF client halt;
power-counter enable = 0; with BCL set GLM_HW_CRC_DISABLE = 1, wait up to 10 ms for GLM_SLEEP_STATUS (0x23b81) bit 1
and clear GLM_SLEEP_CTRL (0x23b80) bit 7; GBIF arbiter halt then GBIF_HALT = 0; interrupts off, clocks off, CX GDSC off
(wait up to 5 s). Halt on fault: mask interrupts, PCC_CTRL = 0, GMU_AO_AHB_FENCE_CTRL = 0. Reset = slumber then boot.

### 15.3 Frequency and speed bins

The OPP table in the device tree lists frequencies with `opp-supported-hw` masks; the speed-bin mask (7.1 step 2)
selects the allowed ones. On GMU parts the GMU switches frequency; on wrapper parts the driver sets the core clock.

### 15.4 Hardware clock gating (HWCG)

Enable (state = on) or disable:

1. If the chip has no HWCG table (the generic A618 entry, revn 618), do nothing at all.
2. GMU space: GPU_GMU_AO_GMU_CGC_MODE_CNTL = gmu_cgc_mode (section 1.2) or 0; GPU_GMU_AO_GMU_CGC_DELAY_CNTL = 0x11
   on A612, 0x111 on the entries with revn 618 or 619, else 0x10111 (or 0); GPU_GMU_AO_GMU_CGC_HYST_CNTL = 0x55 on
   A612, 0x555 on revn 618/619, else 0x5555 (or 0). The SM7150 A618 entry has no revn and so gets 0x10111 and
   0x5555 in Linux. KGSL gives every A615-family part (A615, A616, A618, A619, any SoC) 0x111 and 0x555, with mode
   0x222 (section 7.6), so 0x111/0x555 is the vendor value for SM7150 too; the mainline driver follows Linux.
3. Target RBBM_CLOCK_CNTL value: on = 0x8aa8aa02 on A630, 0xaaa8aa82 on A610/A612, 0xaaaaaa82 on A702,
   0x8aa8aa82 otherwise; off = 0. If RBBM_CLOCK_CNTL already holds it, stop.
4. Except A610/A612/A702: clear bit 0 of GPU_GMU_GX_SPTPRAC_CLOCK_CONTROL (GMU space).
5. Write every register of the chip's HWCG table with its value (on) or 0 (off) (AdrenoA6xx.Tables.md section 1).
6. Except A610/A612/A702: set bit 0 of GPU_GMU_GX_SPTPRAC_CLOCK_CONTROL again.
7. RBBM_CLOCK_CNTL = target value.

### 15.5 Bus halt

Before power-off or reset, drain the GPU's bus traffic. Every "wait" below is a busy poll bounded at 1 s; the
reference driver ignores a timeout and continues (a new driver should at least log it):

- A619-holi: RBBM_GPR0_CNTL = 0x1e0; wait until (RBBM_VBIF_GX_RESET_STATUS & 0xf0) == 0xf0; then continue with the
  GBIF steps below (RBBM_GPR0_CNTL is released by the next hw_init).
- A630 (VBIF): VBIF_XIN_HALT_CTRL0 = 0xf; wait until (VBIF_XIN_HALT_CTRL1 & 0xf) == 0xf; VBIF_XIN_HALT_CTRL0 = 0.
- GBIF parts:
  1. If GX is being turned off: RBBM_GBIF_HALT = 1; wait for RBBM_GBIF_HALT_ACK bit 0.
  2. GBIF_HALT = 1 (halt GX clients); wait for GBIF_HALT_ACK bit 0.
  3. GBIF_HALT = 2 (halt all clients); wait for GBIF_HALT_ACK bit 1.
  4. GBIF_HALT = 0.
  (The release of RBBM_GBIF_HALT happens in the next hw_init.)

KGSL (`adreno_a6xx.c`, `adreno_a6xx_gmu.c`) polls the same acknowledge bits every 100 us for 100 ms, logs a timeout
and returns an error. Every A6xx KGSL back end installs its own reset routine, so the generic `adreno.c` fallback
(soft reset, then up to four more power-up attempts 20 ms apart) is not used on A6xx. On parts without a GMU
(`a6xx_reset`: A610 and A619-holi; KGSL has no A702 entry) the routine runs the bus halt above (A619-holi: RBBM_GPR0_CNTL = 0x1e0 and the
VBIF_GX_RESET_STATUS 0xf0 ack instead of RBBM_GBIF_HALT) and, if the halt times out, returns the error at once with
no soft reset and no power cycle; the dispatcher then stops the kernel (BUG) because the reset failed. If the halt
succeeds it powers the GPU off and starts it once. On GMU parts (`a6xx_gmu_reset`) the recovery path does not depend
on the halt succeeding: it powers SPTPRAC off, clears the fence status (GMU_AHB_FENCE_STATUS_CLR (0x23b14) = 7),
opens the fence, resets the GMU's Cortex-M3 (GMU_CM3_SYSRESET (0x1f800) = 1), halts the GBIF (RBBM_GBIF_HALT with
GX ack if GX is on, then GBIF_HALT clients bit 0, then arbiter bit 1; skipped on A630), sets GBIF_HALT = 0, writes
RBBM_SW_RESET_CMD = 1 if GX is on (not released), waits 100 us and forces the GX GDSC off (A660: clears
GPU_CPR_FSM_CTL bit 0 and waits 520 ns first), then the CX GDSC, so the power collapse clears whatever state a failed
halt left, and boots the GMU again. RGMU parts reset by running the slumber sequence then the boot sequence (15.2).
Linux ignores the timeout (above) and also ends in a full power cycle (15.6). The mainline driver follows the Linux
behaviour.

A619-holi (KGSL `gx_cpr_toggle`): after a reset, in the device-tree region `gx_cpr`, read the CPR FSM control
register (byte offset 0x4), write it back with bits [3:0] cleared, wait 5 us, write the original value with bit 0
set. KGSL describes this as switching the GX core-power-reduction closed loop off and on again, to recover CPR
measurements that stall under some conditions. Linux does not do this.

### 15.6 Reset and recovery

1. If GX is on: CP_SQE_CNTL = 3 (halt the microcode); capture state if wanted (crash dumper, debug bus).
2. GMU-wrapper and RGMU parts: bus halt (15.5), then software reset: RBBM_SW_RESET_CMD = 1, read it back, wait
   1 us, hold for at least 100 us, then RBBM_SW_RESET_CMD = 0. The reference skips the software reset on A610
   (11 nm hardware issue).
3. Power the GPU off completely so the CX power domain collapses (wait up to 1 s for the collapse), then power it on
   again and run the full init (7.1 steps 4-6, 7.2).
4. Re-submit or fail the jobs that were in flight.

### 15.7 Thermal

No thermal sensors are in the GPU register space used here; thermal mitigation goes through the GMU/OPP limits
and the SoC's thermal framework (`#cooling-cells` on the GPU node).

## 16. Quirks and workarounds

| Part | Issue | Workaround |
|---|---|---|
| A630 | No GBIF; uses VBIF. | VBIF halt sequence, VBIF QoS, VBIF_GATE_OFF_WRREQ_EN = 9. |
| A630 (QCTDD04536579) | 2D blits need RB_DBG_ECO_CNTL bit 24. | Set around each CP_BLIT (11.8). |
| A610 | Software reset unreliable (11 nm). | Skip RBBM_SW_RESET_CMD in recovery. |
| A704 (0x07000400) | Shares the A702 catalog entry. | Treat exactly as A702 everywhere (the kernel's A702 test looks at the catalog entry, section 1.2). |
| A618 (revn 618), A635 | Idle-frequency clamp is safe only here. | The kernel allows clamping the GPU to its idle OPP only on these two. |
| A619 without GMU (holi) | Different bus halt and SPTPRAC handling. | 15.5, 7.2 step 2-3. |
| A618 generic entry | No HWCG table. | Clock gating is left untouched (no CGC or RBBM_CLOCK writes). |
| a630_sqe.fw older than 0x190 | Firmware bug, no CP_WHERE_AM_I. | Refuse to load. |
| a650_sqe.fw older than 0x095 | Firmware bug. | Refuse to load. |
| All | Invalidating a CCU that holds dirty data fails. | Clean before invalidate (11.8). |
| All | Stale VFD_VERTEX_BUFFER bases from another process can fault. | Zero all 32 VFD_VERTEX_BUFFER sizes at command-stream start. |
| GEN3 (early preamble) | Draws skipped for zero instances can still run the FS early preamble of the last draw (possibly from another process). | Reset SP_PS_CNTL_0 at command-stream start. |
| All | LRZ cache returns stale data after switching LRZ buffers. | LRZ_FLUSH before changing GRAS_LRZ_BUFFER_BASE. |
| A615, A616, A618, A619 (Mesa "blit_wfi_quirk") | A 2D blit may start before earlier draws finish (hardware cause not described). | CP_WAIT_FOR_IDLE immediately before every CP_BLIT (Turnip does this unconditionally on these parts). |
| GEN1 (including A620 and A702) and GEN2 (Mesa indirect_draw_wfm_quirk) | The latest known a630_sqe.fw reads the indirect-draw parameters of CP_DRAW_INDIRECT_MULTI without first waiting for a preceding CP_WAIT_FOR_IDLE, so it can read parameters that earlier work has not finished writing. a650_sqe.fw is fixed. | Emit CP_WAIT_FOR_ME before every indirect draw (Turnip) or whenever a barrier asks for indirect-argument visibility (Gallium). |
| a630_sqe.fw parts except A620 and A702 (indirect_multi_binning_quirk) | In a GMEM pass with a visibility stream, CP_DRAW_INDIRECT_MULTI skips a draw with zero vertices but non-zero instances while binning (no visibility entry) but counts it while rendering, so the draw index and the visibility stream fall out of step and the next visible draw hangs the GPU. The legacy CP_DRAW_INDIRECT / CP_DRAW_INDX_INDIRECT packets are not affected. | Use the legacy packets (one per draw) when possible, otherwise render the pass in sysmem mode (no binning). |
| a630_sqe.fw parts except A620 and A702 (draw_auto_stale_stride_quirk) | The latest a630_sqe.fw can read PC_AUTO_VERTEX_STRIDE before the CP has written it for CP_DRAW_AUTO. | Write PC_AUTO_VERTEX_STRIDE with a type-4 packet right before every CP_DRAW_AUTO. |
| a630_sqe.fw parts except A620 and A702 (predicated_binning_quirk) | Newer a630_sqe.fw versions (Mesa: 016ee176 and up to 016ee17a work; 016ee207 is broken, and is the version in current linux-firmware, whose `a630_sqe.fw` second dword reads 0x016ee207) apply visibility skipping before predication in CP_DRAW_INDX and CP_DRAW_INDX_OFFSET, so a draw skipped by predication has no visibility entry and the next non-predicated draw hangs. Predicating a whole render pass works. | Render a pass that starts conditional rendering inside it in sysmem mode. |
| GEN1/GEN2 (depth_bounds_require_depth_test_quirk) | Depth-bounds test without depth test on a UBWC depth attachment hangs the GPU. | When depth bounds is on and depth test is off, enable depth test with function ALWAYS and depth writes off. |
| GEN1/GEN2/GEN3 (QCTDD05884411) | Stencil with Z32F_S8 and early Z misbehaves when the shader discards. | Use LATE_Z in that case. |
| A640/A680 | MSAA Z24S8 with UBWC broken (broken_msaa_z24s8_ubwc_quirk). | Do not compress MSAA Z24S8. |
| A690 | Depth/stencil UBWC broken (broken_ds_ubwc_quirk). | Do not compress depth/stencil. |
| GEN3/GEN4 | Instruction cache limit 128 hangs. | Use at most 127. |
| GEN3/GEN4 | Hardware supports a linear-mipmap threshold in blocks, but the proprietary driver does not enable it. | Leave TPL1_DBG_ECO_CNTL LINEAR_MIPMAP_FALLBACK_IN_BLOCKS clear. |
| All A6xx | Preemption hardware present; Linux does not enable it, KGSL does (all but A650 v1 and A635). | Single ring in Linux (10.7); KGSL protocol in 10.8. |
| A620, A621, A640, A650, A660, A635, A662, A680 (KGSL `disable_tseskip`) | KGSL disables the TSE skip / VCC cache skip. | PC_DBG_ECO_CNTL bit 9 (KGSL only, 7.6). |
| A615 family (KGSL) | UCHE_GBIF_GX_CONFIG must be restored after IFPC. | Included in KGSL's power-up list (7.6). |

## 17. Kernel-to-user interface

The reference user space (Mesa freedreno/turnip) uses the MSM DRM interface. Values that are A6xx-specific:

| Parameter (DRM_MSM_GET_PARAM) | Value on A6xx |
|---|---|
| MSM_PARAM_GPU_ID (0x01) | revn (610, 615, 618, 619, 630, 640, 650, 660, 680); 0 for parts identified only by chip id. |
| MSM_PARAM_GMEM_SIZE (0x02) | GMEM bytes from section 1.2. |
| MSM_PARAM_CHIP_ID (0x03) | chip id; when revn is 0 the speed bin (16 bits) is placed in bits [47:32]. |
| MSM_PARAM_MAX_FREQ (0x04) | Highest OPP frequency. |
| MSM_PARAM_TIMESTAMP (0x05) | GMU always-on counter (CP_ALWAYS_ON_COUNTER without GMU). |
| MSM_PARAM_GMEM_BASE (0x06) | 0x100000 on GEN1/GEN2, 0 on GEN3/GEN4. |
| MSM_PARAM_PRIORITIES (0x07) | Number of rings times 3 (three scheduler priorities per ring): 3 on A6xx by default. A submit queue priority p selects ring p / 3 and scheduler priority p % 3 (0 = high). |
| MSM_PARAM_FAULTS / SUSPENDS (0x09 / 0x0a) | Counters. |
| MSM_PARAM_VA_START / VA_SIZE (0x0e / 0x0f) | 0x100000000; size 4 GiB on 4GB_VA parts, otherwise 2^IAS - 4 GiB (section 9.1). Only valid with per-process page tables (EINVAL otherwise). |
| MSM_PARAM_HIGHEST_BANK_BIT / UBWC_SWIZZLE / MACROTILE_MODE | ENOENT when the platform has no UBWC configuration entry. |
| MSM_PARAM_HIGHEST_BANK_BIT (0x10) | HBB (section 7.5). |
| MSM_PARAM_UBWC_SWIZZLE (0x12) | Enabled swizzle levels mask. |
| MSM_PARAM_MACROTILE_MODE (0x13) | 1 for UBWC 3.1+. |
| MSM_PARAM_UCHE_TRAP_BASE (0x14) | 0x0001fffffffff000. |

Other ioctls: GEM_NEW (flags MSM_BO_WC, MSM_BO_CACHED, MSM_BO_CACHED_COHERENT (only HAS_CACHED_COHERENT parts),
MSM_BO_GPU_READONLY, MSM_BO_SCANOUT), GEM_INFO (iova, offsets, names), GEM_SUBMIT (command buffers of type BUF,
IB_TARGET_BUF, CTX_RESTORE_BUF; fences, syncobjs), WAIT_FENCE, SUBMITQUEUE_NEW (priority selects the ring),
VM_BIND (user-managed address space after SET_PARAM EN_VM_BIND).

## 18. Implementation checklist

1. Parse the device tree: chip id, machine match, GMU or wrapper, MMU-500, regions, interrupt, zap node, speed bin.
2. Load the SQE firmware, check its version, copy it (minus the header dword) into a GPU read-only buffer.
3. Bring up the GMU (AdrenoGmu.md) or the wrapper clocks and power domains.
4. Allocate ring, memptrs, read-pointer shadow (APRIV or WHERE_AM_I), and map them privileged.
5. Program the system cache.
6. Run hw_init (7.2), including HWCG, protect table, UBWC, CP start, CP_ME_INIT and leaving secure mode.
7. Implement fenced writes and the OOB vote discipline.
8. Implement submission (10.2), the page-table switch (10.4) and per-process SMMU page tables.
9. Implement the interrupt handler, fence retirement, hang detection with progress check, SMMU fault decoding.
10. Implement bus halt, soft reset and full recovery.
11. Implement suspend/resume (shadow and preemption-record reset).
12. Report the user-space parameters of section 17 exactly.
13. In user space: surface layout (9.4), descriptors (11.11), GMEM layout and binning (11.3-11.5), CCU placement,
    LRZ, resolves, events and flush rules, the 2D engine and compute dispatch.
14. Optional: crash dumper and debug-bus state capture; performance counters.
15. Optional, following KGSL: IFPC with the power-up register list and the spin-locked CP_ME_INIT field (7.6), and
    multi-ring preemption with its per-submit packets (10.8); RGMU support for A612 (15.2).

## 19. Open gaps

Sources searched for every item: Linux, Mesa, Qualcomm KGSL `qcom-graphics-kernel` (25f92a7d) and its newer copies
`qcom-graphics-kernel-lnx16` / `kgsl-gen8` (7f4e7b2, which add A611, A622, A642, A643, A702 and A704 but still no
A605, A608 or A613), the older KGSL trees under `reference/` (`msm-3.4-kgsl`, `kgsl-msm8994`, `kgsl-apq8084`),
linux-firmware headers, and a web search by hardware name. Each gap carries its class.

**No public source.**

- **A605, A608, A613.** Only Mesa's device table names them (A605 with A610; A608 and A613 with A612). No Linux or
  KGSL tree has a catalog entry, so their chip ids, firmware names, zap images, protect, HWCG and GBIF tables, CGC
  values and hang-detect values are unknown. Experiment: on a device with one of them, read the device-tree
  `compatible` / chip id and the firmware names its vendor kernel loads, then boot with the A610 (A605) or A612
  (A608/A613) values and compare RBBM_STATUS, the protect-fault behaviour and clock-gating status (RBBM_CLOCK_CNTL
  read-back) against those parts.
- **CP_ME_INIT field 7.** The payload of the plain register init list (bit 7) is not built by any Linux, KGSL
  (A3xx-A7xx) or Mesa source. A driver does not need it: bit 8 (the spin-locked list, 7.6) covers the same purpose.
  Experiment: send CP_ME_INIT with only bit 7 set and a varying number of payload dwords and watch for
  CP_OPCODE_ERROR / the read pointer.
- **ACPI (Windows-on-Arm).** No reference tree enumerates the GPU from ACPI (Linux and KGSL are device-tree only) and
  a web search found no published `_HID` or resource layout for the Adreno device. Experiment: dump the DSDT of a
  Snapdragon 8cx / 7c laptop (`acpidump`) and map the GPU, GMU and SMMU devices' resources to the device-tree regions
  of section 4.1.

**Hardware internal, not needed by a driver.**

- **Magic registers.** The meaning of most bits of the per-chip "magic" registers (AdrenoA6xx.Tables.md section 3),
  PC_POWER_CNTL, VFD_POWER_CNTL, RB_RBP_CNTL, RB_DBG_ECO_CNTL, UCHE_UNKNOWN_0E12, the HWCG table values, the
  PC_DBG_ECO_CNTL threshold field, GBIF_CX_CONFIG [9:6] on A662, UCHE_GBIF_GX_CONFIG 0x010200f9 and CP_CHICKEN_DBG
  bits other than bit 2 is not described by any source; only the fields listed in 11.1 and 7.6 are named. A driver
  writes the listed values unchanged, as both Linux and KGSL do, and needs no further meaning. Experiment if wanted:
  toggle one bit at a time while running the dEQP subsets that exercise the block (dEQP-VK.draw, .renderpass,
  .texture) and record hangs, corruption and performance-counter changes.
- **Register access direction.** The register database records no read-only / write-only / read-write attribute,
  and neither KGSL's `a6xx_reg.h` nor Linux adds one. A driver only reads registers documented as status and writes
  the ones the sequences write, so it does not need the attribute. Experiment: write a known pattern to each
  register with GX on, read it back, and restore the value (skip the CP, RBBM_SW_RESET and halt registers).
- **SQE microcode internals.** The microcode's own algorithms (what each opcode handler does step by step, the
  meaning of SQE control registers beyond those Mesa's qrisc tools name) are only available by disassembling the
  firmware with Mesa's tools. The driver loads the image unchanged (8.1) and talks to it only through the packets.

**Needs a hardware test** (a source documents the behaviour, but nothing was run on hardware):

- Every sequence in this document: nothing here was measured; all values come from Linux, Mesa and KGSL.
- Preemption on A6xx: KGSL documents and enables it (10.8), Linux does not (10.7). Test: run two rings of different
  priority with KGSL's sequence and check that CP_SW arrives, CP_CONTEXT_SWITCH_CNTL bit 0 clears and both rings'
  results are correct; then repeat with Linux's sequence to confirm that it is incomplete.
- CP_ME_INIT bit 4 (draw-call filter range) on A6xx: the two-dword start/end (inclusive) payload comes from KGSL's
  A5xx code, which never sets the bit. Test: send CP_ME_INIT with bit 4 and a range that excludes draw 0, and check
  whether draws outside the range are skipped.
- Tiling and UBWC swizzle (9.4): documented only from Mesa's CPU tiling code and its tests. Test: render a gradient
  with the GPU into a TILE6_3 / UBWC surface and compare it byte for byte with Mesa's CPU tiler output.
- CCU placement (11.4): the overlap rule comes from Turnip; Gallium does not follow it for CP_BLIT resolves. Test: a
  GMEM pass whose bins reach into the colour-cache area and that resolves with CP_BLIT, comparing against sysmem
  rendering.
- Bus halt after a timeout (15.5): Linux ignores the timeout and power-cycles; KGSL's GMU path power-cycles whatever
  the halt did, while its no-GMU path gives up (and stops the kernel) when the halt times out. Whether a soft reset
  alone is enough after a failed halt is untested. Test: force a halt timeout (halt with a CP job stalled on an SMMU
  fault) and try a soft reset first.
- KGSL-versus-Linux values (7.6, AdrenoA6xx.Kgsl.md): hang-detect counts, prim_fifo thresholds, ROQ thresholds on
  A620/A621/A635, the two HWCG entries, the protect ranges and CGC delay/hysteresis on SM7150 A618 differ. Both
  drivers ship; which is better is a measurement (hang-detect false positives, power, performance).
- Buffer-descriptor dwords 7-8 read by RESBASE (11.11): Mesa's ISA description states it; confirm by reading a
  stored value back through RESBASE in a compute shader.

**Maintenance note.** AdrenoA6xx.Tables.md, "Raw magic register values", carries one hand-edited sentence (a pointer
to 11.1 and this section) because its generator was not available; regenerating that companion would revert it.
