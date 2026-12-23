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

// The register access the Gen7 code programs through: 32-bit reads and writes of BAR 0 by offset, which may fail (a forcewake that did
// not come, a full GT FIFO). In the driver it is the MemoryAndSubmission unit's uncore (forcewake and the GT FIFO per access, section 6
// of docs/Hardware/Intel/Gen7IvyBridgeHaswell.md); register lists that run with every well already held (section 7 step 3) may use the
// raw form over the BAR.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"

namespace hardware::intel_gen7 {

class IIntelGen7Mmio {
 public:
  [[nodiscard]] virtual bool read32(uint32_t offset, uint32_t* value) = 0;
  [[nodiscard]] virtual bool write32(uint32_t offset, uint32_t value) = 0;

 protected:
  ~IIntelGen7Mmio() = default;
};

// Through the MemoryAndSubmission uncore: each access takes the forcewake wells its register needs and waits for GT FIFO room.
class IntelGen7UncoreMmio final : public IIntelGen7Mmio {
 public:
  explicit IntelGen7UncoreMmio(intel_mem::IntelMemUncore& uncore) : uncore_(uncore) {}
  bool read32(uint32_t offset, uint32_t* value) override { return uncore_.read32(offset, value); }
  bool write32(uint32_t offset, uint32_t value) override { return uncore_.write32(offset, value); }

 private:
  intel_mem::IntelMemUncore& uncore_;
};

// Straight to the BAR: only while the caller holds every forcewake well (section 7 steps 3 to 12) or for registers outside the wells.
class IntelGen7RawMmio final : public IIntelGen7Mmio {
 public:
  explicit IntelGen7RawMmio(driver::IRegisterSpace& bar0) : bar0_(bar0) {}
  bool read32(uint32_t offset, uint32_t* value) override {
    *value = bar0_.read32(offset);
    return true;
  }
  bool write32(uint32_t offset, uint32_t value) override {
    bar0_.write32(offset, value);
    return true;
  }

 private:
  driver::IRegisterSpace& bar0_;
};

}  // namespace hardware::intel_gen7
