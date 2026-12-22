# Intel Gen8 (Broadwell, Cherry Trail/Braswell): MFX video commands

Companion to [Gen8Broadwell.md](Gen8Broadwell.md). Generated from Mesa `src/intel/genxml/gen80.xml` with its import chain resolved (see
[Gen8Broadwell.Commands.md](Gen8Broadwell.Commands.md) for how to read the tables). These are the MFX (multi-format codec) commands of
the video command streamer (VCS) that Mesa's genxml describes: pipeline setup, buffer addresses, and the AVC, MPEG-2, VC-1, JPEG and
VP8 decode and encode (PAK) state. Mesa lists them for batch decoding only and builds none of them.

Some of these genxml entries are wrong for Gen8: MFX_QM_STATE, MFX_AVC_IMG_STATE, MFX_AVC_SLICE_STATE, MFD_AVC_DPB_STATE (default
length field), MFX_MPEG2_PIC_STATE, MFX_VP8_PIC_STATE and MFX_JPEG_HUFF_TABLE_STATE. The working Broadwell video drivers
(intel-vaapi-driver, Intel Media Driver) use other lengths and fields. [Gen8Broadwell.VideoCommands.md](Gen8Broadwell.VideoCommands.md)
has the fields from the Intel Media Driver, a length comparison, and the reason for each difference. Use that companion to build
commands, and this one to decode Mesa's batch dumps. Section 13 of the main document gives the command order, the buffer sizes and
the per-codec field values.

## Commands

| Command | DW0 (length field as default) | Length (DW) | Engine |
|:--|:--|--:|:--|
| MFX_WAIT | 0x68000000 | 1 | video |
| MFX_PIPE_MODE_SELECT | 0x70000003 | 5 | video |
| MFX_SURFACE_STATE | 0x70010004 | 6 | video |
| MFX_PIPE_BUF_ADDR_STATE | 0x7002003b | 61 | video |
| MFX_IND_OBJ_BASE_ADDR_STATE | 0x70030018 | 26 | video |
| MFX_BSP_BUF_BASE_ADDR_STATE | 0x70040008 | 10 | video |
| MFX_STATE_POINTER | 0x70060000 | 2 | video |
| MFX_QM_STATE | 0x70070020 | 34 | video |
| MFX_FQM_STATE | 0x70080020 | 34 | video |
| MFX_DBK_OBJECT | 0x7009000b | 13 | video |
| MFD_IT_OBJECT | 0x70290006 | variable | video |
| MFX_PAK_INSERT_OBJECT | 0x70480000 | variable | video |
| MFX_STITCH_OBJECT | 0x704a0000 | variable | video |
| MFX_AVC_IMG_STATE | 0x7100000c | 14 | video |
| MFX_AVC_DIRECTMODE_STATE | 0x71020045 | 71 | video |
| MFX_AVC_SLICE_STATE | 0x71030008 | 10 | video |
| MFX_AVC_REF_IDX_STATE | 0x71040008 | 10 | video |
| MFX_AVC_WEIGHTOFFSET_STATE | 0x71050060 | 98 | video |
| MFD_AVC_PICID_STATE | 0x71250008 | 10 | video |
| MFD_AVC_DPB_STATE | 0x71260009 | 27 | video |
| MFD_AVC_SLICEADDR | 0x71270001 | 3 | video |
| MFD_AVC_BSD_OBJECT | 0x71280004 | 6 | video |
| MFC_AVC_PAK_OBJECT | 0x7149000a | 12 | video |
| MFX_VC1_PRED_PIPE_STATE | 0x72010004 | 6 | video |
| MFX_VC1_DIRECTMODE_STATE | 0x72020005 | 7 | video |
| MFD_VC1_SHORT_PIC_STATE | 0x72200003 | 5 | video |
| MFD_VC1_LONG_PIC_STATE | 0x72210004 | 6 | video |
| MFD_VC1_BSD_OBJECT | 0x72280003 | 5 | video |
| MFX_MPEG2_PIC_STATE | 0x73000000 | 2 | video |
| MFD_MPEG2_BSD_OBJECT | 0x73280003 | 5 | video |
| MFC_MPEG2_SLICEGROUP_STATE | 0x73430006 | 8 | video |
| MFC_MPEG2_PAK_OBJECT | 0x73490007 | 9 | video |
| MFX_VP8_PIC_STATE | 0x74000000 | 2 | video |
| MFD_VP8_BSD_OBJECT | 0x74280014 | 22 | video |
| MFX_VP8_PAK_OBJECT | 0x74490005 | 7 | video |
| MFX_JPEG_PIC_STATE | 0x77000001 | 3 | video |
| MFX_JPEG_HUFF_TABLE_STATE | 0x7702033d | 831 | video |
| MFD_JPEG_BSD_OBJECT | 0x77280004 | 6 | video |

### MFC_AVC_PAK_OBJECT

DW0 = 0x7149000a, length 12 DW, length field = total DW - 2, engine video.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 11:0 | DWord Length | uint | default 10 |
| 0 | 20:16 | SubOpcode B | uint | default 9 |
| 0 | 23:21 | SubOpcode A | uint | default 2 |
| 0 | 26:24 | Media Command Opcode | uint | default 1 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 9:0 | Indirect PAK-MV Data Length | uint |  |
| 2 | 28:0 | Indirect PAK-MV Data Start Address Offset | offset |  |
| 3+ | | *array of 8 elements, 32 bits each, from DW 3; rows marked `[]` are relative to one element* | | |
| [] 0 | 31:0 | Inline Data | uint |  |

### MFC_MPEG2_PAK_OBJECT

DW0 = 0x73490007, length 9 DW, length field = total DW - 2, engine video.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 11:0 | DWord Length | uint | default 7 |
| 0 | 20:16 | SubOpcode B | uint | default 9 |
| 0 | 23:21 | SubOpcode A | uint | default 2 |
| 0 | 26:24 | Media Command Opcode | uint | default 3 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1+ | | *array of 8 elements, 32 bits each, from DW 1; rows marked `[]` are relative to one element* | | |
| [] 0 | 31:0 | Inline Data | uint |  |

### MFC_MPEG2_SLICEGROUP_STATE

DW0 = 0x73430006, length 8 DW, length field = total DW - 2, engine video.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 11:0 | DWord Length | uint | default 6 |
| 0 | 20:16 | SubOpcode B | uint | default 3 |
| 0 | 23:21 | SubOpcode A | uint | default 2 |
| 0 | 26:24 | Media Command Opcode | uint | default 3 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 1:0 | Stream ID | uint |  |
| 1 | 7:4 | Slice ID | uint |  |
| 1 | 12 | Intra Slice Flag | bool |  |
| 1 | 13 | Intra Slice | bool |  |
| 1 | 14 | First Slice Header Disable | bool |  |
| 1 | 15 | Tail Insertion Present | bool |  |
| 1 | 16 | Slice Data Insertion Present | bool |  |
| 1 | 17 | Header Insertion Present | bool |  |
| 1 | 18 | Compressed BitStream Output Disable | bool |  |
| 1 | 19 | Last Slice | bool |  |
| 1 | 20 | MB Type Skip Conversion Disable | bool |  |
| 1 | 22 | Rate Control Panic Type | uint | 0=QP Panic, 1=CBP Panic |
| 1 | 23 | Rate Control Panic Enable | bool |  |
| 1 | 27:24 | Rate Control Stable Tolerance | uint |  |
| 1 | 29:28 | Rate Control Triggle Mode | uint | 0=Always Rate Control, 1=Gentle Rate Control, 2=Loose Rate Control |
| 1 | 30 | Reset Rate Control Counter | bool |  |
| 1 | 31 | Rate Control Counter Enable | bool |  |
| 2 | 7:0 | First MB X Count | uint |  |
| 2 | 15:8 | First MB Y Count | uint |  |
| 2 | 23:16 | Next Slice Group MB X Count | uint |  |
| 2 | 31:24 | Next Slice Group MB Y Count | uint |  |
| 3 | 5:0 | Slice Group QP | uint |  |
| 3 | 8 | Slice Group Skip | bool |  |
| 4 | 28:0 | Indirect PAK-BSE Data Start Address | offset |  |
| 5 | 3:0 | Grow Init | uint |  |
| 5 | 7:4 | Grow Resistance | uint |  |
| 5 | 11:8 | Shrink Init | uint |  |
| 5 | 15:12 | Shrink Resistance | uint |  |
| 5 | 23:16 | QP Max Positive Modifier Magnitude | uint |  |
| 5 | 31:24 | QP Max Negative Modifier Magnitude | uint |  |
| 6 | 3:0 | Correct 1 | uint |  |
| 6 | 7:4 | Correct 2 | uint |  |
| 6 | 11:8 | Correct 3 | uint |  |
| 6 | 15:12 | Correct 4 | uint |  |
| 6 | 19:16 | Correct 5 | uint |  |
| 6 | 23:20 | Correct 6 | uint |  |
| 7 | 3:0 | CV0 | uint |  |
| 7 | 7:4 | CV1 | uint |  |
| 7 | 11:8 | CV2 | uint |  |
| 7 | 15:12 | CV3 | uint |  |
| 7 | 19:16 | CV4 | uint |  |
| 7 | 23:20 | CV5 | uint |  |
| 7 | 27:24 | CV6 | uint |  |
| 7 | 31:28 | CV7 | uint |  |

### MFD_AVC_BSD_OBJECT

DW0 = 0x71280004, length 6 DW, length field = total DW - 2, engine video.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 11:0 | DWord Length | uint | default 4 |
| 0 | 20:16 | SubOpcode B | uint | default 8 |
| 0 | 23:21 | SubOpcode A | uint | default 1 |
| 0 | 26:24 | Media Command Opcode | uint | default 1 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 31:0 | Indirect BSD Data Length | uint |  |
| 2 | 28:0 | Indirect BSD Data Start Address | address |  |
| 3-5 | 95:0 | Inline Data | INLINE_DATA_DESCRIPTION_FOR_MFD_AVC_BSD_OBJECT |  |

### MFD_AVC_DPB_STATE

