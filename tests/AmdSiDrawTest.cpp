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

// Host test of the draw state, stream-out, query, compression and descriptor encoders of the Southern Islands / Sea Islands unit
// (AmdSiDraw, AmdSiQuery, AmdSiDescriptors; docs/Hardware/AMD/SouthernSeaIslands.md 11.1-11.10 and section 16).
//
// The streams are run through a command-processor model written here from 10.1 and 11.1 (packet headers, the four register-setting
// packets and their range bases, GRBM_GFX_INDEX selecting the shader engine that context writes reach): it keeps the register file per
// shader engine and the list of the other packets, so the checks compare register values and packet bodies with numbers taken from the
// document, not with the unit's constants. Failure paths: every refusal leaves the buffer untouched; every function is run with every
// buffer size up to the one it needs and writes all or nothing; 20000 random draws either decode into whole packets or write nothing.
#include <stdio.h>
#include <string.h>
#include <map>
#include <random>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiDescriptors.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiDraw.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiQuery.hpp"

using namespace hardware::amd_si;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

// --- the command-processor model (10.1, 11.1) ---
struct Packet {
  uint32_t opcode;
  bool predicate;
  std::vector<uint32_t> body;
};

struct Model {
  bool gfx7 = false;
  // Register file: per shader engine for context registers written while one engine is selected (GRBM_GFX_INDEX), else broadcast.
  std::map<uint32_t, uint32_t> regs;
  std::map<uint32_t, uint32_t> se_regs[4];
  std::vector<uint32_t> reg_order;     // offsets in write order
  std::vector<Packet> other;           // every packet that is not a register write
  uint32_t selected_se = 0xFFFFFFFF;   // broadcast
  bool ok = true;

  uint32_t reg(uint32_t offset) const {
    auto it = regs.find(offset);
    return it == regs.end() ? 0xDEADBEEF : it->second;
  }
  bool has(uint32_t offset) const { return regs.count(offset) != 0; }

  void set(uint32_t offset, uint32_t value) {
    const uint32_t grbm = gfx7 ? 0x30800 : 0x802C;
    reg_order.push_back(offset);
    if (offset == grbm) {
      selected_se = (value >> 31) ? 0xFFFFFFFF : (value >> 16) & 0xFF;
      regs[offset] = value;
      return;
    }
    if (selected_se != 0xFFFFFFFF && offset >= 0x28000 && offset < 0x30000) {
      if (selected_se < 4) se_regs[selected_se][offset] = value;
      else ok = false;
      return;
    }
    regs[offset] = value;
  }

  void run(const uint32_t* words, size_t count) {
    size_t i = 0;
    while (i < count) {
      const uint32_t h = words[i];
      if (h == 0x80000000u) {   // type 2 filler
        ++i;
        continue;
      }
      if ((h >> 30) != 3) {
        ok = false;
        return;
      }
      const uint32_t n = ((h >> 16) & 0x3FFF) + 1;
      const uint32_t op = (h >> 8) & 0xFF;
      if (i + 1 + n > count) {
        ok = false;
        return;
      }
      const uint32_t* body = words + i + 1;
      uint32_t base = 0;
      if (op == 0x68) base = 0x8000;
      else if (op == 0x76) base = 0xB000;
      else if (op == 0x69) base = 0x28000;
      else if (op == 0x79 && gfx7) base = 0x30000;
      if (base != 0) {
        for (uint32_t k = 1; k < n; ++k) set(base + body[0] * 4 + (k - 1) * 4, body[k]);
      } else {
        other.push_back({op, (h & 1) != 0, std::vector<uint32_t>(body, body + n)});
      }
      i += 1 + n;
    }
  }
};

struct Stream {
  std::vector<uint32_t> words;
  AmdSiPm4Writer writer;
  Stream(Generation generation, size_t size = 1024) : words(size, 0x5A5A5A5Au), writer(generation, ArrayView<uint32_t>(words.data(), words.size())) {}
  Model model() const {
    Model m;
    m.gfx7 = writer.generation() == Generation::Gfx7;
    m.run(words.data(), writer.position());
    return m;
  }
};

Generation gen_of(Chip chip) { return chip_info(chip).generation; }

const Chip kAllChips[] = {Chip::Tahiti, Chip::Pitcairn, Chip::CapeVerde, Chip::Oland, Chip::Hainan,
                          Chip::Bonaire, Chip::Hawaii, Chip::Kaveri, Chip::Kabini, Chip::Mullins};

// --- 11.2 ---

void test_stage_programs() {
  const uint32_t lo[6] = {0xB020, 0xB120, 0xB220, 0xB320, 0xB420, 0xB520};   // 11.2 table: PS VS GS ES HS LS
  for (const Generation g : {Generation::Gfx6, Generation::Gfx7}) {
    for (uint32_t s = 0; s < 6; ++s) {
      Stream st(g);
      StageProgram p;
      p.code_address = (g == Generation::Gfx7 ? 0xAB12'3456'7800ull : 0x12'3456'7800ull);
      p.rsrc1 = 0x002C0041;
      p.rsrc2 = 3u << 1;   // USER_SGPR 3
      p.user_data_count = 3;
      p.user_data[0] = 0x111;
      p.user_data[1] = 0x222;
      p.user_data[2] = 0x333;
      if (g == Generation::Gfx7) {
        p.write_rsrc3 = true;
        p.rsrc3 = 0x3FFFFF;
      }
      CHECK(stage_program_register(static_cast<ShaderStage>(s)) == lo[s]);
      CHECK(write_stage_program(st.writer, static_cast<ShaderStage>(s), p) == DrawStatus::Ok);
      const Model m = st.model();
      CHECK(m.ok);
      CHECK_EQ(m.reg(lo[s]), p.code_address >> 8 & 0xFFFFFFFF);
      CHECK_EQ(m.reg(lo[s] + 4), p.code_address >> 40);
      CHECK_EQ(m.reg(lo[s] + 8), 0x002C0041);
      CHECK_EQ(m.reg(lo[s] + 0xC), 6);
      CHECK_EQ(m.reg(lo[s] + 0x10), 0x111);
      CHECK_EQ(m.reg(lo[s] + 0x18), 0x333);
      CHECK(!m.has(lo[s] + 0x1C));
      if (g == Generation::Gfx7) CHECK_EQ(m.reg(lo[s] - 4), 0x3FFFFF);
      else CHECK(!m.has(lo[s] - 4));
      // One SET_SH_REG run for LO..user data (header, index, 4 + 3 values), then RSRC3.
      CHECK_EQ(st.writer.position(), 9 + (g == Generation::Gfx7 ? 3 : 0));
      CHECK_EQ(st.words[0], 0xC0077600u);   // index word + 7 values
      CHECK_EQ(st.words[1], (lo[s] - 0xB000) / 4);
    }
    // Refusals leave the buffer untouched.
    StageProgram bad;
    bad.code_address = 0x1080;   // not 256-aligned
    Stream st(g);
    CHECK(write_stage_program(st.writer, ShaderStage::Ps, bad) == DrawStatus::BadProgram);
    bad.code_address = g == Generation::Gfx7 ? (1ull << 48) : (1ull << 40);
    CHECK(write_stage_program(st.writer, ShaderStage::Ps, bad) == DrawStatus::BadProgram);
    bad.code_address = 0x1000;
    bad.rsrc2 = 4u << 1;
    bad.user_data_count = 3;   // fewer than USER_SGPR
    CHECK(write_stage_program(st.writer, ShaderStage::Vs, bad) == DrawStatus::BadProgram);
    bad.rsrc2 = 0;
    bad.user_data_count = 17;
    CHECK(write_stage_program(st.writer, ShaderStage::Vs, bad) == DrawStatus::BadProgram);
    bad.user_data_count = 16;
    bad.write_rsrc3 = true;
    if (g == Generation::Gfx6) CHECK(write_stage_program(st.writer, ShaderStage::Vs, bad) == DrawStatus::WrongGeneration);
    CHECK(write_stage_program(st.writer, static_cast<ShaderStage>(6), bad) == DrawStatus::BadArgument);
    CHECK_EQ(st.writer.position(), 0);
  }
  uint32_t v = 0;
  CHECK(default_rsrc3(ShaderStage::Ps, &v) && v == 0x003FFFFF);   // CU_EN 15:0 all ones, WAVE_LIMIT 21:16 = 0x3F
  CHECK(default_rsrc3(ShaderStage::Ls, &v) && v == 0x003FFFFF);
  CHECK(default_rsrc3(ShaderStage::Es, &v) && v == 0x003FFFFF);
  CHECK(default_rsrc3(ShaderStage::Hs, &v) && v == 0x3F);         // HS: WAVE_LIMIT 5:0
  CHECK(!default_rsrc3(ShaderStage::Vs, &v));
  CHECK(!default_rsrc3(ShaderStage::Gs, &v));
}

