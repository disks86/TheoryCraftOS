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

// The PowerVR Rogue PDS (PowerVrRogue/PvrRoguePds, the generated PvrRoguePdsIsa.hpp): every instruction form against words worked out by hand
// from the packing table of PowerVrRogue.PdsIsa.md (both DOUT forms, CMP immediate and register); the operand classes (bank, range, 64-bit
// operands on even registers) and field limits refusing bad values; the DOUT source words; then each program run in the PDS model
// (tests/FakePvrRoguePds.hpp): kick_usc, pixel_event, pixel_event_eor, compute with and without a base workgroup, vertex with per-vertex,
// per-instance and divided attributes, data upload (DMA and words) and set_view_index; patching the data segment; the builder's limits
// (constants, temporaries, code) and that a failed build leaves an empty program; random operands round-tripped through the model's decoder.
#include <stdint.h>
#include <stdio.h>
#include <random>
#include "FakePvrRoguePds.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRoguePds.hpp"

using namespace hardware;
using namespace hardware::pvr_rogue;
using pds_isa::Cop;
using pds_isa::Dstdout;
using pds_isa::Lop;
using pds_isa::Pred;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

// The word by reference: it is read after the encoder has run.
uint32_t enc(PdsStatus status, const uint32_t& word) { return status == PdsStatus::Ok ? word : 0xBAD0BAD0u; }

void test_instruction_words() {
  uint32_t w = 0;
  CHECK(enc(pds_encode_simple(PdsSimpleOp::Halt, false, &w), w) == 0xD3000000u);
  CHECK(enc(pds_encode_simple(PdsSimpleOp::Halt, true, &w), w) == 0xDB000000u);
  CHECK(enc(pds_encode_simple(PdsSimpleOp::Nop, false, &w), w) == 0xD7800000u);
  CHECK(enc(pds_encode_simple(PdsSimpleOp::Wdf, false, &w), w) == 0xD1000000u);
  CHECK(enc(pds_encode_simple(PdsSimpleOp::Lock, false, &w), w) == 0xD2000000u);
  CHECK(enc(pds_encode_simple(PdsSimpleOp::Release, false, &w), w) == 0xD2800000u);
  CHECK(enc(pds_encode_limm(pds_temp(3), 0x1234, true, false, &w), w) == 0xD18C48D2u);
  CHECK(enc(pds_encode_add32(pds_temp(5), pds_ptemp(2), pds_const(7), true, false, false, &w), w) == 0x913081C5u);
  CHECK(enc(pds_encode_add64(pds_ptemp(2), pds_const(0), pds_temp(0), false, false, false, &w), w) == 0x80000811u);
  CHECK(enc(pds_encode_mad(pds_temp(2), pds_const(1), pds_temp(0), pds_ptemp(0), true, false, false, &w), w) == 0x200C0601u);
  CHECK(enc(pds_encode_sftlp32(pds_temp(2), pds_temp(1), pds_const(5), Lop::kOr, 4, true, false, &w), w) == 0x53082882u);
  CHECK(enc(pds_encode_cmpi(pds_temp(4), 0x10, Cop::kNe, false, &w), w) == 0xB7880040u);
  CHECK(enc(pds_encode_cmp(pds_temp(4), pds_const(6), Cop::kEq, false, &w), w) == 0xB108000Cu);
  CHECK(enc(pds_encode_bra(Pred::kIf0, true, Pred::kIf1, 5, &w), w) == 0xC1900005u);
  CHECK(enc(pds_encode_idiv(pds_temp(0), pds_ptemp(1), pds_const(3), false, &w), w) == 0xD4B040C0u);
  CHECK(enc(pds_encode_stmc(0x13, false, &w), w) == 0xD3800013u);
  CHECK(enc(pds_encode_ld(pds_const(2), false, &w), w) == 0xD0000001u);
  CHECK(enc(pds_encode_st(pds_const(2), false, &w), w) == 0xD0800001u);
  CHECK(enc(pds_encode_ddmad(pds_ptemp(0), pds_temp(1), pds_const(2), pds_const(4), false, false, &w), w) == 0xE3002042u);
  // DOUT: the two-source form (23:16 src1, 14:8 src0) and, on DOUT_EXT cores, the three-source form (24:18 src2, 17:10 src1, 9:3 src0).
  PdsDout dout;
  dout.dst = Dstdout::kW;
  dout.src0 = pds_const(4);
  dout.src1 = pds_const(9);
  dout.src2 = pds_const(6);
  dout.end = true;
  CHECK(enc(pds_encode_dout(PdsTarget{false}, dout, &w), w) == 0xF4090201u);
  CHECK(enc(pds_encode_dout(PdsTarget{true}, dout, &w), w) == 0xF40C2411u);
  // STM: 28 cc_global_ovf .. 24:23 so, then four operands.
  PdsStmFlags flags;
  flags.so = 3;
  flags.test = true;
  CHECK(enc(pds_encode_stm(flags, pds_temp(0), pds_ptemp(0), pds_const(1), pds_temp(2), &w), w) ==
        (0x3u << 29 | 1u << 25 | 3u << 23 | 0u << 18 | 0x10u << 13 | 1u << 5 | 1u));
  CHECK(enc(pds_encode_stmp(flags, pds_const(2), pds_temp(2), pds_ptemp(0), &w), w) ==
        (0xDu << 28 | 1u << 27 | 8u << 23 | 3u << 18 | 1u << 11 | 1u << 7 | 0x60u));
  CHECK(enc(pds_encode_aa(pds_temp(0), pds_ptemp(3), false, &w), w) == (0xDu << 28 | 0xAu << 23 | 0xC3u << 7 | 0x40u));
  CHECK(enc(pds_encode_pol(pds_temp(0), pds_ptemp(3), false, &w), w) == (0xDu << 28 | 0xCu << 23 | 0xC3u << 7 | 0x40u));
  CHECK(enc(pds_encode_idf(pds_ptemp(2), false, &w), w) == (0xDu << 28 | 0xBu << 23 | 0x61u));
  CHECK(enc(pds_encode_sftlp64(pds_ptemp(0), pds_temp(0), pds_temp(2), Lop::kXor, 0x81, false, true, &w), w) ==
        (0xAu << 28 | 1u << 27 | 4u << 24 | 0u << 18 | 1u << 13 | 0x81u << 5 | 0x10u));
}

