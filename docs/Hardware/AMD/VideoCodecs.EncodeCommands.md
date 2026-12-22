# AMD video codecs: encoder IB commands (VCE, UVD-ENC, VCN-ENC)

Generated companion of [VideoCodecs.md](VideoCodecs.md). Part 1 lists the command identifiers and constants;
part 2 the structures that the encoder firmware writes to memory (feedback and statistics); part 3 the dword
layout of every encoder IB packet as the radeonsi driver emits it, followed by the packet order of each task.

Every packet has the same two-dword header: dword 0 is the packet size in bytes including the header,
dword 1 the command (parameter) identifier. The payload follows in the order shown. In part 3 the "Item"
column numbers the payload items in emission order; an item whose condition column names a `for` loop is
repeated once per iteration, and an item under an `if` is present only when the condition holds, so the
dword index of later items shifts accordingly. Field names refer to the driver's parameter structures
(for VCN encode these are the `rvcn_enc_*` structures of `ac_vcn_enc.h`); an address is always written as two
dwords, bits 63:32 first, unless an "address swap" is noted (bits 31:0 first). Command identifiers written as
`cmd.<name>` are per-firmware-generation values from the table "VCN encode parameter identifiers".

Source files (Mesa 3a97c266): `mesa/src/amd/common/ac_vcn_enc.h`, `mesa/src/amd/common/ac_vcn_enc.c`,
`mesa/src/gallium/drivers/radeonsi/mm/radeon_vce.h`, `mesa/src/gallium/drivers/radeonsi/mm/radeon_uvd_enc.h`,
`mesa/src/gallium/drivers/radeonsi/mm/radeon_vcn_enc.h`, and the emitters listed in
part 3.

## Part 1: identifiers and constants

### Constants from `mesa/src/amd/common/ac_vcn_enc.h`

| Name | Value |
|---|---|
| RENCODE_IB_OP_INITIALIZE | 0x01000001 |
| RENCODE_IB_OP_CLOSE_SESSION | 0x01000002 |
| RENCODE_IB_OP_ENCODE | 0x01000003 |
| RENCODE_IB_OP_INIT_RC | 0x01000004 |
| RENCODE_IB_OP_INIT_RC_VBV_BUFFER_LEVEL | 0x01000005 |
| RENCODE_IB_OP_SET_SPEED_ENCODING_MODE | 0x01000006 |
| RENCODE_IB_OP_SET_BALANCE_ENCODING_MODE | 0x01000007 |
| RENCODE_IB_OP_SET_QUALITY_ENCODING_MODE | 0x01000008 |
| RENCODE_IB_OP_SET_HIGH_QUALITY_ENCODING_MODE | 0x01000009 |
| RENCODE_IF_MAJOR_VERSION_MASK | 0xFFFF0000 |
| RENCODE_IF_MAJOR_VERSION_SHIFT | 16 |
| RENCODE_IF_MINOR_VERSION_MASK | 0x0000FFFF |
| RENCODE_IF_MINOR_VERSION_SHIFT | 0 |
| RENCODE_ENGINE_TYPE_ENCODE | 1 |
| RENCODE_ENCODE_STANDARD_HEVC | 0 |
| RENCODE_ENCODE_STANDARD_H264 | 1 |
| RENCODE_ENCODE_STANDARD_AV1 | 2 |
| RENCODE_PREENCODE_MODE_NONE | 0x00000000 |
| RENCODE_PREENCODE_MODE_1X | 0x00000001 |
| RENCODE_PREENCODE_MODE_2X | 0x00000002 |
| RENCODE_PREENCODE_MODE_4X | 0x00000004 |
| RENCODE_VBAQ_NONE | 0x00000000 |
| RENCODE_VBAQ_AUTO | 0x00000001 |
| RENCODE_PRESET_MODE_SPEED | 0x00000000 |
| RENCODE_PRESET_MODE_BALANCE | 0x00000001 |
| RENCODE_PRESET_MODE_QUALITY | 0x00000002 |
| RENCODE_PRESET_MODE_HIGH_QUALITY | 0x00000003 |
| RENCODE_H264_SLICE_CONTROL_MODE_FIXED_MBS | 0x00000000 |
| RENCODE_H264_SLICE_CONTROL_MODE_FIXED_BITS | 0x00000001 |
| RENCODE_H264_SLICE_CONTROL_MODE_VARIABLE_MBS | 0x00000002 |
| RENCODE_HEVC_SLICE_CONTROL_MODE_FIXED_CTBS | 0x00000000 |
| RENCODE_HEVC_SLICE_CONTROL_MODE_FIXED_BITS | 0x00000001 |
| RENCODE_HEVC_SLICE_CONTROL_MODE_VARIABLE_CTBS | 0x00000002 |
| RENCODE_RATE_CONTROL_METHOD_NONE | 0x00000000 |
| RENCODE_RATE_CONTROL_METHOD_LATENCY_CONSTRAINED_VBR | 0x00000001 |
| RENCODE_RATE_CONTROL_METHOD_PEAK_CONSTRAINED_VBR | 0x00000002 |
| RENCODE_RATE_CONTROL_METHOD_CBR | 0x00000003 |
| RENCODE_RATE_CONTROL_METHOD_QUALITY_VBR | 0x00000004 |
| RENCODE_DIRECT_OUTPUT_NALU_TYPE_AUD | 0x00000000 |
| RENCODE_DIRECT_OUTPUT_NALU_TYPE_VPS | 0x00000001 |
| RENCODE_DIRECT_OUTPUT_NALU_TYPE_SPS | 0x00000002 |
| RENCODE_DIRECT_OUTPUT_NALU_TYPE_PPS | 0x00000003 |
| RENCODE_DIRECT_OUTPUT_NALU_TYPE_PREFIX | 0x00000004 |
| RENCODE_DIRECT_OUTPUT_NALU_TYPE_END_OF_SEQUENCE | 0x00000005 |
| RENCODE_DIRECT_OUTPUT_NALU_TYPE_SEI | 0x00000006 |
| RENCODE_SLICE_HEADER_TEMPLATE_MAX_TEMPLATE_SIZE_IN_DWORDS | 16 |
| RENCODE_SLICE_HEADER_TEMPLATE_MAX_NUM_INSTRUCTIONS | 16 |
| RENCODE_HEADER_INSTRUCTION_END | 0x00000000 |
| RENCODE_HEADER_INSTRUCTION_COPY | 0x00000001 |
| RENCODE_HEVC_HEADER_INSTRUCTION_DEPENDENT_SLICE_END | 0x00010000 |
| RENCODE_HEVC_HEADER_INSTRUCTION_FIRST_SLICE | 0x00010001 |
| RENCODE_HEVC_HEADER_INSTRUCTION_SLICE_SEGMENT | 0x00010002 |
| RENCODE_HEVC_HEADER_INSTRUCTION_SLICE_QP_DELTA | 0x00010003 |
| RENCODE_HEVC_HEADER_INSTRUCTION_SAO_ENABLE | 0x00010004 |
| RENCODE_HEVC_HEADER_INSTRUCTION_LOOP_FILTER_ACROSS_SLICES_ENABLE | 0x00010005 |
| RENCODE_HEVC_HEADER_INSTRUCTION_SLICE_SEGMENT_ADDRESS | 0x00010006 |
| RENCODE_HEVC_HEADER_INSTRUCTION_DEPENDENT_SLICE_SEGMENT_FLAG | 0x00010007 |
| RENCODE_H264_HEADER_INSTRUCTION_FIRST_MB | 0x00020000 |
| RENCODE_H264_HEADER_INSTRUCTION_SLICE_QP_DELTA | 0x00020001 |
| RENCODE_HEVC_SEI_TYPE_MDCV | 137 |
| RENCODE_HEVC_SEI_TYPE_CLL | 144 |
| RENCODE_AV1_BITSTREAM_INSTRUCTION_OBU_START | 0x00000002 |
| RENCODE_AV1_BITSTREAM_INSTRUCTION_OBU_SIZE | 0x00000003 |
| RENCODE_AV1_BITSTREAM_INSTRUCTION_OBU_END | 0x00000004 |
| RENCODE_AV1_BITSTREAM_INSTRUCTION_END | RENCODE_HEADER_INSTRUCTION_END |
| RENCODE_AV1_BITSTREAM_INSTRUCTION_COPY | RENCODE_HEADER_INSTRUCTION_COPY |
| RENCODE_AV1_BITSTREAM_INSTRUCTION_ALLOW_HIGH_PRECISION_MV | 0x00000005 |
| RENCODE_AV1_BITSTREAM_INSTRUCTION_DELTA_LF_PARAMS | 0x00000006 |
| RENCODE_AV1_BITSTREAM_INSTRUCTION_READ_INTERPOLATION_FILTER | 0x00000007 |
| RENCODE_AV1_BITSTREAM_INSTRUCTION_LOOP_FILTER_PARAMS | 0x00000008 |
| RENCODE_AV1_BITSTREAM_INSTRUCTION_DELTA_Q_PARAMS | 0x0000000b |
| RENCODE_AV1_BITSTREAM_INSTRUCTION_CDEF_PARAMS | 0x0000000c |
| RENCODE_AV1_BITSTREAM_INSTRUCTION_READ_TX_MODE | 0x0000000d |
| RENCODE_AV1_BITSTREAM_INSTRUCTION_TILE_GROUP_OBU | 0x0000000e |
| RENCODE_V4_AV1_BITSTREAM_INSTRUCTION_TILE_INFO | 0x00000009 |
| RENCODE_V4_AV1_BITSTREAM_INSTRUCTION_QUANTIZATION_PARAMS | 0x0000000a |
| RENCODE_V5_AV1_BITSTREAM_INSTRUCTION_CONTEXT_UPDATE_TILE_ID | 0x00000009 |
| RENCODE_V5_AV1_BITSTREAM_INSTRUCTION_BASE_Q_IDX | 0x0000000a |
| RENCODE_OBU_START_TYPE_FRAME | 1 |
| RENCODE_OBU_START_TYPE_FRAME_HEADER | 2 |
| RENCODE_OBU_START_TYPE_TILE_GROUP | 3 |
| RENCODE_OBU_TYPE_SEQUENCE_HEADER | 1 |
| RENCODE_OBU_TYPE_TEMPORAL_DELIMITER | 2 |
| RENCODE_OBU_TYPE_FRAME_HEADER | 3 |
| RENCODE_OBU_TYPE_TILE_GROUP | 4 |
| RENCODE_OBU_TYPE_METADATA | 5 |
| RENCODE_OBU_TYPE_FRAME | 6 |
| RENCODE_OBU_TYPE_REDUNDANT_FRAME_HEADER | 7 |
| RENCODE_OBU_TYPE_TILE_LIST | 8 |
| RENCODE_OBU_TYPE_PADDING | 15 |
| RENCODE_METADATA_TYPE_HDR_CLL | 1 |
| RENCODE_METADATA_TYPE_HDR_MDCV | 2 |
| RENCODE_METADATA_TYPE_ITUT_T35 | 4 |
| RENCODE_METADATA_TYPE_TIMECODE | 5 |
| RENCODE_AV1_MV_PRECISION_ALLOW_HIGH_PRECISION | 0x00 |
| RENCODE_AV1_MV_PRECISION_DISALLOW_HIGH_PRECISION | 0x10 |
| RENCODE_AV1_MV_PRECISION_FORCE_INTEGER_MV | 0x30 |
| RENCODE_AV1_CDEF_MODE_DISABLE | 0 |
| RENCODE_AV1_CDEF_MODE_ENABLE | 1 |
| RENCODE_AV1_NUM_REF_FRAMES | 8 |
| RENCODE_AV1_REFS_PER_FRAME | 7 |
| RENCODE_AV1_SDB_FRAME_CONTEXT_SIZE | 947200 |
| RENCODE_AV1_FRAME_CONTEXT_CDF_TABLE_SIZE | 22528 |
| RENCODE_AV1_CDEF_ALGORITHM_FRAME_CONTEXT_SIZE | (64 * 8 * 3) |
| RENCODE_AV1_CDEF_MAX_NUM | 8 |
| RENCODE_MAX_METADATA_BUFFER_SIZE_PER_FRAME | 1024 |
| RENCODE_AV1_MAX_TILE_COLS | 64 |
| RENCODE_AV1_MAX_TILE_ROWS | 64 |
| RENCODE_AV1_MAX_TILE_AREA | (4096 * 2304) |
| RENCODE_AV1_MAX_TILE_WIDTH | 4096 |
| RENCODE_AV1_MAX_TILE_HEIGHT | 4096 |
| RENCODE_INVALID_COLOC_OFFSET | 0XFFFFFFFF |
| RENCODE_PICTURE_TYPE_B | 0 |
| RENCODE_PICTURE_TYPE_P | 1 |
| RENCODE_PICTURE_TYPE_I | 2 |
| RENCODE_PICTURE_TYPE_P_SKIP | 3 |
| RENCODE_INPUT_SWIZZLE_MODE_LINEAR | 0 |
| RENCODE_INPUT_SWIZZLE_MODE_256B_S | 1 |
| RENCODE_INPUT_SWIZZLE_MODE_4kB_S | 5 |
| RENCODE_INPUT_SWIZZLE_MODE_64kB_S | 9 |
| RENCODE_H264_PICTURE_STRUCTURE_FRAME | 0 |
| RENCODE_H264_PICTURE_STRUCTURE_TOP_FIELD | 1 |
| RENCODE_H264_PICTURE_STRUCTURE_BOTTOM_FIELD | 2 |
| RENCODE_H264_INTERLACING_MODE_PROGRESSIVE | 0 |
| RENCODE_H264_INTERLACING_MODE_INTERLACED_STACKED | 1 |
| RENCODE_H264_INTERLACING_MODE_INTERLACED_INTERLEAVED | 2 |
| RENCODE_H264_DISABLE_DEBLOCKING_FILTER_IDC_ENABLE | 0 |
| RENCODE_H264_DISABLE_DEBLOCKING_FILTER_IDC_DISABLE | 1 |
| RENCODE_H264_DISABLE_DEBLOCKING_FILTER_IDC_DISABLE_ACROSS_SLICE_BOUNDARY | 2 |
| RENCODE_INTRA_REFRESH_MODE_NONE | 0 |
| RENCODE_INTRA_REFRESH_MODE_CTB_MB_ROWS | 1 |
| RENCODE_INTRA_REFRESH_MODE_CTB_MB_COLUMNS | 2 |
| RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES | 34 |
| RENCODE_REC_SWIZZLE_MODE_LINEAR | 0 |
| RENCODE_REC_SWIZZLE_MODE_256B_S | 1 |
| RENCODE_REC_SWIZZLE_MODE_256B_D | 2 |
| RENCODE_REC_SWIZZLE_MODE_8x8_1D_THIN_12_24BPP | 0x10000001 |
| RENCODE_REC_SWIZZLE_MODE_8x8_1D_THIN_12_24BPP_VCN4 | 0x10000000 |
| RENCODE_REC_SWIZZLE_MODE_256B_D_GFX12 | 1 |
| RENCODE_VIDEO_BITSTREAM_BUFFER_MODE_LINEAR | 0 |
| RENCODE_VIDEO_BITSTREAM_BUFFER_MODE_CIRCULAR | 1 |
| RENCODE_FEEDBACK_BUFFER_MODE_LINEAR | 0 |
| RENCODE_FEEDBACK_BUFFER_MODE_CIRCULAR | 1 |
| RENCODE_STATISTICS_TYPE_NONE | 0 |
| RENCODE_STATISTICS_TYPE_0 | 1 |
| RENCODE_MAX_NUM_TEMPORAL_LAYERS | 4 |
| PIPE_AV1_ENC_SB_SIZE | 64 |
| PIPE_H265_ENC_CTB_SIZE | 64 |
| PIPE_H264_MB_SIZE | 16 |
| RENCODE_COLOR_VOLUME_G22_BT709 | 0 |
| RENCODE_COLOR_VOLUME_G2084_BT2020 | 514 |
| RENCODE_COLOR_RANGE_FULL | 0 |
| RENCODE_COLOR_RANGE_STUDIO | 1 |
| RENCODE_CHROMA_LOCATION_INTERSTITIAL | 0 |
| RENCODE_CHROMA_LOCATION_CO_SITE | 1 |
| RENCODE_COLOR_BIT_DEPTH_8_BIT | 0 |
| RENCODE_COLOR_BIT_DEPTH_10_BIT | 1 |
| RENCODE_CHROMA_SUBSAMPLING_4_2_0 | 0 |
| RENCODE_CHROMA_SUBSAMPLING_4_4_4 | 1 |
| RENCODE_COLOR_PACKING_FORMAT_NV12 | 0 |
| RENCODE_COLOR_PACKING_FORMAT_P010 | 1 |
| RENCODE_COLOR_PACKING_FORMAT_A8R8G8B8 | 4 |
| RENCODE_COLOR_PACKING_FORMAT_A2R10G10B10 | 5 |
| RENCODE_COLOR_PACKING_FORMAT_A8B8G8R8 | 7 |
| RENCODE_COLOR_PACKING_FORMAT_A2B10G10R10 | 8 |
| RENCODE_COLOR_SPACE_YUV | 0 |
| RENCODE_COLOR_SPACE_RGB | 1 |
| RENCODE_AV1_CDEF_MODE_DEFAULT | 1 |
| RENCODE_AV1_CDEF_MODE_EXPLICIT | 2 |
| RENCODE_AV1_TILE_CONFIG_MAX_NUM_COLS | 2 |
| RENCODE_AV1_TILE_CONFIG_MAX_NUM_ROWS | 16 |
| RENCODE_AV1_CONTEXT_UPDATE_TILE_ID_MODE_CUSTOMIZED | 1 |
| RENCODE_AV1_CONTEXT_UPDATE_TILE_ID_MODE_DEFAULT | 2 |
| RENCODE_H264_MAX_REFERENCE_LIST_SIZE | 32 |
| RENCODE_HEVC_MAX_REFERENCE_LIST_SIZE | 15 |
| RENCODE_QP_MAP_TYPE_NONE | 0 |
| RENCODE_QP_MAP_TYPE_DELTA | 1 |
| RENCODE_QP_MAP_TYPE_MAP_PA | 4 |
| RENCODE_QP_MAP_MAX_REGIONS | 32 |
| RENCODE_QP_MAP_UNIFIED_QP_BITS_SHIFT | 7 |
| RENCODE_MAX_NUM_SLICES | 32 |

