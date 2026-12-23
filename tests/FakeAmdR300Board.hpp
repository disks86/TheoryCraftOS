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

// A whole R300-R500 / RS4xx-RS7xx board for the device and registry tests, written from docs/Hardware/AMD/R300.md (not from the
// driver): configuration space with sized BARs, the MSI capability and an expansion ROM holding a video BIOS (FakeAmdR300Pci), BAR 2
// as a register model with the index/data spaces of the family (FakeAmdR300Spaces), the CP executing ring and indirect buffers
// (FakeAmdR300Cp) with GPU addresses translated the way the chip does it (video memory through the aperture, the GTT window through the
// GART table the driver wrote, decoded per table kind as 9.3-9.5 give the entries), GEN_INT_STATUS as write-one-to-clear with the CP's
// software-interrupt fire raising the message line (14.1/14.2, 10.6), the time source, the DMA arena, the interrupt lines, the
// firmware folder, and a register mapper that hands out the aperture and the ROM window. The board lends BAR 2 through
// IRegisterSpaceSource, so the unit is driven through the registry exactly as on the machine.
#pragma once
#include <stdint.h>
#include <string.h>
#include <atomic>
#include <functional>
#include <utility>
#include <map>
#include <mutex>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdR300Chip.hpp"
#include "FakeAmdR300Cp.hpp"
#include "FakeAmdR300Pci.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Device.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

inline FakeMc fake_mc_of(const hardware::amd_r300::AmdR300Chip& chip) {
  using hardware::amd_r300::McSpace;
  switch (chip.mc_space()) {
    case McSpace::R420: return FakeMc::R420;
    case McSpace::Rv515: return FakeMc::Rv515;
    case McSpace::Rs600: return FakeMc::Rs600;
    case McSpace::Rs400: return FakeMc::Rs400;
    case McSpace::Rs690: return FakeMc::Rs690;
    case McSpace::Mmio: return FakeMc::None;
  }
  return FakeMc::None;
}

// A ROM image made whole for the expansion-ROM path (PCI Local Bus specification 6.3.1): padded to 512-byte units, the PCI data
// structure's vendor, device, length and last-image indicator filled in.
inline std::vector<uint8_t> finish_rom(std::vector<uint8_t> image, uint16_t device) {
  image.resize((image.size() + 511) & ~size_t{511}, 0);
  const uint32_t pcir = image.at(0x18) | uint32_t{image.at(0x19)} << 8;
  image.at(pcir + 4) = 0x02, image.at(pcir + 5) = 0x10;   // vendor 0x1002
  image.at(pcir + 6) = static_cast<uint8_t>(device), image.at(pcir + 7) = static_cast<uint8_t>(device >> 8);
  const uint32_t units = static_cast<uint32_t>(image.size() / 512);
  image.at(pcir + 0x10) = static_cast<uint8_t>(units), image.at(pcir + 0x11) = static_cast<uint8_t>(units >> 8);
  image.at(pcir + 0x15) = 0x80;
  image.at(2) = static_cast<uint8_t>(units);
  return image;
}

class FakeAmdR300Board final : public hardware::driver::IRegisterSpaceSource, public hardware::IRegisterMapper {
 public:
  static constexpr uint32_t kMmioBase = 0xFE000000u, kApertureBase = 0xD0000000u, kRomBase = 0xFE100000u, kRomBytes = 0x20000;
  static constexpr uint32_t kSwIntStatus = 1u << 25, kSwIntFire = 1u << 26;

  struct Config {
    uint16_t device = 0x4E44;
    bool pcie = false;
    bool agp = false;
    bool msi = true;
    uint32_t vram_bytes = 32u << 20;
    bool posted = true;
    std::vector<uint8_t> rom;          // the expansion ROM image (empty: no ROM)
  };

 private:
  Config config_;                            // (first: the members below are built from them)
  hardware::amd_r300::AmdR300Chip chip_;

 public:

  explicit FakeAmdR300Board(const Config& config)
      : config_(config),
        chip_(identify(config)),
        mmio("bar2", 0x10000),
        spaces(mmio, fake_mc_of(chip_), chip_.pcie_index_mask()),
        cp(mmio, [this](uint64_t gpu, uint64_t bytes) { return translate(gpu, bytes); }),
        pci(config.device),
        arena(96ull << 20),
        aperture_(config.vram_bytes + 4096, 0),
        firmware_images_{{"radeon/R300_cp.bin", microcode_view()}, {"radeon/R420_cp.bin", microcode_view()},
                         {"radeon/RS600_cp.bin", microcode_view()}, {"radeon/RS690_cp.bin", microcode_view()},
                         {"radeon/R520_cp.bin", microcode_view()}},
        firmware(ArrayView<const hardware::driver::MemoryFirmwareSource::Image>(firmware_images_, 5)) {
    pci.set_sized_bar(0, kApertureBase, config.vram_bytes, true);
    pci.set_sized_bar(2, kMmioBase, 0x10000, false);
    pci.set_dword(0x2C, 0x00011002);
    pci.set_dword(0x04, 0x0003);   // memory and I/O decode on, as the firmware leaves a card
    if (config.agp) pci.add_capability(0x02, 0x58);
    if (config.pcie) pci.add_capability(0x10, 0x60);
    if (config.msi) pci.add_capability(0x05, 0x80);
    if (!config.rom.empty()) {
      rom_ = config.rom;
      rom_.resize(kRomBytes, 0xFF);
      pci.set_rom(kRomBase, kRomBytes);
    }
    // Idle engine, idle MC, a posted card, memory sizes (5, 6.5, 9.1).
    mmio.poke(0x00E0, 1u << 16);
    mmio.poke(0x0E40, 64);
    mmio.poke(0x0150, 0x14);
    mmio.poke(0x00F8, config.vram_bytes);
    mmio.poke(0x0108, config.vram_bytes);
    mmio.poke(0x402C, 0x1000);           // GB_PIPE_SELECT: two pipes on the R420 way of counting
    if (config.posted) {
      mmio.poke(0x0050, 1u << 25);       // CRTC_GEN_CNTL: CRTC on
      mmio.poke(0x6080, 1);              // D1CRTC_CONTROL: on
    }
    mmio.define(0x60A4).on_read([this](uint64_t) -> uint64_t { return ++frames_; });   // D1 frame counter moves
    mmio.define(0x68A4).on_read([this](uint64_t) -> uint64_t { return ++frames_; });
    // The MC idle status of the indirect spaces.
    if (!chip_.mc_status_in_mmio()) spaces.set_mc(chip_.mc_status_register(), chip_.mc_idle_mask());
    // The RS690 frame buffer base (MC 0x100) and RS600 (MC 0x04): at 0x40000000 (the BIOS's choice, kept by 9.1).
    if (chip_.group() == hardware::amd_r300::Group::Rs690) spaces.set_mc(0x100, 0x4000);
    if (chip_.group() == hardware::amd_r300::Group::Rs600) spaces.set_mc(0x04, 0x4000);
    // RS400/RS480: NB_TOM gives the frame buffer as [0x30000000, 0x30000000 + size) (9.1 step 3).
    if (chip_.group() == hardware::amd_r300::Group::Rs400) mmio.poke(0x015C, ((0x3000u + (config.vram_bytes >> 16) - 1) << 16) | 0x3000u);
    // Chipset GART TLB invalidate finishes at once (9.5).
    spaces.on_mc_read([](uint32_t reg, uint32_t value) { return reg == 0x2E ? value & ~1u : value; });
    // GEN_INT_STATUS: write-one-to-clear; the CP's SW_INT_FIRE sets the software interrupt when it is enabled, and raises the line.
    mmio.define(0x0044).write_one_to_clear();
    cp.on_register_write([this](uint32_t reg, uint32_t value) {
      if (reg != 0x0044) return false;
      if ((value & kSwIntFire) != 0) {
        ++software_interrupts_;
        if ((mmio.peek(0x0040) & kSwIntStatus) != 0) {
          mmio.poke_bits(0x0044, kSwIntStatus);
          raise();
        }
      }
      return true;
    });
    pci.on_write([this](uint16_t offset, uint32_t value) {
      if (offset >= 0x80 && offset < 0x98) msi_writes_.fetch_add(1);
      (void)value;
    });
  }

