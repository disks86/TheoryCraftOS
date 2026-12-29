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

// The Kepler facts of NVE0Kepler.md section 12 checked against the DisplayEvo unit the display goes through (a second reading of the
// same hardware: DisplayEvo's own tests were written from DisplayEvo.md, these from NVE0Kepler.md):
//   - every Kepler chipset is a GF119-style (EVO2) display with the class numbers of the section 12 table, the GK104 HDMI form, DP and
//     HDA, and NvKeplerChip names the same classes;
//   - HDMI on each of the four heads at the 0x690000 + head x 0x400 block: the AVI infoframe (enable cleared, HEADER and SUBPACK words
//     0-3 packed as the HDMI specification lays them out, enable set), the vendor infoframe in the generic block (header and subpack 0),
//     the GCP clearing AV mute (0x6900c0 bit 0 cleared, 0x6900cc = 0x10, bit 0 set), the ACR word 0x82000000 (hardware CTS, the 48 kHz
//     code, packet and frequency enables 0: table 12a), and last the control 0x616798 + head x 0x800 inside its mask 0x401f007f, the
//     other bits kept;
//   - disabling: 0x616798 bit 30 and the enable bits of 0x690100, 0x6900c0 and 0x690000 cleared;
//   - a fifth head refused, a dead GPU, and every infoframe length the registers can and cannot carry.
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeNvKeplerCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoHdmi.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerPciIds.hpp"

using namespace hardware::nv_kepler;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
namespace ev = hardware::nv_evo;
using ES = ev::NvEvoStatus;

