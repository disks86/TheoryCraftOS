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

// Host test of Navi1x.md 11.8: buffer, image, FMASK and sampler descriptors worked out word by word by hand from the companion's word
// layouts (a structured buffer; a mipmapped 2D image with its tile swizzle; DCC with the swizzle limited to the metadata alignment; a
// texture-compatible HTILE depth image with the upgraded-precision format; multisampled, 3D and array images; the edges of every field),
// every refusal with the output left untouched, every FMASK format pair, the sampler's anisotropic filter rule and its LOD clamps.
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xDescriptors.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xStateRegisters.hpp"

using namespace hardware::amd_navi1x;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kSentinel = 0xDEADBEEF;

template <typename D>
D sentinel() {
  D d;
  for (uint32_t& w : d.words) w = kSentinel;
  return d;
}
template <typename D>
bool untouched(const D& d) {
  for (uint32_t w : d.words) {
    if (w != kSentinel) return false;
  }
  return true;
}

void test_selects() {
  CHECK(swizzle_valid({}));
  CHECK(swizzle_valid({sel::kZero, sel::kOne, sel::kW, sel::kX}));
  CHECK(!swizzle_valid({2, sel::kY, sel::kZ, sel::kW}));
  CHECK(!swizzle_valid({sel::kX, 3, sel::kZ, sel::kW}));
  CHECK(!swizzle_valid({sel::kX, sel::kY, 8, sel::kW}));
  CHECK(!swizzle_valid({sel::kX, sel::kY, sel::kZ, 255}));
}

BufferDescriptorSetup structured_buffer() {
  BufferDescriptorSetup b;
  b.address = 0x0000123456789ABCull;
  b.stride = 16;
  b.num_records = 100;
  b.format = st::en::Gfx10Format::kGfx10Format32323232Float;
  b.oob = BufferOob::kStructured;
  return b;
}

void test_buffer() {
  BufferDescriptor d;
  CHECK(buffer_descriptor(structured_buffer(), &d));
  CHECK(d.words[0] == 0x56789ABC);
  CHECK(d.words[1] == 0x00101234);   // BASE_ADDRESS_HI 0x1234, STRIDE 16
  CHECK(d.words[2] == 100);
  // DST_SEL XYZW 0xFAC, FORMAT 77, RESOURCE_LEVEL 1, OOB_SELECT 1, TYPE 0.
  CHECK(d.words[3] == 0x1104DFAC);

  BufferDescriptorSetup raw;
  raw.address = 0xFFFFFFFFFFFFull;
  raw.num_records = 0xFFFFFFFF;
  raw.swizzle = {sel::kX, sel::kZero, sel::kZero, sel::kOne};
  raw.oob = BufferOob::kRaw;
  raw.swizzle_enable = true;
  raw.cache_swizzle = true;
  raw.index_stride = 3;
  raw.add_tid = true;
  raw.stride = 0x3FFF;
  CHECK(buffer_descriptor(raw, &d));
  CHECK(d.words[0] == 0xFFFFFFFF && d.words[1] == (0xFFFFu | 0x3FFFu << 16 | 1u << 30 | 1u << 31) && d.words[2] == 0xFFFFFFFF);
  CHECK(d.words[3] == (4u | 0u << 3 | 0u << 6 | 1u << 9 | 3u << 21 | 1u << 23 | 1u << 24 | 3u << 28));

  // Refusals leave the output alone.
  const auto refused = [](BufferDescriptorSetup b) {
    BufferDescriptor out = sentinel<BufferDescriptor>();
    return !buffer_descriptor(b, &out) && untouched(out);
  };
  BufferDescriptorSetup b = structured_buffer();
  b.address = uint64_t{1} << 48;
  CHECK(refused(b));
  b = structured_buffer();
  b.stride = 1u << 14;
  CHECK(refused(b));
  b = structured_buffer();
  b.format = 78;
  CHECK(refused(b));
  b = structured_buffer();
  b.swizzle.y = 2;
  CHECK(refused(b));
  b = structured_buffer();
  b.index_stride = 4;
  CHECK(refused(b));
  b = structured_buffer();
  b.oob = static_cast<BufferOob>(4);
  CHECK(refused(b));
  CHECK(!buffer_descriptor(structured_buffer(), nullptr));

  CHECK(*buffer_records(1000, 16) == 62);
  CHECK(*buffer_records(1000, 0) == 1000);
  CHECK(!buffer_records(uint64_t{1} << 33, 0));
  CHECK(!buffer_records(uint64_t{1} << 36, 16));
  CHECK(*buffer_records((uint64_t{1} << 36) - 16, 16) == 0xFFFFFFFF);
}

