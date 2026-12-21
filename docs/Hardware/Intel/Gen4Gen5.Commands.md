# Intel Gen4 / Gen4.5 / Gen5: command and state-structure reference

Companion to [Gen4Gen5.md](Gen4Gen5.md). Generated from the Mesa packet database (`src/intel/genxml/gen40.xml`, `gen45.xml`,
`gen50.xml`, Mesa commit 3a97c266) by a script; do not edit by hand. `gen45.xml` inherits everything from `gen40.xml` that it does not
redefine, and `gen50.xml` inherits from `gen45.xml` in the same way; this file resolves that inheritance and shows one table per
distinct layout, headed by the generations it applies to (4 = 965G/GM, 4.5 = G45/GM45, 5 = Ironlake).

Conventions:

- DWord numbers count 32-bit little-endian words from the start of the packet or structure; bit 0 is the least significant bit.
- `type`: `uint`/`int` plain integers; `bool` one bit; `float` IEEE-754 single; `address` a graphics address (the low bits that other
  fields occupy are assumed zero; the value needs a relocation or a known GTT offset); `offset` an offset from a base set by
  STATE_BASE_ADDRESS; `uN.M`/`sN.M` unsigned/signed fixed point with N integer and M fraction bits; `ufixed`/`sfixed` likewise; a name
  in capitals is an embedded structure or an enumeration defined in this file.
- "header" is dword 0 with every field that has a default filled in. For packets with "bias 2" the DWord Length field holds (total
  dwords - 2); bias 1 packets are a single dword with no length field. "default" on DWord Length is the value for the fixed-size form.
- A group row introduces a repeated element; rows prefixed `+` give dword offsets inside one element.

## Enumerations

### 3D_Color_Buffer_Blend_Factor

Gens 4, 4.5, 5. Prefix `BLENDFACTOR`.

| Value | Name |
|---|---|
| 1 | ONE |
| 2 | SRC_COLOR |
| 3 | SRC_ALPHA |
| 4 | DST_ALPHA |
| 5 | DST_COLOR |
| 6 | SRC_ALPHA_SATURATE |
| 7 | CONST_COLOR |
| 8 | CONST_ALPHA |
| 9 | SRC1_COLOR |
| 10 | SRC1_ALPHA |
| 17 | ZERO |
| 18 | INV_SRC_COLOR |
| 19 | INV_SRC_ALPHA |
| 20 | INV_DST_ALPHA |
| 21 | INV_DST_COLOR |
| 23 | INV_CONST_COLOR |
| 24 | INV_CONST_ALPHA |
| 25 | INV_SRC1_COLOR |
| 26 | INV_SRC1_ALPHA |

### 3D_Color_Buffer_Blend_Function

Gens 4, 4.5, 5. Prefix `BLENDFUNCTION`.

| Value | Name |
|---|---|
| 0 | ADD |
| 1 | SUBTRACT |
| 2 | REVERSE_SUBTRACT |
| 3 | MIN |
| 4 | MAX |

### 3D_Compare_Function

Gens 4, 4.5, 5. Prefix `COMPAREFUNCTION`.

| Value | Name |
|---|---|
| 0 | ALWAYS |
| 1 | NEVER |
| 2 | LESS |
| 3 | EQUAL |
| 4 | LEQUAL |
| 5 | GREATER |
| 6 | NOTEQUAL |
| 7 | GEQUAL |

### 3D_Logic_Op_Function

Gens 4, 4.5, 5. Prefix `LOGICOP`.

| Value | Name |
|---|---|
| 0 | CLEAR |
| 1 | NOR |
| 2 | AND_INVERTED |
| 3 | COPY_INVERTED |
| 4 | AND_REVERSE |
| 5 | INVERT |
| 6 | XOR |
| 7 | NAND |
| 8 | AND |
| 9 | EQUIV |
| 10 | NOOP |
| 11 | OR_INVERTED |
| 12 | COPY |
| 13 | OR_REVERSE |
| 14 | OR |
| 15 | SET |

### 3D_Prim_Topo_Type

Gens 4, 4.5, 5. Prefix `3DPRIM`.

| Value | Name |
|---|---|
| 1 | POINTLIST |
| 2 | LINELIST |
| 3 | LINESTRIP |
| 4 | TRILIST |
| 5 | TRISTRIP |
| 6 | TRIFAN |
| 7 | QUADLIST |
| 8 | QUADSTRIP |
| 9 | LINELIST_ADJ |
| 10 | LINESTRIP_ADJ |
| 11 | TRILIST_ADJ |
| 12 | TRISTRIP_ADJ |
| 13 | TRISTRIP_REVERSE |
| 14 | POLYGON |
| 15 | RECTLIST |
| 16 | LINELOOP |
| 17 | POINTLIST _BF |
| 18 | LINESTRIP_CONT |
| 19 | LINESTRIP_BF |
| 20 | LINESTRIP_CONT_BF |
| 22 | TRIFAN_NOSTIPPLE |

### 3D_Stencil_Operation

Gens 4, 4.5, 5. Prefix `STENCILOP`.

| Value | Name |
|---|---|
| 0 | KEEP |
| 1 | ZERO |
| 2 | REPLACE |
| 3 | INCRSAT |
| 4 | DECRSAT |
| 5 | INCR |
| 6 | DECR |
| 7 | INVERT |

### 3D_Vertex_Component_Control

Gens 4, 4.5, 5. Prefix `VFCOMP`.

| Value | Name |
|---|---|
| 0 | NOSTORE |
| 1 | STORE_SRC |
| 2 | STORE_0 |
| 3 | STORE_1_FP |
| 4 | STORE_1_INT |
| 5 | STORE_VID |
| 6 | STORE_IID |
| 7 | STORE_PID |

### Texture Coordinate Mode

Gens 4, 4.5, 5. Prefix `TCM`.

| Value | Name |
|---|---|
| 0 | WRAP |
| 1 | MIRROR |
| 2 | CLAMP |
| 3 | CUBE |
| 4 | CLAMP_BORDER |
| 5 | MIRROR_ONCE |

## State structures

### CC_VIEWPORT

**Gens 4, 4.5, 5** (length 2 dwords)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 31:0 | Minimum Depth | float |  |
| 1 | 31:0 | Maximum Depth | float |  |

### CLIP_STATE

**Gens 4** (length 11 dwords)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 3:1 | GRF Register Count | uint |  |
| 0 | 31:6 | Kernel Start Pointer | address |  |
| 1 | 7 | Software Exception Enable | bool |  |
| 1 | 11 | Mask Stack Exception Enable | bool |  |
| 1 | 13 | Illegal Opcode Exception Enable | bool |  |
| 1 | 16 | Floating Point Mode | uint | prefix FLOATING_POINT_MODE — 0=IEEE-754; 1=Alternate |
| 1 | 17 | Thread Priority | uint | 0=Normal Priority; 1=High Priority |
| 1 | 25:18 | Binding Table Entry Count | uint |  |
| 1 | 31 | Single Program Flow | bool |  |
| 2 | 3:0 | Per-Thread Scratch Space | uint |  |
| 2 | 31:10 | Scratch Space Base Pointer | address |  |
| 3 | 3:0 | Dispatch GRF Start Register For URB Data | uint |  |
| 3 | 9:4 | Vertex URB Entry Read Offset | uint |  |
| 3 | 16:11 | Vertex URB Entry Read Length | uint |  |
| 3 | 23:18 | Constant URB Entry Read Offset | uint |  |
| 3 | 30:25 | Constant URB Entry Read Length | uint |  |
| 4 | 10 | Clipper Statistics Enable | bool |  |
| 4 | 10 | GS Output Object Statistics Enable | bool |  |
| 4 | 18:11 | Number of URB Entries | uint |  |
| 4 | 23:19 | URB Entry Allocation Size | uint |  |
| 4 | 30:25 | Maximum Number of Threads | uint |  |
| 5 | 15:13 | Clip Mode | uint | prefix CLIPMODE — 0=NORMAL; 1=ALL; 2=CLIP_NON_REJECTED; 3=REJECT_ALL; 4=ACCEPT_ALL |
| 5 | 23:16 | UserClipDistance ClipTest Enable Bitmask | uint |  |
| 5 | 24 | UserClipFlags MustClip Enable | bool |  |
| 5 | 26 | Guardband ClipTest Enable | bool |  |
| 5 | 27 | Viewport Z ClipTest Enable | bool |  |
| 5 | 28 | Viewport XY ClipTest Enable | bool |  |
| 5 | 29 | Vertex Position Space | uint | prefix VPOS — 0=NDCSPACE; 1=SCREENSPACE |
| 5 | 30 | API Mode | uint | prefix APIMODE — 0=OGL; 1=D3D |
| 6 | 31:5 | Clipper Viewport State Pointer | address |  |
| 7 | 31:0 | Screen Space Viewport X Min | float |  |
| 8 | 31:0 | Screen Space Viewport X Max | float |  |
| 9 | 31:0 | Screen Space Viewport Y Min | float |  |
| 10 | 31:0 | Screen Space Viewport Y Max | float |  |

**Gens 4.5** (length 11 dwords)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 3:1 | GRF Register Count | uint |  |
| 0 | 31:6 | Kernel Start Pointer | address |  |
| 1 | 7 | Software Exception Enable | bool |  |
| 1 | 11 | Mask Stack Exception Enable | bool |  |
| 1 | 13 | Illegal Opcode Exception Enable | bool |  |
| 1 | 16 | Floating Point Mode | uint | prefix FLOATING_POINT_MODE — 0=IEEE-754; 1=Alternate |
| 1 | 17 | Thread Priority | uint | 0=Normal Priority; 1=High Priority |
| 1 | 25:18 | Binding Table Entry Count | uint |  |
| 1 | 31 | Single Program Flow | bool |  |
| 2 | 3:0 | Per-Thread Scratch Space | uint |  |
| 2 | 31:10 | Scratch Space Base Pointer | address |  |
| 3 | 3:0 | Dispatch GRF Start Register For URB Data | uint |  |
| 3 | 9:4 | Vertex URB Entry Read Offset | uint |  |
| 3 | 16:11 | Vertex URB Entry Read Length | uint |  |
| 3 | 23:18 | Constant URB Entry Read Offset | uint |  |
| 3 | 30:25 | Constant URB Entry Read Length | uint |  |
| 4 | 10 | Clipper Statistics Enable | bool |  |
| 4 | 10 | GS Output Object Statistics Enable | bool |  |
| 4 | 18:11 | Number of URB Entries | uint |  |
| 4 | 23:19 | URB Entry Allocation Size | uint |  |
| 4 | 30:25 | Maximum Number of Threads | uint |  |
| 5 | 15:13 | Clip Mode | uint | prefix CLIPMODE — 0=NORMAL; 1=ALL; 2=CLIP_NON_REJECTED; 3=REJECT_ALL; 4=ACCEPT_ALL |
| 5 | 23:16 | UserClipDistance ClipTest Enable Bitmask | uint |  |
| 5 | 24 | UserClipFlags MustClip Enable | bool |  |
| 5 | 25 | Negative W ClipTest Enable | bool |  |
| 5 | 26 | Guardband ClipTest Enable | bool |  |
| 5 | 27 | Viewport Z ClipTest Enable | bool |  |
| 5 | 28 | Viewport XY ClipTest Enable | bool |  |
| 5 | 29 | Vertex Position Space | uint | prefix VPOS — 0=NDCSPACE; 1=SCREENSPACE |
| 5 | 30 | API Mode | uint | prefix APIMODE — 0=OGL; 1=D3D |
| 6 | 31:5 | Clipper Viewport State Pointer | address |  |
| 7 | 31:0 | Screen Space Viewport X Min | float |  |
| 8 | 31:0 | Screen Space Viewport X Max | float |  |
| 9 | 31:0 | Screen Space Viewport Y Min | float |  |
| 10 | 31:0 | Screen Space Viewport Y Max | float |  |

**Gens 5** (length 11 dwords)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 3:1 | GRF Register Count | uint |  |
| 0 | 31:6 | Kernel Start Pointer | offset |  |
| 1 | 7 | Software Exception Enable | bool |  |
| 1 | 11 | Mask Stack Exception Enable | bool |  |
| 1 | 13 | Illegal Opcode Exception Enable | bool |  |
| 1 | 16 | Floating Point Mode | uint | prefix FLOATING_POINT_MODE — 0=IEEE-754; 1=Alternate |
| 1 | 17 | Thread Priority | uint | 0=Normal Priority; 1=High Priority |
| 1 | 25:18 | Binding Table Entry Count | uint |  |
| 1 | 31 | Single Program Flow | bool |  |
| 2 | 3:0 | Per-Thread Scratch Space | uint |  |
| 2 | 31:10 | Scratch Space Base Pointer | address |  |
| 3 | 3:0 | Dispatch GRF Start Register For URB Data | uint |  |
| 3 | 9:4 | Vertex URB Entry Read Offset | uint |  |
| 3 | 16:11 | Vertex URB Entry Read Length | uint |  |
| 3 | 23:18 | Constant URB Entry Read Offset | uint |  |
| 3 | 30:25 | Constant URB Entry Read Length | uint |  |
| 4 | 18:11 | Number of URB Entries | uint |  |
| 4 | 23:19 | URB Entry Allocation Size | uint |  |
| 4 | 30:25 | Maximum Number of Threads | uint |  |
| 5 | 15:13 | Clip Mode | uint | prefix CLIPMODE — 0=NORMAL; 1=ALL; 2=CLIP_NON_REJECTED; 3=REJECT_ALL; 4=ACCEPT_ALL |
| 5 | 23:16 | UserClipDistance ClipTest Enable Bitmask | uint |  |
| 5 | 24 | UserClipFlags MustClip Enable | bool |  |
| 5 | 25 | Negative W ClipTest Enable | bool |  |
| 5 | 26 | Guardband ClipTest Enable | bool |  |
| 5 | 27 | Viewport Z ClipTest Enable | bool |  |
| 5 | 28 | Viewport XY ClipTest Enable | bool |  |
| 5 | 29 | Vertex Position Space | uint | prefix VPOS — 0=NDCSPACE; 1=SCREENSPACE |
| 5 | 30 | API Mode | uint | prefix APIMODE — 0=OGL; 1=D3D |
| 6 | 31:5 | Clipper Viewport State Pointer | address |  |
| 7 | 31:0 | Screen Space Viewport X Min | float |  |
| 8 | 31:0 | Screen Space Viewport X Max | float |  |
| 9 | 31:0 | Screen Space Viewport Y Min | float |  |
| 10 | 31:0 | Screen Space Viewport Y Max | float |  |

