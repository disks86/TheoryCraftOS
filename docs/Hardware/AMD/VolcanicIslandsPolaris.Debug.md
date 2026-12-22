# AMD GFX8: wave state dumps and performance counters

Companion of [VolcanicIslandsPolaris.md](VolcanicIslandsPolaris.md), section 6.1. Written by hand (not generated) from Linux
`drivers/gpu/drm/amd/amdgpu/gfx_v8_0.c` (`gfx_v8_0_read_wave_data`, `gfx_v8_0_read_wave_sgprs`, `wave_read_ind`,
`wave_read_regs`), `include/asic_reg/gca/gfx_8_0_d.h`, `gfx_8_0_sh_mask.h`, `gfx_8_0_enum.h` (Linux commit 21eda3ea) and Mesa
`src/amd/common/ac_perfcounter.c`, `ac_cmdbuf_cp.c`, `ac_sqtt.c`, `src/gallium/drivers/radeonsi/si_perfcounter.c`,
`src/amd/registers/gfx8.json` (Mesa commit 3a97c266).

## 1. Reading wave state through the SQ indirect registers

`SQ_IND_INDEX` (mm 0x2378) and `SQ_IND_DATA` (mm 0x2379):

| `SQ_IND_INDEX` bits | Field |
|---|---|
| 3:0 | `WAVE_ID` (wave slot within the SIMD) |
| 5:4 | `SIMD_ID` |
| 11:6 | `THREAD_ID` (lane, for per-lane registers) |
| 12 | `AUTO_INCR`: each data read advances `INDEX` by one |
| 13 | `FORCE_READ`: read even while the wave is running |
| 14 | `READ_TIMEOUT` (status) |
| 15 | `UNINDEXED` |
| 31:16 | `INDEX`: the register index in the wave's indirect space |

Index space (`gfx_8_0_enum.h`, `SQ_IND_CMD` offsets; the same values are in `gfx_7_2_enum.h` and `gfx_8_1_enum.h`):

| Range | Size | Content |
|---|---|---|
| 0x000 | 8 | global registers |
| 0x008 | 8 | local registers |
| 0x010 | 0x1F0 | wave hardware registers (below) |
| 0x200 | 0x200 | the wave's SGPRs (`SQIND_WAVE_SGPRS_OFFSET`), SGPR n at 0x200 + n |

Wave hardware register indices (`ixSQ_WAVE_*` in `gfx_8_0_d.h`):

| Index | Register | Index | Register |
|---|---|---|---|
| 0x11 | `MODE` | 0x1B | `INST_DW1` |
| 0x12 | `STATUS` | 0x1C | `IB_DBG0` |
| 0x13 | `TRAPSTS` | 0x1D | `IB_DBG1` |
| 0x14 | `HW_ID` | 0x26C, 0x26D | `TBA_LO`, `TBA_HI` |
| 0x15 | `GPR_ALLOC` | 0x26E, 0x26F | `TMA_LO`, `TMA_HI` |
| 0x16 | `LDS_ALLOC` | 0x270 to 0x27B | `TTMP0` to `TTMP11` |
| 0x17 | `IB_STS` | 0x27C | `M0` |
| 0x18, 0x19 | `PC_LO`, `PC_HI` | 0x27E, 0x27F | `EXEC_LO`, `EXEC_HI` |
| 0x1A | `INST_DW0` | | |

(The trap and special registers 0x26C to 0x27F lie inside the SGPR window: they are the high SGPR numbers of the scalar register
file as the instruction set numbers them, see [GcnShaderIsa.md](GcnShaderIsa.md).)

