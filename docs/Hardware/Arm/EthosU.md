# Arm Ethos-U65 and Ethos-U85 NPUs

This document describes the Arm Ethos-U65 and Ethos-U85 neural processing units as they are driven by the Linux `ethosu` accel
driver (`drivers/accel/ethosu`) and the Mesa `ethosu` Gallium/Teflon driver (`src/gallium/drivers/ethosu`). An Ethos-U is a
fixed-function inference engine for 8- and 16-bit quantised networks: it has no instruction set, no MMU and no firmware. The host
writes a few control registers (command-stream base and size, eight region base pointers, AXI and memory attributes) and starts the
unit; the NPU then fetches and executes a linear **command stream** of 32- and 64-bit commands that set up feature maps, weights and
scales and launch convolution, depthwise, pooling, elementwise and DMA operations. Completion and errors are reported through one
interrupt.

Companion files:

- [EthosU.Commands.md](EthosU.Commands.md): every command-stream opcode (CMD0 and CMD1) with its parameter bit fields, generated
  from the Mesa register database and the Linux opcode list.
- [EthosU.Formats.md](EthosU.Formats.md): the data formats the NPU reads from memory: bias/scale records, the weight ordering, the
  compressed weight bitstream (MLW), the U85 fast-weight format, lookup tables, and the scale quantisation formulas.

There is no shared Arm NPU document; the Mali GPU documents ([MaliValhallCsf.md](MaliValhallCsf.md) and the others) cover an
unrelated device. The other NPUs in this collection, [../Vivante/VipNpu.md](../Vivante/VipNpu.md) and
[../Rockchip/RknnNpu.md](../Rockchip/RknnNpu.md), are driven through a similar accel-style interface and may be useful for
comparison.

## 1. Scope and identification

### 1.1 Devices covered

| Device | Architecture (ID.arch_major) | Configuration in the sources | Where it is found in the sources |
|--------|------------------------------|------------------------------|----------------------------------|
| Ethos-U65 | 1 | 256 MACs/cycle, 48 KiB internal SHRAM (48 banks of 1 KiB), external SRAM on a separate AXI port | NXP i.MX93 (`fsl,imx93-npu`) |
| Ethos-U85 | not 1 (2 expected, unverified) | 256 MACs/cycle, 16 KiB IFM buffer, 16 KiB accumulator buffer, 1.5 KiB coefficient buffer, 2 KiB output buffer | Arm Corstone-1000 with Cortex-A320 (`arm,corstone1000-ethos-u85`) |

The drivers decide U65 versus U85 only from the ID register: architecture major version 1 means U65, anything else is treated as
U85. The Ethos-U55 (also architecture 1) is not supported by Linux and is not covered. Other MAC configurations (U65-512,
U85-128/512/1024/2048) are reported by the CONFIG register but both Mesa schedulers hard-code the 256-MAC buffer sizes (Mesa only
accepts "256" in its offline device string); see section 16 and Open gaps.

### 1.2 Device-tree compatibles

| Compatible list | Device |
|-----------------|--------|
| `"fsl,imx93-npu", "arm,ethos-u65"` | Ethos-U65 in i.MX93 |
| `"arm,corstone1000-ethos-u85", "arm,ethos-u85"` | Ethos-U85 in Corstone-1000/A320 |

The driver binds the generic `arm,ethos-u65` and `arm,ethos-u85`; the SoC compatible carries no extra behaviour. Binding:
`Documentation/devicetree/bindings/npu/arm,ethos.yaml`. Properties: `reg` (one MMIO region), `interrupts` (one), `clocks` (two:
`core`, `apb`), optional `power-domains` (one), optional `sram` (phandle to an `mmio-sram` node that the NPU uses as its fast
scratch memory).

### 1.3 Identification registers

`ID` (offset 0x000, read-only):

| Bits | Field | Meaning |
|------|-------|---------|
| 31:28 | arch_major | architecture major version; 1 = U65 (and U55), other = U85 |
| 27:20 | arch_minor | architecture minor version |
| 19:16 | arch_patch | architecture patch level |
| 15:12 | product_major | product number (values not in the sources, unverified) |
| 11:8 | version_major | hardware revision "rN" |
| 7:4 | version_minor | hardware revision "pN" |
| 3:0 | version_status | status (meaning unverified) |

The Linux uAPI decode macro for the minor version takes bits 11:4 (`(x >> 4) & 0xff`), which overlaps `version_major`; the kernel's
own mask is bits 7:4. Use bits 7:4.

