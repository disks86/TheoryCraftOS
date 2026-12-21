# Qualcomm Adreno A2xx (A200, A201, A205, A220, A225)

Hardware reference for the first Adreno generation: the 3D core Qualcomm took over from AMD (Imageon "Yamato" and "Leia"). It
covers the register interface, the PM4 command processor, the single-level GPU MMU, GMEM tiling and the A20x hardware binning
path, and the shader instruction set. Long tables are in companion files:

| File | Contents |
|---|---|
| [AdrenoA2xx.Registers.md](AdrenoA2xx.Registers.md) | Every register of the A2XX and AXXX (CP) domains with fields, the texture fetch constant, all referenced enumerations, the per-chip register dump ranges |
| [AdrenoA2xx.Commands.md](AdrenoA2xx.Commands.md) | Type-3 opcodes valid on A2xx, VGT event numbers, draw initiator, packet payload layouts |
| [AdrenoA2xx.Isa.md](AdrenoA2xx.Isa.md) | Shader encoding: CF, ALU and fetch instruction bit layouts, all opcodes with operations |
| [AdrenoA2xx.PerfCounters.md](AdrenoA2xx.PerfCounters.md) | Performance counter groups, their select/LO/HI registers and every countable |

Related shared documents: [AdrenoCommandStream.md](AdrenoCommandStream.md) (PM4 packet framing common to all Adreno
generations), [AdrenoA3xx.md](AdrenoA3xx.md) (the next generation, which keeps the AXXX CP register block),
[Ir3ShaderIsa.md](Ir3ShaderIsa.md) (the A3xx+ shader ISA, unrelated to the A2xx one), [DisplayMdpDpu.md](DisplayMdpDpu.md)
(the separate display controller), [AdrenoGmu.md](AdrenoGmu.md) (A6xx+ power microcontroller; A2xx has none).

## 1. Scope and identification

### Chips

| Name | Family | Chip ID | GPU_ID (revn) | GMEM | Firmware (PM4 / PFP) | Typical SoC | Source of the entry |
|---|---|---|---|---|---|---|---|
| A200 | Yamato, A20x (ADRENO_2XX_GEN1) | 0x02000000 | 200 | 256 KiB | `yamato_pm4.fw` / `yamato_pfp.fw` | i.MX53 (`amd,imageon-200.0`); Qualcomm parts (unverified) | Linux, Mesa |
| A201 | Yamato, A20x | 0x02000001 | 201 | 128 KiB | `yamato_pm4.fw` / `yamato_pfp.fw` | i.MX51 (`amd,imageon-200.1`) | Linux, Mesa |
| A205 | Yamato, A20x | 0x020005ff (Mesa; the patch byte 0xff matches any patch level) | 205 | 256 KiB | not listed (unverified) | not named in the sources (unverified) | Mesa only |
| A220 | Leia, A22x (ADRENO_2XX_GEN2) | 0x02020000 | 220 | 512 KiB | `leia_pm4_470.fw` / `leia_pfp_470.fw` | not named in the sources (unverified) | Linux, Mesa |
| A225 | Leia, A22x | 0x02020506 (Linux, exact match) | 225 | 512 KiB | `a225_pm4.fw` / `a225_pfp.fw` | MSM8960 v3 | Linux, Mesa |

Mesa's own table writes the A200, A220 and A225 chip IDs as 0x020000ff, 0x020200ff and 0x020205ff (patch byte 0xff = any
patch level); only the A201 entry carries an exact ID.

- The chip ID is `core << 24 | major << 16 | minor << 8 | patch`. The GPU has no register that reports it to the driver;
  it comes from the device tree (below). "A20x" means GPU_ID 200-209 (Mesa's test; Linux uses the GEN1 family of the
  matched entry, i.e. A200/A201) and "A22x" everything else in this generation; most differences in this document are A20x
  versus A22x. Mesa picks the A22x primitive table (which adds LINELOOP) for GPU_ID 220 and above.
- Linux matches the chip ID exactly, so it drives only the four IDs above. MSM8960 v2 silicon (A225 patch level other than 6)
  needed different firmware and is not supported. A205 has no Linux entry (unverified whether the Linux code would work on it).
- `RBBM_PERIPHID1/2` (0x03f9/0x03fa) and `RBBM_PATCH_RELEASE` (0x0001) exist, but no driver reads them for identification;
  their contents are not documented (unverified).

### Device-tree identification

| Item | Value |
|---|---|
| Compatible | `amd,imageon-200.0` (A200, i.MX53), `amd,imageon-200.1` (A201, i.MX51), followed by `amd,imageon`; Qualcomm parts use `qcom,adreno-XYZ.W` plus `qcom,adreno`. The binding pattern for the AMD names is `amd,imageon-200.[0-1]`. |
| Chip ID from the compatible | `XYZ.W` gives rev = XYZ; core = rev / 100, major = (rev % 100) / 10, minor = rev % 10, patch = W. `qcom,adreno-%08x` (a literal chip ID) and a legacy `qcom,chipid` property are also accepted. |
| reg | One MMIO range; reg-name `kgsl_3d0_reg_memory` (Linux maps it by that name). i.MX5x: 0x30000000, size 0x20000. |
| interrupts | One line; interrupt-name `kgsl_3d0_irq`. i.MX5x: interrupt 12. |
| clocks | `core_clk` (core) and `mem_iface_clk` (memory interface) on i.MX5x. Linux enables every listed clock; it sets the frequency on the clock named `core`, or on the legacy name `core_clk` when no `core` clock exists. |

## 2. Sources

All facts come from these reference trees (read-only, not copied):

- Mesa 27.0.0-devel, commit 3a97c266 (`/home/cschaefer/Documents/GitHub/reference/mesa`):
  - `src/freedreno/registers/adreno/a2xx.xml`, `adreno_common.xml`, `adreno_pm4.xml`, `a2xx_perfcntrs.json` (register,
    packet and enumeration databases; source of the companion tables).
  - `src/freedreno/ir2/instr-a2xx.h`, `src/freedreno/ir2/disasm-a2xx.c` (instruction encoding).
  - `src/freedreno/common/freedreno_devices.py`, `freedreno_dev_info.py`, `src/freedreno/common/freedreno_pm4.h`.
  - `src/freedreno/decode/cffdec.c` (command stream decoder).
  - `src/freedreno/fdl/freedreno_layout.h` (A2xx pitch rules).
  - `src/gallium/drivers/freedreno/a2xx/`: `fd2_emit.c`, `fd2_gmem.c`, `fd2_draw.c`, `fd2_program.c`, `fd2_texture.c`,
    `fd2_resource.c`, `fd2_util.c`, `fd2_blend.c`, `fd2_rasterizer.c`, `fd2_zsa.c`, `fd2_screen.c`, `fd2_context.c`,
    `fd2_query.c`, `ir2.c`, `ir2_nir.c`, `ir2_assemble.c`, `ir2_ra.c`, `ir2_private.h`.
  - `src/gallium/drivers/freedreno/freedreno_gmem.c`, `freedreno_draw.h`, `freedreno_util.h`.
