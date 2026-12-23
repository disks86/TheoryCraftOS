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

// The video BIOS of the R300 unit (AMD/R300/AmdR300Bios) against made-up COMBIOS and AtomBIOS images and a register model:
// docs/Hardware/AMD/R300.md 7.1 steps 5 to 7 and R300.Combios.md 1 to 5 and 10 (the kind each family takes, the source order, the posted
// test, the COMBIOS scripts with the DYN_CLK_1 resume rule for the subsystem IDs, ASIC_Init then SpeedFanControl with a zeroed parameter
// space, the PLL table and the fallback limits, connectors, start-up I2C buses, IntegratedSystemInfo, scratch save and restore), with
// truncated and bit-flipped images and an allocator that runs out.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeAmdAtomImage.hpp"
#include "FakeAmdR300Chip.hpp"
#include "FakeAmdRadeonBios.hpp"
#include "FakeAmdRadeonCombios.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Bios.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_r300;
using namespace drivertest;
namespace ar = hardware::amd_radeon;
namespace at = amdatomtest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

// COMBIOS header pointers (Combios 2).
constexpr uint8_t kPAsicInit1 = 0x0C, kPPllInfo = 0x30, kPDynClk1 = 0x52;

AmdR300Chip make(uint16_t id, uint16_t sv = 0, uint16_t sd = 0) {
  BusFacts bus;
  bus.pcie_capability = true;
  bus.subsystem_vendor = sv;
  bus.subsystem_device = sd;
  AmdR300Chip chip;
  if (!AmdR300Chip::identify(id, bus, &chip)) CHECK(false);
  return chip;
}

FakeMc fake_mc(const AmdR300Chip& chip) {
  switch (chip.mc_space()) {
    case McSpace::R420: return FakeMc::R420;
    case McSpace::Rv515: return FakeMc::Rv515;
    case McSpace::Rs600: return FakeMc::Rs600;
    case McSpace::Rs400: return FakeMc::Rs400;
    case McSpace::Rs690: return FakeMc::Rs690;
    case McSpace::Mmio: return FakeMc::None;
  }
  return FakeMc::None;
}

struct Rig {
  explicit Rig(const AmdR300Chip& c, allocators::IAllocator& allocator = host_allocator())
      : chip(c), model("mmio", 0x10000), spaces(model, fake_mc(chip), chip.pcie_index_mask()), access(model, chip, time),
        bios(access, allocator) {}
  AmdR300Chip chip;
  RegisterModel model;
  FakeAmdR300Spaces spaces;
  FakeDriverTime time;
  AmdR300Access access;
  AmdR300Bios bios;
};

ConstByteView view(const std::vector<uint8_t>& bytes) { return ConstByteView(bytes.data(), bytes.size()); }

// An AtomBIOS image: the builder's layout plus the PCI data structure every image source checks (Combios 1 / RadeonKmsCore 7.2).
std::vector<uint8_t> finish_atom(at::ImageBuilder& b) {
  std::vector<uint8_t> out = b.build();
  out[0x18] = 0xC0;
  out[0x19] = 0x01;
  out[0x1C0] = 'P', out[0x1C1] = 'C', out[0x1C2] = 'I', out[0x1C3] = 'R';
  out[0x1C0 + 0x14] = 0;   // x86 code
  return out;
}

// The legacy FirmwareInfo 1.4 body (AtomBios.DataTables.md), written by structure offset.
std::vector<uint8_t> firmware_body() {
  std::vector<uint8_t> b(89 - 4, 0);
  auto u16 = [&](uint32_t off, uint32_t v) { b.at(off - 4) = static_cast<uint8_t>(v), b.at(off - 3) = static_cast<uint8_t>(v >> 8); };
  auto u32 = [&](uint32_t off, uint32_t v) { u16(off, v & 0xFFFF), u16(off + 2, v >> 16); };
  u32(0x04, 0x01020304);
  u32(0x08, 50000);    // default engine clock
  u32(0x0C, 40000);    // default memory clock
  u32(0x18, 110000);   // max engine PLL out
  u32(0x1C, 120000);   // max memory PLL out
  u32(0x20, 130000);   // max pixel PLL out
  u32(0x38, 50000);    // min pixel PLL out
  u16(0x3C, 1000), u16(0x3E, 3000);
  u16(0x42, 1100), u16(0x44, 3100), u16(0x46, 40000);
  u16(0x4A, 2000), u16(0x4C, 4000);
  u16(0x52, 2700);     // reference
  return b;
}