### CLIP_VIEWPORT

**Gens 4, 4.5, 5** (length 4 dwords)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 31:0 | XMin Clip Guardband | float |  |
| 1 | 31:0 | XMax Clip Guardband | float |  |
| 2 | 31:0 | YMin Clip Guardband | float |  |
| 3 | 31:0 | YMax Clip Guardband | float |  |

### COLOR_CALC_STATE

**Gens 4, 4.5, 5** (length 8 dwords)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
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
| 1 | 7:0 | Backface Stencil Reference Value | uint |  |
| 1 | 15:8 | Stencil Write Mask | uint |  |
| 1 | 23:16 | Stencil Test Mask | uint |  |
| 1 | 31:24 | Stencil Reference Value | uint |  |
| 2 | 0 | Logic Op Enable | bool |  |
| 2 | 11 | Depth Buffer Write Enable | bool |  |
| 2 | 14:12 | Depth Test Function | 3D_Compare_Function |  |
| 2 | 15 | Depth Test Enable | bool |  |
| 2 | 23:16 | Backface Stencil Write Mask | uint |  |
| 2 | 31:24 | Backface Stencil Test Mask | uint |  |
| 3 | 10:8 | Alpha Test Function | 3D_Compare_Function |  |
| 3 | 11 | Alpha Test Enable | bool |  |
| 3 | 12 | Color Buffer Blend Enable | bool |  |
| 3 | 13 | Independent Alpha Blend Enable | bool |  |
| 3 | 15 | Alpha Test Format | uint | 0=ALPHATEST_UNORM8; 1=ALPHATEST_FLOAT32 |
| 4 | 31:5 | CC Viewport State Pointer | address |  |
| 5 | 6:2 | Destination Alpha Blend Factor | 3D_Color_Buffer_Blend_Factor |  |
| 5 | 11:7 | Source Alpha Blend Factor | 3D_Color_Buffer_Blend_Factor |  |
| 5 | 14:12 | Alpha Blend Function | 3D_Color_Buffer_Blend_Function |  |
| 5 | 15 | Statistics Enable | bool |  |
| 5 | 19:16 | Logic Op Function | 3D_Logic_Op_Function |  |
| 5 | 30 | Round Disable Function Disable | bool |  |
| 5 | 31 | Color Dither Enable | bool |  |
| 6 | 0 | Post-Blend Color Clamp Enable | bool |  |
| 6 | 1 | Pre-Blend Color Clamp Enable | bool |  |
| 6 | 3:2 | Color Clamp Range | uint | 0=COLORCLAMP_UNORM; 1=COLORCLAMP_SNORM; 2=COLORCLAMP_RTFORMAT |
| 6 | 16:15 | Y Dither Offset | uint |  |
| 6 | 18:17 | X Dither Offset | uint |  |
| 6 | 23:19 | Destination Blend Factor | 3D_Color_Buffer_Blend_Factor |  |
| 6 | 28:24 | Source Blend Factor | 3D_Color_Buffer_Blend_Factor |  |
| 6 | 31:29 | Color Blend Function | 3D_Color_Buffer_Blend_Function |  |
| 7 | 31:0 | Alpha Reference Value As UNORM8 | uint |  |
| 7 | 31:0 | Alpha Reference Value As FLOAT32 | float |  |

### GS_STATE

**Gens 4** (length 7 dwords)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 3:1 | GRF Register Count | uint |  |
| 0 | 31:6 | Kernel Start Pointer | address |  |
| 1 | 7 | Software Exception Enable | bool |  |
| 1 | 11 | Mask Stack Exception Enable | bool |  |
| 1 | 13 | Illegal Opcode Exception Enable | bool |  |
| 1 | 16 | Floating Point Mode | uint | prefix FLOATING_POINT_MODE — 0=IEEE-754; 1=Alternate |
| 1 | 25:18 | Binding Table Entry Count | uint |  |
| 1 | 31 | Single Program Flow | bool |  |
| 2 | 3:0 | Per-Thread Scratch Space | uint |  |
| 2 | 31:10 | Scratch Space Base Pointer | address |  |
| 3 | 3:0 | Dispatch GRF Start Register For URB Data | uint |  |
| 3 | 9:4 | Vertex URB Entry Read Offset | uint |  |
| 3 | 16:11 | Vertex URB Entry Read Length | uint |  |
| 3 | 23:18 | Constant URB Entry Read Offset | uint |  |
| 3 | 30:25 | Constant URB Entry Read Length | uint |  |
| 4 | 18:11 | Number of URB Entries | uint |  |
| 4 | 23:19 | URB Entry Allocation Size | uint |  |
| 4 | 30:25 | Maximum Number of Threads | uint |  |
| 5 | 2:0 | Sampler Count | uint |  |
| 5 | 31:5 | Sampler State Pointer | address |  |
| 6 | 3:0 | Maximum VPIndex | uint |  |
| 6 | 29 | Discard Adjacency | bool |  |
| 6 | 30 | Reorder Enable | bool |  |

**Gens 4.5** (length 7 dwords)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 3:1 | GRF Register Count | uint |  |
| 0 | 31:6 | Kernel Start Pointer | address |  |
| 1 | 7 | Software Exception Enable | bool |  |
| 1 | 11 | Mask Stack Exception Enable | bool |  |
| 1 | 13 | Illegal Opcode Exception Enable | bool |  |
| 1 | 16 | Floating Point Mode | uint | prefix FLOATING_POINT_MODE — 0=IEEE-754; 1=Alternate |
| 1 | 25:18 | Binding Table Entry Count | uint |  |
| 1 | 31 | Single Program Flow | bool |  |
| 2 | 3:0 | Per-Thread Scratch Space | uint |  |
| 2 | 31:10 | Scratch Space Base Pointer | address |  |
| 3 | 3:0 | Dispatch GRF Start Register For URB Data | uint |  |
| 3 | 9:4 | Vertex URB Entry Read Offset | uint |  |
| 3 | 16:11 | Vertex URB Entry Read Length | uint |  |
| 3 | 23:18 | Constant URB Entry Read Offset | uint |  |
| 3 | 30:25 | Constant URB Entry Read Length | uint |  |
| 4 | 8 | Rendering Enable | bool |  |
| 4 | 10 | GS Statistics Enable | bool |  |
| 4 | 18:11 | Number of URB Entries | uint |  |
| 4 | 23:19 | URB Entry Allocation Size | uint |  |
| 4 | 30:25 | Maximum Number of Threads | uint |  |
| 5 | 2:0 | Sampler Count | uint |  |
| 5 | 31:5 | Sampler State Pointer | address |  |
| 6 | 3:0 | Maximum VPIndex | uint |  |
| 6 | 29 | Discard Adjacency | bool |  |
| 6 | 30 | Reorder Enable | bool |  |

**Gens 5** (length 7 dwords)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 3:1 | GRF Register Count | uint |  |
| 0 | 31:6 | Kernel Start Pointer | offset |  |
| 1 | 7 | Software Exception Enable | bool |  |
| 1 | 11 | Mask Stack Exception Enable | bool |  |
| 1 | 13 | Illegal Opcode Exception Enable | bool |  |
| 1 | 16 | Floating Point Mode | uint | prefix FLOATING_POINT_MODE — 0=IEEE-754; 1=Alternate |
| 1 | 25:18 | Binding Table Entry Count | uint |  |
| 1 | 31 | Single Program Flow | bool |  |
| 2 | 3:0 | Per-Thread Scratch Space | uint |  |
| 2 | 31:10 | Scratch Space Base Pointer | address |  |
| 3 | 3:0 | Dispatch GRF Start Register For URB Data | uint |  |
| 3 | 9:4 | Vertex URB Entry Read Offset | uint |  |
| 3 | 16:11 | Vertex URB Entry Read Length | uint |  |
| 3 | 23:18 | Constant URB Entry Read Offset | uint |  |
| 3 | 30:25 | Constant URB Entry Read Length | uint |  |
| 4 | 8 | Rendering Enabled | bool |  |
| 4 | 9 | SO Statistics Enable | bool |  |
| 4 | 10 | GS Statistics Enable | bool |  |
| 4 | 18:11 | Number of URB Entries | uint |  |
| 4 | 23:19 | URB Entry Allocation Size | uint |  |
| 4 | 30:25 | Maximum Number of Threads | uint |  |
| 5 | 2:0 | Sampler Count | uint |  |
| 5 | 31:5 | Sampler State Pointer | address |  |
| 6 | 3:0 | Maximum VPIndex | uint |  |
| 6 | 30 | Reorder Enable | bool |  |

### MEMORY_OBJECT_CONTROL_STATE

**Gens 5** (length 1 dwords)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 1:0 | Cacheability Control | uint |  |
| 0 | 2 | Graphics Data Type (GFDT) | uint |  |
| 0 | 3 | Encrypted Data | bool |  |

### RENDER_SURFACE_STATE

**Gens 4** (length 5 dwords)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 0 | Cube Face Enable - Positive Z | bool |  |
| 0 | 1 | Cube Face Enable - Negative Z | bool |  |
| 0 | 2 | Cube Face Enable - Positive Y | bool |  |
| 0 | 3 | Cube Face Enable - Negative Y | bool |  |
| 0 | 4 | Cube Face Enable - Positive X | bool |  |
| 0 | 5 | Cube Face Enable - Negative X | bool |  |
| 0 | 7:6 | Media Boundary Pixel Mode | uint | 0=NORMAL_MODE |
| 0 | 8 | Render Cache Read Write Mode | uint | 0=WRITE_ONLY; 1=READ_WRITE |
| 0 | 10 | MIP Map Layout Mode | uint | 0=MIPLAYOUT_BELOW; 1=MIPLAYOUT_RIGHT |
| 0 | 11 | Vertical Line Stride Offset | uint |  |
| 0 | 12 | Vertical Line Stride | uint |  |
| 0 | 13 | Color Blend Enable | bool |  |
| 0 | 17:14 | Color Buffer Component Write Disables | uint | 8=WRITEDISABLE_ALPHA; 4=WRITEDISABLE_RED; 2=WRITEDISABLE_GREEN; 1=WRITEDISABLE_BLUE |
| 0 | 26:18 | Surface Format | uint |  |
| 0 | 27 | Data Return Format | uint | 0=DATA_RETURN_FLOAT32; 1=DATA_RETURN_S1.14 |
| 0 | 31:29 | Surface Type | uint | 0=SURFTYPE_1D; 1=SURFTYPE_2D; 2=SURFTYPE_3D; 3=SURFTYPE_CUBE; 4=SURFTYPE_BUFFER; 7=SURFTYPE_NULL |
| 1 | 31:0 | Surface Base Address | address |  |
| 2 | 5:2 | MIP Count / LOD | uint |  |
| 2 | 18:6 | Width | uint |  |
| 2 | 31:19 | Height | uint |  |
| 3 | 0 | Tile Walk | uint | 0=TILEWALK_XMAJOR; 1=TILEWALK_YMAJOR |
| 3 | 1 | Tiled Surface | uint |  |
| 3 | 19:3 | Surface Pitch | uint |  |
| 3 | 31:21 | Depth | uint |  |
| 4 | 16:8 | Render Target View Extent | uint |  |
| 4 | 27:17 | Minimum Array Element | uint |  |
| 4 | 31:28 | Surface Min LOD | uint |  |

