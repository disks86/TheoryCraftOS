# Qualcomm Adreno A3xx (A305, A305B, A306, A306A, A320, A330)

The Adreno 3xx family is the first Qualcomm GPU generation with unified scalar shader cores (the ir3 instruction set). It renders
through an on-chip tile memory (GMEM) with optional hardware binning, is driven by a two-engine command processor (PFP and ME)
reading PM4 packets, and sits behind the SoC's IOMMU with 32-bit GPU virtual addresses. This document describes what a driver must
program to bring the GPU up, submit work, and render with OpenGL ES 3.0 class state. The PM4 packet encoding shared by all Adreno
generations is in [AdrenoCommandStream.md](AdrenoCommandStream.md), and the shader instruction set in
[Ir3ShaderIsa.md](Ir3ShaderIsa.md). The previous and next generations are [AdrenoA2xx.md](AdrenoA2xx.md) and
[AdrenoA4xx.md](AdrenoA4xx.md).

Companion files (generated tables):

- [AdrenoA3xx.Registers.md](AdrenoA3xx.Registers.md): every known register of the A3XX and AXXX (command processor) domains with
  offsets and bit fields, the sampler and texture descriptor layouts, and all A3xx enums (formats, perf-counter selectors, modes).
- [AdrenoA3xx.Commands.md](AdrenoA3xx.Commands.md): the type-3 opcodes and events valid on A3xx and the payload layouts of the
  packets an A3xx driver uses.
- [AdrenoA3xx.Formats.md](AdrenoA3xx.Formats.md): API format to vertex / texture / render-target format and swap mapping, and the
  depth formats.

## 1. Scope and identification

### 1.1 Chips

| Chip | Chip ID | GPU ID (revn) | GMEM | Shader cores (SP) | GMEM is | Microcode | Example SoC |
|---|---|---|---|---|---|---|---|
| A305 | 0x03000520 | 305 | 256 KB | 1 | internal | a300_pm4.fw, a300_pfp.fw | MSM8930 class (unverified) |
| A305B | 0x03000512 | 0 (identified by chip ID) | 128 KB | 1 | OCMEM | a330_pm4.fw, a330_pfp.fw | MSM8226 (compatible qcom,adreno-305.18) |
| A306 | 0x03000600 | 307 | 128 KB | 1 | internal | a300_pm4.fw, a300_pfp.fw | MSM8916 (qcom,adreno-306.0) |
| A306A (marketed A308) | 0x03000620 | 308 | 128 KB | 1 | internal | a300_pm4.fw, a300_pfp.fw | MSM8917 (qcom,adreno-306.32) |
| A320 | 0x03020000, 0x03020001, 0x03020002 | 320 | 512 KB | 4 | internal | a300_pm4.fw, a300_pfp.fw | APQ8064 (qcom,adreno-320.2) |
| A330 | 0x03030000, 0x03030001, 0x03030002 | 330 | 1 MB | 4 | OCMEM | a330_pm4.fw, a330_pfp.fw | MSM8974 (330.1), MSM8974Pro (330.2) |

Notes on the table:

- The Linux driver and Mesa disagree on the GPU ID of the 0x03000600 part: the kernel reports 307 for it, Mesa calls it FD307 and
  matches it by chip ID. The A306A reports revn 308 in the kernel and Mesa names it FD306A. Match these two parts by chip ID.
- A305B has no GPU ID at all (revn 0); match it by chip ID 0x03000512. User space receives the chip ID through `MSM_PARAM_CHIP_ID`.
- An A330 with patch level above 0 (`chip_id & 0xff` nonzero) is "A330v2" and takes a different VBIF/clock-gating setup (section 7).
- GMEM on A330 and A305B is a slice of the SoC's OCMEM (on-chip SRAM) that the GPU must allocate at probe time (section 9.5). On the
  other parts GMEM is inside the GPU.
- Shader core counts are from Mesa's device table. The SP count matters for private (spill) memory sizing (section 11.4).

### 1.2 Chip ID

The chip ID is a 32-bit value `core << 24 | major << 16 | minor << 8 | patch`. On device-tree systems it comes from the GPU node's
compatible string, not from a register:

- `qcom,adreno-XYZ.W` (or `amd,imageon-XYZ.W`): core = X, major = Y, minor = Z (one decimal digit each), patch = W (decimal). So
  `qcom,adreno-305.18` is 0x03000512 and `qcom,adreno-306.32` is 0x03000620.
- `qcom,adreno-XXXXXXXX` (8 hex digits): the chip ID itself.
- A legacy `qcom,chipid` integer property is accepted when the compatible does not carry it.

The generic compatible that follows the specific one is `qcom,adreno` (also matched: `qcom,adreno-3xx`, `amd,imageon`,
`qcom,kgsl-3d0`). Matching a catalog entry compares the chip ID exactly; an entry may list several IDs (A320 and A330 list patch 0,
1 and 2).

`RBBM_HW_VERSION` (0x0000), `RBBM_HW_RELEASE` (0x0001) and `RBBM_HW_CONFIGURATION` (0x0002) exist, but neither reference driver reads
them, so their encoding is not known (unverified).

### 1.3 Revision classes used by workarounds

| Class | Condition | Used for |
|---|---|---|
| "patch level 0" (p0) | `(chip_id & 0xff0000ff) == 0x03000000`: A306 (0x03000600), A320.0, A330.0 | dummy draw before every draw and after state restore (section 16) |
| A320 | GPU ID 320 | binning-pass workaround draw, RBBM_CLOCK_CTL bits cleared during rendering (section 16) |
| A306 / A306A | chip ID | VBIF has 3 XIN ports instead of 6 (section 15.3) |
| A330v2 | GPU ID 330 and patch > 0 | different VBIF and RBBM_GPR0_CTL values (section 7) |

## 2. Sources

Linux (21eda3ea, 7.4-rc7):

- `drivers/gpu/drm/msm/adreno/a3xx_gpu.c`, `a3xx_gpu.h`, `a3xx_catalog.c`
- `drivers/gpu/drm/msm/adreno/adreno_gpu.c`, `adreno_gpu.h`, `adreno_device.c`
- `drivers/gpu/drm/msm/msm_gpu.c`, `msm_gpu.h`, `msm_ringbuffer.c`, `msm_ringbuffer.h`, `msm_iommu.c`
- `drivers/soc/qcom/ocmem.c`, `include/soc/qcom/ocmem.h`
- `include/uapi/drm/msm_drm.h`
- `Documentation/devicetree/bindings/display/msm/gpu.yaml`
- `arch/arm/boot/dts/qcom/qcom-apq8064.dtsi`, `qcom-msm8974.dtsi`, `qcom-msm8974pro.dtsi`, `qcom-msm8226.dtsi`
- `arch/arm64/boot/dts/qcom/msm8916.dtsi`, `msm8917.dtsi`

Mesa (3a97c266, 27.0.0-devel):

- `src/freedreno/registers/adreno/a3xx.xml`, `adreno_common.xml`, `adreno_pm4.xml`, `ocmem.xml`
- `src/freedreno/common/freedreno_devices.py`, `freedreno_dev_info.py`, `freedreno_guardband.h`
- `src/freedreno/fdl/freedreno_layout.h`
- `src/freedreno/ir3/ir3_compiler.c`, `ir3.c`, `ir3_nir.c`, `ir3_context.c`
- `src/gallium/drivers/freedreno/ir3/ir3_gallium.c`, `ir3_gallium.h` (private memory sizing, point-sprite inputs)
- `src/freedreno/decode/cffdec.c`
- `src/freedreno/drm/freedreno_ringbuffer.h`
- `src/gallium/drivers/freedreno/a3xx/fd3_emit.c`, `fd3_emit.h`, `fd3_gmem.c`, `fd3_program.c`, `fd3_draw.c`, `fd3_format.c`,
  `fd3_texture.c`, `fd3_resource.c`, `fd3_screen.c`, `fd3_context.c`, `fd3_query.c`, `fd3_rasterizer.c`, `fd3_zsa.c`,
  `fd3_blend.c`
- `src/gallium/drivers/freedreno/freedreno_gmem.c`, `freedreno_draw.h`, `freedreno_util.h`, `freedreno_util.c`,
  `freedreno_texture.c`, `freedreno_texture.h`, `freedreno_query_hw.c`, `freedreno_screen.c`, `freedreno_screen.h`,
  `freedreno_batch.c`, `freedreno_state.c`, `freedreno_context.h`

## 3. Hardware overview

The register names map onto these blocks (register prefix in brackets):

| Block | Role |
|---|---|
| RBBM [RBBM_] | Register backbone: chip ID, software reset, clock gating control, AHB error reporting, interrupt status/mask/clear, busy status, performance counters, hang detection. |
| CP [CP_] | Command processor. The PFP (prefetch parser) reads the ring and indirect buffers and handles some packets; the ME (micro engine) executes the rest. Both run microcode loaded by the driver. It also holds 8 scratch registers, the protected-register table and the ring/IB pointers. |
| VBIF [VBIF_] | Bus interface to the SoC fabric (AXI): request queue depths, arbitration, out-of-order settings, halt handshake, bus perf counters. |
| UCHE [UCHE_] | Unified L2 cache for vertex fetch, textures and shader memory; has a line-size mode and an invalidate interface. |
| PC / VGT [PC_, VGT_] | Primitive control: draw initiation, vertex reuse, primitive restart, visibility stream (binning) consumption. |
| VFD [VFD_] | Vertex fetch and decode: 16 fetch slots and 16 decode slots feeding VS input registers. |
| HLSQ [HLSQ_] | High-level sequencer: shader thread allocation, constant and instruction storage, state loads from CP_LOAD_STATE, compute dispatch registers (HLSQ_CL_). |
| SP [SP_] | Shader processors (1 or 4): run VS and FS programs, private memory (spill) configuration, output routing. |
| TPL1 / TP [TPL1_, TP] | Texture pipe: sampler/descriptor offsets, border colour tables. |
| VPC [VPC_] | Varying packing between VS outputs and FS inputs; interpolation and point-sprite replacement modes. |
| GRAS [GRAS_] | Clipper (CL), setup unit (SU), scan converter (SC), TSE and RAS stages: viewport, clipping, culling, polygon offset, scissors. |
| RB [RB_] | Render backend: MRT setup, blending, depth/stencil, alpha test, GMEM base, resolves (copy to memory), occlusion sample counting. |
| VSC [VSC_] | Visibility stream compressor: during the binning pass writes per-pipe visibility streams that the render pass consumes. |
| MARB | Memory arbiter in the RB (only a mode bit is known). |
| GMEM | Tile buffer (128 KB to 1 MB); colour and depth/stencil of the current bin live there during rendering. |

Data flow for a draw: the CP parses the draw packet and starts the PC, which pulls vertices through VFD (via UCHE); HLSQ allocates
VS threads on the SPs; VS outputs go through VPC to GRAS for clip, cull and rasterisation; HLSQ starts FS threads; the FS writes
colour and depth to the RB, which blends into GMEM. At the end of each bin the RB copies ("resolves") GMEM to system memory.

The GPU has two register "contexts": the range 0x2000-0x23ff holds the pipeline state written by packets, and the kernel's register
dump also reads a parallel range at 0x2400-0x27ff with the same layout (unverified: second context bank for state pipelining).

## 4. Bus resources

| Resource | Value |
|---|---|
| MMIO | One region, named `kgsl_3d0_reg_memory`. Size 0x10000 on MSM8974 / MSM8226 (at 0xfdb00000), 0x20000 on APQ8064 (at 0x04300000) and MSM8916 / MSM8917 (at 0x01c00000). Register offset n (dwords) is at byte offset n * 4. |
| Interrupt | One, level-high (GIC SPI 80 on APQ8064, SPI 33 on the others), named `kgsl_3d0_irq`. |
| Clocks | See the table below. The `core` clock rate is the shader/core frequency; `rbbmtimer` is not used on A3xx. |
| Power domain | One GDSC (OXILICX_GDSC on MSM8974 / MSM8226, OXILI_GDSC on MSM8916, OXILI_GX_GDSC on MSM8917). APQ8064 has none in the device tree. |
| Regulators | Optional `vdd` and `vddcx` (legacy boards); enabled before the clocks. |
| Interconnect | `gfx-mem` (GPU to DDR) and `ocmem` (GPU to OCMEM, optional). A node without an `interconnects` property (MSM8226, APQ8064, MSM8916, MSM8917 in the reviewed trees) gets no bandwidth vote; only MSM8974 lists both paths. |
| IOMMU | Required. APQ8064 uses two MSM IOMMU instances (gfx3d, gfx3d1) with 32 + 32 context IDs; MSM8916 / MSM8917 use the SMMU. |
| OCMEM | `sram` phandle to the OCMEM child node on A330 / A305B SoCs (MSM8974: 1 MB at OCMEM offset 0; MSM8226: 128 KB). |
| Frequencies | Operating-points table. Examples: MSM8974 320 / 200 / 27 MHz; MSM8226 450 / 320 / 200 / 19 MHz; MSM8916 400 / 19.2 MHz; MSM8917 598 / 523.2 / 484.8 / 400 / 270 / 19.2 MHz. Without a table an A320 gets a single 450 MHz point; any other A3xx fails to probe. The highest point is the run rate (`fast_rate`). |

Clock names by chip (device-tree binding):

| Chip | Clocks |
|---|---|
| A305, A330 | `core`, `iface`, `mem_iface` |
| A306 / A306A | `core`, `iface`, `mem_iface`, `alt_mem_iface`, `gfx3d`, optionally `mem` after `iface` (MSM8916 has it: the GMEM clock) |
| A320 | `core`, `iface`, `mem`, `mem_iface` |

