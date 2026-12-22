# Intel Gen6 Sandy Bridge: command reference

Companion to [Gen6SandyBridge.md](Gen6SandyBridge.md). This file is generated; do not edit it by hand.

Source: Mesa `src/intel/genxml/gen60.xml` with the descriptions it imports (`gen50.xml`, `gen45.xml`, `gen40.xml`), Mesa commit
3a97c266. Every instruction a Sandy Bridge command streamer accepts that the description files know is listed: the render (3D and
media-pipeline), MI and video (MFX: `MFX_*`, `MFD_*`, `MFC_*`) commands.

How to read the tables:

- An instruction is a sequence of 32-bit little-endian dwords. "DW" is the dword index (0 is the header), "Bits" the bit range inside
  that dword (31 is the most significant). A range above 31 means the field continues into the following dword(s).
- "Header dword" is dword 0 with every fixed field (command type, opcode, sub-opcode, default length) filled in and every variable
  field zero. The length field in the header holds the total number of dwords minus the "length bias" (2 for almost everything, so a
  6-dword command carries 4).
- Type `address` is a graphics address: the low bits named by the bit range are shared with other fields of the same dword, and the
  address is added to them. Relative to which base (GGTT, PPGTT, one of the STATE_BASE_ADDRESS bases) is explained in the main
  document. Type `offset` is an offset from a base address. `uint`/`int` are plain integers, `bool` one bit, `uNN.MM`/`sNN.MM`
  unsigned/signed fixed point with NN integer and MM fraction bits, `float` IEEE single precision. `mbo` must be one, `mbz` must be
  zero. A type that names a structure or enumeration refers to [Gen6SandyBridge.State.md](Gen6SandyBridge.State.md).
- A "group" row starts a repeated block: the following rows whose DW column starts with `+` are relative to the start of each
  repetition.
- Fields not listed are reserved and written as zero.


## Instruction index

| Instruction | Header dword | Length (dwords) | Engine attribute |
|-------------|--------------|-----------------|------------------|
| MI_NOOP | `0x00000000` | 1 | any |
| MI_USER_INTERRUPT | `0x01000000` | 1 | any |
| MI_WAIT_FOR_EVENT | `0x01800000` | 1 | render\|blitter\|video |
| MI_FLUSH | `0x02000000` | 1 | render |
| MI_ARB_CHECK | `0x02800000` | 1 | any |
| MI_REPORT_HEAD | `0x03800000` | 1 | any |
| MI_ARB_ON_OFF | `0x04000000` | 1 | any |
| MI_BATCH_BUFFER_END | `0x05000000` | 1 | any |
| MI_SUSPEND_FLUSH | `0x05800000` | 1 | any |
| MI_LOAD_SCAN_LINES_EXCL | `0x09800000` | 2 | render |
| MI_SEMAPHORE_MBOX | `0x0b000001` | 3 | any |
| MI_SET_CONTEXT | `0x0c000000` | 2 | render |
| MI_URB_CLEAR | `0x0c800000` | 2 | render |
| MI_STORE_DATA_IMM | `0x10000002` | 4 | any |
| MI_STORE_DATA_INDEX | `0x10800001` | 3 | any |
| MI_LOAD_REGISTER_IMM | `0x11000001` | 3 | any |
| MI_STORE_REGISTER_MEM | `0x12000001` | 3 | any |
| MI_FLUSH_DW | `0x13000002` | 4 | video |
| MI_CLFLUSH | `0x13800000` | variable | render |
| MI_BATCH_BUFFER_START | `0x18800000` | 2 | any |
| MI_CONDITIONAL_BATCH_BUFFER_END | `0x1b000000` | 2 | any |
| MFX_SURFACE_STATE | `0x60020004` | 6 | video |
| STATE_PREFETCH | `0x60030000` | 2 | render |
| STATE_BASE_ADDRESS | `0x61010008` | 10 | render |
| STATE_SIP | `0x61020000` | 2 | render |
| MFX_WAIT | `0x68000000` | 1 | video |
| 3DSTATE_VF_STATISTICS | `0x680b0000` | 1 | render |
| PIPELINE_SELECT | `0x69040000` | 1 | render |
| MFX_PIPE_MODE_SELECT | `0x70000002` | 4 | video |
| MEDIA_VFE_STATE | `0x70000006` | 8 | render |
| MEDIA_CURBE_LOAD | `0x70010002` | 4 | render |
| MEDIA_INTERFACE_DESCRIPTOR_LOAD | `0x70020002` | 4 | render |
| MFX_PIPE_BUF_ADDR_STATE | `0x70020016` | 24 | video |
| MEDIA_GATEWAY_STATE | `0x70030000` | 2 | render |
| MFX_IND_OBJ_BASE_ADDR_STATE | `0x70030009` | 11 | video |
| MEDIA_STATE_FLUSH | `0x70040000` | 2 | render |
| MFX_BSP_BUF_BASE_ADDR_STATE | `0x70040002` | 4 | video |
| MFX_STATE_POINTER | `0x70060000` | 2 | video |
| MFD_IT_OBJECT | `0x7029000c` | variable | video |
| MEDIA_OBJECT | `0x71000004` | variable | render |
| MFX_AVC_IMG_STATE | `0x7100000b` | 13 | video |
| MFX_AVC_QM_STATE | `0x71010000` | 2 | video |
| MEDIA_OBJECT_PRT | `0x7102000e` | 16 | render |
| MFX_AVC_DIRECTMODE_STATE | `0x71020043` | 69 | video |
| MFX_AVC_SLICE_STATE | `0x71030008` | 10 | video |
| MEDIA_OBJECT_WALKER | `0x7103000f` | variable | render |
| MFX_AVC_REF_IDX_STATE | `0x71040008` | 10 | video |
| MFX_AVC_WEIGHTOFFSET_STATE | `0x71050030` | 50 | video |
| MFD_AVC_BSD_OBJECT | `0x71280004` | 6 | video |
| MFC_AVC_FQM_STATE | `0x7142006f` | 113 | video |
| MFC_AVC_PAK_INSERT_OBJECT | `0x71480000` | variable | video |
| MFC_AVC_PAK_OBJECT | `0x71490009` | 11 | video |
| MFC_STITCH_OBJECT | `0x714a0000` | variable | video |
| MFX_VC1_PIC_STATE | `0x72000004` | 6 | video |
| MFX_VC1_PRED_PIPE_STATE | `0x72010002` | 4 | video |
| MFX_VC1_DIRECTMODE_STATE | `0x72020001` | 3 | video |
| MFD_VC1_BSD_OBJECT | `0x72280002` | 4 | video |
| MFX_MPEG2_PIC_STATE | `0x73000001` | 3 | video |
| MFX_MPEG2_QM_STATE | `0x73010010` | 18 | video |
| MFD_MPEG2_BSD_OBJECT | `0x73280003` | 5 | video |
| 3DSTATE_BINDING_TABLE_POINTERS | `0x78010002` | 4 | render |
| 3DSTATE_SAMPLER_STATE_POINTERS | `0x78020002` | 4 | render |
| 3DSTATE_URB | `0x78050001` | 3 | render |
| 3DSTATE_VERTEX_BUFFERS | `0x78080003` | variable | render |
| 3DSTATE_VERTEX_ELEMENTS | `0x78090001` | variable | render |
| 3DSTATE_INDEX_BUFFER | `0x780a0001` | 3 | render |
| 3DSTATE_VIEWPORT_STATE_POINTERS | `0x780d0002` | 4 | render |
| 3DSTATE_CC_STATE_POINTERS | `0x780e0002` | 4 | render |
| 3DSTATE_SCISSOR_STATE_POINTERS | `0x780f0000` | 2 | render |
| 3DSTATE_VS | `0x78100004` | 6 | render |
| 3DSTATE_GS | `0x78110005` | 7 | render |
| 3DSTATE_CLIP | `0x78120002` | 4 | render |
| 3DSTATE_SF | `0x78130012` | 20 | render |
| 3DSTATE_WM | `0x78140007` | 9 | render |
| 3DSTATE_CONSTANT_VS | `0x78150003` | 5 | render |
| 3DSTATE_CONSTANT_GS | `0x78160003` | 5 | render |
| 3DSTATE_CONSTANT_PS | `0x78170003` | 5 | render |
| 3DSTATE_SAMPLE_MASK | `0x78180000` | 2 | render |
| 3DSTATE_DRAWING_RECTANGLE | `0x79000002` | 4 | render |
| 3DSTATE_SAMPLER_PALETTE_LOAD0 | `0x79020000` | variable | render |
| 3DSTATE_CHROMA_KEY | `0x79040002` | 4 | render |
| 3DSTATE_DEPTH_BUFFER | `0x79050005` | 7 | render |
| 3DSTATE_POLY_STIPPLE_OFFSET | `0x79060000` | 2 | render |
| 3DSTATE_POLY_STIPPLE_PATTERN | `0x7907001f` | 33 | render |
| 3DSTATE_LINE_STIPPLE | `0x79080001` | 3 | render |
| 3DSTATE_AA_LINE_PARAMETERS | `0x790a0001` | 3 | render |
| 3DSTATE_GS_SVB_INDEX | `0x790b0002` | 4 | render |
| 3DSTATE_SAMPLER_PALETTE_LOAD1 | `0x790c0000` | variable | render |
| 3DSTATE_MULTISAMPLE | `0x790d0001` | 3 | render |
| 3DSTATE_STENCIL_BUFFER | `0x790e0001` | 3 | render |
| 3DSTATE_HIER_DEPTH_BUFFER | `0x790f0001` | 3 | render |
| 3DSTATE_CLEAR_PARAMS | `0x79100000` | 2 | render |
| 3DSTATE_MONOFILTER_SIZE | `0x79110000` | 2 | render |
| PIPE_CONTROL | `0x7a000003` | 5 | render |
| 3DPRIMITIVE | `0x7b000004` | 6 | render |

## Instructions

### 3DPRIMITIVE

length 6 dwords, length bias 2, header dword `0x7b000004`, engine render

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 7:0 | DWord Length | uint | default 4 |
| 0 | 9 | Internal Vertex Count | uint |  |
| 0 | 14:10 | Primitive Topology Type | 3D_Prim_Topo_Type |  |
| 0 | 15 | Vertex Access Type | uint | 0=SEQUENTIAL, 1=RANDOM |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 0 |
| 0 | 26:24 | 3D Command Opcode | uint | default 3 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 31:0 | Vertex Count Per Instance | uint |  |
| 2 | 31:0 | Start Vertex Location | uint |  |
| 3 | 31:0 | Instance Count | uint | 0=UNDEFINED, 1='non-instanced' operation |
| 4 | 31:0 | Start Instance Location | uint |  |
| 5 | 31:0 | Base Vertex Location | int |  |

### 3DSTATE_AA_LINE_PARAMETERS

length 3 dwords, length bias 2, header dword `0x790a0001`, engine render

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 7:0 | DWord Length | uint | default 1 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 10 |
| 0 | 26:24 | 3D Command Opcode | uint | default 1 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 7:0 | AA Coverage Slope | u0.8 |  |
| 1 | 23:16 | AA Coverage Bias | u0.8 |  |
| 2 | 7:0 | AA Coverage EndCap Slope | u0.8 |  |
| 2 | 23:16 | AA Coverage EndCap Bias | u0.8 |  |

### 3DSTATE_BINDING_TABLE_POINTERS

length 4 dwords, length bias 2, header dword `0x78010002`, engine render

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 7:0 | DWord Length | uint | default 2 |
| 0 | 8 | VS Binding Table Change | bool |  |
| 0 | 9 | GS Binding Table Change | bool |  |
| 0 | 12 | PS Binding Table Change | bool |  |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 1 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 31:5 | Pointer to VS Binding Table | offset |  |
| 2 | 31:5 | Pointer to GS Binding Table | offset |  |
| 3 | 31:5 | Pointer to PS Binding Table | offset |  |

### 3DSTATE_CC_STATE_POINTERS

length 4 dwords, length bias 2, header dword `0x780e0002`, engine render

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 7:0 | DWord Length | uint | default 2 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 14 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 0 | BLEND_STATE Change | bool |  |
| 1 | 31:6 | Pointer to BLEND_STATE | offset |  |
| 2 | 0 | DEPTH_STENCIL_STATE Change | bool |  |
| 2 | 31:6 | Pointer to DEPTH_STENCIL_STATE | offset |  |
| 3 | 0 | Color Calc State Pointer Valid | bool |  |
| 3 | 31:6 | Color Calc State Pointer | offset |  |

### 3DSTATE_CHROMA_KEY

length 4 dwords, length bias 2, header dword `0x79040002`, engine render

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 7:0 | DWord Length | uint | default 2 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 4 |
| 0 | 26:24 | 3D Command Opcode | uint | default 1 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 31:30 | ChromaKey Table Index | uint |  |
| 2 | 31:0 | ChromaKey Low Value | uint |  |
| 3 | 31:0 | ChromaKey High Value | uint |  |

### 3DSTATE_CLEAR_PARAMS

length 2 dwords, length bias 2, header dword `0x79100000`, engine render

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 7:0 | DWord Length | uint | default 0 |
| 0 | 15 | Depth Clear Value Valid | bool |  |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 16 |
| 0 | 26:24 | 3D Command Opcode | uint | default 1 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 31:0 | Depth Clear Value | uint |  |

### 3DSTATE_CLIP

