# Vivante GC series GPUs (GC400 to GC7000, GC8000 variants)

Reference for writing a driver for the Vivante GC graphics cores: identification, the register and state map, the command
stream front end, the two MMU generations, reset and clocks, events and interrupts, tile status, the resolve (RS) and BLT
engines, image layouts, the shader instruction set and the Linux kernel-to-user interface. The long tables live in
generated companions:

| Companion | Contents |
|---|---|
| [GCSeries.Registers.md](GCSeries.Registers.md) | Every register and state word with its fields and values, plus the in-memory texture descriptor |
| [GCSeries.Registers2D.md](GCSeries.Registers2D.md) | The 2D drawing engine (DE) states and enumerations, from libdrm's copy of the 2D register database |
| [GCSeries.Features.md](GCSeries.Features.md) | Chip model numbers, the 13 feature words bit by bit, the kernel and vendor hardware databases |
| [GCSeries.Formats.md](GCSeries.Formats.md) | Per-format codes for vertex fetch, texture, PE, depth, TS compression, RS and BLT |
| [GCSeries.Isa.md](GCSeries.Isa.md) | Shader instruction encodings: enumerations, operand fields, formats and the opcode table |

The neural-network accelerator that shares this front end, MMU and host interface (the "VIP" NPU cores, model 0x8000
and 0x9000 parts with NN cores) is described in [VipNpu.md](VipNpu.md). This document covers the graphics pipes.

## 1. Scope and identification

### Family

Vivante GC cores are licensed IP blocks built into SoCs (the Linux and Mesa trees carry databases from NXP i.MX,
STMicroelectronics, Amlogic, Allwinner, eYs3D and D-Robotics parts). One core has up to three pipes behind a single front
end (FE) and memory controller (MC):

- a 3D pipe (feature bit PIPE_3D): vertex fetch, programmable vertex and pixel shaders, rasterizer, pixel engine, resolve
  engine or BLT engine, tile status;
- a 2D pipe (feature bit PIPE_2D): the "drawing engine" (DE) blitter, on GC300/GC320/GC355 and on several combined cores;
- a VG pipe (feature bit PIPE_VG) on GC355 (OpenVG). The Linux driver refuses cores that have both PIPE_VG and FE20 and
  never submits to the VG pipe; it is out of scope here.

