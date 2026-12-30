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

// Host test of Navi1x.md 11.13 performance counters and SPM: block lookup, GRBM_GFX_INDEX of every scope and the instance limits, the
// counter registers, the start and stop sequences word by word from the document's steps (wait for idle, CP_PERFMON_CNTL states, the SQ
// stage mask, the clock-gating inhibit, SELECT/SELECT1 per instance, broadcast restored, the events, the bottom-of-pipe fence, the
// 64-bit COPY_DATA reads), every invalid session and short writer writing nothing; the SPM plan (wires, even and odd lines, the
// timestamp entries, the segment line rule, the mux entries), the RLC programming replayed through a small register and mux-RAM model
// that follows GRBM_GFX_INDEX, every refusal, and the ring decoding (timestamps, counters at their concatenated lines, overflow and
// truncated rings).
#include <stdio.h>
#include <initializer_list>
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xPerfCounters.hpp"

using namespace hardware::amd_navi1x;
namespace ac = hardware::amd_core;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kWords = 512;
constexpr uint32_t kFill = 0xA5A5A5A5;

struct Stream {
  uint32_t buffer[kWords];
  ac::AmdCorePm4Writer writer;
  explicit Stream(uint32_t size = kWords) : buffer{}, writer(ArrayView<uint32_t>(buffer, size), ac::CpGeneration::kGfx10) {
    for (uint32_t& w : buffer) w = kFill;
  }
  bool is(std::initializer_list<uint32_t> words) const {
    if (!writer.ok() || writer.written() != words.size()) {
      printf("  written %u, expected %zu\n", writer.written(), words.size());
      return false;
    }
    uint32_t i = 0;
    for (uint32_t w : words) {
      if (buffer[i++] != w) {
        printf("  word %u: 0x%08X, expected 0x%08X\n", i - 1, buffer[i - 1], w);
        return false;
      }
    }
    return i == kWords || buffer[i] == kFill;
  }
  bool refused() const { return !writer.ok() && writer.written() == 0 && buffer[0] == kFill; }
};

constexpr uint32_t hdr(uint32_t opcode, uint32_t count) { return 3u << 30 | count << 16 | opcode << 8; }
constexpr uint32_t uc(uint32_t byte_offset) { return (byte_offset - 0x30000) / 4; }
#define SET_UC(reg, value) hdr(0x79, 1), uc(reg), (value)
#define EVENT(type, index) hdr(0x46, 0), (type) | (index) << 8

const PerfChipShape kShape{2, 2, 4};

uint32_t block(const char* name) { return *perf_block_index(name); }

void test_blocks() {
  CHECK(perf_block_index("CB").has_value() && *perf_block_index("CB") == 0);
  CHECK(perf::kBlocks[block("SQ")].counters == 16 && perf::kBlocks[block("GE")].counters == 12);
  CHECK(!perf_block_index("XX").has_value() && !perf_block_index("C").has_value() && !perf_block_index("CBX").has_value() &&
        !perf_block_index(nullptr).has_value());
  const perf::BlockInfo& cb = perf::kBlocks[block("CB")];
  const perf::BlockInfo& cpg = perf::kBlocks[block("CPG")];
  const perf::BlockInfo& chc = perf::kBlocks[block("CHC")];
  const perf::BlockInfo& sq = perf::kBlocks[block("SQ")];
  const perf::BlockInfo& gl1c = perf::kBlocks[block("GL1C")];
  CHECK(perf_block_instances(cb, kShape) == 4 && perf_block_instances(cpg, kShape) == 1 && perf_block_instances(chc, kShape) == 4 &&
        perf_block_instances(gl1c, kShape) == 4);
  CHECK(*perf_grbm_gfx_index(cb, kShape, {1, 1, 3}) == 0x00010103u);
  CHECK(!perf_grbm_gfx_index(cb, kShape, {1, 2, 0}).has_value() && !perf_grbm_gfx_index(cb, kShape, {2, 0, 0}).has_value() &&
        !perf_grbm_gfx_index(cb, kShape, {0, 0, 4}).has_value());
  CHECK(*perf_grbm_gfx_index(cpg, kShape, {0, 0, 0}) == 0xA0000000u);
  CHECK(!perf_grbm_gfx_index(cpg, kShape, {0, 0, 1}).has_value() && !perf_grbm_gfx_index(cpg, kShape, {1, 0, 0}).has_value() &&
        !perf_grbm_gfx_index(cpg, kShape, {0, 1, 0}).has_value());
  CHECK(*perf_grbm_gfx_index(chc, kShape, {0, 0, 3}) == 0xA0000003u);
  CHECK(*perf_grbm_gfx_index(sq, kShape, {1, 0, 0}) == 0x20010000u);
  CHECK(!perf_grbm_gfx_index(sq, kShape, {1, 1, 0}).has_value() && !perf_grbm_gfx_index(sq, kShape, {2, 0, 0}).has_value());
  CHECK(*perf_counter_lo(perf::kBlocks[block("CPC")], 1) == 0x34010 && *perf_counter_lo(perf::kBlocks[block("CPC")], 0) == 0x34018);
  CHECK(*perf_counter_lo(cb, 2) == 0x35028 && !perf_counter_lo(cb, 4).has_value() && *perf_counter_lo(sq, 15) == 0x34700 + 120);
}

