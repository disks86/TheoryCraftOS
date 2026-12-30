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

// Host test of Navi1x.md 11.6 and the state writer: the register ranges, the packets for one register and for consecutive runs (SH,
// context and user-config, split at range changes, gaps and 64 registers), refusal of privileged and config registers and of a writer one
// word short; every row of the compute and graphics preambles with hand-computed values (border-colour tables, the shader region's
// high bits, the RMI cache policies with 4 and 8 render backends and with depth kept in GL2, PA_SC_BINNER_CNTL_1 from the
// parameter-cache lines), refusals, and the whole graphics preamble emitted and parsed back.
#include <stdio.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xPreamble.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xStateRegisters.hpp"

using namespace hardware::amd_navi1x;
namespace ac = hardware::amd_core;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint8_t kSetShReg = 0x76, kSetContextReg = 0x69, kSetUconfigReg = 0x79;

uint32_t header(uint8_t opcode, uint32_t payload) { return 3u << 30 | (payload - 1) << 16 | uint32_t{opcode} << 8; }

// Parses SET_*_REG packets back into (byte offset, value) pairs.
bool parse(const std::vector<uint32_t>& words, uint32_t count, std::vector<RegisterValue>& out) {
  uint32_t i = 0;
  while (i < count) {
    const uint32_t h = words[i];
    if (h >> 30 != 3) return false;
    const uint8_t op = (h >> 8) & 0xFF;
    const uint32_t n = ((h >> 16) & 0x3FFF);   // payload - 1 = values
    uint32_t base = 0;
    if (op == kSetShReg) base = 0xB000;
    else if (op == kSetContextReg) base = 0x28000;
    else if (op == kSetUconfigReg) base = 0x30000;
    else return false;
    const uint32_t reg = words[i + 1];
    for (uint32_t k = 0; k < n; ++k) out.push_back({base + 4 * (reg + k), words[i + 2 + k]});
    i += n + 2;
  }
  return i == count;
}

void test_emit() {
  CHECK(state_space(0xB000) && *state_space(0xB000) == ac::pm4::RegisterSpace::kSh);
  CHECK(*state_space(0xBFFC) == ac::pm4::RegisterSpace::kSh && !state_space(0xC000));
  CHECK(*state_space(0x28000) == ac::pm4::RegisterSpace::kContext && *state_space(0x2FFFC) == ac::pm4::RegisterSpace::kContext);
  CHECK(*state_space(0x30000) == ac::pm4::RegisterSpace::kUconfig && *state_space(0x3FFFC) == ac::pm4::RegisterSpace::kUconfig);
  CHECK(!state_space(0x40000) && !state_space(0x8000) && !state_space(0x0400) && !state_space(0x28002));
  std::vector<uint32_t> buf(256, 0xCCCCCCCCu);
  {
    ac::AmdCorePm4Writer w(ArrayView<uint32_t>(buf.data(), buf.size()), ac::CpGeneration::kGfx10);
    emit_state(w, 0x0B020, 0x1234);
    CHECK(w.ok() && w.written() == 3 && buf[0] == header(kSetShReg, 2) && buf[1] == 8 && buf[2] == 0x1234);
  }
  // A run of three context registers, a gap, then two user-config registers.
  const RegisterValue run[] = {{0x28C60, 1}, {0x28C64, 2}, {0x28C68, 3}, {0x28C70, 4}, {0x30908, 5}, {0x3090C, 6}};
  CHECK(*state_words(ArrayView<const RegisterValue>(run)) == 5 + 3 + 4);
  {
    ac::AmdCorePm4Writer w(ArrayView<uint32_t>(buf.data(), buf.size()), ac::CpGeneration::kGfx10);
    emit_state(w, ArrayView<const RegisterValue>(run));
    CHECK(w.ok() && w.written() == 12);
    CHECK(buf[0] == header(kSetContextReg, 4) && buf[1] == 0x318 && buf[2] == 1 && buf[3] == 2 && buf[4] == 3);
    CHECK(buf[5] == header(kSetContextReg, 2) && buf[6] == 0x31C && buf[7] == 4);
    CHECK(buf[8] == header(kSetUconfigReg, 3) && buf[9] == 0x242 && buf[10] == 5 && buf[11] == 6);
  }
  // 70 consecutive registers split at 64.
  std::vector<RegisterValue> many;
  for (uint32_t i = 0; i < 70; ++i) many.push_back({0x28000 + 4 * i, i});
  CHECK(*state_words(ArrayView<const RegisterValue>(many.data(), many.size())) == 66 + 8);
  {
    ac::AmdCorePm4Writer w(ArrayView<uint32_t>(buf.data(), buf.size()), ac::CpGeneration::kGfx10);
    emit_state(w, ArrayView<const RegisterValue>(many.data(), many.size()));
    std::vector<RegisterValue> back;
    CHECK(w.ok() && w.written() == 74 && parse(buf, 74, back) && back.size() == 70);
    for (uint32_t i = 0; i < back.size(); ++i) CHECK(back[i].offset == 0x28000 + 4 * i && back[i].value == i);
  }
  // Refusals: a config or privileged register makes the writer fail and writes nothing.
  const RegisterValue bad[] = {{0x28000, 1}, {0x8000, 2}};
  CHECK(!state_words(ArrayView<const RegisterValue>(bad)));
  {
    buf.assign(256, 0xCCCCCCCCu);
    ac::AmdCorePm4Writer w(ArrayView<uint32_t>(buf.data(), buf.size()), ac::CpGeneration::kGfx10);
    emit_state(w, ArrayView<const RegisterValue>(bad));
    CHECK(!w.ok() && w.written() == 0 && buf[0] == 0xCCCCCCCCu);
  }
  {
    // One word short: the writer fails without writing past its room.
    ac::AmdCorePm4Writer w(ArrayView<uint32_t>(buf.data(), 11), ac::CpGeneration::kGfx10);
    emit_state(w, ArrayView<const RegisterValue>(run));
    CHECK(!w.ok() && w.written() <= 11);
  }
}