### VCN encode parameter identifiers from `mesa/src/amd/common/ac_vcn_enc.c`

| Name | Value |
|---|---|
| RENCODE_IB_PARAM_SESSION_INFO | 0x00000001 |
| RENCODE_IB_PARAM_TASK_INFO | 0x00000002 |
| RENCODE_IB_PARAM_SESSION_INIT | 0x00000003 |
| RENCODE_IB_PARAM_LAYER_CONTROL | 0x00000004 |
| RENCODE_IB_PARAM_LAYER_SELECT | 0x00000005 |
| RENCODE_IB_PARAM_RATE_CONTROL_SESSION_INIT | 0x00000006 |
| RENCODE_IB_PARAM_RATE_CONTROL_LAYER_INIT | 0x00000007 |
| RENCODE_IB_PARAM_RATE_CONTROL_PER_PICTURE | 0x00000008 |
| RENCODE_IB_PARAM_QUALITY_PARAMS | 0x00000009 |
| RENCODE_IB_PARAM_SLICE_HEADER | 0x0000000a |
| RENCODE_IB_PARAM_ENCODE_PARAMS | 0x0000000b |
| RENCODE_IB_PARAM_INTRA_REFRESH | 0x0000000c |
| RENCODE_IB_PARAM_ENCODE_CONTEXT_BUFFER | 0x0000000d |
| RENCODE_IB_PARAM_VIDEO_BITSTREAM_BUFFER | 0x0000000e |
| RENCODE_IB_PARAM_FEEDBACK_BUFFER | 0x00000010 |
| RENCODE_IB_PARAM_RATE_CONTROL_PER_PICTURE_EX | 0x0000001d |
| RENCODE_IB_PARAM_DIRECT_OUTPUT_NALU | 0x00000020 |
| RENCODE_IB_PARAM_QP_MAP | 0x00000021 |
| RENCODE_IB_PARAM_ENCODE_LATENCY | 0x00000022 |
| RENCODE_IB_PARAM_ENCODE_STATISTICS | 0x00000024 |
| RENCODE_HEVC_IB_PARAM_SLICE_CONTROL | 0x00100001 |
| RENCODE_HEVC_IB_PARAM_SPEC_MISC | 0x00100002 |
| RENCODE_HEVC_IB_PARAM_DEBLOCKING_FILTER | 0x00100003 |
| RENCODE_HEVC_IB_PARAM_SLICE_INFO_VAR | 0x00100004 |
| RENCODE_H264_IB_PARAM_SLICE_CONTROL | 0x00200001 |
| RENCODE_H264_IB_PARAM_SPEC_MISC | 0x00200002 |
| RENCODE_H264_IB_PARAM_ENCODE_PARAMS | 0x00200003 |
| RENCODE_H264_IB_PARAM_DEBLOCKING_FILTER | 0x00200004 |
| RENCODE_H264_IB_PARAM_SLICE_INFO_VAR | 0x00200005 |
| RENCODE_V2_IB_PARAM_DIRECT_OUTPUT_NALU | 0x0000000a |
| RENCODE_V2_IB_PARAM_SLICE_HEADER | 0x0000000b |
| RENCODE_V2_IB_PARAM_INPUT_FORMAT | 0x0000000c |
| RENCODE_V2_IB_PARAM_OUTPUT_FORMAT | 0x0000000d |
| RENCODE_V2_IB_PARAM_ENCODE_PARAMS | 0x0000000f |
| RENCODE_V2_IB_PARAM_INTRA_REFRESH | 0x00000010 |
| RENCODE_V2_IB_PARAM_ENCODE_CONTEXT_BUFFER | 0x00000011 |
| RENCODE_V2_IB_PARAM_VIDEO_BITSTREAM_BUFFER | 0x00000012 |
| RENCODE_V2_IB_PARAM_QP_MAP | 0x00000014 |
| RENCODE_V2_IB_PARAM_FEEDBACK_BUFFER | 0x00000015 |
| RENCODE_V2_IB_PARAM_ENCODE_LATENCY | 0x00000018 |
| RENCODE_V2_IB_PARAM_ENCODE_STATISTICS | 0x00000019 |
| RENCODE_V4_IB_PARAM_CDF_DEFAULT_TABLE_BUFFER | 0x00000019 |
| RENCODE_V4_IB_PARAM_ENCODE_STATISTICS | 0x0000001a |
| RENCODE_V4_AV1_IB_PARAM_SPEC_MISC | 0x00300001 |
| RENCODE_V4_AV1_IB_PARAM_BITSTREAM_INSTRUCTION | 0x00300002 |
| RENCODE_V5_IB_PARAM_METADATA_BUFFER | 0x0000001c |
| RENCODE_V5_IB_PARAM_ENCODE_CONTEXT_BUFFER_OVERRIDE | 0x0000001d |
| RENCODE_V5_HEVC_IB_PARAM_ENCODE_PARAMS | 0x00100004 |
| RENCODE_V5_HEVC_IB_PARAM_SLICE_INFO_VAR | 0x00100005 |
| RENCODE_V5_AV1_IB_PARAM_TILE_CONFIG | 0x00300002 |
| RENCODE_V5_AV1_IB_PARAM_BITSTREAM_INSTRUCTION | 0x00300003 |
| RENCODE_V5_AV1_IB_PARAM_ENCODE_PARAMS | 0x00300004 |

### Constants from `mesa/src/gallium/drivers/radeonsi/mm/radeon_vce.h`

| Name | Value |
|---|---|
| RVCE_MAX_AUX_BUFFER_NUM | 4 |
| RVCE_MAX_BITSTREAM_OUTPUT_ROW_SIZE | (4096 * 16 * 2.5) = 163840 bytes |

`RVCE_MAX_BITSTREAM_OUTPUT_ROW_SIZE` is written as a floating-point expression in the header; the emitter stores it into a
dword (163840, the size of each auxiliary bitstream-row buffer of the dual-pipe encoder, packet `0x05000002`: eight offsets
0, 163840, ... then eight sizes of 163840). radeonsi treats Tonga and later VCE 3.x parts as dual-pipe except Stoney, Polaris 11,
Polaris 12 and VegaM, and then reserves `RVCE_MAX_AUX_BUFFER_NUM` x that size x 2 = 1310720 bytes at the start of the CPB buffer
for them (the reference frames follow).

### Constants from `mesa/src/gallium/drivers/radeonsi/mm/radeon_uvd_enc.h`

| Name | Value |
|---|---|
| RENC_UVD_FW_INTERFACE_MAJOR_VERSION | 1 |
| RENC_UVD_FW_INTERFACE_MINOR_VERSION | 1 |
| RENC_UVD_IB_PARAM_SESSION_INFO | 0x00000001 |
| RENC_UVD_IB_PARAM_TASK_INFO | 0x00000002 |
| RENC_UVD_IB_PARAM_SESSION_INIT | 0x00000003 |
| RENC_UVD_IB_PARAM_LAYER_CONTROL | 0x00000004 |
| RENC_UVD_IB_PARAM_LAYER_SELECT | 0x00000005 |
| RENC_UVD_IB_PARAM_SLICE_CONTROL | 0x00000006 |
| RENC_UVD_IB_PARAM_SPEC_MISC | 0x00000007 |
| RENC_UVD_IB_PARAM_RATE_CONTROL_SESSION_INIT | 0x00000008 |
| RENC_UVD_IB_PARAM_RATE_CONTROL_LAYER_INIT | 0x00000009 |
| RENC_UVD_IB_PARAM_RATE_CONTROL_PER_PICTURE | 0x0000000a |
| RENC_UVD_IB_PARAM_SLICE_HEADER | 0x0000000b |
| RENC_UVD_IB_PARAM_ENCODE_PARAMS | 0x0000000c |
| RENC_UVD_IB_PARAM_QUALITY_PARAMS | 0x0000000d |
| RENC_UVD_IB_PARAM_DEBLOCKING_FILTER | 0x0000000e |
| RENC_UVD_IB_PARAM_INTRA_REFRESH | 0x0000000f |
| RENC_UVD_IB_PARAM_ENCODE_CONTEXT_BUFFER | 0x00000010 |
| RENC_UVD_IB_PARAM_VIDEO_BITSTREAM_BUFFER | 0x00000011 |
| RENC_UVD_IB_PARAM_FEEDBACK_BUFFER | 0x00000012 |
| RENC_UVD_IB_PARAM_INSERT_NALU_BUFFER | 0x00000013 |
| RENC_UVD_IB_PARAM_FEEDBACK_BUFFER_ADDITIONAL | 0x00000014 |
| RENC_UVD_IB_OP_INITIALIZE | 0x08000001 |
| RENC_UVD_IB_OP_CLOSE_SESSION | 0x08000002 |
| RENC_UVD_IB_OP_ENCODE | 0x08000003 |
| RENC_UVD_IB_OP_INIT_RC | 0x08000004 |
| RENC_UVD_IB_OP_INIT_RC_VBV_BUFFER_LEVEL | 0x08000005 |
| RENC_UVD_IB_OP_SET_SPEED_ENCODING_MODE | 0x08000006 |
| RENC_UVD_IB_OP_SET_BALANCE_ENCODING_MODE | 0x08000007 |
| RENC_UVD_IB_OP_SET_QUALITY_ENCODING_MODE | 0x08000008 |
| RENC_UVD_IF_MAJOR_VERSION_MASK | 0xFFFF0000 |
| RENC_UVD_IF_MAJOR_VERSION_SHIFT | 16 |
| RENC_UVD_IF_MINOR_VERSION_MASK | 0x0000FFFF |
| RENC_UVD_IF_MINOR_VERSION_SHIFT | 0 |
| RENC_UVD_PREENCODE_MODE_NONE | 0x00000000 |
| RENC_UVD_PREENCODE_MODE_1X | 0x00000001 |
| RENC_UVD_PREENCODE_MODE_2X | 0x00000002 |
| RENC_UVD_PREENCODE_MODE_4X | 0x00000004 |
| RENC_UVD_SLICE_CONTROL_MODE_FIXED_CTBS | 0x00000000 |
| RENC_UVD_SLICE_CONTROL_MODE_FIXED_BITS | 0x00000001 |
| RENC_UVD_RATE_CONTROL_METHOD_NONE | 0x00000000 |
| RENC_UVD_RATE_CONTROL_METHOD_LATENCY_CONSTRAINED_VBR | 0x00000001 |
| RENC_UVD_RATE_CONTROL_METHOD_PEAK_CONSTRAINED_VBR | 0x00000002 |
| RENC_UVD_RATE_CONTROL_METHOD_CBR | 0x00000003 |
| RENC_UVD_NALU_TYPE_AUD | 0x00000001 |
| RENC_UVD_NALU_TYPE_VPS | 0x00000002 |
| RENC_UVD_NALU_TYPE_SPS | 0x00000003 |
| RENC_UVD_NALU_TYPE_PPS | 0x00000004 |
| RENC_UVD_NALU_TYPE_END_OF_SEQUENCE | 0x00000005 |
| RENC_UVD_SLICE_HEADER_TEMPLATE_MAX_TEMPLATE_SIZE_IN_DWORDS | 16 |
| RENC_UVD_SLICE_HEADER_TEMPLATE_MAX_NUM_INSTRUCTIONS | 16 |
| RENC_UVD_HEADER_INSTRUCTION_END | 0 |
| RENC_UVD_HEADER_INSTRUCTION_DEPENDENT_SLICE_END | 1 |
| RENC_UVD_HEADER_INSTRUCTION_COPY | 2 |
| RENC_UVD_HEADER_INSTRUCTION_FIRST_SLICE | 3 |
| RENC_UVD_HEADER_INSTRUCTION_SLICE_SEGMENT | 4 |
| RENC_UVD_HEADER_INSTRUCTION_SLICE_QP_DELTA | 5 |
| RENC_UVD_PICTURE_TYPE_B | 0 |
| RENC_UVD_PICTURE_TYPE_P | 1 |
| RENC_UVD_PICTURE_TYPE_I | 2 |
| RENC_UVD_PICTURE_TYPE_P_SKIP | 3 |
| RENC_UVD_SWIZZLE_MODE_LINEAR | 0 |
| RENC_UVD_SWIZZLE_MODE_256B_D | 2 |
| RENC_UVD_SWIZZLE_MODE_4kB_D | 6 |
| RENC_UVD_SWIZZLE_MODE_64kB_D | 10 |
| RENC_UVD_INTRA_REFRESH_MODE_NONE | 0 |
| RENC_UVD_INTRA_REFRESH_MODE_CTB_MB_ROWS | 1 |
| RENC_UVD_INTRA_REFRESH_MODE_CTB_MB_COLUMNS | 2 |
| RENC_UVD_MAX_NUM_RECONSTRUCTED_PICTURES | 34 |
| RENC_UVD_ADDR_MODE_LINEAR | 0 |
| RENC_UVD_ADDR_MODE_PELE_8X8_1D | 1 |
| RENC_UVD_ADDR_MODE_32AS8_88 | 2 |
| RENC_UVD_ARRAY_MODE_LINEAR | 0 |
| RENC_UVD_ARRAY_MODE_PELE_8X8_1D | 2 |
| RENC_UVD_ARRAY_MODE_2D_TILED_THIN1 | 4 |
| RENC_UVD_VIDEO_BITSTREAM_BUFFER_MODE_LINEAR | 0 |
| RENC_UVD_VIDEO_BITSTREAM_BUFFER_MODE_CIRCULAR | 1 |
| RENC_UVD_FEEDBACK_BUFFER_MODE_LINEAR | 0 |
| RENC_UVD_FEEDBACK_BUFFER_MODE_CIRCULAR | 1 |
| RENC_UVD_FEEDBACK_STATUS_OK | 0x00000000 |
| RENC_UVD_FEEDBACK_STATUS_NOT_ENCODED | 0x10000001 |

