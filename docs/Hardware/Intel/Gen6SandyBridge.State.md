# Intel Gen6 Sandy Bridge: state structures, enumerations and described registers

Companion to [Gen6SandyBridge.md](Gen6SandyBridge.md). This file is generated; do not edit it by hand.

Source: Mesa `src/intel/genxml/gen60.xml` with the descriptions it imports (`gen50.xml`, `gen45.xml`, `gen40.xml`), Mesa commit
3a97c266.

The structures here are the indirect state objects that commands point to (surface state, sampler state, viewports, blend, colour
calculator, depth/stencil, binding tables), the sub-structures embedded in commands (vertex buffer and element descriptions, constant
bodies, attribute overrides) and the video sub-structures. Table columns are as in
[Gen6SandyBridge.Commands.md](Gen6SandyBridge.Commands.md): dword index, bit range, field, type, values. A structure's size is in
dwords of 32 bits. The register section lists only the registers the description files model bit by bit; the full register reference
is in the main document.


## Enumerations

| Enum | Prefix | Values |
|------|--------|--------|
| 3D_Color_Buffer_Blend_Factor | BLENDFACTOR | 1=ONE, 2=SRC_COLOR, 3=SRC_ALPHA, 4=DST_ALPHA, 5=DST_COLOR, 6=SRC_ALPHA_SATURATE, 7=CONST_COLOR, 8=CONST_ALPHA, 9=SRC1_COLOR, 10=SRC1_ALPHA, 17=ZERO, 18=INV_SRC_COLOR, 19=INV_SRC_ALPHA, 20=INV_DST_ALPHA, 21=INV_DST_COLOR, 23=INV_CONST_COLOR, 24=INV_CONST_ALPHA, 25=INV_SRC1_COLOR, 26=INV_SRC1_ALPHA |
| 3D_Color_Buffer_Blend_Function | BLENDFUNCTION | 0=ADD, 1=SUBTRACT, 2=REVERSE_SUBTRACT, 3=MIN, 4=MAX |
| 3D_Compare_Function | COMPAREFUNCTION | 0=ALWAYS, 1=NEVER, 2=LESS, 3=EQUAL, 4=LEQUAL, 5=GREATER, 6=NOTEQUAL, 7=GEQUAL |
| 3D_Logic_Op_Function | LOGICOP | 0=CLEAR, 1=NOR, 2=AND_INVERTED, 3=COPY_INVERTED, 4=AND_REVERSE, 5=INVERT, 6=XOR, 7=NAND, 8=AND, 9=EQUIV, 10=NOOP, 11=OR_INVERTED, 12=COPY, 13=OR_REVERSE, 14=OR, 15=SET |
| 3D_Prim_Topo_Type | 3DPRIM | 1=POINTLIST, 2=LINELIST, 3=LINESTRIP, 4=TRILIST, 5=TRISTRIP, 6=TRIFAN, 7=QUADLIST, 8=QUADSTRIP, 9=LINELIST_ADJ, 10=LINESTRIP_ADJ, 11=TRILIST_ADJ, 12=TRISTRIP_ADJ, 13=TRISTRIP_REVERSE, 14=POLYGON, 15=RECTLIST, 16=LINELOOP, 17=POINTLIST _BF, 18=LINESTRIP_CONT, 19=LINESTRIP_BF, 20=LINESTRIP_CONT_BF, 22=TRIFAN_NOSTIPPLE |
| 3D_Stencil_Operation | STENCILOP | 0=KEEP, 1=ZERO, 2=REPLACE, 3=INCRSAT, 4=DECRSAT, 5=INCR, 6=DECR, 7=INVERT |
| 3D_Vertex_Component_Control | VFCOMP | 0=NOSTORE, 1=STORE_SRC, 2=STORE_0, 3=STORE_1_FP, 4=STORE_1_INT, 5=STORE_VID, 6=STORE_IID, 7=STORE_PID |
| Texture Coordinate Mode | TCM | 0=WRAP, 1=MIRROR, 2=CLAMP, 3=CUBE, 4=CLAMP_BORDER, 5=MIRROR_ONCE |

