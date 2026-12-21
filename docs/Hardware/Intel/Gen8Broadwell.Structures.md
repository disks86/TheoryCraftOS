# Intel Gen8 (Broadwell, Cherry Trail/Braswell): structures, enumerations and genxml registers

Companion to [Gen8Broadwell.md](Gen8Broadwell.md). Generated from Mesa `src/intel/genxml/gen80.xml` with its import chain resolved (see
[Gen8Broadwell.Commands.md](Gen8Broadwell.Commands.md) for how to read the tables). It holds the enumerations, the indirect state
structures (reached through pointers in commands or through binding tables) and the registers that genxml describes. The register
list here is only the subset user-mode drivers load with MI_LOAD_REGISTER_IMM or read back; the full register reference of the driver
is in the main document. For structures the DW column counts from the start of the structure.

## Enumerations

| Enumeration | Prefix | Values |
|:--|:--|:--|
| 3D_Color_Buffer_Blend_Factor | BLENDFACTOR | 1=ONE, 2=SRC_COLOR, 3=SRC_ALPHA, 4=DST_ALPHA, 5=DST_COLOR, 6=SRC_ALPHA_SATURATE, 7=CONST_COLOR, 8=CONST_ALPHA, 9=SRC1_COLOR, 10=SRC1_ALPHA, 17=ZERO, 18=INV_SRC_COLOR, 19=INV_SRC_ALPHA, 20=INV_DST_ALPHA, 21=INV_DST_COLOR, 23=INV_CONST_COLOR, 24=INV_CONST_ALPHA, 25=INV_SRC1_COLOR, 26=INV_SRC1_ALPHA |
| 3D_Color_Buffer_Blend_Function | BLENDFUNCTION | 0=ADD, 1=SUBTRACT, 2=REVERSE_SUBTRACT, 3=MIN, 4=MAX |
| 3D_Compare_Function | COMPAREFUNCTION | 0=ALWAYS, 1=NEVER, 2=LESS, 3=EQUAL, 4=LEQUAL, 5=GREATER, 6=NOTEQUAL, 7=GEQUAL |
| 3D_Logic_Op_Function | LOGICOP | 0=CLEAR, 1=NOR, 2=AND_INVERTED, 3=COPY_INVERTED, 4=AND_REVERSE, 5=INVERT, 6=XOR, 7=NAND, 8=AND, 9=EQUIV, 10=NOOP, 11=OR_INVERTED, 12=COPY, 13=OR_REVERSE, 14=OR, 15=SET |
| 3D_Prim_Topo_Type | 3DPRIM | 1=POINTLIST, 2=LINELIST, 3=LINESTRIP, 4=TRILIST, 5=TRISTRIP, 6=TRIFAN, 7=QUADLIST, 8=QUADSTRIP, 9=LINELIST_ADJ, 10=LINESTRIP_ADJ, 11=TRILIST_ADJ, 12=TRISTRIP_ADJ, 13=TRISTRIP_REVERSE, 14=POLYGON, 15=RECTLIST, 16=LINELOOP, 17=POINTLIST _BF, 18=LINESTRIP_CONT, 19=LINESTRIP_BF, 20=LINESTRIP_CONT_BF, 22=TRIFAN_NOSTIPPLE, 32=PATCHLIST_1, 33=PATCHLIST_2, 34=PATCHLIST_3, 35=PATCHLIST_4, 36=PATCHLIST_5, 37=PATCHLIST_6, 38=PATCHLIST_7, 39=PATCHLIST_8, 40=PATCHLIST_9, 41=PATCHLIST_10, 42=PATCHLIST_11, 43=PATCHLIST_12, 44=PATCHLIST_13, 45=PATCHLIST_14, 46=PATCHLIST_15, 47=PATCHLIST_16, 48=PATCHLIST_17, 49=PATCHLIST_18, 50=PATCHLIST_19, 51=PATCHLIST_20, 52=PATCHLIST_21, 53=PATCHLIST_22, 54=PATCHLIST_23, 55=PATCHLIST_24, 56=PATCHLIST_25, 57=PATCHLIST_26, 58=PATCHLIST_27, 59=PATCHLIST_28, 60=PATCHLIST_29, 61=PATCHLIST_30, 62=PATCHLIST_31, 63=PATCHLIST_32 |
| 3D_Stencil_Operation | STENCILOP | 0=KEEP, 1=ZERO, 2=REPLACE, 3=INCRSAT, 4=DECRSAT, 5=INCR, 6=DECR, 7=INVERT |
| 3D_Vertex_Component_Control | VFCOMP | 0=NOSTORE, 1=STORE_SRC, 2=STORE_0, 3=STORE_1_FP, 4=STORE_1_INT, 7=STORE_PID |
| Clear Color |  | 0=CC_ZERO, 1=CC_ONE |
| Shader Channel Select | SCS | 0=ZERO, 1=ONE, 4=RED, 5=GREEN, 6=BLUE, 7=ALPHA |
| Texture Coordinate Mode | TCM | 0=WRAP, 1=MIRROR, 2=CLAMP, 3=CUBE, 4=CLAMP_BORDER, 5=MIRROR_ONCE, 6=HALF_BORDER |
| WRAP_SHORTEST_ENABLE | WSE | 1=X, 2=Y, 3=XY, 4=Z, 5=XZ, 6=YZ, 7=XYZ, 8=W, 9=XW, 10=YW, 11=XYW, 12=ZW, 13=XZW, 14=YZW, 15=XYZW |

## Structures

| Structure | Length (DW) |
|:--|--:|
| 3DSTATE_CONSTANT_BODY | 10 |
| BINDING_TABLE_EDIT_ENTRY | 1 |
| BINDING_TABLE_STATE | 1 |
| BLEND_STATE | 1 |
| BLEND_STATE_ENTRY | 2 |
| CC_VIEWPORT | 2 |
| COLOR_CALC_STATE | 6 |
| FILTER_COEFFICIENT | 1 |
| GATHER_CONSTANT_ENTRY | 1 |
| INLINE_DATA_DESCRIPTION_FOR_MFD_AVC_BSD_OBJECT | 3 |
| INTERFACE_DESCRIPTOR_DATA | 8 |
| MEMORYADDRESSATTRIBUTES | 1 |
| MEMORY_OBJECT_CONTROL_STATE | 1 |
| MEMORY_OBJECT_CONTROL_STATE_CHV | 1 |
| MFD_MPEG2_BSD_OBJECT_INLINE_DATA_DESCRIPTION | 2 |
| MI_MATH_ALU_INSTRUCTION | 1 |
| PALETTE_ENTRY | 1 |
| RENDER_SURFACE_STATE | 16 |
| SAMPLER_BORDER_COLOR_STATE | 4 |
| SAMPLER_STATE | 4 |
| SAMPLER_STATE_8X8_AVS_COEFFICIENTS | 8 |
| SCISSOR_RECT | 2 |
| SF_CLIP_VIEWPORT | 16 |
| SF_OUTPUT_ATTRIBUTE_DETAIL | 1 |
| SO_DECL | 1 |
| SO_DECL_ENTRY | 2 |
| VERTEX_BUFFER_STATE | 4 |
| VERTEX_ELEMENT_STATE | 2 |

### 3DSTATE_CONSTANT_BODY

