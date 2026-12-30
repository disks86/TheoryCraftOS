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

// Host test of the firmware scan-out reservation (Navi3x.md 9.2 step 4, AmdgpuCore.md 9.2 step 4, AmdNavi3xScanout): the display engine
// identified from the discovery table's DCE entry through DisplayCore, D1VGA_CONTROL, the HUBP0 viewport height and the HUBPREQ0 pitch read
// from a register model (strict: nothing else is touched, nothing written), the reservation's two parts, and every refusal: no display,
// an unknown or non-DCN engine, a missing segment base, a size larger than VRAM, a VF, too little VRAM left, random register values.
#include <stdio.h>
#include <string.h>
#include <random>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xScanout.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_navi3x;
using amd_display::AmdDisplayField;
using amd_display::AmdDisplayReg;
using amd_display::AmdDisplayVersion;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kMib = 1ull << 20;

void add(amd_core::DiscoveryTable& t, amd_core::Ip ip, amd_core::IpVersion version, std::initializer_list<uint32_t> bases) {
  amd_core::IpEntry& e = t.entries[t.entry_count++];
  e.hw_id = amd_core::kIpHardwareId[static_cast<uint32_t>(ip)];
  e.version = version;
  for (uint32_t b : bases) e.base[e.base_count++] = b;
  e.bases_listed = e.base_count;
}

// A GPU's register BAR (strict: an access to a register the test did not define is a violation) and its discovery table with a DCE entry
// whose bases are DisplayCore's defaults for the version (moved by `shift` dwords to show that the table's bases are used).
struct Rig {
  Rig(Chip chip_id, amd_core::IpVersion dcn, uint8_t external_revision, uint32_t shift = 0)
      : chip(chip_info(chip_id)), external(external_revision) {
    table.valid = true;
    add(table, amd_core::Ip::kGc, amd_core::IpVersion{11, 0, 0, 0, 0}, {0x1260, 0xA000});
    const amd_display::AmdDisplayIdentity id = amd_display::amd_display_identify_by_ip(dcn.major, dcn.minor, dcn.revision, chip.display_family,
                                                                                       external_revision, 0x744C);
    defaults = amd_display::amd_display_default_segments(id);
    amd_core::IpEntry& e = table.entries[table.entry_count++];
    e.hw_id = amd_core::kIpHardwareId[static_cast<uint32_t>(amd_core::Ip::kDce)];
    e.version = dcn;
    for (uint32_t i = 0; i < amd_display::kAmdDisplaySegments; ++i) e.base[e.base_count++] = defaults.base[i] + (defaults.base[i] ? shift : 0);
    e.bases_listed = e.base_count;
    in.table = &table;
    in.chip = &chip;
    in.external_revision = external;
    in.pci_device = 0x744C;
    in.vram_bytes = 24ull << 30;
  }
  // The byte offset of a register in the placement the driver must use (the table's bases).
  uint64_t at(AmdDisplayReg reg) {
    DisplayRegisterSetup setup;
    const amd_core::IpEntry& dce = table.entries[1];   // the DCE entry, even when entry_count hides it
    if (display_register_setup(dce, chip, external, 0x744C, &setup) != ScanoutStatus::kOk) return ~0ull;
    amd_display::AmdDisplayRegisterMap map(regs, amd_display::amd_display_register_table(setup.identity.version), setup.segments);
    uint64_t offset = ~0ull;
    (void)map.offset(reg, reg == AmdDisplayReg::DVgaControl ? 1 : 0, &offset);   // D1VGA_CONTROL is instance 1
    return offset;
  }
  uint32_t place(AmdDisplayField f, uint32_t value) {
    DisplayRegisterSetup setup;
    (void)display_register_setup(table.entries[1], chip, external, 0x744C, &setup);
    amd_display::AmdDisplayRegisterMap map(regs, amd_display::amd_display_register_table(setup.identity.version), setup.segments);
    return map.field(f).place(value);
  }
  // Reads of the three registers 9.2 step 4 names.
  uint64_t reads(const RegisterModel& model) {
    return model.read_count(at(AmdDisplayReg::DVgaControl)) + model.read_count(at(AmdDisplayReg::DcsurfPriViewportDimension)) +
           model.read_count(at(AmdDisplayReg::DcsurfSurfacePitch));
  }
  // The firmware's state: VGA mode, or a scan-out of `height` lines of `pitch` pixels.
  void program(bool vga, uint32_t height, uint32_t pitch) {
    regs.define(at(AmdDisplayReg::DVgaControl)).reset_value(place(AmdDisplayField::DVgaControl_DNVgaModeEnable, vga ? 1 : 0) | 0x100);
    regs.define(at(AmdDisplayReg::DcsurfPriViewportDimension))
        .reset_value(place(AmdDisplayField::DcsurfPriViewportDimension_PriViewportHeight, height) |
                     place(AmdDisplayField::DcsurfPriViewportDimension_PriViewportWidth, 3840));
    regs.define(at(AmdDisplayReg::DcsurfSurfacePitch)).reset_value(place(AmdDisplayField::DcsurfSurfacePitch_Pitch, pitch) |
                                                                   place(AmdDisplayField::DcsurfSurfacePitch_MetaPitch, 7));
  }