- Linux 7.4-rc7, commit 21eda3ea (`/home/cschaefer/Documents/GitHub/reference/linux`):
  - `drivers/gpu/drm/msm/adreno/a2xx_gpu.c`, `a2xx_gpu.h`, `a2xx_gpummu.c`, `a2xx_catalog.c`, `adreno_gpu.c`,
    `adreno_gpu.h`, `adreno_device.c`.
  - `drivers/gpu/drm/msm/msm_gpu.h`, `msm_ringbuffer.h`, `msm_io_utils.c`.
  - `drivers/gpu/drm/msm/registers/adreno/a2xx.xml` (identical to Mesa's except the dimension variants of texture dword 2).
  - `Documentation/devicetree/bindings/display/msm/gpu.yaml`, `arch/arm/boot/dts/nxp/imx/imx51.dtsi`, `imx53.dtsi`.

No public hardware manual exists. Names such as `UNKNOWN_2010` or `A220_RB_LRZ_VSC_CONTROL` are reverse-engineered labels.

## 3. Hardware overview

The core is a unified-shader design of the AMD R400/Xenos family. Blocks and their register prefixes:

| Block | Prefix | Role |
|---|---|---|
| Register backbone | `RBBM_` | Register bus, soft reset, interrupt aggregation (`MASTER_INT_SIGNAL`), clock gating overrides, idle status |
| Command processor | `CP_` | PM4 front end. Two micro engines: PFP (prefetch parser) and ME (micro engine), each loaded with its own microcode. Ring buffer, two indirect-buffer levels, scratch registers |
| Memory hub | `MH_` | Arbiter between the GPU clients (CP, VGT, TC, RB, PA) and the AXI bus; contains the GPU MMU (`MH_MMU_`) and a memory protection unit (`MH_MMU_MPU_`) |
| Vertex grouper/tessellator | `VGT_` | Index fetch, vertex reuse, primitive assembly; bin IDs for binning |
| Primitive assembly | `PA_CL_`, `PA_SU_`, `PA_SC_` | Clipper, setup unit, scan converter (scissors, window offset, MSAA, visibility query) |
| Sequencer | `SQ_` | Shader thread control: program addresses, constant files, flow control, interpolators |
| Shader export | `SX_` | Export of shader results |
| Texture | `TC_`, `TP0_`, `TCM_`, `TCF_`, `TCR_` | Texture cache, pipe, fetch and return |
| Render backend | `RB_` | Colour/depth/stencil in GMEM (EDRAM), blending, resolve copies to memory |
| Visibility stream | `VSC_`, `A220_VSC_` | Bin size and pipe registers (A22x; Mesa does not use them) |

Key facts:

- GMEM (called EDRAM in register names) is on-chip memory of 128-512 KiB. All rendering goes to GMEM; the RB copies a
  finished tile to system memory ("resolve", `RB_MODECONTROL.EDRAM_MODE = EDRAM_COPY`). GMEM is addressed by offset; it is not in
  the GPU virtual address space.
- Shaders are stored on-chip in the instruction store and loaded with `CP_IM_LOAD_IMMEDIATE` (or `CP_IM_LOAD`); they are not
  executed from memory.
- Shader constants (ALU constants, fetch constants, boolean and loop constants) are an on-chip file written through
  `CP_SET_CONSTANT`.
- One render target (`max_rts = 1`); 16- and 24/8-bit depth formats; the drivers do not expose MSAA (`PA_SC_AA_CONFIG` and
  `RB_SURFACE_INFO.MSAA_SAMPLES` exist and are used for the A20x fast clear only).
- Addresses everywhere are 32-bit GPU virtual addresses.
- Mesa's device-info table for the generation: GMEM alignment 32x32 pixels, tile alignment 32x32, maximum tile width 512,
  no maximum tile height, 8 visibility pipes, wave granularity 2, thread-size base 8.

## 4. Bus resources

- One MMIO register BAR. Register offsets in this document and the companions are dword indices; byte address = BAR +
  4 x offset. Registers are 32 bits wide and accessed with 32-bit loads and stores only.
- The register space has these regions (inferred from the databases):

| Dword offsets | Contents |
|---|---|
| 0x0000-0x03ff | RBBM, MH (0x0040-0x0047 MMU), CP microcode ports (0x00c0/0x00c1 PFP), CP ring and control (0x01c0-0x01ff), RBBM status and interrupts (0x0390-0x03ff) |
| 0x0440-0x047f | CP performance counters, indirect-buffer state, `CP_STAT` |
| 0x0578-0x0587 | CP scratch registers 0-7 (0x0578-0x057f); 0x0580-0x0587 appear only in the Linux dump lists, contents unknown **(unverified)** |
| 0x05c0-0x05d0 | `RBBM_STATUS` (0x05d0) |
| 0x0600-0x0614 | ME event registers |
| 0x0a40-0x0a54 | MH arbiter, interrupts, MH performance counters, client interface |
| 0x0c00-0x0fff | VSC, VGT, PA, SQ, SX, TC/TP and RB global registers and their performance counters |
| 0x2000-0x23ff | Context registers (RB, PA, VGT, SQ draw state). Written through `CP_SET_CONSTANT` type 4 |
| 0x2400-0x27ff | Appears in the Linux register dump lists as a copy of 0x2000-0x23ff, believed to be the second context bank **(unverified)** |
| 0x4000-0x47ff | `SQ_CONSTANT_0`: ALU constant file (4 dwords per vec4) |
| 0x4800-0x48ff | `SQ_FETCH_0`: texture and vertex fetch constants |
| 0x4900-0x4907 | `SQ_CF_BOOLEANS`: boolean constants (bits) |
| 0x4908-... | `SQ_CF_LOOP`: loop constants |

  The sizes of the last four windows are inferred from the constant usage below **(unverified)**.
- Interrupts: one line (the trigger type is not stated in the sources **(unverified)**). Causes are aggregated in
  `MASTER_INT_SIGNAL` (Section 14).
- DMA: the GPU masters the bus only through the MH, using GPU virtual addresses translated by the MH MMU (Section 9).
- No PCI configuration; this is a platform device.

## 5. Register reference

The full register list with every field and enumeration is in [AdrenoA2xx.Registers.md](AdrenoA2xx.Registers.md). The
database records neither access type nor reset values; the table below gives the access the drivers use for the registers
that matter to a kernel driver. W = written, R = read, R/W1C-style = read, then cleared by writing the value to a separate
clear register.

| Offset | Register | Access | Driver use |
|---|---|---|---|
| 0x0001 | RBBM_PATCH_RELEASE | R | Not used |
| 0x003b | RBBM_CNTL | W | 0x00004442 at init (kgsl uses 0x0000ffff on A20x). Field meaning unknown |
| 0x003c | RBBM_SOFT_RESET | W/R | 0xffffffff then 0 at init; 1, read back, 0 on recovery |
| 0x0040 | MH_MMU_CONFIG | W | MMU enable and per-client translation behaviour |
| 0x0041 | MH_MMU_VA_RANGE | W | VA_BASE [31:12] (the base address itself, low 12 bits zero) and NUM_64KB_REGIONS [11:0] |
| 0x0042 | MH_MMU_PT_BASE | W | Physical address of the page table |
| 0x0043 | MH_MMU_PAGE_FAULT | R | Faulting address/info, read in the MH interrupt |
| 0x0044 | MH_MMU_TRAN_ERROR | W | Physical address of a 32-byte scratch area used for faulting translations |
| 0x0045 | MH_MMU_INVALIDATE | W | Bit 0 invalidate all, bit 1 invalidate TC; write 3 after every page-table change |
| 0x0046/0x0047 | MH_MMU_MPU_BASE / MH_MMU_MPU_END | W | Physical range the GPU may access; Linux writes 0 and 0xfffff000 |
| 0x00c0/0x00c1 | CP_PFP_UCODE_ADDR / CP_PFP_UCODE_DATA | W | PFP microcode upload port (address auto-increments) |
| 0x01c0 | CP_RB_BASE | W | Ring buffer GPU address |
| 0x01c1 | CP_RB_CNTL | W | Ring size and flags |
| 0x01c3 | CP_RB_RPTR_ADDR | W | Memory address for read-pointer write-back (not used by Linux: `NO_UPDATE`) |
| 0x01c4 | CP_RB_RPTR | R | Current read pointer in dwords |
| 0x01c5 | CP_RB_WPTR | W | Write pointer in dwords; writing it kicks the CP |
| 0x01d5 | CP_QUEUE_THRESHOLDS | W | 0x000C0804 |
| 0x01f2 | CP_INT_CNTL | W | CP interrupt enables |
| 0x01f3 | CP_INT_STATUS | R | CP interrupt causes |
| 0x01f4 | CP_INT_ACK | W | Write the causes to clear them |
| 0x01f6 | CP_ME_CNTL | W | Bit 28 HALT; bit 29 BUSY (read) |
| 0x01f8 | CP_ME_RAM_WADDR | W | ME microcode upload address |
| 0x01fa | CP_ME_RAM_DATA | W | ME microcode upload data (auto-increments) |
| 0x01fc | CP_DEBUG | W | 0x02000000 (MIU_128BIT_WRITE_ENABLE) before the ME upload |
| 0x039b | RBBM_DEBUG | W | 0x00080000 at init (the vendor driver does not set it); meaning unknown |
| 0x039c/0x039d | RBBM_PM_OVERRIDE1/2 | W | Clock-gating overrides per block (a set bit keeps that clock running) |
| 0x03b4 | RBBM_INT_CNTL | W | RBBM interrupt enables |
| 0x03b5 | RBBM_INT_STATUS | R | RBBM interrupt causes |
| 0x03b6 | RBBM_INT_ACK | W | Clear RBBM causes |
| 0x03b7 | MASTER_INT_SIGNAL | R | Which block raised the interrupt |
| 0x0444 | CP_PERFMON_CNTL | W | Perf counter mode |
| 0x0458-0x045b | CP_IB1_BASE, CP_IB1_BUFSZ, CP_IB2_BASE, CP_IB2_BUFSZ | R | Hang detection: current indirect-buffer address and remaining size |
| 0x047f | CP_STAT | R | CP sub-block busy bits |
| 0x0578-0x057f | CP_SCRATCH_REG0-7 | R/W | Written by the command stream; Linux puts the fence sequence number in REG2, Mesa puts markers in REG6/7 and query data in REG4 |
| 0x05d0 | RBBM_STATUS | R | Busy bits; bit 31 GUI_ACTIVE is the idle test |
| 0x0a40 | MH_ARBITER_CONFIG | W | Arbitration parameters and client enables |
| 0x0a42 | MH_INTERRUPT_MASK | W | MH interrupt enables |
| 0x0a43 | MH_INTERRUPT_STATUS | R | MH interrupt causes |
| 0x0a44 | MH_INTERRUPT_CLEAR | W | Clear MH causes |
| 0x0a54 | MH_CLNT_INTF_CTRL_CONFIG1 | W | 0x00032f07 on A22x only; meaning unknown |
| 0x0d01 | SQ_FLOW_CONTROL | W | 0x18000000 on A225 only; meaning unknown |
| 0x0d02 | SQ_INST_STORE_MANAGMENT | W | INST_BASE_PIX [11:0], INST_BASE_VTX [27:16]: split of the instruction store |
| 0x0d34 | SQ_INT_CNTL | W | 0 (shader interrupts unused) |
| 0x0e00 | TC_CNTL_STATUS | W | Bit 0 L2_INVALIDATE: invalidate the texture cache |
| 0x0e1e | TP0_CHICKEN | W | 2 (Mesa); meaning unknown |
| 0x0f01 | RB_BC_CONTROL | W | RB back-end control (A20x value in Section 7) |
| 0x0f02 | RB_EDRAM_INFO | W | GMEM size code: log2(GMEM size / 16 KiB), i.e. 3 = 128 KiB, 4 = 256 KiB, 5 = 512 KiB |
| 0x21f6/0x21f7 | SQ_PS_PROGRAM / SQ_VS_PROGRAM | W | Program base/size registers; written 0 at init (fields in the companion) |

Field details for the most important control registers (all from the database):

- `CP_RB_CNTL`: BUFSZ [5:0] = log2(ring size in 8-byte units); BLKSZ [13:8] = log2(read-pointer update block in 8-byte
  units); BUF_SWAP [17:16]; POLL_EN [20]; NO_UPDATE [27] (do not write the read pointer to memory); RPTR_WR_EN [31].
- `CP_INT_CNTL`/`CP_INT_STATUS`/`CP_INT_ACK` bits: 19 SW_INT, 23 T0_PACKET_IN_IB (by its name, a forbidden type-0 packet in an
  indirect buffer; exact trigger unverified, see Section 10), 24 OPCODE_ERROR, 25 PROTECTED_MODE_ERROR (forbidden
  register write), 26 RESERVED_BIT_ERROR, 27 IB_ERROR, 29 IB2_INT, 30 IB1_INT, 31 RB_INT (raised by `CP_INTERRUPT` with 0x80000000).
- `RBBM_INT_CNTL` bits: 0 RDERR (read of an invalid register), 1 DISPLAY_UPDATE, 19 GUI_IDLE.
- `MASTER_INT_SIGNAL` bits: 5 MH, 26 SQ, 30 CP, 31 RBBM.
- `MH_INTERRUPT_*` bits: 0 AXI_READ_ERROR, 1 AXI_WRITE_ERROR, 2 MMU_PAGE_FAULT.
- `RBBM_STATUS`: CMDFIFO_AVAIL [4:0], TC_BUSY 5, HIRQ/CPRQ/CFRQ/PFRQ_PENDING 8-11, VGT_BUSY_NO_DMA 12, RBBM_WU_BUSY 14,
  CP_NRT_BUSY 16, MH_BUSY 18, MH_COHERENCY_BUSY 19, SX_BUSY 21, TPC_BUSY 22, SC_CNTX_BUSY 24, PA_BUSY 25, VGT_BUSY 26,
  SQ_CNTX17_BUSY 27, SQ_CNTX0_BUSY 28, RB_CNTX_BUSY 30, GUI_ACTIVE 31.
- `MH_MMU_CONFIG`: MMU_ENABLE 0, SPLIT_MODE_ENABLE 1, then a 2-bit behaviour field per client: RB_W [5:4], CP_W [7:6],
  CP_R0..R4 [9:8]..[17:16], VGT_R0 [19:18], VGT_R1 [21:20], TC_R [23:22], PA_W [25:24]. Values: 0 BEH_NEVR (never
  translate), 1 BEH_TRAN_RNG (translate addresses inside the VA range), 2 BEH_TRAN_FLT (meaning unverified).
- `MH_ARBITER_CONFIG`: SAME_PAGE_LIMIT [5:0], SAME_PAGE_GRANULARITY 6, L1_ARB_ENABLE 7, L1_ARB_HOLD_ENABLE 8, L2_ARB_CONTROL 9,
  PAGE_SIZE [12:10], TC_REORDER_ENABLE 13, TC_ARB_HOLD_ENABLE 14, IN_FLIGHT_LIMIT_ENABLE 15, IN_FLIGHT_LIMIT [21:16], client
  enables CP 22, VGT 23, TC 24, RB 25, PA 26.
- `RBBM_PM_OVERRIDE1`: one bit per block clock, bit 0 RBBM_AHBCLK ... bit 31 MH_TCROQ_SCLK (full list in the companion).
  `RBBM_PM_OVERRIDE2` has twelve such bits: 0 PA_REG_SCLK, 1 PA_PA_SCLK, 2 PA_AG_SCLK, 3 VGT_REG_SCLK, 4 VGT_FIFOS_SCLK,
  5 VGT_VGT_SCLK, 6 DEBUG_PERF_SCLK, 7 PERM_SCLK, 8-11 GC_GA_GMEM0..3 (so 0x00000fff, which Mesa writes, forces all of
  them on). A set bit keeps that clock running (override of the automatic gating).
- `RB_COPY_CONTROL`: COPY_SAMPLE_SELECT [2:0], DEPTH_CLEAR_ENABLE 3, CLEAR_MASK [7:4]. `RB_COPY_DEST_OFFSET`: X [12:0],
  Y [25:13]. `CLEAR_COLOR` (0x220b): RED [7:0], GREEN [15:8], BLUE [23:16], ALPHA [31:24].
- `VGT_CURRENT_BIN_ID_MIN/MAX` (0x2207/0x2203): COLUMN [2:0], ROW [5:3], GUARD_BAND_MASK [8:6].
- `SQ_VS_CONST`/`SQ_PS_CONST`: BASE [8:0], SIZE [20:12], both in vec4 constants. `SQ_PS_PROGRAM`/`SQ_VS_PROGRAM`:
  BASE [11:0], SIZE [23:12].

## 6. Access patterns

- Plain 32-bit MMIO. No indexed register windows except the microcode ports (`CP_ME_RAM_WADDR`/`DATA`,
  `CP_PFP_UCODE_ADDR`/`DATA`), whose address auto-increments on each data write, and the debug pair
  `CP_STATE_DEBUG_INDEX`/`DATA` (0x01ec/0x01ed, unused).
- Context registers (0x2000-0x23ff) and the constant files are normally written from the command stream with
  `CP_SET_CONSTANT`, so that the CP orders them with draws. A direct MMIO write to them races with the GPU and is only safe
  while the GPU is idle.
- Writing `CP_RB_WPTR` is the doorbell. Ensure the ring contents are visible to the GPU (write barrier, and cache clean if the
  ring is cached) before the write.
- Poll loops (Linux busy-polls the register with no delay between reads, for up to 1000 ms each):

| Wait | Condition | Timeout | On timeout |
|---|---|---|---|
| Ring drained | `CP_RB_RPTR` == software write pointer | 1000 ms | Report a hang |
| GPU idle | `RBBM_STATUS` bit 31 (GUI_ACTIVE) = 0 | 1000 ms | Report; Linux does not reset here |
| From the command stream | `CP_WAIT_REG_EQ` on `RBBM_STATUS` with a mask | none (the CP waits) | GPU hang, caught by the hang check |

- Hang detection (Linux): a timer runs every 250 ms while jobs are outstanding (the default period of 500 ms, halved
  because A2xx supports the progress check below). On each tick:
  1. If the completed fence (memptrs + 4) differs from the value seen at the last tick, record it, reset the retry count and
     continue.
  2. Otherwise, if jobs newer than the fence are outstanding, read `CP_IB1_BASE`, `CP_IB1_BUFSZ`, `CP_IB2_BASE` and
     `CP_IB2_BUFSZ`. If any of the four differs from the previous tick's sample (and fewer than 3 retries have been used),
     count a retry and treat the GPU as still progressing; else declare a hang and recover (Section 15).
  3. Re-arm the timer while work is pending, and process completed fences in case an interrupt was lost.
- `CP_RB_RPTR` is read from the register (the ring has `NO_UPDATE` set, so no memory copy is kept).

## 7. Initialization

Prerequisites: clocks on (Section 15), firmware files read (Section 8), the page table allocated (Section 9), a 32 KiB ring
buffer and a small "memptrs" buffer (read pointer at byte 0, fence at byte 4) mapped in the GPU address space.

Hardware init sequence (Linux; values exact):

1. `CP_ME_CNTL` = 0x10000000 (HALT). Halting before the microcode upload avoids upload problems on A20x.
2. `RBBM_PM_OVERRIDE1` = 0xfffffffe, `RBBM_PM_OVERRIDE2` = 0xffffffff (keep the block clocks on during reset).
3. `RBBM_SOFT_RESET` = 0xffffffff; wait 30 ms; `RBBM_SOFT_RESET` = 0. (The vendor driver writes 0x00000001 instead of
   0xffffffff after the first reset on A22x.)
4. A225 only: `SQ_FLOW_CONTROL` = 0x18000000.
5. `RBBM_CNTL` = 0x00004442.
6. `MH_MMU_MPU_BASE` = 0x00000000; `MH_MMU_MPU_END` = 0xfffff000.
7. `MH_MMU_CONFIG` = 0x01555551: MMU_ENABLE and BEH_TRAN_RNG (1) for all eleven clients.
8. `MH_MMU_VA_RANGE` = 0x01000fff: VA base 0x01000000 (16 MiB), 0xfff regions of 64 KiB, so the GPU VA window is
   0x01000000-0x10feffff.
9. `MH_MMU_PT_BASE` = page-table physical address; `MH_MMU_TRAN_ERROR` = page-table physical address + 262080 (the end of the
   table; 32-byte aligned).
10. `MH_MMU_INVALIDATE` = 0x00000003.
11. `MH_ARBITER_CONFIG` = 0x07c8e590: SAME_PAGE_LIMIT 16, L1_ARB_ENABLE, L1_ARB_HOLD_ENABLE, PAGE_SIZE 1, TC_REORDER_ENABLE,
    TC_ARB_HOLD_ENABLE, IN_FLIGHT_LIMIT_ENABLE, IN_FLIGHT_LIMIT 8, and the CP, VGT, TC, RB, PA client enables.
12. A22x only: `MH_CLNT_INTF_CTRL_CONFIG1` = 0x00032f07.
13. `SQ_VS_PROGRAM` = 0; `SQ_PS_PROGRAM` = 0.
14. `RBBM_PM_OVERRIDE1` = 0; `RBBM_PM_OVERRIDE2` = 0 (clock gating on again; the vendor values may be 0x200 on MSM8960 and
    0x80 or 0x1a0 on A22x **(unverified)**).
15. `RBBM_DEBUG` = 0x00080000.
16. `RBBM_INT_CNTL` = 0x00000001 (RDERR).
17. `CP_INT_CNTL` = 0xcf800000 (T0_PACKET_IN_IB, OPCODE_ERROR, PROTECTED_MODE_ERROR, RESERVED_BIT_ERROR, IB_ERROR, IB1_INT,
    RB_INT).
18. `SQ_INT_CNTL` = 0.
19. `MH_INTERRUPT_MASK` = 0x00000007.
20. `RB_EDRAM_INFO` = 3, 4 or 5 for 128, 256 or 512 KiB of GMEM (the value i with 16 KiB << i = GMEM size).
21. Software ring state: read pointer 0, write pointer 0; clear memptrs.
22. `CP_RB_CNTL` = 0x0800020c: BUFSZ 12 (32 KiB / 8 = 4096 = 2^12), BLKSZ 2 (32 bytes / 8 = 4 = 2^2), NO_UPDATE.
23. `CP_RB_BASE` = ring GPU address.
24. ME microcode: if dword 1 of the PM4 file is 0, the firmware is the legacy kind without protected-mode support; disable
    protection (step 28 dword 15 and step 29). `CP_DEBUG` = 0x02000000. `CP_ME_RAM_WADDR` = 0. Write dwords 1 to n-1 of the file to
    `CP_ME_RAM_DATA` in order (dword 0 is not uploaded).
25. PFP microcode: `CP_PFP_UCODE_ADDR` = 0; write dwords 1 to n-1 of the PFP file to `CP_PFP_UCODE_DATA`.
26. `CP_QUEUE_THRESHOLDS` = 0x000c0804 (CSQ_IB1_START 4, CSQ_IB2_START 8, CSQ_ST_START 12).
27. `CP_ME_CNTL` = 0 (start the micro engines).
28. Write `CP_ME_INIT` to the ring (type-3 opcode 0x48, 18 payload dwords):

| Dword | Value | Meaning |
|---|---|---|
| 0 | 0x000003ff | All of the following fields are present (bits 9:0) |
| 1 | 0 | Real-time stream processing off (ignored) |
| 2 | 0 | 2D/3D implicit synchronization (ignored) |
| 3 | 0x0000 | `RB_SURFACE_INFO` - 0x2000 |
| 4 | 0x0080 | `PA_SC_WINDOW_OFFSET` - 0x2000 |
| 5 | 0x0100 | `VGT_MAX_VTX_INDX` - 0x2000 |
| 6 | 0x0180 | `SQ_PROGRAM_CNTL` - 0x2000 |
| 7 | 0x0200 | `RB_DEPTHCONTROL` - 0x2000 |
| 8 | 0x0280 | `PA_SU_POINT_SIZE` - 0x2000 |
| 9 | 0x0300 | `PA_SC_LINE_CNTL` - 0x2000 |
| 10 | 0x0380 | `PA_SU_POLY_OFFSET_FRONT_SCALE` - 0x2000 |
| 11 | 0x80000180 (A220, A20x) or 0x80000300 (A225) | Vertex and pixel shader start addresses in the instruction store, in instructions (3 dwords each); the low field is the pixel-shader start, as in `SQ_INST_STORE_MANAGMENT` **(field split unverified)** |
| 12 | 1 | Maximum contexts |
| 13 | 0 | Write-confirm interval; the CP waits interval x 16 clocks between polls |
| 14 | 0 | NQ and external memory swap |
| 15 | 0x200001f2, or 0 without protection | Protected-mode error checking; 0x1f2 is the offset of `CP_INT_CNTL` |
| 16 | 0 | Header dumping off, dump address |
| 17 | 0 | Header dump size |

   Dwords 3-10 are the offsets of the first register of the eight 0x80-dword context register blocks; the CP uses them to
   shadow context state.
29. Unless protection is disabled: `CP_SET_PROTECTED_MODE` (0x5f) with payload 1.
30. Write `CP_RB_WPTR`.
31. Wait for idle (Section 6). A failure here fails the init.

Per-context 3D state that a user-mode driver emits at the start of every command buffer (Mesa's restore sequence; values
exact, `SET_CONSTANT reg` means `CP_SET_CONSTANT` type 4 for that register):

1. A20x: `RB_BC_CONTROL` = 0x1c004046 (ACCUM_TIMEOUT_SELECT 3, DISABLE_LZ_NULL_ZCMD_DROP, ENABLE_CRC_UPDATE,
   ACCUM_DATA_FIFO_LIMIT 8, MEM_EXPORT_TIMEOUT_SELECT 3) by type-0 write; SET_CONSTANT `PA_SC_VIZ_QUERY` = 0x20 (VIZ_QUERY_ID 16,
   needed for unknown reasons); `VGT_VERTEX_REUSE_BLOCK_CNTL` = 2; `VGT_OUT_DEALLOC_CNTL` = 2.
   A22x: `VGT_VERTEX_REUSE_BLOCK_CNTL` = 0x3b.
2. `CP_PERFMON_CNTL` = 0 (1 to enable perf counters); `RBBM_PM_OVERRIDE1/2` = 0xffffffff, 0x00000fff (perf counters do not
   count without these); `TP0_CHICKEN` = 2.
3. `CP_INVALIDATE_STATE` 0x00007fff.
4. `SQ_VS_CONST` = 0x00100020 (BASE 0x20, SIZE 0x100); `SQ_PS_CONST` = 0x000e0120 (BASE 0x120, SIZE 0xe0). Units are vec4
   constants: the VS uses constants 32-287, the PS 288-511.
5. `VGT_MAX_VTX_INDX` = 0xffffffff, `VGT_MIN_VTX_INDX` = 0, `VGT_INDX_OFFSET` = 0.
6. `SQ_CONTEXT_MISC` = SC_SAMPLE_CNTL(CENTERS_ONLY); `SQ_INTERPOLATOR_CNTL` = 0xffffffff.
7. `PA_SC_AA_CONFIG` = 0, `PA_SC_LINE_CNTL` = 0, `PA_SC_WINDOW_OFFSET` = 0.
8. `RB_MODECONTROL` = EDRAM_MODE(COLOR_DEPTH = 4); `RB_SAMPLE_POS` = 0x88888888; `RB_COLOR_DEST_MASK` = 0xffffffff.
9. `RB_COPY_DEST_INFO` = FORMAT(COLORX_4_4_4_4) | WRITE_RED | WRITE_GREEN | WRITE_BLUE | WRITE_ALPHA.
10. `SQ_WRAPPING_0` = 0, `SQ_WRAPPING_1` = 0.
11. `CP_SET_DRAW_INIT_FLAGS` 0.
12. `CP_WAIT_REG_EQ` [0x000005d0, 0x00000000, 0x5f601000, 0x00000001]: wait until `RBBM_STATUS` bits 12, 21, 22, 24-28, 30
    (VGT_BUSY_NO_DMA, SX, TPC, SC, PA, VGT, SQ contexts, RB) read 0.
13. `SQ_INST_STORE_MANAGMENT` = 0x00000180 (type-0 write); `CP_INVALIDATE_STATE` 0x00000300; `CP_SET_SHADER_BASES`
    0x80000180.
14. `CP_SET_CONSTANT` with header 0x00000000 (ALU constants, offset 0) and 12 dwords: absolute constants C0 = (0, 0, 0, 0),
    C1 = (20000.0, 1.0, 0.5, 0.0), C2 = (2.0, 0.75, 0.375, 0.25). Their purpose is unknown **(unverified)**; the A20x binning
    shader reads C1.
15. `RB_COLOR_MASK` = all four write bits; `RB_BLEND_RED/GREEN/BLUE/ALPHA` = 0, 0, 0, 0xff.
16. `PA_CL_VTE_CNTL` = VTX_W0_FMT | all six VPORT_*_ENA bits.

## 8. Firmware

- Two microcode files per chip, from the Linux firmware tree: PM4 (ME) and PFP. Names are in the Section 1 table. Linux
  tries `qcom/<name>` (direct load), then `<name>` (legacy location, direct load), then `qcom/<name>` through the user-mode
  helper; the first location that works is remembered and used for later files.
- Format: little-endian array of 32-bit words, no container.
  - PM4 file: word 0 is not uploaded (believed to be a header/size word **(unverified)**). Word 1 is a version: 0x20xxxx for
    A200, 0x220xxx for A220, 0x225xxx for A225 in new files, 0 in old files. Old files lack protected-mode support. Words 1 to
    n-1 are the microcode.
  - PFP file: word 0 is not uploaded; word 5 is reported as the version. Words 1 to n-1 are the microcode.
- Load procedure: steps 24-27 of Section 7, with the ME halted. The upload ports have no completion handshake.
- If the PM4 version word is 0: skip `CP_SET_PROTECTED_MODE` and write 0 in `CP_ME_INIT` dword 15.
- MSM8960 v2 (A225 at a patch level other than 6) needs different microcode, not available to Linux.
- No signature, no secure boot, no separate GMU or SQE firmware on this generation.

## 9. Memory management

### GPU MMU (MH MMU)

A single-level page table that translates one window of GPU virtual addresses for the clients selected in `MH_MMU_CONFIG`.

| Parameter | Value |
|---|---|
| Virtual window | 0x01000000 to 0x01000000 + 0xfff x 64 KiB - 1 = 0x10feffff (`MH_MMU_VA_RANGE` = 0x01000fff) |
| Page size | 4 KiB |
| Entries | 0xfff x 16 = 65520, one 32-bit entry per page |
| Table size | 262080 bytes, physically contiguous, zeroed; followed by a 32-byte area whose address goes in `MH_MMU_TRAN_ERROR` |
| Entry format | bits 31:12 physical page address; bit 0 write allowed; bit 1 read allowed; 0 = not mapped |
| Index | (VA - 0x01000000) / 4096 |
| Invalidate | `MH_MMU_INVALIDATE` = 3 (ALL and TC) after any change; no wait is needed by the Linux driver |

- Map: for each 4 KiB page write `phys | 1 (if writable) | 2 (if readable)`. Unmap: write 0. Then invalidate.
- A translation miss or a permission failure raises `MH_INTERRUPT_STATUS.MMU_PAGE_FAULT`; `MH_MMU_PAGE_FAULT` holds fault
  information (its field layout is not documented **(unverified)**). Writes of faulting accesses are believed to go to the
  `TRAN_ERROR` area **(unverified)**.
- There is one table for the whole GPU: no per-process address spaces and no table switching from the command stream (Linux
  keeps a single shared VM for all processes on A2xx).
- The MPU (`MH_MMU_MPU_BASE`/`END`) bounds physical accesses; Linux opens it to the whole 32-bit range.
- All GPU addresses in packets, fetch constants and registers are 32-bit virtual addresses inside the window.

### GMEM

- 128, 256 or 512 KiB of on-chip memory, addressed by byte offset in registers such as `RB_COLOR_INFO.BASE` and
  `RB_DEPTH_INFO.DEPTH_BASE` (4 KiB units, value >> 12). Size is reported to user mode as GMEM_SIZE; GMEM_BASE reads 0x100000
  but is not meaningful for A2xx.
- Surfaces are placed in GMEM at offsets aligned to 32 KiB (A20x when a fast clear is used) or 16 KiB, in Mesa's layout
  (page_align x 4 KiB with page_align 8 or 4).

### Surface layout in memory (as used by Mesa)

- Row pitch: multiple of 32 pixels; for mip level > 0 rounded up to a power of two (in bytes).
- Rows per level: height aligned to 32; for level > 0 rounded up to a power of two.
- Level size: pitch x rows rounded up to 4096 bytes; levels are consecutive; within a level, depth slices and array layers
  follow each other at the level size.
- The texture constant gives the level 0 address in `BASE_ADDRESS` and the level 1 address in `MIP_ADDRESS` (both 4 KiB
  aligned); the hardware derives the other levels with the rules above **(the derivation is unverified; Mesa only follows it)**.
- A tiled layout exists (`SQ_TEX_0.TILED`, `RB_COLOR_INFO.LINEAR` = 0, `RB_COPY_DEST_INFO.LINEAR` = 0). By default Mesa
  keeps every surface linear; only with its experimental tiling debug option does it tile render-target-capable resources
  (never cube maps or 3D textures). The tile address mapping is not described anywhere **(unverified)**, so a new driver
  should use linear surfaces (`SQ_TEX_0.TILED` = 0, LINEAR = 1 in `RB_COLOR_INFO` and `RB_COPY_DEST_INFO`).
- Pitch formulas (bytes, cpp = bytes per block): pitch0 = align(width_in_blocks x cpp, 32 x cpp). Level n > 0:
  next_power_of_two(align(max(pitch0 >> n, 1), 32 x cpp)). Rows of level n: align(max(height_in_blocks >> n, 1), 32), then
  rounded up to a power of two for n > 0. Level size = align(pitch x rows, 4096); level n starts at the sum of the earlier
  levels' sizes x depth(level) x array size.
- Resolve destination (`RB_COPY_DEST_BASE`) must be 4 KiB aligned and `RB_COPY_DEST_PITCH` is in units of 32 pixels.

## 10. Command submission

General PM4 framing is in [AdrenoCommandStream.md](AdrenoCommandStream.md); the A2xx specifics:

- Packet headers:
  - Type 0 (register write): `(count - 1) << 16 | register`, register in bits 14:0, count in bits 29:16 (14 bits); followed by
    count values written to consecutive registers.
  - Type 2: exactly 0x80000000, a one-dword NOP.
  - Type 3: `0xc0000000 | (count - 1) << 16 | opcode << 8`, count field in bits 29:16. Drivers write bits 7:0 and 15 as 0;
    Mesa's decoder treats a header with any of bits 1-7 or 15 set as not a type-3 packet (bit 0 is not checked; its meaning,
    if any, is unverified). Count is the number of payload dwords.
  - Type 1 (0x40000000) is defined but not used.
