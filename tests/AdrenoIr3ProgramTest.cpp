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

// Host test of the program registers and load-state packets (AdrenoIr3Program) against docs/Hardware/Qualcomm/Ir3ShaderIsa.md sections
// 5.3, 5.4, 10, 11.3.5 and 11.6, the register companion, and the CP_LOAD_STATE* layouts of AdrenoCommandStream.Packets.md. The expected
// values were worked out by hand from the field tables; a recording sink checks every write and packet in order.
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Program.hpp"

using namespace hardware::adreno_ir3;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

ChipInfo chip(uint64_t id) { return identify_chip(id).value(); }

struct Write {
  uint32_t offset, value, mask;
};
struct Packet {
  uint8_t opcode;
  uint32_t size;
  uint32_t first;   // index of the first payload dword in `dwords`
};

// Records what it is given; refuses everything after `limit` calls.
class RecordingSink final : public AdrenoIr3StateSink {
 public:
  bool write_register(uint32_t offset, uint32_t value, uint32_t mask) override {
    if (calls_++ >= limit || write_count >= 64) return false;
    writes[write_count++] = {offset, value, mask};
    return true;
  }
  bool load_state(uint8_t opcode, ArrayView<const uint32_t> payload) override {
    if (calls_++ >= limit || packet_count >= 8 || payload.size() > 1024 - dword_count) return false;
    packets[packet_count++] = {opcode, static_cast<uint32_t>(payload.size()), dword_count};
    for (const uint32_t d : payload) dwords[dword_count++] = d;
    return true;
  }
  const uint32_t* payload(uint32_t packet) const { return &dwords[packets[packet].first]; }

  Write writes[64] = {};
  uint32_t write_count = 0;
  Packet packets[8] = {};
  uint32_t packet_count = 0;
  uint32_t dwords[1024] = {};
  uint32_t dword_count = 0;
  uint32_t limit = 0xffffffffu;

 private:
  uint32_t calls_ = 0;
};

void check_writes(const RecordingSink& sink, const Write* expected, uint32_t count, int line) {
  if (sink.write_count != count) {
    printf("FAILED line %d: %u writes, expected %u\n", line, sink.write_count, count);
    ++g_failed;
    return;
  }
  for (uint32_t i = 0; i < count; ++i) {
    const Write& w = sink.writes[i];
    if (w.offset != expected[i].offset || w.value != expected[i].value || w.mask != expected[i].mask) {
      printf("FAILED line %d: write %u = {0x%x, 0x%x, 0x%x}, expected {0x%x, 0x%x, 0x%x}\n", line, i, w.offset, w.value, w.mask,
             expected[i].offset, expected[i].value, expected[i].mask);
      ++g_failed;
    }
  }
}
#define CHECK_WRITES(sink, ...) do { static constexpr Write kExpected[] = {__VA_ARGS__}; check_writes(sink, kExpected, sizeof(kExpected) / sizeof(kExpected[0]), __LINE__); } while (0)

constexpr uint32_t kAll = 0xffffffffu;

StageProgram vertex_program() {
  StageProgram p;
  p.stage = Stage::Vertex;
  p.full_footprint = 5;
  p.branch_depth = 3;   // BRANCHSTACK align(3, 2) = 4
  p.early_preamble = true;
  p.instrlen = 2;
  p.code_address = 0x100000080ull;
  p.private_memory.per_fiber_bytes = 512;
  p.private_memory.mem_size_per_item = 1;
  p.private_memory.total_pvt_mem_size = 3;
  p.private_memory.stack_offset = 6;
  p.hw_stack_size = 0x10;
  p.private_address = 0x20000020;
  p.bindless_tex = true;
  p.ntex = 3;
  p.nsamp = 2;
  p.nuav = 1;
  p.constlen = 16;
  return p;
}

void test_stage_program() {
  const ChipInfo a650 = chip(0x06050002), a730 = chip(0x07030001);
  RecordingSink sink;
  CHECK(write_stage_program(a650, vertex_program(), sink) == ProgramStatus::Ok);
  // CNTL_0: FULLREGFOOTPRINT 5 << 7, BRANCHSTACK 4 << 13, MERGEDREGS bit 20, EARLYPREAMBLE bit 21.
  // CONFIG: BINDLESS_TEX, ENABLED, NTEX 3 << 9, NSAMP 2 << 17, NUAV 1 << 22. PVT_MEM_PARAM: 1 | 0x10 << 24. CONST_CONFIG (A6xx): 16 >> 2 | 0x100.
  CHECK_WRITES(sink, {0xa800, 0x308280, kAll}, {0xa823, 0x440701, kAll}, {0xa824, 2, kAll}, {0xa81c, 0x80, kAll}, {0xa81d, 1, kAll},
               {0xa81b, 0, kAll}, {0xa81e, 0x10000001, kAll}, {0xa81f, 0x20000020, kAll}, {0xa820, 0, kAll}, {0xa821, 3, kAll},
               {0xa825, 6, kAll}, {0xb800, 0x104, kAll});

  // A7xx: CONST_CONFIG moves to 0xa827.
  RecordingSink a7;
  CHECK(write_stage_program(a730, vertex_program(), a7) == ProgramStatus::Ok);
  CHECK_EQ(a7.write_count, 12);
  CHECK_EQ(a7.writes[11].offset, 0xa827);
  CHECK_EQ(a7.writes[11].value, 0x104);

  // Per-wave layout: PERWAVEMEMLAYOUT bit 31 of PVT_MEM_SIZE.
  StageProgram wave = vertex_program();
  wave.private_memory.per_wave_layout = true;
  RecordingSink w;
  CHECK(write_stage_program(a650, wave, w) == ProgramStatus::Ok);
  CHECK_EQ(w.writes[9].value, 0x80000003u);
}