void test_sampled() {
  const uint32_t cb = block("CB"), sq = block("SQ");
  const PerfCounterSelect counters[] = {
      {cb, {0, 0, 0}, 0, 5},
      {sq, {0, 0, 0}, 0, 4},
      {cb, {0, 0, 0}, 1, 7},
  };
  PerfSession session{ArrayView<const PerfCounterSelect>(counters), kSqAllStages};
  CHECK(perf_session_valid(session, kShape));
  {
    Stream s;
    emit_perf_start(s.writer, session, kShape, DispatchQueue::kGraphics);
    CHECK(s.is({EVENT(15, 4), EVENT(16, 4), EVENT(7, 4), SET_UC(0x36020, 0), SET_UC(0x36780, 0x7F), SET_UC(0x37390, 1),
                SET_UC(0x30800, 0), SET_UC(0x37004, 5), SET_UC(0x3700C, 7), SET_UC(0x37008, 0),
                SET_UC(0x30800, 0x20000000), SET_UC(0x36700, 4 | 0xF000), SET_UC(0x30800, 0xE0000000), EVENT(23, 0),
                SET_UC(0x36020, 1)}));
    CHECK(*perf_start_words(session, kShape, DispatchQueue::kGraphics) == s.writer.written());
  }
  {
    // Compute queue: only the compute flush; no SQ counter: no SQ_PERFCOUNTER_CTRL.
    const PerfCounterSelect one[] = {{block("CPG"), {0, 0, 0}, 1, 80}};
    PerfSession cpg{ArrayView<const PerfCounterSelect>(one), 0};
    Stream s;
    emit_perf_start(s.writer, cpg, kShape, DispatchQueue::kCompute);
    CHECK(s.is({EVENT(7, 4), SET_UC(0x36020, 0), SET_UC(0x37390, 1), SET_UC(0x30800, 0xA0000000), SET_UC(0x36000, 80),
                SET_UC(0x36004, 0), SET_UC(0x30800, 0xE0000000), EVENT(23, 0), SET_UC(0x36020, 1)}));
    Stream t;
    emit_perf_stop(t.writer, cpg, kShape, DispatchQueue::kCompute, 0x1000, 9, 0x2000);
    CHECK(t.is({hdr(0x49, 6), 40u | 5u << 8, 1u << 29, 0x1000, 0, 9, 0, 0, hdr(0x3C, 5), 0x13, 0x1000, 0, 9, 0xFFFFFFFFu, 4,
                EVENT(27, 0), EVENT(7, 4), EVENT(24, 0), SET_UC(0x36020, 0x401), SET_UC(0x30800, 0xA0000000),
                hdr(0x40, 4), 0x110504u, 0x34000 / 4, 0, 0x2000, 0, SET_UC(0x30800, 0xE0000000)}));
  }
  {
    Stream s;
    emit_perf_stop(s.writer, session, kShape, DispatchQueue::kGraphics, 0x1000, 3, 0x12345678000ull);
    CHECK(s.is({hdr(0x49, 6), 40u | 5u << 8, 1u << 29, 0x1000, 0, 3, 0, 0, hdr(0x3C, 5), 0x13, 0x1000, 0, 3, 0xFFFFFFFFu, 4,
                EVENT(27, 0), EVENT(15, 4), EVENT(16, 4), EVENT(7, 4), EVENT(24, 0), SET_UC(0x36020, 0x401),
                SET_UC(0x30800, 0), hdr(0x40, 4), 0x110504u, 0x35018 / 4, 0, 0x45678000u, 0x123u,
                SET_UC(0x30800, 0x20000000), hdr(0x40, 4), 0x110504u, 0x34700 / 4, 0, 0x45678008u, 0x123u,
                SET_UC(0x30800, 0), hdr(0x40, 4), 0x110504u, 0x35020 / 4, 0, 0x45678010u, 0x123u, SET_UC(0x30800, 0xE0000000)}));
    CHECK(*perf_stop_words(session, kShape, DispatchQueue::kGraphics) == s.writer.written());
  }
  // Invalid sessions.
  const PerfCounterSelect bad_sets[][2] = {
      {{cb, {0, 0, 0}, 0, 5}, {cb, {0, 0, 0}, 0, 6}},          // the same counter twice
      {{cb, {0, 0, 0}, 0, 452}, {cb, {0, 0, 0}, 1, 6}},        // event past the selectors
      {{cb, {0, 0, 0}, 4, 1}, {cb, {0, 0, 0}, 1, 6}},          // CB has four counters
      {{cb, {0, 2, 0}, 0, 1}, {cb, {0, 0, 0}, 1, 6}},          // no shader array 2
      {{perf::kBlockCount, {0, 0, 0}, 0, 1}, {cb, {0, 0, 0}, 1, 6}},
  };
  for (const auto& set : bad_sets) {
    PerfSession b{ArrayView<const PerfCounterSelect>(set), kSqAllStages};
    CHECK(!perf_session_valid(b, kShape) && !perf_start_words(b, kShape, DispatchQueue::kGraphics).has_value());
    Stream s;
    emit_perf_start(s.writer, b, kShape, DispatchQueue::kGraphics);
    CHECK(s.refused());
    Stream t;
    emit_perf_stop(t.writer, b, kShape, DispatchQueue::kGraphics, 0x1000, 1, 0x2000);
    CHECK(t.refused());
  }
  {
    // Same counter number on two instances is fine.
    const PerfCounterSelect two[] = {{cb, {0, 0, 0}, 0, 5}, {cb, {1, 1, 2}, 0, 5}};
    CHECK(perf_session_valid({ArrayView<const PerfCounterSelect>(two), 0}, kShape));
    CHECK(!perf_session_valid({ArrayView<const PerfCounterSelect>(), 0}, kShape));
  }
  for (uint64_t bad_fence : {uint64_t{0x1002}, uint64_t{1} << 48}) {
    Stream s;
    emit_perf_stop(s.writer, session, kShape, DispatchQueue::kGraphics, bad_fence, 1, 0x2000);
    CHECK(s.refused());
  }
  for (uint64_t bad_results : {uint64_t{0x2004}, (uint64_t{1} << 48) - 16}) {
    Stream s;
    emit_perf_stop(s.writer, session, kShape, DispatchQueue::kGraphics, 0x1000, 1, bad_results);
    CHECK(s.refused());
  }
  const uint32_t start_words = *perf_start_words(session, kShape, DispatchQueue::kGraphics);
  for (uint32_t room = 0; room < start_words; ++room) {
    Stream s(room);
    emit_perf_start(s.writer, session, kShape, DispatchQueue::kGraphics);
    CHECK(s.refused());
  }
  const uint32_t stop_words = *perf_stop_words(session, kShape, DispatchQueue::kGraphics);
  for (uint32_t room = 0; room < stop_words; ++room) {
    Stream s(room);
    emit_perf_stop(s.writer, session, kShape, DispatchQueue::kGraphics, 0x1000, 1, 0x2000);
    CHECK(s.refused());
  }
}

