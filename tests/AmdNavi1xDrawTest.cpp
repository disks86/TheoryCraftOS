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

// Host test of Navi1x.md 11.9 and 11.11: every draw and dispatch packet word by word from the document's payload tables (headers with
// the shader-type and predicate bits, the user-config index form and its fallback for older microcode, the initiators, the SH register
// offsets of the indirect draws, the multi-draw flags at bits 30 and 31), every refusal (bad arguments, a writer without room, a writer
// already failed) with nothing written, the indirect argument record sizes, and the user-readable register list against every offset of
// the register BAR's graphics range.
#include <stdio.h>
#include <initializer_list>
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xDraw.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xStateRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xUserRegisters.hpp"

using namespace hardware::amd_navi1x;
namespace ac = hardware::amd_core;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kWords = 32;
constexpr uint32_t kFill = 0xA5A5A5A5;

struct Stream {
  uint32_t buffer[kWords];
  ac::AmdCorePm4Writer writer;
  explicit Stream(uint32_t size = kWords) : buffer{}, writer(ArrayView<uint32_t>(buffer, size), ac::CpGeneration::kGfx10) {
    for (uint32_t& w : buffer) w = kFill;
  }
  bool is(std::initializer_list<uint32_t> words) const {
    if (!writer.ok() || writer.written() != words.size()) return false;
    uint32_t i = 0;
    for (uint32_t w : words) {
      if (buffer[i++] != w) return false;
    }
    return i == kWords || buffer[i] == kFill;
  }
  // Refused and nothing written.
  bool refused() const { return !writer.ok() && writer.written() == 0 && buffer[0] == kFill; }
};

constexpr uint32_t hdr(uint32_t opcode, uint32_t count, bool compute = false, bool predicate = false) {
  return 3u << 30 | count << 16 | opcode << 8 | uint32_t{compute} << 1 | uint32_t{predicate};
}

void test_state_packets() {
  {
    Stream s;
    emit_primitive_type(s.writer, st::en::VgtDiPrimType::kDiPtTrilist, 26);
    CHECK(s.is({hdr(0x7A, 1), 0x242u | 1u << 28, 4}));
  }
  {
    Stream s;
    emit_index_type(s.writer, st::en::VgtIndexTypeMode::kVgtIndex32, 40);
    CHECK(s.is({hdr(0x7A, 1), 0x243u | 2u << 28, 1}));
  }
  {
    // Microcode before feature 26: SET_UCONFIG_REG of the same register.
    Stream s;
    emit_primitive_type(s.writer, st::en::VgtDiPrimType::kDiPtTrilist, 25);
    CHECK(s.is({hdr(0x79, 1), 0x242, 4}));
    Stream t;
    emit_index_type(t.writer, st::en::VgtIndexTypeMode::kVgtIndex8, 0);
    CHECK(t.is({hdr(0x79, 1), 0x243, 2}));
  }
  uint32_t valid = 0;
  for (uint32_t p = 0; p < 64; ++p) valid += primitive_type_valid(p);
  CHECK(valid == 18);
  for (uint32_t bad : {0u, 8u, 14u, 15u, 22u, 63u, 64u}) {
    CHECK(!primitive_type_valid(bad));
    Stream s;
    emit_primitive_type(s.writer, bad, 26);
    CHECK(s.refused());
    Stream old;
    emit_primitive_type(old.writer, bad, 0);
    CHECK(old.refused());
  }
  {
    Stream s;
    emit_index_type(s.writer, 3, 26);
    CHECK(s.refused());
  }
  {
    Stream s;
    emit_index_base(s.writer, 0x123456789Aull);
    CHECK(s.is({hdr(0x26, 1), 0x3456789A, 0x12}));
    Stream odd;
    emit_index_base(odd.writer, 0x1001);
    CHECK(odd.refused());
    Stream wide;
    emit_index_base(wide.writer, uint64_t{1} << 48);
    CHECK(wide.refused());
  }
  {
    Stream s;
    emit_index_buffer_size(s.writer, 300);
    emit_num_instances(s.writer, 7);
    CHECK(s.is({hdr(0x13, 0), 300, hdr(0x2F, 0), 7}));
  }
  {
    Stream s;
    emit_indirect_base(s.writer, 0xFFFF00001000ull, false);
    emit_indirect_base(s.writer, 0x2000, true);
    CHECK(s.is({hdr(0x11, 2), 1, 0x00001000, 0xFFFF, hdr(0x11, 2, true), 1, 0x2000, 0}));
    Stream bad;
    emit_indirect_base(bad.writer, 0x1002, false);
    CHECK(bad.refused());
  }
}