DW0 = 0x71260009, length 27 DW, length field = total DW - 2, engine video.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 11:0 | DWord Length | uint | default 9 |
| 0 | 20:16 | SubOpcode B | uint | default 6 |
| 0 | 23:21 | SubOpcode A | uint | default 1 |
| 0 | 26:24 | Media Command Opcode | uint | default 1 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1+ | | *array of 16 elements, 1 bits each, from DW 1; rows marked `[]` are relative to one element* | | |
| [] 0 | 0 | Non-Existing Frame | uint | 1=INVALID, 0=VALID |
| 1+ | | *array of 16 elements, 1 bits each, from DW 1 bit 16; rows marked `[]` are relative to one element* | | |
| [] 0 | 0 | Long Term Frame | uint |  |
| 2+ | | *array of 16 elements, 2 bits each, from DW 2; rows marked `[]` are relative to one element* | | |
| [] 0 | 1:0 | Used for Reference | uint | 0=NOT_REFERENCE, 1=TOP_FIELD, 2=BOTTOM_FIELD, 3=FRAME |
| 3+ | | *array of 16 elements, 16 bits each, from DW 3; rows marked `[]` are relative to one element* | | |
| [] 0 | 15:0 | LTST Frame Number List | uint | prefix LTST; 1=Long Term Frame, 0=Short Term Frame |
| 11+ | | *array of 16 elements, 16 bits each, from DW 11; rows marked `[]` are relative to one element* | | |
| [] 0 | 15:0 | View ID | uint |  |
| 19+ | | *array of 16 elements, 8 bits each, from DW 19; rows marked `[]` are relative to one element* | | |
| [] 0 | 7:0 | L0 View Order | uint |  |
| 23+ | | *array of 16 elements, 8 bits each, from DW 23; rows marked `[]` are relative to one element* | | |
| [] 0 | 7:0 | L1 View Order | uint |  |

### MFD_AVC_PICID_STATE

DW0 = 0x71250008, length 10 DW, length field = total DW - 2, engine video.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 11:0 | DWord Length | uint | default 8 |
| 0 | 20:16 | SubOpcode B | uint | default 5 |
| 0 | 23:21 | SubOpcode A | uint | default 1 |
| 0 | 26:24 | Media Command Opcode | uint | default 1 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 0 | PictureID Remapping Disable | uint | 0=Use 16 bits Picture ID, 1=Use 4 bits FrameStoreID |
| 2+ | | *array of 16 elements, 16 bits each, from DW 2; rows marked `[]` are relative to one element* | | |
| [] 0 | 15:0 | Picture ID | uint |  |

### MFD_AVC_SLICEADDR

DW0 = 0x71270001, length 3 DW, length field = total DW - 2, engine video.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 11:0 | DWord Length | uint | default 1 |
| 0 | 20:16 | SubOpcode B | uint | default 7 |
| 0 | 23:21 | SubOpcode A | uint | default 1 |
| 0 | 26:24 | Media Command Opcode | uint | default 1 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 31:0 | Indirect BSD Data Length | uint |  |
| 2 | 28:0 | Indirect BSD Data Start Address | address |  |

### MFD_IT_OBJECT

DW0 = 0x70290006, length variable DW, length field = total DW - 2, engine video.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 11:0 | DWord Length | uint | default 6 |
| 0 | 20:16 | SubOpcode B | uint | default 9 |
| 0 | 23:21 | SubOpcode A | uint | default 1 |
| 0 | 26:24 | Media Command Opcode | uint | default 0 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 9:0 | Indirect IT-MV Data Length | uint |  |
| 2 | 28:0 | Indirect IT-MV Data Start Address Offset | offset |  |
| 3 | 11:0 | Indirect IT-COEFF Data Length | uint |  |
| 4 | 28:0 | Indirect IT-COEFF Data Start Address Offset | offset |  |
| 5 | 5:0 | Indirect IT-DBLK Control Data Length | uint |  |
| 6 | 28:0 | Indirect IT-DBLK Control Data Start Address Offset | offset |  |
| 7+ | | *array of n elements, 32 bits each, from DW 7; rows marked `[]` are relative to one element* | | |
| [] 0 | 31:0 | Inline Data | uint |  |

### MFD_JPEG_BSD_OBJECT

DW0 = 0x77280004, length 6 DW, length field = total DW - 2, engine video.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 11:0 | DWord Length | uint | default 4 |
| 0 | 20:16 | SubOpcode B | uint | default 8 |
| 0 | 23:21 | SubOpcode A | uint | default 1 |
| 0 | 26:24 | Media Command Opcode | uint | default 7 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 31:0 | Indirect Data Length | uint |  |
| 2 | 28:0 | Indirect Data Start Address | offset |  |
| 3 | 12:0 | Scan Vertical Position | uint |  |
| 3 | 28:16 | Scan Horizontal Position | uint |  |
| 4 | 25:0 | MCU Count | uint |  |
| 4 | 29:27 | Scan Components | uint |  |
| 4 | 30 | Interleaved | bool |  |
| 5 | 15:0 | Restart Interval | uint |  |

### MFD_MPEG2_BSD_OBJECT

DW0 = 0x73280003, length 5 DW, length field = total DW - 2, engine video.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 11:0 | DWord Length | uint | default 3 |
| 0 | 20:16 | SubOpcode B | uint | default 8 |
| 0 | 23:21 | SubOpcode A | uint | default 1 |
| 0 | 26:24 | Media Command Opcode | uint | default 3 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 31:0 | Indirect BSD Data Length | uint |  |
| 2 | 28:0 | Indirect BSD Data Start Address | offset |  |
| 3-4 | 63:0 | Inline Data | MFD_MPEG2_BSD_OBJECT_INLINE_DATA_DESCRIPTION |  |

### MFD_VC1_BSD_OBJECT

DW0 = 0x72280003, length 5 DW, length field = total DW - 2, engine video.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 11:0 | DWord Length | uint | default 3 |
| 0 | 20:16 | SubOpcode B | uint | default 8 |
| 0 | 23:21 | SubOpcode A | uint | default 1 |
| 0 | 26:24 | Media Command Opcode | uint | default 2 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 23:0 | Indirect BSD Data Length | uint |  |
| 2 | 28:0 | Indirect BSD Data Start Address | offset |  |
| 3 | 8:0 | Next Slice Vertical Position | uint |  |
| 3 | 23:16 | Slice Start Vertical Position | uint |  |
| 4 | 2:0 | First MB Bit Offset | uint |  |
| 4 | 4 | Emulation Prevention Byte Present | uint |  |
| 4 | 31:16 | First MB Byte Offset of Slice Data or Slice Header | uint |  |

### MFD_VC1_LONG_PIC_STATE

DW0 = 0x72210004, length 6 DW, length field = total DW - 2, engine video.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 11:0 | DWord Length | uint | default 4 |
| 0 | 20:16 | SubOpcode B | uint | default 1 |
| 0 | 23:21 | SubOpcode A | uint | default 1 |
| 0 | 26:24 | Media Command Opcode | uint | default 2 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 7:0 | Picture Width In MBs | uint |  |
| 1 | 23:16 | Picture Height In MBs | uint |  |
| 2 | 0 | VC1 Profile | uint | 0=Simple/Main Profile, 1=Advanced Profile |
| 2 | 3 | Second Field | bool |  |
| 2 | 4 | Overlap Smoothing Enable | bool |  |
| 2 | 5 | Loop Filter Enable | bool |  |
| 2 | 6 | Range Reduction Enable | bool |  |
| 2 | 7 | Range Reduction Scale | uint |  |
| 2 | 11:8 | MV Mode | uint |  |
| 2 | 12 | Sync Marker | bool |  |
| 2 | 13 | Interpolation Rounder Control | bool |  |
| 2 | 14 | Implicit Quantizer | bool |  |
| 2 | 15 | DMV Surface Valid | bool |  |
| 2 | 31:24 | Bitplane Buffer Pitch | uint |  |
| 3 | 7:0 | B Scale Factor | uint |  |
| 3 | 12:8 | PQ Value | uint |  |
| 3 | 20:16 | Alternative PQ Value | uint |  |
| 3 | 25:24 | Frame Coding Mode | uint | 0=Progressive Frame Picture, 1=Interlaced Frame Picture, 2=Field Picture with Top Field First, 3=Field Picture with Bottom Field First |
| 3 | 28:26 | Picture Type | uint |  |
| 3 | 30:29 | CONDOVER | uint |  |
| 4 | 0 | PQ Uniform | bool |  |
| 4 | 1 | Half QP | bool |  |
| 4 | 3:2 | Alternative PQ Configuration | uint |  |
| 4 | 7:4 | Alternative PQ Edge Mask | uint |  |
| 4 | 9:8 | Extended MV Range | uint |  |
| 4 | 11:10 | Extended DMV Range | uint |  |
| 4 | 19:16 | Forward Reference Distance | uint |  |
| 4 | 23:20 | Backward Reference Distance | uint |  |
| 4 | 24 | Number of References | uint | 0=One field referenced, 1=Two fields referenced |
| 4 | 25 | Reference Field Picture Polarity | uint | 0=Top (even) Field, 1=Bottom (odd) Field |
| 4 | 26 | Fast UV Motion Compensation | uint | 0=No Rounding, 1=Quarter-Pel offsets to Half/Full pel positions |
| 4 | 27 | Four MV Switch | uint | 0=Only 1-MV, 1=1, 2, or 4 MVs |
| 4 | 29:28 | Unified MV Mode | uint | 3=1-MV half-pel bilinear, 1=1-MV, 2=1-MV half-pel, 0=Mixed MV |
| 5 | 2:0 | Coded Block Pattern Table | uint |  |
| 5 | 3 | Intra Transform DC Table | uint |  |
| 5 | 5:4 | Picture-level Transform Chroma AC Coding Set Index | uint |  |
| 5 | 7:6 | Picture-level Transform Luma AC Coding Set Index | uint |  |
| 5 | 10:8 | MB Mode Table | uint |  |
| 5 | 11 | MB Transform Type | bool |  |
| 5 | 13:12 | Picture-level Transform Type | uint | 0=8x8 Transform, 1=8x4 Transform, 2=4x8 Transform, 3=4x4 Transform |
| 5 | 17:16 | 2-MV Block Pattern Table | uint |  |
| 5 | 19:18 | 4-MV Block Pattern Table | uint |  |
| 5 | 22:20 | MV Table | uint |  |
| 5 | 24 | FIELDTX Raw | bool |  |
| 5 | 25 | ACPRED Raw | bool |  |
| 5 | 26 | OVERFLAGS Raw | bool |  |
| 5 | 27 | DIRECTMB Raw | bool |  |
| 5 | 28 | SKIPMB Raw | bool |  |
| 5 | 29 | MVTYPEMB Raw | bool |  |
| 5 | 30 | FORWARDMB Raw | bool |  |
| 5 | 31 | Bitplane Buffer Present | bool |  |