void test_stage_setup_and_rings() {
  for (const Generation g : {Generation::Gfx6, Generation::Gfx7}) {
    Stream st(g);
    StageSetup setup{0x000000AE, 0x3, 0x5};   // LS 2, HS 1, ES 1, GS 1, VS 2
    CHECK(write_stage_setup(st.writer, setup) == DrawStatus::Ok);
    Model m = st.model();
    CHECK_EQ(m.reg(0x28B54), 0xAE);
    CHECK_EQ(m.reg(0x28A40), 0x3);
    CHECK_EQ(m.reg(0x28B6C), 0x5);
    Stream bad(g);
    for (const uint32_t v : {0x3u, 0x18u, 0xC0u, 0x200u}) CHECK(write_stage_setup(bad.writer, StageSetup{v, 0, 0}) == DrawStatus::BadArgument);
    CHECK_EQ(bad.writer.position(), 0);

    Stream rs(g);
    GsRings rings;
    rings.esgs_bytes = 0x40000;
    rings.gsvs_bytes = 0x80000;
    rings.esgs_itemsize = 12;
    rings.gsvs_itemsize = 16;
    rings.gs_vert_itemsize[0] = 4;
    rings.gs_vert_itemsize[3] = 7;
    CHECK(write_gs_rings(rs.writer, rings) == DrawStatus::Ok);
    m = rs.model();
    CHECK(m.ok);
    CHECK(m.other.size() == 2);
    CHECK(m.other[0].opcode == 0x46 && m.other[0].body[0] == (15u | 4u << 8));   // VS_PARTIAL_FLUSH, index 4
    CHECK(m.other[1].opcode == 0x46 && m.other[1].body[0] == 36u);               // VGT_FLUSH, index 0
    const uint32_t size_reg = g == Generation::Gfx6 ? 0x88C8 : 0x30900;
    CHECK_EQ(m.reg(size_reg), 0x400);
    CHECK_EQ(m.reg(size_reg + 4), 0x800);
    CHECK_EQ(m.reg(0x28AAC), 12);
    CHECK_EQ(m.reg(0x28AB0), 16);
    CHECK_EQ(m.reg(0x28B5C), 4);
    CHECK_EQ(m.reg(0x28B68), 7);
    GsRings b = rings;
    b.esgs_bytes = 0x40001;
    CHECK(write_gs_rings(bad.writer, b) == DrawStatus::BadArgument);
    b = rings;
    b.gs_vert_itemsize[2] = 0x8000;
    CHECK(write_gs_rings(bad.writer, b) == DrawStatus::BadArgument);

    Stream ts(g);
    TessRings t;
    t.tf_ring_address = 0x1234500;
    t.tf_ring_size = 0x2000;
    t.offchip_buffering = 0x7F;
    t.offchip_granularity = 1;
    CHECK(write_tess_rings(ts.writer, t) == DrawStatus::Ok);
    m = ts.model();
    const uint32_t ring = g == Generation::Gfx6 ? 0x8988 : 0x30938;
    const uint32_t param = g == Generation::Gfx6 ? 0x89B0 : 0x3093C;
    const uint32_t base = g == Generation::Gfx6 ? 0x89B8 : 0x30940;
    CHECK_EQ(m.reg(ring), 0x2000);
    CHECK_EQ(m.reg(param), 0x7F | 1u << 9);
    CHECK_EQ(m.reg(base), 0x12345);
    CHECK(m.other.size() == 2);
    t.offchip_buffering = 0x80;   // 7 bits on GFX6, 9 on GFX7
    Stream t2(g);
    CHECK(write_tess_rings(t2.writer, t) == (g == Generation::Gfx6 ? DrawStatus::BadArgument : DrawStatus::Ok));
    t.offchip_buffering = 0x200;
    CHECK(write_tess_rings(bad.writer, t) == DrawStatus::BadArgument);
    t.offchip_buffering = 1;
    t.tf_ring_address = 0x1234580;
    CHECK(write_tess_rings(bad.writer, t) == DrawStatus::BadArgument);
    t.tf_ring_address = 0x100;
    t.offchip_granularity = 4;
    CHECK(write_tess_rings(bad.writer, t) == DrawStatus::BadArgument);
    CHECK_EQ(bad.writer.position(), 0);
  }
  CHECK(default_offchip_granularity(Chip::Hawaii) == 1);   // 4096 words
  CHECK(default_offchip_granularity(Chip::Tahiti) == 0);   // 8192 words
  CHECK(default_offchip_granularity(Chip::Bonaire) == 0);
}

// --- 11.3 ---

void test_raster_config() {
  // All backends present: one broadcast write; GFX7 adds PA_SC_RASTER_CONFIG_1 (11.3 table).
  {
    Stream st(Generation::Gfx7);
    RbConfig rbs;
    for (uint32_t se = 0; se < 4; ++se) rbs.raster_config[se] = 0x3A00161A;
    CHECK(write_raster_config(st.writer, Chip::Hawaii, rbs) == DrawStatus::Ok);
    const Model m = st.model();
    CHECK_EQ(m.reg(0x28350), 0x3A00161A);
    CHECK_EQ(m.reg(0x28354), 0x0000002E);
    CHECK(!m.has(0x30800));
  }
  // Harvested Tahiti: engine 1 differs, so each engine is selected and written, then the broadcast comes back.
  {
    Stream st(Generation::Gfx6);
    RbConfig rbs;
    rbs.raster_config[0] = 0x2A00126A;
    rbs.raster_config[1] = 0x2A00120A;
    CHECK(write_raster_config(st.writer, Chip::Tahiti, rbs) == DrawStatus::Ok);
    const Model m = st.model();
    CHECK(m.ok);
    CHECK_EQ(m.se_regs[0].at(0x28350), 0x2A00126A);
    CHECK_EQ(m.se_regs[1].at(0x28350), 0x2A00120A);
    CHECK(!m.has(0x28350));
    CHECK_EQ(m.reg(0x802C), 0xE0000000u);   // SE, SH and instance broadcast again
    CHECK(!m.has(0x28354));
  }
  {
    Stream st(Generation::Gfx7);
    RbConfig rbs;
    rbs.raster_config[0] = 0x16000012;
    rbs.raster_config[1] = 0x16000002;
    CHECK(write_raster_config(st.writer, Chip::Bonaire, rbs) == DrawStatus::Ok);
    const Model m = st.model();
    CHECK_EQ(m.se_regs[1].at(0x28350), 0x16000002);
    CHECK_EQ(m.reg(0x30800), 0xE0000000u);
    CHECK_EQ(m.reg(0x28354), 0);
  }
}

// --- 11.4 ---

