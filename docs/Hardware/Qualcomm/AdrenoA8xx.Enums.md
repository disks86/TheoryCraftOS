# Adreno A8xx: enumerations

Generated from the Mesa register database (Mesa commit 3a97c266): every enumeration used by an A8xx register or
descriptor field, plus the packet-opcode, event and A8xx-only enumerations, with values filtered to those valid
on A8XX. Companion of [AdrenoA8xx.md](AdrenoA8xx.md). Values are given as written in the database (decimal or hex).
The A8xx performance-counter countables are in [AdrenoA8xx.PerfCounters.md](AdrenoA8xx.PerfCounters.md).

## a3xx_color_swap

| Value | Name | Value | Name | Value | Name |
|---|---|---|---|---|---|
| 0 | WZYX | 1 | WXYZ | 2 | ZYXW |
| 3 | XYZW |  |  |  |  |

## a3xx_msaa_samples

| Value | Name | Value | Name | Value | Name |
|---|---|---|---|---|---|
| 0 | MSAA_ONE | 1 | MSAA_TWO | 2 | MSAA_FOUR |
| 3 | MSAA_EIGHT |  |  |  |  |

## a3xx_rb_blend_opcode

| Value | Name | Value | Name | Value | Name |
|---|---|---|---|---|---|
| 0 | BLEND_DST_PLUS_SRC | 1 | BLEND_SRC_MINUS_DST | 2 | BLEND_DST_MINUS_SRC |
| 3 | BLEND_MIN_DST_SRC | 4 | BLEND_MAX_DST_SRC |  |  |

## a3xx_rop_code

| Value | Name | Value | Name | Value | Name |
|---|---|---|---|---|---|
| 0 | ROP_CLEAR | 1 | ROP_NOR | 2 | ROP_AND_INVERTED |
| 3 | ROP_COPY_INVERTED | 4 | ROP_AND_REVERSE | 5 | ROP_INVERT |
| 6 | ROP_XOR | 7 | ROP_NAND | 8 | ROP_AND |
| 9 | ROP_EQUIV | 10 | ROP_NOOP | 11 | ROP_OR_INVERTED |
| 12 | ROP_COPY | 13 | ROP_OR_REVERSE | 14 | ROP_OR |
| 15 | ROP_SET |  |  |  |  |

## a3xx_threadmode

| Value | Name | Value | Name | Value | Name |
|---|---|---|---|---|---|
| 0 | MULTI | 1 | SINGLE |  |  |

## a4xx_index_size

| Value | Name | Value | Name | Value | Name |
|---|---|---|---|---|---|
| 0 | INDEX4_SIZE_8_BIT | 1 | INDEX4_SIZE_16_BIT | 2 | INDEX4_SIZE_32_BIT |

## a5xx_line_mode

| Value | Name | Value | Name | Value | Name |
|---|---|---|---|---|---|
| 0x0 | BRESENHAM | 0x1 | RECTANGULAR |  |  |

## a6xx_a2d_pixel_op

| Value | Name | Value | Name | Value | Name |
|---|---|---|---|---|---|
| 0 | PIXEL_OP_DISABLED | 1 | PIXEL_OP_BLENDING | 3 | PIXEL_OP_ROP |

## a6xx_bindless_descriptor_size

| Value | Name | Value | Name | Value | Name |
|---|---|---|---|---|---|
| 1 | BINDLESS_DESCRIPTOR_16B | 3 | BINDLESS_DESCRIPTOR_64B |  |  |

## a6xx_blit_event_type

| Value | Name | Value | Name | Value | Name |
|---|---|---|---|---|---|
| 0x0 | BLIT_EVENT_STORE | 0x1 | BLIT_EVENT_STORE_AND_CLEAR | 0x2 | BLIT_EVENT_CLEAR |
| 0x3 | BLIT_EVENT_LOAD |  |  |  |  |

## a6xx_ccu_cache_size

| Value | Name | Value | Name | Value | Name |
|---|---|---|---|---|---|
| 0x0 | CCU_CACHE_SIZE_FULL | 0x1 | CCU_CACHE_SIZE_HALF | 0x2 | CCU_CACHE_SIZE_QUARTER |
| 0x3 | CCU_CACHE_SIZE_EIGHTH | 0x3 | CCU_CACHE_SIZE_THREE_QUARTER |  |  |

## a6xx_const_ram_mode

| Value | Name | Value | Name | Value | Name |
|---|---|---|---|---|---|
| 0x0 | CONSTLEN_128 | 0x1 | CONSTLEN_192 | 0x2 | CONSTLEN_256 |
| 0x3 | CONSTLEN_512 |  |  |  |  |

## a6xx_coord_round

| Value | Name | Value | Name | Value | Name |
|---|---|---|---|---|---|
| 0 | COORD_TRUNCATE | 1 | COORD_ROUND_NEAREST_EVEN | 2 | ROUND_FLOAT_TO_INT |

## a6xx_depth_format

| Value | Name | Value | Name | Value | Name |
|---|---|---|---|---|---|
| 0 | DEPTH6_NONE | 1 | DEPTH6_16 | 2 | DEPTH6_24_8 |
| 4 | DEPTH6_32 |  |  |  |  |

## a6xx_fast_border_color

| Value | Name | Value | Name | Value | Name |
|---|---|---|---|---|---|
| 0 | A6XX_BORDER_COLOR_0_0_0_0 | 1 | A6XX_BORDER_COLOR_0_0_0_1 | 2 | A6XX_BORDER_COLOR_1_1_1_0 |
| 3 | A6XX_BORDER_COLOR_1_1_1_1 |  |  |  |  |

## a6xx_format

