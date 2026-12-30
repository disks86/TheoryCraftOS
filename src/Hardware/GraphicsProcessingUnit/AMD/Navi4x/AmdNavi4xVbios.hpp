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

// The video BIOS of a Navi 4x (docs/Hardware/AMD/Navi4x.md section 18 step 2; AtomBios.md 7.1, 7.4-7.6) and the mode-1 reset of 7.1 /
// 15.4 (AmdgpuCore.md 15.3, FirmwarePspSmu.md 6.2 and 15.9):
//
//   - AmdNavi4xAtomHost: what the ATOM interpreter reaches on the card. Registers by absolute dword index through AmdNavi4xMmio (the BAR
//     inside the window, the RSMU pair beyond it); amdgpu has no PLL or MC accessor (AtomBios.md 6.1), so those spaces are refused and
//     counted by the interpreter; the function's own configuration space through IPciBus (1, 2 or 4 bytes inside one dword, below 4 KiB).
//   - AmdNavi4xVbiosSources: the amdgpu discrete order of AtomBios.md 7.1.1. The VRAM copy (the first 256 KiB of BAR 0) when the card was
//     posted, the PCI expansion ROM, and the SMUIO ROM port of 7.1.2 (SMUIO 14.0.2). ATRM and VFCT need the ACPI namespace and tables, and
//     the platform ROM the firmware's hand-over; no driver unit is given them (DriverServices has no ACPI), so those sources read nothing
//     (status file, integration request R5). The disabled-ROM sequence of 7.1.3 exists for SI/CIK/VI only (AtomBios.md), not for SOC24.
//   - AmdNavi4xVbios: the accepted image (AmdAtomImage::validate on every candidate), its BIOS_SCRATCH base from firmware_info
//     (AtomBios.md 7.5: atomfirmware images), and ASIC_Init in the v2.1 form after a reset (7.6; memflag 0: VRAM is not kept).
//   - AmdNavi4xMode1: amd_core::mode1_reset's platform: the ATOM "engine hung" flag in BIOS_SCRATCH_3, the configuration space saved and
//     restored by AmdCorePciFunction, bus mastering, the SMU debug-mailbox message 2 of FirmwarePspSmu 15.9 (MP1 14.0.2 / 14.0.3 reset
//     through the debug mailbox, then 1000 ms during which MMIO is not touched), and the PSP bootloader wait of FirmwarePspSmu 6.2 step 3
//     ((C2PMSG_35 & mask) == 0x80000000, the variant's retries of 100 000 x 1 us).
//
// Nothing here allocates GPU memory: the reset runs before the GMC exists.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCorePci.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreReset.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomFetch.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomInterpreter.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomPost.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwSmu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xMmio.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xPsp.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_navi4x {

// --- every register dword as one space --------------------------------------------------------------------------------------------------------
// An IRegisterSpace over AmdNavi4xMmio's absolute dword indices (the BAR inside the window, the RSMU pair beyond it), for the AtomBios
// helpers that take a register space: byte offset = dword index x 4, every 32-bit index reachable. Accesses of 1, 2 or 4 bytes inside one
// dword and aligned 8-byte pairs; anything else reads 0 and writes nothing.
class AmdNavi4xWordSpace final : public driver::IRegisterSpace {
 public:
  static constexpr uint64_t kBytes = uint64_t{1} << 34;
  explicit AmdNavi4xWordSpace(AmdNavi4xMmio& mmio) : mmio_(mmio) {}
  uint64_t read(uint64_t offset, uint8_t bytes) override;
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override;
  uint64_t length() const override { return kBytes; }

 private:
  AmdNavi4xMmio& mmio_;
};

// --- the interpreter's view of the card ----------------------------------------------------------------------------------------------------
class AmdNavi4xAtomHost final : public amd_atom::IAmdAtomHost {
 public:
  AmdNavi4xAtomHost(AmdNavi4xMmio& mmio, const IPciBus& pci, PciAddress function) : mmio_(mmio), pci_(pci), function_(function) {}