void test_draws() {
  for (const Chip chip : kAllChips) {
    const Generation g = gen_of(chip);
    Stream st(g);
    CHECK(write_primitive_type(st.writer, 4) == DrawStatus::Ok);
    CHECK(write_index_type(st.writer, IndexSize::U32, 2) == DrawStatus::Ok);
    CHECK(write_num_instances(st.writer, 3) == DrawStatus::Ok);
    CHECK(write_primitive_restart(st.writer, true, 0xFFFF) == DrawStatus::Ok);
    IndexedDraw d;
    d.index_buffer = 0x10'0000'1000ull;
    d.index_size = IndexSize::U32;
    d.max_indices = 600;
    d.count = 600;
    DrawOptions options;
    options.major_mode = 1;
    options.predicate = true;
    CHECK(write_draw_indexed(st.writer, chip, d, options) == DrawStatus::Ok);
    CHECK(write_draw_auto(st.writer, chip, 36, false) == DrawStatus::Ok);
    const Model m = st.model();
    CHECK(m.ok);
    CHECK_EQ(m.reg(g == Generation::Gfx6 ? 0x8958 : 0x30908), 4);
    CHECK_EQ(m.reg(0x28A94), 1);
    CHECK_EQ(m.reg(0x2840C), 0xFFFF);
    CHECK(m.other.size() == 4);
    CHECK(m.other[0].opcode == 0x2A && m.other[0].body.size() == 1 && m.other[0].body[0] == (1u | 2u << 2));
    CHECK(m.other[1].opcode == 0x2F && m.other[1].body[0] == 3);
    const std::vector<uint32_t> draw2 = {600, 0x1000, 0x10, 600, 0u | 1u << 2};
    CHECK(m.other[2].opcode == 0x27 && m.other[2].body == draw2 && m.other[2].predicate);
    const std::vector<uint32_t> automatic = {36, 2};
    CHECK(m.other[3].opcode == 0x2D && m.other[3].body == automatic && !m.other[3].predicate);
  }
  // Section 16: index buffer at 0 only on GFX7; alignment to the index size; count bounds.
  {
    Stream st(Generation::Gfx6);
    IndexedDraw d;
    d.index_buffer = 0;
    d.max_indices = 3;
    d.count = 3;
    CHECK(write_draw_indexed(st.writer, Chip::Tahiti, d) == DrawStatus::BadAddress);
    d.index_buffer = 0x1001;
    CHECK(write_draw_indexed(st.writer, Chip::Tahiti, d) == DrawStatus::BadAddress);
    d.index_buffer = 0x1002;
    d.index_size = IndexSize::U32;
    CHECK(write_draw_indexed(st.writer, Chip::Tahiti, d) == DrawStatus::BadAddress);
    d.index_buffer = 1ull << 40;
    CHECK(write_draw_indexed(st.writer, Chip::Tahiti, d) == DrawStatus::BadAddress);
    d.index_buffer = 0x1000;
    d.count = 4;
    CHECK(write_draw_indexed(st.writer, Chip::Tahiti, d) == DrawStatus::BadArgument);
    d.count = 0;
    CHECK(write_draw_indexed(st.writer, Chip::Tahiti, d) == DrawStatus::BadArgument);
    CHECK(write_draw_auto(st.writer, Chip::Tahiti, 0, false) == DrawStatus::BadArgument);
    for (const uint32_t prim : {0u, 7u, 8u, 14u, 15u, 22u, 28u, 64u}) CHECK(write_primitive_type(st.writer, prim) == DrawStatus::BadArgument);
    CHECK(write_index_type(st.writer, IndexSize::U16, 4) == DrawStatus::BadArgument);
    CHECK(write_num_instances(st.writer, 0) == DrawStatus::BadArgument);
    CHECK_EQ(st.writer.position(), 0);
    Stream s7(Generation::Gfx7);
    d.index_buffer = 0;
    d.count = 3;
    CHECK(write_draw_indexed(s7.writer, Chip::Bonaire, d) == DrawStatus::Ok);
  }
  // Indirect draws: SET_BASE (index 1), INDEX_BASE, INDEX_BUFFER_SIZE, DRAW_INDEX_INDIRECT with registers relative to 0xB000 >> 2.
  for (const Chip chip : {Chip::Pitcairn, Chip::Kaveri}) {
    Stream st(gen_of(chip));
    IndirectDraw d;
    d.arguments = 0x2'0000'0040ull;
    d.offset = 0x20;
    d.base_vertex_register = 0xB130 + 4 * 2;   // VS user data 2
    d.start_instance_register = 0xB130 + 4 * 3;
    d.indexed = true;
    d.index_buffer = 0x3000;
    d.index_size = IndexSize::U16;
    d.index_count = 99;
    CHECK(write_draw_indirect(st.writer, chip, d) == DrawStatus::Ok);
    d.indexed = false;
    CHECK(write_draw_indirect_multi(st.writer, chip, d, 3, 16) == DrawStatus::Ok);
    const Model m = st.model();
    CHECK(m.ok);
    CHECK(m.other.size() == 4 + 1 + 3);
    const std::vector<uint32_t> base = {1, 0x40, 2};
    CHECK(m.other[0].opcode == 0x11 && m.other[0].body == base);
    CHECK(m.other[1].opcode == 0x26 && m.other[1].body == (std::vector<uint32_t>{0x3000, 0}));
    CHECK(m.other[2].opcode == 0x13 && m.other[2].body == (std::vector<uint32_t>{99}));
    CHECK(m.other[3].opcode == 0x25 && m.other[3].body == (std::vector<uint32_t>{0x20, 0x4E, 0x4F, 0}));
    CHECK(m.other[4].opcode == 0x11 && m.other[4].body == base);
    for (uint32_t i = 0; i < 3; ++i) {
      CHECK(m.other[5 + i].opcode == 0x24 && m.other[5 + i].body == (std::vector<uint32_t>{0x20 + 16 * i, 0x4E, 0x4F, 2}));
    }
    Stream bad(gen_of(chip));
    IndirectDraw b = d;
    b.base_vertex_register = 0xC000;
    CHECK(write_draw_indirect(bad.writer, chip, b) == DrawStatus::BadArgument);
    b = d;
    b.start_instance_register = 0xB132;
    CHECK(write_draw_indirect(bad.writer, chip, b) == DrawStatus::BadArgument);
    b = d;
    b.offset = 2;
    CHECK(write_draw_indirect(bad.writer, chip, b) == DrawStatus::BadAddress);
    b = d;
    b.indexed = true;
    b.index_count = 0;
    CHECK(write_draw_indirect(bad.writer, chip, b) == DrawStatus::BadArgument);
    CHECK(write_draw_indirect_multi(bad.writer, chip, d, 0, 16) == DrawStatus::BadArgument);
    CHECK(write_draw_indirect_multi(bad.writer, chip, d, 2, 6) == DrawStatus::BadArgument);
    b = d;
    b.offset = 0xFFFFFFF0u;
    CHECK(write_draw_indirect_multi(bad.writer, chip, b, 2, 16) == DrawStatus::BadAddress);
    CHECK_EQ(bad.writer.position(), 0);
  }
  // Section 16: Hawaii needs VGT_STREAMOUT_SYNC after every draw while stream-out is on; the other chips do not.
  for (const Chip chip : {Chip::Hawaii, Chip::Bonaire}) {
    Stream st(Generation::Gfx7);
    DrawOptions o;
    o.streamout_enabled = true;
    CHECK(write_draw_auto(st.writer, chip, 3, false, o) == DrawStatus::Ok);
    IndirectDraw d;
    d.arguments = 0x1000;
    d.base_vertex_register = 0xB130;
    d.start_instance_register = 0xB134;
    CHECK(write_draw_indirect_multi(st.writer, chip, d, 2, 16, o) == DrawStatus::Ok);
    const Model m = st.model();
    uint32_t syncs = 0;
    for (const Packet& p : m.other) syncs += p.opcode == 0x46 && p.body[0] == 8;
    CHECK_EQ(syncs, chip == Chip::Hawaii ? 3 : 0);
    if (chip == Chip::Hawaii) CHECK(m.other[1].opcode == 0x46 && m.other[4].opcode == 0x46);
  }
}

void test_ia_multi_vgt_param() {
  IaMultiVgtParam p;
  p.primgroup_size_field = 63;
  p.switch_on_eop = true;
  uint32_t v = 0;
  CHECK(ia_multi_vgt_param(Chip::Tahiti, p, &v) == DrawStatus::Ok);
  CHECK_EQ(v, 63u | 1u << 17);
  // Section 16: GFX6 with one SE and primitive ID with instancing: SWITCH_ON_EOI (19) and PARTIAL_VS_WAVE_ON (16).
  p.primitive_id_with_instancing = true;
  CHECK(ia_multi_vgt_param(Chip::Tahiti, p, &v) == DrawStatus::Ok && v == (63u | 1u << 17));   // two SEs
  for (const Chip one_se : {Chip::CapeVerde, Chip::Oland, Chip::Hainan}) {
    CHECK(ia_multi_vgt_param(one_se, p, &v) == DrawStatus::Ok);
    CHECK_EQ(v, 63u | 1u << 16 | 1u << 17 | 1u << 19);
  }
  CHECK(ia_multi_vgt_param(Chip::Kabini, p, &v) == DrawStatus::Ok && v == (63u | 1u << 17));   // GFX7: no quirk
  p.wd_switch_on_eop = true;
  CHECK(ia_multi_vgt_param(Chip::Bonaire, p, &v) == DrawStatus::WrongGeneration);
  CHECK(ia_multi_vgt_param(Chip::Hawaii, p, &v) == DrawStatus::Ok && v == (63u | 1u << 17 | 1u << 20));
  p.primgroup_size_field = 0x10000;
  CHECK(ia_multi_vgt_param(Chip::Hawaii, p, &v) == DrawStatus::BadArgument);
  Stream st(Generation::Gfx6);
  p = IaMultiVgtParam{};
  p.primgroup_size_field = 127;
  CHECK(write_ia_multi_vgt_param(st.writer, Chip::Pitcairn, p) == DrawStatus::Ok);
  CHECK_EQ(st.model().reg(0x28AA8), 127);
}

// --- 11.7 ---

void test_color_targets() {
  for (const Generation g : {Generation::Gfx6, Generation::Gfx7}) {
    Stream st(g);
    ColorInfo ci;
    ci.format = 10;        // COLOR_8_8_8_8
    ci.number_type = 6;    // SRGB
    ci.comp_swap = 1;
    ci.fast_clear = true;
    uint32_t info = 0, attrib = 0;
    CHECK(color_info(ci, &info) == DrawStatus::Ok);
    CHECK_EQ(info, 10u << 2 | 6u << 8 | 1u << 11 | 1u << 13);
    CHECK(color_attrib(14, 11, 2, 1, true, &attrib) == DrawStatus::Ok);
    CHECK_EQ(attrib, 14u | 11u << 5 | 2u << 12 | 1u << 15 | 1u << 17);
    ColorTarget t;
    t.base = 0x8'0000'0000ull;
    t.pitch = 1920;
    t.height = 1088;
    t.slice_start = 1;
    t.slice_max = 5;
    t.info = info;
    t.attrib = attrib;
    t.cmask = 0x9'0000'0100ull;
    t.cmask_slice = 7;
    t.clear_word[0] = 0x11223344;
    t.clear_word[1] = 0x55667788;
    CHECK(write_color_target(st.writer, 3, t) == DrawStatus::Ok);
    const Model m = st.model();
    const uint32_t b = 0x28C60 + 3 * 0x3C;
    CHECK_EQ(m.reg(b), 0x08000000);
    CHECK_EQ(m.reg(b + 4), 239u | 239u << 20);           // pitch / 8 - 1, FMASK the same
    CHECK_EQ(m.reg(b + 8), 1920u * 1088 / 64 - 1);
    CHECK_EQ(m.reg(b + 0xC), 1u | 5u << 13);
    CHECK_EQ(m.reg(b + 0x10), info);
    CHECK_EQ(m.reg(b + 0x14), attrib);
    CHECK(!m.has(b + 0x18));
    CHECK_EQ(m.reg(b + 0x1C), 0x09000001);
    CHECK_EQ(m.reg(b + 0x20), 7);
    CHECK_EQ(m.reg(b + 0x24), 0x08000000);   // no FMASK: the colour base
    CHECK_EQ(m.reg(b + 0x28), 1920u * 1088 / 64 - 1);
    CHECK_EQ(m.reg(b + 0x2C), 0x11223344);
    CHECK_EQ(m.reg(b + 0x30), 0x55667788);
    CHECK(write_target_masks(st.writer, 0xF00F, 0xF00F) == DrawStatus::Ok);
    CHECK_EQ(st.model().reg(0x28238), 0xF00F);
    CHECK_EQ(st.model().reg(0x2823C), 0xF00F);

    Stream bad(g);
    ColorTarget c = t;
    CHECK(write_color_target(bad.writer, 8, c) == DrawStatus::BadArgument);
    c.base += 0x80;
    CHECK(write_color_target(bad.writer, 0, c) == DrawStatus::BadAddress);
    c = t;
    c.pitch = 1924;
    CHECK(write_color_target(bad.writer, 0, c) == DrawStatus::BadArgument);
    c = t;
    c.pitch = 16392;   // TILE_MAX above 11 bits
    CHECK(write_color_target(bad.writer, 0, c) == DrawStatus::BadArgument);
    c = t;
    c.slice_start = 6;
    CHECK(write_color_target(bad.writer, 0, c) == DrawStatus::BadArgument);
    c = t;
    c.pitch = 8;
    c.height = 4;   // 8 x 4 is not a multiple of 64
    CHECK(write_color_target(bad.writer, 0, c) == DrawStatus::BadArgument);
    CHECK_EQ(bad.writer.position(), 0);
    for (const uint32_t f : {0u, 13u, 15u, 23u}) {
      ci.format = f;
      CHECK(color_info(ci, &info) == DrawStatus::BadArgument);
    }
    CHECK(color_attrib(32, 0, 0, 0, false, &attrib) == DrawStatus::BadArgument);
    CHECK(color_attrib(0, 0, 1, 2, false, &attrib) == DrawStatus::BadArgument);
  }
}

