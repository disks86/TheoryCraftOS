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

// The Gen9 blitter command parser (docs/Hardware/Intel/Gen9Skylake.md 10.7): the commands of the list, a 2D blit, the register list,
// MI_UPDATE_GTT refused, jumps inside and outside the batch, the shadow rewrite, a missing batch end, every truncated prefix, every bit
// flip of a good batch, a too-small shadow, every Gen9 platform, and four threads parsing at once.
#include <stdio.h>
#include <thread>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklCommandParser.hpp"

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

using namespace hardware::intel_skl;
using hardware::intel_mem::ParseResult;
using hardware::intel_mem::ParseVerdict;

namespace {

constexpr uint32_t kMiNoop = 0x00000000;
constexpr uint32_t kMiArbCheck = 0x02800000;
constexpr uint32_t kMiFlushDw = 0x13000002;          // 4 dwords
constexpr uint32_t kMiLri1 = 0x11000001;             // one register pair
constexpr uint32_t kMiUpdateGtt1 = 0x11800001;       // 3 dwords: header, address, one entry
constexpr uint32_t kMiBbStartPpgtt = 0x18800101;     // 3 dwords, PPGTT
constexpr uint32_t kMiBbEnd = 0x05000000;
constexpr uint32_t kXySrcCopyBlt = 0x54C00008;       // client 2, 10 dwords
constexpr uint32_t kBcsSwctrl = 0x22200;
constexpr uint32_t kBlitterTimestamp = 0x22358;
constexpr uint64_t kBatch = 0x0000001234560000ull;
constexpr uint64_t kShadow = 0x0000000077700000ull;

IntelSklIdentity identity(uint16_t device, uint8_t revision = 0) {
  IntelSklIdentity id;
  CHECK(identify(device, revision, &id));
  return id;
}

struct Run {
  ParseResult result;
  uint32_t shadow[64] = {};
};

Run parse(const IntelSklIdentity& id, const uint32_t* dwords, uint32_t count, uint32_t shadow_size = 64) {
  Run run;
  run.result = parse_blitter_batch(id, ArrayView<const uint32_t>(dwords, count), kBatch, ArrayView<uint32_t>(run.shadow, shadow_size),
                                   kShadow);
  return run;
}

// A batch every rule of 10.7 accepts.
constexpr uint32_t kGood[] = {
    kMiNoop,
    kMiArbCheck,
    kMiLri1, kBcsSwctrl, 0x00010001,
    kMiLri1, kBlitterTimestamp, 0,
    kXySrcCopyBlt, 0x03CC0040, 0, 0x00100010, 0x1000, 0, 0, 0x40, 0x2000, 0,
    kMiFlushDw, 0, 0, 0,
    kMiBbEnd,
};
constexpr uint32_t kGoodCount = sizeof(kGood) / sizeof(kGood[0]);

void test_engines() {
  CHECK(needs_parser(Engine::Bcs0));
  CHECK(!needs_parser(Engine::Rcs0));
  CHECK(!needs_parser(Engine::Vcs0));
  CHECK(!needs_parser(Engine::Vcs1));
  CHECK(!needs_parser(Engine::Vecs0));
}

void test_good_batch_on_every_platform() {
  // Skylake, Broxton, Kaby Lake, Gemini Lake, Coffee Lake, Comet Lake.
  static constexpr uint16_t kDevices[] = {0x1912, 0x5A84, 0x5912, 0x3185, 0x3E92, 0x9BC5};
  for (uint16_t device : kDevices) {
    const Run run = parse(identity(device), kGood, kGoodCount);
    CHECK(run.result.verdict == ParseVerdict::Unprivileged);
    CHECK(run.result.error() == 0);
    CHECK(run.result.offset == kGoodCount - 1);
    bool same = true;
    for (uint32_t i = 0; i < kGoodCount; ++i) same = same && run.shadow[i] == kGood[i];
    CHECK(same);
  }
}

void test_registers() {
  const IntelSklIdentity id = identity(0x1912);
  // A render-engine register (R_PWR_CLK_STATE) is not on the blitter's list: EACCES.
  const uint32_t lri_render[] = {kMiLri1, 0x20C8, 0, kMiBbEnd};
  Run run = parse(id, lri_render, 4);
  CHECK(run.result.verdict == ParseVerdict::Denied);
  CHECK(run.result.error() == 13);
  CHECK(run.result.offset == 0);
  // The sixteen CS_GPR of the blitter (both halves) are.
  for (uint32_t gpr = 0; gpr < 32; ++gpr) {
    const uint32_t lri_gpr[] = {kMiLri1, 0x22600 + 4 * gpr, gpr, kMiBbEnd};
    run = parse(id, lri_gpr, 4);
    CHECK(run.result.verdict == ParseVerdict::Unprivileged);
  }
  // One past the last GPR is not.
  const uint32_t lri_past[] = {kMiLri1, 0x22680, 0, kMiBbEnd};
  run = parse(id, lri_past, 4);
  CHECK(run.result.verdict == ParseVerdict::Denied);
  // RCS, video and BCS TIMESTAMP, blitter CTX_TIMESTAMP through MI_STORE_REGISTER_MEM (4 dwords on Gen9). The shared whitelist names the
  // video TIMESTAMP at the legacy BSD base 0x4000, not at VCS0's 0x12000 (status file, Open gaps): the stricter list is kept.
  static constexpr uint32_t kReadable[] = {0x2358, 0x235C, 0x4358, 0x435C, 0x22358, 0x2235C, 0x223A8};
  for (uint32_t reg : kReadable) {
    const uint32_t srm[] = {0x12000002, reg, 0x1000, 0, kMiBbEnd};
    run = parse(id, srm, 5);
    CHECK(run.result.verdict == ParseVerdict::Unprivileged);
  }
  const uint32_t srm_vcs0[] = {0x12000002, 0x12358, 0x1000, 0, kMiBbEnd};
  CHECK(parse(id, srm_vcs0, 5).result.verdict == ParseVerdict::Denied);
  const uint32_t srm_bad[] = {0x12000002, 0x2000 + 0x34, 0x1000, 0, kMiBbEnd};   // render RING_HEAD
  run = parse(id, srm_bad, 5);
  CHECK(run.result.verdict == ParseVerdict::Denied);
}

void test_update_gtt_refused() {
  const IntelSklIdentity id = identity(0x5912);
  const uint32_t batch[] = {kMiNoop, kMiUpdateGtt1, 0x1000, 0x12345003, kMiBbEnd};
  const Run run = parse(id, batch, 5);
  CHECK(run.result.verdict == ParseVerdict::Denied);
  CHECK(run.result.error() == 13);
  CHECK(run.result.offset == 1);
  CHECK(run.result.command != nullptr);
  // After the batch end it is not a command any more.
  const uint32_t after_end[] = {kMiNoop, kMiBbEnd, kMiUpdateGtt1, 0x1000, 0};
  CHECK(parse(id, after_end, 5).result.verdict == ParseVerdict::Unprivileged);
}

void test_jumps() {
  const IntelSklIdentity id = identity(0x3E92);
  // A jump back to the start of the same batch: allowed, rewritten to the shadow, ends the parse.
  const uint32_t loop[] = {kMiArbCheck, kMiBbStartPpgtt, static_cast<uint32_t>(kBatch), static_cast<uint32_t>(kBatch >> 32)};
  Run run = parse(id, loop, 4);
  CHECK(run.result.verdict == ParseVerdict::Unprivileged);
  CHECK(run.result.offset == 1);
  CHECK(run.shadow[2] == static_cast<uint32_t>(kShadow));
  CHECK(run.shadow[3] == static_cast<uint32_t>(kShadow >> 32));
  // A jump outside the batch: EINVAL.
  const uint64_t outside = kBatch + 0x10000;
  const uint32_t away[] = {kMiBbStartPpgtt, static_cast<uint32_t>(outside), static_cast<uint32_t>(outside >> 32), kMiBbEnd};
  run = parse(id, away, 4);
  CHECK(run.result.verdict == ParseVerdict::Invalid);
  CHECK(run.result.error() == 22);
  // The GGTT form (no PPGTT bit): EINVAL.
  const uint32_t ggtt[] = {0x18800001, static_cast<uint32_t>(kBatch), static_cast<uint32_t>(kBatch >> 32), kMiBbEnd};
  CHECK(parse(id, ggtt, 4).result.verdict == ParseVerdict::Invalid);
  // MI_UPDATE_GTT before a jump that ends the parse is still refused.
  const uint32_t gtt_then_jump[] = {kMiUpdateGtt1, 0, 0, kMiBbStartPpgtt, static_cast<uint32_t>(kBatch), static_cast<uint32_t>(kBatch >> 32)};
  run = parse(id, gtt_then_jump, 6);
  CHECK(run.result.verdict == ParseVerdict::Denied);
  CHECK(run.result.offset == 0);
}

void test_malformed() {
  const IntelSklIdentity id = identity(0x1912);
  // No batch end.
  const uint32_t no_end[] = {kMiNoop, kMiArbCheck};
  CHECK(parse(id, no_end, 2).result.verdict == ParseVerdict::Invalid);
  // Empty batch.
  CHECK(parse(id, kGood, 0).result.verdict == ParseVerdict::Invalid);
  // Every truncated prefix of the good batch is refused (its end is the last dword).
  for (uint32_t n = 0; n < kGoodCount; ++n) {
    const Run run = parse(id, kGood, n);
    CHECK(run.result.verdict == ParseVerdict::Invalid);
  }
  // A shadow smaller than the batch: refused before anything is copied.
  Run small;
  small.shadow[0] = 0xDEADBEEF;
  small.result = parse_blitter_batch(id, ArrayView<const uint32_t>(kGood, kGoodCount), kBatch,
                                     ArrayView<uint32_t>(small.shadow, kGoodCount - 1), kShadow);
  CHECK(small.result.verdict == ParseVerdict::Invalid);
  CHECK(small.shadow[0] == 0xDEADBEEF);
  // A client the blitter does not know (3D, client 3): EINVAL.
  const uint32_t render_cmd[] = {0x78000000, kMiBbEnd};
  CHECK(parse(id, render_cmd, 2).result.verdict == ParseVerdict::Invalid);
}

void test_bit_flips() {
  // Every single-bit change of the good batch: the parser decides without reading past the batch or the shadow (ASan), the verdict is
  // one of the four, and an accepted batch's copy is the flipped batch, so nothing unchecked runs.
  const IntelSklIdentity id = identity(0x1912);
  uint32_t flipped[kGoodCount];
  uint32_t accepted = 0, refused = 0;
  for (uint32_t i = 0; i < kGoodCount; ++i) {
    for (uint32_t bit = 0; bit < 32; ++bit) {
      for (uint32_t j = 0; j < kGoodCount; ++j) flipped[j] = kGood[j];
      flipped[i] ^= 1u << bit;
      const Run run = parse(id, flipped, kGoodCount, kGoodCount);
      const ParseVerdict v = run.result.verdict;
      CHECK(v == ParseVerdict::Unprivileged || v == ParseVerdict::Invalid || v == ParseVerdict::Denied);
      CHECK(run.result.offset <= kGoodCount);
      if (v == ParseVerdict::Unprivileged) {
        ++accepted;
        bool same = true;   // what runs is what was checked (no jump in this batch, so no rewrite)
        for (uint32_t j = 0; j < kGoodCount; ++j) same = same && run.shadow[j] == flipped[j];
        CHECK(same);
      } else {
        ++refused;
      }
    }
  }
  CHECK(accepted > 0);
  CHECK(refused > 0);
  // The shortest MI_UPDATE_GTT (header and address) is refused as well.
  const uint32_t gtt_batch[] = {0x11800000, 0, kMiBbEnd};
  CHECK(parse(id, gtt_batch, 3).result.verdict == ParseVerdict::Denied);
}

void test_threads() {
  // The parser is a pure function: four threads parse their own batches at once.
  const IntelSklIdentity id = identity(0x1912);
  int results[4] = {};
  auto work = [&](int index) {
    int ok = 1;
    for (int round = 0; round < 2000; ++round) {
      const Run good = parse(id, kGood, kGoodCount);
      const uint32_t gtt[] = {kMiUpdateGtt1, 0, 0, kMiBbEnd};
      const Run bad = parse(id, gtt, 4);
      ok &= good.result.verdict == ParseVerdict::Unprivileged && bad.result.verdict == ParseVerdict::Denied;
    }
    results[index] = ok;
  };
  std::thread a(work, 0), b(work, 1), c(work, 2), d(work, 3);
  a.join();
  b.join();
  c.join();
  d.join();
  for (int r : results) CHECK(r == 1);
}

}  // namespace

int main() {
  test_engines();
  test_good_batch_on_every_platform();
  test_registers();
  test_update_gtt_refused();
  test_jumps();
  test_malformed();
  test_bit_flips();
  test_threads();
  if (g_failed != 0) {
    printf("IntelSklCommandParserTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelSklCommandParserTest: all passed\n");
  return 0;
}
