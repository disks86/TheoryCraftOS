# PowerVR Rogue: PDS instruction encoding

Companion to [PowerVrRogue.md](PowerVrRogue.md). Generated from Mesa `src/imagination/vulkan/pds/pvr_rogue_pds_defs.h`
and the enumerations of `src/imagination/pdsc/pdsc_isa.h` (Mesa 27.0.0-devel, commit 3a97c266). Every PDS
instruction is one 32-bit word. Field names are the definition names without the `PVR_ROGUE_PDSINST_` prefix;
the first word of the name is the instruction or operand class. Values listed next to a field are already shifted
down to the field (`DEFAULT` is the fixed opcode pattern of the instruction, shown shifted down too).
Rows marked (*) have only a shift in this header; their exact bit range is given in the packing table at
the end ("Instruction packing"), which is authoritative. `value bits` rows describe a value's own width, not a
position in the instruction word. The
`DOUT_FIELDS_*` rows with bit numbers above 31 are positions in the 64-bit DOUT source operand (a 64-bit
constant pair), not in the instruction word.

## Constants (opcode classes, register-bank ranges)

| Name | Value |
|------|------:|
| OPCODEA_MAD | 0x0 (0) |
| ALUM_UNSIGNED | 0x0 (0) |
| NEG_DISABLE | 0x0 (0) |
| NEG_ENABLE | 0x1 (1) |
| GR_DISABLE | 0x0 (0) |
| GR_ENABLE | 0x1 (1) |
| DDMAD_FIELDS_DEST_UNIFIED_STORE | 0x0 (0) |
| DDMAD_FIELDS_DEST_COMMON_STORE | 0x1 (1) |
| DDMAD_FIELDS_REPEAT_NOREPEAT | 0x0 (0) |
| DDMAD_FIELDS_REPEAT_REPEAT | 0x1 (1) |
| END_DISABLE | 0x0 (0) |
| END_ENABLE | 0x1 (1) |
| DOUT_FIELDS_DOUTD_DEST_UNIFIED_STORE | 0x0 (0) |
| DOUT_FIELDS_DOUTD_DEST_COMMON_STORE | 0x1 (1) |
| DOUT_FIELDS_DOUTD_REPEAT_NOREPEAT | 0x0 (0) |
| DOUT_FIELDS_DOUTD_REPEAT_REPEAT | 0x1 (1) |
| DOUT_FIELDS_DOUTW_DEST_UNIFIED_STORE | 0x0 (0) |
| DOUT_FIELDS_DOUTW_DEST_COMMON_STORE | 0x1 (1) |
| DOUT_FIELDS_DOUTI_PERSPECTIVE_DISABLE | 0x0 (0) |
| DOUT_FIELDS_DOUTI_PERSPECTIVE_ENABLE | 0x1 (1) |

## Instruction and operand fields

### OPCODEC

| Field | Bits | Values |
|-------|------|--------|
| OPCODEC | value bits 3:0 | ADD64=0x8, ADD32=0x9, SFTLP64=0xA, CMP=0xB, BRA=0xC, SP=0xD, DDMAD=0xE, DOUT=0xF |

### LOP

| Field | Bits | Values |
|-------|------|--------|
| LOP | value bits 2:0 | NONE=0x0, NOT=0x1, AND=0x2, OR=0x3, XOR=0x4, XNOR=0x5, NAND=0x6, NOR=0x7 |

### REGS64TP

| Field | Bits | Values |
|-------|------|--------|
| REGS64TP | value bits 4:0 | TEMP64=0x0, TEMP64_LOWER=0x0, TEMP64_UPPER=0xF, PTEMP64=0x1, PTEMP64_LOWER=0x10, PTEMP64_UPPER=0x1F |

### REGS32

| Field | Bits | Values |
|-------|------|--------|
| REGS32 | value bits 7:0 | CONST32=0x0, CONST32_LOWER=0x0, CONST32_UPPER=0x7F, TEMP32=0x1, TEMP32_LOWER=0x80, TEMP32_UPPER=0x9F, PTEMP32=0x2, PTEMP32_LOWER=0xC0, PTEMP32_UPPER=0xDF |

### SFTLP64

| Field | Bits | Values |
|-------|------|--------|
| SFTLP64_OPCODE | 31:28 | DEFAULT=0xA |
| SFTLP64_CC | 27 | ENABLE=0x1 |
| SFTLP64_LOP | from bit 24 (*) |  |
| SFTLP64_IM | from bit 23 (*) | ENABLE=0x1 |
| SFTLP64_SRC0 | from bit 18 (*) |  |
| SFTLP64_SRC1 | from bit 13 (*) |  |
| SFTLP64_SRC2 | from bit 5 (*) |  |
| SFTLP64_DST | from bit 0 (*) |  |

### OPCODEB

| Field | Bits | Values |
|-------|------|--------|
| OPCODEB | value bits 2:0 | SFTLP32=0x2, STM=0x3 |

### REGS32T

| Field | Bits | Values |
|-------|------|--------|
| REGS32T | value bits 4:0 | TEMP32=0x0, TEMP32_LOWER=0x0, TEMP32_UPPER=0x1F |

### REGS32TP

| Field | Bits | Values |
|-------|------|--------|
| REGS32TP | value bits 5:0 | TEMP32=0x0, TEMP32_LOWER=0x0, TEMP32_UPPER=0x1F, PTEMP32=0x1, PTEMP32_LOWER=0x20, PTEMP32_UPPER=0x3F |