// ASIC_Init copies PS[0] (the default engine clock) to REG[0x100]; SpeedFanControl copies its PS[0] to REG[0x101].
std::vector<uint8_t> atom_image(bool asic_init = true, bool speed_fan = true) {
  at::ImageBuilder b;
  (void)b.data(hardware::amd_atom::data::kFirmwareInfo, firmware_body(), 1, 4);
  if (asic_init) (void)b.command(0, {at::kMove + at::kDReg, at::attr(at::kSPs), 0x00, 0x01, 0, at::kEot}, 0, 64);
  if (speed_fan) (void)b.command(0x39, {at::kMove + at::kDReg, at::attr(at::kSPs), 0x01, 0x01, 0, at::kEot}, 0, 64);
  return finish_atom(b);
}

std::vector<uint8_t> combios_pll_image(uint8_t revision) {
  CombiosRomBuilder b;
  const uint32_t pll = b.table(kPPllInfo, 0x70);
  b.put8(pll, revision);
  b.put16(pll + 0x08, 0);        // memory clock: 200 MHz default
  b.put16(pll + 0x0A, 27500);    // engine clock
  b.put16(pll + 0x0E, 2700), b.put16(pll + 0x10, 12), b.put32(pll + 0x12, 20000), b.put32(pll + 0x16, 0);
  b.put16(pll + 0x1A, 2700), b.put16(pll + 0x1C, 6), b.put32(pll + 0x1E, 10000), b.put32(pll + 0x22, 40000);
  b.put16(pll + 0x26, 2700), b.put16(pll + 0x28, 7), b.put32(pll + 0x2A, 11000), b.put32(pll + 0x2E, 41000);
  b.put32(pll + 0x36, 60), b.put32(pll + 0x3A, 600);
  return b.image;
}

// ---------------------------------------------------------------------------------------------------------------------------------------

void test_rules() {
  CHECK(bios_rule(make(0x4144)) == BiosRule::CombiosOnly);   // R300
  CHECK(bios_rule(make(0x4150)) == BiosRule::CombiosOnly);   // RV350
  CHECK(bios_rule(make(0x5A41)) == BiosRule::CombiosOnly);   // RS400
  CHECK(bios_rule(make(0x5954)) == BiosRule::CombiosOnly);   // RS480
  CHECK(bios_rule(make(0x4A49)) == BiosRule::Either);        // R420
  CHECK(bios_rule(make(0x7140)) == BiosRule::AtomOnly);      // RV515
  CHECK(bios_rule(make(0x791E)) == BiosRule::AtomOnly);      // RS690
  for (uint32_t s = 0; s <= static_cast<uint32_t>(BiosStatus::NoClocks); ++s) CHECK(bios_status_name(static_cast<BiosStatus>(s))[0] != 'u');
}

