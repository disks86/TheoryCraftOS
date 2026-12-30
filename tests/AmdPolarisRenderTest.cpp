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
// Host test of the GFX8 descriptors (VolcanicIslandsPolaris.Descriptors.md sections 1 to 6) and of the rendering and compute encoders
// (VolcanicIslandsPolaris.md 11.2 to 11.5): every descriptor word against the companion's tables with the expected values worked out by hand
// from the Registers companion's field positions, the format table's coverage, the refusals; the preamble's registers, the draw, indirect,
// dispatch and DMA packets word by word, the chip quirks of 16.3, and a writer that runs out of room at every point (nothing partial kept).
#include <stdio.h>
#include <atomic>
#include <map>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisDescriptors.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisGfxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisRender.hpp"

using namespace hardware::amd_polaris;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

struct Buffer {
  std::vector<uint32_t> words;
  AmdPolarisCommandWriter writer;
  explicit Buffer(size_t n = 4096) : words(n, 0x5A5A5A5A), writer(ArrayView<uint32_t>(words.data(), words.size())) {}
};

void expect_words(ArrayView<const uint32_t> got, std::initializer_list<uint32_t> expected, int line) {
  if (got.size() != expected.size()) {
    printf("FAILED line %d: %llu words, expected %zu\n", line, (unsigned long long)got.size(), expected.size());
    ++g_failed;
    return;
  }
  size_t i = 0;
  for (const uint32_t want : expected) {
    if (got[i] != want) {
      printf("FAILED line %d: word %zu = 0x%08x, expected 0x%08x\n", line, i, got[i], want);
      ++g_failed;
    }
    ++i;
  }
}
#define EXPECT_WORDS(view, ...) expect_words(view, {__VA_ARGS__}, __LINE__)

template <typename F>
void check_all_sizes(F build, int line) {
  Buffer big;
  if (!build(big.writer) || !big.writer.ok()) {
    printf("FAILED line %d: the full build failed\n", line);
    ++g_failed;
    return;
  }
  const uint64_t full = big.writer.size();
  for (uint64_t n = 0; n < full; ++n) {
    std::vector<uint32_t> words(n + 1, 0x77777777);
    AmdPolarisCommandWriter writer(ArrayView<uint32_t>(words.data(), n));
    const bool ok = build(writer);
    if (ok || writer.ok() || writer.size() != 0 || words[n] != 0x77777777) {
      printf("FAILED line %d: room %llu: ok %d, writer ok %d, kept %llu\n", line, (unsigned long long)n, ok, writer.ok(),
             (unsigned long long)writer.size());
      ++g_failed;
    }
  }
}
#define CHECK_ALL_SIZES(build) check_all_sizes(build, __LINE__)

// The register writes of a PM4 stream (SET_CONFIG/CONTEXT/SH/UCONFIG_REG), with the header bit 1 of each SH write.
struct Registers {
  std::map<uint32_t, uint32_t> values;
  std::map<uint32_t, bool> compute;
  std::vector<uint32_t> opcodes;
  bool well_formed = true;
};
Registers parse(ArrayView<const uint32_t> words) {
  Registers r;
  uint64_t i = 0;
  while (i < words.size()) {
    const uint32_t header = words[i];
    if ((header >> 30) != 3) {
      r.well_formed = false;
      return r;
    }
    const uint32_t op = (header >> 8) & 0xFF, count = ((header >> 16) & 0x3FFF) + 1;
    if (i + 1 + count > words.size()) {
      r.well_formed = false;
      return r;
    }
    r.opcodes.push_back(op);
    uint32_t base = 0;
    switch (op) {
      case 0x68: base = 0x2000; break;
      case 0x69: base = 0xA000; break;
      case 0x76: base = 0x2C00; break;
      case 0x79: base = 0xC000; break;
      default: break;
    }
    if (base != 0) {
      const uint32_t first = base + (words[i + 1] & 0xFFFF);
      for (uint32_t k = 1; k < count; ++k) {
        r.values[first + k - 1] = words[i + 1 + k];
        r.compute[first + k - 1] = (header & 2) != 0;
      }
    }
    i += 1 + count;
  }
  return r;
}

// The engine counts of a chip: the fixed ones, or for Polaris and VegaM a BIOS table with typical counts of the full parts.
GfxConfig gfx_of(Chip c) {
  BiosGfxCounts bios;
  switch (c) {
    case Chip::Polaris10: bios = {4, 1, 4, 8, 9, 8}; break;
    case Chip::Polaris11: bios = {2, 1, 2, 4, 8, 4}; break;
    case Chip::Polaris12: bios = {2, 1, 2, 4, 5, 4}; break;
    default: bios = {4, 1, 4, 16, 6, 16}; break;
  }
  GfxConfig config;
  if (!gfx_config(chip_info(c), &bios, &config)) {
    printf("FAILED: no GFX configuration for %s\n", chip_info(c).name);
    ++g_failed;
  }
  return config;
}

// ------------------------------------------------------------------------------------------------------------------- descriptors

