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

// The video BIOS of a GFX6 / GFX7 GPU (docs/Hardware/AMD/SouthernSeaIslands.md 7.1 steps 1, 2 and 4, 15.5, 15.6 step 3; the image, the
// interpreter and the posting protocol are the AtomBios unit's, docs/Hardware/AMD/AtomBios.md 7.1-7.6):
//   - AmdSiAtomHost: the interpreter's view of the GPU (6.1 of AtomBios.md): MMIO registers by dword index through AmdSiRegisterAccess
//     (MM_INDEX beyond the window), no PLL or MC space (amdgpu gives these chips none), the function's PCI configuration space;
//   - AmdSiRomBar: the PCI expansion ROM BAR (sized, decoded, copied, put back as it was);
//   - AmdSiVbiosSources: every source of amdgpu's order (AtomBios.md 7.1.1) the unit can reach: the VRAM copy (BAR 0), the ROM BAR, the ROM
//     port (SI: ROM_INDEX / ROM_DATA; CIK: inside the SMC space, 7.1.2) and the disabled-ROM sequence (7.1.3), the last two under the ROM
//     lock of AmdSiRegisterAccess; ATRM, VFCT and the platform ROM come from the platform through IAmdSiPlatformVbios when the caller has one;
//   - AmdSiVbios: fetch, open (7.2, 7.3), the firmware-info facts (reference clock, boot clocks), the PowerPlay BACO capability, the scratch
//     plan and the interpreter (7.5), and ASIC_Init in its legacy form (7.6: SI and CIK images are legacy ones).
//
// Threads: load() and post() run in the device's start / resume thread. The interpreter has its own mutex (AtomBios.md 6.2), so a later
// user (the display engine) may run tables from another thread once load() returned.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomFetch.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomFirmwareInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomInterpreter.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomPost.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisterAccess.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_si {

// --- the interpreter's host ------------------------------------------------------------------------------------------------------------

class AmdSiAtomHost final : public amd_atom::IAmdAtomHost {
 public:
  AmdSiAtomHost(AmdSiRegisterAccess& access, const IPciBus& pci, PciAddress address) : access_(access), pci_(pci), address_(address) {}

  // Dword index; an index whose byte offset does not fit 32 bits reads 0 and drops the write (it cannot name a register of these chips).
  uint32_t read_register(uint32_t index) override;
  void write_register(uint32_t index, uint32_t value) override;
  // amdgpu has no PLL or MC accessor for the interpreter on any chip (AtomBios.md 6.1): the accesses are counted by the interpreter.
  bool read_pll(uint8_t, uint32_t*) override { return false; }
  bool write_pll(uint8_t, uint32_t) override { return false; }
  bool read_mc(uint8_t, uint32_t*) override { return false; }
  bool write_mc(uint8_t, uint32_t) override { return false; }
  // 1, 2 or 4 bytes inside one dword of the 4 KB configuration space; false for anything else. A narrow write is a read-modify-write of
  // its dword.
  bool read_config(uint32_t offset, uint8_t bytes, uint32_t* value) override;
  bool write_config(uint32_t offset, uint8_t bytes, uint32_t value) override;

 private:
  AmdSiRegisterAccess& access_;
  const IPciBus& pci_;
  PciAddress address_;
};

// --- image sources -----------------------------------------------------------------------------------------------------------------------

inline constexpr uint16_t kPciRomBarOffset = 0x30;
inline constexpr uint32_t kPciRomBarEnable = 1u;              // bit 0: ROM address decode enable
inline constexpr uint32_t kPciRomBarAddressMask = 0xFFFFF800u; // bits 31:11: base address (at least 2 KB)
inline constexpr uint32_t kPciCommandMemory = 1u << 1;        // memory-space decode in the command register
inline constexpr uint64_t kRomBarMaxCopy = 1ull << 20;        // the largest ROM copied (16 times the 64 KB these boards carry)