// --- SPM ----------------------------------------------------------------------------------------------------------------------------

SpmPlan g_plan;

// GE x5 (global), SQ on SE 0 and SE 1, CB on SE 0 / SA 1 / instance 2 x2.
SpmStatus plan_example() {
  const uint32_t ge = block("GE"), sq = block("SQ"), cb = block("CB");
  const SpmCounter counters[] = {
      {ge, {0, 0, 0}, 10}, {ge, {0, 0, 0}, 11}, {ge, {0, 0, 0}, 12}, {ge, {0, 0, 0}, 13}, {ge, {0, 0, 0}, 14},
      {sq, {0, 0, 0}, 3},  {sq, {1, 0, 0}, 4},  {cb, {0, 1, 2}, 9},  {cb, {0, 1, 2}, 20},
  };
  return plan_spm(ArrayView<const SpmCounter>(counters), kShape, &g_plan);
}

void test_spm_plan() {
  CHECK(plan_example() == SpmStatus::kOk);
  const SpmPlan& p = g_plan;
  CHECK(p.counter_count == 9 && p.instance_count == 4 && p.shader_engines == 2);
  CHECK(p.line_count[0] == 2 && p.line_count[1] == 2 && p.line_count[2] == 1 && p.line_count[3] == 0 && p.total_lines == 5);
  // GE: module 0 slots 0-3 (wires 0, 0, 1, 1), module 1 slot 0 (wire 2); block select 6.
  const uint16_t ge_mux[] = {0x180, 0x181, 0x182, 0x183, 0x184};
  const uint8_t ge_line[] = {0, 1, 0, 1, 0}, ge_entry[] = {4, 0, 5, 1, 6};
  for (uint32_t i = 0; i < 5; ++i) {
    CHECK(p.places[i].segment == 0 && p.places[i].muxsel == ge_mux[i] && p.places[i].line == ge_line[i] &&
          p.places[i].entry == ge_entry[i] && p.places[i].even == (i % 2 == 0));
  }
  // SQ: wire 0, even, block select 9, in each engine's segment.
  CHECK(p.places[5].segment == 1 && p.places[5].muxsel == 0x240 && p.places[5].line == 0 && p.places[5].entry == 0);
  CHECK(p.places[6].segment == 2 && p.places[6].muxsel == 0x240 && p.places[6].line == 0 && p.places[6].entry == 0);
  // CB: block select 0, shader array 1 at bit 10, instance 2 at bit 11.
  CHECK(p.places[7].segment == 1 && p.places[7].muxsel == 0x1400 && p.places[7].line == 0 && p.places[7].entry == 1);
  CHECK(p.places[8].segment == 1 && p.places[8].muxsel == 0x1401 && p.places[8].line == 1 && p.places[8].entry == 0 && !p.places[8].even);
  uint32_t line[8];
  spm_line_dwords(p, 0, 0, ArrayView<uint32_t>(line));
  CHECK(line[0] == 0xF0F0F0F0u && line[1] == 0xF0F0F0F0u && line[2] == 0x01820180u && line[3] == 0x00000184u && line[4] == 0 && line[7] == 0);
  spm_line_dwords(p, 0, 1, ArrayView<uint32_t>(line));
  CHECK(line[0] == 0x01830181u && line[1] == 0);
  // Selects: GE module 0 SELECT = 10 | CNTR_MODE 1 | 11 << 10, SELECT1 = 12 | 13 << 10; module 1 SELECT = 14 | CNTR_MODE 1.
  const SpmInstanceSelects& ge = p.instances[0];
  CHECK(ge.grbm_gfx_index == 0xA0000000u && ge.select[0] == (10u | 1u << 20 | 11u << 10) && ge.select1[0] == (12u | 13u << 10) &&
        ge.select[1] == (14u | 1u << 20) && ge.select1[1] == 0 && ge.used == 0b11);
  CHECK(p.instances[1].grbm_gfx_index == 0x20000000u && p.instances[1].select[0] == (3u | 3u << 20 | 0xF000u));
  CHECK(p.instances[2].grbm_gfx_index == 0x20010000u && p.instances[2].select[0] == (4u | 3u << 20 | 0xF000u));
  CHECK(p.instances[3].grbm_gfx_index == 0x102u && p.instances[3].select[0] == (9u | 1u << 20 | 20u << 10));
}

