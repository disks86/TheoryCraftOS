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

// The video BIOS of a GC 11 GPU (Navi3x.md section 4 "Option ROM / video BIOS", AtomBios.md 5.1, 5.2, 7.1, 7.4) through the AtomBios
// unit (hardware::amd_atom): the image fetched in the amdgpu order of AtomBios.md 7.1.1, opened, and the two facts the bring-up takes from
// it: the BIOS scratch base of firmware_info (AtomBios.md 5.1, the "engine hung" flag of Navi3x.md 15.4 and the BACO argument) and the
// smc_dpm_info table (the SMU's board table, FirmwarePspSmu.md 7.3 step 6).
//
// Sources this unit reads (amd_atom::IAtomImageSources):
//   - VRAM BAR: the first 256 KiB of VRAM (BAR 0 on a discrete chip; on an APU the carve-out, which BAR 0 maps), from the CPU's byte view
//     of the VRAM window or, when the window is a register space only, read a dword at a time;
//   - ROM BAR: the PCI expansion ROM BAR (configuration offset 0x30), sized with decoding off, enabled for the copy and put back as it
//     was (read_pci_rom_bar);
//   - ROM port: the SMUIO ROM_INDEX / ROM_DATA pair of AtomBios.md 5.2 / 7.1.2 on a discrete chip (amd_atom::rom_port_soc15 with the SMUIO
//     and NBIO versions and bases of IP discovery; NBIO 4.3's REGS_ROM_OFFSET_CTRL gives the image's place in the flash).
// Not read, so the order of 7.1.1 skips them (status file, Open gaps "VBIOS sources"): ACPI ATRM and VFCT (the driver services give no
// ACPI method calls or tables), SPM (no SRAT), the platform ROM (the boot services' PCI option ROM is gone after ExitBootServices), and the
// disabled-ROM sequence (amdgpu has it for SI / CIK / VI only).
//
// The VRAM copy is the image of a posted GPU only (7.1.1 step 4, 7.4 rule 6). The scratch registers that say whether the GPU is posted are
// found through the image itself, so the copy is taken first and checked afterwards: when BIOS_SCRATCH_7 of its scratch base lacks
// ATOM_S7_ASIC_INIT_COMPLETE_MASK the copy is dropped and the sources after it are tried (needs_post() says so).
//
// Threads: fetch() runs once, at device start; the accessors may then be called from any thread (nothing changes after fetch()).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreDiscovery.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomFetch.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomFirmwareInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::amd_navi3x {

// PCI configuration offset of the expansion ROM BAR: bits 31:11 the address, bit 0 the decode enable (PCI Local Bus 6.2.5.2).
inline constexpr uint16_t kPciRomBar = 0x30;
inline constexpr uint32_t kPciRomAddressMask = 0xFFFFF800u;
inline constexpr uint32_t kPciRomEnable = 1u;
// AtomBios.md 5.1: BIOS_SCRATCH_3 bit 29 (the engine-hung flag) and BIOS_SCRATCH_7 bit 9 (ASIC init complete); 16 scratch registers.
inline constexpr uint32_t kBiosScratchCount = 16;
inline constexpr uint32_t kBiosScratchHung = 3;
inline constexpr uint32_t kBiosScratchInit = 7;
inline constexpr uint32_t kAsicInitComplete = 0x00000200u;   // ATOM_S7_ASIC_INIT_COMPLETE_MASK
inline constexpr uint32_t kEngineHung = 0x20000000u;         // ATOM_S3_ASIC_GUI_ENGINE_HUNG

enum class RomBarStatus : uint8_t {
  kOk,
  kGone,          // the function answers all-ones
  kAbsent,        // no ROM BAR (it sizes to 0) or no address assigned to it
  kMap,           // the ROM window could not be mapped
  kNoSignature,   // the ROM does not start with 55 AA, or declares no length
  kNoMemory,
};
const char* rom_bar_status_name(RomBarStatus status);

