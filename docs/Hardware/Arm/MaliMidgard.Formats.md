# Arm Mali Midgard: pixel format tables

Companion to [MaliMidgard.md](MaliMidgard.md). Lists the hardware pixel format word used by texture, attribute,
varying and framebuffer descriptors on Midgard (v4 T600/T620/T720 and v5 T760/T8xx), and the colour buffer formats
the fixed-function blender can write. Generated from the reference format table, evaluated for the v4/v5 build;
v4 uses the same table except where noted.

## Pixel format word (22 bits)

| Bits | Meaning |
|---|---|
| [2:0] | Source channel for output R (Channel enum: 0 R, 1 G, 2 B, 3 A, 4 constant 0, 5 constant 1) |
| [5:3] | Source channel for output G |
| [8:6] | Source channel for output B |
| [11:9] | Source channel for output A |
| [19:12] | Format enum value (memory layout of one texel/element) |
| 20 | sRGB: decode (sample) or encode (write) the colour channels as sRGB |
| 21 | Not described by any source (Mesa genxml, Mesa format tables, Arm kbase); write 0. See MaliMidgard.md section 19 |

The word is placed at bit 10 of an Attribute record (`Format` field), at word 2 bits [21:0] of the Texture
descriptor, and in the framebuffer descriptors as described in the main document. The swizzle column below is
written as four letters for outputs R, G, B, A; the numeric swizzle is given in hex.

Uses: V vertex attribute / varying, T sampled texture, R colour render target, Z depth/stencil attachment, I storage
image (implemented with attribute descriptors on Midgard), B texel buffer. A use that is missing is not supported by
the hardware or not validated in the reference driver.

Compressed formats (marked "compressed") are usable only when bit N of TEXTURE_FEATURES_0 is set, where N is the
Format enum value. ASTC (values 20-23) exists only in the v5 Format enum; on v4 those values are reserved.

## Format word per API format