### MFD_VC1_SHORT_PIC_STATE

DW0 = 0x72200003, length 5 DW, length field = total DW - 2, engine video.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 11:0 | DWord Length | uint | default 3 |
| 0 | 20:16 | SubOpcode B | uint | default 0 |
| 0 | 23:21 | SubOpcode A | uint | default 1 |
| 0 | 26:24 | Media Command Opcode | uint | default 2 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 7:0 | Picture Width | uint |  |
| 1 | 23:16 | Picture Height | uint |  |
| 2 | 1:0 | Picture Structure | uint |  |
| 2 | 3 | Second Field | bool |  |
| 2 | 4 | Intra Picture | bool |  |
| 2 | 5 | Backward Prediction Present | bool |  |
| 2 | 11 | VC1 Profile | uint | 0=Simple/Main Profile, 1=Advanced Profile |
| 2 | 15 | DMV Surface Valid | bool |  |
| 2 | 19:16 | MV Mode | uint |  |
| 2 | 23 | Interpolation Rounder Control | bool |  |
| 2 | 31:24 | Bitplane Buffer Pitch | uint |  |
| 3 | 0 | variable-sized transform coding | bool |  |
| 3 | 2:1 | DQUANT | uint |  |
| 3 | 3 | EXTENDED_MV Present | bool |  |
| 3 | 4 | Fast UV Motion Compensation | uint | 0=No Rounding, 1=Quarter-Pel offsets to Half/Full pel positions |
| 3 | 5 | Loop Filter Enable | bool |  |
| 3 | 6 | REFDIST_FLAG | bool |  |
| 3 | 7 | PANSCAN Present | bool |  |
| 3 | 10:8 | MAXBFRAMES | uint |  |
| 3 | 11 | RANGERED Present | bool |  |
| 3 | 12 | SYNCMARKER Present | bool |  |
| 3 | 13 | MULTIRES Present | bool |  |
| 3 | 15:14 | QUANTIZER | uint |  |
| 3 | 20:16 | P-Pic Ref Distance | uint |  |
| 3 | 23:22 | Progressive Pic Type | uint |  |
| 3 | 28 | Range Reduction Enable | uint |  |
| 3 | 29 | Range Reduction Scale | uint |  |
| 3 | 30 | Overlap Smoothing Enable | bool |  |
| 4 | 0 | EXTENDED_DMV Present | bool |  |
| 4 | 1 | PSF | bool |  |
| 4 | 2 | REFPIC | bool |  |
| 4 | 3 | FINTERFLAG | bool |  |
| 4 | 4 | TFCNTRFLAG | bool |  |
| 4 | 5 | INTERLACE | bool |  |
| 4 | 6 | PULLDOWN | bool |  |
| 4 | 7 | POSTPROC | bool |  |
| 4 | 8 | 4-MV Allowed | bool |  |
| 4 | 28:24 | BFraction Enumeration | uint |  |

### MFD_VP8_BSD_OBJECT

DW0 = 0x74280014, length 22 DW, length field = total DW - 2, engine video.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 11:0 | DWord Length | uint | default 20 |
| 0 | 20:16 | SubOpcode B | uint | default 8 |
| 0 | 23:21 | SubOpcode A | uint | default 1 |
| 0 | 26:24 | Media Command OpCode | uint | default 4 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 2:0 | Partition0 First MB Bit Offset from Frame Header | uint |  |
| 1 | 5:4 | Coded Num of Coeff Token Partitions | uint |  |
| 1 | 15:8 | Partition0 CPBAC Entropy Range | uint |  |
| 1 | 20:16 | Partition0 CPBAC Entropy Count | uint |  |
| 2 | 31:24 | Partition0 CPBAC Entropy Value | uint |  |
| 3 | 23:0 | Indirect Partition0 Data Length | uint |  |
| 4 | 31:0 | Indirect Partition0 Data Start Offset | uint |  |
| 5 | 23:0 | Indirect Partition1 Data Length | uint |  |
| 6 | 31:0 | Indirect Partition1 Data Start Offset | uint |  |
| 7 | 23:0 | Indirect Partition2 Data Length | uint |  |
| 8 | 31:0 | Indirect Partition2 Data Start Offset | uint |  |
| 9 | 23:0 | Indirect Partition3 Data Length | uint |  |
| 10 | 31:0 | Indirect Partition3 Data Start Offset | uint |  |
| 11 | 23:0 | Indirect Partition4 Data Length | uint |  |
| 12 | 31:0 | Indirect Partition4 Data Start Offset | uint |  |
| 13 | 23:0 | Indirect Partition5 Data Length | uint |  |
| 14 | 31:0 | Indirect Partition5 Data Start Offset | uint |  |
| 15 | 23:0 | Indirect Partition6 Data Length | uint |  |
| 16 | 31:0 | Indirect Partition6 Data Start Offset | uint |  |
| 17 | 23:0 | Indirect Partition7 Data Length | uint |  |
| 18 | 31:0 | Indirect Partition7 Data Start Offset | uint |  |
| 19 | 23:0 | Indirect Partition8 Data Length | uint |  |
| 20 | 31:0 | Indirect Partition8 Data Start Offset | uint |  |
| 21 | 8 | MB Header Error Handling | uint |  |
| 21 | 10 | Entropy Error Handling | uint |  |
| 21 | 12 | MPR Error (MV out of range) Handling | uint |  |
| 21 | 14 | BSD Premature Complete Error Handling | uint |  |
| 21 | 17:16 | Concealment Picture ID | uint |  |
| 21 | 31 | Concealment Method | uint | 0=Intra 16x16 Prediction, 1=Inter P Copy |

### MFX_AVC_DIRECTMODE_STATE

DW0 = 0x71020045, length 71 DW, length field = total DW - 2, engine video.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 11:0 | DWord Length | uint | default 69 |
| 0 | 20:16 | SubOpcode B | uint | default 2 |
| 0 | 23:21 | SubOpcode A | uint | default 0 |
| 0 | 26:24 | Media Command Opcode | uint | default 1 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1+ | | *array of 16 elements, 64 bits each, from DW 1; rows marked `[]` are relative to one element* | | |
| [] 0-1 | 63:0 | Direct MV Buffer - Address | address |  |
| 33 | 31:0 | Direct MV Buffer - Attributes | MEMORYADDRESSATTRIBUTES |  |
| 34-35 | 63:0 | Direct MV Buffer (Write) - Address | address |  |
| 36 | 31:0 | Direct MV Buffer (Write) - Attributes | MEMORYADDRESSATTRIBUTES |  |
| 37+ | | *array of 34 elements, 32 bits each, from DW 37; rows marked `[]` are relative to one element* | | |
| [] 0 | 31:0 | POC List | uint |  |

### MFX_AVC_IMG_STATE

