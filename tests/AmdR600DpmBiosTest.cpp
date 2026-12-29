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

// The R600/R700 power management's questions to the video BIOS (R600R700/AmdR600DpmBios): the VoltageObjectInfo frev 1 / 2 decoder (both
// object forms, the step and range formulas, every truncation of a table and bit flips of it), and AmdR600AtomDpmBios through the AtomBios
// interpreter with a fake image whose command tables copy their parameter space to registers 0x100.. and answer as a real table would:
// ComputeMemoryEnginePLL for the engine and memory dividers, DynamicMemorySettings, SetEngineClock / SetMemoryClock, SetVoltage (set and
// the GET_GPIOMASK / GET_GPIOVAL queries, whose answers come from scripted register reads), the GPIO test of 1.x and 3.1 tables, and the
// internal spread-spectrum entries with their firmware capability gates; and the refusals (missing tables, wrong revisions, failing tables).
#include <stdint.h>
#include <stdio.h>
#include <memory>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdAtomImage.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomConstants.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomLayoutLegacy.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomParams.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomSpreadSpectrum.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomVoltage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600DpmBios.hpp"

using namespace hardware;
using namespace hardware::amd_atom;
using namespace hardware::amd_r600;
using namespace amdatomtest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using Out = AtomParams<48>;
constexpr uint32_t kEcho = 0x100;
constexpr uint32_t kAnswer = 0x200;

std::vector<uint8_t> echo_code(uint32_t echo) {
  std::vector<uint8_t> code;
  for (uint32_t i = 0; i < echo; ++i) {
    const uint32_t reg = kEcho + i;
    code.insert(code.end(), {kMove + kDReg, attr(kSPs), lo(reg), hi(reg), static_cast<uint8_t>(i)});
  }
  return code;
}
std::vector<uint8_t> table_code(const Out& out, uint32_t echo = 4) {
  std::vector<uint8_t> code = echo_code(echo);
  for (uint32_t i = 0; i < Out::kWords; ++i) {
    const uint32_t v = out.word(i);
    if (v == 0) continue;
    code.insert(code.end(), {kMove + kDPs, attr(kSImm), static_cast<uint8_t>(i), lo(v), hi(v), static_cast<uint8_t>(v >> 16), static_cast<uint8_t>(v >> 24)});
  }
  code.push_back(kEot);
  return code;
}
// Echoes PS[0], then PS[0] = the next scripted read of register 0x200.
std::vector<uint8_t> answer_code() {
  std::vector<uint8_t> code = echo_code(1);
  code.insert(code.end(), {kMove + kDPs, attr(kSReg), 0, lo(kAnswer), hi(kAnswer)});
  code.push_back(kEot);
  return code;
}
const std::vector<uint8_t> kFailing = {0xFF};

// --- VoltageObjectInfo bodies (without the 4-byte table header).
void put16(std::vector<uint8_t>& b, uint16_t v) {
  b.push_back(static_cast<uint8_t>(v));
  b.push_back(static_cast<uint8_t>(v >> 8));
}
// ATOM_VOLTAGE_OBJECT: type, size, ATOM_VOLTAGE_CONTROL (16), ATOM_VOLTAGE_FORMULA (8 + adjust entries).
void formula_object(std::vector<uint8_t>& b, uint8_t type, uint8_t control, uint16_t base, uint16_t step, uint8_t count, uint8_t flag) {
  b.push_back(type);
  b.push_back(static_cast<uint8_t>(0x1A + count));
  b.push_back(control);
  for (int i = 1; i < 16; ++i) b.push_back(0);
  put16(b, base);
  put16(b, step);
  b.push_back(count);
  b.push_back(flag);
  b.push_back(0);   // ucBaseVID
  b.push_back(0);
  for (uint8_t i = 0; i < count; ++i) b.push_back(i);
}
// ATOM_VOLTAGE_OBJECT_V2: type, size, control, ATOM_VOLTAGE_FORMULA_V2 (count, 3 reserved, count x {code, mV}).
void lut_object(std::vector<uint8_t>& b, uint8_t type, uint8_t control, const std::vector<std::pair<uint16_t, uint16_t>>& entries) {
  b.push_back(type);
  b.push_back(static_cast<uint8_t>(0x16 + 4 * entries.size()));
  b.push_back(control);
  for (int i = 1; i < 16; ++i) b.push_back(0);
  b.push_back(static_cast<uint8_t>(entries.size()));
  b.push_back(0);
  b.push_back(0);
  b.push_back(0);
  for (const auto& e : entries) {
    put16(b, e.first);
    put16(b, e.second);
  }
}
// The whole table (header + body) as find_voltage_object sees it, at offset 0 of a buffer.
std::vector<uint8_t> table(const std::vector<uint8_t>& body, uint8_t frev, uint8_t crev) {
  std::vector<uint8_t> t;
  put16(t, static_cast<uint16_t>(body.size() + 4));
  t.push_back(frev);
  t.push_back(crev);
  t.insert(t.end(), body.begin(), body.end());
  return t;
}
AmdR600VoltageTableStatus find(const std::vector<uint8_t>& t, uint8_t type, AmdR600VoltageObject* o) {
  return find_voltage_object(ConstByteView(t.data(), t.size()), 0, type, o);
}

