# Arm Mali Midgard: descriptor and enum tables

Companion to [MaliMidgard.md](MaliMidgard.md). Every structure the job manager, tiler, fragment and shader cores
read from memory on Midgard v4 (T600, T620, T720) and v5 (T760, T820, T830, T860, T880), with each field located by
32-bit word and bit inside the structure. Generated from the reference descriptor database (Sources in the main
document); where v4 and v5 differ, both layouts are listed.

## Conventions

- All descriptors are little-endian. "Word:bits" counts 32-bit words from the start of the structure; `3:[15:0]` is
  bits 15..0 of word 3 (bytes 12-13). A field that spans words is written `first-word:bit .. last-word:bit`.
- "Bytes" is the byte range the field occupies inside the structure.
- Several fields may overlay the same bits: they are alternative views (for example a 64-bit pointer whose low bits
  carry a type tag, or a float/uint union). Write only one of them.
- Types: `uint`/`int` (two's complement), `bool` (1 bit), `float` (IEEE binary32), `address` (raw 64-bit GPU virtual
  address, or the stated slice of one), `hex` (opaque bit pattern), `uint/float` (32-bit value interpreted by format).
- `padded` (8 bits): a value of the form (2*odd + 1) << shift, stored as shift in bits [4:0] and odd in bits [7:5].
- `ulod`/`slod`: unsigned/signed fixed point with 8 fractional bits (stored = round(value * 256)).
- `Pixel Format` (22 bits): bits [11:0] are four 3-bit channel selectors (R, G, B, A order; values from the Channel
  enum), bits [19:12] are the Format enum, bit 20 selects sRGB, bit 21 is not described by any source (write 0; MaliMidgard.md section 19).
- Modifiers: "stored = value - 1" means program N-1 to get N; "stored = value >> n" means the low n bits of the value
  must be zero and are dropped; "stored = log2(value)" requires a power of two.
- A field whose type names another structure embeds that structure at the given position.
- An "aggregate" is a set of structures at fixed byte offsets inside one descriptor; its size is in bytes.

## Enums

### Attribute Type (v4 and v5)

| Value | Name |
|---|---|
| 1 | 1D |
| 2 | 1D POT Divisor |
| 3 | 1D Modulus |
| 4 | 1D NPOT Divisor |
| 5 | 3D Linear |
| 6 | 3D Interleaved |
| 7 | 1D Primitive Index Buffer |
| 10 | 1D POT Divisor Write Reduction |
| 11 | 1D Modulus Write Reduction |
| 12 | 1D NPOT Divisor Write Reduction |
| 32 | Continuation |

### Attribute Special (v4 and v5)

| Value | Name |
|---|---|
| 33 | Point Coord Min Y |
| 34 | Vertex ID |
| 36 | Instance ID |
| 37 | Frag Coord |
| 38 | Front Facing |
| 97 | Point Coord Max Y |

### Channel (v4 and v5)

| Value | Name |
|---|---|
| 0 | R |
| 1 | G |
| 2 | B |
| 3 | A |
| 4 | 0 |
| 5 | 1 |

### Depth Source (v4 and v5)

| Value | Name |
|---|---|
| 0 | Minimum |
| 1 | Maximum |
| 2 | Fixed function |
| 3 | Shader |

### Job Type (v4 and v5)

| Value | Name |
|---|---|
| 0 | Not started |
| 1 | Null |
| 2 | Write value |
| 3 | Cache flush |
| 4 | Compute |
| 5 | Vertex |
| 6 | Geometry |
| 7 | Tiler |
| 8 | Fused |
| 9 | Fragment |

### Draw Mode (v4 and v5)

| Value | Name |
|---|---|
| 1 | Points |
| 2 | Lines |
| 3 | Lines with adjacency |
| 4 | Line strip |
| 5 | Line strip with adjacency |
| 6 | Line loop |
| 8 | Triangles |
| 9 | Triangles with adjacency |
| 10 | Triangle strip |
| 11 | Triangle strip with adjacency |
| 12 | Triangle fan |
| 13 | Polygon |
| 14 | Quads |
| 15 | Quad strip |
| 16 | Parallelogram |

### Exception Access (v4 and v5)

| Value | Name |
|---|---|
| 0 | None |
| 2 | Execute |
| 1 | Read |
| 3 | Write |

### Func (v4 and v5)

| Value | Name |
|---|---|
| 0 | Never |
| 1 | Less |
| 2 | Equal |
| 3 | Lequal |
| 4 | Greater |
| 5 | Not Equal |
| 6 | Gequal |
| 7 | Always |

### Format (v4)

| Value | Name |
|---|---|
| 1 | ETC2 RGB8 |
| 2 | ETC2 R11 UNORM |
| 3 | ETC2 RGBA8 |
| 4 | ETC2 RG11 UNORM |
| 6 | NXR |
| 7 | BC1 UNORM |
| 8 | BC2 UNORM |
| 9 | BC3 UNORM |
| 10 | BC4 UNORM |
| 11 | BC4 SNORM |
| 12 | BC5 UNORM |
| 13 | BC5 SNORM |
| 14 | BC6H UF16 |
| 15 | BC6H SF16 |
| 16 | BC7 UNORM |
| 17 | ETC2 R11 SNORM |
| 18 | ETC2 RG11 SNORM |
| 19 | ETC2 RGB8A1 |
| 64 | RGB565 |
| 65 | RGB5 A1 UNORM |
| 66 | A1 BGR5 UNORM |
| 67 | RGB10 A2 UNORM |
| 68 | A2 BGR10 UNORM |
| 69 | RGB10 A2 SNORM |
| 70 | A2 BGR10 SNORM |
| 71 | RGB10 A2UI |
| 72 | A2 BGR10UI |
| 73 | RGB10 A2I |
| 74 | A2 BGR10I |
| 75 | RGB332 UNORM |
| 76 | BGR233 UNORM |
| 77 | Z24X8 UNORM |
| 78 | X8Z24 |
| 79 | X32 S8X24 |
| 80 | X24S8 X32 |
| 81 | R32 FIXED |
| 82 | RG32 FIXED |
| 83 | RGB32 FIXED |
| 84 | RGBA32 FIXED |
| 85 | Tilebuffer Native |
| 89 | R11F G11F B10F |
| 90 | B10F G11F R11F |
| 91 | R9F G9F B9F E5F |
| 92 | E5F B9F G9F R9F |
| 93 | Snap 2 |
| 94 | Snap 4 |
| 95 | Constant |
| 96 | R1 SNORM |
| 97 | R2 SNORM |
| 98 | R4 SNORM |
| 99 | R8 SNORM |
| 100 | R16 SNORM |
| 101 | R32 SNORM |
| 102 | R64 SNORM |
| 104 | RG1 SNORM |
| 105 | RG2 SNORM |
| 106 | RG4 SNORM |
| 107 | RG8 SNORM |
| 108 | RG16 SNORM |
| 109 | RG32 SNORM |
| 110 | RG64 SNORM |
| 112 | RGB1 SNORM |
| 113 | RGB2 SNORM |
| 114 | RGB4 SNORM |
| 115 | RGB8 SNORM |
| 116 | RGB16 SNORM |
| 117 | RGB32 SNORM |
| 118 | RGB64 SNORM |
| 120 | RGBA1 SNORM |
| 121 | RGBA2 SNORM |
| 122 | RGBA4 SNORM |
| 123 | RGBA8 SNORM |
| 124 | RGBA16 SNORM |
| 125 | RGBA32 SNORM |
| 126 | RGBA64 SNORM |
| 128 | R1UI |
| 129 | R2UI |
| 130 | R4UI |
| 131 | R8UI |
| 132 | R16UI |
| 133 | R32UI |
| 134 | R64UI |
| 135 | R64F |
| 136 | RG1UI |
| 137 | RG2UI |
| 138 | RG4UI |
| 139 | RG8UI |
| 140 | RG16UI |
| 141 | RG32UI |
| 142 | RG64UI |
| 143 | RG64F |
| 144 | RGB1UI |
| 145 | RGB2UI |
| 146 | RGB4UI |
| 147 | RGB8UI |
| 148 | RGB16UI |
| 149 | RGB32UI |
| 150 | RGB64UI |
| 151 | RGB64F |
| 152 | RGBA1UI |
| 153 | RGBA2UI |
| 154 | RGBA4UI |
| 155 | RGBA8UI |
| 156 | RGBA16UI |
| 157 | RGBA32UI |
| 158 | RGBA64UI |
| 159 | RGBA64F |
| 160 | R1 UNORM |
| 161 | R2 UNORM |
| 162 | R4 UNORM |
| 163 | R8 UNORM |
| 164 | R16 UNORM |
| 165 | R32 UNORM |
| 166 | R64 UNORM |
| 167 | R32F |
| 168 | RG1 UNORM |
| 169 | RG2 UNORM |
| 170 | RG4 UNORM |
| 171 | RG8 UNORM |
| 172 | RG16 UNORM |
| 173 | RG32 UNORM |
| 174 | RG64 UNORM |
| 175 | RG32F |
| 176 | RGB1 UNORM |
| 177 | RGB2 UNORM |
| 178 | RGB4 UNORM |
| 179 | RGB8 UNORM |
| 180 | RGB16 UNORM |
| 181 | RGB32 UNORM |
| 182 | RGB64 UNORM |
| 183 | RGB32F |
| 184 | RGBA1 UNORM |
| 185 | RGBA2 UNORM |
| 186 | RGBA4 UNORM |
| 187 | RGBA8 UNORM |
| 188 | RGBA16 UNORM |
| 189 | RGBA32 UNORM |
| 190 | RGBA64 UNORM |
| 191 | RGBA32F |
| 192 | R1I |
| 193 | R2I |
| 194 | R4I |
| 195 | R8I |
| 196 | R16I |
| 197 | R32I |
| 198 | R64I |
| 199 | R16F |
| 200 | RG1I |
| 201 | RG2I |
| 202 | RG4I |
| 203 | RG8I |
| 204 | RG16I |
| 205 | RG32I |
| 206 | RG64I |
| 207 | RG16F |
| 208 | RGB1I |
| 209 | RGB2I |
| 210 | RGB4I |
| 211 | RGB8I |
| 212 | RGB16I |
| 213 | RGB32I |
| 214 | RGB64I |
| 215 | RGB16F |
| 216 | RGBA1I |
| 217 | RGBA2I |
| 218 | RGBA4I |
| 219 | RGBA8I |
| 220 | RGBA16I |
| 221 | RGBA32I |
| 222 | RGBA64I |
| 223 | RGBA16F |

### Format (v5)