void test_spm_line_rule() {
  // Global with only the timestamp: e = 1, o = 0 -> 1 line. 13 more even counters fill line 0; the 14th starts line 2 (e = 2, o = 0 ->
  // 3 lines). Odd lines: with e = 1 and o = 1 -> 2 lines.
  CHECK(plan_spm(ArrayView<const SpmCounter>(), kShape, &g_plan) == SpmStatus::kOk && g_plan.line_count[0] == 1 && g_plan.total_lines == 1);
  // GE: 4 modules of 2 wires and GL2C: 2 modules of 2 wires (4 slots each, slots 0 and 2 even); CHC: 4 instances of 1 module.
  const uint32_t ge = block("GE"), gl2c = block("GL2C");
  const SpmCounter mixed[] = {{ge, {0, 0, 0}, 1}, {gl2c, {0, 0, 0}, 2}, {gl2c, {0, 0, 0}, 3}};
  CHECK(plan_spm(ArrayView<const SpmCounter>(mixed), kShape, &g_plan) == SpmStatus::kOk);
  CHECK(g_plan.line_count[0] == 2 && g_plan.places[2].line == 1);
  // Thirteen even counters: GE slots 0 and 2 of four modules (8 evens) + GL2C slots 0 and 2 of two modules (4) + CHC instance 0 (1).
  SpmCounter many[26];
  uint32_t n = 0;
  for (uint32_t i = 0; i < 16; ++i) many[n++] = {ge, {0, 0, 0}, i};          // 8 even, 8 odd
  for (uint32_t i = 0; i < 8; ++i) many[n++] = {gl2c, {0, 0, 0}, i};        // 4 even, 4 odd
  many[n++] = {block("CHC"), {0, 0, 0}, 1};                                   // even
  many[n++] = {block("CHC"), {0, 0, 1}, 1};                                   // even: 4 + 14 = 18 even entries -> e = 2
  CHECK(plan_spm(ArrayView<const SpmCounter>(many, n), kShape, &g_plan) == SpmStatus::kOk);
  CHECK(g_plan.line_count[0] == 3 && g_plan.total_lines == 3);
  CHECK(g_plan.places[n - 1].line == 2 && g_plan.places[n - 1].entry == 1 && g_plan.places[n - 2].line == 2 && g_plan.places[n - 2].entry == 0);
}

