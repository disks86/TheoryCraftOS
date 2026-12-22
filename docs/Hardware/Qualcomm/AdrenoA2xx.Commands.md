# Adreno A2xx command-stream reference (generated)

Companion to [AdrenoA2xx.md](AdrenoA2xx.md). Generated from Mesa `src/freedreno/registers/adreno/adreno_pm4.xml`, Mesa commit
3a97c266, keeping only the entries the database marks as valid on A2XX (no variant restriction, or a variant range that
includes A2XX), then completed by hand from two more sources: the msm-3.4 KGSL driver
(`CyanogenMod/android_kernel_google_msm` commit 1eec0b48, `drivers/gpu/msm/adreno_pm4types.h`, `adreno_a2xx.c`,
`adreno.c`, `adreno_ringbuffer.c`, `kgsl_iommu.c`), which drove the same microcode in Qualcomm's own Android kernels, and
Xenia (`xenia-project/xenia` commit 95a5c3ee, `src/xenia/gpu/xenos.h`, `pm4_command_processor_implement.h`) for the AMD
Xenos command processor the A2xx CP descends from. The database notes that variant markings may not be fully accurate;
an opcode is known to work on the A2xx microcode when one of the A2xx drivers emits it.
General PM4 packet framing is described in the main document and in [AdrenoCommandStream.md](AdrenoCommandStream.md).

## Type-3 opcodes

"Used" says which A2xx driver emits the packet: L = Linux, M = Mesa, K = KGSL on A2xx (KGSL use on A3xx only is not
counted). Payloads of used packets are in the main document, in the ContextSwitch companion or below. A packet that no
A2xx driver emits is listed because the Mesa database, KGSL's header or Xenia names it for this CP generation; whether the
A2xx microcode implements it has not been tested (main document, Open gaps). Descriptions are summaries, not
specifications.

