# Adreno A2xx shader instruction set (ir2) (generated)

Companion to [AdrenoA2xx.md](AdrenoA2xx.md). Bit positions are computed from the packed bit-field structures in Mesa
`src/freedreno/ir2/instr-a2xx.h` (fields are allocated from bit 0 upward with no padding, GCC packed little-endian layout);
operand counts are those the Mesa disassembler (`src/freedreno/ir2/disasm-a2xx.c`) prints. Mesa commit 3a97c266.
Operation summaries are this document's own; entries marked **(unverified)** are inferred from the opcode name only, as
no driver emits them. The encoding is shared with the AMD Xenos/R400-family shader core; it is unrelated to the ir3 ISA of
A3xx and later ([Ir3ShaderIsa.md](Ir3ShaderIsa.md)).

## Encoding

### Program layout

A program is an array of 96-bit slots (three little-endian dwords each). The control-flow (CF) program comes first: CF
instructions are 48 bits, two per slot (the first in the low 48 bits). ALU and fetch instructions are one slot each and follow
the CF program. Exec addresses count slots from the start of the program, so the first exec's address equals the number
of slots the CF program uses (the number of CF instructions is twice that, padded with a CF NOP to an even count).

### CF EXEC family (EXEC, EXEC_END, COND_EXEC*, COND_PRED_EXEC*, COND_EXEC_PRED_CLEAN*)

Total 48 bits; "Word" counts 16-bit halves as the disassembler prints them.

| Field | Bits (whole instruction) | Word | Bits in word |
|---|---|---|---|
| address | 8:0 | 0 | 8:0 |
| reserved0 | 11:9 | 0 | 11:9 |
| count | 14:12 | 0 | 14:12 |
| yield | 15 | 0 | 15 |
| serialize | 27:16 | 1 | 11:0 |
| vc | 33:28 | 1 | spans words 1-2 |
| bool_addr | 41:34 | 2 | 9:2 |
| condition | 42 | 2 | 10 |
| address_mode | 43 | 2 | 11 |
| opc | 47:44 | 2 | 15:12 |

### CF LOOP_START / LOOP_END

Total 48 bits.

| Field | Bits (whole instruction) | Word | Bits in word |
|---|---|---|---|
| address | 9:0 | 0 | 9:0 |
| reserved0 | 15:10 | 0 | 15:10 |
| loop_id | 20:16 | 1 | 4:0 |
| reserved1 | 42:21 | 1 | spans words 1-2 |
| address_mode | 43 | 2 | 11 |
| opc | 47:44 | 2 | 15:12 |

### CF COND_CALL / RETURN / COND_JMP

Total 48 bits.

| Field | Bits (whole instruction) | Word | Bits in word |
|---|---|---|---|
| address | 9:0 | 0 | 9:0 |
| reserved0 | 12:10 | 0 | 12:10 |
| force_call | 13 | 0 | 13 |
| predicated_jmp | 14 | 0 | 14 |
| reserved1 | 32:15 | 0 | spans words 0-2 |
| direction | 33 | 2 | 1 |
| bool_addr | 41:34 | 2 | 9:2 |
| condition | 42 | 2 | 10 |
| address_mode | 43 | 2 | 11 |
| opc | 47:44 | 2 | 15:12 |

### CF ALLOC

Total 48 bits.

| Field | Bits (whole instruction) | Word | Bits in word |
|---|---|---|---|
| size | 3:0 | 0 | 3:0 |
| reserved0 | 39:4 | 0 | spans words 0-2 |
| no_serial | 40 | 2 | 8 |
| buffer_select | 42:41 | 2 | 10:9 |
| alloc_mode | 43 | 2 | 11 |
| opc | 47:44 | 2 | 15:12 |

### ALU instruction

Total 96 bits; each srcN_reg byte is either a register (bits 5:0 register, bit 6 select (unused by Mesa), bit 7 absolute
value) or, when srcN_sel = 0, an 8-bit constant index.