void test_cntl0_stages() {
  const ChipInfo a650 = chip(0x06050002), a830 = chip(0x44050001), a530 = chip(0x05030000), a660 = chip(0x06060001);
  uint32_t v = 0;
  // Fragment, double wave: THREADSIZE bit 20, MERGEDREGS bit 31; footprints 2 full and (separate field) 0 half; single thread mode bit 0.
  StageProgram fs;
  fs.stage = Stage::Fragment;
  fs.full_footprint = 2;
  fs.double_wave = true;
  fs.single_thread_mode = true;
  CHECK(stage_cntl0(a650, fs, &v) == ProgramStatus::Ok);
  CHECK_EQ(v, 0x80100101u);
  fs.early_preamble = true;   // bit 28
  CHECK(stage_cntl0(a650, fs, &v) == ProgramStatus::Ok);
  CHECK_EQ(v, 0x90100101u);
  // A660 (A6xx gen4) has no early preamble.
  CHECK(stage_cntl0(a660, fs, &v) == ProgramStatus::NotSupported);

  // Compute on A830 (no double wave size): THREADSIZE written as 128; COMPUTERRMODEEN bit 22; MERGEDREGS bit 31.
  StageProgram cs;
  cs.stage = Stage::Compute;
  cs.full_footprint = 2;
  cs.compute_round_robin = true;
  CHECK(stage_cntl0(a830, cs, &v) == ProgramStatus::Ok);
  CHECK_EQ(v, 0x80500100u);
  cs.early_preamble = true;   // bit 23
  CHECK(stage_cntl0(a830, cs, &v) == ProgramStatus::Ok);
  CHECK_EQ(v, 0x80d00100u);
  cs.double_wave = true;      // asked for, but A8xx has none
  CHECK(stage_cntl0(a830, cs, &v) == ProgramStatus::NotSupported);
  // Compute on A650 with 64-fiber waves: THREADSIZE 0.
  cs = StageProgram{};
  cs.stage = Stage::Compute;
  CHECK(stage_cntl0(a650, cs, &v) == ProgramStatus::Ok);
  CHECK_EQ(v, 0x80000000u);

  // HS/DS/GS: no MERGEDREGS field; EARLYPREAMBLE at bit 20.
  StageProgram gs;
  gs.stage = Stage::Geometry;
  gs.half_footprint = 3;
  gs.early_preamble = true;
  CHECK(stage_cntl0(a650, gs, &v) == ProgramStatus::Ok);
  CHECK_EQ(v, 0x100006u);
  gs.double_wave = true;
  CHECK(stage_cntl0(a650, gs, &v) == ProgramStatus::BadArgument);
  gs.double_wave = false;
  gs.compute_round_robin = true;
  CHECK(stage_cntl0(a650, gs, &v) == ProgramStatus::BadArgument);

  // Field limits: footprints are 6 bits; BRANCHSTACK clamps at 64, which fits its 7 bits.
  StageProgram big;
  big.full_footprint = 64;
  CHECK(stage_cntl0(a650, big, &v) == ProgramStatus::FieldOverflow);
  big.full_footprint = 63;
  big.branch_depth = 1000;
  CHECK(stage_cntl0(a650, big, &v) == ProgramStatus::Ok);
  CHECK_EQ((v >> 13) & 0x7f, 64);
  CHECK(stage_cntl0(a530, big, &v) == ProgramStatus::WrongGeneration);
  big.stage = static_cast<Stage>(6);
  CHECK(stage_cntl0(a650, big, &v) == ProgramStatus::BadArgument);
}

