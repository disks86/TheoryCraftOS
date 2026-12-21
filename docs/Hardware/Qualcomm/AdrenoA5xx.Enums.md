# Qualcomm Adreno A5xx: enumerations and performance counters

Companion of [AdrenoA5xx.md](AdrenoA5xx.md). Generated from the freedreno register database. Each enum lists the values
valid on A5xx (entries the database marks for other generations only are left out). Register fields refer to these
enums by name in [AdrenoA5xx.Registers.md](AdrenoA5xx.Registers.md).

## Index

- [adreno_pa_su_sc_draw](#adreno_pa_su_sc_draw) (adreno_common.xml)
- [adreno_compare_func](#adreno_compare_func) (adreno_common.xml)
- [adreno_stencil_op](#adreno_stencil_op) (adreno_common.xml)
- [adreno_rb_blend_factor](#adreno_rb_blend_factor) (adreno_common.xml)
- [adreno_rb_dither_mode](#adreno_rb_dither_mode) (adreno_common.xml)
- [a3xx_rop_code](#a3xx_rop_code) (adreno_common.xml)
- [a3xx_msaa_samples](#a3xx_msaa_samples) (adreno_common.xml)
- [a3xx_threadsize](#a3xx_threadsize) (adreno_common.xml)
- [a3xx_color_swap](#a3xx_color_swap) (adreno_common.xml)
- [a3xx_rb_blend_opcode](#a3xx_rb_blend_opcode) (adreno_common.xml)
- [a4xx_tess_spacing](#a4xx_tess_spacing) (adreno_common.xml)
- [a5xx_address_mode](#a5xx_address_mode) (adreno_common.xml)
- [a5xx_line_mode](#a5xx_line_mode) (adreno_common.xml)
- [adreno_2d_ifmt](#adreno_2d_ifmt) (adreno_common.xml)
- [adreno_2d_output_ifmt_type](#adreno_2d_output_ifmt_type) (adreno_common.xml)
- [a5xx_color_fmt](#a5xx_color_fmt) (a5xx.xml)
- [a5xx_tile_mode](#a5xx_tile_mode) (a5xx.xml)
- [a5xx_ztest_mode](#a5xx_ztest_mode) (a5xx.xml)
- [a5xx_ccu_cache_size](#a5xx_ccu_cache_size) (a5xx.xml)
- [a5xx_vtx_fmt](#a5xx_vtx_fmt) (a5xx.xml)
- [a5xx_tex_fmt](#a5xx_tex_fmt) (a5xx.xml)
- [a5xx_depth_format](#a5xx_depth_format) (a5xx.xml)
- [a5xx_blit_buf](#a5xx_blit_buf) (a5xx.xml)
- [a5xx_cp_perfcounter_select](#a5xx_cp_perfcounter_select) (a5xx.xml)
- [a5xx_rbbm_perfcounter_select](#a5xx_rbbm_perfcounter_select) (a5xx.xml)
- [a5xx_pc_perfcounter_select](#a5xx_pc_perfcounter_select) (a5xx.xml)
- [a5xx_vfd_perfcounter_select](#a5xx_vfd_perfcounter_select) (a5xx.xml)
- [a5xx_hlsq_perfcounter_select](#a5xx_hlsq_perfcounter_select) (a5xx.xml)
- [a5xx_vpc_perfcounter_select](#a5xx_vpc_perfcounter_select) (a5xx.xml)
- [a5xx_tse_perfcounter_select](#a5xx_tse_perfcounter_select) (a5xx.xml)
- [a5xx_ras_perfcounter_select](#a5xx_ras_perfcounter_select) (a5xx.xml)
- [a5xx_lrz_perfcounter_select](#a5xx_lrz_perfcounter_select) (a5xx.xml)
- [a5xx_uche_perfcounter_select](#a5xx_uche_perfcounter_select) (a5xx.xml)
- [a5xx_tp_perfcounter_select](#a5xx_tp_perfcounter_select) (a5xx.xml)
- [a5xx_sp_perfcounter_select](#a5xx_sp_perfcounter_select) (a5xx.xml)
- [a5xx_rb_perfcounter_select](#a5xx_rb_perfcounter_select) (a5xx.xml)
- [a5xx_rb_samples_perfcounter_select](#a5xx_rb_samples_perfcounter_select) (a5xx.xml)
- [a5xx_vsc_perfcounter_select](#a5xx_vsc_perfcounter_select) (a5xx.xml)
- [a5xx_ccu_perfcounter_select](#a5xx_ccu_perfcounter_select) (a5xx.xml)
- [a5xx_cmp_perfcounter_select](#a5xx_cmp_perfcounter_select) (a5xx.xml)
- [a5xx_vbif_perfcounter_select](#a5xx_vbif_perfcounter_select) (a5xx.xml)
- [a5xx_varying_interp_mode](#a5xx_varying_interp_mode) (a5xx.xml)
- [a5xx_workitem_rast_order](#a5xx_workitem_rast_order) (a5xx.xml)
- [a5xx_tex_filter](#a5xx_tex_filter) (a5xx.xml)
- [a5xx_tex_clamp](#a5xx_tex_clamp) (a5xx.xml)
- [a5xx_tex_aniso](#a5xx_tex_aniso) (a5xx.xml)
- [a5xx_tex_swiz](#a5xx_tex_swiz) (a5xx.xml)
- [a5xx_tex_type](#a5xx_tex_type) (a5xx.xml)

## adreno_pa_su_sc_draw

| Value | Name | Note |
|---|---|---|
| 0 | PC_DRAW_POINTS |  |
| 1 | PC_DRAW_LINES |  |
| 2 | PC_DRAW_TRIANGLES |  |

## adreno_compare_func

| Value | Name | Note |
|---|---|---|
| 0 | FUNC_NEVER |  |
| 1 | FUNC_LESS |  |
| 2 | FUNC_EQUAL |  |
| 3 | FUNC_LEQUAL |  |
| 4 | FUNC_GREATER |  |
| 5 | FUNC_NOTEQUAL |  |
| 6 | FUNC_GEQUAL |  |
| 7 | FUNC_ALWAYS |  |

## adreno_stencil_op

| Value | Name | Note |
|---|---|---|
| 0 | STENCIL_KEEP |  |
| 1 | STENCIL_ZERO |  |
| 2 | STENCIL_REPLACE |  |
| 3 | STENCIL_INCR_CLAMP |  |
| 4 | STENCIL_DECR_CLAMP |  |
| 5 | STENCIL_INVERT |  |
| 6 | STENCIL_INCR_WRAP |  |
| 7 | STENCIL_DECR_WRAP |  |

## adreno_rb_blend_factor

| Value | Name | Note |
|---|---|---|
| 0 | FACTOR_ZERO |  |
| 1 | FACTOR_ONE |  |
| 4 | FACTOR_SRC_COLOR |  |
| 5 | FACTOR_ONE_MINUS_SRC_COLOR |  |
| 6 | FACTOR_SRC_ALPHA |  |
| 7 | FACTOR_ONE_MINUS_SRC_ALPHA |  |
| 8 | FACTOR_DST_COLOR |  |
| 9 | FACTOR_ONE_MINUS_DST_COLOR |  |
| 10 | FACTOR_DST_ALPHA |  |
| 11 | FACTOR_ONE_MINUS_DST_ALPHA |  |
| 12 | FACTOR_CONSTANT_COLOR |  |
| 13 | FACTOR_ONE_MINUS_CONSTANT_COLOR |  |
| 14 | FACTOR_CONSTANT_ALPHA |  |
| 15 | FACTOR_ONE_MINUS_CONSTANT_ALPHA |  |
| 16 | FACTOR_SRC_ALPHA_SATURATE |  |
| 20 | FACTOR_SRC1_COLOR |  |
| 21 | FACTOR_ONE_MINUS_SRC1_COLOR |  |
| 22 | FACTOR_SRC1_ALPHA |  |
| 23 | FACTOR_ONE_MINUS_SRC1_ALPHA |  |

## adreno_rb_dither_mode

| Value | Name | Note |
|---|---|---|
| 0 | DITHER_DISABLE |  |
| 1 | DITHER_ALWAYS |  |
| 2 | DITHER_IF_ALPHA_OFF |  |

## a3xx_rop_code

| Value | Name | Note |
|---|---|---|
| 0 | ROP_CLEAR |  |
| 1 | ROP_NOR |  |
| 2 | ROP_AND_INVERTED |  |
| 3 | ROP_COPY_INVERTED |  |
| 4 | ROP_AND_REVERSE |  |
| 5 | ROP_INVERT |  |
| 6 | ROP_XOR |  |
| 7 | ROP_NAND |  |
| 8 | ROP_AND |  |
| 9 | ROP_EQUIV |  |
| 10 | ROP_NOOP |  |
| 11 | ROP_OR_INVERTED |  |
| 12 | ROP_COPY |  |
| 13 | ROP_OR_REVERSE |  |
| 14 | ROP_OR |  |
| 15 | ROP_SET |  |

## a3xx_msaa_samples

| Value | Name | Note |
|---|---|---|
| 0 | MSAA_ONE |  |
| 1 | MSAA_TWO |  |
| 2 | MSAA_FOUR |  |
| 3 | MSAA_EIGHT |  |

## a3xx_threadsize

| Value | Name | Note |
|---|---|---|
| 0 | TWO_QUADS |  |
| 1 | FOUR_QUADS |  |

## a3xx_color_swap

| Value | Name | Note |
|---|---|---|
| 0 | WZYX |  |
| 1 | WXYZ |  |
| 2 | ZYXW |  |
| 3 | XYZW |  |

## a3xx_rb_blend_opcode

| Value | Name | Note |
|---|---|---|
| 0 | BLEND_DST_PLUS_SRC |  |
| 1 | BLEND_SRC_MINUS_DST |  |
| 2 | BLEND_DST_MINUS_SRC |  |
| 3 | BLEND_MIN_DST_SRC |  |
| 4 | BLEND_MAX_DST_SRC |  |

## a4xx_tess_spacing

| Value | Name | Note |
|---|---|---|
| 0 | EQUAL_SPACING |  |
| 2 | ODD_SPACING |  |
| 3 | EVEN_SPACING |  |

## a5xx_address_mode

| Value | Name | Note |
|---|---|---|
| 0 | ADDR_32B |  |
| 1 | ADDR_64B |  |

## a5xx_line_mode

| Value | Name | Note |
|---|---|---|
| 0x0 | BRESENHAM |  |
| 0x1 | RECTANGULAR |  |

## adreno_2d_ifmt

| Value | Name | Note |
|---|---|---|
| 0x7 | R2D_INT32 |  |
| 0x6 | R2D_INT16 |  |
| 0x5 | R2D_INT8 |  |
| 0x4 | R2D_FLOAT32 |  |
| 0x3 | R2D_FLOAT16 |  |
| 0x2 | R2D_SNORM8 |  |
| 0x1 | R2D_UNORM8_SRGB |  |
| 0x0 | R2D_UNORM8 |  |
| 0xff | R2D_NONE |  |

## adreno_2d_output_ifmt_type

| Value | Name | Note |
|---|---|---|
| 0 | OUTPUT_IFMT_2D_FLOAT |  |
| 1 | OUTPUT_IFMT_2D_SINT |  |
| 2 | OUTPUT_IFMT_2D_UINT |  |

## a5xx_color_fmt

| Value | Name | Note |
|---|---|---|
| 0x02 | RB5_A8_UNORM |  |
| 0x03 | RB5_R8_UNORM |  |
| 0x04 | RB5_R8_SNORM |  |
| 0x05 | RB5_R8_UINT |  |
| 0x06 | RB5_R8_SINT |  |
| 0x08 | RB5_R4G4B4A4_UNORM |  |
| 0x0a | RB5_R5G5B5A1_UNORM |  |
| 0x0e | RB5_R5G6B5_UNORM |  |
| 0x0f | RB5_R8G8_UNORM |  |
| 0x10 | RB5_R8G8_SNORM |  |
| 0x11 | RB5_R8G8_UINT |  |
| 0x12 | RB5_R8G8_SINT |  |
| 0x15 | RB5_R16_UNORM |  |
| 0x16 | RB5_R16_SNORM |  |
| 0x17 | RB5_R16_FLOAT |  |
| 0x18 | RB5_R16_UINT |  |
| 0x19 | RB5_R16_SINT |  |
| 0x30 | RB5_R8G8B8A8_UNORM |  |
| 0x31 | RB5_R8G8B8_UNORM |  |
| 0x32 | RB5_R8G8B8A8_SNORM |  |
| 0x33 | RB5_R8G8B8A8_UINT |  |
| 0x34 | RB5_R8G8B8A8_SINT |  |
| 0x37 | RB5_R10G10B10A2_UNORM |  |
| 0x3a | RB5_R10G10B10A2_UINT |  |
| 0x42 | RB5_R11G11B10_FLOAT |  |
| 0x43 | RB5_R16G16_UNORM |  |
| 0x44 | RB5_R16G16_SNORM |  |
| 0x45 | RB5_R16G16_FLOAT |  |
| 0x46 | RB5_R16G16_UINT |  |
| 0x47 | RB5_R16G16_SINT |  |
| 0x4a | RB5_R32_FLOAT |  |
| 0x4b | RB5_R32_UINT |  |
| 0x4c | RB5_R32_SINT |  |
| 0x60 | RB5_R16G16B16A16_UNORM |  |
| 0x61 | RB5_R16G16B16A16_SNORM |  |
| 0x62 | RB5_R16G16B16A16_FLOAT |  |
| 0x63 | RB5_R16G16B16A16_UINT |  |
| 0x64 | RB5_R16G16B16A16_SINT |  |
| 0x67 | RB5_R32G32_FLOAT |  |
| 0x68 | RB5_R32G32_UINT |  |
| 0x69 | RB5_R32G32_SINT |  |
| 0x82 | RB5_R32G32B32A32_FLOAT |  |
| 0x83 | RB5_R32G32B32A32_UINT |  |
| 0x84 | RB5_R32G32B32A32_SINT |  |
| 0xff | RB5_NONE |  |

## a5xx_tile_mode

| Value | Name | Note |
|---|---|---|
| 0 | TILE5_LINEAR |  |
| 2 | TILE5_2 |  |
| 3 | TILE5_3 |  |

## a5xx_ztest_mode

| Value | Name | Note |
|---|---|---|
| 0x0 | A5XX_EARLY_Z |  |
| 0x1 | A5XX_LATE_Z |  |
| 0x2 | A5XX_EARLY_Z_LATE_Z |  |
| 0x3 | A5XX_LATE_Z_FRAGCOORD |  |

## a5xx_ccu_cache_size

| Value | Name | Note |
|---|---|---|
| 0x0 | CCU_CACHE_SIZE_FULL |  |
| 0x1 | CCU_CACHE_SIZE_HALF |  |
| 0x2 | CCU_CACHE_SIZE_QUARTER |  |

## a5xx_vtx_fmt

| Value | Name | Note |
|---|---|---|
| 0x03 | VFMT5_8_UNORM |  |
| 0x04 | VFMT5_8_SNORM |  |
| 0x05 | VFMT5_8_UINT |  |
| 0x06 | VFMT5_8_SINT |  |
| 0x0f | VFMT5_8_8_UNORM |  |
| 0x10 | VFMT5_8_8_SNORM |  |
| 0x11 | VFMT5_8_8_UINT |  |
| 0x12 | VFMT5_8_8_SINT |  |
| 0x15 | VFMT5_16_UNORM |  |
| 0x16 | VFMT5_16_SNORM |  |
| 0x17 | VFMT5_16_FLOAT |  |
| 0x18 | VFMT5_16_UINT |  |
| 0x19 | VFMT5_16_SINT |  |
| 0x21 | VFMT5_8_8_8_UNORM |  |
| 0x22 | VFMT5_8_8_8_SNORM |  |
| 0x23 | VFMT5_8_8_8_UINT |  |
| 0x24 | VFMT5_8_8_8_SINT |  |
| 0x30 | VFMT5_8_8_8_8_UNORM |  |
| 0x32 | VFMT5_8_8_8_8_SNORM |  |
| 0x33 | VFMT5_8_8_8_8_UINT |  |
| 0x34 | VFMT5_8_8_8_8_SINT |  |
| 0x36 | VFMT5_10_10_10_2_UNORM |  |
| 0x39 | VFMT5_10_10_10_2_SNORM |  |
| 0x3a | VFMT5_10_10_10_2_UINT |  |
| 0x3b | VFMT5_10_10_10_2_SINT |  |
| 0x42 | VFMT5_11_11_10_FLOAT |  |
| 0x43 | VFMT5_16_16_UNORM |  |
| 0x44 | VFMT5_16_16_SNORM |  |
| 0x45 | VFMT5_16_16_FLOAT |  |
| 0x46 | VFMT5_16_16_UINT |  |
| 0x47 | VFMT5_16_16_SINT |  |
| 0x48 | VFMT5_32_UNORM |  |
| 0x49 | VFMT5_32_SNORM |  |
| 0x4a | VFMT5_32_FLOAT |  |
| 0x4b | VFMT5_32_UINT |  |
| 0x4c | VFMT5_32_SINT |  |
| 0x4d | VFMT5_32_FIXED |  |
| 0x58 | VFMT5_16_16_16_UNORM |  |
| 0x59 | VFMT5_16_16_16_SNORM |  |
| 0x5a | VFMT5_16_16_16_FLOAT |  |
| 0x5b | VFMT5_16_16_16_UINT |  |
| 0x5c | VFMT5_16_16_16_SINT |  |
| 0x60 | VFMT5_16_16_16_16_UNORM |  |
| 0x61 | VFMT5_16_16_16_16_SNORM |  |
| 0x62 | VFMT5_16_16_16_16_FLOAT |  |
| 0x63 | VFMT5_16_16_16_16_UINT |  |
| 0x64 | VFMT5_16_16_16_16_SINT |  |
| 0x65 | VFMT5_32_32_UNORM |  |
| 0x66 | VFMT5_32_32_SNORM |  |
| 0x67 | VFMT5_32_32_FLOAT |  |
| 0x68 | VFMT5_32_32_UINT |  |
| 0x69 | VFMT5_32_32_SINT |  |
| 0x6a | VFMT5_32_32_FIXED |  |
| 0x70 | VFMT5_32_32_32_UNORM |  |
| 0x71 | VFMT5_32_32_32_SNORM |  |
| 0x72 | VFMT5_32_32_32_UINT |  |
| 0x73 | VFMT5_32_32_32_SINT |  |
| 0x74 | VFMT5_32_32_32_FLOAT |  |
| 0x75 | VFMT5_32_32_32_FIXED |  |
| 0x80 | VFMT5_32_32_32_32_UNORM |  |
| 0x81 | VFMT5_32_32_32_32_SNORM |  |
| 0x82 | VFMT5_32_32_32_32_FLOAT |  |
| 0x83 | VFMT5_32_32_32_32_UINT |  |
| 0x84 | VFMT5_32_32_32_32_SINT |  |
| 0x85 | VFMT5_32_32_32_32_FIXED |  |
| 0xff | VFMT5_NONE |  |

## a5xx_tex_fmt

| Value | Name | Note |
|---|---|---|
| 0x02 | TFMT5_A8_UNORM |  |
| 0x03 | TFMT5_8_UNORM |  |
| 0x04 | TFMT5_8_SNORM |  |
| 0x05 | TFMT5_8_UINT |  |
| 0x06 | TFMT5_8_SINT |  |
| 0x08 | TFMT5_4_4_4_4_UNORM |  |
| 0x0a | TFMT5_5_5_5_1_UNORM |  |
| 0x0c | TFMT5_1_5_5_5_UNORM |  |
| 0x0e | TFMT5_5_6_5_UNORM |  |
| 0x0f | TFMT5_8_8_UNORM |  |
| 0x10 | TFMT5_8_8_SNORM |  |
| 0x11 | TFMT5_8_8_UINT |  |
| 0x12 | TFMT5_8_8_SINT |  |
| 0x13 | TFMT5_L8_A8_UNORM |  |
| 0x15 | TFMT5_16_UNORM |  |
| 0x16 | TFMT5_16_SNORM |  |
| 0x17 | TFMT5_16_FLOAT |  |
| 0x18 | TFMT5_16_UINT |  |
| 0x19 | TFMT5_16_SINT |  |
| 0x30 | TFMT5_8_8_8_8_UNORM |  |
| 0x31 | TFMT5_8_8_8_UNORM |  |
| 0x32 | TFMT5_8_8_8_8_SNORM |  |
| 0x33 | TFMT5_8_8_8_8_UINT |  |
| 0x34 | TFMT5_8_8_8_8_SINT |  |
| 0x35 | TFMT5_9_9_9_E5_FLOAT |  |
| 0x36 | TFMT5_10_10_10_2_UNORM |  |
| 0x3a | TFMT5_10_10_10_2_UINT |  |
| 0x42 | TFMT5_11_11_10_FLOAT |  |
| 0x43 | TFMT5_16_16_UNORM |  |
| 0x44 | TFMT5_16_16_SNORM |  |
| 0x45 | TFMT5_16_16_FLOAT |  |
| 0x46 | TFMT5_16_16_UINT |  |
| 0x47 | TFMT5_16_16_SINT |  |
| 0x4a | TFMT5_32_FLOAT |  |
| 0x4b | TFMT5_32_UINT |  |
| 0x4c | TFMT5_32_SINT |  |
| 0x60 | TFMT5_16_16_16_16_UNORM |  |
| 0x61 | TFMT5_16_16_16_16_SNORM |  |
| 0x62 | TFMT5_16_16_16_16_FLOAT |  |
| 0x63 | TFMT5_16_16_16_16_UINT |  |
| 0x64 | TFMT5_16_16_16_16_SINT |  |
| 0x67 | TFMT5_32_32_FLOAT |  |
| 0x68 | TFMT5_32_32_UINT |  |
| 0x69 | TFMT5_32_32_SINT |  |
| 0x72 | TFMT5_32_32_32_UINT |  |
| 0x73 | TFMT5_32_32_32_SINT |  |
| 0x74 | TFMT5_32_32_32_FLOAT |  |
| 0x82 | TFMT5_32_32_32_32_FLOAT |  |
| 0x83 | TFMT5_32_32_32_32_UINT |  |
| 0x84 | TFMT5_32_32_32_32_SINT |  |
| 0xa0 | TFMT5_X8Z24_UNORM |  |
| 0xab | TFMT5_ETC2_RG11_UNORM |  |
| 0xac | TFMT5_ETC2_RG11_SNORM |  |
| 0xad | TFMT5_ETC2_R11_UNORM |  |
| 0xae | TFMT5_ETC2_R11_SNORM |  |
| 0xaf | TFMT5_ETC1 |  |
| 0xb0 | TFMT5_ETC2_RGB8 |  |
| 0xb1 | TFMT5_ETC2_RGBA8 |  |
| 0xb2 | TFMT5_ETC2_RGB8A1 |  |
| 0xb3 | TFMT5_DXT1 |  |
| 0xb4 | TFMT5_DXT3 |  |
| 0xb5 | TFMT5_DXT5 |  |
| 0xb7 | TFMT5_RGTC1_UNORM |  |
| 0xb8 | TFMT5_RGTC1_SNORM |  |
| 0xbb | TFMT5_RGTC2_UNORM |  |
| 0xbc | TFMT5_RGTC2_SNORM |  |
| 0xbe | TFMT5_BPTC_UFLOAT |  |
| 0xbf | TFMT5_BPTC_FLOAT |  |
| 0xc0 | TFMT5_BPTC |  |
| 0xc1 | TFMT5_ASTC_4x4 |  |
| 0xc2 | TFMT5_ASTC_5x4 |  |
| 0xc3 | TFMT5_ASTC_5x5 |  |
| 0xc4 | TFMT5_ASTC_6x5 |  |
| 0xc5 | TFMT5_ASTC_6x6 |  |
| 0xc6 | TFMT5_ASTC_8x5 |  |
| 0xc7 | TFMT5_ASTC_8x6 |  |
| 0xc8 | TFMT5_ASTC_8x8 |  |
| 0xc9 | TFMT5_ASTC_10x5 |  |
| 0xca | TFMT5_ASTC_10x6 |  |
| 0xcb | TFMT5_ASTC_10x8 |  |
| 0xcc | TFMT5_ASTC_10x10 |  |
| 0xcd | TFMT5_ASTC_12x10 |  |
| 0xce | TFMT5_ASTC_12x12 |  |
| 0xff | TFMT5_NONE |  |

## a5xx_depth_format

| Value | Name | Note |
|---|---|---|
| 0 | DEPTH5_NONE |  |
| 1 | DEPTH5_16 |  |
| 2 | DEPTH5_24_8 |  |
| 4 | DEPTH5_32 |  |

## a5xx_blit_buf

| Value | Name | Note |
|---|---|---|
| 0 | BLIT_MRT0 |  |
| 1 | BLIT_MRT1 |  |
| 2 | BLIT_MRT2 |  |
| 3 | BLIT_MRT3 |  |
| 4 | BLIT_MRT4 |  |
| 5 | BLIT_MRT5 |  |
| 6 | BLIT_MRT6 |  |
| 7 | BLIT_MRT7 |  |
| 8 | BLIT_ZS |  |
| 9 | BLIT_S |  |

## a5xx_cp_perfcounter_select

| Value | Name | Note |
|---|---|---|
| 0 | PERF_CP_ALWAYS_COUNT |  |
| 1 | PERF_CP_BUSY_GFX_CORE_IDLE |  |
| 2 | PERF_CP_BUSY_CYCLES |  |
| 3 | PERF_CP_PFP_IDLE |  |
| 4 | PERF_CP_PFP_BUSY_WORKING |  |
| 5 | PERF_CP_PFP_STALL_CYCLES_ANY |  |
| 6 | PERF_CP_PFP_STARVE_CYCLES_ANY |  |
| 7 | PERF_CP_PFP_ICACHE_MISS |  |
| 8 | PERF_CP_PFP_ICACHE_HIT |  |
| 9 | PERF_CP_PFP_MATCH_PM4_PKT_PROFILE |  |
| 10 | PERF_CP_ME_BUSY_WORKING |  |
| 11 | PERF_CP_ME_IDLE |  |
| 12 | PERF_CP_ME_STARVE_CYCLES_ANY |  |
| 13 | PERF_CP_ME_FIFO_EMPTY_PFP_IDLE |  |
| 14 | PERF_CP_ME_FIFO_EMPTY_PFP_BUSY |  |
| 15 | PERF_CP_ME_FIFO_FULL_ME_BUSY |  |
| 16 | PERF_CP_ME_FIFO_FULL_ME_NON_WORKING |  |
| 17 | PERF_CP_ME_STALL_CYCLES_ANY |  |
| 18 | PERF_CP_ME_ICACHE_MISS |  |
| 19 | PERF_CP_ME_ICACHE_HIT |  |
| 20 | PERF_CP_NUM_PREEMPTIONS |  |
| 21 | PERF_CP_PREEMPTION_REACTION_DELAY |  |
| 22 | PERF_CP_PREEMPTION_SWITCH_OUT_TIME |  |
| 23 | PERF_CP_PREEMPTION_SWITCH_IN_TIME |  |
| 24 | PERF_CP_DEAD_DRAWS_IN_BIN_RENDER |  |
| 25 | PERF_CP_PREDICATED_DRAWS_KILLED |  |
| 26 | PERF_CP_MODE_SWITCH |  |
| 27 | PERF_CP_ZPASS_DONE |  |
| 28 | PERF_CP_CONTEXT_DONE |  |
| 29 | PERF_CP_CACHE_FLUSH |  |
| 30 | PERF_CP_LONG_PREEMPTIONS |  |

## a5xx_rbbm_perfcounter_select

| Value | Name | Note |
|---|---|---|
| 0 | PERF_RBBM_ALWAYS_COUNT |  |
| 1 | PERF_RBBM_ALWAYS_ON |  |
| 2 | PERF_RBBM_TSE_BUSY |  |
| 3 | PERF_RBBM_RAS_BUSY |  |
| 4 | PERF_RBBM_PC_DCALL_BUSY |  |
| 5 | PERF_RBBM_PC_VSD_BUSY |  |
| 6 | PERF_RBBM_STATUS_MASKED |  |
| 7 | PERF_RBBM_COM_BUSY |  |
| 8 | PERF_RBBM_DCOM_BUSY |  |
| 9 | PERF_RBBM_VBIF_BUSY |  |
| 10 | PERF_RBBM_VSC_BUSY |  |
| 11 | PERF_RBBM_TESS_BUSY |  |
| 12 | PERF_RBBM_UCHE_BUSY |  |
| 13 | PERF_RBBM_HLSQ_BUSY |  |

## a5xx_pc_perfcounter_select

| Value | Name | Note |
|---|---|---|
| 0 | PERF_PC_BUSY_CYCLES |  |
| 1 | PERF_PC_WORKING_CYCLES |  |
| 2 | PERF_PC_STALL_CYCLES_VFD |  |
| 3 | PERF_PC_STALL_CYCLES_TSE |  |
| 4 | PERF_PC_STALL_CYCLES_VPC |  |
| 5 | PERF_PC_STALL_CYCLES_UCHE |  |
| 6 | PERF_PC_STALL_CYCLES_TESS |  |
| 7 | PERF_PC_STALL_CYCLES_TSE_ONLY |  |
| 8 | PERF_PC_STALL_CYCLES_VPC_ONLY |  |
| 9 | PERF_PC_PASS1_TF_STALL_CYCLES |  |
| 10 | PERF_PC_STARVE_CYCLES_FOR_INDEX |  |
| 11 | PERF_PC_STARVE_CYCLES_FOR_TESS_FACTOR |  |
| 12 | PERF_PC_STARVE_CYCLES_FOR_VIZ_STREAM |  |
| 13 | PERF_PC_STARVE_CYCLES_FOR_POSITION |  |
| 14 | PERF_PC_STARVE_CYCLES_DI |  |
| 15 | PERF_PC_VIS_STREAMS_LOADED |  |
| 16 | PERF_PC_INSTANCES |  |
| 17 | PERF_PC_VPC_PRIMITIVES |  |
| 18 | PERF_PC_DEAD_PRIM |  |
| 19 | PERF_PC_LIVE_PRIM |  |
| 20 | PERF_PC_VERTEX_HITS |  |
| 21 | PERF_PC_IA_VERTICES |  |
| 22 | PERF_PC_IA_PRIMITIVES |  |
| 23 | PERF_PC_GS_PRIMITIVES |  |
| 24 | PERF_PC_HS_INVOCATIONS |  |
| 25 | PERF_PC_DS_INVOCATIONS |  |
| 26 | PERF_PC_VS_INVOCATIONS |  |
| 27 | PERF_PC_GS_INVOCATIONS |  |
| 28 | PERF_PC_DS_PRIMITIVES |  |
| 29 | PERF_PC_VPC_POS_DATA_TRANSACTION |  |
| 30 | PERF_PC_3D_DRAWCALLS |  |
| 31 | PERF_PC_2D_DRAWCALLS |  |
| 32 | PERF_PC_NON_DRAWCALL_GLOBAL_EVENTS |  |
| 33 | PERF_TESS_BUSY_CYCLES |  |
| 34 | PERF_TESS_WORKING_CYCLES |  |
| 35 | PERF_TESS_STALL_CYCLES_PC |  |
| 36 | PERF_TESS_STARVE_CYCLES_PC |  |

## a5xx_vfd_perfcounter_select

| Value | Name | Note |
|---|---|---|
| 0 | PERF_VFD_BUSY_CYCLES |  |
| 1 | PERF_VFD_STALL_CYCLES_UCHE |  |
| 2 | PERF_VFD_STALL_CYCLES_VPC_ALLOC |  |
| 3 | PERF_VFD_STALL_CYCLES_MISS_VB |  |
| 4 | PERF_VFD_STALL_CYCLES_MISS_Q |  |
| 5 | PERF_VFD_STALL_CYCLES_SP_INFO |  |
| 6 | PERF_VFD_STALL_CYCLES_SP_ATTR |  |
| 7 | PERF_VFD_STALL_CYCLES_VFDP_VB |  |
| 8 | PERF_VFD_STALL_CYCLES_VFDP_Q |  |
| 9 | PERF_VFD_DECODER_PACKER_STALL |  |
| 10 | PERF_VFD_STARVE_CYCLES_UCHE |  |
| 11 | PERF_VFD_RBUFFER_FULL |  |
| 12 | PERF_VFD_ATTR_INFO_FIFO_FULL |  |
| 13 | PERF_VFD_DECODED_ATTRIBUTE_BYTES |  |
| 14 | PERF_VFD_NUM_ATTRIBUTES |  |
| 15 | PERF_VFD_INSTRUCTIONS |  |
| 16 | PERF_VFD_UPPER_SHADER_FIBERS |  |
| 17 | PERF_VFD_LOWER_SHADER_FIBERS |  |
| 18 | PERF_VFD_MODE_0_FIBERS |  |
| 19 | PERF_VFD_MODE_1_FIBERS |  |
| 20 | PERF_VFD_MODE_2_FIBERS |  |
| 21 | PERF_VFD_MODE_3_FIBERS |  |
| 22 | PERF_VFD_MODE_4_FIBERS |  |
| 23 | PERF_VFD_TOTAL_VERTICES |  |
| 24 | PERF_VFD_NUM_ATTR_MISS |  |
| 25 | PERF_VFD_1_BURST_REQ |  |
| 26 | PERF_VFDP_STALL_CYCLES_VFD |  |
| 27 | PERF_VFDP_STALL_CYCLES_VFD_INDEX |  |
| 28 | PERF_VFDP_STALL_CYCLES_VFD_PROG |  |
| 29 | PERF_VFDP_STARVE_CYCLES_PC |  |
| 30 | PERF_VFDP_VS_STAGE_32_WAVES |  |

## a5xx_hlsq_perfcounter_select

| Value | Name | Note |
|---|---|---|
| 0 | PERF_HLSQ_BUSY_CYCLES |  |
| 1 | PERF_HLSQ_STALL_CYCLES_UCHE |  |
| 2 | PERF_HLSQ_STALL_CYCLES_SP_STATE |  |
| 3 | PERF_HLSQ_STALL_CYCLES_SP_FS_STAGE |  |
| 4 | PERF_HLSQ_UCHE_LATENCY_CYCLES |  |
| 5 | PERF_HLSQ_UCHE_LATENCY_COUNT |  |
| 6 | PERF_HLSQ_FS_STAGE_32_WAVES |  |
| 7 | PERF_HLSQ_FS_STAGE_64_WAVES |  |
| 8 | PERF_HLSQ_QUADS |  |
| 9 | PERF_HLSQ_SP_STATE_COPY_TRANS_FS_STAGE |  |
| 10 | PERF_HLSQ_SP_STATE_COPY_TRANS_VS_STAGE |  |
| 11 | PERF_HLSQ_TP_STATE_COPY_TRANS_FS_STAGE |  |
| 12 | PERF_HLSQ_TP_STATE_COPY_TRANS_VS_STAGE |  |
| 13 | PERF_HLSQ_CS_INVOCATIONS |  |
| 14 | PERF_HLSQ_COMPUTE_DRAWCALLS |  |

## a5xx_vpc_perfcounter_select

| Value | Name | Note |
|---|---|---|
| 0 | PERF_VPC_BUSY_CYCLES |  |
| 1 | PERF_VPC_WORKING_CYCLES |  |
| 2 | PERF_VPC_STALL_CYCLES_UCHE |  |
| 3 | PERF_VPC_STALL_CYCLES_VFD_WACK |  |
| 4 | PERF_VPC_STALL_CYCLES_HLSQ_PRIM_ALLOC |  |
| 5 | PERF_VPC_STALL_CYCLES_PC |  |
| 6 | PERF_VPC_STALL_CYCLES_SP_LM |  |
| 7 | PERF_VPC_POS_EXPORT_STALL_CYCLES |  |
| 8 | PERF_VPC_STARVE_CYCLES_SP |  |
| 9 | PERF_VPC_STARVE_CYCLES_LRZ |  |
| 10 | PERF_VPC_PC_PRIMITIVES |  |
| 11 | PERF_VPC_SP_COMPONENTS |  |
| 12 | PERF_VPC_SP_LM_PRIMITIVES |  |
| 13 | PERF_VPC_SP_LM_COMPONENTS |  |
| 14 | PERF_VPC_SP_LM_DWORDS |  |
| 15 | PERF_VPC_STREAMOUT_COMPONENTS |  |
| 16 | PERF_VPC_GRANT_PHASES |  |

## a5xx_tse_perfcounter_select

| Value | Name | Note |
|---|---|---|
| 0 | PERF_TSE_BUSY_CYCLES |  |
| 1 | PERF_TSE_CLIPPING_CYCLES |  |
| 2 | PERF_TSE_STALL_CYCLES_RAS |  |
| 3 | PERF_TSE_STALL_CYCLES_LRZ_BARYPLANE |  |
| 4 | PERF_TSE_STALL_CYCLES_LRZ_ZPLANE |  |
| 5 | PERF_TSE_STARVE_CYCLES_PC |  |
| 6 | PERF_TSE_INPUT_PRIM |  |
| 7 | PERF_TSE_INPUT_NULL_PRIM |  |
| 8 | PERF_TSE_TRIVAL_REJ_PRIM |  |
| 9 | PERF_TSE_CLIPPED_PRIM |  |
| 10 | PERF_TSE_ZERO_AREA_PRIM |  |
| 11 | PERF_TSE_FACENESS_CULLED_PRIM |  |
| 12 | PERF_TSE_ZERO_PIXEL_PRIM |  |
| 13 | PERF_TSE_OUTPUT_NULL_PRIM |  |
| 14 | PERF_TSE_OUTPUT_VISIBLE_PRIM |  |
| 15 | PERF_TSE_CINVOCATION |  |
| 16 | PERF_TSE_CPRIMITIVES |  |
| 17 | PERF_TSE_2D_INPUT_PRIM |  |
| 18 | PERF_TSE_2D_ALIVE_CLCLES |  |

## a5xx_ras_perfcounter_select

| Value | Name | Note |
|---|---|---|
| 0 | PERF_RAS_BUSY_CYCLES |  |
| 1 | PERF_RAS_SUPERTILE_ACTIVE_CYCLES |  |
| 2 | PERF_RAS_STALL_CYCLES_LRZ |  |
| 3 | PERF_RAS_STARVE_CYCLES_TSE |  |
| 4 | PERF_RAS_SUPER_TILES |  |
| 5 | PERF_RAS_8X4_TILES |  |
| 6 | PERF_RAS_MASKGEN_ACTIVE |  |
| 7 | PERF_RAS_FULLY_COVERED_SUPER_TILES |  |
| 8 | PERF_RAS_FULLY_COVERED_8X4_TILES |  |
| 9 | PERF_RAS_PRIM_KILLED_INVISILBE |  |

## a5xx_lrz_perfcounter_select

| Value | Name | Note |
|---|---|---|
| 0 | PERF_LRZ_BUSY_CYCLES |  |
| 1 | PERF_LRZ_STARVE_CYCLES_RAS |  |
| 2 | PERF_LRZ_STALL_CYCLES_RB |  |
| 3 | PERF_LRZ_STALL_CYCLES_VSC |  |
| 4 | PERF_LRZ_STALL_CYCLES_VPC |  |
| 5 | PERF_LRZ_STALL_CYCLES_FLAG_PREFETCH |  |
| 6 | PERF_LRZ_STALL_CYCLES_UCHE |  |
| 7 | PERF_LRZ_LRZ_READ |  |
| 8 | PERF_LRZ_LRZ_WRITE |  |
| 9 | PERF_LRZ_READ_LATENCY |  |
| 10 | PERF_LRZ_MERGE_CACHE_UPDATING |  |
| 11 | PERF_LRZ_PRIM_KILLED_BY_MASKGEN |  |
| 12 | PERF_LRZ_PRIM_KILLED_BY_LRZ |  |
| 13 | PERF_LRZ_VISIBLE_PRIM_AFTER_LRZ |  |
| 14 | PERF_LRZ_FULL_8X8_TILES |  |
| 15 | PERF_LRZ_PARTIAL_8X8_TILES |  |
| 16 | PERF_LRZ_TILE_KILLED |  |
| 17 | PERF_LRZ_TOTAL_PIXEL |  |
| 18 | PERF_LRZ_VISIBLE_PIXEL_AFTER_LRZ |  |

## a5xx_uche_perfcounter_select

| Value | Name | Note |
|---|---|---|
| 0 | PERF_UCHE_BUSY_CYCLES |  |
| 1 | PERF_UCHE_STALL_CYCLES_VBIF |  |
| 2 | PERF_UCHE_VBIF_LATENCY_CYCLES |  |
| 3 | PERF_UCHE_VBIF_LATENCY_SAMPLES |  |
| 4 | PERF_UCHE_VBIF_READ_BEATS_TP |  |
| 5 | PERF_UCHE_VBIF_READ_BEATS_VFD |  |
| 6 | PERF_UCHE_VBIF_READ_BEATS_HLSQ |  |
| 7 | PERF_UCHE_VBIF_READ_BEATS_LRZ |  |
| 8 | PERF_UCHE_VBIF_READ_BEATS_SP |  |
| 9 | PERF_UCHE_READ_REQUESTS_TP |  |
| 10 | PERF_UCHE_READ_REQUESTS_VFD |  |
| 11 | PERF_UCHE_READ_REQUESTS_HLSQ |  |
| 12 | PERF_UCHE_READ_REQUESTS_LRZ |  |
| 13 | PERF_UCHE_READ_REQUESTS_SP |  |
| 14 | PERF_UCHE_WRITE_REQUESTS_LRZ |  |
| 15 | PERF_UCHE_WRITE_REQUESTS_SP |  |
| 16 | PERF_UCHE_WRITE_REQUESTS_VPC |  |
| 17 | PERF_UCHE_WRITE_REQUESTS_VSC |  |
| 18 | PERF_UCHE_EVICTS |  |
| 19 | PERF_UCHE_BANK_REQ0 |  |
| 20 | PERF_UCHE_BANK_REQ1 |  |
| 21 | PERF_UCHE_BANK_REQ2 |  |
| 22 | PERF_UCHE_BANK_REQ3 |  |
| 23 | PERF_UCHE_BANK_REQ4 |  |
| 24 | PERF_UCHE_BANK_REQ5 |  |
| 25 | PERF_UCHE_BANK_REQ6 |  |
| 26 | PERF_UCHE_BANK_REQ7 |  |
| 27 | PERF_UCHE_VBIF_READ_BEATS_CH0 |  |
| 28 | PERF_UCHE_VBIF_READ_BEATS_CH1 |  |
| 29 | PERF_UCHE_GMEM_READ_BEATS |  |
| 30 | PERF_UCHE_FLAG_COUNT |  |

## a5xx_tp_perfcounter_select

| Value | Name | Note |
|---|---|---|
| 0 | PERF_TP_BUSY_CYCLES |  |
| 1 | PERF_TP_STALL_CYCLES_UCHE |  |
| 2 | PERF_TP_LATENCY_CYCLES |  |
| 3 | PERF_TP_LATENCY_TRANS |  |
| 4 | PERF_TP_FLAG_CACHE_REQUEST_SAMPLES |  |
| 5 | PERF_TP_FLAG_CACHE_REQUEST_LATENCY |  |
| 6 | PERF_TP_L1_CACHELINE_REQUESTS |  |
| 7 | PERF_TP_L1_CACHELINE_MISSES |  |
| 8 | PERF_TP_SP_TP_TRANS |  |
| 9 | PERF_TP_TP_SP_TRANS |  |
| 10 | PERF_TP_OUTPUT_PIXELS |  |
| 11 | PERF_TP_FILTER_WORKLOAD_16BIT |  |
| 12 | PERF_TP_FILTER_WORKLOAD_32BIT |  |
| 13 | PERF_TP_QUADS_RECEIVED |  |
| 14 | PERF_TP_QUADS_OFFSET |  |
| 15 | PERF_TP_QUADS_SHADOW |  |
| 16 | PERF_TP_QUADS_ARRAY |  |
| 17 | PERF_TP_QUADS_GRADIENT |  |
| 18 | PERF_TP_QUADS_1D |  |
| 19 | PERF_TP_QUADS_2D |  |
| 20 | PERF_TP_QUADS_BUFFER |  |
| 21 | PERF_TP_QUADS_3D |  |
| 22 | PERF_TP_QUADS_CUBE |  |
| 23 | PERF_TP_STATE_CACHE_REQUESTS |  |
| 24 | PERF_TP_STATE_CACHE_MISSES |  |
| 25 | PERF_TP_DIVERGENT_QUADS_RECEIVED |  |
| 26 | PERF_TP_BINDLESS_STATE_CACHE_REQUESTS |  |
| 27 | PERF_TP_BINDLESS_STATE_CACHE_MISSES |  |
| 28 | PERF_TP_PRT_NON_RESIDENT_EVENTS |  |
| 29 | PERF_TP_OUTPUT_PIXELS_POINT |  |
| 30 | PERF_TP_OUTPUT_PIXELS_BILINEAR |  |
| 31 | PERF_TP_OUTPUT_PIXELS_MIP |  |
| 32 | PERF_TP_OUTPUT_PIXELS_ANISO |  |
| 33 | PERF_TP_OUTPUT_PIXELS_ZERO_LOD |  |
| 34 | PERF_TP_FLAG_CACHE_REQUESTS |  |
| 35 | PERF_TP_FLAG_CACHE_MISSES |  |
| 36 | PERF_TP_L1_5_L2_REQUESTS |  |
| 37 | PERF_TP_2D_OUTPUT_PIXELS |  |
| 38 | PERF_TP_2D_OUTPUT_PIXELS_POINT |  |
| 39 | PERF_TP_2D_OUTPUT_PIXELS_BILINEAR |  |
| 40 | PERF_TP_2D_FILTER_WORKLOAD_16BIT |  |
| 41 | PERF_TP_2D_FILTER_WORKLOAD_32BIT |  |

## a5xx_sp_perfcounter_select

| Value | Name | Note |
|---|---|---|
| 0 | PERF_SP_BUSY_CYCLES |  |
| 1 | PERF_SP_ALU_WORKING_CYCLES |  |
| 2 | PERF_SP_EFU_WORKING_CYCLES |  |
| 3 | PERF_SP_STALL_CYCLES_VPC |  |
| 4 | PERF_SP_STALL_CYCLES_TP |  |
| 5 | PERF_SP_STALL_CYCLES_UCHE |  |
| 6 | PERF_SP_STALL_CYCLES_RB |  |
| 7 | PERF_SP_SCHEDULER_NON_WORKING |  |
| 8 | PERF_SP_WAVE_CONTEXTS |  |
| 9 | PERF_SP_WAVE_CONTEXT_CYCLES |  |
| 10 | PERF_SP_FS_STAGE_WAVE_CYCLES |  |
| 11 | PERF_SP_FS_STAGE_WAVE_SAMPLES |  |
| 12 | PERF_SP_VS_STAGE_WAVE_CYCLES |  |
| 13 | PERF_SP_VS_STAGE_WAVE_SAMPLES |  |
| 14 | PERF_SP_FS_STAGE_DURATION_CYCLES |  |
| 15 | PERF_SP_VS_STAGE_DURATION_CYCLES |  |
| 16 | PERF_SP_WAVE_CTRL_CYCLES |  |
| 17 | PERF_SP_WAVE_LOAD_CYCLES |  |
| 18 | PERF_SP_WAVE_EMIT_CYCLES |  |
| 19 | PERF_SP_WAVE_NOP_CYCLES |  |
| 20 | PERF_SP_WAVE_WAIT_CYCLES |  |
| 21 | PERF_SP_WAVE_FETCH_CYCLES |  |
| 22 | PERF_SP_WAVE_IDLE_CYCLES |  |
| 23 | PERF_SP_WAVE_END_CYCLES |  |
| 24 | PERF_SP_WAVE_LONG_SYNC_CYCLES |  |
| 25 | PERF_SP_WAVE_SHORT_SYNC_CYCLES |  |
| 26 | PERF_SP_WAVE_JOIN_CYCLES |  |
| 27 | PERF_SP_LM_LOAD_INSTRUCTIONS |  |
| 28 | PERF_SP_LM_STORE_INSTRUCTIONS |  |
| 29 | PERF_SP_LM_ATOMICS |  |
| 30 | PERF_SP_GM_LOAD_INSTRUCTIONS |  |
| 31 | PERF_SP_GM_STORE_INSTRUCTIONS |  |
| 32 | PERF_SP_GM_ATOMICS |  |
| 33 | PERF_SP_VS_STAGE_TEX_INSTRUCTIONS |  |
| 34 | PERF_SP_VS_STAGE_CFLOW_INSTRUCTIONS |  |
| 35 | PERF_SP_VS_STAGE_EFU_INSTRUCTIONS |  |
| 36 | PERF_SP_VS_STAGE_FULL_ALU_INSTRUCTIONS |  |
| 37 | PERF_SP_VS_STAGE_HALF_ALU_INSTRUCTIONS |  |
| 38 | PERF_SP_FS_STAGE_TEX_INSTRUCTIONS |  |
| 39 | PERF_SP_FS_STAGE_CFLOW_INSTRUCTIONS |  |
| 40 | PERF_SP_FS_STAGE_EFU_INSTRUCTIONS |  |
| 41 | PERF_SP_FS_STAGE_FULL_ALU_INSTRUCTIONS |  |
| 42 | PERF_SP_FS_STAGE_HALF_ALU_INSTRUCTIONS |  |
| 43 | PERF_SP_FS_STAGE_BARY_INSTRUCTIONS |  |
| 44 | PERF_SP_VS_INSTRUCTIONS |  |
| 45 | PERF_SP_FS_INSTRUCTIONS |  |
| 46 | PERF_SP_ADDR_LOCK_COUNT |  |
| 47 | PERF_SP_UCHE_READ_TRANS |  |
| 48 | PERF_SP_UCHE_WRITE_TRANS |  |
| 49 | PERF_SP_EXPORT_VPC_TRANS |  |
| 50 | PERF_SP_EXPORT_RB_TRANS |  |
| 51 | PERF_SP_PIXELS_KILLED |  |
| 52 | PERF_SP_ICL1_REQUESTS |  |
| 53 | PERF_SP_ICL1_MISSES |  |
| 54 | PERF_SP_ICL0_REQUESTS |  |
| 55 | PERF_SP_ICL0_MISSES |  |
| 56 | PERF_SP_HS_INSTRUCTIONS |  |
| 57 | PERF_SP_DS_INSTRUCTIONS |  |
| 58 | PERF_SP_GS_INSTRUCTIONS |  |
| 59 | PERF_SP_CS_INSTRUCTIONS |  |
| 60 | PERF_SP_GPR_READ |  |
| 61 | PERF_SP_GPR_WRITE |  |
| 62 | PERF_SP_LM_CH0_REQUESTS |  |
| 63 | PERF_SP_LM_CH1_REQUESTS |  |
| 64 | PERF_SP_LM_BANK_CONFLICTS |  |

## a5xx_rb_perfcounter_select

| Value | Name | Note |
|---|---|---|
| 0 | PERF_RB_BUSY_CYCLES |  |
| 1 | PERF_RB_STALL_CYCLES_CCU |  |
| 2 | PERF_RB_STALL_CYCLES_HLSQ |  |
| 3 | PERF_RB_STALL_CYCLES_FIFO0_FULL |  |
| 4 | PERF_RB_STALL_CYCLES_FIFO1_FULL |  |
| 5 | PERF_RB_STALL_CYCLES_FIFO2_FULL |  |
| 6 | PERF_RB_STARVE_CYCLES_SP |  |
| 7 | PERF_RB_STARVE_CYCLES_LRZ_TILE |  |
| 8 | PERF_RB_STARVE_CYCLES_CCU |  |
| 9 | PERF_RB_STARVE_CYCLES_Z_PLANE |  |
| 10 | PERF_RB_STARVE_CYCLES_BARY_PLANE |  |
| 11 | PERF_RB_Z_WORKLOAD |  |
| 12 | PERF_RB_HLSQ_ACTIVE |  |
| 13 | PERF_RB_Z_READ |  |
| 14 | PERF_RB_Z_WRITE |  |
| 15 | PERF_RB_C_READ |  |
| 16 | PERF_RB_C_WRITE |  |
| 17 | PERF_RB_TOTAL_PASS |  |
| 18 | PERF_RB_Z_PASS |  |
| 19 | PERF_RB_Z_FAIL |  |
| 20 | PERF_RB_S_FAIL |  |
| 21 | PERF_RB_BLENDED_FXP_COMPONENTS |  |
| 22 | PERF_RB_BLENDED_FP16_COMPONENTS |  |
| 23 | RB_RESERVED |  |
| 24 | PERF_RB_2D_ALIVE_CYCLES |  |
| 25 | PERF_RB_2D_STALL_CYCLES_A2D |  |
| 26 | PERF_RB_2D_STARVE_CYCLES_SRC |  |
| 27 | PERF_RB_2D_STARVE_CYCLES_SP |  |
| 28 | PERF_RB_2D_STARVE_CYCLES_DST |  |
| 29 | PERF_RB_2D_VALID_PIXELS |  |

## a5xx_rb_samples_perfcounter_select

| Value | Name | Note |
|---|---|---|
| 0 | TOTAL_SAMPLES |  |
| 1 | ZPASS_SAMPLES |  |
| 2 | ZFAIL_SAMPLES |  |
| 3 | SFAIL_SAMPLES |  |

## a5xx_vsc_perfcounter_select

| Value | Name | Note |
|---|---|---|
| 0 | PERF_VSC_BUSY_CYCLES |  |
| 1 | PERF_VSC_WORKING_CYCLES |  |
| 2 | PERF_VSC_STALL_CYCLES_UCHE |  |
| 3 | PERF_VSC_EOT_NUM |  |

## a5xx_ccu_perfcounter_select

| Value | Name | Note |
|---|---|---|
| 0 | PERF_CCU_BUSY_CYCLES |  |
| 1 | PERF_CCU_STALL_CYCLES_RB_DEPTH_RETURN |  |
| 2 | PERF_CCU_STALL_CYCLES_RB_COLOR_RETURN |  |
| 3 | PERF_CCU_STARVE_CYCLES_FLAG_RETURN |  |
| 4 | PERF_CCU_DEPTH_BLOCKS |  |
| 5 | PERF_CCU_COLOR_BLOCKS |  |
| 6 | PERF_CCU_DEPTH_BLOCK_HIT |  |
| 7 | PERF_CCU_COLOR_BLOCK_HIT |  |
| 8 | PERF_CCU_PARTIAL_BLOCK_READ |  |
| 9 | PERF_CCU_GMEM_READ |  |
| 10 | PERF_CCU_GMEM_WRITE |  |
| 11 | PERF_CCU_DEPTH_READ_FLAG0_COUNT |  |
| 12 | PERF_CCU_DEPTH_READ_FLAG1_COUNT |  |
| 13 | PERF_CCU_DEPTH_READ_FLAG2_COUNT |  |
| 14 | PERF_CCU_DEPTH_READ_FLAG3_COUNT |  |
| 15 | PERF_CCU_DEPTH_READ_FLAG4_COUNT |  |
| 16 | PERF_CCU_COLOR_READ_FLAG0_COUNT |  |
| 17 | PERF_CCU_COLOR_READ_FLAG1_COUNT |  |
| 18 | PERF_CCU_COLOR_READ_FLAG2_COUNT |  |
| 19 | PERF_CCU_COLOR_READ_FLAG3_COUNT |  |
| 20 | PERF_CCU_COLOR_READ_FLAG4_COUNT |  |
| 21 | PERF_CCU_2D_BUSY_CYCLES |  |
| 22 | PERF_CCU_2D_RD_REQ |  |
| 23 | PERF_CCU_2D_WR_REQ |  |
| 24 | PERF_CCU_2D_REORDER_STARVE_CYCLES |  |
| 25 | PERF_CCU_2D_PIXELS |  |

## a5xx_cmp_perfcounter_select

| Value | Name | Note |
|---|---|---|
| 0 | PERF_CMPDECMP_STALL_CYCLES_VBIF |  |
| 1 | PERF_CMPDECMP_VBIF_LATENCY_CYCLES |  |
| 2 | PERF_CMPDECMP_VBIF_LATENCY_SAMPLES |  |
| 3 | PERF_CMPDECMP_VBIF_READ_DATA_CCU |  |
| 4 | PERF_CMPDECMP_VBIF_WRITE_DATA_CCU |  |
| 5 | PERF_CMPDECMP_VBIF_READ_REQUEST |  |
| 6 | PERF_CMPDECMP_VBIF_WRITE_REQUEST |  |
| 7 | PERF_CMPDECMP_VBIF_READ_DATA |  |
| 8 | PERF_CMPDECMP_VBIF_WRITE_DATA |  |
| 9 | PERF_CMPDECMP_FLAG_FETCH_CYCLES |  |
| 10 | PERF_CMPDECMP_FLAG_FETCH_SAMPLES |  |
| 11 | PERF_CMPDECMP_DEPTH_WRITE_FLAG1_COUNT |  |
| 12 | PERF_CMPDECMP_DEPTH_WRITE_FLAG2_COUNT |  |
| 13 | PERF_CMPDECMP_DEPTH_WRITE_FLAG3_COUNT |  |
| 14 | PERF_CMPDECMP_DEPTH_WRITE_FLAG4_COUNT |  |
| 15 | PERF_CMPDECMP_COLOR_WRITE_FLAG1_COUNT |  |
| 16 | PERF_CMPDECMP_COLOR_WRITE_FLAG2_COUNT |  |
| 17 | PERF_CMPDECMP_COLOR_WRITE_FLAG3_COUNT |  |
| 18 | PERF_CMPDECMP_COLOR_WRITE_FLAG4_COUNT |  |
| 19 | PERF_CMPDECMP_2D_STALL_CYCLES_VBIF_REQ |  |
| 20 | PERF_CMPDECMP_2D_STALL_CYCLES_VBIF_WR |  |
| 21 | PERF_CMPDECMP_2D_STALL_CYCLES_VBIF_RETURN |  |
| 22 | PERF_CMPDECMP_2D_RD_DATA |  |
| 23 | PERF_CMPDECMP_2D_WR_DATA |  |

## a5xx_vbif_perfcounter_select

| Value | Name | Note |
|---|---|---|
| 0 | AXI_READ_REQUESTS_ID_0 |  |
| 1 | AXI_READ_REQUESTS_ID_1 |  |
| 2 | AXI_READ_REQUESTS_ID_2 |  |
| 3 | AXI_READ_REQUESTS_ID_3 |  |
| 4 | AXI_READ_REQUESTS_ID_4 |  |
| 5 | AXI_READ_REQUESTS_ID_5 |  |
| 6 | AXI_READ_REQUESTS_ID_6 |  |
| 7 | AXI_READ_REQUESTS_ID_7 |  |
| 8 | AXI_READ_REQUESTS_ID_8 |  |
| 9 | AXI_READ_REQUESTS_ID_9 |  |
| 10 | AXI_READ_REQUESTS_ID_10 |  |
| 11 | AXI_READ_REQUESTS_ID_11 |  |
| 12 | AXI_READ_REQUESTS_ID_12 |  |
| 13 | AXI_READ_REQUESTS_ID_13 |  |
| 14 | AXI_READ_REQUESTS_ID_14 |  |
| 15 | AXI_READ_REQUESTS_ID_15 |  |
| 16 | AXI0_READ_REQUESTS_TOTAL |  |
| 17 | AXI1_READ_REQUESTS_TOTAL |  |
| 18 | AXI2_READ_REQUESTS_TOTAL |  |
| 19 | AXI3_READ_REQUESTS_TOTAL |  |
| 20 | AXI_READ_REQUESTS_TOTAL |  |
| 21 | AXI_WRITE_REQUESTS_ID_0 |  |
| 22 | AXI_WRITE_REQUESTS_ID_1 |  |
| 23 | AXI_WRITE_REQUESTS_ID_2 |  |
| 24 | AXI_WRITE_REQUESTS_ID_3 |  |
| 25 | AXI_WRITE_REQUESTS_ID_4 |  |
| 26 | AXI_WRITE_REQUESTS_ID_5 |  |
| 27 | AXI_WRITE_REQUESTS_ID_6 |  |
| 28 | AXI_WRITE_REQUESTS_ID_7 |  |
| 29 | AXI_WRITE_REQUESTS_ID_8 |  |
| 30 | AXI_WRITE_REQUESTS_ID_9 |  |
| 31 | AXI_WRITE_REQUESTS_ID_10 |  |
| 32 | AXI_WRITE_REQUESTS_ID_11 |  |
| 33 | AXI_WRITE_REQUESTS_ID_12 |  |
| 34 | AXI_WRITE_REQUESTS_ID_13 |  |
| 35 | AXI_WRITE_REQUESTS_ID_14 |  |
| 36 | AXI_WRITE_REQUESTS_ID_15 |  |
| 37 | AXI0_WRITE_REQUESTS_TOTAL |  |
| 38 | AXI1_WRITE_REQUESTS_TOTAL |  |
| 39 | AXI2_WRITE_REQUESTS_TOTAL |  |
| 40 | AXI3_WRITE_REQUESTS_TOTAL |  |
| 41 | AXI_WRITE_REQUESTS_TOTAL |  |
| 42 | AXI_TOTAL_REQUESTS |  |
| 43 | AXI_READ_DATA_BEATS_ID_0 |  |
| 44 | AXI_READ_DATA_BEATS_ID_1 |  |
| 45 | AXI_READ_DATA_BEATS_ID_2 |  |
| 46 | AXI_READ_DATA_BEATS_ID_3 |  |
| 47 | AXI_READ_DATA_BEATS_ID_4 |  |
| 48 | AXI_READ_DATA_BEATS_ID_5 |  |
| 49 | AXI_READ_DATA_BEATS_ID_6 |  |
| 50 | AXI_READ_DATA_BEATS_ID_7 |  |
| 51 | AXI_READ_DATA_BEATS_ID_8 |  |
| 52 | AXI_READ_DATA_BEATS_ID_9 |  |
| 53 | AXI_READ_DATA_BEATS_ID_10 |  |
| 54 | AXI_READ_DATA_BEATS_ID_11 |  |
| 55 | AXI_READ_DATA_BEATS_ID_12 |  |
| 56 | AXI_READ_DATA_BEATS_ID_13 |  |
| 57 | AXI_READ_DATA_BEATS_ID_14 |  |
| 58 | AXI_READ_DATA_BEATS_ID_15 |  |
| 59 | AXI0_READ_DATA_BEATS_TOTAL |  |
| 60 | AXI1_READ_DATA_BEATS_TOTAL |  |
| 61 | AXI2_READ_DATA_BEATS_TOTAL |  |
| 62 | AXI3_READ_DATA_BEATS_TOTAL |  |
| 63 | AXI_READ_DATA_BEATS_TOTAL |  |
| 64 | AXI_WRITE_DATA_BEATS_ID_0 |  |
| 65 | AXI_WRITE_DATA_BEATS_ID_1 |  |
| 66 | AXI_WRITE_DATA_BEATS_ID_2 |  |
| 67 | AXI_WRITE_DATA_BEATS_ID_3 |  |
| 68 | AXI_WRITE_DATA_BEATS_ID_4 |  |
| 69 | AXI_WRITE_DATA_BEATS_ID_5 |  |
| 70 | AXI_WRITE_DATA_BEATS_ID_6 |  |
| 71 | AXI_WRITE_DATA_BEATS_ID_7 |  |
| 72 | AXI_WRITE_DATA_BEATS_ID_8 |  |
| 73 | AXI_WRITE_DATA_BEATS_ID_9 |  |
| 74 | AXI_WRITE_DATA_BEATS_ID_10 |  |
| 75 | AXI_WRITE_DATA_BEATS_ID_11 |  |
| 76 | AXI_WRITE_DATA_BEATS_ID_12 |  |
| 77 | AXI_WRITE_DATA_BEATS_ID_13 |  |
| 78 | AXI_WRITE_DATA_BEATS_ID_14 |  |
| 79 | AXI_WRITE_DATA_BEATS_ID_15 |  |
| 80 | AXI0_WRITE_DATA_BEATS_TOTAL |  |
| 81 | AXI1_WRITE_DATA_BEATS_TOTAL |  |
| 82 | AXI2_WRITE_DATA_BEATS_TOTAL |  |
| 83 | AXI3_WRITE_DATA_BEATS_TOTAL |  |
| 84 | AXI_WRITE_DATA_BEATS_TOTAL |  |
| 85 | AXI_DATA_BEATS_TOTAL |  |

## a5xx_varying_interp_mode

| Value | Name | Note |
|---|---|---|
| 0 | INTERP_SMOOTH |  |
| 1 | INTERP_FLAT |  |
| 2 | INTERP_ZERO |  |
| 3 | INTERP_ONE |  |

## a5xx_workitem_rast_order

| Value | Name | Note |
|---|---|---|
| 0x0 | WORKITEMRASTORDER_LINEAR |  |

## a5xx_tex_filter

| Value | Name | Note |
|---|---|---|
| 0 | A5XX_TEX_NEAREST |  |
| 1 | A5XX_TEX_LINEAR |  |
| 2 | A5XX_TEX_ANISO |  |

## a5xx_tex_clamp

| Value | Name | Note |
|---|---|---|
| 0 | A5XX_TEX_REPEAT |  |
| 1 | A5XX_TEX_CLAMP_TO_EDGE |  |
| 2 | A5XX_TEX_MIRROR_REPEAT |  |
| 3 | A5XX_TEX_CLAMP_TO_BORDER |  |
| 4 | A5XX_TEX_MIRROR_CLAMP |  |

## a5xx_tex_aniso

| Value | Name | Note |
|---|---|---|
| 0 | A5XX_TEX_ANISO_1 |  |
| 1 | A5XX_TEX_ANISO_2 |  |
| 2 | A5XX_TEX_ANISO_4 |  |
| 3 | A5XX_TEX_ANISO_8 |  |
| 4 | A5XX_TEX_ANISO_16 |  |

## a5xx_tex_swiz

| Value | Name | Note |
|---|---|---|
| 0 | A5XX_TEX_X |  |
| 1 | A5XX_TEX_Y |  |
| 2 | A5XX_TEX_Z |  |
| 3 | A5XX_TEX_W |  |
| 4 | A5XX_TEX_ZERO |  |
| 5 | A5XX_TEX_ONE |  |

## a5xx_tex_type

| Value | Name | Note |
|---|---|---|
| 0 | A5XX_TEX_1D |  |
| 1 | A5XX_TEX_2D |  |
| 2 | A5XX_TEX_CUBE |  |
| 3 | A5XX_TEX_3D |  |
| 4 | A5XX_TEX_BUFFER |  |

## Performance counter groups

Each group has `num` counters. Counter *i* is selected by writing a countable from the group's select enum to the
select register and read as a 64-bit value from the low/high counter registers (`{}` is replaced by *i*). Reserved
counters are used by the kernel (CP counter 0 counts always-on cycles, RBBM counter 0 counts busy cycles, SP counter 0
counts ALU working cycles for hang detection) and must not be reprogrammed.

| Group | Counters | Reserved | Select register | Counter low / high | Countable enum |
|---|---|---|---|---|---|
| CP | 8 | 0 | CP_PERFCTR_CP_SEL_{} | RBBM_PERFCTR_CP_{}_LO / RBBM_PERFCTR_CP_{}_HI | a5xx_cp_perfcounter_select |
| CCU | 4 | - | RB_PERFCTR_CCU_SEL_{} | RBBM_PERFCTR_CCU_{}_LO / RBBM_PERFCTR_CCU_{}_HI | a5xx_ccu_perfcounter_select |
| TSE | 4 | - | GRAS_PERFCTR_TSE_SEL_{} | RBBM_PERFCTR_TSE_{}_LO / RBBM_PERFCTR_TSE_{}_HI | a5xx_tse_perfcounter_select |
| RAS | 4 | - | GRAS_PERFCTR_RAS_SEL_{} | RBBM_PERFCTR_RAS_{}_LO / RBBM_PERFCTR_RAS_{}_HI | a5xx_ras_perfcounter_select |
| LRZ | 4 | - | GRAS_PERFCTR_LRZ_SEL_{} | RBBM_PERFCTR_LRZ_{}_LO / RBBM_PERFCTR_LRZ_{}_HI | a5xx_lrz_perfcounter_select |
| HLSQ | 8 | - | HLSQ_PERFCTR_HLSQ_SEL_{} | RBBM_PERFCTR_HLSQ_{}_LO / RBBM_PERFCTR_HLSQ_{}_HI | a5xx_hlsq_perfcounter_select |
| PC | 8 | - | PC_PERFCTR_PC_SEL_{} | RBBM_PERFCTR_PC_{}_LO / RBBM_PERFCTR_PC_{}_HI | a5xx_pc_perfcounter_select |
| RB | 8 | - | RB_PERFCTR_RB_SEL_{} | RBBM_PERFCTR_RB_{}_LO / RBBM_PERFCTR_RB_{}_HI | a5xx_rb_perfcounter_select |
| RBBM | 4 | 0 | RBBM_PERFCTR_RBBM_SEL_{} | RBBM_PERFCTR_RBBM_{}_LO / RBBM_PERFCTR_RBBM_{}_HI | a5xx_rbbm_perfcounter_select |
| SP | 12 | 0 | SP_PERFCTR_SP_SEL_{} | RBBM_PERFCTR_SP_{}_LO / RBBM_PERFCTR_SP_{}_HI | a5xx_sp_perfcounter_select |
| TP | 8 | - | TPL1_PERFCTR_TP_SEL_{} | RBBM_PERFCTR_TP_{}_LO / RBBM_PERFCTR_TP_{}_HI | a5xx_tp_perfcounter_select |
| UCHE | 8 | - | UCHE_PERFCTR_UCHE_SEL_{} | RBBM_PERFCTR_UCHE_{}_LO / RBBM_PERFCTR_UCHE_{}_HI | a5xx_uche_perfcounter_select |
| VFD | 8 | - | VFD_PERFCTR_VFD_SEL_{} | RBBM_PERFCTR_VFD_{}_LO / RBBM_PERFCTR_VFD_{}_HI | a5xx_vfd_perfcounter_select |
| VPC | 4 | - | VPC_PERFCTR_VPC_SEL_{} | RBBM_PERFCTR_VPC_{}_LO / RBBM_PERFCTR_VPC_{}_HI | a5xx_vpc_perfcounter_select |
| VSC | 2 | - | VSC_PERFCTR_VSC_SEL_{} | RBBM_PERFCTR_VSC_{}_LO / RBBM_PERFCTR_VSC_{}_HI | a5xx_vsc_perfcounter_select |

