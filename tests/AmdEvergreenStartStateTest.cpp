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

// docs/Hardware/AMD/EvergreenNorthernIslands.md 11.1 / 11.1a and the GPR allocation modes: the start-of-stream IB of every family is
// decoded back into a register model (an independent PM4 parser below) and compared with the tables of the document; the GPR
// allocator is driven through the dynamic/static transitions, the default split, the exact split and the refusal; and every builder
// refuses a buffer that is one word too small without writing anything.
#include <stdint.h>
#include <stdio.h>
#include <map>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenStartState.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenTables.hpp"

using namespace hardware::amd_evergreen;
using hardware::amd_radeon::Family;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

AmdEvergreenChip chip_of(Family family) {
  for (const tables::DeviceRow& row : tables::kDevices) {
    if (static_cast<uint32_t>(Family::Cedar) + row.family != static_cast<uint32_t>(family)) continue;
    AmdEvergreenChip chip;
    if (AmdEvergreenChip::identify(row.device, &chip)) return chip;
  }
  printf("FAILED: no device of family %u\n", static_cast<unsigned>(family));
  ++g_failed;
  return AmdEvergreenChip{};
}

// What the CP would do with the IB: SET_* packets into a register map, the other packets recorded.
struct Model {
  std::map<uint32_t, uint32_t> regs;
  std::map<uint32_t, uint32_t> writes;          // register -> number of times written
  std::vector<uint32_t> run_lengths_from;       // first register of each SET_* packet
  std::vector<uint32_t> run_lengths;
  std::vector<std::pair<uint32_t, std::vector<uint32_t>>> other;   // opcode, body
  bool malformed = false;
};

Model decode(const uint32_t* words, uint32_t count) {
  Model m;
  uint32_t i = 0;
  while (i < count) {
    const uint32_t header = words[i];
    if ((header >> 30) != 3) { m.malformed = true; return m; }
    const uint32_t body = ((header >> 16) & 0x3FFF) + 1;
    const uint32_t opcode = (header >> 8) & 0xFF;
    if (i + 1 + body > count) { m.malformed = true; return m; }
    uint32_t base = 0;
    switch (opcode) {
      case 0x68: base = 0x8000; break;
      case 0x69: base = 0x28000; break;
      case 0x6C: base = 0x3A200; break;
      case 0x6F: base = 0x3CFF0; break;
      default: base = 0; break;
    }
    if (base != 0) {
      const uint32_t first = base + words[i + 1] * 4;
      m.run_lengths_from.push_back(first);
      m.run_lengths.push_back(body - 1);
      for (uint32_t k = 0; k + 1 < body; ++k) {
        m.regs[first + 4 * k] = words[i + 2 + k];
        ++m.writes[first + 4 * k];
      }
    } else {
      m.other.emplace_back(opcode, std::vector<uint32_t>(words + i + 1, words + i + 1 + body));
    }
    i += 1 + body;
  }
  return m;
}

uint32_t reg(const Model& m, uint32_t r) {
  auto it = m.regs.find(r);
  if (it == m.regs.end()) {
    printf("  register 0x%05X not written\n", r);
    ++g_failed;
    return 0xDEADBEEF;
  }
  return it->second;
}
bool written(const Model& m, uint32_t r) { return m.regs.count(r) != 0; }

uint32_t run_at(const Model& m, uint32_t first) {
  for (size_t i = 0; i < m.run_lengths_from.size(); ++i) {
    if (m.run_lengths_from[i] == first) return m.run_lengths[i];
  }
  return 0;
}

Model start_model(const AmdEvergreenChip& chip, bool streamout, uint32_t* words_out = nullptr) {
  static uint32_t buffer[2048];
  AmdEvergreenWordWriter w(ArrayView<uint32_t>(buffer, 2048));
  CHECK(emit_start_state(w, chip, streamout));
  CHECK(!w.overflowed());
  CHECK(w.used() == start_state_words(chip, streamout));
  if (words_out) *words_out = w.used();
  Model m = decode(buffer, w.used());
  CHECK(!m.malformed);
  return m;
}

void preamble() {
  const Model m = start_model(chip_of(Family::Cypress), false);
  CHECK(m.other.size() == 3);
  if (m.other.size() != 3) return;
  CHECK(m.other[0].first == 0x28 && m.other[0].second == std::vector<uint32_t>({0x80000000u, 0x80000000u}));
  CHECK(m.other[1].first == 0x46 && m.other[1].second == std::vector<uint32_t>({0x10u | (4u << 8)}));   // PS_PARTIAL_FLUSH, index 4
  CHECK(m.other[2].first == 0x46 && m.other[2].second == std::vector<uint32_t>({0x19u}));              // PIPELINESTAT_START
}