ImageDescriptorSetup mipmapped_2d() {
  ImageDescriptorSetup s;
  s.address = 0x0000012345670000ull;
  s.tile_swizzle = 0x15;
  s.format = st::en::Gfx10Format::kGfx10Format8888Unorm;
  s.type = ImageType::k2D;
  s.width = 1920;
  s.height = 1080;
  s.levels = 4;
  s.base_level = 1;
  s.last_level = 3;
  s.min_lod = 0x180;   // 1.5
  s.sw_mode = 27;      // 64 KiB R_X
  return s;
}

void test_image() {
  ImageDescriptor d;
  CHECK(image_descriptor(mipmapped_2d(), &d));
  CHECK(d.words[0] == 0x23456715);   // address >> 8 | tile swizzle
  CHECK(d.words[1] == 0xC3818001);   // BASE_ADDRESS_HI 1, MIN_LOD 0x180, FORMAT 56, WIDTH_LO 3
  CHECK(d.words[2] == 0x810DC1DF);   // WIDTH_HI 0x1DF, HEIGHT 1079, RESOURCE_LEVEL
  CHECK(d.words[3] == 0x91B31FAC);   // XYZW, BASE_LEVEL 1, LAST_LEVEL 3, SW_MODE 27, TYPE 2D
  CHECK(d.words[4] == 0);
  CHECK(d.words[5] == 0x00400030);   // MAX_MIP 3, PERF_MOD 4
  CHECK(d.words[6] == 0 && d.words[7] == 0);

  // DCC: the metadata address with the tile swizzle limited to the alignment.
  ImageDescriptorSetup dcc = mipmapped_2d();
  dcc.metadata = ImageMetadata::kDcc;
  dcc.metadata_address = 0x0000012345680000ull;
  dcc.metadata_alignment = 0x10000;
  dcc.dcc_max_compressed_block = 1;
  dcc.alpha_is_on_msb = true;
  dcc.metadata_pipe_aligned = true;
  CHECK(image_descriptor(dcc, &d));
  CHECK(d.words[6] == 0x156B0000);
  CHECK(d.words[7] == 0x01234568);
  dcc.metadata_alignment = 0x1000;   // the swizzle keeps only 0x500
  CHECK(image_descriptor(dcc, &d));
  CHECK((d.words[6] >> 24) == 0x05 && d.words[7] == 0x01234568);
  dcc.metadata_alignment = 256;      // nothing of the swizzle fits
  CHECK(image_descriptor(dcc, &d));
  CHECK((d.words[6] >> 24) == 0x00);
  dcc.dcc_max_compressed_block = 2;
  CHECK(image_descriptor(dcc, &d));
  CHECK(((d.words[6] >> 17) & 3) == 2 && ((d.words[6] >> 15) & 3) == 2);

  // Texture-compatible HTILE on a depth image kept at upgraded precision.
  ImageDescriptorSetup depth;
  depth.address = 0x40000000;
  depth.format = st::en::Gfx10Format::kGfx10Format32Float;
  depth.upgraded_depth = true;
  depth.width = 256;
  depth.height = 256;
  depth.sw_mode = 24;   // 64 KiB Z_X
  depth.metadata = ImageMetadata::kHtile;
  depth.metadata_address = 0x40100000;
  depth.metadata_alignment = 0x10000;
  CHECK(image_descriptor(depth, &d));
  CHECK(((d.words[1] >> 20) & 0x1FF) == st::en::Gfx10Format::kGfx10Format32FloatClamp);
  CHECK(d.words[6] == (1u << 21));   // COMPRESSION_EN, address bits 15:8 zero, no DCC block fields
  CHECK(d.words[7] == 0x4010);
  depth.upgraded_depth = false;
  CHECK(image_descriptor(depth, &d));
  CHECK(((d.words[1] >> 20) & 0x1FF) == st::en::Gfx10Format::kGfx10Format32Float);
  depth.upgraded_depth = true;
  depth.format = st::en::Gfx10Format::kGfx10Format16Unorm;   // only 32-bit float is upgraded
  CHECK(image_descriptor(depth, &d));
  CHECK(((d.words[1] >> 20) & 0x1FF) == st::en::Gfx10Format::kGfx10Format16Unorm);

  // Multisampled: BASE_LEVEL 0, LAST_LEVEL = MAX_MIP = log2(samples), whatever the view asked.
  ImageDescriptorSetup msaa = mipmapped_2d();
  msaa.type = ImageType::k2DMsaaArray;
  msaa.samples_log2 = 2;
  msaa.levels = 1;
  msaa.base_level = 5;
  msaa.last_level = 9;
  msaa.first_layer = 2;
  msaa.last_layer = 9;
  CHECK(image_descriptor(msaa, &d));
  CHECK(((d.words[3] >> 12) & 0xF) == 0 && ((d.words[3] >> 16) & 0xF) == 2 && (d.words[3] >> 28) == 15);
  CHECK(((d.words[5] >> 4) & 0xF) == 2);
  CHECK(d.words[4] == (9u | 2u << 16));

  // 3D: DEPTH = depth - 1, ARRAY_PITCH for a 2D-array view of the slices.
  ImageDescriptorSetup volume = mipmapped_2d();
  volume.type = ImageType::k3D;
  volume.depth = 64;
  volume.array_pitch = true;
  CHECK(image_descriptor(volume, &d));
  CHECK(d.words[4] == 63 && (d.words[5] & 0xF) == 1 && (d.words[3] >> 28) == 10);
  volume.depth = 8192;
  CHECK(image_descriptor(volume, &d));
  CHECK(d.words[4] == 8191);

  // Field edges: the largest image.
  ImageDescriptorSetup big = mipmapped_2d();
  big.width = 16384;
  big.height = 16384;
  big.type = ImageType::k2DArray;
  big.first_layer = 8191;
  big.last_layer = 8191;
  big.levels = 16;
  big.base_level = 0;
  big.last_level = 15;
  big.min_lod = 0x5000;   // held to the 12-bit field
  CHECK(image_descriptor(big, &d));
  CHECK((d.words[1] >> 30) == 3 && (d.words[2] & 0xFFF) == 0xFFF && ((d.words[2] >> 14) & 0x3FFF) == 0x3FFF);
  CHECK(((d.words[1] >> 8) & 0xFFF) == 0xFFF);
  CHECK(d.words[4] == (8191u | 8191u << 16) && ((d.words[5] >> 4) & 0xF) == 15);
  ImageDescriptorSetup tiny = mipmapped_2d();
  tiny.width = 1;
  tiny.height = 1;
  tiny.type = ImageType::k1D;
  CHECK(image_descriptor(tiny, &d));
  CHECK((d.words[1] >> 30) == 0 && (d.words[2] & 0x0FFFFFFF) == 0 && (d.words[3] >> 28) == 8);

  // Refusals.
  const auto refused = [](const ImageDescriptorSetup& s) {
    ImageDescriptor out = sentinel<ImageDescriptor>();
    return !image_descriptor(s, &out) && untouched(out);
  };
  ImageDescriptorSetup s = mipmapped_2d();
  s.address += 0x80;
  CHECK(refused(s));
  s = mipmapped_2d();
  s.address = uint64_t{1} << 48;
  CHECK(refused(s));
  s = mipmapped_2d();
  s.address = 0x100;   // address bit 8 under the swizzle bit 0
  s.tile_swizzle = 1;
  CHECK(refused(s));
  s = mipmapped_2d();
  s.tile_swizzle = 0x100;
  CHECK(refused(s));
  s = mipmapped_2d();
  s.width = 0;
  CHECK(refused(s));
  s = mipmapped_2d();
  s.width = 16385;
  CHECK(refused(s));
  s = mipmapped_2d();
  s.height = 16385;
  CHECK(refused(s));
  s = mipmapped_2d();
  s.height = 0;
  CHECK(refused(s));
  s = mipmapped_2d();
  s.last_layer = 8192;
  s.first_layer = 0;
  CHECK(refused(s));
  s = mipmapped_2d();
  s.first_layer = 3;
  s.last_layer = 2;
  CHECK(refused(s));
  s = mipmapped_2d();
  s.type = ImageType::k3D;
  s.depth = 8193;
  CHECK(refused(s));
  s.depth = 0;
  CHECK(refused(s));
  s = mipmapped_2d();
  s.levels = 17;
  CHECK(refused(s));
  s = mipmapped_2d();
  s.levels = 0;
  CHECK(refused(s));
  s = mipmapped_2d();
  s.last_level = 4;   // levels 4: 0..3
  CHECK(refused(s));
  s = mipmapped_2d();
  s.base_level = 3;
  s.last_level = 2;
  CHECK(refused(s));
  s = mipmapped_2d();
  s.sw_mode = 12;
  CHECK(refused(s));
  s.sw_mode = 32;
  CHECK(refused(s));
  s = mipmapped_2d();
  s.swizzle.w = 3;
  CHECK(refused(s));
  s = mipmapped_2d();
  s.bc_swizzle = 6;
  CHECK(refused(s));
  s = mipmapped_2d();
  s.format = 512;
  CHECK(refused(s));
  s = mipmapped_2d();
  s.type = static_cast<ImageType>(7);
  CHECK(refused(s));
  s.type = static_cast<ImageType>(16);
  CHECK(refused(s));
  s = mipmapped_2d();
  s.samples_log2 = 1;   // samples on a non-MSAA type
  CHECK(refused(s));
  s = msaa;
  s.samples_log2 = 0;   // an MSAA type without samples
  CHECK(refused(s));
  s = msaa;
  s.samples_log2 = 5;
  CHECK(refused(s));
  s = msaa;
  s.levels = 2;
  CHECK(refused(s));
  s = dcc;
  s.dcc_max_compressed_block = 3;
  CHECK(refused(s));
  s = dcc;
  s.metadata_alignment = 0x300;
  CHECK(refused(s));
  s = dcc;
  s.metadata_alignment = 128;
  CHECK(refused(s));
  s = dcc;
  s.metadata_alignment = 0;
  CHECK(refused(s));
  s = dcc;
  s.metadata_address += 4;
  CHECK(refused(s));
  s = dcc;
  s.metadata_address = uint64_t{1} << 48;
  CHECK(refused(s));
  CHECK(!image_descriptor(mipmapped_2d(), nullptr));
}