void test_kinds() {
  const std::vector<uint8_t> combios = CombiosRomBuilder().image, atom = atom_image();
  {
    Rig rig(make(0x4144));
    CHECK(!rig.bios.present() && rig.bios.atom_runner() == nullptr);
    CHECK(rig.bios.adopt(view(combios)) == BiosStatus::Ok && rig.bios.present() && !rig.bios.atom() && rig.bios.combios() != nullptr);
    CHECK(rig.bios.atom_runner() == nullptr && rig.bios.atom_image() == nullptr && rig.bios.source() == ar::BiosSource::Platform);
    CHECK(rig.bios.adopt(view(atom)) == BiosStatus::NeedCombios && !rig.bios.present() && rig.bios.image().size() == 0);
  }
  {
    Rig rig(make(0x7140));
    CHECK(rig.bios.adopt(view(combios)) == BiosStatus::NeedAtom && !rig.bios.present());
    CHECK(rig.bios.adopt(view(atom)) == BiosStatus::Ok && rig.bios.atom() && rig.bios.atom_runner() != nullptr && rig.bios.combios() == nullptr);
  }
  {
    Rig rig(make(0x4A49));
    CHECK(rig.bios.adopt(view(combios)) == BiosStatus::Ok && !rig.bios.atom());
    CHECK(rig.bios.adopt(view(atom)) == BiosStatus::Ok && rig.bios.atom() && rig.bios.combios() == nullptr);
  }
  {
    // Bad images: no signature, x86 code type wrong, no header; an AtomBIOS the interpreter refuses (no ATI magic).
    Rig rig(make(0x7140));
    std::vector<uint8_t> bad = atom;
    bad[0] = 0;
    CHECK(rig.bios.adopt(view(bad)) == BiosStatus::BadImage);
    bad = atom;
    bad[0x1C0 + 0x14] = 1;
    CHECK(rig.bios.adopt(view(bad)) == BiosStatus::BadImage);
    bad = atom;
    bad[0x48] = bad[0x49] = 0;
    CHECK(rig.bios.adopt(view(bad)) == BiosStatus::BadImage);
    bad = atom;
    bad[0x31] = 'X';   // the " 761295520" signature
    CHECK(rig.bios.adopt(view(bad)) == BiosStatus::BadAtom && !rig.bios.present() && rig.bios.atom_runner() == nullptr);
    CHECK(rig.bios.adopt(view(atom)) == BiosStatus::Ok);
  }
  {
    FailingAllocator failing;
    Rig rig(make(0x4144), failing);
    CHECK(rig.bios.adopt(view(combios)) == BiosStatus::OutOfMemory && !rig.bios.present());
  }
}

void test_sources() {
  {
    Rig rig(make(0x4144));
    FakeAmdRadeonBiosSources sources;
    sources.expansion_image = CombiosRomBuilder().image;
    CHECK(rig.bios.read(sources) == BiosStatus::Ok && rig.bios.source() == ar::BiosSource::ExpansionRom);
    CHECK(sources.calls == "AVE");   // ATRM, VFCT, then the expansion ROM (RadeonKmsCore 7.2)
    CHECK(rig.bios.image().size() == sources.expansion_image.size());
  }
  {
    Rig rig(make(0x4144));
    FakeAmdRadeonBiosSources sources;
    sources.vfct_image = atom_image();   // an AtomBIOS from VFCT on an R300: refused
    CHECK(rig.bios.read(sources) == BiosStatus::NeedCombios && !rig.bios.present());
  }
  {
    Rig rig(make(0x4144));
    FakeAmdRadeonBiosSources sources;
    CHECK(rig.bios.read(sources) == BiosStatus::NoImage && !rig.bios.present());
    CHECK(sources.calls.back() == 'P');
  }
  {
    Rig rig(make(0x4144));
    FakeAmdRadeonBiosSources sources;
    std::vector<uint8_t> bad = CombiosRomBuilder().image;
    bad[0x48] = bad[0x49] = 0;
    sources.atrm_image = bad;
    CHECK(rig.bios.read(sources) == BiosStatus::BadImage && !rig.bios.present());
  }
}