void test_stage_program_failures() {
  const ChipInfo a650 = chip(0x06050002), a530 = chip(0x05030000);
  RecordingSink sink;
  StageProgram p = vertex_program();
  CHECK(write_stage_program(a530, p, sink) == ProgramStatus::WrongGeneration);
  p.code_address = 0x100000040ull;
  CHECK(write_stage_program(a650, p, sink) == ProgramStatus::Misaligned);
  p = vertex_program();
  p.instrlen = 0;
  CHECK(write_stage_program(a650, p, sink) == ProgramStatus::BadArgument);
  p = vertex_program();
  p.entry_offset = 32;   // past instrlen 2 * 16 instructions
  CHECK(write_stage_program(a650, p, sink) == ProgramStatus::BadArgument);
  p.entry_offset = 31;
  CHECK(write_stage_program(a650, p, sink) == ProgramStatus::Ok);
  p = vertex_program();
  p.private_address = 0x20000010;   // not 32-byte aligned
  CHECK(write_stage_program(a650, p, sink) == ProgramStatus::Misaligned);
  p.private_address = 0;            // private memory without a buffer
  CHECK(write_stage_program(a650, p, sink) == ProgramStatus::Misaligned);
  p = vertex_program();
  p.private_memory = PrivateMemory{};   // a buffer without private memory
  CHECK(write_stage_program(a650, p, sink) == ProgramStatus::BadArgument);
  p = vertex_program();
  p.ntex = 256;
  CHECK(write_stage_program(a650, p, sink) == ProgramStatus::FieldOverflow);
  p = vertex_program();
  p.nsamp = 32;
  CHECK(write_stage_program(a650, p, sink) == ProgramStatus::FieldOverflow);
  p = vertex_program();
  p.private_memory.stack_offset = 1u << 19;
  CHECK(write_stage_program(a650, p, sink) == ProgramStatus::FieldOverflow);
  p = vertex_program();
  p.hw_stack_size = 256;
  CHECK(write_stage_program(a650, p, sink) == ProgramStatus::FieldOverflow);
  p = vertex_program();
  p.constlen = 6;   // not a multiple of 4
  CHECK(write_stage_program(a650, p, sink) == ProgramStatus::BadArgument);
  p.constlen = 1024;   // 256 does not fit 8 bits
  CHECK(write_stage_program(a650, p, sink) == ProgramStatus::FieldOverflow);
  // The sink refusing part way: the status says so.
  for (uint32_t limit = 0; limit < 12; ++limit) {
    RecordingSink refusing;
    refusing.limit = limit;
    CHECK(write_stage_program(a650, vertex_program(), refusing) == ProgramStatus::SinkRefused);
    CHECK_EQ(refusing.write_count, limit);
  }
}

void test_local_memory() {
  // cp 3, outputs 3, 16 dwords: 192 bytes per patch; min(16384 / 192 = 85, 64 / 3 = 21) = 21 patches; ceil(21 * 192 / 256) = 16.
  CHECK_EQ(hs_cntl1({3, 3, 16, false}).value(), 16);
  // tess_use_shared: the divisor is the output vertex count alone: 64 / 1 = 64 patches; 64 * 192 / 256 = 48.
  CHECK_EQ(hs_cntl1({3, 1, 16, true}).value(), 48);
  // More outputs than inputs: 64 / 4 = 16 patches of 1 * 8 * 4 = 32 bytes: 2 units.
  CHECK_EQ(hs_cntl1({1, 4, 8, false}).value(), 2);
  // Memory-bound: 32 cp of 128 dwords is 16384 bytes, one patch, 64 units.
  CHECK_EQ(hs_cntl1({32, 32, 128, false}).value(), 64);
  CHECK(!hs_cntl1({32, 32, 129, false}).has_value());   // not even one patch fits
  CHECK(!hs_cntl1({0, 3, 16, false}).has_value());
  CHECK(!hs_cntl1({3, 0, 16, false}).has_value());
  CHECK(!hs_cntl1({3, 3, 0, false}).has_value());
  CHECK(!hs_cntl1({33, 3, 1, false}).has_value());
  CHECK(!hs_cntl1({0xffffffffu, 3, 0xffffffffu, false}).has_value());

  CHECK_EQ(gs_cntl1(10).value(), 10);
  CHECK_EQ(gs_cntl1(63).value(), 63);
  CHECK_EQ(gs_cntl1(64).value(), 63);
  CHECK_EQ(gs_cntl1(65).value(), 64);
  CHECK_EQ(gs_cntl1(1000).value(), 64);
  CHECK(!gs_cntl1(0).has_value());
}