length 4 dwords, length bias 2, header dword `0x78120002`, engine render

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 7:0 | DWord Length | uint | default 2 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 18 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 7:0 | User Clip Distance Cull Test Enable Bitmask | uint |  |
| 1 | 10 | Statistics Enable | bool |  |
| 2 | 1:0 | Triangle Fan Provoking Vertex Select | uint | 0=Vertex 0, 1=Vertex 1, 2=Vertex 2 |
| 2 | 3:2 | Line Strip/List Provoking Vertex Select | uint | 0=Vertex 0, 1=Vertex 1 |
| 2 | 5:4 | Triangle Strip/List Provoking Vertex Select | uint | 0=Vertex 0, 1=Vertex 1, 2=Vertex 2 |
| 2 | 8 | Non-Perspective Barycentric Enable | bool |  |
| 2 | 9 | Perspective Divide Disable | bool |  |
| 2 | 15:13 | Clip Mode | uint | 0=CLIPMODE_NORMAL, 3=CLIPMODE_REJECT_ALL, 4=CLIPMODE_ACCEPT_ALL |
| 2 | 23:16 | User Clip Distance Clip Test Enable Bitmask | uint |  |
| 2 | 26 | Guardband Clip Test Enable | bool |  |
| 2 | 27 | Viewport Z Clip Test Enable | bool |  |
| 2 | 28 | Viewport XY Clip Test Enable | bool |  |
| 2 | 30 | API Mode | uint | 0=APIMODE_OGL, 1=APIMODE_D3D |
| 2 | 31 | Clip Enable | bool |  |
| 3 | 3:0 | Maximum VP Index | uint |  |
| 3 | 5 | Force Zero RTA Index Enable | bool |  |
| 3 | 16:6 | Maximum Point Width | u8.3 |  |
| 3 | 27:17 | Minimum Point Width | u8.3 |  |

### 3DSTATE_CONSTANT_GS

length 5 dwords, length bias 2, header dword `0x78160003`, engine render

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 7:0 | DWord Length | uint | default 3 |
| 0 | 11:8 | MOCS | uint |  |
| 0 | 12 | Buffer 0 Valid | bool |  |
| 0 | 13 | Buffer 1 Valid | bool |  |
| 0 | 14 | Buffer 2 Valid | bool |  |
| 0 | 15 | Buffer 3 Valid | bool |  |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 22 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1-4 | 127:0 | Constant Body | 3DSTATE_CONSTANT_BODY |  |

### 3DSTATE_CONSTANT_PS

length 5 dwords, length bias 2, header dword `0x78170003`, engine render

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 7:0 | DWord Length | uint | default 3 |
| 0 | 11:8 | MOCS | uint |  |
| 0 | 12 | Buffer 0 Valid | bool |  |
| 0 | 13 | Buffer 1 Valid | bool |  |
| 0 | 14 | Buffer 2 Valid | bool |  |
| 0 | 15 | Buffer 3 Valid | bool |  |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 23 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1-4 | 127:0 | Constant Body | 3DSTATE_CONSTANT_BODY |  |

### 3DSTATE_CONSTANT_VS

length 5 dwords, length bias 2, header dword `0x78150003`, engine render

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 7:0 | DWord Length | uint | default 3 |
| 0 | 11:8 | MOCS | uint |  |
| 0 | 12 | Buffer 0 Valid | bool |  |
| 0 | 13 | Buffer 1 Valid | bool |  |
| 0 | 14 | Buffer 2 Valid | bool |  |
| 0 | 15 | Buffer 3 Valid | bool |  |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 21 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1-4 | 127:0 | Constant Body | 3DSTATE_CONSTANT_BODY |  |

### 3DSTATE_DEPTH_BUFFER

length 7 dwords, length bias 2, header dword `0x79050005`, engine render

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 7:0 | DWord Length | uint | default 5 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 5 |
| 0 | 26:24 | 3D Command Opcode | uint | default 1 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 16:0 | Surface Pitch | uint |  |
| 1 | 20:18 | Surface Format | uint | 0=D32_FLOAT_S8X24_UINT, 1=D32_FLOAT, 2=D24_UNORM_S8_UINT, 3=D24_UNORM_X8_UINT, 5=D16_UNORM |
| 1 | 21 | Separate Stencil Buffer Enable | bool |  |
| 1 | 22 | Hierarchical Depth Buffer Enable | bool |  |
| 1 | 24:23 | Software Tiled Rendering Mode | uint | 0=NORMAL, 1=STR1, 3=STR2 |
| 1 | 26 | Tile Walk | uint | 1=TILEWALK_YMAJOR |
| 1 | 27 | Tiled Surface | bool |  |
| 1 | 31:29 | Surface Type | uint | 0=SURFTYPE_1D, 1=SURFTYPE_2D, 2=SURFTYPE_3D, 3=SURFTYPE_CUBE, 7=SURFTYPE_NULL |
| 2 | 31:0 | Surface Base Address | address |  |
| 3 | 1 | MIP Map Layout Mode | uint | 0=MIPLAYOUT_BELOW, 1=MIPLAYOUT_RIGHT |
| 3 | 5:2 | LOD | uint |  |
| 3 | 18:6 | Width | uint |  |
| 3 | 31:19 | Height | uint |  |
| 4 | 9:1 | Render Target View Extent | uint |  |
| 4 | 20:10 | Minimum Array Element | uint |  |
| 4 | 31:21 | Depth | uint |  |
| 5 | 15:0 | Depth Coordinate Offset X | int |  |
| 5 | 31:16 | Depth Coordinate Offset Y | int |  |
| 6 | 31:27 | MOCS | uint |  |

### 3DSTATE_DRAWING_RECTANGLE

length 4 dwords, length bias 2, header dword `0x79000002`, engine render

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 7:0 | DWord Length | uint | default 2 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 0 |
| 0 | 26:24 | 3D Command Opcode | uint | default 1 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 15:0 | Clipped Drawing Rectangle X Min | uint |  |
| 1 | 31:16 | Clipped Drawing Rectangle Y Min | uint |  |
| 2 | 15:0 | Clipped Drawing Rectangle X Max | uint |  |
| 2 | 31:16 | Clipped Drawing Rectangle Y Max | uint |  |
| 3 | 15:0 | Drawing Rectangle Origin X | int |  |
| 3 | 31:16 | Drawing Rectangle Origin Y | int |  |

### 3DSTATE_GS

length 7 dwords, length bias 2, header dword `0x78110005`, engine render

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 7:0 | DWord Length | uint | default 5 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 17 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 31:6 | Kernel Start Pointer | offset |  |
| 2 | 7 | Software Exception Enable | bool |  |
| 2 | 11 | Mask Stack Exception Enable | bool |  |
| 2 | 13 | Illegal Opcode Exception Enable | bool |  |
| 2 | 16 | Floating Point Mode | uint | 0=IEEE-754, 1=Alternate |
| 2 | 17 | Thread Priority | uint | 0=Normal Priority, 1=High Priority |
| 2 | 25:18 | Binding Table Entry Count | uint |  |
| 2 | 29:27 | Sampler Count | uint | 0=No Samplers, 1=1-4 Samplers, 2=5-8 Samplers, 3=9-12 Samplers, 4=13-16 Samplers |
| 2 | 30 | Vector Mask Enable | bool |  |
| 2 | 31 | Single Program Flow | bool |  |
| 3 | 3:0 | Per-Thread Scratch Space | uint |  |
| 3 | 31:10 | Scratch Space Base Pointer | address |  |
| 4 | 3:0 | Dispatch GRF Start Register For URB Data | uint |  |
| 4 | 9:4 | Vertex URB Entry Read Offset | uint |  |
| 4 | 16:11 | Vertex URB Entry Read Length | uint |  |
| 5 | 8 | Rendering Enabled | uint |  |
| 5 | 9 | SO Statistics Enable | bool |  |
| 5 | 10 | Statistics Enable | bool |  |
| 5 | 31:25 | Maximum Number of Threads | uint |  |
| 6 | 15 | Enable | bool |  |
| 6 | 25:16 | SVBI Post-Increment Value | uint |  |
| 6 | 27 | SVBI Post-Increment Enable | bool |  |
| 6 | 28 | SVBI Payload Enable | bool |  |
| 6 | 29 | Discard Adjacency | bool |  |
| 6 | 30 | Reorder Mode | uint | 0=LEADING, 1=TRAILING |

### 3DSTATE_GS_SVB_INDEX

length 4 dwords, length bias 2, header dword `0x790b0002`, engine render

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 7:0 | DWord Length | uint | default 2 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 11 |
| 0 | 26:24 | 3D Command Opcode | uint | default 1 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 0 | Load Internal Vertex Count | uint |  |
| 1 | 30:29 | Index Number | uint |  |
| 2 | 31:0 | Streamed Vertex Buffer Index | uint |  |
| 3 | 31:0 | Maximum Index | uint |  |

### 3DSTATE_HIER_DEPTH_BUFFER

length 3 dwords, length bias 2, header dword `0x790f0001`, engine render

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 7:0 | DWord Length | uint | default 1 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 15 |
| 0 | 26:24 | 3D Command Opcode | uint | default 1 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 16:0 | Surface Pitch | uint |  |
| 1 | 28:25 | MOCS | uint |  |
| 2 | 31:0 | Surface Base Address | address |  |

### 3DSTATE_INDEX_BUFFER

length 3 dwords, length bias 2, header dword `0x780a0001`, engine render

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 7:0 | DWord Length | uint | default 1 |
| 0 | 9:8 | Index Format | uint | 0=BYTE, 1=WORD, 2=DWORD |
| 0 | 10 | Cut Index Enable | bool |  |
| 0 | 15:12 | MOCS | uint |  |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 10 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 31:0 | Buffer Starting Address | address |  |
| 2 | 31:0 | Buffer Ending Address | address |  |

### 3DSTATE_LINE_STIPPLE

length 3 dwords, length bias 2, header dword `0x79080001`, engine render

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 7:0 | DWord Length | uint | default 1 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 8 |
| 0 | 26:24 | 3D Command Opcode | uint | default 1 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 15:0 | Line Stipple Pattern | uint |  |
| 1 | 19:16 | Current Stipple Index | uint |  |
| 1 | 29:21 | Current Repeat Counter | uint |  |
| 1 | 31 | Modify Enable (Current Repeat Counter, Current Stipple Index) | bool |  |
| 2 | 8:0 | Line Stipple Repeat Count | uint |  |
| 2 | 31:16 | Line Stipple Inverse Repeat Count | u1.13 |  |

### 3DSTATE_MONOFILTER_SIZE

length 2 dwords, length bias 2, header dword `0x79110000`, engine render

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 7:0 | DWord Length | uint | default 0 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 17 |
| 0 | 26:24 | 3D Command Opcode | uint | default 1 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 2:0 | Monochrome Filter Height | uint |  |
| 1 | 5:3 | Monochrome Filter Width | uint |  |

### 3DSTATE_MULTISAMPLE

length 3 dwords, length bias 2, header dword `0x790d0001`, engine render

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 7:0 | DWord Length | uint | default 1 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 13 |
| 0 | 26:24 | 3D Command Opcode | uint | default 1 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 3:1 | Number of Multisamples | uint | 0=NUMSAMPLES_1, 2=NUMSAMPLES_4 |
| 1 | 4 | Pixel Location | uint | 0=CENTER, 1=UL_CORNER |
| 2 | 3:0 | Sample0 Y Offset | u0.4 |  |
| 2 | 7:4 | Sample0 X Offset | u0.4 |  |
| 2 | 11:8 | Sample1 Y Offset | u0.4 |  |
| 2 | 15:12 | Sample1 X Offset | u0.4 |  |
| 2 | 19:16 | Sample2 Y Offset | u0.4 |  |
| 2 | 23:20 | Sample2 X Offset | u0.4 |  |
| 2 | 27:24 | Sample3 Y Offset | u0.4 |  |
| 2 | 31:28 | Sample3 X Offset | u0.4 |  |

### 3DSTATE_POLY_STIPPLE_OFFSET

length 2 dwords, length bias 2, header dword `0x79060000`, engine render

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 7:0 | DWord Length | uint | default 0 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 6 |
| 0 | 26:24 | 3D Command Opcode | uint | default 1 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 4:0 | Polygon Stipple Y Offset | uint |  |
| 1 | 12:8 | Polygon Stipple X Offset | uint |  |

### 3DSTATE_POLY_STIPPLE_PATTERN

length 33 dwords, length bias 2, header dword `0x7907001f`, engine render

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 7:0 | DWord Length | uint | default 31 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 7 |
| 0 | 26:24 | 3D Command Opcode | uint | default 1 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1+ |  | *group: 32 entries of 32 bits each, starting at dword 1* |  |  |
| +0 | 31:0 | [0..31] Pattern Row | uint |  |

### 3DSTATE_SAMPLER_PALETTE_LOAD0

variable length, length bias 2, header dword `0x79020000`, engine render

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 7:0 | DWord Length | uint |  |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 2 |
| 0 | 26:24 | 3D Command Opcode | uint | default 1 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1+ |  | *group: variable count of 32 bits each, starting at dword 1* |  |  |
| +0 | 31:0 | [n] Entry | PALETTE_ENTRY |  |

### 3DSTATE_SAMPLER_PALETTE_LOAD1

variable length, length bias 2, header dword `0x790c0000`, engine render

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 7:0 | DWord Length | uint | default 0 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 12 |
| 0 | 26:24 | 3D Command Opcode | uint | default 1 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1+ |  | *group: variable count of 32 bits each, starting at dword 1* |  |  |
| +0 | 31:24 | [n] Palette Alpha[0:N-1] | uint |  |
| +0 | 23:16 | [n] Palette Red[0:N-1] | uint |  |
| +0 | 15:8 | [n] Palette Green[0:N-1] | uint |  |
| +0 | 7:0 | [n] Palette Blue[0:N-1] | uint |  |

### 3DSTATE_SAMPLER_STATE_POINTERS

