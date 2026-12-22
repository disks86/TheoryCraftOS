# Intel Gen7 / Gen7.5 (Ivy Bridge, Bay Trail, Haswell): surface formats

Companion to [Gen7IvyBridgeHaswell.md](Gen7IvyBridgeHaswell.md). This file is generated; do not edit it by hand.

Source: Mesa `src/intel/isl/isl_format.c` (the per-generation support table and its per-platform exceptions), `src/intel/isl/isl.h`
(the numeric values) and `src/intel/isl/isl_format_layout.csv` (block sizes), Mesa commit 3a97c266.

"Value" is the number written into the Surface Format field of RENDER_SURFACE_STATE and the Source Element Format field of
VERTEX_ELEMENT_STATE. Only formats that at least one of the three chips supports for at least one use are listed. A cell says "yes"
when Ivy Bridge (IVB), Bay Trail (BYT) and Haswell (HSW) all support the use, names the chips when only some do, and "-" when none does.

- Sample: the sampler can read the format. Filter: linear filtering works (otherwise nearest only). Shadow compare: usable with a
  comparison sampler. Bay Trail samples the ETC1 and ETC2 formats, which the two big-core chips do not.
- Render target: can be bound as a colour render target. Alpha blend: blending may be enabled on it.
- MSAA target: usable as a multisampled render target. Compressed and YUV formats are excluded, and so is every format with a signed
  integer channel (the hardware restricts multisampled SINT targets when not all channels are written; Mesa disables them entirely).
- Fast clear: a single-sampled render target of this format may have an MCS buffer for fast colour clear (render-target formats of
  32, 64 or 128 bits per pixel only).
- Vertex input: accepted as a vertex element source format. Bay Trail accepts the Haswell set, a superset of the Ivy Bridge set.
- Stream output: accepted as the format of a stream-output buffer surface.
- Typed write / Typed read: usable with the data port's typed surface write and read messages (image load/store), with the format
  conversion done by the hardware.

Depth and stencil buffers do not use these values: 3DSTATE_DEPTH_BUFFER has its own 3-bit format field (1 = D32_FLOAT, 3 =
D24_UNORM_X8_UINT, 5 = D16_UNORM), and a depth texture is sampled through the matching colour format (R32_FLOAT,
R24_UNORM_X8_TYPELESS, R16_UNORM). The stencil buffer is R8_UINT, W-tiled.