void test_posted_and_combios_post() {
  CombiosRomBuilder b;
  const uint32_t s1 = b.table(kPAsicInit1, 16);
  b.put16(s1, static_cast<uint16_t>(0u << 13 | 0x0200));
  b.put32(s1 + 2, 0x11);
  b.put16(s1 + 6, 0);
  const uint32_t dyn = b.table(kPDynClk1, 8);
  b.put(dyn, {0x2D, 0x55, 0, 0, 0, 0});   // PLL[0x2D] = 0x55
  {
    Rig rig(make(0x4144));
    BiosPostReport report;
    CHECK(rig.bios.post(false, nullptr, &report) == BiosStatus::NoBios && !report.ran);
    CHECK(rig.bios.adopt(b.view()) == BiosStatus::Ok);
    // Not posted: no CRTC enabled and CONFIG_MEMSIZE 0.
    CHECK(!rig.bios.posted(false, false));
    CHECK(rig.bios.post_if_needed(false, false, nullptr, &report) == BiosStatus::Ok && report.ran && report.script == ar::ScriptStatus::Ok);
    CHECK(rig.model.peek(0x0200) == 0x11 && rig.spaces.pll(0x2D) == 0x55);
    // Posted (CONFIG_MEMSIZE set): nothing runs.
    rig.model.poke(0x0200, 0);
    rig.model.poke(0x00F8, 64u << 20);
    CHECK(rig.bios.posted(false, false));
    CHECK(rig.bios.post_if_needed(false, false, nullptr, &report) == BiosStatus::Ok && !report.ran && rig.model.peek(0x0200) == 0);
    // CRTC_GEN_CNTL enable alone is posted too; the Apple EFI exception says not posted.
    rig.model.poke(0x00F8, 0);
    rig.model.poke(0x0050, 1u << 25);
    CHECK(rig.bios.posted(false, false) && !rig.bios.posted(false, true));
  }
  // DYN_CLK_1 is skipped on resume only on the boards that hang (RS480 103c:308b); the subsystem IDs reach the check.
  for (bool hanging : {false, true}) {
    for (bool resume : {false, true}) {
      Rig rig(make(0x5954, 0x103C, hanging ? 0x308B : 0x1234));
      CHECK(rig.bios.adopt(b.view()) == BiosStatus::Ok);
      BiosPostReport report;
      CHECK(rig.bios.post(resume, nullptr, &report) == BiosStatus::Ok && report.ran);
      CHECK((rig.spaces.pll(0x2D) == 0x55) == !(hanging && resume));
    }
  }
  {
    // A script that runs past the image: PostFailed with the script status kept.
    CombiosRomBuilder t;
    const uint32_t at = static_cast<uint32_t>(t.image.size()) - 4;
    t.put16(CombiosRomBuilder::kHeader + kPAsicInit1, static_cast<uint16_t>(at));
    t.put16(at, static_cast<uint16_t>(0u << 13 | 0x0200));
    t.put16(at + 2, 1);
    Rig rig(make(0x4144));
    CHECK(rig.bios.adopt(t.view()) == BiosStatus::Ok);
    BiosPostReport report;
    CHECK(rig.bios.post(false, nullptr, &report) == BiosStatus::PostFailed && report.script != ar::ScriptStatus::Ok);
  }
}

