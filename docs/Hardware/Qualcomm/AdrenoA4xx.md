# Qualcomm Adreno A4xx (A405, A418, A420, A430)

The fourth Adreno generation. It keeps the A3xx command processor model (a PM4 ring of type-0, type-2 and type-3 packets, two
microcode engines called PFP and ME, loaded by the kernel at every power-up) and the ir3 shader ISA. On top of that it adds
tessellation and geometry stages, compute with storage buffers and images, and a reorganised register map. This document describes
the hardware well enough to write a kernel driver and a Gallium-class user-mode driver without the Linux or Mesa sources.

Companion files:

- [AdrenoA4xx.Registers.md](AdrenoA4xx.Registers.md): every register with its offset and bit fields, the descriptor layouts
  (sampler, texture, SSBO), every enumeration and the performance-counter selects.
- [AdrenoA4xx.Formats.md](AdrenoA4xx.Formats.md): the format table (vertex fetch, texture, render target and swap codes per API
  format).
- [AdrenoA4xx.VendorKernel.md](AdrenoA4xx.VendorKernel.md): facts known only from Qualcomm's downstream KGSL driver: registers the
  mainline database lacks, the KGSL interrupt names, performance-counter wiring and A420 counter defects, debug-bus block IDs and
  extra crash-dump ranges.

Related documents: [AdrenoCommandStream.md](AdrenoCommandStream.md) (PM4 packet encoding, shared by all generations),
[Ir3ShaderIsa.md](Ir3ShaderIsa.md) (the shader instruction set), [AdrenoA3xx.md](AdrenoA3xx.md) (the previous generation, which
shares the CP and much of the pipeline), [AdrenoA5xx.md](AdrenoA5xx.md) (the next generation), [AdrenoA2xx.md](AdrenoA2xx.md),
[DisplayMdpDpu.md](DisplayMdpDpu.md) (scan-out, which is a separate block) and [AdrenoGmu.md](AdrenoGmu.md) (A4xx has no GMU; that
document applies from A6xx on).

## 1. Scope and identification

| Chip | Chip ID | `revn` (GPU ID) | GMEM | SoCs | Notes |
|---|---|---|---|---|---|
| A405 | 0x04000500 | 405 | 256 KiB internal | MSM8939, MSM8929 (KGSL device tree) | No CCU blocks, one SP/TP/RB instance, different VBIF revision (0x20050000), SMMU-500 instead of the msm-iommu-v1 |
| A418 | 0x04010800 | 418 | 512 KiB in OCMEM | MSM8992 (KGSL only; not in mainline) | An A430 derivative: same VBIF values, SP/TP power collapse, 24 protect slots |
| A420 | 0x04020000 | 420 | 1.5 MiB in OCMEM | APQ8084 | Several A420-only workarounds (section 16) |
| A430 | 0x04030000, 0x04030001, 0x04030002 | 430 | 1.5 MiB in OCMEM | MSM8994 v1, v2.0, v2.1 (KGSL device tree) | SP/TP power collapse, peak-power detection on patch 1, 24 protect slots |

The chip ID is a packed 32-bit value: core (bits 31:24), major (23:16), minor (15:8), patch (7:0). The three digits of the part
number are core, major and minor: A405 is core 4, major 0, minor 5 (0x04000500); A418 is core 4, major 1, minor 8 (0x04010800); A420
is core 4, major 2, minor 0 (0x04020000); A430 is core 4, major 3, minor 0. The low byte is the patch level. A430 exists with patch
levels 0, 1 and 2: the vendor kernel tree gives MSM8994 v1 chip ID 0x04030000, MSM8994 v2.0 0x04030001 and MSM8994 v2.1 0x04030002
(KGSL `arch/arm/boot/dts/qcom/msm8994-gpu.dtsi`, `msm8994-v2.0.dtsi`, `msm8994-v2.1.dtsi`). Patch levels 0 and 1 need top-level clock
gating off; patch level 1 alone has peak-power detection (section 15). The Linux catalog matches chip IDs exactly and lists only
0x04030002 for A430, so mainline runs only on MSM8994 v2.1 and its patch-level branch never runs; a new driver should accept all
three IDs and apply the workarounds. KGSL matches A4xx entries on core, major and minor with any patch level.

Sources beyond mainline: the A405 on MSM8929 comes from KGSL's `msm8929.dtsi`, which includes `msm8939.dtsi` and its GPU node
(chip ID 0x04000500); the A418 and the MSM8992/MSM8994 assignments come from KGSL's `adreno-gpulist.h` and `msm8992-gpu.dtsi` /
`msm8994-gpu.dtsi`. Mainline Linux and Mesa know no A418; Mesa would need a device entry for it.

How the kernel gets the chip ID: the GPU has no ID register that the driver trusts. `RBBM_HW_VERSION` (offset 0x0) exists, but
neither Linux nor Mesa reads it for identification. The ID comes from the device tree:

1. A compatible string `qcom,adreno-XYZ.W` (for example `qcom,adreno-405.0`) gives core X, major Y, minor Z, patch W, packed as
   above: 405.0 gives 0x04000500.
2. Otherwise a compatible string `qcom,adreno-` followed by eight hex digits is the chip ID itself.
3. Otherwise the legacy property `qcom,chipid` holds it.

The match against the catalog compares the whole chip ID. All parts share the microcode files, the 66 ms auto-suspend delay and
the absence of speed bins and of a secure (zap) shader. KGSL reads the ID only from the `qcom,chipid` property.

What this document does not cover:

- Display: A4xx has no display engine. Scan-out is done by the SoC's display controller (MDP); see
  [DisplayMdpDpu.md](DisplayMdpDpu.md). The GPU renders into ordinary linear buffers that the display controller reads.
- Video: the Venus video codec is a separate block with its own driver.
- The SoC IOMMU (`qcom,msm-iommu-v1`) and the OCMEM controller are separate blocks; only what the GPU driver needs from them is
  described here (section 9).

## 2. Sources

All facts come from these files. Tree versions: Mesa `3a97c266f80c1b2851ef3390827b0e915b8802db` (27.0.0-devel), Linux
`21eda3ea57c561749b61dfd15776c6da0dd9dc74` (7.4-rc7). No vendor documentation was available.

Linux (`drivers/gpu/drm/msm/` unless noted):

- `adreno/a4xx_gpu.c`, `adreno/a4xx_gpu.h`: initialization, submission, interrupts, power, recovery, crash-dump ranges.
- `adreno/a4xx_catalog.c`: chip IDs, GMEM sizes, firmware names, flags.
- `adreno/adreno_device.c`, `adreno/adreno_gpu.c`, `adreno/adreno_gpu.h`: chip ID parsing, firmware loading, `GET_PARAM`, OCMEM
  allocation, VM creation, ring flush.
- `msm_gpu.c`, `msm_gpu.h`, `msm_ringbuffer.h`: clock and regulator handling, ring size, hang check period, the shared memory
  block the CP writes fences into.
- `registers/adreno/a4xx.xml`, `adreno_common.xml`, `adreno_pm4.xml`: register database (identical to Mesa's apart from a few
  fields Mesa added for private memory).
- `include/uapi/drm/msm_drm.h`: the user interface.
- `drivers/soc/qcom/ocmem.c`: the OCMEM allocator.
- `Documentation/devicetree/bindings/display/msm/gpu.yaml`, `arch/arm64/boot/dts/qcom/msm8939.dtsi`: device tree.

Mesa:

- `src/freedreno/registers/adreno/a4xx.xml`, `adreno_common.xml`, `adreno_pm4.xml`: register and packet database.
- `src/gallium/drivers/freedreno/a4xx/*`: the A4xx Gallium driver (state emission, draws, tiling, programs, textures, formats,
  queries, compute, images).
- `src/gallium/drivers/freedreno/freedreno_gmem.c`, `freedreno_util.h`, `freedreno_texture.c`: tiling layout, packet helpers,
  border colours.
- `src/freedreno/common/freedreno_devices.py`, `freedreno_dev_info.py`, `freedreno_pm4.h`: per-chip parameters, packet headers.
- `src/freedreno/ir3/ir3_compiler.c`, `ir3_shader.c`, `ir3_context.c`, `ir3_compiler_nir.c`: A4xx-specific compiler behaviour.
- `src/freedreno/computerator/a4xx.cc`: a minimal compute dispatch.

Qualcomm's downstream kernel driver (KGSL). Mainline does not follow it in several places; where they differ, both are given and the
text says which one mainline follows. Facts from these trees are marked "(KGSL)" where they appear.

- LineageOS `android_kernel_oneplus_msm8994` (msm-3.10 kernel for MSM8994/MSM8992), commit
  `3499f4ec5d7de6b4d052454cc72c38fac4cbedd9`, sparse clone in `reference/kgsl-msm8994`:
  - `drivers/gpu/msm/adreno-gpulist.h`: the A4xx parts, features, GMEM sizes, microcode jump-table and bootstrap sizes.
  - `drivers/gpu/msm/adreno_a4xx.c`, `a4xx_reg.h`: start sequence, VBIF tables, protection list, SP/TP power collapse, peak-power
    detection, performance counters, the power-on fixup shader, interrupt handling.
  - `drivers/gpu/msm/adreno_a4xx_snapshot.c`: debug bus, shader memory, crash-dump ranges.
  - `drivers/gpu/msm/adreno_a3xx.c` (`a3xx_rb_init`, shared with A4xx), `adreno_ringbuffer.c` (microcode load and bootstrap,
    submission), `adreno.c`, `adreno.h` (protect-register encoding, soft reset, VBIF halt), `adreno_iommu.c`, `kgsl_iommu.c`,
    `kgsl_iommu.h` (per-process page-table switching), `kgsl.c` (cache maintenance).
  - `drivers/soc/qcom/ocmem_core.c`, `ocmem.c`: the downstream OCMEM driver.
  - `arch/arm/boot/dts/qcom/msm8994-gpu.dtsi`, `msm8994-v2.0.dtsi`, `msm8994-v2.1.dtsi`, `msm8992-gpu.dtsi`, `msm8939-gpu.dtsi`,
    `msm8939-iommu.dtsi`, `msm8994-iommu.dtsi`, `msm8994.dtsi`, `msm8992.dtsi`, `msm8929.dtsi`: device-tree nodes.
- LineageOS `android_kernel_samsung_apq8084`, commit `45470c5e5fde343926188c3e78a3c652c81408cb`, sparse clone in
  `reference/kgsl-apq8084`: `drivers/gpu/msm/adreno_a4xx.c`, `a4xx_reg.h`, `adreno_ringbuffer.c` (the `CP_INTERRUPT` at the end of
  each submission) and `arch/arm/boot/dts/qcom/apq8084-gpu.dtsi`, `apq8084.dtsi` (A420 node, OCMEM), plus
  `arch/arm/mach-msm/clock-8084.c` read from the same commit (the GPU and OCMEM clock bindings by device name).
- In the MSM8994 tree also: `arch/arm/boot/dts/qcom/msm-iommu-v1.dtsi`, `msm-iommu-v2.dtsi`, `apq8084-iommu.dtsi`,
  `msm8992-iommu.dtsi` (GPU IOMMU banks and stream IDs), `drivers/gpu/msm/a3xx_reg.h` (the `CP_INTERRUPT` mask bits), `kgsl_mmu.c`
  (global mappings).
- CyanogenMod `android_kernel_google_msm` (msm-3.4), `drivers/gpu/msm/adreno_a2xx.c` `a2xx_rb_init`: the annotated ME_INIT field
  layout that A3xx and A4xx reuse.
- linux-firmware `qcom/a420_pfp.fw` and `qcom/a420_pm4.fw` headers (read only, not executed): version words.

## 3. Hardware overview

The GPU is a tile-based renderer with an optional hardware binning pass. A frame is split into bins (tiles) small enough that all
colour and depth targets of one bin fit in GMEM, a fast on-chip (A405) or on-SoC (A420, OCMEM) memory. Each bin is rendered into
GMEM and then resolved (copied) to system memory. A direct-to-memory ("system memory" or "bypass") mode also exists.

Blocks (the block name is also the register-name prefix):

| Block | Function |
|---|---|
| RBBM | Register bus master: register access from the CPU, software reset, interrupts, clock gating control, power counters, the performance-counter bank, idle and busy status. |
| CP | Command processor: two microcoded engines. PFP (prefetch parser) reads the ring and indirect buffers; ME (micro engine) executes packets. Holds scratch registers, register protection and the ring pointers. |
| VBIF | Memory bus interface to the SoC fabric (AXI). Holds outstanding-request limits and QoS arbitration. |
| UCHE | Unified L2 cache in front of VBIF. Vertex fetch has its own way allocation (`UCHE_CACHE_WAYS_VFD`); the driver invalidates it after changing buffers. |
| PC | Primitive control: draw initiator, index fetch, primitive restart, tessellation parameters, visibility stream reading. |
| VFD | Vertex fetch and decode: up to 32 fetch instructions and 32 decode instructions that load attributes into shader registers. |
| VPC | Varying packing between the geometry stages and the fragment stage. |
| SP | Shader processors running ir3 code for VS, HS, DS, GS, FS and CS. |
| HLSQ | Shader sequencer: loads constants and instructions into the SP, dispatches compute work groups. |
| TPL1 | Texture pipe: samplers and texture descriptors, border colours. |
| GRAS | Rasterizer: clipping, viewport, setup (TSE), rasterization (RAS), scissors, polygon offset. |
| RB | Render backend: blending, depth and stencil, MRT setup, GMEM management, resolve (copy from GMEM). |
| CCU | Colour cache units inside RB (A420, A430; A405 has none). |
| VSC | Visibility stream compressor: writes per-pipe visibility streams during the binning pass. |