The chip model number is a hexadecimal rendering of the product name (GC2000 = 0x2000). The complete list of model codes
is in [GCSeries.Features.md](GCSeries.Features.md#chip-model-numbers-hi_chip_model): GC200, GC300, GC320, GC328, GC350,
GC355, GC400, GC410, GC420, GC428, GC450, GC500, GC520, GC530, GC600, GC620, GC700, GC800, GC860, GC880, GC900, GC1000,
GC1500, GC2000, GC2100, GC2200, GC2500, GC3000, GC4000, GC5000, GC5200, GC6400, GC7000, GC7400, GC8000, GC8100, GC8200,
GC8400. Vendor databases also hold model 0x9000 entries, which are NPU-only cores (see [VipNpu.md](VipNpu.md)).

### Feature generations ("HALTI" levels)

The 3D pipe generations are named by the HALTI feature bits: chipMinorFeatures1 bit 23 (HALTI0), chipMinorFeatures2 bit
11 (HALTI1), chipMinorFeatures4 bit 16 (HALTI2), chipMinorFeatures5 bits 9 (HALTI3), 14 (HALTI4) and 29 (HALTI5). The
driver's level is the highest HALTIn bit set, or -1 when none is. The level decides which register set a core uses for
shaders, textures and vertex fetch:

| Level | Typical cores (from the Mesa core table) | What changes |
|---|---|---|
| -1 | GC7000 "nanolite" and the cores before GC2000 except GC880 | Separate VS/PS instruction and uniform memories, TE sampler block, 1 render target |
| 0 | GC880, GC2000, GC7000TM | Instruction cache optional, 4 render targets, 12 varyings, 32-bit indices |
| 1 | GC900, GC4000, GC7000UL | Unified uniforms (SH_UNIFORMS), "new" NTE sampler block (32 samplers), 16 VS samplers |
| 2 | GC2500, GC3000, GC5000, GC6400 | 8 render targets, DRAW_INSTANCED always, integer formats, inline immediates |
| 3 | (no known core) | |
| 4 | older GC7000, GC7400 | |
| 5 | newer GC7000, GC8000/GC8x00 | Unified shader cache (USC) and instruction cache only, texture descriptors in memory, NFE vertex block, SH_HALTI5 uniforms; cores with BLT_ENGINE (chipMinorFeatures5 bit 31) use it instead of RS |

### Identification registers

All identification registers are in the host interface (HI) block and are read over MMIO:

| Offset | Register | Content |
|---|---|---|
| 0x018 | HI_CHIP_IDENTITY | FAMILY[31:24], PRODUCT[23:16], REVISION[15:12] (only meaningful on the oldest cores) |
| 0x020 | HI_CHIP_MODEL | Model number (0x2000 for GC2000) |
| 0x024 | HI_CHIP_REV | Revision (0x5108 and similar; bit pattern of the RTL release) |
| 0x028 | HI_CHIP_DATE | Release date as BCD-like hex, e.g. 0x20120617 |
| 0x02C | HI_CHIP_TIME | Release time, e.g. 0x12051100 |
| 0x030 | HI_CHIP_CUSTOMER_ID | Customer (licensee) id |
| 0x0A8 | HI_CHIP_PRODUCT_ID | Product id (newer cores) |
| 0x0E8 | HI_CHIP_ECO_ID | ECO id (newer cores) |
| 0x01C | HI_CHIP_FEATURE | Feature word 0 |
| 0x034, 0x074, 0x084, 0x088, 0x094, 0x0A0 | HI_CHIP_MINOR_FEATURE_0..5 | Feature words 1..6 (minor 0..5) |
| 0x048, 0x080, 0x08C, 0x09C | HI_CHIP_SPECS, _2, _3, _4 | Encoded limits (see section 7) |

Identification algorithm (all reads are plain 32-bit MMIO reads):

1. Read HI_CHIP_IDENTITY. If FAMILY == 0x01 the core is a GC500; set model = 0x500 and revision = the REVISION field, and
   skip the next step.
2. Otherwise read HI_CHIP_MODEL, HI_CHIP_REV, HI_CHIP_CUSTOMER_ID. Read HI_CHIP_PRODUCT_ID and HI_CHIP_ECO_ID unless the
   core is GC600 with revision 0x19 (reading them on that core raises an external abort). Then apply the identity fixes:
   - If `(model & 0xff00) == 0x0400` and model != 0x420 (GC420), set `model = model & 0x0400` (GC410/GC450 etc. report
     as GC400 for all purposes).
   - GC300 revision 0x2201 with HI_CHIP_DATE 0x20080814 and HI_CHIP_TIME 0x12051100 is really revision 0x1051.
   - Model 0x2000 revision 0xffff5450 (the i.MX6QP "GC2000+") is a GC3000 revision 0x5450: set model = 0x3000 and
     revision = revision & 0xffff. (Mesa's user-space database lookup undoes this and looks up 0x2000/0xffff5450, which
     is the key its NXP table uses.)
   - Model 0x1000 revision 0x5037 with date 0x20120617 has eco_id 1; model 0x320 revision 0x5303 with date 0x20140511
     has eco_id 1.
3. A model of 0 after these steps means no GPU answered: fail the probe (ENXIO).
4. Look the core up in the kernel hardware database (in the Features companion): match model and revision exactly, and
   product id, customer id and eco id either exactly or where the table holds ~0 ("any"). On a match, take every
   feature word and limit from the entry, then put back the product, customer and eco ids that were read, and skip
   steps 5 to 7.
5. Read HI_CHIP_FEATURE into feature word 0, then apply:
   - GC700: clear FAST_CLEAR (it does not work on that core).
   - GC500 with revision <= 2, and every GC300: set PIPE_2D.
   - GC500 with revision < 2, and GC300 with revision < 0x2000: all minor feature words are 0 and steps 6 and 7 use
     defaults only.
6. Otherwise read MINOR_FEATURE_0. If its MORE_MINOR_FEATURES bit is set, also read MINOR_FEATURE_1..5. Words 7..12
   (minor 6..11) are never read from hardware; they come only from a database entry.
7. Decode the specs registers (section 7, "Limits").

The "idle mask" used by every later idle check is all HI_IDLE_STATE bits except AXI_LP, or, on GC600 and GC300, exactly
TX | RA | SE | PA | SH | PE | DE | FE.

The vendor kernel driver (NXP's galcore, `hal/kernel/arch/gc_hal_kernel_hardware.c`, `_IdentifyHardwareByDatabase`)
identifies cores differently in these points:

- It excludes both GC420 and GC428 from the `model & 0x0400` normalisation (Linux excludes only GC420). Linux has no
  GC428 entry, so the difference only matters for a GC428.
- It reads one more feature register, HI_CHIP_MINOR_FEATURE_6 at 0x0DC, after the six that Linux reads (it is not in the
  Linux or Mesa register databases). It then takes every feature and limit from its own database (`gc_feature_database.h`,
  looked up by model, revision, product id, eco id and customer id) and never decodes HI_CHIP_SPECS*. No source decodes
  further feature words from registers, so chipMinorFeatures7..11 exist only in database entries.
- On FPGA builds it reads a "chip config" word at 0x5A0 whose low byte gives the number of live shader clusters
  (ClusterAliveMask = 0xFF >> (8 - n)).
- GC300 revision 0x2201 is fixed to 0x1051 under the same date/time condition as Linux.

User space then refines the feature set with the vendor database when it has an entry: first an entry marked
FormalRelease that matches model, revision, product id, eco id and customer id exactly; failing that, an entry not marked
FormalRelease that matches model, product id, eco id and customer id and whose revision equals the chip's with the low 4
bits ignored (`(rev & 0xFFF0)`). The vendor entry replaces the kernel feature words entirely (it carries about 800
one-bit flags and numeric limits such as USC size and result window size that the feature registers do not expose).
Mesa looks the entry up only when the kernel interface is 1.4 or newer (the first with the product, customer and eco
id parameters); without an entry it uses the kernel's feature words and limits instead, with the 512-instruction fix of
section 16. In both cases a set NO_ASTC flag clears TEXTURE_ASTC.

## 2. Sources

All facts were taken from these files; nothing was tested on hardware.

Linux 7.4-rc7 (commit 21eda3ea), `drivers/gpu/drm/etnaviv/`:

- `etnaviv_gpu.c`, `etnaviv_gpu.h`: identification, specs, feature fixups, reset, clocks, MLCG, pulse eater, linear window,
  FE start, interrupt handler, hang detection, runtime PM, thermal cooling.
- `etnaviv_hwdb.c`: kernel hardware database (9 entries).
- `etnaviv_buffer.c`, `etnaviv_buffer.h`: ring protocol, command encodings used by the kernel, pipe switch, MMU flush,
  sync points, suspend.
- `etnaviv_flop_reset.c`, `etnaviv_flop_reset.h`: PPU flop reset for GC8000 r6205.
- `etnaviv_iommu.c` (MMUv1), `etnaviv_iommu_v2.c` (MMUv2, secure PTA), `etnaviv_mmu.c`, `etnaviv_mmu.h`: page tables,
  address-space layout, restore and flush.
- `etnaviv_cmdbuf.c`, `etnaviv_cmdbuf.h`: command-buffer suballocator.
- `etnaviv_cmd_parser.c`: user command-stream validation for MMUv1.
- `etnaviv_sched.c`, `etnaviv_sched.h`: job timeout and hang handling.
- `etnaviv_perfmon.c`, `etnaviv_perfmon.h`: performance counter domains and signals.
- `etnaviv_dump.c`, `etnaviv_dump.h`: core dump format and register list.
- `etnaviv_drv.c`, `etnaviv_drv.h`, `etnaviv_gem.c`, `etnaviv_gem.h`, `etnaviv_gem_submit.c`, `etnaviv_gem_prime.c`:
  ioctls, DMA masks, buffer caching, submit validation, softpin, dma-buf.
- `state_hi.xml.h`, `state.xml.h`, `state_3d.xml.h`, `state_blt.xml.h`, `common.xml.h`, `cmdstream.xml.h`: register
  database (kernel copy; the only source of the HI, PM, MC, MMUv2 and DEC400EX blocks).
- `Kconfig`, `Makefile`: build options only.
- `include/uapi/drm/etnaviv_drm.h`: kernel-to-user interface.
- `Documentation/devicetree/bindings/gpu/vivante,gc.yaml`: device-tree binding.

Mesa 27.0.0-devel (commit 3a97c266):

- `src/etnaviv/hw/*.xml.h`: register database (`state.xml.h`, `state_3d.xml.h`, `state_blt.xml.h`, `texdesc_3d.xml.h`,
  `common.xml.h`, `common_3d.xml.h`, `cmdstream.xml.h`).
- `src/etnaviv/common/etna_core_info.h`, `src/etnaviv/common/etna_cs_encode.h`: feature enumeration, command encoders.
- `src/etnaviv/hwdb/etna_hwdb.c`, `hwdb.h.py`, `*/gc_feature_database.h` (allwinner, amlogic, d-robotics, eys3d, nxp, st):
  vendor feature database and lookup.
- `src/etnaviv/drm/etnaviv_gpu.c`: kernel feature word to driver feature mapping, limits.
- `src/etnaviv/layout/eil.h`, `eil_layout.c`, `eil_format.c`, `eil_format_table.yaml`, `README.md`: tiling selection,
  padding, level layout, tile-status sizing, format table.
- `src/etnaviv/isa/etnaviv.xml`: shader instruction encodings.
- `src/gallium/drivers/etnaviv/`: `etnaviv_screen.c` (limits), `etnaviv_context.c` (reset state, draw), `etnaviv_emit.c`,
  `etnaviv_emit.h` (state emission, flushes), `etnaviv_state.c` (framebuffer, viewport, MSAA), `etnaviv_rs.c` (RS
  engine), `etnaviv_blt.c` (BLT engine), `etnaviv_tiling.c` (4x4 tiling), `etnaviv_texture.c`, `etnaviv_texture_state.c`,
  `etnaviv_texture_desc.c` (samplers), `etnaviv_resource.c` (tile status, shared TS metadata), `etnaviv_shader.c`
  (linking, HALTI5 cache), `etnaviv_compiler_nir.c` (immediates, load balancing), `etnaviv_asm.c`, `etnaviv_asm.h`
  (operand rules), `etnaviv_translate.h`, `etnaviv_format.h`, `etnaviv_util.h` (fixed-point helpers),
  `etnaviv_internal.h`, `etnaviv_blend.c`, `etnaviv_uniforms.c` (uniform upload), `etnaviv_yuv.c`, `etnaviv_yuv.h` (YUV
  tiler).
- `include/drm-uapi/drm_fourcc.h`: Vivante format modifiers.

Other sources (they may disagree with the mainline drivers; each fact taken from them names them where it is stated):

- NXP's vendor kernel driver "galcore", `nxp-linux-imx` tree, `drivers/mxc/gpu-viv/hal/` (Vivante 2014-2024 code base):
  `kernel/arch/gc_hal_kernel_hardware.c` (identification, initialisation, reset, clock scaling, DVFS, fences, interrupt
  handler, MMU exception dump), `kernel/arch/gc_hal_kernel_hardware_waitlink_fe.c` (WAIT/LINK, END, EVENT, CHIP_SELECT,
  FE start), `kernel/arch/gc_hal_kernel_hardware_mc_fe.c` (multi-channel FE), `kernel/arch/gc_hal_kernel_hardware_async_fe.c`
  (asynchronous BLT front end), `kernel/arch/gc_hal_kernel_context.c` (pipe flush, SNAP_PAGES),
  `kernel/arch/gc_hal_kernel_hardware_func.c` and `gc_hal_kernel_hardware_func_flop_reset.c` (built-in command programs),
  `kernel/gc_hal_kernel_command.c`, `kernel/gc_hal_kernel_event.c` (submission, multi-core command buffers, WAIT_FENCE use),
  `kernel/gc_hal_kernel_mmu.c`, `kernel/gc_hal_kernel_mmu.h` (MMUv2 page sizes), `kernel/archvg/gc_hal_kernel_hardware_vg.c`
  and `gc_hal_kernel_hardware_command_vg.c` (GC355 VG core), `security_v1/gc_hal_ta_hardware.c` (trusted-application side
  of kernel-secure mode). The source writes register fields through expanded bit-field macros; the values here were read
  after collapsing those macros with a script.
- libdrm, `tests/etnaviv/state_2d.xml.h`, `cmdstream.xml.h` and `etnaviv_2d_test.c`: the 2D register database and a
  working 2D clear.
- The etna_viv project's hardware notes, `doc/hardware.md` on github.com/etnaviv/etna_viv (section "Texture tiling"), the
  document that `drm_fourcc.h` cites for the super-tiled layout.
- The etna_viv project's 2D register database with its documentation strings, `rnndb/state_2d.xml` on
  github.com/etnaviv/etna_viv: number formats of the stretch factors and filter kernels (section 13).

## 3. Hardware overview

```
              AHB (MMIO, 0x0000-0x3FFF)                 AXI master (memory)
                    |                                         ^
   +----------------v-------------------+                     |
   | HI  host interface, ids, IRQ, clocks|---------------+     |
   | PM  power / clock gating            |               |     |
   +----------------+--------------------+               |     |
                    |                                    v     |
   +-------+   +----v----+   +------+   +------+   +----------+-+
   |  FE   |-->| PA / SE |-->|  RA  |-->|  PS  |-->|   PE     |   MC + MMU (v1 or v2)
   | fetch |   | prim.   |   | rast.|   | pixel|   | pixel    |   memory controller,
   | cmds, |   | assembly|   |      |   | shad.|   | engine   |   per-client base / page table
   | verts |   | clip    |   +------+   +--+---+   +----+-----+
   +---+---+   +---------+                 |            |
       |       +---------+                 v            v
       +------>|   VS    |            +-------+    +---------+   +-----+
               | vertex  |            | TX/TE |    | TS      |   | RS  |  (resolve, pre-HALTI5)
               | shader  |            | NTE   |    | tile    |   | BLT |  (BLT engine, HALTI5)
               +---------+            +-------+    | status  |   +-----+
                                                   +---------+
   2D pipe: DE (drawing engine) behind the same FE, selected with GL_PIPE_SELECT.
```

- **FE (front end)** fetches the command stream from memory, decodes the commands of section 10, writes state, fetches
  vertices and indices (FE_VERTEX_* / NFE_* states), and synchronises the pipeline with semaphores and stalls.
- **VS / PS (SH)** are the shader cores (shader_core_count of them, each with thread_count threads and register_max
  temporaries per thread). Before HALTI5 the vertex and pixel programs live in on-chip instruction memories
  (VS_INST_MEM, PS_INST_MEM) or are fetched through an instruction cache from memory; HALTI5 cores always fetch from
  memory and share a unified shader cache (USC) between attribute/varying storage and other uses.
- **PA** (primitive assembly, clipping, viewport), **SE** (setup, scissor), **RA** (rasterizer, early Z, hierarchical Z),
  **PS** (pixel shader control), **PE** (pixel engine: depth, stencil, alpha test, blend, colour write, up to 8 render
  targets).
- **TE / NTE / TX** are the texture units: a 12-sampler register block (TE, HALTI < 1), a 32-sampler "new" block (NTE,
  HALTI1+) and the in-memory texture descriptors (HALTI5).
- **TS (tile status)** keeps 2 or 4 bits per colour/depth tile to mark tiles as cleared ("fast clear") or compressed.
  The PE reads and writes it when rendering; the sampler can read it (TEXTURE_TILED_READ); the RS or BLT engine
  resolves it.
- **RS (resolve)** copies, converts, tiles, untiles, downsamples (MSAA) and clears surfaces. HALTI5 cores replace it by
  the **BLT engine**, which also generates mipmaps and does in-place TS resolves.
- **MC** routes memory clients (FE, TX, PE, PEZ, RA) through either a linear window with per-client base addresses
  (MMUv1-era "MC 1.0"/"MC 2.0"), the MMUv1 page table, or the MMUv2 two-level page table.
- **HI** is the AHB slave: identification, clock control, soft reset, idle state, interrupt acknowledge and enable, AXI
  configuration and profiling counters. **PM** handles module-level clock gating and the pulse eater (frequency
  divider used for DVFS).
- Cores with several **pixel pipes** (pixel_pipes = 2 on the GC2000, GC3000 and several GC7000 entries of the databases)
  split every render target into two address ranges (one base address per pipe, "multi-tiled" or "split" layouts) unless
  the SINGLE_BUFFER feature is present.

## 4. Bus resources

| Resource | Description |
|---|---|
| MMIO | One register window (device-tree `reg`, the example node uses 0x4000 bytes). All offsets in this document are from its base. 32-bit accesses only. |
| IRQ | One level interrupt (device-tree `interrupts`). |
| Clocks | `bus` (AXI master), `core` (GPU core, required), `shader` (shader clock, needed with PIPE_3D), `reg` (AHB slave, only if it can be gated separately). Every one but `core` is optional. |
| Reset | One optional exclusive reset line (`resets`). |
| Power domain | Optional (`power-domains`, one). |
| Cooling | `#cooling-cells = 2`: the core registers as a thermal cooling device (section 15). |
| DMA | Bus addressing up to 40 bits for buffers; 32-bit coherent allocations (page tables, the MMUv2 bootstrap command buffer and the ring must lie below 4 GiB). Maximum scatter-gather segment 2 GiB. |

The device-tree compatible string is `vivante,gc`. Each GC core on a SoC (for example a 3D core and a separate 2D core)
is its own node; one driver instance binds all of them. The Linux core driver also carries a platform-device id table
with the single name `etnaviv-gpu,2d`, but nothing in the Linux tree registers a device of that name (no board file,
no device tree, no MFD child), so in practice every core is probed from a `vivante,gc` node. A driver of our own needs
only the device-tree match.

Clock enable order: reg, bus, core, shader; then deassert the reset line. With a reset line, wait 1 us (at least 32 core
cycles) before deasserting it and 1 us (at least 128 cycles) after it before the first AHB access. Disable order: assert
the reset first, then disable shader, core, bus, reg.

## 5. Register reference

The full map, with every field and value, is generated into [GCSeries.Registers.md](GCSeries.Registers.md). There are
two address spaces with overlapping offsets:

- the **MMIO window** (AHB slave), read and written by the CPU;
- the **state space**, written only through the FE LOAD_STATE command (and read by no one; there is no state readback).

MMIO registers:

| Range (byte offset) | Block |
|---|---|
| 0x000-0x0EC | HI: clock control, idle, AXI, interrupts, identification, specs, profiling |
| 0x100-0x10C | PM: power controls, module clock gating, pulse eater |
| 0x180-0x1DC | MMUv2: safe address, configuration, status, control, exception addresses, PTA index, AXI policy |
| 0x380-0x3A8 | MMUv2 secure and PTA registers, AHB control |
| 0x400-0x574 | MC: MMUv1 page-table bases, linear-window bases, debug, profiling selectors and counters, bus config, L2 |
| 0x654-0x670 | FE command start and DMA status (FE_COMMAND_ADDRESS, FE_COMMAND_CONTROL, FE_DMA_STATUS, FE_DMA_DEBUG_STATE, FE_DMA_ADDRESS, FE_DMA_LOW, FE_DMA_HIGH, FE_AUTO_FLUSH) |
| 0x800-0x808 | DEC400EX (two registers; see section 7 for the values the vendor driver writes) |

Further MMIO registers that only the vendor driver (galcore) touches; the Linux database either lacks them or names them
without fields:

| Offset | Use in galcore |
|---|---|
| 0x03C | HI_MEMORY_COUNTER_RESET: written 0xFFFFFFFF then 0 during initialisation (clears the HI memory counters) |
| 0x090 | HI_COMPRESSION_FLAGS (Linux names bit 6 DEC300): bits 1:0 set to 2 on GC2500 r5422 (galcore calls this the AXI switch "split to 64" mode); bit 6 set on NN cores that need the "reorder" fix |
| 0x09C | HI_CHIP_SPECS_4: on cores with the NN_SUPPORT_EFUSE feature, bits 22:17 give the number of active NN cores |
| 0x0D4 | HI_BLT_INTR: interrupt status of the asynchronous BLT front end (read clears; bit 31 is ignored), section 14 |
| 0x0D8 | Interrupt enable for the asynchronous front end (written 0xFFFFFFFF) |
| 0x0DC | HI_CHIP_MINOR_FEATURE_6 (feature word 7) |
| 0x110 | DVFS load reading of the pulse eater: four 8-bit fields, one per measured unit (section 15) |
| 0x114 | DVFS debug word: four 8-bit fields matching those of 0x110; where a field reads 1, galcore replaces the matching byte of the 0x110 reading with 1 |
| 0x130, 0x134 | Second pulse eater: period in bits 31:16 of 0x130, load reading in 0x134 (used only by an optional galcore build) |
| 0x154 | Shader control 0: galcore sets bits 3:0 = 1 on model 0x9200 r6304 |
| 0x500, 0x504 | Command start address and fetch count of the FE 2.0 front end of GC355 VG cores (section 13) |
| 0x5A0 | Chip configuration (FPGA builds only, section 1) |
| 0x5E8 | Q-channel control (bit 2 = reset), on cores with a Q-channel power interface |
| 0x2400-0x2BFC | Multi-channel FE descriptor rings (section 10) |
| 0x7DC, 0x7E0, 0x7E4 | Asynchronous BLT FE: command start, command end, free descriptor count in bits 6:0 (section 10; Mesa's database lists them as FE_DESC_START/END/AVAIL) |

MMUv2_CONFIGURATION (0x184), MMUv2_SAFE_ADDRESS (0x180) and MMUv2_PTA_CONFIG (0x1AC) are also loaded from the command
stream with LOAD_STATE, at the same offsets.

State space (lowest and highest offset of each block; blocks interleave):

| Block | Offsets | Contents |
|---|---|---|
| FE | 0x00600-0x007FC | Vertex elements, vertex streams, index buffer, primitive restart (pre-HALTI5 vertex fetch) |
| VS | 0x00800-0x15608 | Vertex shader control, inputs/outputs, VS_INST_MEM 0x04000 (1024 words), VS_UNIFORMS 0x05000 (1024 words), HALTI5 VS states |
| PS | 0x0087C-0x07FFC | Pixel shader control, PS_INST_MEM 0x06000, PS_UNIFORMS 0x07000 |
| CL | 0x00900-0x00960 | Compute dispatch (work sizes, kicker) |
| PA | 0x00A00-0x00AAC | Viewport, point size, clipping, varyings to PA |
| SE | 0x00C00-0x00C24 | Scissor, depth bias, clip |
| RA | 0x00E00-0x00E7C | Rasterizer control, MSAA tables, early/hierarchical Z |
| GS | 0x01100-0x01154 | Geometry shader (HALTI5) |
| PE | 0x01400-0x149DC | Depth/stencil/alpha/blend, colour format, render target addresses for up to 8 targets and 2 pipes |
| RS | 0x01600-0x0171C | Resolve engine |
| TS | 0x01650-0x01A9C | Tile status for colour, depth, samplers and extra render targets |
| YUV | 0x01678-0x0169C | YUV tiler (uses the RS) |
| TE | 0x02000-0x02C2C | 12 legacy samplers |
| CO | 0x03008-0x032E0 | Block named CO in the database: a kicker (CO_KICKER, 0x300C), an instruction-cache state (CO_ICACHE_UNK0304C), unnamed control states and arrays of 8 per-sampler states. No driver (Mesa, Linux, galcore's kernel) writes it, and no source says what unit it drives (chipMinorFeatures2 has a COMPOSITION bit and the etna_viv notes list a "composition" block, but nothing ties them to CO); leave it alone |
| GL | 0x03800-0x03C00 | Pipe select, events, semaphores, cache and MMU flush, API mode, varying setup, stall token |
| NTE | 0x10000-0x175FC | 32 samplers (HALTI1+), descriptor slots and controls (HALTI5) |
| BLT | 0x14000-0x14338 | BLT engine |
| NFE | 0x14600-0x17AFC | HALTI5 vertex streams and generic attributes |
| TCS, TES | 0x007C0-0x14B5C | Tessellation stages |
| TFB | 0x1C000-0x1CFFC | Transform feedback |
| SH | 0x00860-0x37FFC | Unified shader: SH_UNIFORMS 0x30000 (2048 words, HALTI1-4), SH_HALTI5_UNIFORMS 0x36000 and its mirror 0x34000 (2048 words each) |
| WD | 0x18404 | One state, WD_UNK18404, with a 2-bit field UNK0[1:0]; no driver writes it and no source names it (HI_IDLE_STATE has a WD idle bit 16) |



Key host-interface registers in detail:

| Offset | Register | Fields used by a driver |
|---|---|---|
| 0x000 | HI_CLOCK_CONTROL | CLK3D_DIS[0], CLK2D_DIS[1], FSCALE_VAL[8:2] (clock divider, 1..64), FSCALE_CMD_LOAD[9] (latch FSCALE_VAL), DISABLE_RAM_CLK_GATING[10], DISABLE_DEBUG_REGISTERS[11], SOFT_RESET[12], IDLE_3D[16] (ro), IDLE_2D[17] (ro), IDLE_VG[18] (ro), ISOLATE_GPU[19], DEBUG_PIXEL_PIPE[23:20] (pixel pipe whose counters the profiling registers show) |
| 0x004 | HI_IDLE_STATE (ro) | 1 = idle, per unit: FE[0], DE[1], PE[2], SH[3], PA[4], SE[5], RA[6], TX[7], VG[8], IM[9], FP[10], TS[11], BL[12], ASYNCFE[13], MC[14], PPA[15], WD[16], NN[17], TP[18], AXI_LP[31] |
| 0x008 | HI_AXI_CONFIG | AWID[3:0], ARID[7:4], AWCACHE[11:8], ARCACHE[15:12] |
| 0x00C | HI_AXI_STATUS (ro) | WR_ERR_ID[3:0], RD_ERR_ID[7:4], DET_WR_ERR[8], DET_RD_ERR[9] |
| 0x010 | HI_INTR_ACKNOWLEDGE (read clears) | INTR_VEC[29:0] (one bit per event id), MMU_EXCEPTION[30], AXI_BUS_ERROR[31] |
| 0x014 | HI_INTR_ENBL | INTR_ENBL_VEC[31:0], 1 = enabled |
| 0x048 | HI_CHIP_SPECS | STREAM_COUNT[3:0], REGISTER_MAX[7:4], THREAD_COUNT[11:8], VERTEX_CACHE_SIZE[16:12], SHADER_CORE_COUNT[24:20], PIXEL_PIPES[27:25], VERTEX_OUTPUT_BUFFER_SIZE[31:28] |
| 0x080 | HI_CHIP_SPECS_2 | BUFFER_SIZE[7:0], INSTRUCTION_COUNT[15:8], NUM_CONSTANTS[31:16] |
| 0x08C | HI_CHIP_SPECS_3 | GPU_CORE_COUNT[2:0], VARYINGS_COUNT[8:4] |
| 0x09C | HI_CHIP_SPECS_4 | STREAM_COUNT[16:12] |
| 0x100 | PM_POWER_CONTROLS | ENABLE_MODULE_CLOCK_GATING[0], DISABLE_STALL_MODULE_CLOCK_GATING[1], DISABLE_STARVE_MODULE_CLOCK_GATING[2], TURN_ON_COUNTER[7:4], TURN_OFF_COUNTER[31:16] |
| 0x104 | PM_MODULE_CONTROLS | DISABLE_MODULE_CLOCK_GATING_x (1 = gating off) for FE[0], DE[1], PE[2], SH[3], PA[4], SE[5], RA[6], TX[7], SH_EU[10], RA_EZ[16], RA_HZ[17], NN[22]; bit 15 is set by the kernel on older revisions but has no name |
| 0x10C | PM_PULSE_EATER | DISABLE[0], DVFS_PERIOD[15:8], INTERNAL_DFS[18]; single bits UNK16, UNK17, UNK19, UNK20, UNK22, UNK23 (bit 21 is not named). Galcore uses bits 7:1 as the shader clock scale (1..64) with bit 0 as its load strobe; see section 15 |
| 0x654 | FE_COMMAND_ADDRESS | GPU address of the first command |
| 0x658 | FE_COMMAND_CONTROL | PREFETCH[15:0] (number of 64-bit words to fetch first), ENABLE[16]; galcore also sets bits 21:20 = 2 when the host is big-endian (the endian mode of the command fetch; other values are not used) |
| 0x664 | FE_DMA_ADDRESS (ro) | Address the FE is fetching |
| 0x660 | FE_DMA_DEBUG_STATE (ro) | CMD_STATE[4:0] and other decoder states |

## 6. Access patterns

- **MMIO.** All register accesses are aligned 32-bit reads and writes. No register needs a read-modify-write lock beyond
  the driver's own serialisation.
- **FE status double read.** On some cores (GC7000 r6009 is the known one) the first read of any register from
  FE_DMA_STATUS (0x65C) through FE_AUTO_FLUSH (0x670) returns stale data: read each of them twice and use the second value.
- **Relocated power registers.** On GC300 with revision < 0x2000 the PM block (0x100-0x10F) sits 0x100 higher (0x200-0x20F).
- **Posted power writes.** After writing a PM register, read the same register back before going on (the write must have
  reached the core before the next step of the reset or gating sequence).
- **State writes.** Everything outside HI, PM, MC and the MMIO-only MMUv2 registers is pipeline state, written with the
  FE LOAD_STATE command (section 10). The OFFSET field of LOAD_STATE is the byte offset divided by 4, so the state at
  byte offset 0x3804 is written with OFFSET 0xE01. One LOAD_STATE can write up to 1023 consecutive states.
- **Masked fields.** Many 3D states carry a `<FIELD>_MASK` bit next to a field. A field is written only when its mask bit
  is 0; with the mask bit 1 the field keeps its current value. A driver that writes whole registers sets every mask bit
  to 0 (for example PE_COLOR_FORMAT uses FORMAT_MASK = 1 to leave the 4-bit FORMAT field alone while writing FORMAT_EXT,
  and PS_MSAA_CONFIG is written with all mask bits 1 except those of the fields being changed).
- **Fixed-point states.** LOAD_STATE has a FIXP bit (bit 26); with it set, the data words are converted from 16.16 fixed
  point. Several viewport and scissor states are written in fixed point (section 11).
- **Profiling counters.** Each MC_PROFILE_*_READ register shows the counter selected by the matching field of
  MC_PROFILE_CONFIG0..3; per-pixel-pipe counters show the pipe selected by HI_CLOCK_CONTROL.DEBUG_PIXEL_PIPE.

## 7. Initialization

### Limits

After identification, when MORE_MINOR_FEATURES was set, decode HI_CHIP_SPECS, _2, _3, _4. Then fill defaults for zero
fields (this applies also when the specs were not read):

| Limit | Rule |
|---|---|
| stream_count | SPECS_4.STREAM_COUNT if non-zero, else SPECS.STREAM_COUNT; if still 0: 4 when model >= 0x1000, else 1 |
| register_max (temporaries per thread) | 1 << SPECS.REGISTER_MAX; if 0: 32 on GC400, else 64 |
| thread_count | 1 << SPECS.THREAD_COUNT; if 0: 64 on GC400, 128 on GC500 and GC530, else 256 |
| vertex_cache_size | SPECS.VERTEX_CACHE_SIZE; if 0: 8 |
| shader_core_count | SPECS.SHADER_CORE_COUNT; if 0: 2 when model >= 0x1000, else 1 |
| pixel_pipes | SPECS.PIXEL_PIPES; if 0: 1 |
| vertex_output_buffer_size | 1 << SPECS.VERTEX_OUTPUT_BUFFER_SIZE; if 0: on GC400 512 for revision < 0x4000, 256 for < 0x4200, else 128; other models 512 |
| buffer_size | SPECS_2.BUFFER_SIZE (no default) |
| instruction_count | SPECS_2.INSTRUCTION_COUNT 0: 512 on GC2000 r5108 and GC880, else 256; 1: 1024; 2: 2048; any other value: 256 |
| num_constants | SPECS_2.NUM_CONSTANTS; if 0: 168 |
| varyings_count | SPECS_3.VARYINGS_COUNT; if 0: 12 with HALTI0, else 8 |

Then subtract 1 from varyings_count for these model/revision pairs (on them the position output occupies two varying
slots, so one fewer is left for user varyings): 0x5000/0x5434,
0x4000/0x5222, 0x4000/0x5245, 0x4000/0x5208, 0x3000/0x5435, 0x2200/0x5244, 0x2100/0x5108, 0x2000/0x5108, 0x1500/0x5246,
0x880/0x5107, 0x880/0x5106.

Limits that the 3D driver derives from the features (Mesa; they are driver choices that match what the hardware takes):

| Limit | Rule |
|---|---|
| VS outputs | 32 on HALTI5, else 16 (vec4 registers) |
| Varyings | min(16, varyings_count, VS outputs - 1); one output slot carries the position |
| Texture size / render-target size | 8192 with TEXTURE_8K / RENDERTARGET_8K, else 2048 |
| Vertex elements | 16 with HALTI0, else 10 (the register map allows 12; 10 is the safe value) |
| Samplers | HALTI1 and later: 16 fragment + 16 vertex, vertex samplers from index 16; older: 8 fragment + 4 vertex from index 8; GC400: no vertex samplers. A single shared pool (UNIFIED_SAMPLERS) is used only on HALTI5 cores in texture-descriptor mode |
| Shader instructions without a vendor-database entry | when INSTRUCTION_CACHE is set and instruction_count < 512, use 512 |

Further decisions made at probe time:

- MMU generation: MMUv2 when chipMinorFeatures1.MMU_VERSION (bit 28) is set, MMUv1 otherwise. All cores driven by one
  driver instance must use the same generation (they share one address space manager).
- Security mode: "kernel-secure" when chipMinorFeatures7.BIT_SECURITY (bit 21) and chipMinorFeatures10.SECURITY_AHB
  (bit 14) are both set; otherwise "none". In kernel-secure mode the MMU and FE start use the secure registers (sections
  9 and 10).
- PPU flop reset: required on GC8000 revision 0x6205 (and, as an option, on any core with PIPE_3D); see below.
- Cores with NN cores (NPU) are reported as experimental; see [VipNpu.md](VipNpu.md).

### Power-up and reset

Enable the clocks (section 4). Then soft-reset the core. Repeat the following until it succeeds, for at most 1 second;
if it never succeeds, the core is unusable (EBUSY):

1. Write PM_POWER_CONTROLS = 0 (disable module clock gating) and read it back.
2. Pulse eater: take 0x01590880 | bit 17, write it to PM_PULSE_EATER, then OR in bit 0 (DISABLE) and write again, reading
   it back.
3. Clock: compute fscale = 1 << (6 - freq_scale) (freq_scale is the thermal throttle step, 0 when cool). Write
   HI_CLOCK_CONTROL = FSCALE_VAL(fscale) | FSCALE_CMD_LOAD, then the same value without FSCALE_CMD_LOAD.
4. Set ISOLATE_GPU in HI_CLOCK_CONTROL.
5. In kernel-secure mode write MMUv2_AHB_CONTROL = RESET; otherwise set SOFT_RESET in HI_CLOCK_CONTROL.
6. Wait 10 to 20 us.
7. Clear SOFT_RESET; then clear ISOLATE_GPU.
8. Read HI_IDLE_STATE; if (idle & idle_mask) != idle_mask, retry from step 1.
9. Read HI_CLOCK_CONTROL; if IDLE_3D or IDLE_2D is clear, retry.
10. On an MMUv2 core, read MMUv2_SEC_CONTROL (kernel-secure) or MMUv2_CONTROL; if ENABLE is still set the reset did not
    take, retry.
11. Done: clear DISABLE_DEBUG_REGISTERS in HI_CLOCK_CONTROL so the debug and profiling registers read correctly.

After a successful reset, set the clock (below) and forget all MMU and pipe state: the next submission must restore the
MMU and re-select a pipe.

The vendor driver's reset (galcore `_ResetGPU`) is the same sequence with these differences:

- Pulse eater: it writes 0x015B0880 (its base value, which already has bit 17 set; the same word as Linux's
  0x01590880 | bit 17), then the same with bit 0 set, then without bit 0 again, so bit 0 is pulsed rather than left set.
- Clock: HI_CLOCK_CONTROL = 0x00070B00 (0x00070900 with FSCALE_CMD_LOAD), then 0x00070900: FSCALE_VAL = 64 (full speed)
  and DISABLE_DEBUG_REGISTERS set; bits 18:16 are the read-only idle bits. It then waits 1 ms for the clock to settle.
- On a 2D core with DEC400EX compression it also sets bit 4 (soft reset) of DEC400EX register 0x800 before the core
  reset.
- With a Q-channel power interface it sets bit 2 of 0x5E8 together with the soft reset.
- It sets and releases the soft reset with no delay in between (10 ms in FPGA builds) and then waits 1 ms after the
  release (Linux holds it 10 to 20 us). On cores with SECURITY_AHB in galcore's "secure in normal world" mode it toggles
  bit 0 of MMUv2_AHB_CONTROL (0x3A8) instead of SOFT_RESET.
- It checks HI_IDLE_STATE bit 0 (FE idle) only, then IDLE_3D and IDLE_2D, then MMU enable (MMUv2_SEC_CONTROL in secure
  mode, MMUv2_CONTROL otherwise), and it repeats the whole sequence until two resets in all have passed every check (a failed attempt does not reset the
  count).
- Cores with revision below 0x4600 have no ISOLATE_GPU bit according to galcore, which refuses a soft reset on them when
  its OS layer cannot reset the core another way.

### Clock setting

- On cores with chipMinorFeatures2.DYNAMIC_FREQUENCY_SCALING (bit 14) the clock is set by the SoC: program the core and
  shader clock rates to base_rate >> freq_scale.
- Otherwise divide internally: write HI_CLOCK_CONTROL with FSCALE_VAL = 1 << (6 - freq_scale), first with
  FSCALE_CMD_LOAD, then without (other bits as read).
- WAIT delay used by the idle loop: fe_waitcycles = clamp(core_rate >> (15 - freq_scale), 200, 0xFFFF), which keeps the
  FE polling latency near 30 us.

### Hardware initialisation (after every reset and every resume)

1. GC320 revision 0x5007 or 0x5220 whose HI_CHIP_TIME is not 0x2062400: read MC_DEBUG_MEMORY, set its low byte to 0x0C
   (r5007) or 0x08 (r5220), write it back.
2. Module-level clock gating: read PM_POWER_CONTROLS, set ENABLE_MODULE_CLOCK_GATING, and on revisions 0x4301 and
   0x4302 also DISABLE_STALL_MODULE_CLOCK_GATING; write it back. Read PM_MODULE_CONTROLS and set these "disable gating"
   bits, then write it and read it back:
   - PA, when model >= GC400, model != GC420 and chipMinorFeatures3.BUG_FIXES12 (bit 15) is clear;
   - PE, when revision < 0x5000, chipMinorFeatures0.HZ (bit 27) is set and chipMinorFeatures1.DISABLE_PE_GATING (bit 9)
     is clear;
   - bit 15 (no name; meaning unknown), when revision < 0x5422;
   - TX, on 0x4000/0x5222, 0x2000/0x5108, 0x7000/0x6202, 0x7000/0x6203;
   - SE and RA, on 0x7000/0x6202;
   - SH_EU, on 0x8000/0x7200, 0x8000/0x8002, 0x9200/0x6304;
   - RA_HZ and RA_EZ, always.
3. HI_AXI_CONFIG = AWCACHE(2) | ARCACHE(2) ("cacheable, no allocate"; without it an i.MX6 SoC locks up).
4. GC2000 revision 0x5108: MC_BUS_CONFIG FE_BUS_CONFIG = 1, TX_BUS_CONFIG = 0 (read-modify-write).
5. Kernel-secure mode: set MMUv2_AHB_CONTROL.NONSEC_ACCESS (read-modify-write).
6. Pulse eater: start from 0x01590880 (the register is not readable on all cores, so this base value replaces the read).
   On 0x4000/0x5208 and 0x4000/0x5222 set bit 23. On 0x1000/0x5039 and 0x1000/0x5040 clear bit 16 and set bit 17. On
   revisions > 0x5420 with PIPE_3D, instead read the register and set bit 18 (INTERNAL_DFS, disables internal DFS). Write
   it and read it back.
7. HI_INTR_ENBL = 0xFFFFFFFF.

The front end is not started here; it starts on the first submission (section 10), after the MMU has been restored.

The vendor driver's initialisation (galcore `gckHARDWARE_InitializeHardware`) differs from the list above as follows.
Where the two disagree, the Linux driver keeps its own values; a new driver should start with Linux's (which are tested
by the open stack) and try the vendor's on a core that misbehaves.

| Item | Linux | Galcore |
|---|---|---|
| ISOLATE_GPU and DISABLE_DEBUG_REGISTERS | cleared at the end of the reset | cleared again at the start of initialisation |
| HI_MEMORY_COUNTER_RESET (0x03C) | not written | 0xFFFFFFFF, then 0 |
| Linear-window bases | written at MMUv1 restore | MC_MEMORY_BASE_ADDR_FE, _RA, _TX, _PEZ, _PE written here on MMUv1 cores (galcore's MMU version 0) |
| PM_MODULE_CONTROLS PE bit | revision < 0x5000, HZ set, DISABLE_PE_GATING clear | revision < 0x5000, HZ set, BUG_FIXES4 clear |
| Bit 15 | revision < 0x5422 | revision < 0x5422, or the core lacks HALTI2 |
| TX bit | 0x4000/0x5222, 0x2000/0x5108, 0x7000/0x6202, 0x7000/0x6203 | also 0x7000/0x6009, 0x6204, 0x6205, 0x6212, 0x6214, 0x600/0x4653, 0x8000/0x6201, 0x8000/0x6204, and any HALTI5 descriptor core without TX_DESC_CACHE_CLOCKGATE_FIX |
| SE and RA bits | 0x7000/0x6202 | RA also on HALTI5 cores without RA_CG_FIX; 0x7000/0x6202 additionally clears ENABLE_MODULE_CLOCK_GATING in PM_POWER_CONTROLS |
| SH bit (3) | never | HALTI5 cores without SH_CLOCK_GATE_FIX, and 0x9200/0x6304 |
| Bit 22 (named NN by Linux) | never | cores with NEW_GPIPE but without GPIPE_CLOCK_GATE_FIX |
| SH_EU bit (10) | 0x8000/0x7200, 0x8000/0x8002, 0x9200/0x6304 | the same three |
| HI_AXI_CONFIG = 0x2200 | every core | only 0x2000/0x5108, 0x2000/0xFFFF5450, 0x320/0x5007, 0x320/0x5303, 0x880/0x5106, 0x400/0x4645 |
| MC_DEBUG_MEMORY (0x414) bits 7:0 | GC320 r5007/r5220: 0x0C/0x08 | the same values, named "maximum outstanding reads" (also unless CHIP_TIME = 0x2062400); 0x10 on GC880 r5107; sets bit 12 (galcore: "disable HZ-L2") on 0x1000/0x5035 |
| MC_BUS_CONFIG on 0x2000/0x5108 | FE_BUS_CONFIG[3:0] = 1, TX_BUS_CONFIG[7:4] = 0 | bit 3 = 1 and bit 7 = 0, other bits kept |
| PM_PULSE_EATER base | 0x01590880 | 0x015B0880 (bit 17 set). On 0x4000/0x5208 and 0x5222 galcore writes 0x01DB0880; on 0x1000/0x5039, 0x1000/0x5040 and also 0x2000/0x5140 it writes 0x015A0880 (bit 16 clear, bit 17 set) |
| Pulse eater on revision > 0x5420 with PIPE_3D | read, set bit 18 | read, clear bit 16, set bit 17, and set bit 18 only in DVFS builds |
| Shader clock scale | not used | on 0x7000/0x6203, 0x6204, 0x6214 and 0x8000/0x8002, when the shader scale is not 64: PM_PULSE_EATER bits 7:1 = scale, bit 16 = 0, bit 17 = 1, strobe bit 0 |
| DEC400EX (0x800, 0x808) | not written | on cores with DEC400EX compression: 0x800 = 0x02010188 (0x0201018A with bit 1 cleared); 0x808 = 0x003FC104 (0x003FC810 with bits 6:0 = 4 and bits 13:7 = 2). The fields have no names in any source |
| AXI FE APB registers | not written | on cores with the AXI_FE feature: APB window + 0x28 = 2 and + 0x2C = 2 |
| HI_COMPRESSION_FLAGS (0x090) | not written | GC2500 r5422: bits 1:0 = 2 (AXI switch "split to 64" mode) |
| GPU timeout | 500 ms per job | GC880 r5106: 140 s |

Galcore also programs the AXI policy ids (MMUv2 AXI policy registers) through `_ConfigurePolicyID` and the NN cluster
power control; both concern NPU configurations (see [VipNpu.md](VipNpu.md)).

### Linear window (MC base addresses)

Cores route memory either through a page table or through a linear window: GPU address = physical address -
memory_base. Choose memory_base once at driver load, from the physical address of the command-buffer area rounded down to
128 MiB (cmdbuf_paddr):

- If the core has no PIPE_3D, or has chipMinorFeatures0.MC20 (bit 22), or has an MMUv2:
  memory_base = 2 GiB when cmdbuf_paddr >= 2 GiB, else memory_base = cmdbuf_paddr.
- Otherwise (memory controller 1.0, 3D core): if cmdbuf_paddr + 128 MiB >= 2 GiB, set memory_base = 2 GiB and disable
  FAST_CLEAR (the MC1.0 tile-status client ignores the window offset, so the TS and the pixel engine would see different
  memory); else leave memory_base = 0, so that no offset is needed at all.
- Mesa is stricter than the kernel: it turns FAST_CLEAR off on every core that has neither MC20 nor MMU_VERSION,
  whatever memory_base is, because user space cannot tell whether the kernel chose an offset.

memory_base is written to MC_MEMORY_BASE_ADDR_RA, _FE, _TX, _PEZ and _PE when an MMUv1 context is restored.

### PPU flop reset (GC8000 r6205)

GC8000 revision 0x6205 needs its shader "flops" reset by running a tiny OpenCL-style kernel each time the FE is started
from the idle loop. Prepare once, in memory the GPU can read (it is placed in the command-buffer area):

- an input image of 64 x 6 bytes with a stride of 64 (384 bytes at offset 0), filled with 0x01010101;
- an output image of the same size at offset 384;
- a 16-dword shader at offset 768: `0x78011779 0x39000804 0x00A90050 0x00000000`, `0x78021779 0x39000804 0x00A90050
  0x00000000`, `0xB8017145 0x390018FC 0x01C90140 0x40390028`, `0x380007BA 0x39001804 0x00A90050 0x00390018` (two
  img_load.u8, one dp2x8, one img_store.u8).

At the head of the ring, before the first WAIT, emit (each line one LOAD_STATE unless noted):

1. GL_API_MODE = OPENCL; SEM FE->PE; STALL FE->PE.
2. SH_HALTI5_UNIFORMS(0..3) = input address, 64 (stride), 64 | 6 << 16 (size), 0x444051F0; then the padding word
   0xFFFFFFFF (the LOAD_STATE has COUNT 4, the fifth word only fills the 64-bit slot).
3. SH_HALTI5_UNIFORMS(4..7) = output address, 64, 64 | 6 << 16, 0x444051F0; padding word 0xFFFFFFFF.
4. CL_CONFIG = DIMENSIONS(2) | VALUE_ORDER(3); VS_ICACHE_INVALIDATE = 0x1F; PS_VARYING_NUM_COMPONENTS(0) = 0;
   PS_TEMP_REGISTER_CONTROL = 3; PS_SAMPLER_BASE = 0; PS_UNIFORM_BASE = 0; PS_NEWRANGE_LOW = 0; PS_NEWRANGE_HIGH = 4
   (shader bytes / 16); PS_INST_ADDR = shader address; SH_CONFIG = RTNE_ROUNDING; VS_ICACHE_CONTROL = ENABLE;
   PS_ICACHE_COUNT = 3; PS_INPUT_COUNT = 0x1F01; VS_HALTI5_UNK008A0 = 0; PA_VS_OUTPUT_COUNT = 0;
   GL_VARYING_TOTAL_COMPONENTS = 0; PS_CONTROL_EXT = 0; VS_OUTPUT_COUNT = 1; GL_HALTI5_SH_SPECIALS = 0;
   PS_ICACHE_PREFETCH = 0; CL_UNK00924 = 0; CL_THREAD_ALLOCATION = 1; CL_GLOBAL_WORK_OFFSET_X/Y/Z = 0.
5. One LOAD_STATE with COUNT 9 at CL_WORKGROUP_COUNT_X: 0xF, 5, 0xFFFFFFFF, 0, 0, 0x3FF, 0, 4, 1, then padding 0.
6. CL_KICKER = 0xBADABEEB (starts the kernel).
7. GL_FLUSH_CACHE = SHADER_L1 | UNK10 | UNK11.

The registers VS_HALTI5_UNK008A0, VS_ICACHE_CONTROL (0x868), PS_NEWRANGE_HIGH (0x1090) and CL_CONFIG.DIMENSIONS appear
only in the Linux copy of the register database (listed at the end of the Registers companion).

## 8. Firmware

None. The GC cores have no loadable microcode; the FE executes the command stream directly. The vendor kernel driver
(galcore `gc_hal_kernel_hardware_func.c`, `gc_hal_kernel_hardware_func_flop_reset.c`) carries a few built-in command
programs instead, which it runs after initialisation: the MMU bootstrap, a cache flush, the flop reset of section 7 (in
PPU, NN and TP variants for NPU cores) and, in builds with `gcdRESET_USC2`, a USC reset that runs a small shader on all
cores (CHIP_SELECT 0xFFFF) and loads 20 uniform words at 0x36000. These are ordinary command streams and shaders, not
firmware images; only the flop reset is needed by the open drivers.

## 9. Memory management

### Address spaces

| Generation | Who | Translation |
|---|---|---|
| No MMU / linear | 2D-only cores and every core for buffers below 2 GiB GPU address | GPU address = physical - memory_base, window size 2 GiB |
| MMUv1 | Cores without MMU_VERSION | One page table for all clients, covering GPU addresses 0x80000000-0xFFFFFFFF; addresses below 0x80000000 use the linear window |
| MMUv2 | Cores with MMU_VERSION | Two-level page table, 4 KiB pages, 32-bit GPU addresses, one table per process (context); optional secure page-table array (PTA) |

A scratch "bad page" of 4 KiB filled with the pattern 0xDEAD55AA backs every unmapped address (MMUv1 empty entries point
at it; MMUv2 uses it as the safe address). Reads of unmapped memory therefore return 0xDEAD55AA.

### MMUv1

- The page table is 2 MiB of 32-bit entries (512 Ki entries), each the physical address of one 4 KiB page, indexing GPU
  addresses 0x80000000 + n * 4 KiB. Unused entries hold the bad page address. The table must be in 32-bit memory.
- Restore (after reset, before starting the FE): write memory_base to MC_MEMORY_BASE_ADDR_RA, _FE, _TX, _PEZ, _PE and the
  table's physical address to MC_MMU_FE_PAGE_TABLE, _TX_, _PE_, _PEZ_ and _RA_PAGE_TABLE. There is one context for
  all processes.
- A buffer made of one contiguous segment whose address fits the window ((dma - memory_base) < 0x80000000 - length) may be
  used without a page-table entry, at GPU address dma - memory_base; user space can force translation with
  ETNA_BO_FORCE_MMU.
- Command buffers must be reachable through the linear window (GPU address < 0x80000000): the FE of these cores reads
  commands without translation.
- TLB flush, in the command stream: LOAD_STATE GL_FLUSH_MMU = FLUSH_FEMMU | FLUSH_UNK1 | FLUSH_UNK2 | FLUSH_PEMMU |
  FLUSH_UNK4 (0x1F).

### MMUv2

- Two levels: the master TLB (MTLB) is one 4 KiB page of 1024 32-bit entries indexed by GPU address bits 31:22; each
  slave TLB (STLB) is one 4 KiB page of 1024 entries indexed by bits 21:12. Mode MODE4_K (4 KiB pages) is the only one
  used.
- Entry format (MTLB and STLB): bit 0 PRESENT, bit 1 EXCEPTION, bit 2 WRITEABLE, bits 11:4 physical address bits 39:32,
  bits 31:12 physical address bits 31:12. An MTLB entry is the STLB's physical address | PRESENT. An empty entry is
  EXCEPTION (0x2) so that an access raises an MMU exception (section 14). Read-only pages leave WRITEABLE clear.
- The usable address space is 4 KiB to 4 GiB - 4 KiB. The Linux driver keeps 0 to 4 MiB for its own mappings (the
  command-buffer area, which must fit below 4 MiB) and lets user space choose addresses from 4 MiB up ("softpin").
- The MTLB and STLBs must be in 32-bit physical memory (MMUv2_CONFIGURATION.ADDRESS holds bits 31:10).

Page sizes and the other MTLB modes, as the vendor driver uses them (galcore `gc_hal_kernel_mmu.h`,
`gc_hal_kernel_mmu.c`; Linux uses only 4 KiB pages in 4K mode):

- MTLB entry bits 3:2 give the page size of the STLB it points to: 0 = 4 KiB, 1 = 64 KiB, 2 = 1 MiB, 3 = 16 MiB. In
  4K mode an STLB for 64 KiB pages has 64 entries and one for 1 MiB pages 4 entries (in 1K mode 256 and 16, since one
  MTLB entry then covers 16 MiB); galcore's 32-bit build gives a 16 MiB-page STLB 16 entries. Entries are 32-bit, in the same
  format as a 4 KiB entry; the page address then needs the larger alignment. Galcore writes MTLB entry 0 as 0x8
  (1 MiB pages, not present, no exception) and keeps the first 16 MiB of GPU address space reserved; its flat mappings
  of physically contiguous ranges use the largest of these page sizes that fits.
- MMUv2_CONFIGURATION MODE: 4K mode (0) splits a 32-bit address as MTLB index 31:22 / STLB index 21:12 for 4 KiB pages,
  with a 4 KiB MTLB; 1K mode (1) uses MTLB index 31:24 (256 entries, a 1 KiB MTLB, 1 KiB-aligned) and STLB index 23:12
  (4096 entries, 16 KiB). In 4K mode the MTLB must be 4 KiB aligned.
- Cores with a 40-bit virtual address space (database VIRTUAL_ADDRESS_BITS > 32) use MTLB index bits 39:30 in galcore's
  40-bit build; Linux does not support them.
- STLB bit 2 (WRITEABLE) clear makes a page read-only; galcore sets EXCEPTION (bit 1) as well on such pages when it wants
  writes to fault.

Non-secure restore, run once after every reset (if MMUv2_CONTROL.ENABLE already reads 1, the state survived and nothing
is done). The MMU is still off, so the FE fetches this bootstrap stream at its physical address:

1. Build at the start of the ring, for each pipe the core has (PIPE_3D, then PIPE_2D): LOAD_STATE GL_PIPE_SELECT =
   pipe; LOAD_STATE MMUv2_CONFIGURATION = MTLB physical address | MODE4_K; LOAD_STATE MMUv2_SAFE_ADDRESS = bad page
   physical address; SEM FE->PE; STALL FE->PE. Close with END.
2. Start the FE at the stream's physical address (prefetch = stream length in 64-bit words).
3. Wait for the idle mask, at most 100 ms.
4. Write MMUv2_CONTROL = ENABLE.

Secure restore (kernel-secure mode; skip if MMUv2_SEC_CONTROL.ENABLE reads 1):

1. Allocate once a page-table array (PTA) of 4 KiB = 512 64-bit entries; each context gets an index.
2. Write MMUv2_PTA_ADDRESS_LOW/HIGH = PTA physical address and MMUv2_PTA_CONTROL = ENABLE.
3. Write MMUv2_NONSEC_SAFE_ADDR_LOW and MMUv2_SEC_SAFE_ADDR_LOW = bad page address bits 31:0, and
   MMUv2_SAFE_ADDRESS_CONFIG = NON_SEC_SAFE_ADDR_HIGH(bits 39:32) | SEC_SAFE_ADDR_HIGH(bits 39:32).
4. Store PTA[index] = MTLB physical address | MODE4_K.
5. Bootstrap stream: LOAD_STATE MMUv2_PTA_CONFIG = INDEX(index); END. Start the FE at its physical address, wait idle
   (100 ms), write MMUv2_SEC_CONTROL = ENABLE.

The secure side. On SoCs where the secure registers are reserved to the secure world, a trusted application owns them
and the normal-world driver only asks it to start command buffers. Galcore's trusted application (`security_v1/
gc_hal_ta_hardware.c`, with `gc_hal_ta_mmu.c`) does the following, which is also the full layout of a PTA entry:

1. At construction it writes HI_CLOCK_CONTROL = 0x00070900 (full speed, debug registers off).
2. It allocates the PTA and a small command buffer in secure memory, and builds the bootstrap there: LOAD_STATE
   MMUv2_PTA_CONFIG with INDEX = 0 and bit 16 = 0, then END (with a zero second word).
3. PTA entry n is 64 bits: low word = MTLB physical address bits 31:0 OR the mode in bit 0 (0 = 4K mode, MTLB 4 KiB
   aligned; 1 = 1K mode, MTLB 1 KiB aligned); high word = MTLB physical address bits 39:32 in bits 7:0 (higher bits must
   be 0), plus bit 8 set for the TA's own (secure) context.
4. MMUv2_PTA_ADDRESS_LOW/HIGH = PTA physical address; MMUv2_PTA_CONTROL = 1; MMUv2_SEC_SAFE_ADDR_LOW = secure safe page
   bits 31:0; MMUv2_NONSEC_SAFE_ADDR_LOW = non-secure safe page bits 31:0; MMUv2_SAFE_ADDRESS_CONFIG with
   SEC_SAFE_ADDR_HIGH[23:16] and NON_SEC_SAFE_ADDR_HIGH[7:0] (galcore fills both from the secure page's high bits) and
   bits 15 and 31 clear. Safe pages must lie below 2^40.
5. Start the bootstrap: HI_INTR_ENBL = 0xFFFFFFFF, FE_COMMAND_ADDRESS = address, MMUv2_SEC_COMMAND_CONTROL = ENABLE |
   PREFETCH((bytes + 7) / 8). Poll HI_IDLE_STATE bit 0 with a doubling delay from 1 ms.
6. MMUv2_SEC_CONTROL = ENABLE.
7. Later command buffers from the normal world are started by the TA in the same way (step 5), with the address the
   normal-world driver passes in its request. MMU exceptions are read from MMUv2_SEC_STATUS (0x384, decoded as four
   4-bit codes, the same as MMUv2_STATUS) and the single MMUv2_SEC_EXCEPTION_ADDR (0x380).

In galcore's "secure in normal world" mode (SECURITY_AHB present, no TA) the normal-world kernel does all of this
itself, as Linux does, and starts command buffers by writing both FE_COMMAND_CONTROL and MMUv2_SEC_COMMAND_CONTROL; at
initialisation it writes MMUv2_AHB_CONTROL = NONSEC_ACCESS (bit 1).

TLB flush and context switch, in the command stream (3 x 64-bit words, plus 1 for a PTA load):

- Kernel-secure and switching context: LOAD_STATE MMUv2_PTA_CONFIG = INDEX(new index).
- LOAD_STATE MMUv2_CONFIGURATION = MODE_MASK | FLUSH (bit 4), OR'ed with the new MTLB address in non-secure mode
  (MODE_MASK set keeps the page-size mode unchanged).
- SEM FE->PE; STALL FE->PE.

A flush is needed whenever a mapping was removed or changed since the last submission on this core, and on every
context switch.

### Buffers and caching

Buffer objects are 4 KiB-aligned. Their CPU mapping type is chosen by the creator: cached (ETNA_BO_CACHED), write-combined
(ETNA_BO_WC) or uncached. The GPU is not coherent with CPU caches: a cached buffer must be cleaned before GPU use and
invalidated after GPU writes (CPU_PREP/CPU_FINI in the uAPI). User memory can be imported (USERPTR) if page-aligned.

### Command-buffer area

The kernel keeps all command buffers (its ring and copies of user streams) in one 512 KiB write-combined area allocated
in 32-bit memory, split into 4 KiB granules, handing out power-of-two runs of granules (and waiting up to 10 s for
space). The ring is one 4 KiB buffer from this area. A user stream is copied in with ALIGN(size, 8) + 8 bytes, the extra
8 bytes holding the LINK back to the ring. On MMUv1 the area is used through the linear window; on MMUv2 it is mapped
read-only into every context at the same address below 4 MiB.

## 10. Command submission

### Front-end commands

The FE reads a stream of 32-bit little-endian words. Every command starts with a header word whose bits 31:27 are the
opcode, and every command occupies a whole number of 64-bit slots (pad with a zero word when the length is odd). The
stream must be 8-byte aligned.

| Opcode | Command | Header fields | Following words | Length (words) |
|---|---|---|---|---|
| 0x01 | LOAD_STATE | OFFSET[15:0] (state byte offset / 4), COUNT[25:16] (number of states, at most 1023), FIXP[26] | COUNT values for OFFSET, OFFSET+1, ... | ALIGN(1 + COUNT, 2) |
| 0x02 | END | EVENT_ID[4:0], EVENT_ENABLE[8] | none | 2 (1 + pad) |
| 0x03 | NOP | none | pad | 2 |
| 0x04 | DRAW_2D | COUNT[15:8] (rectangles, 0 = 256), DATA_COUNT[26:16] (inline data words; the open drivers leave it 0) | one pad word, then per rectangle TOP_LEFT (X[15:0], Y[31:16]) and BOTTOM_RIGHT (X, Y) | 2 + 2 x COUNT (+ data) |
| 0x05 | DRAW_PRIMITIVES | none | TYPE[7:0] (primitive type), START (first vertex), COUNT (primitives) | 4 |
| 0x06 | DRAW_INDEXED_PRIMITIVES | none | TYPE[7:0], START (first index), COUNT (primitives), OFFSET (added to each index, the "base vertex") | 6 (5 + pad) |
| 0x07 | WAIT | DELAY[15:0] (cycles) | pad | 2 |
| 0x08 | LINK | PREFETCH[15:0] (64-bit words to fetch at the target) | ADDRESS (GPU address, 8-byte aligned) | 2 |
| 0x09 | STALL | none | token: FROM[4:0], TO[12:8], UNK28[29:28] | 2 |
| 0x0A | CALL | PREFETCH[15:0] | ADDRESS, RETURN_PREFETCH, RETURN_ADDRESS | 4 |
| 0x0B | RETURN | none | pad | 2 |
| 0x0C | DRAW_INSTANCED | INSTANCE_COUNT_LO[15:0], TYPE[19:16], INDEXED[20] | VERTEX_COUNT[23:0] and INSTANCE_COUNT_HI[31:24] (instance count bits 23:16); START_INDEX (first vertex, or for indexed draws the base vertex added to each index) | 4 (3 + pad) |
| 0x0D | CHIP_SELECT | ENABLE_CHIPn = bit n (n = 0..15) | pad | 2 |
| 0x0F | WAIT_FENCE | WAITCOUNT[15:0], UNK16[17:16] | ADDRESS | 2 |
| 0x10 | DRAW_INDIRECT | TYPE[3:0], INDEXED[8] | ADDRESS of the draw parameters | 2 |
| 0x11 | COMPUTE_INDIRECT | none known | ADDRESS | 2 |
| 0x13 | SNAP_PAGES | UNK0[4:0] | pad | 2 |

Primitive types: POINTS 1, LINES 2, LINE_STRIP 3, TRIANGLES 4, TRIANGLE_STRIP 5, TRIANGLE_FAN 6, LINE_LOOP 7, QUADS 8.
DRAW_PRIMITIVES and DRAW_INDEXED_PRIMITIVES take a primitive count; DRAW_INSTANCED takes a vertex (or index) count.

Semantics of the less common commands:

- **WAIT** idles the FE for DELAY cycles and then continues with the next command. The kernel's idle loop is a WAIT
  followed by a LINK back to the WAIT.
- **LINK** jumps; the FE prefetches PREFETCH 64-bit words from the target, so the prefetch count must cover at least the
  commands placed there before the next LINK/END (the kernel uses the exact length of the target block).
- **END** stops the FE (FE_DMA_STATUS then shows it idle); with EVENT_ENABLE it also raises event EVENT_ID. The FE must
  be restarted with FE_COMMAND_ADDRESS/FE_COMMAND_CONTROL.
- **STALL** blocks the FE until the semaphore FROM->TO last posted with GL_SEMAPHORE_TOKEN has been signalled, i.e. until
  unit TO has finished everything the FE sent before the semaphore. A STALL must always follow a matching semaphore
  load; the pair is "SEM + STALL". This form is used when the stalled unit (FROM) is the FE. When FROM is another
  unit, Mesa (`etna_cs_encode.h`, `etna_stall`) loads the state GL_STALL_TOKEN with the same FROM/TO fields instead
  of emitting the STALL command; that unit then waits on the semaphore inside the pipeline.
- **CHIP_SELECT** (vendor driver use: galcore `gc_hal_kernel_command.c`, `gc_hal_kernel_event.c`,
  `gc_hal_kernel_hardware_waitlink_fe.c`): on parts where several 3D cores fetch one shared command buffer (galcore's
  "combined" multi-core mode, `gcdSHARED_COMMAND_BUFFER`, and MULTI_CLUSTER cores), the commands after a CHIP_SELECT are
  executed only by the cores whose bit is set in the header (core n = bit n, from the core's position in the system,
  galcore's chipID). Galcore brackets per-core work (each core's own EVENT and cache flush) with CHIP_SELECT(1 << n) and
  restores CHIP_SELECT(0xFFFF) afterwards. Before the LINK that returns from a shared user buffer to the kernel ring it
  puts CHIP_SELECT(0xFFFF) in shared-command-buffer builds and on MULTI_CLUSTER cores, and CHIP_SELECT(1 << n) (the
  core's own bit) otherwise. The core mask is the low 16 bits of the header (galcore's all-cores mask is 0xFFFF). The
  second word is padding: galcore's ring code reserves it without writing it, and its built-in programs write 0 or a
  marker value there.
- **WAIT_FENCE** (galcore `gckHARDWARE_WaitFence`): the FE waits until a 64-bit value in memory has reached a reference
  value. Load the reference first: LOAD_STATE FE_FENCE_WAIT_DATA_HIGH (0x7F4) = bits 63:32, then LOAD_STATE
  FE_FENCE_WAIT_DATA_LOW (0x7E8) = bits 31:0; then WAIT_FENCE with WAITCOUNT = the idle-loop WAIT delay, bits 17:16 = 2,
  and ADDRESS = the GPU address of the 64-bit fence (8-byte aligned). Galcore skips the command when the fence already
  holds a value greater than or equal to the reference, so value 2 of bits 17:16 is the "greater or equal" test; the
  other values of the field are not used by any source. The fence it waits on is written by the GPU with the fence-out
  states below. Galcore uses it to make the 3D FE wait for the asynchronous BLT FE.
- **Fence out** (galcore `_FenceRender`, `_FenceBlt`; cores with FENCE_64BIT): the pipe writes a 64-bit value to memory
  when it reaches the states: 3D: LOAD_STATE GL_FENCE_OUT_ADDRESS (0x3868) = address, GL_FENCE_OUT_DATA_HIGH (0x3898) =
  bits 63:32, GL_FENCE_OUT_DATA_LOW (0x386C) = bits 31:0, in this order (galcore always writes the low word last). BLT:
  inside BLT_ENABLE = 1 ... 0, BLT_FENCE_OUT_ADDRESS (0x140A4), BLT_FENCE_OUT_DATA_HIGH (0x140B4), BLT_FENCE_OUT_DATA_LOW
  (0x140A8). Galcore appends a fence write of an increasing 64-bit "commit stamp" after every user buffer.
- **SNAP_PAGES** (galcore `gc_hal_kernel_context.c`, `_FlushPipe`): emitted after the pipe flush, as header opcode 0x13
  with bits 4:0 = 0x1F (every unit's bit set) and a zero second word, only on cores whose database has both SNAPPAGE_CMD
  and SH_SNAP2PAGE_FIX. Galcore uses no other value. The command is part of the flush; what each of the five bits
  selects is not named in any source.
- **CALL/RETURN**: encodings only (CALL: PREFETCH in the header, then ADDRESS, RETURN_PREFETCH, RETURN_ADDRESS; RETURN:
  header only). Neither the open drivers nor galcore's kernel emit them; the etna_viv notes list the opcodes without
  semantics. See Open gaps.
- **Opcode 0x16** (galcore `gc_hal_kernel_hardware_mc_fe.c`): the command of the multi-channel front end (below), with a
  sub-opcode in bits 25:16 and an argument in the low bits: 0x002 SEND_SEMAPHORE(id), 0x003 WAIT_SEMAPHORE(id) (id in
  bits 15:0, below 0xFFFF), 0x006 EVENT(event id, bits 4:0). Each is followed by a NOP word (0x18000000).
- **END** carries no meaning in its second word; galcore stores its own execution counter there for debugging.
- **LINK** (galcore `gckWLFE_Link`): galcore rounds the fetch to the end of the 64-byte block holding the target's last
  byte (PREFETCH = (ALIGN(address + size, 64) - address) / 8) and, on cores where its USC-reset feature is enabled, also
  sets bit 8 of the PREFETCH field. The meaning of that bit is not stated.
- **WAIT/LINK on cores with a 64 KiB L2 cache** (feature 64K_L2_CACHE): galcore's idle loop is WAIT, LOAD_STATE
  GL_FLUSH_CACHE = SHADER_L2 (bit 6), LINK back to the WAIT (24 bytes instead of 16).
- **DRAW_INDIRECT** reads the draw parameters from memory. Mesa passes the standard graphics-API layout: non-indexed
  {count, instance_count, first, base_instance} and indexed {count, instance_count, first_index, base_vertex,
  base_instance}, all 32-bit. No source documents the layout the hardware reads; Mesa's choice is the only evidence,
  and the vendor database only names the features (DRAW_INDIRECT, MULTIDRAW_INDIRECT, COMPUTE_INDIRECT,
  FE_COMPUREINDIRECT_SKIP_UNIFORM in galcore `gc_hal_enum_shared.h`, INDIRECT_COMPUTE_ZERODIM_FIX in its
  `gc_feature_database.h`). Mesa refuses an
  indirect buffer with a pending GPU write (it asserts that none exists, and its comment says the required
  synchronisation is not implemented), so how the FE must be synchronised with GPU writes to the parameters is not
  known; see Open gaps.

Synchronisation units (SYNC_RECIPIENT, used in GL_SEMAPHORE_TOKEN, STALL tokens and GL_EVENT.SOURCE): FE 1, RA 5, PE 7,
DE (2D engine) 0xB, BLT 0x10. A "semaphore" is LOAD_STATE GL_SEMAPHORE_TOKEN = FROM(from) | TO(to); the following STALL
carries the same FROM/TO in its token word.

### Global states used for control

| State | Offset | Use |
|---|---|---|
| GL_PIPE_SELECT | 0x3800 | PIPE[0]: 0 = 3D, 1 = 2D. Switch only after a flush of the old pipe's caches and SEM + STALL FE->PE |
| GL_EVENT | 0x3804 | EVENT_ID[4:0]; FROM_FE 0x20, FROM_PE 0x40, FROM_BLT 0x80 (raise the event when that unit reaches this point); SOURCE[12:8] |
| GL_SEMAPHORE_TOKEN | 0x3808 | FROM[4:0], TO[12:8], UNK28[29:28] |
| GL_FLUSH_CACHE | 0x380C | DEPTH 0x1, COLOR 0x2, TEXTURE 0x4, PE2D 0x8, TEXTUREVS 0x10, SHADER_L1 0x20, SHADER_L2 0x40, UNK10 0x400, UNK11 0x800, DESCRIPTOR_UNK12 0x1000, DESCRIPTOR_UNK13 0x2000, UNK14 0x4000 |
| GL_FLUSH_MMU | 0x3810 | MMUv1 TLB flush: FLUSH_FEMMU 0x1, UNK1 0x2, UNK2 0x4, FLUSH_PEMMU 0x8, UNK4 0x10 |
| GL_API_MODE | 0x384C | OPENGL 0, OPENVG 1, OPENCL 2 |
| GL_STALL_TOKEN | 0x3C00 | Same layout as the STALL token, plus FLIP0[30]/FLIP1[31]. Mesa loads it (FLIP bits 0) as the stall half of SEM + STALL when the stalled unit is not the FE (see STALL above). No source sets FLIP0/FLIP1 or says what they do |
| GL_FENCE_OUT_ADDRESS, _DATA_LOW, _DATA_HIGH | 0x3868, 0x386C, 0x3898 | 64-bit fence write by the 3D pipe (FENCE_64BIT cores), see "Fence out" above |
| FE_FENCE_WAIT_DATA_LOW, _HIGH | 0x7E8, 0x7F4 | Reference value of the next WAIT_FENCE |
| TS_FLUSH_CACHE | 0x1650 | FLUSH[0]: write back the tile-status cache |
| BLT_ENABLE | 0x140B8 | 1 = following BLT states and SEM/STALL to BLT go to the BLT engine; 0 = back to the 3D pipe |

### The kernel ring and the WAIT/LINK protocol

The open-source driver (and any compatible driver) keeps the FE running forever in a small ring and splices work into it:

1. **Ring setup** (after each reset): in a 4 KiB ring at offset 0, optionally the PPU flop reset (section 7), then WAIT
   (DELAY = fe_waitcycles) and LINK(prefetch 2, address of that WAIT). Start the FE at the ring's GPU address with
   PREFETCH = bytes written / 8: write FE_COMMAND_ADDRESS, then FE_COMMAND_CONTROL = ENABLE | PREFETCH(n). In kernel-secure
   mode also write MMUv2_SEC_COMMAND_CONTROL = ENABLE | PREFETCH(n). The last WAIT/LINK pair always sits at
   ring_used - 16 bytes.
2. **Space**: commands are reserved in 64-bit units; if the request does not fit before the end of the ring, start again
   at offset 0 (the FE never reads past the last LINK, so nothing needs to be skipped).
3. **Submitting a user buffer** (event id E, user buffer B already copied into the command area, with 8 spare bytes at
   its end):
   1. If the MMU needs a flush or the pipe changes, reserve a prologue block of 1 (LINK) + 1 (MMUv1 flush) or 3 (MMUv2
      flush) + 4 (pipe switch) + 1 (PTA load in kernel-secure mode with a context switch) units and fill it with: the MMU
      flush (section 9), the pipe switch (GL_FLUSH_CACHE = PE2D when leaving 2D, DEPTH | COLOR when leaving 3D; SEM +
      STALL FE->PE; GL_PIPE_SELECT), then LINK(B length / 8, B).
   2. Reserve the return block: 7 units, or 14 when the core has the BLT engine (chipMinorFeatures5 bit 31).
   3. Write at the end of B: LINK(return block length in units, return block).
   4. Fill the return block:
      - 2D: GL_FLUSH_CACHE = PE2D. 3D: GL_FLUSH_CACHE = DEPTH | COLOR | SHADER_L1, TS_FLUSH_CACHE = FLUSH, and with BLT
        also BLT_ENABLE = 1, BLT_SET_COMMAND = 1, BLT_ENABLE = 0;
      - SEM + STALL FE->PE;
      - with BLT: BLT_ENABLE = 1, SEM + STALL FE->BLT, BLT_ENABLE = 0;
      - GL_EVENT = EVENT_ID(E) | FROM_PE;
      - WAIT(fe_waitcycles); LINK(2, address of this WAIT).
   5. Patch the previous WAIT (at its old position) into LINK(prologue or B length, prologue or B): write the address
      word first, then a memory barrier, then the header word, then a barrier. The FE, which is spinning on that WAIT,
      takes the jump on its next pass.
4. **Completion**: the PE reaches GL_EVENT, the core raises interrupt bit E; the interrupt handler retires the fence
   bound to E. The FE is back in the new idle WAIT.
5. **Sync points** (CPU work in the middle of the stream, e.g. reading performance counters): emit GL_EVENT =
   EVENT_ID(E) | FROM_PE; END; WAIT; LINK back to that WAIT (4 units). The FE stops at the END and interrupt E arrives.
   Read FE_DMA_ADDRESS, do the CPU work, then restart the FE (FE_COMMAND_ADDRESS, FE_COMMAND_CONTROL) at the WAIT/LINK
   pair after the END with PREFETCH 2. Linux restarts at FE_DMA_ADDRESS + 2, and this is the value in use with the
   mainline driver. The vendor driver has a helper for the same situation (galcore `gckWLFE_DoneInvalidatePipe`, which
   nothing in the NXP tree calls; its companion `gckWLFE_InvalidatePipe` writes EVENT + END): it waits until
   HI_IDLE_STATE reads 0x7FFFFFFF, reads FE_DMA_ADDRESS twice and restarts the FE at exactly that address with the size
   of a WAIT/LINK, so it assumes that after an END the register already holds the address of the command following
   the END. Since commands are 8-byte aligned, both agree only if the FE ignores address bits 2:0, which no source
   states. Follow Linux (+ 2); the difference is listed as a hardware test in section 19.
6. **Stopping** (suspend, unbind): replace the last WAIT with a LINK (PREFETCH = block length) to a final block: SEM +
   STALL FE->PE, the BLT bracket (if present), GL_FLUSH_CACHE (3D: DEPTH | COLOR | TEXTURE | TEXTUREVS | SHADER_L2, then
   TS_FLUSH_CACHE = FLUSH and, with a BLT engine, BLT_ENABLE = 1, BLT_SET_COMMAND = 1, BLT_ENABLE = 0; 2D: PE2D only),
   SEM + STALL FE->PE, the BLT bracket again, END. The block is 7 units, or 18 with a BLT engine (the 2D case reserves
   the same size). The BLT bracket is BLT_ENABLE = 1, SEM + STALL FE->BLT, BLT_ENABLE = 0. When no pipe has been
   selected yet (nothing to flush), replace the WAIT by END directly. Then wait for the idle mask (100 ms, polling
   HI_IDLE_STATE about every 5 us).

Event ids 0..29 are available (bits 30 and 31 of the interrupt word are the MMU and AXI errors). A submit uses one
event, plus one for each of the pre and post performance-monitor sync points it requests.

Galcore's ring differs in small points (`gc_hal_kernel_hardware_waitlink_fe.c`, `gc_hal_kernel_event.c`): an event is
GL_EVENT = EVENT_ID | FROM_PE (bit 6), or on BLT cores BLT_ENABLE = 1, [on MULTI_CLUSTER cores state 0x14338 = the mask
of live clusters in bits 7:0], GL_EVENT with source bit 7 (FROM_BLT), BLT_ENABLE = 0. Cores whose database sets
"extra event states" (cores that cannot take two events back to back) get five dummy writes to state 0x0400 after each
pixel-engine event (one LOAD_STATE with COUNT 5 and five zeros) to space them out. Galcore can also run with an END after every
buffer instead of WAIT/LINK (its "END" FE mode): it then waits for HI_IDLE_STATE = 0x7FFFFFFF before each FE start.

### Other front ends (vendor driver only)

Galcore drives two more front ends that the open drivers do not use. Which cores have them is given by the vendor
database fields MCFE (the core has a multi-channel FE instead of the WAIT/LINK FE) and ASYNC_BLT (a second, BLT-only
FE next to the normal one). On cores without MCFE, galcore (with its default option gcdWAIT_LINK_FE_MODE = 1) uses WAIT/LINK
only on cores without 2D_FRAME_DONE_INTR, and its END mode otherwise or when that option is 0.

**Asynchronous BLT front end** (`gc_hal_kernel_hardware_async_fe.c`): a second command fetcher for BLT-only work.

1. Read FE_DESC_AVAIL (0x7E4); bits 6:0 are the number of free command descriptors. Enable its interrupts with
   0xFFFFFFFF in 0x0D8.
2. To run a buffer: wait for a free descriptor, write FE_DESC_START (0x7DC) = GPU address, memory barrier, then
   FE_DESC_END (0x7E0) = address + length in bytes. Each write pair queues one descriptor.
3. Its events are the same GL_EVENT writes with the BLT source, bracketed by BLT_ENABLE. They arrive in HI_BLT_INTR
   (0x0D4, read clears; ignore bit 31). Re-read FE_DESC_AVAIL on every interrupt, since reading the acknowledge
   register updates it.
4. Galcore synchronises the 3D FE with it through the 64-bit fences of the previous subsection (BLT fence out, 3D
   WAIT_FENCE).

**Multi-channel front end** (MCFE, `gc_hal_kernel_hardware_mc_fe.c`): instead of a ring with WAIT/LINK, each channel has
a ring of 8-byte descriptors {start address, end address} of command buffers.

1. Per channel i (channel 0 is the "system" channel; the others are bound to engines by the database): allocate a ring
   of 2^9 = 512 descriptors (4 KiB, 64-byte aligned, below 4 GiB). Write its address (physical before the MMU is on,
   GPU virtual afterwards; galcore programs each ring twice, once before and once after enabling the MMU) to
   0x2400 + 4i (standard ring) and 0x2800 + 4i (priority ring, not on channel 0), and the depth exponent 9 to
   0x2500 + 4i / 0x2900 + 4i. Read the hardware read pointer from 0x2700 + 4i / 0x2B00 + 4i and start the write pointer
   at the same value. Write HI_INTR_ENBL = 0xFFFFFFFF.
2. To submit: when (write + 1) mod 512 equals the read pointer the ring is full (re-read the read pointer and wait).
   Store {start, start + bytes} at descriptor `write`, clean it from the CPU cache, advance write, and write the new
   write pointer to 0x2600 + 4i (standard) or 0x2A00 + 4i (priority).
3. Commands inside the buffers are the usual ones plus opcode 0x16 (EVENT, SEND_SEMAPHORE, WAIT_SEMAPHORE) and NOP;
   there is no WAIT/LINK.
4. Idle: HI_IDLE_STATE | bit 14 equals 0x7FFFFFFF and the channel's read pointer equals its write pointer.

### Command validation (MMUv1 cores)

Cores without MMUv2 have no per-process address space, so the Linux driver checks every user stream before running it
and rejects:

- any opcode other than LOAD_STATE, DRAW_2D, DRAW_PRIMITIVES (4 words), DRAW_INDEXED_PRIMITIVES (6), DRAW_INSTANCED (4),
  NOP (2) and STALL (2) (LINK, CALL, END, WAIT, CHIP_SELECT and the rest are refused);
- a LOAD_STATE that writes an address-carrying state without a relocation at exactly that word;
- a stream whose last command runs past its end.

Address-carrying states (byte offset, count of consecutive states): 2D 0x1200, 0x1228, 0x1238, 0x1284, 0x128C, 0x1304,
0x1310, 0x1318 (1 each), 0x12800 (4), 0x128A0 (4), 0x128C0 (4), 0x12970 (4), 0x12A00 (8), 0x12B40 (8), 0x12B80 (8),
0x12CE0 (8); 3D 0x0644, 0x064C (1), 0x0680 (8), 0x086C, 0x1028, 0x1410, 0x1430, 0x1458 (1), 0x1460, 0x1480, 0x1500,
0x1520, 0x1540 (8), 0x1608, 0x1610, 0x1658, 0x165C, 0x1664, 0x1668, 0x16A4 (1), 0x16C0, 0x16E0, 0x1740, 0x17C0, 0x17E0
(8), 0x2400 (224), 0x3824 (1), 0x10800 (512), 0x14600 (16), 0x14800 (64). A driver of its own design should apply the
same filter on any core whose MMU does not isolate processes.

## 11. Rendering and compute state

This section gives the programming model of the 3D pipe as the open Mesa driver uses it. Field layouts of every state
are in [GCSeries.Registers.md](GCSeries.Registers.md) and format codes in [GCSeries.Formats.md](GCSeries.Formats.md).

### Context initialisation

At the start of every command buffer that does not know the state left by another process, write:

| State | Value | Condition |
|---|---|---|
| GL_API_MODE | OPENGL (0) | always |
| PA_W_CLIP_LIMIT | 0x34000001 | always |
| PA_FLAGS | 0 | always (the vendor driver's ZCONVERT_BYPASS changes depth results) |
| PA_VIEWPORT_UNK00A80 | 0x38A01404 | always |
| PA_VIEWPORT_UNK00A84 | 8192.0 (float bits) | always |
| PA_ZFARCLIPPING | 0 | always |
| RA_HDEPTH_CONTROL | 0x00007000 | always |
| PS_CONTROL_EXT | 0 | always |
| VS_HALTI1_UNK00884 | 0x00000808 | HALTI >= 1 |
| RA_UNK00E0C | 0 | HALTI >= 2 |
| PS_HALTI3_UNK0103C | 0x76543210 | HALTI >= 3 |
| NTE_DESCRIPTOR_CONTROL | ENABLE | HALTI >= 5 (descriptor sampling) |
| FE_HALTI5_UNK007D8 | 2 | HALTI >= 5 |
| PS_SAMPLER_BASE | 0 | HALTI >= 5 |
| VS_SAMPLER_BASE | 0x20 | HALTI >= 5 without unified sampler allocation |
| SH_CONFIG | RTNE_ROUNDING | HALTI >= 5 |
| GL_BUG_FIXES | 0x6 | chipMinorFeatures with BUG_FIXES18 |
| NTE_DESCRIPTOR_FLUSH; GL_FLUSH_CACHE | 0; DESCRIPTOR_UNK12 \| DESCRIPTOR_UNK13 | HALTI >= 5 |
| VS_ICACHE_INVALIDATE | UNK0..UNK4 (0x1F) | HALTI >= 5 |
| All vertex element configs | 0 (16 on HALTI0+, 12 before; NFE_GENERIC_ATTRIB_CONFIG0 x 32 on HALTI5) | always: some GC400 leave random attributes enabled after reset, and only a write of every config clears them |

The UNK values come from the vendor driver's register traces; their meaning is unknown.

### State-change rules

These ordering rules prevent hangs and stale data:

- Before new blend or colour state: GL_FLUSH_CACHE COLOR. Depth/stencil/alpha: DEPTH. Framebuffer: COLOR | DEPTH.
  Texture state: TEXTURE, then a separate GL_FLUSH_CACHE TEXTUREVS (on HALTI < 5 preceded by SEM + STALL FE->PE).
  Shader: SHADER_L1.
- After any cache flush that the PE must observe: SEM + STALL RA->PE.
- Any change of tile-status configuration: TS_FLUSH_CACHE = FLUSH first.
- On HALTI0 and later, when a shader, its uniforms or its samplers change: SEM + STALL FE->PE before writing the new
  state (the old draw may still be using it).
- Before an RS or BLT operation that reads what the PE wrote: GL_FLUSH_CACHE COLOR | DEPTH, then SEM + STALL RA->PE.
- Clearing depth and colour with the RS back to back: GL_FLUSH_CACHE COLOR | DEPTH between the two (GC600 hangs
  otherwise).
- Keep a BLT sequence (from BLT_ENABLE = 1 to BLT_ENABLE = 0) in one contiguous part of the stream; reserve space for
  it as a whole. A SEM/STALL needs 4 words, or 8 with the BLT bracket.

### Vertex fetch and draws

- **HALTI < 2:** one vertex stream at FE_VERTEX_STREAM_BASE_ADDR (0x64C) / FE_VERTEX_STREAM_CONTROL (0x650) on single
  stream cores, or FE_VERTEX_STREAMS_BASE_ADDR(i) (0x680) / FE_VERTEX_STREAMS_CONTROL(i) (0x6A0) with up to 8 streams.
  VERTEX_STRIDE in the control word.
- **HALTI >= 2:** NFE_VERTEX_STREAMS_BASE_ADDR(i) (0x14600), NFE_VERTEX_STREAMS_CONTROL(i) (0x14640, VERTEX_STRIDE) and
  NFE_VERTEX_STREAMS_VERTEX_DIVISOR(i) (0x14680, instance divisor; 0 = per vertex).
- **Attributes, HALTI < 5:** FE_VERTEX_ELEMENT_CONFIG(i) (0x600, i < 16; 10 usable before HALTI0): TYPE (FE_DATA_TYPE),
  ENDIAN, NONCONSECUTIVE (set on the last attribute of a run of attributes that are adjacent in the same stream), STREAM,
  NUM (components, 0 means 4), NORMALIZE (OFF, SIGN_EXTEND, ON), START (byte offset in the vertex), END (end offset
  measured from the start of the current consecutive run).
- **Attributes, HALTI5:** split over NFE_GENERIC_ATTRIB_CONFIG0(i) (0x17800: TYPE, ENDIAN, STREAM, NUM, NORMALIZE, START),
  NFE_GENERIC_ATTRIB_CONFIG1(i) (0x17A80: END, NONCONSECUTIVE) and NFE_GENERIC_ATTRIB_SCALE(i) (0x17A00: 1.0f for float
  and normalised attributes, the integer 1 for pure integer ones).
- **Indices:** FE_INDEX_STREAM_BASE_ADDR (0x644), FE_INDEX_STREAM_CONTROL (0x648: TYPE 0 = u8, 1 = u16, 2 = u32;
  PRIMITIVE_RESTART[8]), FE_PRIMITIVE_RESTART_INDEX (0x674).
- **Vertex reuse:** cores without NEW_GPIPE need GL_VERTEX_ELEMENT_CONFIG (0x3814) = UNK0 | REUSE for line loops and
  strips and triangle strips and fans, and UNK0 alone for the other primitives, written before each draw.
- **Draw command:** HALTI >= 2 uses DRAW_INSTANCED for every draw (the vendor driver does the same), with the vertex
  or index count and START_INDEX = the base vertex for indexed draws, the first vertex otherwise. Older cores use
  DRAW_PRIMITIVES (START = first vertex) or DRAW_INDEXED_PRIMITIVES (START = 0, OFFSET = base vertex) with a primitive
  count. On every core the first index of an indexed draw is folded into FE_INDEX_STREAM_BASE_ADDR (base + first x
  index size), so the draw itself never carries it.
- **Vertex and instance id (HALTI5):** FE_HALTI5_ID_CONFIG = VERTEX_ID_ENABLE | INSTANCE_ID_ENABLE | VERTEX_ID_REG(4 r)
  | INSTANCE_ID_REG(4 r + 1), r being the temporary register the shader reads them from.

### Shaders: loading code

Each shader is a list of 128-bit instructions (section "Shader instruction set" below). Where they are loaded depends
on the core:

| Core | Code location | Programming |
|---|---|---|
| HALTI5 | Memory only (instruction cache) | VS_NEWRANGE_LOW = 0, VS_HALTI5_RANGE_HIGH = vs_instructions, VS_INST_ADDR = address, SH_CONFIG = RTNE_ROUNDING (0x2), SH_ICACHE_CONTROL = ENABLE, VS_ICACHE_COUNT = vs_instructions - 1; the same with PS_NEWRANGE_LOW, PS_HALTI5_RANGE_HIGH, PS_INST_ADDR, SH_CONFIG = 0x2, SH_ICACHE_CONTROL = ENABLE, PS_ICACHE_COUNT; after the uniforms, VS_ICACHE_PREFETCH = 0, PS_ICACHE_PREFETCH = 0, SEM + STALL RA->PE |
| INSTRUCTION_CACHE feature (GC3000 class), shader in memory | Memory | VS_NEWRANGE_LOW = 0, VS_NEWRANGE_HIGH = vs - 1, SH_ICACHE_CONTROL = ENABLE \| FLUSH_VS, VS_INST_ADDR; PS_NEWRANGE_LOW = 0, PS_NEWRANGE_HIGH = ps - 1, SH_ICACHE_CONTROL = ENABLE \| FLUSH_PS, PS_INST_ADDR |
| INSTRUCTION_CACHE feature, shader in states | VS at SH_INST_MEM (0xC000); PS at the mirror SH_INST_MEM_MIRROR (0x8000, which aliases 0xC000 upwards), + 16 x vs bytes when the memory is unified | SH_ICACHE_CONTROL = FLUSH_PS \| FLUSH_VS (this turns the cache off), then the NEWRANGE writes of the "unified" row |
| instruction_count > 256 without INSTRUCTION_CACHE ("unified instruction memory") | States from 0xC000, VS then PS | VS_RANGE = HIGH(vs - 1), PS_RANGE = LOW(vs) \| HIGH(vs + ps - 1); PS code at 0xC000 + 16 x vs (bytes). With an icache (row above) the ranges are VS_NEWRANGE_LOW = 0, VS_NEWRANGE_HIGH = vs - 1, PS_NEWRANGE_LOW = vs, PS_NEWRANGE_HIGH = vs + ps - 1 |
| instruction_count <= 256 | VS_INST_MEM (0x4000), PS_INST_MEM (0x6000) | LOAD_STATE the words directly |

A core uses memory-resident shaders when either shader is too long for the state memory or when the two together
overflow unified memory. No source states the hardware's minimum alignment for shader code in memory. The open driver
places it in its own buffer objects (4 KiB aligned); the vendor kernel driver allocates the shaders of its built-in
programs with 64-byte alignment (galcore `gc_hal_kernel_hardware_func_flop_reset.c`, every allocation with alignment 64),
and the Linux flop reset also rounds its shader offset up to 64 bytes (it lands at offset 768 of its buffer). Align shader code to 64 bytes or more.

**Steering** (HALTI < 5 with unified instruction or uniform memory): writes to the shared state ranges go to the unit
selected by SH_CONTROL (0x0860 area, see companion): write SH_CONTROL = 0 before VS code and VS uniforms, SH_CONTROL =
PS_CODE before PS code and SH_CONTROL = PS_UNIFORM before PS uniforms, then SH_CONTROL = 0 again.

### Shaders: uniforms

| Core | VS uniforms | PS uniforms | Limits (vec4) |
|---|---|---|---|
| HALTI5 | SH_HALTI5_UNIFORMS_MIRROR (0x34000) | SH_HALTI5_UNIFORMS (0x36000) + 16 x vs_count | unified, min(512, num_constants - 64) each |
| HALTI1-4 | SH_UNIFORMS (0x30000) | SH_UNIFORMS + 16 x vs_count | unified, min(512, num_constants - 64) each |
| Pre-HALTI1 | VS_UNIFORMS (0x5000) | PS_UNIFORMS (0x7000) | see below |

With unified uniforms also write VS_UNIFORM_BASE = 0 and PS_UNIFORM_BASE = vs_uniform_vec4_count. Separate uniform
limits (VS/PS vec4): GC2000 r5118/r5140 256/64; num_constants 320: 256/64; GC1000 with > 256 constants: 256/64; other
cores with > 256 constants: 256/256; exactly 256: 256/256; fewer: 168/64. Uniforms are written with one LOAD_STATE of
all words (four per vec4). An instruction may read only one distinct uniform register unless the core has
SH_NO_ONECONST_LIMIT.

### Shaders: linking and inputs/outputs

- VS: VS_START_PC / VS_END_PC (instruction index; END is one past the last), VS_INPUT_COUNT = COUNT(inputs) |
  UNK8(ceil((input registers + 4) / 16)) (with vertex/instance id on HALTI5: COUNT(inputs + 1) | ID_ENABLE),
  VS_TEMP_REGISTER_CONTROL (NUM_TEMPS), VS_OUTPUT_COUNT (number of vec4 outputs, including position), VS_OUTPUT(i)
  (O0..O3: four 8-bit temporary numbers per word, one per output), VS_INPUT(i) (four 8-bit temporaries per word, the
  register each attribute is delivered to), VS_LOAD_BALANCING.
- PS: PS_START_PC / PS_END_PC, PS_OUTPUT_REG (temporary holding colour output 0; PS_OUTPUT_REG2 for outputs 1-7 on
  multi-render-target cores), PS_INPUT_COUNT = COUNT(varyings + 1) | UNK8(31) (COUNT(varyings + 2) with MSAA),
  PS_TEMP_REGISTER_CONTROL = NUM_TEMPS(max(temps, varyings + 1)) (max(temps + 1, varyings + 2) with MSAA), PS_CONTROL
  (UNK1, RT_COUNT, SATURATE_RTn for unorm targets 0-3), PS_CONTROL_EXT (OUTPUT_MODEn at 4 x n per render target).
- Varyings: GL_VARYING_TOTAL_COMPONENTS (NUM = total varying components rounded up to a multiple of 2),
  GL_VARYING_NUM_COMPONENTS(0..1) (3 bits per varying), GL_VARYING_COMPONENT_USE(i) (2 bits per component; values in the
  companion, VARYING_COMPONENT_USE_*), PA_SHADER_ATTRIBUTES(i) (BYPASS_FLAT and two unknown fields per varying),
  PA_CONFIG.
- The fragment position arrives in temporary t0; the front-facing flag is register group INTERNAL ("i0").
- HALTI5 adds VS_HALTI5_OUTPUT_COUNT, VS_HALTI5_OUTPUT(i), VS_HALTI5_INPUT(i), PA_VARYING_NUM_COMPONENTS(0..1),
  PS_VARYING_NUM_COMPONENTS(0..1), PA_VS_OUTPUT_COUNT, GL_HALTI5_SH_SPECIALS and VS_VERTEX_CACHE_CONFIG.

HALTI5 output buffering (the hardware does not compute it; use these formulas, taken from the vendor driver's
behaviour):

```
budget  = per-core vertex-shader USC budget (derivation below)
outputs = number of vec4 VS outputs
room    = 16 * budget / outputs
wide    = 4 * room / 3 - 2
narrow  = 4 * room / 5 - 1
window  = wide if wide > 64 (but at most the maximum), else clamp(narrow, 3, min(31, maximum))
size    = 4 * min(shader_core_count, narrow)
VS_HALTI5_OUTPUT_COUNT = COUNT(outputs) | SIZE(outputs * size)
VS_VERTEX_CACHE_CONFIG = ATTRIB_CACHE_SIZE(budget + 1) | BATCH(size) | WINDOW(window)
```

The budget comes from three hardware-database values: usc = USC_MAX_PAGES, l1 = L1CacheSize and maximum =
RESULT_WINDOW_MAX_SIZE (the "maximum" in the window line above). Mesa computes it once per screen:

```
attrib      = 42 if the core has TESSELLATION_SHADERS, else 8
needed      = usc - attrib if attrib < usc, else 2
share       = first of 32, 24, 16, 8, 4, 2, 1, 0 for which l1 * share <= needed * 32
attrib_size = usc - l1 * share / 32
budget      = 31 if attrib_size < 2, else min(attrib_size - 2, 31)
```

Pre-HALTI5 load balancing (VS_LOAD_BALANCING): half = outputs / 2 + 1; b = (20480 / (vertex_output_buffer_size - 2 x
half x vertex_cache_size) + 9) / 10; a = (b + 256 / (shader_core_count x half)) / 2; write A(a) | B(b) | C(0x3F) |
D(0x0F).

### Viewport, scissor, rasterizer

- PA_VIEWPORT_SCALE_X/Y and PA_VIEWPORT_OFFSET_X/Y: 16.16 fixed point (written with LOAD_STATE FIXP or pre-converted).
- PA_VIEWPORT_SCALE_Z = 2 x scale_z, PA_VIEWPORT_OFFSET_Z = translate_z - scale_z (floats), for [-1, 1] clip-space depth
  mapped to [0, 1]. PE_DEPTH_NEAR = 0.0, PE_DEPTH_FAR = 1.0.
- Cores with model < 0x1000 except GC880 need the vertex shader to divide z by w itself ("vs_need_z_div").
- SE_SCISSOR_LEFT/TOP/RIGHT/BOTTOM (16.16), SE_CLIP_RIGHT/BOTTOM; the scissor must also be clamped to the viewport.
- SE_DEPTH_SCALE / SE_DEPTH_BIAS (polygon offset, floats), PA_LINE_WIDTH, PA_POINT_SIZE, PA_CONFIG (culling, shading,
  point sprite).

### Pixel engine and framebuffer

- **Colour target 0 (HALTI < 2 legacy states):** PE_COLOR_FORMAT (FORMAT for codes below 0x11, FORMAT_EXT for codes 0x11 (R16F) and
  up with FORMAT_MASK set; COMPONENTS write mask; SUPER_TILED; OVERWRITE when samples <= 1 and no blend reads the
  destination; SUPER_TILED_NEW on cores with CACHE128B256BPERLINE), PE_COLOR_STRIDE (byte stride of one pixel row of the padded
  image), PE_PIPE_COLOR_ADDR(pipe) (0x1460).
- **Per-pipe addresses:** each pixel pipe p writes at base + p x (layer_size / pipes) unless the core has SINGLE_BUFFER,
  in which case all pipes use the same base. With two pipes and no SINGLE_BUFFER, render targets must use a split
  (multi-tiled) layout.
- **Extra render targets (HALTI >= 0, 4 targets; HALTI >= 2, 8):** PE_RT_ADDR_4_PIPE(rt, pipe) (0x1500) and PE_RT_CONFIG_4
  (0x1580) for targets 1-3, or PE_RT_ADDR_8_PIPE (0x14800) and PE_RT_CONFIG_8 (0x14900). RT_CONFIG layout: STRIDE[15:0],
  FORMAT[25:20], SUPER_TILED_NEW[26], SUPER_TILED[28], SRGB[30]. PS_CONTROL.RT_COUNT = targets - 1. SATURATE for targets
  4-7 is in PS_OUTPUT_REG2 at bit 8 x (rt - 4).
- **No colour target:** PE_COLOR_FORMAT = OVERWRITE with COMPONENTS 0, PE_COLOR_STRIDE = 0 and a valid dummy address.
- **Integer RGBA16:** cores without PE_RGBA16I_FIX render R16G16B16A16 integer targets as R32G32_UINT.
- **Depth:** PE_DEPTH_CONFIG = DEPTH_FORMAT (D16 or D24S8) | SUPER_TILED | DEPTH_MODE_Z | UNK18 (plus test, write,
  early-Z fields from the depth-stencil state); PE_PIPE_DEPTH_ADDR(pipe) (0x1480); PE_DEPTH_STRIDE; PE_DEPTH_NORMALIZE =
  2^bits - 1 as float (65535.0 or 16777215.0); PE_HDEPTH_CONTROL = FORMAT_DISABLED (hierarchical Z unused). Stencil-only
  S8 targets set PE_LOGIC_OP.UNK20 = 1. No depth target: DEPTH_MODE_NONE, stride 0.
- **PE_LOGIC_OP** base value OP(rop) | 0x000E4000 (bits of unknown meaning, as the vendor driver sets them);
  SINGLE_BUFFER field = 1 for linear targets; with the SINGLE_BUFFER feature 3 for 16-bpp or S8 targets, else 2;
  SMALL_MSAA cores with 4x MSAA add UNK24 = 5.
- **PE_MEM_CONFIG:** COLOR_TS_MODE and DEPTH_TS_MODE (128- or 256-byte tile-status granule, see below).
- **Blending, alpha test, stencil:** PE_ALPHA_CONFIG, PE_ALPHA_OP, PE_ALPHA_BLEND_COLOR, PE_STENCIL_OP, PE_STENCIL_CONFIG
  (and _EXT/_EXT2 for back-face values), PE_ALPHA_COLOR_EXT0/1 (16-bit blend colour), PE_DITHER, and for render
  targets 1-7 on HALTI5 PE_HALTI5_RT_COLORMASK, PE_HALTI5_RT_ALPHA_OP, PE_HALTI5_RT_ALPHA_CONFIG and
  PE_HALTI5_RT_ALPHA_COLOR_EXT0/1; see the companion for fields. Pre-HALTI cores and GC880 have no per-pipe address
  states: they use PE_COLOR_ADDR (0x1430) and PE_DEPTH_ADDR (0x1410); HALTI0 and later (except GC880) use
  PE_PIPE_COLOR_ADDR(0..1) and PE_PIPE_DEPTH_ADDR(0..1).

### Multisampling

Only 2x and 4x are supported (internally rendered at 2x1 or 2x2 the size). Program:

| State | 2x | 4x |
|---|---|---|
| GL_MULTI_SAMPLE_CONFIG.MSAA_SAMPLES | 2X | 4X (also MSAA_ENABLES mask) |
| RA_MULTISAMPLE_UNK00E04 | 0 | 0 |
| RA_MULTISAMPLE_UNK00E10(0..2) | 0x0000AA22 (entry 0 only) | 0xEAA26E26, 0xE6AE622A, 0xAAA22A22 |
| RA_CENTROID_TABLE(0..15) | 0x66AA2288, 0x88558800, 0x88881100, 0x33888800 | 0x4A6E2688, 0x888888A2, 0x888888EA, 0x888888C6, 0x46622A88, 0x888888AE, 0x888888E6, 0x888888CA, 0x262A2288, 0x886688A2, 0x888866AA, 0x668888A6 |

PS_INPUT_COUNT and the varying setup account for one extra input when MSAA is on. Resolve with the RS (DOWNSAMPLE_X/Y)
or the BLT engine.

### Tile status (fast clear and compression)

Tile status (TS) is a side buffer with 2 or 4 bits per block of the colour or depth buffer:

- **Bits per entry:** 4 when the core lacks 2BITPERTILE or has CACHE128B256BPERLINE; otherwise 2.
- **Bytes covered per entry:** 64, or 256 for any MSAA buffer on SMALL_MSAA cores; on CACHE128B256BPERLINE cores 128
  (TS_MODE_128B) or 256 (TS_MODE_256B), whatever the sample count.
- **Which images get TS (Mesa):** only cores with FAST_CLEAR; only single-layer 2D images; only formats the resolve
  engine can tile (any format with a BLT engine, else 16- and 32-bpp only); never the emulated 128-bit formats; and on
  BLT cores without BLT_8BPP_256TILE_FC_FIX never 8-bpp MSAA images.
- **Size:** ts_size = align(ceil(layer_size / (covered x 8 / bits)), 256 x pixel_pipes) bytes per layer.
- **Clear pattern** (TS memory filled to mark every block "cleared"): 0x55555555 for 2-bit entries, 0x11111111 for
  4-bit entries, 0xFFFFFFFF on cores with DEC400.
- **Mode choice:** on CACHE128B256BPERLINE cores use 256B with compression (tiled layouts, or linear layouts whose row
  stride is a multiple of 256), else 128B; a modifier with TS fixes the mode (TS_128_4 -> 128B, TS_256_4 -> 256B). On
  SMALL_MSAA cores, 256B for compressed MSAA buffers.
- **Compression** is used on cores with V4_COMPRESSION (for images without a modifier or with the DEC400 compression
  modifier), and on older cores only for MSAA images without a modifier (the pre-v4 schemes gain little otherwise).
  COMPRESSION_FORMAT codes are in the companion (COMPRESSION_FORMAT_*). Without V4_COMPRESSION, clear
  PE_COLOR_FORMAT.OVERWRITE on a compressed colour target.
- **Shared TS metadata:** when an image with a TS modifier is shared, its TS buffer starts with a 64-byte software header
  (version u16; data_offset u16; data_size, layer_stride, comp_format u32; clear_value u64; seqno u32; valid, flushed u8;
  6 pad bytes) and the TS data follows at offset 64. This is a Mesa convention between processes, not a hardware format.

States: TS_MEM_CONFIG (COLOR_FAST_CLEAR, DEPTH_FAST_CLEAR, COLOR/DEPTH_COMPRESSION, COLOR_COMPRESSION_FORMAT,
DEPTH_16BPP, STENCIL_ENABLE for D24S8 compression, COLOR/DEPTH_AUTO_DISABLE, 64BPP_FORMAT), TS_COLOR_STATUS_BASE,
TS_COLOR_SURFACE_BASE, TS_COLOR_CLEAR_VALUE (+ _EXT for the upper 32 bits of 64-bpp formats), TS_DEPTH_STATUS_BASE,
TS_DEPTH_SURFACE_BASE, TS_DEPTH_CLEAR_VALUE, and TS_RT_CONFIG/STATUS_BASE/SURFACE_BASE/CLEAR_VALUE/CLEAR_VALUE2 (0x17A0..)
for render targets 1-7. With AUTO_DISABLE (feature AUTO_DISABLE) also write TS_COLOR_AUTO_DISABLE_COUNT = padded_width x
padded_height / 16 (number of tiles); TS is then switched off automatically once every tile has been written.

Fast clear = fill the TS buffer with the clear pattern (RS or BLT, below) and set the clear value; the surface itself is
not touched. Before anything that is not TS-aware reads the surface (scanout, CPU, another non-TS sampler), resolve it
in place: RS_KICKER_INPLACE or BLT INPLACE.

Samplers can read TS-compressed or fast-cleared textures directly on cores with TEXTURE_TILED_READ (sampler < 8, level 0
only, compression only with V4_COMPRESSION): TS_SAMPLER_CONFIG(i) (0x1720: ENABLE, COMPRESSION, COMPRESSION_FORMAT,
64BPP), TS_SAMPLER_STATUS_BASE(i) (0x1740), TS_SAMPLER_CLEAR_VALUE(i) (0x1760), TS_SAMPLER_CLEAR_VALUE2(i) (0x1780),
TS_SAMPLER_SURFACE_BASE(i). On HALTI5 the descriptor path uses NTE_DESCRIPTOR_TX_CTRL instead (below).

When the TS buffer is shared with another process or device, a 64-byte software header precedes it (layout v0:
data_offset, data_size, layer_stride, comp_format as a DRM fourcc, clear_value (64-bit), seqno, flags valid/flushed).
This is a software convention of the open driver, not hardware.

### Resolve engine (RS)

Cores without BLT_ENGINE copy, tile, untile, downsample, clear and fill TS with the RS. All RS widths must be multiples of
16 pixels and heights multiples of 4 (8 for dual-pipe operation, 16 when downsampling in dual-pipe mode); a width that
is not a multiple of 16 can corrupt memory or hang the GPU.

| State | Meaning |
|---|---|
| RS_CONFIG (0x1604) | SOURCE_FORMAT, DEST_FORMAT (RS_FORMAT_*: A4R4G4B4 for any 16-bpp, A8R8G8B8 for any 32-bpp, S8, 64BPP_CLEAR on HALTI2+ for 64/128-bpp clears), DOWNSAMPLE_X/Y, SOURCE_TILED, DEST_TILED, SWAP_RB, FLIP |
| RS_SOURCE_STRIDE (0x160C), RS_DEST_STRIDE (0x1614) | STRIDE in bytes, x4 for tiled layouts; TILING (super-tiled), MULTI (split), SUPER_TILED_NEW and TS_MODE on CACHE128B256BPERLINE cores (TS_MODE 256B also when downsampling on SMALL_MSAA cores) |
| RS_SOURCE_ADDR / RS_DEST_ADDR (single pipe) or RS_PIPE_SOURCE_ADDR(p) / RS_PIPE_DEST_ADDR(p) (multi-pipe or RS_NEW_BASEADDR) | Addresses; for split layouts pipe 1 starts at base + stride x padded_height / 2 |
| RS_PIPE_OFFSET(p) | X/Y origin of each pipe's half; dual-pipe cores whose height allows it split the window: height / 2 each, pipe 1 at Y = height / 2 |
| RS_WINDOW_SIZE | WIDTH, HEIGHT |
| RS_DITHER(0..1) | 0xFFFFFFFF (no dither) |
| RS_CLEAR_CONTROL | BITS (per-channel write mask, 16 bits, 0xFFFF = all), MODE (DISABLED, ENABLED1, ENABLED4, ENABLED4_2) |
| RS_FILL_VALUE(0..3) | Clear value (low, high word twice for 64-bit) |
| RS_EXTRA_CONFIG | AA (MSAA resolve), ENDIAN, TS_MODE for in-place |
| RS_SINGLE_BUFFER | ENABLE on SINGLE_BUFFER cores, DOWNSAMPLE_ONE_SAMPLE; written before the kick and cleared to 0 after |
| RS_KICKER (0x1600) | Write 0xBEEBBEEB to start |
| RS_KICKER_INPLACE | Number of tiles: start an in-place resolve (fill uncompressed data for every tile TS marks cleared) |

Operations:

- **Copy/tile/untile/downsample:** set TS state for the source (TS_FLUSH_CACHE, TS_MEM_CONFIG with COLOR_FAST_CLEAR and
  compression, TS_COLOR_STATUS_BASE, TS_COLOR_SURFACE_BASE, TS_COLOR_CLEAR_VALUE(_EXT)) or TS_MEM_CONFIG = 0, then the RS
  states and the kicker.
- **Clear:** source = dest format, DEST = surface, MODE ENABLED1, BITS = mask, FILL_VALUE = value; the window covers the
  padded size; use the tiled destination when padded sizes are multiples of 16 x 4, linear otherwise.
- **Fast clear (TS fill):** format A8R8G8B8 both sides, DEST = TS buffer, stride 0x40, tiled, width 16, height =
  align(ts_layer_size / 0x40, 4), MODE ENABLED1, BITS 0xFFFF, FILL_VALUE(0) = clear pattern.
- **In-place resolve** (SINGLE_BUFFER cores, same buffer in and out, super-tiled, no scaling): RS_EXTRA_CONFIG (with
  TS_MODE), RS_SOURCE_STRIDE, RS_KICKER_INPLACE = tile count; only when the TS is valid.
- Pre-RS: flush COLOR | DEPTH and SEM + STALL RA->PE.

### BLT engine (HALTI5 class cores with chipMinorFeatures5.BLT_ENGINE)

Every BLT operation is bracketed by BLT_ENABLE = 1 ... BLT_ENABLE = 0 and triggered by BLT_SET_COMMAND = 3, BLT_COMMAND
= op, BLT_SET_COMMAND = 3. Commands: CLEAR_IMAGE 1, COPY_IMAGE 2, COPY_BUFFER 3, INPLACE 4, YUV_TILE 5, GEN_MIPMAPS 6.

- **Image description:** BLT_SRC/DEST_STRIDE = TILING (LINEAR, TILED, SUPER_TILED) | FORMAT (BLT_FORMAT_*) | STRIDE |
  DOWNSAMPLE_X/Y. BLT_SRC/DEST_CONFIG = TS_MODE | TS | COMPRESSION | COMPRESSION_FORMAT | SRGB | SWIZ_R/G/B/A | FROM/TO
  SUPER_TILED | 64BPP_FORMAT (8-byte texels). BLT_SRC/DEST_ADDR, BLT_SRC/DEST_TS, BLT_SRC/DEST_TS_CLEAR_VALUE0/1.
- **Clear:** BLT_CONFIG.CLEAR_BPP = bytes per pixel - 1; source = destination description; BLT_DEST_POS (X, Y),
  BLT_IMAGE_SIZE (WIDTH, HEIGHT), BLT_CLEAR_COLOR0/1 (64-bit value), BLT_CLEAR_BITS0/1 (64-bit write mask); with TS both
  SRC_TS and DEST_TS point to the TS buffer and both clear-value pairs are set; then command CLEAR_IMAGE.
- **Copy:** BLT_CONFIG = SRC_ENDIAN | DEST_ENDIAN | DOWNSAMPLE_ONE_SAMPLE; BLT_SWIZZLE (source swizzle in bits 11:0,
  destination swizzle shifted by 12); BLT_UNK140A0 = 0x00040004; BLT_UNK1409C = 0x00400040; source TS optional; dest
  config with UNK22 and FLIP_Y; BLT_SRC_POS, BLT_DEST_POS, BLT_IMAGE_SIZE; BLT_UNK14058 = BLT_UNK1405C = 0xFFFFFFFF;
  command COPY_IMAGE. Mesa never copies into a TS-enabled destination (it asserts against it), and no source shows
  whether the BLT then updates the destination TS; see Open gaps.
- **In-place resolve:** BLT_CONFIG = INPLACE_TS_MODE | INPLACE_BOTH | INPLACE_BPP(log2 bytes per pixel);
  BLT_DEST_TS_CLEAR_VALUE0/1; BLT_DEST_ADDR; BLT_DEST_TS; state 0x14068 = number of tiles; command INPLACE.
- **Mipmap generation (GEN_MIPMAPS):** one command builds n = last_level - base_level smaller levels from a single
  2D level (one layer only, and only for formats with a BLT format). Keep the whole sequence in one command buffer:
  1. GL_FLUSH_CACHE = 0x00000C23; TS_FLUSH_CACHE = FLUSH; BLT_ENABLE = 1.
  2. Source: BLT_SRC_STRIDE and BLT_SRC_CONFIG for the base level (identity swizzle); if its TS is valid,
     BLT_SRC_TS and BLT_SRC_TS_CLEAR_VALUE0/1; BLT_SRC_ADDR.
  3. BLT_DEST_CONFIG and BLT_DEST_STRIDE with the same image description as the source.
  4. BLT_IMAGE_SIZE = width and height of the base level; BLT_SWIZZLE = identity for source and destination.
  5. For i = 0 .. n-1: BLT_MIP_ADDR(i) (0x140C0 + 4i) = address of level i+1, BLT_MIP_STRIDE(i) (0x14300 + 4i) =
     its stride (13 entries, so at most 13 generated levels). Mesa indexes the destination levels from level 1, so it
     relies on base_level being 0.
  6. BLT_MIPMAP_CONFIG (0x140B0) = NUM(n + 1) | UNK5 (bit 5, meaning unknown; always set); BLT_CONFIG = 0.
  7. BLT_SET_COMMAND = 3, BLT_COMMAND = GEN_MIPMAPS, BLT_SET_COMMAND = 3, BLT_ENABLE = 0.
  8. SEM + STALL RA->BLT. The generated levels have no valid tile status afterwards.
- **After a BLT clear:** SEM + STALL RA->BLT, then GL_FLUSH_CACHE = 0x00000C23 when both colour and depth were cleared,
  else 0x00000002 (COLOR only; Mesa writes this value even after a depth-only clear). 0xC23 is DEPTH | COLOR |
  SHADER_L1 | UNK10 | UNK11.
- Format conversion is possible between the BLT formats A8R8G8B8, X8R8G8B8, A1R5G5B5, A4R4G4B4, R5G6B5, R8G8, R8 and
  A2R10G10B10 (the last needs an R/B swap on both sides); pure integer formats are only copied unchanged.

### Image layouts

| Layout | Description | Padding (width x height, pixels) |
|---|---|---|
| Linear | Row-major | x: 16 when the RS is used (no BLT) and the image is not only sampled or the core has TEXTURE_HALIGN, else 4; y: 4 without BLT, else 1 |
| Tiled (DRM_FORMAT_MOD_VIVANTE_TILED) | 4x4 pixel tiles, tiles row-major, pixels row-major inside a tile; the row stride is that of one pixel row of the padded width, so one row of tiles takes 4 x stride bytes (the RS is given 4 x stride) | 16 x msaa_x (RS alignment) or 4 by 4 x msaa_y |
| Super-tiled (..._SUPER_TILED) | 64x64 super-tiles, row-major; each holds 8x4 groups of 2x4 tiles of 4x4 pixels, row-major at each level | 64 x 64 |
| Split tiled (..._SPLIT_TILED) | As tiled, but every second 4x4 tile goes to the second pipe's base address; offsets from each base are halved | 16 x msaa_x by 4 x msaa_y x pipes |
| Split super-tiled (..._SPLIT_SUPER_TILED) | As super-tiled, with the same alternation | 64 by 64 x pipes |

Texel offset inside a super-tile (bpp = bytes per pixel, x and y within the super-tile): group = (y / 16) x 8 + x / 8;
tile = ((y mod 16) / 4) x 2 + (x mod 8) / 4; pixel = (y mod 4) x 4 + x mod 4; offset = ((group x 8 + tile) x 16 +
pixel) x bpp. Super-tile n (row-major across the image) starts at n x 4096 x bpp. This agrees with the tile numbering
diagram in the etna_viv hardware notes ("Texture tiling"), which numbers the 256 4x4 tiles of a super-tile so that tiles
0-7 fill the top-left 8 x 16 pixels (two tiles across, four down, row-major), the next 8 the block to their right, and
tiles 64-127 the second band of 16 rows. The same notes give the resolve stride of a super-tiled image per row of
tiles (for example 0x1C00 for a 448-pixel-wide 32-bpp image, that is 448 x 4 x 4 bytes) and record that the vendor
pads render targets to a multiple of 64 pixels. The variant with SUPER_TILED_NEW (CACHE128B256BPERLINE cores) is not
described in any source found; see Open gaps.

Mipmap levels follow each other, each level padded as above and starting 64-byte aligned; each level holds all array
layers (layer stride = padded row stride x padded height); 128-bit formats are emulated as two 64-bit images (the second
half after the first, per level). Total size must be below 4 GiB. Depth/stencil buffers use MULTI (split) tiling on
multi-pipe cores without SINGLE_BUFFER, and super-tiling where supported. Colour images are super-tiled when the core
has SUPER_TILED and SUPERTILED_TEXTURE and the RS or BLT can tile the format (the RS only 16- and 32-bpp formats).
Scanout and linear images, and compressed formats, stay linear. TEXTURE_HALIGN codes (FOUR 0, SIXTEEN 1, SUPER_TILED 2,
SPLIT_TILED 3, SPLIT_SUPER_TILED 4) go into the sampler's HALIGN field.

Modifiers: DRM_FORMAT_MOD_VIVANTE_TILED (vendor 0x06, value 1), SUPER_TILED (2), SPLIT_TILED (3), SPLIT_SUPER_TILED (4).
Bits 51:48 add tile status: VIVANTE_MOD_TS_64_4 (1), TS_64_2 (2), TS_128_4 (3), TS_256_4 (4) (bytes covered x bits per
entry). Bits 55:52 add compression: VIVANTE_MOD_COMP_DEC400 (1). Selection order when importing or exporting: SUPER_TILED
(not on split-pipe cores, format must be tileable) > TILED (not on split-pipe cores) > SPLIT_SUPER_TILED (2+ pipes) >
SPLIT_TILED (2+ pipes) > LINEAR; then, with FAST_CLEAR and a shared TS, the highest TS bits, then the highest
compression bits.

### Textures

Three generations of sampler states:

- **TE (HALTI < 1), 12 samplers** (8 fragment + 4 vertex; vertex samplers start at index 8; GC400 has no vertex
  samplers): TE_SAMPLER_CONFIG0 (0x2000), SIZE (0x2040), LOG_SIZE (0x2080), LOD_CONFIG (0x20C0), 3D_CONFIG (0x2180),
  CONFIG1 (0x21C0), LOD_ADDR(sampler, lod) (0x2400 + 4 x s + 0x40 x lod, 14 levels), LINEAR_STRIDE(s, lod) (0x2C00).
- **NTE (HALTI 1-4), 32 samplers** (16 + 16; vertex from 16): NTE_SAMPLER_CONFIG0 (0x10000), SIZE (0x10080), LOG_SIZE
  (0x10100), LOD_CONFIG (0x10180), LINEAR_STRIDE (0x10280), 3D_CONFIG (0x10300), CONFIG1 (0x10380), ASTC0 (0x10500),
  BASELOD (0x10700), ADDR(s, lod) (0x10800).
- **Descriptors (HALTI5):** a 256-byte, 64-byte-aligned descriptor in memory per texture view (layout below), and per
  hardware slot the states NTE_DESCRIPTOR_ADDR(slot), NTE_DESCRIPTOR_TX_CTRL(slot) (TS_ENABLE, TS_MODE, TS_INDEX = slot,
  COMPRESSION, 128B_TILE when TS mode is 128B), NTE_DESCRIPTOR_SAMP_CTRL0 (UWRAP, VWRAP, WWRAP, MIN, MIP, MAG,
  COMPARE_ENABLE, COMPARE_FUNC, UNK21, INT_FILTER, DEPTH_STENCIL_MODE), SAMP_CTRL1 (UNK1, SRGB), SAMP_LOD_MINMAX (8.8
  fixed point), SAMP_LOD_BIAS (BIAS 8.8 and ENABLE), SAMP_ANISOTROPY (log2(max aniso) in 8.8). After changing
  descriptors write NTE_DESCRIPTOR_INVALIDATE = UNK29 | IDX(slot). Pixel samplers start at PS_SAMPLER_BASE, vertex samplers
  at VS_SAMPLER_BASE (0x20 unless the sampler allocation is unified).

Field rules shared by all three:

- CONFIG0: TYPE (1D 1, 2D 2, 3D 3, CUBE_MAP 5), UWRAP/VWRAP (REPEAT 0, MIRRORED_REPEAT 1, CLAMP_TO_EDGE 2,
  CLAMP_TO_BORDER 3), MIN/MIP/MAG (NONE 0, NEAREST 1, LINEAR 2, ANISOTROPIC 3), FORMAT (5-bit code; 0 when the format is in the
  EXT or ASTC space), ROUND_UV (set when neither min nor mag filter is nearest), ADDRESSING_MODE (TILED 0, LINEAR 3), ENDIAN, ANISOTROPY.
- CONFIG1: FORMAT_EXT (the EXT_ code from the Formats companion, or EXT_ASTC for ASTC formats), SWIZZLE_R/G/B/A, TEXTURE_ARRAY,
  SEAMLESS_CUBE_MAP, HALIGN (layout alignment code), USE_TS.
- LOG_SIZE / LOG_SIZE_EXT: log2 of width and height in 5.5 (legacy) or 8.8 (descriptor) fixed point; SIZE: width and
  height in texels (MSAA textures use the internal 2x/2x2 size).
- LOD_CONFIG: MAX and MIN in 5.5 fixed point (levels << 5), BIAS; GC3000 needs MAX >= 1 when min and mag filters differ.
- Non-power-of-two textures on cores without NON_POWER_OF_TWO must use CLAMP_TO_EDGE and no mipmaps.
- HALTI < 2 with depth compare: force NEAREST filtering.
- ASTC0: ASTC_FORMAT, ASTC_SRGB, UNK8 = UNK16 = UNK24 = 0xC. Mesa disables hardware ASTC on every core (decodes on the
  CPU), so these values have never been exercised by an open driver; see Open gaps.
- Which layouts a sampler can read: YUV formats never; compressed formats in linear layout; super-tiled with
  SUPERTILED_TEXTURE; linear with LINEAR_TEXTURE_SUPPORT; tiled when HALIGN is supported or the layout uses HALIGN_FOUR.
  Other layouts must first be converted by the RS or BLT.

Descriptor layout (byte offsets; fields as in the companion's "Texture descriptor" table): 0x00-0x3C LOD_ADDR(0..15)
(GPU address of each mip level), 0x40 CONFIG0, 0x44 SIZE (of the base level), 0x48 LINEAR_STRIDE (level 0), 0x4C
CONFIG1, 0x50 CONTROL_YUV, 0x54 STRIDE_YUV, 0x58 ASTC0, 0x5C-0x64 ASTC1-3, 0x68 BASELOD (BASELOD, MAXLOD, COMPARE),
0x6C CONFIG2 (0x00030000 | SIGNED_INT8 or SIGNED_INT16 for signed integer formats), 0x70 CONFIG3 (MSAA), 0x74
LOG_SIZE_EXT (8.8), 0x78 VOLUME (log2 depth, 8.8), 0x7C SLICE (layer stride), 0x80 BORDER_COLOR, 0x84 3D_CONFIG
(DEPTH), 0x88 LOG_SIZE, 0x8C-0x98 BORDER_COLOR_B/G/R/A. The rest of the 256 bytes is unused by the open driver. One
array or 1D-array texture puts the layer count in SIZE.HEIGHT (1D arrays) or 3D_CONFIG.DEPTH (2D arrays).

### Compute

Compute kernels use the pixel-shader instruction path with GL_API_MODE = OPENCL: CL_CONFIG (DIMENSIONS, TRAVERSE_ORDER, swath
fields, VALUE_ORDER), CL_GLOBAL_X/Y/Z and CL_WORKGROUP_X/Y/Z (pre-HALTI5 packed size/offset and size/count),
CL_GLOBAL_WORK_OFFSET_X/Y/Z, CL_WORKGROUP_COUNT_X/Y/Z, CL_WORKGROUP_SIZE_X/Y/Z, CL_GLOBAL_SCALE_X/Y/Z,
CL_THREAD_ALLOCATION, then
CL_KICKER = 0xBADABEEB starts the grid. The PPU flop-reset sequence in section 7 is a complete worked example. Kernel
arguments go in the uniform memory (SH_HALTI5_UNIFORMS on HALTI5); image descriptors are uniform vec4s (address, stride,
size as height << 16 | width, a format word such as 0x444051F0 for u8), followed in the LOAD_STATE by a 0xFFFFFFFF
padding word. The vendor driver builds 0x444051F0 from separate fields (galcore `_ProgramPPUCommand`): bits 2:0 = 0,
bit 3 = 0, bits 5:4 = 3, bits 9:6 = 7, bits 11:10 = 0, bit 12 = 1, bits 15:14 = 1, bits 18:16 = 0, bits 22:20 = 4,
bits 26:24 = 4, bits 30:28 = 4. The field names are stripped from that source, so only this split is known.

### Shader instruction set

All shader stages share one ISA; the complete encoding tables (every format and all 99 instruction forms) are in
[GCSeries.Isa.md](GCSeries.Isa.md). Summary:

- **Instruction word:** 128 bits as four little-endian 32-bit words; bit n is bit n mod 32 of word n / 32.
- **Opcode:** OPC in bits 5:0 plus OPCODE_BIT6 in bit 80; extended instructions use opcode 0x7F with a 9-bit
  sub-opcode in bits 108:100 (the SRC2 register field of an unsigned 20-bit immediate SRC2).
- **Destination:** DST_USE[12], DST (bits 26:13: AMODE[2:0], REG[9:3], COMPS write mask[13:10]), SAT[11], condition
  (COND[10:6] for ALU), RMODE[33:32] (none, rtz, rtne), PMODE[34], SKPHP[39], DENORM[42], DST_FULL[127] (32-bit result
  on half-precision cores), LOW_HALF[109] / HIGH_HALF[120] (thread selection for dual-16 mode).
- **Type:** TYPE = TYPE_BIT2 (bit 53) << 2 | TYPE_BIT01 (bits 95:94): f32 0, s32 1, s8 2, u16 3, f16 4, s16 5, u32 6,
  u8 7.
- **Sources:** three slots. SRC0: USE[43], REG[52:44], SWIZ/NEG/ABS[63:54], AMODE[66:64], RGROUP[69:67]. SRC1:
  USE[70], REG[79:71], SWIZ/NEG/ABS[90:81], AMODE[93:91], RGROUP[98:96]. SRC2: USE[99], REG[108:100], SWIZ/NEG/ABS[119:110],
  AMODE[123:121], RGROUP[126:124]. Register groups: temp 0, internal 1, uniform_0 2, uniform_1 3,
  th 4 (meaning unknown), immediate 7. Address modes: direct, a.x, a.y, a.z, a.w (relative to the address register written by MOVAR).
- **Immediates** (RGROUP 7): a 20-bit value is assembled as (AMODE bit 0) << 19 | ABS << 18 | NEG << 17 | SWIZ << 9 |
  REG; the type is AMODE >> 1: 0 = f20 (the 20 bits are the top bits of an IEEE float, value << 12), 1 = s20, 2 = u20,
  3 = f16. Immediates exist on HALTI2 and later; the open compiler uses f20 when the low 12 bits of a float are zero,
  u20 for values below 2^20 and s20 for values >= 0xFFF80000.
- **Texture instructions:** TEX_ID (sampler, bits 31:27), TEX_SWIZ (bits 42:35), coordinates in SRC0, LOD/bias/compare in
  SRC1/SRC2 as the instruction requires.
- **Control flow:** branch TARGET in bits 117:103 (absolute instruction index); conditions (gt, lt, ge, le, eq, ne,
  and, or, xor, not, nz, gez, gz, lez, lz, ...) on the source comparison.
- **Register limits:** temporaries up to register_max (64 typical) per thread, fewer threads when more are used;
  uniforms per the table above; the instruction limit is instruction_count (256-2048) for state-resident shaders and
  effectively unbounded with the instruction cache.

## 12. Display

Not applicable: GC cores have no display controller or scanout engine. They render into memory that a separate SoC
display controller scans out; linear (or, where that controller supports them, the Vivante tiled modifiers of section 11)
images are exchanged as dma-bufs. Before scanout, resolve fast-cleared or compressed surfaces (section 11, tile status).

## 13. Video and other engines

### YUV tiler

Cores with the YUV420_TILER feature convert a linear NV12 image (Y plane plus interleaved UV plane; source format code
1, the only one the open driver uses) into a YUYV image that the sampler can read:

1. Prepare: GL_FLUSH_CACHE = COLOR | DEPTH, SEM + STALL RA->PE, TS_FLUSH_CACHE = FLUSH, TS_MEM_CONFIG = 0.
2. RS cores: YUV_CONFIG = SOURCE_FORMAT(1) | ENABLE; YUV_WINDOW_SIZE = WIDTH | HEIGHT; YUV_Y_BASE/YUV_Y_STRIDE,
   YUV_U_BASE/YUV_U_STRIDE (the UV plane), YUV_V_BASE/YUV_V_STRIDE (not used for NV12) and YUV_DEST_BASE/YUV_DEST_STRIDE;
   then RS_CONFIG = 0, RS_SOURCE_STRIDE = 0, RS_CLEAR_CONTROL = 0, RS_KICKER = 0xBADABEEB; then YUV_CONFIG = 0.
3. BLT cores: BLT_ENABLE = 1; BLT_YUV_CONFIG = SOURCE_FORMAT(1) | ENABLE; BLT_YUV_WINDOW_SIZE; BLT_YUV_SRC_YADDR/YSTRIDE,
   BLT_YUV_SRC_UADDR/USTRIDE, BLT_YUV_SRC_VADDR/VSTRIDE, BLT_YUV_DEST_ADDR/DEST_STRIDE; BLT_SET_COMMAND = 3, BLT_COMMAND =
   YUV_TILE, BLT_SET_COMMAND = 3; BLT_ENABLE = 0; SEM + STALL RA->BLT.

Plane addresses are the level-0 addresses and strides of each plane. The planes must be linear.

### 2D engine (PIPE_2D)

Cores with chipFeatures.PIPE_2D (bit 9) have a separate 2D drawing engine (the "DE"), selected with GL_PIPE_SELECT = 1
and driven with the DRAW_2D command (section 10). Cores without PIPE_3D only have this engine; the kernel driver handles
them in the same way (same ring, same events, flush with GL_FLUSH_CACHE = PE2D, 2D PE profiling domain). The complete
state map (0x1200-0x1320, the filter-kernel and palette arrays at 0x1800-0x37FC, and the multi-source blocks at
0x12800-0x12CFC) is in [GCSeries.Registers2D.md](GCSeries.Registers2D.md), from libdrm's copy of the 2D register
database; the address-carrying states are those of the MMUv1 validator list in section 10.

Programming model (states from the 2D database; the sequence from libdrm `tests/etnaviv/etnaviv_2d_test.c`, which fills
rectangles of an A8R8G8B8 surface):

1. Select the 2D pipe (the kernel does this between submissions with exec_state ETNA_PIPE_2D).
2. Source (unused by a clear; the test writes 0 to all of these except DE_SRC_ADDRESS so no stale value applies):
   DE_SRC_ADDRESS, DE_SRC_STRIDE (bytes per row,
   18 bits), DE_SRC_ROTATION_CONFIG (WIDTH and ROTATION), DE_SRC_CONFIG (SOURCE_FORMAT[28:24] from DE_FORMAT, TILED,
   LOCATION memory or stream, PACK for monochrome sources, SWIZZLE, transparency), DE_SRC_ORIGIN, DE_SRC_SIZE,
   DE_SRC_COLOR_BG/FG (monochrome expansion colours), DE_STRETCH_FACTOR_LOW/HIGH.
3. Destination: DE_DEST_ADDRESS, DE_DEST_STRIDE (bytes per row), DE_DEST_ROTATION_CONFIG, DE_DEST_CONFIG = FORMAT
   (DE_FORMAT code) | COMMAND | SWIZZLE | TILED | MINOR_TILED. COMMAND chooses the operation: CLEAR 0, LINE 1, BIT_BLT 2,
   BIT_BLT_REVERSED 3 (overlapping copies), STRETCH_BLT 4, HOR_FILTER_BLT 5, VER_FILTER_BLT 6, ONE_PASS_FILTER_BLT 7,
   MULTI_SOURCE_BLT 8.
4. Raster operation: DE_ROP = ROP_FG[7:0] | ROP_BG[15:8] | TYPE[21:20] (ROP2_PATTERN 0, ROP2_SOURCE 1, ROP3 2, ROP4 3).
   The test uses ROP_FG = ROP_BG = 0xCC (the ternary raster-operation code for "copy source") with TYPE ROP4; with
   COMMAND CLEAR the clear value is written. The test's image check confirms that BOTTOM_RIGHT is exclusive (a
   rectangle from x to x + 4 fills 4 pixels).
5. Clipping: DE_CLIP_TOP_LEFT (X[14:0], Y[30:16]) and DE_CLIP_BOTTOM_RIGHT (the test sets it to the surface width and
   height, so it is exclusive as well).
6. Clear value (COMMAND CLEAR): DE_CLEAR_PIXEL_VALUE32 (newer cores), DE_CLEAR_PIXEL_VALUE_LOW/HIGH (older cores; the test
   writes the same 32-bit colour to all three), DE_CLEAR_BYTE_MASK (0xFF = all bytes).
7. The remaining states are written with neutral values: DE_CONFIG = 0, DE_SRC_ORIGIN_FRACTION = 0, DE_ALPHA_CONTROL = 0
   (no blending), DE_ALPHA_MODES = 0, DE_DEST_ROTATION_HEIGHT = 0, DE_SRC_ROTATION_HEIGHT = 0, DE_ROT_ANGLE = 0,
   DE_DEST_COLOR_KEY = 0, DE_GLOBAL_SRC_COLOR = 0, DE_GLOBAL_DEST_COLOR = 0, DE_COLOR_MULTIPLY_MODES = 0,
   DE_PE_TRANSPARENCY = 0, DE_PE_CONTROL = 0, DE_PE_DITHER_LOW = DE_PE_DITHER_HIGH = 0xFFFFFFFF (dithering off).
8. DRAW_2D with COUNT[15:8] = number of rectangles (an 8-bit field: the test draws 256 rectangles with COUNT = 0, so
   0 stands for 256), a zero word, then per rectangle TOP_LEFT (X[15:0], Y[31:16]) and
   BOTTOM_RIGHT (exclusive) in destination coordinates.
9. Three LOAD_STATE writes of 0 to state 0x0000 (the libdrm test does this after every DRAW_2D, following the vendor
   driver's streams; the purpose is not stated), then GL_FLUSH_CACHE = PE2D before the buffer is used elsewhere.

Further operations use the same states: alpha blending with DE_ALPHA_CONTROL.ENABLE and the DE_BLENDMODE factors of
DE_ALPHA_MODES; colour keying with DE_PE_TRANSPARENCY and the colour-key states; YUV sources with DE_UPLANE_*/
DE_VPLANE_* and DE_PE_CONTROL.YUV (601 or 709); rotation with DE_ROT_ANGLE (DE_ROT_MODE codes) and the rotation width
and height states; filter blits with DE_VR_* and the filter kernels; multi-source blits with DE_DE_MULTI_SOURCE and the
DE_BLOCK4/DE_BLOCK8 arrays.

Number formats of the scaling states, from the documentation strings of the etnaviv 2D register database (etna_viv
`rnndb/state_2d.xml`; libdrm's generated header drops them):

- DE_STRETCH_FACTOR_LOW.X[30:0] (horizontal) and DE_STRETCH_FACTOR_HIGH.Y[30:0] (vertical) are unsigned 15.16 fixed
  point: factor = ((source size - 1) << 16) / (destination size - 1) in that direction. A STRETCH_BLT uses only the
  integer part; the filter blits use all 31 bits.
- The filter kernels (DE_FILTER_KERNEL, and the separate horizontal and vertical tables DE_HORI_FILTER_KERNEL and
  DE_VERTI_FILTER_KERNEL) hold 16-bit coefficients, two per word (COEFFICIENT0[15:0], COEFFICIENT1[31:16]), each a
  sign bit plus 1.14 fixed point. The filter picks a kernel row with 5 bits of the sub-pixel fraction (32 phases) of
  9 taps each; the table stores only the first 17 rows because the rest mirror them, so 17 x 9 = 153 values, padded
  to 154, fill 77 words.

No tested sequence for these operations exists in the sources; see Open gaps.

### Vector graphics (PIPE_VG)

Cores with chipFeatures.PIPE_VG (bit 26) have an OpenVG pipe (exec state ETNA_PIPE_VG = 2). The Linux kernel accepts VG
submissions on cores without FE20 but has no VG profiling domains and no VG-specific state, and refuses cores that
combine PIPE_VG with FE20 (chipFeatures bit 28). The kernel side of the GC355 VG core is described by the vendor driver
(galcore `archvg/gc_hal_kernel_hardware_vg.c`, `archvg/gc_hal_kernel_hardware_command_vg.c`):

- Feature bits: chipFeatures bit 28 = FE20 (the VG core's own front end), chipMinorFeatures0 bit 13 = VG20, bit 18 =
  VG21.
- Reset: write PM_MODULE_CONTROLS = 0, wait 1 ms, set ISOLATE_GPU, pulse SOFT_RESET for 1 ms, clear ISOLATE_GPU, then
  require HI_IDLE_STATE bit 0 and HI_CLOCK_CONTROL IDLE_3D and IDLE_2D; repeat until they hold.
- MMU: the VG core uses the MMUv1 page table registers (MC_MMU_FE/TX/PE/PEZ/RA_PAGE_TABLE, 0x400-0x410) and flushes the
  TLB with LOAD_STATE GL_FLUSH_MMU = 0x1F.
- Starting the FE: without FE20 as for the 3D FE (FE_COMMAND_ADDRESS, FE_COMMAND_CONTROL = ENABLE | PREFETCH). With
  FE20: write the address to 0x500 and the fetch count to 0x504. HI_INTR_ENBL holds the enabled event mask; events
  arrive in HI_INTR_ACKNOWLEDGE.
- FE20 command encoding: opcode in bits 31:28, every command 8 bytes (aligned to 8; command buffers 64-byte aligned):

| Opcode | Command | Fields |
|---|---|---|
| 0x0 | END | interrupt id in bits 4:0 (raised when the FE stops) |
| 0x3 | STATE | state address (byte offset / 4) in bits 11:0, pipe in bits 13:12, count in bits 27:16; followed by the values (4 x (count + 1) bytes in all) |
| 0x5 | FETCH | count in bits 20:0, second word = address: continue at another buffer (the FE20 LINK) |
| 0x6 | CALL | count in bits 20:0, second word = address |
| 0x7 | RETURN | header only (8 bytes reserved) |
| 0x9 | RESTART | count in bits 20:0, bit 24 = 1 when count is 0 (begin/end mark), second word = address |

- Events: STATE GL_EVENT (0x3804) with pipe 0. On VG21 cores the value is EVENT_ID[4:0] | SOURCE[12:8] with sources
  0x10, 0x12, 0x14 for tessellators 1-3, 0x0F, 0x11, 0x13 for VG units 1-3 and 0x07 for the pixel engine and rasterizer;
  older VG cores use FROM_FE (bit 5) or FROM_PE (bit 6). Without FE20, events are the 3D GL_EVENT with FROM_PE, and END is
  preceded by such an event.
- The kernel also reserves an interrupt for "tessellation buffer overflow".

The VG pipe's own states (paths, tessellation, paint, image) are written by the user-space VG driver and are not in any
source available here; see Open gaps.

### Neural-network and tensor units

Cores with NN or TP cores (chipFeatures and minor feature words NN_*, TP_*, VIP_V7, NN_XYDP0; HI_IDLE_STATE bits NN and
TP; PM_MODULE_CONTROLS bit 22) are covered in [VipNpu.md](VipNpu.md). They share this document's host interface,
identification, reset, MMU, FE and command ring; the NPU job descriptors and the convolution/tensor units are in the NPU
document.

## 14. Interrupts

One level-sensitive interrupt line. HI_INTR_ACKNOWLEDGE (0x10) returns and clears all pending causes in one read; there is
no separate mask other than HI_INTR_ENBL (written 0xFFFFFFFF after every reset).

| Bit | Cause | Handling |
|---|---|---|
| 0-29 | Event n reached (GL_EVENT with EVENT_ID n, or END with EVENT_ENABLE) | Signal the fence bound to event n; if it was a sync point, run its work and restart the FE; free the event. Events can complete out of order: keep "completed fence" as the highest seqno seen |
| 30 | MMU_EXCEPTION | Decode (below), mark the core faulted and let the hang handler reset it |
| 31 | AXI_BUS_ERROR | Log; HI_AXI_STATUS gives WR_ERR_ID, RD_ERR_ID and DET_WR_ERR/DET_RD_ERR |

MMU fault decode: read MMUv2_STATUS (0x188), or MMUv2_SEC_STATUS in kernel-secure mode. It holds four 4-bit exception
codes (EXCEPTION0..3 at bits 4i+3:4i), one per MMU client; for each non-zero code read the faulting address from
MMUv2_EXCEPTION_ADDR(i) (0x190 + 4i), or MMUv2_SEC_EXCEPTION_ADDR in secure mode. Codes: 1 slave (STLB) not present,
2 page not present, 3 write violation, 4 out of bounds, 5 read security violation, 6 write security violation. MMUv1
cores report no faults; unmapped accesses read the bad page.

Read the interrupt status in the handler, not in a deferred thread: the read is what clears it.

On cores with the asynchronous BLT front end (section 10), the vendor driver's handler (galcore
`gckHARDWARE_Interrupt`) also reads HI_BLT_INTR (0x0D4) every time: its bits 30:0 are the events raised by that front
end (bit 31 is ignored), and the read also refreshes FE_DESC_AVAIL. A value of 0 in HI_INTR_ACKNOWLEDGE alone means
"not this device" only when the core has no such second front end. Galcore decodes the secure MMU status
(MMUv2_SEC_STATUS) with the same 4-bit fields as MMUv2_STATUS, and reads the single secure exception address register
instead of the per-client array.

## 15. Power, clocks, thermal, reset

### Clocks and power gating

- Clock enable order and reset deassert: section 4. Clock disable is the reverse.
- Module-level clock gating (PM_POWER_CONTROLS.ENABLE_MODULE_CLOCK_GATING, with the per-module exceptions of section 7)
  is the only power saving inside the core. Turn it off while reading performance counters (counters of gated modules
  do not count) and back on afterwards.
- Runtime suspend (Linux: 200 ms autosuspend after the last job): refuse while jobs are in flight or while any unit
  other than FE and MC is busy (HI_IDLE_STATE & idle_mask & ~(FE | MC) != idle_mask & ~(FE | MC)). Then stop the FE
  (section 10, "Stopping"), wait for idle (100 ms), and gate clocks. All core state is lost: on resume enable the clocks,
  set the clock divider and run the hardware initialisation (section 7; Linux does not soft-reset here), then restore
  the MMU and start the ring idle loop when the next job arrives; the first job must re-select its pipe.
- Power domains: the core may sit in a SoC power domain (device-tree `power-domains`); powering it off has the same
  effect as a reset.

### Frequency scaling and thermal

- freq_scale is a throttle step from 0 (full speed) to 6. A thermal cooling device with 7 states (maximum state 6) sets
  it.
- Cores with DYNAMIC_FREQUENCY_SCALING (chipMinorFeatures2 bit 14): the SoC clocks core and shader are set to
  base_rate >> freq_scale.
- Other cores: HI_CLOCK_CONTROL.FSCALE_VAL = 1 << (6 - freq_scale) (64 = full speed, 1 = slowest), loaded with
  FSCALE_CMD_LOAD (set, then clear). The vendor driver treats FSCALE_VAL as the core clock rate in 64ths of
  full speed: `gckHARDWARE_SetClock` accepts any value 1..64 (not only powers of two), 64 is its full-speed value, and
  `gckHARDWARE_SetFscaleValue` multiplies the GPU timeout by 64 / FSCALE_VAL when it changes the value (galcore
  `gc_hal_kernel_hardware.c`). No source states the hardware definition beyond this use.
- The WAIT length of the idle loop is scaled at the same time (section 7) and the PM_PULSE_EATER base value is fixed per
  core (section 7). DVFS_PERIOD[15:8] holds 0x08 in the base value.

Vendor use of the clock registers (galcore):

1. Changing the core clock scale: stall the command queue and power the core on; save PM_MODULE_CONTROLS and write it
   with bits 0-9 and 11 set (module clock gating off); write HI_CLOCK_CONTROL = FSCALE_VAL(v) | FSCALE_CMD_LOAD with
   CLK3D_DIS and CLK2D_DIS clear, then the same without FSCALE_CMD_LOAD; restore PM_MODULE_CONTROLS. `gckHARDWARE_SetClock`
   additionally rewrites PM_PULSE_EATER as 0x01020800 | (old value & 0xFF) after a core scale change.
2. Shader clock scale (separate from the core clock): PM_PULSE_EATER bits 7:1 = shader scale (1..64), bit 16 = 0,
   bit 17 = 1, written once with bit 0 = 1 and once with bit 0 = 0. So bit 0 is the load strobe of the shader scale in
   galcore, where Linux calls it DISABLE and leaves it set after the reset; Linux never sets a shader scale.
3. DVFS load measurement (builds with `gcdDVFS`): PM_PULSE_EATER bits 16 = 1, 18 = 1, 19 = 0, 20 = 1, 22 = 0, 23 = 1
   configure it; DVFS_PERIOD = the smallest p with 64 << p >= window x frequency x 1000 (window = galcore's analysis
   window, frequency = the core clock as galcore passes it). The load is read from 0x110 as four 8-bit fields; galcore
   then reads 0x114 and, for every byte of it that equals 1, sets the matching byte of the load to 1. Which units the
   four bytes stand for, and the unit of the reading, are not stated.
4. Before a reset, galcore saves a 64-bit context id from the FE debug registers (FE debug index register 0x470 with
   index 0x53 and 0x54, data register 0x450) for its post-mortem log.

The other single bits of PM_PULSE_EATER (16, 17, 19, 20, 22, 23) have no names in any source; only the values above are
used.

### Reset and hang recovery

- Reset sequence: section 7. A reset loses all state including the MMU enable; MMUv2 cores must go through the restore
  sequence again (section 9).
- Hang detection (Linux): a job gets 500 ms. When the timer fires, it is not a hang if any of these changed since the
  last check: the completed fence, FE_DMA_ADDRESS (moved backwards or by more than 16 bytes; small movements are the idle
  WAIT/LINK), or for 3D jobs the current primitive id (write MC_PROFILE_CONFIG0 with the FE field = FE_CURRENT_PRIM, read
  MC_PROFILE_FE_READ). Otherwise: capture a dump (the registers listed below, ring, buffers), reset, retire every allocated
  event (the GPU will never signal them), run the hardware initialisation, and resubmit the remaining jobs. At most 4 jobs
  are in flight on the hardware at once.
- The register dump list used for post-mortem: HI_AXI_STATUS, HI_CLOCK_CONTROL, HI_IDLE_STATE, HI_AXI_CONFIG, HI_INTR_ENBL,
  HI_CHIP_IDENTITY, HI_CHIP_FEATURE, HI_CHIP_MODEL, HI_CHIP_REV, HI_CHIP_DATE, HI_CHIP_TIME, HI_CHIP_MINOR_FEATURE_0,
  HI_CACHE_CONTROL, HI_AXI_CONTROL, the four PM registers, the five MC_MMU_*_PAGE_TABLE, MC_DEBUG_MEMORY, the five
  MC_MEMORY_BASE_ADDR_*, MC_TIMING_CONTROL, MC_BUS_CONFIG, and FE_DMA_STATUS, FE_DMA_DEBUG_STATE, FE_DMA_ADDRESS,
  FE_DMA_LOW, FE_DMA_HIGH, FE_AUTO_FLUSH.

Dump file format (Linux devcoredump, a software convention useful for compatible tools): a sequence of 32-byte object
headers {le32 magic 0x414E5445 ("ETNA"), le32 type, le32 file_offset, le32 file_size, le64 iova, le32 data[2]} followed
by the object data. Types: 0 registers (array of {le32 reg, le32 value}), 1 MMU page tables, 2 the ring, 3 the command
buffer, 4 buffer map, 5 buffer contents, 6 end.

### Performance counters

Counters are read by the CPU at sync points (section 10) before and/or after a job, with module clock gating disabled.
For "per pipe" signals, select each pixel pipe in HI_CLOCK_CONTROL.DEBUG_PIXEL_PIPE, read, sum the values, and select
pipe 0 again afterwards (leaving another pipe selected can hang the GPU). A signal is read by writing its selector
value, already shifted into the domain's field, as the whole MC_PROFILE_CONFIGn register (the other domains' fields
become 0), and then reading the domain's MC_PROFILE_*_READ register.

Linux order at the sync points: before the job, clear PM_POWER_CONTROLS.ENABLE_MODULE_CLOCK_GATING, then take the PRE
samples; after the job, take the POST samples, set ENABLE_MODULE_CLOCK_GATING again (the Linux initialisation of
section 7 sets it on every core, so this restores the initial state; galcore's initialisation leaves it clear on
GC7000 r6202 only, and a driver following galcore there must not set it again), and only then write each request's sequence number into its
buffer, so that user space sees the sequence number after the values.

| Domain | Config / read registers | Signals |
|---|---|---|
| HI (3D) | MC_PROFILE_CONFIG2 / MC_PROFILE_HI_READ | TOTAL_READ_BYTES8, TOTAL_WRITE_BYTES8 (direct registers HI_PROFILE_READ_BYTES8 / WRITE_BYTES8, per pipe), TOTAL_CYCLES (HI_PROFILE_TOTAL_CYCLES, or MC_PROFILE_CYCLE_COUNTER on GC880/GC2000/GC2100), IDLE_CYCLES (HI_PROFILE_IDLE_CYCLES, or HI_PROFILE_TOTAL_CYCLES on those three), AXI_CYCLES_READ_REQUEST_STALLED, AXI_CYCLES_WRITE_REQUEST_STALLED, AXI_CYCLES_WRITE_DATA_STALLED |
| PE (3D) | CONFIG0 / PE_READ, per pipe | PIXEL_COUNT_KILLED_BY_COLOR_PIPE, _KILLED_BY_DEPTH_PIPE, _DRAWN_BY_COLOR_PIPE, _DRAWN_BY_DEPTH_PIPE |
| SH | CONFIG0 / SH_READ | SHADER_CYCLES, PS_INST_COUNTER, RENDERED_PIXEL_COUNTER, VS_INST_COUNTER, RENDERED_VERTICE_COUNTER, VTX/PXL_BRANCH_INST_COUNTER, VTX/PXL_TEXLD_INST_COUNTER (the last six per pipe) |
| PA | CONFIG1 / PA_READ | INPUT_VTX_COUNTER, INPUT_PRIM_COUNTER, OUTPUT_PRIM_COUNTER, DEPTH_CLIPPED_COUNTER, TRIVIAL_REJECTED_COUNTER, CULLED_COUNTER (last three per pipe) |
| SE | CONFIG1 / SE_READ | CULLED_TRIANGLE_COUNT, CULLED_LINES_COUNT |
| RA | CONFIG1 / RA_READ | VALID_PIXEL_COUNT, TOTAL_QUAD_COUNT, VALID_QUAD_COUNT_AFTER_EARLY_Z, TOTAL_PRIMITIVE_COUNT, PIPE_CACHE_MISS_COUNTER, PREFETCH_CACHE_MISS_COUNTER, CULLED_QUAD_COUNT |
| TX | CONFIG1 / TX_READ | TOTAL_BILINEAR_REQUESTS, TOTAL_TRILINEAR_REQUESTS, TOTAL_DISCARDED_TEXTURE_REQUESTS, TOTAL_TEXTURE_REQUESTS, MEM_READ_COUNT, MEM_READ_IN_8B_COUNT, CACHE_MISS_COUNT, CACHE_HIT_TEXEL_COUNT, CACHE_MISS_TEXEL_COUNT |
| MC | CONFIG2 / MC_READ | TOTAL_READ_REQ_8B_FROM_PIPELINE, TOTAL_READ_REQ_8B_FROM_IP, TOTAL_WRITE_REQ_8B_FROM_PIPELINE |
| PE (2D) | CONFIG0 / PE_READ, per pipe | PIXELS_RENDERED_2D |

Selector values are the MC_PROFILE_CONFIGn field values in the Registers companion.

## 16. Quirks and workarounds

| Core | Quirk | Workaround |
|---|---|---|
| GC7000 r6009 (Linux applies it to all cores) | FE_DMA_STATUS..FE_AUTO_FLUSH read stale once | Read twice |
| GC300 rev < 0x2000 | PM registers at +0x100 | Offset PM accesses |
| GC300 rev 0x2201 | Reports a wrong revision | Treat as rev 0x1051 when HI_CHIP_DATE/TIME match (section 1) |
| GC600 rev 0x19 | Product and ECO id registers unusable | Skip them |
| i.MX6QP GC3000 | Reports model 0x2000 rev 0xFFFF5450 | Treat as GC3000 rev 0x5450 |
| GC320 r5007/r5220 (unless CHIP_TIME 0x2062400) | Too many outstanding memory reads (galcore names the field "maximum outstanding reads") | MC_DEBUG_MEMORY low byte = 0x0C / 0x08 |
| GC2000 r5108 | Bus configuration | Linux: MC_BUS_CONFIG FE_BUS_CONFIG = 1, TX_BUS_CONFIG = 0. Galcore: only bit 3 set and bit 7 cleared (section 7); Linux's value is the one in use upstream |
| Several (section 7 list) | Position consumes two varying slots | Report varyings_count - 1 |
| Cores with INSTRUCTION_CACHE (GC3000 class) not in the vendor database | SPECS_2 reports fewer than 512 instructions | Use 512 (Mesa applies this when it falls back to the kernel feature words) |
| Cores with the NO_ASTC feature | No usable ASTC | Clear TEXTURE_ASTC |
| BLT cores without BLT_8BPP_256TILE_FC_FIX | BLT cannot fast-clear 8-bpp MSAA images | No tile status for 8-bpp MSAA images |
| Cores without V4_COMPRESSION | PE_COLOR_FORMAT.OVERWRITE breaks the older (v1/v2) colour compression | Clear OVERWRITE on a compressed render target |
| Several (section 7 list) | Module clock gating bugs (PA, PE, TX, SE, RA, SH_EU, RA_EZ/HZ, bit 15) | Disable gating for those modules |
| GC2000 r5108, GC880 | Instruction count field 0 means 512 | Use 512 |
| GC700 | FAST_CLEAR bit set but broken | Clear the feature |
| GC500 rev <= 2, GC300 | PIPE_2D not reported | Set it |
| MC1.0 3D cores with the ring at or above 1.875 GiB | TS ignores the linear-window offset | Disable fast clear (Mesa: only allow fast clear with MC20 or an MMUv2) |
| All i.MX6 | AXI cache attributes | HI_AXI_CONFIG AWCACHE = ARCACHE = 2 |
| GC400 (some) | Random vertex attributes enabled after reset | Write every vertex element config at context start |
| GC600 | Hang on consecutive RS clears | GL_FLUSH_CACHE COLOR \| DEPTH between them |
| All RS cores | Width not a multiple of 16 corrupts memory or hangs | Pad to 16 x 4 |
| GC3000 | Wrong LOD when min and mag filters differ and max LOD is 0 | Force max LOD >= 1 |
| Model < 0x1000 except GC880 | No z / w in the clipper | Divide z by w in the vertex shader |
| HALTI < 2 | Shadow compare with linear filtering broken | Force nearest |
| Cores without PE_RGBA16I_FIX | RGBA16 integer rendering broken | Render as RG32 uint |
| Cores without PE_DITHER_FIX | Stencil value mask handling (Mesa's guess) | Mesa's "correct_stencil_valuemask" only with the fix |
| All with ASTC | Hardware ASTC disabled by Mesa | Decode on the CPU |
| GC8000 r6205 | Shader flops need a reset | PPU flop reset at ring start (section 7) |
| GC400 | No vertex texture units | Report 0 vertex samplers |
| Pre-HALTI1 GC1000 with > 256 constants | Only 64 PS uniforms in split mode | Limit PS uniforms |
| HALTI5 parts | Shaders must be fetched through the instruction cache; prefetch after loading | VS/PS_ICACHE_PREFETCH = 0 plus SEM/STALL RA->PE |
| GC1000 r5035 (galcore) | HZ use of the L2 (galcore: "disable HZ-L2") | MC_DEBUG_MEMORY bit 12 set |
| GC880 r5107 (galcore) | Too many outstanding memory reads | MC_DEBUG_MEMORY low byte = 0x10 |
| GC4000 r5208/r5222 (galcore) | Pulse eater | Base value with bit 23 set (0x01DB0880) |
| GC1000 r5039/r5040, GC2000 r5140 (galcore) | Pulse eater | Bit 16 clear, bit 17 set |
| GC2500 r5422 (galcore) | AXI switch mode | HI_COMPRESSION_FLAGS bits 1:0 = 2 ("split to 64") |
| GC880 r5106 (galcore) | Slow jobs | GPU timeout 140 s |
| Cores without back-to-back event support (galcore "extra event states") | Consecutive events lost | Five dummy writes to state 0x0400 after each event |
| Cores with 64K_L2_CACHE (galcore) | L2 must be flushed in the idle loop | GL_FLUSH_CACHE SHADER_L2 between WAIT and LINK |
| Cores with SNAPPAGE_CMD and SH_SNAP2PAGE_FIX (galcore) | Pipe flush | SNAP_PAGES 0x1F after the flush |
| PIPE_VG cores with FE20 | Different front end | Linux refuses them; galcore uses the FE20 path (section 13) |

## 17. Kernel-to-user interface

The reference is Linux's etnaviv DRM driver (render node, driver name "etnaviv"). All structures are naturally aligned
with explicit padding, identical for 32- and 64-bit user space. Ioctl numbers are DRM_COMMAND_BASE + n.

| n | Ioctl | Direction | Structure (fields in order) |
|---|---|---|---|
| 0x00 | GET_PARAM | IOWR | drm_etnaviv_param {u32 pipe, u32 param, u64 value} |
| 0x01 | SET_PARAM | | number reserved in the header; no handler (the ioctl fails) |
| 0x02 | GEM_NEW | IOWR | drm_etnaviv_gem_new {u64 size, u32 flags, u32 handle} |
| 0x03 | GEM_INFO | IOWR | drm_etnaviv_gem_info {u32 handle, u32 pad, u64 offset (mmap offset, out)} |
| 0x04 | GEM_CPU_PREP | IOW | drm_etnaviv_gem_cpu_prep {u32 handle, u32 op, drm_etnaviv_timespec timeout} |
| 0x05 | GEM_CPU_FINI | IOW | drm_etnaviv_gem_cpu_fini {u32 handle, u32 flags (must be 0)} |
| 0x06 | GEM_SUBMIT | IOWR | drm_etnaviv_gem_submit (below) |
| 0x07 | WAIT_FENCE | IOW | drm_etnaviv_wait_fence {u32 pipe, u32 fence, u32 flags, u32 pad, timespec timeout} |
| 0x08 | GEM_USERPTR | IOWR | drm_etnaviv_gem_userptr {u64 user_ptr, u64 user_size, u32 flags, u32 handle} |
| 0x09 | GEM_WAIT | IOW | drm_etnaviv_gem_wait {u32 pipe, u32 handle, u32 flags, u32 pad, timespec timeout} |
| 0x0A | PM_QUERY_DOM | IOWR | drm_etnaviv_pm_domain {u32 pipe, u8 iter, u8 id, u16 nr_signals, char name[64]} |
| 0x0B | PM_QUERY_SIG | IOWR | drm_etnaviv_pm_signal {u32 pipe, u8 domain, u8 pad, u16 iter, u16 id, char name[64]} |

drm_etnaviv_timespec is {s64 tv_sec, s64 tv_nsec}: an absolute CLOCK_MONOTONIC deadline.

**Pipes.** "pipe" selects the GPU core (0..3, ETNA_MAX_PIPES = 4) in the order the cores were bound; an absent core gives
ENXIO, pipe >= 4 gives EINVAL.

**GET_PARAM** values: 0x01 GPU_MODEL, 0x02 GPU_REVISION, 0x03 FEATURES_0 (chipFeatures), 0x04..0x0F FEATURES_1..12
(chipMinorFeatures0..11), 0x10 STREAM_COUNT, 0x11 REGISTER_MAX, 0x12 THREAD_COUNT, 0x13 VERTEX_CACHE_SIZE, 0x14
SHADER_CORE_COUNT, 0x15 PIXEL_PIPES, 0x16 VERTEX_OUTPUT_BUFFER_SIZE, 0x17 BUFFER_SIZE, 0x18 INSTRUCTION_COUNT, 0x19
NUM_CONSTANTS, 0x1A NUM_VARYINGS, 0x1B SOFTPIN_START_ADDR (4 MiB on MMUv2, ~0 otherwise), 0x1C PRODUCT_ID, 0x1D
CUSTOMER_ID, 0x1E ECO_ID; any other value EINVAL. The values are the identification results after the database and the
quirks of sections 1 and 7 have been applied.

**GEM_NEW** flags: one cache mode in bits 19:16 (ETNA_BO_CACHED 0x10000, WC 0x20000, UNCACHED 0x40000) plus
ETNA_BO_FORCE_MMU 0x100000 (never use the MMUv1 linear bypass); any other bit is EINVAL. Size is rounded up to pages.

**GEM_CPU_PREP / FINI:** op = READ 1 | WRITE 2 | NOSYNC 4. PREP waits (until the timeout, ETIMEDOUT; with NOSYNC it
returns EBUSY at once instead of waiting) until the GPU no longer reads (for WRITE) or writes (for READ) the buffer, then
makes a cached buffer coherent for the CPU; FINI hands it back to the device (cache clean). Unknown handles ENOENT.

**GEM_SUBMIT** {u32 fence (out), u32 pipe, u32 exec_state (ETNA_PIPE_3D 0, 2D 1, VG 2), u32 nr_bos, u32 nr_relocs,
u32 stream_size (bytes, multiple of 4, at most 128 KiB), u64 bos, u64 relocs, u64 stream, u32 flags, s32 fence_fd,
u64 pmrs, u32 nr_pmrs (at most 128), u32 pad}. nr_bos and nr_relocs are each at most 128K entries. EINVAL for: a
stream_size that is not a multiple of 4 or is too large, an exec_state other than 0..2, a flag outside NO_IMPLICIT 1 |
FENCE_FD_IN 2 | FENCE_FD_OUT 4 | SOFTPIN 8, SOFTPIN on an MMUv1 system, or a count above its limit.

- bos: array of drm_etnaviv_gem_submit_bo {u32 flags (READ 1, WRITE 2), u32 handle, u64 presumed}. With ETNA_SUBMIT_SOFTPIN
  (flag 0x8, MMUv2 only), presumed is the GPU address the buffer must be mapped at, at or above SOFTPIN_START_ADDR; the
  stream then contains final addresses and nr_relocs must be 0.
- relocs: drm_etnaviv_gem_submit_reloc {u32 submit_offset (byte offset of the address word in the stream, 4-aligned,
  increasing), u32 reloc_idx (index into bos), u64 reloc_offset (added to the buffer's GPU address; must lie inside the
  buffer), u32 flags (0)}. The kernel writes the address into the copied stream.
- pmrs: drm_etnaviv_gem_submit_pmr {u32 flags (PRE 1 = sample before the stream, POST 2 = after), u8 domain, u8 pad,
  u16 signal, u32 sequence, u32 read_offset, u32 read_idx}. domain and signal index the PM_QUERY lists for the
  submission's exec_state. The kernel writes the sampled 32-bit value into buffer read_idx at 32-bit word index
  read_offset (read_offset must be non-zero and is range-checked as a byte offset), and after the POST samples writes
  sequence into word 0 of the same buffer, which user space polls.
- flags: NO_IMPLICIT 0x1 (skip implicit buffer synchronisation), FENCE_FD_IN 0x2 (wait on sync file fence_fd first),
  FENCE_FD_OUT 0x4 (return a sync file in fence_fd), SOFTPIN 0x8.
- The kernel copies the stream into the command area, validates it on MMUv1 (section 10), applies relocations, appends
  the return LINK and queues it. The fence returned is a per-core sequence number usable with WAIT_FENCE.
- The stream must be in the pipe state given by exec_state; the kernel switches pipes between submissions.

**WAIT_FENCE / GEM_WAIT:** flags NONBLOCK 1 (return EBUSY instead of waiting). WAIT_FENCE waits for a fence number on a
pipe; GEM_WAIT waits until a buffer is idle on that pipe. ETIMEDOUT on timeout.

**GEM_USERPTR:** flags READ 1 and/or WRITE 2 (at least one); user_ptr and user_size page-aligned; the memory is pinned
and mapped like a buffer object.

**PM_QUERY_DOM / PM_QUERY_SIG:** iterate domains and signals: pass iter (start 0); the kernel fills id, name and
nr_signals and sets iter to the next index, or 0xFF (domains) / 0xFFFF (signals) after the last.

Memory mapping: mmap the DRM file at the offset from GEM_INFO; the mapping type follows the buffer's cache flag.

## 18. Implementation checklist

1. Map the MMIO window; enable clocks (reg, bus, core, shader), deassert reset (section 4).
2. Identify the core (section 1): model, revision, ids, feature words, specs; apply the database and quirks; compute
   limits, idle mask, MMU generation and security mode (and, for the vendor database, feature word 7 at 0x0DC).
3. Soft-reset (section 7) and run the hardware initialisation: clock gating, AXI config, bus fixes, pulse eater,
   HI_INTR_ENBL.
4. Allocate the 512 KiB command area (32-bit memory), the 4 KiB ring and the 4 KiB bad page; choose memory_base.
5. MMU: MMUv1 page table and restore, or MMUv2 MTLB/STLB, PTA in secure mode, and the bootstrap restore (section 9).
6. Write the ring (optional PPU flop reset, WAIT/LINK), start the FE.
7. Interrupt handler: events 0-29, MMU fault decode, AXI error.
8. Submission: copy, validate (MMUv1), relocate, return LINK, prologue for MMU flush and pipe switch, WAIT patching.
9. Fences, events (30), sync points, at most 4 jobs in flight, 500 ms hang check with progress detection, reset and
   recovery.
10. Runtime suspend/resume with full re-initialisation; thermal throttle with FSCALE or SoC clocks.
11. Performance counter sampling at sync points.
12. User-space API (section 17) or an equivalent in-kernel interface.
13. 3D driver: context init, flush rules, vertex fetch, shader loading per core class, uniforms, linking, viewport,
    PE and render targets, MSAA, TS and fast clear, RS or BLT for clears/resolves/copies, layouts and modifiers,
    samplers (TE/NTE/descriptors), compute dispatch, and a compiler for the ISA (GCSeries.Isa.md).
14. Optional, vendor-driver features (section 10): 64-bit fences and WAIT_FENCE, CHIP_SELECT for shared multi-core
    command buffers, the asynchronous BLT FE and the multi-channel FE on cores whose database entry has them, and
    the 2D engine (section 13, [GCSeries.Registers2D.md](GCSeries.Registers2D.md)).
15. Test on each core class: pre-HALTI (GC400/GC600/GC880), HALTI0-2 (GC2000/GC3000), HALTI5 (GC7000) with and without
    BLT, multi-pipe (GC2000/GC3000 with 2 pipes, with and without SINGLE_BUFFER), MMUv1 and MMUv2.

## 19. Open gaps

Searched for each item: the Linux etnaviv driver, Mesa (gallium driver, compiler, hw databases), libdrm's etnaviv tests,
NXP's galcore vendor driver (`nxp-linux-imx`, `drivers/mxc/gpu-viv`, kernel, VG and trusted-application parts), the
etna_viv hardware notes and 2D register database, and web searches by register or feature name. The galcore user-space
libraries, which would answer several of these, are not available as source. Each entry says what is unknown and how
to settle it.

### No public source describes it

- **SUPER_TILED_NEW layout** (CACHE128B256BPERLINE cores): no source describes how it differs from the super-tiled
  layout of section 11. Rendering and sampling work without knowing it (the GPU writes and reads the layout itself);
  it matters only for CPU access and sharing with other devices. Experiment: on such a core, render a gradient (each
  pixel encodes its x, y) into a super-tiled target with the bit set, read the memory back and map each address to
  its pixel.
- **DRAW_INDIRECT and COMPUTE_INDIRECT parameter layout:** only Mesa's API layout for draws ({count, instance_count,
  first, base_instance} or the indexed variant), and nothing for compute (the vendor database names the features
  only). Experiment: fill the parameter buffer with distinct values per word and see which ones change the vertex
  count, instance count and start; for compute, which words give the workgroup counts.
- **DEC400 compression** (VIVANTE_MOD_COMP_DEC400): only the TS clear value and galcore's two DEC400EX initial values
  are known; the compressed format and the DEC400 register block are not in any source here. A driver can leave
  DEC400 compression off.
- **VG pipe states** (paths, tessellation, paint, image): only the GC355 kernel side is known (section 13). A kernel
  driver can run VG command streams built by user space; a VG user-space driver cannot be written from this document.
- **Trusted firmware of kernel-secure SoCs:** the galcore TA shows the register sequence (section 9), but the
  interface between the normal-world kernel and the SoC's actual trusted firmware is vendor-specific and not covered.
  Linux and galcore's "secure in normal world" mode program the secure registers from the normal-world kernel instead.

### Not needed by a driver

These are hardware internals or names that a driver can do without: it writes the known values, or does not use the
feature, as the open drivers do.

- **CALL/RETURN on the 3D FE:** encodings only; no driver (open or galcore) emits them. LINK covers every use.
- **SNAP_PAGES bit meanings:** galcore only writes 0x1F; write that value on the cores that need it (section 16).
- **WAIT_FENCE mode values other than 2**, and the meaning of LINK PREFETCH bit 8 that galcore sets on its USC-reset
  builds: only mode 2 and the plain PREFETCH count are ever used.
- **BLT into TS-enabled destinations:** no driver does it (Mesa asserts against it); resolve or disable the
  destination TS first.
- **Unknown fields and magic values** copied from vendor traces: PA_VIEWPORT_UNK00A80 = 0x38A01404,
  VS_HALTI1_UNK00884, PS_HALTI3_UNK0103C, BLT_UNK140A0/1409C/14058/1405C, PE_LOGIC_OP 0x000E4000, GL_FLUSH_CACHE bits
  10, 11 and 14, the field names of the 0x444051F0 image format word (its bit split is in section 11), the DEC400EX
  register fields (galcore writes 0x02010188 and 0x003FC104), the three zero writes to state 0 after a DRAW_2D. Keep
  the values; only the names are missing.
- **CO and WD blocks:** named in the database, never written by any driver; leave them at their reset values.
- **GL_STALL_TOKEN FLIP0/FLIP1:** no source sets them (Mesa writes the state with both clear); a driver leaves them 0.
- **PM_PULSE_EATER bits 16, 17, 19, 20, 22, 23:** only the values galcore and Linux write are known (sections 7, 15);
  write those values.
- **chipMinorFeatures7..11:** no register holds them (galcore reads up to 0x0DC, feature word 7, only); they come only
  from the vendor database, and cores missing from it have them zero, which the open drivers handle.

### Needs a hardware test

The sources document the expected behaviour; only a run on the hardware confirms it.

- **Sync-point restart address:** Linux restarts at FE_DMA_ADDRESS + 2; galcore's (uncalled) restart helper uses
  FE_DMA_ADDRESS itself. Test both on one core; if both work the FE ignores address bits 2:0.
- **Synchronisation of GPU-written indirect parameters:** write the parameters with a BLT or shader and test whether a
  SEM/STALL to the FE (with and without a cache flush) is needed before the indirect command reads them.
- **BLT_MIPMAP_CONFIG.UNK5 and GEN_MIPMAPS with base level > 0:** generate mipmaps from level 1 with UNK5 set and clear
  and compare with a CPU reduction.
- **Minimum shader-code alignment:** galcore and the Linux flop reset use 64 bytes. Test by loading a shader at 64,
  32, 16 and 8-byte offsets through the instruction cache and checking the result.
- **Module clock gating re-enabled after performance sampling** (section 15): harmless on every core Linux supports
  according to its initialisation; on GC7000 r6202 galcore leaves it off. Test sampling on that core.
- **Galcore versus Linux initialisation values** (section 7): pulse-eater base, MC_BUS_CONFIG on GC2000 r5108,
  HI_AXI_CONFIG on cores galcore leaves alone, extra clock-gating disables, the soft-reset hold time. Use Linux's;
  switch to galcore's on a core that hangs or corrupts.
- **ASTC:** the ASTC0 settings of section 11 have never been used by an open driver. Test by sampling each block size
  and comparing with a CPU decode.
- **The super-tile formula** of section 11 matches the etna_viv notes; confirm it by rendering a coordinate gradient.
- **Asynchronous BLT FE, multi-channel FE, WAIT_FENCE, fence-out states and CHIP_SELECT:** documented from galcore
  only; no open driver uses them.
- **2D engine programming beyond a clear** (stretch and filter blits, blending, rotation, YUV, multi-source): the
  states and number formats are known, the sequences are not tested.
- **Nothing in this document has been run on hardware or in an emulator** by the author; QEMU has no Vivante model, so
  every part needs an i.MX6/i.MX8 (or similar) board.
