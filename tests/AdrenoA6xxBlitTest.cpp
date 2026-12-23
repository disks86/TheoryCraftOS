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

// Host test of the 2D engine (docs/Hardware/Qualcomm/AdrenoA6xx.md 11.9, section 16): the integer float conversions against the host FPU, the
// IFMT choice per hardware format, the fill-colour encoding, fills, copies and buffer copies decoded back register by register with the quirk
// brackets of each part, the Z24S8 aspect blends, and every refusal (nothing appended).
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAdrenoA6xxStream.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxBlit.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsTables.hpp"

using namespace hardware;
using namespace hardware::adreno_a6xx;
using namespace hardware::adreno_a6xx::reg::gpu;
using adreno_cs::Generation;
using drivertest::DmaArena;
namespace op = hardware::adreno_cs::op;
namespace fmt6 = hardware::adreno_a6xx::formats::fmt6;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

DmaArena g_arena;
const EventTarget kTarget{0x10000, 1};

StreamDevice device(uint16_t revn) {
  const Optional<StreamDevice> d = stream_device(revn, 0);
  if (!d) {
    printf("FAILED: no stream device for %u\n", revn);
    ++g_failed;
    return StreamDevice{};
  }
  return *d;
}

template <typename F>
void expect_refused(int line, F emit) {
  List<uint32_t> list(g_arena);
  StreamWriter w(Generation::A6xx, list);
  emit(w);
  if (w.ok() || list.count() != 0) {
    printf("FAILED line %d: not refused (ok %d, %llu dwords)\n", line, w.ok(), (unsigned long long)list.count());
    ++g_failed;
  }
}

uint32_t f32_bits(float f) {
  uint32_t b;
  memcpy(&b, &f, 4);
  return b;
}

// A 16-bit float of a positive double, rounded toward zero (the reference for ratio_to_f16_bits_rtz).
uint16_t f16_rtz(double q) {
  if (q == 0) return 0;
  int e;
  const double m = frexp(q, &e);   // q = m * 2^e, m in [0.5, 1)
  const int exponent = e - 1;      // q = 1.x * 2^exponent
  if (exponent > 15) return 0x7bff;
  if (exponent < -14) return static_cast<uint16_t>(floor(ldexp(q, 24)));
  const uint32_t mant = static_cast<uint32_t>(floor(ldexp(m, 11))) & 0x3ff;
  return static_cast<uint16_t>(((exponent + 15) << 10) | mant);
}

void test_conversions() {
  uint32_t mismatches = 0;
  for (uint32_t d : {255u, 1023u, 65535u, 127u, 31u, 63u, 3u, 1u}) {
    for (uint32_t n = 0; n <= d; n += (d > 4096 ? 7 : 1)) {
      const uint32_t f32 = f32_bits(static_cast<float>(n) / static_cast<float>(d));
      const uint16_t f16 = f16_rtz(static_cast<double>(n) / d);
      const bool bad = ratio_to_f32_bits(n, d) != f32 || ratio_to_f32_bits(-static_cast<int64_t>(n), d) != (n == 0 ? 0 : f32 | 0x80000000u) ||
                       ratio_to_f16_bits_rtz(n, d) != f16 || (n != 0 && ratio_to_f16_bits_rtz(-static_cast<int64_t>(n), d) != (0x8000 | f16));
      if (bad && mismatches < 8) {
        printf("  %u/%u: f32 0x%x want 0x%x, f16 0x%x want 0x%x\n", n, d, ratio_to_f32_bits(n, d), f32, ratio_to_f16_bits_rtz(n, d), f16);
      }
      mismatches += bad;
    }
  }
  CHECK_EQ(mismatches, 0);
  CHECK_EQ(ratio_to_f32_bits(1, 1), 0x3f800000);
  CHECK_EQ(ratio_to_f32_bits(1, 3), f32_bits(1.0f / 3.0f));
  CHECK_EQ(ratio_to_f32_bits(1000000, 1), f32_bits(1000000.0f));
  CHECK_EQ(ratio_to_f32_bits(16777217, 1), f32_bits(16777216.0f));    // tie, to even
  CHECK_EQ(ratio_to_f32_bits(16777219, 1), f32_bits(16777220.0f));    // tie, to even (up)
  CHECK_EQ(ratio_to_f32_bits(1, 1ull << 40), f32_bits(ldexpf(1.0f, -40)));
  CHECK_EQ(ratio_to_f32_bits(5, 0), 0);
  CHECK_EQ(ratio_to_f16_bits_rtz(1, 1), 0x3c00);
  CHECK_EQ(ratio_to_f16_bits_rtz(1, 3), 0x3555);
  CHECK_EQ(ratio_to_f16_bits_rtz(100000, 1), 0x7bff);
  CHECK_EQ(ratio_to_f16_bits_rtz(1, 1u << 24), 0x0001);
  CHECK_EQ(ratio_to_f16_bits_rtz(1, 1u << 25), 0);
  CHECK_EQ(ratio_to_f16_bits_rtz(65504, 1), 0x7bff);
  CHECK_EQ(ratio_to_f16_bits_rtz(2048 + 1, 1), 0x6800);   // 2049 truncates to 2048
}

