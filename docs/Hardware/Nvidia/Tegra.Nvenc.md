# NVIDIA Tegra: NVENC driver structures

Companion to [Tegra.md](Tegra.md) and [Tegra.VideoEngines.md](Tegra.VideoEngines.md) (which has the NVENC class C5B7 methods).
Generated from NVIDIA open-gpu-doc `classes/video/nvenc_drv.h` (commit 9fdf5c40, MIT licence) by `structs.py` of
`build_tegra_companions.py`; regenerate rather than edit the tables.

These are the in-memory structures that the NVENC firmware reads (picture set-up, rate control, motion search, slice and tile
control) and writes (status and statistics), for H.264, H.265, VP8, VP9 and AV1. They are published for NVIDIA's discrete GPUs.
No open program drives NVENC on a Tegra SoC, and no source says which revision of this interface a Tegra NVENC firmware
implements (Tegra.md section 19), so treat the tables as the reference layout to check against, not as a confirmed Tegra layout.

Layout rules: little-endian, C natural alignment, bit fields filled from bit 0 of the declared type upwards (GCC on ARM and x86).
Offset is the byte offset in the structure; for a bit field it is the 32-bit word holding the field's first bit, and Bits count
from bit 0 of that word (a value above 31 means the field continues into the next word). The header states a size beside 83
structures; the computed size equals it for 82 of them. The exception is nvenc_vp8_picture_data_s, which the header calls 32 bytes
but whose fields add up to 28 (its last word of bit fields is full, and two 4-byte arrays follow).

The picture set-up structure starts with a magic value that names the interface revision (header `NV_NVENC_DRV_MAGIC_VALUE`):

| Interface | Magic |
|---|---|
| NVENC 8.2 | 0xC9B70006 |
| NVENC 8.0 | 0xC8B70006 |
| NVENC 7.3 | 0xC7B70006 |
| NVENC 7.2 | 0xC4B70006 |
| NVENC 7.0 | 0xC5B70006 |
| NVENC 6.8 | 0xB6B70006 |
| NVENC 6.6 | 0xB4B70006 |
| NVENC 6.4 | 0xC3B70006 |
| NVENC 6.2 | 0xC2B70006 |
| NVENC 6.0 | 0xC1B70006 |
| NVENC 5.0 | 0xD0B70006 |
| NVENC 1.0 | 0xC0B70006 |
| MSENC 2.0 | 0xA0B70006 |
| older MSENC | 0x90B70006 |

The header's error list (enumeration ERROR_CODES at the end) has E_MAGIC_NUMBER_MISMATCH = 2, so a firmware that checks the value
reports a wrong one in its status; submitting a minimal job with each value in turn would show which revision a Tegra firmware
implements (not tried; Tegra.md section 19). The tables below were computed with no
revision macro defined, which selects the layout the header gives unconditionally (the revision macros change only the magic).

## Structures

### nvenc_pred_weight_table_s (struct, 452 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | 2:0 | luma_log2_weight_denom | unsigned int : 3 |
| 0x000 | 5:3 | chroma_log2_weight_denom | unsigned int : 3 |
| 0x000 | 31:6 | reversed | unsigned int : 26 |
| 0x004 | - | luma_weight_l0_flag | unsigned char[16] |
| 0x014 | - | chroma_weight_l0_flag | unsigned char[16] |
| 0x024 | - | luma_weight_l1_flag | unsigned char[16] |
| 0x034 | - | chroma_weight_l1_flag | unsigned char[16] |
| 0x044 | - | luma_weight_l0 | short[16] |
| 0x064 | - | luma_offset_l0 | short[16] |
| 0x084 | - | luma_weight_l1 | short[16] |
| 0x0a4 | - | luma_offset_l1 | short[16] |
| 0x0c4 | - | chroma_weight_l0 | short[2][16] |
| 0x104 | - | chroma_offset_l0 | short[2][16] |
| 0x144 | - | chroma_weight_l1 | short[2][16] |
| 0x184 | - | chroma_offset_l1 | short[2][16] |

### nvenc_h264_surface_cfg_s (struct, 32 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | - | frame_width_minus1 | unsigned short |
| 0x002 | - | frame_height_minus1 | unsigned short |
| 0x004 | - | sfc_pitch | unsigned short |
| 0x006 | - | sfc_pitch_chroma | unsigned short |
| 0x008 | - | sfc_trans_mode | unsigned short |
| 0x00a | - | reserved2 | unsigned short |
| 0x00c | - | luma_top_frm_offset | unsigned int |
| 0x010 | - | luma_bot_offset | unsigned int |
| 0x014 | - | chroma_top_frm_offset | unsigned int |
| 0x018 | - | chroma_bot_offset | unsigned int |
| 0x01c | 6:0 | block_height | unsigned int : 7 |
| 0x01c | 7 | tiled_16x16 | unsigned int : 1 |
| 0x01c | 9:8 | memory_mode | unsigned int : 2 |
| 0x01c | 10 | nv21_enable | unsigned int : 1 |
| 0x01c | 12:11 | input_bl_mode | unsigned int : 2 |
| 0x01c | 31:13 | reserved | unsigned int : 19 |

### nvenc_h264_sps_data_s (struct, 4 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | 7:0 | profile_idc | unsigned int : 8 |
| 0x000 | 15:8 | level_idc | unsigned int : 8 |
| 0x000 | 17:16 | chroma_format_idc | unsigned int : 2 |
| 0x000 | 19:18 | pic_order_cnt_type | unsigned int : 2 |
| 0x000 | 23:20 | log2_max_frame_num_minus4 | unsigned int : 4 |
| 0x000 | 27:24 | log2_max_pic_order_cnt_lsb_minus4 | unsigned int : 4 |
| 0x000 | 28 | frame_mbs_only | unsigned int : 1 |
| 0x000 | 29 | stereo_mvc_enable | unsigned int : 1 |
| 0x000 | 30 | separate_colour_plane_flag | unsigned int : 1 |
| 0x000 | 31 | lossless_qpprime_flag | unsigned int : 1 |

### nvenc_h264_pps_data_s (struct, 8 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | 7:0 | pic_param_set_id | unsigned int : 8 |
| 0x000 | 8 | entropy_coding_mode_flag | unsigned int : 1 |
| 0x000 | 13:9 | num_ref_idx_l0_active_minus1 | unsigned int : 5 |
| 0x000 | 18:14 | num_ref_idx_l1_active_minus1 | unsigned int : 5 |
| 0x000 | 20:19 | weighted_bipred_idc | unsigned int : 2 |
| 0x000 | 26:21 | pic_init_qp_minus26 | int : 6 |
| 0x000 | 31:27 | chroma_qp_index_offset | int : 5 |
| 0x004 | 4:0 | second_chroma_qp_index_offset | int : 5 |
| 0x004 | 5 | constrained_intra_pred_flag | unsigned int : 1 |
| 0x004 | 6 | deblocking_filter_control_present_flag | unsigned int : 1 |
| 0x004 | 7 | transform_8x8_mode_flag | unsigned int : 1 |
| 0x004 | 8 | pic_order_present_flag | unsigned int : 1 |
| 0x004 | 9 | weighted_pred_flag | unsigned int : 1 |
| 0x004 | 31:10 | reserved0 | unsigned int : 22 |

### nvenc_h264_me_hint_cfg_s (struct, 16 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | 2:0 | self_temporal_stamp_l0 | unsigned int : 3 |
| 0x000 | 5:3 | self_temporal_stamp_l1 | unsigned int : 3 |
| 0x000 | 6 | self_temporal_explicit | unsigned int : 1 |
| 0x000 | 7 | self_temporal_search | unsigned int : 1 |
| 0x000 | 8 | self_temporal_refine | unsigned int : 1 |
| 0x000 | 9 | self_temporal_enable | unsigned int : 1 |
| 0x000 | 12:10 | coloc_stamp_l0 | unsigned int : 3 |
| 0x000 | 15:13 | coloc_stamp_l1 | unsigned int : 3 |
| 0x000 | 16 | coloc_explicit | unsigned int : 1 |
| 0x000 | 17 | coloc_search | unsigned int : 1 |
| 0x000 | 18 | coloc_refine | unsigned int : 1 |
| 0x000 | 19 | coloc_enable | unsigned int : 1 |
| 0x000 | 22:20 | self_spatial_stamp_l0 | unsigned int : 3 |
| 0x000 | 25:23 | self_spatial_stamp_l1 | unsigned int : 3 |
| 0x000 | 26 | self_spatial_explicit | unsigned int : 1 |
| 0x000 | 27 | self_spatial_search | unsigned int : 1 |
| 0x000 | 28 | self_spatial_refine | unsigned int : 1 |
| 0x000 | 29 | self_spatial_enable | unsigned int : 1 |
| 0x000 | 31:30 | reserved0 | unsigned int : 2 |
| 0x004 | 2:0 | external_stamp_l0_refidx0_stamp | unsigned int : 3 |
| 0x004 | 5:3 | external_stamp_l0_refidx1_stamp | unsigned int : 3 |
| 0x004 | 8:6 | external_stamp_l0_refidx2_stamp | unsigned int : 3 |
| 0x004 | 11:9 | external_stamp_l0_refidx3_stamp | unsigned int : 3 |
| 0x004 | 14:12 | external_stamp_l0_refidx4_stamp | unsigned int : 3 |
| 0x004 | 17:15 | external_stamp_l0_refidx5_stamp | unsigned int : 3 |
| 0x004 | 20:18 | external_stamp_l0_refidx6_stamp | unsigned int : 3 |
| 0x004 | 23:21 | external_stamp_l0_refidx7_stamp | unsigned int : 3 |
| 0x004 | 26:24 | external_stamp_l1_refidx0_stamp | unsigned int : 3 |
| 0x004 | 29:27 | external_stamp_l1_refidx1_stamp | unsigned int : 3 |
| 0x004 | 31:30 | reserved1 | unsigned int : 2 |
| 0x008 | 2:0 | external_stamp_l1_refidx2_stamp | unsigned int : 3 |
| 0x008 | 5:3 | external_stamp_l1_refidx3_stamp | unsigned int : 3 |
| 0x008 | 8:6 | external_stamp_l1_refidx4_stamp | unsigned int : 3 |
| 0x008 | 11:9 | external_stamp_l1_refidx5_stamp | unsigned int : 3 |
| 0x008 | 14:12 | external_stamp_l1_refidx6_stamp | unsigned int : 3 |
| 0x008 | 17:15 | external_stamp_l1_refidx7_stamp | unsigned int : 3 |
| 0x008 | 18 | external_explicit | unsigned int : 1 |
| 0x008 | 19 | external_search | unsigned int : 1 |
| 0x008 | 20 | external_refine | unsigned int : 1 |
| 0x008 | 21 | external_enable | unsigned int : 1 |
| 0x008 | 24:22 | const_mv_stamp_l0 | unsigned int : 3 |
| 0x008 | 27:25 | const_mv_stamp_l1 | unsigned int : 3 |
| 0x008 | 28 | const_mv_explicit | unsigned int : 1 |
| 0x008 | 29 | const_mv_search | unsigned int : 1 |
| 0x008 | 30 | const_mv_refine | unsigned int : 1 |
| 0x008 | 31 | const_mv_enable | unsigned int : 1 |
| 0x00c | 2:0 | stamp_refidx1_stamp | unsigned int : 3 |
| 0x00c | 5:3 | stamp_refidx2_stamp | unsigned int : 3 |
| 0x00c | 8:6 | stamp_refidx3_stamp | unsigned int : 3 |
| 0x00c | 11:9 | stamp_refidx4_stamp | unsigned int : 3 |
| 0x00c | 14:12 | stamp_refidx5_stamp | unsigned int : 3 |
| 0x00c | 17:15 | stamp_refidx6_stamp | unsigned int : 3 |
| 0x00c | 20:18 | stamp_refidx7_stamp | unsigned int : 3 |
| 0x00c | 31:21 | reserved2 | unsigned int : 11 |

### nvenc_h264_me_const_vec_s (struct, 4 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | 1:0 | mvx_frac | unsigned int : 2 |
| 0x000 | 13:2 | mvx_int | int : 12 |
| 0x000 | 15:14 | reserved_x | unsigned int : 2 |
| 0x000 | 17:16 | mvy_frac | unsigned int : 2 |
| 0x000 | 27:18 | mvy_int | int : 10 |
| 0x000 | 31:28 | reserved_y | unsigned int : 4 |

### nvenc_h264_me_stamp_s (struct, 12 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | - | bitmask | unsigned int[2] |
| 0x008 | 0 | hor_adjust | unsigned int : 1 |
| 0x008 | 1 | ver_adjust | unsigned int : 1 |
| 0x008 | 31:2 | reserved | unsigned int : 30 |

### nvenc_h264_me_limit_mv_s (struct, 8 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | 0 | mv_limit_enable | unsigned int : 1 |
| 0x000 | 2:1 | left_mvx_frac | unsigned int : 2 |
| 0x000 | 14:3 | left_mvx_int | int : 12 |
| 0x000 | 15 | reserved1 | unsigned int : 1 |
| 0x000 | 17:16 | top_mvy_frac | unsigned int : 2 |
| 0x000 | 27:18 | top_mvy_int | int : 10 |
| 0x000 | 31:28 | reserved2 | unsigned int : 4 |
| 0x004 | 1:0 | right_mvx_frac | unsigned int : 2 |
| 0x004 | 13:2 | right_mvx_int | int : 12 |
| 0x004 | 15:14 | reserved3 | unsigned int : 2 |
| 0x004 | 17:16 | bottom_mvy_frac | unsigned int : 2 |
| 0x004 | 27:18 | bottom_mvy_int | int : 10 |
| 0x004 | 31:28 | reserved4 | unsigned int : 4 |

### nvenc_me_tebif_s (struct, 4 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | - | teb_K | unsigned char |
| 0x001 | - | teb_N | unsigned char |
| 0x002 | - | teb_P | unsigned char |
| 0x000 | 27:24 | teb_S | unsigned char : 4 |
| 0x000 | 31:28 | teb_mode | unsigned char : 4 |

### nvenc_h264_me_control_s (struct, 192 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | 0 | me_predictor_mode | unsigned int : 1 |
| 0x000 | 1 | refinement_mode | unsigned int : 1 |
| 0x000 | 2 | lambda_mode | unsigned int : 1 |
| 0x000 | 13:3 | const_lambda | unsigned int : 11 |
| 0x000 | 14 | refine_on_search_enable | unsigned int : 1 |
| 0x000 | 15 | me_only_mode | unsigned int : 1 |
| 0x000 | 16 | fps_mvcost | unsigned int : 1 |
| 0x000 | 17 | sps_mvcost | unsigned int : 1 |
| 0x000 | 18 | sps_cost_func | unsigned int : 1 |
| 0x000 | 19 | me_icc_mode_mad | unsigned int : 1 |
| 0x000 | 22:20 | sps_filter | unsigned int : 3 |
| 0x000 | 25:23 | mc_filter | unsigned int : 3 |
| 0x000 | 26 | vc1_fastuv_mc | unsigned int : 1 |
| 0x000 | 27 | vc1_mc_rnd | unsigned int : 1 |
| 0x000 | 29:28 | mbc_ctrl_arbitor | unsigned int : 2 |
| 0x000 | 30 | mv_only_enable | unsigned int : 1 |
| 0x000 | 31 | average_mvhint_enable | unsigned int : 1 |
| 0x004 | - | limit_mv | nvenc_h264_me_limit_mv_s |
| 0x00c | - | predsrc | nvenc_h264_me_hint_cfg_s |
| 0x01c | - | l0_hint | nvenc_h264_me_const_vec_s |
| 0x020 | - | l1_hint | nvenc_h264_me_const_vec_s |
| 0x024 | - | l0_pred | nvenc_h264_me_const_vec_s |
| 0x028 | - | l1_pred | nvenc_h264_me_const_vec_s |
| 0x02c | - | shape0 | nvenc_h264_me_stamp_s |
| 0x038 | - | shape1 | nvenc_h264_me_stamp_s |
| 0x044 | - | shape2 | nvenc_h264_me_stamp_s |
| 0x050 | - | shape3 | nvenc_h264_me_stamp_s |
| 0x05c | - | shape4 | nvenc_h264_me_stamp_s |
| 0x068 | - | shape5 | nvenc_h264_me_stamp_s |
| 0x074 | - | shape6 | nvenc_h264_me_stamp_s |
| 0x080 | - | shape7 | nvenc_h264_me_stamp_s |
| 0x08c | - | teb_para | nvenc_me_tebif_s |
| 0x090 | 8:0 | mbc_mb_size | unsigned int : 9 |
| 0x090 | 9 | rmvp_source_half_scaled | unsigned int : 1 |
| 0x090 | 10 | partDecisionMadeByFPP | unsigned int : 1 |
| 0x090 | 16:11 | penalty_factor_FPP | unsigned int : 6 |
| 0x090 | 20:17 | spatial_hint_pattern | unsigned int : 4 |
| 0x090 | 26:21 | temporal_hint_pattern | unsigned int : 6 |
| 0x090 | 27 | Cu16partDecisionMadeByFPP | unsigned int : 1 |
| 0x090 | 28 | sps_mvp_from_fbm | unsigned int : 1 |
| 0x090 | 31:29 | fbm_select_best_cu16_parttype_num | unsigned int : 3 |
| 0x094 | 2:0 | fbm_op_winner_num_p_frame | unsigned int : 3 |
| 0x094 | 5:3 | fbm_op_winner_num_b_frame_l0 | unsigned int : 3 |
| 0x094 | 8:6 | fbm_op_winner_num_b_frame_l1 | unsigned int : 3 |
| 0x094 | 11:9 | fbm_select_best_cu32_parttype_num | unsigned int : 3 |
| 0x094 | 14:12 | sps_evaluate_merge_cand_num | unsigned int : 3 |
| 0x094 | 24:15 | fps_quad_thresh_hold | unsigned int : 10 |
| 0x094 | 25 | external_hint_order | unsigned int : 1 |
| 0x094 | 26 | coloc_hint_order | unsigned int : 1 |
| 0x094 | 31:27 | reserved1 | unsigned int : 5 |
| 0x098 | - | ct_threshold | short |
| 0x098 | 18:16 | hint_type0 | unsigned short : 3 |
| 0x098 | 21:19 | hint_type1 | unsigned short : 3 |
| 0x098 | 24:22 | hint_type2 | unsigned short : 3 |
| 0x098 | 27:25 | hint_type3 | unsigned short : 3 |
| 0x098 | 30:28 | hint_type4 | unsigned short : 3 |
| 0x098 | 31 | pyramidal_hint_order | unsigned short : 1 |
| 0x09c | 3:0 | left_hint_delay_N | unsigned char : 4 |
| 0x09c | 7:4 | reserved3 | unsigned char : 4 |
| 0x09c | 8 | cu8partDecisionMadeByFPP | unsigned char : 1 |
| 0x09c | 11:9 | fbm_select_best_cu8_parttype_num | unsigned char : 3 |
| 0x09c | 14:12 | fbm_op_winner_num_p_frame_cu8 | unsigned char : 3 |
| 0x09c | 15 | reserved4 | unsigned char : 1 |
| 0x09c | 16 | cu64partDecisionMadeByFPP | unsigned char : 1 |
| 0x09c | 19:17 | fbm_select_best_cu64_parttype_num | unsigned char : 3 |
| 0x09c | 23:20 | reserved5 | unsigned char : 4 |
| 0x09f | - | reserved | unsigned char[33] |

