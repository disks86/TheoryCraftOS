# Mali Valhall CSF: memory descriptors (v10 to v15)

Companion to [MaliValhallCsf.md](MaliValhallCsf.md). This file lists the in-memory descriptors (shader program, resource, texture,
sampler, buffer, attribute, framebuffer, render target, depth/stencil, tiler context and heap, draw/compute state) and their enums for
architecture v10 to v15, the generations driven through the command-stream frontend. The v9 job-manager descriptors are in
[MaliValhallJm.md](MaliValhallJm.md); the shader instruction set is in [MaliShaderIsa.md](MaliShaderIsa.md).

Source: Mesa 3a97c266 (27.0.0-devel), `src/panfrost/genxml/v10.xml` to `v15.xml`, converted by a script. Items identical in several
versions are listed once with the version range. "Word w, Bits h:l" means bits h..l of little-endian 32-bit word w from the start of
the descriptor; "size" and "align" are in bytes. Notes carry defaults and modifiers: `shr(n)` stores value >> n, `minus(n)` stores
value - n, `align(n)` requires a multiple of n, `log2` stores log2(value). Aggregates list their sections with byte offsets.

### Enum: Attribute Type

Versions: v10-v15

| Value | Name |
|------:|------|
| 1 (0x1) | 1D |
| 2 (0x2) | 1D POT Divisor |
| 3 (0x3) | 1D NPOT Divisor |
| 5 (0x5) | 1D Primitive Index Buffer |
| 6 (0x6) | Vertex packet |

### Enum: Channel

Versions: v10-v15

| Value | Name |
|------:|------|
| 0 (0x0) | R |
| 1 (0x1) | G |
| 2 (0x2) | B |
| 3 (0x3) | A |
| 4 (0x4) | 0 |
| 5 (0x5) | 1 |

### Enum: Depth Source

Versions: v10-v15

| Value | Name |
|------:|------|
| 0 (0x0) | Minimum |
| 1 (0x1) | Maximum |
| 2 (0x2) | Fixed function |
| 3 (0x3) | Shader |

### Enum: Depth Clamp Mode

Versions: v10-v15

| Value | Name |
|------:|------|
| 1 (0x1) | [0, 1] |
| 2 (0x2) | Bounds |

### Enum: Shader stage

Versions: v10-v15

| Value | Name |
|------:|------|
| 1 (0x1) | Compute |
| 2 (0x2) | Fragment |
| 3 (0x3) | Vertex |

### Enum: Descriptor Type

Versions: v10-v15

| Value | Name |
|------:|------|
| 0 (0x0) | Null |
| 1 (0x1) | Sampler |
| 2 (0x2) | Texture |
| 5 (0x5) | Attribute |
| 7 (0x7) | Depth/stencil |
| 8 (0x8) | Shader |
| 9 (0x9) | Buffer |
| 10 (0xa) | Plane |

### Enum: Buffer Type

Versions: v10-v15

| Value | Name |
|------:|------|
| 1 (0x1) | Simple |
| 2 (0x2) | Tiler heap |
| 3 (0x3) | Structure |
| 4 (0x4) | Vertex packet |

### Enum: Draw Mode

Versions: v10-v15

| Value | Name |
|------:|------|
| 0 (0x0) | None |
| 1 (0x1) | Points |
| 2 (0x2) | Lines |
| 3 (0x3) | Lines adjacency |
| 4 (0x4) | Line strip |
| 5 (0x5) | Line strip adjacency |
| 6 (0x6) | Line loop |
| 8 (0x8) | Triangles |
| 9 (0x9) | Triangles adjacency |
| 10 (0xa) | Triangle strip |
| 11 (0xb) | Triangle strip adjacency |
| 12 (0xc) | Triangle fan |
| 13 (0xd) | Polygon |
| 14 (0xe) | Quads |

### Enum: Func

Versions: v10-v15

| Value | Name |
|------:|------|
| 0 (0x0) | Never |
| 1 (0x1) | Less |
| 2 (0x2) | Equal |
| 3 (0x3) | Lequal |
| 4 (0x4) | Greater |
| 5 (0x5) | Not Equal |
| 6 (0x6) | Gequal |
| 7 (0x7) | Always |

### Enum: Address Mode

Versions: v10-v15

| Value | Name |
|------:|------|
| 0 (0x0) | Flat |
| 1 (0x1) | Packed |
| 8 (0x8) | Out of bounds |

### Enum: Format

Versions: v10

| Value | Name |
|------:|------|
| 1 (0x1) | ETC2 RGB8 |
| 2 (0x2) | ETC2 R11 UNORM |
| 3 (0x3) | ETC2 RGBA8 |
| 4 (0x4) | ETC2 RG11 UNORM |
| 7 (0x7) | BC1 UNORM |
| 8 (0x8) | BC2 UNORM |
| 9 (0x9) | BC3 UNORM |
| 10 (0xa) | BC4 UNORM |
| 11 (0xb) | BC4 SNORM |
| 12 (0xc) | BC5 UNORM |
| 13 (0xd) | BC5 SNORM |
| 14 (0xe) | BC6H UF16 |
| 15 (0xf) | BC6H SF16 |
| 16 (0x10) | BC7 UNORM |
| 17 (0x11) | ETC2 R11 SNORM |
| 18 (0x12) | ETC2 RG11 SNORM |
| 19 (0x13) | ETC2 RGB8A1 |
| 20 (0x14) | ASTC 3D LDR |
| 21 (0x15) | ASTC 3D HDR |
| 22 (0x16) | ASTC 2D LDR |
| 23 (0x17) | ASTC 2D HDR |
| 24 (0x18) | AFBC |
| 25 (0x19) | AFRC |
| 30 (0x1e) | ASTC 2D NARROW |
| 31 (0x1f) | ASTC 3D NARROW |
| 32 (0x20) | YUV8 |
| 33 (0x21) | YUVA8 |
| 34 (0x22) | YUYV8 |
| 35 (0x23) | VYUY8 |
| 36 (0x24) | Y8 UV8 422 |
| 37 (0x25) | Y8 U8 V8 422 |
| 38 (0x26) | Y8 UV8 420 |
| 39 (0x27) | Y8 U8 V8 420 |
| 40 (0x28) | YUV10 A2 |
| 41 (0x29) | A2 YUV10 |
| 42 (0x2a) | YUYAAYVYAA |
| 43 (0x2b) | Y10U10V10_420 |
| 44 (0x2c) | YUYV10 |
| 45 (0x2d) | VYUY10 |
| 46 (0x2e) | Y10 UV10 422 |
| 47 (0x2f) | Y10 UV10 420 |
| 49 (0x31) | YUVA16 |
| 50 (0x32) | YUYV16 |
| 51 (0x33) | VYUY16 |
| 52 (0x34) | Y10X6 U10X6V10X6 422 |
| 53 (0x35) | Y16 UV16 422 |
| 55 (0x37) | Y16 UV16 420 |
| 64 (0x40) | RGB565 |
| 65 (0x41) | RGB5 A1 UNORM |
| 66 (0x42) | A1 BGR5 UNORM |
| 67 (0x43) | RGB10 A2 UNORM |
| 68 (0x44) | A2 BGR10 UNORM |
| 69 (0x45) | RGB10 A2 SNORM |
| 70 (0x46) | A2 BGR10 SNORM |
| 71 (0x47) | RGB10 A2UI |
| 72 (0x48) | A2 BGR10UI |
| 73 (0x49) | RGB10 A2I |
| 74 (0x4a) | A2 BGR10I |
| 75 (0x4b) | Z16 UNORM |
| 76 (0x4c) | Z32 |
| 77 (0x4d) | Z24X8 UNORM |
| 78 (0x4e) | X8Z24 |
| 81 (0x51) | R32 FIXED |
| 82 (0x52) | RG32 FIXED |
| 83 (0x53) | RGB32 FIXED |
| 84 (0x54) | RGBA32 FIXED |
| 89 (0x59) | R11F G11F B10F |
| 90 (0x5a) | B10F G11F R11F |
| 91 (0x5b) | R9F G9F B9F E5F |
| 92 (0x5c) | E5F B9F G9F R9F |
| 93 (0x5d) | S8 |
| 94 (0x5e) | Snap 4 |
| 95 (0x5f) | Constant |
| 99 (0x63) | R8 SNORM |
| 100 (0x64) | R16 SNORM |
| 101 (0x65) | R32 SNORM |
| 107 (0x6b) | RG8 SNORM |
| 108 (0x6c) | RG16 SNORM |
| 109 (0x6d) | RG32 SNORM |
| 115 (0x73) | RGB8 SNORM |
| 116 (0x74) | RGB16 SNORM |
| 117 (0x75) | RGB32 SNORM |
| 123 (0x7b) | RGBA8 SNORM |
| 124 (0x7c) | RGBA16 SNORM |
| 125 (0x7d) | RGBA32 SNORM |
| 131 (0x83) | R8UI |
| 132 (0x84) | R16UI |
| 133 (0x85) | R32UI |
| 138 (0x8a) | RG4UI |
| 139 (0x8b) | RG8UI |
| 140 (0x8c) | RG16UI |
| 141 (0x8d) | RG32UI |
| 147 (0x93) | RGB8UI |
| 148 (0x94) | RGB16UI |
| 149 (0x95) | RGB32UI |
| 154 (0x9a) | RGBA4UI |
| 155 (0x9b) | RGBA8UI |
| 156 (0x9c) | RGBA16UI |
| 157 (0x9d) | RGBA32UI |
| 163 (0xa3) | R8 UNORM |
| 164 (0xa4) | R16 UNORM |
| 165 (0xa5) | R32 UNORM |
| 167 (0xa7) | R32F |
| 170 (0xaa) | RG4 UNORM |
| 171 (0xab) | RG8 UNORM |
| 172 (0xac) | RG16 UNORM |
| 173 (0xad) | RG32 UNORM |
| 175 (0xaf) | RG32F |
| 179 (0xb3) | RGB8 UNORM |
| 180 (0xb4) | RGB16 UNORM |
| 181 (0xb5) | RGB32 UNORM |
| 183 (0xb7) | RGB32F |
| 186 (0xba) | RGBA4 UNORM |
| 187 (0xbb) | RGBA8 UNORM |
| 188 (0xbc) | RGBA16 UNORM |
| 189 (0xbd) | RGBA32 UNORM |
| 191 (0xbf) | RGBA32F |
| 195 (0xc3) | R8I |
| 196 (0xc4) | R16I |
| 197 (0xc5) | R32I |
| 199 (0xc7) | R16F |
| 202 (0xca) | RG4I |
| 203 (0xcb) | RG8I |
| 204 (0xcc) | RG16I |
| 205 (0xcd) | RG32I |
| 207 (0xcf) | RG16F |
| 211 (0xd3) | RGB8I |
| 212 (0xd4) | RGB16I |
| 213 (0xd5) | RGB32I |
| 215 (0xd7) | RGB16F |
| 218 (0xda) | RGBA4I |
| 219 (0xdb) | RGBA8I |
| 220 (0xdc) | RGBA16I |
| 221 (0xdd) | RGBA32I |
| 223 (0xdf) | RGBA16F |
| 224 (0xe0) | RGB5 A1 AU |
| 225 (0xe1) | RGB5 A1 PU |
| 226 (0xe2) | R5G6B5 AU |
| 227 (0xe3) | R5G6B5 PU |
| 230 (0xe6) | Snap4 V |
| 231 (0xe7) | R32F RTZ |
| 232 (0xe8) | RGBA4 AU |
| 233 (0xe9) | RGBA4 PU |
| 237 (0xed) | RGBA8 TB |
| 238 (0xee) | RGB10 A2 TB |
| 239 (0xef) | RG32F RTZ |
| 240 (0xf0) | Tess Vertex Pack |
| 241 (0xf1) | RGB8 A2 AU |
| 242 (0xf2) | RGB8 A2 PU |
| 247 (0xf7) | RGB32F RTZ |
| 255 (0xff) | RGBA32F RTZ |

### Enum: Format

Versions: v11-v13

| Value | Name |
|------:|------|
| 1 (0x1) | ETC2 RGB8 |
| 2 (0x2) | ETC2 R11 UNORM |
| 3 (0x3) | ETC2 RGBA8 |
| 4 (0x4) | ETC2 RG11 UNORM |
| 7 (0x7) | BC1 UNORM |
| 8 (0x8) | BC2 UNORM |
| 9 (0x9) | BC3 UNORM |
| 10 (0xa) | BC4 UNORM |
| 11 (0xb) | BC4 SNORM |
| 12 (0xc) | BC5 UNORM |
| 13 (0xd) | BC5 SNORM |
| 14 (0xe) | BC6H UF16 |
| 15 (0xf) | BC6H SF16 |
| 16 (0x10) | BC7 UNORM |
| 17 (0x11) | ETC2 R11 SNORM |
| 18 (0x12) | ETC2 RG11 SNORM |
| 19 (0x13) | ETC2 RGB8A1 |
| 20 (0x14) | ASTC 3D LDR |
| 21 (0x15) | ASTC 3D HDR |
| 22 (0x16) | ASTC 2D LDR |
| 23 (0x17) | ASTC 2D HDR |
| 24 (0x18) | AFBC |
| 25 (0x19) | AFRC |
| 30 (0x1e) | ASTC 2D NARROW |
| 31 (0x1f) | ASTC 3D NARROW |
| 32 (0x20) | YUV8 |
| 33 (0x21) | YUVA8 |
| 34 (0x22) | YUYV8 |
| 35 (0x23) | VYUY8 |
| 36 (0x24) | Y8 UV8 422 |
| 37 (0x25) | Y8 U8 V8 422 |
| 38 (0x26) | Y8 UV8 420 |
| 39 (0x27) | Y8 U8 V8 420 |
| 40 (0x28) | YUV10 A2 |
| 41 (0x29) | A2 YUV10 |
| 42 (0x2a) | YUYAAYVYAA |
| 43 (0x2b) | Y10U10V10_420 |
| 44 (0x2c) | YUYV10 |
| 45 (0x2d) | VYUY10 |
| 46 (0x2e) | Y10 UV10 422 |
| 47 (0x2f) | Y10 UV10 420 |
| 49 (0x31) | YUVA16 |
| 50 (0x32) | YUYV16 |
| 51 (0x33) | VYUY16 |
| 52 (0x34) | Y10X6 U10X6V10X6 422 |
| 53 (0x35) | Y16 UV16 422 |
| 55 (0x37) | Y16 UV16 420 |
| 64 (0x40) | RGB565 |
| 65 (0x41) | RGB5 A1 UNORM |
| 66 (0x42) | A1 BGR5 UNORM |
| 67 (0x43) | RGB10 A2 UNORM |
| 68 (0x44) | A2 BGR10 UNORM |
| 69 (0x45) | RGB10 A2 SNORM |
| 70 (0x46) | A2 BGR10 SNORM |
| 71 (0x47) | RGB10 A2UI |
| 72 (0x48) | A2 BGR10UI |
| 73 (0x49) | RGB10 A2I |
| 74 (0x4a) | A2 BGR10I |
| 75 (0x4b) | Z16 UNORM |
| 76 (0x4c) | Z32 |
| 77 (0x4d) | Z24X8 UNORM |
| 78 (0x4e) | X8Z24 |
| 81 (0x51) | R32 FIXED |
| 82 (0x52) | RG32 FIXED |
| 83 (0x53) | RGB32 FIXED |
| 84 (0x54) | RGBA32 FIXED |
| 89 (0x59) | R11F G11F B10F |
| 90 (0x5a) | B10F G11F R11F |
| 91 (0x5b) | R9F G9F B9F E5F |
| 92 (0x5c) | E5F B9F G9F R9F |
| 93 (0x5d) | S8 |
| 94 (0x5e) | Snap 4 |
| 95 (0x5f) | Constant |
| 99 (0x63) | R8 SNORM |
| 100 (0x64) | R16 SNORM |
| 101 (0x65) | R32 SNORM |
| 107 (0x6b) | RG8 SNORM |
| 108 (0x6c) | RG16 SNORM |
| 109 (0x6d) | RG32 SNORM |
| 115 (0x73) | RGB8 SNORM |
| 116 (0x74) | RGB16 SNORM |
| 117 (0x75) | RGB32 SNORM |
| 123 (0x7b) | RGBA8 SNORM |
| 124 (0x7c) | RGBA16 SNORM |
| 125 (0x7d) | RGBA32 SNORM |
| 131 (0x83) | R8UI |
| 132 (0x84) | R16UI |
| 133 (0x85) | R32UI |
| 138 (0x8a) | RG4UI |
| 139 (0x8b) | RG8UI |
| 140 (0x8c) | RG16UI |
| 141 (0x8d) | RG32UI |
| 147 (0x93) | RGB8UI |
| 148 (0x94) | RGB16UI |
| 149 (0x95) | RGB32UI |
| 154 (0x9a) | RGBA4UI |
| 155 (0x9b) | RGBA8UI |
| 156 (0x9c) | RGBA16UI |
| 157 (0x9d) | RGBA32UI |
| 163 (0xa3) | R8 UNORM |
| 164 (0xa4) | R16 UNORM |
| 165 (0xa5) | R32 UNORM |
| 167 (0xa7) | R32F |
| 170 (0xaa) | RG4 UNORM |
| 171 (0xab) | RG8 UNORM |
| 172 (0xac) | RG16 UNORM |
| 173 (0xad) | RG32 UNORM |
| 175 (0xaf) | RG32F |
| 179 (0xb3) | RGB8 UNORM |
| 180 (0xb4) | RGB16 UNORM |
| 181 (0xb5) | RGB32 UNORM |
| 183 (0xb7) | RGB32F |
| 186 (0xba) | RGBA4 UNORM |
| 187 (0xbb) | RGBA8 UNORM |
| 188 (0xbc) | RGBA16 UNORM |
| 189 (0xbd) | RGBA32 UNORM |
| 190 (0xbe) | R10X6G10X6B10X6A10X6 UNORM |
| 191 (0xbf) | RGBA32F |
| 195 (0xc3) | R8I |
| 196 (0xc4) | R16I |
| 197 (0xc5) | R32I |
| 199 (0xc7) | R16F |
| 202 (0xca) | RG4I |
| 203 (0xcb) | RG8I |
| 204 (0xcc) | RG16I |
| 205 (0xcd) | RG32I |
| 207 (0xcf) | RG16F |
| 211 (0xd3) | RGB8I |
| 212 (0xd4) | RGB16I |
| 213 (0xd5) | RGB32I |
| 215 (0xd7) | RGB16F |
| 218 (0xda) | RGBA4I |
| 219 (0xdb) | RGBA8I |
| 220 (0xdc) | RGBA16I |
| 221 (0xdd) | RGBA32I |
| 223 (0xdf) | RGBA16F |
| 224 (0xe0) | RGB5 A1 AU |
| 225 (0xe1) | RGB5 A1 PU |
| 226 (0xe2) | R5G6B5 AU |
| 227 (0xe3) | R5G6B5 PU |
| 230 (0xe6) | Snap4 V |
| 231 (0xe7) | R32F RTZ |
| 232 (0xe8) | RGBA4 AU |
| 233 (0xe9) | RGBA4 PU |
| 237 (0xed) | RGBA8 TB |
| 238 (0xee) | RGB10 A2 TB |
| 239 (0xef) | RG32F RTZ |
| 240 (0xf0) | Tess Vertex Pack |
| 241 (0xf1) | RGB8 A2 AU |
| 242 (0xf2) | RGB8 A2 PU |
| 247 (0xf7) | RGB32F RTZ |
| 255 (0xff) | RGBA32F RTZ |

### Enum: Format

Versions: v14