void test_atom_post() {
  {
    Rig rig(make(0x7140));
    CHECK(rig.bios.adopt(view(atom_image())) == BiosStatus::Ok);
    rig.model.poke(0x0404, 0xFFFF);
    BiosPostReport report;
    CHECK(rig.bios.post(false, nullptr, &report) == BiosStatus::Ok && report.ran);
    CHECK(report.atom == hardware::AtomBios::Status::Ok && report.speed_fan == ar::AtomCall::Ok);
    CHECK(rig.model.peek(0x0400) == 50000);   // ASIC_Init saw the default engine clock in PS[0]
    CHECK(rig.model.peek(0x0404) == 0);       // SpeedFanControl ran with a zeroed parameter space
  }
  {
    Rig rig(make(0x4A49));
    CHECK(rig.bios.adopt(view(atom_image(true, false))) == BiosStatus::Ok);
    BiosPostReport report;
    CHECK(rig.bios.post(false, nullptr, &report) == BiosStatus::Ok && report.speed_fan == ar::AtomCall::NotApplicable);
    CHECK(rig.model.peek(0x0400) == 50000);
  }
  {
    Rig rig(make(0x7140));
    CHECK(rig.bios.adopt(view(atom_image(false, true))) == BiosStatus::Ok);
    BiosPostReport report;
    CHECK(rig.bios.post(false, nullptr, &report) == BiosStatus::PostFailed && report.atom == hardware::AtomBios::Status::NoTable);
    CHECK(report.speed_fan == ar::AtomCall::NotApplicable && rig.model.peek(0x0404) == 0);
  }
  {
    // The interpreter's register window: dword indices to byte offsets; indices whose offset does not fit are dropped.
    Rig rig(make(0x7140));
    AmdR300AtomHost host(rig.access);
    host.write_register(0x100, 7);
    CHECK(rig.model.peek(0x400) == 7 && host.read_register(0x100) == 7);
    host.write_register(0x40000000u, 1);
    CHECK(host.read_register(0xFFFFFFFFu) == 0 && host.out_of_range() == 2);
    host.write_pll(0x2D, 3);
    CHECK(rig.spaces.pll(0x2D) == 3 && host.read_pll(0x2D) == 3);
  }
}