| Opcode | Name | Used | Summary |
|---|---|---|---|
| 0x10 | CP_NOP | M K | Skip the payload dwords (padding, markers). |
| 0x13 | CP_WAIT_FOR_ME | K |  The PFP waits until the queue between the PFP and the ME is empty; one dword (0). KGSL uses it in the SoC-IOMMU page-table switch, i.e. only on an A225 with the IOMMU and new enough microcode (main document, Section 8). |
| 0x17 | IN_IB_PREFETCH_END |  | Internal to the microcode; never placed in a command stream by a driver. |
| 0x1f | IN_SUBBLK_PREFETCH |  | Internal to the microcode. |
| 0x20 | IN_INSTR_PREFETCH |  | Internal to the microcode. |
| 0x21 | CP_REG_RMW | K | Read-modify-write a register: dword 1 register offset, dword 2 AND mask, dword 3 OR value (new = (old & mask) \| value). KGSL uses it on `CP_SCRATCH_REG2` in the context restore. |
| 0x22 | CP_DRAW_INDX | M K | Draw: viz-query dword, draw initiator, then (A22x) index count and optional index buffer address/size. |
| 0x23 | CP_VIZ_QUERY |  | Begin/end a visibility query extent (Mesa and KGSL name it; no A2xx driver emits it; Xenia's description agrees). |
| 0x25 | CP_SET_STATE |  | Fetch state sub-blocks and start shader code DMA. |
| 0x26 | CP_WAIT_FOR_IDLE | L M K | Wait until the 3D pipeline is idle before the next packet; one dword payload (0). |
| 0x27 | CP_IM_LOAD | K | Load shader instruction memory from a GPU address: dword 1 = GPU address \| shader type (0 vertex, 1 pixel, 2 shared, in the low 2 bits), dword 2 = start [31:16] \| size in dwords [15:0]. KGSL context restore. |
| 0x2b | CP_IM_LOAD_IMMEDIATE | M K | Load shader instruction memory from the packet payload. |
| 0x2c | CP_IM_STORE | K | Copy the current program of one stage to system memory: dword 1 = destination GPU address \| shader type (as IM_LOAD), dword 2 = GPU address of a dword into which the CP writes that program's start [31:16] \| size [15:0] (KGSL points it at the start/size dword of its later `CP_IM_LOAD`). KGSL context save (ContextSwitch companion). |
| 0x2d | CP_SET_CONSTANT | M K | Write constants, fetch constants, bool/loop constants or context registers (type in bits 16+ of dword 0). |
| 0x2e | CP_LOAD_CONSTANT_CONTEXT | M K | Load constants or registers from memory: dword 1 = GPU address (bit 24 set = also shadow later writes to this memory, KGSL), dword 2 = type [31:16] \| offset (as `CP_SET_CONSTANT`), dword 3 = count in dwords. |
| 0x2f | CP_SET_BIN_DATA |  | Set binning data address and size address (Mesa, KGSL); Xenia names 0x2f LOAD_ALU_CONSTANT (load constants from memory) for Xenos. |
| 0x30 | CP_LOAD_STATE |  | A3xx state load (KGSL's header marks it A3xx); not an A2xx packet. |
| 0x31 | CP_RUN_OPENCL |  | Mesa's name; KGSL calls it CP_EXEC_CL. A compute dispatch of the vendor OpenCL stack; no open driver emits it and the payload is not documented anywhere (main document, Open gaps). |
| 0x32 | CP_COND_INDIRECT_BUFFER_PFD |  | Conditional IB call, prefetch disabled (KGSL header). Used by KGSL on A3xx only; payload not shown for A2xx. |
| 0x34 | CP_DRAW_INDX_BIN | M K | Draw that also reads per-vertex bin data (A20x hardware binning). |
| 0x35 | CP_DRAW_INDX_2_BIN |  | Embedded-index draw that also reads bin data. |
| 0x36 | CP_DRAW_INDX_2 |  | Draw with the indices embedded in the packet. |
| 0x37 | CP_INDIRECT_BUFFER_PFD | L M K | Call an indirect buffer with prefetch disabled; payload address, size in dwords. |
| 0x3a | CP_COND_INDIRECT_BUFFER_PFE |  | Conditional IB call with prefetch (KGSL header); not used on A2xx. |
| 0x3b | CP_INVALIDATE_STATE | M K | Invalidate cached state pointers selected by a mask. |
| 0x3c | CP_WAIT_REG_MEM |  | Wait until a register or memory word compares true against a reference. |
| 0x3d | CP_MEM_WRITE | M K | Write the following dwords to a GPU address. |
| 0x3e | CP_REG_TO_MEM | M K | Copy a register (optionally accumulate) to memory. |
| 0x3f | CP_INDIRECT_BUFFER |  | Call an indirect buffer with prefetch (address, size in dwords); KGSL calls it CP_INDIRECT_BUFFER_PFE. On Xenos the prefetch parser looks for this opcode to prefetch the IB (Xenia). A2xx drivers use 0x37. |
| 0x40 | CP_INTERRUPT | L K | Raise a CP interrupt; payload selects the source (0x80000000 = RB interrupt). |
| 0x44 | CP_COND_EXEC |  | Execute the following dwords only if a condition in memory holds (KGSL uses it on A3xx only). |
| 0x45 | CP_COND_WRITE |  | Conditionally write memory or a register after a compare. |
| 0x46 | CP_EVENT_WRITE | L M K | Send a VGT event; with a timestamp event, also write a value to memory when it completes. |
| 0x47 | IN_INSTR_MATCH |  | Internal to the microcode. |
| 0x48 | CP_ME_INIT | L K | Initialise the micro engine; 18-dword payload on A2xx (main document, Initialization). |
| 0x49 | IN_CONST_PREFETCH |  | Internal to the microcode. |
| 0x4a | CP_SET_SHADER_BASES | M K | Repartition shader instruction memory between VS and PS. |
| 0x4b | CP_SET_DRAW_INIT_FLAGS | M K | A22x: a value ORed into every draw initiator. A20x: CP_SET_BIN_BASE_OFFSET (KGSL and Xenia name), an offset added to the bin base of `CP_DRAW_INDX_BIN`; KGSL writes it at context switch, Mesa writes the bin-data base. |
| 0x4c | CP_SET_BIN |  | Set the current bin rectangle (x1,y1)-(x2,y2). |
| 0x4f | CP_MEM_WRITE_CNTR |  | Write `CP_PROG_COUNTER` to memory (KGSL, Xenia). |
| 0x50 | CP_SET_BIN_MASK |  | Set the 64-bit bin mask in the PFP. |
| 0x51 | CP_SET_BIN_SELECT |  | Set the 64-bit bin select in the PFP. |
| 0x52 | CP_WAIT_REG_EQ | M | Wait until (register & mask) equals a value; Mesa payload: register offset, value, mask, 1. |
| 0x53 | CP_WAIT_REG_GTE |  | Wait until a register is greater than or equal to a value. |
| 0x54 | (Xenos CP_INTERRUPT) |  | Xenia gives 0x54 as the interrupt packet of the Xenos CP; on A2xx KGSL and Mesa use 0x40. Do not use 0x54 on A2xx. |
| 0x55 | IN_INCR_UPDT_STATE |  | Internal to the microcode per Mesa; Xenia names it SET_CONSTANT2 (incremental state update) on Xenos. |
| 0x56 | IN_INCR_UPDT_CONST |  | Internal to the microcode per Mesa; Xenia names it SET_SHADER_CONSTANTS on Xenos. |
| 0x57 | IN_INCR_UPDT_INSTR |  | Internal to the microcode. |
| 0x58 | CP_EVENT_WRITE_SHD |  | Event write for VS/PS done. |
| 0x59 | CP_EVENT_WRITE_CFL |  | Event write for cache-flush done. |
| 0x5a | CP_EVENT_WRITE_EXT |  | Event write for a screen-extent event (Xenia; Xenos). |
| 0x5b | CP_EVENT_WRITE_ZPD |  | Event write for Z-pass done; on Xenos the sample count goes to `RB_SAMPLE_COUNT_ADDR` (main document, Section 11). |
| 0x5c | CP_WAIT_UNTIL_READ |  | Wait until outstanding reads complete. |
| 0x5d | CP_WAIT_IB_PFD_COMPLETE |  | Wait until base/size writes issued by an IB_PFD packet are done. |
| 0x5e | CP_CONTEXT_UPDATE | K | Update the current context if needed; one dword (0). KGSL issues it before reading context registers in the save path when shadow writes are disabled. |
| 0x5f | CP_SET_PROTECTED_MODE | L K | Enable (1) or disable (0) register protection checking. KGSL notes that `CP_WAIT_REG_MEM` and `CP_TEST_TWO_MEMS` turn protection back on, so it disables it again after them. |
| 0x6f | CP_BOOTSTRAP_UCODE |  | Microcode bootstrap (KGSL uses it on A3xx only). |
| 0x71 | CP_TEST_TWO_MEMS | K | Compare two memory dwords with values given in the packet (three dwords: address 1, address 2, 0); KGSL uses it as a CPU/GPU lock for the SoC-IOMMU switch (A225 with the IOMMU only). Re-enables protected mode. |

## `vgt_event_type` (CP_EVENT_WRITE event numbers)

| Value | Name |
|---|---|
| 0x00 | VS_DEALLOC |
| 0x01 | PS_DEALLOC |
| 0x02 | VS_DONE_TS |
| 0x03 | PS_DONE_TS |
| 0x04 | CACHE_FLUSH_TS |
| 0x05 | CONTEXT_DONE |
| 0x06 | CACHE_FLUSH |
| 0x07 | VIZQUERY_START |
| 0x08 | VIZQUERY_END |
| 0x09 | SC_WAIT_WC |
| 0x0d | RST_PIX_CNT |
| 0x0e | RST_VTX_CNT |
| 0x0f | TILE_FLUSH |
| 0x10 | STAT_EVENT |
| 0x14 | CACHE_FLUSH_AND_INV_TS_EVENT |
| 0x15 | ZPASS_DONE |
| 0x16 | CACHE_FLUSH_AND_INV_EVENT |
| 0x17 | PERFCOUNTER_START |
| 0x18 | PERFCOUNTER_STOP |
| 0x1b | VS_FETCH_DONE |
| 0x1c | FACENESS_FLUSH |

## `pc_di_primtype` (draw initiator primitive type)

| Value | Name |
|---|---|
| 0 | DI_PT_NONE |
| 1 | DI_PT_POINTLIST_PSIZE |
| 2 | DI_PT_LINELIST |
| 3 | DI_PT_LINESTRIP |
| 4 | DI_PT_TRILIST |
| 5 | DI_PT_TRIFAN |
| 6 | DI_PT_TRISTRIP |
| 7 | DI_PT_LINELOOP |
| 8 | DI_PT_RECTLIST |
| 9 | DI_PT_POINTLIST |
| 0xa | DI_PT_LINE_ADJ |
| 0xb | DI_PT_LINESTRIP_ADJ |
| 0xc | DI_PT_TRI_ADJ |
| 0xd | DI_PT_TRISTRIP_ADJ |

## `pc_di_src_sel` (index source)

| Value | Name |
|---|---|
| 0 | DI_SRC_SEL_DMA |
| 1 | DI_SRC_SEL_IMMEDIATE |
| 2 | DI_SRC_SEL_AUTO_INDEX |
| 3 | DI_SRC_SEL_AUTO_XFB |

## `pc_di_face_cull_sel`

| Value | Name |
|---|---|
| 0 | DI_FACE_CULL_NONE |
| 1 | DI_FACE_CULL_FETCH |
| 2 | DI_FACE_BACKFACE_CULL |
| 3 | DI_FACE_FRONTFACE_CULL |

## `pc_di_index_size` (encoded as bit 11 = low bit, bit 13 = high bit, see main document)

| Value | Name |
|---|---|
| 0 | INDEX_SIZE_IGN |
| 0 | INDEX_SIZE_16_BIT |
| 1 | INDEX_SIZE_32_BIT |
| 2 | INDEX_SIZE_8_BIT |
| - | INDEX_SIZE_INVALID |

## `pc_di_vis_cull_mode`

| Value | Name |
|---|---|
| 0 | IGNORE_VISIBILITY |
| 1 | USE_VISIBILITY |

## `cp_cond_function`

| Value | Name |
|---|---|
| 0 | WRITE_ALWAYS |
| 1 | WRITE_LT |
| 2 | WRITE_LE |
| 3 | WRITE_EQ |
| 4 | WRITE_NE |
| 5 | WRITE_GE |
| 6 | WRITE_GT |

## `vgt_draw_initiator` bit set (A2xx/A3xx layout)

| Bits | Field | Type |
|---|---|---|
| 31:24 | NUM_INSTANCES | uint |
| 14 | PRE_DRAW_INITIATOR_ENABLE | boolean |
| 13 | SMALL_INDEX | boolean |
| 12 | NOT_EOP | boolean |
| 11 | INDEX_SIZE | enum `pc_di_index_size` |
| 10:9 | VIS_CULL | enum `pc_di_vis_cull_mode` |
| 7:6 | SOURCE_SELECT | enum `pc_di_src_sel` |
| 5:0 | PRIM_TYPE | enum `pc_di_primtype` |

## Packet payload layouts

Dword numbers count from the first dword after the type-3 header. Where the database gives a 32-bit and a 64-bit form, the
A2XX (32-bit address) form is shown.

### CP_DRAW_INDX

| Dword | Name | Fields |
|---|---|---|
| 0 | 0 | `[31:0]` VIZ_QUERY |
| 1 | 1 | `[31:24]` NUM_INSTANCES (uint)<br>`[14]` PRE_DRAW_INITIATOR_ENABLE (boolean)<br>`[13]` SMALL_INDEX (boolean)<br>`[12]` NOT_EOP (boolean)<br>`[11]` INDEX_SIZE (enum `pc_di_index_size`)<br>`[10:9]` VIS_CULL (enum `pc_di_vis_cull_mode`)<br>`[7:6]` SOURCE_SELECT (enum `pc_di_src_sel`)<br>`[5:0]` PRIM_TYPE (enum `pc_di_primtype`) |
| 2 | 2 | `[31:0]` NUM_INDICES (uint) |
| 3 | 3 | `[31:0]` INDX_BASE |
| 4 | 4 | `[31:0]` INDX_SIZE |

### CP_DRAW_INDX_2

| Dword | Name | Fields |
|---|---|---|
| 0 | 0 | `[31:0]` VIZ_QUERY |
| 1 | 1 | `[31:24]` NUM_INSTANCES (uint)<br>`[14]` PRE_DRAW_INITIATOR_ENABLE (boolean)<br>`[13]` SMALL_INDEX (boolean)<br>`[12]` NOT_EOP (boolean)<br>`[11]` INDEX_SIZE (enum `pc_di_index_size`)<br>`[10:9]` VIS_CULL (enum `pc_di_vis_cull_mode`)<br>`[7:6]` SOURCE_SELECT (enum `pc_di_src_sel`)<br>`[5:0]` PRIM_TYPE (enum `pc_di_primtype`) |
| 2 | 2 | `[31:0]` NUM_INDICES (uint) |

### CP_SET_BIN

| Dword | Name | Fields |
|---|---|---|
| 0 | 0 |  |
| 1 | 1 | `[31:16]` Y1 (uint)<br>`[15:0]` X1 (uint) |
| 2 | 2 | `[31:16]` Y2 (uint)<br>`[15:0]` X2 (uint) |

### CP_SET_BIN_DATA

| Dword | Name | Fields |
|---|---|---|
| 0 | 0 | `[31:0]` BIN_DATA_ADDR (hex) |
| 1 | 1 | `[31:0]` BIN_SIZE_ADDRESS |

### CP_REG_RMW

| Dword | Name | Fields |
|---|---|---|
| 0 | 0 | `[31]` SRC0_IS_REG (boolean)<br>`[30]` SRC1_IS_REG (boolean)<br>`[29]` SRC1_ADD (boolean)<br>`[28:24]` ROTATE (uint)<br>`[17:0]` DST_REG (hex) |
| 1 | 1 | `[31:0]` SRC0 (uint) |
| 2 | 2 | `[31:0]` SRC1 (uint) |

### CP_REG_TO_MEM

| Dword | Name | Fields |
|---|---|---|
| 0 | 0 | `[31]` ACCUMULATE (boolean)<br>`[30]` IS_64B (boolean)<br>`[29:18]` CNT (uint)<br>`[17:0]` REG (register offset) |
| 1 | DEST | 32-bit GPU address on A2xx |

### CP_MEM_WRITE

| Dword | Name | Fields |
|---|---|---|
| 0 | ADDR | 32-bit GPU address (dword aligned) |
| 1..n | DATA | dwords written to ADDR, ADDR+4, ... |

### CP_COND_WRITE

| Dword | Name | Fields |
|---|---|---|
| 0 | 0 | `[8]` WRITE_MEMORY (boolean)<br>`[4]` POLL_MEMORY (boolean)<br>`[2:0]` FUNCTION (enum `cp_cond_function`) |
| 1 | 1 | `[31:0]` POLL_ADDR (hex) |
| 2 | 2 | `[31:0]` REF |
| 3 | 3 | `[31:0]` MASK |
| 4 | 4 | `[31:0]` WRITE_ADDR (hex) |
| 5 | 5 | `[31:0]` WRITE_DATA |

### CP_EVENT_WRITE

| Dword | Name | Fields |
|---|---|---|
| 0 | 0 | `[31]` IRQ (boolean)<br>`[30]` TIMESTAMP (boolean)<br>`[7:0]` EVENT (enum `vgt_event_type`) |
| 1 | ADDR | 32-bit GPU address written when a timestamp event (`*_TS`) completes; omit with plain events |
| 2 | DATA | 32-bit value written to ADDR |

## Enumerations referenced above