| Field | Bits (whole instruction) | Word | Bits in word |
|---|---|---|---|
| vector_dest | 5:0 | 0 | 5:0 |
| vector_dest_rel | 6 | 0 | 6 |
| low_precision_16b_fp | 7 | 0 | 7 |
| scalar_dest | 13:8 | 0 | 13:8 |
| scalar_dest_rel | 14 | 0 | 14 |
| export_data | 15 | 0 | 15 |
| vector_write_mask | 19:16 | 0 | 19:16 |
| scalar_write_mask | 23:20 | 0 | 23:20 |
| vector_clamp | 24 | 0 | 24 |
| scalar_clamp | 25 | 0 | 25 |
| scalar_opc | 31:26 | 0 | 31:26 |
| src3_swiz | 39:32 | 1 | 7:0 |
| src2_swiz | 47:40 | 1 | 15:8 |
| src1_swiz | 55:48 | 1 | 23:16 |
| src3_reg_negate | 56 | 1 | 24 |
| src2_reg_negate | 57 | 1 | 25 |
| src1_reg_negate | 58 | 1 | 26 |
| pred_select | 60:59 | 1 | 28:27 |
| relative_addr | 61 | 1 | 29 |
| const_1_rel_abs | 62 | 1 | 30 |
| const_0_rel_abs | 63 | 1 | 31 |
| src3_reg | 69:64 | 2 | 5:0 |
| src3_reg_select | 70 | 2 | 6 |
| src3_reg_abs | 71 | 2 | 7 |
| src2_reg | 77:72 | 2 | 13:8 |
| src2_reg_select | 78 | 2 | 14 |
| src2_reg_abs | 79 | 2 | 15 |
| src1_reg | 85:80 | 2 | 21:16 |
| src1_reg_select | 86 | 2 | 22 |
| src1_reg_abs | 87 | 2 | 23 |
| vector_opc | 92:88 | 2 | 28:24 |
| src3_sel | 93 | 2 | 29 |
| src2_sel | 94 | 2 | 30 |
| src1_sel | 95 | 2 | 31 |

### Texture fetch (opc TEX_FETCH and the TEX_* helper opcodes)

Total 96 bits.

| Field | Bits (whole instruction) | Word | Bits in word |
|---|---|---|---|
| opc | 4:0 | 0 | 4:0 |
| src_reg | 10:5 | 0 | 10:5 |
| src_reg_am | 11 | 0 | 11 |
| dst_reg | 17:12 | 0 | 17:12 |
| dst_reg_am | 18 | 0 | 18 |
| fetch_valid_only | 19 | 0 | 19 |
| const_idx | 24:20 | 0 | 24:20 |
| tx_coord_denorm | 25 | 0 | 25 |
| src_swiz | 31:26 | 0 | 31:26 |
| dst_swiz | 43:32 | 1 | 11:0 |
| mag_filter | 45:44 | 1 | 13:12 |
| min_filter | 47:46 | 1 | 15:14 |
| mip_filter | 49:48 | 1 | 17:16 |
| aniso_filter | 52:50 | 1 | 20:18 |
| arbitrary_filter | 55:53 | 1 | 23:21 |
| vol_mag_filter | 57:56 | 1 | 25:24 |
| vol_min_filter | 59:58 | 1 | 27:26 |
| use_comp_lod | 60 | 1 | 28 |
| use_reg_lod | 62:61 | 1 | 30:29 |
| pred_select | 63 | 1 | 31 |
| use_reg_gradients | 64 | 2 | 0 |
| sample_location | 65 | 2 | 1 |
| lod_bias | 72:66 | 2 | 8:2 |
| unused | 77:73 | 2 | 13:9 |
| dimension | 79:78 | 2 | 15:14 |
| offset_x | 84:80 | 2 | 20:16 |
| offset_y | 89:85 | 2 | 25:21 |
| offset_z | 94:90 | 2 | 30:26 |
| pred_condition | 95 | 2 | 31 |

### Vertex fetch (opc VTX_FETCH)

Total 96 bits.

| Field | Bits (whole instruction) | Word | Bits in word |
|---|---|---|---|
| opc | 4:0 | 0 | 4:0 |
| src_reg | 10:5 | 0 | 10:5 |
| src_reg_am | 11 | 0 | 11 |
| dst_reg | 17:12 | 0 | 17:12 |
| dst_reg_am | 18 | 0 | 18 |
| must_be_one | 19 | 0 | 19 |
| const_index | 24:20 | 0 | 24:20 |
| const_index_sel | 26:25 | 0 | 26:25 |
| reserved0 | 29:27 | 0 | 29:27 |
| src_swiz | 31:30 | 0 | 31:30 |
| dst_swiz | 43:32 | 1 | 11:0 |
| format_comp_all | 44 | 1 | 12 |
| num_format_all | 45 | 1 | 13 |
| signed_rf_mode_all | 46 | 1 | 14 |
| reserved1 | 47 | 1 | 15 |
| format | 53:48 | 1 | 21:16 |
| reserved2 | 55:54 | 1 | 23:22 |
| exp_adjust_all | 61:56 | 1 | 29:24 |
| reserved3 | 62 | 1 | 30 |
| pred_select | 63 | 1 | 31 |
| stride | 71:64 | 2 | 7:0 |
| offset | 93:72 | 2 | 29:8 |
| reserved4 | 94 | 2 | 30 |
| pred_condition | 95 | 2 | 31 |