### nvenc_h264_md_control_s (struct, 128 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | - | intra_refresh_cnt | unsigned short |
| 0x002 | - | intra_refresh_offs | unsigned short |
| 0x004 | 8:0 | intra_luma4x4_mode_enable | unsigned int : 9 |
| 0x004 | 17:9 | intra_luma8x8_mode_enable | unsigned int : 9 |
| 0x004 | 21:18 | intra_luma16x16_mode_enable | unsigned int : 4 |
| 0x004 | 25:22 | intra_chroma_mode_enable | unsigned int : 4 |
| 0x004 | 31:26 | inter_penalty_factor_for_ip1 | unsigned int : 6 |
| 0x008 | 0 | l0_part_16x16_enable | unsigned int : 1 |
| 0x008 | 1 | l0_part_16x8_enable | unsigned int : 1 |
| 0x008 | 2 | l0_part_8x16_enable | unsigned int : 1 |
| 0x008 | 3 | l0_part_8x8_enable | unsigned int : 1 |
| 0x008 | 4 | l0_part_8x4_enable | unsigned int : 1 |
| 0x008 | 5 | l0_part_4x8_enable | unsigned int : 1 |
| 0x008 | 6 | l0_part_4x4_enable | unsigned int : 1 |
| 0x008 | 7 | l0_part_reserved | unsigned int : 1 |
| 0x008 | 8 | l1_part_16x16_enable | unsigned int : 1 |
| 0x008 | 9 | l1_part_16x8_enable | unsigned int : 1 |
| 0x008 | 10 | l1_part_8x16_enable | unsigned int : 1 |
| 0x008 | 11 | l1_part_8x8_enable | unsigned int : 1 |
| 0x008 | 15:12 | l1_part_reserved | unsigned int : 4 |
| 0x008 | 16 | bi_part_16x16_enable | unsigned int : 1 |
| 0x008 | 17 | bi_part_16x8_enable | unsigned int : 1 |
| 0x008 | 18 | bi_part_8x16_enable | unsigned int : 1 |
| 0x008 | 19 | bi_part_8x8_enable | unsigned int : 1 |
| 0x008 | 23:20 | bi_part_reserved | unsigned int : 4 |
| 0x008 | 25:24 | bdirect_mode | unsigned int : 2 |
| 0x008 | 26 | bskip_enable | unsigned int : 1 |
| 0x008 | 27 | pskip_enable | unsigned int : 1 |
| 0x008 | 31:28 | special_reserved | unsigned int : 4 |
| 0x00c | - | bias_inter_16x16 | short |
| 0x00e | - | bias_inter_16x8 | short |
| 0x010 | - | bias_inter_8x16 | short |
| 0x012 | - | bias_inter_8x8 | short |
| 0x014 | - | bias_pskip | short |
| 0x016 | - | bias_bdir | short |
| 0x018 | - | bias_intra_over_inter | short |
| 0x01a | - | bias_intra_16x16 | short |
| 0x01c | - | bias_intra_8x8 | short |
| 0x01e | - | bias_intra_4x4 | short |
| 0x020 | - | bias_intra_most_prob | short |
| 0x022 | - | mv_cost_bias | unsigned short |
| 0x024 | - | intra_nxn_bias_multiplier | unsigned short |
| 0x026 | - | intra_most_prob_bias_multiplier | unsigned short |
| 0x028 | - | pskip_bias_multiplier | short |
| 0x02a | - | bdirect_bias_multiplier | short |
| 0x02c | - | pskip_esc_threshold | unsigned short |
| 0x02e | - | bdirect_esc_threshold | unsigned short |
| 0x030 | - | early_intra_disable_mpeb_threshold | unsigned short |
| 0x032 | - | tempmv_wt_spread_threshold | unsigned short |
| 0x034 | 15:0 | tempmv_wt_distort_threshold | unsigned int : 16 |
| 0x034 | 16 | mv_cost_predictor_control | unsigned int : 1 |
| 0x034 | 17 | mv_cost_enable | unsigned int : 1 |
| 0x034 | 18 | intra_most_prob_force_on | unsigned int : 1 |
| 0x034 | 20:19 | early_intra_mode_control | unsigned int : 2 |
| 0x034 | 21 | early_intra_mode_type_16x16dc | unsigned int : 1 |
| 0x034 | 22 | early_intra_mode_type_16x16h | unsigned int : 1 |
| 0x034 | 23 | early_intra_mode_type_16x16v | unsigned int : 1 |
| 0x034 | 24 | early_ip_is_final | unsigned int : 1 |
| 0x034 | 25 | chroma_eval_mode | unsigned int : 1 |
| 0x034 | 28:26 | ip_search_mode | unsigned int : 3 |
| 0x034 | 29 | multiply_bias_with_lambda | unsigned int : 1 |
| 0x034 | 30 | force_ipcm | unsigned int : 1 |
| 0x034 | 31 | early_termination_ip1 | unsigned int : 1 |
| 0x038 | - | bias_favor_intra_16x16_early | short |
| 0x038 | 18:16 | priority_ipred_type_ip1 | unsigned short : 3 |
| 0x038 | 22:19 | intra_ssd_cnt_4x4 | unsigned short : 4 |
| 0x038 | 26:23 | intra_ssd_cnt_8x8 | unsigned short : 4 |
| 0x038 | 30:27 | intra_ssd_cnt_16x16 | unsigned short : 4 |
| 0x038 | 31 | skip_evaluate_enable | unsigned short : 1 |
| 0x03c | 2:0 | rdo_level | unsigned int : 3 |
| 0x03c | 5:3 | tu_search_num | unsigned int : 3 |
| 0x03c | 7:6 | luma_residual_zero_eval | unsigned int : 2 |
| 0x03c | 14:8 | num_1div8_lambda_ssd | unsigned int : 7 |
| 0x03c | 16:15 | ofs_mvx_range | unsigned int : 2 |
| 0x03c | 31:17 | reserved4 | unsigned int : 15 |
| 0x040 | - | bias_tu_4x4 | short |
| 0x042 | - | bias_tu_8x8 | short |
| 0x044 | 1:0 | ssim_rdo | unsigned int : 2 |
| 0x044 | 2 | calc_ssim | unsigned int : 1 |
| 0x044 | 31:3 | reserved5 | unsigned int : 29 |
| 0x048 | - | ssd_over_ssim_factor | unsigned int |
| 0x04c | - | reserved6 | unsigned int[13] |

### nvenc_h264_quant_control_s (struct, 192 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | - | qpp_run_vector_4x4 | unsigned short |
| 0x002 | - | qpp_run_vector_8x8 | unsigned short[3] |
| 0x008 | - | qpp_luma8x8_cost | unsigned char |
| 0x009 | - | qpp_luma16x16_cost | unsigned char |
| 0x00a | - | qpp_chroma_cost | unsigned char |
| 0x008 | 25:24 | qpp_mode | unsigned char : 2 |
| 0x008 | 29:26 | reserved1 | unsigned char : 4 |
| 0x008 | 30 | quant_intra_sat_flag | unsigned char : 1 |
| 0x008 | 31 | quant_inter_sat_flag | unsigned char : 1 |
| 0x00c | 15:0 | quant_intra_sat_limit | unsigned int : 16 |
| 0x00c | 31:16 | quant_inter_sat_limit | unsigned int : 16 |
| 0x010 | - | dz_4x4_YI | unsigned short[16] |
| 0x030 | - | dz_4x4_YP | unsigned short[16] |
| 0x050 | - | dz_4x4_CI | unsigned short |
| 0x052 | - | dz_4x4_CP | unsigned short |
| 0x054 | - | dz_8x8_YI | unsigned short[16] |
| 0x074 | - | dz_8x8_YP | unsigned short[16] |
| 0x094 | - | reserved2 | unsigned int[11] |

### nvenc_h264_refpic_cmd_s (struct, 4 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | 3:0 | reorder_l0_cmd_count | unsigned int : 4 |
| 0x000 | 7:4 | reorder_l1_cmd_count | unsigned int : 4 |
| 0x000 | 11:8 | mmco_cmd_count | unsigned int : 4 |
| 0x000 | 12 | no_output_of_prior_pic_flag | unsigned int : 1 |
| 0x000 | 13 | long_term_ref_flag | unsigned int : 1 |
| 0x000 | 31:14 | reserved | unsigned int : 18 |

### nvenc_h264_ref_pic_reorder_s (struct, 4 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | 2:0 | reordering_of_pic_nums_idc | unsigned int : 3 |
| 0x000 | 19:3 | abs_diff_pic_num_minus1 | unsigned int : 17 |
| 0x000 | 23:20 | long_term_pic_num | unsigned int : 4 |
| 0x000 | 27:24 | abs_diff_view_idx_minus1 | unsigned int : 4 |
| 0x000 | 31:28 | reserved | unsigned int : 4 |

### nvenc_h264_mmco_s (struct, 4 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | 2:0 | mmco_cmd_id | unsigned int : 3 |
| 0x000 | 19:3 | difference_of_pic_nums_minus1 | unsigned int : 17 |
| 0x000 | 22:20 | long_term_pic_num | unsigned int : 3 |
| 0x000 | 25:23 | long_term_frame_idx | unsigned int : 3 |
| 0x000 | 29:26 | max_long_term_frame_idx_plus1 | unsigned int : 4 |
| 0x000 | 31:30 | reserved | unsigned int : 2 |

### nvenc_h264_slice_control_s (struct, 128 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | 18:0 | num_mb | unsigned int : 19 |
| 0x000 | 26:19 | qp_avr | unsigned int : 8 |
| 0x000 | 31:27 | reserved | unsigned int : 5 |
| 0x004 | - | slice_tgt_rate | unsigned int |
| 0x008 | 3:0 | slice_alpha_c0_offset_div2 | char : 4 |
| 0x008 | 7:4 | slice_beta_offset_div2 | char : 4 |
| 0x009 | - | qp_slice_min | unsigned char |
| 0x008 | 23:16 | qp_slice_max | unsigned short : 8 |
| 0x008 | 24 | force_intra | unsigned short : 1 |
| 0x008 | 26:25 | disable_deblocking_filter_idc | unsigned short : 2 |
| 0x008 | 28:27 | cabac_init_idc | unsigned short : 2 |
| 0x008 | 29 | disable_slice_header | unsigned short : 1 |
| 0x008 | 31:30 | reserved0 | unsigned short : 2 |
| 0x00c | 0 | num_ref_idx_active_override_flag | unsigned int : 1 |
| 0x00c | 5:1 | num_ref_idx_l0_active_minus1 | unsigned int : 5 |
| 0x00c | 10:6 | num_ref_idx_l1_active_minus1 | unsigned int : 5 |
| 0x00c | 19:11 | reserved1 | unsigned int : 9 |
| 0x00c | 23:20 | me_control_idx | unsigned int : 4 |
| 0x00c | 27:24 | md_control_idx | unsigned int : 4 |
| 0x00c | 31:28 | q_control_idx | unsigned int : 4 |
| 0x010 | 0 | limit_slice_top_boundary | unsigned int : 1 |
| 0x010 | 1 | limit_slice_bot_boundary | unsigned int : 1 |
| 0x010 | 2 | limit_slice_left_boundary | unsigned int : 1 |
| 0x010 | 3 | limit_slice_right_boundary | unsigned int : 1 |
| 0x010 | 4 | ROI_enable | unsigned int : 1 |
| 0x010 | 8:5 | ROI_me_control_idx | unsigned int : 4 |
| 0x010 | 12:9 | ROI_md_control_idx | unsigned int : 4 |
| 0x010 | 16:13 | ROI_q_control_idx | unsigned int : 4 |
| 0x010 | 24:17 | ROI_qp_delta | unsigned int : 8 |
| 0x010 | 28:25 | wp_control_idx | unsigned int : 4 |
| 0x010 | 31:29 | reserved2 | unsigned int : 3 |
| 0x014 | 7:0 | ROI_top_mbx | unsigned int : 8 |
| 0x014 | 15:8 | ROI_top_mby | unsigned int : 8 |
| 0x014 | 23:16 | ROI_bot_mbx | unsigned int : 8 |
| 0x014 | 31:24 | ROI_bot_mby | unsigned int : 8 |
| 0x018 | - | ref_pic_cmd_cfg | nvenc_h264_refpic_cmd_s |
| 0x01c | - | ref_pic_list_reorder_cmd | nvenc_h264_ref_pic_reorder_s[2][8] |
| 0x05c | - | mmco_cmd | nvenc_h264_mmco_s[8] |
| 0x07c | - | reserved3 | unsigned int |

### nvenc_h264_rc_s (struct, 88 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | - | hrd_type | unsigned char |
| 0x001 | - | QP | unsigned char[3] |
| 0x004 | - | minQP | unsigned char[3] |
| 0x007 | - | maxQP | unsigned char[3] |
| 0x00a | - | maxQPD | unsigned char |
| 0x00b | - | baseQPD | unsigned char |
| 0x00c | - | rhopbi | int[3] |
| 0x018 | - | framerate | int |
| 0x01c | - | buffersize | unsigned int |
| 0x020 | - | nal_cpb_size | int |
| 0x024 | - | nal_bitrate | int |
| 0x028 | - | vcl_cpb_size | int |
| 0x02c | - | vcl_bitrate | int |
| 0x030 | - | gop_length | unsigned int |
| 0x034 | - | Np | int |
| 0x038 | - | Bmin | int |
| 0x03c | - | Ravg | int |
| 0x040 | - | R | int |
| 0x044 | - | ab_alpha | unsigned char |
| 0x045 | - | ab_beta | unsigned char |
| 0x046 | - | prev_act | unsigned short |
| 0x048 | 2:0 | aqMode | unsigned char : 3 |
| 0x048 | 3 | dump_aq_stats | unsigned char : 1 |
| 0x048 | 4 | is_emphasis_level | unsigned char : 1 |
| 0x048 | 7:5 | reserve0 | unsigned char : 3 |
| 0x049 | - | single_frame_VBV | unsigned char |
| 0x04a | - | two_pass_rc | unsigned char |
| 0x04b | - | rc_class | unsigned char |
| 0x04c | - | first_pass_source_half_scaled | unsigned char |
| 0x04d | - | iSizeRatioX | unsigned char |
| 0x04e | - | iSizeRatioY | unsigned char |
| 0x04f | - | ext_scene_change_flag | unsigned char |
| 0x050 | - | ext_intra_satd | unsigned int |
| 0x054 | - | ext_picture_rc_hints | unsigned char |
| 0x055 | - | session_max_qp | unsigned char |
| 0x056 | - | reserve | unsigned char[2] |

### nvenc_aq_stat_s (struct, 16 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | - | var_min | unsigned int |
| 0x004 | - | var_max | unsigned int |
| 0x008 | - | var_avg | unsigned int |
| 0x00c | - | reserved | unsigned char[4] |

### nvenc_h264_pic_control_s (struct, 276 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | - | l0 | char[8] |
| 0x008 | - | l1 | char[8] |
| 0x010 | - | temp_dist_l0 | char[8] |
| 0x018 | - | temp_dist_l1 | char[8] |
| 0x020 | - | dist_scale_factor | short[8][8] |
| 0x0a0 | - | diff_pic_order_cnt_zero | unsigned int[2] |
| 0x0a8 | - | max_slice_size | unsigned int |
| 0x0ac | - | max_byte_count_before_resid_zero | unsigned int |
| 0x0b0 | - | delta_pic_order_cnt_bottom | int |
| 0x0b4 | - | frame_num | unsigned short |
| 0x0b6 | - | pic_order_cnt_lsb | unsigned short |
| 0x0b8 | - | idr_pic_id | unsigned short |
| 0x0ba | - | colour_plane_id | unsigned short |
| 0x0bc | - | longTermFlag | unsigned int |
| 0x0c0 | - | num_forced_slices_minus1 | unsigned char |
| 0x0c1 | - | num_me_controls_minus1 | unsigned char |
| 0x0c2 | - | num_md_controls_minus1 | unsigned char |
| 0x0c3 | - | num_q_controls_minus1 | unsigned char |
| 0x0c4 | - | slice_control_offset | unsigned int |
| 0x0c8 | - | me_control_offset | unsigned int |
| 0x0cc | - | md_control_offset | unsigned int |
| 0x0d0 | - | q_control_offset | unsigned int |
| 0x0d4 | - | hist_buf_size | unsigned int |
| 0x0d8 | - | bitstream_buf_size | unsigned int |
| 0x0dc | - | bitstream_start_pos | unsigned int |
| 0x0e0 | 1:0 | pic_struct | unsigned int : 2 |
| 0x0e0 | 3:2 | pic_type | unsigned int : 2 |
| 0x0e0 | 4 | ref_pic_flag | unsigned int : 1 |
| 0x0e0 | 5 | slice_mode | unsigned int : 1 |
| 0x0e0 | 6 | ipcm_rewind_enable | unsigned int : 1 |
| 0x0e0 | 7 | cabac_zero_word_enable | unsigned int : 1 |
| 0x0e0 | 8 | base_view | unsigned int : 1 |
| 0x0e0 | 14:9 | priority_id | unsigned int : 6 |
| 0x0e0 | 24:15 | view_id | unsigned int : 10 |
| 0x0e0 | 27:25 | temporal_id | unsigned int : 3 |
| 0x0e0 | 28 | anchor_pic_flag | unsigned int : 1 |
| 0x0e0 | 29 | inter_view_flag | unsigned int : 1 |
| 0x0e0 | 30 | opm_enable | unsigned int : 1 |
| 0x0e0 | 31 | temporal_hint8x8_enable | unsigned int : 1 |
| 0x0e4 | - | cur_interview_ref_pic | char |
| 0x0e5 | - | prev_interview_ref_pic | char |
| 0x0e4 | 18:16 | codec | unsigned char : 3 |
| 0x0e4 | 19 | e4byteStartCode | unsigned char : 1 |
| 0x0e4 | 20 | qpfifo | unsigned char : 1 |
| 0x0e4 | 21 | me_candidates_output_struct | unsigned int : 1 |
| 0x0e4 | 22 | me_candidates_output_enable | unsigned int : 1 |
| 0x0e4 | 23 | medma_output_cost_mode | unsigned char : 1 |
| 0x0e7 | - | intraRefreshCount | unsigned char |
| 0x0e8 | 29:0 | mpec_threshold | unsigned int : 30 |
| 0x0e8 | 30 | me_lambda_fifo_enable | unsigned int : 1 |
| 0x0e8 | 31 | me_candidates_rdo_mode | unsigned int : 1 |
| 0x0ec | - | slice_stat_offset | unsigned int |
| 0x0f0 | - | mpec_stat_offset | unsigned int |
| 0x0f4 | - | wp_control_offset | unsigned int |
| 0x0f8 | - | num_wp_controls_minus1 | unsigned char |
| 0x0f8 | 8 | b_as_ref | unsigned char : 1 |
| 0x0f8 | 10:9 | ofs_mode | unsigned char : 2 |
| 0x0f8 | 11 | new_subframe | unsigned char : 1 |
| 0x0f8 | 15:12 | bit_depth_minus_8 | unsigned char : 4 |
| 0x0fa | - | stripID | unsigned char |
| 0x0fb | - | strips_in_frame | unsigned char |
| 0x0fc | - | slice_encoding_row_start | unsigned short |
| 0x0fe | - | slice_encoding_row_num | unsigned short |
| 0x100 | 0 | segment_enable | unsigned char : 1 |
| 0x100 | 5:1 | background_seg | unsigned char : 5 |
| 0x100 | 6 | input_sub_sampling | unsigned char : 1 |
| 0x100 | 7 | output_sub_sampling | unsigned char : 1 |
| 0x101 | - | segment_P2 | unsigned char |
| 0x102 | - | segment_thr | unsigned char |
| 0x100 | 24 | accurate_skip_mv | unsigned char : 1 |
| 0x100 | 25 | intra_sel_4x4_enable | unsigned char : 1 |
| 0x100 | 26 | enable_source_image_padding | unsigned int : 1 |
| 0x100 | 28:27 | luma_padding_mode | unsigned int : 2 |
| 0x100 | 30:29 | chroma_padding_mode | unsigned int : 2 |
| 0x100 | 31 | stats_fifo_enable | unsigned int : 1 |
| 0x104 | 15:0 | chroma_skip_threshold_4x4 | unsigned int : 16 |
| 0x104 | 31:16 | intra_sel_4x4_threshold | unsigned int : 16 |
| 0x108 | - | aq_stat_offset | unsigned int |
| 0x10c | - | act_stat_offset | unsigned int |
| 0x110 | - | stats_fifo_offset | unsigned int |