### SFTLP32

| Field | Bits | Values |
|-------|------|--------|
| SFTLP32_OPCODE | 31:29 | DEFAULT=0x2 |
| SFTLP32_IM | from bit 28 (*) | ENABLE=0x1 |
| SFTLP32_CC | from bit 27 (*) | ENABLE=0x1 |
| SFTLP32_LOP | from bit 24 (*) |  |
| SFTLP32_SRC0 | from bit 19 (*) |  |
| SFTLP32_SRC1 | from bit 11 (*) |  |
| SFTLP32_SRC2 | from bit 5 (*) |  |
| SFTLP32_DST | from bit 0 (*) |  |

### SO

| Field | Bits | Values |
|-------|------|--------|
| SO | value bits 1:0 |  |

### STM

| Field | Bits | Values |
|-------|------|--------|
| STM_OPCODE | from bit 29 (*) |  |
| STM_CCS_CCS_GLOBAL | from bit 28 (*) |  |
| STM_CCS_CCS_SO | from bit 27 (*) |  |
| STM_CCS_CCS_CC | from bit 26 (*) |  |
| STM_SO_TST | from bit 25 (*) |  |
| STM_SO | from bit 23 (*) |  |
| STM_SO_SRC0 | from bit 18 (*) |  |
| STM_SO_SRC1 | from bit 13 (*) |  |
| STM_SO_SRC2 | from bit 5 (*) |  |
| STM_SO_SRC3 | from bit 0 (*) |  |

### REGS64

| Field | Bits | Values |
|-------|------|--------|
| REGS64 | value bits 6:0 | CONST64=0x0, CONST64_LOWER=0x0, CONST64_UPPER=0x3F, TEMP64=0x1, TEMP64_LOWER=0x40, TEMP64_UPPER=0x4F, PTEMP64=0x2, PTEMP64_LOWER=0x60, PTEMP64_UPPER=0x6F |

### REGS64T

| Field | Bits | Values |
|-------|------|--------|
| REGS64T | value bits 3:0 | TEMP64=0x0, TEMP64_LOWER=0x0, TEMP64_UPPER=0xF |

### MAD

| Field | Bits | Values |
|-------|------|--------|
| MAD_OPCODE | from bit 30 (*) |  |
| MAD_SNA | from bit 29 (*) | ADD=0x0, SUB=0x1 |
| MAD_ALUM | from bit 28 (*) | SIGNED=0x1 |
| MAD_CC | from bit 27 (*) | ENABLE=0x1 |
| MAD_SRC0 | from bit 19 (*) |  |
| MAD_SRC1 | from bit 11 (*) |  |
| MAD_SRC2 | from bit 4 (*) |  |
| MAD_DST | from bit 0 (*) |  |

### ADD64

| Field | Bits | Values |
|-------|------|--------|
| ADD64_OPCODE | from bit 28 (*) |  |
| ADD64_CC | from bit 27 (*) | ENABLE=0x1 |
| ADD64_ALUM | from bit 26 (*) | SIGNED=0x1 |
| ADD64_SNA | from bit 24 (*) | SUB=0x1 |
| ADD64_SRC0 | from bit 12 (*) |  |
| ADD64_SRC1 | from bit 5 (*) |  |
| ADD64_DST | from bit 0 (*) |  |

### ADD32

| Field | Bits | Values |
|-------|------|--------|
| ADD32_OPCODE | from bit 28 (*) |  |
| ADD32_CC | from bit 27 (*) | ENABLE=0x1 |
| ADD32_ALUM | from bit 26 (*) | SIGNED=0x1 |
| ADD32_SNA | from bit 24 (*) | SUB=0x1 |
| ADD32_SRC0 | 21:14 |  |
| ADD32_SRC1 | 13:6 |  |
| ADD32_DST | 5:0 |  |

### COP

| Field | Bits | Values |
|-------|------|--------|
| COP | value bits 1:0 | EQ=0x0, GT=0x1, LT=0x2, NE=0x3 |

### CMP

| Field | Bits | Values |
|-------|------|--------|
| CMP_OPCODE | 31:28 | DEFAULT=0xB |
| CMP_CC | 27 | DISABLE=0x0, ENABLE=0x1 |
| CMP_COP | 26:25 | EQ=0x0, GT=0x1, LT=0x2, NE=0x3 |
| CMP_SETCP | 24 | EN=0x1 |
| CMP_IM | 23 | DISABLE=0x0, ENABLE=0x1 |
| CMP_SRC0 | 22:18 |  |
| CMP_SRC1 | 8:2 |  |

### IMM16

| Field | Bits | Values |
|-------|------|--------|
| IMM16 | value bits 15:0 |  |

### CMPI

| Field | Bits | Values |
|-------|------|--------|
| CMPI_OPCODE | 31:28 | DEFAULT=0xB |
| CMPI_CC | 27 | DISABLE=0x0, ENABLE=0x1 |
| CMPI_COP | 26:25 | EQ=0x0, GT=0x1, LT=0x2, NE=0x3 |
| CMPI_SETCP | 24 | EN=0x1 |
| CMPI_IM | 23 | DISABLE=0x0, ENABLE=0x1 |
| CMPI_SRC0 | 22:18 |  |
| CMPI_IM16 | 17:2 |  |

### PREDICATE

