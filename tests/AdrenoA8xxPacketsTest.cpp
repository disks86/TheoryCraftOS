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

// The A8xx packets and events of AdrenoA8xx.md section 10: the CP_SET_MARKER words (worked by hand), the poll-source words with
// POLL_SYSTEM_VARIABLE, the indirect-draw split (every piece within the fetch limit, the pieces cover the draws exactly), the two emitters as
// decoded packets, and the hazard checker on streams that break and keep each rule, run through AdrenoCommandStream's walker, plus every
// truncated prefix of a stream (the checker never reads past a payload).
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxPackets.hpp"

using namespace hardware;
using namespace hardware::adreno_a8xx;
using adreno_cs::Generation;
using adreno_cs::StreamWriter;
using drivertest::DmaArena;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

void test_marker_and_poll() {
  CHECK(set_marker_render_mode(kMarkerRm8DepthPassStart, false).value() == 0x20);
  CHECK(set_marker_render_mode(kMarkerPgmemOff, true).value() == (0x24u | 0x80u));
  CHECK(set_marker_render_mode(0x7f, true).value() == 0xffu);
  CHECK(!set_marker_render_mode(0x80, false).has_value());
  CHECK(set_marker_ifpc_mode(true) == 0x101 && set_marker_ifpc_mode(false) == 0x100);
  // CP_COND_WRITE5: WRITE_EQ (3), POLL_SYSTEM_VARIABLE in bits 6:4, write memory.
  CHECK(cond_write5_word(3, false, kPollSystemVariable, true).value() == (3u | (4u << 4) | (1u << 8)));
  CHECK(cond_write5_word(6, true, 1, false).value() == (6u | 8u | 0x10u));
  CHECK(!cond_write5_word(8, false, 0, false).has_value() && !cond_write5_word(0, false, 8, false).has_value());
  // CP_WAIT_REG_MEM: POLL is two bits; 4 does not fit and is refused.
  CHECK(wait_reg_mem_word(3, false, 1, false).value() == (3u | 0x10u));
  CHECK(wait_reg_mem_word(3, false, 3, true).value() == (3u | 0x30u | 0x100u));
  CHECK(!wait_reg_mem_word(3, false, kPollSystemVariable, false).has_value());
}

void test_indirect_split() {
  CHECK(kIndirectFetchLimitBytes == 4194300);
  CHECK(draws_per_indirect_packet(16) == 4194300 / 16 && draws_per_indirect_packet(0) == 4194300 / 4);
  CHECK(draws_per_indirect_packet(4194300) == 1 && draws_per_indirect_packet(0xffffffffu) == 1);   // one draw at least
  CHECK(indirect_packet_count(0, 16) == 0 && !indirect_piece(0, 16, 0).has_value());
  const uint32_t strides[] = {4, 16, 20, 32, 4096, 1u << 22, 0xffffffffu};
  const uint32_t counts[] = {1, 2, 262143, 262144, 262145, 1000000, 0xffffffffu};
  for (uint32_t stride : strides) {
    for (uint32_t count : counts) {
      const uint32_t packets = indirect_packet_count(count, stride);
      if (packets > 100000) {   // the huge counts: check only the first and last pieces
        const DrawPiece first = indirect_piece(count, stride, 0).value();
        const DrawPiece last = indirect_piece(count, stride, packets - 1).value();
        CHECK(first.first == 0 && last.first + last.count == count && !indirect_piece(count, stride, packets).has_value());
        continue;
      }
      uint64_t next = 0;
      for (uint32_t i = 0; i < packets; ++i) {
        const DrawPiece piece = indirect_piece(count, stride, i).value();
        CHECK(piece.first == next && piece.count >= 1 && piece.argument_offset == uint64_t{piece.first} * stride);
        CHECK(piece.count == 1 || uint64_t{piece.count} * stride <= kIndirectFetchLimitBytes);
        next += piece.count;
      }
      CHECK(next == count && !indirect_piece(count, stride, packets).has_value());
    }
  }
}

struct Recorder final : adreno_cs::IStreamVisitor {
  std::vector<std::pair<uint8_t, std::vector<uint32_t>>> packets;
  bool packet(const adreno_cs::StreamPacket& p) override {
    if (p.header.is_opcode()) packets.push_back({p.header.opcode, std::vector<uint32_t>(p.payload.begin(), p.payload.end())});
    return true;
  }
};

ArrayView<const uint32_t> view(const List<uint32_t>& list) { return list.view(); }

template <class Visitor>
bool walk(DmaArena& arena, const List<uint32_t>& stream, Visitor& visitor) {
  adreno_cs::StreamWalker walker(arena, Generation::A8xx, nullptr, visitor, adreno_cs::WalkOptions{false, false, 16});
  adreno_cs::WalkReport report;
  return walker.walk(view(stream), 0x10000, adreno_cs::StreamLevel::Ib1, &report);
}