void test_spm_refusals() {
  const uint32_t sq = block("SQ"), cb = block("CB");
  SpmCounter c[kSpmMaxCounters + 1];
  for (uint32_t i = 0; i < 17; ++i) c[i] = {sq, {0, 0, 0}, i};
  CHECK(plan_spm(ArrayView<const SpmCounter>(c, 16), kShape, &g_plan) == SpmStatus::kOk);
  CHECK(plan_spm(ArrayView<const SpmCounter>(c, 17), kShape, &g_plan) == SpmStatus::kNoWire);
  for (uint32_t i = 0; i < 5; ++i) c[i] = {cb, {0, 0, 0}, i};
  CHECK(plan_spm(ArrayView<const SpmCounter>(c, 4), kShape, &g_plan) == SpmStatus::kOk);
  CHECK(plan_spm(ArrayView<const SpmCounter>(c, 5), kShape, &g_plan) == SpmStatus::kNoWire);
  // RMI: two modules of one wire: two slots each.
  for (uint32_t i = 0; i < 5; ++i) c[i] = {block("RMI"), {0, 0, 0}, i};
  CHECK(plan_spm(ArrayView<const SpmCounter>(c, 4), kShape, &g_plan) == SpmStatus::kOk && g_plan.places[2].muxsel == ((11u << 6) | 2u));
  CHECK(plan_spm(ArrayView<const SpmCounter>(c, 5), kShape, &g_plan) == SpmStatus::kNoWire);
  const SpmCounter no_spm[] = {{block("GRBM"), {0, 0, 0}, 1}};
  CHECK(plan_spm(ArrayView<const SpmCounter>(no_spm), kShape, &g_plan) == SpmStatus::kBadCounter);
  const SpmCounter bad_event[] = {{cb, {0, 0, 0}, 452}};
  CHECK(plan_spm(ArrayView<const SpmCounter>(bad_event), kShape, &g_plan) == SpmStatus::kBadCounter);
  const SpmCounter bad_instance[] = {{cb, {2, 0, 0}, 1}};
  CHECK(plan_spm(ArrayView<const SpmCounter>(bad_instance), kShape, &g_plan) == SpmStatus::kBadCounter);
  const SpmCounter bad_block[] = {{perf::kBlockCount, {0, 0, 0}, 1}};
  CHECK(plan_spm(ArrayView<const SpmCounter>(bad_block), kShape, &g_plan) == SpmStatus::kBadCounter);
  CHECK(plan_spm(ArrayView<const SpmCounter>(c, kSpmMaxCounters + 1), kShape, &g_plan) == SpmStatus::kTooMany);
  const PerfChipShape wide{5, 2, 4};
  CHECK(plan_spm(ArrayView<const SpmCounter>(), wide, &g_plan) == SpmStatus::kBadCounter);
  // Past the instance capacity: 33 distinct instances (CB: 2 SE x 2 SA x 4 = 16, TCP/TA/TD 16 each).
  uint32_t n = 0;
  for (const char* name : {"CB", "TA", "TD"}) {
    for (uint32_t se = 0; se < 2; ++se) {
      for (uint32_t sa = 0; sa < 2; ++sa) {
        for (uint32_t i = 0; i < 4 && n < kSpmMaxCounters; ++i) c[n++] = {block(name), {se, sa, i}, 1};
      }
    }
  }
  CHECK(plan_spm(ArrayView<const SpmCounter>(c, n), kShape, &g_plan) == SpmStatus::kTooMany);
}

