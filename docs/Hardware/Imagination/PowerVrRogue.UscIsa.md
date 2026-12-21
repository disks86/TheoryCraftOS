# PowerVR Rogue: USC instruction encoding (as emitted by Mesa's pco compiler)

Companion to [PowerVrRogue.md](PowerVrRogue.md). Generated statically from Mesa `src/imagination/pco/pco_isa.py`
(Mesa 27.0.0-devel, commit 3a97c266). The USC instruction stream is a sequence of *instruction groups*; each group is
a header followed by its parts in the fixed order the main document gives ("USC instruction groups"). Each part is
a variable-length byte string. A **bit set** below names the bit *pieces* a part can contain, as (byte index, bit
range) inside the part; a **field** is built from one or more pieces, the first piece listed holding the most
significant bits. A **variant** (bit struct) is one concrete encoding: the fields it contains (which fixes its
length in bytes) and the fields that have a fixed value in that variant (for example the opcode). A decoder tells
variants apart by the fixed fields and the `ext*` continuation bits, which say whether a further byte follows.

Field types: `uintN` is an N-bit unsigned value; `uint2_pos_inc` stores 1..4 as 0..3; `uint4_pos_wrap` stores
1..16 with 16 encoded as 0; `offset31` stores a 32-bit even offset shifted right by 1; `uint6mul4` stores a
multiple of 4 shifted right by 2. Other `*_pos_inc`, `*_mul*` and similar types are listed with their encoding.

## Value field types

| Type | Bits | Encoding |
|------|-----:|----------|
| bool | 1 | - |
| uint1 | 1 | - |
| uint2 | 2 | - |
| uint3 | 3 | - |
| uint4 | 4 | - |
| uint5 | 5 | - |
| uint6 | 6 | - |
| uint7 | 7 | - |
| uint8 | 8 | - |
| uint11 | 11 | - |
| uint16 | 16 | - |
| uint32 | 32 | - |
| uint2_pos_inc | 2 | decoded value has 3 bits; valid if `x >= 1 && x <= 4`; stored as `x - 1` |
| uint4_pos_wrap | 4 | decoded value has 5 bits; valid if `x >= 1 && x <= 16`; stored as `x % 16` |
| offset31 | 31 | decoded value has 32 bits; valid if `!(x & 0b1)`; stored as `x >> 1` |
| uint6mul4 | 6 | decoded value has 8 bits; valid if `!(x & 0b11)`; stored as `x >> 2` |

## Enumerated field types