Length 10 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0+ | | *array of 4 elements, 16 bits each, from DW 0; rows marked `[]` are relative to one element* | | |
| [] 0 | 15:0 | Read Length | uint |  |
| 2+ | | *array of 4 elements, 64 bits each, from DW 2; rows marked `[]` are relative to one element* | | |
| [] 0-1 | 63:5 | Buffer | address |  |

### BINDING_TABLE_EDIT_ENTRY

Length 1 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 15:0 | Surface State Pointer | offset |  |
| 0 | 23:16 | Binding Table Index | uint |  |

### BINDING_TABLE_STATE

Length 1 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 31:6 | Surface State Pointer | offset |  |

### BLEND_STATE

Length 1 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 20:19 | Y Dither Offset | uint |  |
| 0 | 22:21 | X Dither Offset | uint |  |
| 0 | 23 | Color Dither Enable | bool |  |
| 0 | 26:24 | Alpha Test Function | 3D_Compare_Function |  |
| 0 | 27 | Alpha Test Enable | bool |  |
| 0 | 28 | Alpha To Coverage Dither Enable | bool |  |
| 0 | 29 | Alpha To One Enable | bool |  |
| 0 | 30 | Independent Alpha Blend Enable | bool |  |
| 0 | 31 | Alpha To Coverage Enable | bool |  |
| 1+ | | *array of n elements, 64 bits each, from DW 1; rows marked `[]` are relative to one element* | | |
| [] 0-1 | 63:0 | Entry | BLEND_STATE_ENTRY |  |

### BLEND_STATE_ENTRY

Length 2 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 0 | Write Disable Blue | bool |  |
| 0 | 1 | Write Disable Green | bool |  |
| 0 | 2 | Write Disable Red | bool |  |
| 0 | 3 | Write Disable Alpha | bool |  |
| 0 | 7:5 | Alpha Blend Function | 3D_Color_Buffer_Blend_Function |  |
| 0 | 12:8 | Destination Alpha Blend Factor | 3D_Color_Buffer_Blend_Factor |  |
| 0 | 17:13 | Source Alpha Blend Factor | 3D_Color_Buffer_Blend_Factor |  |
| 0 | 20:18 | Color Blend Function | 3D_Color_Buffer_Blend_Function |  |
| 0 | 25:21 | Destination Blend Factor | 3D_Color_Buffer_Blend_Factor |  |
| 0 | 30:26 | Source Blend Factor | 3D_Color_Buffer_Blend_Factor |  |
| 0 | 31 | Color Buffer Blend Enable | bool |  |
| 1 | 0 | Post-Blend Color Clamp Enable | bool |  |
| 1 | 1 | Pre-Blend Color Clamp Enable | bool |  |
| 1 | 3:2 | Color Clamp Range | uint | 0=COLORCLAMP_UNORM, 1=COLORCLAMP_SNORM, 2=COLORCLAMP_RTFORMAT |
| 1 | 4 | Pre-Blend Source Only Clamp Enable | bool |  |
| 1 | 30:27 | Logic Op Function | 3D_Logic_Op_Function |  |
| 1 | 31 | Logic Op Enable | bool |  |

### CC_VIEWPORT

Length 2 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 31:0 | Minimum Depth | float |  |
| 1 | 31:0 | Maximum Depth | float |  |

### COLOR_CALC_STATE

Length 6 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 0 | Alpha Test Format | uint | 0=ALPHATEST_UNORM8, 1=ALPHATEST_FLOAT32 |
| 0 | 15 | Round Disable Function Disable | bool |  |
| 0 | 23:16 | Backface Stencil Reference Value | uint |  |
| 0 | 31:24 | Stencil Reference Value | uint |  |
| 1 | 31:0 | Alpha Reference Value As UNORM8 | uint |  |
| 1 | 31:0 | Alpha Reference Value As FLOAT32 | float |  |
| 2 | 31:0 | Blend Constant Color Red | float |  |
| 3 | 31:0 | Blend Constant Color Green | float |  |
| 4 | 31:0 | Blend Constant Color Blue | float |  |
| 5 | 31:0 | Blend Constant Color Alpha | float |  |

### FILTER_COEFFICIENT

Length 1 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | Filter Coefficient | s1.6 |  |

### GATHER_CONSTANT_ENTRY

Length 1 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 3:0 | Binding Table Index Offset | uint |  |
| 0 | 7:4 | Channel Mask | uint |  |
| 0 | 15:8 | Constant Buffer Offset | offset |  |

### INLINE_DATA_DESCRIPTION_FOR_MFD_AVC_BSD_OBJECT

Length 3 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 0 | MB Error Concealment P Slice Weight Prediction Disable | bool |  |
| 0 | 1 | MB Error Concealment P Slice Motion Vectors Override Disable | bool |  |
| 0 | 3 | MB Error Concealment B Spatial Weight Prediction Disable | bool |  |
| 0 | 4 | MB Error Concealment B Spatial Motion Vectors Override Disable | bool |  |
| 0 | 7:6 | MB Error Concealment B Spatial Prediction Mode | uint |  |
| 0 | 8 | MB Header Error Handling | bool |  |
| 0 | 10 | Entropy Error Handling | bool |  |
| 0 | 12 | MPR Error Handling | bool |  |
| 0 | 14 | BSD Premature Complete Error Handling | bool |  |
| 0 | 21:16 | Concealment Picture ID | uint |  |
| 0 | 24 | MB Error Concealment B Temporal Weight Prediction Disable | bool |  |
| 0 | 25 | MB Error Concealment B Temporal Motion Vectors Override Enable | bool |  |
| 0 | 28:27 | MB Error Concealment B Temporal Prediction Mode | uint |  |
| 0 | 29 | Intra PredMode (4x4/8x8 Luma) Error Control | bool |  |
| 0 | 30 | Init Current MB Number | bool |  |
| 0 | 31 | Concealment Method | uint |  |
| 1 | 2:0 | First MB Bit Offset | uint |  |
| 1 | 3 | Last Slice | bool |  |
| 1 | 4 | Emulation Prevention Byte Present | bool |  |
| 1 | 7 | Fix Prev MB Skipped | bool |  |
| 1 | 31:16 | First MB Byte Offset of Slice Data or Slice Header | uint |  |
| 2 | 0 | Intra Prediction Error Control | bool |  |
| 2 | 1 | Intra 8x8/4x4 Prediction Error Concealment Control | bool |  |
| 2 | 6:4 | B Slice Temporal Inter Concealment Mode | uint |  |
| 2 | 10:8 | B Slice Spatial Inter Concealment Mode | uint |  |
| 2 | 13:12 | B Slice Inter Direct Type Concealment Mode | uint |  |
| 2 | 15 | B Slice Concealment Mode | uint | 1=Intra Concealment, 0=Inter Concealment |
| 2 | 18:16 | P Slice Inter Concealment Mode | uint |  |
| 2 | 23 | P Slice Concealment Mode | uint | 1=Intra Concealment, 0=Inter Concealment |
| 2 | 29:24 | Concealment Reference Picture + Field Bit | uint |  |
| 2 | 31 | I Slice Concealment Mode | uint | 1=Intra Concealment, 0=Inter Concealment |

### INTERFACE_DESCRIPTOR_DATA

