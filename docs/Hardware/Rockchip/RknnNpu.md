# Rockchip RKNN NPU (RK3588)

The neural processing unit of the Rockchip RK3588 (Rockchip calls it RKNN or RKNPU), as driven by the Linux `accel/rocket` driver and
the Mesa `rocket` Gallium driver. The hardware is derived from NVIDIA's open NVDLA design: a convolution pipeline (data/weight DMA,
convolution buffer, MAC array, accumulator) followed by a post-processing unit, all programmed by a small front end that fetches
register writes from memory.

The register database is in the companion file [RknnNpu.Registers.md](RknnNpu.Registers.md) (every block, register and field).
This document explains what the registers do, the order in which a driver uses them, the memory formats and the algorithms that
turn a convolution into register writes.

Contents: 1 Scope, 2 Sources, 3 Overview, 4 Bus resources, 5 Registers, 6 Access patterns, 7 Initialization, 8 Firmware,
9 Memory management, 10 Command submission, 11 Compute state, 12 Display, 13 Other engines, 14 Interrupts, 15 Power and reset,
16 Quirks, 17 Kernel-to-user interface, 18 Checklist, 19 Open gaps.

## 1. Scope and identification

### 1.1 Chips covered

| SoC | NPU cores | Status in the sources |
|-----|-----------|-----------------------|
| RK3588, RK3588S | 3 | Supported by Linux rocket and Mesa rocket (the only chip either supports) |
| RK3582 | 3 in the device tree | The board files (`rk3582-radxa-e52c.dts`, `rk3582-radxa-e54c.dts`) include `rk3588s.dtsi` and enable all three core nodes and IOMMUs; whether every RK3582 really has three working cores (fusing) is not stated (unverified) |
| RK3576, RK3568, RV11xx | - | Have Rockchip NPUs of other generations; not supported by these drivers and not described here |

Mesa CI runs on a PINE64 QuartzPro64 (RK3588). The Linux documentation points to chapter 36 of the RK3588 TRM for the hardware.

### 1.2 Device-tree binding

One device-tree node per NPU core, compatible `rockchip,rk3588-rknn-core`, node name `npu@<address>`. Each node carries:

| Property | Value |
|----------|-------|
| `reg` / `reg-names` | three 4 KiB windows, in this order: `pc` (program control), `cna` (convolution unit), `core` (MAC/accumulator unit) |
| `clocks` / `clock-names` | `aclk`, `hclk`, `npu`, `pclk` (exactly four, this order) |
| `interrupts` | one, level-high |
| `iommus` | one Rockchip IOMMU (`rockchip,rk3588-iommu`, `rockchip,rk3568-iommu`) |
| `power-domains` | one |
| `resets` / `reset-names` | `srst_a`, `srst_h` |
| `npu-supply`, `sram-supply` | regulators (required by the binding; the driver does not take them itself, the power domain does) |

The hardware index of a core (needed for one register write, section 10.3) is the position of its node among all nodes with this
compatible, counting in device-tree order from 0. In `rk3588-base.dtsi` that is: 0xFDAB0000 is core 0, 0xFDAC0000 core 1,
0xFDAD0000 core 2. All three nodes are `status = "disabled"` in the SoC file; boards enable them.

### 1.3 Identification registers

| Register | Offset | Use |
|----------|--------|-----|
| PC_VERSION | 0x0000 | 32-bit version word |
| PC_VERSION_NUM | 0x0004 | 32-bit version number; Linux uses bits 15:0 |

Linux reads both once at probe (with the core powered and clocked) and prints `VERSION + (VERSION_NUM & 0xFFFF)` as the core
version. Nothing in the drivers depends on the value, and the values a RK3588 returns are not recorded in the sources (unverified).
There are no revision-dependent code paths.

## 2. Sources

Linux (commit 21eda3ea):

