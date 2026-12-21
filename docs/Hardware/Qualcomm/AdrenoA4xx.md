# Qualcomm Adreno A4xx (A405, A420, A430)

The fourth Adreno generation. It keeps the A3xx command processor model (a PM4 ring of type-0, type-2 and type-3 packets, two
microcode engines called PFP and ME, loaded by the kernel at every power-up) and the ir3 shader ISA. On top of that it adds
tessellation and geometry stages, compute with storage buffers and images, and a reorganised register map. This document describes
the hardware well enough to write a kernel driver and a Gallium-class user-mode driver without the Linux or Mesa sources.

Companion files:

- [AdrenoA4xx.Registers.md](AdrenoA4xx.Registers.md): every register with its offset and bit fields, the descriptor layouts
  (sampler, texture, SSBO), every enumeration and the performance-counter selects.
- [AdrenoA4xx.Formats.md](AdrenoA4xx.Formats.md): the format table (vertex fetch, texture, render target and swap codes per API
  format).

Related documents: [AdrenoCommandStream.md](AdrenoCommandStream.md) (PM4 packet encoding, shared by all generations),
[Ir3ShaderIsa.md](Ir3ShaderIsa.md) (the shader instruction set), [AdrenoA3xx.md](AdrenoA3xx.md) (the previous generation, which
shares the CP and much of the pipeline), [AdrenoA5xx.md](AdrenoA5xx.md) (the next generation), [AdrenoA2xx.md](AdrenoA2xx.md),
[DisplayMdpDpu.md](DisplayMdpDpu.md) (scan-out, which is a separate block) and [AdrenoGmu.md](AdrenoGmu.md) (A4xx has no GMU; that
document applies from A6xx on).

## 1. Scope and identification

| Chip | Chip ID | `revn` (GPU ID) | GMEM | SoCs | Notes |
|---|---|---|---|---|---|
| A405 | 0x04000500 | 405 | 256 KiB internal | MSM8939; MSM8929 (unverified) | No CCU blocks, different VBIF revision (0x20050000) |
| A420 | 0x04020000 | 420 | 1.5 MiB in OCMEM | APQ8084 | Several A420-only workarounds (section 16) |
| A430 | 0x04030002 | 430 | 1.5 MiB (location unverified) | MSM8992/MSM8994 (unverified, no upstream device tree) | Has an SP/TP power-collapse switch |

The chip ID is a packed 32-bit value: core (bits 31:24), major (23:16), minor (15:8), patch (7:0). The three digits of the part
number are core, major and minor: A405 is core 4, major 0, minor 5 (0x04000500); A420 is core 4, major 2, minor 0 (0x04020000); A430
is core 4, major 3, minor 0, patch 2 (0x04030002). The low byte is the patch level; the driver uses it to tell A430 patch levels
0 and 1 (which need clock gating off) from later ones. The Linux catalog matches chip IDs exactly and lists only 0x04030002 for
A430, so that branch never runs upstream; whether A430 steppings with patch level 0 or 1 shipped is unverified. A new driver should
still accept them and apply the workaround.

How the kernel gets the chip ID: the GPU has no ID register that the driver trusts. `RBBM_HW_VERSION` (offset 0x0) exists, but
neither Linux nor Mesa reads it for identification. The ID comes from the device tree:

1. A compatible string `qcom,adreno-XYZ.W` (for example `qcom,adreno-405.0`) gives core X, major Y, minor Z, patch W, packed as
   above: 405.0 gives 0x04000500.
2. Otherwise a compatible string `qcom,adreno-` followed by eight hex digits is the chip ID itself.
3. Otherwise the legacy property `qcom,chipid` holds it.

The match against the catalog compares the whole chip ID. All three parts share the microcode files, the 66 ms auto-suspend delay and
the absence of speed bins and of a secure (zap) shader.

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
| SP cores | 16 is the upper bound Mesa uses for private-memory sizing; the real count per part is unverified |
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

An optional clock named `bus` (the EBI1 clock) is enabled after the others if present. A420 and A430 clock lists are not in the
tree (no device tree for APQ8084 or MSM8992/8994 graphics); assume a similar set (unverified).

Power domain: OXILI_GDSC on MSM8939. Optional regulators `vdd` (GPU rail) and `vddcx` are enabled before the clocks if present.