| Type | Bits | Values |
|------|-----:|--------|
| op_phase | - | 0=0 'p0', ctrl=0, 1=1 'p1', 2_pck=2 'p2_pck', 2=2 'p2', 2_tst=3 'p2_tst', 2_mov=4 'p2_mov', backend=5 |
| sr | - | pixout0=32, pixout1=33, pixout2=34, pixout3=35, intl0=36, intl1=37, intl2=38, intl3=39, intl4=40, intl5=41, intl6=42, intl7=43, slot7=36, slot6=37, slot5=38, slot4=39, slot3=40, slot2=41, slot1=42, slot0=43, face_orient=44, back_face=44, cluster_num=45, output_part=46, task_id=47, slot_num=48, tile_x_pix=49, tile_y_pix=50, inst_num=51, dm_task_type=52, samp_num=53, tiled_ld_comp0=54, tiled_ld_comp1=55, tiled_ld_comp2=56, tiled_ld_comp3=57, tiled_st_comp0=58, tiled_st_comp1=59, tiled_st_comp2=60, tiled_st_comp3=61, batch_num=62, inst_valid=63, tile_xy=96, x_p=97, x_s=98, y_p=100, y_s=101, wg_id=102, sh_alloc_size=103, global0=104, global1=105, global2=106, global3=107, global4=108, global5=109, global6=110, global7=111, local_addr_inst_num=112, tile_x_p=114, tile_x_s=115, tile_y_p=116, tile_y_s=117, render_tgt_id=118, tiled_ld_comp4=119, tiled_ld_comp5=120, tiled_ld_comp6=121, tiled_ld_comp7=122, tiled_st_comp4=123, tiled_st_comp5=124, tiled_st_comp6=125, tiled_st_comp7=126, gpu_offset=127, timer_80ns=160, pixout4=164, pixout5=165, pixout6=166, pixout7=167 |
| oporg | 3 | p0=0b0, p2=0b1, be=0b10, p0_p1=0b11, p0_p2=0b100, p0_p1_p2=0b101, p0_p2_be=0b110, p0_p1_p2_be=0b111 |
| opcnt (bit set: values OR together) | 3 | p0=0b1, p1=0b10, p2=0b100 |
| cc | 2 | e1_zx=0b0, e1_z1=0b1 'if(p0)', ex_zx=0b10 '(ignorepe)', e1_z0=0b11 'if(!p0)' |
| cc1 (low bits of cc) | 1 | e1_zx=0b0, e1_z1=0b1 'if(p0)', ex_zx=0b10 '(ignorepe)', e1_z0=0b11 'if(!p0)' |
| alutype | 2 | main=0b0, bitwise=0b10, control=0b11 |
| ctrlop | 4 | b=0b0, lapc=0b1, savl=0b10, cnd=0b11, wop=0b100, wdf=0b101, mutex=0b110, nop=0b111, itrsmp=0b1000, sbo=0b1011, ditr=0b1100 |
| is0_sel | 3 | s0=0b0, s3=0b1, s4=0b10, s5=0b11, s1=0b100, s2=0b101 |
| is0_sel2 (low bits of is0_sel) | 2 | s0=0b0, s3=0b1, s4=0b10, s5=0b11, s1=0b100, s2=0b101 |
| regbank | 3 | special=0b0, temp=0b1, vtxin=0b10, coeff=0b11, shared=0b100, coeff_alt=0b101, idx0=0b110, idx1=0b111 |
| idxbank | 3 | temp=0b0, vtxin=0b1, coeff=0b10, shared=0b11, idx=0b101, coeff_alt=0b110, pixout=0b111 |
| regbank2 (low bits of regbank) | 2 | special=0b0, temp=0b1, vtxin=0b10, coeff=0b11, shared=0b100, coeff_alt=0b101, idx0=0b110, idx1=0b111 |
| regbank1 (low bits of regbank) | 1 | special=0b0, temp=0b1, vtxin=0b10, coeff=0b11, shared=0b100, coeff_alt=0b101, idx0=0b110, idx1=0b111 |
| is5_sel | 2 | ft0=0b0, ft1=0b1, ft2=0b10, fte=0b11 |
| is4_sel | 2 | ft0=0b0, ft1=0b1, ft2=0b10, fte=0b11 |
| is3_sel | 2 | ft0=0b0, ft1=0b1, fte=0b11 |
| is2_sel | 1 | ft1=0b0, fte=0b1 |
| is1_sel | 1 | ft0=0b0, fte=0b1 |
| main_op | 3 | fadd=0b0, fadd_lp=0b1, fmul=0b10, fmul_lp=0b11, sngl=0b100, int8_16=0b101, fmad_movc=0b110, int32_64_tst=0b111 |
| sngl_op | 4 | rcp=0b0, rsq=0b1, log=0b10, exp=0b11, f16sop=0b100, logcn=0b101, gamma=0b110, byp=0b111, dsx=0b1000, dsy=0b1001, dsxf=0b1010, dsyf=0b1011, pck=0b1100, red=0b1101, sinc=0b1110, arctanc=0b1111 |
| red_part | 1 | a=0b0, b=0b1 |
| red_type | 1 | sin=0b0, cos=0b1 |
| gamma_op | 1 | cmp=0b0, exp=0b1 |
| upck_elem | 2 | e0=0b0, e1=0b1, e2=0b10, e3=0b11 |
| pck_format | 5 | u8888=0b0, s8888=0b1, o8888=0b10, u1616=0b11, s1616=0b100, o1616=0b101, u32=0b110, s32=0b111, u1010102=0b1000, s1010102=0b1001, u111110=0b1010, s111110=0b1011, f111110=0b1100, f16f16=0b1110, f32=0b1111, cov=0b10000, u565u565=0b10001, d24s8=0b10010, s8d24=0b10011, f32_mask=0b10100, 2f10f10f10=0b10101, s8888ogl=0b10110, s1616ogl=0b10111, zero=0b11110, one=0b11111 |
| int8_16_op | 2 | add=0b0, mul=0b1, mad_0_1=0b10, mad_2_3=0b11 |
| int8_16_fmt | 1 | 8bit=0b0, 16bit=0b1 |
| s2ch | 1 | elo=0b0, ehi=0b1 |
| s01ch | 2 | e0=0b0, e1=0b1, e2=0b10, e3=0b11 |
| movw01 | 2 | ft0=0b0, ft1=0b1, ft2=0b10, fte=0b11 |
| maskw0 (bit set: values OR together) | 4 | e0=0b1, e1=0b10, e2=0b100, e3=0b1000, eall=0b1111 |
| int32_64_op | 2 | add6432=0b0, add64=0b1, madd32=0b10, madd64=0b11 |
| tst_op | 4 | z=0b0, gz=0b1, gez=0b10, c=0b11, e=0b100, g=0b101, ge=0b110, ne=0b111, l=0b1000, le=0b1001 |
| tst_op3 (low bits of tst_op) | 3 | z=0b0, gz=0b1, gez=0b10, c=0b11, e=0b100, g=0b101, ge=0b110, ne=0b111, l=0b1000, le=0b1001 |
| tst_type | 3 | f32=0b0, u16=0b1, s16=0b10, u8=0b11, s8=0b100, u32=0b101, s32=0b110 |
| backend_op | 3 | uvsw=0b0, msk=0b1, phas=0b10, setl=0b11, vistest=0b100, fitr=0b101, emit=0b110, dma=0b111 |
| dsel | 1 | w0=0b0, w1=0b1 |
| uvsw_op | 3 | write=0b0, emit=0b1, cut=0b10, emit_cut=0b11, endtask=0b100, emit_endtask=0b101, write_emit_endtask=0b110 |
| srcsel | 3 | s0=0b0, s1=0b1, s2=0b10, s3=0b11, s4=0b100, s5=0b101 |
| msk_mode | 3 | vm=0b0, icm=0b1, icmoc=0b10, icmi=0b11, caxy=0b100 |
| msk_op | 1 | sav=0b0, mov=0b1 |
| phas_type | 1 | reg=0b0, imm=0b1 |
| phas_rate | 2 | inst=0b0, smp_sel=0b1, smp_full=0b10 |
| vistest_op | 1 | depthf=0b0, atst=0b1 |
| iter_mode | 2 | pixel=0b0, sample=0b1, centroid=0b10 |
| iter_mode1 (low bits of iter_mode) | 1 | pixel=0b0, sample=0b1, centroid=0b10 |
| persp_ctl | 2 | none=0b0, iter_mul=0b1, iter_mul_store=0b10, mul_stored=0b11 |
| persp_ctl1 (low bits of persp_ctl) | 1 | none=0b0, iter_mul=0b1, iter_mul_store=0b10, mul_stored=0b11 |
| sched_ctrl | 2 | none=0b0, swap=0b1, wdf=0b10 |
| sched_ctrl1 (low bits of sched_ctrl) | 1 | none=0b0, swap=0b1, wdf=0b10 |
| idx_ctrl | 2 | none=0b0, idx0=0b1, idx1=0b10 |
| dma_op | 3 | idf=0b0, ld=0b1, st=0b10, smp=0b100, atomic=0b101 |
| cachemode_ld | 2 | normal=0b0, bypass=0b1, force_line_fill=0b10 |
| cachemode_st | 2 | write_through=0b0, write_back=0b1, write_back_lazy=0b10 |
| cachemode_ld_st | 2 | normal=0b0, bypass=0b1, force_line_fill=0b10, write_through=0b0, write_back=0b1, write_back_lazy=0b10 |
| dsize | 2 | 8bit=0b0, 16bit=0b1, 32bit=0b10 |
| dmn | 2 | 1d=0b1, 2d=0b10, 3d=0b11 |
| lodm | 2 | normal=0b0, bias=0b1, replace=0b10, gradients=0b11 |
| sbmode | 2 | none=0b0, rawdata=0b1, coeffs=0b10, both=0b11 |
| atomic_op | 4 | add=0b0, sub=0b1, xchg=0b10, umin=0b100, imin=0b101, umax=0b110, imax=0b111, and=0b1000, or=0b1001, xor=0b1010 |
| count_src | 1 | s2=0b0, ft2=0b1 |
| count_op | 2 | cbs=0b0, ftb=0b1, byp=0b10 |
| bitmask_src_op | 1 | byp=0b0, msk=0b1 |
| bitmask_imm_op | 1 | byp16=0b0, byp32=0b1 |
| shift1_op | 2 | byp=0b0, shfl=0b1, rev=0b10, lsl=0b11 |
| logical_op | 3 | or=0b0, and=0b1, xor=0b10, nor=0b100, nand=0b101, xnor=0b110, byp=0b111 |
| bw_tst_src | 1 | ft5=0b0, ft3=0b1 |
| bw_tst_op | 1 | z=0b0, nz=0b1 |
| shift2_op | 3 | lsl=0b0, shr=0b1, rol=0b10, cps=0b11, asr_twb=0b100, asr_pwb=0b101, asr_mtb=0b110, asr_ftb=0b111 |
| pcnd | 2 | always=0b0, p0_true=0b1, never=0b10, p0_false=0b11 |
| cndinst | 3 | st=0b0, ef=0b1, sm=0b10, lt=0b11, end=0b100, setl_b=0b101, lpc=0b110, setl_a=0b111 |
| lr | 2 | release=0b0, release_sleep=0b1, release_wakeup=0b10, lock=0b11 |
| tgt | 1 | coeff=0b0, shared=0b1 |
| bpred | 2 | cc=0b0, allp=0b1, anyp=0b10 |

## Bit set `igrp_hdr`

Fields (pieces as byte.bits, most significant piece first):

| Field | Type | Pieces | Reserved value |
|-------|------|--------|----------------|
| da | uint4 | da=0.7:4 |  |
| length | uint4_pos_wrap | length=0.3:0 |  |
| ext | bool | ext=1.7 |  |
| oporg | oporg(3) | oporg=1.6:4 |  |
| opcnt | opcnt(3) | opcnt=1.6:4 |  |
| olchk | bool | olchk=1.3 |  |
| w1p | bool | w1p=1.2 |  |
| w0p | bool | w0p=1.1 |  |
| cc1 | cc1(1) | cc=1.0 |  |
| end | bool | end=2.7 |  |
| alutype | alutype(2) | alutype=2.6:5 |  |
| rsvd | uint1 | rsvd=2.4 | 0 |
| atom | bool | atom=2.3 |  |
| rpt | uint2_pos_inc | rpt=2.2:1 |  |
| cc | cc(2) | ccext=2.0, cc=1.0 |  |
| miscctl | uint1 | miscctl=2.7 |  |
| ctrlop | ctrlop(4) | ctrlop=2.4:1 |  |

Variants:

| Variant | Bytes | Fixed fields | Free fields |
|---------|------:|--------------|-------------|
| main_brief | 2 | ext=0 | da, length, oporg, olchk, w1p, w0p, cc(cc1) |
| main | 3 | ext=1, alutype=main, rsvd=0 (reserved) | da, length, oporg, olchk, w1p, w0p, cc, end, atom, rpt |
| bitwise | 3 | ext=1, alutype=bitwise, rsvd=0 (reserved) | da, length, opcnt, olchk, w1p, w0p, cc, end, atom, rpt |
| control | 3 | ext=1, opcnt=0, alutype=control | da, length, olchk, w1p, w0p, cc, miscctl, ctrlop |

## Bit set `src`

Fields (pieces as byte.bits, most significant piece first):

| Field | Type | Pieces | Reserved value |
|-------|------|--------|----------------|
| ext0 | bool | ext0=0.7 |  |
| sbA_1bit_b0 | regbank1(1) | sbA_0_b0=0.6 |  |
| sA_6bit_b0 | uint6 | sA_5_0_b0=0.5:0 |  |
| sel | bool | sel=1.7 |  |
| ext1 | bool | ext1=1.6 |  |
| mux_2bit_b1 | is0_sel2(2) | mux_1_0_b1=1.5:4 |  |
| sbA_3bit_b1 | regbank(3) | sbA_2_1_b1=1.3:2, sbA_0_b0=0.6 |  |
| sA_11bit_b2 | uint11 | sA_10_8_b2=2.2:0, sA_7_6_b1=1.1:0, sA_5_0_b0=0.5:0 |  |
| rsvd2 | uint5 | rsvd2=2.7:3 | 0 |
| sbB_1bit_b1 | regbank1(1) | sbB_0_b1=1.5 |  |
| sB_5bit_b1 | uint5 | sB_4_0_b1=1.4:0 |  |
| ext2 | bool | ext2=2.7 |  |
| mux_2bit_b2 | is0_sel2(2) | mux_1_0_b2=2.6:5 |  |
| sbA_2bit_b2 | regbank2(2) | sbA_1_b2=2.4, sbA_0_b0=0.6 |  |
| sbB_2bit_b2 | regbank2(2) | sbB_1_b2=2.3, sbB_0_b1=1.5 |  |
| sA_7bit_b2 | uint7 | sA_6_b2=2.2, sA_5_0_b0=0.5:0 |  |
| sB_7bit_b2 | uint7 | sB_6_5_b2=2.1:0, sB_4_0_b1=1.4:0 |  |
| sA_11bit_b3 | uint11 | sA_10_8_b3=3.7:5, sA_7_b3=3.1, sA_6_b2=2.2, sA_5_0_b0=0.5:0 |  |
| mux_3bit_b3 | is0_sel(3) | mux_2_b3=3.4, mux_1_0_b2=2.6:5 |  |
| sbA_3bit_b3 | regbank(3) | sbA_2_b3=3.3, sbA_1_b2=2.4, sbA_0_b0=0.6 |  |
| rsvd3 | uint1 | rsvd3=3.2 | 0 |
| sB_8bit_b3 | uint8 | sB_7_b3=3.0, sB_6_5_b2=2.1:0, sB_4_0_b1=1.4:0 |  |
| sbC_2bit_b3 | regbank2(2) | sbC_1_0_b3=3.7:6 |  |
| sC_6bit_b3 | uint6 | sC_5_0_b3=3.5:0 |  |
| rsvd4 | uint1 | sbC_2_b4=4.7 | 0 |
| sbC_3bit_b4 | regbank(3) | sbC_2_b4=4.7, sbC_1_0_b3=3.7:6 |  |
| sC_8bit_b4 | uint8 | sC_7_6_b4=4.6:5, sC_5_0_b3=3.5:0 |  |
| mux_3bit_b4 | is0_sel(3) | mux_2_b4=4.4, mux_1_0_b2=2.6:5 |  |
| sbA_3bit_b4 | regbank(3) | sbA_2_b4=4.3, sbA_1_b2=2.4, sbA_0_b0=0.6 |  |
| ext4 | bool | ext4=4.2 |  |
| sA_8bit_b4 | uint8 | sA_7_b4=4.1, sA_6_b2=2.2, sA_5_0_b0=0.5:0 |  |
| sB_8bit_b4 | uint8 | sB_7_b4=4.0, sB_6_5_b2=2.1:0, sB_4_0_b1=1.4:0 |  |
| rsvd5 | uint2 | rsvd5=5.7:6 | 0 |
| rsvd5_ | uint3 | sC_10_8_b5=5.5:3 | 0 |
| sC_11bit_b5 | uint11 | sC_10_8_b5=5.5:3, sC_7_6_b4=4.6:5, sC_5_0_b3=3.5:0 |  |
| sA_11bit_b5 | uint11 | sA_10_8_b5=5.2:0, sA_7_b4=4.1, sA_6_b2=2.2, sA_5_0_b0=0.5:0 |  |

Variants:

| Variant | Bytes | Fixed fields | Free fields |
|---------|------:|--------------|-------------|
| 1lo_1b6i | 1 | ext0=0 | sb0(sbA_1bit_b0), s0(sA_6bit_b0) |
| 1lo_3b11i_2m | 3 | ext0=1, sel=0, ext1=0, rsvd2=0 (reserved) | sb0(sbA_3bit_b1), s0(sA_11bit_b2), is0(mux_2bit_b1) |
| 2lo_1b6i_1b5i | 2 | ext0=1, sel=1, ext1=0 | sb0(sbA_1bit_b0), s0(sA_6bit_b0), sb1(sbB_1bit_b1), s1(sB_5bit_b1) |
| 2lo_2b7i_2b7i_2m | 3 | ext0=1, sel=1, ext1=1, ext2=0 | sb0(sbA_2bit_b2), s0(sA_7bit_b2), sb1(sbB_2bit_b2), s1(sB_7bit_b2), is0(mux_2bit_b2) |
| 2lo_3b11i_2b8i_3m | 4 | ext0=1, sel=1, ext1=1, ext2=1, rsvd3=0 (reserved) | sb0(sbA_3bit_b3), s0(sA_11bit_b3), sb1(sbB_2bit_b2), s1(sB_8bit_b3), is0(mux_3bit_b3) |
| 3lo_2b7i_2b7i_2b6i_2m | 4 | ext0=1, sel=0, ext1=1, ext2=0 | sb0(sbA_2bit_b2), s0(sA_7bit_b2), sb1(sbB_2bit_b2), s1(sB_7bit_b2), sb2(sbC_2bit_b3), s2(sC_6bit_b3), is0(mux_2bit_b2) |
| 3lo_3b8i_2b8i_3b8i_3m | 5 | ext0=1, sel=0, ext1=1, ext2=1, ext4=0 | sb0(sbA_3bit_b4), s0(sA_8bit_b4), sb1(sbB_2bit_b2), s1(sB_8bit_b4), sb2(sbC_3bit_b4), s2(sC_8bit_b4), is0(mux_3bit_b4) |
| 3lo_3b11i_2b8i_3b11i_3m | 6 | ext0=1, sel=0, ext1=1, ext2=1, ext4=1, rsvd5=0 (reserved) | sb0(sbA_3bit_b4), s0(sA_11bit_b5), sb1(sbB_2bit_b2), s1(sB_8bit_b4), sb2(sbC_3bit_b4), s2(sC_11bit_b5), is0(mux_3bit_b4) |
| 1up_1b6i | 1 | ext0=0 | sb3(sbA_1bit_b0), s3(sA_6bit_b0) |
| 1up_3b11i | 3 | ext0=1, sel=0, ext1=0, mux_2bit_b1=0, rsvd2=0 (reserved) | sb3(sbA_3bit_b1), s3(sA_11bit_b2) |
| 2up_1b6i_1b5i | 2 | ext0=1, sel=1, ext1=0 | sb3(sbA_1bit_b0), s3(sA_6bit_b0), sb4(sbB_1bit_b1), s4(sB_5bit_b1) |
| 2up_2b7i_2b7i | 3 | ext0=1, sel=1, ext1=1, ext2=0, mux_2bit_b2=0 | sb3(sbA_2bit_b2), s3(sA_7bit_b2), sb4(sbB_2bit_b2), s4(sB_7bit_b2) |
| 2up_3b11i_2b8i | 4 | ext0=1, sel=1, ext1=1, ext2=1, rsvd3=0 (reserved), mux_3bit_b3=0 | sb3(sbA_3bit_b3), s3(sA_11bit_b3), sb4(sbB_2bit_b2), s4(sB_8bit_b3) |
| 3up_2b7i_2b7i_2b6i | 4 | ext0=1, sel=0, ext1=1, ext2=0, mux_2bit_b2=0 | sb3(sbA_2bit_b2), s3(sA_7bit_b2), sb4(sbB_2bit_b2), s4(sB_7bit_b2), sb5(sbC_2bit_b3), s5(sC_6bit_b3) |
| 3up_3b8i_2b8i_2b8i | 5 | ext0=1, sel=0, ext1=1, ext2=1, ext4=0, mux_3bit_b4=0, rsvd4=0 (reserved) | sb3(sbA_3bit_b4), s3(sA_8bit_b4), sb4(sbB_2bit_b2), s4(sB_8bit_b4), sb5(sbC_2bit_b3), s5(sC_8bit_b4) |
| 3up_3b11i_2b8i_2b8i | 6 | ext0=1, sel=0, ext1=1, ext2=1, ext4=1, mux_3bit_b4=0, rsvd4=0 (reserved), rsvd5=0 (reserved), rsvd5_=0 (reserved) | sb3(sbA_3bit_b4), s3(sA_11bit_b5), sb4(sbB_2bit_b2), s4(sB_8bit_b4), sb5(sbC_2bit_b3), s5(sC_8bit_b4) |