| File | Content |
|------|---------|
| `drivers/accel/rocket/rocket_core.c`, `rocket_core.h` | per-core probe: resources, clocks, resets, version read, reset pulse, register accessor offsets |
| `drivers/accel/rocket/rocket_job.c`, `rocket_job.h` | job start sequence, interrupt handling, timeout and reset, task limits |
| `drivers/accel/rocket/rocket_drv.c`, `rocket_drv.h` | facade device, per-file address spaces, runtime PM, ioctl table |
| `drivers/accel/rocket/rocket_gem.c`, `rocket_gem.h` | buffer creation, IOMMU mapping, cache maintenance ioctls |
| `drivers/accel/rocket/rocket_device.c`, `rocket_device.h` | core counting, DMA mask |
| `drivers/accel/rocket/rocket_registers.h` | register definitions (generated from the same database as Mesa's; identical, checked field by field) |
| `drivers/accel/rocket/Kconfig` | dependencies (ARM64 Rockchip, Rockchip IOMMU) |
| `include/uapi/drm/rocket_accel.h` | user interface |
| `Documentation/accel/rocket/index.rst` | overview |
| `Documentation/devicetree/bindings/npu/rockchip,rk3588-rknn-core.yaml` | binding |
| `arch/arm64/boot/dts/rockchip/rk3588-base.dtsi`, `rk3588-rock-5b-5bp-5t.dtsi`, `rk3582-radxa-e52c.dts` | addresses, interrupts, clocks, resets, power domains, IOMMUs, QoS blocks, thermal zone, supplies |
| `include/soc/rockchip/rockchip_sip.h` | SIP call used when a power domain changes state (section 4.4) |
| `drivers/gpu/drm/scheduler/sched_main.c`, `drivers/gpu/drm/drm_timeout.c` | behaviour after a job timeout; PREP_BO deadline conversion |
| `drivers/iommu/rockchip-iommu.c` | the IOMMU in front of each core (section 9.2) |
| `drivers/pmdomain/rockchip/pm-domains.c` | RK3588 PMU power-domain table (section 4.4) |
| `drivers/clk/rockchip/clk-rk3588.c`, `rst-rk3588.c`, `softrst.c`, `clk.h` | CRU gate, mux and reset bit positions (section 4.3) |
| `include/dt-bindings/power/rk3588-power.h`, `include/dt-bindings/clock/rockchip,rk3588-cru.h`, `include/dt-bindings/reset/rockchip,rk3588-cru.h` | identifiers |

Mesa (commit 3a97c266):

| File | Content |
|------|---------|
| `src/gallium/drivers/rocket/registers.xml` | register database (source of the companion file) |
| `src/gallium/drivers/rocket/rkt_regcmd.c` | register-command encoding and the register values for each operation |
| `src/gallium/drivers/rocket/rkt_task.c` | splitting a convolution into tasks that fit the convolution buffer, strides and sizes |
| `src/gallium/drivers/rocket/rkt_ml.c`, `rkt_ml.h` | buffer sizes, tensor layout conversion, chaining tasks, job building, CBUF constants |
| `src/gallium/drivers/rocket/rkt_coefs.c` | weight and bias layout, bias correction, truncation |
| `src/gallium/drivers/rocket/rkt_lower.c` | which network operations map to which hardware operation |
| `src/gallium/drivers/rocket/rkt_device.c`, `rkt_device.h` | use of the kernel interface |
| `src/gallium/drivers/rocket/intercept.c`, `decode.py`, `gen_header.py`, `gen_parser.py`, `extract_registers.py` | tools: vendor-stack tracer, register-command decoder, header generator, TRM table extractor |
| `src/gallium/drivers/rocket/ci/rocket-rk3588-fails.txt` | models known to fail |
| `src/gallium/winsys/rocket/drm/rkt_drm_winsys.c` | screen creation |
| `include/drm-uapi/rocket_accel.h`, `include/drm-uapi/rknpu_ioctl.h` | upstream and vendor kernel interfaces |
| `docs/teflon.rst` | TensorFlow Lite delegate that drives the NPU |

## 3. Hardware overview

### 3.1 Cores

The RK3588 has three identical NPU cores. Each core is a complete, independent pipeline with its own register window, interrupt,
IOMMU, clocks and resets. The cores share the NPU clock (`npu`, an SCMI clock) and the NPU voltage rail. Linux exposes one device
that schedules jobs onto any core; one job runs entirely on one core.

### 3.2 Blocks inside a core

The blocks, with their NVDLA counterparts (the mapping is inferred from the names and from the NVDLA references in Mesa; unverified
in detail):

| Block | Offset in core window | NVDLA equivalent | Function |
|-------|----------------------|------------------|----------|
| PC | 0x0000 | (none; Rockchip addition) | Program control: fetches register commands from memory and writes them into the other blocks, raises interrupts |
| CNA | 0x1000 | CDMA + CBUF + CSC | Convolution: reads feature data and weights from memory into the convolution buffer, converts input data, sequences the MAC array |
| CORE | 0x3000 | CMAC + CACC | Multiply-accumulate array and accumulator; truncates the accumulator to 32 bits |
| DPU | 0x4000 | SDP | Data processing: bias, scale, element-wise operation, LUT activation, output conversion, write-back to memory |
| DPU_RDMA | 0x5000 | SDP_RDMA | Reads the operands the DPU needs from memory: bias/scale table (BS), BN table, element-wise operand (EW), or a whole input cube |
| PPU | 0x6000 | PDP | Pooling unit |
| PPU_RDMA | 0x7000 | PDP_RDMA | Reads pooling input from memory |
| DDMA | 0x8000 | (bus interface) | DRAM DMA arbiter: outstanding requests, read/write weights between clients, AXI attributes |
| SDMA | 0x9000 | (bus interface) | Same register set as DDMA; presumably the on-chip SRAM port (unverified) |
| GLOBAL | 0xF000 | GLB | Global operation enable mask (one register, 0xF008) |

Data flow for a convolution: CNA reads the input cube and the weights into the convolution buffer (CBUF), CORE multiplies and
accumulates, the 32-bit results flow directly into the DPU, which adds the bias (read by DPU_RDMA), optionally adds a second tensor
(also read by DPU_RDMA), requantizes and writes the int8 result to memory.

### 3.3 Convolution buffer (CBUF)

| Constant | Value |
|----------|-------|
| Banks | 12 |
| Bank size | 32768 bytes |
| Entries per bank | 256 |
| Entry size | 128 bytes |
| Feature atomic (channels per atomic, int8) | 16 bytes |
| Weight atomic | 32 bytes |
| Atomic K (output channels written together) | 16 |

The 12 banks are split between input data (`CNA_CBUF_CON0.DATA_BANK`) and weights (`CNA_CBUF_CON0.WEIGHT_BANK`); the two counts
must add up to at most 12. Section 11.5 gives the split algorithm.

### 3.4 Ping-pong register groups

Every processing block (CNA, CORE, DPU, DPU_RDMA, PPU, PPU_RDMA) has an `S_STATUS` and `S_POINTER` register at offsets +0x0 and +0x4
of its range and an `OPERATION_ENABLE` at +0x8. As in NVDLA, each block holds two copies (groups 0 and 1) of its configuration
registers: `S_POINTER.POINTER` selects which group register writes go to, `S_POINTER.EXECUTER` which group the block executes, and
`S_STATUS.STATUS_0`/`STATUS_1` report the state of each group. The `*_PP_EN` bits make the pointer and the executer toggle
automatically after each operation, `POINTER_PP_MODE` selects how the pointer follows, and the `*_PP_CLEAR` bits reset them
(semantics from NVDLA; unverified for this chip). The interrupt status has one bit per block and group (`DPU_0`, `DPU_1`, ...).

The only S_POINTER value the drivers use is 0xE (POINTER_PP_EN | EXECUTER_PP_EN | POINTER_PP_MODE): the kernel writes it to CNA
and CORE before each task, the register commands write it to DPU and DPU_RDMA. S_STATUS values are never read.

## 4. Bus resources

### 4.1 MMIO and interrupts (RK3588)

| Core | Core window | `pc` | `cna` | `core` | IOMMU | GIC SPI |
|------|-------------|------|-------|--------|-------|---------|
| 0 | 0xFDAB0000 | 0xFDAB0000 (4 KiB) | 0xFDAB1000 (4 KiB) | 0xFDAB3000 (4 KiB) | 0xFDAB9000 and 0xFDABA000 (0x100 each, two MMU instances) | 110 |
| 1 | 0xFDAC0000 | 0xFDAC0000 | 0xFDAC1000 | 0xFDAC3000 | 0xFDACA000 (0x100) | 111 |
| 2 | 0xFDAD0000 | 0xFDAD0000 | 0xFDAD1000 | 0xFDAD3000 | 0xFDADA000 (0x100) | 112 |

All interrupts are level-high. The IOMMU of a core uses the same interrupt line as the core, so both handlers must accept a shared
line and check their own status first.

The CPU only maps the PC, CNA and CORE pages. The other blocks (DPU at +0x4000 and above) are programmed only through register
commands that the PC fetches (section 10). Note that on core 0 the 4 KiB page at +0x9000, where the database places SDMA, holds an
IOMMU instance on the CPU side; whether SDMA is reachable over MMIO at all is not known (unverified).

Register offsets in the database are offsets from the core window base. The CNA page is mapped separately at +0x1000, so CNA
register `X` is at `cna_base + (X - 0x1000)`; likewise CORE register `X` is at `core_base + (X - 0x3000)`.

### 4.2 Clocks

| Name | RK3588 clock | Source | Note |
|------|--------------|--------|------|
| `aclk` | ACLK_NPU0 / ACLK_NPU1 / ACLK_NPU2 | gate of `clk_npu_dsu0` | AXI master clock of the core |
| `hclk` | HCLK_NPU0 / HCLK_NPU1 / HCLK_NPU2 | gate of `hclk_npu_root` | AHB register clock |
| `npu` | SCMI clock 6 (SCMI_CLK_NPU) | firmware-controlled | NPU core clock; the device tree assigns 200 MHz, Linux never changes it |
| `pclk` | PCLK_NPU_ROOT | mux 100/50/24 MHz | APB clock |

CRU at 0xFD7C0000. Rockchip CRU registers use a write-mask in bits 31:16: to change bit n, write bit n+16 = 1 together with the new
bit n. For gates, bit = 1 means gated (clock off).

| Clock | Gate register (CRU offset) | Bit | Mux/divider |
|-------|----------------------------|-----|-------------|
| ACLK_NPU0 | CLKGATE_CON30 (0x878) | 6 | - |
| HCLK_NPU0 | CLKGATE_CON30 (0x878) | 8 | - |
| ACLK_NPU1 | CLKGATE_CON27 (0x86C) | 0 | - |
| HCLK_NPU1 | CLKGATE_CON27 (0x86C) | 2 | - |
| ACLK_NPU2 | CLKGATE_CON28 (0x870) | 0 | - |
| HCLK_NPU2 | CLKGATE_CON28 (0x870) | 2 | - |
| HCLK_NPU_ROOT | CLKGATE_CON29 (0x874) | 0 | CLKSEL_CON73 (0x424) bits 1:0 select 200/100/50/24 MHz |
| CLK_NPU_DSU0 | CLKGATE_CON29 (0x874) | 1 | CLKSEL_CON73 bits 9:7 parent (GPLL, CPLL, AUPLL, NPLL, SPLL), bits 6:2 divider |
| PCLK_NPU_ROOT | CLKGATE_CON29 (0x874) | 4 | CLKSEL_CON74 (0x428) bits 2:1 select 100/50/24 MHz |
| HCLK_NPU_CM0_ROOT | CLKGATE_CON30 (0x878) | 1 | CLKSEL_CON74 bits 6:5 select 400/200/100/24 MHz (needed only to power NPUTOP, section 4.4) |

(CLKSEL_CON(n) is at 0x300 + 4n, CLKGATE_CON(n) at 0x800 + 4n.) Mux values index the parent lists in the order given (value 0 =
first). Muxes and dividers are write-masked like the gates; the CLK_NPU_DSU0 divider is a plain Rockchip divider: rate = parent /
(field + 1).

### 4.3 Resets

| Reset | CRU register | Bit |
|-------|--------------|-----|
| SRST_A_RKNN0 (`srst_a`, core 0) | SOFTRST_CON30 (0xA78) | 6 |
| SRST_H_RKNN0 (`srst_h`, core 0) | SOFTRST_CON30 (0xA78) | 8 |
| SRST_A_RKNN1 | SOFTRST_CON27 (0xA6C) | 0 |
| SRST_H_RKNN1 | SOFTRST_CON27 (0xA6C) | 2 |
| SRST_A_RKNN2 | SOFTRST_CON28 (0xA70) | 0 |
| SRST_H_RKNN2 | SOFTRST_CON28 (0xA70) | 2 |

SOFTRST_CON(n) is at 0xA00 + 4n, also write-masked: assert by writing `(1 << bit) | (1 << (bit + 16))`, release by writing
`1 << (bit + 16)`. The `_BIU` resets next to each (bits 1 and 3 of the same registers for cores 1 and 2, bits 7 and 9 for core 0)
are not used by the driver.

### 4.4 Power domains and supplies

| Domain | Id | Used by | pwr bit | req/idle bit | mem status bit | repair status bit |
|--------|----|---------|---------|--------------|----------------|-------------------|
| NPU | 8 | parent of the others; has the `domain-supply` regulator | 1 | - | - | - |
| NPUTOP | 9 | core 0 and IOMMU 0 | 3 | 1 | 11 | 2 |
| NPU1 | 10 | core 1 and IOMMU 1 (child of NPUTOP) | 4 | 2 | 12 | 3 |
| NPU2 | 11 | core 2 and IOMMU 2 (child of NPUTOP) | 5 | 3 | 13 | 4 |

The RK3588 PMU (at 0xFD8D8000, 0x400 bytes) power-domain registers: power 0x14C, status 0x180, bus idle request 0x10C, idle status
0x120, idle acknowledge 0x118, memory power 0x1A0, chain status 0x1F0, memory status 0x1F8, repair status 0x290. All bits in the
table are in the first register of each group (offset +0). The power, memory power and idle request registers are write-masked like
the CRU (bit n + 16 enables writing bit n). "Is on" is read as: repair status bit = 1 for NPUTOP, NPU1 and NPU2; status bit = 0 for
NPU (1 = off). Memory status bit 1 = memory off; chain status bit 1 = chain on.

Power-on of one domain (parents first: NPU, then NPUTOP, then NPU1/NPU2; skip a domain that already reads "on"):

1. NPU domain only: enable its regulator (`domain-supply`; `vdd_npu_s0` on Rock 5B, an RK8602 at I2C address 0x42, 0.55-0.95 V).
2. Enable the domain's clocks: NPUTOP: HCLK_NPU_ROOT, PCLK_NPU_ROOT, CLK_NPU_DSU0, HCLK_NPU_CM0_ROOT; NPU1 and NPU2: the first three;
   NPU: none.
3. If the domain has a memory status bit (NPUTOP, NPU1, NPU2), note whether its memory reads on (memory status bit = 0).
4. Write power register = `pwr_bit << 16` (clears the power bit; 0 = on).
5. If the memory was on in step 3, cycle the memory power: poll chain status until the bit is 1 (10 ms limit); wait 20 us; write memory
   power = `pwr_bit | pwr_bit << 16`; poll memory status until the bit is 1 (off) (10 ms); write memory power = `pwr_bit << 16`; poll
   until the bit is 0 (on) (10 ms). The memory power register uses the domain's power bit position.
6. Poll "is on" until true, 10 ms limit.
7. If the platform has an Arm SMCCC conduit, tell the firmware: SMC function 0x82000003 (Rockchip SIP suspend mode) with arguments
   0xFF (PD config), 0x14C (the power register offset), `pwr_bit` mask, 1 (on).
8. Release the bus idle request (domains with a req bit: NPUTOP, NPU1, NPU2): write idle request = `req_bit << 16`; poll idle
   acknowledge until the bit is 0 (10 ms); poll idle status until the bit is 0 (10 ms). The idle bit uses the same position as the
   request bit.
9. Restore the domain's QoS registers (below).
10. Disable the clocks of step 2 again.

Power-off is the mirror: enable the clocks, save the QoS registers, set the idle request (`req_bit | req_bit << 16`) and wait for
acknowledge and idle bits to read 1, write power = `pwr_bit | pwr_bit << 16`, poll "is on" until false (10 ms), the SMC with 0 (off),
disable the clocks, then (NPU domain) disable the regulator. If step 8 of a power-on fails, the domain is idled and powered off again.
This is the generic Rockchip PMU sequence shared by all RK3588 domains, not NPU-specific.

QoS blocks of the NPU domains (each 0x20 bytes): NPU1 0xFDF70000, NPU2 0xFDF71000, NPU0 write 0xFDF72000, NPU0 read 0xFDF72200, NPU MCU
0xFDF72400 (the last three belong to NPUTOP). The five registers saved before power-off and written back after power-on are at +0x08
(priority), +0x0C (mode), +0x10 (bandwidth), +0x14 (saturation) and +0x18 (extcontrol).

Supplies: `npu-supply` and `sram-supply` per core (on Rock 5B both are `vdd_npu_s0`), and the NPU domain's `domain-supply`. No
voltage scaling is done.

## 5. Register reference

All registers are 32 bits. The complete list of the 199 registers of the 10 blocks, with every field, is in
[RknnNpu.Registers.md](RknnNpu.Registers.md). The registers the kernel touches directly over MMIO are:

| Register | Offset | Access | Fields and values used |
|----------|--------|--------|------------------------|
| PC_VERSION | 0x0000 | R | version (section 1.3) |
| PC_VERSION_NUM | 0x0004 | R | bits 15:0 version number |
| PC_OPERATION_ENABLE | 0x0008 | RW | bit 0 OP_EN: 1 starts the PC on the programmed task, 0 stops it |
| PC_BASE_ADDRESS | 0x0010 | W | bits 31:4 PC_SOURCE_ADDR, the NPU (IOVA) address of the register-command list, 16-byte aligned; bit 0 PC_SEL; bits 3:1 reserved |
| PC_REGISTER_AMOUNTS | 0x0014 | W | bits 15:0 PC_DATA_AMOUNT: number of 128-bit fetch units minus one; one unit is two 64-bit commands |
| PC_INTERRUPT_MASK | 0x0020 | RW | interrupt enables, layout below |
| PC_INTERRUPT_CLEAR | 0x0024 | W | write 1 to clear the corresponding status bit |
| PC_INTERRUPT_STATUS | 0x0028 | R | status after masking (not read by Linux) |
| PC_INTERRUPT_RAW_STATUS | 0x002C | R | status before masking |
| PC_TASK_CON | 0x0030 | W | bits 11:0 TASK_NUMBER, bit 12 TASK_PP_EN, bit 13 TASK_COUNT_CLEAR, bits 31:14 reserved (Linux writes 1 in bit 14) |
| PC_TASK_DMA_BASE_ADDR | 0x0034 | W | bits 31:4 DMA_BASE_ADDR; Linux writes 0 |
| PC_TASK_STATUS | 0x003C | R | bits 27:0 TASK_STATUS (not read by Linux) |
| CNA_S_POINTER | 0x1004 | W | ping-pong control (section 3.4) plus a per-core bit (section 10.3) |
| CORE_S_POINTER | 0x3004 | W | same as CNA_S_POINTER |

Interrupt bit layout (MASK, CLEAR, STATUS, RAW_STATUS):

| Bit | Name | Meaning |
|-----|------|---------|
| 0 / 1 | CNA_FEATURE_0 / _1 | CNA feature-data DMA done, group 0 / 1 |
| 2 / 3 | CNA_WEIGHT_0 / _1 | CNA weight DMA done |
| 4 / 5 | CNA_CSC_0 / _1 | CNA sequence controller done |
| 6 / 7 | CORE_0 / _1 | CORE done |
| 8 / 9 | DPU_0 / _1 | DPU done (the end of a convolution or element-wise task) |
| 10 / 11 | PPU_0 / _1 | PPU done |
| 12 | DMA_READ_ERROR | bus read error |
| 13 | DMA_WRITE_ERROR | bus write error |
| 31:14 | reserved | Linux clears with 0x1FFFF, which also covers bits 14-16 |

The per-block meanings follow the names; only DPU_0/DPU_1 and the two error bits are used by the drivers.

The registers programmed through register commands, and the values used, are explained in section 11.

## 6. Access patterns

- All registers are plain 32-bit MMIO, written with ordinary stores. There is no indexed access, no mailbox and no forcewake. The core
  must be powered (domain on), out of reset and clocked (all four clocks enabled) before any access.
- Only PC, CNA and CORE are written by the CPU, and only the handful of registers in section 5. All operation state reaches the
  other blocks through the PC's register-command fetch (section 10.2). A driver therefore never needs to save or restore NPU state:
  every task re-programs everything it uses.
- One task runs on a core at a time. The start sequence (section 10.3) and the stop write in the interrupt handler
  (PC_OPERATION_ENABLE = 0) must be serialized with a per-core lock: if the stop from a finishing task lands after the next task's
  start, it stops the new task.
- No delays or poll loops are needed for the NPU registers. The only timed operation is the reset pulse (10 microseconds) and the
  IOMMU command polls (section 9.2).

## 7. Initialization

### 7.1 Per-core probe

1. Get the two resets (`srst_a`, `srst_h`) and the four clocks; map the `pc`, `cna` and `core` windows.
2. Set the DMA mask to 40 bits (the physical address width of the core and its IOMMU) and allow segments of any size.
3. Find the IOMMU of the core (one IOMMU group per core).
4. Request the interrupt as a shared line, with a fast handler and a threaded handler (section 14).
5. Set up per-core job state: a scheduler with a queue depth of one job and a 500 ms job timeout, a fence timeline.
6. Power up: enable the power domain (section 4.4), enable the four clocks.
7. Read PC_VERSION and PC_VERSION_NUM (optional; informational).
8. Allow runtime suspend with a 50 ms autosuspend delay.

No register is written at probe and no reset pulse is issued; the first task's start sequence is enough. Each core's hardware index
(section 1.2) is recorded.

### 7.2 Device-level

When the first core appears, Linux creates one accelerator device (`/dev/accel/accelN`, driver name `rocket`) that represents all
cores. The number of cores is the number of available device-tree nodes with the compatible.

### 7.3 After resume

Runtime resume only re-enables the four clocks; the IOMMU driver restores its own state (section 9.2). Nothing else is needed,
because the next task programs everything.

## 8. Firmware

None. The NPU is programmed entirely by register commands built on the host; no firmware image is loaded by either driver. (The NPU
power domain contains a Cortex-M0 MCU, visible as the `HCLK_NPU_CM0_ROOT`, `FCLK_NPU_CM0_CORE` and `CLK_NPU_CM0_RTC` clocks; neither
driver uses it.)

## 9. Memory management

### 9.1 Address space

The NPU sees memory only through its IOMMU. Addresses in register commands and in the PC registers are 32-bit IOVAs: the IOMMU
aperture is 0x00000000-0xFFFFFFFF and every address field the NPU takes (FEATURE_DATA_ADDR, DST_BASE_ADDR, ...) is 32 bits wide.

Linux gives each open file its own address space (an IOMMU paging domain with its own page tables). Buffers are allocated from that
space with 4 KiB alignment and mapped read-write. When a job runs, the file's domain is attached to the core's IOMMU; when the job
completes (or the core is reset) the core's IOMMU is detached again (the Rockchip IOMMU driver then runs the disable sequence of
section 9.2, leaving paging off). One address space is therefore live on a core at a time, and the address of a buffer is only
meaningful to the file that created it.

