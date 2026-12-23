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

// The A8xx descriptors (AdrenoA8xx.md section 11 and the Descriptors companion): the generated field table checked for overlaps inside every
// flavour and for the positions section 11 names, every field written with its largest value and read back, the refusals (short view, wrong
// flavour, misaligned, out of range), and golden descriptors worked out by hand for a texture, a UBWC texture, a YUV image, a buffer, a storage
// image, a sampler and a UBO.
#include <stdint.h>
#include <stdio.h>
#include <initializer_list>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxDescriptors.hpp"

using namespace hardware::adreno_a8xx;
namespace m = desc::memobj;
namespace s = desc::samp;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

template <size_t N>
void check_no_overlap(const desc::DescField (&fields)[N], uint32_t dwords, uint8_t flavour) {
  uint64_t used[32] = {};
  for (const desc::DescField& f : fields) {
    if ((f.flavours & flavour) == 0) continue;
    CHECK(f.dword + (f.bits == 64 ? 1u : 0u) < dwords);
    if (f.bits == 64) {
      CHECK(used[f.dword] == 0 && used[f.dword + 1] == 0);
      used[f.dword] = used[f.dword + 1] = 0xffffffffu;
      continue;
    }
    const uint64_t mask = ((uint64_t{1} << f.bits) - 1) << f.shift;
    CHECK(mask <= 0xffffffffu);
    CHECK((used[f.dword] & mask) == 0);
    used[f.dword] |= mask;
  }
}

template <size_t N, uint32_t D>
void check_round_trip(const desc::DescField (&fields)[N], uint8_t flavour) {
  for (const desc::DescField& f : fields) {
    if (flavour != 0 && (f.flavours & flavour) != flavour) continue;
    uint32_t words[D] = {};
    const uint64_t max = f.bits == 64 ? ~uint64_t{0} : (((uint64_t{1} << f.bits) - 1) << f.shr);
    CHECK(set_field(ArrayView<uint32_t>(words, D), f, max, flavour) == DescStatus::Ok);
    CHECK(get_field(ArrayView<const uint32_t>(words, D), f) == max);
    // Nothing outside the field changed.
    for (uint32_t i = 0; i < D; ++i) {
      if (f.bits == 64 && (i == f.dword || i == f.dword + 1u)) continue;
      if (f.bits != 64 && i == f.dword) {
        CHECK((words[i] & ~static_cast<uint32_t>(((uint64_t{1} << f.bits) - 1) << f.shift)) == 0);
        continue;
      }
      CHECK(words[i] == 0);
    }
    if (f.bits != 64) {
      CHECK(set_field(ArrayView<uint32_t>(words, D), f, ((max >> f.shr) + 1) << f.shr, flavour) == DescStatus::OutOfRange);
      if (f.shr != 0) CHECK(set_field(ArrayView<uint32_t>(words, D), f, 1, flavour) == DescStatus::Misaligned);
    }
  }
}