void test_formula_objects() {
  std::vector<uint8_t> body;
  formula_object(body, 2, 0x01, 1500, 50, 4, 0);      // MVDDC, not GPIO
  formula_object(body, 1, 0x80, 900, 25, 17, 0);      // VDDC by GPIO: 900..1300 in 25
  const std::vector<uint8_t> t = table(body, 1, 1);
  AmdR600VoltageObject o;
  CHECK(find(t, 1, &o) == AmdR600VoltageTableStatus::Ok && o.type == 1 && o.gpio() && !o.lut && o.base_mv == 900 && o.step_mv == 25 &&
        o.entry_count == 17);
  uint16_t step = 0, lo_mv = 0, hi_mv = 0;
  CHECK(o.step(&step) && step == 25 && o.range(&lo_mv, &hi_mv) && lo_mv == 900 && hi_mv == 1300);
  CHECK(find(t, 2, &o) == AmdR600VoltageTableStatus::Ok && !o.gpio() && o.base_mv == 1500 && o.range(&lo_mv, &hi_mv) && hi_mv == 1650);
  CHECK(find(t, 3, &o) == AmdR600VoltageTableStatus::NotFound && o.type == 0);
  // Flag bit 0: half steps (rounded up), entries / 2 of them.
  std::vector<uint8_t> half;
  formula_object(half, 1, 0x80, 800, 25, 10, 1);
  CHECK(find(table(half, 2, 1), 1, &o) == AmdR600VoltageTableStatus::Ok && o.step(&step) && step == 13 && o.range(&lo_mv, &hi_mv) &&
        lo_mv == 800 && hi_mv == 800 + 5 * 25);
  // A zero step answers no step; an empty formula has range base..base; a range past 65535 mV is refused.
  std::vector<uint8_t> zero;
  formula_object(zero, 1, 0x80, 800, 0, 0, 0);
  CHECK(find(table(zero, 1, 1), 1, &o) == AmdR600VoltageTableStatus::Ok && !o.step(&step) && step == 0 && o.range(&lo_mv, &hi_mv) &&
        hi_mv == 800);
  std::vector<uint8_t> wide;
  formula_object(wide, 1, 0x80, 60000, 1000, 10, 0);
  CHECK(find(table(wide, 1, 1), 1, &o) == AmdR600VoltageTableStatus::Ok && !o.range(&lo_mv, &hi_mv) && lo_mv == 0 && hi_mv == 0);
}