length 4 dwords, length bias 2, header dword `0x78020002`, engine render

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 7:0 | DWord Length | uint | default 2 |
| 0 | 8 | VS Sampler State Change | uint |  |
| 0 | 9 | GS Sampler State Change | uint |  |
| 0 | 12 | PS Sampler State Change | uint |  |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 2 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 31:5 | Pointer to VS Sampler State | offset |  |
| 2 | 31:5 | Pointer to GS Sampler State | offset |  |
| 3 | 31:5 | Pointer to PS Sampler State | offset |  |

### 3DSTATE_SAMPLE_MASK

length 2 dwords, length bias 2, header dword `0x78180000`, engine render

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 7:0 | DWord Length | uint | default 0 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 24 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 3:0 | Sample Mask | uint |  |

### 3DSTATE_SCISSOR_STATE_POINTERS

length 2 dwords, length bias 2, header dword `0x780f0000`, engine render

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 7:0 | DWord Length | uint | default 0 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 15 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 31:5 | Scissor Rect Pointer | offset |  |

### 3DSTATE_SF

length 20 dwords, length bias 2, header dword `0x78130012`, engine render

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 7:0 | DWord Length | uint | default 18 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 19 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 9:4 | Vertex URB Entry Read Offset | uint |  |
| 1 | 15:11 | Vertex URB Entry Read Length | uint |  |
| 1 | 20 | Point Sprite Texture Coordinate Origin | uint | 0=UPPERLEFT, 1=LOWERLEFT |
| 1 | 21 | Attribute Swizzle Enable | bool |  |
| 1 | 27:22 | Number of SF Output Attributes | uint |  |
| 2 | 0 | Front Winding | uint | 0=FRONTWINDING_CW, 1=FRONTWINDING_CCW |
| 2 | 1 | Viewport Transform Enable | bool |  |
| 2 | 4:3 | BackFace Fill Mode | uint | 0=SOLID, 1=WIREFRAME, 2=POINT |
| 2 | 6:5 | FrontFace Fill Mode | uint | 0=SOLID, 1=WIREFRAME, 2=POINT |
| 2 | 7 | Global Depth Offset Enable Point | bool |  |
| 2 | 8 | Global Depth Offset Enable Wireframe | bool |  |
| 2 | 9 | Global Depth Offset Enable Solid | bool |  |
| 2 | 10 | Statistics Enable | bool |  |
| 2 | 11 | Legacy Global Depth Bias Enable | bool |  |
| 3 | 9:8 | Multisample Rasterization Mode | uint | 0=MSRASTMODE_OFF_PIXEL, 1=MSRASTMODE_OFF_PATTERN, 2=MSRASTMODE_ON_PIXEL, 3=MSRASTMODE_ON_PATTERN |
| 3 | 11 | Scissor Rectangle Enable | bool |  |
| 3 | 17:16 | Line End Cap Antialiasing Region Width | uint | 0=0.5 pixels, 1=1.0 pixels, 2=2.0 pixels, 3=4.0 pixels |
| 3 | 27:18 | Line Width | u3.7 |  |
| 3 | 30:29 | Cull Mode | uint | 0=BOTH, 1=NONE, 2=FRONT, 3=BACK |
| 3 | 31 | Antialiasing Enable | bool |  |
| 4 | 10:0 | Point Width | u8.3 |  |
| 4 | 11 | Point Width Source | uint | 0=Vertex, 1=State |
| 4 | 12 | Vertex Sub Pixel Precision Select | uint | 0=8 Sub-Pixel Precision Bits, 1=4 Sub-Pixel Precision Bits |
| 4 | 14 | AA Line Distance Mode | uint | 1=AALINEDISTANCE_TRUE |
| 4 | 26:25 | Triangle Fan Provoking Vertex Select | uint | 0=Vertex 0, 1=Vertex 1, 2=Vertex 2 |
| 4 | 28:27 | Line Strip/List Provoking Vertex Select | uint | 0=Vertex 0, 1=Vertex 1 |
| 4 | 30:29 | Triangle Strip/List Provoking Vertex Select | uint | 0=Vertex 0, 1=Vertex 1, 2=Vertex 2 |
| 4 | 31 | Last Pixel Enable | bool |  |
| 5 | 31:0 | Global Depth Offset Constant | float |  |
| 6 | 31:0 | Global Depth Offset Scale | float |  |
| 7 | 31:0 | Global Depth Offset Clamp | float |  |
| 8+ |  | *group: 16 entries of 16 bits each, starting at dword 8* |  |  |
| +0 | 15:0 | [0..15] Attribute | SF_OUTPUT_ATTRIBUTE_DETAIL |  |
| 16 | 31:0 | Point Sprite Texture Coordinate Enable | uint |  |
| 17 | 31:0 | Constant Interpolation Enable | uint |  |
| 18 | 3:0 | Attribute 0 WrapShortest Enables | uint |  |
| 18 | 7:4 | Attribute 1 WrapShortest Enables | uint |  |
| 18 | 11:8 | Attribute 2 WrapShortest Enables | uint |  |
| 18 | 15:12 | Attribute 3 WrapShortest Enables | uint |  |
| 18 | 19:16 | Attribute 4 WrapShortest Enables | uint |  |
| 18 | 23:20 | Attribute 5 WrapShortest Enables | uint |  |
| 18 | 27:24 | Attribute 6 WrapShortest Enables | uint |  |
| 18 | 31:28 | Attribute 7 WrapShortest Enables | uint |  |
| 19 | 3:0 | Attribute 8 WrapShortest Enables | uint |  |
| 19 | 7:4 | Attribute 9 WrapShortest Enables | uint |  |
| 19 | 11:8 | Attribute 10 WrapShortest Enables | uint |  |
| 19 | 15:12 | Attribute 11 WrapShortest Enables | uint |  |
| 19 | 19:16 | Attribute 12 WrapShortest Enables | uint |  |
| 19 | 23:20 | Attribute 13 WrapShortest Enables | uint |  |
| 19 | 27:24 | Attribute 14 WrapShortest Enables | uint |  |
| 19 | 31:28 | Attribute 15 WrapShortest Enables | uint |  |

### 3DSTATE_STENCIL_BUFFER

length 3 dwords, length bias 2, header dword `0x790e0001`, engine render

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 7:0 | DWord Length | uint | default 1 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 14 |
| 0 | 26:24 | 3D Command Opcode | uint | default 1 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 16:0 | Surface Pitch | uint |  |
| 1 | 28:25 | MOCS | uint |  |
| 2 | 31:0 | Surface Base Address | address |  |

### 3DSTATE_URB

length 3 dwords, length bias 2, header dword `0x78050001`, engine render

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 7:0 | DWord Length | uint | default 1 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 5 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 15:0 | VS Number of URB Entries | uint |  |
| 1 | 23:16 | VS URB Entry Allocation Size | uint |  |
| 2 | 2:0 | GS URB Entry Allocation Size | uint |  |
| 2 | 17:8 | GS Number of URB Entries | uint |  |

### 3DSTATE_VERTEX_BUFFERS

variable length, length bias 2, header dword `0x78080003`, engine render

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 7:0 | DWord Length | uint | default 3 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 8 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1+ |  | *group: variable count of 128 bits each, starting at dword 1* |  |  |
| +0-3 | 127:0 | [n] Vertex Buffer State | VERTEX_BUFFER_STATE |  |

### 3DSTATE_VERTEX_ELEMENTS

variable length, length bias 2, header dword `0x78090001`, engine render

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 7:0 | DWord Length | uint | default 1 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 9 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1+ |  | *group: variable count of 64 bits each, starting at dword 1* |  |  |
| +0-1 | 63:0 | [n] Element | VERTEX_ELEMENT_STATE |  |

### 3DSTATE_VF_STATISTICS

length 1 dwords, length bias 1, header dword `0x680b0000`, engine render

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 0 | Statistics Enable | bool |  |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 11 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 1 |
| 0 | 31:29 | Command Type | uint | default 3 |

### 3DSTATE_VIEWPORT_STATE_POINTERS

length 4 dwords, length bias 2, header dword `0x780d0002`, engine render

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 7:0 | DWord Length | uint | default 2 |
| 0 | 10 | CLIP Viewport State Change | uint |  |
| 0 | 11 | SF Viewport State Change | uint |  |
| 0 | 12 | CC Viewport State Change | uint |  |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 13 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 31:5 | Pointer to CLIP_VIEWPORT | offset |  |
| 2 | 31:5 | Pointer to SF_VIEWPORT | offset |  |
| 3 | 31:5 | Pointer to CC_VIEWPORT | offset |  |

### 3DSTATE_VS

length 6 dwords, length bias 2, header dword `0x78100004`, engine render

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 7:0 | DWord Length | uint | default 4 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 16 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 31:6 | Kernel Start Pointer | offset |  |
| 2 | 7 | Software Exception Enable | bool |  |
| 2 | 13 | Illegal Opcode Exception Enable | bool |  |
| 2 | 16 | Floating Point Mode | uint | 0=IEEE-754, 1=Alternate |
| 2 | 25:18 | Binding Table Entry Count | uint |  |
| 2 | 29:27 | Sampler Count | uint | 0=No Samplers, 1=1-4 Samplers, 2=5-8 Samplers, 3=9-12 Samplers, 4=13-16 Samplers |
| 2 | 30 | Vector Mask Enable | bool |  |
| 2 | 31 | Single Vertex Dispatch | bool |  |
| 3 | 3:0 | Per-Thread Scratch Space | uint |  |
| 3 | 31:10 | Scratch Space Base Pointer | address |  |
| 4 | 9:4 | Vertex URB Entry Read Offset | uint |  |
| 4 | 16:11 | Vertex URB Entry Read Length | uint |  |
| 4 | 24:20 | Dispatch GRF Start Register For URB Data | uint |  |
| 5 | 0 | Enable | bool |  |
| 5 | 1 | Vertex Cache Disable | bool |  |
| 5 | 10 | Statistics Enable | bool |  |
| 5 | 31:25 | Maximum Number of Threads | uint |  |

### 3DSTATE_WM

length 9 dwords, length bias 2, header dword `0x78140007`, engine render

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 7:0 | DWord Length | uint | default 7 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 20 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 31:6 | Kernel Start Pointer 0 | offset |  |
| 2 | 7 | Software Exception Enable | bool |  |
| 2 | 11 | MaskStack Exception Enable | bool |  |
| 2 | 13 | Illegal Opcode Exception Enable | bool |  |
| 2 | 16 | Floating Point Mode | uint | 0=IEEE-745, 1=Alternate |
| 2 | 17 | Thread Priority | uint | 1=High |
| 2 | 25:18 | Binding Table Entry Count | uint |  |
| 2 | 29:27 | Sampler Count | uint |  |
| 2 | 30 | Vector Mask Enable | bool |  |
| 2 | 31 | Single Program Flow | bool |  |
| 3 | 3:0 | Per Thread Scratch Space | uint |  |
| 3 | 31:10 | Scratch Space Base Pointer | address |  |
| 4 | 6:0 | Dispatch GRF Start Register For Constant/Setup Data 2 | uint |  |
| 4 | 14:8 | Dispatch GRF Start Register For Constant/Setup Data 1 | uint |  |
| 4 | 22:16 | Dispatch GRF Start Register For Constant/Setup Data 0 | uint |  |
| 4 | 27 | Hierarchical Depth Buffer Resolve Enable | bool |  |
| 4 | 28 | Depth Buffer Resolve Enable | bool |  |
| 4 | 30 | Depth Buffer Clear | bool |  |
| 4 | 31 | Statistics Enable | bool |  |
| 5 | 0 | 8 Pixel Dispatch Enable | bool |  |
| 5 | 1 | 16 Pixel Dispatch Enable | bool |  |
| 5 | 2 | 32 Pixel Dispatch Enable | bool |  |
| 5 | 7 | Dual Source Blend Enable | bool |  |
| 5 | 8 | Pixel Shader Uses Source W | bool |  |
| 5 | 9 | oMask Present to RenderTarget | bool |  |
| 5 | 11 | Line Stipple Enable | bool |  |
| 5 | 13 | Polygon Stipple Enable | bool |  |
| 5 | 15:14 | Line Antialiasing Region Width | uint | 0=0.5 pixels, 1=1.0 pixels, 2=2.0 pixels, 3=4.0 pixels |
| 5 | 17:16 | Line End Cap Antialiasing Region Width | uint | 0=0.5 pixels, 1=1.0 pixels, 2=2.0 pixels, 3=4.0 pixels |
| 5 | 19 | Thread Dispatch Enable | bool |  |
| 5 | 20 | Pixel Shader Uses Source Depth | bool |  |
| 5 | 21 | Pixel Shader Computed Depth | bool |  |
| 5 | 22 | Pixel Shader Kills Pixel | bool |  |
| 5 | 23 | Legacy Diamond Line Rasterization | bool |  |
| 5 | 31:25 | Maximum Number of Threads | uint |  |
| 6 | 0 | Multisample Dispatch Mode | uint | 0=MSDISPMODE_PERSAMPLE, 1=MSDISPMODE_PERPIXEL |
| 6 | 2:1 | Multisample Rasterization Mode | uint | 0=MSRASTMODE_OFF_PIXEL, 1=MSRASTMODE_OFF_PATTERN, 2=MSRASTMODE_ON_PIXEL, 3=MSRASTMODE_ON_PATTERN |
| 6 | 9 | Point Rasterization Rule | uint | 0=RASTRULE_UPPER_LEFT, 1=RASTRULE_UPPER_RIGHT |
| 6 | 15:10 | Barycentric Interpolation Mode | uint | 1=BIM_PERSPECTIVE_PIXEL, 2=BIM_PERSPECTIVE_CENTROID, 4=BIM_PERSPECTIVE_SAMPLE, 8=BIM_LINEAR_PIXEL, 16=BIM_LINEAR_CENTROID, 32=BIM_LINEAR_SAMPLE |
| 6 | 17:16 | Position ZW Interpolation Mode | uint | 0=INTERP_PIXEL, 2=INTERP_CENTROID, 3=INTERP_SAMPLE |
| 6 | 19:18 | Position XY Offset Select | uint | 0=POSOFFSET_NONE, 2=POSOFFSET_CENTROID, 3=POSOFFSET_SAMPLE |
| 6 | 25:20 | Number of SF Output Attributes | uint |  |
| 7 | 31:6 | Kernel Start Pointer 1 | offset |  |
| 8 | 31:6 | Kernel Start Pointer 2 | offset |  |