// A register model of the RLC SPM programming: SET_UCONFIG_REG and WRITE_DATA (one address) replayed, GRBM_GFX_INDEX followed.
struct SpmModel {
  uint32_t grbm = 0xE0000000u;
  uint32_t regs[0x4000] = {};                 // the user-config space, last write wins
  uint32_t global_ram[256] = {};
  uint32_t se_ram[4][512] = {};
  uint32_t global_addr = 0, se_addr[4] = {};
  // The counter SELECT/SELECT1 writes in order, with the GRBM_GFX_INDEX they were made under.
  uint32_t select_grbm[64] = {};
  uint32_t select_reg[64] = {}, select_value[64] = {};
  uint32_t select_writes = 0;
  bool ok = true;

  void write(uint32_t reg, uint32_t value) {
    if (reg == 0x30800) grbm = value;
    if (reg == 0x37224) global_addr = value;
    if (reg == 0x3721C) se_addr[(grbm >> 16) & 3] = value;
    if (reg == 0x37228) {
      if (grbm != 0xE0000000u || global_addr >= 256) ok = false;
      else global_ram[global_addr++] = value;
    }
    if (reg == 0x37220) {
      const uint32_t se = (grbm >> 16) & 3;
      if ((grbm & 0x80000000u) != 0 || se_addr[se] >= 512) ok = false;
      else se_ram[se][se_addr[se]++] = value;
    }
    if (reg >= 0x36000 && reg < 0x37200 && reg != 0x36020 && reg != 0x36780 && select_writes < 64) {
      select_grbm[select_writes] = grbm;
      select_reg[select_writes] = reg;
      select_value[select_writes++] = value;
    }
    if (reg >= 0x30000 && reg < 0x40000) regs[(reg - 0x30000) / 4] = value;
  }
  void run(const uint32_t* words, uint32_t count) {
    for (uint32_t i = 0; i < count;) {
      const uint32_t h = words[i];
      const uint32_t op = h >> 8 & 0xFF, n = (h >> 16 & 0x3FFF) + 1;
      if (h >> 30 != 3 || i + 1 + n > count) {
        ok = false;
        return;
      }
      const uint32_t* p = words + i + 1;
      if (op == 0x79) {
        for (uint32_t k = 1; k < n; ++k) write(0x30000 + 4 * (p[0] + k - 1), p[k]);
      } else if (op == 0x37) {
        if ((p[0] & 0xF00) != 0 || (p[0] & 1u << 16) == 0 || p[2] != 0) ok = false;
        for (uint32_t k = 3; k < n; ++k) write(p[1] * 4, p[k]);
      } else {
        ok = false;
      }
      i += 1 + n;
    }
  }
};
SpmModel g_model;