## State structures

### 3DSTATE_CONSTANT_BODY

4 dwords

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 4:0 | Constant Buffer 0 Read Length | uint |  |
| 0 | 31:5 | Pointer to Constant Buffer 0 | offset |  |
| 1 | 4:0 | Constant Buffer 1 Read Length | uint |  |
| 1 | 31:5 | Pointer to Constant Buffer 1 | address |  |
| 2 | 4:0 | Constant Buffer 2 Read Length | uint |  |
| 2 | 31:5 | Pointer to Constant Buffer 2 | address |  |
| 3 | 4:0 | Constant Buffer 3 Read Length | uint |  |
| 3 | 31:5 | Pointer to Constant Buffer 3 | address |  |

### BINDING_TABLE_STATE

1 dwords

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 31:5 | Surface State Pointer | offset |  |

### BLEND_STATE

variable length

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0+ |  | *group: variable count of 64 bits each, starting at dword 0* |  |  |
| +0-1 | 63:0 | [n] Entry | BLEND_STATE_ENTRY |  |

### BLEND_STATE_ENTRY

2 dwords

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 4:0 | Destination Blend Factor | 3D_Color_Buffer_Blend_Factor |  |
| 0 | 9:5 | Source Blend Factor | 3D_Color_Buffer_Blend_Factor |  |
| 0 | 13:11 | Color Blend Function | 3D_Color_Buffer_Blend_Function |  |
| 0 | 19:15 | Destination Alpha Blend Factor | 3D_Color_Buffer_Blend_Factor |  |
| 0 | 24:20 | Source Alpha Blend Factor | 3D_Color_Buffer_Blend_Factor |  |
| 0 | 28:26 | Alpha Blend Function | 3D_Color_Buffer_Blend_Function |  |
| 0 | 30 | Independent Alpha Blend Enable | bool |  |
| 0 | 31 | Color Buffer Blend Enable | bool |  |
| 1 | 0 | Post-Blend Color Clamp Enable | bool |  |
| 1 | 1 | Pre-Blend Color Clamp Enable | bool |  |
| 1 | 3:2 | Color Clamp Range | uint | 0=COLORCLAMP_UNORM, 1=COLORCLAMP_SNORM, 2=COLORCLAMP_RTFORMAT |
| 1 | 9:8 | Y Dither Offset | uint |  |
| 1 | 11:10 | X Dither Offset | uint |  |
| 1 | 12 | Color Dither Enable | bool |  |
| 1 | 15:13 | Alpha Test Function | 3D_Compare_Function |  |
| 1 | 16 | Alpha Test Enable | bool |  |
| 1 | 21:18 | Logic Op Function | 3D_Logic_Op_Function |  |
| 1 | 22 | Logic Op Enable | bool |  |
| 1 | 24 | Write Disable Blue | bool |  |
| 1 | 25 | Write Disable Green | bool |  |
| 1 | 26 | Write Disable Red | bool |  |
| 1 | 27 | Write Disable Alpha | bool |  |
| 1 | 29 | AlphaToCoverage Dither Enable | bool |  |
| 1 | 30 | AlphaToOne Enable | bool |  |
| 1 | 31 | AlphaToCoverage Enable | bool |  |

### CC_VIEWPORT

2 dwords

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 31:0 | Minimum Depth | float |  |
| 1 | 31:0 | Maximum Depth | float |  |

### CLIP_VIEWPORT

4 dwords

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 31:0 | XMin Clip Guardband | float |  |
| 1 | 31:0 | XMax Clip Guardband | float |  |
| 2 | 31:0 | YMin Clip Guardband | float |  |
| 3 | 31:0 | YMax Clip Guardband | float |  |

### COLOR_CALC_STATE

6 dwords

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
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

### DEPTH_STENCIL_STATE