Buffers are ordinary cacheable system memory: before the NPU reads data the CPU wrote, clean the CPU caches for that range; before
the CPU reads data the NPU wrote, invalidate (Linux does both on request, section 17).

### 9.2 IOMMU (Rockchip IOMMU v2)

Each core has its own Rockchip IOMMU (core 0 has two MMU instances at 0xFDAB9000 and 0xFDABA000 that must be programmed
identically; cores 1 and 2 have one). Clocks: the core's `aclk` and `hclk`. Power domain: the core's.

Registers (per MMU instance):

| Offset | Name | Meaning |
|--------|------|---------|
| 0x00 | DTE_ADDR | directory table address, in the v2 DTE encoding below |
| 0x04 | STATUS | bit 0 paging enabled, 1 page fault active, 2 stall active, 3 idle, 4 replay buffer empty, 5 fault is a write, 31 stall not active |
| 0x08 | COMMAND | 0 enable paging, 1 disable paging, 2 enable stall, 3 disable stall, 4 zap (flush) whole IOTLB, 5 page fault done, 6 force reset |
| 0x0C | PAGE_FAULT_ADDR | IOVA of the last fault |
| 0x10 | ZAP_ONE_LINE | write an IOVA to flush that one IOTLB entry |
| 0x14 | INT_RAWSTAT | interrupt status before masking |
| 0x18 | INT_CLEAR | write 1s to clear |
| 0x1C | INT_MASK | bit 0 page fault, bit 1 bus error |
| 0x20 | INT_STATUS | status after masking |
| 0x24 | AUTO_GATING | bit 31: disable the DTE fetch time limit (must be set, see below) |

Page tables: two levels, 4 KiB pages. IOVA bits 31:22 index the 1024-entry directory, bits 21:12 the 1024-entry page table, bits
11:0 are the offset. The directory and every page table are one 4 KiB page each.

Directory entry and page-table entry (v2, 40-bit physical addresses):

| Bits | DTE | PTE |
|------|-----|-----|
| 31:12 | table address bits 31:12 | page address bits 31:12 |
| 11:8 | table address bits 35:32 | page address bits 35:32 |
| 7:4 | table address bits 39:36 | page address bits 39:36 |
| 3 | reserved | security (Linux writes 0) |
| 2 | reserved | writable |
| 1 | reserved | readable |
| 0 | valid | valid |

The DTE_ADDR register takes the directory's physical address in the same packed form as a DTE; Linux writes it with bit 0 set,
exactly as it would build a DTE pointing at the directory.