void test_compute_registers() {
  const ChipInfo a650 = chip(0x06050002), a660 = chip(0x06060001), a730 = chip(0x07030001), a830 = chip(0x44050001),
                 a530 = chip(0x05030000);
  ComputeRegisters c;
  c.shared_bytes = 4096;   // SHARED_SIZE (4095) / 1024 = 3
  c.constlen = 160;        // CONSTANTRAMMODE 1 (> 128)
  c.work_group_id_regid = 0x00;
  c.local_id_regid = 0x04;
  // WGIDCONSTID r0.x, WGSIZE/WGOFFSET 0xfc, LOCALIDREGID r1.x.
  constexpr uint32_t kIds = 0x04fcfc00;

  RecordingSink s650;
  CHECK(write_compute_registers(a650, c, s650) == ProgramStatus::Ok);
  CHECK_WRITES(s650, {0xa9b1, 0x23, kAll}, {0xb997, kIds, kAll}, {0xb998, 0xfc, kAll});

  c.double_wave = true;
  RecordingSink s660;
  CHECK(write_compute_registers(a660, c, s660) == ProgramStatus::Ok);
  CHECK_WRITES(s660, {0xa9b1, 0x23, kAll}, {0xb997, kIds, kAll}, {0xb998, 0x2fc, kAll}, {0xa9c2, kIds, kAll}, {0xa9c3, 0x2fc, kAll},
               {0xb9d0, 0x23, kAll});

  RecordingSink s730;
  CHECK(write_compute_registers(a730, c, s730) == ProgramStatus::Ok);
  CHECK_WRITES(s730, {0xa9b1, 0x23, kAll}, {0xa9c2, kIds, kAll}, {0xa9c3, 0x1fc, kAll}, {0xa9db, 0x2fc, kAll}, {0xa9c6, 0, 1});

  // A830: no double wave size; THREAD128 is written for compute; constlen 512 (CONSTANTRAMMODE 3) exists from A7xx.
  CHECK(write_compute_registers(a830, c, s730) == ProgramStatus::NotSupported);
  c.double_wave = false;
  c.constlen = 512;
  RecordingSink s830;
  CHECK(write_compute_registers(a830, c, s830) == ProgramStatus::Ok);
  CHECK_WRITES(s830, {0xa9b1, 0x63, kAll}, {0xa9c2, kIds, kAll}, {0xa9c3, 0x1fc, kAll}, {0xa9db, 0x2fc, kAll});

  RecordingSink s;
  CHECK(write_compute_registers(a650, c, s) == ProgramStatus::FieldOverflow);   // 512 only from A7xx
  c.constlen = 160;
  CHECK(write_compute_registers(a530, c, s) == ProgramStatus::WrongGeneration);
  c.shared_bytes = 1u << 20;
  CHECK(write_compute_registers(a650, c, s) == ProgramStatus::FieldOverflow);
  c.shared_bytes = 0;
  c.work_group_id_regid = 0xbe;   // x, y, z would run into the shared file
  CHECK(write_compute_registers(a650, c, s) == ProgramStatus::BadArgument);
  c.work_group_id_regid = 0xbd;
  CHECK(write_compute_registers(a650, c, s) == ProgramStatus::Ok);
  c.local_id_regid = 0xf4;
  CHECK(write_compute_registers(a650, c, s) == ProgramStatus::BadArgument);
  c.local_id_regid = 0xfc;
  RecordingSink refusing;
  refusing.limit = 2;
  CHECK(write_compute_registers(a660, c, refusing) == ProgramStatus::SinkRefused);
}

void test_bindless() {
  const ChipInfo a650 = chip(0x06050002), a730 = chip(0x07030001), a530 = chip(0x05030000);
  RecordingSink s;
  CHECK(write_bindless_base(a650, true, 1, 0x1000, 3, s) == ProgramStatus::Ok);
  CHECK(write_bindless_base(a650, false, 0, 0x2340, 1, s) == ProgramStatus::Ok);
  CHECK_WRITES(s, {0xa9ea, 0x1003, kAll}, {0xa9eb, 0, kAll}, {0xb9c2, 0x1003, kAll}, {0xb9c3, 0, kAll}, {0xab10, 0x2341, kAll},
               {0xab11, 0, kAll}, {0xbb20, 0x2341, kAll}, {0xbb21, 0, kAll});
  RecordingSink s7;
  CHECK(write_bindless_base(a730, false, 7, 0x123456789c0ull, 3, s7) == ProgramStatus::Ok);
  CHECK_WRITES(s7, {0xab18, 0x456789c3, kAll}, {0xab19, 0x123, kAll});
  CHECK(write_bindless_base(a650, true, 5, 0x1000, 3, s) == ProgramStatus::BadArgument);   // 5 sets on A6xx
  CHECK(write_bindless_base(a730, true, 8, 0x1000, 3, s) == ProgramStatus::BadArgument);   // 8 later
  CHECK(write_bindless_base(a650, true, 0, 0x1020, 3, s) == ProgramStatus::Misaligned);
  CHECK(write_bindless_base(a650, true, 0, 0x1000, 4, s) == ProgramStatus::BadArgument);
  CHECK(write_bindless_base(a530, true, 0, 0x1000, 3, s) == ProgramStatus::WrongGeneration);
  RecordingSink refusing;
  refusing.limit = 3;
  CHECK(write_bindless_base(a650, true, 0, 0x1000, 3, refusing) == ProgramStatus::SinkRefused);
}

