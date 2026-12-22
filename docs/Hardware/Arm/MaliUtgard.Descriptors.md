# Mali Utgard descriptor and state layouts

Generated from `mesa/src/gallium/drivers/lima/genxml/common.xml` (Mesa 27.0.0-devel). Companion to
[MaliUtgard.md](MaliUtgard.md).

Conventions: structures are arrays of little-endian 32-bit words. *Word:bit* is the first bit of the field;
*Bits* is the absolute bit range counted from bit 0 of word 0, so a field may run across a word boundary
(for example a 26-bit mipmap address that starts at word 6 bit 30 continues into word 7). Modifiers:
`shr(n)` stores value >> n (the low n bits of the value must be zero); `minus(n)` stores value - n;
`log2` stores log2(value). Types: `unorm8`/`unorm16` store round(clamp(f,0,1) * 255 / 65535);
`ulod` is unsigned fixed point with 4 fractional bits (value * 16, clamped to the field);
`slod` is two's-complement fixed point with 4 fractional bits. Fields named Unknown are not understood;
write 0 unless the main document gives a value.

## Enumerations

### Texel Format

| Value | Name |
|-------|------|
| 0x09 (9) | L8 |
| 0x0a (10) | A8 |
| 0x0b (11) | I8 |
| 0x0e (14) | BGR_565 |
| 0x0f (15) | BGRA_5551 |
| 0x10 (16) | BGRA_4444 |
| 0x11 (17) | L8A8 |
| 0x12 (18) | L16 |
| 0x13 (19) | A16 |
| 0x14 (20) | I16 |
| 0x15 (21) | RGB_888 |
| 0x16 (22) | RGBA_8888 |
| 0x17 (23) | RGBX_8888 |
| 0x20 (32) | ETC1_RGB8 |
| 0x22 (34) | L16_FLOAT |
| 0x23 (35) | A16_FLOAT |
| 0x24 (36) | I16_FLOAT |
| 0x25 (37) | L16A16_FLOAT |
| 0x26 (38) | R16G16B16A16_FLOAT |
| 0x2c (44) | Z24X8 |
| 0x2f (47) | R16G16B16_FLOAT |
| 0x32 (50) | Z24S8_RLD |

### Texture Range

| Value | Name |
|-------|------|
| 0 (0) | UNORM |
| 1 (1) | SNORM HALF |
| 2 (2) | SNORM |
| 3 (3) | UNORM INVERTED |

### Sampler Dimension

| Value | Name |
|-------|------|
| 0 (0) | 1D |
| 1 (1) | 2D |
| 2 (2) | 3D |

### Mipfilter

| Value | Name |
|-------|------|
| 0 (0) | Nearest |
| 3 (3) | Linear |

### Tex Wrap

| Value | Name |
|-------|------|
| 0 (0) | Repeat |
| 1 (1) | Clamp To Edge |
| 2 (2) | Clamp |
| 3 (3) | Clamp To Border |
| 4 (4) | Mirror Repeat |
| 5 (5) | Mirror Clamp To Edge |
| 6 (6) | Mirror Clamp |
| 7 (7) | Mirror Clamp To Border |

### Texture Layout

| Value | Name |
|-------|------|
| 0 (0) | Linear |
| 3 (3) | Tiled |

### Polygon Tile Size

| Value | Name |
|-------|------|
| 0 (0) | 1x1 |
| 1 (1) | 2x2 |
| 2 (2) | 4x4 |

### Blend Func

| Value | Name |
|-------|------|
| 0 (0) | Subtract |
| 1 (1) | Reverse Subtract |
| 2 (2) | Add |
| 3 (3) | Logicop |
| 4 (4) | Min |
| 5 (5) | Max |

### Blend Factor Color