void test_table() {
  CHECK(s::kDwords == 4 && m::kDwords == 16 && desc::mesh::kDwords == 26 && desc::ubo::kDwords == 2);
  check_no_overlap(s::kAll, s::kDwords, desc::kAllFlavours);
  for (uint8_t f : {desc::kSinglePlane, desc::kMultiPlane, desc::kBuffer, desc::kWeight}) check_no_overlap(m::kAll, m::kDwords, f);
  check_no_overlap(desc::mesh::kAll, desc::mesh::kDwords, desc::kAllFlavours);
  check_no_overlap(desc::ubo::kAll, desc::ubo::kDwords, desc::kAllFlavours);
  // The positions section 11 names.
  CHECK(m::kSwizX.dword == 3 && m::kSwizX.shift == 10 && m::kSwizW.shift == 19 && m::kSwizW.bits == 3);
  CHECK(m::kType.dword == 1 && m::kType.shift == 17 && m::kType.bits == 3 && m::kDepth.shift == 20 && m::kDepth.bits == 12);
  CHECK(m::kBaseLo.dword == 0 && m::kBaseLo.shr == 6 && m::kBaseHi.dword == 1 && m::kBaseHi.bits == 17);
  CHECK(m::kNumElements.dword == 2 && m::kNumElements.bits == 32 && m::kNumElements.flavours == desc::kBuffer);
  CHECK(m::kStructsizetexels.dword == 1 && m::kStructsizetexels.flavours == desc::kBuffer);
  CHECK(m::kBaseULo.dword == 4 && m::kBaseVLo.dword == 8 && m::kUvPitch.dword == 9 && m::kMinLodClamp.dword == 9);
  CHECK(m::kTexLineOffset.dword == 6 && m::kMinLineOffset.shift == 24 && m::kMiplvls.shift == 28);
  CHECK(m::kFlagArrayPitch.dword == 8 && m::kFlagBufferLogw.shift == 24 && m::kFlagBufferLogh.shift == 28);
  CHECK(desc::mesh::kSpPsBase.dword == 24 && desc::mesh::kSpPsBase.bits == 64);
  // Every field round-trips with its largest value.
  check_round_trip<sizeof(s::kAll) / sizeof(s::kAll[0]), s::kDwords>(s::kAll, 0);
  for (uint8_t f : {desc::kSinglePlane, desc::kMultiPlane, desc::kBuffer, desc::kWeight})
    check_round_trip<sizeof(m::kAll) / sizeof(m::kAll[0]), m::kDwords>(m::kAll, f);
  check_round_trip<sizeof(desc::mesh::kAll) / sizeof(desc::mesh::kAll[0]), desc::mesh::kDwords>(desc::mesh::kAll, 0);
  check_round_trip<sizeof(desc::ubo::kAll) / sizeof(desc::ubo::kAll[0]), desc::ubo::kDwords>(desc::ubo::kAll, 0);
  // Refusals.
  uint32_t two[2] = {};
  CHECK(set_field(ArrayView<uint32_t>(two, 2), m::kFmt, 1) == DescStatus::Short);
  CHECK(set_field(ArrayView<uint32_t>(two, 2), desc::ubo::kBaseHi, 1) == DescStatus::Ok);
  uint32_t one[1] = {};
  CHECK(set_field(ArrayView<uint32_t>(one, 1), desc::mesh::kTaskIbBase, 1) == DescStatus::Short);
  CHECK(get_field(ArrayView<const uint32_t>(one, 1), m::kFmt) == 0);
  uint32_t words[16] = {};
  CHECK(set_field(ArrayView<uint32_t>(words, 16), m::kNumElements, 5, desc::kSinglePlane) == DescStatus::NotInFlavour);
  CHECK(set_field(ArrayView<uint32_t>(words, 16), m::kBaseVLo, 64, desc::kSinglePlane) == DescStatus::NotInFlavour);
  CHECK(set_field(ArrayView<uint32_t>(words, 16), m::kBaseVLo, 64, desc::kMultiPlane) == DescStatus::Ok);
  for (uint32_t st = 0; st <= static_cast<uint32_t>(DescStatus::OutOfRange); ++st) CHECK(desc_status_name(static_cast<DescStatus>(st))[0] != '?');
}

void test_texture() {
  TextureDesc t;
  t.base = 0x1'2345'6740ull;
  t.type = 2;
  t.depth = 1;
  t.width = 1920;
  t.height = 1080;
  t.format = 0x30;
  t.tile_mode = 3;
  t.pitch = 7680;
  t.mip_levels = 1;
  t.array_slice_offset = 0x10000;
  uint32_t w[16];
  CHECK(build_texture(t, w) == DescStatus::Ok);
  const uint32_t expected[16] = {0x23456740, 0x00140001, 0x021c0780, 0x00358c30, 0x3, 0, 0x1000f000, 0x10, 0, 0, 0, 0, 0, 0, 0, 0};
  for (int i = 0; i < 16; ++i) CHECK(w[i] == expected[i]);
  // UBWC: FLAG, the flag base and pitch, the array pitch and the LOGW/LOGH.
  t.flag_base = 0x2'0000'0040ull;
  t.flag_pitch = 128;
  t.flag_array_pitch = 0x2000;
  t.flag_logw = 5;
  t.flag_logh = 3;
  t.srgb = true;
  t.pitch_align_log2 = 7;
  t.min_lod_clamp = 0x100;
  CHECK(build_texture(t, w) == DescStatus::Ok);
  CHECK(w[4] == (0x3u | 1u << 2 | 1u << 5 | 0x40u));
  CHECK(w[5] == (0x2u | 2u << 17));
  CHECK(w[6] == (0xf000u | 1u << 24 | 1u << 28));
  CHECK(w[8] == (0x2u | 5u << 24 | 3u << 28));
  CHECK(w[9] == 0x100u << 19);
  // Refusals.
  TextureDesc bad = t;
  bad.base = 0x1001;
  CHECK(build_texture(bad, w) == DescStatus::Misaligned);
  bad = t;
  bad.width = 1u << 15;
  CHECK(build_texture(bad, w) == DescStatus::OutOfRange);
  bad = t;
  bad.base = 1ull << 49;
  CHECK(build_texture(bad, w) == DescStatus::OutOfRange);
  bad = t;
  bad.pitch_align_log2 = 5;
  CHECK(build_texture(bad, w) == DescStatus::OutOfRange);
  bad = t;
  bad.array_slice_offset = 0x10001;
  CHECK(build_texture(bad, w) == DescStatus::Misaligned);
  bad = t;
  bad.pitch = 1u << 21;   // line offset 2^24 bits
  CHECK(build_texture(bad, w) == DescStatus::OutOfRange);
  // A storage image: dwords 1 and 3 replaced, the rest kept.
  CHECK(build_texture(t, w) == DescStatus::Ok);
  uint32_t st[16];
  CHECK(storage_from_texture(w, 3, 4, 0x2b, st) == DescStatus::Ok);
  CHECK(st[1] == (0x1u | 3u << 17 | 4u << 20) && st[3] == 0x2b);
  for (int i : {0, 2, 4, 5, 6, 7, 8, 9}) CHECK(st[i] == w[i]);
  CHECK(storage_from_texture(w, 8, 4, 0x2b, st) == DescStatus::OutOfRange);
}

