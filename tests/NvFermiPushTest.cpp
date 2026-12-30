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

// Push-buffer packing of 10.6 (NvFermiPush): header words worked out by hand from the table of 10.6 (increasing, non-increasing,
// immediate; runs cut at 2047), the unpacker for all four header types, a round trip of the whole 11.5 screen setup and of draw-state
// streams, and every refusal: bad methods and subchannels, short outputs, unknown header types, zero counts, truncated data (every
// truncation of a packed stream) and bit flips in the header type.
#include <initializer_list>
#include "FakeNvFermiCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermi3dState.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiPush.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiScreen.hpp"

using namespace hardware::nv_fermi;

namespace {

constexpr uint32_t kMax = 8192;
NvFermiPushMethod g_methods[kMax];
NvFermiPushMethod g_back[kMax];
uint32_t g_words[kMax * 2];

bool same(uint32_t n, uint32_t m) {
  if (n != m) return false;
  for (uint32_t i = 0; i < n; ++i) {
    if (g_methods[i].method != g_back[i].method || g_methods[i].value != g_back[i].value ||
        g_methods[i].subchannel != g_back[i].subchannel) {
      printf("  method %u differs: %x=%x/%u vs %x=%x/%u\n", i, g_methods[i].method, g_methods[i].value, g_methods[i].subchannel,
             g_back[i].method, g_back[i].value, g_back[i].subchannel);
      return false;
    }
  }
  return true;
}

bool round_trip(uint32_t n) {
  uint32_t words = 0;
  if (nvf_push_pack(ArrayView<const NvFermiPushMethod>(g_methods, n), ArrayView<uint32_t>(g_words, kMax * 2), &words) != NvFermiStatus::Ok) {
    return false;
  }
  if (words != nvf_push_pack_count(ArrayView<const NvFermiPushMethod>(g_methods, n))) return false;
  uint32_t back = 0;
  if (nvf_push_unpack(ArrayView<const uint32_t>(g_words, words), ArrayView<NvFermiPushMethod>(g_back, kMax), &back) != NvFermiStatus::Ok) {
    return false;
  }
  return same(n, back);
}

void test_headers() {
  // 3D subchannel: 0x0800, 0x0804, 0x0808 in a row; then 0x2390 three times; then one small value; then one large; then subchannel 3.
  const NvFermiPushMethod in[] = {
      {0x0800, 0x12, 0}, {0x0804, 0x34567a00, 0}, {0x0808, 640, 0},
      {0x2390, 1, 0},    {0x2390, 2, 0},          {0x2390, 3, 0},
      {0x0110, 0x1fff, 0},
      {0x0d78, 0x2000, 0},
      {0x02ac, 3, 3},
  };
  uint32_t words[32];
  uint32_t n = 0;
  CHECK(nvf_push_pack(ArrayView<const NvFermiPushMethod>(in, 9), ArrayView<uint32_t>(words, 32), &n) == NvFermiStatus::Ok);
  CHECK(n == 4 + 4 + 1 + 2 + 1);
  CHECK(words[0] == (0x20000000u | (3u << 16) | (0x0800u >> 2)));   // increasing, count 3
  CHECK(words[1] == 0x12 && words[2] == 0x34567a00 && words[3] == 640);
  CHECK(words[4] == (0x60000000u | (3u << 16) | (0x2390u >> 2)));   // non-increasing, count 3
  CHECK(words[5] == 1 && words[6] == 2 && words[7] == 3);
  CHECK(words[8] == (0x80000000u | (0x1fffu << 16) | (0x0110u >> 2)));   // immediate: 0x1fff fits 13 bits
  CHECK(words[9] == (0x20000000u | (1u << 16) | (0x0d78u >> 2)) && words[10] == 0x2000);   // 0x2000 does not
  CHECK(words[11] == (0x80000000u | (3u << 16) | (3u << 13) | (0x02acu >> 2)));
  CHECK(nvf_push_pack_count(ArrayView<const NvFermiPushMethod>(in, 9)) == 12);
  // A run on another subchannel at the next address is a new header.
  const NvFermiPushMethod split[] = {{0x0100, 0x5000, 0}, {0x0104, 0x6000, 1}};
  CHECK(nvf_push_pack(ArrayView<const NvFermiPushMethod>(split, 2), ArrayView<uint32_t>(words, 32), &n) == NvFermiStatus::Ok && n == 4);
  CHECK(words[0] == (0x20000000u | (1u << 16) | (0x0100u >> 2)) && words[2] == (0x20000000u | (1u << 16) | (1u << 13) | (0x0104u >> 2)));
  // The highest method and subchannel.
  const NvFermiPushMethod top[] = {{0x3ffc, 0, 7}};
  CHECK(nvf_push_pack(ArrayView<const NvFermiPushMethod>(top, 1), ArrayView<uint32_t>(words, 32), &n) == NvFermiStatus::Ok && n == 1);
  CHECK(words[0] == (0x80000000u | (7u << 13) | 0xfffu));
  // Empty input: nothing.
  CHECK(nvf_push_pack(ArrayView<const NvFermiPushMethod>(), ArrayView<uint32_t>(), &n) == NvFermiStatus::Ok && n == 0);
}

void test_long_runs() {
  // 5000 consecutive methods would leave the method field; use 5000 writes to one method and 3000 consecutive methods instead.
  for (uint32_t i = 0; i < 5000; ++i) g_methods[i] = {0x2390, 0x10000 + i, 0};
  uint32_t n = 0;
  CHECK(nvf_push_pack(ArrayView<const NvFermiPushMethod>(g_methods, 5000), ArrayView<uint32_t>(g_words, kMax * 2), &n) == NvFermiStatus::Ok);
  CHECK(n == 5000 + 3);   // 2047 + 2047 + 906
  CHECK(g_words[0] == (0x60000000u | (2047u << 16) | (0x2390u >> 2)));
  CHECK(g_words[2048] == (0x60000000u | (2047u << 16) | (0x2390u >> 2)));
  CHECK(g_words[4096] == (0x60000000u | (906u << 16) | (0x2390u >> 2)));
  CHECK(round_trip(5000));
  for (uint32_t i = 0; i < 3000; ++i) g_methods[i] = {0x4 * i, 0x4000 + i, 2};
  CHECK(nvf_push_pack(ArrayView<const NvFermiPushMethod>(g_methods, 3000), ArrayView<uint32_t>(g_words, kMax * 2), &n) == NvFermiStatus::Ok);
  CHECK(n == 3000 + 2);
  CHECK(g_words[0] == (0x20000000u | (2047u << 16) | (2u << 13)));
  CHECK(g_words[2048] == (0x20000000u | (953u << 16) | (2u << 13) | 2047u));
  CHECK(round_trip(3000));
}

void test_round_trips() {
  // The whole screen setup of 11.5 (every subchannel, macros included).
  const uint32_t macro[] = {0x00000011, 0x00000091, 0x00000021};
  const NvFermiScreenMacro macros[] = {{0, ArrayView<const uint32_t>(macro, 3)}, {5, ArrayView<const uint32_t>(macro, 2)}};
  NvFermiScreenConfig c;
  c.class_3d = 0x9197;
  c.class_compute = 0x91c0;
  c.notify_address = 0x0000100010ull;
  c.code_address = 0x0000200000ull;
  c.runout_address = 0x0000300100ull;
  c.local_address = 0x0001000000ull;
  c.local_size = 0x3080000;
  c.poly_cache_address = 0x0000400000ull;
  c.texture_pool_address = 0x0000600000ull;
  c.macros = ArrayView<const NvFermiScreenMacro>(macros, 2);
  uint32_t n = 0;
  CHECK(nvf_screen_setup_methods(c, ArrayView<NvFermiPushMethod>(g_methods, kMax), &n) == NvFermiStatus::Ok);
  CHECK(n > 100 && round_trip(n));
  // Fewer words than methods: the packing groups runs.
  CHECK(nvf_push_pack_count(ArrayView<const NvFermiPushMethod>(g_methods, n)) <= 2 * n);
  // Draw-state streams back to back.
  NvFermi3dFramebuffer fb;
  fb.color_count = 2;
  for (uint32_t i = 0; i < 2; ++i) {
    fb.color[i].address = 0x1000000ull * (i + 1);
    fb.color[i].width = 256;
    fb.color[i].height = 256;
    fb.color[i].format = 0xcf;
  }
  fb.clip_width = fb.clip_height = 256;
  uint32_t total = 0;
  CHECK(nvf_3d_framebuffer_methods(fb, ArrayView<NvFermiPushMethod>(g_methods, kMax), &n) == NvFermiStatus::Ok);
  total += n;
  const uint32_t constants[] = {1, 2, 3, 4, 5, 6, 7, 8};
  CHECK(nvf_3d_constant_load_methods(0x100000, 0x100, 0, ArrayView<const uint32_t>(constants, 8),
                                     ArrayView<NvFermiPushMethod>(g_methods + total, kMax - total), &n) == NvFermiStatus::Ok);
  total += n;
  NvFermi3dDraw d;
  d.count = 3;
  d.instances = 2;
  CHECK(nvf_3d_draw_methods(d, ArrayView<NvFermiPushMethod>(g_methods + total, kMax - total), &n) == NvFermiStatus::Ok);
  total += n;
  CHECK(nvf_3d_fence_methods(0x200000, 7, ArrayView<NvFermiPushMethod>(g_methods + total, kMax - total), &n) == NvFermiStatus::Ok);
  total += n;
  CHECK(round_trip(total));
}

void test_unpack_forms() {
  // Increase once: the first word to the method, the rest to method + 4.
  const uint32_t once[] = {0xa0000000u | (3u << 16) | (1u << 13) | (0x0300u >> 2), 10, 11, 12};
  uint32_t n = 0;
  CHECK(nvf_push_unpack(ArrayView<const uint32_t>(once, 4), ArrayView<NvFermiPushMethod>(g_back, kMax), &n) == NvFermiStatus::Ok && n == 3);
  CHECK(g_back[0].method == 0x0300 && g_back[0].value == 10 && g_back[0].subchannel == 1);
  CHECK(g_back[1].method == 0x0304 && g_back[1].value == 11);
  CHECK(g_back[2].method == 0x0304 && g_back[2].value == 12);
  // Unknown types: 0 (group 0), 2, 6 and 7 (end of segment) are refused.
  for (const uint32_t type : {0u, 2u, 6u, 7u}) {
    const uint32_t w[] = {(type << 29) | (1u << 16) | 0x40u, 5};
    CHECK(nvf_push_unpack(ArrayView<const uint32_t>(w, 2), ArrayView<NvFermiPushMethod>(g_back, kMax), &n) == NvFermiStatus::BadArgument);
  }
  // A count of 0.
  const uint32_t zero[] = {0x20000000u | 0x40u};
  CHECK(nvf_push_unpack(ArrayView<const uint32_t>(zero, 1), ArrayView<NvFermiPushMethod>(g_back, kMax), &n) == NvFermiStatus::BadArgument);
  // Every truncation of a packed stream that cuts a run's data is refused; one that ends on a header boundary decodes a prefix.
  const NvFermiPushMethod in[] = {{0x0800, 1, 0}, {0x0804, 2, 0}, {0x0808, 3, 0}, {0x2390, 4, 0}, {0x2390, 5, 0}, {0x0110, 6, 0}};
  uint32_t words[16];
  uint32_t w = 0;
  CHECK(nvf_push_pack(ArrayView<const NvFermiPushMethod>(in, 6), ArrayView<uint32_t>(words, 16), &w) == NvFermiStatus::Ok && w == 8);
  constexpr bool kBoundary[] = {true, false, false, false, true, false, false, true, true};   // after 0, 4, 7, 8 words
  for (uint32_t cut = 0; cut <= w; ++cut) {
    const NvFermiStatus s = nvf_push_unpack(ArrayView<const uint32_t>(words, cut), ArrayView<NvFermiPushMethod>(g_back, kMax), &n);
    CHECK((s == NvFermiStatus::Ok) == kBoundary[cut]);
  }
  // Bit flips in every bit of the header type of the first header: a known type still decodes, an unknown one is refused, never a
  // read past the end.
  for (uint32_t bit = 29; bit < 32; ++bit) {
    uint32_t flipped[16];
    for (uint32_t i = 0; i < w; ++i) flipped[i] = words[i];
    flipped[0] ^= 1u << bit;
    const uint32_t type = flipped[0] >> 29;
    const NvFermiStatus s = nvf_push_unpack(ArrayView<const uint32_t>(flipped, w), ArrayView<NvFermiPushMethod>(g_back, kMax), &n);
    const bool known = type == 1 || type == 3 || type == 4 || type == 5;
    CHECK(!known ? s == NvFermiStatus::BadArgument : (s == NvFermiStatus::Ok || s == NvFermiStatus::BadArgument));
  }
  // Short output.
  CHECK(nvf_push_unpack(ArrayView<const uint32_t>(words, w), ArrayView<NvFermiPushMethod>(g_back, 5), &n) == NvFermiStatus::NoSpace);
  CHECK(nvf_push_unpack(ArrayView<const uint32_t>(words, w), ArrayView<NvFermiPushMethod>(g_back, 6), &n) == NvFermiStatus::Ok && n == 6);
  CHECK(nvf_push_unpack(ArrayView<const uint32_t>(words, w), ArrayView<NvFermiPushMethod>(g_back, 6), nullptr) == NvFermiStatus::BadArgument);
}

void test_refusals() {
  uint32_t words[8];
  uint32_t n = 99;
  const NvFermiPushMethod misaligned[] = {{0x0802, 1, 0}};
  CHECK(nvf_push_pack(ArrayView<const NvFermiPushMethod>(misaligned, 1), ArrayView<uint32_t>(words, 8), &n) == NvFermiStatus::BadArgument);
  CHECK(nvf_push_pack_count(ArrayView<const NvFermiPushMethod>(misaligned, 1)) == 0);
  const NvFermiPushMethod high[] = {{0x4000, 1, 0}};
  CHECK(nvf_push_pack(ArrayView<const NvFermiPushMethod>(high, 1), ArrayView<uint32_t>(words, 8), &n) == NvFermiStatus::BadArgument);
  const NvFermiPushMethod subc[] = {{0x0100, 1, 8}};
  CHECK(nvf_push_pack(ArrayView<const NvFermiPushMethod>(subc, 1), ArrayView<uint32_t>(words, 8), &n) == NvFermiStatus::BadArgument);
  const NvFermiPushMethod ok[] = {{0x0100, 0x10000, 0}, {0x0104, 2, 0}};
  CHECK(nvf_push_pack(ArrayView<const NvFermiPushMethod>(ok, 2), ArrayView<uint32_t>(words, 2), &n) == NvFermiStatus::NoSpace && n == 99);
  CHECK(nvf_push_pack(ArrayView<const NvFermiPushMethod>(ok, 2), ArrayView<uint32_t>(words, 3), &n) == NvFermiStatus::Ok && n == 3);
  CHECK(nvf_push_pack(ArrayView<const NvFermiPushMethod>(ok, 2), ArrayView<uint32_t>(words, 3), nullptr) == NvFermiStatus::BadArgument);
}

}  // namespace

int main() {
  test_headers();
  test_long_runs();
  test_round_trips();
  test_unpack_forms();
  test_refusals();
  return nvfermitest::report("NvFermiPushTest");
}
