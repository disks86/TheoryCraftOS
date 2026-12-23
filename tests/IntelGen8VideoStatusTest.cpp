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

// The video status registers of docs/Hardware/Intel/Gen8Broadwell.md 13.5: every offset of the table on VCS0 and VCS1, the
// MI_STORE_REGISTER_MEM stream dword by dword, the read-back of a stored block (also truncated), the CS_GPR addresses and the
// refusals.
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8VideoStatus.hpp"

using namespace hardware::intel_gen8;
using R = Gen8VideoStatusRegister;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

void test_offsets() {
  // The VCS0 column of 13.5, minus the engine base.
  struct Row {
    R reg;
    uint32_t vcs0;
  };
  constexpr Row kTable[] = {
      {R::MfdErrorStatus, 0x12800},  {R::MfxFrameCrc, 0x12850},         {R::MfxMbCount, 0x12868},
      {R::MfcBitstreamBytecountFrame, 0x128a0}, {R::MfcBitstreamSeBitcountFrame, 0x128a4}, {R::MfcImageStatusMask, 0x128b4},
      {R::MfcImageStatusControl, 0x128b8}, {R::MfcQpStatusCount, 0x128bc}, {R::MfcBitstreamBytecountSlice, 0x128d0},
      {R::Vp8BitstreamCount0, 0x12900}, {R::Vp8BitstreamCount1, 0x12904}, {R::Vp8BitstreamStatus, 0x12908},
      {R::Vp8RateControl0, 0x12910}, {R::Vp8RateControl1, 0x12914}, {R::Vp8RateControl2, 0x12918}, {R::Vp8RateControl3, 0x1291c},
      {R::Vp8RateControl4, 0x12920}, {R::Vp8RateControl5, 0x12924}, {R::Vp8RateControl6, 0x12928},
  };
  static_assert(sizeof(kTable) / sizeof(kTable[0]) == kGen8VideoStatusRegisterCount);
  for (const Row& row : kTable) CHECK(0x12000 + gen8_video_status_offset(row.reg) == row.vcs0);
  CHECK(gen8_video_status_offset(R::Count) == 0);
  // CS_GPR: 0x12600 + 8n on VCS0, the same offsets on VCS1, 0x1a600 on VECS.
  CHECK(gen8_cs_gpr(Gen8Engine::Vcs0, 0) == 0x12600 && gen8_cs_gpr(Gen8Engine::Vcs0, 15) == 0x12678);
  CHECK(gen8_cs_gpr(Gen8Engine::Vcs1, 1) == 0x1c608);
  CHECK(gen8_cs_gpr(Gen8Engine::Vecs, 2) == 0x1a610);
  CHECK(gen8_cs_gpr(Gen8Engine::Rcs, 0) == 0 && gen8_cs_gpr(Gen8Engine::Bcs, 0) == 0 && gen8_cs_gpr(Gen8Engine::Vcs0, 16) == 0);
}