3 dwords

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 5:3 | Backface Stencil Pass Depth Pass Op | 3D_Stencil_Operation |  |
| 0 | 8:6 | Backface Stencil Pass Depth Fail Op | 3D_Stencil_Operation |  |
| 0 | 11:9 | Backface Stencil Fail Op | 3D_Stencil_Operation |  |
| 0 | 14:12 | Backface Stencil Test Function | 3D_Compare_Function |  |
| 0 | 15 | Double Sided Stencil Enable | bool |  |
| 0 | 18 | Stencil Buffer Write Enable | bool |  |
| 0 | 21:19 | Stencil Pass Depth Pass Op | 3D_Stencil_Operation |  |
| 0 | 24:22 | Stencil Pass Depth Fail Op | 3D_Stencil_Operation |  |
| 0 | 27:25 | Stencil Fail Op | 3D_Stencil_Operation |  |
| 0 | 30:28 | Stencil Test Function | 3D_Compare_Function |  |
| 0 | 31 | Stencil Test Enable | bool |  |
| 1 | 7:0 | Backface Stencil Write Mask | uint |  |
| 1 | 15:8 | Backface Stencil Test Mask | uint |  |
| 1 | 23:16 | Stencil Write Mask | uint |  |
| 1 | 31:24 | Stencil Test Mask | uint |  |
| 2 | 26 | Depth Buffer Write Enable | bool |  |
| 2 | 29:27 | Depth Test Function | 3D_Compare_Function |  |
| 2 | 31 | Depth Test Enable | bool |  |

### INTERFACE_DESCRIPTOR_DATA

8 dwords

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 31:6 | Kernel Start Pointer | offset |  |
| 1 | 7 | Software Exception Enable | bool |  |
| 1 | 11 | Mask Stack Exception Enable | bool |  |
| 1 | 13 | Illegal Opcode Exception Enable | bool |  |
| 1 | 16 | Floating Point Mode | uint | 0=IEEE-754, 1=Alternate |
| 1 | 17 | Thread Priority | uint | 0=Normal Priority, 1=High Priority |
| 1 | 18 | Single Program Flow | bool |  |
| 2 | 4:2 | Sampler Count | uint | 0=No samplers used, 1=Between 1 and 4 samplers used, 2=Between 5 and 8 samplers used, 3=Between 9 and 12 samplers used, 4=Between 13 and 16 samplers used |
| 2 | 31:5 | Sampler State Pointer | offset |  |
| 3 | 4:0 | Binding Table Entry Count | uint |  |
| 3 | 31:5 | Binding Table Pointer | offset |  |
| 4 | 15:0 | Constant URB Entry Read Offset | uint |  |
| 4 | 31:16 | Constant URB Entry Read Length | uint |  |
| 5 | 3:0 | Barrier ID | uint |  |
| 5 | 15:8 | Barrier Return Byte | uint |  |
| 5 | 31:24 | Barrier Return GRF Offset | uint |  |

### MEMORY_OBJECT_CONTROL_STATE

1 dwords

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 1:0 | Cacheability Control | uint |  |
| 0 | 2 | Graphics Data Type (GFDT) | uint |  |

### PALETTE_ENTRY

1 dwords

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 7:0 | Blue | uint |  |
| 0 | 15:8 | Green | uint |  |
| 0 | 23:16 | Red | uint |  |
| 0 | 31:24 | Alpha | uint |  |

### RENDER_SURFACE_STATE