  uint32_t read_register(uint32_t index) override { return mmio_.read_word(index); }
  void write_register(uint32_t index, uint32_t value) override { mmio_.write_word(index, value); }
  // amdgpu has no PLL or MC operand space (AtomBios.md 6.1): refused, the interpreter reads 0 and counts the access.
  bool read_pll(uint8_t index, uint32_t* value) override;
  bool write_pll(uint8_t index, uint32_t value) override;
  bool read_mc(uint8_t index, uint32_t* value) override;
  bool write_mc(uint8_t index, uint32_t value) override;
  // 1, 2 or 4 bytes that lie inside one dword of the 4 KiB space; anything else is refused.
  bool read_config(uint32_t offset, uint8_t bytes, uint32_t* value) override;
  bool write_config(uint32_t offset, uint8_t bytes, uint32_t value) override;

 private:
  AmdNavi4xMmio& mmio_;
  const IPciBus& pci_;
  PciAddress function_;
};

// --- the image sources (AtomBios.md 7.1.1, 7.1.2) -------------------------------------------------------------------------------------------
inline constexpr uint16_t kPciRomAddress = 0x30;              // expansion ROM base address register
inline constexpr uint32_t kPciRomEnable = 1u, kPciRomAddressMask = 0xFFFFF800u;
inline constexpr uint32_t kRomImageUnit = 512;                // byte 2 of a ROM image counts 512-byte units
inline constexpr uint64_t kRomWindowMaxBytes = 16ull << 20;   // the largest expansion ROM the PCI specification allows

struct VbiosSourceInputs {
  AmdNavi4xMmio* mmio = nullptr;               // the register BAR (ROM port)
  driver::IRegisterSpace* aperture = nullptr;  // BAR 0 as mapped (VRAM copy)
  const driver::DriverServices* services = nullptr;   // PCI and the register mapper (expansion ROM)
  PciAddress function{};
  IpVersion smuio, nbio;                       // from the discovery table (the ROM port's registers)
};

class AmdNavi4xVbiosSources final : public amd_atom::IAtomImageSources {
 public:
  explicit AmdNavi4xVbiosSources(const VbiosSourceInputs& inputs) : in_(inputs) {}
  // VramBar, RomBar and RomPort read the card; Atrm, Vfct, PlatformRom and the others are not reachable from a driver unit (header).
  [[nodiscard]] bool read(amd_atom::AtomSource source, ByteBuffer& out) override;
  // The register sequence of the expansion ROM read, for the tests: the ROM BAR enabled, its window copied, the register restored.
  [[nodiscard]] bool read_rom_bar(ByteBuffer& out);

 private:
  [[nodiscard]] bool read_vram(ByteBuffer& out);
  [[nodiscard]] bool read_rom_port(ByteBuffer& out);

  VbiosSourceInputs in_;
  driver::MmioRegisterSpace rom_storage_;
};

// --- the image ---------------------------------------------------------------------------------------------------------------------------
enum class VbiosStatus : uint8_t {
  kOk,
  kNoImage,        // no source gave an image that passes AtomBios.md 7.2
  kNotAtomfirmware,// an image whose ROM header is not format revision 2 or later (every SOC24 board has atomfirmware)
  kNoScratch,      // firmware_info missing or too short for bios_scratch_reg_startaddr (7.5)
  kOutOfMemory,
  kNotRead,        // post() before read()
  kPostFailed,     // ASIC_Init refused or failed (post_error() says why)
};
const char* vbios_status_name(VbiosStatus status);

class AmdNavi4xVbios {
 public:
  explicit AmdNavi4xVbios(allocators::IAllocator& allocator) : allocator_(allocator), image_bytes_(allocator) {}
  AmdNavi4xVbios(const AmdNavi4xVbios&) = delete;
  AmdNavi4xVbios& operator=(const AmdNavi4xVbios&) = delete;