| Value | Name |
|---|---|
| 1 | ETC2 RGB8 |
| 2 | ETC2 R11 UNORM |
| 3 | ETC2 RGBA8 |
| 4 | ETC2 RG11 UNORM |
| 6 | NXR |
| 7 | BC1 UNORM |
| 8 | BC2 UNORM |
| 9 | BC3 UNORM |
| 10 | BC4 UNORM |
| 11 | BC4 SNORM |
| 12 | BC5 UNORM |
| 13 | BC5 SNORM |
| 14 | BC6H UF16 |
| 15 | BC6H SF16 |
| 16 | BC7 UNORM |
| 17 | ETC2 R11 SNORM |
| 18 | ETC2 RG11 SNORM |
| 19 | ETC2 RGB8A1 |
| 20 | ASTC 3D LDR |
| 21 | ASTC 3D HDR |
| 22 | ASTC 2D LDR |
| 23 | ASTC 2D HDR |
| 64 | RGB565 |
| 65 | RGB5 A1 UNORM |
| 66 | A1 BGR5 UNORM |
| 67 | RGB10 A2 UNORM |
| 68 | A2 BGR10 UNORM |
| 69 | RGB10 A2 SNORM |
| 70 | A2 BGR10 SNORM |
| 71 | RGB10 A2UI |
| 72 | A2 BGR10UI |
| 73 | RGB10 A2I |
| 74 | A2 BGR10I |
| 75 | RGB332 UNORM |
| 76 | BGR233 UNORM |
| 77 | Z24X8 UNORM |
| 78 | X8Z24 |
| 79 | X32 S8X24 |
| 80 | X24S8 X32 |
| 81 | R32 FIXED |
| 82 | RG32 FIXED |
| 83 | RGB32 FIXED |
| 84 | RGBA32 FIXED |
| 85 | Tilebuffer Native |
| 89 | R11F G11F B10F |
| 90 | B10F G11F R11F |
| 91 | R9F G9F B9F E5F |
| 92 | E5F B9F G9F R9F |
| 93 | Snap 2 |
| 94 | Snap 4 |
| 95 | Constant |
| 96 | R1 SNORM |
| 97 | R2 SNORM |
| 98 | R4 SNORM |
| 99 | R8 SNORM |
| 100 | R16 SNORM |
| 101 | R32 SNORM |
| 102 | R64 SNORM |
| 104 | RG1 SNORM |
| 105 | RG2 SNORM |
| 106 | RG4 SNORM |
| 107 | RG8 SNORM |
| 108 | RG16 SNORM |
| 109 | RG32 SNORM |
| 110 | RG64 SNORM |
| 112 | RGB1 SNORM |
| 113 | RGB2 SNORM |
| 114 | RGB4 SNORM |
| 115 | RGB8 SNORM |
| 116 | RGB16 SNORM |
| 117 | RGB32 SNORM |
| 118 | RGB64 SNORM |
| 120 | RGBA1 SNORM |
| 121 | RGBA2 SNORM |
| 122 | RGBA4 SNORM |
| 123 | RGBA8 SNORM |
| 124 | RGBA16 SNORM |
| 125 | RGBA32 SNORM |
| 126 | RGBA64 SNORM |
| 128 | R1UI |
| 129 | R2UI |
| 130 | R4UI |
| 131 | R8UI |
| 132 | R16UI |
| 133 | R32UI |
| 134 | R64UI |
| 135 | R64F |
| 136 | RG1UI |
| 137 | RG2UI |
| 138 | RG4UI |
| 139 | RG8UI |
| 140 | RG16UI |
| 141 | RG32UI |
| 142 | RG64UI |
| 143 | RG64F |
| 144 | RGB1UI |
| 145 | RGB2UI |
| 146 | RGB4UI |
| 147 | RGB8UI |
| 148 | RGB16UI |
| 149 | RGB32UI |
| 150 | RGB64UI |
| 151 | RGB64F |
| 152 | RGBA1UI |
| 153 | RGBA2UI |
| 154 | RGBA4UI |
| 155 | RGBA8UI |
| 156 | RGBA16UI |
| 157 | RGBA32UI |
| 158 | RGBA64UI |
| 159 | RGBA64F |
| 160 | R1 UNORM |
| 161 | R2 UNORM |
| 162 | R4 UNORM |
| 163 | R8 UNORM |
| 164 | R16 UNORM |
| 165 | R32 UNORM |
| 166 | R64 UNORM |
| 167 | R32F |
| 168 | RG1 UNORM |
| 169 | RG2 UNORM |
| 170 | RG4 UNORM |
| 171 | RG8 UNORM |
| 172 | RG16 UNORM |
| 173 | RG32 UNORM |
| 174 | RG64 UNORM |
| 175 | RG32F |
| 176 | RGB1 UNORM |
| 177 | RGB2 UNORM |
| 178 | RGB4 UNORM |
| 179 | RGB8 UNORM |
| 180 | RGB16 UNORM |
| 181 | RGB32 UNORM |
| 182 | RGB64 UNORM |
| 183 | RGB32F |
| 184 | RGBA1 UNORM |
| 185 | RGBA2 UNORM |
| 186 | RGBA4 UNORM |
| 187 | RGBA8 UNORM |
| 188 | RGBA16 UNORM |
| 189 | RGBA32 UNORM |
| 190 | RGBA64 UNORM |
| 191 | RGBA32F |
| 192 | R1I |
| 193 | R2I |
| 194 | R4I |
| 195 | R8I |
| 196 | R16I |
| 197 | R32I |
| 198 | R64I |
| 199 | R16F |
| 200 | RG1I |
| 201 | RG2I |
| 202 | RG4I |
| 203 | RG8I |
| 204 | RG16I |
| 205 | RG32I |
| 206 | RG64I |
| 207 | RG16F |
| 208 | RGB1I |
| 209 | RGB2I |
| 210 | RGB4I |
| 211 | RGB8I |
| 212 | RGB16I |
| 213 | RGB32I |
| 214 | RGB64I |
| 215 | RGB16F |
| 216 | RGBA1I |
| 217 | RGBA2I |
| 218 | RGBA4I |
| 219 | RGBA8I |
| 220 | RGBA16I |
| 221 | RGBA32I |
| 222 | RGBA64I |
| 223 | RGBA16F |

### YUV Swizzle (v4 and v5)

| Value | Name |
|---|---|
| 0 | YUVA |
| 1 | YVUA |
| 2 | UYVA |
| 3 | UVYA |
| 4 | VUYA |
| 5 | VYUA |
| 6 | Y00A |
| 7 | YXXA |

### YUV Conversion Mode (v4 and v5)

| Value | Name |
|---|---|
| 0 | No Conversion |
| 3 | BT 601 |
| 4 | BT 709 |
| 6 | BT 2020 |

### YUV Cr Siting (v4 and v5)

| Value | Name |
|---|---|
| 0 | Co-Sited |
| 1 | Center Y |
| 2 | Center X |
| 3 | Center |
| 4 | One Quarter |
| 5 | Three Quarters |
| 7 | Replicated |

### Block Format (v4)

| Value | Name |
|---|---|
| 0 | Tiled U-Interleaved |
| 1 | Tiled Linear |
| 2 | Linear |

### Block Format (v5)

| Value | Name |
|---|---|
| 0 | Tiled U-Interleaved |
| 1 | Tiled Linear |
| 2 | Linear |
| 3 | AFBC |

### Mipmap Mode (v4 and v5)

| Value | Name |
|---|---|
| 0 | Nearest |
| 2 | Performance Trilinear |
| 3 | Trilinear |

### MSAA (v4 and v5)

| Value | Name |
|---|---|
| 0 | Single |
| 1 | Average |
| 2 | Multiple |
| 3 | Layered |

### Index Type (v4 and v5)

| Value | Name |
|---|---|
| 0 | None |
| 1 | UINT8 |
| 2 | UINT16 |
| 3 | UINT32 |

### Occlusion Mode (v4 and v5)

| Value | Name |
|---|---|
| 0 | Disabled |
| 1 | Predicate |
| 3 | Counter |

### Stencil Op (v4 and v5)

| Value | Name |
|---|---|
| 0 | Keep |
| 1 | Replace |
| 2 | Zero |
| 3 | Invert |
| 4 | Incr Wrap |
| 5 | Decr Wrap |
| 6 | Incr Sat |
| 7 | Decr Sat |

### Texture Dimension (v4 and v5)

| Value | Name |
|---|---|
| 0 | Cube |
| 1 | 1D |
| 2 | 2D |
| 3 | 3D |

### Texture Layout (v4 and v5)

| Value | Name |
|---|---|
| 1 | Tiled |
| 2 | Linear |
| 12 | AFBC |

### AFBC Surface Flag (v4 and v5)

| Value | Name |
|---|---|
| 1 | YTR |

### Wrap Mode (v4 and v5)

| Value | Name |
|---|---|
| 8 | Repeat |
| 9 | Clamp to Edge |
| 10 | Clamp |
| 11 | Clamp to Border |
| 12 | Mirrored Repeat |
| 13 | Mirrored Clamp to Edge |
| 14 | Mirrored Clamp |
| 15 | Mirrored Clamp to Border |

### Blend Operand A (v4 and v5)

| Value | Name |
|---|---|
| 1 | Zero |
| 2 | Src |
| 3 | Dest |

### Blend Operand B (v4 and v5)

| Value | Name |
|---|---|
| 0 | Src Minus Dest |
| 1 | Src Plus Dest |
| 2 | Src |
| 3 | Dest |

### Blend Operand C (v4 and v5)

| Value | Name |
|---|---|
| 1 | Zero |
| 2 | Src |
| 3 | Dest |
| 4 | Src x 2 |
| 5 | Src Alpha |
| 6 | Dest Alpha |
| 7 | Constant |

### Point Size Array Format (v4 and v5)

| Value | Name |
|---|---|
| 0 | None |
| 2 | FP16 |
| 3 | FP32 |

### Primitive Restart (v4 and v5)

| Value | Name |
|---|---|
| 0 | None |
| 2 | Implicit |
| 3 | Explicit |

### Surface Type (v4 and v5)

| Value | Name |
|---|---|
| 0 | 32 |
| 1 | 64 |
| 2 | 32 With Row Stride |
| 3 | 64 With Strides |

### FP Mode (v4 and v5)

| Value | Name |
|---|---|
| 0 | GL Inf/NaN Allowed |
| 1 | GL Inf/NaN Suppressed |
| 2 | CL |
| 3 | D3D11 |

### Color Buffer Internal Format (v4 and v5)

| Value | Name |
|---|---|
| 0 | Raw Value |
| 1 | R8G8B8A8 |
| 2 | R10G10B10A2 |
| 3 | R8G8B8A2 |
| 4 | R4G4B4A4 |
| 5 | R5G6B5A0 |
| 6 | R5G5B5A1 |
| 32 | RAW8 |
| 33 | RAW16 |
| 34 | RAW32 |
| 35 | RAW64 |
| 36 | RAW128 |