Length 8 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0-1 | 47:6 | Kernel Start Pointer | offset |  |
| 2 | 7 | Software Exception Enable | bool |  |
| 2 | 11 | Mask Stack Exception Enable | bool |  |
| 2 | 13 | Illegal Opcode Exception Enable | bool |  |
| 2 | 16 | Floating Point Mode | uint | 0=IEEE-754, 1=Alternate |
| 2 | 17 | Thread Priority | uint | 0=Normal Priority, 1=High Priority |
| 2 | 18 | Single Program Flow | bool |  |
| 2 | 19 | Denorm Mode | uint | 0=Ftz, 1=SetByKernel |
| 3 | 4:2 | Sampler Count | uint | 0=No samplers used, 1=Between 1 and 4 samplers used, 2=Between 5 and 8 samplers used, 3=Between 9 and 12 samplers used, 4=Between 13 and 16 samplers used |
| 3 | 31:5 | Sampler State Pointer | offset |  |
| 4 | 4:0 | Binding Table Entry Count | uint |  |
| 4 | 15:5 | Binding Table Pointer | offset |  |
| 5 | 15:0 | Constant URB Entry Read Offset | uint |  |
| 5 | 31:16 | Constant URB Entry Read Length | uint |  |
| 6 | 9:0 | Number of Threads in GPGPU Thread Group | uint |  |
| 6 | 20:16 | Shared Local Memory Size | uint | 0=Encodes 0k, 1=Encodes 4k, 2=Encodes 8k, 4=Encodes 16k, 8=Encodes 32k, 16=Encodes 64k |
| 6 | 21 | Barrier Enable | bool |  |
| 6 | 23:22 | Rounding Mode | uint | 0=RTNE, 1=RU, 2=RD, 3=RTZ |
| 7 | 7:0 | Cross-Thread Constant Data Read Length | uint |  |

### MEMORYADDRESSATTRIBUTES

Length 1 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 1:0 | Age for QUADLRU | uint |  |
| 0 | 4:3 | Target Cache | uint | 0=eLLC Only, 1=LLC Only, 2=LLC/eLLC, 3=L3, LLC, eLLC |
| 0 | 8:7 | Arbitration Priority Control | uint |  |

### MEMORY_OBJECT_CONTROL_STATE

Length 1 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 1:0 | Age for QUADLRU | uint |  |
| 0 | 4:3 | Target Cache | uint | 0=eLLC Only (when eDRAM is present, else gets allocated in LLC), 1=LLC Only, 2=LLC/eLLC Allowed, 3=L3 + Defer to PAT for LLC/eLLC selection |
| 0 | 6:5 | Memory Type:LLC/eLLC Cacheability Control | uint | 0= UC with Fence (if coherent cycle), 1=UC (Uncacheable), 2=WT, 3=WB |

### MEMORY_OBJECT_CONTROL_STATE_CHV

Length 1 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 4:3 | Target Cache | uint | 0=No Caching, 1=No Caching 1, 2=No Caching 2, 3=L3 Cache Allowed |
| 0 | 6:5 | Memory Type | uint | 0=UC, 3=WB |

### MFD_MPEG2_BSD_OBJECT_INLINE_DATA_DESCRIPTION

Length 2 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 2:0 | First MB Bit Offset | uint |  |
| 0 | 3 | Last MB | bool |  |
| 0 | 5 | Last Pic Slice | bool |  |
| 0 | 6 | Slice Concealment Type | uint |  |
| 0 | 7 | Slice Concealment Override | uint |  |
| 0 | 15:8 | MB Count | uint |  |
| 0 | 23:16 | Slice Vertical Position | uint |  |
| 0 | 31:24 | Slice Horizontal Position | uint |  |
| 1 | 7:0 | Next Slice Horizontal Position | uint |  |
| 1 | 16:8 | Next Slice Vertical Position | uint |  |
| 1 | 28:24 | Quantizer Scale Code | uint |  |

### MI_MATH_ALU_INSTRUCTION

Length 1 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 9:0 | Operand 2 | uint | prefix MI_ALU; 0x00=REG0, 0x01=REG1, 0x02=REG2, 0x03=REG3, 0x04=REG4, 0x05=REG5, 0x06=REG6, 0x07=REG7, 0x08=REG8, 0x09=REG9, 0x0a=REG10, 0x0b=REG11, 0x0c=REG12, 0x0d=REG13, 0x0e=REG14, 0x0f=REG15, 0x20=SRCA, 0x21=SRCB, 0x31=ACCU, 0x32=ZF, 0x33=CF |
| 0 | 19:10 | Operand 1 | uint | prefix MI_ALU; 0x00=REG0, 0x01=REG1, 0x02=REG2, 0x03=REG3, 0x04=REG4, 0x05=REG5, 0x06=REG6, 0x07=REG7, 0x08=REG8, 0x09=REG9, 0x0a=REG10, 0x0b=REG11, 0x0c=REG12, 0x0d=REG13, 0x0e=REG14, 0x0f=REG15, 0x20=SRCA, 0x21=SRCB, 0x31=ACCU, 0x32=ZF, 0x33=CF |
| 0 | 31:20 | ALU Opcode | uint | prefix MI_ALU; 0x000=NOOP, 0x080=LOAD, 0x480=LOADINV, 0x081=LOAD0, 0x481=LOAD1, 0x100=ADD, 0x101=SUB, 0x102=AND, 0x103=OR, 0x104=XOR, 0x180=STORE, 0x580=STOREINV |

### PALETTE_ENTRY

Length 1 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | Blue | uint |  |
| 0 | 15:8 | Green | uint |  |
| 0 | 23:16 | Red | uint |  |
| 0 | 31:24 | Alpha | uint |  |

### RENDER_SURFACE_STATE

