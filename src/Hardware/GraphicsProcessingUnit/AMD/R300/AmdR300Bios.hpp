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

// The video BIOS of an R300-R500 Radeon or an RS4xx-RS7xx core (docs/Hardware/AMD/R300.md 7.1 steps 5 to 7, R300.Combios.md sections 1
// to 5 and 10): finding the image and its kind with the family's rule (the R300 group and RS400/RS480 need a COMBIOS, AVIVO parts an
// AtomBIOS, the R400 group takes either), the posted test, posting (the COMBIOS initialisation scripts, or AtomBIOS ASIC_Init followed
// by SpeedFanControl), the reference clocks and PLL limits, the connectors and I2C lines, the RS690/RS740 IntegratedSystemInfo the memory
// sizing reads, and the BIOS scratch registers (start-up bits, save and restore around suspend and reset).
//
// The parsing is RadeonKmsCore's (AmdRadeonBios, AmdRadeonCombios, AmdRadeonCombiosScripts, AmdRadeonBiosScratch) and the AtomBios
// unit's (FirmwareInfo, SupportedDevicesInfo, IntegratedSystemInfo); the command tables run in the pre-existing interpreter
// (hardware::AtomBios) through RadeonKmsCore's AmdRadeonAtomRunner, which the display and power code use as well. The image is kept here
// for the lifetime of the device. Everything runs in thread context.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomBoardConnectors.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Access.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Memory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAtomCall.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonBios.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonCombios.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonCombiosScripts.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonPll.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonScratch.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_r300 {

enum class BiosStatus : uint8_t {
  Ok,
  NoImage,        // no source gave an image
  BadImage,       // an image that fails the checks of Combios 1 (signature, PCI data, code type, header)
  NeedCombios,    // an AtomBIOS on an R300-group or RS400/RS480 chip (Combios 1 step 4)
  NeedAtom,       // a COMBIOS on an AVIVO part (R300.md 7.1 step 5)
  BadAtom,        // the AtomBIOS image is not one the interpreter can use
  OutOfMemory,
  NoBios,         // the call needs an image and none was read
  PostFailed,     // a script or ASIC_Init failed
  NoClocks,       // no usable clock table
};
const char* bios_status_name(BiosStatus status);

// Which BIOS kind a chip takes.
enum class BiosRule : uint8_t { CombiosOnly, Either, AtomOnly };
BiosRule bios_rule(const AmdR300Chip& chip);

// The ATOM interpreter's view of the chip (R300.md 6): MMIO by dword (MM_INDEX beyond the BAR), the PLL space, the chip's MC space.
class AmdR300AtomHost final : public hardware::IAtomHost {
 public:
  explicit AmdR300AtomHost(AmdR300Access& access) : access_(access) {}
  uint32_t read_register(uint32_t reg) override;
  void write_register(uint32_t reg, uint32_t value) override;
  uint32_t read_mc(uint32_t reg) override { return access_.mc_read(reg); }
  void write_mc(uint32_t reg, uint32_t value) override { access_.mc_write(reg, value); }
  uint32_t read_pll(uint32_t reg) override { return access_.pll_read(reg & 0x3Fu); }
  void write_pll(uint32_t reg, uint32_t value) override { access_.pll_write(reg & 0x3Fu, value); }
  void delay_us(uint32_t us) override { access_.time().delay_us(us); }
  void delay_ms(uint32_t ms) override { access_.time().delay_us(uint64_t{ms} * 1000); }
  uint64_t now_us() override { return access_.time().now_us(); }
  // Register indices whose byte offset does not fit 32 bits (dropped writes, reads of 0).
  uint32_t out_of_range() const { return out_of_range_; }

 private:
  AmdR300Access& access_;
  uint32_t out_of_range_ = 0;
};

// 7.1 step 7: the clocks mode setting and power management need. Frequencies in 10 kHz.
struct BiosClocks {
  amd_radeon::PllLimits pixel, engine, memory;
  uint32_t default_sclk = 0, default_mclk = 0;
  uint32_t max_pixel_clock = 0;
  bool from_bios = false;   // false: the fallback limits of a board without a PLL table
};

struct BiosPostReport {
  bool ran = false;                     // posting was done (the card was not posted, or a resume)
  amd_radeon::ScriptStatus script = amd_radeon::ScriptStatus::Absent;   // COMBIOS
  uint32_t memory_bytes = 0;            // COMBIOS: the size written to CONFIG_MEMSIZE (0 none)
  hardware::AtomBios::Status atom = hardware::AtomBios::Status::Ok;    // ASIC_Init
  amd_radeon::AtomCall speed_fan = amd_radeon::AtomCall::NotApplicable;
};

class AmdR300Bios {
 public:
  AmdR300Bios(AmdR300Access& access, allocators::IAllocator& allocator);
  AmdR300Bios(const AmdR300Bios&) = delete;
  AmdR300Bios& operator=(const AmdR300Bios&) = delete;