### Color Format (v4)

| Value | Name |
|---|---|
| 0 | 4_32B_CHANNELS |
| 1 | 3_32B_CHANNELS |
| 2 | 2_32B_CHANNELS |
| 3 | 1_32B_CHANNEL |
| 4 | 4_16B_CHANNELS |
| 5 | 3_16B_CHANNELS |
| 6 | 2_16B_CHANNELS |
| 7 | 1_16B_CHANNEL |
| 16 | R8 |
| 17 | R8G8 |
| 18 | R8G8B8 |
| 19 | R8G8B8A8 |
| 20 | R4G4B4A4 |
| 21 | R5G6B5 |
| 22 | R8G8B8_FROM_R8G8B8A2 |
| 24 | R10G10B10A2 |
| 25 | A2B10G10R10 |
| 28 | R5G5B5A1 |
| 29 | A1B5G5R5 |

### Color Format (v5)

| Value | Name |
|---|---|
| 0 | RAW8 |
| 1 | RAW16 |
| 2 | RAW24 |
| 3 | RAW32 |
| 4 | RAW48 |
| 5 | RAW64 |
| 6 | RAW96 |
| 7 | RAW128 |
| 8 | RAW192 |
| 9 | RAW256 |
| 10 | RAW384 |
| 11 | RAW512 |
| 12 | RAW768 |
| 13 | RAW1024 |
| 14 | RAW1536 |
| 15 | RAW2048 |
| 16 | R8 |
| 17 | R8G8 |
| 18 | R8G8B8 |
| 19 | R8G8B8A8 |
| 20 | R4G4B4A4 |
| 21 | R5G6B5 |
| 22 | R8G8B8_FROM_R8G8B8A2 |
| 24 | R10G10B10A2 |
| 25 | A2B10G10R10 |
| 28 | R5G5B5A1 |
| 29 | A1B5G5R5 |
| 31 | NATIVE |

### Downsampling Accumulation Mode (v4 and v5)

| Value | Name |
|---|---|
| 0 | Unsigned normalized integer |
| 1 | Signed normalized integer |

### Sample Layout (v4 and v5)

| Value | Name |
|---|---|
| 0 | Ordered 4x Grid |
| 1 | Rotated 4x Grid |
| 2 | D3D 8x Grid |
| 3 | D3D 16x Grid |

### ZS Format (v4 and v5)

| Value | Name |
|---|---|
| 1 | D16 |
| 2 | D24 |
| 4 | D24X8 |
| 5 | D24S8 |
| 6 | X8D24 |
| 7 | S8D24 |
| 14 | D32 |
| 15 | D32_S8X24 |

### ZS Preload Format (v4 and v5)

| Value | Name |
|---|---|
| 4 | D32_S8X24 |

### S Format (v4)

| Value | Name |
|---|---|
| 1 | S8 |
| 2 | S8X8 |
| 3 | S8X24 |
| 4 | X24S8 |

### S Format (v5)

| Value | Name |
|---|---|
| 1 | S8 |
| 2 | S8X8 |
| 3 | S8X24 |
| 4 | X24S8 |
| 5 | X8S8 |
| 6 | X32_S8X24 |

### Tie-Break Rule (v4 and v5)

| Value | Name |
|---|---|
| 0 | 0_IN_180_OUT |
| 1 | 0_OUT_180_IN |
| 2 | MINUS_180_IN_0_OUT |
| 3 | MINUS_180_OUT_0_IN |
| 4 | 90_IN_270_OUT |
| 5 | 90_OUT_270_IN |
| 6 | MINUS_90_IN_90_OUT |
| 7 | MINUS_90_OUT_90_IN |

### Sample Pattern (v4)

| Value | Name |
|---|---|
| 0 | Single-sampled |
| 1 | Ordered 4x Grid |
| 2 | Rotated 4x Grid |
| 3 | D3D 8x Grid |

### Sample Pattern (v5)

| Value | Name |
|---|---|
| 0 | Single-sampled |
| 1 | Ordered 4x Grid |
| 2 | Rotated 4x Grid |
| 3 | D3D 8x Grid |
| 4 | D3D 16x Grid |

### Write Value Type (v4 and v5)

| Value | Name |
|---|---|
| 1 | Cycle Counter |
| 2 | System Timestamp |
| 3 | Zero |

### ASTC 2D Dimension (v5)

| Value | Name |
|---|---|
| 0 | 4 |
| 1 | 5 |
| 2 | 6 |
| 4 | 8 |
| 6 | 10 |
| 7 | 12 |

### ASTC 3D Dimension (v5)

| Value | Name |
|---|---|
| 0 | 4 |
| 1 | 5 |
| 2 | 6 |
| 3 | 3 |

### Z Internal Format (v5)

| Value | Name |
|---|---|
| 0 | D16 |
| 1 | D24 |
| 2 | D32 |

### RT Endianness (v5)

| Value | Name |
|---|---|
| 0 | Little Endian |
| 1 | Big Endian 2B |
| 2 | Big Endian 4B |
| 3 | Big Endian 8B |

### YUV Conv K6 (v5)

| Value | Name |
|---|---|
| 0 | 0 |
| 1 | 16 |

### YUV Conv K7 Clamp (v5)

| Value | Name |
|---|---|
| 0 | MINUS_128_TO_127 |
| 1 | MINUS_112_TO_111 |
| 2 | 0_TO_255 |
| 3 | 16_TO_239 |

### YUV Conv K8 (v5)

| Value | Name |
|---|---|
| 0 | 220 |
| 1 | 256 |

## Structures and aggregates

### Attribute (v4 and v5)

Size 2 words (8 bytes), alignment 8 bytes.

| Field | Word:bits | Bytes | Width | Type | Encoding / default |
|---|---|---|---|---|---|
| Buffer index | 0:[8:0] | 0-1 | 9 | uint |  |
| Offset enable | 0:9 | 1 | 1 | bool | default true |
| Format | 0:[31:10] | 1-3 | 22 | Pixel Format |  |
| Offset | 1:[31:0] | 4-7 | 32 | int |  |

### Attribute Vertex ID (v4 and v5)

Size 4 words (16 bytes), alignment 32 bytes.

| Field | Word:bits | Bytes | Width | Type | Encoding / default |
|---|---|---|---|---|---|
| Type | 0:[7:0] | 0 | 8 | Attribute Special | default Vertex ID |
| Divisor R | 1:[28:24] | 7 | 5 | uint |  |
| Divisor P | 1:[31:29] | 7 | 3 | uint |  |
| Offset | 3:[31:0] | 12-15 | 32 | int |  |

### Attribute Instance ID (v4 and v5)

Size 4 words (16 bytes), alignment 32 bytes.

| Field | Word:bits | Bytes | Width | Type | Encoding / default |
|---|---|---|---|---|---|
| Type | 0:[7:0] | 0 | 8 | Attribute Special | default Instance ID |
| Divisor R | 1:[28:24] | 7 | 5 | uint |  |
| Divisor E | 1:29 | 7 | 1 | uint |  |
| Divisor P | 2:[31:0] | 8-11 | 32 | uint |  |
| Offset | 3:[31:0] | 12-15 | 32 | int |  |

### Attribute Buffer (v4 and v5)

Size 4 words (16 bytes), alignment 32 bytes.

| Field | Word:bits | Bytes | Width | Type | Encoding / default |
|---|---|---|---|---|---|
| Special | 0:[7:0] | 0 | 8 | Attribute Special |  |
| Type | 0:[5:0] | 0 | 6 | Attribute Type | default 1D |
| Pointer | 0:6 .. 1:23 | 0-6 | 50 | address | stored = value >> 6 |
| Divisor | 1:[31:24] | 7 | 8 | padded | default 1 |
| Divisor R | 1:[28:24] | 7 | 5 | uint |  |
| Divisor P | 1:[31:29] | 7 | 3 | uint |  |
| Divisor E | 1:29 | 7 | 1 | uint |  |
| Stride | 2:[31:0] | 8-11 | 32 | uint |  |
| Size | 3:[31:0] | 12-15 | 32 | uint |  |

### Attribute Buffer Continuation NPOT (v4 and v5)

Size 4 words (16 bytes).

| Field | Word:bits | Bytes | Width | Type | Encoding / default |
|---|---|---|---|---|---|
| Type | 0:[5:0] | 0 | 6 | Attribute Type | default Continuation |
| Divisor Numerator | 1:[31:0] | 4-7 | 32 | uint |  |
| Divisor | 3:[31:0] | 12-15 | 32 | uint |  |

### Attribute Buffer Continuation 3D (v4 and v5)

Size 4 words (16 bytes).

| Field | Word:bits | Bytes | Width | Type | Encoding / default |
|---|---|---|---|---|---|
| Type | 0:[5:0] | 0 | 6 | Attribute Type | default Continuation |
| S dimension | 0:[31:16] | 2-3 | 16 | uint | stored = value - 1 |
| T dimension | 1:[15:0] | 4-5 | 16 | uint | stored = value - 1 |
| R dimension | 1:[31:16] | 6-7 | 16 | uint | stored = value - 1 |
| Row Stride | 2:[31:0] | 8-11 | 32 | uint |  |
| Slice Stride | 3:[31:0] | 12-15 | 32 | uint |  |

### Blend Function (v4 and v5)

Size 1 words (4 bytes).

| Field | Word:bits | Bytes | Width | Type | Encoding / default |
|---|---|---|---|---|---|
| A | 0:[1:0] | 0 | 2 | Blend Operand A |  |
| Negate A | 0:3 | 0 | 1 | bool |  |
| B | 0:[5:4] | 0 | 2 | Blend Operand B |  |
| Negate B | 0:7 | 0 | 1 | bool |  |
| C | 0:[10:8] | 1 | 3 | Blend Operand C |  |
| Invert C | 0:11 | 1 | 1 | bool |  |

### Blend Equation (v4)

Size 1 words (4 bytes).

| Field | Word:bits | Bytes | Width | Type | Encoding / default |
|---|---|---|---|---|---|
| RGB | 0:[11:0] | 0-1 | 12 | Blend Function |  |
| Alpha | 0:[23:12] | 1-2 | 12 | Blend Function |  |
| Color Mask | 0:[31:28] | 3 | 4 | hex |  |

### Blend Equation (v5)

Size 1 words (4 bytes).

| Field | Word:bits | Bytes | Width | Type | Encoding / default |
|---|---|---|---|---|---|
| RGB | 0:[11:0] | 0-1 | 12 | Blend Function |  |
| Alpha | 0:[23:12] | 1-2 | 12 | Blend Function |  |
| Color Mask | 0:[31:28] | 3 | 4 | uint |  |

### Invocation (v4 and v5)

