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

// The register windows of docs/Hardware/AMD/EvergreenNorthernIslands.md section 6 that RadeonKmsCore's AmdRadeonRegisterAccess does not
// already serve, and the read-register whitelist of 6.4.
//
// The CG (0x8F8/0x8FC), PIF PHY (0x8/0xC, 0x10/0x14), RCU (0x100/0x104) and Trinity SMC (0x200/0x204) pairs are RadeonKmsCore's
// IndexSpace::Cg, PifPhy0, PifPhy1, Rcu and Smc, each with its own lock. The discrete chips' SMC SRAM window shares the offsets of the
// Trinity pair but has other rules (8.5): a byte address in bits 15:0 with AUTO_INC_DIS in bit 16, dword-aligned accesses, an SRAM limit
// (0x8000 on Evergreen/BTC, 0xC000 on Cayman), and big-endian contents. It is AmdEvergreenSmcSram below.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenChip.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_evergreen {

// 8.5 / 6.1: the SMC SRAM window of a discrete chip. Every access writes the address (with AUTO_INC_DIS) before its data dword, and
// the whole pair is held under one lock, so threads cannot interleave between an address and its data. Not for interrupt context.
class AmdEvergreenSmcSram {
 public:
  AmdEvergreenSmcSram(driver::IRegisterSpace& mmio, uint32_t limit_bytes) : mmio_(mmio), limit_(limit_bytes) {}
  AmdEvergreenSmcSram(const AmdEvergreenSmcSram&) = delete;
  AmdEvergreenSmcSram& operator=(const AmdEvergreenSmcSram&) = delete;

  uint32_t limit() const { return limit_; }
  // One dword at a byte address (dword aligned, below the limit); false and nothing touched otherwise.
  [[nodiscard]] bool write(uint32_t address, uint32_t value);
  [[nodiscard]] bool read(uint32_t address, uint32_t* value);
  // 8.5 step 2: every dword from 0 to the limit set to 0.
  void clear();
  // 8.5 step 3: `bytes` copied to SRAM from `address` (dword aligned), each dword assembled big-endian (b0 << 24 | ... | b3); a trailing
  // partial dword is merged into the SRAM's current contents. The whole range is checked against the limit first: false, and nothing
  // written, when it does not fit.
  [[nodiscard]] bool copy_big_endian(uint32_t address, ConstByteView bytes);

 private:
  [[nodiscard]] bool fits(uint32_t address, uint64_t bytes) const;
  void select(uint32_t address);
  driver::IRegisterSpace& mmio_;
  uint32_t limit_;
  kernel::Mutex lock_;
};

// 6.4: whether user space may read `reg` through the info request (GRBM_STATUS, _SE0, _SE1, SRBM_STATUS, SRBM_STATUS2,
// DMA_STATUS_REG and on the Cayman path its DMA1 copy, UVD_STATUS).
bool read_register_allowed(const AmdEvergreenChip& chip, uint32_t reg);

}  // namespace hardware::amd_evergreen