**Gens 4.5** (length 6 dwords)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 0 | Cube Face Enable - Positive Z | bool |  |
| 0 | 1 | Cube Face Enable - Negative Z | bool |  |
| 0 | 2 | Cube Face Enable - Positive Y | bool |  |
| 0 | 3 | Cube Face Enable - Negative Y | bool |  |
| 0 | 4 | Cube Face Enable - Positive X | bool |  |
| 0 | 5 | Cube Face Enable - Negative X | bool |  |
| 0 | 7:6 | Media Boundary Pixel Mode | uint | 0=NORMAL_MODE; 2=PROGRESSIVE_FRAME; 3=INTERLACED_FRAME |
| 0 | 8 | Render Cache Read Write Mode | uint | 0=WRITE_ONLY; 1=READ_WRITE |
| 0 | 10 | MIP Map Layout Mode | uint | 0=MIPLAYOUT_BELOW; 1=MIPLAYOUT_RIGHT |
| 0 | 11 | Vertical Line Stride Offset | uint |  |
| 0 | 12 | Vertical Line Stride | uint |  |
| 0 | 13 | Color Blend Enable | bool |  |
| 0 | 17:14 | Color Buffer Component Write Disables | uint | 8=WRITEDISABLE_ALPHA; 4=WRITEDISABLE_RED; 2=WRITEDISABLE_GREEN; 1=WRITEDISABLE_BLUE |
| 0 | 26:18 | Surface Format | uint |  |
| 0 | 27 | Data Return Format | uint | 0=DATA_RETURN_FLOAT32; 1=DATA_RETURN_S1.14 |
| 0 | 31:29 | Surface Type | uint | 0=SURFTYPE_1D; 1=SURFTYPE_2D; 2=SURFTYPE_3D; 3=SURFTYPE_CUBE; 4=SURFTYPE_BUFFER; 7=SURFTYPE_NULL |
| 1 | 31:0 | Surface Base Address | address |  |
| 2 | 5:2 | MIP Count / LOD | uint |  |
| 2 | 18:6 | Width | uint |  |
| 2 | 31:19 | Height | uint |  |
| 3 | 0 | Tile Walk | uint | 0=TILEWALK_XMAJOR; 1=TILEWALK_YMAJOR |
| 3 | 1 | Tiled Surface | uint |  |
| 3 | 19:3 | Surface Pitch | uint |  |
| 3 | 31:21 | Depth | uint |  |
| 4 | 16:8 | Render Target View Extent | uint |  |
| 4 | 27:17 | Minimum Array Element | uint |  |
| 4 | 31:28 | Surface Min LOD | uint |  |
| 5 | 23:20 | Y Offset | uint |  |
| 5 | 31:25 | X Offset | uint |  |

**Gens 5** (length 6 dwords)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 0 | Cube Face Enable - Positive Z | bool |  |
| 0 | 1 | Cube Face Enable - Negative Z | bool |  |
| 0 | 2 | Cube Face Enable - Positive Y | bool |  |
| 0 | 3 | Cube Face Enable - Negative Y | bool |  |
| 0 | 4 | Cube Face Enable - Positive X | bool |  |
| 0 | 5 | Cube Face Enable - Negative X | bool |  |
| 0 | 7:6 | Media Boundary Pixel Mode | uint | 0=NORMAL_MODE |
| 0 | 8 | Render Cache Read Write Mode | uint | 0=WRITE_ONLY; 1=READ_WRITE |
| 0 | 9 | Cube Map Corner Mode | uint | 0=CUBE_REPLICATE; 1=CUBE_AVERAGE |
| 0 | 10 | MIP Map Layout Mode | uint | 0=MIPLAYOUT_BELOW; 1=MIPLAYOUT_RIGHT |
| 0 | 11 | Vertical Line Stride Offset | uint |  |
| 0 | 12 | Vertical Line Stride | uint |  |
| 0 | 13 | Color Blend Enable | bool |  |
| 0 | 17:14 | Color Buffer Component Write Disables | uint | 8=WRITEDISABLE_ALPHA; 4=WRITEDISABLE_RED; 2=WRITEDISABLE_GREEN; 1=WRITEDISABLE_BLUE |
| 0 | 26:18 | Surface Format | uint |  |
| 0 | 27 | Data Return Format | uint | 0=DATA_RETURN_FLOAT32; 1=DATA_RETURN_S1.14 |
| 0 | 31:29 | Surface Type | uint | 0=SURFTYPE_1D; 1=SURFTYPE_2D; 2=SURFTYPE_3D; 3=SURFTYPE_CUBE; 4=SURFTYPE_BUFFER; 7=SURFTYPE_NULL |
| 1 | 31:0 | Surface Base Address | address |  |
| 2 | 1:0 | Render Target Rotation | uint | 0=RTROTATE_0DEG; 1=RTROTATE_90DEG; 3=RTROTATE_270DEG |
| 2 | 5:2 | MIP Count / LOD | uint |  |
| 2 | 18:6 | Width | uint |  |
| 2 | 31:19 | Height | uint |  |
| 3 | 0 | Tile Walk | uint | 0=TILEWALK_XMAJOR; 1=TILEWALK_YMAJOR |
| 3 | 1 | Tiled Surface | uint |  |
| 3 | 19:3 | Surface Pitch | uint |  |
| 3 | 31:21 | Depth | uint |  |
| 4 | 16:8 | Render Target View Extent | uint |  |
| 4 | 27:17 | Minimum Array Element | uint |  |
| 4 | 31:28 | Surface Min LOD | uint |  |
| 5 | 23:20 | Y Offset | uint |  |
| 5 | 31:25 | X Offset | uint |  |

### SAMPLER_BORDER_COLOR_STATE

**Gens 4, 4.5** (length 12 dwords)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 31:0 | Border Color Red | float |  |
| 1 | 31:0 | Border Color Green | float |  |
| 2 | 31:0 | Border Color Blue | float |  |
| 3 | 31:0 | Border Color Alpha | float |  |

**Gens 5** (length 12 dwords)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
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

**Gens 4** (length 4 dwords)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 2:0 | Shadow Function | uint | prefix PREFILTEROP — 0=ALWAYS; 1=NEVER; 2=LESS; 3=EQUAL; 4=LEQUAL; 5=GREATER; 6=NOTEQUAL; 7=GEQUAL |
| 0 | 13:3 | Texture LOD Bias | s4.6 |  |
| 0 | 16:14 | Min Mode Filter | uint | prefix MAPFILTER |
| 0 | 19:17 | Mag Mode Filter | uint | prefix MAPFILTER — 0=NEAREST; 1=LINEAR; 2=ANISOTROPIC; 6=MONO |
| 0 | 21:20 | Mip Mode Filter | uint | prefix MIPFILTER — 0=NONE; 1=NEAREST; 3=LINEAR |
| 0 | 26:22 | Base Mip Level | u4.1 |  |
| 0 | 28 | LOD PreClamp Enable | bool |  |
| 0 | 31 | Sampler Disable | bool |  |
| 1 | 2:0 | TCZ Address Control Mode | Texture Coordinate Mode |  |
| 1 | 5:3 | TCY Address Control Mode | Texture Coordinate Mode |  |
| 1 | 8:6 | TCX Address Control Mode | Texture Coordinate Mode |  |
| 1 | 9 | Cube Surface Control Mode | uint | 0=CUBECTRLMODE_PROGRAMMED; 1=CUBECTRLMODE_OVERRIDE |
| 1 | 21:12 | Max LOD | u4.6 |  |
| 1 | 31:22 | Min LOD | u4.6 |  |
| 2 | 31:5 | Border Color Pointer | address |  |
| 3 | 13 | R Address Min Filter Rounding Enable | bool |  |
| 3 | 14 | R Address Mag Filter Rounding Enable | bool |  |
| 3 | 15 | V Address Min Filter Rounding Enable | bool |  |
| 3 | 16 | V Address Mag Filter Rounding Enable | bool |  |
| 3 | 17 | U Address Min Filter Rounding Enable | bool |  |
| 3 | 18 | U Address Mag Filter Rounding Enable | bool |  |
| 3 | 21:19 | Maximum Anisotropy | uint | 0=RATIO 2:1; 1=RATIO 4:1; 2=RATIO 6:1; 3=RATIO 8:1; 4=RATIO 10:1; 5=RATIO 12:1; 6=RATIO 14:1; 7=RATIO 16:1 |
| 3 | 22 | ChromaKey Mode | uint | prefix KEYFILTER — 0=KILL_ON_ANY_MATCH; 1=REPLACE_BLACK |
| 3 | 24:23 | ChromaKey Index | uint |  |
| 3 | 25 | ChromaKey Enable | bool |  |

**Gens 4.5, 5** (length 4 dwords)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 2:0 | Shadow Function | uint | prefix PREFILTEROP — 0=ALWAYS; 1=NEVER; 2=LESS; 3=EQUAL; 4=LEQUAL; 5=GREATER; 6=NOTEQUAL; 7=GEQUAL |
| 0 | 13:3 | Texture LOD Bias | s4.6 |  |
| 0 | 16:14 | Min Mode Filter | uint | prefix MAPFILTER |
| 0 | 19:17 | Mag Mode Filter | uint | prefix MAPFILTER — 0=NEAREST; 1=LINEAR; 2=ANISOTROPIC; 6=MONO |
| 0 | 21:20 | Mip Mode Filter | uint | prefix MIPFILTER — 0=NONE; 1=NEAREST; 3=LINEAR |
| 0 | 26:22 | Base Mip Level | u4.1 |  |
| 0 | 28 | LOD PreClamp Enable | bool |  |
| 0 | 31 | Sampler Disable | bool |  |
| 1 | 2:0 | TCZ Address Control Mode | Texture Coordinate Mode |  |
| 1 | 5:3 | TCY Address Control Mode | Texture Coordinate Mode |  |
| 1 | 8:6 | TCX Address Control Mode | Texture Coordinate Mode |  |
| 1 | 9 | Cube Surface Control Mode | uint | 0=CUBECTRLMODE_PROGRAMMED; 1=CUBECTRLMODE_OVERRIDE |
| 1 | 21:12 | Max LOD | u4.6 |  |
| 1 | 31:22 | Min LOD | u4.6 |  |
| 2 | 31:5 | Border Color Pointer | address |  |
| 3 | 13 | R Address Min Filter Rounding Enable | bool |  |
| 3 | 14 | R Address Mag Filter Rounding Enable | bool |  |
| 3 | 15 | V Address Min Filter Rounding Enable | bool |  |
| 3 | 16 | V Address Mag Filter Rounding Enable | bool |  |
| 3 | 17 | U Address Min Filter Rounding Enable | bool |  |
| 3 | 18 | U Address Mag Filter Rounding Enable | bool |  |
| 3 | 21:19 | Maximum Anisotropy | uint | 0=RATIO 2:1; 1=RATIO 4:1; 2=RATIO 6:1; 3=RATIO 8:1; 4=RATIO 10:1; 5=RATIO 12:1; 6=RATIO 14:1; 7=RATIO 16:1 |
| 3 | 22 | ChromaKey Mode | uint | prefix KEYFILTER — 0=KILL_ON_ANY_MATCH; 1=REPLACE_BLACK |
| 3 | 24:23 | ChromaKey Index | uint |  |
| 3 | 25 | ChromaKey Enable | bool |  |
| 3 | 28:26 | Monochrome Filter Width | uint |  |
| 3 | 31:29 | Monochrome Filter Height | uint |  |

### SCISSOR_RECT

**Gens 4, 4.5, 5** (length 2 dwords)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 15:0 | Scissor Rectangle X Min | uint |  |
| 0 | 31:16 | Scissor Rectangle Y Min | uint |  |
| 1 | 15:0 | Scissor Rectangle X Max | uint |  |
| 1 | 31:16 | Scissor Rectangle Y Max | uint |  |

### SF_STATE

**Gens 4** (length 8 dwords)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 3:1 | GRF Register Count | uint |  |
| 0 | 31:6 | Kernel Start Pointer | address |  |
| 1 | 7 | Software Exception Enable | bool |  |
| 1 | 11 | Mask Stack Exception Enable | bool |  |
| 1 | 13 | Illegal Opcode Exception Enable | bool |  |
| 1 | 16 | Floating Point Mode | uint | prefix FLOATING_POINT_MODE — 0=IEEE-754; 1=Alternate |
| 1 | 17 | Thread Priority | uint | 0=Normal Priority; 1=High Priority |
| 1 | 25:18 | Binding Table Entry Count | uint |  |
| 1 | 31 | Single Program Flow | bool |  |
| 2 | 3:0 | Per-Thread Scratch Space | uint |  |
| 2 | 31:10 | Scratch Space Base Pointer | address |  |
| 3 | 3:0 | Dispatch GRF Start Register For URB Data | uint |  |
| 3 | 9:4 | Vertex URB Entry Read Offset | uint |  |
| 3 | 16:11 | Vertex URB Entry Read Length | uint |  |
| 3 | 23:18 | Constant URB Entry Read Offset | uint |  |
| 3 | 30:25 | Constant URB Entry Read Length | uint |  |
| 4 | 18:11 | Number of URB Entries | uint |  |
| 4 | 23:19 | URB Entry Allocation Size | uint |  |
| 4 | 30:25 | Maximum Number of Threads | uint |  |
| 5 | 0 | Front Winding | uint | 0=FRONTWINDING_CW; 1=FRONTWINDING_CCW |
| 5 | 1 | Viewport Transform Enable | bool |  |
| 5 | 31:5 | Setup Viewport State Offset | address |  |
| 6 | 12:9 | Destination Origin Vertical Bias | u0.4 |  |
| 6 | 16:13 | Destination Origin Horizontal Bias | u0.4 |  |
| 6 | 17 | Scissor Rectangle Enable | bool |  |
| 6 | 18 | 2x2 Pixel Triangle Filter Disable | bool |  |
| 6 | 19 | Zero Pixel Triangle Filter Disable | bool |  |
| 6 | 21:20 | Point Rasterization Rule | uint | 0=RASTRULE_UPPER_LEFT; 1=RASTRULE_UPPER_RIGHT |
| 6 | 23:22 | Line End Cap Antialiasing Region Width | uint | 0=0.5 pixels; 1=1.0 pixels; 2=2.0 pixels; 3=4.0 pixels |
| 6 | 27:24 | Line Width | u3.1 |  |
| 6 | 28 | Fast Scissor Clip Disable | bool |  |
| 6 | 30:29 | Cull Mode | uint | prefix CULLMODE — 0=BOTH; 1=NONE; 2=FRONT; 3=BACK |
| 6 | 31 | Antialiasing Enable | bool |  |
| 7 | 10:0 | Point Width | u8.3 |  |
| 7 | 11 | Point Width Source | uint | 0=Vertex; 1=State |
| 7 | 12 | Vertex Sub Pixel Precision Select | uint | 0=8 Sub-Pixel Precision Bits; 1=4 Sub-Pixel Precision Bits |
| 7 | 13 | Sprite Point Enable | bool |  |
| 7 | 26:25 | Triangle Fan Provoking Vertex Select | uint | 0=Vertex 0; 1=Vertex 1; 2=Vertex 2 |
| 7 | 28:27 | Line Strip/List Provoking Vertex Select | uint | 0=Vertex 0; 1=Vertex 1 |
| 7 | 30:29 | Triangle Strip/List Provoking Vertex Select | uint | 0=Vertex 0; 1=Vertex 1; 2=Vertex 2 |
| 7 | 31 | Last Pixel Enable | bool |  |