| Value | Name | Value | Name | Value | Name |
|---|---|---|---|---|---|
| 0x02 | FMT6_A8_UNORM | 0x03 | FMT6_8_UNORM | 0x04 | FMT6_8_SNORM |
| 0x05 | FMT6_8_UINT | 0x06 | FMT6_8_SINT | 0x08 | FMT6_4_4_4_4_UNORM |
| 0x0a | FMT6_5_5_5_1_UNORM | 0x0c | FMT6_1_5_5_5_UNORM | 0x0e | FMT6_5_6_5_UNORM |
| 0x0f | FMT6_8_8_UNORM | 0x10 | FMT6_8_8_SNORM | 0x11 | FMT6_8_8_UINT |
| 0x12 | FMT6_8_8_SINT | 0x13 | FMT6_L8_A8_UNORM | 0x15 | FMT6_16_UNORM |
| 0x16 | FMT6_16_SNORM | 0x17 | FMT6_16_FLOAT | 0x18 | FMT6_16_UINT |
| 0x19 | FMT6_16_SINT | 0x21 | FMT6_8_8_8_UNORM | 0x22 | FMT6_8_8_8_SNORM |
| 0x23 | FMT6_8_8_8_UINT | 0x24 | FMT6_8_8_8_SINT | 0x30 | FMT6_8_8_8_8_UNORM |
| 0x31 | FMT6_8_8_8_X8_UNORM | 0x32 | FMT6_8_8_8_8_SNORM | 0x33 | FMT6_8_8_8_8_UINT |
| 0x34 | FMT6_8_8_8_8_SINT | 0x35 | FMT6_9_9_9_E5_FLOAT | 0x36 | FMT6_10_10_10_2_UNORM |
| 0x37 | FMT6_10_10_10_2_UNORM_DEST | 0x39 | FMT6_10_10_10_2_SNORM | 0x3a | FMT6_10_10_10_2_UINT |
| 0x3b | FMT6_10_10_10_2_SINT | 0x42 | FMT6_11_11_10_FLOAT | 0x43 | FMT6_16_16_UNORM |
| 0x44 | FMT6_16_16_SNORM | 0x45 | FMT6_16_16_FLOAT | 0x46 | FMT6_16_16_UINT |
| 0x47 | FMT6_16_16_SINT | 0x48 | FMT6_32_UNORM | 0x49 | FMT6_32_SNORM |
| 0x4a | FMT6_32_FLOAT | 0x4b | FMT6_32_UINT | 0x4c | FMT6_32_SINT |
| 0x4d | FMT6_32_FIXED | 0x58 | FMT6_16_16_16_UNORM | 0x59 | FMT6_16_16_16_SNORM |
| 0x5a | FMT6_16_16_16_FLOAT | 0x5b | FMT6_16_16_16_UINT | 0x5c | FMT6_16_16_16_SINT |
| 0x60 | FMT6_16_16_16_16_UNORM | 0x61 | FMT6_16_16_16_16_SNORM | 0x62 | FMT6_16_16_16_16_FLOAT |
| 0x63 | FMT6_16_16_16_16_UINT | 0x64 | FMT6_16_16_16_16_SINT | 0x65 | FMT6_32_32_UNORM |
| 0x66 | FMT6_32_32_SNORM | 0x67 | FMT6_32_32_FLOAT | 0x68 | FMT6_32_32_UINT |
| 0x69 | FMT6_32_32_SINT | 0x6a | FMT6_32_32_FIXED | 0x70 | FMT6_32_32_32_UNORM |
| 0x71 | FMT6_32_32_32_SNORM | 0x72 | FMT6_32_32_32_UINT | 0x73 | FMT6_32_32_32_SINT |
| 0x74 | FMT6_32_32_32_FLOAT | 0x75 | FMT6_32_32_32_FIXED | 0x80 | FMT6_32_32_32_32_UNORM |
| 0x81 | FMT6_32_32_32_32_SNORM | 0x82 | FMT6_32_32_32_32_FLOAT | 0x83 | FMT6_32_32_32_32_UINT |
| 0x84 | FMT6_32_32_32_32_SINT | 0x85 | FMT6_32_32_32_32_FIXED | 0x8c | FMT6_G8R8B8R8_422_UNORM |
| 0x8d | FMT6_R8G8R8B8_422_UNORM | 0x8e | FMT6_R8_G8B8_2PLANE_420_UNORM | 0x8f | FMT6_NV21 |
| 0x90 | FMT6_R8_G8_B8_3PLANE_420_UNORM | 0x91 | FMT6_Z24_UNORM_S8_UINT_AS_R8G8B8A8 | 0x94 | FMT6_NV12_Y |
| 0x95 | FMT6_NV12_UV | 0x96 | FMT6_NV12_VU | 0x97 | FMT6_NV12_4R |
| 0x98 | FMT6_NV12_4R_Y | 0x99 | FMT6_NV12_4R_UV | 0x9a | FMT6_P010 |
| 0x9b | FMT6_P010_Y | 0x9c | FMT6_P010_UV | 0x9d | FMT6_TP10 |
| 0x9e | FMT6_TP10_Y | 0x9f | FMT6_TP10_UV | 0xa0 | FMT6_Z24_UNORM_S8_UINT |
| 0xab | FMT6_ETC2_RG11_UNORM | 0xac | FMT6_ETC2_RG11_SNORM | 0xad | FMT6_ETC2_R11_UNORM |
| 0xae | FMT6_ETC2_R11_SNORM | 0xaf | FMT6_ETC1 | 0xb0 | FMT6_ETC2_RGB8 |
| 0xb1 | FMT6_ETC2_RGBA8 | 0xb2 | FMT6_ETC2_RGB8A1 | 0xb3 | FMT6_DXT1 |
| 0xb4 | FMT6_DXT3 | 0xb5 | FMT6_DXT5 | 0xb6 | FMT6_RGTC1_UNORM |
| 0xb7 | FMT6_RGTC1_UNORM_FAST | 0xb8 | FMT6_RGTC1_SNORM | 0xb9 | FMT6_RGTC1_SNORM_FAST |
| 0xba | FMT6_RGTC2_UNORM | 0xbb | FMT6_RGTC2_UNORM_FAST | 0xbc | FMT6_RGTC2_SNORM |
| 0xbd | FMT6_RGTC2_SNORM_FAST | 0xbe | FMT6_BPTC_UFLOAT | 0xbf | FMT6_BPTC_FLOAT |
| 0xc0 | FMT6_BPTC | 0xc1 | FMT6_ASTC_4x4 | 0xc2 | FMT6_ASTC_5x4 |
| 0xc3 | FMT6_ASTC_5x5 | 0xc4 | FMT6_ASTC_6x5 | 0xc5 | FMT6_ASTC_6x6 |
| 0xc6 | FMT6_ASTC_8x5 | 0xc7 | FMT6_ASTC_8x6 | 0xc8 | FMT6_ASTC_8x8 |
| 0xc9 | FMT6_ASTC_10x5 | 0xca | FMT6_ASTC_10x6 | 0xcb | FMT6_ASTC_10x8 |
| 0xcc | FMT6_ASTC_10x10 | 0xcd | FMT6_ASTC_12x10 | 0xce | FMT6_ASTC_12x12 |
| 0xea | FMT6_Z24_UINT_S8_UINT | 0xff | FMT6_NONE |  |  |

## a6xx_fragcoord_sample_mode

| Value | Name | Value | Name | Value | Name |
|---|---|---|---|---|---|
| 0 | FRAGCOORD_CENTER | 3 | FRAGCOORD_SAMPLE |  |  |

## a6xx_fsr_combiner

| Value | Name | Value | Name | Value | Name |
|---|---|---|---|---|---|
| 0 | FSR_COMBINER_OP_KEEP | 1 | FSR_COMBINER_OP_REPLACE | 2 | FSR_COMBINER_OP_MIN |
| 3 | FSR_COMBINER_OP_MAX | 4 | FSR_COMBINER_OP_MUL |  |  |

## a6xx_fsr_combiner_clamp_mode

| Value | Name | Value | Name | Value | Name |
|---|---|---|---|---|---|
| 0 | FSR_COMBINER_CLAMP_4x4 | 1 | FSR_COMBINER_CLAMP_2x2 | 2 | FSR_COMBINER_CLAMP_16_SAMP |

## a6xx_isam_mode

| Value | Name | Value | Name | Value | Name |
|---|---|---|---|---|---|
| 0x1 | ISAMMODE_CL | 0x2 | ISAMMODE_GL |  |  |

## a6xx_lrz_dir_status

| Value | Name | Value | Name | Value | Name |
|---|---|---|---|---|---|
| 0x1 | LRZ_DIR_LE | 0x2 | LRZ_DIR_GE | 0x3 | LRZ_DIR_INVALID |

## a6xx_lrz_feedback_mask

| Value | Name | Value | Name | Value | Name |
|---|---|---|---|---|---|
| 0x0 | LRZ_FEEDBACK_NONE | 0x1 | LRZ_FEEDBACK_EARLY_Z | 0x2 | LRZ_FEEDBACK_EARLY_Z_LATE_Z |
| 0x3 | LRZ_FEEDBACK_EARLY_Z_OR_EARLY_Z_LATE_Z | 0x4 | LRZ_FEEDBACK_LATE_Z |  |  |

## a6xx_nearest_mode

| Value | Name | Value | Name | Value | Name |
|---|---|---|---|---|---|
| 0 | ROUND_CLAMP_TRUNCATE | 1 | CLAMP_ROUND_TRUNCATE |  |  |

## a6xx_patch_type

| Value | Name | Value | Name | Value | Name |
|---|---|---|---|---|---|
| 0 | TESS_QUADS | 1 | TESS_TRIANGLES | 2 | TESS_ISOLINES |

## a6xx_polygon_mode

| Value | Name | Value | Name | Value | Name |
|---|---|---|---|---|---|
| 1 | POLYMODE6_POINTS | 2 | POLYMODE6_LINES | 3 | POLYMODE6_TRIANGLES |

## a6xx_raster_direction

| Value | Name | Value | Name | Value | Name |
|---|---|---|---|---|---|
| 0x0 | LR_TB | 0x1 | RL_TB | 0x2 | LR_BT |
| 0x3 | RB_BT |  |  |  |  |

## a6xx_raster_mode

| Value | Name | Value | Name | Value | Name |
|---|---|---|---|---|---|
| 0x0 | TYPE_TILED | 0x1 | TYPE_WRITER |  |  |

