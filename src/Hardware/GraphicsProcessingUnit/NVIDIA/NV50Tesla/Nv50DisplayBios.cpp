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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50DisplayBios.hpp"

namespace hardware::nv_nv50 {

namespace vb = nv_vbios;
namespace ev = nv_evo;

namespace {

using ES = ev::NvEvoStatus;
using T = vb::NvVbiosTableStatus;

// A table lookup's status in the DisplayEvo unit's terms: missing is NotFound, anything the image gets wrong is BadArgument.
ES table_status(T status) { return status == T::Ok ? ES::Ok : status == T::Absent ? ES::NotFound : ES::BadArgument; }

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

vb::NvVbiosScriptEnvironment Nv50DisplayBios::environment(driver::ITimeSource& time) {
  vb::NvVbiosScriptEnvironment env;
  env.rom = &vbios_.rom();
  env.bar0 = &bar0_;
  env.time = &time;
  env.vga = &vga_;
  env.chipset = chip_.chipset;
  env.bios_major = vbios_.version().major;
  env.init = vbios_.init();
  env.bmp = vbios_.bmp();
  env.ccb = vbios_.ccb();
  env.connectors = vbios_.connectors();
  env.gpio_table = vbios_.gpio_table();
  env.gpio = &gpio_;
  env.pll = &vbios_.pll_context();
  env.pll_limits_pointer = vbios_.pll_limits_pointer();
  env.memory = vbios_.memory();
  env.host = vbios_.ccb() != nullptr ? &host_ : nullptr;
  env.dp_table = has_dp_ ? &dp_ : nullptr;
  return env;
}

Nv50DisplayBios::Nv50DisplayBios(const Nv50Chip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time, const Nv50Vbios& vbios)
    : chip_(chip),
      bar0_(bar0),
      vbios_(vbios),
      vga_(bar0, chip.chipset),
      gpio_(bar0, vb::gpio_generation(chip.chipset)),
      host_(vbios.rom(), vbios.ccb() != nullptr ? *vbios.ccb() : empty_ccb_, vbios.bmp(), bar0, time, vb::gpio_generation(chip.chipset)) {
  if (!vbios.loaded()) [[unlikely]] return;
  const vb::NvVbiosRom& rom = vbios.rom();
  const vb::NvVbiosTokenInfo& tokens = vbios.tokens();
  if (const vb::NvVbiosDcb* dcb = vbios.dcb()) {
    for (uint32_t i = 0; i < dcb->output_count() && count_ < vb::NvVbiosDcb::kMaxOutputs; ++i) {
      const vb::NvVbiosDcbOutput* o = dcb->output(i);
      if (o == nullptr || o->type == vb::kDcbOutputUnused) continue;   // disabled in place: not an output
      map_[count_++] = static_cast<uint8_t>(i);
    }
  }
  has_ied_ = tokens.display_table.present && vb::parse_ied_table(rom, tokens.display_table.value, &ied_) == T::Ok;
  has_dp_ = tokens.dp_table.present && vb::parse_dp_table(rom, tokens.dp_table.value, &dp_) == T::Ok;
  has_lvds_ = tokens.lvds_table.present && vb::parse_lvds_table(rom, tokens.lvds_table.value, vbios.bmp(), &lvds_) == T::Ok;
  if (tokens.dac_load_table_i.present &&
      vb::read_dac_load(rom, tokens.dac_load_table_i.value, tokens.dac_load_table_a.present ? tokens.dac_load_table_a.value : 0,
                        vbios.version().major, &dac_) != T::Ok) [[unlikely]] {
    dac_ = vb::NvVbiosDacLoad{};
  }
  interpreter_.emplace(environment(time));
}

const vb::NvVbiosDcbOutput* Nv50DisplayBios::vbios_output(uint32_t index) const {
  const vb::NvVbiosDcb* dcb = vbios_.dcb();
  if (index >= count_ || dcb == nullptr) [[unlikely]] return nullptr;
  return dcb->output(map_[index]);
}

Optional<uint32_t> Nv50DisplayBios::hotplug_index(uint8_t connector) const {
  const vb::NvVbiosConnectorTable* connectors = vbios_.loaded() ? vbios_.connectors() : nullptr;
  if (connectors == nullptr) return {};
  vb::NvVbiosConnector c;
  if (vb::read_connector(vbios_.rom(), *connectors, connector, &c) != T::Ok || c.skip()) return {};
  const uint32_t pins = c.hotplug & 0x7fu;
  if (pins == 0) return {};
  return static_cast<uint32_t>(__builtin_ctz(pins));
}

// --- GPIO and CCB ----------------------------------------------------------------------------------------------------------------------

uint32_t Nv50DisplayBios::gpio_count() const {
  const vb::NvVbiosGpioTable* t = vbios_.loaded() ? vbios_.gpio_table() : nullptr;
  return t != nullptr ? t->entry_count : 0;
}

bool Nv50DisplayBios::gpio_entry(uint32_t index, ev::NvEvoGpioEntry& out) const {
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

bool Nv50DisplayBios::ccb_entry(uint32_t index, ev::NvEvoCcbEntry& out) const {
  const vb::NvVbiosCcbTable* t = vbios_.loaded() ? vbios_.ccb() : nullptr;
  if (t == nullptr || index > 0xff) [[unlikely]] return false;
  vb::NvVbiosCcbEntry e;
  if (vb::read_ccb_entry(vbios_.rom(), *t, vbios_.bmp(), static_cast<uint8_t>(index), &e) != T::Ok) return false;
  out = ev::NvEvoCcbEntry{};
  out.type = ccb_type(e.type);
  out.shared = e.shared;
  switch (e.type) {
    case vb::NvVbiosCcbType::Unused: return false;
    case vb::NvVbiosCcbType::Nv04BitBang:
      out.drive = e.drive;
      out.sense = e.sense;
      break;
    case vb::NvVbiosCcbType::Nv4eBitBang: out.drive = e.nv4e_offset; break;
    case vb::NvVbiosCcbType::NvioBitBang:
      out.i2c_port = e.port;
      out.aux_port = e.shared ? e.shared_port : ev::NvEvoCcbEntry::kNone;
      break;
    case vb::NvVbiosCcbType::NvioAux:
      out.aux_port = e.port;
      out.i2c_port = e.shared ? e.shared_port : ev::NvEvoCcbEntry::kNone;
      break;
    case vb::NvVbiosCcbType::Pmgr:
      out.i2c_port = e.port;
      out.aux_port = e.aux_port;
      out.shared = e.port != ev::NvEvoCcbEntry::kNone && e.aux_port != ev::NvEvoCcbEntry::kNone;
      break;
  }
  return true;
}

uint8_t Nv50DisplayBios::ccb_primary() const {
  const vb::NvVbiosCcbTable* t = vbios_.loaded() ? vbios_.ccb() : nullptr;
  return t != nullptr ? t->primary : 2;
}

uint8_t Nv50DisplayBios::ccb_secondary() const {
  const vb::NvVbiosCcbTable* t = vbios_.loaded() ? vbios_.ccb() : nullptr;
  return t != nullptr ? t->secondary : 2;
}

// --- DCB -------------------------------------------------------------------------------------------------------------------------------

bool Nv50DisplayBios::dcb_output(uint32_t index, ev::NvEvoDcbOutput& out) const {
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
    out.edp = connectors != nullptr && vb::read_connector(vbios_.rom(), *connectors, o->connector, &c) == T::Ok &&
              c.type == vb::kConnectorEdp;
  }
  return true;
}

// --- Scripts ---------------------------------------------------------------------------------------------------------------------------

ES Nv50DisplayBios::run(uint16_t script, const vb::NvVbiosDcbOutput& output, int head, int or_index, uint8_t link) {
  if (script == 0) return ES::Ok;   // a null pointer: "run nothing"
  if (!interpreter_.has_value()) [[unlikely]] return ES::NotFound;
  vb::NvVbiosScriptTarget target;
  target.output = &output;
  target.head = head;
  target.or_index = or_index;
  target.link = link;
  last_ = interpreter_.value().engine.run(script, target);
  ++scripts_run_;
  if (last_.ok()) return ES::Ok;
  if (bar0_.read32(kBoot0) == 0xffffffffu) [[unlikely]] return ES::DeviceLost;
  return last_.status == vb::NvVbiosScriptStatus::Unsupported ? ES::Unsupported : ES::BadArgument;
}

ES Nv50DisplayBios::run_ied_script(const ev::NvEvoIedRequest& request) {
  const vb::NvVbiosDcbOutput* output = vbios_output(request.dcb_index);
  if (output == nullptr || request.head >= kNv50DisplayHeads) [[unlikely]] return ES::BadArgument;
  if (!has_ied_) [[unlikely]] return ES::NotFound;
  const vb::NvVbiosRom& rom = vbios_.rom();
  vb::NvVbiosIedOutput entry;
  if (const T s = vb::find_ied_output(rom, ied_, request.hasht, request.hashm, vb::NvVbiosKeyMatch::ModeSet, &entry); s != T::Ok) [[unlikely]] {
    return table_status(s);
  }
  uint16_t script = 0;
  switch (request.script) {
    case ev::NvEvoIedScript::Init: script = entry.script[0]; break;
    case ev::NvEvoIedScript::OffInt1: script = entry.script[1]; break;
    case ev::NvEvoIedScript::OffInt2: script = entry.script[2]; break;
    case ev::NvEvoIedScript::OnInt2:
    case ev::NvEvoIedScript::OnInt3: {
      vb::NvVbiosIedConfig config;
      if (const T s = vb::find_ied_config(rom, ied_, entry, request.protocol, request.flags, &config); s != T::Ok) [[unlikely]] {
        return table_status(s);
      }
      const uint16_t list = config.clock_list[request.script == ev::NvEvoIedScript::OnInt2 ? 0 : 1];
      const T s = vb::ied_clock_script(rom, list, request.clock_khz, &script);
      if (s == T::Absent) return ES::Ok;   // a null list, a null script or no entry below the clock: nothing to run
      if (s != T::Ok) [[unlikely]] return ES::BadArgument;
      break;
    }
  }
  return run(script, *output, static_cast<int>(request.head), request.or_index, request.link);
}

// --- VPLLs -----------------------------------------------------------------------------------------------------------------------------

ES Nv50DisplayBios::set_vpll(uint32_t head, uint32_t khz) {
  if (head >= kNv50DisplayHeads || khz == 0) [[unlikely]] return ES::BadArgument;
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

bool Nv50DisplayBios::vpll_limits(uint32_t head, ev::NvEvoPllLimits& out) const {
  if (head >= kNv50DisplayHeads || !vbios_.loaded()) [[unlikely]] return false;
  vb::NvVbiosPllLimits l;
  const uint32_t key = vb::kPllVpll0 + head;
  const T s = vb::find_pll_limits(vbios_.rom(), vbios_.pll_limits_pointer(), vbios_.pll_context(), true, key, &l);
  // As set_pll(): the fall-back limits only for a board without a table; a table without the VPLL's entry gives none.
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

bool Nv50DisplayBios::lvds_panel(ev::NvEvoPanelInfo& out) const {
  if (!has_lvds_) return false;
  const uint32_t strap = bar0_.read32(kNv50FlatPanelStrap);
  if (strap == 0xffffffffu) [[unlikely]] return false;
  vb::NvVbiosLvdsPanel panel;
  if (vb::read_lvds_panel_strapped(vbios_.rom(), lvds_, vbios_.bmp(), static_cast<uint8_t>((strap >> 24) & 0xf), &panel) != T::Ok) [[unlikely]] {
    return false;
  }
  out = ev::NvEvoPanelInfo{};
  out.dual_link = panel.dual_link;
  out.bpc8 = panel.bpp24;
  out.dual_link_clock_khz = lvds_.dual_link_khz;
  return true;
}

// --- DisplayPort -----------------------------------------------------------------------------------------------------------------------

ES Nv50DisplayBios::find_dp(const ev::NvEvoDpOutputKey& key, vb::NvVbiosDpOutput& out) const {
  if (vbios_output(key.dcb_index) == nullptr) [[unlikely]] return ES::BadArgument;
  if (!has_dp_) [[unlikely]] return ES::NotFound;
  return table_status(vb::find_dp_output(vbios_.rom(), dp_, key.hasht, key.hashm, vb::NvVbiosKeyMatch::ModeSet, &out));
}

ES Nv50DisplayBios::dp_info(const ev::NvEvoDpOutputKey& key, ev::NvEvoDpInfo& out) const {
  vb::NvVbiosDpOutput o;
  if (const ES s = find_dp(key, o); s != ES::Ok) [[unlikely]] return s;
  out = ev::NvEvoDpInfo{};
  out.version = dp_.version;
  out.flags = o.flags;
  out.mst = dp_.mst_supported();
  return ES::Ok;
}

ES Nv50DisplayBios::run_dp_script(const ev::NvEvoDpOutputKey& key, ev::NvEvoDpScript script) {
  vb::NvVbiosDpOutput o;
  if (const ES s = find_dp(key, o); s != ES::Ok) [[unlikely]] return s;
  const uint32_t which = static_cast<uint32_t>(script);
  if (which >= 5) [[unlikely]] return ES::BadArgument;
  return run(o.script[which], *vbios_output(key.dcb_index), -1, key.or_index, key.link);
}

bool Nv50DisplayBios::dp_list_entry(const ev::NvEvoDpOutputKey& key, ev::NvEvoDpList list, uint32_t index, ev::NvEvoDpListEntry& out) const {
  // Script 0 is a rate list only from GA100 (VideoBios.md "Order of the DP scripts" step 2): never on this family.
  if (list == ev::NvEvoDpList::Script0Rates || index >= kNv50DpLinkRates) return false;
  vb::NvVbiosDpOutput o;
  if (find_dp(key, o) != ES::Ok) [[unlikely]] return false;
  const uint16_t base = o.link_list;
  if (base == 0) return false;
  const bool format30 = dp_.version >= 0x30;
  const uint64_t at = uint64_t{base} + uint64_t{index} * (format30 ? 3u : 4u);
  const vb::NvVbiosRom& rom = vbios_.rom();
  out = ev::NvEvoDpListEntry{};
  if (format30) {
    uint8_t bw = 0;
    if (!rom.rd8(at, &bw) || !rom.rd16(at + 1, &out.script)) [[unlikely]] return false;
    out.value = bw;
  } else {
    uint16_t rate = 0;
    if (!rom.rd16(at, &rate) || !rom.rd16(at + 2, &out.script)) [[unlikely]] return false;
    out.value = rate;
  }
  return true;
}

ES Nv50DisplayBios::run_script_at(const ev::NvEvoDpOutputKey& key, uint16_t script) {
  const vb::NvVbiosDcbOutput* output = vbios_output(key.dcb_index);
  if (output == nullptr) [[unlikely]] return ES::BadArgument;
  return run(script, *output, -1, key.or_index, key.link);
}

bool Nv50DisplayBios::dp_drive_level(const ev::NvEvoDpOutputKey& key, uint8_t post_cursor2, uint8_t swing, uint8_t pre_emphasis,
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

}  // namespace hardware::nv_nv50