Procedure (the kernel's debug interface uses it under its GRBM-index lock):

1. Select the shader engine, shader array and CU: `GRBM_GFX_INDEX` with `SE_INDEX`, `SH_INDEX` and `INSTANCE_INDEX` = CU number.
2. One register: write `SQ_IND_INDEX` = (index << 16) | (SIMD << 4) | wave | `FORCE_READ`; read `SQ_IND_DATA`.
3. A block (SGPRs): write `SQ_IND_INDEX` = ((0x200 + first SGPR) << 16) | (SIMD << 4) | wave | `FORCE_READ` | `AUTO_INCR` with thread 0;
   read `SQ_IND_DATA` once per SGPR.
4. Restore `GRBM_GFX_INDEX` to broadcast (0xE0000000).

The kernel's wave dump record (format version 0) is, in this order: `STATUS`, `PC_LO`, `PC_HI`, `EXEC_LO`, `EXEC_HI`, `HW_ID`,
`INST_DW0`, `INST_DW1`, `GPR_ALLOC`, `LDS_ALLOC`, `TRAPSTS`, `IB_STS`, `TBA_LO`, `TBA_HI`, `TMA_LO`, `TMA_HI`, `IB_DBG0`, `M0`,
`MODE`. GFX8 offers no VGPR read through this interface in the reference driver (the GFX9 and later drivers read VGPRs through the
`THREAD_ID` field; whether the GFX8 SQ supports a VGPR window is not stated in the GFX8 headers, which define no VGPR offset).

Fields of `STATUS`, `HW_ID`, `GPR_ALLOC`, `LDS_ALLOC`, `TRAPSTS`, `IB_STS` and `MODE` are listed in
[VolcanicIslandsPolaris.KernelRegisters.md](VolcanicIslandsPolaris.KernelRegisters.md) under the SQ block (the `SQ_WAVE_*` types).

Other wave-control means: `SQ_CMD` (kill or halt waves by VMID, main document section 10.4) and the SQ interrupt words (main
document section 14.4).

## 2. Performance counters

### 2.1 Blocks

Each block has a number of counters, each with a select register (event number) and a 64-bit counter (LO at the listed
offset, HI at LO + 4; successive counters at +8 unless listed). Offsets are **byte** offsets in the user-config space written with
`SET_UCONFIG_REG` (dword index = offset / 4). "SE" blocks exist per shader engine and are addressed through `GRBM_GFX_INDEX`;
"instances" are further selected by `INSTANCE_INDEX`. Selector counts are Mesa's maximum per GFX8 (the number of events a select
register accepts, not checked per chip).

| Block | Counters | Per | Select registers (counter 0..n) | Counter 0 LO | Events (GFX8) |
|---|---|---|---|---|---|
| CB | 4 | SE, instance groups | 0x37004, 0x3700C, 0x37010, 0x37014 (SELECT1 of counter 0: 0x37008) | 0x35018 | 405 |
| CPF | 2 | global | 0x3601C, 0x36014 (SELECT1 0x36018) | 0x34028 (counter 1: 0x34020) | 19 |
| CPG | 2 | global | 0x36008, 0x36000 (SELECT1 0x36004) | 0x34008 (counter 1: 0x34000) | 48 |
| CPC | 2 | global | 0x36024, 0x3600C (SELECT1 0x36010) | 0x34018 (counter 1: 0x34010) | 24 |
| DB | 4 | SE, instance groups | 0x37100, 0x37108, 0x37110, 0x37118 (SELECT1 0x37104, 0x3710C) | 0x35100 | 257 |
| GDS | 4 | global | 0x36A00, 0x36A04, 0x36A08, 0x36A0C (SELECT1 0x36A10) | 0x34A00 | 121 |
| GRBM | 2 | global | 0x36100, 0x36104 | 0x34100 (counter 1: 0x3410C) | 34 |
| GRBM_SE | 4 | global (one counter per SE) | 0x36108, 0x3610C, 0x36110, 0x36114 (`GRBM_SE0..3_PERFCOUNTER_SELECT`) | 0x34114 | 15 |
| IA | 4 | global | 0x36210, 0x36214, 0x36218, 0x3621C (SELECT1 0x36220) | 0x34220 | 24 |
| PA_SC | 8 | SE | 0x36500, 0x36508, 0x3650C, 0x36510, 0x36514, 0x36518, 0x3651C, 0x36520 (SELECT1 0x36504) | 0x34500 | 397 |
| PA_SU | 4 | SE | 0x36400, 0x36408, 0x36410, 0x36414 (SELECT1 0x36404, 0x3640C) | 0x34400 | 154 |
| SPI | 6 | SE | 0x36600, 0x36604, 0x36608, 0x3660C, 0x36620, 0x36624 (SELECT1 0x36610 to 0x3661C) | 0x34604 | 197 |
| SQ | 8 used by Mesa (select registers exist for 16) | SE, shader-stage filtered | 0x36700 + 4 n, n = 0..15; Mesa ORs `SQC_BANK_MASK` = 15, `SQC_CLIENT_MASK` = 15, `SIMD_MASK` = 15 into the event number (`PERF_SEL`, bits 8:0) | 0x34700 | 273 |
| SX | 4 | SE | 0x36900, 0x36904, 0x36908, 0x3690C (SELECT1 0x36910, 0x36914) | 0x34900 | 34 |
| TA | 2 | SE, instance groups, shader window | 0x36B00, 0x36B08 (SELECT1 0x36B04) | 0x34B00 | 119 |
| TD | 2 | SE, instance groups, shader window | 0x36C00, 0x36C08 (SELECT1 0x36C04) | 0x34C00 | 55 |
| TCA | 4 | instance groups (2 instances) | 0x36E40, 0x36E48, 0x36E50, 0x36E54 (SELECT1 0x36E44, 0x36E4C) | 0x34E40 | 35 |
| TCC | 4 | instance groups (one per memory channel) | 0x36E00, 0x36E08, 0x36E10, 0x36E14 (SELECT1 0x36E04, 0x36E0C) | 0x34E00 | 192 |
| TCP | 4 | SE, instance groups, shader window | 0x36D00, 0x36D08, 0x36D10, 0x36D14 (SELECT1 0x36D04, 0x36D0C) | 0x34D00 | 180 |
| VGT | 4 | SE | 0x36230, 0x36234, 0x36238, 0x3623C (SELECT1 0x36240, 0x36244) | 0x34240 | 147 |
| WD | 4 | global | 0x36200, 0x36204, 0x36208, 0x3620C | 0x34200 | 37 |
| MC, SRBM | 4, 2 | | Mesa exposes them as placeholders that always read 0 | | 22, 27 |

