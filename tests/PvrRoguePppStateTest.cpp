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

// The PowerVR Rogue PPP state block and the integer binary32 arithmetic beside it (PowerVrRogue/PvrRoguePppState, PvrRogueFloat): add, sub,
// half, div and the ratio conversion against the host's float arithmetic on random and edge bit patterns (denormals, infinities, NaNs, signed
// zeros, carries into a new binade, overflow); the viewport transform words against float; the block's header bits, its word order (each word a
// distinct marker), the view_port_count minus one, the 31-dword limit, ISPCTL without the front ISPA, and a too small destination.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <random>
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueCsbPack.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueFloat.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRoguePppState.hpp"

using namespace hardware;
using namespace hardware::pvr_rogue;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

uint32_t bits(float f) {
  uint32_t b;
  memcpy(&b, &f, 4);
  return b;
}
float value(uint32_t b) {
  float f;
  memcpy(&f, &b, 4);
  return f;
}
bool same(uint32_t a, uint32_t b) { return a == b || (f32::is_nan(a) && f32::is_nan(b)); }

uint32_t host_add(uint32_t a, uint32_t b) {
  volatile float x = value(a), y = value(b);
  return bits(x + y);
}
uint32_t host_sub(uint32_t a, uint32_t b) {
  volatile float x = value(a), y = value(b);
  return bits(x - y);
}
uint32_t host_div(uint32_t a, uint32_t b) {
  volatile float x = value(a), y = value(b);
  return bits(x / y);
}
uint32_t host_half(uint32_t a) {
  volatile float x = value(a);
  return bits(x * 0.5f);
}

int g_mismatch_report = 0;
void compare(const char* what, uint32_t a, uint32_t b, uint32_t got, uint32_t want) {
  if (same(got, want)) return;
  ++g_failed;
  if (g_mismatch_report++ < 20) printf("FAILED %s(%08X, %08X): %08X, host %08X\n", what, a, b, got, want);
}

void test_float() {
  static const uint32_t kEdges[] = {0x00000000, 0x80000000, 0x00000001, 0x80000001, 0x007FFFFF, 0x00800000, 0x00800001, 0x3F800000, 0xBF800000,
                                    0x3F800001, 0x3FFFFFFF, 0x4B800000, 0x4B7FFFFF, 0x33800000, 0x33800001, 0x7F7FFFFF, 0xFF7FFFFF, 0x7F800000,
                                    0xFF800000, 0x7FC00000, 0x7F800001, 0xFFC12345, 0x34000000, 0x3E89309C, 0x3FDDB3D9, 0x00400000};
  for (uint32_t a : kEdges) {
    compare("half", a, 0, f32::half(a), host_half(a));
    for (uint32_t b : kEdges) {
      compare("add", a, b, f32::add(a, b), host_add(a, b));
      compare("sub", a, b, f32::sub(a, b), host_sub(a, b));
      compare("div", a, b, f32::div(a, b), host_div(a, b));
    }
  }
  std::mt19937 rng(77);
  for (int i = 0; i < 400000; ++i) {
    uint32_t a = rng(), b = rng();
    // Half of the pairs with close exponents, where cancellation and carries happen.
    if (i & 1) b = ((a & 0xFF800000u) ^ (rng() & 0x80000000u) ^ ((rng() % 3) << 23)) | (b & 0x7FFFFFu);
    if (i % 7 == 0) a &= 0x807FFFFFu;   // denormals
    compare("add", a, b, f32::add(a, b), host_add(a, b));
    compare("sub", a, b, f32::sub(a, b), host_sub(a, b));
    compare("div", a, b, f32::div(a, b), host_div(a, b));
    compare("half", a, 0, f32::half(a), host_half(a));
  }
  // Ratios and integers.
  uint32_t out = 0;
  for (int i = 0; i < 100000; ++i) {
    const uint32_t n = rng() >> (rng() % 32), d = 1 + (rng() >> (rng() % 32));
    CHECK(f32::from_ratio(n, d, 0, false, &out));
    volatile float fn = float(double(n)), fd = float(double(d));
    // Only exact when n and d are representable: below 2^24.
    if (n < (1u << 24) && d < (1u << 24)) compare("ratio", n, d, out, bits(fn / fd));
    const uint64_t big = (uint64_t(rng()) << 32 | rng()) >> (rng() % 64);
    volatile float fb = float(big);
    compare("uint", uint32_t(big >> 32), uint32_t(big), f32::from_uint(big), bits(fb));
  }
  CHECK(f32::from_ratio(3, 4, -200, false, &out) && out == bits(0.75f * 0x1p-100f * 0x1p-100f));   // a denormal
  CHECK(f32::from_ratio(1, 1, 200, true, &out) && out == 0xFF800000);                              // overflow: -inf
  CHECK(f32::from_ratio(0, 5, 0, true, &out) && out == 0x80000000);
  CHECK(!f32::from_ratio(1, 0, 0, false, &out));
  CHECK(!f32::from_ratio(1, uint64_t{1} << 32, 0, false, &out));
}