  // AtomBios.md 7.1.1 (amdgpu discrete order: ATRM, VFCT, VRAM BAR when `posted`, ROM BAR, platform ROM, ROM port) and 7.5. `removable`
  // leaves ATRM out (a GPU behind a hot-plug bridge).
  [[nodiscard]] VbiosStatus read(amd_atom::IAtomImageSources& sources, bool posted, bool removable = false);
  // AtomBios.md 7.6 v2.1 after a full reset (memflag 0, then ATOM_S3_ASIC_GUI_ENGINE_HUNG cleared). The interpreter lives for the call.
  [[nodiscard]] VbiosStatus post_after_reset(amd_atom::IAmdAtomHost& host, driver::ITimeSource& time);

  bool valid() const { return image_.is_open(); }
  const amd_atom::AmdAtomImage& image() const { return image_; }
  ConstByteView bytes() const { return image_bytes_.view(); }
  uint32_t scratch_base() const { return plan_.scratch_base; }
  uint32_t scratch_bytes() const { return plan_.scratch_bytes; }
  const amd_atom::AtomFetchResult& fetch() const { return fetch_; }
  amd_atom::AtomError post_error() const { return post_.error; }
  const amd_atom::AtomPostResult& post_result() const { return post_; }
  void clear();

 private:
  [[nodiscard]] VbiosStatus drop(VbiosStatus status);

  allocators::IAllocator& allocator_;
  ByteBuffer image_bytes_;
  amd_atom::AmdAtomImage image_;
  amd_atom::AtomScratchPlan plan_;
  amd_atom::AtomFetchResult fetch_;
  amd_atom::AtomPostResult post_;
};

// --- mode 1 (AmdgpuCore.md 15.3 on SOC24) ----------------------------------------------------------------------------------------------------
// A register-only firmware device: the SMU debug mailbox and the PSP mailbox registers through the unit's segment bases, before the GMC
// exists. It has no buffers: allocate() is refused (nothing in the reset sequence asks for one), and the HDP flush and invalidate have no
// buffer to act on.
class AmdNavi4xRegisterFwDevice final : public amd_fw::IAmdFwDevice {
 public:
  AmdNavi4xRegisterFwDevice(AmdNavi4xMmio& mmio, const FwSegments& segments, uint64_t vram_bytes)
      : mmio_(mmio), segments_(segments), vram_bytes_(vram_bytes) {}
  driver::IRegisterSpace& registers() override { return mmio_.space(); }
  [[nodiscard]] bool segment_base(amd_fw::Ip ip, uint8_t instance, uint8_t segment, uint32_t* dword_base) const override;
  uint32_t smn_read32(uint32_t address) override { return mmio_.smn_read32(address); }
  void smn_write32(uint32_t address, uint32_t value) override { mmio_.smn_write32(address, value); }
  void hdp_flush() override {}        // no buffer exists on this device
  void hdp_invalidate() override {}   // likewise
  [[nodiscard]] bool allocate(uint64_t bytes, uint64_t alignment, amd_fw::Placement placement, amd_fw::GpuBuffer* out) override;
  void release(amd_fw::GpuBuffer& buffer) override;
  uint64_t vram_bytes() const override { return vram_bytes_; }

 private:
  AmdNavi4xMmio& mmio_;
  FwSegments segments_;
  uint64_t vram_bytes_;
};

// The PSP bootloader wait after the reset: FirmwarePspSmu 6.2 step 3 for the MP0 version (14.0.2 / 14.0.3: mask 0x80000000, 10 retries).
inline constexpr uint64_t kPspBootloaderPolls = 100'000;   // the basic wait, 1 us apart (FirmwarePspSmu 6.1)
// FirmwarePspSmu 15.9: the PMFW of MP1 14.0.2 / 14.0.3 resets in 1000 ms; MMIO is not touched meanwhile.
inline constexpr uint64_t kSmuMode1WaitUs = 1'000'000;

enum class Mode1Step : uint8_t {
  kNone,
  kConfig,          // an MP0 / MP1 version without the debug mailbox or PSP traits, or no MP0 / MP1 segment
  kNoScratch,       // no video BIOS (the engine-hung flag lives in its BIOS_SCRATCH_3)
  kSaveFailed,      // amd_core::Mode1Status values
  kResetFailed,
  kRestoreFailed,
  kBootloaderTimeout,
  kMemsizeTimeout,
};
const char* mode1_step_name(Mode1Step step);