  const ChipInfo& chip;
  uint8_t external;
  amd_core::DiscoveryTable table;
  amd_display::AmdDisplaySegmentBases defaults;
  RegisterModel regs{"regs", 0x2000000, nullptr, true};
  ScanoutInputs in;
};

void test_identity() {
  {  // Navi 31: DCN 3.2.0, the table's bases in place of the defaults.
    Rig r(Chip::kNavi31, {3, 2, 0, 0, 0}, 0x01, 0x40);
    DisplayRegisterSetup s;
    CHECK(display_register_setup(*r.table.find(amd_core::Ip::kDce), r.chip, 0x01, 0x744C, &s) == ScanoutStatus::kOk);
    CHECK(s.identity.version == AmdDisplayVersion::Dcn32 && s.identity.ip_major == 3 && s.identity.ip_minor == 2);
    for (uint32_t i = 0; i < amd_display::kAmdDisplaySegments; ++i) {
      CHECK(s.segments.known[i] && s.segments.base[i] == r.defaults.base[i] + (r.defaults.base[i] ? 0x40u : 0u));
    }
  }
  {  // Navi 33 (DCN 3.2.1) and Phoenix (DCN 3.1.4).
    Rig n33(Chip::kNavi33, {3, 2, 1, 0, 0}, 0x10);
    DisplayRegisterSetup s;
    CHECK(display_register_setup(*n33.table.find(amd_core::Ip::kDce), n33.chip, 0x10, 0x7480, &s) == ScanoutStatus::kOk &&
          s.identity.version == AmdDisplayVersion::Dcn321);
    Rig phx(Chip::kPhoenix1, {3, 1, 4, 0, 0}, 0x01);
    CHECK(display_register_setup(*phx.table.find(amd_core::Ip::kDce), phx.chip, 0x01, 0x15BF, &s) == ScanoutStatus::kOk &&
          s.identity.version == AmdDisplayVersion::Dcn314);
  }
  {  // An entry with fewer bases keeps the defaults for the rest.
    Rig r(Chip::kNavi31, {3, 2, 0, 0, 0}, 0x01, 0x40);
    amd_core::IpEntry* e = &r.table.entries[1];
    CHECK(e->hw_id == amd_core::kIpHardwareId[static_cast<uint32_t>(amd_core::Ip::kDce)]);
    e->base_count = 1;
    DisplayRegisterSetup s;
    CHECK(display_register_setup(*e, r.chip, 0x01, 0x744C, &s) == ScanoutStatus::kOk);
    CHECK(s.segments.base[0] == r.defaults.base[0] + (r.defaults.base[0] ? 0x40u : 0u) && s.segments.base[1] == r.defaults.base[1]);
  }
  {  // Versions DisplayCore does not list, and a DCE (not a DCN).
    for (amd_core::IpVersion v : {amd_core::IpVersion{9, 9, 9, 0, 0}, amd_core::IpVersion{0, 0, 0, 0, 0}, amd_core::IpVersion{12, 0, 0, 0, 0}}) {
      Rig r(Chip::kNavi31, v, 0x01);
      DisplayRegisterSetup s;
      s.identity.version = AmdDisplayVersion::Dcn32;
      CHECK(display_register_setup(*r.table.find(amd_core::Ip::kDce), r.chip, 0x01, 0x744C, &s) == ScanoutStatus::kUnknownDcn);
      CHECK(s.identity.version == AmdDisplayVersion::Unknown);
      const ScanoutReservation res = measure_scanout_reservation(r.regs, r.in);
      CHECK(res.status == ScanoutStatus::kUnknownDcn && res.stolen.total() == 0 && r.regs.violations().empty());
    }
  }
  CHECK(strcmp(scanout_status_name(ScanoutStatus::kImpossible), "scan-out larger than VRAM") == 0);
  CHECK(strcmp(scanout_status_name(ScanoutStatus::kNoDisplay), "no display hardware") == 0);
}