void test_ifmt() {
  struct Case { uint8_t code; bool srgb; int want; };   // -1: refused
  const Case cases[] = {
      {fmt6::k8_8_8_8_UNORM, false, int(Ifmt2d::Unorm8)},   {fmt6::k8_8_8_8_UNORM, true, int(Ifmt2d::Unorm8Srgb)},
      {fmt6::k8_8_8_8_SNORM, false, int(Ifmt2d::Unorm8)},   {fmt6::k8_8_8_8_UINT, false, int(Ifmt2d::Int8)},
      {fmt6::k8_SINT, false, int(Ifmt2d::Int8)},            {fmt6::k5_6_5_UNORM, false, int(Ifmt2d::Unorm8)},
      {fmt6::k4_4_4_4_UNORM, false, int(Ifmt2d::Unorm8)},   {fmt6::kA8_UNORM, false, int(Ifmt2d::Unorm8)},
      {fmt6::k10_10_10_2_UNORM_DEST, false, int(Ifmt2d::Float16)}, {fmt6::k10_10_10_2_UINT, false, int(Ifmt2d::Int16)},
      {fmt6::k11_11_10_FLOAT, false, int(Ifmt2d::Float16)}, {fmt6::k16_FLOAT, false, int(Ifmt2d::Float16)},
      {fmt6::k16_16_16_16_FLOAT, false, int(Ifmt2d::Float16)}, {fmt6::k16_UNORM, false, int(Ifmt2d::Float32)},
      {fmt6::k16_16_SNORM, false, int(Ifmt2d::Float32)},    {fmt6::k16_UINT, false, int(Ifmt2d::Int16)},
      {fmt6::k16_16_16_16_SINT, false, int(Ifmt2d::Int16)}, {fmt6::k32_FLOAT, false, int(Ifmt2d::Float32)},
      {fmt6::k32_32_32_32_UINT, false, int(Ifmt2d::Int32)}, {fmt6::k32_SINT, false, int(Ifmt2d::Int32)},
      {fmt6::kZ24_UNORM_S8_UINT, false, int(Ifmt2d::Unorm8)}, {fmt6::kZ24_UNORM_S8_UINT_AS_R8G8B8A8, false, int(Ifmt2d::Unorm8)},
      {fmt6::k16_FLOAT, true, -1},                          {fmt6::k8_8_8_8_UINT, true, -1},
      {fmt6::kZ24_UNORM_S8_UINT, true, -1},                 {fmt6::k9_9_9_E5_FLOAT, false, -1},
      {fmt6::kETC2_RGB8, false, -1},                        {fmt6::kASTC_4x4, false, -1},
      {0xff, false, -1},
  };
  for (const Case& c : cases) {
    const Optional<Ifmt2d> got = blit_ifmt(c.code, c.srgb);
    if (c.want < 0) {
      if (got) printf("FAILED: fmt 0x%x srgb %d not refused\n", c.code, c.srgb), ++g_failed;
    } else if (!got || int(*got) != c.want) {
      printf("FAILED: fmt 0x%x srgb %d ifmt %d, expected %d\n", c.code, c.srgb, got ? int(*got) : -1, c.want);
      ++g_failed;
    }
  }
  CHECK(blit_ifmt_for_copy(fmt6::k9_9_9_E5_FLOAT, false).has_value() && *blit_ifmt_for_copy(fmt6::k9_9_9_E5_FLOAT, false) == Ifmt2d::Float16);
  CHECK(!blit_ifmt_for_copy(fmt6::k9_9_9_E5_FLOAT, true).has_value());
  CHECK(hw_channels(fmt6::k8_8_8_8_UNORM) != nullptr && hw_channels(fmt6::k8_8_8_8_UNORM)->channels == 4);
  CHECK(hw_channels(0x01) == nullptr);
  CHECK(!blit_ifmt(0x01, false).has_value());
}

ChannelValues cv(uint32_t a, uint32_t b = 0, uint32_t c = 0, uint32_t d = 0) {
  ChannelValues v;
  v.value[0] = a; v.value[1] = b; v.value[2] = c; v.value[3] = d;
  return v;
}