| Value | Name |
|------:|------|
| 1 (0x1) | ETC2 RGB8 |
| 2 (0x2) | ETC2 R11 UNORM |
| 3 (0x3) | ETC2 RGBA8 |
| 4 (0x4) | ETC2 RG11 UNORM |
| 7 (0x7) | BC1 UNORM |
| 8 (0x8) | BC2 UNORM |
| 9 (0x9) | BC3 UNORM |
| 10 (0xa) | BC4 UNORM |
| 11 (0xb) | BC4 SNORM |
| 12 (0xc) | BC5 UNORM |
| 13 (0xd) | BC5 SNORM |
| 14 (0xe) | BC6H UF16 |
| 15 (0xf) | BC6H SF16 |
| 16 (0x10) | BC7 UNORM |
| 17 (0x11) | ETC2 R11 SNORM |
| 18 (0x12) | ETC2 RG11 SNORM |
| 19 (0x13) | ETC2 RGB8A1 |
| 20 (0x14) | ASTC 3D LDR |
| 21 (0x15) | ASTC 3D HDR |
| 22 (0x16) | ASTC 2D LDR |
| 23 (0x17) | ASTC 2D HDR |
| 24 (0x18) | AFBC |
| 25 (0x19) | AFRC |
| 30 (0x1e) | ASTC 2D NARROW |
| 31 (0x1f) | ASTC 3D NARROW |
| 32 (0x20) | Y8U8V8 420 |
| 33 (0x21) | Y10U10V10 420 |
| 36 (0x24) | YUYAAYVYAA 420 |
| 40 (0x28) | Y8U8Y8V8 422 |
| 41 (0x29) | U8Y8V8Y8 422 |
| 42 (0x2a) | Y10X6U10X6Y10X6V10X6 422 |
| 43 (0x2b) | U10X6Y10X6V10X6Y10X6 422 |
| 46 (0x2e) | Y16U16Y16V16 422 |
| 47 (0x2f) | U16Y16V16Y16 422 |
| 64 (0x40) | RGB565 |
| 65 (0x41) | RGB5 A1 UNORM |
| 66 (0x42) | A1 BGR5 UNORM |
| 67 (0x43) | RGB10 A2 UNORM |
| 68 (0x44) | A2 BGR10 UNORM |
| 69 (0x45) | RGB10 A2 SNORM |
| 70 (0x46) | A2 BGR10 SNORM |
| 71 (0x47) | RGB10 A2UI |
| 72 (0x48) | A2 BGR10UI |
| 73 (0x49) | RGB10 A2I |
| 74 (0x4a) | A2 BGR10I |
| 75 (0x4b) | Z16 UNORM |
| 76 (0x4c) | Z32 |
| 77 (0x4d) | Z24X8 UNORM |
| 78 (0x4e) | X8Z24 |
| 81 (0x51) | R32 FIXED |
| 82 (0x52) | RG32 FIXED |
| 83 (0x53) | RGB32 FIXED |
| 84 (0x54) | RGBA32 FIXED |
| 89 (0x59) | R11F G11F B10F |
| 90 (0x5a) | B10F G11F R11F |
| 91 (0x5b) | R9F G9F B9F E5F |
| 92 (0x5c) | E5F B9F G9F R9F |
| 93 (0x5d) | S8 |
| 94 (0x5e) | Snap 4 |
| 95 (0x5f) | Constant |
| 99 (0x63) | R8 SNORM |
| 100 (0x64) | R16 SNORM |
| 101 (0x65) | R32 SNORM |
| 107 (0x6b) | RG8 SNORM |
| 108 (0x6c) | RG16 SNORM |
| 109 (0x6d) | RG32 SNORM |
| 115 (0x73) | RGB8 SNORM |
| 116 (0x74) | RGB16 SNORM |
| 117 (0x75) | RGB32 SNORM |
| 123 (0x7b) | RGBA8 SNORM |
| 124 (0x7c) | RGBA16 SNORM |
| 125 (0x7d) | RGBA32 SNORM |
| 131 (0x83) | R8UI |
| 132 (0x84) | R16UI |
| 133 (0x85) | R32UI |
| 138 (0x8a) | RG4UI |
| 139 (0x8b) | RG8UI |
| 140 (0x8c) | RG16UI |
| 141 (0x8d) | RG32UI |
| 147 (0x93) | RGB8UI |
| 148 (0x94) | RGB16UI |
| 149 (0x95) | RGB32UI |
| 154 (0x9a) | RGBA4UI |
| 155 (0x9b) | RGBA8UI |
| 156 (0x9c) | RGBA16UI |
| 157 (0x9d) | RGBA32UI |
| 163 (0xa3) | R8 UNORM |
| 164 (0xa4) | R16 UNORM |
| 165 (0xa5) | R32 UNORM |
| 167 (0xa7) | R32F |
| 170 (0xaa) | RG4 UNORM |
| 171 (0xab) | RG8 UNORM |
| 172 (0xac) | RG16 UNORM |
| 173 (0xad) | RG32 UNORM |
| 175 (0xaf) | RG32F |
| 179 (0xb3) | RGB8 UNORM |
| 180 (0xb4) | RGB16 UNORM |
| 181 (0xb5) | RGB32 UNORM |
| 183 (0xb7) | RGB32F |
| 186 (0xba) | RGBA4 UNORM |
| 187 (0xbb) | RGBA8 UNORM |
| 188 (0xbc) | RGBA16 UNORM |
| 189 (0xbd) | RGBA32 UNORM |
| 190 (0xbe) | R10X6G10X6B10X6A10X6 UNORM |
| 191 (0xbf) | RGBA32F |
| 195 (0xc3) | R8I |
| 196 (0xc4) | R16I |
| 197 (0xc5) | R32I |
| 199 (0xc7) | R16F |
| 202 (0xca) | RG4I |
| 203 (0xcb) | RG8I |
| 204 (0xcc) | RG16I |
| 205 (0xcd) | RG32I |
| 207 (0xcf) | RG16F |
| 211 (0xd3) | RGB8I |
| 212 (0xd4) | RGB16I |
| 213 (0xd5) | RGB32I |
| 215 (0xd7) | RGB16F |
| 218 (0xda) | RGBA4I |
| 219 (0xdb) | RGBA8I |
| 220 (0xdc) | RGBA16I |
| 221 (0xdd) | RGBA32I |
| 223 (0xdf) | RGBA16F |
| 224 (0xe0) | RGB5 A1 AU |
| 225 (0xe1) | RGB5 A1 PU |
| 226 (0xe2) | R5G6B5 AU |
| 227 (0xe3) | R5G6B5 PU |
| 230 (0xe6) | Snap4 V |
| 231 (0xe7) | R32F RTZ |
| 232 (0xe8) | RGBA4 AU |
| 233 (0xe9) | RGBA4 PU |
| 237 (0xed) | RGBA8 TB |
| 238 (0xee) | RGB10 A2 TB |
| 239 (0xef) | RG32F RTZ |
| 240 (0xf0) | Tess Vertex Pack |
| 241 (0xf1) | RGB8 A2 AU |
| 242 (0xf2) | RGB8 A2 PU |
| 247 (0xf7) | RGB32F RTZ |
| 255 (0xff) | RGBA32F RTZ |

### Enum: Format

Versions: v15

| Value | Name |
|------:|------|
| 1 (0x1) | ETC2 RGB8 |
| 2 (0x2) | ETC2 R11 UNORM |
| 3 (0x3) | ETC2 RGBA8 |
| 4 (0x4) | ETC2 RG11 UNORM |
| 7 (0x7) | BC1 UNORM |
| 8 (0x8) | BC2 UNORM |
| 9 (0x9) | BC3 UNORM |
| 10 (0xa) | BC4 UNORM |
| 11 (0xb) | BC4 SNORM |
| 12 (0xc) | BC5 UNORM |
| 13 (0xd) | BC5 SNORM |
| 14 (0xe) | BC6H UF16 |
| 15 (0xf) | BC6H SF16 |
| 16 (0x10) | BC7 UNORM |
| 17 (0x11) | ETC2 R11 SNORM |
| 18 (0x12) | ETC2 RG11 SNORM |
| 19 (0x13) | ETC2 RGB8A1 |
| 20 (0x14) | ASTC 3D LDR |
| 21 (0x15) | ASTC 3D HDR |
| 22 (0x16) | ASTC 2D LDR |
| 23 (0x17) | ASTC 2D HDR |
| 24 (0x18) | AFBC |
| 25 (0x19) | AFRC |
| 30 (0x1e) | ASTC 2D NARROW |
| 31 (0x1f) | ASTC 3D NARROW |
| 32 (0x20) | Y8U8V8 420 |
| 33 (0x21) | Y10U10V10 420 |
| 36 (0x24) | YUYAAYVYAA 420 |
| 40 (0x28) | Y8U8Y8V8 422 |
| 41 (0x29) | U8Y8V8Y8 422 |
| 42 (0x2a) | Y10X6U10X6Y10X6V10X6 422 |
| 43 (0x2b) | U10X6Y10X6V10X6Y10X6 422 |
| 46 (0x2e) | Y16U16Y16V16 422 |
| 47 (0x2f) | U16Y16V16Y16 422 |
| 64 (0x40) | RGB565 |
| 65 (0x41) | RGB5 A1 UNORM |
| 66 (0x42) | A1 BGR5 UNORM |
| 67 (0x43) | RGB10 A2 UNORM |
| 68 (0x44) | A2 BGR10 UNORM |
| 69 (0x45) | RGB10 A2 SNORM |
| 70 (0x46) | A2 BGR10 SNORM |
| 71 (0x47) | RGB10 A2UI |
| 72 (0x48) | A2 BGR10UI |
| 73 (0x49) | RGB10 A2I |
| 74 (0x4a) | A2 BGR10I |
| 75 (0x4b) | Z16 UNORM |
| 76 (0x4c) | Z32 |
| 77 (0x4d) | Z24X8 UNORM |
| 78 (0x4e) | X8Z24 |
| 81 (0x51) | R32 FIXED |
| 82 (0x52) | RG32 FIXED |
| 83 (0x53) | RGB32 FIXED |
| 84 (0x54) | RGBA32 FIXED |
| 89 (0x59) | R11F G11F B10F |
| 90 (0x5a) | B10F G11F R11F |
| 91 (0x5b) | R9F G9F B9F E5F |
| 92 (0x5c) | E5F B9F G9F R9F |
| 93 (0x5d) | S8 |
| 99 (0x63) | R8 SNORM |
| 100 (0x64) | R16 SNORM |
| 101 (0x65) | R32 SNORM |
| 107 (0x6b) | RG8 SNORM |
| 108 (0x6c) | RG16 SNORM |
| 109 (0x6d) | RG32 SNORM |
| 115 (0x73) | RGB8 SNORM |
| 116 (0x74) | RGB16 SNORM |
| 117 (0x75) | RGB32 SNORM |
| 123 (0x7b) | RGBA8 SNORM |
| 124 (0x7c) | RGBA16 SNORM |
| 125 (0x7d) | RGBA32 SNORM |
| 131 (0x83) | R8UI |
| 132 (0x84) | R16UI |
| 133 (0x85) | R32UI |
| 138 (0x8a) | RG4UI |
| 139 (0x8b) | RG8UI |
| 140 (0x8c) | RG16UI |
| 141 (0x8d) | RG32UI |
| 147 (0x93) | RGB8UI |
| 148 (0x94) | RGB16UI |
| 149 (0x95) | RGB32UI |
| 154 (0x9a) | RGBA4UI |
| 155 (0x9b) | RGBA8UI |
| 156 (0x9c) | RGBA16UI |
| 157 (0x9d) | RGBA32UI |
| 163 (0xa3) | R8 UNORM |
| 164 (0xa4) | R16 UNORM |
| 165 (0xa5) | R32 UNORM |
| 167 (0xa7) | R32F |
| 170 (0xaa) | RG4 UNORM |
| 171 (0xab) | RG8 UNORM |
| 172 (0xac) | RG16 UNORM |
| 173 (0xad) | RG32 UNORM |
| 175 (0xaf) | RG32F |
| 179 (0xb3) | RGB8 UNORM |
| 180 (0xb4) | RGB16 UNORM |
| 181 (0xb5) | RGB32 UNORM |
| 183 (0xb7) | RGB32F |
| 186 (0xba) | RGBA4 UNORM |
| 187 (0xbb) | RGBA8 UNORM |
| 188 (0xbc) | RGBA16 UNORM |
| 189 (0xbd) | RGBA32 UNORM |
| 190 (0xbe) | R10X6G10X6B10X6A10X6 UNORM |
| 191 (0xbf) | RGBA32F |
| 195 (0xc3) | R8I |
| 196 (0xc4) | R16I |
| 197 (0xc5) | R32I |
| 199 (0xc7) | R16F |
| 202 (0xca) | RG4I |
| 203 (0xcb) | RG8I |
| 204 (0xcc) | RG16I |
| 205 (0xcd) | RG32I |
| 207 (0xcf) | RG16F |
| 211 (0xd3) | RGB8I |
| 212 (0xd4) | RGB16I |
| 213 (0xd5) | RGB32I |
| 215 (0xd7) | RGB16F |
| 218 (0xda) | RGBA4I |
| 219 (0xdb) | RGBA8I |
| 220 (0xdc) | RGBA16I |
| 221 (0xdd) | RGBA32I |
| 223 (0xdf) | RGBA16F |
| 224 (0xe0) | RGB5 A1 AU |
| 225 (0xe1) | RGB5 A1 PU |
| 226 (0xe2) | R5G6B5 AU |
| 227 (0xe3) | R5G6B5 PU |
| 231 (0xe7) | R32F RTZ |
| 232 (0xe8) | RGBA4 AU |
| 233 (0xe9) | RGBA4 PU |
| 237 (0xed) | RGBA8 TB |
| 238 (0xee) | RGB10 A2 TB |
| 239 (0xef) | RG32F RTZ |
| 240 (0xf0) | Tess Vertex Pack |
| 241 (0xf1) | RGB8 A2 AU |
| 242 (0xf2) | RGB8 A2 PU |
| 247 (0xf7) | RGB32F RTZ |
| 255 (0xff) | RGBA32F RTZ |

### Enum: RGB Component Order

Versions: v10-v14

| Value | Name |
|------:|------|
| 0 (0x0) | RGBA |
| 2 (0x2) | GRBA |
| 4 (0x4) | BGRA |
| 8 (0x8) | ARGB |
| 10 (0xa) | AGRB |
| 12 (0xc) | ABGR |
| 16 (0x10) | RGB1 |
| 18 (0x12) | GRB1 |
| 20 (0x14) | BGR1 |
| 24 (0x18) | 1RGB |
| 26 (0x1a) | 1GRB |
| 28 (0x1c) | 1BGR |
| 226 (0xe2) | RRRR |
| 227 (0xe3) | RRR1 |
| 228 (0xe4) | RRRA |
| 229 (0xe5) | 000A |
| 230 (0xe6) | 0001 |
| 231 (0xe7) | 0000 |
| 232 (0xe8) | Snap4 v9 |
| 233 (0xe9) | Snap4 v10 |
| 234 (0xea) | Snap4 v11 |
| 235 (0xeb) | Snap4 v12 |
| 236 (0xec) | Snap4 v13 |
| 237 (0xed) | Snap4 v14 |
| 238 (0xee) | Snap4 v15 |
| 239 (0xef) | Snap4 v16 |
| 240 (0xf0) | R000 |
| 242 (0xf2) | RBGA |

### Enum: RGB Component Order

Versions: v15

| Value | Name |
|------:|------|
| 0 (0x0) | RGBA |
| 2 (0x2) | GRBA |
| 4 (0x4) | BGRA |
| 8 (0x8) | ARGB |
| 10 (0xa) | AGRB |
| 12 (0xc) | ABGR |
| 16 (0x10) | RGB1 |
| 18 (0x12) | GRB1 |
| 20 (0x14) | BGR1 |
| 24 (0x18) | 1RGB |
| 26 (0x1a) | 1GRB |
| 28 (0x1c) | 1BGR |
| 226 (0xe2) | RRRR |
| 227 (0xe3) | RRR1 |
| 228 (0xe4) | RRRA |
| 229 (0xe5) | 000A |
| 240 (0xf0) | R000 |
| 242 (0xf2) | RBGA |

### Enum: YUV Swizzle

Versions: v10-v13

| Value | Name |
|------:|------|
| 0 (0x0) | YUVA |
| 1 (0x1) | YVUA |
| 2 (0x2) | UYVA |
| 3 (0x3) | UVYA |
| 4 (0x4) | VUYA |
| 5 (0x5) | VYUA |
| 6 (0x6) | Y00A |
| 7 (0x7) | YXXA |

### Enum: YUV Swizzle

Versions: v14-v15

| Value | Name |
|------:|------|
| 0 (0x0) | YUVA |
| 1 (0x1) | YVUA |
| 2 (0x2) | UYVA |
| 3 (0x3) | UVYA |
| 4 (0x4) | VUYA |
| 5 (0x5) | VYUA |

### Enum: YUV Conversion Mode

Versions: v10-v15

| Value | Name |
|------:|------|
| 0 (0x0) | No Conversion |
| 3 (0x3) | BT 601 |
| 4 (0x4) | BT 709 |
| 6 (0x6) | BT 2020 |

### Enum: YUV Writeback Format

Versions: v10-v15

| Value | Name |
|------:|------|
| 0 (0x0) | Y8U8V8 |
| 1 (0x1) | Y8U8V8A8 |
| 2 (0x2) | Y8U8Y8V8 |
| 3 (0x3) | V8Y8U8Y8 |
| 4 (0x4) | Y8 U8V8 422 |
| 5 (0x5) | Y8 U8 V8 422 |
| 6 (0x6) | Y8 U8V8 420 |
| 7 (0x7) | Y8 U8 V8 420 |
| 8 (0x8) | Y10U10V10A2 |
| 10 (0xa) | YUYAAYVYAA |
| 16 (0x10) | Y10X6U10X6V10X6 |
| 17 (0x11) | Y10X6U10X6V10X6A10X6 |
| 18 (0x12) | Y10X6U10X6Y10X6V10X6 |
| 19 (0x13) | V10X6Y10X6U10X6Y10X6 |
| 20 (0x14) | Y10X6 U10X6V10X6 422 |
| 22 (0x16) | Y10X6 U10X6V10X6 420 |

### Enum: YUV Cr Siting

Versions: v10-v13

| Value | Name |
|------:|------|
| 0 (0x0) | Co-Sited |
| 1 (0x1) | Center Y |
| 2 (0x2) | Center X |
| 3 (0x3) | Center |
| 4 (0x4) | One Quarter |
| 5 (0x5) | Three Quarters |
| 7 (0x7) | Replicated |

### Enum: YUV Cr Siting

Versions: v14-v15

| Value | Name |
|------:|------|
| 0 (0x0) | Co-Sited |
| 1 (0x1) | Center Y |
| 2 (0x2) | Center X |
| 3 (0x3) | Center |
| 7 (0x7) | Replicated |

### Enum: ASTC 2D Dimension

Versions: v10-v15

| Value | Name |
|------:|------|
| 0 (0x0) | 4 |
| 1 (0x1) | 5 |
| 2 (0x2) | 6 |
| 4 (0x4) | 8 |
| 6 (0x6) | 10 |
| 7 (0x7) | 12 |

### Enum: ASTC 3D Dimension

Versions: v10-v15

| Value | Name |
|------:|------|
| 0 (0x0) | 4 |
| 1 (0x1) | 5 |
| 2 (0x2) | 6 |
| 3 (0x3) | 3 |

### Enum: Pixel Kill

Versions: v10-v11

| Value | Name |
|------:|------|
| 0 (0x0) | Force Early |
| 2 (0x2) | Weak Early |
| 3 (0x3) | Force Late |

### Enum: Pixel Kill

Versions: v12-v15

| Value | Name |
|------:|------|
| 0 (0x0) | Force Early |
| 1 (0x1) | Strong Early |
| 2 (0x2) | Weak Early |
| 3 (0x3) | Force Late |

### Enum: Block Format

Versions: v10-v15