void test_draws() {
  {
    Stream s;
    emit_draw_index_auto(s.writer, 36, false);
    emit_draw_index_auto(s.writer, 0, true, {true});
    CHECK(s.is({hdr(0x2D, 1), 36, 2, hdr(0x2D, 1, false, true), 0, 0x42}));
  }
  {
    Stream s;
    emit_draw_index_2(s.writer, 1000, 0x100000002ull, 36, true);
    CHECK(s.is({hdr(0x27, 4), 1000, 2, 1, 36, 0x20}));
    Stream odd;
    emit_draw_index_2(odd.writer, 1000, 0x3, 36, false);
    CHECK(odd.refused());
  }
  {
    Stream s;
    emit_draw_index_offset_2(s.writer, 1000, 12, 36, false, {true});
    CHECK(s.is({hdr(0x35, 3, false, true), 1000, 12, 36, 0}));
  }
  const IndirectDrawRegisters regs{0xB130, 0xB134, 0};
  {
    Stream s;
    emit_draw_indirect(s.writer, false, 16, regs);
    emit_draw_indirect(s.writer, true, 0, {0xB000, 0, 0});
    CHECK(s.is({hdr(0x24, 3), 16, 0x4C, 0x4D, 2, hdr(0x25, 3), 0, 0, 0, 0}));
  }
  {
    Stream s;
    emit_draw_indirect(s.writer, false, 16, {0xBFFC, 0, 0});
    CHECK(s.is({hdr(0x24, 3), 16, 0x3FF, 0, 2}));
  }
  for (const IndirectDrawRegisters& bad : {IndirectDrawRegisters{0, 0xB134, 0}, IndirectDrawRegisters{0xAFFC, 0, 0},
                                           IndirectDrawRegisters{0xC000, 0, 0}, IndirectDrawRegisters{0xB131, 0, 0},
                                           IndirectDrawRegisters{0xB130, 0x28000, 0}, IndirectDrawRegisters{0xB130, 0, 0xB138}}) {
    Stream s;
    emit_draw_indirect(s.writer, false, 0, bad);
    CHECK(s.refused());
  }
  {
    Stream s;
    emit_draw_indirect(s.writer, true, 2, regs);
    CHECK(s.refused());
  }

  {
    Stream s;
    MultiDrawIndirect m;
    m.indexed = true;
    m.max_draws = 8;
    m.count_address = 0x2000;
    m.stride = 20;
    emit_draw_indirect_multi(s.writer, m, {0xB130, 0xB134, 0xB138});
    CHECK(s.is({hdr(0x38, 8), 0, 0x4C, 0x4D, 0x4Eu | 1u << 30 | 1u << 31, 8, 0x2000, 0, 20, 0}));
  }
  {
    Stream s;
    MultiDrawIndirect m;
    m.data_offset = 64;
    m.max_draws = 3;
    m.stride = 16;
    emit_draw_indirect_multi(s.writer, m, regs, {true});
    CHECK(s.is({hdr(0x2C, 8, false, true), 64, 0x4C, 0x4D, 0, 3, 0, 0, 16, 2}));
  }
  {
    // Count indirect without a draw id, and the reverse.
    Stream s;
    MultiDrawIndirect m;
    m.max_draws = 1;
    m.stride = 32;
    m.count_address = 0x123400000004ull;
    emit_draw_indirect_multi(s.writer, m, regs);
    CHECK(s.is({hdr(0x2C, 8), 0, 0x4C, 0x4D, 1u << 30, 1, 4, 0x1234, 32, 2}));
    Stream t;
    m.count_address = 0;
    emit_draw_indirect_multi(t.writer, m, {0xB130, 0, 0xB140});
    CHECK(t.is({hdr(0x2C, 8), 0, 0x4C, 0, 0x50u | 1u << 31, 1, 0, 0, 32, 2}));
  }
  const auto multi_refused = [&](MultiDrawIndirect m, IndirectDrawRegisters r) {
    Stream s;
    emit_draw_indirect_multi(s.writer, m, r);
    return s.refused();
  };
  MultiDrawIndirect ok;
  ok.stride = 16;
  CHECK(!multi_refused(ok, regs));
  MultiDrawIndirect m = ok;
  m.stride = 12;   // shorter than a record
  CHECK(multi_refused(m, regs));
  m = ok;
  m.indexed = true;   // 20-byte records
  CHECK(multi_refused(m, regs));
  m = ok;
  m.stride = 18;
  CHECK(multi_refused(m, regs));
  m = ok;
  m.data_offset = 6;
  CHECK(multi_refused(m, regs));
  m = ok;
  m.count_address = 0x1002;
  CHECK(multi_refused(m, regs));
  m = ok;
  m.count_address = uint64_t{1} << 48;
  CHECK(multi_refused(m, regs));
  CHECK(multi_refused(ok, {0, 0, 0}));
  CHECK(multi_refused(ok, {0xB130, 0, 0xD000}));
}