  // The device whose GART table the translation reads.
  void attach(hardware::amd_r300::AmdR300Device* device) { device_ = device; }
  // Or where to find it while it is being built (an instance made by the registry starts its device before the test sees it).
  void resolve_with(std::function<hardware::amd_r300::AmdR300Device*()> resolver) { resolver_ = std::move(resolver); }
  const hardware::amd_r300::AmdR300Chip& chip() const { return chip_; }
  hardware::PciDeviceInfo info() const {
    hardware::PciDeviceInfo out;
    (void)pci.pci_device(0, &out);
    return out;
  }

  hardware::driver::DriverServices services() {
    hardware::driver::DriverServices s;
    s.allocator = &arena;
    s.time = &time;
    s.pci = &pci;
    s.register_spaces = this;
    s.registers = this;
    s.interrupts = &lines;
    s.firmware = &firmware;
    return s;
  }

  // A device environment like the instance builds, for the device tests.
  hardware::amd_r300::DeviceEnvironment environment(hardware::amd_radeon::IAmdRadeonBiosSources* sources) {
    hardware::amd_r300::DeviceEnvironment e;
    e.allocator = &arena;
    e.mmio = &mmio;
    e.time = &time;
    e.pci = &pci;
    e.function = info().address;
    e.bar0_base = kApertureBase;
    e.bar0_bytes = config_.vram_bytes;
    e.aperture = ByteView(aperture_.data(), config_.vram_bytes);
    e.firmware = &firmware;
    e.interrupts = &lines;
    e.bios_sources = sources;
    e.options.gart_bytes = 32ull << 20;
    e.options.msi_destination = Optional<uint64_t>(uint64_t{0});
    return e;
  }

  // The device raises its message line (when one is attached; a polled device sees the status on its next poll).
  void raise() {
    hardware::amd_r300::AmdR300Device* device = current();
    if (device && device->interrupt_attached()) lines.raise(device->interrupt_line());
  }

  // --- IRegisterSpaceSource
  hardware::driver::IRegisterSpace* open(uint64_t physical, uint64_t bytes) override {
    ++opens_;
    if (refuse_open_) return nullptr;
    return physical == kMmioBase && bytes <= 0x10000 ? &mmio : nullptr;
  }
  // --- IRegisterMapper: the aperture and the ROM window are plain memory of the board.
  bool map_registers(uint64_t physical, uint64_t length, hardware::MmioRegion* region) override {
    if (physical == kApertureBase && length <= config_.vram_bytes && !refuse_aperture_) {
      *region = hardware::MmioRegion(reinterpret_cast<uint64_t>(aperture_.data()), length);
      return true;
    }
    if (physical == kRomBase && !rom_.empty() && length <= rom_.size() && pci.rom_decoding()) {
      *region = hardware::MmioRegion(reinterpret_cast<uint64_t>(rom_.data()), length);
      return true;
    }
    return false;
  }

  void refuse_open(bool refuse) { refuse_open_ = refuse; }
  void refuse_aperture(bool refuse) { refuse_aperture_ = refuse; }
  uint32_t opens() const { return opens_; }
  uint32_t software_interrupts() const { return software_interrupts_; }
  uint32_t msi_writes() const { return msi_writes_.load(); }
  uint32_t faults() const { return faults_; }
  ByteView aperture() { return ByteView(aperture_.data(), config_.vram_bytes); }