Key numbers (from Mesa's device info, its A4xx driver and the ir3 compiler):

| Property | Value |
|---|---|
| Render targets | 8 |
| GMEM tile alignment | 32 x 32 pixels |
| Largest bin | 1024 wide, 992 high |
| VSC pipes | 8 |
| Shader instruction memory | 64 units of 16 instructions (1024 instructions shared between the VS and FS slots) |
| Constant memory | 128 units of 4 vec4 (512 vec4), split between stages by the driver |
| Compute shared memory | 32 KiB |
| SP cores | A405: 1 SP, 1 TPL1, 1 RB; A418, A420, A430: 4 of each, plus 4 CCU and 4 MARB (KGSL debug-bus and shader-memory dump lists, `adreno_a4xx_snapshot.c`). Mesa uses 16 only as an upper bound for private-memory sizing. |
| Fibers (threads) per SP | 256 |
| Wave granularity | 2 |
| Register file per fiber | 48 vec4 (`reg_size_vec4`) |
| Largest 2D texture | 16384 |
| Array layers | 256 |
| Samplers per stage | 16 |
| Texel buffer elements | 2^27 |
| Viewport and guard band | Viewport up to 16384 wide; guard band +-32768 pixels (A3xx: 4096 and +-8192) |
| MSAA | Not exposed by Mesa; the registers have sample-count fields (unverified whether it works) |
| Hardware clip planes | None (Mesa lowers user clip planes into the shader) |

## 4. Bus resources

MMIO: one register window. On MSM8939 (A405) it is at physical 0x01c00000, 64 KiB, named `kgsl_3d0_reg_memory`. Registers are 32
bits wide; the byte offset in the window is the dword offset times 4. The window covers the RBBM, CP, VBIF, UCHE and other global
registers. Context registers (offset 0x2000 and up) are also mapped but are written through the command stream in practice.

Interrupt: one level-triggered line, GIC SPI 33 on MSM8939, named `kgsl_3d0_irq`.

Clocks (MSM8939 order; the binding requires seven entries for A405):

| Name | MSM8939 clock | Use |
|---|---|---|
| core | GCC_OXILI_GFX3D_CLK | GPU core clock. Its rate follows the OPP table. |
| iface | GCC_OXILI_AHB_CLK | Register interface. |
| mem | GCC_OXILI_GMEM_CLK | GMEM. |
| mem_iface | GCC_BIMC_GFX_CLK | Path to DDR. |
| alt_mem_iface | GCC_BIMC_GPU_CLK | Second path to DDR. |
| gfx3d | GFX3D_CLK_SRC | Source of the core clock. |
| rbbmtimer | GCC_OXILI_TIMER_CLK | RBBM timer. The driver sets it to 19.2 MHz when powering up and to 0 when powering down. |

An optional clock named `bus` (the EBI1 clock) is enabled after the others if present.

Mainline has no device tree for APQ8084, MSM8992 or MSM8994 graphics. The vendor kernel trees give these nodes (KGSL device tree,
files listed in section 2):

| Part, SoC | Register window | Shader-memory window | IRQ | Clocks | Rails | Operating points (MHz) |
|---|---|---|---|---|---|---|
| A405, MSM8939 | 0x01c00000, 64 KiB | 0x01c20000, 64 KiB | SPI 33 | core, iface, mem, mem_iface, alt_mem_iface, gtcu_iface, gtcu, gtbu | `vdd` = OXILI GX GDSC | 550, 465, 400, 220, 19.2 |
| A420, APQ8084 | 0xfdb00000, 0x1b000 bytes | 0xfdb20000, 64 KiB | SPI 33 | core_clk = OXILI_GFX3D, iface_clk = OXILICX_AHB, rbbmtimer_clk = OXILI_RBBMTIMER (not in the node: the APQ8084 tree binds them by device name in its clock driver, `arch/arm/mach-msm/clock-8084.c`) | `vddcx` = OXILI CX GDSC, `vdd` = OXILI GX GDSC | 600, 500, 389, 300, 240, 27 (MSM8994 tree's copy); 600, 500, 389, 300, 240, 166, 27 (APQ8084 tree) |
| A430, MSM8994 | 0xfdb00000, 0x40000 bytes (covers the shader memory at +0x20000) | inside the register window | SPI 33 | core_clk = OXILI_GFX3D, iface_clk = OXILICX_AHB, rbbmtimer_clk = OXILI_RBBMTIMER | as A420 | 600, 400, 300, 150, 27 |
| A418, MSM8992 | 0xfdb00000, 0x40000 bytes | inside the register window | SPI 33 | as MSM8994 | as A420 | 600, 490, 450, 367, 300, 180, 27 |

The A420 node votes for bandwidth on two bus paths in one client (bus master 26 to slave 512, graphics to DDR; master 89 to slave 662,
graphics to OCMEM), one vote pair per GPU/bus frequency combination. The A430 and A418 nodes vote only for the DDR path in the main
client and put the OCMEM vote (89 to 662) in a separate child client, `qcom,ocmem-bus-client`, with one vote per power level
(A430: 9600000, 6400000, 4800000, 2400000, 0 KB/s for 600, 400, 300, 150 MHz and the lowest level). The mainline MSM8939 node uses `rbbmtimer`, `gfx3d` and the seven-clock binding instead of
KGSL's names; the hardware clocks are the same GCC clocks.

Power domain: OXILI_GDSC on MSM8939. Optional regulators `vdd` (GPU rail) and `vddcx` are enabled before the clocks if present.

Operating points (MSM8939): 550, 465, 400, 220 and 19.2 MHz. The kernel runs at the highest one (the "fast rate") whenever the GPU
is powered unless frequency scaling lowers it, and parks the core clock at 27 MHz when powered down.

Interconnect: paths named `gfx-mem` (required by the binding when interconnects are used) and `ocmem` (optional). The kernel asks
for a bandwidth of fast rate x 8 bytes per second on both. The MSM8939 node uses no interconnect paths.

IOMMU: the GPU's memory accesses go through the SoC IOMMU. On MSM8939 that is `gpu_iommu` at 0x01f08000 (`qcom,msm8916-iommu`,
`qcom,msm-iommu-v1`) with context bank 1 (user, IRQ SPI 241) and context bank 2 (privileged, IRQ SPI 242); the GPU node lists both.
The vendor trees describe the GPU IOMMUs this way (KGSL `msm8939-iommu.dtsi`, `msm8994-iommu.dtsi`, `apq8084-iommu.dtsi`):

| SoC | IOMMU | Global registers | Context banks (stream ID, IRQ) | Address the GPU's CP uses for it |
|---|---|---|---|---|
| APQ8084 | Qualcomm SMMU v1 (`qcom,msm-smmu-v1`, base node in `msm-iommu-v1.dtsi`), inside the GPU register window | 0xfdb10000, 64 KiB (GPU byte offset 0x10000, dword 0x4000) | 0xfdb18000 user (SID 0), 0xfdb19000 privileged (SID 1), 0xfdb1a000 spare (SID 2), all SPI 241 | dword 0x4000 + register, through type-0 packets |
| MSM8994, MSM8992 | as APQ8084 | as APQ8084 | `msm8994-iommu.dtsi` / `msm8992-iommu.dtsi` override the banks: 0xfdb18000 serves both SID 0 and SID 1, 0xfdb19000 has no stream IDs, 0xfdb1a000 is the secure bank (SID 2, SPI 241 and 240, backed by a secure memory region) | as APQ8084 |
| MSM8939 (A405) | ARM MMU-500 (`qcom,msm-smmu-v2`) | 0x01f00000 | 0x01f09000 user (SID 0, SPI 241), 0x01f0a000 privileged (SID 1, SPI 242) | GPU AHB alias at byte 0x48000, through `CP_WIDE_REG_WRITE` |

The MSM8939 numbering differs between trees: mainline names the same banks "context bank 1 and 2" of a `msm-iommu-v1` at
0x01f08000, KGSL describes an MMU-500 at 0x01f00000 whose banks sit at 0x01f09000 and 0x01f0a000. Mainline follows its own
binding; both name the user bank first and the privileged bank second. Global SMMU v1 interrupts on MSM8994 (KGSL tree): pmon SPI 38,
non-secure configuration SPI 229, secure configuration SPI 230, non-secure client SPI 231, secure client SPI 232.

OCMEM (A418, A420, A430): GMEM is a region of the SoC's OCMEM block. Mainline: the GPU node's `sram` property points at a region; the
binding's example is MSM8974's (control registers at 0xfdd00000, memory at 0xfec00000, 1.5 MiB, the GPU's region at offset 0, 1 MiB).
The upstream OCMEM driver matches only MSM8226 and MSM8974, so mainline Linux has no working A420/A430 GMEM. The vendor trees give the
layout on the A4xx SoCs (KGSL `apq8084.dtsi`, `msm8994.dtsi`, `msm8992.dtsi`):

| SoC | Control | DM (data mover) control | BR control | Memory | Macros, regions | Graphics partition | Other partitions |
|---|---|---|---|---|---|---|---|
| APQ8084 | 0xfdd00000, 8 KiB | 0xfdd02000, 8 KiB | 0xfe070000, 1 KiB | 0xfec00000, 2 MiB | 32 macros of 64 KiB, 4 regions | offset 0, 1.5 MiB (minimum 512 KiB) | video at 0x180000, 512 KiB (minimum 0x55000); low-power audio declared at the same 0x180000, 512 KiB (minimum 512 KiB) |
| MSM8994 | 0xfdd00000, 8 KiB | 0xfdd02000, 8 KiB | 0xfe039000, 1 KiB | 0xfec00000, 2 MiB | 32 macros of 64 KiB, 4 regions | offset 0, 1.5 MiB (minimum 512 KiB) | video at 0x180000, 512 KiB (minimum 0x55000) |
| MSM8992 | 0xfdd00000, 8 KiB | 0xfdd02000, 8 KiB | 0xfe070000, 1 KiB | 0xfec00000, 1 MiB | 16 macros of 64 KiB, 4 regions | offset 0, 512 KiB (minimum 512 KiB) | video at 0x80000, 512 KiB (minimum 0x55000) |

The MSM8994 and MSM8992 nodes also name the OCMEM clocks: `core_clk` = the RPM's OCMEMGX core clock, `iface_clk` = the MMSS
OCMEMCX OCMEMNOC clock (the APQ8084 tree binds the same two by device name in `clock-8084.c`). OCMEM interrupts: SPI 76 (controller)
and SPI 77 (data mover). KGSL asks the OCMEM driver for the graphics partition and puts the
offset it returns into `RB_GMEM_BASE_ADDR`; the GMEM size is the catalog size (1.5 MiB on A420 and A430, 512 KiB on A418).

## 5. Register reference

All register offsets, fields and enumerations are in [AdrenoA4xx.Registers.md](AdrenoA4xx.Registers.md). This section lists the
registers a kernel driver touches, with their dword offsets.

| Offset | Register | Use by the kernel |
|---|---|---|
| 0x0000 | RBBM_HW_VERSION | Not used for identification. |
| 0x0004-0x0091 | RBBM_CLOCK_* | Hardware clock gating (section 15); `RBBM_CLOCK_STATUS` is 0x0182. `RBBM_CLOCK_CTL` is 0x0020, `RBBM_CLOCK_CTL2` 0x0042. |
| 0x0021 | RBBM_SP_HYST_CNT | SP idle hysteresis. |
| 0x0022 | RBBM_SW_RESET_CMD | Software reset (write 1, read back, write 0). |
| 0x0023, 0x0024 | RBBM_AHB_CTL0, RBBM_AHB_CTL1 | Error reporting enables. |
| 0x002b | RBBM_WAIT_IDLE_CLOCKS_CTL | Idle detection. (`RBBM_WAIT_IDLE_CLOCKS_CTL2` is 0x01b8.) |
| 0x002f | RBBM_INTERFACE_HANG_INT_CTL | Hang detection. |
| 0x0036 | RBBM_INT_CLEAR_CMD | Interrupt acknowledge (A4XX_INT0 layout). |
| 0x0037 | RBBM_INT_0_MASK | Interrupt enables. |
| 0x003e | RBBM_RBBM_CTL | Power counter enable (0x30). |
| 0x0045 | RBBM_BLOCK_SW_RESET_CMD | Per-block reset: bit 20 CP, bit 25 HLSQ (KGSL resets the CP and then the HLSQ during a crash dump on parts other than A430, section 15). |
| 0x0098 | RBBM_POWER_CNTL_IP | A430/A418 SP/TP power rail (bit 0 SW_COLLAPSE). |
| 0x0099, 0x009a | RBBM_SP_REGFILE_SLEEP_CNTL_0/1 | SP register-file sleep. |
| 0x009c, 0x009d | RBBM_PERFCTR_CP_0_LO/HI | Always-counting GPU clock counter, used as the timestamp. |
| 0x00ae, 0x00af | RBBM_PERFCTR_RBBM_1_LO/HI | GPU busy counter. |
| 0x0170 | RBBM_PERFCTR_CTL | Performance counters on. |
| 0x017a | RBBM_GPU_BUSY_MASKED | Which blocks count as busy. |
| 0x016e, 0x016f | RBBM_ALWAYSON_COUNTER_LO/HI | Free-running always-on counter (KGSL uses it for profiling timestamps). |
| 0x017d | RBBM_INT_0_STATUS | Pending interrupts. |
| 0x018c, 0x018d | RBBM_AHB_ME_SPLIT_STATUS, RBBM_AHB_PFP_SPLIT_STATUS | AHB split-transaction state, logged on an AHB error. |
| 0x018f | RBBM_AHB_ERROR_STATUS | AHB error detail (section 14). |
| 0x0191 | RBBM_STATUS | Bit 31 GPU_BUSY, plus per-block busy bits. |
| 0x01b0 | RBBM_POWER_STATUS | Bit 20 SP_TP_PWR_ON (A430, A418). |
| 0x01b2-0x01bd | RBBM_PPD_* | Peak-power detection, A430 patch 1 (KGSL only; section 15). |
| 0x0200 | CP_RB_BASE | Ring GPU address. |
| 0x0201 | CP_RB_CNTL | Ring size, block size, read-pointer write-back control. |
| 0x0203 | CP_RB_RPTR_ADDR | Address the CP would write the read pointer to (unused: write-back is turned off). |
| 0x0204 | CP_RB_RPTR | Read pointer, in dwords. |
| 0x0205 | CP_RB_WPTR | Write pointer, in dwords. Writing it starts execution. |
| 0x020c, 0x020d | CP_ME_NRT_ADDR, CP_ME_NRT_DATA | Address and data for CP stores from the command stream (Mesa's time queries). |
| 0x0223, 0x0224 | CP_PFP_UCODE_ADDR, CP_PFP_UCODE_DATA | PFP microcode upload. |
| 0x0225, 0x0226, 0x0227 | CP_ME_RAM_WADDR, CP_ME_RAM_RADDR, CP_ME_RAM_DATA | ME microcode upload. |
| 0x022c | CP_CNTL | Bit 0 APRIV: lets the CP's own accesses use the privileged IOMMU bank (KGSL sets it around page-table switches). |
| 0x022d | CP_ME_CNTL | Bit 28 HALT, bit 29 BUSY. |
| 0x022e | CP_DEBUG | Debug and feature bits (section 7). |
| 0x022f, 0x0230 | CP_STATE_DEBUG_INDEX, CP_STATE_DEBUG_DATA | Indexed read of CP internal state (KGSL). |
| 0x0234 | CP_POWER_COLLAPSE_CNTL | SP/TP hardware power collapse enable (A430, A418; KGSL). |
| 0x0240-0x024f | CP_PROTECT[0..15] | Register protection ranges. |
| 0x0250 | CP_PROTECT_CTRL | Protection enable. |
| 0x0251-0x0258 | CP_PROTECT_REG_10..17 | Protection slots 16-23 on A430 and A418 (KGSL). |
| 0x04d8 | CP_HW_FAULT | Fault detail for the CP_HW_FAULT interrupt. |
| 0x04da | CP_PROTECT_STATUS | Fault detail for a protection fault. |
| 0x0500 | CP_PERFCTR_CP_SEL_0 | Countable for `RBBM_PERFCTR_CP_0`. |
| 0x04d2 | CP_WFI_PEND_CTR | Number of pending wait-for-idle requests; KGSL waits for it to read 1 before a page-table switch. |
| 0x0578-0x058e | CP_SCRATCH[0..22] | Scratch registers. The kernel writes the fence sequence number to scratch 2 (0x057a); Mesa uses scratch 4 for query bases and scratch 6 and 7 as debug markers. |
| 0x0cc0 | RB_GMEM_BASE_ADDR | GMEM base address >> 14. |
| 0x0e30 | HLSQ_SPTP_RDSEL | Selects the SP/TP whose shader memory the debug window shows (KGSL). |
| 0x0e83, 0x0e84 | UCHE_TRAP_BASE_LO/HI | Address that traps out-of-bounds UCHE accesses. |
| 0x0e8c | UCHE_CACHE_WAYS_VFD | Ways of the 8-way UCHE given to vertex fetch (mainline: A430 only; KGSL: all parts). |
| 0x3000 and up | VBIF_* | Bus interface tuning; `VBIF_XIN_HALT_CTRL0/1` (0x3080/0x3081) halt the bus clients before a reset. |
| 0x4000-0x7fff | SMMU v1 (APQ8084, MSM8994, MSM8992) | The GPU IOMMU's registers, reachable by the CP (section 9). |
| 0xf000-0xf802 | RBBM_SECVID_* | Content-protection (secure video) range control (A430; KGSL). |

The companion file is generated from the register database; where this table and the companion differ, the companion is right.

Register groups by offset:

- 0x0000-0x01ff: RBBM. 0x0200-0x05ff: CP. 0x0c00-0x0c5f: VSC. 0x0cc0-0x0cff: RB global. 0x0d00-0x0d1f: PC global.
  0x0e00-0x0e8f: UCHE and VFD/VPC/TPL1/SP/GRAS/HLSQ perf-counter selects. 0x3000-0x31ff: VBIF.
- 0x2000-0x23ff: context registers, grouped by block (GRAS from 0x2000, RB from 0x20a0, VPC from 0x2140, PC from 0x21c0, VFD from
  0x2200, SP from 0x22c0, TPL1 from 0x2380, HLSQ from 0x23c0); see the companion for exact boundaries.
- 0x2400-0x27ff: the second context register bank. KGSL's crash-dump lists label the GRAS, PC, VFD, SP and TPL1 ranges at 0x2000+
  "CTX 0" and the same ranges at +0x400 (GRAS, PC, VFD from 0x2400, SP from 0x26c0, TPL1 from 0x2780) "CTX 1" (KGSL
  `adreno_a4xx_snapshot.c`, `adreno_a4xx.c`). The hardware keeps two copies of the context registers so that the next draw's state
  can be loaded while the previous draw runs; type-0 writes go to 0x2000+ and the CP selects the bank, so neither driver writes the
  0x2400 copies directly. Mainline's crash-dump list reads the GRAS, PC and VFD copies (0x2400-0x26a9) without naming them.
- KGSL-only registers (performance-counter plumbing, debug bus, PPD, VBIF test bus, SECVID) are listed with their use in
  [AdrenoA4xx.VendorKernel.md](AdrenoA4xx.VendorKernel.md).

Register protection format (`CP_PROTECT[n]`), from KGSL's encoder (`adreno.h`, `adreno_set_protected_registers`) and confirmed by
decoding mainline's constants with it:

| Bits | Field |
|---|---|
| 19:0 | Base, as a byte address (dword offset x 4). KGSL masks the shifted value to 20 bits; the register database names bits 16:0 BASE_ADDR, which covers every base mainline uses; KGSL's SECVID slots (bytes 0x3d000, 0x3e000) and A405 IOMMU slot (byte 0x48000) need bits 19:17, so the database field is too narrow for them. |
| 23:20 | 0. |
| 28:24 | log2 of the range length in dword registers (0 = one register). The base should be aligned to the length. |
| 29 | Trap writes. |
| 30 | Trap reads (the KGSL value sets it too; reads by the CP of a protected range fault). |
| 31 | 0. |

So a slot value is `0x60000000 | (log2_count << 24) | (dword_offset << 2)`. Mainline programs 12 slots:

| Slot | Value | Dword range it covers | Block |
|---|---|---|---|
| 0 | 0x62000010 | 0x0004-0x0007 | RBBM (clock control) |
| 1 | 0x63000020 | 0x0008-0x000f | RBBM |
| 2 | 0x64000040 | 0x0010-0x001f | RBBM |
| 3 | 0x65000080 | 0x0020-0x003f | RBBM (reset, AHB, interrupts) |
| 4 | 0x66000100 | 0x0040-0x007f | RBBM |
| 5 | 0x64000200 | 0x0080-0x008f | RBBM |
| 6 | 0x67000800 | 0x0200-0x027f | CP (ring, microcode, protection) |
| 7 | 0x64001600 | 0x0580-0x058f | CP scratch 8-23 |
| 8 | 0x60003300 | 0x0cc0 | RB_GMEM_BASE_ADDR |
| 9 | 0x60003800 | 0x0e00 | HLSQ_TIMEOUT_THRESHOLD |
| 10 | 0x61003980 | 0x0e60-0x0e61 | VPC debug RAM select/read |
| 11 | 0x6e010000 | 0x4000-0x7fff | SMMU v1 registers |

`CP_PROTECT_CTRL` = 7 turns protection on; neither driver nor the database names its three bits, and both drivers write 7. A packet that writes a protected register raises CP_REG_PROTECT_FAULT and
halts the CP. `CP_PROTECT_STATUS` reports the fault: bit 24 set means a write, bits 19:0 hold the byte address (shift right by 2 for
the dword offset).

KGSL programs a longer list (`adreno_a4xx.c`, `a4xx_protect_init`), in this order, as (dword base, log2 count):

1. RBBM: (0x0004, 2), (0x0008, 3), (0x0010, 4), (0x0020, 5), (0x0040, 6), (0x0080, 4).
2. Only when the IOMMU is in secure mode: (0xf800, 3) SECVID_TSB_* and (0xf400, 1) SECVID_TRUST_CONTROL.
3. CP: (0x0200, 7), (0x0580, 4).
4. RB (0x0cc0, 0), HLSQ (0x0e00, 0), VPC (0x0e60, 1).
5. A420, A430 and A418: (0x2c00, 10), (0x3300, 8), (0x3400, 10), which KGSL says stop GPU accesses that the SoC's XPU (access
   protection unit) would reject. KGSL's A420 crash dump reads XPU registers at 0x2c00-0x2c95.
6. The IOMMU: (0x4000, 14) for SMMU v1; for an MMU-500 (IOMMU v2), base = the GPU's AHB alias of the IOMMU in bytes / 4 with log2
   count 10, the alias being byte 0x48000 on A405 (dword 0x12000) and byte 0xa000 on other v2 parts. Nothing is protected on SoCs
   with the older IOMMU v0.

A430 and A418 have 24 slots: 0-15 at 0x0240-0x024f, 16-23 at 0x0251-0x0258 (`CP_PROTECT_CTRL` sits between them at 0x0250). The other
parts have 16. KGSL stops with a kernel BUG if the list does not fit.

## 6. Access patterns

- Registers are 32-bit and must be accessed with 32-bit loads and stores.
- The CPU writes only global registers by MMIO (RBBM, CP, VBIF, UCHE trap base, RB_GMEM_BASE_ADDR). All rendering state is written
  from command buffers with type-0 packets (consecutive registers), `CP_REG_RMW` (read-modify-write) or `CP_LOAD_STATE4` (bulk state).
- 64-bit counters are two 32-bit registers, LO then HI. The kernel reads them with two 32-bit loads (LO first) and no retry; a driver
  that needs exact values across a LO wrap should read HI, LO, HI and retry when HI changed.
- Microcode is uploaded through address/data register pairs: write 0 to the address register, then write each dword to the data
  register; the address auto-increments.
- The ring write pointer is in dwords. Make all ring writes visible (a write memory barrier) before writing `CP_RB_WPTR`.
- The CP's read pointer is read from the `CP_RB_RPTR` register, not from memory: write-back is disabled with `CP_RB_CNTL.NO_UPDATE`
  because A430 does not update the read pointer in memory.
- Polling: idle waits busy-poll with a 1 s limit (RPTR equal to WPTR, then `RBBM_STATUS.GPU_BUSY` clear). The A430 power-up wait polls
  `RBBM_POWER_STATUS` every 5 µs with no limit in Linux; a new driver should add one.

## 7. Initialization

Power-up, in order (every resume, not only the first):

1. Enable the `vdd` and `vddcx` regulators if present, and the power domain.
2. Set the core clock to the fast rate, set `rbbmtimer` to 19.2 MHz, enable all GPU clocks, then the `bus` clock if present.
3. A430 only: write `RBBM_POWER_CNTL_IP` = 0x00778000 (SW_COLLAPSE clear) and wait until `RBBM_POWER_STATUS` bit 20 (SP_TP_PWR_ON)
   is set.
4. Run the hardware initialization below. It must run after every power-up because the GPU loses all state, microcode included.

Hardware initialization (all MMIO):

1. VBIF, per chip:

   | Register | A405 | A420 | A430, A418 |
   |---|---|---|---|
   | VBIF_ABIT_SORT | - | 0x0001001F | - |
   | VBIF_ABIT_SORT_CONF | - | 0x000000A4 | - |
   | VBIF_GATE_OFF_WRREQ_EN | - | 1 | 1 |
   | VBIF_IN_RD_LIM_CONF0 | - | 0x18181818 | 0x18181818 |
   | VBIF_IN_RD_LIM_CONF1 | - | 0x18 | 0x18 |
   | VBIF_IN_WR_LIM_CONF0 | - | 0x18181818 | 0x18181818 |
   | VBIF_IN_WR_LIM_CONF1 | - | 0x18 | 0x18 |
   | VBIF_ROUND_ROBIN_QOS_ARB | 3 | 3 | 3 |

   The A418 column is KGSL's (`adreno_a4xx.c`, which gives A418 the A430 table); mainline knows no A418. Linux refuses (BUG) any
   other A4xx; a new driver should fail the probe instead.
2. `RBBM_GPU_BUSY_MASKED` = 0xffffffff: every block contributes to the busy counter.
3. `RBBM_SP_HYST_CNT` = 0x10 and `RBBM_WAIT_IDLE_CLOCKS_CTL` = 0x10 (idle-detection hysteresis). A430 also
   `RBBM_WAIT_IDLE_CLOCKS_CTL2` = 0x30.
4. `RBBM_AHB_CTL0` = 1 and `RBBM_AHB_CTL1` = 0xa6ffffff: report AHB (register bus) errors.
5. `RBBM_RBBM_CTL` = 0x30: enable the power counters.
6. `RBBM_INTERFACE_HANG_INT_CTL` = (1 << 30) | 0xFFFF: hang detection (bit 30 enable, bits 15:0 the hang threshold in cycles),
   which records extra state in RBBM registers on a hang. KGSL also unmasks interrupt bit 24 (MISC_HANG_DETECT) so a hang raises an
   interrupt and starts recovery; mainline leaves bit 24 masked and finds hangs with its periodic timer (section 14).
7. `RB_GMEM_BASE_ADDR` = GMEM base >> 14. The base is the address the OCMEM driver hands out; that driver gives out offset 0 and turns
   it into an address relative to the OCMEM region, which is 0 for the GPU's region, so in practice the value is 0 on every part.
8. `RBBM_PERFCTR_CTL` = 1 (performance counters on) and `CP_PERFCTR_CP_SEL_0` = 0 (CP_ALWAYS_COUNT), which makes
   `RBBM_PERFCTR_CP_0` a free-running GPU clock counter.
9. `UCHE_CACHE_WAYS_VFD` = 7: vertex fetch may use 7 of the UCHE's 8 ways. Mainline writes it on A430 only; KGSL writes it on
   every A4xx part.
10. `UCHE_TRAP_BASE_LO` = 0xffff0000 and `UCHE_TRAP_BASE_HI` = 0xffff0000. Both drivers describe this as turning off L2 bypass so
    that the UCHE does not report out-of-bounds errors (mainline `a4xx_gpu.c`, KGSL `adreno_a4xx.c`, with identical values; A5xx
    writes the same value to its trap and write-through bases). No source says how the UCHE compares addresses with the trap base;
    see Open gaps.
11. `CP_DEBUG` = bit 25 (MIU_128BIT_WRITE_ENABLE), plus bit 29 on A420. KGSL names bit 29 SKIP_IB2_DISABLE (in `a4xx_start`,
    `adreno_a4xx.c`; `a4xx_reg.h` defines only the default, bit 25) and sets it on A420 alone, like mainline. KGSL additionally sets bit 14 on every part other than A420 before the microcode bootstrap and
    clears it after the bootstrap (section 8): KGSL calls bit 14 a chicken bit that disables a bootstrap speed-up on A430 and its
    derivatives. On A405, which does not bootstrap, KGSL sets it and never clears it. Mainline never sets bit 14.
12. All chips except A420: `RBBM_SP_REGFILE_SLEEP_CNTL_0` = `RBBM_SP_REGFILE_SLEEP_CNTL_1` = 0x441 (SP register-file sleep).
13. Clock gating (section 15).
14. A420: in `RBBM_CLOCK_DELAY_HLSQ`, set field EARLY_CYC (bits 22:20) to 2, keeping the other bits.
15. `CP_PROTECT_CTRL` = 7 and `CP_PROTECT[0..11]` as in section 5.
16. `RBBM_INT_0_MASK` = 0x0231EF22 (section 14).
17. A430 patch 1 (KGSL only): program peak-power detection (section 15).
18. Reset the software ring state: read pointer 0, write position at the start; if the fence value in memory is later than the last
    fence issued, discard it.
19. `CP_RB_CNTL` = 0x0800020C: BUFSZ 12 (ring of 2^12 x 8 bytes = 32 KiB), BLKSZ 2 (2^2 x 8 = 32-byte blocks), NO_UPDATE (bit 27, no
    read-pointer write-back).
20. `CP_RB_BASE` = low 32 bits of the ring's GPU address. A4xx addresses are 32-bit throughout.
21. ME microcode: `CP_ME_RAM_WADDR` = 0, then every dword of the PM4 file except the first to `CP_ME_RAM_DATA`.
22. PFP microcode: `CP_PFP_UCODE_ADDR` = 0, then every dword of the PFP file except the first to `CP_PFP_UCODE_DATA`.
23. `CP_ME_CNTL` = 0: clear HALT. The CP starts reading the ring.
24. ME_INIT: write to the ring a type-3 `CP_ME_INIT` (opcode 0x48) packet with 17 payload dwords:

    `0x000003f7, 0, 0, 0, 0x00000080, 0x00000100, 0x00000180, 0x00006600, 0x00000150, 0x0000014e, 0x00000154, 1, 0, 0, 0, 0, 0`

    then move `CP_RB_WPTR` past it and wait for idle. Failure here fails the whole initialization.

    The payload layout is the one Qualcomm's A2xx driver documents field by field (msm-3.4 `adreno_a2xx.c`, `a2xx_rb_init`); A3xx
    and A4xx reuse it (KGSL `adreno_a3xx.c`, `a3xx_rb_init`, called for both). Dword 0 is a mask saying which optional groups
    follow; each set bit adds its group, in bit order:

    | Mask bit | Group | Dwords | Value sent |
    |---|---|---|---|
    | 0 | Real-time stream control | 1 | 0 |
    | 1 | Implicit synchronisation control | 1 | 0 |
    | 2 | Register offsets used by the microcode's context shadow, 8 offsets | 8 | 0, 0x80, 0x100, 0x180, 0x6600, 0x150, 0x14e, 0x154 |
    | 3 | Instruction-memory size | 1 | (bit clear, not sent) |
    | 4 | Maximum contexts | 1 | 1 |
    | 5 | Write-confirm interval | 1 | 0 |
    | 6 | Queue (NQ) and external-memory swap | 1 | 0 |
    | 7 | Protected-mode error checking: 0x20000000 turns it on | 1 | mainline 0, KGSL 0x20000000 |
    | 8 | Header-dump enable and address (0 = off) | 1 | 0 |
    | 9 | Header-dump size | 1 | 0 |

    Mask 0x3f7 has bits 0-2 and 4-9 set: 1 + 1 + 8 + 1 + 1 + 1 + 1 + 1 + 1 = 16 dwords after the mask, 17 in all, the packet length
    both drivers use. The A2xx driver sets bit 3 as well and sends 18 dwords. The 8 context-shadow offsets are A2xx-era register
    offsets that the A3xx/A4xx microcode receives unchanged; what it does with them on A4xx is not described anywhere. The only
    difference between the drivers is payload dword 14 (0-based; the protected-mode group):
    KGSL sends 0x20000000 so that the CP checks register writes against CP_PROTECT and raises CP_REG_PROTECT_FAULT; mainline sends 0.
    A driver that relies on register protection should send 0x20000000, as KGSL does.

Probe-time work (once):

- Parse the chip ID, look it up, load the two firmware files (section 8).
- If the node has an `sram` property, allocate the full GMEM size from OCMEM for graphics (section 9).
- Get the interconnect paths and set their bandwidth.
- Create the GPU address space (section 9) and one ring of 32 KiB with its shared memory block.
- Set the auto-suspend delay to 66 ms.

## 8. Firmware

Two files, the same for every A4xx part (mainline and KGSL agree):

| File | Engine | Upload registers |
|---|---|---|
| `a420_pm4.fw` | ME (micro engine) | CP_ME_RAM_WADDR / CP_ME_RAM_DATA |
| `a420_pfp.fw` | PFP (prefetch parser) | CP_PFP_UCODE_ADDR / CP_PFP_UCODE_DATA |

- Look for each file first as `qcom/<name>`, then as `<name>`. The linux-firmware package installs them under `qcom/`.
- Format: little-endian 32-bit words. Word 0 is not uploaded; words 1 to n-1 are the microcode. Mainline logs word 0 as the
  version, but it is 0 in both linux-firmware files. KGSL reads the versions from inside the microcode instead: PM4 word 1 and PFP
  word 5 (`adreno_ringbuffer.c`). In the linux-firmware files (`a420_pm4.fw`, 9556 bytes = 2389 words; `a420_pfp.fw`, 4292 bytes =
  1073 words) these are 0x004ff065 (PM4) and 0x004ff087 (PFP).
- There is no signature check, no secure world involvement and no zap shader. The microcode is uploaded by the CPU after every
  power-up, before `CP_ME_CNTL.HALT` is cleared.
- The microcode cannot be generated; it has to come with the OS image (the Linux firmware package ships it under `qcom/`).

Microcode bootstrap (KGSL only; mainline always uploads both images through the registers as in section 7). Parts with KGSL's
USE_BOOTSTRAP feature (A420, A430, A418; not A405) load most of the microcode through the CP itself, when the PFP version is at
least 0x004ff083 (true for the shipped 0x004ff087). Per-part constants (`adreno-gpulist.h`, identical for A420, A430, A418):

| Constant | Value | Meaning |
|---|---|---|
| PM4 bootstrap size | 6 | PM4 words 1-6 are the minimal dispatcher and loader |
| PFP bootstrap size | 0x28 | PFP words 1-0x28 likewise |
| PM4 jump-table index / address | 0x901 / 0x300 | PM4 file words from 0x901 on are the jump table, loaded at ME RAM address 0x300 |
| PFP jump-table index / address | 0x401 / 0x400 | PFP file words from 0x401 on are the jump table, loaded at PFP address 0x400 |

Cold start (every power-up):

1. `CP_DEBUG` bit 14 is already set by the start sequence on parts other than A420 (section 7).
2. Upload PM4 words 1-6 to ME RAM address 0 and PFP words 1-0x28 to PFP address 0 through the address/data registers.
3. Write `CP_PFP_UCODE_ADDR` = 0x400 and `CP_PFP_UCODE_DATA` = 0x006f0009: this replaces the first PFP jump-table entry with the
   entry for the bootstrap opcode (A3xx uses address 0x200 and 0x006f0005).
4. `CP_ME_CNTL` = 0 to start the CP.
5. Write into the ring a `CP_BOOTSTRAP_UCODE` (type-3 opcode 0x6f) packet with count = PM4 words + PFP words + 4 payload dwords:
   PFP word count, PFP load address (0), PM4 word count, PM4 load address (0), then PM4 words 1..end, then PFP words 1..end. (A3xx
   sends the PFP words first.)
6. Directly after it write a `CP_REG_RMW` packet (3 payload dwords: 0x20000000 + `CP_RB_WPTR` (0x0205), 0xffffffff, 2) and a
   `CP_INTERRUPT` packet with payload 0, but set `CP_RB_WPTR` only to the end of the `CP_REG_RMW` (two dwords short). The RMW header
   dword has SRC1_ADD (bit 29) set, so it computes WPTR = (WPTR AND 0xffffffff) + 2: the CP itself moves the write pointer over the
   two-dword `CP_INTERRUPT` once it has executed the bootstrap. KGSL explains the need: on A4xx the PFP must not fetch instructions
   while its instruction RAM is being loaded (by type-0 writes from the ME), so during the load it sits in a one-instruction loop
   copying ring data to the ME.
7. Wait for idle (fail start-up otherwise), then clear `CP_DEBUG` bit 14 on parts other than A420.
8. Send ME_INIT as in section 7.

Warm start (KGSL WARM_START feature: A420, A430, A418; used after a soft reset, when the instruction RAMs keep their contents): load
only the jump tables, either with the same bootstrap packet (PM4 words from 0x901 at 0x300, PFP words from 0x401 at 0x400) or, without
bootstrap, through the address/data registers, then ME_INIT.

The ring itself is set up the same way in both drivers (KGSL: `CP_RB_CNTL` = log2(ring dwords / 2) | bit 27); KGSL fills a new ring
with 0xAA bytes.

## 9. Memory management

GPU addresses are 32 bits wide on A4xx: every packet that carries an address carries one dword, and `CP_RB_BASE`, `CP_RB_RPTR_ADDR`
and the descriptor base fields are 32-bit. Buffers must therefore be mapped below 4 GiB in the GPU address space.

The GPU has no page tables of its own. Its accesses go through the SoC IOMMU (on MSM8939 a `qcom,msm-iommu-v1` instance), which the
kernel programs like any other IOMMU client:

- Mainline: one address space for everything. Linux creates a single GPU VM over the IOMMU domain, starting at 16 MiB or the
  domain's aperture start, whichever is higher, and ending at the aperture end. The low 16 MiB are kept free. Mainline does not
  switch page tables on A4xx, so `MSM_PARAM_VA_START` and `MSM_PARAM_VA_SIZE` fail with EINVAL.
- The hardware can switch page tables from the command stream, and KGSL does so for every process (below). A new driver may do
  either; per-process tables need the CP sequence below and the IOMMU registers to be reachable by the CP.
- The context banks: the device tree gives the GPU two or three context banks (user, privileged, and on SMMU v1 a secure/spare
  bank). In KGSL (`kgsl_iommu.c`, `adreno_iommu.c`) the user bank translates every access the CP and the shader cores make on behalf
  of a submission and is the one whose TTBR0 is switched per process. The privileged bank holds a separate page table with the
  kernel's global buffers (ring, microcode copies, scratch memory) and translates the CP's own accesses while `CP_CNTL.APRIV`
  (bit 0) is set. The third bank serves content-protected (secure) buffers. The stream-ID assignment in the device tree decides
  this: in the APQ8084 tree SID 0 goes to the user bank and SID 1 to the privileged bank, but the MSM8994 and MSM8992 trees route
  both SID 0 and SID 1 to the user bank and leave the privileged bank without stream IDs (section 4), so there the CP's privileged
  accesses are also translated by the user bank, whose table must then map the kernel's global buffers too (KGSL maps its global
  buffers, except those it marks private such as the IOMMU register mapping, into every process table, `kgsl_mmu.c`). Mainline attaches one domain through the IOMMU API and
  does not set APRIV.
- A fault in the IOMMU is reported by the IOMMU's own interrupt, not by the GPU. The GPU-side signal for bad accesses is
  UCHE_OOB_ACCESS (section 14) and the UCHE trap base.
- Memory attributes: the CPU mapping of each buffer is chosen at allocation (write-combined or cached; the kernel's own buffers,
  such as microcode copies, are write-combined). Neither driver treats the GPU as I/O-coherent: KGSL offers cached CPU mappings only
  together with an explicit cache clean/invalidate request (`IOCTL_KGSL_GPUMEM_SYNC_CACHE`, `kgsl.c`); mainline cleans the pages of
  every write-combined buffer when it allocates them because, in its own words, the GPU and the display controller are not coherent
  (`msm_gem.c`), and offers the coherent cached mode (`MSM_BO_CACHED_COHERENT`) only from A6xx on. A driver must clean and invalidate
  CPU caches around GPU use of any cached buffer. (Whether the
  interconnect could snoop is a hardware question; see "Needs a hardware test".)

Per-process page-table switch (KGSL `adreno_iommu.c`; mainline does not do this). KGSL writes the following into a kernel command
buffer, submits it in "protected mode off" form (the ring gets `CP_SET_PROTECTED_MODE` 0 before it and 1 after it), and keeps the
IOMMU clocks on until it retires. The CP reaches SMMU v1 registers with type-0 packets at dword 0x4000 + (byte offset within the
SMMU / 4), the MMU-500 of A405 with `CP_WIDE_REG_WRITE` at the AHB alias. `CP_WAIT_REG_MEM` (opcode 0x3c) payload: function (3 =
equal), register, reference value, mask, poll interval (KGSL uses 0xF); the microcode turns protected mode back on after it, so each
one is followed by `CP_SET_PROTECTED_MODE` 0.

1. WFI (`CP_WAIT_FOR_IDLE`), `CP_WAIT_FOR_ME`, then `CP_CNTL` = 1 (APRIV on): the switch may touch privileged memory.
2. Idle: an indirect buffer containing only a NOP, then WFI.
3. SMMU v1 only: write 1 to a "switch needed" word in a kernel buffer (`CP_MEM_WRITE`), `CP_WAIT_MEM_WRITES`, `CP_WAIT_FOR_ME`; then
   `CP_COND_WRITE` with flags (1 << 8) | (1 << 4) | 3 (write to memory if the memory word equals the reference) comparing the "current
   page table id" word with the target id, writing 0 to the "switch needed" word if equal; `CP_WAIT_MEM_WRITES`, `CP_WAIT_FOR_ME`;
   then `CP_COND_EXEC` on the "switch needed" word around steps 4-9, so a switch to the table already in use is skipped.
4. For each SMMU instance: WFI; `CP_WAIT_REG_MEM` until `CP_WFI_PEND_CTR` (0x04d2) equals 1.
5. Halt the SMMU's micro-TLB: SMMU v1: `CP_REG_RMW` on IMPLDEF_MICRO_MMU_CTRL (global byte offset 0x2000) setting HALT (bit 2,
   0x4), then `CP_WAIT_REG_MEM` until IDLE (bit 3, 0x8) is set. MMU-500 (A405): `CP_REG_RMW` setting bit 0 of
   `VBIF_DDR_OUTPUT_RECOVERABLE_HALT_CTRL0` (dword 0x3800), then wait until `..._CTRL1` (0x3801) equals 1.