| Value | Name |
|-------|------|
| 0 (0) | SRC Color |
| 1 (1) | DST Color |
| 2 (2) | Const Color |
| 3 (3) | Zero |
| 4 (4) | SRC Alpha SAT |
| 5 (5) | SRC1 Color |
| 8 (8) | INV SRC Color |
| 9 (9) | INV DST Color |
| 10 (10) | INV Const Color |
| 11 (11) | One |
| 13 (13) | INV SRC1 Color |
| 16 (16) | SRC Alpha |
| 17 (17) | DST Alpha |
| 18 (18) | Const Alpha |
| 21 (21) | SRC1 Alpha |
| 24 (24) | INV SRC Alpha |
| 25 (25) | INV DST Alpha |
| 26 (26) | INV Const Alpha |
| 29 (29) | INV SRC1 Alpha |

### Blend Factor Alpha

| Value | Name |
|-------|------|
| 0 (0) | SRC Alpha |
| 1 (1) | DST Alpha |
| 2 (2) | Const Alpha |
| 3 (3) | Zero |
| 4 (4) | SRC Alpha SAT |
| 5 (5) | SRC1 Alpha |
| 8 (8) | INV SRC Alpha |
| 9 (9) | INV DST Alpha |
| 10 (10) | INV Const Alpha |
| 11 (11) | One |
| 13 (13) | INV SRC1 Alpha |

### Logic Op

| Value | Name |
|-------|------|
| 0 (0) | CLEAR |
| 1 (1) | NOR |
| 2 (2) | AND Inverted |
| 3 (3) | COPY Inverted |
| 4 (4) | AND Reverse |
| 5 (5) | INVERT |
| 6 (6) | XOR |
| 7 (7) | NAND |
| 8 (8) | AND |
| 9 (9) | EQUIV |
| 10 (10) | NOOP |
| 11 (11) | OR Inverted |
| 12 (12) | COPY |
| 13 (13) | OR Reverse |
| 14 (14) | OR |
| 15 (15) | SET |

### Draw mode

| Value | Name |
|-------|------|
| 0 (0) | Points |
| 1 (1) | Lines |
| 2 (2) | Triangles |

### Varying Type

| Value | Name |
|-------|------|
| 0 (0) | Vec4 FP32 |
| 1 (1) | Vec2 FP32 |
| 2 (2) | Vec4 FP16 |
| 3 (3) | Vec2 FP16 |
| 4 (4) | Vec2 SNORM16 |
| 5 (5) | Vec2 UNORM16 |
| 6 (6) | Vec3 LOWP |
| 7 (7) | Vec4 UNORM8 |

### Stencil OP

| Value | Name |
|-------|------|
| 0 (0) | Keep |
| 1 (1) | Replace |
| 2 (2) | Zero |
| 3 (3) | Invert |
| 4 (4) | Incr Wrap |
| 5 (5) | Decr Wrap |
| 6 (6) | Incr |
| 7 (7) | Decr |

### Compare Func

| Value | Name |
|-------|------|
| 0 (0) | Never |
| 1 (1) | Less |
| 2 (2) | Equal |
| 3 (3) | Lequal |
| 4 (4) | Greater |
| 5 (5) | Notequal |
| 6 (6) | Gequal |
| 7 (7) | Always |

## Structures

### Texture Descriptor

Size: 64 bytes.