| API format | Mali format | Value | Swizzle | Swizzle hex | sRGB | Uses |
|---|---|---|---|---|---|---|
| NONE | CONSTANT | 95 | 0000 | 0x924 | no | V T R I B |
| R5G6B5_UNORM | RGB565 | 64 | RGB1 | 0xA88 | no | V T R I B |
| B5G6R5_UNORM | RGB565 | 64 | BGR1 | 0xA0A | no | V T R I B |
| R5G5B5X1_UNORM | RGB5_A1_UNORM | 65 | RGB1 | 0xA88 | no | V T I B |
| B5G5R5X1_UNORM | RGB5_A1_UNORM | 65 | BGR1 | 0xA0A | no | V T I B |
| R5G5B5A1_UNORM | RGB5_A1_UNORM | 65 | RGBA | 0x688 | no | V T R I B |
| B5G5R5A1_UNORM | RGB5_A1_UNORM | 65 | BGRA | 0x60A | no | V T R I B |
| R10G10B10X2_UNORM | RGB10_A2_UNORM | 67 | RGB1 | 0xA88 | no | V T R I B |
| B10G10R10X2_UNORM | RGB10_A2_UNORM | 67 | BGR1 | 0xA0A | no | V T R I B |
| R10G10B10A2_UNORM | RGB10_A2_UNORM | 67 | RGBA | 0x688 | no | V T R I B |
| B10G10R10A2_UNORM | RGB10_A2_UNORM | 67 | BGRA | 0x60A | no | V T R I B |
| R10G10B10X2_SNORM | RGB10_A2_SNORM | 69 | RGB1 | 0xA88 | no | V T I B |
| R10G10B10A2_SNORM | RGB10_A2_SNORM | 69 | RGBA | 0x688 | no | V T I B |
| B10G10R10A2_SNORM | RGB10_A2_SNORM | 69 | BGRA | 0x60A | no | V T I B |
| R3G3B2_UNORM | RGB332_UNORM | 75 | RGB1 | 0xA88 | no | T |
| R10G10B10A2_UINT | RGB10_A2UI | 71 | RGBA | 0x688 | no | V T R I B |
| B10G10R10A2_UINT | RGB10_A2UI | 71 | BGRA | 0x60A | no | V T R I B |
| R10G10B10A2_USCALED | RGB10_A2UI | 71 | RGBA | 0x688 | no | V |
| B10G10R10A2_USCALED | RGB10_A2UI | 71 | BGRA | 0x60A | no | V |
| R10G10B10A2_SINT | RGB10_A2I | 73 | RGBA | 0x688 | no | V T R |
| B10G10R10A2_SINT | RGB10_A2I | 73 | BGRA | 0x60A | no | V T R |
| R10G10B10A2_SSCALED | RGB10_A2I | 73 | RGBA | 0x688 | no | V |
| B10G10R10A2_SSCALED | RGB10_A2I | 73 | BGRA | 0x60A | no | V |
| R8_SSCALED | R8I | 195 | R001 | 0xB20 | no | V |
| R8G8_SSCALED | RG8I | 203 | RG01 | 0xB08 | no | V |
| R8G8B8_SSCALED | RGB8I | 211 | RGB1 | 0xA88 | no | V |
| B8G8R8_SSCALED | RGB8I | 211 | BGR1 | 0xA0A | no | V |
| R8G8B8A8_SSCALED | RGBA8I | 219 | RGBA | 0x688 | no | V |
| B8G8R8A8_SSCALED | RGBA8I | 219 | BGRA | 0x60A | no | V |
| A8B8G8R8_SSCALED | RGBA8I | 219 | ABGR | 0x053 | no | V |
| R8_USCALED | R8UI | 131 | R001 | 0xB20 | no | V |
| R8G8_USCALED | RG8UI | 139 | RG01 | 0xB08 | no | V |
| R8G8B8_USCALED | RGB8UI | 147 | RGB1 | 0xA88 | no | V |
| B8G8R8_USCALED | RGB8UI | 147 | BGR1 | 0xA0A | no | V |
| R8G8B8A8_USCALED | RGBA8UI | 155 | RGBA | 0x688 | no | V |
| B8G8R8A8_USCALED | RGBA8UI | 155 | BGRA | 0x60A | no | V |
| A8B8G8R8_USCALED | RGBA8UI | 155 | ABGR | 0x053 | no | V |
| R16_USCALED | R16UI | 132 | R001 | 0xB20 | no | V |
| R16G16_USCALED | RG16UI | 140 | RG01 | 0xB08 | no | V |
| R16G16B16A16_USCALED | RGBA16UI | 156 | RGBA | 0x688 | no | V |
| R16_SSCALED | R16I | 196 | R001 | 0xB20 | no | V |
| R16G16_SSCALED | RG16I | 204 | RG01 | 0xB08 | no | V |
| R16G16B16A16_SSCALED | RGBA16I | 220 | RGBA | 0x688 | no | V |
| R32_USCALED | R32UI | 133 | R001 | 0xB20 | no | V |
| R32G32_USCALED | RG32UI | 141 | RG01 | 0xB08 | no | V |
| R32G32B32_USCALED | RGB32UI | 149 | RGB1 | 0xA88 | no | V |
| R32G32B32A32_USCALED | RGBA32UI | 157 | RGBA | 0x688 | no | V |
| R32_SSCALED | R32I | 197 | R001 | 0xB20 | no | V |
| R32G32_SSCALED | RG32I | 205 | RG01 | 0xB08 | no | V |
| R32G32B32_SSCALED | RGB32I | 213 | RGB1 | 0xA88 | no | V |
| R32G32B32A32_SSCALED | RGBA32I | 221 | RGBA | 0x688 | no | V |
| R32_FIXED | R32_FIXED | 81 | R001 | 0xB20 | no | V |
| R32G32_FIXED | RG32_FIXED | 82 | RG01 | 0xB08 | no | V |
| R32G32B32_FIXED | RGB32_FIXED | 83 | RGB1 | 0xA88 | no | V |
| R32G32B32A32_FIXED | RGBA32_FIXED | 84 | RGBA | 0x688 | no | V |
| R11G11B10_FLOAT | R11F_G11F_B10F | 89 | RGB1 | 0xA88 | no | V T R I B |
| R9G9B9E5_FLOAT | R9F_G9F_B9F_E5F | 91 | RGB1 | 0xA88 | no | T |
| R8_SNORM | R8_SNORM | 99 | R001 | 0xB20 | no | V T I B |
| R16_SNORM | R16_SNORM | 100 | R001 | 0xB20 | no | V T I B |
| R8G8_SNORM | RG8_SNORM | 107 | RG01 | 0xB08 | no | V T I B |
| R16G16_SNORM | RG16_SNORM | 108 | RG01 | 0xB08 | no | V T I B |
| R8G8B8_SNORM | RGB8_SNORM | 115 | RGB1 | 0xA88 | no | V T I B |
| R8G8B8A8_SNORM | RGBA8_SNORM | 123 | RGBA | 0x688 | no | V T I B |
| B8G8R8A8_SNORM | RGBA8_SNORM | 123 | BGRA | 0x60A | no | V T I B |
| R16G16B16A16_SNORM | RGBA16_SNORM | 124 | RGBA | 0x688 | no | V T I B |
| I8_SINT | R8I | 195 | RRRR | 0x000 | no | V T R I B |
| L8_SINT | R8I | 195 | RRR1 | 0xA00 | no | V T R I B |
| I8_UINT | R8UI | 131 | RRRR | 0x000 | no | V T R I B |
| L8_UINT | R8UI | 131 | RRR1 | 0xA00 | no | V T R I B |
| I16_SINT | R16I | 196 | RRRR | 0x000 | no | V T R I B |
| L16_SINT | R16I | 196 | RRR1 | 0xA00 | no | V T R I B |
| I16_UINT | R16UI | 132 | RRRR | 0x000 | no | V T R I B |
| L16_UINT | R16UI | 132 | RRR1 | 0xA00 | no | V T R I B |
| I32_SINT | R32I | 197 | RRRR | 0x000 | no | V T R I B |
| L32_SINT | R32I | 197 | RRR1 | 0xA00 | no | V T R I B |
| I32_UINT | R32UI | 133 | RRRR | 0x000 | no | V T R I B |
| L32_UINT | R32UI | 133 | RRR1 | 0xA00 | no | V T R I B |
| B8G8R8_UINT | RGB8UI | 147 | BGR1 | 0xA0A | no | V |
| B8G8R8_SINT | RGB8I | 211 | BGR1 | 0xA0A | no | V |
| B8G8R8A8_UINT | RGBA8UI | 155 | BGRA | 0x60A | no | V T R I B |
| B8G8R8A8_SINT | RGBA8I | 219 | BGRA | 0x60A | no | V T R I B |
| A8R8G8B8_UINT | RGBA8UI | 155 | GBAR | 0x0D1 | no | V T R I B |
| A8B8G8R8_UINT | RGBA8UI | 155 | ABGR | 0x053 | no | V T R I B |
| R8_UINT | R8UI | 131 | R001 | 0xB20 | no | V T R I B |
| R16_UINT | R16UI | 132 | R001 | 0xB20 | no | V T R I B |
| R32_UINT | R32UI | 133 | R001 | 0xB20 | no | V T R I B |
| R8G8_UINT | RG8UI | 139 | RG01 | 0xB08 | no | V T R I B |
| R16G16_UINT | RG16UI | 140 | RG01 | 0xB08 | no | V T R I B |
| R32G32_UINT | RG32UI | 141 | RG01 | 0xB08 | no | V T R I B |
| R8G8B8_UINT | RGB8UI | 147 | RGB1 | 0xA88 | no | V |
| R32G32B32_UINT | RGB32UI | 149 | RGB1 | 0xA88 | no | V T R I B |
| R8G8B8A8_UINT | RGBA8UI | 155 | RGBA | 0x688 | no | V T R I B |
| R16G16B16A16_UINT | RGBA16UI | 156 | RGBA | 0x688 | no | V T R I B |
| R32G32B32A32_UINT | RGBA32UI | 157 | RGBA | 0x688 | no | V T R I B |
| R32_FLOAT | R32F | 167 | R001 | 0xB20 | no | V T R I B |
| R32G32_FLOAT | RG32F | 175 | RG01 | 0xB08 | no | V T R I B |
| R32G32B32_FLOAT | RGB32F | 183 | RGB1 | 0xA88 | no | V T R I B |
| R32G32B32A32_FLOAT | RGBA32F | 191 | RGBA | 0x688 | no | V T R I B |
| R8_UNORM | R8_UNORM | 163 | R001 | 0xB20 | no | V T R I B |
| R16_UNORM | R16_UNORM | 164 | R001 | 0xB20 | no | V T R I B |
| X6R10_UNORM | R16_UNORM | 164 | R001 | 0xB20 | no | V T R I B |
| R8G8_UNORM | RG8_UNORM | 171 | RG01 | 0xB08 | no | V T R I B |
| R16G16_UNORM | RG16_UNORM | 172 | RG01 | 0xB08 | no | V T R I B |
| X6R10X6G10_UNORM | RG16_UNORM | 172 | RG01 | 0xB08 | no | V T R I B |
| R8G8B8_UNORM | RGB8_UNORM | 179 | RGB1 | 0xA88 | no | V T R I B |
| B8G8R8_UNORM | RGB8_UNORM | 179 | BGR1 | 0xA0A | no | V T R I B |
| R32_UNORM | R32_UNORM | 165 | R001 | 0xB20 | no | V T R I B |
| R32G32_UNORM | RG32_UNORM | 173 | RG01 | 0xB08 | no | V T R I B |
| R32G32B32_UNORM | RGB32_UNORM | 181 | RGB1 | 0xA88 | no | V T I B |
| R32G32B32A32_UNORM | RGBA32_UNORM | 189 | RGBA | 0x688 | no | V T R I B |
| R32_SNORM | R32_SNORM | 101 | R001 | 0xB20 | no | V T I B |
| R32G32_SNORM | RG32_SNORM | 109 | RG01 | 0xB08 | no | V T I B |
| R32G32B32_SNORM | RGB32_SNORM | 117 | RGB1 | 0xA88 | no | V T I B |
| R32G32B32A32_SNORM | RGBA32_SNORM | 125 | RGBA | 0x688 | no | V T I B |
| R16G16B16_UNORM | RGB16_UNORM | 180 | RGB1 | 0xA88 | no | V |
| R16G16B16_SINT | RGB16I | 212 | RGB1 | 0xA88 | no | V |
| R16G16B16_FLOAT | RGB16F | 215 | RGB1 | 0xA88 | no | V |
| R16G16B16_USCALED | RGB16UI | 148 | RGB1 | 0xA88 | no | V |
| R16G16B16_SSCALED | RGB16I | 212 | RGB1 | 0xA88 | no | V |
| R16G16B16_SNORM | RGB16_SNORM | 116 | RGB1 | 0xA88 | no | V |
| R16G16B16_UINT | RGB16UI | 148 | RGB1 | 0xA88 | no | V |
| R4G4B4A4_UNORM | RGBA4_UNORM | 186 | RGBA | 0x688 | no | V T R |
| B4G4R4A4_UNORM | RGBA4_UNORM | 186 | BGRA | 0x60A | no | V T R |
| A4R4G4B4_UNORM | RGBA4_UNORM | 186 | ARGB | 0x443 | no | V T R |
| A4B4G4R4_UNORM | RGBA4_UNORM | 186 | ABGR | 0x053 | no | V T R |
| R16G16B16A16_UNORM | RGBA16_UNORM | 188 | RGBA | 0x688 | no | V T R I B |
| B8G8R8A8_UNORM | RGBA8_UNORM | 187 | BGRA | 0x60A | no | V T R I B |
| B8G8R8X8_UNORM | RGBA8_UNORM | 187 | BGR1 | 0xA0A | no | V T R I B |
| A8R8G8B8_UNORM | RGBA8_UNORM | 187 | GBAR | 0x0D1 | no | V T R I B |
| X8R8G8B8_UNORM | RGBA8_UNORM | 187 | GBA1 | 0xAD1 | no | V T R I B |
| A8B8G8R8_UNORM | RGBA8_UNORM | 187 | ABGR | 0x053 | no | V T R I B |
| X8B8G8R8_UNORM | RGBA8_UNORM | 187 | ABG1 | 0xA53 | no | V T R I B |
| R8G8B8X8_UNORM | RGBA8_UNORM | 187 | RGB1 | 0xA88 | no | V T R I B |
| R8G8B8A8_UNORM | RGBA8_UNORM | 187 | RGBA | 0x688 | no | V T R I B |
| R8G8B8X8_SNORM | RGBA8_SNORM | 123 | RGB1 | 0xA88 | no | V T I B |
| R8G8B8X8_SRGB | RGBA8_UNORM | 187 | RGB1 | 0xA88 | yes | V T R I B |
| R8G8B8X8_UINT | RGBA8UI | 155 | RGB1 | 0xA88 | no | V T R I B |
| R8G8B8X8_SINT | RGBA8I | 219 | RGB1 | 0xA88 | no | V T R I B |
| L8_UNORM | R8_UNORM | 163 | RRR1 | 0xA00 | no | V T R I B |
| I8_UNORM | R8_UNORM | 163 | RRRR | 0x000 | no | V T R I B |
| L16_UNORM | R16_UNORM | 164 | RRR1 | 0xA00 | no | V T I B |
| I16_UNORM | R16_UNORM | 164 | RRRR | 0x000 | no | V T I B |
| L8_SNORM | R8_SNORM | 99 | RRR1 | 0xA00 | no | V T I B |
| I8_SNORM | R8_SNORM | 99 | RRRR | 0x000 | no | V T I B |
| L16_SNORM | R16_SNORM | 100 | RRR1 | 0xA00 | no | V T I B |
| I16_SNORM | R16_SNORM | 100 | RRRR | 0x000 | no | V T I B |
| L16_FLOAT | R16F | 199 | RRR1 | 0xA00 | no | V T R I B |
| I16_FLOAT | R16F | 199 | RRRR | 0x000 | no | V T R I B |
| L8_SRGB | R8_UNORM | 163 | RRR1 | 0xA00 | yes | V T R I B |
| R8_SRGB | R8_UNORM | 163 | R001 | 0xB20 | yes | V T R I B |
| R8G8_SRGB | RG8_UNORM | 171 | RG01 | 0xB08 | yes | V T R I B |
| R8G8B8_SRGB | RGB8_UNORM | 179 | RGB1 | 0xA88 | yes | V T R I B |
| B8G8R8_SRGB | RGB8_UNORM | 179 | BGR1 | 0xA0A | yes | V T R I B |
| R8G8B8A8_SRGB | RGBA8_UNORM | 187 | RGBA | 0x688 | yes | V T R I B |
| A8B8G8R8_SRGB | RGBA8_UNORM | 187 | ABGR | 0x053 | yes | V T R I B |
| X8B8G8R8_SRGB | RGBA8_UNORM | 187 | ABG1 | 0xA53 | yes | V T R I B |
| B8G8R8A8_SRGB | RGBA8_UNORM | 187 | BGRA | 0x60A | yes | V T R I B |
| B8G8R8X8_SRGB | RGBA8_UNORM | 187 | BGR1 | 0xA0A | yes | V T R I B |
| A8R8G8B8_SRGB | RGBA8_UNORM | 187 | GBAR | 0x0D1 | yes | V T R I B |
| X8R8G8B8_SRGB | RGBA8_UNORM | 187 | GBA1 | 0xAD1 | yes | V T R I B |
| R8_SINT | R8I | 195 | R001 | 0xB20 | no | V T R I B |
| R16_SINT | R16I | 196 | R001 | 0xB20 | no | V T R I B |
| R32_SINT | R32I | 197 | R001 | 0xB20 | no | V T R I B |
| R16_FLOAT | R16F | 199 | R001 | 0xB20 | no | V T R I B |
| R8G8_SINT | RG8I | 203 | RG01 | 0xB08 | no | V T R I B |
| R16G16_SINT | RG16I | 204 | RG01 | 0xB08 | no | V T R I B |
| R32G32_SINT | RG32I | 205 | RG01 | 0xB08 | no | V T R I B |
| R16G16_FLOAT | RG16F | 207 | RG01 | 0xB08 | no | V T R I B |
| R8G8B8_SINT | RGB8I | 211 | RGB1 | 0xA88 | no | V |
| R32G32B32_SINT | RGB32I | 213 | RGB1 | 0xA88 | no | V T R I B |
| R8G8B8A8_SINT | RGBA8I | 219 | RGBA | 0x688 | no | V T R I B |
| R16G16B16A16_SINT | RGBA16I | 220 | RGBA | 0x688 | no | V T R I B |
| R32G32B32A32_SINT | RGBA32I | 221 | RGBA | 0x688 | no | V T R I B |
| R16G16B16A16_FLOAT | RGBA16F | 223 | RGBA | 0x688 | no | V T R I B |
| R16G16B16X16_UNORM | RGBA16_UNORM | 188 | RGB1 | 0xA88 | no | V T R I B |
| R16G16B16X16_SNORM | RGBA16_SNORM | 124 | RGB1 | 0xA88 | no | V T I B |
| R16G16B16X16_FLOAT | RGBA16F | 223 | RGB1 | 0xA88 | no | V T R I B |
| R16G16B16X16_UINT | RGBA16UI | 156 | RGB1 | 0xA88 | no | V T R I B |
| R16G16B16X16_SINT | RGBA16I | 220 | RGB1 | 0xA88 | no | V T R I B |
| R32G32B32X32_FLOAT | RGBA32F | 191 | RGB1 | 0xA88 | no | V T R I B |
| R32G32B32X32_UINT | RGBA32UI | 157 | RGB1 | 0xA88 | no | V T R I B |
| R32G32B32X32_SINT | RGBA32I | 221 | RGB1 | 0xA88 | no | V T R I B |
| Z16_UNORM | R16_UNORM | 164 | RRRR | 0x000 | no | T Z |
| Z24_UNORM_S8_UINT | Z24X8_UNORM | 77 | RRRR | 0x000 | no | T Z |
| Z24X8_UNORM | Z24X8_UNORM | 77 | RRRR | 0x000 | no | T Z |
| Z32_FLOAT | R32F | 167 | RRRR | 0x000 | no | T Z |
| Z32_FLOAT_S8X24_UINT | RG32F | 175 | RRRR | 0x000 | no | T Z |
| X32_S8X24_UINT | X32_S8X24 | 79 | GGGG | 0x249 | no | T Z |
| X24S8_UINT | RGBA8UI | 155 | AAAA | 0x6DB | no | T Z |
| S8_UINT | R8UI | 131 | RRRR | 0x000 | no | T Z |
| A8_UNORM | R8_UNORM | 163 | 000R | 0x124 | no | V T R |
| L8A8_UNORM | RG8_UNORM | 171 | RRRG | 0x200 | no | V T R I B |
| L8A8_SRGB | RG8_UNORM | 171 | RRRG | 0x200 | yes | V T R I B |
| A8_SNORM | R8_SNORM | 99 | 000R | 0x124 | no | V T I B |
| A8_SINT | R8I | 195 | 000R | 0x124 | no | V T R I B |
| A8_UINT | R8UI | 131 | 000R | 0x124 | no | V T R I B |
| A16_SINT | R16I | 196 | 000R | 0x124 | no | V T R I B |
| A16_UINT | R16UI | 132 | 000R | 0x124 | no | V T R I B |
| A32_SINT | R32I | 197 | 000R | 0x124 | no | V T R I B |
| A32_UINT | R32UI | 133 | 000R | 0x124 | no | V T R I B |
| A16_UNORM | R16_UNORM | 164 | 000R | 0x124 | no | V T I B |
| A16_SNORM | R16_SNORM | 100 | 000R | 0x124 | no | V T I B |
| A16_FLOAT | R16F | 199 | 000R | 0x124 | no | V T R I B |
| ETC1_RGB8 | ETC2_RGB8 | 1 | RGB1 | 0xA88 | no | T, compressed |
| ETC2_RGB8 | ETC2_RGB8 | 1 | RGB1 | 0xA88 | no | T, compressed |
| ETC2_SRGB8 | ETC2_RGB8 | 1 | RGB1 | 0xA88 | yes | T, compressed |
| ETC2_R11_UNORM | ETC2_R11_UNORM | 2 | R001 | 0xB20 | no | T, compressed |
| ETC2_RGBA8 | ETC2_RGBA8 | 3 | RGBA | 0x688 | no | T, compressed |
| ETC2_SRGBA8 | ETC2_RGBA8 | 3 | RGBA | 0x688 | yes | T, compressed |
| ETC2_RG11_UNORM | ETC2_RG11_UNORM | 4 | RG01 | 0xB08 | no | T, compressed |
| ETC2_R11_SNORM | ETC2_R11_SNORM | 17 | R001 | 0xB20 | no | T, compressed |
| ETC2_RG11_SNORM | ETC2_RG11_SNORM | 18 | RG01 | 0xB08 | no | T, compressed |
| ETC2_RGB8A1 | ETC2_RGB8A1 | 19 | RGBA | 0x688 | no | T, compressed |
| ETC2_SRGB8A1 | ETC2_RGB8A1 | 19 | RGBA | 0x688 | yes | T, compressed |
| DXT1_RGB | BC1_UNORM | 7 | RGB1 | 0xA88 | no | T, compressed |
| DXT1_RGBA | BC1_UNORM | 7 | RGBA | 0x688 | no | T, compressed |
| DXT1_SRGB | BC1_UNORM | 7 | RGB1 | 0xA88 | yes | T, compressed |
| DXT1_SRGBA | BC1_UNORM | 7 | RGBA | 0x688 | yes | T, compressed |
| DXT3_RGBA | BC2_UNORM | 8 | RGBA | 0x688 | no | T, compressed |
| DXT3_SRGBA | BC2_UNORM | 8 | RGBA | 0x688 | yes | T, compressed |
| DXT5_RGBA | BC3_UNORM | 9 | RGBA | 0x688 | no | T, compressed |
| DXT5_SRGBA | BC3_UNORM | 9 | RGBA | 0x688 | yes | T, compressed |
| RGTC1_UNORM | BC4_UNORM | 10 | R001 | 0xB20 | no | T, compressed |
| RGTC1_SNORM | BC4_SNORM | 11 | R001 | 0xB20 | no | T, compressed |
| RGTC2_UNORM | BC5_UNORM | 12 | RG01 | 0xB08 | no | T, compressed |
| RGTC2_SNORM | BC5_SNORM | 13 | RG01 | 0xB08 | no | T, compressed |
| BPTC_RGB_FLOAT | BC6H_SF16 | 15 | RGB1 | 0xA88 | no | T, compressed |
| BPTC_RGB_UFLOAT | BC6H_UF16 | 14 | RGB1 | 0xA88 | no | T, compressed |
| BPTC_RGBA_UNORM | BC7_UNORM | 16 | RGBA | 0x688 | no | T, compressed |
| BPTC_SRGBA | BC7_UNORM | 16 | RGBA | 0x688 | yes | T, compressed |
| ASTC_4x4 | ASTC_2D_LDR | 22 (v5 only) | RGBA | 0x688 | no | T, compressed |
| ASTC_5x4 | ASTC_2D_LDR | 22 (v5 only) | RGBA | 0x688 | no | T, compressed |
| ASTC_5x5 | ASTC_2D_LDR | 22 (v5 only) | RGBA | 0x688 | no | T, compressed |
| ASTC_6x5 | ASTC_2D_LDR | 22 (v5 only) | RGBA | 0x688 | no | T, compressed |
| ASTC_6x6 | ASTC_2D_LDR | 22 (v5 only) | RGBA | 0x688 | no | T, compressed |
| ASTC_8x5 | ASTC_2D_LDR | 22 (v5 only) | RGBA | 0x688 | no | T, compressed |
| ASTC_8x6 | ASTC_2D_LDR | 22 (v5 only) | RGBA | 0x688 | no | T, compressed |
| ASTC_8x8 | ASTC_2D_LDR | 22 (v5 only) | RGBA | 0x688 | no | T, compressed |
| ASTC_10x5 | ASTC_2D_LDR | 22 (v5 only) | RGBA | 0x688 | no | T, compressed |
| ASTC_10x6 | ASTC_2D_LDR | 22 (v5 only) | RGBA | 0x688 | no | T, compressed |
| ASTC_10x8 | ASTC_2D_LDR | 22 (v5 only) | RGBA | 0x688 | no | T, compressed |
| ASTC_10x10 | ASTC_2D_LDR | 22 (v5 only) | RGBA | 0x688 | no | T, compressed |
| ASTC_12x10 | ASTC_2D_LDR | 22 (v5 only) | RGBA | 0x688 | no | T, compressed |
| ASTC_12x12 | ASTC_2D_LDR | 22 (v5 only) | RGBA | 0x688 | no | T, compressed |
| ASTC_3x3x3 | ASTC_3D_LDR | 20 (v5 only) | RGBA | 0x688 | no | T, compressed |
| ASTC_4x3x3 | ASTC_3D_LDR | 20 (v5 only) | RGBA | 0x688 | no | T, compressed |
| ASTC_4x4x3 | ASTC_3D_LDR | 20 (v5 only) | RGBA | 0x688 | no | T, compressed |
| ASTC_4x4x4 | ASTC_3D_LDR | 20 (v5 only) | RGBA | 0x688 | no | T, compressed |
| ASTC_5x4x4 | ASTC_3D_LDR | 20 (v5 only) | RGBA | 0x688 | no | T, compressed |
| ASTC_5x5x4 | ASTC_3D_LDR | 20 (v5 only) | RGBA | 0x688 | no | T, compressed |
| ASTC_5x5x5 | ASTC_3D_LDR | 20 (v5 only) | RGBA | 0x688 | no | T, compressed |
| ASTC_6x5x5 | ASTC_3D_LDR | 20 (v5 only) | RGBA | 0x688 | no | T, compressed |
| ASTC_6x6x5 | ASTC_3D_LDR | 20 (v5 only) | RGBA | 0x688 | no | T, compressed |
| ASTC_6x6x6 | ASTC_3D_LDR | 20 (v5 only) | RGBA | 0x688 | no | T, compressed |
| ASTC_4x4_SRGB | ASTC_2D_LDR | 22 (v5 only) | RGBA | 0x688 | yes | T, compressed |
| ASTC_5x4_SRGB | ASTC_2D_LDR | 22 (v5 only) | RGBA | 0x688 | yes | T, compressed |
| ASTC_5x5_SRGB | ASTC_2D_LDR | 22 (v5 only) | RGBA | 0x688 | yes | T, compressed |
| ASTC_6x5_SRGB | ASTC_2D_LDR | 22 (v5 only) | RGBA | 0x688 | yes | T, compressed |
| ASTC_6x6_SRGB | ASTC_2D_LDR | 22 (v5 only) | RGBA | 0x688 | yes | T, compressed |
| ASTC_8x5_SRGB | ASTC_2D_LDR | 22 (v5 only) | RGBA | 0x688 | yes | T, compressed |
| ASTC_8x6_SRGB | ASTC_2D_LDR | 22 (v5 only) | RGBA | 0x688 | yes | T, compressed |
| ASTC_8x8_SRGB | ASTC_2D_LDR | 22 (v5 only) | RGBA | 0x688 | yes | T, compressed |
| ASTC_10x5_SRGB | ASTC_2D_LDR | 22 (v5 only) | RGBA | 0x688 | yes | T, compressed |
| ASTC_10x6_SRGB | ASTC_2D_LDR | 22 (v5 only) | RGBA | 0x688 | yes | T, compressed |
| ASTC_10x8_SRGB | ASTC_2D_LDR | 22 (v5 only) | RGBA | 0x688 | yes | T, compressed |
| ASTC_10x10_SRGB | ASTC_2D_LDR | 22 (v5 only) | RGBA | 0x688 | yes | T, compressed |
| ASTC_12x10_SRGB | ASTC_2D_LDR | 22 (v5 only) | RGBA | 0x688 | yes | T, compressed |
| ASTC_12x12_SRGB | ASTC_2D_LDR | 22 (v5 only) | RGBA | 0x688 | yes | T, compressed |
| ASTC_3x3x3_SRGB | ASTC_3D_LDR | 20 (v5 only) | RGBA | 0x688 | yes | T, compressed |
| ASTC_4x3x3_SRGB | ASTC_3D_LDR | 20 (v5 only) | RGBA | 0x688 | yes | T, compressed |
| ASTC_4x4x3_SRGB | ASTC_3D_LDR | 20 (v5 only) | RGBA | 0x688 | yes | T, compressed |
| ASTC_4x4x4_SRGB | ASTC_3D_LDR | 20 (v5 only) | RGBA | 0x688 | yes | T, compressed |
| ASTC_5x4x4_SRGB | ASTC_3D_LDR | 20 (v5 only) | RGBA | 0x688 | yes | T, compressed |
| ASTC_5x5x4_SRGB | ASTC_3D_LDR | 20 (v5 only) | RGBA | 0x688 | yes | T, compressed |
| ASTC_5x5x5_SRGB | ASTC_3D_LDR | 20 (v5 only) | RGBA | 0x688 | yes | T, compressed |
| ASTC_6x5x5_SRGB | ASTC_3D_LDR | 20 (v5 only) | RGBA | 0x688 | yes | T, compressed |
| ASTC_6x6x5_SRGB | ASTC_3D_LDR | 20 (v5 only) | RGBA | 0x688 | yes | T, compressed |
| ASTC_6x6x6_SRGB | ASTC_3D_LDR | 20 (v5 only) | RGBA | 0x688 | yes | T, compressed |
| ASTC_4x4_FLOAT | ASTC_2D_HDR | 23 (v5 only) | RGBA | 0x688 | no | T, compressed |
| ASTC_5x4_FLOAT | ASTC_2D_HDR | 23 (v5 only) | RGBA | 0x688 | no | T, compressed |
| ASTC_5x5_FLOAT | ASTC_2D_HDR | 23 (v5 only) | RGBA | 0x688 | no | T, compressed |
| ASTC_6x5_FLOAT | ASTC_2D_HDR | 23 (v5 only) | RGBA | 0x688 | no | T, compressed |
| ASTC_6x6_FLOAT | ASTC_2D_HDR | 23 (v5 only) | RGBA | 0x688 | no | T, compressed |
| ASTC_8x5_FLOAT | ASTC_2D_HDR | 23 (v5 only) | RGBA | 0x688 | no | T, compressed |
| ASTC_8x6_FLOAT | ASTC_2D_HDR | 23 (v5 only) | RGBA | 0x688 | no | T, compressed |
| ASTC_8x8_FLOAT | ASTC_2D_HDR | 23 (v5 only) | RGBA | 0x688 | no | T, compressed |
| ASTC_10x5_FLOAT | ASTC_2D_HDR | 23 (v5 only) | RGBA | 0x688 | no | T, compressed |
| ASTC_10x6_FLOAT | ASTC_2D_HDR | 23 (v5 only) | RGBA | 0x688 | no | T, compressed |
| ASTC_10x8_FLOAT | ASTC_2D_HDR | 23 (v5 only) | RGBA | 0x688 | no | T, compressed |
| ASTC_10x10_FLOAT | ASTC_2D_HDR | 23 (v5 only) | RGBA | 0x688 | no | T, compressed |
| ASTC_12x10_FLOAT | ASTC_2D_HDR | 23 (v5 only) | RGBA | 0x688 | no | T, compressed |
| ASTC_12x12_FLOAT | ASTC_2D_HDR | 23 (v5 only) | RGBA | 0x688 | no | T, compressed |

