# Vivante / VeriSilicon VIP NPUs

This document describes the VeriSilicon (formerly Vivante) VIP neural-network accelerators as the Mesa `etnaviv` Gallium driver
(its Teflon/TensorFlow Lite path, `etnaviv_ml*.c`) and the Linux `etnaviv` DRM driver drive them. A VIP NPU is a Vivante GC core
whose shader array is small or absent and which instead has a number of **NN cores** (fixed-function convolution engines built
from 8-bit multiply-accumulate arrays) and **TP cores** (tensor processors that reorder, pad and apply lookup-table activations).
The host side is identical to a Vivante GPU: the same host-interface registers, the same front end (FE) that fetches a command
stream of `LOAD_STATE`/`WAIT`/`LINK` commands, the same MMUv2 and the same interrupt and event mechanism. A job is started by
loading the GPU virtual address of a small in-memory **descriptor** into one register (`PS_NN_INST_ADDR` for a convolution,
`PS_TP_INST_ADDR` for a tensor operation) from the command stream. The descriptor points at the input image, the output image
and, for NN jobs, at a compressed **coefficient buffer** holding the weights and biases.

Companion files:

- [VipNpu.Descriptors.md](VipNpu.Descriptors.md): the bit-exact layout of the NN descriptor (34 words), the TP descriptor
  (31 words) and the NN v8 coefficient header, generated from the Mesa bit-field layouts.
- [VipNpu.Chips.md](VipNpu.Chips.md): every NPU entry of the Vivante feature database Mesa carries (21 chip/revision/customer
  combinations), with NN and TP core counts, SRAM sizes, buffer depths, descriptor bit-width limits and the NN/TP feature bits.
- [VipNpu.VendorReference.md](VipNpu.VendorReference.md): the complete NN and TP jobs (command streams, descriptors, coefficient
  and kernel buffers) that the vendor kernel driver `galcore` runs on the i.MX 8M Plus NPU, decoded field by field, and the
  vendor's own descriptor generator. Use them as reference vectors.

Facts marked "(galcore)" come from the VeriSilicon kernel driver `galcore` 6.4.11.p4 in the NXP kernel tree, not from Mesa or
mainline Linux (section 2 lists the files). Where it disagrees with Mesa or Linux both are given.

Shared Vivante material lives in [GCSeries.md](GCSeries.md): chip identification, the full host-interface, power and MMU
register sets, the command-stream opcodes, the ring-buffer protocol and the page-table format. This document repeats what an NPU
driver needs from them and adds everything NPU-specific. For comparison with other NPUs in this collection see
[../Arm/EthosU.md](../Arm/EthosU.md) (a command-stream NPU without an MMU) and [../Rockchip/RknnNpu.md](../Rockchip/RknnNpu.md).

## 1. Scope and identification

### 1.1 Devices covered

| Product name (Mesa documentation) | Chip model / revision | Customer ID | SoC | Device-tree node | NN version | Mesa status |
|---|---|---|---|---|---|---|
| VIPNano-QI.7120 | 0x8000 / 0x7120 | 0x88 | Amlogic A311D (G12B); the S905D3 (SM1) uses the same node | `npu@ff100000` in `meson-g12-common.dtsi` | 7 | tested (Khadas VIM3, Libre Computer Alta) |
| VIPNano-SI+.8002 | 0x8000 / 0x8002 | 0x9f (and 0xa0) | NXP i.MX 8M Plus | `npu@38500000` in `imx8mp.dtsi` | 8 | tested (Toradex Verdin) |
| vip9000nano-si+ (database comment) | 0x9000 / 0x9003 (reported by etnaviv, see below) | 0x10000016 in the matching database entry | Allwinner A523 / A527 / T527 | `npu@7122000` in `sun55i-a523.dtsi` | 8 (entry C19 of [VipNpu.Chips.md](VipNpu.Chips.md)) | not listed as tested |
| GCNANOULTRA31_VIP2 | 0x8000 / 0x6205 | 0x15 | STMicroelectronics (SoC not named in the sources; a GPU with 2 NN cores) | none in the Linux tree read | 7 | in the kernel hwdb; flop-reset quirk |

Allwinner A523: the commit message of the device-tree patch that added the node (Chen-Yu Tsai, "arm64: dts: allwinner: a523:
Add NPU device node", v2, linux-arm-kernel, September 2025) reports that etnaviv identifies the core on a T527 board as a GC9000
revision 9003 (only probe and identification were tried).
The only database entry with model 0x9000 and revision 0x9003 is C19 (Allwinner, customer 0x10000016, "vip9000nano-si+": 6 NN
cores, 2 TP cores, 512 KiB VIP SRAM). The patch gives no product, customer or ECO ID, so the match on those three values is
inferred from the database having a single 0x9003 entry. That entry has `NN_TENSOR_ADD_FIELD_MOVE_TO_EXT_CMD` = 1, so its NN
descriptor is the 192-byte form (galcore; see 11.11 and Open gaps). The patch also says it is unclear whether the NPU of the
other SKUs of the family is fused out in hardware or only disabled by the vendor's software; it does not say what the identity
registers read on such a part. A driver should treat a model of 0 (which Linux already rejects, 7.1) or a five-tuple with no
database entry as "no NPU". The node's 4 KiB register window covers
every MMIO register this document uses (the highest is `FE_AUTO_FLUSH` at 0x670).

[VipNpu.Chips.md](VipNpu.Chips.md) lists the 21 NPU entries of the vendor database (Amlogic, NXP, ST, Allwinner, eYs3D, and
others); any of them can be driven the way this document describes, but only the first two rows above are reported as tested.

All these cores use the generic compatible string `vivante,gc`. Nothing in the device tree says "NPU": a driver finds out by
identifying the chip (section 1.2) and looking it up in the feature database.

### 1.2 Identification

Identification is the same as for every Vivante core (see [GCSeries.md](GCSeries.md)): read `CHIP_MODEL` (0x020), `CHIP_REV`
(0x024), `CHIP_PRODUCT_ID` (0x0A8), `CHIP_CUSTOMER_ID` (0x030), `CHIP_ECO_ID` (0x0E8) and the feature words. Then look the
five-tuple up in the feature database:

1. Exact match: model, revision, product ID, ECO ID and customer ID all equal, for an entry marked as a formal release.
2. Otherwise an informal entry matches when model, product ID, ECO ID and customer ID are equal and the revisions agree after
   masking both with 0xFFF0.
3. The Linux kernel carries its own short table (section 17.4); a value of all ones there means "don't care".

A core is an **NPU** when its database entry has `NNCoreCount` > 0, and it is also a **GPU** unless the entry has
`COMPUTE_ONLY` = 1. Mesa walks the cores of the DRM device in order, takes the first core that is a GPU with a 3D pipe as the GPU
and the first NPU core as the NPU. A core whose entry has `COMPUTE_ONLY` = 0 (the ST entries C1 to C4 of
[VipNpu.Chips.md](VipNpu.Chips.md)) can therefore be picked as both; Mesa then drives graphics and NN/TP jobs on the same core
(through separate pipe objects, both on the 3D pipe).

The **NN core version** decides the coefficient format and several descriptor fields:

| Condition (feature bits of the database entry) | NN version | Coefficient format |
|---|---|---|
| `NN_XYDP0` set | 8 | Huffman-style variable-length code (section 11.6) |
| else `VIP_V7` set | 7 | zero-run-length code (section 11.5) |
| else | 6 | not supported by Mesa; not documented here |

In the kernel feature words, `VIP_V7` is bit 23 (0x00800000) of minor-feature word 10. `NN_XYDP0` has no bit in the kernel
words read; it comes only from the database.

### 1.3 Per-chip values a driver needs

| Value (database field) | Use |
|---|---|
| `NNCoreCount` | number of NN cores; coefficient streams are split across them |
| `NNMadPerCore` | MACs per NN core (64 on every listed chip; informational) |
| `TPEngine_CoreCount` | number of TP cores; TP operations are split across them |
| `VIP_SRAM_SIZE` | bytes of on-chip VIP SRAM used as kernel and image cache (bounds the cache addresses in the NN descriptor) |
| `AXI_SRAM_SIZE` | bytes of separate on-chip SRAM on the AXI bus (not used by Mesa) |
| `NN_ZRL_BITS` | largest zero-run-length field width the v7 coefficient decoder accepts |
| `NNAccumBufferDepth` | accumulator depth per core; input to the tiling algorithm |
| `NNInputBufferDepth` | input line-buffer depth; input to the tiling algorithm |
| `NN_FLOAT_POST_MULT` (bit) | the requantisation shift is the float exponent itself (section 11.3) |
| `TP_BFLOAT16` (bit) | changes the layout of the TP lookup table (section 11.8) |
| `COMPUTE_ONLY` (bit) | the core has no graphics pipeline (informational) |

The values for every chip are in [VipNpu.Chips.md](VipNpu.Chips.md). For the two tested chips:

| Chip | NN cores | TP cores | VIP SRAM | ZRL bits | Accum depth | Input depth | NN_FLOAT_POST_MULT | TP_BFLOAT16 |
|---|---|---|---|---|---|---|---|---|
| 0x8000/0x7120/0x88 (A311D) | 8 | 4 | 512 KiB | 5 | 64 | 12 | 0 | 0 |
| 0x8000/0x8002/0x9f (i.MX 8M Plus) | 6 | 3 | 256 KiB | 8 | 32 | 9 | 0 | 0 |

## 2. Sources

Mesa (`3a97c266`):

- `src/gallium/drivers/etnaviv/etnaviv_ml.c`, `etnaviv_ml.h`: graph lowering, tensor layout, buffer allocation, the per-submit
  prologue and epilogue.
- `src/gallium/drivers/etnaviv/etnaviv_ml_nn.c`, `etnaviv_ml_nn.h`: the NN descriptor, operation lowering (depthwise, strided,
  pointwise, addition, fully connected), requantisation, SRAM caching, the NN job emission.
- `src/gallium/drivers/etnaviv/etnaviv_ml_nn_v7.c`: NN v7 tiling and the zero-run-length coefficient format.
- `src/gallium/drivers/etnaviv/etnaviv_ml_nn_v8.c`: NN v8 tiling and the variable-length coefficient format.
- `src/gallium/drivers/etnaviv/etnaviv_ml_tp.c`: the TP descriptor, the transpose, reshuffle, pad and lookup-table operations,
  the lookup tables, the TP job emission.
- `src/gallium/drivers/etnaviv/etnaviv_screen.c`, `src/etnaviv/drm/etnaviv_gpu.c`, `src/etnaviv/common/etna_core_info.h`,
  `src/etnaviv/hwdb/etna_hwdb.c`, `src/etnaviv/hwdb/hwdb.h.py`: core selection and the feature database.
- `src/etnaviv/hwdb/{allwinner,amlogic,d-robotics,eys3d,nxp,st}/gc_feature_database.h`: the vendor feature database
  ([VipNpu.Chips.md](VipNpu.Chips.md) is generated from it).
- `src/etnaviv/hw/state.xml.h`, `state_3d.xml.h`, `cmdstream.xml.h`, `common.xml.h`: register and command definitions.
- `docs/teflon.rst`: tested hardware and product names.

Linux (`21eda3ea`):

- `drivers/gpu/drm/etnaviv/etnaviv_gpu.c`, `etnaviv_gpu.h`: identification, reset, clock gating, hardware init, interrupt
  handler, runtime power management, hang detection.
- `drivers/gpu/drm/etnaviv/etnaviv_buffer.c`, `etnaviv_buffer.h`, `cmdstream.xml.h`: ring-buffer protocol and command encodings.
- `drivers/gpu/drm/etnaviv/etnaviv_flop_reset.c`: the PPU flop reset for the ST VIP core.
- `drivers/gpu/drm/etnaviv/etnaviv_hwdb.c`: the kernel's own chip table.
- `drivers/gpu/drm/etnaviv/etnaviv_iommu_v2.c`, `etnaviv_mmu.c`: MMUv2.
- `drivers/gpu/drm/etnaviv/etnaviv_gem_submit.c`, `etnaviv_sched.c`, `etnaviv_drv.c`, `etnaviv_cmd_parser.c`: submission.
- `drivers/gpu/drm/etnaviv/state_hi.xml.h`, `state.xml.h`, `state_3d.xml.h`, `common.xml.h`: register definitions.
- `include/uapi/drm/etnaviv_drm.h`: the user interface.
- `arch/arm64/boot/dts/amlogic/meson-g12-common.dtsi`, `arch/arm64/boot/dts/freescale/imx8mp.dtsi`,
  `arch/arm64/boot/dts/allwinner/sun55i-a523.dtsi`, `Documentation/devicetree/bindings/gpu/vivante,gc.yaml`: bus resources.

VeriSilicon `galcore` 6.4.11.p4 (build 1190909), the vendor kernel driver in the NXP kernel tree (`nxp-linux-imx`, commit
`95410b04`, `drivers/mxc/gpu-viv/`), marked "(galcore)" in the text:

- `hal/kernel/arch/gc_hal_kernel_hardware_func_flop_reset_config.h`, `gc_hal_kernel_hardware_func_flop_reset.c`: the stored NN
  and TP jobs for the i.MX 8M Plus, data-type codes, instruction-address formats ([VipNpu.VendorReference.md](VipNpu.VendorReference.md)).
- `hal/kernel/arch/gc_hal_kernel_hardware_func_usc.h`: the (compiled-out) NN descriptor and command generator for v6, v7 and v8.
- `hal/kernel/arch/gc_hal_kernel_hardware_func.c`: which cores get the NN, TP and PPU flop resets.
- `hal/kernel/arch/gc_hal_kernel_hardware.c`: clock-gating quirks, idle test, MMU exception decoding, NN cluster power control,
  `HI_COMPRESSION_FLAGS` reorder bit, timeouts.
- `hal/kernel/gc_hal_kernel_mmu.c`, `gc_hal_kernel_mmu.h`: the virtual-address window reserved for the VIP SRAM.
- `hal/kernel/arch/gc_hal_kernel_context.c`: `LOAD_STATE` with 1024 states.
- `hal/kernel/gc_hal_kernel.c`, `hal/kernel/inc/gc_hal_options.h`: the hang monitor and its timeout.
- `hal/kernel/inc/shared/gc_hal_profiler_shared.h`: names of the NN and TP profiling counters.

Other: Chen-Yu Tsai, "[PATCH v2 7/7] arm64: dts: allwinner: a523: Add NPU device node", linux-arm-kernel mailing list,
September 2025 (A523 identity).

## 3. Hardware overview

```
            AHB/APB (registers)                    AXI (memory)
                  |                                     ^
   +--------------v------------------------------------|---------------------+
   | Host interface (HI): identity, clock control, idle, interrupts, AXI cfg |
   | Power management (PM): module clock gating, pulse eater                 |
   +-------------------------------------------------------------------------+
   | Front end (FE): fetches the command stream, executes LOAD_STATE, WAIT,  |
   | LINK, END, STALL; writing PS_NN_INST_ADDR / PS_TP_INST_ADDR starts a job |
   +-------------------------------------------------------------------------+
   | MMUv2: 2-level page tables, 4 KiB pages, 32-bit GPU virtual addresses   |
   +-----------------------+--------------------+----------------------------+
   | NN cores x N          | TP cores x M       | (small shader array, 3D/CL |
   | conv / fully-connected| transpose, pad,    |  pipeline: only used by    |
   | 8-bit MAC arrays,     | space-to-depth,    |  the flop reset on the ST  |
   | coefficient decoder,  | lookup-table       |  core)                     |
   | requantiser, pooling  | activations        |                            |
   +-----------+-----------+---------+----------+----------------------------+
               |                     |
         VIP SRAM (kernel and image cache, byte-addressed from 0)
         AXI SRAM (separate on-chip memory, remap registers; unused by Mesa)
```

- **Jobs.** The NPU has no instruction set of its own. Each operation is one descriptor in memory. Writing its GPU virtual
  address into `PS_NN_INST_ADDR` (0x10A0) or `PS_TP_INST_ADDR` (0x10B8) through a `LOAD_STATE` command starts the job on the NN
  cores or on one TP core. Jobs in one command stream run in stream order; Mesa relies on this and on the flush bits in each
  descriptor (`nn_layer_flush`, and `no_flush` = 0 on the last TP job of an operation) to make one job's output visible to the
  next. Whether the `LOAD_STATE` of the instruction address holds the FE until the job ends is not stated by any source. The
  vendor kernel does not rely on the FE either: after running its own NN and TP jobs it follows them with `END` and then
  polls `HI_IDLE_STATE` until every unit, NN (bit 17) and TP (bit 18) included, reports idle (galcore,
  `gckHARDWARE_ExecuteFunctions`). A driver should do the same: completion is the `GL_EVENT` after a flush (10.2), and a
  CPU-side wait must test the NN and TP idle bits. The FE behaviour is listed under "Needs a hardware test" in Open gaps.
- **NN cores** compute a 2-D convolution of an 8-bit input image with 8-bit kernels, add a 32-bit bias, requantise to 8 bits
  with a multiplier and shift, add the output zero point, optionally clamp below at the zero point (ReLU) and optionally keep only
  the first pixel of each 2x2 block ("first-pixel pooling", used to implement stride 2). The output channels of a job are split
  across the NN cores; each core decodes its own coefficient stream. Fully-connected layers and element-wise addition are mapped
  onto convolutions (section 11.4).
- **TP cores** move and transform data: transposes between interleaved (NHWC) and planar layouts, space-to-depth reshuffles for
  strided convolutions, padding, and per-element functions through a 1024-entry piecewise-linear lookup table (ReLU, absolute
  value, logistic). An operation may be split across several TP cores, one descriptor per core.
- **VIP SRAM.** The NN descriptor places the coefficient cache and the image cache in the VIP SRAM by byte offset (0 is the start
  of the SRAM). The first 0x800 bytes are never used for kernels: Mesa starts the kernel cache at 0x800, and so do all the
  vendor's own descriptors (galcore: kernel cache start 0x800, image cache end 0x800 with image caching off). Neither source
  says what the hardware keeps there; treat 0x000 to 0x7FF as reserved.
- **SRAM window.** galcore reserves a range of GPU virtual addresses for each core's VIP SRAM, starting at 4 MiB
  (`gcdRESERVE_START`) and as large as `VIP_SRAM_SIZE`, without mapping memory behind it when no physical SRAM address is
  configured, and writes the start of that range (0x00400000) into `GL_SRAM_REMAP_ADDRESS` (0x3938) before every NN and TP
  job (5.5, [VipNpu.VendorReference.md](VipNpu.VendorReference.md)). Mesa never writes the register.
- **Data formats.** Mesa only uses unsigned 8-bit asymmetric quantised data. Signed tensors are shifted to unsigned by adding
  128 to every byte on upload and subtracting 128 on readback, and their zero points are shifted by +128. The descriptor data
  type fields are 4 bits wide and also encode signed 8-bit, 16-bit, FP16 and BF16 data (11.11).
- **Images** are planar: each channel (Z) is a plane of X x Y bytes, X contiguous, rows `x_stride` bytes apart, planes
  `x_stride * y_stride` bytes apart. Mesa never uses strides larger than the image. X corresponds to the TensorFlow Lite W axis
  and Y to the H axis.

## 4. Bus resources

The register block is a standard Vivante GC block (the NPU uses offsets up to about 0x3A8 directly; the rest of the state space
is reached only through the command stream).

| SoC | Register base and size | Interrupt | Clocks (DT names) | Reset | Power domain |
|---|---|---|---|---|---|
| Amlogic G12B (A311D) / SM1 (S905D3) | 0xFF100000, 0x20000 | GIC SPI 147, level high | `core` (NNA core), `bus` (NNA AXI); both set to 800 MHz by the DT | `RESET_NNA` | `PWRC_G12A_NNA_ID` (G12B) / `PWRC_SM1_NNA_ID` (SM1) |
| NXP i.MX 8M Plus | 0x38500000, 0x200000 | GIC SPI 13, level high | `core` and `shader` (both the same `NPU_ROOT` clock), `bus` (ML AXI), `reg` (ML AHB) | none in the node | `pgc_mlmix` |
| Allwinner A523 | 0x07122000, 0x1000 | GIC SPI 199, level high | `bus` (NPU ACLK), `core` (NPU), `reg` (NPU HCLK) | `RST_BUS_MCU_NPU` | `PD_NPU` |

The Amlogic node is defined (disabled) in the common G12 include; only the G12B and SM1 includes give it a power domain, so the
G12A parts have no usable NPU node. The i.MX 8M Plus node is also a thermal cooling device (`#cooling-cells`, see 15.1).

The device-tree binding allows the clocks `bus`, `core`, `shader` and `reg`; `core` is required, the others are optional and
are switched together with it. Clocks are enabled in the order `reg`, `bus`, `core`, `shader` and disabled in the reverse order.
The binding allows an optional `resets` entry. The reset is **asserted every time the clocks are turned off** (the core may lose
power) and deasserted every time they are turned on again: wait at least 1 microsecond after enabling the clocks (32 cycles of
the slowest clock), deassert, and wait at least 1 microsecond more (128 cycles) before any register access.

DMA: the kernel sets a 40-bit streaming DMA mask and a 32-bit coherent mask, and a maximum segment size of 2 GiB. The MMUv2
page tables can hold 40-bit physical addresses (section 9.2), but the MMU itself and the descriptors use 32-bit virtual
addresses.

## 5. Register reference

All registers are 32 bits wide. "MMIO" registers are read and written by the CPU; "stream" registers are written only through
`LOAD_STATE` in the command stream (the address in the `LOAD_STATE` header is the register offset divided by 4). Registers that
are shared with every Vivante core are listed only with the fields an NPU driver uses; [GCSeries.md](GCSeries.md) has the rest.

### 5.1 Host interface (MMIO)

| Offset | Name | Access | Fields |
|---|---|---|---|
| 0x000 | `HI_CLOCK_CONTROL` | RW | bit 0 `CLK3D_DIS`; bit 1 `CLK2D_DIS`; bits 8:2 `FSCALE_VAL` (clock divider, 1..64); bit 9 `FSCALE_CMD_LOAD` (latch `FSCALE_VAL`); bit 10 `DISABLE_RAM_CLK_GATING`; bit 11 `DISABLE_DEBUG_REGISTERS`; bit 12 `SOFT_RESET`; bit 16 `IDLE_3D` (RO); bit 17 `IDLE_2D` (RO); bit 18 `IDLE_VG` (RO); bit 19 `ISOLATE_GPU`; bits 23:20 `DEBUG_PIXEL_PIPE` |
| 0x004 | `HI_IDLE_STATE` | RO | 1 = idle: bit 0 FE, 1 DE, 2 PE, 3 SH, 4 PA, 5 SE, 6 RA, 7 TX, 8 VG, 9 IM, 10 FP, 11 TS, 12 BL, 13 ASYNCFE, 14 MC, 15 PPA, 16 WD, **17 NN, 18 TP**, 31 AXI_LP (AXI low power; 1 = in low power, not an idle bit) |
| 0x008 | `HI_AXI_CONFIG` | RW | bits 3:0 `AWID`; bits 7:4 `ARID`; bits 11:8 `AWCACHE`; bits 15:12 `ARCACHE` |
| 0x00C | `HI_AXI_STATUS` | RO | bits 3:0 `WR_ERR_ID`; bits 7:4 `RD_ERR_ID`; bit 8 `DET_WR_ERR`; bit 9 `DET_RD_ERR` |
| 0x010 | `HI_INTR_ACKNOWLEDGE` | RO, read clears | bits 29:0 one bit per event ID; bit 30 `MMU_EXCEPTION`; bit 31 `AXI_BUS_ERROR` |
| 0x014 | `HI_INTR_ENBL` | RW | interrupt enable mask, same layout as 0x010 |
| 0x018 | `HI_CHIP_IDENTITY` | RO | bits 31:24 family; bits 23:16 product; bits 15:12 revision |
| 0x01C | `HI_CHIP_FEATURE` | RO | feature word 0 (bit 2 `PIPE_3D`, bit 9 `PIPE_2D`, others in [GCSeries.md](GCSeries.md)) |
| 0x020 | `HI_CHIP_MODEL` | RO | chip model (0x8000, 0x9000, 0x7000 for the NPUs listed) |
| 0x024 | `HI_CHIP_REV` | RO | chip revision |
| 0x028 | `HI_CHIP_DATE` | RO | build date |
| 0x02C | `HI_CHIP_TIME` | RO | build time |
| 0x030 | `HI_CHIP_CUSTOMER_ID` | RO | customer ID |
| 0x034 | `HI_CHIP_MINOR_FEATURE_0` | RO | minor feature word 0 |
| 0x048 | `HI_CHIP_SPECS` | RO | bits 3:0 stream count; 7:4 register max (log2); 11:8 thread count (log2); 16:12 vertex cache size; 24:20 shader core count; 27:25 pixel pipes; 31:28 vertex output buffer size (log2) |
| 0x070 | `HI_AXI_CONTROL` | RW | not used by the drivers for the NPU |
| 0x074 | `HI_CHIP_MINOR_FEATURE_1` | RO | bit 28 `MMU_VERSION` (set = MMUv2) |
| 0x080 | `HI_CHIP_SPECS_2` | RO | bits 7:0 buffer size; 15:8 instruction count; 31:16 number of constants |
| 0x084 | `HI_CHIP_MINOR_FEATURE_2` | RO | minor feature word 2 |
| 0x088 | `HI_CHIP_MINOR_FEATURE_3` | RO | minor feature word 3 |
| 0x08C | `HI_CHIP_SPECS_3` | RO | bits 2:0 GPU core count; 8:4 varyings |
| 0x090 | `HI_COMPRESSION_FLAGS` (Linux name) | RW | galcore uses it as a host-interface control: bits 1:0 = 2 select an AXI "split to 64" mode on one GPU (GC2500 0x5422); **bit 6** is cleared by galcore at start-up and then set on NN cores whose database entry has `HI_DEFAULT_ENABLE_REORDER_FIX` and that either lack `HI_REORDER_FIX` or have no AXI SRAM (7.3); meaning not stated |
| 0x094 | `HI_CHIP_MINOR_FEATURE_4` | RO | minor feature word 4 |
| 0x09C | `HI_CHIP_SPECS_4` | RO | bits 16:12 stream count |
| 0x0A0 | `HI_CHIP_MINOR_FEATURE_5` | RO | minor feature word 5 |
| 0x0A8 | `HI_CHIP_PRODUCT_ID` | RO | product ID |
| 0x0E8 | `HI_CHIP_ECO_ID` | RO | ECO ID |

Minor feature words 6 to 11 are read from further `HI_CHIP_MINOR_FEATURE_n` registers listed in [GCSeries.md](GCSeries.md); for
an NPU the database supplies all of them, so a driver does not need to read them.

### 5.2 Power management (MMIO)

| Offset | Name | Access | Fields |
|---|---|---|---|
| 0x100 | `PM_POWER_CONTROLS` | RW | bit 0 `ENABLE_MODULE_CLOCK_GATING`; bit 1 `DISABLE_STALL_MODULE_CLOCK_GATING`; bit 2 `DISABLE_STARVE_MODULE_CLOCK_GATING`; bits 7:4 `TURN_ON_COUNTER`; bits 31:16 `TURN_OFF_COUNTER` |
| 0x104 | `PM_MODULE_CONTROLS` | RW | 1 = disable clock gating of a module: bit 0 FE, 1 DE, 2 PE, 3 SH, 4 PA, 5 SE, 6 RA, 7 TX, 10 SH_EU, 15 unknown (set on revisions < 0x5422), 16 RA_EZ, 17 RA_HZ, **22 NN** (Linux register database name; galcore calls the same bit "GPIPE" and sets it on cores with `NEW_GPIPE` but without `GPIPE_CLOCK_GATE_FIX`; galcore reports `GPIPE_CLOCK_GATE_FIX` as absent on every chip and every NPU entry of the database has `NEW_GPIPE`, so galcore keeps bit 22 set on all of them, while Linux never sets it; see 16.1) |
| 0x108 | `PM_MODULE_STATUS` | RO | per-module clock-gating status |
| 0x10C | `PM_PULSE_EATER` | RW | bit 0 disable; bits 15:8 DVFS period; bit 16, bit 17 unknown; bit 18 `INTERNAL_DFS` (set = disable internal DFS); bits 19, 20, 22, 23 unknown. Base value 0x01590880 when it cannot be read back. |

Write every PM register with a read-back of the same register afterwards (the "sync" form); the kernel does so for all writes
except the first pulse-eater write in the reset loop.

### 5.3 MMUv2 (MMIO)

| Offset | Name | Access | Fields |
|---|---|---|---|
| 0x180 | `MMUv2_SAFE_ADDRESS` | RW | physical address of the safe (bad) page; normally loaded through the stream |
| 0x184 | `MMUv2_CONFIGURATION` | RW, normally stream | bit 0 `MODE` (0 = 4 KiB master-TLB mode `MODE4_K`, 1 = `MODE1_K`); bit 3 `MODE_MASK` (write enable for bit 0); bit 4 `FLUSH`; bit 7 `FLUSH_MASK` (write enable for bit 4); bit 8 `ADDRESS_MASK` (write enable for bits 31:10); bits 31:10 the master-TLB physical address bits 31:10 (the kernel writes the 4 KiB-aligned MTLB address itself, ORed with the mode bits) |
| 0x188 | `MMUv2_STATUS` | RO | four 4-bit fields, one per MMU unit: exception code (section 14) |
| 0x18C | `MMUv2_CONTROL` | RW | bit 0 `ENABLE` |
| 0x190 + 4n | `MMUv2_EXCEPTION_ADDR[n]` (n = 0..3) | RO | faulting virtual address of unit n |
| 0x1AC | `MMUv2_PTA_CONFIG` | RW, normally stream | bits 15:0 page-table-array index (secure mode); bit 16 unknown (written 0) |
| 0x1C0 + 4n | `MMUv2_AXI_POLICY[n]` (n = 0..7) | RW | not used by the drivers |
| 0x380 | `MMUv2_SEC_EXCEPTION_ADDR` | RO | secure mode: faulting address |
| 0x384 | `MMUv2_SEC_STATUS` | RO | secure mode: exception code per unit, 4-bit fields at bits 3:0, 7:4, 11:8, 15:12 with the codes of section 14. Linux and galcore both decode it this way (galcore `gckHARDWARE_DumpMMUException` and `gckHARDWARE_HandleFault` use the same 4-bit loop for 0x188 and 0x384), and codes 4 to 6 need more than 2 bits. The register database's 2-bit fields at bits 1:0, 5:4, 9:8, 13:12 are taken to be wrong. |
| 0x388 | `MMUv2_SEC_CONTROL` | RW | bit 0 `ENABLE` (secure mode) |
| 0x38C | `MMUv2_PTA_ADDRESS_LOW` | RW | page-table array physical address bits 31:0 |
| 0x390 | `MMUv2_PTA_ADDRESS_HIGH` | RW | page-table array physical address bits 39:32 |
| 0x394 | `MMUv2_PTA_CONTROL` | RW | bit 0 `ENABLE` |
| 0x398 | `MMUv2_NONSEC_SAFE_ADDR_LOW` | RW | safe page address bits 31:0 for non-secure accesses |
| 0x39C | `MMUv2_SEC_SAFE_ADDR_LOW` | RW | safe page address bits 31:0 for secure accesses |
| 0x3A0 | `MMUv2_SAFE_ADDRESS_CONFIG` | RW | bits 7:0 non-secure safe address bits 39:32; bits 23:16 secure safe address bits 39:32; bits 15 and 31 unknown (written 0) |
| 0x3A4 | `MMUv2_SEC_COMMAND_CONTROL` | RW | bits 15:0 `PREFETCH`; bit 16 `ENABLE` (secure-mode FE start) |
| 0x3A8 | `MMUv2_AHB_CONTROL` | RW | bit 0 `RESET`; bit 1 `NONSEC_ACCESS` |
| 0x3B8 + 4n | `MMUv2_EXCEPTION_ADDR_HIGH[n]` (galcore) | RO | bits 39:32 of the faulting address of unit n on cores with 40-bit virtual addresses (galcore reads it only when built for 40-bit VAs; the NPUs here use 32-bit VAs) |

Fault resume (galcore, `gckHARDWARE_HandleFault`, used only for its on-demand paging): for the first unit whose status field is
non-zero (galcore does not check which code it is) the vendor driver looks up the buffer that owns the faulting address, writes
a PTE for it into the page table, and then writes the PTE value into that unit's exception-address register (0x190 + 4n; the
same expression 0x380 + 4n in secure mode), which galcore names as resuming execution. Linux never does this; it
treats every MMU exception as fatal for the job (14, 15.3).

