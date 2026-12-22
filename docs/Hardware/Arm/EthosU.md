# Arm Ethos-U55, Ethos-U65 and Ethos-U85 NPUs

This document describes the Arm Ethos-U65 and Ethos-U85 neural processing units as they are driven by the Linux `ethosu` accel
driver (`drivers/accel/ethosu`) and the Mesa `ethosu` Gallium/Teflon driver (`src/gallium/drivers/ethosu`). An Ethos-U is a
fixed-function inference engine for 8- and 16-bit quantised networks: it has no instruction set, no MMU and no firmware. The host
writes a few control registers (command-stream base and size, eight region base pointers, AXI and memory attributes) and starts the
unit; the NPU then fetches and executes a linear **command stream** of 32- and 64-bit commands that set up feature maps, weights and
scales and launch convolution, depthwise, pooling, elementwise and DMA operations. Completion and errors are reported through one
interrupt.

The Ethos-U55, the smallest member, has no driver in either mainline tree; section 11.9 and
[EthosU.U55.md](EthosU.U55.md) describe it from Arm's sources, and the general sections note where it differs.

Companion files:

- [EthosU.Commands.md](EthosU.Commands.md): every command-stream opcode (CMD0 and CMD1) with its parameter bit fields, generated
  from the Mesa register database and the Linux opcode list, followed by Arm's complete per-device command definitions (every
  command and field of U65 and U85, including those Mesa does not use).
- [EthosU.Registers.md](EthosU.Registers.md): the complete U65 and U85 register maps with reset values and bit fields, every
  enumeration used by registers and commands, and the PMU event lists, generated from Arm's register definitions.
- [EthosU.Formats.md](EthosU.Formats.md): the data formats the NPU reads from memory: bias/scale records, the weight ordering, the
  compressed weight bitstream (MLW), the U85 fast-weight format, lookup tables, and the scale quantisation formulas.
- [EthosU.U55.md](EthosU.U55.md): the Ethos-U55: its four configurations, SHRAM layout rules, operation limits, performance
  figures and bus signals, and its complete register map, command set and enumeration differences (generated from Arm's U55
  register definitions).

There is no shared Arm NPU document; the Mali GPU documents ([MaliValhallCsf.md](MaliValhallCsf.md) and the others) cover an
unrelated device. The other NPUs in this collection, [../Vivante/VipNpu.md](../Vivante/VipNpu.md) and
[../Rockchip/RknnNpu.md](../Rockchip/RknnNpu.md), are driven through a similar accel-style interface and may be useful for
comparison.

## 1. Scope and identification

### 1.1 Devices covered

| Device | Architecture (ID.arch_major) | Configuration in the sources | Where it is found in the sources |
|--------|------------------------------|------------------------------|----------------------------------|
| Ethos-U65 | 1 (architecture 1.0.6) | 256 MACs/cycle, 48 KiB internal SHRAM (48 banks of 1 KiB), external SRAM on a separate AXI port | NXP i.MX93 (`fsl,imx93-npu`) |
| Ethos-U55 | 1 (architecture 1.1.0) | 32, 64, 128 or 256 MACs/cycle with 16, 16, 24 or 48 KiB SHRAM; two AXI masters, the second read-only; 32-bit addresses | no device tree in either mainline tree; Linux's Renesas RZ/G3E (R9A09G047) SoC driver reports an Ethos-U55 on some variants (`drivers/soc/renesas/r9a09g047-sys.c`, `SYS_LSI_PRR` bit 1 = NPU disabled), but no NPU node or driver exists |
| Ethos-U85 | 2 (architecture 2.0.0) | 256 MACs/cycle, 16 KiB IFM buffer, 16 KiB accumulator buffer, 1.5 KiB coefficient buffer, 2 KiB output buffer | Arm Corstone-1000 with Cortex-A320 (`arm,corstone1000-ethos-u85`) |

The architecture versions are the ones in Arm's register definitions (ethos-u-core-driver `ethosu_interface_u65.h` 1.0.6,
`ethosu_interface_u85.h` 2.0.0, `ethosu_interface_u55.h` 1.1.0). The drivers decide U65 versus U85 only from the ID register:
architecture major version 1 means U65, anything else is treated as U85. The Ethos-U55 is also architecture 1, so Linux would
take it for a U65 (section 16); only `CONFIG.product` (0 = U55) tells them apart, and that is what Arm's core driver checks. Other MAC configurations (U65-512, U85-128/512/1024/2048) are reported by the
CONFIG register; their internal sizes are in section 11.8, but both Mesa schedulers hard-code the 256-MAC buffer sizes (Mesa only
accepts "256" in its offline device string); see section 16.

### 1.2 Device-tree compatibles

| Compatible list | Device |
|-----------------|--------|
| `"fsl,imx93-npu", "arm,ethos-u65"` | Ethos-U65 in i.MX93 |
| `"arm,corstone1000-ethos-u85", "arm,ethos-u85"` | Ethos-U85 in Corstone-1000/A320 |

The driver binds the generic `arm,ethos-u65` and `arm,ethos-u85`; the SoC compatible carries no extra behaviour. The binding has
no Ethos-U55 compatible. Binding:
`Documentation/devicetree/bindings/npu/arm,ethos.yaml`. Properties: `reg` (one MMIO region), `interrupts` (one), `clocks` (two:
`core`, `apb`), optional `power-domains` (one), optional `sram` (phandle to an `mmio-sram` node that the NPU uses as its fast
scratch memory).

### 1.3 Identification registers

`ID` (offset 0x000, read-only):

| Bits | Field | Meaning |
|------|-------|---------|
| 31:28 | arch_major | architecture major version; 1 = U65 (and U55), 2 = U85 |
| 27:20 | arch_minor | architecture minor version |
| 19:16 | arch_patch | architecture patch level |
| 15:12 | product_major | the X of the product number "ML00X": 4 on U55, 6 on U65, 7 on U85 |
| 11:8 | version_major | hardware revision "rN" |
| 7:4 | version_minor | hardware revision "pN" |
| 3:0 | version_status | a further product version number, implementation defined; 1 in Arm's reset values |

Reset (and so read) values in Arm's register definitions: U55 0x10104201 (architecture 1.1.0, ML004, r2p0, status 1), U65
0x10066001 (architecture 1.0.6, ML006, r0p0, status 1), U85 0x20007001 (2.0.0, ML007, r0p0, status 1). The U55 TRM (102420 issue
02, table 4-2) gives the same U55 value; its field descriptions name other numbers (minor 0, patch 6, r1p0), which contradict its own table
and look copied from the U65 manual. It defines `version_status` 0 = beta, 1 = early access, 2 = released. The field meanings are from the Ethos-U65 TRM (102023 issue 06, section 4.2.1 `ID`)
and the core-driver headers; neither gives a meaning for `version_status` beyond "product version". Arm's core driver
(`ethosu_backend_u65.c`, `ethosu_backend_u85.c`) checks only the architecture fields against the network it runs: the major
version must be equal and the hardware's minor version at least the network's.

The Linux uAPI decode macro for the minor version takes bits 11:4 (`(x >> 4) & 0xff`), which overlaps `version_major`; the kernel's
own mask is bits 7:4. Use bits 7:4.

`CONFIG` (offset 0x028, read-only). Fields from Arm's register definitions (core-driver headers) and the U65 TRM section 4.2.11:

| Bits | Field | Device | Meaning |
|------|-------|--------|---------|
| 3:0 | macs_per_cc | all | log2 of the number of MACs per clock: MACs = 1 << value (8 = 256, 9 = 512, ...; 5-8 on U55) |
| 7:4 | cmd_stream_version | all | command stream version the NPU accepts (0 in every documented reset value) |
| 15:8 | shram_size | U55, U65 | total SHRAM size in KiB: U65 0x30 (48 KiB) in the 256 configuration, 0x60 (96 KiB) in the 512 configuration; U55 0x10, 0x10, 0x18, 0x30 for 32, 64, 128, 256 MACs |
| 9:8 | num_axi_sram | U85 | log2 of the number of AXI_SRAM ports |
| 10 | num_axi_ext | U85 | log2 of the number of AXI_EXT ports |
| 13:12 | num_wd | U85 | log2 of the number of standard weight decoders (= weight streams `WEIGHT`..`WEIGHT3` in use) |
| 26 | functional_safety | U55, U65 | 1 = the functional-safety configuration (core-driver headers only; the U55 TRM marks bits 26:16 reserved) |
| 27 | custom_dma | all | 1 = a custom DMA is implemented; Arm's core driver refuses a network compiled for a custom DMA on hardware without one |
| 31:28 | product | all | 0 = Ethos-U55, 1 = Ethos-U65, 2 = Ethos-U85 |

The U65 TRM issue 06 (table 4-17) marks bits 27:16 reserved; `functional_safety` and `custom_dma` on U65 come only from the
core-driver header, and every U65 reset value has them 0. Reset values: the U65 TRM register summary (section 4.2) gives
0x10003008 for the 256 configuration and 0x10006009 for the 512 configuration. The U55 TRM (4.2.11) documents `custom_dma` in
bit 27 (an r2p0 option) and gives the reset value as implementation defined; a U55-256 without custom DMA reads 0x00003008
([EthosU.U55.md](EthosU.U55.md) section 1). The U85 header's default 0x20000010 is only a template; the real value depends on the configuration (section 11.8).

Linux prints `arch vA.B.C, rev rNpM, cmd stream verV, N MACs, S KB SRAM, P PMU cntrs` at probe.

## 2. Sources

Linux (commit 21eda3ea):

- `drivers/accel/ethosu/ethosu_device.h`: MMIO register offsets, bit masks, PMU registers, the command opcode list.
- `drivers/accel/ethosu/ethosu_drv.c`: probe, reset/initialisation sequence, AXI and region configuration values, SRAM pool,
  runtime PM, ioctl table.
- `drivers/accel/ethosu/ethosu_job.c`, `ethosu_job.h`: job submission to the hardware, interrupt handling, timeout and recovery,
  region-to-BO binding rules.
- `drivers/accel/ethosu/ethosu_gem.c`, `ethosu_gem.h`: buffer objects, the command-stream validator (state tracking, region size
  computation).
- `drivers/accel/ethosu/ethosu_perfmon.c`, `ethosu_drv.h`: PMU programming and the perfmon objects.
- `drivers/accel/ethosu/Kconfig`, `Makefile`.
- `include/uapi/drm/ethosu_accel.h`: the uAPI.
- `Documentation/devicetree/bindings/npu/arm,ethos.yaml`; `arch/arm64/boot/dts/freescale/imx93.dtsi`,
  `imx93-var-som-symphony.dts`, `imx93-var-dart-sonata.dts`; `arch/arm64/boot/dts/arm/corstone1000-a320.dtsi`.

Mesa (commit 3a97c266):

- `src/gallium/drivers/ethosu/registers.xml`: command-stream opcodes and parameter fields (source of
  [EthosU.Commands.md](EthosU.Commands.md)); `gen_header.py`, `gen_parser.py`, `decode.py` (tooling).
- `ethosu_cmd.c`: command-stream emission (the order and values of every command), wait and block-dependency computation, scale
  computation for pooling and elementwise operations.
- `ethosu_ml.h`, `ethosu_ml.c`: operation model, enumerations (elementwise and pooling modes, activation storage, transposes),
  SHRAM/LUT constants, region numbering, submission through the uAPI, scale quantisation.
- `ethosu_device.c`, `ethosu_device.h`: device query, per-architecture micro-block sizes, BO handling.
- `ethosu_coefs.c`, `ethosu_encode.cpp`, `ethosu_encode_support.h`, `mlw_codec/`: bias/scale records, weight ordering and the
  weight compression format.
- `ethosu_sched.c`, `ethosu_sched_u85.c`: block configuration search, SHRAM bank layout (U65), U85 buffer sizes and micro-blocks.
- `ethosu_alloc.c`, `ethosu_lower.c`: memory placement (coefficients in SRAM, feature map sizes and strides, LUT slots).
- `ethosu_weight_cache.c` (host-side cache only, no hardware content), `ci/` (test platforms: i.MX93 and Corstone-1000).
- `include/drm-uapi/ethosu_accel.h` (Mesa's copy of the uAPI; differs in one structure, section 17),
  `src/gallium/winsys/ethosu/drm/`, `src/gallium/targets/torx/torx_device.c`.

Arm sources (cloned from `gitlab.arm.com/artificial-intelligence/ethos-u/`). Facts taken from them are marked with the source name
in the text:

- **Core driver**: `ethos-u-core-driver` commit fe89c4ae. `src/ethosu_interface_u65.h`, `src/ethosu_interface_u85.h` (Arm's
  generated register and command definitions: every register with offset, fields and reset value, every command with its fields,
  every enumeration and PMU event; source of [EthosU.Registers.md](EthosU.Registers.md) and the Arm section of
  [EthosU.Commands.md](EthosU.Commands.md)); `src/ethosu_backend_u65.c`, `src/ethosu_backend_u85.c` (reset, AXI and region set-up,
  job start, interrupt handling, Q-channel control); `src/ethosu_config_u65.h`, `src/ethosu_config_u85.h` (default AXI, memory
  attribute and region settings); `src/ethosu_driver.c`, `src/ethosu_pmu_u65.c`, `src/ethosu_pmu_u85.c`.
- **Vela**: `ethos-u-vela` commit bf3f0ace, Arm's offline compiler, which produces the streams the hardware is validated with.
  `ethosu/vela/register_command_stream_generator.py`, `register_command_stream_util.py`, `architecture_features.py` (U65 and the
  U65-512 dual-core configuration); `ethosu/regor/architecture/ethosu65/ethos_u65_register_cs_generator.cpp`;
  `ethosu/regor/architecture/ethosu85/ethos_u85.cpp` (U85 configurations, buffer sizes, micro-blocks),
  `ethos_u85_register_cs_generator.cpp` (resize, branch, indexed DMA, waits, LUT modes), `ethos_u85_weight_encoder.cpp`;
  `ethosu/regor/compiler/graphir_optimiser.cpp` (16-bit table lowering), `constant_propagation.cpp` (rounding model).
- **Linux driver stack**: `ethos-u-linux-driver-stack` commit e8a376e1, Arm's own Linux kernel driver.
  `kernel/direct/ethosu_direct_npu_common.c` (soft reset into privileged non-secure mode), `ethosu_direct_npu_u65.c`,
  `ethosu_direct_npu_u85.c` (PMU set-up), `ethosu_direct_mem_config_driver.c`, `ethosu_direct_axi_config_driver.c` (device-tree
  memory and AXI configuration), `kernel/include/direct/interface/ethosu_direct_interface_u85.h` (field comments).
- **U65 TRM**: *Arm Ethos-U65 NPU Technical Reference Manual*, document 102023_0000_06_en, issue 06 (r0p0). Sections cited by
  number: 3.1.1 feature-map formats, 3.2 security and boot flow, 3.3.4 clock and power module, 4.2-4.4 registers, 4.5 PMU, 4.6
  command stream, 4.7.5.1 parallel mode, 4.9 block-based operation and shared buffer, appendix A signals, appendix C boot flow.
- **U55 sources** (used in section 11.9 and [EthosU.U55.md](EthosU.U55.md); the file names its sources beside each fact): the
  core driver's `src/ethosu_interface_u55.h` (architecture 1.1.0), `ethosu_backend_u55.c`, `ethosu_config_u55.h`,
  `ethosu_pmu_u55.c` and `README.md`; Vela's `ethosu/vela/architecture_features.py`, `driver_actions.py`, `lut.py`,
  `register_command_stream_util.py`, `register_command_stream_generator.py` and `ethosu/regor/architecture/ethosu55/`
  (`ethos_u55.cpp`, `ethos_u55_register_cs_generator.cpp`, `ethos_u55_weight_encoder.cpp`); and the **U55 TRM**, *Arm Ethos-U55 NPU
  Technical Reference Manual*, document 102420_0200_02_en, issue 02 (r2p0), cited by section and table. Arm's Linux driver stack
  has no U55 support.
- **U85 overview**: *Arm Ethos-U85 NPU Technical Overview*, document 102684_0000_02_en, issue 02 (r0p0). Sections 2.1.1
  feature-map formats, 2.2 security and boot flow, 2.3.1-2.3.5 interfaces, AXI striping, DMA channels and clock/power module, 2.4
  weight decoder, 2.5 MAC unit (2:4 sparsity), 2.6.2 lookup table. Issue 03 (102684_0000_03_en, 2025-01-31) was also read; it renumbers the
  sections' pages, changes none of these facts and adds a description of the two weight decoders (its 2.4, used in
  [EthosU.Formats.md](EthosU.Formats.md) section 4). Arm's full U85 TRM is not public;
  where only the U65 TRM describes a behaviour that the U85 register definitions share, the text says so.

Where Arm's sources and the mainline Linux/Mesa drivers disagree, both are given and the text says which one the mainline driver
follows.

## 3. Hardware overview

```
              APB (registers)                    AXI master(s)
  CPU ──────────────► control ─┐         ┌────────────────────────────► SRAM (region 2 by convention)
                    registers  │         │      AXI port "M0" / AXI_SRAM
                               ▼         │
                    command-stream ──► DMA / fetch ──► AXI port "M1" / AXI_EXT ─► DRAM (all other regions)
                     parser (QBASE)      │
                               │         ▼
                               ▼    internal buffers (U65: SHRAM 48 KiB; U85: IFM, accumulator, coefficient, output, LUT RAMs)
                    MAC array, weight decoder, output unit (scaling, activation, LUT), elementwise unit
                               │
                               └──► IRQ (one line), PMU counters
```

- **Command-stream parser.** Reads 32-bit words from `QBASE`, `QSIZE` bytes long. Every `NPU_SET_*` command writes an internal
  parameter register; every `NPU_OP_*` command launches or synchronises work using the current parameters. Parameters persist from
  one operation to the next, so a stream only needs to re-send what changed (Mesa does exactly this). `NPU_OP_STOP` ends the
  stream and raises the interrupt.
- **Regions.** All addresses in the command stream are 40-bit **offsets** into one of eight regions. The host programs each
  region's 40-bit physical base into `BASEP[n]`; there is no page table. Each region is also mapped (by `REGIONCFG`) to one of
  four AXI/memory-attribute configurations.
- **Two memory ports.** Linux routes region 2 to the SRAM port and every other region to the external-memory port. On U65 the
  ports are configured through `AXILIMIT0..3`; on U85 through `MEM_ATTR0..3`, `AXI_SRAM` and `AXI_EXT`.
- **Internal buffers.** On U65 one shared RAM ("SHRAM", 48 banks of 1 KiB in the 256-MAC configuration) holds the input-feature-map
  buffers, the accumulators and the LUT; the command stream partitions it per operation (`IFM_IB_END`, `AB_START`,
  `IFM2_IB_START`). On U85 the buffers are separate and not partitioned by the stream; the stream instead chooses a micro-block
  (`ACC_FORMAT.microblock`).
- **DMA engine.** One channel (DMA0) copies between regions or into internal memory (the LUT), in 1D, 2D or 3D patterns (1D only on U55). It runs
  concurrently with the compute pipeline; the stream orders the two with `NPU_OP_DMA_WAIT` and `NPU_OP_KERNEL_WAIT`.