void test_lut_objects() {
  std::vector<uint8_t> body;
  lut_object(body, 1, 0x80, {{0, 950}, {1, 1050}, {3, 1200}});
  const std::vector<uint8_t> t = table(body, 1, 2);
  AmdR600VoltageObject o;
  CHECK(find(t, 1, &o) == AmdR600VoltageTableStatus::Ok && o.lut && o.gpio() && o.entry_count == 3 && o.entries[2].code == 3 &&
        o.entries[2].mv == 1200);
  uint16_t step = 7, lo_mv = 0, hi_mv = 0;
  CHECK(!o.step(&step) && step == 0 && o.range(&lo_mv, &hi_mv) && lo_mv == 950 && hi_mv == 1200);
  std::vector<uint8_t> empty;
  lut_object(empty, 1, 0x80, {});
  CHECK(find(table(empty, 1, 2), 1, &o) == AmdR600VoltageTableStatus::Ok && !o.range(&lo_mv, &hi_mv));
  // 32 entries fit, 33 do not.
  std::vector<std::pair<uint16_t, uint16_t>> many;
  for (uint16_t i = 0; i < 32; ++i) many.push_back({i, static_cast<uint16_t>(800 + 10 * i)});
  std::vector<uint8_t> full;
  lut_object(full, 1, 0x80, many);
  CHECK(find(table(full, 1, 2), 1, &o) == AmdR600VoltageTableStatus::Ok && o.entries[31].mv == 1110);
  many.push_back({32, 1200});
  std::vector<uint8_t> over;
  lut_object(over, 1, 0x80, many);
  CHECK(find(table(over, 1, 2), 1, &o) == AmdR600VoltageTableStatus::Malformed);
}

void test_table_errors() {
  std::vector<uint8_t> body;
  formula_object(body, 2, 0, 1500, 50, 4, 0);
  formula_object(body, 1, 0x80, 900, 25, 17, 0);
  AmdR600VoltageObject o;
  CHECK(find(table(body, 3, 1), 1, &o) == AmdR600VoltageTableStatus::BadRevision);
  CHECK(find(table(body, 1, 3), 1, &o) == AmdR600VoltageTableStatus::BadRevision);
  CHECK(find(table(body, 0, 1), 1, &o) == AmdR600VoltageTableStatus::BadRevision);
  // The table at an offset past the image, and a header that does not fit.
  const std::vector<uint8_t> t = table(body, 1, 1);
  CHECK(find_voltage_object(ConstByteView(t.data(), t.size()), static_cast<uint32_t>(t.size()) + 1, 1, &o) == AmdR600VoltageTableStatus::Malformed);
  CHECK(find_voltage_object(ConstByteView(t.data(), t.size()), static_cast<uint32_t>(t.size()) - 3, 1, &o) == AmdR600VoltageTableStatus::Malformed);
  // A size field below the header or past the image.
  std::vector<uint8_t> small = t;
  small[0] = 3;
  small[1] = 0;
  CHECK(find(small, 1, &o) == AmdR600VoltageTableStatus::Malformed);
  std::vector<uint8_t> big = t;
  big[0] = static_cast<uint8_t>(t.size() + 1);
  big[1] = static_cast<uint8_t>((t.size() + 1) >> 8);
  CHECK(find(big, 1, &o) == AmdR600VoltageTableStatus::Malformed);
  // Every truncation (the size field follows the cut): no object past the end is read, and the second object is found only whole.
  for (size_t cut = 4; cut < t.size(); ++cut) {
    std::vector<uint8_t> c(t.begin(), t.begin() + static_cast<std::ptrdiff_t>(cut));
    c[0] = static_cast<uint8_t>(cut);
    c[1] = static_cast<uint8_t>(cut >> 8);
    const AmdR600VoltageTableStatus s = find(c, 1, &o);
    // The cut lands between objects only before the first and after the first (0x1A + 4 bytes).
    const bool between = cut == 4 || cut == 4 + 0x1A + 4;
    CHECK(between ? s == AmdR600VoltageTableStatus::NotFound : s == AmdR600VoltageTableStatus::Malformed);
    CHECK(find(c, 2, &o) != AmdR600VoltageTableStatus::Ok || cut >= 4 + 0x1A + 4);
  }
  // Bit flips anywhere: never a read outside the buffer (ASan), and any answer stays within 32 entries.
  std::vector<uint8_t> lut_body;
  lut_object(lut_body, 1, 0x80, {{0, 950}, {1, 1050}});
  formula_object(lut_body, 2, 0, 1500, 50, 4, 0);
  for (const std::vector<uint8_t>& base : {t, table(lut_body, 1, 2)}) {
    for (size_t i = 0; i < base.size(); ++i) {
      for (int bit = 0; bit < 8; ++bit) {
        std::vector<uint8_t> f = base;
        f[i] ^= static_cast<uint8_t>(1u << bit);
        for (uint8_t type : {uint8_t{1}, uint8_t{2}}) {
          if (find(f, type, &o) == AmdR600VoltageTableStatus::Ok) CHECK(!o.lut || o.entry_count <= kMaxVoltageLutEntries);
        }
      }
    }
  }
}