## CF opcodes

| Opcode | Name | Operation |
|---|---|---|
| 0 | NOP | No operation (used to pad the CF program to an even count). |
| 1 | EXEC | Run `count` (0-6) ALU/fetch slots starting at `address`; `serialize` gives two bits per slot (bit 0 = fetch, bit 1 = wait for previous results). |
| 2 | EXEC_END | As EXEC, then end the program. |
| 3 | COND_EXEC | EXEC if boolean constant `bool_addr` equals `condition`. |
| 4 | COND_EXEC_END | COND_EXEC, then end. |
| 5 | COND_PRED_EXEC | EXEC if the predicate register equals `condition`. |
| 6 | COND_PRED_EXEC_END | COND_PRED_EXEC, then end. |
| 7 | LOOP_START | Begin a loop using loop constant `loop_id`; `address` is the CF index past the loop (unverified). |
| 8 | LOOP_END | End of loop; `address` is the CF index of the loop body start (unverified). |
| 9 | COND_CALL | Call the CF subroutine at `address` if the boolean/predicate condition holds (always with `force_call`). |
| 10 | RETURN | Return from a COND_CALL. |
| 11 | COND_JMP | Jump to CF index `address` (counted in 48-bit CF instructions from the program start). Mesa always sets `predicated_jmp` = 1 and `condition` = low bit of the instruction's predicate mode (the predicate value that takes the jump), sets `force_call` = 1 when the jump is unconditional (no predicate), and sets `direction` = 1 when the target block comes after the current one, else 0. How `force_call` and `predicated_jmp` combine in hardware is inferred from this use **(unverified)**. Mesa implements loops and breaks this way rather than with LOOP_START/LOOP_END. |
| 12 | ALLOC | Placed directly before the EXEC that holds the exports. Reserves export space: buffer_select 1 = position (Mesa: size = 1 when the shader also writes point size, else 0), 2 = parameters (VS: size = number of fragment-shader inputs - 1) or pixel colours (PS: size 0), 3 = memory export (Mesa: size 0, with a new ALLOC before each export-32/export-33 pair; the meaning of size for memory exports is **unverified**). A new ALLOC is emitted whenever the export buffer changes. |
| 13 | COND_EXEC_PRED_CLEAN | Conditional exec that also resets the predicate (unverified). |
| 14 | COND_EXEC_PRED_CLEAN_END | As above, then end (unverified). |
| 15 | MARK_VS_FETCH_DONE | Signal that the vertex shader has issued its last vertex fetch (unverified). |

| `address_mode` | Meaning |
|---|---|
| 0 | RELATIVE_ADDR |
| 1 | ABSOLUTE_ADDR |

| `buffer_select` (ALLOC) | Meaning |
|---|---|
| 0 | SQ_NO_ALLOC |
| 1 | SQ_POSITION |
| 2 | SQ_PARAMETER_PIXEL |
| 3 | SQ_MEMORY |

## ALU vector opcodes

The vector op reads src1, src2 and (for three-operand ops) src3, and writes `vector_dest` under `vector_write_mask`.

