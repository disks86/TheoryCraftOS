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

// 7.1 step 3: posting a discrete Navi 1x card through its video BIOS (AtomBios.md 7.4 to 7.6), with the AtomBios unit's pieces.
//
//   - the post test is AtomBios.md 7.4 rule 6 (atomfirmware): BIOS_SCRATCH_7 bit 9 (ATOM_S7_ASIC_INIT_COMPLETE_MASK) clear means the card
//     needs posting; rule 5: a card the driver has just reset is posted whatever the bit says;
//   - the BIOS_SCRATCH base and the FB scratch size come from plan_scratch() (7.5: firmware_info.bios_scratch_reg_startaddr and
//     vram_usagebyfirmware on an atomfirmware image);
//   - Navi 1x posts with the legacy form of 7.6 (it is GC 10.1: the v2.1 form is for GC 9.4.3, 9.4.4, 9.5.0 and GC 11 and later): ASIC_Init
//     (command table 0) with the boot engine and memory clocks of firmware_info in a 16-dword parameter space, and no PSP bootloader wait
//     (that is step 1 of the v2.1 form only; the legacy form has no pre-step on a chip without DCN 1.0);
//   - after a reset, post_after_reset() also clears ATOM_S3_ASIC_GUI_ENGINE_HUNG.
//
// The interpreter reaches the chip through AmdNavi1xAtomHost: registers by dword index through amd_core's MMIO (beyond the BAR through the
// PCIE pair), the GPU's own PCI configuration space through IPciBus, and no PLL or MC operand space (amdgpu has none on SOC15 chips: such
// accesses read 0 and are counted by the interpreter).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomInterpreter.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomPost.hpp"

namespace hardware::amd_navi1x {

inline constexpr uint32_t kPciConfigBytes = 4096;   // PCI Express extended configuration space

class AmdNavi1xAtomHost final : public amd_atom::IAmdAtomHost {
 public:
  // `pci` may be null (no configuration access: every config operand is refused).
  AmdNavi1xAtomHost(amd_core::AmdCoreMmio& mmio, const IPciBus* pci, PciAddress function) : mmio_(mmio), pci_(pci), function_(function) {}

  uint32_t read_register(uint32_t index) override { return mmio_.read(index); }
  void write_register(uint32_t index, uint32_t value) override { mmio_.write(index, value); }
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
  // 1, 2 or 4 bytes inside one configuration dword. A narrower write is a read-modify-write of its dword; at the command register the
  // status half (write-one-to-clear) is written as 0, so that no error bit is cleared by accident.
  bool read_config(uint32_t offset, uint8_t bytes, uint32_t* value) override;
  bool write_config(uint32_t offset, uint8_t bytes, uint32_t value) override;

 private:
  amd_core::AmdCoreMmio& mmio_;
  const IPciBus* pci_;
  PciAddress function_;
};

enum class PostStep : uint8_t {
  kNone,         // nothing failed
  kScratch,      // 7.5: the image has no usable firmware_info (scratch base)
  kOutOfMemory,  // the interpreter or its FB scratch could not be allocated
  kInterpreter,  // the interpreter refused its configuration
  kAsicInit,     // ASIC_Init failed (no boot clocks, no table, or the run failed: see `error` and `run`)
};
const char* post_step_name(PostStep step);

struct PostReport {
  PostStep step = PostStep::kNone;
  amd_atom::AtomError error = amd_atom::AtomError::None;
  bool needed = false;   // the 7.4 test (or the reset) said the card needed posting
  bool posted = false;   // ASIC_Init ran and succeeded
  uint32_t scratch_base = 0;
  amd_atom::AtomRun run;   // the ASIC_Init run (its failing table and offset)
  bool ok() const { return step == PostStep::kNone; }
};

// 7.1 step 3 on an open image. `after_reset`: the driver has just reset the chip (7.4 rule 5: post unconditionally, then clear the hung
// flag). The interpreter lives only for this call.
[[nodiscard]] PostReport post_card(const amd_atom::AmdAtomImage& image, amd_atom::IAmdAtomHost& host, driver::ITimeSource& time,
                                   allocators::IAllocator& allocator, bool after_reset);

}  // namespace hardware::amd_navi1x