void test_round_voltage() {
  uint16_t v = 1;
  CHECK(round_voltage(1037, 800, 1300, 25, &v) && v == 1025);
  CHECK(round_voltage(700, 800, 1300, 25, &v) && v == 800);
  CHECK(round_voltage(1400, 800, 1300, 25, &v) && v == 1300);
  CHECK(round_voltage(1300, 800, 1300, 25, &v) && v == 1300);
  CHECK(!round_voltage(1000, 800, 1300, 0, &v) && v == 0);
  CHECK(!round_voltage(1000, 1300, 800, 25, &v));
}

// ---------------------------------------------------------------------------------------------------------------------------------------

struct Rig {
  ImageBuilder builder;
  std::vector<uint8_t> bytes;
  AmdAtomImage image;
  FakeAtomHost host;
  drivertest::FakeDriverTime time;
  drivertest::DmaArena arena{1u << 20};
  std::unique_ptr<AmdAtomInterpreter> interp;
  std::unique_ptr<AmdR600AtomDpmBios> bios;
  void command(uint8_t index, const std::vector<uint8_t>& code, uint8_t frev, uint8_t crev) { (void)builder.command(index, code, 0, 48, frev, crev); }
  bool open(uint32_t capability = 0) {
    bytes = builder.build();
    if (image.open(ConstByteView(bytes.data(), bytes.size())) != AtomError::None) return false;
    interp = std::make_unique<AmdAtomInterpreter>(image, host, time, arena);
    if (interp->initialize(AmdAtomInterpreter::Config()) != AtomError::None) return false;
    bios = std::make_unique<AmdR600AtomDpmBios>(*interp, image, capability);
    return true;
  }
  uint32_t in(uint32_t dword) { return host.regs.count(kEcho + dword) ? host.regs[kEcho + dword] : 0xDEADBEEF; }
  std::vector<uint32_t> echoes() const {
    std::vector<uint32_t> out;
    for (const auto& a : host.log) if (a.kind == 'w' && a.index == kEcho) out.push_back(a.value);
    return out;
  }
};

void test_dividers() {
  for (uint8_t crev : {uint8_t{2}, uint8_t{3}}) {
    namespace v3 = legacy::COMPUTE_MEMORY_ENGINE_PLL_PARAMETERS_V3;
    Out out;
    out.set(v3::ulFbDiv, (0x64u << 16) | 5);
    out.set(v3::ucRefDiv, 2);
    out.set(v3::ucPostDiv, 0x21);
    out.set(v3::ucCntlFlag, 0x1);
    Rig rig;
    rig.command(command::kComputeMemoryEnginePLL, table_code(out), 1, crev);
    CHECK(rig.open());
    AmdR600EngineDividers e;
    CHECK(rig.bios->engine_dividers(60000, &e) && (rig.in(0) & 0xFFFFFF) == 60000);
    CHECK(e.ref_div == 2 && e.fb_div == 0x64 && e.post_div_high == 2 && e.post_div_low == 1 && e.post_div_enabled);
    AmdR600MemoryDividers m;
    CHECK(rig.bios->memory_dividers(80000, &m) && (rig.in(0) & 0xFFFFFF) == 80000);
    CHECK(m.ref_div == 2 && m.fb_div == 0x64 && m.post_div == 0x21 && m.post_div_enabled);
    // The R7xx fields (Dpm 7.4): the fraction, the MPLL VCO mode and the dither flag.
    CHECK(m.fb_div_frac == 5 && !m.vco_mode && m.dithering);
  }
  {
    namespace v3 = legacy::COMPUTE_MEMORY_ENGINE_PLL_PARAMETERS_V3;
    Out out;
    out.set(v3::ulFbDiv, (0x30u << 16) | 3);
    out.set(v3::ucRefDiv, 1);
    out.set(v3::ucPostDiv, 2);
    out.set(v3::ucCntlFlag, 0x2 | 0x4);   // MPLL VCO mode, fraction disabled
    Rig rig;
    rig.command(command::kComputeMemoryEnginePLL, table_code(out), 1, 3);
    CHECK(rig.open());
    AmdR600MemoryDividers m;
    CHECK(rig.bios->memory_dividers(50000, &m));
    CHECK(m.fb_div == 0x30 && m.fb_div_frac == 3 && m.vco_mode && !m.dithering && !m.post_div_enabled);
  }
  {
    Rig rig;
    rig.command(command::kComputeMemoryEnginePLL, kFailing, 1, 3);
    CHECK(rig.open());
    AmdR600EngineDividers e;
    AmdR600MemoryDividers m;
    e.fb_div = m.fb_div = 9;
    CHECK(!rig.bios->engine_dividers(60000, &e) && e.fb_div == 0 && !rig.bios->memory_dividers(60000, &m) && m.fb_div == 0);
  }
  {
    Rig rig;   // no table
    CHECK(rig.open());
    AmdR600EngineDividers e;
    CHECK(!rig.bios->engine_dividers(60000, &e));
  }
}