void test_spm_setup() {
  CHECK(plan_example() == SpmStatus::kOk);
  const SpmRing ring{0x123400000ull, 4096, 64};
  const Optional<uint32_t> words = spm_setup_words(g_plan, ring);
  CHECK(words.has_value() && *words == 147);
  Stream s;
  emit_spm_setup(s.writer, g_plan, ring);
  CHECK(s.writer.ok() && s.writer.written() == *words);
  g_model.run(s.buffer, s.writer.written());
  CHECK(g_model.ok);
  auto reg = [](uint32_t r) { return g_model.regs[(r - 0x30000) / 4]; };
  CHECK(reg(0x37200) == 64u << 16 && reg(0x37204) == 0x23400000u && reg(0x37208) == 1 && reg(0x3720C) == 4096 && reg(0x3726C) == 0);
  CHECK(reg(0x37210) == 0 && reg(0x3727C) == (2u | 1u << 8) && reg(0x37280) == (5u | 2u << 8));
  CHECK(g_model.grbm == 0xE0000000u);   // broadcast restored
  // Global mux RAM: line 0 then line 1, 8 dwords each.
  CHECK(g_model.global_ram[0] == 0xF0F0F0F0u && g_model.global_ram[2] == 0x01820180u && g_model.global_ram[3] == 0x184u &&
        g_model.global_ram[8] == 0x01830181u && g_model.global_ram[16] == 0);
  CHECK(g_model.se_ram[0][0] == (0x240u | 0x1400u << 16) && g_model.se_ram[0][8] == 0x1401u && g_model.se_ram[1][0] == 0x240u &&
        g_model.se_ram[1][8] == 0);
  // Selects: GE module 0 and 1 (SELECT then SELECT1), the SQ of each engine, CB with its SELECT1.
  const uint32_t expect_reg[] = {0x36200, 0x36204, 0x36208, 0x3620C, 0x36700, 0x36700, 0x37004, 0x37008};
  const uint32_t expect_grbm[] = {0xA0000000u, 0xA0000000u, 0xA0000000u, 0xA0000000u, 0x20000000u, 0x20010000u, 0x102u, 0x102u};
  CHECK(g_model.select_writes == 8);
  for (uint32_t i = 0; i < 8 && i < g_model.select_writes; ++i) {
    CHECK(g_model.select_reg[i] == expect_reg[i] && g_model.select_grbm[i] == expect_grbm[i]);
  }
  CHECK(g_model.select_value[4] == (3u | 3u << 20 | 0xF000u) && g_model.select_value[7] == 0);
  // Refusals: unaligned ring, small ring, short interval, interval above 16 bits, room.
  const SpmRing bad[] = {{0x123400010ull, 4096, 64}, {0x1000, 32 + 5 * 32 - 32, 64}, {0x1000, 4096, 31}, {0x1000, 4096, 0x10000},
                         {uint64_t{1} << 48, 4096, 64}, {0x1000, 4100, 64}};
  for (const SpmRing& b : bad) {
    Stream t;
    emit_spm_setup(t.writer, g_plan, b);
    CHECK(t.refused() && !spm_setup_words(g_plan, b).has_value());
  }
  {
    Stream t;
    emit_spm_setup(t.writer, g_plan, {0x1000, 32 + 5 * 32, 32});   // the smallest ring that holds one sample
    CHECK(t.writer.ok());
  }
  for (uint32_t room = 0; room < *words; room += 7) {
    Stream t(room);
    emit_spm_setup(t.writer, g_plan, ring);
    CHECK(t.refused());
  }
  {
    Stream t;
    emit_spm_start(t.writer);
    emit_spm_stop(t.writer);
    emit_spm_reset(t.writer);
    CHECK(t.is({SET_UC(0x36020, 0x10), SET_UC(0x36020, 0x10), SET_UC(0x36020, 0)}));
    Stream u(2);
    emit_spm_start(u.writer);
    CHECK(u.refused());
  }
}