Size 2 words (8 bytes).

| Field | Word:bits | Bytes | Width | Type | Encoding / default |
|---|---|---|---|---|---|
| Invocations | 0:[31:0] | 0-3 | 32 | uint |  |
| Size Y shift | 1:[4:0] | 4 | 5 | uint |  |
| Size Z shift | 1:[9:5] | 4-5 | 5 | uint |  |
| Workgroups X shift | 1:[15:10] | 5 | 6 | uint |  |
| Workgroups Y shift | 1:[21:16] | 6 | 6 | uint |  |
| Workgroups Z shift | 1:[27:22] | 6-7 | 6 | uint |  |
| Thread group split | 1:[31:28] | 7 | 4 | uint | Min efficient = 2 |

### Primitive (v4 and v5)

Size 6 words (24 bytes).

| Field | Word:bits | Bytes | Width | Type | Encoding / default |
|---|---|---|---|---|---|
| Draw mode | 0:[7:0] | 0 | 8 | Draw Mode |  |
| Index type | 0:[10:8] | 1 | 3 | Index Type | default None |
| Point size array format | 0:[12:11] | 1 | 2 | Point Size Array Format |  |
| Primitive Index Enable | 0:13 | 1 | 1 | bool |  |
| Primitive Index Writeback | 0:14 | 1 | 1 | bool |  |
| First provoking vertex | 0:15 | 1 | 1 | bool | default true |
| Low Depth Cull | 0:16 | 2 | 1 | bool | default true |
| High Depth Cull | 0:17 | 2 | 1 | bool | default true |
| Primitive restart | 0:[20:19] | 2 | 2 | Primitive Restart |  |
| Job Task Split | 0:[31:26] | 3 | 6 | uint |  |
| Base vertex offset | 1:[31:0] | 4-7 | 32 | int |  |
| Primitive Restart Index | 2:[31:0] | 8-11 | 32 | uint |  |
| Index count | 3:[31:0] | 12-15 | 32 | uint | stored = value - 1 |
| Indices | 4:0 .. 5:31 | 16-23 | 64 | address |  |

### Draw (v4)

Size 30 words (120 bytes), alignment 64 bytes.

| Field | Word:bits | Bytes | Width | Type | Encoding / default |
|---|---|---|---|---|---|
| Four Components Per Vertex | 0:0 | 0 | 1 | bool | default true |
| Draw Descriptor Is 64b | 0:1 | 0 | 1 | bool | default true |
| Texture Descriptor Is 64b | 0:2 | 0 | 1 | bool | default true |
| Occlusion query | 0:[4:3] | 0 | 2 | Occlusion Mode | default Disabled |
| Front face CCW | 0:5 | 0 | 1 | bool |  |
| Cull front face | 0:6 | 0 | 1 | bool |  |
| Cull back face | 0:7 | 0 | 1 | bool |  |
| Flat Shading Vertex | 0:8 | 1 | 1 | uint |  |
| Primitive Barrier | 0:10 | 1 | 1 | bool |  |
| Clean Fragment Write | 0:11 | 1 | 1 | bool |  |
| Instance Size | 0:[23:16] | 2 | 8 | padded | default 1 |
| Instance Primitive Size | 0:[31:24] | 3 | 8 | padded | default 1 |
| Offset start | 1:[31:0] | 4-7 | 32 | int |  |
| Primitive Index Base | 2:[31:0] | 8-11 | 32 | int |  |
| Position | 4:0 .. 5:31 | 16-23 | 64 | address |  |
| Uniform buffers | 6:0 .. 7:31 | 24-31 | 64 | address |  |
| Textures | 8:0 .. 9:31 | 32-39 | 64 | address |  |
| Samplers | 10:0 .. 11:31 | 40-47 | 64 | address |  |
| Push uniforms | 12:0 .. 13:31 | 48-55 | 64 | address |  |
| State | 14:0 .. 15:31 | 56-63 | 64 | address |  |
| Attribute buffers | 16:0 .. 17:31 | 64-71 | 64 | address |  |
| Attributes | 18:0 .. 19:31 | 72-79 | 64 | address |  |
| Varying buffers | 20:0 .. 21:31 | 80-87 | 64 | address |  |
| Varyings | 22:0 .. 23:31 | 88-95 | 64 | address |  |
| Viewport | 24:0 .. 25:31 | 96-103 | 64 | address |  |
| Occlusion | 26:0 .. 27:31 | 104-111 | 64 | address |  |
| Thread Storage | 28:0 .. 29:31 | 112-119 | 64 | address |  |
| FBD | 28:0 .. 29:31 | 112-119 | 64 | address |  |

### Draw (v5)

Size 30 words (120 bytes), alignment 64 bytes.

| Field | Word:bits | Bytes | Width | Type | Encoding / default |
|---|---|---|---|---|---|
| Four Components Per Vertex | 0:0 | 0 | 1 | bool | default true |
| Draw Descriptor Is 64b | 0:1 | 0 | 1 | bool | default true |
| Texture Descriptor Is 64b | 0:2 | 0 | 1 | bool | default true |
| Occlusion query | 0:[4:3] | 0 | 2 | Occlusion Mode | default Disabled |
| Front face CCW | 0:5 | 0 | 1 | bool |  |
| Cull front face | 0:6 | 0 | 1 | bool |  |
| Cull back face | 0:7 | 0 | 1 | bool |  |
| Flat Shading Vertex | 0:8 | 1 | 1 | uint |  |
| Exclude Filtered Perf Counters | 0:9 | 1 | 1 | bool |  |
| Primitive Barrier | 0:10 | 1 | 1 | bool |  |
| Clean Fragment Write | 0:11 | 1 | 1 | bool |  |
| Instance Size | 0:[23:16] | 2 | 8 | padded | default 1 |
| Instance Primitive Size | 0:[31:24] | 3 | 8 | padded | default 1 |
| Offset start | 1:[31:0] | 4-7 | 32 | int |  |
| Primitive Index Base | 2:[31:0] | 8-11 | 32 | int |  |
| Position | 4:0 .. 5:31 | 16-23 | 64 | address |  |
| Uniform buffers | 6:0 .. 7:31 | 24-31 | 64 | address |  |
| Textures | 8:0 .. 9:31 | 32-39 | 64 | address |  |
| Samplers | 10:0 .. 11:31 | 40-47 | 64 | address |  |
| Push uniforms | 12:0 .. 13:31 | 48-55 | 64 | address |  |
| State | 14:0 .. 15:31 | 56-63 | 64 | address |  |
| Attribute buffers | 16:0 .. 17:31 | 64-71 | 64 | address |  |
| Attributes | 18:0 .. 19:31 | 72-79 | 64 | address |  |
| Varying buffers | 20:0 .. 21:31 | 80-87 | 64 | address |  |
| Varyings | 22:0 .. 23:31 | 88-95 | 64 | address |  |
| Viewport | 24:0 .. 25:31 | 96-103 | 64 | address |  |
| Occlusion | 26:0 .. 27:31 | 104-111 | 64 | address |  |
| Thread Storage | 28:0 .. 29:31 | 112-119 | 64 | address |  |
| FBD | 28:0 .. 29:31 | 112-119 | 64 | address |  |

### Surface (v4 and v5)

Size 2 words (8 bytes), alignment 8 bytes.

| Field | Word:bits | Bytes | Width | Type | Encoding / default |
|---|---|---|---|---|---|
| Pointer | 0:0 .. 1:31 | 0-7 | 64 | address |  |

### Surface 32 (v4 and v5)

Size 1 words (4 bytes), alignment 4 bytes.

| Field | Word:bits | Bytes | Width | Type | Encoding / default |
|---|---|---|---|---|---|
| Pointer | 0:[31:0] | 0-3 | 32 | address |  |

### Surface 32 With Row Stride (v4 and v5)

Size 2 words (8 bytes), alignment 8 bytes.

| Field | Word:bits | Bytes | Width | Type | Encoding / default |
|---|---|---|---|---|---|
| Pointer | 0:[31:0] | 0-3 | 32 | address |  |
| Row stride | 1:[31:0] | 4-7 | 32 | int |  |

### Surface With Stride (v4 and v5)

Size 4 words (16 bytes), alignment 8 bytes.

| Field | Word:bits | Bytes | Width | Type | Encoding / default |
|---|---|---|---|---|---|
| Pointer | 0:0 .. 1:31 | 0-7 | 64 | address |  |
| Row stride | 2:[31:0] | 8-11 | 32 | int |  |
| Surface stride | 3:[31:0] | 12-15 | 32 | int |  |

### Sampler (v4 and v5)

Size 8 words (32 bytes), alignment 32 bytes.

| Field | Word:bits | Bytes | Width | Type | Encoding / default |
|---|---|---|---|---|---|
| Magnify Nearest | 0:0 | 0 | 1 | bool | default true |
| Minify Nearest | 0:1 | 0 | 1 | bool | default true |
| Mipmap Mode | 0:[4:3] | 0 | 2 | Mipmap Mode | default Nearest |
| Normalized Coordinates | 0:5 | 0 | 1 | bool | default true |
| Isotropic LOD | 0:6 | 0 | 1 | bool |  |
| LOD Bias | 0:[31:16] | 2-3 | 16 | slod | default 0 |
| Minimum LOD | 1:[15:0] | 4-5 | 16 | ulod | default 0 |
| Maximum LOD | 1:[31:16] | 6-7 | 16 | ulod | default 0 |
| Wrap Mode S | 2:[3:0] | 8 | 4 | Wrap Mode | default Clamp to Edge |
| Wrap Mode T | 2:[7:4] | 8 | 4 | Wrap Mode | default Clamp to Edge |
| Wrap Mode R | 2:[11:8] | 9 | 4 | Wrap Mode | default Clamp to Edge |
| Compare Function | 2:[14:12] | 9 | 3 | Func | default Never |
| Seamless Cube Map | 2:15 | 9 | 1 | bool | default true |
| Border Color R | 4:[31:0] | 16-19 | 32 | uint/float | default 0.0 |
| Border Color G | 5:[31:0] | 20-23 | 32 | uint/float | default 0.0 |
| Border Color B | 6:[31:0] | 24-27 | 32 | uint/float | default 0.0 |
| Border Color A | 7:[31:0] | 28-31 | 32 | uint/float | default 0.0 |

### Texture (v4 and v5)

Size 8 words (32 bytes), alignment 64 bytes.