void test_operand_and_field_limits() {
  uint32_t w = 0x55;
  uint32_t code = 0;
  // 64-bit operands name an even register.
  CHECK(!pds_operand_code(pds_isa::Ddmad::src2, pds_const(3), &code));
  CHECK(pds_operand_code(pds_isa::Ddmad::src2, pds_const(126), &code) && code == 63);
  CHECK(!pds_operand_code(pds_isa::Ddmad::src2, pds_const(128), &code));
  // Banks outside the class: a PTEMP as LIMM's destination, a TEMP as DDMAD's constant control word.
  CHECK(pds_encode_limm(pds_ptemp(0), 1, false, false, &w) == PdsStatus::Invalid);
  CHECK(pds_encode_ddmad(pds_ptemp(0), pds_temp(1), pds_const(2), pds_temp(4), false, false, &w) == PdsStatus::Invalid);
  CHECK(pds_encode_ddmad(pds_ptemp(0), pds_const(1), pds_const(2), pds_const(4), false, false, &w) == PdsStatus::Invalid);
  // Ranges: CONST32 0..127, TEMP32 0..31, PTEMP32 0..31, TEMP64 pairs 0..15.
  CHECK(pds_encode_add32(pds_temp(0), pds_const(127), pds_temp(31), false, false, false, &w) == PdsStatus::Ok);
  CHECK(pds_encode_add32(pds_temp(0), pds_const(128), pds_temp(0), false, false, false, &w) == PdsStatus::Invalid);
  CHECK(pds_encode_add32(pds_temp(32), pds_const(0), pds_temp(0), false, false, false, &w) == PdsStatus::Invalid);
  CHECK(pds_encode_add32(pds_ptemp(31), pds_const(0), pds_ptemp(31), false, false, false, &w) == PdsStatus::Ok);
  CHECK(pds_encode_add32(pds_ptemp(32), pds_const(0), pds_temp(0), false, false, false, &w) == PdsStatus::Invalid);
  CHECK(pds_encode_add64(pds_temp(30), pds_const(0), pds_const(0), false, false, false, &w) == PdsStatus::Ok);
  CHECK(pds_encode_add64(pds_temp(32), pds_const(0), pds_const(0), false, false, false, &w) == PdsStatus::Invalid);
  // Raw fields.
  CHECK(pds_encode_limm(pds_temp(0), 0x10000, false, false, &w) == PdsStatus::Invalid);
  CHECK(pds_encode_bra(Pred::kP0, false, Pred::kKeep, 1u << 19, &w) == PdsStatus::Invalid);
  CHECK(pds_encode_cmpi(pds_temp(0), 0x10000, Cop::kEq, false, &w) == PdsStatus::Invalid);
  CHECK(pds_encode_stmc(0x20, false, &w) == PdsStatus::Invalid);
  CHECK(pds_encode_sftlp32(pds_temp(0), pds_temp(0), pds_const(0), Lop::kNone, 64, false, false, &w) == PdsStatus::Invalid);
  PdsStmFlags flags;
  flags.so = 4;
  CHECK(pds_encode_stm(flags, pds_temp(0), pds_temp(0), pds_const(0), pds_temp(0), &w) == PdsStatus::Invalid);
  // DOUT_EXT's src2 must be a valid operand too; the two-source form ignores it.
  PdsDout dout;
  dout.src2 = pds_const(3);
  CHECK(pds_encode_dout(PdsTarget{true}, dout, &w) == PdsStatus::Invalid);
  CHECK(pds_encode_dout(PdsTarget{false}, dout, &w) == PdsStatus::Ok);
  // Nothing is written on failure.
  w = 0x1234;
  CHECK(pds_encode_limm(pds_ptemp(0), 1, false, false, &w) == PdsStatus::Invalid && w == 0x1234);
}