Enable sequence (all MMU instances of the IOMMU together; each poll checks every instance, every 100 microseconds, for at most 1 ms,
except the force-reset poll of step 2; the core's `aclk` and `hclk` must be enabled throughout):

1. If paging is enabled and stall is not active: for each instance with STATUS bit 1 (page fault active) set, write COMMAND = 5
   (firmware can leave a fault pending, and a faulted instance never stalls); then write COMMAND = 2 and poll until every instance
   has STATUS bit 2 set.
2. Force reset: write 0xCAFEB000 to DTE_ADDR (the test pattern 0xCAFEBABE decoded as a v2 address and truncated to 32 bits) and
   read it back; if it does not read back unchanged the MMU is not functioning. Then write COMMAND = 6 and wait until DTE_ADDR
   reads 0 on every instance. Linux checks once immediately and, if not yet 0, once more after a sleep of 25 to 100 ms, then gives
   up. (Skipped if the device tree has `rockchip,disable-mmu-reset`.)
3. For each instance: write DTE_ADDR = packed directory address, COMMAND = 4 (zap), INT_MASK = 0x3, and set bit 31 of AUTO_GATING
   (read-modify-write; a workaround for the IOMMU blocking).
4. Write COMMAND = 0 and poll until STATUS bit 0 is set on every instance.
5. Write COMMAND = 3 and poll until STATUS bit 2 is clear.

Disable: enable stall (step 1), COMMAND = 1 and poll for paging off, INT_MASK = 0 and DTE_ADDR = 0 on each instance, disable stall.

Mapping updates: write the PTEs, clean them to memory (the IOMMU does not snoop the CPU caches), then write the IOVA of the first and
the last page of the new range to ZAP_ONE_LINE of every instance (only those two can share a cached table entry with an older
mapping). After unmapping, write every unmapped page's IOVA to ZAP_ONE_LINE. A new page table must be cleaned to memory before its
DTE is written, and the DTE cleaned after.

Fault handling: read INT_STATUS of each instance; for a page fault read PAGE_FAULT_ADDR and STATUS bit 5 (write), then COMMAND = 4
and COMMAND = 5; write the status back to INT_CLEAR. Bus errors (bit 1) are only reported.

### 9.3 Buffer placement and alignment

| Object | Requirement |
|--------|-------------|
| Any buffer | 4 KiB-aligned IOVA (allocation granularity) |
| Register-command list | start 16-byte aligned (PC_BASE_ADDRESS bits 3:0 are not address bits); Mesa places each task's list at a 64-byte boundary |
| Feature maps, weights, biases | no alignment requirement stated beyond the buffer's own; Mesa uses separate buffers |
| DST_SURF_STRIDE, SURFACE_ADD, EW_SURF_STRIDE, SURF_NOTCH | fields in bits 31:4, i.e. multiples of 16 bytes |

### 9.4 Feature-map layout in memory

The hardware works on int8 data in a channel-blocked layout with 16 channels per block (NVDLA "feature atomic"):

    byte offset of element (row r, column c, channel ch) =
        ((ch / 16) * H * W + r * W + c) * 16 + (ch % 16)

with W the hardware width (DATAIN_WIDTH, DATA_CUBE_WIDTH) and H the hardware height. One "line" is W * 16 bytes, one "surface"
(16 channels of the whole plane) is H * W * 16 bytes. Channels beyond the real count up to the next multiple of 16 are filled with
the zero point. Mesa allocates `W * H * ceil(C / 16) * 2 * 16` bytes per tensor (twice the minimum, to leave room for channel
padding to 32).

Values are stored signed: the hardware value is the uint8 (asymmetric-quantized) value minus 0x80. Converting a uint8 NHWC tensor
to the hardware layout: for each 16-channel group g, each row, each column, each of 16 channels: write `value - 0x80` (or
`zero_point - 0x80` for padding channels). Converting back: read the int8 value and add 0x80.

Mesa takes the hardware "width" from TensorFlow Lite `dims[1]` and "height" from `dims[2]` (for NHWC that is H and W, i.e.
transposed names), and does the same for the weight kernel. Its two converters are also not mirror images: the input writer walks
(group, Mesa-width index, Mesa-height index, channel), i.e. puts the Mesa-height index innermost, while the output reader takes
element (group g, Mesa-height index y, Mesa-width index x) from byte `((g * H + y) * W + x) * 16 + c`, i.e. puts the Mesa-width
index innermost as in the formula above. For square tensors (W = H) both describe the same layout, and only square inputs are
exercised; which axis the hardware treats as the contiguous one for non-square tensors is unverified. A new driver should use the
formula above (width innermost) for both directions and test a non-square case first.

Single-channel input (first layer of a grayscale network): when a convolution's input has one channel, the input is not
channel-blocked. Mesa writes it as unsigned bytes, one per pixel, column-major in its naming (for each `x` of width, each `y` up to
max(height, 16)), padding rows beyond the height with the zero point, and lets the CNA converter make it signed (section 11.3.2).
If additionally the output has one channel and no addition is fused, the tensor is copied unchanged.

## 10. Command submission

### 10.1 Model

- A task is one register-command list: the complete configuration of one hardware operation (one convolution, or one part of a
  convolution split to fit the convolution buffer, or one element-wise addition), ending with the command that starts the blocks.
- A job is a sequence of tasks that run one after another on the same core (to reuse weights left in the convolution buffer), with
  an interrupt after each task.
- The kernel runs one job per core at a time and picks any idle core for the next job.

### 10.2 Register command format

A register-command list is an array of little-endian 64-bit words. Each word writes one 32-bit value to one register:

| Bits | Field |
|------|-------|
| 63:48 | target: block select |
| 47:16 | 32-bit value to write |
| 15:0 | register offset within the core window (the offsets in the companion file) |

Target values: the block's domain value plus 1 (the low bit is set in every normal command; a decoder treats `target & ~1` as the
block):

| Block | Target |
|-------|--------|
| PC | 0x0101 |
| CNA | 0x0201 |
| CORE | 0x0801 |
| DPU | 0x1001 |
| DPU_RDMA | 0x2001 |
| PPU | 0x4001 |
| PPU_RDMA | 0x8001 |
| DDMA | 0x10001 (does not fit in 16 bits; never used) |
| SDMA | 0x20001 (likewise) |
| GLOBAL | 0x40001 (likewise) |

Each list ends with a four-word tail (the "extra amount" of 4 that the vendor driver also counts):

| Word | Single-task operation | Task of a split operation |
|------|-----------------------|---------------------------|
| n-4 | 0x0000000000000000 | PC_BASE_ADDRESS command (target 0x0101, offset 0x0010), value = IOVA of the next task's list |
| n-3 | PC_REGISTER_AMOUNTS command, value 0 | PC_REGISTER_AMOUNTS command, value = fetch amount of the next list (below) |
| n-2 | 0x0041000000000000 | same |
| n-1 | target 0x0081, offset 0x0008 (PC_OPERATION_ENABLE), value = block enable mask | same |

The TRM (as quoted by Mesa) requires a word with target 0x0041 before the operation-enable word, and gives
`0x0081_0000_007F_0008` as the word that sets the OP_EN of every block (CNA, CORE, ..., PPU_RDMA). The value of that last word is a
block mask with the layout of GLOBAL_OPERATION_ENABLE:

| Bit | Block |
|-----|-------|
| 0 | CNA |
| 1 | reserved |
| 2 | CORE |
| 3 | DPU |
| 4 | DPU_RDMA |
| 5 | PPU |
| 6 | PPU_RDMA |

Mesa uses 0x1D (CNA, CORE, DPU, DPU_RDMA) for a convolution and 0x18 (DPU, DPU_RDMA) for an element-wise addition. (Reading the
value as a block mask is an inference from the TRM quote and the two values used; unverified.)

Chained lists: for a split operation Mesa patches the tail of task i (not the last) so that word n-4 carries the next list's IOVA in
its value field and word n-3 carries `align((next_count - 4) / 2, 2)` where `next_count` is the number of words in the next list.
Whether the PC follows this chain by itself is not established: the Linux driver starts every task explicitly with its own
PC_BASE_ADDRESS and PC_REGISTER_AMOUNTS, and TASK_NUMBER = 1 (unverified; see Open gaps). A new driver should start each task
explicitly, as Linux does.

### 10.3 Starting a task (per core)

The registers are written over MMIO, in this order (Linux, `rocket_job.c`):

1. PC_BASE_ADDRESS = 0x00000001 (PC_SEL = 1).
2. CNA_S_POINTER = 0x0000000E | (0x10000000 * core_index), i.e. 0x0000000E, 0x1000000E or 0x2000000E for cores 0, 1, 2. The extra bit
   (bit 28 or 29) is reserved in the TRM; the vendor driver sets it and Linux copies that.
3. CORE_S_POINTER = the same value.
4. PC_BASE_ADDRESS = IOVA of the task's register-command list (16-byte aligned, so PC_SEL = 0).
5. PC_REGISTER_AMOUNTS = (regcmd_count + 1) / 2 - 1 (integer division), where regcmd_count is the number of 64-bit words in the list
   including the four tail words. The field is 16 bits, so a list may hold at most 131072 words.
6. PC_INTERRUPT_MASK = 0x00000300 (DPU_0 | DPU_1).
7. PC_INTERRUPT_CLEAR = 0x00000300.
8. PC_TASK_CON = 0x00007001 (bit 14 set, TASK_COUNT_CLEAR, TASK_PP_EN, TASK_NUMBER = 1).
9. PC_TASK_DMA_BASE_ADDR = 0.
10. PC_OPERATION_ENABLE = 1.

Before step 1 the job's address space must be attached to the core's IOMMU (section 9.1), the core must be powered and clocked, and
the caches of every input buffer cleaned.

The PC then fetches the list, writes each value into its target register, and the final word enables the blocks. When the DPU
finishes writing the output, DPU_0 or DPU_1 is raised (depending on the ping-pong group).

### 10.4 Completion and the next task

On the interrupt (section 14): write PC_OPERATION_ENABLE = 0 and PC_INTERRUPT_CLEAR = 0x1FFFF. If the job has more tasks, start the
next task with the full sequence of section 10.3 (again from step 1). Otherwise detach the address space from the core's IOMMU and
signal the job's completion fence.

### 10.5 Ordering and fences

Within a job, tasks run in order on one core. Between jobs there is no hardware synchronisation: Linux orders jobs through the
buffers they declare (a job waits for earlier writers of its input buffers and for earlier readers and writers of its output
buffers) and runs independent jobs on different cores in parallel. Each core has one fence timeline; a job's completion is
signalled from the interrupt of its last task.

Mesa submits, per network operation:

- if the weights fit in the convolution buffer with room to spare (section 11.5: "reuse weights"), one job with all the operation's
  tasks, so that tasks after the first can set WEIGHT_REUSE and skip re-reading the weights;
- otherwise one job per task, so that the tasks spread over the three cores.

Each job lists the operation's input tensor (and second input, for an addition) as read buffers and the output tensor as its write
buffer. Weight, bias and register-command buffers are not listed, since they never change after compilation. All jobs of an
inference go into one submit call.

## 11. Rendering and compute state

### 11.1 Operations

The drivers use the hardware for three network operations:

| Network operation | Hardware operation | Blocks enabled |
|-------------------|--------------------|----------------|
| 2D convolution (int8, per-tensor quantization, with bias, no dilation) | convolution (CONV_MODE 0) | CNA, CORE, DPU, DPU_RDMA |
| Depthwise convolution (input and output channels > 1) | convolution with CONV_MODE 3 | same |
| Average pooling (square odd filter up to 31, equal strides, no padding, same channel count) | depthwise convolution whose every weight is 1/(fw*fh) | same |
| Addition of two uint8 tensors of identical shape, no ReLU | either fused into the convolution that produces one operand (DPU element-wise stage), or a stand-alone element-wise task | CNA..DPU_RDMA, or DPU and DPU_RDMA only |