| Field | Bits | Values |
|-------|------|--------|
| PREDICATE | value bits 3:0 | P0=0x0, IF0=0x1, IF1=0x2, SO_OVERFLOW_PREDICATE_0=0x3, SO_OVERFLOW_PREDICATE_1=0x4, SO_OVERFLOW_PREDICATE_2=0x5, SO_OVERFLOW_PREDICATE_3=0x6, SO_OVERFLOW_PREDICATE_GLOBAL=0x7, KEEP=0x8, OOB=0x9 |

### BRAADDR

| Field | Bits | Values |
|-------|------|--------|
| BRAADDR | value bits 18:0 |  |

### BRA

| Field | Bits | Values |
|-------|------|--------|
| BRA_OPCODE | 31:28 | DEFAULT=0xC |
| BRA_SRCC | 27:24 | P0=0x0, IF0=0x1, IF1=0x2, SO_OVERFLOW_PREDICATE_0=0x3, SO_OVERFLOW_PREDICATE_1=0x4, SO_OVERFLOW_PREDICATE_2=0x5, SO_OVERFLOW_PREDICATE_3=0x6, SO_OVERFLOW_PREDICATE_GLOBAL=0x7, KEEP=0x8, OOB=0x9 |
| BRA_NEG | 23 | DISABLE=0x0, ENABLE=0x1 |
| BRA_SETC | 22:19 | P0=0x0, IF0=0x1, IF1=0x2, SO_OVERFLOW_PREDICATE_0=0x3, SO_OVERFLOW_PREDICATE_1=0x4, SO_OVERFLOW_PREDICATE_2=0x5, SO_OVERFLOW_PREDICATE_3=0x6, SO_OVERFLOW_PREDICATE_GLOBAL=0x7, KEEP=0x8, OOB=0x9 |
| BRA_ADDR | 18:0 |  |

### SLC

| Field | Bits | Values |
|-------|------|--------|
| SLC_MODE_LD | value bits 1:0 | BYPASS=0x0, CACHED=0x1, CACHED_RD_NA=0x3 |

### CMODE

| Field | Bits | Values |
|-------|------|--------|
| CMODE_LD | value bits 1:0 | CACHED=0x0, BYPASS=0x1, FORCE_LINE_FILL=0x2 |
| CMODE_ST | value bits 1:0 | WRITE_THROUGH=0x0, WRITE_BACK=0x1, LAZY_WRITE_BACK=0x2 |

### LD

| Field | Bits | Values |
|-------|------|--------|
| LD_COUNT8 | value bits 2:0 |  |
| LD_SRCADD | value bits 37:0 |  |
| LD_LD_SRC0_SLCMODE | 63:62 | BYPASS=0x0, CACHED=0x1, CACHED_RD_NA=0x3 |
| LD_LD_SRC0_DEST | 51:47 |  |
| LD_LD_SRC0_CMODE | 45:44 | CACHED=0x0, BYPASS=0x1, FORCE_LINE_FILL=0x2 |
| LD_LD_SRC0_COUNT8 | 43:41 |  |
| LD_LD_SRC0_SRCADD | 39:2 |  |
| LD_OPCODE | 31:28 | DEFAULT=0xD |
| LD_CC | 27 | DISABLE=0x0, ENABLE=0x1 |
| LD_OP | 26:23 | DEFAULT=0x0 |
| LD_SRC0 | 6:0 |  |

### OPCODESP

| Field | Bits | Values |
|-------|------|--------|
| OPCODESP | value bits 3:0 | LD=0x0, ST=0x1, WDF=0x2, LIMM=0x3, LOCK=0x4, RELEASE=0x5, HALT=0x6, STMC=0x7, STMP=0x8, IDIV=0x9, AA=0xA, IDF=0xB, POL=0xC, NOP=0xF |

### ST

| Field | Bits | Values |
|-------|------|--------|
| ST_COUNT4 | value bits 3:0 |  |
| ST_SRCADD | value bits 37:0 |  |
| ST_ST_SRC0_SLCMODE | 63:62 | WRITE_THROUGH=0x0, WRITE_BACK=0x1 |
| ST_ST_SRC0_SRC | 51:46 |  |
| ST_ST_SRC0_CMODE | 45:44 | WRITE_THROUGH=0x0, WRITE_BACK=0x1, LAZY_WRITE_BACK=0x2 |
| ST_ST_SRC0_COUNT4 | 43:40 |  |
| ST_ST_SRC0_DSTADD | 39:2 |  |
| ST_OPCODE | 31:28 | DEFAULT=0xD |
| ST_CC | 27 | DISABLE=0x0, ENABLE=0x1 |
| ST_OP | 26:23 | DEFAULT=0x1 |
| ST_SRC0 | 6:0 |  |

### WDF

| Field | Bits | Values |
|-------|------|--------|
| WDF_OPCODE | 31:28 | DEFAULT=0xD |
| WDF_CC | 27 | DISABLE=0x0, ENABLE=0x1 |
| WDF_OP | 26:23 | DEFAULT=0x2 |

### LIMM

| Field | Bits | Values |
|-------|------|--------|
| LIMM_OPCODE | 31:28 | DEFAULT=0xD |
| LIMM_CC | 27 | DISABLE=0x0, ENABLE=0x1 |
| LIMM_OP | 26:23 | DEFAULT=0x3 |
| LIMM_SRC1 | 22:18 |  |
| LIMM_SRC0 | 17:2 |  |
| LIMM_GR | 1 | DISABLE=0x0, ENABLE=0x1 |

### LOCK