6 dwords

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 0 | Cube Face Enable - Positive Z | bool |  |
| 0 | 1 | Cube Face Enable - Negative Z | bool |  |
| 0 | 2 | Cube Face Enable - Positive Y | bool |  |
| 0 | 3 | Cube Face Enable - Negative Y | bool |  |
| 0 | 4 | Cube Face Enable - Positive X | bool |  |
| 0 | 5 | Cube Face Enable - Negative X | bool |  |
| 0 | 7:6 | Media Boundary Pixel Mode | uint | 0=NORMAL_MODE, 2=PROGRESSIVE_FRAME, 3=INTERLACED_FRAME |
| 0 | 8 | Render Cache Read Write Mode | uint | 0=WRITE_ONLY, 1=READ_WRITE |
| 0 | 9 | Cube Map Corner Mode | uint | 0=CUBE_REPLICATE, 1=CUBE_AVERAGE |
| 0 | 10 | MIP Map Layout Mode | uint | 0=MIPLAYOUT_BELOW, 1=MIPLAYOUT_RIGHT |
| 0 | 11 | Vertical Line Stride Offset | uint |  |
| 0 | 12 | Vertical Line Stride | uint |  |
| 0 | 26:18 | Surface Format | uint |  |
| 0 | 27 | Data Return Format | uint | 0=DATA_RETURN_FLOAT32 |
| 0 | 31:29 | Surface Type | uint | 0=SURFTYPE_1D, 1=SURFTYPE_2D, 2=SURFTYPE_3D, 3=SURFTYPE_CUBE, 4=SURFTYPE_BUFFER, 7=SURFTYPE_NULL |
| 1 | 31:0 | Surface Base Address | address |  |
| 2 | 1:0 | Render Target Rotation | uint | 0=RTROTATE_0DEG, 1=RTROTATE_90DEG, 3=RTROTATE_270DEG |
| 2 | 5:2 | MIP Count / LOD | uint |  |
| 2 | 18:6 | Width | uint |  |
| 2 | 31:19 | Height | uint |  |
| 3 | 0 | Tile Walk | uint | 0=TILEWALK_XMAJOR, 1=TILEWALK_YMAJOR |
| 3 | 1 | Tiled Surface | bool |  |
| 3 | 19:3 | Surface Pitch | uint |  |
| 3 | 31:21 | Depth | uint |  |
| 4 | 2:0 | Multisample Position Palette Index | uint |  |
| 4 | 6:4 | Number of Multisamples | uint | 0=MULTISAMPLECOUNT_1, 2=MULTISAMPLECOUNT_4 |
| 4 | 16:8 | Render Target View Extent | uint |  |
| 4 | 27:17 | Minimum Array Element | uint |  |
| 4 | 31:28 | Surface Min LOD | uint |  |
| 5 | 19:16 | MOCS | uint |  |
| 5 | 23:20 | Y Offset | uint |  |
| 5 | 24 | Surface Vertical Alignment | uint | 0=VALIGN_2, 1=VALIGN_4 |
| 5 | 31:25 | X Offset | uint |  |

### SAMPLER_BORDER_COLOR_STATE

12 dwords

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 7:0 | Border Color Unorm Red | uint |  |
| 0 | 15:8 | Border Color Unorm Green | uint |  |
| 0 | 23:16 | Border Color Unorm Blue | uint |  |
| 0 | 31:24 | Border Color Unorm Alpha | uint |  |
| 1 | 31:0 | Border Color Float Red | float |  |
| 2 | 31:0 | Border Color Float Green | float |  |
| 3 | 31:0 | Border Color Float Blue | float |  |
| 4 | 31:0 | Border Color Float Alpha | float |  |
| 5 | 15:0 | Border Color Float16 Red | uint |  |
| 5 | 31:16 | Border Color Float16 Green | uint |  |
| 6 | 15:0 | Border Color Float16 Blue | uint |  |
| 6 | 31:16 | Border Color Float16 Alpha | uint |  |
| 7 | 15:0 | Border Color Unorm16 Red | uint |  |
| 7 | 31:16 | Border Color Unorm16 Green | uint |  |
| 8 | 15:0 | Border Color Unorm16 Blue | uint |  |
| 8 | 31:16 | Border Color Unorm16 Alpha | uint |  |
| 9 | 15:0 | Border Color Snorm16 Red | int |  |
| 9 | 31:16 | Border Color Snorm16 Green | int |  |
| 10 | 15:0 | Border Color Snorm16 Blue | int |  |
| 10 | 31:16 | Border Color Snorm16 Alpha | int |  |
| 11 | 7:0 | Border Color Snorm8 Red | int |  |
| 11 | 15:8 | Border Color Snorm8 Green | int |  |
| 11 | 23:16 | Border Color Snorm8 Blue | int |  |
| 11 | 31:24 | Border Color Snorm8 Alpha | int |  |