| Field | Word:bit | Bits | Size | Type | Modifier |
|-------|----------|------|------|------|----------|
| Texel Format | 0:0 | 0-5 | 6 | Texel Format |  |
| Reverse Component Order | 0:6 | 6-6 | 1 | bool |  |
| Swap RB | 0:7 | 7-7 | 1 | bool |  |
| Range | 0:8 | 8-9 | 2 | Texture Range |  |
| Has Signed Components | 0:10 | 10-10 | 1 | bool |  |
| Unknown 0 | 0:11 | 11-15 | 5 | hex |  |
| Stride | 0:16 | 16-30 | 15 | uint |  |
| Unknown 1 | 0:31 | 31-38 | 8 | hex |  |
| Unnorm Coords | 1:7 | 39-39 | 1 | bool |  |
| Unknown 2 | 1:8 | 40-40 | 1 | bool |  |
| Cube Map | 1:9 | 41-41 | 1 | bool |  |
| Sampler Dim | 1:10 | 42-43 | 2 | Sampler Dimension |  |
| Min Lod | 1:12 | 44-51 | 8 | ulod |  |
| Max Lod | 1:20 | 52-59 | 8 | ulod |  |
| Lod Bias | 1:28 | 60-68 | 9 | slod |  |
| Max Anisotropy | 2:5 | 69-71 | 3 | uint | log2 |
| Has Stride | 2:8 | 72-72 | 1 | bool |  |
| Mipfilter | 2:9 | 73-74 | 2 | Mipfilter |  |
| Min Img Filter Nearest | 2:11 | 75-75 | 1 | bool |  |
| Mag Img Filter Nearest | 2:12 | 76-76 | 1 | bool |  |
| Wrap S | 2:13 | 77-79 | 3 | Tex Wrap |  |
| Wrap T | 2:16 | 80-82 | 3 | Tex Wrap |  |
| Wrap R | 2:19 | 83-85 | 3 | Tex Wrap |  |
| Width | 2:22 | 86-98 | 13 | uint |  |
| Height | 3:3 | 99-111 | 13 | uint |  |
| Depth | 3:16 | 112-124 | 13 | uint |  |
| Border Red | 3:29 | 125-140 | 16 | unorm16 |  |
| Border Green | 4:13 | 141-156 | 16 | unorm16 |  |
| Border Blue | 4:29 | 157-172 | 16 | unorm16 |  |
| Border Alpha | 5:13 | 173-188 | 16 | unorm16 |  |
| Unknown 4 | 5:29 | 189-204 | 16 | hex |  |
| Layout | 6:13 | 205-206 | 2 | Texture Layout |  |
| Unknown 5 | 6:15 | 207-221 | 15 | hex |  |
| Mip 0 | 6:30 | 222-247 | 26 | hex | shr(6) |
| Mip 1 | 7:24 | 248-273 | 26 | hex | shr(6) |
| Mip 2 | 8:18 | 274-299 | 26 | hex | shr(6) |
| Mip 3 | 9:12 | 300-325 | 26 | hex | shr(6) |
| Mip 4 | 10:6 | 326-351 | 26 | hex | shr(6) |
| Mip 5 | 11:0 | 352-377 | 26 | hex | shr(6) |
| Mip 6 | 11:26 | 378-403 | 26 | hex | shr(6) |
| Mip 7 | 12:20 | 404-429 | 26 | hex | shr(6) |
| Mip 8 | 13:14 | 430-455 | 26 | hex | shr(6) |
| Mip 9 | 14:8 | 456-481 | 26 | hex | shr(6) |
| Mip 10 | 15:2 | 482-507 | 26 | hex | shr(6) |
| Unknown 6 | 15:28 | 508-511 | 4 | hex |  |

### Clear Value 8bpc Color

Size: 4 bytes.

| Field | Word:bit | Bits | Size | Type | Modifier |
|-------|----------|------|------|------|----------|
| Red | 0:0 | 0-7 | 8 | unorm8 |  |
| Green | 0:8 | 8-15 | 8 | unorm8 |  |
| Blue | 0:16 | 16-23 | 8 | unorm8 |  |
| Alpha | 0:24 | 24-31 | 8 | unorm8 |  |

### Clear Value 16bpc Color

Size: 8 bytes.

| Field | Word:bit | Bits | Size | Type | Modifier |
|-------|----------|------|------|------|----------|
| Red | 0:0 | 0-15 | 16 | unorm16 |  |
| Green | 0:16 | 16-31 | 16 | unorm16 |  |
| Blue | 1:0 | 32-47 | 16 | unorm16 |  |
| Alpha | 1:16 | 48-63 | 16 | unorm16 |  |

### Tilebuffer Channel Layout

Size: 2 bytes.