`CONFIG` (offset 0x028, read-only):

| Bits | Field | Meaning |
|------|-------|---------|
| 3:0 | macs_per_cc | log2 of the number of MACs per clock: MACs = 1 << value (8 = 256) |
| 7:4 | cmd_stream_version | command stream format version |
| 31:8 | - | not decoded by either driver (unverified) |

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
- **DMA engine.** One channel (DMA0) copies between regions or into internal memory (the LUT), in 1D, 2D or 3D patterns. It runs
  concurrently with the compute pipeline; the stream orders the two with `NPU_OP_DMA_WAIT` and `NPU_OP_KERNEL_WAIT`.
- **Pipelining.** Successive compute operations overlap at block granularity; `NPU_SET_BLOCKDEP` says how many output blocks of the
  previous operation the next one may run ahead of (section 10.6).
- **U85 chaining.** A U85 can pass a feature map from one operation to the next through an internal chain buffer instead of memory
  (activation storage "chained"; the region field then carries a chain id).
- **PMU.** A cycle counter and up to 8 configurable event counters (count read from `PMCR`).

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

## 5. Register reference

All registers are 32 bits wide and accessed with 32-bit loads and stores. Offsets are from the MMIO base. "Linux" in the Access
column records what the Linux driver does; reset values are not in the sources.

### 5.1 Control registers (both devices)

| Offset | Name | Access | Description |
|--------|------|--------|-------------|
| 0x000 | `ID` | RO | identification, section 1.3 |
| 0x004 | `STATUS` | RO | state and error bits, below |
| 0x008 | `CMD` | WO (Linux) | command bits, below |
| 0x00c | `RESET` | WO (Linux) | soft reset request with the security/privilege level to reset into |
| 0x010 | `QBASE` | RW | command stream base, physical address bits 31:0 |
| 0x014 | `QBASE_HI` | RW | command stream base, bits 63:32 (40-bit device: bits 39:32 used) |
| 0x018 | `QREAD` | RO | byte offset of the command currently being read, relative to `QBASE` |
| 0x01c | `QCONFIG` | RW | command stream fetch configuration; never written by Linux (fields unverified) |
| 0x020 | `QSIZE` | RW | command stream length in bytes |
| 0x024 | `PROT` | RO | current protection levels, below |
| 0x028 | `CONFIG` | RO | hardware configuration, section 1.3 |
| 0x03c | `REGIONCFG` | RW | per-region memory configuration select, below |
| 0x080 + 8n | `BASEP[n]` (n = 0..7) | RW | region n base, physical address bits 31:0 |
| 0x084 + 8n | `BASEP_HI[n]` | RW | region n base, bits 63:32 |

`STATUS` (0x004):

| Bit | Name | Meaning |
|-----|------|---------|
| 0 | state | 1 = running (executing a command stream), 0 = stopped |
| 1 | irq_raised | interrupt pending; cleared by `CMD.clear_irq` |
| 2 | bus_status | AXI bus error occurred |
| 3 | reset_status | 1 while a reset is in progress |
| 4 | cmd_parse_error | the parser hit an invalid command |
| 5 | cmd_end_reached | the end of the command stream was reached |
| 31:6 | - | not decoded by the drivers (unverified) |

`CMD` (0x008):

| Bit | Name | Meaning |
|-----|------|---------|
| 0 | transition_to_running_state | start executing the stream at `QBASE` |
| 1 | clear_irq | acknowledge the interrupt |
| others | - | not used by the drivers (unverified) |

`RESET` (0x00c):

| Bit | Name | Meaning |
|-----|------|---------|
| 0 | pending_CPL | privilege level after reset (Linux writes 0) |
| 1 | pending_CSL | security level after reset; 1 = non-secure (Linux writes 1) |

Writing `RESET` starts a soft reset; `STATUS.reset_status` is set until it completes.

`PROT` (0x024): bit 1 `active_CSL` = 1 when the NPU runs at the non-secure level. Bit 0 is presumably `active_CPL` (unverified).

`REGIONCFG` (0x03c): two bits per region; bits [2n+1:2n] select which of the four memory configurations (U65: `AXILIMITm`; U85:
`MEM_ATTRm`) region n uses.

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

The sources give only these raw values and their purpose (SRAM versus DRAM). The bit fields inside `AXILIMITn`, `MEM_ATTRn`,
`AXI_SRAM` and `AXI_EXT` (burst length, outstanding transaction limits, memory type, which AXI port) are not described in the
sources (unverified); write the values above verbatim.

### 5.3 PMU registers