void test_stream() {
  uint32_t space[64] = {};
  hardware::intel_mem::IntelMemCommandWriter w(space);
  CHECK(emit_video_status(w, Gen8Engine::Vcs1, Gen8VideoStatusSet::Decode, 0x1'0000'1000ull, false) == MemStatus::Ok);
  CHECK(w.count() == 12);
  const uint32_t expect[12] = {0x12000002, 0x1c800, 0x1000, 0x1, 0x12000002, 0x1c850, 0x1004, 0x1, 0x12000002, 0x1c868, 0x1008, 0x1};
  for (uint32_t i = 0; i < 12; ++i) CHECK(space[i] == expect[i]);

  hardware::intel_mem::IntelMemCommandWriter g(space);
  CHECK(emit_video_status(g, Gen8Engine::Vcs0, Gen8VideoStatusSet::AvcEncode, 0x2000, true) == MemStatus::Ok);
  CHECK(g.count() == 6 * 4);
  CHECK(space[0] == (0x12000002u | (1u << 22)) && space[1] == 0x128a0 && space[2] == 0x2000 && space[3] == 0);
  CHECK(space[20] == (0x12000002u | (1u << 22)) && space[21] == 0x128d0 && space[22] == 0x2014);

  hardware::intel_mem::IntelMemCommandWriter v(space);
  CHECK(emit_video_status(v, Gen8Engine::Vcs0, Gen8VideoStatusSet::Vp8Encode, 0x3000, false) == MemStatus::Ok);
  CHECK(v.count() == 10 * 4 && space[37] == 0x12928 && space[38] == 0x3024);

  // Refusals.
  hardware::intel_mem::IntelMemCommandWriter r(space);
  CHECK(emit_video_status(r, Gen8Engine::Rcs, Gen8VideoStatusSet::Decode, 0x1000, false) == MemStatus::BadArgument);
  CHECK(emit_video_status(r, Gen8Engine::Vecs, Gen8VideoStatusSet::Decode, 0x1000, false) == MemStatus::BadArgument);
  CHECK(emit_video_status(r, Gen8Engine::Vcs0, Gen8VideoStatusSet::Decode, 0x1002, false) == MemStatus::BadArgument);
  CHECK(emit_video_status(r, Gen8Engine::Vcs0, Gen8VideoStatusSet::Decode, (1ull << 48) - 8, false) == MemStatus::BadArgument);
  CHECK(emit_video_status(r, Gen8Engine::Vcs0, Gen8VideoStatusSet::Decode, (1ull << 48) - 12, false) == MemStatus::Ok);
  CHECK(r.count() == 12);
  uint32_t small[11] = {};
  hardware::intel_mem::IntelMemCommandWriter s(small);
  CHECK(emit_video_status(s, Gen8Engine::Vcs0, Gen8VideoStatusSet::Decode, 0x1000, false) == MemStatus::NoSpace);
  CHECK(!s.ok() && s.count() == 0);   // nothing half-written
}

void test_block() {
  const uint32_t stored[10] = {0xdead, 0xc0c0, 396, 7, 8, 9, 10, 11, 12, 13};
  Gen8VideoStatusBlock block;
  CHECK(block.parse(Gen8VideoStatusSet::Decode, stored));
  uint32_t value = 0;
  CHECK(block.value(R::MfdErrorStatus, &value) && value == 0xdead);
  CHECK(block.value(R::MfxFrameCrc, &value) && value == 0xc0c0);
  CHECK(block.value(R::MfxMbCount, &value) && value == 396);
  CHECK(!block.value(R::MfcQpStatusCount, &value));   // not in the decode set
  CHECK(!block.value(R::Count, &value) && !block.value(R::MfxMbCount, nullptr));
  CHECK(block.parse(Gen8VideoStatusSet::Vp8Encode, stored));
  CHECK(block.value(R::Vp8RateControl6, &value) && value == 13);
  CHECK(!block.value(R::MfdErrorStatus, &value));   // a new parse forgets the previous set
  // Truncated blocks: every length short of the set.
  for (uint32_t n = 0; n < 10; ++n) CHECK(!block.parse(Gen8VideoStatusSet::Vp8Encode, ArrayView<const uint32_t>(stored, n)));
  for (uint32_t n = 0; n < 6; ++n) CHECK(!block.parse(Gen8VideoStatusSet::AvcEncode, ArrayView<const uint32_t>(stored, n)));
  CHECK(block.parse(Gen8VideoStatusSet::AvcEncode, ArrayView<const uint32_t>(stored, 6)));
  CHECK(block.value(R::MfcBitstreamBytecountSlice, &value) && value == 9);
}

}  // namespace

int main() {
  test_offsets();
  test_stream();
  test_block();
  if (g_failed != 0) {
    printf("IntelGen8VideoStatusTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen8VideoStatusTest: passed\n");
  return 0;
}