### nvenc_h264_drv_pic_setup_s (struct, 512 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | - | magic | unsigned int |
| 0x004 | - | refpic_cfg | nvenc_h264_surface_cfg_s |
| 0x024 | - | input_cfg | nvenc_h264_surface_cfg_s |
| 0x044 | - | outputpic_cfg | nvenc_h264_surface_cfg_s |
| 0x064 | - | sps_data | nvenc_h264_sps_data_s |
| 0x068 | - | pps_data | nvenc_h264_pps_data_s |
| 0x070 | - | rate_control | nvenc_h264_rc_s |
| 0x0c8 | - | pic_control | nvenc_h264_pic_control_s |
| 0x1dc | - | half_scaled_outputpic_cfg | nvenc_h264_surface_cfg_s |
| 0x1fc | - | gpTimer_timeout_val | unsigned int |

### nvenc_h265_surface_cfg_s (struct, 32 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | - | frame_width_minus1 | unsigned short |
| 0x002 | - | frame_height_minus1 | unsigned short |
| 0x004 | - | sfc_pitch | unsigned short |
| 0x006 | - | sfc_pitch_chroma | unsigned short |
| 0x008 | - | sfc_trans_mode | unsigned short |
| 0x00a | - | reserved2 | unsigned short |
| 0x00c | - | luma_top_frm_offset | unsigned int |
| 0x010 | - | luma_bot_offset | unsigned int |
| 0x014 | - | chroma_top_frm_offset | unsigned int |
| 0x018 | - | chroma_bot_offset | unsigned int |
| 0x01c | 6:0 | block_height | unsigned int : 7 |
| 0x01c | 7 | tiled_16x16 | unsigned int : 1 |
| 0x01c | 9:8 | memory_mode | unsigned int : 2 |
| 0x01c | 10 | nv21_enable | unsigned int : 1 |
| 0x01c | 12:11 | input_bl_mode | unsigned int : 2 |
| 0x01c | 31:13 | reserved | unsigned int : 19 |

### nvenc_h265_sps_data_s (struct, 8 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | 1:0 | chroma_format_idc | unsigned int : 2 |
| 0x000 | 2 | separate_colour_plane_flag | unsigned int : 1 |
| 0x000 | 6:3 | log2_max_pic_order_cnt_lsb_minus4 | unsigned int : 4 |
| 0x000 | 8:7 | min_cu_size | unsigned int : 2 |
| 0x000 | 10:9 | max_cu_size | unsigned int : 2 |
| 0x000 | 12:11 | min_tu_size | unsigned int : 2 |
| 0x000 | 14:13 | max_tu_size | unsigned int : 2 |
| 0x000 | 15 | reserved0 | unsigned int : 1 |
| 0x000 | 17:16 | max_transform_depth_inter | unsigned int : 2 |
| 0x000 | 19:18 | max_transform_depth_intra | unsigned int : 2 |
| 0x000 | 20 | pcm_enabled_flag | unsigned int : 1 |
| 0x000 | 21 | pcm_loop_filter_disable_flag | unsigned int : 1 |
| 0x000 | 22 | long_term_ref_pics_present_flag | unsigned int : 1 |
| 0x000 | 23 | amp_enabled_flag | unsigned int : 1 |
| 0x000 | 24 | strong_intra_smoothing_enabled_flag | unsigned int : 1 |
| 0x000 | 31:25 | num_short_term_ref_pic_sets | unsigned int : 7 |
| 0x004 | 4:0 | num_long_term_ref_pics_sps | unsigned int : 5 |
| 0x004 | 8:5 | bit_depth_minus_8 | unsigned int : 4 |
| 0x004 | 9 | sample_adaptive_offset_enabled_flag | unsigned int : 1 |
| 0x004 | 10 | sps_temporal_mvp_enabled_flag | unsigned int : 1 |
| 0x004 | 31:11 | reserved1 | unsigned int : 21 |

### nvenc_h265_pps_data_s (struct, 8 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | 7:0 | pic_param_set_id | unsigned int : 8 |
| 0x000 | 12:8 | num_ref_idx_l0_active_minus1 | unsigned int : 5 |
| 0x000 | 17:13 | num_ref_idx_l1_active_minus1 | unsigned int : 5 |
| 0x000 | 18 | constrained_intra_pred_flag | unsigned int : 1 |
| 0x000 | 19 | transquant_bypass_enabled_flag | unsigned int : 1 |
| 0x000 | 20 | transform_skip_enabled_flag | unsigned int : 1 |
| 0x000 | 21 | deblocking_filter_override_enabled_flag | unsigned int : 1 |
| 0x000 | 22 | pps_loop_filter_across_slices_enabled_flag | unsigned int : 1 |
| 0x000 | 23 | cu_qp_delta_enabled_flag | unsigned int : 1 |
| 0x000 | 24 | lists_modification_present_flag | unsigned int : 1 |
| 0x000 | 25 | output_flag_present_flag | unsigned int : 1 |
| 0x000 | 26 | cabac_init_present_flag | unsigned int : 1 |
| 0x000 | 27 | pps_slice_chroma_qp_offsets_present | unsigned int : 1 |
| 0x000 | 28 | weighted_pred_flag | unsigned int : 1 |
| 0x000 | 29 | weighted_bipred_flag | unsigned int : 1 |
| 0x000 | 31:30 | reserved | unsigned int : 2 |
| 0x004 | 5:0 | pic_init_qp_minus26 | int : 6 |
| 0x004 | 10:6 | pps_cb_qp_offset | int : 5 |
| 0x004 | 15:11 | pps_cr_qp_offset | int : 5 |
| 0x004 | 16 | dependent_slice_segments_enabled_flag | unsigned int : 1 |
| 0x004 | 17 | sign_data_hiding_enabled_flag | unsigned int : 1 |
| 0x004 | 19:18 | diff_cu_qp_delta_depth | unsigned int : 2 |
| 0x004 | 22:20 | log2_parallel_merge_level_minus2 | unsigned int : 3 |
| 0x004 | 25:23 | num_extra_slice_header_bits | unsigned int : 3 |
| 0x004 | 31:26 | reserved1 | int : 6 |

### nvenc_h265_rc_s (struct, 96 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | - | hrd_type | unsigned char |
| 0x001 | - | QP | unsigned char[3] |
| 0x004 | - | minQP | unsigned char[3] |
| 0x007 | - | maxQP | unsigned char[3] |
| 0x00a | - | maxQPD | unsigned char |
| 0x00b | - | baseQPD | unsigned char |
| 0x00c | - | rhopbi | int[3] |
| 0x018 | - | framerate | int |
| 0x01c | - | buffersize | unsigned int |
| 0x020 | - | nal_cpb_size | int |
| 0x024 | - | nal_bitrate | int |
| 0x028 | - | vcl_cpb_size | int |
| 0x02c | - | vcl_bitrate | int |
| 0x030 | - | gop_length | unsigned int |
| 0x034 | - | Np | int |
| 0x038 | - | Bmin | int |
| 0x03c | - | Ravg | int |
| 0x040 | - | R | int |
| 0x044 | - | ab_alpha | unsigned char |
| 0x045 | - | ab_beta | unsigned char |
| 0x046 | - | prev_act | unsigned short |
| 0x048 | - | reserved0 | unsigned char |
| 0x049 | - | single_frame_vbv | unsigned char |
| 0x04a | - | two_pass_rc | unsigned char |
| 0x04b | - | rc_class | unsigned char |
| 0x04c | - | first_pass_source_half_scaled | unsigned char |
| 0x04d | - | i_size_ratio_x | unsigned char |
| 0x04e | - | i_size_ratio_y | unsigned char |
| 0x04f | - | aqMode | unsigned char |
| 0x050 | - | dump_aq_stats | unsigned char |
| 0x051 | - | ext_scene_change_flag | unsigned char |
| 0x052 | - | ext_picture_rc_hints | unsigned char |
| 0x053 | - | session_max_qp | unsigned char |
| 0x054 | - | ext_intra_satd | unsigned int |
| 0x058 | - | reserved2 | unsigned char[8] |

### nvenc_h265_strps_s (struct, 80 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | 0 | inter_ref_pic_set_prediction_flag | int : 1 |
| 0x000 | 6:1 | delta_idx_minus1 | int : 6 |
| 0x000 | 7 | delta_rps_sign | int : 1 |
| 0x000 | 23:8 | abs_delta_rps_minus1 | int : 16 |
| 0x000 | 31:24 | reserved | int : 8 |
| 0x004 | - | used_by_curr_pic_flag | unsigned short |
| 0x006 | - | use_delta_flag | unsigned short |
| 0x008 | - | num_negative_pics | short |
| 0x00a | - | num_positive_pics | short |
| 0x00c | - | delta_poc_s0_minus1 | short[16] |
| 0x02c | - | used_by_curr_pic_s0_flag | unsigned short |
| 0x02e | - | delta_poc_s1_minus1 | short[16] |
| 0x04e | - | used_by_curr_pic_s1_flag | unsigned short |

### nvenc_h265_ltrps_s (struct, 120 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | 4:0 | num_long_term_sps | int : 5 |
| 0x000 | 9:5 | num_long_term_pics | int : 5 |
| 0x000 | 31:10 | reserved0 | int : 22 |
| 0x004 | - | lt_idx_sps | unsigned char[16] |
| 0x014 | - | poc_lsb_lt | unsigned short[16] |
| 0x034 | - | used_by_curr_pic_lt_flag | unsigned short |
| 0x036 | - | delta_poc_msb_present_flag | unsigned short |
| 0x038 | - | delta_poc_msb_cycle_lt | int[16] |

### nvenc_h265_ref_pic_list_modification_s (struct, 36 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | 4:0 | NumPocTotalCurr | int : 5 |
| 0x000 | 5 | ref_pic_list_mod_flag_l0 | int : 1 |
| 0x000 | 6 | ref_pic_list_mod_flag_l1 | int : 1 |
| 0x000 | 31:7 | reserved0 | int : 25 |
| 0x004 | - | list_entry_l0 | unsigned char[16] |
| 0x014 | - | list_entry_l1 | unsigned char[16] |

### nvenc_mv_hevc_cfg_s (struct, 12 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | 0 | vps_poc_lsb_not_present_flag | unsigned int : 1 |
| 0x000 | 1 | vps_default_ref_layers_active_flag | unsigned int : 1 |
| 0x000 | 2 | vps_max_one_active_ref_layer_flag | unsigned int : 1 |
| 0x000 | 8:3 | vps_num_direct_ref_layers | unsigned int : 6 |
| 0x000 | 9 | slh_discardable_flag | unsigned int : 1 |
| 0x000 | 10 | slh_cross_layer_bla_flag | unsigned int : 1 |
| 0x000 | 16:11 | slh_num_active_ref_layer_pics | unsigned int : 6 |
| 0x000 | 17 | slh_inter_layer_pred_enabled_flag | unsigned int : 1 |
| 0x000 | 23:18 | slh_num_inter_layer_ref_pics_minus1 | unsigned int : 6 |
| 0x000 | 31:24 | reserved0 | unsigned int : 8 |
| 0x004 | - | slh_inter_layer_pred_layer_idc | unsigned char[8] |

### nvenc_h265_pic_control_s (struct, 536 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | - | l0 | char[8] |
| 0x008 | - | l1 | char[8] |
| 0x010 | - | temp_dist_l0 | char[8] |
| 0x018 | - | temp_dist_l1 | char[8] |
| 0x020 | - | dist_scale_factor | short[8][8] |
| 0x0a0 | - | diff_pic_order_cnt_zero | unsigned int[2] |
| 0x0a8 | - | max_slice_size | unsigned int |
| 0x0ac | - | max_byte_count_before_resid_zero | unsigned int |
| 0x0b0 | 0 | no_output_of_prior_pics_flag | unsigned short : 1 |
| 0x0b0 | 1 | pic_output_flag | unsigned short : 1 |
| 0x0b0 | 2 | mode_decision_only_flag | unsigned short : 1 |
| 0x0b0 | 3 | cu_early_terminatiom_enable | unsigned short : 1 |
| 0x0b0 | 4 | input_sub_sampling | unsigned short : 1 |
| 0x0b0 | 5 | output_sub_sampling | unsigned short : 1 |
| 0x0b0 | 15:6 | reserved0 | unsigned short : 10 |
| 0x0b2 | - | pic_order_cnt_lsb | unsigned short |
| 0x0b4 | - | num_forced_slices_minus1 | unsigned char |
| 0x0b5 | - | num_me_controls_minus1 | unsigned char |
| 0x0b6 | - | num_md_controls_minus1 | unsigned char |
| 0x0b7 | - | num_q_controls_minus1 | unsigned char |
| 0x0b8 | - | slice_control_offset | unsigned int |
| 0x0bc | - | me_control_offset | unsigned int |
| 0x0c0 | - | md_control_offset | unsigned int |
| 0x0c4 | - | q_control_offset | unsigned int |
| 0x0c8 | - | hist_buf_size | unsigned int |
| 0x0cc | - | bitstream_buf_size | unsigned int |
| 0x0d0 | - | bitstream_start_pos | unsigned int |
| 0x0d4 | 1:0 | pic_type | unsigned int : 2 |
| 0x0d4 | 2 | ref_pic_flag | unsigned int : 1 |
| 0x0d4 | 3 | slice_mode | unsigned int : 1 |
| 0x0d4 | 4 | cabac_zero_word_enable | unsigned int : 1 |
| 0x0d4 | 7:5 | codec | unsigned int : 3 |
| 0x0d4 | 13:8 | ceil_log2_pic_size_in_ctbs | unsigned int : 6 |
| 0x0d4 | 18:14 | sao_luma_mode | unsigned int : 5 |
| 0x0d4 | 23:19 | sao_chroma_mode | unsigned int : 5 |
| 0x0d4 | 31:24 | reserved1 | unsigned int : 8 |
| 0x0d8 | - | mpec_threshold | unsigned int |
| 0x0dc | - | slice_stat_offset | unsigned int |
| 0x0e0 | - | mpec_stat_offset | unsigned int |
| 0x0e4 | - | aq_stat_offset | unsigned int |
| 0x0e8 | 0 | short_term_ref_pic_set_sps_flag | unsigned int : 1 |
| 0x0e8 | 6:1 | short_term_ref_pic_set_idx | unsigned int : 6 |
| 0x0e8 | 7 | e4byteStartCode | unsigned int : 1 |
| 0x0e8 | 13:8 | nal_unit_type | unsigned int : 6 |
| 0x0e8 | 19:14 | nuh_layer_id | unsigned int : 6 |
| 0x0e8 | 22:20 | nuh_temporal_id_plus1 | unsigned int : 3 |
| 0x0e8 | 23 | qpfifo | unsigned int : 1 |
| 0x0e8 | 24 | enable_source_image_padding | unsigned int : 1 |
| 0x0e8 | 26:25 | luma_padding_mode | unsigned int : 2 |
| 0x0e8 | 28:27 | chroma_padding_mode | unsigned int : 2 |
| 0x0e8 | 29 | stats_fifo_enable | unsigned int : 1 |
| 0x0e8 | 31:30 | reserved2 | unsigned int : 2 |
| 0x0ec | - | short_term_rps | nvenc_h265_strps_s |
| 0x13c | - | long_term_rps | nvenc_h265_ltrps_s |
| 0x1b4 | - | ref_pic_list_modification | nvenc_h265_ref_pic_list_modification_s |
| 0x1d8 | - | rc_pass2_offset | unsigned int |
| 0x1dc | - | wp_control_offset | unsigned int |
| 0x1e0 | - | num_wp_controls_minus1 | unsigned char |
| 0x1e1 | - | stripID | unsigned char |
| 0x1e2 | - | strips_in_frame | unsigned char |
| 0x1e3 | - | slice_idx_start | unsigned char |
| 0x1e4 | - | slice_encoding_row_start | unsigned short |
| 0x1e6 | - | slice_encoding_row_num | unsigned short |
| 0x1e8 | - | mv_hevc_cfg | nvenc_mv_hevc_cfg_s |
| 0x1f4 | 15:0 | chroma_skip_threshold_4x4 | unsigned int : 16 |
| 0x1f4 | 31:16 | longTermFlag | unsigned int : 16 |
| 0x1f8 | - | poc_entry_l0 | char[8] |
| 0x200 | - | poc_entry_l1 | char[8] |
| 0x208 | - | same_poc | unsigned int[2] |
| 0x210 | - | act_stat_offset | unsigned int |
| 0x214 | - | stats_fifo_offset | unsigned int |

