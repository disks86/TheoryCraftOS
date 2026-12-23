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

// Texture headers, samplers and handles (docs/Hardware/Nvidia/TuringAndLater.md 11.5, TuringAndLater.Descriptors.md): every layout
// the driver writes, checked against the bit numbers the companion prints (as literals here), the format table's components, types
// and swizzles, and every refusal (with the output zeroed).
#include "FakeNvTuringCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringTexture.hpp"

using namespace hardware::nv_turing;

namespace {

uint64_t bits(const uint32_t* w, uint32_t hi, uint32_t lo) {
  uint64_t v = 0;
  for (uint32_t b = hi + 1; b-- > lo;) v = (v << 1) | ((w[b / 32] >> (b % 32)) & 1u);
  return v;
}

bool all_zero(const uint32_t* w) {
  bool zero = true;
  for (uint32_t i = 0; i < 8; ++i) zero &= w[i] == 0;
  return zero;
}

NvTuringFormat format(const char* name) {
  const Optional<NvTuringFormat> f = nv_turing_find_format(name);
  CHECK(f.has_value());
  return f.has_value() ? f.value() : NvTuringFormat::kR8g8b8a8Unorm;
}

NvTuringImageView block_linear_view() {
  NvTuringImageView v;
  v.format = format("R8G8B8A8_UNORM");
  v.type = NvTuringTextureType::TwoDArray;
  v.address = 0x12345678e00ull;
  v.tiling.block_linear = true;
  v.tiling.y_log2 = 4;
  v.tiling.z_log2 = 0;
  v.width = 1920;
  v.height = 70000;          // exercises HEIGHT_MINUS_ONE_BIT16
  v.depth_or_layers = 3;
  v.levels = 11;
  v.base_level = 2;
  v.level_count = 5;
  v.swizzle[0] = NvTuringSwizzle::B;
  v.swizzle[3] = NvTuringSwizzle::One;
  v.min_lod_clamp = 0x123;
  return v;
}

void block_linear_v1() {
  uint32_t h[10];
  for (uint32_t& w : h) w = 0xcccccccc;
  CHECK(nv_turing_image_header(0xc597, block_linear_view(), ArrayView<uint32_t>(h)));
  CHECK(h[8] == 0xcccccccc && h[9] == 0xcccccccc);
  CHECK(bits(h, 6, 0) == 0x08);                                      // COMPONENTS SIZES_A8B8G8R8
  CHECK(bits(h, 9, 7) == 2 && bits(h, 12, 10) == 2 && bits(h, 15, 13) == 2 && bits(h, 18, 16) == 2);   // NUM_UNORM
  CHECK(bits(h, 21, 19) == 4 && bits(h, 24, 22) == 3 && bits(h, 27, 25) == 4 && bits(h, 30, 28) == 7); // B G B ONE_FLOAT
  CHECK(bits(h, 63, 41) == ((0x12345678e00ull >> 9) & 0x7fffff) && bits(h, 80, 64) == 0x123);
  CHECK(bits(h, 87, 85) == 3);                                       // SELECT_BLOCKLINEAR
  CHECK(bits(h, 98, 96) == 0 && bits(h, 101, 99) == 4 && bits(h, 104, 102) == 0 && bits(h, 108, 106) == 0);
  CHECK(bits(h, 113, 113) == 1 && bits(h, 114, 114) == 1);           // LOD_ANISO/ISO_QUALITY HIGH
  CHECK(bits(h, 127, 124) == 10);                                    // MAX_MIP_LEVEL
  CHECK(bits(h, 144, 128) == 1919);
  CHECK(bits(h, 146, 146) == 1 && bits(h, 175, 160) == (69999 & 0xffff));
  CHECK(bits(h, 189, 176) == 2 && bits(h, 145, 145) == 0);           // DEPTH_MINUS_ONE = layers - 1
  CHECK(bits(h, 150, 150) == 0 && bits(h, 154, 151) == 5);           // not sRGB, TWO_D_ARRAY
  CHECK(bits(h, 159, 157) == 7 && bits(h, 191, 191) == 1);           // BORDER_SAMPLER_COLOR, NORMALIZED_COORDS
  CHECK(bits(h, 227, 224) == 2 && bits(h, 231, 228) == 6);           // RES_VIEW_MIN/MAX_MIP_LEVEL
  CHECK(bits(h, 235, 232) == 0 && bits(h, 247, 236) == 0x123);
  // sRGB sets S_R_G_B_CONVERSION; a cube array stores the number of cubes.
  NvTuringImageView v = block_linear_view();
  v.format = format("R8G8B8A8_SRGB");
  v.type = NvTuringTextureType::CubemapArray;
  v.width = v.height = 256;
  v.depth_or_layers = 12;
  CHECK(nv_turing_image_header(0xc797, v, ArrayView<uint32_t>(h)));
  CHECK(bits(h, 150, 150) == 1 && bits(h, 154, 151) == 8 && bits(h, 189, 176) == 1);
}

void pitch_v1() {
  uint32_t h[8];
  NvTuringImageView v;
  v.format = format("R32_FLOAT");
  v.type = NvTuringTextureType::TwoDNoMipmap;
  v.pitch_linear = true;
  v.address = 0x400000020ull;
  v.pitch_bytes = 0x200020;          // bit 21 set
  v.width = 100;
  v.height = 50;
  v.normalized_coordinates = false;
  CHECK(nv_turing_image_header(0xc597, v, ArrayView<uint32_t>(h)));
  CHECK(bits(h, 6, 0) == 0x0f && bits(h, 9, 7) == 7);               // SIZES_R32, NUM_FLOAT
  CHECK(bits(h, 21, 19) == 2 && bits(h, 24, 22) == 0 && bits(h, 27, 25) == 0 && bits(h, 30, 28) == 7);   // R001 -> R 0 0 ONE_FLOAT
  CHECK(bits(h, 63, 37) == 1 && bits(h, 80, 64) == 4);               // address >> 5 lower bits, 48:32
  CHECK(bits(h, 87, 85) == 2);                                       // SELECT_PITCH
  CHECK(bits(h, 111, 96) == 1 && bits(h, 145, 145) == 1);            // PITCH_BITS20TO5, PITCH_BIT21
  CHECK(bits(h, 144, 128) == 99 && bits(h, 175, 160) == 49 && bits(h, 154, 151) == 7 && bits(h, 191, 191) == 0);
  // Refusals: misaligned address or pitch, mip levels, a pitch at 4 MiB, a type other than TWO_D_NO_MIPMAP.
  NvTuringImageView bad = v;
  bad.address = 0x400000010ull;
  CHECK(!nv_turing_image_header(0xc597, bad, ArrayView<uint32_t>(h)) && all_zero(h));
  bad = v;
  bad.pitch_bytes = 0x210;
  CHECK(!nv_turing_image_header(0xc597, bad, ArrayView<uint32_t>(h)));
  bad = v;
  bad.pitch_bytes = 0x400000;
  CHECK(!nv_turing_image_header(0xc597, bad, ArrayView<uint32_t>(h)));
  bad = v;
  bad.type = NvTuringTextureType::TwoD;
  CHECK(!nv_turing_image_header(0xc597, bad, ArrayView<uint32_t>(h)));
}

void block_linear_v2() {
  uint32_t h[8];
  NvTuringImageView v = block_linear_view();
  v.address = 0x223456789ae00ull;     // above 2^49: only the version 2 layout carries it
  v.samples = 1;
  CHECK(nv_turing_image_header(0xcb97, v, ArrayView<uint32_t>(h)));
  CHECK(bits(h, 31, 9) == ((0x223456789ae00ull >> 9) & 0x7fffff) && bits(h, 56, 32) == 0x22345);
  CHECK(bits(h, 69, 67) == 4 && bits(h, 81, 81) == 1 && bits(h, 82, 82) == 1 && bits(h, 95, 92) == 10);
  CHECK(bits(h, 98, 96) == 4 && bits(h, 101, 99) == 3 && bits(h, 107, 105) == 7);
  CHECK(bits(h, 111, 108) == 0 && bits(h, 118, 112) == 0x08 && bits(h, 127, 124) == 3);   // UNORM, A8B8G8R8, SELECT_BLOCKLINEAR_V2
  CHECK(bits(h, 144, 128) == 1919 && bits(h, 145, 145) == 1 && bits(h, 153, 150) == 5 && bits(h, 156, 156) == 1);
  CHECK(bits(h, 176, 160) == 69999 && bits(h, 191, 177) == 2);
  CHECK(bits(h, 227, 224) == 2 && bits(h, 231, 228) == 6 && bits(h, 247, 236) == 0x123);
  CHECK(!nv_turing_image_header(0xc797, v, ArrayView<uint32_t>(h)) && all_zero(h));   // 2^49 does not fit version 1
  // Multisampled: 8 samples with the Direct3D layout -> MODE_4X2_D3D.
  v = block_linear_view();
  v.type = NvTuringTextureType::TwoD;
  v.depth_or_layers = 1;
  v.levels = 1;
  v.base_level = 0;
  v.level_count = 1;
  v.samples = 8;
  v.sample_layout = NvTuringSampleLayout::Direct3D;
  CHECK(nv_turing_image_header(0xcd97, v, ArrayView<uint32_t>(h)));
  CHECK(bits(h, 235, 232) == 4);
  v.samples = 2;
  CHECK(nv_turing_image_header(0xcd97, v, ArrayView<uint32_t>(h)) && bits(h, 235, 232) == 5);
  v.sample_layout = NvTuringSampleLayout::Plain;
  v.samples = 16;
  CHECK(nv_turing_image_header(0xcd97, v, ArrayView<uint32_t>(h)) && bits(h, 235, 232) == 6);
  // Depth formats take DATA_TYPE ZFS... from the table: Z24_UNORM_S8_UINT has the version-2 type 8.
  v.samples = 1;
  v.format = format("Z24_UNORM_S8_UINT");
  CHECK(nv_turing_image_header(0xcb97, v, ArrayView<uint32_t>(h)));
  CHECK(bits(h, 111, 108) == 8);
}

void pitch_v2() {
  uint32_t h[8];
  NvTuringImageView v;
  v.format = format("R8G8B8A8_UNORM");
  v.type = NvTuringTextureType::TwoDNoMipmap;
  v.pitch_linear = true;
  v.address = 0x100000000040ull;
  v.pitch_bytes = 0x3fffe0;
  v.width = 1000;
  v.height = 100000;
  CHECK(nv_turing_image_header(0xcb97, v, ArrayView<uint32_t>(h)));
  CHECK(bits(h, 31, 5) == 2 && bits(h, 56, 32) == 0x1000 && bits(h, 80, 64) == 0x1ffff);
  CHECK(bits(h, 127, 124) == 2 && bits(h, 118, 112) == 0x08 && bits(h, 153, 150) == 7);
  CHECK(bits(h, 144, 128) == 999 && bits(h, 176, 160) == 99999);
}

void buffers() {
  uint32_t h[8];
  NvTuringBufferView b;
  b.format = format("R32G32B32A32_FLOAT");
  b.address = 0xabcdef012344ull;
  b.elements = 0x123457;
  CHECK(nv_turing_buffer_header(0xc597, b, ArrayView<uint32_t>(h)));
  CHECK(bits(h, 6, 0) == 0x01 && bits(h, 9, 7) == 7 && bits(h, 30, 28) == 5);
  CHECK(bits(h, 63, 32) == 0xef012344 && bits(h, 80, 64) == 0xabcd && bits(h, 87, 85) == 0);
  CHECK(bits(h, 111, 96) == 0x12 && bits(h, 143, 128) == 0x3456 && bits(h, 154, 151) == 6);
  // Version 2: the 1D raw typed layout with its own COMPONENTS numbering; sRGB uses the _SRGB components.
  b.format = format("R8G8B8A8_SRGB");
  b.address = 0x1234567890abcdefull;
  CHECK(nv_turing_buffer_header(0xcb97, b, ArrayView<uint32_t>(h)));
  CHECK(bits(h, 31, 0) == 0x90abcdef && bits(h, 63, 32) == 0x12345678 && bits(h, 95, 64) == 0x123456);
  CHECK(bits(h, 117, 112) == 0x32 && bits(h, 127, 124) == 5 && bits(h, 111, 108) == 0);
  b.format = format("R32_UINT");
  CHECK(nv_turing_buffer_header(0xcb97, b, ArrayView<uint32_t>(h)));
  CHECK(bits(h, 117, 112) == 0x0f && bits(h, 98, 96) == 2 && bits(h, 107, 105) == 6);   // R001 integer -> ONE_INT
  b.elements = 0;
  CHECK(!nv_turing_buffer_header(0xcb97, b, ArrayView<uint32_t>(h)) && all_zero(h));
  b.elements = 1;
  b.address = 1ull << 49;
  CHECK(!nv_turing_buffer_header(0xc597, b, ArrayView<uint32_t>(h)) && all_zero(h));   // 49 bits do not fit version 1
  b.format = format("Z32_FLOAT");
  b.address = 0;
  CHECK(!nv_turing_buffer_header(0xc597, b, ArrayView<uint32_t>(h)));                   // no buffer capability
}

void refusals() {
  uint32_t h[8];
  uint32_t short_out[7];
  NvTuringImageView v = block_linear_view();
  CHECK(!nv_turing_image_header(0xc597, v, ArrayView<uint32_t>(short_out)));
  v.address += 0x100;                                                   // not 512-byte aligned
  CHECK(!nv_turing_image_header(0xc597, v, ArrayView<uint32_t>(h)) && all_zero(h));
  v = block_linear_view();
  v.tiling.block_linear = false;
  CHECK(!nv_turing_image_header(0xc597, v, ArrayView<uint32_t>(h)));
  v = block_linear_view();
  v.level_count = 10;                                                   // 2 + 10 > 11 levels
  CHECK(!nv_turing_image_header(0xc597, v, ArrayView<uint32_t>(h)));
  v = block_linear_view();
  v.levels = 17;
  CHECK(!nv_turing_image_header(0xc597, v, ArrayView<uint32_t>(h)));
  v = block_linear_view();
  v.width = 0x20001;                                                    // WIDTH_MINUS_ONE is 17 bits
  CHECK(!nv_turing_image_header(0xc597, v, ArrayView<uint32_t>(h)) && all_zero(h));
  v = block_linear_view();
  v.samples = 4;                                                        // multisampled with mip levels
  CHECK(!nv_turing_image_header(0xc597, v, ArrayView<uint32_t>(h)));
  v.levels = 1; v.base_level = 0; v.level_count = 1; v.samples = 3;
  CHECK(!nv_turing_image_header(0xc597, v, ArrayView<uint32_t>(h)));
  v = block_linear_view();
  v.type = NvTuringTextureType::Cubemap;
  v.width = v.height = 64;
  v.depth_or_layers = 5;
  CHECK(!nv_turing_image_header(0xc597, v, ArrayView<uint32_t>(h)));
  v.depth_or_layers = 6;
  CHECK(nv_turing_image_header(0xc597, v, ArrayView<uint32_t>(h)) && bits(h, 154, 151) == 3 && bits(h, 189, 176) == 0);
  v.type = NvTuringTextureType::OneDBuffer;
  CHECK(!nv_turing_image_header(0xc597, v, ArrayView<uint32_t>(h)));
  v = block_linear_view();
  v.type = NvTuringTextureType::OneD;
  CHECK(!nv_turing_image_header(0xc597, v, ArrayView<uint32_t>(h)));   // height must be 1
  v = block_linear_view();
  v.format = format("ASTC_4x4");
  CHECK(!nv_turing_image_header(0xc597, v, ArrayView<uint32_t>(h)));   // Tegra only
  v.allow_tegra_formats = true;
  CHECK(nv_turing_image_header(0xc597, v, ArrayView<uint32_t>(h)));
  v.format = static_cast<NvTuringFormat>(kNvTuringFormatCount);
  CHECK(!nv_turing_image_header(0xc597, v, ArrayView<uint32_t>(h)));
  CHECK(!nv_turing_find_format("NOT_A_FORMAT").has_value() && !nv_turing_find_format(nullptr).has_value());
}

void samplers() {
  uint32_t s[8];
  NvTuringSamplerDesc d;
  d.address_u = NvTuringAddressMode::ClampToEdge;
  d.address_v = NvTuringAddressMode::Border;
  d.address_p = NvTuringAddressMode::MirrorOnceClampOgl;
  d.compare = true;
  d.compare_func = NvTuringCompare::GreaterEqual;
  d.mag = NvTuringFilter::Linear;
  d.min = NvTuringFilter::Linear;
  d.mip = NvTuringMipFilter::Linear;
  d.max_anisotropy = 9;                // rounds down to 8:1
  d.reduction = NvTuringReduction::Maximum;
  d.lod_bias = 0x1abc;
  d.min_lod = 0x010;
  d.max_lod = 0xc00;
  d.border[0] = 0x3f800000u;
  d.border[3] = 0x12345678u;
  d.srgb_border[0] = 0xaa;
  d.srgb_border[1] = 0xbb;
  d.srgb_border[2] = 0xcc;
  CHECK(nv_turing_sampler(d, ArrayView<uint32_t>(s)));
  CHECK(bits(s, 2, 0) == 2 && bits(s, 5, 3) == 3 && bits(s, 8, 6) == 7 && bits(s, 9, 9) == 1 && bits(s, 12, 10) == 6);
  CHECK(bits(s, 22, 20) == 4);
  CHECK(bits(s, 34, 32) == 2 && bits(s, 37, 36) == 3 && bits(s, 39, 38) == 3);   // MAG_LINEAR, MIN_ANISO, MIP_LINEAR
  CHECK(bits(s, 41, 40) == 2 && bits(s, 43, 42) == 2 && bits(s, 56, 44) == 0x1abc && bits(s, 57, 57) == 0);
  CHECK(bits(s, 75, 64) == 0x010 && bits(s, 87, 76) == 0xc00 && bits(s, 95, 88) == 0xaa);
  CHECK(bits(s, 115, 108) == 0xbb && bits(s, 123, 116) == 0xcc);
  CHECK(s[4] == 0x3f800000u && s[5] == 0 && s[6] == 0 && s[7] == 0x12345678u);
  // Defaults: point filtering, no mip, wrap, seamless cubes.
  NvTuringSamplerDesc plain;
  plain.unnormalized = true;
  plain.seamless_cube = false;
  CHECK(nv_turing_sampler(plain, ArrayView<uint32_t>(s)));
  CHECK(s[0] == 0 && bits(s, 34, 32) == 1 && bits(s, 37, 36) == 1 && bits(s, 39, 38) == 1 && bits(s, 41, 40) == 0 &&
        bits(s, 57, 57) == 1);
  plain.max_anisotropy = 16;
  CHECK(nv_turing_sampler(plain, ArrayView<uint32_t>(s)) && bits(s, 22, 20) == 7);
  plain.max_anisotropy = 0;
  CHECK(!nv_turing_sampler(plain, ArrayView<uint32_t>(s)) && all_zero(s));
  plain.max_anisotropy = 17;
  CHECK(!nv_turing_sampler(plain, ArrayView<uint32_t>(s)));
  plain.max_anisotropy = 1;
  plain.lod_bias = 0x2000;             // MIP_LOD_BIAS is 13 bits
  CHECK(!nv_turing_sampler(plain, ArrayView<uint32_t>(s)) && all_zero(s));
}

void handles_and_null() {
  CHECK(nv_turing_texture_handle(0x12345, 0xabc).value() == 0xabc12345u);
  CHECK(nv_turing_texture_handle(0xfffff, 0xfff).value() == 0xffffffffu);
  CHECK(!nv_turing_texture_handle(0x100000, 0).has_value());
  CHECK(!nv_turing_texture_handle(0, 0x1000).has_value());
  uint32_t n[9];
  for (uint32_t& w : n) w = 0x77777777;
  nv_turing_null_descriptor(ArrayView<uint32_t>(n));
  CHECK(all_zero(n) && n[8] == 0x77777777);
  CHECK(!nv_turing_texture_header_v2(0xc797) && nv_turing_texture_header_v2(0xcb97) && nv_turing_texture_header_v2(0xce97));
}

// Every format with the texture capability makes a header in both versions; bit flips of the format index never crash.
void every_format() {
  uint32_t h[8];
  uint32_t made = 0;
  for (uint32_t i = 0; i < kNvTuringFormatCount; ++i) {
    NvTuringImageView v = block_linear_view();
    v.format = static_cast<NvTuringFormat>(i);
    v.allow_tegra_formats = true;
    const NvTuringFormatInfo& info = nv_turing_format_info(v.format);
    const bool sampled = (info.caps & (kNvTuringFormatTexture | kNvTuringFormatStorage)) != 0;
    const bool v1 = nv_turing_image_header(0xc797, v, ArrayView<uint32_t>(h));
    CHECK(v1 == sampled);
    if (v1) CHECK(bits(h, 6, 0) == info.components_v1);
    const bool v2 = nv_turing_image_header(0xcb97, v, ArrayView<uint32_t>(h));
    CHECK(v2 == sampled);
    if (v2) CHECK(bits(h, 118, 112) == info.components_v2);
    made += v1;
  }
  CHECK(made > 150);
  for (uint32_t bit = 0; bit < 16; ++bit) {
    NvTuringImageView v = block_linear_view();
    v.format = static_cast<NvTuringFormat>(static_cast<uint32_t>(NvTuringFormat::kR8g8b8a8Unorm) ^ (1u << bit));
    (void)nv_turing_image_header(0xc797, v, ArrayView<uint32_t>(h));
  }
}

}  // namespace

int main() {
  block_linear_v1();
  pitch_v1();
  block_linear_v2();
  pitch_v2();
  buffers();
  refusals();
  samplers();
  handles_and_null();
  every_format();
  return nvturingtest::report("NvTuringTextureTest");
}
