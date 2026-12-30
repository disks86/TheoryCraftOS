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

// Nv50DisplayBios (the INvEvoBios of an NV50-family board, NV50Tesla.md 12 through DisplayEvo.md and VideoBios.md sections 6 and 12) on
// the synthetic image of FakeNv50DisplayVbios.hpp and a BAR0 register model:
//   - DCB outputs in order with the unused entry left out, every field; the connectors' hot-plug pins;
//   - GPIO and CCB entries, the primary and secondary bus;
//   - the IED scripts of a mode set with the head and OR context (seen through the scripts' address modifiers), the clock-compare rule
//     (strictly below), a configuration without lists, the refusals (no entry, no configuration, a bad index or a third head), a truncated
//     script and a dead GPU;
//   - VPLL programming through the VideoBios unit's NV50 and GT215 paths (VPLL0 at 0x614100, VPLL1 at 0x614900), the limits, a head past
//     the two of this family, an unreachable clock;
//   - LVDS panel data from the strap (0x101000 bits 27:24), the DAC load values;
//   - no DP table: every DP question NotFound (the boards of this family with DP have one; the parser is the VideoBios unit's, tested there);
//   - an unloaded VBIOS, and every single-bit flip of the display tables plus truncated copies (no crash, no read outside the image).
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeNv50Check.hpp"
#include "FakeNv50DisplayVbios.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50DisplayBios.hpp"

using namespace hardware::nv_nv50;
using drivertest::DmaArena;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
using nv50test::Nv50DisplayVbios;
namespace vb = hardware::nv_vbios;
namespace ev = hardware::nv_evo;
using ES = ev::NvEvoStatus;