// Reads the expansion ROM of the function: the BAR sized (all-ones written with memory decoding off, then the address put back), the
// decode enable set, the window mapped through the services (lent or mapped), the 55 AA header checked and byte 2 x 512 bytes (capped to the
// ROM's size) copied into `out` (replaced), and the BAR and the command register put back as they were. The 7.2 checks of the image are
// the caller's (amd_atom::fetch_image).
[[nodiscard]] RomBarStatus read_pci_rom_bar(const IPciBus& bus, PciAddress address, const driver::DriverServices& services, ByteBuffer& out);

struct VbiosSources {
  bool apu = false;
  ConstByteView vram_bytes;                          // the CPU's view of VRAM from offset 0; empty when the window has no byte view
  driver::IRegisterSpace* vram_space = nullptr;      // the same window as a register space (used when vram_bytes is empty); null: none
  driver::IRegisterSpace* registers = nullptr;       // the register BAR (ROM port)
  amd_core::AmdCoreMmio* mmio = nullptr;             // register access for the scratch registers (any dword index)
  const amd_core::DiscoveryTable* table = nullptr;   // SMUIO and NBIO versions and bases (ROM port)
  const IPciBus* pci = nullptr;                      // ROM BAR; null: not read
  PciAddress address{};
  const driver::DriverServices* services = nullptr;  // maps the ROM BAR
};

enum class VbiosError : uint8_t {
  kNone,
  kBadConfig,        // no register access
  kNoImage,          // no source gave an image that passes AtomBios.md 7.2
  kNoMemory,
  kBadImage,         // the image could not be opened (7.3) or has no atomfirmware firmware_info (GC 11 images are atomfirmware)
  kNoScratch,        // firmware_info names no BIOS scratch base, or one whose 16 registers wrap
};
const char* vbios_error_name(VbiosError error);

class AmdNavi3xVbios {
 public:
  explicit AmdNavi3xVbios(allocators::IAllocator& allocator) : image_(allocator) {}
  AmdNavi3xVbios(const AmdNavi3xVbios&) = delete;
  AmdNavi3xVbios& operator=(const AmdNavi3xVbios&) = delete;

  // Fetches, opens and reads the image. On failure nothing is kept (present() false) and the error says why.
  [[nodiscard]] VbiosError fetch(const VbiosSources& sources);

  bool present() const { return present_; }
  ConstByteView image() const { return present_ ? image_.view() : ConstByteView(); }
  const amd_atom::AmdAtomImage& atom() const { return atom_; }
  amd_atom::AtomSource source() const { return result_.source; }
  const amd_atom::AtomFetchResult& result() const { return result_; }
  const amd_atom::AtomFirmwareInfo& firmware_info() const { return firmware_info_; }
  // BIOS_SCRATCH_0 as a dword index (AtomBios.md 5.1); 0 when there is no image.
  uint32_t scratch_base() const { return present_ ? firmware_info_.scratch_base : 0; }
  // The smc_dpm_info table, its 4-byte ATOM header included; empty when the image has none.
  ConstByteView smc_dpm_info() const { return present_ ? smc_dpm_info_ : ConstByteView(); }
  // BIOS_SCRATCH_7 says the GPU was not posted (AtomBios.md 7.4 rule 6); the VRAM copy, if one was read, was dropped for it.
  bool needs_post() const { return needs_post_; }
  bool vram_copy_dropped() const { return vram_copy_dropped_; }
  // Sources read and refused by fetch(), over both rounds.
  uint32_t sources_tried() const { return tried_; }

 private:
  class Sources;
  [[nodiscard]] VbiosError open_image();
  void clear();

  ByteBuffer image_;
  amd_atom::AmdAtomImage atom_;
  amd_atom::AtomFetchResult result_;
  amd_atom::AtomFirmwareInfo firmware_info_;
  ConstByteView smc_dpm_info_;
  bool present_ = false;
  bool needs_post_ = false;
  bool vram_copy_dropped_ = false;
  uint32_t tried_ = 0;
};

}  // namespace hardware::amd_navi3x
