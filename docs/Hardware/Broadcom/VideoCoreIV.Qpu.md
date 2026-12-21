# Broadcom VideoCore IV (V3D 2.x): QPU instruction encoding

Companion to [VideoCoreIV.md](VideoCoreIV.md). Generated from Mesa `src/gallium/drivers/vc4/vc4_qpu_defines.h` and the mnemonic
tables in `vc4_qpu_disasm.c` (the Linux copy `drivers/gpu/drm/vc4/vc4_qpu_defines.h` has the same values). Each QPU
instruction is one little-endian 64-bit word. The semantics, restrictions and calling conventions are in the main document,
section 11.

## Bit fields

| Field | Bits | Width | Used in |
|-------|------|------:|---------|
| `QPU_SIG` | 63:60 | 4 | all |
| `QPU_UNPACK` | 59:57 | 3 | ALU, small-imm |
| `QPU_LOAD_IMM_MODE` | 59:57 | 3 | load-immediate (same bits as UNPACK) |
| `QPU_PM` | 56 | 1 | ALU (pack/unpack select) |
| `QPU_PACK` | 55:52 | 4 | ALU, load-imm |
| `QPU_BRANCH_COND` | 55:52 | 4 | branch (same bits as PACK + PM) |
| `QPU_COND_ADD` | 51:49 | 3 | ALU, load-imm |
| `QPU_BRANCH_REL` | 51 | 1 | branch (PC-relative) |
| `QPU_BRANCH_REG` | 50 | 1 | branch (add regfile A value) |
| `QPU_BRANCH_RADDR_A` | 49:45 | 5 | branch |
| `QPU_COND_MUL` | 48:46 | 3 | ALU, load-imm |
| `QPU_SF` | 45 | 1 | ALU (set flags) |
| `QPU_WS` | 44 | 1 | ALU, load-imm (write swap) |
| `QPU_WADDR_ADD` | 43:38 | 6 | all |
| `QPU_WADDR_MUL` | 37:32 | 6 | all |
| `QPU_OP_MUL` | 31:29 | 3 | ALU |
| `QPU_LOAD_IMM` | 31:0 | 32 | load-immediate |
| `QPU_BRANCH_TARGET` | 31:0 | 32 | branch |
| `QPU_OP_ADD` | 28:24 | 5 | ALU |
| `QPU_RADDR_A` | 23:18 | 6 | ALU |
| `QPU_RADDR_B` | 17:12 | 6 | ALU |
| `QPU_SMALL_IMM` | 17:12 | 6 | ALU with sig=small immediate (same bits as RADDR_B) |
| `QPU_ADD_A` | 11:9 | 3 | ALU |
| `QPU_ADD_B` | 8:6 | 3 | ALU |
| `QPU_MUL_A` | 5:3 | 3 | ALU |
| `QPU_MUL_B` | 2:0 | 3 | ALU |

## Signals (bits 63:60)

| Value | Name | Mnemonic |
|------:|------|----------|
| 0 | `QPU_SIG_SW_BREAKPOINT` | sig_brk |
| 1 | `QPU_SIG_NONE` |  |
| 2 | `QPU_SIG_THREAD_SWITCH` | sig_switch |
| 3 | `QPU_SIG_PROG_END` | sig_end |
| 4 | `QPU_SIG_WAIT_FOR_SCOREBOARD` | sig_wait_score |
| 5 | `QPU_SIG_SCOREBOARD_UNLOCK` | sig_unlock_score |
| 6 | `QPU_SIG_LAST_THREAD_SWITCH` | sig_thread_switch |
| 7 | `QPU_SIG_COVERAGE_LOAD` | sig_coverage_load |
| 8 | `QPU_SIG_COLOR_LOAD` | sig_color_load |
| 9 | `QPU_SIG_COLOR_LOAD_END` | sig_color_load_end |
| 10 | `QPU_SIG_LOAD_TMU0` | load_tmu0 |
| 11 | `QPU_SIG_LOAD_TMU1` | load_tmu1 |
| 12 | `QPU_SIG_ALPHA_MASK_LOAD` | sig_alpha_mask_load |
| 13 | `QPU_SIG_SMALL_IMM` | sig_small_imm |
| 14 | `QPU_SIG_LOAD_IMM` | sig_load_imm |
| 15 | `QPU_SIG_BRANCH` | sig_branch |