void test_formats() {
  for (uint32_t i = 0; i < kPolarisFormatCount; ++i) {
    const PolarisFormatInfo& info = format_info(static_cast<PolarisFormat>(i));
    CHECK_EQ(static_cast<uint32_t>(info.format), i);
    CHECK(info.img_data != 0);              // every format has an image form
    CHECK(info.block_bytes != 0);
    CHECK(info.block_dim == 1 || info.block_dim == 4);
    CHECK((info.kind == FormatClass::Compressed) == (info.block_dim == 4));
    CHECK(info.channels >= 1 && info.channels <= 4);
    // Render targets are the plain colour formats (4.3); depth targets carry a ZFormat.
    if (info.cb_format != 0) CHECK(info.kind == FormatClass::Color);
    CHECK((info.z_format != 0) == (info.kind == FormatClass::Depth || info.kind == FormatClass::DepthStencil));
  }
  using namespace gfx3d;
  const PolarisFormatInfo& rgba = format_info(PolarisFormat::R8G8B8A8Unorm);
  CHECK_EQ(rgba.img_data, IMG_DATA_FORMAT::IMG_DATA_FORMAT_8_8_8_8);
  CHECK_EQ(rgba.cb_format, ColorFormat::COLOR_8_8_8_8);
  CHECK_EQ(rgba.cb_swap, SurfaceSwap::SWAP_STD);
  CHECK(rgba.alpha_on_msb);
  const PolarisFormatInfo& bgra = format_info(PolarisFormat::B8G8R8A8Srgb);
  CHECK_EQ(bgra.cb_swap, SurfaceSwap::SWAP_ALT);
  CHECK_EQ(bgra.img_num, IMG_NUM_FORMAT::IMG_NUM_FORMAT_SRGB);
  CHECK_EQ(bgra.cb_number, SurfaceNumber::NUMBER_SRGB);
  CHECK_EQ(format_info(PolarisFormat::B5G6R5Unorm).cb_swap, SurfaceSwap::SWAP_STD_REV);
  // 4.1: the enumeration names list components from the most significant end.
  CHECK_EQ(format_info(PolarisFormat::B5G5R5A1Unorm).img_data, IMG_DATA_FORMAT::IMG_DATA_FORMAT_1_5_5_5);
  CHECK_EQ(format_info(PolarisFormat::A1R5G5B5Unorm).img_data, IMG_DATA_FORMAT::IMG_DATA_FORMAT_5_5_5_1);
  CHECK_EQ(format_info(PolarisFormat::R10G10B10A2Unorm).img_data, IMG_DATA_FORMAT::IMG_DATA_FORMAT_2_10_10_10);
  CHECK_EQ(format_info(PolarisFormat::R11G11B10Float).img_data, IMG_DATA_FORMAT::IMG_DATA_FORMAT_10_11_11);
  CHECK_EQ(format_info(PolarisFormat::R9G9B9E5Float).img_data, IMG_DATA_FORMAT::IMG_DATA_FORMAT_5_9_9_9);
  CHECK_EQ(format_info(PolarisFormat::D24UnormS8Uint).img_data, IMG_DATA_FORMAT::IMG_DATA_FORMAT_8_24);
  CHECK_EQ(format_info(PolarisFormat::D32FloatS8Uint).img_data, IMG_DATA_FORMAT::IMG_DATA_FORMAT_X24_8_32);
  CHECK_EQ(format_info(PolarisFormat::D32Float).z_format, ZFormat::Z_32_FLOAT);
  CHECK_EQ(format_info(PolarisFormat::D16Unorm).z_format, ZFormat::Z_16);
  CHECK_EQ(format_info(PolarisFormat::Bc6hSfloat).img_num, IMG_NUM_FORMAT::IMG_NUM_FORMAT_SNORM);
  CHECK(!format_renderable(PolarisFormat::R32G32B32Float));   // 4.1: sampling only
  CHECK(!format_renderable(PolarisFormat::Bc1Unorm));
  CHECK(format_renderable(PolarisFormat::R16G16B16A16Float));
  // Carrizo rejects the UINT forms of the small packed formats only; every chip samples the UNORM ones.
  CHECK(format_sampled_on(Chip::Carrizo, PolarisFormat::B4G4R4A4Unorm));
  CHECK(format_sampled_on(Chip::Polaris10, PolarisFormat::Bc7Srgb));
  // Buffer forms (4.2).
  uint32_t data = 0, number = 0;
  CHECK(buffer_format(PolarisFormat::R32G32B32Float, &data, &number));
  CHECK_EQ(data, BUF_DATA_FORMAT::BUF_DATA_FORMAT_32_32_32);
  CHECK_EQ(number, BUF_NUM_FORMAT::BUF_NUM_FORMAT_FLOAT);
  CHECK(buffer_format(PolarisFormat::R10G10B10A2Unorm, &data, &number));
  CHECK_EQ(data, BUF_DATA_FORMAT::BUF_DATA_FORMAT_2_10_10_10);
  CHECK(!buffer_format(PolarisFormat::Bc1Unorm, &data, &number));
  CHECK(!buffer_format(PolarisFormat::B5G6R5Unorm, &data, &number));
  // Out-of-range enumerators fall back to the first row rather than reading past the table.
  CHECK_EQ(static_cast<uint32_t>(format_info(static_cast<PolarisFormat>(200)).format), 0u);
}