The event numbers and their hardware identifiers for every block except SX and GDS are in the Linux GFX8 headers
(`gfx_8_0_enum.h`, `gfx_8_1_enum.h`) and are listed, with the GFX 8.1 (Stoney) differences and a comparison with Mesa's limits,
in [VolcanicIslandsPolaris.PerfCounters.md](VolcanicIslandsPolaris.PerfCounters.md). The headers give identifiers only, no
descriptions; a driver needs neither to run (main document, Open gaps).

### 2.2 Sampling sequence (radeonsi)

On the graphics ring:

1. `CP_PERFMON_CNTL` (user config 0x36020): `PERFMON_STATE` = 0 (disable and reset).
2. For SQ counters: `SQ_PERFCOUNTER_CTRL` (0x36780) = the stage mask (bit 0 PS, 1 VS, 2 GS, 3 ES, 4 HS, 5 LS, 6 CS), followed by
   `SQ_PERFCOUNTER_MASK` (0x36784) = 0xFFFFFFFF (written as one two-register sequence).
3. Inhibit perfmon clock gating: `RLC_PERFMON_CLK_CNTL` (0x372FC) `PERFMON_CLOCK_STATE` = 1.
4. Per block and instance: `GRBM_GFX_INDEX` for the SE and instance (broadcast for the rest), then each counter's select register =
   event number, and each SELECT1 register = 0.
5. `GRBM_GFX_INDEX` = broadcast.
6. Start: write a "not ready" marker to the result buffer; `EVENT_WRITE` `PERFCOUNTER_START` (event 23); `CP_PERFMON_CNTL`
   `PERFMON_STATE` = 1 (start counting).
7. Stop: end-of-pipe event `BOTTOM_OF_PIPE_TS` writing 0 to the marker and `WAIT_REG_MEM` for it; `EVENT_WRITE`
   `PERFCOUNTER_SAMPLE` (27); `EVENT_WRITE` `PERFCOUNTER_STOP` (24); `CP_PERFMON_CNTL` = `PERFMON_STATE` 2 (stop) with
   `PERFMON_SAMPLE_ENABLE` (bit 10).
8. Read: per SE and instance, select with `GRBM_GFX_INDEX`, then for each counter `COPY_DATA` with source select 4 (performance
   counter register), destination memory, `COUNT_SEL` (64-bit); restore broadcast; `RLC_PERFMON_CLK_CNTL` = 0.

`CP_PERFMON_CNTL` fields: `PERFMON_STATE` 3:0 (0 disable and reset, 1 start, 2 stop, 4 disable-and-reset phantom, 5
count-and-dump phantom), `SPM_PERFMON_STATE` 7:4, `PERFMON_ENABLE_MODE` 9:8, `PERFMON_SAMPLE_ENABLE` 10.

For compute queues the kernel compute scheduler can enable counting per queue through `compute_perfcount_enable` in the MQD
([VolcanicIslandsPolaris.Kfd.md](VolcanicIslandsPolaris.Kfd.md) section 3).