### MEDIA_CURBE_LOAD

length 4 dwords, length bias 2, header dword `0x70010002`, engine render

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 15:0 | DWord Length | uint | default 2 |
| 0 | 23:16 | SubOpcode | uint | default 1 |
| 0 | 26:24 | Media Command Opcode | uint | default 0 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 2 | 16:0 | CURBE Total Data Length | uint |  |
| 3 | 31:0 | CURBE Data Start Address | uint |  |

### MEDIA_GATEWAY_STATE

length 2 dwords, length bias 2, header dword `0x70030000`, engine render

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 15:0 | DWord Length | uint | default 0 |
| 0 | 23:16 | SubOpcode | uint | default 3 |
| 0 | 26:24 | Media Command Opcode | uint | default 0 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 7:0 | Barrier.ThreadCount | uint |  |
| 1 | 15:8 | Barrier.Byte | uint |  |
| 1 | 23:16 | BarrierID | uint |  |

### MEDIA_INTERFACE_DESCRIPTOR_LOAD

length 4 dwords, length bias 2, header dword `0x70020002`, engine render

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 15:0 | DWord Length | uint | default 2 |
| 0 | 23:16 | SubOpcode | uint | default 2 |
| 0 | 26:24 | Media Command Opcode | uint | default 0 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 2 | 16:0 | Interface Descriptor Total Length | uint |  |
| 3 | 31:0 | Interface Descriptor Data Start Address | offset |  |

### MEDIA_OBJECT

variable length, length bias 2, header dword `0x71000004`, engine render

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 15:0 | DWord Length | uint | default 4 |
| 0 | 23:16 | Media Command Sub-Opcode | uint | default 0 |
| 0 | 26:24 | Media Command Opcode | uint | default 1 |
| 0 | 28:27 | Media Command Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 4:0 | Interface Descriptor Offset | uint |  |
| 2 | 16:0 | Indirect Data Length | uint |  |
| 2 | 21 | Use Scoreboard | uint | 0=Not using scoreboard, 1=Using scoreboard |
| 2 | 24 | Thread Synchronization | uint | 0=No thread synchronization, 1=Thread dispatch is synchronized by the 'spawn root thread' message |
| 2 | 31 | Children Present | bool |  |
| 3 | 31:0 | Indirect Data Start Address | address |  |
| 4 | 8:0 | Scoreboard X | uint |  |
| 4 | 24:16 | Scoredboard Y | uint |  |
| 5 | 7:0 | Scoreboard Mask | uint |  |
| 5 | 19:16 | Scoreboard Color | uint |  |
| 6+ |  | *group: variable count of 32 bits each, starting at dword 6* |  |  |
| +0 | 31:0 | [n] Inline Data | uint |  |

### MEDIA_OBJECT_PRT

length 16 dwords, length bias 2, header dword `0x7102000e`, engine render

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 15:0 | DWord Length | uint | default 14 |
| 0 | 23:16 | SubOpcode | uint | default 2 |
| 0 | 26:24 | Media Command Opcode | uint | default 1 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 4:0 | Interface Descriptor Offset | uint |  |
| 2 | 22 | PRT_FenceType | uint | 0=Root thread queue, 1=VFE state flush |
| 2 | 23 | PRT_Fence Needed | bool |  |
| 2 | 31 | Children Present | bool |  |
| 4+ |  | *group: 12 entries of 32 bits each, starting at dword 4* |  |  |
| +0 | 31:0 | [0..11] Inline Data | uint |  |

### MEDIA_OBJECT_WALKER

variable length, length bias 2, header dword `0x7103000f`, engine render

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 15:0 | DWord Length | uint | default 15 |
| 0 | 23:16 | SubOpcode | uint | default 3 |
| 0 | 26:24 | Media Command Opcode | uint | default 1 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 4:0 | Interface Descriptor Offset | uint |  |
| 2 | 16:0 | Indirect Data Length | uint |  |
| 2 | 21 | Use Scoreboard | uint | 0=Not using scoreboard, 1=Using scoreboard |
| 2 | 24 | Thread Synchronization | uint | 0=No thread synchronization, 1=Thread dispatch is synchronized by the 'spawn root thread' message |
| 2 | 31 | Children Present | uint |  |
| 3 | 31:0 | Indirect Data Start Address | offset |  |
| 5 | 7:0 | Scoreboard Mask | uint |  |
| 6 | 9:8 | Mid-Loop Unit X | int |  |
| 6 | 13:12 | Local Mid-Loop Unit Y | int |  |
| 6 | 20:16 | Middle Loop Extra Steps | uint |  |
| 6 | 27:24 | Color Count Minus One | uint |  |
| 6 | 30 | Repel | uint |  |
| 6 | 31 | Dual Mode | uint |  |
| 7 | 9:0 | Local Loop Exec Count | uint |  |
| 7 | 25:16 | Global Loop Exec Count | uint |  |
| 8 | 8:0 | Block Resolution X | uint |  |
| 8 | 24:16 | Block Resolution Y | uint |  |
| 9 | 8:0 | Local Start X | uint |  |
| 9 | 24:16 | Local Start Y | uint |  |
| 10 | 8:0 | Local End X | uint |  |
| 10 | 24:16 | Local End Y | uint |  |
| 11 | 9:0 | Local Outer Loop Stride X | int |  |
| 11 | 25:16 | Local Outer Loop Stride Y | int |  |
| 12 | 9:0 | Local Inner Loop Unit X | int |  |
| 12 | 25:16 | Local Inner Loop Unit Y | int |  |
| 13 | 8:0 | Global Resolution X | uint |  |
| 13 | 24:16 | Global Resolution Y | uint |  |
| 14 | 9:0 | Global Start X | int |  |
| 14 | 25:16 | Global Start Y | int |  |
| 15 | 9:0 | Global Outer Loop Stride X | int |  |
| 15 | 25:16 | Global Outer Loop Stride Y | int |  |
| 16 | 9:0 | Global Inner Loop Unit X | int |  |
| 16 | 25:16 | Global Inner Loop Unit Y | int |  |
| 17+ |  | *group: variable count of 32 bits each, starting at dword 17* |  |  |
| +0 | 31:0 | [n] Inline Data | uint |  |

### MEDIA_STATE_FLUSH

length 2 dwords, length bias 2, header dword `0x70040000`, engine render

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 15:0 | DWord Length | uint | default 0 |
| 0 | 23:16 | SubOpcode | uint | default 4 |
| 0 | 26:24 | Media Command Opcode | uint | default 0 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 15:0 | Barrier Mask | uint | 0=Not Waiting, 1=Waiting |
| 1 | 23:16 | Thread Count WaterMark | uint |  |

### MEDIA_VFE_STATE

length 8 dwords, length bias 2, header dword `0x70000006`, engine render

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 15:0 | DWord Length | uint | default 6 |
| 0 | 23:16 | SubOpcode | uint | default 0 |
| 0 | 26:24 | Media Command Opcode | uint | default 0 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 3:0 | Per Thread Scratch Space | uint |  |
| 1 | 31:10 | Scratch Space Base Pointer | address |  |
| 2 | 5 | Fast Preempt | uint | 0=Preempt only _PRT |
| 2 | 6 | Bypass Gateway Control | uint | 0=Maintaining OpenGateway/ForwardMsg/CloseGateway protocol (legacy mode), 1=Bypassing OpenGateway/CloseGateway protocol |
| 2 | 7 | Reset Gateway Timer | uint | 0=Maintaining the existing timestamp state, 1=Resetting relative timer and latching the global timestamp |
| 2 | 15:8 | Number of URB Entries | uint |  |
| 2 | 31:16 | Maximum Number of Threads | uint |  |
| 4 | 15:0 | CURBE Allocation Size | uint |  |
| 4 | 31:16 | URB Entry Allocation Size | uint |  |
| 5 | 7:0 | Scoreboard Mask | uint |  |
| 5 | 30 | Scoreboard Type | uint | 0=Stalling Scoreboard |
| 5 | 31 | Scoreboard Enable | uint | 0=Scoreboard disabled, 1=Scoreboard enabled |
| 6 | 3:0 | Scoreboard 0 Delta X | int |  |
| 6 | 7:4 | Scoreboard 0 Delta Y | int |  |
| 6 | 11:8 | Scoreboard 1 Delta X | int |  |
| 6 | 15:12 | Scoreboard 1 Delta Y | int |  |
| 6 | 19:16 | Scoreboard 2 Delta X | int |  |
| 6 | 23:20 | Scoreboard 2 Delta Y | int |  |
| 6 | 27:24 | Scoreboard 3 Delta X | int |  |
| 6 | 31:28 | Scoreboard 3 Delta Y | int |  |
| 7 | 3:0 | Scoreboard 4 Delta X | int |  |
| 7 | 7:4 | Scoreboard 4 Delta Y | int |  |
| 7 | 11:8 | Scoreboard 5 Delta X | int |  |
| 7 | 15:12 | Scoreboard 5 Delta Y | int |  |
| 7 | 19:16 | Scoreboard 6 Delta X | int |  |
| 7 | 23:20 | Scoreboard 6 Delta Y | int |  |
| 7 | 27:24 | Scoreboard 7 Delta X | int |  |
| 7 | 31:28 | Scoreboard 7 Delta Y | int |  |

### MFC_AVC_FQM_STATE

length 113 dwords, length bias 2, header dword `0x7142006f`, engine video

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 11:0 | DWord Length | uint | default 111 |
| 0 | 20:16 | SubOpcode B | uint | default 2 |
| 0 | 23:21 | SubOpcode A | uint | default 2 |
| 0 | 26:24 | Media Command Opcode | uint | default 1 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1+ |  | *group: 8 entries of 32 bits each, starting at dword 1* |  |  |
| +0 | 31:0 | [0..7] Luma4x4 Intra InvWeightScale | uint |  |
| 9+ |  | *group: 8 entries of 32 bits each, starting at dword 9* |  |  |
| +0 | 31:0 | [0..7] Cb4x4 Intra InvWeightScale | uint |  |
| 17+ |  | *group: 8 entries of 32 bits each, starting at dword 17* |  |  |
| +0 | 31:0 | [0..7] Cr4x4 Intra InvWeightScale | uint |  |
| 25+ |  | *group: 6 entries of 32 bits each, starting at dword 25* |  |  |
| +0 | 31:0 | [0..5] Luma4x4 Inter InvWeightScale | uint |  |
| 31+ |  | *group: 10 entries of 32 bits each, starting at dword 31* |  |  |
| +0 | 31:0 | [0..9] Cb4x4 Inter InvWeightScale | uint |  |
| 41+ |  | *group: 8 entries of 32 bits each, starting at dword 41* |  |  |
| +0 | 31:0 | [0..7] Cr4x4 Inter InvWeightScale | uint |  |
| 49+ |  | *group: 32 entries of 32 bits each, starting at dword 49* |  |  |
| +0 | 31:0 | [0..31] Luma8x8 Intra InvWeightScale | uint |  |
| 81+ |  | *group: 32 entries of 32 bits each, starting at dword 81* |  |  |
| +0 | 31:0 | [0..31] Luma8x8 Inter InvWeightScale | uint |  |

### MFC_AVC_PAK_INSERT_OBJECT

variable length, length bias 2, header dword `0x71480000`, engine video

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 11:0 | DWord Length | uint | default 0 |
| 0 | 20:16 | SubOpcode B | uint | default 8 |
| 0 | 23:21 | SubOpcode A | uint | default 2 |
| 0 | 26:24 | Media Command Opcode | uint | default 1 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 0 | Bitstream Start Reset | bool |  |
| 1 | 1 | End of Slice | bool |  |
| 1 | 2 | Last Header | bool |  |
| 1 | 3 | Emulation Byte Bits Insert Enable | bool |  |
| 1 | 7:4 | Skip Emulation Byte Count | uint |  |
| 1 | 13:8 | Data Bits In Last DW | uint |  |
| 1 | 17:16 | Data Byte Offset | uint |  |
| 2+ |  | *group: variable count of 32 bits each, starting at dword 2* |  |  |
| +0 | 31:0 | [n] Insert Data PayLoad | uint |  |

### MFC_AVC_PAK_OBJECT

length 11 dwords, length bias 2, header dword `0x71490009`, engine video

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 11:0 | DWord Length | uint | default 9 |
| 0 | 20:16 | SubOpcode B | uint | default 9 |
| 0 | 23:21 | SubOpcode A | uint | default 2 |
| 0 | 26:24 | Media Command Opcode | uint | default 1 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 9:0 | Indirect PAK-MV Data Length | uint |  |
| 2 | 28:0 | Indirect PAK-MV Data Start Address Offset | offset |  |
| 3+ |  | *group: 8 entries of 32 bits each, starting at dword 3* |  |  |
| +0 | 31:0 | [0..7] Inline Data | uint |  |

### MFC_STITCH_OBJECT