void test_image_descriptor() {
  uint32_t d[8] = {};
  ImageDescriptorArgs a;
  a.address = 0x01AB12345600ull;
  a.width = 64;
  a.height = 32;
  CHECK(image_descriptor(a, ArrayView<uint32_t>(d, 8)) == DescriptorResult::Ok);
  // word 0: VA >> 8; 1: VA >> 40, DATA_FORMAT 10 << 20; 2: 63, 31 << 14, PERF_MOD 4 << 28; 3: X Y Z W, TILING_INDEX 8 << 20, TYPE 9 << 28;
  // 4: PITCH 63 << 13.
  EXPECT_WORDS(ArrayView<const uint32_t>(d, 8), 0xAB123456u, 0x00A00001u, 0x4007C03Fu, 0x90800FACu, 0x0007E000u, 0, 0, 0);

  // BGRA: the format's swizzle (Z Y X W) under the identity view; a view swizzle R001 composes on top.
  a.format = PolarisFormat::B8G8R8A8Unorm;
  CHECK(image_descriptor(a, ArrayView<uint32_t>(d, 8)) == DescriptorResult::Ok);
  CHECK_EQ(d[3] & 0xFFF, 6u | 5u << 3 | 4u << 6 | 7u << 9);
  a.dst_sel[1] = 0;
  a.dst_sel[2] = 0;
  a.dst_sel[3] = 1;
  CHECK(image_descriptor(a, ArrayView<uint32_t>(d, 8)) == DescriptorResult::Ok);
  CHECK_EQ(d[3] & 0xFFF, 6u | 1u << 9);

  // Mip levels, a view of levels 1..5, a min LOD of 2.5 (clamped at 15), DCC metadata with a swizzle.
  ImageDescriptorArgs m;
  m.address = 0x100000;
  m.tile_swizzle = 0x3;
  m.width = 256;
  m.height = 256;
  m.mip_levels = 9;
  m.base_level = 1;
  m.last_level = 5;
  m.min_lod_4_8 = 0x280;
  m.tiling_index = 14;
  m.compression = true;
  m.metadata_address = 0x200000;
  m.metadata_swizzle = 0x10;
  CHECK(image_descriptor(m, ArrayView<uint32_t>(d, 8)) == DescriptorResult::Ok);
  CHECK_EQ(d[0], 0x1003u);
  CHECK_EQ(d[1], 0x280u << 8 | 10u << 20);
  CHECK_EQ(d[3], 0xFACu | 1u << 12 | 5u << 16 | 14u << 20 | 1u << 25 | 9u << 28);
  CHECK_EQ(d[6], 1u << 21 | 1u << 22);   // COMPRESSION_EN, ALPHA_IS_ON_MSB
  CHECK_EQ(d[7], 0x2010u);
  m.min_lod_4_8 = 0x5000;
  CHECK(image_descriptor(m, ArrayView<uint32_t>(d, 8)) == DescriptorResult::Ok);
  CHECK_EQ((d[1] >> 8) & 0xFFF, 0xF00u);
  // A two-channel format under DCC: alpha is not on the MSB.
  m.format = PolarisFormat::R16G16Float;
  CHECK(image_descriptor(m, ArrayView<uint32_t>(d, 8)) == DescriptorResult::Ok);
  CHECK_EQ(d[6], 1u << 21);

  // MSAA: the level fields carry log2(samples).
  ImageDescriptorArgs s;
  s.address = 0x400000;
  s.width = 128;
  s.height = 128;
  s.type = gfx3d::SQ_RSRC_IMG_TYPE::SQ_RSRC_IMG_2D_MSAA;
  s.samples = 8;
  CHECK(image_descriptor(s, ArrayView<uint32_t>(d, 8)) == DescriptorResult::Ok);
  CHECK_EQ((d[3] >> 12) & 0xFF, 3u << 4);
  s.samples = 3;
  CHECK(image_descriptor(s, ArrayView<uint32_t>(d, 8)) == DescriptorResult::BadArgument);

  // A 2D array view of layers 2..5 of 6, and a block-compressed pitch.
  ImageDescriptorArgs arr;
  arr.address = 0x800000;
  arr.type = gfx3d::SQ_RSRC_IMG_TYPE::SQ_RSRC_IMG_2D_ARRAY;
  arr.width = 30;
  arr.height = 30;
  arr.depth = 6;
  arr.base_array = 2;
  arr.last_array = 5;
  arr.format = PolarisFormat::Bc1Unorm;
  CHECK(image_descriptor(arr, ArrayView<uint32_t>(d, 8)) == DescriptorResult::Ok);
  CHECK_EQ(d[4], 5u | 31u << 13);       // depth 6 - 1; pitch: 30 rounded up to the 4-texel block, - 1
  CHECK_EQ(d[5], 2u | 5u << 13);
  arr.last_array = 6;
  CHECK(image_descriptor(arr, ArrayView<uint32_t>(d, 8)) == DescriptorResult::BadArgument);

  // Refusals.
  ImageDescriptorArgs bad = a;
  bad.address = 0x1080;
  CHECK(image_descriptor(bad, ArrayView<uint32_t>(d, 8)) == DescriptorResult::BadAddress);
  bad = a;
  bad.address = uint64_t{1} << 48;
  CHECK(image_descriptor(bad, ArrayView<uint32_t>(d, 8)) == DescriptorResult::BadAddress);
  bad = a;
  bad.width = 16385;
  CHECK(image_descriptor(bad, ArrayView<uint32_t>(d, 8)) == DescriptorResult::BadSize);
  bad = a;
  bad.width = 0;
  CHECK(image_descriptor(bad, ArrayView<uint32_t>(d, 8)) == DescriptorResult::BadSize);
  bad = a;
  bad.pitch = 32;   // narrower than the width
  CHECK(image_descriptor(bad, ArrayView<uint32_t>(d, 8)) == DescriptorResult::BadSize);
  bad = a;
  bad.compression = true;   // without metadata
  CHECK(image_descriptor(bad, ArrayView<uint32_t>(d, 8)) == DescriptorResult::BadArgument);
  bad = a;
  bad.dst_sel[0] = 2;
  CHECK(image_descriptor(bad, ArrayView<uint32_t>(d, 8)) == DescriptorResult::BadArgument);
  bad = a;
  bad.last_level = 1;   // beyond mip_levels
  CHECK(image_descriptor(bad, ArrayView<uint32_t>(d, 8)) == DescriptorResult::BadArgument);
  bad = a;
  bad.type = 3;
  CHECK(image_descriptor(bad, ArrayView<uint32_t>(d, 8)) == DescriptorResult::BadArgument);
  bad = a;
  bad.format = static_cast<PolarisFormat>(kPolarisFormatCount);
  CHECK(image_descriptor(bad, ArrayView<uint32_t>(d, 8)) == DescriptorResult::BadFormat);
  CHECK(image_descriptor(a, ArrayView<uint32_t>(d, 7)) == DescriptorResult::BadSize);
}

void test_fmask_descriptor() {
  using namespace gfx3d;
  CHECK_EQ(fmask_data_format(4, 4), IMG_DATA_FORMAT::IMG_DATA_FORMAT_FMASK8_S4_F4);
  CHECK_EQ(fmask_data_format(16, 8), IMG_DATA_FORMAT::IMG_DATA_FORMAT_FMASK64_S16_F8);
  CHECK_EQ(fmask_data_format(4, 8), 0u);
  CHECK_EQ(fmask_bits(2, 1), 8u);
  CHECK_EQ(fmask_bits(8, 2), 16u);
  CHECK_EQ(fmask_bits(8, 8), 32u);
  CHECK_EQ(fmask_bits(16, 4), 64u);
  CHECK_EQ(fmask_bits(3, 1), 0u);
  uint32_t d[8] = {};
  FmaskDescriptorArgs f;
  f.address = 0x300000;
  f.samples = 8;
  f.fragments = 4;
  f.width = 100;
  f.height = 50;
  f.pitch = 128;
  f.tiling_index = 3;
  f.cmask_compatible = true;
  f.cmask_address = 0x500000;
  CHECK(fmask_descriptor(f, ArrayView<uint32_t>(d, 8)) == DescriptorResult::Ok);
  EXPECT_WORDS(ArrayView<const uint32_t>(d, 8), 0x3000u, 53u << 20 | 4u << 26, 99u | 49u << 14, 4u | 3u << 20 | 9u << 28, 127u << 13, 0,
               1u << 21, 0x5000u);
  f.as_integer = true;   // 32 bits per pixel: the 32 UINT view, DST_SEL_X = Y
  CHECK(fmask_descriptor(f, ArrayView<uint32_t>(d, 8)) == DescriptorResult::Ok);
  CHECK_EQ(d[1], 4u << 20 | 4u << 26);
  CHECK_EQ(d[3] & 7, 5u);
  f.fragments = 16;
  CHECK(fmask_descriptor(f, ArrayView<uint32_t>(d, 8)) == DescriptorResult::BadFormat);
  f.fragments = 4;
  f.cmask_address = 0;
  CHECK(fmask_descriptor(f, ArrayView<uint32_t>(d, 8)) == DescriptorResult::BadAddress);
}

