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

// The macro library (docs/Hardware/Nvidia/TuringAndLater.md 11.9, 11.2 step 2, 11.10, 11.7 indirect draws, 11.6 step 6): the library
// passes the encoding checker for every 3D class; the upload sequence decoded with literal method offsets; then every macro executed in
// the engine model (FakeNvTuringEngine.hpp) from the push buffer the builders write: SET_PRIV_REG against a FECS that answers and one
// that does not, indirect draws and multi-draws against the methods nv_turing_draw would send for the same records (strides, pads,
// zero-count records, count buffers below, at and above the maximum, calls split at the FIFO limit), indirect dispatch into the QMD
// grid words of each layout, and every refusal leaving the stream unchanged.
#include <vector>
#include "FakeNvTuringCheck.hpp"
#include "FakeNvTuringEngine.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoPush.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringCompute.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringMacros.hpp"

using namespace hardware::nv_turing;
using hardware::nv_memfifo::NvMemFifoChip;
using hardware::nv_memfifo::NvMemFifoPushWriter;
using nvturingtest::FakeNvTuringEngine;
using nvturingtest::MethodWrite;

namespace {

NvMemFifoChip chip_of(uint16_t chipset) {
  NvMemFifoChip chip;
  CHECK(hardware::nv_memfifo::nvmf_describe_chip(chipset, &chip));
  return chip;
}

struct ClassCase {
  uint16_t chipset, threed, compute;
};
constexpr ClassCase kCases[] = {
    {0x164, 0xc597, 0xc5c0}, {0x170, 0xc697, 0xc6c0}, {0x172, 0xc797, 0xc7c0}, {0x192, 0xc997, 0xc9c0}, {0x180, 0xcb97, 0xcbc0},
};

void library_checks() {
  const uint16_t all[] = {0xc597, 0xc697, 0xc797, 0xc997, 0xcb97, 0xcd97, 0xce97};
  for (const uint16_t cls : all) {
    NvTuringMacroLibrary lib;
    CHECK(lib.build(cls));
    CHECK(lib.built() && lib.threed_class() == cls);
    uint32_t bad = 0;
    CHECK(nv_turing_mme_check(lib.words(), &bad) == NvTuringMmeError::None);
    CHECK(lib.words().size() % 3 == 0 && lib.words().size() <= NvTuringMacroLibrary::kCapacityWords);
    CHECK(lib.start_word(NvTuringMacro::SetPrivReg) == 0);
    for (uint32_t m = 1; m < kNvTuringMacroCount; ++m) {
      CHECK(lib.start_word(static_cast<NvTuringMacro>(m)) > lib.start_word(static_cast<NvTuringMacro>(m - 1)));
      CHECK(lib.start_word(static_cast<NvTuringMacro>(m)) % 3 == 0);
      CHECK(lib.start_word(static_cast<NvTuringMacro>(m)) < lib.words().size());
    }
  }
  NvTuringMacroLibrary lib;
  CHECK(!lib.build(0xc5c0));   // compute class
  CHECK(!lib.build(0xc397));   // Volta
  CHECK(!lib.built());
}

void upload() {
  for (const ClassCase& k : kCases) {
    const NvMemFifoChip chip = chip_of(k.chipset);
    NvTuringMacroLibrary lib;
    CHECK(lib.build(k.threed));
    std::vector<uint32_t> buffer(2048);
    NvMemFifoPushWriter push(chip, ArrayView<uint32_t>(buffer.data(), buffer.size()));
    CHECK(nv_turing_upload_macros(push, k.threed, lib));
    FakeNvTuringEngine engine;
    CHECK(engine.execute(chip, push.words()));
    const std::vector<MethodWrite> m = engine.methods(0);
    // LOAD_MME_START_ADDRESS_RAM_POINTER 0x011c = m, LOAD_MME_START_ADDRESS_RAM 0x0120 = start, for each macro.
    CHECK(m.size() == 2 * kNvTuringMacroCount + 1 + lib.words().size() + 1);
    for (uint32_t i = 0; i < kNvTuringMacroCount; ++i) {
      CHECK(m[2 * i] == (MethodWrite{0, 0x011c, i, false}));
      CHECK(m[2 * i + 1] == (MethodWrite{0, 0x0120, lib.start_word(static_cast<NvTuringMacro>(i)), false}));
      CHECK(engine.start(i) == lib.start_word(static_cast<NvTuringMacro>(i)));
    }
    CHECK(m[2 * kNvTuringMacroCount] == (MethodWrite{0, 0x0114, 0, false}));
    for (uint64_t i = 0; i < lib.words().size(); ++i) {
      CHECK(m[2 * kNvTuringMacroCount + 1 + i].method == 0x0118);
      CHECK(engine.ram()[i] == lib.words()[i]);
    }
    CHECK(m.back() == (MethodWrite{0, 0x0574, 1, false}));   // SET_MME_DATA_FIFO_CONFIG SIZE_4KB
  }
  // Blackwell: no SET_MME_DATA_FIFO_CONFIG.
  {
    const NvMemFifoChip chip = chip_of(0x1b2);
    NvTuringMacroLibrary lib;
    CHECK(lib.build(0xce97));
    std::vector<uint32_t> buffer(2048);
    NvMemFifoPushWriter push(chip, ArrayView<uint32_t>(buffer.data(), buffer.size()));
    CHECK(nv_turing_upload_macros(push, 0xce97, lib));
    FakeNvTuringEngine engine(true);
    CHECK(engine.execute(chip, push.words()));
    CHECK(engine.methods(0).back().method == 0x0118);
  }
  // Refusals: a library for another class, an unbuilt library, a buffer too short (nothing left behind).
  {
    const NvMemFifoChip chip = chip_of(0x164);
    NvTuringMacroLibrary lib;
    CHECK(lib.build(0xc597));
    NvTuringMacroLibrary none;
    uint32_t small[64];
    NvMemFifoPushWriter push(chip, ArrayView<uint32_t>(small));
    CHECK(!nv_turing_upload_macros(push, 0xc797, lib));
    CHECK(!nv_turing_upload_macros(push, 0xc597, none));
    CHECK(!nv_turing_upload_macros(push, 0xc597, lib));
    CHECK(push.size() == 0 && !push.failed());
  }
}

// Uploads the library into a fresh engine and returns the writer position after it.
struct Rig {
  NvMemFifoChip chip;
  NvTuringMacroLibrary lib;
  std::vector<uint32_t> buffer;
  FakeNvTuringEngine engine;
  explicit Rig(uint16_t chipset, uint16_t threed, uint32_t words = 1 << 16) : chip(chip_of(chipset)), buffer(words) {
    CHECK(lib.build(threed));
    NvMemFifoPushWriter push(chip, ArrayView<uint32_t>(buffer.data(), buffer.size()));
    CHECK(nv_turing_upload_macros(push, threed, lib));
    CHECK(engine.execute(chip, push.words()));
    engine.log.clear();
  }
};

void set_priv_reg() {
  for (const ClassCase& k : kCases) {
    Rig rig(k.chipset, k.threed);
    rig.engine.priv[0x419ba4] = 0xffffffff;
    NvMemFifoPushWriter push(rig.chip, ArrayView<uint32_t>(rig.buffer.data(), rig.buffer.size()));
    CHECK(nv_turing_set_priv_reg(push, k.threed, 0x419ba4, 0, 1u << 3));
    CHECK(rig.engine.execute(rig.chip, push.words()));
    CHECK(rig.engine.priv[0x419ba4] == 0xfffffff7u);
    const std::vector<MethodWrite> m = rig.engine.methods(0, true);
    // WAIT_FOR_IDLE 0x0110, SCRATCH(0) 0x3400 = 0, SCRATCH(1) = value, SCRATCH(2) = mask, SET_FALCON04 0x2310 = register.
    CHECK(m.size() == 5);
    if (m.size() == 5) {
      CHECK(m[0] == (MethodWrite{0, 0x0110, 0, true}));
      CHECK(m[1] == (MethodWrite{0, 0x3400, 0, true}));
      CHECK(m[2] == (MethodWrite{0, 0x3404, 0, true}));
      CHECK(m[3] == (MethodWrite{0, 0x3408, 8, true}));
      CHECK(m[4] == (MethodWrite{0, 0x2310, 0x419ba4, true}));
    }
    // Setting bits through the mask only.
    NvMemFifoPushWriter p2(rig.chip, ArrayView<uint32_t>(rig.buffer.data(), rig.buffer.size()));
    rig.engine.priv[0x418800] = 0x00000001;
    CHECK(nv_turing_set_priv_reg(p2, k.threed, 0x418800, 0xffffffff, 3u << 23));
    CHECK(rig.engine.execute(rig.chip, p2.words()));
    CHECK(rig.engine.priv[0x418800] == (0x00000001u | (3u << 23)));
  }
  // A FECS that never answers: the macro keeps polling (STATE scratch 0, NO_OPERATION) until the model's step limit.
  {
    Rig rig(0x164, 0xc597);
    rig.engine.fecs = false;
    rig.engine.max_steps = 200;
    NvMemFifoPushWriter push(rig.chip, ArrayView<uint32_t>(rig.buffer.data(), rig.buffer.size()));
    CHECK(nv_turing_set_priv_reg(push, 0xc597, 0x419ea8, 0, 1u << 14));
    CHECK(!rig.engine.execute(rig.chip, push.words()));
    CHECK(rig.engine.macro_results.back() == NvTuringMmeError::StepLimit);
    uint32_t nops = 0;
    for (const MethodWrite& w : rig.engine.methods(0, true)) nops += w.method == 0x0100;
    CHECK(nops > 50);
  }
  // Refusals.
  {
    const NvMemFifoChip chip = chip_of(0x164);
    uint32_t buffer[16];
    NvMemFifoPushWriter push(chip, ArrayView<uint32_t>(buffer));
    CHECK(!nv_turing_set_priv_reg(push, 0xc597, 0x419ba6, 0, 1));         // misaligned
    CHECK(!nv_turing_set_priv_reg(push, 0xc597, 0x1000000, 0, 1));        // outside BAR0
    CHECK(!nv_turing_set_priv_reg(push, 0xc5c0, 0x419ba4, 0, 1));         // compute class
    CHECK(push.size() == 0);
    const uint32_t none[1] = {0};
    CHECK(!nv_turing_call_macro(push, 0xc597, NvTuringMacro::SetPrivReg, ArrayView<const uint32_t>(none, 0)));
    uint32_t many[65] = {};
    CHECK(!nv_turing_call_macro(push, 0xc597, NvTuringMacro::SetPrivReg, ArrayView<const uint32_t>(many)));
    CHECK(!nv_turing_call_macro(push, 0xc597, static_cast<NvTuringMacro>(4), ArrayView<const uint32_t>(many, 1)));
    CHECK(push.size() == 0);
  }
}

// What nv_turing_draw sends for one record (literal method offsets of the Commands companion).
void expected_draw(std::vector<MethodWrite>& out, bool indexed, uint32_t control, const uint32_t* r) {
  const uint32_t count = r[0], instances = r[1], first = r[2];
  const uint32_t offset = indexed ? r[3] : 0, first_instance = indexed ? r[4] : r[3];
  if (count == 0 || instances == 0) return;
  out.push_back({0, 0x1434, offset, true});          // SET_GLOBAL_BASE_VERTEX_INDEX
  out.push_back({0, 0x1438, first_instance, true});  // SET_GLOBAL_BASE_INSTANCE_INDEX
  out.push_back({0, 0x0260, control, true});         // SET_DRAW_CONTROL_A
  out.push_back({0, 0x0264, instances, true});       // SET_DRAW_CONTROL_B
  out.push_back({0, indexed ? 0x0268u : 0x0270u, first, true});
  out.push_back({0, indexed ? 0x026cu : 0x0274u, count, true});
}

// SET_DRAW_CONTROL_A: topology 3:0, PRIMITIVE_ID FIRST, INSTANCE_ID FIRST, SPLIT_MODE NORMAL_BEGIN_NORMAL_END, INSTANCE_ITERATE_ENABLE
// bit 9.
constexpr uint32_t control_of(uint32_t topology) { return topology | (1u << 9); }

struct DrawCase {
  bool indexed;
  uint32_t stride, draws;
  bool use_count;
  uint32_t count;
};

void run_draw_case(uint16_t chipset, uint16_t threed, const DrawCase& d) {
  Rig rig(chipset, threed);
  const uint64_t buffer = 0x12'0000'1000ull, count_address = 0x34'0000'0040ull;
  const uint32_t record = d.indexed ? 5 : 4;
  std::vector<MethodWrite> want;
  const uint32_t drawn = d.use_count ? (d.count < d.draws ? d.count : d.draws) : d.draws;
  for (uint32_t i = 0; i < d.draws; ++i) {
    uint32_t r[5];
    for (uint32_t w = 0; w < record; ++w) r[w] = 0x100 * i + w + 1;
    if (i % 7 == 3) r[0] = 0;   // zero-count records are skipped
    if (i % 11 == 5) r[1] = 0;  // so are zero-instance ones
    for (uint32_t w = 0; w < record; ++w) rig.engine.memory[buffer + uint64_t{i} * d.stride + 4 * w] = r[w];
    for (uint32_t w = record; w < d.stride / 4; ++w) rig.engine.memory[buffer + uint64_t{i} * d.stride + 4 * w] = 0xdead0000 + w;
    if (i < drawn) expected_draw(want, d.indexed, control_of(4), r);
  }
  rig.engine.memory[count_address] = d.count;
  NvTuringIndirectDraw draw;
  draw.indexed = d.indexed;
  draw.topology = 4;   // TRIANGLES
  draw.buffer = buffer;
  draw.stride = d.stride;
  draw.max_draws = d.draws;
  draw.count_address = d.use_count ? count_address : 0;
  NvMemFifoPushWriter push(rig.chip, ArrayView<uint32_t>(rig.buffer.data(), rig.buffer.size()));
  CHECK(nv_turing_draw_indirect(push, threed, draw));
  CHECK(rig.engine.execute(rig.chip, push.words()));
  for (const NvTuringMmeError e : rig.engine.macro_results) CHECK(e == NvTuringMmeError::None);
  const std::vector<MethodWrite> got = rig.engine.methods(0, true);
  CHECK(got.size() == want.size());
  for (uint64_t i = 0; i < got.size() && i < want.size(); ++i) {
    if (!(got[i] == want[i])) {
      printf("  draw case stride %u draws %u count %d/%u: write %llu got 0x%x=0x%x want 0x%x=0x%x\n", d.stride, d.draws, d.use_count,
             d.count, static_cast<unsigned long long>(i), got[i].method, got[i].value, want[i].method, want[i].value);
      CHECK(false);
      break;
    }
  }
  // Nothing read outside the records (the trailing pad of the last record is never fetched).
  CHECK(rig.engine.bad_reads.empty());
}

void draw_indirect() {
  const DrawCase cases[] = {
      {false, 16, 1, false, 0},   {false, 16, 9, false, 0},   {false, 32, 13, false, 0},  {true, 20, 1, false, 0},
      {true, 20, 12, false, 0},   {true, 64, 23, false, 0},   {false, 16, 10, true, 4},   {false, 16, 10, true, 10},
      {false, 16, 10, true, 99},  {false, 16, 10, true, 0},   {true, 24, 17, true, 9},    {false, 16, 600, false, 0},
      {true, 20, 700, true, 650}, {true, 20, 700, true, 100}, {false, 8192, 3, false, 0}, {true, 4100, 5, true, 4},
  };
  for (const DrawCase& d : cases) run_draw_case(0x164, 0xc597, d);
  // Every pre-Blackwell 3D class.
  for (const ClassCase& k : kCases) run_draw_case(k.chipset, k.threed, DrawCase{true, 20, 30, true, 21});

  // Calls are split at the FIFO limit: 600 four-word records of 16 bytes need ceil(600 / 254) = 3 calls.
  {
    Rig rig(0x164, 0xc597);
    NvTuringIndirectDraw draw;
    draw.buffer = 0x1000;
    draw.stride = 16;
    draw.max_draws = 600;
    NvMemFifoPushWriter push(rig.chip, ArrayView<uint32_t>(rig.buffer.data(), rig.buffer.size()));
    CHECK(nv_turing_draw_indirect(push, 0xc597, draw));
    uint32_t calls = 0;
    std::vector<uint32_t> fifo_lengths;
    FakeNvTuringEngine engine;
    engine.fifo_delivers = false;   // only the stream is of interest here
    (void)engine.execute(rig.chip, push.words());
    for (const MethodWrite& w : engine.log) {
      calls += w.method == 0x3808;   // CALL_MME_MACRO(1)
      if (w.method == 0x0560) fifo_lengths.push_back(w.value);
    }
    CHECK(calls == 3);
    CHECK(fifo_lengths.size() == 3);
    for (const uint32_t len : fifo_lengths) CHECK(len <= kNvTuringMacroFifoWords);
    if (fifo_lengths.size() == 3) CHECK(fifo_lengths[0] == (254 - 1) * 4 + 4 && fifo_lengths[2] == (600 - 2 * 254 - 1) * 4 + 4);
  }
  // Refusals, each leaving the stream as it was.
  {
    const NvMemFifoChip chip = chip_of(0x164);
    uint32_t buffer[256];
    NvMemFifoPushWriter push(chip, ArrayView<uint32_t>(buffer));
    NvTuringIndirectDraw ok;
    ok.buffer = 0x1000;
    ok.stride = 16;
    ok.max_draws = 2;
    NvTuringIndirectDraw d = ok;
    d.stride = 18;
    CHECK(!nv_turing_draw_indirect(push, 0xc597, d));
    d = ok;
    d.stride = 12;
    CHECK(!nv_turing_draw_indirect(push, 0xc597, d));
    d = ok;
    d.indexed = true;   // 16 < 20
    CHECK(!nv_turing_draw_indirect(push, 0xc597, d));
    d = ok;
    d.buffer = 0x1002;
    CHECK(!nv_turing_draw_indirect(push, 0xc597, d));
    d = ok;
    d.buffer = (uint64_t{1} << 40) - 16;   // the second record would run past 2^40
    CHECK(!nv_turing_draw_indirect(push, 0xc597, d));
    d = ok;
    d.count_address = 0x1001;
    CHECK(!nv_turing_draw_indirect(push, 0xc597, d));
    d = ok;
    d.count_address = uint64_t{1} << 40;
    CHECK(!nv_turing_draw_indirect(push, 0xc597, d));
    d = ok;
    d.topology = 15;
    CHECK(!nv_turing_draw_indirect(push, 0xc597, d));
    CHECK(!nv_turing_draw_indirect(push, 0xce97, ok));   // Blackwell: FIFO size not published
    CHECK(!nv_turing_draw_indirect(push, 0xcd97, ok));
    CHECK(!nv_turing_draw_indirect(push, 0xc5c0, ok));
    CHECK(push.size() == 0 && !push.failed());
    d = ok;
    d.max_draws = 0;
    CHECK(nv_turing_draw_indirect(push, 0xc597, d) && push.size() == 0);   // nothing to draw
    uint32_t tiny[8];
    NvMemFifoPushWriter short_push(chip, ArrayView<uint32_t>(tiny));
    CHECK(!nv_turing_draw_indirect(short_push, 0xc597, ok));
    CHECK(short_push.size() == 0 && !short_push.failed());
  }
  // The data has not arrived: EXTENDED reports it and the macro stops.
  {
    Rig rig(0x164, 0xc597);
    rig.engine.fifo_delivers = false;
    NvTuringIndirectDraw d;
    d.buffer = 0x1000;
    d.stride = 16;
    d.max_draws = 1;
    rig.engine.memory[0x1000] = 3;
    NvMemFifoPushWriter push(rig.chip, ArrayView<uint32_t>(rig.buffer.data(), rig.buffer.size()));
    CHECK(nv_turing_draw_indirect(push, 0xc597, d));
    CHECK(!rig.engine.execute(rig.chip, push.words()));
    CHECK(rig.engine.macro_results.back() == NvTuringMmeError::FifoNotReady);
    CHECK(rig.engine.methods(0, true).empty());
  }
}

void dispatch_indirect() {
  for (const ClassCase& k : kCases) {
    Rig rig(k.chipset, k.threed);
    const Optional<NvTuringQmdVersion> version = nv_turing_qmd_version(k.compute);
    CHECK(version.has_value());
    const NvTuringQmdGridOffsets grid = nv_turing_qmd_grid_offsets(version.value());
    const uint64_t qmd = 0x55'0000'2000ull, indirect = 0x66'0000'0100ull;
    rig.engine.memory[indirect] = 0x12345;
    rig.engine.memory[indirect + 4] = 0x1'0007;   // above 16 bits: cut to the field
    rig.engine.memory[indirect + 8] = 9;
    NvMemFifoPushWriter push(rig.chip, ArrayView<uint32_t>(rig.buffer.data(), rig.buffer.size()));
    CHECK(nv_turing_dispatch_indirect(push, k.threed, k.compute, qmd, indirect));
    CHECK(rig.engine.execute(rig.chip, push.words()));
    CHECK(rig.engine.memory[qmd + grid.width] == 0x12345);
    CHECK(rig.engine.memory[qmd + grid.height] == 7);
    CHECK(rig.engine.memory[qmd + grid.depth] == 9);
    CHECK(rig.engine.releases.size() == 3);
    CHECK(rig.engine.bad_reads.empty());
    // The order around the macro on the 3D subchannel: SET_RENDER_ENABLE_OVERRIDE 0x1944 ALWAYS_RENDER (1) first, USE_RENDER_ENABLE
    // (0) and WAIT_FOR_IDLE 0x0110 after it; then INVALIDATE_SKED_CACHES 0x0298 and SEND_PCAS_A 0x02b4 = qmd >> 8 on subchannel 1.
    const std::vector<MethodWrite> m3d = rig.engine.methods(0);
    CHECK(!m3d.empty() && m3d.front() == (MethodWrite{0, 0x1944, 1, false}));
    CHECK(m3d.size() >= 2 && m3d[m3d.size() - 2] == (MethodWrite{0, 0x1944, 0, false}));
    CHECK(m3d.back() == (MethodWrite{0, 0x0110, 0, false}));
    const std::vector<MethodWrite> mc = rig.engine.methods(1);
    CHECK(mc.size() == 3);
    if (mc.size() == 3) {
      CHECK(mc[0] == (MethodWrite{1, 0x0298, 0, false}));
      CHECK(mc[1] == (MethodWrite{1, 0x02b4, static_cast<uint32_t>(qmd >> 8), false}));
    }
    // The releases: one word (STRUCTURE_SIZE bit 28), after all preceding writes (bit 4), pipeline location ALL.
    const uint32_t d = rig.engine.shadow(0, 0x1b0c);
    CHECK((d & 3) == 0 && ((d >> 28) & 1) == 1 && ((d >> 4) & 1) == 1);
  }
  // Refusals.
  {
    const NvMemFifoChip chip = chip_of(0x164);
    uint32_t buffer[64];
    NvMemFifoPushWriter push(chip, ArrayView<uint32_t>(buffer));
    CHECK(!nv_turing_dispatch_indirect(push, 0xc597, 0xc5c0, 0x1080, 0x2000));             // QMD not 256-byte aligned
    CHECK(!nv_turing_dispatch_indirect(push, 0xc597, 0xc5c0, uint64_t{1} << 40, 0x2000));  // QMD above 2^40
    CHECK(!nv_turing_dispatch_indirect(push, 0xc597, 0xc5c0, 0x1000, 0x2002));             // indirect misaligned
    CHECK(!nv_turing_dispatch_indirect(push, 0xc597, 0xc5c0, 0x1000, uint64_t{1} << 40));
    CHECK(!nv_turing_dispatch_indirect(push, 0xc597, 0xc597, 0x1000, 0x2000));             // not a compute class
    CHECK(!nv_turing_dispatch_indirect(push, 0xce97, 0xcec0, 0x1000, 0x2000));             // Blackwell
    CHECK(!nv_turing_dispatch_indirect(push, 0xc5c0, 0xc5c0, 0x1000, 0x2000));
    CHECK(push.size() == 0 && !push.failed());
    uint32_t tiny[10];
    NvMemFifoPushWriter short_push(chip, ArrayView<uint32_t>(tiny));
    CHECK(!nv_turing_dispatch_indirect(short_push, 0xc597, 0xc5c0, 0x1000, 0x2000));
    CHECK(short_push.size() == 0 && !short_push.failed());
  }
}

}  // namespace

int main() {
  library_checks();
  upload();
  set_priv_reg();
  draw_indirect();
  dispatch_indirect();
  return nvturingtest::report("NvTuringMacrosTest");
}
