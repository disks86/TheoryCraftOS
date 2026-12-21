# PowerVR Volcanic: control stream and state word layouts (reference only)

Companion to [PowerVrRogue.md](PowerVrRogue.md). Generated from the Mesa csbgen XML files
`src/imagination/csbgen/volcanic/*.xml` (Mesa 27.0.0-devel, commit 3a97c266), in the same form as
[PowerVrRogue.ControlStream.md](PowerVrRogue.ControlStream.md) (read that file's introduction for the notation). These
are the layouts that differ for the Volcanic architecture (Mesa's AXM-8-256, BXM-8-256 entries). The Linux kernel driver
of this tree does not support any Volcanic core, so no firmware interface for these cores is described anywhere in this
document set; this file is reference material only (see the main document's Open gaps).

## `volcanic/cdm.xml` (prefix CDMCTRL)

Constants:

| Name | Value |
|------|------:|
| GUARD_SIZE_DEFAULT | 64 |

Enumerations:

| Enum | Values |
|------|--------|
| BLOCK_TYPE | COMPUTE_KERNEL=0, STREAM_LINK=1, STREAM_TERMINATE=2 |
| USC_TARGET | ALL=0, ANY=1 |
| SD_TYPE | NONE=0, PDS=1, USC=2 |

### KERNEL0 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:30 | block_type | BLOCK_TYPE | default COMPUTE_KERNEL |
| 29 | indirect_present | bool |  |
| 18:12 | usc_unified_size | uint |  |
| 11:7 | pds_temp_size | uint |  |
| 6:1 | pds_data_size | uint |  |
| 0 | usc_target | USC_TARGET |  |

### KERNEL1 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:4 | data_addr | address | address >> 4 |
| 3:2 | sd_type | SD_TYPE |  |

### KERNEL2 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:4 | code_addr | address | address >> 4 |

### KERNEL3 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:0 | workgroup_x | uint |  |

### KERNEL4 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:0 | workgroup_y | uint |  |

### KERNEL5 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:0 | workgroup_z | uint |  |

### KERNEL6 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 15:0 | indirect_addrmsb | address | address >> 32 |

### KERNEL7 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:2 | indirect_addrlsb | address | address >> 2 |

### KERNEL8 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:25 | max_instances | uint |  |

### KERNEL9 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 29:20 | workgroup_size_x | uint |  |
| 19:10 | workgroup_size_y | uint |  |
| 9:0 | workgroup_size_z | uint |  |

### KERNEL10 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|

### KERNEL11 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|

### KERNEL12 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|

### KERNEL13 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|

### STREAM_LINK0 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:30 | block_type | BLOCK_TYPE | default STREAM_LINK |
| 15:0 | link_addrmsb | address | address >> 32 |

### STREAM_LINK1 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:2 | link_addrlsb | address | address >> 2 |

### STREAM_TERMINATE (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:30 | block_type | BLOCK_TYPE | default STREAM_TERMINATE |

## `volcanic/ipf.xml` (prefix IPF)

Constants:

| Name | Value |
|------|------:|
| TILE_SIZE_PIXELS | 32 |
| CONTROL_STREAM_SIZE_DWORDS | 32 |
| ISP_VERTEX_XY_BIAS_VALUE | 4096 |

Enumerations:

| Enum | Values |
|------|--------|
| COMPRESSION_FORMAT | UNIQUE_1=0, ORIGIN_1_DELTA_1=1, ORIGIN_1_DELTA_2=2, ORIGIN_1_DELTA_3=3, ORIGIN_1_DELTA_4=4, ORIGIN_1_DELTA_5=5, ORIGIN_1_DELTA_6=6, ORIGIN_1_DELTA_7=7, RAW_BYTE=8, UNIQUE_2=9, ORIGIN_2_DELTA_1=10, ORIGIN_2_DELTA_2=11, ORIGIN_2_DELTA_3=12, ORIGIN_2_DELTA_4=13, ORIGIN_2_DELTA_5=14, ORIGIN_2_DELTA_6=15 |
| CS_MASK_FMT | INDEX=0, BYTE=1, BIT=2, FULL=3 |
| CS_TYPE | PRIM=0, LINK=2, TERM=3 |

### CONTROL_STREAM (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:30 | cs_type | CS_TYPE |  |
| 29:3 | cs_link | address | address >> 7 |

### PRIMITIVE_FORMAT (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:30 | cs_type | CS_TYPE |  |
| 28:26 | cs_isp_state_size | uint |  |
| 25:19 | cs_prim_total | uint |  |
| 18:17 | cs_mask_fmt | CS_MASK_FMT |  |
| 16 | cs_prim_base_pres | bool |  |
| 15:0 | cs_prim_base_offset | uint |  |

### PRIMITIVE_BASE (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:0 | cs_prim_base | address | address >> 2 |

### COMPRESSION_SIZE_WORD (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 27:22 | cs_tsp_comp_format_size | uint |  |
| 21:12 | cs_tsp_comp_table_size | uint |  |
| 11:0 | cs_tsp_comp_vertex_size | uint |  |

### ISP_COMPRESSION_WORD_0 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:28 | cf_isp_comp_fmt_z1 | COMPRESSION_FORMAT |  |
| 27:24 | cf_isp_comp_fmt_z0 | COMPRESSION_FORMAT |  |
| 23:20 | cf_isp_comp_fmt_y2 | COMPRESSION_FORMAT |  |
| 19:16 | cf_isp_comp_fmt_y1 | COMPRESSION_FORMAT |  |
| 15:12 | cf_isp_comp_fmt_y0 | COMPRESSION_FORMAT |  |
| 11:8 | cf_isp_comp_fmt_x2 | COMPRESSION_FORMAT |  |
| 7:4 | cf_isp_comp_fmt_x1 | COMPRESSION_FORMAT |  |
| 3:0 | cf_isp_comp_fmt_x0 | COMPRESSION_FORMAT |  |

### ISP_COMPRESSION_WORD_1 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 16 | vf_prim_msaa | bool |  |
| 15 | vf_prim_id_pres | bool |  |
| 14 | vf_vertex_clipped | bool |  |
| 13:8 | vf_vertex_total | uint |  |
| 7:4 | cf_isp_comp_fmt_z3 | COMPRESSION_FORMAT |  |
| 3:0 | cf_isp_comp_fmt_z2 | COMPRESSION_FORMAT |  |

### INDEX_DATA (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 30 | ix_edge_flag1_ab | bool |  |
| 29:24 | ix_index1_0 | uint |  |
| 23 | ix_bf_flag0 | bool |  |
| 22 | ix_edge_flag0_ca | bool |  |
| 21:16 | ix_index0_2 | uint |  |
| 14 | ix_edge_flag0_bc | bool |  |
| 13:8 | ix_index0_1 | uint |  |
| 6 | ix_edge_flag0_ab | bool |  |
| 5:0 | ix_index0_0 | uint |  |

### ISP_VERTEX_XY (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 23 | sign | bool |  |
| 22:8 | integer | uint |  |
| 7:0 | frac | uint |  |

### ISP_VERTEX_WORD_0 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:24 | y0 | uint |  |
| 23:0 | x0 | uint |  |

### ISP_VERTEX_WORD_1 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:16 | z0 | uint |  |
| 15:0 | y0 | uint | SHIFT=8 |

### ISP_VERTEX_WORD_2 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:16 | x1 | uint |  |
| 15:0 | z0 | uint | SHIFT=16 |

### ISP_VERTEX_WORD_3 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:8 | y1 | uint |  |
| 7:0 | x1 | uint | SHIFT=16 |

### ISP_VERTEX_WORD_4 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:0 | z1 | uint |  |

## `volcanic/lls.xml` (prefix LLS)

Constants:

| Name | Value |
|------|------:|
| CDM_CONTEXT_RESUME_BUFFER_SIZE | 72 |
| CDM_CONTEXT_RESUME_BUFFER_ALIGNMENT | 32 |
| TA_STATE_BUFFER_SIZE | 468 |
| TA_STATE_BUFFER_ALIGNMENT | 32 |
| USC_SHARED_REGS_BUFFER_SIZE | 16384 |
| USC_SHARED_REGS_BUFFER_ALIGNMENT | 32 |

## `volcanic/pbestate.xml` (prefix PBESTATE)

Enumerations:

| Enum | Values |
|------|--------|
| PACKMODE | U8U8U8U8=0x0, S8S8S8S8=0x1, A1R5G5B5=0x2, R5G5B5A1=0x3, A4R4G4B4=0x4, A8R3G3B2=0x5, U16U16U16U16=0x6, S16S16S16S16=0x7, F16F16F16F16=0x8, U32U32U32U32=0x9, S32S32S32S32=0xa, F32F32F32F32=0xb, A2R10B10G10=0xc, R10B10G10A2=0xd, A2F10F10F10=0xe, F10F10F10A2=0xf, U8U8U8=0x10, S8S8S8=0x11, R5G6B5=0x12, R5SG5SB6=0x13, B6G5SR5S=0x14, U16U16U16=0x15, S16S16S16=0x16, F16F16F16=0x17, U32U32U32=0x18, S32S32S32=0x19, F11F11F10=0x1a, F10F11F11=0x1b, F32F32F32=0x1d, U8U8=0x1e, S8S8=0x1f, U16U16=0x20, S16S16=0x21, F16F16=0x22, U32U32=0x23, S32S32=0x24, F32F32=0x25, U24ST8=0x26, ST8U24=0x27, U8=0x28, S8=0x29, U16=0x2a, S16=0x2b, F16=0x2c, U32=0x2d, S32=0x2e, F32=0x2f, ARGBV16_XR10=0x30, A2_XRBIAS_U10U10U10=0x31, U10U10U10_XRBIAS_A2=0x32 |
| SOURCE_FORMAT | F16_PER_CHANNEL=0, 8_OR_RAW_PER_CHANNEL=1 |
| SOURCE_POS | START_BIT0=0, START_BIT32=1, START_BIT64=2, START_BIT96=3 |

### STATE_WORD0 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31:0 | address_low | address | address >> 2 |

## `volcanic/pds.xml` (prefix PDSINST)

Enumerations:

| Enum | Values |
|------|--------|
| DOUTI_SHADEMODEL | FLAT_VERTEX0=0, FLAT_VERTEX1=1, FLAT_VERTEX2=2, GOURUAD=3 |
| DOUTI_SIZE | 1D=0, 2D=1, 3D=2, 4D=3 |
| DOUTU_SAMPLE_RATE | INSTANCE=0, SELECTIVE=1, FULL=2 |

### DOUT_FIELDS_DOUTD_SRC0 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 60:48 | doffset | uint |  |
| 47:0 | sbase | address | address >> 0 |

### DOUT_FIELDS_DOUTD_SRC1 (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 31 | last | bool |  |
| 30:28 | dest | uint |  |
| 11:0 | bsize | uint |  |

### DOUT_FIELDS_DOUTI_SRC (1 dword)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 27 | depthbias | bool |  |
| 26 | primitiveid | bool |  |
| 25:24 | shademodel | DOUTI_SHADEMODEL |  |
| 23 | pointsprite | bool |  |
| 22 | wraps | bool |  |
| 21 | wrapv | bool |  |
| 20 | wrapu | bool |  |
| 19:18 | size | DOUTI_SIZE |  |
| 17 | f16 | bool |  |
| 16 | perspective | bool |  |
| 15:8 | f32_offset | uint |  |
| 7:0 | f16_offset | uint |  |

## `volcanic/texstate.xml` (prefix TEXSTATE)

Enumerations:

| Enum | Values |
|------|--------|
| ADDRMODE | REPEAT=0, FLIP=1, CLAMP_TO_EDGE=2, FLIP_ONCE_THEN_CLAMP=3, CLAMP_TO_BORDER=4, OGL_CLAMP=5 |
| ANISOCTL | DISABLED=0, X2=1, X4=2, X8=3, X16=4 |
| CLAMP | INTEGER_BITS=4, FRACTIONAL_BITS=8 |
| CMP_MODE | NEVER=0, LESS=1, EQUAL=2, LESSEQUAL=3, GREATER=4, NOTEQUAL=5, GREATEREQUAL=6, ALWAYS=7 |
| DADJUST | MIN_UINT=0, ZERO_UINT=4095, MAX_UINT=8191, INTEGER_BITS=5, FRACTIONAL_BITS=8 |
| FILTER | POINT=0, LINEAR=1, BICUBIC=2 |
| FORMAT | U8=0, S8=1, A4R4G4B4=2, A8R3G3B2=3, A1R5G5B5=4, R5G6B5=5, R5sG5sB6=6, U8U8=7, S8S8=8, U16=9, S16=10, F16=11, U8U8U8U8=12, S8S8S8S8=13, A2R10B10G10=14, U16U16=15, S16S16=16, F16F16=17, F32=18, X8U8S8S8=20, X8U24=21, ST8U24=22, U8X24=23, U32=24, S32=25, SE9995=26, F11F11F10=27, F16F16F16F16=28, U16U16U16U16=29, S16S16S16S16=30, F16F16F16=31, U16U16U16=32, S16S16S16=33, F32F32=34, U32U32=35, S32S32=36, X24U8F32=37, X24X8F32=38, X24G8X32=39, YUV420_2PLANE=40, YVU420_2PLANE=41, YUV420_3PLANE=42, YVU420_3PLANE=43, U8U8U8=44, S8S8S8=45, A2F10F10F10=46, F32F32F32F32=47, U32U32U32U32=48, S32S32S32S32=49, F32F32F32=50, U32U32U32=51, S32S32S32=52, R5G5B5A1=53, B6G5sR5s=54, R10B10G10A2=55, X8S8S8U8=56, U24ST8=57, F10F11F11=58, VYUY=59, UYVY=60, YVYU=61, YUYV=62, F10F10F10A2=63, YUV420_2PLANE_MACRO_BLOCK=64, YVU420_2PLANE_MACRO_BLOCK=65, YVU8_422_2PLANE_PACK8=66, YVU8_444_2PLANE_PACK8=67, YVU10_444_1PLANE_PACK10=68, YVU10_422_2PLANE_PACK16=69, YVU10_420_2PLANE_PACK16=70, YVU10_444_2PLANE_PACK16=71, YUV8_422_2PLANE_PACK8=72, YUV8_444_3PLANE_PACK8=73, YUV10_444_3PLANE_PACK16=74, YVU10_420_2PLANE_PACK10=75, YUV10_420_2PLANE_PACK10=76, YVU10_422_2PLANE_PACK10=77, YUV10_422_2PLANE_PACK10=78, YUV10_444_3PLANE_PACK10=79, R8G8_B8G8=80, G8R8_G8B8=81, YVYU_IMPLIED_CSC=82, VYUY_IMPLIED_CSC=83, YUV10_420_2PLANE_PACK10_T=86, YVU10_420_2PLANE_PACK10_T=87, YUV8_420_2PLANE_PACK8_P=88, YVU8_420_2PLANE_PACK8_P=89, YUV8_420_2PLANE_PACK8_F=90, YVU8_420_2PLANE_PACK8_F=91, ASTC_4x4=94, ASTC_5x4=95, ASTC_5x5=96, ASTC_6x5=97, ASTC_6x6=98, ASTC_8x5=99, ASTC_8x6=100, ASTC_8x8=101, ASTC_10x5=102, ASTC_10x6=103, ASTC_10x8=104, ASTC_10x10=105, ASTC_12x10=106, ASTC_12x12=107, UBC1=108, UBC2=109, UBC3=110, UBC4=111, SBC4=112, UBC5=113, SBC5=114, UBC6=115, SBC6=116, UBC7=117, ETC2_RGB=118, ETC2A_RGBA=119, ETC2_PUNCHTHROUGHA=120, EAC_R11_UNSIGNED=121, EAC_R11_SIGNED=122, EAC_RG11_UNSIGNED=123, EAC_RG11_SIGNED=124 |
| SWIZ | SRCCHAN_0=0, SRCCHAN_1=1, SRCCHAN_2=2, SRCCHAN_3=3, SRC_ONE=4, SRC_ZERO=5 |
| TEXTYPE | 1D=0, 2D=1, 3D=2, CUBE=3, STRIDE=4, BUFFER_LOOKUP=5 |
| TWOCOMP_GAMMA | OFF=0, R=1, RG=3 |

### IMAGE_WORD0 (2 dwords)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 62:49 | height | uint |  |
| 48:35 | width | uint |  |
| 22:15 | texformat | FORMAT |  |
| 34:23 | minlod | uint |  |
| 14:12 | swiz0 | SWIZ |  |
| 11:9 | swiz1 | SWIZ |  |
| 8:6 | swiz2 | SWIZ |  |
| 5:3 | swiz3 | SWIZ |  |
| 2:0 | textype | TEXTYPE |  |

### IMAGE_WORD1 (2 dwords)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 62 | alpha_msb | bool |  |
| 61 | mipmaps_present | bool |  |
| 58:48 | depth | uint |  |
| 46 | border | bool |  |
| 45:0 | texaddr | address | address >> 2 |

### IMAGE_WORD2 (2 dwords)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 13:10 | num_mip_levels | uint |  |
| 5:4 | twocomp_gamma | TWOCOMP_GAMMA |  |
| 3:0 | baselevel | uint |  |

### STRIDE_IMAGE_WORD1 (2 dwords)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 62 | alpha_msb | bool |  |
| 61 | mipmaps_present | bool |  |
| 60:46 | stride | uint |  |
| 45:0 | texaddr | address | address >> 2 |

### SAMPLER_WORD0 (2 dwords)

| Bits | Field | Type | Notes |
|------|-------|------|-------|
| 63 | cemedge_dontfilter | bool |  |
| 59:57 | cmp_mode | CMP_MODE |  |
| 56 | non_normalized_coords | bool |  |
| 55 | lumakey_alphamult | bool |  |
| 54 | lumakey | bool |  |
| 53:51 | addrmode_w | ADDRMODE |  |
| 50:48 | addrmode_v | ADDRMODE |  |
| 47:45 | addrmode_u | ADDRMODE |  |
| 44 | mipfilter | bool |  |
| 43:42 | minfilter | FILTER |  |
| 41:40 | magfilter | FILTER |  |
| 39:37 | anisoctl | ANISOCTL |  |
| 36:25 | maxlod | CLAMP |  |
| 24:13 | minlod | CLAMP |  |
| 12:0 | dadjust | DADJUST |  |