| Value | Format | Bits per block | Block | Sample | Filter | Shadow compare | Render target | Alpha blend | MSAA target | Fast clear | Vertex input | Stream output | Typed write | Typed read |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| 0x000 (0) | R32G32B32A32_FLOAT | 128 | 1x1 | yes | yes | - | yes | yes | yes | yes | yes | yes | yes | - |
| 0x001 (1) | R32G32B32A32_SINT | 128 | 1x1 | yes | - | - | yes | - | - | yes | yes | yes | yes | - |
| 0x002 (2) | R32G32B32A32_UINT | 128 | 1x1 | yes | - | - | yes | - | yes | yes | yes | yes | yes | - |
| 0x003 (3) | R32G32B32A32_UNORM | 128 | 1x1 | - | - | - | - | - | - | - | yes | - | - | - |
| 0x004 (4) | R32G32B32A32_SNORM | 128 | 1x1 | - | - | - | - | - | - | - | yes | - | - | - |
| 0x005 (5) | R64G64_FLOAT | 128 | 1x1 | - | - | - | - | - | - | - | yes | - | - | - |
| 0x006 (6) | R32G32B32X32_FLOAT | 128 | 1x1 | yes | yes | - | - | - | - | - | - | - | - | - |
| 0x007 (7) | R32G32B32A32_SSCALED | 128 | 1x1 | - | - | - | - | - | - | - | yes | - | - | - |
| 0x008 (8) | R32G32B32A32_USCALED | 128 | 1x1 | - | - | - | - | - | - | - | yes | - | - | - |
| 0x020 (32) | R32G32B32A32_SFIXED | 128 | 1x1 | - | - | - | - | - | - | - | BYT, HSW | - | - | - |
| 0x040 (64) | R32G32B32_FLOAT | 96 | 1x1 | yes | yes | - | - | - | - | - | yes | yes | - | - |
| 0x041 (65) | R32G32B32_SINT | 96 | 1x1 | yes | - | - | - | - | - | - | yes | yes | - | - |
| 0x042 (66) | R32G32B32_UINT | 96 | 1x1 | yes | - | - | - | - | - | - | yes | yes | - | - |
| 0x043 (67) | R32G32B32_UNORM | 96 | 1x1 | - | - | - | - | - | - | - | yes | - | - | - |
| 0x044 (68) | R32G32B32_SNORM | 96 | 1x1 | - | - | - | - | - | - | - | yes | - | - | - |
| 0x045 (69) | R32G32B32_SSCALED | 96 | 1x1 | - | - | - | - | - | - | - | yes | - | - | - |
| 0x046 (70) | R32G32B32_USCALED | 96 | 1x1 | - | - | - | - | - | - | - | yes | - | - | - |
| 0x050 (80) | R32G32B32_SFIXED | 96 | 1x1 | - | - | - | - | - | - | - | BYT, HSW | - | - | - |
| 0x080 (128) | R16G16B16A16_UNORM | 64 | 1x1 | yes | yes | - | yes | yes | yes | yes | yes | - | yes | - |
| 0x081 (129) | R16G16B16A16_SNORM | 64 | 1x1 | yes | yes | - | yes | yes | yes | yes | yes | - | yes | - |
| 0x082 (130) | R16G16B16A16_SINT | 64 | 1x1 | yes | - | - | yes | - | - | yes | yes | - | yes | - |
| 0x083 (131) | R16G16B16A16_UINT | 64 | 1x1 | yes | - | - | yes | - | yes | yes | yes | - | yes | HSW |
| 0x084 (132) | R16G16B16A16_FLOAT | 64 | 1x1 | yes | yes | - | yes | yes | yes | yes | yes | - | yes | - |
| 0x085 (133) | R32G32_FLOAT | 64 | 1x1 | yes | yes | - | yes | yes | yes | yes | yes | yes | yes | - |
| 0x086 (134) | R32G32_SINT | 64 | 1x1 | yes | - | - | yes | - | - | yes | yes | yes | yes | - |
| 0x087 (135) | R32G32_UINT | 64 | 1x1 | yes | - | - | yes | - | yes | yes | yes | yes | yes | - |
| 0x088 (136) | R32_FLOAT_X8X24_TYPELESS | 64 | 1x1 | yes | yes | yes | - | - | - | - | - | - | - | - |
| 0x089 (137) | X32_TYPELESS_G8X24_UINT | 64 | 1x1 | yes | - | - | - | - | - | - | - | - | - | - |
| 0x08A (138) | L32A32_FLOAT | 64 | 1x1 | yes | yes | - | - | - | - | - | - | - | - | - |
| 0x08B (139) | R32G32_UNORM | 64 | 1x1 | - | - | - | - | - | - | - | yes | - | - | - |
| 0x08C (140) | R32G32_SNORM | 64 | 1x1 | - | - | - | - | - | - | - | yes | - | - | - |
| 0x08D (141) | R64_FLOAT | 64 | 1x1 | - | - | - | - | - | - | - | yes | - | - | - |
| 0x08E (142) | R16G16B16X16_UNORM | 64 | 1x1 | yes | yes | - | - | - | - | - | - | - | - | - |
| 0x08F (143) | R16G16B16X16_FLOAT | 64 | 1x1 | yes | yes | - | - | - | - | - | - | - | - | - |
| 0x090 (144) | A32X32_FLOAT | 64 | 1x1 | yes | yes | - | - | - | - | - | - | - | - | - |
| 0x091 (145) | L32X32_FLOAT | 64 | 1x1 | yes | yes | - | - | - | - | - | - | - | - | - |
| 0x092 (146) | I32X32_FLOAT | 64 | 1x1 | yes | yes | - | - | - | - | - | - | - | - | - |
| 0x093 (147) | R16G16B16A16_SSCALED | 64 | 1x1 | - | - | - | - | - | - | - | yes | - | - | - |
| 0x094 (148) | R16G16B16A16_USCALED | 64 | 1x1 | - | - | - | - | - | - | - | yes | - | - | - |
| 0x095 (149) | R32G32_SSCALED | 64 | 1x1 | - | - | - | - | - | - | - | yes | - | - | - |
| 0x096 (150) | R32G32_USCALED | 64 | 1x1 | - | - | - | - | - | - | - | yes | - | - | - |
| 0x097 (151) | R32G32_FLOAT_LD | 64 | 1x1 | yes | yes | - | yes | yes | yes | yes | yes | yes | - | - |
| 0x0A0 (160) | R32G32_SFIXED | 64 | 1x1 | - | - | - | - | - | - | - | BYT, HSW | - | - | - |
| 0x0C0 (192) | B8G8R8A8_UNORM | 32 | 1x1 | yes | yes | - | yes | yes | yes | yes | yes | - | yes | - |
| 0x0C1 (193) | B8G8R8A8_UNORM_SRGB | 32 | 1x1 | yes | yes | - | yes | yes | yes | yes | - | - | - | - |
| 0x0C2 (194) | R10G10B10A2_UNORM | 32 | 1x1 | yes | yes | - | yes | yes | yes | yes | yes | - | yes | - |
| 0x0C3 (195) | R10G10B10A2_UNORM_SRGB | 32 | 1x1 | yes | yes | - | - | - | - | - | - | - | - | - |
| 0x0C4 (196) | R10G10B10A2_UINT | 32 | 1x1 | yes | - | - | yes | - | yes | yes | yes | - | yes | - |
| 0x0C5 (197) | R10G10B10_SNORM_A2_UNORM | 32 | 1x1 | yes | yes | - | - | - | - | - | yes | - | - | - |
| 0x0C7 (199) | R8G8B8A8_UNORM | 32 | 1x1 | yes | yes | - | yes | yes | yes | yes | yes | - | yes | - |
| 0x0C8 (200) | R8G8B8A8_UNORM_SRGB | 32 | 1x1 | yes | yes | - | yes | yes | yes | yes | - | - | - | - |
| 0x0C9 (201) | R8G8B8A8_SNORM | 32 | 1x1 | yes | yes | - | yes | yes | yes | yes | yes | - | yes | - |
| 0x0CA (202) | R8G8B8A8_SINT | 32 | 1x1 | yes | - | - | yes | - | - | yes | yes | - | yes | - |
| 0x0CB (203) | R8G8B8A8_UINT | 32 | 1x1 | yes | - | - | yes | - | yes | yes | yes | - | yes | HSW |
| 0x0CC (204) | R16G16_UNORM | 32 | 1x1 | yes | yes | - | yes | yes | yes | yes | yes | - | yes | - |
| 0x0CD (205) | R16G16_SNORM | 32 | 1x1 | yes | yes | - | yes | yes | yes | yes | yes | - | yes | - |
| 0x0CE (206) | R16G16_SINT | 32 | 1x1 | yes | - | - | yes | - | - | yes | yes | - | yes | - |
| 0x0CF (207) | R16G16_UINT | 32 | 1x1 | yes | - | - | yes | - | yes | yes | yes | - | yes | HSW |
| 0x0D0 (208) | R16G16_FLOAT | 32 | 1x1 | yes | yes | - | yes | yes | yes | yes | yes | - | yes | - |
| 0x0D1 (209) | B10G10R10A2_UNORM | 32 | 1x1 | yes | yes | - | yes | yes | yes | yes | BYT, HSW | - | yes | - |
| 0x0D2 (210) | B10G10R10A2_UNORM_SRGB | 32 | 1x1 | yes | yes | - | yes | yes | yes | yes | - | - | - | - |
| 0x0D3 (211) | R11G11B10_FLOAT | 32 | 1x1 | yes | yes | - | yes | yes | yes | yes | yes | - | yes | - |
| 0x0D6 (214) | R32_SINT | 32 | 1x1 | yes | - | - | yes | - | - | yes | yes | yes | yes | yes |
| 0x0D7 (215) | R32_UINT | 32 | 1x1 | yes | - | - | yes | - | yes | yes | yes | yes | yes | yes |
| 0x0D8 (216) | R32_FLOAT | 32 | 1x1 | yes | yes | yes | yes | yes | yes | yes | yes | yes | yes | yes |
| 0x0D9 (217) | R24_UNORM_X8_TYPELESS | 32 | 1x1 | yes | yes | yes | - | - | - | - | - | - | - | - |
| 0x0DA (218) | X24_TYPELESS_G8_UINT | 32 | 1x1 | yes | - | - | - | - | - | - | - | - | - | - |
| 0x0DF (223) | L16A16_UNORM | 32 | 1x1 | yes | yes | - | - | - | - | - | - | - | - | - |
| 0x0E0 (224) | I24X8_UNORM | 32 | 1x1 | yes | yes | yes | - | - | - | - | - | - | - | - |
| 0x0E1 (225) | L24X8_UNORM | 32 | 1x1 | yes | yes | yes | - | - | - | - | - | - | - | - |
| 0x0E2 (226) | A24X8_UNORM | 32 | 1x1 | yes | yes | yes | - | - | - | - | - | - | - | - |
| 0x0E3 (227) | I32_FLOAT | 32 | 1x1 | yes | yes | yes | - | - | - | - | - | - | - | - |
| 0x0E4 (228) | L32_FLOAT | 32 | 1x1 | yes | yes | yes | - | - | - | - | - | - | - | - |
| 0x0E5 (229) | A32_FLOAT | 32 | 1x1 | yes | yes | yes | - | - | - | - | - | - | - | - |
| 0x0E9 (233) | B8G8R8X8_UNORM | 32 | 1x1 | yes | yes | - | - | - | - | - | - | - | - | - |
| 0x0EA (234) | B8G8R8X8_UNORM_SRGB | 32 | 1x1 | yes | yes | - | - | - | - | - | - | - | - | - |
| 0x0EB (235) | R8G8B8X8_UNORM | 32 | 1x1 | yes | yes | - | - | - | - | - | - | - | - | - |
| 0x0EC (236) | R8G8B8X8_UNORM_SRGB | 32 | 1x1 | yes | yes | - | - | - | - | - | - | - | - | - |
| 0x0ED (237) | R9G9B9E5_SHAREDEXP | 32 | 1x1 | yes | yes | - | - | - | - | - | - | - | - | - |
| 0x0EE (238) | B10G10R10X2_UNORM | 32 | 1x1 | yes | yes | - | - | - | - | - | - | - | - | - |
| 0x0F0 (240) | L16A16_FLOAT | 32 | 1x1 | yes | yes | - | - | - | - | - | - | - | - | - |
| 0x0F1 (241) | R32_UNORM | 32 | 1x1 | - | - | - | - | - | - | - | yes | - | - | - |
| 0x0F2 (242) | R32_SNORM | 32 | 1x1 | - | - | - | - | - | - | - | yes | - | - | - |
| 0x0F3 (243) | R10G10B10X2_USCALED | 32 | 1x1 | - | - | - | - | - | - | - | yes | - | - | - |
| 0x0F4 (244) | R8G8B8A8_SSCALED | 32 | 1x1 | - | - | - | - | - | - | - | yes | - | - | - |
| 0x0F5 (245) | R8G8B8A8_USCALED | 32 | 1x1 | - | - | - | - | - | - | - | yes | - | - | - |
| 0x0F6 (246) | R16G16_SSCALED | 32 | 1x1 | - | - | - | - | - | - | - | yes | - | - | - |
| 0x0F7 (247) | R16G16_USCALED | 32 | 1x1 | - | - | - | - | - | - | - | yes | - | - | - |
| 0x0F8 (248) | R32_SSCALED | 32 | 1x1 | - | - | - | - | - | - | - | yes | - | - | - |
| 0x0F9 (249) | R32_USCALED | 32 | 1x1 | - | - | - | - | - | - | - | yes | - | - | - |
| 0x100 (256) | B5G6R5_UNORM | 16 | 1x1 | yes | yes | - | yes | yes | yes | - | - | - | yes | - |
| 0x101 (257) | B5G6R5_UNORM_SRGB | 16 | 1x1 | yes | yes | - | yes | yes | yes | - | - | - | - | - |
| 0x102 (258) | B5G5R5A1_UNORM | 16 | 1x1 | yes | yes | - | yes | yes | yes | - | - | - | yes | - |
| 0x103 (259) | B5G5R5A1_UNORM_SRGB | 16 | 1x1 | yes | yes | - | yes | yes | yes | - | - | - | - | - |
| 0x104 (260) | B4G4R4A4_UNORM | 16 | 1x1 | yes | yes | - | yes | yes | yes | - | - | - | yes | - |
| 0x105 (261) | B4G4R4A4_UNORM_SRGB | 16 | 1x1 | yes | yes | - | yes | yes | yes | - | - | - | - | - |
| 0x106 (262) | R8G8_UNORM | 16 | 1x1 | yes | yes | - | yes | yes | yes | - | yes | - | yes | - |
| 0x107 (263) | R8G8_SNORM | 16 | 1x1 | yes | yes | - | yes | yes | yes | - | yes | - | yes | - |
| 0x108 (264) | R8G8_SINT | 16 | 1x1 | yes | - | - | yes | - | - | - | yes | - | yes | - |
| 0x109 (265) | R8G8_UINT | 16 | 1x1 | yes | - | - | yes | - | yes | - | yes | - | yes | HSW |
| 0x10A (266) | R16_UNORM | 16 | 1x1 | yes | yes | yes | yes | yes | yes | - | yes | - | yes | - |
| 0x10B (267) | R16_SNORM | 16 | 1x1 | yes | yes | - | yes | yes | yes | - | yes | - | yes | - |
| 0x10C (268) | R16_SINT | 16 | 1x1 | yes | - | - | yes | - | - | - | yes | - | yes | - |
| 0x10D (269) | R16_UINT | 16 | 1x1 | yes | - | - | yes | - | yes | - | yes | - | yes | HSW |
| 0x10E (270) | R16_FLOAT | 16 | 1x1 | yes | yes | - | yes | yes | yes | - | yes | - | yes | - |
| 0x10F (271) | A8P8_UNORM_PALETTE0 | 16 | 1x1 | yes | yes | - | - | - | - | - | - | - | - | - |
| 0x110 (272) | A8P8_UNORM_PALETTE1 | 16 | 1x1 | yes | yes | - | - | - | - | - | - | - | - | - |
| 0x111 (273) | I16_UNORM | 16 | 1x1 | yes | yes | yes | - | - | - | - | - | - | - | - |
| 0x112 (274) | L16_UNORM | 16 | 1x1 | yes | yes | yes | - | - | - | - | - | - | - | - |
| 0x113 (275) | A16_UNORM | 16 | 1x1 | yes | yes | yes | - | - | - | - | - | - | - | - |
| 0x114 (276) | L8A8_UNORM | 16 | 1x1 | yes | yes | - | - | - | - | - | - | - | - | - |
| 0x115 (277) | I16_FLOAT | 16 | 1x1 | yes | yes | yes | - | - | - | - | - | - | - | - |
| 0x116 (278) | L16_FLOAT | 16 | 1x1 | yes | yes | yes | - | - | - | - | - | - | - | - |
| 0x117 (279) | A16_FLOAT | 16 | 1x1 | yes | yes | yes | - | - | - | - | - | - | - | - |
| 0x118 (280) | L8A8_UNORM_SRGB | 16 | 1x1 | yes | yes | - | - | - | - | - | - | - | - | - |
| 0x119 (281) | R5G5_SNORM_B6_UNORM | 16 | 1x1 | yes | yes | - | - | - | - | - | - | - | - | - |
| 0x11A (282) | B5G5R5X1_UNORM | 16 | 1x1 | - | - | - | yes | yes | yes | - | - | - | yes | - |
| 0x11B (283) | B5G5R5X1_UNORM_SRGB | 16 | 1x1 | - | - | - | yes | yes | yes | - | - | - | - | - |
| 0x11C (284) | R8G8_SSCALED | 16 | 1x1 | - | - | - | - | - | - | - | yes | - | - | - |
| 0x11D (285) | R8G8_USCALED | 16 | 1x1 | - | - | - | - | - | - | - | yes | - | - | - |
| 0x11E (286) | R16_SSCALED | 16 | 1x1 | - | - | - | - | - | - | - | yes | - | - | - |
| 0x11F (287) | R16_USCALED | 16 | 1x1 | - | - | - | - | - | - | - | yes | - | - | - |
| 0x122 (290) | P8A8_UNORM_PALETTE0 | 16 | 1x1 | yes | yes | - | - | - | - | - | - | - | - | - |
| 0x123 (291) | P8A8_UNORM_PALETTE1 | 16 | 1x1 | yes | yes | - | - | - | - | - | - | - | - | - |
| 0x140 (320) | R8_UNORM | 8 | 1x1 | yes | yes | - | yes | yes | yes | - | yes | - | yes | - |
| 0x141 (321) | R8_SNORM | 8 | 1x1 | yes | yes | - | yes | yes | yes | - | yes | - | yes | - |
| 0x142 (322) | R8_SINT | 8 | 1x1 | yes | - | - | yes | - | - | - | yes | - | yes | - |
| 0x143 (323) | R8_UINT | 8 | 1x1 | yes | - | - | yes | - | yes | - | yes | - | yes | HSW |
| 0x144 (324) | A8_UNORM | 8 | 1x1 | yes | yes | - | yes | yes | yes | - | - | - | yes | - |
| 0x145 (325) | I8_UNORM | 8 | 1x1 | yes | yes | - | - | - | - | - | - | - | - | - |
| 0x146 (326) | L8_UNORM | 8 | 1x1 | yes | yes | - | - | - | - | - | - | - | - | - |
| 0x147 (327) | P4A4_UNORM_PALETTE0 | 8 | 1x1 | yes | yes | - | - | - | - | - | - | - | - | - |
| 0x148 (328) | A4P4_UNORM_PALETTE0 | 8 | 1x1 | yes | yes | - | - | - | - | - | - | - | - | - |
| 0x149 (329) | R8_SSCALED | 8 | 1x1 | - | - | - | - | - | - | - | yes | - | - | - |
| 0x14A (330) | R8_USCALED | 8 | 1x1 | - | - | - | - | - | - | - | yes | - | - | - |
| 0x14B (331) | P8_UNORM_PALETTE0 | 8 | 1x1 | yes | yes | - | - | - | - | - | - | - | - | - |
| 0x14C (332) | L8_UNORM_SRGB | 8 | 1x1 | yes | yes | - | - | - | - | - | - | - | - | - |
| 0x14D (333) | P8_UNORM_PALETTE1 | 8 | 1x1 | yes | yes | - | - | - | - | - | - | - | - | - |
| 0x14E (334) | P4A4_UNORM_PALETTE1 | 8 | 1x1 | yes | yes | - | - | - | - | - | - | - | - | - |
| 0x14F (335) | A4P4_UNORM_PALETTE1 | 8 | 1x1 | yes | yes | - | - | - | - | - | - | - | - | - |
| 0x180 (384) | DXT1_RGB_SRGB | 64 | 4x4 | yes | yes | - | - | - | - | - | - | - | - | - |
| 0x181 (385) | R1_UNORM | 1 | 1x1 | yes | yes | - | - | - | - | - | - | - | - | - |
| 0x182 (386) | YCRCB_NORMAL | 16 | 1x1 | yes | yes | - | yes | - | - | - | - | - | - | - |
| 0x183 (387) | YCRCB_SWAPUVY | 16 | 1x1 | yes | yes | - | yes | - | - | - | - | - | - | - |
| 0x184 (388) | P2_UNORM_PALETTE0 | 2 | 1x1 | yes | yes | - | - | - | - | - | - | - | - | - |
| 0x185 (389) | P2_UNORM_PALETTE1 | 2 | 1x1 | yes | yes | - | - | - | - | - | - | - | - | - |
| 0x186 (390) | BC1_UNORM | 64 | 4x4 | yes | yes | - | - | - | - | - | - | - | - | - |
| 0x187 (391) | BC2_UNORM | 128 | 4x4 | yes | yes | - | - | - | - | - | - | - | - | - |
| 0x188 (392) | BC3_UNORM | 128 | 4x4 | yes | yes | - | - | - | - | - | - | - | - | - |
| 0x189 (393) | BC4_UNORM | 64 | 4x4 | yes | yes | - | - | - | - | - | - | - | - | - |
| 0x18A (394) | BC5_UNORM | 128 | 4x4 | yes | yes | - | - | - | - | - | - | - | - | - |
| 0x18B (395) | BC1_UNORM_SRGB | 64 | 4x4 | yes | yes | - | - | - | - | - | - | - | - | - |
| 0x18C (396) | BC2_UNORM_SRGB | 128 | 4x4 | yes | yes | - | - | - | - | - | - | - | - | - |
| 0x18D (397) | BC3_UNORM_SRGB | 128 | 4x4 | yes | yes | - | - | - | - | - | - | - | - | - |
| 0x18E (398) | MONO8 | 1 | 1x1 | yes | - | - | - | - | - | - | - | - | - | - |
| 0x18F (399) | YCRCB_SWAPUV | 16 | 1x1 | yes | yes | - | yes | - | - | - | - | - | - | - |
| 0x190 (400) | YCRCB_SWAPY | 16 | 1x1 | yes | yes | - | yes | - | - | - | - | - | - | - |
| 0x191 (401) | DXT1_RGB | 64 | 4x4 | yes | yes | - | - | - | - | - | - | - | - | - |
| 0x192 (402) | FXT1 | 128 | 8x4 | yes | yes | - | - | - | - | - | - | - | - | - |
| 0x193 (403) | R8G8B8_UNORM | 24 | 1x1 | HSW | HSW | - | - | - | - | - | yes | - | - | - |
| 0x194 (404) | R8G8B8_SNORM | 24 | 1x1 | HSW | HSW | - | - | - | - | - | yes | - | - | - |
| 0x195 (405) | R8G8B8_SSCALED | 24 | 1x1 | - | - | - | - | - | - | - | yes | - | - | - |
| 0x196 (406) | R8G8B8_USCALED | 24 | 1x1 | - | - | - | - | - | - | - | yes | - | - | - |
| 0x197 (407) | R64G64B64A64_FLOAT | 256 | 1x1 | - | - | - | - | - | - | - | yes | - | - | - |
| 0x198 (408) | R64G64B64_FLOAT | 196 | 1x1 | - | - | - | - | - | - | - | yes | - | - | - |
| 0x199 (409) | BC4_SNORM | 64 | 4x4 | yes | yes | - | - | - | - | - | - | - | - | - |
| 0x19A (410) | BC5_SNORM | 128 | 4x4 | yes | yes | - | - | - | - | - | - | - | - | - |
| 0x19B (411) | R16G16B16_FLOAT | 48 | 1x1 | yes | yes | - | - | - | - | - | yes | - | - | - |
| 0x19C (412) | R16G16B16_UNORM | 48 | 1x1 | HSW | HSW | - | - | - | - | - | yes | - | - | - |
| 0x19D (413) | R16G16B16_SNORM | 48 | 1x1 | HSW | HSW | - | - | - | - | - | yes | - | - | - |
| 0x19E (414) | R16G16B16_SSCALED | 48 | 1x1 | - | - | - | - | - | - | - | yes | - | - | - |
| 0x19F (415) | R16G16B16_USCALED | 48 | 1x1 | - | - | - | - | - | - | - | yes | - | - | - |
| 0x1A1 (417) | BC6H_SF16 | 128 | 4x4 | yes | yes | - | - | - | - | - | - | - | - | - |
| 0x1A2 (418) | BC7_UNORM | 128 | 4x4 | yes | yes | - | - | - | - | - | - | - | - | - |
| 0x1A3 (419) | BC7_UNORM_SRGB | 128 | 4x4 | yes | yes | - | - | - | - | - | - | - | - | - |
| 0x1A4 (420) | BC6H_UF16 | 128 | 4x4 | yes | yes | - | - | - | - | - | - | - | - | - |
| 0x1A9 (425) | ETC1_RGB8 | 64 | 4x4 | BYT | BYT | - | - | - | - | - | - | - | - | - |
| 0x1AA (426) | ETC2_RGB8 | 64 | 4x4 | BYT | BYT | - | - | - | - | - | - | - | - | - |
| 0x1AB (427) | EAC_R11 | 64 | 4x4 | BYT | BYT | - | - | - | - | - | - | - | - | - |
| 0x1AC (428) | EAC_RG11 | 128 | 4x4 | BYT | BYT | - | - | - | - | - | - | - | - | - |
| 0x1AD (429) | EAC_SIGNED_R11 | 64 | 4x4 | BYT | BYT | - | - | - | - | - | - | - | - | - |
| 0x1AE (430) | EAC_SIGNED_RG11 | 128 | 4x4 | BYT | BYT | - | - | - | - | - | - | - | - | - |
| 0x1AF (431) | ETC2_SRGB8 | 64 | 4x4 | BYT | BYT | - | - | - | - | - | - | - | - | - |
| 0x1B0 (432) | R16G16B16_UINT | 48 | 1x1 | - | - | - | - | - | - | - | BYT, HSW | - | - | - |
| 0x1B1 (433) | R16G16B16_SINT | 48 | 1x1 | - | - | - | - | - | - | - | BYT, HSW | - | - | - |
| 0x1B2 (434) | R32_SFIXED | 32 | 1x1 | - | - | - | - | - | - | - | BYT, HSW | - | - | - |
| 0x1B3 (435) | R10G10B10A2_SNORM | 32 | 1x1 | - | - | - | - | - | - | - | BYT, HSW | - | - | - |
| 0x1B4 (436) | R10G10B10A2_USCALED | 32 | 1x1 | - | - | - | - | - | - | - | BYT, HSW | - | - | - |
| 0x1B5 (437) | R10G10B10A2_SSCALED | 32 | 1x1 | - | - | - | - | - | - | - | BYT, HSW | - | - | - |
| 0x1B6 (438) | R10G10B10A2_SINT | 32 | 1x1 | - | - | - | - | - | - | - | BYT, HSW | - | - | - |
| 0x1B7 (439) | B10G10R10A2_SNORM | 32 | 1x1 | - | - | - | - | - | - | - | BYT, HSW | - | - | - |
| 0x1B8 (440) | B10G10R10A2_USCALED | 32 | 1x1 | - | - | - | - | - | - | - | BYT, HSW | - | - | - |
| 0x1B9 (441) | B10G10R10A2_SSCALED | 32 | 1x1 | - | - | - | - | - | - | - | BYT, HSW | - | - | - |
| 0x1BA (442) | B10G10R10A2_UINT | 32 | 1x1 | - | - | - | - | - | - | - | BYT, HSW | - | - | - |
| 0x1BB (443) | B10G10R10A2_SINT | 32 | 1x1 | - | - | - | - | - | - | - | BYT, HSW | - | - | - |
| 0x1C0 (448) | ETC2_RGB8_PTA | 64 | 4x4 | BYT | BYT | - | - | - | - | - | - | - | - | - |
| 0x1C1 (449) | ETC2_SRGB8_PTA | 64 | 4x4 | BYT | BYT | - | - | - | - | - | - | - | - | - |
| 0x1C2 (450) | ETC2_EAC_RGBA8 | 128 | 4x4 | BYT | BYT | - | - | - | - | - | - | - | - | - |
| 0x1C3 (451) | ETC2_EAC_SRGB8_A8 | 128 | 4x4 | BYT | BYT | - | - | - | - | - | - | - | - | - |
| 0x1C8 (456) | R8G8B8_UINT | 24 | 1x1 | - | - | - | - | - | - | - | BYT, HSW | - | - | - |
| 0x1C9 (457) | R8G8B8_SINT | 24 | 1x1 | - | - | - | - | - | - | - | BYT, HSW | - | - | - |