### VCN encode parameter identifier selection

The firmware generations use different identifiers for the same parameter. The driver starts from the
unprefixed `RENCODE_IB_PARAM_*`, `RENCODE_HEVC_IB_PARAM_*` and `RENCODE_H264_IB_PARAM_*` values (VCN 1.x),
replaces them with the `RENCODE_V2_*` values from VCN 2.0 on, adds or replaces the `RENCODE_V4_*` values
(AV1, CDF default table, statistics, H.264/HEVC variable slice info) from VCN 4.0 on, and the `RENCODE_V5_*`
values from VCN 5.0 on. Where a `V4`/`V5` name has the same value as an older name the newer meaning applies
on that generation.

## Part 2: memory written by the encoder firmware

#### `rvcn_encode_stats_type_0_t`

struct, 56 bytes, alignment 4; also named `rvcn_encode_stats_type_0_s`.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 4 | qp_frame | uint32_t |
| 0x004 | 4 | qp_avg_ctb | uint32_t |
| 0x008 | 4 | qp_max_ctb | uint32_t |
| 0x00C | 4 | qp_min_ctb | uint32_t |
| 0x010 | 4 | pix_intra | uint32_t |
| 0x014 | 4 | pix_inter | uint32_t |
| 0x018 | 4 | pix_skip | uint32_t |
| 0x01C | 4 | bitcount_residual | uint32_t |
| 0x020 | 4 | bitcount_all_minus_header | uint32_t |
| 0x024 | 4 | bitcount_motion | uint32_t |
| 0x028 | 4 | bitcount_inter | uint32_t |
| 0x02C | 4 | bitcount_intra | uint32_t |
| 0x030 | 4 | mv_x_frame | uint32_t |
| 0x034 | 4 | mv_y_frame | uint32_t |

#### `rvcn_enc_stats_t`

struct, 12 bytes, alignment 4; also named `rvcn_encode_stats_s`.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 4 | encode_stats_type | uint32_t |
| 0x004 | 4 | encode_stats_buffer_address_hi | uint32_t |
| 0x008 | 4 | encode_stats_buffer_address_lo | uint32_t |

#### `rvcn_enc_qp_map_region`

struct, 24 bytes, alignment 4.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 1 | is_valid | bool |
| 0x004 | 4 | qp_delta | int32_t |
| 0x008 | 4 | x_in_unit | uint32_t |
| 0x00C | 4 | y_in_unit | uint32_t |
| 0x010 | 4 | width_in_unit | uint32_t |
| 0x014 | 4 | height_in_unit | uint32_t |

#### `rvcn_enc_qp_map_t`

struct, 796 bytes, alignment 4; also named `rvcn_enc_qp_map_s`.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 4 | qp_map_type | uint32_t |
| 0x004 | 4 | qp_map_buffer_address_hi | uint32_t |
| 0x008 | 4 | qp_map_buffer_address_lo | uint32_t |
| 0x00C | 4 | qp_map_pitch | uint32_t |
| 0x010 | 4 | version | enum |
| 0x014 | 4 | width_in_block | uint32_t |
| 0x018 | 4 | height_in_block | uint32_t |
| 0x01C | 768 | map | rvcn_enc_qp_map_region[RENCODE_QP_MAP_MAX_REGIONS = 32] |

`version` is an anonymous enum inside the structure: `RENCODE_QP_MAP_LEGACY` 0 (one 32-bit word per map unit; VCN 1-4),
`RENCODE_QP_MAP_VCN5` 1 (one 32-bit word per two units, and the map width aligned to two units; VCN 5). It selects how the driver
fills the QP map buffer, not a value sent to the firmware.

#### `radeon_uvd_enc_feedback_t`

struct, 40 bytes, alignment 4; also named `radeon_uvd_enc_feedback_s`.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 4 | task_id | uint32_t |
| 0x004 | 4 | first_in_task | uint32_t |
| 0x008 | 4 | last_in_task | uint32_t |
| 0x00C | 4 | status | uint32_t |
| 0x010 | 4 | has_bitstream | uint32_t |
| 0x014 | 4 | bitstream_offset | uint32_t |
| 0x018 | 4 | bitstream_size | uint32_t |
| 0x01C | 4 | enabled_filler_data | uint32_t |
| 0x020 | 4 | filler_data_size | uint32_t |
| 0x024 | 4 | extra_bytes | uint32_t |

#### `ruvd_enc_output_unit_segment`

struct, 12 bytes, alignment 4.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 1 | is_slice | bool |
| 0x004 | 4 | size | unsigned |
| 0x008 | 4 | offset | unsigned |

#### `rvce_output_unit_segment`

struct, 12 bytes, alignment 4.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 1 | is_slice | bool |
| 0x004 | 4 | size | unsigned |
| 0x008 | 4 | offset | unsigned |

#### `rvcn_enc_output_unit_segment`

struct, 12 bytes, alignment 4.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 1 | is_slice | bool |
| 0x004 | 4 | size | unsigned |
| 0x008 | 4 | offset | unsigned |

Feedback dwords the driver reads (all generations): VCE reads dword 1 (non-zero when the task
completed with data), and takes the bitstream size as dword 4 minus dword 9. VCN encode reads dword 1 the same
way and takes the size as dword 6 minus dword 8. UVD-ENC reads `status` (0 on success) and takes
`bitstream_size - extra_bytes` from `radeon_uvd_enc_feedback_t`.

## Part 3: packet layouts as emitted

### Emitter `mesa/src/gallium/drivers/radeonsi/mm/radeon_vce.c`

#### task_info: packet `0x00000002`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id 0x00000002 | always |
| 2 | ti.offset_of_next_task_info | always |
| 3 | ti.task_operation | always |
| 4 | ti.reference_picture_dependency | always |
| 5 | ti.collocate_flag_dependency | always |
| 6 | ti.feedback_index | always |
| 7 | ti.video_bitstream_ring_index | always |

#### create: packet `0x01000001`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id 0x01000001 | always |
| 2 | ec.enc_use_circular_buffer | always |
| 3 | pic.seq.profile_idc | always |
| 4 | pic.seq.level_idc | always |
| 5 | ec.enc_pic_struct_restriction | always |
| 6 | align(base.width, 16) | always |
| 7 | align(base.height, 16) | always |
| 8 | luma->u.legacy.level[0].nblk_x * luma->bpe | if (sscreen->info.gfx_level < GFX9) |
| 9 | chroma->u.legacy.level[0].nblk_x * chroma->bpe | if (sscreen->info.gfx_level < GFX9) |
| 10 | align(luma->u.legacy.level[0].nblk_y, 16) / 8 | if (sscreen->info.gfx_level < GFX9) |
| 11 | luma->u.gfx9.surf_pitch * luma->bpe | else of (if (sscreen->info.gfx_level < GFX9)) |
| 12 | chroma->u.gfx9.surf_pitch * chroma->bpe | else of (if (sscreen->info.gfx_level < GFX9)) |
| 13 | align(luma->u.gfx9.surf_height, 16) / 8 | else of (if (sscreen->info.gfx_level < GFX9)) |
| 14 | addrmode_arraymode_disrdo_distwoinstants | always |
| 15 | ec.enc_pre_encode_context_buffer_offset | if (fw_version >= 52) |
| 16 | ec.enc_pre_encode_input_luma_buffer_offset | if (fw_version >= 52) |
| 17 | ec.enc_pre_encode_input_chroma_buffer_offset | if (fw_version >= 52) |
| 18 | ec.enc_pre_encode_mode_chromaflag_vbaqmode_scenechangesensitivity | if (fw_version >= 52) |

#### encode: packet `0x05000001`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id 0x05000001 | always |
| 2 | address bits 63:32 of dpb->buf (read and written by the engine) | always |
| 3 | address bits 31:0 of dpb->buf | always |

#### encode: packet `0x05000004`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id 0x05000004 | always |
| 2 | address bits 63:32 of bs_handle + bs_offset (written by the engine) | always |
| 3 | address bits 31:0 of bs_handle + bs_offset | always |
| 4 | bs_size - bs_offset | always |

#### encode: packet `0x05000002`

Emitted only when: if (dual_pipe).

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id 0x05000002 | always |
| 2 | aux_offset | for (i = 0; i < 8; ++i) |
| 3 | RVCE_MAX_BITSTREAM_OUTPUT_ROW_SIZE | for (i = 0; i < 8; ++i) |

#### encode: packet `0x03000001`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id 0x03000001 | always |
| 2 | eo.insert_headers | always |
| 3 | eo.picture_structure | always |
| 4 | bs_size - bs_offset | always |
| 5 | eo.force_refresh_map | always |
| 6 | eo.insert_aud | always |
| 7 | eo.end_of_sequence | always |
| 8 | eo.end_of_stream | always |
| 9 | address bits 63:32 of handle + (uint64_t)luma->u.legacy.level[0].offset_256B * 256 (read by the engine) | if (sscreen->info.gfx_level < GFX9) |
| 10 | address bits 31:0 of handle + (uint64_t)luma->u.legacy.level[0].offset_256B * 256 | if (sscreen->info.gfx_level < GFX9) |
| 11 | address bits 63:32 of handle + (uint64_t)chroma->u.legacy.level[0].offset_256B * 256 (read by the engine) | if (sscreen->info.gfx_level < GFX9) |
| 12 | address bits 31:0 of handle + (uint64_t)chroma->u.legacy.level[0].offset_256B * 256 | if (sscreen->info.gfx_level < GFX9) |
| 13 | align(luma->u.legacy.level[0].nblk_y, 16) | if (sscreen->info.gfx_level < GFX9) |
| 14 | luma->u.legacy.level[0].nblk_x * luma->bpe | if (sscreen->info.gfx_level < GFX9) |
| 15 | chroma->u.legacy.level[0].nblk_x * chroma->bpe | if (sscreen->info.gfx_level < GFX9) |
| 16 | address bits 63:32 of handle + luma->u.gfx9.surf_offset (read by the engine) | else of (if (sscreen->info.gfx_level < GFX9)) |
| 17 | address bits 31:0 of handle + luma->u.gfx9.surf_offset | else of (if (sscreen->info.gfx_level < GFX9)) |
| 18 | address bits 63:32 of handle + chroma->u.gfx9.surf_offset (read by the engine) | else of (if (sscreen->info.gfx_level < GFX9)) |
| 19 | address bits 31:0 of handle + chroma->u.gfx9.surf_offset | else of (if (sscreen->info.gfx_level < GFX9)) |
| 20 | align(luma->u.gfx9.surf_height, 16) | else of (if (sscreen->info.gfx_level < GFX9)) |
| 21 | luma->u.gfx9.surf_pitch * luma->bpe | else of (if (sscreen->info.gfx_level < GFX9)) |
| 22 | chroma->u.gfx9.surf_pitch * chroma->bpe | else of (if (sscreen->info.gfx_level < GFX9)) |
| 23 | eo.enc_input_pic_addr_array_disable2pipe_disablemboffload | always |
| 24 | eo.enc_input_pic_tile_config | always |
| 25 | picture_type | always |
| 26 | picture_type == PIPE_H2645_ENC_PICTURE_TYPE_IDR | always |
| 27 | eo.enc_idr_pic_id | always |
| 28 | eo.enc_mgs_key_pic | always |
| 29 | !not_referenced | always |
| 30 | eo.enc_temporal_layer_index | always |
| 31 | eo.num_ref_idx_active_override_flag | always |
| 32 | eo.num_ref_idx_l0_active_minus1 | always |
| 33 | eo.num_ref_idx_l1_active_minus1 | always |
| 34 | eo.enc_ref_list_modification_op[i] | for (i = 0; i < 4; ++i) |
| 35 | eo.enc_ref_list_modification_num[i] | for (i = 0; i < 4; ++i) |
| 36 | eo.enc_decoded_picture_marking_op[i] | for (i = 0; i < 4; ++i) |
| 37 | eo.enc_decoded_picture_marking_num[i] | for (i = 0; i < 4; ++i) |
| 38 | eo.enc_decoded_picture_marking_idx[i] | for (i = 0; i < 4; ++i) |
| 39 | eo.enc_decoded_ref_base_picture_marking_op[i] | for (i = 0; i < 4; ++i) |
| 40 | eo.enc_decoded_ref_base_picture_marking_num[i] | for (i = 0; i < 4; ++i) |
| 41 | 0x00000000 | always |
| 42 | eo.l0_enc_pic_type | always |
| 43 | eo.l0_frame_number | always |
| 44 | eo.l0_picture_order_count | always |
| 45 | eo.l0_luma_offset | always |
| 46 | eo.l0_chroma_offset | always |
| 47 | eo.l0_picture_structure | always |
| 48 | eo.l0_enc_pic_type | always |
| 49 | eo.l0_frame_number | always |
| 50 | eo.l0_picture_order_count | always |
| 51 | eo.l0_luma_offset | always |
| 52 | eo.l0_chroma_offset | always |
| 53 | 0x00000000 | always |
| 54 | eo.l1_enc_pic_type | always |
| 55 | eo.l1_frame_number | always |
| 56 | eo.l1_picture_order_count | always |
| 57 | eo.l1_luma_offset | always |
| 58 | eo.l1_chroma_offset | always |
| 59 | luma_offset | always |
| 60 | chroma_offset | always |
| 61 | eo.enc_coloc_buffer_offset | always |
| 62 | eo.enc_reconstructed_ref_base_picture_luma_offset | always |
| 63 | eo.enc_reconstructed_ref_base_picture_chroma_offset | always |
| 64 | eo.enc_reference_ref_base_picture_luma_offset | always |
| 65 | eo.enc_reference_ref_base_picture_chroma_offset | always |
| 66 | frame_num_cnt | always |
| 67 | frame_num | always |
| 68 | pic_order_cnt | always |
| 69 | i_remain | always |
| 70 | p_remain | always |
| 71 | eo.num_b_pic_remain_in_rcgop | always |
| 72 | eo.num_ir_pic_remain_in_rcgop | always |
| 73 | eo.enable_intra_refresh | always |
| 74 | eo.aq_variance_en | if (fw_version >= 52) |
| 75 | eo.aq_block_size | if (fw_version >= 52) |
| 76 | eo.aq_mb_variance_sel | if (fw_version >= 52) |
| 77 | eo.aq_frame_variance_sel | if (fw_version >= 52) |
| 78 | eo.aq_param_a | if (fw_version >= 52) |
| 79 | eo.aq_param_b | if (fw_version >= 52) |
| 80 | eo.aq_param_c | if (fw_version >= 52) |
| 81 | eo.aq_param_d | if (fw_version >= 52) |
| 82 | eo.aq_param_e | if (fw_version >= 52) |
| 83 | eo.context_in_sfb | if (fw_version >= 52) |