On MSM8974 `core` is the GFX3D clock, `iface` the AHB clock and `mem_iface` the AXI clock. The legacy clock name `core_clk` is accepted
for `core`. A "bus" clock (`ebi1`) may be present on old boards.

## 5. Register reference

All registers are 32 bits wide, accessed with 32-bit loads and stores at `base + offset * 4`. The full list with bit fields is in
[AdrenoA3xx.Registers.md](AdrenoA3xx.Registers.md). Reset values are not documented in the sources except where stated.

### 5.1 Address map

| Dword range | Block |
|---|---|
| 0x0000-0x0123 | RBBM (version, reset, clocks, AHB, status, interrupts, perf counters, RBBM_RBBM_CTL 0x0100) |
| 0x01c0-0x01ff | CP ring buffer, queue thresholds, microcode load ports, CP_INT_*, CP_ME_CNTL, CP_DEBUG (AXXX domain) |
| 0x0440-0x047f | CP perf counter select, IB1/IB2 base and size, CP_HW_FAULT, CP_PROTECT_CTRL/STATUS, CP_PROTECT[0..15], CP_STAT |
| 0x054d | CP_AHB_FAULT |
| 0x0578-0x057f | CP_SCRATCH_REG0..7 |
| 0x0600-0x0614 | CP ME event source/address/data registers |
| 0x0c00-0x0c4b | VSC (bin size, size buffer address, 8 pipes), perf counter selects |
| 0x0c80-0x0cc7 | GRAS debug, user clip planes, RB GMEM base, RB debug, RB perf selects |
| 0x0ce0 | RB_FRAME_BUFFER_DIMENSION |
| 0x0e00-0x0f09 | HLSQ/VFD/VPC/UCHE/SP/TP perf selects and debug, SP global memory, UCHE cache mode and invalidate |
| 0x2040-0x2115 | GRAS clip/setup/scan and RB state (context registers) |
| 0x21e1-0x21fd | PC and VGT state |
| 0x2200-0x221a | HLSQ state, including compute (CL) registers |
| 0x2240-0x228b | VFD and VPC state |
| 0x22c0-0x22ff | SP state |
| 0x2301-0x2343 | PA_SC_AA_CONFIG, TPL1 texture offsets and border colour bases |
| 0x3000-0x3081 | VBIF |

### 5.2 Registers the kernel driver programs

| Offset | Name | Use |
|---|---|---|
| 0x0010 | RBBM_CLOCK_CTL | Hardware clock gating control (per-chip value, section 7). |
| 0x0012 | RBBM_SP_HYST_CNT | SP idle hysteresis count. |
| 0x0018 | RBBM_SW_RESET_CMD | Write 1 then 0 to soft-reset the GPU. |
| 0x0020 | RBBM_AHB_CTL0 | 1 enables AHB error reporting (with CTL1). |
| 0x0021 | RBBM_AHB_CTL1 | 0xa6ffffff: AHB error reporting configuration (fields unknown). |
| 0x002e | RBBM_GPR0_CTL | A330 only (0 on v1, 0x05515455 on v2; meaning unknown). |
| 0x0030 | RBBM_STATUS | Busy bits per block; bit 31 GPU_BUSY. |
| 0x0033 | RBBM_WAIT_IDLE_CLOCKS_CTL | Idle detection hysteresis. |
| 0x0050 | RBBM_INTERFACE_HANG_INT_CTL | Hang detection: 0x00010fff (bit 16 enables, low bits are the timeout; unverified split). |
| 0x0060 | RBBM_INT_SET_CMD | Software-raise interrupt bits (unused). |
| 0x0061 | RBBM_INT_CLEAR_CMD | Write 1s to clear INT_0 status bits. |
| 0x0063 | RBBM_INT_0_MASK | Interrupt enable, bit layout A3XX_INT0 (section 14). |
| 0x0064 | RBBM_INT_0_STATUS | Pending interrupt bits. |
| 0x0080 | RBBM_PERFCTR_CTL | Bit 0 enables the performance counters. |
| 0x0088 | RBBM_GPU_BUSY_MASKED | 0xffffffff: every block counts toward the GPU-busy counter. |
| 0x0094/0x0095 | RBBM_PERFCTR_RBBM_1_LO/HI | 64-bit busy-cycle counter at the core clock (used for frequency scaling). |
| 0x0100 | RBBM_RBBM_CTL | 0x00030000 enables the power counters (fields unknown). |
| 0x01c0 | CP_RB_BASE | Ring buffer GPU address. |
| 0x01c1 | CP_RB_CNTL | BUFSZ 5:0 = log2(size in bytes / 8); BLKSZ 13:8 = log2(block bytes / 8); BUF_SWAP 17:16; POLL_EN 20; NO_UPDATE 27 (do not write the read pointer to memory); RPTR_WR_EN 31. |
| 0x01c3 | CP_RB_RPTR_ADDR | Memory address the CP writes the read pointer to when NO_UPDATE is clear (bits 31:2) and swap (1:0). |
| 0x01c4 | CP_RB_RPTR | Current read pointer (dwords). |
| 0x01c5 | CP_RB_WPTR | Write pointer (dwords); writing it starts fetching. |
| 0x01c9/0x01ca | CP_PFP_UCODE_ADDR/DATA | PFP microcode load port (address auto-increments on data writes). |
| 0x01d5 | CP_QUEUE_THRESHOLDS | Prefetch queue split: CSQ_IB1_START 3:0, CSQ_IB2_START 11:8, CSQ_ST_START 19:16. |
| 0x01f2 | CP_INT_CNTL | CP-level interrupt masks (not programmed by the kernel). |
| 0x01f6 | CP_ME_CNTL | HALT bit 28 stops the ME, BUSY bit 29. Write 0 to start the ME. |
| 0x01f8/0x01fa | CP_ME_RAM_WADDR / CP_ME_RAM_DATA | ME (PM4) microcode load port. |
| 0x01fc | CP_DEBUG | DYNAMIC_CLK_DISABLE bit 27, MIU_128BIT_WRITE_ENABLE bit 25 (others in the register file). |
| 0x0458-0x045b | CP_IB1_BASE, CP_IB1_BUFSZ, CP_IB2_BASE, CP_IB2_BUFSZ | Current indirect buffer addresses and remaining sizes (read for hang detection). |
| 0x045e | CP_PROTECT_CTRL | 7: enable register protection (bit meaning unverified). |
| 0x0460-0x046f | CP_PROTECT[0..15] | Protected ranges (section 5.4). |
| 0x0578-0x057f | CP_SCRATCH_REG0..7 | Scratch; the kernel writes the fence sequence number to REG2. |
| 0x0cc0 | RB_GMEM_BASE_ADDR | OCMEM base of GMEM, in 16 KB units (address >> 14). |
| 0x0e82 | UCHE_CACHE_MODE_CONTROL_REG | 1 selects 64-byte cache lines; the reset value 0xe0 means 32-byte lines. |
| 0x3001-0x305f | VBIF_* | Bus setup (section 7). |
| 0x3080/0x3081 | VBIF_XIN_HALT_CTRL0/1 | Halt request mask / halt acknowledge (section 15.3). |

### 5.3 RBBM_STATUS (0x0030)

| Bit | Name | Bit | Name |
|---|---|---|---|
| 0 | HI_BUSY | 22 | VPC_BUSY |
| 1 | CP_ME_BUSY | 23 | UCHE_BUSY |
| 2 | CP_PFP_BUSY | 24 | SP_BUSY |
| 14 | CP_NRT_BUSY | 25 | TPL1_BUSY |
| 15 | VBIF_BUSY | 26 | MARB_BUSY |
| 16 | TSE_BUSY | 27 | VSC_BUSY |
| 17 | RAS_BUSY | 28 | ARB_BUSY |
| 18 | RB_BUSY | 29 | HLSQ_BUSY |
| 19 | PC_DCALL_BUSY | 30 | GPU_BUSY_NOHC |
| 20 | PC_VSD_BUSY | 31 | GPU_BUSY |
| 21 | VFD_BUSY | | |

### 5.4 Register protection (CP_PROTECT)

Each CP_PROTECT[n] entry makes a register range inaccessible to type-0 packets and register-writing packets from indirect buffers:
BASE_ADDR bits 16:0, MASK_LEN bits 28:24, TRAP_WRITE bit 29, TRAP_READ bit 30 (the shared `adreno_cp_protect` layout of the register
database). Encoding: BASE_ADDR = byte address of the first register (dword offset * 4), MASK_LEN = log2(number of registers), and
both trap bits set to block reads and writes (only TRAP_WRITE to allow reads). The range length must be a power of two and the base
a multiple of it: the hardware silently masks the low base bits, so a misaligned base protects a different, aligned range. This is
the encoding the kernel's protect helper produces for A4xx/A5xx (`adreno_gpu.h`, `ADRENO_PROTECT_RW`); the A3xx kernel writes raw
values, and every one of them decodes consistently with it (all set both trap bits). A violation raises INT_0 bit 16
(CP_REG_PROTECT_FAULT) and stops the CP.

| Entry | Value | Protects (dword offsets) | Group |
|---|---|---|---|
| 0 | 0x63000040 | 0x0010-0x0017 | RBBM clocks, reset |
| 1 | 0x62000080 | 0x0020-0x0023 | RBBM AHB |
| 2 | 0x600000cc | 0x0033 | RBBM idle clocks |
| 3 | 0x60000108 | 0x0042 | RBBM |
| 4 | 0x64000140 | 0x0050-0x005f | RBBM hang detection |
| 5 | 0x66000400 | 0x0100-0x013f | RBBM control |
| 6 | 0x65000700 | 0x01c0-0x01df | CP ring and microcode ports |
| 7 | 0x610007d8 | 0x01f6-0x01f7 | CP_ME_CNTL, CP_ME_STATUS |
| 8 | 0x620007e0 | 0x01f8-0x01fb | CP ME RAM ports |
| 9 | 0x61001178 | 0x045e-0x045f | CP_PROTECT_CTRL/STATUS |
| 10 | 0x64001180 | 0x0460-0x046f | CP_PROTECT table |
| 11 | 0x60003300 | 0x0cc0 | RB_GMEM_BASE_ADDR |
| 12 | 0x6b00c000 | 0x3000-0x37ff | VBIF |

Entries 13-15 are left 0 (disabled).

### 5.5 Register dump ranges

For a hang dump, read these inclusive dword ranges (pairs, in order; this is the set the kernel reads):
0x0000-0x0002, 0x0010-0x0012, 0x0018, 0x0020-0x0027, 0x0029-0x002b, 0x002e-0x0033, 0x0040-0x0042, 0x0050-0x005c, 0x0060-0x006c,
0x0080-0x0082, 0x0084-0x0088, 0x0090-0x00e5, 0x00ea-0x00ed, 0x0100, 0x0110-0x0123, 0x01c0-0x01c1, 0x01c3-0x01c5, 0x01c7,
0x01d5-0x01d9, 0x01dc-0x01dd, 0x01ea, 0x01ee-0x01f1, 0x01f5, 0x01fc-0x01ff, 0x0440, 0x0443, 0x0445, 0x044d-0x044f, 0x0452,
0x0454-0x046f, 0x047c, 0x047f, 0x0578-0x057f, 0x0600-0x0602, 0x0605-0x0607, 0x060a-0x060e, 0x0612-0x0614, 0x0c01-0x0c02,
0x0c06-0x0c1d, 0x0c3d-0x0c3f, 0x0c48-0x0c4b, 0x0c80, 0x0c88-0x0c8b, 0x0ca0-0x0cb7, 0x0cc0-0x0cc1, 0x0cc6-0x0cc7, 0x0ce4-0x0ce5,
0x0e00-0x0e05, 0x0e0c, 0x0e22-0x0e23, 0x0e41-0x0e45, 0x0e64-0x0e65, 0x0e80-0x0e82, 0x0e84-0x0e89, 0x0ea0-0x0ea1, 0x0ea4-0x0ea7,
0x0ec4-0x0ecb, 0x0ee0, 0x0f00-0x0f01, 0x0f03-0x0f09, then the context ranges 0x2040, 0x2044, 0x2048-0x204d, 0x2068-0x2069,
0x206c-0x206d, 0x2070, 0x2072, 0x2074-0x2075, 0x2079-0x207a, 0x20c0-0x20d3, 0x20e4-0x20ef, 0x2100-0x2109, 0x210c, 0x210e,
0x2110-0x2111, 0x2114-0x2115, 0x21e4, 0x21ea, 0x21ec-0x21ed, 0x21f0, 0x2200-0x2212, 0x2214-0x2217, 0x221a, 0x2240-0x227e,
0x2280-0x228b, 0x22c0, 0x22c4-0x22ce, 0x22d0-0x22d8, 0x22df-0x22e6, 0x22e8-0x22e9, 0x22ec, 0x22f0-0x22f7, 0x22ff, 0x2340-0x2343,
the same context ranges again with 0x400 added (0x2440 ... 0x2743), and the VBIF ranges 0x300c-0x300e, 0x301c-0x301d, 0x302a,
0x302c-0x302d, 0x3030-0x3031, 0x3034-0x3036, 0x303c, 0x305e-0x305f.

## 6. Access patterns

- **Direct MMIO.** Every register is directly addressable; there is no index/data indirection for the GPU's own registers (the
  microcode RAMs and debug RAMs use address/data port pairs: CP_ME_RAM_WADDR/DATA, CP_PFP_UCODE_ADDR/DATA, CP_ROQ_ADDR/DATA,
  CP_MEQ_ADDR/DATA, CP_STATE_DEBUG_INDEX/DATA, VPC_VPC_DEBUG_RAM_SEL/READ).