**Gens 4.5** (length 8 dwords)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 3:1 | GRF Register Count | uint |  |
| 0 | 31:6 | Kernel Start Pointer | address |  |
| 1 | 7 | Software Exception Enable | bool |  |
| 1 | 11 | Mask Stack Exception Enable | bool |  |
| 1 | 13 | Illegal Opcode Exception Enable | bool |  |
| 1 | 16 | Floating Point Mode | uint | prefix FLOATING_POINT_MODE — 0=IEEE-754; 1=Alternate |
| 1 | 17 | Thread Priority | uint | 0=Normal Priority; 1=High Priority |
| 1 | 25:18 | Binding Table Entry Count | uint |  |
| 1 | 31 | Single Program Flow | bool |  |
| 2 | 3:0 | Per-Thread Scratch Space | uint |  |
| 2 | 31:10 | Scratch Space Base Pointer | address |  |
| 3 | 3:0 | Dispatch GRF Start Register For URB Data | uint |  |
| 3 | 9:4 | Vertex URB Entry Read Offset | uint |  |
| 3 | 16:11 | Vertex URB Entry Read Length | uint |  |
| 3 | 23:18 | Constant URB Entry Read Offset | uint |  |
| 3 | 30:25 | Constant URB Entry Read Length | uint |  |
| 4 | 10 | Statistics Enable | bool |  |
| 4 | 18:11 | Number of URB Entries | uint |  |
| 4 | 23:19 | URB Entry Allocation Size | uint |  |
| 4 | 30:25 | Maximum Number of Threads | uint |  |
| 5 | 0 | Front Winding | uint | 0=FRONTWINDING_CW; 1=FRONTWINDING_CCW |
| 5 | 1 | Viewport Transform Enable | bool |  |
| 5 | 31:5 | Setup Viewport State Offset | address |  |
| 6 | 12:9 | Destination Origin Vertical Bias | u0.4 |  |
| 6 | 16:13 | Destination Origin Horizontal Bias | u0.4 |  |
| 6 | 17 | Scissor Rectangle Enable | bool |  |
| 6 | 18 | 2x2 Pixel Triangle Filter Disable | bool |  |
| 6 | 19 | Zero Pixel Triangle Filter Disable | bool |  |
| 6 | 21:20 | Point Rasterization Rule | uint | 0=RASTRULE_UPPER_LEFT; 1=RASTRULE_UPPER_RIGHT |
| 6 | 23:22 | Line End Cap Antialiasing Region Width | uint | 0=0.5 pixels; 1=1.0 pixels; 2=2.0 pixels; 3=4.0 pixels |
| 6 | 27:24 | Line Width | u3.1 |  |
| 6 | 28 | Fast Scissor Clip Disable | bool |  |
| 6 | 30:29 | Cull Mode | uint | prefix CULLMODE — 0=BOTH; 1=NONE; 2=FRONT; 3=BACK |
| 6 | 31 | Antialiasing Enable | bool |  |
| 7 | 10:0 | Point Width | u8.3 |  |
| 7 | 11 | Point Width Source | uint | 0=Vertex; 1=State |
| 7 | 12 | Vertex Sub Pixel Precision Select | uint | 0=8 Sub-Pixel Precision Bits; 1=4 Sub-Pixel Precision Bits |
| 7 | 13 | Sprite Point Enable | bool |  |
| 7 | 14 | AA Line Distance Mode | uint | prefix AALINEDISTANCE — 0=MANHATTAN; 1=TRUE |
| 7 | 26:25 | Triangle Fan Provoking Vertex Select | uint | 0=Vertex 0; 1=Vertex 1; 2=Vertex 2 |
| 7 | 28:27 | Line Strip/List Provoking Vertex Select | uint | 0=Vertex 0; 1=Vertex 1 |
| 7 | 30:29 | Triangle Strip/List Provoking Vertex Select | uint | 0=Vertex 0; 1=Vertex 1; 2=Vertex 2 |
| 7 | 31 | Last Pixel Enable | bool |  |

**Gens 5** (length 8 dwords)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 3:1 | GRF Register Count | uint |  |
| 0 | 31:6 | Kernel Start Pointer | offset |  |
| 1 | 7 | Software Exception Enable | bool |  |
| 1 | 11 | Mask Stack Exception Enable | bool |  |
| 1 | 13 | Illegal Opcode Exception Enable | bool |  |
| 1 | 16 | Floating Point Mode | uint | prefix FLOATING_POINT_MODE — 0=IEEE-754; 1=Alternate |
| 1 | 17 | Thread Priority | uint | 0=Normal Priority; 1=High Priority |
| 1 | 25:18 | Binding Table Entry Count | uint |  |
| 1 | 31 | Single Program Flow | bool |  |
| 2 | 3:0 | Per-Thread Scratch Space | uint |  |
| 2 | 31:10 | Scratch Space Base Pointer | address |  |
| 3 | 3:0 | Dispatch GRF Start Register For URB Data | uint |  |
| 3 | 9:4 | Vertex URB Entry Read Offset | uint |  |
| 3 | 16:11 | Vertex URB Entry Read Length | uint |  |
| 3 | 23:18 | Constant URB Entry Read Offset | uint |  |
| 3 | 30:25 | Constant URB Entry Read Length | uint |  |
| 4 | 18:11 | Number of URB Entries | uint |  |
| 4 | 23:19 | URB Entry Allocation Size | uint |  |
| 4 | 30:25 | Maximum Number of Threads | uint |  |
| 5 | 0 | Front Winding | uint | 0=FRONTWINDING_CW; 1=FRONTWINDING_CCW |
| 5 | 1 | Viewport Transform Enable | bool |  |
| 5 | 31:5 | Setup Viewport State Offset | address |  |
| 6 | 12:9 | Destination Origin Vertical Bias | u0.4 |  |
| 6 | 16:13 | Destination Origin Horizontal Bias | u0.4 |  |
| 6 | 17 | Scissor Rectangle Enable | bool |  |
| 6 | 18 | 2x2 Pixel Triangle Filter Disable | bool |  |
| 6 | 19 | Zero Pixel Triangle Filter Disable | bool |  |
| 6 | 21:20 | Point Rasterization Rule | uint | 0=RASTRULE_UPPER_LEFT; 1=RASTRULE_UPPER_RIGHT |
| 6 | 23:22 | Line End Cap Antialiasing Region Width | uint | 0=0.5 pixels; 1=1.0 pixels; 2=2.0 pixels; 3=4.0 pixels |
| 6 | 27:24 | Line Width | u3.1 |  |
| 6 | 28 | Fast Scissor Clip Disable | bool |  |
| 6 | 30:29 | Cull Mode | uint | prefix CULLMODE — 0=BOTH; 1=NONE; 2=FRONT; 3=BACK |
| 6 | 31 | Antialiasing Enable | bool |  |
| 7 | 10:0 | Point Width | u8.3 |  |
| 7 | 11 | Point Width Source | uint | 0=Vertex; 1=State |
| 7 | 12 | Vertex Sub Pixel Precision Select | uint | 0=8 Sub-Pixel Precision Bits; 1=4 Sub-Pixel Precision Bits |
| 7 | 13 | Sprite Point Enable | bool |  |
| 7 | 14 | AA Line Distance Mode | uint | prefix AALINEDISTANCE — 0=MANHATTAN; 1=TRUE |
| 7 | 26:25 | Triangle Fan Provoking Vertex Select | uint | 0=Vertex 0; 1=Vertex 1; 2=Vertex 2 |
| 7 | 28:27 | Line Strip/List Provoking Vertex Select | uint | 0=Vertex 0; 1=Vertex 1 |
| 7 | 30:29 | Triangle Strip/List Provoking Vertex Select | uint | 0=Vertex 0; 1=Vertex 1; 2=Vertex 2 |
| 7 | 31 | Last Pixel Enable | bool |  |

### SF_VIEWPORT

**Gens 4, 4.5, 5** (length 8 dwords)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 31:0 | Viewport Matrix Element m00 | float |  |
| 1 | 31:0 | Viewport Matrix Element m11 | float |  |
| 2 | 31:0 | Viewport Matrix Element m22 | float |  |
| 3 | 31:0 | Viewport Matrix Element m30 | float |  |
| 4 | 31:0 | Viewport Matrix Element m31 | float |  |
| 5 | 31:0 | Viewport Matrix Element m32 | float |  |
| 6-7 | 63:0 (from dword 6) | Scissor Rectangle | SCISSOR_RECT |  |

### VERTEX_BUFFER_STATE

**Gens 4, 4.5** (length 4 dwords)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 10:0 | Buffer Pitch | uint |  |
| 0 | 26 | Buffer Access Type | uint | 0=VERTEXDATA; 1=INSTANCEDATA |
| 0 | 31:27 | Vertex Buffer Index | uint |  |
| 1 | 31:0 | Buffer Starting Address | address |  |
| 2 | 31:0 | Max Index | uint |  |
| 3 | 31:0 | Instance Data Step Rate | uint |  |

**Gens 5** (length 4 dwords)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 11:0 | Buffer Pitch | uint |  |
| 0 | 13 | Null Vertex Buffer | bool |  |
| 0 | 26 | Buffer Access Type | uint | 0=VERTEXDATA; 1=INSTANCEDATA |
| 0 | 31:27 | Vertex Buffer Index | uint |  |
| 1 | 31:0 | Buffer Starting Address | address |  |
| 2 | 31:0 | End Address | address |  |
| 3 | 31:0 | Instance Data Step Rate | uint |  |

### VERTEX_ELEMENT_STATE

**Gens 4, 4.5, 5** (length 2 dwords)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 10:0 | Source Element Offset | uint |  |
| 0 | 24:16 | Source Element Format | uint |  |
| 0 | 26 | Valid | bool |  |
| 0 | 31:27 | Vertex Buffer Index | uint |  |
| 1 | 7:0 | Destination Element Offset | uint |  |
| 1 | 18:16 | Component 3 Control | 3D_Vertex_Component_Control |  |
| 1 | 22:20 | Component 2 Control | 3D_Vertex_Component_Control |  |
| 1 | 26:24 | Component 1 Control | 3D_Vertex_Component_Control |  |
| 1 | 30:28 | Component 0 Control | 3D_Vertex_Component_Control |  |

### VS_STATE

**Gens 4, 4.5** (length 7 dwords)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 3:1 | GRF Register Count | uint |  |
| 0 | 31:6 | Kernel Start Pointer | address |  |
| 1 | 7 | Software Exception Enable | bool |  |
| 1 | 11 | Mask Stack Exception Enable | bool |  |
| 1 | 13 | Illegal Opcode Exception Enable | bool |  |
| 1 | 16 | Floating Point Mode | uint | prefix FLOATING_POINT_MODE — 0=IEEE-754; 1=Alternate |
| 1 | 17 | Thread Priority | uint | 0=Normal Priority; 1=High Priority |
| 1 | 25:18 | Binding Table Entry Count | uint |  |
| 1 | 31 | Single Program Flow | bool |  |
| 2 | 3:0 | Per-Thread Scratch Space | uint |  |
| 2 | 31:10 | Scratch Space Base Pointer | address |  |
| 3 | 3:0 | Dispatch GRF Start Register For URB Data | uint |  |
| 3 | 9:4 | Vertex URB Entry Read Offset | uint |  |
| 3 | 16:11 | Vertex URB Entry Read Length | uint |  |
| 3 | 23:18 | Constant URB Entry Read Offset | uint |  |
| 3 | 30:25 | Constant URB Entry Read Length | uint |  |
| 4 | 10 | Statistics Enable | bool |  |
| 4 | 18:11 | Number of URB Entries | uint |  |
| 4 | 23:19 | URB Entry Allocation Size | uint |  |
| 4 | 30:25 | Maximum Number of Threads | uint |  |
| 5 | 2:0 | Sampler Count | uint |  |
| 5 | 31:5 | Sampler State Pointer | address |  |
| 6 | 0 | Enable | bool |  |
| 6 | 1 | Vertex Cache Disable | bool |  |