| Field | Bits | Values |
|-------|------|--------|
| LOCK_OPCODE | 31:28 | DEFAULT=0xD |
| LOCK_CC | 27 | DISABLE=0x0, ENABLE=0x1 |
| LOCK_OP | 26:23 | DEFAULT=0x4 |

### RELEASE

| Field | Bits | Values |
|-------|------|--------|
| RELEASE_OPCODE | 31:28 | DEFAULT=0xD |
| RELEASE_CC | 27 | DISABLE=0x0, ENABLE=0x1 |
| RELEASE_OP | 26:23 | DEFAULT=0x5 |

### HALT

| Field | Bits | Values |
|-------|------|--------|
| HALT_OPCODE | 31:28 | DEFAULT=0xD |
| HALT_CC | 27 | DISABLE=0x0, ENABLE=0x1 |
| HALT_OP | 26:23 | DEFAULT=0x6 |

### NOP

| Field | Bits | Values |
|-------|------|--------|
| NOP_OPCODE | 31:28 | DEFAULT=0xD |
| NOP_CC | 27 | DISABLE=0x0, ENABLE=0x1 |
| NOP_OP | 26:23 | DEFAULT=0xF |

### SOMASK

| Field | Bits | Values |
|-------|------|--------|
| SOMASK | value bits 4:0 |  |

### STMC

| Field | Bits | Values |
|-------|------|--------|
| STMC_OPCODE | 31:28 | DEFAULT=0xD |
| STMC_CC | 27 | DISABLE=0x0, ENABLE=0x1 |
| STMC_OP | 26:23 | DEFAULT=0x7 |
| STMC_SOMASK | 4:0 |  |

### DDMAD

| Field | Bits | Values |
|-------|------|--------|
| DDMAD_FIELDS_ADDRESS | value bits 39:0 |  |
| DDMAD_FIELDS_SRCADD_SLCMODE | 63:62 | BYPASS=0x0, CACHED=0x1, CACHED_RD_NA=0x3 |
| DDMAD_FIELDS_SRCADD_ADDRESS | 39:0 |  |
| DDMAD_FIELDS_MSIZE | value bits 30:0 |  |
| DDMAD_FIELDS_WORDSIZE | value bits 1:0 | ONE=0x0, TWO=0x1, THREE=0x2, FOUR=0x3 |
| DDMAD_FIELDS_AO | value bits 12:0 |  |
| DDMAD_FIELDS_BSIZE | value bits 11:0 | RANGE=0x0, LOWER=0x0, UPPER=0xFF |
| DDMAD_FIELDS_SRC3_MSIZE | 63:33 |  |
| DDMAD_FIELDS_SRC3_TEST | 32 | EN=0x1 |
| DDMAD_FIELDS_SRC3_LAST | 31 | EN=0x1 |
| DDMAD_FIELDS_SRC3_WORDSIZE | 30:29 | ONE=0x0, TWO=0x1, THREE=0x2, FOUR=0x3 |
| DDMAD_FIELDS_SRC3_DEST | 28 | UNIFIED_STORE=0x0, COMMON_STORE=0x1 |
| DDMAD_FIELDS_SRC3_CMODE | 27:26 | CACHED=0x0, BYPASS=0x1, FORCE_LINE_FILL=0x2 |
| DDMAD_FIELDS_SRC3_AO | 25:13 |  |
| DDMAD_FIELDS_SRC3_REPEAT | 12 | NOREPEAT=0x0, REPEAT=0x1 |
| DDMAD_FIELDS_SRC3_BSIZE | 11:0 |  |
| DDMAD_OPCODE | 31:28 | DEFAULT=0xE |
| DDMAD_CC | 27 | DISABLE=0x0, ENABLE=0x1 |
| DDMAD_END | 26 | DISABLE=0x0, ENABLE=0x1 |
| DDMAD_SRC0 | 25:18 |  |
| DDMAD_SRC1 | 17:13 |  |
| DDMAD_SRC2 | 12:6 |  |
| DDMAD_SRC3 | 5:0 |  |

### REGS64C

| Field | Bits | Values |
|-------|------|--------|
| REGS64C | value bits 5:0 | CONST64=0x0, CONST64_LOWER=0x0, CONST64_UPPER=0x3F |

### DOUT