| Field | Word:bit | Bits | Size | Type | Modifier |
|-------|----------|------|------|------|----------|
| Red | 0:0 | 0-3 | 4 | uint |  |
| Green | 0:4 | 4-7 | 4 | uint |  |
| Blue | 0:8 | 8-11 | 4 | uint |  |
| Alpha | 0:12 | 12-15 | 4 | uint |  |

### PP Frame

Size: 92 bytes.

| Field | Word:bit | Bits | Size | Type | Modifier |
|-------|----------|------|------|------|----------|
| PLBU Array Address | 0:3 | 3-31 | 29 | uint | shr(3) |
| Render Address | 1:6 | 38-63 | 26 | uint | shr(6) |
| Vertex Address | 2:6 | 70-95 | 26 | uint | shr(6) |
| FP16 Tilebuffer | 3:0 | 96-96 | 1 | bool |  |
| Early Z | 3:1 | 97-97 | 1 | bool | global early-Z enable; the only bit set at reset (vendor driver: reset value 0x2) |
| Early Z 1 Disable | 3:3 | 99-99 | 1 | bool |  |
| Early Z 2 Disable | 3:4 | 100-100 | 1 | bool |  |
| Origin Lower Left | 3:5 | 101-101 | 1 | bool |  |
| Quad Cover Summation | 3:6 | 102-102 | 1 | bool |  |
| Clear Value Depth | 4:0 | 128-151 | 24 | uint |  |
| Clear Value Stencil | 5:0 | 160-167 | 8 | uint |  |
| Clear Value 16bpc Color | 6:0 | 192-255 | 64 | Clear Value 16bpc Color |  |
| Clear Value 8bpc Color 0 | 6:0 | 192-223 | 32 | Clear Value 8bpc Color |  |
| Clear Value 8bpc Color 1 | 7:0 | 224-255 | 32 | Clear Value 8bpc Color |  |
| Clear Value 8bpc Color 2 | 8:0 | 256-287 | 32 | Clear Value 8bpc Color |  |
| Clear Value 8bpc Color 3 | 9:0 | 288-319 | 32 | Clear Value 8bpc Color |  |
| Bounding Box Right | 10:0 | 320-333 | 14 | uint | minus(1) |
| Bounding Box Left | 10:16 | 336-339 | 4 | uint |  |
| Bounding Box Bottom | 11:0 | 352-365 | 14 | uint | minus(1) |
| Fragment Stack Address | 12:6 | 390-415 | 26 | hex | shr(6) |
| Fragment Stack Size | 13:0 | 416-431 | 16 | uint |  |
| Fragment Stack Pointer Initial Value | 13:16 | 432-447 | 16 | hex |  |
| Origin X | 16:0 | 512-527 | 16 | uint |  |
| Origin Y | 17:0 | 544-559 | 16 | uint | minus(1) |
| Subpixel Specifier | 18:0 | 576-583 | 8 | uint | 0x77 = 1/16 pixel (all drivers); reset value 0x75 |
| Tiebreak Mode | 19:0 | 608-609 | 2 | uint |  |
| Polygon Tile Amount X | 20:0 | 640-645 | 6 | uint |  |
| Polygon Tile Amount Y | 20:16 | 656-661 | 6 | uint |  |
| Polygon Tile Size | 20:28 | 668-669 | 2 | Polygon Tile Size |  |
| Scale Points and Lines | 21:0 | 672-672 | 1 | bool |  |
| Scale Dithering Matrix | 21:1 | 673-673 | 1 | bool |  |
| Scale Fragcoord | 21:2 | 674-674 | 1 | bool |  |
| Scale Derivatives | 21:3 | 675-675 | 1 | bool |  |
| Flip Sprites | 21:8 | 680-680 | 1 | bool |  |
| Flip Dithering Matrix | 21:9 | 681-681 | 1 | bool |  |
| Flip Fragcoord | 21:10 | 682-682 | 1 | bool |  |
| Flip Derivatives | 21:11 | 683-683 | 1 | bool |  |
| Scale Factor X | 21:16 | 688-690 | 3 | uint |  |
| Scale Factor Y | 21:20 | 692-694 | 3 | uint |  |
| Tilebuffer Channel Layout | 22:0 | 704-719 | 16 | Tilebuffer Channel Layout |  |