### nvenc_h265_drv_pic_setup_s (struct, 1024 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | - | magic | unsigned int |
| 0x004 | - | refpic_cfg | nvenc_h265_surface_cfg_s |
| 0x024 | - | input_cfg | nvenc_h265_surface_cfg_s |
| 0x044 | - | outputpic_cfg | nvenc_h265_surface_cfg_s |
| 0x064 | - | sps_data | nvenc_h265_sps_data_s |
| 0x06c | - | pps_data | nvenc_h265_pps_data_s |
| 0x074 | - | rate_control | nvenc_h265_rc_s |
| 0x0d4 | - | pic_control | nvenc_h265_pic_control_s |
| 0x2ec | - | half_scaled_outputpic_cfg | nvenc_h265_surface_cfg_s |
| 0x30c | - | gpTimer_timeout_val | unsigned int |
| 0x310 | - | reserved | unsigned char[240] |

### nvenc_h265_md_control_s (struct, 128 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | - | intra_refresh_cnt | unsigned short |
| 0x002 | - | intra_refresh_offs | unsigned short |
| 0x004 | - | h265_intra_luma4x4_mode_enable | unsigned int |
| 0x008 | - | h265_intra_luma8x8_mode_enable | unsigned int |
| 0x00c | - | h265_intra_luma16x16_mode_enable | unsigned int |
| 0x010 | - | h265_intra_luma32x32_mode_enable | unsigned int |
| 0x014 | - | h265_intra_luma64x64_mode_enable | unsigned int |
| 0x018 | 29:0 | h265_intra_luma_mode_enable_leftbits | unsigned int : 30 |
| 0x018 | 31:30 | reserved0 | unsigned int : 2 |
| 0x01c | 0 | cu16x16_part_2Nx2N_enable | unsigned char : 1 |
| 0x01c | 1 | cu16x16_part_2NxN_enable | unsigned char : 1 |
| 0x01c | 2 | cu16x16_part_Nx2N_enable | unsigned char : 1 |
| 0x01c | 3 | cu16x16_part_NxN_enable | unsigned char : 1 |
| 0x01c | 4 | cu16x16_part_2NxnU_enable | unsigned char : 1 |
| 0x01c | 5 | cu16x16_part_2NxnD_enable | unsigned char : 1 |
| 0x01c | 6 | cu16x16_part_nLx2N_enable | unsigned char : 1 |
| 0x01c | 7 | cu16x16_part_nRx2N_enable | unsigned char : 1 |
| 0x01c | 8 | cu32x32_part_2Nx2N_enable | unsigned char : 1 |
| 0x01c | 9 | cu32x32_part_2NxN_enable | unsigned char : 1 |
| 0x01c | 10 | cu32x32_part_Nx2N_enable | unsigned char : 1 |
| 0x01c | 11 | cu32x32_part_NxN_enable | unsigned char : 1 |
| 0x01c | 12 | cu32x32_part_2NxnU_enable | unsigned char : 1 |
| 0x01c | 13 | cu32x32_part_2NxnD_enable | unsigned char : 1 |
| 0x01c | 14 | cu32x32_part_nLx2N_enable | unsigned char : 1 |
| 0x01c | 15 | cu32x32_part_nRx2N_enable | unsigned char : 1 |
| 0x01c | 16 | cu64x64_part_2Nx2N_enable | unsigned char : 1 |
| 0x01c | 17 | cu64x64_part_2NxN_enable | unsigned char : 1 |
| 0x01c | 18 | cu64x64_part_Nx2N_enable | unsigned char : 1 |
| 0x01c | 19 | cu64x64_part_NxN_enable | unsigned char : 1 |
| 0x01c | 20 | cu64x64_part_2NxnU_enable | unsigned char : 1 |
| 0x01c | 21 | cu64x64_part_2NxnD_enable | unsigned char : 1 |
| 0x01c | 22 | cu64x64_part_nLx2N_enable | unsigned char : 1 |
| 0x01c | 23 | cu64x64_part_nRx2N_enable | unsigned char : 1 |
| 0x01c | 24 | intra_mode_4x4_enable | unsigned char : 1 |
| 0x01c | 25 | intra_mode_8x8_enable | unsigned char : 1 |
| 0x01c | 26 | intra_mode_16x16_enable | unsigned char : 1 |
| 0x01c | 27 | intra_mode_32x32_enable | unsigned char : 1 |
| 0x01c | 28 | intra_mode_64x64_enable | unsigned char : 1 |
| 0x01c | 31:29 | priority_ipred_type_ip1 | unsigned char : 3 |
| 0x020 | 4:0 | h265_intra_chroma_mode_enable | unsigned int : 5 |
| 0x020 | 10:5 | inter_penalty_factor_for_ip1 | unsigned int : 6 |
| 0x020 | 11 | tusize_4x4_enable | unsigned int : 1 |
| 0x020 | 12 | tusize_8x8_enable | unsigned int : 1 |
| 0x020 | 13 | tusize_16x16_enable | unsigned int : 1 |
| 0x020 | 14 | tusize_32x32_enable | unsigned int : 1 |
| 0x020 | 15 | intra_tusize_decision | unsigned int : 1 |
| 0x020 | 16 | pskip_enable | unsigned int : 1 |
| 0x020 | 17 | tu_search_basedon_pusize | unsigned int : 1 |
| 0x020 | 31:18 | reserved1 | unsigned int : 14 |
| 0x024 | - | bias_part_2Nx2N | short |
| 0x026 | - | bias_part_2NxN | short |
| 0x028 | - | bias_part_Nx2N | short |
| 0x02a | - | bias_part_NxN | short |
| 0x02c | - | bias_part_2NxnU | short |
| 0x02e | - | bias_part_2NxnD | short |
| 0x030 | - | bias_part_nLx2N | short |
| 0x032 | - | bias_part_nRxN | short |
| 0x034 | - | bias_cusize_8x8 | short |
| 0x036 | - | bias_cusize_16x16 | short |
| 0x038 | - | bias_cusize_32x32 | short |
| 0x03a | - | bias_cusize_64x64 | short |
| 0x03c | - | bias_pskip | short |
| 0x03e | - | bias_intra_over_inter | short |
| 0x040 | - | bias_intra_most_prob | short |
| 0x042 | - | bias_qpp | short |
| 0x044 | - | bias_transform_skip | short |
| 0x046 | - | mv_cost_bias | unsigned short |
| 0x048 | - | pskip_esc_threshold | unsigned short |
| 0x04a | - | tempmv_wt_spread_threshold | unsigned short |
| 0x04c | 15:0 | tempmv_wt_distort_threshold | unsigned int : 16 |
| 0x04c | 16 | mv_cost_predictor_control | unsigned int : 1 |
| 0x04c | 17 | mv_cost_enable | unsigned int : 1 |
| 0x04c | 18 | chroma_eval_mode | unsigned int : 1 |
| 0x04c | 22:19 | ip_search_mode | unsigned int : 4 |
| 0x04c | 23 | multiply_bias_with_lambda | unsigned int : 1 |
| 0x04c | 24 | force_ipcm | unsigned int : 1 |
| 0x04c | 25 | early_termination_ip1 | unsigned int : 1 |
| 0x04c | 28:26 | tu_search_num_cu16 | unsigned int : 3 |
| 0x04c | 31:29 | tu_search_num_cu32 | unsigned int : 3 |
| 0x050 | - | early_termination_mode_ip1 | unsigned int |
| 0x054 | - | bias_tu_4x4 | short |
| 0x056 | - | bias_tu_8x8 | short |
| 0x058 | - | bias_tu_16x16 | short |
| 0x05a | - | bias_tu_32x32 | short |
| 0x05c | 6:0 | num_1div8_lambda_ssd | short : 7 |
| 0x05c | 7 | skip_evaluate_enable_cu8 | short : 1 |
| 0x05c | 8 | skip_evaluate_enable_cu16 | short : 1 |
| 0x05c | 9 | skip_evaluate_enable_cu32 | short : 1 |
| 0x05c | 10 | skip_evaluate_enable_cu64 | short : 1 |
| 0x05c | 11 | reserved2 | short : 1 |
| 0x05c | 15:12 | intra_ssd_cnt_4x4 | short : 4 |
| 0x05c | 19:16 | intra_ssd_cnt_8x8 | short : 4 |
| 0x05c | 23:20 | intra_ssd_cnt_16x16 | short : 4 |
| 0x05c | 27:24 | intra_ssd_cnt_32x32 | short : 4 |
| 0x05c | 30:28 | rdo_level | short : 3 |
| 0x05c | 31 | reserved3 | short : 1 |
| 0x060 | - | bias_skip | short |
| 0x062 | - | bias_intra_32x32 | short |
| 0x064 | - | bias_intra_16x16 | short |
| 0x066 | - | bias_intra_8x8 | short |
| 0x068 | - | bias_intra_4x4 | short |
| 0x06a | - | reserved | unsigned char[22] |

### nvenc_h265_slice_control_s (struct, 64 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | 18:0 | num_ctus | unsigned int : 19 |
| 0x000 | 26:19 | qp_avr | unsigned int : 8 |
| 0x000 | 31:27 | reserved0 | unsigned int : 5 |
| 0x004 | 0 | dependent_slice_segment_flag | unsigned int : 1 |
| 0x004 | 2:1 | slice_type | unsigned int : 2 |
| 0x004 | 5:3 | five_minus_max_num_merge_cand | unsigned int : 3 |
| 0x004 | 6 | cabac_init_flag | unsigned int : 1 |
| 0x004 | 7 | deblocking_filter_override_flag | unsigned int : 1 |
| 0x004 | 8 | slice_deblocking_filter_disabled_flag | unsigned int : 1 |
| 0x004 | 9 | slice_loop_filter_across_slices_enabled_flag | unsigned int : 1 |
| 0x004 | 17:10 | qp_slice_min | unsigned int : 8 |
| 0x004 | 25:18 | qp_slice_max | unsigned int : 8 |
| 0x004 | 26 | force_intra | unsigned int : 1 |
| 0x004 | 27 | slice_sao_luma_flag | unsigned int : 1 |
| 0x004 | 28 | slice_sao_chroma_flag | unsigned int : 1 |
| 0x004 | 31:29 | reserved1 | unsigned int : 3 |
| 0x008 | 3:0 | slice_beta_offset_div2 | int : 4 |
| 0x008 | 7:4 | slice_tc_offset_div2 | int : 4 |
| 0x008 | 12:8 | slice_cb_qp_offset | int : 5 |
| 0x008 | 17:13 | slice_cr_qp_offset | int : 5 |
| 0x008 | 18 | slice_temporal_mvp_enabled_flag | unsigned int : 1 |
| 0x008 | 19 | collocated_from_l0_flag | unsigned int : 1 |
| 0x008 | 24:20 | collocated_ref_idx | unsigned int : 5 |
| 0x008 | 31:25 | reserved2 | int : 7 |
| 0x00c | 0 | num_ref_idx_active_override_flag | unsigned int : 1 |
| 0x00c | 5:1 | num_ref_idx_l0_active_minus1 | unsigned int : 5 |
| 0x00c | 10:6 | num_ref_idx_l1_active_minus1 | unsigned int : 5 |
| 0x00c | 14:11 | me_control_idx | unsigned int : 4 |
| 0x00c | 18:15 | md_control_idx | unsigned int : 4 |
| 0x00c | 22:19 | q_control_idx | unsigned int : 4 |
| 0x00c | 26:23 | wp_control_idx | unsigned int : 4 |
| 0x00c | 31:27 | reserved3 | unsigned int : 5 |
| 0x010 | 0 | limit_slice_top_boundary | unsigned int : 1 |
| 0x010 | 1 | limit_slice_bot_boundary | unsigned int : 1 |
| 0x010 | 2 | limit_slice_left_boundary | unsigned int : 1 |
| 0x010 | 3 | limit_slice_right_boundary | unsigned int : 1 |
| 0x010 | 4 | ROI_enable | unsigned int : 1 |
| 0x010 | 8:5 | ROI_me_control_idx | unsigned int : 4 |
| 0x010 | 12:9 | ROI_md_control_idx | unsigned int : 4 |
| 0x010 | 16:13 | ROI_q_control_idx | unsigned int : 4 |
| 0x010 | 24:17 | ROI_qp_delta | unsigned int : 8 |
| 0x010 | 31:25 | reserved4 | unsigned int : 7 |
| 0x014 | 15:0 | ROI_top_mbx | unsigned int : 16 |
| 0x014 | 31:16 | ROI_top_mby | unsigned int : 16 |
| 0x018 | 15:0 | ROI_bot_mbx | unsigned int : 16 |
| 0x018 | 31:16 | ROI_bot_mby | unsigned int : 16 |
| 0x01c | - | reserved5 | unsigned char[36] |

### nvenc_h265_quant_control_s (struct, 16 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | - | qpp_run_vector_4x4 | unsigned short |
| 0x002 | - | qpp_run_vector_8x8 | unsigned short[3] |
| 0x008 | - | qpp_luma8x8_cost | unsigned char |
| 0x009 | - | qpp_luma16x16_cost | unsigned char |
| 0x00a | - | qpp_chroma_cost | unsigned char |
| 0x008 | 25:24 | qpp_mode | unsigned char : 2 |
| 0x008 | 29:26 | reserved0 | unsigned char : 4 |
| 0x00c | - | reserved1 | unsigned int |

### nvenc_vp9_filter_cfg_s (struct, 16 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | - | filter_level | unsigned char[8] |
| 0x008 | - | ref_delta | char[4] |
| 0x00c | - | mode_delta | char[2] |
| 0x00c | 16 | disable | unsigned char : 1 |
| 0x00c | 19:17 | sharpness | unsigned char : 3 |
| 0x00c | 20 | baselevel_gt32 | unsigned char : 1 |
| 0x00c | 23:21 | reserved | unsigned char : 3 |
| 0x00f | - | reserved2 | unsigned char |

### vp9_round_cfg_s (struct, 4 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | 2:0 | round_chroma_ac | unsigned int : 3 |
| 0x000 | 5:3 | round_chroma_dc | unsigned int : 3 |
| 0x000 | 8:6 | round_luma_ac | unsigned int : 3 |
| 0x000 | 11:9 | round_luma_dc | unsigned int : 3 |
| 0x000 | 14:12 | round_delta_inter | unsigned int : 3 |
| 0x000 | 31:15 | reserved | unsigned int : 17 |

### nvenc_vp9_quant_cfg_s (struct, 44 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | - | qindex_seg | unsigned char[8] |
| 0x008 | 4:0 | delta_y_dc | int : 5 |
| 0x008 | 9:5 | delta_uv_dc | int : 5 |
| 0x008 | 14:10 | delta_uv_ac | int : 5 |
| 0x008 | 31:15 | reserved | int : 17 |
| 0x00c | - | round_seg | vp9_round_cfg_s[8] |

### nvenc_vp9_modedma_cfg_s (struct, 4 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | 5:0 | tile_width | unsigned int : 6 |
| 0x000 | 11:6 | tile_height | unsigned int : 6 |
| 0x000 | 17:12 | tile_pos_x | unsigned int : 6 |
| 0x000 | 31:18 | reserved | unsigned int : 14 |

### nvenc_vp9_smalle_config_s (struct, 4 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | 0 | high_prec_mv_enable | unsigned int : 1 |
| 0x000 | 1 | temporal_mv_enable | unsigned int : 1 |
| 0x000 | 4:2 | transform_mode | unsigned int : 3 |
| 0x000 | 5 | lossless_enable | unsigned int : 1 |
| 0x000 | 8:6 | mocomp_filter_type | unsigned int : 3 |
| 0x000 | 9 | tile_enable | unsigned int : 1 |
| 0x000 | 10 | segment_enable | unsigned int : 1 |
| 0x000 | 11 | segment_upd_enable | unsigned int : 1 |
| 0x000 | 12 | segment_temp_enable | unsigned int : 1 |
| 0x000 | 31:13 | reserved | unsigned int : 19 |

### nvenc_vp9_pic_control_s (struct, 112 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | 12:0 | pic_width | unsigned int : 13 |
| 0x000 | 25:13 | pic_height | unsigned int : 13 |
| 0x000 | 26 | rec_disable | unsigned int : 1 |
| 0x000 | 27 | type | unsigned int : 1 |
| 0x000 | 29:28 | refframe | unsigned int : 2 |
| 0x000 | 31:30 | reserved | unsigned int : 2 |
| 0x004 | - | ref_index | unsigned char[8] |
| 0x00c | - | skip_mode | unsigned char[8] |
| 0x014 | - | filter_cfg | nvenc_vp9_filter_cfg_s |
| 0x024 | - | quant_cfg | nvenc_vp9_quant_cfg_s |
| 0x050 | - | smalle_cfg | nvenc_vp9_smalle_config_s |
| 0x054 | - | num_tile_controls_minus1 | unsigned int |
| 0x058 | - | tile_controls_offset | unsigned int |
| 0x05c | - | bitstream_buf_start_pos | unsigned int |
| 0x060 | - | bitstream_buf_size | unsigned int |
| 0x064 | - | combined_linebuf_size | unsigned int |
| 0x068 | - | filterline_linebuf_size | unsigned int |
| 0x06c | - | filtercol_linebuf_size | unsigned int |

### nvenc_vp9_tile_control_s (struct, 64 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | 5:0 | col_pos | unsigned int : 6 |
| 0x000 | 29:6 | bs_size | unsigned int : 24 |
| 0x000 | 31:30 | reserved | unsigned int : 2 |
| 0x004 | - | mode_dma_cfg | nvenc_vp9_modedma_cfg_s |
| 0x008 | - | tile_idx | unsigned char |
| 0x009 | - | reserved2 | unsigned char[55] |

### nvenc_vp9_rc_s (struct, 56 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | - | QP | unsigned char[3] |
| 0x003 | - | minQP | unsigned char[3] |
| 0x006 | - | maxQP | unsigned char[3] |
| 0x009 | - | reserved | unsigned char[3] |
| 0x00c | - | rhopbi | int[3] |
| 0x018 | - | framerate | int |
| 0x01c | - | buffersize | unsigned int |
| 0x020 | - | nal_cpb_size | int |
| 0x024 | - | nal_bitrate | int |
| 0x028 | - | gop_length | int |
| 0x02c | - | Bmin | int |
| 0x030 | - | Ravg | int |
| 0x034 | - | R | int |

### nvenc_vp9_pic_stat_s (struct, 64 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | - | picture_index | unsigned int |
| 0x004 | 1:0 | error_status | unsigned int : 2 |
| 0x004 | 31:2 | ucode_error_status | unsigned int : 30 |
| 0x008 | - | total_byte_count | unsigned int |
| 0x00c | - | bitstream_start_pos | unsigned int |
| 0x010 | - | pic_type | unsigned short |
| 0x012 | - | avgQP | unsigned short |
| 0x014 | - | cycle_count | unsigned int |
| 0x018 | - | intra_cu32x32_count | unsigned int |
| 0x01c | - | inter_cu32x32_count | unsigned int |
| 0x020 | - | intra_cu16x16_count | unsigned int |
| 0x024 | - | inter_cu16x16_count | unsigned int |
| 0x028 | - | intra_cu8x8_count | unsigned int |
| 0x02c | - | inter_cu8x8_count | unsigned int |
| 0x030 | - | cumulative_intra_cost | unsigned int |
| 0x034 | - | cumulative_inter_cost | unsigned int |
| 0x038 | - | total_intra_cost | unsigned int |
| 0x03c | - | total_inter_cost | unsigned int |

