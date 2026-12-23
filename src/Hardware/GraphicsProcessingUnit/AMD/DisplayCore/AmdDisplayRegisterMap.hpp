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

// Register access for one display engine (docs/Hardware/AMD/DisplayCore.md sections 4 and 5): a register and instance from the generated
// tables become a byte offset in the GPU's MMIO BAR, (segment base + dword) * 4, and fields are read and changed by name. A register or
// field that the version does not have is an error the caller sees (false), never a write to a wrong address.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayVersion.hpp"

namespace hardware::amd_display {

class AmdDisplayRegisterMap {
 public:
  AmdDisplayRegisterMap(driver::IRegisterSpace& mmio, AmdDisplayRegisterTable table, const AmdDisplaySegmentBases& segments)
      : mmio_(mmio), table_(table), segments_(segments) {}

  // The byte offset of a register instance. False when the version lacks it, the instance does not exist, its segment base is unknown
  // (DCN 6.0 SEG3 before IP discovery set it), or it is an indirect register.
  [[nodiscard]] bool offset(AmdDisplayReg reg, uint32_t instance, uint64_t* out) const;
  [[nodiscard]] bool has(AmdDisplayReg reg, uint32_t instance = 0) const {
    uint64_t ignored = 0;
    return offset(reg, instance, &ignored);
  }
  // The number of instances the version has, and the instance numbers in order.
  [[nodiscard]] uint32_t instance_count(AmdDisplayReg reg) const;

  // The field's place in this version (bits == 0: the version does not have it).
  [[nodiscard]] driver::RegisterField field(AmdDisplayField f) const;
  [[nodiscard]] bool has_field(AmdDisplayField f) const { return field(f).bits != 0; }

  [[nodiscard]] bool read(AmdDisplayReg reg, uint32_t instance, uint32_t* value);
  [[nodiscard]] bool write(AmdDisplayReg reg, uint32_t instance, uint32_t value);
  // Write the register `dwords` dwords after `reg` in the same segment. Only for the register groups whose layout generate_registers.py
  // checks against the companions (the colour LUT banks and matrices, AmdDisplayRegisters.hpp, and the HPO groups): the companions list only a part of
  // them, and the rest sit at the layout's fixed distances. `dwords` is limited to one bank pair.
  [[nodiscard]] bool write_laid_out(AmdDisplayReg reg, uint32_t instance, uint32_t dwords, uint32_t value);
  // The read of the same (the HPO groups of generate_registers.py's HPO_LAYOUTS also use these).
  [[nodiscard]] bool read_laid_out(AmdDisplayReg reg, uint32_t instance, uint32_t dwords, uint32_t* value);
  // Read one field (the register is the field's own).
  [[nodiscard]] bool read_field(AmdDisplayField f, uint32_t instance, uint32_t* value);
  // Read-modify-write of up to four fields of one register in one write. Every field must belong to `reg` and exist in this version.
  struct FieldValue {
    AmdDisplayField field;
    uint32_t value;
  };
  [[nodiscard]] bool update(AmdDisplayReg reg, uint32_t instance, const FieldValue* fields, uint32_t count);
  [[nodiscard]] bool update_field(AmdDisplayField f, uint32_t instance, uint32_t value) {
    const FieldValue one{f, value};
    return update(kAmdDisplayFieldRegister[uint32_t(f)], instance, &one, 1);
  }
  // Wait until the field reads `expected`, polling every interval_us until timeout_us.
  [[nodiscard]] bool poll_field(AmdDisplayField f, uint32_t instance, uint32_t expected, driver::ITimeSource& time, uint64_t timeout_us,
                                uint64_t interval_us, uint32_t* last = nullptr);

  // A value composed from fields of `reg` (no read), for registers written whole.
  [[nodiscard]] bool compose(AmdDisplayReg reg, const FieldValue* fields, uint32_t count, uint32_t* out) const;

  AmdDisplayRegisterTable table() const { return table_; }
  const AmdDisplaySegmentBases& segments() const { return segments_; }
  // IP discovery gives a segment base (DCN 3.2 and later; DCN 6.0 SEG3 has no default).
  void set_segment(uint32_t segment, uint32_t base);
  driver::IRegisterSpace& mmio() { return mmio_; }

 private:
  driver::IRegisterSpace& mmio_;
  AmdDisplayRegisterTable table_;
  AmdDisplaySegmentBases segments_;
};

}  // namespace hardware::amd_display