| Field | Bits | Values |
|-------|------|--------|
| DOUT_FIELDS_DOUTU_TEMPS | value bits 5:0 | ALIGNSHIFT=0x2, ALIGNSIZE=0x4 |
| DOUT_FIELDS_DOUTU_SAMPLE_RATE | value bits 1:0 | INSTANCE=0x0, SELECTIVE=0x1, FULL=0x2 |
| DOUT_FIELDS_DOUTU_EXE_OFF | value bits 29:0 | ALIGNSHIFT=0x2, ALIGNSIZE=0x4 |
| DOUT_FIELDS_DOUTU_SRC0_DUAL_PHASE | 41 | EN=0x1 |
| DOUT_FIELDS_DOUTU_SRC0_TEMPS | 40:35 | ALIGNSHIFT=0x2, ALIGNSIZE=0x4 |
| DOUT_FIELDS_DOUTU_SRC0_SAMPLE_RATE | 34:33 | INSTANCE=0x0, SELECTIVE=0x1, FULL=0x2 |
| DOUT_FIELDS_DOUTU_SRC0_EXE_OFF | 31:2 | ALIGNSHIFT=0x2, ALIGNSIZE=0x4 |
| DOUT_FIELDS_DOUTD_DOFFSET | value bits 12:0 |  |
| DOUT_FIELDS_DOUTD_SBASE | value bits 39:0 |  |
| DOUT_FIELDS_DOUTD_SRC0_SLCMODE | 63:62 | BYPASS=0x0, CACHED=0x1, CACHED_RD_NA=0x3 |
| DOUT_FIELDS_DOUTD_SRC0_DOFFSET | 52:40 |  |
| DOUT_FIELDS_DOUTD_SRC0_SBASE | 39:0 |  |
| DOUT_FIELDS_DOUTD_WORDSIZE | value bits 1:0 | ONE=0x0, TWO=0x1, THREE=0x2, FOUR=0x3 |
| DOUT_FIELDS_DOUTD_AO | value bits 12:0 |  |
| DOUT_FIELDS_DOUTD_BSIZE | value bits 11:0 |  |
| DOUT_FIELDS_DOUTD_SRC1_LAST | 31 | EN=0x1 |
| DOUT_FIELDS_DOUTD_SRC1_WORDSIZE | 30:29 | ONE=0x0, TWO=0x1, THREE=0x2, FOUR=0x3 |
| DOUT_FIELDS_DOUTD_SRC1_DEST | 28 | UNIFIED_STORE=0x0, COMMON_STORE=0x1 |
| DOUT_FIELDS_DOUTD_SRC1_CMODE | 27:26 | CACHED=0x0, BYPASS=0x1, FORCE_LINE_FILL=0x2 |
| DOUT_FIELDS_DOUTD_SRC1_AO | 25:13 |  |
| DOUT_FIELDS_DOUTD_SRC1_REPEAT | 12 | NOREPEAT=0x0, REPEAT=0x1 |
| DOUT_FIELDS_DOUTD_SRC1_BSIZE | 11:0 |  |
| DOUT_FIELDS_DOUTW_SBASE0 | value bits 63:0 |  |
| DOUT_FIELDS_DOUTW_SRC0_DATA | 31:0 |  |
| DOUT_FIELDS_DOUTW_AO | value bits 12:0 |  |
| DOUT_FIELDS_DOUTW_SRC1_LAST | 31 | EN=0x1 |
| DOUT_FIELDS_DOUTW_SRC1_DEST | 28 | UNIFIED_STORE=0x0, COMMON_STORE=0x1 |
| DOUT_FIELDS_DOUTW_SRC1_CMODE | 27:26 | CACHED=0x0, BYPASS=0x1, FORCE_LINE_FILL=0x2 |
| DOUT_FIELDS_DOUTW_SRC1_AO | 25:13 |  |
| DOUT_FIELDS_DOUTW_SRC1_BSIZE | 1:0 | LOWER=0x0, UPPER=0x1, ALL64=0x2, NONE=0x3 |
| DOUT_FIELDS_DOUTV_SBASE | value bits 31:0 |  |
| DOUT_FIELDS_DOUTV_SRC1_SBASE | 31:0 |  |
| DOUT_FIELDS_DOUTI_SHADEMODEL | value bits 1:0 | FLAT_VERTEX0=0x0, FLAT_VERTEX1=0x1, FLAT_VERTEX2=0x2, GOURAUD=0x3 |
| DOUT_FIELDS_DOUTI_SIZE | value bits 1:0 | 1D=0x0, 2D=0x1, 3D=0x2, 4D=0x3 |
| DOUT_FIELDS_DOUTI_F32_OFFSET | value bits 7:0 |  |
| DOUT_FIELDS_DOUTI_F16_OFFSET | value bits 7:0 |  |
| DOUT_FIELDS_DOUTI_SRC | value bits 28:0 |  |
| DOUT_FIELDS_DOUTI_SRC_DEPTHBIAS | 27 | EN=0x1 |
| DOUT_FIELDS_DOUTI_SRC_PRIMITIVEID | 26 | EN=0x1 |
| DOUT_FIELDS_DOUTI_SRC_SHADEMODEL | 25:24 | FLAT_VERTEX0=0x0, FLAT_VERTEX1=0x1, FLAT_VERTEX2=0x2, GOURAUD=0x3 |
| DOUT_FIELDS_DOUTI_SRC_POINTSPRITE | 23 | EN=0x1 |
| DOUT_FIELDS_DOUTI_SRC_WRAPS | 22 | EN=0x1 |
| DOUT_FIELDS_DOUTI_SRC_WRAPV | 21 | EN=0x1 |
| DOUT_FIELDS_DOUTI_SRC_WRAPU | 20 | EN=0x1 |
| DOUT_FIELDS_DOUTI_SRC_SIZE | 19:18 | 1D=0x0, 2D=0x1, 3D=0x2, 4D=0x3 |
| DOUT_FIELDS_DOUTI_SRC_F16 | 17 | EN=0x1 |
| DOUT_FIELDS_DOUTI_SRC_PERSPECTIVE | 16 | DISABLE=0x0, ENABLE=0x1 |
| DOUT_FIELDS_DOUTI_SRC_F32_OFFSET | 15:8 |  |
| DOUT_FIELDS_DOUTI_SRC_F16_OFFSET | 7:0 |  |
| DOUT_FIELDS_DOUTI_DEST | value bits 7:0 |  |
| DOUT_FIELDS_DOUTI_SRC0_ISSUE | 63 | EN=0x1 |
| DOUT_FIELDS_DOUTI_SRC0_DEST | 61:54 |  |
| DOUT_FIELDS_DOUTI_SRC0_ISSUE0 | 28:0 |  |
| DOUT_FIELDS_DOUTI_SRC0_ISSUE0_DEPTHBIAS | 27 |  |
| DOUT_FIELDS_DOUTI_SRC0_ISSUE0_PRIMITIVEID | 26 |  |
| DOUT_FIELDS_DOUTI_SRC0_ISSUE0_SHADEMODEL | 25:24 |  |
| DOUT_FIELDS_DOUTI_SRC0_ISSUE0_POINTSPRITE | 23 |  |
| DOUT_FIELDS_DOUTI_SRC0_ISSUE0_WRAPS | 22 |  |
| DOUT_FIELDS_DOUTI_SRC0_ISSUE0_WRAPV | 21 |  |
| DOUT_FIELDS_DOUTI_SRC0_ISSUE0_WRAPU | 20 |  |
| DOUT_FIELDS_DOUTI_SRC0_ISSUE0_SIZE | 19:18 |  |
| DOUT_FIELDS_DOUTI_SRC0_ISSUE0_F16 | 17 |  |
| DOUT_FIELDS_DOUTI_SRC0_ISSUE0_PERSPECTIVE | 16 |  |
| DOUT_FIELDS_DOUTI_SRC0_ISSUE0_F32_OFFSET | 15:8 |  |
| DOUT_FIELDS_DOUTI_SRC0_ISSUE0_F16_OFFSET | 7:0 |  |
| DOUT_OPCODE | 31:28 | DEFAULT=0xF |
| DOUT_CC | 27 | DISABLE=0x0, ENABLE=0x1 |
| DOUT_END | 26 | DISABLE=0x0, ENABLE=0x1 |
| DOUT_SRC1 | 23:16 |  |
| DOUT_SRC0 | 14:8 |  |
| DOUT_DST | 2:0 | DOUTD=0x0, DOUTW=0x1, DOUTU=0x2, DOUTV=0x3, DOUTI=0x4 |