## Bit set `iss`

Fields (pieces as byte.bits, most significant piece first):

| Field | Type | Pieces | Reserved value |
|-------|------|--------|----------------|
| is5 | is5_sel(2) | is5=0.7:6 |  |
| is4 | is4_sel(2) | is4=0.5:4 |  |
| is3 | is3_sel(2) | is3=0.3:2 |  |
| is2 | is2_sel(1) | is2=0.1 |  |
| is1 | is1_sel(1) | is1=0.0 |  |

Variants:

| Variant | Bytes | Fixed fields | Free fields |
|---------|------:|--------------|-------------|
| iss | 1 | - | is5, is4, is3, is2, is1 |

## Bit set `dst`

Fields (pieces as byte.bits, most significant piece first):

| Field | Type | Pieces | Reserved value |
|-------|------|--------|----------------|
| ext0 | bool | ext0=0.7 |  |
| dbN_1bit_b0 | regbank1(1) | dbN_0_b0=0.6 |  |
| dN_6bit_b0 | uint6 | dN_5_0_b0=0.5:0 |  |
| rsvd1 | uint1 | rsvd1=1.7 | 0 |
| dbN_3bit_b1 | regbank(3) | dbN_2_1_b1=1.3:2, dbN_0_b0=0.6 |  |
| dN_11bit_b1 | uint11 | dN_10_8_b1=1.6:4, dN_7_6_b1=1.1:0, dN_5_0_b0=0.5:0 |  |
| db0_1bit_b0 | regbank1(1) | db0_0_b0=0.7 |  |
| d0_7bit_b0 | uint7 | d0_6_0_b0=0.6:0 |  |
| ext1 | bool | ext1=1.7 |  |
| db1_1bit_b1 | regbank1(1) | db1_0_b1=1.6 |  |
| d1_6bit_b1 | uint6 | d1_5_0_b1=1.5:0 |  |
| ext2 | bool | ext2=2.7 |  |
| db0_3bit_b2 | regbank(3) | db0_2_1_b2=2.2:1, db0_0_b0=0.7 |  |
| d0_8bit_b2 | uint8 | d0_7_b2=2.0, d0_6_0_b0=0.6:0 |  |
| db1_3bit_b2 | regbank(3) | db1_2_1_b2=2.6:5, db1_0_b1=1.6 |  |
| d1_8bit_b2 | uint8 | d1_7_6_b2=2.4:3, d1_5_0_b1=1.5:0 |  |
| rsvd3 | uint2 | rsvd3=3.7:6 | 0 |
| d0_11bit_b3 | uint11 | d0_10_8_b3=3.2:0, d0_7_b2=2.0, d0_6_0_b0=0.6:0 |  |
| d1_11bit_b3 | uint11 | d1_10_8_b3=3.5:3, d1_7_6_b2=2.4:3, d1_5_0_b1=1.5:0 |  |

Variants:

| Variant | Bytes | Fixed fields | Free fields |
|---------|------:|--------------|-------------|
| 1_1b6i | 1 | ext0=0 | dbN(dbN_1bit_b0), dN(dN_6bit_b0) |
| 1_3b11i | 2 | ext0=1, rsvd1=0 (reserved) | dbN(dbN_3bit_b1), dN(dN_11bit_b1) |
| 2_1b7i_1b6i | 2 | ext1=0 | db0(db0_1bit_b0), d0(d0_7bit_b0), db1(db1_1bit_b1), d1(d1_6bit_b1) |
| 2_3b8i_3b8i | 3 | ext1=1, ext2=0 | db0(db0_3bit_b2), d0(d0_8bit_b2), db1(db1_3bit_b2), d1(d1_8bit_b2) |
| 2_3b11i_3b11i | 4 | ext1=1, ext2=1, rsvd3=0 (reserved) | db0(db0_3bit_b2), d0(d0_11bit_b3), db1(db1_3bit_b2), d1(d1_11bit_b3) |

## Bit set `main`

Fields (pieces as byte.bits, most significant piece first):