| Field | Word:bits | Bytes | Width | Type | Encoding / default |
|---|---|---|---|---|---|
| Width | 0:[15:0] | 0-1 | 16 | uint | stored = value - 1 |
| Height | 0:[31:16] | 2-3 | 16 | uint | stored = value - 1 |
| Depth | 1:[15:0] | 4-5 | 16 | uint | stored = value - 1, default 1 |
| Sample count | 1:[15:0] | 4-5 | 16 | uint | stored = value - 1, default 1 |
| Array size | 1:[31:16] | 6-7 | 16 | uint | stored = value - 1 |
| Format | 2:[21:0] | 8-10 | 22 | Pixel Format |  |
| Dimension | 2:[23:22] | 10 | 2 | Texture Dimension |  |
| Texel ordering | 2:[27:24] | 11 | 4 | Texture Layout |  |
| Surface Type | 2:[29:28] | 11 | 2 | Surface Type | default 64 With Strides |
| Levels | 3:[31:24] | 15 | 8 | uint | stored = value - 1, default 1 |
| Swizzle | 4:[11:0] | 16-17 | 12 | uint |  |

### Renderer Properties (v4 and v5)

Size 1 words (4 bytes).

| Field | Word:bits | Bytes | Width | Type | Encoding / default |
|---|---|---|---|---|---|
| Uniform buffer count | 0:[7:0] | 0 | 8 | uint |  |
| Depth source | 0:[9:8] | 1 | 2 | Depth Source | default Minimum |
| Force early-z | 0:10 | 1 | 1 | bool |  |
| Shader contains barrier | 0:11 | 1 | 1 | bool |  |
| Shader contains discard | 0:12 | 1 | 1 | bool |  |
| Shader has side-effects | 0:13 | 1 | 1 | bool |  |
| Shader reads tilebuffer | 0:14 | 1 | 1 | bool |  |
| Forward pixel kill | 0:15 | 1 | 1 | bool |  |
| Work register count | 0:[20:16] | 2 | 5 | uint |  |
| Uniform count | 0:[25:21] | 2-3 | 5 | uint |  |
| Stencil from shader | 0:28 | 3 | 1 | bool |  |
| FP mode | 0:[31:29] | 3 | 3 | FP Mode |  |

### Shader (v4 and v5)

Size 4 words (16 bytes).

| Field | Word:bits | Bytes | Width | Type | Encoding / default |
|---|---|---|---|---|---|
| Shader | 0:0 .. 1:31 | 0-7 | 64 | address |  |
| Sampler count | 2:[15:0] | 8-9 | 16 | uint |  |
| Texture count | 2:[31:16] | 10-11 | 16 | uint |  |
| Attribute count | 3:[15:0] | 12-13 | 16 | uint |  |
| Varying count | 3:[31:16] | 14-15 | 16 | uint |  |

### Multisample, Misc (v4)

Size 1 words (4 bytes).

| Field | Word:bits | Bytes | Width | Type | Encoding / default |
|---|---|---|---|---|---|
| Sample mask | 0:[15:0] | 0-1 | 16 | hex |  |
| Multisample enable | 0:16 | 2 | 1 | bool |  |
| Multisample late coverage | 0:17 | 2 | 1 | bool |  |
| Evaluate per-sample | 0:18 | 2 | 1 | bool |  |
| Fixed-function depth range fixed | 0:19 | 2 | 1 | bool |  |
| Shader depth range fixed | 0:20 | 2 | 1 | bool |  |
| Load destination | 0:21 | 2 | 1 | bool |  |
| Blend shader | 0:22 | 2 | 1 | bool |  |
| Blend shader discard | 0:23 | 2 | 1 | bool |  |
| Depth function | 0:[26:24] | 3 | 3 | Func |  |
| Depth write mask | 0:27 | 3 | 1 | bool |  |
| Fixed-function near discard | 0:28 | 3 | 1 | bool |  |
| Fixed-function far discard | 0:29 | 3 | 1 | bool |  |
| Fragment near discard | 0:30 | 3 | 1 | bool |  |
| Fragment far discard | 0:31 | 3 | 1 | bool |  |

### Multisample, Misc (v5)

Size 1 words (4 bytes).

| Field | Word:bits | Bytes | Width | Type | Encoding / default |
|---|---|---|---|---|---|
| Sample mask | 0:[15:0] | 0-1 | 16 | hex |  |
| Multisample enable | 0:16 | 2 | 1 | bool |  |
| Multisample late coverage | 0:17 | 2 | 1 | bool |  |
| Evaluate per-sample | 0:18 | 2 | 1 | bool |  |
| Fixed-function depth range fixed | 0:19 | 2 | 1 | bool |  |
| Shader depth range fixed | 0:20 | 2 | 1 | bool |  |
| Depth function | 0:[26:24] | 3 | 3 | Func |  |
| Depth write mask | 0:27 | 3 | 1 | bool |  |
| Fixed-function near discard | 0:28 | 3 | 1 | bool |  |
| Fixed-function far discard | 0:29 | 3 | 1 | bool |  |
| Fragment near discard | 0:30 | 3 | 1 | bool |  |
| Fragment far discard | 0:31 | 3 | 1 | bool |  |

### Stencil Mask, Misc (v4)

Size 1 words (4 bytes).

| Field | Word:bits | Bytes | Width | Type | Encoding / default |
|---|---|---|---|---|---|
| Stencil mask front | 0:[7:0] | 0 | 8 | hex |  |
| Stencil mask back | 0:[15:8] | 1 | 8 | hex |  |
| Stencil enable | 0:16 | 2 | 1 | bool |  |
| Alpha-to-coverage | 0:17 | 2 | 1 | bool |  |
| Alpha-to-coverage Invert | 0:18 | 2 | 1 | bool |  |
| Alpha to one | 0:19 | 2 | 1 | bool |  |
| Write enable | 0:20 | 2 | 1 | bool |  |
| Alpha test compare function | 0:[23:21] | 2 | 3 | Func |  |
| sRGB | 0:24 | 3 | 1 | bool |  |
| Dither disable | 0:25 | 3 | 1 | bool |  |
| Force seamless cubemaps | 0:26 | 3 | 1 | bool |  |
| Front-facing depth bias | 0:28 | 3 | 1 | bool |  |
| Back-facing depth bias | 0:29 | 3 | 1 | bool |  |
| Aligned line-ends | 0:30 | 3 | 1 | bool |  |
| Point snap | 0:31 | 3 | 1 | bool |  |

### Stencil Mask, Misc (v5)

Size 1 words (4 bytes).

| Field | Word:bits | Bytes | Width | Type | Encoding / default |
|---|---|---|---|---|---|
| Stencil mask front | 0:[7:0] | 0 | 8 | hex |  |
| Stencil mask back | 0:[15:8] | 1 | 8 | hex |  |
| Stencil enable | 0:16 | 2 | 1 | bool |  |
| Alpha-to-coverage | 0:17 | 2 | 1 | bool |  |
| Alpha-to-coverage Invert | 0:18 | 2 | 1 | bool |  |
| Alpha test compare function | 0:[23:21] | 2 | 3 | Func |  |
| Force seamless cubemaps | 0:26 | 3 | 1 | bool |  |
| Front-facing depth bias | 0:28 | 3 | 1 | bool |  |
| Back-facing depth bias | 0:29 | 3 | 1 | bool |  |
| Aligned line-ends | 0:30 | 3 | 1 | bool |  |
| Point snap | 0:31 | 3 | 1 | bool |  |

### Stencil (v4)

Size 1 words (4 bytes).

| Field | Word:bits | Bytes | Width | Type | Encoding / default |
|---|---|---|---|---|---|
| Reference Value | 0:[7:0] | 0 | 8 | uint |  |
| Mask | 0:[15:8] | 1 | 8 | hex |  |
| Compare Function | 0:[18:16] | 2 | 3 | Func |  |
| Stencil Fail | 0:[21:19] | 2 | 3 | Stencil Op |  |
| Depth Fail | 0:[24:22] | 2-3 | 3 | Stencil Op |  |
| Depth Pass | 0:[27:25] | 3 | 3 | Stencil Op |  |

### Stencil (v5)

Size 1 words (4 bytes).

| Field | Word:bits | Bytes | Width | Type | Encoding / default |
|---|---|---|---|---|---|
| Reference Value | 0:[7:0] | 0 | 8 | uint |  |
| Mask | 0:[15:8] | 1 | 8 | uint |  |
| Compare Function | 0:[18:16] | 2 | 3 | Func |  |
| Stencil Fail | 0:[21:19] | 2 | 3 | Stencil Op |  |
| Depth Fail | 0:[24:22] | 2-3 | 3 | Stencil Op |  |
| Depth Pass | 0:[27:25] | 3 | 3 | Stencil Op |  |

### Renderer State (v4)

Size 16 words (64 bytes), alignment 64 bytes.

| Field | Word:bits | Bytes | Width | Type | Encoding / default |
|---|---|---|---|---|---|
| Shader | 0:0 .. 3:31 | 0-15 | 128 | Shader |  |
| Properties | 4:[31:0] | 16-19 | 32 | Renderer Properties |  |
| Depth units | 5:[31:0] | 20-23 | 32 | float |  |
| Depth factor | 6:[31:0] | 24-27 | 32 | float |  |
| Depth bias clamp | 7:[31:0] | 28-31 | 32 | float |  |
| Multisample, Misc | 8:[31:0] | 32-35 | 32 | Multisample, Misc |  |
| Stencil Mask, Misc | 9:[31:0] | 36-39 | 32 | Stencil Mask, Misc |  |
| Stencil front | 10:[31:0] | 40-43 | 32 | Stencil |  |
| Stencil back | 11:[31:0] | 44-47 | 32 | Stencil |  |
| Alpha reference | 12:[31:0] | 48-51 | 32 | float |  |
| Thread Balancing | 13:[15:0] | 52-53 | 16 | uint |  |
| Blend Shader | 14:0 .. 15:31 | 56-63 | 64 | address |  |
| Blend Equation | 14:[31:0] | 56-59 | 32 | Blend Equation |  |
| Blend Constant | 15:[31:0] | 60-63 | 32 | float |  |

### Renderer State (v5)

Size 16 words (64 bytes), alignment 64 bytes.

| Field | Word:bits | Bytes | Width | Type | Encoding / default |
|---|---|---|---|---|---|
| Shader | 0:0 .. 3:31 | 0-15 | 128 | Shader |  |
| Properties | 4:[31:0] | 16-19 | 32 | Renderer Properties |  |
| Depth units | 5:[31:0] | 20-23 | 32 | float |  |
| Depth factor | 6:[31:0] | 24-27 | 32 | float |  |
| Depth bias clamp | 7:[31:0] | 28-31 | 32 | float |  |
| Multisample, Misc | 8:[31:0] | 32-35 | 32 | Multisample, Misc |  |
| Stencil Mask, Misc | 9:[31:0] | 36-39 | 32 | Stencil Mask, Misc |  |
| Stencil front | 10:[31:0] | 40-43 | 32 | Stencil |  |
| Stencil back | 11:[31:0] | 44-47 | 32 | Stencil |  |
| Alpha reference | 12:[31:0] | 48-51 | 32 | float |  |
| Thread Balancing | 13:[15:0] | 52-53 | 16 | uint |  |
| Legacy Blend Shader | 14:0 .. 15:31 | 56-63 | 64 | address |  |