- Ring buffer: 32 KiB, BUFSZ 12, BLKSZ 2. Pointers are in dwords and wrap at 8192.
- Indirect buffers: `CP_INDIRECT_BUFFER_PFD` (0x37) [address, size in dwords]. Linux follows each with a type-2 NOP. A second
  level (IB2) is available from inside an IB1 (`CP_INDIRECT_BUFFER` 0x3f or `_PFD`).
- Protected mode: Mesa's user IBs contain type-0 writes (`RB_BC_CONTROL`, `CP_PERFMON_CNTL`, `RBBM_PM_OVERRIDE1/2`,
  `TP0_CHICKEN`, `SQ_INST_STORE_MANAGMENT`, `TC_CNTL_STATUS`) and run with protection enabled and the T0_PACKET_IN_IB and
  PROTECTED_MODE_ERROR interrupts unmasked, so those registers are writable from an IB. Which registers protection guards
  (presumably described by `CP_ME_INIT` dword 15, which names `CP_INT_CNTL`) and exactly when T0_PACKET_IN_IB is raised are
  **unverified**.
- Linux submission sequence for one job:
  1. For each user command buffer: `CP_INDIRECT_BUFFER_PFD` [GPU address, size in dwords], then 0x80000000. Context-restore
     buffers are only executed after a context switch; "IB target" buffers are not executed (they are reached from other IBs).
  2. Type 0: `CP_SCRATCH_REG2` = sequence number.
  3. `CP_WAIT_FOR_IDLE` [0].
  4. `CP_EVENT_WRITE` [0x00000004 (CACHE_FLUSH_TS), fence address (memptrs + 4), sequence number]: after the caches are flushed,
     the CP writes the sequence number to memory.
  5. `CP_INTERRUPT` [0x80000000]: raise RB_INT.
  6. Write `CP_RB_WPTR`.