- **Pipelining.** Successive compute operations overlap at block granularity; `NPU_SET_BLOCKDEP` says how many output blocks of the
  previous operation the next one may run ahead of (section 10.6).
- **U85 chaining.** A U85 can pass a feature map from one operation to the next through an internal chain buffer instead of memory
  (activation storage "chained"; the region field then carries a chain id).
- **PMU.** A cycle counter and up to 8 configurable event counters (count read from `PMCR`).
- **U55.** Built like the U65 (one SHRAM partitioned by the stream, the same command set less the dual-core and 2-D/3-D DMA
  commands) with 32 to 256 MACs and 32-bit addresses. Its second AXI master (M1) can only read, so everything the NPU writes must
  go through M0 (section 11.9).

## 4. Bus resources

| Resource | U65 (i.MX93) | U85 (Corstone-1000/A320) |
|----------|--------------|---------------------------|
| MMIO | 0x4a900000, size 0x1000 | 0x1a050000, size 0x1400 |
| PMU registers | in the main block (offset 0x180 onwards) | main block + 0x1000 (so `PMCR` at 0x1180) |
| Interrupt | GIC SPI 178, level high | GIC SPI 16, level high |
| Clocks | `core` = IMX93_CLK_ML at 800 MHz (parent SYS_PLL_PFD1), `apb` = IMX93_CLK_ML_APB at 133 MHz (parent SYS_PLL_PFD1_DIV2) | `core` and `apb` both the 100 MHz reference clock |
| Power domain | `mlmix` | none |
| SRAM (`sram` phandle) | `mmio-sram` at 0x20480000, 0x18000 bytes (96 KiB) | `mmio-sram` at 0x02400000, 0x200000 bytes (2 MiB) |
| Reserved memory | Variscite i.MX93 boards declare a reusable `shared-dma-pool` of 128 MiB at 0x88000000 labelled `ethosu_mem`; the NPU node does not reference it (the binding has no `memory-region` property), so the NPU driver does not use it | - |

- The NPU is a 40-bit DMA master: Linux sets a 40-bit DMA mask. All buffers must be physically contiguous (there is no MMU);
  Linux allocates them with the DMA (CMA) allocator.