namespace {

constexpr uint16_t kChipsets[] = {0xe4, 0xe7, 0xe6, 0xf0, 0xf1, 0x106, 0x108};

// Section 12's table, independently of NvKeplerChip: GK104/GK106/GK107 0x9170 family, the GK110 and GK208 parts 0x9270 for the root,
// core and base; overlay, overlay-immediate and cursor are the GK104 classes everywhere.
struct Classes {
  uint16_t root, core, base, overlay, overlay_imm, cursor;
};
Classes section12(uint16_t chipset) {
  const bool gk104 = chipset == 0xe4 || chipset == 0xe6 || chipset == 0xe7;
  return gk104 ? Classes{0x9170, 0x917d, 0x917c, 0x917e, 0x917b, 0x917a} : Classes{0x9270, 0x927d, 0x927c, 0x917e, 0x917b, 0x917a};
}

void identity() {
  for (const uint16_t chipset : kChipsets) {
    const NvKeplerChip chip = nvktest::chip(chipset);
    const Optional<ev::NvEvoChip> evo = ev::nv_evo_identify_chipset(chipset);
    CHECK(evo.has_value());
    if (!evo.has_value()) continue;
    const ev::NvEvoChip& e = evo.value();
    const Classes want = section12(chipset);
    CHECK(e.family == ev::NvEvoFamily::Evo2 && e.has_ctxdma && e.has_dp && e.has_hdmi && e.has_hda && e.tps3);
    CHECK(e.classes.root == want.root && e.classes.core == want.core && e.classes.base == want.base && e.classes.overlay == want.overlay &&
          e.classes.overlay_imm == want.overlay_imm && e.classes.cursor == want.cursor);
    CHECK(chip.classes.display == want.root && chip.classes.display_core == want.core && chip.classes.display_base == want.base &&
          chip.classes.display_overlay == want.overlay && chip.classes.display_overlay_immediate == want.overlay_imm &&
          chip.classes.display_cursor == want.cursor);
    CHECK(ev::nv_evo_hdmi_form(e) == ev::NvEvoHdmiForm::Gk104);
    // GK104 to GK107 are the gk104 display, the rest gk110 (the per-chip block-version table of section 1).
    const bool gk104 = chipset == 0xe4 || chipset == 0xe6 || chipset == 0xe7;
    CHECK(e.display == (gk104 ? ev::NvEvoDisplayImpl::Gk104 : ev::NvEvoDisplayImpl::Gk110));
  }
  // The HDMI audio functions are separate PCI functions (PciIds companion), none of them a GPU ID.
  CHECK(sizeof(kNvKeplerHdmiAudioIds) / sizeof(kNvKeplerHdmiAudioIds[0]) == 5);
}

// HB0..HB2 then PB0..PBn.
std::vector<uint8_t> frame(uint8_t type, uint32_t payload) {
  std::vector<uint8_t> f = {type, 0x02, static_cast<uint8_t>(payload)};
  for (uint32_t i = 0; i < payload; ++i) f.push_back(static_cast<uint8_t>(0x10 + i));
  return f;
}
uint32_t word(const std::vector<uint8_t>& f, uint32_t first, uint32_t count) {
  uint32_t w = 0;
  for (uint32_t i = 0; i < count; ++i) w |= uint32_t{first + i < f.size() ? f[first + i] : uint8_t{0}} << (8 * i);
  return w;
}

struct Rig {
  explicit Rig(uint16_t chipset) : bar0("bar0", nvktest::kBar0Bytes) {
    bar0.poke(0x000000, uint32_t{chipset} << 20);
    evo = ev::nv_evo_identify_chipset(chipset).value();
  }
  RegisterModel bar0;
  FakeDriverTime time;
  ev::NvEvoChip evo;
};

uint64_t index_of(const RegisterModel& m, uint64_t offset, uint64_t value, uint64_t from = 0) {
  const auto all = m.writes();
  for (uint64_t i = from; i < all.size(); ++i) {
    if (all[i].offset == offset && all[i].value == value) return i;
  }
  return ~uint64_t{0};
}

void enable_and_disable() {
  for (const uint16_t chipset : {uint16_t{0xe4}, uint16_t{0xf0}, uint16_t{0x108}}) {
    for (uint32_t head = 0; head < 4; ++head) {
      Rig r(chipset);
      const uint32_t sf = 0x690000 + head * 0x400, ctrl = 0x616798 + head * 0x800;
      // Bits outside the mask 0x401f007f, and stale enables, that must survive / be redone.
      r.bar0.poke(ctrl, 0x80000000u | 0x00200000u | 0x7fu);
      r.bar0.poke(sf + 0x000, 0x1);
      r.bar0.poke(sf + 0x0c0, 0x1);
      ev::NvEvoHdmi hdmi(r.bar0, r.time, r.evo);
      CHECK(hdmi.form() == ev::NvEvoHdmiForm::Gk104);
      const std::vector<uint8_t> avi = frame(0x82, 14), vsi = frame(0x81, 7);
      ev::NvEvoHdmiSetup s;
      s.head = head;
      s.sor = 0;
      s.h_total = 2200;
      s.h_display = 1920;
      s.avi = ConstByteView(avi.data(), avi.size());
      s.vendor = ConstByteView(vsi.data(), vsi.size());
      CHECK(hdmi.enable(s) == ES::Ok);
      // AVI: enable cleared, header, subpack 0 low/high, subpack 1 low/high, enable set.
      CHECK(r.bar0.peek(sf + 0x08) == word(avi, 0, 3) && r.bar0.peek(sf + 0x0c) == word(avi, 3, 4) &&
            r.bar0.peek(sf + 0x10) == word(avi, 7, 3) && r.bar0.peek(sf + 0x14) == word(avi, 10, 4) &&
            r.bar0.peek(sf + 0x18) == word(avi, 14, 3));
      CHECK((r.bar0.peek(sf) & 1) == 1);
      const auto avi_ctrl = r.bar0.writes_to(sf);
      CHECK(avi_ctrl.size() >= 2 && (avi_ctrl.front() & 1) == 0 && (avi_ctrl.back() & 1) == 1);
      CHECK(index_of(r.bar0, sf, avi_ctrl.front()) < index_of(r.bar0, sf + 0x08, word(avi, 0, 3)));
      // Vendor infoframe in the generic block: header and subpack 0, enable set.
      CHECK(r.bar0.peek(sf + 0x108) == word(vsi, 0, 3) && r.bar0.peek(sf + 0x10c) == word(vsi, 3, 4) && (r.bar0.peek(sf + 0x100) & 1) == 1);
      // GCP: bit 0 cleared, SB0 = 0x10 (clear AV mute), bit 0 set, in that order.
      const auto gcp = r.bar0.writes_to(sf + 0xc0);
      CHECK(gcp.size() >= 2 && (gcp.front() & 1) == 0 && (gcp.back() & 1) == 1 && r.bar0.peek(sf + 0xcc) == 0x10);
      const uint64_t gcp_off = index_of(r.bar0, sf + 0xc0, gcp.front()), gcp_data = index_of(r.bar0, sf + 0xcc, 0x10),
                     gcp_on = index_of(r.bar0, sf + 0xc0, gcp.back(), gcp_data);
      CHECK(gcp_off < gcp_data && gcp_data < gcp_on);
      // ACR: hardware CTS (bit 31), FREQS 0x2 (48 kHz), PACKET_ENABLE and FREQS_ENABLE 0 (table 12a), after the GCP.
      const uint64_t acr = index_of(r.bar0, sf + 0x80, 0x82000000u);
      CHECK(r.bar0.peek(sf + 0x80) == 0x82000000u && acr > gcp_on);
      CHECK((0x82000000u >> 31) == 1 && ((0x82000000u >> 24) & 0xf) == 0x2 && (0x82000000u & 0x00110001u) == 0);
      // The control register last: bit 30, max audio packets (2200 - 1920 - 56 - 18) / 32 = 6 in bits 20:16, rekey 56 in bits 6:0;
      // bits outside 0x401f007f kept.
      const auto writes = r.bar0.writes();
      CHECK(!writes.empty() && writes.back().offset == ctrl);
      const uint32_t c = static_cast<uint32_t>(r.bar0.peek(ctrl));
      CHECK((c & 0x401f007fu) == (0x40000000u | 6u << 16 | 56u) && (c & ~0x401f007fu) == (0x80000000u | 0x00200000u));

      // Disable: control bit 30 and the three enables cleared, the rest of the control kept.
      CHECK(hdmi.disable(head, 0) == ES::Ok);
      CHECK((r.bar0.peek(ctrl) & 0x40000000u) == 0 && (r.bar0.peek(ctrl) & 0x80000000u) != 0);
      CHECK((r.bar0.peek(sf + 0x100) & 1) == 0 && (r.bar0.peek(sf + 0xc0) & 1) == 0 && (r.bar0.peek(sf) & 1) == 0);
    }
  }
}

void refusals() {
  Rig r(0xe4);
  ev::NvEvoHdmi hdmi(r.bar0, r.time, r.evo);
  const std::vector<uint8_t> avi = frame(0x82, 13);
  ev::NvEvoHdmiSetup s;
  s.h_total = 2200;
  s.h_display = 1920;
  s.avi = ConstByteView(avi.data(), avi.size());
  // A fifth head: the block has four instances.
  s.head = 4;
  CHECK(hdmi.enable(s) == ES::BadArgument && r.bar0.write_count() == 0);
  CHECK(hdmi.disable(4, 0) == ES::BadArgument && hdmi.avi(4, 0, s.avi) == ES::BadArgument);
  s.head = 0;
  // Infoframes the registers cannot carry: shorter than the header, AVI longer than 17 bytes, vendor longer than subpack 0 (10 bytes).
  const std::vector<uint8_t> two = {0x82, 0x02}, long_avi = frame(0x82, 15), long_vsi = frame(0x81, 8);
  ev::NvEvoHdmiSetup bad = s;
  bad.avi = ConstByteView(two.data(), two.size());
  CHECK(hdmi.enable(bad) == ES::BadArgument);
  bad.avi = ConstByteView(long_avi.data(), long_avi.size());
  CHECK(hdmi.enable(bad) == ES::BadArgument);
  bad = s;
  bad.vendor = ConstByteView(long_vsi.data(), long_vsi.size());
  CHECK(hdmi.enable(bad) == ES::BadArgument);
  // A raster without a blank.
  bad = s;
  bad.h_display = 2200;
  CHECK(hdmi.enable(bad) == ES::BadArgument);
  CHECK(r.bar0.write_count() == 0);
  // Every payload length that fits: the words carry exactly the bytes given, zeros after.
  for (uint32_t n = 0; n <= 14; ++n) {
    const std::vector<uint8_t> f = frame(0x82, n);
    r.bar0.clear_log();
    CHECK(hdmi.avi(1, 0, ConstByteView(f.data(), f.size())) == ES::Ok);
    const uint32_t sf = 0x690400;
    CHECK(r.bar0.peek(sf + 0x08) == word(f, 0, 3) && r.bar0.peek(sf + 0x0c) == word(f, 3, 4) && r.bar0.peek(sf + 0x10) == word(f, 7, 3) &&
          r.bar0.peek(sf + 0x14) == word(f, 10, 4) && r.bar0.peek(sf + 0x18) == word(f, 14, 3));
  }
  // An empty frame leaves the unit disabled.
  CHECK(hdmi.avi(1, 0, ConstByteView()) == ES::Ok && (r.bar0.peek(0x690400) & 1) == 0);
  // A dead GPU.
  r.bar0.set_dead(true);
  CHECK(hdmi.enable(s) == ES::DeviceLost);
}

}  // namespace

int main() {
  identity();
  enable_and_disable();
  refusals();
  return nvktest::report("NvKeplerHdmiTest");
}
