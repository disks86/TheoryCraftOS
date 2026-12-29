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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerVbios.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosDisplayTables.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosGpio.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosVga.hpp"

namespace hardware::nv_kepler {

namespace vb = nv_vbios;

namespace {

using S = NvKeplerStatus;
using T = vb::NvVbiosTableStatus;
constexpr uint32_t kBoot0 = 0x000000;
constexpr uint32_t kStrap = 0x101000;        // PEXTDEV_BOOT_0: the RAM strap (bits 5:2)
constexpr uint32_t kFbioDelay = 0x10f65c;    // 7.4 step 3.1.2: bits 7:4 select the rammap script

// Stands in for an ACPI node without `_ROM`: the two ACPI sources then refuse at begin().
struct NoAcpiRom final : vb::INvVbiosAcpiRom {
  bool available() override { return false; }
  uint32_t call(uint32_t, ByteView) override { return 0; }
};

S table_failure(T status) { return status == T::Absent ? S::NoFirmware : S::BadFirmware; }

}  // namespace

const char* nvk_memory_type_name(NvKeplerMemoryType type) {
  switch (type) {
    case NvKeplerMemoryType::Unknown: return "unknown";
    case NvKeplerMemoryType::Ddr3: return "DDR3";
    case NvKeplerMemoryType::Gddr5: return "GDDR5";
    case NvKeplerMemoryType::Other: return "other";
  }
  return "?";
}

const char* nvk_devinit_step_name(NvKeplerDevinitStep step) {
  switch (step) {
    case NvKeplerDevinitStep::None: return "none";
    case NvKeplerDevinitStep::Posted: return "already posted";
    case NvKeplerDevinitStep::NoImage: return "no VBIOS image";
    case NvKeplerDevinitStep::NoInitTable: return "no init table";
    case NvKeplerDevinitStep::BootScripts: return "boot scripts";
    case NvKeplerDevinitStep::OutputScripts: return "output scripts";
    case NvKeplerDevinitStep::GpioReset: return "GPIO reset";
    case NvKeplerDevinitStep::Done: return "done";
  }
  return "?";
}

const char* nvk_training_name(NvKeplerTraining training) {
  switch (training) {
    case NvKeplerTraining::NotRun: return "not run";
    case NvKeplerTraining::Uploaded: return "uploaded";
    case NvKeplerTraining::SkippedDdr3: return "skipped (DDR3)";
    case NvKeplerTraining::SkippedOtherType: return "skipped (not GDDR5)";
    case NvKeplerTraining::SkippedUnknownType: return "skipped (memory type unknown)";
  }
  return "?";
}

// --- The image --------------------------------------------------------------------------------------------------------------------------

void NvKeplerVbios::clear() {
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
  perf_ = vb::NvVbiosPerfPointers{};
  ramcfg_ = vb::NvVbiosRamcfg{};
  has_init_ = has_dcb_ = has_ccb_ = has_gpio_ = has_connectors_ = has_memory_ = has_ramcfg_ = false;
}

NvKeplerStatus NvKeplerVbios::load(driver::IRegisterSpace& bar0, const NvKeplerChip& chip, uint32_t crystal_khz,
                                   const vb::NvVbiosPciIds& ids, const NvKeplerVbiosSources& sources) {
  clear();
  if (bar0.read32(kBoot0) == 0xffffffffu) [[unlikely]] return S::DeviceLost;

  // VideoBios section 6: each source reads its chain into the working buffer and the best copy is kept in the result buffer. Both are
  // scan-sized while the sources are compared; only the chosen chain stays.
  ByteBuffer work(allocator_), best(allocator_);
  if (!work.put_zeros(vb::kShadowScanLimit) || !best.put_zeros(vb::kShadowScanLimit)) [[unlikely]] return S::OutOfMemory;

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
    return bar0.read32(kBoot0) == 0xffffffffu ? S::DeviceLost : S::NoFirmware;
  }
  image_.emplace(allocator_);
  if (!image_.value().append(chosen.image())) [[unlikely]] {
    clear();
    return S::OutOfMemory;
  }
  source_ = chosen.kind;
  score_ = chosen.score.score;
  if (rom_.open(image_.value().view()) != vb::NvVbiosRomStatus::Ok) [[unlikely]] {
    clear();
    return S::BadFirmware;
  }
  // Every Kepler VBIOS is a BIT image (VideoBios section 1: BMP images end with NV4x).
  if (bit_.open(rom_) != vb::NvVbiosBitStatus::Ok) [[unlikely]] {
    clear();
    return S::NoFirmware;
  }
  parse_tables(bar0, chip, crystal_khz, ids);
  loaded_ = true;
  return S::Ok;
}