### Uniform Buffer (v4 and v5)

Size 2 words (8 bytes), alignment 8 bytes.

| Field | Word:bits | Bytes | Width | Type | Encoding / default |
|---|---|---|---|---|---|
| Entries | 0:[11:0] | 0-1 | 12 | uint | stored = value - 1 |
| Pointer | 0:12 .. 1:31 | 1-7 | 52 | address | stored = value >> 4 |

### Viewport (v4 and v5)

Size 8 words (32 bytes), alignment 32 bytes.

| Field | Word:bits | Bytes | Width | Type | Encoding / default |
|---|---|---|---|---|---|
| Minimum X | 0:[31:0] | 0-3 | 32 | float | default -INFINITY |
| Minimum Y | 1:[31:0] | 4-7 | 32 | float | default -INFINITY |
| Maximum X | 2:[31:0] | 8-11 | 32 | float | default +INFINITY |
| Maximum Y | 3:[31:0] | 12-15 | 32 | float | default +INFINITY |
| Minimum Z | 4:[31:0] | 16-19 | 32 | float | default 0.0 |
| Maximum Z | 5:[31:0] | 20-23 | 32 | float | default 1.0 |
| Scissor Minimum X | 6:[15:0] | 24-25 | 16 | uint | default 0 |
| Scissor Minimum Y | 6:[31:16] | 26-27 | 16 | uint | default 0 |
| Scissor Maximum X | 7:[15:0] | 28-29 | 16 | uint |  |
| Scissor Maximum Y | 7:[31:16] | 30-31 | 16 | uint |  |

### Local Storage (v4 and v5)

Size 8 words (32 bytes), alignment 64 bytes.

| Field | Word:bits | Bytes | Width | Type | Encoding / default |
|---|---|---|---|---|---|
| TLS Size | 0:[4:0] | 0 | 5 | uint |  |
| TLS Initial Stack Pointer Offset | 0:[31:5] | 0-3 | 27 | uint |  |
| WLS Instances | 1:[4:0] | 4 | 5 | uint | stored = log2(value), default MALI_LOCAL_STORAGE_NO_WORKGROUP_MEM, No Workgroup Mem = 0x80000000 |
| WLS Size Base | 1:[6:5] | 4 | 2 | uint |  |
| WLS Size Scale | 1:[12:8] | 5 | 5 | uint |  |
| TLS Base Pointer | 2:0 .. 3:31 | 8-15 | 64 | address |  |
| WLS Base Pointer | 4:0 .. 5:31 | 16-23 | 64 | address |  |

### Tiler Context (v4 and v5)

Size 10 words (40 bytes).

| Field | Word:bits | Bytes | Width | Type | Encoding / default |
|---|---|---|---|---|---|
| Polygon List Size | 0:[31:0] | 0-3 | 32 | uint | Minimum Header Size = 512 |
| Hierarchy Mask | 1:[15:0] | 4-5 | 16 | uint | Disabled = 4096; User = 4095; Hierarchy Mask = 511 |
| Polygon List | 2:0 .. 3:31 | 8-15 | 64 | address |  |
| Polygon List Body | 4:0 .. 5:31 | 16-23 | 64 | address |  |
| Heap Start | 6:0 .. 7:31 | 24-31 | 64 | address |  |
| Heap End | 8:0 .. 9:31 | 32-39 | 64 | address |  |

### Tiler Weights (v4 and v5)

Size 8 words (32 bytes).

| Field | Word:bits | Bytes | Width | Type | Encoding / default |
|---|---|---|---|---|---|
| Weight0 | 0:[31:0] | 0-3 | 32 | uint |  |
| Weight1 | 1:[31:0] | 4-7 | 32 | uint |  |
| Weight2 | 2:[31:0] | 8-11 | 32 | uint |  |
| Weight3 | 3:[31:0] | 12-15 | 32 | uint |  |
| Weight4 | 4:[31:0] | 16-19 | 32 | uint |  |
| Weight5 | 5:[31:0] | 20-23 | 32 | uint |  |
| Weight6 | 6:[31:0] | 24-27 | 32 | uint |  |
| Weight7 | 7:[31:0] | 28-31 | 32 | uint |  |

### RT Buffer (v4 and v5)

Size 4 words (16 bytes).

| Field | Word:bits | Bytes | Width | Type | Encoding / default |
|---|---|---|---|---|---|
| Base | 0:0 .. 1:31 | 0-7 | 64 | address |  |
| Row Stride | 2:[31:0] | 8-11 | 32 | uint |  |
| Surface Stride | 3:[31:0] | 12-15 | 32 | uint |  |

### Framebuffer Parameters (v4)

Size 40 words (160 bytes).

| Field | Word:bits | Bytes | Width | Type | Encoding / default |
|---|---|---|---|---|---|
| Internal Format | 0:[2:0] | 0 | 3 | Color Buffer Internal Format | default Raw Value |
| Sample Count | 0:[5:3] | 0 | 3 | uint | stored = log2(value), default 1 |
| Swizzle | 0:[17:6] | 0-2 | 12 | uint |  |
| Color Writeback Format | 0:[22:18] | 2 | 5 | Color Format | default 4_32B_CHANNELS |
| MSAA | 0:[24:23] | 2-3 | 2 | MSAA | default Single |
| sRGB | 0:25 | 3 | 1 | bool |  |
| Color Block Format | 0:[27:26] | 3 | 2 | Block Format |  |
| Dithering Enable | 0:28 | 3 | 1 | bool |  |
| Clean Pixel Write Enable | 0:29 | 3 | 1 | bool |  |
| Color Preload Enable | 0:30 | 3 | 1 | bool |  |
| Color Write Enable | 0:31 | 3 | 1 | bool |  |
| X Downsampling Scale | 1:[2:0] | 4 | 3 | uint |  |
| Y Downsampling Scale | 1:[5:3] | 4 | 3 | uint |  |
| Downsampling Accumulation Mode | 1:[7:6] | 4 | 2 | Downsampling Accumulation Mode |  |
| Sample Layout | 1:[9:8] | 5 | 2 | Sample Layout |  |
| Big Endian | 1:10 | 5 | 1 | bool |  |
| Tie-Break Rule | 1:[13:11] | 5 | 3 | Tie-Break Rule |  |
| CRC Read Enable | 1:14 | 5 | 1 | bool |  |
| CRC Write Enable | 1:15 | 5 | 1 | bool |  |
| ZS Block Format | 1:[17:16] | 6 | 2 | Block Format |  |
| ZS Format | 1:[21:18] | 6 | 4 | ZS Format | default D24S8 |
| ZS Preload Enable | 1:22 | 6 | 1 | bool |  |
| ZS Write Enable | 1:23 | 6 | 1 | bool |  |
| S Block Format | 1:[25:24] | 7 | 2 | Block Format |  |
| S Format | 1:[29:26] | 7 | 4 | S Format |  |
| S Write Enable | 1:31 | 7 | 1 | bool |  |
| Bound Min X | 2:[15:0] | 8-9 | 16 | uint |  |
| Bound Min Y | 2:[31:16] | 10-11 | 16 | uint |  |
| Bound Max X | 3:[15:0] | 12-13 | 16 | uint |  |
| Bound Max Y | 3:[31:16] | 14-15 | 16 | uint |  |
| DCD Offset | 4:[31:0] | 16-19 | 32 | uint |  |
| CRC Buffer | 8:0 .. 11:31 | 32-47 | 128 | RT Buffer |  |
| Color Writeback | 12:0 .. 15:31 | 48-63 | 128 | RT Buffer |  |
| ZS Writeback | 16:0 .. 19:31 | 64-79 | 128 | RT Buffer |  |
| S Writeback | 20:0 .. 23:31 | 80-95 | 128 | RT Buffer |  |
| Color Load Address | 24:0 .. 25:31 | 96-103 | 64 | address |  |
| Clear Color 0 | 24:[31:0] | 96-99 | 32 | uint |  |
| Clear Color 1 | 25:[31:0] | 100-103 | 32 | uint |  |
| Color Load Row Stride | 26:[31:0] | 104-107 | 32 | uint |  |
| Clear Color 2 | 26:[31:0] | 104-107 | 32 | uint |  |
| Color Load Surface Stride | 27:[31:0] | 108-111 | 32 | uint |  |
| Clear Color 3 | 27:[31:0] | 108-111 | 32 | uint |  |
| ZS Load Address | 28:0 .. 29:31 | 112-119 | 64 | address |  |
| Z Clear | 28:[31:0] | 112-115 | 32 | float |  |
| ZS Load Row Stride | 30:[31:0] | 120-123 | 32 | uint |  |
| ZS Load Surface Stride | 31:[31:0] | 124-127 | 32 | uint |  |
| S Clear | 32:[7:0] | 128 | 8 | uint |  |

### Framebuffer Parameters (v5)

Size 6 words (24 bytes).

| Field | Word:bits | Bytes | Width | Type | Encoding / default |
|---|---|---|---|---|---|
| Width | 0:[15:0] | 0-1 | 16 | uint | stored = value - 1 |
| Height | 0:[31:16] | 2-3 | 16 | uint | stored = value - 1 |
| Bound Min X | 1:[15:0] | 4-5 | 16 | uint |  |
| Bound Min Y | 1:[31:16] | 6-7 | 16 | uint |  |
| Bound Max X | 2:[15:0] | 8-9 | 16 | uint |  |
| Bound Max Y | 2:[31:16] | 10-11 | 16 | uint |  |
| Sample Count | 3:[2:0] | 12 | 3 | uint | stored = log2(value), default 1 |
| Sample Pattern | 3:[5:3] | 12 | 3 | Sample Pattern |  |
| Tie-Break Rule | 3:[8:6] | 12-13 | 3 | Tie-Break Rule |  |
| Effective Tile Size | 3:[12:9] | 13 | 4 | uint | stored = log2(value) |
| X Downsampling Scale | 3:[15:13] | 13 | 3 | uint |  |
| Y Downsampling Scale | 3:[18:16] | 14 | 3 | uint |  |
| Render Target Count | 3:[22:19] | 14 | 4 | uint | stored = value - 1 |
| Color Buffer Allocation | 3:[31:24] | 15 | 8 | uint | stored = value >> 10 |
| S Clear | 4:[7:0] | 16 | 8 | uint |  |
| S Write Enable | 4:8 | 17 | 1 | bool |  |
| S Preload Enable | 4:9 | 17 | 1 | bool |  |
| S Unload Enable | 4:10 | 17 | 1 | bool |  |
| Z Internal Format | 4:[17:16] | 18 | 2 | Z Internal Format |  |
| Z Write Enable | 4:18 | 18 | 1 | bool |  |
| Z Preload Enable | 4:19 | 18 | 1 | bool |  |
| Z Unload Enable | 4:20 | 18 | 1 | bool |  |
| Has ZS CRC Extension | 4:21 | 18 | 1 | bool |  |
| CRC Read Enable | 4:30 | 19 | 1 | bool |  |
| CRC Write Enable | 4:31 | 19 | 1 | bool |  |
| Z Clear | 5:[31:0] | 20-23 | 32 | float |  |

