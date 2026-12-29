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

// NvKeplerDisplayBios (the INvEvoBios of a Kepler board, NVE0Kepler.md 12 through DisplayEvo.md and VideoBios.md sections 6 and 12) on
// the synthetic image of FakeNvKeplerDisplayVbios.hpp and a BAR0 register model:
//   - DCB outputs in order with the unused entry left out, every field, eDP from the connector table;
//   - GPIO and CCB entries (bit-bang, AUX with a shared pad), the primary and secondary bus;
//   - the IED scripts of a mode set with the head, OR and link context (seen through the scripts' address modifiers), the clock-compare
//     rule (strictly below), a configuration without lists, the refusals (no entry, no configuration, a bad index), a truncated script
//     and a dead GPU;
//   - VPLL programming (the GF100 writes, the frequency the coefficients give, checked with the document's formula), the limits, a VPLL
//     the table does not list, an unreachable clock;
//   - LVDS panel data from the strap, the DAC load values;
//   - the DP table: info with MST, the five scripts, the link-compare list, the drive levels with the clamping of VideoBios.md section 12;
//   - an unloaded VBIOS, and every single-bit flip of the display tables (no crash, no read outside the image, every answer a status).
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeNvKeplerCheck.hpp"
#include "FakeNvKeplerDisplayVbios.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerDisplayBios.hpp"

using namespace hardware::nv_kepler;
using drivertest::DmaArena;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
using nvktest::KeplerDisplayVbios;
namespace vb = hardware::nv_vbios;
namespace ev = hardware::nv_evo;
using ES = ev::NvEvoStatus;