// The PCI expansion ROM BAR of the function (AtomBios.md 7.1.1 "ROM BAR", 7.1.3's copy step): sizes the BAR (all ones written, the mask
// read back, the value restored), turns on ROM decode and memory decode, maps the ROM, copies it (at most kRomBarMaxCopy), and puts the
// BAR and the command register back as they were. False when the BAR is not implemented or holds no address, or the mapping fails.
class AmdSiRomBar final : public amd_atom::IAtomRomBar {
 public:
  AmdSiRomBar(const driver::DriverServices& services, PciAddress address) : services_(services), address_(address) {}
  [[nodiscard]] bool copy_rom_bar(ByteBuffer& out) override;

 private:
  const driver::DriverServices& services_;
  PciAddress address_;
};

// What only the platform has: ACPI ATRM, ACPI VFCT (the caller walks the table, amd_atom::find_vfct_image) and the ROM the platform firmware
// handed over. A unit has no ACPI or EFI ROM service in DriverServices (integration request R4 of the status file); the device's caller
// gives this when it has one.
class IAmdSiPlatformVbios {
 public:
  // `source` is Atrm, Vfct or PlatformRom. False when the platform has no such image.
  [[nodiscard]] virtual bool read(amd_atom::AtomSource source, ByteBuffer& out) = 0;

 protected:
  IAmdSiPlatformVbios() = default;
  ~IAmdSiPlatformVbios() = default;
};

class AmdSiVbiosSources final : public amd_atom::IAtomImageSources {
 public:
  AmdSiVbiosSources(const driver::DriverServices& services, PciAddress address, AmdSiRegisterAccess& access, const ChipInfo& info,
                    IAmdSiPlatformVbios* platform)
      : services_(services), address_(address), access_(access), info_(info), platform_(platform), rom_bar_(services, address) {}
  [[nodiscard]] bool read(amd_atom::AtomSource source, ByteBuffer& out) override;

 private:
  [[nodiscard]] bool read_vram(ByteBuffer& out);

  const driver::DriverServices& services_;
  PciAddress address_;
  AmdSiRegisterAccess& access_;
  const ChipInfo& info_;
  IAmdSiPlatformVbios* platform_;
  AmdSiRomBar rom_bar_;
};

// amdgpu's order (AtomBios.md 7.1.1) for the chip: the APU order on the APUs, the discrete one otherwise. `posted` is the 7.1 step 2 decision
// (the VRAM copy only means something on a posted card). The ROM shadow / boot-VGA and hot-plug facts are the platform's and unknown here:
// both false, which keeps ATRM in the list and the ROM BAR after the VRAM copy.
amd_atom::AtomFetchOrder vbios_fetch_order(const ChipInfo& info, bool posted, bool bar0_present);
constexpr amd_atom::AtomFetchPolicy vbios_fetch_policy(const ChipInfo& info) {
  return info.apu ? amd_atom::AtomFetchPolicy::AmdgpuApu : amd_atom::AtomFetchPolicy::AmdgpuDiscrete;
}

// --- the video BIOS --------------------------------------------------------------------------------------------------------------------

enum class VbiosStatus : uint8_t {
  Ok,
  NoImage,          // no source gave an image that passed AtomBios.md 7.2
  BadImage,         // the accepted image did not open (7.3)
  NoFirmwareInfo,   // FirmwareInfo is missing, malformed, of an atomfirmware revision, or gives no reference clock
  BadScratchPlan,   // 7.5 refused the image
  OutOfMemory,
  NotLoaded,        // post() before a successful load()
  NoClocks,         // ASIC_Init: the firmware info has no default engine or memory clock
  PostFailed,       // ASIC_Init did not complete (the run's error says why)
};
const char* vbios_status_name(VbiosStatus status);

// ATOM_PP_PLATFORM_CAP_BACO of the PowerPlay header's platform caps (AtomBios.PowerPlay.md).
inline constexpr uint32_t kPowerPlayCapBaco = 0x00020000;