## a6xx_reduction_mode

| Value | Name | Value | Name | Value | Name |
|---|---|---|---|---|---|
| 0 | A6XX_REDUCTION_MODE_AVERAGE | 1 | A6XX_REDUCTION_MODE_MIN | 2 | A6XX_REDUCTION_MODE_MAX |

## a6xx_render_mode

| Value | Name | Value | Name | Value | Name |
|---|---|---|---|---|---|
| 0x0 | RENDERING_PASS | 0x1 | BINNING_PASS |  |  |

## a6xx_rotation

| Value | Name | Value | Name | Value | Name |
|---|---|---|---|---|---|
| 0x0 | ROTATE_0 | 0x1 | ROTATE_90 | 0x2 | ROTATE_180 |
| 0x3 | ROTATE_270 | 0x4 | ROTATE_HFLIP | 0x5 | ROTATE_VFLIP |

## a6xx_sequenced_thread_dist

| Value | Name | Value | Name | Value | Name |
|---|---|---|---|---|---|
| 0x0 | DIST_SCREEN_COORD | 0x1 | DIST_ALL_TO_RB0 |  |  |

## a6xx_single_prim_mode

| Value | Name | Value | Name | Value | Name |
|---|---|---|---|---|---|
| 0x0 | NO_FLUSH | 0x1 | FLUSH_PER_OVERLAP_AND_OVERWRITE | 0x3 | FLUSH_PER_OVERLAP |

## a6xx_tess_output

| Value | Name | Value | Name | Value | Name |
|---|---|---|---|---|---|
| 0x0 | TESS_POINTS | 0x1 | TESS_LINES | 0x2 | TESS_CW_TRIS |
| 0x3 | TESS_CCW_TRIS |  |  |  |  |

## a6xx_tess_spacing

| Value | Name | Value | Name | Value | Name |
|---|---|---|---|---|---|
| 0x0 | TESS_EQUAL | 0x2 | TESS_FRACTIONAL_ODD | 0x3 | TESS_FRACTIONAL_EVEN |

## a6xx_tex_aniso

| Value | Name | Value | Name | Value | Name |
|---|---|---|---|---|---|
| 0 | A6XX_TEX_ANISO_1 | 1 | A6XX_TEX_ANISO_2 | 2 | A6XX_TEX_ANISO_4 |
| 3 | A6XX_TEX_ANISO_8 | 4 | A6XX_TEX_ANISO_16 |  |  |

## a6xx_tex_clamp

| Value | Name | Value | Name | Value | Name |
|---|---|---|---|---|---|
| 0 | A6XX_TEX_REPEAT | 1 | A6XX_TEX_CLAMP_TO_EDGE | 2 | A6XX_TEX_MIRROR_REPEAT |
| 3 | A6XX_TEX_CLAMP_TO_BORDER | 4 | A6XX_TEX_MIRROR_CLAMP |  |  |

## a6xx_tex_filter

| Value | Name | Value | Name | Value | Name |
|---|---|---|---|---|---|
| 0 | A6XX_TEX_NEAREST | 1 | A6XX_TEX_LINEAR | 2 | A6XX_TEX_ANISO |
| 3 | A6XX_TEX_CUBIC |  |  |  |  |

## a6xx_tex_prefetch_cmd

| Value | Name | Value | Name | Value | Name |
|---|---|---|---|---|---|
| 0x0 | TEX_PREFETCH_UNK0 | 0x1 | TEX_PREFETCH_SAM | 0x2 | TEX_PREFETCH_GATHER4R |
| 0x3 | TEX_PREFETCH_GATHER4G | 0x4 | TEX_PREFETCH_GATHER4B | 0x5 | TEX_PREFETCH_GATHER4A |
| 0x6 | TEX_PREFETCH_UNK6 | 0x7 | TEX_PREFETCH_UNK7 |  |  |

## a6xx_tex_type

| Value | Name | Value | Name | Value | Name |
|---|---|---|---|---|---|
| 0 | A6XX_TEX_1D | 1 | A6XX_TEX_2D | 2 | A6XX_TEX_CUBE |
| 3 | A6XX_TEX_3D | 4 | A6XX_TEX_BUFFER | 5 | A6XX_TEX_IMG_BUFFER |

## a6xx_threadsize

| Value | Name | Value | Name | Value | Name |
|---|---|---|---|---|---|
| 0 | THREAD64 | 1 | THREAD128 |  |  |

## a6xx_tile_mode

| Value | Name | Value | Name | Value | Name |
|---|---|---|---|---|---|
| 0 | TILE6_LINEAR | 2 | TILE6_2 | 3 | TILE6_3 |

## a6xx_ztest_mode

| Value | Name | Value | Name | Value | Name |
|---|---|---|---|---|---|
| 0x0 | A6XX_EARLY_Z | 0x1 | A6XX_LATE_Z | 0x2 | A6XX_EARLY_Z_LATE_Z |
| 0x3 | A6XX_INVALID_ZTEST |  |  |  |  |

## a7xx_blit_clear_mode

| Value | Name | Value | Name | Value | Name |
|---|---|---|---|---|---|
| 0x0 | CLEAR_MODE_SYSMEM | 0x1 | CLEAR_MODE_GMEM |  |  |

## a7xx_concurrent_resolve_mode

| Value | Name | Value | Name | Value | Name |
|---|---|---|---|---|---|
| 0x0 | CONCURRENT_RESOLVE_MODE_DISABLED | 0x1 | CONCURRENT_RESOLVE_MODE_1 | 0x2 | CONCURRENT_RESOLVE_MODE_2 |

## a7xx_concurrent_unresolve_mode

| Value | Name | Value | Name | Value | Name |
|---|---|---|---|---|---|
| 0x0 | CONCURRENT_UNRESOLVE_MODE_DISABLED | 0x1 | CONCURRENT_UNRESOLVE_MODE_PARTIAL | 0x3 | CONCURRENT_UNRESOLVE_MODE_FULL |

## a7xx_state_location

| Value | Name | Value | Name | Value | Name |
|---|---|---|---|---|---|
| 0 | A7XX_HLSQ_STATE | 1 | A7XX_HLSQ_DP | 2 | A7XX_SP_TOP |
| 3 | A7XX_USPTP | 4 | A7XX_HLSQ_DP_STR |  |  |

## a7xx_statetype_id

