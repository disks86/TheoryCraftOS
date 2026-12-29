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

// NvFermiDisplayBios, the INvEvoBios of the Fermi display (NVC0Fermi.md section 12 over VideoBios.md sections 6 and 12), against the
// synthetic GF108M image of tests/FakeNvFermiDisplayVbios.hpp loaded through NvFermiVbios: the DCB outputs (unused entries skipped, the
// heads narrowed to the display style's), GPIO and CCB entries, every IED script with its head, OR and link context and the clock-compare
// rule, VPLL programming through the 7.2 sequence and the limits, the LVDS record of the flat-panel strap, the DAC load values, the DP
// table 2.1 (scripts, the 10 kHz link-compare list, the searched drive levels), a script the image gets wrong, a dead bus, an unloaded
// VBIOS, the GF119 head count, and every truncation and bit flip of the display tables.
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeNvFermiCheck.hpp"
#include "FakeNvFermiDisplayVbios.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiDisplayBios.hpp"
#include "RegisterModel.hpp"

using namespace hardware::nv_fermi;
using drivertest::RegisterModel;
using nvfermitest::FermiDisplayVbios;
namespace ev = hardware::nv_evo;
namespace vb = hardware::nv_vbios;
using ES = ev::NvEvoStatus;

namespace {

constexpr uint64_t kBar0 = 16u << 20;

struct Board {
  explicit Board(uint16_t chipset = 0xc1, const std::vector<uint8_t>* image = nullptr) : chip(nvfermitest::chip(chipset)), bar0("bar0", kBar0) {
    bar0.poke(0x000000, uint32_t{chipset} << 20 | 0xa1);
    bar0.poke(kNvfFlatPanelStrap, 0x02400000);   // flat-panel strap 2, 27 MHz crystal
    rom = image != nullptr ? *image : FermiDisplayVbios{}.b.rom;
    NvFermiVbiosSources sources;
    sources.platform = ConstByteView(rom.data(), rom.size());
    sources.only = vb::NvVbiosShadowKind::Platform;
    status = vbios.load(bar0, chip, 27000, sources);
  }
  NvFermiChip chip;
  RegisterModel bar0;
  drivertest::FakeDriverTime time;
  drivertest::DmaArena arena;
  std::vector<uint8_t> rom;
  NvFermiVbios vbios{arena};
  NvFermiStatus status = NvFermiStatus::Ok;
};

ev::NvEvoIedRequest ied(ev::NvEvoIedScript script, uint32_t dcb_index, uint16_t hasht, uint16_t hashm, uint8_t head) {
  ev::NvEvoIedRequest r;
  r.script = script;
  r.dcb_index = dcb_index;
  r.hasht = hasht;
  r.hashm = hashm;
  r.head = head;
  return r;
}

ev::NvEvoDpOutputKey dp_key() {
  ev::NvEvoDpOutputKey k;
  k.dcb_index = 3;
  k.hasht = 0x0006;
  k.hashm = 0x0144;   // head 0, link A, SOR 2
  k.or_index = 2;
  k.link = 1;
  return k;
}

void outputs() {
  Board board;
  CHECK(board.status == NvFermiStatus::Ok);
  NvFermiDisplayBios bios(board.chip, board.bar0, board.time, board.vbios);
  CHECK(bios.heads() == 2 && bios.has_ied_table() && bios.has_dp_table() && bios.has_lvds_table());
  CHECK(bios.dcb_output_count() == 4);   // the unused entry is not an output
  ev::NvEvoDcbOutput o;
  CHECK(bios.dcb_output(0, o) && o.type == ev::dcb_type::kLvds && o.or_mask == 1 && o.link == 1 && o.i2c_index == 0xf && o.heads == 3);
  CHECK(bios.dcb_output(1, o) && o.type == ev::dcb_type::kCrt && o.or_mask == 1 && o.i2c_index == 1 && o.connector == 1);
  CHECK(o.heads == 3);   // DCB heads 0x7: GT215-style display has two
  CHECK(o.crt_max_khz == 350000);
  CHECK(bios.dcb_output(2, o) && o.type == ev::dcb_type::kTmds && o.or_mask == 2 && o.link == 1 && o.hdmi_allowed && o.connector == 1);
  CHECK(o.hasht() == 0x0002);
  CHECK(bios.dcb_output(3, o) && o.type == ev::dcb_type::kDp && o.or_mask == 4 && o.dp_max_bw == 0x0a && o.dp_max_lanes == 2 && !o.edp);
  CHECK(!bios.dcb_output(4, o) && bios.vbios_output(4) == nullptr);
  CHECK(bios.vbios_output(1) != nullptr && bios.vbios_output(1)->type == vb::kDcbOutputAnalog);

  // The DP connector made an eDP one.
  FermiDisplayVbios edp;
  edp.b.u32(FermiDisplayVbios::kConnectors + 5 + 8, 0x47u);
  edp.seal();
  Board edp_board(0xc1, &edp.b.rom);
  NvFermiDisplayBios edp_bios(edp_board.chip, edp_board.bar0, edp_board.time, edp_board.vbios);
  CHECK(edp_bios.dcb_output(3, o) && o.edp);

  // GF119-style display: four heads, so the CRT keeps its 0x7.
  Board gf119(0xd9);
  NvFermiDisplayBios bios119(gf119.chip, gf119.bar0, gf119.time, gf119.vbios);
  CHECK(bios119.heads() == 4 && bios119.dcb_output(1, o) && o.heads == 7);
}

void gpio_and_ccb() {
  Board board;
  NvFermiDisplayBios bios(board.chip, board.bar0, board.time, board.vbios);
  CHECK(bios.gpio_count() == 3);
  ev::NvEvoGpioEntry g;
  CHECK(bios.gpio_entry(0, g) && g.line == 8 && g.function == 0x01 && g.log[0] == 0 && g.log[1] == 1 && g.default_on);
  CHECK(bios.gpio_entry(1, g) && g.line == 11 && g.function == 0x07 && g.log[0] == 2 && g.log[1] == 2 && !g.default_on && g.unk1 == 1);
  CHECK(bios.gpio_entry(2, g) && g.function == 0xff);
  CHECK(!bios.gpio_entry(3, g));
  ev::NvEvoCcbEntry c;
  CHECK(bios.ccb_entry(0, c) && c.type == ev::NvEvoCcbType::NvioBitBang && c.i2c_port == 0 && c.aux_port == ev::NvEvoCcbEntry::kNone);
  CHECK(bios.ccb_entry(1, c) && c.type == ev::NvEvoCcbType::NvioBitBang && c.i2c_port == 1 && !c.shared);
  CHECK(bios.ccb_entry(2, c) && c.type == ev::NvEvoCcbType::NvioAux && c.aux_port == 2 && c.shared && c.i2c_port == 2);
  CHECK(!bios.ccb_entry(3, c) && !bios.ccb_entry(0x100, c));
  CHECK(bios.ccb_primary() == 1 && bios.ccb_secondary() == 0);
  CHECK(bios.dac_load_value() == 0x154 && bios.tv_dac_load_value() == 0x9c);
}

void ied_scripts() {
  Board board;
  NvFermiDisplayBios bios(board.chip, board.bar0, board.time, board.vbios);
  const uint32_t r = FermiDisplayVbios::kIedReg;
  // TMDS on SOR 1, head 1: hashm 0x200 | link A | OR 2.
  ev::NvEvoIedRequest q = ied(ev::NvEvoIedScript::Init, 2, 0x0002, 0x0242, 1);
  q.or_index = 1;
  q.link = 1;
  CHECK(bios.run_ied_script(q) == ES::Ok && board.bar0.peek(r + 0x800) == 0xa0);   // OR 1
  q.script = ev::NvEvoIedScript::OffInt1;
  CHECK(bios.run_ied_script(q) == ES::Ok && board.bar0.peek(r + 4 + 0x800) == 0xa1);
  q.script = ev::NvEvoIedScript::OffInt2;
  CHECK(bios.run_ied_script(q) == ES::Ok && board.bar0.peek(r + 8 + 0x800) == 0xa2);   // head 1
  // OnInt2: the list's entry strictly below the clock.
  q.script = ev::NvEvoIedScript::OnInt2;
  q.protocol = vb::kOrProtocolTmdsA;
  q.clock_khz = 165001;
  CHECK(bios.run_ied_script(q) == ES::Ok && board.bar0.peek(r + 12 + 0x800) == 0xb0);
  q.clock_khz = 165000;
  CHECK(bios.run_ied_script(q) == ES::Ok && board.bar0.peek(r + 12 + 0x800) == 0xb1);
  q.script = ev::NvEvoIedScript::OnInt3;
  CHECK(bios.run_ied_script(q) == ES::Ok && board.bar0.peek(r + 16) == 0xc0);   // link A: no + 0x80
  const uint32_t ran = bios.scripts_run();
  CHECK(ran == 6 && bios.last_script().ok());
  // Dual-link TMDS: the configuration has no lists, so nothing runs.
  q.protocol = vb::kOrProtocolTmdsDual;
  q.flags = ev::ied_flag::kDualLink;
  CHECK(bios.run_ied_script(q) == ES::Ok && bios.scripts_run() == ran);
  // No configuration for the protocol and flags.
  q.flags = 0;
  CHECK(bios.run_ied_script(q) == ES::NotFound);
  q.protocol = vb::kOrProtocolTmdsB;
  CHECK(bios.run_ied_script(q) == ES::NotFound);
  // No entry for the CRT; a head the style lacks; an output index past the end.
  CHECK(bios.run_ied_script(ied(ev::NvEvoIedScript::Init, 1, 0x0000, 0x0101, 0)) == ES::NotFound);
  CHECK(bios.run_ied_script(ied(ev::NvEvoIedScript::Init, 2, 0x0002, 0x0442, 2)) == ES::BadArgument);
  CHECK(bios.run_ied_script(ied(ev::NvEvoIedScript::Init, 4, 0x0002, 0x0142, 0)) == ES::BadArgument);
  CHECK(bios.scripts_run() == ran);

  // LVDS: the 24-bit configuration, the init script, and an off script the image gets wrong.
  ev::NvEvoIedRequest l = ied(ev::NvEvoIedScript::Init, 0, 0x0003, 0x0141, 0);
  CHECK(bios.run_ied_script(l) == ES::Ok && board.bar0.peek(r + 20) == 0xe0);
  l.script = ev::NvEvoIedScript::OffInt1;
  CHECK(bios.run_ied_script(l) == ES::BadArgument);
  CHECK(bios.last_script().status == vb::NvVbiosScriptStatus::UnknownOpcode && bios.last_script().offset == FermiDisplayVbios::ied_script(7));
  // OffInt2 of the LVDS entry is a null pointer (the 0x0c-byte header has no script 2 set): nothing runs.
  const uint32_t before = bios.scripts_run();
  l.script = ev::NvEvoIedScript::OffInt2;
  CHECK(bios.run_ied_script(l) == ES::Ok && bios.scripts_run() == before);

  // A dead bus: DeviceLost, nothing run.
  board.bar0.set_dead(true);
  CHECK(bios.run_ied_script(ied(ev::NvEvoIedScript::Init, 0, 0x0003, 0x0141, 0)) == ES::DeviceLost);
  CHECK(bios.scripts_run() == before);
  board.bar0.set_dead(false);

  // GF119: head 2 is a head of the style, but the entry's mask has heads 0 and 1 only.
  Board gf119(0xd9);
  NvFermiDisplayBios bios119(gf119.chip, gf119.bar0, gf119.time, gf119.vbios);
  CHECK(bios119.run_ied_script(ied(ev::NvEvoIedScript::Init, 2, 0x0002, 0x0442, 2)) == ES::NotFound);
  CHECK(bios119.run_ied_script(ied(ev::NvEvoIedScript::Init, 2, 0x0002, 0x0842, 4)) == ES::BadArgument);
}

void vplls() {
  Board board;
  NvFermiDisplayBios bios(board.chip, board.bar0, board.time, board.vbios);
  ev::NvEvoPllLimits l;
  CHECK(bios.vpll_limits(0, l) && l.vco1_min_khz == 400000 && l.vco1_max_khz == 1600000 && l.vco1_input_min_khz == 13000 &&
        l.vco1_input_max_khz == 27000 && l.m1_min == 1 && l.m1_max == 255 && l.n1_min == 8 && l.n1_max == 255 && l.log2p_min == 1 &&
        l.log2p_max == 63 && l.refclk_khz == 27000);
  CHECK(bios.vpll_limits(1, l) && !bios.vpll_limits(2, l));

  // 148.5 MHz on head 0: the 7.2 sequence at VPLL0 with the coefficients of 15.3.
  board.bar0.clear_log();
  CHECK(bios.set_vpll(0, 148500) == ES::Ok);
  const vb::NvVbiosPllCoefficients& c = bios.last_vpll();
  CHECK(c.khz == 148500);
  const uint32_t pnm = (c.p & 0x3f) << 16 | (c.n1 & 0xff) << 8 | (c.m1 & 0xff);
  CHECK(board.bar0.wrote_exactly({{0x61410c, 0x100}, {0x614104, pnm}, {0x614110, (c.fn & 0xffff) << 16}}));
  // Head 1 at VPLL1.
  board.bar0.clear_log();
  CHECK(bios.set_vpll(1, 25175) == ES::Ok && !board.bar0.writes_to(0x614904).empty() && board.bar0.writes_to(0x614104).empty());

  // Refused with nothing written: a head the style lacks, a zero clock, a clock no N reaches.
  board.bar0.clear_log();
  CHECK(bios.set_vpll(2, 148500) == ES::BadArgument);
  CHECK(bios.set_vpll(0, 0) == ES::BadArgument);
  CHECK(bios.set_vpll(0, 5000000) == ES::BadArgument);
  CHECK(board.bar0.writes().empty());
  board.bar0.set_dead(true);
  CHECK(bios.set_vpll(0, 148500) == ES::DeviceLost);
  board.bar0.set_dead(false);

  // GF119: head 2 exists, but the table has no VPLL2 entry, and a table without the entry gives no fall-back limits.
  Board gf119(0xd9);
  NvFermiDisplayBios bios119(gf119.chip, gf119.bar0, gf119.time, gf119.vbios);
  CHECK(bios119.set_vpll(2, 148500) == ES::NotFound && !bios119.vpll_limits(2, l));

  // A board without a limits table ('C' renamed): the fall-back limits, if VideoBios has them for the VPLL, and nothing else.
  FermiDisplayVbios no_table;
  no_table.b.u8(FermiDisplayVbios::kBit + 12 + 6, 'X');
  no_table.seal();
  Board fallback(0xc1, &no_table.b.rom);
  NvFermiDisplayBios fb(fallback.chip, fallback.bar0, fallback.time, fallback.vbios);
  const bool have = fb.vpll_limits(0, l);
  const ES set = fb.set_vpll(0, 148500);
  CHECK(have ? (set == ES::Ok || set == ES::BadArgument) : set == ES::NotFound);
}

void lvds() {
  Board board;
  NvFermiDisplayBios bios(board.chip, board.bar0, board.time, board.vbios);
  ev::NvEvoPanelInfo p;
  CHECK(bios.lvds_panel(p) && p.bpc8 && !p.dual_link && p.dual_link_clock_khz == 100000);
  board.bar0.poke(kNvfFlatPanelStrap, 0x03400000);
  CHECK(bios.lvds_panel(p) && p.bpc8 && p.dual_link);
  board.bar0.poke(kNvfFlatPanelStrap, 0x00400000);
  CHECK(bios.lvds_panel(p) && !p.bpc8 && !p.dual_link);
  board.bar0.poke(kNvfFlatPanelStrap, 0xffffffff);
  CHECK(!bios.lvds_panel(p));
  // A desktop board: no LVDS table.
  FermiDisplayVbios desktop;
  desktop.b.u8(FermiDisplayVbios::kBit + 12 + 2 * 6, 'X');
  desktop.seal();
  Board d(0xc1, &desktop.b.rom);
  NvFermiDisplayBios dbios(d.chip, d.bar0, d.time, d.vbios);
  CHECK(!dbios.has_lvds_table() && !dbios.lvds_panel(p));
}

void displayport() {
  Board board;
  NvFermiDisplayBios bios(board.chip, board.bar0, board.time, board.vbios);
  const ev::NvEvoDpOutputKey k = dp_key();
  ev::NvEvoDpInfo info;
  CHECK(bios.dp_info(k, info) == ES::Ok && info.version == 0x21 && info.flags == 0x02 && !info.mst);
  const uint32_t r = FermiDisplayVbios::kDpReg;
  const ev::NvEvoDpScript scripts[] = {ev::NvEvoDpScript::BeforeTraining, ev::NvEvoDpScript::AfterTraining, ev::NvEvoDpScript::EnableSpread,
                                       ev::NvEvoDpScript::DisableSpread, ev::NvEvoDpScript::DisableTraining};
  for (uint32_t n = 0; n < 5; ++n) {
    CHECK(bios.run_dp_script(k, scripts[n]) == ES::Ok && board.bar0.peek(r + 4 * n + 2 * 0x800) == 0xd0 + n);   // OR 2
  }
  CHECK(bios.run_dp_script(k, static_cast<ev::NvEvoDpScript>(5)) == ES::BadArgument);

  // The link-compare list, version 2x: {u16 rate in 10 kHz, u16 script}, highest first.
  ev::NvEvoDpListEntry e;
  CHECK(bios.dp_list_entry(k, ev::NvEvoDpList::LinkCompare, 0, e) && e.value == 27000 && e.script == FermiDisplayVbios::dp_script(5));
  CHECK(bios.dp_list_entry(k, ev::NvEvoDpList::LinkCompare, 1, e) && e.value == 16200 && e.script == FermiDisplayVbios::dp_script(6));
  CHECK(!bios.dp_list_entry(k, ev::NvEvoDpList::LinkCompare, kNvfDpLinkRates, e));
  CHECK(!bios.dp_list_entry(k, ev::NvEvoDpList::Script0Rates, 0, e));   // GA100's
  CHECK(bios.run_script_at(k, FermiDisplayVbios::dp_script(5)) == ES::Ok && board.bar0.peek(r + 20 + 0x1000) == 0xd5);
  const uint32_t ran = bios.scripts_run();
  CHECK(bios.run_script_at(k, 0) == ES::Ok && bios.scripts_run() == ran);

  // Drive levels: version 2x searches the entries by (swing, pre-emphasis) after clamping.
  ev::NvEvoDpDriveLevel level;
  CHECK(bios.dp_drive_level(k, 0, 1, 1, level) && level.drive_current == 0x20 && level.pre_emphasis == 0x06 && level.tx_pu == 4);
  CHECK(bios.dp_drive_level(k, 0, 2, 3, level) && level.drive_current == 0x22 && level.pre_emphasis == 0x11);   // pe 3 forces vs 0
  CHECK(!bios.dp_drive_level(k, 0, 2, 0, level));

  // Another output's key, an index past the end.
  ev::NvEvoDpOutputKey other = k;
  other.hashm = 0x0141;
  CHECK(bios.dp_info(other, info) == ES::NotFound && bios.run_dp_script(other, ev::NvEvoDpScript::BeforeTraining) == ES::NotFound);
  other = k;
  other.dcb_index = 9;
  CHECK(bios.dp_info(other, info) == ES::BadArgument && bios.run_script_at(other, 0x1680) == ES::BadArgument);
  CHECK(!bios.dp_list_entry(other, ev::NvEvoDpList::LinkCompare, 0, e) && !bios.dp_drive_level(other, 0, 0, 0, level));
}

void unloaded() {
  RegisterModel bar0("bar0", kBar0);
  bar0.poke(0x000000, 0xc10000a1);
  drivertest::FakeDriverTime time;
  drivertest::DmaArena arena;
  NvFermiVbios vbios(arena);
  const NvFermiChip chip = nvfermitest::chip(0xc1);
  NvFermiDisplayBios bios(chip, bar0, time, vbios);
  CHECK(bios.dcb_output_count() == 0 && bios.gpio_count() == 0 && bios.ccb_primary() == 2 && bios.ccb_secondary() == 2);
  ev::NvEvoCcbEntry c;
  ev::NvEvoGpioEntry g;
  ev::NvEvoPanelInfo p;
  ev::NvEvoPllLimits l;
  ev::NvEvoDpInfo info;
  CHECK(!bios.ccb_entry(0, c) && !bios.gpio_entry(0, g) && !bios.lvds_panel(p) && !bios.vpll_limits(0, l));
  CHECK(bios.set_vpll(0, 148500) == ES::NotFound && bios.dac_load_value() == 0 && bios.tv_dac_load_value() == 0);
  CHECK(bios.run_ied_script(ied(ev::NvEvoIedScript::Init, 0, 0x0003, 0x0141, 0)) == ES::BadArgument);
  CHECK(bios.dp_info(dp_key(), info) == ES::BadArgument);
  CHECK(bar0.writes().empty());
}

// Every call on an image whose display tables are truncated or carry one flipped bit: nothing reads outside the image (ASan), every
// answer is one of the documented ones, and the VBIOS frees everything.
void exercise(NvFermiDisplayBios& bios) {
  ev::NvEvoDcbOutput o;
  for (uint32_t i = 0; i < bios.dcb_output_count() + 1; ++i) (void)bios.dcb_output(i, o);
  ev::NvEvoGpioEntry g;
  for (uint32_t i = 0; i < bios.gpio_count() + 1; ++i) (void)bios.gpio_entry(i, g);
  ev::NvEvoCcbEntry c;
  for (uint32_t i = 0; i < 4; ++i) (void)bios.ccb_entry(i, c);
  const auto allowed = [](ES s) { return s == ES::Ok || s == ES::NotFound || s == ES::BadArgument || s == ES::Unsupported; };
  const ev::NvEvoIedScript all[] = {ev::NvEvoIedScript::Init, ev::NvEvoIedScript::OffInt1, ev::NvEvoIedScript::OffInt2,
                                    ev::NvEvoIedScript::OnInt2, ev::NvEvoIedScript::OnInt3};
  for (ev::NvEvoIedScript s : all) {
    ev::NvEvoIedRequest q = ied(s, 2, 0x0002, 0x0142, 0);
    q.protocol = vb::kOrProtocolTmdsA;
    q.clock_khz = 148500;
    CHECK(allowed(bios.run_ied_script(q)));
    CHECK(allowed(bios.run_ied_script(ied(s, 0, 0x0003, 0x0141, 0))));
  }
  CHECK(allowed(bios.set_vpll(0, 148500)));
  ev::NvEvoPllLimits l;
  (void)bios.vpll_limits(1, l);
  ev::NvEvoPanelInfo p;
  (void)bios.lvds_panel(p);
  const ev::NvEvoDpOutputKey k = dp_key();
  ev::NvEvoDpInfo info;
  CHECK(allowed(bios.dp_info(k, info)));
  CHECK(allowed(bios.run_dp_script(k, ev::NvEvoDpScript::BeforeTraining)));
  ev::NvEvoDpListEntry e;
  for (uint32_t i = 0; i < kNvfDpLinkRates; ++i) (void)bios.dp_list_entry(k, ev::NvEvoDpList::LinkCompare, i, e);
  ev::NvEvoDpDriveLevel level;
  (void)bios.dp_drive_level(k, 0, 1, 1, level);
  (void)bios.dac_load_value();
}

void damaged_images() {
  const std::vector<uint8_t> good = FermiDisplayVbios{}.b.rom;
  uint32_t loaded = 0;
  const auto attempt = [&](std::vector<uint8_t> image, bool reseal) {
    if (reseal) {
      nvvbiostest::VbiosBuilder b(image.size());
      b.rom = image;
      b.fix_checksum(0, image.size(), image.size() - 1);
      image = b.rom;
    }
    Board board(0xc1, &image);
    if (board.status == NvFermiStatus::Ok) {
      ++loaded;
      NvFermiDisplayBios bios(board.chip, board.bar0, board.time, board.vbios);
      exercise(bios);
    }
    board.vbios.clear();
    CHECK(board.arena.live_heap_allocations() == 0);
  };
  // Truncated copies (the shadow code takes a short image; the tables then run past its end).
  for (size_t length = 0x1000; length < FermiDisplayVbios::kSize; length += 0x37) {
    attempt(std::vector<uint8_t>(good.begin(), good.begin() + static_cast<long>(length)), false);
  }
  // One flipped bit in each byte of the BIT tokens and of every display table.
  const uint32_t areas[][2] = {{FermiDisplayVbios::kBit, 0x2c},  {FermiDisplayVbios::kTokI, 0x40}, {FermiDisplayVbios::kDcb, 0x4b},
                               {FermiDisplayVbios::kCcb, 0x11},  {FermiDisplayVbios::kGpio, 0x10}, {FermiDisplayVbios::kConnectors, 0x11},
                               {FermiDisplayVbios::kIed, 0x9a},  {FermiDisplayVbios::kIedScripts, 0x80}, {FermiDisplayVbios::kDp, 0xf0},
                               {FermiDisplayVbios::kDac, 0x0a},  {FermiDisplayVbios::kPll, 0x1a}, {FermiDisplayVbios::kPllBlock, 0x0e},
                               {FermiDisplayVbios::kLvds, 0x0b}};
  for (const auto& area : areas) {
    for (uint32_t at = area[0]; at < area[0] + area[1]; ++at) {
      for (uint32_t bit = 0; bit < 8; bit += 3) {
        std::vector<uint8_t> flipped = good;
        flipped[at] = static_cast<uint8_t>(flipped[at] ^ (1u << bit));
        attempt(flipped, true);
      }
    }
  }
  CHECK(loaded > 0);
}

}  // namespace

int main() {
  outputs();
  gpio_and_ccb();
  ied_scripts();
  vplls();
  lvds();
  displayport();
  unloaded();
  damaged_images();
  return nvfermitest::report("NvFermiDisplayBiosTest");
}