void test_viewport() {
  std::mt19937 rng(5);
  for (int i = 0; i < 20000; ++i) {
    const float x = float(int(rng() % 8192) - 4096) + float(rng() % 256) / 256.0f, y = float(rng() % 4096) * 0.37f;
    const float w = float(1 + rng() % 8192) * 1.25f, h = -float(1 + rng() % 8192);   // a flipped viewport has a negative height
    const float zmin = float(rng() % 1000) / 1000.0f, zmax = float(rng() % 1000) / 999.0f;
    PppViewport v{bits(x), bits(y), bits(w), bits(h), bits(zmin), bits(zmax)};
    const PppViewportWords out = ppp_viewport_words(v);
    volatile float hw = w / 2, hh = h / 2;
    volatile float a0 = x + hw, a1 = y + hh, m2 = zmax - zmin;
    CHECK(out.m0 == bits(hw) && out.a0 == bits(a0) && out.m1 == bits(hh) && out.a1 == bits(a1) && out.m2 == bits(m2) && out.a2 == bits(zmin));
  }
  CHECK(kPppWclampMesa == bits(1e-13f));
}

uint32_t header_bit(const csb::Field& f) { return 1u << f.low; }

void test_block() {
  using H = csb::ta::StateHeader;
  uint32_t out[31] = {};
  uint32_t n = 0;
  // Only the header.
  PppState empty;
  CHECK(encode_ppp_state(empty, ArrayView<uint32_t>(out), &n) == CsStatus::Ok && n == 1 && out[0] == 0);
  // Every group, each word a marker, in the document's order.
  PppState s;
  s.ispctl_present = true;
  s.ispctl = 0x101;
  s.ispa_front_present = true;
  s.ispa_front = 0x102;
  s.ispb_front_present = true;
  s.ispb_front = 0x103;
  s.ispa_back_present = true;
  s.ispa_back = 0x104;
  s.ispb_back_present = true;
  s.ispb_back = 0x105;
  s.dbsc_present = true;
  s.depth_bias_index = 0x1234;
  s.scissor_index = 0x5678;
  s.pds_state_ptr0_present = true;
  s.pds_shaderbase = 0x107;
  s.pds_texunicodebase = 0x108;
  s.pds_sizeinfo1 = 0x109;
  s.pds_sizeinfo2 = 0x10A;
  s.pds_varyingbase_present = true;
  s.pds_varyingbase = 0x10B;
  s.pds_texturedatabase_present = true;
  s.pds_texturedatabase = 0x10C;
  s.pds_uniformdatabase_present = true;
  s.pds_uniformdatabase = 0x10D;
  s.region_clip_present = true;
  s.region_clip0 = 0x10E;
  s.region_clip1 = 0x10F;
  s.viewport_count = 1;
  s.viewports[0] = PppViewportWords{0x110, 0x111, 0x112, 0x113, 0x114, 0x115};
  s.wclamp_present = true;
  s.output_select_present = true;
  s.output_select = 0x117;
  s.varying_present[0] = s.varying_present[1] = s.varying_present[2] = true;
  s.varying[0] = 0x118;
  s.varying[1] = 0x119;
  s.varying[2] = 0x11A;
  s.ppp_ctrl_present = true;
  s.ppp_ctrl = 0x11B;
  s.stream_out_size_present = true;
  s.stream_out0 = 0x11C;
  s.stream_out_program_present = true;
  s.stream_out1 = 0x11D;
  s.stream_out2 = 0x11E;
  CHECK(encode_ppp_state(s, ArrayView<uint32_t>(out), &n) == CsStatus::Ok && n == 31);
  const uint32_t all = header_bit(H::pres_ispctl) | header_bit(H::pres_ispctl_fa) | header_bit(H::pres_ispctl_fb) | header_bit(H::pres_ispctl_ba) |
                       header_bit(H::pres_ispctl_bb) | header_bit(H::pres_ispctl_dbsc) | header_bit(H::pres_pds_state_ptr0) |
                       header_bit(H::pres_pds_state_ptr1) | header_bit(H::pres_pds_state_ptr2) | header_bit(H::pres_pds_state_ptr3) |
                       header_bit(H::pres_region_clip) | header_bit(H::pres_viewport) | header_bit(H::pres_wclamp) | header_bit(H::pres_outselects) |
                       header_bit(H::pres_varying_word0) | header_bit(H::pres_varying_word1) | header_bit(H::pres_varying_word2) |
                       header_bit(H::pres_ppp_ctrl) | header_bit(H::pres_stream_out_size) | header_bit(H::pres_stream_out_program);
  CHECK(out[0] == all);   // view_port_count 0: one viewport
  CHECK(all == 0x00FF0FFF);
  const uint32_t expected[31] = {all,   0x101, 0x102, 0x103, 0x104, 0x105, 0x12345678, 0x107, 0x108, 0x109, 0x10A, 0x10B, 0x10C, 0x10D, 0x10E, 0x10F,
                                 0x110, 0x111, 0x112, 0x113, 0x114, 0x115, kPppWclampMesa, 0x117, 0x118, 0x119, 0x11A, 0x11B, 0x11C, 0x11D, 0x11E};
  CHECK(memcmp(out, expected, sizeof(expected)) == 0);
  // One more word does not fit.
  PppState over = s;
  over.viewport_count = 2;
  CHECK(encode_ppp_state(over, ArrayView<uint32_t>(out), &n) == CsStatus::Invalid && n == 0);
  // Five viewports exactly fill the block; the header counts four.
  PppState five;
  five.viewport_count = 5;
  for (uint32_t i = 0; i < 5; ++i) five.viewports[i] = PppViewportWords{i, i, i, i, i, 0x200 + i};
  CHECK(encode_ppp_state(five, ArrayView<uint32_t>(out), &n) == CsStatus::Ok && n == 31);
  CHECK(out[0] == (header_bit(H::pres_viewport) | 4u << H::view_port_count.low) && out[30] == 0x204);
  five.viewport_count = 6;
  CHECK(encode_ppp_state(five, ArrayView<uint32_t>(out), &n) == CsStatus::Invalid);
  // ISPCTL needs the front-face ISPA.
  PppState isp;
  isp.ispctl_present = true;
  CHECK(encode_ppp_state(isp, ArrayView<uint32_t>(out), &n) == CsStatus::Invalid);
  // A destination too small: nothing written.
  uint32_t small[3] = {7, 7, 7};
  CHECK(encode_ppp_state(s, ArrayView<uint32_t>(small), &n) == CsStatus::Invalid && n == 0 && small[0] == 7);
  // The VDM block that points at it.
  CsBlock b;
  CHECK(encode_ppp_state_update(0x40'0000'1000, 31, &b) == CsStatus::Ok && b.words[0] == (31u << 8 | 0x40));
}

}  // namespace

int main() {
  test_float();
  test_viewport();
  test_block();
  if (g_failed) {
    printf("PvrRoguePppStateTest: %d failed\n", g_failed);
    return 1;
  }
  printf("PvrRoguePppStateTest: all passed\n");
  return 0;
}