void test_depth_targets() {
  for (const Generation g : {Generation::Gfx6, Generation::Gfx7}) {
    // Depth with stencil and HTILE, 4 samples.
    Stream st(g);
    DepthTarget d;
    d.z_base = 0x1'0000'0000ull;
    d.stencil_base = 0x1'0010'0000ull;
    d.pitch = 1024;
    d.height = 768;
    d.slice_max = 3;
    d.depth_info = g == Generation::Gfx7 ? 0x00121400 : 0;
    d.z_format = 3;   // Z_32_FLOAT
    d.stencil = true;
    d.log2_samples = 2;
    d.tile_mode_index = 2;
    d.stencil_tile_mode_index = 3;
    d.tile_split = 4;
    d.stencil_tile_split = 1;
    d.htile = 0x1'0020'0000ull;
    CHECK(write_depth_target(st.writer, d) == DrawStatus::Ok);
    Model m = st.model();
    CHECK_EQ(m.reg(0x2803C), d.depth_info);
    // Z_INFO: format 3, samples 2 << 2, tile split 4 << 13, tile index 2 << 20, ALLOW_EXPCLEAR 27, TILE_SURFACE_ENABLE 29, ZRANGE 31.
    CHECK_EQ(m.reg(0x28040), 3u | 2u << 2 | 4u << 13 | 2u << 20 | 1u << 27 | 1u << 29 | 1u << 31);
    // STENCIL_INFO: format 1, split 1 << 13, index 3 << 20; multisampled: no ALLOW_EXPCLEAR.
    CHECK_EQ(m.reg(0x28044), 1u | 1u << 13 | 3u << 20);
    CHECK_EQ(m.reg(0x28048), 0x01000000);
    CHECK_EQ(m.reg(0x2804C), 0x01001000);
    CHECK_EQ(m.reg(0x28050), 0x01000000);
    CHECK_EQ(m.reg(0x28054), 0x01001000);
    CHECK_EQ(m.reg(0x28058), 127u | 95u << 11);
    CHECK_EQ(m.reg(0x2805C), 1024u * 768 / 64 - 1);
    CHECK_EQ(m.reg(0x28008), 3u << 13);
    CHECK_EQ(m.reg(0x28014), 0x01002000);
    CHECK_EQ(m.reg(0x28ABC), 2);          // FULL_CACHE
    CHECK_EQ(m.reg(0x28010), 1u << 8);    // DECOMPRESS_Z_ON_FLUSH with 4 samples
    // Single-sampled stencil with HTILE gets stencil ALLOW_EXPCLEAR; a zero last clear keeps ZRANGE_PRECISION 0.
    d.log2_samples = 0;
    d.last_clear_depth_zero = true;
    uint32_t z = 0, s = 0, o = 0;
    CHECK(depth_target_values(d, &z, &s, &o) == DrawStatus::Ok);
    CHECK_EQ(z, 3u | 4u << 13 | 2u << 20 | 1u << 27 | 1u << 29);
    CHECK_EQ(s, 1u | 1u << 13 | 3u << 20 | 1u << 27);
    CHECK_EQ(o, 0);
    // Depth only: TILE_STENCIL_DISABLE; without HTILE none of the 11.10 bits.
    d.stencil = false;
    CHECK(depth_target_values(d, &z, &s, &o) == DrawStatus::Ok);
    CHECK_EQ(s, 1u << 13 | 3u << 20 | 1u << 29);
    d.htile = 0;
    CHECK(depth_target_values(d, &z, &s, &o) == DrawStatus::Ok);
    CHECK_EQ(z, 3u | 4u << 13 | 2u << 20);
    CHECK_EQ(s, 1u << 13 | 3u << 20);
    Stream nh(g);
    CHECK(write_depth_target(nh.writer, d) == DrawStatus::Ok);
    m = nh.model();
    CHECK(!m.has(0x28014) && !m.has(0x28ABC));
    CHECK_EQ(m.reg(0x2804C), 0x01000000);   // depth only: stencil bases are the depth's
    Stream bad(g);
    DepthTarget b = d;
    b.z_format = 0;
    CHECK(write_depth_target(bad.writer, b) == DrawStatus::BadArgument);
    b = d;
    b.tile_mode_index = 8;
    CHECK(write_depth_target(bad.writer, b) == DrawStatus::BadArgument);
    b = d;
    b.pitch = 1028;
    CHECK(write_depth_target(bad.writer, b) == DrawStatus::BadArgument);
    b = d;
    b.htile = 0x1'0020'0010ull;
    CHECK(write_depth_target(bad.writer, b) == DrawStatus::BadAddress);
    b = d;
    b.tile_split = 7;
    CHECK(write_depth_target(bad.writer, b) == DrawStatus::BadArgument);
    CHECK_EQ(bad.writer.position(), 0);
  }
}

void test_context_defaults() {
  for (const Chip chip : kAllChips) {
    const Generation g = gen_of(chip);
    Stream st(g);
    RbConfig rbs;
    for (uint32_t se = 0; se < kMaxShaderEngines; ++se) rbs.raster_config[se] = 0x12;
    CHECK(write_context_defaults(st.writer, chip, rbs, 0x34'5678'9A00ull & (g == Generation::Gfx6 ? 0xFF'FFFF'FF00ull : ~0ull)) == DrawStatus::Ok);
    const Model m = st.model();
    CHECK(m.ok);
    CHECK_EQ(m.reg(0x28240), 0x80000000u);                    // generic scissor TL: window offset disabled
    CHECK_EQ(m.reg(0x28244), 16384u | 16384u << 16);
    CHECK_EQ(m.reg(0x28204), 0x80000000u);                    // window scissor TL
    CHECK_EQ(m.reg(0x28030), 0);                              // screen scissor TL
    CHECK_EQ(m.reg(0x28A18), 0x42800000u);                    // 64.0
    CHECK_EQ(m.reg(0x28A1C), 0);
    CHECK_EQ(m.reg(0x28A54), 128);
    CHECK_EQ(m.reg(0x28A58), 0x40);
    CHECK_EQ(m.reg(0x28A5C), 2);
    CHECK_EQ(m.reg(0x28400), 0xFFFFFFFFu);
    CHECK_EQ(m.reg(0x28404), 0);
    CHECK_EQ(m.reg(0x28408), 0);
    CHECK_EQ(m.reg(0x28AA0), 1);
    CHECK_EQ(m.reg(0x28C58), 14);
    CHECK_EQ(m.reg(0x28C5C), 16);
    for (const uint32_t zero : {0x28820u, 0x28AC0u, 0x28AC4u, 0x28AC8u, 0x28A8Cu, 0x28B98u, 0x28AB8u, 0x28A0Cu}) CHECK_EQ(m.reg(zero), 0);
    CHECK_EQ(m.reg(0x28350), 0x12);
    if (g == Generation::Gfx6) {
      CHECK_EQ(m.reg(0x28080), 0x3456789Au & 0xFFFFFFFF);
      CHECK(!m.has(0x28084));
      CHECK_EQ(m.reg(0x8A14), 1u | 3u << 1);   // CLIP_VTX_REORDER_ENA | NUM_CLIP_SEQ 3
      CHECK_EQ(m.reg(0x8A60), 0);
      CHECK_EQ(m.reg(0x8B10), 0);
    } else {
      CHECK_EQ(m.reg(0x28080), 0x3456789Au);
      CHECK_EQ(m.reg(0x28084), 0);             // (0x34_5678_9A00 >> 40) & 0xFF
      CHECK_EQ(m.reg(0x30A00), 0);
      CHECK_EQ(m.reg(0x30A04), 0);
      CHECK(!m.has(0x8A14));
      CHECK(m.has(0x28354));
    }
  }
  Stream st(Generation::Gfx7);
  RbConfig rbs;
  CHECK(write_context_defaults(st.writer, Chip::Hawaii, rbs, 0xAB'0000'0000ull) == DrawStatus::Ok);
  CHECK_EQ(st.model().reg(0x28084), 0);
  Stream s2(Generation::Gfx7);
  CHECK(write_context_defaults(s2.writer, Chip::Hawaii, rbs, 0xAB00'0000'0000ull) == DrawStatus::Ok);
  CHECK_EQ(s2.model().reg(0x28084), 0xAB);
  CHECK(write_context_defaults(s2.writer, Chip::Hawaii, rbs, 0x80) == DrawStatus::BadAddress);
  Stream s6(Generation::Gfx6);
  CHECK(write_context_defaults(s6.writer, Chip::Tahiti, rbs, 1ull << 40) == DrawStatus::BadAddress);
  CHECK_EQ(s6.writer.position(), 0);
}

// --- 11.8 ---