// The entries both forms share (11.1), checked against literal values of the document.
void common(const Model& m, bool cayman) {
  CHECK(reg(m, 0x8C10) == 0 && reg(m, 0x8C14) == 0);               // SQ_GLOBAL_GPR_RESOURCE_MGMT_1/2
  CHECK(reg(m, 0x28350) == 0 && reg(m, 0x28354) == 0xF);           // SX_MISC, SX_SURFACE_SYNC
  CHECK(reg(m, 0x28800) == 0);                                     // DB_DEPTH_CONTROL
  CHECK(reg(m, 0x9100) == 0 && reg(m, 0x913C) == 4);               // SPI_CONFIG_CNTL(_1)
  CHECK(reg(m, 0x8E20) == 0xFFFFFFFF && reg(m, 0x8E24) == 0xFFFFFFFF && reg(m, 0x8E28) == 0xFFFFFFFE);
  for (uint32_t r = 0x28900; r <= 0x28914; r += 4) CHECK(reg(m, r) == 0);   // ring item sizes
  CHECK(reg(m, 0x28830) == 0 && reg(m, 0x28834) == 0);
  for (uint32_t r = 0x2891C; r <= 0x28928; r += 4) CHECK(reg(m, r) == 0);   // SQ_GS_VERT_ITEMSIZE*
  CHECK(run_at(m, 0x28A10) == 13);                                 // VGT_OUTPUT_PATH_CNTL .. VGT_GS_MODE
  for (uint32_t r = 0x28A10; r <= 0x28A40; r += 4) {
    uint32_t expected = 0;
    if (r == 0x28A18) expected = 0x42800000;                       // 64.0f
    if (r == 0x28A1C) expected = cayman ? 0 : 0x3F800000;          // 0.0 / 1.0
    if (r == 0x28A20) expected = 16;
    CHECK(reg(m, r) == expected);
  }
  CHECK(reg(m, 0x28B98) == 0);                                     // VGT_STRMOUT_BUFFER_CONFIG
  CHECK(reg(m, 0x8A14) == 7);                                      // PA_CL_ENHANCE
  CHECK(reg(m, 0x288E8) == 0 && reg(m, 0x288EC) == 0);             // SQ_LDS_ALLOC(_PS)
  CHECK(reg(m, 0x288F0) == 0xFFFFFFFF);                            // SQ_VTX_SEMANTIC_CLEAR
  CHECK(reg(m, 0x28400) == 0xFFFFFFFF && reg(m, 0x28404) == 0);    // VGT_MAX/MIN_VTX_INDX
  CHECK(reg(m, 0x3CFF0) == 0);                                     // SQ_VTX_BASE_VTX_LOC (control constant)
  CHECK(reg(m, 0x28200) == 0 && reg(m, 0x2820C) == 0xFFFF && reg(m, 0x28230) == 0xAAAAAAAA && reg(m, 0x28820) == 0);
  CHECK(reg(m, 0x28240) == 0 && reg(m, 0x28244) == (16384u | (16384u << 16)));   // generic scissor
  CHECK(reg(m, 0x28030) == 0 && reg(m, 0x28034) == (16384u | (16384u << 16)));   // screen scissor
  for (uint32_t r : {0x28848u, 0x28864u, 0x2887Cu, 0x28894u, 0x288C0u, 0x288D8u}) CHECK(reg(m, r) == 0);   // SQ_PGM_RESOURCES_2_*
  for (uint32_t base : {0x28140u, 0x28180u, 0x281C0u, 0x28F80u, 0x28FC0u}) {
    for (uint32_t k = 0; k < 16; ++k) CHECK(reg(m, base + 4 * k) == 0);
  }
  for (uint32_t r : {0x28010u, 0x28234u, 0x286C8u, 0x286E4u, 0x286E8u, 0x28B54u, 0x28B58u, 0x28B6Cu}) CHECK(reg(m, r) == 0);
  for (uint32_t index : {0u, 32u, 64u, 96u, 128u}) CHECK(reg(m, 0x3A200 + 4 * index) == 0x01000FFF);
  CHECK(!written(m, 0x3A200 + 4));                                 // only the five loop constants
  for (uint32_t r : {0x28028u, 0x286DCu, 0x28AC0u, 0x28AC4u, 0x28AC8u, 0x288A8u}) CHECK(reg(m, r) == 0);
  // Nothing written twice.
  for (const auto& [r, n] : m.writes) {
    if (n != 1) printf("  0x%05X written %u times\n", r, n);
    CHECK(n == 1);
  }
}