### SAMPLER_STATE

4 dwords

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 2:0 | Shadow Function | uint | 0=ALWAYS, 1=NEVER, 2=LESS, 3=EQUAL, 4=LEQUAL, 5=GREATER, 6=NOTEQUAL, 7=GEQUAL |
| 0 | 13:3 | Texture LOD Bias | s4.6 |  |
| 0 | 16:14 | Min Mode Filter | uint |  |
| 0 | 19:17 | Mag Mode Filter | uint | 0=NEAREST, 1=LINEAR, 2=ANISOTROPIC, 6=MONO |
| 0 | 21:20 | Mip Mode Filter | uint | 0=NONE, 1=NEAREST, 3=LINEAR |
| 0 | 26:22 | Base Mip Level | u4.1 |  |
| 0 | 27 | Min and Mag State Not Equal | uint | 0=MIN_MAG_EQ, 1=MIN_MAG_NEQ |
| 0 | 28 | LOD PreClamp Enable | uint | 1=OGL |
| 0 | 29 | Texture Border Color Mode | uint | 0=DX10/OGL, 1=DX9 |
| 0 | 31 | Sampler Disable | bool |  |
| 1 | 2:0 | TCZ Address Control Mode | Texture Coordinate Mode |  |
| 1 | 5:3 | TCY Address Control Mode | Texture Coordinate Mode |  |
| 1 | 8:6 | TCX Address Control Mode | Texture Coordinate Mode |  |
| 1 | 9 | Cube Surface Control Mode | uint | 0=CUBECTRLMODE_PROGRAMMED, 1=CUBECTRLMODE_OVERRIDE |
| 1 | 21:12 | Max LOD | u4.6 |  |
| 1 | 31:22 | Min LOD | u4.6 |  |
| 2 | 31:5 | Border Color Pointer | offset |  |
| 3 | 0 | Non-normalized Coordinate Enable | bool |  |
| 3 | 13 | R Address Min Filter Rounding Enable | bool |  |
| 3 | 14 | R Address Mag Filter Rounding Enable | bool |  |
| 3 | 15 | V Address Min Filter Rounding Enable | bool |  |
| 3 | 16 | V Address Mag Filter Rounding Enable | bool |  |
| 3 | 17 | U Address Min Filter Rounding Enable | bool |  |
| 3 | 18 | U Address Mag Filter Rounding Enable | bool |  |
| 3 | 21:19 | Maximum Anisotropy | uint | 0=RATIO 2:1, 1=RATIO 4:1, 2=RATIO 6:1, 3=RATIO 8:1, 4=RATIO 10:1, 5=RATIO 12:1, 6=RATIO 14:1, 7=RATIO 16:1 |
| 3 | 22 | ChromaKey Mode | uint | 0=KEYFILTER_KILL_ON_ANY_MATCH, 1=KEYFILTER_REPLACE_BLACK |
| 3 | 24:23 | ChromaKey Index | uint |  |
| 3 | 25 | ChromaKey Enable | bool |  |
| 3 | 28:26 | Monochrome Filter Width | uint |  |
| 3 | 31:29 | Monochrome Filter Height: Reserved | uint |  |

### SCISSOR_RECT

2 dwords

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 15:0 | Scissor Rectangle X Min | uint |  |
| 0 | 31:16 | Scissor Rectangle Y Min | uint |  |
| 1 | 15:0 | Scissor Rectangle X Max | uint |  |
| 1 | 31:16 | Scissor Rectangle Y Max | uint |  |

### SF_OUTPUT_ATTRIBUTE_DETAIL