Length 16 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 0 | Cube Face Enable - Positive Z | bool |  |
| 0 | 1 | Cube Face Enable - Negative Z | bool |  |
| 0 | 2 | Cube Face Enable - Positive Y | bool |  |
| 0 | 3 | Cube Face Enable - Negative Y | bool |  |
| 0 | 4 | Cube Face Enable - Positive X | bool |  |
| 0 | 5 | Cube Face Enable - Negative X | bool |  |
| 0 | 7:6 | Media Boundary Pixel Mode | uint | 0=NORMAL_MODE, 2=PROGRESSIVE_FRAME, 3=INTERLACED_FRAME |
| 0 | 8 | Render Cache Read Write Mode | uint | 0=Write-Only Cache, 1=Read-Write Cache |
| 0 | 9 | Sampler L2 Bypass Mode Disable | bool |  |
| 0 | 10 | Vertical Line Stride Offset | uint |  |
| 0 | 11 | Vertical Line Stride | uint |  |
| 0 | 13:12 | Tile Mode | uint | 0=LINEAR, 1=WMAJOR, 2=XMAJOR, 3=YMAJOR |
| 0 | 15:14 | Surface Horizontal Alignment | uint | 1=HALIGN_4, 2=HALIGN_8, 3=HALIGN_16 |
| 0 | 17:16 | Surface Vertical Alignment | uint | 1=VALIGN_4, 2=VALIGN_8, 3=VALIGN_16 |
| 0 | 26:18 | Surface Format | uint |  |
| 0 | 28 | Surface Array | bool |  |
| 0 | 31:29 | Surface Type | uint | 0=SURFTYPE_1D, 1=SURFTYPE_2D, 2=SURFTYPE_3D, 3=SURFTYPE_CUBE, 4=SURFTYPE_BUFFER, 5=SURFTYPE_STRBUF, 7=SURFTYPE_NULL |
| 1 | 14:0 | Surface QPitch | uint |  |
| 1 | 23:19 | Base Mip Level | u4.1 |  |
| 1 | 30:24 | MOCS | uint | must be non-zero |
| 2 | 13:0 | Width | uint |  |
| 2 | 29:16 | Height | uint |  |
| 3 | 17:0 | Surface Pitch | uint |  |
| 3 | 31:21 | Depth | uint |  |
| 4 | 2:0 | Multisample Position Palette Index | uint |  |
| 4 | 5:3 | Number of Multisamples | uint | 0=MULTISAMPLECOUNT_1, 1=MULTISAMPLECOUNT_2, 2=MULTISAMPLECOUNT_4, 3=MULTISAMPLECOUNT_8 |
| 4 | 6 | Multisampled Surface Storage Format | uint | 0=MSFMT_MSS, 1=MSFMT_DEPTH_STENCIL |
| 4 | 17:7 | Render Target View Extent | uint |  |
| 4 | 28:18 | Minimum Array Element | uint |  |
| 4 | 30:29 | Render Target And Sample Unorm Rotation | uint | 0=0DEG, 1=90DEG, 3=270DEG |
| 5 | 3:0 | MIP Count / LOD | uint |  |
| 5 | 7:4 | Surface Min LOD | uint |  |
| 5 | 14 | Coherency Type | uint | 0=GPU coherent, 1=IA coherent |
| 5 | 20 | EWA Disable For Cube | bool |  |
| 5 | 23:21 | Y Offset | uint |  |
| 5 | 31:25 | X Offset | uint |  |
| 6 | 2:0 | Auxiliary Surface Mode | uint | 0=AUX_NONE, 1=AUX_MCS, 2=AUX_APPEND, 3=AUX_HIZ |
| 6 | 13:0 | Y Offset for U or UV Plane | uint |  |
| 6 | 11:3 | Auxiliary Surface Pitch | uint |  |
| 6 | 30:16 | Auxiliary Surface QPitch | uint |  |
| 6 | 29:16 | X Offset for U or UV Plane | uint |  |
| 6 | 31 | Separate UV Plane Enable | bool |  |
| 7 | 11:0 | Resource Min LOD | u4.8 |  |
| 7 | 18:16 | Shader Channel Select Alpha | Shader Channel Select |  |
| 7 | 21:19 | Shader Channel Select Blue | Shader Channel Select |  |
| 7 | 24:22 | Shader Channel Select Green | Shader Channel Select |  |
| 7 | 27:25 | Shader Channel Select Red | Shader Channel Select |  |
| 7 | 28 | Alpha Clear Color | Clear Color |  |
| 7 | 29 | Blue Clear Color | Clear Color |  |
| 7 | 30 | Green Clear Color | Clear Color |  |
| 7 | 31 | Red Clear Color | Clear Color |  |
| 8-9 | 63:0 | Surface Base Address | address |  |
| 10-11 | 63:12 | Auxiliary Surface Base Address | address |  |
| 10 | 31:21 | Auxiliary Table Index for Media Compressed Surface | uint |  |
| 11 | 13:0 | Y Offset for V Plane | uint |  |
| 11 | 29:16 | X Offset for V Plane | uint |  |

### SAMPLER_BORDER_COLOR_STATE

Length 4 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 31:0 | Border Color Float Red | float |  |
| 0 | 31:0 | Border Color 32bit Red | uint |  |
| 1 | 31:0 | Border Color Float Green | float |  |
| 1 | 31:0 | Border Color 32bit Green | uint |  |
| 2 | 31:0 | Border Color Float Blue | float |  |
| 2 | 31:0 | Border Color 32bit Blue | uint |  |
| 3 | 31:0 | Border Color Float Alpha | float |  |
| 3 | 31:0 | Border Color 32bit Alpha | uint |  |

### SAMPLER_STATE

Length 4 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 0 | Anisotropic Algorithm | uint | 0=LEGACY, 1=EWA Approximation |
| 0 | 13:1 | Texture LOD Bias | s4.8 |  |
| 0 | 16:14 | Min Mode Filter | uint | prefix MAPFILTER; 0=NEAREST, 1=LINEAR, 2=ANISOTROPIC, 6=MONO |
| 0 | 19:17 | Mag Mode Filter | uint | prefix MAPFILTER; 0=NEAREST, 1=LINEAR, 2=ANISOTROPIC, 6=MONO |
| 0 | 21:20 | Mip Mode Filter | uint | prefix MIPFILTER; 0=NONE, 1=NEAREST, 3=LINEAR |
| 0 | 26:22 | Base Mip Level | u4.1 |  |
| 0 | 28:27 | LOD PreClamp Mode | uint | prefix CLAMP_MODE; 0=NONE, 2=OGL |
| 0 | 29 | Texture Border Color Mode | uint | 0=DX10/OGL, 1=DX9 |
| 0 | 31 | Sampler Disable | bool |  |
| 1 | 0 | Cube Surface Control Mode | uint | 0=PROGRAMMED, 1=OVERRIDE |
| 1 | 3:1 | Shadow Function | uint | prefix PREFILTEROP; 0=ALWAYS, 1=NEVER, 2=LESS, 3=EQUAL, 4=LEQUAL, 5=GREATER, 6=NOTEQUAL, 7=GEQUAL |
| 1 | 4 | ChromaKey Mode | uint | 0=KEYFILTER_KILL_ON_ANY_MATCH, 1=KEYFILTER_REPLACE_BLACK |
| 1 | 6:5 | ChromaKey Index | uint |  |
| 1 | 7 | ChromaKey Enable | bool |  |
| 1 | 19:8 | Max LOD | u4.8 |  |
| 1 | 31:20 | Min LOD | u4.8 |  |
| 2 | 0 | LOD Clamp Magnification Mode | uint | 0=MIPNONE, 1=MIPFILTER |
| 2 | 23:6 | Border Color Pointer | offset |  |
| 3 | 2:0 | TCZ Address Control Mode | Texture Coordinate Mode |  |
| 3 | 5:3 | TCY Address Control Mode | Texture Coordinate Mode |  |
| 3 | 8:6 | TCX Address Control Mode | Texture Coordinate Mode |  |
| 3 | 10 | Non-normalized Coordinate Enable | bool |  |
| 3 | 12:11 | Trilinear Filter Quality | uint | 0=FULL, 1=HIGH, 2=MED, 3=LOW |
| 3 | 13 | R Address Min Filter Rounding Enable | bool |  |
| 3 | 14 | R Address Mag Filter Rounding Enable | bool |  |
| 3 | 15 | V Address Min Filter Rounding Enable | bool |  |
| 3 | 16 | V Address Mag Filter Rounding Enable | bool |  |
| 3 | 17 | U Address Min Filter Rounding Enable | bool |  |
| 3 | 18 | U Address Mag Filter Rounding Enable | bool |  |
| 3 | 21:19 | Maximum Anisotropy | uint | 0=RATIO 2:1, 1=RATIO 4:1, 2=RATIO 6:1, 3=RATIO 8:1, 4=RATIO 10:1, 5=RATIO 12:1, 6=RATIO 14:1, 7=RATIO 16:1 |

### SAMPLER_STATE_8X8_AVS_COEFFICIENTS

