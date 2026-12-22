# AMD video codecs: decode message and IB-parameter layouts

Generated companion of [VideoCodecs.md](VideoCodecs.md). It lists, for the UVD decoder (`ruvd_*`), the VCN decoder
(`rvcn_*`) and the VCN unified-queue common packets, every constant and every memory structure that the
driver writes into a message buffer, an IB parameter package or a probability/scaling table, and that the
firmware reads back (feedback). Offsets are byte offsets from the start of the structure, computed with
natural alignment (no structure in these headers is packed unless marked so). Bit fields are given as bit
ranges inside the 32-bit unit at the listed offset, least significant bit first (little-endian, GCC layout).

Source headers (Mesa 3a97c266): `mesa/src/amd/common/ac_vcn.h`, `mesa/src/amd/common/ac_uvd_dec.h`,
`mesa/src/amd/common/ac_vcn_dec.h`.

Sizes that the firmware checks or that the kernel enforces: `ruvd_msg` is 3556 bytes (the kernel refuses a UVD
message buffer smaller than this), `rvcn_decode_buffer_t` is 132 bytes (the unified-queue decode buffer package
payload).

## Constants from `mesa/src/amd/common/ac_vcn.h`

| Name | Value |
|---|---|
| RADEON_VCN_ENGINE_INFO | (0x30000001) |
| RADEON_VCN_SIGNATURE | (0x30000002) |
| RADEON_VCN_ENGINE_TYPE_COMMON | (0x00000001) |
| RADEON_VCN_ENGINE_TYPE_ENCODE | (0x00000002) |
| RADEON_VCN_ENGINE_TYPE_DECODE | (0x00000003) |
| RADEON_VCN_ENGINE_INFO_SIZE | (0x00000010) |
| RADEON_VCN_SIGNATURE_SIZE | (0x00000010) |
| RADEON_VCN_IB_COMMON_OP_WRITEMEMORY | (0x33000001) |
| RADEON_VCN_IB_COMMON_OP_TIMESTAMP | (0x31000001) |
| RADEON_VCN_IB_COMMON_OP_RESOLVEINPUTPARAMLAYOUT | (0x31000007) |
| RADEON_VCN_RESOLVE_INPUT_PARAM_LAYOUT_TYPE_QPMAP_INT8 | 1 |
| RADEON_VCN_RESOLVE_INPUT_PARAM_LAYOUT_TYPE_QPMAP_INT16 | 2 |

## Constants from `mesa/src/amd/common/ac_uvd_dec.h`

| Name | Value |
|---|---|
| RUVD_PKT_TYPE_C | 0x3FFFFFFF |
| RUVD_PKT_COUNT_C | 0xC000FFFF |
| RUVD_PKT0_BASE_INDEX_C | 0xFFFF0000 |
| RUVD_GPCOM_VCPU_CMD | 0xEF0C |
| RUVD_GPCOM_VCPU_DATA0 | 0xEF10 |
| RUVD_GPCOM_VCPU_DATA1 | 0xEF14 |
| RUVD_ENGINE_CNTL | 0xEF18 |
| RUVD_GPCOM_VCPU_CMD_SOC15 | 0x2070c |
| RUVD_GPCOM_VCPU_DATA0_SOC15 | 0x20710 |
| RUVD_GPCOM_VCPU_DATA1_SOC15 | 0x20714 |
| RUVD_ENGINE_CNTL_SOC15 | 0x20718 |
| RUVD_CMD_MSG_BUFFER | 0x00000000 |
| RUVD_CMD_DPB_BUFFER | 0x00000001 |
| RUVD_CMD_DECODING_TARGET_BUFFER | 0x00000002 |
| RUVD_CMD_FEEDBACK_BUFFER | 0x00000003 |
| RUVD_CMD_SESSION_CONTEXT_BUFFER | 0x00000005 |
| RUVD_CMD_BITSTREAM_BUFFER | 0x00000100 |
| RUVD_CMD_ITSCALING_TABLE_BUFFER | 0x00000204 |
| RUVD_CMD_CONTEXT_BUFFER | 0x00000206 |
| RUVD_MSG_CREATE | 0 |
| RUVD_MSG_DECODE | 1 |
| RUVD_MSG_DESTROY | 2 |
| RUVD_CODEC_H264 | 0x00000000 |
| RUVD_CODEC_VC1 | 0x00000001 |
| RUVD_CODEC_MPEG2 | 0x00000003 |
| RUVD_CODEC_MPEG4 | 0x00000004 |
| RUVD_CODEC_H264_PERF | 0x00000007 |
| RUVD_CODEC_MJPEG | 0x00000008 |
| RUVD_CODEC_H265 | 0x00000010 |
| RUVD_TILE_LINEAR | 0x00000000 |
| RUVD_TILE_8X4 | 0x00000001 |
| RUVD_TILE_8X8 | 0x00000002 |
| RUVD_TILE_32AS8 | 0x00000003 |
| RUVD_ARRAY_MODE_LINEAR | 0x00000000 |
| RUVD_ARRAY_MODE_MACRO_LINEAR_MICRO_TILED | 0x00000001 |
| RUVD_ARRAY_MODE_1D_THIN | 0x00000002 |
| RUVD_ARRAY_MODE_2D_THIN | 0x00000004 |
| RUVD_ARRAY_MODE_MACRO_TILED_MICRO_LINEAR | 0x00000004 |
| RUVD_ARRAY_MODE_MACRO_TILED_MICRO_TILED | 0x00000005 |
| RUVD_H264_PROFILE_BASELINE | 0x00000000 |
| RUVD_H264_PROFILE_MAIN | 0x00000001 |
| RUVD_H264_PROFILE_HIGH | 0x00000002 |
| RUVD_H264_PROFILE_STEREO_HIGH | 0x00000003 |
| RUVD_H264_PROFILE_MVC | 0x00000004 |
| RUVD_VC1_PROFILE_SIMPLE | 0x00000000 |
| RUVD_VC1_PROFILE_MAIN | 0x00000001 |
| RUVD_VC1_PROFILE_ADVANCED | 0x00000002 |

## Constants from `mesa/src/amd/common/ac_vcn_dec.h`