### DSTDOUT

| Field | Bits | Values |
|-------|------|--------|
| DSTDOUT | value bits 2:0 | DOUTD=0x0, DOUTW=0x1, DOUTU=0x2, DOUTV=0x3, DOUTI=0x4, DOUTC=0x5 |

## Enumerations used by the PDS compiler (`pdsc_isa.h`)

| Enum | Values |
|------|--------|
| pdsc_slc_mode_ld | PDSC_SLC_MODE_LD_BYPASS=0x0, PDSC_SLC_MODE_LD_CACHED=0x1, PDSC_SLC_MODE_LD_CACHED_RD_NA=0x3 |
| pdsc_slc_mode_st | PDSC_SLC_MODE_ST_WRITE_THROUGH=0x0, PDSC_SLC_MODE_ST_WRITE_BACK=0x1 |
| pdsc_ccslc_ld | PDSC_CCSLC_LD_NORMAL=0x0, PDSC_CCSLC_LD_FORCE_LINE_FILL=0x1 |
| pdsc_ccslc_st | PDSC_CCSLC_ST_LAZY_WRITE_BACK=0x0, PDSC_CCSLC_ST_WRITE_THROUGH=0x1 |
| pdsc_ccslc_idf | PDSC_CCSLC_IDF_FENCE_IN_SLC=0x0, PDSC_CCSLC_IDF_FENCE_TO_MEM=0x1 |
| pdsc_ccmcu_ld | PDSC_CCMCU_LD_NORMAL=0x0, PDSC_CCMCU_LD_FORCE_LINE_FILL=0x1 |
| pdsc_ccmcu_st | PDSC_CCMCU_ST_LAZY_WRITE_BACK=0x0, PDSC_CCMCU_ST_WRITE_THROUGH=0x1 |
| pdsc_ccmcu_idf | PDSC_CCMCU_IDF_FENCE_IN_MCU=0x0, PDSC_CCMCU_IDF_FENCE_TO_SLC=0x1 |
| pdsc_cmode_ld | PDSC_CMODE_LD_CACHED=0x0, PDSC_CMODE_LD_BYPASS=0x1, PDSC_CMODE_LD_FORCE_LINE_FILL=0x2 |
| pdsc_cmode_st | PDSC_CMODE_ST_WRITE_THROUGH=0x0, PDSC_CMODE_ST_WRITE_BACK=0x1, PDSC_CMODE_ST_LAZY_WRITE_BACK=0x2 |
| pdsc_primtype | PDSC_PRIMTYPE_POINT=0x1, PDSC_PRIMTYPE_LINE=0x2, PDSC_PRIMTYPE_TRIANGLE=0x3 |
| pdsc_aop | PDSC_AOP_ADD=0x0, PDSC_AOP_SUB=0x1, PDSC_AOP_XCHG=0x2, PDSC_AOP_UMIN=0x4, PDSC_AOP_IMIN=0x5, PDSC_AOP_UMAX=0x6, PDSC_AOP_IMAX=0x7, PDSC_AOP_AND=0x8, PDSC_AOP_OR=0x9, PDSC_AOP_XOR=0xa |
| pdsc_store_dest | PDSC_STORE_DEST_UNIFIED=0x0, PDSC_STORE_DEST_COMMON=0x1 |
| pdsc_doutw_bsize | PDSC_DOUTW_BSIZE_LOWER=0x0, PDSC_DOUTW_BSIZE_UPPER=0x1, PDSC_DOUTW_BSIZE_ALL64=0x2, PDSC_DOUTW_BSIZE_NONE=0x3, PDSC_DOUTW_BSIZE_ALL128=0x7 |
| pdsc_doutu_sample_rate | PDSC_DOUTU_SAMPLE_RATE_INSTANCE=0x0, PDSC_DOUTU_SAMPLE_RATE_SELECTIVE=0x1, PDSC_DOUTU_SAMPLE_RATE_FULL=0x2 |
| pdsc_douti_shademodel | PDSC_DOUTI_SHADEMODEL_FLAT_VERTEX0=0x0, PDSC_DOUTI_SHADEMODEL_FLAT_VERTEX1=0x1, PDSC_DOUTI_SHADEMODEL_FLAT_VERTEX2=0x2, PDSC_DOUTI_SHADEMODEL_GOURAUD=0x3 |
| pdsc_douti_size | PDSC_DOUTI_SIZE_1D=0x0, PDSC_DOUTI_SIZE_2D=0x1, PDSC_DOUTI_SIZE_3D=0x2, PDSC_DOUTI_SIZE_4D=0x3 |
| pdsc_opcodea | PDSC_OPCODEA_MAD=0x0 |
| pdsc_opcodeb | PDSC_OPCODEB_SFTLP32=0x2, PDSC_OPCODEB_STM=0x3 |
| pdsc_opcodec | PDSC_OPCODEC_ADD64=0x8, PDSC_OPCODEC_ADD32=0x9, PDSC_OPCODEC_SFTLP64=0xa, PDSC_OPCODEC_CMP=0xb, PDSC_OPCODEC_BRA=0xc, PDSC_OPCODEC_SP=0xd, PDSC_OPCODEC_DDMAD=0xe, PDSC_OPCODEC_DOUT=0xf |
| pdsc_opcodesp | PDSC_OPCODESP_LD=0x0, PDSC_OPCODESP_ST=0x1, PDSC_OPCODESP_WDF=0x2, PDSC_OPCODESP_LIMM=0x3, PDSC_OPCODESP_LOCK=0x4, PDSC_OPCODESP_RELEASE=0x5, PDSC_OPCODESP_HALT=0x6, PDSC_OPCODESP_STMC=0x7, PDSC_OPCODESP_STMP=0x8, PDSC_OPCODESP_IDIV=0x9, PDSC_OPCODESP_AA=0xa, PDSC_OPCODESP_IDF=0xb, PDSC_OPCODESP_POL=0xc, PDSC_OPCODESP_NOP=0xf |
| pdsc_lop | PDSC_LOP_NONE=0x0, PDSC_LOP_NOT=0x1, PDSC_LOP_AND=0x2, PDSC_LOP_OR=0x3, PDSC_LOP_XOR=0x4, PDSC_LOP_XNOR=0x5, PDSC_LOP_NAND=0x6, PDSC_LOP_NOR=0x7 |
| pdsc_cop | PDSC_COP_EQ=0x0, PDSC_COP_GT=0x1, PDSC_COP_LT=0x2, PDSC_COP_NE=0x3 |
| pdsc_pred | PDSC_PRED_P0=0x0, PDSC_PRED_IF0=0x1, PDSC_PRED_IF1=0x2, PDSC_PRED_SO_OVF_P0=0x3, PDSC_PRED_SO_OVF_P1=0x4, PDSC_PRED_SO_OVF_P2=0x5, PDSC_PRED_SO_OVF_P3=0x6, PDSC_PRED_SO_OVF_GLOBAL=0x7, PDSC_PRED_KEEP=0x8, PDSC_PRED_OOB=0x9 |
| pdsc_somask | PDSC_SOMASK_0=(1 << 0), PDSC_SOMASK_1=(1 << 1), PDSC_SOMASK_2=(1 << 2), PDSC_SOMASK_3=(1 << 3), PDSC_SOMASK_GLOBAL=(1 << 4) |
| pdsc_dstdout | PDSC_DSTDOUT_D=0x0, PDSC_DSTDOUT_W=0x1, PDSC_DSTDOUT_U=0x2, PDSC_DSTDOUT_V=0x3, PDSC_DSTDOUT_I=0x4, PDSC_DSTDOUT_C=0x5 |
| pdsc_pre_temp_vs | PDSC_PRE_TEMP_VS_VERTEX_ID=0, PDSC_PRE_TEMP_VS_INSTANCE_ID=1 |
| pdsc_pre_temp_pe | PDSC_PRE_TEMP_PE_TASK_TYPE=1 |
| pdsc_pre_temp_so | PDSC_PRE_TEMP_SO_STREAM_PRESENT=0, PDSC_PRE_TEMP_SO_PRIM_ID=1 |
| pdsc_pre_temp_ccs | PDSC_PRE_TEMP_CCS_WGID_X=0, PDSC_PRE_TEMP_CCS_WGID_Y=1, PDSC_PRE_TEMP_CCS_LID_XYZ=2, PDSC_PRE_TEMP_CCS_WGID_Z=3 |
| pdsc_pre_temp_cs | PDSC_PRE_TEMP_CS_LID_X=0, PDSC_PRE_TEMP_CS_LID_YZ=1 |

