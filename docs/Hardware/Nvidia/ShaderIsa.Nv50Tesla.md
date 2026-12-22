# NVIDIA shader ISA: NV50 (Tesla, G80 to GT21x) instruction encodings

This file lists every instruction form that Mesa's nv50 code generator writes for G80, G84 to G98 and GT21x (and MCP7x).
NAK does not support Tesla. Instruction framing, operand files and the flow-control stack are described in
[ShaderIsa.md](ShaderIsa.md#61-nv50-tesla-encoding).

Codegen emitters change a few bits after writing them (for example the source-1 negate flip of a subtraction); those
adjustments are listed in [ShaderIsa.md](ShaderIsa.md#67-codegen-adjustments-applied-after-a-field-is-encoded) section 6.7
and apply on top of the codegen rows below.
Encodings that codegen does not emit are in [ShaderIsa.Nv50Envydis.md](ShaderIsa.Nv50Envydis.md).

Notation of the codegen tables. These come from the older Gallium compiler (nv50_ir). Each table is one
instruction or one shared field helper. "word 0"/"word 1" are the low and high 32-bit halves of a 64-bit instruction
(word 2 and 3 for 128-bit Volta instructions); a bit number counts from bit 0 of word 0. Where a row says
`emitNEG(pos, src)`, `emitABS(pos, src)`, `emitSAT(pos)`, `emitCC(pos)`, `emitFMZ(pos, v)`, `emitRND(pos)`, `emitGPR(pos, x)`,
`emitCBUF(...)` or `emitIMMD(pos, len, src)`, it means "the named modifier or operand field of the given source at bit pos"
(the shared helper tables at the start define each one). `src0`, `src1`, `src2` are the instruction's sources in order; a
"long immediate" is a 32-bit immediate that does not fit the 19/20-bit short form. Opcode values are written as the full
upper word (for example 0x5c580000 means bits 63:48 = 0x5c58). Where the NAK and codegen tables disagree, the codegen form is
older and may use a different but valid variant of the instruction.

## Codegen encodings

### srcAddr16 (shared field helper)

A 16-bit memory offset (shared memory, attribute or constant address) placed at bit `pos` (pos % 32 at most 16).

| Condition | Bits | Value |
|---|---|---|
| adj (offset in elements) | pos+15:pos | byte offset / element size (1, 2 or 4 bytes) |
| not adj | pos+15:pos | byte offset |
| offset negative | pos+15:pos | the offset truncated to 16 bits; when adj, to `16 - size/2` bits (15 bits for 2-byte, 14 for 4-byte elements) |
| always | - | offset range -0x8000 to 0x7fff before scaling |

### srcAddr8 (shared field helper)

A 7-bit word address of a 32-bit value at bit `pos` (used for short-form inputs and outputs).

| Condition | Bits | Value |
|---|---|---|
| always | pos+6:pos | byte offset / 4; the offset must be a multiple of 4 and at most 0x1fc, or exactly 0x3fc |

### roundMode_MAD (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| rnd is ROUND_M | 54 | 1 << 22 (word 1) |
| rnd is ROUND_P | 55 | 2 << 22 (word 1) |
| rnd is ROUND_Z | 55:54 | 3 << 22 (word 1) |

### MNeg12 (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| always | 58+ | src0.mod.neg() |
| always | 59+ | src1.mod.neg() |

### CondCode (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| cc is CC_LT | - | enc = 0x1 |
| cc is CC_LTU | - | enc = 0x9 |
| cc is CC_EQ | - | enc = 0x2 |
| cc is CC_EQU | - | enc = 0xa |
| cc is CC_LE | - | enc = 0x3 |
| cc is CC_LEU | - | enc = 0xb |
| cc is CC_GT | - | enc = 0x4 |
| cc is CC_GTU | - | enc = 0xc |
| cc is CC_NE | - | enc = 0x5 |
| cc is CC_NEU | - | enc = 0xd |
| cc is CC_GE | - | enc = 0x6 |
| cc is CC_GEU | - | enc = 0xe |
| cc is CC_TR | - | enc = 0xf |
| cc is CC_FL | - | enc = 0x0 |
| cc is CC_O | - | enc = 0x10 |
| cc is CC_C | - | enc = 0x11 |
| cc is CC_A | - | enc = 0x12 |
| cc is CC_S | - | enc = 0x13 |
| cc is CC_NS | - | enc = 0x1c |
| cc is CC_NA | - | enc = 0x1d |
| cc is CC_NC | - | enc = 0x1e |
| cc is CC_NO | - | enc = 0x1f |
| cc is default | - | enc = 0 |
| if ty != TYPE_NONE && !isFloatType(ty) | - | enc &= ~0x8 |

### FlagsRd (shared field helper)

Reads a condition-code register as predicate (or flags input). The source is the flags source if there is one, else the predicate
source.

| Condition | Bits | Value |
|---|---|---|
| a flags/predicate source exists | 43:39 | condition (CondCode table above, float form: unordered bit kept) |
| a flags/predicate source exists | 45:44 | condition-code register number `$c0`-`$c3` |
| no flags/predicate source | 42:39 | 0xf (condition TR, always; register `$c0`) |

### FlagsWr (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| the instruction writes a condition-code register | 38 | 1 (write flags) |
| the instruction writes a condition-code register | 37:36 | condition-code register number |

### setARegBits (shared field helper)

Selects an address register for indexed addressing; the value u is the address register number + 1 (0 = no index).

| Condition | Bits | Value |
|---|---|---|
| always | 27:26 | u & 3 |
| always | 34 | (u >> 2) & 1 |

### setAReg16 (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| source s exists and is indirectly addressed | 27:26, 34 | setARegBits(address register number + 1) |
| otherwise | - | nothing (0 = no index) |

### setImmediate (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| always | - | u = the 32-bit immediate, inverted (`~u`) if the source carries the NOT modifier |
| always | 33:32 | 3 (immediate form) |
| always | 21:16 | u bits 5:0 |
| always | 59:34 | u bits 31:6 |

### setDst (shared field helper, by value)

| Condition | Bits | Value |
|---|---|---|
| no register assigned, or the destination is a condition-code register | 8:2, 0, 35 | 127 (discard), long flag set, bit 35 set |
| destination is an output register `o[]` | 8:2 | output byte offset / 4 |
| destination is an output register `o[]` | 35 | 1 |
| destination is a GPR | 8:2 | register number |

### setDst (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| if defExists(d) | - | setDst(getDef(d)) |
| else if !d | 8:2 | set (word 0 \|= 0x000001fc) |
| else if !d | 35 | set (word 1 \|= 0x00000008) |

### setSrcFileBits (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| always | - | where mode = 0 |
| for unsigned int s = 0; s < Target::operationSrcNr[op]; ++s; src(s).getFile() is FILE_MEMORY_SHARED or FILE_SHADER_INPUT | - | mode \|= 1 << (s * 2) |
| for unsigned int s = 0; s < Target::operationSrcNr[op]; ++s; src(s).getFile() is FILE_MEMORY_CONST | - | mode \|= 2 << (s * 2) |
| for unsigned int s = 0; s < Target::operationSrcNr[op]; ++s; src(s).getFile() is FILE_IMMEDIATE | - | mode \|= 3 << (s * 2) |
| mode is 0x01; if progType == Program::TYPE_GEOMETRY && src0.isIndirect(0) | 24:23 | set (word 0 \|= 0x01800000) |
| mode is 0x01; if progType == Program::TYPE_GEOMETRY && src0.isIndirect(0); if enc == NV50_OP_ENC_LONG \|\| enc == NV50_OP_ENC_LONG_ALT | 53 | set (word 1 \|= 0x00200000) |
| mode is 0x01; otherwise; if enc == NV50_OP_ENC_SHORT | 24 | set (word 0 \|= 0x01000000) |
| mode is 0x01; otherwise; otherwise | 53 | set (word 1 \|= 0x00200000) |
| mode is 0x0d | 24 | set (word 0 \|= 0x01000000) |
| mode is 0x0d; if progType == Program::TYPE_GEOMETRY && src0.isIndirect(0) | - | where reg = src0.getIndirect(0).id |
| mode is 0x0d; if progType == Program::TYPE_GEOMETRY && src0.isIndirect(0) | 26+ | reg + 1 |
| mode is 0x08 | - | word 0 \|= (enc == NV50_OP_ENC_LONG_ALT) ? 0x01000000 : 0x00800000 |
| mode is 0x08 | 54+ | src1->reg.fileIndex |
| mode is 0x09; if progType == Program::TYPE_GEOMETRY && src0.isIndirect(0) | 24:23 | set (word 0 \|= 0x01800000) |
| mode is 0x09; otherwise | - | word 0 \|= (enc == NV50_OP_ENC_LONG_ALT) ? 0x01000000 : 0x00800000 |
| mode is 0x09; otherwise | 53 | set (word 1 \|= 0x00200000) |
| mode is 0x09 | 54+ | src1->reg.fileIndex |
| mode is 0x20 | 24 | set (word 0 \|= 0x01000000) |
| mode is 0x20 | 54+ | src2->reg.fileIndex |
| mode is 0x21 | 24 | set (word 0 \|= 0x01000000) |
| mode is 0x21 | - | word 1 \|= 0x00200000 \| (src2->reg.fileIndex << 22) |
| if (mode & 3) == 1 | - | where pos = ((mode >> 2) & 3) == 3 ? 13 : 14 |
| if (mode & 3) == 1; sType is TYPE_U16 | - | word 0 \|= 1 << pos |
| if (mode & 3) == 1; sType is TYPE_S16 | - | word 0 \|= 2 << pos |
| if (mode & 3) == 1; sType is default | - | word 0 \|= 3 << pos |

### setSrc (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| source is a GPR | slot field | register number |
| source is in another file (input, shared, constant) | slot field | byte offset / element size (offset >> (size >> 1)) |
| slot 0 | from bit 9 | as above (7 bits for a GPR, 0-126) |
| slot 1 | from bit 16 | as above |
| slot 2 | from bit 46 | as above |

### Form_MAD (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| always | 0 | set (word 0 \|= 0x00000001) |
| always | - | emitFlagsRd(i) |
| always | - | emitFlagsWr(i) |
| always | - | setDst(i, 0) |
| always | - | setSrcFileBits(i, NV50_OP_ENC_LONG) |
| always | - | setSrc(i, 0, 0) |
| always | - | setSrc(i, 1, 1) |
| always | - | setSrc(i, 2, 2) |
| if getIndirect(0, 0) | - | setAReg16(i, 0) |
| else if srcExists(1) && getIndirect(1, 0) | - | setAReg16(i, 1) |
| otherwise | - | setAReg16(i, 2) |

### Form_ADD (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| always | 0 | set (word 0 \|= 0x00000001) |
| always | - | emitFlagsRd(i) |
| always | - | emitFlagsWr(i) |
| always | - | setDst(i, 0) |
| always | - | setSrcFileBits(i, NV50_OP_ENC_LONG_ALT) |
| always | - | setSrc(i, 0, 0) |
| if predSrc != 1 | - | setSrc(i, 1, 2) |
| if getIndirect(0, 0) | - | setAReg16(i, 0) |
| otherwise | - | setAReg16(i, 1) |

### Form_MUL (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| always | - | setDst(i, 0) |
| always | - | setSrcFileBits(i, NV50_OP_ENC_SHORT) |
| always | - | setSrc(i, 0, 0) |
| always | - | setSrc(i, 1, 1) |

### Form_IMM (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| always | 0 | set (word 0 \|= 0x00000001) |
| always | - | setDst(i, 0) |
| always | - | setSrcFileBits(i, NV50_OP_ENC_IMM) |
| if Target::operationSrcNr[op] > 1 | - | setSrc(i, 0, 0) |
| if Target::operationSrcNr[op] > 1 | - | setImmediate(i, 1) |
| otherwise | - | setImmediate(i, 0) |

### LoadStoreSizeLG (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| ty is TYPE_F32 or TYPE_S32 or TYPE_U32 | - | enc = 0x6 |
| ty is TYPE_B128 | - | enc = 0x5 |
| ty is TYPE_F64 or TYPE_S64 or TYPE_U64 | - | enc = 0x4 |
| ty is TYPE_S16 | - | enc = 0x3 |
| ty is TYPE_U16 | - | enc = 0x2 |
| ty is TYPE_S8 | - | enc = 0x1 |
| ty is TYPE_U8 | - | enc = 0x0 |
| ty is default | - | enc = 0 |

### LoadStoreSizeCS (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| ty is TYPE_U16 | 46 | set (word 1 \|= 0x00004000) |
| ty is TYPE_S16 | 47 | set (word 1 \|= 0x00008000) |
| ty is TYPE_F32 or TYPE_S32 or TYPE_U32 | 47:46 | set (word 1 \|= 0x0000c000) |

### LOAD

| Condition | Bits | Value |
|---|---|---|
| always | - | where sf = src0.getFile() |
| sf is FILE_SHADER_INPUT; if progType == Program::TYPE_GEOMETRY && src0.isIndirect(0) | 31:0 | word 0 = 0x11800001 |
| sf is FILE_SHADER_INPUT; otherwise | 31:0 | word 0 = src0.isIndirect(0) ? 0x00000001 : 0x10000001 |
| sf is FILE_SHADER_INPUT | 63:32 | word 1 = 0x00200000 \| (lanes << 14) |
| sf is FILE_SHADER_INPUT; if typeSizeof(dType) == 4 | 58 | set (word 1 \|= 0x04000000) |
| sf is FILE_MEMORY_SHARED; if targ->getChipset() >= 0x84 | 31:0 | word 0 = 0x10000001 |
| sf is FILE_MEMORY_SHARED; if targ->getChipset() >= 0x84 | 63:32 | word 1 = 0x40000000 |
| sf is FILE_MEMORY_SHARED; if targ->getChipset() >= 0x84; if typeSizeof(dType) == 4 | 58 | set (word 1 \|= 0x04000000) |
| sf is FILE_MEMORY_SHARED; if targ->getChipset() >= 0x84 | - | emitLoadStoreSizeCS(sType) |
| sf is FILE_MEMORY_SHARED; if targ->getChipset() >= 0x84; if subOp == LOAD_LOCKED | 55 | set (word 1 \|= 0x00800000) |
| sf is FILE_MEMORY_SHARED; otherwise | 31:0 | word 0 = 0x10000001 |
| sf is FILE_MEMORY_SHARED; otherwise | 63:32 | word 1 = 0x00200000 \| (lanes << 14) |
| sf is FILE_MEMORY_SHARED; otherwise | - | emitLoadStoreSizeCS(sType) |
| sf is FILE_MEMORY_CONST | 31:0 | word 0 = 0x10000001 |
| sf is FILE_MEMORY_CONST | 63:32 | word 1 = 0x20000000 \| (src0->reg.fileIndex << 22) |
| sf is FILE_MEMORY_CONST; if typeSizeof(dType) == 4 | 58 | set (word 1 \|= 0x04000000) |
| sf is FILE_MEMORY_CONST | - | emitLoadStoreSizeCS(sType) |
| sf is FILE_MEMORY_LOCAL | 31:0 | word 0 = 0xd0000001 |
| sf is FILE_MEMORY_LOCAL | 63:32 | word 1 = 0x40000000 |
| sf is FILE_MEMORY_GLOBAL | 31:0 | word 0 = 0xd0000001 \| (src0->reg.fileIndex << 16) |
| sf is FILE_MEMORY_GLOBAL | 63:32 | word 1 = 0x80000000 |
| if sf == FILE_MEMORY_LOCAL \|\| sf == FILE_MEMORY_GLOBAL | - | emitLoadStoreSizeLG(sType, 21 + 32) |
| always | - | setDst(i, 0) |
| always | - | emitFlagsRd(i) |
| always | - | emitFlagsWr(i) |
| if src0.getFile() == FILE_MEMORY_GLOBAL | 9+ | register index of *src0.getIndirect(0) |
| otherwise | - | setAReg16(i, 0) |
| otherwise | - | srcAddr16(src0, src0.getFile() != FILE_MEMORY_LOCAL, 9) |

### STORE

| Condition | Bits | Value |
|---|---|---|
| always | - | where f = src0->reg.file |
| always | - | where offset = src0->reg.data.offset |
| f is FILE_SHADER_OUTPUT | 31:0 | word 0 = 0x00000001 \| ((offset >> 2) << 9) |
| f is FILE_SHADER_OUTPUT | 63:32 | word 1 = 0x80c00000 |
| f is FILE_SHADER_OUTPUT | 32 + 14 | register index of src1 |
| f is FILE_MEMORY_GLOBAL | 31:0 | word 0 = 0xd0000001 \| (src0->reg.fileIndex << 16) |
| f is FILE_MEMORY_GLOBAL | 63:32 | word 1 = 0xa0000000 |
| f is FILE_MEMORY_GLOBAL | - | emitLoadStoreSizeLG(dType, 21 + 32) |
| f is FILE_MEMORY_GLOBAL | 2+ | register index of src1 |
| f is FILE_MEMORY_LOCAL | 31:0 | word 0 = 0xd0000001 |
| f is FILE_MEMORY_LOCAL | 63:32 | word 1 = 0x60000000 |
| f is FILE_MEMORY_LOCAL | - | emitLoadStoreSizeLG(dType, 21 + 32) |
| f is FILE_MEMORY_LOCAL | 2+ | register index of src1 |
| f is FILE_MEMORY_SHARED | 31:0 | word 0 = 0x00000001 |
| f is FILE_MEMORY_SHARED | 63:32 | word 1 = 0xe0000000 |
| f is FILE_MEMORY_SHARED; if subOp == STORE_UNLOCKED | 55 | set (word 1 \|= 0x00800000) |
| f is FILE_MEMORY_SHARED; typeSizeof(dType) is 1 | 9+ | offset |
| f is FILE_MEMORY_SHARED; typeSizeof(dType) is 1 | 54 | set (word 1 \|= 0x00400000) |
| f is FILE_MEMORY_SHARED; typeSizeof(dType) is 2 | 9+ | offset >> 1 |
| f is FILE_MEMORY_SHARED; typeSizeof(dType) is 4 | 9+ | offset >> 2 |
| f is FILE_MEMORY_SHARED; typeSizeof(dType) is 4 | 53, 58 | set (word 1 \|= 0x04200000) |
| f is FILE_MEMORY_SHARED | 32 + 14 | register index of src1 |
| if f == FILE_MEMORY_GLOBAL | 9+ | register index of *src0.getIndirect(0) |
| otherwise | - | setAReg16(i, 0) |
| if f == FILE_MEMORY_LOCAL | - | srcAddr16(src0, false, 9) |
| always | - | emitFlagsRd(i) |

### MOV

| Condition | Bits | Value |
|---|---|---|
| always | - | where sf = src0->reg.file |
| always | - | where df = def0->reg.file |
| if sf == FILE_FLAGS | 31:0 | word 0 = 0x00000001 |
| if sf == FILE_FLAGS | 63:32 | word 1 = 0x20000000 |
| if sf == FILE_FLAGS | 2+ | register index of def0 |
| if sf == FILE_FLAGS | - | emitFlagsRd(i) |
| else if sf == FILE_ADDRESS | 31:0 | word 0 = 0x00000001 |
| else if sf == FILE_ADDRESS | 63:32 | word 1 = 0x40000000 |
| else if sf == FILE_ADDRESS | 2+ | register index of def0 |
| else if sf == FILE_ADDRESS | - | setARegBits(SDATA(src0).id + 1) |
| else if sf == FILE_ADDRESS | - | emitFlagsRd(i) |
| else if df == FILE_FLAGS | 31:0 | word 0 = 0x00000001 |
| else if df == FILE_FLAGS | 63:32 | word 1 = 0xa0000000 |
| else if df == FILE_FLAGS | 9+ | register index of src0 |
| else if df == FILE_FLAGS | - | emitFlagsRd(i) |
| else if df == FILE_FLAGS | - | emitFlagsWr(i) |
| else if sf == FILE_IMMEDIATE | 31:0 | word 0 = 0x10000001 |
| else if sf == FILE_IMMEDIATE | 63:32 | word 1 = 0x00000003 |
| else if sf == FILE_IMMEDIATE | - | emitForm_IMM(i) |
| else if sf == FILE_IMMEDIATE | - | word 0 \|= (typeSizeof(dType) == 2) ? 0 : 0x00008000 |
| otherwise; if encSize == 4 | 31:0 | word 0 = 0x10000000 |
| otherwise; if encSize == 4 | - | word 0 \|= (typeSizeof(dType) == 2) ? 0 : 0x00008000 |
| otherwise; if encSize == 4 | 2+ | register index of def0 |
| otherwise; otherwise | 31:0 | word 0 = 0x10000001 |
| otherwise; otherwise | 63:32 | word 1 = (typeSizeof(dType) == 2) ? 0 : 0x04000000 |
| otherwise; otherwise | 46+ | lanes |
| otherwise; otherwise | - | setDst(i, 0) |
| otherwise; otherwise | - | emitFlagsRd(i) |
| otherwise | 9+ | register index of src0 |
| if df == FILE_SHADER_OUTPUT | 35 | set (word 1 \|= 0x00000008) |

### RDSV

| Condition | Bits | Value |
|---|---|---|
| always | 31:0 | word 0 = 0x00000001 |
| always | 63:32 | word 1 = 0x60000000 \| (getSRegEncoding(src0) << 14) |
| always | 2+ | register index of def0 |
| always | - | emitFlagsRd(i) |

### NOP

| Condition | Bits | Value |
|---|---|---|
| always | 31:0 | word 0 = 0xf0000001 |
| always | 63:32 | word 1 = 0xe0000000 |

### QUADOP

| Condition | Bits | Value |
|---|---|---|
| always | 31:0 | word 0 = 0xc0000000 \| (lane << 16) |
| always | 63:32 | word 1 = 0x80000000 |
| always | 20+ | quOp & 0x03 |
| always | 52+ | quOp & 0xfc |
| always | - | emitForm_ADD(i) |
| if !srcExists(1) \|\| predSrc == 1 | 32 + 14 | register index of src0 |

### PFETCH

| Condition | Bits | Value |
|---|---|---|
| always | - | where prim = src0.get()->reg.data.u32 |
| if def0.getFile() == FILE_ADDRESS | 31:0 | word 0 = 0x00000001 \| ((DDATA(def0).id + 1) << 2) |
| if def0.getFile() == FILE_ADDRESS | 63:32 | word 1 = 0xc0200000 |
| if def0.getFile() == FILE_ADDRESS | 9+ | prim |
| else if srcExists(1) | 31:0 | word 0 = 0x00000001 |
| else if srcExists(1) | 63:32 | word 1 = 0x04200000 \| (0xf << 14) |
| else if srcExists(1) | 2+ | register index of def0 |
| else if srcExists(1) | 9+ | prim |
| else if srcExists(1) | - | setARegBits(SDATA(src1).id + 1) |
| otherwise | 31:0 | word 0 = 0x10000001 |
| otherwise | 63:32 | word 1 = 0x04200000 \| (0xf << 14) |
| otherwise | 2+ | register index of def0 |
| otherwise | 9+ | prim |
| always | - | emitFlagsRd(i) |

### INTERP

| Condition | Bits | Value |
|---|---|---|
| always | 31:0 | word 0 = 0x80000000 |
| always | 2+ | register index of def0 |
| always | - | srcAddr8(src0, 16) |
| always | - | setAReg16(i, 0) |
| if encSize != 8 && getInterpMode() == NV50_IR_INTERP_FLAT | 8 | 1 << 8 (word 0) |
| otherwise; if op == OP_PINTERP | 25 | 1 << 25 (word 0) |
| otherwise; if op == OP_PINTERP | 9+ | register index of src1 |
| otherwise; if getSampleMode() == NV50_IR_INTERP_CENTROID | 24 | 1 << 24 (word 0) |
| if encSize == 8; if getInterpMode() == NV50_IR_INTERP_FLAT | 63:32 | word 1 = 4 << 16 |
| if encSize == 8; otherwise | 63:32 | word 1 = (code[0] & (3 << 24)) >> (24 - 16) |
| if encSize == 8 | - | word 0 &= ~0x03000000 |
| if encSize == 8 | 0 | set (word 0 \|= 0x00000001) |
| if encSize == 8 | - | emitFlagsRd(i) |
| always | - | addInterp(ipa, encSize, nv50_interpApply) |

### MINMAX

| Condition | Bits | Value |
|---|---|---|
| if dType == TYPE_F64 | 31:0 | word 0 = 0xe0000000 |
| if dType == TYPE_F64 | 63:32 | word 1 = (op == OP_MIN) ? 0xa0000000 : 0xc0000000 |
| otherwise | 31:0 | word 0 = 0x30000000 |
| otherwise | 63:32 | word 1 = 0x80000000 |
| otherwise; if op == OP_MIN | 61 | set (word 1 \|= 0x20000000) |
| otherwise; dType is TYPE_F32 | 31 | set (word 0 \|= 0x80000000) |
| otherwise; dType is TYPE_S32 | 59:58, 63 | set (word 1 \|= 0x8c000000) |
| otherwise; dType is TYPE_U32 | 58, 63 | set (word 1 \|= 0x84000000) |
| otherwise; dType is TYPE_S16 | 63 | set (word 1 \|= 0x80000000) |
| always | 52+ | src0.mod.abs() |
| always | 58+ | src0.mod.neg() |
| always | 51+ | src1.mod.abs() |
| always | 59+ | src1.mod.neg() |
| always | - | emitForm_MAD(i) |

### FMAD

| Condition | Bits | Value |
|---|---|---|
| always | - | where neg_mul = src0.mod.neg() ^ src1.mod.neg() |
| always | - | where neg_add = src2.mod.neg() |
| always | 31:0 | word 0 = 0xe0000000 |
| if src1.getFile() == FILE_IMMEDIATE | 63:32 | word 1 = 0x00000000 |
| if src1.getFile() == FILE_IMMEDIATE | - | emitForm_IMM(i) |
| if src1.getFile() == FILE_IMMEDIATE | 15+ | neg_mul |
| if src1.getFile() == FILE_IMMEDIATE | 22+ | neg_add |
| if src1.getFile() == FILE_IMMEDIATE; if saturate | 8 | 1 << 8 (word 0) |
| else if encSize == 4 | - | emitForm_MUL(i) |
| else if encSize == 4 | 15+ | neg_mul |
| else if encSize == 4 | 22+ | neg_add |
| else if encSize == 4; if saturate | 8 | 1 << 8 (word 0) |
| otherwise | 63:32 | word 1 = neg_mul << 26 |
| otherwise | 59+ | neg_add |
| otherwise; if saturate | 61 | 1 << 29 (word 1) |
| otherwise | - | emitForm_MAD(i) |

### DMAD

| Condition | Bits | Value |
|---|---|---|
| always | - | where neg_mul = src0.mod.neg() ^ src1.mod.neg() |
| always | - | where neg_add = src2.mod.neg() |
| always | 63:32 | word 1 = 0x40000000 |
| always | 31:0 | word 0 = 0xe0000000 |
| always | 58+ | neg_mul |
| always | 59+ | neg_add |
| always | - | roundMode_MAD(i) |
| always | - | emitForm_MAD(i) |

### FADD

| Condition | Bits | Value |
|---|---|---|
| always | - | where neg0 = src0.mod.neg() |
| always | - | where neg1 = src1.mod.neg() ^ ((op == OP_SUB) ? 1 : 0) |
| always | 31:0 | word 0 = 0xb0000000 |
| if src1.getFile() == FILE_IMMEDIATE | 63:32 | word 1 = 0x00000000 |
| if src1.getFile() == FILE_IMMEDIATE | - | emitForm_IMM(i) |
| if src1.getFile() == FILE_IMMEDIATE | 15+ | neg0 |
| if src1.getFile() == FILE_IMMEDIATE | 22+ | neg1 |
| if src1.getFile() == FILE_IMMEDIATE; if saturate | 8 | 1 << 8 (word 0) |
| else if encSize == 8 | 63:32 | word 1 = 0x00000000 |
| else if encSize == 8 | - | emitForm_ADD(i) |
| else if encSize == 8 | 58+ | neg0 |
| else if encSize == 8 | 59+ | neg1 |
| else if encSize == 8; if saturate | 61 | 1 << 29 (word 1) |
| otherwise | - | emitForm_MUL(i) |
| otherwise | 15+ | neg0 |
| otherwise | 22+ | neg1 |
| otherwise; if saturate | 8 | 1 << 8 (word 0) |

### DADD

| Condition | Bits | Value |
|---|---|---|
| always | - | where neg0 = src0.mod.neg() |
| always | - | where neg1 = src1.mod.neg() ^ ((op == OP_SUB) ? 1 : 0) |
| always | 63:32 | word 1 = 0x60000000 |
| always | 31:0 | word 0 = 0xe0000000 |
| always | - | emitForm_ADD(i) |
| always | 58+ | neg0 |
| always | 59+ | neg1 |

### UADD

| Condition | Bits | Value |
|---|---|---|
| always | - | where neg0 = src0.mod.neg() |
| always | - | where neg1 = src1.mod.neg() ^ ((op == OP_SUB) ? 1 : 0) |
| always | 31:0 | word 0 = 0x20000000 |
| if src1.getFile() == FILE_IMMEDIATE | - | word 0 \|= (typeSizeof(dType) == 2) ? 0 : 0x00008000 |
| if src1.getFile() == FILE_IMMEDIATE | 63:32 | word 1 = 0x00000000 |
| if src1.getFile() == FILE_IMMEDIATE | - | emitForm_IMM(i) |
| else if encSize == 8 | 63:32 | word 1 = (typeSizeof(dType) == 2) ? 0 : 0x04000000 |
| else if encSize == 8 | - | emitForm_ADD(i) |
| otherwise | - | word 0 \|= (typeSizeof(dType) == 2) ? 0 : 0x00008000 |
| otherwise | - | emitForm_MUL(i) |
| always | 28+ | neg0 |
| always | 22+ | neg1 |
| if flagsSrc >= 0 | 22, 28 | set (word 0 \|= 0x10400000) |
| if flagsSrc >= 0 | 32 + 12 | register index of src(flagsSrc) |

### AADD

| Condition | Bits | Value |
|---|---|---|
| always | - | where s = (op == OP_MOV) ? 0 : 1 |
| always | 31:0 | word 0 = 0xd0000001 \| (getSrc(s)->reg.data.u16 << 9) |
| always | 63:32 | word 1 = 0x20000000 |
| always | 2+ | DDATA(def0).id + 1 |
| always | - | emitFlagsRd(i) |
| if s && srcExists(0) | - | setARegBits(SDATA(src0).id + 1) |

### IMUL

| Condition | Bits | Value |
|---|---|---|
| always | 31:0 | word 0 = 0x40000000 |
| if src1.getFile() == FILE_IMMEDIATE; if sType == TYPE_S16 | 8, 15 | set (word 0 \|= 0x00008100) |
| if src1.getFile() == FILE_IMMEDIATE | 63:32 | word 1 = 0x00000000 |
| if src1.getFile() == FILE_IMMEDIATE | - | emitForm_IMM(i) |
| else if encSize == 8 | 63:32 | word 1 = (sType == TYPE_S16) ? (0x8000 \| 0x4000) : 0x0000 |
| else if encSize == 8 | - | emitForm_MAD(i) |
| otherwise; if sType == TYPE_S16 | 8, 15 | set (word 0 \|= 0x00008100) |
| otherwise | - | emitForm_MUL(i) |

### FMUL

| Condition | Bits | Value |
|---|---|---|
| always | - | where neg = (src0.mod ^ src1.mod).neg() |
| always | 31:0 | word 0 = 0xc0000000 |
| if src1.getFile() == FILE_IMMEDIATE | 63:32 | word 1 = 0x00000000 |
| if src1.getFile() == FILE_IMMEDIATE | - | emitForm_IMM(i) |
| if src1.getFile() == FILE_IMMEDIATE; if neg | 15 | set (word 0 \|= 0x00008000) |
| if src1.getFile() == FILE_IMMEDIATE; if saturate | 8 | 1 << 8 (word 0) |
| else if encSize == 8 | 63:32 | word 1 = rnd == ROUND_Z ? 0x0000c000 : 0 |
| else if encSize == 8; if neg | 59 | set (word 1 \|= 0x08000000) |
| else if encSize == 8; if saturate | 52 | 1 << 20 (word 1) |
| else if encSize == 8 | - | emitForm_MAD(i) |
| otherwise | - | emitForm_MUL(i) |
| otherwise; if neg | 15 | set (word 0 \|= 0x00008000) |
| otherwise; if saturate | 8 | 1 << 8 (word 0) |

### DMUL

| Condition | Bits | Value |
|---|---|---|
| always | - | where neg = (src0.mod ^ src1.mod).neg() |
| always | 63:32 | word 1 = 0x80000000 |
| always | 31:0 | word 0 = 0xe0000000 |
| if neg | 59 | set (word 1 \|= 0x08000000) |
| always | - | roundMode_CVT(rnd) |
| always | - | emitForm_MAD(i) |

### IMAD

| Condition | Bits | Value |
|---|---|---|
| always | 31:0 | word 0 = 0x60000000 |
| if !isSignedType(sType) | - | mode = 0 |
| else if saturate | - | mode = 2 |
| otherwise | - | mode = 1 |
| if src1.getFile() == FILE_IMMEDIATE | 63:32 | word 1 = 0x00000000 |
| if src1.getFile() == FILE_IMMEDIATE | - | emitForm_IMM(i) |
| if src1.getFile() == FILE_IMMEDIATE | - | word 0 \|= (mode & 1) << 8 \| (mode & 2) << 14 |
| if src1.getFile() == FILE_IMMEDIATE; if flagsSrc >= 0 | 22, 28 | set (word 0 \|= 0x10400000) |
| else if encSize == 4 | - | emitForm_MUL(i) |
| else if encSize == 4 | - | word 0 \|= (mode & 1) << 8 \| (mode & 2) << 14 |
| else if encSize == 4; if flagsSrc >= 0 | 22, 28 | set (word 0 \|= 0x10400000) |
| otherwise | 63:32 | word 1 = mode << 29 |
| otherwise | - | emitForm_MAD(i) |
| otherwise; if flagsSrc >= 0 | 59:58 | 12 << 24 (word 1) |
| otherwise; if flagsSrc >= 0 | 32 + 12 | register index of src(flagsSrc) |

### ISAD

| Condition | Bits | Value |
|---|---|---|
| if encSize == 8 | 31:0 | word 0 = 0x50000000 |
| if encSize == 8; sType is TYPE_U32 | 63:32 | word 1 = 0x04000000 |
| if encSize == 8; sType is TYPE_S32 | 63:32 | word 1 = 0x0c000000 |
| if encSize == 8; sType is TYPE_U16 | 63:32 | word 1 = 0x00000000 |
| if encSize == 8; sType is TYPE_S16 | 63:32 | word 1 = 0x08000000 |
| if encSize == 8 | - | emitForm_MAD(i) |
| otherwise; sType is TYPE_U32 | 31:0 | word 0 = 0x50008000 |
| otherwise; sType is TYPE_S32 | 31:0 | word 0 = 0x50008100 |
| otherwise; sType is TYPE_U16 | 31:0 | word 0 = 0x50000000 |
| otherwise; sType is TYPE_S16 | 31:0 | word 0 = 0x50000100 |
| otherwise | - | emitForm_MUL(i) |

### SET

| Condition | Bits | Value |
|---|---|---|
| always | 31:0 | word 0 = 0x30000000 |
| always | 63:32 | word 1 = 0x60000000 |
| sType is TYPE_F64 | 31:0 | word 0 = 0xe0000000 |
| sType is TYPE_F64 | 63:32 | word 1 = 0xe0000000 |
| sType is TYPE_F32 | 31 | set (word 0 \|= 0x80000000) |
| sType is TYPE_S32 | 59:58 | set (word 1 \|= 0x0c000000) |
| sType is TYPE_U32 | 58 | set (word 1 \|= 0x04000000) |
| sType is TYPE_S16 | 59 | set (word 1 \|= 0x08000000) |
| always | - | emitCondCode(asCmp()->setCond, sType, 32 + 14) |
| if src0.mod.neg() | 58 | set (word 1 \|= 0x04000000) |
| if src1.mod.neg() | 59 | set (word 1 \|= 0x08000000) |
| if src0.mod.abs() | 52 | set (word 1 \|= 0x00100000) |
| if src1.mod.abs() | 51 | set (word 1 \|= 0x00080000) |
| always | - | emitForm_MAD(i) |
| if subOp == 1 | - | addInterp(0, 0, alphatestSet) |

### roundMode_CVT (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| rnd is ROUND_NI | 59 | set (word 1 \|= 0x08000000) |
| rnd is ROUND_M | 49 | set (word 1 \|= 0x00020000) |
| rnd is ROUND_MI | 49, 59 | set (word 1 \|= 0x08020000) |
| rnd is ROUND_P | 50 | set (word 1 \|= 0x00040000) |
| rnd is ROUND_PI | 50, 59 | set (word 1 \|= 0x08040000) |
| rnd is ROUND_Z | 50:49 | set (word 1 \|= 0x00060000) |
| rnd is ROUND_ZI | 50:49, 59 | set (word 1 \|= 0x08060000) |

### CVT

| Condition | Bits | Value |
|---|---|---|
| always | - | where f2f = isFloatType(dType) && isFloatType(sType) |
| op is OP_CEIL | - | rnd = f2f ? ROUND_PI : ROUND_P |
| op is OP_FLOOR | - | rnd = f2f ? ROUND_MI : ROUND_M |
| op is OP_TRUNC | - | rnd = f2f ? ROUND_ZI : ROUND_Z |
| op is default | - | rnd = rnd |
| if op == OP_NEG && dType == TYPE_U32 | - | dType = TYPE_S32 |
| otherwise | - | dType = dType |
| always | 31:0 | word 0 = 0xa0000000 |
| dType is TYPE_F64; sType is TYPE_F64 | 63:32 | word 1 = 0xc4404000 |
| dType is TYPE_F64; sType is TYPE_S64 | 63:32 | word 1 = 0x44414000 |
| dType is TYPE_F64; sType is TYPE_U64 | 63:32 | word 1 = 0x44404000 |
| dType is TYPE_F64; sType is TYPE_F32 | 63:32 | word 1 = 0xc4400000 |
| dType is TYPE_F64; sType is TYPE_S32 | 63:32 | word 1 = 0x44410000 |
| dType is TYPE_F64; sType is TYPE_U32 | 63:32 | word 1 = 0x44400000 |
| dType is TYPE_S64; sType is TYPE_F64 | 63:32 | word 1 = 0x8c404000 |
| dType is TYPE_S64; sType is TYPE_F32 | 63:32 | word 1 = 0x8c400000 |
| dType is TYPE_U64; sType is TYPE_F64 | 63:32 | word 1 = 0x84404000 |
| dType is TYPE_U64; sType is TYPE_F32 | 63:32 | word 1 = 0x84400000 |
| dType is TYPE_F32; sType is TYPE_F64 | 63:32 | word 1 = 0xc0404000 |
| dType is TYPE_F32; sType is TYPE_S64 | 63:32 | word 1 = 0x40414000 |
| dType is TYPE_F32; sType is TYPE_U64 | 63:32 | word 1 = 0x40404000 |
| dType is TYPE_F32; sType is TYPE_F32 | 63:32 | word 1 = 0xc4004000 |
| dType is TYPE_F32; sType is TYPE_S32 | 63:32 | word 1 = 0x44014000 |
| dType is TYPE_F32; sType is TYPE_U32 | 63:32 | word 1 = 0x44004000 |
| dType is TYPE_F32; sType is TYPE_F16 | 63:32 | word 1 = 0xc4000000 |
| dType is TYPE_F32; sType is TYPE_U16 | 63:32 | word 1 = 0x44000000 |
| dType is TYPE_F32; sType is TYPE_S16 | 63:32 | word 1 = 0x44010000 |
| dType is TYPE_F32; sType is TYPE_S8 | 63:32 | word 1 = 0x44018000 |
| dType is TYPE_F32; sType is TYPE_U8 | 63:32 | word 1 = 0x44008000 |
| dType is TYPE_S32; sType is TYPE_F64 | 63:32 | word 1 = 0x88404000 |
| dType is TYPE_S32; sType is TYPE_F32 | 63:32 | word 1 = 0x8c004000 |
| dType is TYPE_S32; sType is TYPE_S32 | 63:32 | word 1 = 0x0c014000 |
| dType is TYPE_S32; sType is TYPE_U32 | 63:32 | word 1 = 0x0c004000 |
| dType is TYPE_S32; sType is TYPE_F16 | 63:32 | word 1 = 0x8c000000 |
| dType is TYPE_S32; sType is TYPE_S16 | 63:32 | word 1 = 0x0c010000 |
| dType is TYPE_S32; sType is TYPE_U16 | 63:32 | word 1 = 0x0c000000 |
| dType is TYPE_S32; sType is TYPE_S8 | 63:32 | word 1 = 0x0c018000 |
| dType is TYPE_S32; sType is TYPE_U8 | 63:32 | word 1 = 0x0c008000 |
| dType is TYPE_U32; sType is TYPE_F64 | 63:32 | word 1 = 0x80404000 |
| dType is TYPE_U32; sType is TYPE_F32 | 63:32 | word 1 = 0x84004000 |
| dType is TYPE_U32; sType is TYPE_S32 | 63:32 | word 1 = 0x04014000 |
| dType is TYPE_U32; sType is TYPE_U32 | 63:32 | word 1 = 0x04004000 |
| dType is TYPE_U32; sType is TYPE_F16 | 63:32 | word 1 = 0x84000000 |
| dType is TYPE_U32; sType is TYPE_S16 | 63:32 | word 1 = 0x04010000 |
| dType is TYPE_U32; sType is TYPE_U16 | 63:32 | word 1 = 0x04000000 |
| dType is TYPE_U32; sType is TYPE_S8 | 63:32 | word 1 = 0x04018000 |
| dType is TYPE_U32; sType is TYPE_U8 | 63:32 | word 1 = 0x04008000 |
| dType is TYPE_F16; sType is TYPE_F16 | 63:32 | word 1 = 0xc0000000 |
| dType is TYPE_F16; sType is TYPE_F32 | 63:32 | word 1 = 0xc0004000 |
| dType is TYPE_S16; sType is TYPE_F32 | 63:32 | word 1 = 0x88004000 |
| dType is TYPE_S16; sType is TYPE_S32 | 63:32 | word 1 = 0x08014000 |
| dType is TYPE_S16; sType is TYPE_U32 | 63:32 | word 1 = 0x08004000 |
| dType is TYPE_S16; sType is TYPE_F16 | 63:32 | word 1 = 0x88000000 |
| dType is TYPE_S16; sType is TYPE_S16 | 63:32 | word 1 = 0x08010000 |
| dType is TYPE_S16; sType is TYPE_U16 | 63:32 | word 1 = 0x08000000 |
| dType is TYPE_S16; sType is TYPE_S8 | 63:32 | word 1 = 0x08018000 |
| dType is TYPE_S16; sType is TYPE_U8 | 63:32 | word 1 = 0x08008000 |
| dType is TYPE_U16; sType is TYPE_F32 | 63:32 | word 1 = 0x80004000 |
| dType is TYPE_U16; sType is TYPE_S32 | 63:32 | word 1 = 0x00014000 |
| dType is TYPE_U16; sType is TYPE_U32 | 63:32 | word 1 = 0x00004000 |
| dType is TYPE_U16; sType is TYPE_F16 | 63:32 | word 1 = 0x80000000 |
| dType is TYPE_U16; sType is TYPE_S16 | 63:32 | word 1 = 0x00010000 |
| dType is TYPE_U16; sType is TYPE_U16 | 63:32 | word 1 = 0x00000000 |
| dType is TYPE_U16; sType is TYPE_S8 | 63:32 | word 1 = 0x00018000 |
| dType is TYPE_U16; sType is TYPE_U8 | 63:32 | word 1 = 0x00008000 |
| dType is TYPE_S8; sType is TYPE_S32 | 63:32 | word 1 = 0x08094000 |
| dType is TYPE_S8; sType is TYPE_U32 | 63:32 | word 1 = 0x08084000 |
| dType is TYPE_S8; sType is TYPE_F16 | 63:32 | word 1 = 0x88080000 |
| dType is TYPE_S8; sType is TYPE_S16 | 63:32 | word 1 = 0x08090000 |
| dType is TYPE_S8; sType is TYPE_U16 | 63:32 | word 1 = 0x08080000 |
| dType is TYPE_S8; sType is TYPE_S8 | 63:32 | word 1 = 0x08098000 |
| dType is TYPE_S8; sType is TYPE_U8 | 63:32 | word 1 = 0x08088000 |
| dType is TYPE_U8; sType is TYPE_S32 | 63:32 | word 1 = 0x00094000 |
| dType is TYPE_U8; sType is TYPE_U32 | 63:32 | word 1 = 0x00084000 |
| dType is TYPE_U8; sType is TYPE_F16 | 63:32 | word 1 = 0x80080000 |
| dType is TYPE_U8; sType is TYPE_S16 | 63:32 | word 1 = 0x00090000 |
| dType is TYPE_U8; sType is TYPE_U16 | 63:32 | word 1 = 0x00080000 |
| dType is TYPE_U8; sType is TYPE_S8 | 63:32 | word 1 = 0x00098000 |
| dType is TYPE_U8; sType is TYPE_U8 | 63:32 | word 1 = 0x00088000 |
| if typeSizeof(sType) == 1 && src0->reg.size == 4 | 46 | set (word 1 \|= 0x00004000) |
| always | - | roundMode_CVT(rnd) |
| op is OP_ABS | 52 | 1 << 20 (word 1) |
| op is OP_SAT | 51 | 1 << 19 (word 1) |
| op is OP_NEG | 61 | 1 << 29 (word 1) |
| always | 52+ | src0.mod.abs() |
| if saturate | 51 | 1 << 19 (word 1) |
| always | - | emitForm_MAD(i) |

### PreOp (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| always | 31:0 | word 0 = 0xb0000000 |
| always | 63:32 | word 1 = (op == OP_PREEX2) ? 0xc0004000 : 0xc0000000 |
| always | 52+ | src0.mod.abs() |
| always | 58+ | src0.mod.neg() |
| always | - | emitForm_MAD(i) |

### SFnOp (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| always | 31:0 | word 0 = 0x90000000 |
| if encSize == 4 | 15+ | src0.mod.abs() |
| if encSize == 4 | 22+ | src0.mod.neg() |
| if encSize == 4 | - | emitForm_MUL(i) |
| otherwise | 63:32 | word 1 = subOp << 29 |
| otherwise | 52+ | src0.mod.abs() |
| otherwise | 58+ | src0.mod.neg() |
| otherwise; if saturate | 59 | 1 << 27 (word 1) |
| otherwise | - | emitForm_MAD(i) |

### NOT

| Condition | Bits | Value |
|---|---|---|
| always | 31:0 | word 0 = 0xd0000000 |
| always | 63:32 | word 1 = 0x0002c000 |
| sType is TYPE_U32 or TYPE_S32 | 58 | set (word 1 \|= 0x04000000) |
| always | - | emitForm_MAD(i) |
| always | - | setSrc(i, 0, 1) |

### LogicOp (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| always | 31:0 | word 0 = 0xd0000000 |
| always | 63:32 | word 1 = 0x00000000 |
| if src1.getFile() == FILE_IMMEDIATE; op is OP_OR | 8 | set (word 0 \|= 0x00000100) |
| if src1.getFile() == FILE_IMMEDIATE; op is OP_XOR | 15 | set (word 0 \|= 0x00008000) |
| if src1.getFile() == FILE_IMMEDIATE; if src0.mod & Modifier(NV50_IR_MOD_NOT) | 22 | 1 << 22 (word 0) |
| if src1.getFile() == FILE_IMMEDIATE | - | emitForm_IMM(i) |
| otherwise; op is OP_AND | 63:32 | word 1 = 0x00000000 |
| otherwise; op is OP_OR | 63:32 | word 1 = 0x00004000 |
| otherwise; op is OP_XOR | 63:32 | word 1 = 0x00008000 |
| otherwise; if typeSizeof(dType) == 4 | 58 | set (word 1 \|= 0x04000000) |
| otherwise; if src0.mod & Modifier(NV50_IR_MOD_NOT) | 48 | 1 << 16 (word 1) |
| otherwise; if src1.mod & Modifier(NV50_IR_MOD_NOT) | 49 | 1 << 17 (word 1) |
| otherwise | - | emitForm_MAD(i) |

### ARL

| Condition | Bits | Value |
|---|---|---|
| always | 31:0 | word 0 = 0x00000001 \| (shl << 16) |
| always | 63:32 | word 1 = 0xc0000000 |
| always | 2+ | DDATA(def0).id + 1 |
| always | - | setSrcFileBits(i, NV50_OP_ENC_IMM) |
| always | - | setSrc(i, 0, 0) |
| always | - | emitFlagsRd(i) |

### Shift (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| if def0.getFile() == FILE_ADDRESS | - | emitARL(i, src1->reg.data.u32 & 0x3f) |
| otherwise | 31:0 | word 0 = 0x30000001 |
| otherwise | 63:32 | word 1 = (op == OP_SHR) ? 0xe0000000 : 0xc0000000 |
| otherwise; if typeSizeof(dType) == 4 | 58 | set (word 1 \|= 0x04000000) |
| otherwise; if op == OP_SHR && isSignedType(sType) | 59 | 1 << 27 (word 1) |
| otherwise; if src1.getFile() == FILE_IMMEDIATE | 52 | 1 << 20 (word 1) |
| otherwise; if src1.getFile() == FILE_IMMEDIATE | 16+ | src1->reg.data.u32 & 0x7f |
| otherwise; if src1.getFile() == FILE_IMMEDIATE | 2+ | register index of def0 |
| otherwise; if src1.getFile() == FILE_IMMEDIATE | 9+ | register index of src0 |
| otherwise; if src1.getFile() == FILE_IMMEDIATE | - | emitFlagsRd(i) |
| otherwise; otherwise | - | emitForm_MAD(i) |

### OUT

| Condition | Bits | Value |
|---|---|---|
| always | 31:0 | word 0 = (op == OP_EMIT) ? 0xf0000201 : 0xf0000401 |
| always | 63:32 | word 1 = 0xc0000000 |
| always | - | emitFlagsRd(i) |

### TEX

| Condition | Bits | Value |
|---|---|---|
| always | 31:0 | word 0 = 0xf0000001 |
| always | 63:32 | word 1 = 0x00000000 |
| op is OP_TXB | 63:32 | word 1 = 0x20000000 |
| op is OP_TXL | 63:32 | word 1 = 0x40000000 |
| op is OP_TXF | 24 | set (word 0 \|= 0x01000000) |
| op is OP_TXG | 24 | set (word 0 \|= 0x01000000) |
| op is OP_TXG | 63:32 | word 1 = 0x80000000 |
| op is OP_TXLQ | 63:32 | word 1 = 0x60020000 |
| always | 9+ | tex.r |
| always | 17+ | tex.s |
| always | - | where argc = tex.target.getArgCount() |
| if op == OP_TXB \|\| op == OP_TXL \|\| op == OP_TXF | - | argc += 1 |
| if tex.target.isShadow() | - | argc += 1 |
| always | 22+ | argc - 1 |
| if tex.target.isCube() | 27 | set (word 0 \|= 0x08000000) |
| else if tex.useOffsets | 56+ | tex.offset[0] & 0xf |
| else if tex.useOffsets | 52+ | tex.offset[1] & 0xf |
| else if tex.useOffsets | 48+ | tex.offset[2] & 0xf |
| always | 25+ | tex.mask & 0x3 |
| always | 44+ | tex.mask & 0xc |
| if tex.liveOnly | 34 | 1 << 2 (word 1) |
| if tex.derivAll | 35 | 1 << 3 (word 1) |
| always | 2+ | register index of def0 |
| always | - | emitFlagsRd(i) |

### TXQ

| Condition | Bits | Value |
|---|---|---|
| always | 31:0 | word 0 = 0xf0000001 |
| always | 63:32 | word 1 = 0x60000000 |
| always | 9+ | tex.r |
| always | 17+ | tex.s |
| always | 25+ | tex.mask & 0x3 |
| always | 44+ | tex.mask & 0xc |
| always | 2+ | register index of def0 |
| always | - | emitFlagsRd(i) |

### TEXPREP

| Condition | Bits | Value |
|---|---|---|
| always | 31:0 | word 0 = 0xf8000001 \| (3 << 22) \| (tex.s << 17) \| (tex.r << 9) |
| always | 63:32 | word 1 = 0x60010000 |
| always | 25+ | tex.mask & 0x3 |
| always | 44+ | tex.mask & 0xc |
| always | 2+ | register index of def0 |
| always | - | emitFlagsRd(i) |

### PRERETEmu (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| always | - | where pos = target.bb->binPos + 8 |
| always | 31:0 | word 0 = 0x10000003 |
| always | 63:32 | word 1 = 0x00000780 |
| subOp is EMU_PRERET + 1 | - | pos += 8 |
| subOp is default | 31:0 | word 0 = 0x20000003 |
| subOp is default | 63:32 | word 1 = 0x00000000 |
| always | - | addReloc(RelocEntry::TYPE_CODE, 0, pos, 0x07fff800, 9) |
| always | - | addReloc(RelocEntry::TYPE_CODE, 1, pos, 0x000fc000, -4) |

### Flow (shared field helper)

| Condition | Bits | Value |
|---|---|---|
| always | - | where hasPred = false |
| always | - | where hasTarg = false |
| always | 31:0 | word 0 = 0x00000003 \| (flowOp << 28) |
| always | 63:32 | word 1 = 0x00000000 |
| op is OP_BRA | - | hasPred = true |
| op is OP_BRA | - | hasTarg = true |
| op is OP_BREAK or OP_BRKPT or OP_DISCARD or OP_RET | - | hasPred = true |
| op is OP_CALL or OP_PREBREAK or OP_JOINAT | - | hasTarg = true |
| op is OP_PRERET | - | hasTarg = true |
| op is OP_PRERET; if subOp >= EMU_PRERET | - | emitPRERETEmu(f) |
| if hasPred | - | emitFlagsRd(i) |
| if hasTarg && f; if f->op == OP_CALL; if f->builtin | - | pos = targNV50->getBuiltinOffset(f->target.builtin) |
| if hasTarg && f; if f->op == OP_CALL; otherwise | - | pos = f->target.fn->binPos |
| if hasTarg && f; otherwise | - | pos = f->target.bb->binPos |
| if hasTarg && f | 11+ | (pos >> 2) & 0xffff |
| if hasTarg && f | 46+ | (pos >> 18) & 0x003f |
| if hasTarg && f | - | relocTy = f->builtin ? RelocEntry::TYPE_BUILTIN : RelocEntry::TYPE_CODE |
| if hasTarg && f | - | addReloc(relocTy, 0, pos, 0x07fff800, 9) |
| if hasTarg && f | - | addReloc(relocTy, 1, pos, 0x000fc000, -4) |

### BAR

| Condition | Bits | Value |
|---|---|---|
| always | 31:0 | word 0 = 0x82000003 \| (barId->reg.data.u32 << 21) |
| always | 63:32 | word 1 = 0x00004000 |
| if subOp == BAR_SYNC | 26 | 1 << 26 (word 0) |

### ATOM

| Condition | Bits | Value |
|---|---|---|
| subOp is ATOM_ADD | - | subOp = 0x0 |
| subOp is ATOM_MIN | - | subOp = 0x7 |
| subOp is ATOM_MAX | - | subOp = 0x6 |
| subOp is ATOM_INC | - | subOp = 0x4 |
| subOp is ATOM_DEC | - | subOp = 0x5 |
| subOp is ATOM_AND | - | subOp = 0xa |
| subOp is ATOM_OR | - | subOp = 0xb |
| subOp is ATOM_XOR | - | subOp = 0xc |
| subOp is ATOM_CAS | - | subOp = 0x2 |
| subOp is ATOM_EXCH | - | subOp = 0x1 |
| always | 31:0 | word 0 = 0xd0000001 |
| always | 63:32 | word 1 = 0xc0c00000 \| (subOp << 2) |
| if isSignedType(dType) | 53 | 1 << 21 (word 1) |
| always | - | emitFlagsRd(i) |
| if subOp == ATOM_EXCH \|\| subOp == ATOM_CAS \|\| defExists(0) | 61 | set (word 1 \|= 0x20000000) |
| if subOp == ATOM_EXCH \|\| subOp == ATOM_CAS \|\| defExists(0) | - | setDst(i, 0) |
| if subOp == ATOM_EXCH \|\| subOp == ATOM_CAS \|\| defExists(0) | - | setSrc(i, 1, 1) |
| if subOp == ATOM_EXCH \|\| subOp == ATOM_CAS \|\| defExists(0) | 23+ | src0->reg.fileIndex |
| otherwise | 2+ | register index of src1 |
| otherwise | 16+ | src0->reg.fileIndex |
| if subOp == ATOM_CAS | - | setSrc(i, 2, 2) |
| always | 9+ | register index of getIndirect(0, 0) |