Addition fusion: an addition is folded into the convolution that produces one of its operands when that convolution has no fused
addition yet, the operand is read by nothing else and is not a network output, the other operand is not that convolution's own
input, and the other operand is produced earlier (or is an input). The convolution's output then becomes the addition's output, and
the other operand's producer, if it is a convolution, is marked as feeding an addition (that changes its register values, see
11.3). Otherwise a stand-alone element-wise task is emitted.

Mesa takes the convolution's x stride for both CONV_X_STRIDE and CONV_Y_STRIDE (and for the split arithmetic); a convolution with
unequal strides would be programmed wrongly, so a new driver should either reject it or program the two strides separately
(the latter is untested).

The PPU, the LUT, batch-normalisation stage, weight decompression, deconvolution, dilation, fully-connected mode and the other
precisions are present in the register database but unused; their encodings are not documented in the sources.

### 11.2 Register-command list for a convolution task

Mesa emits the commands below, in this order (`rkt_regcmd.c`). Symbols: `in`, `out`, `in2` are the operation's tensors (in2 = the
fused addition operand, if any); `t` is the task (section 11.5); `dw` = depthwise; `add` = an addition operand is fused into this
convolution or this convolution's output feeds a fused addition; `raw1` = the input has exactly one real channel. Field macros below
mean "value shifted into the field" as in the companion tables.