#### rate_control: packet `0x04000005`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id 0x04000005 | always |
| 2 | rc.rc_method | always |
| 3 | rc.target_bitrate | always |
| 4 | rc.peak_bitrate | always |
| 5 | rc.frame_rate_num | always |
| 6 | rc.gop_size | always |
| 7 | rc.quant_i_frames | always |
| 8 | rc.quant_p_frames | always |
| 9 | rc.quant_b_frames | always |
| 10 | rc.vbv_buffer_size | always |
| 11 | rc.frame_rate_den | always |
| 12 | rc.vbv_buf_lv | always |
| 13 | rc.max_au_size | always |
| 14 | rc.qp_initial_mode | always |
| 15 | rc.target_bits_picture | always |
| 16 | rc.peak_bits_picture_integer | always |
| 17 | rc.peak_bits_picture_fraction | always |
| 18 | rc.min_qp | always |
| 19 | rc.max_qp | always |
| 20 | rc.skip_frame_enable | always |
| 21 | rc.fill_data_enable | always |
| 22 | rc.enforce_hrd | always |
| 23 | rc.b_pics_delta_qp | always |
| 24 | rc.ref_b_pics_delta_qp | always |
| 25 | rc.rc_reinit_disable | always |
| 26 | rc.enc_lcvbr_init_qp_flag | if (fw_version >= 50) |
| 27 | rc.lcvbrsatd_based_nonlinear_bit_budget_flag | if (fw_version >= 50) |

#### config_extension: packet `0x04000001`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id 0x04000001 | always |
| 2 | ce.enc_enable_perf_logging | always |

#### feedback: packet `0x05000005`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id 0x05000005 | always |
| 2 | address bits 63:32 of fb->res->buf (written by the engine) | always |
| 3 | address bits 31:0 of fb->res->buf | always |
| 4 | fb.feedback_ring_size | always |

#### destroy: packet `0x02000001`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id 0x02000001 | always |

#### motion_estimation: packet `0x04000007`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id 0x04000007 | always |
| 2 | me.enc_ime_decimation_search | always |
| 3 | me.motion_est_half_pixel | always |
| 4 | me.motion_est_quarter_pixel | always |
| 5 | me.disable_favor_pmv_point | always |
| 6 | me.force_zero_point_center | always |
| 7 | me.lsmvert | always |
| 8 | me.enc_search_range_x | always |
| 9 | me.enc_search_range_y | always |
| 10 | me.enc_search1_range_x | always |
| 11 | me.enc_search1_range_y | always |
| 12 | me.disable_16x16_frame1 | always |
| 13 | me.disable_satd | always |
| 14 | me.enable_amd | always |
| 15 | me.enc_disable_sub_mode | always |
| 16 | me.enc_ime_skip_x | always |
| 17 | me.enc_ime_skip_y | always |
| 18 | me.enc_en_ime_overw_dis_subm | always |
| 19 | me.enc_ime_overw_dis_subm_no | always |
| 20 | me.enc_ime2_search_range_x | always |
| 21 | me.enc_ime2_search_range_y | always |
| 22 | me.parallel_mode_speedup_enable | always |
| 23 | me.fme0_enc_disable_sub_mode | always |
| 24 | me.fme1_enc_disable_sub_mode | always |
| 25 | me.ime_sw_speedup_enable | always |

#### pic_control: packet `0x04000002`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id 0x04000002 | always |
| 2 | pc.enc_use_constrained_intra_pred | always |
| 3 | pc.enc_cabac_enable | always |
| 4 | pc.enc_cabac_idc | always |
| 5 | pc.enc_loop_filter_disable | always |
| 6 | pc.enc_lf_beta_offset | always |
| 7 | pc.enc_lf_alpha_c0_offset | always |
| 8 | pc.enc_crop_left_offset | always |
| 9 | pc.enc_crop_right_offset | always |
| 10 | pc.enc_crop_top_offset | always |
| 11 | pc.enc_crop_bottom_offset | always |
| 12 | pc.enc_num_mbs_per_slice | always |
| 13 | pc.enc_intra_refresh_num_mbs_per_slot | always |
| 14 | pc.enc_force_intra_refresh | always |
| 15 | pc.enc_force_imb_period | always |
| 16 | pc.enc_pic_order_cnt_type | always |
| 17 | pc.log2_max_pic_order_cnt_lsb_minus4 | always |
| 18 | pc.enc_sps_id | always |
| 19 | pc.enc_pps_id | always |
| 20 | pc.enc_constraint_set_flags | always |
| 21 | pc.enc_b_pic_pattern | always |
| 22 | pc.weight_pred_mode_b_picture | always |
| 23 | pc.enc_number_of_reference_frames | always |
| 24 | pc.enc_max_num_ref_frames | always |
| 25 | pc.enc_num_default_active_ref_l0 | always |
| 26 | pc.enc_num_default_active_ref_l1 | always |
| 27 | pc.enc_slice_mode | always |
| 28 | pc.enc_max_slice_size | always |

#### rdo: packet `0x04000008`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id 0x04000008 | always |
| 2 | rdo.enc_disable_tbe_pred_i_frame | always |
| 3 | rdo.enc_disable_tbe_pred_p_frame | always |
| 4 | rdo.use_fme_interpol_y | always |
| 5 | rdo.use_fme_interpol_uv | always |
| 6 | rdo.use_fme_intrapol_y | always |
| 7 | rdo.use_fme_intrapol_uv | always |
| 8 | rdo.use_fme_interpol_y_1 | always |
| 9 | rdo.use_fme_interpol_uv_1 | always |
| 10 | rdo.use_fme_intrapol_y_1 | always |
| 11 | rdo.use_fme_intrapol_uv_1 | always |
| 12 | rdo.enc_16x16_cost_adj | always |
| 13 | rdo.enc_skip_cost_adj | always |
| 14 | rdo.enc_force_16x16_skip | always |
| 15 | rdo.enc_disable_threshold_calc_a | always |
| 16 | rdo.enc_luma_coeff_cost | always |
| 17 | rdo.enc_luma_mb_coeff_cost | always |
| 18 | rdo.enc_chroma_coeff_cost | always |

#### config: packet order

1. `rate_control`
2. `config_extension`
3. `motion_estimation`
4. `rdo`
5. `pic_control`

#### session: packet `0x00000001`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id 0x00000001 | always |
| 2 | stream_handle | always |

#### rvce_destroy: packet order

1. `session` (when if (stream_handle))
2. `destroy` (when if (stream_handle))

#### rvce_begin_frame: packet order

1. `session` (when if (!stream_handle))
2. `create` (when if (!stream_handle))
3. `feedback` (when if (!stream_handle))
4. `session` (when if (need_rate_control))
5. `task_info` (when if (need_rate_control))

#### rvce_encode_bitstream: packet order

1. `session`
2. `encode`
3. `feedback`

#### rvce_end_frame: packet order

1. `destroy` (when if (source_copy))

### Emitter `mesa/src/gallium/drivers/radeonsi/mm/radeon_uvd_enc.c`

#### radeon_uvd_enc_session_info: packet `RENC_UVD_IB_PARAM_SESSION_INFO`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id RENC_UVD_IB_PARAM_SESSION_INFO | always |
| 2 | 0x00000000 | always |
| 3 | interface_version | always |
| 4 | address bits 63:32 of si->buf (read and written by the engine) | always |
| 5 | address bits 31:0 of si->buf | always |

#### radeon_uvd_enc_task_info: packet `RENC_UVD_IB_PARAM_TASK_INFO`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id RENC_UVD_IB_PARAM_TASK_INFO | always |
| 2 | total size in bytes of all packets of this task (patched after the last packet) | always |
| 3 | task_info.task_id | always |
| 4 | task_info.allowed_max_num_feedbacks | always |

#### radeon_uvd_enc_session_init_hevc: packet `RENC_UVD_IB_PARAM_SESSION_INIT`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id RENC_UVD_IB_PARAM_SESSION_INIT | always |
| 2 | session_init.aligned_picture_width | always |
| 3 | session_init.aligned_picture_height | always |
| 4 | session_init.padding_width | always |
| 5 | session_init.padding_height | always |
| 6 | session_init.pre_encode_mode | always |
| 7 | session_init.pre_encode_chroma_enabled | always |

#### radeon_uvd_enc_layer_control: packet `RENC_UVD_IB_PARAM_LAYER_CONTROL`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id RENC_UVD_IB_PARAM_LAYER_CONTROL | always |
| 2 | layer_ctrl.max_num_temporal_layers | always |
| 3 | layer_ctrl.num_temporal_layers | always |

#### radeon_uvd_enc_layer_select: packet `RENC_UVD_IB_PARAM_LAYER_SELECT`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id RENC_UVD_IB_PARAM_LAYER_SELECT | always |
| 2 | layer_sel.temporal_layer_index | always |

#### radeon_uvd_enc_slice_control_hevc: packet `RENC_UVD_IB_PARAM_SLICE_CONTROL`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id RENC_UVD_IB_PARAM_SLICE_CONTROL | always |
| 2 | hevc_slice_ctrl.slice_control_mode | always |
| 3 | hevc_slice_ctrl.fixed_ctbs_per_slice.num_ctbs_per_slice | always |
| 4 | hevc_slice_ctrl.fixed_ctbs_per_slice.num_ctbs_per_slice_segment | always |

#### radeon_uvd_enc_spec_misc_hevc: packet `RENC_UVD_IB_PARAM_SPEC_MISC`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id RENC_UVD_IB_PARAM_SPEC_MISC | always |
| 2 | hevc_spec_misc.log2_min_luma_coding_block_size_minus3 | always |
| 3 | hevc_spec_misc.amp_disabled | always |
| 4 | hevc_spec_misc.strong_intra_smoothing_enabled | always |
| 5 | hevc_spec_misc.constrained_intra_pred_flag | always |
| 6 | hevc_spec_misc.cabac_init_flag | always |
| 7 | hevc_spec_misc.half_pel_enabled | always |
| 8 | hevc_spec_misc.quarter_pel_enabled | always |

#### radeon_uvd_enc_rc_session_init: packet `RENC_UVD_IB_PARAM_RATE_CONTROL_SESSION_INIT`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id RENC_UVD_IB_PARAM_RATE_CONTROL_SESSION_INIT | always |
| 2 | rc_session_init.rate_control_method | always |
| 3 | rc_session_init.vbv_buffer_level | always |

#### radeon_uvd_enc_rc_layer_init: packet `RENC_UVD_IB_PARAM_RATE_CONTROL_LAYER_INIT`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id RENC_UVD_IB_PARAM_RATE_CONTROL_LAYER_INIT | always |
| 2 | rc_layer_init[i].target_bit_rate | always |
| 3 | rc_layer_init[i].peak_bit_rate | always |
| 4 | rc_layer_init[i].frame_rate_num | always |
| 5 | rc_layer_init[i].frame_rate_den | always |
| 6 | rc_layer_init[i].vbv_buffer_size | always |
| 7 | rc_layer_init[i].avg_target_bits_per_picture | always |
| 8 | rc_layer_init[i].peak_bits_per_picture_integer | always |
| 9 | rc_layer_init[i].peak_bits_per_picture_fractional | always |

#### radeon_uvd_enc_deblocking_filter_hevc: packet `RENC_UVD_IB_PARAM_DEBLOCKING_FILTER`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id RENC_UVD_IB_PARAM_DEBLOCKING_FILTER | always |
| 2 | hevc_deblock.loop_filter_across_slices_enabled | always |
| 3 | hevc_deblock.deblocking_filter_disabled | always |
| 4 | hevc_deblock.beta_offset_div2 | always |
| 5 | hevc_deblock.tc_offset_div2 | always |
| 6 | hevc_deblock.cb_qp_offset | always |
| 7 | hevc_deblock.cr_qp_offset | always |

#### radeon_uvd_enc_quality_params: packet `RENC_UVD_IB_PARAM_QUALITY_PARAMS`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id RENC_UVD_IB_PARAM_QUALITY_PARAMS | always |
| 2 | quality_params.vbaq_mode | always |
| 3 | quality_params.scene_change_sensitivity | always |
| 4 | quality_params.scene_change_min_idr_interval | always |

#### radeon_uvd_enc_slice_header_hevc: packet `RENC_UVD_IB_PARAM_SLICE_HEADER`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id RENC_UVD_IB_PARAM_SLICE_HEADER | always |
| 2 | header template bits written in place by the bitstream writer (MSB first), followed by zero dwords up to the template size | always |
| 3 | 0x00000000 | for (int i = 0; i < RENC_UVD_SLICE_HEADER_TEMPLATE_MAX_TEMPLATE_SIZE_IN_DWORDS - cdw_filled; i++) |
| 4 | instruction[j] | for (int j = 0; j < RENC_UVD_SLICE_HEADER_TEMPLATE_MAX_NUM_INSTRUCTIONS; j++) |
| 5 | num_bits[j] | for (int j = 0; j < RENC_UVD_SLICE_HEADER_TEMPLATE_MAX_NUM_INSTRUCTIONS; j++) |

