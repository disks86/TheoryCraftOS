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

// Host test of the clear-state buffer and the graphics ring preamble of docs/Hardware/AMD/Vega.md 7.9: the generated extents against
// rows of Vega.GoldenRegisters.md, the CSB decoded packet by packet (PREAMBLE_CNTL begin, CONTEXT_CONTROL, one SET_CONTEXT_REG per extent,
// PREAMBLE_CNTL end, CLEAR_STATE), a buffer or ring one word too small (nothing written, the writer failed), the ring preamble's SET_BASE
// and SET_UCONFIG_REG, the CP_MAX_CONTEXT / CP_DEVICE_ID writes before the graphics pipe starts, and the compute-only chips refused.
#include <stdio.h>
#include <map>
#include <vector>
#include "FakeAmdGfx9Gpu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9ClearState.hpp"

using namespace hardware::amd_gfx9;
using amdgfx9test::FakeAmdGfx9Gpu;
using amdgfx9test::gc_byte;
namespace gcr = hardware::amd_gfx9::reg::gc;
namespace core = hardware::amd_core;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

struct Rig {
  explicit Rig(Chip chip = Chip::kVega10) : mmio(gpu.bar, time), gc(mmio, chip, bases(chip)) {}
  FakeAmdGfx9Gpu gpu;
  drivertest::FakeDriverTime time;
  core::AmdCoreMmio mmio;
  AmdGfx9Gc gc;
};

constexpr uint32_t t3(uint32_t opcode, uint32_t count) { return (3u << 30) | (count << 16) | (opcode << 8); }

// Decodes a CSB: checks the framing packets and returns every context register value it sets (dword index -> value), or false.
bool decode_csb(const std::vector<uint32_t>& w, size_t start, std::map<uint32_t, uint32_t>* regs, size_t* end, uint32_t* extents) {
  size_t i = start;
  if (w.size() < i + 5 || w[i] != t3(0x4A, 0) || w[i + 1] != 0x20000000u) return false;
  if (w[i + 2] != t3(0x28, 1) || w[i + 3] != 0x80000000u || w[i + 4] != 0x80000000u) return false;
  i += 5;
  *extents = 0;
  while (i < w.size() && ((w[i] >> 8) & 0xFF) == 0x69) {
    const uint32_t count = (w[i] >> 16) & 0x3FFF;
    if ((w[i] >> 30) != 3 || i + 2 + count > w.size()) return false;
    const uint32_t offset = w[i + 1];
    for (uint32_t k = 0; k < count; ++k) {
      if (regs->count(0xA000 + offset + k)) return false;   // set twice
      (*regs)[0xA000 + offset + k] = w[i + 2 + k];
    }
    i += 2 + count;
    ++*extents;
  }
  if (w.size() < i + 4 || w[i] != t3(0x4A, 0) || w[i + 1] != 0x30000000u || w[i + 2] != t3(0x12, 0) || w[i + 3] != 0) return false;
  *end = i + 4;
  return true;
}

void test_table() {
  CHECK_EQ(clear_state::kExtentCount, 8);
  CHECK_EQ(clear_state::kRegisterCount, 212 + 282 + 4 + 157 + 2 + 1 + 66 + 155);
  CHECK_EQ(kClearStateWords, 9 + 16 + 879);
  CHECK_EQ(kGfxPreambleWords, kClearStateWords + 7);
  // The extents do not overlap and stay in the context range.
  uint32_t last_end = 0;
  for (uint32_t i = 0; i < clear_state::kExtentCount; ++i) CHECK_EQ(clear_state::kExtents[i].values.size(), clear_state::kExtentSizes[i]);
  for (const clear_state::Extent& extent : clear_state::kExtents) {
    CHECK(extent.first >= 0xA000 && extent.first + extent.values.size() <= 0xA400);
    CHECK(extent.first >= last_end);
    last_end = extent.first + static_cast<uint32_t>(extent.values.size());
  }
}