void test_clock_commands() {
  Rig rig;
  rig.command(command::kSetEngineClock, table_code(Out()), 1, 1);
  rig.command(command::kSetMemoryClock, table_code(Out()), 1, 1);
  rig.command(command::kDynamicMemorySettings, table_code(Out()), 1, 1);
  CHECK(rig.open());
  CHECK(rig.bios->set_engine_clock(55000) && (rig.in(0) & 0xFFFFFF) == 55000);
  CHECK(rig.bios->set_memory_clock(65000) && (rig.in(0) & 0xFFFFFF) == 65000);
  CHECK(rig.bios->engine_dram_timings(45000, 0) && (rig.in(0) & 0xFFFFFF) == 45000);
  Rig bad;
  bad.command(command::kSetEngineClock, kFailing, 1, 1);
  bad.command(command::kDynamicMemorySettings, kFailing, 1, 1);
  CHECK(bad.open());
  CHECK(!bad.bios->set_engine_clock(55000) && !bad.bios->set_memory_clock(65000) && !bad.bios->engine_dram_timings(45000, 0));
}

void test_voltage_commands() {
  namespace sv2 = legacy::SET_VOLTAGE_PARAMETERS_V2;
  {
    Rig rig;
    rig.command(command::kSetVoltage, answer_code(), 1, 2);
    rig.host.reg_values[kAnswer] = {0x000000F0, 0x00000050, 0x0000FFFF};
    CHECK(rig.open());
    AmdR600VoltageGpio g;
    CHECK(rig.bios->voltage_gpio(AmdR600VoltageType::Vddc, 1100, &g) && g.mask == 0xF0 && g.value == 0x50);
    // The two queries: GET_GPIOMASK then GET_GPIOVAL, each with the type and the voltage.
    const std::vector<uint32_t> asked = rig.echoes();
    const uint32_t mask_q = 1u | (2u << (8 * sv2::ucVoltageMode.offset)) | (1100u << (8 * sv2::usVoltageLevel.offset));
    const uint32_t value_q = 1u | (1u << (8 * sv2::ucVoltageMode.offset)) | (1100u << (8 * sv2::usVoltageLevel.offset));
    CHECK(asked.size() == 2 && asked[0] == mask_q && asked[1] == value_q);
    // Setting a voltage goes through the same table, mode 0.
    CHECK(rig.bios->set_voltage(AmdR600VoltageType::Mvddc, 1500));
    CHECK(rig.echoes().back() == (2u | (1500u << (8 * sv2::usVoltageLevel.offset))));
  }
  {
    // crev 1 has no query modes; a failing table answers nothing.
    Rig v1;
    v1.command(command::kSetVoltage, answer_code(), 1, 1);
    CHECK(v1.open());
    AmdR600VoltageGpio g;
    g.mask = 5;
    CHECK(!v1.bios->voltage_gpio(AmdR600VoltageType::Vddc, 1100, &g) && g.mask == 0 && v1.echoes().empty());
    Rig bad;
    bad.command(command::kSetVoltage, kFailing, 1, 2);
    CHECK(bad.open());
    CHECK(!bad.bios->voltage_gpio(AmdR600VoltageType::Vddc, 1100, &g) && !bad.bios->set_voltage(AmdR600VoltageType::Vddc, 1100));
    Rig none;
    CHECK(none.open());
    CHECK(!none.bios->voltage_gpio(AmdR600VoltageType::Vddc, 1100, &g));
  }
}