void test_sampler() {
  uint32_t d[4] = {};
  SamplerArgs s;
  s.clamp_x = s.clamp_y = s.clamp_z = 2;
  s.max_aniso_ratio = 4;
  s.mag_linear = s.min_linear = true;
  s.mip_filter = 2;
  CHECK(sampler_descriptor(s, ArrayView<uint32_t>(d, 4)) == DescriptorResult::Ok);
  EXPECT_WORDS(ArrayView<const uint32_t>(d, 4), 0x80820892u, 0x0AF00000u, 0xE8F00000u, 0);
  // No anisotropy, a negative bias of 1.0, depth compare LESS, border from the table, non-seamless cubes, no override.
  SamplerArgs c;
  c.compare = true;
  c.compare_func = 1;
  c.lod_bias_4_8 = -256;
  c.border_type = 3;
  c.border_index = 7;
  c.seamless_cube = false;
  c.aniso_single_level = true;
  c.min_lod_4_8 = 0x100;
  c.max_lod_4_8 = 0x9000;   // clamped to 15.0
  CHECK(sampler_descriptor(c, ArrayView<uint32_t>(d, 4)) == DescriptorResult::Ok);
  EXPECT_WORDS(ArrayView<const uint32_t>(d, 4), 1u << 12 | 1u << 28 | 1u << 31, 0x100u | 0xF00u << 12, 0x3F00u | 1u << 29 | 1u << 30,
               7u | 3u << 30);
  c.lod_bias_4_8 = -100000;   // clamped to -16.0
  CHECK(sampler_descriptor(c, ArrayView<uint32_t>(d, 4)) == DescriptorResult::Ok);
  CHECK_EQ(d[2] & 0x3FFF, static_cast<uint32_t>(-4096) & 0x3FFF);
  // Refusals: reduction with comparison, min above max, a ratio beyond 16x.
  c.filter_mode = 1;
  CHECK(sampler_descriptor(c, ArrayView<uint32_t>(d, 4)) == DescriptorResult::BadArgument);
  SamplerArgs r;
  r.min_lod_4_8 = 0x500;
  r.max_lod_4_8 = 0x100;
  CHECK(sampler_descriptor(r, ArrayView<uint32_t>(d, 4)) == DescriptorResult::BadArgument);
  r = SamplerArgs{};
  r.max_aniso_ratio = 5;
  CHECK(sampler_descriptor(r, ArrayView<uint32_t>(d, 4)) == DescriptorResult::BadArgument);
  CHECK(sampler_descriptor(SamplerArgs{}, ArrayView<uint32_t>(d, 3)) == DescriptorResult::BadSize);
  CHECK(sampler_reduction_allowed(PolarisFormat::R32Float, false));
  CHECK(!sampler_reduction_allowed(PolarisFormat::R32Float, true));
  CHECK(!sampler_reduction_allowed(PolarisFormat::R32Uint, false));
  CHECK(!sampler_reduction_allowed(PolarisFormat::R8G8Unorm, false));
}

void test_buffer_descriptor() {
  uint32_t d[4] = {};
  BufferDescriptorArgs b;
  b.address = 0x123456789ABCull;
  b.stride = 16;
  b.num_records = 100;
  b.data_format = 14;
  b.num_format = 7;
  CHECK(buffer_descriptor(b, ArrayView<uint32_t>(d, 4)) == DescriptorResult::Ok);
  EXPECT_WORDS(ArrayView<const uint32_t>(d, 4), 0x56789ABCu, 0x00101234u, 100u, 0x00077FACu);
  // ADD_TID: stride bits 17:14 go into the data-format field.
  BufferDescriptorArgs t = b;
  t.add_tid = true;
  t.data_format = 0;
  t.num_format = 4;
  t.stride = 0x24000;
  CHECK(buffer_descriptor(t, ArrayView<uint32_t>(d, 4)) == DescriptorResult::Ok);
  EXPECT_WORDS(ArrayView<const uint32_t>(d, 4), 0x56789ABCu, 0x00001234u, 100u, 0x0084CFACu);
  t.data_format = 4;
  CHECK(buffer_descriptor(t, ArrayView<uint32_t>(d, 4)) == DescriptorResult::BadArgument);
  b.stride = 1u << 14;
  CHECK(buffer_descriptor(b, ArrayView<uint32_t>(d, 4)) == DescriptorResult::BadSize);
  b.stride = 0;
  b.address = uint64_t{1} << 48;
  CHECK(buffer_descriptor(b, ArrayView<uint32_t>(d, 4)) == DescriptorResult::BadAddress);
  b.address = 0;
  b.data_format = 16;
  CHECK(buffer_descriptor(b, ArrayView<uint32_t>(d, 4)) == DescriptorResult::BadArgument);
}

void test_metadata() {
  CHECK_EQ(dcc_control(4, 1, false), 0x208u);
  CHECK_EQ(dcc_control(1, 4, true), 0x210u);
  CHECK_EQ(dcc_control(2, 2, false), 0x204u);
  CHECK_EQ(dcc_control(1, 1, false), 0x208u);   // single-sampled 1-byte surfaces keep 256 bytes
  CHECK_EQ(dcc_clear_code(0, true, true), kDccClear0000);
  CHECK_EQ(dcc_clear_code(0xF, true, true), kDccClear1111);
  CHECK_EQ(dcc_clear_code(0x8, true, true), kDccClear0001);
  CHECK_EQ(dcc_clear_code(0x7, true, true), kDccClear1110);
  CHECK_EQ(dcc_clear_code(0x1, true, true), kDccClearRegisters);   // mixed colour components
  CHECK_EQ(dcc_clear_code(0x0, false, true), kDccClearRegisters);  // not 0 or 1
  CHECK(dcc_clear_needs_eliminate(kDccClearRegisters));
  CHECK(!dcc_clear_needs_eliminate(kDccClear1111));
  CHECK_EQ(decompress_zplanes(false, 1, false, true), 15u);
  CHECK_EQ(decompress_zplanes(false, 1, false, false), 0u);
  CHECK_EQ(decompress_zplanes(true, 1, false, false), 5u);
  CHECK_EQ(decompress_zplanes(true, 4, false, false), 3u);
  CHECK_EQ(decompress_zplanes(true, 8, false, false), 2u);
  CHECK_EQ(decompress_zplanes(true, 1, true, false), 1u);
  CHECK(!tc_compatible_htile_allowed(chip_info(Chip::Tonga), PolarisFormat::D32Float, true, 1, false));
  CHECK(!tc_compatible_htile_allowed(chip_info(Chip::Topaz), PolarisFormat::D32Float, true, 1, false));
  CHECK(tc_compatible_htile_allowed(chip_info(Chip::Polaris10), PolarisFormat::D32Float, true, 1, false));
  CHECK(!tc_compatible_htile_allowed(chip_info(Chip::Polaris10), PolarisFormat::D16Unorm, true, 1, false));
  CHECK(!tc_compatible_htile_allowed(chip_info(Chip::Polaris10), PolarisFormat::D32Float, false, 1, false));
  CHECK(!tc_compatible_htile_allowed(chip_info(Chip::Fiji), PolarisFormat::D32FloatS8Uint, true, 4, true));
  CHECK(tc_compatible_htile_allowed(chip_info(Chip::Fiji), PolarisFormat::D32FloatS8Uint, true, 1, true));
}

// ------------------------------------------------------------------------------------------------------------------- 11.2

