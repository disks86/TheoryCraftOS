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

// The video BIOS interpreter of an R600/R700 as the display and power code reach it (docs/Hardware/AMD/R600R700.md 6 and 12; the ATOM
// interface of docs/Hardware/AMD/AtomBios.md 6.1, 6.2 and 8.7; RadeonKmsCore.md 12.5).
//
// One interpreter per GPU (the AtomBios unit's AmdAtomInterpreter) serves both the power management (AmdR600AtomDpmBios) and the
// display tables of RadeonKmsCore (AmdRadeonAtomCrtc, AmdRadeonAtomEncoder, AmdRadeonAtomPll, AmdRadeonAtomI2c), which call through
// IAmdRadeonAtomRunner: AmdR600AtomRunner is that runner over the interpreter, so every table of the card runs under the one context
// mutex of AtomBios.md 6.2 (the scratch copy-out of a run included).
//
// AmdR600AtomHost is the interpreter's view of the GPU (6.1): registers by dword index through AmdR600Mmio (MM_INDEX beyond the mapped
// size, R600R700.md 6.1), no PLL space (R600 and later have none: the interpreter counts such an access), the memory-controller space
// through the RS780/RS880 index pair (6.4; the other chips have the MC registers in MMIO, which the tables reach as registers), and the
// GPU's own PCI configuration space.
#pragma once
#include <stdint.h>
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomInterpreter.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Mmio.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAtomCall.hpp"

namespace hardware::amd_r600 {

class AmdR600AtomHost final : public amd_atom::IAmdAtomHost {
 public:
  // `pci` may be null (no configuration access: the interpreter reads 0 and counts it).
  AmdR600AtomHost(AmdR600Mmio& mmio, const IPciBus* pci, PciAddress address) : mmio_(mmio), pci_(pci), address_(address) {}

  uint32_t read_register(uint32_t index) override;
  void write_register(uint32_t index, uint32_t value) override;
  bool read_pll(uint8_t index, uint32_t* value) override;
  bool write_pll(uint8_t index, uint32_t value) override;
  bool read_mc(uint8_t index, uint32_t* value) override;
  bool write_mc(uint8_t index, uint32_t value) override;
  bool read_config(uint32_t offset, uint8_t bytes, uint32_t* value) override;
  bool write_config(uint32_t offset, uint8_t bytes, uint32_t value) override;

  // Register indices whose byte offset does not fit the 32-bit register space (read 0, write dropped).
  uint32_t out_of_range() const { return __atomic_load_n(&out_of_range_, __ATOMIC_RELAXED); }

  // The highest dword index a register access may use (the byte offset must fit 32 bits).
  static constexpr uint32_t kMaxRegisterIndex = 0x3FFFFFFFu;
  // The configuration space a table may reach (the standard header and the capabilities; PCIe extended space is not reached
  // through IPciBus).
  static constexpr uint32_t kConfigBytes = 256;

 private:
  [[nodiscard]] bool config_access(uint32_t offset, uint8_t bytes) const;
  bool indexed_mc() const;

  AmdR600Mmio& mmio_;
  const IPciBus* pci_;
  PciAddress address_;
  uint32_t out_of_range_ = 0;   // atomic
};

class AmdR600AtomRunner final : public amd_radeon::IAmdRadeonAtomRunner {
 public:
  // The interpreter must be initialized; both must outlive the runner.
  AmdR600AtomRunner(amd_atom::AmdAtomInterpreter& interpreter, const amd_atom::AmdAtomImage& image)
      : interpreter_(interpreter), image_(image) {}

  [[nodiscard]] bool table_revision(uint32_t index, uint8_t* frev, uint8_t* crev) override;
  [[nodiscard]] amd_radeon::AtomCall run(uint32_t index, amd_radeon::AtomArgs& args, uint32_t scratch_offset, ByteView scratch_out) override;
  using IAmdRadeonAtomRunner::run;

  uint32_t failures() const { return __atomic_load_n(&failures_, __ATOMIC_RELAXED); }
  // The last failed run (table, image offset, error), for the status text and the log.
  amd_atom::AtomRun last_failure() const;

 private:
  amd_atom::AmdAtomInterpreter& interpreter_;
  const amd_atom::AmdAtomImage& image_;
  uint32_t failures_ = 0;   // atomic
  mutable kernel::Mutex failure_lock_;
  amd_atom::AtomRun last_failure_;
};

}  // namespace hardware::amd_r600