- Linux takes the whole SRAM pool named by `sram` at probe (one allocation of the pool's full size) and owns it exclusively. Its
  size is reported to userspace as `sram_size`. Without an `sram` property the size is 0 and region 2 must be backed by a normal
  buffer.
- The binding does not list resets or regulators; reset is done through the `RESET` register.
- U55: no mainline device tree describes one, so there are no addresses, interrupts or clocks to record. The U55 is a 32-bit
  AXI master (32-bit `ARADDR`/`AWADDR`; U55 TRM appendix A) with a 4 KiB APB register block, one level-high interrupt and one
  clock; its buffers and its command stream must lie below 4 GiB.

## 5. Register reference

All registers are 32 bits wide and accessed with 32-bit loads and stores. Offsets are from the MMIO base. "Linux" in the Access
column records what the Linux driver does. The complete register maps of both devices, with every field and the reset value of
every register, are in [EthosU.Registers.md](EthosU.Registers.md) (generated from Arm's core-driver register definitions); this
section explains the registers a driver uses. At any reset (hard or soft) every register and every internal memory is cleared
(U65 TRM 3.3.4.1, U85 overview 2.3.5), so the reset values in that file are what a driver reads after its reset sequence.

### 5.1 Control registers (both devices)

| Offset | Name | Access | Description |
|--------|------|--------|-------------|
| 0x000 | `ID` | RO | identification, section 1.3 |
| 0x004 | `STATUS` | RO | state and error bits, below |
| 0x008 | `CMD` | WO (Linux) | command bits, below |
| 0x00c | `RESET` | WO (Linux) | soft reset request with the security/privilege level to reset into |
| 0x010 | `QBASE` | RW | command stream base, physical address bits 31:0 |
| 0x014 | `QBASE_HI` | RW | command stream base, bits 63:32 (40-bit device: bits 39:32 used). Reserved on U55 (32-bit addresses) |
| 0x018 | `QREAD` | RO | byte offset of the command currently being read, relative to `QBASE` |
| 0x01c | `QCONFIG` | RW | command stream fetch configuration: bits 1:0 = memory configuration used to fetch the stream, same encoding as one `REGIONCFG` field; never written by Linux, so it stays 0 (section 16) |
| 0x020 | `QSIZE` | RW | command stream length in bytes |
| 0x024 | `PROT` | RO | current protection levels, below |
| 0x028 | `CONFIG` | RO | hardware configuration, section 1.3 |
| 0x02c | `LOCK` | RW | U55 and U65: a software semaphore for drivers sharing the NPU; a write takes effect only if the current value or the written value is 0 (U65 TRM 4.2.12). Not used by Linux or the Arm core driver |
| 0x030 | `COND_STATUS` | RO | U85 only: bit 0 `result_flag`, the condition `NPU_OP_BRANCH` tests (section 10.3) |
| 0x038 | `POWER_CTRL` | RW | U85 only: bits 5:0 `mac_step_cycles`, the MAC power ramp-up/ramp-down control (Arm's header gives no unit). The Arm core driver writes its build-time setting (default 0) after every reset; Linux never writes it |
| 0x03c | `REGIONCFG` | RW | per-region memory configuration select, below |
| 0x080 + 8n | `BASEP[n]` (n = 0..7) | RW | region n base, physical address bits 31:0 |
| 0x084 + 8n | `BASEP_HI[n]` | RW | region n base, bits 63:32. Reserved on U55 |

`STATUS` (0x004):

Bits 0-5 are what Linux decodes; the rest are from Arm's register definitions and the U65 TRM section 4.2.2. Reset value 0x8
(`reset_status` set while the reset runs).

| Bit | Name | Meaning |
|-----|------|---------|
| 0 | state | 1 = running (executing a command stream), 0 = stopped |
| 1 | irq_raised | interrupt pending; cleared by `CMD.clear_irq` |
| 2 | bus_status | an AXI bus error occurred; cleared only by a reset |
| 3 | reset_status | 1 while a reset is in progress; during that time other registers read 0 and writes to them are ignored |
| 4 | cmd_parse_error | the parser hit an invalid command; cleared only by a reset |
| 5 | cmd_end_reached | the parser reached the end of the command stream. Cleared by writing `QBASE` or `QSIZE` while the NPU is stopped. Arm's drivers treat a stop interrupt with this bit clear as a failed job; Linux does not check it |
| 6 | pmu_irq_raised | a PMU counter overflow interrupt is pending (enabled through `PMINTSET`); cleared through `CMD.clear_irq` |
| 7 | wd_fault (U55, U65) | weight decoder fault; the U55 and U65 TRMs both note that the product never sets it. Reserved on U85 |
| 8 | ecc_fault | an ECC fault was signalled by an internal RAM; cleared only by a reset |
| 9 | branch_fault (U85) | a branch fault was detected (`NPU_OP_BRANCH`, section 10.3; Arm's header gives no further detail). Reserved on U65 |
| 10 | - | reserved |
| 11 | faulting_interface | the port of the bus error: U65 0 = AXI M0, 1 = AXI M1; U85 0 = AXI_SRAM, 1 = AXI_EXT |
| 15:12 | faulting_channel | the DMA channel of the bus error. Reads: 0 = command stream, 1 = IFM, 2 = weights, 3 = scale and bias, 4 = memory-to-memory DMA, U85 also 5 = IFM stream, 6 = memory-to-memory index. Writes: 8 = OFM, 9 = memory-to-memory DMA |
| 31:16 | irq_history_mask | the OR of the 16-bit masks of every `NPU_OP_STOP` and `NPU_OP_IRQ` executed since it was last cleared (`CMD.clear_irq_history`) |

`CMD` (0x008), from Arm's register definitions and the U65 TRM section 4.2.3; reset value 0xc:

| Bit | Name | Meaning |
|-----|------|---------|
| 0 | transition_to_running_state | start executing the stream at `QBASE` |
| 1 | clear_irq | acknowledge the interrupt (clears `irq_raised` and `pmu_irq_raised`) |
| 2 | clock_q_enable | 1 = the NPU may let its clock be stopped through the clock Q-channel and gates its main clock gate when stopped; 0 = it keeps requesting the clock |
| 3 | power_q_enable | 1 = the NPU may be powered down through the power Q-channel when stopped; 0 = it keeps requesting power |
| 4 | stop_request | request a stop after the commands already started have completed. Defined for U85; the U55 and U65 headers have it too, but the U55 TRM issue 02 and U65 TRM issue 06 mark bits 15:4 reserved |
| 31:16 | clear_irq_history | write 1s to clear the matching bits of `STATUS.irq_history_mask` |

Every `CMD` write also writes bits 2 and 3. Arm's core driver therefore re-writes the current Q-channel enables with every
command (keeping bits 3:2), clears both while a job runs and sets both when the NPU is idle. Linux writes only 1 and 2, so after its
first `CMD` write both Q-channel enables are 0: the NPU keeps its clock and power requested for as long as Linux has it powered
(Linux gates the clocks itself through runtime PM). The U65 TRM boot flow (appendix C) recommends `clock_q_enable` = 1.

`RESET` (0x00c):

| Bit | Name | Meaning |
|-----|------|---------|
| 0 | pending_CPL | privilege level after reset: 0 = user, 1 = privileged (Linux writes 0) |
| 1 | pending_CSL | security level after reset: 0 = secure, 1 = non-secure (Linux writes 1) |

Writing `RESET` starts a soft reset; `STATUS.reset_status` is set until it completes. Access rules (U65 TRM 3.3.4.1 and 4.2.4,
U85 overview 2.3.5): a write to `RESET` is accepted only if the APB access's privilege (`PPROT[0]`) is at least the NPU's current
level and its security (`PPROT[1]`, 0 = secure) is at most as non-secure as the current level; other register accesses that are not
permitted read 0 and ignore writes. A host cannot reset the NPU into a level above its own: the new levels are taken from
`pending_CSL` only if the write was secure (`PPROT[1]` = 0, otherwise the NPU becomes non-secure) and from `pending_CPL` only if the
write was privileged (`PPROT[0]` = 1, otherwise user). A soft reset waits for outstanding AXI transactions to finish, then resets
and clears all registers and internal RAMs (the soft-reset steps are in U65 TRM 3.3.4.1).

`PROT` (0x024): bit 0 `active_CPL` (0 = user, 1 = privileged), bit 1 `active_CSL` (0 = secure, 1 = non-secure); Arm's register
definitions. After a hard reset they come from the `PORPL` and `PORSL` input pins; after a soft reset from `RESET` as described
above. They drive the protection bits of every AXI transaction the NPU issues (`ARPROT`/`AWPROT`: privileged and non-secure), so
system memory protection sees the NPU at these levels (U65 TRM 3.2, U85 overview 2.2). Linux resets into user level (CPL 0) and
checks only bit 1; Arm's core driver and Arm's own Linux driver reset into the level they are configured for (Arm's Linux driver:
privileged and non-secure, `RESET` = 3) and verify both bits of `PROT` afterwards.

`REGIONCFG` (0x03c): two bits per region; bits [2n+1:2n] select which of the four memory configurations region n uses. U55 and U65: the
value names an AXI port and one of its two outstanding-transaction counters: 0 = port M0 with `AXI_LIMIT0`, 1 = port M0 with
`AXI_LIMIT1`, 2 = port M1 with `AXI_LIMIT2`, 3 = port M1 with `AXI_LIMIT3`. U85: the value indexes `MEM_ATTR[0..3]`, which also
name the port. Arm's core-driver defaults are region 0 = 3, region 1 = 0, regions 2-7 = 1 and `QCONFIG` = 2; Linux uses its own
layout (section 7.2). The U65 TRM (section 3.3.3) requires write DMA channels to use AXI port M0 (configurations 0 or 1); read channels use the port
of the region's configuration.

### 5.2 Memory port configuration

U65:

| Offset | Name | Linux value | Use |
|--------|------|-------------|-----|
| 0x040 | `AXILIMIT0` | 0x1f3f00b0 | configuration 0: SRAM accesses |
| 0x044 | `AXILIMIT1` | not written | |
| 0x048 | `AXILIMIT2` | 0x1f3f0002 | configuration 2: DRAM accesses |
| 0x04c | `AXILIMIT3` | not written | |

U85:

| Offset | Name | Linux value | Use |
|--------|------|-------------|-----|
| 0x040 | `MEM_ATTR0` | 0x00000000 | attribute set 0: SRAM |
| 0x044 | `MEM_ATTR1` | not written | |
| 0x048 | `MEM_ATTR2` | 0x000000b7 | attribute set 2: DRAM |
| 0x04c | `MEM_ATTR3` | not written | |
| 0x050 | `AXI_SRAM` | 0x00021f3f | SRAM AXI port limits |
| 0x054 | `AXI_EXT` | 0x00021f3f | external AXI port limits |

Bit fields (Arm's register definitions; U65 also TRM sections 4.2.14-4.2.17):

`AXI_LIMITn` (U65):

| Bits | Field | Meaning |
|------|-------|---------|
| 1:0 | max_beats | burst split boundary: 0 = 64 bytes, 1 = 128 bytes, 2 = 256 bytes |
| 7:4 | memtype | AXI memory type, table below |
| 21:16 | max_outstanding_read_m1 | outstanding read transactions minus 1 (0-63) |
| 28:24 | max_outstanding_write_m1 | outstanding write transactions minus 1 (0-31) |

The U65 TRM issue 06 draws the two counts as 8-bit fields (23:16 and 31:24) but gives the same ranges, 0-63 and 0-31; the
narrower widths are those of the core-driver header. Both agree on every value Linux writes.

`AXI_LIMITn` (U55): the same layout with narrower counts, `max_outstanding_read_m1` in bits 20:16 (0-31) and
`max_outstanding_write_m1` in bits 27:24 (0-15) (`ethosu_interface_u55.h`; the U55 TRM 4.2.14-4.2.17 again draws 8-bit fields
with those ranges). Arm's core driver writes 0x0f1f0000 to all four: 64-byte bursts, device non-bufferable, 32 reads, 16 writes.

`MEM_ATTR[n]` (U85):

| Bits | Field | Meaning |
|------|-------|---------|
| 1:0 | mem_domain | shareability: 0 = non-shareable, 1 = inner shareable, 2 = outer shareable, 3 = system |
| 2 | axi_port | 0 = an AXI_SRAM port, 1 = an AXI_EXT port |
| 7:4 | memtype | AXI memory type, table below |

`AXI_SRAM`, `AXI_EXT` (U85) and the read-only `CFG_SRAM_CAP`, `CFG_EXT_CAP` (U85, 0x060/0x064):

| Bits | Field | Meaning |
|------|-------|---------|
| 5:0 | max_outstanding_read_m1 | outstanding reads minus 1, per port |
| 12:8 | max_outstanding_write_m1 | outstanding writes minus 1, per port |
| 17:16 | max_beats | burst split boundary: 0 = 64, 1 = 128, 2 = 256 bytes |

The `CFG_*_CAP` registers show the integrator's tie-offs on the `CFGSRAMCAP`/`CFGEXTCAP` pins; the NPU uses the smaller of the
pin value and the programmed register for each field (U85 overview 2.3.3). `CFG_SRAM_HASH0/1` and `CFG_EXT_HASH0` (0x068-0x07c,
read-only, address bits 39:6) show the port striping hash: with several ports of one kind, the port is chosen by the parity of
the address bits selected by the hash mask (`HASH0` gives select bit 0, `HASH1` select bit 1; a mask of 0 leaves the port unused),
and the minimum striping boundary is 64 bytes (U85 overview 2.3.3, which also lists example masks).

Memory type encoding (`memtype`, both devices; U65 TRM 4.2.14 with the AXI cache signals it produces):

| Value | Memory type | ARCACHE | AWCACHE |
|-------|-------------|---------|---------|
| 0 | Device, non-bufferable | 0000 | 0000 |
| 1 | Device, bufferable | 0001 | 0001 |
| 2 | Normal non-cacheable, non-bufferable | 0010 | 0010 |
| 3 | Normal non-cacheable, bufferable | 0011 | 0011 |
| 4 | Write-through, no allocate | 1010 | 0110 |
| 5 | Write-through, read allocate | 1110 | 0110 |
| 6 | Write-through, write allocate | 1010 | 1110 |
| 7 | Write-through, read and write allocate | 1110 | 1110 |
| 8 | Write-back, no allocate | 1011 | 0111 |
| 9 | Write-back, read allocate | 1111 | 0111 |
| 10 | Write-back, write allocate | 1011 | 1111 |
| 11 | Write-back, read and write allocate | 1111 | 1111 |
| 12-15 | reserved | | |

Decoded Linux values:

- U65 `AXILIMIT0` = 0x1f3f00b0: 64-byte bursts, write-back read/write-allocate, 64 reads, 32 writes (SRAM, port M0).
- U65 `AXILIMIT2` = 0x1f3f0002: 256-byte bursts, device non-bufferable, 64 reads, 32 writes (DRAM, port M1).
- U85 `MEM_ATTR0` = 0: non-shareable, SRAM port, device non-bufferable. `MEM_ATTR2` = 0xb7: system shareable, EXT port,
  write-back read/write-allocate.
- U85 `AXI_SRAM` = `AXI_EXT` = 0x21f3f: 64 reads, 32 writes, 256-byte bursts.

Note that the U65 and U85 values put the cacheable type on opposite sides: write-back for the U65 SRAM configuration but device for
its DRAM configuration, and the reverse on U85. Arm's core-driver defaults are, for comparison: U65 all four `AXI_LIMIT` = 64-byte
bursts, device non-bufferable, 64 reads, 32 writes; U85 `MEM_ATTR` = 0, 0, 4, 4 (SRAM, SRAM, EXT, EXT; device non-bufferable,
non-shareable), `AXI_SRAM` 12 reads, 16 writes, 256-byte bursts, `AXI_EXT` 64 reads, 32 writes, 256-byte bursts.

### 5.3 PMU registers

`P` is the PMU block base: the MMIO base on U65, MMIO base + 0x1000 on U85.

| Offset from P | Name | Description |
|---------------|------|-------------|
| 0x180 | `PMCR` | control, below |
| 0x184 | `PMCNTENSET` | write 1s to enable counters: bit 31 = cycle counter, bit i = event counter i |
| 0x188 | `PMCNTENCLR` | write 1s to disable counters (same bit layout) |
| 0x18c | `PMOVSSET` | overflow flags (same bit layout); write 1s to set |
| 0x190 | `PMOVSCLR` | write 1s to clear overflow flags |
| 0x194 | `PMINTSET` | write 1s to enable the overflow interrupt of a counter (same bit layout); it raises the NPU interrupt with `STATUS.pmu_irq_raised` |
| 0x198 | `PMINTCLR` | write 1s to disable overflow interrupts |
| 0x1a0 | `PMCCNTR_LO` | cycle counter bits 31:0 |
| 0x1a4 | `PMCCNTR_HI` | cycle counter bits 47:32 in bits 15:0: the cycle counter is 48 bits wide (U65 TRM 4.5.10-4.5.11, Arm's U85 definitions) |
| 0x1a8 | `PMCCNTR_CFG` | cycle counter start and stop events, below; Linux writes 0x11 |
| 0x1ac | `PMCAXI_CHAN` | which AXI traffic the bandwidth and latency events measure, below |
| 0x1b0 | `PMCLUT` | U85 only: bit 0 `PCM_LUT_EN_0`, bits 31:16 `PMC_LUT_0`, a "PMU lookup table" for event counter 0 (field comments in Arm's Linux driver stack, `kernel/include/direct/interface/ethosu_direct_interface_u85.h`); what the table selects is not described anywhere and no Arm driver writes it, so leave it 0 |
| 0x300 + 4i | `PMU_EVCNTR[i]` | event counter i (32-bit) |
| 0x380 + 4i | `PMU_EVTYPER[i]` | bits 9:0 event number counted by counter i. U85 bits 12-15: disable the event for AXI port 0-3 of the event's kind |

All PMU fields are from Arm's register definitions ([EthosU.Registers.md](EthosU.Registers.md)) and, for U65, the TRM section 4.5.

`PMCR`:

| Bits | Name | Meaning |
|------|------|---------|
| 0 | CNT_EN | main switch: no counter counts while it is 0 |
| 1 | EVENT_CNT_RST | write 1 to reset all event counters; reads 0; running counters keep counting from 0 |
| 2 | CYCLE_CNT_RST | write 1 to reset the cycle counter; reads 0 |
| 3 | MASK_EN | 1 = the command stream can switch counting on and off with `NPU_OP_PMU_MASK` (`CNT_EN` must still be 1) |
| 15:11 | NUM_EVENT_CNT | number of event counters implemented (RO): 4 on U55 and U65 (reset value 0x2000), 8 on U85 (0x4000) |

`PMCCNTR_CFG`: bits 9:0 `CYCLE_CNT_CFG_START` and bits 25:16 `CYCLE_CNT_CFG_STOP` are event numbers: the cycle counter starts
counting at the start event and stops at the stop event. On U85 bits 12-15 (`S0`-`S3`) and 28-31 (`E0`-`E3`) disable the start and
stop event for AXI port 0-3. Linux writes 0x11, start = event 0x11 (CYCLE, so it counts from the first cycle) and stop = 0 (no
event). Arm's own Linux driver starts on `NPU_ACTIVE` (35) and stops on `NPU_IDLE` (32), so its count covers only the active part
of a job.

`PMCAXI_CHAN`: bits 3:0 `CH_SEL` select the traffic for bandwidth and latency events (reads: 0 command, 1 IFM, 2 weights, 3 scale
and bias, 4 memory-to-memory, U85 also 5 IFM stream, 6 memory-to-memory index; writes: 8 OFM, 9 memory-to-memory); bit 10
`BW_CH_SEL_EN`: 0 = bandwidth events count all channels, 1 = only `CH_SEL`. U65 bits 9:8 `AXI_CNT_SEL` choose which
outstanding-transaction counter (`AXI_LIMIT0..3`) the latency events watch; U85 bit 8 `AXI_SEL` chooses the SRAM (0) or EXT (1)
ports.

Event numbers: the complete lists for both devices (74 events on U65, 171 on U85) are in
[EthosU.Registers.md](EthosU.Registers.md) section 4. The U55 list is identical to the U65 list (`ethosu_interface_u55.h`). The ones the drivers use: 0 = none, 0x11 = CYCLE, 0x20 (32) = NPU_IDLE,
0x23 (35) = NPU_ACTIVE. The highest event number is 433 on U65 and 671 on U85 (Linux rejects larger numbers). On the U65-512 in
dual-core mode (`PARALLEL_MODE` = 1) the U65 TRM (4.5.5, table 4-79) gives a second-core number, the first-core number + 0x100,
for the MAC, AO, WD and ECC events 0x30-0x32, 0x40-0x42, 0x50 and 0xb1; the first-core number then counts only the first core.
The other numbers from 0x180 up are the events of AXI port M1, not of a second core.

### 5.4 Command-stream parameter registers

The command stream's `NPU_SET_*` commands write internal parameter registers. They are listed in
[EthosU.Commands.md](EthosU.Commands.md) and explained in section 10. They are programmed only through the command stream, but
both devices also show them as read-only debug registers (Arm's register definitions, [EthosU.Registers.md](EthosU.Registers.md)):
the "TSU" pages at 0x800-0xbff hold the current IFM, OFM, kernel, weight, scale, IFM2 and DMA parameters, and debug pages at
0x100-0x2ff (on U85 also 0x1100-0x1117) show the state of the units, the current command and operation and the DMA addresses.
Both map a 1 KiB window of internal memory at 0x400-0x7ff (U65 `SHARED_BUFFER`, U85 `INTERNAL_MEMORY`) whose position is chosen
by `DEBUG_ADDRESS` (0x144; on U85 bits 27:0 address and bits 31:28 the RAM: 0 LUT, 1 IFM buffer, 2 accumulator buffer, 3 chaining
buffer, 4 output buffer). A driver needs none of these; they help to decode a hang (section 15.2).

Further identification registers: `REVISION` (0xfc0) and the CoreSight-style `PID4-7`, `PID0-3`, `CID0-3` at 0xfd0-0xffc. Reset
values (Arm's definitions): PID4 = 0x04, PID0 = 0x81 (U65) / 0x82 (U85) / 0x80 (U55), PID1 = 0xb5, PID2 = 0x0b, PID3 and
PID5-7 = 0; CID0-3 = 0x0d, 0xf0, 0x05, 0xb1.

## 6. Access patterns

- Plain 32-bit MMIO; no indirect or banked access, no forcewake. The `apb` and `core` clocks (and the power domain where present)
  must be on before any access.
- 64-bit addresses are split into LO/HI pairs (`QBASE`/`QBASE_HI`, `BASEP[n]`/`BASEP_HI[n]`, `PMCCNTR_LO`/`_HI`). Linux writes
  LO then HI with relaxed (unordered) writes, then writes `CMD` with an ordered write, which guarantees that every configuration write
  has reached the device before the start bit. Keep that ordering: all `BASEP`, `QBASE`, `QSIZE` writes, then a barrier, then
  `CMD = 1`.
- The device runs one command stream at a time. `QBASE`, `QSIZE` and `BASEP` must not be changed while `STATUS.state` = 1.
- Linux serialises everything through a scheduler with a queue depth of one job; the interrupt handler is the only place that
  acknowledges `STATUS`.

## 7. Initialization

### 7.1 Probe

1. Map the register block; set the DMA mask to 40 bits.
2. Request the interrupt (Linux uses a hard handler plus a threaded handler, not shared).
3. Enable all clocks (`core`, `apb`) and power the domain.
4. Run the reset sequence (7.2).
5. Read `ID` and `CONFIG` and keep them (they are reported to userspace unchanged).
6. If an `sram` pool exists, allocate the whole pool; record its physical address and size. If that allocation fails Linux logs
   it, reports an SRAM size of 0 and continues without SRAM. The SRAM is zeroed by every later reset sequence (not by the first
   one, which ran before the pool was taken).
7. Set the PMU base: MMIO base on U65 (`ID.arch_major` = 1), MMIO base + 0x1000 otherwise. Read `PMCR.NUM_EVENT_CNT`.
8. Enable runtime power management with a 50 ms autosuspend delay.

Note: on the first pass the reset sequence (step 4) runs before `ID` is cached, so the U65/U85 branch inside it sees an ID of 0
(architecture major 0, treated as "not U65") and writes the U85 register values even on a U65. Every later reset (runtime resume,
recovery) uses the real ID. A new driver should read `ID` first and then reset (section 16).

### 7.2 Reset sequence (run at probe, on every runtime resume and after a timeout)

1. Write `RESET` = 0x00000002 (pending_CSL = 1: non-secure; pending_CPL = 0).
2. Poll `STATUS` every 1 ms until bit 3 (`reset_status`) reads 0; give up after 1 s and fail the operation (`-ETIMEDOUT`).
3. Read `PROT`. If bit 1 (`active_CSL`) is 0, the NPU did not come out of reset in non-secure mode; Linux only warns and continues.
4. Write `REGIONCFG` = 0x0000aa8a. Decoded: region 2 uses configuration 0; regions 0, 1, 3, 4, 5, 6, 7 use configuration 2.
5. U65 (`ID.arch_major` = 1): write `AXILIMIT0` = 0x1f3f00b0 (SRAM) and `AXILIMIT2` = 0x1f3f0002 (DRAM).
   U85: write `AXI_SRAM` = 0x00021f3f, `AXI_EXT` = 0x00021f3f, `MEM_ATTR0` = 0x00000000 (SRAM), `MEM_ATTR2` = 0x000000b7 (DRAM).
6. If the device has SRAM, fill all of it with zeros.

The reset leaves `STATUS.state` = 0 (stopped) and every other register at its reset value (all zero except `ID`, `CONFIG`,
`CMD` = 0xc and `PMCR.NUM_EVENT_CNT`). No interrupt mask register is programmed; the interrupt is raised at the end of a stream
(or on error). `QCONFIG` is left at 0, so Linux fetches the command stream with memory configuration 0 (the SRAM configuration);
see section 16.

### 7.3 Arm's boot, soft-reset and power-down flows

The U65 TRM (appendix C) and the U85 overview (2.2) describe the flows Arm expects; Arm's core driver follows them:

1. Without a power Q-channel, the platform asserts the NPU's `nRESET`, powers the NPU and releases `nRESET`. With a power
   Q-channel (U85 overview 2.2): the power controller powers the domain, removes isolation, releases `nRESET` and moves the power
   Q-channel to run; the NPU asks for its clock and starts clearing its internal RAMs when the clock Q-channel reaches run.
2. Write `CMD` with `power_q_enable` = 0 (keep power) and `clock_q_enable` = 1 (Arm's recommendation: allow automatic clock gating
   while stopped) or 0 (keep the clock running); all other bits 0.
3. Soft-reset (recommended, because power may have been on before step 1 without a reset): write `RESET` with the wanted levels,
   poll `STATUS.reset_status` until 0 (only `STATUS` may be accessed meanwhile), then write `CMD` again as in step 2.
4. Configure `QCONFIG`, `REGIONCFG`, the AXI and memory attribute registers (and U85 `POWER_CTRL`) after every soft reset, because
   the reset clears them. Arm's core driver also checks `PROT` against the levels it asked for.

Power down: acknowledge every pending interrupt through `CMD` (the NPU does not power down with an interrupt pending), then write
`CMD` with `power_q_enable` = 1; the NPU then hands over to the power controller through the Q-channel. Linux uses neither
Q-channel (it writes 0 to both enables) and gates the clocks and power domain itself through runtime PM.

### 7.4 Ethos-U55 initialisation and job start (Arm's core driver)

No Linux driver exists. Arm's core driver (`ethosu_backend_u55.c`, `ethosu_config_u55.h`) does the following, which matches the
U55 TRM boot flow (appendix C, the same steps as 7.3):

1. Read `CONFIG` and refuse the device unless `product` = 0.
2. Soft reset: write `RESET` with the configured privilege and security levels, poll `STATUS.reset_status` until 0, and check
   `PROT` against the levels asked for. The access rules of section 5.1 apply unchanged (U55 TRM 3.3.4.1, 4.2.4).
3. Write `AXI_LIMIT0..3` = 0x0f1f0000 each (section 5.2), and rewrite `CMD` keeping the Q-channel enables.
4. Per job: write `QBASE` (lower word only), `QSIZE`, `QCONFIG` (default 2), `BASEP[n]` (lower words only) and `REGIONCFG`
   (default: region 0 = 3, region 1 = 0, regions 2-7 = 1, i.e. 0x5553), then `CMD` = (current bits 3:2) | 1.
5. On the interrupt: write `CMD` = (bits 3:2) | 2, then judge the job as in section 14: failed if `bus_status`,
   `cmd_parse_error`, `wd_fault` or `ecc_fault` is set or `cmd_end_reached` is clear; a failed job is followed by a soft reset.

All addresses must lie below 4 GiB. Every region that the stream writes (OFM, DMA destinations, scratch) must use memory
configuration 0 or 1 (port M0), because port M1 cannot write (section 11.9).

## 8. Firmware

None. The Ethos-U65/U85 under Linux run no firmware; the host builds the command stream itself (the "Vela" format, which Mesa
reproduces). Nothing is loaded at initialisation.

## 9. Memory management

### 9.1 Regions

There is no MMU and no address translation. Every address in the command stream is a byte offset (up to 40 bits) within a region;
the NPU adds `BASEP[region]`. A region is just a physically contiguous buffer.

Region assignment is a software convention shared by Linux and Mesa (and Arm's Vela compiler):

| Region | Contents | Backing |
|--------|----------|---------|
| 0 | coefficients: encoded weights, bias/scale records, LUT tables, constant tensors | a DMA buffer |
| 1 | IO: network inputs, outputs and intermediate feature maps | a DMA buffer |
| 2 | scratch: fast SRAM (weights prefetched by DMA, intermediate feature maps) | the SoC SRAM when the job requests `sram_size` > 0; otherwise an optional buffer |
| 3..7 | unused by Mesa | buffers if a stream references them |

The internal destination used for LUT uploads is written as region 0x103 in DMA commands: `internal` bit 8 set, region field 3
(section 10.5).

Because region 2 is mapped to the SRAM memory configuration by `REGIONCFG`, a buffer bound to region 2 that lives in DRAM is
accessed with the SRAM AXI settings; Linux forbids binding a buffer to region 2 when the job uses SRAM.

### 9.2 Buffer requirements

- Physically contiguous, 40-bit addressable. Linux allocates them page aligned and page rounded.
- Mesa aligns every allocation inside the coefficient buffer to 16 bytes, pads bias/scale tables and weight streams to 16 bytes
  and places intermediate feature maps at 16-byte aligned offsets.
- Alignment rules from Arm's documents and from the checks in Arm's compiler (Vela), which produces the streams Arm validates the
  hardware with:

| What | Rule | Source |
|------|------|--------|
| NHWC feature map | base, `STRIDE_Y` and `STRIDE_X` multiples of the element size | U65 TRM 3.1.1, U85 overview 2.1.1 |
| NHCWB16 feature map | base, `STRIDE_Y` and `STRIDE_C` multiples of 16 bytes (U65) or of 16 x element size (U85); Vela checks every tile base for 16 bytes | U65 TRM 3.1.1, U85 overview 2.1.1; Vela `ethos_u85_register_cs_generator.cpp` |
| Weight stream | base 16-byte aligned, length a multiple of 16 | Vela `register_command_stream_generator.py` (U65), `ethos_u85_register_cs_generator.cpp` (U85) |
| Scale stream | length a multiple of 16 | Vela `register_command_stream_generator.py` |
| DMA, U65 | only an internal (SHRAM) address must be 16-byte aligned, and the length must be a multiple of 16 when the destination is internal | Vela `register_command_stream_util.py` |
| DMA, other devices | source, destination and length 16-byte aligned (Vela's rule for every non-U65 device; the U85 generator does not repeat the check) | Vela `register_command_stream_util.py` |
| Command stream | `QBASE` 4-byte aligned; `QSIZE` a multiple of 4, at most 16 MiB | U65 TRM 4.2.5, 4.2.9 |
| Region bases (`BASEP`) | no rule stated beyond the alignment of the data placed in them | - |

  16-byte alignment of every base address, stride and length satisfies all of these on both devices. The NHWC rule of the U65 TRM
  also says that only tile 0 may be used with NHWC on U65 (section 9.3).
- The CPU maps buffers write-combined or cached as the DMA allocator decides; there is no cache-maintenance step in the driver other
  than what the DMA API does. The command stream buffer is never mapped to userspace by Linux (it is copied in by the kernel).

### 9.3 Feature-map layout

A feature map (IFM, IFM2 or OFM) is described by a region, up to four tile base addresses, three strides, its shape (minus one) and
its precision/format. Two memory formats exist (`PRECISION.format`):

- **NHWC** (format 0): element (y, x, c) at `base + y*stride_y + x*stride_x + c*elem_size`. Mesa sets
  `stride_c = elem_size`, `stride_x = depth*elem_size`, `stride_y = width*stride_x`.
- **NHCWB16** (format 1, "brick" format): channels are stored in bricks of 16. Element (y, x, c) at
  `base + y*stride_y + (c / 16)*stride_c + (16*x + c % 16)*elem_size`. Mesa sets `stride_x = 16*elem_size`,
  `stride_c = width*16*elem_size`, `stride_y = width*align(depth, 16)*elem_size`. The buffer size is
  `height*width*align(depth,16)*elem_size`.

A stride of 0 makes the NPU re-read the same data along that axis (Mesa uses it to broadcast a dimension of size 1).

`elem_size` = 1 << precision, where precision is the `PRECISION.precision` field: 0 = 8-bit, 1 = 16-bit, 2 = 32-bit.

**Tiles.** A feature map may be split into tiles with separate base addresses (`*_BASE0..3`), so that a map can wrap around in a
circular buffer or be assembled from pieces:

- Storage TILE2X2 (U65 always; U85 storage 0): tile 0 is top left, tile 1 top right, tile 2 bottom left, tile 3 bottom right;
  `WIDTH0_M1` is the width of tiles 0 and 2, `HEIGHT0_M1` the height of tile 0 and `HEIGHT1_M1` the height of tile 1 (U65 TRM
  4.6.4-4.6.5, the command tables). The map is cut into two columns at `x = WIDTH0_M1+1`. The left column is split at
  `y = HEIGHT0_M1+1` into tile 0 (top) and tile 2 (bottom); the right column is split at `y = HEIGHT1_M1+1` into tile 1 (top) and
  tile 3 (bottom). For a point (x, y): if `x > WIDTH0_M1`, subtract `WIDTH0_M1+1` from x and select tile 1, else tile 0; then if y
  is greater than the selected top tile's `HEIGHTn_M1` (`HEIGHT0_M1` for tile 0, `HEIGHT1_M1` for tile 1), subtract that height + 1
  from y and add 2 to the tile number. The address is computed from that tile's base with the same strides. On U65 tiles may be
  used only with NHCWB16; an NHWC map must use tile 0 alone (U65 TRM 3.1.1). The U85 overview (2.1.1) allows tiles with both
  formats.
- Storage TILE3X1 (U85 storage 1): three tiles stacked vertically. The only source is the Linux validator's bound computation,
  which reads it as: a row y with `y > HEIGHT1_M1` lies in tile 2 at row `y - (HEIGHT1_M1+1)`; otherwise a row with
  `y > HEIGHT0_M1` lies in tile 1 at row `y - (HEIGHT0_M1+1)`; otherwise in tile 0. That treats `HEIGHT1_M1` as a row index
  counted from the top of the whole map, not as the height of tile 1. No Arm source defines TILE3X1 beyond its enumeration value
  (Arm's register definitions name it; Vela, the core driver and the U85 overview never use or describe it), and Mesa never uses
  it, so the reading above is the Linux validator's alone (section 19).
- Storage CHAINED (U85 storage 2): no memory; the map comes from or goes to the chain buffer named by the region field.
- Storage 3 (U85): "none", used for a scalar operand.

Mesa always uses a single tile: `BASE0` = the map's address, `BASE1..3` = 0, `HEIGHT0_M1` = `HEIGHT1_M1` = height-1,
`WIDTH0_M1` = width-1. The tile rule above is the one the Linux validator uses to bound accesses (`ethosu_gem.c`).

## 10. Command submission

### 10.1 Starting a stream (one job)

1. Ensure the device is powered, clocked and reset (section 7.2) and idle.
2. For every region n the stream uses, write `BASEP[n]` = low 32 bits and `BASEP_HI[n]` = high bits of the backing buffer's physical
   address.
3. If the job uses SRAM, write `BASEP[2]`/`BASEP_HI[2]` = the SRAM's physical address.
4. Write `QBASE`/`QBASE_HI` = physical address of the command stream and `QSIZE` = its length in bytes. Linux places the stream
   in a page-aligned buffer and writes the byte count the caller supplied (which may include trailing bytes after the last whole
   word). `QBASE` must be 4-byte aligned and `QSIZE` a multiple of 4 of at most 16 MiB (U65 TRM 4.2.5 and 4.2.9); a page-aligned
   buffer satisfies the first, but Linux passes an unrounded byte count through (section 17). Writing `QBASE` or `QSIZE` also
   clears `STATUS.cmd_end_reached`. Arm's core driver on U85 writes `QSIZE` = 0 before writing the length.
5. Barrier, then write `CMD` = 0x00000001 (`transition_to_running_state`).
6. Wait for the interrupt (section 14). Linux allows 500 ms per job before its timeout handler runs (section 15).

Linux does not touch the PMU between jobs except when a perfmon is attached (section 15.3), and does not re-reset between jobs.

### 10.2 Command encoding

The stream is a sequence of little-endian 32-bit words. Each command starts with a header word:

| Bits | Field |
|------|-------|
| 9:0 | opcode (operations 0x000-0x013, parameters 0x100-0x1ff; CMD1 operation 0x100 is U85 `NPU_OP_BRANCH`) |
| 13:10 | reserved, 0 |
| 15:14 | control: 0 = CMD0 (no payload), 1 = CMD1 (one 32-bit payload word follows) |
| 31:16 | 16-bit parameter |

The layout is from the U65 TRM (4.6, table 4-107: only control values 0 and 1 are defined, every other combination of bits 15:10
is reserved) and Arm's command definitions (field `control`, enumeration `cmd_ctrl`: 0 = CMD0, 1 = CMD1). Both mainline drivers
treat the low half-word as a 16-bit command code and test bit 14 (0x4000) to decide whether a payload word follows: CMD0 codes are
0x0000-0x01ff, CMD1 codes are 0x4000-0x41ff. Mesa's register database calls bits 15:14 `payload_size`. Arm's generated validity
check accepts control 1 or 2 for a CMD1, but neither the TRM nor any Arm tool defines or writes 2; never emit it. The U65 TRM
example streams (4.6) show complete convolution and max-pooling streams in this encoding.

- **CMD0**: `word = code | (param << 16)`.
- **CMD1**: `word0 = code | (param << 16)`, `word1 = payload`. For address, stride and length commands the payload is bits 31:0
  of a 40-bit value and `param` bits 7:0 hold bits 39:32 (the full value is `((word0 >> 16) & 0xff) << 32 | word1`); the upper 8
  bits of `param` are 0. (The 40-bit reading is the Linux validator's; Mesa always writes `param` = 0 for these commands, so it
  only ever uses 32-bit offsets.) For the scale commands (`OFM_SCALE`, `OPA_SCALE`, `OPB_SCALE`) `param` holds shift/rounding fields and the
  payload holds the 32-bit multiplier. For `NPU_SET_OP_SCALAR` the payload is a 32-bit scalar. Length commands
  (`WEIGHT_LENGTH`, `SCALE_LENGTH`, `DMA0_LEN`) carry a byte count.
- The stream must end with `NPU_OP_STOP` (Mesa and Vela use parameter 0xffff). Linux rejects a stream whose last command is not
  `NPU_OP_STOP`, a stream with `NPU_OP_STOP` anywhere else, a stream that ends inside a CMD1, and any `NPU_OP_RESIZE`
  (a U85-only operation that the Linux validator does not handle yet, so it is rejected on both devices).
- Parameters are sticky: the values set by earlier commands stay in force for later operations. A command that rewrites a parameter
  with its current value is legal and simply redundant. A new value never affects an operation that has already started (U65 TRM
  4.6.2).
- Blocking and non-blocking commands (U65 TRM 4.6.1-4.6.2): `NPU_SET_*`, `NPU_OP_STOP`, `NPU_OP_DMA_START` (complete once the
  DMA is queued, not when it has finished) and the waits block later commands until they complete. `NPU_OP_IRQ` and the four
  compute operations (`CONV`, `DEPTHWISE`, `POOL`, `ELEMENTWISE`) do not: later commands may start before they finish, which is
  why the stream needs `BLOCKDEP` and the waits (section 10.6). Starting an operation whose inputs are not yet valid gives
  unpredictable results (4.6.3).

### 10.3 Operation commands

| Code | Command | Parameter | Effect |
|------|---------|-----------|--------|
| 0x000 | `NPU_OP_STOP` | 16-bit mask | end of stream: ORs the mask into `STATUS.irq_history_mask`, stops, and raises the interrupt whatever the mask. When the interrupt is raised every operation up to the stop has completed; commands after it may have been fetched but are not started (no data is read) |
| 0x001 | `NPU_OP_IRQ` | 16-bit mask | ORs the mask into `STATUS.irq_history_mask` and raises the interrupt, but keeps running. When the interrupt is raised every operation up to this command has completed; later ones may already have started or finished. Not used by Mesa |
| 0x002 | `NPU_OP_CONV` | bit 0 `weights_ifm2`: 1 = take the weights from IFM2 (matrix multiply, U85) | convolution / fully connected |
| 0x003 | `NPU_OP_DEPTHWISE` | 0 | depthwise convolution |
| 0x005 | `NPU_OP_POOL` | pooling mode (table below) | pooling, also used for copies, resampling and reductions |
| 0x006 | `NPU_OP_ELEMENTWISE` | elementwise mode (table below) | elementwise operation of IFM and IFM2 (or a scalar) |
| 0x007 | `NPU_OP_RESIZE` | bits 1:0 mode: 0 = bilinear, 1 = replicate, 2 = nearest | U85 resize (below); not used by Mesa and rejected by Linux |
| 0x010 | `NPU_OP_DMA_START` | 0 (U65 TRM: 16 x channel, and there is one channel) | queue a DMA0 transfer with the current DMA0 parameters; blocks until the DMA queue accepts it |
| 0x011 | `NPU_OP_DMA_WAIT` | k (U65 bits 3:0, U85 bits 1:0) | wait until at most k DMA transfers are outstanding; a transfer is no longer outstanding when its data is in memory and readable by the next command. While waiting, no later command is queued |
| 0x012 | `NPU_OP_KERNEL_WAIT` | n (U65 bits 1:0: 0-3; U85 bit 0: 0-1) | wait until at most n compute operations (conv, depthwise, pool, elementwise) are unfinished before the next command starts; typically placed before a DMA that overwrites memory an earlier operation still reads |
| 0x013 | `NPU_OP_PMU_MASK` | bit 0 enable | switch the PMU counters on (1) or off (0) from the stream; effective only while `PMCR.MASK_EN` and `PMCR.CNT_EN` are 1 |
| CMD1 0x100 (code 0x4100) | `NPU_OP_BRANCH` | bit 0 condition: 0 = always, 1 = if `COND_STATUS.result_flag` is 1; payload = target | U85 only: continue the stream at the target (below) |

The STOP, IRQ, DMA_WAIT and KERNEL_WAIT semantics are those of the U65 TRM (4.6.4, table 4-110); the field widths and
`NPU_OP_RESIZE`, `NPU_OP_PMU_MASK` and `NPU_OP_BRANCH` are from Arm's command definitions and Vela, and the `PMU_MASK` condition from
the U65 TRM (4.5.1, `PMCR.mask_en`). Mesa's register database marks the `DMA_WAIT` parameter as reserved, but Mesa writes the count
there, which matches the Arm definition. The U65 TRM describes the DMA_WAIT parameter as 16 x channel + k with one channel (0) and
two descriptors per channel, so on U65 only k = 0 and 1 are meaningful. Vela's limits on outstanding operations are, for DMA
transfers, 2 on U65 and 4 on U85, and for compute operations 2 (Vela `register_command_stream_util.py`,
`ethos_u85_register_cs_generator.cpp`). On U85 Vela inserts `KERNEL_WAIT` only before DMA operations and relies on `BLOCKDEP`
between compute operations. Mesa computes n as the number of operations of that kind issued after the conflicting one (section
10.6), which agrees with these definitions.

**`NPU_OP_RESIZE` (U85).** Scales the IFM to the OFM size in x and y. Parameters (Arm's command definitions; the values from
Vela's `ethos_u85_register_cs_generator.cpp`), for a scale of n/d in each direction (output step n, input step d) and an offset:

| Command | Field | Value Vela writes |
|---------|-------|-------------------|
| `NPU_SET_RESIZE_X_SCALE_N_M1` (0x12a), `NPU_SET_RESIZE_Y_SCALE_N_M1` (0x12b) | bits 10:0 | n - 1 |
| `NPU_SET_RESIZE_X_OFFSET` (0x12c), `NPU_SET_RESIZE_Y_OFFSET` (0x12d) | bits 11:0, signed | the offset, in the range -n .. n-1 |
| `NPU_SET_RESIZE_X` (CMD1 0x4096), `NPU_SET_RESIZE_Y` (0x4097) | param bits 3:0 `one_step_int`, bits 14:4 `blk_step_int`; payload bits 10:0 `one_step_mod`, bits 26:16 `blk_step_mod` | the quotient and remainder of d / n (one output step) and of (OFM block size - 1) x d / n (one block step) |

On U85 the codes 0x12a-0x12d are these resize parameters; on U65 0x12d is `NPU_SET_AB_START` and 0x12a-0x12c are unused. Vela
programs the rest of a resize as follows: `OFM_SCALE` with multiplier 1 and shift 16 plus the operation's shift, IFM2 zero point 0,
`KERNEL_HEIGHT_M1` = IFM height - 1, `KERNEL_WIDTH_M1` = min(IFM width - 1, ((OFM width - 1) x d + offset) / n + 1), OFM block
height 1, no upscaling and no transpose. Linux mainline rejects the operation.

**`NPU_OP_BRANCH` (U85).** A CMD1 whose payload is the target: the byte offset of the next command within the command stream.
With condition 1 the branch is taken only if `COND_STATUS.result_flag` is 1. The flag is bit 0 of the OFM value written by an
operation whose OFM has a single element; after any other operation it is unpredictable (Arm's register definitions), so a stream
tests a condition by first computing it into a one-element OFM. Vela uses this for control flow (IF and WHILE): before a branch
it waits for all compute operations and DMA transfers (`KERNEL_WAIT 0`, `DMA_WAIT 0`), and after a branch target it re-sends every
parameter, because the parameter state on arrival depends on the path taken. A fault is reported in `STATUS.branch_fault`. Linux
mainline has no entry for the opcode: its validator passes it through without looking at the target (section 16), so a branch
lets the parser reach words the validator read as payloads or never reach the checked operations.

Pooling modes (`NPU_OP_POOL` parameter):

| Value | Mode | Notes |
|-------|------|-------|
| 0 | MAX | |
| 1 | AVERAGE | Mesa uses it on U85 only for kernels up to 8x8; larger kernels use SUM |
| 2 | REDUCE_SUM | sum across channels (OFM depth may differ from IFM depth) |
| 3 | SUM | U85 |
| 4 | NONE | U85; no IFM is read (Linux treats mode 4 as "IFM unused") |
| 5 | MIN | U85 |
| 6 | ARGMAX_X | U85 |
| 7 | ARGMAX_Y | U85 |

Arm's U65 definitions have only modes 0-2 (the U65 TRM command table lists only MAX and AVERAGE, but its block rules cover
REDUCE_SUM too); modes 3-7 are U85 only. Mesa emits SUM only on U85 (on U65 it uses AVERAGE instead), so it agrees.

A 1x1 pooling with identity scaling is the standard way to copy, re-layout, requantise or transpose (U85) a feature map: Mesa
uses AVERAGE on U65 and SUM on U85 for these.

Elementwise modes (`NPU_OP_ELEMENTWISE` parameter):

| Value | Mode | Inputs |
|-------|------|--------|
| 0x00 | MUL | IFM, IFM2 |
| 0x01 | ADD | IFM, IFM2 |
| 0x02 | SUB | IFM, IFM2 |
| 0x03 | MIN | IFM, IFM2 |
| 0x04 | MAX | IFM, IFM2 |
| 0x05 | LRELU | IFM only |
| 0x06 | ABS | IFM only |
| 0x07 | CLZ | IFM only |
| 0x08 | SHR | IFM, IFM2; arithmetic shift right (Vela maps its arithmetic-shift operation to it on U85) |
| 0x09 | SHL | IFM, IFM2 |
| 0x0a | LSR | U85; logical shift right (Vela maps its logical SHR to it) |
| 0x0b | DIV | U85; division (Vela maps its DIV operation to it) |
| 0x10 | CMP_EQ | U85 |
| 0x11 | CMP_NE | U85 |
| 0x12 | CMP_GE | U85 |
| 0x13 | CMP_GT | U85 |
| 0x21 | AND | U85 |
| 0x22 | OR | U85 |
| 0x23 | XOR | U85 |
| 0x24 | NOT | U85, IFM only |
| 0x2a | AND_NOT | U85 |

Mesa's enumeration labels 0x07 and above as U85-only, but its U65 path also emits CLZ, SHR and SHL (softmax), so 0x07-0x09 exist
on U65 as well; Arm's U65 definitions agree (modes 0-9 on U65). The U65 TRM's command table lists only 0-6, an omission.
Modes 0x05, 0x06, 0x07 and 0x24 read no IFM2 (Linux uses exactly this list). Whether IFM is read is decided by
`IFM_BROADCAST` (value 8 on U85 = scalar, no IFM read).

### 10.4 Parameter commands (meanings)

Field layouts are in [EthosU.Commands.md](EthosU.Commands.md). "M1" means the value is stored minus one.

Feature maps (IFM: 0x100-0x10f and CMD1 0x4000-0x4006; OFM: 0x111-0x11f and 0x4010-0x4016; IFM2: 0x180-0x18f and 0x4080-0x4086):

- `*_REGION`: region number (bits 2:0 are used; Linux masks with 7). On U85 with chained storage the value is the chain id.
- `*_BASE0..3`, `*_STRIDE_X/Y/C`: tile bases and byte strides (section 9.3). Strides are 40-bit values.
- `IFM_DEPTH_M1`, `OFM_WIDTH_M1`, `OFM_HEIGHT_M1`, `OFM_DEPTH_M1`: shape. The IFM width and height are not sent; the NPU derives
  them from the OFM size, the kernel, the stride and the padding. IFM2 uses the OFM shape (with broadcast).
- `*_WIDTH0_M1`, `*_HEIGHT0_M1`, `*_HEIGHT1_M1`: tile sizes.
- `IFM_ZERO_POINT`, `OFM_ZERO_POINT`, `IFM2_ZERO_POINT`: 16-bit zero points.
- `IFM_PAD_TOP/LEFT/RIGHT/BOTTOM`: implicit zero-point padding around the IFM, applied after upscaling. Top and left take 0-127,
  right and bottom 0-128 (U65 TRM 4.6.4; Arm's definitions: 7-bit and 8-bit fields); Linux decodes them with the same widths.
- `IFM_UPSCALE` (0x107): 0 = none, 1 = nearest (each IFM element repeated 2x2), 2 = zeros (zero insertion), for transposed
  convolutions and resizes.

`IFM_PRECISION` (0x105) / `IFM2_PRECISION` (0x185):

| Bits | Field | Values |
|------|-------|--------|
| 0 | activation (signedness) | 0 = unsigned, 1 = signed |
| 3:2 | precision | 0 = 8-bit, 1 = 16-bit, 2 = 32-bit |
| 7:6 | format | 0 = NHWC, 1 = NHCWB16 |
| 9:8 | scale_mode (`IFM_PRECISION`, U65) | input scaling of elementwise ADD and SUB: 0 = 16-bit `OPA_SCALE` and `OPB_SCALE`, each applied to its operand; 1 = 32-bit `OPA_SCALE` applied to operand A; 2 = 32-bit `OPA_SCALE` applied to operand B (U65 TRM 4.6.4; enumeration `ifm_scale_mode`) |
| 15:14 | U65 `IFM_PRECISION`: round_mode; U85: activation storage | U65: rounding of the input scaling: 0 = double rounding, 1 = truncate, 2 = natural (round half up); Mesa leaves 0. U85 storage: 0 = TILE2X2, 1 = TILE3X1, 2 = CHAINED, 3 = none/scalar |

For the U65 IFM round mode the TRM command table (4.6.4) lists only 0 (double rounding) and 2 (round half towards plus infinity);
value 1 (truncate) is taken from the core-driver enumeration `round_mode`, which the IFM and OFM fields share. Use 0 or 2 for the IFM.
`IFM2_PRECISION` has no `scale_mode` or `round_mode`; its signedness and precision must match `IFM_PRECISION` (U65 TRM 4.6.4).
The precision field also has the value 3 = 64-bit in Arm's enumeration (`activation_precision` B64); no Arm tool or document uses it
for a feature map.

`OFM_PRECISION` (0x114):

| Bits | Field | Values |
|------|-------|--------|
| 0 | activation | 0 = unsigned, 1 = signed |
| 2:1 | precision | 0 = 8-bit, 1 = 16-bit, 2 = 32-bit |
| 7:6 | format | 0 = NHWC, 1 = NHCWB16 |
| 8 | scale_mode | 0 = per-channel scales from the scale buffer (`SCALE_BASE`), 1 = one global scale from `NPU_SET_OFM_SCALE`. Mesa: 1 for matmul and for pooling/elementwise unless the operation carries per-channel scales; 0 for convolutions |
| 10:9 | reverse (U85) | reverse the order along one axis: 0 = none, 1 = H, 2 = W, 3 = C |
| 13:11 | transpose (U85) | output axis order: 0 = HWC (none), 1 = WHC (swap H and W), 2 = HCW (swap W and C), 3 = WCH, 6 = CHW, 7 = CWH (swap H and C); 4 and 5 are not defined |
| 15:14 | U65: round_mode; U85: activation storage | U65 rounding of the output scaling: 0 = double rounding (TFLite), 1 = truncate towards zero, 2 = natural (round half up); U85 storage as for the IFM |

The reverse and transpose values are Arm's enumerations (`activation_reverse`, `activation_transpose`); Mesa uses only 0, 1, 2 and
7 and never sets reverse.

With a transpose, the OFM shape and strides describe the untransposed result block; the write is redirected by the transpose.

Kernel:

- `KERNEL_WIDTH_M1`, `KERNEL_HEIGHT_M1`: dilated kernel size minus one: `(k-1)*dilation+1-1`.
- `KERNEL_STRIDE` (0x122):

| Bit | Meaning |
|-----|---------|
| 0 | (stride_x - 1) bit 0 |
| 1 | (stride_y - 1) bit 0 |
| 2 | weight order: 0 = depth-first, 1 = part-kernel-first (must match the weight stream, [EthosU.Formats.md](EthosU.Formats.md)) |
| 3 | dilation_x - 1 (0 or 1: dilation 1 or 2) |
| 4 | dilation_y - 1 |
| 5 | kernel decomposition: 0 = split the kernel into 8x8 sub-kernels, 1 = into 4x4 sub-kernels (U65 TRM 4.6.4; enumeration `kernel_decomposition`, both devices). The drivers leave 0 |
| 6 | (stride_x - 1) bit 1 |
| 9 | (stride_y - 1) bit 1 |

  Bits 6 and 9 are Arm's header fields (`stride_x_msb`, `stride_y_msb`). The U65 TRM (4.6.4) draws the stride extensions as
  bits 8:6 and 11:9 holding `(stride - 1) >> 1` and gives the supported stride range as 1-3. The two-bit encoding would admit
  stride 4, but no Arm source allows it; Mesa never emits a stride above 3 and states that larger values have no valid encoding
  (convolutions with larger strides are unrolled into several operations). Use strides 1-3.

- `PARALLEL_MODE` (0x123, U65): 0 = single core, 1 = both cores of a U65-512 work on the same operation, each producing half of
  the OFM channels (section 11.8). Only the 512 configuration has two cores. Mesa writes 0 once at the start of the stream.

Weights and scales:

- `WEIGHT_REGION`, `WEIGHT_BASE`, `WEIGHT_LENGTH`: the encoded weight stream (byte length). On U85 `WEIGHT1..3_BASE/LENGTH`
  (0x4090-0x4095) give further weight streams (one per weight decoder; Mesa uses only stream 0).
- `SCALE_REGION`, `SCALE_BASE`, `SCALE_LENGTH`: bias/scale records, one per output channel. On U65 `SCALE1_BASE/LENGTH`
  (0x4092/0x4093) give a second scale stream; on U85 the same codes mean `WEIGHT2_BASE/LENGTH`.
- `WEIGHT_FORMAT` (0x12e, U85): bit 0 `format`: 0 = standard (compressed) weight stream, 1 = fast-weight-decoder stream
  (enumeration `weight_format`: SWD, FWD; [EthosU.Formats.md](EthosU.Formats.md) section 4); Mesa writes 0. Bit 4 `sparsity`:
  1 = the weights are 2:4 structured-sparse (two of every four input-channel weights are zero, and the MAC array skips them,
  doubling the IFM depth processed per cycle: U85 overview 2.5).
- U65 `WEIGHT1_BASE/LENGTH` (0x4090/0x4091) and `SCALE1_BASE/LENGTH` (0x4092/0x4093): the second core's weight and scale streams
  in dual-core mode. U85 `WEIGHT1..3`: the streams of the second to fourth standard weight decoders (`CONFIG.num_wd`); a
  fast-weight stream always uses `WEIGHT` alone (section 11.8).

Scaling and activation:

- `NPU_SET_OFM_SCALE` (CMD1 0x4024): payload = 32-bit multiplier; `param` bits 5:0 = right shift, 10:6 = `dbl_rnd`, 15:13 =
  rounding mode (U85). U65: only the shift (bits 5:0) and a 32-bit multiplier; the rounding comes from `OFM_PRECISION.round_mode`.
  U85 rounding modes (enumeration `round_mode_ofm`): 0 = double symmetric, 1 = natural, 2 = double asymmetric, 3 = symmetric,
  4 = truncate towards zero, 5 = truncate towards minus infinity; the exact arithmetic of each is in
  [EthosU.Formats.md](EthosU.Formats.md) section 5.4. `dbl_rnd` is the double-rounding position used by modes 0 and 2. The U85
  multiplier is 31 bits. Mesa sets 1 when the operation asks for natural rounding and for SUM pooling (U85
  only), otherwise 0. For 32-bit operations the U65 applies the shift but not the multiplier (U65 TRM 4.6.5). Per pooling mode Mesa writes: MAX/MIN multiplier 1, shift 0; ARGMAX (U85) multiplier 1, shift 16;
  AVERAGE/SUM/REDUCE_SUM and copies the computed scale ([EthosU.Formats.md](EthosU.Formats.md) section 5.2). Used when
  `OFM_PRECISION.scale_mode` = 1 (pooling, elementwise, matmul) and by U85 convolutions (Mesa always sends the first channel's scale
  for U85 convolutions, although they use the per-channel records).
- `NPU_SET_OPA_SCALE`, `NPU_SET_OPB_SCALE` (0x4025, 0x4026; Arm's U85 names `NPU_SET_IFM_SCALE`, `NPU_SET_IFM2_SCALE`): input
  rescale for elementwise ADD/SUB. U65 (U65 TRM 4.6.5): with `IFM_PRECISION.scale_mode` = 0 `OPA_SCALE` and `OPB_SCALE` each carry
  a 16-bit multiplier and no shift; with scale_mode 1 or 2 `OPA_SCALE` carries a 6-bit shift and a 32-bit multiplier and
  `OPB_SCALE` is unused. (The TRM's cmd1 table 4-111 says the `OPA_SCALE` multiplier is 32-bit in mode 1 and 16-bit in mode 2,
  which contradicts the mode names "32-bit OPA scale" of its own 4.6.4 table and of the enumeration `ifm_scale_mode`; Arm's
  header gives `OPA_SCALE` a 32-bit multiplier field in every mode, and Mesa writes a 32-bit value in both modes.) U85: payload = 31-bit multiplier, `param` 5:0 = shift, 10:6 = `dbl_rnd` (Mesa writes the input shift
  there: 20 for 8-bit, 15 for 16-bit), bit 13 = rounding: 0 = double symmetric, 1 = natural (enumeration `round_mode_ifm`).
- `NPU_SET_OP_SCALAR` (0x4027, U85): 32-bit scalar operand. U65 uses the CMD0 `NPU_SET_IFM2_SCALAR` (0x181, 16-bit).
- `NPU_SET_ACTIVATION` (0x125), fields from Arm's definitions and the U65 TRM 4.6.4:
  - U65: bits 4:0 function: 0 = none (ReLU is done through the clamp), 3 = tanh, 4 = sigmoid, 0x10 + n = table lookup through LUT
    slot n (n = 0..7, the table at byte n x 256 of the last 2 KiB of SHRAM). Bits 14:12 clip range applied before the table
    lookup: 0 = the OFM precision, 2 = force uint8, 3 = force int8, 5 = force int16 (the TRM draws the field as bits 15:12, the
    header as 14:12 with bit 15 reserved; every defined value fits both). Arm's header requires clip range 0 when no table is used.
  - U85: bits 4:0 function: 0 = none, 1 = LUT u8->u8, 4 = LUT s8->s8, 5 = LUT s8->s16, 7 = LUT s8->s32, 8 = LUT s16->s16,
    9 = LUT s16->s32, 10 = tanh, 11 = sigmoid (enumeration `activation_function`); bits 7:5 table number; bit 12 clip range:
    0 = clip to 16 bits, 1 = no clipping. Mesa sets 1 only when there is no activation and the OFM is 32-bit
    (`OFM_PRECISION.precision` = 2).
  - U65 tanh (3) and sigmoid (4) are built-in functions of 16-bit data; Vela uses them for 16-bit tanh and sigmoid and scales the
    value entering the function to units of 1/12288 (0x3000), by choosing the pooling or elementwise output scale accordingly
    (`register_command_stream_generator.py`). U85 tanh (10) and sigmoid (11) are 16-bit table lookups: Vela loads a 2 KiB
    16-bit table into table 0 for them, as for `LUT_S16_S16` (`ethos_u85_register_cs_generator.cpp`). Mesa uses neither and builds
    its own tables.
- `NPU_SET_ACTIVATION_MIN`, `_MAX` (0x126, 0x127): 16-bit clamp bounds in the OFM domain (signed or unsigned per the OFM type,
  written as the low 16 bits of the value). The values Mesa writes: convolutions use the fused activation's quantised bounds; for
  a U85 LUT the range of the table's **input** type (u8: 0..255; s8, also for s8->s16 and s8->s32 tables: -128..127; s16 tables:
  -32768..32767); otherwise the OFM type's range (signed 8-bit or `ACTIVATION` clip "force int8": -128..127; signed 16-bit:
  -32768..32767; signed with the U85 "no clipping" range: min -32768, max 0xffff; unsigned: 0..255 or 0..65535), with the minimum
  of an unsigned elementwise operation replaced by its fused activation minimum.

Internal buffers:

- U65: `IFM_IB_END` (0x10d), `AB_START` (0x12d), `IFM2_IB_START` (0x18d), in SHRAM banks; `ACC_FORMAT` (0x124) = accumulator
  type: 0 = int32, 1 = int40, 2 = fp s5.10. See 11.3.
- U85: `ACC_FORMAT` (0x124), Arm's enumerations: bits 1:0 `acc_format`: 0 = 32-bit, 1 = 48-bit accumulators; bits 5:4
  `acc_input`: 0 = reset (start from zero), 1 = keep (continue from the accumulator buffer's current contents), 2 = load from
  IFM2; bit 6 `acc_output`: 0 = write the OFM, 1 = do not write it (leave the result in the accumulators for a following
  operation); bits 10:8 `microblock` (11.3). Mesa writes 0 for the first three fields. The U65 `ACC_FORMAT` codes 0 = int32,
  1 = int40, 2 = fp16 (s5.10) are from the same source and the U65 TRM 4.6.4.
- `OFM_BLK_WIDTH_M1`, `OFM_BLK_HEIGHT_M1`, `OFM_BLK_DEPTH_M1` (0x115-0x117): the output block the NPU processes at a time.

Broadcast (`IFM_BROADCAST` 0x108, `IFM2_BROADCAST` 0x180):

- U65 (`IFM2_BROADCAST` only): bit 0 = broadcast height, bit 1 = width, bit 2 = depth (IFM2 is read as if that coordinate were 0
  and the dimension 1), bit 6 `operand_order` (0 = IFM2 is operand B, 1 = IFM2 is operand A of a non-commutative operation), bit 7
  `broadcast_constant` (IFM2 is the scalar from `IFM2_SCALAR`, and bits 0-2 are ignored). `IFM2_SCALAR` (0x181) holds the scalar in
  the IFM precision, signed or unsigned as `IFM2_PRECISION` says, encoded with the IFM2 zero point (U65 TRM 4.6.4).
- U85 (both registers): bits 3:0 mode (enumeration `broadcast_mode`): 0 = none, 1 = H, 2 = W, 3 = H and W, 4 = C, 5 = C and H,
  6 = C and W, 7 = C, H and W, 8 = the operand is a scalar (`NPU_SET_OP_SCALAR`). U85 has no operand-order bit; Mesa and Vela
  swap IFM and IFM2 instead. Mesa writes `IFM_BROADCAST` and `IFM2_BROADCAST` for every elementwise operation.

DMA (0x130-0x134, 0x4030-0x4039):

- `DMA0_SRC_REGION`, `DMA0_DST_REGION`: bits 2:0 region, bit 8 `region_mode` (0 = external: an offset in the region; 1 = internal
  memory), bits 10:9 `stride_mode` (0 = 1D, 1 = 2D, 2 = 3D). U65: both registers carry a stride mode; the source must be external,
  and for an internal destination bits 7:0 are a core mask instead of a region (bit k = write to core k's SHRAM, U65 TRM 4.6.4).
  U85: only `DMA0_SRC_REGION` has `stride_mode` (Linux, too, takes the mode from the source register); bit 11 `idx_mode` enables
  indexed mode for that side (below). Internal memory on U85 is the LUT (Vela uses internal mode only for LUT uploads).
  U55: as on U65, but `stride_mode` accepts only 0 (1D), and bit 15 `custom_dma_cs` hands the transfer to a custom DMA
  (section 11.9).
- `DMA0_SRC`, `DMA0_DST`: 40-bit offsets; `DMA0_LEN`: bytes per innermost transfer (the whole length in 1D mode; a 3D transfer
  moves `LEN x SIZE0 x SIZE1` bytes).
- `DMA0_SIZE0`, `DMA0_SIZE1`: repeat counts of the second and third dimension.
- U65 `DMA0_SKIP0`, `DMA0_SKIP1` (0x4033/0x4034): bytes skipped after each innermost transfer and after each 2D transfer, any
  alignment. U85 `DMA0_SRC_STRIDE0/1`, `DMA0_DST_STRIDE0/1` (0x4033-0x4036; Mesa's database calls the source pair `SKIP0/SKIP1`):
  signed 40-bit strides between rows and planes, separately for source and destination.
- U85 indexed (gather/scatter) mode, from Arm's definitions and Vela (`high_level_command_stream_generator.cpp`,
  `ethos_u85_register_cs_generator.cpp`): with `idx_mode` = 1 on the source (gather) or on the destination (scatter), never both,
  each row of `LEN` bytes on that side is located by a 32-bit index read from the index list instead of by a fixed stride: the
  list is at `DMA0_IDX` (0x4037, 40-bit offset) in region `DMA0_IDX_REGION` (0x134), `DMA0_IDX_MAX` (0x4038, 31 bits) is the
  highest valid index (Vela: number of rows - 1), and the indexed side's `STRIDE0` is the byte distance per index step. In 3D mode
  `DMA0_IDX_SKIP1` (0x4039) is the number of bytes skipped in the index list after each 2D pass; Vela uses 4 to read the low halves
  of 64-bit indices, because the hardware takes only 32-bit indices. What the DMA does with an index above `IDX_MAX` is not stated.

Dependencies: `NPU_SET_BLOCKDEP` (0x12f), section 10.6.

### 10.5 Command sequences per operation

These are the sequences Mesa emits; only changed parameters are actually written. "U65 only"/"U85 only" lines are skipped on the
other device. Order matters only in that every parameter must be set before the operation command that uses it.

Stream prologue: U65: `PARALLEL_MODE` = 0.

Convolution (and fully connected, which is a 1x1 convolution):

1. U85: `OFM_SCALE` (shift, multiplier of channel 0).
2. Common feature-map block (below).
3. U85 matmul only: `IFM2_PRECISION`, then the IFM2 block (region, bases, tiles, strides, zero point).
4. `OFM_BLK_HEIGHT_M1`, `OFM_BLK_WIDTH_M1`, `OFM_BLK_DEPTH_M1`.
5. U65: `IFM_IB_END`, `AB_START`, `ACC_FORMAT`. U85: `ACC_FORMAT`.
6. `BLOCKDEP`, waits (`KERNEL_WAIT`, `DMA_WAIT`) if needed, then `NPU_OP_CONV` (0, or 1 for matmul) or `NPU_OP_DEPTHWISE`.

Common block (all compute operations):

1. U85: `IFM_PRECISION`.
2. IFM: `IFM_REGION`, `IFM_BASE0..3`, `IFM_HEIGHT0_M1`, `IFM_HEIGHT1_M1`, `IFM_WIDTH0_M1`, `IFM_DEPTH_M1`,
   `IFM_STRIDE_Y/X/C`, `IFM_ZERO_POINT`. (Scalar IFM, U85: `OP_SCALAR` and `IFM_ZERO_POINT` only. Chained IFM, U85: `IFM_REGION`
   = chain id and `IFM_ZERO_POINT`.)
3. U65: `IFM_PRECISION`.
4. `IFM_UPSCALE`.
5. Not elementwise: `IFM_PAD_TOP`, `IFM_PAD_LEFT`, `IFM_PAD_BOTTOM`, `IFM_PAD_RIGHT`.
6. U85: `OFM_PRECISION`.
7. OFM: `OFM_REGION`, `OFM_BASE0..3`, `OFM_HEIGHT_M1`, `OFM_WIDTH_M1`, (U85: `OFM_DEPTH_M1`), `OFM_HEIGHT0_M1`, `OFM_HEIGHT1_M1`,
   `OFM_WIDTH0_M1`, (U65: `OFM_DEPTH_M1`), `OFM_STRIDE_Y/X/C`, `OFM_ZERO_POINT`. (Chained OFM: region = chain id, height, width,
   depth, zero point.)
8. U65: `OFM_PRECISION`.
9. Not elementwise: `KERNEL_HEIGHT_M1`, `KERNEL_WIDTH_M1`, `KERNEL_STRIDE`.
10. Matmul: `WEIGHT_FORMAT` = 0. Convolution: (U85: `WEIGHT_FORMAT`), `WEIGHT_REGION`, `WEIGHT_BASE`, `WEIGHT_LENGTH`,
    `SCALE_REGION`, `SCALE_BASE`, `SCALE_LENGTH`.
11. `ACTIVATION`, `ACTIVATION_MIN`, `ACTIVATION_MAX`.

Pooling: common block, then `OFM_SCALE` (11.4), block size, buffer layout/`ACC_FORMAT`, `BLOCKDEP`, waits, `NPU_OP_POOL mode`.

Elementwise: scale commands first (`OPA_SCALE`, `OPB_SCALE`, `OFM_SCALE`, 11.4), common block (with the U65 IFM scale_mode set to
the operand that is rescaled), then if there is a second operand: (U85: `IFM2_PRECISION`), IFM2 block or scalar, (U65:
`IFM2_PRECISION`), broadcast registers; then block size, buffer layout/`ACC_FORMAT` (U65 also `IFM2_IB_START`), `BLOCKDEP`, waits,
`NPU_OP_ELEMENTWISE mode`. On U85, when any operand of an elementwise operation is chained, the IFM/IFM2 precision, tile, region,
zero point, base and stride parameters must all be re-sent (Mesa forgets its cached values).

DMA (weight prefetch to SRAM or LUT upload): `DMA0_SRC_REGION` = 0, `DMA0_SRC`, `DMA0_DST_REGION`, `DMA0_DST`, `DMA0_LEN`, waits,
`NPU_OP_DMA_START 0`. A LUT upload uses `DMA0_DST_REGION` = 0x103 (internal) and the LUT address of 11.5. A weight prefetch copies
the operation's bias/scale table and weight stream (adjacent in region 0) to region 2 in one transfer; the convolution then points
`SCALE_*` and `WEIGHT_*` at region 2.

End: `NPU_OP_STOP 0xffff`.

### 10.6 Synchronisation inside a stream

Compute operations and DMA transfers run concurrently and compute operations overlap each other. The stream must insert:

- **`NPU_OP_KERNEL_WAIT n`** before a DMA or compute operation that conflicts with an earlier compute operation, and
  **`NPU_OP_DMA_WAIT n`** before a compute operation (or DMA) that conflicts with an earlier DMA. Two operations conflict when a
  write of one overlaps (same region, overlapping byte ranges) a read or write of the other. n is the number of operations of that
  kind issued after the conflicting one; those may remain outstanding. Mesa tracks at most 2 outstanding DMA transfers.
  Mesa does not insert a kernel wait between a compute operation and its direct producer (the immediately preceding compute
  operation whose OFM is its IFM); `BLOCKDEP` covers that case.
- **`NPU_SET_BLOCKDEP d`** before every compute operation: the number of the previous operation's last output blocks that may still
  be unfinished when this operation starts. 0 = wait until the previous operation has finished completely. The maximum is 3 on U65
  and 7 on U85. Mesa's computation (section 11.6) returns 0 when the previous operation transposes, uses chaining, or writes a
  region this operation reads without being its direct producer, and the maximum when the operations are independent.

The hardware's definition (U65 TRM 4.9, "Block dependency"): every block operation reads one IFM block and updates or completes one
OFM block. Depthwise, pooling and elementwise operations step through IFM and OFM blocks together in depth, then x, then y order; a
convolution steps through OFM blocks in that order and, for each, through the IFM depth, each IFM block counting as one block
operation. With `BLOCKDEP` = k, the IFM read of block operation n of the new operation starts only when all OFM block writes of the
previous operation are complete and in memory except the last max(k - n, 0). So k = 0 serialises the two operations completely,
and a larger k lets the first blocks of the new operation overlap the last blocks of the previous one. The field is 2 bits on U65
(0-3) and 3 bits on U85 (0-7) (Arm's command definitions). `DMA_WAIT` additionally stops later commands from being queued while it
waits (4.6.3).

### 10.7 Completion

The stream raises the interrupt at `NPU_OP_STOP`. There are no fences in the hardware: the host learns of completion only from the
interrupt (or by polling `STATUS.state`).

## 11. Rendering and compute state

### 11.1 Operations the hardware performs

| Operation | Command | Main inputs | Notes |
|-----------|---------|-------------|-------|
| 2D convolution | `NPU_OP_CONV 0` | IFM, weight stream, scale records | strides 1-3, dilation 1-2, padding, part-kernel or depth-first weight order |
| Depthwise convolution | `NPU_OP_DEPTHWISE` | IFM, weight stream, scale records | |
| Matrix multiply (U85) | `NPU_OP_CONV 1` | IFM, IFM2 (as weights) | global scale (`OFM_PRECISION.scale_mode` = 1) |
| Pooling | `NPU_OP_POOL mode` | IFM | global scale; used for copies, transposes (U85), reductions, argmax (U85) |
| Elementwise | `NPU_OP_ELEMENTWISE mode` | IFM, IFM2 or scalar | broadcast, operand order |
| Table lookup | any of the above with `ACTIVATION` = LUT | LUT in internal memory | sigmoid, tanh, exp, rsqrt, hard-swish, leaky ReLU are done this way |
| DMA | `NPU_OP_DMA_START` | region or internal memory | weight prefetch, LUT load |

Limits used by Mesa: feature-map width, height and depth at most 65536; no 32-bit input feature maps (32-bit outputs only from
argmax and internal steps); softmax depth at most 4095.

### 11.2 Block configuration

Every compute operation is processed in **OFM blocks** of `OFM_BLK_WIDTH x HEIGHT x DEPTH`; for each block the NPU fetches the
matching IFM block (width `(blk_w-1)*stride_x + min(dilated_kernel_w, 8)` and similarly for height) and the weights. The kernel is
split into sub-kernels of at most 8x8 (or 4x4 with `KERNEL_STRIDE` bit 5). Block sizes must be multiples of the micro-block (U65:
2x2x8 for both IFM and OFM; U85: the chosen OFM micro-block) and must fit the internal buffers. U65 rules (TRM 4.9): width 1-64,
height 1-32, depth 1-128; width and height multiples of 2; depth a multiple of 8, or 16 on a U65-512 in dual-core mode; a depth that
is not a multiple of 16 is allowed only when the whole OFM depth fits in one block; in dual-core mode each core's block depth is
half the programmed depth. The TRM also bounds the IFM block: its height and width are at most what the OFM block (with the kernel,
stride and upscaling, using at most one sub-kernel of the kernel height or width) or the whole OFM needs, rounded up to 2, and its
depth is the OFM block depth for depthwise, pooling and elementwise operations, and for convolutions and reductions min(32,
IFM depth) aligned to 8 (8-bit, depth-first weights), min(16, IFM depth) aligned to 8 (8-bit, part-kernel-first), min(16, IFM
depth) aligned to 4 (16-bit) or min(8, IFM depth) aligned to 2 (32-bit REDUCE_SUM). On U85 Vela allows OFM blocks up to 128 x 128
x 1024 (`ethos_u85.cpp`). The U65 TRM command table (4.6.4) gives `OFM_BLK_WIDTH_M1` as 0-31, but its block rules (4.9) and
Arm's header (a 6-bit field) allow widths up to 64; Mesa applies no explicit limit and is bounded only by the SHRAM fit. Keep
the block within 4.9's limits. The choice affects
only performance, except that the U65 SHRAM layout (11.3) must be consistent with it and that the weight stream ordering depends on
the OFM block depth (and on U85 the IFM block depth), see [EthosU.Formats.md](EthosU.Formats.md).

Mesa's U65 search: for each candidate depth (starting at max(8, min(ofm_depth,16)) rounded up, stepping by 8 and rounding to 16
when below the OFM depth), and each width and height in steps of the micro-block up to the OFM size, compute the IFM block, check the
SHRAM fit (11.3) and estimate the cost `(ifm_fetch + weight_fetch) / ofm_elements` (elementwise: number of blocks); keep the
cheapest. The IFM block depth for convolutions is `align(min(ifm_depth, part_kernel ? 16 : 32), 8)`; depthwise, pooling and
elementwise use the OFM block depth. Part-kernel-first order is chosen for a non-depthwise convolution when
`(ifm_depth/align(ifm_depth,8)) * (kernel_elements/align(kernel_elements,4)) >= ifm_depth/align(ifm_depth,32)` or `ifm_depth <= 8`.

Mesa's U85 search uses the U85-256 buffer sizes: IFM buffer 16384 bytes, accumulator buffer 16384 bytes (32-bit accumulators, depth
granule 16), coefficient buffer 1536 bytes (6 slots), output buffer 2048 bytes; an operation fits if
`ifm_block_w * ifm_block_h * round(ifm_block_depth, au_depth) * ifm_bytes * blocks_in_ram <= 16384` and
`ofm_block_w * ofm_block_h * round(ofm_block_depth, 16) * 4 * blocks_in_ram <= 16384` (elementwise always fits).

### 11.3 Internal buffer layout

**U65 SHRAM** (256-MAC configuration): 48 banks of 1024 bytes. Layout per operation, in banks:

1. Banks 0-1 are reserved for output; the IFM buffer starts at bank 2.
2. `ifm_bytes = ifm_blk_w * ifm_blk_h * align(ifm_blk_depth, 8) * ifm_elem_size`;
   `ifm_banks = align(ceil(ifm_bytes / 1024) * 2, 8)` (double-buffered, granule 8 banks). For a depth-reducing REDUCE_SUM, at least
   16 banks.
3. `lut_banks = max(ceil(lut_bytes / 1024), 2)`; `lut_start = 48 - lut_banks`.
4. Non-elementwise: `acc_bytes = ofm_blk_w * ofm_blk_h * align(ofm_blk_depth, 8) * 4`;
   `acc_banks = align(ceil(acc_bytes / 1024) * 2, 16)`; `ab_start = lut_start - acc_banks`; `ib_end = 2 + ifm_banks`; the layout fits
   if `ib_end <= ab_start`.
5. Elementwise: no accumulators; `ifm2_start = 2 + ifm_banks`; it fits if `ifm2_start + ifm_banks <= lut_start`; then
   `ib_end = ab_start = lut_start`.
6. Emit `IFM_IB_END = ib_end`, `AB_START = ab_start`, and for elementwise with a second operand `IFM2_IB_START = ifm2_start`.

The LUT occupies the top two banks: byte address `46*1024 + 256*slot`, eight 256-byte slots.

The hardware rules behind this layout (U65 TRM 4.9.1): SHRAM is used in 1 KiB banks, and every buffer is a whole number of banks
taken in pairs (one bank of each pair per half of the double buffer). Banks 0 and 1 are the two fixed 1 KiB output buffers; the IFM
buffers run from bank 2 to `IFM_IB_END` - 1 (for elementwise operations the IFM buffers from 2 to `IFM2_IB_START` - 1 and the IFM2
buffers from `IFM2_IB_START` to `IFM_IB_END` - 1); the accumulator buffers run from `AB_START` to the top, below the last two
banks when a LUT is used; the LUT, if any, is the last 2 KiB. `IFM2_IB_START` <= `IFM_IB_END` <= `AB_START` must hold, and each
region must hold the double-buffered block it is configured for: IFM at least `blk_h x blk_w x align(depth x bytes, 8)` bytes per
buffer; accumulators `min(ofm_h, blk_h) x min(ofm_w, blk_w) x align(depth, 8) x accumulator bytes` per buffer. For elementwise
operations there are no accumulators: the text above the TRM's table 4-137 says `AB_START` = SB_SIZE (48), but its table 4-138
lists 46 for elementwise operations, which keeps the top 2 KiB (the LUT) out of the IFM area; Mesa writes `lut_start` (46, since
its LUT area is always at least two banks). Use 46. The TRM's table 4-138 gives, for both U65 configurations (per
core), `IFM_IB_END` = 2 + 8n (elementwise: `IFM2_IB_START` = 2 + 8n, `IFM_IB_END` = 2 + 8(n + m)) and `AB_START` = 46 - 8k,
46 - 16k or 46 - 20k for 16-, 32- and 40-bit accumulators, with a 48-bank SHRAM. The hardware itself uses `IFM_IB_END` and
`AB_START` to avoid overwriting live data when the layout changes between operations; a new layout whose `IFM_IB_END` exceeds the
previous operation's `AB_START` costs a pipeline stall.

**U85 micro-blocks**, `ACC_FORMAT.microblock`:

| Value | Height | Width | Mesa name |
|-------|--------|-------|-----------|
| 0 | 1 | 1 | U1X1 |
| 1 | 1 | 2 | U1X2 |
| 2 | 1 | 4 | U1X4 |
| 3 | 2 | 2 | U2X2 |
| 4 | 2 | 4 | U2X4 |
| 5 | 4 | 4 | U4X4 |
| 6 | 2 | 1 | U2X1 (Mesa notes it as the elementwise micro-block; Arm's enumeration `microblock` has only 0-5, so 6 is not a hardware value and Mesa never writes it) |

The value encodes the micro-block's height and width only (Mesa's names read "U<height>X<width>"; its mapping takes the pair
height << 4 | width). The depth of the micro-block is not encoded. The OFM micro-blocks Mesa chooses from on U85-256 are, as
W x H x D, 2x1x16 (value 1), 4x1x8 (value 2) and 2x2x8 (value 3): 1x1 pooling (not REDUCE_SUM) always 2x1x16; REDUCE_SUM never
2x1x16; a 1x1 convolution with part-kernel-first weights never 2x1x16; 8-bit depthwise and pooling only 2x1x16; 8-bit
non-depthwise convolution never 2x1x16; otherwise the one that wastes the fewest elements when the (untransposed) OFM shape is
rounded up to it (for a 1x1 convolution a tie goes to the smaller depth). IFM allocation units for the IFM buffer (W x H x D, with
D scaled by 128/ifm_bits):

| OFM micro-block | ifm_depth*bits <= 128 | <= 256 | > 256 |
|-----------------|-----------------------|--------|-------|
| 2x1x16 | 2x2x1 | 2x1x2 | 1x1x4 |
| 4x1x8 | 4x1x1 | 2x1x2 | 1x1x4 |
| 2x2x8 | 2x2x1 | 2x1x2 | 1x1x4 |

The U85 LUT memory is separate from the feature-map buffers: a table of `size` bytes in slot group k lives at internal address
`k * size`. It is 2 KiB in every configuration (U85 overview 2.6.2; Vela's `ethos_u85.cpp` uses 2048 bytes for all configurations),
which matches Mesa's assumption of eight 256-byte slots.

### 11.4 Scaling

Each output value is `clamp(round((acc * multiplier) >> shift) + ofm_zero_point, act_min, act_max)` with 32-bit multipliers (31-bit
on U85) and 6-bit shifts. Where the scale comes from:

- Convolution and depthwise: per-channel bias/scale records ([EthosU.Formats.md](EthosU.Formats.md)), `OFM_PRECISION.scale_mode`
  = 0. Channel scale = `ifm_scale * weight_scale[c] / ofm_scale`.
- Pooling and elementwise: `OFM_PRECISION.scale_mode` = 1 and `NPU_SET_OFM_SCALE`.
- Elementwise ADD/SUB rescale both inputs to a common scale first (`OPA_SCALE`, `OPB_SCALE`).

The formulas Mesa uses to compute multiplier/shift pairs (quantise, average pooling, ADD/SUB on U65 and U85, MUL, MIN/MAX) are in
[EthosU.Formats.md](EthosU.Formats.md), section 5.

### 11.5 Lookup tables

A LUT activation maps each OFM value through a table stored in NPU-internal memory. The table is uploaded by a DMA from region 0
(destination region 0x103, internal) before the first operation that uses it; the operation then selects the table in
`NPU_SET_ACTIVATION`. U65: 256-byte tables (int8 -> int8) at SHRAM byte address `47104 + 256*slot` (slot 0-7), selected by
activation 0x10 + slot. U85: tables of 256 bytes (8-bit to 8-bit) up to 2 KiB (wider outputs; Mesa builds 256-entry tables of
`int32` for softmax), at internal address `table_number * size`, selected by function and table number in `ACTIVATION`. Mesa
allocates a table of `size` bytes as `ceil(size/256)` consecutive 256-byte slots aligned to that count, and its table number is
the first slot divided by that count (so the address is `first_slot * 256`). The activation clamp range Mesa writes for a LUT on
U85 is the range of the table's input type (section 10.4).

U85 table modes (U85 overview 2.6.2, Arm's `activation_function` enumeration):

| Function | Tables | Entry | Lookup |
|----------|--------|-------|--------|
| u8 -> u8, s8 -> s8 (1, 4) | up to 8 tables of 256 bytes (table number 0-7) | 1 byte | indexed by the 8-bit value |
| s8 -> s16 (5) | up to 4 tables of 512 bytes (Vela: even table numbers) | 2 bytes | indexed by the 8-bit value |
| s8 -> s32 (7) | up to 2 tables of 1024 bytes | 4 bytes | indexed by the 8-bit value |
| s16 -> s16, tanh, sigmoid (8, 10, 11) | one 2048-byte table (table 0) | 512 entries of a 16-bit base and a 16-bit slope | the top 9 bits of the 16-bit input select the entry, the low 7 bits interpolate linearly between base and base + slope |
| s16 -> s32 (9) | one 2048-byte table (table 0) | as for s16 -> s16 | not described by the U85 overview; Vela uses it for a TOSA int16 `TABLE` with an int32 output, whose result is base x 128 + slope x (low 7 bits), with no rounding (see [EthosU.Formats.md](EthosU.Formats.md) section 6.1) |

The piecewise-linear table format, and how Vela fills it, is in [EthosU.Formats.md](EthosU.Formats.md) section 6.1. The U65 also
accepts such a 16-bit table (512 entries, the whole 2 KiB LUT area) for 16-bit data; Vela builds it the same way.

### 11.6 Block dependency computation

To compute `BLOCKDEP` for operation B following compute operation A (Mesa's rule, matching Vela):

1. If there is no previous operation, the previous entry is a layout alias (Mesa's no-op marker for a reshape between A and B), A
   transposes, or any of A.OFM, B.IFM, B.IFM2, B.OFM is chained: 0. DMA operations are skipped: A is the last compute operation.
2. Pick the input of B that starts at A.OFM's region and address. If neither does: return 0 if A.OFM overlaps either input of B in
   memory, else the maximum (3 on U65, 7 on U85).
3. If that input is the smaller of two inputs (broadcast), or its shape differs from A.OFM's shape: 0.
4. Split A.OFM into A's OFM blocks and take A's last `max` blocks in order (blocks are numbered depth fastest, then width, then
   height). Split B's input into B's IFM jobs (B's OFM block grown by the kernel: `(blk-1)*stride + dilated_kernel`, depth = B's IFM
   block depth) and take B's first `max` jobs.
5. For d = 0, 1, ...: if any of B's first jobs i and A's last jobs j with `i + j <= d` overlap in 3D, return d. If none overlap up to
   `min(count)`, return that count.

### 11.7 Weights, biases and constants

The weight stream must be produced in the order the NPU consumes it (depending on depth-first/part-kernel/depthwise traversal, the
OFM block depth, the micro-block depth and, on U85, the IFM block depth and stride) and then compressed. The full ordering
algorithms and the bitstream format are in [EthosU.Formats.md](EthosU.Formats.md). Mesa places, for each convolution, the
bias/scale table and immediately after it the weight stream in region 0, both 16-byte aligned; when SRAM is available it prefetches
both into region 2 with one DMA (double-buffered at the top of SRAM: even operations at `sram_size - size - neighbour_size`, odd
operations at `sram_size - size`, falling back to a single buffer at `sram_size - size` when two do not fit).

### 11.8 Other MAC configurations

Mesa and Linux handle only the 256-MAC configurations. The other configurations, from Arm's compiler (Vela) and documents:

**U65-512** (Vela `architecture_features.py`; U65 TRM 4.7.5.1 and 4.9): two cores of 256 MACs, each with its own 48 KiB SHRAM
(`CONFIG.shram_size` = 96); micro-blocks 2x2x8 as on the U65-256; the SHRAM layout rules of 11.3 apply per core. With
`PARALLEL_MODE` = 1 both cores work on the same operation, each producing half of the OFM channels: the weights (and scales) are
split into two streams, even OFM channels in `WEIGHT_BASE`/`SCALE_BASE` and odd channels in `WEIGHT1_BASE`/`SCALE1_BASE`, each
stream encoded as for a single core with half the OFM depth (the first stream gets the extra channel when the depth is odd) and half
the OFM block depth; the OFM block depth must then be a multiple of 16. With `PARALLEL_MODE` = 0 only one core runs. The TRM's
PMU table gives second-core event numbers (section 5.3).

**U85** (Vela `ethos_u85.cpp`; AXI port counts also from the U85 overview 2.3.3.1):

| MACs | Cores | OFM micro-blocks (H x W x D) | IFM micro-block | IFM RAM | Accumulator RAM | Output buffer | Chaining buffer | AXI_SRAM ports | AXI_EXT ports |
|------|-------|------------------------------|-----------------|---------|-----------------|---------------|-----------------|----------------|---------------|
| 128 | 1 | 1x2x8, 1x1x16 | 1x2x8 | 8 KiB | 8 KiB | 2 KiB | 768 B | 2 | 1 |
| 256 | 1 | 1x2x16, 1x4x8, 2x2x8 | 2x2x8 | 16 KiB | 16 KiB | 2 KiB | 1.5 KiB | 2 | 1 |
| 512 | 2 | 2x2x16, 1x4x16 | 2x2x16 | 16 KiB | 32 KiB | 4 KiB | 3 KiB | 2 | 1 |
| 1024 | 4 | 2x2x32, 1x4x32, 2x4x16 | 4x2x16 | 16 KiB | 64 KiB | 4 KiB | 6 KiB | 2 | 2 |
| 2048 | 4 | 2x2x64, 1x4x64, 4x4x16 | 4x4x16 | 32 KiB | 128 KiB | 8 KiB | 12 KiB | 4 | 2 |

All configurations have a 2 KiB LUT, the same register map and command set, and `BLOCKDEP` up to 7. The micro-block field of
`ACC_FORMAT` encodes only height and width (11.3), so for example value 3 (2x2) means 2x2x8 on a U85-256 and 2x2x16 on a U85-512.
The ports column is what `CONFIG.num_axi_sram`/`num_axi_ext` report (as log2). The number of standard weight decoders (`CONFIG.num_wd`)
equals the number of cores in Vela's model: Vela splits the standard weight stream of an operation into one sub-stream per core,
interleaving the OFM channels of each micro-block between the streams in groups, and programs them through `WEIGHT_BASE`,
`WEIGHT1_BASE`, `WEIGHT2_BASE` and `WEIGHT3_BASE` (`ethos_u85_register_cs_generator.cpp`, `ethos_u85_weight_encoder.cpp`); there is
one scale stream. A fast-weight stream is never split.

IFM allocation units per OFM micro-block, all configurations (Vela `ethos_u85.cpp`, `SetupOfmUBlockToIfmAuTable` and
`CalcIfmAUSize`). Shapes are H x W x D as in the table above, unlike the W x H x D table of 11.3. The column is chosen by
IFM block depth x IFM bits, and the unit's depth is then multiplied by 128 / IFM bits:

| MACs | OFM micro-block | <= 128 | 129-256 | > 256 |
|------|-----------------|--------|---------|-------|
| 128 | 1x2x8, 1x1x16 | 1x2x1 | 1x1x2 | 1x1x2 |
| 256 | 2x2x8, 1x2x16 | 2x2x1 | 1x2x2 | 1x1x4 |
| 256 | 1x4x8 | 1x4x1 | 1x2x2 | 1x1x4 |
| 512 | 2x2x16 | 2x2x1 | 1x2x2 | 1x1x4 |
| 512 | 1x4x16 | 1x4x1 | 1x2x2 | 1x1x4 |
| 1024 | 2x2x32, 2x4x16 | 2x4x1 | 2x2x2 | 1x2x4 |
| 1024 | 1x4x32 | 2x4x1 | 1x4x2 | 1x2x4 |
| 2048 | 2x2x64, 4x4x16 | 4x4x1 | 2x4x2 | 2x2x4 |
| 2048 | 1x4x64 | 4x4x1 | 2x4x2 | 1x4x4 |

The 256 rows agree with the 11.3 table (which Mesa uses). No register or command carries these units; a compiler uses them to
check that a block configuration fits the IFM buffer.

### 11.9 Ethos-U55

The U55 is Arm's smallest Ethos-U. Neither mainline tree drives it: Linux has no compatible for it and Mesa no back end. This
section is written from Arm's U55 TRM (102420 issue 02, r2p0), the core driver's U55 files and Vela's U55 model; the long tables
(configurations, SHRAM rules, operation limits, performance, signals, the full register map, command list and enumerations) are
in [EthosU.U55.md](EthosU.U55.md).

Identification: `ID` = 0x10104201 (architecture 1.1.0, ML004, r2p0) and `CONFIG.product` = 0. Revisions (U55 TRM 2.5): r0p0
first release; r0p1 glitch-free Q-channel and internal reset signals, no functional change; r1p0 lower MAC power, the power
Q-channel and ECC on the internal memories; r2p0 the optional custom DMA. A driver that supports U65 can drive a U55 with the
differences below; everything not listed (control registers, reset and protection rules, interrupts, PMU registers and events,
the command encoding, feature-map formats, bias/scale records, the MLW weight format, scaling and LUT formats) is the same as on
the U65 (core-driver headers compared field by field; U55 TRM 3.1.1, 4.6, 4.7).

| Area | Ethos-U55 | Ethos-U65 |
|------|-----------|-----------|
| Configurations | 32, 64, 128 or 256 MACs; SHRAM 16, 16, 24 or 48 KiB | 256 or 512 (dual-core) MACs; 48 KiB per core |
| Addresses | 32-bit: `QBASE_HI`, `BASEP_HI[n]` reserved; every address, stride and length in the stream is 32 bits | 40-bit |
| AXI ports | M0 read and write; M1 read only (no write channels at all; it may be tied off when the system has no read-only memory); both 32-bit address, 64-bit data | M0 and M1 both have read and write channels, but the TRM also requires writes on M0 |
| `AXI_LIMITn` | at most 32 reads and 16 writes outstanding (fields 20:16 and 27:24) | 64 reads and 32 writes (21:16, 28:24) |
| Dual core | none: no `PARALLEL_MODE` register or command, no second weight or scale stream (`WEIGHT1_*`, `SCALE1_*`), no `DEBUGCORE` register | U65-512 only |
| DMA | 1D only (no `DMA0_SKIP0/1`); Vela keeps one transfer outstanding and requires source, destination and length 16-byte aligned | 1D, 2D, 3D; two outstanding in Vela's model |
| Custom DMA | optional (r2p0, `CONFIG.custom_dma`): bit 15 `custom_dma_cs` of `IFM_REGION`, `OFM_REGION`, `WEIGHT_REGION`, `SCALE_REGION`, `DMA0_SRC_REGION`, `DMA0_DST_REGION` hands that channel to it | header field only |
| User-defined commands | `NPU_SET_USER_DEFINED0..7` (CMD1 0xa0-0xa7, a 32-bit payload each) and their debug copies at 0xb80 | none |
| LUT | last 2 KiB of SHRAM; on the 16 KiB configurations only reserved while an operation uses a LUT (see below) | last 2 KiB, always reserved |
| OFM micro-block | 1x1x4 (U55-32), 1x1x8 (U55-64), 2x1x8 (U55-128), 2x2x8 (U55-256), W x H x D | 2x2x8 |
| PMU | 4 event counters, the U65 event list | 4 event counters |

Consequences for a driver and its stream generator:

1. Decide U55 against U65 from `CONFIG.product`, never from `ID.arch_major` alone.
2. Allocate every buffer and the command stream below 4 GiB; write only the lower `QBASE` and `BASEP` words; reject a stream
   offset, stride or length that does not fit in 32 bits.
3. Map every region the stream writes to memory configuration 0 or 1 (port M0); map read-only data (weights, the stream itself
   if it is in flash) to 2 or 3 only if the system wired M1 to that memory.
4. Program `AXI_LIMITn` within 31 reads and 15 writes minus one (Arm's default 0x0f1f0000).
5. Size the block configuration and SHRAM partition for the actual configuration read from `CONFIG` (`macs_per_cc`,
   `shram_size`), using the minimum block sizes and the `IFM_IB_END`/`AB_START` steps of [EthosU.U55.md](EthosU.U55.md)
   section 2. The U65 numbers of section 11.3 are those of the U55-256 (48 KiB, the same micro-block and the same granules).
6. On U55-32 and U55-64, upload the LUT again after any operation that did not use it, and use `BLOCKDEP` = 0 on the first
   operation without a LUT after one with a LUT ([EthosU.U55.md](EthosU.U55.md) section 2): these configurations let
   accumulators overwrite the LUT banks.
7. Order weights with the configuration's OFM micro-block depth (4 on U55-32, else 8; [EthosU.Formats.md](EthosU.Formats.md)
   section 2.1).
8. Emit DMA in 1D mode only and wait with `NPU_OP_DMA_WAIT 0`.
9. Leave `custom_dma_cs` 0 and the user-defined commands unused unless the integrator documents their custom DMA.
10. To count ungated cycles in the PMU, clear `CMD.clock_q_enable`: the PMU counts on the clock after the main clock gate (U55
    TRM 4.5).

## 12. Display

Not applicable.

## 13. Video and other engines

The NPU is itself the only engine. Its DMA channel (section 10.4) is part of the command stream and not a separately scheduled
engine.

## 14. Interrupts

One interrupt line, active-high level (U65 TRM appendix A.2). Sources: `NPU_OP_STOP`, `NPU_OP_IRQ`, an error that halts the NPU,
and a PMU counter overflow whose interrupt is enabled in `PMINTSET` (then `STATUS.pmu_irq_raised` is also set).

Handling order:

1. Read `STATUS`. If bit 1 (`irq_raised`) is 0, the interrupt is not from this device (return "not handled").
2. Write `CMD` = 0x00000002 (`clear_irq`). This write has `transition_to_running_state` = 0.
3. Read `STATUS` again (Linux does this in its threaded handler). If bit 2 (`bus_status`) or bit 4 (`cmd_parse_error`) is set, the
   job failed: report a fault and go to recovery (section 15.2) at once; the job's fence is not signalled by the interrupt.
4. Otherwise the current job is complete (Linux does not check `cmd_end_reached`); signal its fence and start the next job.

No interrupt mask or enable register exists for the stream interrupts: the end of every stream and every error raise the
interrupt. Linux never uses `NPU_OP_IRQ` or PMU overflow interrupts, so every interrupt it sees ends a job.

Arm's drivers (core driver `ethosu_backend_u65.c`/`_u85.c`, Arm's Linux driver) judge a job differently: it failed if `bus_status`,
`cmd_parse_error`, `ecc_fault`, U65 `wd_fault` or U85 `branch_fault` is set, or if `cmd_end_reached` is clear (the stream did not
run to its end); a failed job is followed by a soft reset. Linux mainline ignores `ecc_fault`, `branch_fault` and
`cmd_end_reached`. A new driver should treat all of them as failures. The `irq_history_mask` bits identify which `NPU_OP_STOP` or
`NPU_OP_IRQ` raised the interrupt if a stream uses distinct masks; clear them with `CMD.clear_irq_history`.

## 15. Power, clocks, thermal, reset

### 15.1 Runtime power management

- Suspend: disable and unprepare all clocks (and the power domain releases with it). No register save is needed: every register the
  driver relies on is rewritten at resume.
- Resume: enable clocks, then run the full reset sequence (7.2), including zeroing the SRAM. If the reset fails, disable the clocks
  again and fail the resume.
- Linux keeps the device resumed while a job is queued or running and autosuspends 50 ms after the last job. Consequently the SRAM
  content does not survive between jobs separated by more than 50 ms: a stream must not rely on data left in SRAM by an earlier job.
- No frequency scaling, no thermal sensors.

### 15.2 Hang detection and recovery

Linux arms a 500 ms timer for each job. When it expires:

1. Read `QREAD` (current command offset) and `STATUS.state`.
2. If the NPU is still running, poll `QREAD` every 1 ms for up to 100 ms. If it changes, the stream is making progress: re-arm the
   timer and keep waiting.
3. Otherwise (stopped without an interrupt, or no progress) log the offset and the command word at that offset, stop the job queue,
   forget the in-flight job, then power-cycle the device: suspend (clocks off) and resume (clocks on + reset sequence 7.2). Restart
   the queue. The hung job is not re-run: its completion fence is signalled with `-ECANCELED`. Jobs still queued behind it run
   normally afterwards.

A bus or parse error interrupt (section 14) does not signal the job; it triggers the same handler immediately instead of after
500 ms. Note that the handler then applies the progress test of step 2, so if the NPU still reports `STATUS.state` = 1 and `QREAD`
moves, Linux keeps waiting.

Linux does not save or re-program the PMU across this power cycle (nor across an ordinary runtime suspend): if the same perfmon
stays active, the next job runs with whatever the PMU registers hold after the reset. Every reset, hard or soft, clears all NPU
registers, the PMU included (U65 TRM 3.3.4.1, U85 overview 2.3.5), so after the reset in step 3 the PMU is disabled (`PMCR` = 0
apart from `NUM_EVENT_CNT`) and the perfmon silently stops counting; a power-domain cycle ends in the same reset. A new driver must
re-program the PMU after every reset.

### 15.3 Performance counters

To count events for a job (Linux):

1. `PMCR` = 0x1 (CNT_EN).
2. `PMCCNTR_CFG` = 0x11.
3. For each event counter i < n: `PMU_EVTYPER[i]` = event number.
4. `PMCNTENSET` = 0x80000000 | ((1 << n) - 1).
5. `PMCR` = 0x7 (CNT_EN | EVENT_CNT_RST | CYCLE_CNT_RST).

To read and stop: read `PMU_EVCNTR[i]` for each counter and the cycle counter as `PMCCNTR_LO | PMCCNTR_HI << 32`, add them to the
software totals, then `PMCNTENCLR` = the same mask and `PMCR` = 0. Linux switches counter sets only between jobs, and only reads
them while the device is powered (a perfmon stopped while suspended loses the uncollected counts).

When the counters are programmed (Linux): before each job the perfmon to use is the global one if set, else the job's own. If it
is the one already programmed nothing is written, so consecutive jobs with the same perfmon accumulate in the hardware counters
without a reset. If it differs, the old one is read and stopped (the sequence above) and the new one started; a job without a
perfmon stops the active one. `PERFMON_GET_VALUES` powers the device up, reads and stops the perfmon if it is the active one, and
returns the 64-bit software totals; the next job with that perfmon restarts it with reset counters.

## 16. Quirks and workarounds

| Condition | Behaviour / workaround | Source |
|-----------|------------------------|--------|
| First reset at probe, Linux | runs before `ID` is read, so a U65 gets the U85 `AXI_SRAM`/`AXI_EXT`/`MEM_ATTR` writes at offsets 0x40-0x54 (on a U65, 0x40 and 0x48 are `AXILIMIT0/2`, which are then set to 0 and 0xb7, plus writes to 0x50/0x54). The values are corrected at the next runtime resume, which normally happens before the first job (probe ends with a 50 ms autosuspend), but a job submitted within 50 ms of probe would run with them. Read `ID` first. | `ethosu_drv.c` |
| `PROT.active_CSL` = 0 after reset | the NPU is still secure. A `RESET` write that the APB protection rules do not permit is ignored (section 5.1), so this happens when the NPU's power-on levels (`PORSL`/`PORPL` pins) are above those of the host's access; the NPU then keeps issuing secure AXI transactions, and whether the system accepts them depends on the SoC's TrustZone set-up. Linux warns and continues; Arm's drivers fail the reset | `ethosu_drv.c`; U65 TRM 3.3.4.1; core driver |
| U85 PMU | at +0x1000 from the register base | `ethosu_drv.c` |
| PMU after reset, Linux | the active perfmon is not re-programmed after a runtime resume or a recovery reset (section 15.2); re-program the PMU after every reset | `ethosu_job.c`, `ethosu_perfmon.c` |
| Error interrupt, Linux | handled by the timeout handler, whose progress test can decide to keep waiting if the NPU still runs | `ethosu_job.c` |
| Opcodes 0x4092/0x4093 | U65 `SCALE1_BASE/LENGTH`, U85 `WEIGHT2_BASE/LENGTH` | `ethosu_device.h`, `ethosu_gem.c` |
| U65 vs U85 command ordering | Mesa sends the IFM/OFM precision after the other feature-map parameters on U65 and before them on U85. The hardware does not require either order: a parameter command only sets state that the next operation uses (U65 TRM 4.6.2); the TRM's own example streams (4.6) send the precisions last, as Mesa does on U65 | `ethosu_cmd.c`; U65 TRM |
| U65 unit pass-through pooling | if the AVERAGE 1x1 copy's scale reduces to exactly 1.0 (multiplier a power of two equal to the shift), Mesa recomputes it with the average-pool formula instead | `ethosu_cmd.c` |
| U85 average pooling | only kernels up to 8x8; larger use SUM with an explicit scale | `ethosu_lower.c` |
| Strides above 3 | not encodable for Mesa; convolutions are unrolled, pooling is rejected | `ethosu_ml.c` |
| U65 transposes | no hardware transpose; Mesa splits them into several operations | `ethosu_lower.c` |
| SRAM and region 2 | a job using SRAM cannot also bind a buffer to region 2 | `ethosu_job.c` |
| Mesa buffer sizes | U65 SHRAM size and U85 buffer sizes hard-coded for 256 MACs; the other configurations are in section 11.8 | `ethosu_ml.h`, `ethosu_sched_u85.c` |
| `QCONFIG`, Linux | never written, so it keeps its reset value 0 and the command stream is fetched through memory configuration 0, which Linux sets up for SRAM (U65 `AXI_LIMIT0`: port M0, write-back; U85 `MEM_ATTR0`: SRAM port) although the stream lives in DRAM. Arm's drivers set `QCONFIG` explicitly (default 2). Program `QCONFIG` to the configuration of the memory that holds the stream | `ethosu_drv.c`; core driver `ethosu_config_*.h` |
| Q-channel enables, Linux | Linux writes `CMD` = 1 or 2, which also writes 0 to `clock_q_enable` and `power_q_enable`, so the NPU never lets its clock or power be gated through the Q-channels; Linux gates them through runtime PM instead. Arm keeps bits 3:2 on every `CMD` write | `ethosu_job.c`; U65 TRM appendix C; core driver |
| Privilege level, Linux | Linux resets the NPU into user level (`pending_CPL` = 0), so every AXI transaction is marked unprivileged; Arm's Linux driver resets into privileged (`RESET` = 3). The level matters only to system memory protection | `ethosu_drv.c`; `ethosu_direct_npu_common.c` |
| U65 write port | the U65 TRM requires write DMA channels to use AXI port M0 (configurations 0 and 1), but Linux maps every region except 2 (OFM and DMA destinations included) to configuration 2, port M1. Arm's default layout keeps written regions on configurations 0 and 1. What the U65 does with a write to a region on M1 is not documented | U65 TRM 3.3.3; `ethosu_drv.c` |
| `NPU_OP_BRANCH`, Linux | the validator's opcode switch has no entry for 0x4100, so a stream containing a branch passes validation although the branch can make the NPU execute words the validator read as payloads or skip the checked operations. Reject 0x4100 (or validate every path) | `ethosu_gem.c` |
| Error bits, Linux | `ecc_fault`, `branch_fault` and a missing `cmd_end_reached` are not treated as failures (section 14) | `ethosu_job.c`; core driver |
| U65 NHWC tiles | only tile 0 may be used with NHWC on U65; the Linux validator bounds all four tiles for any format | U65 TRM 3.1.1; `ethosu_gem.c` |
| `AXI_LIMITn` field widths | the U65 TRM shows 8-bit outstanding-transaction fields (23:16, 31:24), Arm's header 6 and 5 bits (21:16, 28:24); the ranges are the same (0-63, 0-31), and Linux's values fit both | U65 TRM 4.2.14; core-driver header |
| Ethos-U55 under Linux | Linux decides U65 by `ID.arch_major` = 1 alone, so a U55 (also architecture 1) would be driven as a U65: `AXILIMIT0/2` get 0x1f3f00b0/0x1f3f0002, which set bits that are reserved in the U55's narrower count fields; `QBASE_HI`/`BASEP_HI` (reserved on U55) are written; the validator accepts 40-bit offsets and 2-D/3-D DMA; and every region except 2, OFM regions included, goes to configuration 2 on port M1, which on a U55 has no write channels. There is no U55 compatible in the binding, so this happens only if a device tree claims `arm,ethos-u65` for a U55. Test `CONFIG.product` | `ethosu_device.h`, `ethosu_drv.c`; U55 TRM 3.3.3, 4.2.14; `ethosu_interface_u55.h` |
| U55 LUT on 16 KiB SHRAM | on U55-32/64 the LUT banks are reserved only while an operation uses a LUT; Arm's compiler re-uploads the table after any operation without one and sets `BLOCKDEP` = 0 on that operation | U55 TRM 4.9.1; Vela `lut.py`, regor `ethos_u55.cpp` |
| U55 TRM command tables | list U65 commands (`DMA0_SKIP0/1`, `WEIGHT1_*`, `SCALE1_*`) and address-extension bits that the U55 header does not have; follow the header ([EthosU.U55.md](EthosU.U55.md) section 7) | U55 TRM 4.6.4-4.6.5; `ethosu_interface_u55.h` |
| Mesa micro-block 6 | Mesa's enumeration has a value 6 (U2X1) that Arm's enumeration does not define; Mesa never emits it | `ethosu_ml.h`; core-driver header |

## 17. Kernel-to-user interface

Linux exposes the NPU as a DRM accel device (`/dev/accel/accelN`, driver name `ethosu`, version 1.0). All ioctls are
`DRM_IOWR(DRM_COMMAND_BASE + id, struct)` with `DRM_COMMAND_BASE` = 0x40.

| id | ioctl | Structure (size) | Purpose |
|----|-------|------------------|---------|
| 0 | `DEV_QUERY` | `drm_ethosu_dev_query` (16) | read `drm_ethosu_npu_info` |
| 1 | `BO_CREATE` | `drm_ethosu_bo_create` (16) | allocate a contiguous buffer |
| 2 | `BO_WAIT` | `drm_ethosu_bo_wait` (16) | wait for all fences of a buffer |
| 3 | `BO_MMAP_OFFSET` | `drm_ethosu_bo_mmap_offset` (16) | fake offset for `mmap` |
| 4 | `CMDSTREAM_BO_CREATE` | `drm_ethosu_cmdstream_bo_create` (24) | copy in and validate a command stream |
| 5 | `SUBMIT` | `drm_ethosu_submit` (16) | queue jobs |
| 6 | `PERFMON_CREATE` | `drm_ethosu_perfmon_create` (24) | create a counter set |
| 7 | `PERFMON_DESTROY` | `drm_ethosu_perfmon_destroy` (8) | |
| 8 | `PERFMON_GET_VALUES` | `drm_ethosu_perfmon_get_values` (16) | read accumulated counts |
| 9 | `PERFMON_SET_GLOBAL` | `drm_ethosu_perfmon_set_global` (8) | attach a counter set to all jobs |

Structures (all fields little-endian, natural alignment):

| Structure | Layout |
|-----------|--------|
| `drm_ethosu_npu_info` | u32 id (the `ID` register), u32 config (the `CONFIG` register), u32 sram_size (bytes), u32 pmu_counters |
| `drm_ethosu_dev_query` | u32 type (0 = NPU_INFO; other types `EINVAL`), u32 size, u64 pointer. With pointer = 0 the size (16) is returned. Otherwise size must be at least 12 (through `sram_size`), min(size, 16) bytes are copied and any bytes beyond 16 are written as zeros |
| `drm_ethosu_bo_create` | u64 size (in, non-zero; page-rounded size out), u32 flags (bit 0 NO_MMAP; no other bits allowed), u32 handle (out). `mmap` of a NO_MMAP buffer fails with `EINVAL` |
| `drm_ethosu_bo_wait` | u32 handle, u32 pad (must be 0), s64 timeout_ns (absolute) |
| `drm_ethosu_bo_mmap_offset` | u32 handle, u32 pad (0), u64 offset (out) |
| `drm_ethosu_cmdstream_bo_create` | u32 size (bytes, non-zero), u32 flags (must be 0), u64 data (user pointer), u32 handle (out), u32 pad (0) |
| `drm_ethosu_job` | u32 cmd_bo, u32 sram_size, u32 region_bo_handles[8] (40 bytes) |
| `drm_ethosu_submit` | u64 jobs (pointer to an array of `drm_ethosu_job`), u32 job_count, u32 perfmon_id (0 = none) |
| `drm_ethosu_perfmon_create` | u32 id (out, per-file, starting at 1), u32 ncounters (in; Linux checks only that it is at most `pmu_counters`, the array limits it to 8), u16 counters[8] (event numbers, each at most 433 on U65 / 671 on U85; `EINVAL` otherwise) |
| `drm_ethosu_perfmon_destroy` | u32 id, u32 pad. Unknown id: `EINVAL`. Destroying the active or global perfmon stops it without collecting |
| `drm_ethosu_perfmon_get_values` | u32 id, u32 pad (0), u64 values_ptr (receives ncounters + 1 u64 values: the events, then the cycle count). Unknown id: `EINVAL` |
| `drm_ethosu_perfmon_set_global` | u32 flags (bit 0 CLEAR_GLOBAL; other bits `EINVAL`), u32 id (must name an existing perfmon even when clearing). Setting fails with `EBUSY` while any perfmon is active or a global one is set; clearing fails with `EINVAL` if none is set and collects the old one's counts |

Mesa's copy of the header lacks the `pad` field of `drm_ethosu_perfmon_destroy` (4 bytes instead of 8); the DRM core accepts the
shorter argument.

Command stream buffers are created by the kernel, never mapped to userspace (they always carry NO_MMAP) and validated while being
copied. The validator walks the stream with all state initialised to "unset" and:

- rejects a CMD1 that runs past the end, an `NPU_OP_STOP` that is not the last command, a stream without a final `NPU_OP_STOP`, and
  `NPU_OP_RESIZE`;
- at each operation rejects (`EINVAL`) an unset region, an unset tile base, an unset `KERNEL_STRIDE` (for operations that read
  the IFM), an unset weight or scale base or length where they are used, a negative IFM extent, U85 storage mode 3 on a map that is
  read, and any arithmetic overflow; other unset fields count as all-ones and so produce sizes that the submit-time buffer check
  rejects. It computes the highest byte each operation touches in each region as the address of the last element plus 1:
  the IFM extent from the OFM size, kernel, stride and padding (`ifm_w = ofm_w_m1*stride_x + kernel_w_m1 - pad_l - pad_r`, same
  for height, with the strides decoded from `KERNEL_STRIDE` bits 0/6 and 1/9), IFM2, OFM, weights (`base + length`) and scales
  (`base + length`, only when `OFM_PRECISION` bit 8 is 0); chained (U85) feature maps are ignored. Operations: CONV/DEPTHWISE read
  IFM, weights (unless `weights_ifm2`, then IFM2) and scales; POOL reads IFM unless mode 4 and scales; ELEMENTWISE reads IFM unless
  `IFM_BROADCAST` = 8, and IFM2 unless the second operand is a scalar (U65: `IFM2_BROADCAST` bit 7; U85: `IFM2_BROADCAST` = 8) or
  the mode is 5, 6, 7 or 0x24.
- for `NPU_OP_DMA_START` bounds each end as `offset + L`, where L starts as `DMA0_LEN`; in 2D and 3D mode
  `L = (L + stride0) * SIZE0`, and in 3D mode then `L = (L + stride1) * SIZE1` (the source uses the source strides, the
  destination the destination strides; the mode comes from `DMA0_SRC_REGION`). A negative stride larger in magnitude than L is
  rejected.
- records which regions are written (OFM and DMA destination regions).

Limits of that validator worth knowing when designing ours: it bounds only weight stream 0 and scale stream 0 (`WEIGHT1..3_*` and
the U65 `SCALE1_*` are tracked but never checked); for a matmul (`NPU_OP_CONV 1`) it sizes IFM2 from the IFM depth and OFM depth
rather than from a full shape; elementwise inputs are sized from the OFM shape with each broadcast axis (bits 0-2 of the operand's
broadcast register) collapsed to 1; DMA strides are sign-extended from 40 bits; a DMA endpoint with `internal` = 1 is not bounded;
and the region number of every feature map, weight and scale command is masked to 3 bits. Trailing bytes after the last whole
32-bit word are ignored (the loop runs over `size / 4` words).

At submit, for each job:

- `sram_size` must not exceed the device's SRAM; region 2 must have no buffer if `sram_size` > 0.
- For every region: a region with a non-zero computed size needs a buffer (except region 2 when it fits in `sram_size`); a region
  with a buffer must be used by the stream; the buffer must not itself be a command stream; the buffer must be at least the computed
  size (`EOVERFLOW` otherwise).
- Implicit synchronisation: the job waits for the buffers' existing fences (exclusive for written regions) and attaches its own
  fence as a write fence to the written regions.
- Jobs from one file run in order on one queue; across files they are scheduled with normal priority, one at a time on the device.
- Error codes: `cmd_bo` or a region handle that does not exist: `ENOENT`; `cmd_bo` that is not a command-stream buffer, a command
  stream buffer bound to a region, a handle for a region the stream does not use, `sram_size` larger than the device SRAM, or a
  region 2 size larger than `sram_size` with no buffer: `EINVAL`; a buffer smaller than the computed region size: `EOVERFLOW`.
  An unknown `perfmon_id` is silently ignored (the job runs without counters).
- Jobs of one `SUBMIT` call are validated and queued one after the other; if job k fails, jobs 0..k-1 stay queued and the call
  returns the error.

Neither tree has a U55 interface: Linux would accept a U55 only if a device tree named it `arm,ethos-u65` (section 16), and then
report its `ID` and `CONFIG` unchanged through `DEV_QUERY`, so user space could still tell it apart by `CONFIG.product` = 0.

Mesa's use: one job per inference, region 0 = coefficient buffer, region 1 = IO buffer, region 2 = SRAM (`sram_size` = all of it)
unless disabled; outputs are read back after `BO_WAIT` on the IO buffer. Mesa identifies the device to its offline compiler as
`ethosu-<65|85>-256-<sram bytes>`.

## 18. Implementation checklist

1. **Probe**: map registers, enable `core`/`apb` clocks and the power domain, read `ID`/`CONFIG`, decide U65/U85 from
   `ID.arch_major` (or `CONFIG.product`), print the decoded version. Test: `ID` = 0x10066001 (U65 r0p0) on i.MX93, `CONFIG` =
   0x10003008 (256 MACs, 48 KiB SHRAM); on Corstone-1000/A320 `ID` arch 2.0.0 and `CONFIG.product` = 2.
2. **Reset**: read `ID` first, then implement 7.2 with the 1 s poll; check both `PROT` bits against the requested levels; program
   `QCONFIG`, `REGIONCFG`, the AXI/memory attributes and (U85) `POWER_CTRL`. Test: reset completes, `STATUS` = 0, `CMD` reads its
   written Q-channel bits, the [EthosU.Registers.md](EthosU.Registers.md) reset values read back.
3. **Memory**: physically contiguous, 40-bit buffers; SRAM pool from the device tree (zero it). Test: allocate, CPU write/read.
4. **Minimal stream**: a stream with just `NPU_OP_STOP` (word 0xffff0000). Program `QBASE`, `QSIZE` = 4, `CMD` = 1. Test: an
   interrupt with `irq_raised`, `cmd_end_reached` and `irq_history_mask` = 0xffff and no error bits; `CMD` = 2 clears it and
   `CMD.clear_irq_history` clears the mask.
5. **DMA**: copy a buffer from region 0 to region 1 with `DMA0_*` and `NPU_OP_DMA_START`, then `NPU_OP_DMA_WAIT 0`, `NPU_OP_STOP`.
   Test: byte-exact copy; also into region 2 (SRAM); 2D and 3D strided copies; alignment as in 9.2.
6. **Elementwise ADD** of two int8 NHWC maps with unit scales (11.4), then pooling 1x1 copy, then MAX pooling. Compare against a
   CPU reference; repeat with each `OFM_SCALE` rounding mode against [EthosU.Formats.md](EthosU.Formats.md) section 5.4.
7. **Convolution**: generate bias/scale records and a weight stream ([EthosU.Formats.md](EthosU.Formats.md)), block configuration
   and (U65) SHRAM layout within the 4.9 rules of 11.2-11.3; compare 1x1, 3x3, strided, depthwise cases with a reference.
8. **LUT activations** (8-bit and, if needed, 16-bit piecewise tables), **NHCWB16**, **BLOCKDEP > 0** and waits for chains of
   operations; verify against single-step execution (`BLOCKDEP` 0 and a `KERNEL_WAIT 0` after every operation).
9. **Interrupt and recovery**: provoke a parse error (an invalid opcode) and a bus error (region base pointing to an unmapped
   address); verify `STATUS` bits including `faulting_interface`/`faulting_channel`, treat `ecc_fault`, `branch_fault` and a missing
   `cmd_end_reached` as failures, recover by soft reset, and test the 500 ms timeout with a long stream.
10. **PMU**: cycles and event counters around a job; re-program after every reset; check the 48-bit cycle counter.
11. **Validation**: implement the command-stream bounds check of section 17 before letting untrusted callers submit streams, and
    reject what it cannot follow (`NPU_OP_BRANCH`, `NPU_OP_RESIZE` unless bounded, unknown opcodes).
12. **Other configurations** (optional): U65-512 dual-core and U85-128..2048 per section 11.8; U85 resize, branch, indexed DMA and
    fast/sparse weights per sections 10.3-10.4.
13. **Ethos-U55** (optional): detect it by `CONFIG.product` = 0, then apply section 11.9: 32-bit buffers, written regions on port
    M0, `AXI_LIMITn` = 0x0f1f0000, per-configuration SHRAM layout ([EthosU.U55.md](EthosU.U55.md) section 2), 1D DMA only.
    Test: `ID` = 0x10104201; `CONFIG` matches one of the four configurations; steps 4-10 above pass on it, including a LUT
    operation followed by a non-LUT operation and another LUT operation on a U55-32 or U55-64.

## 19. Open gaps

Every gap below is classified. Only the first group needs a run on hardware to settle; the rest either have no public source or
are not needed by a driver.

Needs a hardware test (the documented or driver-derived behaviour is recorded in this document; only a run can confirm it):

- **TILE3X1 storage (U85).** The only description is the Linux validator's bound computation (section 9.3): `HEIGHT1_M1` read as
  a row index counted from the top of the whole map. Searched: Arm's register definitions (name only), Vela (Python and C++ back
  ends, never emitted), the Arm core driver and Linux driver stack (enumeration only), the U85 overview issues 02 and 03 ("tiles
  can be used", no layout), Mesa (unused). A driver can avoid it: Mesa and Vela never emit it. Experiment: on a U85, write an OFM
  with TILE3X1 and distinct `BASE0..2`, sweep `HEIGHT0_M1`/`HEIGHT1_M1`, and see which rows land in which tile.
- **U85 16-bit LUT arithmetic.** Vela's model (s16 -> s32 = base x 128 + slope x fraction; s16 -> s16 = that value / 128, rounded
  half up) is in [EthosU.Formats.md](EthosU.Formats.md) section 6.1; the U85 overview gives the table format but not the
  arithmetic or its rounding. Experiment: load a known table, sweep all 65536 inputs in both modes and compare.
- **`QCONFIG` = 0 under Linux.** Linux never writes it, so command streams in DRAM are fetched with the SRAM memory configuration
  (section 16). Documented by the U65 TRM 4.2.8 and Arm's drivers; whether the fetch is merely slower or wrong (U65: write-back
  attributes on port M0 for a DRAM address) must be checked on an i.MX93 by comparing a run with `QCONFIG` = 0 and = 2.
- **U65 write port.** The U65 TRM (3.3.3) requires write channels to use port M0; Linux maps OFM regions to configuration 2 (M1).
  Check on an i.MX93 whether OFM writes still arrive (and through which port, using the AXI PMU events 0x84/0x184).
- **Q-channel enables cleared by Linux.** Documented (U65 TRM appendix C); check that the NPU still idles correctly with both
  enables 0 and that runtime PM's clock gating alone is enough.
- **User privilege level under Linux.** Linux resets into `pending_CPL` = 0; Arm's drivers use privileged. Check on each SoC that
  its bus firewall accepts unprivileged NPU transactions.
- **First reset at probe with ID = 0 (Linux).** Documented in 7.1 and 16; check on an i.MX93 what a job submitted within 50 ms of
  probe does with `AXILIMIT0/2` = 0 and 0xb7.
- **U55 port M1 and written regions.** The U55 TRM (3.3.3, appendix A) gives M1 no write channels, so section 11.9 requires
  written regions on configurations 0 and 1. What the NPU does when a stream writes through a region mapped to configuration 2 or
  3 (bus error, silent drop, or a fall-back to M0) is not documented. Experiment: on any U55 board, map the OFM region to
  configuration 2 and watch `STATUS.bus_status`, `faulting_interface` and the output buffer.
- **U55 LUT overwrite on 16 KiB SHRAM.** Documented by the U55 TRM 4.9.1 (`t` = 0 without a LUT) and followed by Vela, which
  re-uploads the table; that an operation without a LUT really corrupts the table is unconfirmed. Experiment: on a U55-32 or
  U55-64, run LUT, non-LUT (with accumulators reaching the last 2 KiB), LUT again without re-uploading, and compare.
- **Everything else.** Nothing in this document has been checked on real hardware; the register values come from Arm's
  definitions and documents and the two drivers.

No public source:

- **U85 `NPU_OP_RESIZE` exact arithmetic.** The parameters and the values Vela writes are known (section 10.3), and Vela programs
  the output scale as shift 16 plus the operation's shift, but how the bilinear weights are formed and rounded is not documented.
  Searched: Arm's definitions, Vela, the U85 overview issues 02 and 03 (no resize section). Linux rejects the operation and Mesa
  does not use it. Experiment: run resizes with known inputs on a U85 and compare with Vela's reference output.
- **U85 indexed DMA limits.** What happens with an index above `DMA0_IDX_MAX` and whether negative indices are allowed. Searched:
  Arm's definitions, Vela (only valid indices), both U85 overview issues. A driver that keeps every index within `DMA0_IDX_MAX`
  does not depend on it. Experiment: gather with an out-of-range index and watch `STATUS` and the destination.
- **U55 custom DMA interface.** What the custom DMA receives when `custom_dma_cs` = 1 (the region, addresses and lengths of the
  channel, and how completion is signalled back) is not public: the U55 TRM (2.5, 3.3.3) only says that an integrator may attach
  one to up to four channels; integration is the subject of the configuration and integration manual (101887), which the TRM
  lists as confidential and available only to licensees. The core
  driver only compares `CONFIG.custom_dma` with the network's; Vela (both back ends) never sets the bit or `custom_dma_cs`.
  A web search for the U55 custom DMA interface found nothing beyond the TRM and the core driver. Searched: the U55 TRM issue 02, the core driver, Vela (both back ends), Arm's Linux
  driver stack. A driver for a system without a custom DMA (`CONFIG.custom_dma` = 0) does not need it; on one with it, the
  integrator's documentation is the only source.
- **U55 `USER_DEFINED` registers.** `NPU_SET_USER_DEFINED0..7` and their debug copies at 0xb80 appear only in Arm's U55 header,
  which reserves 16 words for the 8 values without saying whether each takes one word or two, nor what reads them. Searched: the
  U55 TRM issue 02 (absent), the core driver, Vela (never emitted). Experiment: write distinct values with the eight commands and
  read 0xb80-0xbbf through the APB.

Not needed by a driver (hardware internals; a driver works without them):

- **`ID.version_status`.** The U65 TRM (4.2.1) and Arm's headers say only "product version, implementation defined" (default 1);
  the U55 TRM (table 4-3) names 0 = beta, 1 = early access, 2 = released, values it says hold for one implementation only. No
  driver, Arm's included, looks at it; only the architecture fields decide compatibility (section 1.3).
- **U85 `POWER_CTRL.mac_step_cycles` and `PMCLUT`.** The field names say MAC power ramp-up/ramp-down control and a PMU lookup
  table for event counter 0; units and effect are not described anywhere. Arm's drivers write `POWER_CTRL` = 0 (a build-time
  setting, default 0) and never write `PMCLUT`; a driver should do the same.