namespace {

struct Rig {
  explicit Rig(uint32_t panel_strap = 3) : chip(nvktest::chip(0xe4)), bar0("bar0", nvktest::kBar0Bytes) {
    bar0.poke(0x000000, (uint32_t{0xe4} << 20) | 0xa1);
    bar0.poke(0x101000, 0x00400000u | panel_strap << 24);   // 27 MHz crystal, the flat-panel strap
    bar0.define(0x6013d4).width(1);
    bar0.define(0x6013d5).width(1);
  }
  bool load(NvKeplerVbios& vbios, ConstByteView image) {
    NvKeplerVbiosSources sources;
    sources.platform = image;
    vb::NvVbiosPciIds ids;
    ids.vendor = 0x10de;
    ids.device = 0x1180;
    return vbios.load(bar0, chip, 27000, ids, sources) == NvKeplerStatus::Ok;
  }
  DmaArena arena;
  NvKeplerChip chip;
  RegisterModel bar0;
  FakeDriverTime time;
};

// A mode-set IED request for DisplayEvo output `index` on `head` (hashm = 0x100 << head | ffs(link) << 6 | or_mask).
ev::NvEvoIedRequest ied(NvKeplerDisplayBios& bios, uint32_t index, ev::NvEvoIedScript script, uint8_t head, uint8_t protocol, uint8_t flags,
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
  k.dcb_index = 1;
  k.hasht = 0x0006;
  k.hashm = 0x0142;
  k.or_index = 1;
  k.link = 1;
  return k;
}

void outputs() {
  Rig r;
  KeplerDisplayVbios image;
  NvKeplerVbios vbios(r.arena);
  CHECK(r.load(vbios, image.view()));
  NvKeplerDisplayBios bios(r.chip, r.bar0, r.time, vbios);
  CHECK(bios.has_ied_table() && bios.has_dp_table() && bios.has_lvds_table());
  CHECK(bios.dcb_output_count() == 4);
  ev::NvEvoDcbOutput o;
  CHECK(bios.dcb_output(0, o) && o.type == ev::dcb_type::kTmds && o.i2c_index == 0 && o.heads == 0xf && o.connector == 0 && o.or_mask == 1 &&
        o.link == 1 && o.hdmi_allowed && !o.edp && o.location == 0 && o.hasht() == 0x0002);
  CHECK(bios.dcb_output(1, o) && o.type == ev::dcb_type::kDp && o.i2c_index == 1 && o.or_mask == 2 && o.link == 1 && o.edp &&
        o.dp_max_bw == 0x0a && o.dp_max_lanes == 4 && !o.hdmi_allowed);
  // The unused entry is gone: output 2 is the CRT (DCB position 3), output 3 the LVDS panel.
  CHECK(bios.dcb_output(2, o) && o.type == ev::dcb_type::kCrt && o.i2c_index == 2 && o.heads == 3 && o.crt_max_khz == 400000);
  CHECK(bios.vbios_output(2) != nullptr && bios.vbios_output(2)->index == 3);
  CHECK(bios.dcb_output(3, o) && o.type == ev::dcb_type::kLvds && o.i2c_index == 0xf && o.or_mask == 4 && o.link == 1);
  CHECK(!bios.dcb_output(4, o) && bios.vbios_output(4) == nullptr);

  // GPIO.
  CHECK(bios.gpio_count() == 3);
  ev::NvEvoGpioEntry g;
  CHECK(bios.gpio_entry(0, g) && g.line == 3 && g.function == 0x07 && g.log[0] == 2 && g.log[1] == 2 && !g.default_on);
  CHECK(bios.gpio_entry(1, g) && g.line == 5 && g.function == 0x01 && g.log[0] == 0 && g.log[1] == 1 && g.default_on);
  CHECK(bios.gpio_entry(2, g) && g.function == ev::NvEvoGpioEntry::kUnused);
  CHECK(!bios.gpio_entry(3, g));

  // CCB.
  CHECK(bios.ccb_primary() == 0 && bios.ccb_secondary() == 1);
  ev::NvEvoCcbEntry c;
  CHECK(bios.ccb_entry(0, c) && c.type == ev::NvEvoCcbType::NvioBitBang && c.i2c_port == 0 && c.aux_port == ev::NvEvoCcbEntry::kNone && !c.shared);
  CHECK(bios.ccb_entry(1, c) && c.type == ev::NvEvoCcbType::NvioAux && c.aux_port == 1 && c.shared && c.i2c_port == 1);
  CHECK(bios.ccb_entry(2, c) && c.type == ev::NvEvoCcbType::NvioBitBang && c.i2c_port == 2);
  CHECK(!bios.ccb_entry(3, c) && !bios.ccb_entry(0x1000, c));

  // DAC load and LVDS.
  CHECK(bios.dac_load_value() == 0x150 && bios.tv_dac_load_value() == 0xa0);
  ev::NvEvoPanelInfo p;
  CHECK(bios.lvds_panel(p) && p.dual_link && p.bpc8 && p.dual_link_clock_khz == 112000);
  {
    Rig r1(1);
    NvKeplerVbios v1(r1.arena);
    CHECK(r1.load(v1, image.view()));
    NvKeplerDisplayBios b1(r1.chip, r1.bar0, r1.time, v1);
    CHECK(b1.lvds_panel(p) && p.dual_link && !p.bpc8);
    r1.bar0.set_dead(true);
    CHECK(!b1.lvds_panel(p));
  }
}

void ied_scripts() {
  Rig r;
  KeplerDisplayVbios image;
  NvKeplerVbios vbios(r.arena);
  CHECK(r.load(vbios, image.view()));
  NvKeplerDisplayBios bios(r.chip, r.bar0, r.time, vbios);
  const uint32_t reg = KeplerDisplayVbios::kIedReg;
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
  // OnInt3: list 1, with the link (A: no offset).
  CHECK(bios.run_ied_script(ied(bios, 0, S::OnInt3, 0, 1, 0, 100000)) == ES::Ok && r.bar0.peek(reg + 16) == 0xc0);
  ev::NvEvoIedRequest b = ied(bios, 0, S::OnInt3, 0, 1, 0, 100000);
  b.link = 2;
  CHECK(bios.run_ied_script(b) == ES::Ok && r.bar0.peek(reg + 16 + 0x80) == 0xc0);
  CHECK(bios.scripts_run() == 8);
  // The dual-link configuration has no lists: nothing runs. The DP entry has no scripts: nothing runs.
  CHECK(bios.run_ied_script(ied(bios, 0, S::OnInt2, 0, 5, 1, 300000)) == ES::Ok && bios.scripts_run() == 8);
  CHECK(bios.run_ied_script(ied(bios, 1, S::Init, 0, 8, 0, 0)) == ES::Ok && bios.scripts_run() == 8);
  // Refusals: no configuration with that protocol / those flags, no entry for the output, a bad index or head.
  CHECK(bios.run_ied_script(ied(bios, 0, S::OnInt2, 0, 2, 0, 100000)) == ES::NotFound);
  CHECK(bios.run_ied_script(ied(bios, 0, S::OnInt2, 0, 1, 2, 100000)) == ES::NotFound);
  CHECK(bios.run_ied_script(ied(bios, 2, S::Init, 0, 0, 0, 0)) == ES::NotFound);   // the CRT has no IED entry
  ev::NvEvoIedRequest bad = ied(bios, 0, S::Init, 0, 1, 0, 0);
  bad.dcb_index = 9;
  CHECK(bios.run_ied_script(bad) == ES::BadArgument);
  bad = ied(bios, 0, S::Init, 0, 1, 0, 0);
  bad.head = 4;
  CHECK(bios.run_ied_script(bad) == ES::BadArgument);
  CHECK(bios.scripts_run() == 8);

  // A script that runs off the end of the image: BadArgument, and no read past it (ASan).
  {
    Rig r2;
    KeplerDisplayVbios broken;
    broken.b.u16(KeplerDisplayVbios::kIedTmds + 8, KeplerDisplayVbios::kSize - 4);
    broken.b.u8(KeplerDisplayVbios::kSize - 4, 0x7a);
    broken.seal();
    NvKeplerVbios v2(r2.arena);
    CHECK(r2.load(v2, broken.view()));
    NvKeplerDisplayBios b2(r2.chip, r2.bar0, r2.time, v2);
    CHECK(b2.run_ied_script(ied(b2, 0, S::OffInt1, 0, 1, 0, 0)) == ES::BadArgument && !b2.last_script().ok());
    r2.bar0.set_dead(true);
    CHECK(b2.run_ied_script(ied(b2, 0, S::OffInt1, 0, 1, 0, 0)) == ES::DeviceLost);
  }
}

void vplls() {
  Rig r;
  KeplerDisplayVbios image;
  NvKeplerVbios vbios(r.arena);
  CHECK(r.load(vbios, image.view()));
  NvKeplerDisplayBios bios(r.chip, r.bar0, r.time, vbios);
  ev::NvEvoPllLimits l;
  CHECK(bios.vpll_limits(0, l) && l.vco1_min_khz == 1000000 && l.vco1_max_khz == 2000000 && l.vco1_input_min_khz == 13000 &&
        l.vco1_input_max_khz == 54000 && l.m1_min == 1 && l.m1_max == 13 && l.n1_min == 32 && l.n1_max == 255 && l.log2p_min == 1 &&
        l.log2p_max == 31 && l.refclk_khz == 27000);
  CHECK(bios.vpll_limits(1, l) && !bios.vpll_limits(2, l) && !bios.vpll_limits(4, l));

  // GF100 - GP10x VPLL writes (VideoBios.md "Programming the PLLs"); the coefficients give the clock by the document's formula
  // ref x (N + (fN + 4096) / 8192) / M / P.
  for (const uint32_t head : {0u, 1u}) {
    for (const uint32_t khz : {25175u, 74250u, 148500u, 154000u}) {
      const uint32_t reg = head == 0 ? KeplerDisplayVbios::kVpll0 : KeplerDisplayVbios::kVpll1;
      r.bar0.clear_log();
      CHECK(bios.set_vpll(head, khz) == ES::Ok);
      CHECK((r.bar0.peek(reg + 0x0c) & 0x100) != 0);
      const uint32_t coeff = static_cast<uint32_t>(r.bar0.peek(reg + 4));
      const uint32_t p = coeff >> 16 & 0x3f, n = coeff >> 8 & 0xff, m = coeff & 0xff;
      const int32_t fn = static_cast<int16_t>(static_cast<uint32_t>(r.bar0.peek(reg + 0x10)) >> 16);
      CHECK(p >= 1 && m >= 1 && n >= 32);
      if (p == 0 || m == 0) continue;
      // 27000 x (N x 8192 + fN + 4096) / 8192 / M / P, in integer arithmetic.
      const int64_t out = int64_t{27000} * (int64_t{n} * 8192 + fn + 4096) / 8192 / m / p;
      CHECK(out >= int64_t{khz} - 2 && out <= int64_t{khz} + 2);
      CHECK(r.bar0.writes_to(reg + 4).size() == 1 && r.bar0.writes_to(reg + 0x10).size() == 1);
    }
  }
  CHECK(bios.set_vpll(2, 148500) == ES::NotFound);    // the table has no VPLL2 entry
  CHECK(bios.set_vpll(4, 148500) == ES::BadArgument);
  CHECK(bios.set_vpll(0, 0) == ES::BadArgument);
  CHECK(bios.set_vpll(0, 9000000) == ES::BadArgument);   // above what N reaches
  r.bar0.set_dead(true);
  CHECK(bios.set_vpll(0, 148500) == ES::DeviceLost);
}

void dp() {
  Rig r;
  KeplerDisplayVbios image;
  NvKeplerVbios vbios(r.arena);
  CHECK(r.load(vbios, image.view()));
  NvKeplerDisplayBios bios(r.chip, r.bar0, r.time, vbios);
  const ev::NvEvoDpOutputKey k = dp_key();
  ev::NvEvoDpInfo info;
  CHECK(bios.dp_info(k, info) == ES::Ok && info.version == 0x40 && info.flags == 0x01 && info.mst);
  // The five scripts, each with the OR (SOR 1: + 0x800).
  const uint32_t reg = KeplerDisplayVbios::kDpReg + 0x800;
  using D = ev::NvEvoDpScript;
  const D order[] = {D::BeforeTraining, D::AfterTraining, D::EnableSpread, D::DisableSpread, D::DisableTraining};
  for (uint32_t n = 0; n < 5; ++n) CHECK(bios.run_dp_script(k, order[n]) == ES::Ok && r.bar0.peek(reg + 4 * n) == 0xd0 + n);
  CHECK(bios.scripts_run() == 5);
  // The link-compare list (version 0x40: {u8 bw, u16 script}), bounded at four entries.
  ev::NvEvoDpListEntry e;
  CHECK(bios.dp_list_entry(k, ev::NvEvoDpList::LinkCompare, 0, e) && e.value == 0x14 && e.script == KeplerDisplayVbios::dp_script(5));
  CHECK(bios.dp_list_entry(k, ev::NvEvoDpList::LinkCompare, 1, e) && e.value == 0x0a && e.script == KeplerDisplayVbios::dp_script(6));
  CHECK(bios.dp_list_entry(k, ev::NvEvoDpList::LinkCompare, 2, e) && e.value == 0x06 && e.script == 0);
  CHECK(!bios.dp_list_entry(k, ev::NvEvoDpList::LinkCompare, kNvKeplerDpLinkRates, e));
  CHECK(!bios.dp_list_entry(k, ev::NvEvoDpList::Script0Rates, 0, e));   // GA100's
  CHECK(bios.run_script_at(k, KeplerDisplayVbios::dp_script(6)) == ES::Ok && r.bar0.peek(reg + 24) == 0xd6);
  CHECK(bios.run_script_at(k, 0) == ES::Ok && bios.scripts_run() == 6);
  // Drive levels: index pc x 10 + vsoff[vs] + pe, vsoff = {0, 4, 7, 9}, after the clamping.
  ev::NvEvoDpDriveLevel d;
  CHECK(bios.dp_drive_level(k, 0, 1, 1, d) && d.post_cursor == 5 && d.drive_current == 0x15 && d.pre_emphasis == 0x45 && d.tx_pu == 0x85);
  CHECK(bios.dp_drive_level(k, 0, 0, 0, d) && d.drive_current == 0x10);
  CHECK(bios.dp_drive_level(k, 0, 2, 2, d) && d.drive_current == 0x10 + 6);   // vs clamped to 3 - pe = 1
  CHECK(bios.dp_drive_level(k, 0, 0, 3, d) && d.drive_current == 0x10 + 3);   // pe 3 forces vs 0
  CHECK(bios.dp_drive_level(k, 1, 0, 0, d) && d.drive_current == 0x10 + 10);
  CHECK(bios.dp_drive_level(k, 3, 3, 0, d) && d.drive_current == 0x10 + 39);
  // An output the table does not list, and a bad index.
  ev::NvEvoDpOutputKey other = k;
  other.hasht = 0x0002;
  CHECK(bios.dp_info(other, info) == ES::NotFound && bios.run_dp_script(other, D::AfterTraining) == ES::NotFound);
  CHECK(!bios.dp_list_entry(other, ev::NvEvoDpList::LinkCompare, 0, e) && !bios.dp_drive_level(other, 0, 0, 0, d));
  other = k;
  other.dcb_index = 7;
  CHECK(bios.dp_info(other, info) == ES::BadArgument && bios.run_script_at(other, KeplerDisplayVbios::dp_script(0)) == ES::BadArgument);
  CHECK(bios.scripts_run() == 6);
}

void unloaded() {
  Rig r;
  NvKeplerVbios vbios(r.arena);
  NvKeplerDisplayBios bios(r.chip, r.bar0, r.time, vbios);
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
  const KeplerDisplayVbios clean;
  uint32_t loaded = 0;
  for (uint32_t at = KeplerDisplayVbios::kDcb; at < KeplerDisplayVbios::kLvds + 0x10; ++at) {
    KeplerDisplayVbios image;
    image.b.rom[at] ^= static_cast<uint8_t>(1u << (at % 8));
    image.seal();
    Rig r;
    NvKeplerVbios vbios(r.arena);
    if (!r.load(vbios, image.view())) continue;
    ++loaded;
    NvKeplerDisplayBios bios(r.chip, r.bar0, r.time, vbios);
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
  for (const uint32_t bytes : {0x1010u, 0x1120u, 0x1430u, 0x1610u, 0x1750u, 0x1910u}) {
    Rig r;
    NvKeplerVbios vbios(r.arena);
    std::vector<uint8_t> cut(clean.b.rom.begin(), clean.b.rom.begin() + bytes);
    if (!r.load(vbios, ConstByteView(cut.data(), cut.size()))) continue;
    NvKeplerDisplayBios bios(r.chip, r.bar0, r.time, vbios);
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
  vplls();
  dp();
  unloaded();
  flips();
  return nvktest::report("NvKeplerDisplayBiosTest");
}
