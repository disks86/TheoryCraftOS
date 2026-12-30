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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellDisplayBios.hpp"

namespace hardware::nv_maxwell {

namespace vb = nv_vbios;
namespace ev = nv_evo;

namespace {

using ES = ev::NvEvoStatus;
using T = vb::NvVbiosTableStatus;
constexpr uint32_t kBoot0 = 0x000000;
constexpr uint32_t kDpScripts = 5;   // VideoBios.md "DisplayPort table": scripts 0 - 4 per output entry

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

NvMaxwellDisplayBios::NvMaxwellDisplayBios(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                           const NvMaxwellVbios& vbios)
    : chip_(chip), bar0_(bar0), vbios_(vbios) {
  if (!vbios.loaded()) [[unlikely]] return;
  const vb::NvVbiosRom& rom = vbios.rom();
  const vb::NvVbiosTokenInfo& tokens = vbios.tokens();
  if (const vb::NvVbiosDcb* dcb = vbios.dcb()) {
    for (uint32_t i = 0; i < dcb->output_count() && count_ < vb::NvVbiosDcb::kMaxOutputs; ++i) {
      const vb::NvVbiosDcbOutput* o = dcb->output(i);
      if (o == nullptr || o->type == vb::kDcbOutputUnused) continue;   // an entry disabled in place is not an output
      map_[count_++] = static_cast<uint8_t>(i);
    }
  }
  has_ied_ = tokens.display_table.present && vb::parse_ied_table(rom, tokens.display_table.value, &ied_) == T::Ok;
  has_dp_ = tokens.dp_table.present && vb::parse_dp_table(rom, tokens.dp_table.value, &dp_) == T::Ok;
  // Version 0x0a needs a BMP structure, which no BIT image of this family carries.
  has_lvds_ = tokens.lvds_table.present && vb::parse_lvds_table(rom, tokens.lvds_table.value, nullptr, &lvds_) == T::Ok &&
              (lvds_.version == 0x30 || lvds_.version == 0x40);
  if (tokens.dac_load_table_i.present) {
    const uint16_t a = tokens.dac_load_table_a.present ? tokens.dac_load_table_a.value : 0;
    if (vb::read_dac_load(rom, tokens.dac_load_table_i.value, a, vbios.version().major, &dac_) != T::Ok) [[unlikely]] dac_ = vb::NvVbiosDacLoad{};
  }
  scripts_.emplace(chip_, bar0, time, vbios, has_dp_ ? &dp_ : nullptr);
}

const vb::NvVbiosDcbOutput* NvMaxwellDisplayBios::vbios_output(uint32_t index) const {
  const vb::NvVbiosDcb* dcb = vbios_.dcb();
  if (index >= count_ || dcb == nullptr) [[unlikely]] return nullptr;
  return dcb->output(map_[index]);
}

Optional<uint32_t> NvMaxwellDisplayBios::hotplug_index(uint8_t connector) const {
  const vb::NvVbiosConnectorTable* connectors = vbios_.connectors();
  if (connectors == nullptr) return {};
  vb::NvVbiosConnector c;
  if (vb::read_connector(vbios_.rom(), *connectors, connector, &c) != T::Ok || c.skip()) return {};
  const uint32_t pins = c.hotplug & 0x7fu;
  if (pins == 0) return {};
  return static_cast<uint32_t>(__builtin_ctz(pins));
}

// --- GPIO and CCB ------------------------------------------------------------------------------------------------------------------------

uint32_t NvMaxwellDisplayBios::gpio_count() const {
  const vb::NvVbiosGpioTable* t = vbios_.loaded() ? vbios_.gpio_table() : nullptr;
  return t != nullptr ? t->entry_count : 0;
}

bool NvMaxwellDisplayBios::gpio_entry(uint32_t index, ev::NvEvoGpioEntry& out) const {
  const vb::NvVbiosGpioTable* t = vbios_.loaded() ? vbios_.gpio_table() : nullptr;
  if (t == nullptr || index >= t->entry_count) [[unlikely]] return false;
  vb::NvVbiosGpioEntry e;
  if (vb::read_gpio_entry(vbios_.rom(), *t, static_cast<uint8_t>(index), &e) != T::Ok) [[unlikely]] return false;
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

bool NvMaxwellDisplayBios::ccb_entry(uint32_t index, ev::NvEvoCcbEntry& out) const {
  const vb::NvVbiosCcbTable* t = vbios_.loaded() ? vbios_.ccb() : nullptr;
  if (t == nullptr || index > 0xff) [[unlikely]] return false;
  vb::NvVbiosCcbEntry e;
  if (vb::read_ccb_entry(vbios_.rom(), *t, nullptr, static_cast<uint8_t>(index), &e) != T::Ok) return false;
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
      // Version 0x41: both ports, 0x1f for none; an entry with both shares one pad.
      out.i2c_port = e.port;
      out.aux_port = e.aux_port;
      out.shared = e.port != ev::NvEvoCcbEntry::kNone && e.aux_port != ev::NvEvoCcbEntry::kNone;
      return true;
  }
  return false;
}

uint8_t NvMaxwellDisplayBios::ccb_primary() const {
  const vb::NvVbiosCcbTable* t = vbios_.loaded() ? vbios_.ccb() : nullptr;
  return t != nullptr ? t->primary : 2;
}

uint8_t NvMaxwellDisplayBios::ccb_secondary() const {
  const vb::NvVbiosCcbTable* t = vbios_.loaded() ? vbios_.ccb() : nullptr;
  return t != nullptr ? t->secondary : 2;
}

// --- DCB -------------------------------------------------------------------------------------------------------------------------------

bool NvMaxwellDisplayBios::dcb_output(uint32_t index, ev::NvEvoDcbOutput& out) const {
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
  if (o->type == vb::kDcbOutputDp) {
    const vb::NvVbiosConnectorTable* connectors = vbios_.connectors();
    vb::NvVbiosConnector c;
    out.edp = connectors != nullptr && vb::read_connector(vbios_.rom(), *connectors, o->connector, &c) == T::Ok && c.type == vb::kConnectorEdp;
  }
  return true;
}

// --- Scripts ---------------------------------------------------------------------------------------------------------------------------

ES NvMaxwellDisplayBios::run(uint16_t script, const vb::NvVbiosDcbOutput& output, int head, int or_index, uint8_t link) {
  if (script == 0) return ES::Ok;   // a null pointer: run nothing
  if (!scripts_.has_value()) [[unlikely]] return ES::NotFound;
  vb::NvVbiosScriptTarget target;
  target.output = &output;
  target.head = head;
  target.or_index = or_index;
  target.link = link;
  last_ = scripts_.value().interpreter().run(script, target);
  ++scripts_run_;
  if (last_.ok()) return ES::Ok;
  if (bar0_.read32(kBoot0) == 0xffffffffu) [[unlikely]] return ES::DeviceLost;
  return last_.status == vb::NvVbiosScriptStatus::Unsupported ? ES::Unsupported : ES::BadArgument;
}

ES NvMaxwellDisplayBios::run_ied_script(const ev::NvEvoIedRequest& request) {
  const vb::NvVbiosDcbOutput* output = vbios_output(request.dcb_index);
  if (output == nullptr || request.head >= kNvMaxwellDisplayHeads) [[unlikely]] return ES::BadArgument;
  if (!has_ied_) [[unlikely]] return ES::NotFound;
  const vb::NvVbiosRom& rom = vbios_.rom();
  vb::NvVbiosIedOutput entry;
  const T found = vb::find_ied_output(rom, ied_, request.hasht, request.hashm, vb::NvVbiosKeyMatch::ModeSet, &entry);
  if (found != T::Ok) [[unlikely]] return table_status(found);
  uint16_t script = 0;
  switch (request.script) {
    case ev::NvEvoIedScript::Init: script = entry.script[0]; break;
    case ev::NvEvoIedScript::OffInt1: script = entry.script[1]; break;
    case ev::NvEvoIedScript::OffInt2: script = entry.script[2]; break;
    case ev::NvEvoIedScript::OnInt2:
    case ev::NvEvoIedScript::OnInt3: {
      vb::NvVbiosIedConfig config;
      const T matched = vb::find_ied_config(rom, ied_, entry, request.protocol, request.flags, &config);
      if (matched != T::Ok) [[unlikely]] return table_status(matched);
      const uint16_t list = config.clock_list[request.script == ev::NvEvoIedScript::OnInt2 ? 0 : 1];
      const T picked = vb::ied_clock_script(rom, list, request.clock_khz, &script);
      if (picked == T::Absent) return ES::Ok;   // a null list or no entry below the clock: nothing to run
      if (picked != T::Ok) [[unlikely]] return ES::BadArgument;
      break;
    }
  }
  return run(script, *output, request.head, request.or_index, request.link);
}

// --- VPLLs -----------------------------------------------------------------------------------------------------------------------------

ES NvMaxwellDisplayBios::set_vpll(uint32_t head, uint32_t khz) {
  if (head >= kNvMaxwellDisplayHeads || khz == 0) [[unlikely]] return ES::BadArgument;
  if (!vbios_.loaded()) [[unlikely]] return ES::NotFound;
  if (bar0_.read32(kBoot0) == 0xffffffffu) [[unlikely]] return ES::DeviceLost;
  switch (vb::set_pll(vbios_.rom(), vbios_.pll_limits_pointer(), vbios_.pll_context(), bar0_, true, vb::kPllVpll0 + head, khz)) {
    case vb::NvVbiosPllStatus::Ok: return ES::Ok;
    case vb::NvVbiosPllStatus::NoSolution: return ES::BadArgument;
    case vb::NvVbiosPllStatus::NoLimits: return ES::NotFound;
    case vb::NvVbiosPllStatus::Unsupported: return ES::Unsupported;
    case vb::NvVbiosPllStatus::TableError: return ES::BadArgument;
  }
  return ES::BadArgument;
}

bool NvMaxwellDisplayBios::vpll_limits(uint32_t head, ev::NvEvoPllLimits& out) const {
  if (head >= kNvMaxwellDisplayHeads || !vbios_.loaded()) [[unlikely]] return false;
  vb::NvVbiosPllLimits l;
  const uint32_t key = vb::kPllVpll0 + head;
  const T s = vb::find_pll_limits(vbios_.rom(), vbios_.pll_limits_pointer(), vbios_.pll_context(), true, key, &l);
  // As set_pll: the fall-back limits only for a board without a table (version 0); a table without the VPLL's entry gives none.
  if (s == T::Absent && l.version == 0) {
    if (!vb::fallback_pll_limits(vbios_.pll_context(), true, key, &l)) [[unlikely]] return false;
  } else if (s != T::Ok) [[unlikely]] {
    return false;
  }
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

bool NvMaxwellDisplayBios::lvds_panel(ev::NvEvoPanelInfo& out) const {
  if (!has_lvds_) return false;
  const uint32_t strap = bar0_.read32(kNvMaxwellFlatPanelStrap);
  if (strap == 0xffffffffu) [[unlikely]] return false;
  vb::NvVbiosLvdsPanel panel;
  if (vb::read_lvds_panel_strapped(vbios_.rom(), lvds_, nullptr, static_cast<uint8_t>(strap & 0xfu), &panel) != T::Ok) [[unlikely]] {
    return false;
  }
  out = ev::NvEvoPanelInfo{};
  out.dual_link = panel.dual_link;
  out.bpc8 = panel.bpp24;
  out.dual_link_clock_khz = lvds_.dual_link_khz;
  return true;
}

// --- DisplayPort -----------------------------------------------------------------------------------------------------------------------

ES NvMaxwellDisplayBios::find_dp(const ev::NvEvoDpOutputKey& key, vb::NvVbiosDpOutput& out) const {
  if (vbios_output(key.dcb_index) == nullptr) [[unlikely]] return ES::BadArgument;
  if (!has_dp_) [[unlikely]] return ES::NotFound;
  return table_status(vb::find_dp_output(vbios_.rom(), dp_, key.hasht, key.hashm, vb::NvVbiosKeyMatch::ModeSet, &out));
}

ES NvMaxwellDisplayBios::dp_info(const ev::NvEvoDpOutputKey& key, ev::NvEvoDpInfo& out) const {
  vb::NvVbiosDpOutput o;
  const ES s = find_dp(key, o);
  if (s != ES::Ok) [[unlikely]] return s;
  out = ev::NvEvoDpInfo{};
  out.version = dp_.version;
  out.flags = o.flags;
  out.mst = dp_.mst_supported();
  return ES::Ok;
}

ES NvMaxwellDisplayBios::run_dp_script(const ev::NvEvoDpOutputKey& key, ev::NvEvoDpScript script) {
  const uint32_t which = static_cast<uint32_t>(script);
  if (which >= kDpScripts) [[unlikely]] return ES::BadArgument;
  vb::NvVbiosDpOutput o;
  const ES s = find_dp(key, o);
  if (s != ES::Ok) [[unlikely]] return s;
  return run(o.script[which], *vbios_output(key.dcb_index), -1, key.or_index, key.link);
}

bool NvMaxwellDisplayBios::dp_list_entry(const ev::NvEvoDpOutputKey& key, ev::NvEvoDpList list, uint32_t index,
                                         ev::NvEvoDpListEntry& out) const {
  // Script 0 is a rate list only from GA100 (VideoBios.md "Order of the DP scripts" step 2): never on this family.
  if (list == ev::NvEvoDpList::Script0Rates || index >= kNvMaxwellDpLinkRates) return false;
  vb::NvVbiosDpOutput o;
  if (find_dp(key, o) != ES::Ok) [[unlikely]] return false;
  if (o.link_list == 0) return false;
  const bool short_form = dp_.version >= 0x30;   // {u8 bw, u16 script}; before 0x30 {u16 rate, u16 script}
  const uint64_t at = uint64_t{o.link_list} + uint64_t{index} * (short_form ? 3u : 4u);
  const vb::NvVbiosRom& rom = vbios_.rom();
  out = ev::NvEvoDpListEntry{};
  if (short_form) {
    uint8_t bw = 0;
    if (!rom.rd8(at, &bw) || !rom.rd16(at + 1, &out.script)) [[unlikely]] return false;
    out.value = bw;
    return true;
  }
  uint16_t rate = 0;
  if (!rom.rd16(at, &rate) || !rom.rd16(at + 2, &out.script)) [[unlikely]] return false;
  out.value = rate;
  return true;
}

ES NvMaxwellDisplayBios::run_script_at(const ev::NvEvoDpOutputKey& key, uint16_t script) {
  const vb::NvVbiosDcbOutput* output = vbios_output(key.dcb_index);
  if (output == nullptr) [[unlikely]] return ES::BadArgument;
  return run(script, *output, -1, key.or_index, key.link);
}

bool NvMaxwellDisplayBios::dp_drive_level(const ev::NvEvoDpOutputKey& key, uint8_t post_cursor2, uint8_t swing, uint8_t pre_emphasis,
                                          ev::NvEvoDpDriveLevel& out) const {
  vb::NvVbiosDpOutput o;
  if (find_dp(key, o) != ES::Ok) [[unlikely]] return false;
  const vb::NvVbiosDpLaneRequest request = vb::dp_clamp_request(swing, pre_emphasis, post_cursor2);
  vb::NvVbiosDpLevel level;
  if (vb::dp_drive_level(vbios_.rom(), dp_, o, request, &level) != T::Ok) [[unlikely]] return false;
  out = ev::NvEvoDpDriveLevel{};
  out.drive_current = level.drive_current;
  out.pre_emphasis = level.pre_emphasis;
  out.post_cursor = level.post_cursor;
  out.tx_pu = level.tx_power_up;
  return true;
}

}  // namespace hardware::nv_maxwell