void test_preamble() {
  using namespace gfx3d;
  const Chip chips[] = {Chip::Topaz, Chip::Tonga, Chip::Fiji, Chip::Carrizo, Chip::Stoney, Chip::Polaris10, Chip::Polaris11, Chip::Polaris12,
                        Chip::VegaM};
  for (const Chip c : chips) {
    const ChipInfo& chip = chip_info(c);
    const GfxConfig gfx = gfx_of(c);
    const uint32_t limit = (c == Chip::Carrizo || c == Chip::Stoney) ? 63u : 127u;
    const uint32_t wanted = 4u * gfx.cu_per_sh * gfx.sh_per_se;
    CHECK(wanted != 0);
    CHECK_EQ(offchip_workgroups_per_se(chip, gfx), wanted < limit ? wanted : limit);
    CHECK_EQ(offchip_param(chip, gfx) & 0x1FF, offchip_workgroups_per_se(chip, gfx) * gfx.shader_engines - 1);
    CHECK_EQ((offchip_param(chip, gfx) >> 9) & 3, 0u);   // 8K dwords

    PreambleArgs a;
    a.chip = &chip;
    a.gfx = &gfx;
    a.raster = {0x16000012, 0x2A};
    a.border_color_address = 0x0102'3456'7800ull;
    a.shader_address_hi = 0x80;
    Buffer b;
    CHECK(pm4_graphics_preamble(b.writer, a) == RenderStatus::Ok);
    const auto w = b.writer.written();
    // CONTEXT_CONTROL (update load and shadow), CLEAR_STATE, then the scissor pair.
    CHECK(w.size() > 10);
    EXPECT_WORDS(w.first(10), 0xC0012800u, 0x80000000u, 0x80000000u, 0xC0001200u, 0, 0xC0026900u, 0x90u, 0x80000000u, 0x40004000u,
                 0xC0016900u);
    const Registers r = parse(w);
    CHECK(r.well_formed);
    CHECK_EQ(r.values.at(VGT_HOS_MAX_TESS_LEVEL.kIndex), 0x42800000u);
    CHECK_EQ(r.values.at(TA_BC_BASE_ADDR.kIndex), 0x02345678u);
    CHECK_EQ(r.values.at(TA_BC_BASE_ADDR_HI.kIndex), 0x01u);
    CHECK_EQ(r.values.at(PA_SU_LINE_STIPPLE_VALUE.kIndex), 0u);
    CHECK_EQ(r.values.at(PA_SC_LINE_STIPPLE_STATE.kIndex), 0u);
    CHECK_EQ(r.values.at(SPI_SHADER_PGM_RSRC3_PS.kIndex), 0x3FFFFFu);
    CHECK_EQ(r.values.at(PA_SC_RASTER_CONFIG.kIndex), 0x16000012u);
    CHECK_EQ(r.values.at(PA_SC_RASTER_CONFIG_1.kIndex), 0x2Au);
    CHECK_EQ(r.values.at(VGT_GS_PER_ES.kIndex), 128u);
    CHECK_EQ(r.values.at(VGT_ES_PER_GS.kIndex), 0x40u);
    CHECK_EQ(r.values.at(VGT_MAX_VTX_INDX.kIndex), 0xFFFFFFFFu);
    CHECK_EQ(r.values.at(VGT_MIN_VTX_INDX.kIndex), 0u);
    CHECK_EQ(r.values.at(VGT_INDX_OFFSET.kIndex), 0u);
    CHECK_EQ(r.values.at(SPI_SHADER_PGM_HI_LS.kIndex), 0x80u);
    CHECK_EQ(r.values.at(SPI_SHADER_PGM_RSRC3_LS.kIndex), 0x3FFFFFu);
    CHECK_EQ(r.values.at(SPI_SHADER_PGM_RSRC3_ES.kIndex), 0x3FFFFFu);
    CHECK_EQ(r.values.at(SPI_SHADER_PGM_RSRC3_HS.kIndex), 0x3Fu);
    CHECK_EQ(r.values.at(VGT_GS_ONCHIP_CNTL.kIndex), 64u | 4u << 11);
    CHECK_EQ(r.values.at(VGT_TESS_DISTRIBUTION.kIndex), 32u | 11u << 8 | 11u << 16 | 16u << 24);
    CHECK_EQ(r.values.at(VGT_INSTANCE_STEP_RATE_0.kIndex), 1u);
    CHECK_EQ(r.values.at(VGT_HS_OFFCHIP_PARAM.kIndex), offchip_param(chip, gfx));
    CHECK_ALL_SIZES([&](AmdPolarisCommandWriter& writer) { return pm4_graphics_preamble(writer, a) == RenderStatus::Ok; });
  }
  // A masked CU set reaches the three RSRC3 registers.
  PreambleArgs m;
  const GfxConfig p11 = gfx_of(Chip::Polaris11);
  m.chip = &chip_info(Chip::Polaris11);
  m.gfx = &p11;
  m.cu_mask = 0x00FF;
  Buffer b;
  CHECK(pm4_graphics_preamble(b.writer, m) == RenderStatus::Ok);
  const Registers r = parse(b.writer.written());
  CHECK_EQ(r.values.at(gfx3d::SPI_SHADER_PGM_RSRC3_PS.kIndex), 0x3F00FFu);
  CHECK_EQ(r.values.at(gfx3d::SPI_SHADER_PGM_RSRC3_LS.kIndex), 0x3F00FFu);
  // Refusals.
  PreambleArgs bad = m;
  bad.border_color_address = 0x1010;
  Buffer nb;
  CHECK(pm4_graphics_preamble(nb.writer, bad) == RenderStatus::BadArgument);
  bad = m;
  bad.shader_address_hi = 0x100;
  CHECK(pm4_graphics_preamble(nb.writer, bad) == RenderStatus::BadArgument);
  bad = m;
  bad.chip = nullptr;
  CHECK(pm4_graphics_preamble(nb.writer, bad) == RenderStatus::BadArgument);
  bad = m;
  bad.gfx = nullptr;
  CHECK(pm4_graphics_preamble(nb.writer, bad) == RenderStatus::BadArgument);
  CHECK_EQ(nb.writer.size(), 0u);
  CHECK(nb.writer.ok());
}

// ------------------------------------------------------------------------------------------------------------------- 11.3