"Secure mode" (`ETNA_SEC_KERNEL` in the kernel) applies to cores whose minor-feature word 7 has bit 21 (`BIT_SECURITY`, 0x00200000)
set **and** whose word 10 has bit 14 (`SECURITY_AHB`, 0x4000) set. All three NPU entries of the kernel table have both bits set
(word 7 = 0x03FBFA6F or 0x03FFFA6F, word 10 = 0x898048F0 or 0x108048C0), so the Linux driver runs the 0x6205, 0x7120 and 0x8002
cores in secure mode: reset through `MMUv2_AHB_CONTROL`, page tables through the PTA, and the FE also started through
`MMUv2_SEC_COMMAND_CONTROL`. For other chips, take the two words from the feature database.

### 5.4 Front end (MMIO)

| Offset | Name | Access | Fields |
|---|---|---|---|
| 0x654 | `FE_COMMAND_ADDRESS` | WO | address of the first command to fetch (physical before the MMU is on, GPU virtual afterwards) |
| 0x658 | `FE_COMMAND_CONTROL` | WO | bits 15:0 `PREFETCH` (number of 64-bit words to fetch); bit 16 `ENABLE` (writing starts the FE) |
| 0x65C | `FE_DMA_STATUS` | RO | FE DMA status |
| 0x660 | `FE_DMA_DEBUG_STATE` | RO | bits 4:0 command state (0 idle, 0x11 wait-FIFO, 0x12 WAIT, 0x13 LINK, 0x14 END, 0x15 STALL, others in [GCSeries.md](GCSeries.md)); bits 9:8 DMA state; bits 11:10 fetch state; bits 13:12 request DMA state; bits 15:14 calculation state; bits 17:16 vertex request state |
| 0x664 | `FE_DMA_ADDRESS` | RO | address the FE is currently fetching from (used for hang detection) |
| 0x668 | `FE_DMA_LOW` | RO | low word of the last fetched command |
| 0x66C | `FE_DMA_HIGH` | RO | high word of the last fetched command |

### 5.5 NPU state (stream only)

These registers are written only through `LOAD_STATE`. Bit fields marked "unknown" are named in the register database without a
known meaning.