| Name | Value |
|---|---|
| RDECODE_PKT_TYPE_C | 0x3FFFFFFF |
| RDECODE_PKT_COUNT_C | 0xC000FFFF |
| RDECODE_PKT0_BASE_INDEX_C | 0xFFFF0000 |
| RDECODE_IB_PARAM_DECODE_BUFFER | (0x00000001) |
| RDECODE_IB_PARAM_QUERY_BUFFER | (0x00000002) |
| RDECODE_IB_PARAM_PREDICATION_BUFFER | (0x00000003) |
| RDECODE_IB_PARAM_UMD_64BIT_FENCE | (0x00000005) |
| RDECODE_IB_PARAM_UMD_RECORD_TIMESTAMP | (0x00000006) |
| RDECODE_IB_PARAM_UMD_REPORT_EVENT_STATUS | (0x00000007) |
| RDECODE_IB_PARAM_UMD_COPY_MEMORY | (0x00000008) |
| RDECODE_IB_PARAM_UMD_WRITE_MEMORY | (0x00000009) |
| RDECODE_IB_PARAM_FEEDBACK_BUFFER | (0x0000000A) |
| RDECODE_IB_PARAM_DYNAMIC_REFLIST_BUFFER | (0x0000000C) |
| RDECODE_CMDBUF_FLAGS_MSG_BUFFER | (0x00000001) |
| RDECODE_CMDBUF_FLAGS_DPB_BUFFER | (0x00000002) |
| RDECODE_CMDBUF_FLAGS_BITSTREAM_BUFFER | (0x00000004) |
| RDECODE_CMDBUF_FLAGS_DECODING_TARGET_BUFFER | (0x00000008) |
| RDECODE_CMDBUF_FLAGS_FEEDBACK_BUFFER | (0x00000010) |
| RDECODE_CMDBUF_FLAGS_PICTURE_PARAM_BUFFER | (0x00000020) |
| RDECODE_CMDBUF_FLAGS_MB_CONTROL_BUFFER | (0x00000040) |
| RDECODE_CMDBUF_FLAGS_IDCT_COEF_BUFFER | (0x00000080) |
| RDECODE_CMDBUF_FLAGS_PREEMPT_BUFFER | (0x00000100) |
| RDECODE_CMDBUF_FLAGS_IT_SCALING_BUFFER | (0x00000200) |
| RDECODE_CMDBUF_FLAGS_SCALER_TARGET_BUFFER | (0x00000400) |
| RDECODE_CMDBUF_FLAGS_CONTEXT_BUFFER | (0x00000800) |
| RDECODE_CMDBUF_FLAGS_PROB_TBL_BUFFER | (0x00001000) |
| RDECODE_CMDBUF_FLAGS_QUERY_BUFFER | (0x00002000) |
| RDECODE_CMDBUF_FLAGS_PREDICATION_BUFFER | (0x00004000) |
| RDECODE_CMDBUF_FLAGS_SCLR_COEF_BUFFER | (0x00008000) |
| RDECODE_CMDBUF_FLAGS_RECORD_TIMESTAMP | (0x00010000) |
| RDECODE_CMDBUF_FLAGS_REPORT_EVENT_STATUS | (0x00020000) |
| RDECODE_CMDBUF_FLAGS_SUBSAMPLE_SIZE_INFO_BUFFER | (0x00040000) |
| RDECODE_CMDBUF_FLAGS_LUMA_HIST_BUFFER | (0x00080000) |
| RDECODE_CMDBUF_FLAGS_SESSION_CONTEXT_BUFFER | (0x00100000) |
| RDECODE_CMDBUF_FLAGS_REF_BUFFER | (0x00200000) |
| RDECODE_CMD_MSG_BUFFER | 0x00000000 |
| RDECODE_CMD_DPB_BUFFER | 0x00000001 |
| RDECODE_CMD_DECODING_TARGET_BUFFER | 0x00000002 |
| RDECODE_CMD_FEEDBACK_BUFFER | 0x00000003 |
| RDECODE_CMD_PROB_TBL_BUFFER | 0x00000004 |
| RDECODE_CMD_SESSION_CONTEXT_BUFFER | 0x00000005 |
| RDECODE_CMD_BITSTREAM_BUFFER | 0x00000100 |
| RDECODE_CMD_IT_SCALING_TABLE_BUFFER | 0x00000204 |
| RDECODE_CMD_CONTEXT_BUFFER | 0x00000206 |
| RDECODE_CMD_SUBSAMPLE | 0x00000700 |
| RDECODE_CMD_WRITE_MEMORY | 0x00000800 |
| RDECODE_MSG_CREATE | 0x00000000 |
| RDECODE_MSG_DECODE | 0x00000001 |
| RDECODE_MSG_DESTROY | 0x00000002 |
| RDECODE_CODEC_H264 | 0x00000000 |
| RDECODE_CODEC_VC1 | 0x00000001 |
| RDECODE_CODEC_MPEG2_VLD | 0x00000003 |
| RDECODE_CODEC_MPEG4 | 0x00000004 |
| RDECODE_CODEC_H264_PERF | 0x00000007 |
| RDECODE_CODEC_JPEG | 0x00000008 |
| RDECODE_CODEC_H265 | 0x00000010 |
| RDECODE_CODEC_VP9 | 0x00000011 |
| RDECODE_CODEC_AV1 | 0x00000013 |
| RDECODE_MESSAGE_HEVC_DIRECT_REF_LIST | 0x00000015 |
| RDECODE_ARRAY_MODE_LINEAR | 0x00000000 |
| RDECODE_ARRAY_MODE_MACRO_LINEAR_MICRO_TILED | 0x00000001 |
| RDECODE_ARRAY_MODE_1D_THIN | 0x00000002 |
| RDECODE_ARRAY_MODE_2D_THIN | 0x00000004 |
| RDECODE_ARRAY_MODE_MACRO_TILED_MICRO_LINEAR | 0x00000004 |
| RDECODE_ARRAY_MODE_MACRO_TILED_MICRO_TILED | 0x00000005 |
| RDECODE_ARRAY_MODE_ADDRLIB_SEL_GFX10 | 0x00000000 |
| RDECODE_ARRAY_MODE_ADDRLIB_SEL_GFX9 | 0x00000001 |
| RDECODE_ARRAY_MODE_ADDRLIB_SEL_GFX8 | 0x00000002 |
| RDECODE_ARRAY_MODE_ADDRLIB_SEL_GFX11 | 0x00000003 |
| RDECODE_H264_PROFILE_BASELINE | 0x00000000 |
| RDECODE_H264_PROFILE_MAIN | 0x00000001 |
| RDECODE_H264_PROFILE_HIGH | 0x00000002 |
| RDECODE_H264_PROFILE_STEREO_HIGH | 0x00000003 |
| RDECODE_H264_PROFILE_MVC | 0x00000004 |
| RDECODE_VC1_PROFILE_SIMPLE | 0x00000000 |
| RDECODE_VC1_PROFILE_MAIN | 0x00000001 |
| RDECODE_VC1_PROFILE_ADVANCED | 0x00000002 |
| RDECODE_SW_MODE_LINEAR | 0x00000000 |
| RDECODE_256B_S | 0x00000001 |
| RDECODE_256B_D | 0x00000002 |
| RDECODE_4KB_S | 0x00000005 |
| RDECODE_4KB_D | 0x00000006 |
| RDECODE_64KB_S | 0x00000009 |
| RDECODE_64KB_D | 0x0000000A |
| RDECODE_4KB_S_X | 0x00000015 |
| RDECODE_4KB_D_X | 0x00000016 |
| RDECODE_64KB_S_X | 0x00000019 |
| RDECODE_64KB_D_X | 0x0000001A |
| RDECODE_VCN5_256B_D | 0x00000001 |
| RDECODE_TILE_LINEAR | 0x00000000 |
| RDECODE_TILE_8X4 | 0x00000001 |
| RDECODE_TILE_8X8 | 0x00000002 |
| RDECODE_TILE_32AS8 | 0x00000003 |
| RDECODE_MESSAGE_NOT_SUPPORTED | 0x00000000 |
| RDECODE_MESSAGE_CREATE | 0x00000001 |
| RDECODE_MESSAGE_DECODE | 0x00000002 |
| RDECODE_MESSAGE_DRM | 0x00000003 |
| RDECODE_MESSAGE_AVC | 0x00000006 |
| RDECODE_MESSAGE_VC1 | 0x00000007 |
| RDECODE_MESSAGE_MPEG2_VLD | 0x0000000A |
| RDECODE_MESSAGE_MPEG4_ASP_VLD | 0x0000000B |
| RDECODE_MESSAGE_HEVC | 0x0000000D |
| RDECODE_MESSAGE_VP9 | 0x0000000E |
| RDECODE_MESSAGE_DYNAMIC_DPB | 0x00000010 |
| RDECODE_MESSAGE_AV1 | 0x00000011 |
| RDECODE_MESSAGE_DRM_KEYBLOB | 0x00000014 |
| RDECODE_FEEDBACK_PROFILING | 0x00000001 |
| RDECODE_SPS_INFO_H264_DIRECT_8X8_INFERENCE_FLAG_SHIFT | 0 |
| RDECODE_SPS_INFO_H264_MB_ADAPTIVE_FRAME_FIELD_FLAG_SHIFT | 1 |
| RDECODE_SPS_INFO_H264_FRAME_MBS_ONLY_FLAG_SHIFT | 2 |
| RDECODE_SPS_INFO_H264_DELTA_PIC_ORDER_ALWAYS_ZERO_FLAG_SHIFT | 3 |
| RDECODE_SPS_INFO_H264_GAPS_IN_FRAME_NUM_VALUE_ALLOWED_FLAG_SHIFT | 5 |
| RDECODE_SPS_INFO_H264_EXTENSION_SUPPORT_FLAG_SHIFT | 7 |
| RDECODE_VP9_PROBS_DATA_SIZE | 2304 |
| RDECODE_FLAGS_USE_DYNAMIC_DPB_MASK | 0x00000001 |
| RDECODE_FLAGS_USE_PAL_MASK | 0x00000008 |
| RDECODE_FLAGS_LOW_LATENCY_MASK | 0x00000080 |
| RDECODE_FLAGS_DPB_RESIZE_MASK | 0x00000100 |
| RDECODE_FLAGS_UNIFIED_DT_MASK | 0x00000200 |
| mmUVD_JPEG_CNTL | 0x0200 |
| mmUVD_JPEG_CNTL_BASE_IDX | 1 |
| mmUVD_JPEG_RB_BASE | 0x0201 |
| mmUVD_JPEG_RB_BASE_BASE_IDX | 1 |
| mmUVD_JPEG_RB_WPTR | 0x0202 |
| mmUVD_JPEG_RB_WPTR_BASE_IDX | 1 |
| mmUVD_JPEG_RB_RPTR | 0x0203 |
| mmUVD_JPEG_RB_RPTR_BASE_IDX | 1 |
| mmUVD_JPEG_RB_SIZE | 0x0204 |
| mmUVD_JPEG_RB_SIZE_BASE_IDX | 1 |
| mmUVD_JPEG_TIER_CNTL2 | 0x021a |
| mmUVD_JPEG_TIER_CNTL2_BASE_IDX | 1 |
| mmUVD_JPEG_UV_TILING_CTRL | 0x021c |
| mmUVD_JPEG_UV_TILING_CTRL_BASE_IDX | 1 |
| mmUVD_JPEG_TILING_CTRL | 0x021e |
| mmUVD_JPEG_TILING_CTRL_BASE_IDX | 1 |
| mmUVD_JPEG_OUTBUF_RPTR | 0x0220 |
| mmUVD_JPEG_OUTBUF_RPTR_BASE_IDX | 1 |
| mmUVD_JPEG_OUTBUF_WPTR | 0x0221 |
| mmUVD_JPEG_OUTBUF_WPTR_BASE_IDX | 1 |
| mmUVD_JPEG_PITCH | 0x0222 |
| mmUVD_JPEG_PITCH_BASE_IDX | 1 |
| mmUVD_JPEG_INT_EN | 0x0229 |
| mmUVD_JPEG_INT_EN_BASE_IDX | 1 |
| mmUVD_JPEG_UV_PITCH | 0x022b |
| mmUVD_JPEG_UV_PITCH_BASE_IDX | 1 |
| mmUVD_JPEG_INDEX | 0x023e |
| mmUVD_JPEG_INDEX_BASE_IDX | 1 |
| mmUVD_JPEG_DATA | 0x023f |
| mmUVD_JPEG_DATA_BASE_IDX | 1 |
| mmUVD_LMI_JPEG_WRITE_64BIT_BAR_HIGH | 0x0438 |
| mmUVD_LMI_JPEG_WRITE_64BIT_BAR_HIGH_BASE_IDX | 1 |
| mmUVD_LMI_JPEG_WRITE_64BIT_BAR_LOW | 0x0439 |
| mmUVD_LMI_JPEG_WRITE_64BIT_BAR_LOW_BASE_IDX | 1 |
| mmUVD_LMI_JPEG_READ_64BIT_BAR_HIGH | 0x045a |
| mmUVD_LMI_JPEG_READ_64BIT_BAR_HIGH_BASE_IDX | 1 |
| mmUVD_LMI_JPEG_READ_64BIT_BAR_LOW | 0x045b |
| mmUVD_LMI_JPEG_READ_64BIT_BAR_LOW_BASE_IDX | 1 |
| mmUVD_CTX_INDEX | 0x0528 |
| mmUVD_CTX_INDEX_BASE_IDX | 1 |
| mmUVD_CTX_DATA | 0x0529 |
| mmUVD_CTX_DATA_BASE_IDX | 1 |
| mmUVD_SOFT_RESET | 0x05a0 |
| mmUVD_SOFT_RESET_BASE_IDX | 1 |
| vcnipUVD_JPEG_DEC_SOFT_RST | 0x402f |
| vcnipUVD_JRBC_IB_COND_RD_TIMER | 0x408e |
| vcnipUVD_JRBC_IB_REF_DATA | 0x408f |
| vcnipUVD_LMI_JPEG_READ_64BIT_BAR_HIGH | 0x40e1 |
| vcnipUVD_LMI_JPEG_READ_64BIT_BAR_LOW | 0x40e0 |
| vcnipUVD_JPEG_RB_BASE | 0x4001 |
| vcnipUVD_JPEG_RB_SIZE | 0x4004 |
| vcnipUVD_JPEG_RB_WPTR | 0x4002 |
| vcnipUVD_JPEG_PITCH | 0x401f |
| vcnipUVD_JPEG_UV_PITCH | 0x4020 |
| vcnipJPEG_DEC_ADDR_MODE | 0x4027 |
| vcnipJPEG_DEC_Y_GFX10_TILING_SURFACE | 0x4024 |
| vcnipJPEG_DEC_UV_GFX10_TILING_SURFACE | 0x4025 |
| vcnipUVD_LMI_JPEG_WRITE_64BIT_BAR_HIGH | 0x40e3 |
| vcnipUVD_LMI_JPEG_WRITE_64BIT_BAR_LOW | 0x40e2 |
| vcnipUVD_JPEG_INDEX | 0x402c |
| vcnipUVD_JPEG_DATA | 0x402d |
| vcnipUVD_JPEG_TIER_CNTL2 | 0x400f |
| vcnipUVD_JPEG_OUTBUF_RPTR | 0x401e |
| vcnipUVD_JPEG_OUTBUF_CNTL | 0x401c |
| vcnipUVD_JPEG_INT_EN | 0x400a |
| vcnipUVD_JPEG_CNTL | 0x4000 |
| vcnipUVD_JPEG_RB_RPTR | 0x4003 |
| vcnipUVD_JPEG_OUTBUF_WPTR | 0x401d |
| vcnipUVD_JPEG_DEC_SOFT_RST_1 | 0x4051 |
| vcnipUVD_JPEG_PITCH_1 | 0x4043 |
| vcnipUVD_JPEG_UV_PITCH_1 | 0x4044 |
| vcnipJPEG_DEC_ADDR_MODE_1 | 0x404B |
| vcnipUVD_JPEG_TIER_CNTL2_1 | 0x400E |
| vcnipUVD_JPEG_OUTBUF_CNTL_1 | 0x4040 |
| vcnipUVD_JPEG_OUTBUF_WPTR_1 | 0x4041 |
| vcnipUVD_JPEG_OUTBUF_RPTR_1 | 0x4042 |
| vcnipUVD_JPEG_LUMA_BASE0_0 | 0x41C0 |
| vcnipUVD_JPEG_CHROMA_BASE0_0 | 0x41C1 |
| vcnipUVD_JPEG_CHROMAV_BASE0_0 | 0x41C2 |
| vcnipJPEG_DEC_Y_GFX10_TILING_SURFACE_1 | 0x4048 |
| vcnipJPEG_DEC_UV_GFX10_TILING_SURFACE_1 | 0x4049 |
| vcnipUVD_LMI_JPEG_WRITE_64BIT_BAR_HIGH_1 | 0x40B5 |
| vcnipUVD_LMI_JPEG_WRITE_64BIT_BAR_LOW_1 | 0x40B4 |
| vcnipUVD_LMI_JPEG_READ_64BIT_BAR_HIGH_1 | 0x40B3 |
| vcnipUVD_LMI_JPEG_READ_64BIT_BAR_LOW_1 | 0x40B2 |
| vcnipUVD_JPEG_ROI_CROP_POS_START | 0x401B |
| vcnipUVD_JPEG_ROI_CROP_POS_STRIDE | 0x401C |
| vcnipUVD_JPEG_INT_STAT | 0x400B |
| vcnipUVD_JPEG_FC_SPS_INFO | 0x4052 |
| vcnipUVD_JPEG_SPS_INFO | 0x4006 |
| vcnipUVD_JPEG_FC_R_COEF | 0x4018 |
| vcnipUVD_JPEG_FC_G_COEF | 0x4019 |
| vcnipUVD_JPEG_FC_B_COEF | 0x401A |
| vcnipUVD_JPEG_FC_VUP_COEF_CNTL0 | 0x4010 |
| vcnipUVD_JPEG_FC_VUP_COEF_CNTL1 | 0x4011 |
| vcnipUVD_JPEG_FC_VUP_COEF_CNTL2 | 0x4012 |
| vcnipUVD_JPEG_FC_VUP_COEF_CNTL3 | 0x4013 |
| vcnipUVD_JPEG_FC_HUP_COEF_CNTL0 | 0x4014 |
| vcnipUVD_JPEG_FC_HUP_COEF_CNTL1 | 0x4015 |
| vcnipUVD_JPEG_FC_HUP_COEF_CNTL2 | 0x4016 |
| vcnipUVD_JPEG_FC_HUP_COEF_CNTL3 | 0x4017 |
| vcnipUVD_JPEG_FC_TMEOUT_CNT | 0x4183 |
| vcnipUVD_JPEG_SPS1_INFO | 0x4007 |
| UVD_BASE_INST0_SEG0 | 0x00007800 |
| UVD_BASE_INST0_SEG1 | 0x00007E00 |
| UVD_BASE_INST0_SEG2 | 0 |
| UVD_BASE_INST0_SEG3 | 0 |
| UVD_BASE_INST0_SEG4 | 0 |
| COND0 | 0 |
| COND1 | 1 |
| COND2 | 2 |
| COND3 | 3 |
| COND4 | 4 |
| COND5 | 5 |
| COND6 | 6 |
| COND7 | 7 |
| TYPE0 | 0 |
| TYPE1 | 1 |
| TYPE2 | 2 |
| TYPE3 | 3 |
| TYPE4 | 4 |
| TYPE5 | 5 |
| TYPE6 | 6 |
| TYPE7 | 7 |
| RDECODE_FRAME_HDR_INFO_VP9_USE_FRAME_SIZE_AS_OFFSET_SHIFT | (15) |
| RDECODE_FRAME_HDR_INFO_VP9_USE_UNCOMPRESSED_HEADER_SHIFT | (14) |
| RDECODE_FRAME_HDR_INFO_VP9_USE_PREV_IN_FIND_MV_REFS_SHIFT | (13) |
| RDECODE_FRAME_HDR_INFO_VP9_MODE_REF_DELTA_UPDATE_SHIFT | (12) |
| RDECODE_FRAME_HDR_INFO_VP9_MODE_REF_DELTA_ENABLED_SHIFT | (11) |
| RDECODE_FRAME_HDR_INFO_VP9_SEGMENTATION_UPDATE_DATA_SHIFT | (10) |
| RDECODE_FRAME_HDR_INFO_VP9_SEGMENTATION_TEMPORAL_UPDATE_SHIFT | (9) |
| RDECODE_FRAME_HDR_INFO_VP9_SEGMENTATION_UPDATE_MAP_SHIFT | (8) |
| RDECODE_FRAME_HDR_INFO_VP9_SEGMENTATION_ENABLED_SHIFT | (7) |
| RDECODE_FRAME_HDR_INFO_VP9_FRAME_PARALLEL_DECODING_MODE_SHIFT | (6) |
| RDECODE_FRAME_HDR_INFO_VP9_REFRESH_FRAME_CONTEXT_SHIFT | (5) |
| RDECODE_FRAME_HDR_INFO_VP9_ALLOW_HIGH_PRECISION_MV_SHIFT | (4) |
| RDECODE_FRAME_HDR_INFO_VP9_INTRA_ONLY_SHIFT | (3) |
| RDECODE_FRAME_HDR_INFO_VP9_ERROR_RESILIENT_MODE_SHIFT | (2) |
| RDECODE_FRAME_HDR_INFO_VP9_FRAME_TYPE_SHIFT | (1) |
| RDECODE_FRAME_HDR_INFO_VP9_SHOW_EXISTING_FRAME_SHIFT | (0) |
| RDECODE_FRAME_HDR_INFO_VP9_USE_FRAME_SIZE_AS_OFFSET_MASK | (0x00008000) |
| RDECODE_FRAME_HDR_INFO_VP9_USE_UNCOMPRESSED_HEADER_MASK | (0x00004000) |
| RDECODE_FRAME_HDR_INFO_VP9_USE_PREV_IN_FIND_MV_REFS_MASK | (0x00002000) |
| RDECODE_FRAME_HDR_INFO_VP9_MODE_REF_DELTA_UPDATE_MASK | (0x00001000) |
| RDECODE_FRAME_HDR_INFO_VP9_MODE_REF_DELTA_ENABLED_MASK | (0x00000800) |
| RDECODE_FRAME_HDR_INFO_VP9_SEGMENTATION_UPDATE_DATA_MASK | (0x00000400) |
| RDECODE_FRAME_HDR_INFO_VP9_SEGMENTATION_TEMPORAL_UPDATE_MASK | (0x00000200) |
| RDECODE_FRAME_HDR_INFO_VP9_SEGMENTATION_UPDATE_MAP_MASK | (0x00000100) |
| RDECODE_FRAME_HDR_INFO_VP9_SEGMENTATION_ENABLED_MASK | (0x00000080) |
| RDECODE_FRAME_HDR_INFO_VP9_FRAME_PARALLEL_DECODING_MODE_MASK | (0x00000040) |
| RDECODE_FRAME_HDR_INFO_VP9_REFRESH_FRAME_CONTEXT_MASK | (0x00000020) |
| RDECODE_FRAME_HDR_INFO_VP9_ALLOW_HIGH_PRECISION_MV_MASK | (0x00000010) |
| RDECODE_FRAME_HDR_INFO_VP9_INTRA_ONLY_MASK | (0x00000008) |
| RDECODE_FRAME_HDR_INFO_VP9_ERROR_RESILIENT_MODE_MASK | (0x00000004) |
| RDECODE_FRAME_HDR_INFO_VP9_FRAME_TYPE_MASK | (0x00000002) |
| RDECODE_FRAME_HDR_INFO_VP9_SHOW_EXISTING_FRAME_MASK | (0x00000001) |
| DRM_CMD_KEY_SHIFT | 0 |
| DRM_CMD_CNT_KEY_SHIFT | 1 |
| DRM_CMD_CNT_DATA_SHIFT | 2 |
| DRM_CMD_OFFSET_SHIFT | 3 |
| DRM_CMD_SESSION_SEL_SHIFT | 4 |
| DRM_CMD_UNWRAP_KEY_SHIFT | 8 |
| DRM_CMD_GEN_MASK_SHIFT | 9 |
| DRM_CMD_ALGORITHM_SHIFT | 10 |
| DRM_CMD_BYTE_MASK_SHIFT | 16 |
| DRM_CMD_DRM_BYPASS_SHIFT | 31 |
| DRM_CMD_KEY_MASK | (0x00000001) |
| DRM_CMD_CNT_KEY_MASK | (0x00000002) |
| DRM_CMD_CNT_DATA_MASK | (0x00000004) |
| DRM_CMD_OFFSET_MASK | (0x00000008) |
| DRM_CMD_SESSION_SEL_MASK | (0x000000F0) |
| DRM_CMD_UNWRAP_KEY_MASK | (0x00000100) |
| DRM_CMD_GEN_MASK_MASK | (0x00000200) |
| DRM_CMD_ALGORITHM_MASK | (0x00000C00) |
| DRM_CMD_BYTE_MASK_MASK | (0x00FF0000) |
| DRM_CMD_DRM_BYPASS_MASK | (0x80000000) |
| DRM_CNTL_CENC_ENABLE_SHIFT | (0) |
| DRM_CNTL_ENC_BYTECNT_SHIFT | (6) |
| DRM_CNTL_CLR_BYTECNT_SHIFT | (16) |
| DRM_CNTL_BYPASS_SHIFT | (24) |
| DRM_CNTL_PARTIAL_MODE_SHIFT | (25) |
| DRM_CNTL_OFFSET_MODE_SHIFT | (26) |
| DRM_CNTL_HEADER_MODE_SHIFT | (27) |
| DRM_CNTL_HEADER_BYTECNT_SHIFT | (28) |
| DRM_CNTL_ENC_BYTECNT_MASK | (0x00000FC0) |
| DRM_CNTL_CLR_BYTECNT_MASK | (0x003F0000) |
| DRM_CNTL_BYPASS_MASK | (0x01000000) |
| DRM_CNTL_PARTIAL_MODE_MASK | (0x02000000) |
| DRM_CNTL_OFFSET_MODE_MASK | (0x04000000) |
| DRM_CNTL_HEADER_MODE_MASK | (0x08000000) |
| DRM_CNTL_HEADER_BYTECNT_MASK | (0xF0000000) |
| SAMU_DRM_DISABLE | 0x00000000 |
| SAMU_DRM_ENABLE | 0x00000001 |
| RDECODE_FRAME_HDR_INFO_AV1_DISABLE_REF_FRAME_MVS_SHIFT | (31) |
| RDECODE_FRAME_HDR_INFO_AV1_SKIP_REFERENCE_UPDATE_SHIFT | (30) |
| RDECODE_FRAME_HDR_INFO_AV1_SWITCHABLE_SKIP_MODE_SHIFT | (29) |
| RDECODE_FRAME_HDR_INFO_AV1_DELTA_LF_MULTI_SHIFT | (28) |
| RDECODE_FRAME_HDR_INFO_AV1_SEGMENTATION_TEMPORAL_UPDATE_SHIFT | (27) |
| RDECODE_FRAME_HDR_INFO_AV1_SEGMENTATION_UPDATE_MAP_SHIFT | (26) |
| RDECODE_FRAME_HDR_INFO_AV1_SEGMENTATION_ENABLED_SHIFT | (25) |
| RDECODE_FRAME_HDR_INFO_AV1_REDUCED_TX_SET_USED_SHIFT | (24) |
| RDECODE_FRAME_HDR_INFO_AV1_DELTA_LF_PRESENT_FLAG_SHIFT | (23) |
| RDECODE_FRAME_HDR_INFO_AV1_DELTA_Q_PRESENT_FLAG_SHIFT | (22) |
| RDECODE_FRAME_HDR_INFO_AV1_MODE_REF_DELTA_UPDATE_SHIFT | (21) |
| RDECODE_FRAME_HDR_INFO_AV1_MODE_REF_DELTA_ENABLED_SHIFT | (20) |
| RDECODE_FRAME_HDR_INFO_AV1_CUR_FRAME_FORCE_INTEGER_MV_SHIFT | (19) |
| RDECODE_FRAME_HDR_INFO_AV1_ALLOW_SCREEN_CONTENT_TOOLS_SHIFT | (18) |
| RDECODE_FRAME_HDR_INFO_AV1_ALLOW_REF_FRAME_MVS_SHIFT | (17) |
| RDECODE_FRAME_HDR_INFO_AV1_ENABLE_JNT_COMP_SHIFT | (16) |
| RDECODE_FRAME_HDR_INFO_AV1_ENABLE_ORDER_HINT_SHIFT | (15) |
| RDECODE_FRAME_HDR_INFO_AV1_ENABLE_DUAL_FILTER_SHIFT | (14) |
| RDECODE_FRAME_HDR_INFO_AV1_ALLOW_WARPED_MOTION_SHIFT | (13) |
| RDECODE_FRAME_HDR_INFO_AV1_ENABLE_MASKED_COMPOUND_SHIFT | (12) |
| RDECODE_FRAME_HDR_INFO_AV1_ENABLE_INTERINTRA_COMPOUND_SHIFT | (11) |
| RDECODE_FRAME_HDR_INFO_AV1_ENABLE_INTRA_EDGE_FILTER_SHIFT | (10) |
| RDECODE_FRAME_HDR_INFO_AV1_ENABLE_FILTER_INTRA_SHIFT | (9) |
| RDECODE_FRAME_HDR_INFO_AV1_USING_QMATRIX_SHIFT | (8) |
| RDECODE_FRAME_HDR_INFO_AV1_SKIP_MODE_FLAG_SHIFT | (7) |
| RDECODE_FRAME_HDR_INFO_AV1_MONOCHROME_SHIFT | (6) |
| RDECODE_FRAME_HDR_INFO_AV1_ALLOW_HIGH_PRECISION_MV_SHIFT | (5) |
| RDECODE_FRAME_HDR_INFO_AV1_ALLOW_INTRABC_SHIFT | (4) |
| RDECODE_FRAME_HDR_INFO_AV1_INTRA_ONLY_SHIFT | (3) |
| RDECODE_FRAME_HDR_INFO_AV1_REFRESH_FRAME_CONTEXT_SHIFT | (2) |
| RDECODE_FRAME_HDR_INFO_AV1_DISABLE_CDF_UPDATE_SHIFT | (1) |
| RDECODE_FRAME_HDR_INFO_AV1_SHOW_FRAME_SHIFT | (0) |
| RDECODE_FRAME_HDR_INFO_AV1_DISABLE_REF_FRAME_MVS_MASK | (0x80000000) |
| RDECODE_FRAME_HDR_INFO_AV1_SKIP_REFERENCE_UPDATE_MASK | (0x40000000) |
| RDECODE_FRAME_HDR_INFO_AV1_SWITCHABLE_SKIP_MODE_MASK | (0x20000000) |
| RDECODE_FRAME_HDR_INFO_AV1_DELTA_LF_MULTI_MASK | (0x10000000) |
| RDECODE_FRAME_HDR_INFO_AV1_SEGMENTATION_TEMPORAL_UPDATE_MASK | (0x08000000) |
| RDECODE_FRAME_HDR_INFO_AV1_SEGMENTATION_UPDATE_MAP_MASK | (0x04000000) |
| RDECODE_FRAME_HDR_INFO_AV1_SEGMENTATION_ENABLED_MASK | (0x02000000) |
| RDECODE_FRAME_HDR_INFO_AV1_REDUCED_TX_SET_USED_MASK | (0x01000000) |
| RDECODE_FRAME_HDR_INFO_AV1_DELTA_LF_PRESENT_FLAG_MASK | (0x00800000) |
| RDECODE_FRAME_HDR_INFO_AV1_DELTA_Q_PRESENT_FLAG_MASK | (0x00400000) |
| RDECODE_FRAME_HDR_INFO_AV1_MODE_REF_DELTA_UPDATE_MASK | (0x00200000) |
| RDECODE_FRAME_HDR_INFO_AV1_MODE_REF_DELTA_ENABLED_MASK | (0x00100000) |
| RDECODE_FRAME_HDR_INFO_AV1_CUR_FRAME_FORCE_INTEGER_MV_MASK | (0x00080000) |
| RDECODE_FRAME_HDR_INFO_AV1_ALLOW_SCREEN_CONTENT_TOOLS_MASK | (0x00040000) |
| RDECODE_FRAME_HDR_INFO_AV1_ALLOW_REF_FRAME_MVS_MASK | (0x00020000) |
| RDECODE_FRAME_HDR_INFO_AV1_ENABLE_JNT_COMP_MASK | (0x00010000) |
| RDECODE_FRAME_HDR_INFO_AV1_ENABLE_ORDER_HINT_MASK | (0x00008000) |
| RDECODE_FRAME_HDR_INFO_AV1_ENABLE_DUAL_FILTER_MASK | (0x00004000) |
| RDECODE_FRAME_HDR_INFO_AV1_ALLOW_WARPED_MOTION_MASK | (0x00002000) |
| RDECODE_FRAME_HDR_INFO_AV1_ENABLE_MASKED_COMPOUND_MASK | (0x00001000) |
| RDECODE_FRAME_HDR_INFO_AV1_ENABLE_INTERINTRA_COMPOUND_MASK | (0x00000800) |
| RDECODE_FRAME_HDR_INFO_AV1_ENABLE_INTRA_EDGE_FILTER_MASK | (0x00000400) |
| RDECODE_FRAME_HDR_INFO_AV1_ENABLE_FILTER_INTRA_MASK | (0x00000200) |
| RDECODE_FRAME_HDR_INFO_AV1_USING_QMATRIX_MASK | (0x00000100) |
| RDECODE_FRAME_HDR_INFO_AV1_SKIP_MODE_FLAG_MASK | (0x00000080) |
| RDECODE_FRAME_HDR_INFO_AV1_MONOCHROME_MASK | (0x00000040) |
| RDECODE_FRAME_HDR_INFO_AV1_ALLOW_HIGH_PRECISION_MV_MASK | (0x00000020) |
| RDECODE_FRAME_HDR_INFO_AV1_ALLOW_INTRABC_MASK | (0x00000010) |
| RDECODE_FRAME_HDR_INFO_AV1_INTRA_ONLY_MASK | (0x00000008) |
| RDECODE_FRAME_HDR_INFO_AV1_REFRESH_FRAME_CONTEXT_MASK | (0x00000004) |
| RDECODE_FRAME_HDR_INFO_AV1_DISABLE_CDF_UPDATE_MASK | (0x00000002) |
| RDECODE_FRAME_HDR_INFO_AV1_SHOW_FRAME_MASK | (0x00000001) |
| RDECODE_AV1_VER_0 | 0 |
| RDECODE_AV1_VER_1 | 1 |
| RDECODE_AV1_VER_2 | 2 |