| Value | Name | Value | Name | Value | Name |
|---|---|---|---|---|---|
| 0 | A7XX_TP0_NCTX_REG | 1 | A7XX_TP0_CTX0_3D_CVS_REG | 2 | A7XX_TP0_CTX0_3D_CPS_REG |
| 3 | A7XX_TP0_CTX1_3D_CVS_REG | 4 | A7XX_TP0_CTX1_3D_CPS_REG | 5 | A7XX_TP0_CTX2_3D_CPS_REG |
| 6 | A7XX_TP0_CTX3_3D_CPS_REG | 9 | A7XX_TP0_TMO_DATA | 10 | A7XX_TP0_SMO_DATA |
| 11 | A7XX_TP0_MIPMAP_BASE_DATA | 32 | A7XX_SP_NCTX_REG | 33 | A7XX_SP_CTX0_3D_CVS_REG |
| 34 | A7XX_SP_CTX0_3D_CPS_REG | 35 | A7XX_SP_CTX1_3D_CVS_REG | 36 | A7XX_SP_CTX1_3D_CPS_REG |
| 37 | A7XX_SP_CTX2_3D_CPS_REG | 38 | A7XX_SP_CTX3_3D_CPS_REG | 39 | A7XX_SP_INST_DATA |
| 40 | A7XX_SP_INST_DATA_1 | 41 | A7XX_SP_LB_0_DATA | 42 | A7XX_SP_LB_1_DATA |
| 43 | A7XX_SP_LB_2_DATA | 44 | A7XX_SP_LB_3_DATA | 45 | A7XX_SP_LB_4_DATA |
| 46 | A7XX_SP_LB_5_DATA | 47 | A7XX_SP_LB_6_DATA | 48 | A7XX_SP_LB_7_DATA |
| 49 | A7XX_SP_CB_RAM | 50 | A7XX_SP_LB_13_DATA | 51 | A7XX_SP_LB_14_DATA |
| 52 | A7XX_SP_INST_TAG | 53 | A7XX_SP_INST_DATA_2 | 54 | A7XX_SP_TMO_TAG |
| 55 | A7XX_SP_SMO_TAG | 56 | A7XX_SP_STATE_DATA | 57 | A7XX_SP_HWAVE_RAM |
| 58 | A7XX_SP_L0_INST_BUF | 59 | A7XX_SP_LB_8_DATA | 60 | A7XX_SP_LB_9_DATA |
| 61 | A7XX_SP_LB_10_DATA | 62 | A7XX_SP_LB_11_DATA | 63 | A7XX_SP_LB_12_DATA |
| 64 | A7XX_HLSQ_DATAPATH_DSTR_META | 67 | A7XX_HLSQ_L2STC_TAG_RAM | 68 | A7XX_HLSQ_L2STC_INFO_CMD |
| 69 | A7XX_HLSQ_CVS_BE_CTXT_BUF_RAM_TAG | 70 | A7XX_HLSQ_CPS_BE_CTXT_BUF_RAM_TAG | 71 | A7XX_HLSQ_GFX_CVS_BE_CTXT_BUF_RAM |
| 72 | A7XX_HLSQ_GFX_CPS_BE_CTXT_BUF_RAM | 73 | A7XX_HLSQ_CHUNK_CVS_RAM | 74 | A7XX_HLSQ_CHUNK_CPS_RAM |
| 75 | A7XX_HLSQ_CHUNK_CVS_RAM_TAG | 76 | A7XX_HLSQ_CHUNK_CPS_RAM_TAG | 77 | A7XX_HLSQ_ICB_CVS_CB_BASE_TAG |
| 78 | A7XX_HLSQ_ICB_CPS_CB_BASE_TAG | 79 | A7XX_HLSQ_CVS_MISC_RAM | 80 | A7XX_HLSQ_CPS_MISC_RAM |
| 81 | A7XX_HLSQ_CPS_MISC_RAM_1 | 82 | A7XX_HLSQ_INST_RAM | 83 | A7XX_HLSQ_GFX_CVS_CONST_RAM |
| 84 | A7XX_HLSQ_GFX_CPS_CONST_RAM | 85 | A7XX_HLSQ_CVS_MISC_RAM_TAG | 86 | A7XX_HLSQ_CPS_MISC_RAM_TAG |
| 87 | A7XX_HLSQ_INST_RAM_TAG | 88 | A7XX_HLSQ_GFX_CVS_CONST_RAM_TAG | 89 | A7XX_HLSQ_GFX_CPS_CONST_RAM_TAG |
| 90 | A7XX_HLSQ_GFX_LOCAL_MISC_RAM | 91 | A7XX_HLSQ_GFX_LOCAL_MISC_RAM_TAG | 92 | A7XX_HLSQ_INST_RAM_1 |
| 93 | A7XX_HLSQ_STPROC_META | 94 | A7XX_HLSQ_BV_BE_META | 95 | A7XX_HLSQ_INST_RAM_2 |
| 96 | A7XX_HLSQ_DATAPATH_META | 97 | A7XX_HLSQ_FRONTEND_META | 98 | A7XX_HLSQ_INDIRECT_META |
| 99 | A7XX_HLSQ_BACKEND_META |  |  |  |  |

## a7xx_workitem_rast_order

| Value | Name | Value | Name | Value | Name |
|---|---|---|---|---|---|
| 0x0 | WORKITEMRASTORDER_LINEAR | 0x1 | WORKITEMRASTORDER_TILED |  |  |

## a8xx_cluster

| Value | Name | Value | Name | Value | Name |
|---|---|---|---|---|---|
| 0 | A8XX_CLUSTER_NONE | 1 | A8XX_CLUSTER_FE_US | 2 | A8XX_CLUSTER_FE_S |
| 3 | A8XX_CLUSTER_SP_VS | 4 | A8XX_CLUSTER_VPC_VS | 5 | A8XX_CLUSTER_VPC_US |
| 6 | A8XX_CLUSTER_GRAS | 7 | A8XX_CLUSTER_SP_PS | 8 | A8XX_CLUSTER_VPC_PS |
| 9 | A8XX_CLUSTER_PS |  |  |  |  |

## a8xx_debugbus_id