void cayman_state() {
  for (Family family : {Family::Cayman, Family::Aruba}) {
    const Model m = start_model(chip_of(family), false);
    CHECK(reg(m, 0x8C00) == 2);                                    // SQ_CONFIG = EXPORT_SRC_C
    CHECK(reg(m, 0x8C04) == (4u << 28));                           // NUM_CLAUSE_TEMP_GPRS(4)
    CHECK(reg(m, 0x8D8C) == (1u << 8));                            // dynamic GPRs
    CHECK(reg(m, 0x28BD4) == 0x76543210 && reg(m, 0x28BD8) == 0xFEDCBA98);
    CHECK(reg(m, 0x28724) == 0x3FFF);                              // GDS_ADDR_SIZE
    CHECK(!written(m, 0x8C18) && !written(m, 0x8E2C));             // no thread table, no LDS split
    CHECK(!written(m, 0x28B5C) && !written(m, 0x28B68));           // only SHADER_STAGES_EN, LS_HS_CONFIG, TF_PARAM
    CHECK(!written(m, 0x28B28));
    common(m, true);
  }
  const Model with_so = start_model(chip_of(Family::Cayman), true);
  CHECK(reg(with_so, 0x28B28) == 0);                               // VGT_STRMOUT_DRAW_OPAQUE_OFFSET with stream-out
}

void evergreen_state() {
  struct Row {
    Family family;
    uint32_t ps, vgs, hl, stack;
    bool vc;
  };
  const Row rows[] = {
      {Family::Cedar, 96, 16, 16, 42, false},   {Family::Palm, 96, 16, 16, 42, false},   {Family::Redwood, 128, 20, 20, 42, true},
      {Family::Juniper, 128, 20, 20, 85, true}, {Family::Cypress, 128, 20, 20, 85, true}, {Family::Hemlock, 128, 20, 20, 85, true},
      {Family::Barts, 128, 20, 20, 85, true},   {Family::Sumo, 96, 25, 16, 42, false},   {Family::Sumo2, 96, 25, 16, 85, false},
      {Family::Turks, 128, 20, 20, 42, true},   {Family::Caicos, 96, 10, 10, 42, false},
  };
  for (const Row& row : rows) {
    const Model m = start_model(chip_of(row.family), false);
    const uint32_t prio = (3u << 20) | (3u << 22) | (1u << 26) | (2u << 28) | (3u << 30);
    CHECK(reg(m, 0x8C00) == ((row.vc ? 1u : 0u) | 2u | prio));
    CHECK(run_at(m, 0x8C18) == 5);                                 // one 5-register run
    CHECK(reg(m, 0x8C18) == (row.ps | (row.vgs << 8) | (row.vgs << 16) | (row.vgs << 24)));
    CHECK(reg(m, 0x8C1C) == (row.hl | (row.hl << 8)));
    for (uint32_t r = 0x8C20; r <= 0x8C28; r += 4) CHECK(reg(m, r) == (row.stack | (row.stack << 16)));
    CHECK(reg(m, 0x8E2C) == (0x1000u | (0x1000u << 16)));          // SQ_LDS_RESOURCE_MGMT
    // Not in the Evergreen start state.
    CHECK(!written(m, 0x8C04) && !written(m, 0x8D8C) && !written(m, 0x28BD4) && !written(m, 0x28724));
    if (row.family == Family::Caicos) {
      CHECK(!written(m, 0x28B5C) && !written(m, 0x28B60) && !written(m, 0x28B64) && !written(m, 0x28B68));
    } else {
      CHECK(run_at(m, 0x28B54) == 7);
      for (uint32_t r = 0x28B54; r <= 0x28B6C; r += 4) CHECK(reg(m, r) == 0);
    }
    common(m, false);
  }
}