### nvenc_vp8_surface_cfg_s (struct, 28 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | - | frame_width_minus1 | unsigned short |
| 0x002 | - | frame_height_minus1 | unsigned short |
| 0x004 | 9:0 | sfc_pitch | unsigned int : 10 |
| 0x004 | 19:10 | sfc_pitch_chroma | unsigned int : 10 |
| 0x004 | 31:20 | reserved2 | unsigned int : 12 |
| 0x008 | 3:0 | sfc_trans_mode | unsigned int : 4 |
| 0x008 | 10:4 | block_height | unsigned int : 7 |
| 0x008 | 11 | tiled_16x16 | unsigned int : 1 |
| 0x008 | 13:12 | memory_mode | unsigned int : 2 |
| 0x008 | 15:14 | input_bl_mode | unsigned int : 2 |
| 0x008 | 31:16 | reserved | unsigned int : 16 |
| 0x00c | - | luma_top_frm_offset | unsigned int |
| 0x010 | - | luma_bot_offset | unsigned int |
| 0x014 | - | chroma_top_frm_offset | unsigned int |
| 0x018 | - | chroma_bot_offset | unsigned int |

### nvenc_vp8_sequence_data_s (struct, 4 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | 1:0 | horiz_scale | unsigned int : 2 |
| 0x000 | 3:2 | vert_scale | unsigned int : 2 |
| 0x000 | 31:4 | reserved | unsigned int : 28 |

### nvenc_vp8_picture_data_s (struct, 28 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | 0 | frame_type | unsigned int : 1 |
| 0x000 | 3:1 | version | unsigned int : 3 |
| 0x000 | 4 | show_frame | unsigned int : 1 |
| 0x000 | 5 | clr_type | unsigned int : 1 |
| 0x000 | 6 | clamp_type | unsigned int : 1 |
| 0x000 | 8:7 | filter_type | unsigned int : 2 |
| 0x000 | 14:9 | filter_level | unsigned int : 6 |
| 0x000 | 17:15 | sharpness_level | unsigned int : 3 |
| 0x000 | 18 | mode_ref_lf_delta_enabled | unsigned int : 1 |
| 0x000 | 19 | mode_ref_lf_delta_update | unsigned int : 1 |
| 0x000 | 20 | ref_lf_deltas_update_0 | unsigned int : 1 |
| 0x000 | 21 | ref_lf_deltas_update_1 | unsigned int : 1 |
| 0x000 | 22 | ref_lf_deltas_update_2 | unsigned int : 1 |
| 0x000 | 23 | ref_lf_deltas_update_3 | unsigned int : 1 |
| 0x000 | 24 | mode_lf_deltas_update_0 | unsigned int : 1 |
| 0x000 | 25 | mode_lf_deltas_update_1 | unsigned int : 1 |
| 0x000 | 26 | mode_lf_deltas_update_2 | unsigned int : 1 |
| 0x000 | 27 | mode_lf_deltas_update_3 | unsigned int : 1 |
| 0x000 | 31:28 | reserved0 | unsigned int : 4 |
| 0x004 | - | ref_lf_deltas | signed char[4] |
| 0x008 | - | mode_lf_deltas | signed char[4] |
| 0x00c | 1:0 | multi_token_partition | unsigned int : 2 |
| 0x00c | 2 | refresh_entropy_probs | unsigned int : 1 |
| 0x00c | 3 | mb_no_coeff_skip | unsigned int : 1 |
| 0x00c | 4 | update_ymode_prob | unsigned int : 1 |
| 0x00c | 5 | update_uvmode_prob | unsigned int : 1 |
| 0x00c | 12:6 | base_qindex | unsigned int : 7 |
| 0x00c | 13 | refresh_last_frame | unsigned int : 1 |
| 0x00c | 14 | refresh_golden_frame | unsigned int : 1 |
| 0x00c | 15 | refresh_alt_ref_frame | unsigned int : 1 |
| 0x00c | 17:16 | copy_buffer_to_gf | unsigned int : 2 |
| 0x00c | 19:18 | copy_buffer_to_arf | unsigned int : 2 |
| 0x00c | 20 | ref_frame_sign_bias_gf | unsigned int : 1 |
| 0x00c | 21 | ref_frame_sign_bias_arf | unsigned int : 1 |
| 0x00c | 22 | fixed_ref_frame_probs | unsigned int : 1 |
| 0x00c | 31:23 | reserved1 | unsigned int : 9 |
| 0x010 | 4:0 | y1dc_delta_q | signed int : 5 |
| 0x010 | 9:5 | y2dc_delta_q | signed int : 5 |
| 0x010 | 14:10 | y2ac_delta_q | signed int : 5 |
| 0x010 | 19:15 | uvdc_delta_q | signed int : 5 |
| 0x010 | 24:20 | uvac_delta_q | signed int : 5 |
| 0x010 | 25 | segmentation_enabled | unsigned int : 1 |
| 0x010 | 26 | update_mb_segmentation_map | unsigned int : 1 |
| 0x010 | 27 | update_mb_segmentation_data | unsigned int : 1 |
| 0x010 | 28 | mb_segment_abs_delta | unsigned int : 1 |
| 0x010 | 31:29 | reserved2 | unsigned int : 3 |
| 0x014 | - | seg_filter_level | signed char[4] |
| 0x018 | - | seg_qindex | signed char[4] |

### nvenc_vp8_md_control_s (struct, 64 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | 1:0 | early_intra_mode_control | unsigned int : 2 |
| 0x000 | 2 | early_intra_mode_type_16x16dc | unsigned int : 1 |
| 0x000 | 3 | early_intra_mode_type_16x16h | unsigned int : 1 |
| 0x000 | 4 | early_intra_mode_type_16x16v | unsigned int : 1 |
| 0x000 | 5 | early_ip_is_final | unsigned int : 1 |
| 0x000 | 6 | chroma_eval_mode | unsigned int : 1 |
| 0x000 | 7 | nearest_mv_enable | unsigned int : 1 |
| 0x000 | 8 | near_mv_enable | unsigned int : 1 |
| 0x000 | 9 | zero_mv_enable | unsigned int : 1 |
| 0x000 | 10 | new_mv_enable | unsigned int : 1 |
| 0x000 | 11 | above4x4_mv_enable | unsigned int : 1 |
| 0x000 | 12 | left4x4_mv_enable | unsigned int : 1 |
| 0x000 | 13 | zero4x4_mv_enable | unsigned int : 1 |
| 0x000 | 14 | new4x4_mv_enable | unsigned int : 1 |
| 0x000 | 15 | l0_part_16x16_enable | unsigned int : 1 |
| 0x000 | 16 | l0_part_16x8_enable | unsigned int : 1 |
| 0x000 | 17 | l0_part_8x16_enable | unsigned int : 1 |
| 0x000 | 18 | l0_part_8x8_enable | unsigned int : 1 |
| 0x000 | 19 | pskip_enable | unsigned int : 1 |
| 0x000 | 20 | explicit_eval_nearestmv | unsigned int : 1 |
| 0x000 | 21 | explicit_eval_nearmv | unsigned int : 1 |
| 0x000 | 22 | explicit_eval_left_topmv | unsigned int : 1 |
| 0x000 | 23 | explicit_eval_left_bottommv | unsigned int : 1 |
| 0x000 | 24 | explicit_eval_top_leftmv | unsigned int : 1 |
| 0x000 | 25 | explicit_eval_top_rightmv | unsigned int : 1 |
| 0x000 | 26 | explicit_eval_zeromv | unsigned int : 1 |
| 0x000 | 28:27 | refframe_pic | unsigned int : 2 |
| 0x000 | 31:29 | reserved0 | unsigned int : 3 |
| 0x004 | 8:0 | intra_luma4x4_mode_enable | unsigned int : 9 |
| 0x004 | 12:9 | intra_luma16x16_mode_enable | unsigned int : 4 |
| 0x004 | 16:13 | intra_chroma_mode_enable | unsigned int : 4 |
| 0x004 | 17 | intra_tm_mode_enable | unsigned int : 1 |
| 0x004 | 20:18 | ip_search_mode | unsigned int : 3 |
| 0x004 | 21 | mv_cost_enable | unsigned int : 1 |
| 0x004 | 31:22 | reserved1 | unsigned int : 10 |
| 0x008 | - | early_intra_disable_mpeb_threshold | unsigned short |
| 0x00a | - | bias_favor_intra_16x16_early | short |
| 0x00c | - | lambda_multiplier_intra | unsigned short[4] |
| 0x014 | 15:0 | mdpLambdaCoefMd | unsigned int : 16 |
| 0x014 | 31:16 | mdpLambdaCoefMv | unsigned int : 16 |
| 0x018 | - | bias_intra_16x16 | short |
| 0x01a | - | bias_intra_4x4 | short |
| 0x01c | - | bias_inter_16x16 | short |
| 0x01e | - | bias_inter_16x8 | short |
| 0x020 | - | bias_inter_8x16 | short |
| 0x022 | - | bias_inter_8x8 | short |
| 0x024 | - | bias_nearmv | short |
| 0x026 | - | bias_nearestmv | short |
| 0x028 | - | bias_zeromv | short |
| 0x02a | - | bias_newmv | short |
| 0x02c | - | bias_above4x4mv | short |
| 0x02e | - | bias_left4x4mv | short |
| 0x030 | - | bias_zero4x4mv | short |
| 0x032 | - | bias_new4x4mv | short |
| 0x034 | - | mv_cost_bias | short |
| 0x036 | - | bias_intra_over_inter | short |
| 0x038 | - | intra_refresh_cnt | unsigned short |
| 0x03a | - | intra_refresh_offs | unsigned short |
| 0x03c | - | tempmv_wt_spread_threshold | unsigned short |
| 0x03e | - | tempmv_wt_distort_threshold | unsigned short |

### nvenc_vp8_me_hint_cfg_s (struct, 8 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | 2:0 | self_temporal_stamp_l0 | unsigned int : 3 |
| 0x000 | 3 | self_temporal_explicit | unsigned int : 1 |
| 0x000 | 4 | self_temporal_search | unsigned int : 1 |
| 0x000 | 5 | self_temporal_refine | unsigned int : 1 |
| 0x000 | 6 | self_temporal_enable | unsigned int : 1 |
| 0x000 | 9:7 | coloc_stamp_l0 | unsigned int : 3 |
| 0x000 | 10 | coloc_explicit | unsigned int : 1 |
| 0x000 | 11 | coloc_search | unsigned int : 1 |
| 0x000 | 12 | coloc_refine | unsigned int : 1 |
| 0x000 | 13 | coloc_enable | unsigned int : 1 |
| 0x000 | 16:14 | self_spatial_stamp_l0 | unsigned int : 3 |
| 0x000 | 17 | self_spatial_explicit | unsigned int : 1 |
| 0x000 | 18 | self_spatial_search | unsigned int : 1 |
| 0x000 | 19 | self_spatial_refine | unsigned int : 1 |
| 0x000 | 20 | self_spatial_enable | unsigned int : 1 |
| 0x000 | 31:21 | reserved0 | unsigned int : 11 |
| 0x004 | 2:0 | external_stamp_lastref_stamp | unsigned int : 3 |
| 0x004 | 5:3 | external_stamp_goldref_stamp | unsigned int : 3 |
| 0x004 | 8:6 | external_stamp_altref_stamp | unsigned int : 3 |
| 0x004 | 9 | external_explicit | unsigned int : 1 |
| 0x004 | 10 | external_search | unsigned int : 1 |
| 0x004 | 11 | external_refine | unsigned int : 1 |
| 0x004 | 12 | external_enable | unsigned int : 1 |
| 0x004 | 15:13 | const_mv_stamp_l0 | unsigned int : 3 |
| 0x004 | 16 | const_mv_explicit | unsigned int : 1 |
| 0x004 | 17 | const_mv_search | unsigned int : 1 |
| 0x004 | 18 | const_mv_refine | unsigned int : 1 |
| 0x004 | 19 | const_mv_enable | unsigned int : 1 |
| 0x004 | 31:20 | reserved1 | unsigned int : 12 |

### nvenc_vp8_me_limit_mv_s (struct, 8 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | 0 | mv_limit_enable | unsigned int : 1 |
| 0x000 | 2:1 | left_mvx_frac | unsigned int : 2 |
| 0x000 | 14:3 | left_mvx_int | int : 12 |
| 0x000 | 15 | reserved1 | unsigned int : 1 |
| 0x000 | 17:16 | top_mvy_frac | unsigned int : 2 |
| 0x000 | 27:18 | top_mvy_int | int : 10 |
| 0x000 | 31:28 | reserved2 | unsigned int : 4 |
| 0x004 | 1:0 | right_mvx_frac | unsigned int : 2 |
| 0x004 | 13:2 | right_mvx_int | int : 12 |
| 0x004 | 15:14 | reserved3 | unsigned int : 2 |
| 0x004 | 17:16 | bottom_mvy_frac | unsigned int : 2 |
| 0x004 | 27:18 | bottom_mvy_int | int : 10 |
| 0x004 | 31:28 | reserved4 | unsigned int : 4 |

### nvenc_vp8_me_const_vec_s (struct, 4 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | 1:0 | mvx_frac | unsigned int : 2 |
| 0x000 | 13:2 | mvx_int | int : 12 |
| 0x000 | 15:14 | reserved_x | unsigned int : 2 |
| 0x000 | 17:16 | mvy_frac | unsigned int : 2 |
| 0x000 | 27:18 | mvy_int | int : 10 |
| 0x000 | 31:28 | reserved_y | unsigned int : 4 |

### nvenc_vp8_me_stamp_s (struct, 12 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | - | bitmask | unsigned int[2] |
| 0x008 | 0 | hor_adjust | unsigned int : 1 |
| 0x008 | 1 | ver_adjust | unsigned int : 1 |
| 0x008 | 31:2 | reserved | unsigned int : 30 |

### nvenc_vp8_me_control_s (struct, 136 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | 0 | me_predictor_mode | unsigned int : 1 |
| 0x000 | 1 | refinement_mode | unsigned int : 1 |
| 0x000 | 2 | lambda_mode | unsigned int : 1 |
| 0x000 | 13:3 | const_lambda | unsigned int : 11 |
| 0x000 | 14 | refine_on_search_enable | unsigned int : 1 |
| 0x000 | 15 | me_only_mode | unsigned int : 1 |
| 0x000 | 16 | fps_mvcost | unsigned int : 1 |
| 0x000 | 17 | sps_mvcost | unsigned int : 1 |
| 0x000 | 18 | sps_cost_func | unsigned int : 1 |
| 0x000 | 19 | me_icc_mode_mad | unsigned int : 1 |
| 0x000 | 22:20 | sps_filter | unsigned int : 3 |
| 0x000 | 25:23 | mc_filter | unsigned int : 3 |
| 0x000 | 27:26 | mbc_ctrl_arbitor | unsigned int : 2 |
| 0x000 | 28 | average_mvhint_enable | unsigned int : 1 |
| 0x000 | 29 | rmvp_source_half_scaled | unsigned int : 1 |
| 0x000 | 31:30 | reserved | unsigned int : 2 |
| 0x004 | - | limit_mv | nvenc_vp8_me_limit_mv_s |
| 0x00c | - | predsrc | nvenc_vp8_me_hint_cfg_s |
| 0x014 | - | l0_hint | nvenc_vp8_me_const_vec_s |
| 0x018 | - | l1_hint | nvenc_vp8_me_const_vec_s |
| 0x01c | - | l0_pred | nvenc_vp8_me_const_vec_s |
| 0x020 | - | shape0 | nvenc_vp8_me_stamp_s |
| 0x02c | - | shape1 | nvenc_vp8_me_stamp_s |
| 0x038 | - | shape2 | nvenc_vp8_me_stamp_s |
| 0x044 | - | shape3 | nvenc_vp8_me_stamp_s |
| 0x050 | - | shape4 | nvenc_vp8_me_stamp_s |
| 0x05c | - | shape5 | nvenc_vp8_me_stamp_s |
| 0x068 | - | shape6 | nvenc_vp8_me_stamp_s |
| 0x074 | - | shape7 | nvenc_vp8_me_stamp_s |
| 0x080 | - | teb_para | nvenc_me_tebif_s |
| 0x084 | - | mbc_mb_size | unsigned char |
| 0x085 | - | tempmv_scale | unsigned char |
| 0x086 | - | reserved1 | unsigned char[2] |

### nvenc_vp8_quant_control_s (struct, 72 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | 15:0 | qpp_run_vector_4x4 | unsigned int : 16 |
| 0x000 | 19:16 | qpp_luma8x8_cost | unsigned int : 4 |
| 0x000 | 23:20 | qpp_luma16x16_cost | unsigned int : 4 |
| 0x000 | 27:24 | qpp_chroma_cost | unsigned int : 4 |
| 0x000 | 29:28 | qpp_mode | unsigned int : 2 |
| 0x000 | 31:30 | reserved | unsigned int : 2 |
| 0x004 | - | dz_4x4_YI | unsigned short[16] |
| 0x024 | - | dz_4x4_YP | unsigned short[16] |
| 0x044 | - | dz_4x4_CI | unsigned short |
| 0x046 | - | dz_4x4_CP | unsigned short |

### nvenc_vp8_pic_control_s (struct, 48 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | - | hist_buf_size | unsigned int |
| 0x004 | - | bitstream_buf_size | unsigned int |
| 0x008 | - | bitstream_start_pos | unsigned int |
| 0x00c | - | bitstream_residual_buf_size | unsigned int |
| 0x010 | - | bitstream_residual_start_pos | unsigned int[8] |

### nvenc_vp8_rc_s (struct, 56 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | - | QP | unsigned char[3] |
| 0x003 | - | minQP | unsigned char[3] |
| 0x006 | - | maxQP | unsigned char[3] |
| 0x009 | - | reserved | unsigned char[3] |
| 0x00c | - | rhopbi | int[3] |
| 0x018 | - | framerate | int |
| 0x01c | - | buffersize | unsigned int |
| 0x020 | - | nal_cpb_size | int |
| 0x024 | - | nal_bitrate | int |
| 0x028 | - | gop_length | int |
| 0x02c | - | Bmin | int |
| 0x030 | - | Ravg | int |
| 0x034 | - | R | int |