| Value | Name |
|------:|------|
| 0 (0x0) | No Write |
| 1 (0x1) | Tiled U-Interleaved |
| 2 (0x2) | Linear |
| 8 (0x8) | Interleaved 64k |
| 12 (0xc) | AFBC |
| 13 (0xd) | AFBC Tiled |

### Enum: Writeback Mode

Versions: v10-v15

| Value | Name |
|------:|------|
| 0 (0x0) | Compat |
| 6 (0x6) | AFRC RGB |
| 7 (0x7) | AFRC YUV |

### Enum: Mipmap Mode

Versions: v10-v15

| Value | Name |
|------:|------|
| 0 (0x0) | Nearest |
| 1 (0x1) | None |
| 2 (0x2) | Performance Trilinear |
| 3 (0x3) | Trilinear |

### Enum: LOD Algorithm

Versions: v10-v15

| Value | Name |
|------:|------|
| 0 (0x0) | Isotropic |
| 3 (0x3) | Anisotropic |

### Enum: MSAA

Versions: v10

| Value | Name |
|------:|------|
| 0 (0x0) | Single |
| 1 (0x1) | Average |
| 2 (0x2) | Multiple |
| 3 (0x3) | Layered |

### Enum: MSAA

Versions: v11-v15

| Value | Name |
|------:|------|
| 0 (0x0) | Single |
| 1 (0x1) | Average |
| 3 (0x3) | Layered |

### Enum: Index Type

Versions: v10-v15

| Value | Name |
|------:|------|
| 0 (0x0) | None |
| 1 (0x1) | UINT8 |
| 2 (0x2) | UINT16 |
| 3 (0x3) | UINT32 |

### Enum: Occlusion Mode

Versions: v10-v15

| Value | Name |
|------:|------|
| 0 (0x0) | Disabled |
| 1 (0x1) | Predicate |
| 3 (0x3) | Counter |

### Enum: Stencil Op

Versions: v10-v15

| Value | Name |
|------:|------|
| 0 (0x0) | Keep |
| 1 (0x1) | Replace |
| 2 (0x2) | Zero |
| 3 (0x3) | Invert |
| 4 (0x4) | Incr Wrap |
| 5 (0x5) | Decr Wrap |
| 6 (0x6) | Incr Sat |
| 7 (0x7) | Decr Sat |

### Enum: Texture Dimension

Versions: v10-v15

| Value | Name |
|------:|------|
| 0 (0x0) | Cube |
| 1 (0x1) | 1D |
| 2 (0x2) | 2D |
| 3 (0x3) | 3D |
| 4 (0x4) | 2D Image Crop |

### Enum: Wrap Mode

Versions: v10-v15

| Value | Name |
|------:|------|
| 8 (0x8) | Repeat |
| 9 (0x9) | Clamp to Edge |
| 11 (0xb) | Clamp to Border |
| 12 (0xc) | Mirrored Repeat |
| 13 (0xd) | Mirrored Clamp to Edge |
| 15 (0xf) | Mirrored Clamp to Border |

### Enum: Tile Render Order

Versions: v10-v15

| Value | Name |
|------:|------|
| 0 (0x0) | Z Order |
| 1 (0x1) | Horizontal |
| 2 (0x2) | Vertical |
| 5 (0x5) | Reverse horizontal |
| 6 (0x6) | Reverse vertical |

### Enum: Task Axis

Versions: v10-v15

| Value | Name |
|------:|------|
| 0 (0x0) | X |
| 1 (0x1) | Y |
| 2 (0x2) | Z |

### Enum: Attribute Frequency

Versions: v10-v15

| Value | Name |
|------:|------|
| 0 (0x0) | Vertex |
| 1 (0x1) | Instance |

### Descriptor Header

Versions: v10-v15; size 4 bytes (1 words); alignment 32 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 3:0 | Type | enum Descriptor Type | default Null |
| 0 | 31:4 | Ignore | uint |  |

### Null Descriptor

Versions: v10-v15; size 32 bytes (8 words); alignment 32 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 3:0 | Type | enum Descriptor Type | default Null |

### Attribute

Versions: v10-v15; size 32 bytes (8 words); alignment 32 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 3:0 | Type | enum Descriptor Type | default Attribute |
| 0 | 7:4 | Attribute type | enum Attribute Type |  |
| 0 | 8 | Offset enable | bool |  |
| 0 | 31:10 | Format | Pixel Format |  |
| 1 | 5:0 | Table | uint |  |
| 1 | 7:6 | Frequency | enum Attribute Frequency |  |
| 1 | 28:24 | Divisor R | uint |  |
| 1 | 29 | Divisor E | uint |  |
| 2 | 31:0 | Offset | int |  |
| 3 | 31:0 | Buffer index | uint |  |
| 4 | 31:0 | Stride | uint |  |
| 4 | 15:0 | Attribute stride | uint |  |
| 4 | 31:16 | Packet stride | uint |  |
| 5 | 31:0 | Divisor D | uint |  |

### Enum: Blend Operand A

Versions: v10-v15

| Value | Name |
|------:|------|
| 1 (0x1) | Zero |
| 2 (0x2) | Src |
| 3 (0x3) | Dest |

### Enum: Blend Operand B

Versions: v10-v15

| Value | Name |
|------:|------|
| 0 (0x0) | Src Minus Dest |
| 1 (0x1) | Src Plus Dest |
| 2 (0x2) | Src |
| 3 (0x3) | Dest |

### Enum: Blend Operand C

Versions: v10-v15

| Value | Name |
|------:|------|
| 1 (0x1) | Zero |
| 2 (0x2) | Src |
| 3 (0x3) | Dest |
| 4 (0x4) | Src x 2 |
| 5 (0x5) | Src Alpha |
| 6 (0x6) | Dest Alpha |
| 7 (0x7) | Constant |

### Blend Function

Versions: v10-v15

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 1:0 | A | enum Blend Operand A |  |
| 0 | 3 | Negate A | bool |  |
| 0 | 5:4 | B | enum Blend Operand B |  |
| 0 | 7 | Negate B | bool |  |
| 0 | 10:8 | C | enum Blend Operand C |  |
| 0 | 11 | Invert C | bool |  |

### Blend Equation

