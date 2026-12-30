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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellVbios.hpp"

namespace hardware::nv_maxwell {

namespace vb = nv_vbios;

namespace {

constexpr uint32_t kBoot0 = 0x000000;

// An ACPI node without `_ROM`: both ACPI sources then refuse at begin().
struct NoAcpiRom final : vb::INvVbiosAcpiRom {
  bool available() override { return false; }
  uint32_t call(uint32_t, ByteView) override { return 0; }
};

}  // namespace

void NvMaxwellVbios::clear() {
  loaded_ = false;
  image_.reset();
  source_ = vb::NvVbiosShadowKind::Count;
  rom_ = vb::NvVbiosRom{};
  bit_ = vb::NvVbiosBit{};
  version_ = vb::NvVbiosVersion{};
  tokens_ = vb::NvVbiosTokenInfo{};
  init_ = vb::NvVbiosInitTable{};
  falcons_ = vb::NvVbiosFalconTable{};
  dcb_ = vb::NvVbiosDcb{};
  ccb_ = vb::NvVbiosCcbTable{};
  gpio_ = vb::NvVbiosGpioTable{};
  connectors_ = vb::NvVbiosConnectorTable{};
  memory_ = vb::NvVbiosMemoryToken{};
  pll_ = vb::NvVbiosPllContext{};
  perf_ = vb::NvVbiosPerfPointers{};
  has_init_ = has_falcons_ = has_dcb_ = has_ccb_ = has_gpio_ = has_connectors_ = has_memory_ = false;
}

NvMaxwellStatus NvMaxwellVbios::load(driver::IRegisterSpace& bar0, const NvMaxwellChip& chip, uint32_t crystal_khz,
                                     const vb::NvVbiosPciIds& ids, const NvMaxwellVbiosSources& sources) {
  clear();
  if (nvmaxwell_is_dead(bar0.read32(kBoot0))) [[unlikely]] return NvMaxwellStatus::DeviceLost;

  // VideoBios section 6: each source reads its chain into the working buffer, the best copy is kept in the result buffer; both are
  // scan-sized while the sources are compared, and only the chosen chain stays.
  ByteBuffer work(allocator_), best(allocator_);
  if (!work.put_zeros(vb::kShadowScanLimit) || !best.put_zeros(vb::kShadowScanLimit)) [[unlikely]] return NvMaxwellStatus::OutOfMemory;
  NoAcpiRom no_acpi;
  vb::INvVbiosAcpiRom& acpi = sources.acpi ? *sources.acpi : no_acpi;
  vb::NvVbiosPraminSource pramin(bar0, chip.chipset);
  vb::NvVbiosPromSource prom(bar0, chip.chipset);
  vb::NvVbiosAcpiSource acpi_fast(acpi, true);
  vb::NvVbiosAcpiSource acpi_slow(acpi, false);
  vb::NvVbiosViewSource pci_rom(vb::NvVbiosShadowKind::PciRom, sources.pci_rom);
  vb::NvVbiosViewSource platform(vb::NvVbiosShadowKind::Platform, sources.platform);
  vb::INvVbiosRomSource* const list[] = {&pramin, &prom, &acpi_fast, &acpi_slow, &pci_rom, &platform};
  const vb::NvVbiosShadowResult chosen =
      vb::choose_shadow(ArrayView<vb::INvVbiosRomSource* const>(list), work.writable_view(), best.writable_view(), sources.only);
  if (!chosen.found || chosen.image().empty()) [[unlikely]]
    return nvmaxwell_is_dead(bar0.read32(kBoot0)) ? NvMaxwellStatus::DeviceLost : NvMaxwellStatus::NoFirmware;
  image_.emplace(allocator_);
  if (!image_.value().append(chosen.image())) [[unlikely]] {
    clear();
    return NvMaxwellStatus::OutOfMemory;
  }
  source_ = chosen.kind;
  if (rom_.open(image_.value().view()) != vb::NvVbiosRomStatus::Ok) [[unlikely]] {
    clear();
    return NvMaxwellStatus::BadFirmware;
  }
  if (bit_.open(rom_) != vb::NvVbiosBitStatus::Ok) [[unlikely]] {
    clear();
    return NvMaxwellStatus::NoFirmware;
  }
  parse_tables(chip, crystal_khz, ids);
  loaded_ = true;
  return NvMaxwellStatus::Ok;
}

void NvMaxwellVbios::parse_tables(const NvMaxwellChip& chip, uint32_t crystal_khz, const vb::NvVbiosPciIds& ids) {
  if (!vb::read_version(rom_, &bit_, nullptr, &version_)) version_ = vb::NvVbiosVersion{};
  vb::read_token_info(bit_, version_, &tokens_);
  has_init_ = vb::read_init_table(rom_, &bit_, nullptr, &init_);
  has_falcons_ = tokens_.falcon_table.present && vb::parse_falcon_table(rom_, tokens_.falcon_table.value, &falcons_) == vb::NvVbiosTableStatus::Ok;
  has_memory_ = vb::read_memory_token(bit_, &memory_) == vb::NvVbiosTableStatus::Ok;
  if (!vb::read_perf_pointers(&bit_, nullptr, &perf_)) perf_ = vb::NvVbiosPerfPointers{};
  // A missing or broken DCB costs the I2C buses, the GPIO lines and the outputs, not the boot scripts.
  has_dcb_ = dcb_.open(rom_, chip.chipset, true, nullptr, ids) == vb::NvVbiosTableStatus::Ok;
  if (has_dcb_) {
    has_ccb_ = vb::parse_ccb_table(rom_, dcb_.header(), &ccb_) == vb::NvVbiosTableStatus::Ok;
    has_gpio_ = vb::parse_gpio_table(rom_, dcb_.header(), &gpio_) == vb::NvVbiosTableStatus::Ok;
    has_connectors_ = vb::parse_connector_table(rom_, dcb_.header(), &connectors_) == vb::NvVbiosTableStatus::Ok;
  }
  pll_.chipset = chip.chipset;
  pll_.chip = version_.chip;
  pll_.bios_major = version_.major;
  pll_.crystal_khz = crystal_khz;
}

Optional<uint8_t> NvMaxwellVbios::fan_tach_line(const vb::NvVbiosPciIds& ids) const {
  if (!has_dcb_ || !has_gpio_) return {};
  vb::NvVbiosGpioEntry entry;
  if (vb::find_gpio(rom_, dcb_.header(), gpio_, ids, vb::kGpioFanTach, 0xff, &entry) != vb::NvVbiosTableStatus::Ok) return {};
  return Optional<uint8_t>(entry.line);
}

namespace {

vb::NvVbiosScriptEnvironment script_environment(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                                const NvMaxwellVbios& vbios, vb::NvVbiosVga& vga, vb::NvVbiosGpio& gpio,
                                                vb::INvVbiosScriptHost* host, const vb::NvVbiosDpTable* dp) {
  vb::NvVbiosScriptEnvironment env;
  env.rom = &vbios.rom();
  env.bar0 = &bar0;
  env.time = &time;
  env.vga = &vga;
  env.chipset = chip.chipset;
  env.bios_major = vbios.version().major;
  env.init = vbios.init();
  env.ccb = vbios.ccb();
  env.connectors = vbios.connectors();
  env.dp_table = dp;
  env.gpio_table = vbios.gpio_table();
  env.gpio = &gpio;
  env.pll = &vbios.pll_context();
  env.pll_limits_pointer = vbios.pll_limits_pointer();
  env.memory = vbios.memory();
  env.host = vbios.ccb() ? host : nullptr;
  return env;
}

}  // namespace

NvMaxwellScripts::NvMaxwellScripts(const NvMaxwellChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvMaxwellVbios& vbios,
                                   const vb::NvVbiosDpTable* dp)
    : vga_(bar0, chip.chipset),
      gpio_(bar0, vb::gpio_generation(chip.chipset)),
      host_(vbios.rom(), vbios.ccb() ? *vbios.ccb() : empty_ccb_, nullptr, bar0, time, vb::gpio_generation(chip.chipset)),
      environment_(script_environment(chip, bar0, time, vbios, vga_, gpio_, &host_, dp)),
      interpreter_(environment_) {
  if (!vbios.loaded()) return;
  if (chip.devinit == NvMaxwellDevinit::Host) {
    if (vbios.init()) inputs_.scripts = &environment_;
  } else if (chip.devinit == NvMaxwellDevinit::Pmu) {
    inputs_.rom = &vbios.rom();
    inputs_.init = vbios.init();
    inputs_.falcons = vbios.falcons();
  }
}

}  // namespace hardware::nv_maxwell