1 dwords

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 4:0 | Source Attribute | uint |  |
| 0 | 7:6 | Swizzle Select | uint | 0=INPUTATTR, 1=INPUTATTR_FACING, 2=INPUTATTR_W, 3=INPUTATTR_FACING_W |
| 0 | 10:9 | Constant Source | uint | 0=CONST_0000, 1=CONST_0001_FLOAT, 2=CONST_1111_FLOAT, 3=PRIM_ID |
| 0 | 11 | Swizzle Control Mode | uint |  |
| 0 | 12 | Component Override X | bool |  |
| 0 | 13 | Component Override Y | bool |  |
| 0 | 14 | Component Override Z | bool |  |
| 0 | 15 | Component Override W | bool |  |

### SF_VIEWPORT

8 dwords

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 31:0 | Viewport Matrix Element m00 | float |  |
| 1 | 31:0 | Viewport Matrix Element m11 | float |  |
| 2 | 31:0 | Viewport Matrix Element m22 | float | 0=Excludes DWord (0,1) |
| 3 | 31:0 | Viewport Matrix Element m30 | float |  |
| 4 | 31:0 | Viewport Matrix Element m31 | float |  |
| 5 | 31:0 | Viewport Matrix Element m32 | float |  |

### VERTEX_BUFFER_STATE

4 dwords

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 11:0 | Buffer Pitch | uint |  |
| 0 | 12 | Vertex Fetch Invalidate | bool | default 0 |
| 0 | 13 | Null Vertex Buffer | bool |  |
| 0 | 19:16 | MOCS | uint |  |
| 0 | 20 | Buffer Access Type | uint | 0=VERTEXDATA, 1=INSTANCEDATA |
| 0 | 31:26 | Vertex Buffer Index | uint |  |
| 1 | 31:0 | Buffer Starting Address | address |  |
| 2 | 31:0 | End Address | address |  |
| 3 | 31:0 | Instance Data Step Rate | uint |  |

### VERTEX_ELEMENT_STATE

2 dwords

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 11:0 | Source Element Offset | uint |  |
| 0 | 15 | Edge Flag Enable | bool |  |
| 0 | 24:16 | Source Element Format | uint |  |
| 0 | 25 | Valid | bool |  |
| 0 | 31:26 | Vertex Buffer Index | uint |  |
| 1 | 18:16 | Component 3 Control | 3D_Vertex_Component_Control |  |
| 1 | 22:20 | Component 2 Control | 3D_Vertex_Component_Control |  |
| 1 | 26:24 | Component 1 Control | 3D_Vertex_Component_Control |  |
| 1 | 30:28 | Component 0 Control | 3D_Vertex_Component_Control |  |

## Registers described in genxml

### BCS_FAULT_REG

MMIO offset `0x04294`, 1 dword(s)

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 0 | Valid Bit | bool |  |
| 0 | 2:1 | Fault Type | uint | 0=Page Fault, 1=Invalid PD Fault, 2=Unloaded PD Fault, 3=Invalid and Unloaded PD fault |
| 0 | 10:3 | SRCID of Fault | uint |  |
| 0 | 11 | GTTSEL | uint | 0=PPGTT, 1=GGTT |
| 0 | 31:12 | Virtual Address of Fault | address |  |

### BCS_INSTDONE

MMIO offset `0x2206c`, 1 dword(s)

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 0 | Ring Enable | bool |  |
| 0 | 1 | Blitter IDLE | bool | default 1 |
| 0 | 2 | GAB IDLE | bool | default 1 |
| 0 | 3 | BCS Done | bool | default 1 |

### BCS_RING_BUFFER_CTL

MMIO offset `0x2203c`, 1 dword(s)

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 0 | Ring Buffer Enable | bool |  |
| 0 | 2:1 | Automatic Report Head Pointer | uint | 0=MI_AUTOREPORT_OFF, 1=MI_AUTOREPORT_64KB, 2=MI_AUTOREPORT_4KB, 3=MI_AUTOREPORT_128KB |
| 0 | 8 | Disable Register Accesses | bool |  |
| 0 | 10 | Semaphore Wait | bool |  |
| 0 | 11 | RBWait | bool |  |
| 0 | 20:12 | Buffer Length (in pages - 1) | uint |  |