### nvenc_vp8_drv_pic_setup_s (struct, 512 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | - | magic | unsigned int |
| 0x004 | - | refpic_cfg | nvenc_vp8_surface_cfg_s |
| 0x020 | - | input_cfg | nvenc_vp8_surface_cfg_s |
| 0x03c | - | outputpic_cfg | nvenc_vp8_surface_cfg_s |
| 0x058 | - | sequence_data | nvenc_vp8_sequence_data_s |
| 0x05c | - | picture_data | nvenc_vp8_picture_data_s |
| 0x078 | - | pic_control | nvenc_vp8_pic_control_s |
| 0x0a8 | - | me_control | nvenc_vp8_me_control_s |
| 0x130 | - | md_control | nvenc_vp8_md_control_s |
| 0x170 | - | quant_control | nvenc_vp8_quant_control_s |
| 0x1b8 | - | rate_control | nvenc_vp8_rc_s |
| 0x1f0 | - | reserved | unsigned char[16] |

### nvenc_h264_coloc_entry_s (struct, 4 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | 13:0 | mvx | unsigned int : 14 |
| 0x000 | 25:14 | mvy | unsigned int : 12 |
| 0x000 | 31:26 | e | unsigned int : 6 |

### nvenc_h264_coloc_mb_s (struct, 64 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | - | coldata | nvenc_h264_coloc_entry_s[16] |

### cea_cand_count_blktype_s (struct, 4 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | 3:0 | cand_cnt_blk_16x16 | unsigned int : 4 |
| 0x000 | 7:4 | cand_cnt_blk_16x8 | unsigned int : 4 |
| 0x000 | 11:8 | cand_cnt_blk_8x16 | unsigned int : 4 |
| 0x000 | 15:12 | cand_cnt_blk_8x8 | unsigned int : 4 |
| 0x000 | 19:16 | cand_cnt_blk_8x4 | unsigned int : 4 |
| 0x000 | 23:20 | cand_cnt_blk_4x8 | unsigned int : 4 |
| 0x000 | 27:24 | cand_cnt_blk_4x4 | unsigned int : 4 |
| 0x000 | 28 | cand_bdirect_spatial_zmv | unsigned int : 1 |
| 0x000 | 29 | cand_bdirect_spatial_nzmv | unsigned int : 1 |
| 0x000 | 30 | cand_bdirect_temporal | unsigned int : 1 |
| 0x000 | 31 | cand_pskip | unsigned int : 1 |

### cea_hints_header_s (struct, 64 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | - | picture_index | unsigned int |
| 0x004 | - | data_start | unsigned int |
| 0x008 | - | cea_lambda | unsigned int |
| 0x00c | - | blk_counts | cea_cand_count_blktype_s[3] |
| 0x018 | - | reserved | int[10] |

### cea_hint_s (struct, 4 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | 11:0 | mvx | int : 12 |
| 0x000 | 21:12 | mvy | int : 10 |
| 0x000 | 26:22 | refidx | int : 5 |
| 0x000 | 27 | dir | int : 1 |
| 0x000 | 29:28 | part_type | int : 2 |
| 0x000 | 30 | last_of_part | int : 1 |
| 0x000 | 31 | last_of_mb | int : 1 |

### av1_hint_data (struct, 6 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | 4:0 | refidx | short : 5 |
| 0x000 | 5 | direction | short : 1 |
| 0x000 | 6 | bi | short : 1 |
| 0x000 | 9:7 | partition_type | short : 3 |
| 0x000 | 12:10 | x8 | short : 3 |
| 0x000 | 13 | last_of_cu | short : 1 |
| 0x000 | 14 | last_of_sb | short : 1 |
| 0x000 | 15 | reserved0 | short : 1 |
| 0x000 | 29:16 | mvx | short : 14 |
| 0x000 | 31:30 | cu_size | short : 2 |
| 0x004 | 11:0 | mvy | short : 12 |
| 0x004 | 14:12 | y8 | short : 3 |
| 0x004 | 15 | reserved1 | short : 1 |

### cea_segment_s (struct, 16 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | - | segID | unsigned int[4] |

### nvenc_pic_stat_s (struct, 128 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | - | picture_index | unsigned int |
| 0x004 | 1:0 | error_status | unsigned int : 2 |
| 0x004 | 31:2 | ucode_error_status | unsigned int : 30 |
| 0x008 | - | total_bit_count | unsigned int |
| 0x00c | - | type1_bit_count | unsigned int |
| 0x010 | - | pic_type | unsigned short |
| 0x012 | - | num_slices | unsigned short |
| 0x014 | - | ave_activity | unsigned short |
| 0x016 | - | avgQP | unsigned short |
| 0x018 | - | cycle_count | unsigned int |
| 0x01c | - | hrdFullness | int |
| 0x020 | - | bitstream_start_pos | unsigned int |
| 0x024 | - | last_valid_byte_offset | unsigned int |
| 0x028 | - | intra_mb_count | unsigned short |
| 0x02a | - | inter_mb_count | unsigned short |
| 0x02c | - | cumulative_intra_cost | unsigned int |
| 0x030 | - | cumulative_inter_cost | unsigned int |
| 0x034 | - | total_intra_cost | unsigned int |
| 0x038 | - | total_inter_cost | unsigned int |
| 0x03c | - | complexity | unsigned int |
| 0x040 | - | average_mvx | short |
| 0x042 | - | average_mvy | short |
| 0x044 | - | actual_min_qp_used | unsigned short |
| 0x046 | - | actual_max_qp_used | unsigned short |
| 0x048 | - | hw_perf_me_sps | unsigned int |
| 0x04c | - | hw_perf_me_fps | unsigned int |
| 0x050 | - | hw_perf_mpec_active_cnt | unsigned int |
| 0x054 | - | hw_perf_mpeb_active_cnt | unsigned int |
| 0x058 | - | total_dist_ssd | unsigned long long int |
| 0x060 | - | total_dist_ssim | unsigned int |
| 0x064 | - | best_satd_l0 | unsigned int |
| 0x068 | - | best_satd_l1 | unsigned int |
| 0x06c | - | reserved | unsigned int[5] |

### nvenc_slice_stat_s (struct, 16 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | - | slice_offset | unsigned int |
| 0x004 | - | slice_size | unsigned int |
| 0x008 | - | slh_bit_count | unsigned int |
| 0x00c | - | reserved | unsigned char[4] |

### nvenc_mpec_stat_s (struct, 64 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | - | intra_res_bit_count | unsigned int |
| 0x004 | - | inter_res_bit_count | unsigned int |
| 0x008 | - | intra_mode_bit_count | unsigned int |
| 0x00c | - | inter_mode_bit_count | unsigned int |
| 0x010 | - | ipcm_bit_count | unsigned int |
| 0x014 | - | type1_bit_count | unsigned int |
| 0x018 | - | total_bit_count | unsigned int |
| 0x01c | - | total_bin_count | unsigned int |
| 0x020 | - | cumulative_intra_cost | unsigned int |
| 0x024 | - | cumulative_inter_cost | unsigned int |
| 0x028 | - | cumulative_ipcm_cost | unsigned int |
| 0x02c | - | cumulative_skip_cost | unsigned int |
| 0x030 | - | intra_mb_count | unsigned short |
| 0x032 | - | inter_mb_count | unsigned short |
| 0x034 | - | skip_mb_count | unsigned short |
| 0x036 | - | ipcm_mb_count | unsigned short |
| 0x038 | - | total_intra_cost | unsigned int |
| 0x03c | - | total_inter_cost | unsigned int |

### nvenc_stats_fifo_s (struct, 8 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | 7:0 | qp_val | unsigned int : 8 |
| 0x000 | 31:8 | total_bit_count | unsigned int : 24 |
| 0x004 | 23:0 | res_cost | unsigned int : 24 |
| 0x004 | 31:24 | flags | unsigned int : 8 |

### nvenc_stat_data_s (struct, 6816184 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | - | pic_stat | nvenc_pic_stat_s |
| 0x080 | - | slice_stat | nvenc_slice_stat_s[65539] |
| 0x1000b0 | - | mpec_stat | nvenc_mpec_stat_s[65539] |
| 0x500170 | - | aq_stats | nvenc_aq_stat_s[65539] |
| 0x6001a0 | - | stats_fifo | nvenc_stats_fifo_s[65539] |

### nvenc_h265_pic_stat_s (struct, 128 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | - | picture_index | unsigned int |
| 0x004 | 1:0 | error_status | unsigned int : 2 |
| 0x004 | 31:2 | ucode_error_status | unsigned int : 30 |
| 0x008 | - | total_bit_count | unsigned int |
| 0x00c | - | type1_bit_count | unsigned int |
| 0x010 | - | pic_type | unsigned short |
| 0x012 | - | num_slices | unsigned short |
| 0x014 | - | ave_activity | unsigned short |
| 0x016 | - | avgQP | unsigned short |
| 0x018 | - | cycle_count | unsigned int |
| 0x01c | - | hrdFullness | int |
| 0x020 | - | bitstream_start_pos | unsigned int |
| 0x024 | - | last_valid_byte_offset | unsigned int |
| 0x028 | - | intra_cu32x32_count | unsigned int |
| 0x02c | - | inter_cu32x32_count | unsigned int |
| 0x030 | - | intra_cu16x16_count | unsigned int |
| 0x034 | - | inter_cu16x16_count | unsigned int |
| 0x038 | - | intra_cu8x8_count | unsigned int |
| 0x03c | - | inter_cu8x8_count | unsigned int |
| 0x040 | - | cumulative_intra_cost | unsigned int |
| 0x044 | - | cumulative_inter_cost | unsigned int |
| 0x048 | - | total_intra_cost | unsigned int |
| 0x04c | - | total_inter_cost | unsigned int |
| 0x050 | - | average_mvx | short |
| 0x052 | - | average_mvy | short |
| 0x054 | - | actual_min_qp_used | unsigned short |
| 0x056 | - | actual_max_qp_used | unsigned short |
| 0x058 | - | hw_perf_me_sps | unsigned int |
| 0x05c | - | hw_perf_me_fps | unsigned int |
| 0x060 | - | hw_perf_mpec_active_cnt | unsigned int |
| 0x064 | - | hw_perf_mpeb_active_cnt | unsigned int |
| 0x068 | - | reserved | unsigned char[24] |

### nvenc_h265_slice_stat_s (struct, 16 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | - | slice_offset | unsigned int |
| 0x004 | - | slice_size | unsigned int |
| 0x008 | - | slh_bit_count | unsigned int |
| 0x00c | - | slice_size_ctbs | unsigned int |

### nvenc_h265_mpec_stat_s (struct, 128 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | - | intra_res_bit_count | unsigned int |
| 0x004 | - | inter_res_bit_count | unsigned int |
| 0x008 | - | intra_mode_bit_count | unsigned int |
| 0x00c | - | inter_mode_bit_count | unsigned int |
| 0x010 | - | ipcm_bit_count | unsigned int |
| 0x014 | - | type1_bit_count | unsigned int |
| 0x018 | - | total_bit_count | unsigned int |
| 0x01c | - | total_bin_count | unsigned int |
| 0x020 | - | cumulative_intra_cost | unsigned int |
| 0x024 | - | cumulative_inter_cost | unsigned int |
| 0x028 | - | cumulative_ipcm_cost | unsigned int |
| 0x02c | - | cumulative_skip_cost | unsigned int |
| 0x030 | - | total_intra_cost | unsigned int |
| 0x034 | - | total_inter_cost | unsigned int |
| 0x038 | - | intra_cu32x32_count | unsigned int |
| 0x03c | - | inter_cu32x32_count | unsigned int |
| 0x040 | - | skip_cu32x32_count | unsigned int |
| 0x044 | - | ipcm_cu32x32_count | unsigned int |
| 0x048 | - | intra_cu16x16_count | unsigned int |
| 0x04c | - | inter_cu16x16_count | unsigned int |
| 0x050 | - | skip_cu16x16_count | unsigned int |
| 0x054 | - | ipcm_cu16x16_count | unsigned int |
| 0x058 | - | intra_cu8x8_count | unsigned int |
| 0x05c | - | inter_cu8x8_count | unsigned int |
| 0x060 | - | skip_cu8x8_count | unsigned int |
| 0x064 | - | ipcm_cu8x8_count | unsigned int |
| 0x068 | - | total_emulated_bit_count | unsigned int |
| 0x06c | - | reserved | unsigned char[20] |

### nvenc_h265_aq_stat_s (struct, 16 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | - | var_min | unsigned int |
| 0x004 | - | var_max | unsigned int |
| 0x008 | - | var_avg | unsigned int |
| 0x00c | - | reserved | unsigned char[4] |

### nvenc_h265_stats_fifo_s (struct, 8 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | 7:0 | qp_val | unsigned int : 8 |
| 0x000 | 31:8 | total_bit_count | unsigned int : 24 |
| 0x004 | 23:0 | res_cost | unsigned int : 24 |
| 0x004 | 31:24 | flags | unsigned int : 8 |

### nvenc_h265_stat_data_s (struct, 11010680 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | - | pic_stat | nvenc_h265_pic_stat_s |
| 0x080 | - | slice_stat | nvenc_h265_slice_stat_s[65539] |
| 0x1000b0 | - | mpec_stat | nvenc_h265_mpec_stat_s[65539] |
| 0x900230 | - | aq_stats | nvenc_h265_aq_stat_s[65539] |
| 0xa00260 | - | stats_fifo | nvenc_h265_stats_fifo_s[65539] |

### nvenc_av1_pic_stat_s (struct, 128 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | - | picture_index | unsigned int |
| 0x004 | 1:0 | error_status | unsigned int : 2 |
| 0x004 | 31:2 | ucode_error_status | unsigned int : 30 |
| 0x008 | - | total_bit_count | unsigned int |
| 0x00c | - | type1_bit_count | unsigned int |
| 0x010 | - | num_tiles | unsigned short |
| 0x012 | - | av1_start_QP | unsigned char |
| 0x013 | - | loop_filter_level | unsigned char |
| 0x014 | 13:0 | pic_type | unsigned int : 14 |
| 0x014 | 15:14 | cdef_damping_minus_3 | unsigned int : 2 |
| 0x014 | 31:16 | avgQP | int : 16 |
| 0x018 | - | cycle_count | unsigned int |
| 0x01c | - | hrdFullness | unsigned int |
| 0x020 | - | bitstream_start_pos | unsigned int |
| 0x024 | - | intra_cu64x64_count | unsigned int |
| 0x028 | - | inter_cu64x64_count | unsigned int |
| 0x02c | - | intra_cu32x32_count | unsigned int |
| 0x030 | - | inter_cu32x32_count | unsigned int |
| 0x034 | - | intra_cu16x16_count | unsigned int |
| 0x038 | - | inter_cu16x16_count | unsigned int |
| 0x03c | - | intra_cu8x8_count | unsigned int |
| 0x040 | - | inter_cu8x8_count | unsigned int |
| 0x044 | - | cumulative_intra_cost | unsigned int |
| 0x048 | - | cumulative_inter_cost | unsigned int |
| 0x04c | - | total_intra_cost | unsigned int |
| 0x050 | - | total_inter_cost | unsigned int |
| 0x054 | - | average_mvx | short |
| 0x056 | - | average_mvy | short |
| 0x058 | - | actual_min_qp_used | short |
| 0x05a | - | actual_max_qp_used | short |
| 0x05c | - | hw_perf_me_sps | unsigned int |
| 0x060 | - | hw_perf_me_fps | unsigned int |
| 0x064 | - | hw_perf_entropy_active_cnt | unsigned int |
| 0x068 | - | hw_perf_rdo_active_cnt | unsigned int |
| 0x06c | - | ave_activity | unsigned short |
| 0x06e | - | reserved | unsigned char[18] |

### nvenc_av1_tile_stat_s (struct, 16 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | - | tile_offset | unsigned int |
| 0x004 | - | tile_size | unsigned int |
| 0x008 | - | tile_bitstream_idx | unsigned short |
| 0x00a | - | tile_idx | unsigned short |
| 0x00c | - | tile_size_sbs | unsigned int |

### nvenc_av1_mpec_stat_s (struct, 128 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | - | res_bit_count | unsigned int |
| 0x004 | - | mode_bit_count | unsigned int |
| 0x008 | - | type1_bit_count | unsigned int |
| 0x00c | - | total_bit_count | unsigned int |
| 0x010 | - | total_bin_count | unsigned int |
| 0x014 | - | cumulative_intra_cost | unsigned int |
| 0x018 | - | cumulative_inter_cost | unsigned int |
| 0x01c | - | total_intra_cost | unsigned int |
| 0x020 | - | total_inter_cost | unsigned int |
| 0x024 | - | intra_cu64x64_count | unsigned int |
| 0x028 | - | inter_cu64x64_count | unsigned int |
| 0x02c | - | intra_cu32x32_count | unsigned int |
| 0x030 | - | inter_cu32x32_count | unsigned int |
| 0x034 | - | intra_cu16x16_count | unsigned int |
| 0x038 | - | inter_cu16x16_count | unsigned int |
| 0x03c | - | intra_cu8x8_count | unsigned int |
| 0x040 | - | inter_cu8x8_count | unsigned int |
| 0x044 | - | total_emulated_bit_count | unsigned int |
| 0x048 | - | reserved | unsigned char[56] |

### nvenc_av1_aq_stat_s (struct, 16 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | - | var_min | unsigned int |
| 0x004 | - | var_max | unsigned int |
| 0x008 | - | var_avg | unsigned int |
| 0x00c | - | reserved | unsigned char[4] |

### nvenc_av1_stats_fifo_s (struct, 8 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | 7:0 | qp_val | unsigned int : 8 |
| 0x000 | 31:8 | total_bit_count | unsigned int : 24 |
| 0x004 | 23:0 | res_cost | unsigned int : 24 |
| 0x004 | 31:24 | flags | unsigned int : 8 |

### nvenc_av1_stat_data_s (struct, 2492544 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | - | pic_stat | nvenc_av1_pic_stat_s |
| 0x080 | - | tile_stat | nvenc_av1_tile_stat_s[128] |
| 0x880 | - | mpec_stat | nvenc_av1_mpec_stat_s[16384] |
| 0x200880 | - | aq_stats | nvenc_av1_aq_stat_s[16384] |
| 0x240880 | - | stats_fifo | nvenc_av1_stats_fifo_s[16384] |

### nvenc_vp8_segment_stat_s (struct, 44 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | - | intra_res_bit_count | unsigned int |
| 0x004 | - | inter_res_bit_count | unsigned int |
| 0x008 | - | intra_mode_bit_count | unsigned int |
| 0x00c | - | inter_mode_bit_count | unsigned int |
| 0x010 | - | total_bit_count | unsigned int |
| 0x014 | - | total_bin_count | unsigned int |
| 0x018 | - | cumulative_intra_cost | unsigned int |
| 0x01c | - | cumulative_inter_cost | unsigned int |
| 0x020 | - | cumulative_skip_cost | unsigned int |
| 0x024 | - | intra_mb_count | unsigned short |
| 0x026 | - | inter_mb_count | unsigned short |
| 0x028 | - | skip_mb_count | unsigned short |
| 0x02a | - | reserved0 | unsigned short |