## Packet and field macros (function-like, from `ac_uvd_dec.h` and `ac_vcn_dec.h`)

The constant tables above list object-like macros only. The headers also define these parameterised encoders; the field positions
are facts the packet builders depend on. "Mask" is applied to the argument before the shift.

Type-0/type-2 register packets (identical in both headers, `RUVD_*` in `ac_uvd_dec.h`, `RDECODE_*` in `ac_vcn_dec.h`):

| Field | Bits | Argument mask | Setter / getter |
|---|---|---|---|
| packet type | 31:30 | 0x3 | `*_PKT_TYPE_S(x)`, `*_PKT_TYPE_G(x)` |
| count | 29:16 | 0x3FFF | `*_PKT_COUNT_S(x)`, `*_PKT_COUNT_G(x)` |
| base register index | 15:0 | 0xFFFF | `*_PKT0_BASE_INDEX_S(x)`, `*_PKT0_BASE_INDEX_G(x)` |

- `RUVD_PKT0(index, count)` / `RDECODE_PKT0(index, count)`: type 0, base index `index`, count field `count` (the drivers pass 0:
  one register write follows).
- `RUVD_PKT2()` / `RDECODE_PKT2()`: type 2 with every other bit 0 (a filler packet, 0x80000000).

JPEG packets (`ac_vcn_dec.h`):