| Value | Name | Value | Name | Value | Name |
|---|---|---|---|---|---|
| 1 | A8XX_DEBUGBUS_GBIF_CX_GC_US_I_0 | 2 | A8XX_DEBUGBUS_GMU_CX_GC_US_I_0 | 3 | A8XX_DEBUGBUS_CX_GC_US_I_0 |
| 8 | A8XX_DEBUGBUS_GBIF_GX_GC_US_I_0 | 9 | A8XX_DEBUGBUS_GMU_GX_GC_US_I_0 | 10 | A8XX_DEBUGBUS_DBGC_GC_US_I_0 |
| 11 | A8XX_DEBUGBUS_RBBM_GC_US_I_0 | 12 | A8XX_DEBUGBUS_LARC_GC_US_I_0 | 13 | A8XX_DEBUGBUS_COM_GC_US_I_0 |
| 14 | A8XX_DEBUGBUS_HLSQ_GC_US_I_0 | 15 | A8XX_DEBUGBUS_CGC_GC_US_I_0 | 20 | A8XX_DEBUGBUS_VSC_GC_US_I_0_0 |
| 21 | A8XX_DEBUGBUS_VSC_GC_US_I_0_1 | 24 | A8XX_DEBUGBUS_UFC_GC_US_I_0 | 25 | A8XX_DEBUGBUS_UFC_GC_US_I_1 |
| 40 | A8XX_DEBUGBUS_CP_GC_US_I_0_0 | 41 | A8XX_DEBUGBUS_CP_GC_US_I_0_1 | 42 | A8XX_DEBUGBUS_CP_GC_US_I_0_2 |
| 56 | A8XX_DEBUGBUS_PC_BR_US_I_0 | 57 | A8XX_DEBUGBUS_PC_BV_US_I_0 | 58 | A8XX_DEBUGBUS_GPC_BR_US_I_0 |
| 59 | A8XX_DEBUGBUS_GPC_BV_US_I_0 | 60 | A8XX_DEBUGBUS_VPC_BR_US_I_0 | 61 | A8XX_DEBUGBUS_VPC_BV_US_I_0 |
| 80 | A8XX_DEBUGBUS_UCHE_WRAPPER_GC_US_I_0 | 81 | A8XX_DEBUGBUS_UCHE_GC_US_I_0 | 82 | A8XX_DEBUGBUS_UCHE_GC_US_I_1 |
| 83 | A8XX_DEBUGBUS_UCHE_GC_US_I_0_1 | 84 | A8XX_DEBUGBUS_UCHE_GC_US_I_1_1 | 128 | A8XX_DEBUGBUS_CP_GC_S_0_I_0 |
| 129 | A8XX_DEBUGBUS_PC_BR_S_0_I_0 | 130 | A8XX_DEBUGBUS_PC_BV_S_0_I_0 | 131 | A8XX_DEBUGBUS_TESS_GC_S_0_I_0 |
| 132 | A8XX_DEBUGBUS_TSEFE_GC_S_0_I_0 | 133 | A8XX_DEBUGBUS_TSEBE_GC_S_0_I_0 | 134 | A8XX_DEBUGBUS_RAS_GC_S_0_I_0 |
| 135 | A8XX_DEBUGBUS_LRZ_BR_S_0_I_0 | 136 | A8XX_DEBUGBUS_LRZ_BV_S_0_I_0 | 137 | A8XX_DEBUGBUS_VFDP_GC_S_0_I_0 |
| 138 | A8XX_DEBUGBUS_GPC_BR_S_0_I_0 | 139 | A8XX_DEBUGBUS_GPC_BV_S_0_I_0 | 140 | A8XX_DEBUGBUS_VPCFE_BR_S_0_I_0 |
| 141 | A8XX_DEBUGBUS_VPCFE_BV_S_0_I_0 | 142 | A8XX_DEBUGBUS_VPCBE_BR_S_0_I_0 | 143 | A8XX_DEBUGBUS_VPCBE_BV_S_0_I_0 |
| 144 | A8XX_DEBUGBUS_CCHE_GC_S_0_I_0 | 145 | A8XX_DEBUGBUS_DBGC_GC_S_0_I_0 | 146 | A8XX_DEBUGBUS_LARC_GC_S_0_I_0 |
| 147 | A8XX_DEBUGBUS_RBBM_GC_S_0_I_0 | 148 | A8XX_DEBUGBUS_CCRE_GC_S_0_I_0 | 149 | A8XX_DEBUGBUS_CGC_GC_S_0_I_0 |
| 150 | A8XX_DEBUGBUS_GMU_GC_S_0_I_0 | 151 | A8XX_DEBUGBUS_SLICE_GC_S_0_I_0 | 152 | A8XX_DEBUGBUS_HLSQ_SPTP_STAR_GC_S_0_I_0 |
| 160 | A8XX_DEBUGBUS_USP_GC_S_0_I_0 | 161 | A8XX_DEBUGBUS_USP_GC_S_0_I_1 | 166 | A8XX_DEBUGBUS_USPTP_GC_S_0_I_0 |
| 167 | A8XX_DEBUGBUS_USPTP_GC_S_0_I_1 | 168 | A8XX_DEBUGBUS_USPTP_GC_S_0_I_2 | 169 | A8XX_DEBUGBUS_USPTP_GC_S_0_I_3 |
| 178 | A8XX_DEBUGBUS_TP_GC_S_0_I_0 | 179 | A8XX_DEBUGBUS_TP_GC_S_0_I_1 | 180 | A8XX_DEBUGBUS_TP_GC_S_0_I_2 |
| 181 | A8XX_DEBUGBUS_TP_GC_S_0_I_3 | 190 | A8XX_DEBUGBUS_RB_GC_S_0_I_0 | 191 | A8XX_DEBUGBUS_RB_GC_S_0_I_1 |
| 196 | A8XX_DEBUGBUS_CCU_GC_S_0_I_0 | 197 | A8XX_DEBUGBUS_CCU_GC_S_0_I_1 | 202 | A8XX_DEBUGBUS_HLSQ_GC_S_0_I_0 |
| 203 | A8XX_DEBUGBUS_HLSQ_GC_S_0_I_1 | 208 | A8XX_DEBUGBUS_VFD_GC_S_0_I_0 | 209 | A8XX_DEBUGBUS_VFD_GC_S_0_I_1 |
| 256 | A8XX_DEBUGBUS_CP_GC_S_1_I_0 | 257 | A8XX_DEBUGBUS_PC_BR_S_1_I_0 | 258 | A8XX_DEBUGBUS_PC_BV_S_1_I_0 |
| 259 | A8XX_DEBUGBUS_TESS_GC_S_1_I_0 | 260 | A8XX_DEBUGBUS_TSEFE_GC_S_1_I_0 | 261 | A8XX_DEBUGBUS_TSEBE_GC_S_1_I_0 |
| 262 | A8XX_DEBUGBUS_RAS_GC_S_1_I_0 | 263 | A8XX_DEBUGBUS_LRZ_BR_S_1_I_0 | 264 | A8XX_DEBUGBUS_LRZ_BV_S_1_I_0 |
| 265 | A8XX_DEBUGBUS_VFDP_GC_S_1_I_0 | 266 | A8XX_DEBUGBUS_GPC_BR_S_1_I_0 | 267 | A8XX_DEBUGBUS_GPC_BV_S_1_I_0 |
| 268 | A8XX_DEBUGBUS_VPCFE_BR_S_1_I_0 | 269 | A8XX_DEBUGBUS_VPCFE_BV_S_1_I_0 | 270 | A8XX_DEBUGBUS_VPCBE_BR_S_1_I_0 |
| 271 | A8XX_DEBUGBUS_VPCBE_BV_S_1_I_0 | 272 | A8XX_DEBUGBUS_CCHE_GC_S_1_I_0 | 273 | A8XX_DEBUGBUS_DBGC_GC_S_1_I_0 |
| 274 | A8XX_DEBUGBUS_LARC_GC_S_1_I_0 | 275 | A8XX_DEBUGBUS_RBBM_GC_S_1_I_0 | 276 | A8XX_DEBUGBUS_CCRE_GC_S_1_I_0 |
| 277 | A8XX_DEBUGBUS_CGC_GC_S_1_I_0 | 278 | A8XX_DEBUGBUS_GMU_GC_S_1_I_0 | 279 | A8XX_DEBUGBUS_SLICE_GC_S_1_I_0 |
| 280 | A8XX_DEBUGBUS_HLSQ_SPTP_STAR_GC_S_1_I_0 | 288 | A8XX_DEBUGBUS_USP_GC_S_1_I_0 | 289 | A8XX_DEBUGBUS_USP_GC_S_1_I_1 |
| 294 | A8XX_DEBUGBUS_USPTP_GC_S_1_I_0 | 295 | A8XX_DEBUGBUS_USPTP_GC_S_1_I_1 | 296 | A8XX_DEBUGBUS_USPTP_GC_S_1_I_2 |
| 297 | A8XX_DEBUGBUS_USPTP_GC_S_1_I_3 | 306 | A8XX_DEBUGBUS_TP_GC_S_1_I_0 | 307 | A8XX_DEBUGBUS_TP_GC_S_1_I_1 |
| 308 | A8XX_DEBUGBUS_TP_GC_S_1_I_2 | 309 | A8XX_DEBUGBUS_TP_GC_S_1_I_3 | 318 | A8XX_DEBUGBUS_RB_GC_S_1_I_0 |
| 319 | A8XX_DEBUGBUS_RB_GC_S_1_I_1 | 324 | A8XX_DEBUGBUS_CCU_GC_S_1_I_0 | 325 | A8XX_DEBUGBUS_CCU_GC_S_1_I_1 |
| 330 | A8XX_DEBUGBUS_HLSQ_GC_S_1_I_0 | 331 | A8XX_DEBUGBUS_HLSQ_GC_S_1_I_1 | 336 | A8XX_DEBUGBUS_VFD_GC_S_1_I_0 |
| 337 | A8XX_DEBUGBUS_VFD_GC_S_1_I_1 | 384 | A8XX_DEBUGBUS_CP_GC_S_2_I_0 | 385 | A8XX_DEBUGBUS_PC_BR_S_2_I_0 |
| 386 | A8XX_DEBUGBUS_PC_BV_S_2_I_0 | 387 | A8XX_DEBUGBUS_TESS_GC_S_2_I_0 | 388 | A8XX_DEBUGBUS_TSEFE_GC_S_2_I_0 |
| 389 | A8XX_DEBUGBUS_TSEBE_GC_S_2_I_0 | 390 | A8XX_DEBUGBUS_RAS_GC_S_2_I_0 | 391 | A8XX_DEBUGBUS_LRZ_BR_S_2_I_0 |
| 392 | A8XX_DEBUGBUS_LRZ_BV_S_2_I_0 | 393 | A8XX_DEBUGBUS_VFDP_GC_S_2_I_0 | 394 | A8XX_DEBUGBUS_GPC_BR_S_2_I_0 |
| 395 | A8XX_DEBUGBUS_GPC_BV_S_2_I_0 | 396 | A8XX_DEBUGBUS_VPCFE_BR_S_2_I_0 | 397 | A8XX_DEBUGBUS_VPCFE_BV_S_2_I_0 |
| 398 | A8XX_DEBUGBUS_VPCBE_BR_S_2_I_0 | 399 | A8XX_DEBUGBUS_VPCBE_BV_S_2_I_0 | 400 | A8XX_DEBUGBUS_CCHE_GC_S_2_I_0 |
| 401 | A8XX_DEBUGBUS_DBGC_GC_S_2_I_0 | 402 | A8XX_DEBUGBUS_LARC_GC_S_2_I_0 | 403 | A8XX_DEBUGBUS_RBBM_GC_S_2_I_0 |
| 404 | A8XX_DEBUGBUS_CCRE_GC_S_2_I_0 | 405 | A8XX_DEBUGBUS_CGC_GC_S_2_I_0 | 406 | A8XX_DEBUGBUS_GMU_GC_S_2_I_0 |
| 407 | A8XX_DEBUGBUS_SLICE_GC_S_2_I_0 | 408 | A8XX_DEBUGBUS_HLSQ_SPTP_STAR_GC_S_2_I_0 | 416 | A8XX_DEBUGBUS_USP_GC_S_2_I_0 |
| 417 | A8XX_DEBUGBUS_USP_GC_S_2_I_1 | 422 | A8XX_DEBUGBUS_USPTP_GC_S_2_I_0 | 423 | A8XX_DEBUGBUS_USPTP_GC_S_2_I_1 |
| 424 | A8XX_DEBUGBUS_USPTP_GC_S_2_I_2 | 425 | A8XX_DEBUGBUS_USPTP_GC_S_2_I_3 | 434 | A8XX_DEBUGBUS_TP_GC_S_2_I_0 |
| 435 | A8XX_DEBUGBUS_TP_GC_S_2_I_1 | 436 | A8XX_DEBUGBUS_TP_GC_S_2_I_2 | 437 | A8XX_DEBUGBUS_TP_GC_S_2_I_3 |
| 446 | A8XX_DEBUGBUS_RB_GC_S_2_I_0 | 447 | A8XX_DEBUGBUS_RB_GC_S_2_I_1 | 452 | A8XX_DEBUGBUS_CCU_GC_S_2_I_0 |
| 453 | A8XX_DEBUGBUS_CCU_GC_S_2_I_1 | 458 | A8XX_DEBUGBUS_HLSQ_GC_S_2_I_0 | 459 | A8XX_DEBUGBUS_HLSQ_GC_S_2_I_1 |
| 464 | A8XX_DEBUGBUS_VFD_GC_S_2_I_0 | 465 | A8XX_DEBUGBUS_VFD_GC_S_2_I_1 |  |  |