void test_vga_mode() {
  Rig r(Chip::kNavi31, {3, 2, 0, 0, 0}, 0x01);
  r.program(true, 2160, 3840);
  // Only D1VGA_CONTROL is read: the strict model has the viewport and pitch defined but they must stay untouched.
  RegisterModel only_vga("vga", 0x2000000, nullptr, true);
  only_vga.define(r.at(AmdDisplayReg::DVgaControl)).reset_value(r.place(AmdDisplayField::DVgaControl_DNVgaModeEnable, 1));
  const ScanoutReservation res = measure_scanout_reservation(only_vga, r.in);
  CHECK(res.status == ScanoutStatus::kOk && res.scanout.vga_mode && res.scanout.bytes == kVgaAllocationBytes);
  CHECK(res.stolen.first_bytes == 9 * kMib && res.stolen.rest_bytes == 0 && only_vga.violations().empty());
  CHECK(only_vga.writes().empty() && r.reads(only_vga) == 1 && only_vga.read_count(r.at(AmdDisplayReg::DVgaControl)) == 1);
}

void test_hubp_scanout() {
  {  // A 3840 x 2160 frame buffer of 4-byte pixels: the first 9 MiB and the rest.
    Rig r(Chip::kNavi31, {3, 2, 0, 0, 0}, 0x01, 0x40);
    r.program(false, 2160, 3840);
    const ScanoutReservation res = measure_scanout_reservation(r.regs, r.in);
    const uint64_t bytes = 2160ull * 3840 * 4;
    CHECK(res.status == ScanoutStatus::kOk && !res.scanout.vga_mode && res.scanout.viewport_height == 2160 && res.scanout.pitch_pixels == 3840);
    CHECK(res.scanout.bytes == bytes && res.stolen.first_bytes == 9 * kMib && res.stolen.rest_bytes == bytes - 9 * kMib);
    CHECK(res.stolen.total() == bytes && res.display.identity.version == AmdDisplayVersion::Dcn32);
    CHECK(r.regs.violations().empty() && r.regs.writes().empty() && r.reads(r.regs) == 3);
  }
  {  // 1920 x 1080 on Phoenix (the carve-out): smaller than 9 MiB, one part.
    Rig r(Chip::kPhoenix1, {3, 1, 4, 0, 0}, 0x01);
    r.in.vram_bytes = 512 * kMib;
    r.program(false, 1080, 1920);
    const ScanoutReservation res = measure_scanout_reservation(r.regs, r.in);
    CHECK(res.status == ScanoutStatus::kOk && res.stolen.first_bytes == 1080ull * 1920 * 4 && res.stolen.rest_bytes == 0);
    CHECK(res.display.identity.version == AmdDisplayVersion::Dcn314 && r.regs.violations().empty());
  }
  {  // Strix Point (DCN 3.5): no D1VGA_CONTROL, so no VGA mode; the HUBP scan-out is measured.
    Rig r(Chip::kStrixPoint, {3, 5, 0, 0, 0}, 0x01);
    r.in.vram_bytes = 512 * kMib;
    r.regs.define(r.at(AmdDisplayReg::DcsurfPriViewportDimension))
        .reset_value(r.place(AmdDisplayField::DcsurfPriViewportDimension_PriViewportHeight, 1600));
    r.regs.define(r.at(AmdDisplayReg::DcsurfSurfacePitch)).reset_value(r.place(AmdDisplayField::DcsurfSurfacePitch_Pitch, 2560));
    const ScanoutReservation res = measure_scanout_reservation(r.regs, r.in);
    CHECK(res.status == ScanoutStatus::kOk && !res.scanout.vga_mode && res.scanout.bytes == 1600ull * 2560 * 4);
    CHECK(res.display.identity.version == AmdDisplayVersion::Dcn35 && r.regs.violations().empty());
  }
  {  // The display is off (no viewport): nothing to keep.
    Rig r(Chip::kNavi31, {3, 2, 0, 0, 0}, 0x01);
    r.program(false, 0, 3840);
    const ScanoutReservation res = measure_scanout_reservation(r.regs, r.in);
    CHECK(res.status == ScanoutStatus::kOk && res.scanout.bytes == 0 && res.stolen.total() == 0);
  }
}