| # | Register | Value |
|---|----------|-------|
| 1 | CNA_CBUF_CON0 | DATA_BANK = t.input_banks, WEIGHT_BANK = t.weights_banks, WEIGHT_REUSE = 1 if task index > 0 and the operation reuses weights |
| 2 | CNA_DCOMP_REGNUM | 0 |
| 3 | CNA_DCOMP_CTRL | 0 |
| 4 | CNA_CONV_CON1 | OR of: if raw1, NONALIGN_DMA = 1, GROUP_LINE_OFF = 1, ARGB_IN = 8 (0x60008000); if dw, CONV_MODE = 3 (0x3); 0 if neither |
| 5 | DPU_S_POINTER | 0xE |
| 6 | DPU_RDMA_RDMA_S_POINTER | 0xE |
| 7 | CNA_CONV_CON1 | same as #4 (written twice) |
| 8 | CNA_CONV_CON2 | FEATURE_GRAINS = 50 + stride_y + 1 (empirical) |
| 9 | CNA_CONV_CON3 | CONV_X_STRIDE = stride_x, CONV_Y_STRIDE = stride_y |
| 10 | CNA_DATA_SIZE0 | DATAIN_WIDTH = t.input_width, DATAIN_HEIGHT = t.input_height |
| 11 | CNA_DATA_SIZE1 | DATAIN_CHANNEL_REAL = t.input_channels_real - 1, DATAIN_CHANNEL = t.input_channels |
| 12 | CNA_DATA_SIZE2 | DATAOUT_WIDTH = t.output_width |
| 13 | CNA_DATA_SIZE3 | DATAOUT_ATOMICS = t.output_width * t.output_height |
| 14 | CNA_WEIGHT_SIZE0 | kw * kh * t.input_channels * t.weights_kernels (total weight bytes) |
| 15 | CNA_WEIGHT_SIZE1 | kw * kh * t.input_channels (bytes per kernel) |
| 16 | CNA_WEIGHT_SIZE2 | WEIGHT_WIDTH = kw, WEIGHT_HEIGHT = kh, WEIGHT_KERNELS = t.weights_kernels |
| 17 | CNA_CBUF_CON0 | same as #1 |
| 18 | CNA_CBUF_CON1 | DATA_ENTRIES = t.input_data_entries |
| 19-23 | CNA_CVT_CON0..CON4 | input conversion, section 11.3.2 |
| 24 | CNA_FC_CON0 | 0 |
| 25 | CNA_FC_CON1 | 0 |
| 26 | CNA_PAD_CON0 | PAD_LEFT = t.pad_left, PAD_TOP = t.pad_top |
| 27 | CNA_FEATURE_DATA_ADDR | IOVA of the input tensor + t.input_offset |
| 28 | CNA_FC_CON2 | 0 |
| 29 | CNA_DMA_CON0 | WEIGHT_BURST_LEN = 15, DATA_BURST_LEN = 15 (0x000F000F) |
| 30 | CNA_DMA_CON1 | LINE_STRIDE = t.input_line_stride |
| 31 | CNA_DMA_CON2 | SURF_STRIDE = t.input_surface_stride |
| 32 | CNA_FC_DATA_SIZE0 | DMA_WIDTH = in.width (whole tensor, not the task), DMA_HEIGHT = t.input_height |
| 33 | CNA_FC_DATA_SIZE1 | DMA_CHANNEL = t.input_channels |
| 34 | CNA_DCOMP_CTRL | 0 |
| 35 | CNA_DCOMP_REGNUM | 0 |
| 36 | CNA_DCOMP_ADDR0 | IOVA of the weight buffer (the weight address register; decompression is off) |
| 37-52 | CNA_DCOMP_AMOUNT0..15 | 0 |
| 53 | CNA_CVT_CON5 | raw1: 0xFFFF; else 0 |
| 54 | CNA_PAD_CON1 | padding value, section 11.3.3 |
| 55 | CORE_MISC_CFG | QD_EN = 1, DW_EN = dw (0x1 or 0x3) |
| 56 | CORE_DATAOUT_SIZE_0 | DATAOUT_HEIGHT = t.output_height - 1, DATAOUT_WIDTH = t.output_width - 1 |
| 57 | CORE_DATAOUT_SIZE_1 | DATAOUT_CHANNEL = t.output_channels - 1 |
| 58 | CORE_CLIP_TRUNCATE | CLIP_TRUNCATE = truncate bits (section 11.4) |
| 59 | CORE offset 0x3030 | 0 (undocumented register) |
| 60 | DPU_FEATURE_MODE_CFG | BURST_LEN = 15, OUTPUT_MODE = 2, CONV_MODE = 3 if dw (0x1E4 or 0x1FC) |
| 61 | DPU_DATA_FORMAT | 0 |
| 62 | DPU_OFFSET_PEND | 0 |
| 63 | DPU_DST_BASE_ADDR | IOVA of the output tensor + t.output_offset |
| 64 | DPU_DST_SURF_STRIDE | DST_SURF_STRIDE = t.output_surface_stride (field at bits 31:4, so the register holds the surface size in bytes) |
| 65 | DPU_DATA_CUBE_WIDTH | t.output_width - 1 |
| 66 | DPU_DATA_CUBE_HEIGHT | t.output_height - 1 |
| 67 | DPU_DATA_CUBE_NOTCH_ADDR | 0 |
| 68 | DPU_DATA_CUBE_CHANNEL | ORIG_CHANNEL = real output channels - 1, CHANNEL = t.output_channels - 1 |
| 69 | DPU_BS_CFG | BS_ALU_ALGO = 2, BS_ALU_SRC = 1, BS_RELU_BYPASS = 1, BS_MUL_BYPASS = 1 (0x00020150): add the per-channel bias read from memory |
| 70-72 | DPU_BS_ALU_CFG, BS_MUL_CFG, BS_RELUX_CMP_VALUE | 0 |
| 73 | DPU_BS_OW_CFG | SIZE_E_0/1/2 = 1 each (0x124); dw: 3 each (0x36C) |
| 74 | DPU_BS_OW_OP | OW_OP = 0x80 - weight zero point (16 bits) |
| 75 | DPU_WDMA_SIZE_0 | CHANNEL_WDMA = t.output_channels - 1 |
| 76 | DPU_WDMA_SIZE_1 | HEIGHT_WDMA = t.output_height - 1, WIDTH_WDMA = t.output_width - 1 |
| 77 | DPU_BN_CFG | BN_RELU_BYPASS, BN_MUL_BYPASS, BN_ALU_BYPASS, BN_BYPASS (0x53) |
| 78-80 | DPU_BN_ALU_CFG, BN_MUL_CFG, BN_RELUX_CMP_VALUE | 0 |
| 81 | DPU_EW_CFG | no in2: EW_RELU_BYPASS, EW_OP_CVT_BYPASS, EW_LUT_BYPASS, EW_OP_BYPASS, EW_BYPASS (0x383); with in2: EW_CVT_TYPE = 1, EW_DATA_MODE = 1, EDATA_SIZE = 1, EW_ALU_ALGO = 2, EW_RELU_BYPASS, EW_LUT_BYPASS, EW_OP_SRC = 1 (0x904202C0) |
| 82 | DPU_EW_CVT_OFFSET_VALUE | no in2: 0; with in2: 0x80 - in2.zero_point |
| 83 | DPU_EW_CVT_SCALE_VALUE | no in2: EW_OP_CVT_SCALE = 1; with in2: section 11.4 |
| 84 | DPU_EW_RELUX_CMP_VALUE | 0 |
| 85 | DPU_OUT_CVT_OFFSET | out.zero_point - 0x80 (32-bit two's complement) |
| 86 | DPU_OUT_CVT_SCALE | OUT_CVT_SCALE, section 11.4 |
| 87 | DPU_OUT_CVT_SHIFT | OUT_CVT_SHIFT, section 11.4 |
| 88-95 | DPU_EW_OP_VALUE_0..7 | 0 |
| 96 | DPU_SURFACE_ADD | SURF_ADD = t.surfaces_per_row |
| 97 | DPU offset 0x40C4 | 0 (undocumented register) |
| 98-109 | DPU_LUT_ACCESS_CFG, LUT_ACCESS_DATA, LUT_CFG, LUT_INFO, LUT_LE_START, LUT_LE_END, LUT_LO_START, LUT_LO_END, LUT_LE_SLOPE_SCALE, LUT_LE_SLOPE_SHIFT, LUT_LO_SLOPE_SCALE, LUT_LO_SLOPE_SHIFT | 0 |
| 110 | DPU_RDMA_RDMA_DATA_CUBE_WIDTH | t.output_width - 1 |
| 111 | DPU_RDMA_RDMA_DATA_CUBE_HEIGHT | t.output_height - 1 |
| 112 | DPU_RDMA_RDMA_DATA_CUBE_CHANNEL | t.output_channels - 1 |
| 113 | DPU_RDMA_RDMA_SRC_BASE_ADDR | with in2: IOVA of in2 + t.output_offset; else 0 |
| 114 | DPU_RDMA_RDMA_BRDMA_CFG | BRDMA_DATA_USE = 1 (0x2): read the bias table |
| 115 | DPU_RDMA_RDMA_BS_BASE_ADDR | IOVA of the bias buffer |
| 116 | DPU_RDMA_RDMA_NRDMA_CFG | 0 |
| 117 | DPU_RDMA_RDMA_BN_BASE_ADDR | 0 |
| 118 | DPU_RDMA_RDMA_ERDMA_CFG | with in2: ERDMA_DATA_MODE = 1, ERDMA_DATA_SIZE = 1 (0x40000004); else ERDMA_DISABLE (0x1) |
| 119 | DPU_RDMA_RDMA_EW_BASE_ADDR | with in2: IOVA of in2 + t.output_offset + out.width * out.height * 16; else 0 |
| 120 | DPU_RDMA_RDMA_EW_SURF_STRIDE | with in2: EW_SURF_STRIDE = max(out.width * out.height, 12); else 0 |
| 121 | DPU_RDMA_RDMA_FEATURE_MODE_CFG | BURST_LEN = 15, plus MRDMA_DISABLE = 1 without in2 (0x7810) or COMB_USE = 5 with in2 (0x7D00); dw adds CONV_MODE = 3 (+0x6) |
| 122 | DPU_RDMA_RDMA_SRC_DMA_CFG | 0 |
| 123 | DPU_RDMA_RDMA_SURF_NOTCH | with in2: SURF_NOTCH_ADDR = notch (below); else 0 |
| 124 | DPU_RDMA_RDMA_PAD_CFG | 0 |
| 125 | DPU_RDMA_RDMA_WEIGHT | E/N/B/M weights = 1 each (0x01010101), read arbitration between the four RDMA clients |
| 126 | DPU_RDMA_RDMA_EW_SURF_NOTCH | with in2: EW_SURF_NOTCH = notch; else 0 |
| 127-130 | tail | section 10.2, enable mask 0x1D |

`notch = max(out.width * out.height, 12) + t.output_width * (out.height - t.output_height)`, except when the input width is 3,
where Mesa uses 15 (empirical).

### 11.3 Input side (CNA)

#### 11.3.1 Task sizes

For each task. These values are computed once from the whole operation, before the split; the split (section 11.5) then changes
only the task's input_height, output_width, output_height, DATAOUT_ATOMICS, offsets, paddings and bank counts. So `in.height` and
`out.height` below are always the whole tensor's heights, also in a split task (the strides describe the whole tensor in memory).

| Value | Formula |
|-------|---------|
| input_width | in.width; doubled if in.width = 8 and `add` (empirical); for raw1 with (output channels > 1 or `add`) at least 16 |
| input_channels | align(max(in.channels, 16), 16) |
| input_channels_real | in.channels |
| output_channels | align(max(out.channels, 32), 32); dw: doubled if out.channels <= 32, then aligned to 64 |
| weights_kernels | dw: 1; else align(out.channels, 2) |
| line_stride(w) | w * 16 bytes |
| input_line_stride | raw1 with (out.channels > 1 or `add`): max(in.width, 16); otherwise line_stride(in.width) / 4 (the field counts 4-byte units in this mode, unverified) |
| input_surface_stride | raw1 case: input_line_stride * (in.height - 1); otherwise input_line_stride * (in.height / 4 - 1), computed in floating point and truncated toward zero |
| output_surface_stride | line_stride(out.width) * out.height / 16 = out.width * out.height (written to bits 31:4, so bytes = 16 times that: one whole output surface) |
| input_data_entries | raw1: input_width * in.height; else if input_width = 40 and in.channels = 40: 40 (empirical); else ceil(input_width * 2 * ceil(in.channels / 16) / 8) |
| surfaces_per_row | out.width * out.height * 2; doubled again if dw |

Two rules in Mesa can never take effect and need not be implemented: a rule for 32 input channels with width 80 sits in the raw1
branch (which needs one channel), and a rule for input width 8 with `add` (halve input_line_stride, input_surface_stride = 112) tests
the width after the width-8 doubling above, which has already made it 16.

#### 11.3.2 Input conversion (CVT)

Normal input (already signed in memory): CVT_CON0 = DATA_SIGN | CVT_TYPE | CVT_BYPASS (0xB), CVT_CON1..CON4 = CVT_SCALEn = 1
(0x00010000 each), CVT_CON5 = 0.

Single-channel unsigned input (raw1): CVT_CON0 = CVT_TRUNCATE_0..3 = t, CVT_CONn (n = 1..4) = CVT_SCALE = s, CVT_OFFSET = 65408
(-128 as 16 bits), CVT_CON5 = 0xFFFF; where t = 14 and s = 16384, or t = 15 and s = 32388 when `add`. With t = 14 and s = 16384 the
converter computes `(x - 128) * 16384 >> 14`, turning uint8 into int8 (the exact order of offset, scale and truncation is NVDLA's;
unverified).

#### 11.3.3 Padding value (CNA_PAD_CON1)

Applied in this order, the last matching rule wins:

1. If kw >= 3 and the input zero point is 0: 0xFFFF8080; else input zero point - 0x80 (two's complement).
2. If `add`: 0xFFFFFF80.
3. If dw and the input zero point is 0x8B: 0x0B0B.

(Rules 1 and 3 are empirical.)

### 11.4 Output requantization (DPU)

The accumulator holds `sum((x - 128 - (zp_in - 128)) * (w - zp_w)) + bias` in effect; the DPU scales it to the output.

Bias table (DPU_RDMA reads one 32-bit value per output channel, little-endian, at BS_BASE_ADDR):

    bias_hw[oc] = (bias[oc] - corr[oc]) / 2^truncate_bits     (signed 32-bit division, rounding toward zero)
    corr[oc]    = sum over kx, ky, ic of (w[oc][kx][ky][ic] - zp_w) * (zp_in - 0x80)
                  (depthwise: sum over kx, ky of (w[0][kx][ky][oc] - zp_w) * (zp_in - 0x80))

`w` here are the original uint8 weights. The bias buffer holds exactly `out.channels` (real count) 32-bit entries, while the
DPU is programmed with the padded channel count; Mesa's buffers are at least one 4 KiB page, so the extra reads stay inside the
allocation (whether the hardware reads the padded entries at all is unverified).

`truncate_bits` (CORE_CLIP_TRUNCATE) is 1 when the weight scale, as a float32 bit pattern, is one of 0x3A88323F, 0x3C0060DE,
0x3C06022D, 0x3C1642E3, 0x3C1E3F51, 0x3C5C8AA8, 0x3C615E93, 0x3C7326A2, 0x3C783013, 0x3D1748E6, 0x3D282992, 0x3D2E87AE, 0x3D77F5F6,
0x3A9A5956, 0x3CAEBC56, and 0 otherwise. This list was found by matching the vendor stack on test models; the real rule (the
accumulator is 34 bits for int8 and must be rounded to the 32-bit path into the DPU) is not known. Mesa also raises truncate_bits by
one (and recomputes the biases) while, for any output channel, the bound
`m = (bias[oc] - corr[oc] + 255 * 255 * kw * kw) / 2^truncate_bits` needs more than 32 bits by the estimate
`ceil(log2(|m|)) + 1`; Mesa notes that this estimate never exceeds about 19 bits in practice, so the rule does not fire.

Output scale, without a fused addition:

    ratio = in.scale * w.scale / out.scale                (float32)
    b     = bit pattern of ratio
    shift = 142 - (b >> 23)              [= 127 + 31 - 32 + 16 - biased exponent]
    if truncate_bits > 0: shift = shift - 1
    scale = ((b >> 9) & 0x7FFF) + 1
    if scale < 0x4000: scale = scale | 0x4000
    OUT_CVT_SCALE = scale, OUT_CVT_SHIFT = shift - 1, OUT_CVT_OFFSET = out.zero_point - 0x80

With a fused addition, the convolution result is first combined with the second operand by the element-wise stage:

    add_ratio = in2.scale / (in.scale * w.scale);  b = its bit pattern
    add_shift = 142 - (b >> 23)
    add_scale = (b >> 9) & 0x7FFF;  if add_scale < 0x4000: add_scale |= 0x4000
    EW_CVT_SCALE_VALUE = (EW_OP_CVT_SHIFT = add_shift - 1) | (EW_OP_CVT_SCALE = add_scale)
    EW_CVT_OFFSET_VALUE = 0x80 - in2.zero_point
    output scale: as above (same ratio, same truncation adjustment, same +1 and 0x4000 rules)

Both formulas follow QNNPACK's requantization; NVDLA's element-wise precision chapter describes the stages.

### 11.5 Splitting a convolution to fit the convolution buffer

Constants: 12 banks, 256 entries per bank, 128 bytes per entry, 8 feature atomics (of 16 bytes) per entry.

1. Entries per input row ("slice"): `atoms = ceil(in.channels / 16)`, `last = atoms % 8`,
   `entries = (atoms / 8) * in.width + (last == 3 ? in.width : ceil(last * in.width / 8))`.
2. Input banks needed: `ceil(entries * in.height / 256)`.
3. Weight banks needed: `bytes = kw * kh * in.channels * (dw ? 1 : out.channels)`, `banks = ceil(ceil(bytes / 128) / 256) + 1` (the
   extra bank is empirical).
4. If `weight_banks + 1 < 12`: the weights stay resident ("reuse weights"); available input banks = 12 - weight_banks, weight banks =
   weight_banks. Otherwise: no reuse, available input banks = 7, weight banks = 5.
5. If the input fits (input banks needed <= available): one task covering the whole tensor with DATA_BANK = input banks needed,
   WEIGHT_BANK = 12 - input banks needed, all four paddings, output width and height = the output tensor's, DATAOUT_ATOMICS = output
   width * output height, offsets 0. Done.
6. Otherwise split by rows. `slices = floor(256 * available_input_banks / entries)`. Task 0 covers input rows 0 to slices - 1 with
   pad_top, pad_left, pad_right.
7. Starting from row `kh - pad_top - 1`, repeat while the row is below in.height: advance the row by the stride until it passes the
   previous task's bottom row, then step back one stride; the new task's top row is `min(row, prev_bottom) - (kh - 1) + stride`, its
   bottom row `top + slices - 1`, with pad_left and pad_right. If the bottom reaches `in.height - 1`, clamp it, give this task
   pad_bottom and stop; otherwise set the row to `top + kh - 1` and continue.
8. Drop the last task if its top row is at or beyond in.height or its bottom row is at or beyond in.height + pad_bottom.
9. For consecutive tasks, overlap = `prev.bottom - cur.top + 1` if positive (the previous task "retains" that many rows), else 0.
10. For each task: clamp bottom to in.height - 1; `input_height = bottom - top + 1`;
    `output_width = (input_width + pad_left + pad_right - kw) / stride + 1`;
    `output_height = (input_height + pad_top + pad_bottom - kh) / stride + 1`; DATAOUT_ATOMICS = output_width * output_height;
    `input_offset = line_stride(in.width) * top`; `output_offset = line_stride(out.width) * (sum of earlier tasks' output heights)`;
    DATA_BANK and WEIGHT_BANK = the available counts from step 4.

The offsets are added to the input and output base addresses (rows of the first 16-channel surface; later surfaces follow at the
surface stride).

### 11.6 Weight layout

Weights are int8 (`w - 0x80`) in a buffer of `kw * kh * OC' * align(IC', 32) * 2` bytes, where `IC' = align(max(IC, 16), 16)` and
`OC' = align(OC, 2)` (1 for depthwise). The order, outermost first:

1. output-channel group `oc1` = 0 .. ceil(OC' / 32) - 1
2. input-channel group `ic1` = 0 .. ceil(IC' / G) - 1, with G = 32 (64 for depthwise)
3. `kx` = 0 .. kw - 1
4. `ky` = 0 .. kh - 1
5. `oc2` = 0 .. min(OC', 32) - 1
6. `ic2` = 0 .. min(IC', G) - 1

with `oc = oc1 * 32 + oc2` and `ic = ic1 * G + ic2`. For each position: skip it entirely (write nothing) if real OC > 2 and
`oc >= align(OC, 2)`; write 0 if `oc >= OC`; if `ic >= IC` write `zp_w - 0x80` only when `ic2 < 16` or `IC % 32 > 16`, otherwise
write nothing; else write `w[oc][kx][ky][ic] - 0x80`. (The skipped positions make the stream shorter than the buffer.) The
convolution reads this buffer from CNA_DCOMP_ADDR0 with decompression off.

Average pooling as depthwise convolution: every weight is 0x90 (uint8, i.e. 16 above the zero point 0x80), the weight scale is
`1 / (fw * fh * 16)`, the biases are 0 with scale `in.scale * weight_scale`.

### 11.7 Element-wise addition task

For an addition that could not be fused, Mesa emits (DPU and DPU_RDMA only, enable mask 0x18):

| Register | Value |
|----------|-------|
| DPU_S_POINTER, DPU_RDMA_RDMA_S_POINTER | 0xE |
| DPU_FEATURE_MODE_CFG | BURST_LEN = 15, OUTPUT_MODE = 2, FLYING_MODE = 1 (0x1E5): input comes from memory through DPU_RDMA, not from CORE |
| DPU_DATA_FORMAT | BS_MUL_SHIFT_VALUE_NEG = bs_shift |
| DPU_OFFSET_PEND | 0 |
| DPU cube (DST_BASE_ADDR ... DATA_CUBE_CHANNEL) | output IOVA, output_surface_stride, width - 1, height - 1, notch 0, ORIG_CHANNEL = CHANNEL = align(out.channels, 16) - 1 |
| DPU_BS_CFG | BS_ALU_ALGO = 2, BS_RELU_BYPASS (0x20040) |
| DPU_BS_ALU_CFG | 0x80 - in.zero_point |
| DPU_BS_MUL_CFG | BS_MUL_OPERAND = bs_scale, BS_MUL_SHIFT_VALUE = bs_shift |
| DPU_BS_RELUX_CMP_VALUE | 0 |
| DPU_BS_OW_CFG | OD_BYPASS (0x2) |
| DPU_BS_OW_OP | 0 |
| DPU_WDMA_SIZE_0/1, BN block | as for a convolution |
| DPU_EW_CFG | 0x904202C0 (as for a fused addition) |
| DPU_EW_CVT_OFFSET_VALUE | 0x80 - in2.zero_point |
| DPU_EW_CVT_SCALE_VALUE | EW_OP_CVT_SHIFT = ew_shift, EW_OP_CVT_SCALE = ew_scale |
| DPU_EW_RELUX_CMP_VALUE | 0 |
| DPU_OUT_CVT_OFFSET/SCALE/SHIFT | out.zero_point - 0x80, out_scale, out_shift |
| EW_OP_VALUE_0..7, SURFACE_ADD, 0x40C4, LUT | 0, SURF_ADD = output_surface_stride, 0, 0 |
| DPU_RDMA cube | width - 1, height - 1, channels - 1 |
| DPU_RDMA_RDMA_SRC_BASE_ADDR | IOVA of the first input |
| BRDMA_CFG, BS_BASE_ADDR, NRDMA_CFG, BN_BASE_ADDR | 0 |
| DPU_RDMA_RDMA_ERDMA_CFG | 0x40000004 |
| DPU_RDMA_RDMA_EW_BASE_ADDR | IOVA of the second input |
| DPU_RDMA_RDMA_EW_SURF_STRIDE | output_surface_stride |
| DPU_RDMA_RDMA_FEATURE_MODE_CFG | BURST_LEN = 15, FLYING_MODE = 1 (0x7801) |
| SRC_DMA_CFG, SURF_NOTCH, PAD_CFG | 0 |
| DPU_RDMA_RDMA_WEIGHT | 0x01010101 |
| DPU_RDMA_RDMA_EW_SURF_NOTCH | 0 |

Scale computation: each input is brought to the larger input scale `m = max(in.scale, in2.scale)`, enters the adder multiplied by
2^14, and the sum is scaled to the output:

    to_fixed(r): (f, e) = frexp(r) with f in [0.5, 1); scale = round(f * 32768); shift = 15 - e;
                 if scale == 32768: scale = 16384, shift = shift - 1      (the multipliers are signed 16-bit)
    (bs_scale, bs_shift) = to_fixed(in.scale / m);   bs_shift -= 14
    (ew_scale, ew_shift) = to_fixed(in2.scale / m);  ew_shift -= 14
    (out_scale, out_shift) = to_fixed(m / out.scale); out_shift += 14

Output surface stride for this task: `out.width * 16 * out.height / 16`.

## 12. Display

Not applicable.

## 13. Video and other engines

Not applicable; the NPU is the engine. The PPU (pooling) block is not used by the drivers (average pooling is done as a depthwise
convolution), so its programming is not documented beyond the register list.

## 14. Interrupts

One interrupt per core, shared with that core's IOMMU. Handling:

1. Fast handler: read PC_INTERRUPT_RAW_STATUS. Report DMA_READ_ERROR (bit 12) and DMA_WRITE_ERROR (bit 13) if set (Linux only
   warns; there is no recovery beyond the job timeout). If neither DPU_0 (bit 8) nor DPU_1 (bit 9) is set, the interrupt is not the
   NPU's (it may be the IOMMU's): return "not handled". Otherwise write PC_INTERRUPT_MASK = 0 and defer to the thread.
2. Thread (under the per-core lock): write PC_OPERATION_ENABLE = 0, PC_INTERRUPT_CLEAR = 0x1FFFF. If the running job has another
   task, start it (section 10.3, which re-enables the mask). Otherwise detach the IOMMU, signal the job fence, drop the power
   reference.

Because only DPU completion is enabled, every task must end in the DPU. A task that ends in the PPU would need PPU_0/PPU_1 enabled
instead (unverified; no driver does this).

## 15. Power, clocks, thermal, reset

### 15.1 Runtime power

- Resume: enable `aclk`, `hclk`, `npu`, `pclk` (the power domain and the IOMMU are handled by their own drivers; the IOMMU must be
  resumed before the core).
- Suspend: refuse while the core has a job queued or running; otherwise disable the four clocks.
- Autosuspend delay 50 ms, so the core stays up between frames of a video pipeline.
- System suspend forces runtime suspend; resume forces runtime resume.

No frequency or voltage scaling and no thermal handling are implemented by the NPU drivers: the NPU clock stays at the 200 MHz the
device tree assigns through SCMI, and no NPU OPP table exists in the device tree.

Thermal: the device tree has an `npu-thermal` zone on TSADC (0xFEC00000) channel 6 with a single critical trip at 115 degrees C
(hysteresis 0, no polling, no passive trip and no cooling device). Reaching it shuts the system down through the generic thermal
framework; nothing throttles the NPU before that. The OTP (efuse) has an `npu-leakage` cell at byte 0x28 (1 byte), which no driver
here reads; it would feed a leakage-based voltage selection in an OPP scheme (unverified).

### 15.2 Hang detection and recovery

A job that has not completed 500 ms after it started is considered hung. Recovery for that core:

1. Stop accepting new work for the core.
2. If the core is powered: PC_INTERRUPT_MASK = 0, PC_INTERRUPT_CLEAR = 0x1FFFF.
3. Wait for any running interrupt handler to finish.
4. Detach the core's IOMMU and forget the running job.
5. Assert `srst_a` and `srst_h` together, wait 10 microseconds, release both.
6. Drop the running job's power reference; restart the queue.

No registers need to be restored after the reset. Linux neither re-runs the hung job nor signals its completion fence itself (in
this kernel version the fence is left to the generic scheduler); a new driver should complete the hung job with an error so that
waiters do not block forever.

## 16. Quirks and workarounds

| Quirk | Condition | Handling |
|-------|-----------|----------|
| Per-core reserved bit in CNA_S_POINTER and CORE_S_POINTER | every task start | set bit 28 on core 1, bit 29 on core 2 (0x10000000 * index), as the vendor driver does; marked reserved in the TRM |
| PC_BASE_ADDRESS written with 1 first | every task start | write 0x1 before the S_POINTER writes, then the real address |
| Interrupt clear covers 17 bits | interrupt handling and reset | write 0x1FFFF, as the vendor driver does |
| DPU interrupt only | every task | only DPU_0/DPU_1 are enabled; the task must end in the DPU |
| IOMMU AUTO_GATING bit 31 | IOMMU enable | must be set or the IOMMU can block |
| IOMMU stale page fault from firmware | IOMMU enable | acknowledge with COMMAND = 5 before requesting stall |
| CONV_CON1 written twice, CBUF_CON0 written twice | every convolution | as the vendor stream does |
| FEATURE_GRAINS = 51 + stride_y | every convolution | empirical |
| Extra weight bank | CBUF split | add one bank to the computed weight banks |
| Input width 8 with a fused addition | convolution | double input_width (Mesa's further "halve the line stride, surface stride 112" rule never applies, section 11.3.1) |
| Width 40 with 40 channels | convolution | DATA_ENTRIES = 40 |
| Input width 3 with a fused addition | convolution | notch = 15 |
| Padding-value special cases | convolution | section 11.3.3 |
| Truncation by weight-scale list | convolution | section 11.4 |
| Single-channel input | convolution | unsigned input converted by CVT, CVT_CON5 = 0xFFFF |
| Depthwise output channels | convolution | doubled when <= 32 and aligned to 64; BS_OW_CFG sizes 3 |
| Known failing models (Mesa CI) | - | single layers fail in Inception v1 (2), SSDLite MobileDet (2), MoveNet Lightning and Thunder (1 each), PoseNet MobileNet v1 (15) and YOLOX nano (84); the whole networks of those models, of SSD MobileNet v2 and of DeepLab v3 (which Mesa cannot even compile) fail |

## 17. Kernel-to-user interface

Linux `accel/rocket`, version 1.0, device `/dev/accel/accelN`, driver name `rocket`. Ioctl numbers are DRM driver ioctls (base 0x40).
Every structure is little-endian with natural alignment.

| Ioctl | Nr | Direction | Number | Structure size |
|-------|----|-----------|--------|----------------|
| ROCKET_CREATE_BO | 0x00 | read/write | 0xC0186440 | 24 |
| ROCKET_SUBMIT | 0x01 | write | 0x40186441 | 24 |
| ROCKET_PREP_BO | 0x02 | write | 0x40106442 | 16 |
| ROCKET_FINI_BO | 0x03 | write | 0x40086443 | 8 |

Buffers are released with the generic GEM close ioctl and mapped with `mmap` on the device file at the returned offset.

`drm_rocket_create_bo`:

| Offset | Type | Field | Direction |
|--------|------|-------|-----------|
| 0 | u32 | size | in: bytes |
| 4 | u32 | handle | out: GEM handle |
| 8 | u64 | dma_address | out: NPU address (IOVA) of the buffer, private to this file, valid while the handle lives |
| 16 | u64 | offset | out: offset to pass to mmap |

The buffer is shmem-backed, pinned, mapped read-write in the file's IOMMU domain at a 4 KiB-aligned address.

`drm_rocket_prep_bo` (begin CPU access):

| Offset | Type | Field |
|--------|------|-------|
| 0 | u32 | handle |
| 4 | u32 | reserved, must be 0 (else EINVAL) |
| 8 | s64 | timeout_ns: absolute deadline in CLOCK_MONOTONIC nanoseconds; 0 means poll |

Waits (interruptibly) until no job is writing the buffer, then makes the CPU's view coherent (invalidates). Returns ETIMEDOUT when
the wait times out, EBUSY when the buffer is busy and the absolute timeout had already passed on entry (a poll), EINTR/ERESTARTSYS on
a signal, ENOENT for an unknown handle, EINVAL for a nonzero reserved field. The cache maintenance is done even when the wait failed.
Mesa passes INT64_MAX (wait forever) and calls FINI_BO only after mapping for writing.

`drm_rocket_fini_bo` (end CPU access): `u32 handle`, `u32 reserved` (must be 0). Cleans the CPU caches so the NPU sees CPU writes.

`drm_rocket_submit`:

| Offset | Type | Field |
|--------|------|-------|
| 0 | u64 | jobs: pointer to an array of drm_rocket_job |
| 8 | u32 | job_count (0 returns success immediately) |
| 12 | u32 | job_struct_size (>= 40, else EINVAL; allows larger future structures) |
| 16 | u64 | reserved, must be 0 |

`drm_rocket_job`:

| Offset | Type | Field |
|--------|------|-------|
| 0 | u64 | tasks: pointer to an array of drm_rocket_task |
| 8 | u64 | in_bo_handles: pointer to u32 handles the job reads |
| 16 | u64 | out_bo_handles: pointer to u32 handles the job writes |
| 24 | u32 | task_count (must be > 0) |
| 28 | u32 | task_struct_size (>= 8) |
| 32 | u32 | in_bo_handle_count |
| 36 | u32 | out_bo_handle_count |

`drm_rocket_task`:

| Offset | Type | Field |
|--------|------|-------|
| 0 | u32 | regcmd: IOVA of the task's register-command list, 16-byte aligned |
| 4 | u32 | regcmd_count: number of 64-bit commands, 1 to 131072, including the four tail words |

Jobs are scheduled in dependency order (implicit fences on the listed buffers) on any core; all tasks of a job run in order on one
core. In this kernel version an error in one job (bad task, unknown handle) is not reported by the submit call, which returns 0 as
long as the job array could be copied; the failing job is simply dropped. A new interface should report it.

For reference, the vendor (`rknpu`) interface used by Rockchip's own stack (header in Mesa, `rknpu_ioctl.h`) passes per-task
`enable_mask`, `int_mask`, `int_clear`, `regcfg_amount`, `regcfg_offset` and `regcmd_addr` (a packed 40-byte structure: u32 flags,
op_idx, enable_mask, int_mask, int_clear, int_status, regcfg_amount, regcfg_offset, u64 regcmd_addr), a `core_mask` and up to five
per-core task ranges, job modes (PC = 1, non-blocking = 2, ping-pong = 4, fence in = 8, fence out = 16), and actions for frequency,
voltage, bandwidth counters and power. Its `regcfg_amount` excludes the four tail words (`RKNPU_PC_DATA_EXTRA_AMOUNT` = 4).

## 18. Implementation checklist

1. Power: bring up the NPU, NPUTOP (and NPU1/NPU2) domains with their regulators, enable the four clocks of a core, release its two
   resets. Read PC_VERSION and PC_VERSION_NUM and check they are not all-ones (bus alive).
2. IOMMU: build one directory and page tables, enable the core's IOMMU instance(s) with the sequence of section 9.2, map a test
   buffer, check STATUS bit 0.
3. Interrupt: install the shared handler; check that an unrelated (IOMMU) interrupt is passed on.
4. First task: hand-build a register-command list for a 1x1 convolution on a 16-channel 4x4 input with 32 output channels (section
   11.2), start it (section 10.3), wait for DPU_0/DPU_1, compare the output with a CPU reference (requantization of section 11.4).
5. Layouts: test the feature-map conversion both ways, channel counts that are not multiples of 16, single-channel input, odd output
   channel counts.
6. Depthwise convolution and strides 2; padding on all sides.
7. Split convolutions: a large input that needs several tasks; check row overlap and output offsets; weight reuse across tasks.
8. Fused and stand-alone additions.
9. Multi-core: run independent jobs on all three cores at once (check the per-core S_POINTER bit and per-core IOMMU attach).
10. Recovery: submit a list with a bad address (IOMMU fault) or no tail and check that the 500 ms timeout, reset pulse and queue
    restart work, and that the next job succeeds.
11. Runtime PM: idle the device, let it autosuspend, then submit again.
12. Networks: run the TFLite models of Mesa CI (MobileNet v1/v2, SSD, Inception) and compare with a CPU run.

## 19. Open gaps

- Nothing here was checked on hardware by us; the facts come only from the two drivers and the device tree.
- The PC_VERSION/PC_VERSION_NUM values of RK3588 cores are not recorded (unverified).
- PC_SEL (PC_BASE_ADDRESS bit 0), the meaning of writing 1 before the address, bit 14 of PC_TASK_CON, PC_TASK_DMA_BASE_ADDR, multi-task
  mode (TASK_NUMBER > 1) and PC_TASK_STATUS are not explained in the sources (unverified).
- The reserved per-core bit (28/29) in CNA/CORE S_POINTER is copied from the vendor driver without explanation (unverified).
- The tail words with targets 0x0041 and 0x0081 are only described by a TRM quote; reading the 0x0081 value as a GLOBAL_OPERATION_ENABLE
  mask is an inference (unverified).
- Whether the PC follows the in-list PC_BASE_ADDRESS/PC_REGISTER_AMOUNTS chain that Mesa patches into split tasks, and why that
  amount uses `align((count - 4) / 2, 2)` while the kernel uses `(count + 1) / 2 - 1`, is not known (unverified). Linux starts each
  task explicitly, which works regardless.
- Ping-pong semantics (S_POINTER, S_STATUS) are taken from NVDLA by analogy (unverified for this chip).
- Enumerated field values are missing from the database: precisions (IN_PRECISION, PROC_PRECISION, OUT_PRECISION), CONV_MODE (only 0
  = direct and 3 = depthwise are used), OUTPUT_MODE (2 used), ALU_ALGO (2 used for add), EW_DATA_MODE, EDATA_SIZE, COMB_USE (5 used),
  BRDMA_DATA_USE, burst lengths, ARGB_IN (8 used), and all PPU, LUT, BN, DCOMP, FC, deconvolution and dilation fields.
- Two written offsets (CORE 0x3030, DPU 0x40C4) are not in the database (meaning unknown).
- Units of CNA_DMA_CON1/CON2 strides (Mesa divides by 4 in one case and not in the other) and of DATA_ENTRIES are inferred from Mesa's
  formulas only (unverified).
- Many Mesa constants are empirical: FEATURE_GRAINS, the extra weight bank, the width-8/width-40/width-3 cases, padding values, the
  weight-scale truncation list, the 7/5 bank split. Some test models still fail (section 16).
- Non-square tensors are not exercised: Mesa's width/height naming is transposed relative to NHWC, and its input and output
  converters disagree on which spatial axis is innermost (section 9.4); unverified which one the hardware expects.
- Unequal x/y convolution strides are never programmed (Mesa uses the x stride for both).
- DDMA/SDMA registers (QoS, outstanding counts, AXI attributes, arbitration) and the vendor bandwidth counters at 0x8010-0x803C are
  never programmed; their reset values and safe settings are unknown. On core 0 the CPU page at +0x9000 is an IOMMU instance, which
  conflicts with SDMA's place in the database (unverified).
- Why core 0 has two IOMMU instances (0xFDAB9000 and 0xFDABA000) is not explained; both must be programmed.
- No DVFS, no OPP table and no NPU clock other than the fixed 200 MHz SCMI rate are in the sources; the SCMI protocol to change it
  belongs to the platform firmware documentation. The only thermal limit is the device tree's 115 degrees C critical trip (section
  15.1); how the `npu-leakage` OTP cell would be used is unverified.
- The NPU Cortex-M0 MCU in the NPUTOP domain is unused and undocumented (only its clocks, resets and QoS block are known).
- Other Rockchip NPUs (RK3576, RK3568, RV1106 and similar) are not covered. RK3582 boards enable all three cores; whether every
  RK3582 has three working cores is unverified.
- Linux's submit ioctl ignores per-job errors (section 17), and Linux leaves a timed-out job's fence to the scheduler (section 15.2).
- The DPU reads the bias table with the padded channel count while Mesa writes only the real count (section 11.4); whether the
  hardware reads the padding entries is unverified.
- The power-domain sequence of section 4.4 is the generic Rockchip PMU procedure; nothing NPU-specific beyond the bit positions,
  clocks and QoS blocks is known.