variable length, length bias 2, header dword `0x714a0000`, engine video

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 11:0 | DWord Length | uint |  |
| 0 | 20:16 | SubOpcode B | uint | default 10 |
| 0 | 23:21 | SubOpcode A | uint | default 2 |
| 0 | 26:24 | Media Command Opcode | uint | default 1 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 1 | Last Dst Data Insert Command | bool |  |
| 1 | 2 | Last Src Header Data Insert Command | bool |  |
| 1 | 13:8 | SrC Data Ending Bit Inclusion | uint |  |
| 1 | 17:16 | Src Data Starting Byte Offset | uint |  |
| 2 | 18:0 | Indirect Data Length | uint |  |
| 3 | 31:0 | Indirect Data Start Address | address |  |
| 4+ |  | *group: variable count of 32 bits each, starting at dword 4* |  |  |
| +0 | 31:0 | [n] Insert Data PayLoad | uint |  |

### MFD_AVC_BSD_OBJECT

length 6 dwords, length bias 2, header dword `0x71280004`, engine video

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 11:0 | DWord Length | uint | default 4 |
| 0 | 20:16 | SubOpcode B | uint | default 8 |
| 0 | 23:21 | SubOpcode A | uint | default 1 |
| 0 | 26:24 | Media Command Opcode | uint | default 1 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 21:0 | Indirect BSD Data Length | uint |  |
| 2 | 28:0 | Indirect BSD Data Start Address | address |  |
| 3+ |  | *group: 3 entries of 32 bits each, starting at dword 3* |  |  |
| +0 | 31:0 | [0..2] Inline Data | uint |  |

### MFD_IT_OBJECT

variable length, length bias 2, header dword `0x7029000c`, engine video

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 11:0 | DWord Length | uint | default 12 |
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
| 7+ |  | *group: variable count of 32 bits each, starting at dword 7* |  |  |
| +0 | 31:0 | [n] Inline Data | uint |  |

### MFD_MPEG2_BSD_OBJECT

length 5 dwords, length bias 2, header dword `0x73280003`, engine video

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 11:0 | DWord Length | uint | default 3 |
| 0 | 20:16 | SubOpcode B | uint | default 8 |
| 0 | 23:21 | SubOpcode A | uint | default 1 |
| 0 | 26:24 | Media Command Opcode | uint | default 3 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 16:0 | Indirect Data Length | uint |  |
| 2 | 28:0 | Indirect Data Start Address | address |  |
| 3+ |  | *group: 2 entries of 32 bits each, starting at dword 3* |  |  |
| +0 | 31:0 | [0..1] Inline Data | uint |  |

### MFD_VC1_BSD_OBJECT

length 4 dwords, length bias 2, header dword `0x72280002`, engine video

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 11:0 | DWord Length | uint | default 2 |
| 0 | 20:16 | SubOpcode B | uint | default 8 |
| 0 | 23:21 | SubOpcode A | uint | default 1 |
| 0 | 26:24 | Media Command Opcode | uint | default 2 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 21:0 | Indirect Data Length | uint |  |
| 2 | 28:0 | Indirect Data Start Address | address |  |
| 3 | 2:0 | First MB Bit Offset | uint |  |
| 3 | 23:16 | Next Slice Start Vertical Position | uint |  |
| 3 | 31:24 | Slice Start Vertical Position | uint |  |

### MFX_AVC_DIRECTMODE_STATE

length 69 dwords, length bias 2, header dword `0x71020043`, engine video

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 11:0 | DWord Length | uint | default 67 |
| 0 | 20:16 | SubOpcode B | uint | default 2 |
| 0 | 23:21 | SubOpcode A | uint | default 0 |
| 0 | 26:24 | Media Command Opcode | uint | default 1 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1+ |  | *group: 32 entries of 32 bits each, starting at dword 1* |  |  |
| +0 | 31:6 | [0..31] Direct MV Buffer - Address | address |  |
| +0 | 5:4 | [0..31] Direct MV Buffer - Arbitration Priority Control | uint | 0=Highest priority, 1=Second highest priority, 2=Third highest priority, 3=Lowest priority |
| +0 | 2 | [0..31] Direct MV Buffer - Graphics Data Type | uint |  |
| +0 | 1:0 | [0..31] Direct MV Buffer - Cacheability Control | uint | 0=GTT entry, 1=Not in LLC or MLC, 2=In LLC but not MLC, 3=Both LLC and MLC |
| 33+ |  | *group: 2 entries of 32 bits each, starting at dword 33* |  |  |
| +0 | 31:6 | [0..1] Direct MV Buffer (Write) - Address | address |  |
| +0 | 5:4 | [0..1] Direct MV Buffer (Write) - Arbitration Priority Control | uint | 0=Highest priority, 1=Second highest priority, 2=Third highest priority, 3=Lowest priority |
| +0 | 2 | [0..1] Direct MV Buffer (Write) - Graphics Data Type | uint |  |
| +0 | 1:0 | [0..1] Direct MV Buffer (Write) - Cacheability Control | uint | 0=GTT entry, 1=Not in LLC or MLC, 2=In LLC but not MLC, 3=Both LLC and MLC |
| 35+ |  | *group: 34 entries of 32 bits each, starting at dword 35* |  |  |
| +0 | 31:0 | [0..33] POC List | uint |  |

### MFX_AVC_IMG_STATE

length 13 dwords, length bias 2, header dword `0x7100000b`, engine video

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 11:0 | DWord Length | uint | default 11 |
| 0 | 20:16 | SubOpcode B | uint | default 0 |
| 0 | 23:21 | SubOpcode A | uint | default 0 |
| 0 | 26:24 | Media Command Opcode | uint | default 1 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 15:0 | Frame Size | uint |  |
| 2 | 7:0 | Frame Width | uint |  |
| 2 | 23:16 | Frame Height | uint |  |
| 3 | 7:0 | Current Decoded Image Frame Store ID | uint |  |
| 3 | 9:8 | Image Structure | uint | 0=Frame Picture, 1=Top Field Picture, 3=Bottom Field Picture, 2=Invalid, not allowed |
| 3 | 10 | QM Present | bool |  |
| 3 | 12 | Monochrome PWT Decoding Mode | bool |  |
| 3 | 13 | Inter MB Conformance | bool |  |
| 3 | 14 | Intra MB Conformance | bool |  |
| 3 | 28:24 | Second Chroma QP Offset | uint |  |
| 4 | 0 | Field Picture | bool |  |
| 4 | 1 | MBAFF Mode | bool |  |
| 4 | 2 | Frame MB Only | bool |  |
| 4 | 3 | 8x8 IDCT Transform Mode | bool |  |
| 4 | 4 | Direct 8x8 Inference | bool |  |
| 4 | 5 | Constrained Intra Prediction | bool |  |
| 4 | 6 | Non-Reference Picture | bool |  |
| 4 | 7 | Entropy Coding | bool |  |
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
| 5 | 12 | Inter MB Force CBP to Zero Control | bool |  |
| 5 | 16 | Frame Size Rate Control | bool |  |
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
| 10 | 11:0 | Frame Bitrate Min | uint |  |
| 10 | 15 | Frame Bitrate Min Unit | uint |  |
| 10 | 27:16 | Frame Bitrate Max | uint |  |
| 10 | 31 | Frame Bitrate Max Unit | uint |  |
| 11 | 11:0 | Frame Bitrate Min Delta | uint |  |
| 11 | 27:16 | Frame Bitrate Max Delta | uint |  |

### MFX_AVC_QM_STATE

length 2 dwords, length bias 2, header dword `0x71010000`, engine video

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 11:0 | DWord Length | uint | default 0 |
| 0 | 20:16 | SubOpcode B | uint | default 1 |
| 0 | 23:21 | SubOpcode A | uint | default 0 |
| 0 | 26:24 | Media Command Opcode | uint | default 1 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 7:0 | QM List Present Flags for the current Slice | uint |  |
| 1 | 15:8 | Use built-in Default QM Flags for the current Slice | uint |  |
| 2+ |  | *group: 4 entries of 32 bits each, starting at dword 2* |  |  |
| +0 | 31:0 | [0..3] Luma4x4 Intra Weight Scale | uint |  |
| 6+ |  | *group: 4 entries of 32 bits each, starting at dword 6* |  |  |
| +0 | 31:0 | [0..3] Cb4x4 Intra Weight Scale | uint |  |
| 10+ |  | *group: 4 entries of 32 bits each, starting at dword 10* |  |  |
| +0 | 31:0 | [0..3] Cr4x4 Intra Weight Scale | uint |  |
| 14+ |  | *group: 4 entries of 32 bits each, starting at dword 14* |  |  |
| +0 | 31:0 | [0..3] Luma4x4 Inter Weight Scale | uint |  |
| 18+ |  | *group: 4 entries of 32 bits each, starting at dword 18* |  |  |
| +0 | 31:0 | [0..3] Cb4x4 Inter Weight Scale | uint |  |
| 22+ |  | *group: 4 entries of 32 bits each, starting at dword 22* |  |  |
| +0 | 31:0 | [0..3] Cr4x4 Inter Weight Scale | uint |  |
| 26+ |  | *group: 4 entries of 128 bits each, starting at dword 26* |  |  |
| +0-3 | 127:0 | [0..3] Luma8x8 Intra Weight Scale | uint |  |
| 42+ |  | *group: 4 entries of 128 bits each, starting at dword 42* |  |  |
| +0-3 | 127:0 | [0..3] Luma8x8 Inter Weight Scale | uint |  |

### MFX_AVC_REF_IDX_STATE

length 10 dwords, length bias 2, header dword `0x71040008`, engine video

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 11:0 | DWord Length | uint | default 8 |
| 0 | 20:16 | SubOpcode B | uint | default 4 |
| 0 | 23:21 | SubOpcode A | uint | default 0 |
| 0 | 26:24 | Media Command Opcode | uint | default 1 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 0 | Reference Picture List Select | uint |  |
| 2+ |  | *group: 32 entries of 8 bits each, starting at dword 2* |  |  |
| +0 | 7:0 | [0..31] Reference List Entry | uint |  |

### MFX_AVC_SLICE_STATE

length 10 dwords, length bias 2, header dword `0x71030008`, engine video

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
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
| 6 | 31 | Rate Control Counter Enable | bool |  |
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
| 10 | 3:0 | CV0 | uint |  |
| 10 | 7:4 | CV1 | uint |  |
| 10 | 11:8 | CV2 | uint |  |
| 10 | 15:12 | CV3 | uint |  |
| 10 | 19:16 | CV4 | uint |  |
| 10 | 23:20 | CV5 | uint |  |
| 10 | 27:24 | CV6 | uint |  |
| 10 | 31:28 | CV7 | uint |  |

### MFX_AVC_WEIGHTOFFSET_STATE

length 50 dwords, length bias 2, header dword `0x71050030`, engine video

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 11:0 | DWord Length | uint | default 48 |
| 0 | 20:16 | SubOpcode B | uint | default 5 |
| 0 | 23:21 | SubOpcode A | uint | default 0 |
| 0 | 26:24 | Media Command Opcode | uint | default 1 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 0 | Weight and Offset Select | uint | 0=L0 table, 1=L1 table |
| 2+ |  | *group: 96 entries of 32 bits each, starting at dword 2* |  |  |
| +0 | 31:0 | [0..95] Weight Offset | uint |  |

### MFX_BSP_BUF_BASE_ADDR_STATE

length 4 dwords, length bias 2, header dword `0x70040002`, engine video

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 11:0 | DWord Length | uint | default 2 |
| 0 | 20:16 | SubOpcode B | uint | default 4 |
| 0 | 23:21 | SubOpcode A | uint | default 0 |
| 0 | 26:24 | Media Command Opcode | uint | default 0 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 1:0 | BSP Row Store Scratch Buffer - Cacheability Control | uint | 0=GTT entry, 1=Not in LLC or MLC, 2=In LLC but not MLC, 3=Both LLC and MLC |
| 1 | 2 | BSP Row Store Scratch Buffer - Graphics Data Type | uint |  |
| 1 | 5:4 | BSD/MPC Row Store Scratch Buffer - Arbitration Priority Control | uint | 0=Highest priority, 1=Second highest priority, 2=Third highest priority, 3=Lowest priority |
| 1 | 31:6 | BSD/MPC Row Store Scratch Buffer - Address | address |  |
| 2 | 1:0 | MPR Row Store Scratch Buffer - Cacheability Control | uint | 0=GTT entry, 1=Not in LLC or MLC, 2=In LLC but not MLC, 3=Both LLC and MLC |
| 2 | 2 | MPR Row Store Scratch Buffer - Graphics Data Type | uint |  |
| 2 | 5:4 | MPR Row Store Scratch Buffer - Arbitration Priority Control | uint | 0=Highest priority, 1=Second highest priority, 2=Third highest priority, 3=Lowest priority |
| 2 | 31:6 | MPR Row Store Scratch Buffer - Address | address |  |
| 3 | 1:0 | Bitplane Read Buffer - Cacheability Control | uint | 0=GTT entry, 1=Not in LLC or MLC, 2=In LLC but not MLC, 3=Both LLC and MLC |
| 3 | 2 | Bitplane Read Buffer - Graphics Data Type | uint |  |
| 3 | 5:4 | Bitplane Read Buffer - Arbitration Priority Control | uint | 0=Highest priority, 1=Second highest priority, 2=Third highest priority, 3=Lowest priority |
| 3 | 31:6 | Bitplane Read Buffer - Address | address |  |

### MFX_IND_OBJ_BASE_ADDR_STATE