## a8xx_mesh_prim_type

| Value | Name | Value | Name | Value | Name |
|---|---|---|---|---|---|
| 0 | MESH_PT_TRILIST | 1 | MESH_PT_LINELIST | 2 | MESH_PT_POINTLIST |

## a8xx_state_location

| Value | Name | Value | Name | Value | Name |
|---|---|---|---|---|---|
| 0 | A8XX_HLSQ_STATE | 1 | A8XX_HLSQ_DP | 2 | A8XX_SP_TOP |
| 3 | A8XX_USPTP | 4 | A8XX_HLSQ_DP_STR |  |  |

## a8xx_statetype_id

| Value | Name | Value | Name | Value | Name |
|---|---|---|---|---|---|
| 0 | A8XX_TP0_NCTX_REG | 1 | A8XX_TP0_CTX0_3D_CVS_REG | 2 | A8XX_TP0_CTX0_3D_CPS_REG |
| 3 | A8XX_TP0_CTX1_3D_CVS_REG | 4 | A8XX_TP0_CTX1_3D_CPS_REG | 5 | A8XX_TP0_CTX2_3D_CPS_REG |
| 6 | A8XX_TP0_CTX3_3D_CPS_REG | 9 | A8XX_TP0_TMO_DATA | 10 | A8XX_TP0_SMO_DATA |
| 11 | A8XX_TP0_MIPMAP_BASE_DATA | 12 | A8XX_TP_3D_CVS_REG | 13 | A8XX_TP_3D_CPS_REG |
| 16 | A8XX_SP_3D_CVS_REG | 17 | A8XX_SP_3D_CPS_REG | 22 | A8XX_SP_LB_DATA_RAM |
| 23 | A8XX_SP_INST_DATA_RAM | 24 | A8XX_SP_STH | 25 | A8XX_SP_EVQ |
| 26 | A8XX_SP_CONSMNG | 30 | A8XX_HLSQ_INST_DATA_RAM | 31 | A8XX_SP_INST_DATA_3 |
| 32 | A8XX_SP_NCTX_REG | 33 | A8XX_SP_CTX0_3D_CVS_REG | 34 | A8XX_SP_CTX0_3D_CPS_REG |
| 35 | A8XX_SP_CTX1_3D_CVS_REG | 36 | A8XX_SP_CTX1_3D_CPS_REG | 37 | A8XX_SP_CTX2_3D_CPS_REG |
| 38 | A8XX_SP_CTX3_3D_CPS_REG | 39 | A8XX_SP_INST_DATA | 40 | A8XX_SP_INST_DATA_1 |
| 41 | A8XX_SP_LB_0_DATA | 42 | A8XX_SP_LB_1_DATA | 43 | A8XX_SP_LB_2_DATA |
| 44 | A8XX_SP_LB_3_DATA | 45 | A8XX_SP_LB_4_DATA | 46 | A8XX_SP_LB_5_DATA |
| 47 | A8XX_SP_LB_6_DATA | 48 | A8XX_SP_LB_7_DATA | 49 | A8XX_SP_CB_RAM |
| 50 | A8XX_SP_LB_13_DATA | 51 | A8XX_SP_LB_14_DATA | 52 | A8XX_SP_INST_TAG |
| 53 | A8XX_SP_INST_DATA_2 | 54 | A8XX_SP_TMO_TAG | 55 | A8XX_SP_SMO_TAG |
| 56 | A8XX_SP_STATE_DATA | 57 | A8XX_SP_HWAVE_RAM | 58 | A8XX_SP_L0_INST_BUF |
| 59 | A8XX_SP_LB_8_DATA | 60 | A8XX_SP_LB_9_DATA | 61 | A8XX_SP_LB_10_DATA |
| 62 | A8XX_SP_LB_11_DATA | 63 | A8XX_SP_LB_12_DATA | 64 | A8XX_HLSQ_DATAPATH_DSTR_META |
| 65 | A8XX_HLSQ_DESC_REMAP_META | 66 | A8XX_HLSQ_SLICE_TOP_META | 67 | A8XX_HLSQ_L2STC_TAG_RAM |
| 68 | A8XX_HLSQ_L2STC_INFO_CMD | 69 | A8XX_HLSQ_CVS_BE_CTXT_BUF_RAM_TAG | 70 | A8XX_HLSQ_CPS_BE_CTXT_BUF_RAM_TAG |
| 71 | A8XX_HLSQ_GFX_CVS_BE_CTXT_BUF_RAM | 72 | A8XX_HLSQ_GFX_CPS_BE_CTXT_BUF_RAM | 73 | A8XX_HLSQ_CHUNK_CVS_RAM |
| 74 | A8XX_HLSQ_CHUNK_CPS_RAM | 75 | A8XX_HLSQ_CHUNK_CVS_RAM_TAG | 76 | A8XX_HLSQ_CHUNK_CPS_RAM_TAG |
| 77 | A8XX_HLSQ_ICB_CVS_CB_BASE_TAG | 78 | A8XX_HLSQ_ICB_CPS_CB_BASE_TAG | 79 | A8XX_HLSQ_CVS_MISC_RAM |
| 80 | A8XX_HLSQ_CPS_MISC_RAM | 81 | A8XX_HLSQ_CPS_MISC_RAM_1 | 82 | A8XX_HLSQ_INST_RAM |
| 83 | A8XX_HLSQ_GFX_CVS_CONST_RAM | 84 | A8XX_HLSQ_GFX_CPS_CONST_RAM | 85 | A8XX_HLSQ_CVS_MISC_RAM_TAG |
| 86 | A8XX_HLSQ_CPS_MISC_RAM_TAG | 87 | A8XX_HLSQ_INST_RAM_TAG | 88 | A8XX_HLSQ_GFX_CVS_CONST_RAM_TAG |
| 89 | A8XX_HLSQ_GFX_CPS_CONST_RAM_TAG | 90 | A8XX_HLSQ_GFX_LOCAL_MISC_RAM | 91 | A8XX_HLSQ_GFX_LOCAL_MISC_RAM_TAG |
| 92 | A8XX_HLSQ_INST_RAM_1 | 93 | A8XX_HLSQ_STPROC_META | 94 | A8XX_HLSQ_SLICE_BACKEND_META |
| 95 | A8XX_HLSQ_INST_RAM_2 | 96 | A8XX_HLSQ_DATAPATH_META | 97 | A8XX_HLSQ_FRONTEND_META |
| 98 | A8XX_HLSQ_INDIRECT_META | 99 | A8XX_HLSQ_BACKEND_META |  |  |