void test_streamout() {
  for (const Generation g : {Generation::Gfx6, Generation::Gfx7}) {
    const Chip chip = g == Generation::Gfx6 ? Chip::Tahiti : Chip::Hawaii;
    Stream st(g);
    CHECK(write_streamout_config(st.writer, true, 0x5, 1) == DrawStatus::Ok);
    StreamoutBuffer buffers[kStreamoutBuffers] = {};
    buffers[0] = {true, 0x40, 0x1000, 4, false, 0x7000};
    buffers[2] = {true, 0x0, 0x800, 8, true, 0x7010};
    CHECK(write_streamout_begin(st.writer, buffers) == DrawStatus::Ok);
    Model m = st.model();
    CHECK(m.ok);
    CHECK_EQ(m.reg(0x28B94), 0xFu | 1u << 4);   // four streams, RAST_STREAM 1
    CHECK_EQ(m.reg(0x28B98), 0x5555);
    const uint32_t cntl = g == Generation::Gfx6 ? 0x84FC : 0x300FC;
    CHECK_EQ(m.reg(cntl), 0);
    CHECK_EQ(m.reg(0x28AD0), (0x40 + 0x1000) / 4);
    CHECK_EQ(m.reg(0x28AD4), 4);
    CHECK_EQ(m.reg(0x28AF0), 0x800 / 4);
    CHECK_EQ(m.reg(0x28AF4), 8);
    CHECK(!m.has(0x28AE0));
    // The flush: SO_VGTSTREAMOUT_FLUSH (31), WAIT_REG_MEM on CP_STRMOUT_CNTL bit 0 == 1, interval 4; then the two updates.
    CHECK(m.other.size() == 4);
    CHECK(m.other[0].opcode == 0x46 && m.other[0].body[0] == 31);
    CHECK(m.other[1].opcode == 0x3C);
    CHECK_EQ(m.other[1].body[0] & 7, 3);
    CHECK_EQ(m.other[1].body[0] & 0x10, 0);
    CHECK_EQ(m.other[1].body[1], cntl >> 2);
    CHECK_EQ(m.other[1].body[3], 1);
    CHECK_EQ(m.other[1].body[4], 1);
    CHECK_EQ(m.other[1].body[5], 4);
    CHECK(m.other[2].opcode == 0x34 && m.other[2].body == (std::vector<uint32_t>{0u << 1 | 0u << 8, 0, 0, 0x10, 0}));
    CHECK(m.other[3].opcode == 0x34 && m.other[3].body == (std::vector<uint32_t>{2u << 1 | 1u << 7 | 2u << 8, 0, 0, 0x7010, 0}));

    Stream end(g);
    CHECK(write_streamout_end(end.writer, buffers) == DrawStatus::Ok);
    m = end.model();
    CHECK(m.other.size() == 4);
    CHECK(m.other[2].body == (std::vector<uint32_t>{1u | 3u << 1 | 1u << 7 | 0u << 8, 0x7000, 0, 0, 0}));
    CHECK(m.other[3].body == (std::vector<uint32_t>{1u | 3u << 1 | 1u << 7 | 2u << 8, 0x7010, 0, 0, 0}));
    CHECK_EQ(m.reg(0x28AD0), 0);
    CHECK_EQ(m.reg(0x28AF0), 0);

    Stream draw(g);
    DrawOptions o;
    o.streamout_enabled = true;
    CHECK(write_draw_streamout(draw.writer, chip, 32, 0x1'0000'7000ull, o) == DrawStatus::Ok);
    m = draw.model();
    CHECK_EQ(m.reg(0x28B30), 32);
    CHECK_EQ(m.reg(0x28B28), 0);
    CHECK(m.other[0].opcode == 0x40 && m.other[0].body == (std::vector<uint32_t>{1u | 1u << 20, 0x7000, 1, 0x28B2C >> 2, 0}));
    CHECK(m.other[1].opcode == 0x2D && m.other[1].body == (std::vector<uint32_t>{0, 2u | 1u << 6}));
    CHECK(m.other.size() == (chip == Chip::Hawaii ? 3u : 2u));

    Stream off(g);
    CHECK(write_streamout_config(off.writer, false, 0x5, 0) == DrawStatus::Ok);
    CHECK_EQ(off.model().reg(0x28B94), 0);
    CHECK_EQ(off.model().reg(0x28B98), 0);

    Stream bad(g);
    StreamoutBuffer b[kStreamoutBuffers] = {};
    b[1] = {true, 2, 0x100, 4, false, 0};
    CHECK(write_streamout_begin(bad.writer, b) == DrawStatus::BadArgument);
    b[1] = {true, 0, 0x100, 0x400, false, 0};   // stride above 10 bits
    CHECK(write_streamout_begin(bad.writer, b) == DrawStatus::BadArgument);
    b[1] = {true, 0xFFFFFFF0u, 0x100, 4, false, 0};
    CHECK(write_streamout_begin(bad.writer, b) == DrawStatus::BadArgument);
    b[1] = {true, 0, 0x100, 4, true, 0x7002};
    CHECK(write_streamout_begin(bad.writer, b) == DrawStatus::BadAddress);
    b[1] = {true, 0, 0x100, 4, false, 0x7002};
    CHECK(write_streamout_end(bad.writer, b) == DrawStatus::BadAddress);
    CHECK(write_streamout_config(bad.writer, true, 0x10, 0) == DrawStatus::BadArgument);
    CHECK(write_streamout_config(bad.writer, true, 1, 4) == DrawStatus::BadArgument);
    CHECK(write_draw_streamout(bad.writer, chip, 0, 0x7000) == DrawStatus::BadArgument);
    CHECK(write_draw_streamout(bad.writer, chip, 512, 0x7000) == DrawStatus::BadArgument);
    CHECK(write_draw_streamout(bad.writer, chip, 16, 0x7001) == DrawStatus::BadAddress);
    CHECK_EQ(bad.writer.position(), 0);
  }
}

// --- 11.9 ---