DW0 = 0x7100000c, length 14 DW, length field = total DW - 2, engine video.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 11:0 | DWord Length | uint | default 12 |
| 0 | 20:16 | SubOpcode B | uint | default 0 |
| 0 | 23:21 | SubOpcode A | uint | default 0 |
| 0 | 26:24 | Media Command Opcode | uint | default 1 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 15:0 | Frame Size | uint |  |
| 2 | 7:0 | Frame Width | uint |  |
| 2 | 23:16 | Frame Height | uint |  |
| 3 | 9:8 | Image Structure | uint | 0=Frame Picture, 1=Top Field Picture, 3=Bottom Field Picture, 2=Invalid, not allowed. |
| 3 | 11:10 | Weighted BiPrediction IDC | uint | 0=DEFAULT, 1=EXPLICIT, 2=IMPLICIT |
| 3 | 12 | Weighted Prediction Enable | bool |  |
| 3 | 20:16 | First Chroma QP Offset | int |  |
| 3 | 28:24 | Second Chroma QP Offset | int |  |
| 4 | 0 | Field Picture | bool |  |
| 4 | 1 | MBAFF Mode | bool |  |
| 4 | 2 | Frame MB Only | bool |  |
| 4 | 3 | 8x8 IDCT Transform Mode | bool |  |
| 4 | 4 | Direct 8x8 Inference | bool |  |
| 4 | 5 | Constrained Intra Prediction | bool |  |
| 4 | 6 | Non-Reference Picture | bool |  |
| 4 | 7 | Entropy Coding Sync Enable | bool |  |
| 4 | 8 | MB MV Format | uint | 0=IGNORE, 1=FOLLOW |
| 4 | 11:10 | Chroma Format IDC | uint | 0=Monochrome picture, 1=4:2:0 picture, 2=4:2:2 picture (not supported), 3=4:4:4 picture (not supported) |
| 4 | 12 | MV Unpacked Enable | bool |  |
| 4 | 14 | Load Bitstream Pointer Per Slice | bool |  |
| 4 | 15 | MB Status Read | bool |  |
| 4 | 31:16 | Minimum Frame Size | uint |  |
| 5 | 0 | Intra MB Max Bit Control | bool |  |
| 5 | 1 | Inter MB Max Bit Control | bool |  |
| 5 | 2 | Frame Bitrate Max Report | bool |  |
| 5 | 3 | Frame Bitrate Min Report | bool |  |
| 5 | 7 | Force IPCM Control | bool |  |
| 5 | 9 | MB Level Rate Control | bool |  |
| 5 | 11:10 | Minimum Frame Size Units | uint | 0=Compatibility mode, 1=16 bytes, 2=4Kb, 3=16Kb |
| 5 | 16 | Non First Pass | uint |  |
| 5 | 27 | Trellis Quantization Chroma Disable | bool |  |
| 5 | 30:28 | Trellis Quantization Rounding | uint |  |
| 5 | 31 | Trellis Quantization Enable | bool |  |
| 6 | 11:0 | Intra MB Conformance Max Size | uint |  |
| 6 | 27:16 | Inter MB Conformance Max Size | uint |  |
| 8 | 7:0 | Slice Delta QP Max[0] | int |  |
| 8 | 15:8 | Slice Delta QP Max[1] | int |  |
| 8 | 23:16 | Slice Delta QP Max[2] | uint |  |
| 8 | 31:24 | Slice Delta QP Max[3] | int |  |
| 9 | 7:0 | Slice Delta QP Min[0] | int |  |
| 9 | 15:8 | Slice Delta QP Min[1] | int |  |
| 9 | 23:16 | Slice Delta QP Min[2] | int |  |
| 9 | 31:24 | Slice Delta QP Min[3] | int |  |
| 10 | 13:0 | Frame Bitrate Min | uint |  |
| 10 | 14 | Frame Bitrate Min Unit Mode | uint | 0=Compatibility mode, 1=New mode |
| 10 | 15 | Frame Bitrate Min Unit | uint |  |
| 10 | 29:16 | Frame Bitrate Max | uint |  |
| 10 | 30 | Frame Bitrate Max Unit Mode | uint | 0=Compatibility mode, 1=New mode |
| 10 | 31 | Frame Bitrate Max Unit | uint |  |
| 11 | 14:0 | Frame Bitrate Min Delta | uint |  |
| 11 | 30:16 | Frame Bitrate Max Delta | uint |  |
| 11 | 31 | Slice Stats Stream-Out Enable | bool |  |
| 13 | 7:0 | Initial QP Value | int |  |
| 13 | 13:8 | Number of Active Reference Pictures from L0 | uint |  |
| 13 | 21:16 | Number of Active Reference Pictures from L1 | uint |  |
| 13 | 28:24 | Number of Reference Frames | uint |  |
| 13 | 29 | Current Picture Has Performed MMCO5 | bool |  |
| 14 | 0 | Pic Order Present | bool |  |
| 14 | 1 | Delta Pic Order Always Zero | bool |  |
| 14 | 3:2 | Pic Order Count Type | uint |  |
| 14 | 10:8 | Slice Group Map Type | uint |  |
| 14 | 11 | Redundant Pic Count Present | bool |  |
| 14 | 14:12 | Number of Slice Groups | uint |  |
| 14 | 15 | Deblocking Filter Control Present | bool |  |
| 14 | 23:16 | Log2 Max Frame Number | uint |  |
| 14 | 31:24 | Log2 Max Pic Order Count LSB | uint |  |
| 15 | 15:0 | Slice Group Change Rate | uint |  |
| 15 | 31:16 | Current Picture Frame Number | uint |  |
| 16 | 9:0 | Current Frame View ID | uint |  |
| 16 | 15:12 | Max View IDXL0 | uint |  |
| 16 | 21:18 | Max View IDXL1 | uint |  |
| 16 | 31 | Inter View Order Disable | bool |  |

### MFX_AVC_REF_IDX_STATE

DW0 = 0x71040008, length 10 DW, length field = total DW - 2, engine video.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 11:0 | DWord Length | uint | default 8 |
| 0 | 20:16 | SubOpcode B | uint | default 4 |
| 0 | 23:21 | SubOpcode A | uint | default 0 |
| 0 | 26:24 | Media Command Opcode | uint | default 1 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 0 | Reference Picture List Select | uint |  |
| 2+ | | *array of 32 elements, 8 bits each, from DW 2; rows marked `[]` are relative to one element* | | |
| [] 0 | 7:0 | Reference List Entry | uint |  |

### MFX_AVC_SLICE_STATE

DW0 = 0x71030008, length 10 DW, length field = total DW - 2, engine video.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 11:0 | DWord Length | uint | default 8 |
| 0 | 20:16 | SubOpcode B | uint | default 3 |
| 0 | 23:21 | SubOpcode A | uint | default 0 |
| 0 | 26:24 | Media Command Opcode | uint | default 1 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 3:0 | Slice Type | uint | 0=P Slice, 1=B Slice, 2=I Slice |
| 2 | 2:0 | Log2 Weight Denominator Luma | uint |  |
| 2 | 10:8 | Log2 Weight Denominator Chroma | uint |  |
| 2 | 21:16 | Number of Reference Pictures in Inter-prediction List 0 | uint |  |
| 2 | 29:24 | Number of Reference Pictures in Inter-prediction List 1 | uint |  |
| 3 | 3:0 | Slice Alpha C0 Offset Div2 | int |  |
| 3 | 11:8 | Slice Beta Offset Div2 | int |  |
| 3 | 21:16 | Slice Quantization Parameter | uint |  |
| 3 | 25:24 | CABAC Init IDC | uint |  |
| 3 | 28:27 | Disable Deblocking Filter Indicator | uint |  |
| 3 | 29 | Direct Prediction Type | uint | 0=Temporal, 1=Spatial |
| 3 | 31:30 | Weighted Prediction Indicator | uint |  |
| 4 | 14:0 | Slice Start MB Number | uint |  |
| 4 | 23:16 | Slice Horizontal Position | uint |  |
| 4 | 31:24 | Slice Vertical Position | uint |  |
| 5 | 7:0 | Next Slice Horizontal Position | uint |  |
| 5 | 23:16 | Next Slice Vertical Position | uint |  |
| 6 | 1:0 | Stream ID | uint |  |
| 6 | 7:4 | Slice ID | uint |  |
| 6 | 12 | CABAC Zero Word Insertion Enable | bool |  |
| 6 | 13 | Emulation Byte Slice Insert Enable | bool |  |
| 6 | 15 | Tail Insertion Present | bool |  |
| 6 | 16 | Slice Data Insertion Present | bool |  |
| 6 | 17 | Header Insertion Present | bool |  |
| 6 | 19 | Last Slice Group | bool |  |
| 6 | 20 | MB Type Skip Conversion Disable | bool |  |
| 6 | 21 | MB Type Direct Conversion Disable | bool |  |
| 6 | 22 | Rate Control Panic Type | uint | 0=QP Panic, 1=CBP Panic |
| 6 | 23 | Rate Control Panic Enable | bool |  |
| 6 | 27:24 | Rate Control Stable Tolerance | uint |  |
| 6 | 29:28 | Rate Control Triggle Mode | uint | 0=Always Rate Control, 1=Gentle Rate Control, 2=Loose Rate Control |
| 6 | 30 | Reset Rate Control Counter | bool |  |
| 6 | 31 | Rate Control Counter Enable | uint |  |
| 7 | 28:0 | Indirect PAK-BSE Data Start Address | offset |  |
| 8 | 3:0 | Grow Init | uint |  |
| 8 | 7:4 | Grow Resistance | uint |  |
| 8 | 11:8 | Shrink Init | uint |  |
| 8 | 15:12 | Shrink Resistance | uint |  |
| 8 | 23:16 | QP Max Positive Modifier Magnitude | uint |  |
| 8 | 31:24 | QP Max Negative Modifier Magnitude | uint |  |
| 9 | 3:0 | Correct 1 | uint |  |
| 9 | 7:4 | Correct 2 | uint |  |
| 9 | 11:8 | Correct 3 | uint |  |
| 9 | 15:12 | Correct 4 | uint |  |
| 9 | 19:16 | Correct 5 | uint |  |
| 9 | 23:20 | Correct 6 | uint |  |
| 9 | 26:24 | Round Intra | uint | 0=+1/16, 1=+2/16, 2=+3/16, 3=+4/16, 4=+5/16, 5=+6/16, 6=+7/16, 7=+8/16 |
| 9 | 27 | Round Intra Enable | bool |  |
| 9 | 30:28 | Round Inter | uint | 0=+1/16, 1=+2/16, 2=+3/16, 3=+4/16, 4=+5/16, 5=+6/16, 6=+7/16, 7=+8/16 |
| 9 | 31 | Round Inter Enable | bool |  |
| 10 | 3:0 | CV0 | uint |  |
| 10 | 7:4 | CV1 | uint |  |
| 10 | 11:8 | CV2 | uint |  |
| 10 | 15:12 | CV3 | uint |  |
| 10 | 19:16 | CV4 | uint |  |
| 10 | 23:20 | CV5 | uint |  |
| 10 | 27:24 | CV6 | uint |  |
| 10 | 31:28 | CV7 | uint |  |

### MFX_AVC_WEIGHTOFFSET_STATE

DW0 = 0x71050060, length 98 DW, length field = total DW - 2, engine video.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 11:0 | DWord Length | uint | default 96 |
| 0 | 20:16 | SubOpcode B | uint | default 5 |
| 0 | 23:21 | SubOpcode A | uint | default 0 |
| 0 | 26:24 | Media Command Opcode | uint | default 1 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 0 | Weight and Offset Select | uint | 0=L0 table, 1=L1 table |
| 2+ | | *array of 96 elements, 32 bits each, from DW 2; rows marked `[]` are relative to one element* | | |
| [] 0 | 31:0 | Weight Offset | uint |  |

### MFX_BSP_BUF_BASE_ADDR_STATE