void test_multi_plane_buffer_sampler_ubo() {
  MultiPlaneDesc y;
  y.base_y = 0x1000;
  y.base_u = 0x1'0000'2000ull;
  y.base_v = 0;
  y.type = 2;
  y.width = 64;
  y.height = 32;
  y.format = 0x5a;
  y.pitch = 64;
  y.uv_pitch = 256;
  uint32_t w[16];
  CHECK(build_multi_plane(y, w) == DescStatus::Ok);
  CHECK(w[0] == 0x1000 && w[1] == (2u << 17) && w[2] == (64u | 32u << 15));
  CHECK(w[4] == 0x2000 && w[5] == 0x1 && w[8] == 0 && w[9] == (4u << 17));
  CHECK(w[7] == (1u << 24 | 1u << 26) && w[6] == 512);
  y.base_v = 0x3040;
  CHECK(build_multi_plane(y, w) == DescStatus::Ok && w[8] == 0x3040);
  y.base_v = 0x3044;
  CHECK(build_multi_plane(y, w) == DescStatus::Misaligned);

  BufferDesc b;
  b.address = 0x1'0000'0004ull;   // a byte address: no alignment
  b.elements = 0xffffffffu;
  b.struct_size_texels = 3;
  b.type = 0;
  b.format = 0x2a;
  CHECK(build_buffer(b, w) == DescStatus::Ok);
  CHECK(w[0] == 4 && w[1] == (0x1u | 3u << 20) && w[2] == 0xffffffffu && w[3] == (0x2au | 3u << 10 | 4u << 13 | 5u << 16 | 6u << 19));
  for (int i = 4; i < 16; ++i) CHECK(w[i] == 0);
  b.address = 1ull << 49;
  CHECK(build_buffer(b, w) == DescStatus::OutOfRange);

  SamplerDesc sd;
  sd.mag = 1;
  sd.min = 1;
  sd.wrap_s = 2;
  sd.lod_bias = -1;
  sd.aniso = 7;
  sd.max_lod = 0xfff;
  sd.min_lod = 0x80;
  sd.compare = 5;
  sd.unnormalized = true;
  sd.border_color_offset = 3;
  uint32_t samp[4];
  CHECK(build_sampler(sd, samp) == DescStatus::Ok);
  CHECK(samp[0] == (1u << 2 | 1u << 4 | 2u << 6 | 0x1fffu << 16 | 7u << 29));
  CHECK(samp[1] == (0xfffu | 0x80u << 12 | 5u << 26 | 1u << 31));
  CHECK(samp[2] == (3u << 7) && samp[3] == 0);
  sd.lod_bias = -4097;
  CHECK(build_sampler(sd, samp) == DescStatus::OutOfRange);
  sd.lod_bias = 4096;
  CHECK(build_sampler(sd, samp) == DescStatus::OutOfRange);
  sd.lod_bias = -4096;
  CHECK(build_sampler(sd, samp) == DescStatus::Ok && ((samp[0] >> 16) & 0x1fff) == 0x1000);

  uint32_t ubo[2];
  CHECK(build_ubo(0x1'2345'6780ull, 100, ubo) == DescStatus::Ok && ubo[0] == 0x23456780 && ubo[1] == (0x1u | 100u << 17));
  CHECK(build_ubo(1ull << 49, 1, ubo) == DescStatus::OutOfRange && build_ubo(0, 1u << 15, ubo) == DescStatus::OutOfRange);
}

}  // namespace

int main() {
  test_table();
  test_texture();
  test_multi_plane_buffer_sampler_ubo();
  if (g_failed != 0) {
    printf("AdrenoA8xxDescriptorsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA8xxDescriptorsTest: all passed\n");
  return 0;
}