void check_clear(int line, uint8_t code, bool srgb, ChannelValues in, ChannelValues want) {
  const Optional<ChannelValues> got = blit_clear_value(code, srgb, in);
  if (!got) {
    printf("FAILED line %d: refused\n", line);
    ++g_failed;
    return;
  }
  for (int i = 0; i < 4; ++i) {
    if (got->value[i] != want.value[i]) {
      printf("FAILED line %d: channel %d = 0x%x, expected 0x%x\n", line, i, got->value[i], want.value[i]);
      ++g_failed;
    }
  }
}

void test_clear_values() {
  check_clear(__LINE__, fmt6::k8_8_8_8_UNORM, false, cv(1, 2, 3, 255), cv(1, 2, 3, 255));
  check_clear(__LINE__, fmt6::k8_8_8_8_UNORM, true, cv(0x80, 0, 0, 0xff), cv(0x80, 0, 0, 0xff));
  check_clear(__LINE__, fmt6::k5_6_5_UNORM, false, cv(31, 63, 16), cv(255, 255, 132));
  check_clear(__LINE__, fmt6::k4_4_4_4_UNORM, false, cv(15, 0, 8, 1), cv(255, 0, 136, 17));
  check_clear(__LINE__, fmt6::k8_8_SNORM, false, cv(0x80, 0x7f), cv(0xffffff80u, 0x7f));
  check_clear(__LINE__, fmt6::k8_8_8_8_SINT, false, cv(0xff, 0x80, 1, 0), cv(0xffffffffu, 0xffffff80u, 1, 0));
  check_clear(__LINE__, fmt6::k8_8_8_8_UINT, false, cv(0xff, 0x80, 1, 0), cv(0xff, 0x80, 1, 0));
  check_clear(__LINE__, fmt6::k16_UNORM, false, cv(65535), cv(0x3f800000));
  check_clear(__LINE__, fmt6::k16_UNORM, false, cv(32768), cv(f32_bits(32768.0f / 65535.0f)));
  check_clear(__LINE__, fmt6::k16_16_SNORM, false, cv(0x8000, 0x8001), cv(0xbf800000u, 0xbf800000u));
  check_clear(__LINE__, fmt6::k16_16_SNORM, false, cv(0x4000, 0), cv(f32_bits(16384.0f / 32767.0f), 0));
  check_clear(__LINE__, fmt6::k16_16_16_16_FLOAT, false, cv(0x3c00, 0xbc00, 0, 0x7bff), cv(0x3c00, 0xbc00, 0, 0x7bff));
  check_clear(__LINE__, fmt6::k11_11_10_FLOAT, false, cv(0x3c00, 0x3800, 0), cv(0x3c00, 0x3800, 0));
  check_clear(__LINE__, fmt6::k10_10_10_2_UNORM_DEST, false, cv(1023, 0, 512, 3), cv(0x3c00, 0, f16_rtz(512.0 / 1023), 0x3c00));
  check_clear(__LINE__, fmt6::k10_10_10_2_UINT, false, cv(1023, 0, 512, 3), cv(1023, 0, 512, 3));
  check_clear(__LINE__, fmt6::k16_16_16_16_SINT, false, cv(0xffff, 0x8000, 1, 0), cv(0xffffffffu, 0xffff8000u, 1, 0));
  check_clear(__LINE__, fmt6::k32_FLOAT, false, cv(0x40490fdb), cv(0x40490fdb));
  check_clear(__LINE__, fmt6::k32_32_SINT, false, cv(0x80000000u, 5), cv(0x80000000u, 5));
  check_clear(__LINE__, fmt6::kZ24_UNORM_S8_UINT, false, cv(0xabcdef, 0x12), cv(0xabcdef, 0xabcd, 0xab, 0x12));
  // Refusals: a code too wide for its channel, a 16-bit float above 16 bits, a Z24 depth above 24 bits, formats with no fill.
  CHECK(!blit_clear_value(fmt6::k8_8_8_8_UNORM, false, cv(256)).has_value());
  CHECK(!blit_clear_value(fmt6::k5_6_5_UNORM, false, cv(32)).has_value());
  CHECK(!blit_clear_value(fmt6::k16_FLOAT, false, cv(0x10000)).has_value());
  CHECK(!blit_clear_value(fmt6::kZ24_UNORM_S8_UINT, false, cv(0x1000000)).has_value());
  CHECK(!blit_clear_value(fmt6::kZ24_UNORM_S8_UINT, false, cv(0, 0x100)).has_value());
  CHECK(!blit_clear_value(fmt6::k9_9_9_E5_FLOAT, false, cv(0)).has_value());
  CHECK(!blit_clear_value(fmt6::kETC2_RGB8, false, cv(0)).has_value());
}

