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

// The video BIOS of a GC 10.3 part (Navi2x.md 15.6; AtomBios.md 5.2, 7.1, 7.2, 12): the image fetched in the amdgpu order, opened, and
// the firmware_info facts the bring-up needs (the boot pptable ID of FirmwarePspSmu 8.8, the BIOS_SCRATCH base of 7.5).
//
//   - AmdNavi2xVbiosSources reads the sources a driver unit can reach:
//       VramBar      the first 256 KiB of VRAM, through the frame-buffer BAR window when the device mapped one, the rest (or all of it)
//                    through MM_INDEX/MM_DATA (AmdgpuCore 6.4), which reads the same bytes;
//       RomBar       the PCI expansion ROM: the ROM base register (configuration offset 0x30) sized, enabled, its window mapped through the
//                    driver services, the image (byte 2 x 512 bytes, at most the window) copied, and the register written back;
//       RomPort      the SMUIO ROM_INDEX / ROM_DATA port of 7.1.2 with the SOC15 places of 5.2 (APUs have none).
//     ATRM and VFCT need the ACPI namespace and tables, and PlatformRom the boot firmware's hand-over; DriverServices offers none of them
//     (status file, integration request R8), so those sources read nothing and the next one is tried, as on a machine without them.
//   - AmdNavi2xVbios runs fetch_image (every candidate through AmdAtomImage::validate), keeps the accepted image, and reads firmware_info.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomFetch.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomFirmwareInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xIdentify.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::amd_navi2x {

namespace pcirom {
inline constexpr uint16_t kRomBaseOffset = 0x30;             // the expansion ROM base address register (PCI 3.0, type 0 header)
inline constexpr uint32_t kRomEnable = 1u;
inline constexpr uint32_t kRomAddressMask = 0xFFFFF800u;     // bits 31:11; the low bits are reserved or the enable
inline constexpr uint32_t kImageUnit = 512;                  // byte 2 of a ROM image counts 512-byte blocks
inline constexpr uint64_t kMaxWindow = 16ull << 20;          // the largest window the register can describe in practice (16 MiB)
}  // namespace pcirom

struct VbiosSourceInputs {
  amd_core::AmdCoreMmio* mmio = nullptr;              // the register BAR (ROM port, MM_INDEX)
  driver::IRegisterSpace* aperture = nullptr;         // the frame-buffer BAR window, may be null
  const driver::DriverServices* services = nullptr;   // PCI and the register mapper (expansion ROM)
  PciAddress function{};
  const Navi2xIdentity* identity = nullptr;           // SMUIO / NBIO versions and segment bases (ROM port)
  bool apu = false;
};

class AmdNavi2xVbiosSources final : public amd_atom::IAtomImageSources {
 public:
  explicit AmdNavi2xVbiosSources(const VbiosSourceInputs& inputs) : in_(inputs) {}
  [[nodiscard]] bool read(amd_atom::AtomSource source, ByteBuffer& out) override;

  // The pieces, for the tests.
  [[nodiscard]] bool read_vram(ByteBuffer& out);
  [[nodiscard]] bool read_rom_bar(ByteBuffer& out);
  [[nodiscard]] bool read_rom_port(ByteBuffer& out);

 private:
  VbiosSourceInputs in_;
  driver::MmioRegisterSpace rom_storage_;
};

enum class VbiosStatus : uint8_t {
  kOk,
  kNoImage,           // no source gave an image that passes AtomBios.md 7.2
  kNotAtomfirmware,   // firmware_info is missing or not format revision 3 (every GC 10.3 board has atomfirmware)
  kOutOfMemory,
};
const char* vbios_status_name(VbiosStatus status);

class AmdNavi2xVbios {
 public:
  explicit AmdNavi2xVbios(allocators::IAllocator& allocator) : bytes_(allocator) {}
  AmdNavi2xVbios(const AmdNavi2xVbios&) = delete;
  AmdNavi2xVbios& operator=(const AmdNavi2xVbios&) = delete;

  // 7.1.1, amdgpu: the VRAM copy only when `posted`, no ATRM when `removable`; the order's other conditions are the device's facts.
  [[nodiscard]] VbiosStatus read(amd_atom::IAtomImageSources& sources, bool posted, bool removable, bool apu = false);
  // The same over bytes the caller already has (a test, or an image handed over by another path).
  [[nodiscard]] VbiosStatus adopt(ConstByteView image);

  bool valid() const { return image_.is_open(); }
  const amd_atom::AmdAtomImage& image() const { return image_; }
  ConstByteView bytes() const { return bytes_.view(); }
  const amd_atom::AtomFirmwareInfo& firmware_info() const { return info_; }
  uint32_t pptable_id() const { return info_.pptable_id; }
  const amd_atom::AtomFetchResult& fetch() const { return fetch_; }
  void clear();

 private:
  [[nodiscard]] VbiosStatus open_current();

  ByteBuffer bytes_;
  amd_atom::AmdAtomImage image_;
  amd_atom::AtomFirmwareInfo info_;
  amd_atom::AtomFetchResult fetch_;
};

}  // namespace hardware::amd_navi2x