## ADD ALU opcodes (bits 28:24)

Values not listed (9-11, 25-29) are not used by any driver in the sources.

| Value | Name | Mnemonic |
|------:|------|----------|
| 0 | `QPU_A_NOP` | nop |
| 1 | `QPU_A_FADD` | fadd |
| 2 | `QPU_A_FSUB` | fsub |
| 3 | `QPU_A_FMIN` | fmin |
| 4 | `QPU_A_FMAX` | fmax |
| 5 | `QPU_A_FMINABS` | fminabs |
| 6 | `QPU_A_FMAXABS` | fmaxabs |
| 7 | `QPU_A_FTOI` | ftoi |
| 8 | `QPU_A_ITOF` | itof |
| 12 | `QPU_A_ADD` | add |
| 13 | `QPU_A_SUB` | sub |
| 14 | `QPU_A_SHR` | shr |
| 15 | `QPU_A_ASR` | asr |
| 16 | `QPU_A_ROR` | ror |
| 17 | `QPU_A_SHL` | shl |
| 18 | `QPU_A_MIN` | min |
| 19 | `QPU_A_MAX` | max |
| 20 | `QPU_A_AND` | and |
| 21 | `QPU_A_OR` | or |
| 22 | `QPU_A_XOR` | xor |
| 23 | `QPU_A_NOT` | not |
| 24 | `QPU_A_CLZ` | clz |
| 30 | `QPU_A_V8ADDS` | v8adds |
| 31 | `QPU_A_V8SUBS` | v8subs |

## MUL ALU opcodes (bits 31:29)

| Value | Name | Mnemonic |
|------:|------|----------|
| 0 | `QPU_M_NOP` | nop |
| 1 | `QPU_M_FMUL` | fmul |
| 2 | `QPU_M_MUL24` | mul24 |
| 3 | `QPU_M_V8MULD` | v8muld |
| 4 | `QPU_M_V8MIN` | v8min |
| 5 | `QPU_M_V8MAX` | v8max |
| 6 | `QPU_M_V8ADDS` | v8adds |
| 7 | `QPU_M_V8SUBS` | v8subs |

## Input mux values (ADD_A, ADD_B, MUL_A, MUL_B)

Values 0-7 are hardware encodings; `QPU_MUX_SMALL_IMM` (8) is a Mesa-internal marker, not an encoding.

| Value | Name |
|------:|------|
| 0 | `QPU_MUX_R0` |
| 1 | `QPU_MUX_R1` |
| 2 | `QPU_MUX_R2` |
| 3 | `QPU_MUX_R3` |
| 4 | `QPU_MUX_R4` |
| 5 | `QPU_MUX_R5` |
| 6 | `QPU_MUX_A` |
| 7 | `QPU_MUX_B` |
| 8 | `QPU_MUX_SMALL_IMM` |

## Condition codes (COND_ADD, COND_MUL)

| Value | Name | Mnemonic |
|------:|------|----------|
| 0 | `QPU_COND_NEVER` | .never |
| 1 | `QPU_COND_ALWAYS` |  |
| 2 | `QPU_COND_ZS` | .zs |
| 3 | `QPU_COND_ZC` | .zc |
| 4 | `QPU_COND_NS` | .ns |
| 5 | `QPU_COND_NC` | .nc |
| 6 | `QPU_COND_CS` | .cs |
| 7 | `QPU_COND_CC` | .cc |

## Branch conditions (bits 55:52 in a branch)

| Value | Name | Mnemonic |
|------:|------|----------|
| 0 | `QPU_COND_BRANCH_ALL_ZS` | .all_zs |
| 1 | `QPU_COND_BRANCH_ALL_ZC` | .all_zc |
| 2 | `QPU_COND_BRANCH_ANY_ZS` | .any_zs |
| 3 | `QPU_COND_BRANCH_ANY_ZC` | .any_zc |
| 4 | `QPU_COND_BRANCH_ALL_NS` | .all_ns |
| 5 | `QPU_COND_BRANCH_ALL_NC` | .all_nc |
| 6 | `QPU_COND_BRANCH_ANY_NS` | .any_ns |
| 7 | `QPU_COND_BRANCH_ANY_NC` | .any_nc |
| 8 | `QPU_COND_BRANCH_ALL_CS` | .all_cs |
| 9 | `QPU_COND_BRANCH_ALL_CC` | .all_cc |
| 10 | `QPU_COND_BRANCH_ANY_CS` | .any_cs |
| 11 | `QPU_COND_BRANCH_ANY_CC` | .any_cc |
| 15 | `QPU_COND_BRANCH_ALWAYS` |  |