void test_fmask() {
  namespace f = st::en::Gfx10Format;
  CHECK(*fmask_format(1, 0) == f::kGfx10FormatFmask8S2F1 && *fmask_format(1, 1) == f::kGfx10FormatFmask8S2F2);
  CHECK(*fmask_format(2, 0) == f::kGfx10FormatFmask8S4F1 && *fmask_format(2, 1) == f::kGfx10FormatFmask8S4F2 &&
        *fmask_format(2, 2) == f::kGfx10FormatFmask8S4F4);
  CHECK(*fmask_format(3, 0) == f::kGfx10FormatFmask8S8F1 && *fmask_format(3, 1) == f::kGfx10FormatFmask16S8F2 &&
        *fmask_format(3, 2) == f::kGfx10FormatFmask32S8F4 && *fmask_format(3, 3) == f::kGfx10FormatFmask32S8F8);
  CHECK(*fmask_format(4, 0) == f::kGfx10FormatFmask16S16F1 && *fmask_format(4, 1) == f::kGfx10FormatFmask32S16F2 &&
        *fmask_format(4, 2) == f::kGfx10FormatFmask64S16F4 && *fmask_format(4, 3) == f::kGfx10FormatFmask64S16F8);
  uint32_t valid = 0;
  for (uint32_t s = 0; s < 8; ++s) {
    for (uint32_t frag = 0; frag < 8; ++frag) valid += fmask_format(s, frag).has_value();
  }
  CHECK(valid == 13);
  CHECK(!fmask_format(0, 0) && !fmask_format(1, 2) && !fmask_format(2, 3) && !fmask_format(4, 4) && !fmask_format(5, 0));

  FmaskDescriptorSetup s;
  s.address = 0x12340000;
  s.sw_mode = 25;
  s.width = 800;
  s.height = 600;
  s.samples_log2 = 3;
  s.fragments_log2 = 2;
  ImageDescriptor d;
  CHECK(fmask_descriptor(s, &d));
  CHECK(d.words[0] == 0x123400);
  CHECK(d.words[1] == (165u << 20 | ((800u - 1) & 3) << 30));
  CHECK(d.words[2] == (((800u - 1) >> 2) | (600u - 1) << 14 | 1u << 31));
  CHECK(d.words[3] == 0x91900924);   // XXXX, levels 0, SW_MODE 25, TYPE 2D
  CHECK(d.words[5] == 0x00400000 && d.words[6] == 0 && d.words[7] == 0);
  s.array = true;
  s.first_layer = 1;
  s.last_layer = 5;
  CHECK(fmask_descriptor(s, &d));
  CHECK((d.words[3] >> 28) == 13 && d.words[4] == (5u | 1u << 16));
  ImageDescriptor out = sentinel<ImageDescriptor>();
  s.fragments_log2 = 4;
  CHECK(!fmask_descriptor(s, &out) && untouched(out));
  s.fragments_log2 = 0;
  s.sw_mode = 13;
  CHECK(!fmask_descriptor(s, &out) && untouched(out));
}

