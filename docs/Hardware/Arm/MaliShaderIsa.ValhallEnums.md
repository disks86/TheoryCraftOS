# Arm Mali Valhall and fifth generation (v9 to v14) instruction encodings: enumerations

Companion to [MaliShaderIsa.md](MaliShaderIsa.md). Generated from Arm's machine-readable instruction description
(`isa-v9-v14.xml`, Mesa commit 3a97c266). Each entry gives the architecture range of that version of the
enumeration and its values as `name=value`. A value marked `*` is a non-canonical spelling (an alias that decodes
to the same encoding as another name).

| Enumeration | Architecture | Values |
|---|---|---|
| D1_mov_opcode2_t | 9 to 13 | NOT_OLD=14 |
| D1_opcode1_t | 9 to 13 | MOV=1 |
| D2_opcode2_t | 9 to 14 | ADD=0, SUB=1, SEG_ADD=6, SHADD=7, MUL=10 |
| D3_opcode1_t | 9 to 13 | SHIFT_BITWISE_I64=7 |
| D3_opcode1_t | 14 | LOGIC_SHIFT_I64=7 |
| M3_opcode1_t | 11 to 13 | MMUL_V4S8=0, MMUL_V4U8=1, MMUL_F32=2, MMUL_V2F16=3 |
| M3_opcode1_t | 14 | MMUL_V4S8=0, MMUL_V4U8=1, MMUL_F32=2, MMUL_V2F16=3, MMUL_F16=4 |
| N0_opcode1_t | 9 to 14 | NOP=0, DOORBELL=4, EUREKA=5, KABOOM=6 |
| N1_opcode1_t | 9 to 10 | BRANCH=15 |
| N1_opcode1_t | 11 to 14 | BRANCH=15 |
| N2_opcode1_t | 9 to 14 | DISCARD=0, JUMP=15 |
| N3_opcode1_t | 9 to 14 | JUMP_EX=15 |
| R1I_opcode1_t | 9 to 10 | ADD_IMM_I32=0, ADD_IMM_V2I16=1, ADD_IMM_V4I8=2, ADD_IMM_F32=4, ADD_IMM_V2F16=5 |
| R1I_opcode1_t | 11 to 14 | ADD_IMM_I32=0, ADD_IMM_V2I16=1, ADD_IMM_F32=4, ADD_IMM_V2F16=5, AND_IMM_I32=8, OR_IMM_I32=9, XOR_IMM_I32=10 |
| R1_convert_opcode2_t | 9 to 10 | S8_TO_S32=0, S8_TO_F32=1, V2S8_TO_V2S16=2, V2S8_TO_V2F16=3, S16_TO_S32=4, S16_TO_F32=5, V2S16_TO_V2F16=7, S32_TO_F32=9, F16_TO_S32=10, F16_TO_F32=11, F32_TO_S32=12, FROUND_F32=13, V2F16_TO_V2S16=14, FROUND_V2F16=15, U8_TO_U32=16, U8_TO_F32=17, V2U8_TO_V2U16=18, V2U8_TO_V2F16=19, U16_TO_U32=20, U16_TO_F32=21, V2U16_TO_V2F16=23, U32_TO_F32=25, F16_TO_U32=26, F32_TO_U32=28, V2F16_TO_V2U16=30 |
| R1_convert_opcode2_t | 11 to 13 | S8_TO_S32=0, V2S8_TO_V2S16=2, S16_TO_S32=4, S32_TO_F32=9, F16_TO_F32=11, F32_TO_S32=12, FROUND_F32=13, U8_TO_U32=16, V2U8_TO_V2U16=18, U16_TO_U32=20, U32_TO_F32=25, F32_TO_U32=28 |
| R1_convert_opcode2_t | 14 | I8_TO_I32=0, V2I8_TO_V2I16=2, I16_TO_I32=4, I32_TO_F32=9, F16_TO_F32=11, F32_TO_I32=12, FROUND_F32=13 |
| R1_float_opcode2_t | 9 to 10 | FLUSH_F32=0, FLUSH_V2F16=1, ILOGB_F32=4, ILOGB_V2F16=5, LOGB_F32=6, LOGB_V2F16=7 |
| R1_float_opcode2_t | 11 to 14 | FLUSH_F32=0, FLUSH_V2F16=1 |
| R1_frcbrt_opcode2_t | 9 to 14 | FRCBRT_APPROX_A=0, FRCBRT_APPROX_B=1, FRCBRT_APPROX_C=2 |
| R1_frexp_opcode2_t | 9 to 14 | FREXPM_F32=0, FREXPM_V2F16=1, FREXPE_F32=2, FREXPE_V2F16=3 |
| R1_mov_opcode2_t | 9 to 10 | MOV=0, CLZ_U32=4, CLZ_V2U16=5, CLZ_V4U8=6, IABS_S32=8, IABS_V2S16=9, IABS_V4S8=10, POPCOUNT=12, BITREV=13, NOT_OLD=14 |
| R1_mov_opcode2_t | 11 to 13 | MOV=0, CLZ_U32=4, CLZ_V2U16=5, CLZ_V4U8=6, IABS_S32=8, IABS_V2S16=9, POPCOUNT=12, BITREV=13, NOT_OLD=14 |
| R1_mov_opcode2_t | 14 | MOV=0, CLZ_U32=4, CLZ_V2U16=5, CLZ_V4U8=6, IABS_S32=8, IABS_V2S16=9, POPCOUNT=12, BITREV=13 |
| R1_opcode1_t | 9 to 14 | CONVERT=0, MOV=1, WMASK=5, FLOAT=8, FREXP=9, TABLE=12, FRCBRT=14 |
| R1_table_opcode2_t | 9 to 11 | FRCP_F32=0, FRCP_F16=1, FRSQ_F32=2, FRSQ_F16=3, FSIN_TABLE=4, FCOS_TABLE=5, FSINCOS_OFFSET=6, FLOGD_F32=8, FPCLASS_F32=10, FPCLASS_F16=11, FLOG_TABLE=12, FEXP_TABLE=13, FRCP_APPROX=14, FRSQ_APPROX=15 |
| R1_table_opcode2_t | 12 to 13 | FRCP_F32=0, FRCP_F16=1, FRSQ_F32=2, FRSQ_F16=3, FSIN_TABLE=4, FCOS_TABLE=5, FSINCOS_OFFSET=6, FLOGD_F32=8, FLOG_F16=9, FPCLASS_F32=10, FPCLASS_F16=11, FLOG_TABLE=12, FEXP_TABLE=13, FRCP_APPROX=14, FRSQ_APPROX=15 |
| R1_table_opcode2_t | 14 | FRCP_F32=0, FRCP_F16=1, FRSQ_F32=2, FRSQ_F16=3, FSIN_TABLE=4, FCOS_TABLE=5, FSINCOS_OFFSET=6, FSQRT_F32=7, FLOGD_F32=8, FLOG_F16=9, FPCLASS_F32=10, FPCLASS_F16=11, FLOG_TABLE=12, FEXP_TABLE=13, FRCP_APPROX=14, FRSQ_APPROX=15, FLOG_F32=16, FEXPF_F32=17 |
| R1_wmask_opcode2_t | 9 to 14 | WMASK=0 |
| R2_fpow_opcode3_t | 9 to 11 | FPOW_SC_DET=0, FPOW_SC_APPLY=1 |
| R2_fpow_opcode3_t | 12 to 14 | FPOW_SC_DET=0, FPOW_SC_APPLY=1, FPOW=3 |
| R2_opcode2_t | 9 to 10 | ADD=0, SUB=1, MIN=2, MAX=3, CONVERT=4, MKVEC=5, LDEXP=6, FEXP=8, FADD_LSCALE=9, MUL=10, HADD=11, FPOW=13, TABLE=14, CLPER=15 |
| R2_opcode2_t | 11 to 14 | ADD=0, SUB=1, MIN=2, MAX=3, MKVEC=5, LDEXP=6, FEXP=8, FADD_LSCALE=9, MUL=10, FPOW=13, TABLE=14, CLPER=15 |
| R2_table_opcode3_t | 9 to 13 | FATAN_ASSIST=0, FATAN_TABLE=1 |
| R2_table_opcode3_t | 14 | FATAN_ASSIST=0, FATAN_TABLE=1, FSINCOS=2 |
| R3A_opcode1_t | 9 to 14 | CUBEFACE1=0, CUBEFACE2=1, IDPADD_V4I8=2 |
| R3_multi_opcode3_t | 9 to 14 | IADDC=0, ISUBB=1 |
| R3_opcode1_t | 9 to 13 | MULTI=0, FMA_F32=2, FMA_V2F16=3, SHIFT_BITWISE_I32=4, SHIFT_BITWISE_V2I16=5, SHIFT_BITWISE_V4I8=6, MUX_I32=8, MUX_V2I16=9, MUX_V4I8=10, CUBE=12, MKVEC_V2I8=13 |
| R3_opcode1_t | 14 | MULTI=0, CLPER_OR=1, FMA_F32=2, FMA_V2F16=3, LOGIC_SHIFT_I32=4, LOGIC_SHIFT_V2I16=5, LOGIC_SHIFT_V4I8=6, MUX_I32=8, MUX_V2I16=9, MUX_V4I8=10, CUBE=12, MKVEC_V2I8=13 |
| R4_fmar_opcode1_t | 9 to 14 | FMA_RSCALE_F32=0 |
| S0_opcode1_t | 9 to 13 | LD_VAR_FLAT_IMM=1, LD_GCLK=4, BARRIER=5 |
| S0_opcode1_t | 14 | LD_VAR_BUF_FLAT_IMM=0, LD_VAR_FLAT_IMM=1, LD_GCLK=4, BARRIER=5 |
| S1_opcode1_t | 9 to 13 | LD_VAR_IMM=4, LD_VAR_FLAT=5, LD_VAR_SPECIAL=6, LD_VAR_BUF_IMM_F32=12, LD_VAR_BUF_IMM_F16=13, LEA_BUF_IMM=14 |
| S1_opcode1_t | 14 | LD_VAR_IMM=4, LD_VAR_FLAT=5, LD_VAR_SPECIAL=6, LD_VAR_BUF_IMM_F32=12, LD_VAR_BUF_IMM_F16=13, LEA_BUF_IMM=14, LD_VAR_BUF_FLAT=15 |
| S2RW_opcode1_t | 9 | ATOM_RETURN=0, TEX_FETCH=5, TEX_WEIGHTS=6, TEX_SINGLE=8, TEX_GATHER=9, TEX_GRADIENT=10, TEX_DUAL=15 |
| S2RW_opcode1_t | 10 | ATOM_RETURN=0, TEX_FETCH=5, TEX_SINGLE=8, TEX_GATHER=9, TEX_GRADIENT=10, TEX_DUAL=15 |
| S2RW_opcode1_t | 11 to 13 | ATOM_RETURN=0, TEX_FETCH=5, TEX_SINGLE=8, TEX_GATHER=9, TEX_GRADIENT=10, TEX_DUAL=15 |
| S2RW_opcode1_t | 14 | ATOM_RETURN=0, TEX_FETCH=5, TEX_SINGLE=8, TEX_GATHER=9, TEX_GRADIENT=10, TEX_DUAL=15 |
| S2_opcode1_t | 9 to 13 | LOAD=0, STORE=1, LD_VAR=4, LD_ATTR_IMM=6, LEA_ATTR_IMM=7, ATOM=8, ATOM1=9, LD_PKA=10, LEA_PKA=11, LD_VAR_BUF_F32=12, LD_VAR_BUF_F16=13, LEA_BUF=14 |
| S2_opcode1_t | 14 | LOAD=0, STORE=1, LD_MULTI=2, ST_MULTI=3, LD_VAR=4, LD_ATTR_IMM=6, LEA_ATTR_IMM=7, ATOM=8, ATOM1=9, LD_PKA=10, LEA_PKA=11, LD_VAR_BUF_F32=12, LD_VAR_BUF_F16=13, LEA_BUF=14 |
| S3A_opcode1_t | 9 to 14 | VAR_TEX_BUF_SINGLE=0, VAR_TEX_BUF_GATHER=1, VAR_TEX_BUF_GRADIENT=2, VAR_TEX_BUF_DUAL=7, VAR_TEX_SINGLE=8, VAR_TEX_GATHER=9, VAR_TEX_GRADIENT=10, VAR_TEX_DUAL=15 |
| S3_opcode1_t | 9 to 11 | LD_CVT=0, ST_CVT=1, LD_ATTR=6, LEA_ATTR=7, LD_TILE=8, ST_TILE=9, ATEST=13, ZS_EMIT=14, BLEND=15 |
| S3_opcode1_t | 12 to 14 | LD_CVT=0, ST_CVT=1, LD_CHECKED_IMM=2, ST_CHECKED_IMM=3, LD_ATTR=6, LEA_ATTR=7, LD_TILE=8, ST_TILE=9, ATEST=13, ZS_EMIT=14, BLEND=15 |
| S4_opcode1_t | 12 to 14 | LD_CHECKED=2, ST_CHECKED=3 |
| abs_m | 9 to 14 | none=0, abs=1 |
| access_load_m | 9 to 14 | none=0, istream=1, estream=2, force=3 |
| access_store_m | 9 to 14 | none=0, istream=1, estream=2, force=3 |
| atom1_operation_m | 9 to 14 | ainc=0, adec=1, aumax1=2, asmax1=3, aor1=4 |
| atom_compare_t | 9 to 14 | no_compare=0, compare=1 |
| atom_operation_m | 9 to 14 | aaddu=0, aadds=1, aadd=2, asmin=8, asmax=9, aumin=10, aumax=11, aand=12, aor=13, axor=14, axchg=15 |
| bitwise_operation_t | 9 to 14 | and=0, or=1, xor=2 |
| branch_combine_m | 9 to 14 | none=0, h0=1, h1=2, and=3, lowbits=4 |
| branch_conservative_m | 9 to 14 | none=0, conservative=1 |
| branch_negate_m | 9 to 14 | none=0, not=1 |
| clamp_m | 9 to 14 | none=0, clamp_0_inf=1, clamp_m1_1=2, clamp_0_1=3 |
| clper_inactive_result_m | 9 to 14 | zero=0, umax=1, i1=2, v2i1=3, smin=4, smax=5, v2smin=6, v2smax=7, v4smin=8, v4smax=9, f1=10, v2f1=11, infn=12, inf=13, v2infn=14, v2inf=15 |
| clper_lane_op_m | 9 to 13 | none=0, xor=1, accumulate=2, shift=3, rotate=4 |
| clper_lane_op_m | 14 | none=0, xor=1, accumulate=2, shift=3, rotate=4, low=5, low_alt=6, prefix=7 |
| clper_or_lane_select_m | 14 | lanes04=0, lanes15=1, lanes26=2, lanes37=3, lanes8C=4, lanes9D=5, lanesAE=6, lanesBF=7 |
| clper_subgroup_size_m | 9 to 14 | subgroup2=0, subgroup4=1, subgroup8=2, subgroup16=3 |
| clz_mask_m | 9 to 14 | none=0, mask=1 |
| cmp_combine_t | 9 to 14 | or=0, and=1, multi=2 |
| cmp_result_type_m | 9 to 14 | i1=0, f1=1, m1=2, c=3 |
| cmpf_m | 9 to 14 | eq=0, gt=1, ge=2, ne=3, lt=4, le=5, gtlt=6, total=7 |
| cube_coord_select_t | 9 to 14 | s=0, t=1 |
| data_type_t | 9 to 14 | u32=0, v2u16=1, v4u8=2, u64=3, f32=4, v2f16=5, f16=6, f64=7, s32=8, v2s16=9, v4s8=10, s64=11 |
| dest_width_m | 9 to 14 | h0=1, h1=2, none=3 |
| dest_width_narrow_m | 9 to 14 | h01=0, h0=1, h1=2, none=3 |
| dest_width_replicate_m | 11 to 14 | h01=0, h0=1, h1=2, none=3 |
| dest_width_single_lane_16_bit_m | 9 to 10 | h0=1, h1=2, none=3 |
| encoded_sample_and_update_m | 9 to 14 | center_store=0, centroid_store=1, sample_store=2, explicit_store=3, center_clobber=4, sample_clobber=6, retrieve=7 |
| encoded_sample_position_none_m | 9 to 14 | center_or_none=0, centroid=1, sample=2, explicit=3 |
| encoded_update_mode_special_m | 9 to 13 | clobber_or_none=3 |
| encoded_update_mode_special_m | 14 | store=0, retrieve=1, clobber_or_none=3 |
| fadd_sticky_m | 9 to 14 | none=0, sticky=1 |
| fau_special_index_page0_t | 9 to 14 | warp_id=2, framebuffer_size=4, atest_datum=5, sample=6, blend_descriptor_0=8, blend_descriptor_1=9, blend_descriptor_2=10, blend_descriptor_3=11, blend_descriptor_4=12, blend_descriptor_5=13, blend_descriptor_6=14, blend_descriptor_7=15 |
| fau_special_index_page1_t | 9 to 14 | thread_local_pointer=1, workgroup_local_pointer=3, resource_table_pointer=7 |
| fau_special_index_page3_t | 9 to 11 | lane_id=1, core_id=3, pc=15 |
| fau_special_index_page3_t | 12 | lane_id=1, core_id=3, shader_output=4, pc=15 |
| fau_special_index_page3_t | 13 to 14 | lane_id=1, core_id=3, shader_output=4, prepass_state=5, pc=15 |
| fexp_adj_m | 9 to 14 | none=0, low=2 |
| flow_control_m | 9 | none=0, wait0=1, wait1=2, wait01=3, wait2=4, wait02=5, wait12=6, wait012=7, wait0126=8, wait=9, reconverge=10, discard=13, end=15 |
| flow_control_m | 10 to 13 | none=0, wait0=1, wait1=2, wait01=3, wait2=4, wait02=5, wait12=6, wait012=7, wait0126=8, wait=9, reconverge=10, wait_resource=12, discard=13, end=15 |
| flow_control_m | 14 | none=0, wait0=1, wait1=2, wait01=3, wait2=4, wait02=5, wait12=6, wait012=7, wait0126=8, wait=9, reconverge=10, wait_resource=12, discard=13, continue=14, end=15 |
| flush_ftz_m | 9 to 14 | none=0, ftz=1 |
| flush_inf_m | 9 to 14 | none=0, flush_inf=1 |
| flush_nan_m | 9 to 14 | none=0, flush_nan=1, quiet_nan=2 |
| fma_rscale_round_m | 9 to 14 | none=0, round_zero=1 |
| fma_rscale_special_32_m | 9 to 14 | none=0, n=1, left=2, n_add=3 |
| fpow_sc_det_function_m | 9 to 14 | pow=0, powr=1 |
| frexp_special_m | 9 to 14 | none=0, sqrt=1, log=2 |
| hadd_round_m | 9 to 10 | round_down=0, round_up=1 |
| iaddc_return_carry_m | 9 to 14 | none=0, c=1 |
| instruction_class_t | 9 to 13 | N0=0, N1=1, N2=2, N3=3, S0=4, S1=5, S2=6, S3=7, R0=8, R1=9, R2=10, R3=11, R3A=12, S2X=14, R3_CMP=15, M3=16, R1I=17, S2RW=18, S3A=19, R4_CSEL=21, R4_FMAR=22, S4=23, D1=25, D2=26, D3=27, D3_CMP=31 |
| instruction_class_t | 14 | N0=0, N1=1, N2=2, N3=3, S0=4, S1=5, S2=6, S3=7, R0=8, R1=9, R2=10, R3=11, R3A=12, R2A=13, S2X=14, R3_CMP=15, M3=16, R1I=17, S2RW=18, S3A=19, R4_CSEL=21, R4_FMAR=22, S4=23, D1=25, D2=26, D3=27, D3_CMP=31 |
| jump_address_mode_m | 9 to 10 | relative=0, absolute=1 |
| jump_address_mode_m | 11 to 14 | absolute=1 |
| jump_divergence_mode_m | 9 to 14 | none=0, diverge=1 |
| jump_stack_mode_m | 9 to 14 | return=0, call=1, none=2, replace=3 |
| lane16_m | 9 to 14 | h0=0, h1=1 |
| lane8_m | 9 to 14 | b0=0, b1=1, b2=2, b3=3 |
| lane_all_m | 9 to 14 | b0=0, b1=1, b2=2, b3=3, h0=4, h1=5, w0=6, d0=7 |
| lanes_int_m | 9 to 14 | b0123=0, b3210=1, b0101=2, b2323=3, b0000=4, b1111=5, b2222=6, b3333=7, b2301=8, b1032=9, b0011=10, b2233=11 |
| ld_attr_descriptor_type_t | 9 to 14 | attribute=0, texture_u16=1 |
| ld_gclk_source_m | 9 to 14 | cycle_counter=6, system_timestamp=7 |
| ld_var_buf_encoded_update_mode_none_m | 9 to 13 | store=0, retrieve_or_none=1, clobber=3 |
| ld_var_buf_flat_format_m | 14 | flat32=2, flat16=3 |
| ld_var_buf_source_format_m | 9 to 13 | src_flat32=0, src_flat16=1, src_f32=2, src_f16=3 |
| ld_var_buf_source_format_m | 14 | src_f32=2, src_f16=3 |
| ldexp_inf_m | 9 to 14 | none=0, inf=1, inf0=2 |
| ldexp_round_m | 9 to 13 | none=0, round_up=1, round_down=2, round_zero=3, round_na=4 |
| load_lane_16_m | 9 to 14 | h0=0, h1=1, w0=2, d0=3 |
| load_lane_32_m | 9 to 14 | none=0, d0=1 |
| ls_multi_sr_count_m | 14 | i32=0, i64=1, i96=2, i128=3, i160=4, i192=5, i224=6, i256=7, i288=8, i320=9, i352=10, i384=11, i416=12, i448=13, i480=14, i512=15, i544=16, i576=17, i608=18, i640=19, i672=20, i704=21, i736=22, i768=23, i800=24, i832=25, i864=26, i896=27, i928=28, i960=29, i992=30, i1024=31, i1056=32, i1088=33, i1120=34, i1152=35, i1184=36, i1216=37, i1248=38, i1280=39, i1312=40, i1344=41, i1376=42, i1408=43, i1440=44, i1472=45, i1504=46, i1536=47, i1568=48, i1600=49, i1632=50, i1664=51, i1696=52, i1728=53, i1760=54, i1792=55, i1824=56, i1856=57, i1888=58, i1920=59, i1952=60, i1984=61, i2016=62, i2048=63 |
| ls_z_last_read_m | 11 to 14 | none=0, last_read=1 |
| ls_z_stencil_m | 9 to 14 | none=0, z_stencil=1 |
| memory_width_large_t | 14 | i48=0, i64=1, i96=2, i128=3 |
| memory_width_small_t | 14 | i8=0, i16=1, i24=2, i32=3 |
| memory_width_t | 9 to 14 | i8=0, i16=1, i24=2, i32=3, i48=4, i64=5, i96=6, i128=7 |
| message_slot_index_m | 9 to 14 | slot0=0, slot1=1, slot2=2, slot7=7 |
| mux_cmpf_m | 9 to 14 | neg=0, int_zero=1, fp_zero=2, bit=3 |
| neg_m | 9 to 14 | none=0, neg=1 |
| not_m | 9 to 14 | none=0, not=1 |
| oob_mode_m | 14 | none=0, oob_ignore=1 |
| register_file_format_general_m | 9 to 14 | auto32=0, f32=2, f16=3, s32=4, s16=5, u32=6, u16=7 |
| round_extended_m | 9 to 14 | none=0, round_up=1, round_down=2, round_zero=3, round_na=4 |
| round_integer_m | 9 to 14 | none=0, round_up=1, round_down=2, round_zero=3, round_na=4 |
| round_m | 9 to 14 | none=0, round_up=1, round_down=2, round_zero=3 |
| sample_position_m | 9 to 13 | center=0, centroid=1, sample=2, explicit=3 |
| sample_position_none_m | 9 to 14 | center=0, centroid=1, sample=2, explicit=3, none=4 |
| saturate_m | 9 to 14 | none=0, sat=1 |
| segadd_preserve_null_m | 9 to 14 | none=0, preserve_null=1 |
| sem_m | 9 to 14 | nan_suppress=0, nan_propagate=1 |
| shift_bitwise_i16_lanes_m | 9 to 14 | b02=0, b00=4, b11=5, b22=6, b33=7, b01=10, b23=11 |
| shift_bitwise_i32_lanes_m | 9 to 14 | b0=4, b1=5, b2=6, b3=7 |
| shift_operation_t | 9 to 14 | rshift=0, lshift=1, rrot=2, lrot=3, arshift=4 |
| sign_extend_or_none_compressed_encoding_m | 9 to 14 | sext=0, zext_or_none=1 |
| sign_extend_or_none_m | 9 to 14 | sext=0, zext=1, none=2 |
| signedness_t | 9 to 14 | op_signed=0, op_unsigned=1 |
| small_constant_t | 9 to 10 | k0=0, k1n=1, k7FFFFFFF=2, kFAFCFDFE=3, k01000000=4, k80002000=5, k70605030=6, kC0B0A090=7, k03020100=8, k07060504=9, k0B0A0908=10, k0F0E0D0C=11, k13121110=12, k17161514=13, k1B1A1918=14, k1F1E1D1C=15, k1f=16, kr10f=17, krpif=18, kln2=19, kpif=20, k_SPARE=21, k65535f=22, k255f256f=23, k0fr10f=24, k0fr4f=25, k0fr2f=26, k0f1f=27, k0f2f=28, k0f4f=29, k0f8f=30, k0fpif=31 |
| small_constant_t | 11 to 14 | k0=0, k1n=1, k7FFFFFFF=2, kFAFCFDFE=3, k01000000=4, k80002000=5, k70605030=6, kC0B0A090=7, k03020100=8, k07060504=9, k0B0A0908=10, k0F0E0D0C=11, k13121110=12, k17161514=13, k1B1A1918=14, k1F1E1D1C=15, k1f=16, kr10f=17, krpif=18, kln2=19, kpif=20, kvgf=21, k65535f=22, k255f256f=23, k0fr10f=24, k0fr4f=25, k0fr2f=26, k0f1f=27, k0f2f=28, k0f4f=29, k0f8f=30, k0fpif=31 |
| sr_control_t | 9 to 14 | read=1, write=2, read_write=3 |
| sr_count_t | 9 to 14 | count0=0, count1=1, count2=2, count3=3, count4=4, count5=5, count6=6, count7=7 |
| sr_count_tex_t | 9 to 14 | count8=0, count1=1, count2=2, count3=3, count4=4, count5=5, count6=6, count7=7 |
| sr_write_count_t | 9 to 14 | write1=0, write2=1, write3=2, write4=3, write5=4, write6=5, write7=6, write8=7 |
| stencil_m | 9 to 14 | none=0, stencil=1 |
| submatrix_sel_m | 11 to 14 | f0=0, f1=1, none=2 |
| swiz8_2_full_m | 9 to 14 | b00=0, b10=1, b20=2, b30=3, b01=4, b11=5, b21=6, b31=7, b02=8, b12=9, b22=10, b32=11, b03=12, b13=13, b23=14, b33=15 |
| swiz_int_m | 9 to 14 | h00=0, h10=1, h01=2, h11=3, b00=4, b20=5, b02=6, b22=7, b11=8, b31=9, b13=10, b33=11, b01=12, b23=13 |
| swiz_m | 9 to 14 | h00=0, h10=1, h01=2, h11=3 |
| table_flog_mode_m | 9 to 14 | red=0, base2=1, natural=2 |
| table_flog_precision_m | 9 to 14 | none=0, high=1, low=2 |
| table_sincos_offset_m | 9 to 14 | none=0, offset=1 |
| table_sincos_operation_m | 14 | cos=0, sin=1 |
| table_sincos_scale_m | 9 to 14 | none=0, scale=1 |
| tex_array_enable_m | 9 to 14 | none=0, array=1 |
| tex_compare_enable_m | 9 to 14 | none=0, compare=1 |
| tex_coordinate_mode_m | 9 to 14 | float_coordinates=0, integer_coordinates=1 |
| tex_coordinate_or_derivative_m | 9 | none=0, derivative=2 |
| tex_coordinate_or_derivative_m | 10 to 14 | none=0, force_delta=1, derivative=2 |
| tex_derivative_enable_m | 9 to 14 | none=0, derivative=1 |
| tex_dimensionality_m | 9 to 14 | tex1d=0, tex2d=1, tex3d=2, cube=3 |
| tex_dual_array_enable_m | 9 to 14 | none=0, array=1 |
| tex_dual_lod_mode_m | 9 | none=0, computed=1, explicit=4, computed_bias=5, grdesc=6 |
| tex_dual_lod_mode_m | 10 to 14 | none=0, computed=1, computed_force_delta=3, explicit=4, computed_bias=5, grdesc=6, computed_bias_force_delta=7 |
| tex_dual_primary_width_m | 9 to 14 | primary_dst16=0, primary_f16=0*, primary_s16=0*, primary_u16=0*, primary_f32=1*, primary_s32=1*, primary_u32=1*, primary_dst32=1 |
| tex_dual_primary_write_mask_m | 9 to 14 | primary_r=1, primary_g=2, primary_rg=3, primary_b=4, primary_rb=5, primary_gb=6, primary_rgb=7, primary_a=8, primary_ra=9, primary_ga=10, primary_rga=11, primary_ba=12, primary_rba=13, primary_gba=14, primary_rgba=15 |
| tex_dual_secondary_width_m | 9 to 14 | secondary_dst16=0, secondary_f16=0*, secondary_s16=0*, secondary_u16=0*, secondary_f32=1*, secondary_s32=1*, secondary_u32=1*, secondary_dst32=1 |
| tex_dual_secondary_write_mask_m | 9 to 14 | secondary_r=1, secondary_rg=3, secondary_rgb=7, secondary_rgba=15 |
| tex_footprint_m | 9 | footprint_2x2=0 |
| tex_force_delta_enable_m | 10 to 14 | none=0, force_delta=1 |
| tex_gather_component_m | 9 to 14 | gather4_r=0, gather4_g=1, gather4_b=2, gather4_a=3 |
| tex_gradient_skip_m | 9 to 14 | none=0, skip=1 |
| tex_gradient_width_m | 9 to 14 | dst16=0, f16=0*, s16=0*, u16=0*, f32=1*, s32=1*, u32=1*, dst32=1 |
| tex_gradient_write_mask_m | 9 to 14 | r=1, g=2, rg=3, b=4, rb=5, gb=6, rgb=7, a=8, ra=9, ga=10, rga=11, ba=12, rba=13, gba=14, rgba=15 |
| tex_lod_bias_disable_m | 9 to 14 | none=0, disable_lod_bias=1 |
| tex_lod_clamp_disable_m | 9 to 14 | none=0, disable_lod_clamp=1 |
| tex_lod_mode_m | 9 | none=0, computed=1, explicit=4, computed_bias=5, grdesc=6 |
| tex_lod_mode_m | 10 to 14 | none=0, computed=1, computed_force_delta=3, explicit=4, computed_bias=5, grdesc=6, computed_bias_force_delta=7 |
| tex_projection_enable_m | 11 to 14 | none=0, project=1 |
| tex_skip_m | 9 to 14 | none=0, skip=1 |
| tex_texel_offset_m | 9 to 14 | none=0, texel_offset=1 |
| tex_texel_offset_si_m | 9 to 14 | none=0, texel_offset=1 |
| tex_wide_indices_enable_m | 9 to 14 | none=0, wide=1 |
| tex_width_m | 9 to 14 | dst16=0, f16=0*, s16=0*, u16=0*, f32=1*, s32=1*, u32=1*, dst32=1 |
| tex_write_mask_m | 9 to 14 | r=1, g=2, rg=3, b=4, rb=5, gb=6, rgb=7, a=8, ra=9, ga=10, rga=11, ba=12, rba=13, gba=14, rgba=15 |
| update_mode_m | 9 to 14 | store=0, retrieve=1, clobber=3 |
| update_mode_none_m | 9 to 13 | store=0, retrieve=1, clobber=3, none=4 |
| update_mode_special_m | 9 to 13 | clobber=3, none=4 |
| update_mode_special_m | 14 | store=0, retrieve=1, clobber=3, none=4 |
| v4u8_m | 14 | none=0, v4u8=1 |
| var_tex_array_enable_m | 9 to 14 | none=0, array=1 |
| var_tex_buf_source_format_m | 9 | src_f32=0 |
| var_tex_buf_source_format_m | 10 to 14 | src_f32=0, src_f16=1 |
| var_tex_compare_enable_m | 9 to 14 | none=0, compare=1 |
| var_tex_dimensionality_m | 9 to 10 | tex1d=0, tex2d=1, tex3d=2 |
| var_tex_dimensionality_m | 11 to 14 | tex1d=0, tex2d=1, tex3d=2, cube=3 |
| var_tex_dual_array_enable_m | 9 to 14 | none=0, array=1 |
| var_tex_dual_lod_mode_m | 9 to 14 | none=0, computed=1 |
| var_tex_lod_mode_m | 9 to 14 | none=0, computed=1 |
| var_tex_projection_enable_m | 11 to 14 | none=0, project=1 |
| varying_name_m | 9 to 13 | point=0, frag_w=2, frag_z=3 |
| varying_name_m | 14 | point=0, bary=1, frag_w=2, frag_z=3 |
| vecsize_varying_m | 9 to 14 | none=0, v2=1, v3=2, v4=3 |
| vertex_m | 14 | none=0, vertex0=1, vertex1=2, vertex2=3 |
| vertex_type_m | 14 | none=0, explicit_vertex=1 |
| widen_int_m | 9 to 14 | none=0, h0=2, h1=3, b0=4, b1=5, b2=6, b3=7, w0=8, w1=9 |
| widen_m | 9 to 14 | none=0, h0=1, h1=2 |
| z_m | 9 to 14 | none=0, z=1 |