void test_queries() {
  uint32_t v = 0;
  CHECK(occlusion_count_control(Generation::Gfx6, true, 4, &v) == DrawStatus::Ok && v == (1u << 1 | 2u << 4));
  CHECK(occlusion_count_control(Generation::Gfx7, true, 4, &v) == DrawStatus::Ok && v == 0x11000122u);
  CHECK(occlusion_count_control(Generation::Gfx7, true, 1, &v) == DrawStatus::Ok && v == 0x11000102u);
  CHECK(occlusion_count_control(Generation::Gfx6, false, 1, &v) == DrawStatus::Ok && v == 1);
  CHECK(occlusion_count_control(Generation::Gfx7, false, 1, &v) == DrawStatus::Ok && v == 0);
  for (const uint32_t bad : {0u, 3u, 32u}) CHECK(occlusion_count_control(Generation::Gfx6, true, bad, &v) == DrawStatus::BadArgument);
  {
    Stream st(Generation::Gfx7);
    CHECK(write_occlusion_counting(st.writer, true, 8) == DrawStatus::Ok);
    CHECK_EQ(st.model().reg(0x28004), 0x11000132u);
  }
  CHECK_EQ(max_render_backends(Chip::Tahiti), 8);
  CHECK_EQ(max_render_backends(Chip::Hawaii), 16);
  CHECK_EQ(max_render_backends(Chip::Hainan), 1);
  CHECK_EQ(occlusion_slot_bytes(Chip::Hawaii), 16 * 16 + 16);
  // Slot preparation and result on Tahiti with backends 2 and 5 disabled.
  std::vector<uint32_t> slot(occlusion_slot_bytes(Chip::Tahiti) / 4, 0xFFFFFFFF);
  const uint32_t enabled = 0xFF & ~(1u << 2 | 1u << 5);
  CHECK(prepare_occlusion_slot(Chip::Tahiti, enabled, ArrayView<uint32_t>(slot.data(), slot.size())));
  for (uint32_t rb = 0; rb < 8; ++rb) {
    const bool off = rb == 2 || rb == 5;
    CHECK_EQ(slot[rb * 4 + 0], 0);
    CHECK_EQ(slot[rb * 4 + 1], off ? 0x80000000u : 0);
    CHECK_EQ(slot[rb * 4 + 3], off ? 0x80000000u : 0);
  }
  CHECK_EQ(slot[32], 0);   // the fence words
  CHECK(!prepare_occlusion_slot(Chip::Tahiti, enabled, ArrayView<uint32_t>(slot.data(), slot.size() - 1)));
  uint64_t samples = 0;
  const ArrayView<const uint32_t> view(slot.data(), slot.size());
  CHECK(!occlusion_result(Chip::Tahiti, view, &samples));   // nothing written yet
  uint64_t expected = 0;
  for (uint32_t rb = 0; rb < 8; ++rb) {
    if (rb == 2 || rb == 5) continue;
    const uint64_t begin = 1000 + rb, end = 1000 + rb + 10 * rb + 1;
    expected += end - begin;
    slot[rb * 4 + 0] = static_cast<uint32_t>(begin);
    slot[rb * 4 + 1] = 0x80000000u;
    slot[rb * 4 + 2] = static_cast<uint32_t>(end);
    if (rb != 7) slot[rb * 4 + 3] = 0x80000000u;
  }
  CHECK(!occlusion_result(Chip::Tahiti, view, &samples));   // backend 7's end not valid yet
  slot[7 * 4 + 3] = 0x80000000u;
  CHECK(occlusion_result(Chip::Tahiti, view, &samples) && samples == expected);
  CHECK(!occlusion_result(Chip::Tahiti, view.first(31), &samples));
  {
    Stream st(Generation::Gfx6);
    CHECK(write_occlusion_sample(st.writer, 0xAB'0000'1000ull, false) == DrawStatus::Ok);
    CHECK(write_occlusion_sample(st.writer, 0xAB'0000'1000ull, true) == DrawStatus::Ok);
    const Model m = st.model();
    CHECK(m.other[0].body == (std::vector<uint32_t>{21u | 1u << 8, 0x1000, 0xAB}));
    CHECK(m.other[1].body == (std::vector<uint32_t>{21u | 1u << 8, 0x1008, 0xAB}));
    CHECK(write_occlusion_sample(st.writer, 0x1008, false) == DrawStatus::BadAddress);
    CHECK(write_occlusion_sample(st.writer, 1ull << 40, false) == DrawStatus::BadAddress);
  }
  {
    Stream st(Generation::Gfx7);
    CHECK(write_pipeline_stats_enable(st.writer, true) == DrawStatus::Ok);
    CHECK(write_pipeline_stats_sample(st.writer, 0x2000, false) == DrawStatus::Ok);
    CHECK(write_pipeline_stats_sample(st.writer, 0x2000, true) == DrawStatus::Ok);
    CHECK(write_pipeline_stats_enable(st.writer, false) == DrawStatus::Ok);
    for (uint32_t stream = 0; stream < 4; ++stream) CHECK(write_streamout_stats_sample(st.writer, stream, 0x3000, stream == 3) == DrawStatus::Ok);
    const Model m = st.model();
    CHECK(m.other[0].body == (std::vector<uint32_t>{25}));
    CHECK(m.other[1].body == (std::vector<uint32_t>{30u | 2u << 8, 0x2000, 0}));
    CHECK(m.other[2].body == (std::vector<uint32_t>{30u | 2u << 8, 0x2058, 0}));
    CHECK(m.other[3].body == (std::vector<uint32_t>{26}));
    CHECK(m.other[4].body == (std::vector<uint32_t>{32u | 3u << 8, 0x3000, 0}));
    CHECK(m.other[5].body == (std::vector<uint32_t>{1u | 3u << 8, 0x3000, 0}));
    CHECK(m.other[6].body == (std::vector<uint32_t>{2u | 3u << 8, 0x3000, 0}));
    CHECK(m.other[7].body == (std::vector<uint32_t>{3u | 3u << 8, 0x3010, 0}));
    CHECK(write_streamout_stats_sample(st.writer, 4, 0x3000, false) == DrawStatus::BadArgument);
    CHECK(write_pipeline_stats_sample(st.writer, 0x2004, false) == DrawStatus::BadAddress);
  }
  uint64_t stats[22];
  for (uint32_t i = 0; i < 11; ++i) {
    stats[i] = 100 * i;
    stats[11 + i] = 100 * i + i + 1;
  }
  PipelineStatistics ps{};
  CHECK(pipeline_statistics(ArrayView<const uint64_t>(stats, 22), &ps));
  CHECK(ps.ps_invocations == 1 && ps.vs_invocations == 4 && ps.ia_vertices == 8 && ps.cs_invocations == 11);
  CHECK(!pipeline_statistics(ArrayView<const uint64_t>(stats, 21), &ps));
  const uint64_t valid = 1ull << 63;
  uint64_t so[4] = {valid | 10, valid | 8, valid | 30, valid | 25};
  StreamoutStatistics ss;
  CHECK(streamout_statistics(ArrayView<const uint64_t>(so, 4), &ss));
  CHECK(ss.generated == 20 && ss.written == 17 && ss.overflow);
  so[3] = valid | 28;
  CHECK(streamout_statistics(ArrayView<const uint64_t>(so, 4), &ss) && !ss.overflow);
  so[2] = 30;
  CHECK(!streamout_statistics(ArrayView<const uint64_t>(so, 4), &ss));
  // Timestamps: BOTTOM_OF_PIPE_TS (40) | index 5, DATA_SEL 3 (bits 31:29), no interrupt.
  {
    Stream s6(Generation::Gfx6);
    CHECK(write_timestamp(s6.writer, RingKind::Graphics, 0xCD'1234'5678ull & ~7ull) == DrawStatus::Ok);
    const Model m = s6.model();
    CHECK(m.other[0].opcode == 0x47 && m.other[0].body == (std::vector<uint32_t>{40u | 5u << 8, 0x12345678u & ~7u, 0xCDu | 3u << 29, 0, 0}));
    Stream s7(Generation::Gfx7);
    CHECK(write_timestamp(s7.writer, RingKind::Graphics, 0xABCD'0000'1000ull) == DrawStatus::Ok);
    CHECK(write_timestamp(s7.writer, RingKind::Compute, 0xABCD'0000'1000ull) == DrawStatus::Ok);
    const Model n = s7.model();
    CHECK(n.other[0].opcode == 0x47 && n.other[0].body == (std::vector<uint32_t>{40u | 5u << 8, 0x1000, 0xABCDu | 3u << 29, 0, 0}));
    CHECK(n.other[1].opcode == 0x49 && n.other[1].body == (std::vector<uint32_t>{40u | 5u << 8, 3u << 29, 0x1000, 0xABCD, 0, 0}));
    CHECK(write_timestamp(s7.writer, RingKind::Graphics, 0x1004) == DrawStatus::BadAddress);
    CHECK(write_timestamp(s6.writer, RingKind::Graphics, 1ull << 40) == DrawStatus::BadAddress);
  }
  // SET_PREDICATION (11.9): address low, then bits 7:0 address 39:32, 8 visible, 12 hint, 18:16 operation, 31 continue.
  {
    Stream st(Generation::Gfx7);
    Predication p;
    p.op = PredicationOp::Occlusion;
    p.address = 0x12'3456'7890ull;
    p.draw_if_visible = false;
    p.wait = false;
    p.continue_previous = true;
    CHECK(write_set_predication(st.writer, p) == DrawStatus::Ok);
    p = Predication{};
    p.address = 0x10;   // ignored for Clear
    CHECK(write_set_predication(st.writer, p) == DrawStatus::Ok);
    const Model m = st.model();
    CHECK(m.other[0].opcode == 0x20 && m.other[0].body == (std::vector<uint32_t>{0x34567890, 0x12u | 1u << 12 | 1u << 16 | 1u << 31}));
    CHECK(m.other[1].body == (std::vector<uint32_t>{0, 1u << 8}));
    p.op = PredicationOp::Boolean64;
    p.address = 0x18;
    CHECK(write_set_predication(st.writer, p) == DrawStatus::BadAddress);
    p.address = 1ull << 40;
    CHECK(write_set_predication(st.writer, p) == DrawStatus::BadAddress);
  }
}

// --- 11.10 ---

void test_compression() {
  CHECK(depth_fast_clear_allowed(true, true));
  CHECK(!depth_fast_clear_allowed(true, false));
  CHECK(!depth_fast_clear_allowed(false, true));
  CHECK(color_fast_clear_allowed(true, true, 0, true, 1, 1024, 1024));
  CHECK(!color_fast_clear_allowed(true, true, 0, true, 1, 512, 512));   // small single-sampled: skipped
  CHECK(color_fast_clear_allowed(true, true, 0, true, 4, 512, 512));
  CHECK(!color_fast_clear_allowed(false, true, 0, true, 4, 1024, 1024));
  CHECK(!color_fast_clear_allowed(true, false, 0, true, 4, 1024, 1024));
  CHECK(!color_fast_clear_allowed(true, true, 1, true, 4, 1024, 1024));
  CHECK(!color_fast_clear_allowed(true, true, 0, false, 4, 1024, 1024));
  for (const Generation g : {Generation::Gfx6, Generation::Gfx7}) {
    Stream st(g);
    DepthClear c;
    c.depth = true;
    c.stencil = true;
    c.depth_bits = 0x3F800000;   // 1.0
    c.stencil_value = 0x7F;
    c.depth_changed = true;
    c.log2_samples = 2;
    CHECK(write_depth_clear_begin(st.writer, c) == DrawStatus::Ok);
    Model m = st.model();
    CHECK_EQ(m.reg(0x28028), 0x7F);
    CHECK_EQ(m.reg(0x2802C), 0x3F800000);
    CHECK_EQ(m.reg(0x28010), 1u << 8 | 1u << 5);   // DECOMPRESS_Z_ON_FLUSH, depth optimisation off
    CHECK_EQ(m.reg(0x28000), 3);
    CHECK(write_depth_pass_end(st.writer, 2, true) == DrawStatus::Ok);
    m = st.model();
    CHECK_EQ(m.reg(0x28000), 0);
    CHECK_EQ(m.reg(0x28010), 1u << 8);
    Stream d(g);
    CHECK(write_depth_decompress_begin(d.writer, true, false) == DrawStatus::Ok);
    CHECK_EQ(d.model().reg(0x28000), 1u << 6);
    CHECK(write_depth_decompress_begin(d.writer, true, true) == DrawStatus::Ok);
    CHECK_EQ(d.model().reg(0x28000), 1u << 6 | 1u << 5);
    CHECK(write_depth_copy_begin(d.writer, true, true, 5) == DrawStatus::Ok);
    CHECK_EQ(d.model().reg(0x28000), 1u << 2 | 1u << 3 | 1u << 7 | 5u << 8);
    Stream cb(g);
    CHECK(write_cb_pass_begin(cb.writer, CbPass::FmaskDecompress) == DrawStatus::Ok);
    m = cb.model();
    CHECK(m.other.size() == 1 && m.other[0].body[0] == 46);
    CHECK_EQ(m.reg(0x28808), 5u << 4 | 0xCCu << 16);
    CHECK_EQ(m.reg(0x28780), 0);
    CHECK_EQ(m.reg(0x28238), 0xF);
    CHECK(write_cb_pass_end(cb.writer, CbPass::FmaskDecompress) == DrawStatus::Ok);
    m = cb.model();
    CHECK(m.other.size() == 2 && m.other[1].body[0] == 46);
    CHECK_EQ(m.reg(0x28808), 1u << 4 | 0xCCu << 16);
    Stream el(g);
    CHECK(write_cb_pass_begin(el.writer, CbPass::EliminateFastClear) == DrawStatus::Ok);
    CHECK(write_cb_pass_end(el.writer, CbPass::EliminateFastClear) == DrawStatus::Ok);
    m = el.model();
    CHECK(m.other.empty());
    Stream fl(g);
    CHECK(write_flush_for_texture_read(fl.writer, RingKind::Graphics, 3) == DrawStatus::Ok);
    m = fl.model();
    CHECK(m.other.size() >= 4);
    CHECK(m.other[0].body[0] == 44 && m.other[1].body[0] == 46 && m.other[2].body[0] == (22u | 7u << 8));
    CHECK(m.other.back().opcode == 0x43);   // SURFACE_SYNC of the shader caches
    if (g == Generation::Gfx6) CHECK_EQ(m.reg(0x85E8 /* CP_COHER_CNTL2 */), 3);
    Stream bad(g);
    DepthClear none;
    CHECK(write_depth_clear_begin(bad.writer, none) == DrawStatus::BadArgument);
    c.stencil_value = 0x100;
    CHECK(write_depth_clear_begin(bad.writer, c) == DrawStatus::BadArgument);
    CHECK(write_depth_decompress_begin(bad.writer, false, false) == DrawStatus::BadArgument);
    CHECK(write_depth_copy_begin(bad.writer, true, false, 16) == DrawStatus::BadArgument);
    CHECK(write_cb_pass_begin(bad.writer, static_cast<CbPass>(7)) == DrawStatus::BadArgument);
    CHECK(write_flush_for_texture_read(bad.writer, RingKind::Graphics, 16) == DrawStatus::BadArgument);
    CHECK_EQ(bad.writer.position(), 0);
  }
  {
    Stream st(Generation::Gfx7);
    CHECK(write_flush_for_texture_read(st.writer, RingKind::Compute, 0) == DrawStatus::Ok);
    CHECK(st.model().other.back().opcode == 0x58);   // ACQUIRE_MEM on a GFX7 compute queue
  }
}