void put16(uint8_t* p, uint16_t v) {
  p[0] = static_cast<uint8_t>(v);
  p[1] = static_cast<uint8_t>(v >> 8);
}

uint8_t g_ring[32 + 2 * 5 * 32];

void test_spm_ring() {
  CHECK(plan_example() == SpmStatus::kOk);
  const uint32_t total = g_plan.total_lines;
  for (uint8_t& b : g_ring) b = 0;
  const uint32_t written = 2 * total * 32;
  g_ring[0] = static_cast<uint8_t>(written);
  g_ring[1] = static_cast<uint8_t>(written >> 8);
  for (uint32_t k = 0; k < 2; ++k) {
    for (uint32_t l = 0; l < total; ++l) {
      for (uint32_t n = 0; n < 16; ++n) put16(g_ring + 32 + (k * total + l) * 32 + 2 * n, static_cast<uint16_t>(k * 1000 + l * 16 + n));
    }
  }
  ArrayView<const uint8_t> ring(g_ring);
  const Optional<SpmRingContents> c = spm_ring_contents(ring, total);
  CHECK(c.has_value() && c->samples == 2 && !c->overflow);
  // Sample 1's timestamp: entries 0-3 of its first line, 1000..1003.
  CHECK(*spm_sample_timestamp(ring, total, 1) == (uint64_t{1000} | uint64_t{1001} << 16 | uint64_t{1002} << 32 | uint64_t{1003} << 48));
  CHECK(*spm_counter_value(ring, g_plan, 0, 0) == 4);           // GE 0: global line 0 entry 4
  CHECK(*spm_counter_value(ring, g_plan, 1, 1) == 1016);        // GE 1: global line 1 entry 0
  CHECK(*spm_counter_value(ring, g_plan, 1, 8) == 1048);        // CB 1: SE 0 line 1 -> line 3
  CHECK(*spm_counter_value(ring, g_plan, 0, 6) == 64);          // SQ SE 1: line 4
  CHECK(*spm_counter_value(ring, g_plan, 1, 7) == 1000 + 32 + 1);   // CB 0: SE 0 line 0 entry 1 -> line 2
  CHECK(!spm_counter_value(ring, g_plan, 2, 0).has_value() && !spm_counter_value(ring, g_plan, 0, 9).has_value());
  CHECK(!spm_sample_timestamp(ring, total, 2).has_value() && !spm_sample_timestamp(ring, 0, 0).has_value());
  g_ring[0] = static_cast<uint8_t>(written + 1);
  CHECK(spm_ring_contents(ring, total)->overflow && spm_ring_contents(ring, total)->samples == 2);
  g_ring[0] = static_cast<uint8_t>(total * 32 + 16);
  g_ring[1] = 0;
  CHECK(spm_ring_contents(ring, total)->overflow && spm_ring_contents(ring, total)->samples == 1);
  for (uint32_t n = 0; n < 32; ++n) CHECK(!spm_ring_contents(ArrayView<const uint8_t>(g_ring, n), total).has_value());
  CHECK(!spm_ring_contents(ring, 0).has_value());
  for (uint32_t n = 0; n < sizeof(g_ring); n += 3) {
    // Truncated rings never read past their end.
    ArrayView<const uint8_t> cut(g_ring, n);
    (void)spm_counter_value(cut, g_plan, 1, 8);
    (void)spm_sample_timestamp(cut, total, 1);
    (void)spm_ring_contents(cut, total);
  }
}

}  // namespace

int main() {
  test_blocks();
  test_sampled();
  test_spm_plan();
  test_spm_line_rule();
  test_spm_refusals();
  test_spm_setup();
  test_spm_ring();
  if (g_failed != 0) {
    printf("AmdNavi1xPerfCountersTest: %d checks failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi1xPerfCountersTest: all checks passed\n");
  return 0;
}
