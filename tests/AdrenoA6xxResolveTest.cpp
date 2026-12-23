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

// Host test of the resolve event (docs/Hardware/Qualcomm/AdrenoA6xx.md 11.7): the averaging rule per format, the clear-colour packing for
// every swap and the wide, depth and separate-stencil formats, store / load / clear / store-and-clear decoded back register by register, the
// MSAA sample rule, and every refusal.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAdrenoA6xxStream.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxResolve.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsTables.hpp"

using namespace hardware;
using namespace hardware::adreno_a6xx;
using namespace hardware::adreno_a6xx::reg::gpu;
using adreno_cs::Generation;
using drivertest::DmaArena;
namespace op = hardware::adreno_cs::op;
namespace fmt6 = hardware::adreno_a6xx::formats::fmt6;
namespace swap = hardware::adreno_a6xx::formats::swap;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

DmaArena g_arena;

ChannelValues cv(uint32_t a, uint32_t b = 0, uint32_t c = 0, uint32_t d = 0) {
  ChannelValues v;
  v.value[0] = a; v.value[1] = b; v.value[2] = c; v.value[3] = d;
  return v;
}

void check_pack(int line, uint8_t code, uint8_t sw, ChannelValues api, ChannelValues want) {
  const Optional<ChannelValues> got = resolve_clear_value(code, sw, api);
  if (!got) {
    printf("FAILED line %d: refused\n", line);
    ++g_failed;
    return;
  }
  for (int i = 0; i < 4; ++i) {
    if (got->value[i] != want.value[i]) {
      printf("FAILED line %d: dw%d = 0x%x, expected 0x%x\n", line, i, got->value[i], want.value[i]);
      ++g_failed;
    }
  }
}

void test_average_rule() {
  CHECK(resolve_can_average(fmt6::k8_8_8_8_UNORM, false));
  CHECK(resolve_can_average(fmt6::k8_UNORM, false));
  CHECK(resolve_can_average(fmt6::k5_6_5_UNORM, false));
  CHECK(resolve_can_average(fmt6::k10_10_10_2_UNORM_DEST, false));
  CHECK(resolve_can_average(fmt6::k8_8_8_8_UINT, false));
  CHECK(resolve_can_average(fmt6::k10_10_10_2_UINT, false));
  CHECK(!resolve_can_average(fmt6::k8_8_8_8_UNORM, true));   // sRGB
  CHECK(!resolve_can_average(fmt6::k8_8_8_8_SNORM, false));
  CHECK(!resolve_can_average(fmt6::k8_8_UNORM, false));
  CHECK(!resolve_can_average(fmt6::k4_4_4_4_UNORM, false));
  CHECK(!resolve_can_average(fmt6::k5_5_5_1_UNORM, false));
  CHECK(!resolve_can_average(fmt6::k1_5_5_5_UNORM, false));
  CHECK(!resolve_can_average(fmt6::k16_UNORM, false));       // above 10 bits
  CHECK(!resolve_can_average(fmt6::k16_16_16_16_FLOAT, false));
  CHECK(!resolve_can_average(fmt6::k11_11_10_FLOAT, false));
  CHECK(!resolve_can_average(fmt6::k32_FLOAT, false));
  CHECK(!resolve_can_average(fmt6::k16_UINT, false));
  CHECK(!resolve_can_average(fmt6::kZ24_UNORM_S8_UINT, false));
  CHECK(!resolve_can_average(fmt6::kNV12_Y, false));
  CHECK(!resolve_can_average(fmt6::kETC2_RGB8, false));
  CHECK(!resolve_can_average(0x01, false));
}

