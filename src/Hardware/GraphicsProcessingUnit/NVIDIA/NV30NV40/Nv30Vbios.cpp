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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Vbios.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Gpio.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Registers.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosVga.hpp"

namespace hardware::nv_nv30 {

namespace vb = nv_vbios;

const char* nv30_vbios_status_name(Nv30VbiosStatus status) {
  switch (status) {
    case Nv30VbiosStatus::Ok: return "ok";
    case Nv30VbiosStatus::OutOfMemory: return "VBIOS: out of memory for the shadow";
    case Nv30VbiosStatus::NoImage: return "VBIOS: no source gave an image";
    case Nv30VbiosStatus::BadImage: return "VBIOS: the image chain is not valid";
    case Nv30VbiosStatus::NoDirectory: return "VBIOS: no BIT or BMP directory";
    case Nv30VbiosStatus::DeviceLost: return "VBIOS: device does not answer";
  }
  return "?";
}

const char* nv30_post_status_name(Nv30PostStatus status) {
  switch (status) {
    case Nv30PostStatus::Ok: return "ok";
    case Nv30PostStatus::NoVbios: return "POST: board not posted and no VBIOS image";
    case Nv30PostStatus::NoInitTable: return "POST: board not posted and the VBIOS has no init scripts";
    case Nv30PostStatus::ScriptFailed: return "POST: a VBIOS boot script failed";
  }
  return "?";
}

// ---- The image ----

void Nv30Vbios::clear() {
  loaded_ = false;
  rom_ = vb::NvVbiosRom{};   // before the bytes it views go
  image_.reset();
  source_ = vb::NvVbiosShadowKind::Count;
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
  has_bit_ = has_bmp_ = has_init_ = has_dcb_ = has_ccb_ = has_gpio_ = has_connectors_ = has_memory_ = false;
}

Nv30VbiosStatus Nv30Vbios::load(driver::IRegisterSpace& bar0, const Nv30Chip& chip, const Nv30Identity& identity, const Nv30VbiosSources& sources,
                                const vb::NvVbiosPciIds& pci) {
  clear();
  pll_.chipset = chip.chipset;
  pll_.crystal_khz = identity.crystal_khz;
  if (bar0.read32(reg::kBoot0) == 0xffffffffu) [[unlikely]] return Nv30VbiosStatus::DeviceLost;

  // Two scan-sized buffers while the sources are compared; only the chosen chain is kept, in a buffer of its own length.
  ByteBuffer work(allocator_), best(allocator_);
  if (!work.put_zeros(vb::kShadowScanLimit) || !best.put_zeros(vb::kShadowScanLimit)) [[unlikely]] return Nv30VbiosStatus::OutOfMemory;

  vb::NvVbiosPraminSource pramin(bar0, chip.chipset);
  vb::NvVbiosPromSource prom(bar0, chip.chipset);
  vb::NvVbiosViewSource pci_rom(vb::NvVbiosShadowKind::PciRom, sources.pci_rom);
  vb::NvVbiosViewSource platform(vb::NvVbiosShadowKind::Platform, sources.platform);
  struct NoAcpi final : vb::INvVbiosAcpiRom {
    bool available() override { return false; }
    uint32_t call(uint32_t, ByteView) override { return 0; }
  } no_acpi;
  vb::INvVbiosAcpiRom& acpi = sources.acpi != nullptr ? *sources.acpi : no_acpi;
  vb::NvVbiosAcpiSource acpi_fast(acpi, true);
  vb::NvVbiosAcpiSource acpi_slow(acpi, false);
  vb::INvVbiosRomSource* const list[] = {&pramin, &prom, &acpi_fast, &acpi_slow, &pci_rom, &platform};
  const vb::NvVbiosShadowResult chosen =
      vb::choose_shadow(ArrayView<vb::INvVbiosRomSource* const>(list), work.writable_view(), best.writable_view(), sources.only);
  if (!chosen.found || chosen.image().empty()) [[unlikely]] {
    return bar0.read32(reg::kBoot0) == 0xffffffffu ? Nv30VbiosStatus::DeviceLost : Nv30VbiosStatus::NoImage;
  }
  image_.emplace(allocator_);
  if (!image_.value().append(chosen.image())) [[unlikely]] {
    image_.reset();
    return Nv30VbiosStatus::OutOfMemory;
  }
  source_ = chosen.kind;
  if (rom_.open(image_.value().view()) != vb::NvVbiosRomStatus::Ok) [[unlikely]] {
    clear();
    return Nv30VbiosStatus::BadImage;
  }
  has_bit_ = bit_.open(rom_) == vb::NvVbiosBitStatus::Ok;
  has_bmp_ = bmp_.open(rom_) == vb::NvVbiosBmpStatus::Ok;
  if (!has_bit_ && !has_bmp_) [[unlikely]] {
    clear();
    return Nv30VbiosStatus::NoDirectory;
  }
  parse_tables(chip.chipset, identity.crystal_khz, pci);
  loaded_ = true;
  return Nv30VbiosStatus::Ok;
}

void Nv30Vbios::parse_tables(uint16_t chipset, uint32_t crystal_khz, const vb::NvVbiosPciIds& pci) {
  const vb::NvVbiosBit* b = bit();
  const vb::NvVbiosBmp* m = bmp();
  if (!vb::read_version(rom_, b, m, &version_)) version_ = vb::NvVbiosVersion{};
  has_init_ = vb::read_init_table(rom_, b, m, &init_);
  if (b != nullptr) {
    vb::read_token_info(*b, version_, &tokens_);
    has_memory_ = vb::read_memory_token(*b, &memory_) == vb::NvVbiosTableStatus::Ok;
  }
  if (!vb::read_perf_pointers(b, m, &perf_)) perf_ = vb::NvVbiosPerfPointers{};
  // A missing or broken DCB costs only the outputs and the I2C buses of the scripts.
  has_dcb_ = dcb_.open(rom_, chipset, has_bit_, m, pci) == vb::NvVbiosTableStatus::Ok;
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

bool Nv30Vbios::pll_limits(bool by_type, uint32_t key, vb::NvVbiosPllLimits* out) const {
  vb::NvVbiosPllLimits limits;
  vb::NvVbiosTableStatus status = vb::NvVbiosTableStatus::Absent;
  if (loaded_) status = vb::find_pll_limits(rom_, pll_limits_pointer(), pll_, by_type, key, &limits);
  if (status == vb::NvVbiosTableStatus::Absent && limits.version == 0) {
    if (pll_.chipset == 0 || !vb::fallback_pll_limits(pll_, by_type, key, &limits)) [[unlikely]] return false;
  } else if (status != vb::NvVbiosTableStatus::Ok) [[unlikely]] {
    return false;
  }
  *out = limits;
  return true;
}

// ---- Script host ----

uint32_t nv30_pll_coefficient_register(uint32_t reg) {
  const bool curie_control = reg == kNv30CoreControl || reg == kNv30ShaderControl || reg == kNv30MemoryControl || reg == kNv30Pll4058;
  return curie_control ? reg + 4 : reg;
}

Nv30ScriptHost::Nv30ScriptHost(const Nv30Vbios& vbios, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                               const nv_evo::NvEvoNv04Config& display, vb::INvVbiosFramebuffer* framebuffer)
    : vbios_(vbios),
      bar0_(bar0),
      display_(display),
      framebuffer_(framebuffer),
      i2c_(vbios.rom(), vbios.ccb() != nullptr ? *vbios.ccb() : empty_ccb_, vbios.bmp(), bar0, time, kNv30GpioGeneration) {}

vb::NvVbiosHostStatus Nv30ScriptHost::i2c_transfer(uint8_t bus, uint8_t address, ConstByteView out, ByteView in) {
  if (vbios_.ccb() == nullptr) [[unlikely]] return vb::NvVbiosHostStatus::Unavailable;
  return i2c_.i2c_transfer(bus, address, out, in);
}

vb::NvVbiosHostStatus Nv30ScriptHost::program_pll(bool by_type, uint32_t key, uint32_t khz) {
  vb::NvVbiosPllLimits limits;
  if (!vbios_.pll_limits(by_type, key, &limits)) [[unlikely]] return vb::NvVbiosHostStatus::Failed;
  const uint32_t reg = nv30_pll_coefficient_register(by_type ? limits.reg : key);
  Nv30PllWriter writer(bar0_, display_, vbios_.bios_chip());
  vb::NvVbiosPllCoefficients c;
  if (vb::pll_calc_nv04(limits, vbios_.pll_context(), writer.single_register(), khz, &c) == 0) [[unlikely]] {
    return vb::NvVbiosHostStatus::Failed;
  }
  const bool mpll = reg == kNv30MemoryCoefficients;
  if (writer.write(reg, c, mpll ? &limits : nullptr) != Nv30Status::Ok) [[unlikely]] return vb::NvVbiosHostStatus::Failed;
  ++plls_;
  return vb::NvVbiosHostStatus::Ok;
}

// ---- POST ----

Nv30PostStatus nv30_post(const Nv30Chip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time, const Nv30Vbios& vbios,
                         const nv_evo::NvEvoNv04Config& display, vb::INvVbiosFramebuffer* framebuffer, bool posted, bool force_post,
                         Nv30PostReport* report) {
  *report = Nv30PostReport{};
  if (posted && !force_post) return Nv30PostStatus::Ok;
  if (!vbios.loaded()) [[unlikely]] return Nv30PostStatus::NoVbios;
  const vb::NvVbiosInitTable* init = vbios.init();
  if (init == nullptr || !init->script_table.present || init->script_table.value == 0) [[unlikely]] return Nv30PostStatus::NoInitTable;

  vb::NvVbiosVga vga(bar0, chip.chipset);
  vb::NvVbiosGpio gpio(bar0, kNv30GpioGeneration);
  Nv30ScriptHost host(vbios, bar0, time, display, framebuffer);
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
  env.gpio = &gpio;
  env.pll = &vbios.pll_context();
  env.pll_limits_pointer = vbios.pll_limits_pointer();
  env.memory = vbios.memory();
  env.host = &host;
  vb::NvVbiosScriptInterpreter interpreter(env);
  report->ran_scripts = true;
  report->boot = interpreter.run_boot_scripts();
  report->plls = host.plls_programmed();
  return report->boot.ok() ? Nv30PostStatus::Ok : Nv30PostStatus::ScriptFailed;
}

}  // namespace hardware::nv_nv30