## Instruction packing (`pdsc_isa_pack.h`)

Exact bit ranges each instruction is packed with (low bit, high bit inclusive). Register operands are
encoded with the operand classes above: `regs32` = CONST32 0..127, TEMP32 128..159, PTEMP32 192..223
(see the REGS32 constants); `regs64`, `regs32tp`, `regs64tp`, `regs32t`, `regs64t`, `regs64c` analogously
(64-bit operands name an even register pair, the index is halved). Fixed opcode values are shown as
`OPCODE...=value`.

| Instruction | Fields (hi:lo name) |
|-------------|---------------------|
| stm_src2 | 30:24 src2->vioff; 16:9 src2->dmasize; 8:0 src2->vooff |
| doutd_src1 | 31 src1->last_issue; 28 src1->store_dest; 27:26 src1->cmode; 25:13 src1->ao; 11:0 src1->bsize |
| doutw_src1 | 31 src1->last_issue; 28 src1->store_dest; 27:26 src1->cmode; 25:13 src1->ao; 2:0 src1->bsize |
| sftlp64 | 31:28 PDSC_OPCODEC_SFTLP64; 27 cc; 26:24 lop; 23 im; 22:18 src[0] as regs64tp; 17:13 src[1] as regs64tp; 12:5 src2; 4:0 dst as regs64tp |
| sftlp32 | 31:29 PDSC_OPCODEB_SFTLP32; 28 im; 27 cc; 26:24 lop; 23:19 src[0] as regs32t; 18:11 src[1] as regs32; 10:5 src2; 4:0 dst as regs32t |
| stm | 31:29 PDSC_OPCODEB_STM; 28 cc_global_ovf; 27 cc_so_ovf; 26 cc; 25 tst; 24:23 so; 22:18 src[0] as regs64tp; 17:13 src[1] as regs64tp; 12:5 src[2] as regs32; 4:0 src[3] as regs64tp |
| mad | 31:30 PDSC_OPCODEA_MAD; 29 sna; 28 alum; 27 cc; 26:19 src[0] as regs32; 18:11 src[1] as regs32; 10:4 src[2] as regs64; 3:0 dst as regs64t |
| add64 | 31:28 PDSC_OPCODEC_ADD64; 27 cc; 26 alum; 24 sna; 18:12 src[0] as regs64; 11:5 src[1] as regs64; 4:0 dst as regs64tp |
| add32 | 31:28 PDSC_OPCODEC_ADD32; 27 cc; 26 alum; 24 sna; 21:14 src[0] as regs32; 13:6 src[1] as regs32; 5:0 dst as regs32tp |
| cmp | 31:28 PDSC_OPCODEC_CMP; 27 cc; 26:25 cop; 24 setcp; 23 im; 22:18 src[0] as regs64tp; 17:2 src[1].val; 8:2 src[1] as regs64 |
| bra | 31:28 PDSC_OPCODEC_BRA; 27:24 srcc; 23 neg; 22:19 setc; 18:0 addr |
| ld64 | 31:28 PDSC_OPCODEC_SP; 27 cc; 26:23 PDSC_OPCODESP_LD; 6:0 src[0] as regs64 |
| st32 | 31:28 PDSC_OPCODEC_SP; 27 cc; 26:23 PDSC_OPCODESP_ST; 6:0 src[0] as regs64 |
| idiv | 31:28 PDSC_OPCODEC_SP; 27 cc; 26:23 PDSC_OPCODESP_IDIV; 21:14 src[0] as regs32; 13:6 src[1] as regs32; 5:0 dst as regs32tp |
| stmp | 31:28 PDSC_OPCODEC_SP; 27 tst; 26:23 PDSC_OPCODESP_STMP; 22 cc_global_ovf; 21 cc_so_ovf; 20 cc; 19:18 so; 17:11 src[0] as regs64; 10:7 src[1] as regs64t; 6:0 src[2] as regs64 |
| aa | 31:28 PDSC_OPCODEC_SP; 27 cc; 26:23 PDSC_OPCODESP_AA; 14:7 src[1] as regs32; 6:0 src[0] as regs64 |
| wdf | 31:28 PDSC_OPCODEC_SP; 27 cc; 26:23 PDSC_OPCODESP_WDF |
| idf | 31:28 PDSC_OPCODEC_SP; 27 cc; 26:23 PDSC_OPCODESP_IDF; 6:0 src[0] as regs64 |
| pol | 31:28 PDSC_OPCODEC_SP; 27 cc; 26:23 PDSC_OPCODESP_POL; 14:7 src[1] as regs32; 6:0 src[0] as regs64 |
| limm | 31:28 PDSC_OPCODEC_SP; 27 cc; 26:23 PDSC_OPCODESP_LIMM; 22:18 dst as regs32t; 17:2 src[0].val; 1 gr |
| lock | 31:28 PDSC_OPCODEC_SP; 27 cc; 26:23 PDSC_OPCODESP_LOCK |
| release | 31:28 PDSC_OPCODEC_SP; 27 cc; 26:23 PDSC_OPCODESP_RELEASE |
| halt | 31:28 PDSC_OPCODEC_SP; 27 cc; 26:23 PDSC_OPCODESP_HALT |
| nop | 31:28 PDSC_OPCODEC_SP; 27 cc; 26:23 PDSC_OPCODESP_NOP |
| stmc | 31:28 PDSC_OPCODEC_SP; 27 cc; 26:23 PDSC_OPCODESP_STMC; 4:0 somask |
| ddmad | 31:28 PDSC_OPCODEC_DDMAD; 27 cc; 26 end; 25:18 src[0] as regs32; 17:13 src[1] as regs32t; 12:6 src[2] as regs64; 5:0 src[3] as regs64c |
| dout | 31:28 PDSC_OPCODEC_DOUT; 27 cc; 26 end; 24:18 src[2] as regs64; 17:10 src[1] as regs32; 9:3 src[0] as regs64; 23:16 src[1] as regs32; 14:8 src[0] as regs64; 2:0 dstdout |