| Offset | Name | Fields and values |
|---|---|---|
| 0x10A0 | `PS_NN_INST_ADDR` | bits 31:6 = NN descriptor GPU virtual address bits 31:6 (the descriptor is 64-byte aligned); bits 4:0 = a small value (galcore always 0; Mesa 0, or an index in its experimental mode, 10.4); bit 5 not written by either. Writing it starts an NN job. Customer 0x85 cores (multi-cluster, galcore only) use another layout: bits 25:0 = address >> 6. |
| 0x10A4 | `PS_UNK10A4` | unknown; written after every job with the same small value that was added to the instruction address (0 in Mesa's default mode and in every galcore stream) |
| 0x10A8 | `PS_MULTI_CLUSTER_UNK10A8` | unknown (multi-cluster cores); not written by Mesa |
| 0x10B8 | `PS_TP_INST_ADDR` | bits 31:6 = TP descriptor address bits 31:6 (64-byte aligned); bit 0 = 1 when more TP descriptors of the same operation follow on other TP cores, 0 on the last (galcore: address masked with 0xFFFFFFC0, ORed with 1 on every core but the last). Writing it starts a TP job. Customer 0x85: bits 25:0 = address >> 6. |
| 0x3930 | `GL_NN_CONFIG` | bits 1:0 unknown; bit 2 `DISABLE_ZDPN`; bit 3 `DISABLE_SWTILING`; bit 4 `SMALL_BATCH`; bits 6:5 `DDR_BURST_SIZE` (0 = 64-byte, 2 = 256-byte kernel bursts, galcore); bit 7 unknown; bits 11:8 `NN_CORE_COUNT`, a cluster power control used by galcore only on customer 0x85 cores: 0 = all clusters on, 2 = all NN clusters off, n + 2 = n clusters on (n = 1..7); bit 12 written 0 by galcore. Mesa writes 0x10 (`SMALL_BATCH`) before every NN job, or 0 in parallel mode; galcore derives the value from the database (10.4). |
| 0x3938 | `GL_SRAM_REMAP_ADDRESS` | GPU virtual address of the window through which the VIP SRAM is addressed (galcore writes 0x00400000, the start of the range it reserves for the SRAM, before every NN and TP job; its generator points it at a buffer as large as the VIP plus AXI SRAM). Not written by Mesa (see Open gaps). |
| 0x393C | `GL_OCB_REMAP_START` | on-chip-buffer remap window start; Mesa writes 0 before every job |
| 0x3940 | `GL_OCB_REMAP_END` | on-chip-buffer remap window end; Mesa writes 0 before every job |
| 0x394C | `GL_TP_CONFIG` | unknown fields; Mesa writes 0 before every TP job |
| 0x3950 | `GL_UNK03950` | unknown meaning; galcore's generator names fields at bits 0 and 1 (written 0 before NN jobs). Bit 3 (0x8) is written before each TP job of a multi-core operation except the last core: by Mesa for pad, ReLU and absolute value, by galcore for its 3-core TP fully-connected job; 0 otherwise. It accompanies bit 0 of `PS_TP_INST_ADDR`. |
| 0x389C | `GL_SHADER_INDEX` | galcore writes 0 before every NN and TP job; Mesa does not write it |
| 0x384C | `GL_API_MODE` | 0 OpenGL, 1 OpenVG, 2 OpenCL. Mesa writes 2 once at start-up. |
| 0x0A28 | `PA_SYSTEM_MODE` | bit 0 `PROVOKING_VERTEX_LAST`; bit 4 `HALF_PIXEL_CENTER`. Mesa writes 0x11 once at start-up (copied from the vendor user-space stack); the vendor kernel's own NN and TP jobs run without it (7.5). |

### 5.6 Shared stream registers

| Offset | Name | Fields |
|---|---|---|
| 0x3800 | `GL_PIPE_SELECT` | bit 0 `PIPE` (0 = 3D, 1 = 2D). The NPU is driven on the 3D pipe. |
| 0x3804 | `GL_EVENT` | bits 4:0 `EVENT_ID`; bit 5 `FROM_FE`; bit 6 `FROM_PE`; bit 7 `FROM_BLT`; bits 12:8 `SOURCE`. Raises interrupt bit `EVENT_ID` when the selected unit reaches it. |
| 0x3808 | `GL_SEMAPHORE_TOKEN` | bits 4:0 `FROM`; bits 12:8 `TO`; bits 29:28 unknown. Recipients: FE 0x01, RA 0x05, PE 0x07, DE 0x0B, BLT 0x10. |
| 0x380C | `GL_FLUSH_CACHE` | bit 0 DEPTH; 1 COLOR; 2 TEXTURE; 3 PE2D; 4 TEXTUREVS; 5 SHADER_L1; 6 SHADER_L2; 10 UNK10; 11 UNK11; 12 DESCRIPTOR_UNK12; 13 DESCRIPTOR_UNK13; 14 UNK14 |
| 0x3810 | `GL_FLUSH_MMU` | MMUv1 only (not used on the NPUs) |
| 0x1650 | `TS_FLUSH_CACHE` | bit 0 `FLUSH`; written by the kernel in its 3D flush sequence |
| 0x140AC / 0x140B8 | `BLT_SET_COMMAND` / `BLT_ENABLE` | used by the kernel flush sequences only on cores with the BLT engine (minor-feature word 5 `BLT_ENGINE`) |

The shader and OpenCL registers used by the ST flop reset are listed with that sequence in section 16.2.

## 6. Access patterns

- MMIO registers are plain 32-bit little-endian accesses. Power registers take a read-back after each write (5.2).
- FE status registers 0x65C to 0x670 (`FE_DMA_STATUS` up to `FE_AUTO_FLUSH`) are read twice and the first value discarded: on
  some Vivante cores a single read of these registers is not consistent. The kernel does this for every core.
- The CPU never writes NPU job registers directly. Everything from section 5.5 on goes through the command stream, so it is
  ordered with the jobs around it.
- The ring buffer is shared with the running FE. A new command is added by writing it after the current end, then replacing the
  `WAIT` of the trailing `WAIT`/`LINK` pair with a `LINK` to the new commands. Write the `LINK` address word first, issue a full
  memory barrier, then write the `LINK` header word, then another barrier, so the FE never sees a `LINK` header with a stale
  address (section 10.2).
- Descriptors, coefficient buffers and lookup tables are read by the NPU through the MMU. Mesa allocates them write-combined,
  fills them with the CPU, and finishes CPU access before submitting; the kernel performs the cache maintenance that the buffer's
  caching mode requires (see [GCSeries.md](GCSeries.md)).
- Idle polling: `HI_IDLE_STATE` bits 17 (NN) and 18 (TP) report the NPU engines. The kernel's idle mask is every bit of that
  register except bit 31.

## 7. Initialization

### 7.1 Probe

1. Power up the power domain and enable the clocks `reg`, `bus`, `core`, `shader` in that order (whichever the node has).
2. If the node has a reset, wait at least 1 microsecond, deassert it, and wait at least 1 microsecond more (section 4).
3. Identify the chip (1.2) and look it up in the feature database. If `NNCoreCount` is 0 the core is a GPU, not an NPU. If the
   model reads 0, give up (`-ENXIO` in Linux).
4. If the core is model 0x8000 revision 0x6205, allocate and fill the flop-reset buffer (section 16.2).
5. Decide the security mode (5.3) before the first reset, since the reset path depends on it.
6. Reset the core (7.2). Allocate the MMU global state (safe page, page-table array, 9.2) and the 4 KiB kernel ring buffer.
7. Initialise the hardware (7.3).
8. On the first submission: set up the MMU (9.3) and start the FE idle loop (7.4).

### 7.2 Reset

Repeat the following for up to 1 second until it succeeds; if it never does, the core is dead (`-EBUSY` in Linux).

1. `PM_POWER_CONTROLS` = 0 (sync write): disable module clock gating.
2. `PM_PULSE_EATER` = 0x01590880 | bit 17 (plain write), then the same value | bit 0 (sync write): disable the pulse eater.
3. Compute `fscale` = 1 << (6 - freq_scale) (freq_scale is 0 at full speed, so fscale = 64). Write `HI_CLOCK_CONTROL` =
   `FSCALE_VAL(fscale)` | `FSCALE_CMD_LOAD`, then `HI_CLOCK_CONTROL` = `FSCALE_VAL(fscale)`.
4. Set `ISOLATE_GPU` (bit 19) in `HI_CLOCK_CONTROL`.
5. Secure mode: write `MMUv2_AHB_CONTROL` = `RESET` (bit 0). Otherwise set `SOFT_RESET` (bit 12) in `HI_CLOCK_CONTROL`.
6. Wait 10 to 20 microseconds.
7. Clear `SOFT_RESET`, then clear `ISOLATE_GPU`, each with its own write to `HI_CLOCK_CONTROL`.
8. Read `HI_IDLE_STATE`; retry if any bit of the idle mask is clear.
9. Read `HI_CLOCK_CONTROL`; retry if `IDLE_3D` (bit 16) or `IDLE_2D` (bit 17) is clear.
10. If the core has MMUv2 (minor-feature word 1 bit 28): retry if `MMUv2_CONTROL` bit 0 is still set (or `MMUv2_SEC_CONTROL`
    bit 0 in secure mode).
11. Clear `DISABLE_DEBUG_REGISTERS` (bit 11) in `HI_CLOCK_CONTROL`.

Afterwards program the clock again (step 3 with the wanted `freq_scale`, or through the clock framework on cores with dynamic
frequency scaling) and forget the MMU context and the pipe that was selected: the next submission must re-select the pipe and
reload the MMU.

### 7.3 Hardware initialisation

1. Module-level clock gating:
   - Read `PM_POWER_CONTROLS`, set bit 0, sync-write it back.
   - Read `PM_MODULE_CONTROLS` and set the "disable gating" bits that apply: SH_EU (bit 10) on model 0x8000 revision 0x7200,
     model 0x8000 revision 0x8002 and model 0x9200 revision 0x6304; bit 15 on revisions below 0x5422; always RA_HZ (bit 17) and
     RA_EZ (bit 16). The other GPU-specific cases are in [GCSeries.md](GCSeries.md); for the three NPUs of the kernel table
     none of them applies (PA gating is only disabled when minor-feature word 3 lacks `BUG_FIXES12`, bit 15, which all three
     have; the PE, TX and SE/RA cases name other models). Sync-write the register.
   - `PM_POWER_CONTROLS` bit 1 (disable stall gating) is set only on revisions 0x4301 and 0x4302, not on the NPUs.
2. `HI_AXI_CONFIG` = `AWCACHE(2)` | `ARCACHE(2)` (0x2200): "cacheable, no allocate" bus attributes.
3. Secure mode only: set `NONSEC_ACCESS` (bit 1) in `MMUv2_AHB_CONTROL`.
4. Pulse eater: start from 0x01590880; on cores with revision > 0x5420 and a 3D pipe (all the NPUs listed), read the register
   instead and set bit 18 (disable internal DFS). Sync-write the result.
5. `HI_INTR_ENBL` = 0xFFFFFFFF.

galcore's initialisation differs for the NPUs in these points (galcore `gckHARDWARE_InitializeHardware`); Linux does none of them:

- `PM_MODULE_CONTROLS` bit 22 is set as well (5.2).
- Pulse eater (step 4, same condition: revision > 0x5420 with a 3D pipe): galcore reads the register, clears bit 16, sets bit 17,
  and sets bit 18 only when built with dynamic frequency scaling (`gcdDVFS`, 0 by default in `gc_hal_options.h`), then writes
  it without a read-back. Linux sets bit 18 and leaves 16 and 17 as read.
- Register 0x090 bit 6: cleared once when the driver starts (`gckHARDWARE_Construct`; set instead on DEC300-compression
  builds with AHB access, not an NPU case), then set at every initialisation on NN
  cores whose database entry has `HI_DEFAULT_ENABLE_REORDER_FIX` = 1 and either `HI_REORDER_FIX` = 0 or no AXI SRAM configured by
  the platform (galcore tests the AXI SRAM size the platform code passes in, not the database value). Every NPU entry of
  [VipNpu.Chips.md](VipNpu.Chips.md) has `HI_DEFAULT_ENABLE_REORDER_FIX` = 1, and only C6 has `HI_REORDER_FIX` = 0, so the bit is
  set on all of them unless the platform declares AXI SRAM (and always on C6). The meaning of the bit is not stated.
- On model 0x8000 revision 0x8002 (and 0x7000 revisions 0x6203, 0x6204, 0x6214) when the platform asks for a shader clock
  divider other than 64: read `PM_PULSE_EATER` (0x10C), set bits 7:1 = that divider, bit 16 = 0, bit 17 = 1, and write it twice,
  first with bit 0 = 1, then with bit 0 = 0. (galcore's names: bits 7:1 shader clock scale, bit 0 load strobe.)
- After the interrupt enable, galcore runs its "flop reset" jobs on the cores that need them (16.3), waiting for idle after
  each.

The FE wait time used in the idle loop is `fe_waitcycles` = clamp(core clock rate in Hz >> (15 - freq_scale), 200, 0xFFFF),
which gives about 30 microseconds of polling latency; 200 when the clock rate is unknown.

### 7.4 Starting the FE

1. Configure the MMU through a one-shot command buffer (section 9.3) executed from its physical address, wait for idle (up to
   100 ms), then enable the MMU.
2. Build the ring: if the flop reset applies, put its commands first (section 16.2); then a `WAIT` with `fe_waitcycles` and a
   `LINK` (prefetch 2) back to that `WAIT`.
3. Write `FE_COMMAND_ADDRESS` = GPU virtual address of the ring start, then `FE_COMMAND_CONTROL` = `ENABLE` | prefetch, where
   prefetch is the length of the initial commands in 64-bit words. In secure mode also write `MMUv2_SEC_COMMAND_CONTROL` with the
   same prefetch and `ENABLE`.

The FE now loops on the `WAIT`/`LINK` pair until the ring is extended.

### 7.5 First NPU submission

Before the first job, Mesa submits a short stream once: eight zero words, `PA_SYSTEM_MODE` = 0x11, `GL_API_MODE` = 2 (OpenCL),
two zero words. A zero word is an opcode-0 command, kept only to match the vendor driver's streams (10.1).

The same pair of writes (`PA_SYSTEM_MODE` = 0x11, `GL_API_MODE` = 2) opens galcore's PPU initialisation stream, which launches a
shader program (galcore `_InitializePPU`); its PPU flop-reset stream writes `GL_API_MODE` = 2 alone. The NN and TP jobs galcore
runs on the i.MX 8M Plus write neither register ([VipNpu.VendorReference.md](VipNpu.VendorReference.md)), so the two writes are
needed for shader (OpenCL-style) work and not for NN and TP descriptors. Keeping them is harmless; a driver that only issues NN
and TP jobs may leave them out.

## 8. Firmware

None. The NPU has no microcontroller and loads no firmware; the NN and TP engines are configured entirely by descriptors.

## 9. Memory management

### 9.1 Address space

The NPU sees a 32-bit GPU virtual address space translated by MMUv2. The kernel maps buffers from 4 KiB upwards and reserves the
range below 4 MiB for its own mappings (ring buffer, flop-reset buffer); user space can pin its buffers ("softpin") anywhere at or
above `ETNAVIV_PARAM_SOFTPIN_START_ADDR`, which is 4 MiB with MMUv2. Every address in a descriptor and in the command stream is a
GPU virtual address. Alignment requirements:

| Object | Alignment |
|---|---|
| NN coefficient buffer | 64 bytes (the descriptor stores the address >> 6) |
| NN and TP descriptors | 64 bytes: the instruction-address registers hold address bits 31:6 (galcore, 5.5); Mesa uses page-aligned buffers, galcore 64-byte aligned ones with the TP descriptors of one operation 128 bytes apart |
| Input and output images | none required by the descriptor fields (byte addresses); Mesa uses offsets inside a page-aligned buffer, for example after a concatenation |
| TP lookup table / TP kernel | none stated; Mesa uses a page-aligned buffer, galcore places per-core TP kernels 0x140 bytes apart in a 64-byte-aligned buffer, so 64 bytes is enough |
| VIP SRAM window | galcore reserves [4 MiB, 4 MiB + `VIP_SRAM_SIZE`) of the GPU address space for it and keeps buffers out of that range (3, 5.5). Mesa and Linux never program the window, and nothing in them keeps buffers out of that range. |
| Circular-buffer fields | 64 bytes (stored >> 6) |

### 9.2 MMUv2 page tables

Summary of the format (details and the MMUv1 alternative are in [GCSeries.md](GCSeries.md)):

- Two levels, 4 KiB pages. Virtual address bits 31:22 index the master TLB (MTLB, 1024 entries of 32 bits); bits 21:12 index a
  slave TLB (STLB, 1024 entries of 32 bits, 4 KiB per table); bits 11:0 are the page offset.
- MTLB entry: STLB physical address (4 KiB aligned) | bit 0 `PRESENT`. Unused entries hold 0x2 (`EXCEPTION`).
- STLB entry (PTE): page physical address bits 31:12 in bits 31:12; physical address bits 39:32 in bits 11:4; bit 2
  `WRITEABLE`; bit 1 `EXCEPTION`; bit 0 `PRESENT`. Unused entries hold 0x2.
- Safe page: a 4 KiB page the MMU redirects faulting accesses to; the kernel fills it with 0xDEAD55AA.
- Secure mode uses a page-table array (PTA): 4 KiB of 64-bit entries (512 address spaces), entry n = MTLB physical address |
  `MODE4_K` (0); the stream selects one with `MMUv2_PTA_CONFIG`. The kernel allocates the safe page and the PTA once per
  device, before the first hardware init, and keeps them for the life of the driver (they survive resets and runtime suspend,
  as they are in system memory).

### 9.3 Loading the MMU

Secure mode (the three NPUs of the kernel table, see 5.3):

1. If `MMUv2_SEC_CONTROL` bit 0 is already set, the MMU state is still loaded; skip.
2. Write `MMUv2_PTA_ADDRESS_LOW` / `MMUv2_PTA_ADDRESS_HIGH` = physical address of the page-table array, then
   `MMUv2_PTA_CONTROL` = 1.
3. Write the safe page: bits 31:0 to `MMUv2_NONSEC_SAFE_ADDR_LOW` and to `MMUv2_SEC_SAFE_ADDR_LOW`, bits 39:32 to both fields of
   `MMUv2_SAFE_ADDRESS_CONFIG`.
4. Store MTLB physical address | `MODE4_K` in the PTA entry of this address space.
5. Run a one-shot command buffer `LOAD_STATE MMUv2_PTA_CONFIG` = entry index, `END` from its physical address (7.4 step 3), wait
   for idle (up to 100 ms), then write `MMUv2_SEC_CONTROL` = 1.

Non-secure mode (cores without both security bits):

1. If `MMUv2_CONTROL` bit 0 is already set, the MMU state is still loaded; skip.
2. Build a one-shot command buffer: `LOAD_STATE GL_PIPE_SELECT` = 0 (3D); `LOAD_STATE MMUv2_CONFIGURATION` = MTLB physical
   address | `MODE4_K`; `LOAD_STATE MMUv2_SAFE_ADDRESS` = safe-page physical address; semaphore and stall FE to PE; repeat the
   same steps with `GL_PIPE_SELECT` = 1 on cores with a 2D pipe; `END`.
3. Start the FE on its physical address, wait until idle (100 ms), then write `MMUv2_CONTROL` = 1.

In both modes the kernel relies on the "already set" test of step 1 to decide whether a reset, a runtime suspend (reset line
asserted or power domain off, 15.2) or a hang recovery lost the MMU state. No source states that a soft reset clears the control
bit; galcore sidesteps the question by programming the MMU again in every hardware initialisation (`gckHARDWARE_SetMMU` called from
`gckHARDWARE_InitializeHardware`). A driver that cannot test the bit should do the same: reload after every reset.
The bit's behaviour is in Open gaps, "Needs a hardware test".

TLB flush and address-space switch, from the command stream: in secure mode, when the address space changes, first
`LOAD_STATE MMUv2_PTA_CONFIG` = new index; then `LOAD_STATE MMUv2_CONFIGURATION` = `MODE_MASK` | `FLUSH` (0x18), ORed in non-secure
mode with the MTLB address; then a semaphore and stall FE to PE. The kernel adds this before a job whenever the address space or
its mappings changed.

### 9.4 Buffers an NPU job uses

| Buffer | Contents | Access by the NPU |
|---|---|---|
| NN descriptor | 136 bytes, [VipNpu.Descriptors.md](VipNpu.Descriptors.md) section 1 | read |
| Coefficient buffer | weights, biases and offsets, sections 11.5 and 11.6 | read |
| TP descriptor | 124 bytes, [VipNpu.Descriptors.md](VipNpu.Descriptors.md) section 2; one per TP core used | read |
| TP lookup table | 1024 (or 1040) 32-bit words, section 11.8 | read |
| Input image(s) | 8-bit planar image; for an addition both inputs back to back | read |
| Output image | 8-bit planar image | write |

Mesa allocates every buffer zero-filled and write-combined. It keeps all intermediate tensors of a graph in buffers it shares
between operations: concatenation and split are not hardware operations but offsets into one buffer.

## 10. Command submission

### 10.1 Command encoding

Commands are sequences of 32-bit little-endian words, aligned to 64 bits: a command with an odd number of words is followed by
one padding word. Opcode in bits 31:27.

| Opcode | Command | Header word | Following words |
|---|---|---|---|
| 0x01 | `LOAD_STATE` | 0x08000000 \| bit 26 `FIXP` \| bits 25:16 `COUNT` (1..1023, and 0 = 1024: galcore's context builder writes runs of 1024 states with the 10-bit field wrapped to 0 and places the next command after 1024 data words) \| bits 15:0 register offset >> 2 | `COUNT` values for consecutive registers, then padding to 64 bits |
| 0x02 | `END` | 0x10000000 \| bit 8 event enable \| bits 4:0 event ID | one padding word |
| 0x03 | `NOP` | 0x18000000 | one padding word |
| 0x07 | `WAIT` | 0x38000000 \| bits 15:0 delay in cycles | one padding word |
| 0x08 | `LINK` | 0x40000000 \| bits 15:0 prefetch (64-bit words to fetch at the target) | target GPU address |
| 0x09 | `STALL` | 0x48000000 | token: bits 4:0 `FROM`, bits 12:8 `TO` (same recipients as `GL_SEMAPHORE_TOKEN`), bits 29:28 unknown (0) |
| 0x0A | `CALL` | 0x50000000 \| prefetch | target address, return address (see [GCSeries.md](GCSeries.md)) |
| 0x0B | `RETURN` | 0x58000000 | padding |
| 0x0D | `CHIP_SELECT` | 0x68000000 \| chip mask | padding |
| 0x0F | `WAIT_FENCE` | 0x78000000 | see [GCSeries.md](GCSeries.md) |
| 0x13 | `SNAP_PAGES` | 0x98000000 | see [GCSeries.md](GCSeries.md) |

Drawing opcodes (0x04, 0x05, 0x06, 0x0C, 0x10) are not used on an NPU. An all-zero word decodes as opcode 0. Mesa emits runs
of zero words as filler (sections 7.5 and 10.3), copied from captures of the vendor user-space stack, and runs on the tested
chips with them; galcore itself fills unused space with `NOP` (0x18000000) instead. No source defines opcode 0, so a new driver
should pad with `NOP` and can drop Mesa's zero words.

A "semaphore and stall FE to PE" is the pair `LOAD_STATE GL_SEMAPHORE_TOKEN` = `FROM(1) | TO(7)` (0x0701) followed by
`STALL` with token 0x0701. It makes the FE wait until the pixel engine has finished everything before it.

### 10.2 The ring (kernel side)

The kernel owns one 4 KiB ring per core and links user command buffers into it:

1. The ring ends with `WAIT` + `LINK` to that `WAIT` (16 bytes, `LINK` prefetch 2). The FE spins there.
2. To run a user buffer:
   - Reserve space at the end of the ring (if the block does not fit before the end of the 4 KiB, start it at offset 0).
   - If the address space changed, its mappings changed since the last flush, or the pipe changes, first emit a block of:
     in secure mode and only when the address space itself changed, `LOAD_STATE MMUv2_PTA_CONFIG` = the new PTA index; when
     an MMU flush is needed, `LOAD_STATE MMUv2_CONFIGURATION` = 0x18 (ORed with the MTLB address in non-secure mode) and a
     semaphore and stall FE to PE; if the pipe changes, a pipe switch (`GL_FLUSH_CACHE` for the old pipe: 3D uses DEPTH | COLOR
     (0x3), 2D uses PE2D (0x8), nothing when no pipe was selected yet; semaphore and stall FE to PE; `LOAD_STATE
     GL_PIPE_SELECT`); then a `LINK` to the user buffer with prefetch = its size in 64-bit words.
   - Append to the user buffer itself (it must have 8 spare bytes) a `LINK` back to a "return" block in the ring.
   - The return block: `LOAD_STATE GL_FLUSH_CACHE` = DEPTH | COLOR | SHADER_L1 (0x23); `LOAD_STATE TS_FLUSH_CACHE` = 1; on BLT
     cores `BLT_ENABLE` = 1, `BLT_SET_COMMAND` = 1, `BLT_ENABLE` = 0; semaphore and stall FE to PE; on BLT cores the same
     semaphore/stall from FE to BLT wrapped in `BLT_ENABLE` 1/0; `LOAD_STATE GL_EVENT` = event ID | `FROM_PE` (0x40); `WAIT`;
     `LINK` back to that `WAIT`.
   - Finally replace the old `WAIT` with a `LINK` to the first new command (address word, barrier, header word, barrier); its
     prefetch is the length of that block in 64-bit words (the maintenance block, or the user buffer when there is none).
3. Completion: the `GL_EVENT` write raises interrupt bit "event ID" (section 14). The kernel has 30 event IDs (0..29).
4. Sync points (used for performance-counter sampling): a block `LOAD_STATE GL_EVENT` = ID | `FROM_PE`, `END`, `WAIT`, `LINK`
   to that `WAIT`, linked in the same way. The FE stops at the `END`; after the event interrupt the kernel reads
   `FE_DMA_ADDRESS`, samples the counters, frees the event and restarts the FE (7.4 step 3) at that address + 2 with prefetch
   2. After the FE has executed an `END`, `FE_DMA_ADDRESS` reads the address of the `END` + 8, which is the following
   `WAIT` (galcore's idle test compares the register with "last `END` + 8", `gckHARDWARE_GetIdle`). Restart the FE at exactly
   that address. Linux adds 2 more bytes; commands are 64-bit aligned, so the two only agree if the FE ignores address bits
   2:0, which no source states. Use the aligned address.
5. Stopping: replace the final `WAIT` with `END`, or, when a pipe has been used, with a `LINK` to a flush block. For the 3D pipe
   (which the NPU uses) the block is: semaphore and stall FE to PE; on BLT cores `BLT_ENABLE` = 1, semaphore and stall FE to
   BLT, `BLT_ENABLE` = 0; `GL_FLUSH_CACHE` = DEPTH | COLOR | TEXTURE | TEXTUREVS | SHADER_L2 (0x57); `TS_FLUSH_CACHE` = 1 (and the
   BLT flush triple on BLT cores); semaphore and stall FE to PE; the BLT semaphore and stall again on BLT cores; `END`. For the
   2D pipe the flush value is PE2D (0x8) and there is no TS flush.

### 10.3 Stream for one inference (Mesa)

1. Eight zero words.
2. For every operation, in graph order:
   - NN operation: the five writes of 10.4.
   - TP operation: for each TP descriptor of the operation (one per TP core used) the five writes of 10.4, then
     `PS_UNK10A4` = 0.
3. Epilogue: `GL_FLUSH_CACHE` = DEPTH | COLOR | SHADER_L1 | UNK10 | UNK11 (0xC23), written twice; then two zero words. (In the
   experimental parallel mode the value is DEPTH | COLOR | UNK10, 0x403.)
4. Submit the stream with every buffer listed: descriptors, coefficient buffers and lookup tables as read, the input buffer as
   read and the output buffer as write, so the kernel orders the job against CPU access and other jobs.

The kernel adds the cache flush, event and return link (10.2). The operation's output is complete when the event fires.

### 10.4 Starting one job

NN job:

| # | Register | Value |
|---|---|---|
| 1 | `GL_OCB_REMAP_START` (0x393C) | 0 |
| 2 | `GL_OCB_REMAP_END` (0x3940) | 0 |
| 3 | `GL_NN_CONFIG` (0x3930) | 0x10 (`SMALL_BATCH`, `NN_CORE_COUNT` 0 = all cores) |
| 4 | `PS_NN_INST_ADDR` (0x10A0) | NN descriptor address + 0 |
| 5 | `PS_UNK10A4` (0x10A4) | 0 |

TP job, for core j of an operation that uses `n` descriptors (`n` = 1 when it uses one TP core):

| # | Register | Value |
|---|---|---|
| 1 | `GL_OCB_REMAP_START` | 0 |
| 2 | `GL_OCB_REMAP_END` | 0 |
| 3 | `GL_TP_CONFIG` (0x394C) | 0 |
| 4 | `GL_UNK03950` (0x3950) | 0x8 if `n` > 1, the operation is pad, ReLU or absolute value, and j < (TP core count - 1); else 0 |
| 5 | `PS_TP_INST_ADDR` (0x10B8) | TP descriptor address + 1 if `n` > 1 and j < (TP core count - 1); + 0 otherwise |

After the last TP descriptor of the operation: `PS_UNK10A4` = 0.

Notes:

- The value added to the TP instruction address is a flag in bit 0: 1 when more TP jobs of the same operation follow, 0 on the
  last (galcore sets it on every descriptor but the last of its 3-core job, together with `GL_UNK03950` = 8). Mesa compares j
  with the chip's TP core count, not with `n`, so when an operation uses more than one but fewer than all TP cores, its last
  descriptor also gets +1 and `GL_UNK03950` = 8. By the vendor's pattern (flag on all but the last descriptor) that marks the last one wrongly; use j < n - 1. The vendor
  stream only shows the case n = TP core count, where both rules agree.
- galcore's own NN and TP job streams (i.MX 8M Plus, [VipNpu.VendorReference.md](VipNpu.VendorReference.md)) also write
  `GL_SRAM_REMAP_ADDRESS` = SRAM window base (twice in a row before the NN job and before the first TP descriptor, once before
  each later TP descriptor), `GL_UNK03950` = 0 before the NN job, and `GL_SHADER_INDEX` = 0, and use `GL_NN_CONFIG` = 0x40 (the
  TP stream does not write `GL_NN_CONFIG`). The vendor's rule for `GL_NN_CONFIG` (galcore descriptor generator,
  `_InitializeUSC_NNCmdBuffer`): `DISABLE_ZDPN` unless `NN_ZDP3` or `NN_ZDP6`; `DISABLE_SWTILING` unless `NN_STRIDE_SUPPORT`;
  `SMALL_BATCH` unless both `NN_SMALLBATCH_PHASE1` and `NN_COMMAND_KERNEL_REQUEST_CONFICT_FIX` are set (and never on model
  0x8000 revision 0x7120 with customer 0x80 or 0x92); `DDR_BURST_SIZE` = 2 for a 256-byte `DDR_KERNEL_BURST_SIZE`, 0 for 64. It
  gives:

  | Chip | `DISABLE_ZDPN` | `DISABLE_SWTILING` | `SMALL_BATCH` | `DDR_BURST_SIZE` | Value | Mesa |
  |---|---|---|---|---|---|---|
  | 0x8000/0x7120/0x88 (A311D): ZDP3, stride support, `NN_SMALLBATCH_PHASE1` = 0, 64-byte bursts | 0 | 0 | 1 | 0 | 0x10 | 0x10 |
  | 0x8000/0x8002/0x9F (i.MX 8M Plus): ZDP3, stride support, `NN_SMALLBATCH_PHASE1` = 0, 256-byte bursts | 0 | 0 | 1 | 2 | 0x50 | 0x10 |
  | 0x9000/0x9003 (A523, C19): ZDP3, stride support, `NN_SMALLBATCH_PHASE1` = 1 and `NN_COMMAND_KERNEL_REQUEST_CONFICT_FIX` = 1, 256-byte bursts | 0 | 0 | 0 | 2 | 0x40 | 0x10 |

  The stored i.MX 8M Plus job writes 0x40, not the 0x50 the generator's rule gives, so the vendor itself treats `SMALL_BATCH` as a
  tuning choice on that chip; Mesa's 0x10 also works there. `DDR_BURST_SIZE` is the value with a visible bus effect: use the
  database's `DDR_KERNEL_BURST_SIZE`.
- Mesa's experimental "parallel" mode (a debug option it marks as not safe) writes `GL_NN_CONFIG` = 0, adds (operation index + 1)
  to the instruction addresses (0x1F instead of 1 for a TP job that is not the last), writes the same index + 1 to `PS_UNK10A4`,
  and leaves `UNK11` and `SHADER_L1` out of the final flush. The operation index is a counter that keeps growing across
  inferences, so it soon exceeds 5 bits; the meaning of these values is unknown.
- `LOAD_STATE` of a register that holds an address is patched by the kernel only on MMUv1. With MMUv2 user space writes final
  GPU virtual addresses (softpin) or the kernel applies relocations given in the submit (section 17).

### 10.5 Synchronisation

Within one stream, jobs run in order and each job's output is visible to the next. Mesa sets `nn_layer_flush` = 1 in every NN
descriptor and `no_flush` = 0 (except on v8, see the descriptor table) and, on a multi-core TP operation, `no_flush` = 1 on all
descriptors but the last. There is no other synchronisation inside the stream. Across submissions the kernel serialises jobs on
the ring and signals a fence through the event interrupt.

## 11. Rendering and compute state

### 11.1 Operations

| Operation | Engine | Notes |
|---|---|---|
| 2-D convolution | NN | kernel up to 15x15 (11x11 on cores whose `NN_KERNEL_X_SIZE` is 11), stride 1; stride 2 through first-pixel pooling or a TP reshuffle; padding through the input offsets; bias required; per-tensor quantisation |
| Depthwise convolution | NN | v7: expanded to a full convolution with zero-point weights off the diagonal; v8: native (`depthwise` = 1) with reordered weights |
| Pointwise (1x1) convolution | NN | with one input channel it is padded to a 2x2 kernel whose other three weights are the zero point |
| Fully connected | NN | as a convolution whose input is reshaped (11.4) |
| Addition, subtraction | NN | as a convolution with two input channels per output channel (11.4) |
| Transpose NHWC to planar and back | TP | used at graph inputs and outputs |
| Space-to-depth reshuffle | TP | input of a stride-2 convolution |
| Pad | TP | up to 3 elements per side in Mesa; any axis |
| ReLU, absolute value, logistic | TP | piecewise-linear lookup table |
| Concatenation, split | none | offsets into one buffer, channel axis only |

Mesa rejects operations outside these limits: dilation other than 1, transposes other than the two layout permutations, fully
connected layers with 1280 or more input channels, and convolutions whose activation does not cover the full 8-bit output range.
These are limits of Mesa's lowering, not necessarily of the hardware.

### 11.2 Image layout and the NN descriptor sizes

For a convolution with TensorFlow Lite shapes input `[1, H, W, C]`, output `[1, H', W', C']` and weights `[C', KH, KW, C]`, after
the lowering steps of 11.4:

| Descriptor field | Value |
|---|---|
| `in_image_x_size`, `in_image_x_stride` | W |
| `in_image_y_size`, `in_image_y_stride` | H |
| `kernel_z_size` | C (bits 13:0; bits 19:14 in `kernel_z_size2`) |
| `out_image_x_size`, `out_image_x_stride` | W' (doubled when first-pixel pooling is on) |
| `out_image_y_size`, `out_image_y_stride` | H' (doubled when first-pixel pooling is on) |
| `out_image_z_size` | C' |
| `kernel_xy_size` | KH (the kernel extent along the weight tensor's second axis) |
| `kernel_y_size` | KW |
| `in_image_address`, `out_image_address` | GPU virtual addresses of the planar images |
| `in_image_border_const` | input zero point |
| `coef_zero_point`, `out_zero_point` | weight and output zero points |
| `relu` | 1 when the activation is ReLU |
| `rounding_mode` | 1 |
| `nn_layer_flush` | 1 |
| circular-buffer sizes / ends | 0 / 0x3FFFFFF (no circular buffer) |

Mesa only produces square kernels and writes these two kernel extents in the order shown; non-square kernels are untested.

Padding ("same" padding) is expressed through the input offsets, signed 4-bit values split into `in_image_x_offset` (bits 2:0)
and `in_image_x_offset_bit_3` (and the same for Y). Mesa uses:

| Case | Offset (X and Y) |
|---|---|
| no padding | 0 |
| stride 1, kernel 3 or 4 | -1 (0x7 + bit 3) |
| stride 1, kernel 5 or more | -2 (0x6 + bit 3) |
| stride 2, kernel > 2, kernel <= input width, and (input width < 5, or depthwise with kernel 5 or input width 5) | -1 if (input width <= 5 and kernel < 5) or (input width > 5 and kernel >= 5), else -2 |

All cases apply only to "same" padding. "Kernel" is the value written to `kernel_xy_size` and "input width" the value written
to `in_image_x_size`, both after lowering (11.4); the stride is the convolution's original stride. After a space-to-depth
lowering the kernel has shrunk to ceil(K / 2), so the stride-2 row normally only matches convolutions that use first-pixel
pooling.

On NN v8 the same cases also set descriptor word 18 bits 29 and 30 (which Mesa names `unused7_2` and `unused7_3`). They are
bit 4 of the X and Y input offsets (galcore's descriptor generator writes "offset >> 4" into exactly these bits), so on cores
with `NN_INIMAGE_OFFSET_BITS` = 5 (the i.MX 8M Plus and all later entries) the offset is a 5-bit two's-complement value: bits 2:0
in word 2, bit 3 in word 4, bit 4 in word 18. -1 is 0x1F and -2 is 0x1E, which is why Mesa sets bits 3 and 4 together. On cores
with 4-bit offsets (the A311D) bit 4 is not written. Word 18 bit 31 is not part of the offset: it is bit 3 of the kernel data
type (11.11).

### 11.3 Requantisation

A model of what the NN core computes for every output element, inferred from the parameters (no source documents the
datapath; the vendor's reference job in [VipNpu.VendorReference.md](VipNpu.VendorReference.md) section 2 is a test case for it): acc = bias
+ Σ (w - coef_zp) x in' over the kernel window, with in' = in on v7 and in' = in - 128 on v8, where the bias the hardware
receives already contains the input zero-point correction (11.5 and 11.6; the two corrections differ exactly by that 128);
then out = clamp(round(acc x M x 2^-S) + out_zp, 0, 255), with the rounding selected by
`rounding_mode` (Mesa: 1). M and S come from the real-valued scale

    scale = in_scale x weight_scale / out_scale

Let `bits` be the IEEE-754 single-precision encoding of `scale` and `e` = bits 30:23 (the biased exponent).

| Quantity | NN v7 | NN v8 without `NN_FLOAT_POST_MULT` | with `NN_FLOAT_POST_MULT` |
|---|---|---|---|
| shift S | (126 - e) + 16 | (126 - e) + 1 | e & 0x7F |
| multiplier | 15 bits: float bits 22:8 | 23 bits: float bits 22:0 | 23 bits: float bits 22:0 |

The shift is 7 bits: bits 4:0 go in `post_shift` (word 2) and bits 6:5 in `post_shift_bit_5_6` (word 15). The multiplier is
spread over four fields: multiplier bit 0 in `post_multiplier` (word 2 bit 26), bits 6:1 in `post_multiplier_1_to_6` (word 15),
bits 14:7 in `post_multiplier_7_to_14` (word 17) and, on v8, bits 22:15 in `post_multiplier_15_to_22` (word 22). On v7 the
multiplier is the 15 bits 22:8 of the float, so its bit 0 is float bit 8. Only `per_channel_post_mul` = 0 is used: per-channel
weight scales are not supported, and Mesa requantises such weights to one scale and zero point (with loss of accuracy).

### 11.4 Lowering to what the NN core accepts

The NN core has no stride and no native depthwise support on v7. A driver lowers operations as follows (Mesa's method; any
equivalent method works):

1. **Weight order.** The coefficient formats walk each kernel as [input channel z][a][b], where a runs over the extent written to
   `kernel_xy_size` (TensorFlow Lite KH) and b over the extent written to `kernel_y_size` (KW), b fastest. The TensorFlow Lite
   order is [output][KH][KW][input], so move the input channel in front (for every convolution with more than one input
   channel). Signed weights are handled with the +128 shift described in 11.5 and 11.6.
2. **Pointwise with one input channel**: make the kernel 2x2, the real weight first and the zero point in the other three.
3. **Depthwise, v7**: when there is more than one output channel or the stride is greater than 1, expand to a full convolution:
   output channel c gets the original weights of channel c at input channel c and the weight zero point everywhere else.
4. **Depthwise, v8**: keep it depthwise (descriptor `depthwise` = 1, `kernel_z_size` counts the input channels) and reorder the
   weights from [KH x KW][C] to [C][KH x KW] (only when there is more than one output channel). Quirk: when the model's
   weights are quantised per channel, Mesa sets the input channel count, and so `kernel_z_size`, to 1 for a v8 depthwise
   convolution; with per-tensor weights it stays C. No other source shows a depthwise descriptor, so which value the hardware
   expects is open (Open gaps, "Needs a hardware test"); C is the value consistent with the field's meaning.
5. **Stride 2**: either
   - first-pixel pooling: run the convolution at stride 1 over the whole image, set `pooling` = 3 (first pixel) and
     `pooling_xy_size` = 0, and double the output X and Y sizes in the descriptor; the core keeps one pixel of each 2x2 block.
     Mesa uses this for depthwise convolutions, for pointwise convolutions on v7, and on v8 for pointwise convolutions with
     input width >= 3 and more than one channel or with padding ("width" here is TensorFlow Lite dimension 1, H). Exception on
     v7: Mesa inserts the TP reshuffle in front of a strided depthwise convolution whose dimension 1 is 3 to 5, and its NN
     lowering turns first-pixel pooling off (and lowers to space-to-depth weights) for a depthwise convolution with more than one
     output channel or stride > 1 whose dimension 1 is 3 to 7. For 6 and 7 the two rules disagree (no reshuffle, but
     space-to-depth weights). Space-to-depth weights only compute the right result on a reshuffled input, so the consistent
     choice is to use the reshuffle for the whole 3 to 7 range (Open gaps); or
   - space-to-depth (see "Take it in your stride", arXiv 1712.02502): a TP reshuffle (11.7) turns the input of size W x H x C
     into ceil(W/2) x ceil(H/2) x 4C (plus KW/2 and KH/2 extra rows and columns with "same" padding), and the weights become
     ceil(KW/2) x ceil(KH/2) x 4C: for every input channel z, the four new channels 4z+0..4z+3 hold the weights at kernel
     positions (2x, 2y), (2x, 2y+1), (2x+1, 2y), (2x+1, 2y+1), with the zero point where the position falls outside the kernel.
6. **Fully connected** with N inputs: choose X = the largest divisor of N not greater than 15, Y = the largest divisor of N / X
   not greater than 15, Z = N / (X x Y). The input is an X x Y x Z image, the kernel is X x Y x Z (`kernel_xy_size` = X,
   `kernel_y_size` = Y), the output is 1 x 1 x outputs. Do not swap X and Y for fully connected layers.
7. **Addition, v7**: the two inputs lie back to back in one buffer. Choose a width w: 128, 64 or 32 if it divides the plane size
   W x H, else the largest divisor of W x H below 64. The input becomes w x (W x H x C / w) with 2 channels (the two operands),
   the output w x (W x H x C' / w) with 1 channel, kernel 2x2 with eight weight bytes all zero except the first, weight zero
   point 0, `kernels_per_core` derived from one output channel. With s1, s2 the input scales and z1, z2 the zero points:
   - weight_scale = max(s2 / s1, 1) / 255;
   - addition_offset = round((s2 / s1) / weight_scale), stored in the coefficient stream in place of the output offset (11.5);
   - first weight = round(1 / weight_scale);
   - bias = round((z1 - z2) x s2 / (weight_scale x s1)) - addition_offset x z1 (z1 belonging to the first input).
8. **Addition and subtraction, v8**: the two inputs lie back to back; the operation becomes a convolution with a 1-wide kernel
   whose input channels are the planes of both operands. With TensorFlow Lite input `[1, H, W, C]` (Mesa calls H the width)
   Mesa picks the first case that applies (sizes are in Mesa's width/height terms before the descriptor's X/Y swap of 11.2):

   | Case | Input width x height x channels | Output width x height x channels | Kernel (width x height) |
   |---|---|---|---|
   | H even and W x C <= 8191 | 4 x (W x C) x (H / 2) | 1 x (W' x C') x H' | 1 x 4 |
   | C a multiple of 3 and H x W <= 8191 | 3 x (H x W) x (2C / 3) | 1 x (H' x W') x C' | 1 x 3 |
   | otherwise | H x W x 2C | H x W x C | 1 x 1 |

   Weights: let n = (kernel size) x (input channels) be the size of one kernel and OC the output channels. In the flattened
   weight tensor (index i = oc x n + j, layout [OC][kernel width][kernel height][IC] before the transpose of step 1), entry
   i gets the first weight when i mod (n + 1) = 0, the second weight when i mod (n + 1) = OC, and the weight zero point wzp
   otherwise. In the third case this means output channel c reads input channel c with the first weight and input channel
   c + C with the second. With m = s2 / s1 (negated for subtraction): quantise the pair (lo, hi) = (min(m, 1), max(m, 1)) as
   ws = (hi - min(lo, 0)) / 255 and wzp = round(-lo / ws) taken modulo 256; first weight = round(1 / ws) + wzp, second weight
   = round(m / ws) (Mesa adds no zero point to it). Bias of every output channel = (z1 - z2) x round(s2 / (s1 x ws)) (with
   s2 / (s1 x ws) negated for subtraction). Only the third case is easy to see as correct; the first two follow Mesa exactly
   and are what the tested models exercise; no source explains them (Open gaps).

### 11.5 NN v7 coefficient format

The buffer starts with a header of align64(4 x NN core count) bytes: 32-bit word c holds the size in bytes of core c's stream,
rounded up to 64. Words for unused cores are 0. The core streams follow one another, each starting on a 64-byte boundary.

Cores used: u = min(output channels, NN core count); kernels per core k = ceil(OC / u); superblocks S from the tiling (11.9);
kernels in a superblock: ceil(k / S), the last superblock holding the rest.

Each core stream is a little-endian bit stream: values are appended starting at bit 0 of the first 32-bit word, a value never
needs alignment, and the stream ends with zero bits up to a 32-bit boundary.

| Order | Field | Bits |
|---|---|---|
| 1 | `zrl_bits` (z), the run-length field width used in this stream, 0..`NN_ZRL_BITS` | 8 |
| 2 | kernels per core k | 16 |
| 3 | for each superblock, the coded kernels (below) | variable |

**Zero-run-length code.** Each weight byte goes through a coder. With z = 0 every byte is written as 8 bits. With z > 0 the
stream is a sequence of records `(run: z bits, value: 8 bits)`, and a record stands for `run` copies of the weight zero point
followed by `value`. The coder keeps a count of pending zero-point bytes: a zero-point byte increments it; any other byte writes
the record (count, byte) and resets the count; when the count reaches 2^z - 1 the next byte, whatever it is, is written as the
record (2^z - 1, byte). Before any 32-bit field is written into the stream (the bias and the output offset below) and at the end
of the stream, pending zero points are flushed as the record (count - 1, zero point), which decodes to the same count of zero
points. Mesa tries z from `NN_ZRL_BITS` down to 0 and keeps the smallest result (stopping when it grows); it uses z = 0 for
additions and pointwise convolutions.

**Kernel order** (output channel `oc` of core c, kernel i of superblock s): oc = c x kis + i + s x ceil(k / S) x u, where kis is
the number of kernels in superblock s. The weights of each kernel are written in one of three orders:

1. Pointwise with more than 8 output channels ("core 6" layout): blocks of up to 6 input channels. For each block, for each
   kernel of the superblock: block 0 writes the first weight, the bias (32 bits), then the other weights of the block; later
   blocks write their weights; after the last block, the output offset (32 bits).
2. More than 1 input channel ("interleaved"): for each input channel z, for each kernel of the superblock: for each pair of
   a values (0-1, 2-3, ...; the last pair may have one value) write b = 0..min(K2, 3) - 1 for the first a of the pair, then for
   the second; then, when K2 > 3, b = 3 and upwards for the first a, then for the second (Mesa bounds this second loop with K1,
   which equals K2 for the square kernels it handles). After the very first weight of the kernel (z = a = b = 0) write the bias
   (32 bits); after the last input channel write the output offset (32 bits). In the last superblock only, Mesa also flushes
   pending zero points (as a record, see above) after each input channel z has been written for all kernels; elsewhere a zero
   run may continue across kernel and channel boundaries. Both forms decode to the same bytes under the run-length rule above,
   so a decoder that follows that rule needs no flush; the flush is harmless either way.
3. Otherwise ("sequential"): for each kernel, the same a-pair order over the single input channel, splitting b at 3 only for
   depthwise convolutions or inputs wider than 64, with the bias after the first weight and the output offset (or, for an
   addition, `addition_offset`) at the end of the kernel.

Values written in the stream:

- bias field = bias[oc] - Σ (w - wzp) x in_zp over the whole kernel (32-bit two's complement);
- output offset = W' x H' x oc, the position of channel oc's plane in the output in elements (for an addition, the
  `addition_offset` of 11.4).

The coefficient cache size (needed for 11.10) is u x the largest per-core stream size (after rounding to 64).

### 11.6 NN v8 coefficient format

The buffer is a 64-byte header ([VipNpu.Descriptors.md](VipNpu.Descriptors.md) section 3), the core streams (each padded to a
multiple of 512 bits), then the biases.

**Symbol map.** Each weight is coded as a 3-bit (sometimes 5-bit) Huffman-like symbol giving its bit length, followed later by
the bits themselves. There are eight symbols. The header's `symbol_map` gives, for symbol i, the bit length L(i) in bits
4i+3:4i. Every length 0..7 must appear exactly once, so every value can be coded; which permutation is chosen only affects the
size. A driver chooses the map from a histogram of the bit lengths of the weight bytes, giving the more frequent lengths the
shorter codes (Mesa builds the histogram from the raw weight bytes, not from the zero-point-adjusted values it then codes; the
adjusted values would be the better input). Mesa starts from L(i) = i and sorts with this compare-exchange network, swapping
entries a and b when the histogram count of L(a) is below that of L(b): (0,2) (1,3) (4,6) (5,7) (0,4) (1,5) (2,6) (3,7) (0,1)
(2,3) (4,5) (6,7) (2,4) (3,5) (1,4) (3,6) (1,2) (3,4) (5,6).

**Value to code.** For a byte v (two's-complement, after the transformations below):

1. sign = bit 7 of v. If sign is 1, m = ~v & 0xFF, else m = v. (In ZRL mode, which Mesa does not use, a negative v is first
   decremented.)
2. L = 0 if m = 0, else (index of the highest set bit of m) + 1. L is at most 7.
3. Payload P: (m without its highest set bit) << 1 | sign, which is L bits long; for m = 0 the payload is the single bit sign
   (= 0), 1 bit long.
4. Symbol s = the symbol whose L(s) = L.
5. Split into three parts according to s. "lsb" is bit 0 of P; part 2 has the length shown:

| Symbol | part 0 (3 bits) | part 1 (2 bits, only when part 0 = 2) | part 2 | part 2 length |
|---|---|---|---|---|
| 0 | 0 \| lsb << 2 | none | P >> 1 | len(P) - 1 |
| 1 | 1 \| lsb << 2 | none | P >> 1 | len(P) - 1 |
| 2 | 7 | none | P | len(P) |
| 3 | 3 | none | P | len(P) |
| 4 | 6 | none | P | len(P) |
| 5 | 2 | 1 \| lsb << 1 | P >> 1 | len(P) - 1 |
| 6 | 2 | 2 | P | len(P) |
| 7 | 2 | 0 | P | len(P) |

**Pipelined order.** Values are coded in pairs, and the parts of a pair are spread over three steps. When the k-th pair (values
2k and 2k+1) is complete, append to the bit stream (little-endian bit order as in 11.5): part 0 of value 2k, part 0 of value
2k+1 (3 bits each); then, if k >= 1, part 1 of values 2k-2 and 2k-1 (2 bits each, present only when their part 0 is 2); then, if
k >= 2, part 2 of values 2k-4 and 2k-3. The decoder therefore sees each pair's symbols two steps before its payload.

**End of stream.** Let f = 4 if the number of values coded so far is odd, else 0. If it is odd, code one more value 0x00 (it is
counted). Then append two pairs of filler codes whose part 0 is f and whose
other parts are empty, which flushes the last two real pairs out of the pipeline. `stream_size[c]` in the header is the total
length of the stream in bits at this point. Then pad with zero bits to a multiple of 512 bits.

**Contents of a core stream.** (Every value goes through the code above.)

1. Kernels for this core, as a 16-bit number coded as two values (low byte, then high byte), not zero-point adjusted:
   k(c) = floor(OC / u) + 1 if c < OC mod u, else floor(OC / u), with u = min(OC, NN core count).
2. For each superblock s (S from the tiling, 11.9; f = ceil(OC / (NN core count x S)) kernels per core per full superblock;
   the last superblock holds the remaining OC - u x (S - 1) x f channels, distributed like k(c)):
   - Channel selection: for an ordinary convolution, the channels of superblock s are handed out to the cores in order, each core
     taking a contiguous range starting where the previous core's range ended (core 0 starts at s x f x u). For a depthwise
     convolution, kernel i of core c in superblock s is channel oc = (u - c - 1) + u x f x s + i x (NN core count); if OC > 1 and
     oc >= OC - (OC mod NN core count), subtract (NN core count - OC mod NN core count).
   - Weight blocks: split each kernel (Z x KX x KY values in the order of 11.4, or KX x KY for depthwise) into blocks of 9 values
     (for depthwise: blocks of max(KX x KY, 9) values). For each block, for each kernel of the superblock, code the block's 9
     values, using the weight zero point for positions past the end of the kernel. For depthwise kernels whose block size is not a
     multiple of 9, code (9 - block size mod 9) more zero points after each kernel's block.
   - Each weight is coded as the byte (w - wzp) mod 256; for signed weight tensors w is the stored value + 128.
3. End of stream as above.

After the stream of the last core: one 32-bit bias per output channel, in channel order:
bias[oc] + Σ (w - wzp) x (128 - in_zp) over the kernel (for signed weights, w and wzp both taken as signed values: stored - 128),
where in_zp is the input zero point after the +128 shift of signed tensors.

The coefficient cache size (11.10) is the number of bytes from the start of the buffer to the end of the biases. Mesa allocates
64 + u x align64(ceil(OC / u) x (kernel size + 8)) x 2 + 64 bytes, which is always large enough.

For customer ID 0x99 Mesa's v8 encoder codes the raw weight byte instead of (w - wzp), and has its own zero-run handling in ZRL
mode. The only 0x99 entry in the database (C9 of [VipNpu.Chips.md](VipNpu.Chips.md)) is an NN v7 chip, so this path never runs;
the difference is listed under Open gaps.

ZRL mode (header byte 1 and the run-length table non-zero, negative values decremented before inversion, 8-bit raw values for the
symbol of length 7) is not used by Mesa and its run-length encoding is unknown; leave `run_length_size` and the table at 0.

The vendor's own v8 coefficient buffers do use it (galcore; tables in [VipNpu.VendorReference.md](VipNpu.VendorReference.md)
sections 3 and 7.2): every one has `run_length_size` = 4 and four table bytes (8-bit unsigned data 0, 0, 0, 0 in the generator
but 3, 1, 0, 1 in the stored i.MX 8M Plus job; signed 8-bit 7, 1, 0, 0; 16-bit 3, 1, 0, 1; FP16 and BF16 1, 1, 0, 1), and a
symbol map that contains a bit length of 8 and omits one length below 8 (for 8-bit data the lengths 1, 8, 7, 0, 4, 5, 6, 2 for
symbols 0 to 7, so no symbol for length 3). So in ZRL mode the map is not a permutation of 0..7, and a symbol of length 8
exists. The stored job's stream (53 bits for one 2 x 2 x 1 kernel) is the one known input/output pair for a
decoder model; the table semantics are not described (Open gaps). A driver can stay with Mesa's non-ZRL coding, which the
hardware accepts.

### 11.7 TP operations

Every TP descriptor starts from these defaults ([VipNpu.Descriptors.md](VipNpu.Descriptors.md) section 2 has every field):
`in_image_global_mem` = 1, `alu_i2f_enable` = 1, `alu_f2i_enable` = 1, `in_tile_x_size` = 1, `in_tile_x_inc` = 1,
`out_image_global_mem` = 1, `last` = 1, `out_loop_0_inc` = 1, `out_loop_3_count` = 1, `out_loop_4_count` = 1,
`out_loop_5_count` = 1, `flat_rounding_mode` = 1, `integer_rounding_mode` = 1, both circular-buffer ends = 0x3FFFFFF,
everything else 0.

The TP core reads the input window [`in_window_x_start`, `in_window_x_end`] x [`in_window_y_start`, `in_window_y_end`] of each
of the `in_image_z_size` planes (samples outside the image are padding), in tiles of `in_tile_x_size` x `in_tile_y_size`
stepped by `in_tile_x_inc` / `in_tile_y_inc`, and writes each element to out_base + Σ loop_index_i x `out_loop_i_inc`, where
loop i runs `out_loop_i_count` times (loop 6 has no count and steps once per input plane). This model matches every
configuration below and galcore's TP fully-connected job (loop 4 counts the output units of a core with increment 1), but no
source states the nesting order of the loops (Open gaps). Zero points: `in_zp` and `out_zp`.

In the tables, Mesa's operation width "W" is TensorFlow Lite dimension 1 (H) and "H" is dimension 2 (W); the tables use the
TensorFlow Lite names: input [1, H, W, C].

**Transpose, NHWC to planar** (one TP core):

| Field | Value |
|---|---|
| in x / y / z size | C / W / H |
| in stride / slice | C / W x C |
| in window x end / y end | C - 1 / W - 1 |
| in tile y size / y inc | W / W |
| out loop 0 count / inc | W / 1 |
| out loop 1 count / inc | C / W x H |
| out loop 2 count / inc | H / W |
| in zp, out zp | input zero point |

**Detranspose, planar to NHWC** (one TP core):

| Field | Value |
|---|---|
| in x / y / z size | H / W / C |
| in stride / slice | H / H x W |
| in window x end / y end | H - 1 / W - 1 |
| in tile y size / y inc | 1 / 1 |
| out loop 0 count / inc | W / C |
| out loop 1 count / inc | 1 / 0 |
| out loop 2 count / inc | H / W x C |
| out loop 3 count / inc | C / 1 |
| out loop 4 inc | H x W x C |
| in zp, out zp | input zero point |

This is the inverse of the transpose above, with the values exactly as Mesa writes them. Mesa (and the tested models) only
exercise square images, where H = W; for non-square images the roles of H and W in the detranspose and in the reshuffle below
may need to be exchanged (Open gaps).

**Reshuffle (space-to-depth for stride 2)**, split over `n` TP cores: n = TP core count when the input is wider than 8 or has more
than one channel, but 1 for 224- or 320-wide inputs with 3 channels, and 1 for narrow single-channel inputs. In TP coordinates
X = W, Y = H. Output dimensions: X' = ceil(X / 2) (+ KX / 2 with "same" padding), Y' likewise, Z' = 4C. Split one dimension:
the one with the most output elements among X', Y' and C when C >= X', else X. Core j gets ceil(remaining / (n - j)) output
elements of that dimension; its input extent along it is twice that, minus the padding for the first core. Per core:

| Field | Value |
|---|---|
| in x / y / z size | the core's input extent |
| in stride / slice | X / X x Y |
| in window x start / y start | -pad_x / -pad_y, where pad = (K - 2 + (input extent mod 2)) / 2 for the first core (or every core when that dimension is not split) |
| in window x end | 2 x X'(core) - 1 - pad_x |
| in window y end | 2 x Y'(core) - 1 - pad_y |
| in tile x size / inc | 2 x X'(core) |
| in tile y size / inc | 2 x Y'(core) |
| out loop 0 count / inc | 2 / X' x Y' |
| out loop 1 count / inc | X'(core) / 1 |
| out loop 2 count / inc | 2 / 2 x X' x Y' |
| out loop 3 count / inc | Y'(core) / X' |
| out loop 6 inc | 4 x X' x Y' |
| out loop 1 reset, loop 3 reset | 1 |
| in / out base | advanced past the earlier cores' share (below) |
| no_flush | 1 on all but the last core |

Each core j < n - 1 takes ceil(remaining output / (n - j)) output elements of the split dimension and twice that many input
elements (minus its padding, for X or Y; for C the same count); the last core takes whatever output and input remain. Base
addresses: for every earlier core i, add to the input base (split X) its input X extent, (split Y) X x its input Y extent,
(split C) X x Y x its plane count; add to the output base (split X) its output X extent, (split Y) Y' x its output Y extent,
(split C) its plane count x (this core's `in_tile_x_size` x `in_tile_y_size`). These are Mesa's formulas; the Y case uses Y'
where X' would be expected, which only agrees for square outputs (Open gaps).

**Pad**, split over the Z dimension across all TP cores (1 core when the input is 1 wide), each core taking ceil(remaining /
(n - j)) planes. The axes are arranged so that X is the padded axis that is contiguous in memory: for a planar tensor X = W,
Y = H, Z = C; for an NHWC tensor X = C, Y = W, Z = H. Per core:

| Field | Value |
|---|---|
| in x / y / z size | X / Y / the core's planes |
| in stride / slice | X / X x Y |
| in window x start / y start | -pad_before_x / -pad_before_y |
| in window x end / y end | X - 1 + pad_after_x / Y - 1 + pad_after_y |
| in window z start / end overfetch | with more than one core: pad_before_z on the first core / pad_after_z on the last core |
| in tile x size / inc, y size / inc | X' / X', Y' / Y' (output sizes) |
| out loop 0 count / inc | 1 / 0 |
| out loop 1 count / inc | X' / 1 |
| out loop 2 count / inc | Y' / X' |
| out loop 3 count / inc | 1 / 0 |
| out loop 6 inc | X' x Y' |
| in zp / out zp | input / output zero point |
| no_flush | 1 on all but the last core |
| in / out base | for every earlier core i: input + X x Y x (its input planes); output + X' x Y' x (its input planes, plus pad_before_z for core 0) |

Core j < n - 1 takes ceil(remaining / (n - j)) input planes and ceil(remaining output / (n - j)) output planes; the last core
takes the remaining input planes.

Padding samples take the value of `in_image_border_const` (Mesa leaves it 0 and sets `in_zp` and `out_zp`; TensorFlow Lite expects the padded value to be the
output zero point, and Mesa relies on this setting producing it. Whether the border constant is
applied before or after the zero-point subtraction is not stated: Open gaps, "Needs a hardware test").

**Lookup-table operations** (ReLU, absolute value, logistic), split over the Z dimension across all TP cores (1 core when the
input is narrower than 6, for ReLU and logistic). Axes: X = C, Y = W, Z = H. Per core:

| Field | Value |
|---|---|
| in x / y / z size | C / W / the core's planes |
| in stride / slice | C / C x W |
| in window x end / y end | C - 1 / W - 1 |
| in tile x size / inc, y size / inc | 64 / 64, 16 / 16 |
| `alu_pwl_enable`, `alu_load_pwl_lut`, `alu_load_pwl_lut_global_mem`, `alu_pwl_sign_support` | 1 |
| `alu_load_pwl_lut_address` | GPU address of the table |
| out loop 0 count / inc | 1 / 0 |
| out loop 1 count / inc | 0 / 1 |
| out loop 2 count / inc | 0 / C |
| out loop 3 count / inc | ceil(C / 64) / 64 |
| out loop 4 count / inc | ceil(W / 16) / C x 16 |
| out loop 6 inc | C x W |
| out loop 1 reset, loop 2 reset | 1 |
| in zp / out zp | input / output zero point |
| output scale | from 11.8 |
| no_flush | 1 on all but the last core |
| in / out base | for every earlier core i: input + C x W x (its planes); output + C x W x (its planes) |

### 11.8 TP lookup tables and output scaling

The table is 1024 32-bit words. Entries hold 21-bit floating-point values ("fp21": bit 20 sign, bits 19:15 exponent with bias 15,
bits 14:0 mantissa) or, for ReLU and absolute value, values Mesa writes directly. The input value selects an entry: the first
512 entries cover non-negative inputs and the second 512 negative inputs when `alu_pwl_sign_support` = 1 (inferred from the
tables below). Within each half, 16 entries cover inputs below the smallest normal step, 480 entries cover the exponent range in
0x800 steps of the fp21 encoding (fp21 values 0x8000 to 0xF7800, and 0x108800 to 0x1F7800 for the negative half), and 16 more
cover the largest inputs.

| Table | Entries |
|---|---|
| ReLU | 0..15: 0; 16..495: 0x8000 + (i - 16) x 0x800; 496..511: 0xF7FFF; 512..1023: 0x100000 |
| Absolute value | 0..15: 0; 16..495: 0x8000 + (i - 16) x 0x800; 496..511: 0xF7FFF; 512..527: 0x100000; 528..1007: 0x8000 + (i - 528) x 0x800; 1008..1023: 0xF7FFF |
| Logistic | 0..15: fp21(0.5); 16..495: fp21(σ(x)) for x = fp32(0x8000 + (i - 16) x 0x800) x in_scale; 496..511: fp21(1.0); 512..528: fp21(0.5); 529..1007: fp21(σ(x)) for x = fp32(0x108800 + (i - 529) x 0x800) x in_scale; 1008..1023: fp21(0.0) |

Here σ(x) = 1 / (1 + e^-x); x is negative in the second half because fp21 bit 20 is the sign. fp32(v) converts an fp21
encoding to a float: ((v & 0xFFFFF) << 8) | ((v & 0x100000) << 11), plus 0x38000000, read as IEEE single precision. fp21(f)
converts a float: zero and denormals to 0, infinity to exponent 15 mantissa 0, NaN to exponent 15 keeping mantissa bits 22:13
(at least 1), magnitudes below 2^-14 to exponent 0 with mantissa round-to-even(|f| x 2^24), magnitudes of 2^16 or more to
exponent 0x1E mantissa 0x7FFF, others to exponent (e - 127 + 15) and mantissa round-to-even(float mantissa bits 22:0 / 256); the
sign goes to bit 20. (The logistic table's negative half has 17 entries of 0.5, so its slope section starts at 529; this is how
Mesa builds it.)

With `TP_BFLOAT16` the logistic table is stored with every pair of 256-word blocks swapped (entry i goes to position i XOR 0x100)
and 16 more words follow the 1024 (1040 words in all): the first is 0x05000000, the others 0. The meaning of the trailer is
unknown, and Mesa does not apply the swap or the trailer to the ReLU and absolute-value tables.

Output scale for these operations: `scale` = 1 / out_scale for logistic, in_scale / out_scale otherwise, as an IEEE single
`bits`. If bit 7 of `bits` is set and (bits & 0x17F) != 0, add 0x100. Then `alu_output_post_multiplier` = (bits >> 8) & 0x7FFF,
and with t = 0x7F - (bits >> 23): `alu_output_postshift` = t & 0x1F, `alu_output_postshift_5_6` = (t >> 5) & 3.

### 11.9 Tiling and superblocks

The NN descriptor needs the output tile size (`out_image_tile_x_size`, `out_image_tile_y_size`) and the number of superblocks S
(groups of kernels a core processes per pass over the image; `kernels_per_core` = ceil(ceil(OC / NN core count) / S)). With the
output sizes of the descriptor (after lowering, doubled for first-pixel pooling; for a v7 addition, the reshaped sizes),
I = `NNInputBufferDepth`, A = `NNAccumBufferDepth`, K1 = the value of `kernel_xy_size`, K2 = the value of `kernel_y_size`:

Interleave mode m as a function of the tile width t and r = K2 - 1 + t:

| Case | NN v7 | NN v8 |
|---|---|---|
| r > 36 | 1 | 1 |
| 18 < r <= 36 | min(b, 4) | 1 if t > 32, else 2 |
| r <= 18 | min(b, 2) | 4 if t <= 16, else 2 |

where b = 1 if t > 32, 2 if t > 16, 4 if t > 8, else 8 (v7 only).

NN v7:

1. Tile width t = min(output X, 64).
2. Tile height h = I x m - K2 + 1, then min(h, m x A), min(h, output Y); if the stride is greater than 1 and h is odd, h - 1;
   at least 1.
3. Superblocks: k = ceil(OC / cores) (OC = 1 for an addition); g = floor(A x m / h); if K1 = 1, g = min(g, floor(A / 3));
   g = min(g, k, 127); k2 = ceil(OC / (cores x g)); n = ceil(OC / (k2 x cores)); S = ceil(ceil(OC / cores) / n).

NN v8:

1. Tile width t = ceil(X / ceil(X / 64)).
2. Tile height as for v7, then also min(h, 4) (a value Mesa chose for speed), then the odd-stride and at-least-1 rules.
3. Superblocks: k = ceil(OC / cores); if K1 = 1, g = floor(A / ceil(h / m)); else g = floor(A / (ceil(ceil(h x t / stride) /
   64) x stride)); then g = min(g, floor(6 x A / 9), k, 127); k2, n and S as for v7.

These are the vendor compiler's heuristics as reimplemented by Mesa; other tilings that respect the buffer depths are
presumably valid but untested. galcore's stored job uses a 2 x 1 tile for a 2 x 1 output, which is what these formulas give.

### 11.10 VIP SRAM caching

Let `sram` = `VIP_SRAM_SIZE`, `coef` = the coefficient cache size from 11.5 or 11.6 and

    image = 0                                                   if S = 1 on NN v7
    image = align128(align16((t + K1 - 1) x (h + K1 - 1)) x Z)  otherwise

(t and h are the tile sizes of 11.9, K1 the value of `kernel_xy_size`, used for both directions; Z the input channels).

1. `kernel_cache_start_address` = 0x800.
2. If 0x800 + coef + image < sram: kernel caching mode 1 (full), pattern fields 0, `kernel_cache_end_address` =
   max(min(align128(0x800 + coef), sram), 0xA00).
3. Otherwise kernel caching mode 2 (partial) with the pattern chosen by the output channel count:

| Output channels | `kernel_pattern_msb` | `kernel_pattern_low` | `kernel_pattern_high` |
|---|---|---|---|
| >= 1024 | 0x13 | 0x00080000 | 0x00000000 |
| >= 512 | 0x3D | 0x00000000 | 0x2AAAAAA0 |
| >= 256 | 0x3E | 0xFFFFAAAA | 0x7FFFFFFF |
| >= 160 | 0x06 | 0x0000007E | 0x00000000 |
| otherwise | 0x3F | 0xFFFFFFFE | 0xFFFFFFFF |

   and: if 0x800 + coef >= sram, `kernel_cache_end_address` = sram and image = 0; else if image > sram, image = 0 (the end
   address stays 0); else `kernel_cache_end_address` = sram - image.
4. Image cache: if image = 0, mode 0 with start 0 and end 0x800. Otherwise mode 1; if image >= 0x800, start =
   `kernel_cache_end_address` and end = min(start + image, sram); else start 0 and end 0x800.
5. On NN v8 a partial kernel cache is not used: Mesa sets both caching modes to 0 instead (the pattern fields keep their values).

The pattern appears to select which kernels stay resident (a bit mask of up to 64 positions, `kernel_pattern_msb` being the top
position used); no source documents it (Open gaps). `partial_cache_data_unit` is always 0.

galcore's stored job (i.MX 8M Plus, a 0xC0-byte coefficient buffer whose header and stream take 0x80 bytes and whose bias
follows at 0x80) uses full kernel caching with the cache at 0x800 to 0x880, image caching off (start 0, end 0x800). So the
vendor sizes the kernel cache to the header and streams only, not the biases, and does not apply Mesa's 0xA00 minimum. Both
work; Mesa's choice reserves more SRAM than needed.

### 11.11 Data types, descriptor sizes, NN v6 and TP fully connected (galcore)

**Data types.** Each of the three data-type fields of the NN descriptor (kernel, input, output) is 4 bits: bits 1:0 in word 1,
bit 2 in word 15 (bits 19, 20, 21), bit 3 in word 18 bit 31 (kernel), word 19 bit 31 (input) and word 20 bit 26 (output).
The TP descriptor has 3-bit `in_image_data_type` and `out_image_data_type` fields in word 12. galcore uses these codes and
element sizes:

| Code | Type (galcore's table order) | Bytes | galcore use |
|---|---|---|---|
| 0x0 | unsigned 8-bit | 1 | NN jobs on 8-bit cores (stored jobs; `_GetVIPCoreInfo`) |
| 0x1 | FP16 | 2 | cores whose first non-zero count is `NNCoreCount_FLOAT16`, and customers 0x23 and 0x83 |
| 0x2 | signed 8-bit | 1 | customer 0x96; the older generator uses 0x2 for every 8-bit core |
| 0x3 | unsigned 16-bit | 2 | (v7 coefficient streams get 16 more zero bits after the bias for 0x3 and 0x4) |
| 0x4 | signed 16-bit | 2 | cores with `NNCoreCount_INT8` = 0 and `NNCoreCount_INT16` > 0 |
| 0x5 | unsigned 4-bit | - | listed only |
| 0x6 | signed 4-bit | - | listed only |
| 0x7 | BF16 | 2 | cores whose only non-zero count is `NNCoreCount_BFLOAT` |

The order (0 uint8, 1 fp16, 2 int8, 3 uint16, 4 int16, 5 uint4, 6 int4, 7 bf16) is stated three times in galcore, as the
index order of its per-type input-value, run-length and golden tables. Mesa's source comment says the opposite for the first and
third (0 = INT8, 2 = UINT8) but Mesa writes 0 and feeds unsigned data, which is exactly the galcore reading; this document
follows galcore. The galcore function that picks a code for 8-bit cores contradicts itself (it labels 0 as the int8 core
count), but every stored job and golden result treats 0 as unsigned. FP16, BF16 and 16-bit jobs are only used by galcore in
the flop-reset jobs of other chips; their descriptor scaling fields are not described by any source.

**Descriptor sizes.**

| Engine, core | Descriptor size (what galcore builds and allocates) | Source |
|---|---|---|
| NN v6 | 64 (words 0 to 15) | galcore generator |
| NN v7, v8 | 128 (words 0 to 31) | galcore generator and stored job (`NN_INSTRUCTION_LEN`) |
| NN on cores with `NN_TENSOR_ADD_FIELD_MOVE_TO_EXT_CMD` (A523 and the other entries marked so in the database) | 192 (`NN_INSTRUCTION_LEN_EXT`) | galcore; the extra 64 bytes are not described |
| TP | 128 (32 words) | galcore stored job (`TP_INSTRUCTION_LEN`) |

Mesa writes 136 bytes (34 words) of NN descriptor and 124 bytes of TP descriptor into zero-filled page-sized buffers, so the
hardware reads zeros for the words Mesa does not write. galcore writes words 23 to 31 as 0 where Mesa writes 0x03FFFFFF,
+infinity and -infinity into words 28 to 30; both work on the i.MX 8M Plus, so those three words are optional there. galcore's
v8 descriptor also has `no_flush` (word 3 bit 3) = 0 where Mesa writes 1, and word 18 bit 28 (Mesa `unused7_1`) = 1, an unnamed
bit.

**NN v6.** From galcore's generator: the descriptor is words 0 to 15 of the v7 layout (no strides, no circular buffers, no
zero points or v8 multiplier bits; the input and output row pitch equal the X sizes); the coefficient buffer has the v7 format
(11.5); and the job is preceded by `LOAD_STATE` 0x01AC = 0 and `GL_FLUSH_CACHE` = 0x40. v6 strided, pooled or compressed
convolutions are not shown by any source.

**TP fully connected.** galcore's TP job ([VipNpu.VendorReference.md](VipNpu.VendorReference.md) sections 4 to 6) is a
fully-connected layer run on the TP cores, a mode Mesa does not use: `in_tile_sequence` = 3, the input image is the input vector
(X = Y = 1, Z = inputs), `alu_horz_proc_count` = output units of the core - 1, `out_loop_4_count` = output units of the core with
`out_loop_4_inc` = 1, word 11 (Mesa's `alu_load_pwl_lut_address`) = address of the core's weight block, `alu_load_pwl_lut_global_mem`
= 1, `alu_output_post_multiplier` and `alu_output_postshift` set as for the lookup-table operations, rounding modes 1. The 64
output units are split 22 / 21 / 21 over three cores, each core's output address advanced by the units of the cores before it.
The weight block format is not described beyond the reference data.

## 12. Display

None. The VIP NPU has no display engine; on the SoCs listed the display controller is a separate block with its own driver.

## 13. Video and other engines

The NN and TP engines are the subject of this whole document. VIP cores that also have a shader array (the ST entries, and
`NumShaderCores` > 0 in [VipNpu.Chips.md](VipNpu.Chips.md)) can run OpenCL-style compute kernels through the GC shader pipeline;
that is covered by [GCSeries.md](GCSeries.md) and is not used for inference by Mesa. The only shader program an NPU driver must
know is the kernel's flop-reset program (16.2).

## 14. Interrupts

One level-triggered interrupt line. All sources are enabled at init (`HI_INTR_ENBL` = 0xFFFFFFFF).

Handler order:

1. Read `HI_INTR_ACKNOWLEDGE` (0x010) once; the read clears the bits. If it is 0, the interrupt was not ours.
2. Bit 31 `AXI_BUS_ERROR`: report it (the kernel only logs it; `HI_AXI_STATUS` gives the IDs and direction) and clear it from
   the local copy.
3. Bit 30 `MMU_EXCEPTION`: read `MMUv2_STATUS` (non-secure) or `MMUv2_SEC_STATUS` (secure; same 4-bit layout, 5.3). For each of the four 4-bit fields (bits 4n+3:4n, n = 0..3) that is non-zero, the code gives the reason and
   `MMUv2_EXCEPTION_ADDR[n]` (non-secure) or the single `MMUv2_SEC_EXCEPTION_ADDR` (secure, the same register for every unit)
   the faulting virtual address. Mark the core as faulted and let the scheduler recover it (section 15.3).

   | Code | Reason |
   |---|---|
   | 1 | slave not present |
   | 2 | page not present |
   | 3 | write violation |
   | 4 | out of bounds |
   | 5 | read security violation |
   | 6 | write security violation |

4. Bits 29:0: for each set bit (lowest first) the event with that ID has been reached; signal the fence attached to it and free
   the event. Events can complete out of the order in which they were allocated, so keep the highest completed fence sequence
   number rather than assuming order. An event marked as a "sync point" (used by the kernel for performance-counter sampling)
   is handed to a worker instead.

The NPU has no job-done interrupt of its own: completion is the `GL_EVENT` the kernel places after the user stream (10.2).

## 15. Power, clocks, thermal, reset

### 15.1 Clocks and frequency

The `core` clock (and `shader` if present) sets the speed; `bus` and `reg` must run for any access. On cores with dynamic
frequency scaling (minor-feature word 2 `DYNAMIC_FREQUENCY_SCALING`), scale by changing the clock rates (base rate >> freq_scale);
otherwise program `FSCALE_VAL` = 1 << (6 - freq_scale) through `HI_CLOCK_CONTROL` with the load sequence of 7.2 step 3. The
kernel raises freq_scale when the SoC's thermal framework asks it to cool the device. Recompute `fe_waitcycles` (7.3) after every
change.

### 15.2 Runtime power management

- Autosuspend after 200 ms without work.
- Suspend: refuse if jobs are queued or if `HI_IDLE_STATE` shows a busy unit other than FE and MC. Otherwise replace the final
  `WAIT` of the ring with `END` (or the flush-and-`END` block of 10.2 if a pipe was used), wait up to 100 ms for idle (polling
  `HI_IDLE_STATE` every 5 microseconds; on timeout only warn), forget the selected pipe, assert the reset (if any), and turn the
  clocks off in the order `shader`, `core`, `bus`, `reg`.
- Resume: turn the clocks on and deassert the reset (section 4), program the clock (15.1), run hardware init (7.3), and restart
  the MMU and the FE idle loop on the next submission (9.3, 7.4). When the reset was asserted or the power domain went off,
  `MMUv2_CONTROL` / `MMUv2_SEC_CONTROL` read 0 again, which is what makes 9.3 reload the MMU.
- The kernel registers only runtime PM callbacks for the core, no separate system-sleep callbacks; a driver that supports
  system suspend should run the same suspend and resume steps (this pairing is a recommendation, not from the sources).
- A failed resume (a clock that will not start, or an interrupted lock) turns the clocks off again and reports the error.

### 15.3 Hang detection and recovery

The scheduler gives each job 500 ms. When it expires:

1. If the job's fence has signalled meanwhile, it is not a hang.
2. Read `FE_DMA_ADDRESS`. If the core is running and either a fence completed since the last check or the FE address moved
   backwards or by more than 16 bytes, the core is making progress: remember the address and fence and extend the timeout.
   For jobs submitted on the 3D pipe, which includes every NPU job (Mesa submits NN/TP streams with exec state 3D), the kernel
   also writes `MC_PROFILE_CONFIG0` to select the FE current-primitive counter, reads `MC_PROFILE_FE_READ`, and counts a
   change of that value as progress too (register details in [GCSeries.md](GCSeries.md)). Whether that counter moves during an
   NN or TP job is not known; if it does not and the FE stays on the instruction-address write while the engine works, a
   single NN layer longer than 500 ms looks like a hang (see Open gaps).
3. Otherwise: stop the scheduler, dump state, reset the core (7.2), free every outstanding event (the hardware will not signal
   them), run hardware init again (7.3), then resubmit the remaining jobs; the first of them finds the core not running and
   reloads the MMU and restarts the FE idle loop (9.3, 7.4).

An MMU exception (section 14) marks the core as faulted and asks the scheduler to run the timeout handler at once; since the
core is no longer in the running state, step 2 does not apply and the recovery of step 3 follows immediately.

The vendor driver uses a much longer limit (galcore, `gc_hal_kernel.c` and `gc_hal_options.h`): a monitor declares a hang
after 30 seconds by default (`gcdGPU_TIMEOUT`, module parameter `gpuTimeout`), counting time only while the last committed
stamp, the FE wait/link position of the ring and the set of pending events are all unchanged; it does not look at the FE
address inside a job. Waits for idle after its own NN and TP jobs poll `HI_IDLE_STATE` every 10 microseconds up to the same
timeout. A driver that keeps Linux's 500 ms should at least extend it while `HI_IDLE_STATE` shows NN (bit 17) or TP (bit 18)
busy, since no source shows that any FE-visible counter moves during a long NN layer.

## 16. Quirks and workarounds

### 16.1 Per-chip conditions

| Condition | Workaround |
|---|---|
| Model 0x8000 revision 0x7200, model 0x8000 revision 0x8002, model 0x9200 revision 0x6304 | disable SH_EU module clock gating (`PM_MODULE_CONTROLS` bit 10). galcore has the same three exact matches (`_IsHardwareMatch` compares model and revision exactly), so the A311D (revision 0x7120) does not get it from either driver and runs without it under Mesa and Linux; no source names a reason it would need it (Open gaps, "Needs a hardware test"). |
| Every NPU entry (`NEW_GPIPE` without `GPIPE_CLOCK_GATE_FIX`, galcore) | galcore also disables clock gating with `PM_MODULE_CONTROLS` bit 22; Linux does not (5.2) |
| NN, TP and PPU "flop reset" (galcore) | run the vendor's small NN and TP jobs after power-up on chips that need it (16.3) |
| Model 0x8000 revision 0x6205 (ST GCNANOULTRA31_VIP2), or forced by the module parameter `force_flop_reset` on any core with a 3D pipe | run the PPU flop reset (16.2) at the start of the ring every time the FE is started |
| Revision < 0x5422 | set `PM_MODULE_CONTROLS` bit 15 (unknown meaning); does not apply to the NPUs listed |
| Revision > 0x5420 with a 3D pipe | pulse eater bit 18 (7.3) |
| Secure-mode cores (5.3) | reset through `MMUv2_AHB_CONTROL`, set `NONSEC_ACCESS`, PTA-based MMU setup, also start `MMUv2_SEC_COMMAND_CONTROL` |
| NN v8 | partial kernel caching not used (11.10); `no_z_offset` = 1 (galcore's generator sets it on every v8 core; the database feature `NN_NO_Z_LOCATION_OFFSET` is set on exactly the 13 v8 entries, so the name matches, but no source tests the feature itself), `no_flush` = 1 (galcore's stored v8 job writes 0; 11.11), `depthwise` native, word 18 bits 29-30 with padding (11.2) |
| `NN_FLOAT_POST_MULT` | different requantisation shift (11.3) |
| `TP_BFLOAT16` | logistic table block swap and trailer (11.8) |
| Customer ID 0x99 | different weight coding in Mesa's v8 encoder (11.6); unused because that chip is v7 |
| TP reshuffle of 224- or 320-wide, 3-channel inputs | Mesa runs it on one TP core only (its comment says it should use all of them; the reason is not given) |
| Per-channel quantised weights | not supported by the hardware as driven; requantise to one scale |

### 16.2 PPU flop reset (model 0x8000 revision 0x6205)

The ST VIP core needs its shader ("PPU") flip-flops brought to a known state by running a small OpenCL-style program each time
the FE starts. The kernel builds one 832-byte buffer at probe, mapped into the GPU address space at `base`:

| Offset | Size | Contents |
|---|---|---|
| 0 | 384 | input image: 64 x 6 bytes, filled with the 32-bit pattern 0x01010101 |
| 384 | 384 | output image (written by the program) |
| 768 | 64 | program: 16 words (below) |

Program words, in order: 0x78011779 0x39000804 0x00A90050 0x00000000, 0x78021779 0x39000804 0x00A90050 0x00000000,
0xB8017145 0x390018FC 0x01C90140 0x40390028, 0x380007BA 0x39001804 0x00A90050 0x00390018.

Commands placed at the very start of the ring, before the first `WAIT`/`LINK`:

1. `GL_API_MODE` (0x384C) = 2; semaphore and stall FE to PE.
2. `LOAD_STATE` of 4 registers at `SH_HALTI5_UNIFORMS(0)` (0x36000): base + 0, 64, 64 | (6 << 16), 0x444051F0; the padding
   word after them is 0xFFFFFFFF.
3. `LOAD_STATE` of 4 registers at `SH_HALTI5_UNIFORMS(4)` (0x36010): base + 384, 64, 64 | (6 << 16), 0x444051F0; padding
   0xFFFFFFFF.
4. Single-register writes, in this order:

   | Register | Offset | Value |
   |---|---|---|
   | `CL_CONFIG` | 0x0900 | `DIMENSIONS` (bits 1:0) = 2, `VALUE_ORDER` (bits 26:24) = 3: 0x03000002 |
   | `VS_ICACHE_INVALIDATE` | 0x08B0 | 0x1F |
   | `PS_VARYING_NUM_COMPONENTS(0)` | 0x1080 | 0 |
   | `PS_TEMP_REGISTER_CONTROL` | 0x100C | 3 |
   | `PS_SAMPLER_BASE` | 0x1058 | 0 |
   | `PS_UNIFORM_BASE` | 0x1024 | 0 |
   | `PS_NEWRANGE_LOW` | 0x087C | 0 |
   | `PS_NEWRANGE_HIGH` | 0x1090 | 4 (program size / 16) |
   | `PS_INST_ADDR` | 0x1028 | base + 768 |
   | `SH_CONFIG` | 0x15600 | 0x2 (`RTNE_ROUNDING`) |
   | `VS_ICACHE_CONTROL` | 0x0868 | 0x1 (`ENABLE`) |
   | `PS_ICACHE_COUNT` | 0x1094 | 3 (program size / 16 - 1) |
   | `PS_INPUT_COUNT` | 0x1008 | 0x1F01 |
   | `VS_HALTI5_UNK008A0` | 0x08A0 | 0 |
   | `PA_VS_OUTPUT_COUNT` | 0x0AA8 | 0 |
   | `GL_VARYING_TOTAL_COMPONENTS` | 0x381C | 0 |
   | `PS_CONTROL_EXT` | 0x1030 | 0 |
   | `VS_OUTPUT_COUNT` | 0x0804 | 1 |
   | `GL_HALTI5_SH_SPECIALS` | 0x3888 | 0 |
   | `PS_ICACHE_PREFETCH` | 0x1048 | 0 |
   | `CL_UNK00924` | 0x0924 | 0 |
   | `CL_THREAD_ALLOCATION` | 0x091C | 1 |
   | `CL_GLOBAL_WORK_OFFSET_X` / `_Y` / `_Z` | 0x092C / 0x0934 / 0x093C | 0 / 0 / 0 |

5. `LOAD_STATE` of 9 registers starting at `CL_WORKGROUP_COUNT_X` (0x0940; the run covers 0x0940 to 0x0960: workgroup count
   X, Y, Z, workgroup size X, Y, Z, global scale X, Y, Z): 0xF, 0x5, 0xFFFFFFFF, 0, 0, 0x3FF, 0, 0x4, 0x1; padding word 0.
6. `CL_KICKER` (0x0920) = 0xBADABEEB: launches the program.
7. `GL_FLUSH_CACHE` = SHADER_L1 | UNK10 | UNK11 (0xC20).

The values are copied from the vendor driver; their individual meaning (for example the workgroup values and the uniform
descriptors) is not documented in the sources.

### 16.3 NN and TP flop reset (galcore)

The vendor driver extends the flop reset to the NN and TP engines (galcore `gc_hal_kernel_hardware_func.c`,
`gc_hal_kernel_hardware_func_flop_reset.c`). Linux and Mesa do not do this, and the A311D and i.MX 8M Plus work under them
without it; it is a vendor robustness measure, needed where a chip's flip-flops power up in an undefined state.

1. **When.** The PPU, NN and TP resets are selected on VIP cores that lack any of `EVIS2_FLOP_RESET_FIX`,
   `USC_EVICT_CTRL_FIFO_FLOP_RESET_FIX` or `USC_ASYNC_CP_RTN_FLOP_RESET_FIX`, and always on customer 0x15. In the database
   ([VipNpu.Chips.md](VipNpu.Chips.md)) that is every model 0x7000 and 0x8000 entry (C1 to C11); the model 0x9000 entries (C12
   to C21) have all three fixes and need no flop reset. The NN and TP resets additionally need a customer on galcore's list (0x09, 0x15, 0x23, 0x7D, 0x7F,
   0x80, 0x82, 0x83, 0x84, 0x85, 0x86, 0x88, 0x92, 0x96, 0x97, 0x98, 0x99, 0x9F, 0xA0, 0xA1, 0xA3, 0xA5, 0xA9, 0xB3, 0xB5) and a
   stored job for the exact chip; this release stores one only for model 0x8000 revision 0x8002 (i.MX 8M Plus, customers 0x9F
   and 0xA0). Chips without a stored job skip the NN and TP reset.
2. **What.** One NN convolution (3 x 2 input, 2 x 2 kernel, 2 x 1 output) and one TP fully-connected layer over all three TP
   cores, each followed by `END` and a wait for `HI_IDLE_STATE` = 0x7FFFFFFF (bit 14 is ignored on customer 0x15, on cores with a
   VIP scaler, and on model 0x7000 revision 0x6205 product 0x70007 customer 0x12). All buffers, words and expected outputs are in
   [VipNpu.VendorReference.md](VipNpu.VendorReference.md).
3. **When run.** At the end of every hardware initialisation (power-up and recovery), after `HI_INTR_ENBL` is written and
   before the first user job, each followed by a cache-flush stream (galcore `gckHARDWARE_InitializeHardware`).

These jobs are also the best available test vectors for a new driver: building them from the parameters in the reference file
must reproduce the stored words exactly.

## 17. Kernel-to-user interface

Reference only: the Linux `etnaviv` driver exposes the NPU as an ordinary etnaviv DRM device and warns that its NPU use is
experimental.

### 17.1 Parameters (`DRM_ETNAVIV_GET_PARAM`)

| ID | Parameter | ID | Parameter |
|---|---|---|---|
| 0x01 | GPU model | 0x10 | stream count |
| 0x02 | GPU revision | 0x11 | register max |
| 0x03..0x0F | feature words 0..12 (features, minor features 0..11) | 0x12 | thread count |
| 0x13 | vertex cache size | 0x14 | shader core count |
| 0x15 | pixel pipes | 0x16 | vertex output buffer size |
| 0x17 | buffer size | 0x18 | instruction count |
| 0x19 | number of constants | 0x1A | number of varyings |
| 0x1B | softpin start address (4 MiB with MMUv2) | 0x1C | product ID |
| 0x1D | customer ID | 0x1E | ECO ID |

Mesa reads model, revision, product, customer and ECO IDs and looks the chip up in its own feature database for the NN and TP
values; the kernel does not report NN core counts or SRAM sizes.

### 17.2 Ioctls

| Nr | Ioctl | Purpose |
|---|---|---|
| 0x00 | `GET_PARAM` | read a parameter |
| 0x01 | `SET_PARAM` | reserved |
| 0x02 | `GEM_NEW` | allocate a buffer; flags `CACHED` 0x10000, `WC` 0x20000, `UNCACHED` 0x40000, `FORCE_MMU` 0x100000 |
| 0x03 | `GEM_INFO` | get the mmap offset |
| 0x04 | `GEM_CPU_PREP` | wait for GPU access to end before CPU access; `READ` 1, `WRITE` 2, `NOSYNC` 4 |
| 0x05 | `GEM_CPU_FINI` | end CPU access |
| 0x06 | `GEM_SUBMIT` | submit a command stream |
| 0x07 | `WAIT_FENCE` | wait for a fence (`NONBLOCK` 1) |
| 0x08 | `GEM_USERPTR` | wrap user memory |
| 0x09 | `GEM_WAIT` | wait for a buffer to become idle |
| 0x0A, 0x0B | `PM_QUERY_DOM`, `PM_QUERY_SIG` | performance-counter domains and signals |

### 17.3 Submission

`GEM_SUBMIT` takes: the pipe index (the NPU device's pipe), the initial execution state (`ETNA_PIPE_3D` = 0 for NPU work; 2D = 1,
VG = 2), the command stream (its size in bytes, a multiple of 4 and at most 128 KiB), a buffer list with `READ` 1 / `WRITE` 2 flags,
optional relocations, optional performance-monitor requests, and flags `NO_IMPLICIT` 1, `FENCE_FD_IN` 2, `FENCE_FD_OUT` 4,
`SOFTPIN` 8. It returns a fence number and optionally a sync-file fd. The kernel copies the stream into a kernel command buffer
of align8(size) + 8 bytes, the 8 spare bytes holding the return `LINK` (10.2). The stream is validated only on MMUv1 cores,
and the validator's list of address-carrying registers does not include `PS_NN_INST_ADDR` or `PS_TP_INST_ADDR`.

### 17.4 Kernel chip table, NPU entries

| Model | Revision | Product ID | Customer ID | ECO ID | NN cores | Shader cores | Features | Minor 10 | Minor 11 |
|---|---|---|---|---|---|---|---|---|---|
| 0x8000 | 0x6205 | 0x80003 | 0x15 | 0 | 2 | 2 | 0xE0287C8D | 0x898048F0 | 0x34 |
| 0x8000 | 0x7120 | 0x45080009 | 0x88 | 0 | 8 | 1 | 0xE0287CAC | 0x108048C0 | 0x10 |
| 0x8000 | 0x8002 | 0x5080009 | 0x9F | 0x6000000 | 6 | 1 | 0xE0287CAC | 0x108048C0 | 0x10 |

Minor feature words 0..9: 0x6205: 0xC1799EFF, 0xFEFBFAD9, 0xEB9D4FBF, 0xEDFFFCED, 0xDB0DAFC7, 0x7B5AC333, 0xFCCE6000, 0x03FBFA6F,
0x00EF0EF0, 0x0ECA703C (stream count 16, thread count 512). 0x7120 and 0x8002: 0xC1799EFF, 0xFEFBFADB, 0xEB9D6FBF, 0xEDFFFCED,
0xD30DAFC7, 0x7B5AC333, 0xFC8EE200, 0x03FFFA6F, 0x00FE0EF0, 0x0088003C.

## 18. Implementation checklist

1. **Probe and identify.** Map registers, enable clocks and power domain, deassert the reset, read the ID registers, look the
   chip up in the feature database (1.2, [VipNpu.Chips.md](VipNpu.Chips.md)). Test: the five-tuple matches a known entry and
   `NNCoreCount` > 0.
2. **Reset and init.** 7.2 and 7.3. Test: the reset loop succeeds on the first pass; `HI_IDLE_STATE` shows NN and TP idle.
3. **MMU and FE.** Page tables (9.2), MMU load in the right security mode (5.3, 9.3), ring with `WAIT`/`LINK`, FE start (7.4).
   Test: `FE_DMA_ADDRESS` cycles inside the `WAIT`/`LINK` pair; no MMU exception.
4. **Events.** Submit a stream that is only the return block (10.2). Test: the event interrupt arrives and the fence signals.
5. **Flop reset** for model 0x8000 revision 0x6205 (16.2); optionally the vendor's NN and TP flop reset (16.3). Test: the output
   region of the buffer changes after the first start. Then build the NN and TP jobs of
   [VipNpu.VendorReference.md](VipNpu.VendorReference.md) with the driver's own descriptor and coefficient code and compare them
   word by word with the stored ones; on an i.MX 8M Plus also run them and compare the outputs with the expected bytes (all 0x33).
   This checks the descriptor packing before any network runs.
6. **TP transpose.** Upload a known NHWC tensor, run one transpose (11.7), read back. Test: exact planar output. This exercises
   descriptor fetch, `PS_TP_INST_ADDR` and the flushes without any coefficient coding.
7. **TP lookup table.** ReLU with a known table (11.8). Test: negative inputs clamp to the output zero point, the rest scale.
8. **NN convolution, 1 core, no compression.** A 3x3 convolution with one output channel, z = 0 on v7 (11.5) or the v8 code
   (11.6), no SRAM cache tricks beyond 11.10. Test against a CPU reference bit-exactly.
9. **Multi-core and superblocks.** Many output channels, all NN cores, several superblocks (11.9). Test bit-exactly.
10. **Compression.** v7 with z > 0; v8 with a sorted symbol map. Test that the output is unchanged and the buffer shrinks.
11. **Strided, depthwise, padded, fully connected, addition** lowerings (11.4) and multi-core TP splits (11.7). Test each against
    a CPU reference, including non-square inputs (where Mesa is untested).
12. **Whole networks.** MobileNet V1/V2 and SSDLite MobileDet (the models Mesa reports as working). Test top-1 results and time
    per inference (Mesa reports about 7 to 8 ms for MobileNet on both tested chips).
13. **Robustness.** A descriptor pointing at an unmapped address: the MMU exception must be reported and recovery must work
    (14, 15.3). A long layer must not be mistaken for a hang.

## 19. Open gaps

What follows is not answered by Mesa, Linux (both read in full for the NPU paths), the VeriSilicon `galcore` 6.4.11.p4 driver
in the NXP kernel tree (hardware layer, MMU, context, function and flop-reset files read), the Mesa and galcore feature
databases, or the A523 device-tree patch thread. Each entry says what is missing and the experiment that would settle it, and
carries its classification in brackets: needs a hardware test, no public source, or not needed by a driver.

- **Hardware status.** *[needs a hardware test]* Nothing in this document has been checked on hardware by this project. Mesa and Linux report working
  only on the A311D (0x8000/0x7120) and the i.MX 8M Plus (0x8000/0x8002); galcore's stored jobs are for the i.MX 8M Plus.
- **NN v6.** *[no public source]* Only what galcore's compiled-out generator shows is known (11.11): the 64-byte descriptor and the v7-style
  coefficient stream for a plain convolution. Strides, pooling, compression and SRAM caching on v6 are not described anywhere.
  No v6 chip is in the database, so this only matters for chips outside it.
- **Unused descriptor features.** *[no public source]* Brick mode, PReLU, max and average pooling, `partial_cache_data_unit`,
  `kernel_direct_stream_from_VIP_sram`, circular buffers, per-channel post-multiplication, border modes other than 0, the TP ALU
  features other than the lookup table and the fully-connected mode (horizontal/vertical processing, NMS, square, multiply,
  reorder, Z filter) and tile lists: neither Mesa nor galcore programs them, and their meaning is inferred from the field
  names only. Each needs a hardware experiment against a CPU reference.
- **Wider data types.** *[no public source]* The 4-bit data-type codes are known (11.11), but no source shows how the scaling fields
  (`post_multiplier`, `post_shift`, the TP ALU fields) are set for 16-bit, FP16 or BF16 data beyond galcore's identity-scale
  values; 4-bit types (codes 5, 6) are listed only.
- **NN descriptor words 23 to 33 and the 192-byte form.** *[no public source; experiment given]* Words 23 to 25 are written 0 by galcore (words 24 and 25 have
  unnamed 4-bit and address fields); Mesa's 0x3FFFFFF, +infinity and -infinity in words 28 to 30 and galcore's zeros both work
  on the i.MX 8M Plus. On cores with `NN_TENSOR_ADD_FIELD_MOVE_TO_EXT_CMD` (A523 and six other entries: C4, C15, C17, C18, C20, C21) the descriptor is 192
  bytes and the contents of bytes 128 to 191, and which fields moved there, are not described. Experiment on an A523: run a
  convolution with a 128-byte descriptor followed by 64 zero bytes; if the output is right, the extension is optional for
  plain convolutions; if not, the moved fields must be found by toggling bits.
- **Unknown registers.** *[not needed by a driver: writing 0 or leaving them alone works for both drivers]* `PS_UNK10A4`, `PS_MULTI_CLUSTER_UNK10A8`, `GL_TP_CONFIG` (galcore and Mesa only write 0),
  `GL_UNK03950` beyond bit 3, `GL_NN_CONFIG` bits 1:0, 7 and 12, and the on-chip-buffer remap window (`GL_OCB_REMAP_START` /
  `END`, written 0 by both). The multi-cluster registers (`GL_MULTI_CLUSTER_UNK3908`, `UNK3910`, cluster-alive mask) are used
  by neither. Register 0x090 bit 6 (16.1, 7.3) is set by galcore without an explanation.
- **Instruction-address low bits other than 0 and TP bit 0.** *[not needed by a driver: galcore always writes 0]* Mesa's experimental parallel mode writes 0x1F or index + 1 into
  bits 4:0 of `PS_NN_INST_ADDR` and the same into `PS_UNK10A4`; galcore never does. Their meaning is unknown, and Mesa marks the
  mode unsafe.
- **VIP SRAM window and Mesa's address layout.** *[needs a hardware test]* galcore always programs `GL_SRAM_REMAP_ADDRESS` = 0x00400000 and keeps that
  range free; Mesa and Linux never write the register and may place buffers there. The register's reset value, and whether an
  access to that range by a descriptor hits SRAM or memory, are not stated. See "Needs a hardware test".
- **Partial kernel cache pattern.** *[not needed by a driver: Mesa's table can be used as given, or full caching only as galcore does]* `kernel_pattern_msb`, `_low` and `_high` (11.10) are copied from Mesa's table without an
  explanation; galcore's jobs use full caching only. Partial caching on v8 is not used by Mesa.
- **NN v8 ZRL mode.** *[not needed by a driver: the non-ZRL v8 code of 11.6 works; the ZRL semantics have no public source]* The vendor's run-length tables and symbol maps are known (11.6, [VipNpu.VendorReference.md](VipNpu.VendorReference.md)),
  but how the four table bytes and the length-8 symbol steer the decoder is not described. Settle it by decoding the stored
  53-bit stream (0xEC024938 for a 2 x 2 x 1 kernel with weights giving 0x33 output) and then by running hand-made streams with
  varied tables on an i.MX 8M Plus. The customer-0x99 variant of Mesa's coder is unexplained (and unused: that chip is v7).
- **NN v8 header with 12 NN cores.** *[needs a hardware test]* The per-core stream-size array starts at byte 0x1C, so only 9 entries fit before byte
  0x40. Mesa and galcore (6 cores) both use a 64-byte header; for the 12-core chips (C16, C18, C20 of
  [VipNpu.Chips.md](VipNpu.Chips.md)) the layout is unknown ([VipNpu.Descriptors.md](VipNpu.Descriptors.md) section 3).
  Experiment on such a chip: code a layer for 9 cores or fewer; then for 12 with a 128-byte header and see which layout
  produces the right output.
- **TP kernel header.** *[not needed by a driver: Mesa does not use TP fully-connected; no public source]* The header of galcore's TP fully-connected weights (11.11; VendorReference section 6) resembles the
  NN v8 header but its byte 2 and the word at 0x1C do not fit that layout; the format is not described.
- **`TP_BFLOAT16` lookup tables.** *[no public source]* The meaning of the 16-word trailer (first word 0x05000000) and whether the ReLU and
  absolute-value tables also need the block swap on those cores (11.8).
- **TP loop nesting.** *[not needed by a driver: Mesa's per-operation configurations can be used as given; no public source]* The nesting order of the six TP output loops is inferred from Mesa's configurations and galcore's
  fully-connected job; no source states it (11.7).
- **Non-square TP shapes.** *[needs a hardware test]* Mesa's transpose, detranspose and reshuffle configurations, and its weight ordering, have only
  been exercised with square images and kernels; for non-square shapes some H/W roles may be exchanged (11.7), and the reshuffle
  Y-split output offset uses the output height where the width would be expected. Experiment: a 6 x 4 x 3 tensor through each
  operation, compared with a CPU reference; if the output is transposed, swap the roles.
- **v8 addition reshape cases** *[needs a hardware test]* for input width 4 or 3 (11.4 step 8) follow Mesa without a rationale. Experiment: run additions
  of those widths against a CPU reference.
- **v7 strided depthwise, TensorFlow Lite dimension 1 = 6 or 7.** *[needs a hardware test]* Mesa gives space-to-depth weights but no TP reshuffle
  (11.4); 11.4 recommends the reshuffle for the whole 3 to 7 range. Experiment on an A311D: a 7 x 7 x 8, stride-2 depthwise
  convolution both ways; the variant that matches the CPU reference is right.
- **Requantiser and TP output rounding.** *[needs a hardware test]* The arithmetic model of 11.3 and 11.8 is inferred; `rounding_mode` values other than
  1 are not described. Experiment: sweep scales and inputs through a 1 x 1 convolution and compare with round-half-even and
  round-half-away; the matching rule is the hardware's.
- **Performance counters.** *[no public source]* galcore's profiler names NN and TP counters (busy cycles, DDR and SRAM read/write cycles, per-layer
  IDs) but reads them in user space through registers that are not in any source read; `PM_QUERY_*` selections for NN and TP are
  unknown.
- **ST VIP SoC.** *[no public source]* The SoC and device-tree node for the ST entries (C1 to C4) are not in the Linux tree read.
- **System sleep.** *[not needed by a driver: a driver design choice, not hardware behaviour]* The kernel has no system-sleep callbacks for the core (15.2); the recommended pairing is not from a source.

### Needs a hardware test

Every entry below is classified *[needs a hardware test]*.

Each of these has a documented or source-implied expected behaviour, recorded in the section named; only a run on the chip
can confirm it.

- **FE during a job** (5.1, 15.3). Expected: the FE does not wait for the job; completion is the `GL_EVENT` after the flush,
  and galcore waits for NN/TP idle in `HI_IDLE_STATE`. Test on an i.MX 8M Plus: submit a large convolution, sample
  `FE_DMA_ADDRESS` and `HI_IDLE_STATE` every 10 microseconds. If the FE address passes the instruction-address write while bit
  17 shows busy, the FE does not block, and a hang check must use the idle bits; if it stays on the write until bit 17 goes
  idle, the FE blocks and Linux's FE-progress test would misjudge long layers.
- **VIP SRAM bytes 0 to 0x7FF** (5.5, 11.10). Expected: reserved, never used for kernels or images by either driver. Test: put a
  pattern there through a TP copy into SRAM addresses and read it back before and after an NN job; if the job changes it, the
  hardware uses the area internally.
- **`GL_SRAM_REMAP_ADDRESS`** (5.5, 9.1). Expected from galcore: the SRAM appears at the programmed GPU address. Test: read the
  register after reset (galcore never reads it); then run a job whose input is a buffer mapped at 4 MiB with and without the
  register set to 0x00400000. If the output differs, the window overrides memory, and a driver must keep that range free.
- **Soft reset and `MMUv2_CONTROL`** (9.3). Expected: reset clears the enable, and galcore reprograms the MMU after every
  initialisation anyway. Test: enable the MMU, soft-reset (7.2), read `MMUv2_CONTROL` / `MMUv2_SEC_CONTROL`. 0 confirms Linux's
  assumption; 1 means a reload after reset is a no-op unless forced.
- **FE restart address after `END`** (10.2). Expected: `FE_DMA_ADDRESS` = `END` + 8 when idle (galcore's idle test); Linux
  restarts at that + 2. Test: read the register after an `END` and restart at the aligned and the +2 address; if both work the FE
  ignores bits 2:0.
- **TP bit 0 with fewer cores than the chip has** (10.4). Expected: bit 0 = 1 on all but the last descriptor (galcore's
  pattern). Test on an i.MX 8M Plus: a 2-core TP job with bit 0 cleared on the last descriptor (vendor rule) and set (Mesa).
  If only the vendor rule completes or produces correct output, Mesa's marking is wrong.
- **`GL_NN_CONFIG` `SMALL_BATCH`** (10.4). Expected: either value works; the vendor generator gives 0x50 for the i.MX 8M Plus
  and its stored job uses 0x40. Test: run the same network with 0x10, 0x40 and 0x50 and compare results and time.
- **v8 `no_flush`** (11.11, 16.1). galcore writes 0, Mesa 1, both on the i.MX 8M Plus. Test: a two-layer network with each value;
  identical outputs mean the bit only affects timing.
- **Kernel cache end** (11.10). galcore ends the cache at 0x880 for a 0x80-byte header and stream; Mesa's minimum is 0xA00.
  Test: the vendor job with each value; equal outputs show the minimum is not required.
- **v8 depthwise `kernel_z_size`** (11.4). Expected from the field's meaning: C. Test: a depthwise layer with per-channel
  quantised weights with `kernel_z_size` = 1 (Mesa) and = C; the one matching the CPU reference is right.
- **Padding value** (11.7). Expected: `in_image_border_const` = 0 with the zero points set yields the output zero point. Test: pad
  a tensor with zero points 0 and 37 and read the border.
- **SH_EU clock gating on revision 0x7120** (16.1). Expected: not needed (neither driver sets it, and Mesa runs). Test: long NN
  runs on an A311D with and without `PM_MODULE_CONTROLS` bit 10; a difference in results or hangs means it is needed.
- **`PM_MODULE_CONTROLS` bit 22** (5.2). galcore sets it on every NPU, Linux never. Test: long NN runs with and without; a
  difference means the vendor's "GPIPE clock gating" erratum applies.
- **C1 VIP SRAM size** ([VipNpu.Chips.md](VipNpu.Chips.md)): the database says 0x200 bytes (512 B), which is smaller than the
  0x800-byte reserved area of 11.10; galcore's own database (NXP tree) has no entry for customer 0x13. Test on the ST chip: read
  `HI_CHIP_SPECS` words and run a layer with caching enabled; a 512-byte SRAM would make every cached layer fail.
