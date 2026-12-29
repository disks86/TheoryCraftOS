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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiVbios.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiTherm.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosBoot.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosDisplayTables.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosGpio.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosVga.hpp"

namespace hardware::nv_fermi {

namespace vb = nv_vbios;

namespace {

// Stands in for an ACPI node without `_ROM`: the two ACPI sources then refuse at begin().
struct NoAcpiRom final : vb::INvVbiosAcpiRom {
  bool available() override { return false; }
  uint32_t call(uint32_t, ByteView) override { return 0; }
};

}  // namespace

const char* nvf_devinit_step_name(NvFermiDevinitStep step) {
  switch (step) {
    case NvFermiDevinitStep::None: return "none";
    case NvFermiDevinitStep::Posted: return "already posted";
    case NvFermiDevinitStep::NoInitTable: return "no init table";
    case NvFermiDevinitStep::BootScripts: return "boot scripts";
    case NvFermiDevinitStep::OutputScripts: return "output scripts";
    case NvFermiDevinitStep::GpioReset: return "GPIO reset";
    case NvFermiDevinitStep::Done: return "done";
  }
  return "?";
}

void NvFermiVbios::clear() {
  loaded_ = false;
  image_.reset();
  source_ = vb::NvVbiosShadowKind::Count;
  score_ = 0;
  rom_ = vb::NvVbiosRom{};
  bit_ = vb::NvVbiosBit{};
  version_ = vb::NvVbiosVersion{};
  tokens_ = vb::NvVbiosTokenInfo{};
  init_ = vb::NvVbiosInitTable{};
  dcb_ = vb::NvVbiosDcb{};
  ccb_ = vb::NvVbiosCcbTable{};
  gpio_ = vb::NvVbiosGpioTable{};
  connectors_ = vb::NvVbiosConnectorTable{};
  memory_ = vb::NvVbiosMemoryToken{};
  pll_ = vb::NvVbiosPllContext{};
  has_init_ = has_dcb_ = has_ccb_ = has_gpio_ = has_connectors_ = has_memory_ = false;
}

NvFermiStatus NvFermiVbios::load(driver::IRegisterSpace& bar0, const NvFermiChip& chip, uint32_t crystal_khz,
                                 const NvFermiVbiosSources& sources) {
  clear();
  if (bar0.read32(reg::kBoot0) == 0xffffffffu) [[unlikely]] return NvFermiStatus::NoDevice;

  // VideoBios section 6: every source reads its chain into the working buffer, the best copy is kept in the result buffer. Both are
  // scan-sized while the sources are compared; only the chosen chain survives.
  ByteBuffer work(allocator_), best(allocator_);
  if (!work.put_zeros(vb::kShadowScanLimit) || !best.put_zeros(vb::kShadowScanLimit)) [[unlikely]] return NvFermiStatus::NoSpace;

  NoAcpiRom no_acpi;
  vb::INvVbiosAcpiRom& acpi = sources.acpi != nullptr ? *sources.acpi : no_acpi;
  vb::NvVbiosPraminSource pramin(bar0, chip.chipset);
  vb::NvVbiosPromSource prom(bar0, chip.chipset);
  vb::NvVbiosAcpiSource acpi_fast(acpi, true);
  vb::NvVbiosAcpiSource acpi_slow(acpi, false);
  vb::NvVbiosViewSource pci_rom(vb::NvVbiosShadowKind::PciRom, sources.pci_rom);
  vb::NvVbiosViewSource platform(vb::NvVbiosShadowKind::Platform, sources.platform);
  vb::INvVbiosRomSource* const list[] = {&pramin, &prom, &acpi_fast, &acpi_slow, &pci_rom, &platform};
  const vb::NvVbiosShadowResult chosen =
      vb::choose_shadow(ArrayView<vb::INvVbiosRomSource* const>(list), work.writable_view(), best.writable_view(), sources.only);
  if (!chosen.found || chosen.image().empty()) [[unlikely]] {
    return bar0.read32(reg::kBoot0) == 0xffffffffu ? NvFermiStatus::NoDevice : NvFermiStatus::NoFirmware;
  }
  image_.emplace(allocator_);
  if (!image_.value().append(chosen.image())) [[unlikely]] {
    clear();
    return NvFermiStatus::NoSpace;
  }
  source_ = chosen.kind;
  score_ = chosen.score.score;
  if (rom_.open(image_.value().view()) != vb::NvVbiosRomStatus::Ok) [[unlikely]] {
    clear();
    return NvFermiStatus::DeviceError;
  }
  // Every Fermi VBIOS has a BIT (VideoBios section 1: BMP images end with NV4x).
  if (bit_.open(rom_) != vb::NvVbiosBitStatus::Ok) [[unlikely]] {
    clear();
    return NvFermiStatus::NoFirmware;
  }
  parse_tables(chip, crystal_khz, sources.ids);
  loaded_ = true;
  return NvFermiStatus::Ok;
}

void NvFermiVbios::parse_tables(const NvFermiChip& chip, uint32_t crystal_khz, const vb::NvVbiosPciIds& ids) {
  if (!vb::read_version(rom_, &bit_, nullptr, &version_)) version_ = vb::NvVbiosVersion{};
  vb::read_token_info(bit_, version_, &tokens_);
  has_init_ = vb::read_init_table(rom_, &bit_, nullptr, &init_);
  has_memory_ = vb::read_memory_token(bit_, &memory_) == vb::NvVbiosTableStatus::Ok;
  // A missing or broken DCB costs the output scripts, the I2C buses and the GPIO reset, not the boot scripts.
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

NvFermiStatus nvf_devinit(const NvFermiChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvFermiVbios& vbios,
                          bool force, NvFermiDevinitReport* report) {
  *report = NvFermiDevinitReport{};
  report->forced = force;
  if (bar0.read32(reg::kBoot0) == 0xffffffffu) [[unlikely]] return NvFermiStatus::NoDevice;

  vb::NvVbiosVga vga(bar0, chip.chipset);
  vb::NvVbiosPreInit pre(bar0, vga);
  // Steps 1-2 of VideoBios section 7: the POST test of the GF100 form and the CRTC unlock.
  report->state = pre.begin(force);
  if (report->state == vb::NvVbiosPostState::Posted) {
    pre.end();
    report->step = NvFermiDevinitStep::Posted;
    return NvFermiStatus::Ok;
  }
  const vb::NvVbiosInitTable* init = vbios.init();
  if (!vbios.loaded() || init == nullptr || !init->script_table.present || init->script_table.value == 0) [[unlikely]] {
    pre.end();
    report->step = NvFermiDevinitStep::NoInitTable;
    return NvFermiStatus::NoFirmware;
  }

  // The scripts' services: the Fermi GPIO generation of 15.7 (GF117 included) for the GPIO opcodes and the bit-banged I2C buses.
  const vb::NvVbiosGpioGeneration generation = nvf_gpio_generation(chip);
  vb::NvVbiosGpio gpio(bar0, generation);
  const vb::NvVbiosCcbTable empty_ccb;
  vb::NvVbiosBitBangScriptHost host(vbios.rom(), vbios.ccb() != nullptr ? *vbios.ccb() : empty_ccb, nullptr, bar0, time, generation);
  vb::NvVbiosScriptEnvironment env;
  env.rom = &vbios.rom();
  env.bar0 = &bar0;
  env.time = &time;
  env.vga = &vga;
  env.chipset = chip.chipset;
  env.bios_major = vbios.version().major;
  env.init = init;
  env.ccb = vbios.ccb();
  env.connectors = vbios.connectors();
  env.gpio_table = vbios.gpio_table();
  env.gpio = &gpio;
  env.pll = &vbios.pll_context();
  env.pll_limits_pointer = vbios.pll_limits_pointer();
  env.memory = vbios.memory();
  env.host = vbios.ccb() != nullptr ? &host : nullptr;
  vb::NvVbiosScriptInterpreter interpreter(env);

  // Step 3: the boot scripts.
  report->boot = interpreter.run_boot_scripts();
  if (!report->boot.ok()) [[unlikely]] {
    pre.end();
    report->step = NvFermiDevinitStep::BootScripts;
    return NvFermiStatus::DeviceError;
  }
  // Step 4: script 0 of each DCB output's IED entry, with its OR and its link mask.
  const vb::NvVbiosDcb* dcb = vbios.dcb();
  const vb::NvVbiosTokenInfo& tokens = vbios.tokens();
  vb::NvVbiosIedTable ied;
  const bool have_ied = tokens.display_table.present && tokens.display_table.value != 0 &&
                        vb::parse_ied_table(vbios.rom(), tokens.display_table.value, &ied) == vb::NvVbiosTableStatus::Ok;
  if (dcb != nullptr && have_ied) {
    report->ran_outputs = true;
    report->outputs = vb::run_ied_post_scripts(interpreter, vbios.rom(), *dcb, ied);
    if (!report->outputs.ok()) [[unlikely]] {
      pre.end();
      report->step = NvFermiDevinitStep::OutputScripts;
      return NvFermiStatus::DeviceError;
    }
  }
  // Step 5.
  pre.end();
  // Every GPIO function to its default state (VideoBios section 6, "GPIO reset ... at driver start").
  if (vbios.gpio_table() != nullptr) {
    report->gpio_reset = true;
    report->gpio = gpio.reset(vbios.rom(), *vbios.gpio_table());
    if (report->gpio != vb::NvVbiosGpioStatus::Ok) [[unlikely]] {
      report->step = NvFermiDevinitStep::GpioReset;
      return NvFermiStatus::DeviceError;
    }
  }
  report->step = NvFermiDevinitStep::Done;
  return NvFermiStatus::Ok;
}

}  // namespace hardware::nv_fermi