void test_draws() {
  Buffer b;
  DirectDraw d;
  d.count = 3;
  CHECK(pm4_draw(b.writer, d) == RenderStatus::Ok);
  EXPECT_WORDS(b.writer.written(), 0xC0017900u, 0x10000242u, 4u, 0xC0002F00u, 1u, 0xC0012D00u, 3u, 2u);

  Buffer i;
  DirectDraw x;
  x.primitive = 6;   // strip
  x.indexed = true;
  x.index_size = IndexSize::U32;
  x.index_address = 0x0001'0000'2000ull;
  x.count = 36;
  x.max_indices = 48;
  x.instances = 5;
  x.base_vertex_register = 0x2C4D;
  x.start_instance_register = 0x2C4E;
  x.base_vertex = -2;
  x.start_instance = 7;
  CHECK(pm4_draw(i.writer, x) == RenderStatus::Ok);
  EXPECT_WORDS(i.writer.written(), 0xC0017900u, 0x10000242u, 6u, 0xC0027600u, 0x4Du, 0xFFFFFFFEu, 7u, 0xC0002A00u, 1u, 0xC0002F00u, 5u,
               0xC0042700u, 48u, 0x2000u, 0x1u, 36u, 0u);
  CHECK_ALL_SIZES([&](AmdPolarisCommandWriter& w) { return pm4_draw(w, x) == RenderStatus::Ok; });
  // Registers apart: one packet each.
  Buffer s;
  x.start_instance_register = 0x2C50;
  CHECK(pm4_draw(s.writer, x) == RenderStatus::Ok);
  const Registers r = parse(s.writer.written());
  CHECK_EQ(r.values.at(0x2C4D), 0xFFFFFFFEu);
  CHECK_EQ(r.values.at(0x2C50), 7u);

  // Refusals; nothing written.
  Buffer n;
  DirectDraw bad = x;
  bad.index_address = 0x2002;
  CHECK(pm4_draw(n.writer, bad) == RenderStatus::BadArgument);
  bad = x;
  bad.max_indices = 10;
  CHECK(pm4_draw(n.writer, bad) == RenderStatus::BadArgument);
  bad = x;
  bad.count = 0;
  CHECK(pm4_draw(n.writer, bad) == RenderStatus::BadArgument);
  bad = x;
  bad.primitive = 64;
  CHECK(pm4_draw(n.writer, bad) == RenderStatus::BadArgument);
  bad = x;
  bad.base_vertex_register = 0xA000;   // not an SH register
  CHECK(pm4_draw(n.writer, bad) == RenderStatus::BadArgument);
  CHECK_EQ(n.writer.size(), 0u);
}

void test_indirect_draws() {
  CHECK(draw_indirect_multi_supported(Chip::Polaris10, 0, 0));
  CHECK(draw_indirect_multi_supported(Chip::VegaM, 0, 0));
  CHECK(!draw_indirect_multi_supported(Chip::Tonga, 120, 87));
  CHECK(!draw_indirect_multi_supported(Chip::Fiji, 121, 86));
  CHECK(draw_indirect_multi_supported(Chip::Carrizo, 121, 87));
  CHECK(needs_streamout_sync(chip_info(Chip::Tonga)));
  CHECK(needs_streamout_sync(chip_info(Chip::Fiji)));
  CHECK(!needs_streamout_sync(chip_info(Chip::Polaris10)));
  CHECK(!needs_streamout_sync(chip_info(Chip::Stoney)));

  Buffer b;
  IndirectDraw d;
  d.argument_base = 0x0002'0000'1000ull;
  d.data_offset = 32;
  d.base_vertex_register = 0x2C4D;
  d.start_instance_register = 0x2C4E;
  CHECK(pm4_draw_indirect(b.writer, d, false) == RenderStatus::Ok);
  EXPECT_WORDS(b.writer.written(), 0xC0021100u, 1u, 0x1000u, 0x2u, 0xC0032400u, 32u, 0x4Du, 0x4Eu, 2u);

  Buffer x;
  IndirectDraw e = d;
  e.indexed = true;
  e.index_size = IndexSize::U16;
  e.index_address = 0x8000;
  e.index_count = 600;
  CHECK(pm4_draw_indirect(x.writer, e, false) == RenderStatus::Ok);
  EXPECT_WORDS(x.writer.written(), 0xC0021100u, 1u, 0x1000u, 0x2u, 0xC0002A00u, 0u, 0xC0012600u, 0x8000u, 0u, 0xC0001300u, 600u, 0xC0032500u,
               32u, 0x4Du, 0x4Eu, 0u);

  Buffer m;
  IndirectDraw f = e;
  f.multi = true;
  f.draw_count = 10;
  f.draw_id_register = 0x2C4F;
  f.count_address = 0x0003'0000'0040ull;
  f.stride = 20;
  CHECK(pm4_draw_indirect(m.writer, f, false) == RenderStatus::Unsupported);
  CHECK(pm4_draw_indirect(m.writer, f, true) == RenderStatus::Ok);
  const auto w = m.writer.written();
  CHECK_EQ(w.size(), 11u + 10u);
  EXPECT_WORDS(w.subview(11, 10), 0xC0083800u, 32u, 0x4Du, 0x4Eu, 0x4Fu | 1u << 30 | 1u << 31, 10u, 0x40u, 0x3u, 20u, 0u);
  CHECK_ALL_SIZES([&](AmdPolarisCommandWriter& wr) { return pm4_draw_indirect(wr, f, true) == RenderStatus::Ok; });
  // Non-indexed multi with neither the draw index nor the count buffer.
  Buffer n;
  IndirectDraw g = d;
  g.multi = true;
  g.draw_count = 4;
  g.stride = 16;
  CHECK(pm4_draw_indirect(n.writer, g, true) == RenderStatus::Ok);
  EXPECT_WORDS(n.writer.written().subview(4, 10), 0xC0082C00u, 32u, 0x4Du, 0x4Eu, 0u, 4u, 0u, 0u, 16u, 2u);
  // Refusals.
  Buffer z;
  IndirectDraw bad = f;
  bad.stride = 16;   // below the 20-byte indexed record
  CHECK(pm4_draw_indirect(z.writer, bad, true) == RenderStatus::BadArgument);
  bad = f;
  bad.draw_count = 0;
  CHECK(pm4_draw_indirect(z.writer, bad, true) == RenderStatus::BadArgument);
  bad = d;
  bad.argument_base = 0x1004;
  CHECK(pm4_draw_indirect(z.writer, bad, false) == RenderStatus::BadArgument);
  bad = d;
  bad.start_instance_register = 0;
  CHECK(pm4_draw_indirect(z.writer, bad, false) == RenderStatus::BadArgument);
  CHECK_EQ(z.writer.size(), 0u);
}

// ------------------------------------------------------------------------------------------------------------------- 11.4