length 11 dwords, length bias 2, header dword `0x70030009`, engine video

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 11:0 | DWord Length | uint | default 9 |
| 0 | 20:16 | SubOpcode B | uint | default 3 |
| 0 | 23:21 | SubOpcode A | uint | default 0 |
| 0 | 26:24 | Media Command Opcode | uint | default 0 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 1:0 | MFX Indirect Bitstream Object - Cacheability Control | uint | 0=GTT entry, 1=Not in LLC or MLC, 2=In LLC but not MLC, 3=Both LLC and MLC |
| 1 | 2 | MFX Indirect Bitstream Object - Graphics Data Type | uint |  |
| 1 | 5:4 | MFX Indirect Bitstream Object - Arbitration Priority Control | uint | 0=Highest priority, 1=Second highest priority, 2=Third highest priority, 3=Lowest priority |
| 1 | 31:12 | MFX Indirect Bitstream Object - Address | address |  |
| 2 | 31:12 | MFX Indirect Bitstream Object - Access Upper Bound | address |  |
| 3 | 1:0 | MFX Indirect MV Object - Cacheability Control | uint | 0=GTT entry, 1=Not in LLC or MLC, 2=In LLC but not MLC, 3=Both LLC and MLC |
| 3 | 2 | MFX Indirect MV Object - Graphics Data Type | uint |  |
| 3 | 5:4 | MFX Indirect MV Object - Arbitration Priority Control | uint | 0=Highest priority, 1=Second highest priority, 2=Third highest priority, 3=Lowest priority |
| 3 | 31:12 | MFX Indirect MV Object - Address | address |  |
| 4 | 31:12 | MFX Indirect MV Object - Access Upper Bound | address |  |
| 5 | 1:0 | MFD Indirect IT-COEFF Object - Cacheability Control | uint | 0=GTT entry, 1=Not in LLC or MLC, 2=In LLC but not MLC, 3=Both LLC and MLC |
| 5 | 2 | MFD Indirect IT-COEFF Object - Graphics Data Type | uint |  |
| 5 | 5:4 | MFD Indirect IT-COEFF Object - Arbitration Priority Control | uint | 0=Highest priority, 1=Second highest priority, 2=Third highest priority, 3=Lowest priority |
| 5 | 31:12 | MFD Indirect IT-COEFF Object - Address | address |  |
| 6 | 31:12 | MFD Indirect IT-COEFF Object - Access Upper Bound | address |  |
| 7 | 1:0 | MFD Indirect IT-DBLK Object - Cacheability Control | uint | 0=GTT entry, 1=Not in LLC or MLC, 2=In LLC but not MLC, 3=Both LLC and MLC |
| 7 | 2 | MFD Indirect IT-DBLK Object - Graphics Data Type | uint |  |
| 7 | 5:4 | MFD Indirect IT-DBLK Object - Arbitration Priority Control | uint | 0=Highest priority, 1=Second highest priority, 2=Third highest priority, 3=Lowest priority |
| 7 | 31:12 | MFD Indirect IT-DBLK Object - Address | address |  |
| 8 | 31:12 | MFD Indirect IT-DBLK Object - Access Upper Bound | address |  |
| 9 | 1:0 | MFC Indirect PAK-BSE Object - Cacheability Control | uint | 0=GTT entry, 1=Not in LLC or MLC, 2=In LLC but not MLC, 3=Both LLC and MLC |
| 9 | 2 | MFC Indirect PAK-BSE Object - Graphics Data Type | uint |  |
| 9 | 5:4 | MFC Indirect PAK-BSE Object - Arbitration Priority Control | uint | 0=Highest priority, 1=Second highest priority, 2=Third highest priority, 3=Lowest priority |
| 9 | 31:12 | MFC Indirect PAK-BSE Object - Address | address |  |
| 10 | 31:12 | MFC Indirect PAK-BSE Object - Access Upper Bound | address |  |

### MFX_MPEG2_PIC_STATE

length 3 dwords, length bias 2, header dword `0x73000001`, engine video

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 11:0 | DWord Length | uint | default 1 |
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
| 2 | 10:0 | Picture Coding Type | uint | 1=MPEG_I_PICTURE, 2=MPEG_P_PICTURE, 3=MPEG_B_PICTURE |
| 3 | 7:0 | Frame Width In MBs | uint |  |
| 3 | 23:16 | Frame Height In MBs | uint |  |

### MFX_MPEG2_QM_STATE

length 18 dwords, length bias 2, header dword `0x73010010`, engine video

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 11:0 | DWord Length | uint | default 16 |
| 0 | 20:16 | SubOpcode B | uint | default 1 |
| 0 | 23:21 | SubOpcode A | uint | default 0 |
| 0 | 26:24 | Media Command Opcode | uint | default 3 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 0 | QM Type | uint | 0=MPEG_INTRA_QUANTIZER_MATRIX, 1=MPEG_NON_INTRA_QUANTIZER_MATRIX |
| 2+ |  | *group: 16 entries of 32 bits each, starting at dword 2* |  |  |
| +0 | 31:0 | [0..15] Quantizer Matrix | uint |  |

### MFX_PIPE_BUF_ADDR_STATE

length 24 dwords, length bias 2, header dword `0x70020016`, engine video

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 11:0 | DWord Length | uint | default 22 |
| 0 | 20:16 | SubOpcode B | uint | default 2 |
| 0 | 23:21 | SubOpcode A | uint | default 0 |
| 0 | 26:24 | Media Command Opcode | uint | default 0 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 1:0 | Pre Deblocking - Cacheability Control | uint | 0=GTT entry, 1=Not in LLC or MLC, 2=In LLC but not MLC, 3=Both LLC and MLC |
| 1 | 2 | Pre Deblocking - Graphics Data Type | uint |  |
| 1 | 5:4 | Pre Deblocking - Arbitration Priority Control | uint | 0=Highest priority, 1=Second highest priority, 2=Third highest priority, 3=Lowest priority |
| 1 | 31:6 | Pre Deblocking - Address | address |  |
| 2 | 1:0 | Post Deblocking - Cacheability Control | uint | 0=GTT entry, 1=Not in LLC or MLC, 2=In LLC but not MLC, 3=Both LLC and MLC |
| 2 | 2 | Post Deblocking - Graphics Data Type | uint |  |
| 2 | 5:4 | Post Deblocking - Arbitration Priority Control | uint | 0=Highest priority, 1=Second highest priority, 2=Third highest priority, 3=Lowest priority |
| 2 | 31:6 | Post Deblocking - Address | address |  |
| 3 | 1:0 | Original Uncompressed Picture Source - Cacheability Control | uint | 0=GTT entry, 1=Not in LLC or MLC, 2=In LLC but not MLC, 3=Both LLC and MLC |
| 3 | 2 | Original Uncompressed Picture Source - Graphics Data Type | uint |  |
| 3 | 5:4 | Original Uncompressed Picture Source - Arbitration Priority Control | uint | 0=Highest priority, 1=Second highest priority, 2=Third highest priority, 3=Lowest priority |
| 3 | 31:6 | Original Uncompressed Picture Source - Address | address |  |
| 4 | 1:0 | Stream-Out Data Destination - Cacheability Control | uint | 0=GTT entry, 1=Not in LLC or MLC, 2=In LLC but not MLC, 3=Both LLC and MLC |
| 4 | 2 | Stream-Out Data Destination - Graphics Data Type | uint |  |
| 4 | 5:4 | Stream-Out Data Destination - Arbitration Priority Control | uint | 0=Highest priority, 1=Second highest priority, 2=Third highest priority, 3=Lowest priority |
| 4 | 31:6 | Stream-Out Data Destination - Address | offset |  |
| 5 | 1:0 | Intra Row Store Scratch Buffer - Cacheability Control | uint | 0=GTT entry, 1=Not in LLC or MLC, 2=In LLC but not MLC, 3=Both LLC and MLC |
| 5 | 2 | Intra Row Store Scratch Buffer - Graphics Data Type | uint |  |
| 5 | 5:4 | Intra Row Store Scratch Buffer - Arbitration Priority Control | uint | 0=Highest priority, 1=Second highest priority, 2=Third highest priority, 3=Lowest priority |
| 5 | 31:6 | Intra Row Store Scratch Buffer - Address | address |  |
| 6 | 1:0 | Deblocking Filter Row Store Scratch Buffer - Cacheability Control | uint | 0=GTT entry, 1=Not in LLC or MLC, 2=In LLC but not MLC, 3=Both LLC and MLC |
| 6 | 2 | Deblocking Filter Row Store Scratch Buffer - Graphics Data Type | uint |  |
| 6 | 5:4 | Deblocking Filter Row Store Scratch Buffer - Arbitration Priority Control | uint | 0=Highest priority, 1=Second highest priority, 2=Third highest priority, 3=Lowest priority |
| 6 | 31:6 | Deblocking Filter Row Store Scratch Buffer - Address | address |  |
| 7+ |  | *group: 16 entries of 32 bits each, starting at dword 7* |  |  |
| +0 | 31:6 | [0..15] Reference Picture - Address | address |  |
| +0 | 5:4 | [0..15] Reference Picture - Arbitration Priority Control | uint | 0=Highest priority, 1=Second highest priority, 2=Third highest priority, 3=Lowest priority |
| +0 | 2 | [0..15] Reference Picture - Graphics Data Type | uint |  |
| +0 | 1:0 | [0..15] Reference Picture - Cacheability Control | uint | 0=GTT entry, 1=Not in LLC or MLC, 2=In LLC but not MLC, 3=Both LLC and MLC |
| 23 | 1:0 | MB Status Buffer - Cacheability Control | uint | 0=GTT entry, 1=Not in LLC or MLC, 2=In LLC but not MLC, 3=Both LLC and MLC |
| 23 | 2 | MB Status Buffer - Graphics Data Type | uint |  |
| 23 | 5:4 | MB Status Buffer - Arbitration Priority Control | uint | 0=Highest priority, 1=Second highest priority, 2=Third highest priority, 3=Lowest priority |
| 23 | 31:6 | MB Status Buffer - Address | address |  |

### MFX_PIPE_MODE_SELECT

length 4 dwords, length bias 2, header dword `0x70000002`, engine video

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 11:0 | DWord Length | uint | default 2 |
| 0 | 20:16 | SubOpcode B | uint | default 0 |
| 0 | 23:21 | SubOpcode A | uint | default 0 |
| 0 | 26:24 | Media Command Opcode | uint | default 0 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 1:0 | Standard Select | uint | 1=VC1, 2=AVC |
| 1 | 4 | Codec Select | uint | 0=Decode, 1=Encode |
| 1 | 5 | Stitch Mode | bool |  |
| 1 | 7 | ZLR TLB Prefetch Enable | bool |  |
| 1 | 8 | Pre Deblocking Output Enable | bool |  |
| 1 | 9 | Post Deblocking Output Enable | bool |  |
| 1 | 10 | Stream-Out Enable | bool |  |
| 1 | 16 | Decoder Mode Select | uint | 0=VLD Mode, 1=IT Mode |
| 2 | 0 | AVC ILDB Boundary Strength Calculation | uint | 0=Calculated only when post-filter is ON, 1=Calculated all the time |
| 2 | 1 | AVC Long Field MV | uint | 0=13 bits precision, 1=12 bits precision |
| 2 | 2 | AVC CABAC/CAVLC Decode Error Disable | uint | 0=Terminate, 1=Will not terminate |
| 2 | 3 | AVC Mbdata Error Disable | uint |  |
| 2 | 4 | AVC MV/POC Table Error Disable | uint | 0=Terminates, 1=Will not terminate |
| 2 | 6 | Clock Gate Enable at Slice-level | bool |  |
| 2 | 19 | Intra 8x8 Rounding | uint |  |
| 2 | 20 | Slice PB Rounding | uint |  |

### MFX_STATE_POINTER

length 2 dwords, length bias 2, header dword `0x70060000`, engine video

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 11:0 | DWord Length | uint | default 0 |
| 0 | 20:16 | SubOpcode B | uint | default 6 |
| 0 | 23:21 | SubOpcode A | uint | default 0 |
| 0 | 26:24 | Media Command Opcode | uint | default 0 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 1:0 | State Pointer Index | uint | 0=Indirect state pointer 0, 1=Indirect state pointer 1, 2=Indirect state pointer 2, 3=Indirect state pointer 3 |
| 1 | 31:5 | State Pointer | uint |  |

### MFX_SURFACE_STATE

length 6 dwords, length bias 2, header dword `0x60020004`, engine video

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 11:0 | DWord Length | uint | default 4 |
| 0 | 20:16 | SubOpcode B | uint | default 2 |
| 0 | 23:21 | SubOpcode A | uint | default 0 |
| 0 | 26:24 | Media Command Opcode | uint | default 0 |
| 0 | 28:27 | Pipeline | uint | default 0 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 2 | 1:0 | Cr(V)/Cb(U) Pixel Offset V Direction | uint |  |
| 2 | 18:6 | Width | uint |  |
| 2 | 31:19 | Height | uint |  |
| 3 | 0 | Tile Walk | uint | 0=XMAJOR, 1=YMAJOR |
| 3 | 1 | Tiled Surface | bool |  |
| 3 | 2 | Half Pitch for Chroma | bool |  |
| 3 | 19:3 | Surface Pitch | uint |  |
| 3 | 27 | Interleave Chroma | bool |  |
| 3 | 31:28 | Surface Format | uint | 0=YCRCB_NORMAL, 1=YCRCB_SWAPUVY, 2=YCRCB_SWAPUV, 3=YCRCB_SWAPY, 4=PLANAR_420_8, 5=PLANAR_411_8, 6=PLANAR_422_8, 7=STMM_DN_STATISTICS, 8=R10G10B10A2_UNORM, 9=R8G8B8A8_UNORM, 10=R8B8_UNORM (CrCb), 11=R8_UNORM (Cr/Cb), 12=Y8_UNORM |
| 4 | 12:0 | Y Offset for U(Cb) | uint |  |
| 4 | 28:16 | X Offset for U(Cb) | uint |  |
| 5 | 12:0 | Y Offset for V(Cr) | uint |  |
| 5 | 28:16 | X Offset for V(Cr) | uint |  |