`P` is the PMU block base: the MMIO base on U65, MMIO base + 0x1000 on U85.

| Offset from P | Name | Description |
|---------------|------|-------------|
| 0x180 | `PMCR` | control, below |
| 0x184 | `PMCNTENSET` | write 1s to enable counters: bit 31 = cycle counter, bit i = event counter i |
| 0x188 | `PMCNTENCLR` | write 1s to disable counters (same bit layout) |
| 0x1a0 | `PMCCNTR_LO` | cycle counter bits 31:0 |
| 0x1a4 | `PMCCNTR_HI` | cycle counter bits 63:32 (width of the counter unverified) |
| 0x1a8 | `PMCCNTR_CFG` | cycle counter event configuration; Linux writes event 0x11 |
| 0x300 + 4i | `PMU_EVCNTR[i]` | event counter i (32-bit) |
| 0x380 + 4i | `PMU_EVTYPER[i]` | event number counted by counter i |

`PMCR`:

| Bits | Name | Meaning |
|------|------|---------|
| 0 | CNT_EN | enable counting |
| 1 | EVENT_CNT_RST | reset all event counters (write 1) |
| 2 | CYCLE_CNT_RST | reset the cycle counter (write 1) |
| 15:11 | NUM_EVENT_CNT | number of event counters implemented (RO) |

Event numbers: 0 = none, 0x11 = cycles, 0x20 (32) = NPU idle, 35 = NPU active (the last from Mesa). The highest valid event number
is 433 on U65 and 671 on U85 (Linux rejects larger numbers); the rest of the event list is not in the sources.

### 5.4 Command-stream parameter registers

The command stream's `NPU_SET_*` commands write internal parameter registers that are not memory-mapped. They are listed in
[EthosU.Commands.md](EthosU.Commands.md) and explained in section 10.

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

The reset leaves `STATUS.state` = 0 (stopped). No interrupt mask register is programmed; the interrupt is raised at the end of a
stream (or on error).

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
  and places intermediate feature maps at 16-byte aligned offsets. Alignment requirements of the hardware itself are not stated in
  the sources (unverified); 16-byte alignment of every base address is the safe rule.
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

- Storage TILE2X2 (U65 always; U85 storage 0): the map is cut into two columns at `x = WIDTH0_M1+1`. The left column is split at
  `y = HEIGHT0_M1+1` into tile 0 (top) and tile 2 (bottom); the right column is split at `y = HEIGHT1_M1+1` into tile 1 (top) and
  tile 3 (bottom). For a point (x, y): if `x > WIDTH0_M1`, subtract `WIDTH0_M1+1` from x and select tile 1, else tile 0; then if y
  is greater than the selected top tile's `HEIGHTn_M1` (`HEIGHT0_M1` for tile 0, `HEIGHT1_M1` for tile 1), subtract that height + 1
  from y and add 2 to the tile number. The address is computed from that tile's base with the same strides.
- Storage TILE3X1 (U85 storage 1): three tiles stacked vertically. The only source is the Linux validator's bound computation,
  which reads it as: a row y with `y > HEIGHT1_M1` lies in tile 2 at row `y - (HEIGHT1_M1+1)`; otherwise a row with
  `y > HEIGHT0_M1` lies in tile 1 at row `y - (HEIGHT0_M1+1)`; otherwise in tile 0. That treats `HEIGHT1_M1` as a row index
  counted from the top of the whole map, not as the height of tile 1; whether the hardware agrees is unverified (Mesa never uses
  TILE3X1).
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
   word); the hardware's alignment requirement for `QBASE` is not stated (unverified; 4-byte alignment is the minimum since the
   stream is made of 32-bit words).
5. Barrier, then write `CMD` = 0x00000001 (`transition_to_running_state`).
6. Wait for the interrupt (section 14). Linux allows 500 ms per job before its timeout handler runs (section 15).

Linux does not touch the PMU between jobs except when a perfmon is attached (section 15.3), and does not re-reset between jobs.

### 10.2 Command encoding

The stream is a sequence of little-endian 32-bit words. Each command starts with a header word:

| Bits | Field |
|------|-------|
| 13:0 | opcode (operations 0x000-0x013, parameters 0x100-0x1ff; all known opcodes fit in bits 9:0) |
| 14 | payload flag: 0 = CMD0 (no payload), 1 = CMD1 (one 32-bit payload word follows) |
| 15 | 0 in every command the drivers emit or accept |
| 31:16 | 16-bit parameter |

