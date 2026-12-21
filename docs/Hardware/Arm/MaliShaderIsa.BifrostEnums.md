# Arm Mali Bifrost (v6, v7) instruction encodings: enumerations

Companion to [MaliShaderIsa.md](MaliShaderIsa.md). Generated from Arm's machine-readable instruction description
(`isa-v6-v7.xml`, Mesa commit 3a97c266). Each entry gives the architecture range of that version of the
enumeration and its values as `name=value`. Unlike the v9 to v14 and v15 descriptions, the v6/v7 description marks
no spelling as an alias, and no enumeration in it gives two names the same value, so every name here is the one
spelling of its value.

| Enumeration | Architecture | Values |
|---|---|---|
| abs_m | 6.1 to 7.4 | none=0, abs=1 |
| atomc_mux_64_operation_return_m | 6.1 to 7.4 | ainc=0, adec=1, aumax1=2, asmax1=3, aor1=4 |
| atomc_mux_operation_noreturn_m | 6.1 to 7.4 | ainc=0, adec=1, aumax1=2, asmax1=3, aor1=4 |
| atomc_mux_operation_return_m | 6.1 to 7.4 | ainc=0, adec=1, aumax1=2, asmax1=3, aor1=4 |
| atomc_operation_i32_m | 6.1 to 7.4 | aadd=2, asmin=8, asmax=9, aumin=10, aumax=11, aand=12, aor=13, axor=14 |
| atomc_operation_i64_m | 6.1 to 7.4 | aaddu=0, aadds=1, aadd=2, asmin=8, asmax=9, aumin=10, aumax=11, aand=12, aor=13, axor=14 |
| atomic_mem_segment_m | 6.1 to 7.4 | none=0, wgl=1 |
| branchc_combine_m | 6.1 to 7.4 | any=0, all=1 |
| bytes_m | 6.1 to 7.4 | none=0, bytes=1 |
| clamp_fabs_m | 6.1 to 7.4 | none=0, clamp_0_inf=1, clamp_m1_1=2, clamp_0_1=3 |
| clamp_m | 6.1 to 7.4 | none=0, clamp_0_inf=1, clamp_m1_1=2, clamp_0_1=3 |
| clper_inactive_result_m | 7.2 to 7.4 | zero=0, umax=1, i1=2, v2i1=3, smin=4, smax=5, v2smin=6, v2smax=7, v4smin=8, v4smax=9, f1=10, v2f1=11, infn=12, inf=13, v2infn=14, v2inf=15 |
| clper_lane_op_m | 7.2 to 7.4 | none=0, xor=1, accumulate=2, shift=3 |
| clper_subgroup_size_m | 7.2 to 7.4 | subgroup2=0, subgroup4=1, subgroup8=2 |
| cmp_result_m | 6.1 to 7.4 | i1=0, f1=1, m1=2 |
| cmpf_eq_ne_m | 6.1 to 7.4 | eq=0, ne=1 |
| cmpf_gt_ge_m | 6.1 to 7.4 | gt=0, ge=1 |
| cmpf_less_greater_m | 6.1 to 7.4 | gt=0, ge=1, lt=2, le=3 |
| cmpf_m | 6.1 to 7.4 | eq=0, gt=1, ge=2, ne=3, lt=4, le=5 |
| exact_m | 6.1 to 7.4 | none=0, exact=1 |
| extend_or_none_m | 6.1 to 7.4 | none=0, sext=1, zext=2 |
| extend_z0_s1_m | 6.1 to 7.4 | zext=0, sext=1 |
| fadd_rscale_clamp_m | 6.1 to 7.4 | none=0, clamp_0_1=1 |
| fadd_rscale_round_m | 6.1 to 7.4 | none=0, round_up=1, round_down=2, round_zero=3, round_na=4 |
| fadd_rscale_special_m | 6.1 to 7.4 | none=0, n=1 |
| fcmpf_full_m | 6.1 to 7.4 | eq=0, gt=1, ge=2, ne=3, lt=4, le=5, gtlt=6, total=7 |
| fexp_adj_m | 6.1 to 7.4 | none=0, small=1, low=2 |
| flat_fnc_m | 6.1 to 7.4 | none=3, and=6, or=7 |
| fma_rscale_clamp_m | 6.1 to 7.4 | none=0, clamp_0_inf=1, clamp_m1_1=2, clamp_0_1=3 |
| fma_rscale_round_m | 6.1 to 7.4 | none=0, round_zero=1 |
| fma_rscale_special_32_m | 6.1 to 7.4 | none=0, n=1, left=2, scale16=3 |
| fma_rscale_special_m | 6.1 to 7.4 | none=0, n=1, left=2 |
| fpow_cs_det_function_m | 6.1 to 7.4 | pow=0, powr=1, pown=2, rootn=3 |
| h3_m | 6.1 to 7.4 | none=0, h3=1 |
| hadd_round_m | 6.1 to 7.4 | round_down=0, round_up=1 |
| icmp_result_m | 6.1 to 7.4 | i1=0, m1=1 |
| imuld_thread_m | 7.2 to 7.4 | even=0, odd=1 |
| jump_ex_stack_m | 6.1 to 7.4 | return=0, call=1, none=2, replace=3 |
| jump_ex_test_m | 6.1 to 7.4 | z=0, nz=1 |
| l3_m | 6.1 to 7.4 | none=0, l3=1 |
| lane16_fpow_sc_det_m | 6.1 to 7.4 | h0=0, h1=1, none=2 |
| lane16_m | 6.1 to 7.4 | h0=0, h1=1 |
| lane32_m | 6.1 to 7.4 | w0=0, w1=1 |
| lane8_m | 6.1 to 7.4 | b0=0, b1=1, b2=2, b3=3 |
| lane8_m_restrict_02 | 6.1 to 7.4 | b0=0, b2=1 |
| ld_gclk_source_m | 6.1 to 7.4 | system_timestamp=6, cycle_counter=7 |
| ld_var_flat_register_file_format_m | 6.1 to 7.4 | f32=0, f16=1, u32=2, s32=3, auto=4 |
| ld_var_not_flat_register_file_format_m | 6.1 to 7.4 | f32=0, f16=1, auto=2 |
| ldexp_round_m | 6.1 to 7.4 | none=0, round_up=1, round_down=2, round_zero=3, round_na=4, inf=6, inf0=7 |
| lea_tex_format_m | 6.1 to 7.4 | u16=0, u32=1 |
| load_lane_16_m | 6.1 to 7.4 | h0=0, h1=1, w0=2, d0=3 |
| load_lane_32_m | 6.1 to 7.4 | none=0, d0=1 |
| load_lane_8_m | 6.1 to 7.4 | b0=0, b1=1, b2=2, b3=3, h0=4, h1=5, w0=6, d0=7 |
| log_m | 6.1 to 7.4 | none=0, log=1 |
| ls_z_stencil_m | 6.1 to 7.4 | none=0, z_stencil=1 |
| mask_m | 6.1 to 7.4 | none=0, mask=1 |
| mux_cmpf8_m | 6.1 to 7.4 | neg=0, int_zero=1 |
| mux_cmpf_m | 6.1 to 7.4 | neg=0, int_zero=1, fp_zero=2, bit=3 |
| negate_m | 6.1 to 7.4 | none=0, neg=1 |
| not_enc10_m | 6.1 to 7.4 | not=0, none=1 |
| not_m | 6.1 to 7.4 | none=0, not=1 |
| not_result_enc10_m | 6.1 to 7.4 | not=0, none=1 |
| not_result_m | 6.1 to 7.4 | none=0, not=1 |
| range_m | 6.1 to 7.4 | range=0, none=1 |
| regblock_add_register_t | 6.2 to 7.4 | s0=0, s1=1, s2=2 |
| regblock_add_t | 6.1 to 7.4 | s0=0, s1=1, s2=2, fr=3, ul=4, uh=5, pf=6, pa=7 |
| regblock_fma_01_notemps_t | 7.2 to 7.4 | s0=0, s1=1, ul=4, uh=5 |
| regblock_fma_01_nozero_t | 6.1 to 7.4 | s0=0, s1=1, ul=4, uh=5, pf=6, pa=7 |
| regblock_fma_01_t | 6.1 to 7.4 | s0=0, s1=1, zr=3, ul=4, uh=5, pf=6, pa=7 |
| regblock_fma_23_nozero_t | 6.1 to 7.4 | s0=0, s1=1, s2=2, ul=4, uh=5, pf=6, pa=7 |
| regblock_fma_23_t | 6.1 to 7.4 | s0=0, s1=1, s2=2, zr=3, ul=4, uh=5, pf=6, pa=7 |
| regblock_tbl_t | 6.1 to 7.4 | s0=0, s1=1, s2=2, ul=4, uh=5, pf=6, pa=7 |
| register_file_format_attr_m | 6.1 to 7.4 | f16=0, f32=1, s32=2, u32=3, s16=4, u16=5, f64=6, i64=7, auto=8 |
| replicate8_optional_m | 6.1 to 7.4 | b0123=0, b0000=1, b1111=2, b2222=3, b3333=4 |
| round_m | 6.1 to 7.4 | none=0, round_up=1, round_down=2, round_zero=3 |
| round_with_na_m | 6.1 to 7.4 | none=0, round_up=1, round_down=2, round_zero=3, round_na=4 |
| round_with_odd_m | 6.1 to 7.4 | none=0, round_up=1, round_down=2, round_zero=3, round_odd=4 |
| sample_pos_m | 6.1 to 7.0 | center=0, centroid=1, sample=2, explicit=3, none=4 |
| sample_pos_with_preloads_m | 7.2 to 7.4 | center=0, centroid=1, sample=2, explicit=3, none=4 |
| saturate_m | 6.1 to 7.4 | none=0, sat=1 |
| seg_add_sub_null_m | 6.1 to 7.4 | none=0, preserve_null=1 |
| seg_add_sub_seg_m | 6.1 to 7.4 | wgl=2, tl=7 |
| segment_m_load | 6.1 to 7.4 | none=1, wgl=2, stream=3, pka=4, tl=7 |
| segment_m_store | 6.1 to 7.4 | none=1, wgl=2, stream=3, tl=7 |
| sem_m | 6.1 to 7.4 | nan_suppress=0, nan_propagate=1, c=2, inverse_c=3 |
| sqrt_m | 6.1 to 7.4 | none=0, sqrt=1 |
| stencil_m | 6.1 to 7.4 | none=0, stencil=1 |
| swap_m | 6.1 to 7.4 | h01=0, h10=1 |
| swiz8_2_m | 6.1 to 7.4 | b00=0, b10=1, b20=2, b30=3, b01=4, b11=5, b21=6, b31=7, b02=8, b12=9, b22=10, b32=11, b03=12, b13=13, b23=14, b33=15 |
| swiz8_2_shift_m | 6.1 to 7.4 | b00=0, b11=1, b22=2, b33=3, b01=4, b23=5, b02=6 |
| swiz8_iadd_m | 6.1 to 7.4 | b0123=0, b0000=1, b1111=2, b2222=3, b3333=4, b0101=5, b2323=6 |
| swiz8_m | 6.1 to 7.4 | b0000=0, b1111=1, b2222=2, b3333=3, b0011=4, b2233=5, b1032=6, b3210=7 |
| swiz_m | 6.1 to 7.4 | h00=0, h10=1, h01=2, h11=3 |
| swiz_no_identity_m | 6.1 to 7.4 | h00=0, h10=1, h11=3 |
| swiz_widen_16_m | 6.1 to 7.4 | h01=0, h10=1, h00=2, h11=3, b01=4, b23=5 |
| table_divzero_m | 6.1 to 7.4 | none=0, divzero=1 |
| table_flog_mode_m | 6.1 to 7.4 | red=0, base2=1, natural=2 |
| table_flog_precision_m | 6.1 to 7.4 | none=0, high=1, low=2 |
| table_offset_m | 6.1 to 7.4 | none=0, offset=1 |
| table_scale_m | 6.1 to 7.4 | none=0, scale=1 |
| texs_lod_mode_m | 6.1 to 7.4 | computed_lod=0, zero_lod=1 |
| texture_skip_m | 6.1 to 7.4 | none=0, skip=1 |
| update_mode_m | 6.1 to 7.4 | store=0, retrieve=1, conditional=2, clobber=3 |
| var_tex_sample_pos_m | 6.1 to 7.0 | center=0, none=1 |
| var_tex_sample_pos_with_preloads_m | 7.2 to 7.4 | center=0, none=1 |
| var_tex_update_mode_m | 6.1 to 7.4 | store=0, retrieve=1 |
| varying_name_m | 6.1 to 7.4 | point=0, frag_w=2, frag_z=3 |
| vecsize_ldattr_m | 6.1 to 7.4 | none=0, v2=1, v3=2, v4=3 |
| vecsize_m | 6.1 to 7.4 | none=0, v2=1, v3=2, v4=3 |
| vecsize_varying_m | 6.1 to 7.4 | none=0, v2=1, v3=2, v4=3 |
| vn_asst2_negate_m | 6.1 to 7.4 | none=0, neg=1 |
| vn_asst2_scale_m | 6.1 to 7.4 | none=0, scale=1 |
| widen_f_enc123_m | 6.1 to 7.4 | none=1, h0=2, h1=3 |
| widen_f_m | 6.1 to 7.4 | none=0, h0=1, h1=2 |
| widen_imad_iadd32_m | 6.1 to 7.4 | none=0, h0=1, h1=2, b0=3, b1=4, b2=5, b3=6 |
| widen_shaddxl_m | 6.1 to 7.4 | h0=0, h1=1, none=2 |
| z_m | 6.1 to 7.4 | none=0, z=1 |