### MFX_VC1_DIRECTMODE_STATE

length 3 dwords, length bias 2, header dword `0x72020001`, engine video

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 11:0 | DWord Length | uint | default 1 |
| 0 | 20:16 | SubOpcode B | uint | default 2 |
| 0 | 23:21 | SubOpcode A | uint | default 0 |
| 0 | 26:24 | Media Command Opcode | uint | default 2 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 1:0 | Direct MV Write Buffer - Cacheability Control | uint | 0=GTT entry, 1=Not in in LLC or MLC, 2=In LLC but not MLC, 3=Both LLC and MLC |
| 1 | 2 | Direct MV Write Buffer - Graphics Data Type | uint |  |
| 1 | 5:4 | Direct MV Write Buffer - Arbitration Priority Control | uint | 0=Highest Priority, 1=Second highest priority, 2=Third highest priority, 3=Lowest Priority |
| 1 | 31:6 | Direct MV Write Buffer - Address | address |  |
| 2 | 1:0 | Direct MV Read Buffer - Cacheability Control | uint | 0=GTT entry, 1=Not in LLC or MLC, 2=In LLC but not MLC, 3=Both LLC and MLC |
| 2 | 2 | Direct MV Read Buffer - Graphics Data Type | uint |  |
| 2 | 5:4 | Direct MV Read Buffer - Arbitration Priority Control | uint | 0=Highest priority, 1=Second highest priority, 2=Third highest priority, 3=Lowest priority |
| 2 | 31:6 | Direct MV Read Buffer - Address | address |  |

### MFX_VC1_PIC_STATE

length 6 dwords, length bias 2, header dword `0x72000004`, engine video

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 11:0 | DWord Length | uint | default 4 |
| 0 | 20:16 | SubOpcode B | uint | default 0 |
| 0 | 23:21 | SubOpcode A | uint | default 0 |
| 0 | 26:24 | Media Command Opcode | uint | default 2 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 7:0 | Picture Width in MBs | uint |  |
| 1 | 23:16 | Picture Height in MBs | uint |  |
| 2 | 1:0 | Frame Coding Mode | uint | 0=Progressive Frame Picture, 1=Interlaced Frame Picture, 2=Field Picture with Top Field First, 3=Field Picture with Bottom Field First |
| 2 | 4:2 | Picture Type | uint |  |
| 2 | 5 | Second Field | bool |  |
| 2 | 7:6 | CONDOVER | uint |  |
| 2 | 8 | PQ Uniform | bool |  |
| 2 | 9 | Half QP | uint |  |
| 2 | 11:10 | Alternative PQ Configuration | uint |  |
| 2 | 15:12 | Alternative PQ Edge Mask | uint |  |
| 2 | 20:16 | PQ Value | uint |  |
| 2 | 21 | Implicit Quantizer | bool |  |
| 2 | 22 | Overlap Smoothing Enable | bool |  |
| 2 | 23 | Loop Filter Enable | bool |  |
| 2 | 28:24 | Alternative PQ Value | uint |  |
| 2 | 29 | Concealment Enable | bool |  |
| 2 | 31 | Sync Marker | bool |  |
| 3 | 4:0 | FRFD Reference Distance | uint |  |
| 3 | 5 | Number of References | uint | 0=One field referenced, 1=Two fields referenced |
| 3 | 6 | Reference Field Picture Polarity | uint | 0=Top (even) Field, 1=Bottom (odd) Field |
| 3 | 9:8 | Unified MV Mode | uint | 3=1-MV half-pel bilinear, 1=1-MV, 2=1-MV half-pel, 0=Mixed MV |
| 3 | 10 | Fast UV Motion Compensation | uint | 0=No Rounding, 1=Quarter-Pel offsets to Half/Full pel positions |
| 3 | 11 | Four MV Switch | uint | 0=Only 1-MV, 1=1, 2, or 4 MVs |
| 3 | 13:12 | Extended MV Range | uint |  |
| 3 | 15:14 | Extended DMV Range | uint |  |
| 3 | 16 | FIELDTX Raw | bool |  |
| 3 | 17 | ACPRED Raw | bool |  |
| 3 | 18 | OVERFLAGS Raw | bool |  |
| 3 | 19 | DIRECTMB Raw | bool |  |
| 3 | 20 | SKIPMB Raw | bool |  |
| 3 | 21 | MVTYPEMB Raw | bool |  |
| 3 | 22 | FORWARDMB Raw | bool |  |
| 3 | 23 | Bitplane Buffer Present | bool |  |
| 4 | 2:0 | Coded Block Pattern Table | uint |  |
| 4 | 3 | Intra Transform DC Table | uint |  |
| 4 | 5:4 | Picture-level Transform Chroma AC Coding Set Index | uint |  |
| 4 | 7:6 | Picture-level Transform Luma AC Coding Set Index | uint |  |
| 4 | 10:8 | MB Mode Table | uint |  |
| 4 | 11 | MB Transform Type | uint |  |
| 4 | 13:12 | Picture-level Transform Type | uint | 0=8x8 Transform, 1=8x4 Transform, 2=4x8 Transform, 3=4x4 Transform |
| 4 | 17:16 | 2-MV Block Pattern Table | uint |  |
| 4 | 19:18 | 4-MV Block Pattern Table | uint |  |
| 4 | 22:20 | MV Table | uint |  |
| 4 | 31:24 | Scale Factor | uint |  |
| 5 | 7:0 | Bitplane Buffer Pitch | uint |  |
| 5 | 12:8 | BRFD Reference Distance | uint |  |
| 5 | 13 | DMV Surface Valid | bool |  |

### MFX_VC1_PRED_PIPE_STATE

length 4 dwords, length bias 2, header dword `0x72010002`, engine video

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 11:0 | DWord Length | uint | default 2 |
| 0 | 20:16 | SubOpcode B | uint | default 1 |
| 0 | 23:21 | SubOpcode A | uint | default 0 |
| 0 | 26:24 | Media Command Opcode | uint | default 2 |
| 0 | 28:27 | Pipeline | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 3:2 | VC1 Profile | uint | 0=Simple Profile, 1=Main Profile, 2=Advanced Profile |
| 1 | 4 | Interpolation Rounder Control | uint |  |
| 1 | 11:8 | Reference Frame Boundary Replication Mode | uint | 0=Progressive Frame Replication, 1=Interlace Frame Replication |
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
| 6 | 1:0 | Vin Intensity Compensation Single Backward Enable | uint |  |
| 6 | 3:2 | Vin Intensity Compensation Single Forward Enable | uint |  |
| 6 | 5:4 | Vin Intensity Compensation Double Backward Enable | uint |  |
| 6 | 7:6 | Vin Intensity Compensation Double Forward Enable | uint |  |
| 6 | 16 | Range Reduction | bool |  |
| 6 | 17 | Range Reduction Scale | uint |  |
| 6 | 18 | Fast UV Compensation | bool |  |
| 6 | 20:19 | MV Mode | uint | 0=Half-pel bicubic, 1=Quarter-pel bicubic |

### MFX_WAIT

length 1 dwords, length bias 1, header dword `0x68000000`, engine video

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 5:0 | DWord Length | uint | default 0 |
| 0 | 8 | MFX Sync Control Flag | bool |  |
| 0 | 26:16 | SubOpcode | uint | default 0 |
| 0 | 28:27 | Command Subtype | uint | default 1 |
| 0 | 31:29 | Command Type | uint | default 3 |

### MI_ARB_CHECK

length 1 dwords, length bias 1, header dword `0x02800000`

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 28:23 | MI Command Opcode | uint | default 5 |
| 0 | 31:29 | Command Type | uint | default 0 |

### MI_ARB_ON_OFF

length 1 dwords, length bias 1, header dword `0x04000000`

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 0 | Arbitration Enable | bool |  |
| 0 | 28:23 | MI Command Opcode | uint | default 8 |
| 0 | 31:29 | Command Type | uint | default 0 |

### MI_BATCH_BUFFER_END

length 1 dwords, length bias 1, header dword `0x05000000`

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 28:23 | MI Command Opcode | uint | default 10 |
| 0 | 31:29 | Command Type | uint | default 0 |

### MI_BATCH_BUFFER_START

length 2 dwords, length bias 2, header dword `0x18800000`

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 7:0 | DWord Length | uint | default 0 |
| 0 | 8 | Address Space Indicator | uint | 0=GGTT, 1=PPGTT |
| 0 | 11 | Clear Command Buffer Enable | bool |  |
| 0 | 28:23 | MI Command Opcode | uint | default 49 |
| 0 | 31:29 | Command Type | uint | default 0 |
| 1 | 31:2 | Batch Buffer Start Address | address |  |

### MI_CLFLUSH

variable length, length bias 2, header dword `0x13800000`, engine render

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 5:0 | DWord Length | uint | default 0 |
| 0 | 22 | Use Global GTT | bool |  |
| 0 | 28:23 | MI Command Opcode | uint | default 39 |
| 0 | 31:29 | Command Type | uint | default 0 |
| 1 | 11:6 | Starting Cacheline Offset | uint |  |
| 1 | 31:12 | Page Base Address | address |  |
| 2+ |  | *group: variable count of 32 bits each, starting at dword 2* |  |  |
| +0 | 31:0 | [n] DW Representing a Half Cache Line | uint |  |

### MI_CONDITIONAL_BATCH_BUFFER_END

length 2 dwords, length bias 2, header dword `0x1b000000`

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 7:0 | DWord Length | uint | default 0 |
| 0 | 21 | Compare Semaphore | uint | default 0 |
| 0 | 22 | Use Global GTT | bool |  |
| 0 | 28:23 | MI Command Opcode | uint | default 54 |
| 0 | 31:29 | Command Type | uint | default 0 |
| 1 | 31:0 | Compare Data Dword | uint |  |
| 2 | 31:3 | Compare Address | address |  |

### MI_FLUSH

length 1 dwords, length bias 1, header dword `0x02000000`, engine render

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 1 | State/Instruction Cache Invalidate | uint | 0=Don't Invalidate, 1=Invalidate |
| 0 | 2 | Render Cache Flush Inhibit | uint | 0=Flush, 1=Don't Flush |
| 0 | 3 | Global Snapshot Count Reset | uint | 0=Don't Reset, 1=Reset |
| 0 | 4 | Generic Media State Clear | bool |  |
| 0 | 5 | Indirect State Pointers Disable | bool |  |
| 0 | 28:23 | MI Command Opcode | uint | default 4 |
| 0 | 31:29 | Command Type | uint | default 0 |

### MI_FLUSH_DW

length 4 dwords, length bias 2, header dword `0x13000002`, engine video

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 5:0 | DWord Length | uint | default 2 |
| 0 | 7 | Video Pipeline Cache Invalidate | bool |  |
| 0 | 8 | Notify Enable | bool |  |
| 0 | 15:14 | Post-Sync Operation | uint |  |
| 0 | 17 | Synchronize GFDT Surface | bool |  |
| 0 | 18 | TLB Invalidate | bool |  |
| 0 | 21 | Store Data Index | bool |  |
| 0 | 28:23 | MI Command Opcode | uint | default 38 |
| 0 | 31:29 | Command Type | uint | default 0 |
| 1 | 2 | Destination Address Type | uint | 0=PPGTT, 1=GGTT |
| 1 | 31:3 | Address | address |  |
| 2+ |  | *group: 2 entries of 32 bits each, starting at dword 2* |  |  |
| +0 | 31:0 | [0..1] Immediate Data | uint |  |

### MI_LOAD_REGISTER_IMM

length 3 dwords, length bias 2, header dword `0x11000001`

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 7:0 | DWord Length | uint | default 1 |
| 0 | 11:8 | Byte Write Disables | uint |  |
| 0 | 28:23 | MI Command Opcode | uint | default 34 |
| 0 | 31:29 | Command Type | uint | default 0 |
| 1 | 22:2 | Register Offset | offset |  |
| 2 | 31:0 | Data DWord | uint |  |
| 3+ |  | *group: variable count of 64 bits each, starting at dword 3* |  |  |
| +0 | 22:2 | [n] Register Offset | offset |  |
| +1 | 31:0 | [n] Data DWord | uint |  |

### MI_LOAD_SCAN_LINES_EXCL

length 2 dwords, length bias 2, header dword `0x09800000`, engine render

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 5:0 | DWord Length | uint | default 0 |
| 0 | 21:19 | Display (Plane) Select | uint | 0=Display Plane A, 1=Display Plane B, 4=Display Plane C |
| 0 | 28:23 | MI Command Opcode | uint | default 19 |
| 0 | 31:29 | Command Type | uint | default 0 |
| 1 | 12:0 | End Scan Line Number | uint |  |
| 1 | 28:16 | Start Scan Line Number | uint |  |

### MI_NOOP

length 1 dwords, length bias 1, header dword `0x00000000`

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 21:0 | Identification Number | uint |  |
| 0 | 22 | Identification Number Register Write Enable | bool |  |
| 0 | 28:23 | MI Command Opcode | uint | default 0 |
| 0 | 31:29 | Command Type | uint | default 0 |

### MI_REPORT_HEAD

length 1 dwords, length bias 1, header dword `0x03800000`

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 28:23 | MI Command Opcode | uint | default 7 |
| 0 | 31:29 | Command Type | uint | default 0 |

### MI_SEMAPHORE_MBOX

length 3 dwords, length bias 2, header dword `0x0b000001`

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 7:0 | DWord Length | uint | default 1 |
| 0 | 17:16 | Register Select | uint | 0=RVSYNC, 2=RBSYNC, 3=Use General Register Select |
| 0 | 28:23 | MI Command Opcode | uint | default 22 |
| 0 | 31:29 | Command Type | uint | default 0 |
| 1 | 31:0 | Semaphore Data Dword | uint |  |