### Framebuffer Padding 1 (v4)

Size 6 words (24 bytes).

No fields: the whole structure is reserved and must be zero.

### Framebuffer Padding 2 (v4)

Size 8 words (32 bytes).

No fields: the whole structure is reserved and must be zero.

### Framebuffer (v4, aggregate)

Size 320 bytes, alignment 64 bytes.

| Section | Byte offset | Structure |
|---|---|---|
| Local Storage | 0 (0x0) | Local Storage |
| Parameters | 32 (0x20) | Framebuffer Parameters |
| Tiler | 192 (0xC0) | Tiler Context |
| Padding 1 | 232 (0xE8) | Framebuffer Padding 1 |
| Tiler Weights | 256 (0x100) | Tiler Weights |
| Padding 2 | 288 (0x120) | Framebuffer Padding 2 |

### Framebuffer (v5, aggregate)

Size: end of the last section, alignment 64 bytes.

| Section | Byte offset | Structure |
|---|---|---|
| Local Storage | 0 (0x0) | Local Storage |
| Parameters | 32 (0x20) | Framebuffer Parameters |
| Tiler | 56 (0x38) | Tiler Context |
| Tiler Weights | 96 (0x60) | Tiler Weights |

### Job Header (v4 and v5)

Size 8 words (32 bytes), alignment 64 bytes.

| Field | Word:bits | Bytes | Width | Type | Encoding / default |
|---|---|---|---|---|---|
| Exception Status | 0:[31:0] | 0-3 | 32 | uint |  |
| First Incomplete Task | 1:[31:0] | 4-7 | 32 | uint |  |
| Fault Pointer | 2:0 .. 3:31 | 8-15 | 64 | address |  |
| Is 64b | 4:0 | 16 | 1 | bool | default true |
| Type | 4:[7:1] | 16 | 7 | Job Type |  |
| Barrier | 4:8 | 17 | 1 | bool |  |
| Invalidate Cache | 4:9 | 17 | 1 | bool |  |
| Suppress Prefetch | 4:11 | 17 | 1 | bool |  |
| Enable Texture Mapper | 4:12 | 17 | 1 | bool |  |
| Relax Dependency 1 | 4:14 | 17 | 1 | bool |  |
| Relax Dependency 2 | 4:15 | 17 | 1 | bool |  |
| Index | 4:[31:16] | 18-19 | 16 | uint |  |
| Dependency 1 | 5:[15:0] | 20-21 | 16 | uint |  |
| Dependency 2 | 5:[31:16] | 22-23 | 16 | uint |  |
| Next | 6:0 .. 7:31 | 24-31 | 64 | address |  |

### Fragment Job Payload (v4)

Size 4 words (16 bytes).

| Field | Word:bits | Bytes | Width | Type | Encoding / default |
|---|---|---|---|---|---|
| Bound Min X | 0:[11:0] | 0-1 | 12 | uint |  |
| Bound Min Y | 0:[27:16] | 2-3 | 12 | uint |  |
| Bound Max X | 1:[11:0] | 4-5 | 12 | uint |  |
| Bound Max Y | 1:[27:16] | 6-7 | 12 | uint |  |
| Framebuffer | 2:0 .. 3:31 | 8-15 | 64 | address |  |

### Fragment Job Payload (v5)

Size 8 words (32 bytes).

| Field | Word:bits | Bytes | Width | Type | Encoding / default |
|---|---|---|---|---|---|
| Bound Min X | 0:[11:0] | 0-1 | 12 | uint |  |
| Bound Min Y | 0:[27:16] | 2-3 | 12 | uint |  |
| Bound Max X | 1:[11:0] | 4-5 | 12 | uint |  |
| Bound Max Y | 1:[27:16] | 6-7 | 12 | uint |  |
| Has Tile Enable Map | 1:31 | 7 | 1 | bool |  |
| Framebuffer | 2:0 .. 3:31 | 8-15 | 64 | address |  |
| Tile Enable Map | 4:0 .. 5:31 | 16-23 | 64 | address |  |
| Tile Enable Map Row Stride | 6:[7:0] | 24 | 8 | uint |  |

### Fragment Job (v4 and v5, aggregate)

Size: end of the last section, alignment 64 bytes.

| Section | Byte offset | Structure |
|---|---|---|
| Header | 0 (0x0) | Job Header |
| Payload | 32 (0x20) | Fragment Job Payload |

### Write Value Job Payload (v4 and v5)

Size 3 words (12 bytes).

| Field | Word:bits | Bytes | Width | Type | Encoding / default |
|---|---|---|---|---|---|
| Address | 0:0 .. 1:31 | 0-7 | 64 | address |  |
| Type | 2:[31:0] | 8-11 | 32 | Write Value Type |  |

### Cache Flush Job Payload (v4 and v5)

Size 2 words (8 bytes).

| Field | Word:bits | Bytes | Width | Type | Encoding / default |
|---|---|---|---|---|---|
| Clean Shader Core LS | 0:0 | 0 | 1 | bool |  |
| Invalidate Shader Core LS | 0:1 | 0 | 1 | bool |  |
| Invalidate Shader Core Other | 0:2 | 0 | 1 | bool |  |
| Job Manager Clean | 0:16 | 2 | 1 | bool |  |
| Job Manager Invalidate | 0:17 | 2 | 1 | bool |  |
| Tiler Clean | 0:24 | 3 | 1 | bool |  |
| Tiler Invalidate | 0:25 | 3 | 1 | bool |  |
| L2 Clean | 1:0 | 4 | 1 | bool |  |
| L2 Invalidate | 1:1 | 4 | 1 | bool |  |

### Write Value Job (v4 and v5, aggregate)

Size: end of the last section, alignment 64 bytes.

| Section | Byte offset | Structure |
|---|---|---|
| Header | 0 (0x0) | Job Header |
| Payload | 32 (0x20) | Write Value Job Payload |

### Cache Flush Job (v4 and v5, aggregate)

Size: end of the last section, alignment 64 bytes.

| Section | Byte offset | Structure |
|---|---|---|
| Header | 0 (0x0) | Job Header |
| Payload | 32 (0x20) | Cache Flush Job Payload |

### Compute Job Parameters (v4 and v5)

Size 6 words (24 bytes).

| Field | Word:bits | Bytes | Width | Type | Encoding / default |
|---|---|---|---|---|---|
| Job Task Split | 0:[29:26] | 3 | 4 | uint |  |

### Compute Padding (v4)

Size 2 words (8 bytes).

No fields: the whole structure is reserved and must be zero.

### Compute Job (v4, aggregate)

Size: end of the last section, alignment 64 bytes.

| Section | Byte offset | Structure |
|---|---|---|
| Header | 0 (0x0) | Job Header |
| Invocation | 32 (0x20) | Invocation |
| Parameters | 40 (0x28) | Compute Job Parameters |
| Draw | 64 (0x40) | Draw |
| Compute padding | 184 (0xB8) | Compute Padding |

### Compute Job (v5, aggregate)

Size: end of the last section, alignment 64 bytes.

| Section | Byte offset | Structure |
|---|---|---|
| Header | 0 (0x0) | Job Header |
| Invocation | 32 (0x20) | Invocation |
| Parameters | 40 (0x28) | Compute Job Parameters |
| Draw | 64 (0x40) | Draw |

### Primitive Size (v4 and v5)

Size 2 words (8 bytes).

| Field | Word:bits | Bytes | Width | Type | Encoding / default |
|---|---|---|---|---|---|
| Size Array | 0:0 .. 1:31 | 0-7 | 64 | uint |  |
| Fixed Sized | 0:[31:0] | 0-3 | 32 | float |  |

### Tiler Job (v4 and v5, aggregate)

Size 192 bytes, alignment 64 bytes.

| Section | Byte offset | Structure |
|---|---|---|
| Header | 0 (0x0) | Job Header |
| Invocation | 32 (0x20) | Invocation |
| Primitive | 40 (0x28) | Primitive |
| Draw | 64 (0x40) | Draw |
| Primitive Size | 184 (0xB8) | Primitive Size |

### Blend (v5)

Size 4 words (16 bytes), alignment 16 bytes.

| Field | Word:bits | Bytes | Width | Type | Encoding / default |
|---|---|---|---|---|---|
| Load Destination | 0:0 | 0 | 1 | bool | default false |
| Blend Shader | 0:1 | 0 | 1 | bool | default false |
| Blend Shader Contains Discard | 0:2 | 0 | 1 | bool | default false |
| Alpha To One | 0:8 | 1 | 1 | bool |  |
| Enable | 0:9 | 1 | 1 | bool | default true |
| sRGB | 0:10 | 1 | 1 | bool | default false |
| Round to FB precision | 0:11 | 1 | 1 | bool | default false |
| Shader PC | 2:0 .. 3:31 | 8-15 | 64 | address |  |
| Equation | 2:[31:0] | 8-11 | 32 | Blend Equation |  |
| Blend Constant | 3:[31:0] | 12-15 | 32 | float |  |

### CRC (v5)

Size 16 words (64 bytes), alignment 64 bytes.

| Field | Word:bits | Bytes | Width | Type | Encoding / default |
|---|---|---|---|---|---|
| Base | 0:0 .. 1:31 | 0-7 | 64 | address |  |
| Row Stride | 2:[31:0] | 8-11 | 32 | uint |  |

### ZS Target (v5)

Size 16 words (64 bytes), alignment 64 bytes.

| Field | Word:bits | Bytes | Width | Type | Encoding / default |
|---|---|---|---|---|---|
| Write Format | 3:[3:0] | 12 | 4 | ZS Format |  |
| Block Format | 3:[5:4] | 12 | 2 | Block Format |  |
| MSAA | 3:[7:6] | 12 | 2 | MSAA | default Single |
| Big Endian | 3:8 | 13 | 1 | bool |  |
| Clean Pixel Write Enable | 3:10 | 13 | 1 | bool |  |
| Preload Format | 3:[31:28] | 15 | 4 | ZS Preload Format |  |
| Base | 4:0 .. 5:31 | 16-23 | 64 | address |  |
| Row Stride | 6:[31:0] | 24-27 | 32 | uint |  |
| Surface Stride | 7:[31:0] | 28-31 | 32 | uint |  |

