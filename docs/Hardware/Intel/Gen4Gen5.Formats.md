# Intel Gen4, Gen4.5, Gen5: surface format support

Generated table for [Gen4Gen5.md](Gen4Gen5.md), section 11. It was produced by a script from the format capability table in Mesa
(`src/intel/isl/isl_format.c`) and the format code list (`src/intel/isl/isl.h`), filtered to formats usable on Gen4, Gen4.5 or Gen5.

The code is the value written to the Surface Format field of `RENDER_SURFACE_STATE` and to the Source Element Format field of
`VERTEX_ELEMENT_STATE`. Each capability column gives the first generation that has the capability: `4` means every chip of this
document (965 and later), `4.5` means G45/GM45 and Ironlake, `5` means Ironlake only, `-` means none of them. A format missing from the
table has no capability on these chips.

| Column | Meaning |
|---|---|
| Sample | The sampler can read the format |
| Filter | The sampler can filter it (linear, anisotropic); without this only nearest sampling works |
| Shadow | The sampler can do the shadow comparison on it |
| RT | It can be a render target |
| Blend | It can be a render target with blending enabled |
| VB | It can be a vertex element source format |

Depth buffers do not use these codes: see the depth format list in the main document.

| Code | Format | Sample | Filter | Shadow | RT | Blend | VB |
|---|---|---|---|---|---|---|---|
| 0x000 | R32G32B32A32_FLOAT | 4 | 5 | - | 4 | 4 | 4 |
| 0x001 | R32G32B32A32_SINT | 4 | - | - | 4 | - | 4 |
| 0x002 | R32G32B32A32_UINT | 4 | - | - | 4 | - | 4 |
| 0x003 | R32G32B32A32_UNORM | - | - | - | - | - | 4 |
| 0x004 | R32G32B32A32_SNORM | - | - | - | - | - | 4 |
| 0x005 | R64G64_FLOAT | - | - | - | - | - | 4 |
| 0x006 | R32G32B32X32_FLOAT | 4 | 5 | - | - | - | - |
| 0x007 | R32G32B32A32_SSCALED | - | - | - | - | - | 4 |
| 0x008 | R32G32B32A32_USCALED | - | - | - | - | - | 4 |
| 0x040 | R32G32B32_FLOAT | 4 | 5 | - | - | - | 4 |
| 0x041 | R32G32B32_SINT | 4 | - | - | - | - | 4 |
| 0x042 | R32G32B32_UINT | 4 | - | - | - | - | 4 |
| 0x043 | R32G32B32_UNORM | - | - | - | - | - | 4 |
| 0x044 | R32G32B32_SNORM | - | - | - | - | - | 4 |
| 0x045 | R32G32B32_SSCALED | - | - | - | - | - | 4 |
| 0x046 | R32G32B32_USCALED | - | - | - | - | - | 4 |
| 0x080 | R16G16B16A16_UNORM | 4 | 4 | - | 4 | 4.5 | 4 |
| 0x081 | R16G16B16A16_SNORM | 4 | 4 | - | 4 | - | 4 |
| 0x082 | R16G16B16A16_SINT | 4 | - | - | 4 | - | 4 |
| 0x083 | R16G16B16A16_UINT | 4 | - | - | 4 | - | 4 |
| 0x084 | R16G16B16A16_FLOAT | 4 | 4 | - | 4 | 4 | 4 |
| 0x085 | R32G32_FLOAT | 4 | 5 | - | 4 | 4 | 4 |
| 0x086 | R32G32_SINT | 4 | - | - | 4 | - | 4 |
| 0x087 | R32G32_UINT | 4 | - | - | 4 | - | 4 |
| 0x088 | R32_FLOAT_X8X24_TYPELESS | 4 | 5 | 4 | - | - | - |
| 0x089 | X32_TYPELESS_G8X24_UINT | 4 | - | - | - | - | - |
| 0x08A | L32A32_FLOAT | 4 | 5 | - | - | - | - |
| 0x08B | R32G32_UNORM | - | - | - | - | - | 4 |
| 0x08C | R32G32_SNORM | - | - | - | - | - | 4 |
| 0x08D | R64_FLOAT | - | - | - | - | - | 4 |
| 0x08E | R16G16B16X16_UNORM | 4 | 4 | - | - | - | - |
| 0x08F | R16G16B16X16_FLOAT | 4 | 4 | - | - | - | - |
| 0x090 | A32X32_FLOAT | 4 | 5 | - | - | - | - |
| 0x091 | L32X32_FLOAT | 4 | 5 | - | - | - | - |
| 0x092 | I32X32_FLOAT | 4 | 5 | - | - | - | - |
| 0x093 | R16G16B16A16_SSCALED | - | - | - | - | - | 4 |
| 0x094 | R16G16B16A16_USCALED | - | - | - | - | - | 4 |
| 0x095 | R32G32_SSCALED | - | - | - | - | - | 4 |
| 0x096 | R32G32_USCALED | - | - | - | - | - | 4 |
| 0x097 | R32G32_FLOAT_LD | 4 | - | - | 4 | 4 | 4 |
| 0x0C0 | B8G8R8A8_UNORM | 4 | 4 | - | 4 | 4 | 4 |
| 0x0C1 | B8G8R8A8_UNORM_SRGB | 4 | 4 | - | 4 | 4 | - |
| 0x0C2 | R10G10B10A2_UNORM | 4 | 4 | - | 4 | 4 | 4 |
| 0x0C3 | R10G10B10A2_UNORM_SRGB | 4 | 4 | - | - | - | - |
| 0x0C4 | R10G10B10A2_UINT | 4 | - | - | 4 | - | 4 |
| 0x0C5 | R10G10B10_SNORM_A2_UNORM | 4 | 4 | - | - | - | 4 |
| 0x0C7 | R8G8B8A8_UNORM | 4 | 4 | - | 4 | 4 | 4 |
| 0x0C8 | R8G8B8A8_UNORM_SRGB | 4 | 4 | - | 4 | 4 | - |
| 0x0C9 | R8G8B8A8_SNORM | 4 | 4 | - | 4 | - | 4 |
| 0x0CA | R8G8B8A8_SINT | 4 | - | - | 4 | - | 4 |
| 0x0CB | R8G8B8A8_UINT | 4 | - | - | 4 | - | 4 |
| 0x0CC | R16G16_UNORM | 4 | 4 | - | 4 | 4.5 | 4 |
| 0x0CD | R16G16_SNORM | 4 | 4 | - | 4 | - | 4 |
| 0x0CE | R16G16_SINT | 4 | - | - | 4 | - | 4 |
| 0x0CF | R16G16_UINT | 4 | - | - | 4 | - | 4 |
| 0x0D0 | R16G16_FLOAT | 4 | 4 | - | 4 | 4 | 4 |
| 0x0D1 | B10G10R10A2_UNORM | 4 | 4 | - | 4 | 4 | - |
| 0x0D2 | B10G10R10A2_UNORM_SRGB | 4 | 4 | - | 4 | 4 | - |
| 0x0D3 | R11G11B10_FLOAT | 4 | 4 | - | 4 | 4 | 4 |
| 0x0D6 | R32_SINT | 4 | - | - | 4 | - | 4 |
| 0x0D7 | R32_UINT | 4 | - | - | 4 | - | 4 |
| 0x0D8 | R32_FLOAT | 4 | 5 | 4 | 4 | 4 | 4 |
| 0x0D9 | R24_UNORM_X8_TYPELESS | 4 | 5 | 4 | - | - | - |
| 0x0DA | X24_TYPELESS_G8_UINT | 4 | - | - | - | - | - |
| 0x0DF | L16A16_UNORM | 4 | 4 | - | - | - | - |
| 0x0E0 | I24X8_UNORM | 4 | 5 | 4 | - | - | - |
| 0x0E1 | L24X8_UNORM | 4 | 5 | 4 | - | - | - |
| 0x0E2 | A24X8_UNORM | 4 | 5 | 4 | - | - | - |
| 0x0E3 | I32_FLOAT | 4 | 5 | 4 | - | - | - |
| 0x0E4 | L32_FLOAT | 4 | 5 | 4 | - | - | - |
| 0x0E5 | A32_FLOAT | 4 | 5 | 4 | - | - | - |
| 0x0E9 | B8G8R8X8_UNORM | 4 | 4 | - | - | - | - |
| 0x0EA | B8G8R8X8_UNORM_SRGB | 4 | 4 | - | - | - | - |
| 0x0EB | R8G8B8X8_UNORM | 4 | 4 | - | - | - | - |
| 0x0EC | R8G8B8X8_UNORM_SRGB | 4 | 4 | - | - | - | - |
| 0x0ED | R9G9B9E5_SHAREDEXP | 4 | 4 | - | - | - | - |
| 0x0EE | B10G10R10X2_UNORM | 4 | 4 | - | - | - | - |
| 0x0F0 | L16A16_FLOAT | 4 | 4 | - | - | - | - |
| 0x0F1 | R32_UNORM | - | - | - | - | - | 4 |
| 0x0F2 | R32_SNORM | - | - | - | - | - | 4 |
| 0x0F3 | R10G10B10X2_USCALED | - | - | - | - | - | 4 |
| 0x0F4 | R8G8B8A8_SSCALED | - | - | - | - | - | 4 |
| 0x0F5 | R8G8B8A8_USCALED | - | - | - | - | - | 4 |
| 0x0F6 | R16G16_SSCALED | - | - | - | - | - | 4 |
| 0x0F7 | R16G16_USCALED | - | - | - | - | - | 4 |
| 0x0F8 | R32_SSCALED | - | - | - | - | - | 4 |
| 0x0F9 | R32_USCALED | - | - | - | - | - | 4 |
| 0x100 | B5G6R5_UNORM | 4 | 4 | - | 4 | 4 | - |
| 0x101 | B5G6R5_UNORM_SRGB | 4 | 4 | - | 4 | 4 | - |
| 0x102 | B5G5R5A1_UNORM | 4 | 4 | - | 4 | 4 | - |
| 0x103 | B5G5R5A1_UNORM_SRGB | 4 | 4 | - | 4 | 4 | - |
| 0x104 | B4G4R4A4_UNORM | 4 | 4 | - | 4 | 4 | - |
| 0x105 | B4G4R4A4_UNORM_SRGB | 4 | 4 | - | 4 | 4 | - |
| 0x106 | R8G8_UNORM | 4 | 4 | - | 4 | 4 | 4 |
| 0x107 | R8G8_SNORM | 4 | 4 | - | 4 | - | 4 |
| 0x108 | R8G8_SINT | 4 | - | - | 4 | - | 4 |
| 0x109 | R8G8_UINT | 4 | - | - | 4 | - | 4 |
| 0x10A | R16_UNORM | 4 | 4 | 4 | 4 | 4.5 | 4 |
| 0x10B | R16_SNORM | 4 | 4 | - | 4 | - | 4 |
| 0x10C | R16_SINT | 4 | - | - | 4 | - | 4 |
| 0x10D | R16_UINT | 4 | - | - | 4 | - | 4 |
| 0x10E | R16_FLOAT | 4 | 4 | - | 4 | 4 | 4 |
| 0x10F | A8P8_UNORM_PALETTE0 | 5 | 5 | - | - | - | - |
| 0x110 | A8P8_UNORM_PALETTE1 | 5 | 5 | - | - | - | - |
| 0x111 | I16_UNORM | 4 | 4 | 4 | - | - | - |
| 0x112 | L16_UNORM | 4 | 4 | 4 | - | - | - |
| 0x113 | A16_UNORM | 4 | 4 | 4 | - | - | - |
| 0x114 | L8A8_UNORM | 4 | 4 | - | - | - | - |
| 0x115 | I16_FLOAT | 4 | 4 | 4 | - | - | - |
| 0x116 | L16_FLOAT | 4 | 4 | 4 | - | - | - |
| 0x117 | A16_FLOAT | 4 | 4 | 4 | - | - | - |
| 0x118 | L8A8_UNORM_SRGB | 4.5 | 4.5 | - | - | - | - |
| 0x119 | R5G5_SNORM_B6_UNORM | 4 | 4 | - | - | - | - |
| 0x11A | B5G5R5X1_UNORM | - | - | - | 4 | 4 | - |
| 0x11B | B5G5R5X1_UNORM_SRGB | - | - | - | 4 | 4 | - |
| 0x11C | R8G8_SSCALED | - | - | - | - | - | 4 |
| 0x11D | R8G8_USCALED | - | - | - | - | - | 4 |
| 0x11E | R16_SSCALED | - | - | - | - | - | 4 |
| 0x11F | R16_USCALED | - | - | - | - | - | 4 |
| 0x122 | P8A8_UNORM_PALETTE0 | 5 | 5 | - | - | - | - |
| 0x123 | P8A8_UNORM_PALETTE1 | 5 | 5 | - | - | - | - |
| 0x140 | R8_UNORM | 4 | 4 | - | 4 | 4 | 4 |
| 0x141 | R8_SNORM | 4 | 4 | - | 4 | - | 4 |
| 0x142 | R8_SINT | 4 | - | - | 4 | - | 4 |
| 0x143 | R8_UINT | 4 | - | - | 4 | - | 4 |
| 0x144 | A8_UNORM | 4 | 4 | - | 4 | 4 | - |
| 0x145 | I8_UNORM | 4 | 4 | - | - | - | - |
| 0x146 | L8_UNORM | 4 | 4 | - | - | - | - |
| 0x147 | P4A4_UNORM_PALETTE0 | 4 | 4 | - | - | - | - |
| 0x148 | A4P4_UNORM_PALETTE0 | 4 | 4 | - | - | - | - |
| 0x149 | R8_SSCALED | - | - | - | - | - | 4 |
| 0x14A | R8_USCALED | - | - | - | - | - | 4 |
| 0x14B | P8_UNORM_PALETTE0 | 4.5 | 4.5 | - | - | - | - |
| 0x14C | L8_UNORM_SRGB | 4.5 | 4.5 | - | - | - | - |
| 0x14D | P8_UNORM_PALETTE1 | 4.5 | 4.5 | - | - | - | - |
| 0x14E | P4A4_UNORM_PALETTE1 | 4.5 | 4.5 | - | - | - | - |
| 0x14F | A4P4_UNORM_PALETTE1 | 4.5 | 4.5 | - | - | - | - |
| 0x180 | DXT1_RGB_SRGB | 4.5 | 4.5 | - | - | - | - |
| 0x181 | R1_UNORM | 4 | 4 | - | - | - | - |
| 0x182 | YCRCB_NORMAL | 4 | 4 | - | 4 | - | - |
| 0x183 | YCRCB_SWAPUVY | 4 | 4 | - | 4 | - | - |
| 0x184 | P2_UNORM_PALETTE0 | 4.5 | 4.5 | - | - | - | - |
| 0x185 | P2_UNORM_PALETTE1 | 4.5 | 4.5 | - | - | - | - |
| 0x186 | BC1_UNORM | 4 | 4 | - | - | - | - |
| 0x187 | BC2_UNORM | 4 | 4 | - | - | - | - |
| 0x188 | BC3_UNORM | 4 | 4 | - | - | - | - |
| 0x189 | BC4_UNORM | 4 | 4 | - | - | - | - |
| 0x18A | BC5_UNORM | 4 | 4 | - | - | - | - |
| 0x18B | BC1_UNORM_SRGB | 4 | 4 | - | - | - | - |
| 0x18C | BC2_UNORM_SRGB | 4 | 4 | - | - | - | - |
| 0x18D | BC3_UNORM_SRGB | 4 | 4 | - | - | - | - |
| 0x18E | MONO8 | 4 | - | - | - | - | - |
| 0x18F | YCRCB_SWAPUV | 4 | 4 | - | 4 | - | - |
| 0x190 | YCRCB_SWAPY | 4 | 4 | - | 4 | - | - |
| 0x191 | DXT1_RGB | 4 | 4 | - | - | - | - |
| 0x192 | FXT1 | 4 | 4 | - | - | - | - |
| 0x193 | R8G8B8_UNORM | - | - | - | - | - | 4 |
| 0x194 | R8G8B8_SNORM | - | - | - | - | - | 4 |
| 0x195 | R8G8B8_SSCALED | - | - | - | - | - | 4 |
| 0x196 | R8G8B8_USCALED | - | - | - | - | - | 4 |
| 0x197 | R64G64B64A64_FLOAT | - | - | - | - | - | 4 |
| 0x198 | R64G64B64_FLOAT | - | - | - | - | - | 4 |
| 0x199 | BC4_SNORM | 4 | 4 | - | - | - | - |
| 0x19A | BC5_SNORM | 4 | 4 | - | - | - | - |
| 0x19B | R16G16B16_FLOAT | 5 | 5 | - | - | - | - |
| 0x19C | R16G16B16_UNORM | - | - | - | - | - | 4 |
| 0x19D | R16G16B16_SNORM | - | - | - | - | - | 4 |
| 0x19E | R16G16B16_SSCALED | - | - | - | - | - | 4 |
| 0x19F | R16G16B16_USCALED | - | - | - | - | - | 4 |