Both drivers treat the low half-word as a 16-bit command code and test bit 14 (0x4000) to decide whether a payload word follows:
CMD0 codes are 0x0000-0x01ff, CMD1 codes are 0x4000-0x41ff. The register database calls the header field `payload_size` (two bits,
which would make bit 15 part of it); larger payloads are never used (unverified).

- **CMD0**: `word = code | (param << 16)`.
- **CMD1**: `word0 = code | (param << 16)`, `word1 = payload`. For address, stride and length commands the payload is bits 31:0
  of a 40-bit value and `param` bits 7:0 hold bits 39:32 (the full value is `((word0 >> 16) & 0xff) << 32 | word1`); the upper 8
  bits of `param` are 0. (The 40-bit reading is the Linux validator's; Mesa always writes `param` = 0 for these commands, so it
  only ever uses 32-bit offsets.) For the scale commands (`OFM_SCALE`, `OPA_SCALE`, `OPB_SCALE`) `param` holds shift/rounding fields and the
  payload holds the 32-bit multiplier. For `NPU_SET_OP_SCALAR` the payload is a 32-bit scalar. Length commands
  (`WEIGHT_LENGTH`, `SCALE_LENGTH`, `DMA0_LEN`) carry a byte count.
- The stream must end with `NPU_OP_STOP` (Mesa uses parameter 0xffff). Linux rejects a stream whose last command is not
  `NPU_OP_STOP`, a stream with `NPU_OP_STOP` anywhere else, a stream that ends inside a CMD1, and any `NPU_OP_RESIZE`
  (a U85-only operation that the Linux validator does not handle yet, so it is rejected on both devices).
- Parameters are sticky: the values set by earlier commands stay in force for later operations. A command that rewrites a parameter
  with its current value is legal and simply redundant.

### 10.3 Operation commands

| Code | Command | Parameter | Effect |
|------|---------|-----------|--------|
| 0x000 | `NPU_OP_STOP` | mask (Mesa: 0xffff; meaning unverified) | end of stream; raises the interrupt |
| 0x001 | `NPU_OP_IRQ` | mask | raise an interrupt mid-stream (not used by Mesa; semantics unverified) |
| 0x002 | `NPU_OP_CONV` | bit 0 `weights_ifm2`: 1 = take the weights from IFM2 (matrix multiply, U85) | convolution / fully connected |
| 0x003 | `NPU_OP_DEPTHWISE` | 0 | depthwise convolution |
| 0x005 | `NPU_OP_POOL` | pooling mode (table below) | pooling, also used for copies, resampling and reductions |
| 0x006 | `NPU_OP_ELEMENTWISE` | elementwise mode (table below) | elementwise operation of IFM and IFM2 (or a scalar) |
| 0x007 | `NPU_OP_RESIZE` | unknown | U85 resize; not used by Mesa and rejected by Linux (unverified) |
| 0x010 | `NPU_OP_DMA_START` | channel/mode (Mesa: 0) | start a DMA0 transfer with the current DMA0 parameters |
| 0x011 | `NPU_OP_DMA_WAIT` | n | wait until at most n DMA transfers are still outstanding |
| 0x012 | `NPU_OP_KERNEL_WAIT` | n | wait until at most n compute operations are still outstanding |
| 0x013 | `NPU_OP_PMU_MASK` | mask | PMU event masking (not used; unverified) |

The wait semantics ("at most n still outstanding") are derived from how Mesa computes n: n is the number of operations issued after
the conflicting one, which may stay in flight (section 10.6). The register database marks the `DMA_WAIT` parameter as reserved, but
Mesa writes the count there.

Pooling modes (`NPU_OP_POOL` parameter):

| Value | Mode | Notes |
|-------|------|-------|
| 0 | MAX | |
| 1 | AVERAGE | Mesa uses it on U85 only for kernels up to 8x8; larger kernels use SUM |
| 2 | REDUCE_SUM | sum across channels (OFM depth may differ from IFM depth) |
| 3 | SUM | |
| 4 | NONE | no IFM is read (Linux treats mode 4 as "IFM unused") |
| 5 | MIN | |
| 6 | ARGMAX_X | U85 |
| 7 | ARGMAX_Y | U85 |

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
| 0x08 | SHR | IFM, IFM2 |
| 0x09 | SHL | IFM, IFM2 |
| 0x0a | LSR | U85 (unverified beyond the enumeration) |
| 0x0b | DIV | U85 (unverified beyond the enumeration) |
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
on U65 as well. Modes 0x05, 0x06, 0x07 and 0x24 read no IFM2 (Linux uses exactly this list). Whether IFM is read is decided by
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
- `IFM_PAD_TOP/LEFT/RIGHT/BOTTOM`: implicit zero-point padding around the IFM. Linux takes top and left as 7-bit values and right
  and bottom as 8-bit values.
