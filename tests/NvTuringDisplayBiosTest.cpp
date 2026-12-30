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

// NvTuringDisplayBios over the synthetic board VBIOS of tests/FakeNvTuringDisplayVbios.hpp (TU104 and GA104): the DCB outputs with the
// disabled entry left out, GPIO and CCB entries in DisplayEvo's form, hot-plug pins from the connector table, the IED Init script run on
// the interpreter, the DP scripts with script 0 a script on Turing and a rate list from GA100 on, the link-compare list, drive levels, and
// the failure paths (no image, no ROM, no BIT, a lost GPU, missing tables), plus every truncation and single-bit flip of the image going
// through every query without a fault.
#include <string.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeNvTuringCheck.hpp"
#include "FakeNvTuringDisplayVbios.hpp"
#include "FakeDriverTime.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringDisplayBios.hpp"

using namespace hardware::nv_turing;
using namespace nvturingtest;
namespace ev = hardware::nv_evo;
namespace vb = hardware::nv_vbios;
using ES = ev::NvEvoStatus;
using VS = NvTuringVbiosStatus;

namespace {

const NvTuringChip& chip(uint16_t chipset) { return *nv_turing_find_chip(chipset); }

vb::NvVbiosPciIds ids() {
  vb::NvVbiosPciIds i;
  i.vendor = 0x10de;
  i.device = 0x1e84;
  return i;
}

struct Board {
  explicit Board(uint16_t chipset) : c(chip(chipset)), bar("bar0", 0x1000000), bios(arena, c, bar, time) {
    bar.define(0x000).reset_value(uint64_t{chipset} << 20).read_only();
  }
  NvTuringChip c;
  drivertest::DmaArena arena{1ull << 20};
  drivertest::RegisterModel bar;
  drivertest::FakeDriverTime time;
  NvTuringDisplayBios bios;
};

ConstByteView view(const std::vector<uint8_t>& v) { return ConstByteView(v.data(), v.size()); }

ev::NvEvoDpOutputKey dp_key(const NvTuringDisplayBios& bios, uint8_t head) {
  ev::NvEvoDcbOutput o;
  CHECK(bios.dcb_output(1, o));
  ev::NvEvoDpOutputKey k;
  k.dcb_index = 1;
  k.hasht = o.hasht();
  k.hashm = static_cast<uint16_t>(0x100u << head | 1u << 6 | o.or_mask);
  k.or_index = 1;
  k.link = 1;
  return k;
}

void tables(uint16_t chipset) {
  Board b(chipset);
  const std::vector<uint8_t> image = turing_vbios();
  CHECK(b.bios.load(view(image), ids()) == VS::Ok && b.bios.loaded() && b.bios.has_dcb() && b.bios.has_ied_table() && b.bios.has_dp_table());
  // The disabled entry is left out: two outputs.
  CHECK(b.bios.dcb_output_count() == 2);
  ev::NvEvoDcbOutput o;
  CHECK(b.bios.dcb_output(0, o) && o.type == ev::dcb_type::kTmds && o.or_mask == 1 && o.link == 1 && o.heads == 0xf && o.connector == 0 &&
        o.i2c_index == 0 && o.hdmi_allowed && !o.edp);
  CHECK(b.bios.dcb_output(1, o) && o.type == ev::dcb_type::kDp && o.or_mask == 2 && o.connector == 1 && o.i2c_index == 1 &&
        o.dp_max_lanes == 4 && !o.edp);
  CHECK(!b.bios.dcb_output(2, o));
  // GPIO and CCB.
  CHECK(b.bios.gpio_count() == 3);
  ev::NvEvoGpioEntry g;
  CHECK(b.bios.gpio_entry(0, g) && g.line == kHotplugLineA && g.function == 0x07);
  CHECK(b.bios.gpio_entry(1, g) && g.line == kHotplugLineB && g.function == 0x08);
  CHECK(b.bios.gpio_entry(2, g) && g.function == ev::NvEvoGpioEntry::kUnused);
  CHECK(!b.bios.gpio_entry(3, g));
  ev::NvEvoCcbEntry e;
  CHECK(b.bios.ccb_entry(0, e) && e.type == ev::NvEvoCcbType::Pmgr && e.i2c_port == 0 && e.aux_port == ev::NvEvoCcbEntry::kNone && !e.shared);
  CHECK(b.bios.ccb_entry(1, e) && e.i2c_port == 1 && e.aux_port == 1 && e.shared);
  CHECK(!b.bios.ccb_entry(2, e));
  CHECK(b.bios.ccb_primary() == 0 && b.bios.ccb_secondary() == 1);
  // Hot-plug pins.
  CHECK(b.bios.hotplug_index(0).has_value() && b.bios.hotplug_index(0).value() == 0);
  CHECK(b.bios.hotplug_index(1).has_value() && b.bios.hotplug_index(1).value() == 1);
  CHECK(!b.bios.hotplug_index(2).has_value() && !b.bios.hotplug_index(3).has_value());
  // No LVDS table on this board.
  ev::NvEvoPanelInfo panel;
  CHECK(!b.bios.has_lvds_table() && !b.bios.lvds_panel(panel));
  // Out of range.
  ev::NvEvoPllLimits limits;
  CHECK(!b.bios.vpll_limits(kNvTuringDisplayHeads, limits));
  CHECK(b.bios.set_vpll(kNvTuringDisplayHeads, 148500) == ES::BadArgument && b.bios.set_vpll(0, 0) == ES::BadArgument);
}

void ied_scripts() {
  Board b(0x164);
  const std::vector<uint8_t> image = turing_vbios();
  CHECK(b.bios.load(view(image), ids()) == VS::Ok);
  ev::NvEvoDcbOutput o;
  CHECK(b.bios.dcb_output(0, o));
  ev::NvEvoIedRequest r;
  r.script = ev::NvEvoIedScript::Init;
  r.dcb_index = 0;
  r.hasht = o.hasht();
  r.hashm = static_cast<uint16_t>(0x100u << 2 | 1u << 6 | 1u);
  r.head = 2;
  CHECK(b.bios.run_ied_script(r) == ES::Ok && b.bios.scripts_run() == 1 && b.bar.peek(kIedScriptReg) == 0x1ed);
  // Null scripts run nothing.
  r.script = ev::NvEvoIedScript::OffInt1;
  CHECK(b.bios.run_ied_script(r) == ES::Ok && b.bios.scripts_run() == 1);
  // No configuration for the protocol.
  r.script = ev::NvEvoIedScript::OnInt2;
  r.protocol = 1;
  CHECK(b.bios.run_ied_script(r) == ES::NotFound);
  // A key that matches no entry (SOR 1), a DCB index past the end, a head past VPLL3.
  r.script = ev::NvEvoIedScript::Init;
  r.hashm = static_cast<uint16_t>(0x100u | 1u << 6 | 2u);
  CHECK(b.bios.run_ied_script(r) == ES::NotFound);
  r.dcb_index = 5;
  CHECK(b.bios.run_ied_script(r) == ES::BadArgument);
  r.dcb_index = 0;
  r.head = 4;
  CHECK(b.bios.run_ied_script(r) == ES::BadArgument);
  // A board without the 'U' token has no IED table.
  Board bare(0x164);
  VbiosOptions opt;
  opt.tables = false;
  const std::vector<uint8_t> none = turing_vbios(opt);
  CHECK(bare.bios.load(view(none), ids()) == VS::Ok && !bare.bios.has_ied_table() && !bare.bios.has_dp_table());
  r.head = 0;
  r.hashm = static_cast<uint16_t>(0x100u | 1u << 6 | 1u);
  CHECK(bare.bios.run_ied_script(r) == ES::NotFound);
  CHECK(bare.bios.dcb_output_count() == 2);
}

void dp_turing() {
  Board b(0x164);
  const std::vector<uint8_t> image = turing_vbios();
  CHECK(b.bios.load(view(image), ids()) == VS::Ok);
  const ev::NvEvoDpOutputKey k = dp_key(b.bios, 1);
  ev::NvEvoDpInfo info;
  CHECK(b.bios.dp_info(k, info) == ES::Ok && info.version == 0x41 && !info.mst);
  // Script 0 is a script on Turing.
  CHECK(b.bios.run_dp_script(k, ev::NvEvoDpScript::BeforeTraining) == ES::Ok && b.bar.peek(kDpScriptReg) == 0xd0 && b.bios.scripts_run() == 1);
  CHECK(b.bios.run_dp_script(k, ev::NvEvoDpScript::DisableTraining) == ES::Ok && b.bar.peek(kDpScriptReg + 16) == 0xd4);
  ev::NvEvoDpListEntry entry;
  CHECK(!b.bios.dp_list_entry(k, ev::NvEvoDpList::Script0Rates, 0, entry));
  // The link-compare list in the 0x30 form, four entries at most.
  const uint8_t rates[4] = {0x1e, 0x14, 0x0a, 0x06};
  for (uint32_t i = 0; i < 4; ++i) {
    CHECK(b.bios.dp_list_entry(k, ev::NvEvoDpList::LinkCompare, i, entry) && entry.value == rates[i] && entry.script == kLinkScripts + 0x10 * i);
  }
  CHECK(!b.bios.dp_list_entry(k, ev::NvEvoDpList::LinkCompare, 4, entry));
  CHECK(b.bios.run_script_at(k, static_cast<uint16_t>(kLinkScripts + 0x10)) == ES::Ok && b.bar.peek(kDpScriptReg + 0x44) == 0xe1);
  CHECK(b.bios.run_script_at(k, 0) == ES::Ok);
  // Drive levels: a clamped request picks an entry of the one level table.
  ev::NvEvoDpDriveLevel level;
  CHECK(b.bios.dp_drive_level(k, 0, 0, 0, level) && level.drive_current == 0x40 && level.pre_emphasis == 0x80 && level.tx_pu == 1);
  CHECK(b.bios.dp_drive_level(k, 0, 1, 1, level) && level.drive_current >= 0x40 && level.drive_current < 0x40 + 40);
  // A key that is not DP, an index past the end.
  ev::NvEvoDpOutputKey wrong = k;
  wrong.hasht = 0x0002;
  CHECK(b.bios.dp_info(wrong, info) == ES::NotFound && b.bios.run_dp_script(wrong, ev::NvEvoDpScript::AfterTraining) == ES::NotFound);
  wrong = k;
  wrong.dcb_index = 2;
  CHECK(b.bios.dp_info(wrong, info) == ES::BadArgument && !b.bios.dp_drive_level(wrong, 0, 0, 0, level));
  CHECK(b.bios.run_dp_script(k, static_cast<ev::NvEvoDpScript>(5)) == ES::BadArgument);
}

void dp_ampere() {
  Board b(0x174);
  VbiosOptions opt;
  opt.ga10x_script0 = true;
  const std::vector<uint8_t> image = turing_vbios(opt);
  CHECK(b.bios.load(view(image), ids()) == VS::Ok);
  const ev::NvEvoDpOutputKey k = dp_key(b.bios, 0);
  // From GA100 script 0 is a list: never run.
  CHECK(b.bios.run_dp_script(k, ev::NvEvoDpScript::BeforeTraining) == ES::Ok && b.bios.scripts_run() == 0);
  CHECK(b.bar.writes_to(kDpScriptReg).empty());
  ev::NvEvoDpListEntry entry;
  CHECK(b.bios.dp_list_entry(k, ev::NvEvoDpList::Script0Rates, 0, entry) && entry.value == 0x14 && entry.script == kLinkScripts);
  CHECK(b.bios.dp_list_entry(k, ev::NvEvoDpList::Script0Rates, 1, entry) && entry.value == 0x0a && entry.script == kLinkScripts + 0x10);
  CHECK(b.bios.run_dp_script(k, ev::NvEvoDpScript::AfterTraining) == ES::Ok && b.bar.peek(kDpScriptReg + 4) == 0xd1);
  CHECK(b.bios.dp_list_entry(k, ev::NvEvoDpList::LinkCompare, 0, entry) && entry.value == 0x1e);
}

void failures() {
  Board b(0x164);
  CHECK(b.bios.load(ConstByteView(), ids()) == VS::NoImage && !b.bios.loaded());
  std::vector<uint8_t> junk(0x1000, 0x5a);
  CHECK(b.bios.load(view(junk), ids()) == VS::BadImage && !b.bios.loaded());
  // A ROM image without a BIT header.
  std::vector<uint8_t> image = turing_vbios();
  for (uint32_t i = 0x100; i < 0x106; ++i) image[i] = 0;
  CHECK(b.bios.load(view(image), ids()) == VS::NoBit && !b.bios.loaded());
  // Unloaded: nothing answers.
  ev::NvEvoDcbOutput o;
  ev::NvEvoGpioEntry g;
  ev::NvEvoCcbEntry e;
  CHECK(b.bios.dcb_output_count() == 0 && !b.bios.dcb_output(0, o) && b.bios.gpio_count() == 0 && !b.bios.gpio_entry(0, g) &&
        !b.bios.ccb_entry(0, e) && !b.bios.hotplug_index(0).has_value() && b.bios.set_vpll(0, 148500) == ES::NotFound);
  // No DCB: no outputs, GPIO or CCB.
  VbiosOptions opt;
  opt.dcb = false;
  const std::vector<uint8_t> no_dcb = turing_vbios(opt);
  CHECK(b.bios.load(view(no_dcb), ids()) == VS::Ok && !b.bios.has_dcb() && b.bios.dcb_output_count() == 0 && b.bios.gpio_count() == 0);
  // A lost GPU.
  const std::vector<uint8_t> good = turing_vbios();
  b.bar.set_dead(true);
  CHECK(b.bios.load(view(good), ids()) == VS::DeviceLost && !b.bios.loaded());
  b.bar.set_dead(false);
  CHECK(b.bios.load(view(good), ids()) == VS::Ok);
  b.bar.set_dead(true);
  CHECK(b.bios.set_vpll(0, 148500) == ES::DeviceLost);
  b.bar.set_dead(false);
  // The image is copied: changing the caller's buffer afterwards changes nothing.
  std::vector<uint8_t> mine = turing_vbios();
  CHECK(b.bios.load(view(mine), ids()) == VS::Ok);
  memset(mine.data(), 0, mine.size());
  CHECK(b.bios.dcb_output_count() == 2 && b.bios.dcb_output(1, o) && o.type == ev::dcb_type::kDp);
  for (uint32_t i = 0; i < 6; ++i) CHECK(strcmp(nv_turing_vbios_status_name(static_cast<VS>(i)), "?") != 0);
}

// Every query, whatever the image holds.
void exercise(NvTuringDisplayBios& bios) {
  for (uint32_t i = 0; i < bios.dcb_output_count() + 1; ++i) {
    ev::NvEvoDcbOutput o;
    if (!bios.dcb_output(i, o)) continue;
    (void)bios.hotplug_index(o.connector);
    ev::NvEvoDpOutputKey k;
    k.dcb_index = i;
    k.hasht = o.hasht();
    k.hashm = static_cast<uint16_t>(0x100u | 1u << 6 | o.or_mask);
    ev::NvEvoDpInfo info;
    (void)bios.dp_info(k, info);
    for (uint32_t s = 0; s < 5; ++s) (void)bios.run_dp_script(k, static_cast<ev::NvEvoDpScript>(s));
    ev::NvEvoDpListEntry entry;
    for (uint32_t n = 0; n < 5; ++n) {
      if (bios.dp_list_entry(k, ev::NvEvoDpList::LinkCompare, n, entry)) (void)bios.run_script_at(k, entry.script);
      (void)bios.dp_list_entry(k, ev::NvEvoDpList::Script0Rates, n, entry);
    }
    ev::NvEvoDpDriveLevel level;
    (void)bios.dp_drive_level(k, 3, 3, 3, level);
    ev::NvEvoIedRequest r;
    r.dcb_index = i;
    r.hasht = k.hasht;
    r.hashm = k.hashm;
    for (uint32_t s = 0; s < 5; ++s) {
      r.script = static_cast<ev::NvEvoIedScript>(s);
      r.clock_khz = 148500;
      (void)bios.run_ied_script(r);
    }
  }
  for (uint32_t i = 0; i < bios.gpio_count() + 1; ++i) {
    ev::NvEvoGpioEntry g;
    (void)bios.gpio_entry(i, g);
  }
  for (uint32_t i = 0; i < 4; ++i) {
    ev::NvEvoCcbEntry e;
    (void)bios.ccb_entry(i, e);
    (void)bios.hotplug_index(static_cast<uint8_t>(i));
    ev::NvEvoPllLimits l;
    (void)bios.vpll_limits(i, l);
  }
  ev::NvEvoPanelInfo panel;
  (void)bios.lvds_panel(panel);
}

void truncation_and_flips() {
  Board b(0x174);
  VbiosOptions opt;
  opt.ga10x_script0 = true;
  const std::vector<uint8_t> image = turing_vbios(opt);
  // Truncated at every 16 bytes: the ROM does not open (its declared size is past the end) or opens with what is there.
  for (size_t length = 0; length < 0x900; length += 16) {
    const VS s = b.bios.load(ConstByteView(image.data(), length), ids());
    if (s == VS::Ok) exercise(b.bios);
  }
  // Each bit of the tables flipped in turn.
  std::vector<uint8_t> flipped = image;
  uint32_t loaded = 0;
  for (size_t at = 0x30; at < 0x840; ++at) {
    for (uint32_t bit = 0; bit < 8; ++bit) {
      flipped[at] = static_cast<uint8_t>(image[at] ^ (1u << bit));
      if (b.bios.load(view(flipped), ids()) == VS::Ok) {
        ++loaded;
        exercise(b.bios);
      }
      flipped[at] = image[at];
    }
  }
  CHECK(loaded > 0);
}

}  // namespace

int main() {
  tables(0x164);
  tables(0x174);
  ied_scripts();
  dp_turing();
  dp_ampere();
  failures();
  truncation_and_flips();
  return nvturingtest::report("NvTuringDisplayBiosTest");
}