DW0 = 0x70040008, length 10 DW, length field = total DW - 2, engine video.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 11:0 | DWord Length | uint | default 8 |
| 0 | 20:16 | SubOpcode B | uint | default 4 |
| 0 | 23:21 | SubOpcode A | uint | default 0 |
| 0 | 26:24 | Media Command Opcode | uint | default 0 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1-2 | 47:6 | BSD/MPC Row Store Scratch Buffer - Address | address |  |
| 3 | 1:0 | BSD/MPC Row Store Scratch Buffer - Age for QUADLRU | uint |  |
| 3 | 4:3 | BSD/MPC Row Store Scratch Buffer - Target Cache | uint | 0=eLLC Only, 1=LLC Only, 2=LLC/eLLC, 3=L3, LLC, eLLC |
| 3 | 6:5 | BSD/MPC Row Store Scratch Buffer - Cacheability Control | uint | 0=Use Cacheability Controls From Page Table / UC with Fence, 1=Uncacheable, 2=Writethrough, 3=Writeback |
| 3 | 8:7 | BSD/MPC Row Store Scratch Buffer - Arbitration Priority Control | uint | 0=Highest priority, 1=Second highest priority, 2=Third highest priority, 3=Lowest priority |
| 4-5 | 47:6 | MPR Row Store Scratch Buffer - Address | address |  |
| 6 | 1:0 | MPR Row Store Scratch Buffer - Age for QUADLRU | uint |  |
| 6 | 4:3 | MPR Row Store Scratch Buffer - Target Cache | uint | 0=eLLC Only, 1=LLC Only, 2=LLC/eLLC, 3=L3, LLC, eLLC |
| 6 | 6:5 | MPR Row Store Scratch Buffer - Cacheability Control | uint | 0=Use Cacheability Controls From Page Table / UC with Fence, 1=Uncacheable, 2=Writethrough, 3=Writeback |
| 6 | 8:7 | MPR Row Store Scratch Buffer - Arbitration Priority Control | uint | 0=Highest priority, 1=Second highest priority, 2=Third highest priority, 3=Lowest priority |
| 7-8 | 47:6 | Bitplane Read Buffer - Address | uint |  |
| 9 | 1:0 | Bitplane Read Buffer - Age for QUADLRU | uint |  |
| 9 | 4:3 | Bitplane Read Buffer - Target Cache | uint | 0=eLLC Only, 1=LLC Only, 2=LLC/eLLC, 3=L3, LLC, eLLC |
| 9 | 6:5 | Bitplane Read Buffer - Cacheability Control | uint | 0=Use Cacheability Controls From Page Table / UC with Fence (if coherent cycle), 1=Uncacheable, 2=Writethrough, 3=Writeback |
| 9 | 8:7 | Bitplane Read Buffer - Arbitration Priority Control | uint | 0=Highest priority, 1=Second highest priority, 2=Third highest priority, 3=Lowest priority |

### MFX_DBK_OBJECT

DW0 = 0x7009000b, length 13 DW, length field = total DW - 2, engine video.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 11:0 | DWord Length | uint | default 11 |
| 0 | 20:16 | SubOpcode B | uint | default 9 |
| 0 | 23:21 | SubOpcode A | uint | default 0 |
| 0 | 26:24 | Media Command Opcode | uint | default 0 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1-2 | 47:6 | Pre Deblocking Source - Address | address |  |
| 3 | 1:0 | Pre Deblocking Source - Age for QUADLRU | uint |  |
| 3 | 4:3 | Pre Deblocking Source - Target Cache | uint | 0=eLLC Only, 1=LLC Only, 2=LLC/eLLC, 3=L3, LLC, eLLC |
| 3 | 6:5 | Pre Deblocking Source - Cacheability Control | uint | 0=Use Cacheability Controls From Page Table / UC with Fence, 1=Uncacheable, 2=Writethrough, 3=Writeback |
| 3 | 8:7 | Pre Deblocking Source - Arbitration Priority Control | uint | 0=Highest priority, 1=Second highest priority, 2=Third highest priority, 3=Lowest priority |
| 4-5 | 47:6 | Deblocking Control - Address | address |  |
| 6 | 1:0 | Deblocking Control - Age for QUADLRU | uint |  |
| 6 | 4:3 | Deblocking Control - Target Cache | uint | 0=eLLC Only, 1=LLC Only, 2=LLC/eLLC, 3=L3, LLC, eLLC |
| 6 | 6:5 | Deblocking Control - Cacheability Control | uint | 0=Use Cacheability Controls From Page Table / UC with Fence, 1=Uncacheable, 2=Writethrough, 3=Writeback |
| 6 | 8:7 | Deblocking Control - Arbitration Priority Control | uint | 0=Highest priority, 1=Second highest priority, 2=Third highest priority, 3=Lowest priority |
| 7-8 | 47:6 | Deblocking Destination - Address | address |  |
| 9 | 1:0 | Deblocking Destination - Age for QUADLRU | uint |  |
| 9 | 4:3 | Deblocking Destination - Target Cache | uint | 0=eLLC Only, 1=LLC Only, 2=LLC/eLLC, 3=L3, LLC, eLLC |
| 9 | 6:5 | Deblocking Destination - Cacheability Control | uint | 0=Use Cacheability Controls From Page Table / UC with Fence, 1=Uncacheable, 2=Writethrough, 3=Writeback |
| 9 | 8:7 | Deblocking Destination - Arbitration Priority Control | uint | 0=Highest priority, 1=Second highest priority, 2=Third highest priority, 3=Lowest priority |
| 10-11 | 47:6 | Deblock Row Store - Address | address |  |
| 12 | 1:0 | Deblock Row Store - Age for QUADLRU | uint |  |
| 12 | 4:3 | Deblock Row Store - Target Cache | uint | 0=eLLC Only, 1=LLC Only, 2=LLC/eLLC, 3=L3, LLC, eLLC |
| 12 | 6:5 | Deblock Row Store - Cacheability Control | uint | 0=Use Cacheability Controls From Page Table / UC with Fence, 1=Uncacheable, 2=Writethrough, 3=Writeback |
| 12 | 8:7 | Deblock Row Store - Arbitration Priority Control | uint | 0=Highest priority, 1=Second highest priority, 2=Third highest priority, 3=Lowest priority |

### MFX_FQM_STATE

DW0 = 0x70080020, length 34 DW, length field = total DW - 2, engine video.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 11:0 | DWord Length | uint | default 32 |
| 0 | 20:16 | SubOpcode B | uint | default 8 |
| 0 | 23:21 | SubOpcode A | uint | default 0 |
| 0 | 26:24 | Media Command Opcode | uint | default 0 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 1:0 | AVC | uint | 0=AVC_4x4_Intra_MATRIX, 1=AVC_4x4_Inter_MATRIX, 2=AVC_8x8_Intra_MATRIX, 3=AVC_8x8_Inter_MATRIX |
| 1 | 1:0 | MPEG2 | uint | 0=MPEG_INTRA_QUANTIZER_MATRIX, 1=MPEG_NON_INTRA_QUANTIZER_MATRIX |
| 2-33 | 1023:0 | Forward Quantizer Matrix | uint |  |

### MFX_IND_OBJ_BASE_ADDR_STATE

DW0 = 0x70030018, length 26 DW, length field = total DW - 2, engine video.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 11:0 | DWord Length | uint | default 24 |
| 0 | 20:16 | SubOpcode B | uint | default 3 |
| 0 | 23:21 | SubOpcode A | uint | default 0 |
| 0 | 26:24 | Media Command Opcode | uint | default 0 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1-2 | 63:0 | MFX Indirect Bitstream Object - Address | address |  |
| 3 | 31:0 | MFX Indirect Bitstream Object - Attributes | MEMORYADDRESSATTRIBUTES |  |
| 4-5 | 63:0 | MFX Indirect Bitstream Object - Upper Bound | address |  |
| 6-7 | 63:0 | MFX Indirect MV Object - Address | address |  |
| 8 | 31:0 | MFX Indirect MV Object - Attributes | MEMORYADDRESSATTRIBUTES |  |
| 9-10 | 63:0 | MFX Indirect MV Object - Upper Bound | address |  |
| 11-12 | 63:0 | MFD Indirect IT-COEFF Object - Address | address |  |
| 13 | 31:0 | MFD Indirect IT-COEFF Object - Attributes | MEMORYADDRESSATTRIBUTES |  |
| 14-15 | 63:0 | MFD Indirect IT-COEFF Object - Upper Bound | address |  |
| 16-17 | 63:0 | MFD Indirect IT-DBLK Object - Address | address |  |
| 18 | 31:0 | MFD Indirect IT-DBLK Object - Attributes | MEMORYADDRESSATTRIBUTES |  |
| 19-20 | 63:0 | MFD Indirect IT-DBLK Object - Upper Bound | address |  |
| 21-22 | 63:0 | MFC Indirect PAK-BSE Object - Address | address |  |
| 23 | 31:0 | MFC Indirect PAK-BSE Object - Attributes | MEMORYADDRESSATTRIBUTES |  |
| 24-25 | 63:0 | MFC Indirect PAK-BSE Object - Upper Bound | address |  |

### MFX_JPEG_HUFF_TABLE_STATE

DW0 = 0x7702033d, length 831 DW, length field = total DW - 2, engine video.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 11:0 | DWord Length | uint | default 829 |
| 0 | 20:16 | SubOpcode B | uint | default 2 |
| 0 | 23:21 | SubOpcode A | uint | default 0 |
| 0 | 26:24 | Media Command Opcode | uint | default 7 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 0 | Huffman Table ID | uint |  |
| 2+ | | *array of 12 elements, 8 bits each, from DW 2; rows marked `[]` are relative to one element* | | |
| [] 0 | 7:0 | DC_BITS | uint |  |
| 5+ | | *array of 12 elements, 8 bits each, from DW 5; rows marked `[]` are relative to one element* | | |
| [] 0 | 7:0 | DC_HUFFVAL | uint |  |
| 8+ | | *array of 16 elements, 8 bits each, from DW 8; rows marked `[]` are relative to one element* | | |
| [] 0 | 15:0 | AC_BITS | uint |  |
| 12+ | | *array of 160 elements, 8 bits each, from DW 12; rows marked `[]` are relative to one element* | | |
| [] 0 | 7:0 | AC_HUFFVAL | uint |  |
| 52+ | | *array of 2 elements, 8 bits each, from DW 52; rows marked `[]` are relative to one element* | | |
| [] 0 | 7:0 | AC_HUFFVAL2 | uint |  |

### MFX_JPEG_PIC_STATE

DW0 = 0x77000001, length 3 DW, length field = total DW - 2, engine video.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 11:0 | DWord Length | uint | default 1 |
| 0 | 20:16 | SubOpcode B | uint | default 0 |
| 0 | 23:21 | SubOpcode A | uint | default 0 |
| 0 | 26:24 | Media Command Opcode | uint | default 7 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 2:0 | Input Format YUV | uint |  |
| 1 | 5:4 | Rotation | uint |  |
| 1 | 11:8 | Output Format YUV | uint |  |
| 1 | 16 | Average Down Sampling | uint |  |
| 1 | 17 | Vertical Down-Sampling Enable | bool |  |
| 1 | 18 | Horizontal Down-Sampling Enable | bool |  |
| 1 | 20 | Vertical Up-Sampling Enable | bool |  |
| 2 | 12:0 | Frame Width In Blocks | uint |  |
| 2 | 28:16 | Frame Height In Blocks | uint |  |