void test_compute() {
  using namespace gfx3d;
  const ChipInfo& p10 = chip_info(Chip::Polaris10);
  const GfxConfig g10 = gfx_of(Chip::Polaris10);
  const uint32_t user[] = {0x1000, 0x2, 0x3000, 0x4};
  ComputeProgram p;
  p.address = 0x0001'0000'4000ull;
  p.rsrc1 = 0x002C0041;
  p.rsrc2 = 0x00000098;
  p.threads_x = 64;
  p.threads_y = 2;
  p.user_data = ArrayView<const uint32_t>(user, 4);
  p.waves_per_sh = 10;
  p.scratch_waves = 32;
  p.scratch_wave_bytes = 4096;
  for (const Pm4Ring ring : {Pm4Ring::Graphics, Pm4Ring::Compute}) {
    Buffer b;
    CHECK(pm4_compute_state(b.writer, g10, ring, p) == RenderStatus::Ok);
    const Registers r = parse(b.writer.written());
    CHECK(r.well_formed);
    CHECK_EQ(r.values.at(COMPUTE_PGM_LO.kIndex), 0x01000040u);
    CHECK_EQ(r.values.at(COMPUTE_PGM_HI.kIndex), 0u);
    CHECK_EQ(r.values.at(COMPUTE_PGM_RSRC1.kIndex), 0x002C0041u);
    CHECK_EQ(r.values.at(COMPUTE_PGM_RSRC2.kIndex), 0x98u);
    CHECK_EQ(r.values.at(COMPUTE_START_X.kIndex), 0u);
    CHECK_EQ(r.values.at(COMPUTE_NUM_THREAD_X.kIndex), 64u);
    CHECK_EQ(r.values.at(COMPUTE_NUM_THREAD_Y.kIndex), 2u);
    CHECK_EQ(r.values.at(COMPUTE_NUM_THREAD_Z.kIndex), 1u);
    CHECK_EQ(r.values.at(COMPUTE_RESOURCE_LIMITS.kIndex), 10u);
    // Polaris 10: 4 SEs of one SH each.
    CHECK_EQ(g10.shader_engines, 4u);
    CHECK_EQ(r.values.at(COMPUTE_STATIC_THREAD_MGMT_SE0.kIndex), 0xFFFFu);
    CHECK_EQ(r.values.at(COMPUTE_STATIC_THREAD_MGMT_SE3.kIndex), 0xFFFFu);
    CHECK_EQ(r.values.at(COMPUTE_TMPRING_SIZE.kIndex), 32u | 4u << 12);
    CHECK_EQ(r.values.at(COMPUTE_USER_DATA_0.kIndex + 2), 0x3000u);
    for (const auto& [index, compute] : r.compute) CHECK(compute == (ring == Pm4Ring::Graphics));
    CHECK_ALL_SIZES([&](AmdPolarisCommandWriter& w) { return pm4_compute_state(w, g10, ring, p) == RenderStatus::Ok; });
  }
  // A 2-SE part writes no SE2 / SE3 masks; a 1-SE part zeroes SE1.
  Buffer t;
  const ChipInfo& tonga = chip_info(Chip::Tonga);
  GfxConfig two = g10;
  two.shader_engines = 2;
  two.sh_per_se = 2;
  CHECK(pm4_compute_state(t.writer, two, Pm4Ring::Compute, p) == RenderStatus::Ok);
  const Registers rt = parse(t.writer.written());
  CHECK_EQ(rt.values.count(COMPUTE_STATIC_THREAD_MGMT_SE2.kIndex), 0u);
  CHECK_EQ(rt.values.at(COMPUTE_STATIC_THREAD_MGMT_SE1.kIndex), 0xFFFFFFFFu);
  Buffer s;
  const GfxConfig stoney = gfx_of(Chip::Stoney);
  CHECK_EQ(stoney.shader_engines, 1u);
  CHECK(pm4_compute_state(s.writer, stoney, Pm4Ring::Compute, p) == RenderStatus::Ok);
  const Registers rs = parse(s.writer.written());
  CHECK_EQ(rs.values.at(COMPUTE_STATIC_THREAD_MGMT_SE1.kIndex), 0u);
  // Refusals.
  Buffer n;
  ComputeProgram bad = p;
  bad.address = 0x4010;
  CHECK(pm4_compute_state(n.writer, g10, Pm4Ring::Compute, bad) == RenderStatus::BadArgument);
  bad = p;
  bad.threads_x = 1024;   // x 2 = 2048 threads
  CHECK(pm4_compute_state(n.writer, g10, Pm4Ring::Compute, bad) == RenderStatus::BadArgument);
  bad = p;
  bad.scratch_wave_bytes = 1000;
  CHECK(pm4_compute_state(n.writer, g10, Pm4Ring::Compute, bad) == RenderStatus::BadArgument);
  uint32_t many[17] = {};
  bad = p;
  bad.user_data = ArrayView<const uint32_t>(many, 17);
  CHECK(pm4_compute_state(n.writer, g10, Pm4Ring::Compute, bad) == RenderStatus::BadArgument);
  CHECK_EQ(n.writer.size(), 0u);

  // Dispatch: COMPUTE_SHADER_EN | FORCE_START_AT_000 | ORDER_MODE = 0x45; header bit 1 on the graphics ring.
  CHECK_EQ(dispatch_initiator(false), 0x45u);
  CHECK_EQ(dispatch_initiator(true), 0x65u);
  Dispatch d;
  d.groups_x = 10;
  d.groups_y = 3;
  d.threads_x = 64;
  Buffer g;
  CHECK(pm4_dispatch(g.writer, p10, Pm4Ring::Graphics, d) == RenderStatus::Ok);
  EXPECT_WORDS(g.writer.written(), 0xC0031502u, 10u, 3u, 1u, 0x45u);
  Buffer c;
  CHECK(pm4_dispatch(c.writer, p10, Pm4Ring::Compute, d) == RenderStatus::Ok);
  EXPECT_WORDS(c.writer.written(), 0xC0031500u, 10u, 3u, 1u, 0x45u);
  // Tonga and Topaz on a compute queue: thread units (16.3); on the graphics ring the groups stay.
  CHECK(needs_thread_dimensions(tonga, Pm4Ring::Compute));
  CHECK(needs_thread_dimensions(chip_info(Chip::Topaz), Pm4Ring::Compute));
  CHECK(!needs_thread_dimensions(tonga, Pm4Ring::Graphics));
  CHECK(!needs_thread_dimensions(p10, Pm4Ring::Compute));
  Buffer tg;
  CHECK(pm4_dispatch(tg.writer, tonga, Pm4Ring::Compute, d) == RenderStatus::Ok);
  EXPECT_WORDS(tg.writer.written(), 0xC0031500u, 640u, 3u, 1u, 0x65u);
  Dispatch big = d;
  big.groups_x = 0x08000000;
  CHECK(pm4_dispatch(tg.writer, tonga, Pm4Ring::Compute, big) == RenderStatus::BadArgument);   // 2^27 x 64 overflows
  d.groups_z = 0;
  CHECK(pm4_dispatch(tg.writer, p10, Pm4Ring::Compute, d) == RenderStatus::BadArgument);
  CHECK(pm4_dispatch(tg.writer, p10, Pm4Ring::Kiq, big) == RenderStatus::BadArgument);

  Buffer ic;
  CHECK(pm4_dispatch_indirect(ic.writer, Pm4Ring::Compute, 0x0005'0000'0104ull) == RenderStatus::Ok);
  EXPECT_WORDS(ic.writer.written(), 0xC0021600u, 0x104u, 0x5u, 0x45u);
  Buffer ig;
  CHECK(pm4_dispatch_indirect(ig.writer, Pm4Ring::Graphics, 0x0005'0000'0104ull) == RenderStatus::Ok);
  EXPECT_WORDS(ig.writer.written(), 0xC0021102u, 1u, 0x100u, 0x5u, 0xC0011602u, 4u, 0x45u);
  CHECK_ALL_SIZES([&](AmdPolarisCommandWriter& w) { return pm4_dispatch_indirect(w, Pm4Ring::Graphics, 0x0005'0000'0104ull) == RenderStatus::Ok; });
  CHECK(pm4_dispatch_indirect(ig.writer, Pm4Ring::Compute, 0x102) == RenderStatus::BadArgument);
}