void test_no_reservation() {
  {  // No DCE entry: no display hardware.
    Rig r(Chip::kNavi31, {3, 2, 0, 0, 0}, 0x01);
    r.table.entry_count = 1;
    const ScanoutReservation res = measure_scanout_reservation(r.regs, r.in);
    CHECK(res.status == ScanoutStatus::kNoDisplay && res.stolen.total() == 0 && r.reads(r.regs) == 0);
  }
  {  // No table or chip.
    Rig r(Chip::kNavi31, {3, 2, 0, 0, 0}, 0x01);
    ScanoutInputs in = r.in;
    in.table = nullptr;
    CHECK(measure_scanout_reservation(r.regs, in).status == ScanoutStatus::kNoDisplay);
    in = r.in;
    in.chip = nullptr;
    CHECK(measure_scanout_reservation(r.regs, in).status == ScanoutStatus::kNoDisplay && r.reads(r.regs) == 0);
  }
  {  // A virtual function keeps nothing; neither does a GPU that would be left with less than 8 MiB.
    Rig r(Chip::kNavi31, {3, 2, 0, 0, 0}, 0x01);
    r.program(true, 0, 0);
    r.in.virtual_function = true;
    ScanoutReservation res = measure_scanout_reservation(r.regs, r.in);
    CHECK(res.status == ScanoutStatus::kOk && res.scanout.bytes == kVgaAllocationBytes && res.stolen.total() == 0);
    r.in.virtual_function = false;
    r.in.vram_bytes = 16 * kMib;   // 9 MiB of VGA leaves 7
    res = measure_scanout_reservation(r.regs, r.in);
    CHECK(res.status == ScanoutStatus::kOk && res.stolen.total() == 0);
    r.in.vram_bytes = 17 * kMib;   // exactly 8 left
    res = measure_scanout_reservation(r.regs, r.in);
    CHECK(res.status == ScanoutStatus::kOk && res.stolen.total() == 9 * kMib);
  }
  {  // More than VRAM: not a programmed scan-out.
    Rig r(Chip::kNavi31, {3, 2, 0, 0, 0}, 0x01);
    r.in.vram_bytes = 16 * kMib;
    r.program(false, 2160, 3840);
    const ScanoutReservation res = measure_scanout_reservation(r.regs, r.in);
    CHECK(res.status == ScanoutStatus::kImpossible && res.stolen.total() == 0);
  }
  {  // A segment base the table cannot give: the registers are not reachable.
    Rig r(Chip::kNavi31, {3, 2, 0, 0, 0}, 0x01);
    DisplayRegisterSetup setup;
    CHECK(display_register_setup(*r.table.find(amd_core::Ip::kDce), r.chip, 0x01, 0x744C, &setup) == ScanoutStatus::kOk);
    for (bool& known : setup.segments.known) known = false;
    amd_display::AmdDisplayRegisterMap map(r.regs, amd_display::amd_display_register_table(setup.identity.version), setup.segments);
    FirmwareScanout s;
    s.bytes = 5;
    CHECK(read_firmware_scanout(map, &s) == ScanoutStatus::kMissingRegister && s.bytes == 0 && r.reads(r.regs) == 0 && r.regs.violations().empty());
  }
}