void NvKeplerVbios::parse_tables(driver::IRegisterSpace& bar0, const NvKeplerChip& chip, uint32_t crystal_khz, const vb::NvVbiosPciIds& ids) {
  if (!vb::read_version(rom_, &bit_, nullptr, &version_)) version_ = vb::NvVbiosVersion{};
  vb::read_token_info(bit_, version_, &tokens_);
  has_init_ = vb::read_init_table(rom_, &bit_, nullptr, &init_);
  has_memory_ = vb::read_memory_token(bit_, &memory_) == T::Ok;
  if (!vb::read_perf_pointers(&bit_, nullptr, &perf_)) perf_ = vb::NvVbiosPerfPointers{};
  // A missing or broken DCB costs the output scripts, the I2C buses and the GPIO reset, not the boot scripts.
  has_dcb_ = dcb_.open(rom_, chip.chipset, true, nullptr, ids) == T::Ok;
  if (has_dcb_) {
    has_ccb_ = vb::parse_ccb_table(rom_, dcb_.header(), &ccb_) == T::Ok;
    has_gpio_ = vb::parse_gpio_table(rom_, dcb_.header(), &gpio_) == T::Ok;
    has_connectors_ = vb::parse_connector_table(rom_, dcb_.header(), &connectors_) == T::Ok;
  }
  pll_.chipset = chip.chipset;
  pll_.chip = version_.chip;
  pll_.bios_major = version_.major;
  pll_.crystal_khz = crystal_khz;
  // 7.2 step 3, "memory configuration (ramcfg/timing, indexed by strap)".
  const uint32_t strap = bar0.read32(kStrap);
  has_ramcfg_ = strap != 0xffffffffu && vb::ramcfg_index(rom_, has_memory_ ? &memory_ : nullptr, strap, &ramcfg_) == T::Ok;
}

NvKeplerMemoryType NvKeplerVbios::memory_type() const {
  if (!has_ramcfg_ || !ramcfg_.has_memory_type) return NvKeplerMemoryType::Unknown;
  switch (ramcfg_.memory_type) {
    case vb::kMemoryDdr3: return NvKeplerMemoryType::Ddr3;
    case vb::kMemoryGddr5: return NvKeplerMemoryType::Gddr5;
    default: return NvKeplerMemoryType::Other;
  }
}

// --- Scripts ----------------------------------------------------------------------------------------------------------------------------

vb::NvVbiosScriptEnvironment NvKeplerScripts::environment(const NvKeplerChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                                          const NvKeplerVbios& vbios, vb::NvVbiosVga& vga, vb::NvVbiosGpio& gpio,
                                                          vb::INvVbiosScriptHost* host, const vb::NvVbiosDpTable* dp_table) {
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
  env.gpio_table = vbios.gpio_table();
  env.gpio = &gpio;
  env.pll = &vbios.pll_context();
  env.pll_limits_pointer = vbios.pll_limits_pointer();
  env.memory = vbios.memory();
  env.host = vbios.ccb() != nullptr ? host : nullptr;
  env.dp_table = dp_table;
  return env;
}

NvKeplerScripts::NvKeplerScripts(const NvKeplerChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvKeplerVbios& vbios,
                                 const vb::NvVbiosDpTable* dp_table)
    : vga_(bar0, chip.chipset),
      gpio_(bar0, vb::NvVbiosGpioGeneration::Gk104),
      host_(vbios.rom(), vbios.ccb() != nullptr ? *vbios.ccb() : empty_ccb_, nullptr, bar0, time, vb::NvVbiosGpioGeneration::Gk104),
      interpreter_(environment(chip, bar0, time, vbios, vga_, gpio_, &host_, dp_table)) {}

// --- 7.2 step 2 -------------------------------------------------------------------------------------------------------------------------