| Opcode | Name | Sources | Operation |
|---|---|---|---|
| 0 | ADDv | 2 | d = a + b |
| 1 | MULv | 2 | d = a * b |
| 2 | MAXv | 2 | d = max(a, b); with a = b it is a move |
| 3 | MINv | 2 | d = min(a, b) |
| 4 | SETEv | 2 | d = (a == b) ? 1.0 : 0.0 |
| 5 | SETGTv | 2 | d = (a > b) ? 1.0 : 0.0 |
| 6 | SETGTEv | 2 | d = (a >= b) ? 1.0 : 0.0 |
| 7 | SETNEv | 2 | d = (a != b) ? 1.0 : 0.0 |
| 8 | FRACv | 1 | d = a - floor(a) |
| 9 | TRUNCv | 1 | d = trunc(a) |
| 10 | FLOORv | 1 | d = floor(a) |
| 11 | MULADDv | 3 | d = a * b + c (operand order in the encoding: src1 = a, src2 = b, src3 = c) |
| 12 | CNDEv | 3 | d = (a == 0) ? b : c, per component |
| 13 | CNDGTEv | 3 | d = (a >= 0) ? b : c |
| 14 | CNDGTv | 3 | d = (a > 0) ? b : c |
| 15 | DOT4v | 2 | d.xyzw = dot(a.xyzw, b.xyzw) |
| 16 | DOT3v | 2 | d.xyzw = dot(a.xyz, b.xyz) |
| 17 | DOT2ADDv | 3 | d = a.x*b.x + a.y*b.y + c.x |
| 18 | CUBEv | 2 | Cube-map face selection: Mesa passes src1 = coord.zzxy and src2 = coord.yxzz and then computes (r.xy / |r.z|) + 1.5 and uses r.xyw as the fetch coordinate (r.w is the face index) |
| 19 | MAX4v | 1 | d = max(a.x, a.y, a.z, a.w) (unverified) |
| 20 | PRED_SETE_PUSHv | 2 | Predicate set for a nested condition, combining the enclosing predicate (src1.x) with the new test on src2.x (exact rule unverified) |
| 21 | PRED_SETNE_PUSHv | 2 | As PRED_SETE_PUSHv with a != test; Mesa opens a nested if with src1 = the enclosing predicate value, src2 = the condition |
| 22 | PRED_SETGT_PUSHv | 2 | See PRED_SETE_PUSHv |
| 23 | PRED_SETGTE_PUSHv | 2 | See PRED_SETE_PUSHv |
| 24 | KILLEv | 2 | Discard the pixel if a == b in any component (unverified) |
| 25 | KILLGTv | 2 | Discard if a > b (unverified) |
| 26 | KILLGTEv | 2 | Discard if a >= b (unverified) |
| 27 | KILLNEv | 2 | Discard if a != b (unverified) |
| 28 | DSTv | 2 | Distance vector: d = (1, a.y*b.y, a.z, b.w) (unverified) |
| 29 | MOVAv | 1 | Move to the address register (for relative addressing) (unverified) |
| 31 | VECTOR_NONE | - | No vector operation (write mask must be 0) |

## ALU scalar opcodes

The scalar op reads src3 only. A one-operand scalar op reads the component src3 swizzle selects for channel 0 (Mesa
replicates it to all four channels; the hardware is believed to use W). A two-operand scalar op (ADDs, MULs, MAXs, ...) reads
its two operands from two components of src3 (Mesa encodes the swizzle as ABAB, believed to be read from Z and W). The
result goes to every component enabled in `scalar_write_mask` of `scalar_dest`. `*_PREV` ops use the previous scalar
result as the second operand.

| Opcode | Name | Operation |
|---|---|---|
| 0 | ADDs | a + b |
| 1 | ADD_PREVs | a + prev |
| 2 | MULs | a * b |
| 3 | MUL_PREVs | a * prev |
| 4 | MUL_PREV2s | a * prev, special case (unverified) |
| 5 | MAXs | max(a, b) |
| 6 | MINs | min(a, b) |
| 7 | SETEs | a == 0 ? 1 : 0 |
| 8 | SETGTs | a > 0 ? 1 : 0 |
| 9 | SETGTEs | a >= 0 ? 1 : 0 |
| 10 | SETNEs | a != 0 ? 1 : 0 |
| 11 | FRACs | fract(a) |
| 12 | TRUNCs | trunc(a) |
| 13 | FLOORs | floor(a) |
| 14 | EXP_IEEE | 2^a |
| 15 | LOG_CLAMP | log2(a), -inf clamped to -max (unverified) |
| 16 | LOG_IEEE | log2(a) |
| 17 | RECIP_CLAMP | 1/a clamped (unverified) |
| 18 | RECIP_FF | 1/a, fixed-function rules (unverified) |
| 19 | RECIP_IEEE | 1/a |
| 20 | RECIPSQ_CLAMP | 1/sqrt(a) clamped (unverified) |
| 21 | RECIPSQ_FF | 1/sqrt(a), fixed-function rules (unverified) |
| 22 | RECIPSQ_IEEE | 1/sqrt(a) |
| 23 | MOVAs | Address register = round(a) (unverified) |
| 24 | MOVA_FLOORs | Address register = floor(a) (unverified) |
| 25 | SUBs | a - b |
| 26 | SUB_PREVs | a - prev |
| 27 | PRED_SETEs | predicate = (a == 0) (the value written to the destination is unverified) |
| 28 | PRED_SETNEs | predicate = (a != 0); Mesa uses it to open an if |
| 29 | PRED_SETGTs | predicate = (a > 0) |
| 30 | PRED_SETGTEs | predicate = (a >= 0) |
| 31 | PRED_SET_INVs | invert the predicate (Mesa uses it for else) |
| 32 | PRED_SET_POPs | pop a nested predicate (Mesa uses it after a nested if) |
| 33 | PRED_SET_CLRs | clear the predicate (unverified) |
| 34 | PRED_SET_RESTOREs | restore the predicate from a (unverified) |
| 35 | KILLEs | discard the pixel if a == 0 (Mesa: unconditional discard with a = 0.0) |
| 36 | KILLGTs | discard if a > 0 (unverified) |
| 37 | KILLGTEs | discard if a >= 0 (unverified) |
| 38 | KILLNEs | discard if a != 0 (Mesa: discard_if) |
| 39 | KILLONEs | discard if a == 1 (unverified) |
| 40 | SQRT_IEEE | sqrt(a) |
| 42 | MUL_CONST_0 | a * constant operand (unverified) |
| 43 | MUL_CONST_1 | see MUL_CONST_0 |
| 44 | ADD_CONST_0 | a + constant operand (unverified) |
| 45 | ADD_CONST_1 | see ADD_CONST_0 |
| 46 | SUB_CONST_0 | a - constant operand (unverified) |
| 47 | SUB_CONST_1 | see SUB_CONST_0 |
| 48 | SIN | sin(a), radians |
| 49 | COS | cos(a), radians |
| 50 | RETAIN_PREV | result = previous scalar result |
| 63 | SCALAR_NONE | no scalar operation |