// --- 11.6 ---

void test_descriptors() {
  BufferDescriptor b;
  b.base = 0x1234'5678'9ABCull;
  b.stride = 48;
  b.num_records = 100;
  b.num_format = 7;     // FLOAT
  b.data_format = 14;   // 32_32_32_32
  b.swizzle = {4, 5, 6, 1};
  b.add_tid_enable = true;
  uint32_t w[4];
  CHECK(encode_buffer_descriptor(b, w) == DrawStatus::Ok);
  CHECK_EQ(w[0], 0x56789ABC);
  CHECK_EQ(w[1], 0x1234u | 48u << 16);
  CHECK_EQ(w[2], 100);
  CHECK_EQ(w[3], 4u | 5u << 3 | 6u << 6 | 1u << 9 | 7u << 12 | 14u << 15 | 1u << 23);
  BufferDescriptor bb = b;
  bb.stride = 0x4000;
  CHECK(encode_buffer_descriptor(bb, w) == DrawStatus::BadArgument);
  bb = b;
  bb.swizzle.y = 2;
  CHECK(encode_buffer_descriptor(bb, w) == DrawStatus::BadArgument);
  bb = b;
  bb.data_format = 0;
  CHECK(encode_buffer_descriptor(bb, w) == DrawStatus::BadArgument);
  bb = b;
  bb.base = 1ull << 48;
  CHECK(encode_buffer_descriptor(bb, w) == DrawStatus::BadAddress);

  ImageDescriptor i;
  i.base = 0x12'3456'7800ull;
  i.min_lod = 0x100;
  i.data_format = 10;
  i.num_format = 9;   // SRGB
  i.width = 1920;
  i.height = 1080;
  i.swizzle = {6, 5, 4, 7};
  i.base_level = 1;
  i.last_level = 10;
  i.tiling_index = 13;
  i.type = 13;        // 2D array
  i.depth = 1;
  i.pitch = 1920;
  i.base_array = 2;
  i.last_array = 7;
  uint32_t img[8];
  CHECK(encode_image_descriptor(i, img) == DrawStatus::Ok);
  CHECK_EQ(img[0], 0x12345678);
  CHECK_EQ(img[1], 0x00u | 0x100u << 8 | 10u << 20 | 9u << 26);
  CHECK_EQ(img[2], 1919u | 1079u << 14);
  CHECK_EQ(img[3], 6u | 5u << 3 | 4u << 6 | 7u << 9 | 1u << 12 | 10u << 16 | 13u << 20 | 13u << 28);
  CHECK_EQ(img[4], 0u | 1919u << 13);
  CHECK_EQ(img[5], 2u | 7u << 13);
  CHECK_EQ(img[6], 0);
  CHECK_EQ(img[7], 0);
  ImageDescriptor ib = i;
  ib.base = 0x99'0000'0000ull;
  CHECK(encode_image_descriptor(ib, img) == DrawStatus::Ok);
  CHECK_EQ(img[1] & 0xFF, 0);   // bits 47:40 of a 40-bit address
  for (const uint32_t f : {0u, 15u, 23u, 31u, 42u, 43u, 64u}) {
    ib = i;
    ib.data_format = f;
    CHECK(encode_image_descriptor(ib, img) == DrawStatus::BadArgument);
  }
  for (const uint32_t n : {8u, 14u, 15u, 16u}) {
    ib = i;
    ib.num_format = n;
    CHECK(encode_image_descriptor(ib, img) == DrawStatus::BadArgument);
  }
  ib = i;
  ib.width = 16385;
  CHECK(encode_image_descriptor(ib, img) == DrawStatus::BadArgument);
  ib = i;
  ib.pitch = 1900;   // narrower than the width
  CHECK(encode_image_descriptor(ib, img) == DrawStatus::BadArgument);
  ib = i;
  ib.base_level = 11;
  CHECK(encode_image_descriptor(ib, img) == DrawStatus::BadArgument);
  ib = i;
  ib.type = 7;
  CHECK(encode_image_descriptor(ib, img) == DrawStatus::BadArgument);
  ib = i;
  ib.base_array = 8;
  CHECK(encode_image_descriptor(ib, img) == DrawStatus::BadArgument);
  ib = i;
  ib.base = 0x1080;
  CHECK(encode_image_descriptor(ib, img) == DrawStatus::BadAddress);

  SamplerDescriptor s;
  s.clamp_x = 2;
  s.clamp_y = 6;
  s.clamp_z = 0;
  s.max_aniso_ratio = 4;
  s.depth_compare = 3;
  s.filter_mode = 1;
  s.min_lod = 0;
  s.max_lod = 0xF00;
  s.lod_bias = 0x3FFF;
  s.mag_filter = 1;
  s.min_filter = 3;
  s.z_filter = 1;
  s.mip_filter = 2;
  s.border_color_ptr = 0x123;
  s.border_color_type = 3;
  uint32_t sw[4];
  CHECK(encode_sampler_descriptor(s, sw) == DrawStatus::Ok);
  CHECK_EQ(sw[0], 2u | 6u << 3 | 4u << 9 | 3u << 12 | 1u << 29);
  CHECK_EQ(sw[1], 0xF00u << 12);
  CHECK_EQ(sw[2], 0x3FFFu | 1u << 20 | 3u << 22 | 1u << 24 | 2u << 26);
  CHECK_EQ(sw[3], 0x123u | 3u << 30);
  SamplerDescriptor sb = s;
  sb.min_lod = 0xF01;
  CHECK(encode_sampler_descriptor(sb, sw) == DrawStatus::BadArgument);
  sb = s;
  sb.filter_mode = 3;
  CHECK(encode_sampler_descriptor(sb, sw) == DrawStatus::BadArgument);
  sb = s;
  sb.border_color_ptr = 0x1000;
  CHECK(encode_sampler_descriptor(sb, sw) == DrawStatus::BadArgument);
  sb = s;
  sb.mip_filter = 3;
  CHECK(encode_sampler_descriptor(sb, sw) == DrawStatus::BadArgument);
}

// --- buffer sizes: every function writes all of its packets or nothing ---

template <typename F>
void sweep(Generation g, const char* name, F call) {
  Stream full(g);
  const DrawStatus reference = call(full.writer);
  if (reference != DrawStatus::Ok) {
    printf("FAILED sweep %s: reference call %s\n", name, draw_status_name(reference));
    ++g_failed;
    return;
  }
  const uint32_t needed = full.writer.position();
  for (uint32_t size = 0; size <= needed; ++size) {
    Stream st(g, size);
    const DrawStatus status = call(st.writer);
    if (size < needed) {
      if (status != DrawStatus::NoRoom || st.writer.position() != 0) {
        printf("FAILED sweep %s: size %u of %u gave %s with %u words\n", name, size, needed, draw_status_name(status), st.writer.position());
        ++g_failed;
      }
    } else if (status != DrawStatus::Ok || st.writer.position() != needed ||
               memcmp(st.words.data(), full.words.data(), needed * sizeof(uint32_t)) != 0) {
      printf("FAILED sweep %s: exact size\n", name);
      ++g_failed;
    }
  }
  // A writer that already failed takes nothing.
  Stream failed(g, 1);
  failed.writer.nop(4);
  CHECK(!failed.writer.ok());
  CHECK(call(failed.writer) == DrawStatus::NoRoom);
}