- `IFM_UPSCALE` (0x107): 0 = none, 1 = nearest (each IFM element repeated 2x2), 2 = zeros (zero insertion), for transposed
  convolutions and resizes.

`IFM_PRECISION` (0x105) / `IFM2_PRECISION` (0x185):

| Bits | Field | Values |
|------|-------|--------|
| 0 | activation (signedness) | 0 = unsigned, 1 = signed |
| 3:2 | precision | 0 = 8-bit, 1 = 16-bit, 2 = 32-bit |
| 7:6 | format | 0 = NHWC, 1 = NHCWB16 |
| 9:8 | scale_mode (IFM, U65) | which operand the elementwise input rescale applies to: 0 = none, 1 = operand A (IFM), 2 = operand B (IFM2) |
| 15:14 | U65: round_mode field of the database (Mesa leaves 0); U85: activation storage | U85 storage: 0 = TILE2X2, 1 = TILE3X1, 2 = CHAINED, 3 = none/scalar |

`OFM_PRECISION` (0x114):

| Bits | Field | Values |
|------|-------|--------|
| 0 | activation | 0 = unsigned, 1 = signed |
| 2:1 | precision | 0 = 8-bit, 1 = 16-bit, 2 = 32-bit |
| 7:6 | format | 0 = NHWC, 1 = NHCWB16 |
| 8 | scale_mode | 0 = per-channel scales from the scale buffer (`SCALE_BASE`), 1 = one global scale from `NPU_SET_OFM_SCALE`. Mesa: 1 for matmul and for pooling/elementwise unless the operation carries per-channel scales; 0 for convolutions |
| 13:11 | transpose (U85) | 0 = HWC (none), 1 = WHC (swap H and W), 2 = HCW (swap W and C), 7 = CWH (swap H and C); other values unverified |
| 15:14 | U65: round_mode; U85: activation storage | U65 rounding: 0 = double rounding (TFLite), 1 = truncate, 2 = natural; U85 storage as for the IFM |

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
| 5 | unused by the drivers (unverified) |
| 6 | (stride_x - 1) bit 1 |
| 9 | (stride_y - 1) bit 1 |

  The encoding admits strides 1-4; Mesa never emits a stride above 3 and states that larger values have no valid encoding (convolutions
  with larger strides are unrolled into several operations).

- `PARALLEL_MODE` (0x123, U65): 0 = single core. Mesa writes it once at the start of the stream.

Weights and scales:

- `WEIGHT_REGION`, `WEIGHT_BASE`, `WEIGHT_LENGTH`: the encoded weight stream (byte length). On U85 `WEIGHT1..3_BASE/LENGTH`
  (0x4090-0x4095) give further weight streams (one per weight decoder; Mesa uses only stream 0).
- `SCALE_REGION`, `SCALE_BASE`, `SCALE_LENGTH`: bias/scale records, one per output channel. On U65 `SCALE1_BASE/LENGTH`
  (0x4092/0x4093) give a second scale stream; on U85 the same codes mean `WEIGHT2_BASE/LENGTH`.
- `WEIGHT_FORMAT` (0x12e, U85): bit 0 `format` (Mesa writes 0; 1 presumably selects the fast-weight format, unverified), bit 4
  `sparsity`: 1 = the weights are 2:4 structured-sparse.

Scaling and activation:

- `NPU_SET_OFM_SCALE` (CMD1 0x4024): payload = 32-bit multiplier; `param` bits 5:0 = right shift, 10:6 = `dbl_rnd`, 15:13 =
  rounding mode (Mesa sets 1 on U85 when the operation asks for natural rounding, and sets 1 for SUM pooling on both devices;
  other values unverified). Per pooling mode Mesa writes: MAX/MIN multiplier 1, shift 0; ARGMAX (U85) multiplier 1, shift 16;
  AVERAGE/SUM/REDUCE_SUM and copies the computed scale ([EthosU.Formats.md](EthosU.Formats.md) section 5.2). Used when
  `OFM_PRECISION.scale_mode` = 1 (pooling, elementwise, matmul) and by U85 convolutions (Mesa always sends the first channel's scale
  for U85 convolutions, although they use the per-channel records).