void test_clear_pack() {
  check_pack(__LINE__, fmt6::k8_8_8_8_UNORM, swap::kWZYX, cv(0x11, 0x22, 0x33, 0x44), cv(0x44332211));
  check_pack(__LINE__, fmt6::k8_8_8_8_UNORM, swap::kWXYZ, cv(0x11, 0x22, 0x33, 0x44), cv(0x44112233));
  check_pack(__LINE__, fmt6::k8_8_8_8_UNORM, swap::kZYXW, cv(0x11, 0x22, 0x33, 0x44), cv(0x33221144));
  check_pack(__LINE__, fmt6::k8_8_8_8_UNORM, swap::kXYZW, cv(0x11, 0x22, 0x33, 0x44), cv(0x11223344));
  check_pack(__LINE__, fmt6::k5_6_5_UNORM, swap::kWZYX, cv(31, 0, 1), cv(31u | 0u << 5 | 1u << 11));
  check_pack(__LINE__, fmt6::k5_6_5_UNORM, swap::kWXYZ, cv(31, 0, 1), cv(1u | 0u << 5 | 31u << 11));
  check_pack(__LINE__, fmt6::k10_10_10_2_UNORM_DEST, swap::kWZYX, cv(1023, 1, 2, 3), cv(1023u | 1u << 10 | 2u << 20 | 3u << 30));
  check_pack(__LINE__, fmt6::k11_11_10_FLOAT, swap::kWZYX, cv(0x3c0, 0x7ff, 0x1e0), cv(0x3c0u | 0x7ffu << 11 | 0x1e0u << 22));
  check_pack(__LINE__, fmt6::k16_16_16_16_FLOAT, swap::kWZYX, cv(0x3c00, 0xbc00, 0x1234, 0xffff), cv(0xbc003c00u, 0xffff1234u));
  check_pack(__LINE__, fmt6::k32_32_32_32_UINT, swap::kWZYX, cv(1, 2, 3, 0xffffffffu), cv(1, 2, 3, 0xffffffffu));
  check_pack(__LINE__, fmt6::k32_32_FLOAT, swap::kWZYX, cv(0x3f800000, 0x40000000), cv(0x3f800000, 0x40000000));
  check_pack(__LINE__, fmt6::k16_UNORM, swap::kWZYX, cv(0xffff), cv(0xffff));
  check_pack(__LINE__, fmt6::k32_FLOAT, swap::kWZYX, cv(0x3f000000), cv(0x3f000000));
  check_pack(__LINE__, fmt6::kZ24_UNORM_S8_UINT, swap::kWZYX, cv(0xabcdef, 0x5a), cv(0x5aabcdef));
  check_pack(__LINE__, fmt6::kZ24_UNORM_S8_UINT_AS_R8G8B8A8, swap::kWZYX, cv(0xffffff, 0xff), cv(0xffffffffu));
  check_pack(__LINE__, fmt6::k8_UINT, swap::kWZYX, cv(0x80), cv(0x80));
  // Refusals.
  CHECK(!resolve_clear_value(fmt6::k8_8_8_8_UNORM, swap::kWZYX, cv(0x100)).has_value());
  CHECK(!resolve_clear_value(fmt6::k5_6_5_UNORM, swap::kWZYX, cv(0, 64)).has_value());
  CHECK(!resolve_clear_value(fmt6::kZ24_UNORM_S8_UINT, swap::kWZYX, cv(0x1000000)).has_value());
  CHECK(!resolve_clear_value(fmt6::kZ24_UNORM_S8_UINT, swap::kWZYX, cv(0, 0x100)).has_value());
  CHECK(!resolve_clear_value(fmt6::k8_8_8_8_UNORM, 4, cv(0)).has_value());
  CHECK(!resolve_clear_value(fmt6::k9_9_9_E5_FLOAT, swap::kWZYX, cv(0)).has_value());
  CHECK(!resolve_clear_value(fmt6::kNV12_Y, swap::kWZYX, cv(0)).has_value());
  CHECK(!resolve_clear_value(fmt6::kASTC_4x4, swap::kWZYX, cv(0)).has_value());
}

ResolveJob store_job() {
  ResolveJob j;
  j.type = ResolveType::Store;
  j.format = fmt6::k8_8_8_8_UNORM;
  j.system.format = fmt6::k8_8_8_8_UNORM;
  j.system.swap = swap::kWZYX;
  j.system.tile_mode = kTile6_3;
  j.system.base = 0x1'2000'0000ull;
  j.system.pitch = 4096;
  j.system.array_pitch = 4096 * 1088;
  j.system.flag_base = 0x1'3000'0000ull;
  j.system.flag_pitch = 128;
  j.system.flag_array_pitch = 0x8000;
  j.gmem_offset = 0x10000;
  j.width = 1000;
  j.height = 1001;
  return j;
}

fakeadreno6::Stream run(const ResolveJob& j, bool* ok) {
  List<uint32_t> list(g_arena);
  StreamWriter w(Generation::A6xx, list);
  emit_resolve(w, j);
  *ok = w.ok();
  return fakeadreno6::parse(list);
}

