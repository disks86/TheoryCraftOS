/*
 * TheoryCraftOS - a minimal UEFI x86_64 operating system.
 * Copyright (C) 2026 Christopher Schaefer
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Affero General Public License as published
 * by the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Affero General Public License for more details.
 *
 * You should have received a copy of the GNU Affero General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

// The generated class constants (NvFermiClasses.hpp, from NVC0Fermi.Methods3D.md, MethodsOther.md and TextureHeaders.md) checked
// against rows of the companions, and the texture header / sampler encoders of section 11.6 (NvFermiTexture): words worked out by
// hand from the companion's bit tables for a block-linear mip chain, a pitch texture, a buffer, cubes and a volume; every rule that
// refuses a header; every value of the enumerated fields; and the pool, bind and invalidate method streams.
#include "FakeNvFermiCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiBlockLinear.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiTexture.hpp"

using namespace hardware::nv_fermi;

namespace {

namespace c = cls;

void generated_classes() {
  // Class identifiers (headings of the companions).
  CHECK(c::fermi_a::kClass == 0x9097 && c::fermi_b::kClass == 0x9197 && c::fermi_c::kClass == 0x9297);
  CHECK(c::fermi_compute_a::kClass == 0x90c0 && c::fermi_compute_b::kClass == 0x91c0);
  CHECK(c::fermi_twod_a::kClass == 0x902d && c::fermi_memory_to_memory_format_a::kClass == 0x9039);
  CHECK(c::gf100_channel_gpfifo::kClass == 0x906f && c::fermi_dma_nvidia_firmware::kClass == 0x90b5);
  // Rows of Methods3D: scalar, array with stride, fields and values.
  CHECK(c::fermi_a::kSetObject == 0x0000 && c::fermi_a::kSetObject_ClassId.shift == 0 && c::fermi_a::kSetObject_ClassId.bits == 16);
  CHECK(c::fermi_a::kSetObject_EngineId.shift == 16 && c::fermi_a::kSetObject_EngineId.bits == 5);
  CHECK(c::fermi_a::kLoadMmeInstructionRam == 0x0118);
  CHECK(c::fermi_a::kSetColorTargetFormat == 0x0810 && c::fermi_a::kSetColorTargetFormatStride == 0x40);
  CHECK(c::fermi_a::kSetColorTargetFormat_V_A8R8G8B8 == 0xcf);
  CHECK(c::method_at(c::fermi_a::kCallMmeMacro, c::fermi_a::kCallMmeMacroStride, 3) == 0x3818);
  CHECK(c::fermi_a::kSetOpportunisticEarlyZHysteresis_AccumulatedPrimAreaThreshold_16 == 1);
  // The differences: FERMI_C widens SET_ZCULL_REGION_FORMAT TYPE, FERMI_B adds a value to SET_L1_CONFIGURATION, both keep FERMI_A's
  // methods through the using-directive.
  CHECK(c::fermi_a::kSetZcullRegionFormat_Type.bits == 2 && c::fermi_c::kSetZcullRegionFormat_Type.bits == 4);
  CHECK(c::fermi_c::kSetZcullRegionFormat_Type_Z_4X8_1X1 == 0xc);
  CHECK(c::fermi_b::kSetL1Configuration_DirectlyAddressableMemory_SIZE_16KB == 1);
  CHECK(c::fermi_b::kNoOperation == 0x0100 && c::fermi_c::kSetTexHeaderPoolC == 0x157c);
  CHECK(c::fermi_c::kSetTexHeaderExtendedDimensions == 0x02e0 && c::fermi_c::kSetColorZeroBandwidthClear == 0x07a4);
  CHECK(c::fermi_compute_b::kSetL1Configuration_DirectlyAddressableMemory_SIZE_32KB == 2);
  CHECK(c::fermi_compute_b::kSetCtaRasterSizeB_WidthUpper.shift == 16);
  // MethodsOther rows.
  CHECK(c::gf100_channel_gpfifo::kSemaphored == 0x001c && c::gf100_channel_gpfifo::kSemaphored_Operation_RELEASE == 2);
  CHECK(c::gf100_channel_gpfifo::kSemaphored_ReleaseSize_4BYTE == 1);
  CHECK(c::gf100_channel_gpfifo::kMemOpB_Operation.shift == 27 && c::gf100_channel_gpfifo::kMemOpB_Operation_L2_FLUSH_DIRTY == 0x10);
  CHECK(c::fermi_dma_nvidia_firmware::kLaunchDma == 0x0300 && c::fermi_dma_nvidia_firmware::kSetDstBlockSize_Width_QUARTER_GOB == 0xe);
  CHECK(c::fermi_twod_a::kSetPixelsFromCpuWrap == 0x0810);
  // TextureHeaders: the fields, the values and the value lists the validators use.
  CHECK(c::tic::k2_TextureType.shift == 14 && c::tic::k2_TextureType.bits == 4 && c::tic::k2_TextureType_CUBEMAP_ARRAY == 8);
  CHECK(c::tic::k5_Depth.shift == 16 && c::tic::k5_Depth.bits == 12 && c::tic::k5_MaxMipLevel.shift == 28);
  CHECK(c::tic::k7_ColorKeyValue.bits == 32 && c::tic_v2::k7_MultiSampleCount.shift == 12 && c::tic_v2::k4_Width.bits == 30);
  CHECK(sizeof(c::tic::k0_ComponentSizes_Values) == 57);   // 58 named values less CS_BITFIELD_SIZE
  CHECK(sizeof(c::tic::k2_TextureType_Values) == 9);       // TT_BIT_FIELD_SIZE is not a value
  CHECK(sizeof(c::tic_v2::k7_MultiSampleCount_Values) == 11);
  CHECK(c::tsc::k1_MipLodBias.shift == 12 && c::tsc::k1_MipLodBias.bits == 13 && c::tsc::k7_BorderColorA.bits == 32);
}

NvFermiTicDesc rgba_mip_chain() {
  NvFermiTicDesc d;   // 256x128 A8B8G8R8 UNORM, nine levels, 16 GOBs per block vertically, version 2 view of all levels
  d.address = 0x12'3456'7800;
  d.width = 256;
  d.height = 128;
  d.last_level = 8;
  d.view_last_level = 8;
  d.tile_mode = nvf_tile_mode_word(NvFermiTileMode{4, 0});
  return d;
}

void tic_block_linear() {
  uint32_t w[8];
  CHECK(nvf_tic_encode(rgba_mip_chain(), w) == NvFermiStatus::Ok);
  // Word 0: COMPONENT_SIZES A8B8G8R8 (8), four NUM_UNORM (2) data types at 6/9/12/15, sources R G B A (2 3 4 5) at 18/21/24/27.
  CHECK(w[0] == 0x2c692488);
  CHECK(w[1] == 0x34567800);
  // Word 2: OFFSET_UPPER 0x12, LOD_ANISO_QUALITY2, TWO_D (1 << 14), BLOCKLINEAR, GOBS_PER_BLOCK_HEIGHT 4 (<< 22), BORDER_COLOR, normalized.
  CHECK(w[2] == 0xc1005012);
  CHECK(w[3] == 0x00300000);   // both LOD qualities high
  CHECK(w[4] == 0x80000100);   // version 2, width 256
  CHECK(w[5] == 0x80010080);   // height 128, depth 1, MAX_MIP_LEVEL 8
  CHECK(w[6] == 0x03000000);   // fine spread TWO, coarse spread ONE
  CHECK(w[7] == 0x00000080);   // view levels 0..8, 1x1
  // Version 1 of the same texture: no view range, word 7 is the colour key, bit 31 of word 4 clear.
  NvFermiTicDesc v1 = rgba_mip_chain();
  v1.header_version2 = false;
  v1.view_last_level = 0;
  v1.color_key = 0xdeadbeef;
  CHECK(nvf_tic_encode(v1, w) == NvFermiStatus::Ok && w[4] == 0x100 && w[7] == 0xdeadbeef);
  // A volume: 32^3, depth 32, 2 GOBs high and 4 deep.
  NvFermiTicDesc vol = rgba_mip_chain();
  vol.texture_type = c::tic::k2_TextureType_THREE_D;
  vol.width = vol.height = vol.depth = 32;
  vol.last_level = vol.view_last_level = 5;
  vol.tile_mode = nvf_tile_mode_word(NvFermiTileMode{1, 2});
  CHECK(nvf_tic_encode(vol, w) == NvFermiStatus::Ok);
  CHECK(c::tic::k2_TextureType.take(w[2]) == 2 && c::tic::k2_GobsPerBlockHeight.take(w[2]) == 1 &&
        c::tic::k2_GobsPerBlockDepth.take(w[2]) == 2);
  CHECK(w[5] == (32u | 32u << 16 | 5u << 28));
  // Cubes: six faces give depth 1, a cube array of 12 faces depth 2.
  NvFermiTicDesc cube = rgba_mip_chain();
  cube.texture_type = c::tic::k2_TextureType_CUBEMAP;
  cube.width = cube.height = 64;
  cube.depth = 6;
  cube.last_level = cube.view_last_level = 6;
  CHECK(nvf_tic_encode(cube, w) == NvFermiStatus::Ok && c::tic::k5_Depth.take(w[5]) == 1);
  cube.texture_type = c::tic::k2_TextureType_CUBEMAP_ARRAY;
  cube.depth = 12;
  CHECK(nvf_tic_encode(cube, w) == NvFermiStatus::Ok && c::tic::k5_Depth.take(w[5]) == 2);
  // Multisampled 2D array, one level: MULTI_SAMPLE_COUNT 2X2 in word 7.
  NvFermiTicDesc ms = rgba_mip_chain();
  ms.texture_type = c::tic::k2_TextureType_TWO_D_ARRAY;
  ms.depth = 4;
  ms.last_level = ms.view_last_level = 0;
  ms.multisample_mode = c::tic_v2::k7_MultiSampleCount_MODE_2X2;
  ms.min_lod_clamp = 0x123;
  CHECK(nvf_tic_encode(ms, w) == NvFermiStatus::Ok && w[7] == (2u << 12 | 0x123u << 16) && c::tic::k5_Depth.take(w[5]) == 4);
}

void tic_linear() {
  uint32_t w[8];
  NvFermiTicDesc p;
  p.layout = NvFermiTexLayout::Pitch;
  p.header_version2 = false;
  p.address = 0x1000;
  p.width = 100;
  p.height = 50;
  p.pitch = 512;
  CHECK(nvf_tic_encode(p, w) == NvFermiStatus::Ok);
  // Word 2: LOD_ANISO_QUALITY2, TWO_D_NO_MIPMAP (7 << 14), PITCH (1 << 18), BORDER_COLOR, normalized.
  CHECK(w[1] == 0x1000 && w[2] == 0xc005d000 && w[3] == 512 && w[4] == 100 && w[5] == 0x10032 && w[6] == 0 && w[7] == 0);
  NvFermiTicDesc b;
  b.layout = NvFermiTexLayout::Buffer;
  b.header_version2 = false;
  b.normalized_coords = false;
  b.address = 0x20'0000'0000 - 0x100;
  b.width = 1000;
  CHECK(nvf_tic_encode(b, w) == NvFermiStatus::Ok);
  CHECK(w[1] == 0xffffff00 && w[2] == (0x1fu | 0x40059000u) && w[3] == 0 && w[4] == 1000 && w[5] == 0 && w[6] == 0);
  b.width = (1u << 30) - 1;
  CHECK(nvf_tic_encode(b, w) == NvFermiStatus::Ok);
  b.width = 1u << 30;
  CHECK(nvf_tic_encode(b, w) == NvFermiStatus::BadArgument);
}

template <class Change>
void refused(NvFermiTicDesc base, Change change, int line) {
  change(base);
  uint32_t w[8] = {0x5a5a5a5a, 0x5a5a5a5a, 0x5a5a5a5a, 0x5a5a5a5a, 0x5a5a5a5a, 0x5a5a5a5a, 0x5a5a5a5a, 0x5a5a5a5a};
  const NvFermiStatus s = nvf_tic_encode(base, w);
  bool untouched = true;
  for (uint32_t v : w) untouched &= v == 0x5a5a5a5a;
  if (s != NvFermiStatus::BadArgument || !untouched) {
    printf("FAILED %s:%d: header not refused or out written\n", __FILE__, line);
    ++nvfermitest::g_failed;
  }
}

void tic_refusals() {
  const NvFermiTicDesc bl = rgba_mip_chain();
  refused(bl, [](NvFermiTicDesc& d) { d.address = uint64_t{1} << 40; }, __LINE__);
  refused(bl, [](NvFermiTicDesc& d) { d.width = 0; }, __LINE__);
  refused(bl, [](NvFermiTicDesc& d) { d.height = 0; }, __LINE__);
  refused(bl, [](NvFermiTicDesc& d) { d.width = 16385; }, __LINE__);
  refused(bl, [](NvFermiTicDesc& d) { d.height = 16385; }, __LINE__);
  refused(bl, [](NvFermiTicDesc& d) { d.depth = 2; }, __LINE__);                  // a 2D texture with two slices
  refused(bl, [](NvFermiTicDesc& d) { d.last_level = 15; d.view_last_level = 15; }, __LINE__);
  refused(bl, [](NvFermiTicDesc& d) { d.view_last_level = 9; }, __LINE__);        // beyond the resource
  refused(bl, [](NvFermiTicDesc& d) { d.view_first_level = 5; d.view_last_level = 4; }, __LINE__);
  refused(bl, [](NvFermiTicDesc& d) { d.tile_mode = 0x60; }, __LINE__);           // 64 GOBs high
  refused(bl, [](NvFermiTicDesc& d) { d.tile_mode = 0x1; }, __LINE__);            // a block width
  refused(bl, [](NvFermiTicDesc& d) { d.multisample_mode = 7; }, __LINE__);       // not a named mode
  refused(bl, [](NvFermiTicDesc& d) { d.multisample_mode = 2; }, __LINE__);       // multisampled with nine levels
  refused(bl, [](NvFermiTicDesc& d) { d.min_lod_clamp = 0x1000; }, __LINE__);
  refused(bl, [](NvFermiTicDesc& d) { d.header_version2 = false; }, __LINE__);    // the view range has no room in version 1
  refused(bl, [](NvFermiTicDesc& d) { d.max_anisotropy = 8; }, __LINE__);
  refused(bl, [](NvFermiTicDesc& d) { d.swizzle[1] = 1; }, __LINE__);             // source 1 is not named
  refused(bl, [](NvFermiTicDesc& d) { d.data_type[3] = 0; }, __LINE__);
  refused(bl, [](NvFermiTicDesc& d) { d.component_sizes = 0x3f; }, __LINE__);     // CS_BITFIELD_SIZE
  refused(bl, [](NvFermiTicDesc& d) { d.texture_type = c::tic::k2_TextureType_ONE_D_BUFFER; }, __LINE__);
  refused(bl, [](NvFermiTicDesc& d) { d.texture_type = c::tic::k2_TextureType_TWO_D_NO_MIPMAP; }, __LINE__);
  refused(bl, [](NvFermiTicDesc& d) { d.texture_type = c::tic::k2_TextureType_ONE_D; }, __LINE__);   // 1D with 128 rows
  refused(bl, [](NvFermiTicDesc& d) { d.texture_type = c::tic::k2_TextureType_CUBEMAP; d.depth = 6; }, __LINE__);   // not square
  refused(bl, [](NvFermiTicDesc& d) {
    d.texture_type = c::tic::k2_TextureType_CUBEMAP; d.width = d.height = 64; d.depth = 5; }, __LINE__);
  refused(bl, [](NvFermiTicDesc& d) {
    d.texture_type = c::tic::k2_TextureType_CUBEMAP_ARRAY; d.width = d.height = 64; d.depth = 13; }, __LINE__);
  refused(bl, [](NvFermiTicDesc& d) { d.texture_type = c::tic::k2_TextureType_THREE_D; d.depth = 2049; }, __LINE__);
  refused(bl, [](NvFermiTicDesc& d) { d.texture_type = c::tic::k2_TextureType_TWO_D_ARRAY; d.depth = 2049; }, __LINE__);
  refused(bl, [](NvFermiTicDesc& d) { d.texture_type = 9; }, __LINE__);
  refused(bl, [](NvFermiTicDesc& d) { d.layout = static_cast<NvFermiTexLayout>(3); }, __LINE__);
  NvFermiTicDesc pitch = bl;
  pitch.layout = NvFermiTexLayout::Pitch;
  pitch.header_version2 = false;
  pitch.view_last_level = 0;
  pitch.last_level = 0;
  pitch.pitch = 1024;
  uint32_t w[8];
  CHECK(nvf_tic_encode(pitch, w) == NvFermiStatus::Ok);
  refused(pitch, [](NvFermiTicDesc& d) { d.pitch = 0; }, __LINE__);
  refused(pitch, [](NvFermiTicDesc& d) { d.pitch = 1u << 20; }, __LINE__);
  refused(pitch, [](NvFermiTicDesc& d) { d.last_level = 1; }, __LINE__);
  refused(pitch, [](NvFermiTicDesc& d) { d.depth = 2; }, __LINE__);
  refused(pitch, [](NvFermiTicDesc& d) { d.header_version2 = true; }, __LINE__);
  refused(pitch, [](NvFermiTicDesc& d) { d.multisample_mode = 1; }, __LINE__);
  NvFermiTicDesc buffer = pitch;
  buffer.layout = NvFermiTexLayout::Buffer;
  buffer.normalized_coords = false;
  buffer.height = 1;
  CHECK(nvf_tic_encode(buffer, w) == NvFermiStatus::Ok);
  refused(buffer, [](NvFermiTicDesc& d) { d.normalized_coords = true; }, __LINE__);
  refused(buffer, [](NvFermiTicDesc& d) { d.height = 2; }, __LINE__);
  refused(buffer, [](NvFermiTicDesc& d) { d.view_first_level = 1; }, __LINE__);
  // A short output view.
  uint32_t seven[7];
  CHECK(nvf_tic_encode(bl, seven) == NvFermiStatus::BadArgument);
}

void tic_every_value() {
  // Every 6-bit COMPONENT_SIZES value and every 4-bit texture type: accepted exactly when the companion names it, and then the word
  // holds it unchanged.
  uint32_t w[8];
  for (uint32_t v = 0; v < 64; ++v) {
    NvFermiTicDesc d = rgba_mip_chain();
    d.component_sizes = static_cast<uint8_t>(v);
    bool named = false;
    for (uint8_t n : c::tic::k0_ComponentSizes_Values) named |= n == v;
    const NvFermiStatus s = nvf_tic_encode(d, w);
    CHECK((s == NvFermiStatus::Ok) == named);
    if (s == NvFermiStatus::Ok) CHECK(c::tic::k0_ComponentSizes.take(w[0]) == v);
  }
  uint32_t accepted = 0;
  for (uint32_t t = 0; t < 16; ++t) {
    NvFermiTicDesc d = rgba_mip_chain();
    d.texture_type = static_cast<uint8_t>(t);
    d.width = d.height = 64;
    d.depth = (t == c::tic::k2_TextureType_CUBEMAP || t == c::tic::k2_TextureType_CUBEMAP_ARRAY) ? 6 : 1;
    if (t == c::tic::k2_TextureType_ONE_D || t == c::tic::k2_TextureType_ONE_D_ARRAY) d.height = 1;
    if (nvf_tic_encode(d, w) == NvFermiStatus::Ok) {
      ++accepted;
      CHECK(c::tic::k2_TextureType.take(w[2]) == t);
    }
  }
  CHECK(accepted == 7);   // the seven block-linear types
  // The tile mode lands in GOBS_PER_BLOCK_HEIGHT/DEPTH for every legal word.
  for (uint8_t h = 0; h <= kNvfMaxTileLog2; ++h) {
    for (uint8_t z = 0; z <= kNvfMaxTileLog2; ++z) {
      NvFermiTicDesc d = rgba_mip_chain();
      d.texture_type = c::tic::k2_TextureType_THREE_D;
      d.depth = 8;
      d.tile_mode = nvf_tile_mode_word(NvFermiTileMode{h, z});
      CHECK(nvf_tic_encode(d, w) == NvFermiStatus::Ok);
      CHECK(c::tic::k2_GobsPerBlockHeight.take(w[2]) == h && c::tic::k2_GobsPerBlockDepth.take(w[2]) == z);
      CHECK(c::tic::k2_GobsPerBlockWidth.take(w[2]) == 0);
    }
  }
}

void tsc() {
  NvFermiTscDesc d;   // trilinear, clamp to edge, 16:1, LOD bias -1.5, LOD 0..15, white sRGB border bytes
  d.address_u = d.address_v = d.address_p = c::tsc::k0_AddressU_CLAMP_TO_EDGE;
  d.max_anisotropy = nvf_tex_anisotropy(16);
  d.mag_filter = c::tsc::k1_MagFilter_MAG_LINEAR;
  d.min_filter = c::tsc::k1_MinFilter_MIN_LINEAR;
  d.mip_filter = c::tsc::k1_MipFilter_MIP_LINEAR;
  d.lod_bias = -384;
  d.srgb_border[0] = 0xff;
  d.srgb_border[1] = 0x80;
  d.srgb_border[2] = 0x40;
  d.border[3] = 0x3f800000;
  uint32_t w[8];
  CHECK(nvf_tsc_encode(d, w) == NvFermiStatus::Ok);
  CHECK(w[0] == 0x00726092);   // wraps 2/2/2, sRGB conversion, font filter 2x2, anisotropy 7
  CHECK(w[1] == 0x01e800e2);   // MAG_LINEAR, MIN_LINEAR, MIP_LINEAR, bias 0x1e80 (-384 in 13 bits)
  CHECK(w[2] == 0xfff00000 && w[3] == 0x04080000);
  CHECK(w[4] == 0 && w[5] == 0 && w[6] == 0 && w[7] == 0x3f800000);
  d.lod_bias = 0xfff;
  CHECK(nvf_tsc_encode(d, w) == NvFermiStatus::Ok && c::tsc::k1_MipLodBias.take(w[1]) == 0xfff);
  d.lod_bias = -0x1000;
  CHECK(nvf_tsc_encode(d, w) == NvFermiStatus::Ok && c::tsc::k1_MipLodBias.take(w[1]) == 0x1000);
  CHECK(c::tsc::k1_TrilinOpt.take(w[1]) == 0 && c::tsc::k1_MipFilter.take(w[1]) == 3);   // the bias did not spill
  // Refusals; nothing written.
  struct Case {
    void (*change)(NvFermiTscDesc&);
  };
  const Case cases[] = {
      {[](NvFermiTscDesc& s) { s.lod_bias = 0x1000; }},  {[](NvFermiTscDesc& s) { s.lod_bias = -0x1001; }},
      {[](NvFermiTscDesc& s) { s.min_lod = 0x1000; }},   {[](NvFermiTscDesc& s) { s.max_lod = 0x1000; }},
      {[](NvFermiTscDesc& s) { s.address_u = 8; }},      {[](NvFermiTscDesc& s) { s.address_p = 8; }},
      {[](NvFermiTscDesc& s) { s.mag_filter = 0; }},     {[](NvFermiTscDesc& s) { s.mag_filter = 5; }},
      {[](NvFermiTscDesc& s) { s.min_filter = 0; }},     {[](NvFermiTscDesc& s) { s.mip_filter = 4; }},
      {[](NvFermiTscDesc& s) { s.trilin_opt = 32; }},    {[](NvFermiTscDesc& s) { s.depth_compare_func = 8; }},
      {[](NvFermiTscDesc& s) { s.max_anisotropy = 8; }}, {[](NvFermiTscDesc& s) { s.font_filter_height = 8; }},
  };
  for (const Case& k : cases) {
    NvFermiTscDesc bad = d;
    k.change(bad);
    uint32_t out[8] = {1, 1, 1, 1, 1, 1, 1, 1};
    CHECK(nvf_tsc_encode(bad, out) == NvFermiStatus::BadArgument);
    CHECK(out[0] == 1 && out[7] == 1);
  }
  uint32_t seven[7];
  CHECK(nvf_tsc_encode(d, seven) == NvFermiStatus::BadArgument);
  // Mesa's anisotropy mapping.
  const uint8_t expect[17] = {0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 6, 6, 7};
  for (uint32_t r = 0; r <= 16; ++r) CHECK(nvf_tex_anisotropy(r) == expect[r]);
  CHECK(nvf_tex_anisotropy(100) == 7);
}

void method_streams() {
  NvFermiMethodWrite m[8];
  uint32_t n = 0;
  // Mesa's layout (11.5 step 7): headers at the pool, samplers 64 KiB on, 2048 each.
  const uint64_t pool = 0x1'2345'0000;
  CHECK(nvf_tex_pool_methods(pool, kNvfTicPoolEntries, pool + kNvfTscPoolOffset, kNvfTscPoolEntries, m, &n) == NvFermiStatus::Ok);
  CHECK(n == 8);
  const NvFermiMethodWrite expect[] = {{0x1574, 0x01}, {0x1578, 0x23450000}, {0x157c, 2047}, {0x155c, 0x01},
                                       {0x1560, 0x23460000}, {0x1564, 2047}, {0x1334, 0}, {0x1330, 0}};
  for (uint32_t i = 0; i < 8; ++i) CHECK(m[i].method == expect[i].method && m[i].value == expect[i].value);
  CHECK(nvf_tex_pool_methods(pool, 2048, pool + 0x8000, 2048, m, &n) == NvFermiStatus::BadArgument);   // overlap
  CHECK(nvf_tex_pool_methods(pool + 0x10000, 2048, pool, 2049, m, &n) == NvFermiStatus::BadArgument);  // samplers run into headers
  CHECK(nvf_tex_pool_methods(pool + 0x10000, 2048, pool, 2048, m, &n) == NvFermiStatus::Ok);           // samplers first, touching
  CHECK(nvf_tex_pool_methods(pool + 4, 2048, pool + 0x10000, 2048, m, &n) == NvFermiStatus::BadArgument);
  CHECK(nvf_tex_pool_methods(pool, 0, pool + 0x10000, 2048, m, &n) == NvFermiStatus::BadArgument);
  CHECK(nvf_tex_pool_methods(pool, 2048, pool + 0x10000, (1u << 20) + 1, m, &n) == NvFermiStatus::BadArgument);
  CHECK(nvf_tex_pool_methods(pool, 2048, pool + 0x10000, 1u << 20, m, &n) == NvFermiStatus::Ok);       // MAXIMUM_INDEX 0xfffff
  CHECK(nvf_tex_pool_methods((uint64_t{1} << 40) - 0x100, 16, pool, 16, m, &n) == NvFermiStatus::BadArgument);  // past the end
  CHECK(nvf_tex_pool_methods((uint64_t{1} << 40) - 0x200, 16, pool, 16, m, &n) == NvFermiStatus::Ok);
  CHECK(nvf_tex_pool_methods(pool, 16, pool + 0x10000, 16, ArrayView<NvFermiMethodWrite>(m, 7), &n) == NvFermiStatus::NoSpace);
  // Binding: group 2, slot 3, header 10, sampler 7.
  CHECK(nvf_tex_bind_methods(2, 3, 10, 7, m, &n) == NvFermiStatus::Ok && n == 2);
  CHECK(m[0].method == 0x2440 && m[0].value == 0x7031);
  CHECK(m[1].method == 0x2444 && m[1].value == 0x1407);
  CHECK(nvf_tex_bind_methods(5, 0, 0, 0, m, &n) == NvFermiStatus::BadArgument);
  CHECK(nvf_tex_bind_methods(0, 256, 0, 0, m, &n) == NvFermiStatus::BadArgument);
  CHECK(nvf_tex_bind_methods(0, 0, 1u << 22, 0, m, &n) == NvFermiStatus::BadArgument);
  CHECK(nvf_tex_bind_methods(0, 0, (1u << 22) - 1, (1u << 13) - 1, m, &n) == NvFermiStatus::Ok);
  CHECK(nvf_tex_bind_methods(0, 0, 0, 1u << 13, m, &n) == NvFermiStatus::BadArgument);
  CHECK(nvf_tex_bind_methods(0, 0, 0, 0, ArrayView<NvFermiMethodWrite>(m, 1), &n) == NvFermiStatus::NoSpace);
  CHECK(nvf_tex_invalidate_methods(m, &n) == NvFermiStatus::Ok && n == 2 && m[0].method == 0x1334 && m[1].method == 0x1330);
  CHECK(nvf_tex_invalidate_methods(ArrayView<NvFermiMethodWrite>(), &n) == NvFermiStatus::NoSpace);
}

}  // namespace

int main() {
  generated_classes();
  tic_block_linear();
  tic_linear();
  tic_refusals();
  tic_every_value();
  tsc();
  method_streams();
  return nvfermitest::report("NvFermiTextureTest");
}
