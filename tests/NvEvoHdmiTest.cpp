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

// HDMI of the NvEvo unit (DisplayEvo.md 12.8) against register models: infoframe packing (with the shared AVI builder, truncation and
// bit flips), the GB202 generic slot packing, the form per chip, the HDMI control value, the exact enable sequences of the G84, GT215,
// GF119, GK104 and GV100 blocks, disable, single infoframe units, the GCP with AVMute and the GB202 masked data, the GB202 generic unit
// with its busy wait, the GM200+ scrambling register, GSP-RM ownership, and the failure cases (bad indexes, oversized infoframes, dead
// device).
#include <stdio.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/HdmiInfoframe.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoHdmi.hpp"
#include "RegisterModel.hpp"

using namespace hardware::nv_evo;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;

using W = RegisterModel::Write;

static int g_failed;
#define CHECK(cond)                                                    \
  do {                                                                 \
    if (!(cond)) {                                                     \
      printf("FAILED line %d: %s\n", __LINE__, #cond);                 \
      ++g_failed;                                                      \
    }                                                                  \
  } while (0)

namespace {

NvEvoChip chip(uint32_t chipset) { return *nv_evo_identify_chipset(chipset); }

// A frame of `n` bytes 0x10, 0x11, ... and a vendor frame of `n` bytes 0x80, 0x81, ...
std::vector<uint8_t> frame(uint32_t n, uint8_t first = 0x10) {
  std::vector<uint8_t> f(n);
  for (uint32_t k = 0; k < n; ++k) f[k] = static_cast<uint8_t>(first + k);
  return f;
}
ConstByteView view(const std::vector<uint8_t>& v) { return ConstByteView(v.data(), v.size()); }

// The words of 12.8.1 for the 17-byte frame 0x10.. and the 8-byte vendor frame 0x80.. (worked out by hand from the table).
constexpr uint32_t kAviHeader = 0x00121110u, kAvi0L = 0x16151413u, kAvi0H = 0x00191817u, kAvi1L = 0x1d1c1b1au, kAvi1H = 0x00201f1eu;
constexpr uint32_t kVsiHeader = 0x00828180u, kVsi0L = 0x86858483u, kVsi0H = 0x00000087u;

void packing() {
  NvEvoInfoframeWords w;
  const auto f17 = frame(17);
  CHECK(nv_evo_pack_infoframe(view(f17), w) == NvEvoStatus::Ok);
  CHECK(w.header == kAviHeader && w.subpack0_low == kAvi0L && w.subpack0_high == kAvi0H && w.subpack1_low == kAvi1L &&
        w.subpack1_high == kAvi1H);
  // Short frames leave the rest 0; truncation below the header and past 17 bytes is refused.
  const auto f5 = frame(5);
  CHECK(nv_evo_pack_infoframe(view(f5), w) == NvEvoStatus::Ok && w.header == kAviHeader && w.subpack0_low == 0x1413u &&
        w.subpack0_high == 0 && w.subpack1_low == 0 && w.subpack1_high == 0);
  const auto f2 = frame(2), f18 = frame(18);
  CHECK(nv_evo_pack_infoframe(view(f2), w) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_pack_infoframe(view(f18), w) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_pack_infoframe(ConstByteView(), w) == NvEvoStatus::BadArgument);
  // Bit flips: every bit of every byte lands on exactly one bit of one word.
  for (uint32_t byte = 0; byte < 17; ++byte) {
    for (uint32_t bit = 0; bit < 8; ++bit) {
      auto f = frame(17);
      f[byte] ^= static_cast<uint8_t>(1u << bit);
      NvEvoInfoframeWords g;
      CHECK(nv_evo_pack_infoframe(view(f), g) == NvEvoStatus::Ok);
      const uint32_t diff[5] = {g.header ^ kAviHeader, g.subpack0_low ^ kAvi0L, g.subpack0_high ^ kAvi0H, g.subpack1_low ^ kAvi1L,
                                g.subpack1_high ^ kAvi1H};
      uint32_t bits = 0;
      for (const uint32_t d : diff) bits += static_cast<uint32_t>(__builtin_popcount(d));
      CHECK(bits == 1);
    }
  }
  // The AVI infoframe of 1080p60 from the shared builder: 17 bytes, type 0x82, version 2, length 13, VIC 16 in PB4.
  hardware::HdmiMode mode;
  mode.clock_khz = 148500;
  mode.hdisplay = 1920, mode.vdisplay = 1080, mode.htotal = 2200, mode.vtotal = 1125;
  uint8_t avi[hardware::Hdmi::kAviBytes] = {};
  hardware::Hdmi::avi_infoframe(mode, ByteView(avi, sizeof avi));
  CHECK(nv_evo_pack_infoframe(ConstByteView(avi, sizeof avi), w) == NvEvoStatus::Ok);
  CHECK(w.header == 0x000d0282u && (w.subpack0_low & 0xffu) == avi[3] && (w.subpack0_high & 0xffu) == 16);

  // GB202 generic slot: HB0 to HB2, HB3 0, then the payload; at most 31 bytes in.
  uint32_t slot[kNvEvoGenericSlotWords];
  const auto g31 = frame(31), g32 = frame(32), g4 = frame(4);
  CHECK(nv_evo_pack_generic_infoframe(view(g31), slot) == NvEvoStatus::Ok);
  CHECK(slot[0] == 0x00121110u && slot[1] == 0x16151413u && slot[7] == 0x2e2d2c2bu && slot[8] == 0x00000000u);
  // 31 input bytes are 32 slot bytes with HB3: slot word 7 holds frame bytes 27 to 30, word 8 is padding.
  CHECK(nv_evo_pack_generic_infoframe(view(g32), slot) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_pack_generic_infoframe(view(f2), slot) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_pack_generic_infoframe(view(g4), slot) == NvEvoStatus::Ok && slot[0] == 0x00121110u && slot[1] == 0x13u && slot[2] == 0);
}

void forms_and_ctrl() {
  CHECK(nv_evo_hdmi_form(chip(0x50)) == NvEvoHdmiForm::None);
  for (const uint32_t c : {0x84u, 0x86u, 0x92u, 0x94u, 0x98u, 0xa0u, 0xaau, 0xacu}) CHECK(nv_evo_hdmi_form(chip(c)) == NvEvoHdmiForm::G84);
  for (const uint32_t c : {0xa3u, 0xa5u, 0xa8u, 0xafu, 0xc0u, 0xcfu}) CHECK(nv_evo_hdmi_form(chip(c)) == NvEvoHdmiForm::Gt215);
  for (const uint32_t c : {0xd7u, 0xd9u}) CHECK(nv_evo_hdmi_form(chip(c)) == NvEvoHdmiForm::Gf119);
  for (const uint32_t c : {0xe4u, 0xf0u, 0x117u, 0x124u, 0x130u, 0x132u}) CHECK(nv_evo_hdmi_form(chip(c)) == NvEvoHdmiForm::Gk104);
  for (const uint32_t c : {0x140u, 0x162u, 0x172u, 0x192u}) CHECK(nv_evo_hdmi_form(chip(c)) == NvEvoHdmiForm::Gv100);
  CHECK(nv_evo_hdmi_form(chip(0x1a2)) == NvEvoHdmiForm::Gb202);
  CHECK(!nv_evo_identify_chipset(0x170).has_value() || nv_evo_hdmi_form(chip(0x170)) == NvEvoHdmiForm::None);

  // 1080p: blank 280, (280 - 74) / 32 = 6.
  uint32_t v = 0;
  CHECK(nv_evo_hdmi_ctrl_value(chip(0x84), 2200, 1920, v) == NvEvoStatus::Ok && v == 0x5f060038u);
  CHECK(nv_evo_hdmi_ctrl_value(chip(0xa3), 2200, 1920, v) == NvEvoStatus::Ok && v == 0x5f060038u);
  CHECK(nv_evo_hdmi_ctrl_value(chip(0xd9), 2200, 1920, v) == NvEvoStatus::Ok && v == 0x40060038u);
  CHECK(nv_evo_hdmi_ctrl_value(chip(0x140), 2200, 1920, v) == NvEvoStatus::Ok && v == 0x40060038u);
  // A blank of 74 or less gives 0; a huge one saturates at 31.
  CHECK(nv_evo_hdmi_ctrl_value(chip(0xe4), 1994, 1920, v) == NvEvoStatus::Ok && v == 0x40000038u);
  CHECK(nv_evo_hdmi_ctrl_value(chip(0xe4), 1990, 1920, v) == NvEvoStatus::Ok && v == 0x40000038u);
  CHECK(nv_evo_hdmi_ctrl_value(chip(0xe4), 1920 + 74 + 32 * 40, 1920, v) == NvEvoStatus::Ok && v == 0x401f0038u);
  CHECK(nv_evo_hdmi_ctrl_value(chip(0xe4), 1920, 1920, v) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_hdmi_ctrl_value(chip(0xe4), 100, 0, v) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_hdmi_ctrl_value(chip(0x50), 2200, 1920, v) == NvEvoStatus::Unsupported);
}

NvEvoHdmiSetup setup(uint32_t head, uint32_t sor, const std::vector<uint8_t>& avi, const std::vector<uint8_t>& vendor) {
  NvEvoHdmiSetup s;
  s.head = head;
  s.sor = sor;
  s.h_total = 2200;
  s.h_display = 1920;
  s.avi = view(avi);
  s.vendor = view(vendor);
  return s;
}

void enable_g84_gt215() {
  const auto avi = frame(17), vsi = frame(8, 0x80);
  {
    RegisterModel bar("bar0", 0x1000000);
    FakeDriverTime time;
    NvEvoHdmi h(bar, time, chip(0x84));
    CHECK(h.form() == NvEvoHdmiForm::G84 && !h.gsp_rm());
    CHECK(h.enable(setup(1, 0, avi, vsi)) == NvEvoStatus::Ok);
    // Head 1 block at 0x616d00 (12.8.2).
    CHECK(bar.wrote_exactly({{0x616d20, 0}, {0x616d28, kAviHeader}, {0x616d2c, kAvi0L}, {0x616d30, kAvi0H}, {0x616d34, kAvi1L},
                             {0x616d38, kAvi1H}, {0x616d20, 1},
                             {0x616d00, 0}, {0x616d08, 0x000a0184u}, {0x616d0c, 0x71u}, {0x616d10, 0}, {0x616d00, 1},
                             {0x616d3c, 0x10000u}, {0x616d44, kVsiHeader}, {0x616d48, kVsi0L}, {0x616d4c, kVsi0H}, {0x616d3c, 0x10001u},
                             {0x616dd0, 0x10001u}, {0x616d68, 0}, {0x616d78, 0x80000000u},
                             {0x61733c, 0x00100000u}, {0x61733c, 0x10100000u}, {0x61733c, 0x10000000u},
                             {0x616da4, 0x5f060038u}}));
    // The masks keep the other bits: spare/CTS, ACR control, HDMI control bits 31, 23:21, 15:7.
    bar.clear_log();
    bar.poke(0x6165d0, 0xfff8fffeu);
    bar.poke(0x616568, 0xffffffffu);
    bar.poke(0x6165a4, 0xa0e0ff80u);
    CHECK(h.enable(setup(0, 0, avi, {})) == NvEvoStatus::Ok);
    CHECK(bar.peek(0x6165d0) == 0xfff9ffffu && bar.peek(0x616568) == 0xfffefefeu && bar.peek(0x6165a4) == (0xa0e0ff80u | 0x5f060038u));
    // No vendor frame: the VSI unit is left held and disabled, nothing written to its words.
    CHECK(bar.peek(0x61653c) == 0x10000u && bar.writes_to(0x616544).empty());
    // Disable: ENABLE of the HDMI control, bit 0 of the AVI, VSI and audio controls.
    CHECK(h.disable(0, 0) == NvEvoStatus::Ok);
    CHECK((bar.peek(0x6165a4) & 0x40000000u) == 0 && (bar.peek(0x6165a4) & 0x1f060038u) == 0x1f060038u);
    CHECK((bar.peek(0x616520) & 1) == 0 && (bar.peek(0x616500) & 1) == 0 && bar.peek(0x61653c) == 0x10000u);
    // Bad indexes, oversized frames (no write at all), no HDMI, a dead device.
    bar.clear_log();
    CHECK(h.enable(setup(2, 0, avi, vsi)) == NvEvoStatus::BadArgument);
    CHECK(h.enable(setup(0, 2, avi, vsi)) == NvEvoStatus::BadArgument);
    const auto vsi11 = frame(11, 0x80), avi18 = frame(18);
    CHECK(h.enable(setup(0, 0, avi, vsi11)) == NvEvoStatus::BadArgument);
    CHECK(h.enable(setup(0, 0, avi18, vsi)) == NvEvoStatus::BadArgument);
    NvEvoHdmiSetup bad = setup(0, 0, avi, vsi);
    bad.h_total = 1920;
    CHECK(h.enable(bad) == NvEvoStatus::BadArgument);
    CHECK(bar.writes().empty());
    CHECK(h.gcp(0, false) == NvEvoStatus::Unsupported && h.scrambling(0, 594000, false) == NvEvoStatus::Unsupported);
    bar.set_dead(true);
    CHECK(h.enable(setup(0, 0, avi, vsi)) == NvEvoStatus::DeviceLost && h.disable(0, 0) == NvEvoStatus::DeviceLost);
    NvEvoHdmi none(bar, time, chip(0x50));
    CHECK(none.enable(setup(0, 0, avi, vsi)) == NvEvoStatus::Unsupported && none.avi(0, 0, view(avi)) == NvEvoStatus::Unsupported);
  }
  {
    // GT215: the per-SOR block at 0x61c500 + i*0x800, whatever the head.
    RegisterModel bar("bar0", 0x1000000);
    FakeDriverTime time;
    NvEvoHdmi h(bar, time, chip(0xa3));
    CHECK(h.enable(setup(1, 2, avi, vsi)) == NvEvoStatus::Ok);
    CHECK(bar.wrote_in_order({{0x61d520, 0}, {0x61d528, kAviHeader}, {0x61d538, kAvi1H}, {0x61d520, 1}, {0x61d508, 0x000a0184u},
                              {0x61d53c, 0x10000u}, {0x61d54c, kVsi0H}, {0x61d53c, 0x10001u}, {0x61d5d0, 0x10001u}, {0x61d568, 0},
                              {0x61d578, 0x80000000u}, {0x61733c, 0x10000000u}, {0x61d5a4, 0x5f060038u}}));
    CHECK(bar.writes_to(0x616d20).empty() && bar.writes_to(0x6165a4).empty());
    CHECK(h.enable(setup(0, 4, avi, vsi)) == NvEvoStatus::BadArgument);   // 4 SORs
    NvEvoHdmi gf100(bar, time, chip(0xc0));
    CHECK(gf100.enable(setup(0, 3, avi, vsi)) == NvEvoStatus::Ok && bar.peek(0x61dda4) == 0x5f060038u);
  }
}

void enable_gf119_gk104_gv100() {
  const auto avi = frame(17), vsi = frame(8, 0x80);
  {
    RegisterModel bar("bar0", 0x1000000);
    FakeDriverTime time;
    NvEvoHdmi h(bar, time, chip(0xd9));
    bar.poke(0x617798, 0x2f000080u);   // bits 28:24 and 7 are outside the GF119 mask
    CHECK(h.enable(setup(2, 5, avi, vsi)) == NvEvoStatus::Ok);
    CHECK(bar.wrote_exactly({{0x617714, 0}, {0x61771c, kAviHeader}, {0x617720, kAvi0L}, {0x617724, kAvi0H}, {0x617728, kAvi1L},
                             {0x61772c, kAvi1H}, {0x617714, 1},
                             {0x617730, 0x10000u}, {0x617738, kVsiHeader}, {0x61773c, kVsi0L}, {0x617740, kVsi0H}, {0x617730, 0x10001u},
                             {0x6177a4, 0}, {0x6177ac, 0x10u}, {0x6177a4, 1},
                             {0x617798, 0x6f0600b8u}}));
    CHECK(h.gcp(1, false) == NvEvoStatus::Ok && bar.peek(0x616fac) == 0x10u && h.gcp(1, true) == NvEvoStatus::Unsupported);
    CHECK(h.disable(2, 5) == NvEvoStatus::Ok);
    CHECK(bar.peek(0x617798) == 0x2f0600b8u && bar.peek(0x617714) == 0 && bar.peek(0x617730) == 0x10000u && bar.peek(0x6177a4) == 0);
    CHECK(h.enable(setup(4, 0, avi, vsi)) == NvEvoStatus::BadArgument && h.scrambling(0, 594000, false) == NvEvoStatus::Unsupported);
  }
  {
    RegisterModel bar("bar0", 0x1000000);
    FakeDriverTime time;
    NvEvoHdmi h(bar, time, chip(0xe4));
    bar.poke(0x690d00, 0x00010001u);   // the VSI of head 3 left on
    CHECK(h.enable(setup(3, 0, avi, vsi)) == NvEvoStatus::Ok);
    CHECK(bar.wrote_exactly({{0x690c00, 0}, {0x690c08, kAviHeader}, {0x690c0c, kAvi0L}, {0x690c10, kAvi0H}, {0x690c14, kAvi1L},
                             {0x690c18, kAvi1H}, {0x690c00, 1},
                             {0x690d00, 0}, {0x690d08, kVsiHeader}, {0x690d0c, kVsi0L}, {0x690d10, kVsi0H}, {0x690d00, 1},
                             {0x690cc0, 0}, {0x690ccc, 0x10u}, {0x690cc0, 1},
                             {0x690c80, 0x82000000u},
                             {0x617f98, 0x40060038u}}));
  }
  {
    RegisterModel bar("bar0", 0x1000000);
    FakeDriverTime time;
    NvEvoHdmi h(bar, time, chip(0x140));
    CHECK(h.enable(setup(1, 0, avi, vsi)) == NvEvoStatus::Ok);
    CHECK(bar.wrote_exactly({{0x6f0400, 0}, {0x6f0408, kAviHeader}, {0x6f040c, kAvi0L}, {0x6f0410, kAvi0H}, {0x6f0414, kAvi1L},
                             {0x6f0418, kAvi1H}, {0x6f0400, 1},
                             {0x6f0500, 0}, {0x6f0508, kVsiHeader}, {0x6f050c, kVsi0L}, {0x6f0510, kVsi0H},
                             {0x6f0514, 0}, {0x6f0518, 0}, {0x6f051c, 0}, {0x6f0520, 0}, {0x6f0524, 0}, {0x6f0500, 1},
                             {0x6f04c0, 0}, {0x6f04cc, 0x10u}, {0x6f04c0, 1},
                             {0x6f0480, 0x82000000u},
                             {0x616dc0, 0x40060038u}}));
    // GV100 has no AVMute in the GCP; TU102 does.
    CHECK(h.gcp(1, true) == NvEvoStatus::Unsupported);
    NvEvoHdmi tu(bar, time, chip(0x162));
    CHECK(tu.gcp(7, true) == NvEvoStatus::Ok && bar.peek(0x6f1ccc) == 0x01u && (bar.peek(0x6f1cc0) & 1) == 1);
    CHECK(tu.gcp(8, true) == NvEvoStatus::BadArgument);
    // Single units: an empty frame turns the unit off and writes nothing else.
    bar.clear_log();
    CHECK(tu.avi(0, 0, ConstByteView()) == NvEvoStatus::Ok && bar.wrote_exactly({{0x6f0000, 0}}));
    bar.clear_log();
    CHECK(tu.vendor(0, 0, ConstByteView()) == NvEvoStatus::Ok && bar.wrote_exactly({{0x6f0100, 0}}));
    const auto vsi11 = frame(11, 0x80);
    bar.clear_log();
    CHECK(tu.vendor(0, 0, view(vsi11)) == NvEvoStatus::BadArgument && bar.writes().empty());
    // Under GSP-RM: the infoframes and GCP are the host's, the HDMI control and scrambling are RM's.
    NvEvoHdmi gsp(bar, time, chip(0x162), true);
    CHECK(gsp.gsp_rm() && gsp.enable(setup(0, 0, avi, vsi)) == NvEvoStatus::GspOwned && gsp.disable(0, 0) == NvEvoStatus::GspOwned);
    CHECK(gsp.scrambling(0, 594000, false) == NvEvoStatus::GspOwned);
    CHECK(gsp.avi(2, 0, view(avi)) == NvEvoStatus::Ok && bar.peek(0x6f0808) == kAviHeader && bar.peek(0x6f0800) == 1);
    CHECK(gsp.gcp(2, false) == NvEvoStatus::Ok && bar.peek(0x6f08cc) == 0x10u);
    // AD102 always runs GSP-RM.
    NvEvoHdmi ad(bar, time, chip(0x192));
    CHECK(ad.gsp_rm() && ad.enable(setup(0, 0, avi, vsi)) == NvEvoStatus::GspOwned);
  }
}

void gb202() {
  RegisterModel bar("bar0", 0x1000000);
  FakeDriverTime time;
  NvEvoHdmi h(bar, time, chip(0x1a2));
  CHECK(h.form() == NvEvoHdmiForm::Gb202 && h.gsp_rm() && h.enable(setup(0, 0, frame(17), {})) == NvEvoStatus::GspOwned);
  // AVI as GV100.
  const auto avi = frame(17);
  CHECK(h.avi(1, 0, view(avi)) == NvEvoStatus::Ok && bar.peek(0x6f0408) == kAviHeader && bar.peek(0x6f0418) == kAvi1H);
  // The vendor infoframe through generic unit 1 (12.8.3), 31 bytes.
  const auto vsi = frame(31, 0x80);
  bar.clear_log();
  CHECK(h.vendor(1, 0, view(vsi)) == NvEvoStatus::Ok);
  uint32_t slot[kNvEvoGenericSlotWords];
  CHECK(nv_evo_pack_generic_infoframe(view(vsi), slot) == NvEvoStatus::Ok);
  std::vector<W> want = {{0x6f0538, 0}, {0x6f0538, 0x00800000u}, {0x6f07f0, 1}};
  for (const uint32_t w : slot) want.push_back({0x6f07f4, w});
  want.push_back({0x6f053c, 0});
  want.push_back({0x6f0538, 0x41u});
  want.push_back({0x6f07f8, 2});
  CHECK(bar.wrote_exactly(want));
  // Busy for a while: it waits, then writes.
  bar.clear_log();
  bar.poke(0x6f0138, 0x00400041u);
  bar.define(0x6f0138).script({0x00400041u, 0x00400040u, 0x00400040u, 0x00000040u});
  const uint64_t before = time.total_delay_us();
  CHECK(h.vendor(0, 0, view(vsi)) == NvEvoStatus::Ok && time.total_delay_us() > before && bar.peek(0x6f0138) == 0x41u);
  // Only disabling: the wait, and nothing after it.
  bar.clear_log();
  CHECK(h.vendor(0, 0, ConstByteView()) == NvEvoStatus::Ok && bar.write_count() == 1 && (bar.peek(0x6f0138) & 1) == 0);
  // Busy for ever: Timeout after 2 s, no data written.
  bar.clear_log();
  bar.poke(0x6f0138, 0x00400000u);
  const uint64_t t0 = time.total_delay_us();
  CHECK(h.vendor(0, 0, view(vsi)) == NvEvoStatus::Timeout && time.total_delay_us() - t0 >= NvEvoHdmi::kGenericBusyTimeoutUs);
  CHECK(bar.writes_to(0x6f03f4).empty());
  const auto vsi32 = frame(32, 0x80);
  CHECK(h.vendor(0, 0, view(vsi32)) == NvEvoStatus::BadArgument);
  // GCP: the data byte masked, the deep-colour bits kept.
  bar.poke(0x6f004c, 0x00000a10u);
  CHECK(h.gcp(0, true) == NvEvoStatus::Ok && bar.peek(0x6f004c) == 0x00000a01u && (bar.peek(0x6f0040) & 1) == 1);
  CHECK(h.gcp(0, false) == NvEvoStatus::Ok && bar.peek(0x6f004c) == 0x00000a10u);
  bar.set_dead(true);
  CHECK(h.vendor(0, 0, view(vsi)) == NvEvoStatus::DeviceLost);
}

void scrambling() {
  RegisterModel bar("bar0", 0x1000000);
  FakeDriverTime time;
  NvEvoHdmi h(bar, time, chip(0x124));
  bar.poke(0x61ddbc, 0xf0u);
  CHECK(h.scrambling(3, 594000, false) == NvEvoStatus::Ok && bar.peek(0x61ddbc) == 0xf3u);
  CHECK(h.scrambling(3, 340000, false) == NvEvoStatus::Ok && bar.peek(0x61ddbc) == 0xf0u);
  CHECK(h.scrambling(3, 297000, true) == NvEvoStatus::Ok && bar.peek(0x61ddbc) == 0xf1u);
  CHECK(h.scrambling(8, 297000, true) == NvEvoStatus::BadArgument);
  NvEvoHdmi gm107(bar, time, chip(0x117));
  CHECK(gm107.scrambling(0, 594000, false) == NvEvoStatus::Unsupported);
  NvEvoHdmi ga(bar, time, chip(0x172));
  CHECK(ga.scrambling(7, 600000, false) == NvEvoStatus::Ok && bar.peek(0x61fdbc) == 3);
  bar.set_dead(true);
  CHECK(h.scrambling(0, 594000, false) == NvEvoStatus::DeviceLost);
}

}  // namespace

int main() {
  packing();
  forms_and_ctrl();
  enable_g84_gt215();
  enable_gf119_gk104_gv100();
  gb202();
  scrambling();
  if (g_failed) {
    printf("NvEvoHdmiTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvEvoHdmiTest: all passed\n");
  return 0;
}