NvKeplerStatus nvk_devinit(const NvKeplerChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvKeplerVbios& vbios,
                           bool force, NvKeplerDevinitReport* report) {
  *report = NvKeplerDevinitReport{};
  report->forced = force;
  if (bar0.read32(kBoot0) == 0xffffffffu || bar0.read32(vb::kDevinitDone) == 0xffffffffu) [[unlikely]] return S::DeviceLost;

  vb::NvVbiosVga vga(bar0, chip.chipset);
  vb::NvVbiosPreInit pre(bar0, vga);
  // The posted test of the gf100 form and the CRTC unlock (VideoBios section 7 steps 1-2).
  report->state = pre.begin(force);
  if (report->state == vb::NvVbiosPostState::Posted) {
    pre.end();
    report->step = NvKeplerDevinitStep::Posted;
    return S::Ok;
  }
  if (!vbios.loaded()) [[unlikely]] {
    pre.end();
    report->step = NvKeplerDevinitStep::NoImage;
    return S::NoFirmware;
  }
  const vb::NvVbiosInitTable* init = vbios.init();
  if (init == nullptr || !init->script_table.present || init->script_table.value == 0) [[unlikely]] {
    pre.end();
    report->step = NvKeplerDevinitStep::NoInitTable;
    return S::NoFirmware;
  }

  NvKeplerScripts scripts(chip, bar0, time, vbios);
  // Step 3: the boot scripts (script table entries until a 0 pointer, then the private boot script).
  report->boot = scripts.interpreter().run_boot_scripts();
  if (!report->boot.ok()) [[unlikely]] {
    pre.end();
    report->step = NvKeplerDevinitStep::BootScripts;
    return S::BadFirmware;
  }
  // Step 4: script 0 of every DCB output's IED entry, with its OR and link mask.
  const vb::NvVbiosDcb* dcb = vbios.dcb();
  const vb::NvVbiosTokenInfo& tokens = vbios.tokens();
  vb::NvVbiosIedTable ied;
  const bool have_ied = tokens.display_table.present && tokens.display_table.value != 0 &&
                        vb::parse_ied_table(vbios.rom(), tokens.display_table.value, &ied) == T::Ok;
  if (dcb != nullptr && have_ied) {
    report->ran_outputs = true;
    report->outputs = vb::run_ied_post_scripts(scripts.interpreter(), vbios.rom(), *dcb, ied);
    if (!report->outputs.ok()) [[unlikely]] {
      pre.end();
      report->step = NvKeplerDevinitStep::OutputScripts;
      return S::BadFirmware;
    }
  }
  // Step 5.
  pre.end();
  // Every GPIO function back to its default state (VideoBios section 6, "GPIO reset at driver start").
  if (vbios.gpio_table() != nullptr) {
    report->gpio_reset = true;
    report->gpio = scripts.gpio().reset(vbios.rom(), *vbios.gpio_table());
    if (report->gpio != vb::NvVbiosGpioStatus::Ok) [[unlikely]] {
      report->step = NvKeplerDevinitStep::GpioReset;
      return S::BadFirmware;
    }
  }
  report->step = NvKeplerDevinitStep::Done;
  return S::Ok;
}

// --- 7.4 step 3.1 -----------------------------------------------------------------------------------------------------------------------

NvKeplerStatus nvk_ram_init(const NvKeplerChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvKeplerVbios& vbios,
                            NvKeplerRamInitReport* report) {
  *report = NvKeplerRamInitReport{};
  if (!vbios.loaded()) [[unlikely]] return S::NoFirmware;
  const uint32_t delay = bar0.read32(kFbioDelay);
  if (delay == 0xffffffffu) [[unlikely]] return S::DeviceLost;
  report->current = static_cast<uint8_t>((delay >> 4) & 0xf);
  report->type = vbios.memory_type();

  // 3.1.1: the rammap table with a header of at least 0x15 bytes (script list at +0x10, count at +0x14).
  const uint32_t rammap = vbios.perf_pointers().rammap;
  if (rammap == 0) [[unlikely]] {
    report->table = T::Absent;
    return S::NoFirmware;
  }
  vb::NvVbiosRammapHeader header;
  report->table = vb::parse_rammap(vbios.rom(), rammap, &header);
  if (report->table != T::Ok) [[unlikely]] return table_failure(report->table);
  report->rammap = true;
  report->script_count = header.script_count;

  // 3.1.2 and 3.1.3: every script but the current one, selected through 0x10f65c bits 7:4, then the field restored and the closing
  // writes. A header without scripts (shorter than 0x15 bytes) has nothing to run; the closing writes belong to the script run.
  if (header.has_scripts) {
    NvKeplerScripts scripts(chip, bar0, time, vbios);
    report->table = vb::gk104_run_rammap_scripts(vbios.rom(), header, bar0, scripts.interpreter());
    if (report->table != T::Ok) [[unlikely]] {
      report->script = scripts.interpreter().last_result();
      return S::BadFirmware;
    }
    report->scripts = true;
  }

  // 3.1.4: the link-training upload, GDDR5 only.
  switch (report->type) {
    case NvKeplerMemoryType::Ddr3: report->training = NvKeplerTraining::SkippedDdr3; return S::Ok;
    case NvKeplerMemoryType::Other: report->training = NvKeplerTraining::SkippedOtherType; return S::Ok;
    case NvKeplerMemoryType::Unknown: report->training = NvKeplerTraining::SkippedUnknownType; return S::Ok;
    case NvKeplerMemoryType::Gddr5: break;
  }
  const vb::NvVbiosMemoryToken* token = vbios.memory();
  if (token == nullptr) [[unlikely]] {
    report->table = T::Absent;
    return S::NoFirmware;
  }
  report->table = vb::gk104_upload_training(vbios.rom(), *token, vbios.ramcfg().index, bar0);
  if (report->table != T::Ok) [[unlikely]] return table_failure(report->table);
  report->training = NvKeplerTraining::Uploaded;
  return S::Ok;
}

}  // namespace hardware::nv_kepler