void test_load_state6_fields() {
  CHECK_EQ(load_state6_dword0(0x10, StateType6::Constants, StateSource6::Direct, 0xc, 4).value(), 0x01304010);
  CHECK_EQ(load_state6_dword0(0x3fff, StateType6::Uav, StateSource6::FromUbo, 0xf, 1023).value(), 0xffffffffu);
  CHECK(!load_state6_dword0(0x4000, StateType6::Shader, StateSource6::Direct, 0, 1).has_value());
  CHECK(!load_state6_dword0(0, StateType6::Shader, StateSource6::Direct, 0, 1024).has_value());
  CHECK(!load_state6_dword0(0, StateType6::Shader, StateSource6::Direct, 16, 1).has_value());
  CHECK(!load_state6_dword0(0, static_cast<StateType6>(4), StateSource6::Direct, 0, 1).has_value());
  CHECK(!load_state6_dword0(0, StateType6::Shader, static_cast<StateSource6>(4), 0, 1).has_value());
  CHECK_EQ(state_block6_shader(Stage::Vertex), 0x8);
  CHECK_EQ(state_block6_shader(Stage::Compute), 0xd);
  CHECK_EQ(state_block6_texture(Stage::Fragment), 0x4);
  CHECK_EQ(load_state6_opcode(Stage::Geometry), 0x32);
  CHECK_EQ(load_state6_opcode(Stage::Fragment), 0x34);
  CHECK_EQ(load_state6_opcode(Stage::Compute), 0x34);

  const UboDescriptor d = ubo_descriptor(0x123456780ull, 8).value();
  CHECK_EQ(d.dword0, 0x23456780);
  CHECK_EQ(d.dword1, 0x100001);
  CHECK_EQ(ubo_descriptor((1ull << 49) - 1, 0x7fff).value().dword1, 0xffffffffu);
  CHECK(!ubo_descriptor(1ull << 49, 1).has_value());
  CHECK(!ubo_descriptor(0, 1u << 15).has_value());
}