void test_compute() {
  using namespace hardware::amd_navi1x::st;
  PreambleSetup s;
  s.shader_region = 0x0000123400000000ull;
  s.compute_border_color_table = 0x00009A0000001200ull;
  PreambleList l;
  CHECK(compute_preamble(s, &l));
  CHECK(l.count == 9);
  CHECK(*l.find(kCpCoherStartDelay) == 0x20 && kCpCoherStartDelay == 0x301EC);
  CHECK(*l.find(kTaCsBcBaseAddr) == 0x12 && *l.find(kTaCsBcBaseAddrHi) == 0x9A);
  CHECK(*l.find(kComputePgmHi) == 0x12);
  for (uint32_t i = 0; i < 4; ++i) CHECK(*l.find(0x0B890 + 4 * i) == 0);
  CHECK(*l.find(kComputeDispatchTunnel) == 0);
  s.compute_border_color_table = 0x0000FF0000000100ull;
  CHECK(compute_preamble(s, &l) && *l.find(kTaCsBcBaseAddrHi) == 0xFF && *l.find(kTaCsBcBaseAddr) == 0x1);
  // Refusals: unaligned table, an address above 48 bits.
  s.compute_border_color_table = 0x80;
  CHECK(!compute_preamble(s, &l));
  s.compute_border_color_table = 0;
  s.shader_region = uint64_t{1} << 48;
  CHECK(!compute_preamble(s, &l));
  CHECK(l.count == 9);
}

void test_cache_control() {
  // DB: Z/S/HTILE writes stream (1) at [1:0], [3:2], [5:4] and reads no-allocate (1) at [17:16], [19:18], [21:20].
  CHECK(db_rmi_l2_cache_control(false) == (0x15u | 0x15u << 16));
  CHECK(db_rmi_l2_cache_control(true) == 0);
  // CB with 8 backends: everything stream / no-allocate. With 4: CMASK [1:0]/[17:16] and DCC [5:4]/[21:20] LRU (0).
  CHECK(cb_rmi_gl2_cache_control(8) == (0x55u | 0x55u << 16));
  CHECK(cb_rmi_gl2_cache_control(4) == (0x44u | 0x44u << 16));
  CHECK(cb_rmi_gl2_cache_control(1) == cb_rmi_gl2_cache_control(4));
}

