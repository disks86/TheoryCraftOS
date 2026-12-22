# Adreno A2xx shader instruction set (ir2) (generated)

Companion to [AdrenoA2xx.md](AdrenoA2xx.md). Bit positions are computed from the packed bit-field structures in Mesa
`src/freedreno/ir2/instr-a2xx.h` (fields are allocated from bit 0 upward with no padding, GCC packed little-endian layout);
operand counts are those the Mesa disassembler (`src/freedreno/ir2/disasm-a2xx.c`) prints. Mesa commit 3a97c266.
The encoding is shared with the AMD Xenos/R400-family shader core of the Xbox 360; it is unrelated to the ir3 ISA of
A3xx and later ([Ir3ShaderIsa.md](Ir3ShaderIsa.md)). Operation semantics for opcodes that no open A2xx driver emits come
from Xenia (`github.com/xenia-project/xenia` commit 95a5c3ee, `src/xenia/gpu/ucode.h`, `shader_interpreter.cc`,
`xenos.h`), which documents the Xenos ISA from the XNA shader tools and documentation, the R400 sequencer and ALU
exhibits of IPR2015-00325 and its own tests; those rows are marked "(Xenos)". They agree with every opcode Mesa does
emit; they have not been run on A2xx hardware for this document (main document, Open gaps). Where Xenia and Mesa
disagree on a field, both are given.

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