BlitSurface surface(uint8_t format, uint64_t base, uint32_t pitch) {
  BlitSurface s;
  s.format = format;
  s.base = base;
  s.pitch = pitch;
  return s;
}

// The blit tail: DEBUG_LABEL, the part's quirk bracket and CP_BLIT BLIT_OP_SCALE, from item `at`.
void check_tail(int line, const fakeadreno6::Stream& s, size_t at, const tables::DeviceProperties& p) {
  std::vector<uint8_t> want = {op::kCpEventWrite};
  if (p.blit_wfi_quirk || p.QCTDD04536579) want.push_back(op::kCpWaitForIdle);
  if (p.QCTDD04536579) want.push_back(op::kCpRegRmw);
  want.push_back(op::kCpBlit);
  if (p.QCTDD04536579) {
    want.push_back(op::kCpWaitForIdle);
    want.push_back(op::kCpRegRmw);
  }
  bool ok = s.items.size() >= at + want.size();
  for (size_t i = 0; ok && i < want.size(); ++i) ok = !s.items[at + i].is_reg && s.items[at + i].opcode == want[i];
  if (ok) ok = s.items[at].payload[0] == 0x3f;
  const int blit = s.find_packet(op::kCpBlit, at);
  if (ok) ok = blit >= 0 && s.items[blit].payload == std::vector<uint32_t>{3};
  if (!ok) {
    printf("FAILED line %d: wrong blit tail\n", line);
    ++g_failed;
  }
}