### 2.3 Streaming performance monitor

Mesa's tables list the SPM wiring of each GFX8 block (modules and wires: CB 1/2, CPC 1/2, CPF 1/2, CPG 1/2, DB 2/3, GDS 1/2, IA 1/2,
PA_SC 1/2, PA_SU 2/3, SPI 4/8, SQ 0/8, SX 2/4, TA 1/2, TD 1/2, TCA 2/4, TCC 2/4, TCP 2/3, VGT 2/3), but neither Mesa driver
enables SPM below GFX10 (radeonsi `gfx/si_sqtt.c`, RADV `radv_device.c`), and no other source read programs it on GFX8. The GFX8 SPM
programming sequence is therefore not known (main document, Open gaps).

### 2.4 SQ thread trace (SQTT)

Supported on GFX8 by radeonsi (`gfx/si_sqtt.c`, which refuses only GFX7 and older) and through the shared code in Mesa
`ac_sqtt.c`. Register fields (byte offsets, user-config space unless noted; from `gfx8.json`):

| Register | Offset | Fields |
|---|---|---|
| `SQ_THREAD_TRACE_BASE` | 0x30CC0 | buffer address bits 43:12 (address >> 12) |
| `SQ_THREAD_TRACE_SIZE` | 0x30CC4 | `SIZE` 21:0, in 4 KiB units |
| `SQ_THREAD_TRACE_MASK` | 0x30CC8 | `CU_SEL` 4:0, `SH_SEL` 5, `REG_STALL_EN` 7, `SIMD_EN` 11:8, `VM_ID_MASK` 13:12, `SPI_STALL_EN` 14, `SQ_STALL_EN` 15, `RANDOM_SEED` 31:16 |
| `SQ_THREAD_TRACE_TOKEN_MASK` | 0x30CCC | `TOKEN_MASK` 15:0, `REG_MASK` 23:16, `REG_DROP_ON_STALL` 24 |
| `SQ_THREAD_TRACE_PERF_MASK` | 0x30CD0 | `SH0_MASK` 15:0, `SH1_MASK` 31:16 |
| `SQ_THREAD_TRACE_CTRL` | 0x30CD4 | `RESET_BUFFER` 31 |
| `SQ_THREAD_TRACE_MODE` | 0x30CD8 | `MASK_PS` 2:0, `MASK_VS` 5:3, `MASK_GS` 8:6, `MASK_ES` 11:9, `MASK_HS` 14:12, `MASK_LS` 17:15, `MASK_CS` 20:18, `MODE` 22:21, `CAPTURE_MODE` 24:23, `AUTOFLUSH_EN` 25, `PRIV` 26, `ISSUE_MASK` 28:27, `TEST_MODE` 29, `INTERRUPT_EN` 30, `WRAP` 31 |
| `SQ_THREAD_TRACE_BASE2` | 0x30CDC | `ADDR_HI` 3:0 (address bits 47:44) |
| `SQ_THREAD_TRACE_TOKEN_MASK2` | 0x30CE0 | 32-bit mask |
| `SQ_THREAD_TRACE_WPTR` | 0x30CE4 | `WPTR` 29:0, `READ_OFFSET` 31:30 |
| `SQ_THREAD_TRACE_STATUS` | 0x30CE8 | `FINISH_PENDING` 9:0, `FINISH_DONE` 25:16, `NEW_BUF` 29, `BUSY` 30, `FULL` 31 |
| `SQ_THREAD_TRACE_HIWATER` | 0x30CEC | `HIWATER` 2:0 |
| `SQ_THREAD_TRACE_USERDATA_0..3` | 0x30D00 to 0x30D0C | marker words written by the driver into the trace |
| `SQ_THREAD_TRACE_CNTR` | 0x8E40 (config space) | bytes written |
| `COMPUTE_THREAD_TRACE_ENABLE` | 0xB878 (SH space) | `THREAD_TRACE_ENABLE` 0 |
| `SPI_CONFIG_CNTL` | 0x9100 (config space, privileged) | `ENABLE_SQG_TOP_EVENTS` 24, `ENABLE_SQG_BOP_EVENTS` 25 |

Buffer: one 4 KiB-aligned area holding first a 12-byte information record per shader engine (three dwords: write pointer,
status, counter), padded to 4 KiB, then one trace buffer per shader engine of the same size (default 32 MiB, a multiple of 4 KiB;
Mesa doubles it and retries when a trace overflows).