**Gens 5** (length 7 dwords)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 3:1 | GRF Register Count | uint |  |
| 0 | 31:6 | Kernel Start Pointer | offset |  |
| 1 | 7 | Software Exception Enable | bool |  |
| 1 | 11 | Mask Stack Exception Enable | bool |  |
| 1 | 13 | Illegal Opcode Exception Enable | bool |  |
| 1 | 16 | Floating Point Mode | uint | prefix FLOATING_POINT_MODE — 0=IEEE-754; 1=Alternate |
| 1 | 17 | Thread Priority | uint | 0=Normal Priority; 1=High Priority |
| 1 | 25:18 | Binding Table Entry Count | uint |  |
| 1 | 31 | Single Program Flow | bool |  |
| 2 | 3:0 | Per-Thread Scratch Space | uint |  |
| 2 | 31:10 | Scratch Space Base Pointer | address |  |
| 3 | 3:0 | Dispatch GRF Start Register For URB Data | uint |  |
| 3 | 9:4 | Vertex URB Entry Read Offset | uint |  |
| 3 | 16:11 | Vertex URB Entry Read Length | uint |  |
| 3 | 23:18 | Constant URB Entry Read Offset | uint |  |
| 3 | 30:25 | Constant URB Entry Read Length | uint |  |
| 4 | 10 | Statistics Enable | bool |  |
| 4 | 18:11 | Number of URB Entries | uint |  |
| 4 | 23:19 | URB Entry Allocation Size | uint |  |
| 4 | 30:25 | Maximum Number of Threads | uint |  |
| 5 | 2:0 | Sampler Count | uint |  |
| 5 | 31:5 | Sampler State Pointer | address |  |
| 6 | 0 | Enable | bool |  |
| 6 | 1 | Vertex Cache Disable | bool |  |

### WM_STATE

**Gens 4** (length 8 dwords)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 3:1 | GRF Register Count 0 | uint |  |
| 0 | 31:6 | Kernel Start Pointer 0 | address |  |
| 1 | 1 | Software Exception Enable | bool |  |
| 1 | 2 | Mask Stack Exception Enable | bool |  |
| 1 | 4 | Illegal Opcode Exception Enable | bool |  |
| 1 | 13:8 | Depth Coefficient URB Read Offset | uint |  |
| 1 | 16 | Floating Point Mode | uint | prefix FLOATING_POINT_MODE — 0=IEEE-754; 1=Alternate |
| 1 | 17 | Thread Priority | uint | 1=High |
| 1 | 25:18 | Binding Table Entry Count | uint |  |
| 1 | 31 | Single Program Flow | bool |  |
| 2 | 3:0 | Per-Thread Scratch Space | uint |  |
| 2 | 31:10 | Scratch Space Base Pointer | address |  |
| 3 | 3:0 | Dispatch GRF Start Register For Constant/Setup Data 0 | uint |  |
| 3 | 9:4 | Setup URB Entry Read Offset | uint |  |
| 3 | 16:11 | Setup URB Entry Read Length | uint |  |
| 3 | 23:18 | Constant URB Entry Read Offset | uint |  |
| 3 | 30:25 | Constant URB Entry Read Length | uint |  |
| 4 | 0 | Statistics Enable | bool |  |
| 4 | 4:2 | Sampler Count | uint |  |
| 4 | 31:5 | Sampler State Pointer | address |  |
| 5 | 0 | 8 Pixel Dispatch Enable | bool |  |
| 5 | 1 | 16 Pixel Dispatch Enable | bool |  |
| 5 | 2 | 32 Pixel Dispatch Enable | bool |  |
| 5 | 10 | Legacy Global Depth Bias Enable | bool |  |
| 5 | 11 | Line Stipple Enable | bool |  |
| 5 | 12 | Global Depth Offset Enable | bool |  |
| 5 | 13 | Polygon Stipple Enable | bool |  |
| 5 | 15:14 | Line Antialiasing Region Width | uint | 0=0.5 pixels; 1=1.0 pixels; 2=2.0 pixels; 3=4.0 pixels |
| 5 | 17:16 | Line End Cap Antialiasing Region Width | uint | 0=0.5 pixels; 1=1.0 pixels; 2=2.0 pixels; 3=4.0 pixels |
| 5 | 18 | Early Depth Test Enable | bool |  |
| 5 | 19 | Thread Dispatch Enable | bool |  |
| 5 | 20 | Pixel Shader Uses Source Depth | bool |  |
| 5 | 21 | Pixel Shader Computed Depth | bool |  |
| 5 | 22 | Pixel Shader Kills Pixel | bool |  |
| 5 | 23 | Legacy Diamond Line Rasterization | bool |  |
| 5 | 31:25 | Maximum Number of Threads | uint |  |
| 6 | 31:0 | Global Depth Offset Constant | float |  |
| 7 | 31:0 | Global Depth Offset Scale | float |  |

**Gens 4.5** (length 8 dwords)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 3:1 | GRF Register Count 0 | uint |  |
| 0 | 31:6 | Kernel Start Pointer 0 | address |  |
| 1 | 1 | Software Exception Enable | bool |  |
| 1 | 2 | Mask Stack Exception Enable | bool |  |
| 1 | 4 | Illegal Opcode Exception Enable | bool |  |
| 1 | 13:8 | Depth Coefficient URB Read Offset | uint |  |
| 1 | 16 | Floating Point Mode | uint | prefix FLOATING_POINT_MODE — 0=IEEE-754; 1=Alternate |
| 1 | 17 | Thread Priority | uint | 0=Normal; 1=High |
| 1 | 25:18 | Binding Table Entry Count | uint |  |
| 1 | 31 | Single Program Flow | bool |  |
| 2 | 3:0 | Per-Thread Scratch Space | uint |  |
| 2 | 31:10 | Scratch Space Base Pointer | address |  |
| 3 | 3:0 | Dispatch GRF Start Register For Constant/Setup Data 0 | uint |  |
| 3 | 9:4 | Setup URB Entry Read Offset | uint |  |
| 3 | 16:11 | Setup URB Entry Read Length | uint |  |
| 3 | 23:18 | Constant URB Entry Read Offset | uint |  |
| 3 | 30:25 | Constant URB Entry Read Length | uint |  |
| 4 | 0 | Statistics Enable | bool |  |
| 4 | 4:2 | Sampler Count | uint |  |
| 4 | 31:5 | Sampler State Pointer | address |  |
| 5 | 0 | 8 Pixel Dispatch Enable | bool |  |
| 5 | 1 | 16 Pixel Dispatch Enable | bool |  |
| 5 | 2 | 32 Pixel Dispatch Enable | bool |  |
| 5 | 3 | Contiguous 32 Pixel Dispatch Enable | bool |  |
| 5 | 4 | Contiguous 64 Pixel Dispatch Enable | bool |  |
| 5 | 10 | Legacy Global Depth Bias Enable | bool |  |
| 5 | 11 | Line Stipple Enable | bool |  |
| 5 | 12 | Global Depth Offset Enable | bool |  |
| 5 | 13 | Polygon Stipple Enable | bool |  |
| 5 | 15:14 | Line Antialiasing Region Width | uint | 0=0.5 pixels; 1=1.0 pixels; 2=2.0 pixels; 3=4.0 pixels |
| 5 | 17:16 | Line End Cap Antialiasing Region Width | uint | 0=0.5 pixels; 1=1.0 pixels; 2=2.0 pixels; 3=4.0 pixels |
| 5 | 18 | Early Depth Test Enable | bool |  |
| 5 | 19 | Thread Dispatch Enable | bool |  |
| 5 | 20 | Pixel Shader Uses Source Depth | bool |  |
| 5 | 21 | Pixel Shader Computed Depth | bool |  |
| 5 | 22 | Pixel Shader Kills Pixel | bool |  |
| 5 | 23 | Legacy Diamond Line Rasterization | bool |  |
| 5 | 31:25 | Maximum Number of Threads | uint |  |
| 6 | 31:0 | Global Depth Offset Constant | float |  |
| 7 | 31:0 | Global Depth Offset Scale | float |  |

**Gens 5** (length 11 dwords)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 3:1 | GRF Register Count 0 | uint |  |
| 0 | 31:6 | Kernel Start Pointer 0 | offset |  |
| 1 | 1 | Software Exception Enable | bool |  |
| 1 | 2 | Mask Stack Exception Enable | bool |  |
| 1 | 4 | Illegal Opcode Exception Enable | bool |  |
| 1 | 13:8 | Depth Coefficient URB Read Offset | uint |  |
| 1 | 16 | Floating Point Mode | uint | prefix FLOATING_POINT_MODE — 0=IEEE-754; 1=Alternate |
| 1 | 17 | Thread Priority | uint | 1=High |
| 1 | 25:18 | Binding Table Entry Count | uint |  |
| 1 | 31 | Single Program Flow | bool |  |
| 2 | 3:0 | Per-Thread Scratch Space | uint |  |
| 2 | 31:10 | Scratch Space Base Pointer | address |  |
| 3 | 3:0 | Dispatch GRF Start Register For Constant/Setup Data 0 | uint |  |
| 3 | 9:4 | Setup URB Entry Read Offset | uint |  |
| 3 | 16:11 | Setup URB Entry Read Length | uint |  |
| 3 | 23:18 | Constant URB Entry Read Offset | uint |  |
| 3 | 30:25 | Constant URB Entry Read Length | uint |  |
| 4 | 0 | Statistics Enable | bool |  |
| 4 | 4:2 | Sampler Count | uint |  |
| 4 | 31:5 | Sampler State Pointer | address |  |
| 5 | 0 | 8 Pixel Dispatch Enable | bool |  |
| 5 | 1 | 16 Pixel Dispatch Enable | bool |  |
| 5 | 2 | 32 Pixel Dispatch Enable | bool |  |
| 5 | 3 | Contiguous 32 Pixel Dispatch Enable | bool |  |
| 5 | 4 | Contiguous 64 Pixel Dispatch Enable | bool |  |
| 5 | 6 | Fast Span Coverage Enable | bool |  |
| 5 | 7 | Depth Buffer Clear | bool |  |
| 5 | 8 | Depth Buffer Resolve Enable | bool |  |
| 5 | 9 | Hierarchical Depth Buffer Resolve Enable | bool |  |
| 5 | 10 | Legacy Global Depth Bias Enable | bool |  |
| 5 | 11 | Line Stipple Enable | bool |  |
| 5 | 12 | Global Depth Offset Enable | bool |  |
| 5 | 13 | Polygon Stipple Enable | bool |  |
| 5 | 15:14 | Line Antialiasing Region Width | uint | 0=0.5 pixels; 1=1.0 pixels; 2=2.0 pixels; 3=4.0 pixels |
| 5 | 17:16 | Line End Cap Antialiasing Region Width | uint | 0=0.5 pixels; 1=1.0 pixels; 2=2.0 pixels; 3=4.0 pixels |
| 5 | 18 | Early Depth Test Enable | bool |  |
| 5 | 19 | Thread Dispatch Enable | bool |  |
| 5 | 20 | Pixel Shader Uses Source Depth | bool |  |
| 5 | 21 | Pixel Shader Computed Depth | bool |  |
| 5 | 22 | Pixel Shader Kills Pixel | bool |  |
| 5 | 23 | Legacy Diamond Line Rasterization | bool |  |
| 5 | 31:25 | Maximum Number of Threads | uint |  |
| 6 | 31:0 | Global Depth Offset Constant | float |  |
| 7 | 31:0 | Global Depth Offset Scale | float |  |
| 8 | 3:1 | GRF Register Count 1 | uint |  |
| 8 | 31:6 | Kernel Start Pointer 1 | offset |  |
| 9 | 3:1 | GRF Register Count 2 | uint |  |
| 9 | 31:6 | Kernel Start Pointer 2 | offset |  |
| 10 | 3:1 | GRF Register Count 3 | uint |  |
| 10 | 31:6 | Kernel Start Pointer 3 | offset |  |

## Commands