void test_emitters(DmaArena& arena) {
  List<uint32_t> s(arena);
  StreamWriter writer(Generation::A8xx, s);
  emit_counter_barrier(writer);
  emit_mem_to_reg_then_rmw(writer, 0x8a0, 2, 0x100000, 0x8a1, 0xffff0000u, 0x12);
  CHECK(writer.ok());
  Recorder r;
  CHECK(walk(arena, s, r));
  CHECK(r.packets.size() == 5);
  if (r.packets.size() == 5) {
    CHECK(r.packets[0].first == 0x26 && r.packets[1].first == 0x59 && r.packets[1].second == std::vector<uint32_t>({1}));
    CHECK(r.packets[2].first == 0x42 && (r.packets[2].second[0] & 0x3ffff) == 0x8a0 && ((r.packets[2].second[0] >> 19) & 0x7ff) == 2);
    CHECK(r.packets[3].first == 0x26);
    CHECK(r.packets[4].first == 0x21 && r.packets[4].second == std::vector<uint32_t>({0x8a1, 0xffff0000u, 0x12}));
  }
  AdrenoA8xxHazardChecker checker;
  CHECK(walk(arena, s, checker) && checker.first() == Hazard::None);
  // Another generation: refused, nothing written.
  List<uint32_t> other(arena);
  StreamWriter a7(Generation::A7xx, other);
  emit_counter_barrier(a7);
  CHECK(!a7.ok() && other.count() == 0);
}

void test_hazards(DmaArena& arena) {
  {   // MEM_TO_REG then RMW of the same register without WFI.
    List<uint32_t> s(arena);
    StreamWriter w(Generation::A8xx, s);
    w.mem_to_reg(0x8a0, 4, 0x100000);
    w.reg_rmw(0x8a3, 0, 1);
    AdrenoA8xxHazardChecker c;
    CHECK(walk(arena, s, c) && c.first() == Hazard::RmwAfterMemToReg && c.first_address() == 0x10000 + 4 * 4 && c.count() == 1);
  }
  {   // Outside the written range, or with a WFI between: fine.
    List<uint32_t> s(arena);
    StreamWriter w(Generation::A8xx, s);
    w.mem_to_reg(0x8a0, 4, 0x100000);
    w.reg_rmw(0x8a4, 0, 1);
    w.mem_to_reg(0x900, 1, 0x100000, true);
    w.wait_for_idle();
    w.reg_rmw(0x900, 0, 1);
    AdrenoA8xxHazardChecker c;
    CHECK(walk(arena, s, c) && c.first() == Hazard::None);
  }
  {   // RMW that reads a written register as its source (SRC0_IS_REG).
    List<uint32_t> s(arena);
    StreamWriter w(Generation::A8xx, s);
    w.mem_to_reg(0x500, 1, 0x100000);
    w.packet(adreno_cs::op::kCpRegRmw, {0x600u | (1u << 31), 0x500, 0});
    AdrenoA8xxHazardChecker c;
    CHECK(walk(arena, s, c) && c.first() == Hazard::RmwAfterMemToReg);
  }
  {   // Many MEM_TO_REGs: the merged span still catches the hazard.
    List<uint32_t> s(arena);
    StreamWriter w(Generation::A8xx, s);
    for (uint32_t i = 0; i < 40; ++i) w.mem_to_reg(0x1000 + 0x10 * i, 1, 0x100000);
    w.reg_rmw(0x1000 + 0x10 * 39, 0, 1);
    AdrenoA8xxHazardChecker c;
    CHECK(walk(arena, s, c) && c.first() == Hazard::RmwAfterMemToReg);
  }
  {   // An indirect draw after a CP memory write: needs CP_WAIT_FOR_ME.
    List<uint32_t> s(arena);
    StreamWriter w(Generation::A8xx, s);
    const uint32_t value[1] = {7};
    w.mem_write(0x200000, ArrayView<const uint32_t>(value, 1));
    w.packet(adreno_cs::op::kCpDrawIndirect, {0, 0x200000, 0});
    AdrenoA8xxHazardChecker c;
    CHECK(walk(arena, s, c) && c.first() == Hazard::IndirectAfterCpWrite);
    List<uint32_t> fixed(arena);
    StreamWriter f(Generation::A8xx, fixed);
    f.mem_write(0x200000, ArrayView<const uint32_t>(value, 1));
    f.wait_for_me();
    f.packet(adreno_cs::op::kCpDrawIndirect, {0, 0x200000, 0});
    AdrenoA8xxHazardChecker ok;
    CHECK(walk(arena, fixed, ok) && ok.first() == Hazard::None);
  }
  {   // An indirect multi-draw over the limit (NORMAL: draw count dword 2, stride dword 5), and one just at it.
    List<uint32_t> s(arena);
    StreamWriter w(Generation::A8xx, s);
    w.packet(adreno_cs::op::kCpDrawIndirectMulti, {0, 2, 262144, 0x300000, 0, 16});
    w.packet(adreno_cs::op::kCpDrawIndirectMulti, {0, 2, 262143, 0x300000, 0, 16});
    AdrenoA8xxHazardChecker c;
    CHECK(walk(arena, s, c) && c.first() == Hazard::IndirectTooLarge && c.count() == 1 && c.first_address() == 0x10000);
    // Every truncated prefix of that stream: no crash, no read past a payload (ASan), at most the one finding.
    for (uint64_t n = 0; n < s.count(); ++n) {
      List<uint32_t> cut(arena);
      for (uint64_t i = 0; i < n; ++i) (void)cut.push_back(s[i]);
      AdrenoA8xxHazardChecker t;
      (void)walk(arena, cut, t);
      CHECK(t.count() <= 1);
    }
  }
  CHECK(hazard_name(Hazard::IndirectTooLarge) != nullptr && hazard_name(Hazard::None)[0] == 'n');
}

}  // namespace

int main() {
  DmaArena arena;
  test_marker_and_poll();
  test_indirect_split();
  test_emitters(arena);
  test_hazards(arena);
  if (g_failed != 0) {
    printf("AdrenoA8xxPacketsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA8xxPacketsTest: all passed\n");
  return 0;
}