  // --- D1 (7.1 step 5, Combios 1): the image from the platform's sources in RadeonKmsCore's order, checked and classified.
  [[nodiscard]] BiosStatus read(amd_radeon::IAmdRadeonBiosSources& sources);
  // The same from an image the caller has (tests, a ROM handed over by the platform).
  [[nodiscard]] BiosStatus adopt(ConstByteView image, amd_radeon::BiosSource source = amd_radeon::BiosSource::Platform);
  bool present() const { return present_; }
  bool atom() const { return present_ && kind_ == amd_radeon::BiosKind::Atom; }
  amd_radeon::BiosSource source() const { return source_; }
  ConstByteView image() const { return image_.view(); }

  // --- D2 (7.1 step 6).
  // Whether the card was posted (RadeonKmsCore 7.3; `virtual_machine` and `apple_efi` are the platform's exceptions).
  [[nodiscard]] bool posted(bool virtual_machine, bool apple_efi);
  // Posts the card: COMBIOS initialisation scripts (Combios 3, DYN_CLK_1 skipped on the hanging boards when `resume`), or ASIC_Init then
  // SpeedFanControl. `i2c` serves scripts that write to I2C (may be null).
  [[nodiscard]] BiosStatus post(bool resume, amd_radeon::IAmdRadeonCombiosI2c* i2c, BiosPostReport* report);
  // Start-up form: posts only when posted() is false.
  [[nodiscard]] BiosStatus post_if_needed(bool virtual_machine, bool apple_efi, amd_radeon::IAmdRadeonCombiosI2c* i2c,
                                          BiosPostReport* report);

  // --- D3 (7.1 step 7, Combios 4, 5, 6, 10).
  // From the PLL table (COMBIOS 0x30, or AtomBIOS FirmwareInfo), else the fallback limits with the reference divider registers.
  // NoClocks only when the BIOS's table is there but unusable.
  [[nodiscard]] BiosStatus clocks(BiosClocks* out);
  // COMBIOS connectors (table, or the built-in table chosen for `identity`). False on ATOM boards.
  [[nodiscard]] bool combios_connectors(const amd_radeon::BoardIdentity& identity, amd_radeon::CombiosConnectors* out);
  // AtomBIOS SupportedDevicesInfo connectors (with the board quirks). TableMissing on COMBIOS boards.
  [[nodiscard]] amd_atom::AtomError atom_connectors(amd_atom::AtomBoardConnectors* out);
  // The I2C buses created at start-up (COMBIOS 5). 0 on ATOM boards (their lines come with the connectors).
  uint32_t i2c_buses(amd_radeon::CombiosI2cBus (&out)[6]) const;
  // RS690/RS740 (9.1): IntegratedSystemInfo for the memory clocks, and whether sideport memory is present. False on other chips, when no
  // AtomBIOS was read, or when the table is absent or unusable (`info->crev` stays 0).
  [[nodiscard]] bool igp_system_info(IgpSystemInfo* info, bool* sideport);

  // The BIOS scratch registers (Combios 10, AtomBios S0-S7).
  // The layout follows the image: ATOM S0-S7 on AtomBIOS boards, COMBIOS BIOS_0-BIOS_7 otherwise (and without an image).
  amd_radeon::AmdRadeonBiosScratch scratch() { return amd_radeon::AmdRadeonBiosScratch(access_.radeon(), atom()); }
  void scratch_startup() { scratch().initialize(); }
  void save_scratch() { amd_radeon::AmdRadeonBios::save_scratch(access_.radeon(), saved_scratch_); }
  void restore_scratch() { amd_radeon::AmdRadeonBios::restore_scratch(access_.radeon(), saved_scratch_); }

  // The command-table runner for the display and power code; null on COMBIOS boards.
  amd_radeon::IAmdRadeonAtomRunner* atom_runner() { return runner_.get(); }
  const amd_radeon::AmdRadeonCombios* combios() const { return combios_.get(); }
  const amd_atom::AmdAtomImage* atom_image() const { return atom() ? &atom_image_ : nullptr; }

 private:
  BiosStatus classify();
  void drop();
  BiosStatus atom_clocks(BiosClocks* out);

  AmdR300Access& access_;
  allocators::IAllocator& allocator_;
  ByteBuffer image_;
  bool present_ = false;
  amd_radeon::BiosKind kind_ = amd_radeon::BiosKind::Combios;
  amd_radeon::BiosSource source_ = amd_radeon::BiosSource::None;
  amd_radeon::BiosImageInfo info_;
  UniquePointer<amd_radeon::AmdRadeonCombios> combios_;
  AmdR300AtomHost atom_host_;
  UniquePointer<hardware::AtomBios> interpreter_;
  UniquePointer<amd_radeon::AmdRadeonAtomRunner> runner_;
  amd_atom::AmdAtomImage atom_image_;
  uint32_t saved_scratch_[amd_radeon::AmdRadeonBios::kScratchCount] = {};
};

}  // namespace hardware::amd_r300