6. Write the user bank's TTBR0 (byte offset 0x20 in the bank) with the new page-table base, keeping the attribute bits of the
   default TTBR0 (SMMU v1 without LPAE: address bits 31:14).
7. MMU-500 only: clear the VBIF halt bit, `CP_WAIT_FOR_ME`.
8. TLB maintenance: TLBIALL (bank offset 0x618) = 1, TLBSYNC (0x7f0) = 0, then `CP_WAIT_REG_MEM` until TLBSTATUS (0x7f4) bit 0
   (SACTIVE) is 0.
9. SMMU v1: clear HALT with `CP_REG_RMW`. Then `CP_WAIT_FOR_ME`.
10. WFI; record the new id in the "current page table" words; clear the "switch needed" word; `CP_WAIT_MEM_WRITES`, `CP_WAIT_FOR_ME`.
11. `CP_INVALIDATE_STATE` = 0x7fff: drop every cached state base pointer, since they were translated with the old table.
12. WFI, `CP_WAIT_FOR_ME`, `CP_CNTL` = 0 (APRIV off).

SMMU v1 register map as KGSL uses it (`kgsl_iommu.h`, `kgsl_iommu.c`; byte offsets): context bank n at global base + 0x8000 +
n x 0x1000; inside a bank SCTLR 0x0, RESUME 0x8, TTBR0 0x20, TTBR1 0x28, FSR 0x58, FAR 0x60, FSYNR0 0x68, FSYNR1 0x6c, TLBIALL 0x618,
TLBSYNC 0x7f0, TLBSTATUS 0x7f4. When the CP cannot be used (the GPU is idle and no ring work is pending) KGSL writes the same
registers from the CPU instead.

GMEM:

- A405 has 256 KiB of internal GMEM. A420 and A430 have 1.5 MiB and A418 512 KiB, in each case a region of the SoC's OCMEM
  (KGSL features USES_OCMEM on A420, A430, A418), allocated at probe time.
- OCMEM allocation (when the node has `sram`): the whole GMEM size is taken for graphics in one piece, which must be a multiple of
  64 KiB. The OCMEM driver switches the covered macros to the "core on" power state and wide mode, then either asks the secure
  monitor to lock the range for graphics or, if that call is not available, writes the start and end offset to the OCMEM graphics
  MPU registers (`OCMEM_REG_GFX_MPU_START` at 0x1004, `OCMEM_REG_GFX_MPU_END` at 0x1008 in the OCMEM control block). The address
  returned is relative to the OCMEM region (0 for the first allocation), and that relative value is what goes into
  `RB_GMEM_BASE_ADDR`.
- OCMEM controller procedure in register terms (Linux's driver, byte offsets in the OCMEM control block):
  - Probe: set the OCMEM core clock to 1000 Hz. Both mainline and the downstream driver (`drivers/soc/qcom/ocmem.c` in the KGSL
    tree) make the same request with the same reason, that the OCMEM core clock runs synchronously with graphics: the number is a
    placeholder and the rate actually used is whatever the SoC clock provider rounds it to. Then enable the core and interface clocks, ask the secure monitor to
    restore the OCMEM security configuration if that call exists. Read `HW_VERSION` (0x0: major 31:28, minor 27:16, step 15:0) and
    `HW_PROFILE` (0x4: ports 3:0, macros 13:8, LAST_REGN_HALFSIZE bit 16, INTERLEAVING bit 17). Each region has ports / 2 macros
    (at most 4) of the SoC's macro size (128 KiB on MSM8974 and MSM8226; MSM8974 has 3 regions, MSM8226 1); the last region's
    macros are half size when LAST_REGN_HALFSIZE is set. Every macro starts in state CLK_OFF (4), every region in wide mode.
  - Power state: `PSGSC_CTL(i)` (region i) holds a 3-bit state per macro at bits 2:0, 6:4, 10:8 and 14:12: 0 pass-through, 1
    peripheral on, 2 core on, 4 clock off. The downstream driver (`ocmem_core.c`) defines sleep with retention as 6 (clock off +
    core on); its macro-level constant for retention with periphery on works out to 4 (clock off + "macro on", which it defines as
    0), while its whole-region preset for the same state uses 7 per macro. The two disagree; mainline uses neither and switches the GPU
    partition only between core on (2) and clock off (4). The
    register for region i is at byte offset 0x3c + 4 x i: the downstream driver (`ocmem_core.c`) uses a stride of 4, while mainline
    writes 0x3c + i, which is not dword aligned for i > 0 and is a mainline bug. Whole-region presets from the downstream driver: 0x0000
    pass-through, 0x1111 force periphery on, 0x2222 force core on (the "on" state), 0x3333 all on, 0x4444 sleep without retention
    (the "off" state), 0x6666 sleep with periphery off (retention), 0x7777 sleep with periphery on. `PSGSC_STATUS` (0x38) reports the
    state and `GEN_STATUS` (0xc) the controller status.
  - `REGION_MODE_CTL` (0x1000): one THIN-mode bit per region. Mainline puts region i's bit at bit i; the downstream driver puts it at
    bit 4 x i. They disagree; mainline follows its own layout, and the downstream layout matches the 4-bit-per-region layout of
    `PSGSC_CTL`. Both write it only when there is no secure-monitor lock call (downstream: when built for non-secure OCMEM).
  - Graphics MPU: mainline writes `GFX_MPU_START` = offset and `GFX_MPU_END` = offset + length in bytes. The downstream driver writes
    both in 4 KiB granules: START = (offset / 4096 - 1) x 4096 (0 when the offset is 0) and END = ((offset + length) / 4096) x 4096.
    For the graphics partition at offset 0, which is the only one the GPU uses, both give START 0 and END = length.
  - Allocate for graphics: mark every macro whose offset lies inside [offset, offset + length) CORE_ON and its region wide, rewrite
    the registers above, then lock the range for graphics through the secure monitor (graphics client, offset, length, wide mode)
    or, without that call, write `GFX_MPU_START` (0x1004) = offset and `GFX_MPU_END` (0x1008) = offset + length.
  - Free: the same with CLK_OFF and wide mode, then unlock through the secure monitor or write 0 to both MPU registers.
- Inside GMEM, all addresses that the driver programs (MRT bases, depth base, resolve source) are offsets from the GMEM base. Mesa
  lays out each bin as: colour buffers in MRT order, then depth, then a separate stencil plane, each aligned to 16 KiB (4 x 4 KiB
  pages) and each `cpp x bin_width x bin_height` bytes. The total must not exceed the GMEM size.

The kernel's per-ring shared memory block (allocated by the kernel, mapped for the GPU) holds the fence value the CP writes at the
end of each submission. Only the `fence` word is used on A4xx; the read-pointer word is not written by the hardware (write-back off).

Linear surface and texture layout (Mesa `fd4_layout_resource`):

- Only linear layouts are used (the texture descriptor has a TILED bit and the RB a tile mode, but Mesa never uses tiling in system
  memory, so tiled formats are unverified).
- Row pitch: width x cpp, aligned to 32 pixels, that is to `cpp << 5` bytes (cpp rounded to a power of two for the shift). Each mip
  level's pitch is the base pitch halved per level, aligned the same way. `TEX_CONST_2.PITCHALIGN` = log2(pitch alignment in
  bytes) - 5, which for the 32-pixel alignment is log2(cpp).
- Mip levels: each level's size is rows x pitch, rows counted in blocks for compressed formats. For 3D textures each level's slice
  size is aligned to 4 KiB, and from level 2 on, once the previous level's slice size is 0xf000 bytes or less, the level keeps the
  previous level's slice size instead of shrinking: the hardware derives the slice sizes of high levels itself and this is the rule
  that matches it.
- Arrays and cube maps are "layer first": each layer holds its full mip chain, and the layer stride (`TEX_CONST_3.LAYERSZ`, in
  4 KiB units) is the total chain size aligned to 4 KiB. 3D textures are "level first" like A3xx: each level holds all its slices,
  `TEX_CONST_3.LAYERSZ` is the slice size of the base level and `TEX_CONST_4.LAYERSZ` the slice size of the last level.

## 10. Command submission

Packet encoding (see [AdrenoCommandStream.md](AdrenoCommandStream.md) for the full description):

- Type 0, register write: `0x00000000 | ((count - 1) << 16) | register_offset` (offset bits 14:0), followed by `count` values for
  consecutive registers.