void test_source_words() {
  PdsUscTask task;
  task.usc_offset = 0x1000;
  task.temps = 5;   // two blocks of four
  task.sample_rate = pds_isa::DoutuSampleRate::kFull;
  task.dual_phase = true;
  uint64_t v = 0;
  CHECK(pds_doutu_word(task, &v) == PdsStatus::Ok);
  CHECK(v == (0x1000ull | 2ull << 35 | 2ull << 33 | 1ull << 41));
  task.temps = 252;
  CHECK(pds_doutu_word(task, &v) == PdsStatus::Ok && ((v >> 35) & 0x3F) == 63);
  task.temps = 253;   // 64 blocks: does not fit the 6-bit field
  CHECK(pds_doutu_word(task, &v) == PdsStatus::Invalid);
  task.temps = 0;
  task.usc_offset = 0x1002;
  CHECK(pds_doutu_word(task, &v) == PdsStatus::Invalid);
  task.usc_offset = 0x1'0000'0000ull;   // 30-bit exe_off: below 4 GiB
  CHECK(pds_doutu_word(task, &v) == PdsStatus::Invalid);
  task.usc_offset = 0xFFFF'FFFCull;
  CHECK(pds_doutu_word(task, &v) == PdsStatus::Ok && (v & 0xFFFFFFFFu) == 0xFFFFFFFCu);
  task.sample_rate = static_cast<pds_isa::DoutuSampleRate>(3);
  CHECK(pds_doutu_word(task, &v) == PdsStatus::Invalid);

  uint32_t c = 0;
  CHECK(pds_doutw_control(PdsStore::Common, 6, PdsWordPart::All64, true, &c) == PdsStatus::Ok && c == 0x9000C002u);
  CHECK(pds_doutw_control(PdsStore::Unified, 8191, PdsWordPart::Lower, false, &c) == PdsStatus::Ok && c == (8191u << 13));
  CHECK(pds_doutw_control(PdsStore::Unified, 8191, PdsWordPart::All64, false, &c) == PdsStatus::Invalid);
  CHECK(pds_doutw_control(PdsStore::Unified, 8192, PdsWordPart::Upper, false, &c) == PdsStatus::Invalid);

  uint64_t s0 = 0;
  uint32_t s1 = 0;
  CHECK(pds_doutd_words(0xAB'0000'0100ull, PdsStore::Unified, 4, 16, true, &s0, &s1) == PdsStatus::Ok);
  CHECK(s0 == 0xAB'0000'0100ull && s1 == (1u << 31 | 4u << 13 | 16u));
  CHECK(pds_doutd_words(0x102, PdsStore::Unified, 0, 1, false, &s0, &s1) == PdsStatus::Invalid);
  CHECK(pds_doutd_words(1ull << 40, PdsStore::Unified, 0, 1, false, &s0, &s1) == PdsStatus::Invalid);
  CHECK(pds_doutd_words(0x100, PdsStore::Unified, 0, 0, false, &s0, &s1) == PdsStatus::Invalid);
  CHECK(pds_doutd_words(0x100, PdsStore::Unified, 8190, 3, false, &s0, &s1) == PdsStatus::Invalid);
  CHECK(pds_doutd_words(0x100, PdsStore::Common, 0, 4096, false, &s0, &s1) == PdsStatus::Invalid);   // bsize 12 bits

  CHECK(pds_ddmad_control(PdsStore::Common, 3, 4, true, &s0) == PdsStatus::Ok && s0 == (1ull << 31 | 1ull << 28 | 3ull << 13 | 4ull));
  CHECK(pds_ddmad_control(PdsStore::Common, 3, 0, true, &s0) == PdsStatus::Invalid);
}

PdsUscTask usc_task(uint64_t offset, uint32_t temps) {
  PdsUscTask task;
  task.usc_offset = offset;
  task.temps = temps;
  return task;
}

fakepvr::FakePds model_for(const PdsProgram& p, bool ext = false) {
  fakepvr::FakePds m;
  m.dout_ext = ext;
  for (uint32_t i = 0; i < p.data_words; ++i) m.constants[i] = p.data[i];
  return m;
}

void test_kick_and_pixel_event() {
  for (bool ext : {false, true}) {
    PdsProgram p;
    CHECK(pds_build_kick_usc(PdsTarget{ext}, usc_task(0x4000, 8), &p) == PdsStatus::Ok);
    CHECK(p.code_words == 2 && p.code[1] == 0xD3000000u);   // DOUTU, HALT
    CHECK(p.data_words == 2 && p.data_bytes() == 16 && p.temps == 0 && p.temp_bytes() == 0);
    fakepvr::FakePds m = model_for(p, ext);
    CHECK(m.run(p.code, p.code_words) == fakepvr::FakePds::Result::Halted);
    uint64_t expected = 0;
    CHECK(pds_doutu_word(usc_task(0x4000, 8), &expected) == PdsStatus::Ok);
    CHECK(m.doutu.size() == 1 && m.doutu[0] == expected && !m.doutu_end);

    // The end-of-tile program: three PBE words to the common store, then DOUTU with END.
    PdsPixelEvent event;
    event.emit_words[0] = 0x1111'2222'3333'4444ull;
    event.emit_words[1] = 0x5555'6666'7777'8888ull;
    event.emit_words[2] = 0x9999'AAAA'BBBB'CCCCull;
    event.emit_count = 3;
    event.common_offset = 10;
    event.task = usc_task(0x8000, 4);
    CHECK(pds_build_pixel_event(PdsTarget{ext}, event, &p) == PdsStatus::Ok);
    CHECK(p.code_words == 5 && p.code[4] == 0xD3000000u);
    m = model_for(p, ext);
    CHECK(m.run(p.code, p.code_words) == fakepvr::FakePds::Result::Ended);
    for (uint32_t i = 0; i < 3; ++i) {
      CHECK(m.common[10 + 2 * i] == uint32_t(event.emit_words[i]) && m.common[11 + 2 * i] == uint32_t(event.emit_words[i] >> 32));
    }
    CHECK(m.common[16] == 0xCDCDCDCDu && m.common[9] == 0xCDCDCDCDu);
    CHECK(m.data_writes == 3 && m.last_issue_count == 1 && m.last_issue_on_final);
    CHECK(m.doutu.size() == 1 && m.doutu_end);

    CHECK(pds_build_pixel_event_eor(PdsTarget{ext}, usc_task(0x8000, 4), &p) == PdsStatus::Ok);
    CHECK(p.code_words == 2);
    m = model_for(p, ext);
    CHECK(m.run(p.code, p.code_words) == fakepvr::FakePds::Result::Ended && m.doutu_end && m.data_writes == 0);
  }
  PdsProgram p;
  PdsPixelEvent event;
  event.emit_count = 0;
  CHECK(pds_build_pixel_event(PdsTarget{}, event, &p) == PdsStatus::Invalid && p.code_words == 0 && p.data_words == 0);
  event.emit_count = kPdsMaxEmitWords + 1;
  CHECK(pds_build_pixel_event(PdsTarget{}, event, &p) == PdsStatus::Invalid);
  event.emit_count = 1;
  event.common_offset = 8191;   // a 64-bit write needs two registers
  CHECK(pds_build_pixel_event(PdsTarget{}, event, &p) == PdsStatus::Invalid);
  CHECK(pds_build_kick_usc(PdsTarget{}, usc_task(0x4002, 0), &p) == PdsStatus::Invalid && p.code_words == 0);
}