## a8xx_tex_swiz

| Value | Name | Value | Name | Value | Name |
|---|---|---|---|---|---|
| 0 | A8XX_SWIZ_IDENTITY | 1 | A8XX_SWIZ_ZERO | 2 | A8XX_SWIZ_ONE |
| 3 | A8XX_SWIZ_X | 4 | A8XX_SWIZ_Y | 5 | A8XX_SWIZ_Z |
| 6 | A8XX_SWIZ_W |  |  |  |  |

## a8xx_usptp_id

| Value | Name | Value | Name | Value | Name |
|---|---|---|---|---|---|
| 0 | A8XX_uSPTP0 | 1 | A8XX_uSPTP1 | 15 | A8XX_SPTOP |

## a8xx_wave_pair_mode

| Value | Name | Value | Name | Value | Name |
|---|---|---|---|---|---|
| 0 | A8XX_WAVE_PAIR_ENABLE | 1 | A8XX_WAVE_PAIR_DISABLE |  |  |

## adreno_2d_ifmt

| Value | Name | Value | Name | Value | Name |
|---|---|---|---|---|---|
| 0x7 | R2D_INT32 | 0x6 | R2D_INT16 | 0x5 | R2D_INT8 |
| 0x4 | R2D_FLOAT32 | 0x3 | R2D_FLOAT16 | 0x2 | R2D_SNORM8 |
| 0x1 | R2D_UNORM8_SRGB | 0x0 | R2D_UNORM8 | 0xff | R2D_NONE |

## adreno_2d_output_ifmt_type

| Value | Name | Value | Name | Value | Name |
|---|---|---|---|---|---|
| 0 | OUTPUT_IFMT_2D_FLOAT | 1 | OUTPUT_IFMT_2D_SINT | 2 | OUTPUT_IFMT_2D_UINT |

## adreno_compare_func

| Value | Name | Value | Name | Value | Name |
|---|---|---|---|---|---|
| 0 | FUNC_NEVER | 1 | FUNC_LESS | 2 | FUNC_EQUAL |
| 3 | FUNC_LEQUAL | 4 | FUNC_GREATER | 5 | FUNC_NOTEQUAL |
| 6 | FUNC_GEQUAL | 7 | FUNC_ALWAYS |  |  |

## adreno_pipe

| Value | Name | Value | Name | Value | Name |
|---|---|---|---|---|---|
| 0 | PIPE_NONE | 1 | PIPE_BR | 2 | PIPE_BV |
| 3 | PIPE_LPAC | 4 | PIPE_AQE0 | 5 | PIPE_AQE1 |
| 6 | PIPE_DDE_BR | 7 | PIPE_DDE_BV |  |  |

## adreno_pm4_type3_packets

| Value | Name | Value | Name | Value | Name |
|---|---|---|---|---|---|
| 0x48 | CP_ME_INIT | 0x10 | CP_NOP | 0x3f | CP_INDIRECT_BUFFER |
| 0x57 | CP_INDIRECT_BUFFER_CHAIN | 0x37 | CP_INDIRECT_BUFFER_PFD | 0x26 | CP_WAIT_FOR_IDLE |
| 0x3c | CP_WAIT_REG_MEM | 0x52 | CP_WAIT_REG_EQ | 0x21 | CP_REG_RMW |
| 0x2f | CP_SET_BIN_DATA5 | 0x3e | CP_REG_TO_MEM | 0x3d | CP_MEM_WRITE |
| 0x4f | CP_MEM_WRITE_CNTR | 0x44 | CP_COND_EXEC | 0x45 | CP_COND_WRITE5 |
| 0x46 | CP_EVENT_WRITE7 | 0x31 | CP_RUN_OPENCL | 0x22 | CP_DRAW_INDX |
| 0x25 | CP_SET_STATE | 0x3b | CP_INVALIDATE_STATE | 0x5e | CP_CONTEXT_UPDATE |
| 0x40 | CP_INTERRUPT | 0x4b | CP_SET_DRAW_INIT_FLAGS | 0x5f | CP_SET_PROTECTED_MODE |
| 0x6f | CP_BOOTSTRAP_UCODE | 0x71 | CP_TEST_TWO_MEMS | 0x78 | CP_REG_WR_NO_CTXT |
| 0x11 | CP_RECORD_PFP_TIMESTAMP | 0x66 | CP_SET_SECURE_MODE | 0x13 | CP_WAIT_FOR_ME |
| 0x43 | CP_SET_DRAW_STATE | 0x38 | CP_DRAW_INDX_OFFSET | 0x28 | CP_DRAW_INDIRECT |
| 0x29 | CP_DRAW_INDX_INDIRECT | 0x2a | CP_DRAW_INDIRECT_MULTI | 0x24 | CP_DRAW_AUTO |
| 0x19 | CP_DRAW_PRED_ENABLE_GLOBAL | 0x1a | CP_DRAW_PRED_ENABLE_LOCAL | 0x4e | CP_SET_DRAW_PREDICATE |
| 0x4d | CP_SCRATCH_TO_REG | 0x4a | CP_REG_TO_SCRATCH | 0x12 | CP_WAIT_MEM_WRITES |
| 0x47 | CP_COND_REG_EXEC | 0x42 | CP_MEM_TO_REG | 0x41 | CP_EXEC_CS_INDIRECT |
| 0x33 | CP_EXEC_CS | 0x53 | CP_SMMU_TABLE_UPDATE | 0x65 | CP_SET_MARKER |
| 0x56 | CP_SET_PSEUDO_REG | 0x5c | CP_CONTEXT_REG_BUNCH | 0x1d | CP_SKIP_IB2_ENABLE_GLOBAL |
| 0x23 | CP_SKIP_IB2_ENABLE_LOCAL | 0x35 | CP_SET_SUBDRAW_SIZE | 0x62 | CP_WHERE_AM_I |
| 0x64 | CP_SET_VISIBILITY_OVERRIDE | 0x6b | CP_CONTEXT_SWITCH_YIELD | 0x73 | CP_MEM_TO_MEM |
| 0x2c | CP_BLIT | 0x39 | CP_REG_TEST | 0x63 | CP_SET_MODE |
| 0x32 | CP_LOAD_STATE6_GEOM | 0x34 | CP_LOAD_STATE6_FRAG | 0x36 | CP_LOAD_STATE6 |
| 0x04 | PKT4 | 0x0a | IN_IB_END | 0x0b | IN_GMU_INTERRUPT |
| 0x0f | IN_PREEMPT | 0x4c | CP_SCRATCH_WRITE | 0x74 | CP_REG_TO_MEM_OFFSET_MEM |
| 0x72 | CP_REG_TO_MEM_OFFSET_REG | 0x75 | CP_MEMCPY | 0x2e | CP_SET_BIN_DATA5_OFFSET |
| 0x2d | CP_SET_UNK_BIN_DATA | 0x55 | CP_SET_AMBLE | 0x50 | CP_START_BIN |
| 0x51 | CP_END_BIN | 0x14 | CP_WAIT_TIMESTAMP | 0x15 | CP_GLOBAL_TIMESTAMP |
| 0x16 | CP_LOCAL_TIMESTAMP | 0x17 | CP_THREAD_CONTROL | 0x18 | CP_RESOURCE_LIST |
| 0x1b | CP_BV_BR_COUNT_OPS | 0x1c | CP_MODIFY_TIMESTAMP | 0x5d | CP_NON_CONTEXT_REG_BUNCH |
| 0x49 | CP_MEM_TO_OC_MEM | 0x7f | CP_FIXED_STRIDE_DRAW_TABLE | 0x7a | CP_SEND_ME_TO_AQE |
| 0x1f | CP_RESET_CONTEXT_STATE | 0x3a | CP_CCHE_INVALIDATE | 0x6c | CP_SCOPE_CNTL |
| 0x27 | CP_SKIP_IB_MODE | 0x7c | CP_SET_MVIZ_DATA | 0x58 | CP_MEMORY_MAP_UPDATE |
| 0x59 | CP_BARRIER |  |  |  |  |