SamplerSetup aniso_sampler() {
  SamplerSetup s;
  s.wrap_x = wrap::kRepeat;
  s.wrap_y = wrap::kClampLastTexel;
  s.wrap_z = wrap::kClampBorder;
  s.max_aniso_log2 = 4;
  s.depth_compare = st::en::CompareFrag::kFragLequal;
  s.mag_filter = TexFilter::kLinear;
  s.min_filter = TexFilter::kLinear;
  s.mip_filter = MipFilter::kLinear;
  s.min_lod = 0;
  s.max_lod = 1000;
  s.lod_bias = -256;
  s.border_color = BorderColor::kOpaqueWhite;
  return s;
}

void test_sampler() {
  SamplerDescriptor d;
  CHECK(sampler_descriptor(aniso_sampler(), &d));
  CHECK(d.words[0] == 0x3990);
  CHECK(d.words[1] == 0x003E8000);
  CHECK(d.words[2] == 0x08F03F00);   // bias -1.0, both XY filters ANISO_BILINEAR, MIP linear
  CHECK(d.words[3] == 0x80000000);

  // Without anisotropy the plain filters stay.
  SamplerSetup plain = aniso_sampler();
  plain.max_aniso_log2 = 0;
  plain.min_filter = TexFilter::kPoint;
  CHECK(sampler_descriptor(plain, &d));
  CHECK(((d.words[2] >> 20) & 3) == 1 && ((d.words[2] >> 22) & 3) == 0 && ((d.words[0] >> 9) & 7) == 0);
  // Anisotropic point filtering.
  plain.max_aniso_log2 = 1;
  CHECK(sampler_descriptor(plain, &d));
  CHECK(((d.words[2] >> 20) & 3) == kXyFilterAnisoBilinear && ((d.words[2] >> 22) & 3) == kXyFilterAnisoPoint);

  // Every remaining field at its widest.
  SamplerSetup all;
  all.wrap_x = all.wrap_y = all.wrap_z = wrap::kMirrorOnceBorder;
  all.unnormalized = all.trunc_coord = all.disable_cube_wrap = all.force_degamma = all.skip_degamma = all.mc_coord_trunc = true;
  all.aniso_threshold = 7;
  all.aniso_bias = 63;
  all.depth_compare = 7;
  all.reduction = ReductionMode::kMax;
  all.lod_bias_sec = 63;
  all.perf_mip = 15;
  all.perf_z = 15;
  all.z_filter = MipFilter::kLinear;
  all.mip_point_preclamp = all.aniso_override = all.blend_zero_prt = true;
  all.border_color = BorderColor::kTable;
  all.border_color_index = 4095;
  all.min_lod = 0xFFF;
  all.max_lod = 0xFFF;
  CHECK(sampler_descriptor(all, &d));
  CHECK(d.words[0] == (0x1FFu | 0u << 9 | 7u << 12 | 1u << 15 | 7u << 16 | 1u << 19 | 1u << 20 | 63u << 21 | 1u << 27 | 1u << 28 |
                       2u << 29 | 1u << 31));
  CHECK(d.words[1] == (0xFFFu | 0xFFFu << 12 | 15u << 24 | 15u << 28));
  CHECK(d.words[2] == (63u << 14 | 2u << 24 | 1u << 28 | 1u << 29 | 1u << 30));
  CHECK(d.words[3] == (4095u | 3u << 30));

  // LOD clamps.
  CHECK(sampler_lod(-5) == 0 && sampler_lod(5000) == 0xFFF && sampler_lod(0x123) == 0x123);
  CHECK(sampler_lod_bias(-100000) == 0x2000 && sampler_lod_bias(100000) == 0x1FFF && sampler_lod_bias(-1) == 0x3FFF);
  CHECK(sampler_lod_bias(0) == 0 && sampler_lod_bias(16 * 256) == 0x1000);

  const auto refused = [](const SamplerSetup& s) {
    SamplerDescriptor out = sentinel<SamplerDescriptor>();
    return !sampler_descriptor(s, &out) && untouched(out);
  };
  SamplerSetup s = aniso_sampler();
  s.wrap_x = 8;
  CHECK(refused(s));
  s = aniso_sampler();
  s.wrap_z = 9;
  CHECK(refused(s));
  s = aniso_sampler();
  s.max_aniso_log2 = 5;
  CHECK(refused(s));
  s = aniso_sampler();
  s.depth_compare = 8;
  CHECK(refused(s));
  s = aniso_sampler();
  s.border_color_index = 1;   // an index without the table type
  CHECK(refused(s));
  s.border_color = BorderColor::kTable;
  s.border_color_index = 4096;
  CHECK(refused(s));
  s = aniso_sampler();
  s.aniso_bias = 64;
  CHECK(refused(s));
  s = aniso_sampler();
  s.aniso_threshold = 8;
  CHECK(refused(s));
  s = aniso_sampler();
  s.perf_mip = 16;
  CHECK(refused(s));
  s = aniso_sampler();
  s.lod_bias_sec = 64;
  CHECK(refused(s));
  s = aniso_sampler();
  s.mag_filter = static_cast<TexFilter>(2);
  CHECK(refused(s));
  s = aniso_sampler();
  s.mip_filter = static_cast<MipFilter>(3);
  CHECK(refused(s));
  s = aniso_sampler();
  s.reduction = static_cast<ReductionMode>(3);
  CHECK(refused(s));
  s = aniso_sampler();
  s.border_color = static_cast<BorderColor>(4);
  CHECK(refused(s));
  CHECK(!sampler_descriptor(aniso_sampler(), nullptr));
}

}  // namespace

int main() {
  test_selects();
  test_buffer();
  test_image();
  test_fmask();
  test_sampler();
  if (g_failed != 0) {
    printf("AmdNavi1xDescriptorsTest: %d checks failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi1xDescriptorsTest: all checks passed\n");
  return 0;
}