void test_voltage_objects_through_image() {
  {
    std::vector<uint8_t> body;
    formula_object(body, 2, 0x01, 1500, 50, 4, 0);
    formula_object(body, 1, 0x80, 900, 25, 17, 0);
    Rig rig;
    (void)rig.builder.data(data::kVoltageObjectInfo, body, 1, 1);
    CHECK(rig.open());
    CHECK(rig.bios->voltage_is_gpio(AmdR600VoltageType::Vddc) && !rig.bios->voltage_is_gpio(AmdR600VoltageType::Mvddc));
    uint16_t step = 0, lo_mv = 0, hi_mv = 0;
    CHECK(rig.bios->voltage_step(AmdR600VoltageType::Vddc, &step) && step == 25);
    CHECK(rig.bios->voltage_range(AmdR600VoltageType::Vddc, &lo_mv, &hi_mv) && lo_mv == 900 && hi_mv == 1300);
  }
  {
    Rig none;
    CHECK(none.open());
    uint16_t step = 1, lo_mv = 1, hi_mv = 1;
    CHECK(!none.bios->voltage_is_gpio(AmdR600VoltageType::Vddc) && !none.bios->voltage_step(AmdR600VoltageType::Vddc, &step) && step == 0 &&
          !none.bios->voltage_range(AmdR600VoltageType::Vddc, &lo_mv, &hi_mv) && lo_mv == 0);
  }
  {
    // 3.1: ATOM_VOLTAGE_OBJECT_HEADER_V3 (type, mode, size) + the GPIO LUT object (control id, 3 reserved, GPIO entries...).
    std::vector<uint8_t> body;
    const auto v3_object = [&](uint8_t type, uint8_t mode) {
      body.push_back(type);
      body.push_back(mode);
      put16(body, 16);
      for (int i = 0; i < 12; ++i) body.push_back(0);
    };
    v3_object(1, kVoltageObjGpioLut);
    v3_object(2, 4);   // MVDDC by another method
    Rig rig;
    (void)rig.builder.data(data::kVoltageObjectInfo, body, 3, 1);
    CHECK(rig.open());
    CHECK(rig.bios->voltage_is_gpio(AmdR600VoltageType::Vddc) && !rig.bios->voltage_is_gpio(AmdR600VoltageType::Mvddc));
  }
}