| Field | Type | Pieces | Reserved value |
|-------|------|--------|----------------|
| main_op | main_op(3) | main_op=0.7:5 |  |
| ext0 | bool | ext0=0.4 |  |
| sat_fam | bool | sat_fam=0.4 |  |
| s0neg_fam | bool | s0neg_fam=0.3 |  |
| s0abs_fam | bool | s0abs_fam=0.2 |  |
| s1abs_fam | bool | s1abs_fam=0.1 |  |
| s0flr_fam | bool | s0flr_fam=0.0 |  |
| sngl_op | sngl_op(4) | sngl_op=0.3:0 |  |
| rsvd1_sngl | uint5 | red_part=1.7, iter=1.6:4, red_type=1.3 | 0 |
| rsvd1_sngl_ | uint1 | pwen_red=1.2 | 0 |
| red_part | red_part(1) | red_part=1.7 |  |
| iter | uint3 | iter=1.6:4 |  |
| red_type | red_type(1) | red_type=1.3 |  |
| pwen_red | bool | pwen_red=1.2 |  |
| gammaop | gamma_op(1) | gammaop=1.2 |  |
| s0neg_sngl | bool | s0neg_sngl=1.1 |  |
| s0abs_sngl | bool | s0abs_sngl=1.0 |  |
| upck_elem | upck_elem(2) | upck_elem=1.7:6 |  |
| scale_rtz | bool | scale_rtz=1.5 |  |
| prog | bool | prog=1.7 |  |
| rtz | bool | rtz=1.6 |  |
| scale | bool | scale=1.5 |  |
| pck_format | pck_format(5) | pck_format=1.4:0 |  |
| int8_16_op | int8_16_op(2) | int8_16_op=0.3:2 |  |
| s_i816 | bool | s_i816=0.1 |  |
| f_i816 | int8_16_fmt(1) | f_i816=0.0 |  |
| s2ch | s2ch(1) | s2ch=1.7 |  |
| rsvd1_i816 | uint1 | rsvd1_i816=1.6 | 0 |
| s2neg_i816 | bool | s2neg_i816=1.5 |  |
| s2abs_i816 | bool | s2abs_i816=1.4 |  |
| s1abs_i816 | bool | s1abs_i816=1.3 |  |
| s0neg_i816 | bool | s0neg_i816=1.2 |  |
| s0abs_i816 | bool | s0abs_i816=1.1 |  |
| sat_i816 | bool | sat_i816=1.0 |  |
| rsvd2_i816 | uint4 | rsvd2_i816=2.7:4 | 0 |
| s1ch | s01ch(2) | s1ch=2.3:2 |  |
| s0ch | s01ch(2) | s0ch=2.1:0 |  |
| s0neg_fma | bool | s0neg_fma=0.3 |  |
| s0abs_fma | bool | s0abs_fma=0.2 |  |
| s2neg_fma | bool | s2neg_fma=0.1 |  |
| sat_fma | bool | sat_fma=0.0 |  |
| rsvd1_fma | uint3 | rsvd1_fma=1.7:5 | 0 |
| lp_fma | bool | lp_fma=1.4 |  |
| s1abs_fma | bool | s1abs_fma=1.3 |  |
| s1neg_fma | bool | s1neg_fma=1.2 |  |
| s2flr_fma | bool | s2flr_fma=1.1 |  |
| s2abs_fma | bool | s2abs_fma=1.0 |  |
| s_i3264 | bool | s_i3264=0.3 |  |
| s2neg_i3264 | bool | s2neg_i3264=0.2 |  |
| int32_64_op | int32_64_op(2) | int32_64_op=0.1:0 |  |
| rsvd1_i3264 | uint2 | rsvd1_i3264_=1.3, rsvd1_i3264=1.7 | 0 |
| cin_i3264 | bool | cin_i3264=1.6 |  |
| s1neg_i3264 | bool | s1neg_i3264=1.5 |  |
| s0neg_i3264 | bool | s0neg_i3264=1.4 |  |
| s0abs_i3264 | bool | s0abs_i3264=1.2 |  |
| s1abs_i3264 | bool | s1abs_i3264=1.1 |  |
| s2abs_i3264 | bool | s2abs_i3264=1.0 |  |
| movw1 | movw01(2) | movw1=0.3:2 |  |
| movw0 | movw01(2) | movw0=0.1:0 |  |
| rsvd1_movc | uint2 | rsvd1_movc=1.7:6 | 0 |
| maskw0 | maskw0(4) | maskw0=1.5:2 |  |
| aw | bool | aw=1.1 |  |
| p2end_movc | bool | p2end_movc=1.0 |  |
| tst_op_3bit | tst_op3(3) | tst_op_2_0=0.3:1 |  |
| pwen_tst | bool | pwen_tst=0.0 |  |
| tst_type | tst_type(3) | tst_type=1.7:5 |  |
| p2end_tst | bool | p2end_tst=1.4 |  |
| tst_elem | uint2 | tst_elem=1.3:2 |  |
| rsvd1_tst | uint1 | rsvd1_tst=1.1 | 0 |
| tst_op_4bit | tst_op(4) | tst_op_3=1.0, tst_op_2_0=0.3:1 |  |

Variants:

| Variant | Bytes | Fixed fields | Free fields |
|---------|------:|--------------|-------------|
| fadd | 1 | main_op=fadd | sat(sat_fam), s0neg(s0neg_fam), s0abs(s0abs_fam), s1abs(s1abs_fam), s0flr(s0flr_fam) |
| fadd_lp | 1 | main_op=fadd_lp | sat(sat_fam), s0neg(s0neg_fam), s0abs(s0abs_fam), s1abs(s1abs_fam), s0flr(s0flr_fam) |
| fmul | 1 | main_op=fmul | sat(sat_fam), s0neg(s0neg_fam), s0abs(s0abs_fam), s1abs(s1abs_fam), s0flr(s0flr_fam) |
| fmul_lp | 1 | main_op=fmul_lp | sat(sat_fam), s0neg(s0neg_fam), s0abs(s0abs_fam), s1abs(s1abs_fam), s0flr(s0flr_fam) |
| sngl | 1 | main_op=sngl, ext0=0 | sngl_op |
| sngl_ext | 2 | main_op=sngl, ext0=1, rsvd1_sngl=0 (reserved), rsvd1_sngl_=0 (reserved) | sngl_op, s0neg(s0neg_sngl), s0abs(s0abs_sngl) |
| gcmp | 1 | main_op=sngl, ext0=0, sngl_op=gamma | - |
| gcmp_ext | 2 | main_op=sngl, ext0=1, sngl_op=gamma, rsvd1_sngl=0 (reserved), gammaop=cmp | s0neg(s0neg_sngl), s0abs(s0abs_sngl) |
| gexp | 2 | main_op=sngl, ext0=1, sngl_op=gamma, rsvd1_sngl=0 (reserved), gammaop=exp | s0neg(s0neg_sngl), s0abs(s0abs_sngl) |
| pck | 2 | main_op=sngl, ext0=1, sngl_op=pck | prog, rtz, scale, pck_format |
| upck | 2 | main_op=sngl, ext0=1, sngl_op=pck | elem(upck_elem), scale_rtz, pck_format |
| fred | 2 | main_op=sngl, ext0=1, sngl_op=red | red_part, iter, red_type, pwen(pwen_red), s0neg(s0neg_sngl), s0abs(s0abs_sngl) |
| int8_16 | 1 | main_op=int8_16, ext0=0 | int8_16_op, s(s_i816), f(f_i816) |
| int8_16_ext | 2 | main_op=int8_16, ext0=1, rsvd1_i816=0 (reserved) | int8_16_op, s(s_i816), f(f_i816), s2ch, s2neg(s2neg_i816), s2abs(s2abs_i816), s1abs(s1abs_i816), s0neg(s0neg_i816), s0abs(s0abs_i816), sat(sat_i816) |
| int8_16_ext_sel | 3 | main_op=int8_16, ext0=1, rsvd1_i816=0 (reserved), rsvd2_i816=0 (reserved) | int8_16_op, s(s_i816), f(f_i816), s2ch, s2neg(s2neg_i816), s2abs(s2abs_i816), s1abs(s1abs_i816), s0neg(s0neg_i816), s0abs(s0abs_i816), sat(sat_i816), s1ch, s0ch |
| fmad | 1 | main_op=fmad_movc, ext0=0 | s0neg(s0neg_fma), s0abs(s0abs_fma), s2neg(s2neg_fma), sat(sat_fma) |
| fmad_ext | 2 | main_op=fmad_movc, ext0=1, rsvd1_fma=0 (reserved) | s0neg(s0neg_fma), s0abs(s0abs_fma), s2neg(s2neg_fma), sat(sat_fma), lp(lp_fma), s1abs(s1abs_fma), s1neg(s1neg_fma), s2flr(s2flr_fma), s2abs(s2abs_fma) |
| int32_64 | 1 | main_op=int32_64_tst, ext0=0 | s(s_i3264), s2neg(s2neg_i3264), int32_64_op |
| int32_64_ext | 2 | main_op=int32_64_tst, ext0=1, rsvd1_i3264=0 (reserved) | s(s_i3264), s2neg(s2neg_i3264), int32_64_op, cin(cin_i3264), s1neg(s1neg_i3264), s0neg(s0neg_i3264), s0abs(s0abs_i3264), s1abs(s1abs_i3264), s2abs(s2abs_i3264) |
| movc | 1 | main_op=fmad_movc, ext0=0 | movw1, movw0 |
| movc_ext | 2 | main_op=fmad_movc, ext0=1, rsvd1_movc=0 (reserved) | movw1, movw0, maskw0, aw, p2end(p2end_movc) |
| tst | 1 | main_op=int32_64_tst, ext0=0 | tst_op(tst_op_3bit), pwen(pwen_tst) |
| tst_ext | 2 | main_op=int32_64_tst, ext0=1, rsvd1_tst=0 (reserved) | tst_op(tst_op_4bit), pwen(pwen_tst), type(tst_type), p2end(p2end_tst), elem(tst_elem) |