Operating points (MSM8939): 550, 465, 400, 220 and 19.2 MHz. The kernel runs at the highest one (the "fast rate") whenever the GPU
is powered unless frequency scaling lowers it, and parks the core clock at 27 MHz when powered down.

Interconnect: paths named `gfx-mem` (required by the binding when interconnects are used) and `ocmem` (optional). The kernel asks
for a bandwidth of fast rate x 8 bytes per second on both. The MSM8939 node uses no interconnect paths.

IOMMU: the GPU's memory accesses go through the SoC IOMMU. On MSM8939 that is `gpu_iommu` at 0x01f08000 (`qcom,msm8916-iommu`,
`qcom,msm-iommu-v1`) with context bank 1 (user, IRQ SPI 241) and context bank 2 (privileged, IRQ SPI 242); the GPU node lists both.

OCMEM (A420 on APQ8084 and, through the shared binding, other SoCs that have it): the GPU node's `sram` property points at a region
of the OCMEM block. The OCMEM example in the binding is MSM8974's: control registers at 0xfdd00000, memory at 0xfec00000 (1.5 MiB),
with the GPU's region at offset 0, 1 MiB. The upstream OCMEM driver matches only MSM8226 and MSM8974, not APQ8084, so how A420
reaches its OCMEM upstream is unverified.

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
| 0x0098 | RBBM_POWER_CNTL_IP | A430 SP/TP power collapse (bit 0 SW_COLLAPSE). |
| 0x0099, 0x009a | RBBM_SP_REGFILE_SLEEP_CNTL_0/1 | SP register-file sleep. |
| 0x009c, 0x009d | RBBM_PERFCTR_CP_0_LO/HI | Always-counting GPU clock counter, used as the timestamp. |
| 0x00ae, 0x00af | RBBM_PERFCTR_RBBM_1_LO/HI | GPU busy counter. |
| 0x0170 | RBBM_PERFCTR_CTL | Performance counters on. |
| 0x017a | RBBM_GPU_BUSY_MASKED | Which blocks count as busy. |
| 0x017d | RBBM_INT_0_STATUS | Pending interrupts. |
| 0x0191 | RBBM_STATUS | Bit 31 GPU_BUSY, plus per-block busy bits. |
| 0x01b0 | RBBM_POWER_STATUS | Bit 20 SP_TP_PWR_ON (A430). |
| 0x0200 | CP_RB_BASE | Ring GPU address. |
| 0x0201 | CP_RB_CNTL | Ring size, block size, read-pointer write-back control. |
| 0x0203 | CP_RB_RPTR_ADDR | Address the CP would write the read pointer to (unused: write-back is turned off). |
| 0x0204 | CP_RB_RPTR | Read pointer, in dwords. |
| 0x0205 | CP_RB_WPTR | Write pointer, in dwords. Writing it starts execution. |
| 0x020c, 0x020d | CP_ME_NRT_ADDR, CP_ME_NRT_DATA | Address and data for CP stores from the command stream (Mesa's time queries). |
| 0x0223, 0x0224 | CP_PFP_UCODE_ADDR, CP_PFP_UCODE_DATA | PFP microcode upload. |
| 0x0225, 0x0226, 0x0227 | CP_ME_RAM_WADDR, CP_ME_RAM_RADDR, CP_ME_RAM_DATA | ME microcode upload. |
| 0x022d | CP_ME_CNTL | Bit 28 HALT, bit 29 BUSY. |
| 0x022e | CP_DEBUG | Debug and feature bits. |
| 0x0240-0x024f | CP_PROTECT[0..15] | Register protection ranges. |
| 0x0250 | CP_PROTECT_CTRL | Protection enable. |
| 0x04d8 | CP_HW_FAULT | Fault detail for the CP_HW_FAULT interrupt. |
| 0x04da | CP_PROTECT_STATUS | Fault detail for a protection fault. |
| 0x0500 | CP_PERFCTR_CP_SEL_0 | Countable for `RBBM_PERFCTR_CP_0`. |
| 0x0578-0x058e | CP_SCRATCH[0..22] | Scratch registers. The kernel writes the fence sequence number to scratch 2 (0x057a); Mesa uses scratch 4 for query bases and scratch 6 and 7 as debug markers. |
| 0x0cc0 | RB_GMEM_BASE_ADDR | GMEM base address >> 14. |
| 0x0e83, 0x0e84 | UCHE_TRAP_BASE_LO/HI | Address that traps out-of-bounds UCHE accesses. |
| 0x0e8c | UCHE_CACHE_WAYS_VFD | A430 cache way split. |
| 0x3000 and up | VBIF_* | Bus interface tuning. |

The companion file is generated from the register database; where this table and the companion differ, the companion is right.

Register groups by offset:

- 0x0000-0x01ff: RBBM. 0x0200-0x05ff: CP. 0x0c00-0x0c5f: VSC. 0x0cc0-0x0cff: RB global. 0x0d00-0x0d1f: PC global.
  0x0e00-0x0e8f: UCHE and VFD/VPC/TPL1/SP/GRAS/HLSQ perf-counter selects. 0x3000-0x31ff: VBIF.
- 0x2000-0x23ff: context registers, grouped by block (GRAS from 0x2000, RB from 0x20a0, VPC from 0x2140, PC from 0x21c0, VFD from
  0x2200, SP from 0x22c0, TPL1 from 0x2380, HLSQ from 0x23c0); see the companion for exact boundaries.
- The kernel's crash-dump lists (section 15) also read the GRAS, PC and VFD context ranges again at +0x400 (0x2400-0x26a9). The
  register database has nothing there; this may be a second context bank, but its purpose is unverified and neither driver writes
  it.

Register protection format (`CP_PROTECT[n]`): bits 16:0 hold the base dword offset, bits 28:24 hold log2 of the range length in
registers (unverified: inferred from the values the kernel writes, which line up with power-of-two blocks), bit 29 traps writes, bit 30
traps reads. The kernel programs:

| Slot | Value | Range it covers | Block |
|---|---|---|---|
| 0 | 0x62000010 | 0x0010-0x0013 | RBBM |
| 1 | 0x63000020 | 0x0020-0x0027 | RBBM |
| 2 | 0x64000040 | 0x0040-0x004f | RBBM |
| 3 | 0x65000080 | 0x0080-0x009f | RBBM |
| 4 | 0x66000100 | 0x0100-0x013f | RBBM |
| 5 | 0x64000200 | 0x0200-0x020f | CP ring registers |
| 6 | 0x67000800 | 0x0800-0x087f | CP |
| 7 | 0x64001600 | 0x1600-0x160f | CP |
| 8 | 0x60003300 | 0x3300 | RB |
| 9 | 0x60003800 | 0x3800 | HLSQ |
| 10 | 0x61003980 | 0x3980-0x3981 | VPC |
| 11 | 0x6e010000 | 0x10000-0x13fff | SMMU |

(The "range it covers" column assumes the log2 interpretation; the block names are the kernel's.) `CP_PROTECT_CTRL` = 7 turns
protection on. A packet that writes a protected register raises CP_REG_PROTECT_FAULT and halts the CP.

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

   | Register | A405 | A420 | A430 |
   |---|---|---|---|
   | VBIF_ABIT_SORT | - | 0x0001001F | - |
   | VBIF_ABIT_SORT_CONF | - | 0x000000A4 | - |
   | VBIF_GATE_OFF_WRREQ_EN | - | 1 | 1 |
   | VBIF_IN_RD_LIM_CONF0 | - | 0x18181818 | 0x18181818 |
   | VBIF_IN_RD_LIM_CONF1 | - | 0x18 | 0x18 |
   | VBIF_IN_WR_LIM_CONF0 | - | 0x18181818 | 0x18181818 |
   | VBIF_IN_WR_LIM_CONF1 | - | 0x18 | 0x18 |
   | VBIF_ROUND_ROBIN_QOS_ARB | 3 | 3 | 3 |

   Linux refuses (BUG) any other A4xx; a new driver should fail the probe instead.
2. `RBBM_GPU_BUSY_MASKED` = 0xffffffff: every block contributes to the busy counter.
3. `RBBM_SP_HYST_CNT` = 0x10 and `RBBM_WAIT_IDLE_CLOCKS_CTL` = 0x10 (idle-detection hysteresis). A430 also
   `RBBM_WAIT_IDLE_CLOCKS_CTL2` = 0x30.
4. `RBBM_AHB_CTL0` = 1 and `RBBM_AHB_CTL1` = 0xa6ffffff: report AHB (register bus) errors.
5. `RBBM_RBBM_CTL` = 0x30: enable the power counters.
6. `RBBM_INTERFACE_HANG_INT_CTL` = (1 << 30) | 0xFFFF: hang detection, which records extra state in RBBM registers on a hang.
7. `RB_GMEM_BASE_ADDR` = GMEM base >> 14. The base is the address the OCMEM driver hands out; that driver gives out offset 0 and turns
   it into an address relative to the OCMEM region, which is 0 for the GPU's region, so in practice the value is 0 on every part.
8. `RBBM_PERFCTR_CTL` = 1 (performance counters on) and `CP_PERFCTR_CP_SEL_0` = 0 (CP_ALWAYS_COUNT), which makes
   `RBBM_PERFCTR_CP_0` a free-running GPU clock counter.
9. A430: `UCHE_CACHE_WAYS_VFD` = 7.
10. `UCHE_TRAP_BASE_LO` = 0xffff0000 and `UCHE_TRAP_BASE_HI` = 0xffff0000. The kernel describes this as turning off L2 bypass so
    that the UCHE does not report out-of-bounds errors; how the trap address is used is unverified.
11. `CP_DEBUG` = bit 25 (MIU_128BIT_WRITE_ENABLE), plus bit 29 on A420 (bit 29 has no name in the database; unverified meaning).
12. All chips except A420: `RBBM_SP_REGFILE_SLEEP_CNTL_0` = `RBBM_SP_REGFILE_SLEEP_CNTL_1` = 0x441 (SP register-file sleep).
13. Clock gating (section 15).
14. A420: in `RBBM_CLOCK_DELAY_HLSQ`, set field EARLY_CYC (bits 22:20) to 2, keeping the other bits.
15. `CP_PROTECT_CTRL` = 7 and `CP_PROTECT[0..11]` as in section 5.
16. `RBBM_INT_0_MASK` = 0x0231EF22 (section 14).
17. Reset the software ring state: read pointer 0, write position at the start; if the fence value in memory is later than the last
    fence issued, discard it.
18. `CP_RB_CNTL` = 0x0800020C: BUFSZ 12 (ring of 2^12 x 8 bytes = 32 KiB), BLKSZ 2 (2^2 x 8 = 32-byte blocks), NO_UPDATE (bit 27, no
    read-pointer write-back).
19. `CP_RB_BASE` = low 32 bits of the ring's GPU address. A4xx addresses are 32-bit throughout.
20. ME microcode: `CP_ME_RAM_WADDR` = 0, then every dword of the PM4 file except the first to `CP_ME_RAM_DATA`.
21. PFP microcode: `CP_PFP_UCODE_ADDR` = 0, then every dword of the PFP file except the first to `CP_PFP_UCODE_DATA`.
22. `CP_ME_CNTL` = 0: clear HALT. The CP starts reading the ring.
23. ME_INIT: write to the ring a type-3 `CP_ME_INIT` (opcode 0x48) packet with 17 payload dwords:

    `0x000003f7, 0, 0, 0, 0x00000080, 0x00000100, 0x00000180, 0x00006600, 0x00000150, 0x0000014e, 0x00000154, 1, 0, 0, 0, 0, 0`

    then move `CP_RB_WPTR` past it and wait for idle. Failure here fails the whole initialization. The meaning of the payload is
    not documented in the sources (unverified; it matches the A3xx sequence in shape).

Probe-time work (once):

- Parse the chip ID, look it up, load the two firmware files (section 8).
- If the node has an `sram` property, allocate the full GMEM size from OCMEM for graphics (section 9).
- Get the interconnect paths and set their bandwidth.
- Create the GPU address space (section 9) and one ring of 32 KiB with its shared memory block.
- Set the auto-suspend delay to 66 ms.

## 8. Firmware

Two files, the same for all three parts:

| File | Engine | Upload registers |
|---|---|---|
| `a420_pm4.fw` | ME (micro engine) | CP_ME_RAM_WADDR / CP_ME_RAM_DATA |
| `a420_pfp.fw` | PFP (prefetch parser) | CP_PFP_UCODE_ADDR / CP_PFP_UCODE_DATA |

- Look for each file first as `qcom/<name>`, then as `<name>`. The linux-firmware package installs them under `qcom/`.
- Format: little-endian 32-bit words. Word 0 is a version number and is not uploaded; words 1 to n-1 are the microcode.
- There is no signature check, no secure world involvement and no zap shader. The microcode is uploaded by the CPU after every
  power-up, before `CP_ME_CNTL.HALT` is cleared.
- The microcode cannot be generated; it has to come with the OS image (the Linux firmware package ships it under `qcom/`).

## 9. Memory management

GPU addresses are 32 bits wide on A4xx: every packet that carries an address carries one dword, and `CP_RB_BASE`, `CP_RB_RPTR_ADDR`
and the descriptor base fields are 32-bit. Buffers must therefore be mapped below 4 GiB in the GPU address space.

The GPU has no page tables of its own. Its accesses go through the SoC IOMMU (on MSM8939 a `qcom,msm-iommu-v1` instance), which the
kernel programs like any other IOMMU client:

- One address space for everything. Linux creates a single GPU VM over the IOMMU domain, starting at 16 MiB or the domain's aperture
  start, whichever is higher, and ending at the aperture end. The low 16 MiB are kept free. There is no per-process page table on
  A4xx (the CP cannot switch page tables), so `MSM_PARAM_VA_START` and `MSM_PARAM_VA_SIZE` fail with EINVAL.
- The context banks: the device tree gives the GPU two context banks of the IOMMU (user and privileged). Linux uses the IOMMU through
  the standard IOMMU API; which bank serves which accesses is decided by the IOMMU driver (unverified).
- A fault in the IOMMU is reported by the IOMMU's own interrupt, not by the GPU. The GPU-side signal for bad accesses is
  UCHE_OOB_ACCESS (section 14) and the UCHE trap base.
- Memory attributes: the CPU mapping of each buffer is chosen at allocation (write-combined or cached; the kernel's own buffers,
  such as microcode copies, are write-combined). Whether the GPU snoops CPU caches on these SoCs is not stated in the sources
  (unverified); a driver that offers cached CPU mappings must clean and invalidate them around GPU use unless coherency is proven.

GMEM:

- A405 has 256 KiB of internal GMEM. A420 and A430 have 1.5 MiB; on A420 it is a region of the SoC's OCMEM, allocated at probe time.
- OCMEM allocation (when the node has `sram`): the whole GMEM size is taken for graphics in one piece, which must be a multiple of
  64 KiB. The OCMEM driver switches the covered macros to the "core on" power state and wide mode, then either asks the secure
  monitor to lock the range for graphics or, if that call is not available, writes the start and end offset to the OCMEM graphics
  MPU registers (`OCMEM_REG_GFX_MPU_START` at 0x1004, `OCMEM_REG_GFX_MPU_END` at 0x1008 in the OCMEM control block). The address
  returned is relative to the OCMEM region (0 for the first allocation), and that relative value is what goes into
  `RB_GMEM_BASE_ADDR`.
- OCMEM controller procedure in register terms (Linux's driver, byte offsets in the OCMEM control block):
  - Probe: set the OCMEM core clock to 1000 Hz (Linux notes the core clock runs synchronously with graphics, so the request only
    makes the clock driver pick its lowest setting; unverified), enable the core and interface clocks, ask the secure monitor to
    restore the OCMEM security configuration if that call exists. Read `HW_VERSION` (0x0: major 31:28, minor 27:16, step 15:0) and
    `HW_PROFILE` (0x4: ports 3:0, macros 13:8, LAST_REGN_HALFSIZE bit 16, INTERLEAVING bit 17). Each region has ports / 2 macros
    (at most 4) of the SoC's macro size (128 KiB on MSM8974 and MSM8226; MSM8974 has 3 regions, MSM8226 1); the last region's
    macros are half size when LAST_REGN_HALFSIZE is set. Every macro starts in state CLK_OFF (4), every region in wide mode.
  - Power state: `PSGSC_CTL(i)` (region i) holds a 3-bit state per macro at bits 2:0, 6:4, 10:8 and 14:12: 0 pass-through, 1
    peripheral on, 2 core on, 4 clock off. Linux writes it at byte offset 0x3c + i, which is not dword aligned for i > 0 (as written
    in the driver; unverified, probably meant 0x3c + 4i). `REGION_MODE_CTL` (0x1000) has one THIN bit per region (bit i); Linux
    writes it only when there is no secure-monitor lock call.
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

Type-3 opcodes the packet database lists as valid on A4xx (whether the A4xx microcode implements each one is unverified for those
no driver uses; the ones Mesa or Linux use on A4xx are marked "used"):

| Opcode | Name | Notes |
|---|---|---|
| 0x10 | CP_NOP | |
| 0x11 | CP_RECORD_PFP_TIMESTAMP | |
| 0x12 | CP_WAIT_MEM_WRITES | |
| 0x13 | CP_WAIT_FOR_ME | |
| 0x19, 0x1a | CP_DRAW_PRED_ENABLE_GLOBAL, _LOCAL | |
| 0x21 | CP_REG_RMW | used: register, AND mask, OR value |
| 0x22 | CP_DRAW_INDX | |
| 0x23 | CP_VIZ_QUERY | |
| 0x24 | CP_DRAW_AUTO | transform-feedback draws |
| 0x25 | CP_SET_STATE | |
| 0x26 | CP_WAIT_FOR_IDLE | used |
| 0x28 | CP_DRAW_INDIRECT | used |
| 0x29 | CP_DRAW_INDX_INDIRECT | used |
| 0x2d | CP_SET_CONSTANT | used by Mesa's occlusion query although the database tags it A2xx-only |
| 0x2f | CP_SET_BIN_DATA | used |
| 0x30 | CP_LOAD_STATE4 | used |
| 0x31 | CP_RUN_OPENCL | used by the minimal compute tool after `CP_EXEC_CS` (unverified purpose) |
| 0x33 | CP_EXEC_CS | used |
| 0x34, 0x35, 0x36 | CP_DRAW_INDX_BIN, CP_DRAW_INDX_2_BIN, CP_DRAW_INDX_2 | |
| 0x37 | CP_INDIRECT_BUFFER_PFD | used |
| 0x38 | CP_DRAW_INDX_OFFSET | used, the main draw packet |
| 0x3a | CP_COND_INDIRECT_BUFFER_PFE | |
| 0x3b | CP_INVALIDATE_STATE | used |
| 0x3c | CP_WAIT_REG_MEM | |
| 0x3d | CP_MEM_WRITE | used |
| 0x3e | CP_REG_TO_MEM | used |
| 0x3f | CP_INDIRECT_BUFFER_PFE | used; the database names 0x3f CP_INDIRECT_BUFFER for all generations and tags the _PFE alias A5xx, but the packet is the same |
| 0x40 | CP_INTERRUPT | |
| 0x41 | CP_EXEC_CS_INDIRECT | used |
| 0x42 | CP_MEM_TO_REG | used |
| 0x43 | CP_SET_DRAW_STATE | used (only to disable all groups) |
| 0x44 | CP_COND_EXEC | |
| 0x45 | CP_COND_WRITE | |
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
| 0x5f | CP_SET_PROTECTED_MODE | |
| 0x66 | CP_SET_SECURE_MODE | |
| 0x6f | CP_BOOTSTRAP_UCODE | |
| 0x71 | CP_TEST_TWO_MEMS | |
| 0x73 | CP_MEM_TO_MEM | used by Mesa on A4xx (32-bit form, see below) although the database tags it A5xx and later; unverified |
| 0x74 | CP_WIDE_REG_WRITE | |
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
| CP_INVALIDATE_STATE | one dword; Mesa writes 0x1000 at the start of every batch (meaning unverified). |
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

The minimal compute tool uses `TPL1_TP_MODE_CONTROL` = 0x38 instead of 0x3a for compute-only work (the difference is unverified).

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
dword, 0) after `CP_EXEC_CS`, then a WFI; whether either is needed is unverified. It uses `TPL1_TP_MODE_CONTROL` = 0x38 and
`SP_INSTR_CACHE_CTRL` = 0x4ff.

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
`RBBM_INT_CLEAR_CMD`. Layout (A4XX_INT0):

| Bit | Name | Enabled by Linux | Handling |
|---|---|---|---|
| 0 | RBBM_GPU_IDLE | no | |
| 1 | RBBM_AHB_ERROR | yes | Register bus error; log. |
| 2 | RBBM_REG_TIMEOUT | no | |
| 3 | RBBM_ME_MS_TIMEOUT | no | |
| 4 | RBBM_PFP_MS_TIMEOUT | no | |
| 5 | RBBM_ATB_BUS_OVERFLOW | yes | Log. |
| 6 | VFD_ERROR | no | |
| 7 | CP_SW_INT | no | |
| 8 | CP_T0_PACKET_IN_IB | yes | Type-0 packet error inside an indirect buffer (exact condition unverified); log. |
| 9 | CP_OPCODE_ERROR | yes | Bad packet opcode; log. |
| 10 | CP_RESERVED_BIT_ERROR | yes | Log. |
| 11 | CP_HW_FAULT | yes | `CP_HW_FAULT` (0x04d8) holds detail (layout unverified); log. |
| 12 | CP_DMA | no | |
| 13 | CP_IB2_INT | yes | |
| 14 | CP_IB1_INT | yes | |
| 15 | CP_RB_INT | yes | |
| 16 | CP_REG_PROTECT_FAULT | yes | Read `CP_PROTECT_STATUS`: bit 24 set means a write; bits 19:0 hold the byte address, so the register is (status & 0xFFFFF) >> 2. |
| 17 | CP_RB_DONE_TS | no | |
| 18 | CP_VS_DONE_TS | no | |
| 19 | CP_PS_DONE_TS | no | |
| 20 | CACHE_FLUSH_TS | yes | Fence written: retire submissions. |
| 21 | CP_AHB_ERROR_HALT | yes | Log. |
| 24 | MISC_HANG_DETECT | no | |
| 25 | UCHE_OOB_ACCESS | yes | Out-of-bounds UCHE access; log. |

The enabled set is 0x0231EF22. Linux's handler reads the status, prints the protection fault detail if that bit is set, writes the
status to the clear register and then retires completed work on every interrupt; it does not separate the fence interrupt from the
error interrupts, and no interrupt by itself triggers recovery (the hang check does). A new driver should at least log the error
bits and start recovery on CP_OPCODE_ERROR, CP_RESERVED_BIT_ERROR, CP_HW_FAULT and CP_REG_PROTECT_FAULT, which leave the CP halted
(unverified that all of them halt it).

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
  (core clock parked at 27 MHz, RBBM timer at 0), then the `vdd` and `vddcx` regulators, then the power domain. On A430 Linux writes `RBBM_POWER_CNTL_IP` = 0x00778001 (SW_COLLAPSE set) after the
  clocks are already off; a register write with the clocks off is suspect, so a new driver should collapse SP/TP before turning the
  clocks off (unverified which order the hardware expects).
- Resume: the order in section 7, followed by the full hardware initialization at the next submission.
- Frequency scaling: the GPU-side input is the busy counter `RBBM_PERFCTR_RBBM_1` (the kernel treats it as counting at the core
  clock rate); the governor picks an OPP and sets the SoC core clock. No GPU register controls the frequency in the sources.

Thermal: the GPU node is a cooling device (`#cooling-cells` = 2) whose states are the OPPs. The sources describe no GPU-side
temperature sensor; temperature comes from the SoC's sensors.

Reset and recovery:

1. Dump `CP_SCRATCH_REG0..7` (scratch 2 holds the last sequence number started, 6 and 7 Mesa's debug markers) and optionally the
   register ranges below.
2. `RBBM_SW_RESET_CMD` = 1, read it back (to post the write), `RBBM_SW_RESET_CMD` = 0.
3. Power the GPU off and on (section 7) and rerun the hardware initialization, then replay or drop the outstanding submissions.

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
| A430 patch < 2 | SP/TP power-collapse timing problem with clock gating. | `RBBM_CLOCK_CTL` = 0 (top-level clock gating off). |
| A430 | SP/TP power collapse is software-controlled. | Write `RBBM_POWER_CNTL_IP` on suspend and resume and wait for SP_TP_PWR_ON. |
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

- `GET_PARAM` values: GPU_ID (0x01) = revn (405, 420, 430); GMEM_SIZE (0x02) = 262144 or 1572864; CHIP_ID (0x03) = the chip ID; MAX_FREQ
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

## 18. Implementation checklist

Kernel side:

1. Parse the device tree: register window, interrupt, clocks, power domain, regulators, IOMMU, `sram` (OCMEM), OPP table, chip ID.
2. Load `a420_pm4.fw` and `a420_pfp.fw` (with and without the `qcom/` prefix); keep them for every power-up.
3. Set up the IOMMU domain, a GPU address space between 16 MiB and 4 GiB, and map the ring and the fence memory.
4. On A420 (and other OCMEM SoCs): allocate GMEM from OCMEM and program the OCMEM MPU or secure lock.
5. Implement power-up: regulators, clocks (core at the top OPP, RBBM timer at 19.2 MHz), A430 SP/TP power-up.
6. Implement the hardware initialization of section 7 exactly, including per-chip VBIF values and clock gating.
7. Upload the microcode, start the CP, send ME_INIT, wait for idle.
8. Implement submission (section 10) with the fence write and interrupt.
9. Implement the interrupt handler and protection-fault decoding.
10. Implement hang detection (500 ms period), recovery (soft reset, power cycle, re-initialization).
11. Implement runtime suspend after 66 ms idle, with the A430 power-collapse step.
12. Provide GET_PARAM values, buffer allocation with cache control, and submission with fences.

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

## 19. Open gaps

- Device tree details for A420 (APQ8084) and A430 (MSM8992/8994): register window, interrupt, clocks, OPPs and OCMEM wiring are not in
  the Linux tree. The upstream OCMEM driver does not match APQ8084.
- Whether A430 GMEM is internal or in a system cache is not stated in the sources.
- The meaning of the ME_INIT payload, of `CP_DEBUG` bit 29 (A420), of `RB_RENDER_CONTROL` bit 3, of `VFD_CONTROL_0`'s 0xa0000 bits,
  of `HLSQ_CONTROL_4_REG` = 0x00fcfcfc, of `SP_SP_CTRL_REG` 0x140010/0x860010, of `CP_INVALIDATE_STATE` 0x1000, of
  `GRAS_CL_CLIP_CNTL` 0x80000 and of every UNKNOWN_* register written at batch start. The values are copied from the vendor driver.
- `CP_PROTECT` MASK_LEN as log2 of the range length is inferred, not documented.
- `CP_MEM_TO_MEM`, `CP_SET_BIN` and `CP_SET_CONSTANT` are tagged for other generations in the packet database although Mesa emits
  them on A4xx; their exact A4xx payload rules beyond Mesa's use are unverified.
- `CP_DRAW_AUTO` and `CP_RUN_OPENCL` behaviour on A4xx is unverified.
- MSAA: the registers have sample-count fields, but Mesa does not expose MSAA on A4xx; whether multisampled rendering and resolve
  work is unknown.
- Tiled (non-linear) texture and render-target layouts in system memory are unverified (Mesa uses only linear).
- The UBO state types in `CP_LOAD_STATE4` and state blocks 6 and 7 are described only by the database's notes on the vendor driver
  (section 11); no open driver uses them, so their exact layout is unverified.
- The OCMEM `PSGSC_CTL(i)` register stride (Linux writes byte offset 0x3c + i) is unverified.
- Border-colour entry bytes 8-15 and 24-31 (possibly unorm/snorm encodings) are unverified.
- The VMIDMT and XPU blocks that appear in the A420/A430 crash-dump ranges are not described in the register database.
- The real SP core count per part (Mesa uses 16 as an upper bound) is unknown.
- The IOMMU context bank assignment (user versus privileged bank) is decided by the IOMMU driver; not described here.
- The register range at 0x2400-0x26a9 (read by the kernel's crash dump, absent from the database) is unexplained.
- Mesa comments that integer varyings may need shader-side handling on A420.0; it programs the flat mode anyway. Unverified which
  parts need what.
- Which SoCs carry each part beyond MSM8939 (A405) and APQ8084 (A420): MSM8929 for A405 and MSM8992/8994 for A430 are unverified,
  as is whether A430 steppings below patch level 2 shipped.
- The layout of `CP_HW_FAULT`, the exact condition behind CP_T0_PACKET_IN_IB, and which error interrupts leave the CP halted.
- Whether the GPU snoops CPU caches (I/O coherency) on these SoCs.
- The difference between `TPL1_TP_MODE_CONTROL` 0x3a and 0x38, and between the two `HLSQ_CONTROL_0_REG` values used for compute
  (Mesa SINGLECONTEXT | 0x1a0, the compute tool 0x080005f0).
- The meaning of `CP_SET_CONSTANT` bit 31 (add a register's value) beyond the occlusion-query use.
- Fields the register database marks as guesses are flagged "(unverified)" in [AdrenoA4xx.Registers.md](AdrenoA4xx.Registers.md);
  UNKNOWN_* registers and UNK* fields have no known meaning.
- Nothing in this document has been checked on hardware by this project.