  // GPU address to board memory, as the chip resolves it: the frame buffer through the aperture, the GTT window page by page through
  // the table the driver wrote (a range must be contiguous in the system memory behind it). nullptr: a fault.
  uint8_t* translate(uint64_t gpu, uint64_t bytes) {
    hardware::amd_r300::AmdR300Device* device = current();
    if (!device || bytes == 0) return fault();
    const hardware::amd_r300::AddressLayout& layout = device->layout();
    if (gpu >= layout.vram_start && gpu - layout.vram_start < config_.vram_bytes && bytes <= config_.vram_bytes - (gpu - layout.vram_start)) {
      return aperture_.data() + (gpu - layout.vram_start);
    }
    const hardware::amd_r300::AmdR300Gart* gart = device->gart();
    if (!gart || !gart->enabled() || gpu < layout.gtt_start || gpu > layout.gtt_end || bytes > layout.gtt_end - gpu + 1) return fault();
    const uint64_t first = (gpu - layout.gtt_start) / 4096, last = (gpu - layout.gtt_start + bytes - 1) / 4096;
    uint64_t base = 0;
    for (uint64_t page = first; page <= last; ++page) {
      uint64_t address = 0;
      if (!decode(gart->kind(), gart->read_entry(static_cast<uint32_t>(page)), &address)) return fault();
      if (page == first) base = address;
      else if (address != base + (page - first) * 4096) return fault();
    }
    return reinterpret_cast<uint8_t*>(base) + ((gpu - layout.gtt_start) & 4095);
  }

  RegisterModel mmio;
  FakeAmdR300Spaces spaces;
  FakeAmdR300Cp cp;
  FakeAmdR300Pci pci;
  FakeDriverTime time;
  DmaArena arena;
  FakeInterruptLines lines;

 private:
  static hardware::amd_r300::AmdR300Chip identify(const Config& config) {
    hardware::amd_r300::BusFacts bus;
    bus.pcie_capability = config.pcie;
    bus.agp_capability = config.agp;
    bus.subsystem_vendor = 0x1002, bus.subsystem_device = 0x0001;
    hardware::amd_r300::AmdR300Chip chip;
    (void)hardware::amd_r300::AmdR300Chip::identify(config.device, bus, &chip);
    return chip;
  }
  // The entry formats of 9.3 (PCI: a 32-bit bus address), 9.4 (PCIE: address bits 39:32 in 31:24, 31:12 in 23:4, read bit 3),
  // 9.5 (chipset: 31:12 in place, 39:32 in 11:4, read bit 3; RS600: 64-bit, valid bit 0).
  static bool decode(hardware::amd_r300::GartKind kind, uint64_t entry, uint64_t* address) {
    using hardware::amd_r300::GartKind;
    switch (kind) {
      case GartKind::Pci: *address = entry & 0xFFFFF000u; return *address != 0;
      case GartKind::Pcie: *address = ((entry & 0x00FFFFF0u) << 8) | (((entry >> 24) & 0xFF) << 32); return (entry & 8u) != 0;
      case GartKind::Chipset: *address = (entry & 0xFFFFF000u) | (((entry >> 4) & 0xFF) << 32); return (entry & 8u) != 0;
      case GartKind::Rs600: *address = entry & 0xFFFFFFFFFF000ull; return (entry & 1u) != 0;
      case GartKind::Agp: return false;
    }
    return false;
  }
  hardware::amd_r300::AmdR300Device* current() const {
    if (device_) return device_;
    return resolver_ ? resolver_() : nullptr;
  }
  uint8_t* fault() {
    ++faults_;
    return nullptr;
  }
  static ConstByteView microcode_view() {
    static const uint8_t kMicrocode[16] = {0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x04};
    return ConstByteView(kMicrocode, sizeof(kMicrocode));
  }

  std::vector<uint8_t> aperture_;
  std::vector<uint8_t> rom_;
  hardware::driver::MemoryFirmwareSource::Image firmware_images_[5];

 public:
  hardware::driver::MemoryFirmwareSource firmware;

 private:
  hardware::amd_r300::AmdR300Device* device_ = nullptr;
  std::function<hardware::amd_r300::AmdR300Device*()> resolver_;
  uint32_t frames_ = 0;
  uint32_t opens_ = 0;
  uint32_t faults_ = 0;
  uint32_t software_interrupts_ = 0;
  std::atomic<uint32_t> msi_writes_{0};
  bool refuse_open_ = false, refuse_aperture_ = false;
};

}  // namespace drivertest
