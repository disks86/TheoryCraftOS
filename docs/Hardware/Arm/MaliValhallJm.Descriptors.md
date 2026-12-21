# Mali Valhall (v9, job manager): descriptor reference

Companion of [MaliValhallJm.md](MaliValhallJm.md). Generated from `mesa/src/panfrost/genxml/v9.xml` (Mesa 3a97c266).

Bit positions are absolute within the structure: bit N lives in 32-bit little-endian word N/32 at bit N%32, byte offset
(N/32)*4. "Word:bit" is the same position written as word index and bit. A struct "size" is given in bytes. Bits not covered
by a field must be written as zero. Overlapping fields (same bit range) are alternative interpretations of a union; the one
used depends on another field (for example a type or mode field).

Encodings: "stored as value - 1" means the field holds the value minus one; "stored >> n" means the field holds the address or
size shifted right by n bits (the low n bits of the value must be zero); "stored as log2" means the field holds the base-2
logarithm; "rounded up to n" means the value written must be a multiple of n. "float" fields are IEEE-754 binary32. Fixed-point
LOD fields (ulod, slod) hold the value times 256 (8 fraction bits), unsigned or two's complement.

Pixel Format note: a 22-bit "Pixel Format" field holds an RGB Component Order in bits 11:0, a Format enum value in bits 19:12
and an sRGB flag in bit 20 (YUV formats pack the low bits differently). The full per-format encodings are in
[MaliValhallJm.Formats.md](MaliValhallJm.Formats.md). A 12-bit "Component Swizzle" holds four 3-bit Channel values, the source
for R in bits 2:0, G in 5:3, B in 8:6 and A in 11:9.

## Enumerations

### Attribute Type

| Value | Name |
|------:|------|
| 1 | 1D |
| 2 | 1D POT Divisor |
| 3 | 1D NPOT Divisor |
| 5 | 1D Primitive Index Buffer |
| 6 | Vertex packet |

### Channel

| Value | Name |
|------:|------|
| 0 | R |
| 1 | G |
| 2 | B |
| 3 | A |
| 4 | 0 |
| 5 | 1 |

### Depth Source

| Value | Name |
|------:|------|
| 0 | Minimum |
| 1 | Maximum |
| 2 | Fixed function |
| 3 | Shader |

### Depth Clamp Mode

| Value | Name |
|------:|------|
| 1 | [0, 1] |
| 2 | Bounds |

### Job Type

| Value | Name |
|------:|------|
| 0 | Not started |
| 1 | Null |
| 2 | Write value |
| 3 | Cache flush |
| 4 | Compute |
| 7 | Tiler |
| 9 | Fragment |
| 10 | Indexed vertex |
| 11 | Malloc vertex |
| 12 | Fullscreen |

### Shader stage

| Value | Name |
|------:|------|
| 1 | Compute |
| 2 | Fragment |
| 3 | Vertex |

### Descriptor Type

| Value | Name |
|------:|------|
| 0 | Null |
| 1 | Sampler |
| 2 | Texture |
| 5 | Attribute |
| 7 | Depth/stencil |
| 8 | Shader |
| 9 | Buffer |
| 10 | Plane |

### Buffer Type

| Value | Name |
|------:|------|
| 1 | Simple |
| 2 | Tiler heap |
| 3 | Structure |
| 4 | Vertex packet |

### Draw Mode

| Value | Name |
|------:|------|
| 0 | None |
| 1 | Points |
| 2 | Lines |
| 3 | Lines adjacency |
| 4 | Line strip |
| 5 | Line strip adjacency |
| 6 | Line loop |
| 8 | Triangles |
| 9 | Triangles adjacency |
| 10 | Triangle strip |
| 11 | Triangle strip adjacency |
| 12 | Triangle fan |
| 13 | Polygon |
| 14 | Quads |

### Exception Access

| Value | Name |
|------:|------|
| 0 | None |
| 2 | Execute |
| 1 | Read |
| 3 | Write |

### Func

| Value | Name |
|------:|------|
| 0 | Never |
| 1 | Less |
| 2 | Equal |
| 3 | Lequal |
| 4 | Greater |
| 5 | Not Equal |
| 6 | Gequal |
| 7 | Always |

### Address Mode

| Value | Name |
|------:|------|
| 0 | Flat |
| 1 | Packed |
| 8 | Out of bounds |

### Format

| Value | Name |
|------:|------|
| 1 | ETC2 RGB8 |
| 2 | ETC2 R11 UNORM |
| 3 | ETC2 RGBA8 |
| 4 | ETC2 RG11 UNORM |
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
| 62 | ASTC 2D NARROW |
| 63 | ASTC 3D NARROW |
| 32 | YUV8 |
| 33 | YUVA8 |
| 34 | YUYV8 |
| 35 | VYUY8 |
| 36 | Y8 UV8 422 |
| 37 | Y8 U8 V8 422 |
| 38 | Y8 UV8 420 |
| 39 | Y8 U8 V8 420 |
| 40 | YUV10 A2 |
| 41 | A2 YUV10 |
| 42 | YUYAAYVYAA |
| 43 | Y10U10V10_420 |
| 44 | YUYV10 |
| 45 | VYUY10 |
| 46 | Y10 UV10 422 |
| 47 | Y10 UV10 420 |
| 49 | YUVA16 |
| 50 | YUYV16 |
| 51 | VYUY16 |
| 52 | Y10X6 U10X6V10X6 422 |
| 53 | Y16 UV16 422 |
| 55 | Y16 UV16 420 |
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
| 75 | Z16 UNORM |
| 76 | Z32 |
| 77 | Z24X8 UNORM |
| 78 | X8Z24 |
| 81 | R32 FIXED |
| 82 | RG32 FIXED |
| 83 | RGB32 FIXED |
| 84 | RGBA32 FIXED |
| 89 | R11F G11F B10F |
| 90 | B10F G11F R11F |
| 91 | R9F G9F B9F E5F |
| 92 | E5F B9F G9F R9F |
| 93 | S8 |
| 94 | Snap 4 |
| 95 | Constant |
| 99 | R8 SNORM |
| 100 | R16 SNORM |
| 101 | R32 SNORM |
| 107 | RG8 SNORM |
| 108 | RG16 SNORM |
| 109 | RG32 SNORM |
| 115 | RGB8 SNORM |
| 116 | RGB16 SNORM |
| 117 | RGB32 SNORM |
| 123 | RGBA8 SNORM |
| 124 | RGBA16 SNORM |
| 125 | RGBA32 SNORM |
| 131 | R8UI |
| 132 | R16UI |
| 133 | R32UI |
| 138 | RG4UI |
| 139 | RG8UI |
| 140 | RG16UI |
| 141 | RG32UI |
| 147 | RGB8UI |
| 148 | RGB16UI |
| 149 | RGB32UI |
| 154 | RGBA4UI |
| 155 | RGBA8UI |
| 156 | RGBA16UI |
| 157 | RGBA32UI |
| 163 | R8 UNORM |
| 164 | R16 UNORM |
| 165 | R32 UNORM |
| 167 | R32F |
| 170 | RG4 UNORM |
| 171 | RG8 UNORM |
| 172 | RG16 UNORM |
| 173 | RG32 UNORM |
| 175 | RG32F |
| 179 | RGB8 UNORM |
| 180 | RGB16 UNORM |
| 181 | RGB32 UNORM |
| 183 | RGB32F |
| 186 | RGBA4 UNORM |
| 187 | RGBA8 UNORM |
| 188 | RGBA16 UNORM |
| 189 | RGBA32 UNORM |
| 191 | RGBA32F |
| 195 | R8I |
| 196 | R16I |
| 197 | R32I |
| 199 | R16F |
| 202 | RG4I |
| 203 | RG8I |
| 204 | RG16I |
| 205 | RG32I |
| 207 | RG16F |
| 211 | RGB8I |
| 212 | RGB16I |
| 213 | RGB32I |
| 215 | RGB16F |
| 218 | RGBA4I |
| 219 | RGBA8I |
| 220 | RGBA16I |
| 221 | RGBA32I |
| 223 | RGBA16F |
| 224 | RGB5 A1 AU |
| 225 | RGB5 A1 PU |
| 226 | R5G6B5 AU |
| 227 | R5G6B5 PU |
| 230 | Snap4 V |
| 231 | R32F RTZ |
| 232 | RGBA4 AU |
| 233 | RGBA4 PU |
| 237 | RGBA8 TB |
| 238 | RGB10 A2 TB |
| 239 | RG32F RTZ |
| 240 | Tess Vertex Pack |
| 241 | RGB8 A2 AU |
| 242 | RGB8 A2 PU |
| 247 | RGB32F RTZ |
| 255 | RGBA32F RTZ |

### RGB Component Order

| Value | Name |
|------:|------|
| 0 | RGBA |
| 2 | GRBA |
| 4 | BGRA |
| 8 | ARGB |
| 10 | AGRB |
| 12 | ABGR |
| 16 | RGB1 |
| 18 | GRB1 |
| 20 | BGR1 |
| 24 | 1RGB |
| 26 | 1GRB |
| 28 | 1BGR |
| 226 | RRRR |
| 227 | RRR1 |
| 228 | RRRA |
| 229 | 000A |
| 230 | 0001 |
| 231 | 0000 |
| 232 | Snap4 v9 |
| 233 | Snap4 v10 |
| 234 | Snap4 v11 |
| 235 | Snap4 v12 |
| 236 | Snap4 v13 |
| 237 | Snap4 v14 |
| 238 | Snap4 v15 |
| 239 | Snap4 v16 |
| 240 | R000 |
| 242 | RBGA |

### YUV Swizzle

| Value | Name |
|------:|------|
| 0 | YUVA |
| 1 | YVUA |
| 2 | UYVA |
| 3 | UVYA |
| 4 | VUYA |
| 5 | VYUA |
| 6 | Y00A |
| 7 | YXXA |

### YUV Conversion Mode

| Value | Name |
|------:|------|
| 0 | No Conversion |
| 3 | BT 601 |
| 4 | BT 709 |
| 6 | BT 2020 |

### YUV Writeback Format

| Value | Name |
|------:|------|
| 0 | Y8U8V8 |
| 1 | Y8U8V8A8 |
| 2 | Y8U8Y8V8 |
| 3 | V8Y8U8Y8 |
| 4 | Y8 U8V8 422 |
| 5 | Y8 U8 V8 422 |
| 6 | Y8 U8V8 420 |
| 7 | Y8 U8 V8 420 |
| 8 | Y10U10V10A2 |
| 10 | YUYAAYVYAA |
| 16 | Y10X6U10X6V10X6 |
| 17 | Y10X6U10X6V10X6A10X6 |
| 18 | Y10X6U10X6Y10X6V10X6 |
| 19 | V10X6Y10X6U10X6Y10X6 |
| 20 | Y10X6 U10X6V10X6 422 |
| 22 | Y10X6 U10X6V10X6 420 |