## Blendable (fixed-function) render target formats

A render target in one of these formats can use the fixed-function blender. The tile buffer holds the pixel in
the "internal" format (Color Buffer Internal Format enum) and the tile writeback converts it to the "writeback"
memory format (Color Format enum). sRGB variants use the same pair and set the sRGB bit of the render target.
Any other colour format is rendered through a blend shader with internal format RAW and a RAWn writeback format
(see the main document). I8_UNORM is blendable on Midgard only.

| API format | Internal format | Value | Writeback format (v5) | Value (v5) | Value (v4) |
|---|---|---|---|---|---|
| L8_UNORM | R8G8B8A8 | 1 | R8 | 16 | 16 |
| L8_SRGB | R8G8B8A8 | 1 | R8 | 16 | 16 |
| L8A8_UNORM | R8G8B8A8 | 1 | R8G8 | 17 | 17 |
| L8A8_SRGB | R8G8B8A8 | 1 | R8G8 | 17 | 17 |
| R8_UNORM | R8G8B8A8 | 1 | R8 | 16 | 16 |
| R8_SRGB | R8G8B8A8 | 1 | R8 | 16 | 16 |
| R8G8_UNORM | R8G8B8A8 | 1 | R8G8 | 17 | 17 |
| R8G8_SRGB | R8G8B8A8 | 1 | R8G8 | 17 | 17 |
| R8G8B8_UNORM | R8G8B8A8 | 1 | R8G8B8 | 18 | 18 |
| R8G8B8_SRGB | R8G8B8A8 | 1 | R8G8B8 | 18 | 18 |
| B8G8R8_UNORM | R8G8B8A8 | 1 | R8G8B8 | 18 | 18 |
| B8G8R8_SRGB | R8G8B8A8 | 1 | R8G8B8 | 18 | 18 |
| B8G8R8A8_UNORM | R8G8B8A8 | 1 | R8G8B8A8 | 19 | 19 |
| B8G8R8A8_SRGB | R8G8B8A8 | 1 | R8G8B8A8 | 19 | 19 |
| B8G8R8X8_UNORM | R8G8B8A8 | 1 | R8G8B8A8 | 19 | 19 |
| B8G8R8X8_SRGB | R8G8B8A8 | 1 | R8G8B8A8 | 19 | 19 |
| A8R8G8B8_UNORM | R8G8B8A8 | 1 | R8G8B8A8 | 19 | 19 |
| A8R8G8B8_SRGB | R8G8B8A8 | 1 | R8G8B8A8 | 19 | 19 |
| X8R8G8B8_UNORM | R8G8B8A8 | 1 | R8G8B8A8 | 19 | 19 |
| X8R8G8B8_SRGB | R8G8B8A8 | 1 | R8G8B8A8 | 19 | 19 |
| A8B8G8R8_UNORM | R8G8B8A8 | 1 | R8G8B8A8 | 19 | 19 |
| A8B8G8R8_SRGB | R8G8B8A8 | 1 | R8G8B8A8 | 19 | 19 |
| X8B8G8R8_UNORM | R8G8B8A8 | 1 | R8G8B8A8 | 19 | 19 |
| X8B8G8R8_SRGB | R8G8B8A8 | 1 | R8G8B8A8 | 19 | 19 |
| R8G8B8X8_UNORM | R8G8B8A8 | 1 | R8G8B8A8 | 19 | 19 |
| R8G8B8X8_SRGB | R8G8B8A8 | 1 | R8G8B8A8 | 19 | 19 |
| R8G8B8A8_UNORM | R8G8B8A8 | 1 | R8G8B8A8 | 19 | 19 |
| R8G8B8A8_SRGB | R8G8B8A8 | 1 | R8G8B8A8 | 19 | 19 |
| A8_UNORM | R8G8B8A8 | 1 | R8 | 16 | 16 |
| I8_UNORM | R8G8B8A8 | 1 | R8 | 16 | 16 |
| R5G6B5_UNORM | R5G6B5A0 | 5 | R5G6B5 | 21 | 21 |
| B5G6R5_UNORM | R5G6B5A0 | 5 | R5G6B5 | 21 | 21 |
| R4G4B4A4_UNORM | R4G4B4A4 | 4 | R4G4B4A4 | 20 | 20 |
| B4G4R4A4_UNORM | R4G4B4A4 | 4 | R4G4B4A4 | 20 | 20 |
| A4R4G4B4_UNORM | R4G4B4A4 | 4 | R4G4B4A4 | 20 | 20 |
| A4B4G4R4_UNORM | R4G4B4A4 | 4 | R4G4B4A4 | 20 | 20 |
| R10G10B10A2_UNORM | R10G10B10A2 | 2 | R10G10B10A2 | 24 | 24 |
| B10G10R10A2_UNORM | R10G10B10A2 | 2 | R10G10B10A2 | 24 | 24 |
| R10G10B10X2_UNORM | R10G10B10A2 | 2 | R10G10B10A2 | 24 | 24 |
| B10G10R10X2_UNORM | R10G10B10A2 | 2 | R10G10B10A2 | 24 | 24 |
| B5G5R5A1_UNORM | R5G5B5A1 | 6 | R5G5B5A1 | 28 | 28 |
| R5G5B5A1_UNORM | R5G5B5A1 | 6 | R5G5B5A1 | 28 | 28 |
| B5G5R5X1_UNORM | R5G5B5A1 | 6 | R5G5B5A1 | 28 | 28 |