Length 8 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 7:0 | Table 0X Filter Coefficient[n,0] | s1.6 |  |
| 0 | 15:8 | Table 0Y Filter Coefficient[n,0] | s1.6 |  |
| 0 | 23:16 | Table 0X Filter Coefficient[n,1] | s1.6 |  |
| 0 | 31:24 | Table 0Y Filter Coefficient[n,1] | s1.6 |  |
| 1 | 7:0 | Table 0X Filter Coefficient[n,2] | s1.6 |  |
| 1 | 15:8 | Table 0Y Filter Coefficient[n,2] | s1.6 |  |
| 1 | 23:16 | Table 0X Filter Coefficient[n,3] | s1.6 |  |
| 1 | 31:24 | Table 0Y Filter Coefficient[n,3] | s1.6 |  |
| 2 | 7:0 | Table 0X Filter Coefficient[n,4] | s1.6 |  |
| 2 | 15:8 | Table 0Y Filter Coefficient[n,4] | s1.6 |  |
| 2 | 23:16 | Table 0X Filter Coefficient[n,5] | s1.6 |  |
| 2 | 31:24 | Table 0Y Filter Coefficient[n,5] | s1.6 |  |
| 3 | 7:0 | Table 0X Filter Coefficient[n,6] | s1.6 |  |
| 3 | 15:8 | Table 0Y Filter Coefficient[n,6] | s1.6 |  |
| 3 | 23:16 | Table 0X Filter Coefficient[n,7] | s1.6 |  |
| 3 | 31:24 | Table 0Y Filter Coefficient[n,7] | s1.6 |  |
| 4 | 23:16 | Table 1X Filter Coefficient[n,2] | s1.6 |  |
| 4 | 31:24 | Table 1X Filter Coefficient[n,3] | s1.6 |  |
| 5 | 7:0 | Table 1X Filter Coefficient[n,4] | s1.6 |  |
| 5 | 15:8 | Table 1X Filter Coefficient[n,5] | s1.6 |  |
| 6 | 23:16 | Table 1Y Filter Coefficient[n,2] | s1.6 |  |
| 6 | 31:24 | Table 1Y Filter Coefficient[n,3] | s1.6 |  |
| 7 | 7:0 | Table 1Y Filter Coefficient[n,4] | s1.6 |  |
| 7 | 15:8 | Table 1Y Filter Coefficient[n,5] | s1.6 |  |

### SCISSOR_RECT

Length 2 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 15:0 | Scissor Rectangle X Min | uint |  |
| 0 | 31:16 | Scissor Rectangle Y Min | uint |  |
| 1 | 15:0 | Scissor Rectangle X Max | uint |  |
| 1 | 31:16 | Scissor Rectangle Y Max | uint |  |

### SF_CLIP_VIEWPORT

Length 16 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 31:0 | Viewport Matrix Element m00 | float |  |
| 1 | 31:0 | Viewport Matrix Element m11 | float |  |
| 2 | 31:0 | Viewport Matrix Element m22 | float |  |
| 3 | 31:0 | Viewport Matrix Element m30 | float |  |
| 4 | 31:0 | Viewport Matrix Element m31 | float |  |
| 5 | 31:0 | Viewport Matrix Element m32 | float |  |
| 8 | 31:0 | X Min Clip Guardband | float |  |
| 9 | 31:0 | X Max Clip Guardband | float |  |
| 10 | 31:0 | Y Min Clip Guardband | float |  |
| 11 | 31:0 | Y Max Clip Guardband | float |  |
| 12 | 31:0 | X Min ViewPort | float |  |
| 13 | 31:0 | X Max ViewPort | float |  |
| 14 | 31:0 | Y Min ViewPort | float |  |
| 15 | 31:0 | Y Max ViewPort | float |  |

### SF_OUTPUT_ATTRIBUTE_DETAIL

Length 1 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 4:0 | Source Attribute | uint |  |
| 0 | 7:6 | Swizzle Select | uint | 0=INPUTATTR, 1=INPUTATTR_FACING, 2=INPUTATTR_W, 3=INPUTATTR_FACING_W |
| 0 | 10:9 | Constant Source | uint | 0=CONST_0000, 1=CONST_0001_FLOAT, 2=CONST_1111_FLOAT, 3=PRIM_ID |
| 0 | 11 | Swizzle Control Mode | uint |  |
| 0 | 12 | Component Override X | bool |  |
| 0 | 13 | Component Override Y | bool |  |
| 0 | 14 | Component Override Z | bool |  |
| 0 | 15 | Component Override W | bool |  |

### SO_DECL

Length 1 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 3:0 | Component Mask | uint | default 0 |
| 0 | 9:4 | Register Index | uint |  |
| 0 | 11 | Hole Flag | bool |  |
| 0 | 13:12 | Output Buffer Slot | uint |  |

### SO_DECL_ENTRY

Length 2 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 15:0 | Stream 0 Decl | SO_DECL |  |
| 0 | 31:16 | Stream 1 Decl | SO_DECL |  |
| 1 | 15:0 | Stream 2 Decl | SO_DECL |  |
| 1 | 31:16 | Stream 3 Decl | SO_DECL |  |

### VERTEX_BUFFER_STATE

Length 4 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 11:0 | Buffer Pitch | uint |  |
| 0 | 13 | Null Vertex Buffer | bool |  |
| 0 | 14 | Address Modify Enable | bool |  |
| 0 | 22:16 | MOCS | uint | must be non-zero |
| 0 | 31:26 | Vertex Buffer Index | uint |  |
| 1-2 | 63:0 | Buffer Starting Address | address |  |
| 3 | 31:0 | Buffer Size | uint |  |

### VERTEX_ELEMENT_STATE

Length 2 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 11:0 | Source Element Offset | uint |  |
| 0 | 15 | Edge Flag Enable | bool |  |
| 0 | 24:16 | Source Element Format | uint |  |
| 0 | 25 | Valid | bool |  |
| 0 | 31:26 | Vertex Buffer Index | uint |  |
| 1 | 18:16 | Component 3 Control | 3D_Vertex_Component_Control |  |
| 1 | 22:20 | Component 2 Control | 3D_Vertex_Component_Control |  |
| 1 | 26:24 | Component 1 Control | 3D_Vertex_Component_Control |  |
| 1 | 30:28 | Component 0 Control | 3D_Vertex_Component_Control |  |

## Registers