## Fetch opcodes and enumerations

| Opcode | Name | Operation |
|---|---|---|
| 0 | VTX_FETCH | Read a vertex attribute through a vertex fetch constant |
| 1 | TEX_FETCH | Sample a texture through a texture fetch constant |
| 16 | TEX_GET_BORDER_COLOR_FRAC | Texture helper (unverified, not emitted by Mesa) |
| 17 | TEX_GET_COMP_TEX_LOD | Texture helper (unverified, not emitted by Mesa) |
| 18 | TEX_GET_GRADIENTS | Texture helper (unverified, not emitted by Mesa) |
| 19 | TEX_GET_WEIGHTS | Texture helper (unverified, not emitted by Mesa) |
| 24 | TEX_SET_TEX_LOD | Set the LOD used by the next TEX_FETCH with use_reg_lod (Mesa emits it right before a fetch with explicit LOD or bias) |
| 25 | TEX_SET_GRADIENTS_H | Texture helper (unverified, not emitted by Mesa) |
| 26 | TEX_SET_GRADIENTS_V | Texture helper (unverified, not emitted by Mesa) |
| 27 | TEX_RESERVED_4 | Texture helper (unverified, not emitted by Mesa) |

### Fetch filter (mag/min/mip/vol filters)

| Value | Name |
|---|---|
| 0 | TEX_FILTER_POINT |
| 1 | TEX_FILTER_LINEAR |
| 2 | TEX_FILTER_BASEMAP |
| 3 | TEX_FILTER_USE_FETCH_CONST |

### Anisotropic filter

| Value | Name |
|---|---|
| 0 | ANISO_FILTER_DISABLED |
| 1 | ANISO_FILTER_MAX_1_1 |
| 2 | ANISO_FILTER_MAX_2_1 |
| 3 | ANISO_FILTER_MAX_4_1 |
| 4 | ANISO_FILTER_MAX_8_1 |
| 5 | ANISO_FILTER_MAX_16_1 |
| 7 | ANISO_FILTER_USE_FETCH_CONST |

### Arbitrary filter

| Value | Name |
|---|---|
| 0 | ARBITRARY_FILTER_2X4_SYM |
| 1 | ARBITRARY_FILTER_2X4_ASYM |
| 2 | ARBITRARY_FILTER_4X2_SYM |
| 3 | ARBITRARY_FILTER_4X2_ASYM |
| 4 | ARBITRARY_FILTER_4X4_SYM |
| 5 | ARBITRARY_FILTER_4X4_ASYM |
| 7 | ARBITRARY_FILTER_USE_FETCH_CONST |

### Sample location

| Value | Name |
|---|---|
| 0 | SAMPLE_CENTROID |
| 1 | SAMPLE_CENTER |

### Dimension

| Value | Name |
|---|---|
| 0 | DIMENSION_1D |
| 1 | DIMENSION_2D |
| 2 | DIMENSION_3D |
| 3 | DIMENSION_CUBE |