void test_dispatches() {
  {
    Stream s;
    DispatchInitiator i;
    i.wave32 = true;
    emit_dispatch_direct(s.writer, 8, 4, 1, i);
    CHECK(s.is({hdr(0x15, 3, true), 8, 4, 1, 0x8005}));
  }
  DispatchInitiator full;
  full.base_offset = true;
  full.partial_last_group = true;
  full.thread_dimensions = true;
  CHECK(dispatch_initiator(full) == 0x23);
  CHECK(dispatch_initiator({}) == 0x5);
  {
    Stream s;
    emit_dispatch_indirect(s.writer, DispatchQueue::kGraphics, 0x40, full, {true});
    CHECK(s.is({hdr(0x16, 1, true, true), 0x40, 0x23}));
  }
  {
    Stream s;
    emit_dispatch_indirect(s.writer, DispatchQueue::kCompute, 0x100000040ull, {});
    CHECK(s.is({hdr(0x16, 2, true), 0x40, 1, 0x5}));
  }
  for (uint64_t bad : {uint64_t{2}, uint64_t{1} << 32}) {
    Stream s;
    emit_dispatch_indirect(s.writer, DispatchQueue::kGraphics, bad, {});
    CHECK(s.refused());
  }
  for (uint64_t bad : {uint64_t{0x1001}, uint64_t{1} << 48}) {
    Stream s;
    emit_dispatch_indirect(s.writer, DispatchQueue::kCompute, bad, {});
    CHECK(s.refused());
  }
  CHECK(indexed_draw_initiator(false) == 0 && indexed_draw_initiator(true) == 0x20);
  CHECK(auto_draw_initiator(false) == 2 && auto_draw_initiator(true) == 0x42);
}