Versions: v10-v15; size 4 bytes (1 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 11:0 | RGB | Blend Function |  |
| 0 | 23:12 | Alpha | Blend Function |  |
| 0 | 31:28 | Color Mask | uint |  |

### Enum: Register File Format

Versions: v10-v15

| Value | Name |
|------:|------|
| 0 (0x0) | F16 |
| 1 (0x1) | F32 |
| 2 (0x2) | I32 |
| 3 (0x3) | U32 |
| 4 (0x4) | I16 |
| 5 (0x5) | U16 |

### Enum: Blend Mode

Versions: v10-v15

| Value | Name |
|------:|------|
| 0 (0x0) | Shader |
| 1 (0x1) | Opaque |
| 2 (0x2) | Fixed-Function |
| 3 (0x3) | Off |

### Blend Shader

Versions: v10-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 1 | 31:4 | PC | uint | stored as value>>4 |

### Internal Conversion

Versions: v10-v15; size 4 bytes (1 words); alignment 4 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 21:0 | Memory Format | Pixel Format |  |
| 0 | 22 | Raw | bool |  |

### Blend Fixed-Function

Versions: v10-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 4:3 | Num Comps | uint | default 1; stored as value-1 |
| 0 | 19:16 | RT | uint |  |
| 1 | 31:0 | Conversion | Internal Conversion |  |

### Internal Blend

Versions: v10-v15; alignment 8 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 1:0 | Mode | enum Blend Mode |  |
| 0 | 63:0 | Shader | Blend Shader |  |
| 0 | 63:0 | Fixed-Function | Blend Fixed-Function |  |

### Blend

Versions: v10-v15; size 16 bytes (4 words); alignment 64 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 0 | Load Destination | bool | default false |
| 0 | 8 | Alpha To One | bool |  |
| 0 | 9 | Enable | bool | default true |
| 0 | 10 | sRGB | bool | default false |
| 0 | 11 | Round to FB precision | bool | default false |
| 0 | 31:16 | Blend Constant | uint |  |
| 1 | 31:0 | Equation | Blend Equation |  |
| 2 | 63:0 | Internal | Internal Blend |  |

### Buffer

Versions: v10; size 32 bytes (8 words); alignment 32 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 3:0 | Type | enum Descriptor Type | default Buffer |
| 0 | 7:4 | Buffer type | enum Buffer Type | default Simple |
| 1 | 31:0 | Size | uint |  |
| 2 | 63:0 | Address | address |  |
| 4 | 31:0 | Stride | uint |  |
| 4 | 15:0 | Packet stride | uint | stored as value>>6 |
| 4 | 31:16 | Attribute stride | uint |  |
| 7 | 31:0 | Conversion | Internal Conversion |  |

### Buffer

Versions: v11-v15; size 32 bytes (8 words); alignment 32 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 3:0 | Type | enum Descriptor Type | default Buffer |
| 0 | 7:4 | Buffer type | enum Buffer Type | default Simple |
| 1 | 31:0 | Size | uint |  |
| 2 | 63:0 | Address | address |  |
| 4 | 31:0 | Stride | uint |  |
| 4 | 15:0 | Packet stride | uint | stored as value>>6 |
| 4 | 31:16 | Attribute stride | uint |  |
| 5 | 31:0 | Size hi | uint |  |
| 7 | 31:0 | Conversion | Internal Conversion |  |

### Enum: Point Size Array Format

Versions: v10-v12

| Value | Name |
|------:|------|
| 0 (0x0) | None |
| 2 (0x2) | FP16 |
| 3 (0x3) | FP32 |

### Enum: FIFO format

Versions: v10-v15

| Value | Name |
|------:|------|
| 0 (0x0) | Auto |
| 1 (0x1) | Basic |
| 2 (0x2) | Extended |

### Primitive Flags

Versions: v10-v12; size 4 bytes (1 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 3:0 | Draw mode | enum Draw Mode | default None |
| 0 | 10:8 | Index type | enum Index Type | default None |
| 0 | 12:11 | Point size array format | enum Point Size Array Format |  |
| 0 | 13 | Primitive Index Enable | bool |  |
| 0 | 14 | Primitive Index Override | bool |  |
| 0 | 15 | Allow rotating primitives | bool |  |
| 0 | 16 | Low Depth Cull | bool | default true |
| 0 | 17 | High Depth Cull | bool | default true |
| 0 | 18 | Secondary Shader | bool |  |
| 0 | 19 | Primitive restart | bool |  |
| 0 | 20 | Layer index enable | bool |  |
| 0 | 21 | Scissor array enable | bool |  |
| 0 | 23:22 | Position FIFO format | enum FIFO format |  |
| 0 | 31:24 | View mask | hex |  |

### Primitive Flags

Versions: v13; size 4 bytes (1 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 3:0 | Draw mode | enum Draw Mode | default None |
| 0 | 10:8 | Index type | enum Index Type | default None |
| 0 | 13 | Primitive Index Enable | bool |  |
| 0 | 14 | Primitive Index Override | bool |  |
| 0 | 15 | Allow rotating primitives | bool |  |
| 0 | 16 | Low Depth Cull | bool | default true |
| 0 | 17 | High Depth Cull | bool | default true |
| 0 | 18 | Secondary Shader | bool |  |
| 0 | 19 | Primitive restart | bool |  |
| 0 | 20 | Layer index enable | bool |  |
| 0 | 21 | Scissor array enable | bool |  |
| 0 | 23:22 | Position FIFO format | enum FIFO format |  |
| 0 | 31:24 | View mask | hex |  |

### Primitive Flags

Versions: v14-v15; size 4 bytes (1 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 3:0 | Draw mode | enum Draw Mode | default None |
| 0 | 10:8 | Index type | enum Index Type | default None |
| 0 | 13 | Primitive Index Enable | bool |  |
| 0 | 14 | Primitive Index Override | bool |  |
| 0 | 15 | Allow rotating primitives | bool |  |
| 0 | 16 | Low Depth Cull | bool | default true |
| 0 | 17 | High Depth Cull | bool | default true |
| 0 | 18 | Secondary Shader | bool |  |
| 0 | 19 | Primitive restart | bool |  |
| 0 | 20 | Layer index enable | bool |  |
| 0 | 21 | Scissor array enable | bool |  |
| 0 | 23:22 | Position FIFO format | enum FIFO format |  |
| 0 | 31:24 | Layer index | uint |  |

### Primitive

Versions: v10-v11

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 7:0 | Draw mode | enum Draw Mode | default None |
| 0 | 10:8 | Index type | enum Index Type | default None |
| 0 | 12:11 | Point size array format | enum Point Size Array Format |  |
| 0 | 13 | Primitive Index Enable | bool |  |
| 0 | 14 | Primitive Index Override | bool |  |
| 0 | 15 | Allow rotating primitives | bool |  |
| 0 | 16 | Low Depth Cull | bool | default true |
| 0 | 17 | High Depth Cull | bool | default true |
| 0 | 18 | Secondary Shader | bool |  |
| 0 | 19 | Primitive restart | bool |  |
| 0 | 20 | Layer index enable | bool |  |
| 0 | 21 | Scissor array enable | bool |  |
| 1 | 31:0 | Base vertex offset | int |  |
| 2 | 31:0 | Instance offset | uint |  |
| 3 | 31:0 | Index count | uint |  |

### Primitive

Versions: v12-v15

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 7:0 | Draw mode | enum Draw Mode | default None |
| 0 | 10:8 | Index type | enum Index Type | default None |
| 0 | 13 | Primitive Index Enable | bool |  |
| 0 | 14 | Primitive Index Override | bool |  |
| 0 | 15 | Allow rotating primitives | bool |  |
| 0 | 16 | Low Depth Cull | bool | default true |
| 0 | 17 | High Depth Cull | bool | default true |
| 0 | 18 | Secondary Shader | bool |  |
| 0 | 19 | Primitive restart | bool |  |
| 0 | 20 | Layer index enable | bool |  |
| 0 | 21 | Scissor array enable | bool |  |
| 1 | 31:0 | Base vertex offset | int |  |
| 2 | 31:0 | Instance offset | uint |  |
| 3 | 31:0 | Index count | uint |  |

### Enum: Reduction Mode

Versions: v10-v15

| Value | Name |
|------:|------|
| 0 (0x0) | Average |
| 2 (0x2) | Minimum |
| 3 (0x3) | Maximum |

### Sampler

Versions: v10-v15; size 32 bytes (8 words); alignment 32 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 3:0 | Type | enum Descriptor Type | default Sampler |
| 0 | 5:4 | Reduction mode | enum Reduction Mode | default Average |
| 0 | 11:8 | Wrap Mode R | enum Wrap Mode | default Clamp to Edge |
| 0 | 15:12 | Wrap Mode T | enum Wrap Mode | default Clamp to Edge |
| 0 | 19:16 | Wrap Mode S | enum Wrap Mode | default Clamp to Edge |
| 0 | 21 | Round to nearest even | bool | default true |
| 0 | 22 | sRGB override | bool | default false |
| 0 | 23 | Seamless Cube Map | bool | default true |
| 0 | 24 | Clamp integer coordinates | bool |  |
| 0 | 25 | Normalized Coordinates | bool | default true |
| 0 | 26 | Clamp integer array indices | bool | default true |
| 0 | 27 | Minify nearest | bool | default false |
| 0 | 28 | Magnify nearest | bool | default false |
| 0 | 29 | Magnify cutoff | bool | default false |
| 0 | 31:30 | Mipmap Mode | enum Mipmap Mode | default Nearest |
| 1 | 12:0 | Minimum LOD | ulod | default 0 |
| 1 | 15:13 | Compare Function | enum Func | default Never |
| 1 | 28:16 | Maximum LOD | ulod | default 0 |
| 2 | 15:0 | LOD bias | slod | default 0 |
| 2 | 20:16 | Maximum anisotropy | uint | default 1; stored as value-1 |
| 2 | 25:24 | LOD algorithm | enum LOD Algorithm | default Isotropic |
| 4 | 31:0 | Border Color R | uint/float | default 0.0 |
| 5 | 31:0 | Border Color G | uint/float | default 0.0 |
| 6 | 31:0 | Border Color B | uint/float | default 0.0 |
| 7 | 31:0 | Border Color A | uint/float | default 0.0 |

### Enum: Plane Type

Versions: v10-v15

| Value | Name |
|------:|------|
| 0 (0x0) | Null |
| 1 (0x1) | Generic |
| 4 (0x4) | ASTC 2D |
| 5 (0x5) | ASTC 3D |
| 6 (0x6) | AFBC |
| 8 (0x8) | Chroma 2p |
| 10 (0xa) | AFRC |
| 11 (0xb) | AFRC Chroma 2p |

### Enum: Clump Ordering

Versions: v10-v15

| Value | Name |
|------:|------|
| 1 (0x1) | Tiled U-Interleaved |
| 2 (0x2) | Linear |
| 3 (0x3) | Block-linear interleaved 16x16 |
| 4 (0x4) | Block-linear interleaved 8x16 |
| 5 (0x5) | Block-linear interleaved 8x8 |
| 8 (0x8) | Interleaved 64k |

### Enum: Clump Format

Versions: v10-v13

| Value | Name |
|------:|------|
| 0 (0x0) | RAW8 |
| 1 (0x1) | RAW16 |
| 2 (0x2) | RAW32 |
| 3 (0x3) | RAW64 |
| 4 (0x4) | RAW128 |
| 8 (0x8) | RAW24 |
| 9 (0x9) | RAW48 |
| 10 (0xa) | RAW96 |
| 16 (0x10) | D32X32 |
| 17 (0x11) | X32D32 |
| 18 (0x12) | X32S8X24 |
| 19 (0x13) | X24S8X32 |
| 20 (0x14) | X24S8 |
| 21 (0x15) | S8X24 |
| 22 (0x16) | S8 |
| 24 (0x18) | L4A4 |
| 25 (0x19) | L8A8 |
| 26 (0x1a) | A8 |
| 32 (0x20) | ETC2 RGB8 |
| 33 (0x21) | ETC2 R11 UNORM |
| 34 (0x22) | ETC2 R11 SNORM |
| 35 (0x23) | ETC2 RG11 UNORM |
| 36 (0x24) | ETC2 RG11 SNORM |
| 37 (0x25) | ETC2 RGBA8 |
| 38 (0x26) | ETC2 RGB8A1 |
| 48 (0x30) | BC1 UNORM |
| 49 (0x31) | BC2 UNORM |
| 50 (0x32) | BC3 UNORM |
| 51 (0x33) | BC4 UNORM |
| 52 (0x34) | BC4 SNORM |
| 53 (0x35) | BC5 UNORM |
| 54 (0x36) | BC5 SNORM |
| 55 (0x37) | BC6H UF16 |
| 56 (0x38) | BC6H SF16 |
| 57 (0x39) | BC7 UNORM |
| 64 (0x40) | Y8 UV8 422 |
| 65 (0x41) | Y10 UV10 422 |
| 67 (0x43) | Y16 UV16 422 |
| 72 (0x48) | Y8 UV8 420 |
| 73 (0x49) | Y10 UV10 420 |
| 75 (0x4b) | Y16 UV16 420 |
| 76 (0x4c) | YUV420 10x6 |
| 120 (0x78) | RAW10 |
| 121 (0x79) | RAW12 |
| 124 (0x7c) | R8G8B8G8 |
| 125 (0x7d) | G8R8G8B8 |

### Enum: Clump Format

Versions: v14-v15

| Value | Name |
|------:|------|
| 0 (0x0) | RAW8 |
| 1 (0x1) | RAW16 |
| 2 (0x2) | RAW32 |
| 3 (0x3) | RAW64 |
| 4 (0x4) | RAW128 |
| 8 (0x8) | RAW24 |
| 9 (0x9) | RAW48 |
| 10 (0xa) | RAW96 |
| 16 (0x10) | D32X32 |
| 17 (0x11) | X32D32 |
| 18 (0x12) | X32S8X24 |
| 19 (0x13) | X24S8X32 |
| 20 (0x14) | X24S8 |
| 21 (0x15) | S8X24 |
| 22 (0x16) | S8 |
| 24 (0x18) | L4A4 |
| 25 (0x19) | L8A8 |
| 26 (0x1a) | A8 |
| 32 (0x20) | ETC2 RGB8 |
| 33 (0x21) | ETC2 R11 UNORM |
| 34 (0x22) | ETC2 R11 SNORM |
| 35 (0x23) | ETC2 RG11 UNORM |
| 36 (0x24) | ETC2 RG11 SNORM |
| 37 (0x25) | ETC2 RGBA8 |
| 38 (0x26) | ETC2 RGB8A1 |
| 48 (0x30) | BC1 UNORM |
| 49 (0x31) | BC2 UNORM |
| 50 (0x32) | BC3 UNORM |
| 51 (0x33) | BC4 UNORM |
| 52 (0x34) | BC4 SNORM |
| 53 (0x35) | BC5 UNORM |
| 54 (0x36) | BC5 SNORM |
| 55 (0x37) | BC6H UF16 |
| 56 (0x38) | BC6H SF16 |
| 57 (0x39) | BC7 UNORM |
| 116 (0x74) | R10 PACKED |
| 117 (0x75) | R10G10 PACKED |
| 119 (0x77) | R10G10B10A10 PACKED |
| 120 (0x78) | RAW10 |
| 121 (0x79) | RAW12 |
| 124 (0x7c) | R8G8B8G8 |
| 125 (0x7d) | G8R8G8B8 |

### Enum: AFBC Superblock Size

Versions: v10-v15

| Value | Name |
|------:|------|
| 0 (0x0) | 16x16 |
| 1 (0x1) | 32x8 |
| 2 (0x2) | 64x4 |

### Enum: AFBC Compression Mode

Versions: v10-v13

| Value | Name |
|------:|------|
| 0 (0x0) | R8 |
| 1 (0x1) | R16 |
| 3 (0x3) | R8G8 |
| 4 (0x4) | R5G6B5 |
| 5 (0x5) | R4G4B4A4 |
| 6 (0x6) | R5G5B5A1 |
| 8 (0x8) | R16G16 |
| 9 (0x9) | R8G8B8 |
| 10 (0xa) | R8G8B8A8 |
| 11 (0xb) | R10G10B10A2 |
| 12 (0xc) | R11G11B10 |
| 14 (0xe) | S8 |
| 15 (0xf) | X24S8 |
| 16 (0x10) | R16G16B16 |
| 17 (0x11) | R16G16B16A16 |
| 23 (0x17) | R10G10B10A10 |
| 32 (0x20) | YUV420 6c8 |
| 34 (0x22) | YUV420 2c8 |
| 35 (0x23) | YUV420 1c8 |
| 37 (0x25) | YUV422 4c8 |
| 38 (0x26) | YUV422 2c8 |
| 39 (0x27) | YUV422 1c8 |
| 40 (0x28) | YUV420 6c10 |
| 42 (0x2a) | YUV420 2c10 |
| 43 (0x2b) | YUV420 1c10 |
| 45 (0x2d) | YUV422 4c10 |
| 46 (0x2e) | YUV422 2c10 |
| 47 (0x2f) | YUV422 1c10 |

### Enum: AFBC Compression Mode

Versions: v14-v15

| Value | Name |
|------:|------|
| 0 (0x0) | R8 |
| 1 (0x1) | R16 |
| 3 (0x3) | R8G8 |
| 4 (0x4) | R5G6B5 |
| 5 (0x5) | R4G4B4A4 |
| 6 (0x6) | R5G5B5A1 |
| 8 (0x8) | R16G16 |
| 9 (0x9) | R8G8B8 |
| 10 (0xa) | R8G8B8A8 |
| 11 (0xb) | R10G10B10A2 |
| 12 (0xc) | R11G11B10 |
| 14 (0xe) | S8 |
| 15 (0xf) | X24S8 |
| 16 (0x10) | R16G16B16 |
| 17 (0x11) | R16G16B16A16 |
| 20 (0x14) | R10 |
| 21 (0x15) | R10G10 |
| 23 (0x17) | R10G10B10A10 |
| 32 (0x20) | Y8U8V8 420 |
| 37 (0x25) | Y8U8Y8V8 422 |
| 40 (0x28) | Y10U10V10 420 |
| 45 (0x2d) | Y10U10Y10V10 422 |

### Enum: AFRC Block Size

Versions: v10-v15

| Value | Name |
|------:|------|
| 4 (0x4) | 16 |
| 5 (0x5) | 24 |
| 6 (0x6) | 32 |

### Enum: AFRC Format

Versions: v10-v13

| Value | Name |
|------:|------|
| 0 (0x0) | R8 SCAN |
| 1 (0x1) | R8G8 SCAN |
| 2 (0x2) | R8G8B8 SCAN |
| 3 (0x3) | R8G8B8A8 SCAN |
| 4 (0x4) | R8 ROT |
| 5 (0x5) | R8G8 ROT |
| 6 (0x6) | R8G8B8 ROT |
| 7 (0x7) | R8G8B8A8 ROT |
| 11 (0xb) | R10G10B10A10 SCAN |
| 15 (0xf) | R10G10B10A10 ROT |
| 64 (0x40) | R8_444 SCAN |
| 65 (0x41) | R8_422 SCAN |
| 66 (0x42) | R8_420 SCAN |
| 68 (0x44) | R8_444 ROT |
| 69 (0x45) | R8_422 ROT |
| 70 (0x46) | R8_420 ROT |
| 72 (0x48) | R8G8_444 SCAN |
| 73 (0x49) | R8G8_422 SCAN |
| 74 (0x4a) | R8G8_420 SCAN |
| 76 (0x4c) | R8G8_444 ROT |
| 77 (0x4d) | R8G8_422 ROT |
| 78 (0x4e) | R8G8_420 ROT |
| 80 (0x50) | R10_444 SCAN |
| 81 (0x51) | R10_422 SCAN |
| 82 (0x52) | R10_420 SCAN |
| 84 (0x54) | R10_444 ROT |
| 85 (0x55) | R10_422 ROT |
| 86 (0x56) | R10_420 ROT |
| 89 (0x59) | R10G10_422 SCAN |
| 90 (0x5a) | R10G10_420 SCAN |
| 93 (0x5d) | R10G10_422 ROT |
| 94 (0x5e) | R10G10_420 ROT |
| 256 (0x100) | INVALID |

### Enum: AFRC Format

Versions: v14-v15

| Value | Name |
|------:|------|
| 0 (0x0) | R8 SCAN |
| 1 (0x1) | R8G8 SCAN |
| 2 (0x2) | R8G8B8 SCAN |
| 3 (0x3) | R8G8B8A8 SCAN |
| 4 (0x4) | R8 ROT |
| 5 (0x5) | R8G8 ROT |
| 6 (0x6) | R8G8B8 ROT |
| 7 (0x7) | R8G8B8A8 ROT |
| 8 (0x8) | R10 SCAN |
| 9 (0x9) | R10G10 SCAN |
| 11 (0xb) | R10G10B10A10 SCAN |
| 12 (0xc) | R10 ROT |
| 13 (0xd) | R10G10 ROT |
| 15 (0xf) | R10G10B10A10 ROT |
| 256 (0x100) | INVALID |

### Texture

Versions: v10-v13; size 32 bytes (8 words); alignment 32 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 3:0 | Type | enum Descriptor Type | default Texture |
| 0 | 6:4 | Dimension | enum Texture Dimension |  |
| 0 | 8 | Sample corner position | bool | default false |
| 0 | 9 | Normalize coordinates | bool | default false |
| 0 | 31:10 | Format | Pixel Format |  |
| 1 | 15:0 | Width | uint | stored as value-1 |
| 1 | 31:16 | Height | uint | stored as value-1 |
| 2 | 11:0 | Swizzle | Component Swizzle |  |
| 2 | 12 | Texel interleave | bool |  |
| 2 | 20:16 | Levels | uint | default 1; stored as value-1 |
| 2 | 28:24 | Minimum level | uint |  |
| 3 | 12:0 | Minimum LOD | ulod | default 0 |
| 3 | 15:13 | Sample count | uint | default 1; stored as log2(value) |
| 3 | 28:16 | Maximum LOD | ulod | default 0 |
| 4 | 63:0 | Surfaces | address |  |
| 6 | 15:0 | Array size | uint | default 1; stored as value-1 |
| 7 | 15:0 | Depth | uint | default 1; stored as value-1 |

### Texture

Versions: v14-v15; size 32 bytes (8 words); alignment 32 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 3:0 | Type | enum Descriptor Type | default Texture |
| 0 | 6:4 | Dimension | enum Texture Dimension |  |
| 0 | 8 | Sample corner position | bool | default false |
| 0 | 31:10 | Format | Pixel Format |  |
| 1 | 15:0 | Width | uint | stored as value-1 |
| 1 | 31:16 | Height | uint | stored as value-1 |
| 2 | 11:0 | Swizzle | Component Swizzle |  |
| 2 | 12 | Texel interleave | bool |  |
| 2 | 20:16 | Levels | uint | default 1; stored as value-1 |
| 2 | 28:24 | Minimum level | uint |  |
| 3 | 12:0 | Minimum LOD | ulod | default 0 |
| 3 | 15:13 | Sample count | uint | default 1; stored as log2(value) |
| 3 | 28:16 | Maximum LOD | ulod | default 0 |
| 4 | 63:0 | Surfaces | address |  |
| 6 | 15:0 | Array size | uint | default 1; stored as value-1 |
| 7 | 15:0 | Depth | uint | default 1; stored as value-1 |

### Plane Header

Versions: v10-v12; size 4 bytes (1 words); alignment 32 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 3:0 | Type | enum Descriptor Type | default Plane |
| 0 | 7:4 | Plane type | enum Plane Type | default Null |
| 0 | 31:8 | Ignore | uint |  |

### Plane Header

Versions: v13-v15; size 4 bytes (1 words); alignment 32 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 3:0 | Type | enum Descriptor Type |  |
| 0 | 7:4 | Plane type | enum Plane Type |  |
| 0 | 31:8 | Ignore | uint |  |

### Null Plane

Versions: v10-v15; size 32 bytes (8 words); alignment 32 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 3:0 | Type | enum Descriptor Type | default Plane |
| 0 | 7:4 | Plane type | enum Plane Type | default Null |

### Generic Plane

Versions: v10; size 32 bytes (8 words); alignment 32 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 3:0 | Type | enum Descriptor Type | default Plane |
| 0 | 7:4 | Plane type | enum Plane Type | default Generic |
| 0 | 11:8 | Clump ordering | enum Clump Ordering |  |
| 0 | 31:24 | Clump format | enum Clump Format |  |
| 1 | 31:0 | Size | uint |  |
| 2 | 63:0 | Pointer | address |  |
| 4 | 31:0 | Row stride | uint |  |
| 6 | 31:0 | Slice stride | uint |  |
| 7 | 15:0 | Width | uint | default 1; stored as value-1 |
| 7 | 31:16 | Height | uint | default 1; stored as value-1 |

### Generic Plane

Versions: v11-v15; size 32 bytes (8 words); alignment 32 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 3:0 | Type | enum Descriptor Type | default Plane |
| 0 | 7:4 | Plane type | enum Plane Type | default Generic |
| 0 | 11:8 | Clump ordering | enum Clump Ordering |  |
| 0 | 31:24 | Clump format | enum Clump Format |  |
| 1 | 31:0 | Size | uint |  |
| 2 | 47:0 | Pointer | address |  |
| 3 | 31:16 | Size hi | uint |  |
| 4 | 26:0 | Row stride | uint |  |
| 4 | 31:27 | Slice stride hi | uint |  |
| 6 | 31:0 | Slice stride | uint |  |
| 7 | 15:0 | Width | uint | default 1; stored as value-1 |
| 7 | 31:16 | Height | uint | default 1; stored as value-1 |

### ASTC 2D Plane

Versions: v10; size 32 bytes (8 words); alignment 32 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 3:0 | Type | enum Descriptor Type | default Plane |
| 0 | 7:4 | Plane type | enum Plane Type | default ASTC 2D |
| 0 | 11:8 | Clump ordering | enum Clump Ordering |  |
| 0 | 24 | Decode HDR | bool |  |
| 0 | 25 | Decode Wide | bool |  |
| 0 | 28:26 | Block width | enum ASTC 2D Dimension |  |
| 0 | 31:29 | Block height | enum ASTC 2D Dimension |  |
| 1 | 31:0 | Size | uint |  |
| 2 | 63:0 | Pointer | address |  |
| 4 | 31:0 | Row stride | uint |  |
| 6 | 31:0 | Slice stride | uint |  |
| 7 | 15:0 | Width | uint | default 1; stored as value-1 |
| 7 | 31:16 | Height | uint | default 1; stored as value-1 |

### ASTC 2D Plane

Versions: v11-v15; size 32 bytes (8 words); alignment 32 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 3:0 | Type | enum Descriptor Type | default Plane |
| 0 | 7:4 | Plane type | enum Plane Type | default ASTC 2D |
| 0 | 11:8 | Clump ordering | enum Clump Ordering |  |
| 0 | 24 | Decode HDR | bool |  |
| 0 | 25 | Decode Wide | bool |  |
| 0 | 28:26 | Block width | enum ASTC 2D Dimension |  |
| 0 | 31:29 | Block height | enum ASTC 2D Dimension |  |
| 1 | 31:0 | Size | uint |  |
| 2 | 47:0 | Pointer | address |  |
| 3 | 31:16 | Size hi | uint |  |
| 4 | 26:0 | Row stride | uint |  |
| 4 | 31:27 | Slice stride hi | uint |  |
| 6 | 31:0 | Slice stride | uint |  |
| 7 | 15:0 | Width | uint | default 1; stored as value-1 |
| 7 | 31:16 | Height | uint | default 1; stored as value-1 |

### ASTC 3D Plane

Versions: v10; size 32 bytes (8 words); alignment 32 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 3:0 | Type | enum Descriptor Type | default Plane |
| 0 | 7:4 | Plane type | enum Plane Type | default ASTC 3D |
| 0 | 11:8 | Clump ordering | enum Clump Ordering |  |
| 0 | 24 | Decode HDR | bool |  |
| 0 | 25 | Decode Wide | bool |  |
| 0 | 27:26 | Block width | enum ASTC 3D Dimension |  |
| 0 | 29:28 | Block height | enum ASTC 3D Dimension |  |
| 0 | 31:30 | Block depth | enum ASTC 3D Dimension |  |
| 1 | 31:0 | Size | uint |  |
| 2 | 63:0 | Pointer | address |  |
| 4 | 31:0 | Row stride | uint |  |
| 6 | 31:0 | Slice stride | uint |  |
| 7 | 15:0 | Width | uint | default 1; stored as value-1 |
| 7 | 31:16 | Height | uint | default 1; stored as value-1 |

### ASTC 3D Plane

Versions: v11-v15; size 32 bytes (8 words); alignment 32 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 3:0 | Type | enum Descriptor Type | default Plane |
| 0 | 7:4 | Plane type | enum Plane Type | default ASTC 3D |
| 0 | 11:8 | Clump ordering | enum Clump Ordering |  |
| 0 | 24 | Decode HDR | bool |  |
| 0 | 25 | Decode Wide | bool |  |
| 0 | 27:26 | Block width | enum ASTC 3D Dimension |  |
| 0 | 29:28 | Block height | enum ASTC 3D Dimension |  |
| 0 | 31:30 | Block depth | enum ASTC 3D Dimension |  |
| 1 | 31:0 | Size | uint |  |
| 2 | 47:0 | Pointer | address |  |
| 3 | 31:16 | Size hi | uint |  |
| 4 | 26:0 | Row stride | uint |  |
| 4 | 31:27 | Slice stride hi | uint |  |
| 6 | 31:0 | Slice stride | uint |  |
| 7 | 15:0 | Width | uint | default 1; stored as value-1 |
| 7 | 31:16 | Height | uint | default 1; stored as value-1 |

### AFBC Plane

Versions: v10; size 32 bytes (8 words); alignment 32 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 3:0 | Type | enum Descriptor Type | default Plane |
| 0 | 7:4 | Plane type | enum Plane Type | default AFBC |
| 0 | 10:8 | Superblock size | enum AFBC Superblock Size |  |
| 0 | 16 | YTR | bool |  |
| 0 | 17 | Split block | bool |  |
| 0 | 18 | Alpha hint | bool |  |
| 0 | 19 | Tiled header | bool |  |
| 0 | 20 | Prefetch | bool |  |
| 0 | 31:26 | Compression mode | enum AFBC Compression Mode |  |
| 1 | 31:0 | Size | uint |  |
| 2 | 63:0 | Pointer | address |  |
| 4 | 31:0 | Header row stride | uint |  |
| 5 | 31:0 | Header slice size | uint |  |
| 6 | 31:0 | Header slice stride | uint |  |
| 7 | 15:0 | Width | uint | default 1; stored as value-1 |
| 7 | 31:16 | Height | uint | default 1; stored as value-1 |

### AFBC Plane

Versions: v11-v15; size 32 bytes (8 words); alignment 32 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 3:0 | Type | enum Descriptor Type | default Plane |
| 0 | 7:4 | Plane type | enum Plane Type | default AFBC |
| 0 | 10:8 | Superblock size | enum AFBC Superblock Size |  |
| 0 | 16 | YTR | bool |  |
| 0 | 17 | Split block | bool |  |
| 0 | 18 | Alpha hint | bool |  |
| 0 | 19 | Tiled header | bool |  |
| 0 | 20 | Prefetch | bool |  |
| 0 | 31:26 | Compression mode | enum AFBC Compression Mode |  |
| 1 | 31:0 | Size | uint |  |
| 2 | 47:0 | Pointer | address |  |
| 3 | 31:16 | Size hi | uint |  |
| 4 | 26:0 | Header row stride | uint |  |
| 4 | 31:27 | Header slice stride hi | uint |  |
| 5 | 31:0 | Header slice size | uint |  |
| 6 | 31:0 | Header slice stride | uint |  |
| 7 | 15:0 | Width | uint | default 1; stored as value-1 |
| 7 | 31:16 | Height | uint | default 1; stored as value-1 |

### Chroma 2p Plane

Versions: v10; size 32 bytes (8 words); alignment 32 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 3:0 | Type | enum Descriptor Type | default Plane |
| 0 | 7:4 | Plane type | enum Plane Type | default Chroma 2p |
| 0 | 11:8 | Clump ordering | enum Clump Ordering |  |
| 0 | 31:24 | Clump format | enum Clump Format |  |
| 1 | 31:0 | Size | uint |  |
| 2 | 63:0 | Pointer | address |  |
| 4 | 31:0 | Row stride | uint |  |
| 5 | 15:0 | Width | uint | default 1; stored as value-1 |
| 5 | 31:16 | Height | uint | default 1; stored as value-1 |
| 6 | 63:0 | Secondary Pointer | address |  |

### Chroma 2p Plane

Versions: v11-v15; size 32 bytes (8 words); alignment 32 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 3:0 | Type | enum Descriptor Type | default Plane |
| 0 | 7:4 | Plane type | enum Plane Type | default Chroma 2p |
| 0 | 11:8 | Clump ordering | enum Clump Ordering |  |
| 0 | 31:24 | Clump format | enum Clump Format |  |
| 1 | 31:0 | Size | uint |  |
| 2 | 47:0 | Pointer | address |  |
| 3 | 31:16 | Size hi | uint |  |
| 4 | 26:0 | Row stride | uint |  |
| 5 | 15:0 | Width | uint | default 1; stored as value-1 |
| 5 | 31:16 | Height | uint | default 1; stored as value-1 |
| 6 | 63:0 | Secondary Pointer | address |  |

### AFRC Plane

Versions: v10; size 32 bytes (8 words); alignment 32 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 3:0 | Type | enum Descriptor Type | default Plane |
| 0 | 7:4 | Plane type | enum Plane Type | default AFRC |
| 0 | 15:8 | Codec arguments | uint |  |
| 0 | 23:20 | Block size | enum AFRC Block Size |  |
| 0 | 31:24 | Format | enum AFRC Format |  |
| 1 | 31:0 | Size | uint |  |
| 2 | 63:0 | Pointer | address |  |
| 4 | 31:0 | Row stride | uint |  |
| 6 | 31:0 | Slice stride | uint |  |
| 7 | 15:0 | Width | uint | default 1; stored as value-1 |
| 7 | 31:16 | Height | uint | default 1; stored as value-1 |

### AFRC Plane

Versions: v11-v15; size 32 bytes (8 words); alignment 32 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 3:0 | Type | enum Descriptor Type | default Plane |
| 0 | 7:4 | Plane type | enum Plane Type | default AFRC |
| 0 | 15:8 | Codec arguments | uint |  |
| 0 | 23:20 | Block size | enum AFRC Block Size |  |
| 0 | 31:24 | Format | enum AFRC Format |  |
| 1 | 31:0 | Size | uint |  |
| 2 | 47:0 | Pointer | address |  |
| 3 | 31:16 | Size hi | uint |  |
| 4 | 26:0 | Row stride | uint |  |
| 4 | 31:27 | Slice stride hi | uint |  |
| 6 | 31:0 | Slice stride | uint |  |
| 7 | 15:0 | Width | uint | default 1; stored as value-1 |
| 7 | 31:16 | Height | uint | default 1; stored as value-1 |

### AFRC Chroma 2p Plane

Versions: v10; size 32 bytes (8 words); alignment 32 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 3:0 | Type | enum Descriptor Type | default Plane |
| 0 | 7:4 | Plane type | enum Plane Type | default AFRC Chroma 2p |
| 0 | 15:8 | Codec arguments | uint |  |
| 0 | 23:20 | Block size | enum AFRC Block Size |  |
| 0 | 31:24 | Format | enum AFRC Format |  |
| 1 | 31:0 | Size | uint |  |
| 2 | 63:0 | Pointer | address |  |
| 4 | 31:0 | Row stride | uint |  |
| 5 | 15:0 | Width | uint | default 1; stored as value-1 |
| 5 | 31:16 | Height | uint | default 1; stored as value-1 |
| 6 | 63:0 | Secondary Pointer | address |  |

### AFRC Chroma 2p Plane

Versions: v11-v15; size 32 bytes (8 words); alignment 32 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 3:0 | Type | enum Descriptor Type | default Plane |
| 0 | 7:4 | Plane type | enum Plane Type | default AFRC Chroma 2p |
| 0 | 15:8 | Codec arguments | uint |  |
| 0 | 23:20 | Block size | enum AFRC Block Size |  |
| 0 | 31:24 | Format | enum AFRC Format |  |
| 1 | 31:0 | Size | uint |  |
| 2 | 47:0 | Pointer | address |  |
| 3 | 31:16 | Size hi | uint |  |
| 4 | 26:0 | Row stride | uint |  |
| 5 | 15:0 | Width | uint | default 1; stored as value-1 |
| 5 | 31:16 | Height | uint | default 1; stored as value-1 |
| 6 | 63:0 | Secondary Pointer | address |  |

### Enum: Shader Register Allocation

Versions: v10-v15

| Value | Name |
|------:|------|
| 0 (0x0) | 64 Per Thread |
| 2 (0x2) | 32 Per Thread |

### Enum: Flush to zero mode

Versions: v10-v15

| Value | Name |
|------:|------|
| 0 (0x0) | Preserve subnormals |
| 1 (0x1) | DX11 |
| 2 (0x2) | Always |
| 3 (0x3) | Abrupt |

### Preload

Versions: v10-v14; size 4 bytes (1 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 15:0 | R48-R63 | hex |  |
| 0 | 7 | R55 | bool |  |
| 0 | 8 | R56 | bool |  |
| 0 | 9 | R57 | bool |  |
| 0 | 10 | R58 | bool |  |
| 0 | 11 | R59 | bool |  |
| 0 | 12 | R60 | bool |  |
| 0 | 13 | R61 | bool |  |
| 0 | 14 | R62 | bool |  |
| 0 | 15 | R63 | bool |  |

### Preload

Versions: v15; size 4 bytes (1 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 15:0 | R0-R15 | hex |  |
| 0 | 0 | R0 | bool |  |
| 0 | 1 | R1 | bool |  |
| 0 | 2 | R2 | bool |  |
| 0 | 3 | R3 | bool |  |
| 0 | 4 | R4 | bool |  |
| 0 | 5 | R5 | bool |  |
| 0 | 6 | R6 | bool |  |
| 0 | 7 | R7 | bool |  |
| 0 | 8 | R8 | bool |  |

### Enum: Coverage bitmask type

Versions: v10-v15

| Value | Name |
|------:|------|
| 0 (0x0) | DX |
| 1 (0x1) | GL |

### Enum: Warp limit

Versions: v10-v11

| Value | Name |
|------:|------|
| 0 (0x0) | Full |
| 1 (0x1) | Half |
| 2 (0x2) | One-quarter |
| 3 (0x3) | One-height |

### Shader Program

Versions: v10-v11; size 32 bytes (8 words); alignment 32 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 3:0 | Type | enum Descriptor Type | default Shader |
| 0 | 7:4 | Stage | enum Shader stage |  |
| 0 | 8 | Fragment coverage bitmask type | enum Coverage bitmask type |  |
| 0 | 9:8 | Vertex warp limit | enum Warp limit |  |
| 0 | 16 | Suppress NaN | bool |  |
| 0 | 18:17 | Flush to zero mode | enum Flush to zero mode |  |
| 0 | 19 | Suppress Inf | bool |  |
| 0 | 28 | Requires helper threads | bool |  |
| 0 | 29 | Shader contains JUMP_EX | bool |  |
| 0 | 31:30 | Register allocation | enum Shader Register Allocation |  |
| 1 | 15:0 | Preload | Preload |  |
| 2 | 63:0 | Binary | address |  |

### Shader Program

Versions: v12-v14; size 32 bytes (8 words); alignment 32 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 3:0 | Type | enum Descriptor Type | default Shader |
| 0 | 7:4 | Stage | enum Shader stage |  |
| 0 | 8 | Fragment coverage bitmask type | enum Coverage bitmask type |  |
| 0 | 16 | Suppress NaN | bool |  |
| 0 | 18:17 | Flush to zero mode | enum Flush to zero mode |  |
| 0 | 19 | Suppress Inf | bool |  |
| 0 | 28 | Requires helper threads | bool |  |
| 0 | 29 | Shader contains JUMP_EX | bool |  |
| 0 | 31:30 | Register allocation | enum Shader Register Allocation |  |
| 1 | 15:0 | Preload | Preload |  |
| 1 | 31:16 | Max Warps | uint |  |
| 2 | 63:0 | Binary | address |  |

### Shader Program

Versions: v15; size 32 bytes (8 words); alignment 32 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 3:0 | Type | enum Descriptor Type | default Shader |
| 0 | 7:4 | Stage | enum Shader stage |  |
| 0 | 8 | Fragment coverage bitmask type | enum Coverage bitmask type |  |
| 0 | 16 | Suppress NaN | bool |  |
| 0 | 18:17 | Flush to zero mode | enum Flush to zero mode |  |
| 0 | 19 | Suppress Inf | bool |  |
| 0 | 24:20 | Register Count | uint | value aligned to 16; stored as value>>3; stored as value-1 |
| 0 | 28 | Requires helper threads | bool |  |
| 0 | 29 | Shader contains JUMP_EX | bool |  |
| 1 | 15:0 | Preload | Preload |  |
| 1 | 31:16 | Max Warps | uint |  |
| 2 | 63:0 | Binary | address |  |

### Scissor

Versions: v10-v15

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 15:0 | Scissor Minimum X | uint |  |
| 0 | 31:16 | Scissor Minimum Y | uint |  |
| 1 | 15:0 | Scissor Maximum X | uint |  |
| 1 | 31:16 | Scissor Maximum Y | uint |  |

### Local Storage

Versions: v10-v15; size 32 bytes (8 words); alignment 64 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 4:0 | TLS Size | uint |  |
| 1 | 4:0 | WLS Instances | uint | default MALI_LOCAL_STORAGE_NO_WORKGROUP_MEM; stored as log2(value) |
| 1 | 6:5 | WLS Size Base | uint |  |
| 1 | 12:8 | WLS Size Scale | uint |  |
| 2 | 47:0 | TLS Base Pointer | address |  |
| 3 | 31:28 | TLS Address Mode | enum Address Mode |  |
| 4 | 63:0 | WLS Base Pointer | address |  |

### Enum: Color Buffer Internal Format

Versions: v10-v15

| Value | Name |
|------:|------|
| 0 (0x0) | Raw Value |
| 1 (0x1) | R8G8B8A8 |
| 2 (0x2) | R10G10B10A2 |
| 3 (0x3) | R8G8B8A2 |
| 4 (0x4) | R4G4B4A4 |
| 5 (0x5) | R5G6B5A0 |
| 6 (0x6) | R5G5B5A1 |
| 16 (0x10) | R16F |
| 17 (0x11) | RG16F |
| 18 (0x12) | RGBA16F |
| 20 (0x14) | RG11F_B10F |
| 32 (0x20) | RAW8 |
| 33 (0x21) | RAW16 |
| 34 (0x22) | RAW32 |
| 35 (0x23) | RAW64 |
| 36 (0x24) | RAW128 |

### Enum: Color Format

Versions: v10-v15

| Value | Name |
|------:|------|
| 0 (0x0) | RAW8 |
| 1 (0x1) | RAW16 |
| 2 (0x2) | RAW24 |
| 3 (0x3) | RAW32 |
| 4 (0x4) | RAW48 |
| 5 (0x5) | RAW64 |
| 6 (0x6) | RAW96 |
| 7 (0x7) | RAW128 |
| 8 (0x8) | RAW192 |
| 9 (0x9) | RAW256 |
| 10 (0xa) | RAW384 |
| 11 (0xb) | RAW512 |
| 12 (0xc) | RAW768 |
| 13 (0xd) | RAW1024 |
| 14 (0xe) | RAW1536 |
| 15 (0xf) | RAW2048 |
| 16 (0x10) | R8 |
| 17 (0x11) | R8G8 |
| 18 (0x12) | R8G8B8 |
| 19 (0x13) | R8G8B8A8 |
| 20 (0x14) | R4G4B4A4 |
| 21 (0x15) | R5G6B5 |
| 22 (0x16) | R8G8B8_FROM_R8G8B8A2 |
| 24 (0x18) | R10G10B10A2 |
| 25 (0x19) | A2B10G10R10 |
| 28 (0x1c) | R5G5B5A1 |
| 29 (0x1d) | A1B5G5R5 |
| 31 (0x1f) | NATIVE |

### Enum: Float Color Format

Versions: v10-v15

| Value | Name |
|------:|------|
| 0 (0x0) | RAW8 |
| 1 (0x1) | RAW16 |
| 2 (0x2) | RAW24 |
| 3 (0x3) | RAW32 |
| 4 (0x4) | RAW48 |
| 5 (0x5) | RAW64 |
| 6 (0x6) | RAW96 |
| 7 (0x7) | RAW128 |
| 16 (0x10) | R16F |
| 17 (0x11) | RG16F |
| 18 (0x12) | RGB16F |
| 19 (0x13) | RGBA16F |
| 20 (0x14) | RG11F_B10F |

### Enum: Downsampling Accumulation Mode

Versions: v10-v15

| Value | Name |
|------:|------|
| 0 (0x0) | Unsigned normalized integer |
| 1 (0x1) | Signed normalized integer |

### Enum: Sample Layout

Versions: v10-v15

| Value | Name |
|------:|------|
| 0 (0x0) | Ordered 4x Grid |
| 1 (0x1) | Rotated 4x Grid |
| 2 (0x2) | D3D 8x Grid |
| 3 (0x3) | D3D 16x Grid |

### Enum: ZS Format

Versions: v10-v15

| Value | Name |
|------:|------|
| 1 (0x1) | D16 |
| 2 (0x2) | D24 |
| 4 (0x4) | D24X8 |
| 5 (0x5) | D24S8 |
| 14 (0xe) | D32 |

### Enum: ZS Preload Format

Versions: v10-v15

| Value | Name |
|------:|------|
| 4 (0x4) | D32_S8X24 |

### Enum: S Format

Versions: v10-v15

| Value | Name |
|------:|------|
| 1 (0x1) | S8 |
| 4 (0x4) | X24S8 |

### Enum: Tie-Break Rule

Versions: v10-v15

| Value | Name |
|------:|------|
| 0 (0x0) | 0_IN_180_OUT |
| 1 (0x1) | 0_OUT_180_IN |
| 2 (0x2) | MINUS_180_IN_0_OUT |
| 3 (0x3) | MINUS_180_OUT_0_IN |
| 4 (0x4) | 90_IN_270_OUT |
| 5 (0x5) | 90_OUT_270_IN |
| 6 (0x6) | MINUS_90_IN_90_OUT |
| 7 (0x7) | MINUS_90_OUT_90_IN |

### RT Buffer

Versions: v10

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 63:0 | Base | address |  |
| 2 | 31:0 | Row Stride | uint |  |
| 3 | 31:0 | Surface Stride | uint |  |

### RT Buffer

Versions: v11-v15

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 63:0 | Base | address |  |
| 2 | 26:0 | Row Stride | uint |  |
| 2 | 31:27 | Surface Stride hi | uint |  |
| 3 | 31:0 | Surface Stride | uint |  |

### Enum: Sample Pattern

Versions: v10-v11

| Value | Name |
|------:|------|
| 0 (0x0) | Single-sampled |
| 1 (0x1) | Ordered 4x Grid |
| 2 (0x2) | Rotated 4x Grid |
| 3 (0x3) | D3D 8x Grid |
| 4 (0x4) | D3D 16x Grid |

### Enum: Sample Pattern

Versions: v12-v15

| Value | Name |
|------:|------|
| 0 (0x0) | Single-sampled |
| 1 (0x1) | Ordered 4x Grid |
| 2 (0x2) | Rotated 4x Grid |
| 3 (0x3) | D3D 8x Grid |
| 4 (0x4) | D3D 16x Grid |
| 5 (0x5) | Rotated 2x Grid |

### Enum: Z Internal Format

Versions: v10-v15

| Value | Name |
|------:|------|
| 0 (0x0) | D16 |
| 1 (0x1) | D24 |
| 2 (0x2) | D32 |

### Enum: Pre Post Frame Shader Mode

Versions: v10

| Value | Name |
|------:|------|
| 0 (0x0) | Never |
| 1 (0x1) | Always |
| 2 (0x2) | Intersect |
| 3 (0x3) | Early ZS Always |

### Enum: Pre Post Frame Shader Mode

Versions: v11-v12

| Value | Name |
|------:|------|
| 0 (0x0) | Never |
| 1 (0x1) | Always |
| 2 (0x2) | Intersect |
| 3 (0x3) | Early ZS Always |
| 4 (0x4) | Early ZS Intersect |

### Enum: Pre Post Frame Shader Mode

Versions: v13-v15

| Value | Name |
|------:|------|
| 0 (0x0) | Never |
| 1 (0x1) | Always |
| 2 (0x2) | Intersect |
| 5 (0x5) | Prepass Always |
| 6 (0x6) | Prepass Intersect |

### Enum: Downscale

Versions: v10-v15

| Value | Name |
|------:|------|
| 0 (0x0) | None |
| 1 (0x1) | 2x |
| 2 (0x2) | 4x |

### Framebuffer Parameters

Versions: v10; alignment 64 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 2:0 | Pre Frame 0 | enum Pre Post Frame Shader Mode |  |
| 0 | 5:3 | Pre Frame 1 | enum Pre Post Frame Shader Mode |  |
| 0 | 8:6 | Post Frame | enum Pre Post Frame Shader Mode |  |
| 0 | 10:9 | Downscale geometry | enum Downscale |  |
| 0 | 31:24 | Internal layer index | uint |  |
| 2 | 63:0 | Frame argument | hex |  |
| 4 | 63:0 | Sample Locations | address |  |
| 6 | 63:0 | Frame Shader DCDs | address |  |
| 8 | 15:0 | Width | uint | stored as value-1 |
| 8 | 31:16 | Height | uint | stored as value-1 |
| 9 | 15:0 | Bound Min X | uint |  |
| 9 | 31:16 | Bound Min Y | uint |  |
| 10 | 15:0 | Bound Max X | uint |  |
| 10 | 31:16 | Bound Max Y | uint |  |
| 11 | 2:0 | Sample Count | uint | default 1; stored as log2(value) |
| 11 | 5:3 | Sample Pattern | enum Sample Pattern |  |
| 11 | 8:6 | Tie-Break Rule | enum Tie-Break Rule |  |
| 11 | 12:9 | Effective Tile Size | uint | stored as log2(value) |
| 11 | 14 | First provoking vertex | bool |  |
| 11 | 15 | Point sprite coord origin max Y | bool | default true |
| 11 | 16 | Blend suppress Inf | bool |  |
| 11 | 17 | Blend suppress NaN | bool |  |
| 11 | 18 | Blend suppress denorm | bool |  |
| 11 | 22:19 | Render Target Count | uint | stored as value-1 |
| 11 | 31:24 | Color Buffer Allocation | uint | stored as value>>10 |
| 12 | 7:0 | S Clear | uint |  |
| 12 | 8 | S Write Enable | bool |  |
| 12 | 9 | S Preload Enable | bool |  |
| 12 | 10 | S Unload Enable | bool |  |
| 12 | 17:16 | Z Internal Format | enum Z Internal Format |  |
| 12 | 18 | Z Write Enable | bool |  |
| 12 | 19 | Z Preload Enable | bool |  |
| 12 | 20 | Z Unload Enable | bool |  |
| 12 | 21 | Has ZS CRC Extension | bool |  |
| 12 | 28 | Empty Tile Read Enable | bool |  |
| 12 | 29 | Empty Tile Write Enable | bool |  |
| 12 | 30 | CRC Read Enable | bool |  |
| 12 | 31 | CRC Write Enable | bool |  |
| 13 | 31:0 | Z Clear | float |  |
| 14 | 63:0 | Tiler | address |  |

### Framebuffer Parameters

Versions: v11-v12; alignment 64 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 2:0 | Pre Frame 0 | enum Pre Post Frame Shader Mode |  |
| 0 | 5:3 | Pre Frame 1 | enum Pre Post Frame Shader Mode |  |
| 0 | 8:6 | Post Frame | enum Pre Post Frame Shader Mode |  |
| 0 | 10:9 | Downscale geometry | enum Downscale |  |
| 0 | 31:24 | Internal layer index | uint |  |
| 2 | 63:0 | Frame argument | hex |  |
| 4 | 63:0 | Sample Locations | address |  |
| 6 | 63:0 | Frame Shader DCDs | address |  |
| 8 | 15:0 | Width | uint | stored as value-1 |
| 8 | 31:16 | Height | uint | stored as value-1 |
| 9 | 15:0 | Bound Min X | uint |  |
| 9 | 31:16 | Bound Min Y | uint |  |
| 10 | 15:0 | Bound Max X | uint |  |
| 10 | 31:16 | Bound Max Y | uint |  |
| 11 | 2:0 | Sample Count | uint | default 1; stored as log2(value) |
| 11 | 5:3 | Sample Pattern | enum Sample Pattern |  |
| 11 | 8:6 | Tie-Break Rule | enum Tie-Break Rule |  |
| 11 | 12:9 | Effective Tile Size | uint | stored as log2(value) |
| 11 | 14 | First provoking vertex | bool |  |
| 11 | 15 | Point sprite coord origin max Y | bool | default true |
| 11 | 16 | Blend suppress Inf | bool |  |
| 11 | 17 | Blend suppress NaN | bool |  |
| 11 | 18 | Blend suppress denorm | bool |  |
| 11 | 22:19 | Render Target Count | uint | stored as value-1 |
| 11 | 31:24 | Color Buffer Allocation | uint | stored as value>>10 |
| 12 | 7:0 | S Clear | uint |  |
| 12 | 8 | S Write Enable | bool |  |
| 12 | 9 | S Preload Enable | bool |  |
| 12 | 10 | S Unload Enable | bool |  |
| 12 | 17:16 | Z Internal Format | enum Z Internal Format |  |
| 12 | 18 | Z Write Enable | bool |  |
| 12 | 19 | Z Preload Enable | bool |  |
| 12 | 20 | Z Unload Enable | bool |  |
| 12 | 21 | Has ZS CRC Extension | bool |  |
| 12 | 28 | Empty Tile Read Enable | bool |  |
| 12 | 29 | Empty Tile Write Enable | bool |  |
| 12 | 30 | CRC Read Enable | bool |  |
| 12 | 31 | CRC Write Enable | bool |  |
| 13 | 31:0 | Z Clear | float |  |
| 14 | 63:0 | Tiler | address |  |
| 16 | 1:0 | VRS Image Rate | enum VRS Image Rate |  |
| 16 | 63:5 | VRS Image Plane | address |  |

### Framebuffer Parameters

Versions: v13; alignment 64 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 2:0 | Pre Frame 0 | enum Pre Post Frame Shader Mode |  |
| 0 | 5:3 | Pre Frame 1 | enum Pre Post Frame Shader Mode |  |
| 0 | 8:6 | Post Frame | enum Pre Post Frame Shader Mode |  |
| 0 | 10:9 | Downscale geometry | enum Downscale |  |
| 0 | 11 | HSR Prepass Enable | bool |  |
| 0 | 12 | HSR Prepass Interleaving Enable | bool |  |
| 0 | 13 | HSR Prepass Filter Enable | bool |  |
| 0 | 14 | HSR Hierarchical Optimizations Enable | bool |  |
| 0 | 31:24 | Internal layer index | uint |  |
| 2 | 63:0 | Frame argument | hex |  |
| 4 | 63:0 | Sample Locations | address |  |
| 6 | 63:0 | Frame Shader DCDs | address |  |
| 8 | 15:0 | Width | uint | stored as value-1 |
| 8 | 31:16 | Height | uint | stored as value-1 |
| 9 | 15:0 | Bound Min X | uint |  |
| 9 | 31:16 | Bound Min Y | uint |  |
| 10 | 15:0 | Bound Max X | uint |  |
| 10 | 31:16 | Bound Max Y | uint |  |
| 11 | 2:0 | Sample Count | uint | default 1; stored as log2(value) |
| 11 | 5:3 | Sample Pattern | enum Sample Pattern |  |
| 11 | 8:6 | Tie-Break Rule | enum Tie-Break Rule |  |
| 11 | 12:9 | Effective Tile Size | uint | stored as log2(value) |
| 11 | 14 | First provoking vertex | bool |  |
| 11 | 15 | Point sprite coord origin max Y | bool | default true |
| 11 | 16 | Blend suppress Inf | bool |  |
| 11 | 17 | Blend suppress NaN | bool |  |
| 11 | 18 | Blend suppress denorm | bool |  |
| 11 | 22:19 | Render Target Count | uint | stored as value-1 |
| 11 | 31:24 | Color Buffer Allocation | uint | stored as value>>10 |
| 12 | 7:0 | S Clear | uint |  |
| 12 | 8 | S Write Enable | bool |  |
| 12 | 9 | S Preload Enable | bool |  |
| 12 | 10 | S Unload Enable | bool |  |
| 12 | 17:16 | Z Internal Format | enum Z Internal Format |  |
| 12 | 18 | Z Write Enable | bool |  |
| 12 | 19 | Z Preload Enable | bool |  |
| 12 | 20 | Z Unload Enable | bool |  |
| 12 | 21 | Has ZS CRC Extension | bool |  |
| 12 | 28 | Empty Tile Read Enable | bool |  |
| 12 | 29 | Empty Tile Write Enable | bool |  |
| 12 | 30 | CRC Read Enable | bool |  |
| 12 | 31 | CRC Write Enable | bool |  |
| 13 | 31:0 | Z Clear | float |  |
| 14 | 63:0 | Tiler | address |  |
| 16 | 1:0 | VRS Image Rate | enum VRS Image Rate |  |
| 16 | 63:5 | VRS Image Plane | address |  |

### CRC

Versions: v10; size 64 bytes (16 words); alignment 64 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 15:13 | Render Target | uint |  |
| 1 | 31:0 | Row Stride | uint |  |
| 2 | 63:0 | Clear Color | hex |  |
| 4 | 63:0 | Base | address |  |

### CRC

Versions: v11-v15; size 64 bytes (16 words); alignment 64 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 15:13 | Render Target | uint |  |
| 1 | 26:0 | Row Stride | uint |  |
| 2 | 63:0 | Clear Color | hex |  |
| 4 | 63:0 | Base | address |  |

### ZS Target

Versions: v10; size 64 bytes (16 words); alignment 64 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 3:0 | Write Format | enum ZS Format |  |
| 0 | 7:4 | Block Format | enum Block Format |  |
| 0 | 9:8 | MSAA | enum MSAA | default Single |
| 0 | 31 | Clean Tile Write Enable | bool |  |
| 8 | 63:0 | Base | address |  |
| 10 | 31:0 | Row Stride | uint |  |
| 11 | 31:0 | Surface Stride | uint |  |

### ZS Target

Versions: v11-v15; size 64 bytes (16 words); alignment 64 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 3:0 | Write Format | enum ZS Format |  |
| 0 | 7:4 | Block Format | enum Block Format |  |
| 0 | 9:8 | MSAA | enum MSAA | default Single |
| 0 | 31 | Clean Tile Write Enable | bool |  |
| 8 | 63:0 | Base | address |  |
| 10 | 26:0 | Row Stride | uint |  |
| 10 | 31:27 | Surface Stride hi | uint |  |
| 11 | 31:0 | Surface Stride | uint |  |

### AFBC ZS Target

Versions: v10; size 64 bytes (16 words); alignment 64 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 3:0 | Write Format | enum ZS Format |  |
| 0 | 7:4 | Block Format | enum Block Format |  |
| 0 | 9:8 | MSAA | enum MSAA | default Single |
| 0 | 30 | Reverse Issue Order | bool |  |
| 0 | 31 | Clean Tile Write Enable | bool |  |
| 8 | 63:0 | Header | address |  |
| 10 | 31:0 | Header Row Stride | uint |  |
| 11 | 31:0 | Body Offset | uint |  |

### AFBC ZS Target

Versions: v11-v15; size 64 bytes (16 words); alignment 64 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 3:0 | Write Format | enum ZS Format |  |
| 0 | 7:4 | Block Format | enum Block Format |  |
| 0 | 9:8 | MSAA | enum MSAA | default Single |
| 0 | 30 | Reverse Issue Order | bool |  |
| 0 | 31 | Clean Tile Write Enable | bool |  |
| 8 | 63:0 | Header | address |  |
| 10 | 26:0 | Header Row Stride | uint |  |
| 11 | 31:0 | Body Offset | uint |  |

### S Target

Versions: v10; size 64 bytes (16 words); alignment 64 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 19:16 | Write Format | enum S Format |  |
| 0 | 23:20 | Block Format | enum Block Format |  |
| 0 | 25:24 | MSAA | enum MSAA | default Single |
| 0 | 31 | Clean Tile Write Enable | bool |  |
| 12 | 63:0 | Base | address |  |
| 14 | 31:0 | Row Stride | uint |  |
| 15 | 31:0 | Surface Stride | uint |  |

### S Target

Versions: v11-v15; size 64 bytes (16 words); alignment 64 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 19:16 | Write Format | enum S Format |  |
| 0 | 23:20 | Block Format | enum Block Format |  |
| 0 | 25:24 | MSAA | enum MSAA | default Single |
| 0 | 31 | Clean Tile Write Enable | bool |  |
| 12 | 63:0 | Base | address |  |
| 14 | 26:0 | Row Stride | uint |  |
| 14 | 31:27 | Surface Stride hi | uint |  |
| 15 | 31:0 | Surface Stride | uint |  |

### AFBC S Target

Versions: v10; size 64 bytes (16 words); alignment 64 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 19:16 | Write Format | enum S Format |  |
| 0 | 23:20 | Block Format | enum Block Format |  |
| 0 | 25:24 | MSAA | enum MSAA | default Single |
| 0 | 30 | Reverse Issue Order | bool |  |
| 0 | 31 | Clean Tile Write Enable | bool |  |
| 12 | 63:0 | Header | address |  |
| 14 | 31:0 | Header Row Stride | uint |  |
| 15 | 31:0 | Body Offset | uint |  |

### AFBC S Target

Versions: v11-v15; size 64 bytes (16 words); alignment 64 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 19:16 | Write Format | enum S Format |  |
| 0 | 23:20 | Block Format | enum Block Format |  |
| 0 | 25:24 | MSAA | enum MSAA | default Single |
| 0 | 30 | Reverse Issue Order | bool |  |
| 0 | 31 | Clean Tile Write Enable | bool |  |
| 12 | 63:0 | Header | address |  |
| 14 | 26:0 | Header Row Stride | uint |  |
| 15 | 31:0 | Body Offset | uint |  |

### ZS CRC Extension

Versions: v10-v15; size 64 bytes (16 words); alignment 64 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 511:0 | CRC | CRC |  |
| 0 | 511:0 | AFBC ZS | AFBC ZS Target |  |
| 0 | 511:0 | ZS | ZS Target |  |
| 0 | 511:0 | AFBC S | AFBC S Target |  |
| 0 | 511:0 | S | S Target |  |

### Enum: YUV Conv K6

Versions: v10-v15

| Value | Name |
|------:|------|
| 0 (0x0) | 0 |
| 1 (0x1) | 16 |

### Enum: YUV Conv K7 Clamp

Versions: v10-v15

| Value | Name |
|------:|------|
| 0 (0x0) | MINUS_128_TO_127 |
| 1 (0x1) | MINUS_112_TO_111 |
| 2 (0x2) | 0_TO_255 |
| 3 (0x3) | 16_TO_239 |

### Enum: YUV Conv K8

Versions: v10-v15

| Value | Name |
|------:|------|
| 0 (0x0) | 220 |
| 1 (0x1) | 256 |

### Enum: RT Downscale

Versions: v10-v15

| Value | Name |
|------:|------|
| 0 (0x0) | None |
| 1 (0x1) | 2x |

### RT Clear

Versions: v10-v15

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 31:0 | Color 0 | uint |  |
| 1 | 31:0 | Color 1 | uint |  |
| 2 | 31:0 | Color 2 | uint |  |
| 3 | 31:0 | Color 3 | uint |  |

### RGB Render Target

Versions: v10-v15; alignment 64 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 3:0 | Writeback Mode | enum Writeback Mode | default Compat |
| 0 | 15:4 | Internal Buffer Offset | uint | stored as value>>4 |
| 0 | 24 | YUV Enable | bool | default false |
| 0 | 25 | Dithered Clear | bool |  |
| 0 | 31:26 | Internal Format | enum Color Buffer Internal Format |  |
| 1 | 0 | Write Enable | bool |  |
| 1 | 7:3 | Writeback Format | enum Color Format |  |
| 1 | 7:3 | Writeback Float Format | enum Float Color Format |  |
| 1 | 11:8 | Writeback Block Format | enum Block Format |  |
| 1 | 13:12 | Writeback MSAA | enum MSAA |  |
| 1 | 14 | sRGB | bool |  |
| 1 | 15 | Dithering Enable | bool |  |
| 1 | 27:16 | Swizzle | Component Swizzle |  |
| 1 | 30:29 | Downscale Mode | enum RT Downscale |  |
| 1 | 31 | Clean Tile Write Enable | bool |  |
| 8 | 127:0 | Writeback buffer | RT Buffer |  |
| 12 | 127:0 | Clear | RT Clear |  |

### YUV Render Target

Versions: v10; alignment 64 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 3:0 | Writeback Mode | enum Writeback Mode | default Compat |
| 0 | 15:4 | Internal Buffer Offset | uint | stored as value>>4 |
| 0 | 18:16 | Tile Orientation | uint |  |
| 0 | 24 | YUV Enable | bool | default true |
| 0 | 25 | Dithered Clear | bool |  |
| 0 | 31:26 | Internal Format | enum Color Buffer Internal Format |  |
| 1 | 0 | Write Enable | bool |  |
| 1 | 7:3 | Writeback Format | enum YUV Writeback Format |  |
| 1 | 11:8 | Writeback Block Format | enum Block Format |  |
| 1 | 13:12 | Writeback MSAA | enum MSAA |  |
| 1 | 14 | sRGB | bool |  |
| 1 | 15 | Dithering Enable | bool |  |
| 1 | 27:16 | Swizzle | Component Swizzle |  |
| 1 | 31 | Clean Tile Write Enable | bool |  |
| 2 | 18:16 | YUV Swizzle | enum YUV Swizzle |  |
| 2 | 19 | Component Swap | bool | default false |
| 2 | 20 | Full Range | bool |  |
| 2 | 24:21 | Conversion Mode | enum YUV Conversion Mode |  |
| 2 | 27:25 | Cr Siting | enum YUV Cr Siting |  |
| 2 | 28 | Unsigned Cr Range | bool |  |
| 4 | 63:0 | Plane 0 Base | address |  |
| 6 | 63:0 | Plane 1 Base | address |  |
| 8 | 63:0 | Plane 2 Base | address |  |
| 10 | 31:0 | Plane 0 Stride | uint |  |
| 11 | 31:0 | Plane 1 2 Stride | uint |  |
| 12 | 127:0 | Clear | RT Clear |  |

### YUV Render Target

Versions: v11-v15; alignment 64 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 3:0 | Writeback Mode | enum Writeback Mode | default Compat |
| 0 | 15:4 | Internal Buffer Offset | uint | stored as value>>4 |
| 0 | 18:16 | Tile Orientation | uint |  |
| 0 | 24 | YUV Enable | bool | default true |
| 0 | 25 | Dithered Clear | bool |  |
| 0 | 31:26 | Internal Format | enum Color Buffer Internal Format |  |
| 1 | 0 | Write Enable | bool |  |
| 1 | 7:3 | Writeback Format | enum YUV Writeback Format |  |
| 1 | 11:8 | Writeback Block Format | enum Block Format |  |
| 1 | 13:12 | Writeback MSAA | enum MSAA |  |
| 1 | 14 | sRGB | bool |  |
| 1 | 15 | Dithering Enable | bool |  |
| 1 | 27:16 | Swizzle | Component Swizzle |  |
| 1 | 31 | Clean Tile Write Enable | bool |  |
| 2 | 18:16 | YUV Swizzle | enum YUV Swizzle |  |
| 2 | 19 | Component Swap | bool | default false |
| 2 | 20 | Full Range | bool |  |
| 2 | 24:21 | Conversion Mode | enum YUV Conversion Mode |  |
| 2 | 27:25 | Cr Siting | enum YUV Cr Siting |  |
| 2 | 28 | Unsigned Cr Range | bool |  |
| 4 | 63:0 | Plane 0 Base | address |  |
| 6 | 63:0 | Plane 1 Base | address |  |
| 8 | 63:0 | Plane 2 Base | address |  |
| 10 | 26:0 | Plane 0 Stride | uint |  |
| 11 | 26:0 | Plane 1 2 Stride | uint |  |
| 12 | 127:0 | Clear | RT Clear |  |

### AFBC RGB Render Target

Versions: v10; alignment 64 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 3:0 | Writeback Mode | enum Writeback Mode | default Compat |
| 0 | 15:4 | Internal Buffer Offset | uint | stored as value>>4 |
| 0 | 24 | YUV Enable | bool | default false |
| 0 | 25 | Dithered Clear | bool |  |
| 0 | 31:26 | Internal Format | enum Color Buffer Internal Format |  |
| 1 | 0 | Write Enable | bool |  |
| 1 | 7:3 | Writeback Format | enum Color Format |  |
| 1 | 7:3 | Writeback Float Format | enum Float Color Format |  |
| 1 | 11:8 | Writeback Block Format | enum Block Format |  |
| 1 | 13:12 | Writeback MSAA | enum MSAA |  |
| 1 | 14 | sRGB | bool |  |
| 1 | 15 | Dithering Enable | bool |  |
| 1 | 27:16 | Swizzle | Component Swizzle |  |
| 1 | 30:29 | Downscale Mode | enum RT Downscale |  |
| 1 | 31 | Clean Tile Write Enable | bool |  |
| 2 | 0 | YUV Transform | bool |  |
| 2 | 1 | Split block | bool |  |
| 2 | 2 | Wide block | bool |  |
| 2 | 3 | Reverse issue order | bool |  |
| 2 | 4 | Front buffer | bool |  |
| 2 | 5 | Alpha hint | bool |  |
| 2 | 15:10 | Compression mode | enum AFBC Compression Mode |  |
| 8 | 63:0 | Header | address |  |
| 10 | 31:0 | Row stride | uint |  |
| 11 | 31:0 | Body offset | uint |  |
| 12 | 127:0 | Clear | RT Clear |  |

### AFBC RGB Render Target

Versions: v11-v15; alignment 64 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 3:0 | Writeback Mode | enum Writeback Mode | default Compat |
| 0 | 15:4 | Internal Buffer Offset | uint | stored as value>>4 |
| 0 | 24 | YUV Enable | bool | default false |
| 0 | 25 | Dithered Clear | bool |  |
| 0 | 31:26 | Internal Format | enum Color Buffer Internal Format |  |
| 1 | 0 | Write Enable | bool |  |
| 1 | 7:3 | Writeback Format | enum Color Format |  |
| 1 | 7:3 | Writeback Float Format | enum Float Color Format |  |
| 1 | 11:8 | Writeback Block Format | enum Block Format |  |
| 1 | 13:12 | Writeback MSAA | enum MSAA |  |
| 1 | 14 | sRGB | bool |  |
| 1 | 15 | Dithering Enable | bool |  |
| 1 | 27:16 | Swizzle | Component Swizzle |  |
| 1 | 30:29 | Downscale Mode | enum RT Downscale |  |
| 1 | 31 | Clean Tile Write Enable | bool |  |
| 2 | 0 | YUV Transform | bool |  |
| 2 | 1 | Split block | bool |  |
| 2 | 2 | Wide block | bool |  |
| 2 | 3 | Reverse issue order | bool |  |
| 2 | 4 | Front buffer | bool |  |
| 2 | 5 | Alpha hint | bool |  |
| 2 | 15:10 | Compression mode | enum AFBC Compression Mode |  |
| 8 | 63:0 | Header | address |  |
| 10 | 26:0 | Row stride | uint |  |
| 11 | 31:0 | Body offset | uint |  |
| 12 | 127:0 | Clear | RT Clear |  |

### AFBC YUV Render Target

Versions: v10; alignment 64 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 3:0 | Writeback Mode | enum Writeback Mode | default Compat |
| 0 | 15:4 | Internal Buffer Offset | uint | stored as value>>4 |
| 0 | 18:16 | Tile Orientation | uint |  |
| 0 | 24 | YUV Enable | bool | default true |
| 0 | 25 | Dithered Clear | bool |  |
| 0 | 31:26 | Internal Format | enum Color Buffer Internal Format |  |
| 1 | 0 | Write Enable | bool |  |
| 1 | 7:3 | Writeback Format | enum YUV Writeback Format |  |
| 1 | 11:8 | Writeback Block Format | enum Block Format |  |
| 1 | 13:12 | Writeback MSAA | enum MSAA |  |
| 1 | 14 | sRGB | bool |  |
| 1 | 15 | Dithering Enable | bool |  |
| 1 | 27:16 | Swizzle | Component Swizzle |  |
| 1 | 31 | Clean Tile Write Enable | bool |  |
| 2 | 0 | YUV Transform | bool | default false |
| 2 | 1 | Split block | bool |  |
| 2 | 2 | Wide block | bool |  |
| 2 | 3 | Reverse issue order | bool |  |
| 2 | 4 | Front buffer | bool |  |
| 2 | 5 | Alpha hint | bool |  |
| 2 | 15:10 | Compression mode | enum AFBC Compression Mode |  |
| 2 | 18:16 | YUV Swizzle | enum YUV Swizzle |  |
| 2 | 19 | Component Swap | bool | default false |
| 2 | 20 | Full Range | bool |  |
| 2 | 24:21 | Conversion Mode | enum YUV Conversion Mode |  |
| 2 | 27:25 | Cr Siting | enum YUV Cr Siting |  |
| 2 | 28 | Unsigned Cr Range | bool |  |
| 8 | 63:0 | Header | address |  |
| 10 | 31:0 | Row stride | uint |  |
| 11 | 31:0 | Body offset | uint |  |
| 12 | 127:0 | Clear | RT Clear |  |

### AFBC YUV Render Target

Versions: v11-v15; alignment 64 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 3:0 | Writeback Mode | enum Writeback Mode | default Compat |
| 0 | 15:4 | Internal Buffer Offset | uint | stored as value>>4 |
| 0 | 18:16 | Tile Orientation | uint |  |
| 0 | 24 | YUV Enable | bool | default true |
| 0 | 25 | Dithered Clear | bool |  |
| 0 | 31:26 | Internal Format | enum Color Buffer Internal Format |  |
| 1 | 0 | Write Enable | bool |  |
| 1 | 7:3 | Writeback Format | enum YUV Writeback Format |  |
| 1 | 11:8 | Writeback Block Format | enum Block Format |  |
| 1 | 13:12 | Writeback MSAA | enum MSAA |  |
| 1 | 14 | sRGB | bool |  |
| 1 | 15 | Dithering Enable | bool |  |
| 1 | 27:16 | Swizzle | Component Swizzle |  |
| 1 | 31 | Clean Tile Write Enable | bool |  |
| 2 | 0 | YUV Transform | bool | default false |
| 2 | 1 | Split block | bool |  |
| 2 | 2 | Wide block | bool |  |
| 2 | 3 | Reverse issue order | bool |  |
| 2 | 4 | Front buffer | bool |  |
| 2 | 5 | Alpha hint | bool |  |
| 2 | 15:10 | Compression mode | enum AFBC Compression Mode |  |
| 2 | 18:16 | YUV Swizzle | enum YUV Swizzle |  |
| 2 | 19 | Component Swap | bool | default false |
| 2 | 20 | Full Range | bool |  |
| 2 | 24:21 | Conversion Mode | enum YUV Conversion Mode |  |
| 2 | 27:25 | Cr Siting | enum YUV Cr Siting |  |
| 2 | 28 | Unsigned Cr Range | bool |  |
| 8 | 63:0 | Header | address |  |
| 10 | 26:0 | Row stride | uint |  |
| 11 | 31:0 | Body offset | uint |  |
| 12 | 127:0 | Clear | RT Clear |  |

### AFRC RGB Render Target

Versions: v10-v12; alignment 64 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 3:0 | Writeback Mode | enum Writeback Mode | default AFRC RGB |
| 0 | 15:4 | Internal Buffer Offset | uint | stored as value>>4 |
| 0 | 25 | Dithered Clear | bool |  |
| 0 | 31:26 | Internal Format | enum Color Buffer Internal Format |  |
| 1 | 7:0 | Writeback Format | enum Color Format |  |
| 1 | 13:12 | Writeback MSAA | enum MSAA |  |
| 1 | 14 | sRGB | bool |  |
| 1 | 15 | Dithering Enable | bool |  |
| 1 | 27:16 | Swizzle | Component Swizzle |  |
| 1 | 30:29 | Downscale Mode | enum RT Downscale |  |
| 1 | 31 | Clean Tile Write Enable | bool |  |
| 2 | 7:4 | AFRC Block Size | enum AFRC Block Size |  |
| 2 | 15:8 | AFRC Format | enum AFRC Format |  |
| 3 | 7:0 | AFRC Codec args | uint |  |
| 8 | 127:0 | Writeback buffer | RT Buffer |  |
| 12 | 127:0 | Clear | RT Clear |  |

### AFRC RGB Render Target

Versions: v13-v15; alignment 64 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 3:0 | Writeback Mode | enum Writeback Mode | default AFRC RGB |
| 0 | 15:4 | Internal Buffer Offset | uint | stored as value>>4 |
| 0 | 25 | Dithered Clear | bool |  |
| 0 | 31:26 | Internal Format | enum Color Buffer Internal Format |  |
| 1 | 7:0 | Writeback Format | enum Color Format |  |
| 1 | 13:12 | Writeback MSAA | enum MSAA |  |
| 1 | 14 | sRGB | bool |  |
| 1 | 15 | Dithering Enable | bool |  |
| 1 | 27:16 | Swizzle | Component Swizzle |  |
| 1 | 30:29 | Downscale Mode | enum RT Downscale |  |
| 1 | 31 | Clean Tile Write Enable | bool |  |
| 2 | 7:4 | AFRC Block Size | enum AFRC Block Size |  |
| 2 | 15:8 | AFRC Format | enum AFRC Format |  |
| 3 | 7:0 | Codec args | uint |  |
| 8 | 127:0 | Writeback buffer | RT Buffer |  |
| 12 | 127:0 | Clear | RT Clear |  |

### AFRC YUV Render Target

Versions: v10; alignment 64 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 3:0 | Writeback Mode | enum Writeback Mode | default AFRC YUV |
| 0 | 15:4 | Internal Buffer Offset | uint | stored as value>>4 |
| 0 | 18:16 | Tile Orientation | uint |  |
| 0 | 25 | Dithered Clear | bool |  |
| 0 | 31:26 | Internal Format | enum Color Buffer Internal Format |  |
| 1 | 7:0 | Writeback Format | enum Color Format |  |
| 1 | 13:12 | Writeback MSAA | enum MSAA |  |
| 1 | 14 | sRGB | bool |  |
| 1 | 15 | Dithering Enable | bool |  |
| 1 | 27:16 | Swizzle | Component Swizzle |  |
| 1 | 31 | Clean Tile Write Enable | bool |  |
| 2 | 7:4 | AFRC Luma Block Size | enum AFRC Block Size |  |
| 2 | 15:8 | AFRC Luma Format | enum AFRC Format |  |
| 2 | 18:16 | YUV Swizzle | enum YUV Swizzle |  |
| 2 | 19 | Component Swap | bool | default false |
| 2 | 20 | Full Range | bool |  |
| 2 | 24:21 | Conversion Mode | enum YUV Conversion Mode |  |
| 2 | 27:25 | Cr Siting | enum YUV Cr Siting |  |
| 2 | 28 | Unsigned Cr Range | bool |  |
| 3 | 7:0 | AFRC Luma codec args | uint |  |
| 3 | 15:8 | AFRC Chroma codec args | uint |  |
| 3 | 23:20 | AFRC Chroma Block Size | enum AFRC Block Size |  |
| 3 | 31:24 | AFRC Chroma Format | enum AFRC Format |  |
| 4 | 63:0 | Plane 0 Base | address |  |
| 6 | 63:0 | Plane 1 Base | address |  |
| 8 | 63:0 | Plane 2 Base | address |  |
| 10 | 31:0 | Plane 0 Stride | uint |  |
| 11 | 31:0 | Plane 1 2 Stride | uint |  |
| 12 | 127:0 | Clear | RT Clear |  |

### AFRC YUV Render Target

Versions: v11-v15; alignment 64 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 3:0 | Writeback Mode | enum Writeback Mode | default AFRC YUV |
| 0 | 15:4 | Internal Buffer Offset | uint | stored as value>>4 |
| 0 | 18:16 | Tile Orientation | uint |  |
| 0 | 25 | Dithered Clear | bool |  |
| 0 | 31:26 | Internal Format | enum Color Buffer Internal Format |  |
| 1 | 7:0 | Writeback Format | enum Color Format |  |
| 1 | 13:12 | Writeback MSAA | enum MSAA |  |
| 1 | 14 | sRGB | bool |  |
| 1 | 15 | Dithering Enable | bool |  |
| 1 | 27:16 | Swizzle | Component Swizzle |  |
| 1 | 31 | Clean Tile Write Enable | bool |  |
| 2 | 7:4 | AFRC Luma Block Size | enum AFRC Block Size |  |
| 2 | 15:8 | AFRC Luma Format | enum AFRC Format |  |
| 2 | 18:16 | YUV Swizzle | enum YUV Swizzle |  |
| 2 | 19 | Component Swap | bool | default false |
| 2 | 20 | Full Range | bool |  |
| 2 | 24:21 | Conversion Mode | enum YUV Conversion Mode |  |
| 2 | 27:25 | Cr Siting | enum YUV Cr Siting |  |
| 2 | 28 | Unsigned Cr Range | bool |  |
| 3 | 7:0 | AFRC Luma codec args | uint |  |
| 3 | 15:8 | AFRC Chroma codec args | uint |  |
| 3 | 23:20 | AFRC Chroma Block Size | enum AFRC Block Size |  |
| 3 | 31:24 | AFRC Chroma Format | enum AFRC Format |  |
| 4 | 63:0 | Plane 0 Base | address |  |
| 6 | 63:0 | Plane 1 Base | address |  |
| 8 | 63:0 | Plane 2 Base | address |  |
| 10 | 26:0 | Plane 0 Stride | uint |  |
| 11 | 26:0 | Plane 1 2 Stride | uint |  |
| 12 | 127:0 | Clear | RT Clear |  |

### Render Target

Versions: v10-v15; alignment 64 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 511:0 | RGB | RGB Render Target |  |
| 0 | 511:0 | YUV | YUV Render Target |  |
| 0 | 511:0 | AFBC RGB | AFBC RGB Render Target |  |
| 0 | 511:0 | AFBC YUV | AFBC YUV Render Target |  |
| 0 | 511:0 | AFRC RGB | AFRC RGB Render Target |  |
| 0 | 511:0 | AFRC YUV | AFRC YUV Render Target |  |

### Tiler Heap

Versions: v10-v15; alignment 32 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 3:0 | Type | enum Descriptor Type | default Buffer |
| 0 | 7:4 | Buffer type | enum Buffer Type | default Tiler heap |
| 1 | 31:0 | Size | uint | value aligned to 4096 |
| 2 | 63:0 | Base | address |  |
| 4 | 63:0 | Bottom | address |  |
| 6 | 63:0 | Top | address |  |

### Tiler Weights

Versions: v10-v15; size 32 bytes (8 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 31:16 | Weight0 | uint |  |
| 1 | 31:16 | Weight1 | uint |  |
| 2 | 31:16 | Weight2 | uint |  |
| 3 | 31:16 | Weight3 | uint |  |
| 4 | 31:16 | Weight4 | uint |  |
| 5 | 31:16 | Weight5 | uint |  |
| 6 | 31:16 | Weight6 | uint |  |
| 7 | 31:16 | Weight7 | uint |  |

### Tiler State

Versions: v10-v15; size 64 bytes (16 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 31:0 | Word0 | uint |  |
| 1 | 31:0 | Word1 | uint |  |
| 2 | 31:0 | Word2 | uint |  |
| 3 | 31:0 | Word3 | uint |  |
| 4 | 31:0 | Word4 | uint |  |
| 5 | 31:0 | Word5 | uint |  |
| 6 | 31:0 | Word6 | uint |  |
| 7 | 31:0 | Word7 | uint |  |

### Tiler Context

Versions: v10-v11; size 128 bytes (32 words); alignment 64 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 63:0 | Polygon List | address |  |
| 2 | 12:0 | Hierarchy Mask | uint |  |
| 2 | 15:13 | Sample Pattern | enum Sample Pattern |  |
| 2 | 17 | Sample test disable | bool |  |
| 2 | 18 | First provoking vertex | bool |  |
| 3 | 15:0 | FB Width | uint | stored as value-1 |
| 3 | 31:16 | FB Height | uint | stored as value-1 |
| 4 | 7:0 | Layer count | uint | default 1; stored as value-1 |
| 4 | 16:8 | Layer offset | int |  |
| 6 | 63:0 | Heap | address |  |
| 8 | 11:0 | Geometry buffer size | uint | default 65536; stored as value>>12 |
| 8 | 63:12 | Geometry buffer | address | stored as value>>12 |
| 10 | 63:0 | Completed top | address |  |
| 12 | 63:0 | Completed bottom | address |  |
| 24 | 255:0 | Private state | Tiler State |  |

### Tiler Context

Versions: v12-v13; size 128 bytes (32 words); alignment 64 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 63:0 | Polygon List | address |  |
| 2 | 12:0 | Hierarchy Mask | uint |  |
| 2 | 15:13 | Sample Pattern | enum Sample Pattern |  |
| 2 | 17 | Sample test disable | bool |  |
| 2 | 18 | First provoking vertex | bool |  |
| 2 | 23:20 | Effective Tile Size | uint | stored as log2(value) |
| 3 | 15:0 | FB Width | uint | stored as value-1 |
| 3 | 31:16 | FB Height | uint | stored as value-1 |
| 4 | 7:0 | Layer count | uint | default 1; stored as value-1 |
| 4 | 16:8 | Layer offset | int |  |
| 6 | 63:0 | Heap | address |  |
| 8 | 11:0 | Geometry buffer size | uint | default 65536; stored as value>>12 |
| 8 | 63:12 | Geometry buffer | address | stored as value>>12 |
| 10 | 63:0 | Completed top | address |  |
| 12 | 63:0 | Completed bottom | address |  |
| 24 | 255:0 | Private state | Tiler State |  |

### Tiler Context

Versions: v14-v15; size 128 bytes (32 words); alignment 64 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 63:0 | Polygon List | address |  |
| 2 | 12:0 | Hierarchy Mask | uint |  |
| 2 | 15:13 | Sample Pattern | enum Sample Pattern |  |
| 2 | 17 | Sample test disable | bool |  |
| 2 | 18 | First provoking vertex | bool |  |
| 2 | 23:20 | Effective Tile Size | uint | stored as log2(value) |
| 3 | 15:0 | FB Width | uint | stored as value-1 |
| 3 | 31:16 | FB Height | uint | stored as value-1 |
| 4 | 7:0 | Layer count | uint | default 1; stored as value-1 |
| 6 | 63:0 | Heap | address |  |
| 8 | 11:0 | Geometry buffer size | uint | default 65536; stored as value>>12 |
| 8 | 63:12 | Geometry buffer | address | stored as value>>12 |
| 10 | 63:0 | Completed top | address |  |
| 12 | 63:0 | Completed bottom | address |  |
| 24 | 255:0 | Private state | Tiler State |  |

### Framebuffer Padding

Versions: v10; size 64 bytes (16 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|

### Framebuffer Padding

Versions: v11-v13; size 56 bytes (14 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|

### Aggregate: Framebuffer

Versions: v10; alignment 64 bytes

| Byte offset | Section | Struct |
|------------:|---------|--------|
| 0 | Parameters | Framebuffer Parameters |
| 64 | Padding | Framebuffer Padding |

### Aggregate: Framebuffer

Versions: v11-v13; alignment 64 bytes

| Byte offset | Section | Struct |
|------------:|---------|--------|
| 0 | Parameters | Framebuffer Parameters |
| 72 | Padding | Framebuffer Padding |

### Framebuffer pointer

Versions: v10-v13

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 0 | Type | bool | default true |
| 0 | 1 | ZS CRC Extension present | bool |  |
| 0 | 5:2 | Render target count | uint | stored as value-1 |
| 0 | 63:6 | Pointer | address | stored as value>>6 |

### Fragment Job Payload

Versions: v10-v11; size 32 bytes (8 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 11:0 | Bound Min X | uint |  |
| 0 | 27:16 | Bound Min Y | uint |  |
| 1 | 11:0 | Bound Max X | uint |  |
| 1 | 27:16 | Bound Max Y | uint |  |
| 1 | 30:28 | Tile render order | enum Tile Render Order |  |
| 1 | 31 | Has Tile Enable Map | bool |  |
| 2 | 63:0 | Framebuffer | address |  |
| 4 | 63:0 | Tile Enable Map | address |  |
| 6 | 7:0 | Tile Enable Map Row Stride | uint |  |

### Shader Environment

Versions: v10-v11; size 64 bytes (16 words); alignment 64 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 31:0 | Attribute offset | uint |  |
| 1 | 7:0 | FAU count | uint |  |
| 8 | 63:0 | Resources | address |  |
| 10 | 63:0 | Shader | address |  |
| 12 | 63:0 | Thread storage | address |  |
| 14 | 63:0 | FAU | address |  |

### Compute size workgroup

Versions: v10-v15; size 4 bytes (1 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 9:0 | Workgroup size X | uint | stored as value-1 |
| 0 | 19:10 | Workgroup size Y | uint | stored as value-1 |
| 0 | 29:20 | Workgroup size Z | uint | stored as value-1 |
| 0 | 31 | Allow merging workgroups | bool |  |

### Resource

Versions: v10-v15; size 16 bytes (4 words); alignment 64 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 55:0 | Address | address |  |
| 1 | 24 | Contains descriptors | bool | default true |
| 2 | 63:0 | Size | uint |  |

### Depth/stencil

Versions: v10; size 32 bytes (8 words); alignment 32 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 3:0 | Type | enum Descriptor Type | default Depth/stencil |
| 0 | 6:4 | Front compare function | enum Func |  |
| 0 | 9:7 | Front stencil fail | enum Stencil Op |  |
| 0 | 12:10 | Front depth fail | enum Stencil Op |  |
| 0 | 15:13 | Front depth pass | enum Stencil Op |  |
| 0 | 18:16 | Back compare function | enum Func |  |
| 0 | 21:19 | Back stencil fail | enum Stencil Op |  |
| 0 | 24:22 | Back depth fail | enum Stencil Op |  |
| 0 | 27:25 | Back depth pass | enum Stencil Op |  |
| 0 | 30 | Stencil from shader | bool |  |
| 0 | 31 | Stencil test enable | bool |  |
| 1 | 7:0 | Front write mask | hex |  |
| 1 | 15:8 | Back write mask | hex |  |
| 1 | 23:16 | Front value mask | hex |  |
| 1 | 31:24 | Back value mask | hex |  |
| 2 | 7:0 | Front reference value | hex |  |
| 2 | 15:8 | Back reference value | hex |  |
| 4 | 21 | Shader read only Z/S | bool |  |
| 4 | 22 | Depth cull enable | bool | default true |
| 4 | 24:23 | Depth clamp mode | enum Depth Clamp Mode | default [0, 1] |
| 4 | 26:25 | Depth source | enum Depth Source | default Fixed function |
| 4 | 27 | Depth write enable | bool |  |
| 4 | 28 | Depth bias enable | bool |  |
| 4 | 31:29 | Depth function | enum Func |  |
| 5 | 31:0 | Depth units | float |  |
| 6 | 31:0 | Depth factor | float |  |
| 7 | 31:0 | Depth bias clamp | float |  |

### Depth/stencil

Versions: v11; size 32 bytes (8 words); alignment 32 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 3:0 | Type | enum Descriptor Type | default Depth/stencil |
| 0 | 6:4 | Front compare function | enum Func |  |
| 0 | 9:7 | Front stencil fail | enum Stencil Op |  |
| 0 | 12:10 | Front depth fail | enum Stencil Op |  |
| 0 | 15:13 | Front depth pass | enum Stencil Op |  |
| 0 | 18:16 | Back compare function | enum Func |  |
| 0 | 21:19 | Back stencil fail | enum Stencil Op |  |
| 0 | 24:22 | Back depth fail | enum Stencil Op |  |
| 0 | 27:25 | Back depth pass | enum Stencil Op |  |
| 0 | 30 | Stencil from shader | bool |  |
| 0 | 31 | Stencil test enable | bool |  |
| 1 | 7:0 | Front write mask | hex |  |
| 1 | 15:8 | Back write mask | hex |  |
| 1 | 23:16 | Front value mask | hex |  |
| 1 | 31:24 | Back value mask | hex |  |
| 2 | 7:0 | Front reference value | hex |  |
| 2 | 15:8 | Back reference value | hex |  |
| 4 | 21 | Separated Dependency Tracking | bool |  |
| 4 | 22 | Depth cull enable | bool | default true |
| 4 | 24:23 | Depth clamp mode | enum Depth Clamp Mode | default [0, 1] |
| 4 | 26:25 | Depth source | enum Depth Source | default Fixed function |
| 4 | 27 | Depth write enable | bool |  |
| 4 | 28 | Depth bias enable | bool |  |
| 4 | 31:29 | Depth function | enum Func |  |
| 5 | 31:0 | Depth units | float |  |
| 6 | 31:0 | Depth factor | float |  |
| 7 | 31:0 | Depth bias clamp | float |  |

### Depth/stencil

Versions: v12-v15; size 32 bytes (8 words); alignment 32 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 3:0 | Type | enum Descriptor Type | default Depth/stencil |
| 0 | 6:4 | Front compare function | enum Func |  |
| 0 | 9:7 | Front stencil fail | enum Stencil Op |  |
| 0 | 12:10 | Front depth fail | enum Stencil Op |  |
| 0 | 15:13 | Front depth pass | enum Stencil Op |  |
| 0 | 18:16 | Back compare function | enum Func |  |
| 0 | 21:19 | Back stencil fail | enum Stencil Op |  |
| 0 | 24:22 | Back depth fail | enum Stencil Op |  |
| 0 | 27:25 | Back depth pass | enum Stencil Op |  |
| 0 | 30 | Stencil from shader | bool |  |
| 0 | 31 | Stencil test enable | bool |  |
| 1 | 7:0 | Front write mask | hex |  |
| 1 | 15:8 | Back write mask | hex |  |
| 1 | 23:16 | Front value mask | hex |  |
| 1 | 31:24 | Back value mask | hex |  |
| 2 | 7:0 | Front reference value | hex |  |
| 2 | 15:8 | Back reference value | hex |  |
| 4 | 22 | Depth cull enable | bool | default true |
| 4 | 24:23 | Depth clamp mode | enum Depth Clamp Mode | default [0, 1] |
| 4 | 26:25 | Depth source | enum Depth Source | default Fixed function |
| 4 | 27 | Depth write enable | bool |  |
| 4 | 28 | Depth bias enable | bool |  |
| 4 | 31:29 | Depth function | enum Func |  |
| 5 | 31:0 | Depth units | float |  |
| 6 | 31:0 | Depth factor | float |  |
| 7 | 31:0 | Depth bias clamp | float |  |

### Vertex Array

Versions: v10-v11; size 12 bytes (3 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 0 | Packet | bool |  |
| 0 | 63:6 | Pointer | address | stored as value>>6 |
| 2 | 15:0 | Vertex packet stride | uint |  |
| 2 | 31:16 | Vertex attribute stride | uint |  |

### DCD Flags 0

Versions: v10; size 4 bytes (1 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 0 | Allow Forward Pixel To Kill | bool |  |
| 0 | 1 | Allow Forward Pixel To Be Killed | bool |  |
| 0 | 3:2 | Pixel Kill Operation | enum Pixel Kill |  |
| 0 | 5:4 | ZS Update Operation | enum Pixel Kill |  |
| 0 | 6 | Allow Primitive Reorder | bool |  |
| 0 | 7 | Overdraw Alpha0 | bool |  |
| 0 | 8 | Overdraw Alpha1 | bool |  |
| 0 | 9 | Clean Fragment Write | bool |  |
| 0 | 10 | Primitive Barrier | bool |  |
| 0 | 11 | Evaluate per-sample | bool |  |
| 0 | 13 | Aligned line-ends | bool |  |
| 0 | 15:14 | Occlusion Query | enum Occlusion Mode |  |
| 0 | 16 | Front Face CCW | bool |  |
| 0 | 17 | Cull Front Face | bool |  |
| 0 | 18 | Cull Back Face | bool |  |
| 0 | 19 | Multisample Enable | bool |  |
| 0 | 20 | Shader Modifies Coverage | bool |  |
| 0 | 21 | Alpha To Coverage Invert | bool |  |
| 0 | 22 | Alpha To Coverage | bool |  |
| 0 | 23 | Scissor To Bounding Box | bool |  |

### DCD Flags 0

Versions: v11; size 4 bytes (1 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 0 | Allow Forward Pixel To Kill | bool |  |
| 0 | 1 | Allow Forward Pixel To Be Killed | bool |  |
| 0 | 3:2 | Pixel Kill Operation | enum Pixel Kill |  |
| 0 | 5:4 | ZS Update Operation | enum Pixel Kill |  |
| 0 | 6 | Allow Primitive Reorder | bool |  |
| 0 | 7 | Overdraw Alpha0 | bool |  |
| 0 | 8 | Overdraw Alpha1 | bool |  |
| 0 | 9 | Clean Fragment Write | bool |  |
| 0 | 10 | Primitive Barrier | bool |  |
| 0 | 11 | Evaluate per-sample | bool |  |
| 0 | 13 | Aligned line-ends | bool |  |
| 0 | 15:14 | Occlusion Query | enum Occlusion Mode |  |
| 0 | 16 | Front Face CCW | bool |  |
| 0 | 17 | Cull Front Face | bool |  |
| 0 | 18 | Cull Back Face | bool |  |
| 0 | 19 | Multisample Enable | bool |  |
| 0 | 20 | Shader Modifies Coverage | bool |  |
| 0 | 21 | Alpha To Coverage Invert | bool |  |
| 0 | 22 | Alpha To Coverage | bool |  |
| 0 | 23 | Scissor To Bounding Box | bool |  |
| 0 | 25:24 | Conservative Rast Mode | enum Conservative Rast Mode |  |
| 0 | 26 | Cull Zero Area | bool |  |

### DCD Flags 0

Versions: v12-v15; size 4 bytes (1 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 0 | Allow Forward Pixel To Kill | bool |  |
| 0 | 1 | Allow Forward Pixel To Be Killed | bool |  |
| 0 | 3:2 | Pixel Kill Operation | enum Pixel Kill |  |
| 0 | 5:4 | ZS Update Operation | enum Pixel Kill |  |
| 0 | 7 | Overdraw Alpha0 | bool |  |
| 0 | 8 | Overdraw Alpha1 | bool |  |
| 0 | 9 | Clean Fragment Write | bool |  |
| 0 | 10 | Primitive Barrier | bool |  |
| 0 | 11 | Evaluate per-sample | bool |  |
| 0 | 12 | Disable VRS Clamp 2x2 | bool |  |
| 0 | 13 | Aligned line-ends | bool |  |
| 0 | 15:14 | Occlusion Query | enum Occlusion Mode |  |
| 0 | 16 | Front Face CCW | bool |  |
| 0 | 17 | Cull Front Face | bool |  |
| 0 | 18 | Cull Back Face | bool |  |
| 0 | 19 | Multisample Enable | bool |  |
| 0 | 20 | Shader Modifies Coverage | bool |  |
| 0 | 21 | Alpha To Coverage Invert | bool |  |
| 0 | 22 | Alpha To Coverage | bool |  |
| 0 | 23 | Scissor To Bounding Box | bool |  |
| 0 | 25:24 | Conservative Rast Mode | enum Conservative Rast Mode |  |
| 0 | 26 | Cull Zero Area | bool |  |
| 0 | 27 | Conservative Tracking | bool |  |

### DCD Flags 1

Versions: v10; size 4 bytes (1 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 15:0 | Sample Mask | hex |  |
| 0 | 23:16 | Render Target Mask | hex |  |

### DCD Flags 1

Versions: v11; size 4 bytes (1 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 15:0 | Sample Mask | hex |  |
| 0 | 26:16 | Render Target Mask | hex |  |
| 0 | 27 | Enable VRS Clamp 2x2 | bool |  |

### DCD Flags 1

Versions: v12-v15; size 4 bytes (1 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 15:0 | Sample Mask | hex |  |
| 0 | 27:16 | Render Target Mask | hex |  |

### DCD Flags 2

Versions: v10; size 4 bytes (1 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 11:0 | Read Mask | hex |  |
| 0 | 23:12 | Write Mask | hex |  |

### DCD Flags 2

Versions: v11-v12; size 4 bytes (1 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 11:0 | Read Mask | hex |  |
| 0 | 23:12 | Write Mask | hex |  |
| 0 | 24 | No Shader Stencil Read | bool |  |
| 0 | 25 | No Shader Depth Read | bool |  |

### DCD Flags 2

Versions: v13-v15; size 4 bytes (1 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 11:0 | Read Mask | hex |  |
| 0 | 23:12 | Write Mask | hex |  |
| 0 | 24 | No Shader Stencil Read | bool |  |
| 0 | 25 | No Shader Depth Read | bool |  |
| 0 | 26 | HSR Can Cull | bool |  |
| 0 | 27 | HSR Can Be Culled | bool |  |
| 0 | 28 | Z Write Or Stencil | bool |  |
| 0 | 29 | Enable Varying Shading In Pre Pass | bool |  |
| 0 | 30 | HSR Update Operation | enum HSR Update |  |
| 0 | 31 | HSR Prepass Kill Operation | enum HSR Prepass Kill |  |

### Draw

Versions: v10-v11; alignment 64 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 31:0 | Flags 0 | DCD Flags 0 |  |
| 1 | 31:0 | Flags 1 | DCD Flags 1 |  |
| 2 | 95:0 | Vertex array | Vertex Array |  |
| 5 | 31:0 | Flags 2 | DCD Flags 2 |  |
| 6 | 31:0 | Minimum Z | float |  |
| 7 | 31:0 | Maximum Z | float |  |
| 10 | 63:0 | Depth/stencil | address |  |
| 12 | 3:0 | Blend count | uint |  |
| 12 | 63:4 | Blend | address | stored as value>>4 |
| 14 | 63:0 | Occlusion | address |  |
| 16 | 511:0 | Shader | Shader Environment |  |

### Draw

Versions: v12-v15; alignment 64 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 31:0 | Flags 0 | DCD Flags 0 |  |
| 1 | 31:0 | Flags 1 | DCD Flags 1 |  |
| 2 | 63:0 | Vertex pointer | address |  |
| 5 | 31:0 | Flags 2 | DCD Flags 2 |  |
| 10 | 63:0 | Depth/stencil | address |  |
| 12 | 3:0 | Blend count | uint |  |
| 12 | 63:4 | Blend | address | stored as value>>4 |
| 14 | 63:0 | Occlusion | address |  |
| 18 | 63:0 | Vertex Resources | address |  |
| 20 | 63:0 | Vertex Shader | address |  |
| 22 | 63:0 | Vertex FAU | FAU Pointer |  |
| 24 | 63:0 | Fragment Resources | address |  |
| 26 | 63:0 | Fragment Shader | address |  |
| 28 | 63:0 | Thread storage | address |  |
| 30 | 63:0 | Fragment FAU | FAU Pointer |  |

### Primitive Size

Versions: v10-v12; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 31:0 | Fixed Sized | float |  |
| 0 | 63:0 | Size Array | uint |  |

### Enum: Finish Fragment Heap

Versions: v11-v15

| Value | Name |
|------:|------|
| 0 (0x0) | HEAP_NOP |
| 1 (0x1) | FRAG_END |

### Enum: VRS Draw Rate

Versions: v11-v15

| Value | Name |
|------:|------|
| 0 (0x0) | 1x1 |
| 1 (0x1) | 1x2 |
| 2 (0x2) | 1x4 |
| 4 (0x4) | 2x1 |
| 5 (0x5) | 2x2 |
| 6 (0x6) | 2x4 |
| 8 (0x8) | 4x1 |
| 9 (0x9) | 4x2 |
| 10 (0xa) | 4x4 |

### Enum: VRS Combiner

Versions: v11-v15

| Value | Name |
|------:|------|
| 0 (0x0) | Keep |
| 1 (0x1) | Replace |
| 2 (0x2) | Min |
| 3 (0x3) | Max |
| 4 (0x4) | Mul |

### Primitive Flags 2

Versions: v11-v13; size 4 bytes (1 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 3:0 | VRS Draw Rate | enum VRS Draw Rate | default 1x1 |
| 0 | 6:4 | VRS Combiner 0 | enum VRS Combiner | default Keep |
| 0 | 9:7 | VRS Combiner 1 | enum VRS Combiner | default Keep |

### Primitive Flags 2

Versions: v14-v15; size 4 bytes (1 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 3:0 | VRS Draw Rate | enum VRS Draw Rate | default 1x1 |
| 0 | 6:4 | VRS Combiner 0 | enum VRS Combiner | default Keep |
| 0 | 9:7 | VRS Combiner 1 | enum VRS Combiner | default Keep |
| 0 | 31:16 | View mask | hex |  |

### Enum: VRS Image Rate

Versions: v11-v15

| Value | Name |
|------:|------|
| 0 (0x0) | Granule 8x8 |
| 1 (0x1) | Granule 16x16 |
| 2 (0x2) | Granule 32x32 |

### Enum: Conservative Rast Mode

Versions: v11-v15

| Value | Name |
|------:|------|
| 0 (0x0) | Disabled |
| 1 (0x1) | Over Estimate |

### Enum: IDVS Pipeline Stage

Versions: v12-v15

| Value | Name |
|------:|------|
| 0 (0x0) | Internal |
| 1 (0x1) | Compute |
| 2 (0x2) | Vertex |
| 3 (0x3) | Tess Control |
| 4 (0x4) | Tess Eval |
| 5 (0x5) | Geometry |

### Enum: IDVS Shading Mode

Versions: v12-v15

| Value | Name |
|------:|------|
| 0 (0x0) | Early |
| 1 (0x1) | Deferred |

### Viewport

Versions: v12-v15; alignment 16 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 15:0 | Min X | uint |  |
| 0 | 31:16 | Min Y | uint |  |
| 1 | 15:0 | Max X | uint |  |
| 1 | 31:16 | Max Y | uint |  |
| 2 | 31:0 | Min Depth | float |  |
| 3 | 31:0 | Max Depth | float |  |

### FAU Pointer

Versions: v12-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 55:0 | Pointer | address |  |
| 1 | 31:24 | Count | uint |  |

### Enum: HSR Update

Versions: v13-v15

| Value | Name |
|------:|------|
| 0 (0x0) | Early |
| 1 (0x1) | Late |

### Enum: HSR Prepass Kill

Versions: v13-v15

| Value | Name |
|------:|------|
| 0 (0x0) | Follow HSR Update |
| 1 (0x1) | Late |

### Enum: Magnify Cutoff

Versions: v14-v15

| Value | Name |
|------:|------|
| 0 (0x0) | Zero |
| 1 (0x1) | Half |

### Enum: Border Color Mode

Versions: v14-v15

| Value | Name |
|------:|------|
| 0 (0x0) | Full |
| 1 (0x1) | Transparent Black |
| 2 (0x2) | Opaque Black |
| 3 (0x3) | Opaque White |

### Fragment Bounding Box

Versions: v14-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 15:0 | Bound Min X | uint |  |
| 0 | 31:16 | Bound Min Y | uint |  |
| 1 | 15:0 | Bound Max X | uint |  |
| 1 | 31:16 | Bound Max Y | uint |  |

### Fragment Flags 0

Versions: v14-v15; size 4 bytes (1 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 2:0 | Pre Frame 0 | enum Pre Post Frame Shader Mode |  |
| 0 | 5:3 | Pre Frame 1 | enum Pre Post Frame Shader Mode |  |
| 0 | 8:6 | Post Frame | enum Pre Post Frame Shader Mode |  |
| 0 | 10:9 | Downscale geometry | enum Downscale |  |
| 0 | 11 | HSR Prepass Enable | bool |  |
| 0 | 12 | HSR Prepass Interleaving Enable | bool |  |
| 0 | 13 | HSR Prepass Filter Enable | bool |  |
| 0 | 14 | HSR Hierarchical Optimizations Enable | bool |  |
| 0 | 23:16 | Color Write Enable | hex |  |
| 0 | 31:24 | Internal layer index | uint |  |

### Fragment Flags 1

Versions: v14-v15; size 4 bytes (1 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 2:0 | Sample Count | uint | default 1; stored as log2(value) |
| 0 | 5:3 | Sample Pattern | enum Sample Pattern |  |
| 0 | 12:9 | Effective Tile Size | uint | stored as log2(value) |
| 0 | 14 | First provoking vertex | bool |  |
| 0 | 15 | Point sprite coord origin max Y | bool | default true |
| 0 | 16 | Blend suppress Inf | bool |  |
| 0 | 17 | Blend suppress NaN | bool |  |
| 0 | 18 | Blend suppress denorm | bool |  |
| 0 | 19 | Blend suppress signed zero | bool |  |
| 0 | 23:20 | Render Target Count | uint | stored as value-1 |
| 0 | 31:24 | Color Buffer Allocation | uint | stored as value>>10 |

### Fragment Flags 2

Versions: v14-v15; size 4 bytes (1 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 7:0 | S Clear | uint |  |
| 0 | 15:8 | Color clean tile write enable | hex |  |
| 0 | 17:16 | Z Internal Format | enum Z Internal Format |  |
| 0 | 18 | Z Write Enable | bool |  |
| 0 | 19 | Z clean tile write enable | bool |  |
| 0 | 22 | S Write Enable | bool |  |
| 0 | 23 | S clean tile write enable | bool |  |
| 0 | 28 | Empty Tile Read Enable | bool |  |
| 0 | 29 | Empty Tile Write Enable | bool |  |
| 0 | 30 | CRC Read Enable | bool |  |
| 0 | 31 | CRC Write Enable | bool |  |

### Enum: IRD Serialize Mode

Versions: v14-v15

| Value | Name |
|------:|------|
| 0 (0x0) | None |
| 1 (0x1) | No shader |
| 2 (0x2) | No fragment |
| 3 (0x3) | Image region |
| 4 (0x4) | No side effects |

### Fragment Flags 3

Versions: v14-v15; size 4 bytes (1 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 2:0 | IRD serialize | enum IRD Serialize Mode | default None |
| 0 | 3 | IRD unsafe output | bool |  |
| 0 | 4 | Job is pilot | bool |  |
| 0 | 5 | Job has side effects | bool |  |
| 0 | 6 | IRD tile writeback wait | bool |  |

### Frame Size

Versions: v14-v15; size 4 bytes (1 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 15:0 | Width | uint | stored as value-1 |
| 0 | 31:16 | Height | uint | stored as value-1 |

### Iter Trace ID 0

Versions: v14-v15; size 4 bytes (1 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 23:0 | Interface Bits | hex |  |
| 0 | 31:24 | Internal Bits | hex |  |

### Iter Trace ID 1

Versions: v14-v15; size 4 bytes (1 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 7:0 | Interface Bits | hex |  |
| 0 | 31:8 | Internal Bits | hex |  |

### VRS Image

Versions: v14-v15; size 8 bytes (2 words)

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 2:0 | VRS Image Rate | enum VRS Image Rate |  |
| 0 | 63:5 | VRS Image Plane | address |  |

### Shader Program Pointer

Versions: v15; size 8 bytes (2 words); alignment 8 bytes

| Word | Bits | Field | Type | Notes |
|-----:|-----:|-------|------|-------|
| 0 | 4:0 | Register Count | uint | value aligned to 16; stored as value>>3; stored as value-1 |
| 0 | 55:5 | Pointer | address | stored as value>>5 |