void test_clocks() {
  {
    Rig rig(make(0x4144));
    CHECK(rig.bios.adopt(view(combios_pll_image(10))) == BiosStatus::Ok);
    BiosClocks c;
    CHECK(rig.bios.clocks(&c) == BiosStatus::Ok && c.from_bios);
    CHECK(c.pixel.reference_freq == 2700 && c.pixel.reference_div == 12 && c.pixel.pll_out_min == 20000 && c.pixel.pll_in_min == 60 &&
          c.pixel.pll_in_max == 600);
    CHECK(c.engine.reference_div == 6 && c.engine.pll_out_max == 40000 && c.engine.pll_in_min == 40);   // revision 10: engine input default
    CHECK(c.memory.reference_div == 7 && c.memory.pll_out_min == 11000);
    CHECK(c.default_mclk == 20000 && c.default_sclk == 27500 && c.max_pixel_clock == 35000);
    CHECK(c.pixel.min_post_div == 1 && c.pixel.max_post_div == 16);   // P1PLL legacy divider ranges
  }
  {
    // Revision 9: the pixel input range is the default too.
    Rig rig(make(0x4144));
    CHECK(rig.bios.adopt(view(combios_pll_image(9))) == BiosStatus::Ok);
    BiosClocks c;
    CHECK(rig.bios.clocks(&c) == BiosStatus::Ok && c.pixel.pll_in_min == 40 && c.pixel.pll_in_max == 500);
  }
  {
    // A PLL table that runs past the image.
    CombiosRomBuilder b;
    b.put16(CombiosRomBuilder::kHeader + kPPllInfo, static_cast<uint16_t>(b.image.size() - 0x10));
    Rig rig(make(0x4144));
    CHECK(rig.bios.adopt(b.view()) == BiosStatus::Ok);
    BiosClocks c;
    CHECK(rig.bios.clocks(&c) == BiosStatus::NoClocks && !c.from_bios);
  }
  {
    // No BIOS: the fallback limits with the reference dividers in the PLLs (IGP: 14.32 MHz).
    Rig rig(make(0x5A41));
    rig.spaces.set_pll(0x03, 0x2005);   // PPLL_REF_DIV bits 9:0 = 5
    rig.spaces.set_pll(0x0A, 0x1209);   // M_SPLL_REF_FB_DIV bits 7:0 = 9
    BiosClocks c;
    CHECK(rig.bios.clocks(&c) == BiosStatus::Ok && !c.from_bios);
    // RS400 follows R420 in the family order, so it takes the R420 VCO range (RadeonKmsCore 12.2 compares families).
    CHECK(c.pixel.reference_freq == 1432 && c.pixel.reference_div == 5 && c.pixel.pll_out_min == 20000 && c.pixel.pll_out_max == 50000);
    CHECK(c.engine.reference_freq == 1432 && c.engine.reference_div == 9 && c.memory.reference_div == 9 && c.max_pixel_clock == 50000);
  }
  {
    Rig rig(make(0x4144));   // R300 without a BIOS: 27 MHz, VCO 125-350 MHz, input 0.4-5 MHz
    rig.spaces.set_pll(0x03, 7);
    BiosClocks c;
    CHECK(rig.bios.clocks(&c) == BiosStatus::Ok && !c.from_bios);
    CHECK(c.pixel.reference_freq == 2700 && c.pixel.reference_div == 7 && c.pixel.pll_out_min == 12500 && c.pixel.pll_out_max == 35000 &&
          c.pixel.pll_in_min == 40 && c.pixel.pll_in_max == 500 && c.max_pixel_clock == 35000);
  }
  {
    // R420 with a COMBIOS that has no PLL table: R420 range, discrete reference, a reference divider below 2 becomes 12.
    Rig rig(make(0x4A49));
    CHECK(rig.bios.adopt(view(CombiosRomBuilder().image)) == BiosStatus::Ok);
    rig.spaces.set_pll(0x03, 1);
    BiosClocks c;
    CHECK(rig.bios.clocks(&c) == BiosStatus::Ok && !c.from_bios);
    CHECK(c.pixel.reference_freq == 2700 && c.pixel.reference_div == 12 && c.pixel.pll_out_min == 20000 && c.pixel.pll_in_max == 1350);
  }
  {
    // AtomBIOS FirmwareInfo.
    Rig rig(make(0x7140));
    CHECK(rig.bios.adopt(view(atom_image())) == BiosStatus::Ok);
    BiosClocks c;
    CHECK(rig.bios.clocks(&c) == BiosStatus::Ok && c.from_bios);
    CHECK(c.pixel.reference_freq == 2700 && c.pixel.pll_out_min == 50000 && c.pixel.pll_out_max == 130000 && c.pixel.pll_in_min == 2000);
    CHECK(c.engine.pll_out_max == 110000 && c.memory.pll_out_min == 40000 && c.default_sclk == 50000 && c.default_mclk == 40000);
    CHECK(c.pixel.min_post_div == 2 && c.pixel.max_post_div == 0x7F);   // AVIVO divider ranges
  }
  {
    at::ImageBuilder b;   // no FirmwareInfo
    Rig rig(make(0x7140));
    CHECK(rig.bios.adopt(view(finish_atom(b))) == BiosStatus::Ok);
    BiosClocks c;
    CHECK(rig.bios.clocks(&c) == BiosStatus::NoClocks);
  }
}