void packing_and_failures() {
  // Every builder refuses a buffer one word short and writes nothing.
  const AmdEvergreenChip cypress = chip_of(Family::Cypress);
  const uint32_t words = start_state_words(cypress, true);
  CHECK(words > kStartPreambleWords);
  std::vector<uint32_t> small(words - 1, 0x12345678);
  AmdEvergreenWordWriter w(ArrayView<uint32_t>(small.data(), small.size()));
  CHECK(!emit_start_state(w, cypress, true));
  CHECK(w.used() == 0 && !w.overflowed());
  for (uint32_t v : small) CHECK(v == 0x12345678);

  // Runs: consecutive registers of one space merge, a change of space or a gap splits.
  StateWrites list;
  list.add(0x8C00, 1);
  list.add(0x8C04, 2);
  list.add(0x28000, 3);   // context space
  list.add(0x28008, 4);   // gap
  list.add(0x3A200, 5);   // loop constant
  list.add(0x3CFF0, 6);   // control constant
  CHECK(state_writes_words(list.view()) == (2 + 2) + (2 + 1) + (2 + 1) + (2 + 1) + (2 + 1));
  uint32_t buf[32] = {};
  AmdEvergreenWordWriter out(ArrayView<uint32_t>(buf, 32));
  CHECK(emit_state_writes(out, list.view()));
  const Model m = decode(buf, out.used());
  CHECK(!m.malformed && m.run_lengths.size() == 5);
  CHECK(buf[0] == ((3u << 30) | (2u << 16) | (0x68u << 8)) && buf[1] == 0x300 && buf[2] == 1 && buf[3] == 2);
  CHECK(reg(m, 0x28000) == 3 && reg(m, 0x28008) == 4 && reg(m, 0x3A200) == 5 && reg(m, 0x3CFF0) == 6);

  // A register outside every space, or misaligned, is refused without a word written.
  for (uint32_t bad : {0x7FFCu, 0xAC00u, 0x29000u, 0x3A500u, 0x3D000u, 0x28002u}) {
    StateWrites b;
    b.add(0x8C00, 0);
    b.add(bad, 0);
    CHECK(state_writes_words(b.view()) == 0);
    AmdEvergreenWordWriter o(ArrayView<uint32_t>(buf, 32));
    CHECK(!emit_state_writes(o, b.view()));
    CHECK(o.used() == 0);
  }
  CHECK(state_space(0x8000) == StateSpace::Config && state_space(0xABFC) == StateSpace::Config);
  CHECK(state_space(0x28FFC) == StateSpace::Context && state_space(0x3A4FC) == StateSpace::LoopConst);
  CHECK(state_space(0x3CFFC) == StateSpace::CtlConst && state_space(0x30000) == StateSpace::None);

  // The list refuses past its capacity and remembers it.
  StateWrites full;
  full.add_run(0x28000, StateWrites::kCapacity + 1, 0);
  CHECK(full.overflowed() && full.count() == StateWrites::kCapacity);
  uint32_t value = 0;
  CHECK(full.find(0x28000, &value) && !full.find(0x8000, &value));
}

Model config_model(const AmdEvergreenGprAllocator& a) {
  uint32_t buf[32] = {};
  AmdEvergreenWordWriter w(ArrayView<uint32_t>(buf, 32));
  CHECK(a.emit_config(w));
  CHECK(w.used() == a.config_words());
  Model m = decode(buf, w.used());
  CHECK(!m.malformed);
  CHECK(reg(m, 0x8040) == (1u << 15));   // WAIT_UNTIL.WAIT_3D_IDLE before every switch
  CHECK(run_at(m, 0x8C04) == 3);
  return m;
}