### YUV Cr Siting

| Value | Name |
|------:|------|
| 0 | Co-Sited |
| 1 | Center Y |
| 2 | Center X |
| 3 | Center |
| 4 | One Quarter |
| 5 | Three Quarters |
| 7 | Replicated |

### ASTC 2D Dimension

| Value | Name |
|------:|------|
| 0 | 4 |
| 1 | 5 |
| 2 | 6 |
| 4 | 8 |
| 6 | 10 |
| 7 | 12 |

### ASTC 3D Dimension

| Value | Name |
|------:|------|
| 0 | 4 |
| 1 | 5 |
| 2 | 6 |
| 3 | 3 |

### Pixel Kill

| Value | Name |
|------:|------|
| 0 | Force Early |
| 2 | Weak Early |
| 3 | Force Late |

### Block Format

| Value | Name |
|------:|------|
| 0 | No Write |
| 1 | Tiled U-Interleaved |
| 2 | Linear |
| 12 | AFBC |
| 13 | AFBC Tiled |

### Mipmap Mode

| Value | Name |
|------:|------|
| 0 | Nearest |
| 1 | None |
| 2 | Performance Trilinear |
| 3 | Trilinear |

### LOD Algorithm

| Value | Name |
|------:|------|
| 0 | Isotropic |
| 3 | Anisotropic |

### MSAA

| Value | Name |
|------:|------|
| 0 | Single |
| 1 | Average |
| 2 | Multiple |
| 3 | Layered |

### Index Type

| Value | Name |
|------:|------|
| 0 | None |
| 1 | UINT8 |
| 2 | UINT16 |
| 3 | UINT32 |

### Occlusion Mode

| Value | Name |
|------:|------|
| 0 | Disabled |
| 1 | Predicate |
| 3 | Counter |

### Stencil Op

| Value | Name |
|------:|------|
| 0 | Keep |
| 1 | Replace |
| 2 | Zero |
| 3 | Invert |
| 4 | Incr Wrap |
| 5 | Decr Wrap |
| 6 | Incr Sat |
| 7 | Decr Sat |

### Texture Dimension

| Value | Name |
|------:|------|
| 0 | Cube |
| 1 | 1D |
| 2 | 2D |
| 3 | 3D |
| 4 | 2D Image Crop |

### Wrap Mode

| Value | Name |
|------:|------|
| 8 | Repeat |
| 9 | Clamp to Edge |
| 11 | Clamp to Border |
| 12 | Mirrored Repeat |
| 13 | Mirrored Clamp to Edge |
| 15 | Mirrored Clamp to Border |

### Tile Render Order

| Value | Name |
|------:|------|
| 0 | Z Order |
| 1 | Horizontal |
| 2 | Vertical |
| 5 | Reverse horizontal |
| 6 | Reverse vertical |

### Task Axis

| Value | Name |
|------:|------|
| 0 | X |
| 1 | Y |
| 2 | Z |

### Attribute Frequency

| Value | Name |
|------:|------|
| 0 | Vertex |
| 1 | Instance |

### Blend Operand A

| Value | Name |
|------:|------|
| 1 | Zero |
| 2 | Src |
| 3 | Dest |

### Blend Operand B

| Value | Name |
|------:|------|
| 0 | Src Minus Dest |
| 1 | Src Plus Dest |
| 2 | Src |
| 3 | Dest |

### Blend Operand C

| Value | Name |
|------:|------|
| 1 | Zero |
| 2 | Src |
| 3 | Dest |
| 4 | Src x 2 |
| 5 | Src Alpha |
| 6 | Dest Alpha |
| 7 | Constant |

### Register File Format

| Value | Name |
|------:|------|
| 0 | F16 |
| 1 | F32 |
| 2 | I32 |
| 3 | U32 |
| 4 | I16 |
| 5 | U16 |

### Blend Mode

| Value | Name |
|------:|------|
| 0 | Shader |
| 1 | Opaque |
| 2 | Fixed-Function |
| 3 | Off |

### Point Size Array Format

| Value | Name |
|------:|------|
| 0 | None |
| 2 | FP16 |
| 3 | FP32 |

### Plane Type

| Value | Name |
|------:|------|
| 0 | Null |
| 1 | Generic |
| 4 | ASTC 2D |
| 5 | ASTC 3D |
| 6 | AFBC |
| 8 | Chroma 2p |

### Clump Ordering

| Value | Name |
|------:|------|
| 1 | Tiled U-Interleaved |
| 2 | Linear |

### Clump Format

| Value | Name |
|------:|------|
| 0 | RAW8 |
| 1 | RAW16 |
| 2 | RAW32 |
| 3 | RAW64 |
| 4 | RAW128 |
| 8 | RAW24 |
| 9 | RAW48 |
| 10 | RAW96 |
| 16 | D32X32 |
| 17 | X32D32 |
| 18 | X32S8X24 |
| 19 | X24S8X32 |
| 20 | X24S8 |
| 21 | S8X24 |
| 22 | S8 |
| 24 | L4A4 |
| 25 | L8A8 |
| 26 | A8 |
| 32 | ETC2 RGB8 |
| 33 | ETC2 R11 UNORM |
| 34 | ETC2 R11 SNORM |
| 35 | ETC2 RG11 UNORM |
| 36 | ETC2 RG11 SNORM |
| 37 | ETC2 RGBA8 |
| 38 | ETC2 RGB8A1 |
| 48 | BC1 UNORM |
| 49 | BC2 UNORM |
| 50 | BC3 UNORM |
| 51 | BC4 UNORM |
| 52 | BC4 SNORM |
| 53 | BC5 UNORM |
| 54 | BC5 SNORM |
| 55 | BC6H UF16 |
| 56 | BC6H SF16 |
| 57 | BC7 UNORM |
| 64 | Y8 UV8 422 |
| 65 | Y10 UV10 422 |
| 67 | Y16 UV16 422 |
| 72 | Y8 UV8 420 |
| 73 | Y10 UV10 420 |
| 75 | Y16 UV16 420 |
| 76 | YUV420 10x6 |
| 120 | RAW10 |
| 121 | RAW12 |
| 124 | R8G8B8G8 |
| 125 | G8R8G8B8 |

### AFBC Superblock Size

| Value | Name |
|------:|------|
| 0 | 16x16 |
| 1 | 32x8 |
| 2 | 64x4 |

### AFBC Compression Mode

| Value | Name |
|------:|------|
| 0 | R8 |
| 3 | R8G8 |
| 4 | R5G6B5 |
| 5 | R4G4B4A4 |
| 6 | R5G5B5A1 |
| 9 | R8G8B8 |
| 10 | R8G8B8A8 |
| 11 | R10G10B10A2 |
| 12 | R11G11B10 |
| 14 | S8 |
| 15 | X24S8 |
| 32 | YUV420 6c8 |
| 34 | YUV420 2c8 |
| 35 | YUV420 1c8 |
| 37 | YUV422 4c8 |
| 38 | YUV422 2c8 |
| 39 | YUV422 1c8 |
| 40 | YUV420 6c10 |
| 42 | YUV420 2c10 |
| 43 | YUV420 1c10 |
| 45 | YUV422 4c10 |
| 46 | YUV422 2c10 |
| 47 | YUV422 1c10 |

### Shader Register Allocation

| Value | Name |
|------:|------|
| 0 | 64 Per Thread |
| 2 | 32 Per Thread |

### Flush to zero mode

| Value | Name |
|------:|------|
| 0 | Preserve subnormals |
| 1 | DX11 |
| 2 | Always |
| 3 | Abrupt |

### Coverage bitmask type

| Value | Name |
|------:|------|
| 0 | DX |
| 1 | GL |

### Warp limit

| Value | Name |
|------:|------|
| 0 | Full |
| 1 | Half |
| 2 | One-quarter |
| 3 | One-height |

### Color Buffer Internal Format

| Value | Name |
|------:|------|
| 0 | Raw Value |
| 1 | R8G8B8A8 |
| 2 | R10G10B10A2 |
| 3 | R8G8B8A2 |
| 4 | R4G4B4A4 |
| 5 | R5G6B5A0 |
| 6 | R5G5B5A1 |
| 16 | R16F |
| 17 | RG16F |
| 18 | RGBA16F |
| 20 | RG11F_B10F |
| 32 | RAW8 |
| 33 | RAW16 |
| 34 | RAW32 |
| 35 | RAW64 |
| 36 | RAW128 |

### Color Format

| Value | Name |
|------:|------|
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

### Float Color Format

| Value | Name |
|------:|------|
| 0 | RAW8 |
| 1 | RAW16 |
| 2 | RAW24 |
| 3 | RAW32 |
| 4 | RAW48 |
| 5 | RAW64 |
| 6 | RAW96 |
| 7 | RAW128 |
| 16 | R16F |
| 17 | RG16F |
| 18 | RGB16F |
| 19 | RGBA16F |
| 20 | RG11F_B10F |

### Downsampling Accumulation Mode

| Value | Name |
|------:|------|
| 0 | Unsigned normalized integer |
| 1 | Signed normalized integer |

### Sample Layout

| Value | Name |
|------:|------|
| 0 | Ordered 4x Grid |
| 1 | Rotated 4x Grid |
| 2 | D3D 8x Grid |
| 3 | D3D 16x Grid |

### ZS Format

| Value | Name |
|------:|------|
| 1 | D16 |
| 2 | D24 |
| 4 | D24X8 |
| 5 | D24S8 |
| 14 | D32 |

### ZS Preload Format

| Value | Name |
|------:|------|
| 4 | D32_S8X24 |

### S Format

| Value | Name |
|------:|------|
| 1 | S8 |
| 4 | X24S8 |

### Tie-Break Rule

| Value | Name |
|------:|------|
| 0 | 0_IN_180_OUT |
| 1 | 0_OUT_180_IN |
| 2 | MINUS_180_IN_0_OUT |
| 3 | MINUS_180_OUT_0_IN |
| 4 | 90_IN_270_OUT |
| 5 | 90_OUT_270_IN |
| 6 | MINUS_90_IN_90_OUT |
| 7 | MINUS_90_OUT_90_IN |

### Sample Pattern

| Value | Name |
|------:|------|
| 0 | Single-sampled |
| 1 | Ordered 4x Grid |
| 2 | Rotated 4x Grid |
| 3 | D3D 8x Grid |
| 4 | D3D 16x Grid |

### Z Internal Format

| Value | Name |
|------:|------|
| 0 | D16 |
| 1 | D24 |
| 2 | D32 |

### Pre Post Frame Shader Mode

| Value | Name |
|------:|------|
| 0 | Never |
| 1 | Always |
| 2 | Intersect |
| 3 | Early ZS always |

### Downscale

| Value | Name |
|------:|------|
| 0 | None |
| 1 | 2x |
| 2 | 4x |

### YUV Conv K6

| Value | Name |
|------:|------|
| 0 | 0 |
| 1 | 16 |