| Register | Offset | Length (DW) |
|:--|:--|--:|
| RCS_RING_BUFFER_CTL | 0x0203c | 1 |
| ACTHD_UDW | 0x0205c | 1 |
| INSTDONE_1 | 0x0206c | 1 |
| INSTPM | 0x020c0 | 1 |
| CS_INVOCATION_COUNT | 0x02290 | 2 |
| HS_INVOCATION_COUNT | 0x02300 | 2 |
| DS_INVOCATION_COUNT | 0x02308 | 2 |
| IA_VERTICES_COUNT | 0x02310 | 2 |
| IA_PRIMITIVES_COUNT | 0x02318 | 2 |
| VS_INVOCATION_COUNT | 0x02320 | 2 |
| GS_INVOCATION_COUNT | 0x02328 | 2 |
| GS_PRIMITIVES_COUNT | 0x02330 | 2 |
| CL_INVOCATION_COUNT | 0x02338 | 2 |
| CL_PRIMITIVES_COUNT | 0x02340 | 2 |
| PS_INVOCATION_COUNT | 0x02348 | 2 |
| GPGPU_DISPATCHDIMX | 0x02500 | 1 |
| GPGPU_DISPATCHDIMY | 0x02504 | 1 |
| GPGPU_DISPATCHDIMZ | 0x02508 | 1 |
| FAULT_REG | 0x04094 | 1 |
| GFX_ARB_ERROR_RPT | 0x040a0 | 1 |
| SO_NUM_PRIMS_WRITTEN0 | 0x05200 | 2 |
| SO_NUM_PRIMS_WRITTEN1 | 0x05208 | 2 |
| SO_NUM_PRIMS_WRITTEN2 | 0x05210 | 2 |
| SO_NUM_PRIMS_WRITTEN3 | 0x05218 | 2 |
| SO_PRIM_STORAGE_NEEDED0 | 0x05240 | 2 |
| SO_PRIM_STORAGE_NEEDED1 | 0x05248 | 2 |
| SO_PRIM_STORAGE_NEEDED2 | 0x05250 | 2 |
| SO_PRIM_STORAGE_NEEDED3 | 0x05258 | 2 |
| SO_WRITE_OFFSET0 | 0x05280 | 1 |
| SO_WRITE_OFFSET1 | 0x05284 | 1 |
| SO_WRITE_OFFSET2 | 0x05288 | 1 |
| SO_WRITE_OFFSET3 | 0x0528c | 1 |
| CACHE_MODE_1 | 0x07004 | 1 |
| L3CNTLREG | 0x07034 | 1 |
| SC_INSTDONE | 0x07100 | 1 |
| PERFCNT1 | 0x091b8 | 2 |
| PERFCNT2 | 0x091c0 | 2 |
| RPSTAT1 | 0x0a01c | 1 |
| SAMPLER_INSTDONE | 0x0e160 | 1 |
| ROW_INSTDONE | 0x0e164 | 1 |
| VCS2_RING_BUFFER_CTL | 0x1203c | 1 |
| VCS_RING_BUFFER_CTL | 0x1203c | 1 |
| VCS_ACTHD_UDW | 0x1205c | 1 |
| VCS_INSTDONE | 0x1206c | 1 |
| VECS_RING_BUFFER_CTL | 0x1a03c | 1 |
| VECS_ACTHD_UDW | 0x1a05c | 1 |
| VECS_INSTDONE | 0x1a06c | 1 |
| BCS_RING_BUFFER_CTL | 0x2203c | 1 |
| BCS_ACTHD_UDW | 0x2205c | 1 |
| BCS_INSTDONE | 0x2206c | 1 |

### ACTHD_UDW

MMIO offset 0x0205c, 1 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 15:0 | Head Pointer Upper DWORD | uint | default 0 |

### BCS_ACTHD_UDW

MMIO offset 0x2205c, 1 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 15:0 | Head Pointer Upper DWORD | uint | default 0 |

### BCS_INSTDONE

MMIO offset 0x2206c, 1 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 0 | Ring Enable | bool |  |
| 0 | 1 | Blitter IDLE | bool | default 1 |
| 0 | 2 | GAB IDLE | bool | default 1 |
| 0 | 3 | BCS Done | bool | default 1 |

### BCS_RING_BUFFER_CTL

MMIO offset 0x2203c, 1 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 0 | Ring Buffer Enable | bool |  |
| 0 | 2:1 | Automatic Report Head Pointer | uint | 0=MI_AUTOREPORT_OFF, 1=MI_AUTOREPORT_64KB, 2=MI_AUTOREPORT_4KB, 3=MI_AUTOREPORT_128KB |
| 0 | 8 | Disable Register Accesses | bool |  |
| 0 | 10 | Semaphore Wait | bool |  |
| 0 | 11 | RBWait | bool |  |
| 0 | 20:12 | Buffer Length (in pages - 1) | uint |  |

### CACHE_MODE_1

MMIO offset 0x07004, 1 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 2 | RCZ Read after expansion control fix 2 | bool |  |
| 0 | 3 | Depth Read Hit Write-Only Optimization Disable | bool |  |
| 0 | 5 | MCS Cache Disable | bool |  |
| 0 | 6 | 4X4 RCPFE-STC Optimization Disable | bool |  |
| 0 | 8:7 | Sampler Cache Set XOR selection | uint |  |
| 0 | 11 | NP PMA Fix Enable | uint |  |
| 0 | 12 | HIZ Eviction Policy | uint |  |
| 0 | 13 | NP Early Z Fails Disable | uint |  |
| 0 | 14 | MSC Resolve Optimization Disable | uint |  |
| 0 | 18 | RCZ Read after expansion control fix 2 Mask | bool |  |
| 0 | 19 | Depth Read Hit Write-Only Optimization Disable Mask | bool |  |
| 0 | 21 | MCS Cache Disable Mask | bool |  |
| 0 | 22 | 4X4 RCPFE-STC Optimization Disable Mask | bool |  |
| 0 | 24:23 | Sampler Cache Set XOR selection Mask | uint |  |
| 0 | 27 | NP PMA Fix Enable Mask | uint |  |
| 0 | 28 | HIZ Eviction Policy Mask | uint |  |
| 0 | 29 | NP Early Z Fails Disable Mask | uint |  |
| 0 | 30 | MSC Resolve Optimization Disable Mask | uint |  |

### CL_INVOCATION_COUNT

MMIO offset 0x02338, 2 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0-1 | 63:0 | CL Invocation Count Report | uint |  |

### CL_PRIMITIVES_COUNT

MMIO offset 0x02340, 2 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0-1 | 63:0 | CL Primitives Count Report | uint |  |

### CS_INVOCATION_COUNT

MMIO offset 0x02290, 2 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0-1 | 63:0 | CS Invocation Count Report | uint |  |

### DS_INVOCATION_COUNT

MMIO offset 0x02308, 2 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0-1 | 63:0 | DS Invocation Count Report | uint |  |

### FAULT_REG

MMIO offset 0x04094, 1 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 0 | Valid Bit | bool |  |
| 0 | 2:1 | Fault Type | uint | 0=Invalid PTE Fault, 1=Invalid PDE Fault, 2=Invalid PDPE Fault, 3=Invalid PML4E Fault |
| 0 | 10:3 | SRCID of Fault | uint |  |
| 0 | 11 | GTTSEL | uint | 0=PPGTT, 1=GGTT |
| 0 | 14:12 | Engine ID | uint | 0=GFX, 1=MFX0, 2=MFX1, 3=VEBX, 4=BLT, 5=GUC |

### GFX_ARB_ERROR_RPT

MMIO offset 0x040a0, 1 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 0 | TLB Page Fault Error | bool |  |
| 0 | 1 | RSTRM PAVP Read Invalid | bool |  |
| 0 | 2 | Invalid Page Directory Entry Error | bool |  |
| 0 | 3 | ROSTRM PAVP Invalid Physical Address | bool |  |
| 0 | 4 | TLB Page VTD Translation Error | bool |  |
| 0 | 5 | WRDP PAVP Invalid | bool |  |
| 0 | 6 | Page Directory Entry VTD Translation Error | bool |  |
| 0 | 8 | Unloaded PD Error | bool |  |
| 0 | 9 | GuC VTd translation Page Fault 2nd level (Undefined doorbell) | bool |  |
| 0 | 10 | Non WB memory type for Advanced Context | bool |  |
| 0 | 11 | PASID Not Enabled | bool |  |
| 0 | 12 | PASID Boundary Violation | bool |  |
| 0 | 13 | PASID Not Valid | bool |  |
| 0 | 14 | PASID Was Zero For Untranslated Request | bool |  |
| 0 | 15 | Context Was Not Marked As Present When Doing DMA | bool |  |