struct VbiosFacts {
  amd_atom::AtomSource source = amd_atom::AtomSource::Atrm;   // where the image came from
  uint32_t image_bytes = 0;
  uint32_t firmware_revision = 0;            // reported to user space as the VBIOS version
  uint32_t reference_10khz = 0;              // usCoreReferenceClock: the SPLL reference, the input of the 15.5 timer rule
  uint32_t memory_reference_10khz = 0;       // usMemoryReferenceClock (2.1+; 0 before)
  uint32_t default_sclk_10khz = 0, default_mclk_10khz = 0;   // ulDefaultEngineClock / ulDefaultMemoryClock (0: not given)
  bool powerplay = false;                    // a PPLib PowerPlay table opened
  bool powerplay_baco = false;               // its platform caps carry the BACO capability (SouthernSeaIslands.Baco.md board test)
  amd_atom::AtomScratchPlan scratch;         // 7.5
  amd_atom::AtomFirmwareVram firmware_vram;  // AtomBios.md 9.1 (the VBIOS block to keep out of the allocator), zeros when not given
  // reference in kHz, as the timer rule and DEV_INFO take it.
  uint32_t reference_khz() const { return reference_10khz * 10; }
};

class AmdSiVbios {
 public:
  AmdSiVbios(allocators::IAllocator& allocator, AmdSiRegisterAccess& access, const IPciBus& pci, PciAddress address);
  AmdSiVbios(const AmdSiVbios&) = delete;
  AmdSiVbios& operator=(const AmdSiVbios&) = delete;

  // 7.1 step 1: the image from the first source of `order` that gives a valid one, opened; FirmwareInfo read; PowerPlay looked at; 7.5's
  // plan; the interpreter set up with the plan's scratch size; the legacy scratch registers set up (S2 VRI_BRIGHT and DPMS cleared, S6
  // ACC_BLOCK_DISPLAY_SWITCH set). Writes only the scratch registers; reading the sources may touch the ROM registers, which the
  // disabled-ROM sequence puts back. The sources are tried in vbios_fetch_order(info, posted, bar0_present), with the chip's policy.
  [[nodiscard]] VbiosStatus load(amd_atom::IAtomImageSources& sources, const ChipInfo& info, bool posted, bool bar0_present);
  // 7.1 step 2, 15.6 step 3 and 15.7: ASIC_Init in the legacy form (16-dword parameter space with the boot engine and memory clocks).
  // `run`, if given, receives the run (its error is the refusal when the table did not run).
  [[nodiscard]] VbiosStatus post(amd_atom::AtomRun* run = nullptr);

  bool loaded() const { return interpreter_ && interpreter_->ready(); }
  const VbiosFacts& facts() const { return facts_; }
  const amd_atom::AtomFetchResult& fetch_result() const { return fetch_; }
  ConstByteView image() const { return loaded() ? image_.view() : ConstByteView(); }
  const amd_atom::AmdAtomImage& atom_image() const { return atom_; }
  const amd_atom::AtomStrings& strings() const { return atom_.strings(); }
  // The interpreter for the other command tables (display, clocks); null until load() succeeded.
  amd_atom::AmdAtomInterpreter* interpreter() { return loaded() ? interpreter_.get() : nullptr; }
  amd_atom::IAmdAtomHost& host() { return host_; }

 private:
  [[nodiscard]] VbiosStatus fail(VbiosStatus status);

  allocators::IAllocator& allocator_;
  AmdSiRegisterAccess& access_;
  AmdSiAtomHost host_;
  ByteBuffer image_;
  amd_atom::AmdAtomImage atom_;
  UniquePointer<amd_atom::AmdAtomInterpreter> interpreter_;
  amd_atom::AtomFetchResult fetch_;
  VbiosFacts facts_;
};

}  // namespace hardware::amd_si
