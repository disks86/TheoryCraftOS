# Broadcom VideoCore IV (V3D 2.x): control list packets

Companion to [VideoCoreIV.md](VideoCoreIV.md). Generated from Mesa `src/broadcom/cle/vc4_packet.xml` (gen 2.1) and the packet
codes and sizes in Linux `drivers/gpu/drm/vc4/vc4_packet.h`. Every packet starts with a one-byte opcode; the field bit
positions below count from bit 0 of the first payload byte (the byte after the opcode), little-endian. "Length" includes the
opcode byte. "List" says which control list the XML assigns the packet to (binning = CT0, render = CT1, both = either).

Corrections made against the kernel validator and RCL generator are listed in [Notes](#notes) at the end.

## Summary

| Code | Hex | Packet (XML name) | Kernel name | Length | List |
|-----:|----:|-------------------|-------------|-------:|------|
| 0 | 0x00 | Halt | `VC4_PACKET_HALT` | 1 | both |
| 1 | 0x01 | NOP | `VC4_PACKET_NOP` | 1 | both |
| 4 | 0x04 | Flush | `VC4_PACKET_FLUSH` | 1 | binning |
| 5 | 0x05 | Flush All State | `VC4_PACKET_FLUSH_ALL` | 1 | binning |
| 6 | 0x06 | Start Tile Binning | `VC4_PACKET_START_TILE_BINNING` | 1 | binning |
| 7 | 0x07 | Increment Semaphore | `VC4_PACKET_INCREMENT_SEMAPHORE` | 1 | both |
| 8 | 0x08 | Wait on Semaphore | `VC4_PACKET_WAIT_ON_SEMAPHORE` | 1 | both |
| 16 | 0x10 | Branch | `VC4_PACKET_BRANCH` | 5 | both |
| 17 | 0x11 | Branch to sub-list | `VC4_PACKET_BRANCH_TO_SUB_LIST` | 5 | both |
| 18 | 0x12 | Return from sub-list |  | 1 (XML) | both |
| 24 | 0x18 | Store Multi-sample Resolved Tile Color Buffer | `VC4_PACKET_STORE_MS_TILE_BUFFER` | 1 | render |
| 25 | 0x19 | Store Multi-sample Resolved Tile Color Buffer and EOF | `VC4_PACKET_STORE_MS_TILE_BUFFER_AND_EOF` | 1 | render |
| 26 | 0x1a | Store Full Resolution Tile Buffer | `VC4_PACKET_STORE_FULL_RES_TILE_BUFFER` | 5 | render |
| 27 | 0x1b | Re-load Full Resolution Tile Buffer | `VC4_PACKET_LOAD_FULL_RES_TILE_BUFFER` | 5 | render |
| 28 | 0x1c | Store Tile Buffer General | `VC4_PACKET_STORE_TILE_BUFFER_GENERAL` | 7 | render |
| 29 | 0x1d | Load Tile Buffer General | `VC4_PACKET_LOAD_TILE_BUFFER_GENERAL` | 7 | render |
| 32 | 0x20 | Indexed Primitive List | `VC4_PACKET_GL_INDEXED_PRIMITIVE` | 14 | both |
| 33 | 0x21 | Vertex Array Primitives | `VC4_PACKET_GL_ARRAY_PRIMITIVE` | 10 | both |
| 48 | 0x30 | (not in XML) | `VC4_PACKET_COMPRESSED_PRIMITIVE` | 1 | ? |
| 49 | 0x31 | (not in XML) | `VC4_PACKET_CLIPPED_COMPRESSED_PRIMITIVE` | 1 | ? |
| 56 | 0x38 | Primitive List Format | `VC4_PACKET_PRIMITIVE_LIST_FORMAT` | 2 | render |
| 64 | 0x40 | GL Shader State | `VC4_PACKET_GL_SHADER_STATE` | 5 | both |
| 65 | 0x41 | (not in XML) | `VC4_PACKET_NV_SHADER_STATE` | 5 | ? |
| 66 | 0x42 | (not in XML) | `VC4_PACKET_VG_SHADER_STATE` | 5 | ? |
| 96 | 0x60 | Configuration Bits | `VC4_PACKET_CONFIGURATION_BITS` | 4 | both |
| 97 | 0x61 | Flat Shade Flags | `VC4_PACKET_FLAT_SHADE_FLAGS` | 5 | both |
| 98 | 0x62 | Point size | `VC4_PACKET_POINT_SIZE` | 5 | both |
| 99 | 0x63 | Line width | `VC4_PACKET_LINE_WIDTH` | 5 | both |
| 100 | 0x64 | RHT X boundary | `VC4_PACKET_RHT_X_BOUNDARY` | 3 | both |
| 101 | 0x65 | Depth Offset | `VC4_PACKET_DEPTH_OFFSET` | 5 | both |
| 102 | 0x66 | Clip Window | `VC4_PACKET_CLIP_WINDOW` | 9 | both |
| 103 | 0x67 | Viewport Offset | `VC4_PACKET_VIEWPORT_OFFSET` | 5 | both |
| 104 | 0x68 | Z min and max clipping planes | `VC4_PACKET_Z_CLIPPING` | 9 | both |
| 105 | 0x69 | Clipper XY Scaling | `VC4_PACKET_CLIPPER_XY_SCALING` | 9 | binning |
| 106 | 0x6a | Clipper Z Scale and Offset | `VC4_PACKET_CLIPPER_Z_SCALING` | 9 | binning |
| 112 | 0x70 | Tile Binning Mode Configuration | `VC4_PACKET_TILE_BINNING_MODE_CONFIG` | 16 | binning |
| 113 | 0x71 | Tile Rendering Mode Configuration | `VC4_PACKET_TILE_RENDERING_MODE_CONFIG` | 11 | render |
| 114 | 0x72 | Clear Colors | `VC4_PACKET_CLEAR_COLORS` | 14 | render |
| 115 | 0x73 | Tile Coordinates | `VC4_PACKET_TILE_COORDINATES` | 3 | render |
| 254 | 0xfe | Gem Relocations | `VC4_PACKET_GEM_HANDLES` | 9 | binning |

## Packet layouts

### 0 (0x00) Halt

No payload.

### 1 (0x01) NOP

No payload.

### 4 (0x04) Flush

No payload.

### 5 (0x05) Flush All State

No payload.

### 6 (0x06) Start Tile Binning

No payload.

### 7 (0x07) Increment Semaphore

No payload.

### 8 (0x08) Wait on Semaphore

No payload.

### 16 (0x10) Branch

| Bits | Payload bytes | Field | Type | Values |
|------|---------------|-------|------|--------|
| 31:0 | 0-3 | Address | address |  |

### 17 (0x11) Branch to sub-list

| Bits | Payload bytes | Field | Type | Values |
|------|---------------|-------|------|--------|
| 31:0 | 0-3 | Address | address |  |

### 18 (0x12) Return from sub-list

No payload.

### 24 (0x18) Store Multi-sample Resolved Tile Color Buffer

No payload.

### 25 (0x19) Store Multi-sample Resolved Tile Color Buffer and EOF

No payload.

### 26 (0x1a) Store Full Resolution Tile Buffer

| Bits | Payload bytes | Field | Type | Values |
|------|---------------|-------|------|--------|
| 31:4 | 0-3 | Address | address |  |
| 3 | 0 | Last Tile | bool |  |
| 2 | 0 | Disable Clear on Write | bool |  |
| 1 | 0 | Disable Z/Stencil Buffer write | bool |  |
| 0 | 0 | Disable Color Buffer write | bool |  |

### 27 (0x1b) Re-load Full Resolution Tile Buffer

| Bits | Payload bytes | Field | Type | Values |
|------|---------------|-------|------|--------|
| 31:4 | 0-3 | Address | address |  |
| 1 | 0 | Disable Z/Stencil Buffer read | bool |  |
| 0 | 0 | Disable Color Buffer read | bool |  |

### 28 (0x1c) Store Tile Buffer General

| Bits | Payload bytes | Field | Type | Values |
|------|---------------|-------|------|--------|
| 47:20 | 2-5 | Memory base address of frame/tile dump buffer | address |  |
| 19 | 2 | Last Tile of Frame | bool |  |
| 18 | 2 | Disable VG-Mask buffer dump | bool |  |
| 17 | 2 | Disable Z/Stencil buffer dump | bool |  |
| 16 | 2 | Disable Color buffer dump | bool |  |
| 15 | 1 | Disable VG-Mask buffer clear on store/dump | bool |  |
| 14 | 1 | Disable Z/Stencil buffer clear on store/dump | bool |  |
| 13 | 1 | Disable Color buffer clear on store/dump | bool |  |
| 9:8 | 1 | Pixel Color Format | uint | 0=rgba8888, 1=bgr565 dithered, 2=bgr565 no dither |
| 7:6 | 0 | Mode | uint | 0=Sample 0, 1=Decimate x4, 2=Decimate x16 |
| 5:4 | 0 | Format | uint | 0=Raster, 1=T, 2=LT |
| 2:0 | 0 | Buffer to Store | uint | 0=None, 1=Color, 2=Z/stencil, 3=Z, 4=VG-Mask |

### 29 (0x1d) Load Tile Buffer General

| Bits | Payload bytes | Field | Type | Values |
|------|---------------|-------|------|--------|
| 47:20 | 2-5 | Memory base address of frame/tile dump buffer | address |  |
| 18 | 2 | Disable VG-Mask buffer load | bool |  |
| 17 | 2 | Disable Z/Stencil buffer load | bool |  |
| 16 | 2 | Disable Color buffer load | bool |  |
| 9:8 | 1 | Pixel Color Format | uint | 0=rgba8888, 1=bgr565 dithered, 2=bgr565 no dither |
| 7:6 | 0 | Mode | uint | 0=Sample 0, 1=Decimate x4, 2=Decimate x16 |
| 5:4 | 0 | Format | uint | 0=Raster, 1=T, 2=LT |
| 2:0 | 0 | Buffer to Store | uint | 0=None, 1=Color, 2=Z/stencil, 3=Z, 4=VG-Mask |

### 32 (0x20) Indexed Primitive List

| Bits | Payload bytes | Field | Type | Values |
|------|---------------|-------|------|--------|
| 103:72 | 9-12 | Maximum Index | uint |  |
| 71:40 | 5-8 | Address of Indices List | uint |  |
| 39:8 | 1-4 | Length | uint |  |
| 7:4 | 0 | Index type | uint | 0=8-bit, 1=16-bit |
| 3:0 | 0 | Primitive mode | Primitive | 0=POINTS, 1=LINES, 2=LINE_LOOP, 3=LINE_STRIP, 4=TRIANGLES, 5=TRIANGLE_STRIP, 6=TRIANGLE_FAN |

### 33 (0x21) Vertex Array Primitives

| Bits | Payload bytes | Field | Type | Values |
|------|---------------|-------|------|--------|
| 71:40 | 5-8 | Index of First Vertex | uint |  |
| 39:8 | 1-4 | Length | uint |  |
| 3:0 | 0 | Primitive mode | Primitive | 0=POINTS, 1=LINES, 2=LINE_LOOP, 3=LINE_STRIP, 4=TRIANGLES, 5=TRIANGLE_STRIP, 6=TRIANGLE_FAN |

### 56 (0x38) Primitive List Format

| Bits | Payload bytes | Field | Type | Values |
|------|---------------|-------|------|--------|
| 7:4 | 0 | Data Type | uint | 1=16-bit index, 3=32-bit x/y |
| 3:0 | 0 | Primitive Type | uint | 0=Points List, 1=Lines List, 2=Triangles List, 3=RHY List |

### 64 (0x40) GL Shader State

| Bits | Payload bytes | Field | Type | Values |
|------|---------------|-------|------|--------|
| 3 | 0 | Extended shader record | bool |  |
| 27:0 | 0-3 | Address | uint |  |
| 2:0 | 0 | Number of attribute arrays | uint |  |

### 96 (0x60) Configuration Bits

| Bits | Payload bytes | Field | Type | Values |
|------|---------------|-------|------|--------|
| 17 | 2 | Early Z updates enable | bool |  |
| 16 | 2 | Early Z enable | bool |  |
| 15 | 1 | Z updates enable | bool |  |
| 14:12 | 1 | Depth-Test Function | Compare Function | 0=NEVER, 1=LESS, 2=EQUAL, 3=LEQUAL, 4=GREATER, 5=NOTEQUAL, 6=GEQUAL, 7=ALWAYS |
| 11 | 1 | Coverage Read Mode | uint |  |
| 8 | 1 | Coverage Pipe Select | bool |  |
| 7:6 | 0 | Rasteriser Oversample Mode | uint |  |
| 5 | 0 | Coverage Read Type | uint |  |
| 4 | 0 | Antialiased Points and Lines | bool |  |
| 3 | 0 | Enable Depth Offset | bool |  |
| 2 | 0 | Clockwise Primitives | bool |  |
| 1 | 0 | Enable Reverse Facing Primitive | bool |  |
| 0 | 0 | Enable Forward Facing Primitive | bool |  |

### 97 (0x61) Flat Shade Flags

| Bits | Payload bytes | Field | Type | Values |
|------|---------------|-------|------|--------|
| 31:0 | 0-3 | Flat-shading Flags | uint |  |

### 98 (0x62) Point size

| Bits | Payload bytes | Field | Type | Values |
|------|---------------|-------|------|--------|
| 31:0 | 0-3 | Point Size | float |  |

### 99 (0x63) Line width

| Bits | Payload bytes | Field | Type | Values |
|------|---------------|-------|------|--------|
| 31:0 | 0-3 | Line width | float |  |

### 100 (0x64) RHT X boundary

| Bits | Payload bytes | Field | Type | Values |
|------|---------------|-------|------|--------|
| 15:0 | 0-1 | RHT primitive X boundary | int |  |

### 101 (0x65) Depth Offset

| Bits | Payload bytes | Field | Type | Values |
|------|---------------|-------|------|--------|
| 31:16 | 2-3 | Depth Offset Units | uint |  |
| 15:0 | 0-1 | Depth Offset Factor | uint |  |

### 102 (0x66) Clip Window

| Bits | Payload bytes | Field | Type | Values |
|------|---------------|-------|------|--------|
| 63:48 | 6-7 | Clip Window Height in pixels | uint |  |
| 47:32 | 4-5 | Clip Window Width in pixels | uint |  |
| 31:16 | 2-3 | Clip Window Bottom Pixel Coordinate | uint |  |
| 15:0 | 0-1 | Clip Window Left Pixel Coordinate | uint |  |

### 103 (0x67) Viewport Offset

| Bits | Payload bytes | Field | Type | Values |
|------|---------------|-------|------|--------|
| 31:16 | 2-3 | Viewport Centre Y-coordinate | s12.4 |  |
| 15:0 | 0-1 | Viewport Centre X-coordinate | s12.4 |  |

### 104 (0x68) Z min and max clipping planes

| Bits | Payload bytes | Field | Type | Values |
|------|---------------|-------|------|--------|
| 63:32 | 4-7 | Maximum Zw | float |  |
| 31:0 | 0-3 | Minimum Zw | float |  |

### 105 (0x69) Clipper XY Scaling

| Bits | Payload bytes | Field | Type | Values |
|------|---------------|-------|------|--------|
| 63:32 | 4-7 | Viewport Half-Height in 1/16th of pixel | float |  |
| 31:0 | 0-3 | Viewport Half-Width in 1/16th of pixel | float |  |

### 106 (0x6a) Clipper Z Scale and Offset

| Bits | Payload bytes | Field | Type | Values |
|------|---------------|-------|------|--------|
| 63:32 | 4-7 | Viewport Z Offset (Zc to Zs) | float |  |
| 31:0 | 0-3 | Viewport Z Scale (Zc to Zs) | float |  |

### 112 (0x70) Tile Binning Mode Configuration

| Bits | Payload bytes | Field | Type | Values |
|------|---------------|-------|------|--------|
| 119 | 14 | Double-buffer in non-ms mode | bool |  |
| 118:117 | 14 | Tile Allocation Block Size | uint | 0=block size 32, 1=block size 64, 2=block size 128, 3=block size 256 |
| 116:115 | 14 | Tile Allocation Initial Block Size | uint | 0=block size 32, 1=block size 64, 2=block size 128, 3=block size 256 |
| 114 | 14 | Auto-initialise Tile State Data Array | bool |  |
| 113 | 14 | Tile Buffer 64-bit Color Depth | bool |  |
| 112 | 14 | Multisample Mode (4x) | bool |  |
| 111:104 | 13 | Height (in tiles) | uint |  |
| 103:96 | 12 | Width (in tiles) | uint |  |
| 95:64 | 8-11 | Tile State Data Array Address | uint |  |
| 63:32 | 4-7 | Tile Allocation memory size | uint |  |
| 31:0 | 0-3 | Tile Allocation memory address | uint |  |

### 113 (0x71) Tile Rendering Mode Configuration

| Bits | Payload bytes | Field | Type | Values |
|------|---------------|-------|------|--------|
| 76 | 9 | Double-buffer in non-ms mode | bool |  |
| 75 | 9 | Early-Z/Early-Cov disable | bool |  |
| 74 | 9 | Early-Z Update Direction GT/GE | bool |  |
| 73 | 9 | Select Coverage Mode | bool |  |
| 72 | 9 | Enable VG Mask Buffer | bool |  |
| 71:70 | 8 | Memory Format | uint | 0=Raster, 1=T, 2=LT |
| 69:68 | 8 | Decimate Mode | uint |  |
| 67:66 | 8 | Non-HDR Frame Buffer Color Format | uint | 0=rendering config bgr565 dithered, 1=rendering config rgba8888, 2=rendering config bgr565 no dither |
| 65 | 8 | Tile Buffer 64-bit Color Depth | bool |  |
| 64 | 8 | Multisample Mode (4x) | bool |  |
| 63:48 | 6-7 | Height (pixels) | uint |  |
| 47:32 | 4-5 | Width (pixels) | uint |  |
| 31:0 | 0-3 | Memory Address | address |  |

### 114 (0x72) Clear Colors

| Bits | Payload bytes | Field | Type | Values |
|------|---------------|-------|------|--------|
| 103:96 | 12 | Clear Stencil | uint |  |
| 95:88 | 11 | Clear VG Mask | uint |  |
| 87:64 | 8-10 | Clear ZS | uint |  |
| 63:0 | 0-7 | Clear Color | uint |  |

### 115 (0x73) Tile Coordinates

| Bits | Payload bytes | Field | Type | Values |
|------|---------------|-------|------|--------|
| 15:8 | 1 | Tile Row Number | uint |  |
| 7:0 | 0 | Tile Column Number | uint |  |

### 254 (0xfe) Gem Relocations

| Bits | Payload bytes | Field | Type | Values |
|------|---------------|-------|------|--------|
| 63:32 | 4-7 | buffer 1 | uint |  |
| 31:0 | 0-3 | buffer 0 | uint |  |

## Structures (shader record and attribute record)

### Shader Record

| Byte offset | Bits within record | Field | Type |
|------------:|--------------------|-------|------|
| 0 | 0 | Fragment Shader is single threaded | bool |
| 0 | 1 | Point Size included in shaded vertex data | bool |
| 0 | 2 | Enable Clipping | bool |
| 2 | 31:16 | Fragment Shader Number of Uniforms (not used currently) | uint |
| 3 | 31:24 | Fragment Shader Number of Varyings | uint |
| 4 | 63:32 | Fragment Shader Code Address | address |
| 8 | 95:64 | Fragment Shader Uniforms Address | uint |
| 12 | 111:96 | Vertex Shader Number of Uniforms (not used currently) | uint |
| 14 | 119:112 | Vertex Shader Attribute Array select bits | uint |
| 15 | 127:120 | Vertex Shader Total Attributes Size | uint |
| 16 | 159:128 | Vertex Shader Code Address | address |
| 20 | 191:160 | Vertex Shader Uniforms Address (the XML says byte 16; the kernel uses byte 20, see note 2) | uint |
| 24 | 207:192 | Coordinate Shader Number of Uniforms (not used currently) | uint |
| 26 | 215:208 | Coordinate Shader Attribute Array select bits | uint |
| 27 | 223:216 | Coordinate Shader Total Attributes Size | uint |
| 28 | 255:224 | Coordinate Shader Code Address | address |
| 32 | 287:256 | Coordinate Shader Uniforms Address | uint |

### Attribute Record

| Byte offset | Bits within record | Field | Type |
|------------:|--------------------|-------|------|
| 0 | 31:0 | Address | address |
| 4 | 39:32 | Number of Bytes minus 1 | uint |
| 5 | 47:40 | Stride | uint |
| 6 | 55:48 | Vertex Shader VPM offset | uint |
| 7 | 63:56 | Coordinate Shader VPM offset | uint |

## Enum: Compare Function

| Value | Name |
|------:|------|
| 0 | NEVER |
| 1 | LESS |
| 2 | EQUAL |
| 3 | LEQUAL |
| 4 | GREATER |
| 5 | NOTEQUAL |
| 6 | GEQUAL |
| 7 | ALWAYS |

## Enum: Primitive

| Value | Name |
|------:|------|
| 0 | POINTS |
| 1 | LINES |
| 2 | LINE_LOOP |
| 3 | LINE_STRIP |
| 4 | TRIANGLES |
| 5 | TRIANGLE_STRIP |
| 6 | TRIANGLE_FAN |

## Notes

Corrections and additions to the XML, taken from the kernel (`vc4_packet.h`, `vc4_validate.c`, `vc4_render_cl.c`) and Mesa
(`vc4_draw.c`, `vc4_emit.c`, `vc4_job.c`, `vc4_state.c`). Where the two sources disagree the kernel, which drives real hardware, is
taken as correct.

1. **GL Shader State (64).** The 32-bit payload is the bus address of a 16-byte-aligned shader record with its low four bits reused:
   bits 31:4 address bits 31:4, bit 3 = extended shader record, bits 2:0 = number of attribute arrays (0 means 8). The XML's
   28-bit "Address" field at bit 0 overlaps the flag bits; read it as "the whole word". The Linux uAPI has user space put only the
   low four bits in the packet; the kernel adds the address of the validated record.
2. **Shader record.** Record base size is 36 bytes, followed by one 8-byte attribute record per attribute array (36 + 8n bytes). In
   the extended form (bit 3 of the GL Shader State word) the record is 100 + 4n bytes: the eight attribute-record slots occupy bytes
   36..99 and a 32-bit word per attribute at byte 100 + 4i supplies the stride; the kernel takes stride bits 31:8 from that word and
   bits 7:0 from the attribute record. Records must start on 16-byte boundaries.
   - The XML places "Vertex Shader Uniforms Address" at byte 16, the same byte as the code address. The kernel reads and writes the
     shader code addresses at bytes 4, 16, 28 and the matching uniforms addresses at bytes 8, 20, 32: the VS uniforms address is at
     byte **20**.
   - The XML gives "Fragment Shader Number of Uniforms" 16 bits at byte 2, overlapping "Number of Varyings" at byte 3. Treat it as
     8 bits at byte 2 (unverified); no driver uses it.
   - Flag bits 0..3 (16-bit field at bytes 0-1): bit 0 fragment shader single-threaded, bit 1 point size included in shaded vertex
     data, bit 2 enable clipping, bit 3 shaded clip coordinates (NV shader state only, per `vc4_packet.h`).
3. **Configuration Bits (96).** Three payload bytes. Byte 1 bits 2:1 (payload bits 10:9) are the coverage update mode, missing
   from the XML: 0 = non-zero, 1 = odd, 2 = OR, 3 = zero. Payload bit 11 is "coverage read leave" in the kernel naming. Rasteriser
   oversample (bits 7:6): 0 = none, 1 = 4x, 2 = 16x. The depth function uses the Compare Function enum.
4. **Store Tile Buffer General (28) / Load Tile Buffer General (29).** The 32-bit word at payload bytes 2-5 holds the 16-byte-aligned
   address in bits 31:4 and flags in bits 3:0: bit 3 last tile of frame (EOF, store only), bit 2 disable VG-mask, bit 1 disable
   Z/stencil, bit 0 disable colour (full-dump disables). Payload bit 12 (store only) is "disable double-buffer swap" in the kernel
   (`VC4_STORE_TILE_BUFFER_DISABLE_SWAP`), not in the XML. Buffer value 5 = "full" exists in the kernel header but is rejected by the
   kernel for user surfaces.
5. **Full-resolution load/store (26, 27).** The address is 16-byte aligned; these packets ignore Tile Coordinates and write exactly
   at the address given, one 16 KiB (64 x 64 x 4 byte) tile buffer image per tile; bit 3 (store) is last tile / EOF, bit 2 disables
   the clear that a store normally performs.
6. **Clear Colors (114).** "Clear Color" is two 32-bit words. For 32-bit colour both words carry the same packed pixel (Mesa writes
   the same value twice); the second word is the upper half of a 64-bit colour (unverified). Z is 24-bit unsigned normalised.
7. **Tile Rendering Mode Configuration (113).** Decimate mode (bits 69:68): 0 = 1x, 1 = 4x, 2 = 16x. Memory format uses the
   Raster/T/LT codes. Width/height in pixels; the address is the colour buffer stored by packets 24 and 25.
8. **Depth Offset (101).** Both fields are the top 16 bits of an IEEE-754 single (1 sign, 8 exponent, 7 mantissa). Mesa stores
   units as `2 * offset_units`.
9. **Indexed Primitive List (32).** "Address of Indices List" is a bus address. "Maximum Index" bounds the vertex fetch. Index type
   0 = 8-bit, 1 = 16-bit (no 32-bit indices).
10. **Return from sub-list (18).** Not emitted by drivers; the binner's Flush caps each tile list with it so that a render list's
    Branch to sub-list (17) comes back.
11. **Compressed primitives (48, 49) and NV/VG shader state (65, 66).** Defined in `vc4_packet.h` only. 48/49 are written by the binner
    into tile lists; their encoding is not in the sources. 65/66 are not accepted by the Linux validator.
12. **Gem Relocations (254).** A software packet of the Linux uAPI. It never reaches the hardware: the kernel consumes it and drops it
    from the validated list. Payload: two 32-bit indices into the job's BO handle array; index 0 names the index buffer used by the
    next Indexed Primitive List.
13. **Primitive List Format (56).** The XML marks it as a render-list packet, but it is used in the binning list: the kernel's BCL
    whitelist accepts it and Mesa emits it right after Start Tile Binning (16-bit index, triangles list) to reset the current
    compressed-primitive format, which the draw packets change. The binner copies it into the tile lists.
14. **Flush All State (5).** Like Flush, it caps every tile list with Return from sub-list (Mesa notes this as the reason it cannot
    be used mid-pass); it also writes all current state into every tile list.