### GPGPU_DISPATCHDIMX

MMIO offset 0x02500, 1 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 31:0 | Dispatch Dimension X | uint |  |

### GPGPU_DISPATCHDIMY

MMIO offset 0x02504, 1 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 31:0 | Dispatch Dimension Y | uint |  |

### GPGPU_DISPATCHDIMZ

MMIO offset 0x02508, 1 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 31:0 | Dispatch Dimension Z | uint |  |

### GS_INVOCATION_COUNT

MMIO offset 0x02328, 2 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0-1 | 63:0 | GS Invocation Count Report | uint |  |

### GS_PRIMITIVES_COUNT

MMIO offset 0x02330, 2 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0-1 | 63:0 | GS Primitives Count Report | uint |  |

### HS_INVOCATION_COUNT

MMIO offset 0x02300, 2 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0-1 | 63:0 | HS Invocation Count Report | uint |  |

### IA_PRIMITIVES_COUNT

MMIO offset 0x02318, 2 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0-1 | 63:0 | IA Primitives Count Report | uint |  |

### IA_VERTICES_COUNT

MMIO offset 0x02310, 2 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0-1 | 63:0 | IA Vertices Count Report | uint |  |

### INSTDONE_1

MMIO offset 0x0206c, 1 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 0 | PRB0 Ring Enable | bool |  |
| 0 | 1 | VFG Done | bool |  |
| 0 | 2 | VS Done | bool |  |
| 0 | 3 | HS Done | bool |  |
| 0 | 4 | TE Done | bool |  |
| 0 | 5 | DS Done | bool |  |
| 0 | 6 | GS Done | bool |  |
| 0 | 7 | SOL Done | bool |  |
| 0 | 8 | CL Done | bool |  |
| 0 | 9 | SF Done | bool |  |
| 0 | 12 | TDG Done | bool |  |
| 0 | 13 | URBM Done | bool |  |
| 0 | 14 | SVG Done | bool |  |
| 0 | 15 | GAFS Done | bool |  |
| 0 | 16 | VFE Done | bool |  |
| 0 | 17 | TSG Done | bool |  |
| 0 | 18 | GAFM Done | bool |  |
| 0 | 19 | GAM Done | bool |  |
| 0 | 20 | RS Done | bool |  |
| 0 | 21 | CS Done | bool |  |
| 0 | 22 | SDE Done | bool |  |
| 0 | 23 | RCCFBC CS Done | bool |  |

### INSTPM

MMIO offset 0x020c0, 1 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 1 | 3D State Instruction Disable | bool |  |
| 0 | 2 | 3D Rendering Instruction Disable | bool |  |
| 0 | 3 | Media Instruction Disable | bool |  |
| 0 | 6 | CONSTANT_BUFFER Address Offset Disable | bool |  |
| 0 | 17 | 3D State Instruction Disable Mask | bool |  |
| 0 | 18 | 3D Rendering Instruction Disable Mask | bool |  |
| 0 | 19 | Media Instruction Disable Mask | bool |  |
| 0 | 22 | CONSTANT_BUFFER Address Offset Disable Mask | bool |  |

### L3CNTLREG

MMIO offset 0x07034, 1 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 0 | SLM Enable | bool |  |
| 0 | 7:1 | URB Allocation | uint |  |
| 0 | 17:11 | RO Allocation | uint |  |
| 0 | 24:18 | DC Allocation | uint |  |
| 0 | 31:25 | All Allocation | uint |  |

### PERFCNT1

MMIO offset 0x091b8, 2 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0-1 | 43:0 | Value | uint |  |
| 1 | 27:20 | Event Selection | uint |  |
| 1 | 28 | Counter Clear | bool |  |
| 1 | 29 | Edge Detect | bool |  |
| 1 | 30 | Overflow Enable | bool |  |
| 1 | 31 | Counter Enable | bool |  |

### PERFCNT2

MMIO offset 0x091c0, 2 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0-1 | 43:0 | Value | uint |  |
| 1 | 27:20 | Event Selection | uint |  |
| 1 | 28 | Counter Clear | bool |  |
| 1 | 29 | Edge Detect | bool |  |
| 1 | 30 | Overflow Enable | bool |  |
| 1 | 31 | Counter Enable | bool |  |

### PS_INVOCATION_COUNT

MMIO offset 0x02348, 2 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0-1 | 63:0 | PS Invocation Count Report | uint |  |

### RCS_RING_BUFFER_CTL

MMIO offset 0x0203c, 1 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 0 | Ring Buffer Enable | bool |  |
| 0 | 2:1 | Automatic Report Head Pointer | uint | 0=MI_AUTOREPORT_OFF, 1=MI_AUTOREPORT_64KB, 2=MI_AUTOREPORT_4KB, 3=MI_AUTOREPORT_128KB |
| 0 | 10 | Semaphore Wait | bool |  |
| 0 | 11 | RBWait | bool |  |
| 0 | 20:12 | Buffer Length (in pages - 1) | uint |  |

### ROW_INSTDONE

MMIO offset 0x0e164, 1 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 0 | BC Done | bool |  |
| 0 | 1 | PSD Done | bool |  |
| 0 | 3 | DAPR Done | bool |  |
| 0 | 6 | TDL Done | bool |  |
| 0 | 12 | IC Done | bool |  |
| 0 | 15 | MA0 Done | bool |  |
| 0 | 16 | EU00 Done SS0 | bool |  |
| 0 | 17 | EU01 Done SS0 | bool |  |
| 0 | 18 | EU02 Done SS0 | bool |  |
| 0 | 19 | EU03 Done SS0 | bool |  |
| 0 | 21 | EU10 Done SS0 | bool |  |
| 0 | 22 | EU11 Done SS0 | bool |  |
| 0 | 23 | EU12 Done SS0 | bool |  |
| 0 | 24 | EU13 Done SS0 | bool |  |
| 0 | 26 | MA1 Done SS0 | bool |  |

### RPSTAT1

MMIO offset 0x0a01c, 1 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 6:0 | Previous GT Frequency | uint |  |
| 0 | 14:7 | Current GT Frequency | uint |  |

### SAMPLER_INSTDONE

MMIO offset 0x0e160, 1 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 0 | IME Done | bool |  |
| 0 | 1 | PL0 Done | bool |  |
| 0 | 2 | SO0 Done | bool |  |
| 0 | 3 | DG0 Done | bool |  |
| 0 | 4 | FT0 Done | bool |  |
| 0 | 5 | DM0 Done | bool |  |
| 0 | 6 | SC Done | bool |  |
| 0 | 7 | FL0 Done | bool |  |
| 0 | 8 | QC Done | bool |  |
| 0 | 9 | SVSM Done | bool |  |
| 0 | 10 | SI0 Done | bool |  |
| 0 | 11 | MT0 Done | bool |  |
| 0 | 12 | AVS Done | bool |  |
| 0 | 13 | IEF Done | bool |  |
| 0 | 14 | CRE Done | bool |  |
| 0 | 15 | SVSM ARB3 | bool |  |
| 0 | 16 | SVSM ARB2 | bool |  |
| 0 | 17 | SVSM ARB1 | bool |  |
| 0 | 18 | SVSM Adapter | bool |  |
| 0 | 19 | BDM Done | bool |  |

### SC_INSTDONE

