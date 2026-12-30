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
// Filling the fields of a packet or structure from the generated layouts (IntelXe2CommandTables.hpp, IntelXe2StructureTables.hpp),
// whole or nothing: every setter checks its operand against the field, the first failure is kept, and the caller then writes
// nothing. Shared by IntelXe2Xe3State and IntelXe2GraphicsDevice.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2CommandTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Commands.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_xe2 {

constexpr uint64_t xe2_field_limit(uint16_t bits) { return bits >= 64 ? ~uint64_t{0} : (uint64_t{1} << bits) - 1; }

// The fields of one packet or structure placed `base` dwords into `out` (a zeroed area).
class Xe2Packer {
 public:
  Xe2Packer(ArrayView<uint32_t> out, uint32_t base) : out_(out), base_(base) {}

  bool ok() const { return ok_; }
  void fail() { ok_ = false; }
  void check(bool condition) { ok_ = ok_ && condition; }

  // `value` into `field`; refused when it does not fit.
  void set(cmd::CmdField field, uint64_t value) {
    if (value > xe2_field_limit(field.bits)) [[unlikely]] {
      ok_ = false;
      return;
    }
    put(field, value);
  }
  void flag(cmd::CmdField field, bool value) { put(field, value ? 1 : 0); }
  // A two's-complement value into a signed field of `field.bits` bits.
  void set_signed(cmd::CmdField field, int64_t value) {
    const int64_t half = int64_t{1} << (field.bits - 1);
    if (value < -half || value >= half) [[unlikely]] {
      ok_ = false;
      return;
    }
    put(field, static_cast<uint64_t>(value) & xe2_field_limit(field.bits));
  }
  // An address field holds address bits [shift + bits - 1 : shift] in place: the address must be aligned to the field's first bit
  // (and to `align`, when that is stricter) and fit its top.
  void address(cmd::CmdField field, uint64_t address, uint64_t align = 1) {
    const uint64_t low = (uint64_t{1} << field.shift) - 1;
    const uint32_t top = static_cast<uint32_t>(field.shift) + field.bits;
    if ((address & low) != 0 || (address & (align - 1)) != 0 || (top < 64 && (address >> top) != 0)) [[unlikely]] {
      ok_ = false;
      return;
    }
    put(field, address >> field.shift);
  }
  // A whole dword (array members that the tables give only as their first dword).
  void dword(uint32_t index, uint32_t value) {
    if (base_ + index >= out_.size()) [[unlikely]] {
      ok_ = false;
      return;
    }
    out_[base_ + index] = value;
  }

 private:
  void put(cmd::CmdField field, uint64_t value) {
    uint32_t dw = base_ + field.dw, shift = field.shift, remaining = field.bits;
    while (remaining != 0) {
      const uint32_t take = remaining < 32 - shift ? remaining : 32 - shift;
      const uint32_t mask = take == 32 ? ~0u : (1u << take) - 1;
      if (dw >= out_.size()) [[unlikely]] {
        ok_ = false;
        return;
      }
      // OR-ed in: the area starts zeroed, and the header's bits (which some layouts also list as fields) stay as they are.
      out_[dw] |= (static_cast<uint32_t>(value) & mask) << shift;
      value >>= take;   // a uint64_t, and take is at most 32
      remaining -= take;
      ++dw;
      shift = 0;
    }
  }

  ArrayView<uint32_t> out_;
  uint32_t base_;
  bool ok_ = true;
};

// The longest packet a writer below builds in its scratch area (EXECUTE_INDIRECT_DISPATCH_2).
inline constexpr uint32_t kXe2PackerMaxDwords = 69;

// Writes a fixed-length packet built by `fill(packer, dwords)` into the writer: whole or nothing.
template <typename Fill>
[[nodiscard]] bool xe2_emit_packet(Xe2CommandWriter& w, uint32_t header, uint32_t length, Fill&& fill) {
  uint32_t scratch[kXe2PackerMaxDwords] = {};
  if (length == 0 || length > kXe2PackerMaxDwords) [[unlikely]] return w.refuse();
  ArrayView<uint32_t> view(scratch, length);
  view[0] = header;
  Xe2Packer p(view, 0);
  fill(p, view);
  if (!p.ok()) [[unlikely]] return w.refuse();
  return w.raw(ArrayView<const uint32_t>(scratch, length));
}

}  // namespace hardware::intel_xe2