void gpr_allocation() {
  CHECK(kDefaultStaticSplit.total() + 2 * kClauseTempGprs == 255);
  const AmdEvergreenChip barts = chip_of(Family::Barts);
  AmdEvergreenGprAllocator a(barts);
  CHECK(a.mode() == GprMode::Dynamic);

  // Dynamic config: clause temporaries only, every limit 0x1E.
  {
    const Model m = config_model(a);
    CHECK(reg(m, 0x8C04) == (4u << 28) && reg(m, 0x8C08) == 0 && reg(m, 0x8C0C) == 0);
    CHECK(reg(m, 0x8D8C) == (1u << 8));
    const uint32_t limit = reg(m, 0x28838);
    for (uint32_t shift : {0u, 5u, 10u, 15u, 20u, 25u}) CHECK(((limit >> shift) & 0x1F) == 0x1E);
    CHECK((limit >> 30) == 0);
  }
  // No hull shader: stays dynamic.
  CHECK(a.prepare_draw(false, GprSplit{60, 30, 0, 0, 0, 0}) == GprUpdate::Unchanged);

  // A hull shader whose stages fit the defaults: the default split.
  CHECK(a.prepare_draw(true, GprSplit{40, 20, 0, 0, 10, 10}) == GprUpdate::Changed);
  CHECK(a.mode() == GprMode::Static);
  CHECK(a.split().ps == 93 && a.split().vs == 46 && a.split().gs == 31 && a.split().es == 31 && a.split().hs == 23 &&
        a.split().ls == 23);
  {
    const Model m = config_model(a);
    CHECK(reg(m, 0x8C04) == (93u | (46u << 16) | (4u << 28)));
    CHECK(reg(m, 0x8C08) == (31u | (31u << 16)));
    CHECK(reg(m, 0x8C0C) == (23u | (23u << 16)));
    CHECK(reg(m, 0x8D8C) == 0);
    CHECK(!written(m, 0x28838));
  }
  // Still within the current shares: nothing changes.
  CHECK(a.prepare_draw(true, GprSplit{93, 46, 31, 31, 23, 23}) == GprUpdate::Unchanged);

  // HS needs more than its default: each non-PS stage gets its use, PS the remainder.
  CHECK(a.prepare_draw(true, GprSplit{50, 40, 0, 0, 60, 30}) == GprUpdate::Changed);
  CHECK(a.split().vs == 40 && a.split().gs == 0 && a.split().es == 0 && a.split().hs == 60 && a.split().ls == 30);
  CHECK(a.split().ps == 247 - 130 && a.split().total() == 247);
  // A draw that fits that exact split keeps it, even where it would not fit the defaults.
  CHECK(a.prepare_draw(true, GprSplit{100, 10, 0, 0, 50, 5}) == GprUpdate::Unchanged);
  // A later draw that fits the defaults again (but not the current split) returns to them.
  CHECK(a.prepare_draw(true, GprSplit{93, 46, 0, 0, 0, 0}) == GprUpdate::Changed);
  CHECK(a.split().ps == 93 && a.split().hs == 23);

  // More than 247 in total: refused, nothing changed.
  const GprSplit before = a.split();
  CHECK(a.prepare_draw(true, GprSplit{120, 60, 0, 0, 60, 8}) == GprUpdate::Refused);
  CHECK(a.mode() == GprMode::Static && a.split().ps == before.ps && a.split().hs == before.hs);
  // Exactly 247 is accepted, PS keeping its need.
  CHECK(a.prepare_draw(true, GprSplit{120, 60, 0, 0, 60, 7}) == GprUpdate::Changed);
  CHECK(a.split().ps == 120 && a.split().total() == 247);

  // The next draw without tessellation turns dynamic GPRs back on.
  CHECK(a.prepare_draw(false, GprSplit{}) == GprUpdate::Changed);
  CHECK(a.mode() == GprMode::Dynamic);
  CHECK(a.config_words() == 14);

  // Too little room: nothing written.
  uint32_t buf[13] = {};
  AmdEvergreenWordWriter tight(ArrayView<uint32_t>(buf, 13));
  CHECK(!a.emit_config(tight) && tight.used() == 0);

  // Cayman always runs dynamic GPRs and has no config state.
  AmdEvergreenGprAllocator c(chip_of(Family::Cayman));
  CHECK(c.prepare_draw(true, GprSplit{200, 100, 0, 0, 100, 100}) == GprUpdate::Unchanged);
  CHECK(c.mode() == GprMode::Dynamic);
  uint32_t cb[32] = {};
  AmdEvergreenWordWriter cw(ArrayView<uint32_t>(cb, 32));
  CHECK(!c.emit_config(cw) && cw.used() == 0);
}

void thread_table() {
  // A family outside the table takes Cedar's row.
  const ThreadLimits t = thread_limits(Family::Cayman);
  CHECK(t.ps_threads == 96 && t.vs_gs_es_threads == 16 && t.hs_ls_threads == 16 && t.stack_entries == 42);
}

}  // namespace

int main() {
  preamble();
  cayman_state();
  evergreen_state();
  packing_and_failures();
  gpr_allocation();
  thread_table();
  if (g_failed) {
    printf("AmdEvergreenStartStateTest: %d failures\n", g_failed);
    return 1;
  }
  printf("AmdEvergreenStartStateTest: all passed\n");
  return 0;
}