### MFX_MPEG2_PIC_STATE

DW0 = 0x73000000, length 2 DW, length field = total DW - 2, engine video.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 11:0 | DWord Length | uint | default 0 |
| 0 | 20:16 | SubOpcode B | uint | default 0 |
| 0 | 23:21 | SubOpcode A | uint | default 0 |
| 0 | 26:24 | Media Command Opcode | uint | default 3 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 6 | Scan Order | uint | 0=MPEG_ZIGZAG_SCAN, 1=MPEG_ALTERNATE_VERTICAL_SCAN |
| 1 | 7 | Intra VLC Format | uint |  |
| 1 | 8 | Quantizer Scale Type | uint | 0=MPEG_QSCALE_LINEAR, 1=MPEG_QSCALE_NONLINEAR |
| 1 | 9 | Concealment MV | bool |  |
| 1 | 10 | Frame Prediction Frame DCT | uint |  |
| 1 | 11 | Top Field First | bool |  |
| 1 | 13:12 | Picture Structure | uint | 1=MPEG_TOP_FIELD, 2=MPEG_BOTTOM_FIELD, 3=MPEG_FRAME |
| 1 | 15:14 | Intra DC Precision | uint |  |
| 1 | 19:16 | F_code[0][0] | uint |  |
| 1 | 23:20 | F_code[0][1] | uint |  |
| 1 | 27:24 | F_code[1][0] | uint |  |
| 1 | 31:28 | F_code[1][1] | uint |  |
| 2 | 0 | Disable Mismatch | bool |  |
| 2 | 1 | Mismatch Control Disable | bool |  |
| 2 | 10:9 | Picture Coding Type | uint | 1=MPEG_I_PICTURE, 2=MPEG_P_PICTURE, 3=MPEG_B_PICTURE |
| 2 | 14 | Load Bitstream Pointer Per Slice | bool |  |
| 2 | 24 | P/B Slice Predicted MV Override | uint | 0=Predicted, 1=ZERO |
| 2 | 26:25 | P/B Slice Predicted Bi-direction MV Type Override | uint | prefix MPEG2_MVTO; 0=BID, 1=RESERVED, 2=FWD, 3=BWD |
| 2 | 29:28 | P/B Slice Concealment Mode | uint | prefix MPEG2_CM; 0=INTER, 1=LEFT, 2=ZERO, 3=INTRA |
| 2 | 31 | I Slice Concealment Mode | uint | prefix MPEG2_CM; 0=Intra Concealment, 1=Inter Concealment |
| 3 | 7:0 | Frame Width In MBs | uint |  |
| 3 | 23:16 | Frame Height In MBs | uint |  |
| 3 | 31 | Slice Concealment Disable | bool |  |
| 4 | 2:1 | Round Intra DC | uint |  |
| 4 | 6:4 | Round Inter DC | uint |  |
| 4 | 10:8 | Round Intra AC | uint |  |
| 4 | 14:12 | Round Inter AC, | uint |  |
| 4 | 31:16 | Minimum Frame Size | uint |  |
| 5 | 0 | Intra MB Max Bit Control | uint |  |
| 5 | 1 | Inter MB Max Bit Control | uint |  |
| 5 | 2 | Frame Bitrate Max Report | uint |  |
| 5 | 3 | Frame Bitrate Min Report | uint |  |
| 5 | 9 | MBRateControlMask | uint |  |
| 5 | 11:10 | Minimum Frame Size Units | uint | 0=Compatibility mode, 1=16 bytes, 2=4Kb, 3=16Kb |
| 5 | 12 | Inter MB Force CBP to Zero Control | uint |  |
| 5 | 16 | Frame Size Control | uint |  |
| 6 | 11:0 | Intra MB Conformance Max Size | uint |  |
| 6 | 27:16 | Inter MB Conformance Max Size | uint |  |
| 8 | 7:0 | Slice Delta QP Max[0] | int |  |
| 8 | 15:8 | Slice Delta QP Max[1] | int |  |
| 8 | 23:16 | Slice Delta QP Max[2] | int |  |
| 8 | 31:24 | Slice Delta QP Max[3] | int |  |
| 9 | 7:0 | Slice Delta QP Min[0] | int |  |
| 9 | 15:8 | Slice Delta QP Min[1] | int |  |
| 9 | 23:16 | Slice Delta QP Min[2] | int |  |
| 9 | 31:24 | Slice Delta QP Min[3] | int |  |
| 10 | 13:0 | Frame Bitrate Min | uint |  |
| 10 | 14 | Frame Bitrate Min Unit Mode | uint | 0=Compatibility mode, 1=New Mode |
| 10 | 15 | Frame Bitrate Min Unit | uint |  |
| 10 | 29:16 | Frame Bitrate Max | uint |  |
| 10 | 30 | Frame Bitrate Max Unit Mode | uint | 0=Compatibility mode, 1=New mode |
| 10 | 31 | Frame Bitrate Max Unit | uint |  |
| 11 | 14:0 | Frame Bitrate Min Delta | uint |  |
| 11 | 30:16 | Frame Bitrate Max Delta | uint |  |

### MFX_PAK_INSERT_OBJECT

DW0 = 0x70480000, length variable DW, length field = total DW - 2, engine video.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 11:0 | DWord Length | uint | default 0 |
| 0 | 20:16 | SubOpcode B | uint | default 8 |
| 0 | 23:21 | SubOpcode A | uint | default 2 |
| 0 | 26:24 | Media Command Opcode | uint | default 0 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 0 | Bitstream Start Reset | bool |  |
| 1 | 1 | End of Slice | bool |  |
| 1 | 2 | Last Header | bool |  |
| 1 | 3 | Emulation Byte Bits Insert Enable | bool |  |
| 1 | 7:4 | Skip Emulation Byte Count | uint |  |
| 1 | 13:8 | Data Bits In Last DW | uint |  |
| 1 | 14 | Slice Header Indicator | uint | 1=SLICE_HEADER, 0=LEGACY |
| 1 | 15 | Header Length Excluded From Size | uint | 1=NO_ACCUMULATION, 0=ACCUMULATE |
| 1 | 17:16 | Data Byte Offset | uint |  |
| 2+ | | *array of n elements, 32 bits each, from DW 2; rows marked `[]` are relative to one element* | | |
| [] 0 | 31:0 | Insert Data PayLoad | uint |  |

### MFX_PIPE_BUF_ADDR_STATE

DW0 = 0x7002003b, length 61 DW, length field = total DW - 2, engine video.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 11:0 | DWord Length | uint | default 59 |
| 0 | 20:16 | SubOpcode B | uint | default 2 |
| 0 | 23:21 | SubOpcode A | uint | default 0 |
| 0 | 26:24 | Media Command Opcode | uint | default 0 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1-2 | 47:6 | Pre Deblocking Destination - Address | address |  |
| 3 | 6:0 | Pre Deblocking Destination - MOCS | uint | must be non-zero |
| 3 | 8:7 | Pre Deblocking Destination - Arbitration Priority Control | uint | 0=Highest priority, 1=Second highest priority, 2=Third highest priority, 3=Lowest priority |
| 4-5 | 47:6 | Post Deblocking Destination - Address | address |  |
| 6 | 6:0 | Post Deblocking Destination - MOCS | uint | must be non-zero |
| 6 | 8:7 | Post Deblocking Destination - Arbitration Priority Control | uint | 0=Highest priority, 1=Second highest priority, 2=Third highest priority, 3=Lowest priority |
| 7-8 | 47:6 | Original Uncompressed Picture Source - Address | address |  |
| 9 | 6:0 | Original Uncompressed Picture Source - MOCS | uint | must be non-zero |
| 9 | 8:7 | Original Uncompressed Picture Source - Arbitration Priority Control | uint | 0=Highest priority, 1=Second highest priority, 2=Third highest priority, 3=Lowest priority |
| 10-11 | 47:6 | Stream-Out Data Destination - Address | address |  |
| 12 | 6:0 | Stream-Out Data Destination - MOCS | uint | must be non-zero |
| 12 | 8:7 | Stream-Out Data Destination - Arbitration Priority Control | uint | 0=Highest priority, 1=Second highest priority, 2=Third highest priority, 3=Lowest priority |
| 13-14 | 47:6 | Intra Row Store Scratch Buffer - Address High | address |  |
| 15 | 6:0 | Intra Row Store Scratch Buffer - MOCS | uint | must be non-zero |
| 15 | 8:7 | Intra Row Store Scratch Buffer - Arbitration Priority Control | uint | 0=Highest priority, 1=Second highest priority, 2=Third highest priority, 3=Lowest priority |
| 16-17 | 47:6 | Deblocking Filter Row Store Scratch - Address High | address |  |
| 18 | 6:0 | Deblocking Filter Row Store Scratch - MOCS | uint | must be non-zero |
| 18 | 8:7 | Deblocking Filter Row Store Scratch - Arbitration Priority Control | uint | 0=Highest priority, 1=Second highest priority, 2=Third highest priority, 3=Lowest priority |
| 19+ | | *array of 16 elements, 64 bits each, from DW 19; rows marked `[]` are relative to one element* | | |
| [] 0-1 | 63:0 | Reference Picture - Address | address |  |
| 51 | 6:0 | Reference Picture - MOCS | uint | must be non-zero |
| 51 | 8:7 | Reference Picture - Arbitration Priority Control | uint | 0=Highest priority, 1=Second highest priority, 2=Third highest priority, 3=Lowest priority |
| 52-53 | 47:6 | MB Status Buffer - Address | address |  |
| 54 | 6:0 | MB Status Buffer - MOCS | uint | must be non-zero |
| 54 | 8:7 | MB Status Buffer - Arbitration Priority Control | uint | 0=Highest priority, 1=Second highest priority, 2=Third highest priority, 3=Lowest priority |
| 55-56 | 47:6 | MB ILDB Stream-Out Buffer - Address | address |  |
| 57 | 6:0 | MB ILDB Stream-Out Buffer - MOCS | uint | must be non-zero |
| 57 | 8:7 | MB ILDB Stream-Out Buffer - Arbitration Priority Control | uint | 0=Highest priority, 1=Second highest priority, 2=Third highest priority, 3=Lowest priority |
| 58-59 | 47:6 | Second MB ILDB Stream-Out Buffer - Address High | address |  |
| 60 | 6:0 | Second MB ILDB Stream-Out Buffer - MOCS | uint | must be non-zero |
| 60 | 8:7 | Second MB ILDB Stream-Out Buffer - Arbitration Priority Control | uint | 0=Highest priority, 1=Second highest priority, 2=Third highest priority, 3=Lowest priority |