void test_internal_ss() {
  std::vector<uint8_t> body;
  const auto entry = [&](uint32_t target, uint16_t pct, uint16_t rate, uint8_t clock) {
    put16(body, static_cast<uint16_t>(target));
    put16(body, static_cast<uint16_t>(target >> 16));
    put16(body, pct);
    put16(body, rate);
    body.push_back(clock);
    body.push_back(0);
    put16(body, 0);
  };
  entry(50000, 150, 20, static_cast<uint8_t>(AtomSsClock::Engine));
  entry(90000, 250, 30, static_cast<uint8_t>(AtomSsClock::Engine));
  entry(80000, 100, 40, static_cast<uint8_t>(AtomSsClock::Memory));
  const uint32_t caps = legacy::ATOM_BIOS_INFO_ENGINE_CLOCK_SS_SUPPORT | legacy::ATOM_BIOS_INFO_MEMORY_CLOCK_SS_SUPPORT;
  Rig rig;
  (void)rig.builder.data(data::kASIC_InternalSS_Info, body, 1, 1);
  CHECK(rig.open(caps));
  AmdR600SpreadSpectrum s;
  CHECK(rig.bios->internal_ss(AmdR600SsClock::Engine, 60000, &s) && s.percentage == 250 && s.rate == 30);
  CHECK(rig.bios->internal_ss(AmdR600SsClock::Engine, 0, &s) && s.percentage == 150);
  CHECK(rig.bios->internal_ss(AmdR600SsClock::Memory, 70000, &s) && s.percentage == 100 && s.rate == 40);
  CHECK(!rig.bios->internal_ss(AmdR600SsClock::Memory, 90000, &s) && s.percentage == 0);
  // The capability bits gate each kind.
  Rig engine_only;
  (void)engine_only.builder.data(data::kASIC_InternalSS_Info, body, 1, 1);
  CHECK(engine_only.open(legacy::ATOM_BIOS_INFO_ENGINE_CLOCK_SS_SUPPORT));
  CHECK(engine_only.bios->internal_ss(AmdR600SsClock::Engine, 60000, &s) && !engine_only.bios->internal_ss(AmdR600SsClock::Memory, 70000, &s));
  Rig none;
  CHECK(none.open(caps));
  CHECK(!none.bios->internal_ss(AmdR600SsClock::Engine, 60000, &s));
}

// VRAM_Info 1.3 / 1.4 bodies with the 4-byte header: modules of `module_size` bytes, each with its type byte at `type_at`.
std::vector<uint8_t> vram_info(uint8_t crev, const std::vector<uint8_t>& types, uint16_t module_size, uint32_t type_at) {
  std::vector<uint8_t> t(0x14, 0);
  t[2] = 1;
  t[3] = crev;
  t[0x13] = static_cast<uint8_t>(types.size());
  for (uint8_t type : types) {
    const size_t at = t.size();
    t.resize(at + module_size, 0);
    t[at + 4] = static_cast<uint8_t>(module_size & 0xFF);
    t[at + 5] = static_cast<uint8_t>(module_size >> 8);
    t[at + type_at] = type;
  }
  t[0] = static_cast<uint8_t>(t.size() & 0xFF);
  t[1] = static_cast<uint8_t>(t.size() >> 8);
  return t;
}