void test_connectors_and_i2c() {
  ar::BoardIdentity identity;
  {
    Rig rig(make(0x4144));
    ar::CombiosConnectors list;
    // No ROM: the built-in table of the board.
    CHECK(rig.bios.combios_connectors(identity, &list) && list.count > 0);
    CHECK(rig.bios.adopt(view(CombiosRomBuilder().image)) == BiosStatus::Ok);
    CHECK(rig.bios.combios_connectors(identity, &list) && list.count > 0);
    hardware::amd_atom::AtomBoardConnectors atom;
    CHECK(rig.bios.atom_connectors(&atom) == hardware::amd_atom::AtomError::TableMissing);
    ar::CombiosI2cBus buses[6];
    CHECK(rig.bios.i2c_buses(buses) == 3 && buses[2].kind == ar::CombiosI2cBus::Kind::MmEngine);   // R300: DVI, VGA, MM I2C
  }
  {
    Rig rig(make(0x4150));
    ar::CombiosI2cBus with_rom[6], without_rom[6];
    const uint32_t n = rig.bios.i2c_buses(without_rom);
    CHECK(n == 4 && without_rom[3].id == static_cast<uint8_t>(ar::DdcLine::Monid));
    CHECK(rig.bios.adopt(view(CombiosRomBuilder().image)) == BiosStatus::Ok);
    CHECK(rig.bios.i2c_buses(with_rom) == n);
    for (uint32_t i = 0; i < n; ++i) CHECK(with_rom[i] == without_rom[i]);
  }
  {
    Rig rig(make(0x5A41));
    ar::CombiosI2cBus buses[6];
    CHECK(rig.bios.i2c_buses(buses) == 4 && buses[3].id == static_cast<uint8_t>(ar::DdcLine::Crt2));
  }
  {
    Rig rig(make(0x7140));
    ar::CombiosI2cBus buses[6];
    CHECK(rig.bios.i2c_buses(buses) == 0);
    CHECK(rig.bios.adopt(view(atom_image())) == BiosStatus::Ok);
    ar::CombiosConnectors list;
    CHECK(!rig.bios.combios_connectors(identity, &list) && list.count == 0 && rig.bios.i2c_buses(buses) == 0);
    hardware::amd_atom::AtomBoardConnectors atom;
    CHECK(rig.bios.atom_connectors(&atom) == hardware::amd_atom::AtomError::TableMissing);   // no SupportedDevicesInfo in this image
  }
}

void test_igp_info() {
  auto image = [](uint8_t crev, uint32_t sideport) {
    at::ImageBuilder b;
    std::vector<uint8_t> body(0x38 - 4, 0);
    auto u32 = [&](uint32_t off, uint32_t v) { for (int i = 0; i < 4; ++i) body.at(off - 4 + i) = static_cast<uint8_t>(v >> (8 * i)); };
    u32(0x04, 40000);
    if (crev == 1) {
      u32(0x08, sideport);                                    // ulBootUpMemoryClock
      body.at(0x2A - 4) = 0x90, body.at(0x2B - 4) = 0x01;     // usK8MemoryClock 400
      body.at(0x24 - 4) = 0xE8, body.at(0x25 - 4) = 0x03;     // usFSBClock 1000
      body.at(0x35 - 4) = 16;                                 // ucHTLinkWidth
    } else {
      u32(0x10, 66700);                                       // ulBootUpUMAClock
      u32(0x14, sideport);                                    // ulBootUpSidePortClock
    }
    (void)b.data(hardware::amd_atom::data::kIntegratedSystemInfo, body, 1, crev);
    return finish_atom(b);
  };
  {
    Rig rig(make(0x791E));
    IgpSystemInfo info;
    bool sideport = true;
    CHECK(!rig.bios.igp_system_info(&info, &sideport) && !sideport && info.crev == 0);   // no BIOS
    CHECK(rig.bios.adopt(view(image(1, 33300))) == BiosStatus::Ok);
    CHECK(rig.bios.igp_system_info(&info, &sideport) && sideport && info.crev == 1);
    CHECK(info.boot_memory_clock_10khz == 33300 && info.k8_memory_clock_mhz == 400 && info.fsb_clock_mhz == 1000 && info.ht_link_width == 16);
    CHECK(rig.bios.adopt(view(image(2, 0))) == BiosStatus::Ok);
    CHECK(rig.bios.igp_system_info(&info, &sideport) && !sideport && info.crev == 2 && info.boot_uma_clock_10khz == 66700);
    CHECK(rig.bios.adopt(view(image(2, 26600))) == BiosStatus::Ok);
    CHECK(rig.bios.igp_system_info(&info, &sideport) && sideport && info.boot_sideport_clock_10khz == 26600);
    CHECK(rig.bios.adopt(view(image(5, 0))) == BiosStatus::Ok);   // a revision with another layout
    CHECK(!rig.bios.igp_system_info(&info, &sideport) && info.crev == 0);
  }
  {
    Rig rig(make(0x7140));   // not an RS690/RS740
    CHECK(rig.bios.adopt(view(image(1, 33300))) == BiosStatus::Ok);
    IgpSystemInfo info;
    bool sideport = false;
    CHECK(!rig.bios.igp_system_info(&info, &sideport));
  }
}