| Command | Gens | Header (dword 0) | Length (dwords) | Engine |
|---|---|---|---|---|
| [3DPRIMITIVE](#3dprimitive) | 4 | 0x7B000004 | 6 | render |
| [3DPRIMITIVE](#3dprimitive) | 4.5, 5 | 0x7B000004 | 6 | render |
| [3DSTATE_AA_LINE_PARAMETERS](#3dstate_aa_line_parameters) | 4.5, 5 | 0x790A0001 | 3 | render |
| [3DSTATE_BINDING_TABLE_POINTERS](#3dstate_binding_table_pointers) | 4, 4.5, 5 | 0x78010004 | 6 | render |
| [3DSTATE_CLEAR_PARAMS](#3dstate_clear_params) | 5 | 0x79100000 | 2 | render |
| [3DSTATE_CONSTANT_COLOR](#3dstate_constant_color) | 4, 4.5, 5 | 0x79010003 | 5 | render |
| [3DSTATE_DEPTH_BUFFER](#3dstate_depth_buffer) | 4 | 0x79050003 | 5 | render |
| [3DSTATE_DEPTH_BUFFER](#3dstate_depth_buffer) | 4.5 | 0x79050004 | 6 | render |
| [3DSTATE_DEPTH_BUFFER](#3dstate_depth_buffer) | 5 | 0x79050004 | 6 | render |
| [3DSTATE_DRAWING_RECTANGLE](#3dstate_drawing_rectangle) | 4, 4.5, 5 | 0x79000002 | 4 | render |
| [3DSTATE_GLOBAL_DEPTH_OFFSET_CLAMP](#3dstate_global_depth_offset_clamp) | 4, 4.5, 5 | 0x79090000 | 2 | render |
| [3DSTATE_HIER_DEPTH_BUFFER](#3dstate_hier_depth_buffer) | 5 | 0x790F0001 | 3 | render |
| [3DSTATE_INDEX_BUFFER](#3dstate_index_buffer) | 4, 4.5, 5 | 0x780A0001 | 3 | render |
| [3DSTATE_LINE_STIPPLE](#3dstate_line_stipple) | 4, 5 | 0x79080001 | 3 | render |
| [3DSTATE_LINE_STIPPLE](#3dstate_line_stipple) | 4.5 | 0x79080001 | 3 | render |
| [3DSTATE_PIPELINED_POINTERS](#3dstate_pipelined_pointers) | 4, 4.5, 5 | 0x78000005 | 7 | render |
| [3DSTATE_POLY_STIPPLE_OFFSET](#3dstate_poly_stipple_offset) | 4, 4.5, 5 | 0x79060000 | 2 | render |
| [3DSTATE_POLY_STIPPLE_PATTERN](#3dstate_poly_stipple_pattern) | 4, 4.5, 5 | 0x7907001F | 33 | render |
| [3DSTATE_STENCIL_BUFFER](#3dstate_stencil_buffer) | 5 | 0x790E0001 | 3 | render |
| [3DSTATE_VERTEX_BUFFERS](#3dstate_vertex_buffers) | 4, 4.5, 5 | 0x78080003 | variable | render |
| [3DSTATE_VERTEX_ELEMENTS](#3dstate_vertex_elements) | 4, 4.5, 5 | 0x78090001 | variable | render |
| [3DSTATE_VF_STATISTICS](#3dstate_vf_statistics) | 4 | 0x780B0000 | 1 | render |
| [3DSTATE_VF_STATISTICS](#3dstate_vf_statistics) | 4.5, 5 | 0x680B0000 | 1 | render |
| [CONSTANT_BUFFER](#constant_buffer) | 4, 4.5 | 0x60020000 | 2 | render |
| [CONSTANT_BUFFER](#constant_buffer) | 5 | 0x60020000 | 2 | render |
| [CS_URB_STATE](#cs_urb_state) | 4, 4.5, 5 | 0x60010000 | 2 | render |
| [MI_FLUSH](#mi_flush) | 4, 4.5 | 0x02000000 | 1 | render |
| [MI_FLUSH](#mi_flush) | 5 | 0x02000000 | 1 | render |
| [MI_LOAD_REGISTER_IMM](#mi_load_register_imm) | 4, 4.5, 5 | 0x11000001 | 3 | any |
| [MI_STORE_DATA_IMM](#mi_store_data_imm) | 4, 4.5 | 0x10000002 | 5 | any |
| [MI_STORE_DATA_IMM](#mi_store_data_imm) | 5 | 0x10000002 | 5 | any |
| [MI_STORE_REGISTER_MEM](#mi_store_register_mem) | 4, 4.5 | 0x12000001 | 3 | any |
| [MI_STORE_REGISTER_MEM](#mi_store_register_mem) | 5 | 0x12000001 | 3 | any |
| [PIPELINE_SELECT](#pipeline_select) | 4 | 0x61040000 | 1 | render |
| [PIPELINE_SELECT](#pipeline_select) | 4.5 | 0x69040000 | 1 | render |
| [PIPELINE_SELECT](#pipeline_select) | 5 | 0x69040000 | 1 | render |
| [PIPE_CONTROL](#pipe_control) | 4 | 0x7A000002 | 4 | render |
| [PIPE_CONTROL](#pipe_control) | 4.5 | 0x7A000002 | 4 | render |
| [PIPE_CONTROL](#pipe_control) | 5 | 0x7A000002 | 4 | render |
| [STATE_BASE_ADDRESS](#state_base_address) | 4, 4.5 | 0x61010004 | 6 | render |
| [STATE_BASE_ADDRESS](#state_base_address) | 5 | 0x61010006 | 8 | render |
| [STATE_SIP](#state_sip) | 4, 4.5, 5 | 0x61020000 | 2 | render |
| [URB_FENCE](#urb_fence) | 4 | 0x60000001 | 3 | any |
| [URB_FENCE](#urb_fence) | 4.5, 5 | 0x60000001 | 3 | render |
| [XY_COLOR_BLT](#xy_color_blt) | 4, 4.5 | 0x54000004 | 6 | render |
| [XY_COLOR_BLT](#xy_color_blt) | 5 | 0x54000004 | 6 | render |
| [XY_SETUP_BLT](#xy_setup_blt) | 4, 4.5 | 0x40400006 | 8 | render |
| [XY_SETUP_BLT](#xy_setup_blt) | 5 | 0x40400006 | 8 | blitter |
| [XY_SRC_COPY_BLT](#xy_src_copy_blt) | 4, 4.5 | 0x54C00006 | 8 | render |
| [XY_SRC_COPY_BLT](#xy_src_copy_blt) | 5 | 0x54C00006 | 8 | render |
| [XY_TEXT_IMMEDIATE_BLT](#xy_text_immediate_blt) | 4, 4.5, 5 | 0x4C400001 | 3 | render |

### 3DPRIMITIVE

**Gens 4** (length 6 dwords, bias 2, engine render, header 0x7B000004)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 7:0 | DWord Length | uint | default 4 |
| 0 | 14:10 | Primitive Topology Type | 3D_Prim_Topo_Type |  |
| 0 | 15 | Vertex Access Type | uint | 0=SEQUENTIAL; 1=RANDOM |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 0 |
| 0 | 26:24 | 3D Command Opcode | uint | default 3 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 31:0 | Vertex Count Per Instance | uint |  |
| 2 | 31:0 | Start Vertex Location | uint |  |
| 3 | 31:0 | Instance Count | uint | default 1 — 0=UNDEFINED; 1='non-instanced' operation |
| 5 | 31:0 | Base Vertex Location | int |  |

**Gens 4.5, 5** (length 6 dwords, bias 2, engine render, header 0x7B000004)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 7:0 | DWord Length | uint | default 4 |
| 0 | 9 | Indirect Vertex Count | uint |  |
| 0 | 14:10 | Primitive Topology Type | 3D_Prim_Topo_Type |  |
| 0 | 15 | Vertex Access Type | uint | 0=SEQUENTIAL; 1=RANDOM |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 0 |
| 0 | 26:24 | 3D Command Opcode | uint | default 3 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 31:0 | Vertex Count Per Instance | uint |  |
| 2 | 31:0 | Start Vertex Location | uint |  |
| 3 | 31:0 | Instance Count | uint |  |
| 4 | 31:0 | Start Instance Location | uint |  |
| 5 | 31:0 | Base Vertex Location | int |  |

### 3DSTATE_AA_LINE_PARAMETERS

**Gens 4.5, 5** (length 3 dwords, bias 2, engine render, header 0x790A0001)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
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

**Gens 4, 4.5, 5** (length 6 dwords, bias 2, engine render, header 0x78010004)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 7:0 | DWord Length | uint | default 4 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 1 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 31:5 | Pointer to VS Binding Table | offset |  |
| 2 | 31:5 | Pointer to GS Binding Table | offset |  |
| 3 | 31:5 | Pointer to CLIP Binding Table | offset |  |
| 4 | 31:5 | Pointer to SF Binding Table | offset |  |
| 5 | 31:5 | Pointer to PS Binding Table | offset |  |

### 3DSTATE_CLEAR_PARAMS

**Gens 5** (length 2 dwords, bias 2, engine render, header 0x79100000)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 7:0 | DWord Length | uint | default 0 |
| 0 | 15 | Depth Clear Value Valid | bool |  |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 16 |
| 0 | 26:24 | 3D Command Opcode | uint | default 1 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 31:0 | Depth Clear Value | uint |  |

### 3DSTATE_CONSTANT_COLOR

**Gens 4, 4.5, 5** (length 5 dwords, bias 2, engine render, header 0x79010003)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 7:0 | DWord Length | uint | default 3 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 1 |
| 0 | 26:24 | 3D Command Opcode | uint | default 1 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 31:0 | Blend Constant Color Red | float |  |
| 2 | 31:0 | Blend Constant Color Green | float |  |
| 3 | 31:0 | Blend Constant Color Blue | float |  |
| 4 | 31:0 | Blend Constant Color Alpha | float |  |

### 3DSTATE_DEPTH_BUFFER

**Gens 4** (length 5 dwords, bias 2, engine render, header 0x79050003)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 7:0 | DWord Length | uint | default 3 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 5 |
| 0 | 26:24 | 3D Command Opcode | uint | default 1 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 16:0 | Surface Pitch | uint |  |
| 1 | 20:18 | Surface Format | uint | 0=D32_FLOAT_S8X24_UINT; 1=D32_FLOAT; 2=D24_UNORM_S8_UINT; 3=D24_UNORM_X8_UINT; 5=D16_UNORM |
| 1 | 24:23 | Software Tiled Rendering Mode | uint | 0=NORMAL; 1=STR1; 3=STR2 |
| 1 | 25 | Depth Buffer Coordinate Offset Disable | bool |  |
| 1 | 26 | Tile Walk | uint | 1=TILEWALK_YMAJOR |
| 1 | 27 | Tiled Surface | bool |  |
| 1 | 31:29 | Surface Type | uint | 0=SURFTYPE_1D; 1=SURFTYPE_2D; 2=SURFTYPE_3D; 3=SURFTYPE_CUBE; 7=SURFTYPE_NULL |
| 2 | 31:0 | Surface Base Address | address |  |
| 3 | 1 | MIP Map Layout Mode | uint | 0=MIPLAYOUT_BELOW; 1=MIPLAYOUT_RIGHT |
| 3 | 5:2 | LOD | uint |  |
| 3 | 18:6 | Width | uint |  |
| 3 | 31:19 | Height | uint | 0=SURFTYPE_1D:  must be zero |
| 4 | 9:1 | Render Target View Extent | uint |  |
| 4 | 20:10 | Minimum Array Element | uint |  |
| 4 | 31:21 | Depth | uint | 0=SURFTYPE_CUBE:  must be zero |

**Gens 4.5** (length 6 dwords, bias 2, engine render, header 0x79050004)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 7:0 | DWord Length | uint | default 4 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 5 |
| 0 | 26:24 | 3D Command Opcode | uint | default 1 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 16:0 | Surface Pitch | uint |  |
| 1 | 20:18 | Surface Format | uint | 0=D32_FLOAT_S8X24_UINT; 1=D32_FLOAT; 2=D24_UNORM_S8_UINT; 3=D24_UNORM_X8_UINT; 5=D16_UNORM |
| 1 | 24:23 | Software Tiled Rendering Mode | uint | 0=NORMAL; 1=STR1; 3=STR2 |
| 1 | 25 | Depth Buffer Coordinate Offset Disable | bool |  |
| 1 | 26 | Tile Walk | uint | 1=TILEWALK_YMAJOR |
| 1 | 27 | Tiled Surface | bool |  |
| 1 | 31:29 | Surface Type | uint | 0=SURFTYPE_1D; 1=SURFTYPE_2D; 2=SURFTYPE_3D; 3=SURFTYPE_CUBE; 7=SURFTYPE_NULL |
| 2 | 31:0 | Surface Base Address | address |  |
| 3 | 1 | MIP Map Layout Mode | uint | 0=MIPLAYOUT_BELOW; 1=MIPLAYOUT_RIGHT |
| 3 | 5:2 | LOD | uint |  |
| 3 | 18:6 | Width | uint |  |
| 3 | 31:19 | Height | uint | 0=SURFTYPE_1D:  must be zero |
| 4 | 9:1 | Render Target View Extent | uint |  |
| 4 | 20:10 | Minimum Array Element | uint |  |
| 4 | 31:21 | Depth | uint | 0=SURFTYPE_CUBE:  must be zero |
| 5 | 15:0 | Depth Coordinate Offset X | int |  |
| 5 | 31:16 | Depth Coordinate Offset Y | int |  |

**Gens 5** (length 6 dwords, bias 2, engine render, header 0x79050004)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 7:0 | DWord Length | uint | default 4 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 5 |
| 0 | 26:24 | 3D Command Opcode | uint | default 1 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 16:0 | Surface Pitch | uint |  |
| 1 | 20:18 | Surface Format | uint | 0=D32_FLOAT_S8X24_UINT; 1=D32_FLOAT; 2=D24_UNORM_S8_UINT; 3=D24_UNORM_X8_UINT; 5=D16_UNORM |
| 1 | 21 | Separate Stencil Buffer Enable | bool |  |
| 1 | 22 | Hierarchical Depth Buffer Enable | bool |  |
| 1 | 24:23 | Software Tiled Rendering Mode | uint | 0=NORMAL; 1=STR1; 3=STR2 |
| 1 | 26 | Tile Walk | uint | 1=TILEWALK_YMAJOR |
| 1 | 27 | Tiled Surface | bool |  |
| 1 | 31:29 | Surface Type | uint | 0=SURFTYPE_1D; 1=SURFTYPE_2D; 2=SURFTYPE_3D; 3=SURFTYPE_CUBE; 7=SURFTYPE_NULL |
| 2 | 31:0 | Surface Base Address | address |  |
| 3 | 1 | MIP Map Layout Mode | uint | 0=MIPLAYOUT_BELOW; 1=MIPLAYOUT_RIGHT |
| 3 | 5:2 | LOD | uint |  |
| 3 | 18:6 | Width | uint |  |
| 3 | 31:19 | Height | uint |  |
| 4 | 9:1 | Render Target View Extent | uint |  |
| 4 | 20:10 | Minimum Array Element | uint |  |
| 4 | 31:21 | Depth | uint |  |
| 5 | 15:0 | Depth Coordinate Offset X | int |  |
| 5 | 31:16 | Depth Coordinate Offset Y | int |  |

### 3DSTATE_DRAWING_RECTANGLE

**Gens 4, 4.5, 5** (length 4 dwords, bias 2, engine render, header 0x79000002)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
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

### 3DSTATE_GLOBAL_DEPTH_OFFSET_CLAMP

**Gens 4, 4.5, 5** (length 2 dwords, bias 2, engine render, header 0x79090000)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 7:0 | DWord Length | uint | default 0 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 9 |
| 0 | 26:24 | 3D Command Opcode | uint | default 1 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 31:0 | Global Depth Offset Clamp | float |  |

### 3DSTATE_HIER_DEPTH_BUFFER

**Gens 5** (length 3 dwords, bias 2, engine render, header 0x790F0001)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 7:0 | DWord Length | uint | default 1 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 15 |
| 0 | 26:24 | 3D Command Opcode | uint | default 1 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 16:0 | Surface Pitch | uint |  |
| 2 | 31:0 | Surface Base Address | address |  |

### 3DSTATE_INDEX_BUFFER

**Gens 4, 4.5, 5** (length 3 dwords, bias 2, engine render, header 0x780A0001)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 7:0 | DWord Length | uint | default 1 |
| 0 | 9:8 | Index Format | uint | prefix INDEX — 0=BYTE; 1=WORD; 2=DWORD |
| 0 | 10 | Cut Index Enable | bool |  |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 10 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 31:0 | Buffer Starting Address | address |  |
| 2 | 31:0 | Buffer Ending Address | address |  |

### 3DSTATE_LINE_STIPPLE

**Gens 4, 5** (length 3 dwords, bias 2, engine render, header 0x79080001)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 7:0 | DWord Length | uint | default 1 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 8 |
| 0 | 26:24 | 3D Command Opcode | uint | default 1 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 15:0 | Line Stipple Pattern | uint |  |
| 1 | 19:16 | Current Stipple Index | uint |  |
| 1 | 29:21 | Current Repeat Counter | uint |  |
| 1 | 31 | Modify Enable | bool |  |
| 2 | 8:0 | Line Stipple Repeat Count | uint |  |
| 2 | 31:16 | Line Stipple Inverse Repeat Count | u1.13 |  |

**Gens 4.5** (length 3 dwords, bias 2, engine render, header 0x79080001)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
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

### 3DSTATE_PIPELINED_POINTERS

**Gens 4, 4.5, 5** (length 7 dwords, bias 2, engine render, header 0x78000005)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 7:0 | DWord Length | uint | default 5 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 0 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 31:5 | Pointer to VS State | address |  |
| 2 | 0 | GS Enable | bool |  |
| 2 | 31:5 | Pointer to GS State | address |  |
| 3 | 0 | Clip Enable | bool |  |
| 3 | 31:5 | Pointer to CLIP State | address |  |
| 4 | 31:5 | Pointer to SF State | address |  |
| 5 | 31:5 | Pointer to WM State | address |  |
| 6 | 31:5 | Pointer to Color Calc State | address |  |

### 3DSTATE_POLY_STIPPLE_OFFSET

**Gens 4, 4.5, 5** (length 2 dwords, bias 2, engine render, header 0x79060000)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 7:0 | DWord Length | uint | default 0 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 6 |
| 0 | 26:24 | 3D Command Opcode | uint | default 1 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 4:0 | Polygon Stipple Y Offset | uint |  |
| 1 | 12:8 | Polygon Stipple X Offset | uint |  |

### 3DSTATE_POLY_STIPPLE_PATTERN

**Gens 4, 4.5, 5** (length 33 dwords, bias 2, engine render, header 0x7907001F)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 7:0 | DWord Length | uint | default 31 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 7 |
| 0 | 26:24 | 3D Command Opcode | uint | default 1 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1+ | | *group: 32 x 32 bits, starting at dword 1* | | |
| +0 | 31:0 | Pattern Row | uint |  |

### 3DSTATE_STENCIL_BUFFER

**Gens 5** (length 3 dwords, bias 2, engine render, header 0x790E0001)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 7:0 | DWord Length | uint | default 1 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 14 |
| 0 | 26:24 | 3D Command Opcode | uint | default 1 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 16:0 | Surface Pitch | uint |  |
| 2 | 31:0 | Surface Base Address | address |  |

### 3DSTATE_VERTEX_BUFFERS

**Gens 4, 4.5, 5** (length variable dwords, bias 2, engine render, header 0x78080003)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 7:0 | DWord Length | uint | default 3 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 8 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1+ | | *group: variable count x 128 bits, starting at dword 1* | | |
| +0-3 | 127:0 (from dword 0) | Vertex Buffer State | VERTEX_BUFFER_STATE |  |

### 3DSTATE_VERTEX_ELEMENTS

**Gens 4, 4.5, 5** (length variable dwords, bias 2, engine render, header 0x78090001)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 7:0 | DWord Length | uint | default 1 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 9 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1+ | | *group: variable count x 64 bits, starting at dword 1* | | |
| +0-1 | 63:0 (from dword 0) | Element | VERTEX_ELEMENT_STATE |  |

### 3DSTATE_VF_STATISTICS

**Gens 4** (length 1 dwords, bias 1, engine render, header 0x780B0000)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 0 | Statistics Enable | bool |  |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 11 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |

**Gens 4.5, 5** (length 1 dwords, bias 1, engine render, header 0x680B0000)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 0 | Statistics Enable | bool |  |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 11 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 1 |
| 0 | 31:29 | Command Type | uint | default 3 |

### CONSTANT_BUFFER

**Gens 4, 4.5** (length 2 dwords, bias 2, engine render, header 0x60020000)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 7:0 | DWord Length | uint | default 0 |
| 0 | 8 | Valid | bool | default 0 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 2 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 0 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 5:0 | Buffer Length | uint |  |
| 1 | 31:6 | Buffer Starting Address | address |  |

**Gens 5** (length 2 dwords, bias 2, engine render, header 0x60020000)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 7:0 | DWord Length | uint | default 0 |
| 0 | 8 | Valid | bool |  |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 2 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 0 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 5:0 | Buffer Length | uint |  |
| 1 | 31:6 | Buffer Starting Address | address |  |

### CS_URB_STATE

**Gens 4, 4.5, 5** (length 2 dwords, bias 2, engine render, header 0x60010000)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 7:0 | DWord Length | uint | default 0 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 1 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 0 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 2:0 | Number of URB Entries | uint |  |
| 1 | 8:4 | URB Entry Allocation Size | uint |  |

### MI_FLUSH

**Gens 4, 4.5** (length 1 dwords, bias 1, engine render, header 0x02000000)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 1 | State/Instruction Cache Invalidate | uint | 0=Don't Invalidate; 1=Invalidate |
| 0 | 2 | Render Cache Flush Inhibit | uint | 0=Flush; 1=Don't Flush |
| 0 | 3 | Global Snapshot Count Reset | uint | 0=Don't Reset; 1=Reset |
| 0 | 28:23 | MI Command Opcode | uint | default 4 |
| 0 | 31:29 | Command Type | uint | default 0 |

**Gens 5** (length 1 dwords, bias 1, engine render, header 0x02000000)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 1 | State/Instruction Cache Invalidate | uint | 0=Don't Invalidate; 1=Invalidate |
| 0 | 2 | Render Cache Flush Inhibit | uint | 0=Flush; 1=Don't Flush |
| 0 | 3 | Global Snapshot Count Reset | uint | 0=Don't Reset; 1=Reset |
| 0 | 4 | Generic Media State Clear | bool |  |
| 0 | 5 | Indirect State Pointers Disable | bool |  |
| 0 | 6 | Protected Memory Enable | bool |  |
| 0 | 28:23 | MI Command Opcode | uint | default 4 |
| 0 | 31:29 | Command Type | uint | default 0 |

### MI_LOAD_REGISTER_IMM

**Gens 4, 4.5, 5** (length 3 dwords, bias 2, engine any, header 0x11000001)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 5:0 | DWord Length | uint | default 1 |
| 0 | 11:8 | Byte Write Disables | uint |  |
| 0 | 28:23 | MI Command Opcode | uint | default 34 |
| 0 | 31:29 | Command Type | uint | default 0 |
| 1 | 31:2 | Register Offset | offset |  |
| 2 | 31:0 | Data DWord | uint |  |
| 3+ | | *group: variable count x 64 bits, starting at dword 3* | | |
| +0 | 31:2 | Register Offset | offset |  |
| +1 | 31:0 | Data DWord | uint |  |

### MI_STORE_DATA_IMM

**Gens 4, 4.5** (length 5 dwords, bias 2, engine any, header 0x10000002)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 5:0 | DWord Length | uint | default 2 |
| 0 | 21 | BitFieldName | uint |  |
| 0 | 22 | Memory Address Type | bool |  |
| 0 | 28:23 | MI Command Opcode | uint | default 32 |
| 0 | 31:29 | Command Type | uint | default 0 |
| 1 | 3:0 | Physical Start Address Extension | address |  |
| 2 | 31:2 | Address | address |  |
| 3-4 | 63:0 (from dword 3) | Immediate Data | uint |  |

**Gens 5** (length 5 dwords, bias 2, engine any, header 0x10000002)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 5:0 | DWord Length | uint | default 2 |
| 0 | 22 | Memory Address Type | bool |  |
| 0 | 28:23 | MI Command Opcode | uint | default 32 |
| 0 | 31:29 | Command Type | uint | default 0 |
| 1 | 3:0 | Physical Start Address Extension | address |  |
| 2 | 31:2 | Address | address |  |
| 3-4 | 63:0 (from dword 3) | Immediate Data | uint |  |

### MI_STORE_REGISTER_MEM

**Gens 4, 4.5** (length 3 dwords, bias 2, engine any, header 0x12000001)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 7:0 | DWord Length | uint | default 1 |
| 0 | 22 | Use Global GTT | bool |  |
| 0 | 28:23 | MI Command Opcode | uint | default 36 |
| 0 | 31:29 | Command Type | uint | default 0 |
| 1 | 22:2 | Register Address | offset |  |
| 1 | 31:28 | Physical Start Address Extension | address |  |
| 2 | 31:2 | Memory Address | address |  |

**Gens 5** (length 3 dwords, bias 2, engine any, header 0x12000001)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 7:0 | DWord Length | uint | default 1 |
| 0 | 22 | Use Global GTT | bool |  |
| 0 | 28:23 | MI Command Opcode | uint | default 36 |
| 0 | 31:29 | Command Type | uint | default 0 |
| 1 | 25:2 | Register Address | offset |  |
| 2 | 31:2 | Memory Address | address |  |

### PIPELINE_SELECT

**Gens 4** (length 1 dwords, bias 1, engine render, header 0x61040000)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 0 | Pipeline Selection | uint | 0=3D; 1=Media |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 4 |
| 0 | 26:24 | 3D Command Opcode | uint | default 1 |
| 0 | 28:27 | Command SubType | uint | default 0 |
| 0 | 31:29 | Command Type | uint | default 3 |

**Gens 4.5** (length 1 dwords, bias 1, engine render, header 0x69040000)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 1:0 | Pipeline Selection | uint | 0=3D; 1=Media |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 4 |
| 0 | 26:24 | 3D Command Opcode | uint | default 1 |
| 0 | 28:27 | Command SubType | uint | default 1 |
| 0 | 31:29 | Command Type | uint | default 3 |

**Gens 5** (length 1 dwords, bias 1, engine render, header 0x69040000)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 1:0 | Pipeline Selection | uint | 0=3D; 1=Media; 2=GPGPU |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 4 |
| 0 | 26:24 | 3D Command Opcode | uint | default 1 |
| 0 | 28:27 | Command SubType | uint | default 1 |
| 0 | 31:29 | Command Type | uint | default 3 |

### PIPE_CONTROL

**Gens 4** (length 4 dwords, bias 2, engine render, header 0x7A000002)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 7:0 | DWord Length | uint | default 2 |
| 0 | 8 | Notify Enable | bool |  |
| 0 | 11 | Instruction Cache Invalidate Enable | bool |  |
| 0 | 12 | Write Cache Flush | bool |  |
| 0 | 13 | Depth Stall Enable | bool |  |
| 0 | 15:14 | Post Sync Operation | uint | 0=No Write; 1=Write Immediate Data; 2=Write PS Depth Count; 3=Write Timestamp |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 0 |
| 0 | 26:24 | 3D Command Opcode | uint | default 2 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 2 | Destination Address Type | uint | prefix DAT — 1=GGTT |
| 1 | 31:3 | Address | address |  |
| 2-3 | 63:0 (from dword 2) | Immediate Data | uint |  |

**Gens 4.5** (length 4 dwords, bias 2, engine render, header 0x7A000002)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 7:0 | DWord Length | uint | default 2 |
| 0 | 8 | Notify Enable | bool |  |
| 0 | 9 | Indirect State Pointers Disable | bool |  |
| 0 | 10 | Texture Cache Flush Enable | bool |  |
| 0 | 11 | Instruction Cache Invalidate Enable | bool |  |
| 0 | 12 | Write Cache Flush | bool |  |
| 0 | 13 | Depth Stall Enable | bool |  |
| 0 | 15:14 | Post Sync Operation | uint | 0=No Write; 1=Write Immediate Data; 2=Write PS Depth Count; 3=Write Timestamp |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 0 |
| 0 | 26:24 | 3D Command Opcode | uint | default 2 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 2 | Destination Address Type | uint | prefix DAT — 0=PGTT; 1=GGTT |
| 1 | 31:3 | Address | address |  |
| 2-3 | 63:0 (from dword 2) | Immediate Data | uint |  |

**Gens 5** (length 4 dwords, bias 2, engine render, header 0x7A000002)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 7:0 | DWord Length | uint | default 2 |
| 0 | 8 | Notify Enable | bool |  |
| 0 | 9 | Indirect State Pointers Disable | bool |  |
| 0 | 10 | Texture Cache Flush Enable | bool |  |
| 0 | 11 | Instruction Cache Invalidate Enable | bool |  |
| 0 | 12 | Write Cache Flush | bool |  |
| 0 | 13 | Depth Stall Enable | bool |  |
| 0 | 15:14 | Post Sync Operation | uint | 0=No Write; 1=Write Immediate Data; 2=Write PS Depth Count; 3=Write Timestamp |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 0 |
| 0 | 26:24 | 3D Command Opcode | uint | default 2 |
| 0 | 28:27 | Command SubType | uint | default 3 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 0 | Depth Cache Flush Inhibit | uint | 0=Flushed; 1=Not Flushed |
| 1 | 1 | Stall At Pixel Scoreboard | bool |  |
| 1 | 2 | Destination Address Type | uint | prefix DAT — 0=PGTT; 1=GGTT |
| 1 | 31:3 | Address | address |  |
| 2-3 | 63:0 (from dword 2) | Immediate Data | uint |  |

### STATE_BASE_ADDRESS

**Gens 4, 4.5** (length 6 dwords, bias 2, engine render, header 0x61010004)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 7:0 | DWord Length | uint | default 4 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 1 |
| 0 | 26:24 | 3D Command Opcode | uint | default 1 |
| 0 | 28:27 | Command SubType | uint | default 0 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 0 | General State Base Address Modify Enable | bool |  |
| 1 | 31:12 | General State Base Address | address |  |
| 2 | 0 | Surface State Base Address Modify Enable | bool |  |
| 2 | 31:12 | Surface State Base Address | address |  |
| 3 | 0 | Indirect Object Base Address Modify Enable | bool |  |
| 3 | 31:12 | Indirect Object Base Address | address |  |
| 4 | 0 | General State Access Upper Bound Modify Enable | bool |  |
| 4 | 31:12 | General State Access Upper Bound | address |  |
| 5 | 0 | Indirect Object Access Upper Bound Modify Enable | bool |  |
| 5 | 31:12 | Indirect Object Access Upper Bound | address |  |

**Gens 5** (length 8 dwords, bias 2, engine render, header 0x61010006)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 7:0 | DWord Length | uint | default 6 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 1 |
| 0 | 26:24 | 3D Command Opcode | uint | default 1 |
| 0 | 28:27 | Command SubType | uint | default 0 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 0 | General State Base Address Modify Enable | bool |  |
| 1 | 31:12 | General State Base Address | address |  |
| 2 | 0 | Surface State Base Address Modify Enable | bool |  |
| 2 | 31:12 | Surface State Base Address | address |  |
| 3 | 0 | Indirect Object Base Address Modify Enable | bool |  |
| 3 | 31:12 | Indirect Object Base Address | address |  |
| 4 | 0 | Instruction Base Address Modify Enable | bool |  |
| 4 | 31:12 | Instruction Base Address | address |  |
| 5 | 0 | General State Access Upper Bound Modify Enable | bool |  |
| 5 | 31:12 | General State Access Upper Bound | address |  |
| 6 | 0 | Indirect Object Access Upper Bound Modify Enable | bool |  |
| 6 | 31:12 | Indirect Object Access Upper Bound | address |  |
| 7 | 0 | Instruction Access Upper Bound Modify Enable | bool |  |
| 7 | 31:12 | Instruction Access Upper Bound | address |  |

### STATE_SIP

**Gens 4, 4.5, 5** (length 2 dwords, bias 2, engine render, header 0x61020000)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 7:0 | DWord Length | uint | default 0 |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 2 |
| 0 | 26:24 | 3D Command Opcode | uint | default 1 |
| 0 | 28:27 | Command SubType | uint | default 0 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 31:4 | System Instruction Pointer | offset |  |

### URB_FENCE

**Gens 4** (length 3 dwords, bias 2, engine any, header 0x60000001)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 7:0 | DWord Length | uint | default 1 |
| 0 | 8 | VS Unit URB Reallocation Request | bool |  |
| 0 | 9 | GS Unit URB Reallocation Request | bool |  |
| 0 | 10 | CLIP Unit URB Reallocation Request | bool |  |
| 0 | 11 | SF Unit URB Reallocation Request | bool |  |
| 0 | 12 | VFE Unit URB Reallocation Request | bool |  |
| 0 | 13 | CS Unit URB Reallocation Request | bool |  |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 0 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 0 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 9:0 | VS Fence | uint |  |
| 1 | 19:10 | GS Fence | uint |  |
| 1 | 29:20 | CLIP Fence | uint |  |
| 2 | 9:0 | SF Fence | uint |  |
| 2 | 19:10 | VFE Fence | uint |  |
| 2 | 30:20 | CS Fence | uint |  |

**Gens 4.5, 5** (length 3 dwords, bias 2, engine render, header 0x60000001)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 7:0 | DWord Length | uint | default 1 |
| 0 | 8 | VS Unit URB Reallocation Request | bool |  |
| 0 | 9 | GS Unit URB Reallocation Request | bool |  |
| 0 | 10 | CLIP Unit URB Reallocation Request | bool |  |
| 0 | 11 | SF Unit URB Reallocation Request | bool |  |
| 0 | 12 | VFE Unit URB Reallocation Request | bool |  |
| 0 | 13 | CS Unit URB Reallocation Request | bool |  |
| 0 | 23:16 | 3D Command Sub Opcode | uint | default 0 |
| 0 | 26:24 | 3D Command Opcode | uint | default 0 |
| 0 | 28:27 | Command SubType | uint | default 0 |
| 0 | 31:29 | Command Type | uint | default 3 |
| 1 | 9:0 | VS Fence | uint |  |
| 1 | 19:10 | GS Fence | uint |  |
| 1 | 29:20 | CLIP Fence | uint |  |
| 2 | 9:0 | SF Fence | uint |  |
| 2 | 19:10 | VFE Fence | uint |  |
| 2 | 30:20 | CS Fence | uint |  |

### XY_COLOR_BLT

**Gens 4, 4.5** (length 6 dwords, bias 2, engine render, header 0x54000004)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 7:0 | DWord Length | uint | default 4 |
| 0 | 11 | Tiling Enable | bool |  |
| 0 | 21:20 | 32bpp Byte Mask | uint |  |
| 0 | 28:22 | 2D Command Opcode | uint | default 80 |
| 0 | 31:29 | Command Type | uint | default 2 |
| 1 | 15:0 | Destination Pitch | int |  |
| 1 | 23:16 | Raster Operation | uint |  |
| 1 | 25:24 | Color Depth | uint | prefix COLOR_DEPTH — 0=8 bit; 1=565; 2=1555; 3=32 bit |
| 1 | 30 | Clipping Enabled | bool |  |
| 2 | 15:0 | Destination X1 Coordinate | int |  |
| 2 | 31:16 | Destination Y1 Coordinate | int |  |
| 3 | 15:0 | Destination X2 Coordinate | int |  |
| 3 | 31:16 | Destination Y2 Coordinate | int |  |
| 4 | 31:0 | Destination Base Address | address |  |
| 5 | 31:0 | Solid Pattern Color | int |  |

**Gens 5** (length 6 dwords, bias 2, engine render, header 0x54000004)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 7:0 | DWord Length | uint | default 4 |
| 0 | 11 | Tiling Enable | bool |  |
| 0 | 21:20 | 32bpp Byte Mask | uint |  |
| 0 | 28:22 | 2D Command Opcode | uint | default 80 |
| 0 | 31:29 | Command Type | uint | default 2 |
| 1 | 15:0 | Destination Pitch | int |  |
| 1 | 23:16 | Raster Operation | uint |  |
| 1 | 26:24 | Color Depth | uint | prefix COLOR_DEPTH — 0=8 bit; 1=565; 2=1555; 3=32 bit |
| 1 | 30 | Clipping Enabled | bool |  |
| 2 | 15:0 | Destination X1 Coordinate | int |  |
| 2 | 31:16 | Destination Y1 Coordinate | int |  |
| 3 | 15:0 | Destination X2 Coordinate | int |  |
| 3 | 31:16 | Destination Y2 Coordinate | int |  |
| 4 | 31:0 | Destination Base Address | address |  |
| 5 | 31:0 | Solid Pattern Color | int |  |

### XY_SETUP_BLT

**Gens 4, 4.5** (length 8 dwords, bias 2, engine render, header 0x40400006)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 7:0 | DWord Length | uint | default 6 |
| 0 | 11 | Tiling Enable | bool |  |
| 0 | 21:20 | 32bpp Byte Mask | uint |  |
| 0 | 28:22 | 2D Command Opcode | uint | default 1 |
| 0 | 31:29 | Command Type | uint | default 2 |
| 1 | 15:0 | Destination Pitch | int |  |
| 1 | 23:16 | Raster Operation | uint |  |
| 1 | 25:24 | Color Depth | uint | prefix COLOR_DEPTH — 0=8 bit; 1=565; 2=1555; 3=32 bit |
| 1 | 29 | Mono Source Transparency Mode | bool |  |
| 1 | 30 | Clipping Enabled | bool |  |
| 2 | 15:0 | ClipRect X1 Coordinate | int |  |
| 2 | 31:16 | ClipRect Y1 Coordinate | int |  |
| 3 | 15:0 | ClipRect X2 Coordinate | int |  |
| 3 | 31:16 | ClipRect Y2 Coordinate | int |  |
| 4 | 31:0 | Destination Base Address | address |  |
| 5 | 31:0 | Background Color | uint |  |
| 6 | 31:0 | Foreground Color | uint |  |
| 7 | 31:0 | Pattern Base Address | uint |  |

**Gens 5** (length 8 dwords, bias 2, engine blitter, header 0x40400006)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 7:0 | DWord Length | uint | default 6 |
| 0 | 11 | Tiling Enable | bool |  |
| 0 | 21:20 | 32bpp Byte Mask | uint |  |
| 0 | 28:22 | 2D Command Opcode | uint | default 1 |
| 0 | 31:29 | Command Type | uint | default 2 |
| 1 | 15:0 | Destination Pitch | int |  |
| 1 | 23:16 | Raster Operation | uint |  |
| 1 | 25:24 | Color Depth | uint | prefix COLOR_DEPTH — 0=8 bit; 1=565; 2=1555; 3=32 bit |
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

**Gens 4, 4.5** (length 8 dwords, bias 2, engine render, header 0x54C00006)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 7:0 | DWord Length | uint | default 6 |
| 0 | 11 | Destination Tiling Enable | bool |  |
| 0 | 15 | Source Tiling Enable | bool |  |
| 0 | 21:20 | 32bpp Byte Mask | uint |  |
| 0 | 28:22 | 2D Command Opcode | uint | default 83 |
| 0 | 31:29 | Command Type | uint | default 2 |
| 1 | 15:0 | Destination Pitch | int |  |
| 1 | 23:16 | Raster Operation | uint |  |
| 1 | 25:24 | Color Depth | uint | prefix COLOR_DEPTH — 0=8 bit; 1=565; 2=1555; 3=32 bit |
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

**Gens 5** (length 8 dwords, bias 2, engine render, header 0x54C00006)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 7:0 | DWord Length | uint | default 6 |
| 0 | 11 | Destination Tiling Enable | bool |  |
| 0 | 15 | Source Tiling Enable | bool |  |
| 0 | 21:20 | 32bpp Byte Mask | uint |  |
| 0 | 28:22 | 2D Command Opcode | uint | default 83 |
| 0 | 31:29 | Command Type | uint | default 2 |
| 1 | 15:0 | Destination Pitch | int |  |
| 1 | 23:16 | Raster Operation | uint |  |
| 1 | 26:24 | Color Depth | uint | prefix COLOR_DEPTH — 0=8 bit; 1=565; 2=1555; 3=32 bit |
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

### XY_TEXT_IMMEDIATE_BLT

**Gens 4, 4.5, 5** (length 3 dwords, bias 2, engine render, header 0x4C400001)

| DWord | Bits | Field | Type | Values / notes |
|---|---|---|---|---|
| 0 | 7:0 | DWord Length | uint | default 1 |
| 0 | 11 | Tiling Enable | bool |  |
| 0 | 16 | Packing | uint | 0=Bit Packed; 1=Byte Packed |
| 0 | 21:20 | 32bpp Byte Mask | uint |  |
| 0 | 28:22 | 2D Command Opcode | uint | default 49 |
| 0 | 31:29 | Command Type | uint | default 2 |
| 1 | 15:0 | Destination Pitch | int |  |
| 1 | 15:0 | Destination X1 Coordinate | int |  |
| 1 | 31:16 | Destination Y1 Coordinate | int |  |
| 2 | 15:0 | Destination X2 Coordinate | int |  |
| 2 | 31:16 | Destination Y2 Coordinate | int |  |

