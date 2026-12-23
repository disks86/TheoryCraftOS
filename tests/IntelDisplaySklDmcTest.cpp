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

// The DMC firmware (IntelDisplaySklDmc, document 8.3 and 8.4): entry selection by stepping, every header check, truncation at every
// length and every single-bit flip, and the load sequence against a register model on version 9, 12 (Tiger Lake, ADL-S), 13, 14, 20
// and 35: handler disabling, payload, MMIO pairs with the Tiger Lake / ADL-S rewrites, DC_STATE_DEBUG, DC_COUNT_EN, the flip-queue
// timestamp selection and the Wa_16015201720 clock gating.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeIntelDisplaySklDmcImage.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDmc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware::intel_display_skl;
using drivertest::DmaArena;
using drivertest::FakeDmcEntry;
using drivertest::FakeDmcPackage;
using drivertest::FakeDmcProgram;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...)                                                        \
  do {                                                                    \
    if (!(__VA_ARGS__)) {                                                 \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);             \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);                 \
    }                                                                     \
  } while (0)

namespace {

constexpr uint32_t kEnable = 1u << 31;
constexpr uint32_t ctl(uint32_t event) { return (3u << 16) | (event << 8); }

DisplayInfo base(uint16_t id, uint8_t version, Stepping stepping, uint8_t release = 0) {
  DisplayInfo info;
  const bool ok = base_capabilities(identify_pci(id), version, release, stepping, &info);
  CHECK(ok);
  return info;
}

// The first writes are exactly `wanted`.
bool starts_with(const RegisterModel& r, const std::vector<RegisterModel::Write>& wanted) {
  const std::vector<RegisterModel::Write> all = r.writes();
  if (all.size() < wanted.size()) return false;
  for (size_t i = 0; i < wanted.size(); ++i) {
    if (all[i].offset != wanted[i].offset || all[i].value != wanted[i].value) return false;
  }
  return true;
}

ConstByteView view(const std::vector<uint8_t>& bytes) { return ConstByteView(bytes.data(), bytes.size()); }

DmcError parse(const std::vector<uint8_t>& file, const DisplayInfo& info, DmcPackage* out) {
  return parse_dmc(view(file), info, dmc_file(info).max_payload, out);
}

FakeDmcProgram program(uint32_t start, std::vector<uint32_t> addresses, std::vector<uint32_t> data, uint32_t dwords = 4) {
  FakeDmcProgram p;
  p.start = start;
  p.mmio_address = std::move(addresses);
  p.mmio_data = std::move(data);
  p.payload_dwords = dwords;
  return p;
}

// A Tiger Lake package: main DMC with a VBLANK_A handler (CTL then HTP), a CLK_MSEC handler and SSP base; pipe A and pipe B DMCs.
FakeDmcPackage tiger_lake_package() {
  FakeDmcPackage pkg;
  pkg.programs.push_back(program(0x80000, {0x8F034, 0x8F004, 0x8F038, 0x8F074},
                                 {kEnable | ctl(kMainDmcEventVblankA), 0x1234, kEnable | ctl(kMainDmcEventClkMsec), 0x5}));
  pkg.programs.push_back(program(0x90000, {0x92034, 0x92004, 0x92074}, {kEnable | ctl(0x20), 0x40, 7}, 3));
  pkg.programs.push_back(program(0x98000, {0x96034, 0x96074}, {kEnable | ctl(0x21), 8}, 2));
  pkg.programs.push_back(program(0x80000, {0x8F074}, {1}, 8));            // main, for any stepping (shadowed by the D0 entry)
  pkg.programs.push_back(program(0x90000, {0x8F074}, {1}, 1));            // pipe A for stepping A only: out of range, never parsed here
  pkg.entries = {{0, 'D', '0', 0}, {0, '*', '*', 3}, {1, 'A', '*', 4}, {1, '*', '*', 1}, {2, '*', '*', 2}, {7, '*', '*', 3}};
  return pkg;
}

void test_selection() {
  const DisplayInfo tgl = base(0x9A60, 12, step('D', 0));
  const std::vector<uint8_t> file = tiger_lake_package().build();
  DmcPackage pkg;
  CHECK(parse(file, tgl, &pkg) == DmcError::None);
  CHECK(pkg.package_version == 2 && pkg.css_version == 0x00020010);
  CHECK(pkg.program[0].present && pkg.program[0].payload.size() == 16 && pkg.program[0].mmio_count == 4);
  CHECK(pkg.program[1].present && pkg.program[1].start == 0x90000 && pkg.program[1].payload.size() == 12);
  CHECK(pkg.program[2].present && pkg.program[2].mmio_address[0] == 0x96034);
  CHECK(!pkg.program[3].present && !pkg.program[4].present);
  // Stepping C1: the "**" main entry (8 dwords).
  CHECK(parse(file, base(0x9A60, 12, step('C', 1)), &pkg) == DmcError::None);
  CHECK(pkg.program[0].payload.size() == 32);
  // Stepping A0: the pipe A entry for stepping A is selected and its MMIO address is out of range.
  CHECK(parse(file, base(0x9A60, 12, step('A', 0)), &pkg) == DmcError::MmioOutOfRange);
  // Rocket Lake has no pipe D; an entry for it is ignored even when broken.
  FakeDmcPackage rkl = tiger_lake_package();
  rkl.programs.push_back(program(0x59000, {0x12345678}, {0}));
  rkl.entries.push_back({4, '*', '*', 5});
  CHECK(parse(rkl.build(), base(0x4C8A, 12, step('C', 0)), &pkg) == DmcError::None);
  CHECK(!pkg.program[4].present);
  CHECK(parse(rkl.build(), tgl, &pkg) == DmcError::MmioOutOfRange);   // Tiger Lake has pipe D
}

void test_skylake_no_firmware_for_step() {
  FakeDmcPackage pkg;
  pkg.package_version = 1;
  FakeDmcProgram p = program(0x80000, {0x8F074, 0x8F004, 0x8F034}, {0x18, 0x8000, 0xC003B400});
  p.header_version = 1;
  pkg.programs.push_back(p);
  pkg.entries = {{0, 'A', '*', -1}, {0, 'B', '*', -1}, {0, '*', '*', 0}};
  const std::vector<uint8_t> file = pkg.build();
  DmcPackage out;
  CHECK(parse(file, base(0x1916, 9, step('H', 0)), &out) == DmcError::None);
  CHECK(out.program[0].present && out.program[0].header_version == 1 && out.program[0].start == 0x80000 && out.program[0].mmio_count == 3);
  CHECK(parse(file, base(0x1916, 9, step('B', 0)), &out) == DmcError::NoMainProgram);
  // No stepping table (Coffee Lake): only "**" applies.
  CHECK(parse(file, base(0x3E9B, 9, Stepping{}), &out) == DmcError::None);
  // A version 1 header on version 12 is refused; a version 3 header on version 9 too.
  FakeDmcPackage v1_on_tgl = pkg;
  v1_on_tgl.package_version = 2;
  CHECK(parse(v1_on_tgl.build(), base(0x9A60, 12, step('D', 0)), &out) == DmcError::BadDmcHeader);
  FakeDmcPackage v3_on_skl = pkg;
  v3_on_skl.programs[0].header_version = 3;
  CHECK(parse(v3_on_skl.build(), base(0x1916, 9, step('H', 0)), &out) == DmcError::BadDmcHeader);
  // Version 1 allows 8 MMIO pairs, and the whole 0x80000-0x8FFFF range.
  FakeDmcPackage nine = pkg;
  nine.programs[0].mmio_address.assign(9, 0x80010);
  nine.programs[0].mmio_data.assign(9, 0);
  CHECK(parse(nine.build(), base(0x1916, 9, step('H', 0)), &out) == DmcError::BadMmioCount);
  FakeDmcPackage low = pkg;
  low.programs[0].mmio_address[0] = 0x80010;
  CHECK(parse(low.build(), base(0x1916, 9, step('H', 0)), &out) == DmcError::None);
  low.programs[0].mmio_address[0] = 0x90000;
  CHECK(parse(low.build(), base(0x1916, 9, step('H', 0)), &out) == DmcError::MmioOutOfRange);
}

void test_header_checks() {
  const DisplayInfo tgl = base(0x9A60, 12, step('D', 0));
  DmcPackage out;
  struct Case {
    const char* what;
    void (*change)(FakeDmcPackage&);
    DmcError expected;
  };
  const Case cases[] = {
      {"CSS length", [](FakeDmcPackage& p) { p.css_header_dwords = 31; }, DmcError::BadCssHeader},
      {"package version", [](FakeDmcPackage& p) { p.package_version = 3; }, DmcError::BadPackageHeader},
      {"package length", [](FakeDmcPackage& p) { p.package_length_override = 99; }, DmcError::BadPackageHeader},
      {"entries", [](FakeDmcPackage& p) { p.entry_count_override = 33; }, DmcError::BadPackageHeader},
      {"signature", [](FakeDmcPackage& p) { p.programs[0].signature = 0x40403E3F; }, DmcError::BadDmcHeader},
      {"header length", [](FakeDmcPackage& p) { p.programs[0].header_length_override = 63; }, DmcError::BadDmcHeader},
      {"header version", [](FakeDmcPackage& p) { p.programs[0].header_version = 2; }, DmcError::BadDmcHeader},
      {"MMIO count 0", [](FakeDmcPackage& p) { p.programs[0].mmio_count_override = 0; }, DmcError::BadMmioCount},
      {"MMIO count 21", [](FakeDmcPackage& p) { p.programs[0].mmio_count_override = 21; }, DmcError::BadMmioCount},
      {"main MMIO range", [](FakeDmcPackage& p) { p.programs[0].mmio_address[3] = 0x8EFFC; }, DmcError::MmioOutOfRange},
      {"pipe MMIO range", [](FakeDmcPackage& p) { p.programs[1].mmio_address[2] = 0x8F074; }, DmcError::MmioOutOfRange},
      {"pipe B range", [](FakeDmcPackage& p) { p.programs[2].mmio_address[1] = 0x98000; }, DmcError::MmioOutOfRange},
      {"payload size", [](FakeDmcPackage& p) { p.programs[0].payload_dwords = 0x6000 / 4 + 1; }, DmcError::PayloadTooLarge},
      {"load range end", [](FakeDmcPackage& p) { p.programs[0].start = 0x86FF8; }, DmcError::LoadAddressOutOfRange},
      {"load range other", [](FakeDmcPackage& p) { p.programs[1].start = 0x80000; }, DmcError::LoadAddressOutOfRange},
      {"empty payload", [](FakeDmcPackage& p) { p.programs[0].payload_dwords = 0; }, DmcError::LoadAddressOutOfRange},
  };
  for (const Case& c : cases) {
    FakeDmcPackage pkg = tiger_lake_package();
    c.change(pkg);
    const DmcError error = parse(pkg.build(), tgl, &out);
    if (error != c.expected) printf("  case %s: got %s\n", c.what, dmc_error_name(error));
    CHECK(error == c.expected);
  }
  // The payload's last dword exactly at the end of the main range is fine.
  FakeDmcPackage edge = tiger_lake_package();
  edge.programs[0].start = 0x86FF0;
  CHECK(parse(edge.build(), tgl, &out) == DmcError::None);
  // An offset that points past the file.
  std::vector<uint8_t> file = tiger_lake_package().build();
  FakeDmcPackage::put32(file, 128 + 16 + 4, 0x10000000);
  CHECK(parse(file, tgl, &out) == DmcError::Truncated);
  CHECK(dmc_error_name(DmcError::OutOfMemory)[0] != '?');
}

void test_truncation_and_bit_flips() {
  const DisplayInfo tgl = base(0x9A60, 12, step('D', 0));
  FakeDmcPackage pkg;
  pkg.programs.push_back(program(0x80000, {0x8F074}, {1}));
  pkg.programs.push_back(program(0x90000, {0x92074}, {2}));
  pkg.entries = {{0, '*', '*', 0}, {1, '*', '*', 1}};
  const std::vector<uint8_t> file = pkg.build();
  DmcPackage out;
  CHECK(parse(file, tgl, &out) == DmcError::None);
  for (size_t length = 0; length < file.size(); ++length) {
    const std::vector<uint8_t> cut(file.begin(), file.begin() + long(length));
    CHECK(parse(cut, tgl, &out) != DmcError::None);
  }
  // Every single-bit flip: no crash or out-of-bounds read (ASan), and whatever is accepted still keeps every rule.
  uint32_t accepted = 0;
  for (size_t bit = 0; bit < file.size() * 8; ++bit) {
    std::vector<uint8_t> flipped = file;
    flipped[bit / 8] = uint8_t(flipped[bit / 8] ^ (1u << (bit % 8)));
    DmcPackage p;
    if (parse(flipped, tgl, &p) != DmcError::None) continue;
    ++accepted;
    for (const DmcProgram& program : p.program) {
      if (!program.present) continue;
      CHECK(program.mmio_count >= 1 && program.mmio_count <= kDmcMaxMmio);
      CHECK(program.payload.size() <= 0x6000);
      for (uint32_t i = 0; i < program.mmio_count; ++i) {
        CHECK((program.mmio_address[i] >= 0x8F000 && program.mmio_address[i] <= 0x8FFFF) ||
              (program.mmio_address[i] >= 0x8E000 + 0x4000 && program.mmio_address[i] <= 0x9FFFF));
      }
    }
  }
  CHECK(accepted > 0);   // payload and name bits do not matter
}

void test_load_tiger_lake() {
  DmaArena arena;
  const DisplayInfo tgl = base(0x9A60, 12, step('D', 0));
  RegisterModel r("mmio", 0x200000);
  IntelDisplaySklDmc dmc(arena, r, tgl);
  CHECK(!dmc.load(1));   // nothing taken yet
  const std::vector<uint8_t> file = tiger_lake_package().build();
  CHECK(dmc.take_image(view(file)) == DmcError::None && dmc.ready());
  r.poke(reg::kDcStateDebug, 0x100);
  CHECK(dmc.load(1u << 0));   // main and pipe A; pipe B's well is off
  // Step 2: the handlers of main and pipe A disabled first.
  std::vector<RegisterModel::Write> disable;
  for (uint32_t i = 0; i < 8; ++i) {
    disable.push_back({0x8F034 + 4 * i, kDmcEvtCtlDisabled});
    disable.push_back({0x8F004 + 4 * i, 0});
  }
  for (uint32_t i = 0; i < 8; ++i) {
    disable.push_back({0x92034 + 4 * i, kDmcEvtCtlDisabled});
    disable.push_back({0x92004 + 4 * i, 0});
  }
  CHECK(starts_with(r, disable));
  // Steps 3 and 4: payload, then the MMIO pairs with the rewrites.
  CHECK(r.wrote_in_order({{0x80000, 0xD0000000}, {0x8000C, 0xD0000003}, {0x90000, 0xD0000000}, {0x90008, 0xD0000002},
                          {0x8F034, kEnable | kDmcEvtCtlDisabled},   // VBLANK_A -> VBLANK_DELAYED_A, which is kept disabled
                          {0x8F004, 0x1234},
                          {0x8F038, kEnable | kDmcEvtCtlDisabled},   // CLK_MSEC kept disabled (ENABLE is sticky: kept as the image has it)
                          {0x8F074, 5},
                          {0x92034, kEnable | kDmcEvtCtlDisabled},   // pipe DMC handlers written disabled
                          {0x92004, 0x40}, {0x92074, 7},
                          {reg::kDcStateDebug, 0x103}}));
  CHECK(r.writes_to(0x96034).empty() && r.writes_to(0x98000).empty());
  CHECK(r.writes_to(reg::kDcCountEn).empty() && r.writes_to(reg::kDmcFqW2PtsCfgSel).empty());
  CHECK(dmc.loaded());
  // One event handler on and off (12.12 DC balance trigger, 10.2 flip queues): the image's value, then the disabled pattern.
  r.clear_log();
  CHECK(dmc.configure_event(1, 0x20, true));
  CHECK(r.wrote_exactly({{0x92034, kEnable | ctl(0x20)}}));
  CHECK(dmc.configure_event(1, 0x20, false));
  CHECK(r.writes_to(0x92034).back() == (kEnable | kDmcEvtCtlDisabled));
  r.clear_log();
  CHECK(!dmc.configure_event(1, 0x3D, true) && r.writes().empty());   // the program has no handler for the event
  CHECK(!dmc.configure_event(1, 0x40, true) && r.writes().empty());   // 0x40 is HTP 0x92004's data, not a handler
  CHECK(!dmc.configure_event(3, 0x20, true) && !dmc.configure_event(9, 0x20, true) && r.writes().empty());   // no pipe C program, no DMC 9
  CHECK(dmc.configure_event(0, kMainDmcEventClkMsec, true) && r.peek(0x8F038) == (kEnable | ctl(kMainDmcEventClkMsec)));
  // Version 12: the pipe DMC is reloaded when its pipe's well comes back.
  r.clear_log();
  CHECK(dmc.reload_pipe(1));
  CHECK(r.writes_to(0x98000).size() == 1 && r.writes_to(0x96034).size() == 2);   // disable, then the pair (disabled)
  CHECK(r.peek(0x96034) == (kEnable | kDmcEvtCtlDisabled));
  CHECK(dmc.reload_pipe(3));   // no program for pipe D: nothing to do
  CHECK(!dmc.reload_pipe(4));
  // A device that reads all-ones.
  r.set_dead(true);
  CHECK(!dmc.load(1));
}

void test_load_alder_lake_s() {
  DmaArena arena;
  const DisplayInfo adls = base(0x4680, 12, step('C', 0));
  FakeDmcPackage pkg;
  pkg.programs.push_back(program(0x80000, {0x8F034, 0x8F004, 0x8F038, 0x8F008, 0x8F03C},
                                 {kEnable | ctl(kMainDmcEventVblankA), 0x99, kEnable | ctl(kMainDmcEventVblankDelayedA), 0x77,
                                  kEnable | ctl(kMainDmcEventClkMsec)}));
  pkg.entries = {{0, '*', '*', 0}};
  RegisterModel r("mmio", 0x200000);
  IntelDisplaySklDmc dmc(arena, r, adls);
  CHECK(dmc.take_image(view(pkg.build())) == DmcError::None);
  CHECK(dmc.load(0));
  // ADL-S: VBLANK_A handler and its HTP written as 0; VBLANK_DELAYED_A kept disabled; CLK_MSEC left as the image says.
  CHECK(r.wrote_in_order({{0x8F034, 0}, {0x8F004, 0}, {0x8F038, kEnable | kDmcEvtCtlDisabled}, {0x8F008, 0x77},
                          {0x8F03C, kEnable | ctl(kMainDmcEventClkMsec)}}));
}

void test_load_alder_lake_p() {
  DmaArena arena;
  const DisplayInfo adlp = base(0x46A0, 13, step('D', 0));
  FakeDmcPackage pkg;
  pkg.programs.push_back(program(0x80000, {0x8F074}, {1}));
  pkg.programs.push_back(program(0x90000, {0x5F034, 0x5F004}, {kEnable | ctl(0x30), 0x10}));
  pkg.programs.push_back(program(0x52000, {0x5F834}, {kEnable | ctl(0x31)}));
  pkg.entries = {{0, '*', '*', 0}, {1, '*', '*', 1}, {3, '*', '*', 2}};
  RegisterModel r("mmio", 0x200000);
  IntelDisplaySklDmc dmc(arena, r, adlp);
  CHECK(dmc.take_image(view(pkg.build())) == DmcError::None);
  CHECK(dmc.load(0b0101));
  // Wa_16015201720: gating disabled for A-D before, re-enabled for C and D after.
  const uint32_t gate = reg::kPipedmcGatingDis.mask();
  CHECK(r.wrote_in_order({{reg::ClkgateDisPslExt(0), gate}, {reg::ClkgateDisPslExt(3), gate}, {0x5F034, kDmcEvtCtlDisabled},
                          {0x5F834, kDmcEvtCtlDisabled}, {0x80000, 0xD0000000}, {0x52000, 0xD0000000}, {0x5F034, kEnable | kDmcEvtCtlDisabled},
                          {0x5F834, kEnable | kDmcEvtCtlDisabled}, {reg::kDcStateDebug, 3}, {reg::ClkgateDisPslExt(2), 0}, {reg::ClkgateDisPslExt(3), 0}}));
  CHECK(r.peek(reg::ClkgateDisPslExt(0)) == gate && r.peek(reg::ClkgateDisPslExt(1)) == gate);
  CHECK(r.writes_to(0x5F434).empty());   // pipe B DMC has no program
  CHECK(dmc_evt_ctl(adlp, 4, 7) == 0x5FC34 + 28 && dmc_evt_htp(adlp, 0, 8) == reg::kNoRegister);
  // Versions 13-14: the pipe C/D MMIO pairs are rewritten when the well comes back; pipe A's are not.
  r.clear_log();
  CHECK(dmc.reload_pipe(2) && r.writes_to(0x5F834).size() == 1 && r.writes_to(0x52000).empty());
  r.clear_log();
  CHECK(dmc.reload_pipe(0) && r.writes().empty());
}

void test_load_later_versions() {
  DmaArena arena;
  FakeDmcPackage pkg;
  pkg.programs.push_back(program(0x80000, {0x8F074}, {1}));
  pkg.entries = {{0, '*', '*', 0}};
  const std::vector<uint8_t> file = pkg.build();
  {
    // Meteor Lake: MTL_PIPEDMC_GATING_DIS for A and B in GEN9_CLKGATE_DIS_0 before loading.
    RegisterModel r("mmio", 0x200000);
    IntelDisplaySklDmc dmc(arena, r, base(0x7D55, 14, step('B', 0)));
    CHECK(dmc.take_image(view(file)) == DmcError::None && dmc.load(0));
    CHECK(r.wrote_in_order({{reg::kGen9ClkgateDis0, (1u << 15) | (1u << 14)}, {0x80000, 0xD0000000}}));
    CHECK(r.writes_to(reg::kDmcFqW2PtsCfgSel).empty());
  }
  {
    // Lunar Lake: the flip-queue timestamp source of each pipe is that pipe.
    RegisterModel r("mmio", 0x200000);
    r.poke(reg::kDmcFqW2PtsCfgSel, 0x77777777);
    IntelDisplaySklDmc dmc(arena, r, base(0x6420, 20, step('A', 0)));
    CHECK(dmc.take_image(view(file)) == DmcError::None && dmc.load(0));
    CHECK(r.peek(reg::kDmcFqW2PtsCfgSel) == 0x73727170);
    CHECK(r.writes_to(reg::kDcCountEn).empty());
  }
  {
    // Nova Lake: DC_COUNT_EN.
    RegisterModel r("mmio", 0x200000);
    IntelDisplaySklDmc dmc(arena, r, base(0xD740, 35, step('A', 0)));
    CHECK(dmc.take_image(view(file)) == DmcError::None && dmc.load(0));
    CHECK(r.writes_to(reg::kDcCountEn) == std::vector<uint64_t>{1u << 31});
  }
}

void test_pipe_enable() {
  DmaArena arena;
  FakeDmcPackage pkg;
  pkg.programs.push_back(program(0x80000, {0x8F074}, {1}));
  pkg.programs.push_back(program(0x90000, {0x5F074}, {2}));
  pkg.entries = {{0, '*', '*', 0}, {1, '*', '*', 1}};
  const std::vector<uint8_t> file = pkg.build();
  CHECK(dmc_evt_ctl_disabled(0x12345678) == kDmcEvtCtlDisabled && dmc_evt_ctl_disabled(kEnable | 0x5678) == (kEnable | kDmcEvtCtlDisabled));
  {
    // Version 13: PIPEDMC_CONTROL(pipe) bit 0; pipe B has no program.
    RegisterModel r("mmio", 0x200000);
    const DisplayInfo adlp = base(0x46A0, 13, step('D', 0));
    IntelDisplaySklDmc dmc(arena, r, adlp);
    CHECK(dmc.take_image(view(file)) == DmcError::None);
    CHECK(dmc.enable_pipe(0) && r.writes().empty());   // not loaded yet: nothing
    CHECK(dmc.load(1));
    r.clear_log();
    CHECK(dmc.enable_pipe(0) && r.wrote_exactly({{reg::PipedmcControl(0), 1}}));
    CHECK(dmc.enable_pipe(1) && r.wrote_exactly({{reg::PipedmcControl(0), 1}}));
    CHECK(dmc.disable_pipe(0) && r.peek(reg::PipedmcControl(0)) == 0);
    CHECK(!dmc.enable_pipe(4) && !dmc.disable_pipe(7));
    CHECK(pipedmc_interrupt_mask(adlp) == 0);
  }
  {
    // Version 14: one MTL_PIPEDMC_CONTROL bit per pipe.
    RegisterModel r("mmio", 0x200000);
    IntelDisplaySklDmc dmc(arena, r, base(0x7D55, 14, step('B', 0)));
    CHECK(dmc.take_image(view(file)) == DmcError::None && dmc.load(1));
    r.poke(reg::kMtlPipedmcControl, 1u << 4);
    CHECK(dmc.enable_pipe(0) && r.peek(reg::kMtlPipedmcControl) == ((1u << 4) | 1u));
    CHECK(dmc.disable_pipe(0) && r.peek(reg::kMtlPipedmcControl) == (1u << 4));
    r.set_dead(true);
    CHECK(!dmc.enable_pipe(0));
  }
  {
    // Version 20, 30, 35: flip queues reset, interrupts cleared and unmasked, then the enable bit; the reverse on disable.
    const struct {
      uint16_t id;
      uint8_t version;
      uint32_t mask;
    } cases[] = {{0x6420, 20, 0xB}, {0xB080, 30, 0xF}, {0xD740, 35, 0xC}};
    for (const auto& c : cases) {
      RegisterModel r("mmio", 0x200000);
      const DisplayInfo info = base(c.id, c.version, step('A', 0));
      CHECK(pipedmc_interrupt_mask(info) == c.mask);
      IntelDisplaySklDmc dmc(arena, r, info);
      CHECK(dmc.take_image(view(file)) == DmcError::None && dmc.load(1));
      r.poke(0x5F078, 0x80000000);   // a flip queue left enabled
      r.clear_log();
      CHECK(dmc.enable_pipe(0));
      CHECK(r.wrote_in_order({{0x5F078, 0}, {0x5F120, 0}, {0x5F124, 0}, {0x5F128, 0}, {0x5F188, 0}, {0x5F0A0, 0},
                              {reg::PipedmcInterrupt(0), c.mask}, {reg::PipedmcInterruptMask(0), ~c.mask}, {reg::kMtlPipedmcControl, 1}}));
      r.clear_log();
      CHECK(dmc.disable_pipe(0));
      CHECK(r.wrote_in_order({{reg::kMtlPipedmcControl, 0}, {reg::PipedmcInterruptMask(0), 0xFFFFFFFF}, {reg::PipedmcInterrupt(0), c.mask},
                              {0x5F078, 0}, {0x5F0A0, 0}}));
    }
  }
}

void test_counters() {
  CHECK(dc_counter_registers(base(0x1916, 9, Stepping{})).dc5 == 0x80030 && dc_counter_registers(base(0x1916, 9, Stepping{})).dc6 == 0x8002C);
  CHECK(dc_counter_registers(base(0x3184, 10, Stepping{})).dc5 == 0x80038 && dc_counter_registers(base(0x3184, 10, Stepping{})).dc6 == reg::kNoRegister);
  CHECK(dc_counter_registers(base(0x8A52, 11, Stepping{})).dc6 == 0x8002C);
  CHECK(dc_counter_registers(base(0x46A0, 13, Stepping{})).dc5 == 0x101084 && dc_counter_registers(base(0x46A0, 13, Stepping{})).dc6 == 0x101088);
  CHECK(dc_counter_registers(base(0x4905, 12, Stepping{})).dc5 == 0x134154 && dc_counter_registers(base(0x4905, 12, Stepping{})).dc6 == reg::kNoRegister);
  CHECK(dc_counter_registers(base(0x7D55, 14, Stepping{})).dc5 == 0x134154 && dc_counter_registers(base(0x7D55, 14, Stepping{})).dc3co == reg::kNoRegister);
  const DcCounterRegisters nvl = dc_counter_registers(base(0xD740, 35, Stepping{}));
  CHECK(nvl.dc5 == 0x134154 && nvl.dc3co == 0x8F05C && nvl.dc3co_residency == 0x457B8);
  DmaArena arena;
  RegisterModel r("mmio", 0x200000);
  r.poke(0x134154, 11);
  r.poke(0x8F05C, 22);
  r.poke(0x457B8, 33);
  IntelDisplaySklDmc dmc(arena, r, base(0xD740, 35, Stepping{}));
  DcCounters counters;
  CHECK(dmc.read_counters(&counters) && counters.dc5 == 11 && counters.dc6 == 0 && counters.dc3co == 22 && counters.dc3co_residency == 33);
  r.set_dead(true);
  CHECK(!dmc.read_counters(&counters));
}

void test_take_from_source() {
  DmaArena arena;
  const DisplayInfo adlp = base(0x46A0, 13, step('D', 0));
  FakeDmcPackage pkg;
  pkg.programs.push_back(program(0x80000, {0x8F074}, {1}));
  pkg.entries = {{0, '*', '*', 0}};
  const std::vector<uint8_t> file = pkg.build();
  RegisterModel r("mmio", 0x200000);
  {
    // Only the fallback name is there.
    const hardware::driver::MemoryFirmwareSource::Image images[] = {{"i915/adlp_dmc_ver2_16.bin", view(file)}};
    hardware::driver::MemoryFirmwareSource source{ArrayView<const hardware::driver::MemoryFirmwareSource::Image>(images)};
    IntelDisplaySklDmc dmc(arena, r, adlp);
    CHECK(dmc.take(source) == DmcError::None && dmc.ready());
    CHECK(dmc.program(0) != nullptr && dmc.program(1) == nullptr && dmc.program(9) == nullptr);
  }
  {
    hardware::driver::MemoryFirmwareSource none{ArrayView<const hardware::driver::MemoryFirmwareSource::Image>()};
    IntelDisplaySklDmc dmc(arena, r, adlp);
    CHECK(dmc.take(none) == DmcError::NoFile && !dmc.ready());
    CHECK(!dmc.fused_off());
  }
  {
    // A broken image under the right name: refused, not ready.
    std::vector<uint8_t> broken = file;
    broken[4] = 31;
    const hardware::driver::MemoryFirmwareSource::Image images[] = {{"i915/adlp_dmc.bin", view(broken)}};
    hardware::driver::MemoryFirmwareSource source{ArrayView<const hardware::driver::MemoryFirmwareSource::Image>(images)};
    IntelDisplaySklDmc dmc(arena, r, adlp);
    CHECK(dmc.take(source) == DmcError::BadCssHeader && !dmc.ready() && !dmc.load(0));
  }
  {
    DisplayInfo fused = adlp;
    fused.has_dmc = false;
    hardware::driver::MemoryFirmwareSource none{ArrayView<const hardware::driver::MemoryFirmwareSource::Image>()};
    IntelDisplaySklDmc dmc(arena, r, fused);
    CHECK(dmc.fused_off());
    DisplayInfo unknown;
    IntelDisplaySklDmc nothing(arena, r, unknown);
    CHECK(nothing.take(none) == DmcError::NoFile);
  }
}

}  // namespace

int main() {
  test_selection();
  test_skylake_no_firmware_for_step();
  test_header_checks();
  test_truncation_and_bit_flips();
  test_load_tiger_lake();
  test_load_alder_lake_s();
  test_load_alder_lake_p();
  test_load_later_versions();
  test_pipe_enable();
  test_counters();
  test_take_from_source();
  if (g_failed) {
    printf("IntelDisplaySklDmcTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplaySklDmcTest: all passed\n");
  return 0;
}
