# Arm Mali v15 instruction encodings: enumerations

Companion to [MaliShaderIsa.md](MaliShaderIsa.md). Generated from Arm's machine-readable instruction description
(`isa-v15.xml`, Mesa commit 3a97c266). Each entry gives the architecture range of that version of the
enumeration and its values as `name=value`. A value marked `*` is a non-canonical spelling (an alias that decodes
to the same encoding as another name).

| Enumeration | Architecture | Values |
|---|---|---|
| D2_opcode2_wide_t | 15 | ADD=0, SUB=1, SEG_ADD=6, SHADD=7, MUL=10 |
| D3_opcode1_wide_t | 15 | SHIFT_BITWISE_I64=0 |
| MR01_job_signal_opcode2_t | 15 | DOORBELL=0, EUREKA=1, KABOOM=7 |
| MR01_opcode1_t | 15 | STORE=8, ST_MULTI=9, ATOM1=10, ATOM=11, JOB_SIGNAL=14, BARRIER=15 |
| MR2_src02_opcode1_t | 15 | ST_CHECKED_IMM=0, ST_CVT=2, BLEND=3 |
| MR3_opcode1_t | 15 | ST_TILE=0, ST_CHECKED=7 |
| MRW01_opcode1_t | 15 | ATOM_RETURN=9, ATOM_CMP_RETURN=10 |
| MRW_TEX_opcode1_t | 15 | TEX_SINGLE=2, TEX_GRADIENT=4, TEX_FETCH=5, TEX_GATHER=6 |
| MRW_TEX_top_2_bits_opcode1_t | 15 | TEX_DUAL=0, TEX_SINGLE=1, TEX_GATHER=3 |
| MW01_opcode1_t | 15 | LEA_BUF_IMM=2, LD_VAR_IMM=4, LD_VAR_FLAT=5, LD_VAR_SPECIAL=6, LOAD=8, LD_MULTI=9, ATOM1_RETURN=10, LD_VAR_FLAT_IMM=14, LD_GCLK=15 |
| MW2_opcode1_t | 15 | LD_VAR=0, ATTR_IMM=1, LD_PKA=2, LEA_PKA=3, LEA_BUF=6 |
| MW2_src02_opcode1_t | 15 | LD_CHECKED_IMM=0, LD_CVT=2 |
| MW3_opcode1_t | 15 | LD_TILE=0, ATTR=1, PIXEL_SHADER_FLOW=2, LD_CHECKED=7 |
| MW3_pixel_shader_flow_opcode2_t | 15 | ATEST=0, ZS_EMIT=1 |
| MW_VAR_TEX_opcode1_t | 15 | VAR_TEX_SINGLE=2, VAR_TEX_GRADIENT=4, VAR_TEX_GATHER=6 |
| MW_VAR_TEX_top_2_bits_opcode1_t | 15 | VAR_TEX_DUAL=0, VAR_TEX_SINGLE=1, VAR_TEX_GRADIENT=2, VAR_TEX_GATHER=3 |
| N01_opcode1_t | 15 | ZERO_OPERANDS=15 |
| N0_opcode2_t | 15 | NOP=0 |
| N1I_opcode1_t | 15 | BRANCH=0 |
| N2_opcode2_t | 15 | DISCARD=0, JUMP=15 |
| N3_opcode1_wide_t | 15 | JUMP_EX=0 |
| R01_opcode1_t | 15 | MOV=1, CONVERT=2, WMASK=5, FLOAT=8, FREXP=9, TABLE=12, FRCBRT=14 |
| R01_opcode_imm_t | 15 | NON_WIDE_IMM=0, ADD_IMM_V2F16=1, ADD_IMM_F32=2, ADD_IMM_V2I16=5, ADD_IMM_I32=6, AND_IMM_I32=8, OR_IMM_I32=9, XOR_IMM_I32=10 |
| R1_convert_opcode2_t | 15 | S8_TO_S32=0, V2S8_TO_V2S16=2, S16_TO_S32=4, S32_TO_F32=9, F16_TO_F32=11, F32_TO_S32=12, FROUND_F32=13, U8_TO_U32=16, V2U8_TO_V2U16=18, U16_TO_U32=20, U32_TO_F32=25, F32_TO_U32=28 |
| R1_float_opcode2_t | 15 | FLUSH_F32=0, FLUSH_V2F16=1 |
| R1_frcbrt_opcode2_t | 15 | FRCBRT_APPROX_A=0, FRCBRT_APPROX_B=1, FRCBRT_APPROX_C=2 |
| R1_frexp_opcode2_t | 15 | FREXPM_F32=0, FREXPE_F32=2 |
| R1_mov_opcode2_t | 15 | MOV=0, CLZ_U32=4, CLZ_V2U16=5, CLZ_V4U8=6, IABS_S32=8, IABS_V2S16=9, POPCOUNT=12, BITREV=13 |
| R1_table_opcode2_t | 15 | FRCP_F32=0, FRCP_F16=1, FRSQ_F32=2, FRSQ_F16=3, FSIN_TABLE=4, FCOS_TABLE=5, FSINCOS_OFFSET=6, FSQRT_F32=7, FLOGD_F32=8, FLOG_F16=9, FPCLASS_F32=10, FPCLASS_F16=11, FLOG_TABLE=12, FEXP_TABLE=13, FRCP_APPROX=14, FRSQ_APPROX=15, FLOG_F32=16, FEXPF_F32=17 |
| R1_wmask_opcode2_t | 15 | WMASK=0 |
| R2_fpow_opcode3_t | 15 | FPOW_SC_DET=0, FPOW_SC_APPLY=1, FPOW=3 |
| R2_opcode2_wide_t | 15 | ADD=0, SUB=1, MIN=2, MAX=3, MKVEC=5, LDEXP=6, FEXP=8, FADD_LSCALE=9, MUL=10, FPOW=13, TABLE=14, CLPER=15 |
| R2_table_opcode3_t | 15 | FATAN_ASSIST=0, FATAN_TABLE=1, FSINCOS=2 |
| R3_cmp_minmax3_opcode2_t | 15 | FCLAMP=1 |
| R3_cmp_misc_opcode2_t | 15 | CMP_MULTI=0 |
| R3_cmp_opcode1_t | 15 | CMP_OR=0, CMP_AND=1, MISC=2, MINMAX3=3 |
| R3_misc_opcode2_t | 15 | MULTI=0, CLPER_OR=1, MUX=2, MKVEC_V2I8=3, IDPADD_V4I8=4, MMUL=5, CUBEFACE1=12, CUBEFACE2=13, CUBE=15 |
| R3_multi_opcode3_t | 15 | IADDC=0, ISUBB=1 |
| R3_opcode1_wide_t | 15 | FMA=0, SHIFT_BITWISE=1, MISC=3 |
| R4_opcode1_t | 15 | FMA_RSCALE_F32=0, CSEL=1 |
| abs_m | 15 | none=0, abs=1 |
| access_load_m | 15 | none=0, istream=1, estream=2, force=3 |
| access_store_m | 15 | none=0, istream=1, estream=2, force=3 |
| atom1_operation_m | 15 | ainc=0, adec=1, aumax1=2, asmax1=3, aor1=4 |
| atom_memory_width_t | 15 | i32=0, i64=1 |
| atom_operation_m | 15 | aaddu=0, aadds=1, aadd=2, asmin=8, asmax=9, aumin=10, aumax=11, aand=12, aor=13, axor=14, axchg=15 |
| attr_opcode2_t | 15 | LD_ATTR=0, LD_TEX=1, LEA_ATTR=4, LEA_TEX=5 |
| branch_combine_m | 15 | none=0, h0=1, h1=2, and=3, lowbits=4 |
| branch_conservative_m | 15 | none=0, conservative=1 |
| branch_negate_m | 15 | none=0, not=1 |
| clamp_m | 15 | none=0, clamp_0_inf=1, clamp_m1_1=2, clamp_0_1=3 |
| clper_inactive_result_m | 15 | zero=0, umax=1, i1=2, v2i1=3, smin=4, smax=5, v2smin=6, v2smax=7, v4smin=8, v4smax=9, f1=10, v2f1=11, infn=12, inf=13, v2infn=14, v2inf=15 |
| clper_lane_op_m | 15 | none=0, xor=1, accumulate=2, shift=3, rotate=4, low=5, low_alt=6, prefix=7 |
| clper_or_lane_select_m | 15 | lanes04=0, lanes15=1, lanes26=2, lanes37=3, lanes8C=4, lanes9D=5, lanesAE=6, lanesBF=7 |
| clper_subgroup_size_m | 15 | subgroup2=0, subgroup4=1, subgroup8=2, subgroup16=3 |
| clz_mask_m | 15 | none=0, mask=1 |
| cmp_result_type_m | 15 | i1=0, f1=1, m1=2, c=3 |
| cmpf_m | 15 | eq=0, gt=1, ge=2, ne=3, lt=4, le=5, gtlt=6, total=7 |
| csel_opcode2_t | 15 | CSEL=0 |
| cube_coord_select_t | 15 | s=0, t=1 |
| data_type_32_16_8_t | 15 | u32=0, v2u16=1, s32=2, v2s16=3, f32=4, v2f16=5, v4u8=6, v4s8=7 |
| data_type_float_t | 15 | f32=0, v2f16=1 |
| data_type_int_t | 15 | i32=0, v2i16=1, v4i8=2, i64=3 |
| data_type_su_32_16_t | 15 | u32=0, v2u16=1, s32=2, v2s16=3 |
| dest_width_m | 15 | h0=1, h1=2, none=3 |
| dest_width_narrow_m | 15 | h01=0, h0=1, h1=2, none=3 |
| dest_width_replicate_m | 15 | h01=0, h0=1, h1=2, none=3 |
| dst0_operands_t | 15 | dst0_operands01=0, dst0_operands3=1, dst0_operands2=2, dst0_operands1imm=3 |
| dst64_operands_t | 15 | dst64_operands01=0, dst64_operands3=1, dst64_operands2_u64=2, dst64_operands2_s64=3 |
| encoded_sample_and_update_m | 15 | center_store=0, centroid_store=1, sample_store=2, explicit_store=3, center_clobber=4, sample_clobber=6, retrieve=7 |
| encoded_sample_position_none_m | 15 | center_or_none=0, centroid=1, sample=2, explicit=3 |
| encoded_update_mode_special_m | 15 | store=0, retrieve=1, clobber_or_none=3 |
| fau_special_index_page0_t | 15 | warp_id=2, framebuffer_size=4, atest_datum=5, sample=6, blend_descriptor_0=8, blend_descriptor_1=9, blend_descriptor_2=10, blend_descriptor_3=11, blend_descriptor_4=12, blend_descriptor_5=13, blend_descriptor_6=14, blend_descriptor_7=15 |
| fau_special_index_page1_t | 15 | thread_local_pointer=1, workgroup_local_pointer=3, resource_table_pointer=7 |
| fau_special_index_page3_t | 15 | lane_id=1, core_id=3, shader_output=4, prepass_state=5, pc=15 |
| fexp_adj_m | 15 | none=0, low=2 |
| flow_control_m | 15 | none=0, wait0=1, wait1=2, wait01=3, wait2=4, wait02=5, wait12=6, wait012=7, wait0126=8, wait=9, reconverge=10, wait_resource=12, discard=13, continue=14, end=15 |
| flush_ftz_m | 15 | none=0, ftz=1 |
| flush_inf_m | 15 | none=0, flush_inf=1 |
| flush_nan_m | 15 | none=0, flush_nan=1, quiet_nan=2 |
| fma_rscale_32_clamp_special_round_t | 15 | none=0, clamp_0_inf=1, clamp_m1_1=2, clamp_0_1=3, n_round_zero=4, n=5, left=6, n_add=7 |
| fma_rscale_32_round_m | 15 | none=0, round_zero=1 |
| fma_rscale_special_m | 15 | none=0, n=1, left=2, n_add=3 |
| fpow_sc_det_function_m | 15 | pow=0, powr=1 |
| frexp_special_m | 15 | none=0, sqrt=1, log=2 |
| iaddc_return_carry_m | 15 | none=0, c=1 |
| instruction_major_class_t | 15 | dst32_operands01=0, dst32_operands2=1, dst32_operands3=2, dst32_operands3cmp=3, dst32_operands4=4, misc=5, msg_group_a=6, msg_group_b=7 |
| instruction_misc_subclass_t | 15 | dst64=0, dst0=1 |
| instruction_msg_group_a_not_tex_operands_t | 15 | msg_operands01=0, msg_operands2_src02=1 |
| instruction_msg_group_a_subclass_t | 15 | is_not_tex=0, is_tex=1 |
| instruction_msg_group_b_subclass_t | 15 | msg_operands2=0, msg_operands3_or_var_tex=1 |
| instruction_msg_group_b_var_tex_or_buf_t | 15 | is_var_tex=0, is_var_tex_buf=1 |
| instruction_msg_operands3_or_var_tex_sr_control2_t | 15 | read=0, write_var_tex=1 |
| instruction_msg_operands3_or_var_tex_sr_control_t | 15 | write=0, read_or_write_var_tex=1 |
| instruction_msg_sr_control2_t | 15 | read=0, read_write=1 |
| instruction_msg_sr_control_t | 15 | write=0, read_or_read_write=1 |
| jump_address_mode_m | 15 | absolute=1 |
| jump_divergence_mode_m | 15 | none=0, diverge=1 |
| jump_stack_mode_m | 15 | return=0, call=1, none=2, replace=3 |
| lane16_m | 15 | h0=0, h1=1 |
| lane8_m | 15 | b0=0, b1=1, b2=2, b3=3 |
| lane_all_m | 15 | b0=0, b1=1, b2=2, b3=3, h0=4, h1=5, w0=6, d0=7 |
| lanes_int_m | 15 | b0123=0, b3210=1, b0101=2, b2323=3, b0000=4, b1111=5, b2222=6, b3333=7, b2301=8, b1032=9, b0011=10, b2233=11 |
| ld_gclk_source_m | 15 | cycle_counter=6, system_timestamp=7 |
| ld_var_buf_flat_format_m | 15 | flat32=2, flat16=3 |
| ld_var_buf_source_format_m | 15 | src_f32=2, src_f16=3 |
| ld_var_buf_variant_t | 15 | f32=0, f16=1 |
| ld_var_opcode_buf_t | 15 | ld_var=0, ld_var_buf=1 |
| ldexp_inf_m | 15 | none=0, inf=1, inf0=2 |
| load_lane_16_m | 15 | h0=0, h1=1, w0=2, d0=3 |
| ls_multi_sr_count_m | 15 | i32=0, i64=1, i96=2, i128=3, i160=4, i192=5, i224=6, i256=7, i288=8, i320=9, i352=10, i384=11, i416=12, i448=13, i480=14, i512=15, i544=16, i576=17, i608=18, i640=19, i672=20, i704=21, i736=22, i768=23, i800=24, i832=25, i864=26, i896=27, i928=28, i960=29, i992=30, i1024=31, i1056=32, i1088=33, i1120=34, i1152=35, i1184=36, i1216=37, i1248=38, i1280=39, i1312=40, i1344=41, i1376=42, i1408=43, i1440=44, i1472=45, i1504=46, i1536=47, i1568=48, i1600=49, i1632=50, i1664=51, i1696=52, i1728=53, i1760=54, i1792=55, i1824=56, i1856=57, i1888=58, i1920=59, i1952=60, i1984=61, i2016=62, i2048=63 |
| ls_z_last_read_m | 15 | none=0, last_read=1 |
| ls_z_stencil_m | 15 | none=0, z_stencil=1 |
| memory_width_large_t | 15 | i48=0, i64=1, i96=2, i128=3 |
| memory_width_small_t | 15 | i8=0, i16=1, i24=2, i32=3 |
| message_slot_narrow_index_m | 15 | slot0=0, slot1=1, slot2=2, slot7=3 |
| mmul_variant_t | 15 | MMUL_V4I8=0, MMUL_F32=1, MMUL_F16=2 |
| mux_cmpf_m | 15 | neg=0, int_zero=1, fp_zero=2, bit=3 |
| neg_m | 15 | none=0, neg=1 |
| not_m | 15 | none=0, not=1 |
| oob_mode_m | 15 | none=0, oob_ignore=1 |
| register_file_format_general_m | 15 | auto32=0, f32=2, f16=3, s32=4, s16=5, u32=6, u16=7 |
| round_extended_m | 15 | none=0, round_up=1, round_down=2, round_zero=3, round_na=4, round_odd=7 |
| round_integer_m | 15 | none=0, round_up=1, round_down=2, round_zero=3, round_na=4 |
| round_m | 15 | none=0, round_up=1, round_down=2, round_zero=3 |
| sample_position_none_m | 15 | center=0, centroid=1, sample=2, explicit=3, none=4 |
| saturate_m | 15 | none=0, sat=1 |
| segadd_preserve_null_m | 15 | none=0, preserve_null=1 |
| sem_m | 15 | nan_suppress=0, nan_propagate=1 |
| shift_bitwise_i16_lanes_m | 15 | b02=0, b00=4, b11=5, b22=6, b33=7, b01=10, b23=11 |
| shift_bitwise_i32_lanes_m | 15 | b0=4, b1=5, b2=6, b3=7 |
| shift_bitwise_opcode2_t | 15 | rshift_and=0, lshift_and=1, rrot_and=2, lrot_and=3, rshift_or=4, lshift_or=5, rrot_or=6, lrot_or=7, rshift_xor=8, lshift_xor=9, rrot_xor=10, arshift_xor=11, arshift_and=12, arshift_or=13, lrot_xor=14 |
| signedness_t | 15 | op_signed=0, op_unsigned=1 |
| small_constant_t | 15 | k0=0, k1n=1, k7FFFFFFF=2, kFAFCFDFE=3, k01000000=4, k80002000=5, k70605030=6, kC0B0A090=7, k03020100=8, k07060504=9, k0B0A0908=10, k0F0E0D0C=11, k13121110=12, k17161514=13, k1B1A1918=14, k1F1E1D1C=15, k1f=16, kr10f=17, krpif=18, kln2=19, kpif=20, kvgf=21, k65535f=22, k255f256f=23, k0fr10f=24, k0fr4f=25, k0fr2f=26, k0f1f=27, k0f2f=28, k0f4f=29, k0f8f=30, k0fpif=31 |
| sr_count_t | 15 | count0=0, count1=1, count2=2, count3=3, count4=4, count5=5, count6=6, count7=7 |
| sr_count_tex_t | 15 | count8=0, count1=1, count2=2, count3=3, count4=4, count5=5, count6=6, count7=7 |
| sr_write_count_t | 15 | write1=0, write2=1, write3=2, write4=3, write5=4, write6=5, write7=6, write8=7 |
| stencil_m | 15 | none=0, stencil=1 |
| submatrix_sel_m | 15 | f0=0, f1=1, none=2 |
| swiz8_2_full_m | 15 | b00=0, b10=1, b20=2, b30=3, b01=4, b11=5, b21=6, b31=7, b02=8, b12=9, b22=10, b32=11, b03=12, b13=13, b23=14, b33=15 |
| swiz_int_m | 15 | h00=0, h10=1, h01=2, h11=3, b00=4, b20=5, b02=6, b22=7, b11=8, b31=9, b13=10, b33=11, b01=12, b23=13 |
| swiz_m | 15 | h00=0, h10=1, h01=2, h11=3 |
| table_flog_mode_m | 15 | red=0, base2=1, natural=2 |
| table_flog_precision_m | 15 | none=0, high=1, low=2 |
| table_sincos_offset_m | 15 | none=0, offset=1 |
| table_sincos_operation_m | 15 | cos=0, sin=1 |
| table_sincos_scale_m | 15 | none=0, scale=1 |
| tex_array_enable_m | 15 | none=0, array=1 |
| tex_compare_enable_m | 15 | none=0, compare=1 |
| tex_coordinate_mode_m | 15 | float_coordinates=0, integer_coordinates=1 |
| tex_coordinate_or_derivative_m | 15 | none=0, force_delta=1, derivative=2 |
| tex_derivative_enable_m | 15 | none=0, derivative=1 |
| tex_dimensionality_m | 15 | tex1d=0, tex2d=1, tex3d=2, cube=3 |
| tex_dual_array_enable_m | 15 | none=0, array=1 |
| tex_dual_lod_mode_m | 15 | none=0, computed=1, computed_force_delta=3, explicit=4, computed_bias=5, grdesc=6, computed_bias_force_delta=7 |
| tex_dual_primary_width_m | 15 | primary_dst16=0, primary_f16=0*, primary_s16=0*, primary_u16=0*, primary_f32=1*, primary_s32=1*, primary_u32=1*, primary_dst32=1 |
| tex_dual_primary_write_mask_m | 15 | primary_r=1, primary_g=2, primary_rg=3, primary_b=4, primary_rb=5, primary_gb=6, primary_rgb=7, primary_a=8, primary_ra=9, primary_ga=10, primary_rga=11, primary_ba=12, primary_rba=13, primary_gba=14, primary_rgba=15 |
| tex_dual_secondary_width_m | 15 | secondary_dst16=0, secondary_f16=0*, secondary_s16=0*, secondary_u16=0*, secondary_f32=1*, secondary_s32=1*, secondary_u32=1*, secondary_dst32=1 |
| tex_dual_secondary_write_mask_m | 15 | secondary_r=1, secondary_rg=3, secondary_rgb=7, secondary_rgba=15 |
| tex_force_delta_enable_m | 15 | none=0, force_delta=1 |
| tex_gather_component_m | 15 | gather4_r=0, gather4_g=1, gather4_b=2, gather4_a=3 |
| tex_gradient_skip_m | 15 | none=0, skip=1 |
| tex_gradient_width_m | 15 | dst16=0, f16=0*, s16=0*, u16=0*, f32=1*, s32=1*, u32=1*, dst32=1 |
| tex_gradient_write_mask_m | 15 | r=1, g=2, rg=3, b=4, rb=5, gb=6, rgb=7, a=8, ra=9, ga=10, rga=11, ba=12, rba=13, gba=14, rgba=15 |
| tex_lod_bias_disable_m | 15 | none=0, disable_lod_bias=1 |
| tex_lod_clamp_disable_m | 15 | none=0, disable_lod_clamp=1 |
| tex_lod_mode_m | 15 | none=0, computed=1, computed_force_delta=3, explicit=4, computed_bias=5, grdesc=6, computed_bias_force_delta=7 |
| tex_projection_enable_m | 15 | none=0, project=1 |
| tex_skip_m | 15 | none=0, skip=1 |
| tex_texel_offset_m | 15 | none=0, texel_offset=1 |
| tex_texel_offset_si_m | 15 | none=0, texel_offset=1 |
| tex_wide_indices_enable_m | 15 | none=0, wide=1 |
| tex_width_m | 15 | dst16=0, f16=0*, s16=0*, u16=0*, f32=1*, s32=1*, u32=1*, dst32=1 |
| tex_write_mask_m | 15 | r=1, g=2, rg=3, b=4, rb=5, gb=6, rgb=7, a=8, ra=9, ga=10, rga=11, ba=12, rba=13, gba=14, rgba=15 |
| update_mode_m | 15 | store=0, retrieve=1, clobber=3 |
| update_mode_special_m | 15 | store=0, retrieve=1, clobber=3, none=4 |
| v4u8_m | 15 | none=0, v4u8=1 |
| var_tex_array_enable_m | 15 | none=0, array=1 |
| var_tex_buf_source_format_m | 15 | src_f32=0, src_f16=1 |
| var_tex_compare_enable_m | 15 | none=0, compare=1 |
| var_tex_dimensionality_m | 15 | tex1d=0, tex2d=1, tex3d=2, cube=3 |
| var_tex_dual_array_enable_m | 15 | none=0, array=1 |
| var_tex_dual_lod_mode_m | 15 | none=0, computed=1 |
| var_tex_lod_mode_m | 15 | none=0, computed=1 |
| var_tex_projection_enable_m | 15 | none=0, project=1 |
| varying_name_m | 15 | point=0, bary=1, frag_w=2, frag_z=3 |
| vecsize_varying_m | 15 | none=0, v2=1, v3=2, v4=3 |
| vertex_m | 15 | none=0, vertex0=1, vertex1=2, vertex2=3 |
| vertex_type_m | 15 | none=0, explicit_vertex=1 |
| widen_int_m | 15 | none=0, h0=2, h1=3, b0=4, b1=5, b2=6, b3=7, w0=8, w1=9 |
| widen_m | 15 | none=0, h0=1, h1=2 |
| z_m | 15 | none=0, z=1 |
