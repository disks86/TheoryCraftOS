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

// The driver instance of an Evergreen / Northern Islands / Trinity GPU (docs/Hardware/AMD/EvergreenNorthernIslands.md 18, steps 1 - 2):
// one PCI pattern per device ID of section 1.2, the BARs mapped, the ATOM BIOS found (RadeonKmsCore's AmdRadeonBios over the expansion
// ROM and, on IGPs, the aperture) and run for the post, then AmdEvergreenDevice's bring-up. The instance offers the probe interface
// (chip, VRAM, temperature) while the device runs; display, rendering and video are later checklist items (status file).
#pragma once
#include <stdint.h>
#include "Hardware/Bus/Pci/PciMsi.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenPci.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonBios.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuProbe.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/FixedString.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_evergreen {

inline constexpr uint16_t kAmdVendorId = 0x1002;
// 4: the register aperture the driver uses.
inline constexpr uint64_t kRegisterApertureBytes = 128u << 10;
// How much of the expansion ROM is copied: an image's length is a byte of 512-byte units (at most 255 * 512 bytes, PCI firmware
// specification), so 128 KiB holds any one image.
inline constexpr uint64_t kRomReadBytes = 128u << 10;
// The ATOM FirmwareInfo data table (index 4 of the master data table) and the fields read from it, 10 kHz units.
inline constexpr uint32_t kAtomFirmwareInfoTable = 4;
inline constexpr uint16_t kFirmwareInfoDefaultSclk = 0x08, kFirmwareInfoDefaultMclk = 0x0C, kFirmwareInfoReferenceClock = 0x52;

// The machine side of the bring-up: the ATOM BIOS (found through the BIOS sources, then interpreted) and the PCI command register.
class AmdEvergreenPlatform final : public IAmdEvergreenPlatform, public amd_radeon::IAmdRadeonBiosSources {
 public:
  AmdEvergreenPlatform(allocators::IAllocator& allocator, amd_radeon::AmdRadeonRegisterAccess& access, AmdEvergreenPciFunction& pci,
                       IRegisterMapper* mapper, PciBarInfo vram_bar);

  // IAmdEvergreenPlatform. The BIOS is looked for once, at the first call.
  bool has_atom_bios() override;
  bool asic_init() override;
  ClockInfo clock_info() override;
  bool set_bus_master(bool on) override { return pci_.set_bus_master(on); }
  // ComputeMemoryEnginePLL through RadeonKmsCore's runner over the interpreter (x86-64 only, as the interpreter; null elsewhere).
  IAmdEvergreenEnginePll* engine_pll() override { return engine_pll_.get(); }
  // The image found by has_atom_bios (empty without one) and the runner of its command tables (null where the interpreter is not linked).
  ConstByteView bios_image() override { return has_atom_bios() ? ConstByteView(image_.view()) : ConstByteView(); }
  amd_radeon::IAmdRadeonAtomRunner* atom_runner() override { return has_atom_bios() ? runner_.get() : nullptr; }

  // IAmdRadeonBiosSources. ATRM and VFCT are ACPI objects this unit's bind context does not reach (status file, open gaps).
  bool atrm(ByteBuffer& out) override { (void)out; return false; }
  bool vfct(ByteBuffer& out) override { (void)out; return false; }
  bool expansion_rom(ByteBuffer& out) override;
  bool platform_rom(ByteBuffer& out) override { (void)out; return false; }
  bool read_aperture(ByteView out) override;

  amd_radeon::BiosSource bios_source() const { return bios_.source; }
  uint32_t asic_init_calls() const { return asic_inits_; }

 private:
  [[nodiscard]] bool copy_region(uint64_t physical, uint64_t bytes, ByteBuffer& out);

  [[maybe_unused]] allocators::IAllocator& allocator_;   // the interpreter's (x86-64 only, see has_atom_bios)
  amd_radeon::AmdRadeonRegisterAccess& access_;
  AmdEvergreenPciFunction& pci_;
  IRegisterMapper* mapper_;
  PciBarInfo vram_bar_;
  bool looked_ = false;
  amd_radeon::BiosResult bios_;
  ByteBuffer image_;
  amd_radeon::AmdRadeonAtomHost atom_host_;
  UniquePointer<AtomBios> atom_;
  UniquePointer<amd_radeon::AmdRadeonAtomRunner> runner_;
  UniquePointer<AmdEvergreenAtomEnginePll> engine_pll_;
  uint32_t asic_inits_ = 0;
};

class AmdEvergreenInstance final : public driver::IDriverInstance, public IGpuProbe {
 public:
  AmdEvergreenInstance(const driver::DriverBindContext& context, const AmdEvergreenChip& chip);
  ~AmdEvergreenInstance();
  AmdEvergreenInstance(const AmdEvergreenInstance&) = delete;
  AmdEvergreenInstance& operator=(const AmdEvergreenInstance&) = delete;

  const char* name() const override { return name_.c_str(); }
  const char* status() const override;
  bool start() override;
  void stop() override;
  bool suspend() override;
  bool resume() override;
  IGpuProbe* probe() override { return started_ ? this : nullptr; }

  uint64_t vram_bytes() const override { return device_ ? device_->vram_bytes() : 0; }
  int32_t temperature_millicelsius() override;

  AmdEvergreenDevice* device() { return device_.get(); }
  AmdEvergreenPlatform* platform() { return platform_.get(); }
  // The interrupt-message id (x86 APIC id) the MSI is sent to; by default the boot core's (kernel::core_hardware_id(0)). For tests,
  // whose host has no APIC ids.
  void set_message_destination(uint64_t apic_id) { destination_ = Optional<uint64_t>(apic_id); }
#if defined(__x86_64__)
  bool msi_enabled() const { return msi_ && msi_->enabled(); }
#else
  bool msi_enabled() const { return false; }
#endif

 private:
  [[nodiscard]] bool fail(const char* status);
  void release();
  // 4, 14: the one interrupt as a message (RadeonKmsCore.md 14: every chip of this unit may use MSI: PCIe, and the IGPs are Palm or
  // later). True with `setup` given the line; false (polling) when the platform has no message lines or the function no MSI.
  bool setup_message_interrupt(AmdEvergreenDeviceSetup& setup);

  driver::DriverBindContext context_;
  AmdEvergreenChip chip_;
  FixedString<64> name_;
  const char* status_ = "not started";
  bool started_ = false;
  UniquePointer<AmdEvergreenPciFunction> pci_;
  driver::MmioRegisterSpace mmio_storage_;
  driver::IRegisterSpace* mmio_ = nullptr;
  UniquePointer<amd_radeon::AmdRadeonRegisterAccess> access_;
  UniquePointer<AmdEvergreenPlatform> platform_;
  UniquePointer<AmdEvergreenDevice> device_;
  Optional<uint64_t> destination_;
  [[maybe_unused]] Optional<driver::IInterruptLines::MessageLine> message_;   // kept across starts: the platform's message lines are not given back
#if defined(__x86_64__)
  UniquePointer<PciMsi> msi_;   // PciMsi.cpp is linked into the x86-64 image only (the other images have no message lines)
#endif
  bool dma_claimed_ = false;
};

UniquePointer<driver::IDriverInstance> create_amd_evergreen(const driver::DriverBindContext& context);
void register_amd_evergreen(driver::DriverRegistry& registry);

}  // namespace hardware::amd_evergreen