### nvenc_vp8_stat_data_s (struct, 256 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | - | bitstream_byte_count | unsigned int |
| 0x004 | - | bitstream_res_byte_count | unsigned int[8] |
| 0x024 | - | cycle_count | unsigned int |
| 0x028 | - | picture_index | unsigned int |
| 0x02c | - | error_status | unsigned int |
| 0x030 | - | total_bit_count | unsigned int |
| 0x034 | - | pic_type | unsigned short |
| 0x036 | - | ave_activity | unsigned short |
| 0x038 | - | num_segments | unsigned short |
| 0x03a | - | base_qindex | unsigned short |
| 0x03c | - | segment_stat | nvenc_vp8_segment_stat_s[4] |
| 0x0ec | - | total_intra_cost | unsigned int |
| 0x0f0 | - | total_inter_cost | unsigned int |
| 0x0f4 | - | reserved1 | unsigned int[3] |

### nvenc_vp8_token_data_s (struct, 4928 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | - | coef_token_cnt | unsigned int[3][3][4][8][4] |
| 0x1200 | - | mv_stats | unsigned int[20][4] |

### nvenc_av1_loop_filter_cfg_s (struct, 16 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | - | filter_level | unsigned char[4] |
| 0x004 | - | ref_delta | char[8] |
| 0x00c | 7:0 | mode_delta_0 | int : 8 |
| 0x00c | 15:8 | mode_delta_1 | int : 8 |
| 0x00c | 23:16 | update_ref_delta_flag | unsigned int : 8 |
| 0x00c | 24 | update_mode_delta0 | unsigned int : 1 |
| 0x00c | 25 | update_mode_delta1 | unsigned int : 1 |
| 0x00c | 26 | delta_enabled | unsigned int : 1 |
| 0x00c | 29:27 | sharpness | unsigned int : 3 |
| 0x00c | 31:30 | reserved | unsigned int : 2 |

### nvenc_av1_cdef_cfg_s (struct, 24 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | 1:0 | cdef_damping_minus_3 | unsigned int : 2 |
| 0x000 | 7:2 | y_strength_0 | unsigned int : 6 |
| 0x000 | 13:8 | y_strength_1 | unsigned int : 6 |
| 0x000 | 19:14 | y_strength_2 | unsigned int : 6 |
| 0x000 | 25:20 | y_strength_3 | unsigned int : 6 |
| 0x000 | 31:26 | y_strength_4 | unsigned int : 6 |
| 0x004 | 5:0 | y_strength_5 | unsigned int : 6 |
| 0x004 | 11:6 | y_strength_6 | unsigned int : 6 |
| 0x004 | 17:12 | y_strength_7 | unsigned int : 6 |
| 0x004 | 19:18 | cdef_bits | unsigned int : 2 |
| 0x004 | 25:20 | uv_strength_0 | unsigned int : 6 |
| 0x004 | 31:26 | uv_strength_1 | unsigned int : 6 |
| 0x008 | 5:0 | uv_strength_2 | unsigned int : 6 |
| 0x008 | 11:6 | uv_strength_3 | unsigned int : 6 |
| 0x008 | 17:12 | uv_strength_4 | unsigned int : 6 |
| 0x008 | 23:18 | uv_strength_5 | unsigned int : 6 |
| 0x008 | 29:24 | uv_strength_6 | unsigned int : 6 |
| 0x008 | 31:30 | reserved0 | unsigned int : 2 |
| 0x00c | 5:0 | uv_strength_7 | unsigned int : 6 |
| 0x00c | 8:6 | cdef_y_strength_num_minus_1 | unsigned int : 3 |
| 0x00c | 11:9 | cdef_uv_strength_num_minus_1 | unsigned int : 3 |
| 0x00c | 14:12 | cdef_combined_idx_minus_1 | unsigned int : 3 |
| 0x00c | 31:15 | reserved1 | unsigned int : 17 |
| 0x010 | 23:0 | cdef_combined_luma_idx | unsigned int : 24 |
| 0x010 | 31:24 | reserved2 | unsigned int : 8 |
| 0x014 | 23:0 | cdef_combined_chroma_idx | unsigned int : 24 |
| 0x014 | 31:24 | reserved3 | unsigned int : 8 |

### nvenc_av1_lr_filter_cfg_s (struct, 4 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | 1:0 | y_lr_type | unsigned int : 2 |
| 0x000 | 3:2 | uv_lr_type | unsigned int : 2 |
| 0x000 | 5:4 | y_lr_unit_size | unsigned int : 2 |
| 0x000 | 7:6 | uv_lr_unit_size | unsigned int : 2 |
| 0x000 | 23:8 | lr_codebook_enable | unsigned int : 16 |
| 0x000 | 24 | lr_pe_on_edge_enable | unsigned int : 1 |
| 0x000 | 31:25 | reserved | unsigned int : 7 |

### nvenc_av1_quant_cfg_s (struct, 4 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | - | base_q_idx | unsigned char |
| 0x001 | - | delta_y_dc | char |
| 0x002 | - | delta_uv_dc | char |
| 0x003 | - | delta_uv_ac | char |

### nvenc_av1_surface_cfg_s (struct, 32 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | - | frame_width_minus1 | unsigned short |
| 0x002 | - | frame_height_minus1 | unsigned short |
| 0x004 | - | sfc_pitch | unsigned short |
| 0x006 | - | sfc_pitch_chroma | unsigned short |
| 0x008 | - | sfc_trans_mode | unsigned short |
| 0x00a | - | reserved2 | unsigned short |
| 0x00c | - | luma_top_frm_offset | unsigned int |
| 0x010 | - | luma_bot_offset | unsigned int |
| 0x014 | - | chroma_top_frm_offset | unsigned int |
| 0x018 | - | chroma_bot_offset | unsigned int |
| 0x01c | 6:0 | block_height | unsigned int : 7 |
| 0x01c | 7 | tiled_16x16 | unsigned int : 1 |
| 0x01c | 9:8 | memory_mode | unsigned int : 2 |
| 0x01c | 10 | nv21_enable | unsigned int : 1 |
| 0x01c | 12:11 | input_bl_mode | unsigned int : 2 |
| 0x01c | 13 | src_in_lsb | unsigned int : 1 |
| 0x01c | 31:14 | reserved | unsigned int : 18 |

### nvenc_av1_seq_hdr_data_s (struct, 4 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | 1:0 | min_cu_size | unsigned int : 2 |
| 0x000 | 3:2 | max_cu_size | unsigned int : 2 |
| 0x000 | 5:4 | chroma_format_idc | unsigned int : 2 |
| 0x000 | 6 | monochrome_flag | unsigned int : 1 |
| 0x000 | 10:7 | bit_depth_minus_8 | unsigned int : 4 |
| 0x000 | 14:11 | input_bit_depth_minus8 | unsigned int : 4 |
| 0x000 | 15 | enable_filter_intra | unsigned int : 1 |
| 0x000 | 16 | enable_intra_edge_filter | unsigned int : 1 |
| 0x000 | 17 | enable_interintra_compound | unsigned int : 1 |
| 0x000 | 18 | enable_masked_compound | unsigned int : 1 |
| 0x000 | 19 | enable_dual_filter | unsigned int : 1 |
| 0x000 | 21:20 | force_screen_content_tools | unsigned int : 2 |
| 0x000 | 23:22 | force_integer_mv | unsigned int : 2 |
| 0x000 | 24 | enable_jnt_comp | unsigned int : 1 |
| 0x000 | 25 | enable_ref_frame_mvs | unsigned int : 1 |
| 0x000 | 26 | enable_warped_motion | unsigned int : 1 |
| 0x000 | 27 | enable_superres | unsigned int : 1 |
| 0x000 | 28 | enable_cdef | unsigned int : 1 |
| 0x000 | 29 | enable_restoration | unsigned int : 1 |
| 0x000 | 31:30 | reserved0 | unsigned int : 2 |

### nvenc_av1_frame_hdr_data_s (struct, 64 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | 1:0 | frame_type | unsigned int : 2 |
| 0x000 | 2 | disable_cdf_update | unsigned int : 1 |
| 0x000 | 3 | allow_screen_content_tools | unsigned int : 1 |
| 0x000 | 4 | force_integer_mv | unsigned int : 1 |
| 0x000 | 5 | allow_high_precision_mv | unsigned int : 1 |
| 0x000 | 6 | switchable_motion_mode | unsigned int : 1 |
| 0x000 | 7 | is_filter_switchable | unsigned int : 1 |
| 0x000 | 8 | use_ref_frame_mvs | unsigned int : 1 |
| 0x000 | 9 | frame_end_update_cdf | unsigned int : 1 |
| 0x000 | 12:10 | interp_filter | unsigned int : 3 |
| 0x000 | 13 | delta_q_present_flag | unsigned int : 1 |
| 0x000 | 15:14 | delta_q_res | unsigned int : 2 |
| 0x000 | 16 | allow_intrabc | unsigned int : 1 |
| 0x000 | 17 | delta_lf_present_flag | unsigned int : 1 |
| 0x000 | 19:18 | delta_lf_res | unsigned int : 2 |
| 0x000 | 20 | delta_lf_multi | unsigned int : 1 |
| 0x000 | 21 | using_qmatrix | unsigned int : 1 |
| 0x000 | 23:22 | frame_tx_mode | unsigned int : 2 |
| 0x000 | 25:24 | frame_reference_mode | unsigned int : 2 |
| 0x000 | 26 | skip_mode_flag | unsigned int : 1 |
| 0x000 | 27 | allow_warped_motion | unsigned int : 1 |
| 0x000 | 28 | reduced_tx_set_flag | unsigned int : 1 |
| 0x000 | 29 | coded_lossless | unsigned int : 1 |
| 0x000 | 31:30 | reserved0 | unsigned int : 2 |
| 0x004 | 0 | ssim_rdo_enable | unsigned int : 1 |
| 0x004 | 8:1 | ssim_rdo_alt_frame_scale | unsigned int : 8 |
| 0x004 | 9 | bicompound_enable | unsigned int : 1 |
| 0x004 | 10 | unicompound_enable | unsigned int : 1 |
| 0x004 | 14:11 | mc_hfilter | unsigned int : 4 |
| 0x004 | 18:15 | mc_vfilter | unsigned int : 4 |
| 0x004 | 19 | segmentation_enable | unsigned int : 1 |
| 0x004 | 20 | segmentation_update_map | unsigned int : 1 |
| 0x004 | 21 | segment_temporal_update | unsigned int : 1 |
| 0x004 | 22 | segIdPreSkip | unsigned int : 1 |
| 0x004 | 25:23 | LastActiveSegId | unsigned int : 3 |
| 0x004 | 31:26 | reserved1 | unsigned int : 6 |
| 0x008 | - | ref_frame_sign_bias | unsigned char[8] |
| 0x010 | - | lf_cfg | nvenc_av1_loop_filter_cfg_s |
| 0x020 | - | cdef_cfg | nvenc_av1_cdef_cfg_s |
| 0x038 | - | quant_cfg | nvenc_av1_quant_cfg_s |
| 0x03c | - | lrf_cfg | nvenc_av1_lr_filter_cfg_s |

### nvenc_av1_rc_s (struct, 96 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | - | hrd_type | unsigned char |
| 0x001 | - | QP | unsigned char[3] |
| 0x004 | - | minQP | unsigned char[3] |
| 0x007 | - | maxQP | unsigned char[3] |
| 0x00a | - | maxQPD | char |
| 0x00b | - | baseQPD | char |
| 0x00c | - | rhopbi | unsigned int[3] |
| 0x018 | - | framerate | unsigned int |
| 0x01c | - | buffersize | unsigned int |
| 0x020 | - | nal_cpb_size | unsigned int |
| 0x024 | - | nal_bitrate | unsigned int |
| 0x028 | - | vcl_cpb_size | unsigned int |
| 0x02c | - | vcl_bitrate | unsigned int |
| 0x030 | - | gop_length | unsigned int |
| 0x034 | - | Np | unsigned int |
| 0x038 | - | Bmin | unsigned int |
| 0x03c | - | Ravg | unsigned int |
| 0x040 | - | R | unsigned int |
| 0x044 | - | ab_alpha | unsigned char |
| 0x045 | - | ab_beta | unsigned char |
| 0x046 | - | prev_act | unsigned short |
| 0x048 | - | reserved0 | unsigned char |
| 0x049 | - | single_frame_vbv | unsigned char |
| 0x04a | - | two_pass_rc | unsigned char |
| 0x04b | - | rc_class | unsigned char |
| 0x04c | - | first_pass_source_half_scaled | unsigned char |
| 0x04d | - | i_size_ratio_x | unsigned char |
| 0x04e | - | i_size_ratio_y | unsigned char |
| 0x04f | - | aqMode | unsigned char |
| 0x050 | - | dump_aq_stats | unsigned char |
| 0x051 | - | ext_scene_change_flag | unsigned char |
| 0x052 | - | ext_picture_rc_hints | unsigned char |
| 0x053 | - | session_max_qp | unsigned char |
| 0x054 | - | ext_intra_satd | unsigned int |
| 0x058 | - | reserved2 | unsigned char[8] |

### nvenc_av1_pic_control_s (struct, 112 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | - | l0 | char[4] |
| 0x004 | - | l1 | char[3] |
| 0x007 | - | temp_dist_l0 | char[4] |
| 0x00b | - | temp_dist_l1 | char[3] |
| 0x00e | - | poc_entry_l0 | char[4] |
| 0x012 | - | poc_entry_l1 | char[3] |
| 0x015 | - | reserved0 | char[3] |
| 0x018 | - | max_byte_count_before_resid_zero | unsigned int |
| 0x01c | 0 | mode_decision_only_flag | unsigned int : 1 |
| 0x01c | 1 | cu_early_terminatiom_enable | unsigned int : 1 |
| 0x01c | 2 | pic_output_flag | unsigned int : 1 |
| 0x01c | 3 | input_sub_sampling | unsigned int : 1 |
| 0x01c | 4 | output_sub_sampling | unsigned int : 1 |
| 0x01c | 7:5 | num_ref_idx_l0_active | unsigned int : 3 |
| 0x01c | 10:8 | num_ref_idx_l1_active | unsigned int : 3 |
| 0x01c | 18:11 | tile_idx_start | unsigned int : 8 |
| 0x01c | 26:19 | num_strip_tiles_minus1 | unsigned int : 8 |
| 0x01c | 27 | force_lf_on_flag | unsigned int : 1 |
| 0x01c | 28 | force_lf_off_flag | unsigned int : 1 |
| 0x01c | 29 | vp9_skip_chroma | unsigned int : 1 |
| 0x01c | 31:30 | reserved1 | unsigned int : 2 |
| 0x020 | 1:0 | max_tu_depth_inter | unsigned int : 2 |
| 0x020 | 3:2 | max_tu_depth_intra | unsigned int : 2 |
| 0x020 | 11:4 | num_tiles_minus1 | unsigned int : 8 |
| 0x020 | 12 | enable_source_image_padding | unsigned int : 1 |
| 0x020 | 14:13 | luma_padding_mode | unsigned int : 2 |
| 0x020 | 16:15 | chroma_padding_mode | unsigned int : 2 |
| 0x020 | 31:17 | reserved2 | unsigned int : 15 |
| 0x024 | - | prob_tables_offset | unsigned int |
| 0x028 | - | tile_control_offset | unsigned int |
| 0x02c | - | hist_buf_size | unsigned int |
| 0x030 | - | bitstream_buf_size | unsigned int |
| 0x034 | - | bitstream_start_pos | unsigned int |
| 0x038 | 1:0 | pic_type | unsigned int : 2 |
| 0x038 | 2 | ref_pic_flag | unsigned int : 1 |
| 0x038 | 5:3 | codec | unsigned int : 3 |
| 0x038 | 6 | qpfifo | unsigned int : 1 |
| 0x038 | 14:7 | num_tile_cols | unsigned int : 8 |
| 0x038 | 22:15 | num_tile_rows | unsigned int : 8 |
| 0x038 | 30:23 | ctx_update_tile_id | unsigned int : 8 |
| 0x038 | 31 | stats_fifo_enable | unsigned int : 1 |
| 0x03c | - | mpec_threshold | unsigned int |
| 0x040 | - | tile_stat_offset | unsigned int |
| 0x044 | - | mpec_stat_offset | unsigned int |
| 0x048 | - | aq_stat_offset | unsigned int |
| 0x04c | - | rc_pass2_offset | unsigned int |
| 0x050 | - | act_stat_offset | unsigned int |
| 0x054 | - | external_hint_number | unsigned int |
| 0x058 | - | stripID | unsigned char |
| 0x059 | - | strips_in_frame | unsigned char |
| 0x05a | - | strip_width_in_sbs | unsigned short |
| 0x05c | - | strip_height_in_sbs | unsigned short |
| 0x05e | - | strip_width_offset_in_sbs | unsigned short |
| 0x060 | - | strip_height_offset_in_sbs | unsigned short |
| 0x062 | - | reserved5 | unsigned short |
| 0x064 | - | stats_fifo_offset | unsigned int |
| 0x068 | - | reserved6 | unsigned char[8] |