void test_sweeps() {
  for (const Chip chip : {Chip::Tahiti, Chip::Hawaii}) {
    const Generation g = gen_of(chip);
    RbConfig harvested;
    harvested.raster_config[1] = 0x1;
    sweep(g, "stage", [](AmdSiPm4Writer& w) {
      StageProgram p;
      p.code_address = 0x1000;
      p.user_data_count = 16;
      p.write_rsrc3 = w.generation() == Generation::Gfx7;
      return write_stage_program(w, ShaderStage::Hs, p);
    });
    sweep(g, "setup", [](AmdSiPm4Writer& w) { return write_stage_setup(w, StageSetup{}); });
    sweep(g, "gs rings", [](AmdSiPm4Writer& w) { return write_gs_rings(w, GsRings{}); });
    sweep(g, "tess rings", [](AmdSiPm4Writer& w) { return write_tess_rings(w, TessRings{}); });
    sweep(g, "raster", [chip, harvested](AmdSiPm4Writer& w) { return write_raster_config(w, chip, harvested); });
    sweep(g, "defaults", [chip, harvested](AmdSiPm4Writer& w) { return write_context_defaults(w, chip, harvested, 0x100); });
    sweep(g, "primitive", [](AmdSiPm4Writer& w) { return write_primitive_type(w, 6); });
    sweep(g, "index type", [](AmdSiPm4Writer& w) { return write_index_type(w, IndexSize::U16); });
    sweep(g, "instances", [](AmdSiPm4Writer& w) { return write_num_instances(w, 2); });
    sweep(g, "restart", [](AmdSiPm4Writer& w) { return write_primitive_restart(w, false, 0); });
    sweep(g, "ia", [chip](AmdSiPm4Writer& w) { return write_ia_multi_vgt_param(w, chip, IaMultiVgtParam{}); });
    DrawOptions so;
    so.streamout_enabled = true;
    sweep(g, "indexed", [chip, so](AmdSiPm4Writer& w) { return write_draw_indexed(w, chip, IndexedDraw{0x100, IndexSize::U16, 9, 9}, so); });
    sweep(g, "auto", [chip, so](AmdSiPm4Writer& w) { return write_draw_auto(w, chip, 9, false, so); });
    IndirectDraw ind;
    ind.arguments = 0x100;
    ind.base_vertex_register = 0xB130;
    ind.start_instance_register = 0xB134;
    ind.indexed = true;
    ind.index_buffer = 0x200;
    ind.index_count = 3;
    sweep(g, "indirect", [chip, ind, so](AmdSiPm4Writer& w) { return write_draw_indirect(w, chip, ind, so); });
    sweep(g, "multi", [chip, ind, so](AmdSiPm4Writer& w) { return write_draw_indirect_multi(w, chip, ind, 5, 20, so); });
    ColorTarget ct;
    ct.pitch = 64;
    ct.height = 64;
    sweep(g, "color", [ct](AmdSiPm4Writer& w) { return write_color_target(w, 7, ct); });
    sweep(g, "masks", [](AmdSiPm4Writer& w) { return write_target_masks(w, 1, 1); });
    DepthTarget dt;
    dt.pitch = 64;
    dt.height = 64;
    dt.z_format = 1;
    dt.htile = 0x100;
    sweep(g, "depth", [dt](AmdSiPm4Writer& w) { return write_depth_target(w, dt); });
    StreamoutBuffer buffers[kStreamoutBuffers] = {};
    buffers[0] = {true, 0, 0x100, 4, true, 0x40};
    buffers[3] = {true, 0, 0x100, 4, false, 0x80};
    sweep(g, "so config", [](AmdSiPm4Writer& w) { return write_streamout_config(w, true, 9, 0); });
    sweep(g, "so flush", [](AmdSiPm4Writer& w) { return write_streamout_flush(w); });
    sweep(g, "so begin", [&buffers](AmdSiPm4Writer& w) { return write_streamout_begin(w, buffers); });
    sweep(g, "so end", [&buffers](AmdSiPm4Writer& w) { return write_streamout_end(w, buffers); });
    sweep(g, "so draw", [chip, so](AmdSiPm4Writer& w) { return write_draw_streamout(w, chip, 16, 0x40, so); });
    sweep(g, "occlusion", [](AmdSiPm4Writer& w) { return write_occlusion_counting(w, true, 2); });
    sweep(g, "zpass", [](AmdSiPm4Writer& w) { return write_occlusion_sample(w, 0x100, true); });
    sweep(g, "pipestat", [](AmdSiPm4Writer& w) { return write_pipeline_stats_sample(w, 0x100, true); });
    sweep(g, "pipestat on", [](AmdSiPm4Writer& w) { return write_pipeline_stats_enable(w, true); });
    sweep(g, "so stats", [](AmdSiPm4Writer& w) { return write_streamout_stats_sample(w, 2, 0x100, false); });
    sweep(g, "timestamp", [](AmdSiPm4Writer& w) { return write_timestamp(w, RingKind::Compute, 0x100); });
    sweep(g, "predication", [](AmdSiPm4Writer& w) { return write_set_predication(w, Predication{PredicationOp::Occlusion, 0x100, true, true, false}); });
    sweep(g, "clear", [](AmdSiPm4Writer& w) { return write_depth_clear_begin(w, DepthClear{true, false, 0, 0, true, false, 0}); });
    sweep(g, "pass end", [](AmdSiPm4Writer& w) { return write_depth_pass_end(w, 0, true); });
    sweep(g, "decompress", [](AmdSiPm4Writer& w) { return write_depth_decompress_begin(w, false, true); });
    sweep(g, "copy", [](AmdSiPm4Writer& w) { return write_depth_copy_begin(w, false, true, 1); });
    sweep(g, "cb begin", [](AmdSiPm4Writer& w) { return write_cb_pass_begin(w, CbPass::FmaskDecompress); });
    sweep(g, "cb end", [](AmdSiPm4Writer& w) { return write_cb_pass_end(w, CbPass::FmaskDecompress); });
    sweep(g, "texture flush gfx", [](AmdSiPm4Writer& w) { return write_flush_for_texture_read(w, RingKind::Graphics, 1); });
    sweep(g, "texture flush compute", [](AmdSiPm4Writer& w) { return write_flush_for_texture_read(w, RingKind::Compute, 1); });
  }
}

// --- random draws: whole packets or nothing ---

void test_random() {
  std::mt19937_64 rng(0x5151);
  auto pick = [&rng](uint64_t n) { return n == 0 ? 0 : rng() % n; };
  uint32_t accepted = 0, refused = 0;
  for (uint32_t round = 0; round < 20000; ++round) {
    const Chip chip = kAllChips[pick(10)];
    const Generation g = gen_of(chip);
    Stream st(g, pick(64));
    DrawStatus status = DrawStatus::Ok;
    const uint64_t big = (rng() & 1) ? (rng() & 0xFFFF'FFFF'FFFFull) : (rng() & 0xFFFFF0);
    switch (pick(6)) {
      case 0: status = write_draw_indexed(st.writer, chip, IndexedDraw{big, IndexSize(pick(2)), uint32_t(pick(100)), uint32_t(pick(100))}); break;
      case 1: {
        IndirectDraw d;
        d.arguments = big;
        d.offset = uint32_t(pick(64));
        d.base_vertex_register = 0xAFF0 + uint32_t(pick(0x1100));
        d.start_instance_register = 0xB000 + uint32_t(pick(0x1000));
        d.indexed = rng() & 1;
        d.index_buffer = rng() & 0xFFFF;
        d.index_count = uint32_t(pick(3));
        status = write_draw_indirect_multi(st.writer, chip, d, uint32_t(pick(5)), uint32_t(pick(40)));
        break;
      }
      case 2: {
        ColorTarget t;
        t.base = big;
        t.pitch = uint32_t(pick(20000));
        t.height = uint32_t(pick(20000));
        t.slice_start = uint32_t(pick(3000));
        t.slice_max = uint32_t(pick(3000));
        status = write_color_target(st.writer, uint32_t(pick(9)), t);
        break;
      }
      case 3: {
        DepthTarget t;
        t.z_base = big;
        t.pitch = uint32_t(pick(20000));
        t.height = uint32_t(pick(20000));
        t.z_format = uint32_t(pick(5));
        t.log2_samples = uint32_t(pick(5));
        t.htile = (rng() & 1) ? big : 0;
        status = write_depth_target(st.writer, t);
        break;
      }
      case 4: {
        StageProgram p;
        p.code_address = big;
        p.rsrc2 = uint32_t(rng());
        p.user_data_count = uint32_t(pick(18));
        status = write_stage_program(st.writer, ShaderStage(pick(7)), p);
        break;
      }
      default: {
        StreamoutBuffer b[kStreamoutBuffers] = {};
        for (StreamoutBuffer& x : b) x = {bool(rng() & 1), uint32_t(pick(0x100)), uint32_t(pick(0x1000)), uint32_t(pick(0x500)), bool(rng() & 1), big};
        status = (rng() & 1) ? write_streamout_begin(st.writer, b) : write_streamout_end(st.writer, b);
        break;
      }
    }
    if (status == DrawStatus::Ok) {
      ++accepted;
      const Model m = st.model();
      if (!m.ok) {
        printf("FAILED random round %u: stream does not decode\n", round);
        ++g_failed;
      }
    } else {
      ++refused;
      if (st.writer.position() != 0) {
        printf("FAILED random round %u: refused (%s) but wrote %u words\n", round, draw_status_name(status), st.writer.position());
        ++g_failed;
      }
    }
  }
  CHECK(accepted > 500 && refused > 500);
}

}  // namespace

int main() {
  test_stage_programs();
  test_stage_setup_and_rings();
  test_raster_config();
  test_draws();
  test_ia_multi_vgt_param();
  test_color_targets();
  test_depth_targets();
  test_context_defaults();
  test_streamout();
  test_queries();
  test_compression();
  test_descriptors();
  test_sweeps();
  test_random();
  if (g_failed) {
    printf("AmdSiDrawTest: %d failures\n", g_failed);
    return 1;
  }
  printf("AmdSiDrawTest: passed\n");
  return 0;
}