- **From the command stream.** Pipeline state is normally written by the CP: type-0 packets write consecutive registers, CP_REG_RMW
  does a read-modify-write, CP_SET_CONSTANT with type 4 writes registers at 0x2000 and above and can add a register's value to the
  payload, and CP_LOAD_STATE fills the HLSQ/TP state memories. See [AdrenoA3xx.Commands.md](AdrenoA3xx.Commands.md).
- **Protected registers.** The ranges in section 5.4 can only be written by the CPU (or by the ring buffer itself before protection
  is enabled). Kernel-only state (clocks, VBIF, ring) belongs there.
- **Ordering inside the command stream.** Some state must not change while earlier work still uses it. Insert CP_WAIT_FOR_IDLE (WFI)
  before writing: the viewport (GRAS_CL_VPORT_*), each user clip plane (GRAS_CL_USER_PLANE[n]), VSC_BIN_SIZE, UCHE invalidates,
  indirect CP_LOAD_STATE of constants (section 16), and before the GMEM resolve and restore sequences. Emit a CP_EVENT_WRITE
  HLSQ_FLUSH before loading new constants or switching bins so pending lazy HLSQ state updates are flushed.
- **Polling.** Waiting for idle means: wait until CP_RB_RPTR equals the last written CP_RB_WPTR, then wait until RBBM_STATUS bit 31
  clears. Use a timeout (the kernel uses 1 s for each step) and treat a timeout as a hang.
- **Locking.** The ring write pointer, the IRQ handler's status/clear pair and the suspend path's VBIF halt must be serialised with
  submission. There is a single ring on A3xx.

## 7. Initialization

Order (each step must finish before the next):

1. Enable regulators (`vdd`, `vddcx` if present), the power domain, then the clocks: set `core` to the highest operating point (or
   450 MHz on an A320 without a table), enable `core`, `iface`, `mem`, `mem_iface`, `alt_mem_iface`, `gfx3d` as present, then the
   `bus`/AXI clock. Vote the interconnect bandwidth: `gfx-mem` (and `ocmem`) at highest core rate * 8 bytes per second.
2. On A330 / A305B: allocate GMEM from OCMEM (section 9.5) once at probe time.
3. Program VBIF for the chip (values written in this order):