void test_room() {
  // A packet that does not fit writes nothing and fails the writer; a failed writer writes nothing more.
  {
    Stream s(5);
    emit_draw_index_2(s.writer, 1, 0, 1, false);
    CHECK(s.refused());
    emit_num_instances(s.writer, 1);
    CHECK(s.writer.written() == 0 && s.buffer[0] == kFill);
  }
  {
    Stream s(6);
    emit_draw_index_2(s.writer, 1, 0, 1, false);
    CHECK(s.writer.ok() && s.writer.written() == kDrawIndex2Words);
    emit_num_instances(s.writer, 1);
    CHECK(!s.writer.ok() && s.writer.written() == kDrawIndex2Words);
  }
  struct Case {
    uint32_t words;
    void (*emit)(ac::AmdCorePm4Writer&);
  };
  const Case cases[] = {
      {kUconfigIndexWords, [](ac::AmdCorePm4Writer& w) { emit_primitive_type(w, 4, 26); }},
      {kIndexBaseWords, [](ac::AmdCorePm4Writer& w) { emit_index_base(w, 0); }},
      {kIndexBufferSizeWords, [](ac::AmdCorePm4Writer& w) { emit_index_buffer_size(w, 1); }},
      {kNumInstancesWords, [](ac::AmdCorePm4Writer& w) { emit_num_instances(w, 1); }},
      {kSetBaseWords, [](ac::AmdCorePm4Writer& w) { emit_indirect_base(w, 0, false); }},
      {kDrawIndexAutoWords, [](ac::AmdCorePm4Writer& w) { emit_draw_index_auto(w, 3, false); }},
      {kDrawIndexOffset2Words, [](ac::AmdCorePm4Writer& w) { emit_draw_index_offset_2(w, 3, 0, 3, false); }},
      {kDrawIndirectWords, [](ac::AmdCorePm4Writer& w) { emit_draw_indirect(w, false, 0, {0xB130, 0, 0}); }},
      {kDrawIndirectMultiWords,
       [](ac::AmdCorePm4Writer& w) {
         MultiDrawIndirect m;
         m.stride = 16;
         emit_draw_indirect_multi(w, m, {0xB130, 0, 0});
       }},
      {kDispatchDirectWords, [](ac::AmdCorePm4Writer& w) { emit_dispatch_direct(w, 1, 1, 1, {}); }},
      {kDispatchIndirectGfxWords, [](ac::AmdCorePm4Writer& w) { emit_dispatch_indirect(w, DispatchQueue::kGraphics, 0, {}); }},
      {kDispatchIndirectComputeWords, [](ac::AmdCorePm4Writer& w) { emit_dispatch_indirect(w, DispatchQueue::kCompute, 0, {}); }},
  };
  for (const Case& c : cases) {
    Stream exact(c.words);
    c.emit(exact.writer);
    CHECK(exact.writer.ok() && exact.writer.written() == c.words);
    Stream short_by_one(c.words - 1);
    c.emit(short_by_one.writer);
    CHECK(short_by_one.refused());
  }
}

void test_user_registers() {
  namespace gc = reg::gc;
  const ArrayView<const uint32_t> list = user_readable_registers();
  CHECK(list.size() == 19);
  for (uint32_t r : {gc::kGrbmStatus, gc::kGrbmStatus2, gc::kGrbmStatusSe0, gc::kGrbmStatusSe1, gc::kGrbmStatusSe2, gc::kGrbmStatusSe3,
                     gc::kSdma0StatusReg, gc::kSdma1StatusReg, gc::kCpStat, gc::kCpStalledStat1, gc::kCpStalledStat2,
                     gc::kCpStalledStat3, gc::kCpCpfBusyStat, gc::kCpCpfStalledStat1, gc::kCpCpfStatus, gc::kCpCpcBusyStat,
                     gc::kCpCpcStalledStat1, gc::kCpCpcStatus, gc::kGbAddrConfig}) {
    CHECK(user_readable_register(r));
  }
  // Not listed: GRBM_STATUS3, the second busy registers, anything privileged, unaligned offsets.
  CHECK(!user_readable_register(gc::kGrbmStatus3) && !user_readable_register(gc::kCpCpcBusyStat2) &&
        !user_readable_register(gc::kCpCpfBusyStat2));
  CHECK(!user_readable_register(0) && !user_readable_register(gc::kGrbmStatus + 1) && !user_readable_register(0xFFFFFFFC));
  uint32_t readable = 0;
  for (uint32_t offset = 0; offset < 0x40000; ++offset) readable += user_readable_register(offset);
  CHECK(readable == 19);
  uint32_t previous = 0;
  for (uint32_t r : list) {
    CHECK(r > previous);
    previous = r;
  }
}

}  // namespace

int main() {
  test_state_packets();
  test_draws();
  test_dispatches();
  test_room();
  test_user_registers();
  if (g_failed != 0) {
    printf("AmdNavi1xDrawTest: %d checks failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi1xDrawTest: all checks passed\n");
  return 0;
}