## Regfile-A pack (PM = 0)

| Value | Name | Mnemonic |
|------:|------|----------|
| 0 | `QPU_PACK_A_NOP` |  |
| 1 | `QPU_PACK_A_16A` | .16a |
| 2 | `QPU_PACK_A_16B` | .16b |
| 3 | `QPU_PACK_A_8888` | .8888 |
| 4 | `QPU_PACK_A_8A` | .8a |
| 5 | `QPU_PACK_A_8B` | .8b |
| 6 | `QPU_PACK_A_8C` | .8c |
| 7 | `QPU_PACK_A_8D` | .8d |
| 8 | `QPU_PACK_A_32_SAT` | .sat |
| 9 | `QPU_PACK_A_16A_SAT` | .16a.sat |
| 10 | `QPU_PACK_A_16B_SAT` | .16b.sat |
| 11 | `QPU_PACK_A_8888_SAT` | .8888.sat |
| 12 | `QPU_PACK_A_8A_SAT` | .8a.sat |
| 13 | `QPU_PACK_A_8B_SAT` | .8b.sat |
| 14 | `QPU_PACK_A_8C_SAT` | .8c.sat |
| 15 | `QPU_PACK_A_8D_SAT` | .8d.sat |

## MUL pack (PM = 1)

| Value | Name | Mnemonic |
|------:|------|----------|
| 0 | `QPU_PACK_MUL_NOP` |  |
| 3 | `QPU_PACK_MUL_8888` | .8888 |
| 4 | `QPU_PACK_MUL_8A` | .8a |
| 5 | `QPU_PACK_MUL_8B` | .8b |
| 6 | `QPU_PACK_MUL_8C` | .8c |
| 7 | `QPU_PACK_MUL_8D` | .8d |

## Unpack (regfile A when PM = 0, r4 when PM = 1)

| Value | Name | Mnemonic |
|------:|------|----------|
| 0 | `QPU_UNPACK_NOP` |  |
| 1 | `QPU_UNPACK_16A` | .16a |
| 2 | `QPU_UNPACK_16B` | .16b |
| 3 | `QPU_UNPACK_8D_REP` | .8d_rep |
| 4 | `QPU_UNPACK_8A` | .8a |
| 5 | `QPU_UNPACK_8B` | .8b |
| 6 | `QPU_UNPACK_8C` | .8c |
| 7 | `QPU_UNPACK_8D` | .8d |

## Read addresses (RADDR_A, RADDR_B)

0-31 select a physical register of regfile A (RADDR_A) or B (RADDR_B). 32-63 are I/O locations; the name can differ by file.

| Address | Regfile A | Regfile B | Header name |
|--------:|-----------|-----------|-------------|
| 32 | uni | uni | `QPU_R_UNIF` |
| 35 | vary | vary | `QPU_R_VARY` |
| 38 | elem | qpu | `QPU_R_ELEM_QPU` |
| 39 | nop | nop | `QPU_R_NOP` |
| 41 | x_pix | y_pix | `QPU_R_XY_PIXEL_COORD` |
| 42 | ms_flags | rev_flag | `QPU_R_MS_REV_FLAGS` |
| 48 | vpm_read | vpm_read | `QPU_R_VPM` |
| 49 | vpm_ld_busy | vpm_st_busy | `QPU_R_VPM_LD_BUSY` |
| 50 | vpm_ld_wait | vpm_st_wait | `QPU_R_VPM_LD_WAIT` |
| 51 | mutex_acq | mutex_acq | `QPU_R_MUTEX_ACQUIRE` |
| 15 | rf15 (fragment W payload) | rf15 (fragment Z payload) | `QPU_R_FRAG_PAYLOAD_ZW` |

## Write addresses (WADDR_ADD, WADDR_MUL)

0-31 write a physical register; the ADD result goes to regfile A and the MUL result to regfile B, swapped when WS (bit 44) is
set. 32-63 are I/O locations; a few differ between the A and B side.