void test_store() {
  bool ok = false;
  const fakeadreno6::Stream s = run(store_job(), &ok);
  CHECK(ok && s.ok);
  CHECK_EQ(s.items[0].reg, kRbResolveOperation);
  CHECK_EQ(s.reg(kRbResolveOperation), 0);
  CHECK_EQ(s.reg(kRbResolveGmemBufferInfo), 0);
  CHECK_EQ(s.reg(kRbResolveGmemBufferBase), 0x10000);
  CHECK_EQ(s.reg(kRbResolveCntl0), 0);
  CHECK_EQ(s.reg(kRbResolveSystemBufferInfo), kRbResolveSystemBufferInfo_TileMode.place(3) | kRbResolveSystemBufferInfo_Flags.place(1) |
                                                  kRbResolveSystemBufferInfo_ColorFormat.place(fmt6::k8_8_8_8_UNORM));
  CHECK_EQ(s.reg(kRbResolveSystemBufferBase), 0x20000000);
  CHECK_EQ(s.reg(kRbResolveSystemBufferBase + 1), 1);
  CHECK_EQ(s.reg(kRbResolveSystemBufferPitch), 64);
  CHECK_EQ(s.reg(kRbResolveSystemBufferArrayPitch), 4096 * 1088 / 64);
  CHECK_EQ(s.reg(kRbResolveSystemFlagBufferBase), 0x30000000);
  CHECK_EQ(s.reg(kRbResolveSystemFlagBufferPitch), kRbResolveSystemFlagBufferPitch_Pitch.place(2) | kRbResolveSystemFlagBufferPitch_ArrayPitch.place(0x100));
  CHECK(!s.has_reg(kRbResolveClearColorDw0));
  CHECK_EQ(s.reg(kRbResolveCntl1), 0);
  CHECK_EQ(s.reg(kRbResolveCntl2), 1007u | 1003u << 16);
  CHECK(s.events() == (std::vector<uint32_t>{0x1e}));
  CHECK(!s.items.back().is_reg && s.items.back().opcode == op::kCpEventWrite);
}

void test_kinds() {
  bool ok = false;
  // Store and clear: the clear colour and mask, then the event.
  ResolveJob j = store_job();
  j.type = ResolveType::StoreAndClear;
  j.clear_mask = 0xf;
  j.clear = *resolve_clear_value(fmt6::k8_8_8_8_UNORM, swap::kWZYX, cv(1, 2, 3, 4));
  fakeadreno6::Stream s = run(j, &ok);
  CHECK(ok);
  CHECK_EQ(s.reg(kRbResolveOperation), kRbResolveOperation_Type.place(1) | kRbResolveOperation_ClearMask.place(0xf));
  CHECK_EQ(s.reg(kRbResolveClearColorDw0), 0x04030201);
  CHECK_EQ(s.reg(kRbResolveClearColorDw0 + 3), 0);
  // A pure clear: no system-buffer registers.
  j = ResolveJob{};
  j.type = ResolveType::Clear;
  j.format = fmt6::kZ24_UNORM_S8_UINT;
  j.depth = true;
  j.clear_mask = 0x7;   // depth only
  j.clear = *resolve_clear_value(fmt6::kZ24_UNORM_S8_UINT, swap::kWZYX, cv(0xffffff, 0));
  j.gmem_offset = 0x40000;
  j.gmem_samples_log2 = 2;
  j.width = 16;
  j.height = 4;
  s = run(j, &ok);
  CHECK(ok);
  CHECK_EQ(s.reg(kRbResolveOperation), kRbResolveOperation_Type.place(2) | kRbResolveOperation_Depth.place(1) | kRbResolveOperation_ClearMask.place(7));
  CHECK_EQ(s.reg(kRbResolveGmemBufferInfo), kRbResolveGmemBufferInfo_Samples.place(2));
  CHECK(!s.has_reg(kRbResolveSystemBufferInfo) && !s.has_reg(kRbResolveSystemBufferBase) && !s.has_reg(kRbResolveCntl0));
  CHECK_EQ(s.reg(kRbResolveClearColorDw0), 0x00ffffff);
  CHECK_EQ(s.reg(kRbResolveCntl2), 15u | 3u << 16);
  // A load with the plane id of a YUV plane.
  j = store_job();
  j.type = ResolveType::Load;
  j.format = j.system.format = fmt6::kNV12_UV;
  j.system.yuv_plane = 1;
  j.system.flag_base = 0;
  s = run(j, &ok);
  CHECK(ok);
  CHECK_EQ(s.reg(kRbResolveOperation), 3);
  CHECK_EQ(s.reg(kRbResolveCntl0), 1);
  CHECK_EQ(s.reg(kRbResolveSystemFlagBufferBase), 0);
  CHECK_EQ(kRbResolveSystemBufferInfo_Flags.take(s.reg(kRbResolveSystemBufferInfo)), 0);
}

