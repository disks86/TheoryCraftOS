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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Vbios.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosDisplayTables.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosVga.hpp"

namespace hardware::nv_nv50 {

namespace vb = nv_vbios;

const char* nv50_vbios_status_name(Nv50VbiosStatus status) {
  switch (status) {
    case Nv50VbiosStatus::Ok: return "ok";
    case Nv50VbiosStatus::OutOfMemory: return "VBIOS: out of memory for the shadow";
    case Nv50VbiosStatus::NoImage: return "VBIOS: no source gave an image";
    case Nv50VbiosStatus::BadImage: return "VBIOS: the image chain is not valid";
    case Nv50VbiosStatus::NoDirectory: return "VBIOS: no BIT or BMP directory";
    case Nv50VbiosStatus::DeviceLost: return "VBIOS: device does not answer";
  }
  return "?";
}

const char* nv50_devinit_status_name(Nv50DevinitStatus status) {
  switch (status) {
    case Nv50DevinitStatus::Ok: return "ok";
    case Nv50DevinitStatus::NoVbios: return "devinit: board not posted and no VBIOS image";
    case Nv50DevinitStatus::NoInitTable: return "devinit: board not posted and the VBIOS has no init scripts";
    case Nv50DevinitStatus::ScriptFailed: return "devinit: a VBIOS boot script failed";
    case Nv50DevinitStatus::OutputFailed: return "devinit: a VBIOS output (IED) script failed";
    case Nv50DevinitStatus::GpioFailed: return "devinit: the GPIO table could not be applied";
  }
  return "?";
}

void Nv50Vbios::clear() {
  loaded_ = false;
  rom_ = vb::NvVbiosRom{};   // before the bytes it views go
  image_.reset();
  source_ = vb::NvVbiosShadowKind::Count;
  score_ = 0;
  rom_ = vb::NvVbiosRom{};
  bit_ = vb::NvVbiosBit{};
  bmp_ = vb::NvVbiosBmp{};
  version_ = vb::NvVbiosVersion{};
  init_ = vb::NvVbiosInitTable{};
  tokens_ = vb::NvVbiosTokenInfo{};
  perf_ = vb::NvVbiosPerfPointers{};
  dcb_ = vb::NvVbiosDcb{};
  ccb_ = vb::NvVbiosCcbTable{};
  gpio_ = vb::NvVbiosGpioTable{};
  connectors_ = vb::NvVbiosConnectorTable{};
  memory_ = vb::NvVbiosMemoryToken{};
  // The chip's identity stays: the fall-back PLL limits need it without an image.
  vb::NvVbiosPllContext kept;
  kept.chipset = pll_.chipset;
  kept.crystal_khz = pll_.crystal_khz;
  pll_ = kept;
  dcb_status_ = vb::NvVbiosTableStatus::Absent;
  has_bit_ = has_bmp_ = has_init_ = has_dcb_ = has_ccb_ = has_gpio_ = has_connectors_ = has_memory_ = false;
}

Nv50VbiosStatus Nv50Vbios::load(driver::IRegisterSpace& bar0, const Nv50Chip& chip, const Nv50Identity& identity,
                                const Nv50VbiosSources& sources, const vb::NvVbiosPciIds& pci) {
  clear();
  pll_.chipset = chip.chipset;   // the fall-back PLL limits need these even when no image is found
  pll_.crystal_khz = identity.crystal_khz;
  if (bar0.read32(kBoot0) == 0xffffffffu) [[unlikely]] return Nv50VbiosStatus::DeviceLost;

  // Two scan-sized buffers while the sources are compared (VideoBios section 6: every source reads into the working buffer and the best
  // copy is kept in the result buffer); only the chosen chain survives, in a buffer of its own length.
  ByteBuffer work(allocator_), best(allocator_);
  if (!work.put_zeros(vb::kShadowScanLimit) || !best.put_zeros(vb::kShadowScanLimit)) [[unlikely]] {
    return Nv50VbiosStatus::OutOfMemory;
  }

  vb::NvVbiosPraminSource pramin(bar0, chip.chipset);
  vb::NvVbiosPromSource prom(bar0, chip.chipset);
  vb::NvVbiosViewSource pci_rom(vb::NvVbiosShadowKind::PciRom, sources.pci_rom);
  vb::NvVbiosViewSource platform(vb::NvVbiosShadowKind::Platform, sources.platform);
  vb::INvVbiosAcpiRom* acpi_rom = sources.acpi;
  // The ACPI sources need an ACPI method; without one they stay out of the list.
  struct NoAcpi final : vb::INvVbiosAcpiRom {
    bool available() override { return false; }
    uint32_t call(uint32_t, ByteView) override { return 0; }
  } no_acpi;
  vb::NvVbiosAcpiSource acpi_fast(acpi_rom != nullptr ? *acpi_rom : no_acpi, true);
  vb::NvVbiosAcpiSource acpi_slow(acpi_rom != nullptr ? *acpi_rom : no_acpi, false);
  vb::INvVbiosRomSource* const list[] = {&pramin, &prom, &acpi_fast, &acpi_slow, &pci_rom, &platform};
  const vb::NvVbiosShadowResult chosen =
      vb::choose_shadow(ArrayView<vb::INvVbiosRomSource* const>(list), work.writable_view(), best.writable_view(), sources.only);
  if (!chosen.found || chosen.image().empty()) [[unlikely]] {
    return bar0.read32(kBoot0) == 0xffffffffu ? Nv50VbiosStatus::DeviceLost : Nv50VbiosStatus::NoImage;
  }
  image_.emplace(allocator_);
  if (!image_.value().append(chosen.image())) [[unlikely]] {
    image_.reset();
    return Nv50VbiosStatus::OutOfMemory;
  }
  source_ = chosen.kind;
  score_ = chosen.score.score;

  if (rom_.open(image_.value().view()) != vb::NvVbiosRomStatus::Ok) [[unlikely]] {
    clear();
    return Nv50VbiosStatus::BadImage;
  }
  has_bit_ = bit_.open(rom_) == vb::NvVbiosBitStatus::Ok;
  has_bmp_ = bmp_.open(rom_) == vb::NvVbiosBmpStatus::Ok;
  if (!has_bit_ && !has_bmp_) [[unlikely]] {
    clear();
    return Nv50VbiosStatus::NoDirectory;
  }
  parse_tables(chip.chipset, identity.crystal_khz, pci);
  loaded_ = true;
  return Nv50VbiosStatus::Ok;
}

void Nv50Vbios::parse_tables(uint16_t chipset, uint32_t crystal_khz, const vb::NvVbiosPciIds& pci) {
  const vb::NvVbiosBit* b = bit();
  const vb::NvVbiosBmp* m = bmp();
  if (!vb::read_version(rom_, b, m, &version_)) version_ = vb::NvVbiosVersion{};
  has_init_ = vb::read_init_table(rom_, b, m, &init_);
  if (b != nullptr) {
    vb::read_token_info(*b, version_, &tokens_);
    has_memory_ = vb::read_memory_token(*b, &memory_) == vb::NvVbiosTableStatus::Ok;
  }
  if (!vb::read_perf_pointers(b, m, &perf_)) perf_ = vb::NvVbiosPerfPointers{};

  // The DCB and the tables it points to. A missing or broken DCB only costs the output scripts and the GPIO reset.
  dcb_status_ = dcb_.open(rom_, chipset, has_bit_, m, pci);
  has_dcb_ = dcb_status_ == vb::NvVbiosTableStatus::Ok;
  if (has_dcb_) {
    has_ccb_ = vb::parse_ccb_table(rom_, dcb_.header(), &ccb_) == vb::NvVbiosTableStatus::Ok;
    has_gpio_ = vb::parse_gpio_table(rom_, dcb_.header(), &gpio_) == vb::NvVbiosTableStatus::Ok;
    has_connectors_ = vb::parse_connector_table(rom_, dcb_.header(), &connectors_) == vb::NvVbiosTableStatus::Ok;
  }

  pll_.chipset = chipset;
  pll_.chip = version_.chip;
  pll_.bios_major = version_.major;
  pll_.bmp = m != nullptr ? &bmp_.info() : nullptr;
  pll_.crystal_khz = crystal_khz;
}

bool Nv50Vbios::pll_limits(uint32_t reg, Nv50PllLimits* out, uint32_t* ref_khz) const {
  vb::NvVbiosPllLimits limits;
  vb::NvVbiosTableStatus status = vb::NvVbiosTableStatus::Absent;
  if (loaded_) status = vb::find_pll_limits(rom_, pll_limits_pointer(), pll_, false, reg, &limits);
  if (status == vb::NvVbiosTableStatus::Absent && limits.version == 0) {
    // No table at all: the fall-back limits, as devinit's pll_set uses them. A table that is there but broken is not replaced.
    if (pll_.chipset == 0 || !vb::fallback_pll_limits(pll_, false, reg, &limits)) [[unlikely]] return false;
  } else if (status != vb::NvVbiosTableStatus::Ok) [[unlikely]] {
    return false;
  }
  Nv50PllLimits l;
  l.vco_min = limits.vco1_min;
  l.vco_max = limits.vco1_max;
  l.in_min = limits.vco1_in_min;
  l.in_max = limits.vco1_in_max;
  l.m_min = limits.m1_min != 0 ? limits.m1_min : 1;
  l.m_max = limits.m1_max;
  l.n_min = limits.n1_min;
  l.n_max = limits.n1_max;
  l.p_min = limits.p_min;
  l.p_max = limits.p_max_usable != 0 ? limits.p_max_usable : limits.p_max;
  l.p_bias = limits.p_bias;
  if (l.p_max > 7) l.p_max = 7;   // the 3-bit P fields of 0x4020 / 0x4028
  if (l.vco_max == 0 || l.m_max < l.m_min || l.n_max == 0) [[unlikely]] return false;
  *out = l;
  if (ref_khz != nullptr) *ref_khz = limits.ref_khz;
  return true;
}

bool Nv50Vbios::gt215_pll_limits(uint32_t reg, Nv50Gt215PllLimits* out) const {
  if (out == nullptr || !loaded_) [[unlikely]] return false;
  vb::NvVbiosPllLimits limits;
  if (vb::find_pll_limits(rom_, pll_limits_pointer(), pll_, false, reg, &limits) != vb::NvVbiosTableStatus::Ok) [[unlikely]] return false;
  Nv50Gt215PllLimits l;
  l.ref_khz = limits.ref_khz;
  l.vco_max = limits.vco1_max;
  l.in_min = limits.vco1_in_min;
  l.in_max = limits.vco1_in_max;
  l.m_min = limits.m1_min != 0 ? limits.m1_min : 1;
  l.m_max = limits.m1_max;
  l.n_min = limits.n1_min != 0 ? limits.n1_min : 1;
  l.n_max = limits.n1_max;
  l.p_min = limits.p_min != 0 ? limits.p_min : 1;
  l.p_max = limits.p_max != 0 ? limits.p_max : 63;
  if (l.ref_khz == 0 || l.vco_max == 0 || l.in_min == 0 || l.in_max < l.in_min || l.m_max < l.m_min || l.n_max < l.n_min ||
      l.p_max < l.p_min) [[unlikely]] {
    return false;
  }
  *out = l;
  return true;
}

void Nv50Vbios::thermal_config(const Nv50Chip& chip, const vb::NvVbiosPciIds& pci, vb::NvVbiosThermalSensor* sensor,
                               Nv50FanConfig* fan) const {
  *sensor = vb::NvVbiosThermalSensor{};
  *fan = Nv50FanConfig{};
  if (!loaded_) return;
  if (perf_.thermal != 0) {
    vb::NvVbiosThermalSensor parsed;
    if (vb::parse_thermal_sensor(rom_, perf_.thermal, &parsed) == vb::NvVbiosTableStatus::Ok) *sensor = parsed;
  }
  if (!has_dcb_ || !has_gpio_) return;
  vb::NvVbiosGpioEntry entry;
  if (vb::find_gpio(rom_, dcb_.header(), gpio_, pci, vb::kGpioFan, 0xff, &entry) == vb::NvVbiosTableStatus::Ok &&
      vb::fan_gpio_usable(entry.line, entry.log[1])) {
    fan->present = true;
    fan->line = entry.line;
    fan->inverted = vb::fan_pwm_inverted(false, entry.log[0]);
    if (perf_.thermal != 0) {
      vb::NvVbiosFanSettings settings;
      if (vb::parse_thermal_fan(rom_, perf_.thermal, &settings) == vb::NvVbiosTableStatus::Ok) {
        if (perf_.fan != 0) (void)vb::apply_fan_table(rom_, perf_.fan, &settings);
        fan->pwm_hz = settings.pwm_hz;
      }
    }
  }
  if (chip.fan_tachometer &&
      vb::find_gpio(rom_, dcb_.header(), gpio_, pci, vb::kGpioFanTach, 0xff, &entry) == vb::NvVbiosTableStatus::Ok) {
    fan->tach = true;
    fan->tach_line = entry.line;
  }
}

// ---- C2 ----

namespace {

// The I2C side of the scripts: the GPU's own bit-banged buses when the image has a CCB. NV50-family boards reach their I2C devices
// through these buses (the NVIO pads, CCB types 5 and 6); AUX transactions are the display unit's and stop a script that needs them.
struct ScriptServices {
  ScriptServices(const Nv50Vbios& vbios, driver::IRegisterSpace& bar0, driver::ITimeSource& time, uint16_t chipset)
      : gpio(bar0, vb::gpio_generation(chipset)),
        host(vbios.rom(), vbios.ccb() != nullptr ? *vbios.ccb() : empty_ccb, vbios.bmp(), bar0, time, vb::gpio_generation(chipset)) {}
  vb::NvVbiosCcbTable empty_ccb;
  vb::NvVbiosGpio gpio;
  vb::NvVbiosBitBangScriptHost host;
};

}  // namespace

Nv50DevinitStatus nv50_devinit(const Nv50Chip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time, const Nv50Vbios& vbios,
                               bool force_post, Nv50DevinitReport* report) {
  *report = Nv50DevinitReport{};
  vb::NvVbiosVga vga(bar0, chip.chipset);
  vb::NvVbiosPreInit pre(bar0, vga);
  report->state = pre.begin(force_post);
  report->forced = force_post;

  ScriptServices services(vbios, bar0, time, chip.chipset);
  Nv50DevinitStatus status = Nv50DevinitStatus::Ok;
  if (report->state != vb::NvVbiosPostState::Posted) {
    if (!vbios.loaded()) [[unlikely]] {
      pre.end();
      return Nv50DevinitStatus::NoVbios;
    }
    const vb::NvVbiosInitTable* init = vbios.init();
    if (init == nullptr || !init->script_table.present || init->script_table.value == 0) [[unlikely]] {
      pre.end();
      return Nv50DevinitStatus::NoInitTable;
    }
    vb::NvVbiosScriptEnvironment env;
    env.rom = &vbios.rom();
    env.bar0 = &bar0;
    env.time = &time;
    env.vga = &vga;
    env.chipset = chip.chipset;
    env.bios_major = vbios.version().major;
    env.init = init;
    env.bmp = vbios.bmp();
    env.ccb = vbios.ccb();
    env.connectors = vbios.connectors();
    env.gpio_table = vbios.gpio_table();
    env.gpio = &services.gpio;
    env.pll = &vbios.pll_context();
    env.pll_limits_pointer = vbios.pll_limits_pointer();
    env.memory = vbios.memory();
    env.host = vbios.ccb() != nullptr ? &services.host : nullptr;
    vb::NvVbiosScriptInterpreter interpreter(env);
    report->ran_scripts = true;
    report->boot = interpreter.run_boot_scripts();
    if (!report->boot.ok()) [[unlikely]] {
      pre.end();
      return Nv50DevinitStatus::ScriptFailed;
    }
    // 7.1 step 3: script 0 of each DCB output's IED entry, with the output's OR and link (VideoBios section 7 step 4).
    const vb::NvVbiosDcb* dcb = vbios.dcb();
    vb::NvVbiosIedTable ied;
    const bool have_ied = vbios.tokens().display_table.present && vbios.tokens().display_table.value != 0 &&
                          vb::parse_ied_table(vbios.rom(), vbios.tokens().display_table.value, &ied) == vb::NvVbiosTableStatus::Ok;
    if (dcb != nullptr && have_ied) {
      report->ran_outputs = true;
      report->outputs = vb::run_ied_post_scripts(interpreter, vbios.rom(), *dcb, ied);
      if (!report->outputs.ok()) [[unlikely]] status = Nv50DevinitStatus::OutputFailed;
    }
  }
  pre.end();
  if (status != Nv50DevinitStatus::Ok) [[unlikely]] return status;

  // 15.4: every GPIO table entry to its default state, posted or not.
  if (vbios.loaded() && vbios.gpio_table() != nullptr) {
    report->gpio_reset = true;
    report->gpio = services.gpio.reset(vbios.rom(), *vbios.gpio_table());
    if (report->gpio != vb::NvVbiosGpioStatus::Ok) [[unlikely]] return Nv50DevinitStatus::GpioFailed;
  }
  return Nv50DevinitStatus::Ok;
}

}  // namespace hardware::nv_nv50