void test_compute() {
  PdsCompute c;
  c.workgroup_id_reg = 0;
  c.local_id_reg = 3;
  c.workgroup_count_reg = 20;
  c.workgroup_count[0] = 7;
  c.workgroup_count[1] = 8;
  c.workgroup_count[2] = 9;
  c.task = usc_task(0x100, 12);
  PdsProgram p;
  CHECK(pds_build_compute(PdsTarget{}, c, &p) == PdsStatus::Ok);
  fakepvr::FakePds m = model_for(p);
  m.ptemps[0] = 11;           // WGID_X
  m.ptemps[1] = 12;           // WGID_Y
  m.ptemps[2] = 0x00030201;   // LID_XYZ
  m.ptemps[3] = 13;           // WGID_Z
  CHECK(m.run(p.code, p.code_words) == fakepvr::FakePds::Result::Halted);
  CHECK(m.unified[0] == 11 && m.unified[1] == 12 && m.unified[2] == 13 && m.unified[3] == 0x00030201);
  CHECK(m.common[20] == 7 && m.common[21] == 8 && m.common[22] == 9 && m.common[23] == 0xCDCDCDCDu);
  CHECK(m.data_writes == 5 && m.last_issue_count == 1 && m.last_issue_on_final && m.doutu.size() == 1);

  // With a base workgroup the IDs go through temporaries.
  c.base_workgroup = true;
  c.base_workgroup_id[0] = 100;
  c.base_workgroup_id[1] = 200;
  c.base_workgroup_id[2] = 300;
  CHECK(pds_build_compute(PdsTarget{}, c, &p) == PdsStatus::Ok);
  CHECK(p.temps == 4 && p.temp_bytes() == 16);
  m = model_for(p);
  m.ptemps[0] = 1;
  m.ptemps[1] = 2;
  m.ptemps[2] = 0x55;
  m.ptemps[3] = 3;
  CHECK(m.run(p.code, p.code_words) == fakepvr::FakePds::Result::Halted);
  CHECK(m.unified[0] == 101 && m.unified[1] == 202 && m.unified[2] == 303 && m.unified[3] == 0x55);

  // Only the kick.
  PdsCompute bare;
  bare.task = usc_task(0x200, 0);
  CHECK(pds_build_compute(PdsTarget{}, bare, &p) == PdsStatus::Ok && p.code_words == 2);
  // A workgroup count of 0, a register past the store.
  c.workgroup_count[1] = 0;
  CHECK(pds_build_compute(PdsTarget{}, c, &p) == PdsStatus::Invalid && p.code_words == 0);
  c.workgroup_count[1] = 1;
  c.workgroup_count_reg = 8190;
  CHECK(pds_build_compute(PdsTarget{}, c, &p) == PdsStatus::Invalid);
}

