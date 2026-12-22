# NVIDIA Turing and later: format table

Companion to [TuringAndLater.md](TuringAndLater.md). Generated from Mesa `src/nouveau/nil/nil_formats.csv` (the NVK format
table) with the numeric values looked up in `clc597.h`, `clc597tex.h` and `clcb97tex.h`.

Columns:

- Render target: `CT name=value` is the SET_COLOR_TARGET_FORMAT value, `ZT name=value` the SET_ZT_FORMAT value; `-` means
  the format cannot be rendered to.
- TIC components: the COMPONENTS field of the texture header, value for the version-1 header (TURING_A to ADA_A) / the
  version-2 header (HOPPER_A and later); `-` if that header has no such layout.
- Types (v1): per-channel data type fields R/G/B/A_DATA_TYPE of the version-1 header, in channel order; when fewer types
  than channels are listed, the first type applies to all. Values: S=1, N=2, I=3, U=4, F=7.
- Type (v2): the single DATA_TYPE field of the version-2 header.
- Swizzle: the X/Y/Z/W_SOURCE selection, one letter per output channel: R, G, B, A select that input channel
  (IN_R=2, IN_G=3, IN_B=4, IN_A=5), 0 is IN_ZERO=0, 1 is IN_ONE_FLOAT=7 if the first real channel is S, N or F and
  IN_ONE_INT=6 otherwise.
- Caps: C colour target, T texture, Z depth/stencil target, B texel buffer, A alpha blending, S storage image,
  D scanout.