Xenia/Xenos differences and additions: the address is 12 bits (11:0, Mesa's address plus reserved0), which the
1536-instruction A225 store needs. For EXEC/EXEC_END and COND_PRED_EXEC*, bits 41:34 are not a boolean address: bit 41 is
`is_predicate_clean` (the CF unit need not wait for a predicate update; the compiler clears it when the exec's own
instructions change the predicate) and bits 40:34 are unused; for COND_EXEC*, COND_EXEC_PRED_CLEAN* the boolean address
is bits 41:34 as above. `serialize` holds per slot: bit 0 = fetch (1) or ALU (0), bit 1 = wait for earlier results. `vc`
(6 bits) is believed to be a vertex-cache control; Mesa writes 0.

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

Xenia/Xenos: address is 13 bits (12:0, a CF instruction index); LOOP_START has `is_repeat` at bit 13 (keep the current aL
instead of resetting it); LOOP_END has `is_predicated_break` at bit 21 and `condition` at bit 42.

### CF COND_CALL / RETURN / COND_JMP

Total 48 bits.

Xenia/Xenos: address is 13 bits (12:0); `force_call` is "unconditional" and `predicated_jmp` is "predicated" (also for
COND_CALL); `direction` exists only in COND_JMP.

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

Xenia/Xenos: size is 3 bits (2:0), the number of export vectors minus 1 for positions and parameters; for memory
exports it is not used by any known program (Mesa writes 0, and Xenos shaders allocate one memory export per
eA/eM group). Bit 40 is "unserialized" (the ALLOC does not wait for earlier exports); bit 43 has no known use.

### ALU instruction

Total 96 bits; each srcN_reg byte is either a register (bits 5:0 register, bit 6 relative: add the loop index aL to the
register number (Xenia/Xenos; Mesa calls it select and never sets it), bit 7 absolute value) or, when srcN_sel = 0, an
8-bit constant index relative to the stage's constant base.

| Field | Bits (whole instruction) | Word | Bits in word |
|---|---|---|---|
| vector_dest | 5:0 | 0 | 5:0 |
| vector_dest_rel | 6 | 0 | 6 |
| low_precision_16b_fp (Mesa) / abs_constants (Xenia) | 7 | 0 | 7 |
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

ALU field semantics (Xenia/Xenos unless stated):

- `pred_select`: bit 60 = predicated, bit 59 = the predicate value required (so 2 = execute if false, 3 = if true, as
  Mesa uses it). The previous-scalar-result register (`ps`, used by the `*_PREV` ops) is not updated when an
  instruction is skipped by predication.
- Bit 7: Mesa's database calls it `low_precision_16b_fp`; Xenia calls it `abs_constants` and applies an absolute value to
  every constant operand of the instruction. Mesa never sets it; the A2xx meaning is a hardware test.
- Constant addressing: `const_0_rel_abs` gives the relative flag of the first constant operand and `const_1_rel_abs` of the
  second (the third constant, if all three operands are constants, shares the second's flag; the scalar constant operand
  of the `*_CONST_*` ops uses `const_0_rel_abs` when no vector operand is a constant, else `const_1_rel_abs`). A relative
  constant adds aL (the loop index), or a0 (the address register set by MOVA/MAXA) when `relative_addr` (bit 61) is set.
  Indices are relative to the stage's constant base, and reads past the stage's size return 0. Mesa uses bit 61
  differently: on the A20x binning eA export it sets bit 61 alone and addresses absolute constants (main document,
  Section 11); the general A2xx rule is a hardware test.
- `vector_dest_rel`/`scalar_dest_rel`: add aL to the destination register (not for exports).
- Exports (`export_data` = 1): both operations write to export `vector_dest`. Per component: vector mask 1 and scalar mask 0
  = vector result; vector 0, scalar 1 = scalar result; both 1 = the constant 1.0; both 0 = unchanged, or the constant 0.0
  if `scalar_dest_rel` is set (every component must then be written).
- Export numbers: vertex shaders 0-15 = interpolators, 62 = position, 63 = (point size, edge flag, kill flag); pixel
  shaders 0-3 = colours, 61 = depth; both stages 32 = eA (memory export address), 33-37 = eM0-eM4 (memory export data).
- Scalar operands come from src3: operand a = component ((3 + bits 7:6 of src3_swiz) & 3), i.e. the swizzle's W channel;
  operand b = component ((0 + bits 1:0) & 3), the X channel. One-operand ops use a. (Mesa writes the swizzle so that both
  give the wanted components.)
- `*_CONST_*` ops (42-47): operand a = the constant named by src3 (W channel of its swizzle); operand b = X component of
  the temporary register whose number is built from bit 0 of the scalar opcode, `src3_sel` (bit 1) and src3_swiz bits 5:2
  (bits 5:2 of the number). Negate and abs apply to both.
- Arithmetic follows Direct3D 9 rules: 0 x anything (including infinity and NaN) = +0 in MUL, MULADD and the dot
  products; MULADD is not fused (a separate multiply and add).
- Clamp bits saturate the result to [0, 1].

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

Vertex fetch fields per Xenia/Xenos, with the differences from Mesa's use:

- reserved0 (29:27) = prefetch count minus 1; Mesa writes 3 for the program's first vertex fetch and 2 for the others.
- reserved1 (47) = index rounding: 1 rounds the floating-point index to nearest, 0 floors it.
- reserved3 (62) = "mini fetch": reuse the address of the previous full fetch. Mesa sets it on every fetch but the first,
  even across different fetch constants, and that works on A2xx; so either A2xx ignores the bit or it means something
  else (hardware test).
- The fetch constant number is const_index x 3 + const_index_sel (0-95), the 2-dword vertex constant inside the 6-dword
  slot.
- src_swiz (2 bits) selects the source component that holds the index.
- stride and offset: Xenia gives them in dwords, offset as a signed 23-bit field (94:72). Mesa writes bytes into an 8-bit
  stride and a 22-bit offset, and that is what A2xx hardware accepts in Mesa's use; treat the units as bytes on A2xx.
- exp_adjust_all is signed (-32 to 31): the fetched value is multiplied by 2^exp_adjust. signed_rf_mode_all selects how a
  signed normalised value maps to [-1, 1].

## CF opcodes

| Opcode | Name | Operation |
|---|---|---|
| 0 | NOP | No operation (used to pad the CF program to an even count). |
| 1 | EXEC | Run `count` (0-6) ALU/fetch slots starting at `address`; `serialize` gives two bits per slot (bit 0 = fetch, bit 1 = wait for previous results). |
| 2 | EXEC_END | As EXEC, then end the program. |
| 3 | COND_EXEC | EXEC if boolean constant `bool_addr` equals `condition`. Boolean n is bit (n & 31) of dword n >> 5 of the boolean constants. |
| 4 | COND_EXEC_END | COND_EXEC; the program ends only if the condition held (Xenos: the end is conditional too). |
| 5 | COND_PRED_EXEC | EXEC if the predicate register equals `condition` (Xenos compilers also predicate the instructions inside). |
| 6 | COND_PRED_EXEC_END | COND_PRED_EXEC; ends only if the condition held for at least one invocation (Xenos). |
| 7 | LOOP_START | Start a loop with loop constant `loop_id` (Xenos): unless `is_repeat`, push the loop state and reset the iteration counter to 0 and aL to the constant's start; if the counter is already >= the count, jump to `address` (the CF index after the matching LOOP_END). Loops nest up to 4 deep. |
| 8 | LOOP_END | (Xenos) Increment the iteration counter and set aL = counter x step + start; if the counter is below the count and the loop is not being broken (with `is_predicated_break`, break when the predicate equals `condition` for every invocation), jump to `address` (the first CF instruction of the body); otherwise pop the loop state. |
| 9 | COND_CALL | (Xenos) Push the return address (depth up to 4) and jump to CF index `address` if: `force_call` (unconditional) is set; else if `predicated_jmp` is set, the predicate equals `condition`; else boolean constant `bool_addr` equals `condition`. |
| 10 | RETURN | Return to the address pushed by the last COND_CALL; no operation outside a call (Xenos). |
| 11 | COND_JMP | Jump to CF index `address` (counted in 48-bit CF instructions from the program start). The condition is evaluated as for COND_CALL (Xenos): `force_call` = unconditional, else `predicated_jmp` = compare the predicate with `condition`, else compare boolean `bool_addr` with `condition`. Mesa always sets `predicated_jmp` = 1 and `condition` = the predicate value that takes the jump, sets `force_call` = 1 when the jump is unconditional, and sets `direction` = 1 when the target block comes after the current one, else 0 (a hint; Xenia does not use it). Mesa implements loops and breaks this way rather than with LOOP_START/LOOP_END. |
| 12 | ALLOC | Placed directly before the EXEC that holds the exports. Reserves export space: buffer_select 1 = position (size = vectors - 1: 1 when the shader also writes point size, else 0), 2 = parameters (VS: size = number of fragment-shader inputs - 1) or pixel colours (PS: size 0), 3 = memory export (size 0 in Mesa and in Xenos shaders; a new ALLOC before each eA/eM group). A new ALLOC is emitted whenever the export buffer changes. An ALLOC also ends the current memory export: the eA address is not kept across it (Xenos). |
| 13 | COND_EXEC_PRED_CLEAN | (Xenos) COND_EXEC on boolean `bool_addr`, with the predicate-clean property set (the CF unit does not wait for a predicate update). It is not a predicate-based exec despite the name. |
| 14 | COND_EXEC_PRED_CLEAN_END | As above; ends the program only if the condition held. |
| 15 | MARK_VS_FETCH_DONE | (Xenos) A hint that the vertex shader issues no more vertex fetches, so their resources can be released; no other effect. |

Loop constants (one dword each, 32 of them at 0x4908): count [7:0], start [15:8], step [23:16] signed; aL = iteration x
step + start, range about -256..256 (Xenos). Boolean constants: 256 bits in 8 dwords at 0x4900.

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
| 2 | MAXv | 2 | d = (a >= b) ? a : b per component; with a = b it is a move |
| 3 | MINv | 2 | d = (a < b) ? a : b per component |
| 4 | SETEv | 2 | d = (a == b) ? 1.0 : 0.0 |
| 5 | SETGTv | 2 | d = (a > b) ? 1.0 : 0.0 |
| 6 | SETGTEv | 2 | d = (a >= b) ? 1.0 : 0.0 |
| 7 | SETNEv | 2 | d = (a != b) ? 1.0 : 0.0 |
| 8 | FRACv | 1 | d = a - floor(a) |
| 9 | TRUNCv | 1 | d = trunc(a) (toward zero) |
| 10 | FLOORv | 1 | d = floor(a) |
| 11 | MULADDv | 3 | d = a * b + c, not fused (operand order in the encoding: src1 = a, src2 = b, src3 = c) |
| 12 | CNDEv | 3 | d = (a == 0) ? b : c, per component |
| 13 | CNDGTEv | 3 | d = (a >= 0) ? b : c |
| 14 | CNDGTv | 3 | d = (a > 0) ? b : c |
| 15 | DOT4v | 2 | d.xyzw = dot(a.xyzw, b.xyzw) |
| 16 | DOT3v | 2 | d.xyzw = dot(a.xyz, b.xyz) |
| 17 | DOT2ADDv | 3 | d = a.x*b.x + a.y*b.y + c.x |
| 18 | CUBEv | 2 | Cube-map face selection (Xenos), with src1 = coord.zzxy and src2 = coord.yxzz: for the major axis z (\|z\| >= \|x\| and \|z\| >= \|y\|): t = -y, s = (z < 0 ? -x : x), m = 2z, face = (z < 0 ? 5 : 4); else for y (\|y\| >= \|x\|): t = (y < 0 ? -z : z), s = x, m = 2y, face = (y < 0 ? 3 : 2); else: t = -y, s = (x < 0 ? z : -z), m = 2x, face = (x < 0 ? 1 : 0). d = (t, s, m, face). Then r.xy = r.xy x (1 / \|r.z\|) + 1.5 and fetch with r.yxw (Xenos) or r.xyw (Mesa's ordering of its own result); faces follow the Direct3D order +X, -X, +Y, -Y, +Z, -Z |
| 19 | MAX4v | 1 | d.xyzw = the largest of a.x, a.y, a.z, a.w (Xenos; ties and the > versus >= comparison are not settled) |
| 20 | PRED_SETE_PUSHv | 2 | (Xenos) p0 = (a.w == 0 and b.w == 0); d.xyzw = (a.x == 0 and b.x == 0) ? 0 : a.x + 1. a is the predicate nesting counter, b the condition. |
| 21 | PRED_SETNE_PUSHv | 2 | As 20 with b != 0; Mesa opens a nested if with src1 = the enclosing counter, src2 = the condition |
| 22 | PRED_SETGT_PUSHv | 2 | As 20 with b > 0 |
| 23 | PRED_SETGTE_PUSHv | 2 | As 20 with b >= 0 |
| 24 | KILLEv | 2 | (Xenos) If a == b in any component: d = 1.0 and discard the pixel; else d = 0.0 |
| 25 | KILLGTv | 2 | As 24 with a > b |
| 26 | KILLGTEv | 2 | As 24 with a >= b |
| 27 | KILLNEv | 2 | As 24 with a != b |
| 28 | DSTv | 2 | (Xenos) d = (1, a.y * b.y, a.z, b.w), the Direct3D distance vector |
| 29 | MOVAv | 1 | (Xenos name MAXA, which takes two operands) a0 = clamp(floor(a.w + 0.5), -256, 255) as an integer, and d = MAXv(a, b); with a = b, as Mesa's one-operand form implies, d = a |
| 31 | VECTOR_NONE | - | No vector operation (write mask must be 0) |

## ALU scalar opcodes

The scalar op reads src3 only. Operand a is the component that src3's swizzle gives for the W channel and operand b the
one it gives for the X channel (Xenia/Xenos, from the R400 ALU description; Mesa writes the swizzle so that both channels
hold the wanted components, which works under that rule). The result goes to every component enabled in
`scalar_write_mask` of `scalar_dest`. `*_PREV` ops use the previous scalar result `ps` as the second operand. Semantics of
the rows marked (Xenos) are from Xenia; p0 is the predicate bit.

| Opcode | Name | Operation |
|---|---|---|
| 0 | ADDs | a + b |
| 1 | ADD_PREVs | a + prev |
| 2 | MULs | a * b |
| 3 | MUL_PREVs | a * prev |
| 4 | MUL_PREV2s | (Xenos) LIT helper: -FLT_MAX if ps == -FLT_MAX, ps or b is not finite, or b <= 0; else a * ps |
| 5 | MAXs | max(a, b) |
| 6 | MINs | min(a, b) |
| 7 | SETEs | a == 0 ? 1 : 0 |
| 8 | SETGTs | a > 0 ? 1 : 0 |
| 9 | SETGTEs | a >= 0 ? 1 : 0 |
| 10 | SETNEs | a != 0 ? 1 : 0 |
| 11 | FRACs | fract(a) |
| 12 | TRUNCs | trunc(a) |
| 13 | FLOORs | floor(a) |
| 14 | EXP_IEEE | 2^a (exactly 1 for a = 0) |
| 15 | LOG_CLAMP | (Xenos) log2(a), exactly 0 for a = 1; -infinity becomes -FLT_MAX |
| 16 | LOG_IEEE | log2(a), exactly 0 for a = 1 |
| 17 | RECIP_CLAMP | (Xenos) 1/a, exactly 1 for a = 1; +-infinity becomes +-FLT_MAX |
| 18 | RECIP_FF | (Xenos) 1/a, exactly 1 for a = 1; +-infinity becomes +-0 (fixed-function pipeline rule) |
| 19 | RECIP_IEEE | 1/a, exactly 1 for a = 1 |
| 20 | RECIPSQ_CLAMP | (Xenos) 1/sqrt(a), exactly 1 for a = 1; +-infinity becomes +-FLT_MAX |
| 21 | RECIPSQ_FF | (Xenos) 1/sqrt(a), exactly 1 for a = 1; +-infinity becomes +-0 |
| 22 | RECIPSQ_IEEE | 1/sqrt(a), exactly 1 for a = 1 |
| 23 | MOVAs | (Xenos name MAXAs) a0 = clamp(floor(a + 0.5), -256, 255); result = (a >= b) ? a : b (with the swizzle giving b = a it is a plain move) |
| 24 | MOVA_FLOORs | (Xenos name MAXASFs) a0 = clamp(floor(a), -256, 255); result = (a >= b) ? a : b |
| 25 | SUBs | a - b |
| 26 | SUB_PREVs | a - prev |
| 27 | PRED_SETEs | If a == 0: p0 = 1, result 0; else p0 = 0, result 1 (Xenos; the result is the nesting counter for later PUSH/POP) |
| 28 | PRED_SETNEs | As 27 with a != 0; Mesa uses it to open an if |
| 29 | PRED_SETGTs | As 27 with a > 0 |
| 30 | PRED_SETGTEs | As 27 with a >= 0 |
| 31 | PRED_SET_INVs | (Xenos) If a == 1: p0 = 1, result 0; else p0 = 0 and result = (a == 0 ? 1 : a). Mesa uses it for else |
| 32 | PRED_SET_POPs | (Xenos) If a - 1 <= 0: p0 = 1, result 0; else p0 = 0, result a - 1. Mesa uses it after a nested if |
| 33 | PRED_SET_CLRs | (Xenos) p0 = 0, result = FLT_MAX; no operand |
| 34 | PRED_SET_RESTOREs | (Xenos) If a == 0: p0 = 1, result 0; else p0 = 0, result a |
| 35 | KILLEs | If a == 0: result 1 and discard the pixel; else result 0 (Mesa: unconditional discard with a = 0.0) |
| 36 | KILLGTs | As 35 with a > 0 (Xenos) |
| 37 | KILLGTEs | As 35 with a >= 0 (Xenos) |
| 38 | KILLNEs | As 35 with a != 0 (Mesa: discard_if) |
| 39 | KILLONEs | As 35 with a == 1 (Xenos) |
| 40 | SQRT_IEEE | sqrt(a) |
| 42 | MUL_CONST_0 | (Xenos) constant * register: operand a from the constant, b from a temporary register (operand rules above); opcode bit 0 is bit 0 of the register number |
| 43 | MUL_CONST_1 | as 42, odd register numbers |
| 44 | ADD_CONST_0 | (Xenos) constant + register, as 42 |
| 45 | ADD_CONST_1 | as 44, odd register numbers |
| 46 | SUB_CONST_0 | (Xenos) constant - register, as 42 |
| 47 | SUB_CONST_1 | as 46, odd register numbers |
| 48 | SIN | sin(a), radians |
| 49 | COS | cos(a), radians |
| 50 | RETAIN_PREV | result = previous scalar result |
| 63 | SCALAR_NONE | no scalar operation |

## Fetch opcodes and enumerations

| Opcode | Name | Operation |
|---|---|---|
| 0 | VTX_FETCH | Read a vertex attribute through a vertex fetch constant |
| 1 | TEX_FETCH | Sample a texture through a texture fetch constant |
| 16 | TEX_GET_BORDER_COLOR_FRAC | (Xenos) Write to dst.x the fraction of the border colour that a fetch with the same parameters at these coordinates would blend in |
| 17 | TEX_GET_COMP_TEX_LOD | (Xenos) Write to dst.x the LOD the hardware computes for the quad at these coordinates; pixel shaders only |
| 18 | TEX_GET_GRADIENTS | (Xenos) From a 2-component source: dst.x, dst.z = d/dx of source.x, source.y; dst.y, dst.w = d/dy of them (per quad) |
| 19 | TEX_GET_WEIGHTS | (Xenos) Write the filter weights a fetch would use: x horizontal, y vertical, z depth, w mip interpolation factor |
| 24 | TEX_SET_TEX_LOD | Set the LOD (1-component source) used by the next TEX_FETCH with use_reg_lod (Mesa emits it right before a fetch with explicit LOD or bias) |
| 25 | TEX_SET_GRADIENTS_H | (Xenos) Set the horizontal gradients (3-component source) used by fetches with use_reg_gradients |
| 26 | TEX_SET_GRADIENTS_V | (Xenos) Set the vertical gradients (3-component source) |
| 27 | TEX_RESERVED_4 | Not defined by any source |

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