void test_shader_load() {
  const ChipInfo a650 = chip(0x06050002), a730 = chip(0x07030001), a830 = chip(0x44050001), a530 = chip(0x05030000);
  const uint32_t imm[10] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10};
  ShaderLoad load;
  load.stage = Stage::Vertex;
  load.code_address = 0x1000;
  load.instrlen = 2;
  load.constlen = 8;
  load.immediates_offset = 6;
  load.immediates = ArrayView<const uint32_t>(imm);   // 3 vec4 at c6-c8: c8 is past constlen and is cut
  load.const_offset = 0x100;
  load.const_data_vec4 = 4;
  load.const_data_ubo = 2;

  RecordingSink s;
  CHECK(write_shader_load(a650, load, s) == ProgramStatus::Ok);
  CHECK_EQ(s.packet_count, 3);
  CHECK(a650.instruction_cache_units >= 2);
  // 1: the preload: SB6_VS_SHADER, ST6_SHADER, SS6_INDIRECT, NUM_UNIT 2, the code address.
  CHECK_EQ(s.packets[0].opcode, 0x32);
  CHECK_EQ(s.packets[0].size, 3);
  CHECK_EQ(s.payload(0)[0], 0x00a20000);
  CHECK_EQ(s.payload(0)[1], 0x1000);
  CHECK_EQ(s.payload(0)[2], 0);
  // 2: the immediates: DST_OFF 6, ST6_CONSTANTS, SS6_DIRECT, NUM_UNIT 2, then 8 dwords.
  CHECK_EQ(s.packets[1].size, 11);
  CHECK_EQ(s.payload(1)[0], 0x00a04006);
  for (uint32_t i = 0; i < 8; ++i) CHECK_EQ(s.payload(1)[3 + i], i + 1);
  // 3: the UBO descriptor in slot 2: ST6_UBO, NUM_UNIT 1, the address 0x1100 and the size 4 << 17.
  CHECK_EQ(s.packets[2].size, 5);
  CHECK_EQ(s.payload(2)[0], 0x00608002);
  CHECK_EQ(s.payload(2)[3], 0x1100);
  CHECK_EQ(s.payload(2)[4], 0x80000);

  // The preload is cut at the instruction cache size.
  ShaderLoad longer = load;
  longer.instrlen = 1000;
  RecordingSink sl;
  CHECK(write_shader_load(a650, longer, sl) == ProgramStatus::Ok);
  CHECK_EQ(sl.payload(0)[0] >> 22, a650.instruction_cache_units);

  // A7xx: no preload. Fragment shaders go through CP_LOAD_STATE6_FRAG; a short last vec4 is padded.
  ShaderLoad fs = load;
  fs.stage = Stage::Fragment;
  fs.constlen = 16;
  RecordingSink s7;
  CHECK(write_shader_load(a730, fs, s7) == ProgramStatus::Ok);
  CHECK_EQ(s7.packet_count, 2);
  CHECK_EQ(s7.packets[0].opcode, 0x34);
  CHECK_EQ(s7.packets[0].size, 15);
  CHECK_EQ(s7.payload(0)[0], 0x00f04006);   // NUM_UNIT 3, SB6_FS_SHADER
  CHECK_EQ(s7.payload(0)[3 + 9], 10);
  CHECK_EQ(s7.payload(0)[3 + 10], 0);
  CHECK_EQ(s7.payload(0)[3 + 11], 0);

  // A830 (and A7xx gen3): the preamble loads its constants; immediates here are refused, the UBO descriptor still goes.
  RecordingSink s8;
  CHECK(write_shader_load(a830, load, s8) == ProgramStatus::NotSupported);
  ShaderLoad bare = load;
  bare.immediates = ArrayView<const uint32_t>();
  CHECK(write_shader_load(a830, bare, s8) == ProgramStatus::Ok);
  CHECK_EQ(s8.packet_count, 1);
  CHECK_EQ(s8.payload(0)[0], 0x00608002);

  // Constants entirely above constlen load nothing.
  ShaderLoad above = load;
  above.immediates_offset = 8;
  above.const_data_vec4 = 0;
  RecordingSink sa;
  CHECK(write_shader_load(a730, above, sa) == ProgramStatus::Ok);
  CHECK_EQ(sa.packet_count, 0);

  RecordingSink f;
  CHECK(write_shader_load(a530, load, f) == ProgramStatus::WrongGeneration);
  ShaderLoad bad = load;
  bad.instrlen = 0;
  CHECK(write_shader_load(a650, bad, f) == ProgramStatus::BadArgument);
  bad = load;
  bad.code_address = 0x1040;
  CHECK(write_shader_load(a650, bad, f) == ProgramStatus::Misaligned);
  bad = load;
  bad.const_offset = 0x108;
  CHECK(write_shader_load(a650, bad, f) == ProgramStatus::Misaligned);
  bad = load;
  bad.const_data_vec4 = 1u << 15;
  CHECK(write_shader_load(a650, bad, f) == ProgramStatus::FieldOverflow);
  bad = load;
  bad.code_address = 0xffffffffffffff80ull;
  CHECK(write_shader_load(a730, bad, f) == ProgramStatus::Misaligned);   // the constant data address wraps
  for (uint32_t limit = 0; limit < 3; ++limit) {
    RecordingSink refusing;
    refusing.limit = limit;
    CHECK(write_shader_load(a650, load, refusing) == ProgramStatus::SinkRefused);
  }
}

void test_constants_chunks() {
  const ChipInfo a650 = chip(0x06050002), a530 = chip(0x05030000);
  uint32_t data[160];
  for (uint32_t i = 0; i < 160; ++i) data[i] = i;
  RecordingSink s;
  CHECK(write_constants(a650, Stage::Compute, 4, 256, ArrayView<const uint32_t>(data), s) == ProgramStatus::Ok);
  // 40 vec4: packets of 32 and 8, at c4 and c36.
  CHECK_EQ(s.packet_count, 2);
  CHECK_EQ(s.payload(0)[0], 4u | (1u << 14) | (0xdu << 18) | (32u << 22));
  CHECK_EQ(s.payload(1)[0], 36u | (1u << 14) | (0xdu << 18) | (8u << 22));
  CHECK_EQ(s.payload(1)[3], 128);
  CHECK_EQ(s.payload(1)[3 + 31], 159);
  CHECK(write_constants(a650, Stage::Compute, 0x4000, 0x5000, ArrayView<const uint32_t>(data), s) == ProgramStatus::FieldOverflow);
  CHECK(write_constants(a530, Stage::Compute, 0, 16, ArrayView<const uint32_t>(data), s) == ProgramStatus::WrongGeneration);
  CHECK(write_constants(a650, static_cast<Stage>(9), 0, 16, ArrayView<const uint32_t>(data), s) == ProgramStatus::BadArgument);
}