- `NPU_SET_OPA_SCALE`, `NPU_SET_OPB_SCALE` (0x4025, 0x4026): input rescale for elementwise ADD/SUB: payload = multiplier,
  `param` 5:0 = shift, 10:6 = `dbl_rnd` (U85: the input shift, 20 for 8-bit, 15 for 16-bit), bit 13 = rounding.
- `NPU_SET_OP_SCALAR` (0x4027, U85): 32-bit scalar operand. U65 uses the CMD0 `NPU_SET_IFM2_SCALAR` (0x181, 16-bit).
- `NPU_SET_ACTIVATION` (0x125): U65: bits 11:0 activation function: 0 = none, 0x10 + n = table lookup through LUT slot n (n = 0..7);
  bits 15:12 clip range: 0 = clip to the OFM type, 3 = force int8. U85: bits 4:0 = LUT function (0 = none, 1 = u8->u8,
  4 = s8->s8, 5 = s8->s16, 7 = s8->s32, 8 = s16->s16, 9 = s16->s32), bits 7:5 = table number, bits 15:12 clip range: 1 = no
  clipping (Mesa sets it only when there is no activation and the OFM is 32-bit, `OFM_PRECISION.precision` = 2). Other values
  unverified.
- `NPU_SET_ACTIVATION_MIN`, `_MAX` (0x126, 0x127): 16-bit clamp bounds in the OFM domain (signed or unsigned per the OFM type,
  written as the low 16 bits of the value). The values Mesa writes: convolutions use the fused activation's quantised bounds; for
  a U85 LUT the range of the table's **input** type (u8: 0..255; s8, also for s8->s16 and s8->s32 tables: -128..127; s16 tables:
  -32768..32767); otherwise the OFM type's range (signed 8-bit or `ACTIVATION` clip "force int8": -128..127; signed 16-bit:
  -32768..32767; signed with the U85 "no clipping" range: min -32768, max 0xffff; unsigned: 0..255 or 0..65535), with the minimum
  of an unsigned elementwise operation replaced by its fused activation minimum.

Internal buffers:

- U65: `IFM_IB_END` (0x10d), `AB_START` (0x12d), `IFM2_IB_START` (0x18d), in SHRAM banks; `ACC_FORMAT` (0x124) = accumulator
  type: 0 = int32, 1 = int40, 2 = fp s5.10. See 11.3.
- U85: `ACC_FORMAT` (0x124): bits 1:0 `acc_format` (0 = int32), bits 5:4 `acc_input` (0 = int8), bit 6 `acc_output` (0 = int8),
  bits 10:8 `microblock` (11.3). Values other than 0 for the first three fields are unverified.
- `OFM_BLK_WIDTH_M1`, `OFM_BLK_HEIGHT_M1`, `OFM_BLK_DEPTH_M1` (0x115-0x117): the output block the NPU processes at a time.

Broadcast (`IFM_BROADCAST` 0x108, `IFM2_BROADCAST` 0x180):

- U65 (`IFM2_BROADCAST`): bit 0 = broadcast height, bit 1 = width, bit 2 = depth (IFM2 has size 1 there), bit 6 `operand_order`
  (1 = IFM2 is the first operand of a non-commutative operation), bit 7 `broadcast_scalar` (IFM2 is the scalar from
  `IFM2_SCALAR`).
- U85 (both registers): bits 3:0 mode: bit 0 = H, bit 1 = W, bit 2 = C broadcast; value 8 = the operand is a scalar
  (`NPU_SET_OP_SCALAR`). Mesa writes `IFM_BROADCAST` and `IFM2_BROADCAST` for every elementwise operation.

DMA (0x130-0x133, 0x4030-0x4036):

- `DMA0_SRC_REGION`, `DMA0_DST_REGION`: bits 7:0 region, bit 8 `internal` (1 = the address is in NPU-internal memory, not a
  region), bits 10:9 `stride_mode` (0 = 1D, 1 = 2D, 2 = 3D; Linux takes the mode from the source register).
- `DMA0_SRC`, `DMA0_DST`: 40-bit offsets; `DMA0_LEN`: bytes per innermost transfer.
- `DMA0_SIZE0`, `DMA0_SIZE1`: repeat counts of the second and third dimension.
- `DMA0_SRC_STRIDE0/1` (database names `SKIP0/SKIP1`), `DMA0_DST_STRIDE0/1`: signed 40-bit strides between rows and planes.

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
split into sub-kernels of at most 8x8. Block sizes must be multiples of the micro-block (U65: 2x2x8 for both IFM and OFM; U85: the
chosen OFM micro-block) and must fit the internal buffers; the maximum OFM block is 64 wide, 32 high, 128 deep. The choice affects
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