### nvenc_av1_md_control_s (struct, 160 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | 0 | cu8x8_part_2Nx2N_enable | unsigned int : 1 |
| 0x000 | 1 | cu16x16_part_2Nx2N_enable | unsigned int : 1 |
| 0x000 | 2 | cu16x16_part_2NxN_enable | unsigned int : 1 |
| 0x000 | 3 | cu16x16_part_Nx2N_enable | unsigned int : 1 |
| 0x000 | 4 | cu32x32_part_2Nx2N_enable | unsigned int : 1 |
| 0x000 | 5 | cu32x32_part_2NxN_enable | unsigned int : 1 |
| 0x000 | 6 | cu32x32_part_Nx2N_enable | unsigned int : 1 |
| 0x000 | 7 | cu64x64_part_2Nx2N_enable | unsigned int : 1 |
| 0x000 | 8 | cu64x64_part_2NxN_enable | unsigned int : 1 |
| 0x000 | 9 | cu64x64_part_Nx2N_enable | unsigned int : 1 |
| 0x000 | 10 | tusize_4x4_enable | unsigned int : 1 |
| 0x000 | 11 | tusize_8x8_enable | unsigned int : 1 |
| 0x000 | 12 | tusize_16x16_enable | unsigned int : 1 |
| 0x000 | 13 | tusize_32x32_enable | unsigned int : 1 |
| 0x000 | 14 | tusize_64x64_enable | unsigned int : 1 |
| 0x000 | 15 | intra_tusize_decision | unsigned int : 1 |
| 0x000 | 16 | pskip_enable | unsigned int : 1 |
| 0x000 | 17 | tu_search_basedon_pusize | unsigned int : 1 |
| 0x000 | 18 | multiply_bias_with_lambda | unsigned int : 1 |
| 0x000 | 19 | skip_evaluate_enable_cu8 | unsigned int : 1 |
| 0x000 | 20 | skip_evaluate_enable_cu16 | unsigned int : 1 |
| 0x000 | 21 | skip_evaluate_enable_cu32 | unsigned int : 1 |
| 0x000 | 22 | skip_evaluate_enable_cu64 | unsigned int : 1 |
| 0x000 | 25:23 | inter_rdo_cnt_8x8 | unsigned int : 3 |
| 0x000 | 28:26 | inter_rdo_cnt_16x16 | unsigned int : 3 |
| 0x000 | 31:29 | inter_rdo_cnt_32x32 | unsigned int : 3 |
| 0x004 | 2:0 | inter_rdo_cnt_64x64 | unsigned int : 3 |
| 0x004 | 5:3 | intra_rdo_cnt_4x4 | unsigned int : 3 |
| 0x004 | 8:6 | intra_rdo_cnt_8x8 | unsigned int : 3 |
| 0x004 | 11:9 | intra_rdo_cnt_8x4 | unsigned int : 3 |
| 0x004 | 14:12 | intra_rdo_cnt_4x8 | unsigned int : 3 |
| 0x004 | 17:15 | intra_rdo_cnt_16x16 | unsigned int : 3 |
| 0x004 | 20:18 | intra_rdo_cnt_16x8 | unsigned int : 3 |
| 0x004 | 23:21 | intra_rdo_cnt_8x16 | unsigned int : 3 |
| 0x004 | 26:24 | intra_rdo_cnt_32x32 | unsigned int : 3 |
| 0x004 | 29:27 | intra_rdo_cnt_32x16 | unsigned int : 3 |
| 0x004 | 30 | luma_all_zero_check | unsigned int : 1 |
| 0x004 | 31 | chroma_all_zero_check | unsigned int : 1 |
| 0x008 | 2:0 | intra_rdo_cnt_16x32 | unsigned int : 3 |
| 0x008 | 5:3 | intra_rdo_cnt_64x64 | unsigned int : 3 |
| 0x008 | 8:6 | intra_rdo_cnt_64x32 | unsigned int : 3 |
| 0x008 | 11:9 | intra_rdo_cnt_32x64 | unsigned int : 3 |
| 0x008 | 18:12 | num_1div8_lambda_ssd | unsigned int : 7 |
| 0x008 | 19 | mv_cost_enable | unsigned int : 1 |
| 0x008 | 31:20 | reserved0 | unsigned int : 12 |
| 0x00c | - | intra_luma_dir_delta_64x64_enable_0 | unsigned int |
| 0x010 | - | intra_luma_dir_delta_64x64_enable_1 | unsigned int |
| 0x014 | - | intra_luma_dir_delta_64x32_enable_0 | unsigned int |
| 0x018 | - | intra_luma_dir_delta_64x32_enable_1 | unsigned int |
| 0x01c | - | intra_luma_dir_delta_32x32_enable_0 | unsigned int |
| 0x020 | - | intra_luma_dir_delta_32x32_enable_1 | unsigned int |
| 0x024 | - | intra_luma_dir_delta_32x16_enable_0 | unsigned int |
| 0x028 | - | intra_luma_dir_delta_32x16_enable_1 | unsigned int |
| 0x02c | - | intra_luma_dir_delta_16x16_enable_0 | unsigned int |
| 0x030 | - | intra_luma_dir_delta_16x16_enable_1 | unsigned int |
| 0x034 | - | intra_luma_dir_delta_16x8_enable_0 | unsigned int |
| 0x038 | - | intra_luma_dir_delta_16x8_enable_1 | unsigned int |
| 0x03c | - | intra_luma_dir_delta_8x8_enable_0 | unsigned int |
| 0x040 | - | intra_luma_dir_delta_8x8_enable_1 | unsigned int |
| 0x044 | - | intra_luma_base_mode_4x4_enable | unsigned short |
| 0x046 | - | intra_luma_base_mode_8x8_enable | unsigned short |
| 0x048 | - | intra_luma_base_mode_16x16_enable | unsigned short |
| 0x04a | - | intra_luma_base_mode_32x32_enable | unsigned short |
| 0x04c | - | intra_luma_base_mode_64x64_enable | unsigned short |
| 0x04e | - | bias_intra_over_inter | short |
| 0x050 | - | mv_cost_bias | unsigned short |
| 0x052 | - | bias_tu_4x4 | short |
| 0x054 | - | bias_tu_8x8 | short |
| 0x056 | - | bias_tu_16x16 | short |
| 0x058 | - | bias_tu_32x32 | short |
| 0x05a | - | bias_tu_64x64 | short |
| 0x05c | - | bias_tu_8x4 | short |
| 0x05e | - | bias_tu_4x8 | short |
| 0x060 | - | bias_tu_16x8 | short |
| 0x062 | - | bias_tu_8x16 | short |
| 0x064 | - | bias_tu_32x16 | short |
| 0x066 | - | bias_tu_16x32 | short |
| 0x068 | - | bias_skip | short |
| 0x06a | - | bias_inter_64x64 | short |
| 0x06c | - | bias_inter_64x32 | short |
| 0x06e | - | bias_inter_32x64 | short |
| 0x070 | - | bias_inter_32x32 | short |
| 0x072 | - | bias_inter_32x16 | short |
| 0x074 | - | bias_inter_16x32 | short |
| 0x076 | - | bias_inter_16x16 | short |
| 0x078 | - | bias_inter_16x8 | short |
| 0x07a | - | bias_inter_8x16 | short |
| 0x07c | - | bias_inter_8x8 | short |
| 0x07e | - | bias_intra_64x64 | short |
| 0x080 | - | bias_intra_64x32 | short |
| 0x082 | - | bias_intra_32x64 | short |
| 0x084 | - | bias_intra_32x32 | short |
| 0x086 | - | bias_intra_32x16 | short |
| 0x088 | - | bias_intra_16x32 | short |
| 0x08a | - | bias_intra_16x16 | short |
| 0x08c | - | bias_intra_16x8 | short |
| 0x08e | - | bias_intra_8x16 | short |
| 0x090 | - | bias_intra_8x8 | short |
| 0x092 | - | bias_intra_8x4 | short |
| 0x094 | - | bias_intra_4x8 | short |
| 0x096 | - | bias_intra_4x4 | short |
| 0x098 | - | tx_type_search_mask | unsigned short[2] |
| 0x09c | 7:0 | zbin_factor_lt_148 | unsigned int : 8 |
| 0x09c | 15:8 | zbin_factor_gt_148 | unsigned int : 8 |
| 0x09c | 23:16 | round_factor_eq_0 | unsigned int : 8 |
| 0x09c | 31:24 | round_factor_ne_0 | unsigned int : 8 |

### nvenc_av1_drv_pic_setup_s (struct, 768 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | - | magic | unsigned int |
| 0x004 | - | refpic_cfg | nvenc_av1_surface_cfg_s |
| 0x024 | - | input_cfg | nvenc_av1_surface_cfg_s |
| 0x044 | - | outputpic_cfg | nvenc_av1_surface_cfg_s |
| 0x064 | - | seqhdr_data | nvenc_av1_seq_hdr_data_s |
| 0x068 | - | framehdr_data | nvenc_av1_frame_hdr_data_s |
| 0x0a8 | - | rate_control | nvenc_av1_rc_s |
| 0x108 | - | pic_control | nvenc_av1_pic_control_s |
| 0x178 | - | half_scaled_outputpic_cfg | nvenc_av1_surface_cfg_s |
| 0x198 | - | md_control | nvenc_av1_md_control_s |
| 0x238 | - | me_control | nvenc_me_control_s |
| 0x2f8 | - | gpTimer_timeout_val | unsigned int |
| 0x2fc | - | reserved0 | unsigned char[4] |

### nvenc_av1_tile_control_s (struct, 32 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | 15:0 | tile_top_sbx | unsigned int : 16 |
| 0x000 | 31:16 | tile_top_sby | unsigned int : 16 |
| 0x004 | 15:0 | tile_bot_sbx | unsigned int : 16 |
| 0x004 | 31:16 | tile_bot_sby | unsigned int : 16 |
| 0x008 | 7:0 | qp_tile_min | unsigned int : 8 |
| 0x008 | 15:8 | qp_tile_max | unsigned int : 8 |
| 0x008 | 23:16 | qp_avr | unsigned int : 8 |
| 0x008 | 25:24 | tile_type | unsigned int : 2 |
| 0x008 | 26 | force_intra | unsigned int : 1 |
| 0x008 | 27 | tile_end_update_cdf | unsigned int : 1 |
| 0x008 | 28 | limit_tile_top_boundary | unsigned int : 1 |
| 0x008 | 29 | limit_tile_bot_boundary | unsigned int : 1 |
| 0x008 | 30 | limit_tile_left_boundary | unsigned int : 1 |
| 0x008 | 31 | limit_tile_right_boundary | unsigned int : 1 |
| 0x00c | 7:0 | tile_idx | unsigned int : 8 |
| 0x00c | 8 | disable_tile_top_filters | unsigned int : 1 |
| 0x00c | 9 | disable_tile_bottom_filters | unsigned int : 1 |
| 0x00c | 10 | disable_next_tile_top_filters | unsigned int : 1 |
| 0x00c | 11 | disable_next_tile_bottom_filters | unsigned int : 1 |
| 0x00c | 31:12 | reserved0 | unsigned int : 20 |
| 0x010 | 15:0 | next_tile_top_sbx | unsigned int : 16 |
| 0x010 | 31:16 | next_tile_top_sby | unsigned int : 16 |
| 0x014 | 15:0 | next_tile_bot_sbx | unsigned int : 16 |
| 0x014 | 31:16 | next_tile_bot_sby | unsigned int : 16 |
| 0x018 | - | intra_refresh_cnt | unsigned short |
| 0x01a | - | intra_refresh_offs | unsigned short |
| 0x01c | - | reserved2 | unsigned char[4] |

### nvenc_av1_quant_control_s (struct, 16 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | - | qpp_run_vector_4x4 | unsigned short |
| 0x002 | - | qpp_run_vector_8x8 | unsigned short[3] |
| 0x008 | 7:0 | qpp_luma8x8_cost | unsigned int : 8 |
| 0x008 | 15:8 | qpp_luma16x16_cost | unsigned int : 8 |
| 0x008 | 23:16 | qpp_chroma_cost | unsigned int : 8 |
| 0x008 | 25:24 | qpp_mode | unsigned int : 2 |
| 0x008 | 31:26 | reserved0 | unsigned int : 6 |
| 0x00c | - | reserved1 | unsigned int |

### nvenc_debug_status_s (struct, 2304 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | 0 | dbg_crc_enable | unsigned int : 1 |
| 0x000 | 1 | dbg_crc_init_enable | unsigned int : 1 |
| 0x000 | 2 | dbg_crc_comp_enable | unsigned int : 1 |
| 0x000 | 3 | dbg_crc_addr_comp | unsigned int : 1 |
| 0x000 | 4 | dbg_crc_mem_wr_dis | unsigned int : 1 |
| 0x000 | 31:5 | reserved0 | unsigned int : 27 |
| 0x004 | - | dbg_crc_partb_golden | unsigned int[32] |
| 0x084 | - | dbg_crc_partf_golden | unsigned int[32] |
| 0x104 | - | dbg_crc_partg_golden | unsigned int[32] |
| 0x184 | - | dbg_crc_parth_golden | unsigned int[32] |
| 0x204 | - | dbg_crc_parti_golden | unsigned int[32] |
| 0x284 | - | dbg_crc_partj_golden | unsigned int[32] |
| 0x304 | - | dbg_crc_partk_golden | unsigned int[32] |
| 0x384 | - | dbg_crc_partl_golden | unsigned int[35] |
| 0x410 | - | dbg_crc_comp_partb | unsigned int |
| 0x414 | - | dbg_crc_comp_partf | unsigned int |
| 0x418 | - | dbg_crc_comp_partg | unsigned int |
| 0x41c | - | dbg_crc_comp_parth | unsigned int |
| 0x420 | - | dbg_crc_comp_parti | unsigned int |
| 0x424 | - | dbg_crc_comp_partj | unsigned int |
| 0x428 | - | dbg_crc_comp_partk | unsigned int |
| 0x42c | - | dbg_crc_comp_partl | unsigned int[2] |
| 0x434 | - | dbg_crc_partb_crc | unsigned int[32] |
| 0x4b4 | - | dbg_crc_partf_crc | unsigned int[32] |
| 0x534 | - | dbg_crc_partg_crc | unsigned int[32] |
| 0x5b4 | - | dbg_crc_parth_crc | unsigned int[32] |
| 0x634 | - | dbg_crc_parti_crc | unsigned int[32] |
| 0x6b4 | - | dbg_crc_partj_crc | unsigned int[32] |
| 0x734 | - | dbg_crc_partk_crc | unsigned int[32] |
| 0x7b4 | - | dbg_crc_partl_crc | unsigned int[35] |
| 0x840 | - | lambda_ssd | unsigned int |
| 0x844 | - | lambda_satd | unsigned int |
| 0x848 | - | lambda_ld | unsigned int |
| 0x84c | - | reserved1 | unsigned char[180] |

### nvenc_persistent_state_s (struct, 256 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | - | nal_cpb_fullness | int |
| 0x004 | - | vcl_cpb_fullness | int |
| 0x008 | - | Wpbi | int[3] |
| 0x014 | - | Whist | int[3][3] |
| 0x038 | - | np | int |
| 0x03c | - | nb | int |
| 0x040 | - | t | int |
| 0x044 | - | Rmean | int |
| 0x048 | - | Bavg | int |
| 0x04c | - | average_mvx | short |
| 0x04e | - | average_mvy | short |
| 0x050 | - | prevQS | int |
| 0x054 | - | prevQP | short |
| 0x056 | - | fwdQP | short |
| 0x058 | - | refQPcol | unsigned char[48] |
| 0x088 | - | Rcol | unsigned char[48] |
| 0x0b8 | - | ref1QP | unsigned char[48] |
| 0x0e8 | - | ext_intra_satd_Hist | unsigned int[2] |
| 0x0f0 | - | ext_scd_Hist | unsigned char |
| 0x0f1 | - | scene_change | unsigned char |
| 0x0f2 | - | qpp_modifier | unsigned char |
| 0x0f3 | - | Ksatd | unsigned char |
| 0x0f4 | - | Werr | signed char |
| 0x0f5 | - | WerrI | signed char |
| 0x0f6 | - | avgBf | unsigned char |
| 0x0f7 | - | reserved | unsigned char |
| 0x0f8 | - | printf_offset | unsigned int |
| 0x0fc | - | reserved2 | unsigned char[4] |

### nvenc_vp8_prob_state_s (struct, 1600 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | - | coef_probs | unsigned char[4][8][3][16] |
| 0x600 | - | ymode_prob | unsigned char[4] |
| 0x604 | - | uvmode_prob | unsigned char[3] |
| 0x607 | - | reserved0 | unsigned char |
| 0x608 | - | mv_context | unsigned char[2][19] |
| 0x62e | - | reserved1 | unsigned char[18] |

### nvenc_rc_pic_stat_s (struct, 256 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | - | intra_mb_count | unsigned int |
| 0x004 | - | inter_mb_count | unsigned int |
| 0x008 | - | cumulative_intra_cost | unsigned int |
| 0x00c | - | cumulative_inter_cost | unsigned int |
| 0x010 | - | total_bit_count | unsigned int |
| 0x014 | - | avgQP | unsigned int |
| 0x018 | - | complexity | unsigned int |
| 0x01c | - | strip_complexity | unsigned int |
| 0x020 | - | strip_intra_mb_count | unsigned int |
| 0x024 | - | reserved | unsigned char[220] |

### nvenc_mbrow_stat_s (struct, 16 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | 11:0 | mbrow_intra_mb_count | unsigned int : 12 |
| 0x000 | 23:12 | mbrow_inter_mb_count | unsigned int : 12 |
| 0x000 | 31:24 | mbrow_avgQP | unsigned int : 8 |
| 0x004 | - | mbrow_cumulative_intra_cost | unsigned int |
| 0x008 | - | mbrow_cumulative_inter_cost | unsigned int |
| 0x00c | - | mbrow_bits_per_row | unsigned int |

### nvenc_act_stat_s (struct, 4096 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | - | act_qp_buf | signed char[4096] |

### nvenc_generic_map_s (struct, 4 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | - | run | unsigned short |
| 0x002 | - | level | unsigned short |

### hdcp_encrypt_param_s (struct, 56 bytes)

| Offset | Bits | Field | Type |
|---|---|---|---|
| 0x000 | - | sessionId | unsigned int |
| 0x004 | - | noOfInputBlocks | unsigned int |
| 0x008 | - | streamId | unsigned int |
| 0x00c | - | encOffset | unsigned int |
| 0x010 | - | streamCtr | unsigned int |
| 0x014 | - | crcOffset | unsigned int |
| 0x018 | - | inputCtr | unsigned long long |
| 0x020 | - | pesPriv | unsigned long long[2] |
| 0x030 | - | retCode | unsigned int |
| 0x034 | - | reserved2 | unsigned char[4] |

### enum ERROR_CODES

| Name | Value |
|---|---|
| E_NONE | 0 |
| E_GPTMR_TIMEOUT | 1 |
| E_MAGIC_NUMBER_MISMATCH | 2 |
| E_PICSETUP_OFFSET | 3 |
| E_ENC_STATUS_OUTPUT_OFFSET | 4 |
| E_OUTPUT_BITSTREAM_OFFSET | 5 |
| E_INSUFFICIENT_WRDMA_BUF | 6 |
| E_MDP_ERROR | 7 |
| E_RDO_ERROR | 8 |
| E_ME_PROGRAMMING | 9 |
| E_ME_HW | 10 |
| E_TFBIF_TIMEOUT | 11 |
| E_SKIP_ENCODING | 12 |
| E_INPUT_BITSTREAM_OFFSET | 13 |
| E_INPUT_HISTORY_OFFSET | 14 |
| E_MEPRED_OFFSET | 15 |
| E_EXTHINT_OFFSET | 16 |
| E_REFPIC_OFFSET | 17 |
| E_QPMAP_OFFSET | 18 |
| E_COLLOC_OFFSET | 19 |
| E_PROB_OFFSET | 20 |
| E_ENTROPY_OFFSET | 21 |
| E_FILTER_OFFSET | 22 |
| E_SSIM_RDO_OFFSET | 23 |
| E_RC_ERROR | 24 |
| E_SMALLE_BS_OVERFLOW | 25 |
| E_SMALLE_METHODSERROR | 26 |
| E_ENTROPY_ERR | 27 |
| E_RECON_OVERFLOW | 28 |
| TOTAL_ERR_CODES | 29 |