void test_shared_constants() {
  const ChipInfo a650 = chip(0x06050002), a730 = chip(0x07030001);
  const uint32_t values[4] = {0x11, 0x22, 0x33, 0x44};
  RecordingSink g;
  CHECK(write_shared_constants(a650, false, 16, ArrayView<const uint32_t>(values), g) == ProgramStatus::Ok);
  CHECK_WRITES(g, {0xbb08, 0x100, kAll}, {0xbb11, 1, kAll}, {0xab00, 8, 8});
  CHECK_EQ(g.packet_count, 1);
  CHECK_EQ(g.packets[0].opcode, 0x36);
  CHECK_EQ(g.packets[0].size, 7);
  CHECK_EQ(g.payload(0)[0], 0x01384010);   // DST_OFF 16, ST6_CONSTANTS, SB6_UAV, NUM_UNIT 4 (dwords)
  CHECK_EQ(g.payload(0)[6], 0x44);
  RecordingSink c;
  CHECK(write_shared_constants(a650, true, 0, ArrayView<const uint32_t>(values), c) == ProgramStatus::Ok);
  CHECK_EQ(c.writes[0].value, 0x80000);
  CHECK_EQ(c.packets[0].opcode, 0x34);
  CHECK_EQ(c.payload(0)[0], 0x01388000);   // ST6_UBO for compute
  const uint32_t many[17] = {};
  CHECK(write_shared_constants(a730, false, 0, ArrayView<const uint32_t>(values), c) == ProgramStatus::NotSupported);
  CHECK(write_shared_constants(a650, false, 8, ArrayView<const uint32_t>(values), c) == ProgramStatus::BadArgument);
  CHECK(write_shared_constants(a650, false, 0, ArrayView<const uint32_t>(), c) == ProgramStatus::BadArgument);
  CHECK(write_shared_constants(a650, false, 16, ArrayView<const uint32_t>(many), c) == ProgramStatus::FieldOverflow);
  CHECK(write_shared_constants(a650, false, 32, ArrayView<const uint32_t>(values), c) == ProgramStatus::FieldOverflow);
  RecordingSink refusing;
  refusing.limit = 3;
  CHECK(write_shared_constants(a650, false, 0, ArrayView<const uint32_t>(values), refusing) == ProgramStatus::SinkRefused);
}

void test_a7xx_constant_registers() {
  const ChipInfo a650 = chip(0x06050002), a730 = chip(0x07030001), a750 = chip(0x43051401), a830 = chip(0x44050000);
  const uint32_t values[3] = {0xa, 0xb, 0xc};
  // A7xx: SP_SHARED_CONSTANT_GFX from 0xab40, 64 dwords.
  RecordingSink s7;
  CHECK(write_shared_constant_store(a730, 61, ArrayView<const uint32_t>(values), s7) == ProgramStatus::Ok);
  CHECK_WRITES(s7, {0xab7d, 0xa, kAll}, {0xab7e, 0xb, kAll}, {0xab7f, 0xc, kAll});
  CHECK(write_shared_constant_store(a730, 62, ArrayView<const uint32_t>(values), s7) == ProgramStatus::FieldOverflow);
  CHECK(write_shared_constant_store(a730, 64, ArrayView<const uint32_t>(values), s7) == ProgramStatus::FieldOverflow);
  CHECK(write_shared_constant_store(a730, 0xffffffffu, ArrayView<const uint32_t>(values), s7) == ProgramStatus::FieldOverflow);
  CHECK(write_shared_constant_store(a730, 0, ArrayView<const uint32_t>(), s7) == ProgramStatus::BadArgument);
  // A8xx: from 0xab30, 128 dwords.
  RecordingSink s8;
  CHECK(write_shared_constant_store(a830, 125, ArrayView<const uint32_t>(values), s8) == ProgramStatus::Ok);
  CHECK_WRITES(s8, {0xabad, 0xa, kAll}, {0xabae, 0xb, kAll}, {0xabaf, 0xc, kAll});
  CHECK(write_shared_constant_store(a830, 126, ArrayView<const uint32_t>(values), s8) == ProgramStatus::FieldOverflow);
  CHECK(write_shared_constant_store(a650, 0, ArrayView<const uint32_t>(values), s8) == ProgramStatus::NotSupported);
  RecordingSink refusing;
  refusing.limit = 1;
  CHECK(write_shared_constant_store(a730, 0, ArrayView<const uint32_t>(values), refusing) == ProgramStatus::SinkRefused);

  // SP_MODE_CNTL.CONSTANT_DEMOTION_ENABLE: bit 0 of 0xab00, field only.
  RecordingSink d;
  CHECK(write_constant_demotion(a650, true, d) == ProgramStatus::Ok);
  CHECK(write_constant_demotion(a830, false, d) == ProgramStatus::Ok);
  CHECK_WRITES(d, {0xab00, 1, 1}, {0xab00, 0, 1});
  CHECK(write_constant_demotion(chip(0x05030000), true, d) == ProgramStatus::WrongGeneration);
  RecordingSink refusing_d;
  refusing_d.limit = 0;
  CHECK(write_constant_demotion(a650, true, refusing_d) == ProgramStatus::SinkRefused);

  // alias.rt: SP_PS_OUTPUT_CONST_CNTL (0xaa02) ENABLED and SP_PS_OUTPUT_CONST_MASK (0xaa03) RTn at bits 4n+3:4n.
  const uint8_t masks[8] = {0x1, 0, 0xf, 0, 0, 0, 0, 0x8};
  RecordingSink a;
  CHECK(write_output_const_alias(a750, masks, a) == ProgramStatus::Ok);
  CHECK_WRITES(a, {0xaa02, 1, kAll}, {0xaa03, 0x80000f01, kAll});
  const uint8_t none[8] = {};
  RecordingSink n;
  CHECK(write_output_const_alias(a830, none, n) == ProgramStatus::Ok);
  CHECK_WRITES(n, {0xaa02, 0, kAll}, {0xaa03, 0, kAll});
  const uint8_t wide[8] = {0, 0, 0, 0x10, 0, 0, 0, 0};
  CHECK(write_output_const_alias(a750, wide, n) == ProgramStatus::FieldOverflow);
  CHECK(write_output_const_alias(chip(0x43050a01), masks, n) == ProgramStatus::NotSupported);   // A740: gen2, no alias.rt
  RecordingSink refusing_a;
  refusing_a.limit = 1;
  CHECK(write_output_const_alias(a750, masks, refusing_a) == ProgramStatus::SinkRefused);
}