void test_memory_type() {
  // The MC_MISC0 codes of the high nibble.
  CHECK(memory_type_from_code(0x30) == AmdR600MemoryType::Gddr3 && memory_type_from_code(0x2F) == AmdR600MemoryType::Ddr2);
  CHECK(memory_type_from_code(0x50) == AmdR600MemoryType::Gddr5 && memory_type_from_code(0xB1) == AmdR600MemoryType::Ddr3);
  CHECK(memory_type_from_code(0x10) == AmdR600MemoryType::Gddr1 && memory_type_from_code(0x40) == AmdR600MemoryType::Gddr4);
  CHECK(memory_type_from_code(0x60) == AmdR600MemoryType::Hbm && memory_type_from_code(0x70) == AmdR600MemoryType::Unknown);
  CHECK(memory_type_from_code(0x00) == AmdR600MemoryType::Unknown && memory_type_from_code(0xF0) == AmdR600MemoryType::Unknown);

  // crev 3: modules walked by usSize, the type in asMemory.ucMemoryType (+0x18); crev 4: usModuleSize, ucMemoryType (+0x0B).
  for (uint8_t crev : {uint8_t{3}, uint8_t{4}}) {
    const uint32_t type_at = crev == 3 ? 0x18 : 0x0B;
    const uint16_t size = crev == 3 ? 156 : 152;
    const std::vector<uint8_t> t = vram_info(crev, {0x30, 0x20, 0xB0}, size, type_at);
    AmdR600MemoryType type;
    CHECK(find_memory_type(ConstByteView(t.data(), t.size()), 0, 0, &type) == AmdR600VramInfoStatus::Ok && type == AmdR600MemoryType::Gddr3);
    CHECK(find_memory_type(ConstByteView(t.data(), t.size()), 0, 1, &type) == AmdR600VramInfoStatus::Ok && type == AmdR600MemoryType::Ddr2);
    CHECK(find_memory_type(ConstByteView(t.data(), t.size()), 0, 2, &type) == AmdR600VramInfoStatus::Ok && type == AmdR600MemoryType::Ddr3);
    CHECK(find_memory_type(ConstByteView(t.data(), t.size()), 0, 3, &type) == AmdR600VramInfoStatus::NoModule &&
          type == AmdR600MemoryType::Unknown);
    // Every truncated prefix is refused or answers from the bytes it still has; none reads past its end (ASan).
    for (size_t n = 0; n < t.size(); ++n) {
      std::vector<uint8_t> cut(t.begin(), t.begin() + static_cast<long>(n));
      for (uint8_t m = 0; m < 3; ++m) (void)find_memory_type(ConstByteView(cut.data(), cut.size()), 0, m, &type);
      CHECK(find_memory_type(ConstByteView(cut.data(), cut.size()), 0, 2, &type) != AmdR600VramInfoStatus::Ok);
    }
    // Every single-bit flip: an answer or a refusal, never an access outside the table.
    for (size_t byte = 0; byte < t.size(); ++byte) {
      for (uint32_t bit = 0; bit < 8; ++bit) {
        std::vector<uint8_t> f = t;
        f[byte] = static_cast<uint8_t>(f[byte] ^ (1u << bit));
        for (uint8_t m = 0; m < 4; ++m) (void)find_memory_type(ConstByteView(f.data(), f.size()), 0, m, &type);
      }
    }
  }
  {
    // A module whose size does not reach its type byte stops the walk; so does a zero size.
    std::vector<uint8_t> t = vram_info(4, {0x30, 0x50}, 152, 0x0B);
    t[0x14 + 4] = 0x0B;
    t[0x14 + 5] = 0;
    AmdR600MemoryType type;
    CHECK(find_memory_type(ConstByteView(t.data(), t.size()), 0, 1, &type) == AmdR600VramInfoStatus::Malformed);
    t[0x14 + 4] = 0;
    CHECK(find_memory_type(ConstByteView(t.data(), t.size()), 0, 1, &type) == AmdR600VramInfoStatus::Malformed);
    // Other revisions.
    std::vector<uint8_t> r = vram_info(4, {0x30}, 152, 0x0B);
    r[3] = 2;
    CHECK(find_memory_type(ConstByteView(r.data(), r.size()), 0, 0, &type) == AmdR600VramInfoStatus::BadRevision);
    r[3] = 4;
    r[2] = 2;
    CHECK(find_memory_type(ConstByteView(r.data(), r.size()), 0, 0, &type) == AmdR600VramInfoStatus::BadRevision);
    // A table offset outside the image.
    CHECK(find_memory_type(ConstByteView(r.data(), r.size()), static_cast<uint32_t>(r.size()), 0, &type) == AmdR600VramInfoStatus::Malformed);
  }
  {
    // Through the image: VRAM_Info as data table 28.
    std::vector<uint8_t> t = vram_info(3, {0x20, 0x30}, 156, 0x18);
    const std::vector<uint8_t> body(t.begin() + 4, t.end());
    Rig rig;
    (void)rig.builder.data(data::kVRAM_Info, body, 1, 3);
    CHECK(rig.open());
    AmdR600MemoryType type;
    CHECK(rig.bios->memory_module_type(1, &type) && type == AmdR600MemoryType::Gddr3);
    CHECK(rig.bios->memory_module_type(0, &type) && type == AmdR600MemoryType::Ddr2);
    CHECK(!rig.bios->memory_module_type(2, &type) && type == AmdR600MemoryType::Unknown);
    Rig none;
    CHECK(none.open());
    CHECK(!none.bios->memory_module_type(0, &type));
  }
}

}  // namespace

int main() {
  test_formula_objects();
  test_lut_objects();
  test_table_errors();
  test_round_voltage();
  test_dividers();
  test_clock_commands();
  test_voltage_commands();
  test_voltage_objects_through_image();
  test_internal_ss();
  test_memory_type();
  if (g_failed) {
    printf("AmdR600DpmBiosTest: %d failures\n", g_failed);
    return 1;
  }
  printf("AmdR600DpmBiosTest: all passed\n");
  return 0;
}
