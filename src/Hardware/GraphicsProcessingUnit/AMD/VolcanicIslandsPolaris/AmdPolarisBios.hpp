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
// The video BIOS of a GFX8 board (docs/Hardware/AMD/VolcanicIslandsPolaris.md 7.0 steps 2 and 3, 16.1, 18 item 2), through the AtomBios
// unit: the ROM read with the ROM disabled (7.0 step 2, AmdPolarisEarly) sized by its own header, the image opened, the GFX info counts
// that the Polaris and VegaM constants come from (1.4), the FB scratch plan, the post test and ASIC_Init (AtomBios.md 7.4 to 7.6: the
// legacy form for these legacy ATOM images, the v2.1 form should an image be atomfirmware), the posting after a whole-device reset, and
// the two voltage-regulator writes of the Polaris 10 boards of 16.1 through the BIOS's hardware-assisted I2C.
//
// The interpreter reaches the chip through AmdPolarisAtomHost: MMIO by dword index (the SMC and other indirect spaces are reached by the
// tables through those registers themselves), the PCI configuration space of the function, and no PLL or MC operand space (amdgpu gives
// the interpreter none on any chip).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomInterpreter.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomPost.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisAccess.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_polaris {

// The largest ROM read (a PCI expansion ROM's x86 image is at most 255 * 512 bytes; GFX8 boards ship 64 to 128 KiB).
inline constexpr uint32_t kRomMaxBytes = 255 * 512;
inline constexpr uint32_t kRomHeaderBytes = 512;

class AmdPolarisAtomHost final : public amd_atom::IAmdAtomHost {
 public:
  // `pci` may be null: configuration accesses then fail (counted by the interpreter).
  AmdPolarisAtomHost(AmdPolarisAccess& access, const IPciBus* pci, PciAddress function) : access_(access), pci_(pci), function_(function) {}
  uint32_t read_register(uint32_t index) override { return access_.read(index); }
  void write_register(uint32_t index, uint32_t value) override { access_.write(index, value); }
  bool read_pll(uint8_t, uint32_t* value) override {
    *value = 0;
    return false;
  }
  bool write_pll(uint8_t, uint32_t) override { return false; }
  bool read_mc(uint8_t, uint32_t* value) override {
    *value = 0;
    return false;
  }
  bool write_mc(uint8_t, uint32_t) override { return false; }
  bool read_config(uint32_t offset, uint8_t bytes, uint32_t* value) override;
  bool write_config(uint32_t offset, uint8_t bytes, uint32_t value) override;

 private:
  AmdPolarisAccess& access_;
  const IPciBus* pci_;
  PciAddress function_;
};

enum class BiosStatus : uint8_t {
  Done,
  NotPresent,     // an APU (the image comes from ACPI, which the unit does not read) or a ROM without the 0x55AA signature
  BadImage,       // the AtomBios unit refused the image
  NoGfxInfo,      // the GFX info table is missing or has a zero count
  ScratchFailed,  // the FB scratch plan or the interpreter's memory
  PostFailed,     // ASIC_Init failed (the run is kept)
  I2cFailed,      // a regulator write's table failed
};
const char* bios_status_name(BiosStatus status);

class AmdPolarisBios {
 public:
  AmdPolarisBios(allocators::IAllocator& allocator, AmdPolarisAccess& access, driver::ITimeSource& time, const IPciBus* pci, PciAddress function);
  AmdPolarisBios(const AmdPolarisBios&) = delete;
  AmdPolarisBios& operator=(const AmdPolarisBios&) = delete;

  // 7.0 step 2 on a discrete part: the first 512 bytes for the size, then the whole image, both with the ROM disabled again afterwards;
  // the image opened and the interpreter set up with the 7.5 scratch plan (amdgpu's legacy scratch base 0x5C9). NotPresent on an APU.
  [[nodiscard]] BiosStatus fetch();
  // An image given by the caller (an APU's from ACPI, or a test's), copied, then opened as fetch() does.
  [[nodiscard]] BiosStatus use_image(ConstByteView image);
  bool ready() const { return interpreter_.has_value() && interpreter_.value().ready(); }

  // 1.4: the six engine counts of the GFX info table.
  [[nodiscard]] BiosStatus gfx_counts(BiosGfxCounts* out) const;
  // AtomBios.md 7.4 rule 6 (BIOS_SCRATCH_7 bit 9) and 7.6: ASIC_Init when the card is not posted, or always with `force` (after a
  // whole-device reset, with BIOS_SCRATCH_3's hung-engine flag cleared). `posted` (may be null) says whether ASIC_Init ran.
  [[nodiscard]] BiosStatus post(bool force, bool* posted = nullptr);
  // 16.1: the regulator writes of kPolaris10RegulatorWrites (line id 0x96, slave 0x10: 0x1E = 0xDD, 0x1F = 0xD0).
  [[nodiscard]] BiosStatus polaris10_regulator_writes();

  const amd_atom::AmdAtomImage& image() const { return image_; }
  // The interpreter the display tables run on (AmdPolarisDisplayVbios); null until fetch() or use_image() opened an image. Every table
  // run takes the interpreter's own context lock; fetch() and use_image() replace it, so they must not run while it is in use.
  amd_atom::AmdAtomInterpreter* interpreter() { return ready() ? &interpreter_.value() : nullptr; }
  const amd_atom::AtomScratchPlan& plan() const { return plan_; }
  const amd_atom::AtomRun& last_run() const { return last_run_; }
  // The register path the tables use: for the scratch-register updates of the display side (AtomBios.md 12.10 connection bits).
  amd_atom::IAmdAtomHost& host() { return host_; }

 private:
  [[nodiscard]] BiosStatus open();

  allocators::IAllocator& allocator_;
  AmdPolarisAccess& access_;
  driver::ITimeSource& time_;
  AmdPolarisAtomHost host_;
  ByteBuffer rom_;
  amd_atom::AmdAtomImage image_;
  amd_atom::AtomScratchPlan plan_;
  Optional<amd_atom::AmdAtomInterpreter> interpreter_;
  amd_atom::AtomRun last_run_;
};

}  // namespace hardware::amd_polaris