void test_graphics() {
  using namespace hardware::amd_navi1x::st;
  PreambleSetup s;
  s.shader_region = 0x0000AB0000000000ull;
  s.border_color_table = 0x0000010000004000ull;
  s.pc_lines = 1024;
  s.render_backends = 16;
  PreambleList l;
  CHECK(graphics_preamble(s, &l));
  CHECK(l.ok && l.count == 45);
  CHECK(*l.find(0x0B01C) == 0x003FFFFFu);                      // RSRC3_PS: CU_EN all, WAVE_LIMIT 0x3F
  CHECK(*l.find(0x0B0C0) == (1u | 3u << 1));                  // REQ_CTRL_PS
  for (uint32_t i = 0; i < 4; ++i) {
    CHECK(*l.find(0x0B0C8 + 4 * i) == 0 && *l.find(0x0B1C8 + 4 * i) == 0 && *l.find(0x0B2C8 + 4 * i) == 0 && *l.find(0x0B4C8 + 4 * i) == 0);
  }
  CHECK(*l.find(0x0B104) == 0xFFFF && *l.find(0x0B1C0) == 0);   // RSRC4_VS, REQ_CTRL_VS
  CHECK(*l.find(0x0B004) == 0xFFFF && *l.find(0x0B404) == 0xFFFF);
  CHECK(*l.find(0x0B324) == 0xAB && *l.find(0x0B524) == 0xAB);   // PGM_HI_ES / _LS
  CHECK(*l.find(0x0B41C) == 0xFFFF003Fu);                        // RSRC3_HS
  CHECK(*l.find(0x28038) == 2);                                  // DB_DFSM_CONTROL PUNCHOUT_MODE force off
  CHECK(*l.find(0x2807C) == db_rmi_l2_cache_control(false) && *l.find(0x28410) == cb_rmi_gl2_cache_control(16));
  CHECK(*l.find(0x28080) == 0x00000040u && *l.find(0x28084) == 0x01);
  CHECK(*l.find(0x28830) == 1);
  CHECK(*l.find(0x28A18) == 0x42800000u);
  CHECK(*l.find(0x28AAC) == 1);
  CHECK(*l.find(0x28B50) == (12u | 30u << 8 | 24u << 16 | 24u << 24 | 6u << 29));
  CHECK(*l.find(0x28C48) == (340u | 1023u << 16));              // 1024 / 3 - 1
  CHECK(*l.find(0x28C50) == 512);
  CHECK(*l.find(0x28C58) == 14);
  CHECK(*l.find(0x30928) == 0 && *l.find(0x30924) == 0 && *l.find(0x30964) == 0xFFFFFFFFu);
  CHECK(*l.find(0x30968) == 0 && *l.find(0x3097C) == 0 && *l.find(0x30988) == 0 && *l.find(0x30A00) == 0 && *l.find(0x30A04) == 0);
  // The whole list as packets, parsed back.
  std::vector<uint32_t> buf(512, 0);
  ac::AmdCorePm4Writer w(ArrayView<uint32_t>(buf.data(), buf.size()), ac::CpGeneration::kGfx10);
  emit_state(w, l.view());
  std::vector<RegisterValue> back;
  CHECK(w.ok() && w.written() == *state_words(l.view()) && parse(buf, w.written(), back) && back.size() == l.count);
  for (uint32_t i = 0; i < back.size() && i < l.count; ++i) CHECK(back[i].offset == l.values[i].offset && back[i].value == l.values[i].value);
  // Depth kept in GL2.
  s.depth_in_gl2 = true;
  CHECK(graphics_preamble(s, &l) && *l.find(0x2807C) == 0);
  // Refusals.
  PreambleSetup b = s;
  b.border_color_table = 0x10;
  CHECK(!graphics_preamble(b, &l));
  b = s;
  b.pc_lines = 0;
  CHECK(!graphics_preamble(b, &l));
  b = s;
  b.render_backends = 0;
  CHECK(!graphics_preamble(b, &l));
  b = s;
  b.pc_lines = 0x40000;   // MAX_ALLOC_COUNT is 16 bits
  CHECK(!graphics_preamble(b, &l));
}

}  // namespace

int main() {
  test_emit();
  test_compute();
  test_cache_control();
  test_graphics();
  if (g_failed) {
    printf("AmdNavi1xPreambleTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi1xPreambleTest: all passed\n");
  return 0;
}