**U85 micro-blocks**, `ACC_FORMAT.microblock`:

| Value | Height | Width | Mesa name |
|-------|--------|-------|-----------|
| 0 | 1 | 1 | U1X1 |
| 1 | 1 | 2 | U1X2 |
| 2 | 1 | 4 | U1X4 |
| 3 | 2 | 2 | U2X2 |
| 4 | 2 | 4 | U2X4 |
| 5 | 4 | 4 | U4X4 |
| 6 | 2 | 1 | U2X1 (Mesa notes it as the elementwise micro-block) |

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
`k * size`. Mesa assumes 2 KiB in total (eight 256-byte slots; a 2 KiB table uses all of them), a figure it takes from its U65
SHRAM constants (two 1 KiB banks); the real U85 LUT memory size is not stated in the sources (unverified).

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

## 12. Display

Not applicable.

## 13. Video and other engines

The NPU is itself the only engine. Its DMA channel (section 10.4) is part of the command stream and not a separately scheduled
engine.

## 14. Interrupts

One level-triggered interrupt line.

Handling order:

1. Read `STATUS`. If bit 1 (`irq_raised`) is 0, the interrupt is not from this device (return "not handled").
2. Write `CMD` = 0x00000002 (`clear_irq`). This write has `transition_to_running_state` = 0.
3. Read `STATUS` again (Linux does this in its threaded handler). If bit 2 (`bus_status`) or bit 4 (`cmd_parse_error`) is set, the
   job failed: report a fault and go to recovery (section 15.2) at once; the job's fence is not signalled by the interrupt.
4. Otherwise the current job is complete (Linux does not check `cmd_end_reached`); signal its fence and start the next job.

No interrupt mask or enable register is programmed: the end of every stream and every error raise the interrupt.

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
stays active, the next job runs with whatever the PMU registers hold after the reset. Whether the soft reset or the clock and
power-domain gating clears the PMU registers is not stated (unverified); a new driver should re-program the PMU after every reset.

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
| `PROT.active_CSL` = 0 after reset | the NPU stayed secure; Linux warns and continues (accesses may then fault, unverified) | `ethosu_drv.c` |
| U85 PMU | at +0x1000 from the register base | `ethosu_drv.c` |
| PMU after reset, Linux | the active perfmon is not re-programmed after a runtime resume or a recovery reset (section 15.2); re-program the PMU after every reset | `ethosu_job.c`, `ethosu_perfmon.c` |
| Error interrupt, Linux | handled by the timeout handler, whose progress test can decide to keep waiting if the NPU still runs | `ethosu_job.c` |
| Opcodes 0x4092/0x4093 | U65 `SCALE1_BASE/LENGTH`, U85 `WEIGHT2_BASE/LENGTH` | `ethosu_device.h`, `ethosu_gem.c` |
| U65 vs U85 command ordering | U65: IFM/OFM precision after the feature-map parameters; U85: before. Mesa follows this order; whether the hardware requires it is unverified | `ethosu_cmd.c` |
| U65 unit pass-through pooling | if the AVERAGE 1x1 copy's scale reduces to exactly 1.0 (multiplier a power of two equal to the shift), Mesa recomputes it with the average-pool formula instead | `ethosu_cmd.c` |
| U85 average pooling | only kernels up to 8x8; larger use SUM with an explicit scale | `ethosu_lower.c` |
| Strides above 3 | not encodable for Mesa; convolutions are unrolled, pooling is rejected | `ethosu_ml.c` |
| U65 transposes | no hardware transpose; Mesa splits them into several operations | `ethosu_lower.c` |
| SRAM and region 2 | a job using SRAM cannot also bind a buffer to region 2 | `ethosu_job.c` |
| Mesa buffer sizes | U65 SHRAM size and U85 buffer sizes hard-coded for 256 MACs | `ethosu_ml.h`, `ethosu_sched_u85.c` |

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

Mesa's use: one job per inference, region 0 = coefficient buffer, region 1 = IO buffer, region 2 = SRAM (`sram_size` = all of it)
unless disabled; outputs are read back after `BO_WAIT` on the IO buffer. Mesa identifies the device to its offline compiler as
`ethosu-<65|85>-256-<sram bytes>`.

## 18. Implementation checklist

1. **Probe**: map registers, enable `core`/`apb` clocks and the power domain, read `ID`/`CONFIG`, decide U65/U85, print the
   decoded version. Test: values match `arch v1.x` (U65) on i.MX93.