### Stencil

Size: 4 bytes.

| Field | Word:bit | Bits | Size | Type | Modifier |
|-------|----------|------|------|------|----------|
| Compare Function | 0:0 | 0-2 | 3 | Compare Func |  |
| Stencil Fail | 0:3 | 3-5 | 3 | Stencil OP |  |
| Depth Fail | 0:6 | 6-8 | 3 | Stencil OP |  |
| Depth Pass | 0:9 | 9-11 | 3 | Stencil OP |  |
| Unknown | 0:12 | 12-15 | 4 | hex |  |
| Reference Value | 0:16 | 16-23 | 8 | hex |  |
| Mask | 0:24 | 24-31 | 8 | hex |  |

### Render State

Size: 64 bytes.

| Field | Word:bit | Bits | Size | Type | Modifier |
|-------|----------|------|------|------|----------|
| Blend Color B | 0:0 | 0-7 | 8 | unorm8 |  |
| Blend Color G | 0:16 | 16-23 | 8 | unorm8 |  |
| Blend Color R | 1:0 | 32-39 | 8 | unorm8 |  |
| Blend Color A | 1:16 | 48-55 | 8 | unorm8 |  |
| Blend Func RGB | 2:0 | 64-66 | 3 | Blend Func |  |
| Blend Func A | 2:3 | 67-69 | 3 | Blend Func |  |
| Logicop RGB | 2:6 | 70-73 | 4 | Logic Op |  |
| Blend Factor SRC RGB | 2:6 | 70-74 | 5 | Blend Factor Color |  |
| Blend Factor DST RGB | 2:11 | 75-79 | 5 | Blend Factor Color |  |
| Logicop A | 2:16 | 80-83 | 4 | Logic Op |  |
| Blend Factor SRC A | 2:16 | 80-83 | 4 | Blend Factor Alpha |  |
| Blend Factor DST A | 2:20 | 84-87 | 4 | Blend Factor Alpha |  |
| Unknown 0 | 2:24 | 88-91 | 4 | hex |  |
| Color Mask | 2:28 | 92-95 | 4 | hex |  |
| Depth Test | 3:0 | 96-96 | 1 | bool |  |
| Depth Compare Func | 3:1 | 97-99 | 3 | Compare Func |  |
| Depth Test Near Clip Disable | 3:4 | 100-100 | 1 | bool |  |
| Depth Test Far Clip Disable | 3:5 | 101-101 | 1 | bool |  |
| Frag Depth Register | 3:6 | 102-105 | 4 | hex |  |
| Shader Writes Depth Stencil | 3:10 | 106-106 | 1 | bool |  |
| Shader Writes Depth | 3:11 | 107-107 | 1 | bool |  |
| Shader Writes Stencil | 3:12 | 108-108 | 1 | bool |  |
| Unknown 1 | 3:13 | 109-111 | 3 | hex |  |
| Depth Offset Scale | 3:16 | 112-119 | 8 | hex |  |
| Depth Offset Units | 3:24 | 120-127 | 8 | hex |  |
| Viewport Near | 4:0 | 128-143 | 16 | unorm16 |  |
| Viewport Far | 4:16 | 144-159 | 16 | unorm16 |  |
| Stencil Front | 5:0 | 160-191 | 32 | Stencil |  |
| Stencil Back | 6:0 | 192-223 | 32 | Stencil |  |
| Stencil Write Mask Front | 7:0 | 224-231 | 8 | hex |  |
| Stencil Write Mask Back | 7:8 | 232-239 | 8 | hex |  |
| Alpha Reference Value | 7:16 | 240-247 | 8 | unorm8 |  |
| Unknown 2 | 7:24 | 248-255 | 8 | hex |  |
| Alpha Test Func | 8:0 | 256-258 | 3 | Compare Func |  |
| MSAA | 8:3 | 259-262 | 4 | hex |  |
| Alpha To Coverage | 8:7 | 263-263 | 1 | bool |  |
| Alpha To One | 8:8 | 264-264 | 1 | bool |  |
| Unknown 3 | 8:9 | 265-265 | 1 | bool |  |
| Draw mode | 8:10 | 266-267 | 2 | Draw mode |  |
| Sample Mask | 8:12 | 268-271 | 4 | hex |  |
| Frag Color Register 0 | 8:16 | 272-275 | 4 | hex |  |
| Frag Color Register 1 | 8:20 | 276-279 | 4 | hex |  |
| Frag Color Register 2 | 8:24 | 280-283 | 4 | hex |  |
| Frag Color Register 3 | 8:28 | 284-287 | 4 | hex |  |
| FS First Instr Length | 9:0 | 288-292 | 5 | uint |  |
| Shader Address | 9:5 | 293-319 | 27 | hex | shr(5) |
| Varying Type 0 | 10:0 | 320-322 | 3 | Varying Type |  |
| Varying Type 1 | 10:3 | 323-325 | 3 | Varying Type |  |
| Varying Type 2 | 10:6 | 326-328 | 3 | Varying Type |  |
| Varying Type 3 | 10:9 | 329-331 | 3 | Varying Type |  |
| Varying Type 4 | 10:12 | 332-334 | 3 | Varying Type |  |
| Varying Type 5 | 10:15 | 335-337 | 3 | Varying Type |  |
| Varying Type 6 | 10:18 | 338-340 | 3 | Varying Type |  |
| Varying Type 7 | 10:21 | 341-343 | 3 | Varying Type |  |
| Varying Type 8 | 10:24 | 344-346 | 3 | Varying Type |  |
| Varying Type 9 | 10:27 | 347-349 | 3 | Varying Type |  |
| Varying Type 10 Low | 10:30 | 350-351 | 2 | uint |  |
| Uniform Count | 11:0 | 352-355 | 4 | hex |  |
| Uniforms Address | 11:4 | 356-383 | 28 | hex | shr(4) |
| Unknown 4 | 12:0 | 384-387 | 4 | hex |  |
| Textures Address | 12:4 | 388-415 | 28 | hex | shr(4) |
| Varying Stride | 13:0 | 416-420 | 5 | uint | shr(3) |
| Has Samplers | 13:5 | 421-421 | 1 | bool |  |
| Unknown 5 | 13:6 | 422-422 | 1 | bool |  |
| Has Uniforms | 13:7 | 423-423 | 1 | bool |  |
| Unknown 6 | 13:8 | 424-424 | 1 | bool | early-Z test or update flag (GX525 errata 499664/618666; the other of the pair is bit 9) |
| Early Z | 13:9 | 425-425 | 1 | bool | early-Z test or update flag, see bit 8 |
| Unknown 7 | 13:10 | 426-427 | 2 | hex |  |
| Pixel Kill | 13:12 | 428-428 | 1 | bool |  |
| Unknown 8 | 13:13 | 429-429 | 1 | bool |  |
| Sampler Count | 13:14 | 430-443 | 14 | uint |  |
| Frag Color 1 Register | 13:28 | 444-447 | 4 | hex |  |
| Unknown 9 | 14:0 | 448-459 | 12 | hex |  |
| Front face CCW | 14:12 | 460-460 | 1 | bool |  |
| Dithering | 14:13 | 461-461 | 1 | bool |  |
| Unknown 10 | 14:14 | 462-463 | 2 | hex |  |
| Uniform Bit | 14:16 | 464-464 | 1 | bool |  |
| Unknown 11 | 14:17 | 465-479 | 15 | hex |  |
| Varying Type 10 High | 15:0 | 480-480 | 1 | uint |  |
| Varying Type 11 | 15:1 | 481-483 | 3 | Varying Type |  |
| Varyings Address | 15:4 | 484-511 | 28 | hex | shr(4) |