void test_fill() {
  for (uint16_t revn : {630, 618, 660}) {
    const StreamDevice d = device(revn);
    if (d.properties == nullptr) continue;
    List<uint32_t> list(g_arena);
    StreamWriter w(Generation::A6xx, list);
    BlitSurface dst = surface(fmt6::k8_8_8_8_UNORM, 0x100000, 256);
    dst.swap = formats::swap::kWXYZ;
    dst.tile_mode = kTile6_3;
    dst.flag_base = 0x200000;
    dst.flag_pitch = 64;
    dst.flag_array_pitch = 256;
    emit_blit_fill(w, d, dst, BlitRect{4, 5, 10, 20}, cv(1, 2, 3, 4));
    CHECK(w.ok());
    const fakeadreno6::Stream s = fakeadreno6::parse(list);
    CHECK(s.ok);
    const uint32_t cntl = kRbA2dBltCntl_SolidColor.place(1) | kRbA2dBltCntl_ColorFormat.place(fmt6::k8_8_8_8_UNORM) |
                          kRbA2dBltCntl_Mask.place(0xf) | kRbA2dBltCntl_Ifmt.place(uint32_t(Ifmt2d::Unorm8));
    CHECK_EQ(s.items[0].reg, kRbA2dBltCntl);
    CHECK_EQ(s.items[0].value, cntl);
    CHECK_EQ(s.items[1].reg, kGrasA2dBltCntl);
    CHECK_EQ(s.items[1].value, cntl);
    CHECK_EQ(s.reg(kSpA2dOutputInfo), kSpA2dOutputInfo_ColorFormat.place(fmt6::k8_8_8_8_UNORM) | kSpA2dOutputInfo_Mask.place(0xf));
    CHECK_EQ(s.reg(kRbA2dPixelCntl), 0);
    CHECK_EQ(s.reg(kRbA2dClearColorDw0), 1);
    CHECK_EQ(s.reg(kRbA2dClearColorDw0 + 3), 4);
    CHECK_EQ(s.reg(kRbA2dDestBufferInfo), kRbA2dDestBufferInfo_ColorFormat.place(fmt6::k8_8_8_8_UNORM) | kRbA2dDestBufferInfo_TileMode.place(3) |
                                              kRbA2dDestBufferInfo_ColorSwap.place(formats::swap::kWXYZ) | kRbA2dDestBufferInfo_Flags.place(1));
    CHECK_EQ(s.reg(kRbA2dDestBufferBase), 0x100000);
    CHECK_EQ(s.reg(kRbA2dDestBufferPitch), 4);
    CHECK_EQ(s.reg(kRbA2dDestFlagBufferBase), 0x200000);
    CHECK_EQ(s.reg(kRbA2dDestFlagBufferPitch), kRbA2dDestFlagBufferPitch_Pitch.place(1) | kRbA2dDestFlagBufferPitch_ArrayPitch.place(2));
    CHECK_EQ(s.reg(kGrasA2dDestTl), 4u | 5u << 16);
    CHECK_EQ(s.reg(kGrasA2dDestBr), 13u | 24u << 16);
    CHECK(!s.has_reg(kTpl1A2dSrcTextureInfo));
    check_tail(__LINE__, s, static_cast<size_t>(s.find_reg(kGrasA2dDestBr)) + 1, *d.properties);
  }
  const StreamDevice d = device(630);
  // sRGB and integer output types, the 10_10_10_2 output format, half precision for 16-bit float destinations.
  {
    List<uint32_t> list(g_arena);
    StreamWriter w(Generation::A6xx, list);
    BlitSurface dst = surface(fmt6::k8_8_8_8_UNORM, 0x100000, 256);
    dst.srgb = true;
    emit_blit_fill(w, d, dst, BlitRect{0, 0, 1, 1}, cv(0));
    dst = surface(fmt6::k16_16_16_16_SINT, 0x100000, 256);
    emit_blit_fill(w, d, dst, BlitRect{0, 0, 1, 1}, cv(0));
    dst = surface(fmt6::k10_10_10_2_UNORM_DEST, 0x100000, 256);
    emit_blit_fill(w, d, dst, BlitRect{0, 0, 1, 1}, cv(0));
    CHECK(w.ok());
    const fakeadreno6::Stream s = fakeadreno6::parse(list);
    std::vector<uint32_t> infos, cntls, dests;
    for (const auto& it : s.items) {
      if (it.is_reg && it.reg == kSpA2dOutputInfo) infos.push_back(it.value);
      if (it.is_reg && it.reg == kRbA2dBltCntl) cntls.push_back(it.value);
      if (it.is_reg && it.reg == kRbA2dDestBufferInfo) dests.push_back(it.value);
    }
    CHECK_EQ(infos.size(), 3);
    CHECK_EQ(infos[0], kSpA2dOutputInfo_ColorFormat.place(fmt6::k8_8_8_8_UNORM) | kSpA2dOutputInfo_Srgb.place(1) | kSpA2dOutputInfo_Mask.place(0xf));
    CHECK_EQ(kRbA2dBltCntl_Ifmt.take(cntls[0]), uint32_t(Ifmt2d::Unorm8Srgb));
    CHECK_EQ(kRbA2dDestBufferInfo_Srgb.take(dests[0]), 1);
    CHECK_EQ(kSpA2dOutputInfo_IfmtType.take(infos[1]), uint32_t(OutputType2d::Sint));
    CHECK_EQ(kRbA2dBltCntl_Ifmt.take(cntls[1]), uint32_t(Ifmt2d::Int16));
    CHECK_EQ(kSpA2dOutputInfo_ColorFormat.take(infos[2]), fmt6::k16_16_16_16_FLOAT);
    CHECK_EQ(kSpA2dOutputInfo_HalfPrecision.take(infos[2]), 0);
    CHECK_EQ(kRbA2dBltCntl_ColorFormat.take(cntls[2]), fmt6::k10_10_10_2_UNORM_DEST);
  }
  {
    List<uint32_t> list(g_arena);
    StreamWriter w(Generation::A6xx, list);
    emit_blit_fill(w, d, surface(fmt6::k16_16_FLOAT, 0x100000, 256), BlitRect{0, 0, 1, 1}, cv(0x3c00, 0));
    const fakeadreno6::Stream s = fakeadreno6::parse(list);
    CHECK_EQ(kSpA2dOutputInfo_HalfPrecision.take(s.reg(kSpA2dOutputInfo)), 1);
    CHECK_EQ(kSpA2dOutputInfo_IfmtType.take(s.reg(kSpA2dOutputInfo)), uint32_t(OutputType2d::Float));
  }
  // Z24S8 aspects.
  for (const Aspect aspect : {Aspect::All, Aspect::DepthOnly, Aspect::StencilOnly}) {
    List<uint32_t> list(g_arena);
    StreamWriter w(Generation::A6xx, list);
    emit_blit_fill(w, d, surface(fmt6::kZ24_UNORM_S8_UINT, 0x100000, 256), BlitRect{0, 0, 8, 8}, cv(0xffffff, 0x7f), aspect);
    CHECK(w.ok());
    const fakeadreno6::Stream s = fakeadreno6::parse(list);
    const uint32_t pixel = s.reg(kRbA2dPixelCntl);
    if (aspect == Aspect::All) {
      CHECK_EQ(pixel, 0);
    } else {
      CHECK_EQ(kRbA2dPixelCntl_PixelOp.take(pixel), 1);
      const bool depth = aspect == Aspect::DepthOnly;
      CHECK_EQ(kRbA2dPixelCntl_ColorSrcFactor.take(pixel), depth ? 1 : 0);
      CHECK_EQ(kRbA2dPixelCntl_ColorDstFactor.take(pixel), depth ? 0 : 1);
      CHECK_EQ(kRbA2dPixelCntl_AlphaSrcFactor.take(pixel), depth ? 0 : 1);
      CHECK_EQ(kRbA2dPixelCntl_AlphaDstFactor.take(pixel), depth ? 1 : 0);
    }
    CHECK_EQ(s.reg(kRbA2dClearColorDw0), 0xffffff);
    CHECK_EQ(s.reg(kRbA2dClearColorDw0 + 3), 0x7f);
    CHECK_EQ(kRbA2dBltCntl_IsSrcYuv.take(s.reg(kRbA2dBltCntl)), 0);
  }
  // Refusals.
  const BlitSurface good = surface(fmt6::k8_8_8_8_UNORM, 0x100000, 256);
  auto refused = [&](BlitSurface dst, BlitRect r, ChannelValues v, Aspect a, int line) {
    expect_refused(line, [&](StreamWriter& o) { emit_blit_fill(o, d, dst, r, v, a); });
  };
  refused(good, BlitRect{0, 0, 1, 1}, cv(0), Aspect::DepthOnly, __LINE__);                  // aspect on a colour format
  refused(good, BlitRect{0, 0, 0, 1}, cv(0), Aspect::All, __LINE__);                        // empty
  refused(good, BlitRect{0x3fff, 0, 2, 1}, cv(0), Aspect::All, __LINE__);                   // past the 14-bit coordinates
  refused(good, BlitRect{0, 0, 1, 0x4001}, cv(0), Aspect::All, __LINE__);
  refused(good, BlitRect{0, 0, 1, 1}, cv(300), Aspect::All, __LINE__);                      // code too wide
  refused(surface(fmt6::k8_8_8_8_UNORM, 0x100020, 256), BlitRect{0, 0, 1, 1}, cv(0), Aspect::All, __LINE__);   // base alignment
  refused(surface(fmt6::k8_8_8_8_UNORM, 0, 256), BlitRect{0, 0, 1, 1}, cv(0), Aspect::All, __LINE__);
  refused(surface(fmt6::k8_8_8_8_UNORM, 0x100000, 100), BlitRect{0, 0, 1, 1}, cv(0), Aspect::All, __LINE__);   // pitch alignment
  refused(surface(fmt6::k8_8_8_8_UNORM, 0x100000, 64u << 16), BlitRect{0, 0, 1, 1}, cv(0), Aspect::All, __LINE__);   // pitch field
  refused(surface(fmt6::kETC2_RGB8, 0x100000, 256), BlitRect{0, 0, 1, 1}, cv(0), Aspect::All, __LINE__);
  BlitSurface flagged = good;
  flagged.flag_base = 0x200000;
  flagged.flag_pitch = 64;
  flagged.flag_array_pitch = 64;   // not a multiple of 128
  refused(flagged, BlitRect{0, 0, 1, 1}, cv(0), Aspect::All, __LINE__);
  BlitSurface tiled = good;
  tiled.tile_mode = 1;
  refused(tiled, BlitRect{0, 0, 1, 1}, cv(0), Aspect::All, __LINE__);
}