Start (graphics ring or a compute queue):

1. Wait for idle: a barrier that waits for pixel and compute shaders, invalidates the instruction, scalar, vector and L2 caches and
   syncs the PFP to the ME (Descriptors companion section 7).
2. `RLC_PERFMON_CLK_CNTL.PERFMON_CLOCK_STATE` = 1 (keep the monitor clocks running).
3. `SPI_CONFIG_CNTL`: set `ENABLE_SQG_TOP_EVENTS` and `ENABLE_SQG_BOP_EVENTS`. On GFX8 this register is privileged: user space
   writes it with `COPY_DATA` from an immediate (source select 5) to destination select 4, the value in the third word and the
   register's dword index in the fifth.
4. For each shader engine that has at least one active CU (a disabled SE is skipped):
   1. `GRBM_GFX_INDEX` = this SE, SH 0, instance broadcast.
   2. In this order (Mesa notes that the order matters): `SQ_THREAD_TRACE_BASE2.ADDR_HI` = SE buffer address >> 44;
      `SQ_THREAD_TRACE_BASE` = address >> 12; `SQ_THREAD_TRACE_SIZE` = buffer size >> 12; `SQ_THREAD_TRACE_CTRL.RESET_BUFFER` = 1.
   3. `SQ_THREAD_TRACE_MASK`: `CU_SEL` = the CU to trace (Mesa passes the 1-based position of the lowest set bit of the SE's CU
      mask, as returned by `ffs`), `SH_SEL` 0, `SIMD_EN` 0xF, `VM_ID_MASK` 0, `REG_STALL_EN`, `SPI_STALL_EN`, `SQ_STALL_EN` = 1,
      `RANDOM_SEED` = 0xFFFF (GFX8 and older).
   4. `SQ_THREAD_TRACE_TOKEN_MASK`: `TOKEN_MASK` 0xBFFF, `REG_MASK` 0xFF, `REG_DROP_ON_STALL` 0.
   5. `SQ_THREAD_TRACE_PERF_MASK`: both SH masks 0xFFFF. `SQ_THREAD_TRACE_TOKEN_MASK2` = 0xFFFFFFFF.
      `SQ_THREAD_TRACE_HIWATER` = 4.
   6. `SQ_THREAD_TRACE_MODE`: each `MASK_xx` = 1 (all seven stages), `AUTOFLUSH_EN` = 1, `MODE` = 1 (on).
5. `GRBM_GFX_INDEX` = broadcast (SE, SH and instance broadcast bits).
6. Start: on the graphics ring `EVENT_WRITE` `THREAD_TRACE_START` (event 51, index 0); on a compute queue
   `COMPUTE_THREAD_TRACE_ENABLE` = 1.

Stop:

1. Graphics ring: `CONTEXT_CONTROL` with only the update-load and update-shadow enables; compute: a `NOP`. Wait for CP DMA to go
   idle, then the same wait-for-idle barrier as at the start.
2. Graphics: `EVENT_WRITE` `THREAD_TRACE_STOP` (52); compute: `COMPUTE_THREAD_TRACE_ENABLE` = 0. Then `EVENT_WRITE`
   `THREAD_TRACE_FINISH` (55) on either.
3. For each enabled SE: select it (SE, SH 0, instance broadcast); `SQ_THREAD_TRACE_MODE` = `MODE` 0 (all other fields 0);
   `WAIT_REG_MEM` (register space, function "equal", reference 0, mask = the `BUSY` bit, poll interval 4) on
   `SQ_THREAD_TRACE_STATUS`; then three `COPY_DATA` packets (source select 4, destination select 2 = memory through L2,
   write-confirm) copying `SQ_THREAD_TRACE_WPTR`, `SQ_THREAD_TRACE_STATUS` and `SQ_THREAD_TRACE_CNTR` into the SE's information
   record.
4. `GRBM_GFX_INDEX` = broadcast; clear the two `SPI_CONFIG_CNTL` event enables (same privileged write);
   `RLC_PERFMON_CLK_CNTL` = 0.

A trace is complete (not truncated) when the copied write pointer equals the copied counter; otherwise Mesa enlarges the buffer and
captures again. The token format of the trace data is not described in any source read (Mesa hands it to the Radeon GPU Profiler
unparsed); a driver does not need it.