| Register | A305 | A305B | A306 | A306A | A320 | A330v2 | A330 (v1) |
|---|---|---|---|---|---|---|---|
| VBIF_IN_RD_LIM_CONF0 (0x302c) | 0x10101010 | 0x00181818 | | | 0x10101010 | | 0x18181818 |
| VBIF_IN_RD_LIM_CONF1 (0x302d) | 0x10101010 | | | | 0x10101010 | | 0x18181818 |
| VBIF_OUT_RD_LIM_CONF0 (0x3034) | 0x10101010 | 0x00000018 | 0x0000000a | 0x00000010 | 0x10101010 | | 0x18181818 |
| VBIF_OUT_WR_LIM_CONF0 (0x3035) | 0x10101010 | 0x00000018 | 0x0000000a | 0x00000010 | 0x10101010 | | 0x18181818 |
| VBIF_DDR_OUT_MAX_BURST (0x3036) | 0x00000303 | 0x00000303 | | | 0x00000303 | 0x00000303 | 0x00000303 |
| VBIF_IN_WR_LIM_CONF0 (0x3030) | 0x10101010 | 0x00181818 | | | 0x10101010 | | 0x18181818 |
| VBIF_IN_WR_LIM_CONF1 (0x3031) | 0x10101010 | | | | 0x10101010 | | 0x18181818 |
| VBIF_GATE_OFF_WRREQ_EN (0x302a) | 0x000000ff | | | | 0x000000ff | 0x0000003f | 0x0000003f |
| VBIF_ARB_CTL (0x303c) | 0x00000030 | | | | 0x00000030 | | 0x00000030 |
| VBIF_ROUND_ROBIN_QOS_ARB (0x3049) | | 0x0003 | 0x0003 | 0x0003 | | 0x0003 | 0x0001 |
| VBIF_OUT_AXI_AOOO_EN (0x305e) | 0x0000003c | | | | 0x0000003c | | 0x0000003f |
| VBIF_OUT_AXI_AOOO (0x305f) | 0x003c003c | | | | 0x003c003c | | 0x003f003f |
| VBIF_ABIT_SORT (0x301c) | | | | | 0x000000ff | 0x0001003f | 0x0001003f |
| VBIF_ABIT_SORT_CONF (0x301d) | | | | | 0x000000a4 | 0x000000a4 | 0x000000a4 |
| VBIF_CLKON (0x3001) | | | | | | | 0x00000001 |

   Empty cells are left at their reset value. The 0x10 and 0x18 bytes set 16- and 24-deep request queues per port; ARB_CTL 0x30
   selects round-robin arbitration between the two AXI ports; AOOO enables out-of-order AXI responses; ABIT_SORT enables 1 KB
   address sorting; VBIF_CLKON 1 disables VBIF clock gating so the AXI clock can run faster than the core (all meanings from the
   reference driver's intent, field layouts unknown). On A330v2 most VBIF registers already hold correct power-on values. A305 is
   GPU ID 305 (not A305B). A305, A320 and A330 v1 write their registers in table row order. The others write in this order:
   A305B IN_RD_LIM_CONF0, IN_WR_LIM_CONF0, OUT_RD_LIM_CONF0, OUT_WR_LIM_CONF0, DDR_OUT_MAX_BURST, ROUND_ROBIN_QOS_ARB; A306 and A306A
   ROUND_ROBIN_QOS_ARB, OUT_RD_LIM_CONF0, OUT_WR_LIM_CONF0; A330v2 ABIT_SORT, ABIT_SORT_CONF, GATE_OFF_WRREQ_EN, DDR_OUT_MAX_BURST,
   ROUND_ROBIN_QOS_ARB. Whether the order matters is not known (unverified); keep it. A chip that matches no row is a driver bug
   (the kernel stops there).

4. RBBM and cache setup, in order:
   - RBBM_GPU_BUSY_MASKED = 0xffffffff
   - RBBM_SP_HYST_CNT = 0x10
   - RBBM_WAIT_IDLE_CLOCKS_CTL = 0x10
   - RBBM_AHB_CTL0 = 0x00000001
   - RBBM_AHB_CTL1 = 0xa6ffffff
   - RBBM_RBBM_CTL = 0x00030000
   - RBBM_INTERFACE_HANG_INT_CTL = 0x00010fff
   - UCHE_CACHE_MODE_CONTROL_REG = 0x00000001
   - RBBM_CLOCK_CTL = 0xaaaaaaaa on A305B, A306, A306A and A330v2; 0xbfffffff on A320; 0xbffcffff on A330 v1; not written on A305.
   - RBBM_GPR0_CTL = 0x05515455 on A330v2, 0 on A330 v1.
   - RB_GMEM_BASE_ADDR = OCMEM GMEM offset >> 14, when GMEM is in OCMEM.
   - RBBM_PERFCTR_CTL = 1
   - RBBM_INT_0_MASK = 0x0231ef22 (section 14).
5. Reset the ring state in memory: read/write pointers 0, fence slot left at the last retired sequence number.
6. CP_RB_CNTL = BUFSZ(log2(ring bytes / 8)) | BLKSZ(log2(32 / 8) = 2) | NO_UPDATE. For the 32 KB ring this is
   0x0800020c. CP_RB_BASE = ring GPU address (32-bit). The read pointer is then only available from CP_RB_RPTR.
7. CP_PROTECT_CTRL = 7, then CP_PROTECT[0..12] as in section 5.4.
8. CP_DEBUG = 0x0a000000 (DYNAMIC_CLK_DISABLE | MIU_128BIT_WRITE_ENABLE).
9. Load the ME microcode: CP_ME_RAM_WADDR = 0, then write dwords 1 to n-1 of the PM4 file to CP_ME_RAM_DATA (dword 0 is skipped).
10. Load the PFP microcode: CP_PFP_UCODE_ADDR = 0, then write dwords 1 to n-1 of the PFP file to CP_PFP_UCODE_DATA.
11. CP_QUEUE_THRESHOLDS: 0x000e0602 (IB1_START 2, IB2_START 6, ST_START 14) on A305, A306, A306A and A320; 0x003e2008 on A330 and
    A305B (taken from the vendor driver; it sets bits 13, 20 and 21, outside the known 4-bit fields. Read with 6-bit fields at the
    same positions it would be IB1 8, IB2 32, ST 62, which suggests wider fields on these parts, unverified). The CP prefetch
    queue sizes the kernel targets with the first value are ring 16, state 16, IB1 32 and IB2 64 bytes (unverified units).
12. CP_ME_CNTL = 0 (release the ME halt).
13. Submit CP_ME_INIT (section 8.3) as the first ring packet, write CP_RB_WPTR, and wait for idle (section 6). Failure to idle means
    the microcode or the setup is wrong.

The kernel runs steps 3-13 with the GPU interrupt disabled, and repeats them after every resume and reset.

## 8. Firmware

### 8.1 Files

| Chips | ME (PM4) file | PFP file |
|---|---|---|
| A305, A306, A306A, A320 | `a300_pm4.fw` | `a300_pfp.fw` |
| A330, A305B | `a330_pm4.fw` | `a330_pfp.fw` |

The files are looked up as `qcom/<name>` first, then `<name>` (legacy location). There is no zap shader or GMU on A3xx.

### 8.2 Layout and loading

Both files are arrays of little-endian 32-bit words. Dword 0 is a header that is not loaded (its meaning is unknown, unverified).
The ME image's version is dword 1, the PFP image's version is dword 5 (both only printed). Load the rest through the address/data
ports as in section 7 steps 9-10; the address register auto-increments. No checksum or signature is checked by the hardware or the
reference driver. The microcode RAM sizes are not documented; the files fit (unverified upper bound).

### 8.3 CP_ME_INIT

After loading, the first packet on the ring is a type-3 CP_ME_INIT (opcode 0x48) with 17 payload dwords:

| Dword | Value | Meaning |
|---|---|---|
| 0 | 0x000003f7 | Bit mask of which of the following fields are valid (unverified interpretation). |
| 1-3 | 0 | |
| 4 | 0x00000080 | Shader instruction store partition values (unverified). |
| 5 | 0x00000100 | (unverified) |
| 6 | 0x00000180 | (unverified) |
| 7 | 0x00006600 | (unverified) |
| 8 | 0x00000150 | Register offsets used by the microcode (unverified). |
| 9 | 0x0000014e | (unverified) |
| 10 | 0x00000154 | (unverified) |
| 11 | 0x00000001 | (unverified) |
| 12-16 | 0 | |

Use these values unchanged.

## 9. Memory management

### 9.1 Address space

- GPU virtual addresses are 32 bits on A3xx. Every address field in registers and packets is a single dword.
- Translation is done by the SoC IOMMU in front of the GPU's AXI port, not by the GPU. The Linux driver requires an IOMMU and fails
  to probe without one. There is one address space shared by all processes (per-process page tables are not supported on A3xx;
  `MSM_PARAM_PP_PGTABLE` reads 0) and no GPU-side page-table switching packet.
- The kernel's address space starts at max(16 MB, IOMMU aperture start) and ends at the aperture end. The space below 16 MB is kept
  free. GMEM is not mapped into the GPU address space; the value 0x100000 reported as `MSM_PARAM_GMEM_BASE` is only a convention
  for user space.
- IOMMU faults are reported by the IOMMU driver, not through RBBM_INT_0. The GPU reports AHB errors and UCHE out-of-bounds accesses
  through RBBM_INT_0 (section 14).

### 9.2 Buffer alignment rules

| Object | Alignment |
|---|---|
| Ring buffer | 32 KB used by the kernel; size must be a power of two (BUFSZ is a log2). |
| Indirect buffers | dword aligned (unverified stricter requirement). |
| Shader code (SP_xS_OBJ_START_REG, CP_LOAD_STATE indirect) | 32 bytes (the register field drops the low 5 bits). |
| Constant buffers loaded indirectly | 4 bytes for the address; the destination must be a multiple of 8 vec4 (section 11.5). |
| Colour buffers (RB_MRT[n].BUF_BASE, RB_COPY_DEST_BASE) | 32 bytes: the register holds address >> 5 in bits 31:4, which equals address >> 1. |
| Depth/stencil in GMEM | 4 KB (DEPTH_BASE / STENCIL_BASE hold GMEM offset >> 12). |
| Bins in GMEM | 16 KB (RB_COPY_CONTROL.GMEM_BASE holds offset >> 14). |
| VSC size buffer | 4 KB buffer holding one 32-bit size word per pipe. |
| VSC pipe data buffers | 256 KB each in Mesa (DATA_LENGTH = size - 32). |
| Private (spill) memory | per-SP region aligned to 4 KB (section 11.4). |
| Border colour table | 64 bytes per entry (section 11.8). |

### 9.3 Surface layout

Mesa's layout for textures and render targets:

- Pitch: pitch0 = align(width_in_blocks * cpp, 32 * cpp) bytes (32-pixel alignment). For mip level L the pitch is
  align(max(pitch0 >> L, 1), 32 * cpp). The texture descriptor field PITCHALIGN is log2(32 * cpp) - 4, so the hardware can derive the
  per-level pitch from the base pitch.
- Levels are laid out one after another: level L starts after all layers of level L-1. Within a level the layers (array slices,
  cube faces, 3D slices) are `layer size` bytes apart; the layer size is size0 of that level.
- size0 (the layer size) of level 0 is the height in blocks times the pitch; for arrays and 3D textures it is aligned to 4096 bytes.
  For 1D/2D arrays every level keeps the level-0 layer size (the hardware requires equal layer sizes across levels). For 3D textures
  level 1 computes its own layer size, and later levels keep the previous level's size0 unless that is above 0xf000 bytes, in which
  case they compute their own (Mesa's approximation of the hardware's layer-size rule; the exact rule is unverified). LAYERSZ1 in the
  descriptor is size0 of the base level, LAYERSZ2 is size0 of the last level (3D only); both are stored >> 12.
- Linear layout is the default. TILE_4X4 (`a3xx_tile_mode` 1) is supported by the hardware for formats with a render-target format,
  except R8_UINT, R8_SINT and Z32_FLOAT; tiled resources align each level's height to 4 and, except for cubes, round it up to a power
  of two. Mesa only uses tiling under a debug option, and the address swizzle of TILE_4X4 is not documented (unverified). TILE_32X32
  (2) is the GMEM layout used for render targets inside GMEM (section 11.10); TILE_4X2 (3) is unused.

### 9.4 Caches

UCHE caches vertex, texture and shader-memory reads. It must be invalidated when the CPU or a resolve wrote data that a later draw
reads through UCHE: write UCHE_CACHE_INVALIDATE0_REG (0x0ea0) = start address (bits 27:0) and UCHE_CACHE_INVALIDATE1_REG (0x0ea1) =
end address | OPCODE INVALIDATE (1 << 28) | ENTIRE_CACHE (bit 31). Mesa always invalidates the whole cache (0 and 0x90000000), after
a WFI. The CACHE_FLUSH event (6) flushes the RB/UCHE write paths; CACHE_FLUSH_TS (4) also writes a timestamp to memory after the
flush. HLSQ_FLUSH (7) flushes HLSQ lazy state.

### 9.5 OCMEM (A330, A305B)

OCMEM is an on-chip SRAM with its own control block (`qcom,msm8974-ocmem` / `qcom,msm8226-ocmem`), with two register regions
(`ctrl` 0x2000 bytes at 0xfdd00000, `mem` at 0xfec00000: 0x180000 bytes on MSM8974, 0x20000 on MSM8226) and two clocks (`core`,
`iface`). Its registers:

| Offset (bytes) | Name | Fields |
|---|---|---|
| 0x0000 | HW_VERSION | major 31:28, minor 27:16, step 15:0 |
| 0x0004 | HW_PROFILE | NUM_PORTS 3:0, NUM_MACROS 13:8, LAST_REGN_HALFSIZE 16, INTERLEAVING 17 |
| 0x000c | GEN_STATUS | |
| 0x0038 | PSGSC_STATUS | |
| 0x003c + 4 * i (unverified stride) | PSGSC_CTL[i] (region i; 3 regions on MSM8974, 1 on MSM8226) | MACRO0_MODE 2:0, MACRO1_MODE 6:4, MACRO2_MODE 10:8, MACRO3_MODE 14:12 |
| 0x1000 | REGION_MODE_CTL | REGn_THIN bit n (1 = thin mode, 0 = wide mode) |
| 0x1004 | GFX_MPU_START | start offset of the graphics client's window |
| 0x1008 | GFX_MPU_END | end offset |

The PSGSC_CTL stride is uncertain: the register database gives the array a stride of 1 in a domain whose other offsets are byte
offsets, and the Linux driver accordingly writes region i at byte 0x3c + i, which is not dword aligned for i > 0. Only region 0 is
used on MSM8226; on MSM8974 the correct address of regions 1 and 2 (0x40, 0x44 if the stride is one register) is unverified.

Macro states: 0 PASSTHROUGH, 1 PERI_ON, 2 CORE_ON, 4 CLK_OFF. Each region has num_ports / 2 macros of 128 KB (the last region is
half size, with 64 KB macros, if LAST_REGN_HALFSIZE is set). At probe every macro starts in CLK_OFF. The size handed to the GPU must
be at least 64 KB and a multiple of 64 KB; the GPU always gets the range starting at OCMEM offset 0. Allocation for the GPU:

1. Set the `core` clock to its minimum rate (it runs synchronously with graphics), enable `core` and `iface`. If the secure monitor
   offers it, ask it to restore the OCMEM security configuration.
2. Read HW_PROFILE to find the port and macro counts.
3. To give the GPU `gmem` bytes starting at offset 0 (size must be a multiple of 64 KB): set every macro covering [0, size) to CORE_ON
   and its region to wide mode, write REGION_MODE_CTL (only when the secure monitor does not own OCMEM locking) and every PSGSC_CTL.
4. Grant access: if the secure monitor provides the OCMEM lock call, lock the range for the graphics client in wide mode through it;
   otherwise write GFX_MPU_START = 0 and GFX_MPU_END = size.
5. Program RB_GMEM_BASE_ADDR = (offset within OCMEM) >> 14 = 0.

To free: set the macros to CLK_OFF and wide mode, unlock through the secure monitor or write GFX_MPU_START/END = 0.

## 10. Command submission

### 10.1 Ring buffer

One ring of 32 KB (8192 dwords) at a 32-bit GPU address. The driver writes packets at the write position and then writes the new
write pointer (in dwords, modulo 8192) to CP_RB_WPTR after a write memory barrier. Free space is
(rptr + size - 1 - wptr) mod size dwords; read rptr from CP_RB_RPTR (the in-memory shadow is disabled with NO_UPDATE). Before writing
a packet of n dwords, wait (up to 1 s in the kernel) until at least n free dwords exist. The kernel writes each dword at the next
position and wraps to the start of the ring dword by dword, so its packets do straddle the end of the ring and the CP follows them
across the wrap; no padding is needed. The write pointer written to CP_RB_WPTR is the position modulo 8192.

The kernel keeps a small shared-memory block per ring ("memptrs"): offset 0 rptr shadow, offset 4 the fence (last completed
sequence number written by the GPU), then fields used by later generations.

### 10.2 Packets

See [AdrenoCommandStream.md](AdrenoCommandStream.md) for the encodings. In short: type-0 `(count - 1) << 16 | register` (register
in bits 14:0) writes `count` consecutive registers; type-2 0x80000000 is a one-dword NOP; type-3
`0xc0000000 | (count - 1) << 16 | opcode << 8` runs an opcode with `count` payload dwords. A3xx uses only these three types (no type-4/7). The opcodes valid on A3xx and their payloads are
listed in [AdrenoA3xx.Commands.md](AdrenoA3xx.Commands.md).

### 10.3 Indirect buffers

The ring calls user command buffers with CP_INDIRECT_BUFFER_PFD (0x37) or CP_INDIRECT_BUFFER (0x3f, "PFE"), payload [IB address,
size in dwords]. The kernel follows each with a type-2 NOP. An IB1 can call one more level (IB2) the same way; IB2s cannot nest
further. A type-0 packet inside an IB that targets a protected register traps. The CP reports a type-0 packet in an IB that it
refuses (CP_T0_PACKET_IN_IB), unknown opcodes and reserved bits through INT_0.

### 10.4 Submission sequence

For each job the kernel writes to the ring:

1. For each command buffer of the job: CP_INDIRECT_BUFFER_PFD [address, dwords] then a type-2 NOP. A "context restore" buffer is
   only called when the previous job on the ring came from a different context; "IB target" buffers (buffers called from another
   IB) are not called from the ring.
2. Type-0 write of CP_SCRATCH_REG2 = sequence number (for hang diagnosis).
3. CP_EVENT_WRITE [HLSQ_FLUSH (7)]: flush lazy HLSQ updates so nothing is pending for indirect state loads once the fence passes.
4. CP_WAIT_FOR_IDLE [0].
5. CP_EVENT_WRITE [CACHE_FLUSH_TS (4) | 0x80000000, fence address, sequence number]: after flushing caches the CP writes the sequence
   number to the fence address, and bit 31 raises interrupt bit 20 (CACHE_FLUSH_TS).
6. Write memory barrier, then CP_RB_WPTR = new write pointer.

The interrupt handler reads the fence from memory and retires every job whose sequence number is at or below it.

### 10.5 Contexts and preemption

There is one ring and no preemption. Each submission must start from a known state: user-space command streams emit a full state
restore at the start of each batch (section 11.2). The CP_ME_INIT microcode handles hardware context rolling between the two register
banks (unverified).

## 11. Rendering and compute state

This section describes the state a draw needs, in the order a driver emits it. Register fields are in
[AdrenoA3xx.Registers.md](AdrenoA3xx.Registers.md); the formats in [AdrenoA3xx.Formats.md](AdrenoA3xx.Formats.md).

### 11.1 Register ids

Shader registers are named by an 8-bit "regid" = register number * 4 + component (x = 0 ... w = 3), with bit 8 (0x100) marking a
half-precision register where a field allows it. regid 0xfc (r63.x) means "not used". Many SP, HLSQ and VFD fields hold regids.

### 11.2 Batch state restore

At the start of every batch (before GMEM or bypass rendering) emit this sequence; it puts the pipeline into a known state:

1. A320 only: CP_REG_RMW on RBBM_CLOCK_CTL, AND mask 0xfffcffff, OR 0 (clears bits 16 and 17 of the clock gating control while the
   batch runs).
2. CP_WAIT_FOR_IDLE, then CP_INVALIDATE_STATE [0x00007fff].
3. PC_VERTEX_REUSE_BLOCK_CNTL (0x21ea) = 0x0000000b.
4. GRAS_SC_CONTROL = RENDER_MODE RB_RENDERING_PASS (0), MSAA_SAMPLES MSAA_ONE, RASTER_MODE 0.
5. RB_MSAA_CONTROL = DISABLE | SAMPLES MSAA_ONE | SAMPLE_MASK 0xffff.
6. RB_ALPHA_REF = 0, GRAS_CL_GB_CLIP_ADJ = 0 (the guard band is not used), GRAS_TSE_DEBUG_ECO (0x0c81) = 1.
7. TPL1_TP_VS_TEX_OFFSET = 0 (sampler offset 0, descriptor offset 0, mip table 0); TPL1_TP_FS_TEX_OFFSET = SAMPLEROFFSET 16 |
   MEMOBJOFFSET 16 | BASETABLEPTR 224. VS textures use state slots 0-15 and FS textures slots 16-31; each texture has 14 mip
   addresses, so the FS mip table starts at 16 * 14 = 224.
8. VPC_VARY_CYLWRAP_ENABLE_0/1 = 0; UNKNOWN_0E43 = 1, UNKNOWN_0F03 = 1, UNKNOWN_0EE0 = 3, UNKNOWN_0C3D = 1 (required, meaning
   unknown); HLSQ_PERFCOUNTER0_SELECT = 0; HLSQ_CONST_VSPRESV_RANGE_REG = 0 and HLSQ_CONST_FSPRESV_RANGE_REG = 0.
9. Invalidate UCHE: CP_WAIT_FOR_IDLE, UCHE_CACHE_INVALIDATE0_REG = 0, UCHE_CACHE_INVALIDATE1_REG = 0x90000000.
10. GRAS_CL_CLIP_CNTL = 0; GRAS_SU_POINT_MINMAX = 0xffc00010 (min 1.0, max 4092.0 in 12.4 fixed point); GRAS_SU_POINT_SIZE = 8 (0.5);
    PC_RESTART_INDEX = 0xffffffff; RB_WINDOW_OFFSET = 0; RB_BLEND_RED/GREEN/BLUE = 0 and RB_BLEND_ALPHA = UINT 0xff | FLOAT 1.0
    (half float in bits 31:16); all 6 GRAS_CL_USER_PLANE[n] X/Y/Z/W = 0; PC_VSTREAM_CONTROL = 0.
11. CP_EVENT_WRITE [CACHE_FLUSH].
12. Patch-level-0 chips: a dummy CP_DRAW_INDX (section 16).
13. CP_NOP with 4 zero dwords, then CP_WAIT_FOR_IDLE.

Mesa also writes CP_SCRATCH_REG4 with the base of the query result buffer at this point (section 11.12).

### 11.3 Shader programs

A3xx has a vertex shader and a fragment shader stage (no geometry or tessellation). Shader code is ir3 machine code (64-bit
instructions); see [Ir3ShaderIsa.md](Ir3ShaderIsa.md). A3xx-specific points for code
generation: instruction blocks are counted in units of 4 instructions (32 bytes) and the program buffer is padded to that size plus
at least 4 instructions; booleans are 32-bit; there is no shared register file; flat varyings are read with the normal interpolation
path plus the flat-shade registers (section 11.3 table), not with a direct varying load; 1D textures are sampled as 2D with a y
coordinate of 0; a texture-info query returns the level count and the array size zero-based (add one; the array size comes back in
.w, not .z); integer texel fetches (`isaml`) need their coordinates shifted left by the LOD; multisample texel fetch is done with
`isam` and scaled coordinates; projective sampling (`sam.p`) must not be used with 3D textures (divide the coordinates in the
shader instead); and the bitfield-mask instruction (`mgen.b`) gave wrong results on the 0x03000600 part, so Mesa does not use it on
any A3xx.

**Instruction storage: BUFFER or CACHE mode.** Each stage either has its code loaded into the on-chip instruction buffer with
CP_LOAD_STATE (BUFFER mode, faster) or fetched through an instruction cache from SP_xS_OBJ_START_REG (CACHE mode). The buffer holds
256 units shared by VS and FS. Decide per program (sizes in 32-byte units):

- If vs_len + fs_len <= 128: both BUFFER; VS buffer size = vs_len, FS buffer size = fs_len.
- Else if fs_len < 112: FS BUFFER (fs_len), VS CACHE with size 256 - fs_len.
- Else if vs_len < 112: VS BUFFER (vs_len), FS CACHE with size 256 - vs_len.
- Else both CACHE with size 192 each.

The FS code offset in the shared store is 128 - fs_size in BUFFER mode or 256 - fs_size in CACHE mode (SHADEROBJOFFSET). These
thresholds come from observing the proprietary driver (unverified as exact limits).

**Program registers** (written together; `constlen` is in vec4, `instrlen` in 32-byte units):

| Register | Value |
|---|---|
| HLSQ_CONTROL_0_REG (0x2200) | FSTHREADSIZE FOUR_QUADS, FSSUPERTHREADENABLE, CONSTMODE (1 if vs constlen + fs constlen > 256, else 0), SPSHADERRESTART, SPCONSTFULLUPDATE |
| HLSQ_CONTROL_1_REG | VSTHREADSIZE TWO_QUADS, VSSUPERTHREADENABLE, FRAGCOORDXYREGID = regid of gl_FragCoord.xy, FRAGCOORDZWREGID = that + 2 (or 0xfc) |
| HLSQ_CONTROL_2_REG | PRIMALLOCTHRESHOLD 31, FACENESSREGID = regid of the front-facing input |
| HLSQ_CONTROL_3_REG | IJ regids: perspective center, linear center, perspective centroid, linear centroid (0xfc if unused) |
| HLSQ_VS_CONTROL_REG | CONSTLENGTH vs constlen, CONSTSTARTOFFSET 0, INSTRLENGTH VS buffer size |
| HLSQ_FS_CONTROL_REG | CONSTLENGTH fs constlen, CONSTSTARTOFFSET 128, INSTRLENGTH FS buffer size |
| SP_SP_CTRL_REG (0x22c0) | CONSTMODE as above, BINNING when emitting the binning-pass program, SLEEPMODE 1, L0MODE 0 |
| SP_VS_LENGTH_REG (0x22df) | VS instrlen |
| SP_VS_CTRL_REG0 | THREADMODE MULTI, INSTRBUFFERMODE, CACHEINVALID in CACHE mode, HALFREGFOOTPRINT = highest half register + 1, FULLREGFOOTPRINT = highest full register + 1, THREADSIZE TWO_QUADS, SUPERTHREADMODE, LENGTH = VS buffer size |
| SP_VS_CTRL_REG1 | CONSTLENGTH, INITIALOUTSTANDING = number of VS input components, CONSTMAXID = constlen - 1 (0 if none) |
| SP_VS_PARAM_REG | POSREGID (position output; use r0.x if the shader has none), PSIZEREGID, TOTALVSOUTVAR = number of FS varying components |
| SP_VS_OUT[0..7].REG | Two outputs per register: A/B regid and component mask, in linkage order |
| SP_VS_VPC_DST[0..3].REG | Four outputs per register: OUTLOCn = varying location + 8 (locations 0-7 are reserved for position and point size) |
| SP_VS_OBJ_OFFSET_REG | CONSTOBJECTOFFSET 0, SHADEROBJOFFSET 0 |
| SP_VS_OBJ_START_REG | GPU address of the VS code |
| SP_VS_PVT_MEM_PARAM/ADDR/SIZE | Private memory (section 11.4) |
| SP_FS_LENGTH_REG | FS instrlen |
| SP_FS_CTRL_REG0 | as VS, plus INOUTREGOVERLAP, THREADSIZE FOUR_QUADS, PIXLODENABLE if the FS uses derivatives of texture LOD |
| SP_FS_CTRL_REG1 | CONSTLENGTH, INITIALOUTSTANDING = number of system-value inputs, CONSTMAXID, HALFPRECVAROFFSET 63 |
| SP_FS_OBJ_OFFSET_REG | CONSTOBJECTOFFSET = max(128, vs constlen), SHADEROBJOFFSET = FS code offset |
| SP_FS_OBJ_START_REG, SP_FS_PVT_MEM_* | as VS |
| SP_FS_OUTPUT_REG | DEPTH_ENABLE if the FS writes depth, DEPTH_REGID, MRT = render target count - 1 |
| SP_FS_MRT[0..3].REG | REGID of colour output n (for an alpha-only render format use component w, regid + 3), HALF_PRECISION if regid bit 8, UINT/SINT for integer formats |
| SP_FS_IMAGE_OUTPUT[0..3].REG | MRTFORMAT (render format with the exceptions in the formats file) |
| VPC_ATTR | TOTALATTR = FS input component count, THRDASSIGN 1, LMSIZE 1, PSIZE if VS writes point size |
| VPC_PACK | NUMFPNONPOSVAR = NUMNONPOSVSVAR = FS input component count |
| VPC_VARYING_INTERP[0..3].MODE | 2 bits per varying component (16 per register): 0 smooth, 1 flat, 2 constant 0.0, 3 constant 1.0 |
| VPC_VARYING_PS_REPL[0..3].MODE | 2 bits per component for point sprites: 1 = S, 2 = T, 3 = 1 - T |
| SP_FS_FLAT_SHAD_MODE_REG_0/1 | 1 bit per varying component that is flat shaded |

For flat-shaded inputs set both the 2-bit FLAT mode and the flat-shade bit of every used component. For a point-sprite coordinate
input set S for the x component and T (upper-left sprite origin) or 1 - T (lower-left origin) for the y component in PS_REPL, and
constant 0.0 / 1.0 for the z / w components in INTERP. gl_PointCoord always uses 1 - T. Components are counted in packed order:
each used component of an input (in its component mask) takes the next 2-bit slot from the input's location.

**Loading code in BUFFER mode**: CP_LOAD_STATE with DST_OFF 0, STATE_SRC SS_INDIRECT (4), STATE_BLOCK SB_VERT_SHADER (4) or
SB_FRAG_SHADER (6), NUM_UNIT = instrlen, then dword 1 = code address | ST_SHADER (0). Direct loads (STATE_SRC 0, code inline) also
work. After each shader load write VFD_PERFCOUNTER0_SELECT = 0 (the proprietary driver does this; purpose unknown). In CACHE mode no
load is needed.

**Binning-pass program**: the binning pass runs only the VS. Use the same VS state but SP_FS_LENGTH_REG = 0, SP_FS_CTRL_REG0 =
THREADMODE MULTI | INSTRBUFFERMODE BUFFER, SP_FS_CTRL_REG1 = 0, SP_FS_OBJ_OFFSET_REG = CONSTOBJECTOFFSET 128, VPC_ATTR = THRDASSIGN 1
| LMSIZE 1 (| PSIZE), VPC_PACK = 0, SP_SP_CTRL_REG.BINNING = 1, and do not load an FS.

### 11.4 Private memory (register spilling)

The per-thread ("fiber") private memory size is aligned to 128 bytes on A3xx. The driver allocates one buffer shared by all programs:
per_sp = align(per_fiber * 512, 4096) and total = per_sp * number of SPs. Each SP uses the region at sp_id * TOTALPVTMEMSIZE (on
A306 only the first region is written). Program SP_xS_PVT_MEM_PARAM = MEMSIZEPERITEM(per_fiber, stored >> 7) |
HWSTACKOFFSET(per_sp, stored >> 7), SP_xS_PVT_MEM_ADDR = buffer address (or 0 if the shader needs none), SP_xS_PVT_MEM_SIZE =
TOTALPVTMEMSIZE(per_sp, stored >> 10).

### 11.5 Constants

The constant file has 512 vec4 entries shared between VS and FS; the FS window starts at vec4 128 (HLSQ_FS_CONTROL_REG.
CONSTSTARTOFFSET). Mesa limits each stage to 256 vec4. Load constants with CP_LOAD_STATE, STATE_BLOCK SB_VERT_SHADER / SB_FRAG_SHADER,
STATE_TYPE ST_CONSTANTS (1), DST_OFF = first component / 2 (units of 2 dwords, relative to the stage's window), NUM_UNIT = dwords / 2:

- Direct: payload follows.
- Indirect (STATE_SRC 4, dword 1 = buffer address | 1): the destination must be a multiple of 8 vec4 (DST_OFF % 16 == 0) and the
  count a whole vec4. Precede it with CP_WAIT_FOR_IDLE (section 16).
- Buffer address tables (UBO pointers) are written as constants, padded to a multiple of 4 dwords with 0xffffffff.

Emit CP_EVENT_WRITE HLSQ_FLUSH before the first constant load of a draw whose program or constants changed.

### 11.6 Vertex fetch

Up to 16 fetch slots and 16 decode slots. For attribute j (in input order):

- VFD_FETCH[j].INSTR_0 (0x2246 + 2j): FETCHSIZE = element size in bytes - 1, BUFSTRIDE = stride in bytes, SWITCHNEXT if another
  attribute or a system-value input follows, INDEXCODE = j, INSTANCED for per-instance data, STEPRATE = max(1, instance divisor).
- VFD_FETCH[j].INSTR_1 = buffer address + attribute offset.
- VFD_DECODE[j].INSTR (0x2266 + j): CONSTFILL, WRITEMASK of used components, FORMAT (`a3xx_vtx_fmt`), SWAP, REGID of the destination,
  SHIFTCNT = element size in bytes, LASTCOMPVALID, INT for pure integer formats, SWITCHNEXT as above.
- Slots are assigned consecutively (j counts only inputs with a nonzero component mask); system-value inputs (vertex id, instance
  id, vertex count) come after the attributes and do not take a slot, but their presence sets SWITCHNEXT on the last attribute.
- If the VS has no attributes, emit one dummy slot (the hardware needs at least one): FETCH INSTR_0 = FETCHSIZE 0 | BUFSTRIDE 0 |
  INDEXCODE 0 | STEPRATE 1 (| SWITCHNEXT if a system value follows), INSTR_1 = any valid GPU address (Mesa uses the VS code
  buffer); DECODE = CONSTFILL | WRITEMASK 1 | FORMAT VFMT_8_UNORM | SWAP XYZW | REGID r0.x | SHIFTCNT 1 | LASTCOMPVALID; count 1
  component.
- VFD_CONTROL_0 = TOTALATTRTOVS (VS input components) | PACKETSIZE 2 | STRMDECINSTRCNT = STRMFETCHINSTRCNT = number of slots.
- VFD_CONTROL_1 = MAXSTORAGE 1 | REGID4VTX = vertex-id regid | REGID4INST = instance-id regid (0xfc if unused).
- VFD_VS_THREADING_THRESHOLD = REGID_THRESHOLD 15 | REGID_VTXCNT = regid of the vertex-count system value (0xfc if unused).
- Per draw: VFD_INDEX_MIN / VFD_INDEX_MAX (the vertex index range including the index bias, saturating; 0 and 0xffffffff when
  unknown), VFD_INSTANCEID_OFFSET
  (first instance), VFD_INDEX_OFFSET (index bias for indexed draws, first vertex for non-indexed draws), PC_RESTART_INDEX (restart
  value, or 0xffffffff when restart is off).

### 11.7 Rasterizer, depth, stencil and blending

- **Viewport** (after WFI): GRAS_CL_VPORT_XOFFSET = translate.x - 0.5, XSCALE = scale.x, YOFFSET = translate.y - 0.5, YSCALE = scale.y,
  ZOFFSET = translate.z, ZSCALE = scale.z (IEEE floats). The maximum viewport is 4096 and the guard band 8192 pixels; the guard band
  adjustment is left at 0.
- **GRAS_CL_CLIP_CNTL**: ZERO_GB_SCALE_Z for [0, 1] depth clip space (otherwise [-1, 1]); CLIP_DISABLE when depth clipping is off;
  IJ_PERSP_CENTER etc. for each barycentric the FS reads (and IJ_PERSP_CENTER whenever it reads gl_FragCoord); ZCLIP_DISABLE when the
  FS writes depth; ZCOORD | WCOORD when the FS reads gl_FragCoord.z/w; NUM_USER_CLIP_PLANES = enabled planes (up to 6). Write each
  plane to GRAS_CL_USER_PLANE[n] after a WFI.
- **Depth clamp**: there is no separate near/far clip disable. When depth clipping is off set RB_DEPTH_CONTROL.Z_CLAMP_ENABLE, write
  RB_Z_CLAMP_MIN/MAX (the viewport's z range scaled to the depth buffer's integer range: * 0xffff for 16-bit, * 0xffffff for 24-bit
  and when there is no depth buffer, * 0xffffffff for 32-bit; Mesa writes them on every viewport change) and clip x/y to the
  viewport with the window scissor instead (intersect the scissor with floor(tx - |sx|) .. ceil(tx + |sx|) - 1 and likewise for y).
  Mesa also falls back to clipping in the shader (no hardware user planes) when depth clipping is off, more than 6 planes are
  enabled, or the VS writes clip distances / clip vertex.
- **GRAS_SU_MODE_CONTROL**: CULL_FRONT, CULL_BACK, FRONT_CW, LINEHALFWIDTH (line width / 2, fixed point with 2 fraction bits),
  POLY_OFFSET. GRAS_SU_POINT_MINMAX = min | max << 16 (12.4 fixed point each; max 4092 when the VS writes point size, otherwise both
  equal the fixed size), GRAS_SU_POINT_SIZE (12.4), GRAS_SU_POLY_OFFSET_SCALE (signed fixed point in bits 23:0 with 20 fraction bits,
  range -8 to 8), GRAS_SU_POLY_OFFSET_OFFSET (signed fixed point with 6 fraction bits, range -512 to 512; write units * 2).
- **PC_PRIM_VTX_CNTL**: STRIDE_IN_VPC = ceil(FS input components / 4), at least 2 when nonzero (0 in the binning pass);
  POLYMODE_FRONT/BACK_PTYPE (0 points, 1 lines, 2 triangles) and POLYMODE_ENABLE for non-fill polygon modes; PROVOKING_VTX_LAST
  unless the first vertex provokes; PRIMITIVE_RESTART for indexed draws with restart; PSIZE when the VS writes point size.
- **Scissor**: GRAS_SC_WINDOW_SCISSOR_TL/BR (inclusive). GRAS_SC_SCREEN_SCISSOR_TL/BR is the bin or framebuffer rectangle.
- **RB_RENDER_CONTROL**: BIN_WIDTH (bin width or, in bypass mode, the colour pitch in pixels; stored >> 5), ENABLE_GMEM for GMEM
  rendering, DISABLE_COLOR_PIPE (rasterizer discard or binning), FACENESS when the FS reads front-facing, COORD_MASK = gl_FragCoord
  components read, ALPHA_TEST and ALPHA_TEST_FUNC, DUAL_COLOR_IN_ENABLE for dual-source blending. The BIN_WIDTH is only known when the
  batch is flushed, so write RENDER_CONTROL with BIN_WIDTH 0 in the draw stream and patch it (OR in the value) before execution.
- **RB_DEPTH_CONTROL**: ZFUNC (API compare function maps 1:1: never, less, equal, lequal, greater, notequal, gequal, always),
  Z_TEST_ENABLE | Z_READ_ENABLE for depth testing, Z_WRITE_ENABLE, FRAG_WRITES_Z | EARLY_Z_DISABLE when the FS writes depth,
  EARLY_Z_DISABLE when the FS discards or alpha test is on, Z_CLAMP_ENABLE.
- **RB_STENCIL_CONTROL**: STENCIL_ENABLE | STENCIL_READ, FUNC, FAIL, ZPASS, ZFAIL and the _BF (back face) set with
  STENCIL_ENABLE_BF. Ops: 0 keep, 1 zero, 2 replace, 3 incr clamp, 4 decr clamp, 5 invert, 6 incr wrap, 7 decr wrap.
  RB_STENCILREFMASK / _BF = STENCILREF | STENCILMASK | STENCILWRITEMASK, with bits 31:24 set to 0xff (required, unverified meaning).
- **RB_ALPHA_REF**: UINT = ref * 255 (bits 15:8), FLOAT = ref as half float (bits 31:16).
- **Per render target n** (0-3): RB_MRT[n].CONTROL = ROP_CODE (ROP_COPY 12 unless logic op; integer formats force ROP_COPY),
  COMPONENT_ENABLE (colour write mask), BLEND | BLEND2 | READ_DEST_ENABLE when blending, READ_DEST_ENABLE also for logic ops that read
  the destination and when a partial write mask is used on a format with fewer than 8 bits per component, DITHER_MODE
  (DITHER_ALWAYS when dithering is on). Clear BLEND2 when the format has no alpha channel. For pure-integer formats keep only
  COMPONENT_ENABLE and DITHER_MODE and set ROP_COPY (no blending, no READ_DEST). For an unbound target write COMPONENT_ENABLE 0.
  With dual-source blending the program is emitted with one more colour output than bound targets.
  RB_MRT[n].BLEND_CONTROL = RGB/ALPHA source and destination factors (`adreno_rb_blend_factor`), blend opcodes (0 add, 1 src - dst,
  2 dst - src, 3 min, 4 max), CLAMP_ENABLE for non-float formats. RB_BLEND_RED/GREEN/BLUE/ALPHA = constant colour (UINT =
  clamp(c, 0, 1) * 255 in 7:0 and c as half float in 31:16).
- **Texture state changes**: emit CP_WAIT_FOR_IDLE before reloading sampler, descriptor or mip-address state while earlier draws may
  still sample the old state.

### 11.8 Textures and samplers

Textures are bound through three state memories per stage, loaded with CP_LOAD_STATE (direct mode in Mesa):

1. Samplers: STATE_BLOCK SB_VERT_TEX (0) / SB_FRAG_TEX (2), ST_SHADER, DST_OFF = 0 (VS) / 16 (FS), NUM_UNIT = sampler count, 2
   dwords each (A3XX_TEX_SAMP).
2. Texture descriptors: same block, ST_CONSTANTS, DST_OFF = 0 / 16, NUM_UNIT = texture count, 4 dwords each (A3XX_TEX_CONST). Dword 2
   field INDX = 14 * i (index of the texture's entries in the mip-address table, relative to the stage base).
3. Mip addresses: STATE_BLOCK SB_VERT_MIPADDR (1) / SB_FRAG_MIPADDR (3), ST_CONSTANTS, DST_OFF = 14 * stage base (0 / 224),
   NUM_UNIT = 14 * texture count: for each texture 14 dwords, the GPU address of each level from the base level up, the rest 0. A
   buffer texture has one entry: the buffer address plus the view offset.

**Sampler (A3XX_TEX_SAMP)**:

- Dword 0: CLAMPENABLE 0, MIPFILTER_LINEAR 1, XY_MAG 3:2 and XY_MIN 5:4 (0 nearest, 1 linear, 2 anisotropic), WRAP_S/T/R 8:6, 11:9,
  14:12 (0 repeat, 1 clamp to edge, 2 mirrored repeat, 3 clamp to border, 4 mirror clamp), ANISO 17:15 (log2 of max anisotropy:
  0 = 1x ... 4 = 16x), COMPARE_FUNC 22:20, CUBEMAPSEAMLESSFILTOFF 24, UNNORM_COORDS 31.
- Dword 1: LOD_BIAS 10:0 (signed, 6 fraction bits), MAX_LOD 21:12 and MIN_LOD 31:22 (unsigned, 6 fraction bits). When the sampler has
  no mip filter, clamp both LODs to at most 0.125 so only the base level is used.
- With anisotropy above 1, set XY_MIN/XY_MAG to anisotropic for linear filters. Mirror-clamp modes work only on power-of-two
  textures (Mesa substitutes another mode otherwise; unverified hardware behaviour for non-power-of-two).

**Texture descriptor (A3XX_TEX_CONST)**:

- Dword 0: TILE_MODE 1:0, SRGB 2, SWIZ_X/Y/Z/W 6:4, 9:7, 12:10, 15:13 (0 X, 1 Y, 2 Z, 3 W, 4 zero, 5 one; compose the format's channel
  mapping with the view swizzle), MIPLVLS 19:16 = last level - base level, MSAATEX 21:20, FMT 28:22 (`a3xx_tex_fmt`), NOCONVERT 29
  (for buffer textures and pure integer formats), TYPE 31:30 (0 1D, 1 2D, 2 cube, 3 3D; arrays use 1D/2D with a depth).
- Dword 1: HEIGHT 13:0, WIDTH 27:14 (of the base level; for buffers width = size / element size, height 1), PITCHALIGN 31:28 =
  log2(level pitch alignment in bytes) - 4 (not set for buffers).
- Dword 2: INDX 8:0, PITCH 29:12 (bytes, base level), SWAP 31:30.
- Dword 3: for arrays DEPTH 27:17 = layers - 1 and LAYERSZ1 16:0 = layer size >> 12; for 3D DEPTH = depth of the base level,
  LAYERSZ1 = size0 of the base level >> 12, LAYERSZ2 31:28 = size0 of the last level >> 12; otherwise 0.

Limits: 8192 x 8192 2D, 14 mip levels (11 for 3D), 256 array layers, buffer textures of up to 8192 elements with 16-byte offset
alignment, 16 samplers and 16 textures per stage (unverified beyond Mesa's use of 16 slots per stage).

**Border colours**: write TPL1_TP_VS_BORDER_COLOR_BASE_ADDR / TPL1_TP_FS_BORDER_COLOR_BASE_ADDR with the address of a table of
64-byte entries, one per sampler, indexed by sampler slot + stage base (FS entries start at entry 16). Entry layout (component c in
the position of the format's native channel, not the API channel):

| Bytes | Content |
|---|---|
| 0-7 | 4 x half float (non-integer formats) |
| 8-15 | unused |
| 16-23 | 4 x 16-bit integer (integer formats) |
| 24-31 | unused |
| 32-47 | 4 x 32-bit float |
| 48-63 | 4 x 32-bit integer |

Stencil texturing is not supported on A3xx.

### 11.9 Draws

Draw with CP_DRAW_INDX (0x22): payload [0 (visibility query), draw initiator, vertex/index count] for auto-index draws, plus [index
buffer address + offset, index buffer size in bytes] for indexed draws (SOURCE_SELECT DI_SRC_SEL_DMA = 0). The draw initiator:

- PRIM_TYPE 5:0: 1 point list (with per-vertex point size), 2 line list, 3 line strip, 4 triangle list, 5 triangle fan, 6 triangle
  strip, 7 line loop, 8 rect list (3 vertices define an axis-aligned rectangle, used by blits), 9 point list. Mesa uses 9 for points
  and 1 when the VS writes point size.
- SOURCE_SELECT 7:6: 0 index buffer, 1 immediate (indices inline, with CP_DRAW_INDX_2), 2 auto-index.
- VIS_CULL 10:9: 0 ignore the visibility stream, 1 use it (GMEM rendering with hardware binning).
- Index size: 16-bit = 0, 32-bit = bit 11, 8-bit = bit 13.
- PRE_DRAW_INITIATOR_ENABLE bit 14: always set.
- NUM_INSTANCES 31:24: instance count minus 1 (Mesa writes count - 1, so 0 draws one instance; at most 256 instances per draw).

For an indexed draw dword 3 is the index buffer address plus (draw start * index size) and dword 4 the index data size in bytes
(index size * count). VFD_INDEX_OFFSET carries the index bias, VFD_INSTANCEID_OFFSET the first instance.

Before each draw emit PC_VERTEX_REUSE_BLOCK_CNTL = 0xb, the VFD index registers and PC_RESTART_INDEX. Each draw is recorded twice
when hardware binning may be used: once into the binning stream (binning program, VIS_CULL ignore) and once into the rendering
stream, whose VIS_CULL is patched to USE_VISIBILITY or IGNORE_VISIBILITY when the bin mode is decided.

Compute: the HLSQ_CL_* registers exist (NDRange, global work size/offset, kernel group ratios, work-group offset) and the
RB_COMPUTE_PASS render mode is defined, but no open driver uses compute on A3xx, so the dispatch sequence is not documented
(unverified, listed in Open gaps).

### 11.10 GMEM rendering (tiling)

Rendering normally goes through GMEM: the framebuffer is split into bins that fit GMEM; for each bin the driver optionally restores
the previous contents into GMEM, replays the draws, then resolves GMEM back to memory.

**Bin layout** (all sizes in pixels):

1. Bins are 32-pixel aligned in both directions, at most 992 x 992. The render area is the framebuffer (or the union of all
   scissors, with its origin rounded down to 32).
2. bin_w = align(ceil(width / nx), 32), bin_h = align(ceil(height / ny), 32). Starting from nx = ny = 1, increase nx until
   bin_w <= 992 and ny until bin_h <= 992. Then, while the layout of step 3 does not fit GMEM, increase nx if ny > nx, else ny.
   Finally try (nx - 1, ny + 1) and then (nx + 1, ny - 1) and take the first that has fewer bins and still fits.
3. GMEM placement: colour buffers 0-3 in order, then depth (or packed depth/stencil), then separate stencil; each starts at a 16 KB
   aligned offset and takes cpp * bin_w * bin_h bytes. The total must not exceed the GMEM size.
4. Recompute nx = ceil(width / bin_w), ny = ceil(height / bin_h).

**VSC pipes**: 8 pipes, each covering a rectangle of bins (W and H are 4-bit fields, so at most 15 x 15; Mesa only uses hardware
binning when W * H <= 32). Mesa assigns bins to pipes: start with tiles-per-pipe tpp_x = tpp_y = 1; while ceil(ny / tpp_y) > 8 add 2
to tpp_y; then while ceil(nx / tpp_x) * ceil(ny / tpp_y) > 8 add 1 to tpp_x. Pipes are laid out left to right, then top to bottom:
pipe p starts at bin (x, y) and has size (min(tpp_x, nx - x), min(tpp_y, ny - y)); bin (column j, row i) belongs to pipe
(i / tpp_y) * ceil(nx / tpp_x) + j / tpp_x. A bin's index N within its pipe counts the pipe's bins in row-major order over the whole
grid. Bins may be rendered in any order (Mesa reverses every other row for texture-cache locality); N stays the same.

Program once per batch:

- VSC_BIN_SIZE (0x0c01) = WIDTH bin_w >> 5 (bits 4:0) | HEIGHT bin_h >> 5 (bits 9:5).
- VSC_SIZE_ADDRESS (0x0c02) = address of a 4 KB buffer; the hardware writes the stream size of pipe p at offset 4 * p.
- For each pipe p (0x0c06 + 3p): VSC_PIPE[p].CONFIG = X (bins, 9:0) | Y (19:10) | W (23:20) | H (27:24); DATA_ADDRESS = the pipe's
  stream buffer; DATA_LENGTH = buffer size - 32.

Hardware binning is used when the bin count is above 2, the render area starts at (0, 0) (a scissor-reduced area with a nonzero
origin gave mismatches between the binning and rendering passes) and the pipes fit the limits above; otherwise every draw is replayed
for every bin with VIS_CULL ignore.

**Binning pass** (before the first bin):

1. A320 only: the workaround sequence in section 16, then CP_WAIT_FOR_IDLE and CP_INVALIDATE_STATE [0x7fff].
2. VSC_BIN_CONTROL = 1 (BINNING_ENABLE).
3. GRAS_SC_CONTROL = RENDER_MODE RB_TILING_PASS (1), MSAA_ONE.
4. RB_FRAME_BUFFER_DIMENSION = WIDTH | HEIGHT << 14 (framebuffer size).
5. RB_RENDER_CONTROL = ALPHA_TEST_FUNC never | DISABLE_COLOR_PIPE | BIN_WIDTH.
6. RB_WINDOW_OFFSET = (x0, y0) of the render area; RB_LRZ_VSC_CONTROL = BINNING_ENABLE (bit 1); GRAS_SC_SCREEN_SCISSOR = render area.
7. RB_MODE_CONTROL = RENDER_MODE RB_TILING_PASS | MARB_CACHE_SPLIT_MODE | MRT 0.
8. RB_MRT[0..3].CONTROL = ROP_CLEAR, dither off, COMPONENT_ENABLE 0.
9. PC_VSTREAM_CONTROL = SIZE 1 | N 0.
10. Call the binning draw stream (an IB containing the binning-program state and the draws).
11. CP_WAIT_FOR_IDLE; VSC_BIN_CONTROL = 0; SP_SP_CTRL_REG = RESOLVE | CONSTMODE 1 | SLEEPMODE 1; RB_LRZ_VSC_CONTROL = 0;
    GRAS_SC_CONTROL = RENDERING_PASS; RB_MODE_CONTROL = RENDERING_PASS | MARB_CACHE_SPLIT_MODE | MRT (count - 1); RB_RENDER_CONTROL =
    ENABLE_GMEM | ALPHA_TEST_FUNC never | BIN_WIDTH.
12. CP_EVENT_WRITE CACHE_FLUSH, CP_WAIT_FOR_IDLE; on A320 a dummy CP_DRAW_INDX (prim 1, auto-index, 0 vertices); CP_NOP x4;
    CP_WAIT_FOR_IDLE; on A320 the workaround sequence again.

**Per bin** (bin at (x0, y0) of size w x h, the last row/column clipped to the framebuffer):

1. RB_MODE_CONTROL = RENDERING_PASS | MARB_CACHE_SPLIT_MODE | MRT (count - 1).
2. Restore (section below) if the previous contents are needed.
3. RB_DEPTH_INFO = DEPTH_BASE (GMEM offset >> 12) | DEPTH_FORMAT (0 16-bit, 1 24/8, 2 32-bit float), RB_DEPTH_PITCH = bin_w * cpp
   (stored >> 3); RB_STENCIL_INFO / RB_STENCIL_PITCH likewise for separate stencil.
4. With hardware binning: CP_EVENT_WRITE HLSQ_FLUSH; CP_WAIT_FOR_IDLE; PC_VSTREAM_CONTROL = SIZE (pipe W * H) | N (bin index in the
   pipe); CP_SET_BIN_DATA [pipe data address, VSC size buffer address + 4 * p]. Without: PC_VSTREAM_CONTROL = 0.
5. CP_SET_BIN [0, x1 | y1 << 16, x2 | y2 << 16] with the inclusive bin rectangle.
6. RB_MRT[n].BUF_INFO = COLOR_FORMAT | COLOR_TILE_MODE TILE_32X32 | COLOR_BUF_PITCH (bin_w * cpp, stored >> 5) | COLOR_SWAP
   (WZYX when the target is tiled, else the format's swap) | COLOR_SRGB; RB_MRT[n].BUF_BASE = GMEM offset (stored >> 5 in 31:4);
   SP_FS_IMAGE_OUTPUT[n] = MRTFORMAT.
7. RB_WINDOW_OFFSET = (x0, y0); GRAS_SC_SCREEN_SCISSOR_TL/BR = the bin rectangle.
8. Call the rendering draw stream.
9. Resolve.

**Resolve (GMEM to memory)**: set RB_DEPTH_CONTROL = ZFUNC never, stencil disabled (func never, keep), RB_STENCILREFMASK(_BF) =
0xff000000 | STENCILWRITEMASK 0xff, GRAS_SU_MODE_CONTROL = 0, GRAS_CL_CLIP_CNTL = 0, viewport (after WFI) mapping the framebuffer
(XOFFSET = width / 2 - 0.5, XSCALE = width / 2, YOFFSET = height / 2 - 0.5, YSCALE = -height / 2, Z 0 / 1), RB_MODE_CONTROL =
RB_RESOLVE_PASS (2) | MARB_CACHE_SPLIT_MODE | MRT 0, RB_RENDER_CONTROL = DISABLE_COLOR_PIPE | ENABLE_GMEM | ALPHA_TEST_FUNC never |
BIN_WIDTH, GRAS_SC_CONTROL = RB_RESOLVE_PASS | MSAA_ONE | RASTER_MODE 1, PC_PRIM_VTX_CNTL = triangles both faces, provoking last,
window scissor = framebuffer, VFD_INDEX_MIN 0 / MAX 2, and a pass-through program with a vertex buffer. Then for each buffer:

- RB_COPY_CONTROL (0x20ec) = MSAA_RESOLVE MSAA_ONE | MODE (1 RB_COPY_RESOLVE for colour, 5 RB_COPY_DEPTH_STENCIL for depth or
  stencil) | GMEM_BASE (GMEM offset >> 14, bits 31:14) | DEPTH32_RESOLVE (bit 12) for 32-bit float depth.
- RB_COPY_DEST_BASE = destination address (stored >> 5 in 31:4); RB_COPY_DEST_PITCH = pitch in bytes (stored >> 5);
  RB_COPY_DEST_INFO = TILE (destination tile mode) | FORMAT (render format) | COMPONENT_ENABLE 0xf | ENDIAN_NONE | SWAP.
- CP_DRAW_INDX with a RECTLIST, auto-index, 2 vertices, ignore visibility.

**Restore (memory to GMEM)**: draw a textured rectangle covering the bin with a blit program: write the bin's texture coordinates
(x0 / width, y0 / height, (x0 + w) / width, (y0 + h) / height as floats) into a small vertex buffer with CP_MEM_WRITE, flush/invalidate
UCHE, set RB_MRT[n].CONTROL = ROP_COPY | COMPONENT_ENABLE 0xf, blend ONE/ZERO add, RB_RENDER_CONTROL = ALPHA_TEST_FUNC always |
BIN_WIDTH (no ENABLE_GMEM bit), depth test off (ZFUNC less, RB_DEPTH_INFO = 0), GRAS_CL_CLIP_CNTL = IJ_PERSP_CENTER, a viewport for
the bin (XOFFSET = w / 2 - 0.5, XSCALE = w / 2, YOFFSET = h / 2 - 0.5, YSCALE = -h / 2), window and screen scissor = (0, 0) to
(w - 1, h - 1), stencil always pass, GRAS_SC_CONTROL = RENDERING_PASS | RASTER_MODE 1, PC_PRIM_VTX_CNTL STRIDE_IN_VPC 2, then
render into GMEM with RB_MRT[n].BUF_INFO in TILE_32X32 at the GMEM offsets, sampling the resource with nearest filtering and
clamp-to-edge. Depth and stencil are restored as colour: Z24 formats through an RGBA8 view, Z16 through RG8, S8 through R8. 32-bit
float depth is stored in GMEM in a form a colour write cannot produce, so it is restored with a shader that writes gl_FragDepth with
RB_DEPTH_CONTROL = FRAG_WRITES_Z | Z_WRITE_ENABLE | Z_TEST_ENABLE | EARLY_Z_DISABLE | ZFUNC always, RB_DEPTH_INFO = GMEM base |
DEPTHX_32 and RB_DEPTH_PITCH = 4 * bin_w.

**Bypass (direct) rendering**: for small batches render straight to memory: RB_FRAME_BUFFER_DIMENSION, RB_MRT[n].BUF_INFO with the
resource's tile mode and pitch, RB_MRT[n].BUF_BASE = address (stored >> 5 in 31:4), RB_WINDOW_OFFSET = 0, screen scissor =
framebuffer, RB_MODE_CONTROL = RENDERING_PASS | GMEM_BYPASS (bit 7) | MARB_CACHE_SPLIT_MODE | MRT, VIS_CULL ignore, and BIN_WIDTH in
RB_RENDER_CONTROL = colour pitch in pixels.

### 11.11 Clears

Mesa clears by drawing a rectangle with a solid-colour program inside the GMEM pass; RB_CLEAR_COLOR_DW0-3, RB_DEPTH_CLEAR,
RB_STENCIL_CLEAR and the FASTCLEAR / DEPTHCLEAR bits of RB_COPY_CONTROL exist (RB_COPY_CLEAR mode 2) but their use is not documented
in the sources (unverified).

### 11.12 Occlusion queries

For each sample point: CP_SET_CONSTANT [0x80000000 | 0x40000 | (RB_SAMPLE_COUNT_ADDR - 0x2000), CP_SCRATCH_REG4, offset] to set
RB_SAMPLE_COUNT_ADDR (0x2111) = query buffer base (held in CP_SCRATCH_REG4) + offset; RB_SAMPLE_COUNT_CONTROL = COPY (bit 1); a
CP_DRAW_INDX of 0 points (POINTLIST_PSIZE, auto-index, use visibility); CP_EVENT_WRITE ZPASS_DONE (0x15). The hardware writes 16
64-bit counters (128 bytes); the passed-sample count is the sum of counters 0, 4, 8 and 12 (end minus start). Then re-enable
RBBM_PERFCTR_CTL = 1 and VBIF_PERF_CNT_EN (0x3070) = CNT0 | CNT1 | PWRCNT0 | PWRCNT1 | PWRCNT2. Results are accumulated per bin.
CP_SCRATCH_REG4 is written with the buffer base (after WFI) at the start of each bin.

### 11.13 Formats

See [AdrenoA3xx.Formats.md](AdrenoA3xx.Formats.md). Render formats: no MSAA rendering is supported (MSAA_ONE only in Mesa), up to 4
render targets, dual-source blending on target 0. Texture formats include ETC1/ETC2/EAC, DXT1/3/5 (S3TC), ATC, 9-9-9-E5,
11-11-10 float and the depth formats.

## 12. Display

Not part of the GPU. The display controller on these SoCs (MDP4 on APQ8064, MDP5 on MSM8974/MSM8226/MSM8916/MSM8917) is described in
[DisplayMdpDpu.md](DisplayMdpDpu.md). Scanout buffers are shared with the GPU through the IOMMU; the GPU resolves into linear
surfaces with the 32-pixel pitch alignment of section 9.3.

## 13. Video and other engines

None in the GPU block. A3xx has no copy engine; copies are blits through the 3D pipeline or resolves.

## 14. Interrupts

One interrupt line. RBBM_INT_0_STATUS (0x0064) bits (A3XX_INT0):

| Bit | Name | Enabled by the kernel | Meaning |
|---|---|---|---|
| 0 | RBBM_GPU_IDLE | | GPU became idle |
| 1 | RBBM_AHB_ERROR | yes | Bad register access over AHB (details in RBBM_AHB_ERROR_STATUS) |
| 2 | RBBM_REG_TIMEOUT | | |
| 3 | RBBM_ME_MS_TIMEOUT | | |
| 4 | RBBM_PFP_MS_TIMEOUT | | |
| 5 | RBBM_ATB_BUS_OVERFLOW | yes | Debug trace bus overflow |
| 6 | VFD_ERROR | | |
| 7 | CP_SW_INT | | |
| 8 | CP_T0_PACKET_IN_IB | yes | Type-0 packet in an IB that is not allowed |
| 9 | CP_OPCODE_ERROR | yes | Unknown type-3 opcode |
| 10 | CP_RESERVED_BIT_ERROR | yes | Reserved packet bits set |
| 11 | CP_HW_FAULT | yes | CP fault, code in CP_HW_FAULT (0x045c) |
| 12 | CP_DMA | | |
| 13 | CP_IB2_INT | yes | IB2 interrupt |
| 14 | CP_IB1_INT | yes | IB1 interrupt |
| 15 | CP_RB_INT | yes | Ring interrupt (CP_INTERRUPT packet) |
| 16 | CP_REG_PROTECT_FAULT | yes | Write to a protected register (status in CP_PROTECT_STATUS) |
| 17 | CP_RB_DONE_TS | | |
| 18 | CP_VS_DONE_TS | | |
| 19 | CP_PS_DONE_TS | | |
| 20 | CACHE_FLUSH_TS | yes | CACHE_FLUSH_TS event with IRQ bit: the fence was written |
| 21 | CP_AHB_ERROR_HALT | yes | CP halted on an AHB error |
| 24 | MISC_HANG_DETECT | | Interface hang detected (RBBM_INTERFACE_HANG_INT_CTL) |
| 25 | UCHE_OOB_ACCESS | yes | Out-of-bounds UCHE access |

The kernel's mask is 0x0231ef22. Handler order: read RBBM_INT_0_STATUS, write the same value to RBBM_INT_CLEAR_CMD (0x0061), then
retire completed jobs by reading the fence from memory. The kernel does not act on the error bits beyond logging; hangs are caught by
the hang check (section 15.4). A better driver should treat bits 8-11, 16, 21 and 25 as fatal for the current job and trigger
recovery immediately (design choice, not from the sources).

## 15. Power, clocks, thermal, reset

### 15.1 Clock and power sequencing

- Power on: regulators, power domain, clocks (core at the chosen rate), bus clock, then section 7 steps 3-13.
- Power off: wait for idle (if the GPU does not idle, refuse to suspend), halt the VBIF (15.3), disable the bus clock, disable the
  clocks, then park the core clock rate at 27 MHz (old parts misbehave with a zero rate), then disable `vddcx` and `vdd`; the power
  domain follows through runtime PM. GMEM and all GPU state are lost, so mark the GPU as needing the full initialization of section 7
  on the next use.
- The kernel suspends the GPU after 66 ms without work (all A3xx parts).
- System suspend waits up to 1 s for submitted work to finish.

### 15.2 Frequency scaling

The busy counter RBBM_PERFCTR_RBBM_1_LO/HI (64-bit, read LO then HI) counts busy cycles at the core clock rate (all blocks count
because RBBM_GPU_BUSY_MASKED = 0xffffffff). Sample it with the time elapsed to get the load, and pick an operating point. There is
no GPU-side frequency control on A3xx; the rate is set on the SoC clock controller. Bandwidth votes on `gfx-mem` / `ocmem` scale with
the chosen rate (rate * 8 bytes per second).

There is no thermal sensor or throttling interface in the GPU; the SoC's thermal framework limits the operating point (the GPU node
can act as a cooling device).

### 15.3 VBIF halt

Before removing power, stop new bus requests: write VBIF_XIN_HALT_CTRL0 (0x3080) = mask (0x3f, or 0x7 on A306 / A306A which have
only three XIN ports), poll VBIF_XIN_HALT_CTRL1 (0x3081) until (value & mask) == mask (timeout 1 s), then write VBIF_XIN_HALT_CTRL0 = 0.
A timeout means the bus is stuck; do not power off with requests outstanding.

### 15.4 Hang detection and recovery

- Hang check: a timer runs every 250 ms (the 500 ms default period halved, because progress detection needs two samples) while jobs
  are pending. If the fence advanced since the last tick, reset the retry count. Otherwise read CP_IB1_BASE, CP_IB2_BASE,
  CP_IB1_BUFSZ and CP_IB2_BUFSZ and compare them with the previous sample: if any changed and fewer than 3 extra periods have been
  granted, count one more and wait; otherwise declare a hang. A job that keeps the CP moving therefore gets at most
  250 ms * (3 + 1) = 1 s without completing a fence.
- Diagnosis: dump CP_SCRATCH_REG0..7 (REG2 holds the sequence number of the last job started; Mesa writes a per-draw counter to REG7
  and an IB marker to REG6) and the register ranges of section 5.5. RBBM_INTERFACE_HANG_INT_CTL makes RBBM record hang details.
- Recovery: write RBBM_SW_RESET_CMD = 1, read it back (posting), write 0; then power-cycle the GPU (15.1) and redo the full
  initialization of section 7 (VBIF, RBBM, ring, protection, microcode, ME_INIT). Mark the hung job failed and resubmit the jobs after
  it. When re-initializing, reset the ring read/write positions to 0 and, if the fence slot in memory holds a sequence number later
  than the last one submitted (garbage written by a hung GPU), overwrite it with the last submitted number so that no unfinished job
  is retired by mistake.

## 16. Quirks and workarounds

| Condition | Workaround |
|---|---|
| Patch level 0 (A306 0x03000600, A320.0, A330.0) | Before every draw emit a dummy CP_DRAW_INDX [0, PRIM_TYPE 1 | auto-index | VIS_CULL use | bit 14, 0 vertices] followed by a type-0 write of 0 to HLSQ_CONST_VSPRESV_RANGE_REG (0x2206). Also emit the dummy draw (with VIS_CULL ignore) at the end of the state restore (section 11.2). |
| A320 | During each batch clear RBBM_CLOCK_CTL bits 17:16 with CP_REG_RMW (AND 0xfffcffff) at the start of the restore. |
| A320 with hardware binning | Before and after the binning pass run a dummy resolve-pass draw: RB_MODE_CONTROL = RB_RESOLVE_PASS | MARB_CACHE_SPLIT_MODE, RB_RENDER_CONTROL = BIN_WIDTH 32 | DISABLE_COLOR_PIPE | ALPHA_TEST_FUNC never, RB_COPY_CONTROL = MODE 0 / GMEM_BASE 0 with a scratch destination (pitch 128, RGBA8 linear), GRAS_SC_CONTROL = RESOLVE_PASS | RASTER_MODE 1, a solid program, HLSQ_CONTROL_0..3 = FSTHREADSIZE FOUR_QUADS | FSSUPERTHREADENABLE | RESERVED2 | SPCONSTFULLUPDATE, VSTHREADSIZE TWO_QUADS | VSSUPERTHREADENABLE, PRIMALLOCTHRESHOLD 31, 0; HLSQ_CONST_FSPRESV_RANGE_REG = 0x00200020, RB_MSAA_CONTROL disabled, depth/stencil func never, window scissor (0,1)-(0,1), screen scissor (0,0)-(31,0), WFI, identity viewport, GRAS_CL_CLIP_CNTL = CLIP_DISABLE | ZFAR_CLIP_DISABLE | VP_CLIP_CODE_IGNORE | VP_XFORM_DISABLE | PERSP_DIVISION_DISABLE, GB_CLIP_ADJ 0, then CP_DRAW_INDX_2 RECTLIST immediate 32-bit with indices 2 and 1; afterwards HLSQ_CONTROL_0_REG = FSTHREADSIZE TWO_QUADS, VFD_PERFCOUNTER0_SELECT = 0, WFI, VSC_BIN_SIZE, GRAS_SC_CONTROL = RENDERING_PASS, GRAS_CL_CLIP_CNTL = 0. |
| 0x03000600 (FD307) | An indirect CP_LOAD_STATE of constants following other constant loads can hang the GPU; precede every indirect constant load with CP_WAIT_FOR_IDLE (an HLSQ_FLUSH instead fixed some cases and caused others). |
| 0x03000600 (FD307), applied to all A3xx | The bitfield-mask instruction (`mgen.b`) gave wrong results on FD307; Mesa's compiler avoids it on every A3xx (whether other A3xx parts are affected is unverified). |
| All | No projective sampling of 3D textures (lower `sam.p` for 3D in the compiler). |
| A306 / A306A | Only 3 VBIF XIN ports: halt mask 0x7. |
| A306 | Only the first SP's private-memory region is written. |
| A330, A305B | GMEM comes from OCMEM; program RB_GMEM_BASE_ADDR; CP_QUEUE_THRESHOLDS = 0x003e2008. |
| A330 v1 | VBIF_CLKON = 1 (VBIF clock gating off) so AXI can run faster than the core. |
| All | No position output: point the position regid at r0.x anyway, the hardware misbehaves without one. |
| All | Constant indirect loads need DST_OFF aligned to 16 units (8 vec4). |
| All | Alpha-only render formats are stored as red: route the shader's w component to the render target. |
| All | sRGB and some float render formats need RB_R16G16B16A16_FLOAT as the FS output format (formats file). |
| All | Integer render targets must use ROP_COPY and no blending; blending of non-float formats needs CLAMP_ENABLE. |
| All | Mirror-clamp wrap modes only for power-of-two textures. |
| All | 32-bit float depth needs DEPTH32_RESOLVE on resolve and a depth-writing shader on restore. |
| All | 3D texture layer size rule differs from a simple per-level computation (section 9.3). |

## 17. Kernel-to-user interface

The Linux interface is the MSM DRM driver (`msm_drm.h`), shared with later Adreno generations. Used on A3xx:

| Ioctl | Number | Notes |
|---|---|---|
| DRM_MSM_GET_PARAM | 0x00 | Parameters below, pipe MSM_PIPE_3D0 (0x10). |
| DRM_MSM_SET_PARAM | 0x01 | MSM_PARAM_SYSPROF (1 keeps perf counters, 2 also blocks suspend), MSM_PARAM_COMM, MSM_PARAM_CMDLINE. |
| DRM_MSM_GEM_NEW | 0x02 | Flags MSM_BO_SCANOUT, MSM_BO_GPU_READONLY, cache mode MSM_BO_CACHED / MSM_BO_WC / MSM_BO_UNCACHED. |
| DRM_MSM_GEM_INFO | 0x03 | GPU address (iova), mmap offset, name, flags. |
| DRM_MSM_GEM_CPU_PREP / FINI | 0x04 / 0x05 | CPU access fencing. |
| DRM_MSM_GEM_SUBMIT | 0x06 | Command buffers of type MSM_SUBMIT_CMD_BUF (1), MSM_SUBMIT_CMD_IB_TARGET_BUF (2), MSM_SUBMIT_CMD_CTX_RESTORE_BUF (3); BO flags READ/WRITE/DUMP/NO_IMPLICIT; submit flags for fence fds and syncobjs. |
| DRM_MSM_WAIT_FENCE | 0x07 | |
| DRM_MSM_GEM_MADVISE | 0x08 | |
| DRM_MSM_SUBMITQUEUE_NEW / CLOSE / QUERY | 0x0a-0x0c | One ring; priorities map to scheduler priorities. |

GET_PARAM values on A3xx: MSM_PARAM_GPU_ID (1) = revn (305, 307, 308, 320, 330; 0 for A305B), GMEM_SIZE (2), CHIP_ID (3) (for a
part without a revn, i.e. A305B, the speed bin is placed in bits 63:32), MAX_FREQ (4) = highest operating point in Hz, TIMESTAMP
(5) is not supported (EINVAL: A3xx has no always-on counter readout in the driver), GMEM_BASE (6) = 0x100000, PRIORITIES (7) =
1 ring * number of scheduler priorities, PP_PGTABLE (8) = 0, FAULTS (9), SUSPENDS (10). VA_START / VA_SIZE (0x0e / 0x0f) fail with
EINVAL on A3xx because they require per-process page tables. Relocation-free submission (user space knows GPU addresses) is the
norm.

For our own design: the GPU needs only a ring, a fence slot, IB calls and a shared address space; a per-process address space would
need IOMMU context switching outside the GPU (the GPU cannot switch page tables itself).

## 18. Implementation checklist

1. Probe: parse the chip ID from the device tree, pick the chip row (section 1), map MMIO, request the IRQ, attach to the IOMMU,
   get clocks / power domain / interconnects, allocate OCMEM GMEM on A330 / A305B. Test: read RBBM_STATUS with clocks on.
2. Firmware: load the two microcode files, keep them for resume. Test: file sizes, version dwords printed.
3. Bring-up (section 7) with a 32 KB ring and CP_ME_INIT. Test: CP_RB_RPTR reaches CP_RB_WPTR and RBBM_STATUS.GPU_BUSY clears.
4. Fences: submit a ring-only job of CP_SCRATCH_REG2 write + HLSQ_FLUSH + WFI + CACHE_FLUSH_TS with IRQ. Test: interrupt bit 20
   arrives and the fence slot holds the sequence number.
5. Indirect buffers: submit an IB containing CP_MEM_WRITE to a buffer. Test: memory contents; then an IB2 call.
6. Error paths: submit an unknown opcode, a protected register write. Test: INT_0 bits 9 / 16, then recovery (section 15.4) and a
   successful submission afterwards.
7. Bypass rendering: state restore (11.2), solid-colour program in BUFFER mode, one triangle into a linear RGBA8 target with
   GMEM_BYPASS. Test: pixel readback.
8. GMEM rendering without binning: bins, resolve. Test: framebuffers larger than one bin, all formats in the formats file, depth
   and stencil, MRT.
9. Restore path: load-op load. Test: partial updates over existing contents, including Z24S8 and Z32F.
10. Textures: samplers, descriptors, mip addresses, border colours, arrays, 3D, cube. Test: per-level sampling, border colour per
    format class.
11. Hardware binning with VSC pipes. Test: identical output with and without binning; bins in all 8 pipes.
12. Queries, user clip planes, point sprites, flat shading, dual-source blending, primitive restart, instancing.
13. Power: runtime suspend after 66 ms idle with VBIF halt, resume with full re-init; frequency scaling from the busy counter.
14. Run the dEQP GLES2/GLES3 suites against the result.

## 19. Open gaps

- RBBM_HW_VERSION / HW_RELEASE / HW_CONFIGURATION encodings (unverified); chip identification here relies on the device tree.
- Meaning of the CP_ME_INIT payload, the firmware header dword and the microcode RAM sizes (unverified).
- Field meanings of RBBM_AHB_CTL1, RBBM_RBBM_CTL, RBBM_GPR0_CTL, RBBM_INTERFACE_HANG_INT_CTL, CP_PROTECT_CTRL, the VBIF limit and
  arbitration registers, and the bits of CP_QUEUE_THRESHOLDS = 0x003e2008 outside the known fields (unverified).
- The CP_PROTECT encoding is taken from the shared bitset and the A4xx/A5xx kernel helper; the A3xx values agree with it, but no A3xx
  source states it directly.
- The OCMEM PSGSC_CTL register stride for regions 1 and 2 (MSM8974) is unverified (section 9.5).
- The second register context range (0x2400-0x27ff) and how the microcode rolls contexts (unverified).
- UNKNOWN_0C3D, UNKNOWN_0E43, UNKNOWN_0EE0, UNKNOWN_0F03, GRAS_TSE_DEBUG_ECO, VFD_PERFCOUNTER0_SELECT writes: required values known,
  meaning unknown.
- TILE_4X4 and TILE_32X32 address swizzles are not documented; GMEM contents cannot be interpreted by the CPU.
- The exact hardware rule for 3D texture layer sizes across levels (unverified; Mesa's approximation documented).
- NUM_INSTANCES = count - 1 and packets straddling the ring wrap both come from what the reference drivers do; neither is stated as a
  hardware rule.
- The VSC visibility stream format and the exact per-pipe limits (Mesa's conservative limits documented).
- BUFFER/CACHE instruction-mode thresholds come from observation of the proprietary driver (unverified as hardware limits).
- Compute dispatch (HLSQ_CL_* registers, RB_COMPUTE_PASS, CP_RUN_OPENCL / CP_EXEC_CS) is not described by any open driver.
- MSAA rendering and resolves (MSAA_RESOLVE, RB_MSAA_CONTROL samples above one, MSAATEX) are not implemented by Mesa and not
  described.
- Fast clears (RB_COPY_CLEAR, FASTCLEAR / DEPTHCLEAR, RB_CLEAR_COLOR_DW*) are not described.
- Stencil texturing is not supported; the 0xff in the top byte of RB_STENCILREFMASK is required but unexplained.
- The full semantics of the type-3 opcodes listed in the commands file that no open A3xx driver uses (unverified that the A3xx
  microcode implements them).
- A305 is listed in the kernel's catalog without a device-tree user in the reviewed trees; its SoC is not confirmed (unverified).
- MSM8974 GPU nodes have the IOMMU commented out in the reviewed device tree, and the Linux driver requires an IOMMU; whether A330 runs
  upstream on that SoC is not confirmed.
- Nothing in this document has been checked on real hardware.