- Min hw: `-` for formats valid on every chip of this family. `maxwella` and `maxwellb` mark formats introduced by
  MAXWELL_A or MAXWELL_B, which Turing and later all have. `tk1` marks the ETC2, EAC and ASTC formats: NVK exposes them
  only on Tegra SoCs (KEPLER_C and later), never on discrete GPUs (`nvk_has_astc` in `nvk_physical_device.c`: "ASTC only
  exists on Tegra TK1 and later"; NVK reports textureCompressionETC2 = false on every device). The texture header
  COMPONENTS lists of the discrete classes (`clc597tex.h` and later) still name the ETC2, EAC and ASTC encodings, so the
  header can express them; no source says whether a discrete GPU's texture units decode them, and a driver for discrete
  chips should not expose them (hardware test listed in [TuringAndLater.md](TuringAndLater.md) 19).

228 formats.

| Format | Render target | TIC components (v1 / v2) | Types (v1) | Type (v2) | Swizzle | Caps | Min hw |
|---|---|---|---|---|---|---|---|
| R1_UNORM | - | R1 (0x1f / 0x1f) | N=2 | N=0 | R001 | T | - |
| A4B4G4R4_UNORM | - | A4B4G4R4 (0x12 / 0x12) | N=2 N=2 N=2 N=2 | N=0 | ABGR | TB | - |
| A4R4G4B4_UNORM | - | A4B4G4R4 (0x12 / 0x12) | N=2 N=2 N=2 N=2 | N=0 | GBAR | TB | - |
| B4G4R4A4_UNORM | - | A4B4G4R4 (0x12 / 0x12) | N=2 N=2 N=2 N=2 | N=0 | BGRA | TB | - |
| B4G4R4X4_UNORM | - | A4B4G4R4 (0x12 / 0x12) | N=2 N=2 N=2 N=2 | N=0 | BGR1 | T | - |
| R4G4B4A4_UNORM | - | A4B4G4R4 (0x12 / 0x12) | N=2 N=2 N=2 N=2 | N=0 | RGBA | TB | - |
| R4G4B4X4_UNORM | - | A4B4G4R4 (0x12 / 0x12) | N=2 N=2 N=2 N=2 | N=0 | RGB1 | T | - |
| B5G6R5_UNORM | CT R5G6B5=0xe8 | B5G6R5 (0x15 / 0x15) | N=2 N=2 N=2 | N=0 | BGR1 | CTBAD | - |
| R5G6B5_UNORM | - | B5G6R5 (0x15 / 0x15) | N=2 N=2 N=2 | N=0 | RGB1 | TB | - |
| R5G5B5A1_UNORM | - | A1B5G5R5 (0x14 / 0x14) | N=2 N=2 N=2 N=2 | N=0 | RGBA | TB | - |
| B5G5R5A1_UNORM | CT A1R5G5B5=0xe9 | A1B5G5R5 (0x14 / 0x14) | N=2 N=2 N=2 N=2 | N=0 | BGRA | CTBAD | - |
| B5G5R5X1_UNORM | CT X1R5G5B5=0xf8 | A1B5G5R5 (0x14 / 0x14) | N=2 N=2 N=2 N=2 | N=0 | BGR1 | CTAD | - |
| A1B5G5R5_UNORM | - | A5B5G5R1 (0x13 / 0x13) | N=2 N=2 N=2 N=2 | N=0 | ABGR | TB | - |
| A1R5G5B5_UNORM | - | A5B5G5R1 (0x13 / 0x13) | N=2 N=2 N=2 N=2 | N=0 | GBAR | TB | - |
| R8_UNORM | CT R8=0xf3 | R8 (0x1d / 0x1d) | N=2 | N=0 | R001 | CTBSA | - |
| R8_SNORM | CT RN8=0xf4 | R8 (0x1d / 0x1d) | S=1 | S=1 | R001 | CTBSA | - |
| R8_SINT | CT RS8=0xf5 | R8 (0x1d / 0x1d) | I=3 | I=7 | R001 | CTBS | - |
| R8_UINT | CT RU8=0xf6 | R8 (0x1d / 0x1d) | U=4 | U=6 | R001 | CTBS | - |
| R8_SRGB | - | R8 (0x1d / 0x1d) | N=2 | N=0 | R001 | TB | - |
| R8G8_UNORM | CT G8R8=0xea | G8R8 (0x18 / 0x18) | N=2 N=2 | N=0 | RG01 | CTBSA | - |
| R8G8_SNORM | CT GN8RN8=0xeb | G8R8 (0x18 / 0x18) | S=1 S=1 | S=1 | RG01 | CTBSA | - |
| R8G8_SINT | CT GS8RS8=0xec | G8R8 (0x18 / 0x18) | I=3 I=3 | I=7 | RG01 | CTBS | - |
| R8G8_UINT | CT GU8RU8=0xed | G8R8 (0x18 / 0x18) | U=4 U=4 | U=6 | RG01 | CTBS | - |
| B8G8R8A8_UNORM | CT A8R8G8B8=0xcf | A8B8G8R8 (0x08 / 0x08) | N=2 N=2 N=2 N=2 | N=0 | BGRA | CTBASD | - |
| B8G8R8X8_UNORM | CT X8R8G8B8=0xe6 | A8B8G8R8 (0x08 / 0x08) | N=2 N=2 N=2 N=2 | N=0 | BGR1 | CTAD | - |
| B8G8R8A8_SRGB | CT A8RL8GL8BL8=0xd0 | A8B8G8R8 (0x08 / 0x08) | N=2 N=2 N=2 N=2 | N=0 | BGRA | CTBAD | - |
| B8G8R8X8_SRGB | CT X8RL8GL8BL8=0xe7 | A8B8G8R8 (0x08 / 0x08) | N=2 N=2 N=2 N=2 | N=0 | BGR1 | CTAD | - |
| R8G8B8A8_UNORM | CT A8B8G8R8=0xd5 | A8B8G8R8 (0x08 / 0x08) | N=2 N=2 N=2 N=2 | N=0 | RGBA | CTBSA | - |
| R8G8B8X8_UNORM | CT X8B8G8R8=0xf9 | A8B8G8R8 (0x08 / 0x08) | N=2 N=2 N=2 N=2 | N=0 | RGB1 | CTA | - |
| R8G8B8A8_SRGB | CT A8BL8GL8RL8=0xd6 | A8B8G8R8 (0x08 / 0x08) | N=2 N=2 N=2 N=2 | N=0 | RGBA | CTBA | - |
| R8G8B8X8_SRGB | CT X8BL8GL8RL8=0xfa | A8B8G8R8 (0x08 / 0x08) | N=2 N=2 N=2 N=2 | N=0 | RGB1 | CTA | - |
| B8G8R8A8_SNORM | CT AN8BN8GN8RN8=0xd7 | A8B8G8R8 (0x08 / 0x08) | S=1 S=1 S=1 S=1 | S=1 | BGRA | TB | - |
| B8G8R8A8_SINT | CT AS8BS8GS8RS8=0xd8 | A8B8G8R8 (0x08 / 0x08) | I=3 I=3 I=3 I=3 | I=7 | BGRA | TB | - |
| B8G8R8A8_UINT | CT AU8BU8GU8RU8=0xd9 | A8B8G8R8 (0x08 / 0x08) | U=4 U=4 U=4 U=4 | U=6 | BGRA | TB | - |
| R8G8B8A8_SNORM | CT AN8BN8GN8RN8=0xd7 | A8B8G8R8 (0x08 / 0x08) | S=1 S=1 S=1 S=1 | S=1 | RGBA | CTBSA | - |
| R8G8B8A8_SINT | CT AS8BS8GS8RS8=0xd8 | A8B8G8R8 (0x08 / 0x08) | I=3 I=3 I=3 I=3 | I=7 | RGBA | CTBS | - |
| R8G8B8A8_UINT | CT AU8BU8GU8RU8=0xd9 | A8B8G8R8 (0x08 / 0x08) | U=4 U=4 U=4 U=4 | U=6 | RGBA | CTBS | - |
| R8G8B8X8_SNORM | CT AN8BN8GN8RN8=0xd7 | A8B8G8R8 (0x08 / 0x08) | S=1 S=1 S=1 S=1 | S=1 | RGB1 | T | - |
| R8G8B8X8_SINT | CT AS8BS8GS8RS8=0xd8 | A8B8G8R8 (0x08 / 0x08) | I=3 I=3 I=3 I=3 | I=7 | RGB1 | CT | - |
| R8G8B8X8_UINT | CT AU8BU8GU8RU8=0xd9 | A8B8G8R8 (0x08 / 0x08) | U=4 U=4 U=4 U=4 | U=6 | RGB1 | CT | - |
| R9G9B9E5_FLOAT | - | E5B9G9R9_SHAREDEXP (0x20 / 0x20) | F=7 F=7 F=7 F=7 | F=2 | RGB1 | TB | - |
| R10G10B10A2_UNORM | CT A2B10G10R10=0xd1 | A2B10G10R10 (0x09 / 0x09) | N=2 N=2 N=2 N=2 | N=0 | RGBA | TCBASD | - |
| R10G10B10X2_UNORM | CT A2B10G10R10=0xd1 | A2B10G10R10 (0x09 / 0x09) | N=2 N=2 N=2 | N=0 | RGB1 | T | - |
| B10G10R10A2_UNORM | CT A2R10G10B10=0xdf | A2B10G10R10 (0x09 / 0x09) | N=2 N=2 N=2 N=2 | N=0 | BGRA | CTBA | - |
| B10G10R10X2_UNORM | CT A2R10G10B10=0xdf | A2B10G10R10 (0x09 / 0x09) | N=2 N=2 N=2 | N=0 | BGR1 | T | - |
| R10G10B10A2_UINT | CT AU2BU10GU10RU10=0xd2 | A2B10G10R10 (0x09 / 0x09) | U=4 U=4 U=4 U=4 | U=6 | RGBA | CTBS | - |
| B10G10R10A2_UINT | - | A2B10G10R10 (0x09 / 0x09) | U=4 U=4 U=4 U=4 | U=6 | BGRA | TB | - |
| R11G11B10_FLOAT | CT BF10GF11RF11=0xe0 | BF10GF11RF11 (0x21 / 0x21) | F=7 F=7 F=7 | F=2 | RGB1 | CTBSA | - |
| R16_FLOAT | CT RF16=0xf2 | R16 (0x1b / 0x1b) | F=7 | F=2 | R001 | CTBSA | - |
| R16_UNORM | CT R16=0xee | R16 (0x1b / 0x1b) | N=2 | N=0 | R001 | CTBSA | - |
| R16_SNORM | CT RN16=0xef | R16 (0x1b / 0x1b) | S=1 | S=1 | R001 | CTBSA | - |
| R16_SINT | CT RS16=0xf0 | R16 (0x1b / 0x1b) | I=3 | I=7 | R001 | CTBS | - |
| R16_UINT | CT RU16=0xf1 | R16 (0x1b / 0x1b) | U=4 | U=6 | R001 | CTBS | - |
| R16G16_FLOAT | CT RF16_GF16=0xde | R16_G16 (0x0c / 0x0c) | F=7 F=7 | F=2 | RG01 | CTBSA | - |
| R16G16_UNORM | CT R16_G16=0xda | R16_G16 (0x0c / 0x0c) | N=2 N=2 | N=0 | RG01 | CTBSA | - |
| R16G16_SNORM | CT RN16_GN16=0xdb | R16_G16 (0x0c / 0x0c) | S=1 S=1 | S=1 | RG01 | CTBSA | - |
| R16G16_SINT | CT RS16_GS16=0xdc | R16_G16 (0x0c / 0x0c) | I=3 I=3 | I=7 | RG01 | CTBS | - |
| R16G16_UINT | CT RU16_GU16=0xdd | R16_G16 (0x0c / 0x0c) | U=4 U=4 | U=6 | RG01 | CTBS | - |
| R16G16B16A16_FLOAT | CT RF16_GF16_BF16_AF16=0xca | R16_G16_B16_A16 (0x03 / 0x03) | F=7 F=7 F=7 F=7 | F=2 | RGBA | CTBSA | - |
| R16G16B16A16_UNORM | CT R16_G16_B16_A16=0xc6 | R16_G16_B16_A16 (0x03 / 0x03) | N=2 N=2 N=2 N=2 | N=0 | RGBA | CTBSA | - |
| R16G16B16A16_SNORM | CT RN16_GN16_BN16_AN16=0xc7 | R16_G16_B16_A16 (0x03 / 0x03) | S=1 S=1 S=1 S=1 | S=1 | RGBA | CTBSA | - |
| R16G16B16A16_SINT | CT RS16_GS16_BS16_AS16=0xc8 | R16_G16_B16_A16 (0x03 / 0x03) | I=3 I=3 I=3 I=3 | I=7 | RGBA | CTBS | - |
| R16G16B16A16_UINT | CT RU16_GU16_BU16_AU16=0xc9 | R16_G16_B16_A16 (0x03 / 0x03) | U=4 U=4 U=4 U=4 | U=6 | RGBA | CTBS | - |
| R16G16B16X16_FLOAT | CT RF16_GF16_BF16_X16=0xce | R16_G16_B16_A16 (0x03 / 0x03) | F=7 F=7 F=7 F=7 | F=2 | RGB1 | CTA | - |
| R16G16B16X16_UNORM | CT R16_G16_B16_A16=0xc6 | R16_G16_B16_A16 (0x03 / 0x03) | N=2 N=2 N=2 N=2 | N=0 | RGB1 | T | - |
| R16G16B16X16_SNORM | CT RN16_GN16_BN16_AN16=0xc7 | R16_G16_B16_A16 (0x03 / 0x03) | S=1 S=1 S=1 S=1 | S=1 | RGB1 | T | - |
| R16G16B16X16_SINT | CT RS16_GS16_BS16_AS16=0xc8 | R16_G16_B16_A16 (0x03 / 0x03) | I=3 I=3 I=3 I=3 | I=7 | RGB1 | CT | - |
| R16G16B16X16_UINT | CT RU16_GU16_BU16_AU16=0xc9 | R16_G16_B16_A16 (0x03 / 0x03) | U=4 U=4 U=4 U=4 | U=6 | RGB1 | CT | - |
| R32_FLOAT | CT RF32=0xe5 | R32 (0x0f / 0x0f) | F=7 | F=2 | R001 | CTBSA | - |
| R32_UNORM | - | R32 (0x0f / 0x0f) | N=2 | N=0 | R001 | T | - |
| R32_SNORM | - | R32 (0x0f / 0x0f) | S=1 | S=1 | R001 | T | - |
| R32_SINT | CT RS32=0xe3 | R32 (0x0f / 0x0f) | I=3 | I=7 | R001 | CTBS | - |
| R32_UINT | CT RU32=0xe4 | R32 (0x0f / 0x0f) | U=4 | U=6 | R001 | CTBS | - |
| R32G32_FLOAT | CT RF32_GF32=0xcb | R32_G32 (0x04 / 0x04) | F=7 F=7 | F=2 | RG01 | CTBSA | - |
| R32G32_UNORM | - | R32_G32 (0x04 / 0x04) | N=2 N=2 | N=0 | RG01 | T | - |
| R32G32_SNORM | - | R32_G32 (0x04 / 0x04) | S=1 S=1 | S=1 | RG01 | T | - |
| R32G32_SINT | CT RS32_GS32=0xcc | R32_G32 (0x04 / 0x04) | I=3 I=3 | I=7 | RG01 | CTBS | - |
| R32G32_UINT | CT RU32_GU32=0xcd | R32_G32 (0x04 / 0x04) | U=4 U=4 | U=6 | RG01 | CTBS | - |
| R32G32B32_FLOAT | - | R32_G32_B32 (0x02 / 0x02) | F=7 F=7 F=7 | F=2 | RGB1 | TB | - |
| R32G32B32_SINT | - | R32_G32_B32 (0x02 / 0x02) | I=3 I=3 I=3 | I=7 | RGB1 | TB | - |
| R32G32B32_UINT | - | R32_G32_B32 (0x02 / 0x02) | U=4 U=4 U=4 | U=6 | RGB1 | TB | - |
| R32G32B32A32_FLOAT | CT RF32_GF32_BF32_AF32=0xc0 | R32_G32_B32_A32 (0x01 / 0x01) | F=7 F=7 F=7 F=7 | F=2 | RGBA | CTBSA | - |
| R32G32B32A32_UNORM | - | R32_G32_B32_A32 (0x01 / 0x01) | N=2 N=2 N=2 N=2 | N=0 | RGBA | T | - |
| R32G32B32A32_SNORM | - | R32_G32_B32_A32 (0x01 / 0x01) | S=1 S=1 S=1 S=1 | S=1 | RGBA | T | - |
| R32G32B32A32_SINT | CT RS32_GS32_BS32_AS32=0xc1 | R32_G32_B32_A32 (0x01 / 0x01) | I=3 I=3 I=3 I=3 | I=7 | RGBA | CTBS | - |
| R32G32B32A32_UINT | CT RU32_GU32_BU32_AU32=0xc2 | R32_G32_B32_A32 (0x01 / 0x01) | U=4 U=4 U=4 U=4 | U=6 | RGBA | CTBS | - |
| R32G32B32X32_FLOAT | CT RF32_GF32_BF32_X32=0xc3 | R32_G32_B32_A32 (0x01 / 0x01) | F=7 F=7 F=7 F=7 | F=2 | RGB1 | CTA | - |
| R32G32B32X32_SINT | CT RS32_GS32_BS32_X32=0xc4 | R32_G32_B32_A32 (0x01 / 0x01) | I=3 I=3 I=3 I=3 | I=7 | RGB1 | CT | - |
| R32G32B32X32_UINT | CT RU32_GU32_BU32_X32=0xc5 | R32_G32_B32_A32 (0x01 / 0x01) | U=4 U=4 U=4 U=4 | U=6 | RGB1 | CT | - |
| R64_SINT | - | R32_G32 (0x04 / 0x04) | I=3 I=3 | I=7 | RG01 | BS | - |
| R64_UINT | - | R32_G32 (0x04 / 0x04) | U=4 U=4 | U=6 | RG01 | BS | - |
| X6R10_UNORM | - | R16 (0x1b / 0x1b) | N=2 | N=0 | R001 | T | - |
| X4R12_UNORM | - | R16 (0x1b / 0x1b) | N=2 | N=0 | R001 | T | - |
| X6R10X6G10_UNORM | - | R16_G16 (0x0c / 0x0c) | N=2 N=2 | N=0 | RG01 | T | - |
| X4R12X4G12_UNORM | - | R16_G16 (0x0c / 0x0c) | N=2 N=2 | N=0 | RG01 | T | - |
| Z16_UNORM | ZT Z16=0x13 | Z16 (0x3a / 0x3a) | N=2 | N=0 | R001 | TZ | maxwella |
| Z32_FLOAT | ZT ZF32=0x0a | ZF32 (0x2f / 0x2f) | F=7 | F=2 | R001 | TZ | - |
| Z24X8_UNORM | ZT X8Z24=0x15 | X8Z24 (0x2a / 0x2a) | N=2 U=4 | ZS=8 | R001 | TZ | - |
| X8Z24_UNORM | ZT Z24S8=0x14 | Z24S8 (0x29 / 0x29) | U=4 N=2 | SZ=9 | G001 | TZ | - |
| Z24_UNORM_S8_UINT | ZT S8Z24=0x16 | S8Z24 (0x2b / 0x2b) | N=2 U=4 | ZS=8 | R001 | TZ | - |
| S8_UINT_Z24_UNORM | ZT Z24S8=0x14 | Z24S8 (0x29 / 0x29) | U=4 N=2 | SZ=9 | G001 | TZ | - |
| Z32_FLOAT_S8X24_UINT | ZT ZF32_X24S8=0x19 | ZF32_X24S8 (0x30 / 0x30) | F=7 U=4 | ZFS=10 | R001 | TZ | - |
| S8_UINT | ZT S8=0x17 | R8 (0x1d / 0x1d) | U=4 | U=6 | R001 | TZ | maxwellb |
| X24S8_UINT | - | G8R24 (0x0d / 0x0d) | U=4 U=4 | ZS=8 | G001 | T | - |
| S8X24_UINT | - | G24R8 (0x0e / 0x0e) | U=4 U=4 | SZ=9 | R001 | T | - |
| X32_S8X24_UINT | - | R32_B24G8 (0x05 / 0x05) | U=4 U=4 | ZFS=10 | G001 | T | - |
| L8_UNORM | CT R8=0xf3 | R8 (0x1d / 0x1d) | N=2 | N=0 | RRR1 | CTA | - |
| L8_SRGB | - | R8 (0x1d / 0x1d) | N=2 | N=0 | RRR1 | T | - |
| L8_SNORM | CT RN8=0xf4 | R8 (0x1d / 0x1d) | S=1 | S=1 | RRR1 | CTA | - |
| L8_SINT | CT RS8=0xf5 | R8 (0x1d / 0x1d) | I=3 | I=7 | RRR1 | CT | - |
| L8_UINT | CT RU8=0xf6 | R8 (0x1d / 0x1d) | U=4 | U=6 | RRR1 | CT | - |
| L16_UNORM | CT R16=0xee | R16 (0x1b / 0x1b) | N=2 | N=0 | RRR1 | CTA | - |
| L16_SNORM | CT RN16=0xef | R16 (0x1b / 0x1b) | S=1 | S=1 | RRR1 | CTA | - |
| L16_FLOAT | CT RF16=0xf2 | R16 (0x1b / 0x1b) | F=7 | F=2 | RRR1 | CTA | - |
| L16_SINT | CT RS16=0xf0 | R16 (0x1b / 0x1b) | I=3 | I=7 | RRR1 | CT | - |
| L16_UINT | CT RU16=0xf1 | R16 (0x1b / 0x1b) | U=4 | U=6 | RRR1 | CT | - |
| L32_FLOAT | CT RF32=0xe5 | R32 (0x0f / 0x0f) | F=7 | F=2 | RRR1 | CTA | - |
| L32_SINT | CT RS32=0xe3 | R32 (0x0f / 0x0f) | I=3 | I=7 | RRR1 | CT | - |
| L32_UINT | CT RU32=0xe4 | R32 (0x0f / 0x0f) | U=4 | U=6 | RRR1 | CT | - |
| I8_UNORM | CT R8=0xf3 | R8 (0x1d / 0x1d) | N=2 | N=0 | RRRR | CT | - |
| I8_SNORM | CT RN8=0xf4 | R8 (0x1d / 0x1d) | S=1 | S=1 | RRRR | CT | - |
| I8_SINT | CT RS8=0xf5 | R8 (0x1d / 0x1d) | I=3 | I=7 | RRRR | CT | - |
| I8_UINT | CT RU8=0xf6 | R8 (0x1d / 0x1d) | U=4 | U=6 | RRRR | CT | - |
| I16_UNORM | CT R16=0xee | R16 (0x1b / 0x1b) | N=2 | N=0 | RRRR | CT | - |
| I16_SNORM | CT RN16=0xef | R16 (0x1b / 0x1b) | S=1 | S=1 | RRRR | CT | - |
| I16_FLOAT | CT RF16=0xf2 | R16 (0x1b / 0x1b) | F=7 | F=2 | RRRR | CT | - |
| I16_SINT | CT RS16=0xf0 | R16 (0x1b / 0x1b) | I=3 | I=7 | RRRR | CT | - |
| I16_UINT | CT RU16=0xf1 | R16 (0x1b / 0x1b) | U=4 | U=6 | RRRR | CT | - |
| I32_FLOAT | CT RF32=0xe5 | R32 (0x0f / 0x0f) | F=7 | F=2 | RRRR | CT | - |
| I32_SINT | CT RS32=0xe3 | R32 (0x0f / 0x0f) | I=3 | I=7 | RRRR | CT | - |
| I32_UINT | CT RU32=0xe4 | R32 (0x0f / 0x0f) | U=4 | U=6 | RRRR | CT | - |
| A8_UNORM | CT A8=0xf7 | R8 (0x1d / 0x1d) | N=2 | N=0 | 000R | CTBSA | - |
| A8_SNORM | - | R8 (0x1d / 0x1d) | S=1 | S=1 | 000R | T | - |
| A8_SINT | - | R8 (0x1d / 0x1d) | I=3 | I=7 | 000R | T | - |
| A8_UINT | - | R8 (0x1d / 0x1d) | U=4 | U=6 | 000R | T | - |
| A16_UNORM | - | R16 (0x1b / 0x1b) | N=2 | N=0 | 000R | T | - |
| A16_SNORM | - | R16 (0x1b / 0x1b) | S=1 | S=1 | 000R | T | - |
| A16_FLOAT | CT AF16=0x41 | R16 (0x1b / 0x1b) | F=7 | F=2 | 000R | T | - |
| A16_SINT | - | R16 (0x1b / 0x1b) | I=3 | I=7 | 000R | T | - |
| A16_UINT | - | R16 (0x1b / 0x1b) | U=4 | U=6 | 000R | T | - |
| A32_FLOAT | CT AF32=0x42 | R32 (0x0f / 0x0f) | F=7 | F=2 | 000R | T | - |
| A32_SINT | - | R32 (0x0f / 0x0f) | I=3 | I=7 | 000R | T | - |
| A32_UINT | - | R32 (0x0f / 0x0f) | U=4 | U=6 | 000R | T | - |
| L4A4_UNORM | - | G4R4 (0x1e / 0x1e) | N=2 N=2 | N=0 | RRRG | T | - |
| L8A8_UNORM | - | G8R8 (0x18 / 0x18) | N=2 N=2 | N=0 | RRRG | T | - |
| L8A8_SNORM | - | G8R8 (0x18 / 0x18) | S=1 S=1 | S=1 | RRRG | T | - |
| L8A8_SRGB | - | G8R8 (0x18 / 0x18) | N=2 N=2 | N=0 | RRRG | T | - |
| L8A8_SINT | - | G8R8 (0x18 / 0x18) | I=3 I=3 | I=7 | RRRG | T | - |
| L8A8_UINT | - | G8R8 (0x18 / 0x18) | U=4 U=4 | U=6 | RRRG | T | - |
| L16A16_UNORM | - | R16_G16 (0x0c / 0x0c) | N=2 N=2 | N=0 | RRRG | T | - |
| L16A16_SNORM | - | R16_G16 (0x0c / 0x0c) | S=1 S=1 | S=1 | RRRG | T | - |
| L16A16_FLOAT | - | R16_G16 (0x0c / 0x0c) | F=7 F=7 | F=2 | RRRG | T | - |
| L16A16_SINT | - | R16_G16 (0x0c / 0x0c) | I=3 I=3 | I=7 | RRRG | T | - |
| L16A16_UINT | - | R16_G16 (0x0c / 0x0c) | U=4 U=4 | U=6 | RRRG | T | - |
| L32A32_FLOAT | - | R32_G32 (0x04 / 0x04) | F=7 F=7 | F=2 | RRRG | T | - |
| L32A32_SINT | - | R32_G32 (0x04 / 0x04) | I=3 I=3 | I=7 | RRRG | T | - |
| L32A32_UINT | - | R32_G32 (0x04 / 0x04) | U=4 U=4 | U=6 | RRRG | T | - |
| R4A4_UNORM | - | G4R4 (0x1e / 0x1e) | N=2 N=2 | N=0 | R00G | T | - |
| R8A8_UNORM | - | G8R8 (0x18 / 0x18) | N=2 N=2 | N=0 | R00G | T | - |
| A4R4_UNORM | - | G4R4 (0x1e / 0x1e) | N=2 N=2 | N=0 | G00R | T | - |
| A8R8_UNORM | - | G8R8 (0x18 / 0x18) | N=2 N=2 | N=0 | G00R | T | - |
| R8G8_B8G8_UNORM | - | G8B8G8R8 (0x22 / 0x22) | N=2 N=2 N=2 N=2 | N=0 | RGB1 | T | - |
| G8R8_B8R8_UNORM | - | G8B8G8R8 (0x22 / 0x22) | N=2 N=2 N=2 N=2 | N=0 | GRB1 | T | - |
| G8R8_G8B8_UNORM | - | B8G8R8G8 (0x23 / 0x23) | N=2 N=2 N=2 N=2 | N=0 | RGB1 | T | - |
| R8G8_R8B8_UNORM | - | B8G8R8G8 (0x23 / 0x23) | N=2 N=2 N=2 N=2 | N=0 | GRB1 | T | - |
| G8B8_G8R8_UNORM | - | B8G8R8G8 (0x23 / 0x23) | N=2 N=2 N=2 N=2 | N=0 | BGR1 | T | - |
| B8G8_R8G8_UNORM | - | G8B8G8R8 (0x22 / 0x22) | N=2 N=2 N=2 N=2 | N=0 | BGR1 | T | - |
| R8SG8SB8UX8U_NORM | - | A8B8G8R8 (0x08 / 0x08) | S=1 S=1 N=2 N=2 | S=1 | RGB1 | T | - |
| R5SG5SB6U_NORM | - | B6G5R5 (0x16 / 0x16) | S=1 S=1 N=2 N=2 | S=1 | RGB1 | T | - |
| DXT1_RGB | - | DXT1 (0x24 / 0x24) | N=2 N=2 N=2 N=2 | N=0 | RGB1 | T | - |
| DXT1_SRGB | - | DXT1 (0x24 / 0x24) | N=2 N=2 N=2 N=2 | N=0 | RGB1 | T | - |
| DXT1_RGBA | - | DXT1 (0x24 / 0x24) | N=2 N=2 N=2 N=2 | N=0 | RGBA | T | - |
| DXT1_SRGBA | - | DXT1 (0x24 / 0x24) | N=2 N=2 N=2 N=2 | N=0 | RGBA | T | - |
| DXT3_RGBA | - | DXT23 (0x25 / 0x25) | N=2 N=2 N=2 N=2 | N=0 | RGBA | T | - |
| DXT3_SRGBA | - | DXT23 (0x25 / 0x25) | N=2 N=2 N=2 N=2 | N=0 | RGBA | T | - |
| DXT5_RGBA | - | DXT45 (0x26 / 0x26) | N=2 N=2 N=2 N=2 | N=0 | RGBA | T | - |
| DXT5_SRGBA | - | DXT45 (0x26 / 0x26) | N=2 N=2 N=2 N=2 | N=0 | RGBA | T | - |
| RGTC1_UNORM | - | DXN1 (0x27 / 0x27) | N=2 N=2 N=2 N=2 | N=0 | R001 | T | - |
| RGTC1_SNORM | - | DXN1 (0x27 / 0x27) | S=1 S=1 S=1 S=1 | S=1 | R001 | T | - |
| RGTC2_UNORM | - | DXN2 (0x28 / 0x28) | N=2 N=2 N=2 N=2 | N=0 | RG01 | T | - |
| RGTC2_SNORM | - | DXN2 (0x28 / 0x28) | S=1 S=1 S=1 S=1 | S=1 | RG01 | T | - |
| LATC1_UNORM | - | DXN1 (0x27 / 0x27) | N=2 N=2 N=2 N=2 | N=0 | RRR1 | T | - |
| LATC1_SNORM | - | DXN1 (0x27 / 0x27) | S=1 S=1 S=1 S=1 | S=1 | RRR1 | T | - |
| LATC2_UNORM | - | DXN2 (0x28 / 0x28) | N=2 N=2 N=2 N=2 | N=0 | RRRG | T | - |
| LATC2_SNORM | - | DXN2 (0x28 / 0x28) | S=1 S=1 S=1 S=1 | S=1 | RRRG | T | - |
| BPTC_RGBA_UNORM | - | BC7U (0x17 / 0x17) | N=2 N=2 N=2 N=2 | N=0 | RGBA | T | - |
| BPTC_SRGBA | - | BC7U (0x17 / 0x17) | N=2 N=2 N=2 N=2 | N=0 | RGBA | T | - |
| BPTC_RGB_FLOAT | - | BC6H_SF16 (0x10 / 0x10) | F=7 F=7 F=7 F=7 | F=2 | RGB1 | T | - |
| BPTC_RGB_UFLOAT | - | BC6H_UF16 (0x11 / 0x11) | F=7 F=7 F=7 F=7 | F=2 | RGB1 | T | - |
| ETC1_RGB8 | - | ETC2_RGB (0x06 / 0x06) | N=2 N=2 N=2 N=2 | N=0 | RGB1 | T | maxwella |
| ETC2_RGB8 | - | ETC2_RGB (0x06 / 0x06) | N=2 N=2 N=2 N=2 | N=0 | RGB1 | T | maxwella |
| ETC2_SRGB8 | - | ETC2_RGB (0x06 / 0x06) | N=2 N=2 N=2 N=2 | N=0 | RGB1 | T | maxwella |
| ETC2_RGB8A1 | - | ETC2_RGB_PTA (0x0a / 0x0a) | N=2 N=2 N=2 N=2 | N=0 | RGBA | T | maxwella |
| ETC2_SRGB8A1 | - | ETC2_RGB_PTA (0x0a / 0x0a) | N=2 N=2 N=2 N=2 | N=0 | RGBA | T | maxwella |
| ETC2_RGBA8 | - | ETC2_RGBA (0x0b / 0x0b) | N=2 N=2 N=2 N=2 | N=0 | RGBA | T | maxwella |
| ETC2_SRGBA8 | - | ETC2_RGBA (0x0b / 0x0b) | N=2 N=2 N=2 N=2 | N=0 | RGBA | T | maxwella |
| ETC2_R11_UNORM | - | EAC (0x19 / 0x19) | N=2 N=2 N=2 N=2 | N=0 | R001 | T | maxwella |
| ETC2_R11_SNORM | - | EAC (0x19 / 0x19) | S=1 S=1 S=1 S=1 | S=1 | R001 | T | maxwella |
| ETC2_RG11_UNORM | - | EACX2 (0x1a / 0x1a) | N=2 N=2 N=2 N=2 | N=0 | RG01 | T | maxwella |
| ETC2_RG11_SNORM | - | EACX2 (0x1a / 0x1a) | S=1 S=1 S=1 S=1 | S=1 | RG01 | T | maxwella |
| ASTC_4x4 | - | ASTC_2D_4X4 (0x40 / 0x40) | N=2 N=2 N=2 N=2 | N=0 | RGBA | T | tk1 |
| ASTC_5x4 | - | ASTC_2D_5X4 (0x50 / 0x50) | N=2 N=2 N=2 N=2 | N=0 | RGBA | T | tk1 |
| ASTC_5x5 | - | ASTC_2D_5X5 (0x41 / 0x41) | N=2 N=2 N=2 N=2 | N=0 | RGBA | T | tk1 |
| ASTC_6x5 | - | ASTC_2D_6X5 (0x51 / 0x51) | N=2 N=2 N=2 N=2 | N=0 | RGBA | T | tk1 |
| ASTC_6x6 | - | ASTC_2D_6X6 (0x42 / 0x42) | N=2 N=2 N=2 N=2 | N=0 | RGBA | T | tk1 |
| ASTC_8x5 | - | ASTC_2D_8X5 (0x55 / 0x55) | N=2 N=2 N=2 N=2 | N=0 | RGBA | T | tk1 |
| ASTC_8x6 | - | ASTC_2D_8X6 (0x52 / 0x52) | N=2 N=2 N=2 N=2 | N=0 | RGBA | T | tk1 |
| ASTC_8x8 | - | ASTC_2D_8X8 (0x44 / 0x44) | N=2 N=2 N=2 N=2 | N=0 | RGBA | T | tk1 |
| ASTC_10x5 | - | ASTC_2D_10X5 (0x56 / 0x56) | N=2 N=2 N=2 N=2 | N=0 | RGBA | T | tk1 |
| ASTC_10x6 | - | ASTC_2D_10X6 (0x57 / 0x57) | N=2 N=2 N=2 N=2 | N=0 | RGBA | T | tk1 |
| ASTC_10x8 | - | ASTC_2D_10X8 (0x53 / 0x53) | N=2 N=2 N=2 N=2 | N=0 | RGBA | T | tk1 |
| ASTC_10x10 | - | ASTC_2D_10X10 (0x45 / 0x45) | N=2 N=2 N=2 N=2 | N=0 | RGBA | T | tk1 |
| ASTC_12x10 | - | ASTC_2D_12X10 (0x54 / 0x54) | N=2 N=2 N=2 N=2 | N=0 | RGBA | T | tk1 |
| ASTC_12x12 | - | ASTC_2D_12X12 (0x46 / 0x46) | N=2 N=2 N=2 N=2 | N=0 | RGBA | T | tk1 |
| ASTC_4x4_SRGB | - | ASTC_2D_4X4 (0x40 / 0x40) | N=2 N=2 N=2 N=2 | N=0 | RGBA | T | tk1 |
| ASTC_5x4_SRGB | - | ASTC_2D_5X4 (0x50 / 0x50) | N=2 N=2 N=2 N=2 | N=0 | RGBA | T | tk1 |
| ASTC_5x5_SRGB | - | ASTC_2D_5X5 (0x41 / 0x41) | N=2 N=2 N=2 N=2 | N=0 | RGBA | T | tk1 |
| ASTC_6x5_SRGB | - | ASTC_2D_6X5 (0x51 / 0x51) | N=2 N=2 N=2 N=2 | N=0 | RGBA | T | tk1 |
| ASTC_6x6_SRGB | - | ASTC_2D_6X6 (0x42 / 0x42) | N=2 N=2 N=2 N=2 | N=0 | RGBA | T | tk1 |
| ASTC_8x5_SRGB | - | ASTC_2D_8X5 (0x55 / 0x55) | N=2 N=2 N=2 N=2 | N=0 | RGBA | T | tk1 |
| ASTC_8x6_SRGB | - | ASTC_2D_8X6 (0x52 / 0x52) | N=2 N=2 N=2 N=2 | N=0 | RGBA | T | tk1 |
| ASTC_8x8_SRGB | - | ASTC_2D_8X8 (0x44 / 0x44) | N=2 N=2 N=2 N=2 | N=0 | RGBA | T | tk1 |
| ASTC_10x5_SRGB | - | ASTC_2D_10X5 (0x56 / 0x56) | N=2 N=2 N=2 N=2 | N=0 | RGBA | T | tk1 |
| ASTC_10x6_SRGB | - | ASTC_2D_10X6 (0x57 / 0x57) | N=2 N=2 N=2 N=2 | N=0 | RGBA | T | tk1 |
| ASTC_10x8_SRGB | - | ASTC_2D_10X8 (0x53 / 0x53) | N=2 N=2 N=2 N=2 | N=0 | RGBA | T | tk1 |
| ASTC_10x10_SRGB | - | ASTC_2D_10X10 (0x45 / 0x45) | N=2 N=2 N=2 N=2 | N=0 | RGBA | T | tk1 |
| ASTC_12x10_SRGB | - | ASTC_2D_12X10 (0x54 / 0x54) | N=2 N=2 N=2 N=2 | N=0 | RGBA | T | tk1 |
| ASTC_12x12_SRGB | - | ASTC_2D_12X12 (0x46 / 0x46) | N=2 N=2 N=2 N=2 | N=0 | RGBA | T | tk1 |