### YUV Conv K7 Clamp

| Value | Name |
|------:|------|
| 0 | MINUS_128_TO_127 |
| 1 | MINUS_112_TO_111 |
| 2 | 0_TO_255 |
| 3 | 16_TO_239 |

### YUV Conv K8

| Value | Name |
|------:|------|
| 0 | 220 |
| 1 | 256 |

### Chunk Size

| Value | Name |
|------:|------|
| 0 | 256 KiB |
| 1 | 512 KiB |
| 2 | 1 MiB |
| 3 | 2 MiB |

### Chunk Partition

| Value | Name |
|------:|------|
| 0 | Dynamic |
| 1 | Static 25% |
| 2 | Static 50% |
| 3 | Static 75% |

### Write Value Type

| Value | Name |
|------:|------|
| 1 | Cycle Counter |
| 2 | System Timestamp |
| 3 | Zero |
| 4 | Immediate 8 |
| 5 | Immediate 16 |
| 6 | Immediate 32 |
| 7 | Immediate 64 |

## Structures

### Descriptor Header

size 4 bytes, alignment 32 bytes.

| Field | Word:bit | Bits (abs) | Width | Type | Encoding / default |
|-------|----------|-----------|------:|------|--------------------|
| Type | 0:0 | 0..3 | 4 | [Descriptor Type](#descriptor-type) | default Null |
| Ignore | 0:4 | 4..31 | 28 | uint |  |

### Null Descriptor

size 32 bytes, alignment 32 bytes.

| Field | Word:bit | Bits (abs) | Width | Type | Encoding / default |
|-------|----------|-----------|------:|------|--------------------|
| Type | 0:0 | 0..3 | 4 | [Descriptor Type](#descriptor-type) | default Null |

### Attribute

size 32 bytes, alignment 32 bytes.

| Field | Word:bit | Bits (abs) | Width | Type | Encoding / default |
|-------|----------|-----------|------:|------|--------------------|
| Type | 0:0 | 0..3 | 4 | [Descriptor Type](#descriptor-type) | default Attribute |
| Attribute type | 0:4 | 4..7 | 4 | [Attribute Type](#attribute-type) |  |
| Offset enable | 0:8 | 8..8 | 1 | bool |  |
| Format | 0:10 | 10..31 | 22 | Pixel Format | see Pixel Format note |
| Table | 1:0 | 32..37 | 6 | uint |  |
| Frequency | 1:6 | 38..39 | 2 | [Attribute Frequency](#attribute-frequency) |  |
| Divisor R | 1:24 | 56..60 | 5 | uint |  |
| Divisor E | 1:29 | 61..61 | 1 | uint |  |
| Offset | 2:0 | 64..95 | 32 | int |  |
| Buffer index | 3:0 | 96..127 | 32 | uint |  |
| Stride | 4:0 | 128..159 | 32 | uint |  |
| Attribute stride | 4:0 | 128..143 | 16 | uint |  |
| Packet stride | 4:16 | 144..159 | 16 | uint |  |
| Divisor D | 5:0 | 160..191 | 32 | uint |  |

### Blend Function

size 2 bytes, only used embedded in other structures.

| Field | Word:bit | Bits (abs) | Width | Type | Encoding / default |
|-------|----------|-----------|------:|------|--------------------|
| A | 0:0 | 0..1 | 2 | [Blend Operand A](#blend-operand-a) |  |
| Negate A | 0:3 | 3..3 | 1 | bool |  |
| B | 0:4 | 4..5 | 2 | [Blend Operand B](#blend-operand-b) |  |
| Negate B | 0:7 | 7..7 | 1 | bool |  |
| C | 0:8 | 8..10 | 3 | [Blend Operand C](#blend-operand-c) |  |
| Invert C | 0:11 | 11..11 | 1 | bool |  |

### Blend Equation

size 4 bytes.

| Field | Word:bit | Bits (abs) | Width | Type | Encoding / default |
|-------|----------|-----------|------:|------|--------------------|
| RGB | 0:0 | 0..11 | 12 | [Blend Function](#blend-function) |  |
| Alpha | 0:12 | 12..23 | 12 | [Blend Function](#blend-function) |  |
| Color Mask | 0:28 | 28..31 | 4 | uint |  |

### Blend Shader

size 8 bytes.

| Field | Word:bit | Bits (abs) | Width | Type | Encoding / default |
|-------|----------|-----------|------:|------|--------------------|
| PC | 1:4 | 36..63 | 28 | uint | stored >> 4 (value must be 16-aligned) |

### Internal Conversion

size 4 bytes, alignment 4 bytes.

| Field | Word:bit | Bits (abs) | Width | Type | Encoding / default |
|-------|----------|-----------|------:|------|--------------------|
| Memory Format | 0:0 | 0..21 | 22 | Pixel Format | see Pixel Format note |
| Raw | 0:22 | 22..22 | 1 | bool |  |

### Blend Fixed-Function

size 8 bytes.

| Field | Word:bit | Bits (abs) | Width | Type | Encoding / default |
|-------|----------|-----------|------:|------|--------------------|
| Num Comps | 0:3 | 3..4 | 2 | uint | stored as value - 1; default 1 |
| RT | 0:16 | 16..19 | 4 | uint | MALI_BIFROST_BLEND_MAX_RT = 8 |
| Conversion | 1:0 | 32..63 | 32 | [Internal Conversion](#internal-conversion) |  |

### Internal Blend

size 8 bytes, alignment 8 bytes.

| Field | Word:bit | Bits (abs) | Width | Type | Encoding / default |
|-------|----------|-----------|------:|------|--------------------|
| Mode | 0:0 | 0..1 | 2 | [Blend Mode](#blend-mode) |  |
| Shader | 0:0 | 0..63 | 64 | [Blend Shader](#blend-shader) |  |
| Fixed-Function | 0:0 | 0..63 | 64 | [Blend Fixed-Function](#blend-fixed-function) |  |

### Blend

size 16 bytes, alignment 16 bytes.

| Field | Word:bit | Bits (abs) | Width | Type | Encoding / default |
|-------|----------|-----------|------:|------|--------------------|
| Load Destination | 0:0 | 0..0 | 1 | bool | default false |
| Alpha To One | 0:8 | 8..8 | 1 | bool |  |
| Enable | 0:9 | 9..9 | 1 | bool | default true |
| sRGB | 0:10 | 10..10 | 1 | bool | default false |
| Round to FB precision | 0:11 | 11..11 | 1 | bool | default false |
| Blend Constant | 0:16 | 16..31 | 16 | uint |  |
| Equation | 1:0 | 32..63 | 32 | [Blend Equation](#blend-equation) |  |
| Internal | 2:0 | 64..127 | 64 | [Internal Blend](#internal-blend) |  |

### Buffer

size 32 bytes, alignment 32 bytes.

| Field | Word:bit | Bits (abs) | Width | Type | Encoding / default |
|-------|----------|-----------|------:|------|--------------------|
| Type | 0:0 | 0..3 | 4 | [Descriptor Type](#descriptor-type) | default Buffer |
| Buffer type | 0:4 | 4..7 | 4 | [Buffer Type](#buffer-type) | default Simple |
| Size | 1:0 | 32..63 | 32 | uint |  |
| Address | 2:0 | 64..127 | 64 | address |  |
| Stride | 4:0 | 128..159 | 32 | uint |  |
| Packet stride | 4:0 | 128..143 | 16 | uint | stored >> 6 (value must be 64-aligned) |
| Attribute stride | 4:16 | 144..159 | 16 | uint |  |
| Conversion | 7:0 | 224..255 | 32 | [Internal Conversion](#internal-conversion) |  |

### Primitive

size 16 bytes.

| Field | Word:bit | Bits (abs) | Width | Type | Encoding / default |
|-------|----------|-----------|------:|------|--------------------|
| Draw mode | 0:0 | 0..7 | 8 | [Draw Mode](#draw-mode) | default None |
| Index type | 0:8 | 8..10 | 3 | [Index Type](#index-type) | default None |
| Point size array format | 0:11 | 11..12 | 2 | [Point Size Array Format](#point-size-array-format) |  |
| Primitive Index Enable | 0:13 | 13..13 | 1 | bool |  |
| Primitive Index Override | 0:14 | 14..14 | 1 | bool |  |
| Allow rotating primitives | 0:15 | 15..15 | 1 | bool | default true |
| Low Depth Cull | 0:16 | 16..16 | 1 | bool | default true |
| High Depth Cull | 0:17 | 17..17 | 1 | bool | default true |
| Secondary Shader | 0:18 | 18..18 | 1 | bool |  |
| Primitive restart | 0:19 | 19..19 | 1 | bool |  |
| Layer index enable | 0:20 | 20..20 | 1 | bool |  |
| Scissor array enable | 0:21 | 21..21 | 1 | bool |  |
| Base vertex offset | 1:0 | 32..63 | 32 | int |  |
| Instance offset | 2:0 | 64..95 | 32 | uint |  |
| Index count | 3:0 | 96..127 | 32 | uint |  |

### Sampler

size 32 bytes, alignment 32 bytes.

| Field | Word:bit | Bits (abs) | Width | Type | Encoding / default |
|-------|----------|-----------|------:|------|--------------------|
| Type | 0:0 | 0..3 | 4 | [Descriptor Type](#descriptor-type) | default Sampler |
| Wrap Mode R | 0:8 | 8..11 | 4 | [Wrap Mode](#wrap-mode) | default Clamp to Edge |
| Wrap Mode T | 0:12 | 12..15 | 4 | [Wrap Mode](#wrap-mode) | default Clamp to Edge |
| Wrap Mode S | 0:16 | 16..19 | 4 | [Wrap Mode](#wrap-mode) | default Clamp to Edge |
| Round to nearest even | 0:21 | 21..21 | 1 | bool | default true |
| sRGB override | 0:22 | 22..22 | 1 | bool | default false |
| Seamless Cube Map | 0:23 | 23..23 | 1 | bool | default true |
| Clamp integer coordinates | 0:24 | 24..24 | 1 | bool |  |
| Normalized Coordinates | 0:25 | 25..25 | 1 | bool | default true |
| Clamp integer array indices | 0:26 | 26..26 | 1 | bool | default true |
| Minify nearest | 0:27 | 27..27 | 1 | bool | default false |
| Magnify nearest | 0:28 | 28..28 | 1 | bool | default false |
| Magnify cutoff | 0:29 | 29..29 | 1 | bool | default false |
| Mipmap Mode | 0:30 | 30..31 | 2 | [Mipmap Mode](#mipmap-mode) | default Nearest |
| Minimum LOD | 1:0 | 32..44 | 13 | ulod | unsigned fixed point, 8 fraction bits; default 0 |
| Compare Function | 1:13 | 45..47 | 3 | [Func](#func) | default Never |
| Maximum LOD | 1:16 | 48..60 | 13 | ulod | unsigned fixed point, 8 fraction bits; default 0 |
| LOD bias | 2:0 | 64..79 | 16 | slod | signed fixed point, 8 fraction bits; default 0 |
| Maximum anisotropy | 2:16 | 80..84 | 5 | uint | stored as value - 1; default 1 |
| LOD algorithm | 2:24 | 88..89 | 2 | [LOD Algorithm](#lod-algorithm) | default Isotropic |
| Border Color R | 4:0 | 128..159 | 32 | uint/float | raw 32 bits, uint or fp32; default 0.0 |
| Border Color G | 5:0 | 160..191 | 32 | uint/float | raw 32 bits, uint or fp32; default 0.0 |
| Border Color B | 6:0 | 192..223 | 32 | uint/float | raw 32 bits, uint or fp32; default 0.0 |
| Border Color A | 7:0 | 224..255 | 32 | uint/float | raw 32 bits, uint or fp32; default 0.0 |

### Texture

size 32 bytes, alignment 32 bytes.

| Field | Word:bit | Bits (abs) | Width | Type | Encoding / default |
|-------|----------|-----------|------:|------|--------------------|
| Type | 0:0 | 0..3 | 4 | [Descriptor Type](#descriptor-type) | default Texture |
| Dimension | 0:4 | 4..6 | 3 | [Texture Dimension](#texture-dimension) |  |
| Sample corner position | 0:8 | 8..8 | 1 | bool | default false |
| Normalize coordinates | 0:9 | 9..9 | 1 | bool | default false |
| Format | 0:10 | 10..31 | 22 | Pixel Format | see Pixel Format note |
| Width | 1:0 | 32..47 | 16 | uint | stored as value - 1 |
| Height | 1:16 | 48..63 | 16 | uint | stored as value - 1 |
| Swizzle | 2:0 | 64..75 | 12 | Component Swizzle | 4 x 3-bit Channel |
| Texel interleave | 2:12 | 76..76 | 1 | bool |  |
| Levels | 2:16 | 80..84 | 5 | uint | stored as value - 1; default 1 |
| Minimum level | 2:24 | 88..92 | 5 | uint |  |
| Minimum LOD | 3:0 | 96..108 | 13 | ulod | unsigned fixed point, 8 fraction bits; default 0 |
| Sample count | 3:13 | 109..111 | 3 | uint | stored as log2(value); default 1 |
| Maximum LOD | 3:16 | 112..124 | 13 | ulod | unsigned fixed point, 8 fraction bits; default 0 |
| Surfaces | 4:0 | 128..191 | 64 | address |  |
| Array size | 6:0 | 192..207 | 16 | uint | stored as value - 1; default 1 |
| Depth | 7:0 | 224..239 | 16 | uint | stored as value - 1; default 1 |

### Plane Header

size 4 bytes, alignment 32 bytes.

| Field | Word:bit | Bits (abs) | Width | Type | Encoding / default |
|-------|----------|-----------|------:|------|--------------------|
| Type | 0:0 | 0..3 | 4 | [Descriptor Type](#descriptor-type) | default Plane |
| Plane type | 0:4 | 4..7 | 4 | [Plane Type](#plane-type) | default Null |
| Ignore | 0:8 | 8..31 | 24 | uint |  |

### Null Plane

size 32 bytes, alignment 32 bytes.

| Field | Word:bit | Bits (abs) | Width | Type | Encoding / default |
|-------|----------|-----------|------:|------|--------------------|
| Type | 0:0 | 0..3 | 4 | [Descriptor Type](#descriptor-type) | default Plane |
| Plane type | 0:4 | 4..7 | 4 | [Plane Type](#plane-type) | default Null |

### Generic Plane

size 32 bytes, alignment 32 bytes.

| Field | Word:bit | Bits (abs) | Width | Type | Encoding / default |
|-------|----------|-----------|------:|------|--------------------|
| Type | 0:0 | 0..3 | 4 | [Descriptor Type](#descriptor-type) | default Plane |
| Plane type | 0:4 | 4..7 | 4 | [Plane Type](#plane-type) | default Generic |
| Clump ordering | 0:8 | 8..11 | 4 | [Clump Ordering](#clump-ordering) |  |
| Clump format | 0:24 | 24..31 | 8 | [Clump Format](#clump-format) |  |
| Size | 1:0 | 32..63 | 32 | uint |  |
| Pointer | 2:0 | 64..127 | 64 | address |  |
| Row stride | 4:0 | 128..159 | 32 | uint |  |
| Slice stride | 6:0 | 192..223 | 32 | uint |  |

### ASTC 2D Plane

size 32 bytes, alignment 32 bytes.

| Field | Word:bit | Bits (abs) | Width | Type | Encoding / default |
|-------|----------|-----------|------:|------|--------------------|
| Type | 0:0 | 0..3 | 4 | [Descriptor Type](#descriptor-type) | default Plane |
| Plane type | 0:4 | 4..7 | 4 | [Plane Type](#plane-type) | default ASTC 2D |
| Clump ordering | 0:8 | 8..11 | 4 | [Clump Ordering](#clump-ordering) |  |
| Decode HDR | 0:24 | 24..24 | 1 | bool |  |
| Decode Wide | 0:25 | 25..25 | 1 | bool |  |
| Block width | 0:26 | 26..28 | 3 | [ASTC 2D Dimension](#astc-2d-dimension) |  |
| Block height | 0:29 | 29..31 | 3 | [ASTC 2D Dimension](#astc-2d-dimension) |  |
| Size | 1:0 | 32..63 | 32 | uint |  |
| Pointer | 2:0 | 64..127 | 64 | address |  |
| Row stride | 4:0 | 128..159 | 32 | uint |  |
| Slice stride | 6:0 | 192..223 | 32 | uint |  |

### ASTC 3D Plane

size 32 bytes, alignment 32 bytes.

| Field | Word:bit | Bits (abs) | Width | Type | Encoding / default |
|-------|----------|-----------|------:|------|--------------------|
| Type | 0:0 | 0..3 | 4 | [Descriptor Type](#descriptor-type) | default Plane |
| Plane type | 0:4 | 4..7 | 4 | [Plane Type](#plane-type) | default ASTC 3D |
| Clump ordering | 0:8 | 8..11 | 4 | [Clump Ordering](#clump-ordering) |  |
| Decode HDR | 0:24 | 24..24 | 1 | bool |  |
| Decode Wide | 0:25 | 25..25 | 1 | bool |  |
| Block width | 0:26 | 26..27 | 2 | [ASTC 3D Dimension](#astc-3d-dimension) |  |
| Block height | 0:28 | 28..29 | 2 | [ASTC 3D Dimension](#astc-3d-dimension) |  |
| Block depth | 0:30 | 30..31 | 2 | [ASTC 3D Dimension](#astc-3d-dimension) |  |
| Size | 1:0 | 32..63 | 32 | uint |  |
| Pointer | 2:0 | 64..127 | 64 | address |  |
| Row stride | 4:0 | 128..159 | 32 | uint |  |
| Slice stride | 6:0 | 192..223 | 32 | uint |  |

### AFBC Plane

size 32 bytes, alignment 32 bytes.

| Field | Word:bit | Bits (abs) | Width | Type | Encoding / default |
|-------|----------|-----------|------:|------|--------------------|
| Type | 0:0 | 0..3 | 4 | [Descriptor Type](#descriptor-type) | default Plane |
| Plane type | 0:4 | 4..7 | 4 | [Plane Type](#plane-type) | default AFBC |
| Superblock size | 0:8 | 8..10 | 3 | [AFBC Superblock Size](#afbc-superblock-size) |  |
| YTR | 0:16 | 16..16 | 1 | bool |  |
| Split block | 0:17 | 17..17 | 1 | bool |  |
| Alpha hint | 0:18 | 18..18 | 1 | bool |  |
| Tiled header | 0:19 | 19..19 | 1 | bool |  |
| Prefetch | 0:20 | 20..20 | 1 | bool |  |
| Compression mode | 0:26 | 26..31 | 6 | [AFBC Compression Mode](#afbc-compression-mode) |  |
| Size | 1:0 | 32..63 | 32 | uint |  |
| Pointer | 2:0 | 64..127 | 64 | address |  |
| Header row stride | 4:0 | 128..159 | 32 | uint |  |
| Header slice size | 5:0 | 160..191 | 32 | uint |  |
| Header slice stride | 6:0 | 192..223 | 32 | uint |  |

### Chroma 2p Plane

size 32 bytes, alignment 32 bytes.

| Field | Word:bit | Bits (abs) | Width | Type | Encoding / default |
|-------|----------|-----------|------:|------|--------------------|
| Type | 0:0 | 0..3 | 4 | [Descriptor Type](#descriptor-type) | default Plane |
| Plane type | 0:4 | 4..7 | 4 | [Plane Type](#plane-type) | default Chroma 2p |
| Clump ordering | 0:8 | 8..11 | 4 | [Clump Ordering](#clump-ordering) |  |
| Clump format | 0:24 | 24..31 | 8 | [Clump Format](#clump-format) |  |
| Size | 1:0 | 32..63 | 32 | uint |  |
| Pointer | 2:0 | 64..127 | 64 | address |  |
| Row stride | 4:0 | 128..159 | 32 | uint |  |
| Secondary Pointer | 6:0 | 192..255 | 64 | address |  |

### Preload

size 4 bytes.

| Field | Word:bit | Bits (abs) | Width | Type | Encoding / default |
|-------|----------|-----------|------:|------|--------------------|
| R48-R63 | 0:0 | 0..15 | 16 | hex |  |
| R55 | 0:7 | 7..7 | 1 | bool |  |
| R56 | 0:8 | 8..8 | 1 | bool |  |
| R57 | 0:9 | 9..9 | 1 | bool |  |
| R58 | 0:10 | 10..10 | 1 | bool |  |
| R59 | 0:11 | 11..11 | 1 | bool |  |
| R60 | 0:12 | 12..12 | 1 | bool |  |
| R61 | 0:13 | 13..13 | 1 | bool |  |
| R62 | 0:14 | 14..14 | 1 | bool |  |
| R63 | 0:15 | 15..15 | 1 | bool |  |

### Shader Program

size 32 bytes, alignment 32 bytes.

| Field | Word:bit | Bits (abs) | Width | Type | Encoding / default |
|-------|----------|-----------|------:|------|--------------------|
| Type | 0:0 | 0..3 | 4 | [Descriptor Type](#descriptor-type) | default Shader |
| Stage | 0:4 | 4..7 | 4 | [Shader stage](#shader-stage) |  |
| Fragment coverage bitmask type | 0:8 | 8..8 | 1 | [Coverage bitmask type](#coverage-bitmask-type) |  |
| Vertex warp limit | 0:8 | 8..9 | 2 | [Warp limit](#warp-limit) |  |
| Suppress NaN | 0:16 | 16..16 | 1 | bool |  |
| Flush to zero mode | 0:17 | 17..18 | 2 | [Flush to zero mode](#flush-to-zero-mode) |  |
| Suppress Inf | 0:19 | 19..19 | 1 | bool |  |
| Requires helper threads | 0:28 | 28..28 | 1 | bool |  |
| Shader contains JUMP_EX | 0:29 | 29..29 | 1 | bool |  |
| Register allocation | 0:30 | 30..31 | 2 | [Shader Register Allocation](#shader-register-allocation) |  |
| Preload | 1:0 | 32..47 | 16 | [Preload](#preload) |  |
| Binary | 2:0 | 64..127 | 64 | address |  |

### Scissor

size 8 bytes.

| Field | Word:bit | Bits (abs) | Width | Type | Encoding / default |
|-------|----------|-----------|------:|------|--------------------|
| Scissor Minimum X | 0:0 | 0..15 | 16 | uint |  |
| Scissor Minimum Y | 0:16 | 16..31 | 16 | uint |  |
| Scissor Maximum X | 1:0 | 32..47 | 16 | uint |  |
| Scissor Maximum Y | 1:16 | 48..63 | 16 | uint |  |

### Local Storage

size 32 bytes, alignment 64 bytes.

| Field | Word:bit | Bits (abs) | Width | Type | Encoding / default |
|-------|----------|-----------|------:|------|--------------------|
| TLS Size | 0:0 | 0..4 | 5 | uint |  |
| WLS Instances | 1:0 | 32..36 | 5 | uint | stored as log2(value); No Workgroup Mem = 0x80000000; default MALI_LOCAL_STORAGE_NO_WORKGROUP_MEM |
| WLS Size Base | 1:5 | 37..38 | 2 | uint |  |
| WLS Size Scale | 1:8 | 40..44 | 5 | uint |  |
| TLS Base Pointer | 2:0 | 64..111 | 48 | address |  |
| TLS Address Mode | 3:28 | 124..127 | 4 | [Address Mode](#address-mode) |  |
| WLS Base Pointer | 4:0 | 128..191 | 64 | address |  |

### RT Buffer

size 16 bytes.

| Field | Word:bit | Bits (abs) | Width | Type | Encoding / default |
|-------|----------|-----------|------:|------|--------------------|
| Base | 0:0 | 0..63 | 64 | address |  |
| Row Stride | 2:0 | 64..95 | 32 | uint |  |
| Surface Stride | 3:0 | 96..127 | 32 | uint |  |

### Framebuffer Parameters

size 64 bytes, alignment 64 bytes.

| Field | Word:bit | Bits (abs) | Width | Type | Encoding / default |
|-------|----------|-----------|------:|------|--------------------|
| Pre Frame 0 | 0:0 | 0..2 | 3 | [Pre Post Frame Shader Mode](#pre-post-frame-shader-mode) |  |
| Pre Frame 1 | 0:3 | 3..5 | 3 | [Pre Post Frame Shader Mode](#pre-post-frame-shader-mode) |  |
| Post Frame | 0:6 | 6..8 | 3 | [Pre Post Frame Shader Mode](#pre-post-frame-shader-mode) |  |
| Downscale geometry | 0:9 | 9..10 | 2 | [Downscale](#downscale) |  |
| Internal layer index | 0:24 | 24..31 | 8 | uint |  |
| Frame argument | 2:0 | 64..127 | 64 | hex |  |
| Sample Locations | 4:0 | 128..191 | 64 | address |  |
| Frame Shader DCDs | 6:0 | 192..255 | 64 | address |  |
| Width | 8:0 | 256..271 | 16 | uint | stored as value - 1 |
| Height | 8:16 | 272..287 | 16 | uint | stored as value - 1 |
| Bound Min X | 9:0 | 288..303 | 16 | uint |  |
| Bound Min Y | 9:16 | 304..319 | 16 | uint |  |
| Bound Max X | 10:0 | 320..335 | 16 | uint |  |
| Bound Max Y | 10:16 | 336..351 | 16 | uint |  |
| Sample Count | 11:0 | 352..354 | 3 | uint | stored as log2(value); default 1 |
| Sample Pattern | 11:3 | 355..357 | 3 | [Sample Pattern](#sample-pattern) |  |
| Tie-Break Rule | 11:6 | 358..360 | 3 | [Tie-Break Rule](#tie-break-rule) |  |
| Effective Tile Size | 11:9 | 361..364 | 4 | uint | stored as log2(value) |
| First provoking vertex | 11:14 | 366..366 | 1 | bool |  |
| Point sprite coord origin max Y | 11:15 | 367..367 | 1 | bool | default true |
| Blend suppress Inf | 11:16 | 368..368 | 1 | bool |  |
| Blend suppress NaN | 11:17 | 369..369 | 1 | bool |  |
| Blend suppress denorm | 11:18 | 370..370 | 1 | bool |  |
| Render Target Count | 11:19 | 371..374 | 4 | uint | stored as value - 1 |
| Color Buffer Allocation | 11:24 | 376..383 | 8 | uint | stored >> 10 (value must be 1024-aligned) |
| S Clear | 12:0 | 384..391 | 8 | uint |  |
| S Write Enable | 12:8 | 392..392 | 1 | bool |  |
| S Preload Enable | 12:9 | 393..393 | 1 | bool |  |
| S Unload Enable | 12:10 | 394..394 | 1 | bool |  |
| Z Internal Format | 12:16 | 400..401 | 2 | [Z Internal Format](#z-internal-format) |  |
| Z Write Enable | 12:18 | 402..402 | 1 | bool |  |
| Z Preload Enable | 12:19 | 403..403 | 1 | bool |  |
| Z Unload Enable | 12:20 | 404..404 | 1 | bool |  |
| Has ZS CRC Extension | 12:21 | 405..405 | 1 | bool |  |
| Empty Tile Read Enable | 12:28 | 412..412 | 1 | bool |  |
| Empty Tile Write Enable | 12:29 | 413..413 | 1 | bool |  |
| CRC Read Enable | 12:30 | 414..414 | 1 | bool |  |
| CRC Write Enable | 12:31 | 415..415 | 1 | bool |  |
| Z Clear | 13:0 | 416..447 | 32 | float | IEEE fp32 |
| Tiler | 14:0 | 448..511 | 64 | address |  |

### CRC

size 64 bytes, alignment 64 bytes.

| Field | Word:bit | Bits (abs) | Width | Type | Encoding / default |
|-------|----------|-----------|------:|------|--------------------|
| Render Target | 0:13 | 13..15 | 3 | uint |  |
| Row Stride | 1:0 | 32..63 | 32 | uint |  |
| Clear Color | 2:0 | 64..127 | 64 | hex |  |
| Base | 4:0 | 128..191 | 64 | address |  |

### ZS Target

size 64 bytes, alignment 64 bytes.

| Field | Word:bit | Bits (abs) | Width | Type | Encoding / default |
|-------|----------|-----------|------:|------|--------------------|
| Write Format | 0:0 | 0..3 | 4 | [ZS Format](#zs-format) |  |
| Block Format | 0:4 | 4..7 | 4 | [Block Format](#block-format) |  |
| MSAA | 0:8 | 8..9 | 2 | [MSAA](#msaa) | default Single |
| Clean Tile Write Enable | 0:31 | 31..31 | 1 | bool |  |
| Base | 8:0 | 256..319 | 64 | address |  |
| Row Stride | 10:0 | 320..351 | 32 | uint |  |
| Surface Stride | 11:0 | 352..383 | 32 | uint |  |

### AFBC ZS Target

size 64 bytes, alignment 64 bytes.

| Field | Word:bit | Bits (abs) | Width | Type | Encoding / default |
|-------|----------|-----------|------:|------|--------------------|
| Write Format | 0:0 | 0..3 | 4 | [ZS Format](#zs-format) |  |
| Block Format | 0:4 | 4..7 | 4 | [Block Format](#block-format) |  |
| MSAA | 0:8 | 8..9 | 2 | [MSAA](#msaa) | default Single |
| Reverse Issue Order | 0:30 | 30..30 | 1 | bool |  |
| Clean Tile Write Enable | 0:31 | 31..31 | 1 | bool |  |
| Header | 8:0 | 256..319 | 64 | address |  |
| Header Row Stride | 10:0 | 320..351 | 32 | uint |  |
| Body Offset | 11:0 | 352..383 | 32 | uint |  |

### S Target

size 64 bytes, alignment 64 bytes.

| Field | Word:bit | Bits (abs) | Width | Type | Encoding / default |
|-------|----------|-----------|------:|------|--------------------|
| Write Format | 0:16 | 16..19 | 4 | [S Format](#s-format) |  |
| Block Format | 0:20 | 20..23 | 4 | [Block Format](#block-format) |  |
| MSAA | 0:24 | 24..25 | 2 | [MSAA](#msaa) | default Single |
| Clean Tile Write Enable | 0:31 | 31..31 | 1 | bool |  |
| Base | 12:0 | 384..447 | 64 | address |  |
| Row Stride | 14:0 | 448..479 | 32 | uint |  |
| Surface Stride | 15:0 | 480..511 | 32 | uint |  |

### AFBC S Target

size 64 bytes, alignment 64 bytes.

| Field | Word:bit | Bits (abs) | Width | Type | Encoding / default |
|-------|----------|-----------|------:|------|--------------------|
| Write Format | 0:16 | 16..19 | 4 | [S Format](#s-format) |  |
| Block Format | 0:20 | 20..23 | 4 | [Block Format](#block-format) |  |
| MSAA | 0:24 | 24..25 | 2 | [MSAA](#msaa) | default Single |
| Reverse Issue Order | 0:30 | 30..30 | 1 | bool |  |
| Clean Tile Write Enable | 0:31 | 31..31 | 1 | bool |  |
| Header | 12:0 | 384..447 | 64 | address |  |
| Header Row Stride | 14:0 | 448..479 | 32 | uint |  |
| Body Offset | 15:0 | 480..511 | 32 | uint |  |

### ZS CRC Extension

size 64 bytes, alignment 64 bytes.

| Field | Word:bit | Bits (abs) | Width | Type | Encoding / default |
|-------|----------|-----------|------:|------|--------------------|
| CRC | 0:0 | 0..511 | 512 | [CRC](#crc) |  |
| AFBC ZS | 0:0 | 0..511 | 512 | [AFBC ZS Target](#afbc-zs-target) |  |
| ZS | 0:0 | 0..511 | 512 | [ZS Target](#zs-target) |  |
| AFBC S | 0:0 | 0..511 | 512 | [AFBC S Target](#afbc-s-target) |  |
| S | 0:0 | 0..511 | 512 | [S Target](#s-target) |  |

### RT Clear

size 16 bytes.

| Field | Word:bit | Bits (abs) | Width | Type | Encoding / default |
|-------|----------|-----------|------:|------|--------------------|
| Color 0 | 0:0 | 0..31 | 32 | uint |  |
| Color 1 | 1:0 | 32..63 | 32 | uint |  |
| Color 2 | 2:0 | 64..95 | 32 | uint |  |
| Color 3 | 3:0 | 96..127 | 32 | uint |  |

### RGB Render Target

size 64 bytes, alignment 64 bytes.

| Field | Word:bit | Bits (abs) | Width | Type | Encoding / default |
|-------|----------|-----------|------:|------|--------------------|
| Internal Buffer Offset | 0:4 | 4..15 | 12 | uint | stored >> 4 (value must be 16-aligned) |
| YUV Enable | 0:24 | 24..24 | 1 | bool | default false |
| Dithered Clear | 0:25 | 25..25 | 1 | bool |  |
| Internal Format | 0:26 | 26..31 | 6 | [Color Buffer Internal Format](#color-buffer-internal-format) |  |
| Write Enable | 1:0 | 32..32 | 1 | bool |  |
| Writeback Format | 1:3 | 35..39 | 5 | [Color Format](#color-format) |  |
| Writeback Float Format | 1:3 | 35..39 | 5 | [Float Color Format](#float-color-format) |  |
| Writeback Block Format | 1:8 | 40..43 | 4 | [Block Format](#block-format) |  |
| Writeback MSAA | 1:12 | 44..45 | 2 | [MSAA](#msaa) |  |
| sRGB | 1:14 | 46..46 | 1 | bool |  |
| Dithering Enable | 1:15 | 47..47 | 1 | bool |  |
| Swizzle | 1:16 | 48..59 | 12 | Component Swizzle | 4 x 3-bit Channel |
| Clean Tile Write Enable | 1:31 | 63..63 | 1 | bool |  |
| Writeback buffer | 8:0 | 256..383 | 128 | [RT Buffer](#rt-buffer) |  |
| Clear | 12:0 | 384..511 | 128 | [RT Clear](#rt-clear) |  |

### YUV Render Target

size 64 bytes, alignment 64 bytes.

| Field | Word:bit | Bits (abs) | Width | Type | Encoding / default |
|-------|----------|-----------|------:|------|--------------------|
| Internal Buffer Offset | 0:4 | 4..15 | 12 | uint | stored >> 4 (value must be 16-aligned) |
| Tile Orientation | 0:16 | 16..18 | 3 | uint |  |
| YUV Enable | 0:24 | 24..24 | 1 | bool | default true |
| Dithered Clear | 0:25 | 25..25 | 1 | bool |  |
| Internal Format | 0:26 | 26..31 | 6 | [Color Buffer Internal Format](#color-buffer-internal-format) |  |
| Write Enable | 1:0 | 32..32 | 1 | bool |  |
| Writeback Format | 1:3 | 35..39 | 5 | [YUV Writeback Format](#yuv-writeback-format) |  |
| Writeback Block Format | 1:8 | 40..43 | 4 | [Block Format](#block-format) |  |
| Writeback MSAA | 1:12 | 44..45 | 2 | [MSAA](#msaa) |  |
| sRGB | 1:14 | 46..46 | 1 | bool |  |
| Dithering Enable | 1:15 | 47..47 | 1 | bool |  |
| Swizzle | 1:16 | 48..59 | 12 | Component Swizzle | 4 x 3-bit Channel |
| Clean Tile Write Enable | 1:31 | 63..63 | 1 | bool |  |
| YUV Swizzle | 2:16 | 80..82 | 3 | [YUV Swizzle](#yuv-swizzle) |  |
| Component Swap | 2:19 | 83..83 | 1 | bool | default false |
| Full Range | 2:20 | 84..84 | 1 | bool |  |
| Conversion Mode | 2:21 | 85..88 | 4 | [YUV Conversion Mode](#yuv-conversion-mode) |  |
| Cr Siting | 2:25 | 89..91 | 3 | [YUV Cr Siting](#yuv-cr-siting) |  |
| Unsigned Cr Range | 2:28 | 92..92 | 1 | bool |  |
| Plane 0 Base | 4:0 | 128..191 | 64 | address |  |
| Plane 1 Base | 6:0 | 192..255 | 64 | address |  |
| Plane 2 Base | 8:0 | 256..319 | 64 | address |  |
| Plane 0 Stride | 10:0 | 320..351 | 32 | uint |  |
| Plane 1 2 Stride | 11:0 | 352..383 | 32 | uint |  |
| Clear | 12:0 | 384..511 | 128 | [RT Clear](#rt-clear) |  |

### AFBC RGB Render Target

size 64 bytes, alignment 64 bytes.

| Field | Word:bit | Bits (abs) | Width | Type | Encoding / default |
|-------|----------|-----------|------:|------|--------------------|
| Internal Buffer Offset | 0:4 | 4..15 | 12 | uint | stored >> 4 (value must be 16-aligned) |
| YUV Enable | 0:24 | 24..24 | 1 | bool | default false |
| Dithered Clear | 0:25 | 25..25 | 1 | bool |  |
| Internal Format | 0:26 | 26..31 | 6 | [Color Buffer Internal Format](#color-buffer-internal-format) |  |
| Write Enable | 1:0 | 32..32 | 1 | bool |  |
| Writeback Format | 1:3 | 35..39 | 5 | [Color Format](#color-format) |  |
| Writeback Float Format | 1:3 | 35..39 | 5 | [Float Color Format](#float-color-format) |  |
| Writeback Block Format | 1:8 | 40..43 | 4 | [Block Format](#block-format) |  |
| Writeback MSAA | 1:12 | 44..45 | 2 | [MSAA](#msaa) |  |
| sRGB | 1:14 | 46..46 | 1 | bool |  |
| Dithering Enable | 1:15 | 47..47 | 1 | bool |  |
| Swizzle | 1:16 | 48..59 | 12 | Component Swizzle | 4 x 3-bit Channel |
| Clean Tile Write Enable | 1:31 | 63..63 | 1 | bool |  |
| YUV Transform | 2:0 | 64..64 | 1 | bool |  |
| Split block | 2:1 | 65..65 | 1 | bool |  |
| Wide block | 2:2 | 66..66 | 1 | bool |  |
| Reverse issue order | 2:3 | 67..67 | 1 | bool |  |
| Front buffer | 2:4 | 68..68 | 1 | bool |  |
| Alpha hint | 2:5 | 69..69 | 1 | bool |  |
| Compression mode | 2:10 | 74..79 | 6 | [AFBC Compression Mode](#afbc-compression-mode) |  |
| Header | 8:0 | 256..319 | 64 | address |  |
| Row stride | 10:0 | 320..351 | 32 | uint |  |
| Body offset | 11:0 | 352..383 | 32 | uint |  |
| Clear | 12:0 | 384..511 | 128 | [RT Clear](#rt-clear) |  |

### AFBC YUV Render Target

size 64 bytes, alignment 64 bytes.

| Field | Word:bit | Bits (abs) | Width | Type | Encoding / default |
|-------|----------|-----------|------:|------|--------------------|
| Internal Buffer Offset | 0:4 | 4..15 | 12 | uint | stored >> 4 (value must be 16-aligned) |
| Tile Orientation | 0:16 | 16..18 | 3 | uint |  |
| YUV Enable | 0:24 | 24..24 | 1 | bool | default true |
| Dithered Clear | 0:25 | 25..25 | 1 | bool |  |
| Internal Format | 0:26 | 26..31 | 6 | [Color Buffer Internal Format](#color-buffer-internal-format) |  |
| Write Enable | 1:0 | 32..32 | 1 | bool |  |
| Writeback Format | 1:3 | 35..39 | 5 | [YUV Writeback Format](#yuv-writeback-format) |  |
| Writeback Block Format | 1:8 | 40..43 | 4 | [Block Format](#block-format) |  |
| Writeback MSAA | 1:12 | 44..45 | 2 | [MSAA](#msaa) |  |
| sRGB | 1:14 | 46..46 | 1 | bool |  |
| Dithering Enable | 1:15 | 47..47 | 1 | bool |  |
| Swizzle | 1:16 | 48..59 | 12 | Component Swizzle | 4 x 3-bit Channel |
| Clean Tile Write Enable | 1:31 | 63..63 | 1 | bool |  |
| YUV Transform | 2:0 | 64..64 | 1 | bool |  |
| Split block | 2:1 | 65..65 | 1 | bool |  |
| Wide block | 2:2 | 66..66 | 1 | bool |  |
| Reverse issue order | 2:3 | 67..67 | 1 | bool |  |
| Front buffer | 2:4 | 68..68 | 1 | bool |  |
| Alpha hint | 2:5 | 69..69 | 1 | bool |  |
| Compression mode | 2:10 | 74..79 | 6 | [AFBC Compression Mode](#afbc-compression-mode) |  |
| YUV Swizzle | 2:16 | 80..82 | 3 | [YUV Swizzle](#yuv-swizzle) |  |
| Component Swap | 2:19 | 83..83 | 1 | bool | default false |
| Full Range | 2:20 | 84..84 | 1 | bool |  |
| Conversion Mode | 2:21 | 85..88 | 4 | [YUV Conversion Mode](#yuv-conversion-mode) |  |
| Cr Siting | 2:25 | 89..91 | 3 | [YUV Cr Siting](#yuv-cr-siting) |  |
| Unsigned Cr Range | 2:28 | 92..92 | 1 | bool |  |
| Header | 8:0 | 256..319 | 64 | address |  |
| Row stride | 10:0 | 320..351 | 32 | uint |  |
| Body offset | 11:0 | 352..383 | 32 | uint |  |
| Clear | 12:0 | 384..511 | 128 | [RT Clear](#rt-clear) |  |

### Render Target

size 64 bytes, alignment 64 bytes.

| Field | Word:bit | Bits (abs) | Width | Type | Encoding / default |
|-------|----------|-----------|------:|------|--------------------|
| RGB | 0:0 | 0..511 | 512 | [RGB Render Target](#rgb-render-target) |  |
| YUV | 0:0 | 0..511 | 512 | [YUV Render Target](#yuv-render-target) |  |
| AFBC RGB | 0:0 | 0..511 | 512 | [AFBC RGB Render Target](#afbc-rgb-render-target) |  |
| AFBC YUV | 0:0 | 0..511 | 512 | [AFBC YUV Render Target](#afbc-yuv-render-target) |  |

### Tiler Heap

size 32 bytes, alignment 32 bytes.

| Field | Word:bit | Bits (abs) | Width | Type | Encoding / default |
|-------|----------|-----------|------:|------|--------------------|
| Type | 0:0 | 0..3 | 4 | [Descriptor Type](#descriptor-type) | default Buffer |
| Buffer type | 0:4 | 4..7 | 4 | [Buffer Type](#buffer-type) | default Tiler heap |
| Chunk size | 0:8 | 8..9 | 2 | [Chunk Size](#chunk-size) | default 2 MiB |
| Partitioning | 0:10 | 10..11 | 2 | [Chunk Partition](#chunk-partition) | default Dynamic |
| Size | 1:0 | 32..63 | 32 | uint | rounded up to 4096 |
| Base | 2:0 | 64..127 | 64 | address |  |
| Bottom | 4:0 | 128..191 | 64 | address |  |
| Top | 6:0 | 192..255 | 64 | address |  |

### Tiler Weights

size 32 bytes.

| Field | Word:bit | Bits (abs) | Width | Type | Encoding / default |
|-------|----------|-----------|------:|------|--------------------|
| Weight0 | 0:16 | 16..31 | 16 | uint |  |
| Weight1 | 1:16 | 48..63 | 16 | uint |  |
| Weight2 | 2:16 | 80..95 | 16 | uint |  |
| Weight3 | 3:16 | 112..127 | 16 | uint |  |
| Weight4 | 4:16 | 144..159 | 16 | uint |  |
| Weight5 | 5:16 | 176..191 | 16 | uint |  |
| Weight6 | 6:16 | 208..223 | 16 | uint |  |
| Weight7 | 7:16 | 240..255 | 16 | uint |  |

### Tiler State

size 64 bytes.

| Field | Word:bit | Bits (abs) | Width | Type | Encoding / default |
|-------|----------|-----------|------:|------|--------------------|
| Word0 | 0:0 | 0..31 | 32 | uint |  |
| Word1 | 1:0 | 32..63 | 32 | uint |  |
| Word2 | 2:0 | 64..95 | 32 | uint |  |
| Word3 | 3:0 | 96..127 | 32 | uint |  |
| Word4 | 4:0 | 128..159 | 32 | uint |  |
| Word5 | 5:0 | 160..191 | 32 | uint |  |
| Word6 | 6:0 | 192..223 | 32 | uint |  |
| Word7 | 7:0 | 224..255 | 32 | uint |  |
| Word8 | 8:0 | 256..287 | 32 | uint |  |
| Word9 | 9:0 | 288..319 | 32 | uint |  |
| Word10 | 10:0 | 320..351 | 32 | uint |  |
| Word11 | 11:0 | 352..383 | 32 | uint |  |
| Word12 | 12:0 | 384..415 | 32 | uint |  |
| Word13 | 13:0 | 416..447 | 32 | uint |  |
| Word14 | 14:0 | 448..479 | 32 | uint |  |
| Word15 | 15:0 | 480..511 | 32 | uint |  |

### Tiler Context

size 192 bytes, alignment 64 bytes.

| Field | Word:bit | Bits (abs) | Width | Type | Encoding / default |
|-------|----------|-----------|------:|------|--------------------|
| Polygon List | 0:0 | 0..63 | 64 | address |  |
| Hierarchy Mask | 2:0 | 64..76 | 13 | uint |  |
| Sample Pattern | 2:13 | 77..79 | 3 | [Sample Pattern](#sample-pattern) |  |
| Update Cost Table | 2:16 | 80..80 | 1 | bool |  |
| Sample test disable | 2:17 | 81..81 | 1 | bool |  |
| First provoking vertex | 2:18 | 82..82 | 1 | bool |  |
| FB Width | 3:0 | 96..111 | 16 | uint | stored as value - 1 |
| FB Height | 3:16 | 112..127 | 16 | uint | stored as value - 1 |
| Layer count | 4:0 | 128..135 | 8 | uint | stored as value - 1; default 1 |
| Layer offset | 4:8 | 136..144 | 9 | int |  |
| Heap | 6:0 | 192..255 | 64 | address |  |
| Weights | 8:0 | 256..511 | 256 | [Tiler Weights](#tiler-weights) |  |
| State | 32:0 | 1024..1535 | 512 | [Tiler State](#tiler-state) |  |

### Framebuffer Padding

size 64 bytes.

No fields (all zero).

### Framebuffer pointer

size 8 bytes.

| Field | Word:bit | Bits (abs) | Width | Type | Encoding / default |
|-------|----------|-----------|------:|------|--------------------|
| Type | 0:0 | 0..0 | 1 | bool | default true |
| ZS CRC Extension present | 0:1 | 1..1 | 1 | bool |  |
| Render target count | 0:2 | 2..5 | 4 | uint | stored as value - 1 |
| Pointer | 0:6 | 6..63 | 58 | address | stored >> 6 (value must be 64-aligned) |

### Job Header

size 32 bytes, alignment 128 bytes.

| Field | Word:bit | Bits (abs) | Width | Type | Encoding / default |
|-------|----------|-----------|------:|------|--------------------|
| Exception Status | 0:0 | 0..31 | 32 | uint |  |
| First Incomplete Task | 1:0 | 32..63 | 32 | uint |  |
| Fault Pointer | 2:0 | 64..127 | 64 | address |  |
| Type | 4:1 | 129..135 | 7 | [Job Type](#job-type) |  |
| Barrier | 4:8 | 136..136 | 1 | bool |  |
| Suppress Prefetch | 4:11 | 139..139 | 1 | bool |  |
| Relax Dependency 1 | 4:14 | 142..142 | 1 | bool |  |
| Relax Dependency 2 | 4:15 | 143..143 | 1 | bool |  |
| Index | 4:16 | 144..159 | 16 | uint |  |
| Dependency 1 | 5:0 | 160..175 | 16 | uint |  |
| Dependency 2 | 5:16 | 176..191 | 16 | uint |  |
| Next | 6:0 | 192..255 | 64 | address |  |

### Fragment Job Payload

size 32 bytes.

| Field | Word:bit | Bits (abs) | Width | Type | Encoding / default |
|-------|----------|-----------|------:|------|--------------------|
| Bound Min X | 0:0 | 0..11 | 12 | uint |  |
| Bound Min Y | 0:16 | 16..27 | 12 | uint |  |
| Bound Max X | 1:0 | 32..43 | 12 | uint |  |
| Bound Max Y | 1:16 | 48..59 | 12 | uint |  |
| Tile render order | 1:28 | 60..62 | 3 | [Tile Render Order](#tile-render-order) |  |
| Has Tile Enable Map | 1:31 | 63..63 | 1 | bool |  |
| Framebuffer | 2:0 | 64..127 | 64 | address |  |
| Tile Enable Map | 4:0 | 128..191 | 64 | address |  |
| Tile Enable Map Row Stride | 6:0 | 192..199 | 8 | uint |  |

### Write Value Job Payload

size 24 bytes.

| Field | Word:bit | Bits (abs) | Width | Type | Encoding / default |
|-------|----------|-----------|------:|------|--------------------|
| Address | 0:0 | 0..63 | 64 | address |  |
| Type | 2:0 | 64..95 | 32 | [Write Value Type](#write-value-type) |  |
| Immediate Value | 4:0 | 128..191 | 64 | uint |  |

### Cache Flush Job Payload

size 8 bytes.

| Field | Word:bit | Bits (abs) | Width | Type | Encoding / default |
|-------|----------|-----------|------:|------|--------------------|
| Clean Shader Core LS | 0:0 | 0..0 | 1 | bool |  |
| Invalidate Shader Core LS | 0:1 | 1..1 | 1 | bool |  |
| Invalidate Shader Core Other | 0:2 | 2..2 | 1 | bool |  |
| Job Manager Clean | 0:16 | 16..16 | 1 | bool |  |
| Job Manager Invalidate | 0:17 | 17..17 | 1 | bool |  |
| Tiler Clean | 0:24 | 24..24 | 1 | bool |  |
| Tiler Invalidate | 0:25 | 25..25 | 1 | bool |  |
| L2 Clean | 1:0 | 32..32 | 1 | bool |  |
| L2 Invalidate | 1:1 | 33..33 | 1 | bool |  |

### Shader Environment

size 64 bytes, alignment 64 bytes.

| Field | Word:bit | Bits (abs) | Width | Type | Encoding / default |
|-------|----------|-----------|------:|------|--------------------|
| Attribute offset | 0:0 | 0..31 | 32 | uint |  |
| FAU count | 1:0 | 32..39 | 8 | uint |  |
| Resources | 8:0 | 256..319 | 64 | address |  |
| Shader | 10:0 | 320..383 | 64 | address |  |
| Thread storage | 12:0 | 384..447 | 64 | address |  |
| FAU | 14:0 | 448..511 | 64 | address |  |

Constant: Mali resource table size alignment = 4.

### Compute Payload

size 96 bytes.

| Field | Word:bit | Bits (abs) | Width | Type | Encoding / default |
|-------|----------|-----------|------:|------|--------------------|
| Workgroup size X | 0:0 | 0..9 | 10 | uint | stored as value - 1 |
| Workgroup size Y | 0:10 | 10..19 | 10 | uint | stored as value - 1 |
| Workgroup size Z | 0:20 | 20..29 | 10 | uint | stored as value - 1 |
| Allow merging workgroups | 0:31 | 31..31 | 1 | bool |  |
| Task increment | 1:0 | 32..45 | 14 | uint | default 1 |
| Task axis | 1:14 | 46..47 | 2 | [Task Axis](#task-axis) |  |
| Workgroup count X | 2:0 | 64..95 | 32 | uint |  |
| Workgroup count Y | 3:0 | 96..127 | 32 | uint |  |
| Workgroup count Z | 4:0 | 128..159 | 32 | uint |  |
| Offset X | 5:0 | 160..191 | 32 | uint |  |
| Offset Y | 6:0 | 192..223 | 32 | uint |  |
| Offset Z | 7:0 | 224..255 | 32 | uint |  |
| Compute | 8:0 | 256..767 | 512 | [Shader Environment](#shader-environment) |  |

### Resource

size 16 bytes, alignment 64 bytes.

| Field | Word:bit | Bits (abs) | Width | Type | Encoding / default |
|-------|----------|-----------|------:|------|--------------------|
| Address | 0:0 | 0..55 | 56 | address |  |
| Contains descriptors | 1:24 | 56..56 | 1 | bool | default true |
| Size | 2:0 | 64..127 | 64 | uint |  |

### Depth/stencil

size 32 bytes, alignment 32 bytes.

| Field | Word:bit | Bits (abs) | Width | Type | Encoding / default |
|-------|----------|-----------|------:|------|--------------------|
| Type | 0:0 | 0..3 | 4 | [Descriptor Type](#descriptor-type) | default Depth/stencil |
| Front compare function | 0:4 | 4..6 | 3 | [Func](#func) |  |
| Front stencil fail | 0:7 | 7..9 | 3 | [Stencil Op](#stencil-op) |  |
| Front depth fail | 0:10 | 10..12 | 3 | [Stencil Op](#stencil-op) |  |
| Front depth pass | 0:13 | 13..15 | 3 | [Stencil Op](#stencil-op) |  |
| Back compare function | 0:16 | 16..18 | 3 | [Func](#func) |  |
| Back stencil fail | 0:19 | 19..21 | 3 | [Stencil Op](#stencil-op) |  |
| Back depth fail | 0:22 | 22..24 | 3 | [Stencil Op](#stencil-op) |  |
| Back depth pass | 0:25 | 25..27 | 3 | [Stencil Op](#stencil-op) |  |
| Stencil from shader | 0:30 | 30..30 | 1 | bool |  |
| Stencil test enable | 0:31 | 31..31 | 1 | bool |  |
| Front write mask | 1:0 | 32..39 | 8 | hex |  |
| Back write mask | 1:8 | 40..47 | 8 | hex |  |
| Front value mask | 1:16 | 48..55 | 8 | hex |  |
| Back value mask | 1:24 | 56..63 | 8 | hex |  |
| Front reference value | 2:0 | 64..71 | 8 | hex |  |
| Back reference value | 2:8 | 72..79 | 8 | hex |  |
| Depth cull enable | 4:22 | 150..150 | 1 | bool | default true |
| Depth clamp mode | 4:23 | 151..152 | 2 | [Depth Clamp Mode](#depth-clamp-mode) | default [0, 1] |
| Depth source | 4:25 | 153..154 | 2 | [Depth Source](#depth-source) | default Fixed function |
| Depth write enable | 4:27 | 155..155 | 1 | bool |  |
| Depth bias enable | 4:28 | 156..156 | 1 | bool |  |
| Depth function | 4:29 | 157..159 | 3 | [Func](#func) |  |
| Depth units | 5:0 | 160..191 | 32 | float | IEEE fp32 |
| Depth factor | 6:0 | 192..223 | 32 | float | IEEE fp32 |
| Depth bias clamp | 7:0 | 224..255 | 32 | float | IEEE fp32 |

### Vertex Array

size 12 bytes.

| Field | Word:bit | Bits (abs) | Width | Type | Encoding / default |
|-------|----------|-----------|------:|------|--------------------|
| Packet | 0:0 | 0..0 | 1 | bool |  |
| Pointer | 0:6 | 6..63 | 58 | address | stored >> 6 (value must be 64-aligned) |
| Vertex packet stride | 2:0 | 64..79 | 16 | uint |  |
| Vertex attribute stride | 2:16 | 80..95 | 16 | uint |  |

### DCD Flags 0

size 4 bytes.

| Field | Word:bit | Bits (abs) | Width | Type | Encoding / default |
|-------|----------|-----------|------:|------|--------------------|
| Allow forward pixel to kill | 0:0 | 0..0 | 1 | bool |  |
| Allow forward pixel to be killed | 0:1 | 1..1 | 1 | bool |  |
| Pixel kill operation | 0:2 | 2..3 | 2 | [Pixel Kill](#pixel-kill) |  |
| ZS update operation | 0:4 | 4..5 | 2 | [Pixel Kill](#pixel-kill) |  |
| Allow primitive reorder | 0:6 | 6..6 | 1 | bool |  |
| Overdraw alpha0 | 0:7 | 7..7 | 1 | bool |  |
| Overdraw alpha1 | 0:8 | 8..8 | 1 | bool |  |
| Clean Fragment Write | 0:9 | 9..9 | 1 | bool |  |
| Primitive Barrier | 0:10 | 10..10 | 1 | bool |  |
| Evaluate per-sample | 0:11 | 11..11 | 1 | bool |  |
| Aligned line-ends | 0:13 | 13..13 | 1 | bool |  |
| Occlusion query | 0:14 | 14..15 | 2 | [Occlusion Mode](#occlusion-mode) | default Disabled |
| Front face CCW | 0:16 | 16..16 | 1 | bool |  |
| Cull front face | 0:17 | 17..17 | 1 | bool |  |
| Cull back face | 0:18 | 18..18 | 1 | bool |  |
| Multisample enable | 0:19 | 19..19 | 1 | bool |  |
| Shader modifies coverage | 0:20 | 20..20 | 1 | bool |  |
| Alpha-to-coverage Invert | 0:21 | 21..21 | 1 | bool |  |
| Alpha-to-coverage | 0:22 | 22..22 | 1 | bool |  |
| Scissor To Bounding Box | 0:23 | 23..23 | 1 | bool |  |

### DCD Flags 1

size 4 bytes.

| Field | Word:bit | Bits (abs) | Width | Type | Encoding / default |
|-------|----------|-----------|------:|------|--------------------|
| Sample mask | 0:0 | 0..15 | 16 | hex |  |
| Render target mask | 0:16 | 16..23 | 8 | hex |  |

### Draw

size 128 bytes, alignment 64 bytes.

| Field | Word:bit | Bits (abs) | Width | Type | Encoding / default |
|-------|----------|-----------|------:|------|--------------------|
| Flags 0 | 0:0 | 0..31 | 32 | [DCD Flags 0](#dcd-flags-0) |  |
| Flags 1 | 1:0 | 32..63 | 32 | [DCD Flags 1](#dcd-flags-1) |  |
| Vertex array | 2:0 | 64..159 | 96 | [Vertex Array](#vertex-array) |  |
| Minimum Z | 6:0 | 192..223 | 32 | float | IEEE fp32 |
| Maximum Z | 7:0 | 224..255 | 32 | float | IEEE fp32 |
| Depth/stencil | 10:0 | 320..383 | 64 | address |  |
| Blend count | 12:0 | 384..387 | 4 | uint |  |
| Blend | 12:4 | 388..447 | 60 | address | stored >> 4 (value must be 16-aligned) |
| Occlusion | 14:0 | 448..511 | 64 | address |  |
| Shader | 16:0 | 512..1023 | 512 | [Shader Environment](#shader-environment) |  |

### Count

size 4 bytes.

| Field | Word:bit | Bits (abs) | Width | Type | Encoding / default |
|-------|----------|-----------|------:|------|--------------------|
| Count | 0:0 | 0..31 | 32 | uint |  |

### Allocation

size 4 bytes.

| Field | Word:bit | Bits (abs) | Width | Type | Encoding / default |
|-------|----------|-----------|------:|------|--------------------|
| Vertex packet stride | 0:0 | 0..15 | 16 | uint |  |
| Vertex attribute stride | 0:16 | 16..31 | 16 | uint |  |

### DCD Pointer

size 8 bytes.

| Field | Word:bit | Bits (abs) | Width | Type | Encoding / default |
|-------|----------|-----------|------:|------|--------------------|
| Address | 0:0 | 0..63 | 64 | address |  |

### Tiler Pointer

size 8 bytes.

| Field | Word:bit | Bits (abs) | Width | Type | Encoding / default |
|-------|----------|-----------|------:|------|--------------------|
| Address | 0:0 | 0..63 | 64 | address |  |

### Primitive Size

size 8 bytes.

| Field | Word:bit | Bits (abs) | Width | Type | Encoding / default |
|-------|----------|-----------|------:|------|--------------------|
| Fixed Sized | 0:0 | 0..31 | 32 | float | IEEE fp32 |
| Size Array | 0:0 | 0..63 | 64 | uint |  |

### Indices

size 8 bytes.

| Field | Word:bit | Bits (abs) | Width | Type | Encoding / default |
|-------|----------|-----------|------:|------|--------------------|
| Address | 0:0 | 0..63 | 64 | address |  |

## Aggregates (job descriptors and composite records)

### Framebuffer

alignment 64 bytes.

| Byte offset | Section | Type | Section size (bytes) |
|------------:|---------|------|---------------------:|
| 0 | Parameters | [Framebuffer Parameters](#framebuffer-parameters) | 64 |
| 64 | Padding | [Framebuffer Padding](#framebuffer-padding) | 64 |

### Fragment Job

alignment 128 bytes.

| Byte offset | Section | Type | Section size (bytes) |
|------------:|---------|------|---------------------:|
| 0 | Header | [Job Header](#job-header) | 32 |
| 32 | Payload | [Fragment Job Payload](#fragment-job-payload) | 32 |

### Write Value Job

alignment 128 bytes.

| Byte offset | Section | Type | Section size (bytes) |
|------------:|---------|------|---------------------:|
| 0 | Header | [Job Header](#job-header) | 32 |
| 32 | Payload | [Write Value Job Payload](#write-value-job-payload) | 24 |

### Cache Flush Job

alignment 128 bytes.

| Byte offset | Section | Type | Section size (bytes) |
|------------:|---------|------|---------------------:|
| 0 | Header | [Job Header](#job-header) | 32 |
| 32 | Payload | [Cache Flush Job Payload](#cache-flush-job-payload) | 8 |

### Compute Job

alignment 128 bytes.

| Byte offset | Section | Type | Section size (bytes) |
|------------:|---------|------|---------------------:|
| 0 | Header | [Job Header](#job-header) | 32 |
| 32 | Payload | [Compute Payload](#compute-payload) | 96 |

### Malloc Vertex Job

size 384 bytes, alignment 128 bytes.

| Byte offset | Section | Type | Section size (bytes) |
|------------:|---------|------|---------------------:|
| 0 | Header | [Job Header](#job-header) | 32 |
| 32 | Primitive | [Primitive](#primitive) | 16 |
| 48 | Instance Count | [Count](#count) | 4 |
| 52 | Allocation | [Allocation](#allocation) | 4 |
| 56 | Tiler | [Tiler Pointer](#tiler-pointer) | 8 |
| 104 | Scissor | [Scissor](#scissor) | 8 |
| 112 | Primitive Size | [Primitive Size](#primitive-size) | 8 |
| 120 | Indices | [Indices](#indices) | 8 |
| 128 | Draw | [Draw](#draw) | 128 |
| 256 | Position | [Shader Environment](#shader-environment) | 64 |
| 320 | Varying | [Shader Environment](#shader-environment) | 64 |

### Fullscreen Job

size 128 bytes, alignment 128 bytes.

| Byte offset | Section | Type | Section size (bytes) |
|------------:|---------|------|---------------------:|
| 0 | Header | [Job Header](#job-header) | 32 |
| 32 | Primitive | [Primitive](#primitive) | 16 |
| 48 | DCD | [DCD Pointer](#dcd-pointer) | 8 |
| 56 | Tiler | [Tiler Pointer](#tiler-pointer) | 8 |
| 104 | Scissor | [Scissor](#scissor) | 8 |

### Tiler Job

size 256 bytes, alignment 128 bytes.

| Byte offset | Section | Type | Section size (bytes) |
|------------:|---------|------|---------------------:|
| 0 | Header | [Job Header](#job-header) | 32 |
| 32 | Primitive | [Primitive](#primitive) | 16 |
| 48 | Instance Count | [Count](#count) | 4 |
| 52 | Vertex Count | [Count](#count) | 4 |
| 56 | Tiler | [Tiler Pointer](#tiler-pointer) | 8 |
| 104 | Scissor | [Scissor](#scissor) | 8 |
| 112 | Primitive Size | [Primitive Size](#primitive-size) | 8 |
| 120 | Indices | [Indices](#indices) | 8 |
| 128 | Draw | [Draw](#draw) | 128 |