void test_legacy_load() {
  const ChipInfo a320 = chip(0x03020000), a430 = chip(0x04030000), a530 = chip(0x05030000), a650 = chip(0x06050002);
  RecordingSink s5;
  CHECK(write_legacy_shader_load(a530, Stage::Vertex, 0x100000020ull, 3, s5) == ProgramStatus::Ok);
  CHECK_EQ(s5.packets[0].opcode, 0x30);
  CHECK_EQ(s5.packets[0].size, 3);
  CHECK_EQ(s5.payload(0)[0], 0x00e20000);   // SS4_INDIRECT, SB4_VS_SHADER, NUM_UNIT 3
  CHECK_EQ(s5.payload(0)[1], 0x20);         // ST4_SHADER in the low bits
  CHECK_EQ(s5.payload(0)[2], 1);
  RecordingSink s4;
  CHECK(write_legacy_shader_load(a430, Stage::Compute, 0x2000, 1, s4) == ProgramStatus::Ok);
  CHECK_EQ(s4.packets[0].size, 2);          // no high address dword on A4xx
  CHECK_EQ(s4.payload(0)[0], 0x00760000);   // SB4_CS_SHADER 0xd
  CHECK(write_legacy_shader_load(a430, Stage::Compute, 0x100000000ull, 1, s4) == ProgramStatus::FieldOverflow);
  RecordingSink s3;
  CHECK(write_legacy_shader_load(a320, Stage::Fragment, 0x2000, 1, s3) == ProgramStatus::Ok);
  CHECK_EQ(s3.payload(0)[0], 0x00740000);   // SS_INDIRECT 4, SB_FRAG_SHADER 6, NUM_UNIT 1
  CHECK_EQ(s3.payload(0)[1], 0x2000);
  CHECK(write_legacy_shader_load(a320, Stage::Vertex, 0x2000, 1, s3) == ProgramStatus::Ok);
  CHECK_EQ(s3.payload(1)[0], 0x00640000);   // SS_INDIRECT 4, SB_VERT_SHADER 4, NUM_UNIT 1
  CHECK(write_legacy_shader_load(a320, Stage::Hull, 0x2000, 1, s3) == ProgramStatus::BadArgument);
  CHECK(write_legacy_shader_load(a650, Stage::Vertex, 0x2000, 1, s3) == ProgramStatus::WrongGeneration);
  CHECK(write_legacy_shader_load(a530, Stage::Vertex, 0x2010, 1, s3) == ProgramStatus::Misaligned);
  CHECK(write_legacy_shader_load(a530, Stage::Vertex, 0x2000, 0, s3) == ProgramStatus::BadArgument);
  CHECK(write_legacy_shader_load(a530, Stage::Vertex, 0x2000, 1024, s3) == ProgramStatus::FieldOverflow);
  RecordingSink refusing;
  refusing.limit = 0;
  CHECK(write_legacy_shader_load(a530, Stage::Vertex, 0x2000, 1, refusing) == ProgramStatus::SinkRefused);
  CHECK(program_status_name(ProgramStatus::SinkRefused)[0] == 's');
  CHECK(program_status_name(static_cast<ProgramStatus>(99))[0] == 'u');
}

}  // namespace

int main() {
  test_stage_program();
  test_cntl0_stages();
  test_stage_program_failures();
  test_local_memory();
  test_compute_registers();
  test_bindless();
  test_load_state6_fields();
  test_shader_load();
  test_constants_chunks();
  test_shared_constants();
  test_a7xx_constant_registers();
  test_legacy_load();
  if (g_failed) {
    printf("AdrenoIr3ProgramTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoIr3ProgramTest: all passed\n");
  return 0;
}
