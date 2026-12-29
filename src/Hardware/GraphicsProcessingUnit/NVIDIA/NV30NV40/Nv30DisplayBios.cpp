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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30DisplayBios.hpp"

namespace hardware::nv_nv30 {

namespace vb = nv_vbios;
namespace ev = nv_evo;

namespace {

// A script that stopped is a device that did not do what its VBIOS expects; a table the image does not hold together is a bad argument.
Nv30Status from_panel(vb::NvVbiosPanelStatus status) {
  switch (status) {
    case vb::NvVbiosPanelStatus::Ok:
    case vb::NvVbiosPanelStatus::Skipped: return Nv30Status::Ok;
    case vb::NvVbiosPanelStatus::ScriptFailed: return Nv30Status::NoDevice;
    default: return Nv30Status::BadArgument;
  }
}

ev::NvEvoCcbType ccb_type(vb::NvVbiosCcbType type) {
  switch (type) {
    case vb::NvVbiosCcbType::Nv04BitBang: return ev::NvEvoCcbType::Nv04BitBang;
    case vb::NvVbiosCcbType::Nv4eBitBang: return ev::NvEvoCcbType::Nv4eBitBang;
    case vb::NvVbiosCcbType::NvioBitBang: return ev::NvEvoCcbType::NvioBitBang;
    case vb::NvVbiosCcbType::NvioAux: return ev::NvEvoCcbType::NvioAux;
    case vb::NvVbiosCcbType::Pmgr: return ev::NvEvoCcbType::Pmgr;
    default: return ev::NvEvoCcbType::Unused;
  }
}

}  // namespace

vb::NvVbiosScriptEnvironment Nv30DisplayBios::environment(const Nv30Vbios& vbios, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                                          const Nv30Chip& chip, vb::NvVbiosVga& vga, vb::NvVbiosGpio& gpio, Nv30ScriptHost& host) {
  vb::NvVbiosScriptEnvironment env;
  env.rom = &vbios.rom();
  env.bar0 = &bar0;
  env.time = &time;
  env.vga = &vga;
  env.chipset = chip.chipset;
  env.bios_major = vbios.version().major;
  env.init = vbios.init();
  env.bmp = vbios.bmp();
  env.ccb = vbios.ccb();
  env.connectors = vbios.connectors();
  env.gpio_table = vbios.gpio_table();
  env.gpio = &gpio;
  env.pll = &vbios.pll_context();
  env.pll_limits_pointer = vbios.pll_limits_pointer();
  env.memory = vbios.memory();
  env.host = &host;
  return env;
}

Nv30DisplayBios::Nv30DisplayBios(const Nv30Vbios& vbios, driver::IRegisterSpace& bar0, driver::ITimeSource& time, const Nv30Chip& chip,
                                 const ev::NvEvoNv04Config& display, const vb::NvVbiosPciIds& ids)
    : vbios_(vbios),
      bar0_(bar0),
      time_(time),
      chip_(chip),
      display_(display),
      ids_(ids),
      script_vga_(bar0, chip.chipset),
      script_gpio_(bar0, kNv30GpioGeneration),
      host_(vbios, bar0, time, display, nullptr),
      interpreter_(environment(vbios, bar0, time, chip, script_vga_, script_gpio_, host_)) {
  if (const vb::NvVbiosDcb* dcb = vbios.dcb()) {
    for (uint32_t i = 0; i < dcb->output_count() && output_count_ < vb::NvVbiosDcb::kMaxOutputs; ++i) {
      const vb::NvVbiosDcbOutput* o = dcb->output(i);
      if (o != nullptr && o->type != vb::kDcbOutputUnused) outputs_[output_count_++] = *o;
    }
  }
  if (!vbios.loaded()) return;
  const vb::NvVbiosTokenInfo& tokens = vbios.tokens();
  const vb::NvVbiosRom& rom = vbios.rom();
  const vb::NvVbiosBmp* bmp = vbios.bmp();
  const uint16_t i_table = tokens.dac_load_table_i.present ? tokens.dac_load_table_i.value : 0;
  const uint16_t a_table = tokens.dac_load_table_a.present ? tokens.dac_load_table_a.value : 0;
  vb::NvVbiosDacLoad load;
  if (i_table != 0 && vb::read_dac_load(rom, i_table, a_table, vbios.version().major, &load) == vb::NvVbiosTableStatus::Ok) dac_load_ = load;
  vb::NvVbiosTmdsTable tmds;
  if (tokens.tmds_table.present && tokens.tmds_table.value != 0) {
    if (vb::parse_tmds_table(rom, tokens.tmds_table.value, &tmds) == vb::NvVbiosTableStatus::Ok) tmds_.emplace(tmds);
  } else if (bmp != nullptr && vb::tmds_table_from_bmp(*bmp, &tmds) == vb::NvVbiosTableStatus::Ok) {
    tmds_.emplace(tmds);
  }
  uint32_t lvds_address = tokens.lvds_table.present ? tokens.lvds_table.value : 0;
  if (lvds_address == 0 && bmp != nullptr && bmp->info().lvds_manufacturer_table.present) lvds_address = bmp->info().lvds_manufacturer_table.value;
  vb::NvVbiosLvdsTable lvds;
  if (lvds_address != 0 && vb::parse_lvds_table(rom, lvds_address, bmp, &lvds) == vb::NvVbiosTableStatus::Ok) lvds_table_.emplace(lvds);
  uint32_t fp_address = tokens.fp_mode_table.present ? tokens.fp_mode_table.value : 0;
  if (fp_address == 0 && bmp != nullptr && bmp->info().fp_mode_table.present) fp_address = bmp->info().fp_mode_table.value;
  vb::NvVbiosFpModeTable fp;
  if (fp_address != 0 && vb::parse_fp_mode_table(rom, fp_address, &fp) == vb::NvVbiosTableStatus::Ok) {
    min_front_porch_ = fp.min_front_porch;
  } else if (bmp != nullptr) {
    min_front_porch_ = bmp->info().min_front_porch;
  }
}

// ---- INvEvoBios ----

uint32_t Nv30DisplayBios::gpio_count() const {
  const vb::NvVbiosGpioTable* table = vbios_.gpio_table();
  return table != nullptr ? table->entry_count : 0;
}

bool Nv30DisplayBios::gpio_entry(uint32_t index, ev::NvEvoGpioEntry& out) const {
  const vb::NvVbiosGpioTable* table = vbios_.gpio_table();
  if (table == nullptr || index >= table->entry_count) [[unlikely]] return false;
  vb::NvVbiosGpioEntry e;
  if (vb::read_gpio_entry(vbios_.rom(), *table, static_cast<uint8_t>(index), &e) != vb::NvVbiosTableStatus::Ok) [[unlikely]] return false;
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

bool Nv30DisplayBios::ccb_entry(uint32_t index, ev::NvEvoCcbEntry& out) const {
  const vb::NvVbiosCcbTable* table = vbios_.ccb();
  if (table == nullptr || index > 0xff) [[unlikely]] return false;
  vb::NvVbiosCcbEntry e;
  if (vb::read_ccb_entry(vbios_.rom(), *table, vbios_.bmp(), static_cast<uint8_t>(index), &e) != vb::NvVbiosTableStatus::Ok) return false;
  out = ev::NvEvoCcbEntry{};
  out.type = ccb_type(e.type);
  out.drive = e.type == vb::NvVbiosCcbType::Nv4eBitBang ? e.nv4e_offset : e.drive;
  out.sense = e.sense;
  out.i2c_port = e.port;
  out.aux_port = e.type == vb::NvVbiosCcbType::NvioBitBang ? e.shared_port : e.aux_port;
  out.shared = e.shared;
  if (e.type == vb::NvVbiosCcbType::NvioAux) {
    out.aux_port = e.port;
    out.i2c_port = e.shared ? e.shared_port : ev::NvEvoCcbEntry::kNone;
  }
  return true;
}

uint8_t Nv30DisplayBios::ccb_primary() const { return vbios_.ccb() != nullptr ? vbios_.ccb()->primary : 2; }
uint8_t Nv30DisplayBios::ccb_secondary() const { return vbios_.ccb() != nullptr ? vbios_.ccb()->secondary : 2; }

bool Nv30DisplayBios::dcb_output(uint32_t index, ev::NvEvoDcbOutput& out) const {
  if (index >= output_count_) [[unlikely]] return false;
  const vb::NvVbiosDcbOutput& o = outputs_[index];
  out = ev::NvEvoDcbOutput{};
  out.type = o.type;
  out.i2c_index = o.i2c_index;
  out.heads = o.heads;
  out.connector = o.connector;
  out.location = o.location;
  out.or_mask = o.or_mask;
  out.link = o.link;
  out.ext_encoder = o.extdev;
  out.hdmi_allowed = o.dfp_hdmi_allowed;
  out.crt_max_khz = o.crt_max_khz;
  return true;
}

ev::NvEvoStatus Nv30DisplayBios::run_ied_script(const ev::NvEvoIedRequest&) {
  // The IED ("U") table starts with NV50 (VideoBios.md); these boards run their output scripts from the TMDS and LVDS tables.
  return ev::NvEvoStatus::NotFound;
}

ev::NvEvoStatus Nv30DisplayBios::set_vpll(uint32_t head, uint32_t khz) {
  if (head > 1 || khz == 0) [[unlikely]] return ev::NvEvoStatus::BadArgument;
  const uint32_t reg = head == 0 ? 0x680508u : 0x680520u;
  return host_.program_pll(false, reg, khz) == vb::NvVbiosHostStatus::Ok ? ev::NvEvoStatus::Ok : ev::NvEvoStatus::BadArgument;
}

bool Nv30DisplayBios::vpll_limits(uint32_t head, ev::NvEvoPllLimits& out) const {
  if (head > 1) [[unlikely]] return false;
  vb::NvVbiosPllLimits l;
  if (!vbios_.pll_limits(false, head == 0 ? 0x680508u : 0x680520u, &l)) return false;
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
  out.log2p_max = l.p_max_usable;
  out.refclk_khz = l.ref_khz;
  return true;
}

bool Nv30DisplayBios::lvds_panel(ev::NvEvoPanelInfo& out) const {
  if (!lvds_table_.has_value()) return false;
  const vb::NvVbiosLvdsTable& table = lvds_table_.value();
  out = ev::NvEvoPanelInfo{};
  out.dual_link_clock_khz = table.dual_link_khz;
  // The strapped panel's record; a panel known only by its EDID has its link and depth chosen per clock (lvds_panel(pixel_khz, ...)):
  // then only the table's facts are given here.
  vb::NvVbiosVga vga(bar0_, chip_.chipset);
  const uint8_t strap = vb::read_fp_strap(bar0_, vga, chip_.chipset, vbios_.rom(), vbios_.bmp());
  vb::NvVbiosLvdsPanel panel;
  if (strap != vb::kFpStrapNone && vb::read_lvds_panel_strapped(vbios_.rom(), table, vbios_.bmp(), strap, &panel) == vb::NvVbiosTableStatus::Ok) {
    out.dual_link = panel.dual_link;
    out.bpc8 = panel.bpp24;
  } else {
    out.bpc8 = table.has_strapless_mask && (table.strapless_24bit & 0x1u) != 0;
  }
  return true;
}

ev::NvEvoStatus Nv30DisplayBios::dp_info(const ev::NvEvoDpOutputKey&, ev::NvEvoDpInfo&) const {
  return ev::NvEvoStatus::NotFound;   // no DisplayPort table before NV50
}
ev::NvEvoStatus Nv30DisplayBios::run_dp_script(const ev::NvEvoDpOutputKey&, ev::NvEvoDpScript) { return ev::NvEvoStatus::NotFound; }
bool Nv30DisplayBios::dp_list_entry(const ev::NvEvoDpOutputKey&, ev::NvEvoDpList, uint32_t, ev::NvEvoDpListEntry&) const { return false; }
ev::NvEvoStatus Nv30DisplayBios::run_script_at(const ev::NvEvoDpOutputKey&, uint16_t script) {
  if (script == 0) return ev::NvEvoStatus::Ok;   // "0 runs nothing"
  return interpreter_.run(script).ok() ? ev::NvEvoStatus::Ok : ev::NvEvoStatus::BadArgument;
}
bool Nv30DisplayBios::dp_drive_level(const ev::NvEvoDpOutputKey&, uint8_t, uint8_t, uint8_t, ev::NvEvoDpDriveLevel&) const { return false; }

// ---- INv30OutputScripts ----

Nv30Status Nv30DisplayBios::run_tmds(const vb::NvVbiosDcbOutput& output, uint32_t head, uint32_t pixel_khz, bool* dual_link) {
  *dual_link = false;
  if (head > 1) [[unlikely]] return Nv30Status::BadArgument;
  if (!tmds_.has_value() || !vb::tmds_scripts_apply(chip_.chipset, output.location)) return Nv30Status::Ok;   // nothing to run
  const vb::NvVbiosTmdsResult r =
      vb::run_tmds(vbios_.rom(), tmds_.value(), bar0_, script_vga_, interpreter_, chip_.chipset, output, static_cast<int>(head), pixel_khz);
  *dual_link = r.bind_dual_link;
  return from_panel(r.status);
}

bool Nv30DisplayBios::lvds_panel(uint32_t pixel_khz, uint8_t or_mask, vb::NvVbiosLvdsPanel* out) {
  if (!lvds_table_.has_value()) return false;
  const vb::NvVbiosLvdsTable& table = lvds_table_.value();
  const uint8_t strap = vb::read_fp_strap(bar0_, script_vga_, chip_.chipset, vbios_.rom(), vbios_.bmp());
  if (strap != vb::kFpStrapNone) return vb::read_lvds_panel_strapped(vbios_.rom(), table, vbios_.bmp(), strap, out) == vb::NvVbiosTableStatus::Ok;
  return vb::read_lvds_panel_edid(vbios_.rom(), table, vbios_.bmp(), chip_.chipset, pixel_khz, or_mask, out) == vb::NvVbiosTableStatus::Ok;
}

Nv30Status Nv30DisplayBios::run_lvds(vb::NvVbiosLvdsOp op, const vb::NvVbiosDcbOutput& output, uint32_t head, uint32_t pixel_khz) {
  if (head > 1) [[unlikely]] return Nv30Status::BadArgument;
  if (!lvds_table_.has_value()) return Nv30Status::Ok;   // the board has no LVDS scripts
  if (!lvds_.has_value()) {
    vb::NvVbiosLvdsPanel panel;
    if (!lvds_panel(pixel_khz, output.or_mask, &panel)) [[unlikely]] return Nv30Status::BadArgument;
    lvds_.emplace(vbios_.rom(), lvds_table_.value(), panel, bar0_, script_vga_, time_, interpreter_);
  }
  return from_panel(lvds_.value().run(op, output, static_cast<int>(head), pixel_khz));
}

// ---- INv30DisplayBuses ----

Nv30I2cBus* Nv30DisplayBios::bus(uint8_t index) {
  if (index >= kMaxBuses) [[unlikely]] return nullptr;
  if (buses_[index].has_value()) return &buses_[index].value();
  const vb::NvVbiosCcbTable* table = vbios_.ccb();
  if (table == nullptr) return nullptr;
  vb::NvVbiosCcbEntry e;
  if (vb::read_ccb_entry(vbios_.rom(), *table, vbios_.bmp(), index, &e) != vb::NvVbiosTableStatus::Ok) return nullptr;
  Nv30I2cBus& b = buses_[index].emplace(bar0_, time_);
  if (b.attach(e) != Nv30Status::Ok) [[unlikely]] {
    buses_[index].reset();
    return nullptr;
  }
  return &b;
}

INv30DdcBus* Nv30DisplayBios::ddc(uint8_t index) {
  Nv30I2cBus* b = bus(index);
  if (b == nullptr) return nullptr;
  if (!ddc_[index].has_value()) ddc_[index].emplace(*b);
  return &ddc_[index].value();
}

INv30I2cBus* Nv30DisplayBios::primary() { return bus(ccb_primary()); }

INv30I2cBus* Nv30DisplayBios::i2c(uint8_t index) { return bus(index); }

}  // namespace hardware::nv_nv30