void test_scratch() {
  {
    Rig rig(make(0x4144));
    for (uint32_t i = 0; i < 8; ++i) rig.model.poke(0x0010 + 4 * i, 0x100 + i);
    rig.bios.save_scratch();
    for (uint32_t i = 0; i < 8; ++i) rig.model.poke(0x0010 + 4 * i, 0);
    rig.bios.restore_scratch();
    for (uint32_t i = 0; i < 8; ++i) CHECK(rig.model.peek(0x0010 + 4 * i) == 0x100 + i);
    // COMBIOS start-up bits (Combios 10): BIOS_7 DRV_LOADED among them, so the start-up writes something into the scratch block.
    const size_t before = rig.model.writes().size();
    rig.bios.scratch_startup();
    bool touched = false;
    const auto writes = rig.model.writes();
    for (size_t i = before; i < writes.size(); ++i) touched |= writes[i].offset >= 0x10 && writes[i].offset < 0x30;
    CHECK(touched);
  }
}

// Truncated and bit-flipped images: every call either succeeds or reports a status, never reads outside the image (ASan).
void test_damaged_images() {
  const std::vector<std::vector<uint8_t>> images = {combios_pll_image(11), atom_image()};
  const uint16_t ids[] = {0x4A49, 0x4A49};
  for (size_t k = 0; k < images.size(); ++k) {
    const std::vector<uint8_t>& good = images[k];
    for (size_t cut = 0; cut < good.size(); cut += (cut < 0x500 ? 7 : 61)) {
      Rig rig(make(ids[k]));
      std::vector<uint8_t> part(good.begin(), good.begin() + static_cast<std::ptrdiff_t>(cut));
      const BiosStatus s = rig.bios.adopt(view(part));
      if (s != BiosStatus::Ok) {
        CHECK(!rig.bios.present());
        continue;
      }
      BiosClocks c;
      (void)rig.bios.clocks(&c);
      ar::CombiosConnectors list;
      (void)rig.bios.combios_connectors(ar::BoardIdentity(), &list);
      BiosPostReport report;
      (void)rig.bios.post(false, nullptr, &report);
    }
    uint32_t seed = 0x1234567u + static_cast<uint32_t>(k);
    for (int round = 0; round < 300; ++round) {
      std::vector<uint8_t> flipped = good;
      for (int f = 0; f < 4; ++f) {
        seed = seed * 1103515245u + 12345u;
        const uint32_t at = (seed >> 8) % static_cast<uint32_t>(flipped.size() < 0x800 ? flipped.size() : 0x800);
        flipped[at] ^= static_cast<uint8_t>(1u << ((seed >> 4) & 7));
      }
      Rig rig(make(ids[k]));
      if (rig.bios.adopt(view(flipped)) != BiosStatus::Ok) continue;
      BiosClocks c;
      (void)rig.bios.clocks(&c);
      ar::CombiosConnectors list;
      (void)rig.bios.combios_connectors(ar::BoardIdentity(), &list);
      hardware::amd_atom::AtomBoardConnectors atom;
      (void)rig.bios.atom_connectors(&atom);
      ar::CombiosI2cBus buses[6];
      (void)rig.bios.i2c_buses(buses);
      BiosPostReport report;
      (void)rig.bios.post(false, nullptr, &report);
    }
  }
}

}  // namespace

int main() {
  test_rules();
  test_kinds();
  test_sources();
  test_posted_and_combios_post();
  test_atom_post();
  test_clocks();
  test_connectors_and_i2c();
  test_igp_info();
  test_scratch();
  test_damaged_images();
  if (g_failed) {
    printf("AmdR300BiosTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("AmdR300BiosTest: all passed\n");
  return 0;
}