- Completion: in the interrupt, read the fence value from memory and retire all jobs with a sequence number up to it.
- Constant and register writes (`CP_SET_CONSTANT`, 0x2d): payload dword 0 is `type << 16 | offset`, then the values, written to
  consecutive locations:

| Type | Target | Offset unit | Address of the first location |
|---|---|---|---|
| 0 | ALU constants | dword in the constant file | 0x4000 + offset; shader constant Cn of a stage is at offset (stage base + n) x 4, e.g. VS C65 = 0x184, PS C0 = 0x480, PS C64 = 0x580 |
| 1 | Fetch constants | dword | 0x4800 + offset; texture constant t at 6 x t; vertex fetch constant slot s, sub-slot k (0-2) at 6 x s + 2 x k |
| 2 | Boolean constants | dword | 0x4900 + offset **(unverified)** |
| 3 | Loop constants | dword | 0x4908 + offset **(unverified)** |
| 4 | Context registers | register - 0x2000 | register |

  With type 4 and bit 31 set in dword 0, the decoder treats the value as dword 2 plus the contents of the register named in
  dword 1 **(semantics unverified; no driver uses it)**.
- `CP_LOAD_CONSTANT_CONTEXT` (0x2e) [memory base address, `type << 16 | offset` as above, count]: loads count dwords into that
  location from memory. The source dword is read at base + 4 x offset, i.e. the memory is treated as an image of the target
  space. Mesa relies on this: with offset 0x0f (`PA_SC_SCREEN_SCISSOR_BR`) the value comes from byte 60 of the given buffer.