2. **Reset**: implement 7.2 with the 1 s poll; check `PROT` bit 1. Test: reset completes, `STATUS` = 0.
3. **Memory**: physically contiguous, 40-bit buffers; SRAM pool from the device tree (zero it). Test: allocate, CPU write/read.
4. **Minimal stream**: a stream with just `NPU_OP_STOP` (word 0xffff0000). Program `QBASE`, `QSIZE` = 4, `CMD` = 1. Test: an
   interrupt with `irq_raised` and no error bits; `CMD` = 2 clears it.
5. **DMA**: copy a buffer from region 0 to region 1 with `DMA0_*` and `NPU_OP_DMA_START`, then `NPU_OP_DMA_WAIT 0`, `NPU_OP_STOP`.
   Test: byte-exact copy; also into region 2 (SRAM).
6. **Elementwise ADD** of two int8 NHWC maps with unit scales (11.4), then pooling 1x1 copy, then MAX pooling. Compare against a
   CPU reference.
7. **Convolution**: generate bias/scale records and a weight stream ([EthosU.Formats.md](EthosU.Formats.md)), block configuration
   and (U65) SHRAM layout; compare 1x1, 3x3, strided, depthwise cases with a reference.
8. **LUT activations**, **NHCWB16**, **BLOCKDEP > 0** and waits for chains of operations; verify against single-step execution.
9. **Interrupt and recovery**: provoke a parse error (an invalid opcode) and a bus error (region base pointing to an unmapped
   address); verify `STATUS` bits, recovery by power-cycle and reset, and the 500 ms timeout with a long stream.
10. **PMU**: cycles and event counters around a job.
11. **Validation**: implement the command-stream bounds check of section 17 before letting untrusted callers submit streams.

## 19. Open gaps

- The bit fields of `AXILIMIT0..3`, `MEM_ATTR0..3`, `AXI_SRAM`, `AXI_EXT` and `QCONFIG` are not in the sources; only the raw values
  Linux writes are known.
- `STATUS` bits above 5, `CMD` bits above 1, `PROT` bit 0, `CONFIG` bits above 7, `ID.product_major` values and
  `ID.version_status` meanings are not described (unverified).
- Reset values of all registers are unknown.
- The PMU event list (other than 0x11 cycles, 0x20 idle, 35 active) and the meaning of `PMCCNTR_CFG` are not in the sources; the
  cycle-counter width is unverified.
- `NPU_OP_IRQ`, `NPU_OP_PMU_MASK`, `NPU_OP_RESIZE` and the `NPU_OP_STOP` mask parameter are never used by Mesa; their parameters
  and behaviour are unverified. `NPU_OP_RESIZE` and its parameter commands are absent from the Mesa register database.
- The `KERNEL_WAIT`/`DMA_WAIT` "at most n outstanding" semantics are derived from Mesa's computation, not from a specification.
- U65 `IFM_PRECISION` bits 15:14 (`round_mode` in the database) and the U85 `OFM_SCALE.round_mode` values other than 1 are not
  explained; activation types other than none, LUT and the clip ranges listed, `ACC_FORMAT` values other than 0, transpose values 3-6,
  `WEIGHT_FORMAT.format` = 1 and `KERNEL_STRIDE` bit 5 are unverified.
- U85 commands beyond the Mesa database (for example the resize parameters, weight streams 1-3 usage, any U85-only parameter
  commands in the 0x1xx range) are not known; Mesa's state-tracking comment suggests CMD1 codes up to 0x1a0 exist.
- Other MAC configurations (U65-512, U85-128/512/1024/2048): buffer sizes, SHRAM bank count, micro-blocks and `BLOCKDEP` maxima are
  not in the sources; both Mesa schedulers assume 256 MACs.
- The hardware alignment requirements of region bases, feature-map bases, strides, weight and scale streams are not stated; Mesa
  uses 16 bytes throughout.
- The meaning of `HEIGHT1_M1` in U85 TILE3X1 storage is known only from the Linux validator's bound computation; Mesa never
  uses TILE3X1 or TILE2X2 with more than one tile.
- The size of the U85 LUT memory (Mesa assumes 2 KiB) and the required alignment of `QBASE` are not stated.
- Whether the soft reset or clock/power gating clears the PMU registers is not stated.
- Secure-mode operation (`RESET.pending_CSL` = 0) and privilege levels are not covered.
- Ethos-U55 is not covered (no driver in either tree).
- Nothing in this document has been checked on real hardware.