void test_vertex() {
  PdsVertex v;
  v.attribute_count = 4;
  v.attributes[0] = PdsVertexAttribute{0x10000, 16, 4, 0, false, 1};    // per vertex, 4 dwords
  v.attributes[1] = PdsVertexAttribute{0x20000, 8, 2, 4, true, 1};      // per instance
  v.attributes[2] = PdsVertexAttribute{0x30000, 16, 1, 6, true, 3};     // per instance, divisor 3 (shares the stride 16)
  v.attributes[3] = PdsVertexAttribute{0x40000, 4, 1, 7, true, 0};      // divisor 0: element 0
  v.vertex_id_reg = 8;
  v.instance_id_reg = 9;
  v.task = usc_task(0x3000, 10);
  PdsProgram p;
  CHECK(pds_build_vertex(PdsTarget{}, v, &p) == PdsStatus::Ok);
  CHECK(p.temps == 4);   // strides 16, 8, 4 and the divided index
  fakepvr::FakePds m = model_for(p);
  const uint32_t vertex = 5, instance = 7;
  m.ptemps[0] = vertex;
  m.ptemps[1] = instance;
  for (uint32_t k = 0; k < 4; ++k) m.memory[0x10000 + 16 * vertex + 4 * k] = 0xA000 + k;
  for (uint32_t k = 0; k < 2; ++k) m.memory[0x20000 + 8 * instance + 4 * k] = 0xB000 + k;
  m.memory[0x30000 + 16 * (instance / 3)] = 0xC000;
  m.memory[0x40000] = 0xD000;
  CHECK(m.run(p.code, p.code_words) == fakepvr::FakePds::Result::Halted);
  CHECK(m.unified[0] == 0xA000 && m.unified[3] == 0xA003 && m.unified[4] == 0xB000 && m.unified[5] == 0xB001);
  CHECK(m.unified[6] == 0xC000 && m.unified[7] == 0xD000 && m.unified[8] == vertex && m.unified[9] == instance);
  CHECK(m.data_writes == 5 && m.last_issue_count == 1 && m.last_issue_on_final && m.doutu.size() == 1);

  // Separate index registers.
  v.instance_id_reg = 12;
  CHECK(pds_build_vertex(PdsTarget{}, v, &p) == PdsStatus::Ok);
  m = model_for(p);
  m.ptemps[0] = vertex;
  m.ptemps[1] = instance;
  m.memory = {};
  for (uint32_t k = 0; k < 4; ++k) m.memory[0x10000 + 16 * vertex + 4 * k] = k;
  for (uint32_t k = 0; k < 2; ++k) m.memory[0x20000 + 8 * instance + 4 * k] = k;
  m.memory[0x30000 + 16 * (instance / 3)] = 1;
  m.memory[0x40000] = 2;
  CHECK(m.run(p.code, p.code_words) == fakepvr::FakePds::Result::Halted);
  CHECK(m.unified[8] == vertex && m.unified[12] == instance && m.unified[9] == 0xCDCDCDCDu && m.data_writes == 6);

  // Patching the data segment: another buffer address for attribute 0 and another USC program.
  uint32_t data[kPdsConstRegisters] = {};
  for (uint32_t i = 0; i < p.data_words; ++i) data[i] = p.data[i];
  CHECK(pds_patch(p, PdsSlotKind::DdmadBase, 0, 0x50000, ArrayView<uint32_t>(data)) == PdsStatus::Ok);
  uint64_t doutu = 0;
  CHECK(pds_doutu_word(usc_task(0x7000, 4), &doutu) == PdsStatus::Ok);
  CHECK(pds_patch(p, PdsSlotKind::DoutuSource, 0, doutu, ArrayView<uint32_t>(data)) == PdsStatus::Ok);
  CHECK(pds_patch(p, PdsSlotKind::DdmadBase, 9, 0x50000, ArrayView<uint32_t>(data)) == PdsStatus::Invalid);   // no such attribute
  CHECK(pds_patch(p, PdsSlotKind::DoutwData, 0, 1, ArrayView<uint32_t>(data)) == PdsStatus::Invalid);         // no such slot here
  CHECK(pds_patch(p, PdsSlotKind::DdmadBase, 0, 0x50000, ArrayView<uint32_t>(data, 1)) == PdsStatus::Invalid);
  m = model_for(p);
  for (uint32_t i = 0; i < p.data_words; ++i) m.constants[i] = data[i];
  m.ptemps[0] = 0;
  m.ptemps[1] = 0;
  m.memory = {};
  for (uint32_t k = 0; k < 4; ++k) m.memory[0x50000 + 4 * k] = 0xE000 + k;
  m.memory[0x20000] = m.memory[0x20004] = m.memory[0x30000] = m.memory[0x40000] = 0;
  CHECK(m.run(p.code, p.code_words) == fakepvr::FakePds::Result::Halted);
  CHECK(m.unified[0] == 0xE000 && m.unified[3] == 0xE003 && m.doutu.size() == 1 && m.doutu[0] == doutu);

  // Byte addresses and strides that are not multiples of 4 (DDMAD's address has no alignment shift): each fetched dword holds the bytes
  // from base + index * stride on, little-endian, whatever the address's low bits; the program is the same shape as for aligned ones.
  {
    PdsVertex odd;
    odd.attribute_count = 3;
    odd.attributes[0] = {0x60001, 6, 1, 0, false, 1};   // two bytes a vertex from byte 1 of the element, stride 6
    odd.attributes[1] = {0x70003, 3, 2, 1, false, 1};   // stride 3, from an address with both low bits set
    odd.attributes[2] = {0x80002, 10, 1, 3, true, 2};   // per instance, divided
    odd.task = usc_task(0x3000, 4);
    CHECK(pds_build_vertex(PdsTarget{}, odd, &p) == PdsStatus::Ok);
    for (uint32_t vtx : {0u, 1u, 2u, 5u, 7u}) {
      for (uint32_t inst : {0u, 3u, 4u}) {
        m = model_for(p);
        m.ptemps[0] = vtx;
        m.ptemps[1] = inst;
        m.memory = {};
        // Every byte of the three buffers is its own low address byte plus a tag, so a fetch can be checked byte for byte.
        auto byte_at = [](uint64_t a) { return static_cast<uint32_t>((a ^ (a >> 8) ^ (a >> 16)) & 0xFF); };
        for (uint64_t base : {0x60000ull, 0x70000ull, 0x80000ull}) {
          for (uint64_t a = base; a < base + 256; a += 4) {
            m.memory[a] = byte_at(a) | byte_at(a + 1) << 8 | byte_at(a + 2) << 16 | byte_at(a + 3) << 24;
          }
        }
        auto dword_at = [&](uint64_t a) { return byte_at(a) | byte_at(a + 1) << 8 | byte_at(a + 2) << 16 | byte_at(a + 3) << 24; };
        CHECK(m.run(p.code, p.code_words) == fakepvr::FakePds::Result::Halted);
        const uint64_t a0 = 0x60001 + 6ull * vtx, a1 = 0x70003 + 3ull * vtx, a2 = 0x80002 + 10ull * (inst / 2);
        CHECK(m.unified[0] == dword_at(a0) && m.unified[1] == dword_at(a1) && m.unified[2] == dword_at(a1 + 4) && m.unified[3] == dword_at(a2));
      }
    }
    // A fetch whose last dword runs past the memory the model has is a memory fault, as it would be on an unmapped page.
    m = model_for(p);
    m.ptemps[0] = 0;
    m.ptemps[1] = 0;
    m.memory = {};
    m.memory[0x60000] = 0;   // (0x60001 .. 0x60004 straddles 0x60000 and 0x60004)
    CHECK(m.run(p.code, p.code_words) == fakepvr::FakePds::Result::BadMemory);
  }

  // Bad attributes.
  PdsVertex bad = v;
  bad.attributes[1].address = uint64_t{1} << 40;   // past the 40-bit address
  CHECK(pds_build_vertex(PdsTarget{}, bad, &p) == PdsStatus::Invalid && p.code_words == 0);
  bad = v;
  bad.attributes[0].stride = 0x10000;
  CHECK(pds_build_vertex(PdsTarget{}, bad, &p) == PdsStatus::Invalid);
  bad = v;
  bad.attributes[0].dwords = 0;
  CHECK(pds_build_vertex(PdsTarget{}, bad, &p) == PdsStatus::Invalid);
  bad = v;
  bad.attribute_count = kPdsMaxAttributes + 1;
  CHECK(pds_build_vertex(PdsTarget{}, bad, &p) == PdsStatus::Invalid);
  // Sixteen attributes with sixteen strides and divisors: 32 temporaries, the most a PDS program has.
  PdsVertex full;
  full.attribute_count = kPdsMaxAttributes;
  for (uint32_t i = 0; i < kPdsMaxAttributes; ++i) full.attributes[i] = PdsVertexAttribute{0x1000ull * (i + 1), 4 * (i + 1), 1, i, true, 2};
  full.task = usc_task(0, 0);
  CHECK(pds_build_vertex(PdsTarget{}, full, &p) == PdsStatus::Ok && p.temps == 32);
}