MMIO offset 0x07100, 1 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 0 | SVL Done | bool |  |
| 0 | 1 | WMFE Done | bool |  |
| 0 | 2 | WMBE Done | bool |  |
| 0 | 3 | HIZ Done | bool |  |
| 0 | 4 | STC Done | bool |  |
| 0 | 5 | IZ Done | bool |  |
| 0 | 6 | SBE Done | bool |  |
| 0 | 8 | RCZ Done | bool |  |
| 0 | 9 | RCC Done | bool |  |
| 0 | 10 | RCPBE Done | bool |  |
| 0 | 11 | RCPFE Done | bool |  |
| 0 | 12 | DAPB Done | bool |  |
| 0 | 13 | DAPRBE Done | bool |  |
| 0 | 15 | SARB Done | bool |  |
| 0 | 16 | DC0 Done | bool |  |
| 0 | 17 | DC1 Done | bool |  |
| 0 | 18 | DC2 Done | bool |  |
| 0 | 20 | GW0 Done | bool |  |
| 0 | 21 | GW1 Done | bool |  |
| 0 | 22 | GW2 Done | bool |  |
| 0 | 24 | TDC Done | bool |  |

### SO_NUM_PRIMS_WRITTEN0

MMIO offset 0x05200, 2 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0-1 | 63:0 | Num Prims Written Count | uint |  |

### SO_NUM_PRIMS_WRITTEN1

MMIO offset 0x05208, 2 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0-1 | 63:0 | Num Prims Written Count | uint |  |

### SO_NUM_PRIMS_WRITTEN2

MMIO offset 0x05210, 2 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0-1 | 63:0 | Num Prims Written Count | uint |  |

### SO_NUM_PRIMS_WRITTEN3

MMIO offset 0x05218, 2 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0-1 | 63:0 | Num Prims Written Count | uint |  |

### SO_PRIM_STORAGE_NEEDED0

MMIO offset 0x05240, 2 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0-1 | 63:0 | Prim Storage Needed Count | uint |  |

### SO_PRIM_STORAGE_NEEDED1

MMIO offset 0x05248, 2 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0-1 | 63:0 | Prim Storage Needed Count | uint |  |

### SO_PRIM_STORAGE_NEEDED2

MMIO offset 0x05250, 2 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0-1 | 63:0 | Prim Storage Needed Count | uint |  |

### SO_PRIM_STORAGE_NEEDED3

MMIO offset 0x05258, 2 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0-1 | 63:0 | Prim Storage Needed Count | uint |  |

### SO_WRITE_OFFSET0

MMIO offset 0x05280, 1 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 31:2 | Write Offset | offset |  |

### SO_WRITE_OFFSET1

MMIO offset 0x05284, 1 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 31:2 | Write Offset | offset |  |

### SO_WRITE_OFFSET2

MMIO offset 0x05288, 1 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 31:2 | Write Offset | offset |  |

### SO_WRITE_OFFSET3

MMIO offset 0x0528c, 1 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 31:2 | Write Offset | offset |  |

### VCS2_RING_BUFFER_CTL

MMIO offset 0x1203c, 1 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 0 | Ring Buffer Enable | bool |  |
| 0 | 2:1 | Automatic Report Head Pointer | uint | 0=MI_AUTOREPORT_OFF, 1=MI_AUTOREPORT_64KB, 2=MI_AUTOREPORT_4KB, 3=MI_AUTOREPORT_128KB |
| 0 | 8 | Disable Register Accesses | bool |  |
| 0 | 10 | Semaphore Wait | bool |  |
| 0 | 11 | RBWait | bool |  |
| 0 | 20:12 | Buffer Length (in pages - 1) | uint |  |

### VCS_ACTHD_UDW

MMIO offset 0x1205c, 1 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 15:0 | Head Pointer Upper DWORD | uint | default 0 |

### VCS_INSTDONE

MMIO offset 0x1206c, 1 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 0 | Ring Enable | bool |  |
| 0 | 1 | USB Done | bool |  |
| 0 | 2 | QRC Done | bool |  |
| 0 | 3 | SEC Done | bool |  |
| 0 | 4 | MPC Done | bool |  |
| 0 | 5 | VFT Done | bool |  |
| 0 | 6 | BSP Done | bool |  |
| 0 | 7 | VLF Done | bool |  |
| 0 | 8 | VOP Done | bool |  |
| 0 | 9 | VMC Done | bool |  |
| 0 | 10 | VIP Done | bool |  |
| 0 | 11 | VIT Done | bool |  |
| 0 | 12 | VDS Done | bool |  |
| 0 | 13 | VMX Done | bool |  |
| 0 | 14 | VCP Done | bool |  |
| 0 | 15 | VCD Done | bool |  |
| 0 | 16 | VAD Done | bool |  |
| 0 | 17 | VMD Done | bool |  |
| 0 | 18 | VIS Done | bool |  |
| 0 | 19 | VAC Done | bool |  |
| 0 | 20 | VAM Done | bool |  |
| 0 | 21 | JPG Done | bool |  |
| 0 | 22 | VBP Done | bool |  |
| 0 | 23 | VHR Done | bool |  |
| 0 | 24 | VCI Done | bool |  |
| 0 | 25 | VCR Done | bool |  |
| 0 | 26 | VIN Done | bool |  |
| 0 | 27 | VPR Done | bool |  |
| 0 | 28 | VTQ Done | bool |  |
| 0 | 29 | Reserved | bool |  |
| 0 | 30 | VCS Done | bool |  |
| 0 | 31 | GAC Done | bool |  |

### VCS_RING_BUFFER_CTL

MMIO offset 0x1203c, 1 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 0 | Ring Buffer Enable | bool |  |
| 0 | 2:1 | Automatic Report Head Pointer | uint | 0=MI_AUTOREPORT_OFF, 1=MI_AUTOREPORT_64KB, 2=MI_AUTOREPORT_4KB, 3=MI_AUTOREPORT_128KB |
| 0 | 8 | Disable Register Accesses | bool |  |
| 0 | 10 | Semaphore Wait | bool |  |
| 0 | 11 | RBWait | bool |  |
| 0 | 20:12 | Buffer Length (in pages - 1) | uint |  |

### VECS_ACTHD_UDW

MMIO offset 0x1a05c, 1 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 15:0 | Head Pointer Upper DWORD | uint | default 0 |

### VECS_INSTDONE

MMIO offset 0x1a06c, 1 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 0 | Ring Enable | bool |  |
| 0 | 30 | VECS Done | bool |  |
| 0 | 31 | GAM Done | bool |  |

### VECS_RING_BUFFER_CTL

MMIO offset 0x1a03c, 1 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0 | 0 | Ring Buffer Enable | bool |  |
| 0 | 2:1 | Automatic Report Head Pointer | uint | 0=MI_AUTOREPORT_OFF, 1=MI_AUTOREPORT_64KB, 2=MI_AUTOREPORT_4KB, 3=MI_AUTOREPORT_128KB |
| 0 | 8 | Disable Register Accesses | bool |  |
| 0 | 10 | Semaphore Wait | bool |  |
| 0 | 11 | RBWait | bool |  |
| 0 | 20:12 | Buffer Length (in pages - 1) | uint |  |

### VS_INVOCATION_COUNT

MMIO offset 0x02320, 2 DW.

| DW | Bits | Field | Type | Default / values |
|---:|:-----|:------|:-----|:-----------------|
| 0-1 | 63:0 | VS Invocation Count Report | uint |  |