- Type 2, no-op: `0x80000000`, no payload.
- Type 3, command: `0xC0000000 | ((count - 1) << 16) | (opcode << 8)`, followed by `count` payload dwords.

There is one ring (Linux uses one priority level; `MSM_PARAM_PRIORITIES` is 1 x the number of scheduler priorities). Each user
submission becomes this sequence in the ring:

1. For each command buffer of type "command buffer" (and of type "context restore" if the submitting context differs from the last
   one; "IB target" buffers are only referenced from other buffers and are not emitted):
   - `CP_INDIRECT_BUFFER_PFE` (type 3, opcode 0x3f, 2 dwords): the buffer's GPU address, its size in dwords.
   - A type-2 no-op.
2. Type 0 write of the sequence number to `CP_SCRATCH_REG2` (0x057a), for debugging hangs.
3. `CP_EVENT_WRITE` (0x46, 1 dword): HLSQ_FLUSH (7).
4. `CP_WAIT_FOR_IDLE` (0x26, 1 dword): 0.
5. `CP_EVENT_WRITE` (3 dwords): `CACHE_FLUSH_TS (4) | (1 << 31)` (bit 31 requests an interrupt), the fence address in the shared
   memory block, the sequence number. When the caches are flushed the CP writes the sequence number to the fence address and raises
   CACHE_FLUSH_TS.
6. Write memory barrier, then `CP_RB_WPTR` = new write position.

Completion: on the CACHE_FLUSH_TS interrupt (or any GPU interrupt) the kernel reads the fence word and retires every submission
whose sequence number is at or below it.

Hang detection: a timer every 500 ms checks whether the fence moved while work is outstanding; if not, the GPU is hung. (Linux's
progress-based grace periods need a per-generation hook that A4xx does not have.) On a hang, run recovery (section 15). Linux then
advances the hung ring's fence by one so that the faulting submission counts as completed, retires it, and resubmits every
submission that was still pending, in order, into the freshly reset ring.

Mesa-side conventions that a driver of its own may follow or change:

- Mesa emits nested buffers with `CP_INDIRECT_BUFFER_PFE` (0x3f) for prefetchable buffers and `CP_INDIRECT_BUFFER_PFD` (0x37)
  otherwise, each followed by a type-2 no-op; both take the address and the size in dwords.
- Debug builds write a running counter to `CP_SCRATCH_REG6` around every nested buffer and to `CP_SCRATCH_REG7` around every draw,
  after a WFI, so a register dump after a hang points at the buffer and draw.
- Mesa uses `CP_SCRATCH_REG4` to hold the base address of the per-tile query results (section 11).

Type-3 opcodes the packet database lists as valid on A4xx. The ones Mesa or Linux use on A4xx are marked "used", the ones only
KGSL uses on A4xx "KGSL". For the unmarked ones no driver shows that the A4xx microcode implements them (see Open gaps):

| Opcode | Name | Notes |
|---|---|---|
| 0x10 | CP_NOP | |
| 0x11 | CP_RECORD_PFP_TIMESTAMP | |
| 0x12 | CP_WAIT_MEM_WRITES | KGSL: wait until earlier memory writes have landed |
| 0x13 | CP_WAIT_FOR_ME | KGSL: make the PFP wait for the ME to catch up |
| 0x19, 0x1a | CP_DRAW_PRED_ENABLE_GLOBAL, _LOCAL | |
| 0x21 | CP_REG_RMW | used: register, AND mask, OR value |
| 0x22 | CP_DRAW_INDX | |
| 0x23 | CP_VIZ_QUERY | |
| 0x24 | CP_DRAW_AUTO | transform-feedback draws |
| 0x25 | CP_SET_STATE | |
| 0x26 | CP_WAIT_FOR_IDLE | used |
| 0x28 | CP_DRAW_INDIRECT | used |
| 0x29 | CP_DRAW_INDX_INDIRECT | used |
| 0x2d | CP_SET_CONSTANT | used by Mesa's occlusion query although the database tags it A2xx-only; KGSL's optional indirect-buffer checker accepts it, and KGSL itself emits it on A3xx only |
| 0x2f | CP_SET_BIN_DATA | used |
| 0x30 | CP_LOAD_STATE4 | used |
| 0x31 | CP_RUN_OPENCL | KGSL calls it CP_EXEC_CL: it starts an OpenCL-style dispatch described by the `HLSQ_CL_*` registers (NDRANGE, kernel group counts, control), payload one dword 0; KGSL's power-on fixup uses it (section 15). Mesa's compute tool also emits it after `CP_EXEC_CS`. |
| 0x33 | CP_EXEC_CS | used |
| 0x34, 0x35, 0x36 | CP_DRAW_INDX_BIN, CP_DRAW_INDX_2_BIN, CP_DRAW_INDX_2 | |
| 0x37 | CP_INDIRECT_BUFFER_PFD | used |
| 0x38 | CP_DRAW_INDX_OFFSET | used, the main draw packet |
| 0x3a | CP_COND_INDIRECT_BUFFER_PFE | |
| 0x3b | CP_INVALIDATE_STATE | used |
| 0x3c | CP_WAIT_REG_MEM | KGSL |
| 0x3d | CP_MEM_WRITE | used |
| 0x3e | CP_REG_TO_MEM | used |
| 0x3f | CP_INDIRECT_BUFFER_PFE | used; the database names 0x3f CP_INDIRECT_BUFFER for all generations and tags the _PFE alias A5xx, but the packet is the same |
| 0x40 | CP_INTERRUPT | KGSL (microcode bootstrap) |
| 0x41 | CP_EXEC_CS_INDIRECT | used |
| 0x42 | CP_MEM_TO_REG | used |
| 0x43 | CP_SET_DRAW_STATE | used (only to disable all groups) |
| 0x44 | CP_COND_EXEC | KGSL |
| 0x45 | CP_COND_WRITE | KGSL |
| 0x46 | CP_EVENT_WRITE | used |
| 0x47 | CP_COND_REG_EXEC | |
| 0x48 | CP_ME_INIT | used by the kernel |
| 0x4a | CP_SET_SHADER_BASES / CP_REG_TO_SCRATCH | |
| 0x4b | CP_SET_DRAW_INIT_FLAGS | |
| 0x4c | CP_SET_BIN | used by Mesa on A4xx although the database tags it A2xx-only |
| 0x4d | CP_SCRATCH_TO_REG | |
| 0x4e | CP_SET_DRAW_PREDICATE | |
| 0x4f | CP_MEM_WRITE_CNTR | |
| 0x50, 0x51 | CP_SET_BIN_MASK, CP_SET_BIN_SELECT | |
| 0x52, 0x53 | CP_WAIT_REG_EQ, CP_WAIT_REG_GTE | |
| 0x5c, 0x5d | CP_WAIT_UNTIL_READ, CP_WAIT_IB_PFD_COMPLETE | |
| 0x5e | CP_CONTEXT_UPDATE | |
| 0x5f | CP_SET_PROTECTED_MODE | KGSL |
| 0x66 | CP_SET_SECURE_MODE | |
| 0x6f | CP_BOOTSTRAP_UCODE | KGSL (section 8) |
| 0x71 | CP_TEST_TWO_MEMS | |
| 0x73 | CP_MEM_TO_MEM | used by Mesa on A4xx (32-bit form, see below) although the database tags it A5xx and later; unverified |
| 0x74 | CP_WIDE_REG_WRITE | KGSL: writes a register whose offset does not fit a type-0 header (15 bits) |
| 0x78 | CP_REG_WR_NO_CTXT | |

Payloads of the packets a driver needs (A4xx forms, all addresses 32-bit):

| Packet | Payload |
|---|---|
| CP_EVENT_WRITE | dword 0: event (bits 7:0), TIMESTAMP (bit 30), IRQ (bit 31). For timestamp events: dword 1 address, dword 2 value. |
| CP_REG_RMW | dword 0: register (bits 17:0); dword 1: AND mask; dword 2: OR value. The register becomes (old & mask) \| value. |
| CP_REG_TO_MEM | dword 0: register (bits 17:0), count (bits 29:18), 64-bit (bit 30), accumulate: add to the value in memory (bit 31); dword 1: destination. The database says max(CNT, 1) registers are copied and that the 64-bit flag rounds the copy up to a whole 64-bit unit. Mesa writes count 2 with the 64-bit bit for a LO/HI pair and count 0 for one register (unverified on A4xx beyond that use). |
| CP_MEM_TO_REG | dword 0: register; dword 1: source address. |
| CP_MEM_WRITE | dword 0: address; then the dwords to write. |
| CP_MEM_TO_MEM | dword 0: flags (0 for a plain copy); dword 1: destination; dword 2: source. One dword per packet as Mesa uses it. |
| CP_WAIT_FOR_IDLE | one dword, 0. |
| CP_INVALIDATE_STATE | one dword, a mask of state groups whose cached base pointers the CP drops. KGSL writes 0x7fff (bits 14:0, which it describes as invalidating all base pointers) after a page-table switch; Mesa writes 0x1000 (bit 12 alone) at the start of every batch. Which state each bit covers is not given by any source. |
| CP_WAIT_REG_MEM | 5 dwords: function (bits 2:0: 0 always, 1 <, 2 <=, 3 ==, 4 !=, 5 >=, 6 >; bit 4 poll memory instead of a register), poll address or register, reference, mask, delay between polls in cycles. Waits until (value & mask) compares true with the reference. KGSL notes that the A4xx microcode turns protected mode on again after this packet. |
| CP_COND_WRITE | 6 dwords: function as above (bit 4 poll memory, bit 8 write memory), poll address or register, reference, mask, write address or register, value. Writes the value once if the comparison holds. |
| CP_COND_EXEC | 4 dwords on A4xx (32-bit addresses): condition address, timestamp address, active timestamp, number of following dwords. The database describes the test: the dwords run if the condition word is non-zero and (active timestamp - the word at the timestamp address) is below 0x80000000. KGSL passes the same word for both addresses and 1 as the timestamp, so the block runs exactly when that word is 1. |
| CP_SET_PROTECTED_MODE | one dword: 0 turns the CP_PROTECT checks off, 1 on. KGSL brackets every privileged sequence with 0 and 1. |
| CP_WIDE_REG_WRITE | 2 dwords: register offset (full width), value. |
| CP_INTERRUPT | one dword, a mask of the CP interrupts to raise: bit 31 RB, bit 30 IB1, bit 29 IB2 (KGSL `a3xx_reg.h`, the same bits as the A2xx `CP_INT_CNTL` RB_INT/IB1_INT/IB2_INT masks in msm-3.4 `a2xx_reg.h`). The APQ8084 KGSL tree, which drives A420, ends every submission with `CP_INTERRUPT` 0x80000000 and retires work on RBBM_INT_0 bit 15 (CP_RB_INT); by the names, bits 30 and 29 raise bits 14 (CP_IB1_INT) and 13 (CP_IB2_INT). The bootstrap sequence of section 8 sends 0, which by the mask reading raises none of them. (The mapping is from the names; see "Needs a hardware test".) |
| CP_SET_DRAW_STATE | groups of: dword COUNT (15:0), DIRTY (16), DISABLE (17), DISABLE_ALL_GROUPS (18), GROUP_ID (28:24); dword address. Mesa only writes one group with DISABLE_ALL_GROUPS and address 0. |
| CP_SET_CONSTANT | as Mesa uses it: dword 0 = `(4 << 16) \| (register - 0x2000) \| (1 << 31)`, dword 1 = a source register, dword 2 = a value; with bit 31 the value plus the source register's contents is written to the context register (unverified beyond this use). |
| CP_SET_BIN | dword 0: 0; dword 1: X1 (15:0), Y1 (31:16); dword 2: X2, Y2 (inclusive bin corners). |
| CP_SET_BIN_DATA | dword 0: the pipe's visibility stream address; dword 1: address of that pipe's size word. |

Draw packets:

- `CP_DRAW_INDX_OFFSET` (0x38): dword 0 draw initiator; dword 1 instance count; dword 2 index or vertex count. Indexed draws add
  dword 3 = 0, dword 4 index buffer address (with the first index's offset applied), dword 5 index buffer size in bytes.
- Draw initiator: PRIM_TYPE (5:0), SOURCE_SELECT (7:6: 0 DMA = indexed, 2 AUTO_INDEX = non-indexed, 3 AUTO_XFB), VIS_CULL (9:8:
  0 ignore visibility, 1 use visibility), INDEX_SIZE (11:10: 0 8-bit, 1 16-bit, 2 32-bit), PATCH_TYPE (13:12), GS_ENABLE (16),
  TESS_ENABLE (17).
- Primitive types: 1 POINTLIST_PSIZE (used for points when the vertex shader writes a per-vertex point size, and for the occlusion-query
  sample draw), 2 LINELIST, 3 LINESTRIP, 4 TRILIST, 5 TRIFAN, 6 TRISTRIP, 7 LINELOOP,
  8 RECTLIST (used by resolves and blits), 9 POINTLIST (points with a fixed size), 0xa-0xd the adjacency types, 0x1f-0x3e patch lists (PATCHES0 to PATCHES31).
- `CP_DRAW_INDIRECT` (0x28): initiator, address of the indirect arguments.
- `CP_DRAW_INDX_INDIRECT` (0x29): initiator, index buffer address, index buffer size in bytes (bytes left after the offset),
  address of the indirect arguments.
- `CP_DRAW_AUTO` (0x24): initiator, instance count, address of the transform-feedback vertex count, offset, stride (bits 10:0). The
  database gives the count address as 64-bit; the A4xx form is unverified and Mesa's A4xx driver does not use the packet.
- Base vertex: `VFD_INDEX_OFFSET` = index bias (indexed) or first vertex (non-indexed); the next register holds the first instance.
- Primitive restart: `PC_RESTART_INDEX` = the restart index, or 0xffffffff when restart is off.

Compute dispatch: `CP_EXEC_CS` (0x33): 0, groups X, groups Y, groups Z. Indirect: emit `CP_EVENT_WRITE` CACHE_FLUSH and a WFI, then
`CP_EXEC_CS_INDIRECT` (0x41): 0, address of the three group counts, local size (X-1 in bits 11:2, Y-1 in 21:12, Z-1 in 31:22).

## 11. Rendering and compute state

This section describes how to drive the 3D pipeline: per-batch setup, state blocks, shaders, the tiled (GMEM) flow, resolves,
queries and compute. All register names are in the companion file.

### Batch start

Mesa writes this at the start of every batch, GMEM or system memory (values are copied from the vendor driver; where a register has
no known meaning, copy the value, do not derive it):

| Register | Value |
|---|---|
| RBBM_PERFCTR_CTL | 1 |
| GRAS_DEBUG_ECO_CONTROL | 0 |
| SP_MODE_CONTROL | 0x1e |
| TPL1_TP_MODE_CONTROL | 0x3a |
| UNKNOWN_0D01 | 1 |
| UNKNOWN_0E42 | 0 |
| UCHE_CACHE_WAYS_VFD | 7 |
| UCHE_CACHE_MODE_CONTROL | 0 |
| UCHE_INVALIDATE0, UCHE_INVALIDATE1 | 0, 0x12 (invalidate the UCHE) |
| HLSQ_MODE_CONTROL | 3 |
| UNKNOWN_0CC5 | 6 |
| UNKNOWN_0CC6 | 0 |
| UNKNOWN_0EC2 | 0x40000 |
| UNKNOWN_2001 | 0 |
| CP_INVALIDATE_STATE packet | 0x1000 |
| UNKNOWN_20EF | 0 |
| 0x20f0-0x20f3 (one type-0 packet of 4 dwords starting at RB_BLEND_RED) | 0, 0, 0, 0x3c0000ff (see below) |
| UNKNOWN_2152 .. UNKNOWN_2157 | 0 |
| UNKNOWN_21C3 | 0x1d |
| PC_GS_PARAM | 0 |
| UNKNOWN_21E6 | 1 |
| PC_HS_PARAM | 0 |
| UNKNOWN_22D7 | 0 |
| TPL1_TP_TEX_OFFSET | 0 |
| TPL1_TP_TEX_COUNT | VS = 16, others 0 |
| TPL1_TP_FS_TEX_COUNT | 16 |
| CP_SET_DRAW_STATE | one group: COUNT 0, DISABLE_ALL_GROUPS, address 0 |
| GRAS_SC_CONTROL | RENDER_MODE rendering pass, MSAA_DISABLE, one sample |
| RB_MSAA_CONTROL | DISABLE, one sample |
| GRAS_CL_GB_CLIP_ADJ | 0 |
| RB_ALPHA_CONTROL | alpha test function ALWAYS |
| RB_FS_OUTPUT | SAMPLE_MASK 0xffff |
| GRAS_ALPHA_CONTROL | 0 |

The blend-constant registers are interleaved: RB_BLEND_RED (0x20f0), RB_BLEND_RED_F32 (0x20f1), RB_BLEND_GREEN (0x20f2),
RB_BLEND_GREEN_F32 (0x20f3), BLUE and BLUE_F32 (0x20f4, 0x20f5), ALPHA and ALPHA_F32 (0x20f6, 0x20f7). Mesa's batch-start packet
writes only four consecutive registers from 0x20f0 and builds the fourth value as if it were RB_BLEND_ALPHA (UINT field 0xff after
masking, FLOAT field fp16 1.0 = 0x3c00), so in effect RED, RED_F32 and GREEN are cleared and GREEN_F32 receives 0x3c0000ff. The
real blend constant is always rewritten with all eight registers before it matters (section "Render targets, depth and blending").
A new driver should simply write all eight registers at batch start.

The minimal compute tool uses `TPL1_TP_MODE_CONTROL` = 0x38 instead of 0x3a for compute-only work, and KGSL's compute fixup uses 2;
no source explains the field (see "Compute" below and Open gaps).

### CP_LOAD_STATE4

The packet that loads shaders, constants, samplers, textures, UBO and SSBO descriptors into a stage's state block:

- dword 0: DST_OFF (13:0, destination offset in units of the state type), STATE_SRC (17:16: 0 = data follows inline, 2 = read from
  memory), STATE_BLOCK (21:18), NUM_UNIT (31:22, number of units).
- dword 1: STATE_TYPE (1:0), EXT_SRC_ADDR (31:2, memory source address >> 2, when STATE_SRC = 2).
- Then the inline data, if any. There is no third header dword on A4xx.

State blocks: 0 VS_TEX, 1 HS_TEX, 2 DS_TEX, 3 GS_TEX, 4 FS_TEX, 5 CS_TEX, 6 UBO, 7 CS_UBO (neither UBO block is used by Mesa), 8 VS_SHADER,
9 HS_SHADER, 10 DS_SHADER, 11 GS_SHADER, 12 FS_SHADER, 13 CS_SHADER, 14 SSBO, 15 CS_SSBO.

State type is interpreted per block:

| Target | Block | STATE_TYPE | Unit |
|---|---|---|---|
| Shader instructions | xS_SHADER | 0 (ST4_SHADER) | 16 instructions (128 bytes); NUM_UNIT = instruction length in those units |
| Uniform constants | xS_SHADER | 1 (ST4_CONSTANTS) | one vec4; DST_OFF and NUM_UNIT in vec4; loads from memory must start and end on 4-vec4 boundaries |
| UBO and other buffer addresses | xS_SHADER | 1 (ST4_CONSTANTS) | Mesa passes buffer addresses to the shader as ordinary constants (one dword each, padded to a vec4 with 0xffffffff) |
| Samplers | xS_TEX | 0 (ST4_SHADER) | one 2-dword sampler (TEX_SAMP) |
| Textures, and images for loads | xS_TEX | 1 (ST4_CONSTANTS) | one 8-dword descriptor (TEX_CONST) |
| SSBOs, and images for stores | SSBO (FS) / CS_SSBO | 0 (ST4_SHADER) | 4 dwords (SSBO_0) |
| same, second part | SSBO (FS) / CS_SSBO | 1 (ST4_CONSTANTS) | 2 dwords (SSBO_1) |

Blocks 6 (UBO) and 7 (CS_UBO) are not used by either driver. The register database records these observations of the vendor
driver (unverified on A4xx): with STATE_TYPE 1 they hold UBO sizes, 16 bits per UBO, four UBOs per unit, the vendor driver putting the
VS sizes at DST_OFF 0 and the FS sizes at DST_OFF 16; the A4xx vendor driver does not load STATE_TYPE 2 (ST4_UBO, which on A5xx holds a
64-bit base per UBO), because the A4xx `ldc` instruction takes the UBO address from a register that the shader loads from the UBO
pointers placed in the constant file. Block 6 with STATE_TYPE 2 was also seen carrying, per stage, the address of a following constant
block, with DST_OFF 16 / 36 / 56 / 76 / 96 for VS / HS / DS / GS / FS (purpose unknown). Mesa's A4xx path passes UBO addresses as
ordinary constants (table above) and needs none of this.

Samplers must be loaded in pairs: Mesa always loads an even number, padding with a zeroed sampler, and loads at least one sampler
whenever textures are used. Samplers and textures always start at DST_OFF 0 and cover slots 0..n-1; an unbound slot gets an
all-zero sampler or an all-zero texture descriptor. Texture descriptors are 8 dwords: dwords 0-3 are built from the view, dword 4 holds the base address
(bits 31:5, so bases are 32-byte aligned) together with the 3D last-level layer size, dwords 5-7 are 0.

### Textures and samplers

- `TEX_SAMP` dword 0: mip filter (bit 0 "linear near" is set for linear mipmap filtering; bit 6 of dword 1, "linear far", is never
  set by Mesa), magnification and minification filter (nearest 0, linear 1, anisotropic 2: a linear filter becomes 2 whenever
  anisotropy is on), wrap S/T/R (repeat 0, clamp to edge 1, mirror repeat 2, clamp to border 3, mirror clamp 4; Mesa notes mirror
  clamp only works for power-of-two sizes, unverified), anisotropy code = number of significant bits of min(max_anisotropy / 2, 8),
  so 1x = 0, 2x = 1, 4x = 2, 8x = 3, 16x = 4, LOD bias (signed fixed point with 8 fraction bits in bits 31:19; the field width is
  unverified).
- `TEX_SAMP` dword 1: compare function (bits 3:1, the `adreno_compare_func` code, written only when depth comparison is on),
  seamless-cube off (bit 4, set when seamless filtering is not wanted), unnormalized coordinates (bit 5), max and min LOD (unsigned
  4.8 fixed point). With mipmapping off, Mesa clamps both the min and the max LOD to at most 0.125, so that the hardware can still
  choose between the minification and magnification filters while sampling only the base level.
- A sampler that uses clamp-to-border makes the stage need a border-colour buffer (below).
- `TEX_CONST_0`: TILED, SRGB, a 3-bit swizzle per channel (0 X, 1 Y, 2 Z, 3 W, 4 zero, 5 one), number of mip levels minus base,
  format (bits 28:22, codes in [AdrenoA4xx.Formats.md](AdrenoA4xx.Formats.md)), type (1D and 1D array 0, 2D, 2D array and
  rectangle 1, cube and cube array 2, 3D 3, texel buffer 4).
- `TEX_CONST_1`: width and height of the view's base level (the resource size shifted right by the first level). For texel
  buffers: the element count (buffer range / element size, at most 2^27) split, low 15 bits in WIDTH, the rest in HEIGHT,
  `TEX_CONST_2.BUFFER` set, MIPLVLS 0, and the buffer offset added to the base address.
- `TEX_CONST_2`: pitch alignment code (log2 of the pitch alignment in bytes minus 5, which is log2(cpp) for Mesa's layouts), pitch
  in bytes of the view's base level (bits 29:9), swap. `TEX_CONST_0.MIPLVLS` = last level - first level of the view.
- `TEX_CONST_3`: DEPTH = array layers of the view (1D/2D arrays), layers / 6 (cubes and cube arrays) or the minified 3D depth;
  LAYERSZ = the layer stride for arrays and cubes, the slice size of the view's base level for 3D, in 4 KiB units. 1D and 2D
  non-array textures leave dword 3 at 0. For 3D, `TEX_CONST_4.LAYERSZ` holds the slice size of the resource's last level.
- `TEX_CONST_4`: base address of the view (level and first layer offset applied), 32-byte aligned, ORed with the 3D LAYERSZ field.
- Depth/stencil sampling: X24S8_UINT is sampled as 8_8_8_8_UINT with `TEX_CONST_2.SWAP` = XYZW (3), which brings the stencil byte
  to the X channel; X32_S8X24_UINT samples the separate 8-bit stencil plane as 8_UINT.
- Border colours: a buffer with one 64-byte entry per sampler (in sampler order): bytes 0-7 the colour as four fp16 values, bytes
  16-23 as four 16-bit integers, bytes 32-47 as four fp32 values, bytes 48-63 as four 32-bit integers. A float format fills the
  fp16 and fp32 slots, a pure-integer format the 16-bit and 32-bit integer slots; each component is stored at the position of the
  format's channel it maps to (for example the alpha of A8 lands in the first slot), and for X24S8 and X32_S8X24 the stencil value
  goes to the first slot. Bytes 8-15 and 24-31 are left 0; what the hardware reads there, if anything, is unverified. The buffer's
  address goes to `TPL1_TP_VS_BORDER_COLOR_BASE_ADDR`, `TPL1_TP_FS_BORDER_COLOR_BASE_ADDR` or `TPL1_TP_CS_BORDER_COLOR_BASE_ADDR`
  (written with a type-0 packet after the samplers, only when some sampler of the stage uses clamp-to-border).
- `TPL1_TP_TEX_COUNT` and `TPL1_TP_FS_TEX_COUNT` give the number of textures per stage. For compute, `TPL1_TP_FS_TEX_COUNT.CS` is
  0x80 when images are used, otherwise the texture count.

### Vertex input

- Up to 32 fetch slots (`VFD_FETCH[i]`, 4 registers each): INSTR_0 holds FETCHSIZE (element size in bytes minus 1), BUFSTRIDE,
  INSTANCED, SWITCHNEXT; INSTR_1 the buffer address; INSTR_2 the size in bytes from that address to the buffer end; INSTR_3 the step
  rate (instance divisor, minimum 1).
- Up to 32 decode slots (`VFD_DECODE[i].INSTR`): WRITEMASK, CONSTFILL, FORMAT (vertex format code), REGID (destination register),
  INT (integer formats), SWAP, SHIFTCNT (element size in bytes), LASTCOMPVALID, SWITCHNEXT. Mesa uses one fetch and one decode per
  attribute.
- With no vertex buffers at all, emit one dummy fetch and decode, because the hardware misbehaves when configured with none: fetch
  size 0 (one byte), stride 0, any valid buffer address (Mesa points at the shader's own buffer), size 1, step rate 1; decode with
  CONSTFILL, write mask 1, format 8_UNORM, swap XYZW, destination r0.x, SHIFTCNT 1, LASTCOMPVALID; set SWITCHNEXT on both when
  vertex id, instance id or vertex count registers follow.
- `VFD_CONTROL_0` = total attribute components, plus 0xa0000 (unknown bits copied from the vendor driver), plus the decode and fetch
  instruction counts. `VFD_CONTROL_1` = MAXSTORAGE 129, the register ids that receive the vertex id and instance id.
  `VFD_CONTROL_2` = 0, `VFD_CONTROL_3` = the vertex-count register id, `VFD_CONTROL_4` = 0.
- After changing vertex buffers, invalidate the UCHE (`UCHE_INVALIDATE0/1` = 0, 0x12).

### Shaders and program state

The instruction set is ir3 ([Ir3ShaderIsa.md](Ir3ShaderIsa.md)). A4xx-specific compiler rules:

- Instructions are 64-bit. Shader lengths are counted in units of 16 instructions, and each shader is padded to that.
- Constant lengths are in units of 4 vec4 (16 dwords): a shader's constlen must be a multiple of 4 vec4.
- Flat varyings are handled by the hardware (the VPC interpolation modes below), not by the shader.
- Texture array indices get 0.5 added before sampling (A3xx does not need this).
- Private memory (stack for spills and large local arrays) is sized in 512-byte units per fiber.
- A4xx has no `sam.p` (sample with explicit projection); `resinfo` returns the size of buffer images in dwords.

Layout of the shared on-chip memories, as Mesa programs it:

- Constants: VS gets 66 units (264 vec4) at offset 0; FS gets the remaining 62 units at offset 66. HS, DS and GS use the FS offsets.
- Instructions: 64 units of 16 instructions. VS is at offset 0, FS at the top (offset 64 minus its length). If the two do not fit
  together, one or both run from external memory: the stage gets length 0 in its HLSQ control register and runs from the address in
  `SP_xS_OBJ_START`. Mesa keeps FS in the internal memory first, then VS, else neither.
- `SP_INSTR_CACHE_CTRL` = 0x7f, plus VS_BUFFER if VS is internal, FS_BUFFER if FS is internal, INSTR_BUFFER if both are.

Program registers, in Mesa's emission order (VS and FS only; HS, DS and GS are never enabled by Mesa's A4xx driver):

1. `HLSQ_UPDATE_CONTROL` = 3.
2. `HLSQ_CONTROL_0_REG` .. `HLSQ_CONTROL_4_REG` (one type-0 packet of 5 dwords):
   - CONTROL_0: FSTHREADSIZE (two quads, or four quads when the FS is compiled for the doubled thread size), CONSTMODE 1,
     FSSUPERTHREADENABLE, SPSHADERRESTART, SPCONSTFULLUPDATE.
   - CONTROL_1: VSTHREADSIZE two quads, VSSUPERTHREADENABLE, COORDREGID = register id of gl_FragCoord, ZWCOORDREGID = that id + 2
     (both r63.x = 0xfc when unused).
   - CONTROL_2: PRIMALLOCTHRESHOLD 63, SAMPLEID_REGID, SAMPLEMASK_REGID, FACEREGID.
   - CONTROL_3: register ids of the perspective-pixel, linear-pixel, perspective-centroid and linear-centroid barycentrics.
   - CONTROL_4: 0x00fcfcfc (meaning unknown).
3. `HLSQ_VS_CONTROL_REG`, `HLSQ_FS_CONTROL_REG`, `HLSQ_HS/DS/GS_CONTROL_REG` (5 consecutive registers): CONSTLENGTH and
   CONSTOBJECTOFFSET (4-vec4 units), SSBO_ENABLE when the stage uses SSBOs or images, ENABLED (VS and FS only), INSTRLENGTH and
   SHADEROBJOFFSET (16-instruction units, from the layout above; INSTRLENGTH 0 = run from memory).
4. `SP_SP_CTRL_REG` = 0x140010, plus BINNING_PASS (bit 19) when emitting the binning-pass variant.
5. `SP_INSTR_CACHE_CTRL` (above).
6. `SP_VS_LENGTH_REG` = the VS length in 16-instruction units (always the real length, even when the VS runs from memory).
7. `SP_VS_CTRL_REG0`: THREADMODE multi, HALFREGFOOTPRINT and FULLREGFOOTPRINT = highest half / full register used + 1,
   INOUTREGOVERLAP 0, THREADSIZE two quads, SUPERTHREADMODE. `SP_VS_CTRL_REG1`: CONSTLENGTH, INITIALOUTSTANDING = number of VS
   input components. `SP_VS_PARAM_REG`: POSREGID (r0.x if the VS writes no position, because the hardware misbehaves without
   one), PSIZEREGID, TOTALVSOUTVAR = number of FS varying inputs.
8. `SP_VS_OUT[i]` (i < 16): two outputs per register, each a register id and a component mask, in the order of the VS-to-FS
   linkage. `SP_VS_VPC_DST[i]` (i < 8): four output locations per register, each the FS input location + 8.
9. `SP_VS_OBJ_OFFSET_REG` (CONSTOBJECTOFFSET, SHADEROBJOFFSET), `SP_VS_OBJ_START` (instruction address), then
   `SP_VS_PVT_MEM_PARAM/ADDR/SIZE` (below).
10. FS: `SP_FS_LENGTH_REG`; `SP_FS_CTRL_REG0` (THREADMODE multi, VARYING when the FS has inputs, register footprints,
    INOUTREGOVERLAP 1, THREADSIZE, SUPERTHREADMODE, PIXLODENABLE when the FS needs pixel LOD); `SP_FS_CTRL_REG1` (CONSTLENGTH,
    bit 31 always set (meaning unknown), FACENESS, VARYING, FRAGCOORD as the FS uses them); `SP_FS_OBJ_OFFSET_REG`;
    `SP_FS_OBJ_START`; FS private memory. In the binning pass the FS is not run: length 0, footprints 0, CTRL_REG1 only
    CONSTLENGTH and bit 31, OBJ_START 0, no private memory.
11. `SP_HS_OBJ_OFFSET_REG`, `SP_DS_OBJ_OFFSET_REG`, `SP_GS_OBJ_OFFSET_REG` with the FS offsets.
12. `GRAS_CNTL`: IJ_PERSP when the FS reads the face, gl_FragCoord.zw, perspective-pixel or perspective-centroid barycentrics;
    IJ_LINEAR when it reads linear-pixel barycentrics.
13. `RB_RENDER_CONTROL2`: MSAA_SAMPLES 0, IJ_PERSP_PIXEL, IJ_PERSP_CENTROID, SIZE (set when linear-pixel barycentrics are used),
    SAMPLEID, FACENESS, SAMPLEMASK, COORD_MASK = the gl_FragCoord components read.
14. `RB_FS_OUTPUT_REG`: MRT = number of colour outputs (at least 1 when a depth/stencil buffer is bound, 0 in the binning pass),
    FRAG_WRITES_Z. `SP_FS_OUTPUT_REG`: MRT, DEPTH_ENABLE, DEPTH_REGID. `SP_FS_MRT_REG[0..7]`: REGID of the colour output (the same
    register for all eight when the shader writes a single broadcast colour), HALF_PRECISION when that is a half register,
    MRTFORMAT (the render target's colour format), COLOR_SRGB, COLOR_UINT, COLOR_SINT.
15. Varyings: `VPC_ATTR` = TOTALATTR (FS input components), THRDASSIGN 1, ENABLE when the FS has inputs, bit 30 (meaning
    unknown), PSIZE when the VS writes point size; `VPC_PACK` = NUMFPNONPOSVAR and NUMNONPOSVSVAR, both the FS input component
    count; then 8 registers each of `VPC_VARYING_INTERP_MODE` and `VPC_VARYING_PS_REPL_MODE`, 2 bits per varying component, 16
    components per register (128 in all), indexed by the component's packed input location. Interpolation mode: 0 interpolated,
    1 flat (used for flat inputs, and for colour inputs when flat shading is on), 2 the constant 0.0, 3 the constant 1.0.
    Replacement mode (point sprites): 0 none, 1 the sprite S coordinate, 2 T, 3 1 - T. A point-sprite coordinate varying (a
    texture coordinate enabled for sprite replacement, or gl_PointCoord) gets S in its first component and T, or 1 - T for
    gl_PointCoord and for the lower-left sprite origin, in its second; its third and fourth components get interpolation modes 2
    and 3. In the binning pass Mesa writes `VPC_ATTR` with only THRDASSIGN 1, bit 30 and PSIZE, `VPC_PACK` 0, and no varyings.
16. Shader code: `CP_LOAD_STATE4` of the VS if it runs from internal memory, then of the FS if it does (not in the binning pass).

Shaders are loaded with `CP_LOAD_STATE4` into their xS_SHADER block, DST_OFF 0, STATE_TYPE 0, normally from memory (STATE_SRC 2, the
shader's address in dword 1); Mesa inlines the code (STATE_SRC 0) only in a debug mode. NUM_UNIT is the length in 16-instruction
units. Shaders that run from memory are not loaded; the SP fetches them from `SP_xS_OBJ_START`.

Private memory: one buffer shared by all stages, programmed in each stage's `SP_xS_PVT_MEM_PARAM` (MEMSIZEPERITEM = per-fiber size
in 512-byte units, HWSTACKOFFSET = per-SP size), `SP_xS_PVT_MEM_ADDR` and `SP_xS_PVT_MEM_SIZE` (TOTALPVTMEMSIZE = per-SP size).
Per-SP size = per-fiber size x 256 fibers (128 for a compute shader running two-quad thread size on its own). The buffer holds that
times the number of SP cores.

### Render targets, depth and blending

- `RB_MRT[i]` (8 entries, 5 registers each, at 0x20a4 + 5i): CONTROL (READ_DEST_ENABLE bit 3, BLEND bit 4, BLEND2 bit 5, ROP_ENABLE
  bit 6, ROP_CODE 11:8, COMPONENT_ENABLE 27:24), BUF_INFO (COLOR_FORMAT 5:0, COLOR_TILE_MODE 7:6, DITHER_MODE 10:9, COLOR_SWAP
  12:11, COLOR_SRGB 13, COLOR_BUF_PITCH 31:14 = pitch in bytes >> 4), BASE, CONTROL3 (STRIDE 25:3), BLEND_CONTROL (RGB source
  factor 4:0, RGB opcode 7:5, RGB destination factor 12:8, alpha source factor 20:16, alpha opcode 23:21, alpha destination factor
  28:24).
- `emit_mrt` rule, for each of the 8 slots: in GMEM mode BASE is the GMEM offset of the buffer, tile mode 2, pitch and
  `CONTROL3.STRIDE` both = bin width x cpp; in system-memory mode BASE is the surface address (level and layer offset applied),
  tile mode 0 (linear), pitch = the surface pitch, `CONTROL3.STRIDE` = 0 (whether that is required is unverified). Unused slots get
  format 0, swap WZYX, pitch 0 and, in GMEM mode, their slot's GMEM base. The sRGB bit is set only for sRGB formats when sRGB
  decoding is wanted (never during the GMEM restore). Mesa writes BUF_INFO, BASE and CONTROL3 of one slot in a single 3-dword
  packet, and CONTROL and BLEND_CONTROL separately.
- Rendering to a Z32F_S8 surface as a colour buffer (used to restore stencil) targets its separate 8-bit stencil plane, using the
  stencil plane's GMEM base.
- `RB_RENDER_COMPONENTS` (0x20fb): 4 bits per render target (RT0 in 3:0 ... RT7 in 31:28), 0xf for every bound colour buffer, 0
  otherwise.
- Blend state per render target: the factor codes are `adreno_rb_blend_factor`, the opcodes `a3xx_rb_blend_opcode` (add =
  DST_PLUS_SRC, subtract = SRC_MINUS_DST, reverse subtract = DST_MINUS_SRC, min, max). CONTROL gets ROP_CODE (COPY unless a logic
  op is on, then the op's `a3xx_rop_code`, which matches the GL order) and ROP_ENABLE with logic ops, COMPONENT_ENABLE = the write
  mask, and READ_DEST_ENABLE | BLEND | BLEND2 when blending is on; READ_DEST_ENABLE also when the logic op reads the destination.
  Dithering sets `BUF_INFO.DITHER_MODE` = ALWAYS. For a pure-integer render target CONTROL keeps only COMPONENT_ENABLE and gets
  ROP_CODE COPY (no blending); for a format without alpha, BLEND2 is cleared. `RB_FS_OUTPUT` = ENABLE_BLEND (bit per blended
  target, 7:0) | INDEPENDENT_BLEND (bit 8) | SAMPLE_MASK 0xffff (31:16). There is no dual-source blending on A4xx (Mesa reports
  none).
- Blend constant: `RB_BLEND_RED/GREEN/BLUE/ALPHA` hold the colour as UINT (7:0, value clamped to 0..1 x 0xff), SINT (15:8, value
  clamped to -1..1 x 0x7f) and fp16 FLOAT (31:16); each is followed by an `_F32` register with the fp32 value (8 registers from
  0x20f0, interleaved).
- Depth/stencil/alpha: `RB_DEPTH_CONTROL` = ZFUNC (6:4, `adreno_compare_func`, same order as GL), Z_TEST_ENABLE and Z_READ_ENABLE
  when the depth test is on, Z_WRITE_ENABLE, Z_CLAMP_ENABLE when depth clipping is off, EARLY_Z_DISABLE when the alpha test is
  on or when the FS kills, writes depth or must not use early Z (and does not request early fragment tests), FORCE_FRAGZ_TO_FS
  when such a shader also reads gl_FragCoord. `GRAS_ALPHA_CONTROL` gets ALPHA_TEST_ENABLE in the same late-Z case and with the
  alpha test, and FORCE_FRAGZ_TO_FS like the depth control. `RB_ALPHA_CONTROL` = ALPHA_REF (7:0, ref x 255) | ALPHA_TEST (8) |
  ALPHA_TEST_FUNC; the alpha test is dropped when render target 0 is a pure-integer format. `RB_STENCIL_CONTROL` = STENCIL_READ,
  STENCIL_ENABLE, FUNC, FAIL, ZPASS, ZFAIL (and the _BF set for two-sided stencil), `RB_STENCIL_CONTROL2` = STENCIL_BUFFER when
  stencil is on, `RB_STENCILREFMASK(_BF)` = 0xff000000 | write mask | value mask | reference (the 0xff000000 is copied, meaning
  unknown).
- Depth buffer: `RB_DEPTH_INFO` (DEPTH_FORMAT 1:0: 1 = 16-bit, 2 = 24/8, 3 = 32-bit float; DEPTH_BASE 31:12 = GMEM offset in 4 KiB
  units), `RB_DEPTH_PITCH` and `RB_DEPTH_PITCH2` (both cpp x bin width in bytes, stored >> 5), `GRAS_DEPTH_CONTROL.FORMAT` (same
  code, 0 when no depth buffer). Separate stencil (with Z32F_S8X24): `RB_STENCIL_INFO` = SEPARATE_STENCIL | STENCIL_BASE (31:12,
  GMEM offset >> 12), `RB_STENCIL_PITCH` = 1 x bin width (stored >> 5). Without a depth buffer all five registers are 0.
- Viewport: a `CP_WAIT_FOR_IDLE`, then `GRAS_CL_VPORT_XOFFSET_0`, `XSCALE_0`, `YOFFSET_0`, `YSCALE_0`, `ZOFFSET_0`, `ZSCALE_0`
  (fp32, one packet). `RB_VPORT_Z_CLAMP[0]` min and max = the depth range scaled to the depth buffer: raw fp32 bits for a 32-bit
  float buffer, x 0xffff for 16-bit, x 0xffffff for 24-bit or no depth buffer.
- Scissor: `GRAS_SC_WINDOW_SCISSOR_BR` then `_TL` (X 14:0, Y 30:16 per the database), inclusive.
- Rasterizer: `GRAS_CL_CLIP_CNTL` = 0x80000 (bit 19, meaning unverified) | ZNEAR_CLIP_DISABLE | ZFAR_CLIP_DISABLE when depth
  clipping is off | ZERO_GB_SCALE_Z for the [0, 1] clip-space depth convention. `GRAS_SU_MODE_CONTROL` = CULL_FRONT, CULL_BACK,
  FRONT_CW (when front faces are clockwise), LINEHALFWIDTH (line width / 2, fixed point with 2 fraction bits), POLY_OFFSET,
  RENDERING_PASS (always set for draws). `GRAS_SU_POINT_MINMAX` (min and max point size; with per-vertex size the max is 4092,
  otherwise both equal the fixed size) and `GRAS_SU_POINT_SIZE`. `GRAS_SU_POLY_OFFSET_SCALE`, `_OFFSET` (units x 2) and `_CLAMP`
  (fp32). `PC_PRIM_VTX_CNTL` = PROVOKING_VTX_LAST (unless the first vertex provokes) | PRIMITIVE_RESTART (indexed draws with restart)
  | PSIZE (VS writes point size) | VAROUT = ceil(FS input components / 16), rounded up to even when above 1;
  `PC_PRIM_VTX_CNTL2` = front and back polygon modes (`adreno_pa_su_sc_draw`) | POLYMODE_ENABLE when either is not fill.
  `GRAS_CL_GB_CLIP_ADJ` is left 0; the guard-band size is not documented in the sources (unverified).
- Rasterizer discard: a WFI, `CP_REG_RMW` of `RB_RENDER_CONTROL` with AND mask ~DISABLE_COLOR_PIPE and OR value DISABLE_COLOR_PIPE
  (bit 5) before the draw, and the same RMW with OR value 0 after it.
- Transform feedback: A4xx has no fixed-function stream-out that Mesa uses. The compiler appends stores to the VS (main variant only,
  not the binning variant) that write the outputs to the stream-out buffers, whose addresses and the maximum vertex count are passed
  as driver constants. `CP_DRAW_AUTO` is therefore unused.

### Tiled rendering (GMEM)

Bin layout (Mesa's algorithm, which any driver can reuse). Inputs: the render area (the union of the scissors used by the batch, or
the whole framebuffer), the cpp of every colour buffer and of depth and stencil, the GMEM size; constants for A4xx: alignment 32 x 32,
largest bin 1024 x 992, 8 VSC pipes, GMEM page alignment 4 x 4 KiB = 16 KiB.

1. minx = scissor minx rounded down to 32, miny likewise; width = maxx + 1 - minx, height = maxy + 1 - miny.
2. bin size for counts (nx, ny): bin_w = align(ceil(width / nx), 32), bin_h = align(ceil(height / ny), 32).
3. Start with nx = ny = 1. Increase nx until bin_w <= 1024, and ny until bin_h <= 992.
4. GMEM layout for a candidate: offset = 0; for each colour buffer in MRT order, base = align(offset, 16 KiB), offset = base + cpp x
   bin_w x bin_h; then depth, then the separate stencil plane, the same way. The candidate fits when the final offset <= GMEM size.
   While it does not fit: if ny > nx increase nx, else increase ny.
5. Then try (nx - 1, ny + 1) and, failing that, (nx + 1, ny - 1): take the first that has fewer bins in total and fits.
6. Recompute nx = ceil(width / bin_w), ny = ceil(height / bin_h) (the alignment may have made one bin column or row unnecessary).
7. Bins per pipe: tpp_x = tpp_y = 1; while ceil(ny / tpp_y) > 8, tpp_y += 2; then while ceil(ny / tpp_y) x ceil(nx / tpp_x) > 8,
   tpp_x += 1. Pipes are assigned in raster order: pipe p covers bins x = (p mod ceil(nx / tpp_x)) x tpp_x ..., w = min(tpp_x,
   remaining), likewise y; unused pipes get X = Y = W = H = 0.
8. Bins are generated in raster order from (minx, miny); the last column and row are clipped to the render area. Each bin records its
   pipe p = (row / tpp_y) x ceil(nx / tpp_x) + column / tpp_x and its index n inside that pipe (raster order within the pipe).
9. Then every even row (0, 2, 4, ...) is reversed, giving a serpentine walk for texture cache locality.

Hardware binning is used only when every condition holds: minx = miny = 0 (Mesa notes that, as on A3xx, binning does not work with
a render area moved away from the origin), tpp_x x tpp_y <= 32, tpp_x <= 15 and tpp_y <= 15, and nx x ny > 2. Otherwise all draws
run in every bin without visibility culling.

Every draw is recorded twice by Mesa: once into the rendering command buffer (draw initiators written with VIS_CULL 0 and their
positions remembered for patching) and once, with the binning-pass shader variants and VIS_CULL IGNORE_VISIBILITY, into the binning
command buffer.

Per-batch tile setup:

1. Batch start state (above).
2. `VSC_BIN_SIZE` = WIDTH (4:0) and HEIGHT (9:5), both bin size >> 5.
3. `VSC_SIZE_ADDRESS` = a 4 KiB buffer that receives one size word per pipe (Mesa also uses bytes 128-143 of it as scratch for time
   queries). Then three 8-register packets: `VSC_PIPE_CONFIG[0..7]` = X, Y (first bin of the pipe), W, H (bins);
   `VSC_PIPE_DATA_ADDRESS[0..7]` = a 256 KiB (0x40000) stream buffer per pipe; `VSC_PIPE_DATA_LENGTH[0..7]` = buffer size - 32.
4. WFI, then `RB_FRAME_BUFFER_DIMENSION` = framebuffer width and height.
5. With binning:
   - `RB_MODE_CONTROL` = bin width and height (WIDTH 5:0 and HEIGHT 13:8, both >> 5); `RB_RENDER_CONTROL` = BINNING_PASS (bit 0) |
     DISABLE_COLOR_PIPE (bit 5) | 0x8.
   - `PC_BINNING_COMMAND` = BINNING_ENABLE; `GRAS_SC_CONTROL` = RENDER_MODE tiling pass, MSAA_DISABLE, one sample, RASTER_MODE 0;
     `RB_FRAME_BUFFER_DIMENSION`; `RB_BIN_OFFSET` = (minx, miny); `GRAS_SC_SCREEN_SCISSOR_TL/BR` = the render area; each
     `RB_MRT[i].CONTROL` = ROP_CODE CLEAR | COMPONENT_ENABLE 0xf.
   - Run the binning command buffer as an indirect buffer, then WFI.
   - `PC_BINNING_COMMAND` = 0; `GRAS_SC_CONTROL` back to the rendering pass; `CP_EVENT_WRITE` CACHE_FLUSH; WFI.
   - Patch every recorded draw initiator of the rendering command buffer to VIS_CULL = USE_VISIBILITY.
6. Without binning: patch every recorded draw initiator to IGNORE_VISIBILITY.
7. `RB_MODE_CONTROL` = bin size | ENABLE_GMEM (bit 16).

Per bin (Mesa's order: tile prep, restore if needed, render prep, draws, resolve):

1. Tile prep: `RB_DEPTH_INFO`, `RB_DEPTH_PITCH`, `RB_DEPTH_PITCH2`, `RB_STENCIL_INFO`, `RB_STENCIL_PITCH`, `GRAS_DEPTH_CONTROL` as
   in "Render targets, depth and blending", using the full (unclipped) bin width.
2. Restore (only when some buffer's previous contents are needed in this bin): draw a rectangle that samples the system-memory
   surface and writes it into GMEM.
   - `CP_MEM_WRITE` of four floats into a small texture-coordinate vertex buffer: x0 = bin x / fb width, y0 = bin y / fb height,
     x1 = (bin x + bin w) / fb width, y1 = (bin y + bin h) / fb height.
   - Every `RB_MRT[i].CONTROL` = ROP_CODE COPY | COMPONENT_ENABLE 0xf and `BLEND_CONTROL` = ONE, add, ZERO for RGB and alpha;
     `RB_RENDER_COMPONENTS` = 0xf per bound colour buffer; `RB_RENDER_CONTROL` = 0x8; `RB_DEPTH_CONTROL` = ZFUNC LESS (test off);
     `GRAS_CL_CLIP_CNTL` = 0x280000 (meaning unknown); `GRAS_SU_MODE_CONTROL` = RENDERING_PASS, line half width 0; viewport offset and
     scale = (w / 2, w / 2, h / 2, -h / 2, 0, 1) and window and screen scissor = (0, 0) to (w - 1, h - 1), where w and h are this bin's
     size clipped to the render area (the GMEM pitches and `RB_MODE_CONTROL` use the full bin size);
     `RB_MODE_CONTROL` = bin size without ENABLE_GMEM; stencil function ALWAYS with KEEP operations, `RB_STENCIL_CONTROL2` = 0;
     `GRAS_SC_CONTROL` = rendering pass, MSAA_DISABLE, one sample, RASTER_MODE 1; `PC_PRIM_VTX_CNTL` = PROVOKING_VTX_LAST | VAROUT 1;
     `VFD_INDEX_OFFSET` and the next register = 0; vertex fetch for the blit vertex buffers.
   - Colour: the blit program for the number of colour buffers, the MRTs in GMEM mode (sRGB decoding off), then for every buffer one
     sampler (nearest, clamp-to-edge S and T, repeat R) and one texture descriptor in the FS_TEX block (2D, the surface's level and
     layer, its pitch; unbound slots get a 0x0 descriptor with swizzle ONE), `RB_RENDER_COMPONENTS` again, and a 2-vertex RECTLIST
     draw with AUTO_INDEX and IGNORE_VISIBILITY.
   - Depth/stencil: for Z32_FLOAT and Z32_FLOAT_S8X24_UINT the depth is written as depth: a depth-writing blit program,
     `RB_DEPTH_CONTROL` = Z_TEST_ENABLE | Z_WRITE_ENABLE | ZFUNC ALWAYS | EARLY_Z_DISABLE, `GRAS_ALPHA_CONTROL` = ALPHA_TEST_ENABLE,
     `GRAS_CL_CLIP_CNTL` = 0x80000; with Z32F_S8X24 the stencil plane is restored at the same time as a colour target from sampler 0
     and the depth from sampler 1. Other depth formats are restored as a colour write of the packed value.
   - Afterwards `GRAS_SC_CONTROL` = rendering pass, one sample, RASTER_MODE 0 (without MSAA_DISABLE), and `RB_MODE_CONTROL` = bin
     size | ENABLE_GMEM.
3. Render prep: with binning, `CP_EVENT_WRITE` HLSQ_FLUSH, WFI, `PC_VSTREAM_CONTROL` = SIZE (21:16, bins in this bin's pipe, w x h) |
   N (26:22, this bin's index within the pipe), `CP_SET_BIN_DATA` (the pipe's stream buffer address, the size word address = size
   buffer + pipe x 4); without binning, `PC_VSTREAM_CONTROL` = 0. Then `CP_SET_BIN` (0, X1 | Y1 << 16, X2 | Y2 << 16 with the
   inclusive bin corners), the MRT registers in GMEM mode, `RB_BIN_OFFSET` = bin origin, `GRAS_SC_SCREEN_SCISSOR_TL/BR` = bin
   rectangle, `RB_RENDER_CONTROL` = 0x8.
4. Run the rendering command buffer as an indirect buffer.
5. Resolve (GMEM to memory) for each buffer that must be stored and holds valid data:
   - Common state: the solid-colour program; `RB_DEPTH_CONTROL` = ZFUNC NEVER; stencil function NEVER with KEEP operations,
     `RB_STENCIL_CONTROL2` = 0; `RB_STENCILREFMASK(_BF)` = 0xff000000 | write mask 0xff; `GRAS_SU_MODE_CONTROL` = 0; WFI;
     `GRAS_CL_CLIP_CNTL` = 0x80000; viewport offset and scale = (fb_w / 2, fb_w / 2, fb_h / 2, -fb_h / 2, 0, 1);
     `RB_RENDER_CONTROL` = DISABLE_COLOR_PIPE | 0xa; `GRAS_SC_CONTROL` = resolve pass, MSAA_DISABLE, one sample, RASTER_MODE 1;
     `PC_PRIM_VTX_CNTL` = PROVOKING_VTX_LAST; `GRAS_ALPHA_CONTROL` = 2; window scissor = the whole framebuffer;
     `VFD_INDEX_OFFSET` and the next register = 0; program and vertex-fetch state for the solid program.
   - Per buffer (depth first, then the stencil plane, then the colour buffers in MRT order): `RB_COPY_CONTROL` (MSAA_RESOLVE one
     sample, MODE resolve (1), GMEM_BASE 31:14 = the buffer's GMEM offset >> 14), `RB_COPY_DEST_BASE` = surface address at the
     level and layer, `RB_COPY_DEST_PITCH` = surface pitch, `RB_COPY_DEST_INFO` (linear tile, colour format, COMPONENT_ENABLE 0xf,
     ENDIAN none, swap) in one 4-register packet, then a 2-vertex RECTLIST draw with AUTO_INDEX and IGNORE_VISIBILITY.
   - Afterwards `GRAS_SC_CONTROL` back to the rendering pass.

System-memory (bypass) rendering, used when tiling is not worth it: batch-start state, `RB_FRAME_BUFFER_DIMENSION`, the MRTs in
linear mode with the surface addresses, `RB_BIN_OFFSET` = 0, screen scissor = whole framebuffer, `RB_MODE_CONTROL` = 0x00c00000
(width and height 0; bits 22 and 23 are not named in the database, meaning unknown), `RB_RENDER_CONTROL` = 0x8, and every draw
initiator patched to IGNORE_VISIBILITY.

`RB_RENDER_CONTROL` bit 3 is set in every mode, and bit 1 in the resolve pass; their meaning is unknown.

### Queries

- Occlusion: write `CP_SCRATCH_REG4` with the base of the per-tile result area (a WFI first). Then for each sample:
  `CP_SET_CONSTANT` setting `RB_SAMPLE_COUNT_CONTROL` = COPY | (sample offset) plus the scratch-4 value, a `CP_DRAW_INDX_OFFSET` of
  one point with no vertices (POINTLIST_PSIZE, AUTO_INDEX, USE_VISIBILITY), then `CP_EVENT_WRITE` ZPASS_DONE. Mesa reserves
  room for 16 64-bit counters (128 bytes) per sample and uses only the first, the passed-sample count; how many the RB actually
  writes is unverified. The address must be 4-byte aligned because the low bits of `RB_SAMPLE_COUNT_CONTROL` are control bits. The
  result is end minus start, summed over tiles.
- Time elapsed and timestamp: `RBBM_PERFCTR_CP_0` counts GPU clocks. Because results must go to a per-tile relative address, Mesa
  copies the counter to scratch memory with `CP_REG_TO_MEM`, builds the destination address there (a `CP_MEM_WRITE` of the offset
  then a `CP_REG_TO_MEM` with accumulate of scratch 4), loads it into `CP_ME_NRT_ADDR` with `CP_MEM_TO_REG`, and then loads the two
  counter halves into `CP_ME_NRT_DATA` with two `CP_MEM_TO_REG`s. Each write to `CP_ME_NRT_DATA` stores the value at the NRT
  address; that the address advances by 4 between the two writes is implied by Mesa's use (unverified).
  Cycles convert to nanoseconds with the maximum frequency.

### Compute

Mesa's compute path, after the batch-start state of this section (which already sets `SP_MODE_CONTROL`, `TPL1_TP_MODE_CONTROL` and
`HLSQ_MODE_CONTROL`):

1. `SP_SP_CTRL_REG` = 0x00860010.
2. `HLSQ_CONTROL_0_REG` = FSTHREADSIZE two quads | SINGLECONTEXT | 0x1a0 (unknown bits). The minimal compute tool writes
   0x080005f0 instead.
3. `SP_CS_CTRL_REG0` = thread size (two quads, or four for a shader compiled for the doubled thread size) | SUPERTHREADMODE | half
   and full register footprints.
4. `HLSQ_UPDATE_CONTROL` = 0x38.
5. `HLSQ_CS_CONTROL_REG` = CONSTOBJECTOFFSET 0, SHADEROBJOFFSET 0, ENABLED, INSTRLENGTH 1 (always 1 in Mesa and in the tool),
   SSBO_ENABLE when the shader uses storage buffers or images, CONSTLENGTH = constlen in 4-vec4 units.
6. `HLSQ_CL_CONTROL_0` = WGIDCONSTID, KERNELDIMCONSTID and LOCALIDREGID; `HLSQ_CL_CONTROL_1` = UNK0CONSTID and
   WORKGROUPSIZECONSTID; `HLSQ_CL_KERNEL_CONST` = UNK0CONSTID and NUMWGCONSTID; `HLSQ_CL_WG_OFFSET` = UNK0CONSTID. Every *CONSTID
   field holds a scalar constant index (vec4 index x 4 + component) into the CS constant file, where the driver-parameter block
   holds the work-group id, the work dimension, the local size, the group count and the base group (Mesa puts the base-group index
   in all the UNK0 fields and notes it is probably the work-group offset; unverified). Only LOCALIDREGID is a register id: the
   register that receives the local invocation id (r63.x = 0xfc when the shader does not read it). The hardware writes the
   work-group id into the constant file itself (inferred from Mesa not uploading it; unverified).
7. `HLSQ_MODE_CONTROL` = 3, then `HLSQ_UPDATE_CONTROL` = 0.
8. `SP_CS_OBJ_START` = shader address, `SP_CS_LENGTH_REG` = shader length in 16-instruction units, private memory registers.
9. Load the shader into the CS_SHADER block with `CP_LOAD_STATE4` only if it is 32 units or shorter (Mesa's guess, by analogy with
   the 64-unit VS + FS limit; unverified); longer shaders run from memory.
10. Textures, samplers, SSBOs and images into the CS blocks; constants (including driver parameters) into CS_SHADER. If the shader
    uses raw global addresses, Mesa adds a `CP_NOP` whose payload holds relocations of those buffers so that the kernel keeps them
    resident; the CP ignores the payload.
11. `HLSQ_CL_NDRANGE_0` = KERNELDIM (number of dimensions, Mesa uses 3 when unknown) and the local size minus one per axis;
    `HLSQ_CL_NDRANGE_1..6` = global size (local size x group count) and global offset (0) for X, Y and Z.
12. `CP_EXEC_CS`, or for an indirect dispatch `CP_EVENT_WRITE` CACHE_FLUSH, WFI, `CP_EXEC_CS_INDIRECT`.

The minimal compute tool additionally writes `HLSQ_CL_KERNEL_GROUP_X/Y/Z` with the group counts and issues `CP_RUN_OPENCL` (one
dword, 0) after `CP_EXEC_CS`, then a WFI. It uses `TPL1_TP_MODE_CONTROL` = 0x38 and `SP_INSTR_CACHE_CTRL` = 0x4ff.

KGSL's power-on fixup (section 15) shows the second dispatch path: it programs the same HLSQ_CL_* registers plus
`HLSQ_CL_KERNEL_GROUP_X/Y/Z` (the group counts, 1 x 1 x 1 there) and starts the grid with `CP_RUN_OPENCL` (KGSL's CP_EXEC_CL)
alone, with no `CP_EXEC_CS`. So `CP_RUN_OPENCL` is a complete dispatch command that takes its group counts from the KERNEL_GROUP
registers, while `CP_EXEC_CS` carries them in the packet; Mesa's driver uses only `CP_EXEC_CS`. What the tool's `CP_RUN_OPENCL`
after `CP_EXEC_CS` does (a second launch of the same grid, or nothing) is not stated by any source. KGSL's dispatch also uses
`HLSQ_CONTROL_0` = 0x800001a0 (the value Mesa uses for compute: SINGLECONTEXT plus 0x1a0), `SP_SP_CTRL` = 0x920000,
`SP_INSTR_CACHE_CTRL` = 0x260, `SP_MODE_CONTROL` = 0x18 and `TPL1_TP_MODE_CONTROL` = 2; none of the three sources explains these
mode values, so for `TPL1_TP_MODE_CONTROL` there are three observed settings (Mesa 0x3a, the tool 0x38, KGSL's fixup 2).

Storage buffers and images share the SSBO state blocks: part 0 (`SSBO_0`, 4 dwords: base, pitch, array pitch, cpp) and part 1
(`SSBO_1`, 2 dwords: cpp, format and width, then height and depth).

- A plain storage buffer: part 0 = base address, 0, 0, 0; part 1 = size in dwords, low 16 bits in WIDTH, the rest in HEIGHT.
- Slot numbering: storage buffers take SSBO slots 0 .. n-1; image i takes SSBO slot n + i. The compiler maps each image that is
  read through the texture path to a texture slot = its image-to-texture index + the shader's first image texture slot (after the
  real textures).
- An image needs two things: when it is read through the texture path, a texture descriptor in the stage's TEX block at its texture
  slot, with a zeroed pair of samplers (4 dwords of 0) loaded at the same slot; and the two SSBO parts at its SSBO slot (used by
  image stores and atomics). For a buffer image the element count is split at bit 15 in the texture descriptor and at bit 16 in the
  SSBO descriptor. The array pitch is the layer size for 1D/2D (arrays included) and cube images (cubes are treated as arrays of
  faces), the level's slice size for 3D; a 3D view of one layer is described as a 2D image. A 1D array image is described in the
  SSBO parts as a 2D image whose height is the layer count and whose pitch is the layer pitch (as the vendor Vulkan driver does).

## 12. Display

Not applicable: the Adreno GPU has no display engine. Scan-out on these SoCs is done by the separate MDP display controller, which
takes the GPU's linear colour buffers through the shared memory and is outside this document.

## 13. Video and other engines

Not applicable: the GPU block contains no video codec, copy or DMA engine visible to the driver; all transfers are done by the CP and
the 3D pipeline (resolves, blits as draws, `CP_MEM_TO_MEM`, `CP_MEM_WRITE`). Video decode and encode on these SoCs is the separate
Venus block.

## 14. Interrupts

One interrupt line. Status in `RBBM_INT_0_STATUS`, enables in `RBBM_INT_0_MASK`, acknowledge by writing the handled bits to
`RBBM_INT_CLEAR_CMD`. The mainline register database (A4XX_INT0) and KGSL (`a4xx_reg.h`) disagree on the names of bits 5-8: the
database keeps the A3xx names, KGSL uses its own A4xx names, and KGSL also names bits 22 and 27-31, which the database leaves out.
Mainline follows the database names but enables bits 5 and 8 under them; KGSL enables bits 5 and 6 under its names. Since the
A4xx-specific vendor names are the newer ones, treat the KGSL column as the better description; the full comparison is in
[AdrenoA4xx.VendorKernel.md](AdrenoA4xx.VendorKernel.md).

| Bit | Database name | KGSL name | Linux | KGSL | Handling |
|---|---|---|---|---|---|
| 0 | RBBM_GPU_IDLE | same | no | no | |
| 1 | RBBM_AHB_ERROR | same | yes | yes | Register bus error. Read `RBBM_AHB_ERROR_STATUS` (0x018f): bit 28 set means a write, bits 19:0 the byte address (shift right by 2 for the dword offset), bits 21:20 and 27:24 the port numbers. Clear it by writing `RBBM_AHB_CMD` (0x0025) = 1 << 4 (KGSL). |
| 2 | RBBM_REG_TIMEOUT | same | no | yes | AHB register access timed out; log. |
| 3 | RBBM_ME_MS_TIMEOUT | same | no | yes | ME master split timeout; log `RBBM_AHB_ME_SPLIT_STATUS` (0x018c). |
| 4 | RBBM_PFP_MS_TIMEOUT | same | no | yes | PFP master split timeout; log `RBBM_AHB_PFP_SPLIT_STATUS` (0x018d). |
| 5 | RBBM_ATB_BUS_OVERFLOW | RBBM_ETS_MS_TIMEOUT | yes | yes | Log. |
| 6 | VFD_ERROR | RBBM_ASYNC_OVERFLOW | no | yes | Log. |
| 7 | CP_SW_INT | RBBM_GPC_ERR | no | no | |
| 8 | CP_T0_PACKET_IN_IB | CP_SW | yes | no | Mainline treats it as an error and logs it; KGSL names it the CP software interrupt and leaves it masked. |
| 9 | CP_OPCODE_ERROR | same | yes | yes | Bad packet opcode; log. |
| 10 | CP_RESERVED_BIT_ERROR | same | yes | yes | Log. |
| 11 | CP_HW_FAULT | same | yes | yes | Log `CP_HW_FAULT` (0x04d8). KGSL then masks this bit until the next reset because it can repeat continuously. |
| 12 | CP_DMA | same | no | no | |
| 13 | CP_IB2_INT | same | yes | yes | CP progress; KGSL runs its retire path. |
| 14 | CP_IB1_INT | same | yes | yes | As above. |
| 15 | CP_RB_INT | same | yes | yes | As above. |
| 16 | CP_REG_PROTECT_FAULT | same | yes | yes | Read `CP_PROTECT_STATUS`: bit 24 set means a write; bits 19:0 hold the byte address, so the register is (status & 0xFFFFF) >> 2. |
| 17 | CP_RB_DONE_TS | same | no | no | |
| 18 | CP_VS_DONE_TS | same | no | no | |
| 19 | CP_PS_DONE_TS | same | no | no | |
| 20 | CACHE_FLUSH_TS | same | yes | yes | Fence written: retire submissions. |
| 21 | CP_AHB_ERROR_HALT | same | yes | yes | Log. |
| 22 | (none) | RBBM_ATB_BUS_OVERFLOW | no | yes | Log. |
| 24 | MISC_HANG_DETECT | same | no | yes | KGSL: disable all GPU interrupts and start fault recovery (section 15). Needs `RBBM_INTERFACE_HANG_INT_CTL` (section 7). |
| 25 | UCHE_OOB_ACCESS | same | yes | yes | Out-of-bounds UCHE access; log. |
| 27 | (none) | RBBM_TRACE_MISR | no | no | |
| 28 | (none) | RBBM_DPM_CALC_ERR | no | yes | Log. |
| 29 | (none) | RBBM_DPM_EPOCH_ERR | no | yes | Log (peak-power detection epoch error). |
| 30 | (none) | RBBM_DPM_THERMAL_YELLOW_ERR | no | yes | Log. |
| 31 | (none) | RBBM_DPM_THERMAL_RED_ERR | no | yes | Log. |

Linux enables 0x0231EF22. KGSL's base mask is 0xF271EE7E, and its A4xx start sequence always adds bit 24, giving 0xF371EE7E.

Linux's handler reads the status, prints the protection fault detail if that bit is set, writes the status to the clear register and
then retires completed work on every interrupt; it does not separate the fence interrupt from the error interrupts, and no interrupt
by itself triggers recovery (the hang check does). KGSL likewise only logs the error interrupts; recovery starts from bit 24 or from
its dispatcher's timeout. Neither driver says which errors leave the CP halted, and the layout of `CP_HW_FAULT` is not given by any
source (see Open gaps). A new driver should log all error bits and, as both drivers effectively do, rely on a progress timeout (and
bit 24) to decide that the GPU must be reset.

## 15. Power, clocks, thermal, reset

Hardware clock gating (programmed during initialization; RB, CCU, TP and SP registers have 4 instances, i = 0..3):

| Register | Value |
|---|---|
| RBBM_CLOCK_CTL_TP[i] | 0x02222202 |
| RBBM_CLOCK_CTL2_TP[i] | 0x00002222 |
| RBBM_CLOCK_HYST_TP[i] | 0x0E739CE7 |
| RBBM_CLOCK_DELAY_TP[i] | 0x00111111 |
| RBBM_CLOCK_CTL_SP[i] | 0x22222222 |
| RBBM_CLOCK_CTL2_SP[i] | 0x00222222 |
| RBBM_CLOCK_HYST_SP[i] | 0x00000104 |
| RBBM_CLOCK_DELAY_SP[i] | 0x00000081 |
| RBBM_CLOCK_CTL_RB[i] | 0x22222222 |
| RBBM_CLOCK_CTL2_RB[i] | 0x00002020 on A420 (L1 cache clock gating off, a CCU problem), 0x00022020 otherwise |
| RBBM_CLOCK_CTL_MARB_CCU[i] | 0x00000922 (not on A405, which has no CCU) |
| RBBM_CLOCK_HYST_RB_MARB_CCU[i] | 0 (not on A405) |
| RBBM_CLOCK_DELAY_RB_MARB_CCU_L1[i] | 1 (not on A405) |
| RBBM_CLOCK_MODE_GPC | 0x02222222 |
| RBBM_CLOCK_HYST_GPC | 0x04100104 |
| RBBM_CLOCK_DELAY_GPC | 0x00022222 |
| RBBM_CLOCK_CTL_UCHE | 0x22222222 |
| RBBM_CLOCK_CTL2_UCHE | 0x02222222 |
| RBBM_CLOCK_CTL3_UCHE | 0 |
| RBBM_CLOCK_CTL4_UCHE | 0 |
| RBBM_CLOCK_HYST_UCHE | 0x00004444 |
| RBBM_CLOCK_DELAY_UCHE | 0x00001112 |
| RBBM_CLOCK_CTL_COM_DCOM | 0x00000022 |
| RBBM_CLOCK_HYST_COM_DCOM | 0x0000010F |
| RBBM_CLOCK_DELAY_COM_DCOM | 0x00000022 |
| RBBM_CLOCK_CTL_TSE_RAS_RBBM | 0x00222222 |
| RBBM_CLOCK_HYST_TSE_RAS_RBBM | 0x00004104 |
| RBBM_CLOCK_DELAY_TSE_RAS_RBBM | 0x00000222 |
| RBBM_CLOCK_CTL_HLSQ | 0 |
| RBBM_CLOCK_HYST_HLSQ | 0 |
| RBBM_CLOCK_DELAY_HLSQ | 0x00220000 |
| RBBM_CLOCK_CTL | 0 on A430 with patch level below 2 (an SP/TP power-collapse timing problem), 0xAAAAAAAA otherwise |
| RBBM_CLOCK_CTL2 | 0 |

Power states:

- Runtime suspend after 66 ms idle. Suspend (Linux order): stop frequency scaling, turn off the `bus` clock, then the GPU clocks
  (core clock parked at 27 MHz, RBBM timer at 0), then the `vdd` and `vddcx` regulators, then the power domain. On A430 Linux writes
  `RBBM_POWER_CNTL_IP` = 0x00778001 (SW_COLLAPSE set) after the clocks are already off. KGSL (`adreno_a4xx.c`,
  `a4xx_regulator_disable` and `a4xx_regulator_enable`) states that the GPU clocks must be on while this register is written, both
  for the collapse (0x00778001) and for the power-up (0x00778000 followed by polling `RBBM_POWER_STATUS` bit 20 every 5 µs), and
  does both on A430 and A418. The KGSL order is the one to follow: collapse SP/TP, then turn the clocks off; on power-up turn the
  clocks on, then un-collapse SP/TP. The KGSL comment gives the reason for collapsing explicitly: to avoid current spikes at power
  down.
- SP/TP hardware power collapse (A430 and A418, KGSL feature SPTP_PC, off unless enabled through KGSL's power-control flag): writing
  `CP_POWER_COLLAPSE_CNTL` (0x0234) = 0x00400010 lets the hardware power the SP/TP blocks down by itself when they are idle. KGSL then
  counts the GPU as idle only when SP/TP are off: if bit 4 of `CP_POWER_COLLAPSE_CNTL` is clear the feature is off and SP/TP count as
  idle; otherwise `RBBM_POWER_STATUS` bit 20 must read 0. The other bits of 0x00400010 (bit 22) are not explained by any source.
- A soft reset (`RBBM_SW_RESET_CMD`) turns the SP/TP rail off; KGSL repeats the power-up write and poll after every soft reset.
- Peak-power detection (KGSL feature PPD, A430 with patch level 1, chip 0x04030001, only): the hardware watches for peak-current
  conditions and throttles the ALU workload. Program, in order: `RBBM_PPD_EPOCH_INTER_TH_HIGH_CLEAR_THR` (0x01bc) = 0x003F0101,
  `RBBM_PPD_EPOCH_INTER_TH_LOW` (0x01bd) = 0x00000101, `RBBM_PPD_V2_SP_PWR_WEIGHTS` (0x01b2) = 0x00085014,
  `RBBM_PPD_V2_SP_RB_EPOCH_TH` (0x01b3) = 0x00000B46, `RBBM_PPD_V2_TP_CONFIG` (0x01b4) = 0xE4525111, `RBBM_PPD_RAMP_V2_CONTROL`
  (0x01b5) = 0x0000000B, then `RBBM_PPD_CTRL` (0x01b9) = 0x1002E40C to enable it. On a change of power level: entering a non-turbo
  level, write `RBBM_PPD_CTRL` = 0x1002E40E then 0x1002E40C (mask the throttle and reset); entering the turbo level, write
  0x1002E40A then 0x1002E408 (unmask the throttle and reset). Comparing the values with KGSL's comments, bit 1 is the reset pulse and
  bit 2 masks the throttle. Interrupt bits
  28-31 report PPD errors and thermal warnings (section 14).
- Resume: the order in section 7, followed by the full hardware initialization at the next submission.
- Frequency scaling: the GPU-side input is the busy counter `RBBM_PERFCTR_RBBM_1` (the kernel treats it as counting at the core
  clock rate); the governor picks an OPP and sets the SoC core clock. No GPU register controls the frequency in the sources.

Thermal: the GPU node is a cooling device (`#cooling-cells` = 2) whose states are the OPPs. The sources describe no GPU-side
temperature sensor; temperature comes from the SoC's sensors.

Reset and recovery (mainline):

1. Dump `CP_SCRATCH_REG0..7` (scratch 2 holds the last sequence number started, 6 and 7 Mesa's debug markers) and optionally the
   register ranges below.
2. `RBBM_SW_RESET_CMD` = 1, read it back (to post the write), `RBBM_SW_RESET_CMD` = 0.
3. Power the GPU off and on (section 7) and rerun the hardware initialization, then replay or drop the outstanding submissions.

KGSL's recovery (`adreno.c`, `adreno_reset`) tries a soft reset first and keeps the power on when it can:

1. Halt the bus clients: `VBIF_XIN_HALT_CTRL0` (0x3080) = 0x1F (all five clients), poll `VBIF_XIN_HALT_CTRL1` (0x3081) until
   (value & 0x1F) == 0x1F, at most 100 ms, then write `VBIF_XIN_HALT_CTRL0` = 0.
2. If the VBIF drained and no IOMMU fault is pending: `RBBM_SW_RESET_CMD` = 1, read back, = 0; on A430/A418 power SP/TP up again
   (above); restore the performance counters; rerun the start sequence of section 7; re-enable interrupts; restart the ring with a
   warm start (section 8: only the jump tables are reloaded, the instruction RAMs keep their contents).
3. Otherwise, or if that fails: power the GPU off completely and run the full start sequence, retrying (KGSL tries up to 5 times,
   20 ms apart, `NUM_TIMES_RESET_RETRY` in `adreno.c`).

Crash-dump extras (KGSL `adreno_a4xx_snapshot.c`):

- Before reading the debug bus: on A430 patch 1 and A418 write 0 to `RBBM_CLOCK_CTL_SP0..3` and `RBBM_CLOCK_CTL2_SP0..3` (SP clock
  gating off), and on every part write 0 to `RBBM_CLOCK_CTL` and `RBBM_CLOCK_CTL2` (top-level clock gating off); the debug bus does not
  work with them gated.
- On parts other than A430, the SP and TPL1 register ranges are read only after a block reset: `RBBM_BLOCK_SW_RESET_CMD` (0x0045) =
  1 << 20 (CP), read back; = 1 << 25 (HLSQ), read back; = 0, read back. Then KGSL updates `HLSQ_TIMEOUT_THRESHOLD` (0x0e00), aiming
  to set its bits 28:24 (the SP cycle-timeout limit) to 26: as written it keeps only the old bits 28:24, ORs 26 into them and clears
  every other bit.
- Indexed reads: `CP_STATE_DEBUG_INDEX/DATA` (0x022f/0x0230) from index 0, 0x14 entries on A420 and 0x34 on the others;
  `CP_ME_CNTL`/`CP_ME_STATUS` (0x022d/0x04d1) 44 entries from index 64. VPC memory (2048 entries), CP MEQ (64), ROQ (512), MERCIU (64)
  are read through the A3xx-style debug paths.
- Debug-bus block IDs and the shader-memory window are in [AdrenoA4xx.VendorKernel.md](AdrenoA4xx.VendorKernel.md).

Power-on fixup (KGSL only, A405 and A420): KGSL describes it as a fix for shader corruption after power-up on the 28 nm parts. On the
first submission after every power-up it runs, between `CP_SET_PROTECTED_MODE` 0 and 1, an indirect buffer (`CP_INDIRECT_BUFFER_PFE`)
built once at start-up that dispatches a dummy compute shader:

1. `CP_WAIT_FOR_IDLE`.
2. `SP_MODE_CONTROL` (0x0ec3) = 0x18; `TPL1_TP_MODE_CONTROL` (0x0f03) = 2.
3. `CP_WAIT_FOR_IDLE`.
4. `HLSQ_CONTROL_0..4` (0x23c0-0x23c4) = 0x800001a0, 0xfcfc0000, 0xcff3f3f0, 0xfcfcfcfc, 0xccfcfcfc.
5. `SP_FS_CTRL_1` (0x22e9) = 0x80000000.
6. `HLSQ_UPDATE_CONTROL` (0x23db) = 0x38; `HLSQ_MODE_CONTROL` (0x0e05) = 3; `HLSQ_UPDATE_CONTROL` = 0.
7. `TPL1_TP_TEX_TSIZE_1` (0x23a0) = 0x8000.
8. `HLSQ_CONTROL_0..1` = 0x800001a0, 0xfcfc0000.
9. `HLSQ_CS_CONTROL` (0x23ca) = 0x00018030 | (N << 24), where N = shader length in dwords / 32, rounded down (7 for the 224-dword shader below).
10. `HLSQ_CL_NDRANGE_0..6` (0x23cd-0x23d3) = 0xfd, 0x40, 0, 1, 0, 1, 0.
11. `HLSQ_CL_CONTROL_0..1` (0x23d4-0x23d5) = 0x0001201f, 0x0000f003.
12. `HLSQ_CL_KERNEL_CONST` (0x23d6) = 0x0001800b.
13. `HLSQ_CL_KERNEL_GROUP_X/Y/Z` (0x23d7-0x23d9) = 1, 1, 1.
14. `HLSQ_CL_WG_OFFSET` (0x23da) = 0x22.
15. `UCHE_INVALIDATE0/1` (0x0e8a-0x0e8b) = 0, 0x12.
16. `HLSQ_MODE_CONTROL` = 3.
17. `SP_SP_CTRL` (0x22c0) = 0x00920000; `SP_INSTR_CACHE_CTRL` (0x22c1) = 0x260.
18. `SP_CS_CTRL_0` (0x2300) = 0x00200400; `SP_CS_OBJ_OFFSET` (0x2301) = 0; `SP_CS_OBJ_START` (0x2302) = 0; `SP_CS_LENGTH` (0x2306) = N.
19. `SP_MODE_CONTROL` = 0x18.
20. `CP_LOAD_STATE` (0x30) with 2 + 224 payload dwords: 0x00340000 | (N << 22), 0, then the 224 shader dwords.
21. `CP_EXEC_CL` (0x31, the database's CP_RUN_OPENCL) with payload 0.
22. `CP_WAIT_FOR_IDLE`.

The shader is 224 dwords (112 instruction pairs), regular enough to state as a rule. Each pair below is (low dword, high dword):

| Run | Pairs, k = 0..15 | Then |
|---|---|---|
| A | (0x00000000, 0x304CC300 + 4k) | (0, 0x400) |
| B | ((4k + 2) << 16 \| 4k, 0x63808003 + 0x00020004 x k) | (0, 0x400) |
| C | (4k + 3, 0x80D00003 + 4k) | (0, 0x400) |
| A' | (0xFFFFFFFF, 0x304CC300 + 4k) | (0, 0x400) |
| B | as above | (0, 0x400) |
| C | as above | (0, 0x03000000) |

followed by 20 zero dwords. (The rule was checked against KGSL's table word for word with a script.) The instruction meanings are
not given by KGSL; decode them with [Ir3ShaderIsa.md](Ir3ShaderIsa.md) if needed.

Register ranges that are safe to read for a crash dump (dword offsets, generated from the kernel's lists; group names are the
kernel's). A405 has no VMIDMT or XPU ranges and a different VBIF revision (0x20050000).

A420 and A430:

| Group | Ranges (first-last, inclusive) |
|---|---|
| RBBM | 0x0000-0x0002, 0x0004-0x0021, 0x0023-0x0024, 0x0026, 0x0028-0x002b, 0x002e-0x0034, 0x0037-0x0044, 0x0047-0x0066, 0x0068-0x0095, 0x009c-0x0170, 0x0174-0x01af |
| CP | 0x0200-0x0233, 0x0240-0x0250, 0x04c0-0x04dd, 0x0500-0x050b, 0x0578-0x058f |
| VSC | 0x0c00-0x0c03, 0x0c08-0x0c41, 0x0c50-0x0c51 |
| GRAS | 0x0c80-0x0c81, 0x0c88-0x0c8f |
| RB | 0x0cc0, 0x0cc4-0x0cd2 |
| PC | 0x0d00-0x0d0c, 0x0d10-0x0d17, 0x0d20-0x0d23 |
| VFD | 0x0e40-0x0e4a |
| VPC | 0x0e60-0x0e61, 0x0e63-0x0e68 |
| UCHE | 0x0e80-0x0e84, 0x0e88-0x0e95 |
| VMIDMT | 0x1000, 0x1002, 0x1004, 0x1008-0x100a, 0x100c-0x100d, 0x100f-0x1010, 0x1012-0x1016, 0x1024, 0x1027, 0x1100, 0x1102, 0x1104, 0x1110, 0x1112-0x1116, 0x1124, 0x1300, 0x1380 |
| GRAS CTX 0 | 0x2000-0x2004, 0x2008-0x2067, 0x2070-0x2078, 0x207b-0x216e |
| PC CTX 0 | 0x21c0-0x21c6, 0x21d0, 0x21d9, 0x21e5-0x21e7 |
| VFD CTX 0 | 0x2200-0x2204, 0x2208-0x22a9 |
| GRAS CTX 1 | 0x2400-0x2404, 0x2408-0x2467, 0x2470-0x2478, 0x247b-0x256e |
| PC CTX 1 | 0x25c0-0x25c6, 0x25d0, 0x25d9, 0x25e5-0x25e7 |
| VFD CTX 1 | 0x2600-0x2604, 0x2608-0x26a9 |
| XPU | 0x2c00-0x2c01, 0x2c10, 0x2c12-0x2c16, 0x2c1d-0x2c20, 0x2c28, 0x2c30, 0x2c32-0x2c36, 0x2c40, 0x2c50, 0x2c52-0x2c56, 0x2c80, 0x2c94-0x2c95 |
| VBIF | 0x3000-0x3007, 0x300c-0x3014, 0x3018-0x301d, 0x3020-0x3022, 0x3024-0x3026, 0x3028-0x302a, 0x302c-0x302d, 0x3030-0x3031, 0x3034-0x3036, 0x3038, 0x303c-0x303d, 0x3040, 0x3049, 0x3058, 0x305b-0x3061, 0x3064-0x3068, 0x306c-0x306d, 0x3080-0x3088, 0x308b-0x308c, 0x3090-0x3094, 0x3098, 0x309c, 0x30c0, 0x30c8, 0x30d0, 0x30d8, 0x30e0, 0x3100, 0x3108, 0x3110, 0x3118, 0x3120, 0x3124-0x3125, 0x3129, 0x3131, 0x330c, 0x3310, 0x3400-0x3401, 0x3410, 0x3412-0x3416, 0x341d-0x3420, 0x3428, 0x3430, 0x3432-0x3436, 0x3440, 0x3450, 0x3452-0x3456, 0x3480, 0x3494-0x3495, 0x4000, 0x4002, 0x4004, 0x4008-0x400a, 0x400c-0x400d, 0x400f-0x4012, 0x4014-0x4016, 0x401d, 0x4020-0x4027, 0x4060-0x4062, 0x4200, 0x4300, 0x4400, 0x4500, 0x4800-0x4802, 0x480f, 0x4811, 0x4813, 0x4815-0x4816, 0x482b, 0x4857, 0x4883, 0x48af, 0x48c5, 0x48e5, 0x4905, 0x4925, 0x4945, 0x4950, 0x495b, 0x4980-0x498e, 0x4b00, 0x4c00, 0x4d00, 0x4e00, 0x4e80, 0x4f00, 0x4f08, 0x4f10, 0x4f18, 0x4f20, 0x4f30, 0x4f60, 0x4f80-0x4f81, 0x4f88-0x4f89, 0x4fee, 0x4ff3, 0x6000-0x6001, 0x6008-0x600f, 0x6014-0x6016, 0x6018-0x601b, 0x61fd, 0x623c, 0x6380, 0x63a0, 0x63c0-0x63c1, 0x63c8-0x63c9, 0x63d0-0x63d4, 0x63d6, 0x63ee, 0x6400-0x6401, 0x6408-0x640f, 0x6414-0x6416, 0x6418-0x641b, 0x65fd, 0x663c, 0x6780, 0x67a0, 0x67c0-0x67c1, 0x67c8-0x67c9, 0x67d0-0x67d4, 0x67d6, 0x67ee, 0x6800-0x6801, 0x6808-0x680f, 0x6814-0x6816, 0x6818-0x681b, 0x69fd, 0x6a3c, 0x6b80, 0x6ba0, 0x6bc0-0x6bc1, 0x6bc8-0x6bc9, 0x6bd0-0x6bd4, 0x6bd6, 0x6bee |

A405:

| Group | Ranges (first-last, inclusive) |
|---|---|
| RBBM | 0x0000-0x0002, 0x0004-0x0021, 0x0023-0x0024, 0x0026, 0x0028-0x002b, 0x002e-0x0034, 0x0037-0x0044, 0x0047-0x0066, 0x0068-0x0095, 0x009c-0x0170, 0x0174-0x01af |
| CP | 0x0200-0x0233, 0x0240-0x0250, 0x04c0-0x04dd, 0x0500-0x050b, 0x0578-0x058f |
| VSC | 0x0c00-0x0c03, 0x0c08-0x0c41, 0x0c50-0x0c51 |
| GRAS | 0x0c80-0x0c81, 0x0c88-0x0c8f |
| RB | 0x0cc0, 0x0cc4-0x0cd2 |
| PC | 0x0d00-0x0d0c, 0x0d10-0x0d17, 0x0d20-0x0d23 |
| VFD | 0x0e40-0x0e4a |
| VPC | 0x0e60-0x0e61, 0x0e63-0x0e68 |
| UCHE | 0x0e80-0x0e84, 0x0e88-0x0e95 |
| GRAS CTX 0 | 0x2000-0x2004, 0x2008-0x2067, 0x2070-0x2078, 0x207b-0x216e |
| PC CTX 0 | 0x21c0-0x21c6, 0x21d0, 0x21d9, 0x21e5-0x21e7 |
| VFD CTX 0 | 0x2200-0x2204, 0x2208-0x22a9 |
| GRAS CTX 1 | 0x2400-0x2404, 0x2408-0x2467, 0x2470-0x2478, 0x247b-0x256e |
| PC CTX 1 | 0x25c0-0x25c6, 0x25d0, 0x25d9, 0x25e5-0x25e7 |
| VFD CTX 1 | 0x2600-0x2604, 0x2608-0x26a9 |
| VBIF version 0x20050000 | 0x3000-0x3007, 0x302c, 0x3030, 0x3034-0x3036, 0x3038, 0x303c-0x303d, 0x3040, 0x3049, 0x3058, 0x305b-0x3061, 0x3064-0x3068, 0x306c-0x306d, 0x3080-0x3088, 0x308b-0x308c, 0x3090-0x3094, 0x3098, 0x309c, 0x30c0, 0x30c8, 0x30d0, 0x30d8, 0x30e0, 0x3100, 0x3108, 0x3110, 0x3118, 0x3120, 0x3124-0x3125, 0x3129, 0x340c, 0x3410 |

## 16. Quirks and workarounds

| Chip | Problem | Workaround |
|---|---|---|
| A430 | The CP does not write the read pointer to memory. | Turn write-back off (`CP_RB_CNTL.NO_UPDATE`) and read `CP_RB_RPTR` (all A4xx in Linux). |
| A430 patch < 2 | SP/TP power-collapse timing problem with clock gating: KGSL says top-level gating drops register reads and writes. | `RBBM_CLOCK_CTL` = 0 (top-level clock gating off). Both drivers. |
| A430, A418 | SP/TP power collapse is software-controlled. | Write `RBBM_POWER_CNTL_IP` on suspend and resume, with the clocks on, and wait for SP_TP_PWR_ON; repeat after every soft reset (section 15). |
| A430 patch 1, A418 | The debug bus does not work while SP clock gating is on. | Write 0 to the SP clock-control registers before reading the debug bus (KGSL, section 15). |
| A405, A420 | Shader corruption after power-up (KGSL: "28 nm targets"). | Run KGSL's power-on fixup compute dispatch on the first submission after each power-up (section 15). Mainline does not. |
| A430, A418 | The microcode bootstrap speed-up must be off while bootstrapping. | Set `CP_DEBUG` bit 14 before `CP_BOOTSTRAP_UCODE` and clear it afterwards (KGSL, section 8). KGSL also sets it on A405, which does not bootstrap, and there it stays set. Mainline uploads through registers and never sets it. |
| A420 | CP performance-counter select registers are swizzled; many countables do not count. | Use only CP counters 0, 1, 3, 5, 7 with SEL_0..4, and avoid the countables listed in [AdrenoA4xx.VendorKernel.md](AdrenoA4xx.VendorKernel.md) (KGSL). |
| A420, A430, A418 | GPU accesses to some register ranges cause SoC XPU violations. | Protect dwords 0x2c00-0x2fff, 0x3300-0x33ff and 0x3400-0x37ff with CP_PROTECT (KGSL, section 5). Program the SECVID registers through the CP first, because a CPU write can cause an XPU violation (KGSL `adreno.c`). |
| A420 | CCU problem with L1 clock gating. | `RBBM_CLOCK_CTL2_RB[i]` = 0x00002020. |
| A420 | Timing problem with the HLSQ to TP clock enable. | `RBBM_CLOCK_DELAY_HLSQ.EARLY_CYC` >= 2. |
| A420 | ASTC sRGB textures cannot be sampled in one go (Mesa does not say what goes wrong; unverified). | For each ASTC sRGB texture, add a second descriptor without the SRGB bit after the normal ones; the shader samples RGB from the sRGB descriptor and alpha from the extra one. |
| A420 | Register-file sleep. | Linux programs `RBBM_SP_REGFILE_SLEEP_CNTL_0/1` on every A4xx except A420 (no reason given). |
| All (possibly only A420.0) | Odd sampler counts misbehave. | Load samplers in pairs, padding with a zeroed sampler. |
| All | textureGather ignores the descriptor swizzle and cannot gather integer formats. | Add extra descriptors for gathered textures with an identity swizzle and integer formats replaced by the UNORM (8/16-bit) or FLOAT (32-bit) format of the same size; the shader picks the gather4 component variant from the swizzle and converts integer results back. |
| All | No position output from the VS (transform-feedback-only shaders) upsets the hardware. | Point the position register at r0.x. |
| All | The vertex fetch unit needs at least one fetch. | Emit a dummy 1-byte fetch when the VS has no inputs. |
| All | Hardware binning does not work together with a render area that starts away from the origin (as on A3xx). | Mesa uses binning only under the conditions in section 11. |
| All | The ir3 pass that folds type conversions into the instructions that use them does not work reliably (compiler note; unverified). | The compiler skips that pass on A4xx. |
| All | Point sprite coordinates and flat varyings. | Use the VPC interpolation and replacement modes rather than shader code. |

## 17. Kernel-to-user interface

The Linux msm DRM interface (`msm_drm.h`) is the reference that Mesa's A4xx driver expects:

- `GET_PARAM` values: GPU_ID (0x01) = revn (405, 420, 430; mainline has no A418); GMEM_SIZE (0x02) = 262144 or 1572864; CHIP_ID (0x03) = the chip ID; MAX_FREQ
  (0x04) = fast rate in Hz; TIMESTAMP (0x05) = 64-bit `RBBM_PERFCTR_CP_0` (GPU clocks); GMEM_BASE (0x06) = 0x100000 (the value the kernel
  reports for every generation before A6xx gen 3; the A4xx state in this document only uses GMEM offsets); PRIORITIES (0x07) = number of
  rings x scheduler priorities; FAULTS (0x09) and SUSPENDS (0x0a) counters; VA_START and VA_SIZE fail with EINVAL (no per-process page
  tables); HIGHEST_BANK_BIT (0x10), UBWC_SWIZZLE (0x12) and MACROTILE_MODE (0x13) fail with ENOENT (no UBWC); PP_PGTABLE (0x08) = 0;
  RAYTRACING (0x11) = 0; UCHE_TRAP_BASE (0x14) = 0xffff0000ffff0000 (the value also written to `UCHE_TRAP_BASE_LO/HI` during
  initialization); HAS_PRR (0x15) = 0 (it reports whether the Adreno SMMU glue supports partially resident mappings; the A4xx
  IOMMU has no such glue); AQE (0x17) = 0; any other parameter fails with EINVAL.
- `GEM_NEW` with cache flags (cached, write-combined), `GEM_INFO` for the GPU address, `GEM_CPU_PREP`/`CPU_FINI` for CPU access.
- `GEM_SUBMIT` with command buffers of type BUF (0x1), IB_TARGET_BUF (0x2) and CTX_RESTORE_BUF (0x3), buffer lists with READ/WRITE
  flags, fence file descriptors and sync objects; `WAIT_FENCE`; `SUBMITQUEUE_NEW` (one ring).
- User space builds command buffers with 32-bit GPU addresses. The submit interface still accepts per-buffer relocation lists, which
  the kernel applies by patching addresses into the command buffer; Mesa's newer submission path writes the addresses itself and
  sends no relocations, only the list of referenced buffers. The kernel does not otherwise parse command buffers.

A TheoryCraftOS driver can expose any interface, but a Mesa-compatible one needs the GET_PARAM values above, the three
command-buffer types, and the fence semantics of section 10.

Qualcomm's Android user-mode driver talks to KGSL instead (`/dev/kgsl-3d0`, `include/uapi/linux/msm_kgsl.h` in the vendor tree), with
per-process GPU address spaces, explicit cache maintenance (`IOCTL_KGSL_GPUMEM_SYNC_CACHE`) and an optional debug checker that walks
indirect buffers and accepts only known opcodes. Supporting that binary driver would need that interface; it is not described here.

## 18. Implementation checklist

Kernel side:

1. Parse the device tree: register window, interrupt, clocks, power domain, regulators, IOMMU, `sram` (OCMEM), OPP table, chip ID.
   Accept A405 0x04000500, A418 0x04010800, A420 0x04020000 and A430 0x04030000/01/02 (section 1); section 4 gives the vendor nodes
   for SoCs mainline lacks.
2. Load `a420_pm4.fw` and `a420_pfp.fw` (with and without the `qcom/` prefix); keep them for every power-up.
3. Set up the IOMMU domain, a GPU address space between 16 MiB and 4 GiB, and map the ring and the fence memory. Optionally, per
   process page tables switched by the CP (section 9), with the privileged bank and APRIV for kernel buffers.
4. On A418, A420 and A430: allocate GMEM from OCMEM and program the OCMEM power states (stride 4 for `PSGSC_CTL`), region modes and
   graphics MPU or secure lock (section 9).
5. Implement power-up: regulators, clocks (core at the top OPP, RBBM timer at 19.2 MHz), then A430/A418 SP/TP power-up with the clocks
   on.
6. Implement the hardware initialization of section 7 exactly, including per-chip VBIF values, clock gating and the protect list
   (decoded with the byte-address rule of section 5; 24 slots on A430/A418).
7. Upload the microcode (registers, or the KGSL bootstrap of section 8), start the CP, send ME_INIT with protected mode on
   (0x20000000), wait for idle.
8. On A405 and A420, run the power-on fixup dispatch on the first submission after every power-up (section 15).
9. On A430 patch 1, program peak-power detection and the turbo/non-turbo writes on frequency changes (section 15).
10. Implement submission (section 10) with the fence write and interrupt.
11. Implement the interrupt handler, AHB error and protection-fault decoding, and the hang-detect interrupt (section 14).
12. Implement hang detection (a progress timer plus MISC_HANG_DETECT), recovery (VBIF halt, soft reset with SP/TP power-up and warm
    start, or a full power cycle).
13. Implement runtime suspend after 66 ms idle, with SP/TP collapse before the clocks go off.
14. Provide GET_PARAM values, buffer allocation with explicit cache maintenance for cached buffers, and submission with fences.

User side (3D driver):

1. Batch-start state, `CP_LOAD_STATE4` for shaders, constants, samplers (pairs), textures (8 dwords), SSBO and image descriptors.
2. ir3 compiler in its A4xx mode (16-instruction units, constants in 4-vec4 units, flat bypass, the gather and ASTC workarounds).
3. Shared instruction and constant memory layout, external-memory fallback.
4. Vertex fetch and decode setup with the dummy-fetch rule.
5. Render targets, depth and stencil (including separate stencil for Z32F_S8), blending, viewport with WFI, scissors.
6. Bin layout, VSC pipes, binning pass, per-bin restore, render and resolve; the system-memory path for small or non-GMEM work.
7. Draw packets: direct, indexed, indirect, instanced; primitive restart; rasterizer discard.
8. Occlusion and time queries using scratch 4 and the NRT registers.
9. Compute dispatch, direct and indirect, with SSBOs and images.
10. Linear texture layout with 32-pixel pitch alignment, layer-first arrays and level-first 3D textures, border colours.

Items the checklist needs that no source gives are listed in section 19 (MSAA, tiled layouts, transform-feedback draws with
`CP_DRAW_AUTO`).

## 19. Open gaps

Searched for every entry below: Mesa and Linux (the trees in section 2, including the A3xx/A5xx code that shares packets and
registers), the KGSL trees for MSM8994/MSM8992 and APQ8084 (whole `drivers/gpu/msm`, the OCMEM and IOMMU drivers, device trees and
the APQ8084 clock driver), the msm-3.4 KGSL tree, the newer `qcom-graphics-kernel` KGSL (A3xx/A5xx/A6xx code), and the
linux-firmware headers. No Qualcomm register specification for A4xx is public. Each entry is in exactly one of the three groups below.

### No public source

Nothing public answers these, and a driver that wants the feature needs the answer:

- `CP_DRAW_AUTO`: the A4xx payload (32-bit or 64-bit count address). No A4xx driver uses it, so draws from transform-feedback
  counts must be done another way (read the count back and issue an ordinary draw).
- MSAA: the registers have sample-count fields, but neither Mesa nor any KGSL tree shows multisampled rendering or resolve on A4xx.
  A driver can only offer single-sample rendering.
- Tiled layouts: the tile modes TILE4_2 and TILE4_3 exist in the database, but no driver uses tiled textures or render targets in
  system memory, so their layout is unknown. A driver uses linear surfaces (section 9).
- Border-colour entry bytes 8-15 and 24-31 (possibly unorm/snorm encodings): Mesa leaves them 0 and no other source fills them.
- Integer varyings on A420.0: Mesa notes they may need shader-side handling but programs the flat mode anyway; which parts need what
  is not stated anywhere.

### Hardware internals a driver does not need

A driver works by writing the documented values and using the documented packet forms; the meaning behind them is not needed:

- Batch-start values with no known meaning: `RB_RENDER_CONTROL` bit 3, `VFD_CONTROL_0`'s 0xa0000 bits, `HLSQ_CONTROL_4_REG` =
  0x00fcfcfc, `SP_SP_CTRL_REG` 0x140010/0x860010, `GRAS_CL_CLIP_CNTL` bit 19 (0x80000) and every UNKNOWN_* register written at batch
  start. KGSL's power-on fixup writes related values (`HLSQ_CONTROL_4` 0xccfcfcfc, `SP_SP_CTRL` 0x920000) but explains none. Copy the
  values of section 11.
- `TPL1_TP_MODE_CONTROL` (Mesa 0x3a, compute tool 0x38, KGSL fixup 2) and `SP_MODE_CONTROL` (Mesa 0x1e, KGSL fixup 0x18): field
  meanings. Use Mesa's values for rendering and compute.
- `CP_MEM_TO_MEM`, `CP_SET_BIN`, `CP_SET_CONSTANT` (including bit 31) and `CP_REG_TO_MEM` beyond the forms Mesa uses (section 10);
  a driver needs only those forms.
- What the compute tool's `CP_RUN_OPENCL` after `CP_EXEC_CS` does (section 11); Mesa's driver dispatches with `CP_EXEC_CS` alone.
- The meaning of each `CP_INVALIDATE_STATE` bit (KGSL: 0x7fff after a page-table switch; Mesa: 0x1000 per batch; the A2xx-era KGSL
  bits 0x100 vertex and 0x200 pixel belong to a different state layout). Use those two values.
- Which unmarked type-3 opcodes of section 10 the A4xx microcode implements; a driver uses only the marked ones.
- UBO state in `CP_LOAD_STATE4` blocks 6 and 7 (only the database's notes describe them); Mesa reaches UBOs through constants and
  never loads these blocks.
- The layout of `CP_HW_FAULT` and which error interrupts leave the CP halted: both drivers only log the raw value and recover through
  the hang detection of section 10 and bit 24.
- How the UCHE uses `UCHE_TRAP_BASE` (both drivers write 0xffff0000 to both halves).
- `CP_PROTECT_CTRL` bit meanings (both drivers write 7), bit 22 of `CP_POWER_COLLAPSE_CNTL` (KGSL writes 0x00400010) and the
  context-shadow offsets in ME_INIT (A2xx-era values that both drivers send unchanged).
- The VMIDMT block (dwords 0x1000-0x1380 in the A420/A430 crash-dump list) and the XPU block at 0x2c00: no source describes their
  registers; KGSL only reads them for a dump and protects the XPU range (section 5). A driver never programs them.
- Why ASTC sRGB needs the extra descriptor on A420 and why the ir3 conversion-folding pass is off on A4xx: the workarounds of
  section 16 are known and sufficient.

### Needs a hardware test

The sources document the expected behaviour of these; only the hardware can confirm it.

- I/O coherency: both drivers treat the GPU as not coherent with CPU caches (section 9). Test: write a cached buffer from the CPU
  without cleaning, let the GPU copy it, compare.
- SP/TP collapse order: KGSL requires the clocks on while `RBBM_POWER_CNTL_IP` is written (section 15); mainline writes it with the
  clocks off. Test: suspend with each order on A430 and read `RBBM_POWER_STATUS` bit 20.
- Protected mode from ME_INIT: KGSL sends 0x20000000 to turn on CP_PROTECT checking, mainline 0 (section 7). Test: write a protected
  register from an indirect buffer with each value and watch for CP_REG_PROTECT_FAULT.
- Interrupt bits 5-8: KGSL names them ETS_MS_TIMEOUT, ASYNC_OVERFLOW, GPC_ERR and CP_SW, the database ATB_BUS_OVERFLOW, VFD_ERROR,
  CP_SW_INT and CP_T0_PACKET_IN_IB (section 14). Test: put a type-0 packet in an indirect buffer and see which bit is set.
- `CP_INTERRUPT` payload: the APQ8084 KGSL tree sends 0x80000000 and handles CP_RB_INT (bit 15); the IB1/IB2 bits are inferred from
  the mask names (section 10). Test: send each mask bit alone and read `RBBM_INT_0_STATUS`.
- OCMEM `REGION_MODE_CTL`: the downstream driver places region i's THIN bit at bit 4i, mainline at bit i (section 9). Test: set one
  region thin each way and read back or measure the region's behaviour.
- OCMEM graphics MPU granularity: the downstream driver writes 4 KiB-aligned values, mainline raw byte offsets; equal for the GPU's
  partition at offset 0.
- The power-on fixup on A405/A420 (section 15): KGSL says it prevents shader corruption after power-up. Test: many suspend/resume
  cycles with a shader checksum test, with and without the fixup.
- Microcode bootstrap and warm start (section 8): documented by KGSL only; mainline uploads through registers. Test: bootstrap on
  A420/A430 and compare `CP_ME_RAM`/`CP_PFP_UCODE` read-back with the files.
- Per-process page-table switching by the CP (section 9), including the MSM8994/MSM8992 stream-ID routing that sends the CP's
  privileged accesses through the user bank: documented by KGSL only.
- Section 11 details that Mesa states without proof: mirror-clamp only for power-of-two sizes, the width of the LOD bias field,
  `RB_MRT_CONTROL3.STRIDE` = 0, how many of the 16 reserved 64-bit sample counters the RB writes for an occlusion query, the 4-byte
  step between the two `CP_ME_NRT_DATA` writes, the UNK0CONSTID fields as work-group offset, the hardware writing the work-group id
  into the constant file, the 32-unit limit for loading compute shaders through `CP_LOAD_STATE4`, and the guard-band size behind
  `GRAS_CL_GB_CLIP_ADJ`. Mesa's behaviour is recorded; a run confirms it.
- Fields the register database marks as guesses are flagged "(unverified)" in [AdrenoA4xx.Registers.md](AdrenoA4xx.Registers.md);
  KGSL's register header gives offsets only, so it settles none of them. In [AdrenoA4xx.Formats.md](AdrenoA4xx.Formats.md), the
  conversion of INT vertex formats to float by the fetcher is implied by Mesa's use only.
- Nothing in this document has been checked on hardware by this project.