void test_buffer() {
  std::vector<uint32_t> buffer(kClearStateWords + 4, 0xDEADBEEFu);
  CHECK_EQ(build_clear_state_buffer(ArrayView<uint32_t>(buffer.data(), buffer.size())), kClearStateWords);
  CHECK_EQ(buffer[kClearStateWords], 0xDEADBEEFu);   // nothing past the CSB
  std::map<uint32_t, uint32_t> regs;
  size_t end = 0;
  uint32_t extents = 0;
  CHECK(decode_csb(buffer, 0, &regs, &end, &extents));
  CHECK_EQ(end, kClearStateWords);
  CHECK_EQ(extents, 8);
  CHECK_EQ(regs.size(), clear_state::kRegisterCount);
  // Rows of Vega.GoldenRegisters.md (byte address / 4).
  struct Row {
    uint32_t byte, value;
  };
  const Row rows[] = {
      {0x28000, 0},          {0x28034, 0x40004000}, {0x28204, 0x80000000}, {0x2820C, 0x0000FFFF}, {0x28230, 0xAA99AAAA},
      {0x28238, 0xFFFFFFFF}, {0x2826C, 0x40004000}, {0x282C8, 0x80000000}, {0x282FC, 0x3F800000}, {0x28328, 0},
      {0x2834C, 0x3F800000}, {0x28430, 0x01000000}, {0x28434, 0x01000000}, {0x286D8, 0x00000002}, {0x287E0, 0},
      {0x28810, 0x00090000}, {0x28814, 0x00000004}, {0x28A54, 0x00000100}, {0x28A58, 0x00000080}, {0x28A5C, 0x00000002},
      {0x28A8C, 0},          {0x28BDC, 0x00001000}, {0x28BE4, 0x00000005}, {0x28BF4, 0x3F800000}, {0x28C38, 0xFFFFFFFF},
      {0x28C44, 0x00000003}, {0x28C58, 0x0000001E}, {0x28C5C, 0x00000020}, {0x28E3C, 0},
  };
  for (const Row& row : rows) {
    auto found = regs.find(row.byte / 4);
    CHECK(found != regs.end());
    if (found != regs.end()) CHECK_EQ(found->second, row.value);
  }
  // Dwords between the extents are not set (0xA0D4-0xA0D5, 0xA1F0-0xA1F4, 0xA2A2, 0xA2A4, 0xA2E7-0xA2F4).
  for (uint32_t gap : {0xA0D4u, 0xA0D5u, 0xA1F0u, 0xA1F4u, 0xA1F9u, 0xA29Du, 0xA2A2u, 0xA2A4u, 0xA2E7u, 0xA2F4u, 0xA390u}) {
    CHECK(regs.count(gap) == 0);
  }
  // One word too small: nothing.
  std::vector<uint32_t> small(kClearStateWords - 1, 0x12345678u);
  CHECK_EQ(build_clear_state_buffer(ArrayView<uint32_t>(small.data(), small.size())), 0);
  bool untouched = true;
  for (uint32_t word : small) untouched &= word == 0x12345678u;
  CHECK(untouched);
  CHECK_EQ(build_clear_state_buffer(ArrayView<uint32_t>()), 0);
  // A writer without room fails without writing.
  core::AmdCorePm4Writer writer(ArrayView<uint32_t>(small.data(), small.size()), core::CpGeneration::kGfx9);
  CHECK(!emit_clear_state(writer));
  CHECK(!writer.ok());
  CHECK_EQ(writer.written(), 0);
}

void test_preamble() {
  Rig rig;
  rig.gpu.bar.poke(gc_byte(gcr::kCpMeCntl), 0x15000000);   // halted
  CHECK(start_gfx_preamble(rig.gc) == GcStatus::kOk);
  using W = drivertest::RegisterModel::Write;
  CHECK(rig.gpu.bar.wrote_in_order({W{gc_byte(gcr::kCpMaxContext), 7}, W{gc_byte(gcr::kCpDeviceId), 1}, W{gc_byte(gcr::kCpMeCntl), 0}}));
  // The ring words: a 2048-word ring, starting near its end so that the preamble wraps.
  std::vector<uint32_t> ring(2048, 0);
  core::AmdCorePm4Writer writer(ArrayView<uint32_t>(ring.data(), ring.size()), 2000, kGfxPreambleWords, core::CpGeneration::kGfx9);
  CHECK(emit_gfx_preamble(rig.gc, writer));
  CHECK_EQ(writer.written(), kGfxPreambleWords);
  std::vector<uint32_t> linear;
  for (uint32_t k = 0; k < kGfxPreambleWords; ++k) linear.push_back(ring[(2000 + k) & 2047]);
  std::map<uint32_t, uint32_t> regs;
  size_t end = 0;
  uint32_t extents = 0;
  CHECK(decode_csb(linear, 0, &regs, &end, &extents));
  CHECK_EQ(end, kClearStateWords);
  CHECK_EQ(linear[end], t3(0x11, 2));
  CHECK_EQ(linear[end + 1], 3);        // CE_PARTITION_BASE
  CHECK_EQ(linear[end + 2], 0x8000);
  CHECK_EQ(linear[end + 3], 0x8000);
  CHECK_EQ(linear[end + 4], t3(0x79, 1));
  CHECK_EQ(linear[end + 5], 0x20000243u);   // VGT_INDEX_TYPE (GC segment 1 0x2243 -> 0xC243) - 0xC000, INDEX_TYPE
  CHECK_EQ(linear[end + 6], 0);
  // One word short.
  core::AmdCorePm4Writer short_writer(ArrayView<uint32_t>(ring.data(), ring.size()), 0, kGfxPreambleWords - 1, core::CpGeneration::kGfx9);
  CHECK(!emit_gfx_preamble(rig.gc, short_writer));
  CHECK_EQ(short_writer.written(), 0);
}

void test_compute_only() {
  for (Chip chip : {Chip::kArcturus, Chip::kAldebaran}) {
    Rig rig(chip);
    rig.gpu.bar.clear_log();
    CHECK(start_gfx_preamble(rig.gc) == GcStatus::kBadArgument);
    CHECK_EQ(rig.gpu.bar.write_count(), 0);
    std::vector<uint32_t> ring(2048, 0);
    core::AmdCorePm4Writer writer(ArrayView<uint32_t>(ring.data(), ring.size()), core::CpGeneration::kGfx9);
    CHECK(!emit_gfx_preamble(rig.gc, writer));
    CHECK_EQ(writer.written(), 0);
  }
}

}  // namespace

int main() {
  test_table();
  test_buffer();
  test_preamble();
  test_compute_only();
  if (g_failed) {
    printf("AmdGfx9ClearStateTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("AmdGfx9ClearStateTest: all passed\n");
  return 0;
}