void test_copy() {
  const StreamDevice d = device(630);
  {
    List<uint32_t> list(g_arena);
    StreamWriter w(Generation::A6xx, list);
    BlitSurface src = surface(fmt6::k16_16_16_16_FLOAT, 0x400000, 1024);
    src.width = 128;
    src.height = 64;
    src.samples_log2 = 2;
    src.flag_base = 0x500000;
    src.flag_pitch = 128;
    const BlitSurface dst = surface(fmt6::k8_8_8_8_UNORM, 0x100000, 512);
    BlitCopy c;
    c.src = BlitRect{8, 4, 100, 50};
    c.dst_x = 1;
    c.dst_y = 2;
    c.dst_w = 50;
    c.dst_h = 25;
    c.linear_filter = true;
    c.average_samples = true;
    emit_blit_copy(w, d, src, dst, c);
    CHECK(w.ok());
    const fakeadreno6::Stream s = fakeadreno6::parse(list);
    CHECK_EQ(kRbA2dBltCntl_SolidColor.take(s.reg(kRbA2dBltCntl)), 0);
    CHECK_EQ(kSpA2dOutputInfo_HalfPrecision.take(s.reg(kSpA2dOutputInfo)), 1);
    CHECK_EQ(s.reg(kTpl1A2dSrcTextureInfo), kTpl1A2dSrcTextureInfo_ColorFormat.place(fmt6::k16_16_16_16_FLOAT) |
                                                kTpl1A2dSrcTextureInfo_Flags.place(1) | kTpl1A2dSrcTextureInfo_Samples.place(2) |
                                                kTpl1A2dSrcTextureInfo_Filter.place(1) | kTpl1A2dSrcTextureInfo_SamplesAverage.place(1));
    CHECK_EQ(s.reg(kTpl1A2dSrcTextureSize), kTpl1A2dSrcTextureSize_Width.place(128) | kTpl1A2dSrcTextureSize_Height.place(64));
    CHECK_EQ(s.reg(kTpl1A2dSrcTextureBase), 0x400000);
    CHECK_EQ(s.reg(kTpl1A2dSrcTexturePitch), kTpl1A2dSrcTexturePitch_Pitch.place(16));
    CHECK_EQ(s.reg(kTpl1A2dSrcTextureFlagBase), 0x500000);
    CHECK_EQ(s.reg(kTpl1A2dSrcTextureFlagPitch), kTpl1A2dSrcTextureFlagPitch_Value.place(2));
    CHECK_EQ(s.reg(kGrasA2dSrcXmin), kGrasA2dSrcXmin_Value.place(8));
    CHECK_EQ(s.reg(kGrasA2dSrcXmax), kGrasA2dSrcXmax_Value.place(107));
    CHECK_EQ(s.reg(kGrasA2dSrcYmin), kGrasA2dSrcYmin_Value.place(4));
    CHECK_EQ(s.reg(kGrasA2dSrcYmax), kGrasA2dSrcYmax_Value.place(53));
    CHECK_EQ(s.reg(kGrasA2dDestTl), 1u | 2u << 16);
    CHECK_EQ(s.reg(kGrasA2dDestBr), 50u | 26u << 16);
    CHECK(!s.has_reg(kRbA2dClearColorDw0));
    check_tail(__LINE__, s, static_cast<size_t>(s.find_reg(kGrasA2dDestBr)) + 1, *d.properties);
  }
  {
    // A Z24S8 copy as R8G8B8A8: IS_SRC_YUV, and a 9_9_9_E5 copy through FLOAT16.
    List<uint32_t> list(g_arena);
    StreamWriter w(Generation::A6xx, list);
    BlitSurface src = surface(fmt6::kZ24_UNORM_S8_UINT_AS_R8G8B8A8, 0x400000, 256);
    src.width = src.height = 16;
    BlitCopy c;
    c.src = BlitRect{0, 0, 16, 16};
    emit_blit_copy(w, d, src, surface(fmt6::kZ24_UNORM_S8_UINT_AS_R8G8B8A8, 0x100000, 256), c, Aspect::StencilOnly);
    CHECK(w.ok());
    fakeadreno6::Stream s = fakeadreno6::parse(list);
    CHECK_EQ(kRbA2dBltCntl_IsSrcYuv.take(s.reg(kRbA2dBltCntl)), 1);
    CHECK_EQ(kRbA2dPixelCntl_AlphaSrcFactor.take(s.reg(kRbA2dPixelCntl)), 1);
    CHECK_EQ(s.reg(kGrasA2dDestBr), 15u | 15u << 16);
    List<uint32_t> l2(g_arena);
    StreamWriter w2(Generation::A6xx, l2);
    src.format = fmt6::k9_9_9_E5_FLOAT;
    emit_blit_copy(w2, d, src, surface(fmt6::k9_9_9_E5_FLOAT, 0x100000, 256), c);
    CHECK(w2.ok());
    s = fakeadreno6::parse(l2);
    CHECK_EQ(kRbA2dBltCntl_Ifmt.take(s.reg(kRbA2dBltCntl)), uint32_t(Ifmt2d::Float16));
  }
  BlitSurface src = surface(fmt6::k8_8_8_8_UNORM, 0x400000, 256);
  src.width = 64;
  src.height = 32;
  const BlitSurface dst = surface(fmt6::k8_8_8_8_UNORM, 0x100000, 256);
  auto refused = [&](BlitSurface s, BlitCopy c, int line) { expect_refused(line, [&](StreamWriter& o) { emit_blit_copy(o, d, s, dst, c); }); };
  BlitCopy c;
  c.src = BlitRect{60, 0, 5, 1};
  refused(src, c, __LINE__);                       // past the source width
  c.src = BlitRect{0, 31, 1, 2};
  refused(src, c, __LINE__);                       // past the source height
  c.src = BlitRect{0, 0, 1, 1};
  c.average_samples = true;
  refused(src, c, __LINE__);                       // averaging a single-sampled source
  c.average_samples = false;
  BlitSurface zero = src;
  zero.width = 0;
  refused(zero, c, __LINE__);
  BlitSurface big = src;
  big.width = 0x8000;
  refused(big, c, __LINE__);
  BlitSurface compressed = src;
  compressed.format = fmt6::kASTC_4x4;
  refused(compressed, c, __LINE__);
  c.dst_x = 0x3fff;
  c.dst_w = 2;
  refused(src, c, __LINE__);
}