### AFBC ZS Target (v5)

Size 16 words (64 bytes), alignment 64 bytes.

| Field | Word:bits | Bytes | Width | Type | Encoding / default |
|---|---|---|---|---|---|
| Write Format | 3:[3:0] | 12 | 4 | ZS Format |  |
| Block Format | 3:[5:4] | 12 | 2 | Block Format |  |
| MSAA | 3:[7:6] | 12 | 2 | MSAA | default Single |
| Clean Pixel Write Enable | 3:10 | 13 | 1 | bool |  |
| Header | 4:0 .. 5:31 | 16-23 | 64 | address |  |
| Chunk Size | 7:[11:0] | 28-29 | 12 | uint |  |
| Sparse | 7:16 | 30 | 1 | bool |  |
| Body | 8:0 .. 9:31 | 32-39 | 64 | address |  |
| Body Size | 10:[31:0] | 40-43 | 32 | uint |  |

### S Target (v5)

Size 16 words (64 bytes), alignment 64 bytes.

| Field | Word:bits | Bytes | Width | Type | Encoding / default |
|---|---|---|---|---|---|
| Clean Pixel Write Enable | 3:10 | 13 | 1 | bool |  |
| Write Format | 3:[19:16] | 14 | 4 | S Format |  |
| Block Format | 3:[21:20] | 14 | 2 | Block Format |  |
| MSAA | 3:[23:22] | 14 | 2 | MSAA | default Single |
| Base | 8:0 .. 9:31 | 32-39 | 64 | address |  |
| Row Stride | 10:[31:0] | 40-43 | 32 | uint |  |
| Surface Stride | 11:[31:0] | 44-47 | 32 | uint |  |

### ZS CRC Extension (v5)

Size 16 words (64 bytes), alignment 64 bytes.

| Field | Word:bits | Bytes | Width | Type | Encoding / default |
|---|---|---|---|---|---|
| CRC | 0:0 .. 15:31 | 0-63 | 512 | CRC |  |
| ZS | 0:0 .. 15:31 | 0-63 | 512 | ZS Target |  |
| AFBC ZS | 0:0 .. 15:31 | 0-63 | 512 | AFBC ZS Target |  |
| S | 0:0 .. 15:31 | 0-63 | 512 | S Target |  |

### RT Clear (v5)

Size 4 words (16 bytes).

| Field | Word:bits | Bytes | Width | Type | Encoding / default |
|---|---|---|---|---|---|
| Color 0 | 0:[31:0] | 0-3 | 32 | uint |  |
| Color 1 | 1:[31:0] | 4-7 | 32 | uint |  |
| Color 2 | 2:[31:0] | 8-11 | 32 | uint |  |
| Color 3 | 3:[31:0] | 12-15 | 32 | uint |  |

### RGB Render Target (v5)

Size 16 words (64 bytes), alignment 64 bytes.

| Field | Word:bits | Bytes | Width | Type | Encoding / default |
|---|---|---|---|---|---|
| Internal Buffer Offset | 0:[15:4] | 0-1 | 12 | uint | stored = value >> 4 |
| YUV Enable | 0:24 | 3 | 1 | bool | default false |
| Internal Format | 0:[31:26] | 3 | 6 | Color Buffer Internal Format |  |
| Write Enable | 1:0 | 4 | 1 | bool |  |
| Writeback Format | 1:[7:3] | 4 | 5 | Color Format |  |
| Writeback Endianness | 1:[9:8] | 5 | 2 | RT Endianness |  |
| Writeback Block Format | 1:[11:10] | 5 | 2 | Block Format |  |
| Writeback MSAA | 1:[13:12] | 5 | 2 | MSAA |  |
| sRGB | 1:14 | 5 | 1 | bool |  |
| Dithering Enable | 1:15 | 5 | 1 | bool |  |
| Swizzle | 1:[27:16] | 6-7 | 12 | uint |  |
| Writeback Sampling Mode | 1:[30:29] | 7 | 2 | Downsampling Accumulation Mode |  |
| Clean Pixel Write Enable | 1:31 | 7 | 1 | bool |  |
| Preload Enable | 2:0 | 8 | 1 | bool |  |
| Unload Enable | 2:1 | 8 | 1 | bool |  |
| Preload Format | 2:[7:3] | 8 | 5 | Color Format |  |
| Preload Endianness | 2:[9:8] | 9 | 2 | RT Endianness |  |
| Preload Block Format | 2:[11:10] | 9 | 2 | Block Format |  |
| Preload MSAA | 2:[13:12] | 9 | 2 | MSAA |  |
| Writeback buffer | 8:0 .. 11:31 | 32-47 | 128 | RT Buffer |  |
| Preload buffer | 12:0 .. 15:31 | 48-63 | 128 | RT Buffer |  |
| Clear | 12:0 .. 15:31 | 48-63 | 128 | RT Clear |  |

### YUV Render Target (v5)

Size 12 words (48 bytes), alignment 64 bytes.

| Field | Word:bits | Bytes | Width | Type | Encoding / default |
|---|---|---|---|---|---|
| Internal Buffer Offset | 0:[15:4] | 0-1 | 12 | uint | stored = value >> 4 |
| YUV Enable | 0:24 | 3 | 1 | bool | default true |
| Internal Format | 0:[31:26] | 3 | 6 | Color Buffer Internal Format |  |
| Write Enable | 1:0 | 4 | 1 | bool |  |
| Writeback Format | 1:[7:3] | 4 | 5 | Color Format |  |
| Writeback Endianness | 1:[9:8] | 5 | 2 | RT Endianness |  |
| Writeback Block Format | 1:[11:10] | 5 | 2 | Block Format |  |
| Writeback MSAA | 1:[13:12] | 5 | 2 | MSAA |  |
| sRGB | 1:14 | 5 | 1 | bool |  |
| Dithering Enable | 1:15 | 5 | 1 | bool |  |
| Swizzle | 1:[27:16] | 6-7 | 12 | uint |  |
| Writeback Sampling Mode | 1:[30:29] | 7 | 2 | Downsampling Accumulation Mode |  |
| Clean Pixel Write Enable | 1:31 | 7 | 1 | bool |  |
| Preload Enable | 2:0 | 8 | 1 | bool |  |
| Unload Enable | 2:1 | 8 | 1 | bool |  |
| Preload Format | 2:[7:3] | 8 | 5 | Color Format |  |
| Preload Endianness | 2:[9:8] | 9 | 2 | RT Endianness |  |
| Preload Block Format | 2:[11:10] | 9 | 2 | Block Format |  |
| Preload MSAA | 2:[13:12] | 9 | 2 | MSAA |  |
| Conv K5 | 2:[23:16] | 10 | 8 | uint |  |
| Conv K6 | 2:24 | 11 | 1 | YUV Conv K6 |  |
| Conv K7 Clamp | 2:[26:25] | 11 | 2 | YUV Conv K7 Clamp |  |
| Conv K8 | 2:27 | 11 | 1 | YUV Conv K8 |  |
| Conv Disable | 2:31 | 11 | 1 | bool |  |
| Conv K1 | 3:[7:0] | 12 | 8 | uint |  |
| Conv K2 | 3:[15:8] | 13 | 8 | uint |  |
| Conv K3 | 3:[23:16] | 14 | 8 | uint |  |
| Conv K4 | 3:[31:24] | 15 | 8 | uint |  |
| Plane 0 Base | 4:0 .. 5:31 | 16-23 | 64 | address |  |
| Plane 1 Base | 6:0 .. 7:31 | 24-31 | 64 | address |  |
| Plane 2 Base | 8:0 .. 9:31 | 32-39 | 64 | address |  |
| Plane 0 Stride | 10:[31:0] | 40-43 | 32 | uint |  |
| Plane 1 2 Stride | 11:[31:0] | 44-47 | 32 | uint |  |

### AFBC RGB Render Target (v5)

Size 16 words (64 bytes), alignment 64 bytes.

| Field | Word:bits | Bytes | Width | Type | Encoding / default |
|---|---|---|---|---|---|
| Internal Buffer Offset | 0:[15:4] | 0-1 | 12 | uint | stored = value >> 4 |
| YUV Enable | 0:24 | 3 | 1 | bool | default false |
| Internal Format | 0:[31:26] | 3 | 6 | Color Buffer Internal Format |  |
| Write Enable | 1:0 | 4 | 1 | bool |  |
| Writeback Format | 1:[7:3] | 4 | 5 | Color Format |  |
| Writeback Endianness | 1:[9:8] | 5 | 2 | RT Endianness |  |
| Writeback Block Format | 1:[11:10] | 5 | 2 | Block Format |  |
| Writeback MSAA | 1:[13:12] | 5 | 2 | MSAA |  |
| sRGB | 1:14 | 5 | 1 | bool |  |
| Dithering Enable | 1:15 | 5 | 1 | bool |  |
| Swizzle | 1:[27:16] | 6-7 | 12 | uint |  |
| Writeback Sampling Mode | 1:[30:29] | 7 | 2 | Downsampling Accumulation Mode |  |
| Clean Pixel Write Enable | 1:31 | 7 | 1 | bool |  |
| Header | 4:0 .. 5:31 | 16-23 | 64 | address |  |
| Chunk size | 7:[11:0] | 28-29 | 12 | uint |  |
| Sparse | 7:16 | 30 | 1 | bool | default false |
| YUV Transform | 7:17 | 30 | 1 | bool | default false |
| Body | 8:0 .. 9:31 | 32-39 | 64 | address |  |
| Body Size | 10:[31:0] | 40-43 | 32 | uint |  |
| Clear | 12:0 .. 15:31 | 48-63 | 128 | RT Clear |  |

### Render Target (v5)

Size 16 words (64 bytes), alignment 64 bytes.

| Field | Word:bits | Bytes | Width | Type | Encoding / default |
|---|---|---|---|---|---|
| RGB | 0:0 .. 15:31 | 0-63 | 512 | RGB Render Target |  |
| YUV | 0:0 .. 15:31 | 0-63 | 512 | YUV Render Target |  |
| AFBC RGB | 0:0 .. 15:31 | 0-63 | 512 | AFBC RGB Render Target |  |

### Framebuffer pointer (v5)

Size 2 words (8 bytes).

| Field | Word:bits | Bytes | Width | Type | Encoding / default |
|---|---|---|---|---|---|
| Type | 0:0 | 0 | 1 | bool | default true |
| ZS CRC Extension present | 0:1 | 0 | 1 | bool |  |
| Render target count | 0:[5:2] | 0 | 4 | uint | stored = value - 1 |
| Pointer | 0:6 .. 1:31 | 0-7 | 58 | address | stored = value >> 6 |