struct Mode1Inputs {
  IpVersion mp0, mp1;
  uint64_t vram_bytes = 0;
  uint32_t scratch_base = 0;   // BIOS_SCRATCH_0 (AmdNavi4xVbios::scratch_base)
};

class AmdNavi4xMode1 final : private amd_core::IMode1Platform {
 public:
  AmdNavi4xMode1(AmdNavi4xMmio& mmio, amd_core::AmdCoreMmio& core, const IPciBus& pci, PciAddress function, amd_atom::IAmdAtomHost& host)
      : mmio_(mmio), core_(core), function_(pci, function), host_(host) {}
  // The sequence of AmdgpuCore.md 15.3 (amd_core::mode1_reset): hung flag, save, bus mastering off, SMU message 2 and the 1000 ms,
  // restore, PSP bootloader, RCC_CONFIG_MEMSIZE no longer all ones, hung flag cleared.
  [[nodiscard]] Mode1Step run(const Mode1Inputs& inputs);
  // What the run did, for the tests.
  bool message_sent() const { return message_sent_; }

 private:
  // --- IMode1Platform
  void set_engine_hung_flag(bool hung) override;
  [[nodiscard]] bool save_pci_config() override { return function_.save_config(); }
  [[nodiscard]] bool restore_pci_config() override { return function_.restore_config() == amd_core::PciStatus::kOk; }
  void set_bus_master(bool enabled) override { (void)function_.set_bus_master(enabled); }
  [[nodiscard]] bool send_mode1() override;
  [[nodiscard]] bool wait_psp_bootloader() override;

  AmdNavi4xMmio& mmio_;
  amd_core::AmdCoreMmio& core_;
  amd_core::AmdCorePciFunction function_;
  amd_atom::IAmdAtomHost& host_;
  uint32_t scratch_base_ = 0;
  amd_fw::ResolvedMailbox debug_;
  uint32_t ready_mask_ = 0x80000000u;
  uint32_t ready_retries_ = 1;
  bool message_sent_ = false;
};

// --- what the bring-up takes from the video BIOS -------------------------------------------------------------------------------------------
// The board facts the engines use (AtomBios.md 9.2, 9.3, 15.1; FirmwarePspSmu.md 15.3):
//   - the boot clocks in MHz (10 kHz / 100) for the SMU's DPM-off clocks, in SmuConfig::boot_mhz order: GFXCLK and UCLK from firmware_info
//     when it carries boot values (3.5 does not), SOCCLK, FCLK, VCLK0, DCLK0 and DCEFCLK from smu_info 4.0 (bootup_*_10khz);
//   - memory ECC from umc_info (capable: UMC_CONFIG1 ENABLE_ECC_CAPABLE on 4.0; default-on: umc_config), SRAM ECC from the firmware
//     capability (bit 9), the dynamic boot configuration capability (bit 17), and whether the memory is GDDR6 (umc_info, BIOS_SCRATCH_4).
inline constexpr uint32_t kVbiosBootClocks = 7;
struct VbiosBoardFacts {
  uint32_t boot_mhz[kVbiosBootClocks] = {};
  bool memory_ecc_capable = false, memory_ecc_default_on = false;
  bool sram_ecc = false;
  bool dynamic_boot_config = false;
  bool gddr6 = false;
};
inline constexpr uint32_t kFirmwareCapDynamicBootConfig = 1u << 17;   // ATOM_FIRMWARE_CAP_DYNAMIC_BOOT_CFG_ENABLE (AtomBios.md 7.5)
// Every table is optional and every field bounded by its table: what the image lacks stays 0 / false.
VbiosBoardFacts read_vbios_board_facts(const amd_atom::AmdAtomImage& image, uint32_t bios_scratch4);

}  // namespace hardware::amd_navi4x