void test_buffer_copy() {
  const StreamDevice d = device(660);
  List<uint32_t> list(g_arena);
  StreamWriter w(Generation::A6xx, list);
  emit_buffer_copy(w, d, 0x1003, 0x2010, kBufferCopyChunk + 100);
  CHECK(w.ok());
  const fakeadreno6::Stream s = fakeadreno6::parse(list);
  CHECK_EQ(s.count_packets(op::kCpBlit), 2);
  CHECK_EQ(kRbA2dBltCntl_ColorFormat.take(s.reg(kRbA2dBltCntl)), fmt6::k8_UNORM);
  CHECK_EQ(kRbA2dBltCntl_Ifmt.take(s.reg(kRbA2dBltCntl)), uint32_t(Ifmt2d::Unorm8));
  std::vector<uint32_t> bases, xmins, xmaxs, tls, brs;
  for (const auto& it : s.items) {
    if (!it.is_reg) continue;
    if (it.reg == kTpl1A2dSrcTextureBase) bases.push_back(it.value);
    if (it.reg == kGrasA2dSrcXmin) xmins.push_back(kGrasA2dSrcXmin_Value.take(it.value));
    if (it.reg == kGrasA2dSrcXmax) xmaxs.push_back(kGrasA2dSrcXmax_Value.take(it.value));
    if (it.reg == kGrasA2dDestTl) tls.push_back(it.value);
    if (it.reg == kGrasA2dDestBr) brs.push_back(it.value);
  }
  CHECK(bases == (std::vector<uint32_t>{0x1000, 0x4fc0}));
  CHECK(xmins == (std::vector<uint32_t>{3, 3}));
  CHECK(xmaxs == (std::vector<uint32_t>{3 + kBufferCopyChunk - 1, 3 + 100 - 1}));
  CHECK(tls == (std::vector<uint32_t>{0x10, 0x10}));   // dst 0x2010, then 0x2010 + 0x3fc0 = 0x5fd0: x 0x10 both times
  CHECK(brs == (std::vector<uint32_t>{0x10 + kBufferCopyChunk - 1, 0x10 + 99}));
  expect_refused(__LINE__, [&](StreamWriter& o) { emit_buffer_copy(o, d, 0x1000, 0x2000, 0); });
  expect_refused(__LINE__, [&](StreamWriter& o) { emit_buffer_copy(o, d, UINT64_MAX - 10, 0x2000, 100); });
  expect_refused(__LINE__, [&](StreamWriter& o) { emit_buffer_copy(o, d, 0x1000, 0, 100); });
}

