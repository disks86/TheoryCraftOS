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

#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300DeviceScreen.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomPanel.hpp"

namespace hardware::amd_r300 {

namespace ar = hardware::amd_radeon;
namespace aa = hardware::amd_atom;

AmdR300VramScanout::~AmdR300VramScanout() {
  for (GpuBuffer& slot : slots_) buffers_.destroy(slot);
}

bool AmdR300VramScanout::allocate(uint64_t bytes, Block* out) {
  *out = Block();
  for (uint32_t i = 0; i < kSlots; ++i) {
    GpuBuffer& slot = slots_[i];
    if (slot.live()) continue;
    // A scan-out surface is page aligned (and so 256-byte aligned for the AVIVO surface registers).
    if (buffers_.create(Domain::Vram, bytes, 4096, &slot) != BufferStatus::Ok) return false;   // full: the caller reports it
    if (slot.cpu.size() < bytes) [[unlikely]] {
      buffers_.destroy(slot);   // beyond the visible aperture: the CPU cannot draw in it
      return false;
    }
    out->gpu_address = slot.gpu_address;
    out->cpu = slot.cpu;
    out->token = i + 1;
    return true;
  }
  return false;
}

void AmdR300VramScanout::release(Block& block) {
  if (block.token == 0 || block.token > kSlots) [[unlikely]] return;
  buffers_.destroy(slots_[block.token - 1]);
  block = Block();
}

bool build_screen_connectors(AmdR300Device& device, ScreenConnectors* out, ScreenBiosFacts* facts) {
  *out = ScreenConnectors();
  *facts = ScreenBiosFacts();
  AmdR300Bios& bios = device.bios();
  const AmdR300Chip& chip = device.chip();
  if (!bios.atom()) {
    if (chip.avivo()) [[unlikely]] return false;   // AVIVO parts run only with an AtomBIOS (7.1 step 5)
    ar::CombiosConnectors table;
    if (!bios.combios_connectors(ar::BoardIdentity{}, &table)) [[unlikely]] return false;
    // Combios 5.3: the panel record, else what the firmware left in the registers (a board with an LVDS connector).
    bool has_lvds = false;
    for (uint32_t i = 0; i < table.count && i < ar::CombiosConnectors::kMax; ++i) has_lvds |= table.items[i].kind == ar::ConnectorKind::Lvds;
    const ar::AmdRadeonCombios* combios = bios.combios();
    if (has_lvds) {
      if (combios == nullptr || combios->panel(&facts->panel) != ar::CombiosStatus::Ok) {
        ar::AmdRadeonCombios::panel_from_registers(device.access().radeon(), &facts->panel);
      }
      facts->has_panel = facts->panel.width != 0 && facts->panel.height != 0;
      facts->native_width = facts->panel.width, facts->native_height = facts->panel.height;
    }
    facts->source = ConnectorSource::Combios;
    return build_combios_connectors(chip, table, facts->native_width, facts->native_height, out);
  }
  const aa::AmdAtomImage* image = bios.atom_image();
  if (image == nullptr) [[unlikely]] return false;
  aa::AtomLegacyLcd lcd;
  if (aa::read_legacy_lcd(*image, &lcd) == aa::AtomError::None) facts->native_width = lcd.native.hdisplay, facts->native_height = lcd.native.vdisplay;
  // AtomBios.md 12.2: the object table first (routers, encoders and HPD records), SupportedDevicesInfo as the fallback.
  UniquePointer<aa::AtomDisplayPaths> paths = UniquePointer<aa::AtomDisplayPaths>::make(device.allocator());
  if (!paths) [[unlikely]] return false;
  if (aa::read_display_paths(*image, paths.get()) == aa::AtomError::None) {
    aa::AtomBoardId board;
    board.device = chip.device_id();
    board.subsystem_vendor = chip.bus_facts().subsystem_vendor;
    board.subsystem_device = chip.bus_facts().subsystem_device;
    aa::apply_connector_quirks(board, paths.get());
    if (build_atom_path_connectors(chip, *image, *paths, facts->native_width, facts->native_height, out)) {
      facts->source = ConnectorSource::ObjectTable;
      return true;
    }
  }
  aa::AtomBoardConnectors board;
  if (bios.atom_connectors(&board) != aa::AtomError::None) [[unlikely]] return false;
  facts->source = ConnectorSource::SupportedDevices;
  return build_atom_device_connectors(chip, *image, board, facts->native_width, facts->native_height, out);
}

BandwidthInputs screen_bandwidth(AmdR300Device& device) {
  BandwidthInputs b;
  b.priority = DisplayPriority::Auto;
  b.sclk_10khz = device.clocks().default_sclk;
  b.mclk_10khz = device.clocks().default_mclk;
  b.vram_width_bits = device.memory().bus_width_bits;
  b.ddr = true;       // every chip of these families has DDR memory, the IGPs included (R300.Bandwidth.md; status file)
  b.agp_mode = 0;     // AGP is not driven (status file): the GART is PCI or PCIE
  IgpSystemInfo info;
  bool sideport = false;
  if (device.bios().igp_system_info(&info, &sideport)) {
    b.sideport = sideport;
    b.igp = igp_bandwidth(info, device.clocks().default_mclk);
  }
  return b;
}

AmdR300DeviceScreen::AmdR300DeviceScreen(AmdR300Device& device)
    : device_(device), memory_(device.buffers()), i2c_device_(device.access().radeon(), nullptr, nullptr), combios_i2c_(i2c_device_, false),
      bios_edid_(device.allocator()) {}

AmdR300DeviceScreen::~AmdR300DeviceScreen() { stop(); }

ScreenStatus AmdR300DeviceScreen::start() {
  if (lit()) return status_ = ScreenStatus::Ok;
  if (!device_.running()) [[unlikely]] return status_ = ScreenStatus::NotStarted;
  ScreenEnvironment env;
  env.allocator = &device_.allocator();
  env.access = &device_.access();
  env.irq = &device_.irq();
  env.audio = device_.audio().present() ? &device_.audio() : nullptr;
  env.memory = &memory_;
  AmdR300Bios& bios = device_.bios();
  env.atom = bios.atom();
  env.runner = bios.atom_runner();
  env.atom_image = bios.atom_image();
  env.clocks = device_.clocks();
  env.vram_start = device_.layout().vram_start;
  env.bandwidth = screen_bandwidth(device_);
  ScreenBiosFacts facts;
  if (!build_screen_connectors(device_, &env.connectors, &facts)) [[unlikely]] return status_ = ScreenStatus::NoConnectors;
  // The hard-coded EDID: COMBIOS section 12, or the ATOM LCD record's fake EDID.
  bios_edid_.clear();
  const ar::AmdRadeonCombios* combios = bios.combios();
  ConstByteView edid;
  if (combios != nullptr && combios->hardcoded_edid(&edid) == ar::CombiosStatus::Ok) {
    if (!bios_edid_.append(edid)) [[unlikely]] return status_ = ScreenStatus::NoMemory;
  } else if (env.atom_image != nullptr) {
    aa::AtomLegacyLcd lcd;
    if (aa::read_legacy_lcd(*env.atom_image, &lcd) == aa::AtomError::None && lcd.records.has_fake_edid) {
      ConstByteView fake;
      if (env.atom_image->bytes().try_subview(lcd.records.fake_edid_offset, lcd.records.fake_edid_bytes, &fake) &&
          !bios_edid_.append(fake)) [[unlikely]] {
        return status_ = ScreenStatus::NoMemory;
      }
    }
  }
  env.bios_edid = bios_edid_.view();
  if (!device_.chip().avivo()) {
    if (combios != nullptr && !scripts_) {
      scripts_ = UniquePointer<ar::AmdRadeonCombiosScripts>::make(device_.allocator(), *combios, device_.access().radeon(), &combios_i2c_);
    }
    env.legacy = screen_legacy_config(device_.chip(), combios, scripts_.get(), facts.has_panel, facts.panel);
  }
  screen_ = UniquePointer<AmdR300Screen>::make(device_.allocator(), device_.chip(), env);
  if (!screen_) [[unlikely]] return status_ = ScreenStatus::NoMemory;
  status_ = screen_->start();
  return status_;
}

void AmdR300DeviceScreen::stop() {
  if (screen_) screen_->shutdown();
  screen_ = UniquePointer<AmdR300Screen>();
  status_ = ScreenStatus::NotStarted;
}

void AmdR300DeviceScreen::suspend() {
  // The output off; the frame buffer's memory goes with the device's buffers (7.7), so the screen is built again on resume.
  stop();
}

ScreenStatus AmdR300DeviceScreen::resume() { return start(); }

}  // namespace hardware::amd_r300