### GFX_ARB_ERROR_RPT

MMIO offset `0x040a0`, 1 dword(s)

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 0 | TLB Page Fault Error | bool |  |
| 0 | 1 | Context Page Fault Error | bool |  |
| 0 | 2 | Invalid Page Directory entry error | bool |  |
| 0 | 3 | Hardware Status Page Fault Error | bool |  |
| 0 | 4 | TLB Page VTD Translation Error | bool |  |
| 0 | 5 | Context Page VTD Translation Error | bool |  |
| 0 | 6 | Page Directory Entry VTD Translation Error | bool |  |
| 0 | 7 | Hardware Status Page VTD Translation Error | bool |  |
| 0 | 8 | Unloaded PD Error | bool |  |

### INSTDONE_1

MMIO offset `0x0206c`, 1 dword(s)

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 0 | PRB0 Ring Enable | bool |  |
| 0 | 1 | AVS Done | bool |  |
| 0 | 2 | HIZ Done | bool |  |
| 0 | 3 | GW Done | bool |  |
| 0 | 4 | TS Done | bool |  |
| 0 | 6 | TD Done | bool |  |
| 0 | 7 | VFE Done | bool |  |
| 0 | 8 | IEF Done | bool |  |
| 0 | 9 | VSC Done | bool |  |
| 0 | 10 | ISC2/3 Done | bool |  |
| 0 | 11 | ISC1/0 Done | bool |  |
| 0 | 12 | IC0 Done | bool |  |
| 0 | 13 | IC1 Done | bool |  |
| 0 | 14 | IC2 Done | bool |  |
| 0 | 15 | IC3 Done | bool |  |
| 0 | 16 | EU00 Done | bool |  |
| 0 | 17 | EU01 Done | bool |  |
| 0 | 18 | EU02 Done | bool |  |
| 0 | 19 | MA0 Done | bool |  |
| 0 | 20 | EU10 Done | bool |  |
| 0 | 21 | EU11 Done | bool |  |
| 0 | 22 | EU12 Done | bool |  |
| 0 | 23 | MA1 Done | bool |  |
| 0 | 24 | EU20 Done | bool |  |
| 0 | 25 | EU21 Done | bool |  |
| 0 | 26 | EU22 Done | bool |  |
| 0 | 27 | MA2 Done | bool |  |
| 0 | 28 | EU30 Done | bool |  |
| 0 | 29 | EU31 Done | bool |  |
| 0 | 30 | EU32 Done | bool |  |
| 0 | 31 | MA3 Done | bool |  |

### INSTDONE_2

MMIO offset `0x0207c`, 1 dword(s)

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 0 | VF Done | bool |  |
| 0 | 1 | VS0 Done | bool |  |
| 0 | 2 | GS Done | bool |  |
| 0 | 3 | CL Done | bool |  |
| 0 | 4 | SF Done | bool |  |
| 0 | 5 | VME Done | bool |  |
| 0 | 6 | PL Done | bool |  |
| 0 | 7 | SO Done | bool |  |
| 0 | 8 | SI Done | bool |  |
| 0 | 9 | DG Done | bool |  |
| 0 | 10 | FT Done | bool |  |
| 0 | 11 | DM Done | bool |  |
| 0 | 12 | SC Done | bool |  |
| 0 | 13 | FL Done | bool |  |
| 0 | 14 | QC Done | bool |  |
| 0 | 15 | SVSM Done | bool |  |
| 0 | 16 | WMFE Done | bool |  |
| 0 | 17 | IZ Done | bool |  |
| 0 | 18 | PSD Done | bool |  |
| 0 | 19 | DAP Done | bool |  |
| 0 | 20 | RCZ Done | bool |  |
| 0 | 21 | VDI Done | bool |  |
| 0 | 22 | RCPBE Done | bool |  |
| 0 | 23 | RCPFE Done | bool |  |
| 0 | 24 | MT Done | bool |  |
| 0 | 25 | ISC Done | bool |  |
| 0 | 26 | SVG Done | bool |  |
| 0 | 27 | RCC Done | bool |  |
| 0 | 28 | SVRW Done | bool |  |
| 0 | 29 | WMBE Done | bool |  |
| 0 | 30 | CS Done | bool |  |
| 0 | 31 | GAM Done | bool |  |