#### radeon_uvd_enc_ctx: packet `RENC_UVD_IB_PARAM_ENCODE_CONTEXT_BUFFER`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id RENC_UVD_IB_PARAM_ENCODE_CONTEXT_BUFFER | always |
| 2 | address bits 63:32 of dpb->buf (read and written by the engine) | always |
| 3 | address bits 31:0 of dpb->buf | always |
| 4 | 0x00000000 | always |
| 5 | ctx_buf.swizzle_mode | always |
| 6 | ctx_buf.rec_luma_pitch | always |
| 7 | ctx_buf.rec_chroma_pitch | always |
| 8 | ctx_buf.num_reconstructed_pictures | always |
| 9 | ctx_buf.reconstructed_pictures[i].luma_offset | for (uint32_t i = 0; i < RENC_UVD_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 10 | ctx_buf.reconstructed_pictures[i].chroma_offset | for (uint32_t i = 0; i < RENC_UVD_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 11 | ctx_buf.pre_encode_picture_luma_pitch | always |
| 12 | ctx_buf.pre_encode_picture_chroma_pitch | always |
| 13 | ctx_buf.pre_encode_reconstructed_pictures[i].luma_offset | for (uint32_t i = 0; i < RENC_UVD_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 14 | ctx_buf.pre_encode_reconstructed_pictures[i].chroma_offset | for (uint32_t i = 0; i < RENC_UVD_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 15 | ctx_buf.pre_encode_input_picture.luma_offset | always |
| 16 | ctx_buf.pre_encode_input_picture.chroma_offset | always |

#### radeon_uvd_enc_bitstream: packet `RENC_UVD_IB_PARAM_VIDEO_BITSTREAM_BUFFER`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id RENC_UVD_IB_PARAM_VIDEO_BITSTREAM_BUFFER | always |
| 2 | bit_buf.mode | always |
| 3 | address bits 63:32 of bs_handle (written by the engine) | always |
| 4 | address bits 31:0 of bs_handle | always |
| 5 | bit_buf.video_bitstream_buffer_size | always |
| 6 | bit_buf.video_bitstream_data_offset | always |

#### radeon_uvd_enc_feedback: packet `RENC_UVD_IB_PARAM_FEEDBACK_BUFFER`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id RENC_UVD_IB_PARAM_FEEDBACK_BUFFER | always |
| 2 | fb_buf.mode | always |
| 3 | address bits 63:32 of fb->res->buf (written by the engine) | always |
| 4 | address bits 31:0 of fb->res->buf | always |
| 5 | fb_buf.feedback_buffer_size | always |
| 6 | fb_buf.feedback_data_size | always |

#### radeon_uvd_enc_intra_refresh: packet `RENC_UVD_IB_PARAM_INTRA_REFRESH`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id RENC_UVD_IB_PARAM_INTRA_REFRESH | always |
| 2 | intra_ref.intra_refresh_mode | always |
| 3 | intra_ref.offset | always |
| 4 | intra_ref.region_size | always |

#### radeon_uvd_enc_rc_per_pic: packet `RENC_UVD_IB_PARAM_RATE_CONTROL_PER_PICTURE`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id RENC_UVD_IB_PARAM_RATE_CONTROL_PER_PICTURE | always |
| 2 | rc_per_pic.qp | always |
| 3 | rc_per_pic.min_qp_app | always |
| 4 | rc_per_pic.max_qp_app | always |
| 5 | rc_per_pic.max_au_size | always |
| 6 | rc_per_pic.enabled_filler_data | always |
| 7 | rc_per_pic.skip_frame_enable | always |
| 8 | rc_per_pic.enforce_hrd | always |

#### radeon_uvd_enc_encode_params_hevc: packet `RENC_UVD_IB_PARAM_ENCODE_PARAMS`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id RENC_UVD_IB_PARAM_ENCODE_PARAMS | always |
| 2 | enc_params.pic_type | always |
| 3 | enc_params.allowed_max_bitstream_size | always |
| 4 | address bits 63:32 of handle + (uint64_t)luma->u.legacy.level[0].offset_256B * 256 (read by the engine) | if (sscreen->info.gfx_level < GFX9) |
| 5 | address bits 31:0 of handle + (uint64_t)luma->u.legacy.level[0].offset_256B * 256 | if (sscreen->info.gfx_level < GFX9) |
| 6 | address bits 63:32 of handle + (uint64_t)chroma->u.legacy.level[0].offset_256B * 256 (read by the engine) | if (sscreen->info.gfx_level < GFX9) |
| 7 | address bits 31:0 of handle + (uint64_t)chroma->u.legacy.level[0].offset_256B * 256 | if (sscreen->info.gfx_level < GFX9) |
| 8 | address bits 63:32 of handle + luma->u.gfx9.surf_offset (read by the engine) | else of (if (sscreen->info.gfx_level < GFX9)) |
| 9 | address bits 31:0 of handle + luma->u.gfx9.surf_offset | else of (if (sscreen->info.gfx_level < GFX9)) |
| 10 | address bits 63:32 of handle + chroma->u.gfx9.surf_offset (read by the engine) | else of (if (sscreen->info.gfx_level < GFX9)) |
| 11 | address bits 31:0 of handle + chroma->u.gfx9.surf_offset | else of (if (sscreen->info.gfx_level < GFX9)) |
| 12 | enc_params.input_pic_luma_pitch | always |
| 13 | enc_params.input_pic_chroma_pitch | always |
| 14 | enc_params.input_pic_addr_mode | always |
| 15 | enc_params.input_pic_swizzle_mode | always |
| 16 | enc_params.reference_picture_index | always |
| 17 | enc_params.reconstructed_picture_index | always |

#### radeon_uvd_enc_op_init: packet `RENC_UVD_IB_OP_INITIALIZE`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id RENC_UVD_IB_OP_INITIALIZE | always |

#### radeon_uvd_enc_op_close: packet `RENC_UVD_IB_OP_CLOSE_SESSION`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id RENC_UVD_IB_OP_CLOSE_SESSION | always |

#### radeon_uvd_enc_op_enc: packet `RENC_UVD_IB_OP_ENCODE`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id RENC_UVD_IB_OP_ENCODE | always |

#### radeon_uvd_enc_op_init_rc: packet `RENC_UVD_IB_OP_INIT_RC`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id RENC_UVD_IB_OP_INIT_RC | always |

#### radeon_uvd_enc_op_init_rc_vbv: packet `RENC_UVD_IB_OP_INIT_RC_VBV_BUFFER_LEVEL`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id RENC_UVD_IB_OP_INIT_RC_VBV_BUFFER_LEVEL | always |

#### radeon_uvd_enc_op_preset: packet `preset_mode`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id preset_mode | always |

#### begin: packet order

1. `radeon_uvd_enc_session_info`
2. `radeon_uvd_enc_task_info`
3. `radeon_uvd_enc_op_init`
4. `radeon_uvd_enc_session_init_hevc`
5. `radeon_uvd_enc_slice_control_hevc`
6. `radeon_uvd_enc_spec_misc_hevc`
7. `radeon_uvd_enc_deblocking_filter_hevc`
8. `radeon_uvd_enc_layer_control`
9. `radeon_uvd_enc_rc_session_init`
10. `radeon_uvd_enc_quality_params`
11. `radeon_uvd_enc_layer_select` (when for (uint32_t i = 0; i < layer_ctrl.num_temporal_layers; i++))
12. `radeon_uvd_enc_rc_layer_init` (when for (uint32_t i = 0; i < layer_ctrl.num_temporal_layers; i++))
13. `radeon_uvd_enc_layer_select` (when for (uint32_t i = 0; i < layer_ctrl.num_temporal_layers; i++))
14. `radeon_uvd_enc_rc_per_pic` (when for (uint32_t i = 0; i < layer_ctrl.num_temporal_layers; i++))
15. `radeon_uvd_enc_op_init_rc`
16. `radeon_uvd_enc_op_init_rc_vbv`

#### encode: packet order

1. `radeon_uvd_enc_session_info`
2. `radeon_uvd_enc_task_info`
3. `radeon_uvd_enc_layer_select` (when if (need_rate_control || need_rc_per_pic); for (uint32_t i = 0; i <
   layer_ctrl.num_temporal_layers; i++))
4. `radeon_uvd_enc_rc_layer_init` (when if (need_rate_control || need_rc_per_pic); for (uint32_t i = 0; i <
   layer_ctrl.num_temporal_layers; i++); if (need_rate_control))
5. `radeon_uvd_enc_rc_per_pic` (when if (need_rate_control || need_rc_per_pic); for (uint32_t i = 0; i <
   layer_ctrl.num_temporal_layers; i++); if (need_rc_per_pic))
6. `radeon_uvd_enc_layer_select`
7. `radeon_uvd_enc_slice_header_hevc`
8. `radeon_uvd_enc_encode_params_hevc`
9. `radeon_uvd_enc_ctx`
10. `radeon_uvd_enc_bitstream`
11. `radeon_uvd_enc_feedback`
12. `radeon_uvd_enc_intra_refresh`
13. `radeon_uvd_enc_op_preset`
14. `radeon_uvd_enc_op_enc`

#### destroy: packet order

1. `radeon_uvd_enc_session_info`
2. `radeon_uvd_enc_task_info`
3. `radeon_uvd_enc_op_close`

### Emitter `mesa/src/gallium/drivers/radeonsi/mm/radeon_vcn_enc_1_2.c`

#### radeon_enc_session_info: packet `cmd.session_info`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id cmd.session_info | always |
| 2 | session_info.interface_version | always |
| 3 | address bits 63:32 of si->buf (read and written by the engine) | always |
| 4 | address bits 31:0 of si->buf | always |
| 5 | RENCODE_ENGINE_TYPE_ENCODE | always |

#### radeon_enc_task_info: packet `cmd.task_info`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id cmd.task_info | always |
| 2 | total size in bytes of all packets of this task (patched after the last packet) | always |
| 3 | task_info.task_id | always |
| 4 | task_info.allowed_max_num_feedbacks | always |

#### radeon_enc_session_init: packet `cmd.session_init`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id cmd.session_init | always |
| 2 | session_init.encode_standard | always |
| 3 | session_init.aligned_picture_width | always |
| 4 | session_init.aligned_picture_height | always |
| 5 | session_init.padding_width | always |
| 6 | session_init.padding_height | always |
| 7 | session_init.pre_encode_mode | always |
| 8 | session_init.pre_encode_chroma_enabled | always |
| 9 | session_init.display_remote | always |

#### radeon_enc_layer_control: packet `cmd.layer_control`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id cmd.layer_control | always |
| 2 | layer_ctrl.max_num_temporal_layers | always |
| 3 | layer_ctrl.num_temporal_layers | always |

#### radeon_enc_layer_select: packet `cmd.layer_select`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id cmd.layer_select | always |
| 2 | layer_sel.temporal_layer_index | always |

#### radeon_enc_slice_control: packet `cmd.slice_control_h264`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id cmd.slice_control_h264 | always |
| 2 | slice_ctrl.slice_control_mode | always |
| 3 | slice_ctrl.num_mbs_per_slice | always |

#### radeon_enc_slice_control: packet `cmd.slice_info_h264`

Emitted only when: if (slice_ctrl.slice_control_mode == RENCODE_H264_SLICE_CONTROL_MODE_VARIABLE_MBS).

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id cmd.slice_info_h264 | always |
| 2 | h264_slice_info_var.num_slices | always |
| 3 | h264_slice_info_var.slice_info[i].num_mbs_per_slice | for (uint32_t i = 0; i < RENCODE_MAX_NUM_SLICES; i++) |

#### radeon_enc_slice_control_hevc: packet `cmd.slice_control_hevc`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id cmd.slice_control_hevc | always |
| 2 | hevc_slice_ctrl.slice_control_mode | always |
| 3 | hevc_slice_ctrl.fixed_ctbs_per_slice.num_ctbs_per_slice | always |
| 4 | hevc_slice_ctrl.fixed_ctbs_per_slice.num_ctbs_per_slice_segment | always |

#### radeon_enc_slice_control_hevc: packet `cmd.slice_info_hevc`

Emitted only when: if (hevc_slice_ctrl.slice_control_mode == RENCODE_HEVC_SLICE_CONTROL_MODE_VARIABLE_CTBS).

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id cmd.slice_info_hevc | always |
| 2 | hevc_slice_info_var.num_slice_segments | always |
| 3 | hevc_slice_info_var.slice_segment_info[i].num_ctbs_per_segment | for (uint32_t i = 0; i < RENCODE_MAX_NUM_SLICES; i++) |
| 4 | hevc_slice_info_var.slice_segment_info[i].is_independent | for (uint32_t i = 0; i < RENCODE_MAX_NUM_SLICES; i++) |

#### radeon_enc_spec_misc: packet `cmd.spec_misc_h264`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id cmd.spec_misc_h264 | always |
| 2 | spec_misc.constrained_intra_pred_flag | always |
| 3 | spec_misc.cabac_enable | always |
| 4 | spec_misc.cabac_init_idc | always |
| 5 | spec_misc.half_pel_enabled | always |
| 6 | spec_misc.quarter_pel_enabled | always |
| 7 | spec_misc.profile_idc | always |
| 8 | spec_misc.level_idc | always |

#### radeon_enc_spec_misc_hevc: packet `cmd.spec_misc_hevc`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id cmd.spec_misc_hevc | always |
| 2 | hevc_spec_misc.log2_min_luma_coding_block_size_minus3 | always |
| 3 | hevc_spec_misc.amp_disabled | always |
| 4 | hevc_spec_misc.strong_intra_smoothing_enabled | always |
| 5 | hevc_spec_misc.constrained_intra_pred_flag | always |
| 6 | hevc_spec_misc.cabac_init_flag | always |
| 7 | hevc_spec_misc.half_pel_enabled | always |
| 8 | hevc_spec_misc.quarter_pel_enabled | always |

#### radeon_enc_rc_session_init: packet `cmd.rc_session_init`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id cmd.rc_session_init | always |
| 2 | rc_session_init.rate_control_method | always |
| 3 | rc_session_init.vbv_buffer_level | always |

#### radeon_enc_rc_layer_init: packet `cmd.rc_layer_init`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id cmd.rc_layer_init | always |
| 2 | rc_layer_init[i].target_bit_rate | always |
| 3 | rc_layer_init[i].peak_bit_rate | always |
| 4 | rc_layer_init[i].frame_rate_num | always |
| 5 | rc_layer_init[i].frame_rate_den | always |
| 6 | rc_layer_init[i].vbv_buffer_size | always |
| 7 | rc_layer_init[i].avg_target_bits_per_picture | always |
| 8 | rc_layer_init[i].peak_bits_per_picture_integer | always |
| 9 | rc_layer_init[i].peak_bits_per_picture_fractional | always |

#### radeon_enc_deblocking_filter_h264: packet `cmd.deblocking_filter_h264`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id cmd.deblocking_filter_h264 | always |
| 2 | h264_deblock.disable_deblocking_filter_idc | always |
| 3 | h264_deblock.alpha_c0_offset_div2 | always |
| 4 | h264_deblock.beta_offset_div2 | always |
| 5 | h264_deblock.cb_qp_offset | always |
| 6 | h264_deblock.cr_qp_offset | always |

#### radeon_enc_deblocking_filter_hevc: packet `cmd.deblocking_filter_hevc`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id cmd.deblocking_filter_hevc | always |
| 2 | hevc_deblock.loop_filter_across_slices_enabled | always |
| 3 | hevc_deblock.deblocking_filter_disabled | always |
| 4 | hevc_deblock.beta_offset_div2 | always |
| 5 | hevc_deblock.tc_offset_div2 | always |
| 6 | hevc_deblock.cb_qp_offset | always |
| 7 | hevc_deblock.cr_qp_offset | always |

#### radeon_enc_quality_params: packet `cmd.quality_params`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id cmd.quality_params | always |
| 2 | quality_params.vbaq_mode | always |
| 3 | quality_params.scene_change_sensitivity | always |
| 4 | quality_params.scene_change_min_idr_interval | always |
| 5 | quality_params.two_pass_search_center_map_mode | always |

#### radeon_enc_slice_header: packet `cmd.slice_header`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id cmd.slice_header | always |
| 2 | header template bits written in place by the bitstream writer (MSB first), followed by zero dwords up to the template size | always |
| 3 | 0x00000000 | for (int i = 0; i < RENCODE_SLICE_HEADER_TEMPLATE_MAX_TEMPLATE_SIZE_IN_DWORDS - cdw_filled; i++) |
| 4 | instruction[j] | for (int j = 0; j < RENCODE_SLICE_HEADER_TEMPLATE_MAX_NUM_INSTRUCTIONS; j++) |
| 5 | num_bits[j] | for (int j = 0; j < RENCODE_SLICE_HEADER_TEMPLATE_MAX_NUM_INSTRUCTIONS; j++) |

#### radeon_enc_slice_header_hevc: packet `cmd.slice_header`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id cmd.slice_header | always |
| 2 | header template bits written in place by the bitstream writer (MSB first), followed by zero dwords up to the template size | always |
| 3 | 0x00000000 | for (int i = 0; i < RENCODE_SLICE_HEADER_TEMPLATE_MAX_TEMPLATE_SIZE_IN_DWORDS - cdw_filled; i++) |
| 4 | instruction[j] | for (int j = 0; j < RENCODE_SLICE_HEADER_TEMPLATE_MAX_NUM_INSTRUCTIONS; j++) |
| 5 | num_bits[j] | for (int j = 0; j < RENCODE_SLICE_HEADER_TEMPLATE_MAX_NUM_INSTRUCTIONS; j++) |

#### radeon_enc_ctx: packet `cmd.ctx`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id cmd.ctx | always |
| 2 | address bits 63:32 of dpb->buf (read and written by the engine) | always |
| 3 | address bits 31:0 of dpb->buf | always |
| 4 | ctx_buf.swizzle_mode | always |
| 5 | ctx_buf.rec_luma_pitch | always |
| 6 | ctx_buf.rec_chroma_pitch | always |
| 7 | ctx_buf.num_reconstructed_pictures | always |
| 8 | ctx_buf.reconstructed_pictures[i].luma_offset | for (int i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 9 | ctx_buf.reconstructed_pictures[i].chroma_offset | for (int i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 10 | ctx_buf.pre_encode_picture_luma_pitch | always |
| 11 | ctx_buf.pre_encode_picture_chroma_pitch | always |
| 12 | ctx_buf.pre_encode_reconstructed_pictures[i].luma_offset | for (int i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 13 | ctx_buf.pre_encode_reconstructed_pictures[i].chroma_offset | for (int i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 14 | ctx_buf.pre_encode_input_picture.yuv.luma_offset | always |
| 15 | ctx_buf.pre_encode_input_picture.yuv.chroma_offset | always |
| 16 | ctx_buf.two_pass_search_center_map_offset | always |

#### radeon_enc_bitstream: packet `cmd.bitstream`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id cmd.bitstream | always |
| 2 | bit_buf.mode | always |
| 3 | address bits 63:32 of bs_handle (written by the engine) | always |
| 4 | address bits 31:0 of bs_handle | always |
| 5 | bit_buf.video_bitstream_buffer_size | always |
| 6 | bit_buf.video_bitstream_data_offset | always |

#### radeon_enc_feedback: packet `cmd.feedback`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id cmd.feedback | always |
| 2 | fb_buf.mode | always |
| 3 | address bits 63:32 of fb->res->buf (written by the engine) | always |
| 4 | address bits 31:0 of fb->res->buf | always |
| 5 | fb_buf.feedback_buffer_size | always |
| 6 | fb_buf.feedback_data_size | always |

#### radeon_enc_intra_refresh: packet `cmd.intra_refresh`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id cmd.intra_refresh | always |
| 2 | intra_refresh.intra_refresh_mode | always |
| 3 | intra_refresh.offset | always |
| 4 | intra_refresh.region_size | always |

#### radeon_enc_rc_per_pic: packet `cmd.rc_per_pic`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id cmd.rc_per_pic | always |
| 2 | rc_per_pic.qp_obs | always |
| 3 | rc_per_pic.min_qp_app_obs | always |
| 4 | rc_per_pic.max_qp_app_obs | always |
| 5 | rc_per_pic.max_au_size_obs | always |
| 6 | rc_per_pic.enabled_filler_data | always |
| 7 | rc_per_pic.skip_frame_enable | always |
| 8 | rc_per_pic.enforce_hrd | always |

#### radeon_enc_rc_per_pic_ex: packet `cmd.rc_per_pic_ex`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id cmd.rc_per_pic_ex | always |
| 2 | rc_per_pic.qp_i | always |
| 3 | rc_per_pic.qp_p | always |
| 4 | rc_per_pic.qp_b | always |
| 5 | rc_per_pic.min_qp_i | always |
| 6 | rc_per_pic.max_qp_i | always |
| 7 | rc_per_pic.min_qp_p | always |
| 8 | rc_per_pic.max_qp_p | always |
| 9 | rc_per_pic.min_qp_b | always |
| 10 | rc_per_pic.max_qp_b | always |
| 11 | rc_per_pic.max_au_size_i | always |
| 12 | rc_per_pic.max_au_size_p | always |
| 13 | rc_per_pic.max_au_size_b | always |
| 14 | rc_per_pic.enabled_filler_data | always |
| 15 | rc_per_pic.skip_frame_enable | always |
| 16 | rc_per_pic.enforce_hrd | always |

#### radeon_enc_encode_params: packet `cmd.enc_params`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id cmd.enc_params | always |
| 2 | enc_params.pic_type | always |
| 3 | enc_params.allowed_max_bitstream_size | always |
| 4 | address bits 63:32 of handle + luma_offset (read by the engine) | always |
| 5 | address bits 31:0 of handle + luma_offset | always |
| 6 | address bits 63:32 of handle + chroma_offset (read by the engine) | always |
| 7 | address bits 31:0 of handle + chroma_offset | always |
| 8 | enc_params.input_pic_luma_pitch | always |
| 9 | enc_params.input_pic_chroma_pitch | always |
| 10 | enc_params.input_pic_swizzle_mode | always |
| 11 | enc_params.reference_picture_index | always |
| 12 | enc_params.reconstructed_picture_index | always |

#### radeon_enc_encode_params_h264: packet `cmd.enc_params_h264`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id cmd.enc_params_h264 | always |
| 2 | h264_enc_params.input_picture_structure | always |
| 3 | h264_enc_params.interlaced_mode | always |
| 4 | h264_enc_params.reference_picture_structure | always |
| 5 | h264_enc_params.reference_picture1_index | always |

#### radeon_enc_encode_statistics: packet `cmd.enc_statistics`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id cmd.enc_statistics | always |
| 2 | enc_statistics.encode_stats_type | always |
| 3 | address bits 63:32 of stats (written by the engine) | always |
| 4 | address bits 31:0 of stats | always |

#### radeon_enc_qp_map: packet `cmd.enc_qp_map`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id cmd.enc_qp_map | always |
| 2 | enc_qp_map.qp_map_type | always |
| 3 | address bits 63:32 of roi->buf (read and written by the engine) | if (enc_qp_map.qp_map_type != RENCODE_QP_MAP_TYPE_NONE) |
| 4 | address bits 31:0 of roi->buf | if (enc_qp_map.qp_map_type != RENCODE_QP_MAP_TYPE_NONE) |
| 5 | 0 | else of (if (enc_qp_map.qp_map_type != RENCODE_QP_MAP_TYPE_NONE)) |
| 6 | 0 | else of (if (enc_qp_map.qp_map_type != RENCODE_QP_MAP_TYPE_NONE)) |
| 7 | 0 | always |

#### radeon_enc_encode_latency: packet `cmd.enc_latency`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id cmd.enc_latency | always |
| 2 | enc_latency.encode_latency | always |

#### radeon_enc_op_init: packet `RENCODE_IB_OP_INITIALIZE`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id RENCODE_IB_OP_INITIALIZE | always |

#### radeon_enc_op_close: packet `RENCODE_IB_OP_CLOSE_SESSION`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id RENCODE_IB_OP_CLOSE_SESSION | always |

#### radeon_enc_op_enc: packet `RENCODE_IB_OP_ENCODE`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id RENCODE_IB_OP_ENCODE | always |

#### radeon_enc_op_init_rc: packet `RENCODE_IB_OP_INIT_RC`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id RENCODE_IB_OP_INIT_RC | always |

#### radeon_enc_op_init_rc_vbv: packet `RENCODE_IB_OP_INIT_RC_VBV_BUFFER_LEVEL`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id RENCODE_IB_OP_INIT_RC_VBV_BUFFER_LEVEL | always |

#### radeon_enc_op_preset: packet `preset_mode`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id preset_mode | always |

#### begin: packet order

1. `session_info`
2. `task_info`
3. `op_init`
4. `session_init`
5. `layer_control`
6. `rc_session_init`
7. `encode_latency`
8. `layer_select`
9. `rc_layer_init`
10. `layer_select`
11. `rc_per_pic`
12. `op_init_rc`
13. `op_init_rc_vbv`

#### radeon_enc_headers_h264: packet order

1. `slice_header`
2. `encode_params`
3. `encode_params_codec_spec`

#### radeon_enc_headers_hevc: packet order

1. `slice_header`
2. `encode_params`
3. `encode_params_codec_spec`

#### encode: packet order

1. `session_info`
2. `task_info`
3. `slice_control`
4. `layer_control` (when if (need_rate_control || need_rc_per_pic))
5. `layer_select` (when if (need_rate_control || need_rc_per_pic); if (need_rate_control))
6. `rc_layer_init` (when if (need_rate_control || need_rc_per_pic); if (need_rate_control))
7. `layer_select` (when if (need_rate_control || need_rc_per_pic); if (need_rc_per_pic))
8. `rc_per_pic` (when if (need_rate_control || need_rc_per_pic); if (need_rc_per_pic))
9. `layer_select`
10. `quality_params`
11. `slice_control`
12. `spec_misc`
13. `deblocking_filter`
14. `encode_headers`
15. `ctx`
16. `ctx_override`
17. `bitstream`
18. `feedback`
19. `metadata`
20. `encode_statistics`
21. `intra_refresh`
22. `qp_map`
23. `input_format`
24. `output_format`
25. `op_preset`
26. `op_enc`

#### destroy: packet order

1. `session_info`
2. `task_info`
3. `op_close`

### Emitter `mesa/src/gallium/drivers/radeonsi/mm/radeon_vcn_enc_2_0.c`

#### radeon_enc_quality_params: packet `cmd.quality_params`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id cmd.quality_params | always |
| 2 | quality_params.vbaq_mode | always |
| 3 | quality_params.scene_change_sensitivity | always |
| 4 | quality_params.scene_change_min_idr_interval | always |
| 5 | quality_params.two_pass_search_center_map_mode | always |
| 6 | quality_params.vbaq_strength | always |

#### radeon_enc_loop_filter_hevc: packet `cmd.deblocking_filter_hevc`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id cmd.deblocking_filter_hevc | always |
| 2 | hevc_deblock.loop_filter_across_slices_enabled | always |
| 3 | hevc_deblock.deblocking_filter_disabled | always |
| 4 | hevc_deblock.beta_offset_div2 | always |
| 5 | hevc_deblock.tc_offset_div2 | always |
| 6 | hevc_deblock.cb_qp_offset | always |
| 7 | hevc_deblock.cr_qp_offset | always |
| 8 | hevc_deblock.disable_sao | always |

#### radeon_enc_input_format: packet `cmd.input_format`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id cmd.input_format | always |
| 2 | enc_input_format.input_color_volume | always |
| 3 | enc_input_format.input_color_space | always |
| 4 | enc_input_format.input_color_range | always |
| 5 | enc_input_format.input_chroma_subsampling | always |
| 6 | enc_input_format.input_chroma_location | always |
| 7 | enc_input_format.input_color_bit_depth | always |
| 8 | enc_input_format.input_color_packing_format | always |

#### radeon_enc_output_format: packet `cmd.output_format`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id cmd.output_format | always |
| 2 | enc_output_format.output_color_volume | always |
| 3 | enc_output_format.output_color_range | always |
| 4 | enc_output_format.output_chroma_location | always |
| 5 | enc_output_format.output_color_bit_depth | always |

#### radeon_enc_ctx: packet `cmd.ctx`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id cmd.ctx | always |
| 2 | address bits 63:32 of dpb->buf (read and written by the engine) | always |
| 3 | address bits 31:0 of dpb->buf | always |
| 4 | ctx_buf.swizzle_mode | always |
| 5 | ctx_buf.rec_luma_pitch | always |
| 6 | ctx_buf.rec_chroma_pitch | always |
| 7 | ctx_buf.num_reconstructed_pictures | always |
| 8 | ctx_buf.reconstructed_pictures[i].luma_offset | for (int i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 9 | ctx_buf.reconstructed_pictures[i].chroma_offset | for (int i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 10 | ctx_buf.pre_encode_picture_luma_pitch | always |
| 11 | ctx_buf.pre_encode_picture_chroma_pitch | always |
| 12 | ctx_buf.pre_encode_reconstructed_pictures[i].luma_offset | for (int i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 13 | ctx_buf.pre_encode_reconstructed_pictures[i].chroma_offset | for (int i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 14 | ctx_buf.pre_encode_input_picture.yuv.luma_offset | always |
| 15 | ctx_buf.pre_encode_input_picture.yuv.chroma_offset | always |
| 16 | ctx_buf.two_pass_search_center_map_offset | always |
| 17 | ctx_buf.pre_encode_input_picture.rgb.red_offset | always |
| 18 | ctx_buf.pre_encode_input_picture.rgb.green_offset | always |
| 19 | ctx_buf.pre_encode_input_picture.rgb.blue_offset | always |

#### radeon_enc_spec_misc_hevc: packet `cmd.spec_misc_hevc`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id cmd.spec_misc_hevc | always |
| 2 | hevc_spec_misc.log2_min_luma_coding_block_size_minus3 | always |
| 3 | hevc_spec_misc.amp_disabled | always |
| 4 | hevc_spec_misc.strong_intra_smoothing_enabled | always |
| 5 | hevc_spec_misc.constrained_intra_pred_flag | always |
| 6 | hevc_spec_misc.cabac_init_flag | always |
| 7 | hevc_spec_misc.half_pel_enabled | always |
| 8 | hevc_spec_misc.quarter_pel_enabled | always |
| 9 | hevc_spec_misc.cu_qp_delta_enabled_flag | always |

### Emitter `mesa/src/gallium/drivers/radeonsi/mm/radeon_vcn_enc_3_0.c`

#### radeon_enc_session_info: packet `cmd.session_info`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id cmd.session_info | always |
| 2 | session_info.interface_version | always |
| 3 | address bits 63:32 of si->buf (read and written by the engine) | always |
| 4 | address bits 31:0 of si->buf | always |
| 5 | 0 | always |

#### radeon_enc_spec_misc: packet `cmd.spec_misc_h264`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id cmd.spec_misc_h264 | always |
| 2 | spec_misc.constrained_intra_pred_flag | always |
| 3 | spec_misc.cabac_enable | always |
| 4 | spec_misc.cabac_init_idc | always |
| 5 | spec_misc.half_pel_enabled | always |
| 6 | spec_misc.quarter_pel_enabled | always |
| 7 | spec_misc.profile_idc | always |
| 8 | spec_misc.level_idc | always |
| 9 | spec_misc.b_picture_enabled | always |
| 10 | spec_misc.weighted_bipred_idc | always |

#### radeon_enc_spec_misc_hevc: packet `cmd.spec_misc_hevc`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id cmd.spec_misc_hevc | always |
| 2 | hevc_spec_misc.log2_min_luma_coding_block_size_minus3 | always |
| 3 | hevc_spec_misc.amp_disabled | always |
| 4 | hevc_spec_misc.strong_intra_smoothing_enabled | always |
| 5 | hevc_spec_misc.constrained_intra_pred_flag | always |
| 6 | hevc_spec_misc.cabac_init_flag | always |
| 7 | hevc_spec_misc.half_pel_enabled | always |
| 8 | hevc_spec_misc.quarter_pel_enabled | always |
| 9 | hevc_spec_misc.transform_skip_disabled | always |
| 10 | hevc_spec_misc.cu_qp_delta_enabled_flag | always |

#### radeon_enc_encode_params_h264: packet `cmd.enc_params_h264`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id cmd.enc_params_h264 | always |
| 2 | h264_enc_params.input_picture_structure | always |
| 3 | h264_enc_params.input_pic_order_cnt | always |
| 4 | h264_enc_params.interlaced_mode | always |
| 5 | h264_enc_params.picture_info_l0_reference_picture0.pic_type | always |
| 6 | h264_enc_params.picture_info_l0_reference_picture0.is_long_term | always |
| 7 | h264_enc_params.picture_info_l0_reference_picture0.picture_structure | always |
| 8 | h264_enc_params.picture_info_l0_reference_picture0.pic_order_cnt | always |
| 9 | h264_enc_params.l0_reference_picture1_index | always |
| 10 | h264_enc_params.picture_info_l0_reference_picture1.pic_type | always |
| 11 | h264_enc_params.picture_info_l0_reference_picture1.is_long_term | always |
| 12 | h264_enc_params.picture_info_l0_reference_picture1.picture_structure | always |
| 13 | h264_enc_params.picture_info_l0_reference_picture1.pic_order_cnt | always |
| 14 | h264_enc_params.l1_reference_picture0_index | always |
| 15 | h264_enc_params.picture_info_l1_reference_picture0.pic_type | always |
| 16 | h264_enc_params.picture_info_l1_reference_picture0.is_long_term | always |
| 17 | h264_enc_params.picture_info_l1_reference_picture0.picture_structure | always |
| 18 | h264_enc_params.picture_info_l1_reference_picture0.pic_order_cnt | always |
| 19 | h264_enc_params.is_reference | always |

#### radeon_enc_quality_params: packet `cmd.quality_params`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id cmd.quality_params | always |
| 2 | quality_params.vbaq_mode | always |
| 3 | quality_params.scene_change_sensitivity | always |
| 4 | quality_params.scene_change_min_idr_interval | always |
| 5 | quality_params.two_pass_search_center_map_mode | always |
| 6 | quality_params.vbaq_strength | always |

#### radeon_enc_rc_per_pic_ex: packet `cmd.rc_per_pic_ex`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id cmd.rc_per_pic_ex | always |
| 2 | rc_per_pic.qp_i | always |
| 3 | rc_per_pic.qp_p | always |
| 4 | rc_per_pic.qp_b | always |
| 5 | rc_per_pic.min_qp_i | always |
| 6 | rc_per_pic.max_qp_i | always |
| 7 | rc_per_pic.min_qp_p | always |
| 8 | rc_per_pic.max_qp_p | always |
| 9 | rc_per_pic.min_qp_b | always |
| 10 | rc_per_pic.max_qp_b | always |
| 11 | rc_per_pic.max_au_size_i | always |
| 12 | rc_per_pic.max_au_size_p | always |
| 13 | rc_per_pic.max_au_size_b | always |
| 14 | rc_per_pic.enabled_filler_data | always |
| 15 | rc_per_pic.skip_frame_enable | always |
| 16 | rc_per_pic.enforce_hrd | always |
| 17 | rc_per_pic.qvbr_quality_level | always |

#### radeon_enc_ctx: packet `cmd.ctx`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id cmd.ctx | always |
| 2 | address bits 63:32 of dpb->buf (read and written by the engine) | always |
| 3 | address bits 31:0 of dpb->buf | always |
| 4 | ctx_buf.swizzle_mode | always |
| 5 | ctx_buf.rec_luma_pitch | always |
| 6 | ctx_buf.rec_chroma_pitch | always |
| 7 | ctx_buf.num_reconstructed_pictures | always |
| 8 | ctx_buf.reconstructed_pictures[i].luma_offset | for (int i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 9 | ctx_buf.reconstructed_pictures[i].chroma_offset | for (int i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 10 | ctx_buf.colloc_buffer_offset | always |
| 11 | ctx_buf.pre_encode_picture_luma_pitch | always |
| 12 | ctx_buf.pre_encode_picture_chroma_pitch | always |
| 13 | ctx_buf.pre_encode_reconstructed_pictures[i].luma_offset | for (int i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 14 | ctx_buf.pre_encode_reconstructed_pictures[i].chroma_offset | for (int i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 15 | ctx_buf.pre_encode_input_picture.rgb.red_offset | always |
| 16 | ctx_buf.pre_encode_input_picture.rgb.green_offset | always |
| 17 | ctx_buf.pre_encode_input_picture.rgb.blue_offset | always |
| 18 | ctx_buf.two_pass_search_center_map_offset | always |
| 19 | 0x00000000 | always |
| 20 | 0x00000000 | always |

#### radeon_enc_session_init: packet `cmd.session_init`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id cmd.session_init | always |
| 2 | session_init.encode_standard | always |
| 3 | session_init.aligned_picture_width | always |
| 4 | session_init.aligned_picture_height | always |
| 5 | session_init.padding_width | always |
| 6 | session_init.padding_height | always |
| 7 | session_init.pre_encode_mode | always |
| 8 | session_init.pre_encode_chroma_enabled | always |
| 9 | session_init.slice_output_enabled | always |
| 10 | session_init.display_remote | always |

### Emitter `mesa/src/gallium/drivers/radeonsi/mm/radeon_vcn_enc_4_0.c`

#### radeon_enc_sq_begin: packet order

1. `mq_begin`

#### radeon_enc_sq_encode: packet order

1. `mq_encode`

#### radeon_enc_sq_destroy: packet order

1. `mq_destroy`

#### radeon_enc_session_init: packet `cmd.session_init`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id cmd.session_init | always |
| 2 | session_init.encode_standard | always |
| 3 | session_init.aligned_picture_width | always |
| 4 | session_init.aligned_picture_height | always |
| 5 | session_init.padding_width | always |
| 6 | session_init.padding_height | always |
| 7 | session_init.pre_encode_mode | always |
| 8 | session_init.pre_encode_chroma_enabled | always |
| 9 | session_init.slice_output_enabled | always |
| 10 | session_init.display_remote | always |
| 11 | session_init.WA_flags | always |
| 12 | 0 | always |

#### radeon_enc_spec_misc_av1: packet `cmd.spec_misc_av1`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id cmd.spec_misc_av1 | always |
| 2 | av1_spec_misc.palette_mode_enable | always |
| 3 | av1_spec_misc.mv_precision | always |
| 4 | av1_spec_misc.cdef_mode | always |
| 5 | av1_spec_misc.disable_cdf_update | always |
| 6 | av1_spec_misc.disable_frame_end_update_cdf | always |
| 7 | num_of_tiles | always |
| 8 | 0 | always |
| 9 | 0 | always |
| 10 | 0xFFFFFFFF | always |
| 11 | 0xFFFFFFFF | always |

#### radeon_enc_cdf_default_table: packet `cmd.cdf_default_table_av1`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id cmd.cdf_default_table_av1 | always |
| 2 | av1_cdf_default_table.use_cdf_default | always |
| 3 | address bits 31:0 of cdf->buf (read and written by the engine) | always |
| 4 | address bits 63:32 of cdf->buf | always |

#### radeon_enc_obu_instruction: packet `cmd.bitstream_instruction_av1`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id cmd.bitstream_instruction_av1 | always |

#### radeon_enc_av1_encode_params: packet `cmd.enc_params`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id cmd.enc_params | always |
| 2 | enc_params.pic_type | always |
| 3 | enc_params.allowed_max_bitstream_size | always |
| 4 | address bits 63:32 of handle + luma->u.gfx9.surf_offset (read by the engine) | always |
| 5 | address bits 31:0 of handle + luma->u.gfx9.surf_offset | always |
| 6 | address bits 63:32 of handle + chroma ? chroma->u.gfx9.surf_offset : luma->u.gfx9.surf_pitch (read by the engine) | always |
| 7 | address bits 31:0 of handle + chroma ? chroma->u.gfx9.surf_offset : luma->u.gfx9.surf_pitch | always |
| 8 | enc_params.input_pic_luma_pitch | always |
| 9 | enc_params.input_pic_chroma_pitch | always |
| 10 | enc_params.input_pic_swizzle_mode | always |
| 11 | enc_params.reference_picture_index | always |
| 12 | enc_params.reconstructed_picture_index | always |

#### radeon_enc_ctx: packet `cmd.ctx`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id cmd.ctx | always |
| 2 | address bits 63:32 of dpb->buf (read and written by the engine) | always |
| 3 | address bits 31:0 of dpb->buf | always |
| 4 | ctx_buf.swizzle_mode | always |
| 5 | ctx_buf.rec_luma_pitch | always |
| 6 | ctx_buf.rec_chroma_pitch | always |
| 7 | ctx_buf.num_reconstructed_pictures | always |
| 8 | pic->luma_offset | for (int i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 9 | pic->chroma_offset | for (int i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 10 | pic->av1.av1_cdf_frame_context_offset | for (int i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++); if (is_av1) |
| 11 | pic->av1.av1_cdef_algorithm_context_offset | for (int i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++); if (is_av1) |
| 12 | 0x00000000 | for (int i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++); else of (if (is_av1)) |
| 13 | 0x00000000 | for (int i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++); else of (if (is_av1)) |
| 14 | ctx_buf.pre_encode_picture_luma_pitch | always |
| 15 | ctx_buf.pre_encode_picture_chroma_pitch | always |
| 16 | pic->luma_offset | for (int i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 17 | pic->chroma_offset | for (int i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 18 | pic->av1.av1_cdf_frame_context_offset | for (int i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++); if (is_av1) |
| 19 | pic->av1.av1_cdef_algorithm_context_offset | for (int i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++); if (is_av1) |
| 20 | 0x00000000 | for (int i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++); else of (if (is_av1)) |
| 21 | 0x00000000 | for (int i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++); else of (if (is_av1)) |
| 22 | ctx_buf.pre_encode_input_picture.rgb.red_offset | always |
| 23 | ctx_buf.pre_encode_input_picture.rgb.green_offset | always |
| 24 | ctx_buf.pre_encode_input_picture.rgb.blue_offset | always |
| 25 | ctx_buf.two_pass_search_center_map_offset | always |
| 26 | ctx_buf.av1.av1_sdb_intermediate_context_offset | if (is_av1) |
| 27 | ctx_buf.colloc_buffer_offset | else of (if (is_av1)) |

#### radeon_enc_header_av1: packet order

1. `tile_config`
2. `obu_instructions`
3. `encode_params`
4. `encode_params_codec_spec`
5. `cdf_default_table`

### Emitter `mesa/src/gallium/drivers/radeonsi/mm/radeon_vcn_enc_5_0.c`

#### radeon_enc_cdf_default_table: packet `cmd.cdf_default_table_av1`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id cmd.cdf_default_table_av1 | always |
| 2 | av1_cdf_default_table.use_cdf_default | always |
| 3 | address bits 63:32 of cdf->buf (read and written by the engine) | always |
| 4 | address bits 31:0 of cdf->buf | always |

#### radeon_enc_spec_misc: packet `cmd.spec_misc_h264`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id cmd.spec_misc_h264 | always |
| 2 | spec_misc.constrained_intra_pred_flag | always |
| 3 | spec_misc.cabac_enable | always |
| 4 | spec_misc.cabac_init_idc | always |
| 5 | spec_misc.transform_8x8_mode | always |
| 6 | spec_misc.half_pel_enabled | always |
| 7 | spec_misc.quarter_pel_enabled | always |
| 8 | spec_misc.profile_idc | always |
| 9 | spec_misc.level_idc | always |
| 10 | spec_misc.b_picture_enabled | always |
| 11 | spec_misc.weighted_bipred_idc | always |

#### radeon_enc_encode_params: packet `cmd.enc_params`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id cmd.enc_params | always |
| 2 | enc_params.pic_type | always |
| 3 | enc_params.allowed_max_bitstream_size | always |
| 4 | address bits 63:32 of handle + luma->u.gfx9.surf_offset (read by the engine) | always |
| 5 | address bits 31:0 of handle + luma->u.gfx9.surf_offset | always |
| 6 | address bits 63:32 of handle + chroma ? chroma->u.gfx9.surf_offset : luma->u.gfx9.surf_pitch (read by the engine) | always |
| 7 | address bits 31:0 of handle + chroma ? chroma->u.gfx9.surf_offset : luma->u.gfx9.surf_pitch | always |
| 8 | enc_params.input_pic_luma_pitch | always |
| 9 | enc_params.input_pic_chroma_pitch | always |
| 10 | enc_params.input_pic_swizzle_mode | always |
| 11 | enc_params.reconstructed_picture_index | always |

#### radeon_enc_encode_params_h264: packet `cmd.enc_params_h264`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id cmd.enc_params_h264 | always |
| 2 | h264_enc_params.input_picture_structure | always |
| 3 | h264_enc_params.input_pic_order_cnt | always |
| 4 | h264_enc_params.is_reference | always |
| 5 | h264_enc_params.is_long_term | always |
| 6 | h264_enc_params.interlaced_mode | always |
| 7 | h264_enc_params.ref_list0[i] | for (int i = 0; i < RENCODE_H264_MAX_REFERENCE_LIST_SIZE; i++) |
| 8 | h264_enc_params.num_active_references_l0 | always |
| 9 | h264_enc_params.ref_list1[i] | for (int i = 0; i < RENCODE_H264_MAX_REFERENCE_LIST_SIZE; i++) |
| 10 | h264_enc_params.num_active_references_l1 | always |
| 11 | h264_enc_params.lsm_reference_pictures[0].list | always |
| 12 | h264_enc_params.lsm_reference_pictures[0].list_index | always |
| 13 | h264_enc_params.lsm_reference_pictures[1].list | always |
| 14 | h264_enc_params.lsm_reference_pictures[1].list_index | always |

#### radeon_enc_spec_misc_av1: packet `cmd.spec_misc_av1`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id cmd.spec_misc_av1 | always |
| 2 | av1_spec_misc.palette_mode_enable | always |
| 3 | av1_spec_misc.mv_precision | always |
| 4 | av1_spec_misc.cdef_mode | always |
| 5 | av1_spec_misc.cdef_bits | always |
| 6 | av1_spec_misc.cdef_damping_minus3 | always |
| 7 | av1_spec_misc.cdef_y_pri_strength[i] | for (int i = 0; i < RENCODE_AV1_CDEF_MAX_NUM; i++) |
| 8 | av1_spec_misc.cdef_y_sec_strength[i] | for (int i = 0; i < RENCODE_AV1_CDEF_MAX_NUM; i++) |
| 9 | av1_spec_misc.cdef_uv_pri_strength[i] | for (int i = 0; i < RENCODE_AV1_CDEF_MAX_NUM; i++) |
| 10 | av1_spec_misc.cdef_uv_sec_strength[i] | for (int i = 0; i < RENCODE_AV1_CDEF_MAX_NUM; i++) |
| 11 | 0 | always |
| 12 | av1_spec_misc.disable_cdf_update | always |
| 13 | av1_spec_misc.disable_frame_end_update_cdf | always |
| 14 | av1_spec_misc.disallow_skip_mode | always |
| 15 | av1_spec_misc.delta_q_y_dc | always |
| 16 | av1_spec_misc.delta_q_u_dc | always |
| 17 | av1_spec_misc.delta_q_u_ac | always |
| 18 | av1_spec_misc.delta_q_v_dc | always |
| 19 | av1_spec_misc.delta_q_v_ac | always |
| 20 | 0 | always |
| 21 | 0 | always |

#### radeon_enc_ctx: packet `cmd.ctx`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id cmd.ctx | always |
| 2 | address bits 63:32 of dpb->buf (read and written by the engine) | always |
| 3 | address bits 31:0 of dpb->buf | always |
| 4 | ctx_buf.num_reconstructed_pictures | always |
| 5 | address bits 63:32 of dpb->buf (read and written by the engine) | for (i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 6 | address bits 31:0 of dpb->buf | for (i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 7 | ctx_buf.rec_luma_pitch | for (i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 8 | address bits 63:32 of dpb->buf (read and written by the engine) | for (i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 9 | address bits 31:0 of dpb->buf | for (i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 10 | ctx_buf.rec_chroma_pitch | for (i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 11 | address bits 63:32 of dpb->buf (read and written by the engine) | for (i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 12 | address bits 31:0 of dpb->buf | for (i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 13 | 0 | for (i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 14 | swizzle_mode | for (i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 15 | address bits 63:32 of meta->buf + pic->frame_context_buffer_offset (read and written by the engine) | for (i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 16 | address bits 31:0 of meta->buf + pic->frame_context_buffer_offset | for (i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 17 | pic->h264.colloc_buffer_offset | for (i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++); if (is_h264) |
| 18 | 0 | for (i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++); if (is_h264) |
| 19 | pic->av1.av1_cdf_frame_context_offset | for (i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++); else if (is_av1) |
| 20 | pic->av1.av1_cdef_algorithm_context_offset | for (i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++); else if (is_av1) |
| 21 | 0 | for (i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++); else of (else if (is_av1)) |
| 22 | 0 | for (i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++); else of (else if (is_av1)) |
| 23 | pic->encode_metadata_offset | for (i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 24 | address bits 63:32 of dpb->buf (read and written by the engine) | for (int i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 25 | address bits 31:0 of dpb->buf | for (int i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 26 | ctx_buf.rec_luma_pitch | for (int i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 27 | address bits 63:32 of dpb->buf (read and written by the engine) | for (int i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 28 | address bits 31:0 of dpb->buf | for (int i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 29 | ctx_buf.rec_chroma_pitch | for (int i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 30 | address bits 63:32 of dpb->buf (read and written by the engine) | for (int i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 31 | address bits 31:0 of dpb->buf | for (int i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 32 | 0 | for (int i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 33 | swizzle_mode | for (int i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 34 | address bits 63:32 of meta->buf + pic->frame_context_buffer_offset (read and written by the engine) | for (int i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 35 | address bits 31:0 of meta->buf + pic->frame_context_buffer_offset | for (int i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 36 | pic->h264.colloc_buffer_offset | for (int i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++); if (is_h264) |
| 37 | 0 | for (int i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++); if (is_h264) |
| 38 | pic->av1.av1_cdf_frame_context_offset | for (int i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++); else if (is_av1) |
| 39 | pic->av1.av1_cdef_algorithm_context_offset | for (int i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++); else if (is_av1) |
| 40 | 0 | for (int i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++); else of (else if (is_av1)) |
| 41 | 0 | for (int i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++); else of (else if (is_av1)) |
| 42 | pic->encode_metadata_offset | for (int i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 43 | ctx_buf.pre_encode_picture_luma_pitch | always |
| 44 | ctx_buf.pre_encode_picture_chroma_pitch | always |
| 45 | ctx_buf.pre_encode_input_picture.rgb.red_offset | always |
| 46 | ctx_buf.pre_encode_input_picture.rgb.green_offset | always |
| 47 | ctx_buf.pre_encode_input_picture.rgb.blue_offset | always |
| 48 | ctx_buf.av1.av1_sdb_intermediate_context_offset | always |

#### radeon_enc_ctx_tier2: packet `cmd.ctx`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id cmd.ctx | always |
| 2 | address bits 63:32 of dpb->buf (read and written by the engine) | if (dpb) |
| 3 | address bits 31:0 of dpb->buf | if (dpb) |
| 4 | 0 | else of (if (dpb)) |
| 5 | 0 | else of (if (dpb)) |
| 6 | num_refs | always |
| 7 | 0 | for (uint32_t i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++); if (!dpb_bufs[i]); for (int j = 0; j < 15; j++) |
| 8 | address bits 63:32 of luma->buffer.buf + luma->surface.u.gfx9.surf_offset (read and written by the engine) | for (uint32_t i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 9 | address bits 31:0 of luma->buffer.buf + luma->surface.u.gfx9.surf_offset | for (uint32_t i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 10 | luma->surface.u.gfx9.surf_pitch | for (uint32_t i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 11 | address bits 63:32 of chroma->buffer.buf + chroma->surface.u.gfx9.surf_offset (read and written by the engine) | for (uint32_t i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 12 | address bits 31:0 of chroma->buffer.buf + chroma->surface.u.gfx9.surf_offset | for (uint32_t i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 13 | chroma->surface.u.gfx9.surf_pitch | for (uint32_t i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 14 | 0 | for (uint32_t i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 15 | 0 | for (uint32_t i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 16 | 0 | for (uint32_t i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 17 | luma->surface.u.gfx9.swizzle_mode | for (uint32_t i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 18 | address bits 63:32 of fcb->buf (read and written by the engine) | for (uint32_t i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 19 | address bits 31:0 of fcb->buf | for (uint32_t i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 20 | fcb_offset.h264.colloc_buffer_offset | for (uint32_t i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++); if (is_h264) |
| 21 | 0 | for (uint32_t i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++); if (is_h264) |
| 22 | fcb_offset.av1.av1_cdf_frame_context_offset | for (uint32_t i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++); else if (is_av1) |
| 23 | fcb_offset.av1.av1_cdef_algorithm_context_offset | for (uint32_t i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++); else if (is_av1) |
| 24 | 0 | for (uint32_t i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++); else of (else if (is_av1)) |
| 25 | 0 | for (uint32_t i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++); else of (else if (is_av1)) |
| 26 | 0 | for (uint32_t i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 27 | 0 | for (uint32_t i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++); if (!quality_modes.pre_encode_mode \|\| !dpb_bufs[i]); for (int j = 0; j < 15; j++) |
| 28 | address bits 63:32 of luma->buffer.buf + luma->surface.u.gfx9.surf_offset (read and written by the engine) | for (uint32_t i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 29 | address bits 31:0 of luma->buffer.buf + luma->surface.u.gfx9.surf_offset | for (uint32_t i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 30 | luma->surface.u.gfx9.surf_pitch | for (uint32_t i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 31 | address bits 63:32 of chroma->buffer.buf + chroma->surface.u.gfx9.surf_offset (read and written by the engine) | for (uint32_t i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 32 | address bits 31:0 of chroma->buffer.buf + chroma->surface.u.gfx9.surf_offset | for (uint32_t i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 33 | chroma->surface.u.gfx9.surf_pitch | for (uint32_t i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 34 | 0 | for (uint32_t i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 35 | 0 | for (uint32_t i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 36 | 0 | for (uint32_t i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 37 | luma->surface.u.gfx9.swizzle_mode | for (uint32_t i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 38 | address bits 63:32 of fcb->buf (read and written by the engine) | for (uint32_t i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 39 | address bits 31:0 of fcb->buf | for (uint32_t i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 40 | fcb_offset.h264.colloc_buffer_offset | for (uint32_t i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++); if (is_h264) |
| 41 | 0 | for (uint32_t i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++); if (is_h264) |
| 42 | fcb_offset.av1.av1_cdf_frame_context_offset | for (uint32_t i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++); else if (is_av1) |
| 43 | fcb_offset.av1.av1_cdef_algorithm_context_offset | for (uint32_t i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++); else if (is_av1) |
| 44 | 0 | for (uint32_t i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++); else of (else if (is_av1)) |
| 45 | 0 | for (uint32_t i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++); else of (else if (is_av1)) |
| 46 | 0 | for (uint32_t i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 47 | ctx_buf.pre_encode_picture_luma_pitch | always |
| 48 | ctx_buf.pre_encode_picture_chroma_pitch | always |
| 49 | ctx_buf.pre_encode_input_picture.rgb.red_offset | always |
| 50 | ctx_buf.pre_encode_input_picture.rgb.green_offset | always |
| 51 | ctx_buf.pre_encode_input_picture.rgb.blue_offset | always |
| 52 | ctx_buf.av1.av1_sdb_intermediate_context_offset | always |

#### radeon_enc_ctx_override: packet `cmd.ctx_override`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id cmd.ctx_override | always |
| 2 | pic->luma_offset | for (int i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 3 | pic->chroma_offset | for (int i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 4 | pic->chroma_v_offset | for (int i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 5 | pic->luma_offset | for (int i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 6 | pic->chroma_offset | for (int i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |
| 7 | pic->chroma_v_offset | for (int i = 0; i < RENCODE_MAX_NUM_RECONSTRUCTED_PICTURES; i++) |

#### radeon_enc_metadata: packet `cmd.metadata`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id cmd.metadata | always |
| 2 | address bits 63:32 of meta->buf (read and written by the engine) | always |
| 3 | address bits 31:0 of meta->buf | always |
| 4 | metadata.two_pass_search_center_map_offset | always |

#### radeon_enc_output_format: packet `cmd.output_format`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id cmd.output_format | always |
| 2 | enc_output_format.output_color_volume | always |
| 3 | enc_output_format.output_color_range | always |
| 4 | enc_output_format.output_chroma_subsampling | always |
| 5 | enc_output_format.output_chroma_location | always |
| 6 | enc_output_format.output_color_bit_depth | always |

#### radeon_enc_rc_per_pic: packet `cmd.rc_per_pic`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id cmd.rc_per_pic | always |
| 2 | rc_per_pic.qp_i | always |
| 3 | rc_per_pic.qp_p | always |
| 4 | rc_per_pic.qp_b | always |
| 5 | rc_per_pic.min_qp_i | always |
| 6 | rc_per_pic.max_qp_i | always |
| 7 | rc_per_pic.min_qp_p | always |
| 8 | rc_per_pic.max_qp_p | always |
| 9 | rc_per_pic.min_qp_b | always |
| 10 | rc_per_pic.max_qp_b | always |
| 11 | rc_per_pic.max_au_size_i | always |
| 12 | rc_per_pic.max_au_size_p | always |
| 13 | rc_per_pic.max_au_size_b | always |
| 14 | rc_per_pic.enabled_filler_data | always |
| 15 | rc_per_pic.skip_frame_enable | always |
| 16 | rc_per_pic.enforce_hrd | always |
| 17 | rc_per_pic.qvbr_quality_level | always |

#### radeon_enc_encode_params_hevc: packet `cmd.enc_params_hevc`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id cmd.enc_params_hevc | always |
| 2 | hevc_enc_params.ref_list0[0] | always |
| 3 | 0x00000000 | for (int i = 1; i < RENCODE_HEVC_MAX_REFERENCE_LIST_SIZE; i++) |
| 4 | hevc_enc_params.num_active_references_l0 | always |
| 5 | hevc_enc_params.lsm_reference_pictures_list_index | always |

#### radeon_enc_encode_params_av1: packet `cmd.enc_params_av1`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id cmd.enc_params_av1 | always |
| 2 | av1_enc_params.ref_frames[i] | for (int i = 0; i < RENCODE_AV1_REFS_PER_FRAME; i++) |
| 3 | av1_enc_params.lsm_reference_frame_index[0] | always |
| 4 | av1_enc_params.lsm_reference_frame_index[1] | always |
| 5 | av1_enc_params.cur_order_hint | always |

#### radeon_enc_spec_misc_hevc: packet `cmd.spec_misc_hevc`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id cmd.spec_misc_hevc | always |
| 2 | hevc_spec_misc.log2_min_luma_coding_block_size_minus3 | always |
| 3 | hevc_spec_misc.amp_disabled | always |
| 4 | hevc_spec_misc.strong_intra_smoothing_enabled | always |
| 5 | hevc_spec_misc.constrained_intra_pred_flag | always |
| 6 | hevc_spec_misc.cabac_init_flag | always |
| 7 | hevc_spec_misc.half_pel_enabled | always |
| 8 | hevc_spec_misc.quarter_pel_enabled | always |
| 9 | hevc_spec_misc.transform_skip_disabled | always |
| 10 | 0 | always |
| 11 | hevc_spec_misc.cu_qp_delta_enabled_flag | always |

#### radeon_enc_tile_config_av1: packet `cmd.tile_config_av1`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id cmd.tile_config_av1 | always |
| 2 | p_config->num_tile_cols | always |
| 3 | p_config->num_tile_rows | always |
| 4 | p_config->tile_widths[i] | for (i = 0; i < RENCODE_AV1_TILE_CONFIG_MAX_NUM_COLS; i++) |
| 5 | p_config->tile_height[i] | for (i = 0; i < RENCODE_AV1_TILE_CONFIG_MAX_NUM_ROWS; i++) |
| 6 | p_config->num_tile_groups | always |
| 7 | p_config->tile_groups[i].start | for (i = 0; i < RENCODE_AV1_TILE_CONFIG_MAX_NUM_COLS * RENCODE_AV1_TILE_CONFIG_MAX_NUM_ROWS; i++) |
| 8 | p_config->tile_groups[i].end | for (i = 0; i < RENCODE_AV1_TILE_CONFIG_MAX_NUM_COLS * RENCODE_AV1_TILE_CONFIG_MAX_NUM_ROWS; i++) |
| 9 | p_config->context_update_tile_id_mode | always |
| 10 | p_config->context_update_tile_id | always |
| 11 | p_config->tile_size_bytes_minus_1 | always |

#### radeon_enc_obu_instruction: packet `cmd.bitstream_instruction_av1`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id cmd.bitstream_instruction_av1 | always |

#### radeon_enc_session_init: packet `cmd.session_init`

| Item | Content | Condition or repetition |
|---|---|---|
| 0 | packet size in bytes (header included) | always |
| 1 | command id cmd.session_init | always |
| 2 | session_init.encode_standard | always |
| 3 | session_init.aligned_picture_width | always |
| 4 | session_init.aligned_picture_height | always |
| 5 | session_init.padding_width | always |
| 6 | session_init.padding_height | always |
| 7 | session_init.pre_encode_mode | always |
| 8 | session_init.pre_encode_chroma_enabled | always |
| 9 | session_init.slice_output_enabled | always |
| 10 | session_init.display_remote | always |
| 11 | 0 | always |

### Emitter `mesa/src/gallium/drivers/radeonsi/mm/radeon_vcn_enc.c`

#### radeon_enc_begin_frame: packet order

1. `begin` (when if (!si))

#### radeon_enc_encode_bitstream: packet order

1. `encode`

#### radeon_enc_destroy: packet order

1. `destroy` (when if (si))

## Emitter macros and driver-private values

The packet tables above are what these macros produce; they are listed here because their behaviour decides the dword order:

- `RADEON_ENC_BEGIN(cmd)` / `RVCE_BEGIN(cmd)`: reserve one dword for the size, then write `cmd`. `RADEON_ENC_END()` / `RVCE_END()`:
  store the packet's byte size (header included) in the reserved dword; the VCN version also adds it to the task's running total,
  which `task_info` carries (`total_size_of_all_packages`).
- `RADEON_ENC_CS(v)` / `RVCE_CS(v)`: append one dword.
- `RADEON_ENC_READ`, `RADEON_ENC_WRITE`, `RADEON_ENC_READWRITE`: add the buffer to the submission's buffer list and append its GPU
  address plus offset as two dwords, bits 63:32 first. The `RVCE_*` versions do the same when the kernel runs VCE IBs in VM mode;
  without a VM (VCE 1.0-3.x physical mode, section 10.5 of [VideoCodecs.md](VideoCodecs.md)) they append the relocation index x 4
  and the offset instead, which the kernel's command-stream checker replaces with the buffer's physical address (bits 63:32 in the
  first dword, 31:0 in the second).
- `RADEON_ENC_ADDR_SWAP()`: exchange the last two dwords written, so that an address just appended by one of the macros above ends
  up with bits 31:0 first. The packet tables mark these places as "address swap".
- `dpb_type` (radeonsi encoder state, `radeon_vcn_enc.h`): `DPB_LEGACY` 0, `DPB_TIER_2` 1. Tier 2 passes the reference pictures as
  separate surfaces (one per DPB slot) instead of offsets into one context buffer. A driver-side choice, not a firmware value.

Not listed in this file, on purpose: the parameter structures the emitters read from (`rvcn_enc_*_t` of `ac_vcn_enc.h` other than the
firmware-written ones in part 2, `ruvd_enc_*` of `radeon_uvd_enc.h`, `rvce_*` of `radeon_vce.h`). They are the drivers' staging
areas; what reaches the firmware is exactly the packet layouts of part 3, with the field names of those structures.

## Verification against the headers and emitters

Part 1 and part 2 were compared with `ac_vcn_enc.h`, `ac_vcn_enc.c` (the `RENCODE_IB_PARAM_*` defines that live in the `.c` file),
`radeon_vce.h`, `radeon_uvd_enc.h` and `radeon_vcn_enc.h` by a compile-only check (each constant, structure size, alignment and
member offset turned into a C11 `_Static_assert`): 438 assertions, all holding. Part 3 was compared with the emitters by a script
that reads every `BEGIN ... END` block of `radeon_vce.c`, `radeon_uvd_enc.c`, `radeon_vcn_enc_1_2.c`, `radeon_vcn_enc_2_0.c`,
`radeon_vcn_enc_3_0.c`, `radeon_vcn_enc_4_0.c` and `radeon_vcn_enc_5_0.c` (14, 24, 35, 6, 8, 6 and 17 blocks) and checks that each
has a packet table with the same items in the same order: 110 packet sections, every block covered. Six sections differ from a
literal reading of the macros, all for reasons the tables already state: rows that the emitter patches after the block (task size),
slice-header and bitstream-instruction template rows written in a loop, and the VCN 4 AV1 CDF default table address, which is
written low dword first (address swap).

Radv (`src/amd/vulkan/radv_video_enc.c`) builds the same packets for Vulkan video. Its blocks were compared with radeonsi's: the
dword layouts are the same per generation. Differences in what it sends are listed in section 11.1 of [VideoCodecs.md](VideoCodecs.md).