- Shader upload: `CP_IM_LOAD_IMMEDIATE` (0x2b) [stage (0 = vertex, 1 = pixel), start << 16 | size in dwords, then the program
  dwords]. Mesa always uses start 0. The instruction store is split by `CP_SET_SHADER_BASES`/`SQ_INST_STORE_MANAGMENT`
  (pixel programs start at instruction 0x180 in Mesa's split).
- Draws, binning-specific packets and all other packets: [AdrenoA2xx.Commands.md](AdrenoA2xx.Commands.md) and Section 11.
- Each Mesa draw is followed by 12 `CP_EVENT_WRITE` [CACHE_FLUSH (6)] packets (one-dword form).

## 11. Rendering and compute state

### Draw packets

- A22x: `CP_DRAW_INDX` (0x22) [viz query (0), draw initiator, number of indices, (index buffer address, index buffer size in
  bytes)]. The draw initiator (database layout): PRIM_TYPE [5:0], SOURCE_SELECT [7:6], VIS_CULL [10:9], INDEX_SIZE bit 11,
  NOT_EOP 12, SMALL_INDEX 13, PRE_DRAW_INITIATOR_ENABLE 14 (Mesa always sets it), NUM_INSTANCES [31:24].
- A20x uses a different initiator and puts the count in it: PRIM_TYPE [5:0], SOURCE_SELECT [7:6], FACE_CULL_SELECT [9:8],
  index size low bit 11, index size high bit 13, PRE_FETCH_CULL_ENABLE 14, GRP_CULL_ENABLE 15, COUNT [31:16]. Packets:
  `CP_DRAW_INDX` [0, initiator, (index address, index size in bytes)], or, when using bin data, `CP_DRAW_INDX_BIN` (0x34)
  [0, initiator with bits 14 and 15 set, number of vertices in the binning pass, count, (index address, index size)].
- Index size encoding: 16-bit = 0, 32-bit = 1, 8-bit = 2; bit 11 holds the low bit and bit 13 the high bit.
- Primitive types: 1 POINTLIST_PSIZE (used for points), 2 LINELIST, 3 LINESTRIP, 4 TRILIST, 5 TRIFAN, 6 TRISTRIP, 7 LINELOOP
  (A22x only), 8 RECTLIST (three vertices give an axis-aligned rectangle; used for blits), 9 POINTLIST, 0xa-0xd adjacency.
- Source select: 0 DMA (index buffer), 1 IMMEDIATE (indices in the packet, `CP_DRAW_INDX_2`), 2 AUTO_INDEX (no index buffer).
- Count limit: Mesa splits draws above 32766 vertices (line strips continue in steps of 32765, triangle strips 32764; fans and
  loops cannot be split). The A20x COUNT field is 16 bits.
- Before each draw Mesa writes `VGT_INDX_OFFSET` (first vertex for non-indexed draws, else 0) and `TC_CNTL_STATUS` =
  L2_INVALIDATE. On A22x it also emits `CP_WAIT_FOR_IDLE` and `VGT_MAX_VTX_INDX`/`VGT_MIN_VTX_INDX` (index bounds, or
  0xffffffff/0); after the draw it writes `UNKNOWN_2010` (0x2010) = 0. On A20x it emits a `CP_WAIT_FOR_IDLE` after each draw
  (avoids hangs) and the DMA workaround in Section 16 before it.
- The index buffer size dword is index size in bytes x count. Mesa records the position of every draw initiator and, once it
  knows whether binning is used, ORs in the visibility mode (A22x: always IGNORE_VISIBILITY, because Mesa does no A22x
  binning) or rewrites the A20x `CP_DRAW_INDX_BIN` packets (Section 11, A20x hardware binning step 6).

### Queries

- Performance counters (Mesa): before the measured work, `CP_WAIT_FOR_IDLE`, then a type-0 write of the countable number to
  each counter's select register, then `CP_REG_TO_MEM` [counter LO register | ACCUMULATE (bit 31), start address]; after
  it, `CP_WAIT_FOR_IDLE` and the same `CP_REG_TO_MEM` to an end address. The result is end - start (only the low 32 bits
  are read; the counters are wider). Registers and countables are in [AdrenoA2xx.PerfCounters.md](AdrenoA2xx.PerfCounters.md).
- Occlusion queries are not implemented by Mesa on A2xx; the use of `RB_SAMPLE_COUNT_CTL` (0x2324, no fields in the
  database) and `CP_VIZ_QUERY` is **unverified**.

### Vertex input

- Vertex fetch constants: two dwords per stream; dword 0 = buffer GPU address | 3 (TYPE = VALID_BUFFER in bits 1:0), dword 1
  = buffer size in bytes. Three streams share one 6-dword fetch constant slot (sub-slots 0-2).
- Mesa places vertex streams at fetch constant slot 20 and up (stream i at slot 20 + i / 3, sub-slot i % 3; header offset
  0x78) and its internal clear/blit vertex buffer at slot 26 (offset 0x9c).
- Format, stride, offset, signedness and swizzle are in the shader's vertex fetch instruction, not in the constant
  (see [AdrenoA2xx.Isa.md](AdrenoA2xx.Isa.md)); a driver patches these fields into the compiled shader when the vertex layout
  changes. Mesa's internal programs use 32_32_32_FLOAT, stride 12, swizzle XYZ1 (0xa88) and 32_32_FLOAT, stride 8,
  swizzle XY01 (0xb08).
- Three-component 8-, 16- and 32-bit integer/normalized and 16-bit float formats have no surface format of their own; vertex
  fetch uses the four-component format (`FMT_8_8_8_8`, `FMT_16_16_16_16`, `FMT_32_32_32_32`, `FMT_16_16_16_16_FLOAT`) and
  the destination swizzle ignores the fourth channel (whether the extra component read can fault at the end of a buffer is
  unverified). `FMT_32_32_32_FLOAT` exists and is the only non-power-of-two-sized format Mesa allows for textures.
- Per-format fetch fields (vertex fetch instruction, or texture constant dwords 0 and 3): the sign field is SIGNED for
  signed and 16.16 fixed-point data, else UNSIGNED; the number format is INT (unnormalized) for non-normalized integer data,
  else FRAC; EXP_ADJUST = -16 for 16.16 fixed-point data (it scales the integer by 2^-16), else 0.

### Textures

- Texture fetch constant: 6 dwords per texture (layout in the Registers companion). Mesa writes:
  - dword 0: TYPE = 2 (VALID_TEXTURE), SIGN_X..W, CLAMP_X/Y/Z (wrap modes), PITCH = row pitch in pixels / 32, TILED.
  - dword 1: GPU address of level 0 (4 KiB aligned) | FORMAT | CLAMP_POLICY = OGL (1).
  - dword 2: sizes minus 1. 1D: WIDTH [23:0]; 2D and cube: WIDTH [12:0], HEIGHT [25:13], DEPTH [31:26] (6 for a cube); 3D:
    WIDTH [10:0], HEIGHT [21:11], DEPTH [31:22].
  - dword 3: NUM_FORMAT, SWIZ_X..W (0 X, 1 Y, 2 Z, 3 W, 4 zero, 5 one), EXP_ADJUST, XY_MAG_FILTER, XY_MIN_FILTER, MIP_FILTER.
  - dword 4: MIP_MIN_LEVEL, MIP_MAX_LEVEL, LOD_BIAS (signed fixed point, 5 fraction bits; only with mip filtering),
    VOL_MAG/MIN_FILTER (3D).
  - dword 5: GPU address of level 1 (if there are mip levels) | DIMENSION (0 1D, 1 2D, 2 3D, 3 cube).
- Wrap modes (`sq_tex_clamp`): 0 WRAP (repeat), 1 MIRROR, 2 CLAMP_LAST_TEXEL (clamp to edge), 3 MIRROR_ONCE_LAST_TEXEL,
  4 CLAMP_HALF_BORDER (GL "clamp"), 5 MIRROR_ONCE_HALF_BORDER, 6 CLAMP_BORDER, 7 MIRROR_ONCE_BORDER.
- Filters: 0 POINT, 1 BILINEAR; mip filter 2 BASEMAP means no mipmapping.
- Texture fetch constant indices: the fetch instruction's 5-bit `const_idx` names the constant directly (0-31). Fragment and
  vertex textures share this flat space, so Mesa gives pixel-shader sampler i constant i and vertex-shader sampler i
  constant (number of pixel-shader samplers + i), and re-patches the vertex shader when the number of fragment samplers
  changes. Texture constants 0-19 (dwords 0x00-0x77 of the fetch space) are therefore textures and 20 and up are vertex
  fetch constants in Mesa's layout; the decoder makes the same split at dword offset 0x78.
- Invalidate the texture cache (`TC_CNTL_STATUS` = 1) before each draw that may read data written since the last one.

### Format mapping (as Mesa uses it)

Texture and vertex formats (`a2xx_sq_surfaceformat`) are chosen by channel bit sizes; the channel order comes from the
swizzle (texture constant dword 3, or the fetch instruction's destination swizzle), and SIGN / NUM_FORMAT / EXP_ADJUST
from the channel type (Vertex input above).

| Channel sizes (R, G, B, A) | Float data | Other data |
|---|---|---|
| 8 / 8,8 / 8,8,8 (vertex only) / 8,8,8,8 | - | FMT_8, FMT_8_8, FMT_8_8_8_8, FMT_8_8_8_8 |
| 16 / 16,16 / 16,16,16 (vertex only) / 16,16,16,16 | FMT_16_FLOAT, FMT_16_16_FLOAT, FMT_16_16_16_16_FLOAT (both) | FMT_16, FMT_16_16, FMT_16_16_16_16 (both) |
| 32 / 32,32 / 32,32,32 / 32,32,32,32 | FMT_32_FLOAT, FMT_32_32_FLOAT, FMT_32_32_32_FLOAT, FMT_32_32_32_32_FLOAT | FMT_32, FMT_32_32, FMT_32_32_32_32 (vertex only for 3 channels), FMT_32_32_32_32 |
| 4,4,4,4 / 5,5,5,1 / 5,6,5 / 10,10,10,2 | - | FMT_4_4_4_4, FMT_1_5_5_5, FMT_5_6_5, FMT_2_10_10_10 |
| 8 + 24 (depth/stencil) | - | FMT_24_8 |
| 2,3,3 | - | FMT_2_3_3 (R and B swapped) |

Compressed and video formats: ETC1 RGB = FMT_ETC1_RGB; DXT1 = FMT_DXT1; DXT3 = FMT_DXT2_3; DXT5 = FMT_DXT4_5; ATC RGB =
FMT_ATI_TC_555_565_RGB; ATC explicit alpha = FMT_ATI_TC_555_565_RGBA; ATC interpolated alpha =
FMT_ATI_TC_555_565_RGBA_INTERP; UYVY = FMT_Y1_Cr_Y0_Cb; YUYV = FMT_Cr_Y1_Cb_Y0.

Render-target formats (`a2xx_colorformatx`, `RB_COLOR_INFO.FORMAT` and `RB_COPY_DEST_INFO.FORMAT`):

| Surface format | Colour format | SWAP |
|---|---|---|
| R8 | COLORX_8 | 0 |
| R8G8 | COLORX_8_8 | 0 |
| B2G3R3 | COLORX_2_3_3 (untested in Mesa) | 1 |
| B5G6R5 | COLORX_5_6_5 | 1 |
| B5G5R5A1/X1 | COLORX_1_5_5_5 | 1 |
| B4G4R4A4/X4 | COLORX_4_4_4_4 | 1 |
| B8G8R8A8/X8 | COLORX_8_8_8_8 | 1 |
| R8G8B8A8/X8 | COLORX_8_8_8_8 | 0 |
| R8G8B8A8/X8 signed normalized | COLORX_S8_8_8_8 (untested in Mesa) | 0 |
| R16, R16G16, R16G16B16A16 float | COLORX_16_FLOAT, COLORX_16_16_FLOAT, COLORX_16_16_16_16_FLOAT | 0 |
| R32, R32G32, R32G32B32A32 float | COLORX_32_FLOAT, COLORX_32_32_FLOAT, COLORX_32_32_32_32_FLOAT | 0 |

Depth formats (`RB_DEPTH_INFO.DEPTH_FORMAT`): DEPTHX_16 for 16-bit depth, DEPTHX_24_8 for 24-bit depth with 8-bit stencil.

### Shaders and program state

- `SQ_PROGRAM_CNTL`: VS_REGS [7:0] and PS_REGS [15:8] = highest general register used (0x80 means none); VS_RESOURCE 16,
  PS_RESOURCE 17, PARAM_GEN 18 (generate the "param" input: screen position, point coordinate, facing), GEN_INDEX_PIX 19,
  VS_EXPORT_COUNT [23:20] = number of VS parameter exports minus 1, VS_EXPORT_MODE [26:24] (0 position only, 2
  POSITION_2_VECTORS_SPRITE when the VS writes point size), PS_EXPORT_MODE [30:27] (Mesa uses 2), GEN_INDEX_VTX 31 (set for
  programs without a pixel shader).
- `SQ_CONTEXT_MISC`: SC_SAMPLE_CNTL = CENTERS_ONLY, PARAM_GEN_POS [15:8] = register number of the generated param input
  (= number of interpolated inputs), SC_OUTPUT_SCREEN_XY 1 (needed for position and facing).
- Registers: 64 general registers (6-bit register numbers), each a vec4 of 32-bit floats.
- Vertex shader inputs: R0.x holds the vertex index; vertex fetches read their index from it.
- Pixel shader inputs: R0..R(n-1) hold the n interpolated parameters; R(n) is the param input when PARAM_GEN is set; its
  |x| and |y| are the window position (Mesa reads them with the absolute-value modifier; the sign bits are believed to carry
  facing and point-sprite information **(unverified)**).
- Exports: VS 62 = position, 63 = point size/second position vector, 0-31 = parameters (Mesa uses at most 16), 32/33 =
  memory export pair; PS 0 = colour.
- Constant files: see Section 7 step 4. Shader constant numbers are relative to the stage base, except in the A20x binning
  memory export described below.

### Fixed-function state (encodings used by Mesa)

- Viewport: `PA_CL_VPORT_XSCALE`, `XOFFSET`, `YSCALE`, `YOFFSET`, `ZSCALE`, `ZOFFSET` as floats, enabled by `PA_CL_VTE_CNTL`.
  Mesa also copies translate and scale to VS constants C65 and C66 (for binning and gl_FragCoord.z).
- Guard band: `PA_CL_GB_VERT_CLIP_ADJ`, `VERT_DISC_ADJ`, `HORZ_CLIP_ADJ`, `HORZ_DISC_ADJ` = 1.0.
- Scissors: `PA_SC_WINDOW_SCISSOR_TL/BR` (X [14:0], Y [30:16], bottom-right exclusive), `PA_SC_SCREEN_SCISSOR_TL/BR`. Bit 31
  of a TL register disables the window offset for that scissor.
- `PA_SC_WINDOW_OFFSET`: signed X [14:0], Y [30:16] added to all positions when `PA_SU_SC_MODE_CNTL.VTX_WINDOW_OFFSET_ENABLE`
  is set; used to move a tile to the GMEM origin.
- `PA_SU_SC_MODE_CNTL`: CULL_FRONT 0, CULL_BACK 1, FACE 2 (1 = clockwise is front), POLYMODE [4:3], FRONT_PTYPE [7:5],
  BACK_PTYPE [10:8] (0 points, 1 lines, 2 triangles), polygon offset enables 11-13, MSAA_ENABLE 15, VTX_WINDOW_OFFSET_ENABLE
  16, LINE_STIPPLE 18, PROVOKING_VTX_LAST 19.
- Polygon offset: `PA_SU_POLY_OFFSET_FRONT_SCALE`, `FRONT_OFFSET`, `BACK_SCALE`, `BACK_OFFSET` floats; Mesa writes 2 x the API
  slope factor (empirical).
- Point size and line width: `PA_SU_POINT_SIZE` (HEIGHT, WIDTH), `PA_SU_POINT_MINMAX` (MIN, MAX) and `PA_SU_LINE_CNTL.WIDTH`
  hold half the size in unsigned fixed point with 4 fraction bits; the largest point size is 8192 - 1/16.
- `PA_SU_VTX_CNTL`: PIX_CENTER (OGL or D3D half-pixel convention), QUANT_MODE = ONE_SIXTEENTH.
- Depth/stencil: `RB_DEPTHCONTROL` (STENCIL_ENABLE 0, Z_ENABLE 1, Z_WRITE_ENABLE 2, EARLY_Z_ENABLE 3, ZFUNC [6:4],
  BACKFACE_ENABLE 7, front stencil func/ops [19:8], back [31:20]). Clear EARLY_Z when the pixel shader can kill pixels or alpha
  test is on. `RB_STENCILREFMASK` and `_BF`: REF [7:0], MASK [15:8], WRITEMASK [23:16]; Mesa sets bits 31:24 to 0xff
  **(meaning unverified)**. `RB_ALPHA_REF` is a float.
- `RB_COLORCONTROL`: ALPHA_FUNC [2:0], ALPHA_TEST 3, BLEND_DISABLE 5, ROP_CODE [11:8] (GL logic op number; 12 = copy),
  DITHER_MODE [13:12], DITHER_TYPE [15:14].
- `RB_BLEND_CONTROL`: colour and alpha source/destination factors and combine functions (0 ADD, 1 SRC - DST, 2 MIN, 3 MAX,
  4 DST - SRC). SRC_ALPHA_SATURATE is not valid as an alpha factor; use ONE.
- Render target: `RB_SURFACE_INFO` (SURFACE_PITCH [13:0] in pixels, MSAA_SAMPLES [15:14]), `RB_COLOR_INFO` (FORMAT [3:0],
  ROUND_MODE, LINEAR 6, ENDIAN, SWAP [10:9] = 1 for BGR-ordered formats, BASE [31:12] = GMEM offset or memory address >> 12),
  `RB_DEPTH_INFO` (DEPTH_FORMAT bit 0: 0 = 16-bit, 1 = 24/8; DEPTH_BASE = GMEM offset >> 12).

### GMEM tiling (all A2xx)

Steps for one frame (Mesa's algorithm):

1. Tile size: start with nx = ny = 1 and raise nx until bin_w = align(ceil(width / nx), 32) is at most 512 (bin_h =
   align(ceil(height / ny), 32) has no limit). Lay out the tile in GMEM: colour at offset 0, depth at the next offset
   aligned to 32 KiB (A20x when the batch contains a clear, needed by the fast clear) or 16 KiB, each surface taking
   cpp x bin_w x bin_h bytes. While the total exceeds the GMEM size, increment nx if ny > nx, else increment ny. Then, if
   (nx - 1) x (ny + 1) < nx x ny and that layout fits, use it; else if (nx + 1) x (ny - 1) < nx x ny and it fits, use that.
   Recompute nx = ceil(width / bin_w) and ny = ceil(height / bin_h) after aligning.
2. The rendering area origin is rounded down to multiples of 32 pixels. Tiles are visited row by row; Mesa reverses the
   order within rows 0, 2, 4, ... (serpentine order). Edge tiles are clipped to the area (their bin_w/bin_h is smaller).
3. For each tile:
   1. Once per frame: `RB_SURFACE_INFO` = bin_w (of the full-size tile), `RB_COLOR_INFO` = SWAP | FORMAT (GMEM base 0),
      `RB_DEPTH_INFO` = depth GMEM base | format, `VGT_CURRENT_BIN_ID_MIN/MAX` = 0. Per tile, before the restore:
      `RB_COLOR_INFO` = SWAP(1) | FORMAT, `PA_SC_SCREEN_SCISSOR_TL/BR` = (0, 0)-(tile bin_w, tile bin_h). Per tile, before the
      draws: `RB_COLOR_INFO` = SWAP (1 for BGR-ordered formats, else 0) | FORMAT, `PA_SC_WINDOW_OFFSET` = (-tile x, -tile y),
      `CP_MEM_WRITE` of SCREEN_SCISSOR_BR (tile size) to byte 60 of the helper buffer (for the fast clear),
      `RB_COPY_DEST_OFFSET` = (tile x, tile y), on A20x PS C64 = (tile x, tile y, 0, 0), and the binning state of step 6 below.
   2. Restore (mem2gmem) if the previous contents are needed: vertex fetch slot 26 sub-slot 0 = helper buffer positions
      (36 bytes), sub-slot 1 = six floats of texture coordinates (x0/W, y0/H), (x1/W, y0/H), (x0/W, y1/H) for the tile
      rectangle (x0, y0)-(x1, y1) in a W x H frame; the blit program; `TC_CNTL_STATUS` = L2_INVALIDATE; `RB_DEPTHCONTROL` =
      EARLY_Z_ENABLE; `PA_SU_SC_MODE_CNTL` = PROVOKING_VTX_LAST | triangles; `PA_SC_AA_MASK` = 0xffff; `RB_COLORCONTROL` =
      ALPHA_FUNC(ALWAYS) | BLEND_DISABLE | ROP_CODE(12) | DITHER_MODE(DISABLE) | DITHER_TYPE(PIXEL); `RB_BLEND_CONTROL` =
      ONE/ADD/ZERO for colour and alpha; window scissor TL = WINDOW_OFFSET_DISABLE | (0, 0), BR = (bin_w, bin_h); viewport
      XSCALE = XOFFSET = bin_w / 2, YSCALE = -bin_h / 2, YOFFSET = bin_h / 2; `PA_CL_VTE_CNTL` = VTX_XY_FMT | VTX_Z_FMT |
      the four X/Y scale/offset enables; `PA_CL_CLIP_CNTL` = 0. Per surface (depth first, then colour): `RB_COLOR_INFO` = GMEM
      base | format, texture constant 0 = the surface (TYPE texture, WRAP clamps, pitch, address, format, CLAMP_POLICY OGL,
      2D size, POINT filters, BASEMAP mip filter, identity swizzle, DIMENSION 2D), on A22x `VGT_MAX_VTX_INDX` = 3 and
      `VGT_MIN_VTX_INDX` = 0, and a 3-vertex AUTO_INDEX RECTLIST. Afterwards `PA_CL_VTE_CNTL` = VTX_W0_FMT and all six enables.
   3. Execute the frame's draw commands (in an IB, so that the same IB serves every tile).
   4. Resolve (gmem2mem) each surface (Mesa builds this once per frame as an IB that every tile calls). Common state first:
      vertex fetch constant slot 26 sub-slot 0 = helper buffer (36 bytes), `PA_SC_WINDOW_OFFSET` = 0, `VGT_INDX_OFFSET` = 0,
      A22x `VGT_VERTEX_REUSE_BLOCK_CNTL` = 0x28f, the solid-colour program, `PA_SC_AA_MASK` = 0xffff, `RB_DEPTHCONTROL` =
      EARLY_Z_ENABLE only, `PA_SU_SC_MODE_CNTL` = PROVOKING_VTX_LAST | FRONT/BACK_PTYPE(triangles), window scissor (0, 0)-
      (frame width, height), `PA_CL_CLIP_CNTL` = 0, viewport X/Y scale and offset = bin_w / 2, bin_h / 2. Then depth (if
      it must be stored) and colour: `RB_MODECONTROL` = EDRAM_COPY (6); `RB_COLOR_INFO` = GMEM base | format;
      `RB_COPY_CONTROL` = 0; `RB_COPY_DEST_BASE` = destination (4 KiB aligned); `RB_COPY_DEST_PITCH` = pitch / 32;
      `RB_COPY_DEST_INFO` = FORMAT | LINEAR (if untiled) | the four WRITE bits; on A22x `CP_WAIT_FOR_IDLE` and
      `VGT_MAX_VTX_INDX` = 3; draw a 3-vertex RECTLIST with AUTO_INDEX covering the tile (viewport scale and offset = bin size /
      2); then `RB_MODECONTROL` = COLOR_DEPTH (4) and, on A22x, `VGT_VERTEX_REUSE_BLOCK_CNTL` = 0x3b. For depth, the same
      with the depth GMEM base. The destination address is the level/layer offset of the surface (4 KiB aligned) and the
      pitch is that level's pitch in pixels / 32.
4. Without tiling (`sysmem`), render directly to memory: `RB_SURFACE_INFO` = pitch, `RB_COLOR_INFO` = memory address | LINEAR
   | SWAP | FORMAT, screen scissor TL with WINDOW_OFFSET_DISABLE and BR = (width, height), window offset 0.

### Clears

All clears draw one 3-vertex AUTO_INDEX RECTLIST with the solid-colour program (helper-buffer positions at fetch slot 26).
Common state for a clear: `VGT_INDX_OFFSET` = 0, `TC_CNTL_STATUS` = L2_INVALIDATE, `RB_DEPTHCONTROL` = (depth:
ZFUNC ALWAYS | Z_ENABLE | Z_WRITE_ENABLE | EARLY_Z_ENABLE) | (stencil: STENCILFUNC ALWAYS | STENCIL_ENABLE | STENCILZPASS
REPLACE), `RB_COLORCONTROL` = ALPHA_FUNC(ALWAYS) | BLEND_DISABLE | ROP_CODE(12) | DITHER_MODE(DISABLE) | DITHER_TYPE(PIXEL),
`PA_CL_CLIP_CNTL` = 0, `PA_SU_SC_MODE_CNTL` = PROVOKING_VTX_LAST | triangles (| MSAA_ENABLE for the fast clear),
`PA_SC_AA_MASK` = 0xffff, `RB_COLOR_MASK` = all four bits if colour is cleared else 0, `RB_BLEND_CONTROL` = 0, window scissor
(0, 0)-(width, height), viewport scale = offset = width / 2, height / 2.

- A22x: `CLEAR_COLOR` (0x220b) = the colour packed as R8G8B8A8; `RB_COPY_CONTROL` = DEPTH_CLEAR_ENABLE | CLEAR_MASK (24/8 depth:
  0xe for depth, 0x1 for stencil; 16-bit depth: 0xf); `RB_DEPTH_CLEAR` = (depth x 0xffffff) << 8 | stencil for 24/8, or depth x
  0xffffffff for 16-bit **(as Mesa computes it)**; then `VGT_MAX_VTX_INDX` = 3, `VGT_MIN_VTX_INDX` = 0,
  `RB_STENCILREFMASK_BF` and `RB_STENCILREFMASK` = 0xff000000 | WRITEMASK 0xff, `A220_RB_LRZ_VSC_CONTROL` = 0x84,
  `VGT_VERTEX_REUSE_BLOCK_CNTL` = 0x28f; draw; afterwards `RB_COPY_CONTROL` = 0, `A220_RB_LRZ_VSC_CONTROL` = 0,
  `VGT_VERTEX_REUSE_BLOCK_CNTL` = 0x3b.
- A20x: the solid-colour shader writes PS C0 (constant header 0x480 = the colour as four floats); depth through
  `PA_CL_VPORT_ZSCALE` = 0 and `ZOFFSET` = depth; stencil through `RB_STENCILREFMASK_BF`/`RB_STENCILREFMASK` = 0xff000000 |
  REF stencil | WRITEMASK 0xff.
- A20x fast clear (Mesa; used when colour and/or depth+stencil are cleared together): treat GMEM as a 32-pixel-wide surface of
  "lines" (512 bytes each in the colour and depth halves, 1 KiB per line) with 4x MSAA, which roughly doubles the clear rate:
  1. Window scissor (0, 0)-(0x7fff, 0x7fff); viewport X/Y scale and offset all 4096.0; the common clear state above with
     MSAA_ENABLE; `PA_SC_AA_CONFIG` = MSAA_NUM_SAMPLES(3).
  2. For each pass: `PA_SC_SCREEN_SCISSOR_BR` = (32, lines); `RB_SURFACE_INFO` = 0x8000 | 32 (MSAA_SAMPLES 2, pitch 32);
     `RB_COLOR_INFO` = BASE(colour base) | COLORX_8_8_8_8; `RB_DEPTH_INFO` = BASE(depth base) | DEPTHX_24_8. PS C0 = clear
     value bytes / 255 as floats, `PA_CL_VPORT_ZSCALE` = 0 and `ZOFFSET` = (value >> 8) / 0xffffff, stencil reference = value
     & 0xff; draw.
  3. Passes: if colour and depth have the same size (both 16-bit or both 32-bit): one pass, lines = align(bin_w x bin_h x
     cpp x 2, 32 KiB) / 1024, colour value = packed colour, depth value = packed depth. Otherwise one pass per buffer:
     colour pass with size = align(bin_w x bin_h x cpp, 32 KiB), lines = size / 1024, colour base 0, depth base size / 2,
     both values = packed colour; depth pass the same with colour base = depth GMEM base, depth base = that + size / 2, both
     values = packed depth. Packing: 16-bit colour is duplicated into both halves of the 32-bit value; 16-bit depth is
     (depth x 0xffff) duplicated; 24/8 depth is (depth x 0xffffff) << 8 | stencil. The fast clear is not used for only one
     of depth/stencil of a 24/8 buffer.
  4. Afterwards `PA_SC_AA_CONFIG` = 0; reload `PA_SC_SCREEN_SCISSOR_BR` per tile with `CP_LOAD_CONSTANT_CONTEXT` [helper
     buffer address, CP_REG(`PA_SC_SCREEN_SCISSOR_BR`), 1] (it reads byte 60 of the buffer, written by `CP_MEM_WRITE` during
     tile setup); rewrite `RB_SURFACE_INFO`, `RB_COLOR_INFO`, `RB_DEPTH_INFO` with the frame's tile values.
  Because the scissor, GMEM bases and line counts depend on the tile layout, Mesa records the positions of these dwords and
  patches them once the layout is known.

### Helper buffer used by Mesa

A 72-byte buffer (18 dwords) used for clears, restores, resolves and the A20x workarounds:

| Byte offset | Contents |
|---|---|
| 0 | Three positions (x, y, z): (-1, +1, +1), (+1, +1, +1), (-1, -1, +1): a RECTLIST covering the viewport |
| 36 | Three texture coordinates (0, 0), (1, 0), (0, 1) |
| 60 | One dword: `PA_SC_SCREEN_SCISSOR_BR` value, rewritten per tile by `CP_MEM_WRITE` |
| 64 | 8 zero bytes: three 16-bit zero indices (6 bytes are read) for the A20x dummy draw |

### A20x hardware binning

A20x has no visibility-stream hardware. Mesa implements binning by running a special vertex shader that writes, through
memory export, one byte per vertex giving the bin position of the vertex; the real draws then use `CP_DRAW_INDX_BIN` to skip
primitives whose vertices are all outside the current bin. Used only when 2 < number of tiles and the tiles fit in at most 8
pipes.

1. Bin assignment: each pipe covers up to 6 x 6 tiles. Pipes are laid out row-major over the tile grid: pipe p of tile
   (row, column) = (row / 6) x ceil(nx / 6) + column / 6, and the number of pipes is ceil(nx / 6) x ceil(ny / 6) (Mesa
   binds at most 8). Pipe p's origin is (6 x (p mod ceil(nx / 6)), 6 x (p / ceil(nx / 6))) in tiles. Tile n within a pipe
   is encoded as ((row % 6 + 1) << 3) | (column % 6 + 1), which matches the ROW [5:3] and COLUMN [2:0] fields of
   `VGT_CURRENT_BIN_ID_MIN/MAX`. The data byte is "8 x 8 x 4" (bin
   position of the vertex, with values 0 and 7 meaning outside the centre 6 x 6) **(byte layout beyond this unverified)**.
2. Binning shader: the normal VS with all non-position outputs removed, plus, for each of the 8 pipes, two memory exports:
   - export 32 (address): `C1.wyww x (C64.x + R2.x) + C(3 + i)`, written by an ALU instruction with `relative_addr` = 1. With
     that bit the constants are absolute (C1 is absolute constant 1 = (20000, 1, 0.5, 0) from the restore sequence, so the
     result is (0, index, 0, 0) + stream constant) **(the meaning of relative_addr here is inferred)**.
   - export 33 (data): `C(68 + 2i) x wincoord + C(67 + 2i)` with wincoord = C66 x (position x 1 / max(position.w, 0)) + C65
     (VS-relative constants; C65 = viewport translate (x, y, z, 0), C66 = viewport scale (x, y, z, 0)).
   R2.x is a per-vertex index provided by the hardware **(unverified)**; VS C64.x = number of vertices emitted by earlier
   draws of the frame (a float), so each vertex of the frame gets its own byte in the stream.
3. The CF program ends with 8 ALLOC MEMORY/EXEC pairs; for p pipes in use, change the opcode of CF instruction 2 x (p - 1),
   counted from the first export EXEC, from EXEC to EXEC_END.
4. Constants for the binning pass:
   - `CP_SET_CONSTANT` header 0x0000000c (absolute constants C3 onward), 4 dwords per pipe: [(stream address >> 2) |
     0x40000000, 0, 0x4b00d000, 0x4b000000 | stream size], stream size = vertex count aligned to 64 Ki (one byte per vertex).
     Dwords 2 and 3 are float encodings whose meaning is unknown **(unverified)**.
   - `CP_SET_CONSTANT` header 0x0000018c (VS C67 onward), 8 floats per pipe: (off_x, off_y, 0.5, 0), (mul_x, mul_y, 0, 0),
     where mul = 1 / (bin size x 8), off = -pipe origin in tiles / 8 + 0.125 - mul x area origin, all multiplied by 256/255.
     The result maps window coordinates so that each 1/8 of [0, 1] is one tile column/row of the pipe, the centre six
     being its tiles.
   - Per draw, in the binning IB: VS C64 = (vertex offset, 0, 0, 0) at header 0x180 (see step 2).
5. Run the binning IB with `VGT_VERTEX_REUSE_BLOCK_CNTL` = 0, then set it back to 2. The binning IB holds, per draw, the
   binning variant of the vertex shader (no pixel shader; VS_EXPORT_MODE position only), the VS constants, C65/C66,
   `RB_BLEND_CONTROL` and `RB_COLOR_MASK` (needed for unknown reasons), `PA_SU_SC_MODE_CNTL` = FACE_KILL_ENABLE, VS C64 =
   (number of vertices emitted so far in the frame, 0, 0, 0), and the draw with VIS_CULL = IGNORE_VISIBILITY. The vertex
   count is also the vertex index base of the next draw in the bin-data stream.
6. Per tile: `VGT_CURRENT_BIN_ID_MIN` = `VGT_CURRENT_BIN_ID_MAX` = tile code n; `CP_SET_DRAW_INIT_FLAGS` = GPU address of the
   pipe's stream. Draws in the tile IB are `CP_DRAW_INDX_BIN` [0, initiator | bits 14 and 15, vertex offset of this draw,
   count, (index address, index size)]; point draws never use bin data (plain `CP_DRAW_INDX`). The bin ID registers are
   written 0 at the start of every frame ("the hardware does not like certain values"). Without binning, Mesa rewrites
   every `CP_DRAW_INDX_BIN` in place as dwords [NOP header with one payload dword, 0, `CP_DRAW_INDX` header with 2 or 4
   payload dwords, 0, initiator with bits 14 and 15 cleared, (index address, index size)].
7. A20x fragment shaders that read gl_FragCoord add PS C64 = (tile x, tile y, 0, 0) (constant header 0x580) to the param
   position, because the window offset moved the tile to the origin.

On A22x Mesa does not use hardware binning; draws carry VIS_CULL = IGNORE_VISIBILITY. The A22x visibility-stream registers
(`A220_VSC_BIN_SIZE`, `VSC_PIPE[0-7]`, `A220_RB_LRZ_VSC_CONTROL`) and `CP_SET_BIN*` packets exist but their use is
**unverified**.

### Shader instruction set

The encoding is summarised here; bit layouts and all opcodes are in [AdrenoA2xx.Isa.md](AdrenoA2xx.Isa.md).

- A program is a control-flow (CF) program followed by ALU/fetch instructions, all in 96-bit slots (three dwords). CF
  instructions are 48 bits, two per slot. EXEC CF instructions run up to 6 consecutive ALU/fetch slots; `serialize` holds two
  bits per slot: bit 0 = the slot is a fetch, bit 1 = wait for earlier results before it. Mesa starts a new EXEC whenever the
  instruction kind changes between ALU, vertex fetch and texture fetch, and sets the wait bit on the first slot after the
  change. The last EXEC is EXEC_END. The CF count is padded to even with a NOP CF; exec addresses count slots from the start
  of the program.
- Mesa's limit is 384 slots (CF slots + instructions); the EXEC address field is 9 bits.
- Exports are preceded by an ALLOC CF: buffer 1 position (size = 1 if a second position vector such as point size is written,
  else 0), 2 parameters (VS size = parameters - 1) or pixel colour (PS), 3 memory (one ALLOC per export-32/33 pair). A vertex
  shader without parameter outputs still needs an ALLOC of buffer 2.
- An ALU slot issues one vector op (src1, src2, src3, 4 components) and one scalar op (operand(s) taken from components of
  src3) together. Both may export (`export_data`), in which case the destination numbers are export numbers. Source
  swizzles are relative: 2 bits per channel, channel i reads component (field_i + i) & 3. Fetch destination swizzles are 3 bits
  per channel: 0-3 = x, y, z, w, 4 = 0, 5 = 1, 7 = do not write.
- Predication: ALU `pred_select` = 0 always execute, 2 execute if the predicate is false, 3 execute if it is true; fetches use
  `pred_select` (predicated) and `pred_condition`. PRED_SETNEs sets the predicate for an if, PRED_SET_INVs flips it for else,
  PRED_SETNE_PUSHv/PRED_SET_POPs handle nesting.
- Texture fetch with explicit LOD or bias: precede it with TEX_SET_TEX_LOD (dst swizzle 0xfff) and set `use_reg_lod`; pixel
  shaders set `use_comp_lod` for computed LOD. Rectangle textures set `tx_coord_denorm`; 3D textures set dimension 3D; cube
  maps compute the face with CUBEv (src1 = coord.zzxy, src2 = coord.yxzz), then coordinates xy / |z| + 1.5 and fetch with
  (x, y, face) **(the +1.5 bias is as Mesa does it)**.
- Vertex fetch: `must_be_one` = 1; Mesa sets reserved fields to 3 (bits 29:27) and 0 (bit 30 of dword 1) for the first fetch of
  a program and to 2 and 1 for the others (meaning unknown).

### Compute

No compute path is used by the open drivers. `CP_RUN_OPENCL` and SQ memory export exist **(unverified)**.

## 12. Display

The A2xx GPU has no display engine. Scan-out is done by the SoC display controller (MDP on Qualcomm SoCs, see
[DisplayMdpDpu.md](DisplayMdpDpu.md); IPU on i.MX5). `RBBM_INT_CNTL.DISPLAY_UPDATE_INT_MASK` exists but its source is not
documented.

## 13. Video and other engines

None in this GPU. (i.MX5 parts also have a separate 2D core; it is not part of this device.)

## 14. Interrupts

One interrupt line. Handler:

1. Read `MASTER_INT_SIGNAL`.
2. If bit 5 (MH): read `MH_INTERRUPT_STATUS`; for MMU_PAGE_FAULT also read `MH_MMU_PAGE_FAULT`; report; write the status
   value to `MH_INTERRUPT_CLEAR`.
3. If bit 30 (CP): read `CP_INT_STATUS`; RB_INT (bit 31) is the normal completion interrupt, any other bit is an error
   (opcode, protection, reserved bit, IB error, type-0 in IB); write the status value to `CP_INT_ACK`.
4. If bit 31 (RBBM): read `RBBM_INT_STATUS` (RDERR = a bad register read); write it to `RBBM_INT_ACK`.
5. Bit 26 (SQ) is not enabled (`SQ_INT_CNTL` = 0).
6. Process completed fences (read the fence word from memory).

Enabled sources after init: RBBM RDERR; CP 0xcf800000; MH 0x7.

## 15. Power, clocks, thermal, reset

- Clocks: the core clock (`core` or `core_clk`) and, on i.MX5, the memory-interface clock (`mem_iface_clk`). Linux takes the
  frequency table from the device-tree OPP table; without one it uses 200 MHz for A2xx.
- No GMU, no on-GPU power controller, no thermal sensors. Power rails and gating belong to the SoC.
- Block clock gating is automatic; `RBBM_PM_OVERRIDE1/2` force block clocks on (needed during reset and for perf counters).
- Runtime idle: Linux suspends the GPU after 66 ms without work and runs the full init (Section 7) on resume.
- Soft reset: `RBBM_SOFT_RESET` (a bit per block; all ones resets everything). Init uses 0xffffffff, 30 ms, 0.
- Hang recovery: read and log `CP_SCRATCH_REG0..7`; optionally dump the register ranges in the Registers companion;
  `RBBM_SOFT_RESET` = 1, read it back, write 0; then power-cycle (suspend/resume) and run the full init again; resubmit the
  jobs after the hanging one.

## 16. Quirks and workarounds

| Chip | Problem | Workaround |
|---|---|---|
| A20x | Microcode upload problems if the ME runs | Halt the ME (`CP_ME_CNTL` = HALT) before uploading |
| A20x | DMA alignment bug for indexed draws and draws reading bin data | Before each draw: `CP_WAIT_REG_EQ` [0x5d0, 0, 0x1000, 1] (wait for VGT_BUSY_NO_DMA = 0), then a dummy `CP_DRAW_INDX_BIN` [0, 0x0003c004, 0, 3, address of three 16-bit zero indices, 6] (TRILIST, DMA, 16-bit, pre-fetch and group cull on, count 3) |
| A20x | Hangs without a wait after draws | `CP_WAIT_FOR_IDLE` after each draw |
| A20x | Bin ID registers | Set `VGT_CURRENT_BIN_ID_MIN/MAX` = 0 when not binning |
| A20x | Hardware binning needs `VGT_VERTEX_REUSE_BLOCK_CNTL` = 0 during the binning pass | Write 0 before, 2 after |
| A20x | `PA_SC_VIZ_QUERY` must be 0x20 | Set in the restore sequence |
| A20x | gl_FragCoord does not include the tile offset | Add PS C64 = tile origin |
| A22x | Register `UNKNOWN_2010` | Write 0 after each draw |
| A22x | Resolve | `CP_WAIT_FOR_IDLE` and `VGT_MAX_VTX_INDX` = 3 before the resolve draw; `VGT_VERTEX_REUSE_BLOCK_CNTL` = 0x28f during clears/resolves, 0x3b otherwise |
| A225 | Shader base split differs | `CP_ME_INIT` dword 11 = 0x80000300 (kernel); Mesa still programs 0x80000180 with `CP_SET_SHADER_BASES` **(conflict unverified)** |
| A225 | | `SQ_FLOW_CONTROL` = 0x18000000 at init |
| A225 (MSM8960 v2) | Needs different microcode | Not supported |
| All | Legacy microcode without protected mode (PM4 word 1 = 0) | Do not enable protected mode |
| All | Early Z with pixel kill | Clear `RB_DEPTHCONTROL.EARLY_Z_ENABLE` when the PS kills or alpha test is on |
| All | Polygon offset | Scale factor x 2 (empirical) |
| All | Explicit-LOD fetch with min = NEAREST and mag = LINEAR | The hardware switches between magnification and minification at LOD 0; GL wants 0.5 for this filter pair, so Mesa rewrites the LOD in the shader **(hardware rule inferred from the workaround)** |
| All | Draw count | At most 32766 vertices per draw in Mesa; split larger draws |
| All | No MSAA, one render target; of the 3-component formats only 32_32_32_FLOAT can be a texture | Feature limits (as Mesa exposes them) |
| A20x | Fast clear in the MSAA "lines" mode cannot clear only depth or only stencil of a 24/8 buffer | Use the normal clear for those cases |
| All | `SRC_ALPHA_SATURATE` is not available as an alpha blend factor | Use ONE (equivalent for alpha) |

## 17. Kernel-to-user interface

The Linux MSM DRM interface (shared with later Adreno; see [AdrenoCommandStream.md](AdrenoCommandStream.md) and
[AdrenoA3xx.md](AdrenoA3xx.md)) as it applies to A2xx:

- Parameters: GPU_ID = 200/201/205/220/225 (revn), CHIP_ID (the 32-bit chip ID), GMEM_SIZE, GMEM_BASE = 0x100000, MAX_FREQ.
  The driver marks the device as A2xx (family below A3xx), which user mode uses to pick the A2xx path.
- Address space: one GPU VM shared by all processes, 0x01000000-0x10feffff, 4 KiB pages. Buffer objects receive 32-bit
  addresses in this window; user mode may use them directly in packets (no relocations needed).
- Submission: a list of command buffers of type "buffer" (executed through `CP_INDIRECT_BUFFER_PFD`), "context restore"
  (executed only after a context switch) and "IB target" (not executed by the kernel). The kernel adds the fence and the
  interrupt (Section 10).
- Protected mode is meant to stop user command buffers from writing privileged registers; Mesa's command buffers still use
  type-0 writes for the registers listed in Section 10, which therefore must stay writable. Context registers are written
  through `CP_SET_CONSTANT`. The exact protected set is **unverified**.
- User mode reads GPU state such as query results by asking the CP to copy registers to memory (`CP_REG_TO_MEM`, with
  ACCUMULATE for perf counters; Mesa uses `CP_SCRATCH_REG4` as a query base register).

## 18. Implementation checklist

1. Probe: match the compatible string, derive the chip ID, pick the chip entry (GMEM size, firmware names, A20x/A22x/A225
   flags); map the register range; get the IRQ and clocks.
2. Load `*_pm4.fw` and `*_pfp.fw`; note whether PM4 word 1 is 0 (no protected mode).
3. Allocate the page table (262080 + 32 bytes, contiguous, zeroed); implement map/unmap of 4 KiB pages and the invalidate.
4. Allocate and map the 32 KiB ring and the memptrs buffer.
5. Implement the init sequence of Section 7 and the idle wait; check that `CP_ME_INIT` completes.
6. Implement the interrupt handler (Section 14) and fence processing.
7. Implement job submission (Section 10) and the hang check and recovery (Sections 6 and 15).
8. Implement runtime suspend/resume (re-run init on resume).
9. User mode (or an in-kernel renderer): restore sequence, GMEM tiling, resolves, clears, the A20x draw workaround, shader
   assembly per [AdrenoA2xx.Isa.md](AdrenoA2xx.Isa.md), fetch-constant setup and shader fetch patching.
10. Optional: A20x hardware binning; performance counters ([AdrenoA2xx.PerfCounters.md](AdrenoA2xx.PerfCounters.md)).
11. Test on QEMU is impossible (no A2xx model); test on i.MX51/i.MX53 or a Qualcomm board with an A220/A225 (such as
    MSM8960 v3).

## 19. Open gaps

- Field meanings and reset values of many registers are not documented: `RBBM_CNTL`, `RBBM_DEBUG`,
  `MH_CLNT_INTF_CTRL_CONFIG1`, `SQ_FLOW_CONTROL`, `TP0_CHICKEN`, `UNKNOWN_2010`, `A220_RB_LRZ_VSC_CONTROL`,
  `MH_MMU_PAGE_FAULT`, `RBBM_PERIPHID1/2`, `RBBM_PATCH_RELEASE`. Register access types are inferred from driver use.
- A205: no Linux support, no known firmware names; its chip ID patch level is not known.
- Firmware header word 0 meaning; the exact split encoded in `CP_ME_INIT` dword 11 and `CP_SET_SHADER_BASES`; the
  A225 kernel/Mesa disagreement on the shader base.
- The 13-dword constant block (C0-C2) in the restore sequence and the 0x4b00d000/0x4b000000 words of the binning
  memory-export constants.
- The meaning of `relative_addr` on the export-32 instruction, the source of VS R2.x in the binning shader, and the exact
  bin-data byte format.
- The tiled surface address layout; the hardware rule for mip addresses beyond level 1.
- Sizes of the boolean and loop constant windows and the semantics of `CP_SET_CONSTANT` with bit 31 set.
- A22x visibility-stream hardware (`VSC_*`, `CP_SET_BIN*`, `CP_DRAW_INDX_2_BIN`), A22x hardware binning.
- Semantics of many ALU opcodes that no driver emits (MUL_CONST_*, *_FF, *_CLAMP, KILL* vector forms, MAX4, DST, MOVA,
  PRED_SET_CLR/RESTORE) and of LOOP_START/LOOP_END and the COND_EXEC_PRED_CLEAN variants.
- Whether the second context-register bank (0x2400-0x27ff) is real; `MH_MMU_CONFIG` BEH_TRAN_FLT behaviour.
- MSAA, compute (`CP_RUN_OPENCL`), and the A22x hardware fast-clear paths beyond what Mesa uses.
- Which Qualcomm SoCs carry A200, A205 and A220 (the sources name only i.MX51/i.MX53 and MSM8960 v3).
- The registers at 0x0580-0x0587 in the Linux dump lists; the trigger type of the GPU interrupt line.
- The protected register set and the exact condition for T0_PACKET_IN_IB; bit 0 of a type-3 header.
- The ALLOC size field for memory exports (Isa companion), and whether a 4-component fetch used for 3-component vertex data
  can read past the end of the buffer.
- Occlusion queries (`RB_SAMPLE_COUNT_CTL`, `CP_VIZ_QUERY`): no driver implements them.
- Mesa tiles surfaces only behind a debug option, so the tiled layout has never been exercised by default.
- Everything here comes from open-source drivers; nothing was checked on hardware for this document.