void test_msaa() {
  bool ok = false;
  ResolveJob j = store_job();
  j.gmem_samples_log2 = 2;   // 4x GMEM into a single-sampled image: averaged
  fakeadreno6::Stream s = run(j, &ok);
  CHECK(ok);
  CHECK_EQ(kRbResolveOperation_Sample0.take(s.reg(kRbResolveOperation)), 0);
  j.format = j.system.format = fmt6::k16_16_16_16_UINT;   // integer: sample 0
  s = run(j, &ok);
  CHECK(ok);
  CHECK_EQ(kRbResolveOperation_Sample0.take(s.reg(kRbResolveOperation)), 1);
  j.format = j.system.format = fmt6::kZ24_UNORM_S8_UINT;   // depth: sample 0
  j.depth = true;
  s = run(j, &ok);
  CHECK(ok);
  CHECK_EQ(kRbResolveOperation_Sample0.take(s.reg(kRbResolveOperation)), 1);
  CHECK_EQ(kRbResolveOperation_Depth.take(s.reg(kRbResolveOperation)), 1);
  j = store_job();
  j.system.samples_log2 = 2;
  j.gmem_samples_log2 = 2;   // MSAA to MSAA: a plain store
  s = run(j, &ok);
  CHECK(ok);
  CHECK_EQ(kRbResolveSystemBufferInfo_Samples.take(s.reg(kRbResolveSystemBufferInfo)), 2);
  CHECK_EQ(kRbResolveOperation_Sample0.take(s.reg(kRbResolveOperation)), 0);
}

void test_refusals() {
  auto refused = [](ResolveJob j, int line) {
    List<uint32_t> list(g_arena);
    StreamWriter w(Generation::A6xx, list);
    emit_resolve(w, j);
    if (w.ok() || list.count() != 0) {
      printf("FAILED line %d: not refused\n", line);
      ++g_failed;
    }
  };
  ResolveJob j = store_job();
  j.gmem_samples_log2 = 2;
  j.format = j.system.format = fmt6::k16_16_16_16_FLOAT;   // the event cannot average it: the 2D engine's job
  refused(j, __LINE__);
  j = store_job(); j.gmem_samples_log2 = 2; j.srgb = true; refused(j, __LINE__);
  j = store_job(); j.system.samples_log2 = 2; refused(j, __LINE__);                   // store into more samples
  j = store_job(); j.type = ResolveType::Load; j.gmem_samples_log2 = 2; refused(j, __LINE__);
  j = store_job(); j.clear_mask = 1; refused(j, __LINE__);                             // a mask on a store
  j = store_job(); j.type = ResolveType::StoreAndClear; refused(j, __LINE__);          // a clear without a mask
  j = store_job(); j.clear_mask = 0x10; j.type = ResolveType::Clear; refused(j, __LINE__);
  j = store_job(); j.gmem_offset = 0x10800; refused(j, __LINE__);
  j = store_job(); j.system.base = 0x1000020; refused(j, __LINE__);
  j = store_job(); j.system.base = 0; refused(j, __LINE__);
  j = store_job(); j.system.pitch = 100; refused(j, __LINE__);
  j = store_job(); j.system.pitch = 64u << 16; refused(j, __LINE__);
  j = store_job(); j.system.array_pitch = 0x40; j.system.array_pitch <<= 30; refused(j, __LINE__);
  j = store_job(); j.system.flag_array_pitch = 0x40; refused(j, __LINE__);
  j = store_job(); j.system.flag_pitch = 64u << 11; refused(j, __LINE__);
  j = store_job(); j.system.format = fmt6::k8_8_8_8_UINT; refused(j, __LINE__);   // GMEM and system formats differ
  j = store_job(); j.width = 0; refused(j, __LINE__);
  j = store_job(); j.height = 0x4001; refused(j, __LINE__);
  j = store_job(); j.system.tile_mode = 1; refused(j, __LINE__);
  j = store_job(); j.format = j.system.format = 0x01; refused(j, __LINE__);
  j = store_job(); j.gmem_samples_log2 = 4; refused(j, __LINE__);
  // A failed writer takes nothing more.
  List<uint32_t> list(g_arena);
  StreamWriter w(Generation::A6xx, list);
  w.reject(adreno_cs::WriterError::BadArgument);
  emit_resolve(w, store_job());
  CHECK_EQ(list.count(), 0);
}

}  // namespace

int main() {
  test_average_rule();
  test_clear_pack();
  test_store();
  test_kinds();
  test_msaa();
  test_refusals();
  if (g_failed != 0) {
    printf("AdrenoA6xxResolveTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA6xxResolveTest: all passed\n");
  return 0;
}
