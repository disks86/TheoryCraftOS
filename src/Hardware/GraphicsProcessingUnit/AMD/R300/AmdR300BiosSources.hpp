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

// The video BIOS sources of a card in the kernel (docs/Hardware/AMD/R300.md 7.1 step 5, R300.Combios.md 1): RadeonKmsCore's
// AmdRadeonBios::find asks them in its order and checks what they give. This class only fetches bytes:
//
//   expansion_rom  the card's PCI expansion ROM (configuration offset 0x30, PCI Local Bus specification 6.3.3): the window's size from
//                  the usual probe of the base register, the ROM decoded for the read and switched off again, the chained images copied
//                  (each image says its length in 512-byte units in its PCI data structure and whether it is the last).
//   platform_rom   the copy the firmware shadowed at 0xC0000 (128 KiB) for the boot display, taken only when the PCI data structure of the
//                  image names this card's vendor and device: a shadow of another card is refused.
//   read_aperture  the start of the frame-buffer aperture (BAR 0), where an IGP's system BIOS leaves the image.
//   atrm, vfct     the ACPI ATRM method and VFCT table: the driver services carry no ACPI namespace or tables (DriverArchitecture.md
//                  3.14), so these answer false. Open gap and integration request R2 in the status file.
//
// Every MMIO read is a naturally aligned 32-bit access through MmioRegion (bounds-checked); nothing here writes the card's registers.
#pragma once
#include <stdint.h>
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonBios.hpp"
#include "Hardware/RegisterMapper.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::amd_r300 {

namespace rom {
inline constexpr uint16_t kRomBaseRegister = 0x30;
inline constexpr uint32_t kRomEnable = 1u, kRomAddressMask = 0xFFFFF800u;
inline constexpr uint64_t kMaxWindowBytes = 16ull << 20;   // the largest expansion ROM window taken (the image chain is far smaller)
inline constexpr uint64_t kLegacyShadowBase = 0xC0000, kLegacyShadowBytes = 0x20000;
inline constexpr uint32_t kImageUnit = 512;
}  // namespace rom

// The length of the chained images at the start of `window` (0: the first is not an image). Each image starts with 0x55 0xAA, its
// PCI data structure ("PCIR") is at the 16-bit offset at 0x18; the image length is at 0x10 of that structure (512-byte units) and bit
// 7 of its byte 0x15 marks the last image. A chain that leaves the window ends at the last whole image inside it.
uint64_t rom_chain_bytes(ConstByteView window);
// The vendor and device ID of the PCI data structure of the image at the start of `image`.
[[nodiscard]] bool rom_image_ids(ConstByteView image, uint16_t* vendor, uint16_t* device);

class AmdR300BiosSources final : public amd_radeon::IAmdRadeonBiosSources {
 public:
  struct Config {
    const IPciBus* pci = nullptr;
    PciAddress function{};
    uint16_t vendor_id = 0, device_id = 0;
    IRegisterMapper* mapper = nullptr;   // maps the ROM window and the legacy shadow
    ConstByteView aperture;              // the CPU view of BAR 0 (may be empty)
  };
  explicit AmdR300BiosSources(const Config& config) : config_(config) {}

  [[nodiscard]] bool atrm(ByteBuffer& out) override;
  [[nodiscard]] bool vfct(ByteBuffer& out) override;
  [[nodiscard]] bool expansion_rom(ByteBuffer& out) override;
  [[nodiscard]] bool platform_rom(ByteBuffer& out) override;
  [[nodiscard]] bool read_aperture(ByteView out) override;

 private:
  // Copies the image chain of the mapped window into `out`.
  [[nodiscard]] static bool copy_chain(const MmioRegion& window, ByteBuffer& out);

  Config config_;
};

}  // namespace hardware::amd_r300