| Field | Bits | Argument mask | Macro |
|---|---|---|---|
| register | 17:0 | 0x3FFFF | `RDECODE_PKT_REG_J(x)` |
| reserved | 23:18 | 0x3F | `RDECODE_PKT_RES_J(x)` (always 0 in `RDECODE_PKTJ`) |
| condition | 27:24 | 0xF | `RDECODE_PKT_COND_J(x)` |
| type | 31:28 | 0xF | `RDECODE_PKT_TYPE_J(x)` |

`RDECODE_PKTJ(reg, cond, type)` ORs the four fields with reserved = 0. `SOC15_REG_ADDR(reg)` = `UVD_BASE_INST0_SEG1` (0x7E00) + `reg`:
the absolute dword address of a VCN register from its segment-1 offset, as written into JPEG packets.

UVD surface tile configuration word (`ac_uvd_dec.h`, written into the decode message's tiling field on GFX6-GFX8):

| Field | Bits | Argument mask | Macro |
|---|---|---|---|
| bank width | 1:0 | 0x3 | `RUVD_BANK_WIDTH(x)` |
| bank height | 4:3 | 0x3 | `RUVD_BANK_HEIGHT(x)` |
| macro tile aspect ratio | 7:6 | 0x3 | `RUVD_MACRO_TILE_ASPECT_RATIO(x)` |
| number of banks | 11:9 | 0x7 | `RUVD_NUM_BANKS(x)` |
| pipe config | 16:12 | 0x1F | `RUVD_PIPE_CONFIG(x)` |
| tile split | 19:17 | 0x7 | `RUVD_TILE_SPLIT(x)` |
| micro tile mode | 21:20 | 0x3 | `RUVD_MICRO_TILE_MODE(x)` |
| number of pipes | 24:22 | 0x7 | `RUVD_NUM_PIPES(x)` |
| pipe interleave | 27:25 | 0x7 | `RUVD_PIPE_INTERLEAVE(x)` |
| number of shader engines | 30:28 | 0x7 | `RUVD_NUM_SHADER_ENGINES(x)` |

Mesa's r600 copy of this header (`src/gallium/drivers/r600/radeon_uvd.h`) defines `RUVD_BANK_WIDTH`, `RUVD_BANK_HEIGHT`,
`RUVD_MACRO_TILE_ASPECT_RATIO` and `RUVD_NUM_BANKS` with the same shifts but without the argument masks, and only those four; its
`RUVD_ARRAY_MODE_*` values are the same as here (`RUVD_ARRAY_MODE_2D_THIN` 4 equals `RUVD_ARRAY_MODE_MACRO_TILED_MICRO_LINEAR`).
The r600 decoder is described in [VideoCodecs.Legacy.md](VideoCodecs.Legacy.md) part 3.

## Verification against the headers

Every row of this file was compared with the headers by a compile-only check (no code from the Mesa tree was run): a script turned
each table row into a C11 `_Static_assert` (constant values; `sizeof`, `alignof`, `offsetof` and member sizes of every structure;
bit-field positions taken from clang's `-fdump-record-layouts`) and compiled them against `ac_vcn.h`, `ac_uvd_dec.h` and
`ac_vcn_dec.h` at Mesa 3a97c266. Result: 2194 assertions and 21 bit-field rows, all holding, after two label corrections made in
this pass (the anonymous bit-field struct inside `divx_311_config` of `rvcn_dec_message_mpeg4_asp_vld_t`, and the enum now listed as
`rvcn_dec_transformation_type_e`). The flexible array member `pBufs` of `rvcn_dec_ref_buffers_header_t` is listed with size 0,
which is what the compiler reports for it (the check flagged it only because `sizeof` cannot be applied to such a member). Every object-like
macro of the three headers is in the constant tables; the function-like macros are the section above.

## Enumerations

#### enum `ruvd_surface_type`

| Name | Value |
|---|---|
| RUVD_SURFACE_TYPE_LEGACY | 0 |
| RUVD_SURFACE_TYPE_GFX9 | 1 |

#### enum `rvcn_dec_transformation_type_e` (typedef of an anonymous enum)

| Name | Value |
|---|---|
| RVCN_DEC_AV1_IDENTITY | 0 |
| RVCN_DEC_AV1_TRANSLATION | 1 |
| RVCN_DEC_AV1_ROTZOOM | 2 |
| RVCN_DEC_AV1_AFFINE | 3 |
| RVCN_DEC_AV1_HORTRAPEZOID | 4 |
| RVCN_DEC_AV1_VERTRAPEZOID | 5 |
| RVCN_DEC_AV1_HOMOGRAPHY | 6 |
| RVCN_DEC_AV1_TRANS_TYPES | 7 |

## Structures

### From `mesa/src/amd/common/ac_vcn.h`

#### `rvcn_sq_var`

struct, 8 bytes, alignment 8.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 8 | engine_ib_size_of_packages | unsigned int * |

#### `rvcn_cmn_engine_ib_package`

struct, 8 bytes, alignment 4.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 4 | package_size | unsigned int |
| 0x004 | 4 | package_type | unsigned int |

#### `rvcn_cmn_engine_op_timestamp`

struct, 8 bytes, alignment 4.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 4 | timestamp_addr_lo | unsigned int |
| 0x004 | 4 | timestamp_addr_hi | unsigned int |

#### `rvcn_cmn_engine_op_writememory`

struct, 12 bytes, alignment 4.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 4 | dest_addr_lo | unsigned int |
| 0x004 | 4 | dest_addr_hi | unsigned int |
| 0x008 | 4 | data | unsigned int |

#### `rvcn_cmn_engine_op_resolveinputparamlayout`

struct, 36 bytes, alignment 4.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 1 | map_type | unsigned char |
| 0x004 | 4 | map_width | unsigned int |
| 0x008 | 4 | map_height | unsigned int |
| 0x00C | 4 | input_buffer_address_lo | unsigned int |
| 0x010 | 4 | input_buffer_address_hi | unsigned int |
| 0x014 | 4 | input_buffer_pitch | unsigned int |
| 0x018 | 4 | input_buffer_swizzle_mode | unsigned int |
| 0x01C | 4 | output_buffer_address_lo | unsigned int |
| 0x020 | 4 | output_buffer_address_hi | unsigned int |

### From `mesa/src/amd/common/ac_uvd_dec.h`

#### `ruvd_mvc_element`

struct, 132 bytes, alignment 2.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 2 | viewOrderIndex | uint16_t |
| 0x002 | 2 | viewId | uint16_t |
| 0x004 | 2 | numOfAnchorRefsInL0 | uint16_t |
| 0x006 | 30 | viewIdOfAnchorRefsInL0 | uint16_t[15] |
| 0x024 | 2 | numOfAnchorRefsInL1 | uint16_t |
| 0x026 | 30 | viewIdOfAnchorRefsInL1 | uint16_t[15] |
| 0x044 | 2 | numOfNonAnchorRefsInL0 | uint16_t |
| 0x046 | 30 | viewIdOfNonAnchorRefsInL0 | uint16_t[15] |
| 0x064 | 2 | numOfNonAnchorRefsInL1 | uint16_t |
| 0x066 | 30 | viewIdOfNonAnchorRefsInL1 | uint16_t[15] |

#### `ruvd_h264`

struct, 1116 bytes, alignment 4.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 4 | profile | uint32_t |
| 0x004 | 4 | level | uint32_t |
| 0x008 | 4 | sps_info_flags | uint32_t |
| 0x00C | 4 | pps_info_flags | uint32_t |
| 0x010 | 1 | chroma_format | uint8_t |
| 0x011 | 1 | bit_depth_luma_minus8 | uint8_t |
| 0x012 | 1 | bit_depth_chroma_minus8 | uint8_t |
| 0x013 | 1 | log2_max_frame_num_minus4 | uint8_t |
| 0x014 | 1 | pic_order_cnt_type | uint8_t |
| 0x015 | 1 | log2_max_pic_order_cnt_lsb_minus4 | uint8_t |
| 0x016 | 1 | num_ref_frames | uint8_t |
| 0x017 | 1 | reserved_8bit | uint8_t |
| 0x018 | 1 | pic_init_qp_minus26 | int8_t |
| 0x019 | 1 | pic_init_qs_minus26 | int8_t |
| 0x01A | 1 | chroma_qp_index_offset | int8_t |
| 0x01B | 1 | second_chroma_qp_index_offset | int8_t |
| 0x01C | 1 | num_slice_groups_minus1 | uint8_t |
| 0x01D | 1 | slice_group_map_type | uint8_t |
| 0x01E | 1 | num_ref_idx_l0_active_minus1 | uint8_t |
| 0x01F | 1 | num_ref_idx_l1_active_minus1 | uint8_t |
| 0x020 | 2 | slice_group_change_rate_minus1 | uint16_t |
| 0x022 | 2 | reserved_16bit_1 | uint16_t |
| 0x024 | 96 | scaling_list_4x4 | uint8_t[6][16] |
| 0x084 | 128 | scaling_list_8x8 | uint8_t[2][64] |
| 0x104 | 4 | frame_num | uint32_t |
| 0x108 | 64 | frame_num_list | uint32_t[16] |
| 0x148 | 8 | curr_field_order_cnt_list | int32_t[2] |
| 0x150 | 128 | field_order_cnt_list | int32_t[16][2] |
| 0x1D0 | 4 | decoded_pic_idx | uint32_t |
| 0x1D4 | 4 | curr_pic_ref_frame_num | uint32_t |
| 0x1D8 | 16 | ref_frame_list | uint8_t[16] |
| 0x1E8 | 488 | reserved | uint32_t[122] |
| 0x3D0 | 140 | mvc | struct |
| 0x3D0 | 4 | mvc.numViews | uint32_t |
| 0x3D4 | 4 | mvc.viewId0 | uint32_t |
| 0x3D8 | 132 | mvc.mvcElements | ruvd_mvc_element[1] |

#### `ruvd_h265`

struct, 276 bytes, alignment 4.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 4 | sps_info_flags | uint32_t |
| 0x004 | 4 | pps_info_flags | uint32_t |
| 0x008 | 1 | chroma_format | uint8_t |
| 0x009 | 1 | bit_depth_luma_minus8 | uint8_t |
| 0x00A | 1 | bit_depth_chroma_minus8 | uint8_t |
| 0x00B | 1 | log2_max_pic_order_cnt_lsb_minus4 | uint8_t |
| 0x00C | 1 | sps_max_dec_pic_buffering_minus1 | uint8_t |
| 0x00D | 1 | log2_min_luma_coding_block_size_minus3 | uint8_t |
| 0x00E | 1 | log2_diff_max_min_luma_coding_block_size | uint8_t |
| 0x00F | 1 | log2_min_transform_block_size_minus2 | uint8_t |
| 0x010 | 1 | log2_diff_max_min_transform_block_size | uint8_t |
| 0x011 | 1 | max_transform_hierarchy_depth_inter | uint8_t |
| 0x012 | 1 | max_transform_hierarchy_depth_intra | uint8_t |
| 0x013 | 1 | pcm_sample_bit_depth_luma_minus1 | uint8_t |
| 0x014 | 1 | pcm_sample_bit_depth_chroma_minus1 | uint8_t |
| 0x015 | 1 | log2_min_pcm_luma_coding_block_size_minus3 | uint8_t |
| 0x016 | 1 | log2_diff_max_min_pcm_luma_coding_block_size | uint8_t |
| 0x017 | 1 | num_extra_slice_header_bits | uint8_t |
| 0x018 | 1 | num_short_term_ref_pic_sets | uint8_t |
| 0x019 | 1 | num_long_term_ref_pic_sps | uint8_t |
| 0x01A | 1 | num_ref_idx_l0_default_active_minus1 | uint8_t |
| 0x01B | 1 | num_ref_idx_l1_default_active_minus1 | uint8_t |
| 0x01C | 1 | pps_cb_qp_offset | int8_t |
| 0x01D | 1 | pps_cr_qp_offset | int8_t |
| 0x01E | 1 | pps_beta_offset_div2 | int8_t |
| 0x01F | 1 | pps_tc_offset_div2 | int8_t |
| 0x020 | 1 | diff_cu_qp_delta_depth | uint8_t |
| 0x021 | 1 | num_tile_columns_minus1 | uint8_t |
| 0x022 | 1 | num_tile_rows_minus1 | uint8_t |
| 0x023 | 1 | log2_parallel_merge_level_minus2 | uint8_t |
| 0x024 | 38 | column_width_minus1 | uint16_t[19] |
| 0x04A | 42 | row_height_minus1 | uint16_t[21] |
| 0x074 | 1 | init_qp_minus26 | int8_t |
| 0x075 | 1 | num_delta_pocs_ref_rps_idx | uint8_t |
| 0x076 | 1 | curr_idx | uint8_t |
| 0x077 | 1 | reserved1 | uint8_t |
| 0x078 | 4 | curr_poc | int32_t |
| 0x07C | 16 | ref_pic_list | uint8_t[16] |
| 0x08C | 64 | poc_list | int32_t[16] |
| 0x0CC | 8 | ref_pic_set_st_curr_before | uint8_t[8] |
| 0x0D4 | 8 | ref_pic_set_st_curr_after | uint8_t[8] |
| 0x0DC | 8 | ref_pic_set_lt_curr | uint8_t[8] |
| 0x0E4 | 6 | ucScalingListDCCoefSizeID2 | uint8_t[6] |
| 0x0EA | 2 | ucScalingListDCCoefSizeID3 | uint8_t[2] |
| 0x0EC | 1 | highestTid | uint8_t |
| 0x0ED | 1 | isNonRef | uint8_t |
| 0x0EE | 1 | p010_mode | uint8_t |
| 0x0EF | 1 | msb_mode | uint8_t |
| 0x0F0 | 1 | luma_10to8 | uint8_t |
| 0x0F1 | 1 | chroma_10to8 | uint8_t |
| 0x0F2 | 1 | sclr_luma10to8 | uint8_t |
| 0x0F3 | 1 | sclr_chroma10to8 | uint8_t |
| 0x0F4 | 30 | direct_reflist | uint8_t[2][15] |

#### `ruvd_vc1`

struct, 24 bytes, alignment 4.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 4 | profile | uint32_t |
| 0x004 | 4 | level | uint32_t |
| 0x008 | 4 | sps_info_flags | uint32_t |
| 0x00C | 4 | pps_info_flags | uint32_t |
| 0x010 | 4 | pic_structure | uint32_t |
| 0x014 | 4 | chroma_format | uint32_t |

#### `ruvd_mpeg2`

struct, 160 bytes, alignment 4.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 4 | decoded_pic_idx | uint32_t |
| 0x004 | 8 | ref_pic_idx | uint32_t[2] |
| 0x00C | 1 | load_intra_quantiser_matrix | uint8_t |
| 0x00D | 1 | load_nonintra_quantiser_matrix | uint8_t |
| 0x00E | 2 | reserved_quantiser_alignement | uint8_t[2] |
| 0x010 | 64 | intra_quantiser_matrix | uint8_t[64] |
| 0x050 | 64 | nonintra_quantiser_matrix | uint8_t[64] |
| 0x090 | 1 | profile_and_level_indication | uint8_t |
| 0x091 | 1 | chroma_format | uint8_t |
| 0x092 | 1 | picture_coding_type | uint8_t |
| 0x093 | 1 | reserved_1 | uint8_t |
| 0x094 | 4 | f_code | uint8_t[2][2] |
| 0x098 | 1 | intra_dc_precision | uint8_t |
| 0x099 | 1 | pic_structure | uint8_t |
| 0x09A | 1 | top_field_first | uint8_t |
| 0x09B | 1 | frame_pred_frame_dct | uint8_t |
| 0x09C | 1 | concealment_motion_vectors | uint8_t |
| 0x09D | 1 | q_scale_type | uint8_t |
| 0x09E | 1 | intra_vlc_format | uint8_t |
| 0x09F | 1 | alternate_scan | uint8_t |

#### `ruvd_mpeg4`

struct, 188 bytes, alignment 4.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 4 | decoded_pic_idx | uint32_t |
| 0x004 | 8 | ref_pic_idx | uint32_t[2] |
| 0x00C | 4 | variant_type | uint32_t |
| 0x010 | 1 | profile_and_level_indication | uint8_t |
| 0x011 | 1 | video_object_layer_verid | uint8_t |
| 0x012 | 1 | video_object_layer_shape | uint8_t |
| 0x013 | 1 | reserved_1 | uint8_t |
| 0x014 | 2 | video_object_layer_width | uint16_t |
| 0x016 | 2 | video_object_layer_height | uint16_t |
| 0x018 | 2 | vop_time_increment_resolution | uint16_t |
| 0x01A | 2 | reserved_2 | uint16_t |
| 0x01C | 4 | flags | uint32_t |
| 0x020 | 1 | quant_type | uint8_t |
| 0x021 | 3 | reserved_3 | uint8_t[3] |
| 0x024 | 64 | intra_quant_mat | uint8_t[64] |
| 0x064 | 64 | nonintra_quant_mat | uint8_t[64] |
| 0x0A4 | 16 | sprite_config | struct |
| 0x0A4 | 1 | sprite_config.sprite_enable | uint8_t |
| 0x0A5 | 3 | sprite_config.reserved_4 | uint8_t[3] |
| 0x0A8 | 2 | sprite_config.sprite_width | uint16_t |
| 0x0AA | 2 | sprite_config.sprite_height | uint16_t |
| 0x0AC | 2 | sprite_config.sprite_left_coordinate | int16_t |
| 0x0AE | 2 | sprite_config.sprite_top_coordinate | int16_t |
| 0x0B0 | 1 | sprite_config.no_of_sprite_warping_points | uint8_t |
| 0x0B1 | 1 | sprite_config.sprite_warping_accuracy | uint8_t |
| 0x0B2 | 1 | sprite_config.sprite_brightness_change | uint8_t |
| 0x0B3 | 1 | sprite_config.low_latency_sprite_enable | uint8_t |
| 0x0B4 | 8 | divx_311_config | struct |
| 0x0B4 | 4 | divx_311_config.flags | uint32_t |
| 0x0B8 | 1 | divx_311_config.vol_mode | uint8_t |
| 0x0B9 | 3 | divx_311_config.reserved_5 | uint8_t[3] |

#### `ruvd_avc_its`

struct, 224 bytes, alignment 1.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 96 | scaling_list_4x4 | unsigned char[6][16] |
| 0x060 | 128 | scaling_list_8x8 | unsigned char[2][64] |

#### `ruvd_hevc_its`

struct, 992 bytes, alignment 1.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 96 | scaling_list_4x4 | unsigned char[6][16] |
| 0x060 | 384 | scaling_list_8x8 | unsigned char[6][64] |
| 0x1E0 | 384 | scaling_list_16x16 | unsigned char[6][64] |
| 0x360 | 128 | scaling_list_32x32 | unsigned char[2][64] |

#### `ruvd_msg`

struct, 3556 bytes, alignment 4.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 4 | size | uint32_t |
| 0x004 | 4 | msg_type | uint32_t |
| 0x008 | 4 | stream_handle | uint32_t |
| 0x00C | 4 | status_report_feedback_number | uint32_t |
| 0x010 | 3540 | body | union |
| 0x010 | 36 | body.create | struct |
| 0x010 | 4 | body.create.stream_type | uint32_t |
| 0x014 | 4 | body.create.session_flags | uint32_t |
| 0x018 | 4 | body.create.asic_id | uint32_t |
| 0x01C | 4 | body.create.width_in_samples | uint32_t |
| 0x020 | 4 | body.create.height_in_samples | uint32_t |
| 0x024 | 4 | body.create.dpb_buffer | uint32_t |
| 0x028 | 4 | body.create.dpb_size | uint32_t |
| 0x02C | 4 | body.create.dpb_model | uint32_t |
| 0x030 | 4 | body.create.version_info | uint32_t |
| 0x010 | 3540 | body.decode | struct |
| 0x010 | 4 | body.decode.stream_type | uint32_t |
| 0x014 | 4 | body.decode.decode_flags | uint32_t |
| 0x018 | 4 | body.decode.width_in_samples | uint32_t |
| 0x01C | 4 | body.decode.height_in_samples | uint32_t |
| 0x020 | 4 | body.decode.dpb_buffer | uint32_t |
| 0x024 | 4 | body.decode.dpb_size | uint32_t |
| 0x028 | 4 | body.decode.dpb_model | uint32_t |
| 0x02C | 4 | body.decode.dpb_reserved | uint32_t |
| 0x030 | 4 | body.decode.db_offset_alignment | uint32_t |
| 0x034 | 4 | body.decode.db_pitch | uint32_t |
| 0x038 | 4 | body.decode.db_tiling_mode | uint32_t |
| 0x03C | 4 | body.decode.db_array_mode | uint32_t |
| 0x040 | 4 | body.decode.db_field_mode | uint32_t |
| 0x044 | 4 | body.decode.db_surf_tile_config | uint32_t |
| 0x048 | 4 | body.decode.db_aligned_height | uint32_t |
| 0x04C | 4 | body.decode.db_reserved | uint32_t |
| 0x050 | 4 | body.decode.use_addr_macro | uint32_t |
| 0x054 | 4 | body.decode.bsd_buffer | uint32_t |
| 0x058 | 4 | body.decode.bsd_size | uint32_t |
| 0x05C | 4 | body.decode.pic_param_buffer | uint32_t |
| 0x060 | 4 | body.decode.pic_param_size | uint32_t |
| 0x064 | 4 | body.decode.mb_cntl_buffer | uint32_t |
| 0x068 | 4 | body.decode.mb_cntl_size | uint32_t |
| 0x06C | 4 | body.decode.dt_buffer | uint32_t |
| 0x070 | 4 | body.decode.dt_pitch | uint32_t |
| 0x074 | 4 | body.decode.dt_tiling_mode | uint32_t |
| 0x078 | 4 | body.decode.dt_array_mode | uint32_t |
| 0x07C | 4 | body.decode.dt_field_mode | uint32_t |
| 0x080 | 4 | body.decode.dt_luma_top_offset | uint32_t |
| 0x084 | 4 | body.decode.dt_luma_bottom_offset | uint32_t |
| 0x088 | 4 | body.decode.dt_chroma_top_offset | uint32_t |
| 0x08C | 4 | body.decode.dt_chroma_bottom_offset | uint32_t |
| 0x090 | 4 | body.decode.dt_surf_tile_config | uint32_t |
| 0x094 | 4 | body.decode.dt_uv_surf_tile_config | uint32_t |
| 0x098 | 4 | body.decode.dt_wa_chroma_top_offset | uint32_t |
| 0x09C | 4 | body.decode.dt_wa_chroma_bottom_offset | uint32_t |
| 0x0A0 | 64 | body.decode.reserved | uint32_t[16] |
| 0x0E0 | 3072 | body.decode.codec | union |
| 0x0E0 | 1116 | body.decode.codec.h264 | ruvd_h264 |
| 0x0E0 | 276 | body.decode.codec.h265 | ruvd_h265 |
| 0x0E0 | 24 | body.decode.codec.vc1 | ruvd_vc1 |
| 0x0E0 | 160 | body.decode.codec.mpeg2 | ruvd_mpeg2 |
| 0x0E0 | 188 | body.decode.codec.mpeg4 | ruvd_mpeg4 |
| 0x0E0 | 3072 | body.decode.codec.info | uint32_t[768] |
| 0xCE0 | 1 | body.decode.extension_support | uint8_t |
| 0xCE1 | 1 | body.decode.reserved_8bit_1 | uint8_t |
| 0xCE2 | 1 | body.decode.reserved_8bit_2 | uint8_t |
| 0xCE3 | 1 | body.decode.reserved_8bit_3 | uint8_t |
| 0xCE4 | 256 | body.decode.extension_reserved | uint32_t[64] |

#### `ac_uvd_stream_handle`

struct, 8 bytes, alignment 4.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 4 | base | uint32_t |
| 0x004 | 4 | counter | uint32_t |

### From `mesa/src/amd/common/ac_vcn_dec.h`

#### `rvcn_decode_buffer_t`

struct, 132 bytes, alignment 4; also named `rvcn_decode_buffer_s`.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 4 | valid_buf_flag | unsigned int |
| 0x004 | 4 | msg_buffer_address_hi | unsigned int |
| 0x008 | 4 | msg_buffer_address_lo | unsigned int |
| 0x00C | 4 | dpb_buffer_address_hi | unsigned int |
| 0x010 | 4 | dpb_buffer_address_lo | unsigned int |
| 0x014 | 4 | target_buffer_address_hi | unsigned int |
| 0x018 | 4 | target_buffer_address_lo | unsigned int |
| 0x01C | 4 | session_contex_buffer_address_hi | unsigned int |
| 0x020 | 4 | session_contex_buffer_address_lo | unsigned int |
| 0x024 | 4 | bitstream_buffer_address_hi | unsigned int |
| 0x028 | 4 | bitstream_buffer_address_lo | unsigned int |
| 0x02C | 4 | context_buffer_address_hi | unsigned int |
| 0x030 | 4 | context_buffer_address_lo | unsigned int |
| 0x034 | 4 | feedback_buffer_address_hi | unsigned int |
| 0x038 | 4 | feedback_buffer_address_lo | unsigned int |
| 0x03C | 4 | luma_hist_buffer_address_hi | unsigned int |
| 0x040 | 4 | luma_hist_buffer_address_lo | unsigned int |
| 0x044 | 4 | prob_tbl_buffer_address_hi | unsigned int |
| 0x048 | 4 | prob_tbl_buffer_address_lo | unsigned int |
| 0x04C | 4 | sclr_coeff_buffer_address_hi | unsigned int |
| 0x050 | 4 | sclr_coeff_buffer_address_lo | unsigned int |
| 0x054 | 4 | it_sclr_table_buffer_address_hi | unsigned int |
| 0x058 | 4 | it_sclr_table_buffer_address_lo | unsigned int |
| 0x05C | 4 | sclr_target_buffer_address_hi | unsigned int |
| 0x060 | 4 | sclr_target_buffer_address_lo | unsigned int |
| 0x064 | 4 | subsample_hi | unsigned int |
| 0x068 | 4 | subsample_lo | unsigned int |
| 0x06C | 4 | mpeg2_pic_param_buffer_address_hi | unsigned int |
| 0x070 | 4 | mpeg2_pic_param_buffer_address_lo | unsigned int |
| 0x074 | 4 | mpeg2_mb_control_buffer_address_hi | unsigned int |
| 0x078 | 4 | mpeg2_mb_control_buffer_address_lo | unsigned int |
| 0x07C | 4 | mpeg2_idct_coeff_buffer_address_hi | unsigned int |
| 0x080 | 4 | mpeg2_idct_coeff_buffer_address_lo | unsigned int |

#### `rvcn_decode_ib_package_t`

struct, 8 bytes, alignment 4; also named `rvcn_decode_ib_package_s`.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 4 | package_size | unsigned int |
| 0x004 | 4 | package_type | unsigned int |

#### `rvcn_dec_message_index_t`

struct, 16 bytes, alignment 4; also named `rvcn_dec_message_index_s`.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 4 | message_id | unsigned int |
| 0x004 | 4 | offset | unsigned int |
| 0x008 | 4 | size | unsigned int |
| 0x00C | 4 | filled | unsigned int |

#### `rvcn_dec_message_header_t`

struct, 40 bytes, alignment 4; also named `rvcn_dec_message_header_s`.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 4 | header_size | unsigned int |
| 0x004 | 4 | total_size | unsigned int |
| 0x008 | 4 | num_buffers | unsigned int |
| 0x00C | 4 | msg_type | unsigned int |
| 0x010 | 4 | stream_handle | unsigned int |
| 0x014 | 4 | status_report_feedback_number | unsigned int |
| 0x018 | 16 | index | rvcn_dec_message_index_t[1] |

#### `rvcn_dec_message_create_t`

struct, 16 bytes, alignment 4; also named `rvcn_dec_message_create_s`.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 4 | stream_type | unsigned int |
| 0x004 | 4 | session_flags | unsigned int |
| 0x008 | 4 | width_in_samples | unsigned int |
| 0x00C | 4 | height_in_samples | unsigned int |

#### `rvcn_dec_message_decode_t`

struct, 188 bytes, alignment 4; also named `rvcn_dec_message_decode_s`.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 4 | stream_type | unsigned int |
| 0x004 | 4 | decode_flags | unsigned int |
| 0x008 | 4 | width_in_samples | unsigned int |
| 0x00C | 4 | height_in_samples | unsigned int |
| 0x010 | 4 | bsd_size | unsigned int |
| 0x014 | 4 | dpb_size | unsigned int |
| 0x018 | 4 | dt_size | unsigned int |
| 0x01C | 4 | sct_size | unsigned int |
| 0x020 | 4 | sc_coeff_size | unsigned int |
| 0x024 | 4 | hw_ctxt_size | unsigned int |
| 0x028 | 4 | sw_ctxt_size | unsigned int |
| 0x02C | 4 | pic_param_size | unsigned int |
| 0x030 | 4 | mb_cntl_size | unsigned int |
| 0x034 | 16 | reserved0 | unsigned int[4] |
| 0x044 | 4 | decode_buffer_flags | unsigned int |
| 0x048 | 4 | db_pitch | unsigned int |
| 0x04C | 4 | db_aligned_height | unsigned int |
| 0x050 | 4 | db_tiling_mode | unsigned int |
| 0x054 | 4 | db_swizzle_mode | unsigned int |
| 0x058 | 4 | db_array_mode | unsigned int |
| 0x05C | 4 | db_field_mode | unsigned int |
| 0x060 | 4 | db_surf_tile_config | unsigned int |
| 0x064 | 4 | dt_pitch | unsigned int |
| 0x068 | 4 | dt_uv_pitch | unsigned int |
| 0x06C | 4 | dt_tiling_mode | unsigned int |
| 0x070 | 4 | dt_swizzle_mode | unsigned int |
| 0x074 | 4 | dt_array_mode | unsigned int |
| 0x078 | 4 | dt_field_mode | unsigned int |
| 0x07C | 4 | dt_out_format | unsigned int |
| 0x080 | 4 | dt_surf_tile_config | unsigned int |
| 0x084 | 4 | dt_uv_surf_tile_config | unsigned int |
| 0x088 | 4 | dt_luma_top_offset | unsigned int |
| 0x08C | 4 | dt_luma_bottom_offset | unsigned int |
| 0x090 | 4 | dt_chroma_top_offset | unsigned int |
| 0x094 | 4 | dt_chroma_bottom_offset | unsigned int |
| 0x098 | 4 | dt_chromaV_top_offset | unsigned int |
| 0x09C | 4 | dt_chromaV_bottom_offset | unsigned int |
| 0x0A0 | 4 | mif_wrc_en | unsigned int |
| 0x0A4 | 4 | db_pitch_uv | unsigned int |
| 0x0A8 | 20 | reserved1 | unsigned char[20] |

#### `rvcn_dec_message_drm_t`

struct, 68 bytes, alignment 4; also named `rvcn_dec_message_drm_s`.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 16 | drm_key | unsigned int[4] |
| 0x010 | 16 | drm_counter | unsigned int[4] |
| 0x020 | 16 | drm_wrapped_key | unsigned int[4] |
| 0x030 | 4 | drm_offset | unsigned int |
| 0x034 | 4 | drm_cmd | unsigned int |
| 0x038 | 4 | drm_cntl | unsigned int |
| 0x03C | 4 | drm_max_res | unsigned int |
| 0x040 | 4 | drm_subsample_size | unsigned int |

#### `rvcn_dec_message_drm_keyblob_t`

struct, 164 bytes, alignment 4; also named `rvcn_dec_message_drm_keyblob_s`.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 16 | contentKey | unsigned int[4] |
| 0x010 | 4 | policyIndex | unsigned int |
| 0x014 | 128 | policyArray | unsigned int[32] |
| 0x094 | 16 | signature | unsigned int[4] |

#### `rvcn_dec_message_dynamic_dpb_t`

struct, 116 bytes, alignment 4; also named `rvcn_dec_message_dynamic_dpb_s`.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 4 | dpbConfigFlags | unsigned int |
| 0x004 | 4 | dpbLumaPitch | unsigned int |
| 0x008 | 4 | dpbLumaAlignedHeight | unsigned int |
| 0x00C | 4 | dpbLumaAlignedSize | unsigned int |
| 0x010 | 4 | dpbChromaPitch | unsigned int |
| 0x014 | 4 | dpbChromaAlignedHeight | unsigned int |
| 0x018 | 4 | dpbChromaAlignedSize | unsigned int |
| 0x01C | 1 | dpbArraySize | unsigned char |
| 0x01D | 1 | dpbCurArraySlice | unsigned char |
| 0x01E | 16 | dpbRefArraySlice | unsigned char[16] |
| 0x02E | 2 | dpbReserved0 | unsigned char[2] |
| 0x030 | 4 | dpbCurrOffset | unsigned int |
| 0x034 | 64 | dpbAddrOffset | unsigned int[16] |

#### `rvcn_dec_message_dynamic_dpb_t2_t`

struct, 168 bytes, alignment 4; also named `rvcn_dec_message_dynamic_dpb_t2_s`.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 4 | dpbConfigFlags | unsigned int |
| 0x004 | 4 | dpbLumaPitch | unsigned int |
| 0x008 | 4 | dpbLumaAlignedHeight | unsigned int |
| 0x00C | 4 | dpbLumaAlignedSize | unsigned int |
| 0x010 | 4 | dpbChromaPitch | unsigned int |
| 0x014 | 4 | dpbChromaAlignedHeight | unsigned int |
| 0x018 | 4 | dpbChromaAlignedSize | unsigned int |
| 0x01C | 4 | dpbArraySize | unsigned int |
| 0x020 | 4 | dpbCurrLo | unsigned int |
| 0x024 | 4 | dpbCurrHi | unsigned int |
| 0x028 | 64 | dpbAddrLo | unsigned int[16] |
| 0x068 | 64 | dpbAddrHi | unsigned int[16] |

#### `rvcn_dec_ref_buffer_t`

struct, 64 bytes, alignment 4; also named `rvcn_dec_ref_buffer_s`.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 4 | index | unsigned int |
| 0x004 | 4 | y_pitch | unsigned int |
| 0x008 | 4 | y_aligned_height | unsigned int |
| 0x00C | 4 | y_aligned_size | unsigned int |
| 0x010 | 4 | y_ref_buffer_address_hi | unsigned int |
| 0x014 | 4 | y_ref_buffer_address_lo | unsigned int |
| 0x018 | 4 | uv_pitch | unsigned int |
| 0x01C | 4 | uv_aligned_height | unsigned int |
| 0x020 | 4 | uv_aligned_size | unsigned int |
| 0x024 | 4 | uv_ref_buffer_address_hi | unsigned int |
| 0x028 | 4 | uv_ref_buffer_address_lo | unsigned int |
| 0x02C | 4 | v_pitch | unsigned int |
| 0x030 | 4 | v_aligned_height | unsigned int |
| 0x034 | 4 | v_aligned_size | unsigned int |
| 0x038 | 4 | v_ref_buffer_address_hi | unsigned int |
| 0x03C | 4 | v_ref_buffer_address_lo | unsigned int |

#### `rvcn_dec_ref_buffers_header_t`

struct, 8 bytes, alignment 4; also named `rvcn_dec_ref_buffers_header_s`.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 4 | size | unsigned int |
| 0x004 | 4 | num_bufs | unsigned int |
| 0x008 | 0 | pBufs | rvcn_dec_ref_buffer_t[] |

#### `rvcn_dec_message_hevc_direct_ref_list_t`

struct, 3844 bytes, alignment 4; also named `rvcn_dec_message_hevc_direct_ref_list_s`.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 4 | num_direct_reflist | unsigned int |
| 0x004 | 3840 | multi_direct_reflist | unsigned char[128][2][15] |

#### `radeon_mvcElement_t`

struct, 132 bytes, alignment 2.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 2 | viewOrderIndex | unsigned short |
| 0x002 | 2 | viewId | unsigned short |
| 0x004 | 2 | numOfAnchorRefsInL0 | unsigned short |
| 0x006 | 30 | viewIdOfAnchorRefsInL0 | unsigned short[15] |
| 0x024 | 2 | numOfAnchorRefsInL1 | unsigned short |
| 0x026 | 30 | viewIdOfAnchorRefsInL1 | unsigned short[15] |
| 0x044 | 2 | numOfNonAnchorRefsInL0 | unsigned short |
| 0x046 | 30 | viewIdOfNonAnchorRefsInL0 | unsigned short[15] |
| 0x064 | 2 | numOfNonAnchorRefsInL1 | unsigned short |
| 0x066 | 30 | viewIdOfNonAnchorRefsInL1 | unsigned short[15] |

#### `rvcn_dec_message_avc_t`

struct, 1124 bytes, alignment 4; also named `rvcn_dec_message_avc_s`.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 4 | profile | unsigned int |
| 0x004 | 4 | level | unsigned int |
| 0x008 | 4 | sps_info_flags | unsigned int |
| 0x00C | 4 | pps_info_flags | unsigned int |
| 0x010 | 1 | chroma_format | unsigned char |
| 0x011 | 1 | bit_depth_luma_minus8 | unsigned char |
| 0x012 | 1 | bit_depth_chroma_minus8 | unsigned char |
| 0x013 | 1 | log2_max_frame_num_minus4 | unsigned char |
| 0x014 | 1 | pic_order_cnt_type | unsigned char |
| 0x015 | 1 | log2_max_pic_order_cnt_lsb_minus4 | unsigned char |
| 0x016 | 1 | num_ref_frames | unsigned char |
| 0x017 | 1 | reserved_8bit | unsigned char |
| 0x018 | 1 | pic_init_qp_minus26 | signed char |
| 0x019 | 1 | pic_init_qs_minus26 | signed char |
| 0x01A | 1 | chroma_qp_index_offset | signed char |
| 0x01B | 1 | second_chroma_qp_index_offset | signed char |
| 0x01C | 1 | num_slice_groups_minus1 | unsigned char |
| 0x01D | 1 | slice_group_map_type | unsigned char |
| 0x01E | 1 | num_ref_idx_l0_active_minus1 | unsigned char |
| 0x01F | 1 | num_ref_idx_l1_active_minus1 | unsigned char |
| 0x020 | 2 | slice_group_change_rate_minus1 | unsigned short |
| 0x022 | 2 | reserved_16bit_1 | unsigned short |
| 0x024 | 96 | scaling_list_4x4 | unsigned char[6][16] |
| 0x084 | 128 | scaling_list_8x8 | unsigned char[2][64] |
| 0x104 | 4 | frame_num | unsigned int |
| 0x108 | 64 | frame_num_list | unsigned int[16] |
| 0x148 | 8 | curr_field_order_cnt_list | int[2] |
| 0x150 | 128 | field_order_cnt_list | int[16][2] |
| 0x1D0 | 4 | decoded_pic_idx | unsigned int |
| 0x1D4 | 4 | curr_pic_ref_frame_num | unsigned int |
| 0x1D8 | 16 | ref_frame_list | unsigned char[16] |
| 0x1E8 | 488 | reserved | unsigned int[122] |
| 0x3D0 | 140 | mvc | struct |
| 0x3D0 | 4 | mvc.numViews | unsigned int |
| 0x3D4 | 4 | mvc.viewId0 | unsigned int |
| 0x3D8 | 132 | mvc.mvcElements | radeon_mvcElement_t[1] |
| 0x45C | 2 | non_existing_frame_flags | unsigned short |
| 0x460 | 4 | used_for_reference_flags | unsigned int |

#### `rvcn_dec_message_vc1_t`

struct, 36 bytes, alignment 4; also named `rvcn_dec_message_vc1_s`.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 4 | profile | unsigned int |
| 0x004 | 4 | level | unsigned int |
| 0x008 | 4 | sps_info_flags | unsigned int |
| 0x00C | 4 | pps_info_flags | unsigned int |
| 0x010 | 4 | pic_structure | unsigned int |
| 0x014 | 4 | chroma_format | unsigned int |
| 0x018 | 2 | decoded_pic_idx | unsigned short |
| 0x01A | 2 | deblocked_pic_idx | unsigned short |
| 0x01C | 2 | forward_ref_idx | unsigned short |
| 0x01E | 2 | backward_ref_idx | unsigned short |
| 0x020 | 4 | cached_frame_flag | unsigned int |

#### `rvcn_dec_message_mpeg2_vld_t`

struct, 160 bytes, alignment 4; also named `rvcn_dec_message_mpeg2_vld_s`.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 4 | decoded_pic_idx | unsigned int |
| 0x004 | 4 | forward_ref_pic_idx | unsigned int |
| 0x008 | 4 | backward_ref_pic_idx | unsigned int |
| 0x00C | 1 | load_intra_quantiser_matrix | unsigned char |
| 0x00D | 1 | load_nonintra_quantiser_matrix | unsigned char |
| 0x00E | 2 | reserved_quantiser_alignement | unsigned char[2] |
| 0x010 | 64 | intra_quantiser_matrix | unsigned char[64] |
| 0x050 | 64 | nonintra_quantiser_matrix | unsigned char[64] |
| 0x090 | 1 | profile_and_level_indication | unsigned char |
| 0x091 | 1 | chroma_format | unsigned char |
| 0x092 | 1 | picture_coding_type | unsigned char |
| 0x093 | 1 | reserved_1 | unsigned char |
| 0x094 | 4 | f_code | unsigned char[2][2] |
| 0x098 | 1 | intra_dc_precision | unsigned char |
| 0x099 | 1 | pic_structure | unsigned char |
| 0x09A | 1 | top_field_first | unsigned char |
| 0x09B | 1 | frame_pred_frame_dct | unsigned char |
| 0x09C | 1 | concealment_motion_vectors | unsigned char |
| 0x09D | 1 | q_scale_type | unsigned char |
| 0x09E | 1 | intra_vlc_format | unsigned char |
| 0x09F | 1 | alternate_scan | unsigned char |

#### `rvcn_dec_message_mpeg4_asp_vld_t`

struct, 216 bytes, alignment 4; also named `rvcn_dec_message_mpeg4_asp_vld_s`.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 4 | decoded_pic_idx | unsigned int |
| 0x004 | 4 | forward_ref_pic_idx | unsigned int |
| 0x008 | 4 | backward_ref_pic_idx | unsigned int |
| 0x00C | 4 | variant_type | unsigned int |
| 0x010 | 1 | profile_and_level_indication | unsigned char |
| 0x011 | 1 | video_object_layer_verid | unsigned char |
| 0x012 | 1 | video_object_layer_shape | unsigned char |
| 0x013 | 1 | reserved_1 | unsigned char |
| 0x014 | 2 | video_object_layer_width | unsigned short |
| 0x016 | 2 | video_object_layer_height | unsigned short |
| 0x018 | 2 | vop_time_increment_resolution | unsigned short |
| 0x01A | 2 | reserved_2 | unsigned short |
| 0x01C | 4 | (anonymous) | struct |
| 0x01C | bit 0 | short_video_header | unsigned int |
| 0x01C | bit 1 | obmc_disable | unsigned int |
| 0x01C | bit 2 | interlaced | unsigned int |
| 0x01C | bit 3 | load_intra_quant_mat | unsigned int |
| 0x01C | bit 4 | load_nonintra_quant_mat | unsigned int |
| 0x01C | bit 5 | quarter_sample | unsigned int |
| 0x01C | bit 6 | complexity_estimation_disable | unsigned int |
| 0x01C | bit 7 | resync_marker_disable | unsigned int |
| 0x01C | bit 8 | data_partitioned | unsigned int |
| 0x01C | bit 9 | reversible_vlc | unsigned int |
| 0x01C | bit 10 | newpred_enable | unsigned int |
| 0x01C | bit 11 | reduced_resolution_vop_enable | unsigned int |
| 0x01C | bit 12 | scalability | unsigned int |
| 0x01C | bit 13 | is_object_layer_identifier | unsigned int |
| 0x01C | bit 14 | fixed_vop_rate | unsigned int |
| 0x01C | bit 15 | newpred_segment_type | unsigned int |
| 0x01C | bits 31:16 | reserved_bits | unsigned int |
| 0x020 | 1 | quant_type | unsigned char |
| 0x021 | 3 | reserved_3 | unsigned char[3] |
| 0x024 | 64 | intra_quant_mat | unsigned char[64] |
| 0x064 | 64 | nonintra_quant_mat | unsigned char[64] |
| 0x0A4 | 16 | sprite_config | struct |
| 0x0A4 | 1 | sprite_config.sprite_enable | unsigned char |
| 0x0A5 | 3 | sprite_config.reserved_4 | unsigned char[3] |
| 0x0A8 | 2 | sprite_config.sprite_width | unsigned short |
| 0x0AA | 2 | sprite_config.sprite_height | unsigned short |
| 0x0AC | 2 | sprite_config.sprite_left_coordinate | short |
| 0x0AE | 2 | sprite_config.sprite_top_coordinate | short |
| 0x0B0 | 1 | sprite_config.no_of_sprite_warping_points | unsigned char |
| 0x0B1 | 1 | sprite_config.sprite_warping_accuracy | unsigned char |
| 0x0B2 | 1 | sprite_config.sprite_brightness_change | unsigned char |
| 0x0B3 | 1 | sprite_config.low_latency_sprite_enable | unsigned char |
| 0x0B4 | 8 | divx_311_config | struct |
| 0x0B4 | 4 | divx_311_config.(anonymous) | struct |
| 0x0B4 | bit 0 | divx_311_config.check_skip | unsigned int |
| 0x0B4 | bit 1 | divx_311_config.switch_rounding | unsigned int |
| 0x0B4 | bit 2 | divx_311_config.t311 | unsigned int |
| 0x0B4 | bits 31:3 | divx_311_config.reserved_bits | unsigned int |
| 0x0B8 | 1 | divx_311_config.vol_mode | unsigned char |
| 0x0B9 | 3 | divx_311_config.reserved_5 | unsigned char[3] |
| 0x0BC | 28 | vop | struct |
| 0x0BC | 1 | vop.vop_data_present | unsigned char |
| 0x0BD | 1 | vop.vop_coding_type | unsigned char |
| 0x0BE | 1 | vop.vop_quant | unsigned char |
| 0x0BF | 1 | vop.vop_coded | unsigned char |
| 0x0C0 | 1 | vop.vop_rounding_type | unsigned char |
| 0x0C1 | 1 | vop.intra_dc_vlc_thr | unsigned char |
| 0x0C2 | 1 | vop.top_field_first | unsigned char |
| 0x0C3 | 1 | vop.alternate_vertical_scan_flag | unsigned char |
| 0x0C4 | 1 | vop.vop_fcode_forward | unsigned char |
| 0x0C5 | 1 | vop.vop_fcode_backward | unsigned char |
| 0x0C8 | 8 | vop.TRB | unsigned int[2] |
| 0x0D0 | 8 | vop.TRD | unsigned int[2] |

#### `rvcn_dec_message_hevc_t`

struct, 296 bytes, alignment 4; also named `rvcn_dec_message_hevc_s`.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 4 | sps_info_flags | unsigned int |
| 0x004 | 4 | pps_info_flags | unsigned int |
| 0x008 | 1 | chroma_format | unsigned char |
| 0x009 | 1 | bit_depth_luma_minus8 | unsigned char |
| 0x00A | 1 | bit_depth_chroma_minus8 | unsigned char |
| 0x00B | 1 | log2_max_pic_order_cnt_lsb_minus4 | unsigned char |
| 0x00C | 1 | sps_max_dec_pic_buffering_minus1 | unsigned char |
| 0x00D | 1 | log2_min_luma_coding_block_size_minus3 | unsigned char |
| 0x00E | 1 | log2_diff_max_min_luma_coding_block_size | unsigned char |
| 0x00F | 1 | log2_min_transform_block_size_minus2 | unsigned char |
| 0x010 | 1 | log2_diff_max_min_transform_block_size | unsigned char |
| 0x011 | 1 | max_transform_hierarchy_depth_inter | unsigned char |
| 0x012 | 1 | max_transform_hierarchy_depth_intra | unsigned char |
| 0x013 | 1 | pcm_sample_bit_depth_luma_minus1 | unsigned char |
| 0x014 | 1 | pcm_sample_bit_depth_chroma_minus1 | unsigned char |
| 0x015 | 1 | log2_min_pcm_luma_coding_block_size_minus3 | unsigned char |
| 0x016 | 1 | log2_diff_max_min_pcm_luma_coding_block_size | unsigned char |
| 0x017 | 1 | num_extra_slice_header_bits | unsigned char |
| 0x018 | 1 | num_short_term_ref_pic_sets | unsigned char |
| 0x019 | 1 | num_long_term_ref_pic_sps | unsigned char |
| 0x01A | 1 | num_ref_idx_l0_default_active_minus1 | unsigned char |
| 0x01B | 1 | num_ref_idx_l1_default_active_minus1 | unsigned char |
| 0x01C | 1 | pps_cb_qp_offset | signed char |
| 0x01D | 1 | pps_cr_qp_offset | signed char |
| 0x01E | 1 | pps_beta_offset_div2 | signed char |
| 0x01F | 1 | pps_tc_offset_div2 | signed char |
| 0x020 | 1 | diff_cu_qp_delta_depth | unsigned char |
| 0x021 | 1 | num_tile_columns_minus1 | unsigned char |
| 0x022 | 1 | num_tile_rows_minus1 | unsigned char |
| 0x023 | 1 | log2_parallel_merge_level_minus2 | unsigned char |
| 0x024 | 38 | column_width_minus1 | unsigned short[19] |
| 0x04A | 42 | row_height_minus1 | unsigned short[21] |
| 0x074 | 1 | init_qp_minus26 | signed char |
| 0x075 | 1 | num_delta_pocs_ref_rps_idx | unsigned char |
| 0x076 | 1 | curr_idx | unsigned char |
| 0x077 | 1 | reserved | unsigned char[1] |
| 0x078 | 4 | curr_poc | int |
| 0x07C | 16 | ref_pic_list | unsigned char[16] |
| 0x08C | 64 | poc_list | int[16] |
| 0x0CC | 8 | ref_pic_set_st_curr_before | unsigned char[8] |
| 0x0D4 | 8 | ref_pic_set_st_curr_after | unsigned char[8] |
| 0x0DC | 8 | ref_pic_set_lt_curr | unsigned char[8] |
| 0x0E4 | 6 | ucScalingListDCCoefSizeID2 | unsigned char[6] |
| 0x0EA | 2 | ucScalingListDCCoefSizeID3 | unsigned char[2] |
| 0x0EC | 1 | highestTid | unsigned char |
| 0x0ED | 1 | isNonRef | unsigned char |
| 0x0EE | 1 | p010_mode | unsigned char |
| 0x0EF | 1 | msb_mode | unsigned char |
| 0x0F0 | 1 | luma_10to8 | unsigned char |
| 0x0F1 | 1 | chroma_10to8 | unsigned char |
| 0x0F2 | 2 | hevc_reserved | unsigned char[2] |
| 0x0F4 | 30 | direct_reflist | unsigned char[2][15] |
| 0x114 | 4 | st_rps_bits | unsigned int |
| 0x118 | 15 | reserved_1 | unsigned char[15] |

#### `rvcn_dec_message_vp9_t`

struct, 120 bytes, alignment 4; also named `rvcn_dec_message_vp9_s`.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 4 | frame_header_flags | unsigned int |
| 0x004 | 1 | frame_context_idx | unsigned char |
| 0x005 | 1 | reset_frame_context | unsigned char |
| 0x006 | 1 | curr_pic_idx | unsigned char |
| 0x007 | 1 | interp_filter | unsigned char |
| 0x008 | 1 | filter_level | unsigned char |
| 0x009 | 1 | sharpness_level | unsigned char |
| 0x00A | 64 | lf_adj_level | unsigned char[8][4][2] |
| 0x04A | 1 | base_qindex | unsigned char |
| 0x04B | 1 | y_dc_delta_q | signed char |
| 0x04C | 1 | uv_ac_delta_q | signed char |
| 0x04D | 1 | uv_dc_delta_q | signed char |
| 0x04E | 1 | log2_tile_cols | unsigned char |
| 0x04F | 1 | log2_tile_rows | unsigned char |
| 0x050 | 1 | tx_mode | unsigned char |
| 0x051 | 1 | reference_mode | unsigned char |
| 0x052 | 1 | chroma_format | unsigned char |
| 0x053 | 8 | ref_frame_map | unsigned char[8] |
| 0x05B | 3 | frame_refs | unsigned char[3] |
| 0x05E | 3 | ref_frame_sign_bias | unsigned char[3] |
| 0x061 | 1 | frame_to_show | unsigned char |
| 0x062 | 1 | bit_depth_luma_minus8 | unsigned char |
| 0x063 | 1 | bit_depth_chroma_minus8 | unsigned char |
| 0x064 | 1 | p010_mode | unsigned char |
| 0x065 | 1 | msb_mode | unsigned char |
| 0x066 | 1 | luma_10to8 | unsigned char |
| 0x067 | 1 | chroma_10to8 | unsigned char |
| 0x068 | 4 | vp9_frame_size | unsigned int |
| 0x06C | 4 | compressed_header_size | unsigned int |
| 0x070 | 4 | uncompressed_header_size | unsigned int |
| 0x074 | 2 | reserved | unsigned char[2] |

#### `rvcn_dec_warped_motion_params_t`

struct, 44 bytes, alignment 4.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 4 | wmtype | rvcn_dec_transformation_type_e |
| 0x004 | 32 | wmmat | int[8] |
| 0x024 | 2 | alpha | short |
| 0x026 | 2 | beta | short |
| 0x028 | 2 | gamma | short |
| 0x02A | 2 | delta | short |

#### `rvcn_dec_film_grain_params_t`

struct, 166 bytes, alignment 2.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 1 | apply_grain | unsigned char |
| 0x001 | 28 | scaling_points_y | unsigned char[14][2] |
| 0x01D | 1 | num_y_points | unsigned char |
| 0x01E | 20 | scaling_points_cb | unsigned char[10][2] |
| 0x032 | 1 | num_cb_points | unsigned char |
| 0x033 | 20 | scaling_points_cr | unsigned char[10][2] |
| 0x047 | 1 | num_cr_points | unsigned char |
| 0x048 | 1 | scaling_shift | unsigned char |
| 0x049 | 1 | ar_coeff_lag | unsigned char |
| 0x04A | 24 | ar_coeffs_y | signed char[24] |
| 0x062 | 25 | ar_coeffs_cb | signed char[25] |
| 0x07B | 25 | ar_coeffs_cr | signed char[25] |
| 0x094 | 1 | ar_coeff_shift | unsigned char |
| 0x095 | 1 | cb_mult | unsigned char |
| 0x096 | 1 | cb_luma_mult | unsigned char |
| 0x098 | 2 | cb_offset | unsigned short |
| 0x09A | 1 | cr_mult | unsigned char |
| 0x09B | 1 | cr_luma_mult | unsigned char |
| 0x09C | 2 | cr_offset | unsigned short |
| 0x09E | 1 | overlap_flag | unsigned char |
| 0x09F | 1 | clip_to_restricted_range | unsigned char |
| 0x0A0 | 1 | bit_depth_minus_8 | unsigned char |
| 0x0A1 | 1 | chroma_scaling_from_luma | unsigned char |
| 0x0A2 | 1 | grain_scale_shift | unsigned char |
| 0x0A4 | 2 | random_seed | unsigned short |

#### `rvcn_dec_av1_tile_info_t`

struct, 8 bytes, alignment 4; also named `rvcn_dec_av1_tile_info_s`.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 4 | offset | unsigned int |
| 0x004 | 4 | size | unsigned int |

#### `rvcn_dec_message_av1_t`

struct, 3584 bytes, alignment 4; also named `rvcn_dec_message_av1_s`.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 4 | frame_header_flags | unsigned int |
| 0x004 | 4 | current_frame_id | unsigned int |
| 0x008 | 4 | frame_offset | unsigned int |
| 0x00C | 1 | profile | unsigned char |
| 0x00D | 1 | is_annexb | unsigned char |
| 0x00E | 1 | frame_type | unsigned char |
| 0x00F | 1 | primary_ref_frame | unsigned char |
| 0x010 | 1 | curr_pic_idx | unsigned char |
| 0x011 | 1 | sb_size | unsigned char |
| 0x012 | 1 | interp_filter | unsigned char |
| 0x013 | 2 | filter_level | unsigned char[2] |
| 0x015 | 1 | filter_level_u | unsigned char |
| 0x016 | 1 | filter_level_v | unsigned char |
| 0x017 | 1 | sharpness_level | unsigned char |
| 0x018 | 8 | ref_deltas | signed char[8] |
| 0x020 | 2 | mode_deltas | signed char[2] |
| 0x022 | 1 | base_qindex | unsigned char |
| 0x023 | 1 | y_dc_delta_q | signed char |
| 0x024 | 1 | u_dc_delta_q | signed char |
| 0x025 | 1 | v_dc_delta_q | signed char |
| 0x026 | 1 | u_ac_delta_q | signed char |
| 0x027 | 1 | v_ac_delta_q | signed char |
| 0x028 | 1 | qm_y | signed char |
| 0x029 | 1 | qm_u | signed char |
| 0x02A | 1 | qm_v | signed char |
| 0x02B | 1 | delta_q_res | signed char |
| 0x02C | 1 | delta_lf_res | signed char |
| 0x02D | 1 | tile_cols | unsigned char |
| 0x02E | 1 | tile_rows | unsigned char |
| 0x02F | 1 | tx_mode | unsigned char |
| 0x030 | 1 | reference_mode | unsigned char |
| 0x031 | 1 | chroma_format | unsigned char |
| 0x034 | 4 | tile_size_bytes | unsigned int |
| 0x038 | 4 | context_update_tile_id | unsigned int |
| 0x03C | 260 | tile_col_start_sb | unsigned int[65] |
| 0x140 | 260 | tile_row_start_sb | unsigned int[65] |
| 0x244 | 4 | max_width | unsigned int |
| 0x248 | 4 | max_height | unsigned int |
| 0x24C | 4 | width | unsigned int |
| 0x250 | 4 | height | unsigned int |
| 0x254 | 4 | superres_upscaled_width | unsigned int |
| 0x258 | 1 | superres_scale_denominator | unsigned char |
| 0x259 | 1 | order_hint_bits | unsigned char |
| 0x25A | 8 | ref_frame_map | unsigned char[8] |
| 0x264 | 32 | ref_frame_offset | unsigned int[8] |
| 0x284 | 7 | frame_refs | unsigned char[7] |
| 0x28B | 7 | ref_frame_sign_bias | unsigned char[7] |
| 0x292 | 1 | bit_depth_luma_minus8 | unsigned char |
| 0x293 | 1 | bit_depth_chroma_minus8 | unsigned char |
| 0x294 | 256 | feature_data | int[8][8] |
| 0x394 | 8 | feature_mask | unsigned char[8] |
| 0x39C | 1 | cdef_damping | unsigned char |
| 0x39D | 1 | cdef_bits | unsigned char |
| 0x39E | 32 | cdef_strengths | unsigned short[16] |
| 0x3BE | 32 | cdef_uv_strengths | unsigned short[16] |
| 0x3DE | 3 | frame_restoration_type | unsigned char[3] |
| 0x3E1 | 3 | log2_restoration_unit_size_minus5 | unsigned char[3] |
| 0x3E4 | 1 | p010_mode | unsigned char |
| 0x3E5 | 1 | msb_mode | unsigned char |
| 0x3E6 | 1 | luma_10to8 | unsigned char |
| 0x3E7 | 1 | chroma_10to8 | unsigned char |
| 0x3E8 | 1 | preskip_segid | unsigned char |
| 0x3E9 | 1 | last_active_segid | unsigned char |
| 0x3EA | 1 | seg_lossless_flag | unsigned char |
| 0x3EB | 1 | coded_lossless | unsigned char |
| 0x3EC | 166 | film_grain | rvcn_dec_film_grain_params_t |
| 0x494 | 4 | uncompressed_header_size | unsigned int |
| 0x498 | 352 | global_motion | rvcn_dec_warped_motion_params_t[8] |
| 0x5F8 | 2048 | tile_info | rvcn_dec_av1_tile_info_t[256] |
| 0xDF8 | 3 | reserved | unsigned char[3] |
| 0xDFC | 4 | av1_intrabc_workaround | unsigned int |

#### `rvcn_dec_feature_index_t`

struct, 16 bytes, alignment 4; also named `rvcn_dec_feature_index_s`.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 4 | feature_id | unsigned int |
| 0x004 | 4 | offset | unsigned int |
| 0x008 | 4 | size | unsigned int |
| 0x00C | 4 | filled | unsigned int |

#### `rvcn_dec_feedback_header_t`

struct, 44 bytes, alignment 4; also named `rvcn_dec_feedback_header_s`.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 4 | header_size | unsigned int |
| 0x004 | 4 | total_size | unsigned int |
| 0x008 | 4 | num_buffers | unsigned int |
| 0x00C | 4 | status_report_feedback_number | unsigned int |
| 0x010 | 4 | status | unsigned int |
| 0x014 | 4 | value | unsigned int |
| 0x018 | 4 | errorBits | unsigned int |
| 0x01C | 16 | index | rvcn_dec_feature_index_t[1] |

#### `rvcn_dec_feedback_profiling_t`

struct, 132 bytes, alignment 4; also named `rvcn_dec_feedback_profiling_s`.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 4 | size | unsigned int |
| 0x004 | 4 | decodingTime | unsigned int |
| 0x008 | 4 | decodePlusOverhead | unsigned int |
| 0x00C | 4 | masterTimerHits | unsigned int |
| 0x010 | 4 | uvdLBSIREWaitCount | unsigned int |
| 0x014 | 4 | avgMPCMemLatency | unsigned int |
| 0x018 | 4 | maxMPCMemLatency | unsigned int |
| 0x01C | 4 | uvdMPCLumaHits | unsigned int |
| 0x020 | 4 | uvdMPCLumaHitPend | unsigned int |
| 0x024 | 4 | uvdMPCLumaSearch | unsigned int |
| 0x028 | 4 | uvdMPCChromaHits | unsigned int |
| 0x02C | 4 | uvdMPCChromaHitPend | unsigned int |
| 0x030 | 4 | uvdMPCChromaSearch | unsigned int |
| 0x034 | 4 | uvdLMIPerfCountLo | unsigned int |
| 0x038 | 4 | uvdLMIPerfCountHi | unsigned int |
| 0x03C | 4 | uvdLMIAvgLatCntrEnvHit | unsigned int |
| 0x040 | 4 | uvdLMILatCntr | unsigned int |
| 0x044 | 4 | frameCRC0 | unsigned int |
| 0x048 | 4 | frameCRC1 | unsigned int |
| 0x04C | 4 | frameCRC2 | unsigned int |
| 0x050 | 4 | frameCRC3 | unsigned int |
| 0x054 | 4 | uvdLMIPerfMonCtrl | unsigned int |
| 0x058 | 4 | uvdLMILatCtrl | unsigned int |
| 0x05C | 4 | uvdMPCCntl | unsigned int |
| 0x060 | 16 | reserved0 | unsigned int[4] |
| 0x070 | 4 | decoderID | unsigned int |
| 0x074 | 4 | codec | unsigned int |
| 0x078 | 4 | dmaHwCrc32Enable | unsigned int |
| 0x07C | 4 | dmaHwCrc32Value | unsigned int |
| 0x080 | 4 | dmaHwCrc32Value2 | unsigned int |

#### `rvcn_dec_avc_its_t`

struct, 224 bytes, alignment 1; also named `rvcn_dec_avc_its_s`.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 96 | scaling_list_4x4 | unsigned char[6][16] |
| 0x060 | 128 | scaling_list_8x8 | unsigned char[2][64] |

#### `rvcn_dec_hevc_its_t`

struct, 992 bytes, alignment 1; also named `rvcn_dec_hevc_its_s`.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 96 | scaling_list_4x4 | unsigned char[6][16] |
| 0x060 | 384 | scaling_list_8x8 | unsigned char[6][64] |
| 0x1E0 | 384 | scaling_list_16x16 | unsigned char[6][64] |
| 0x360 | 128 | scaling_list_32x32 | unsigned char[2][64] |

#### `rvcn_dec_vp9_nmv_ctx_mask_t`

struct, 32 bytes, alignment 2; also named `rvcn_dec_vp9_nmv_ctx_mask_s`.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 4 | classes_mask | unsigned short[2] |
| 0x004 | 4 | bits_mask | unsigned short[2] |
| 0x008 | 1 | joints_mask | unsigned char |
| 0x009 | 2 | sign_mask | unsigned char[2] |
| 0x00B | 2 | class0_mask | unsigned char[2] |
| 0x00D | 2 | class0_fp_mask | unsigned char[2] |
| 0x00F | 2 | fp_mask | unsigned char[2] |
| 0x011 | 2 | class0_hp_mask | unsigned char[2] |
| 0x013 | 2 | hp_mask | unsigned char[2] |
| 0x015 | 11 | reserve | unsigned char[11] |

#### `rvcn_dec_vp9_nmv_component_t`

struct, 33 bytes, alignment 1; also named `rvcn_dec_vp9_nmv_component_s`.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 1 | sign | unsigned char |
| 0x001 | 10 | classes | unsigned char[10] |
| 0x00B | 1 | class0 | unsigned char[1] |
| 0x00C | 10 | bits | unsigned char[10] |
| 0x016 | 6 | class0_fp | unsigned char[2][3] |
| 0x01C | 3 | fp | unsigned char[3] |
| 0x01F | 1 | class0_hp | unsigned char |
| 0x020 | 1 | hp | unsigned char |

#### `rvcn_dec_vp9_probs_t`

struct, 2072 bytes, alignment 2; also named `rvcn_dec_vp9_probs_s`.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 32 | nmvc_mask | rvcn_dec_vp9_nmv_ctx_mask_t |
| 0x020 | 1728 | coef_probs | unsigned char[4][2][2][6][6][3] |
| 0x6E0 | 36 | y_mode_prob | unsigned char[4][9] |
| 0x704 | 90 | uv_mode_prob | unsigned char[10][9] |
| 0x75E | 10 | single_ref_prob | unsigned char[5][2] |
| 0x768 | 8 | switchable_interp_prob | unsigned char[4][2] |
| 0x770 | 48 | partition_prob | unsigned char[16][3] |
| 0x7A0 | 21 | inter_mode_probs | unsigned char[7][3] |
| 0x7B5 | 3 | mbskip_probs | unsigned char[3] |
| 0x7B8 | 4 | intra_inter_prob | unsigned char[4] |
| 0x7BC | 5 | comp_inter_prob | unsigned char[5] |
| 0x7C1 | 5 | comp_ref_prob | unsigned char[5] |
| 0x7C6 | 6 | tx_probs_32x32 | unsigned char[2][3] |
| 0x7CC | 4 | tx_probs_16x16 | unsigned char[2][2] |
| 0x7D0 | 2 | tx_probs_8x8 | unsigned char[2][1] |
| 0x7D2 | 3 | mv_joints | unsigned char[3] |
| 0x7D5 | 66 | mv_comps | rvcn_dec_vp9_nmv_component_t[2] |

#### `rvcn_dec_vp9_probs_segment_t`

struct, 2560 bytes, alignment 4; also named `rvcn_dec_vp9_probs_segment_s`.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 2304 | (anonymous) | union |
| 0x000 | 2072 | probs | rvcn_dec_vp9_probs_t |
| 0x000 | 2304 | probs_data | unsigned char[RDECODE_VP9_PROBS_DATA_SIZE = 2304] |
| 0x900 | 256 | (anonymous) | union |
| 0x900 | 52 | seg | struct |
| 0x900 | 32 | seg.feature_data | unsigned int[8] |
| 0x920 | 7 | seg.tree_probs | unsigned char[7] |
| 0x927 | 3 | seg.pred_probs | unsigned char[3] |
| 0x92A | 1 | seg.abs_delta | unsigned char |
| 0x92B | 8 | seg.feature_mask | unsigned char[8] |
| 0x900 | 256 | segment_data | unsigned char[256] |

#### `rvcn_dec_av1_fg_init_buf_t`

struct, 20480 bytes, alignment 2; also named `rvcn_dec_av1_fg_init_buf_s`.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 12288 | luma_grain_block | short[64][96] |
| 0x3000 | 3072 | cb_grain_block | short[32][48] |
| 0x3C00 | 3072 | cr_grain_block | short[32][48] |
| 0x4800 | 512 | scaling_lut_y | short[256] |
| 0x4A00 | 512 | scaling_lut_cb | short[256] |
| 0x4C00 | 512 | scaling_lut_cr | short[256] |
| 0x4E00 | 512 | temp_tile_left_seed | unsigned short[256] |

#### `rvcn_dec_av1_segment_fg_t`

struct, 20736 bytes, alignment 2; also named `rvcn_dec_av1_segment_fg_s`.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 256 | (anonymous) | union |
| 0x000 | 136 | seg | struct |
| 0x000 | 128 | seg.feature_data | unsigned char[128] |
| 0x080 | 8 | seg.feature_mask | unsigned char[8] |
| 0x000 | 256 | segment_data | unsigned char[256] |
| 0x100 | 20480 | fg_buf | rvcn_dec_av1_fg_init_buf_t |

#### `ac_vcn_dec_reg`

struct, 20 bytes, alignment 4.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 4 | data0 | uint32_t |
| 0x004 | 4 | data1 | uint32_t |
| 0x008 | 4 | data2 | uint32_t |
| 0x00C | 4 | cmd | uint32_t |
| 0x010 | 4 | cntl | uint32_t |