## Bit set `backend`

Fields (pieces as byte.bits, most significant piece first):

| Field | Type | Pieces | Reserved value |
|-------|------|--------|----------------|
| backend_op | backend_op(3) | backend_op=0.7:5 |  |
| dsel | dsel(1) | dsel=0.4 |  |
| imm_uvsw | bool | imm_uvsw=0.3 |  |
| uvsw_op | uvsw_op(3) | uvsw_op=0.2:0 |  |
| rsvd1 | uint5 | rsvd1=1.7:3 | 0 |
| srcsel | srcsel(3) | srcsel=1.2:0 |  |
| imm_addr_uvsw | uint8 | imm_addr_uvsw=1.7:0 |  |
| rsvd1_uvsw_ | uint6 | rsvd1_uvsw_=1.7:2 | 0 |
| stream_id | uint2 | stream_id=1.1:0 |  |
| msk_op | msk_op(1) | msk_op=0.4 |  |
| sm | bool | sm=0.3 |  |
| msk_mode | msk_mode(3) | msk_mode=0.2:0 |  |
| exeaddrsrc | srcsel(3) | exeaddrsrc=0.4:2 |  |
| phas_end | bool | phas_end=0.1 |  |
| phas_type | phas_type(1) | phas_type=0.0 |  |
| phas_rate | phas_rate(2) | phas_rate=1.7:6 |  |
| commontmp | uint6mul4 | commontmp=1.5:0 |  |
| rsvd0_setl | uint4 | rsvd0_setl=0.4:1 | 0 |
| ressel | dsel(1) | ressel=0.0 |  |
| rsvd0_vistest | uint2 | rsvd0_vistest=0.4:3 | 0 |
| pwen_vistest | bool | pwen_vistest=0.2 |  |
| vistest_op | vistest_op(1) | vistest_op=0.1 |  |
| ifb | bool | ifb=0.0 |  |
| p_fitr | persp_ctl1(1) | p_fitr=0.4 |  |
| drc | uint1 | drc=0.3 |  |
| rsvd0_fitr | uint1 | rsvd0_fitr=0.2 | 0 |
| iter_mode | iter_mode(2) | fitr_mode=0.1:0 |  |
| rsvd1_fitr | uint3 | rsvd1_fitr=1.7:5 | 0 |
| sat_fitr | bool | sat_fitr=1.4 |  |
| count_fitr | uint4_pos_wrap | count_fitr=1.3:0 |  |
| rsvd0_emitpix | uint3 | rsvd0_emitpix=0.4:2 | 0 |
| freep | bool | freep=0.1 |  |
| rsvd0_emitpix_ | uint1 | rsvd0_emitpix_=0.0 | 0 |
| rsvd0_dma | uint1 | rsvd0_dma=0.4 | 0 |
| dma_op | dma_op(3) | dma_op=0.2:0 |  |
| immbl | bool | immbl=0.4 |  |
| srcseladd_ldst | srcsel(3) | srcseladd_ldst=1.7:5 |  |
| srcselbl_ldst | srcsel(3) | srcselbl_ldst=1.4:2 |  |
| cachemode_ld | cachemode_ld(2) | cachemode_ldst=1.1:0 |  |
| cachemode_st | cachemode_st(2) | cachemode_ldst=1.1:0 |  |
| rsvd2_ld | uint7 | tiled=2.7, srcseldata=2.6:4, dsize=2.3:2, rsvd2_ldst=2.1 | 0 |
| rsvd2_st | uint1 | rsvd2_ldst=2.1 | 0 |
| tiled | bool | tiled=2.7 |  |
| srcseldata | srcsel(3) | srcseldata=2.6:4 |  |
| dsize | dsize(2) | dsize=2.3:2 |  |
| burstlen | uint4_pos_wrap | burstlen_3=2.0, burstlen_2_0=1.4:2 |  |
| rsvd2_st_ | uint1 | burstlen_3=2.0 | 0 |
| rsvd3_st | uint5 | rsvd3_st=3.7:3 | 0 |
| srcmask | srcsel(3) | srcmask=3.2:0 |  |
| fcnorm | bool | fcnorm=0.4 |  |
| extb | bool | extb=1.7 |  |
| dmn | dmn(2) | dmn=1.6:5 |  |
| exta | bool | exta=1.4 |  |
| chan | uint2_pos_inc | chan=1.3:2 |  |
| lodm | lodm(2) | lodm=1.1:0 |  |
| pplod | bool | pplod=2.7 |  |
| proj | bool | proj=2.6 |  |
| sbmode | sbmode(2) | sbmode=2.5:4 |  |
| nncoords | bool | nncoords=2.3 |  |
| sno | bool | sno=2.2 |  |
| soo | bool | soo=2.1 |  |
| tao | bool | tao=2.0 |  |
| extc | bool | extc=3.7 |  |
| rsvd3_smp | uint2 | rsvd3_smp=3.6:5 | 0 |
| f16 | bool | f16=3.4 |  |
| swap | sched_ctrl1(1) | swap=3.3 |  |
| cachemode_smp_ld_st | cachemode_ld_st(2) | cachemode_smp=3.2:1 |  |
| smp_w | bool | smp_w=3.0 |  |
| rsvd4_smp | uint3 | rsvd4_smp=4.7:5 | 0 |
| direct | bool | direct=4.4 |  |
| f16input | bool | f16input=4.3 |  |
| comparison | bool | comparison=4.2 |  |
| integer | bool | integer=4.1 |  |
| array | bool | array=4.0 |  |
| atomic_op | atomic_op(4) | atomic_op=1.7:4 |  |
| rsvd1_atomic | uint1 | rsvd1_atomic=1.3 | 0 |
| rsvd2_atomic | uint5 | rsvd2_atomic=2.7:3 | 0 |
| dstsel | srcsel(3) | dstsel=2.2:0 |  |

Variants:

| Variant | Bytes | Fixed fields | Free fields |
|---------|------:|--------------|-------------|
| uvsw_write_reg | 2 | backend_op=uvsw, imm_uvsw=0, uvsw_op=write, rsvd1=0 (reserved) | dsel, srcsel |
| uvsw_write_imm | 2 | backend_op=uvsw, imm_uvsw=1, uvsw_op=write | dsel, imm_addr(imm_addr_uvsw) |
| uvsw_emit | 1 | backend_op=uvsw, dsel=0, imm_uvsw=0, uvsw_op=emit | - |
| uvsw_emit_imm | 2 | backend_op=uvsw, dsel=0, imm_uvsw=1, uvsw_op=emit, rsvd1_uvsw_=0 (reserved) | stream_id |
| uvsw_cut | 1 | backend_op=uvsw, dsel=0, imm_uvsw=0, uvsw_op=cut | - |
| uvsw_cut_imm | 2 | backend_op=uvsw, dsel=0, imm_uvsw=1, uvsw_op=cut, rsvd1_uvsw_=0 (reserved) | stream_id |
| uvsw_emit_cut | 1 | backend_op=uvsw, dsel=0, imm_uvsw=0, uvsw_op=emit_cut | - |
| uvsw_emit_cut_imm | 2 | backend_op=uvsw, dsel=0, imm_uvsw=1, uvsw_op=emit_cut, rsvd1_uvsw_=0 (reserved) | stream_id |
| uvsw_endtask | 1 | backend_op=uvsw, dsel=0, imm_uvsw=0, uvsw_op=endtask | - |
| uvsw_emit_endtask | 1 | backend_op=uvsw, dsel=0, imm_uvsw=0, uvsw_op=emit_endtask | - |
| uvsw_write_emit_endtask_reg | 2 | backend_op=uvsw, imm_uvsw=0, uvsw_op=write_emit_endtask, rsvd1=0 (reserved) | dsel, srcsel |
| uvsw_write_emit_endtask_imm | 2 | backend_op=uvsw, imm_uvsw=1, uvsw_op=write_emit_endtask | dsel, imm_addr(imm_addr_uvsw) |
| movmsk | 1 | backend_op=msk, msk_op=mov, sm=0, msk_mode=icm | - |
| movmsk_sm | 2 | backend_op=msk, msk_op=mov, sm=1, msk_mode=icm, rsvd1=0 (reserved) | srcsel |
| savmsk | 1 | backend_op=msk, msk_op=sav, sm=0 | msk_mode |
| phas_reg | 2 | backend_op=phas, phas_end=0, phas_type=reg, rsvd1=0 (reserved) | exeaddrsrc, paramsrc(srcsel) |
| phas_imm | 2 | backend_op=phas, phas_type=imm | exeaddrsrc, end(phas_end), rate(phas_rate), commontmp |
| setl | 1 | backend_op=setl, rsvd0_setl=0 (reserved) | ressel |
| vistest_depthf | 1 | backend_op=vistest, rsvd0_vistest=0 (reserved), pwen_vistest=0, vistest_op=depthf, ifb=0 | - |
| vistest_atst | 1 | backend_op=vistest, rsvd0_vistest=0 (reserved), vistest_op=atst | pwen(pwen_vistest), ifb |
| fitr | 2 | backend_op=fitr, rsvd0_fitr=0 (reserved), rsvd1_fitr=0 (reserved) | p(p_fitr), drc, iter_mode, sat(sat_fitr), count(count_fitr) |
| emitpix | 1 | backend_op=emit, rsvd0_emitpix=0 (reserved), rsvd0_emitpix_=0 (reserved) | freep |
| idf | 2 | backend_op=dma, rsvd0_dma=0 (reserved), dma_op=idf, rsvd1=0 (reserved) | drc, srcseladd(srcsel) |
| ld_immbl | 3 | backend_op=dma, immbl=1, dma_op=ld, rsvd2_ld=0 (reserved) | drc, srcseladd(srcseladd_ldst), burstlen, cachemode_ld |
| ld_regbl | 2 | backend_op=dma, immbl=0, dma_op=ld | drc, srcseladd(srcseladd_ldst), srcselbl(srcselbl_ldst), cachemode_ld |
| st_immbl | 3 | backend_op=dma, immbl=1, dma_op=st, tiled=0, rsvd2_st=0 (reserved) | drc, srcseladd(srcseladd_ldst), burstlen, cachemode_st, srcseldata, dsize |
| st_regbl | 3 | backend_op=dma, immbl=0, dma_op=st, tiled=0, rsvd2_st=0 (reserved), rsvd2_st_=0 (reserved) | drc, srcseladd(srcseladd_ldst), srcselbl(srcselbl_ldst), cachemode_st, srcseldata, dsize |
| st_immbl_tiled | 4 | backend_op=dma, immbl=1, dma_op=st, tiled=1, rsvd2_st=0 (reserved), rsvd3_st=0 (reserved) | drc, srcseladd(srcseladd_ldst), burstlen, cachemode_st, srcseldata, dsize, srcmask |
| st_regbl_tiled | 4 | backend_op=dma, immbl=0, dma_op=st, tiled=1, rsvd2_st=0 (reserved), rsvd2_st_=0 (reserved), rsvd3_st=0 (reserved) | drc, srcseladd(srcseladd_ldst), srcselbl(srcselbl_ldst), cachemode_st, srcseldata, dsize, srcmask |
| smp_brief | 2 | backend_op=dma, dma_op=smp, extb=0, exta=0 | fcnorm, drc, dmn, chan, lodm |
| smp_exta | 3 | backend_op=dma, dma_op=smp, extb=0, exta=1 | fcnorm, drc, dmn, chan, lodm, pplod, proj, sbmode, nncoords, sno, soo, tao |
| smp_extb | 3 | backend_op=dma, dma_op=smp, extb=1, exta=0, extc=0, rsvd3_smp=0 (reserved) | fcnorm, drc, dmn, chan, lodm, f16, swap, cachemode_ld_st(cachemode_smp_ld_st), w(smp_w) |
| smp_extab | 4 | backend_op=dma, dma_op=smp, extb=1, exta=1, extc=0, rsvd3_smp=0 (reserved) | fcnorm, drc, dmn, chan, lodm, pplod, proj, sbmode, nncoords, sno, soo, tao, f16, swap, cachemode_ld_st(cachemode_smp_ld_st), w(smp_w) |
| smp_extabc | 5 | backend_op=dma, dma_op=smp, extb=1, exta=1, extc=1, rsvd3_smp=0 (reserved), rsvd4_smp=0 (reserved), direct=0, f16input=0, comparison=0 | fcnorm, drc, dmn, chan, lodm, pplod, proj, sbmode, nncoords, sno, soo, tao, f16, swap, cachemode_ld_st(cachemode_smp_ld_st), w(smp_w), integer, array |
| atomic | 3 | backend_op=dma, rsvd0_dma=0 (reserved), dma_op=atomic, rsvd1_atomic=0 (reserved), rsvd2_atomic=0 (reserved) | drc, atomic_op, srcsel, dstsel |

## Bit set `bitwise`

Fields (pieces as byte.bits, most significant piece first):

| Field | Type | Pieces | Reserved value |
|-------|------|--------|----------------|
| ph0 | bool | ph0=0.7 |  |
| ph1 | bool | ph1=0.6 |  |
| count_src | count_src(1) | csrc=0.6 |  |
| bitmask_imm | bool | ext0=0.4 |  |
| count_op | count_op(2) | cnt_byp=0.1, cnt=0.5 |  |
| bitmask_src_op | bitmask_src_op(1) | bm=0.0 |  |
| bitmask_imm_op | bitmask_imm_op(1) | bm=0.0 |  |
| shift1_op | shift1_op(2) | shft1=0.3:2 |  |
| imm16 | uint16 | imm_15_8=2.7:0, imm_7_0=1.7:0 |  |
| imm32 | uint32 | imm_31_24=4.7:0, imm_23_16=3.7:0, imm_15_8=2.7:0, imm_7_0=1.7:0 |  |
| mskb | bool | mskb=0.5 |  |
| rsvd0_ph1 | uint1 | ext0=0.4 | 0 |
| mska | bool | mska=0.3 |  |
| logical_op | logical_op(3) | logical_op=0.2:0 |  |
| pwen | bool | pwen=0.5 |  |
| tst_src | bw_tst_src(1) | tsrc=0.4 |  |
| tst_op | bw_tst_op(1) | top=0.3 |  |
| shift2_op | shift2_op(3) | shft2=0.2:0 |  |

Variants:

| Variant | Bytes | Fixed fields | Free fields |
|---------|------:|--------------|-------------|
| phase0_src | 1 | ph0=0, bitmask_imm=0 | count_src, count_op, bitmask_src_op, shift1_op |
| phase0_imm16 | 3 | ph0=0, bitmask_imm=1, bitmask_imm_op=byp16 | count_src, count_op, shift1_op, imm16 |
| phase0_imm32 | 5 | ph0=0, bitmask_imm=1, bitmask_imm_op=byp32 | count_src, count_op, shift1_op, imm32 |
| phase1 | 1 | ph0=0, ph1=1, rsvd0_ph1=0 (reserved) | mskb, mska, logical_op |
| phase2 | 1 | ph0=0, ph1=0 | pwen, tst_src, bw_tst_op(tst_op), shift2_op |

## Bit set `ctrl`

Fields (pieces as byte.bits, most significant piece first):

| Field | Type | Pieces | Reserved value |
|-------|------|--------|----------------|
| rsvd_branch | uint5 | rsvd1_branch=1.0, rsvd0_branch_=0.0, adjust=0.6:5, rsvd0_cnd=0.7 | 0 |
| link | bool | link=0.4 |  |
| bpred | bpred(2) | bpred=0.3:2 |  |
| abs | bool | abs=0.1 |  |
| branch_offset | offset31 | branch_offset_31_24=4.7:0, branch_offset_23_16=3.7:0, branch_offset_15_8=2.7:0, branch_offset_7_1=1.7:1 |  |
| rsvd_cnd | uint1 | rsvd0_cnd=0.7 | 0 |
| adjust | uint2 | adjust=0.6:5 |  |
| pcnd | pcnd(2) | pcnd=0.4:3 |  |
| cndinst | cndinst(3) | cndinst=0.2:0 |  |
| lr | lr(2) | lr=0.7:6 |  |
| rsvd_mutex | uint2 | rsvd0_mutex=0.5:4 | 0 |
| id | uint4 | id=0.3:0 |  |
| rsvd_nop | uint8 | rsvd0_nop=0.7:0 | 0 |
| rsvd_sbo | uint7 | rsvd1_sbo=1.7:1 | 0 |
| tgt | tgt(1) | tgt=0.0 |  |
| sbo_offset | uint8 | sbo_offset_7=1.0, sbo_offset_6_0=0.7:1 |  |
| dest | uint8 | dest_7_0=0.7:0 |  |
| coff | uint6mul4 | coff_7_2=1.7:2 |  |
| p_itr | persp_ctl(2) | p_itr=1.1:0 |  |
| woff_b2 | uint6mul4 | woff_b2_7_2=2.7:2 |  |
| ditr_mode | iter_mode(2) | ditr_mode=2.1:0 |  |
| itr_count_b3 | uint4_pos_wrap | itr_count_b3=3.7:4 |  |
| coff_idx_ctrl_b3 | idx_ctrl(2) | coff_idx_ctrl_b3=3.3:2 |  |
| woff_idx_ctrl_b3 | idx_ctrl(2) | woff_idx_ctrl_b3=3.1:0 |  |
| rsvd4_7_ditr | uint1 | rsvd4_7_ditr=4.7 | 0 |
| f16_b4 | bool | f16_b4=4.6 |  |
| rsvd4_5_ditr | uint2 | rsvd4_5_ditr=4.5:4 | 0 |
| sched_ctrl_b4 | sched_ctrl(2) | sched_ctrl_b4=4.3:2 |  |
| drc_b4 | uint1 | drc_b4=4.1 |  |
| sat | bool | sat=4.0 |  |
| texoff | uint6mul4 | texoff_7_2=2.7:2 |  |
| drc_b2 | uint1 | drc_b2=2.1 |  |
| itrsmp_mode1 | iter_mode1(1) | itrsmp_mode_0=2.0 |  |
| smpoff | uint6mul4 | smpoff_7_2=3.7:2 |  |
| dmn | dmn(2) | dmn=3.1:0 |  |
| woff_b4 | uint6mul4 | woff_b4_7_2=4.7:2 |  |
| proj | bool | proj=4.1 |  |
| ext5 | bool | ext5=5.7 |  |
| f16_b5 | bool | f16_b5=5.6 |  |
| sched_ctrl_b5 | sched_ctrl(2) | sched_ctrl_b5=5.5:4 |  |
| chan | uint2_pos_inc | chan=5.3:2 |  |
| nncoords | bool | nncoords=5.1 |  |
| fcnorm | bool | fcnorm=5.0 |  |
| ext6 | bool | ext6=6.7 |  |
| itr_count_b6 | uint4_pos_wrap | itr_count_b6=6.6:3 |  |
| comparison | bool | comparison=6.2 |  |
| rsvd6_itrsmp | uint2 | rsvd6_itrsmp=6.1:0 | 0 |
| rsvd7_itrsmp | uint3 | rsvd7_itrsmp=7.7:5 | 0 |
| coff_idx_ctrl_b7 | idx_ctrl(2) | coff_idx_ctrl_b7=7.4:3 |  |
| woff_idx_ctrl_b7 | idx_ctrl(2) | woff_idx_ctrl_b7=7.2:1 |  |
| itrsmp_mode | iter_mode(2) | itrsmp_mode_1=7.0, itrsmp_mode_0=2.0 |  |

Variants:

| Variant | Bytes | Fixed fields | Free fields |
|---------|------:|--------------|-------------|
| branch | 5 | rsvd_branch=0 (reserved) | link, bpred, abs, offset(branch_offset) |
| lapc | 0 | - | - |
| savl | 0 | - | - |
| cnd | 1 | rsvd_cnd=0 (reserved) | adjust, pcnd, cndinst |
| wop | 0 | - | - |
| wdf | 0 | - | - |
| mutex | 1 | rsvd_mutex=0 (reserved) | lr, id |
| nop | 1 | rsvd_nop=0 (reserved) | - |
| sbo | 2 | rsvd_sbo=0 (reserved) | tgt, offset(sbo_offset) |
| ditr | 5 | rsvd4_7_ditr=0 (reserved), rsvd4_5_ditr=0 (reserved) | dest, coff, p(p_itr), woff(woff_b2), mode(ditr_mode), count(itr_count_b3), coff_idx_ctrl(coff_idx_ctrl_b3), woff_idx_ctrl(woff_idx_ctrl_b3), f16(f16_b4), sched_ctrl(sched_ctrl_b4), drc(drc_b4), sat |
| itrsmp | 6 | ext5=0 | dest, coff, p(p_itr), texoff, drc(drc_b2), mode(itrsmp_mode1), smpoff, dmn, woff(woff_b4), proj, sat, f16(f16_b5), sched_ctrl(sched_ctrl_b5), chan, nncoords, fcnorm |
| itrsmp_ext | 7 | ext5=1, ext6=0, rsvd6_itrsmp=0 (reserved) | dest, coff, p(p_itr), texoff, drc(drc_b2), mode(itrsmp_mode1), smpoff, dmn, woff(woff_b4), proj, sat, f16(f16_b5), sched_ctrl(sched_ctrl_b5), chan, nncoords, fcnorm, count(itr_count_b6), comparison |
| itrsmp_ext2 | 8 | ext5=1, ext6=1, rsvd6_itrsmp=0 (reserved), rsvd7_itrsmp=0 (reserved) | dest, coff, p(p_itr), texoff, drc(drc_b2), smpoff, dmn, woff(woff_b4), proj, sat, f16(f16_b5), sched_ctrl(sched_ctrl_b5), chan, nncoords, fcnorm, count(itr_count_b6), comparison, coff_idx_ctrl(coff_idx_ctrl_b7), woff_idx_ctrl(woff_idx_ctrl_b7), mode(itrsmp_mode) |