## adreno_rb_blend_factor

| Value | Name | Value | Name | Value | Name |
|---|---|---|---|---|---|
| 0 | FACTOR_ZERO | 1 | FACTOR_ONE | 4 | FACTOR_SRC_COLOR |
| 5 | FACTOR_ONE_MINUS_SRC_COLOR | 6 | FACTOR_SRC_ALPHA | 7 | FACTOR_ONE_MINUS_SRC_ALPHA |
| 8 | FACTOR_DST_COLOR | 9 | FACTOR_ONE_MINUS_DST_COLOR | 10 | FACTOR_DST_ALPHA |
| 11 | FACTOR_ONE_MINUS_DST_ALPHA | 12 | FACTOR_CONSTANT_COLOR | 13 | FACTOR_ONE_MINUS_CONSTANT_COLOR |
| 14 | FACTOR_CONSTANT_ALPHA | 15 | FACTOR_ONE_MINUS_CONSTANT_ALPHA | 16 | FACTOR_SRC_ALPHA_SATURATE |
| 20 | FACTOR_SRC1_COLOR | 21 | FACTOR_ONE_MINUS_SRC1_COLOR | 22 | FACTOR_SRC1_ALPHA |
| 23 | FACTOR_ONE_MINUS_SRC1_ALPHA |  |  |  |  |

## adreno_rb_dither_mode

| Value | Name | Value | Name | Value | Name |
|---|---|---|---|---|---|
| 0 | DITHER_DISABLE | 1 | DITHER_ALWAYS | 2 | DITHER_IF_ALPHA_OFF |

## adreno_stencil_op

| Value | Name | Value | Name | Value | Name |
|---|---|---|---|---|---|
| 0 | STENCIL_KEEP | 1 | STENCIL_ZERO | 2 | STENCIL_REPLACE |
| 3 | STENCIL_INCR_CLAMP | 4 | STENCIL_DECR_CLAMP | 5 | STENCIL_INVERT |
| 6 | STENCIL_INCR_WRAP | 7 | STENCIL_DECR_WRAP |  |  |

## pc_di_primtype

| Value | Name | Value | Name | Value | Name |
|---|---|---|---|---|---|
| 0 | DI_PT_NONE | 1 | DI_PT_POINTLIST_PSIZE | 2 | DI_PT_LINELIST |
| 3 | DI_PT_LINESTRIP | 4 | DI_PT_TRILIST | 5 | DI_PT_TRIFAN |
| 6 | DI_PT_TRISTRIP | 7 | DI_PT_LINELOOP | 8 | DI_PT_RECTLIST |
| 9 | DI_PT_POINTLIST | 0xa | DI_PT_LINE_ADJ | 0xb | DI_PT_LINESTRIP_ADJ |
| 0xc | DI_PT_TRI_ADJ | 0xd | DI_PT_TRISTRIP_ADJ | 0x1f | DI_PT_PATCHES0 |
| 0x20 | DI_PT_PATCHES1 | 0x21 | DI_PT_PATCHES2 | 0x22 | DI_PT_PATCHES3 |
| 0x23 | DI_PT_PATCHES4 | 0x24 | DI_PT_PATCHES5 | 0x25 | DI_PT_PATCHES6 |
| 0x26 | DI_PT_PATCHES7 | 0x27 | DI_PT_PATCHES8 | 0x28 | DI_PT_PATCHES9 |
| 0x29 | DI_PT_PATCHES10 | 0x2a | DI_PT_PATCHES11 | 0x2b | DI_PT_PATCHES12 |
| 0x2c | DI_PT_PATCHES13 | 0x2d | DI_PT_PATCHES14 | 0x2e | DI_PT_PATCHES15 |
| 0x2f | DI_PT_PATCHES16 | 0x30 | DI_PT_PATCHES17 | 0x31 | DI_PT_PATCHES18 |
| 0x32 | DI_PT_PATCHES19 | 0x33 | DI_PT_PATCHES20 | 0x34 | DI_PT_PATCHES21 |
| 0x35 | DI_PT_PATCHES22 | 0x36 | DI_PT_PATCHES23 | 0x37 | DI_PT_PATCHES24 |
| 0x38 | DI_PT_PATCHES25 | 0x39 | DI_PT_PATCHES26 | 0x3a | DI_PT_PATCHES27 |
| 0x3b | DI_PT_PATCHES28 | 0x3c | DI_PT_PATCHES29 | 0x3d | DI_PT_PATCHES30 |
| 0x3e | DI_PT_PATCHES31 |  |  |  |  |

## pc_di_src_sel

| Value | Name | Value | Name | Value | Name |
|---|---|---|---|---|---|
| 0 | DI_SRC_SEL_DMA | 1 | DI_SRC_SEL_IMMEDIATE | 2 | DI_SRC_SEL_AUTO_INDEX |
| 3 | DI_SRC_SEL_AUTO_XFB |  |  |  |  |

## pc_di_vis_cull_mode

| Value | Name | Value | Name | Value | Name |
|---|---|---|---|---|---|
| 0 | IGNORE_VISIBILITY | 1 | USE_VISIBILITY |  |  |

## vgt_event_type

| Value | Name | Value | Name | Value | Name |
|---|---|---|---|---|---|
| 0x04 | CACHE_FLUSH_TS | 0x05 | CONTEXT_DONE | 0x09 | WRITE_PRIMITIVE_COUNTS |
| 0x0b | START_PRIMITIVE_CTRS | 0x0c | STOP_PRIMITIVE_CTRS | 0x15 | ZPASS_DONE |
| 0x16 | RB_DONE_TS | 0x0d | START_FRAGMENT_CTRS | 0x0e | STOP_FRAGMENT_CTRS |
| 0x0f | START_COMPUTE_CTRS | 0x10 | STOP_COMPUTE_CTRS | 0x11 | FLUSH_SO_0 |
| 0x12 | FLUSH_SO_1 | 0x13 | FLUSH_SO_2 | 0x14 | FLUSH_SO_3 |
| 0x1e | CCU_RESOLVE | 0x24 | LRZ_FLIP_BUFFER | 0x25 | LRZ_CLEAR |
| 0x26 | LRZ_CACHE_FLUSH | 0x28 | LRZ_CACHE_INVALIDATE | 0x29 | LRZ_Q_CACHE_INVALIDATE |
| 0x2a | BLIT_OP_SCALE_2D | 0x2b | CONTEXT_DONE_2D | 0x2c | VSC_BINNING_START |
| 0x2d | VSC_BINNING_END | 0x3f | DEBUG_LABEL | 0x01 | DUMMY_EVENT |
| 0x18 | CCU_INVALIDATE_DEPTH | 0x19 | CCU_INVALIDATE_COLOR | 0x1a | CCU_RESOLVE_CLEAN |
| 0x1c | CCU_FLUSH_DEPTH | 0x1d | CCU_FLUSH_COLOR | 0x1f | CCU_END_RESOLVE_GROUP |
| 0x20 | CCU_CLEAN_DEPTH | 0x21 | CCU_CLEAN_COLOR | 0x30 | CACHE_RESET |
| 0x31 | CACHE_CLEAN | 0x32 | CACHE_FLUSH7 | 0x33 | CACHE_INVALIDATE7 |
| 0x35 | SUBPASS_FENCE | 0x36 | SUBPASS_SLICE_FENCE | 0x3d | DEPTH_BUFFER_FLIP |
| 0x1b | CCH_FAST_CLEAR_CLEAN |  |  |  |  |