## Chroma key, colour processing and channel layout

Generated by the same kind of script as the table above, from the CK (sampling-engine chroma key) and colour-processing columns
of `isl_format.c` and the channel columns of `isl_format_layout.csv`. A cell says "yes" when all three chips support the use,
"HSW" when only Haswell does, "-" when none does. `isl_format.c` has no Bay Trail exception for either column, so Bay Trail
follows Ivy Bridge.

- Chroma key: the sampler's chroma-key test (the SAMPLER_STATE ChromaKey fields) may be enabled for a surface of this format.
- Colour processing: the format is accepted by the media colour-processing path (the PRM's Color Processing column).
- R, G, B, A, L, I, P: data type and width in bits of the red, green, blue, alpha, luminance, intensity and palette channels as
  the sampler returns them (for compressed formats, the precision of the decoded channel). Empty means the channel is absent.
- Order: the order of the channels in memory where the CSV records it; Space: colour space (linear, sRGB, YUV); Compression: the
  block-compression family.

| Value | Format | Chroma key | Colour processing | R | G | B | A | L | I | P | Order | Space | Compression |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| 0x000 (0) | R32G32B32A32_FLOAT | - | - | SFLOAT 32 | SFLOAT 32 | SFLOAT 32 | SFLOAT 32 |  |  |  | rgba | linear |  |
| 0x001 (1) | R32G32B32A32_SINT | - | - | SINT 32 | SINT 32 | SINT 32 | SINT 32 |  |  |  | rgba | linear |  |
| 0x002 (2) | R32G32B32A32_UINT | - | - | UINT 32 | UINT 32 | UINT 32 | UINT 32 |  |  |  | rgba | linear |  |
| 0x003 (3) | R32G32B32A32_UNORM | - | - | UNORM 32 | UNORM 32 | UNORM 32 | UNORM 32 |  |  |  | rgba | linear |  |
| 0x004 (4) | R32G32B32A32_SNORM | - | - | SNORM 32 | SNORM 32 | SNORM 32 | SNORM 32 |  |  |  | rgba | linear |  |
| 0x005 (5) | R64G64_FLOAT | - | - | SFLOAT 64 | SFLOAT 64 |  |  |  |  |  | rg | linear |  |
| 0x006 (6) | R32G32B32X32_FLOAT | - | - | SFLOAT 32 | SFLOAT 32 | SFLOAT 32 | void 32 |  |  |  | rgba | linear |  |
| 0x007 (7) | R32G32B32A32_SSCALED | - | - | SSCALED 32 | SSCALED 32 | SSCALED 32 | SSCALED 32 |  |  |  | rgba | linear |  |
| 0x008 (8) | R32G32B32A32_USCALED | - | - | USCALED 32 | USCALED 32 | USCALED 32 | USCALED 32 |  |  |  | rgba | linear |  |
| 0x020 (32) | R32G32B32A32_SFIXED | - | - | SFIXED 32 | SFIXED 32 | SFIXED 32 | SFIXED 32 |  |  |  | rgba | linear |  |
| 0x040 (64) | R32G32B32_FLOAT | - | - | SFLOAT 32 | SFLOAT 32 | SFLOAT 32 |  |  |  |  | rgb | linear |  |
| 0x041 (65) | R32G32B32_SINT | - | - | SINT 32 | SINT 32 | SINT 32 |  |  |  |  | rgb | linear |  |
| 0x042 (66) | R32G32B32_UINT | - | - | UINT 32 | UINT 32 | UINT 32 |  |  |  |  | rgb | linear |  |
| 0x043 (67) | R32G32B32_UNORM | - | - | UNORM 32 | UNORM 32 | UNORM 32 |  |  |  |  | rgb | linear |  |
| 0x044 (68) | R32G32B32_SNORM | - | - | SNORM 32 | SNORM 32 | SNORM 32 |  |  |  |  | rgb | linear |  |
| 0x045 (69) | R32G32B32_SSCALED | - | - | SSCALED 32 | SSCALED 32 | SSCALED 32 |  |  |  |  | rgb | linear |  |
| 0x046 (70) | R32G32B32_USCALED | - | - | USCALED 32 | USCALED 32 | USCALED 32 |  |  |  |  | rgb | linear |  |
| 0x050 (80) | R32G32B32_SFIXED | - | - | SFIXED 32 | SFIXED 32 | SFIXED 32 |  |  |  |  | rgb | linear |  |
| 0x080 (128) | R16G16B16A16_UNORM | - | yes | UNORM 16 | UNORM 16 | UNORM 16 | UNORM 16 |  |  |  | rgba | linear |  |
| 0x081 (129) | R16G16B16A16_SNORM | - | - | SNORM 16 | SNORM 16 | SNORM 16 | SNORM 16 |  |  |  | rgba | linear |  |
| 0x082 (130) | R16G16B16A16_SINT | - | - | SINT 16 | SINT 16 | SINT 16 | SINT 16 |  |  |  | rgba | linear |  |
| 0x083 (131) | R16G16B16A16_UINT | - | - | UINT 16 | UINT 16 | UINT 16 | UINT 16 |  |  |  | rgba | linear |  |
| 0x084 (132) | R16G16B16A16_FLOAT | - | - | SFLOAT 16 | SFLOAT 16 | SFLOAT 16 | SFLOAT 16 |  |  |  | rgba | linear |  |
| 0x085 (133) | R32G32_FLOAT | - | - | SFLOAT 32 | SFLOAT 32 |  |  |  |  |  | rg | linear |  |
| 0x086 (134) | R32G32_SINT | - | - | SINT 32 | SINT 32 |  |  |  |  |  | rg | linear |  |
| 0x087 (135) | R32G32_UINT | - | - | UINT 32 | UINT 32 |  |  |  |  |  | rg | linear |  |
| 0x088 (136) | R32_FLOAT_X8X24_TYPELESS | - | - | SFLOAT 32 | void 8 | void 24 |  |  |  |  | rgb | linear |  |
| 0x089 (137) | X32_TYPELESS_G8X24_UINT | - | - | void 32 | UINT 8 | void 24 |  |  |  |  | rgb | linear |  |
| 0x08A (138) | L32A32_FLOAT | - | - |  |  |  | SFLOAT 32 | SFLOAT 32 |  |  | la | linear |  |
| 0x08B (139) | R32G32_UNORM | - | - | UNORM 32 | UNORM 32 |  |  |  |  |  | rg | linear |  |
| 0x08C (140) | R32G32_SNORM | - | - | SNORM 32 | SNORM 32 |  |  |  |  |  | rg | linear |  |
| 0x08D (141) | R64_FLOAT | - | - | SFLOAT 64 |  |  |  |  |  |  | r | linear |  |
| 0x08E (142) | R16G16B16X16_UNORM | - | - | UNORM 16 | UNORM 16 | UNORM 16 | void 16 |  |  |  | rgba | linear |  |
| 0x08F (143) | R16G16B16X16_FLOAT | - | - | SFLOAT 16 | SFLOAT 16 | SFLOAT 16 | void 16 |  |  |  | rgba | linear |  |
| 0x090 (144) | A32X32_FLOAT | - | - |  |  |  | SFLOAT 32 | void 32 |  |  | al | linear |  |
| 0x091 (145) | L32X32_FLOAT | - | - |  |  |  | void 32 | SFLOAT 32 |  |  | la | linear |  |
| 0x092 (146) | I32X32_FLOAT | - | - |  |  |  | void 32 |  | SFLOAT 32 |  | ia | linear |  |
| 0x093 (147) | R16G16B16A16_SSCALED | - | - | SSCALED 16 | SSCALED 16 | SSCALED 16 | SSCALED 16 |  |  |  | rgba | linear |  |
| 0x094 (148) | R16G16B16A16_USCALED | - | - | USCALED 16 | USCALED 16 | USCALED 16 | USCALED 16 |  |  |  | rgba | linear |  |
| 0x095 (149) | R32G32_SSCALED | - | - | SSCALED 32 | SSCALED 32 |  |  |  |  |  | rg | linear |  |
| 0x096 (150) | R32G32_USCALED | - | - | USCALED 32 | USCALED 32 |  |  |  |  |  | rg | linear |  |
| 0x097 (151) | R32G32_FLOAT_LD | - | - | SFLOAT 32 | SFLOAT 32 |  |  |  |  |  | rg | linear |  |
| 0x0A0 (160) | R32G32_SFIXED | - | - | SFIXED 32 | SFIXED 32 |  |  |  |  |  | rg | linear |  |
| 0x0C0 (192) | B8G8R8A8_UNORM | yes | yes | UNORM 8 | UNORM 8 | UNORM 8 | UNORM 8 |  |  |  | bgra | linear |  |
| 0x0C1 (193) | B8G8R8A8_UNORM_SRGB | - | - | UNORM 8 | UNORM 8 | UNORM 8 | UNORM 8 |  |  |  | bgra | srgb |  |
| 0x0C2 (194) | R10G10B10A2_UNORM | - | yes | UNORM 10 | UNORM 10 | UNORM 10 | UNORM 2 |  |  |  | rgba | linear |  |
| 0x0C3 (195) | R10G10B10A2_UNORM_SRGB | - | yes | UNORM 10 | UNORM 10 | UNORM 10 | UNORM 2 |  |  |  | rgba | srgb |  |
| 0x0C4 (196) | R10G10B10A2_UINT | - | - | UINT 10 | UINT 10 | UINT 10 | UINT 2 |  |  |  | rgba | linear |  |
| 0x0C5 (197) | R10G10B10_SNORM_A2_UNORM | - | - | SNORM 10 | SNORM 10 | SNORM 10 | UNORM 2 |  |  |  | rgba | linear |  |
| 0x0C7 (199) | R8G8B8A8_UNORM | - | yes | UNORM 8 | UNORM 8 | UNORM 8 | UNORM 8 |  |  |  | rgba | linear |  |
| 0x0C8 (200) | R8G8B8A8_UNORM_SRGB | - | yes | UNORM 8 | UNORM 8 | UNORM 8 | UNORM 8 |  |  |  | rgba | srgb |  |
| 0x0C9 (201) | R8G8B8A8_SNORM | - | - | SNORM 8 | SNORM 8 | SNORM 8 | SNORM 8 |  |  |  | rgba | linear |  |
| 0x0CA (202) | R8G8B8A8_SINT | - | - | SINT 8 | SINT 8 | SINT 8 | SINT 8 |  |  |  | rgba | linear |  |
| 0x0CB (203) | R8G8B8A8_UINT | - | - | UINT 8 | UINT 8 | UINT 8 | UINT 8 |  |  |  | rgba | linear |  |
| 0x0CC (204) | R16G16_UNORM | - | - | UNORM 16 | UNORM 16 |  |  |  |  |  | rg | linear |  |
| 0x0CD (205) | R16G16_SNORM | - | - | SNORM 16 | SNORM 16 |  |  |  |  |  | rg | linear |  |
| 0x0CE (206) | R16G16_SINT | - | - | SINT 16 | SINT 16 |  |  |  |  |  | rg | linear |  |
| 0x0CF (207) | R16G16_UINT | - | - | UINT 16 | UINT 16 |  |  |  |  |  | rg | linear |  |
| 0x0D0 (208) | R16G16_FLOAT | - | - | SFLOAT 16 | SFLOAT 16 |  |  |  |  |  | rg | linear |  |
| 0x0D1 (209) | B10G10R10A2_UNORM | - | yes | UNORM 10 | UNORM 10 | UNORM 10 | UNORM 2 |  |  |  | bgra | linear |  |
| 0x0D2 (210) | B10G10R10A2_UNORM_SRGB | - | yes | UNORM 10 | UNORM 10 | UNORM 10 | UNORM 2 |  |  |  | bgra | srgb |  |
| 0x0D3 (211) | R11G11B10_FLOAT | - | - | UFLOAT 11 | UFLOAT 11 | UFLOAT 10 |  |  |  |  | rgb | linear |  |
| 0x0D6 (214) | R32_SINT | - | - | SINT 32 |  |  |  |  |  |  | r | linear |  |
| 0x0D7 (215) | R32_UINT | - | - | UINT 32 |  |  |  |  |  |  | r | linear |  |
| 0x0D8 (216) | R32_FLOAT | - | - | SFLOAT 32 |  |  |  |  |  |  | r | linear |  |
| 0x0D9 (217) | R24_UNORM_X8_TYPELESS | - | - | UNORM 24 | void 8 |  |  |  |  |  | rg | linear |  |
| 0x0DA (218) | X24_TYPELESS_G8_UINT | - | - | void 24 | UINT 8 |  |  |  |  |  | rg | linear |  |
| 0x0DF (223) | L16A16_UNORM | - | - |  |  |  | UNORM 16 | UNORM 16 |  |  | la | linear |  |
| 0x0E0 (224) | I24X8_UNORM | - | - |  |  |  | void 8 |  | UNORM 24 |  | ia | linear |  |
| 0x0E1 (225) | L24X8_UNORM | - | - |  |  |  | void 8 | UNORM 24 |  |  | la | linear |  |
| 0x0E2 (226) | A24X8_UNORM | - | - |  |  |  | UNORM 24 | void 8 |  |  | al | linear |  |
| 0x0E3 (227) | I32_FLOAT | - | - |  |  |  |  |  | SFLOAT 32 |  | i | linear |  |
| 0x0E4 (228) | L32_FLOAT | - | - |  |  |  |  | SFLOAT 32 |  |  | l | linear |  |
| 0x0E5 (229) | A32_FLOAT | - | - |  |  |  | SFLOAT 32 |  |  |  | a | linear |  |
| 0x0E9 (233) | B8G8R8X8_UNORM | yes | yes | UNORM 8 | UNORM 8 | UNORM 8 | void 8 |  |  |  | bgra | linear |  |
| 0x0EA (234) | B8G8R8X8_UNORM_SRGB | - | - | UNORM 8 | UNORM 8 | UNORM 8 | void 8 |  |  |  | bgra | srgb |  |
| 0x0EB (235) | R8G8B8X8_UNORM | - | - | UNORM 8 | UNORM 8 | UNORM 8 | void 8 |  |  |  | rgba | linear |  |
| 0x0EC (236) | R8G8B8X8_UNORM_SRGB | - | - | UNORM 8 | UNORM 8 | UNORM 8 | void 8 |  |  |  | rgba | srgb |  |
| 0x0ED (237) | R9G9B9E5_SHAREDEXP | - | - | UFLOAT 9 | UFLOAT 9 | UFLOAT 9 |  |  |  |  | rgb | linear |  |
| 0x0EE (238) | B10G10R10X2_UNORM | - | - | UNORM 10 | UNORM 10 | UNORM 10 | void 2 |  |  |  | bgra | linear |  |
| 0x0F0 (240) | L16A16_FLOAT | - | - |  |  |  | SFLOAT 16 | SFLOAT 16 |  |  | la | linear |  |
| 0x0F1 (241) | R32_UNORM | - | - | UNORM 32 |  |  |  |  |  |  | r | linear |  |
| 0x0F2 (242) | R32_SNORM | - | - | SNORM 32 |  |  |  |  |  |  | r | linear |  |
| 0x0F3 (243) | R10G10B10X2_USCALED | - | - | USCALED 10 | USCALED 10 | USCALED 10 | void 2 |  |  |  | rgba | linear |  |
| 0x0F4 (244) | R8G8B8A8_SSCALED | - | - | SSCALED 8 | SSCALED 8 | SSCALED 8 | SSCALED 8 |  |  |  | rgba | linear |  |
| 0x0F5 (245) | R8G8B8A8_USCALED | - | - | USCALED 8 | USCALED 8 | USCALED 8 | USCALED 8 |  |  |  | rgba | linear |  |
| 0x0F6 (246) | R16G16_SSCALED | - | - | SSCALED 16 | SSCALED 6 |  |  |  |  |  | rg | linear |  |
| 0x0F7 (247) | R16G16_USCALED | - | - | USCALED 16 | USCALED 16 |  |  |  |  |  | rg | linear |  |
| 0x0F8 (248) | R32_SSCALED | - | - | SSCALED 32 |  |  |  |  |  |  | r | linear |  |
| 0x0F9 (249) | R32_USCALED | - | - | USCALED 32 |  |  |  |  |  |  | r | linear |  |
| 0x100 (256) | B5G6R5_UNORM | yes | - | UNORM 5 | UNORM 6 | UNORM 5 |  |  |  |  | bgr | linear |  |
| 0x101 (257) | B5G6R5_UNORM_SRGB | - | - | UNORM 5 | UNORM 6 | UNORM 5 |  |  |  |  | bgr | srgb |  |
| 0x102 (258) | B5G5R5A1_UNORM | yes | - | UNORM 5 | UNORM 5 | UNORM 5 | UNORM 1 |  |  |  | bgra | linear |  |
| 0x103 (259) | B5G5R5A1_UNORM_SRGB | - | - | UNORM 5 | UNORM 5 | UNORM 5 | UNORM 1 |  |  |  | bgra | srgb |  |
| 0x104 (260) | B4G4R4A4_UNORM | yes | - | UNORM 4 | UNORM 4 | UNORM 4 | UNORM 4 |  |  |  | bgra | linear |  |
| 0x105 (261) | B4G4R4A4_UNORM_SRGB | - | - | UNORM 4 | UNORM 4 | UNORM 4 | UNORM 4 |  |  |  | bgra | srgb |  |
| 0x106 (262) | R8G8_UNORM | - | - | UNORM 8 | UNORM 8 |  |  |  |  |  | rg | linear |  |
| 0x107 (263) | R8G8_SNORM | yes | - | SNORM 8 | SNORM 8 |  |  |  |  |  | rg | linear |  |
| 0x108 (264) | R8G8_SINT | - | - | SINT 8 | SINT 8 |  |  |  |  |  | rg | linear |  |
| 0x109 (265) | R8G8_UINT | - | - | UINT 8 | UINT 8 |  |  |  |  |  | rg | linear |  |
| 0x10A (266) | R16_UNORM | - | yes | UNORM 16 |  |  |  |  |  |  | r | linear |  |
| 0x10B (267) | R16_SNORM | - | - | SNORM 16 |  |  |  |  |  |  | r | linear |  |
| 0x10C (268) | R16_SINT | - | - | SINT 16 |  |  |  |  |  |  | r | linear |  |
| 0x10D (269) | R16_UINT | - | - | UINT 16 |  |  |  |  |  |  | r | linear |  |
| 0x10E (270) | R16_FLOAT | - | - | SFLOAT 16 |  |  |  |  |  |  | r | linear |  |
| 0x10F (271) | A8P8_UNORM_PALETTE0 | - | - |  |  |  | UNORM 8 |  |  | UNORM 8 | ap | linear |  |
| 0x110 (272) | A8P8_UNORM_PALETTE1 | - | - |  |  |  | UNORM 8 |  |  | UNORM 8 | ap | linear |  |
| 0x111 (273) | I16_UNORM | - | - |  |  |  |  |  | UNORM 16 |  | i | linear |  |
| 0x112 (274) | L16_UNORM | - | - |  |  |  |  | UNORM 16 |  |  | l | linear |  |
| 0x113 (275) | A16_UNORM | - | - |  |  |  | UNORM 16 |  |  |  | a | linear |  |
| 0x114 (276) | L8A8_UNORM | yes | - |  |  |  | UNORM 8 | UNORM 8 |  |  | la | linear |  |
| 0x115 (277) | I16_FLOAT | - | - |  |  |  |  |  | SFLOAT 16 |  | i | linear |  |
| 0x116 (278) | L16_FLOAT | - | - |  |  |  |  | SFLOAT 16 |  |  | l | linear |  |
| 0x117 (279) | A16_FLOAT | - | - |  |  |  | SFLOAT 16 |  |  |  | a | linear |  |
| 0x118 (280) | L8A8_UNORM_SRGB | - | - |  |  |  | UNORM 8 | UNORM 8 |  |  | la | srgb |  |
| 0x119 (281) | R5G5_SNORM_B6_UNORM | yes | - | SNORM 5 | SNORM 5 | UNORM 6 |  |  |  |  | rgb | linear |  |
| 0x11A (282) | B5G5R5X1_UNORM | - | - | UNORM 5 | UNORM 5 | UNORM 5 | void 1 |  |  |  | bgra | linear |  |
| 0x11B (283) | B5G5R5X1_UNORM_SRGB | - | - | UNORM 5 | UNORM 5 | UNORM 5 | void 1 |  |  |  | bgra | srgb |  |
| 0x11C (284) | R8G8_SSCALED | - | - | SSCALED 8 | SSCALED 8 |  |  |  |  |  | rg | linear |  |
| 0x11D (285) | R8G8_USCALED | - | - | USCALED 8 | USCALED 8 |  |  |  |  |  | rg | linear |  |
| 0x11E (286) | R16_SSCALED | - | - | SSCALED 16 |  |  |  |  |  |  | r | linear |  |
| 0x11F (287) | R16_USCALED | - | - | USCALED 16 |  |  |  |  |  |  | r | linear |  |
| 0x122 (290) | P8A8_UNORM_PALETTE0 | - | - |  |  |  | UNORM 8 |  |  | UNORM 8 | pa | linear |  |
| 0x123 (291) | P8A8_UNORM_PALETTE1 | - | - |  |  |  | UNORM 8 |  |  | UNORM 8 | pa | linear |  |
| 0x140 (320) | R8_UNORM | yes | - | UNORM 8 |  |  |  |  |  |  | r | linear |  |
| 0x141 (321) | R8_SNORM | - | - | SNORM 8 |  |  |  |  |  |  | r | linear |  |
| 0x142 (322) | R8_SINT | - | - | SINT 8 |  |  |  |  |  |  | r | linear |  |
| 0x143 (323) | R8_UINT | - | - | UINT 8 |  |  |  |  |  |  | r | linear |  |
| 0x144 (324) | A8_UNORM | yes | - |  |  |  | UNORM 8 |  |  |  | a | linear |  |
| 0x145 (325) | I8_UNORM | - | - |  |  |  |  |  | UNORM 8 |  | i | linear |  |
| 0x146 (326) | L8_UNORM | yes | - |  |  |  |  | UNORM 8 |  |  | l | linear |  |
| 0x147 (327) | P4A4_UNORM_PALETTE0 | - | - |  |  |  | UNORM 4 |  |  | UNORM 4 | pa | linear |  |
| 0x148 (328) | A4P4_UNORM_PALETTE0 | - | - |  |  |  | UNORM 4 |  |  | UNORM 4 | ap | linear |  |
| 0x149 (329) | R8_SSCALED | - | - | SSCALED 8 |  |  |  |  |  |  | r | linear |  |
| 0x14A (330) | R8_USCALED | - | - | USCALED 8 |  |  |  |  |  |  | r | linear |  |
| 0x14B (331) | P8_UNORM_PALETTE0 | - | - |  |  |  |  |  |  | UNORM 8 | p | linear |  |
| 0x14C (332) | L8_UNORM_SRGB | - | - |  |  |  |  | UNORM 8 |  |  | l | srgb |  |
| 0x14D (333) | P8_UNORM_PALETTE1 | - | - |  |  |  |  |  |  | UNORM 8 | p | linear |  |
| 0x14E (334) | P4A4_UNORM_PALETTE1 | - | - |  |  |  | UNORM 4 |  |  | UNORM 4 | pa | linear |  |
| 0x14F (335) | A4P4_UNORM_PALETTE1 | - | - |  |  |  | UNORM 4 |  |  | UNORM 4 | ap | linear |  |
| 0x180 (384) | DXT1_RGB_SRGB | - | - | UNORM 4 | UNORM 4 | UNORM 4 |  |  |  |  |  | srgb | dxt1 |
| 0x181 (385) | R1_UNORM | - | - | UNORM 1 |  |  |  |  |  |  | r | linear |  |
| 0x182 (386) | YCRCB_NORMAL | yes | yes | UNORM 8 | UNORM 8 | UNORM 8 |  |  |  |  |  | yuv |  |
| 0x183 (387) | YCRCB_SWAPUVY | yes | yes | UNORM 8 | UNORM 8 | UNORM 8 |  |  |  |  |  | yuv |  |
| 0x184 (388) | P2_UNORM_PALETTE0 | - | - |  |  |  |  |  |  | UNORM 2 | p | linear |  |
| 0x185 (389) | P2_UNORM_PALETTE1 | - | - |  |  |  |  |  |  | UNORM 2 | p | linear |  |
| 0x186 (390) | BC1_UNORM | yes | - | UNORM 4 | UNORM 4 | UNORM 4 | UNORM 4 |  |  |  |  | linear | dxt1 |
| 0x187 (391) | BC2_UNORM | yes | - | UNORM 4 | UNORM 4 | UNORM 4 | UNORM 4 |  |  |  |  | linear | dxt3 |
| 0x188 (392) | BC3_UNORM | yes | - | UNORM 4 | UNORM 4 | UNORM 4 | UNORM 4 |  |  |  |  | linear | dxt5 |
| 0x189 (393) | BC4_UNORM | - | - | UNORM 8 |  |  |  |  |  |  |  | linear | rgtc1 |
| 0x18A (394) | BC5_UNORM | - | - | UNORM 8 | UNORM 8 |  |  |  |  |  |  | linear | rgtc2 |
| 0x18B (395) | BC1_UNORM_SRGB | - | - | UNORM 4 | UNORM 4 | UNORM 4 | UNORM 4 |  |  |  |  | srgb | dxt1 |
| 0x18C (396) | BC2_UNORM_SRGB | - | - | UNORM 4 | UNORM 4 | UNORM 4 | UNORM 4 |  |  |  |  | srgb | dxt3 |
| 0x18D (397) | BC3_UNORM_SRGB | - | - | UNORM 4 | UNORM 4 | UNORM 4 | UNORM 4 |  |  |  |  | srgb | dxt5 |
| 0x18E (398) | MONO8 | - | - |  |  |  |  |  |  |  |  |  |  |
| 0x18F (399) | YCRCB_SWAPUV | - | yes | UNORM 8 | UNORM 8 | UNORM 8 |  |  |  |  |  | yuv |  |
| 0x190 (400) | YCRCB_SWAPY | - | yes | UNORM 8 | UNORM 8 | UNORM 8 |  |  |  |  |  | yuv |  |
| 0x191 (401) | DXT1_RGB | - | - | UNORM 4 | UNORM 4 | UNORM 4 |  |  |  |  |  | linear | dxt1 |
| 0x192 (402) | FXT1 | - | - | UNORM 4 | UNORM 4 | UNORM 4 |  |  |  |  |  | linear | fxt1 |
| 0x193 (403) | R8G8B8_UNORM | - | - | UNORM 8 | UNORM 8 | UNORM 8 |  |  |  |  | rgb | linear |  |
| 0x194 (404) | R8G8B8_SNORM | - | - | SNORM 8 | SNORM 8 | SNORM 8 |  |  |  |  | rgb | linear |  |
| 0x195 (405) | R8G8B8_SSCALED | - | - | SSCALED 8 | SSCALED 8 | SSCALED 8 |  |  |  |  | rgb | linear |  |
| 0x196 (406) | R8G8B8_USCALED | - | - | USCALED 8 | USCALED 8 | USCALED 8 |  |  |  |  | rgb | linear |  |
| 0x197 (407) | R64G64B64A64_FLOAT | - | - | SFLOAT 64 | SFLOAT 64 | SFLOAT 64 | SFLOAT 64 |  |  |  | rgba | linear |  |
| 0x198 (408) | R64G64B64_FLOAT | - | - | SFLOAT 64 | SFLOAT 64 | SFLOAT 64 |  |  |  |  | rgb | linear |  |
| 0x199 (409) | BC4_SNORM | - | - | SNORM 8 |  |  |  |  |  |  |  | linear | rgtc1 |
| 0x19A (410) | BC5_SNORM | - | - | SNORM 8 | SNORM 8 |  |  |  |  |  |  | linear | rgtc2 |
| 0x19B (411) | R16G16B16_FLOAT | - | - | SFLOAT 16 | SFLOAT 16 | SFLOAT 16 |  |  |  |  | rgb | linear |  |
| 0x19C (412) | R16G16B16_UNORM | - | - | UNORM 16 | UNORM 16 | UNORM 16 |  |  |  |  | rgb | linear |  |
| 0x19D (413) | R16G16B16_SNORM | - | - | SNORM 16 | SNORM 16 | SNORM 16 |  |  |  |  | rgb | linear |  |
| 0x19E (414) | R16G16B16_SSCALED | - | - | SSCALED 16 | SSCALED 16 | SSCALED 16 |  |  |  |  | rgb | linear |  |
| 0x19F (415) | R16G16B16_USCALED | - | - | USCALED 16 | USCALED 16 | USCALED 16 |  |  |  |  | rgb | linear |  |
| 0x1A1 (417) | BC6H_SF16 | - | - | SFLOAT 16 | SFLOAT 16 | SFLOAT 16 |  |  |  |  |  | linear | bptc |
| 0x1A2 (418) | BC7_UNORM | - | - | UNORM 8 | UNORM 8 | UNORM 8 | UNORM 8 |  |  |  |  | linear | bptc |
| 0x1A3 (419) | BC7_UNORM_SRGB | - | - | UNORM 8 | UNORM 8 | UNORM 8 | UNORM 8 |  |  |  |  | srgb | bptc |
| 0x1A4 (420) | BC6H_UF16 | - | - | UFLOAT 16 | UFLOAT 16 | UFLOAT 16 |  |  |  |  |  | linear | bptc |
| 0x1A9 (425) | ETC1_RGB8 | - | - | UNORM 8 | UNORM 8 | UNORM 8 |  |  |  |  |  | linear | etc1 |
| 0x1AA (426) | ETC2_RGB8 | - | - | UNORM 8 | UNORM 8 | UNORM 8 |  |  |  |  |  | linear | etc2 |
| 0x1AB (427) | EAC_R11 | - | - | UNORM 11 |  |  |  |  |  |  |  | linear | etc2 |
| 0x1AC (428) | EAC_RG11 | - | - | UNORM 11 | UNORM 11 |  |  |  |  |  |  | linear | etc2 |
| 0x1AD (429) | EAC_SIGNED_R11 | - | - | SNORM 11 |  |  |  |  |  |  |  | linear | etc2 |
| 0x1AE (430) | EAC_SIGNED_RG11 | - | - | SNORM 11 | SNORM 11 |  |  |  |  |  |  | linear | etc2 |
| 0x1AF (431) | ETC2_SRGB8 | - | - | UNORM 8 | UNORM 8 | UNORM 8 |  |  |  |  |  | srgb | etc2 |
| 0x1B0 (432) | R16G16B16_UINT | - | - | UINT 16 | UINT 16 | UINT 16 |  |  |  |  | rgb | linear |  |
| 0x1B1 (433) | R16G16B16_SINT | - | - | SINT 16 | SINT 16 | SINT 16 |  |  |  |  | rgb | linear |  |
| 0x1B2 (434) | R32_SFIXED | - | - | SFIXED 16 |  |  |  |  |  |  | r | linear |  |
| 0x1B3 (435) | R10G10B10A2_SNORM | - | - | SNORM 10 | SNORM 10 | SNORM 10 | SNORM 2 |  |  |  | rgba | linear |  |
| 0x1B4 (436) | R10G10B10A2_USCALED | - | - | USCALED 10 | USCALED 10 | USCALED 10 | USCALED 2 |  |  |  | rgba | linear |  |
| 0x1B5 (437) | R10G10B10A2_SSCALED | - | - | SSCALED 10 | SSCALED 10 | SSCALED 10 | SSCALED 2 |  |  |  | rgba | linear |  |
| 0x1B6 (438) | R10G10B10A2_SINT | - | - | SINT 10 | SINT 10 | SINT 10 | SINT 2 |  |  |  | rgba | linear |  |
| 0x1B7 (439) | B10G10R10A2_SNORM | - | - | SNORM 10 | SNORM 10 | SNORM 10 | SNORM 2 |  |  |  | rgba | linear |  |
| 0x1B8 (440) | B10G10R10A2_USCALED | - | - | USCALED 10 | USCALED 10 | USCALED 10 | USCALED 2 |  |  |  | rgba | linear |  |
| 0x1B9 (441) | B10G10R10A2_SSCALED | - | - | SSCALED 10 | SSCALED 10 | SSCALED 10 | SSCALED 2 |  |  |  | rgba | linear |  |
| 0x1BA (442) | B10G10R10A2_UINT | - | - | UINT 10 | UINT 10 | UINT 10 | UINT 2 |  |  |  | rgba | linear |  |
| 0x1BB (443) | B10G10R10A2_SINT | - | - | SINT 10 | SINT 10 | SINT 10 | SINT 2 |  |  |  | rgba | linear |  |
| 0x1C0 (448) | ETC2_RGB8_PTA | - | - | UNORM 8 | UNORM 8 | UNORM 8 | UNORM 1 |  |  |  |  | linear | etc2 |
| 0x1C1 (449) | ETC2_SRGB8_PTA | - | - | UNORM 8 | UNORM 8 | UNORM 8 | UNORM 1 |  |  |  |  | srgb | etc2 |
| 0x1C2 (450) | ETC2_EAC_RGBA8 | - | - | UNORM 8 | UNORM 8 | UNORM 8 | UNORM 8 |  |  |  |  | linear | etc2 |
| 0x1C3 (451) | ETC2_EAC_SRGB8_A8 | - | - | UNORM 8 | UNORM 8 | UNORM 8 | UNORM 8 |  |  |  |  | srgb | etc2 |
| 0x1C8 (456) | R8G8B8_UINT | - | - | UINT 8 | UINT 8 | UINT 8 |  |  |  |  | rgb | linear |  |
| 0x1C9 (457) | R8G8B8_SINT | - | - | SINT 8 | SINT 8 | SINT 8 |  |  |  |  | rgb | linear |  |
