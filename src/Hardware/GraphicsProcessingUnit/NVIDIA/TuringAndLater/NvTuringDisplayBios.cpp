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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringDisplayBios.hpp"

namespace hardware::nv_turing {

namespace vb = nv_vbios;
namespace ev = nv_evo;

namespace {

using ES = ev::NvEvoStatus;
using T = vb::NvVbiosTableStatus;
constexpr uint32_t kBoot0 = 0x000000;
constexpr uint32_t kAllOnes = 0xffffffffu;
constexpr uint32_t kDpScripts = 5;          // VideoBios.md "DisplayPort table": scripts 0 - 4 per output entry
constexpr uint16_t kGa100Chipset = 0x170;   // "Order of the DP scripts" step 2: script 0 is a rate list from GA100 on

// Missing is NotFound; anything the image gets wrong is BadArgument (DisplayEvo has no firmware status).
ES table_status(T status) {
  if (status == T::Ok) return ES::Ok;
  return status == T::Absent ? ES::NotFound : ES::BadArgument;
}

ev::NvEvoCcbType ccb_type(vb::NvVbiosCcbType type) {
  switch (type) {
    case vb::NvVbiosCcbType::Unused: return ev::NvEvoCcbType::Unused;
    case vb::NvVbiosCcbType::Nv04BitBang: return ev::NvEvoCcbType::Nv04BitBang;
    case vb::NvVbiosCcbType::Nv4eBitBang: return ev::NvEvoCcbType::Nv4eBitBang;
    case vb::NvVbiosCcbType::NvioBitBang: return ev::NvEvoCcbType::NvioBitBang;
    case vb::NvVbiosCcbType::NvioAux: return ev::NvEvoCcbType::NvioAux;
    case vb::NvVbiosCcbType::Pmgr: return ev::NvEvoCcbType::Pmgr;
  }
  return ev::NvEvoCcbType::Unused;
}

}  // namespace

const char* nv_turing_vbios_status_name(NvTuringVbiosStatus status) {
  switch (status) {
    case NvTuringVbiosStatus::Ok: return "ok";
    case NvTuringVbiosStatus::DeviceLost: return "device lost";
    case NvTuringVbiosStatus::NoImage: return "no VBIOS image";
    case NvTuringVbiosStatus::BadImage: return "VBIOS image does not open";
    case NvTuringVbiosStatus::NoBit: return "VBIOS has no BIT header";
    case NvTuringVbiosStatus::OutOfMemory: return "out of memory";
  }
  return "?";
}

NvTuringDisplayBios::NvTuringDisplayBios(allocators::IAllocator& allocator, const NvTuringChip& chip, driver::IRegisterSpace& bar0,
                                         driver::ITimeSource& time)
    : chip_(chip), bar0_(bar0), time_(time), image_(allocator) {}

void NvTuringDisplayBios::clear() {
  // The interpreter and its board point at the tables: they go first.
  interpreter_.reset();
  host_.reset();
  gpio_lines_.reset();
  vga_.reset();
  environment_ = vb::NvVbiosScriptEnvironment{};
  loaded_ = false;
  rom_ = vb::NvVbiosRom{};
  bit_ = vb::NvVbiosBit{};
  version_ = vb::NvVbiosVersion{};
  tokens_ = vb::NvVbiosTokenInfo{};
  init_ = vb::NvVbiosInitTable{};
  memory_ = vb::NvVbiosMemoryToken{};
  dcb_ = vb::NvVbiosDcb{};
  ccb_ = vb::NvVbiosCcbTable{};
  gpio_ = vb::NvVbiosGpioTable{};
  connectors_ = vb::NvVbiosConnectorTable{};
  ied_ = vb::NvVbiosIedTable{};
  dp_ = vb::NvVbiosDpTable{};
  lvds_ = vb::NvVbiosLvdsTable{};
  dac_ = vb::NvVbiosDacLoad{};
  pll_ = vb::NvVbiosPllContext{};
  has_init_ = has_memory_ = has_dcb_ = has_ccb_ = has_gpio_ = has_connectors_ = false;
  has_ied_ = has_dp_ = has_lvds_ = has_dac_ = false;
  count_ = 0;
  last_ = vb::NvVbiosScriptResult{};
  scripts_run_ = 0;
  image_.clear();
}

NvTuringVbiosStatus NvTuringDisplayBios::load(ConstByteView image, const vb::NvVbiosPciIds& ids) {
  clear();
  if (bar0_.read32(kBoot0) == kAllOnes) [[unlikely]] return NvTuringVbiosStatus::DeviceLost;
  if (image.empty()) [[unlikely]] return NvTuringVbiosStatus::NoImage;
  // The ROM keeps a view into the copy: it is never appended to again while loaded.
  if (!image_.append(image)) [[unlikely]] {
    clear();
    return NvTuringVbiosStatus::OutOfMemory;
  }
  if (rom_.open(image_.view()) != vb::NvVbiosRomStatus::Ok) [[unlikely]] {
    clear();
    return NvTuringVbiosStatus::BadImage;
  }
  if (bit_.open(rom_) != vb::NvVbiosBitStatus::Ok) [[unlikely]] {
    clear();
    return NvTuringVbiosStatus::NoBit;
  }
  parse(ids);
  loaded_ = true;
  return NvTuringVbiosStatus::Ok;
}

void NvTuringDisplayBios::parse(const vb::NvVbiosPciIds& ids) {
  if (!vb::read_version(rom_, &bit_, nullptr, &version_)) version_ = vb::NvVbiosVersion{};
  vb::read_token_info(bit_, version_, &tokens_);
  has_init_ = vb::read_init_table(rom_, &bit_, nullptr, &init_);
  has_memory_ = vb::read_memory_token(bit_, &memory_) == T::Ok;
  // A missing or broken DCB costs the I2C buses, the GPIO lines and the outputs; the display then has nothing to drive.
  has_dcb_ = dcb_.open(rom_, chip_.chipset, true, nullptr, ids) == T::Ok;
  if (has_dcb_) {
    has_ccb_ = vb::parse_ccb_table(rom_, dcb_.header(), &ccb_) == T::Ok;
    has_gpio_ = vb::parse_gpio_table(rom_, dcb_.header(), &gpio_) == T::Ok;
    has_connectors_ = vb::parse_connector_table(rom_, dcb_.header(), &connectors_) == T::Ok;
    for (uint32_t i = 0; i < dcb_.output_count() && count_ < vb::NvVbiosDcb::kMaxOutputs; ++i) {
      const vb::NvVbiosDcbOutput* o = dcb_.output(i);
      if (o == nullptr || o->type == vb::kDcbOutputUnused) continue;   // an entry disabled in place is not an output
      map_[count_++] = static_cast<uint8_t>(i);
    }
  }
  has_ied_ = tokens_.display_table.present && vb::parse_ied_table(rom_, tokens_.display_table.value, &ied_) == T::Ok;
  has_dp_ = tokens_.dp_table.present && vb::parse_dp_table(rom_, tokens_.dp_table.value, &dp_) == T::Ok;
  // Version 0x0a needs a BMP structure, which no BIT image carries.
  has_lvds_ = tokens_.lvds_table.present && vb::parse_lvds_table(rom_, tokens_.lvds_table.value, nullptr, &lvds_) == T::Ok &&
              (lvds_.version == 0x30 || lvds_.version == 0x40);
  if (tokens_.dac_load_table_i.present) {
    const uint16_t a = tokens_.dac_load_table_a.present ? tokens_.dac_load_table_a.value : 0;
    has_dac_ = vb::read_dac_load(rom_, tokens_.dac_load_table_i.value, a, version_.major, &dac_) == T::Ok;
    if (!has_dac_) dac_ = vb::NvVbiosDacLoad{};
  }
  pll_.chipset = chip_.chipset;
  pll_.chip = version_.chip;
  pll_.bios_major = version_.major;
  const uint32_t straps = bar0_.read32(kNvTuringPextdevBoot0);
  pll_.crystal_khz = straps == kAllOnes ? 0 : vb::crystal_from_straps(straps);

  // The interpreter's board.
  const vb::NvVbiosGpioGeneration generation = vb::gpio_generation(chip_.chipset);
  vga_.emplace(bar0_, chip_.chipset);
  gpio_lines_.emplace(bar0_, generation);
  host_.emplace(rom_, has_ccb_ ? ccb_ : empty_ccb_, nullptr, bar0_, time_, generation);
  environment_ = vb::NvVbiosScriptEnvironment{};
  environment_.rom = &rom_;
  environment_.bar0 = &bar0_;
  environment_.time = &time_;
  environment_.vga = &vga_.value();
  environment_.chipset = chip_.chipset;
  environment_.bios_major = version_.major;
  environment_.init = has_init_ ? &init_ : nullptr;
  environment_.ccb = has_ccb_ ? &ccb_ : nullptr;
  environment_.connectors = has_connectors_ ? &connectors_ : nullptr;
  environment_.dp_table = has_dp_ ? &dp_ : nullptr;
  environment_.gpio_table = has_gpio_ ? &gpio_ : nullptr;
  environment_.gpio = &gpio_lines_.value();
  environment_.pll = &pll_;
  environment_.pll_limits_pointer = pll_limits_pointer();
  environment_.memory = has_memory_ ? &memory_ : nullptr;
  environment_.host = has_ccb_ ? &host_.value().value : nullptr;
  interpreter_.emplace(environment_);
}

const vb::NvVbiosDcbOutput* NvTuringDisplayBios::vbios_output(uint32_t index) const {
  if (!loaded_ || !has_dcb_ || index >= count_) [[unlikely]] return nullptr;
  return dcb_.output(map_[index]);
}

Optional<uint32_t> NvTuringDisplayBios::hotplug_index(uint8_t connector) const {
  if (!loaded_ || !has_connectors_) return {};
  vb::NvVbiosConnector c;
  if (vb::read_connector(rom_, connectors_, connector, &c) != T::Ok || c.skip()) return {};
  const uint32_t pins = c.hotplug & 0x7fu;
  if (pins == 0) return {};
  return static_cast<uint32_t>(__builtin_ctz(pins));
}

// --- GPIO and CCB ------------------------------------------------------------------------------------------------------------------------

uint32_t NvTuringDisplayBios::gpio_count() const { return loaded_ && has_gpio_ ? gpio_.entry_count : 0; }

bool NvTuringDisplayBios::gpio_entry(uint32_t index, ev::NvEvoGpioEntry& out) const {
  if (!loaded_ || !has_gpio_ || index >= gpio_.entry_count) [[unlikely]] return false;
  vb::NvVbiosGpioEntry e;
  if (vb::read_gpio_entry(rom_, gpio_, static_cast<uint8_t>(index), &e) != T::Ok) [[unlikely]] return false;
  out = ev::NvEvoGpioEntry{};
  out.line = e.line;
  out.function = e.function;
  out.log[0] = e.log[0];
  out.log[1] = e.log[1];
  out.default_on = e.default_state;
  out.unk0 = e.unk0;
  out.unk1 = e.unk1;
  return true;
}

bool NvTuringDisplayBios::ccb_entry(uint32_t index, ev::NvEvoCcbEntry& out) const {
  if (!loaded_ || !has_ccb_ || index > 0xff) [[unlikely]] return false;
  vb::NvVbiosCcbEntry e;
  if (vb::read_ccb_entry(rom_, ccb_, nullptr, static_cast<uint8_t>(index), &e) != T::Ok) return false;
  out = ev::NvEvoCcbEntry{};
  out.type = ccb_type(e.type);
  out.shared = e.shared;
  switch (e.type) {
    case vb::NvVbiosCcbType::Unused: return false;
    case vb::NvVbiosCcbType::Nv04BitBang:
      out.drive = e.drive;
      out.sense = e.sense;
      return true;
    case vb::NvVbiosCcbType::Nv4eBitBang:
      out.drive = e.nv4e_offset;
      return true;
    case vb::NvVbiosCcbType::NvioBitBang:
      out.i2c_port = e.port;
      out.aux_port = e.shared ? e.shared_port : ev::NvEvoCcbEntry::kNone;
      return true;
    case vb::NvVbiosCcbType::NvioAux:
      out.aux_port = e.port;
      out.i2c_port = e.shared ? e.shared_port : ev::NvEvoCcbEntry::kNone;
      return true;
    case vb::NvVbiosCcbType::Pmgr:
      // Version 0x41 (every Turing and Ampere board): both ports, 0x1f for none; an entry with both shares one pad.
      out.i2c_port = e.port;
      out.aux_port = e.aux_port;
      out.shared = e.port != ev::NvEvoCcbEntry::kNone && e.aux_port != ev::NvEvoCcbEntry::kNone;
      return true;
  }
  return false;
}

uint8_t NvTuringDisplayBios::ccb_primary() const { return loaded_ && has_ccb_ ? ccb_.primary : 2; }
uint8_t NvTuringDisplayBios::ccb_secondary() const { return loaded_ && has_ccb_ ? ccb_.secondary : 2; }

// --- DCB -------------------------------------------------------------------------------------------------------------------------------

bool NvTuringDisplayBios::dcb_output(uint32_t index, ev::NvEvoDcbOutput& out) const {
  const vb::NvVbiosDcbOutput* o = vbios_output(index);
  if (o == nullptr) [[unlikely]] return false;
  out = ev::NvEvoDcbOutput{};
  out.type = o->type;
  out.i2c_index = o->i2c_index;
  out.heads = o->heads;
  out.connector = o->connector;
  out.location = o->location;
  out.or_mask = o->or_mask;
  out.link = o->link;
  out.ext_encoder = o->location != 0 ? o->extdev : 0;
  out.hdmi_allowed = o->dfp && o->dfp_hdmi_allowed;
  out.dp_max_bw = o->dp_link_bw;
  out.dp_max_lanes = o->dp_lanes;
  out.crt_max_khz = o->crt_max_khz;
  if (o->type == vb::kDcbOutputDp && has_connectors_) {
    vb::NvVbiosConnector c;
    out.edp = vb::read_connector(rom_, connectors_, o->connector, &c) == T::Ok && c.type == vb::kConnectorEdp;
  }
  return true;
}

// --- Scripts ---------------------------------------------------------------------------------------------------------------------------

ES NvTuringDisplayBios::run(uint16_t script, const vb::NvVbiosDcbOutput& output, int head, int or_index, uint8_t link) {
  if (script == 0) return ES::Ok;   // a null pointer: run nothing
  if (!interpreter_.has_value()) [[unlikely]] return ES::NotFound;
  vb::NvVbiosScriptTarget target;
  target.output = &output;
  target.head = head;
  target.or_index = or_index;
  target.link = link;
  last_ = interpreter_.value().value.run(script, target);
  ++scripts_run_;
  if (last_.ok()) return ES::Ok;
  if (bar0_.read32(kBoot0) == kAllOnes) [[unlikely]] return ES::DeviceLost;
  return last_.status == vb::NvVbiosScriptStatus::Unsupported ? ES::Unsupported : ES::BadArgument;
}

ES NvTuringDisplayBios::run_ied_script(const ev::NvEvoIedRequest& request) {
  const vb::NvVbiosDcbOutput* output = vbios_output(request.dcb_index);
  if (output == nullptr || request.head >= kNvTuringDisplayHeads) [[unlikely]] return ES::BadArgument;
  if (!has_ied_) [[unlikely]] return ES::NotFound;
  vb::NvVbiosIedOutput entry;
  const T found = vb::find_ied_output(rom_, ied_, request.hasht, request.hashm, vb::NvVbiosKeyMatch::ModeSet, &entry);
  if (found != T::Ok) [[unlikely]] return table_status(found);
  uint16_t script = 0;
  switch (request.script) {
    case ev::NvEvoIedScript::Init: script = entry.script[0]; break;
    case ev::NvEvoIedScript::OffInt1: script = entry.script[1]; break;
    case ev::NvEvoIedScript::OffInt2: script = entry.script[2]; break;
    case ev::NvEvoIedScript::OnInt2:
    case ev::NvEvoIedScript::OnInt3: {
      vb::NvVbiosIedConfig config;
      const T matched = vb::find_ied_config(rom_, ied_, entry, request.protocol, request.flags, &config);
      if (matched != T::Ok) [[unlikely]] return table_status(matched);
      const uint16_t list = config.clock_list[request.script == ev::NvEvoIedScript::OnInt2 ? 0 : 1];
      const T picked = vb::ied_clock_script(rom_, list, request.clock_khz, &script);
      if (picked == T::Absent) return ES::Ok;   // a null list or no entry below the clock: nothing to run
      if (picked != T::Ok) [[unlikely]] return ES::BadArgument;
      break;
    }
  }
  return run(script, *output, request.head, request.or_index, request.link);
}

// --- VPLLs -----------------------------------------------------------------------------------------------------------------------------

ES NvTuringDisplayBios::set_vpll(uint32_t head, uint32_t khz) {
  if (head >= kNvTuringDisplayHeads || khz == 0) [[unlikely]] return ES::BadArgument;
  if (!loaded_) [[unlikely]] return ES::NotFound;
  if (bar0_.read32(kBoot0) == kAllOnes) [[unlikely]] return ES::DeviceLost;
  // VideoBios's pll_set picks the TU102 or GA100 programming by the chipset.
  switch (vb::set_pll(rom_, pll_limits_pointer(), pll_, bar0_, true, vb::kPllVpll0 + head, khz)) {
    case vb::NvVbiosPllStatus::Ok: return ES::Ok;
    case vb::NvVbiosPllStatus::NoSolution: return ES::BadArgument;
    case vb::NvVbiosPllStatus::NoLimits: return ES::NotFound;
    case vb::NvVbiosPllStatus::Unsupported: return ES::Unsupported;
    case vb::NvVbiosPllStatus::TableError: return ES::BadArgument;
  }
  return ES::BadArgument;
}

bool NvTuringDisplayBios::find_vpll_limits(uint32_t head, vb::NvVbiosPllLimits& out) const {
  const uint32_t key = vb::kPllVpll0 + head;
  const T s = vb::find_pll_limits(rom_, pll_limits_pointer(), pll_, true, key, &out);
  // As set_pll: the fall-back limits only for a board without a table (version 0); a table without the VPLL's entry gives none.
  if (s == T::Absent && out.version == 0) return vb::fallback_pll_limits(pll_, true, key, &out);
  return s == T::Ok;
}

bool NvTuringDisplayBios::vpll_limits(uint32_t head, ev::NvEvoPllLimits& out) const {
  if (head >= kNvTuringDisplayHeads || !loaded_) [[unlikely]] return false;
  vb::NvVbiosPllLimits l;
  if (!find_vpll_limits(head, l)) [[unlikely]] return false;
  out = ev::NvEvoPllLimits{};
  out.vco1_min_khz = l.vco1_min;
  out.vco1_max_khz = l.vco1_max;
  out.vco2_min_khz = l.vco2_min;
  out.vco2_max_khz = l.vco2_max;
  out.vco1_input_min_khz = l.vco1_in_min;
  out.vco1_input_max_khz = l.vco1_in_max;
  out.vco2_input_min_khz = l.vco2_in_min;
  out.vco2_input_max_khz = l.vco2_in_max;
  out.n1_min = l.n1_min;
  out.n1_max = l.n1_max;
  out.m1_min = l.m1_min;
  out.m1_max = l.m1_max;
  out.n2_min = l.n2_min;
  out.n2_max = l.n2_max;
  out.m2_min = l.m2_min;
  out.m2_max = l.m2_max;
  out.log2p_min = l.p_min;
  out.log2p_max = l.p_max_usable != 0 ? l.p_max_usable : l.p_max;
  out.refclk_khz = l.ref_khz;
  return true;
}

// --- LVDS ------------------------------------------------------------------------------------------------------------------------------

bool NvTuringDisplayBios::lvds_panel(ev::NvEvoPanelInfo& out) const {
  if (!loaded_ || !has_lvds_) return false;
  const uint32_t strap = bar0_.read32(kNvTuringFlatPanelStrap);
  if (strap == kAllOnes) [[unlikely]] return false;
  vb::NvVbiosLvdsPanel panel;
  if (vb::read_lvds_panel_strapped(rom_, lvds_, nullptr, static_cast<uint8_t>(strap & 0xfu), &panel) != T::Ok) [[unlikely]] return false;
  out = ev::NvEvoPanelInfo{};
  out.dual_link = panel.dual_link;
  out.bpc8 = panel.bpp24;
  out.dual_link_clock_khz = lvds_.dual_link_khz;
  return true;
}

// --- DisplayPort -----------------------------------------------------------------------------------------------------------------------

ES NvTuringDisplayBios::find_dp(const ev::NvEvoDpOutputKey& key, vb::NvVbiosDpOutput& out) const {
  if (vbios_output(key.dcb_index) == nullptr) [[unlikely]] return ES::BadArgument;
  if (!has_dp_) [[unlikely]] return ES::NotFound;
  return table_status(vb::find_dp_output(rom_, dp_, key.hasht, key.hashm, vb::NvVbiosKeyMatch::ModeSet, &out));
}

ES NvTuringDisplayBios::dp_info(const ev::NvEvoDpOutputKey& key, ev::NvEvoDpInfo& out) const {
  vb::NvVbiosDpOutput o;
  const ES s = find_dp(key, o);
  if (s != ES::Ok) [[unlikely]] return s;
  out = ev::NvEvoDpInfo{};
  out.version = dp_.version;
  out.flags = o.flags;
  out.mst = dp_.mst_supported();
  return ES::Ok;
}

ES NvTuringDisplayBios::run_dp_script(const ev::NvEvoDpOutputKey& key, ev::NvEvoDpScript script) {
  const uint32_t which = static_cast<uint32_t>(script);
  if (which >= kDpScripts) [[unlikely]] return ES::BadArgument;
  vb::NvVbiosDpOutput o;
  const ES s = find_dp(key, o);
  if (s != ES::Ok) [[unlikely]] return s;
  // From GA100 script 0 is a list, not a script (step 2): running its bytes as a script would run table data.
  if (script == ev::NvEvoDpScript::BeforeTraining && chip_.chipset >= kGa100Chipset) return ES::Ok;
  return run(o.script[which], *vbios_output(key.dcb_index), -1, key.or_index, key.link);
}

bool NvTuringDisplayBios::dp_list_entry(const ev::NvEvoDpOutputKey& key, ev::NvEvoDpList list, uint32_t index,
                                        ev::NvEvoDpListEntry& out) const {
  if (index >= kNvTuringDpLinkRates) return false;
  const bool script0 = list == ev::NvEvoDpList::Script0Rates;
  if (script0 && chip_.chipset < kGa100Chipset) return false;   // on Turing script 0 is a script
  vb::NvVbiosDpOutput o;
  if (find_dp(key, o) != ES::Ok) [[unlikely]] return false;
  const uint16_t start = script0 ? o.script[0] : o.link_list;
  if (start == 0) return false;
  // Script 0 as a list is always the 0x30 form; the link-compare list from version 0x30 on.
  const bool short_form = script0 || dp_.version >= 0x30;
  const uint64_t at = uint64_t{start} + uint64_t{index} * (short_form ? 3u : 4u);
  out = ev::NvEvoDpListEntry{};
  if (short_form) {
    uint8_t bw = 0;
    if (!rom_.rd8(at, &bw) || !rom_.rd16(at + 1, &out.script)) [[unlikely]] return false;
    out.value = bw;
    return true;
  }
  uint16_t rate = 0;
  if (!rom_.rd16(at, &rate) || !rom_.rd16(at + 2, &out.script)) [[unlikely]] return false;
  out.value = rate;
  return true;
}

ES NvTuringDisplayBios::run_script_at(const ev::NvEvoDpOutputKey& key, uint16_t script) {
  const vb::NvVbiosDcbOutput* output = vbios_output(key.dcb_index);
  if (output == nullptr) [[unlikely]] return ES::BadArgument;
  return run(script, *output, -1, key.or_index, key.link);
}

bool NvTuringDisplayBios::dp_drive_level(const ev::NvEvoDpOutputKey& key, uint8_t post_cursor2, uint8_t swing, uint8_t pre_emphasis,
                                         ev::NvEvoDpDriveLevel& out) const {
  vb::NvVbiosDpOutput o;
  if (find_dp(key, o) != ES::Ok) [[unlikely]] return false;
  const vb::NvVbiosDpLaneRequest request = vb::dp_clamp_request(swing, pre_emphasis, post_cursor2);
  vb::NvVbiosDpLevel level;
  if (vb::dp_drive_level(rom_, dp_, o, request, &level) != T::Ok) [[unlikely]] return false;
  out = ev::NvEvoDpDriveLevel{};
  out.drive_current = level.drive_current;
  out.pre_emphasis = level.pre_emphasis;
  out.post_cursor = level.post_cursor;
  out.tx_pu = level.tx_power_up;
  return true;
}

}  // namespace hardware::nv_turing