### INSTPM

MMIO offset `0x020c0`, 1 dword(s)

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 1 | 3D State Instruction Disable | bool |  |
| 0 | 2 | 3D Rendering Instruction Disable | bool |  |
| 0 | 3 | Media Instruction Disable | bool |  |
| 0 | 6 | CONSTANT_BUFFER Address Offset Disable | bool |  |
| 0 | 17 | 3D State Instruction Disable Mask | bool |  |
| 0 | 18 | 3D Rendering Instruction Disable Mask | bool |  |
| 0 | 19 | Media Instruction Disable Mask | bool |  |
| 0 | 22 | CONSTANT_BUFFER Address Offset Disable Mask | bool |  |

### RCS_FAULT_REG

MMIO offset `0x04094`, 1 dword(s)

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 0 | Valid Bit | bool |  |
| 0 | 2:1 | Fault Type | uint | 0=Page Fault, 1=Invalid PD Fault, 2=Unloaded PD Fault, 3=Invalid and Unloaded PD fault |
| 0 | 10:3 | SRCID of Fault | uint |  |
| 0 | 11 | GTTSEL | uint | 0=PPGTT, 1=GGTT |
| 0 | 31:12 | Virtual Address of Fault | address |  |

### RCS_RING_BUFFER_CTL

MMIO offset `0x0203c`, 1 dword(s)

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 0 | Ring Buffer Enable | bool |  |
| 0 | 2:1 | Automatic Report Head Pointer | uint | 0=MI_AUTOREPORT_OFF, 1=MI_AUTOREPORT_64KBMI_AUTOREPORT_4KB, 3=MI_AUTOREPORT_128KB |
| 0 | 10 | Semaphore Wait | bool |  |
| 0 | 11 | RBWait | bool |  |
| 0 | 20:12 | Buffer Length (in pages - 1) | uint |  |

### RPSTAT1

MMIO offset `0x0a01c`, 1 dword(s)

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 6:0 | Previous GT Frequency | uint |  |
| 0 | 14:7 | Current GT Frequency | uint |  |

### VCS_FAULT_REG

MMIO offset `0x04194`, 1 dword(s)

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 0 | Valid Bit | bool |  |
| 0 | 2:1 | Fault Type | uint | 0=Page Fault, 1=Invalid PD Fault, 2=Unloaded PD Fault, 3=Invalid and Unloaded PD fault |
| 0 | 10:3 | SRCID of Fault | uint |  |
| 0 | 11 | GTTSEL | uint | 0=PPGTT, 1=GGTT |
| 0 | 31:12 | Virtual Address of Fault | address |  |

### VCS_INSTDONE

MMIO offset `0x1206c`, 1 dword(s)

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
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
| 0 | 30 | VCS Done | bool |  |
| 0 | 31 | GAC Done | bool |  |

### VCS_RING_BUFFER_CTL

MMIO offset `0x1203c`, 1 dword(s)

| DW | Bits | Field | Type | Values / default |
|----|------|-------|------|------------------|
| 0 | 0 | Ring Buffer Enable | bool |  |
| 0 | 2:1 | Automatic Report Head Pointer | uint | 0=MI_AUTOREPORT_OFF, 1=MI_AUTOREPORT_64KB, 2=MI_AUTOREPORT_4KB, 3=MI_AUTOREPORT_128KB |
| 0 | 8 | Disable Register Accesses | bool |  |
| 0 | 10 | Semaphore Wait | bool |  |
| 0 | 11 | RBWait | bool |  |
| 0 | 20:12 | Buffer Length (in pages - 1) | uint |  |