void test_prologue() {
  const StreamDevice d = device(630);
  List<uint32_t> list(g_arena);
  StreamWriter w(Generation::A6xx, list);
  emit_blit_prologue(w, d, kTarget);
  CHECK(w.ok());
  const fakeadreno6::Stream s = fakeadreno6::parse(list);
  CHECK(s.events() == (std::vector<uint32_t>{0x1d, 0x1c, 0x19, 0x18}));
  const int marker = s.find_packet(op::kCpSetMarker);
  CHECK(marker > 0 && (s.items[marker].payload[0] & 0xf) == adreno_cs::enums::a6xx_marker::kRm6Blit2dscale);
  const int wfi = s.find_packet(op::kCpWaitForIdle, static_cast<size_t>(marker));
  CcuPlacement sysmem;
  CHECK(ccu_placement(d.gmem, CcuMode::Sysmem, false, &sysmem));
  CHECK(wfi > marker && s.items.back().is_reg && s.items.back().reg == kRbCcuCntl && s.items.back().value == sysmem.rb_ccu_cntl);
  // A failed writer takes nothing more.
  List<uint32_t> l2(g_arena);
  StreamWriter w2(Generation::A6xx, l2);
  w2.reject(adreno_cs::WriterError::BadArgument);
  emit_blit_prologue(w2, d, kTarget);
  emit_blit_fill(w2, d, surface(fmt6::k8_UNORM, 0x1000, 64), BlitRect{0, 0, 1, 1}, cv(0));
  emit_buffer_copy(w2, d, 0x1000, 0x2000, 10);
  CHECK_EQ(l2.count(), 0);
}

}  // namespace

int main() {
  test_conversions();
  test_ifmt();
  test_clear_values();
  test_fill();
  test_copy();
  test_buffer_copy();
  test_prologue();
  if (g_failed != 0) {
    printf("AdrenoA6xxBlitTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA6xxBlitTest: all passed\n");
  return 0;
}