// ------------------------------------------------------------------------------------------------------------------- 11.5

void test_dma() {
  Buffer f;
  CHECK(pm4_dma_fill(f.writer, 0x1000, 0xDEADBEEF, 64) == RenderStatus::Ok);
  EXPECT_WORDS(f.writer.written(), 0xC0055000u, 0xC0300000u, 0xDEADBEEFu, 0u, 0x1000u, 0u, 64u);
  // Split at the BYTE_COUNT limit: the first packet without CP_SYNC and with DISABLE_WR_CONFIRM.
  Buffer s;
  CHECK(pm4_dma_fill(s.writer, 0x0001'0000'0000ull, 0, uint64_t{kDmaMaxBytes} + 8) == RenderStatus::Ok);
  EXPECT_WORDS(s.writer.written(), 0xC0055000u, 0x40300000u, 0u, 0u, 0u, 1u, kDmaMaxBytes | 1u << 21, 0xC0055000u, 0xC0300000u, 0u, 0u,
               kDmaMaxBytes, 1u, 8u);
  CHECK_ALL_SIZES([&](AmdPolarisCommandWriter& w) { return pm4_dma_fill(w, 0x1000, 1, uint64_t{kDmaMaxBytes} * 3) == RenderStatus::Ok; });
  CHECK(pm4_dma_fill(s.writer, 0x1002, 0, 8) == RenderStatus::BadArgument);
  CHECK(pm4_dma_fill(s.writer, 0x1000, 0, 6) == RenderStatus::BadArgument);
  CHECK(pm4_dma_fill(s.writer, 0x1000, 0, 0) == RenderStatus::BadArgument);
  CHECK(pm4_dma_fill(s.writer, (uint64_t{1} << 48) - 4, 0, 8) == RenderStatus::BadArgument);

  CHECK(!dma_unaligned_slow(chip_info(Chip::Polaris10)));
  CHECK(!dma_unaligned_slow(chip_info(Chip::Fiji)));
  CHECK(!dma_unaligned_slow(chip_info(Chip::VegaM)));
  CHECK(dma_unaligned_slow(chip_info(Chip::Tonga)));
  CHECK(dma_unaligned_slow(chip_info(Chip::Topaz)));
  CHECK(dma_unaligned_slow(chip_info(Chip::Carrizo)));
  CHECK(dma_unaligned_slow(chip_info(Chip::Stoney)));
  Buffer c;
  CHECK(pm4_dma_copy(c.writer, chip_info(Chip::Polaris10), 0x5001, 0x2003, 100) == RenderStatus::Ok);
  EXPECT_WORDS(c.writer.written(), 0xC0055000u, 0xE0300000u, 0x2003u, 0u, 0x5001u, 0u, 0x40000064u);
  // Tonga: head of 31 bytes to the 32-byte boundary, 64 aligned bytes, a 5-byte tail.
  Buffer t;
  CHECK(pm4_dma_copy(t.writer, chip_info(Chip::Tonga), 0x5001, 0x2003, 100) == RenderStatus::Ok);
  EXPECT_WORDS(t.writer.written(), 0xC0055000u, 0x60300000u, 0x2003u, 0u, 0x5001u, 0u, 31u | 1u << 21 | 1u << 30,   //
               0xC0055000u, 0x60300000u, 0x2022u, 0u, 0x5020u, 0u, 64u | 1u << 21,                                  //
               0xC0055000u, 0xE0300000u, 0x2062u, 0u, 0x5060u, 0u, 5u);
  // Shorter than the head: one packet.
  Buffer h;
  CHECK(pm4_dma_copy(h.writer, chip_info(Chip::Stoney), 0x5001, 0x2003, 10) == RenderStatus::Ok);
  EXPECT_WORDS(h.writer.written(), 0xC0055000u, 0xE0300000u, 0x2003u, 0u, 0x5001u, 0u, 10u | 1u << 30);
  // Aligned on a slow chip: no head or tail.
  Buffer a;
  CHECK(pm4_dma_copy(a.writer, chip_info(Chip::Carrizo), 0x6000, 0x7000, 256) == RenderStatus::Ok);
  CHECK_EQ(a.writer.size(), 7u);
  CHECK_ALL_SIZES([&](AmdPolarisCommandWriter& w) {
    return pm4_dma_copy(w, chip_info(Chip::Tonga), 0x5001, 0x2003, uint64_t{kDmaMaxBytes} * 2 + 77) == RenderStatus::Ok;
  });
  CHECK(pm4_dma_copy(a.writer, chip_info(Chip::Tonga), 0x5001, 0x2003, 0) == RenderStatus::BadArgument);
  CHECK(pm4_dma_copy(a.writer, chip_info(Chip::Tonga), (uint64_t{1} << 48) - 2, 0x2003, 4) == RenderStatus::BadArgument);
  // Every byte is covered exactly once, whatever the alignment.
  for (uint64_t dst = 0x9000; dst < 0x9000 + 40; ++dst) {
    for (const uint64_t bytes : {uint64_t{1}, uint64_t{31}, uint64_t{32}, uint64_t{33}, uint64_t{95}, uint64_t{kDmaMaxBytes} + 33}) {
      Buffer k;
      CHECK(pm4_dma_copy(k.writer, chip_info(Chip::Tonga), dst, 0x20000, bytes) == RenderStatus::Ok);
      const auto w = k.writer.written();
      uint64_t covered = 0, next = dst;
      bool last_sync = false;
      for (uint64_t i = 0; i + 7 <= w.size(); i += 7) {
        CHECK_EQ(uint64_t{w[i + 4]} | uint64_t{w[i + 5]} << 32, next);
        const uint32_t n = w[i + 6] & 0x1FFFFF;
        next += n;
        covered += n;
        last_sync = (w[i + 1] >> 31) != 0;
      }
      CHECK_EQ(covered, bytes);
      CHECK(last_sync);
    }
  }
  CHECK(render_status_name(RenderStatus::Unsupported)[0] != '?');
  CHECK(descriptor_result_name(DescriptorResult::BadFormat)[0] != '?');
}

}  // namespace

int main() {
  test_formats();
  test_image_descriptor();
  test_fmask_descriptor();
  test_sampler();
  test_buffer_descriptor();
  test_metadata();
  test_preamble();
  test_draws();
  test_indirect_draws();
  test_compute();
  test_dma();
  if (g_failed) {
    printf("AmdPolarisRenderTest: %d failed\n", g_failed.load());
    return 1;
  }
  printf("AmdPolarisRenderTest: all passed\n");
  return 0;
}