void test_data_upload() {
  PdsUploadEntry entries[3];
  entries[0] = PdsUploadEntry{PdsUploadKind::Dma, PdsStore::Common, 4, 0x9000, 3};
  entries[1] = PdsUploadEntry{PdsUploadKind::Word32, PdsStore::Common, 0, 0xFEEDu, 0};
  entries[2] = PdsUploadEntry{PdsUploadKind::Word64, PdsStore::Unified, 2, 0x1234'5678'9ABC'DEF0ull, 0};
  PdsProgram p;
  CHECK(pds_build_data_upload(PdsTarget{}, ArrayView<const PdsUploadEntry>(entries, 3), nullptr, &p) == PdsStatus::Ok);
  fakepvr::FakePds m = model_for(p);
  m.memory[0x9000] = 1;
  m.memory[0x9004] = 2;
  m.memory[0x9008] = 3;
  CHECK(m.run(p.code, p.code_words) == fakepvr::FakePds::Result::Halted);
  CHECK(m.common[4] == 1 && m.common[5] == 2 && m.common[6] == 3 && m.common[7] == 0xCDCDCDCDu && m.common[0] == 0xFEED);
  CHECK(m.common[1] == 0xCDCDCDCDu && m.unified[2] == 0x9ABCDEF0u && m.unified[3] == 0x12345678u);
  CHECK(m.doutu.empty() && m.data_writes == 3 && m.last_issue_count == 1 && m.last_issue_on_final);

  // Patch the DMA source.
  uint32_t data[kPdsConstRegisters] = {};
  for (uint32_t i = 0; i < p.data_words; ++i) data[i] = p.data[i];
  uint64_t s0 = 0;
  uint32_t s1 = 0;
  CHECK(pds_doutd_words(0xA000, PdsStore::Common, 4, 3, false, &s0, &s1) == PdsStatus::Ok);
  CHECK(pds_patch(p, PdsSlotKind::DoutdSource, 0, s0, ArrayView<uint32_t>(data)) == PdsStatus::Ok);
  CHECK(pds_patch(p, PdsSlotKind::DoutwControl, 1, 1ull << 32, ArrayView<uint32_t>(data)) == PdsStatus::Invalid);   // a 32-bit slot
  m = model_for(p);
  for (uint32_t i = 0; i < p.data_words; ++i) m.constants[i] = data[i];
  m.memory[0xA000] = 7;
  m.memory[0xA004] = 8;
  m.memory[0xA008] = 9;
  CHECK(m.run(p.code, p.code_words) == fakepvr::FakePds::Result::Halted && m.common[4] == 7 && m.common[6] == 9);

  // With a kick, and the view index.
  PdsUscTask kick = usc_task(0x600, 0);
  CHECK(pds_build_data_upload(PdsTarget{}, ArrayView<const PdsUploadEntry>(entries, 1), &kick, &p) == PdsStatus::Ok);
  m = model_for(p);
  m.memory[0x9000] = m.memory[0x9004] = m.memory[0x9008] = 0;
  CHECK(m.run(p.code, p.code_words) == fakepvr::FakePds::Result::Halted && m.doutu.size() == 1);
  CHECK(pds_build_set_view_index(PdsTarget{}, PdsStore::Common, 40, 3, &p) == PdsStatus::Ok);
  m = model_for(p);
  CHECK(m.run(p.code, p.code_words) == fakepvr::FakePds::Result::Halted && m.common[40] == 3 && m.common[41] == 0xCDCDCDCDu);

  // Failures.
  CHECK(pds_build_data_upload(PdsTarget{}, ArrayView<const PdsUploadEntry>(), nullptr, &p) == PdsStatus::Invalid);
  PdsUploadEntry bad = entries[1];
  bad.value = 1ull << 32;   // a 32-bit word that does not fit
  CHECK(pds_build_data_upload(PdsTarget{}, ArrayView<const PdsUploadEntry>(&bad, 1), nullptr, &p) == PdsStatus::Invalid && p.code_words == 0);
  bad = entries[0];
  bad.value = 0x9001;
  CHECK(pds_build_data_upload(PdsTarget{}, ArrayView<const PdsUploadEntry>(&bad, 1), nullptr, &p) == PdsStatus::Invalid);
  bad.value = 0x9000;
  bad.store = static_cast<PdsStore>(2);
  CHECK(pds_build_data_upload(PdsTarget{}, ArrayView<const PdsUploadEntry>(&bad, 1), nullptr, &p) == PdsStatus::Invalid);
  PdsUploadEntry many[kPdsMaxUploadEntries + 1];
  CHECK(pds_build_data_upload(PdsTarget{}, ArrayView<const PdsUploadEntry>(many, kPdsMaxUploadEntries + 1), nullptr, &p) == PdsStatus::Invalid);
  // Sixteen DMAs: 48 constants.
  for (uint32_t i = 0; i < kPdsMaxUploadEntries; ++i) many[i] = PdsUploadEntry{PdsUploadKind::Dma, PdsStore::Common, i * 4, 0x1000ull * i, 4};
  CHECK(pds_build_data_upload(PdsTarget{}, ArrayView<const PdsUploadEntry>(many, kPdsMaxUploadEntries), nullptr, &p) == PdsStatus::Ok);
  CHECK(p.data_words == 48 && p.data_bytes() == 192 && p.slot_count == 32);
}

void test_builder_limits() {
  PdsProgram p;
  {
    PvrRoguePdsBuilder b(PdsTarget{}, &p);
    PdsReg r;
    for (uint32_t i = 0; i < 64; ++i) CHECK(b.const64(i, &r));
    CHECK(!b.const32(1, &r) && b.status() == PdsStatus::NoSpace);
    CHECK(b.finish() == PdsStatus::NoSpace && p.data_words == 0 && p.code_words == 0);
  }
  {
    // 32-bit constants fill the holes left by 64-bit ones; 64-bit constants stay on even registers.
    PvrRoguePdsBuilder b(PdsTarget{}, &p);
    PdsReg a, c, d;
    CHECK(b.const32(1, &a) && a.index == 0);
    CHECK(b.const64(2, &c) && c.index == 2);
    CHECK(b.const32(3, &d) && d.index == 1);
    CHECK(b.finish() == PdsStatus::Ok && p.data_words == 4 && p.data[1] == 3 && p.data[2] == 2);
  }
  {
    PvrRoguePdsBuilder b(PdsTarget{}, &p);
    PdsReg r;
    CHECK(b.temp32(&r) && r.index == 0);
    CHECK(b.temp64(&r) && r.index == 2);   // aligned past the odd one
    for (uint32_t i = 4; i < 32; ++i) CHECK(b.temp32(&r));
    CHECK(!b.temp32(&r) && b.finish() == PdsStatus::NoSpace);
  }
  {
    PvrRoguePdsBuilder b(PdsTarget{}, &p);
    for (uint32_t i = 0; i < kPdsMaxCodeWords; ++i) b.emit(PdsStatus::Ok, 0xD7800000u);
    CHECK(b.status() == PdsStatus::Ok);
    b.emit(PdsStatus::Ok, 0xD7800000u);
    CHECK(b.finish() == PdsStatus::NoSpace && p.code_words == 0);
  }
  {
    // The first failure sticks.
    PvrRoguePdsBuilder b(PdsTarget{}, &p);
    b.emit(PdsStatus::Invalid, 0);
    PdsReg r;
    CHECK(!b.const32(0, &r) && !b.temp32(&r));
    b.emit(PdsStatus::Ok, 1);
    CHECK(b.finish() == PdsStatus::Invalid && p.code_words == 0);
  }
}

// Random operands through ADD32 and ADD64, checked by running them in the model.
void test_random_round_trip() {
  std::mt19937 rng(1234);
  for (int iteration = 0; iteration < 2000; ++iteration) {
    fakepvr::FakePds m;
    for (auto& c : m.constants) c = rng();
    for (auto& t : m.temps) t = rng();
    for (auto& t : m.ptemps) t = rng();
    auto any32 = [&]() {
      switch (rng() % 3) {
        case 0: return pds_const(uint16_t(rng() % 128));
        case 1: return pds_temp(uint16_t(rng() % 32));
        default: return pds_ptemp(uint16_t(rng() % 32));
      }
    };
    const PdsReg a = any32(), b = any32();
    const PdsReg d = (rng() & 1) ? pds_temp(uint16_t(rng() % 32)) : pds_ptemp(uint16_t(rng() % 32));
    const bool subtract = rng() & 1;
    auto value = [&](PdsReg r) {
      return r.bank == pds_isa::Bank::Const ? m.constants[r.index] : r.bank == pds_isa::Bank::Temp ? m.temps[r.index] : m.ptemps[r.index];
    };
    const uint32_t expected = subtract ? value(a) - value(b) : value(a) + value(b);
    uint32_t code[2] = {};
    CHECK(pds_encode_add32(d, a, b, subtract, false, false, &code[0]) == PdsStatus::Ok);
    CHECK(pds_encode_simple(PdsSimpleOp::Halt, false, &code[1]) == PdsStatus::Ok);
    CHECK(m.run(code, 2) == fakepvr::FakePds::Result::Halted);
    CHECK(value(d) == expected);

    // ADD64 between 64-bit pairs.
    auto any64 = [&]() {
      switch (rng() % 3) {
        case 0: return pds_const(uint16_t(2 * (rng() % 64)));
        case 1: return pds_temp(uint16_t(2 * (rng() % 16)));
        default: return pds_ptemp(uint16_t(2 * (rng() % 16)));
      }
    };
    const PdsReg x = any64(), y = any64();
    const PdsReg z = (rng() & 1) ? pds_temp(uint16_t(2 * (rng() % 16))) : pds_ptemp(uint16_t(2 * (rng() % 16)));
    auto get64 = [&](PdsReg r) {
      const std::vector<uint32_t>& bank = r.bank == pds_isa::Bank::Const ? m.constants : r.bank == pds_isa::Bank::Temp ? m.temps : m.ptemps;
      return uint64_t{bank[r.index]} | uint64_t{bank[r.index + 1]} << 32;
    };
    const uint64_t expected64 = get64(x) + get64(y);
    CHECK(pds_encode_add64(z, x, y, false, false, false, &code[0]) == PdsStatus::Ok);
    CHECK(m.run(code, 2) == fakepvr::FakePds::Result::Halted);
    CHECK(get64(z) == expected64);
    // An odd register in a 64-bit operand is refused.
    CHECK(pds_encode_add64(pds_temp(uint16_t(2 * (rng() % 16) + 1)), x, y, false, false, false, &code[0]) == PdsStatus::Invalid);
  }
}

// The coefficient-loading program: one DOUTI per iteration with its source word in the data segment, the last one with ISSUE, then HALT; the
// words checked bit by bit against the DOUT_FIELDS_DOUTI_SRC / _SRC0 rows of the packing table (typed here, not taken from the header).
uint64_t douti_by_hand(uint32_t dest, uint32_t f32_offset, uint32_t size, uint32_t model, bool perspective, bool sprite, bool bias, bool issue) {
  return uint64_t{issue} << 63 | uint64_t{dest} << 54 | uint64_t{bias} << 27 | uint64_t{model} << 24 | uint64_t{sprite} << 23 | uint64_t{size} << 18 |
         uint64_t{perspective} << 16 | uint64_t{f32_offset} << 8 | f32_offset;
}

PdsIterator it_default() { return PdsIterator{}; }

void test_coefficient_loading() {
  using pds_isa::DoutiShademodel;
  using pds_isa::DoutiSize;
  for (bool ext : {false, true}) {
    PdsTarget target;
    target.dout_ext = ext;
    PdsIterator it[3];
    it[0] = PdsIterator{0, 0, DoutiSize::k1d, DoutiShademodel::kGouraud, false, false, false};   // W
    it[1] = PdsIterator{1, 2, DoutiSize::k4d, DoutiShademodel::kGouraud, true, false, false};    // a perspective vec4
    it[2] = PdsIterator{5, 10, DoutiSize::k4d, DoutiShademodel::kFlatVertex2, false, false, false};   // a flat one, the last vertex
    PdsProgram p;
    CHECK(pds_build_coefficient_loading(target, ArrayView<const PdsIterator>(it, 3), &p) == PdsStatus::Ok);
    CHECK(p.code_words == 4 && p.data_words == 6 && p.temps == 0 && p.slot_count == 3);
    fakepvr::FakePds m = model_for(p, ext);
    CHECK(m.run(p.code, p.code_words) == fakepvr::FakePds::Result::Halted);
    CHECK(m.douti.size() == 3 && m.doutu.empty() && m.data_writes == 3 && m.last_issue_count == 1 && m.last_issue_on_final);
    if (m.douti.size() == 3) {
      CHECK(m.douti[0] == douti_by_hand(0, 0, 0, 3, false, false, false, false));
      CHECK(m.douti[1] == douti_by_hand(1, 2, 3, 3, true, false, false, false));
      CHECK(m.douti[2] == douti_by_hand(5, 10, 3, 2, false, false, false, true));
    }
    // The DOUT words: opcode 0xF, DSTDOUT DOUTI (4).
    for (uint32_t i = 0; i < 3; ++i) CHECK((p.code[i] >> 28) == 0xF && (p.code[i] & 7u) == 4);
    // Patch an iteration (the provoking vertex changes): the model sees the new word.
    uint32_t data[kPdsConstRegisters] = {};
    for (uint32_t i = 0; i < p.data_words; ++i) data[i] = p.data[i];
    uint64_t word = 0;
    PdsIterator first = it[2];
    first.shademodel = DoutiShademodel::kFlatVertex0;
    CHECK(pds_douti_word(first, true, &word) == PdsStatus::Ok && word == douti_by_hand(5, 10, 3, 0, false, false, false, true));
    CHECK(pds_patch(p, PdsSlotKind::DoutiSource, 2, word, ArrayView<uint32_t>(data)) == PdsStatus::Ok);
    m = model_for(p, ext);
    for (uint32_t i = 0; i < p.data_words; ++i) m.constants[i] = data[i];
    CHECK(m.run(p.code, p.code_words) == fakepvr::FakePds::Result::Halted && m.douti.size() == 3 && m.douti[2] == word);
  }
  // Point sprites and the depth bias bit.
  uint64_t word = 0;
  PdsIterator sprite{3, 0, pds_isa::DoutiSize::k2d, pds_isa::DoutiShademodel::kGouraud, false, true, false};
  CHECK(pds_douti_word(sprite, false, &word) == PdsStatus::Ok && word == douti_by_hand(3, 0, 1, 3, false, true, false, false));
  PdsIterator z{0, 2, pds_isa::DoutiSize::k1d, pds_isa::DoutiShademodel::kGouraud, false, false, true};
  CHECK(pds_douti_word(z, true, &word) == PdsStatus::Ok && word == douti_by_hand(0, 2, 0, 3, false, false, true, true));
  // The largest program: kPdsMaxIterators iterations.
  PdsIterator many[kPdsMaxIterators + 1];
  for (uint32_t i = 0; i <= kPdsMaxIterators; ++i) many[i] = PdsIterator{i, 2 * i, pds_isa::DoutiSize::k1d, pds_isa::DoutiShademodel::kGouraud};
  PdsProgram p;
  CHECK(pds_build_coefficient_loading(PdsTarget{}, ArrayView<const PdsIterator>(many, kPdsMaxIterators), &p) == PdsStatus::Ok);
  CHECK(p.code_words == kPdsMaxIterators + 1 && p.data_words == 2 * kPdsMaxIterators);
  fakepvr::FakePds m = model_for(p);
  CHECK(m.run(p.code, p.code_words) == fakepvr::FakePds::Result::Halted && m.douti.size() == kPdsMaxIterators && m.last_issue_count == 1);
  // Refusals: no iteration, too many, a DEST or offset past its field, sets running past DEST's range, a value that is not an enumerator.
  CHECK(pds_build_coefficient_loading(PdsTarget{}, ArrayView<const PdsIterator>(), &p) == PdsStatus::Invalid && p.code_words == 0);
  CHECK(pds_build_coefficient_loading(PdsTarget{}, ArrayView<const PdsIterator>(many, kPdsMaxIterators + 1), &p) == PdsStatus::Invalid);
  PdsIterator bad = it_default();
  bad.dest = 256;
  CHECK(pds_douti_word(bad, false, &word) == PdsStatus::Invalid);
  bad.dest = 253;
  bad.size = pds_isa::DoutiSize::k4d;   // sets 253 .. 256
  CHECK(pds_douti_word(bad, false, &word) == PdsStatus::Invalid);
  bad.dest = 252;
  CHECK(pds_douti_word(bad, false, &word) == PdsStatus::Ok);
  bad.f32_offset = 256;
  CHECK(pds_douti_word(bad, false, &word) == PdsStatus::Invalid);
  bad.f32_offset = 255;
  CHECK(pds_douti_word(bad, false, &word) == PdsStatus::Ok);
  bad.size = static_cast<pds_isa::DoutiSize>(4);
  CHECK(pds_douti_word(bad, false, &word) == PdsStatus::Invalid);
  bad.size = pds_isa::DoutiSize::k1d;
  bad.shademodel = static_cast<pds_isa::DoutiShademodel>(4);
  CHECK(pds_douti_word(bad, false, &word) == PdsStatus::Invalid);
  CHECK(pds_build_coefficient_loading(PdsTarget{}, ArrayView<const PdsIterator>(&bad, 1), &p) == PdsStatus::Invalid && p.code_words == 0);
}

}  // namespace

int main() {
  test_instruction_words();
  test_operand_and_field_limits();
  test_source_words();
  test_kick_and_pixel_event();
  test_compute();
  test_vertex();
  test_data_upload();
  test_coefficient_loading();
  test_builder_limits();
  test_random_round_trip();
  if (g_failed) {
    printf("PvrRoguePdsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("PvrRoguePdsTest: all passed\n");
  return 0;
}