### MFX_PIPE_MODE_SELECT

DW0 = 0x70000003, length 5 DW, length field = total DW - 2, engine video.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 11:0 | DWord Length | uint | default 3 |
| 0 | 20:16 | SubOpcode B | uint | default 0 |
| 0 | 23:21 | SubOpcode A | uint | default 0 |
| 0 | 26:24 | Media Command Opcode | uint | default 0 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 3:0 | Standard Select | uint | prefix SS; 0=MPEG2, 1=VC1, 2=AVC, 3=JPEG, 5=VP8, 15=UVLD |
| 1 | 4 | Codec Select | uint | 0=Decode, 1=Encode |
| 1 | 5 | Stitch Mode | bool |  |
| 1 | 8 | Pre Deblocking Output Enable | bool |  |
| 1 | 9 | Post Deblocking Output Enable | bool |  |
| 1 | 10 | Stream-Out Enable | bool |  |
| 1 | 11 | Pic Error/Status Report Enable | bool |  |
| 1 | 12 | Deblocker Stream-Out Enable | bool |  |
| 1 | 16:15 | Decoder Mode Select | uint | 0=VLD Mode, 1=IT Mode, 2=Deblocker Mode, 3=Interlayer Mode |
| 1 | 17 | Decoder Short Format Mode | uint | 0=Short Format Driver Interface, 1=Long Format Driver Interface |
| 1 | 18 | Extended Stream-Out Enable | bool |  |
| 3 | 31:0 | Pic Status/Error Report ID | uint |  |

### MFX_QM_STATE

DW0 = 0x70070020, length 34 DW, length field = total DW - 2, engine video.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 11:0 | DWord Length | uint | default 32 |
| 0 | 20:16 | SubOpcode B | uint | default 7 |
| 0 | 23:21 | SubOpcode A | uint | default 0 |
| 0 | 26:24 | Media Command Opcode | uint | default 0 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 1:0 | AVC | uint | 0=AVC_4x4_Intra_MATRIX, 1=AVC_4x4_Inter_MATRIX, 2=AVC_8x8_Intra_MATRIX, 3=AVC_8x8_Inter_MATRIX |
| 1 | 1:0 | MPEG2 | uint | 0=MPEG_INTRA_QUANTIZER_MATRIX, 1=MPEG_NON_INTRA_QUANTIZER_MATRIX |
| 2+ | | *array of 64 elements, 8 bits each, from DW 2; rows marked `[]` are relative to one element* | | |
| [] 0 | 7:0 | Forward Quantizer Matrix | uint |  |

### MFX_STATE_POINTER

DW0 = 0x70060000, length 2 DW, length field = total DW - 2, engine video.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 11:0 | DWord Length | uint | default 0 |
| 0 | 20:16 | SubOpcode B | uint | default 6 |
| 0 | 23:21 | SubOpcode A | uint | default 0 |
| 0 | 26:24 | Media Command Opcode | uint | default 0 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 1:0 | State Pointer Index | uint |  |
| 1 | 31:5 | State Pointer | uint |  |

### MFX_STITCH_OBJECT

DW0 = 0x704a0000, length variable DW, length field = total DW - 2, engine video.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 11:0 | DWord Length | uint | default 0 |
| 0 | 20:16 | SubOpcode B | uint | default 10 |
| 0 | 23:21 | SubOpcode A | uint | default 2 |
| 0 | 26:24 | Media Command Opcode | uint | default 0 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 1 | End of Slice | bool |  |
| 1 | 2 | Last Header | bool |  |
| 1 | 13:8 | Source Data Ending Bit Inclusion | uint |  |
| 1 | 17:16 | Source Data Starting Byte Offset | uint |  |
| 2 | 18:0 | Indirect Data Length | uint |  |
| 3 | 31:0 | Indirect Data Start Address | offset |  |
| 4+ | | *array of n elements, 32 bits each, from DW 4; rows marked `[]` are relative to one element* | | |
| [] 0 | 31:0 | Insert Data PayLoad | uint |  |

### MFX_SURFACE_STATE

DW0 = 0x70010004, length 6 DW, length field = total DW - 2, engine video.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 11:0 | DWord Length | uint | default 4 |
| 0 | 20:16 | SubOpcode B | uint | default 1 |
| 0 | 23:21 | SubOpcode A | uint | default 0 |
| 0 | 26:24 | Media Command Opcode | uint | default 0 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 3:0 | Surface ID | uint | 4=Source Input Picture, 5=Reconstructed Scaled Reference Picture |
| 2 | 1:0 | Cr(V)/Cb(U) Pixel Offset V Direction | u0.2 |  |
| 2 | 17:4 | Width | uint |  |
| 2 | 31:18 | Height | uint |  |
| 3 | 0 | Tile Walk | uint | prefix TW; 0=XMAJOR, 1=YMAJOR |
| 3 | 1 | Tiled Surface | bool |  |
| 3 | 2 | Half Pitch for Chroma | bool |  |
| 3 | 19:3 | Surface Pitch | uint |  |
| 3 | 27 | Interleave Chroma | bool |  |
| 3 | 31:28 | Surface Format | uint | 0=YCRCB_NORMAL, 1=YCRCB_SWAPUVY, 2=YCRCB_SWAPUV, 3=YCRCB_SWAPY, 4=PLANAR_420_8, 5=PLANAR_411_8, 6=PLANAR_422_8, 7=STMM_DN_STATISTICS, 8=R10G10B10A2_UNORM, 9=R8G8B8A8_UNORM, 10=R8B8_UNORM (CrCb), 11=R8_UNORM (Cr/Cb), 12=Y8_UNORM |
| 4 | 14:0 | Y Offset for U(Cb) | uint |  |
| 4 | 30:16 | X Offset for U(Cb) | uint |  |
| 5 | 15:0 | Y Offset for V(Cr) | uint |  |
| 5 | 28:16 | X Offset for V(Cr) | uint |  |

### MFX_VC1_DIRECTMODE_STATE

DW0 = 0x72020005, length 7 DW, length field = total DW - 2, engine video.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 11:0 | DWord Length | uint | default 5 |
| 0 | 20:16 | SubOpcode B | uint | default 2 |
| 0 | 23:21 | SubOpcode A | uint | default 0 |
| 0 | 26:24 | Media Command Opcode | uint | default 2 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1-2 | 63:0 | Direct MV Write Buffer - Address | address |  |
| 3 | 31:0 | Direct MV Write Buffer - Attributes | MEMORYADDRESSATTRIBUTES |  |
| 4-5 | 63:0 | Direct MV Read Buffer - Address | address |  |
| 6 | 31:0 | Direct MV Read Buffer - Attributes | MEMORYADDRESSATTRIBUTES |  |

### MFX_VC1_PRED_PIPE_STATE

DW0 = 0x72010004, length 6 DW, length field = total DW - 2, engine video.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 11:0 | DWord Length | uint | default 4 |
| 0 | 20:16 | SubOpcode B | uint | default 1 |
| 0 | 23:21 | SubOpcode A | uint | default 0 |
| 0 | 26:24 | Media Command Opcode | uint | default 2 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 7:4 | Reference Frame Boundary Replication Mode | uint |  |
| 1 | 9:8 | Vin_intensitycomp_Single_BWDen | uint |  |
| 1 | 11:10 | Vin_intensitycomp_Single_FWDen | uint |  |
| 1 | 13:12 | Vin_intensitycomp_Double_BWDen | uint |  |
| 1 | 15:14 | Vin_intensitycomp_Double_FWDen | uint |  |
| 2 | 5:0 | LumScale1 - single - FWD | uint |  |
| 2 | 13:8 | LumScale2 - single - FWD | uint |  |
| 2 | 21:16 | LumShift1 - single - FWD | uint |  |
| 2 | 29:24 | LumShift2 - single - FWD | uint |  |
| 3 | 5:0 | LumScale1 - double - FWD | uint |  |
| 3 | 13:8 | LumScale2 - double - FWD | uint |  |
| 3 | 21:16 | LumShift1 - double - FWD | uint |  |
| 3 | 29:24 | LumShift2 - double - FWD | uint |  |
| 4 | 5:0 | LumScale1 - single - BWD | uint |  |
| 4 | 13:8 | LumScale2 - single - BWD | uint |  |
| 4 | 21:16 | LumShift1 - single - BWD | uint |  |
| 4 | 29:24 | LumShift2 - single - BWD | uint |  |
| 5 | 5:0 | LumScale1 - double - BWD | uint |  |
| 5 | 13:8 | LumScale2 - double - BWD | uint |  |
| 5 | 21:16 | LumShift1 - double - BWD | uint |  |
| 5 | 29:24 | LumShift2 - double - BWD | uint |  |

### MFX_VP8_PAK_OBJECT

DW0 = 0x74490005, length 7 DW, length field = total DW - 2, engine video.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 11:0 | DWord Length | uint | default 5 |
| 0 | 20:16 | SubOpcode B | uint | default 9 |
| 0 | 23:21 | SubOpcode A | uint | default 2 |
| 0 | 26:24 | Media Command Opcode | uint | default 4 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 9:0 | Indirect PAK-MV Data Length | uint |  |
| 2 | 28:0 | Indirect PAK-MV Data Start Address Offset | offset |  |
| 3-6 | 127:0 | Inline Data | uint |  |

### MFX_VP8_PIC_STATE