| Address | A-side mnemonic | B-side mnemonic | Header name |
|--------:|-----------------|-----------------|-------------|
| 32 | r0 | r0 | `QPU_W_ACC0` |
| 33 | r1 | r1 | `QPU_W_ACC1` |
| 34 | r2 | r2 | `QPU_W_ACC2` |
| 35 | r3 | r3 | `QPU_W_ACC3` |
| 36 | tmu_noswap | tmu_noswap | `QPU_W_TMU_NOSWAP` |
| 37 | r5 | r5 | `QPU_W_ACC5` |
| 38 | host_int | host_int | `QPU_W_HOST_INT` |
| 39 | nop | nop | `QPU_W_NOP` |
| 40 | uniforms_addr | uniforms_addr | `QPU_W_UNIFORMS_ADDRESS` |
| 41 | quad_x | quad_y | `QPU_W_QUAD_XY` |
| 42 | ms_flags | ms_flags | `QPU_W_MS_FLAGS`, `QPU_W_REV_FLAG` |
| 43 | tlb_stencil_setup | tlb_stencil_setup | `QPU_W_TLB_STENCIL_SETUP` |
| 44 | tlb_z | tlb_z | `QPU_W_TLB_Z` |
| 45 | tlb_color_ms | tlb_color_ms | `QPU_W_TLB_COLOR_MS` |
| 46 | tlb_color_all | tlb_color_all | `QPU_W_TLB_COLOR_ALL` |
| 47 |  |  | `QPU_W_TLB_ALPHA_MASK` |
| 48 | vpm | vpm | `QPU_W_VPM` |
| 49 | vr_setup | vw_setup | `QPU_W_VPMVCD_SETUP` |
| 50 | vr_addr | vw_addr | `QPU_W_VPM_ADDR` |
| 51 | mutex_release | mutex_release | `QPU_W_MUTEX_RELEASE` |
| 52 | sfu_recip | sfu_recip | `QPU_W_SFU_RECIP` |
| 53 | sfu_recipsqrt | sfu_recipsqrt | `QPU_W_SFU_RECIPSQRT` |
| 54 | sfu_exp | sfu_exp | `QPU_W_SFU_EXP` |
| 55 | sfu_log | sfu_log | `QPU_W_SFU_LOG` |
| 56 | tmu0_s | tmu0_s | `QPU_W_TMU0_S` |
| 57 | tmu0_t | tmu0_t | `QPU_W_TMU0_T` |
| 58 | tmu0_r | tmu0_r | `QPU_W_TMU0_R` |
| 59 | tmu0_b | tmu0_b | `QPU_W_TMU0_B` |
| 60 | tmu1_s | tmu1_s | `QPU_W_TMU1_S` |
| 61 | tmu1_t | tmu1_t | `QPU_W_TMU1_T` |
| 62 | tmu1_r | tmu1_r | `QPU_W_TMU1_R` |
| 63 | tmu1_b | tmu1_b | `QPU_W_TMU1_B` |

## Small immediates (RADDR_B field when SIG = 13)

| Encoding | Value |
|---------:|-------|
| 0-15 | integer 0..15 |
| 16-31 | integer -16..-1 (encoding - 32) |
| 32 | float 1.0 (0x3f800000) |
| 33 | float 2.0 (0x40000000) |
| 34 | float 4.0 (0x40800000) |
| 35 | float 8.0 (0x41000000) |
| 36 | float 16.0 (0x41800000) |
| 37 | float 32.0 (0x42000000) |
| 38 | float 64.0 (0x42800000) |
| 39 | float 128.0 (0x43000000) |
| 40 | float 1/256 (0x3b800000) |
| 41 | float 1/128 (0x3c000000) |
| 42 | float 1/64 (0x3c800000) |
| 43 | float 1/32 (0x3d000000) |
| 44 | float 1/16 (0x3d800000) |
| 45 | float 1/8 (0x3e000000) |
| 46 | float 1/4 (0x3e800000) |
| 47 | float 1/2 (0x3f000000) |
| 48 | MUL vector rotate by r5 (inputs must be r0-r3) |
| 49-63 | MUL vector rotate by (encoding - 48) elements, 1..15 |

## Load-immediate modes (bits 59:57 when SIG = 14)

| Value | Mode |
|------:|------|
| 0 | `U32`: 32-bit immediate written to every element |
| 1 | `I2`: per-element signed 2-bit values (unverified layout) |
| 3 | `U2`: per-element unsigned 2-bit values (unverified layout) |