### MI_SET_CONTEXT

length 2 dwords, length bias 2, header dword `0x0c000000`, engine render

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 7:0 | DWord Length | uint | default 0 |
| 0 | 28:23 | MI Command Opcode | uint | default 24 |
| 0 | 31:29 | Command Type | uint | default 0 |
| 1 | 0 | Restore Inhibit | uint |  |
| 1 | 1 | Force Restore | uint |  |
| 1 | 2 | Extended State Restore Enable | bool |  |
| 1 | 3 | Extended State Save Enable | bool |  |
| 1 | 8 | Reserved, Must be 1 | uint |  |
| 1 | 9 | HD DVD Context | bool |  |
| 1 | 31:12 | Logical Context Address | address |  |

### MI_STORE_DATA_IMM

length 4 dwords, length bias 2, header dword `0x10000002`

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 5:0 | DWord Length | uint | default 2 |
| 0 | 22 | Use Global GTT | bool |  |
| 0 | 28:23 | MI Command Opcode | uint | default 32 |
| 0 | 31:29 | Command Type | uint | default 0 |
| 2 | 0 | Core Mode Enable | uint |  |
| 2 | 31:2 | Address | address |  |
| 3-4 | 63:0 | Immediate Data | uint |  |

### MI_STORE_DATA_INDEX

length 3 dwords, length bias 2, header dword `0x10800001`

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 7:0 | DWord Length | uint | default 1 |
| 0 | 28:23 | MI Command Opcode | uint | default 33 |
| 0 | 31:29 | Command Type | uint | default 0 |
| 1 | 11:2 | Offset | uint |  |
| 2 | 31:0 | Data DWord 0 | uint |  |
| 3 | 31:0 | Data DWord 1 | uint |  |

### MI_STORE_REGISTER_MEM

length 3 dwords, length bias 2, header dword `0x12000001`

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 7:0 | DWord Length | uint | default 1 |
| 0 | 22 | Use Global GTT | bool |  |
| 0 | 28:23 | MI Command Opcode | uint | default 36 |
| 0 | 31:29 | Command Type | uint | default 0 |
| 1 | 22:2 | Register Address | offset |  |
| 2 | 31:2 | Memory Address | address |  |

### MI_SUSPEND_FLUSH

length 1 dwords, length bias 1, header dword `0x05800000`

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 0 | Suspend Flush | bool |  |
| 0 | 28:23 | MI Command Opcode | uint | default 11 |
| 0 | 31:29 | Command Type | uint | default 0 |

### MI_URB_CLEAR

length 2 dwords, length bias 2, header dword `0x0c800000`, engine render

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 7:0 | DWord Length | uint | default 0 |
| 0 | 28:23 | MI Command Opcode | uint | default 25 |
| 0 | 31:29 | Command Type | uint | default 0 |
| 1 | 13:0 | URB Address | offset |  |
| 1 | 28:16 | URB Clear Length | uint |  |

### MI_USER_INTERRUPT

length 1 dwords, length bias 1, header dword `0x01000000`

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 28:23 | MI Command Opcode | uint | default 2 |
| 0 | 31:29 | Command Type | uint | default 0 |

### MI_WAIT_FOR_EVENT

length 1 dwords, length bias 1, header dword `0x01800000`, engine render, blitter, video

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 0 | Display Pipe A Scan Line Wait Enable | bool |  |
| 0 | 1 | Display Plane A Flip Pending Wait Enable | bool |  |
| 0 | 2 | Display Sprite A Flip Pending Wait Enable | bool |  |
| 0 | 3 | Display Pipe A Vertical Blank Wait Enable | bool |  |
| 0 | 5 | Display Pipe A Horizontal Blank Wait Enable | bool |  |
| 0 | 8 | Display Pipe B Scan Line Wait Enable | bool |  |
| 0 | 9 | Display Plane B Flip Pending Wait Enable | bool |  |
| 0 | 10 | Display Sprite B Flip Pending Wait Enable | bool |  |
| 0 | 11 | Display Pipe B Vertical Blank Wait Enable | bool |  |
| 0 | 13 | Display Pipe B Horizontal Blank Wait Enable | bool |  |
| 0 | 19:16 | Condition Code Wait Select | uint | 0=Not enabled |
| 0 | 28:23 | MI Command Opcode | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 0 |

### PIPELINE_SELECT

length 1 dwords, length bias 1, header dword `0x69040000`, engine render

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 1:0 | Pipeline Selection | uint | 0=3D, 1=Media |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 4 |
| 0 | 26:24 | 3D Command Opcode | uint | default 1 |
| 0 | 28:27 | Command SubType | uint | default 1 |
| 0 | 31:29 | Command Type | uint | default 3 |

### PIPE_CONTROL

length 5 dwords, length bias 2, header dword `0x7a000003`, engine render

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 7:0 | DWord Length | uint | default 3 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 0 |
| 0 | 26:24 | 3D Command Opcode | uint | default 2 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 0 | Depth Cache Flush Enable | bool |  |
| 1 | 1 | Stall At Pixel Scoreboard | bool |  |
| 1 | 2 | State Cache Invalidation Enable | bool |  |
| 1 | 3 | Constant Cache Invalidation Enable | bool |  |
| 1 | 4 | VF Cache Invalidation Enable | bool |  |
| 1 | 8 | Notify Enable | bool |  |
| 1 | 9 | Indirect State Pointers Disable | bool |  |
| 1 | 10 | Texture Cache Invalidation Enable | bool |  |
| 1 | 11 | Instruction Cache Invalidate Enable | bool |  |
| 1 | 12 | Render Target Cache Flush Enable | bool |  |
| 1 | 13 | Depth Stall Enable | bool |  |
| 1 | 15:14 | Post Sync Operation | uint | 0=No Write, 1=Write Immediate Data, 2=Write PS Depth Count, 3=Write Timestamp |
| 1 | 16 | Generic Media State Clear | bool |  |
| 1 | 17 | Synchronize GFDT Surface | bool |  |
| 1 | 18 | TLB Invalidate | bool |  |
| 1 | 19 | Global Snapshot Count Reset | bool |  |
| 1 | 20 | Command Streamer Stall Enable | bool |  |
| 1 | 21 | Store Data Index | uint |  |
| 2 | 2 | Destination Address Type | uint | 1=GGTT |
| 2 | 31:3 | Address | address |  |
| 3-4 | 63:0 | Immediate Data | uint |  |

### STATE_BASE_ADDRESS

length 10 dwords, length bias 2, header dword `0x61010008`, engine render

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 7:0 | DWord Length | uint | default 8 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 1 |
| 0 | 26:24 | 3D Command Opcode | uint | default 1 |
| 0 | 28:27 | Command SubType | uint | default 0 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 0 | General State Base Address Modify Enable | bool |  |
| 1 | 3 | Stateless Data Port Access Force Write Thru | uint |  |
| 1 | 7:4 | Stateless Data Port Access MOCS | uint |  |
| 1 | 11:8 | General State MOCS | uint |  |
| 1 | 31:12 | General State Base Address | address |  |
| 2 | 0 | Surface State Base Address Modify Enable | bool |  |
| 2 | 11:8 | Surface State MOCS | uint |  |
| 2 | 31:12 | Surface State Base Address | address |  |
| 3 | 0 | Dynamic State Base Address Modify Enable | bool |  |
| 3 | 11:8 | Dynamic State MOCS | uint |  |
| 3 | 31:12 | Dynamic State Base Address | address |  |
| 4 | 0 | Indirect Object Base Address Modify Enable | bool |  |
| 4 | 11:8 | Indirect Object MOCS | uint |  |
| 4 | 31:12 | Indirect Object Base Address | address |  |
| 5 | 0 | Instruction Base Address Modify Enable | bool |  |
| 5 | 11:8 | Instruction MOCS | uint |  |
| 5 | 31:12 | Instruction Base Address | address |  |
| 6 | 0 | General State Access Upper Bound Modify Enable | bool |  |
| 6 | 31:12 | General State Access Upper Bound | address |  |
| 7 | 0 | Dynamic State Access Upper Bound Modify Enable | bool |  |
| 7 | 31:12 | Dynamic State Access Upper Bound | address |  |
| 8 | 0 | Indirect Object Access Upper Bound Modify Enable | bool |  |
| 8 | 31:12 | Indirect Object Access Upper Bound | address |  |
| 9 | 0 | Instruction Access Upper Bound Modify Enable | bool |  |
| 9 | 31:12 | Instruction Access Upper Bound | address |  |

### STATE_PREFETCH

length 2 dwords, length bias 2, header dword `0x60030000`, engine render

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 7:0 | DWord Length | uint | default 0 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 3 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 0 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 2:0 | Prefetch Count | uint |  |
| 1 | 31:6 | Prefetch Pointer | address |  |

### STATE_SIP

length 2 dwords, length bias 2, header dword `0x61020000`, engine render

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 7:0 | DWord Length | uint | default 0 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 2 |
| 0 | 26:24 | 3D Command Opcode | uint | default 1 |
| 0 | 28:27 | Command SubType | uint | default 0 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 31:4 | System Instruction Pointer | offset |  |

## Blitter instructions (from the Ironlake description)

The Sandy Bridge description file leaves these out, but the blitter engine accepts the same encodings (the kernel header
`drivers/gpu/drm/i915/gt/intel_gpu_commands.h` lists the same opcodes without a generation limit). On Sandy Bridge they must be
placed in the blitter ring (BCS), not the render ring. The Sandy Bridge PRM (Vol. 1 Part 5) defines the same layouts; every blitter
command, with the Sandy Bridge additions (Y tiling through BCS_SWCTRL), is in [Gen6SandyBridge.Blitter.md](Gen6SandyBridge.Blitter.md).

### XY_COLOR_BLT

length 6 dwords, length bias 2, header dword `0x54000004`, engine render

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 7:0 | DWord Length | uint | default 4 |
| 0 | 11 | Tiling Enable | bool |  |
| 0 | 21:20 | 32bpp Byte Mask | uint |  |
| 0 | 28:22 | 2D Command Opcode | uint | default 80 |
| 0 | 31:29 | Command Type | uint | default 2 |
| 1 | 15:0 | Destination Pitch | int |  |
| 1 | 23:16 | Raster Operation | uint |  |
| 1 | 26:24 | Color Depth | uint | 0=8 bit, 1=565, 2=1555, 3=32 bit |
| 1 | 30 | Clipping Enabled | bool |  |
| 2 | 15:0 | Destination X1 Coordinate | int |  |
| 2 | 31:16 | Destination Y1 Coordinate | int |  |
| 3 | 15:0 | Destination X2 Coordinate | int |  |
| 3 | 31:16 | Destination Y2 Coordinate | int |  |
| 4 | 31:0 | Destination Base Address | address |  |
| 5 | 31:0 | Solid Pattern Color | int |  |

### XY_SETUP_BLT

length 8 dwords, length bias 2, header dword `0x40400006`, engine blitter

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 7:0 | DWord Length | uint | default 6 |
| 0 | 11 | Tiling Enable | bool |  |
| 0 | 21:20 | 32bpp Byte Mask | uint |  |
| 0 | 28:22 | 2D Command Opcode | uint | default 1 |
| 0 | 31:29 | Command Type | uint | default 2 |
| 1 | 15:0 | Destination Pitch | int |  |
| 1 | 23:16 | Raster Operation | uint |  |
| 1 | 25:24 | Color Depth | uint | 0=8 bit, 1=565, 2=1555, 3=32 bit |
| 1 | 28 | Mono Source Transparency Mode | bool |  |
| 1 | 30 | Clipping Enabled | bool |  |
| 2 | 15:0 | ClipRect X1 Coordinate | int |  |
| 2 | 31:16 | ClipRect Y1 Coordinate | int |  |
| 3 | 15:0 | ClipRect X2 Coordinate | int |  |
| 3 | 31:16 | ClipRect Y2 Coordinate | int |  |
| 4 | 31:0 | Destination Base Address | address |  |
| 5 | 31:0 | Background Color | uint |  |
| 6 | 31:0 | Foreground Color | uint |  |
| 7 | 31:0 | Pattern Base Address | uint |  |

### XY_SRC_COPY_BLT

length 8 dwords, length bias 2, header dword `0x54c00006`, engine render

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 7:0 | DWord Length | uint | default 6 |
| 0 | 11 | Destination Tiling Enable | bool |  |
| 0 | 15 | Source Tiling Enable | bool |  |
| 0 | 21:20 | 32bpp Byte Mask | uint |  |
| 0 | 28:22 | 2D Command Opcode | uint | default 83 |
| 0 | 31:29 | Command Type | uint | default 2 |
| 1 | 15:0 | Destination Pitch | int |  |
| 1 | 23:16 | Raster Operation | uint |  |
| 1 | 26:24 | Color Depth | uint | 0=8 bit, 1=565, 2=1555, 3=32 bit |
| 1 | 30 | Clipping Enabled | bool |  |
| 2 | 15:0 | Destination X1 Coordinate | int |  |
| 2 | 31:16 | Destination Y1 Coordinate | int |  |
| 3 | 15:0 | Destination X2 Coordinate | int |  |
| 3 | 31:16 | Destination Y2 Coordinate | int |  |
| 4 | 31:0 | Destination Base Address | address |  |
| 5 | 15:0 | Source X1 Coordinate | int |  |
| 5 | 31:16 | Source Y1 Coordinate | int |  |
| 6 | 15:0 | Source Pitch | int |  |
| 7 | 31:0 | Source Base Address | address |  |