// Every value the three registers could hold (random words, single-bit flips of a programmed state, a dead device): the result is the
// formula's, or VGA's, or refused as larger than VRAM; never anything else.
void test_random_registers() {
  std::mt19937 rng(0x5CA70u);
  Rig base(Chip::kNavi31, {3, 2, 0, 0, 0}, 0x01);
  const uint64_t vga_at = base.at(AmdDisplayReg::DVgaControl), vp_at = base.at(AmdDisplayReg::DcsurfPriViewportDimension),
                 pitch_at = base.at(AmdDisplayReg::DcsurfSurfacePitch);
  for (int i = 0; i < 2000; ++i) {
    Rig r(Chip::kNavi31, {3, 2, 0, 0, 0}, 0x01);
    r.in.vram_bytes = (uint64_t{rng() % 64} + 1) * kMib * 16;
    uint32_t words[3] = {uint32_t(rng()), uint32_t(rng()), uint32_t(rng())};
    if (i % 2 == 1) {   // a programmed 4K state with one bit flipped
      words[0] = r.place(AmdDisplayField::DVgaControl_DNVgaModeEnable, 0);
      words[1] = r.place(AmdDisplayField::DcsurfPriViewportDimension_PriViewportHeight, 2160);
      words[2] = r.place(AmdDisplayField::DcsurfSurfacePitch_Pitch, 3840);
      words[rng() % 3] ^= 1u << (rng() % 32);
    }
    r.regs.define(vga_at).reset_value(words[0]);
    r.regs.define(vp_at).reset_value(words[1]);
    r.regs.define(pitch_at).reset_value(words[2]);
    const ScanoutReservation res = measure_scanout_reservation(r.regs, r.in);
    CHECK(r.regs.violations().empty() && r.regs.writes().empty());
    if (res.status == ScanoutStatus::kImpossible) {
      CHECK(res.stolen.total() == 0);
      continue;
    }
    CHECK(res.status == ScanoutStatus::kOk && res.scanout.bytes <= r.in.vram_bytes && res.stolen.total() <= res.scanout.bytes);
    if (!res.scanout.vga_mode) CHECK(res.scanout.bytes == uint64_t{res.scanout.viewport_height} * res.scanout.pitch_pixels * 4);
  }
  {  // A device that fell off the bus reads all-ones: VGA mode, the 9 MiB kept.
    Rig r(Chip::kNavi31, {3, 2, 0, 0, 0}, 0x01);
    r.program(false, 2160, 3840);
    r.regs.set_dead(true);
    const ScanoutReservation res = measure_scanout_reservation(r.regs, r.in);
    CHECK(res.status == ScanoutStatus::kOk && res.scanout.vga_mode && res.stolen.total() == 9 * kMib);
  }
}

}  // namespace

int main() {
  test_identity();
  test_vga_mode();
  test_hubp_scanout();
  test_no_reservation();
  test_random_registers();
  if (g_failed) {
    printf("AmdNavi3xScanoutTest: %d check(s) failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi3xScanoutTest: all checks passed\n");
  return 0;
}