namespace {

struct Rig {
  explicit Rig(uint32_t panel_strap = 3, uint16_t chipset = 0x84) : chip(nv50test::chip(chipset)), bar0("bar0", 0x1000000) {
    bar0.poke(0x000000, (uint32_t{chipset} << 20) | 0xa1);
    bar0.poke(0x00154c, 1u << 2);
    identity.chipset = chipset;
    identity.crystal_khz = 27000;
    bar0.poke(0x101000, 0x00400000u | panel_strap << 24);   // 27 MHz crystal, the flat-panel strap
    bar0.define(0x6013d4).width(1);
    bar0.define(0x6013d5).width(1);
  }
  bool load(Nv50Vbios& vbios, ConstByteView image) {
    Nv50VbiosSources sources;
    sources.platform = image;
    sources.only = vb::NvVbiosShadowKind::Platform;
    vb::NvVbiosPciIds ids;
    ids.vendor = 0x10de;
    ids.device = 0x0400;
    return vbios.load(bar0, chip, identity, sources, ids) == Nv50VbiosStatus::Ok;
  }
  DmaArena arena;
  Nv50Chip chip;
  Nv50Identity identity;
  RegisterModel bar0;
  FakeDriverTime time;
};

// A mode-set IED request for DisplayEvo output `index` on `head` (hashm = 0x100 << head | ffs(link) << 6 | or_mask).
ev::NvEvoIedRequest ied(Nv50DisplayBios& bios, uint32_t index, ev::NvEvoIedScript script, uint8_t head, uint8_t protocol, uint8_t flags,
                        uint32_t khz) {
  ev::NvEvoDcbOutput o;
  CHECK(bios.dcb_output(index, o));
  ev::NvEvoIedRequest r;
  r.script = script;
  r.dcb_index = index;
  r.hasht = o.hasht();
  r.hashm = static_cast<uint16_t>(0x100u << head | (o.link != 0 ? uint32_t(__builtin_ctz(o.link) + 1) : 0u) << 6 | o.or_mask);
  r.protocol = protocol;
  r.flags = flags;
  r.clock_khz = khz;
  r.or_index = static_cast<uint8_t>(__builtin_ctz(o.or_mask));
  r.link = o.link;
  r.head = head;
  return r;
}

ev::NvEvoDpOutputKey dp_key() {
  ev::NvEvoDpOutputKey k;
  k.dcb_index = 0;
  k.hasht = 0x0002;
  k.hashm = 0x0141;
  k.or_index = 0;
  k.link = 1;
  return k;
}

void outputs() {
  Rig r;
  Nv50DisplayVbios image;
  Nv50Vbios vbios(r.arena);
  CHECK(r.load(vbios, image.view()));
  Nv50DisplayBios bios(r.chip, r.bar0, r.time, vbios);
  CHECK(bios.has_ied_table() && !bios.has_dp_table() && bios.has_lvds_table());
  CHECK(bios.dcb_output_count() == 3);
  ev::NvEvoDcbOutput o;
  CHECK(bios.dcb_output(0, o) && o.type == ev::dcb_type::kTmds && o.i2c_index == 0 && o.heads == 3 && o.connector == 0 && o.or_mask == 1 &&
        o.link == 1 && o.hdmi_allowed && !o.edp && o.location == 0 && o.hasht() == 0x0002);
  CHECK(bios.dcb_output(1, o) && o.type == ev::dcb_type::kCrt && o.i2c_index == 1 && o.heads == 3 && o.connector == 1 && o.or_mask == 1 &&
        o.crt_max_khz == 400000);
  // The unused entry is gone: output 2 is the LVDS panel (DCB position 3).
  CHECK(bios.vbios_output(2) != nullptr && bios.vbios_output(2)->index == 3);
  CHECK(bios.dcb_output(2, o) && o.type == ev::dcb_type::kLvds && o.i2c_index == 0xf && o.or_mask == 2 && o.link == 1 && o.connector == 2);
  CHECK(!bios.dcb_output(3, o) && bios.vbios_output(3) == nullptr);
  // Hot-plug pins: connector 0 has HPD A (index 0), the VGA and LVDS connectors none, connector 7 does not exist.
  CHECK(bios.hotplug_index(0).has_value() && bios.hotplug_index(0).value() == 0);
  CHECK(!bios.hotplug_index(1).has_value() && !bios.hotplug_index(2).has_value() && !bios.hotplug_index(7).has_value());

  // GPIO.
  CHECK(bios.gpio_count() == 3);
  ev::NvEvoGpioEntry g;
  CHECK(bios.gpio_entry(0, g) && g.line == Nv50DisplayVbios::kHpdLine && g.function == 0x07 && g.log[0] == 2 && g.log[1] == 2 && !g.default_on);
  CHECK(bios.gpio_entry(1, g) && g.line == Nv50DisplayVbios::kPanelPowerLine && g.function == 0x01 && g.log[0] == 0 && g.log[1] == 1 &&
        g.default_on);
  CHECK(bios.gpio_entry(2, g) && g.function == ev::NvEvoGpioEntry::kUnused);
  CHECK(!bios.gpio_entry(3, g));

  // CCB.
  CHECK(bios.ccb_primary() == 0 && bios.ccb_secondary() == 1);
  ev::NvEvoCcbEntry c;
  CHECK(bios.ccb_entry(0, c) && c.type == ev::NvEvoCcbType::NvioBitBang && c.i2c_port == 0 && c.aux_port == ev::NvEvoCcbEntry::kNone && !c.shared);
  CHECK(bios.ccb_entry(1, c) && c.type == ev::NvEvoCcbType::NvioBitBang && c.i2c_port == 1);
  CHECK(!bios.ccb_entry(2, c) && !bios.ccb_entry(0x1000, c));

  // DAC load and LVDS (the strap in 0x101000 bits 27:24).
  CHECK(bios.dac_load_value() == 0x150 && bios.tv_dac_load_value() == 0xa0);
  ev::NvEvoPanelInfo p;
  CHECK(bios.lvds_panel(p) && p.dual_link && p.bpc8 && p.dual_link_clock_khz == 112000);
  {
    Rig r1(1);
    Nv50Vbios v1(r1.arena);
    CHECK(r1.load(v1, image.view()));
    Nv50DisplayBios b1(r1.chip, r1.bar0, r1.time, v1);
    CHECK(b1.lvds_panel(p) && p.dual_link && !p.bpc8);
    r1.bar0.set_dead(true);
    CHECK(!b1.lvds_panel(p));
  }
}

void ied_scripts() {
  Rig r;
  Nv50DisplayVbios image;
  Nv50Vbios vbios(r.arena);
  CHECK(r.load(vbios, image.view()));
  Nv50DisplayBios bios(r.chip, r.bar0, r.time, vbios);
  const uint32_t reg = Nv50DisplayVbios::kIedReg;
  using S = ev::NvEvoIedScript;

  // Script 0 with the OR (SOR 0), script 1, script 2 with the head (1: + 0x800).
  CHECK(bios.run_ied_script(ied(bios, 0, S::Init, 0, 1, 0, 0)) == ES::Ok && r.bar0.peek(reg) == 0xa0);
  CHECK(bios.run_ied_script(ied(bios, 0, S::OffInt1, 0, 1, 0, 0)) == ES::Ok && r.bar0.peek(reg + 4) == 0xa1);
  CHECK(bios.run_ied_script(ied(bios, 0, S::OffInt2, 1, 1, 0, 0)) == ES::Ok && r.bar0.peek(reg + 8 + 0x800) == 0xa2 &&
        r.bar0.writes_to(reg + 8).empty());
  // OnInt2: clock list 0, the first entry strictly below the SOR clock.
  CHECK(bios.run_ied_script(ied(bios, 0, S::OnInt2, 1, 1, 0, 200000)) == ES::Ok && r.bar0.peek(reg + 12 + 0x800) == 0xb0);
  CHECK(bios.run_ied_script(ied(bios, 0, S::OnInt2, 1, 1, 0, 165000)) == ES::Ok && r.bar0.peek(reg + 12 + 0x800) == 0xb1);
  CHECK(bios.run_ied_script(ied(bios, 0, S::OnInt2, 0, 1, 0, 100000)) == ES::Ok && r.bar0.peek(reg + 12) == 0xb1);
  // OnInt3: list 1, with the head.
  CHECK(bios.run_ied_script(ied(bios, 0, S::OnInt3, 1, 1, 0, 100000)) == ES::Ok && r.bar0.peek(reg + 16 + 0x800) == 0xc0);
  CHECK(bios.scripts_run() == 7);
  // The dual-link configuration has no lists: nothing runs.
  CHECK(bios.run_ied_script(ied(bios, 0, S::OnInt2, 0, 5, 1, 300000)) == ES::Ok && bios.scripts_run() == 7);
  // Refusals: no configuration with that protocol / those flags, no entry for the output, a bad index, a head past the two of NV50.
  CHECK(bios.run_ied_script(ied(bios, 0, S::OnInt2, 0, 2, 0, 100000)) == ES::NotFound);
  CHECK(bios.run_ied_script(ied(bios, 0, S::OnInt2, 0, 1, 2, 100000)) == ES::NotFound);
  CHECK(bios.run_ied_script(ied(bios, 1, S::Init, 0, 0, 0, 0)) == ES::NotFound);   // the CRT has no IED entry
  ev::NvEvoIedRequest bad = ied(bios, 0, S::Init, 0, 1, 0, 0);
  bad.dcb_index = 9;
  CHECK(bios.run_ied_script(bad) == ES::BadArgument);
  bad = ied(bios, 0, S::Init, 0, 1, 0, 0);
  bad.head = 2;
  CHECK(bios.run_ied_script(bad) == ES::BadArgument);
  CHECK(bios.scripts_run() == 7);

  // A script that runs off the end of the image: BadArgument, and no read past it (ASan).
  {
    Rig r2;
    Nv50DisplayVbios broken;
    broken.b.u16(Nv50DisplayVbios::kIedTmds + 8, Nv50DisplayVbios::kSize - 4);
    broken.b.u8(Nv50DisplayVbios::kSize - 4, 0x7a);
    broken.seal();
    Nv50Vbios v2(r2.arena);
    CHECK(r2.load(v2, broken.view()));
    Nv50DisplayBios b2(r2.chip, r2.bar0, r2.time, v2);
    CHECK(b2.run_ied_script(ied(b2, 0, S::OffInt1, 0, 1, 0, 0)) == ES::BadArgument && !b2.last_script().ok());
    r2.bar0.set_dead(true);
    CHECK(b2.run_ied_script(ied(b2, 0, S::OffInt1, 0, 1, 0, 0)) == ES::DeviceLost);
  }
}

void vplls(uint16_t chipset) {
  Rig r(3, chipset);
  Nv50DisplayVbios image;
  Nv50Vbios vbios(r.arena);
  CHECK(r.load(vbios, image.view()));
  Nv50DisplayBios bios(r.chip, r.bar0, r.time, vbios);
  ev::NvEvoPllLimits l;
  CHECK(bios.vpll_limits(0, l) && l.vco1_min_khz == 1000000 && l.vco1_max_khz == 2000000 && l.vco1_input_min_khz == 13000 &&
        l.vco1_input_max_khz == 54000 && l.m1_min == 1 && l.m1_max == 13 && l.n1_min == 32 && l.n1_max == 255 && l.refclk_khz == 27000);
  CHECK(bios.vpll_limits(1, l) && !bios.vpll_limits(2, l));
  // The VideoBios unit's VPLL writes at 0x614100 / 0x614900 (VideoBios.md "Programming the PLLs"): each clock reaches the PLL's registers.
  for (const uint32_t head : {0u, 1u}) {
    for (const uint32_t khz : {25175u, 74250u, 148500u}) {
      const uint32_t reg = head == 0 ? Nv50DisplayVbios::kVpll0 : Nv50DisplayVbios::kVpll1;
      r.bar0.clear_log();
      CHECK(bios.set_vpll(head, khz) == ES::Ok);
      bool wrote = false;
      for (const auto& w : r.bar0.writes()) wrote |= w.offset >= reg && w.offset < reg + 0x20;
      CHECK(wrote);
      const uint32_t other = head == 0 ? Nv50DisplayVbios::kVpll1 : Nv50DisplayVbios::kVpll0;
      bool touched_other = false;
      for (const auto& w : r.bar0.writes()) touched_other |= w.offset >= other && w.offset < other + 0x20;
      CHECK(!touched_other);
    }
  }
  CHECK(bios.set_vpll(2, 148500) == ES::BadArgument);   // NV50 has two heads
  CHECK(bios.set_vpll(0, 0) == ES::BadArgument);
  CHECK(bios.set_vpll(0, 9000000) == ES::BadArgument);   // above what the VCO reaches
  r.bar0.set_dead(true);
  CHECK(bios.set_vpll(0, 148500) == ES::DeviceLost);
}

void dp() {
  // No DP table in this image: every DP question is NotFound (and a bad index BadArgument), and nothing runs.
  Rig r;
  Nv50DisplayVbios image;
  Nv50Vbios vbios(r.arena);
  CHECK(r.load(vbios, image.view()));
  Nv50DisplayBios bios(r.chip, r.bar0, r.time, vbios);
  const ev::NvEvoDpOutputKey k = dp_key();
  ev::NvEvoDpInfo info;
  ev::NvEvoDpListEntry e;
  ev::NvEvoDpDriveLevel d;
  CHECK(bios.dp_info(k, info) == ES::NotFound && bios.run_dp_script(k, ev::NvEvoDpScript::BeforeTraining) == ES::NotFound);
  CHECK(!bios.dp_list_entry(k, ev::NvEvoDpList::LinkCompare, 0, e) && !bios.dp_drive_level(k, 0, 0, 0, d));
  CHECK(!bios.dp_list_entry(k, ev::NvEvoDpList::Script0Rates, 0, e));
  CHECK(!bios.dp_list_entry(k, ev::NvEvoDpList::LinkCompare, kNv50DpLinkRates, e));
  ev::NvEvoDpOutputKey other = k;
  other.dcb_index = 7;
  CHECK(bios.dp_info(other, info) == ES::BadArgument && bios.run_script_at(other, Nv50DisplayVbios::ied_script(0)) == ES::BadArgument);
  // run_script_at on a real output runs the script with the OR.
  other.dcb_index = 0, other.or_index = 0;
  CHECK(bios.run_script_at(other, Nv50DisplayVbios::ied_script(0)) == ES::Ok && r.bar0.peek(Nv50DisplayVbios::kIedReg) == 0xa0);
  CHECK(bios.run_script_at(other, 0) == ES::Ok && bios.scripts_run() == 1);
}

void unloaded() {
  Rig r;
  Nv50Vbios vbios(r.arena);
  Nv50DisplayBios bios(r.chip, r.bar0, r.time, vbios);
  ev::NvEvoGpioEntry g;
  ev::NvEvoCcbEntry c;
  ev::NvEvoDcbOutput o;
  ev::NvEvoPllLimits l;
  ev::NvEvoPanelInfo p;
  CHECK(bios.dcb_output_count() == 0 && !bios.dcb_output(0, o) && bios.gpio_count() == 0 && !bios.gpio_entry(0, g) && !bios.ccb_entry(0, c));
  CHECK(bios.ccb_primary() == 2 && bios.ccb_secondary() == 2 && bios.dac_load_value() == 0 && !bios.lvds_panel(p) && !bios.vpll_limits(0, l));
  CHECK(bios.set_vpll(0, 148500) == ES::NotFound);
  ev::NvEvoIedRequest q;
  CHECK(bios.run_ied_script(q) == ES::BadArgument);
  ev::NvEvoDpInfo info;
  CHECK(bios.dp_info(dp_key(), info) == ES::BadArgument);
}

// Every display-table byte with one bit flipped (the bit cycles with the offset), and the image cut short: the adapter answers with a
// status for each question and never reads outside the image.
void flips() {
  const Nv50DisplayVbios clean;
  uint32_t loaded = 0;
  for (uint32_t at = Nv50DisplayVbios::kDcb; at < Nv50DisplayVbios::kLvds + 0x10; ++at) {
    Nv50DisplayVbios image;
    image.b.rom[at] ^= static_cast<uint8_t>(1u << (at % 8));
    image.seal();
    Rig r;
    Nv50Vbios vbios(r.arena);
    if (!r.load(vbios, image.view())) continue;
    ++loaded;
    Nv50DisplayBios bios(r.chip, r.bar0, r.time, vbios);
    ev::NvEvoDcbOutput o;
    ev::NvEvoGpioEntry g;
    ev::NvEvoCcbEntry c;
    ev::NvEvoPllLimits l;
    ev::NvEvoPanelInfo p;
    ev::NvEvoDpInfo info;
    ev::NvEvoDpListEntry e;
    ev::NvEvoDpDriveLevel d;
    for (uint32_t i = 0; i < bios.dcb_output_count(); ++i) {
      if (!bios.dcb_output(i, o)) continue;
      ev::NvEvoIedRequest q;
      q.dcb_index = i;
      q.hasht = o.hasht();
      q.hashm = static_cast<uint16_t>(0x100u | o.or_mask);
      for (const ev::NvEvoIedScript s : {ev::NvEvoIedScript::Init, ev::NvEvoIedScript::OnInt2, ev::NvEvoIedScript::OnInt3}) {
        q.script = s;
        q.clock_khz = 148500;
        (void)bios.run_ied_script(q);
      }
    }
    for (uint32_t i = 0; i < bios.gpio_count() && i < 64; ++i) (void)bios.gpio_entry(i, g);
    for (uint32_t i = 0; i < 8; ++i) (void)bios.ccb_entry(i, c);
    (void)bios.vpll_limits(0, l);
    (void)bios.set_vpll(0, 148500);
    (void)bios.lvds_panel(p);
    const ev::NvEvoDpOutputKey k = dp_key();
    (void)bios.dp_info(k, info);
    for (uint32_t i = 0; i < 5; ++i) (void)bios.dp_list_entry(k, ev::NvEvoDpList::LinkCompare, i, e);
    (void)bios.run_dp_script(k, ev::NvEvoDpScript::BeforeTraining);
    (void)bios.dp_drive_level(k, 3, 0, 3, d);
  }
  CHECK(loaded > 0);
  // Copies cut short inside the display tables: the shadow refuses them or the tables read as truncated, never a read past the copy.
  for (const uint32_t bytes : {0x1010u, 0x1120u, 0x1210u, 0x1430u, 0x1510u, 0x1910u, 0x1a05u}) {
    Rig r;
    Nv50Vbios vbios(r.arena);
    std::vector<uint8_t> cut(clean.b.rom.begin(), clean.b.rom.begin() + bytes);
    if (!r.load(vbios, ConstByteView(cut.data(), cut.size()))) continue;
    Nv50DisplayBios bios(r.chip, r.bar0, r.time, vbios);
    ev::NvEvoDcbOutput o;
    for (uint32_t i = 0; i < bios.dcb_output_count(); ++i) (void)bios.dcb_output(i, o);
    ev::NvEvoDpListEntry e;
    (void)bios.dp_list_entry(dp_key(), ev::NvEvoDpList::LinkCompare, 0, e);
  }
}

}  // namespace

int main() {
  outputs();
  ied_scripts();
  vplls(0x84);
  vplls(0xa3);   // GT215: the fractional VPLL path
  dp();
  unloaded();
  flips();
  return nv50test::report("Nv50DisplayBiosTest");
}