DW0 = 0x74000000, length 2 DW, length field = total DW - 2, engine video.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 11:0 | DWord Length | uint | default 0 |
| 0 | 20:16 | SubOpcode B | uint | default 0 |
| 0 | 23:21 | SubOpcode A | uint | default 0 |
| 0 | 26:24 | Media Command OpCode | uint | default 4 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 7:0 | Frame Width | uint |  |
| 1 | 23:16 | Frame Height | uint |  |
| 2 | 0 | MC Filter Select | uint |  |
| 2 | 1 | Chroma Full Pixel MC Filter Mode | uint |  |
| 2 | 4 | DBLK Filter Type | uint |  |
| 2 | 5 | Key Frame | bool |  |
| 2 | 6 | Segmentation ID Stream-Out Enable | bool |  |
| 2 | 7 | Segmentation ID Stream-In Enable | bool |  |
| 2 | 8 | Segment Enable | bool |  |
| 2 | 9 | Update MB Segment Map | bool |  |
| 2 | 10 | MB NoCoeff Skip | bool |  |
| 2 | 11 | Mode Reference Loop Filter Delta Enable | bool |  |
| 2 | 12 | Golden Ref Picture MV Sign Bias | bool |  |
| 2 | 13 | Alternate Ref Pic MV Sign Bias | bool |  |
| 2 | 18:16 | Deblock Sharpness Level | uint |  |
| 2 | 25:24 | Log2 Num of Partition | uint | 0=1 Token partition, 1=2 Token partition, 2=4 Token partition, 3=8 Token partition |
| 3 | 5:0 | DBLK Filter Level for Segment0 | uint |  |
| 3 | 13:8 | DBLK Filter Level for Segment1 | uint |  |
| 3 | 21:16 | DBLK Filter Level for Segment2 | uint |  |
| 3 | 29:24 | DBLK Filter Level for Segment3 | uint |  |
| 4 | 8:0 | Quantizer Value [0][Y1DC] | uint |  |
| 4 | 24:16 | Quantizer Value [0][Y1AC] | uint |  |
| 5 | 8:0 | Quantizer Value [0][UVDC] | uint |  |
| 5 | 24:16 | Quantizer Value [0][UVAC] | uint |  |
| 6 | 8:0 | Quantizer Value [0][Y2DC] | uint |  |
| 6 | 24:16 | Quantizer Value [0][Y2AC] | uint |  |
| 7 | 8:0 | Quantizer Value [1][Y1DC] | uint |  |
| 7 | 24:16 | Quantizer Value [1][Y1AC] | uint |  |
| 8 | 8:0 | Quantizer Value [1][UVDC] | uint |  |
| 8 | 24:16 | Quantizer Value [1][UVAC] | uint |  |
| 9 | 8:0 | Quantizer Value [1][Y2DC] | uint |  |
| 9 | 24:16 | Quantizer Value [1][Y2AC] | uint |  |
| 10 | 8:0 | Quantizer Value [2][Y1DC] | uint |  |
| 10 | 24:16 | Quantizer Value [2][Y1AC] | uint |  |
| 11 | 8:0 | Quantizer Value [2][UVDC] | uint |  |
| 11 | 24:16 | Quantizer Value [2][UVAC] | uint |  |
| 12 | 8:0 | Quantizer Value [2][Y2DC] | uint |  |
| 12 | 24:16 | Quantizer Value [2][Y2AC] | uint |  |
| 13 | 8:0 | Quantizer Value [3][Y1DC] | uint |  |
| 13 | 24:16 | Quantizer Value [3][Y1AC] | uint |  |
| 14 | 8:0 | Quantizer Value [3][UVDC] | uint |  |
| 14 | 24:16 | Quantizer Value [3][UVAC] | uint |  |
| 15 | 8:0 | Quantizer Value [3][Y2DC] | uint |  |
| 15 | 24:16 | Quantizer Value [3][Y2AC] | uint |  |
| 16-17 | 47:6 | CoeffProbability Stream-In - Address | address |  |
| 18 | 1:0 | CoeffProbability Stream-In - Age for QUADLRU | uint |  |
| 18 | 4:3 | CoeffProbability Stream-In - Target Cache | uint | 0=eLLC Only, 1=LLC Only, 2=LLC/eLLC, 3=L3, LLC, eLLC |
| 18 | 6:5 | CoeffProbability Stream-In - Cacheability Control | uint | 0=Use Cacheability Controls From Page Table / UC with Fence, 1=Uncacheable, 2=Writethrough, 3=Writeback |
| 18 | 8:7 | CoeffProbability Stream-In - Arbitration Priority Control | uint | 0=Highest priority, 1=Second highest priority, 2=Third highest priority, 3=Lowest priority |
| 19 | 7:0 | MBSegmentIDTreeProbs[0] | uint |  |
| 19 | 15:8 | MBSegmentIDTreeProbs[1] | uint |  |
| 19 | 23:16 | MBSegmentIDTreeProbs[2] | uint |  |
| 20 | 7:0 | InterPredFromGRefRefProb | uint |  |
| 20 | 15:8 | InterPredFromLastRefProb | uint |  |
| 20 | 23:16 | IntraMBProb | uint |  |
| 20 | 31:24 | MBNoCoeffSkipFalseProb | uint |  |
| 21 | 7:0 | YModeProb[0] | uint |  |
| 21 | 15:8 | YModeProb[1] | uint |  |
| 21 | 23:16 | YModeProb[2] | uint |  |
| 21 | 31:24 | YModeProb[3] | uint |  |
| 22 | 7:0 | UVModeProb[0] | uint |  |
| 22 | 15:8 | UVModeProb[1] | uint |  |
| 22 | 23:16 | UVModeProb[2] | uint |  |
| 23 | 7:0 | MVUpdateProbs[0][0] | uint |  |
| 23 | 15:8 | MVUpdateProbs[0][1] | uint |  |
| 23 | 23:16 | MVUpdateProbs[0][2] | uint |  |
| 23 | 31:24 | MVUpdateProbs[0][3] | uint |  |
| 24 | 7:0 | MVUpdateProbs[0][4] | uint |  |
| 24 | 15:8 | MVUpdateProbs[0][5] | uint |  |
| 24 | 23:16 | MVUpdateProbs[0][6] | uint |  |
| 24 | 31:24 | MVUpdateProbs[0][7] | uint |  |
| 25 | 7:0 | MVUpdateProbs[0][8] | uint |  |
| 25 | 15:8 | MVUpdateProbs[0][9] | uint |  |
| 25 | 23:16 | MVUpdateProbs[0][10] | uint |  |
| 25 | 31:24 | MVUpdateProbs[0][11] | uint |  |
| 26 | 7:0 | MVUpdateProbs[0][12] | uint |  |
| 26 | 15:8 | MVUpdateProbs[0][13] | uint |  |
| 26 | 23:16 | MVUpdateProbs[0][14] | uint |  |
| 26 | 31:24 | MVUpdateProbs[0][15] | uint |  |
| 27 | 7:0 | MVUpdateProbs[0][16] | uint |  |
| 27 | 15:8 | MVUpdateProbs[0][17] | uint |  |
| 27 | 23:16 | MVUpdateProbs[0][18] | uint |  |
| 28 | 7:0 | MVUpdateProbs[1][0] | uint |  |
| 28 | 15:8 | MVUpdateProbs[1][1] | uint |  |
| 28 | 23:16 | MVUpdateProbs[1][2] | uint |  |
| 28 | 31:24 | MVUpdateProbs[1][3] | uint |  |
| 29 | 7:0 | MVUpdateProbs[1][4] | uint |  |
| 29 | 15:8 | MVUpdateProbs[1][5] | uint |  |
| 29 | 23:16 | MVUpdateProbs[1][6] | uint |  |
| 29 | 31:24 | MVUpdateProbs[1][7] | uint |  |
| 30 | 7:0 | MVUpdateProbs[1][8] | uint |  |
| 30 | 15:8 | MVUpdateProbs[1][9] | uint |  |
| 30 | 23:16 | MVUpdateProbs[1][10] | uint |  |
| 30 | 31:24 | MVUpdateProbs[1][11] | uint |  |
| 31 | 7:0 | MVUpdateProbs[1][12] | uint |  |
| 31 | 15:8 | MVUpdateProbs[1][13] | uint |  |
| 31 | 23:16 | MVUpdateProbs[1][14] | uint |  |
| 31 | 31:24 | MVUpdateProbs[1][15] | uint |  |
| 32 | 7:0 | MVUpdateProbs[1][16] | uint |  |
| 32 | 15:8 | MVUpdateProbs[1][17] | uint |  |
| 32 | 23:16 | MVUpdateProbs[1][18] | uint |  |
| 33 | 6:0 | RefLFDelta0 | int |  |
| 33 | 14:8 | RefLFDelta1 | int |  |
| 33 | 22:16 | RefLFDelta2 | int |  |
| 33 | 30:24 | RefLFDelta3 | int |  |
| 34 | 6:0 | ModeLFDelta0 | int |  |
| 34 | 14:8 | ModeLFDelta1 | int |  |
| 34 | 22:16 | ModeLFDelta2 | int |  |
| 34 | 30:24 | ModeLFDelta3 | int |  |
| 35-36 | 47:0 | Segmentation ID Stream - Address | uint |  |
| 37 | 1:0 | Segmentation ID Stream - Age for QUADLRU | uint |  |
| 37 | 4:3 | Segmentation ID Stream - Target Cache | uint | 0=Use Cacheability Controls From Page Table / UC with Fence, 1=Uncacheable, 2=Writethrough, 3=Writeback |
| 37 | 6:5 | Segmentation ID Stream - Cacheability Control | uint | 0=Use Cacheability Controls From Page Table / UC with Fence, 1=Uncacheable, 2=Writethrough, 3=Writeback |
| 37 | 8:7 | Segmentation ID Stream - Arbitration Priority Control | uint | 0=Highest priority, 1=Second highest priority, 2=Third highest priority, 3=Lowest priority |

### MFX_WAIT

DW0 = 0x68000000, length 1 DW, length field = total DW - 1, engine video.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 5:0 | DWord Length | uint | default 0 |
| 0 | 8 | MFX Sync Control Flag | uint |  |
| 0 | 26:16 | SubOpcode | uint | default 0 |
| 0 | 28:27 | Command Subtype | uint | default 1 |
| 0 | 31:29 | Command Type | uint | default 3 |
