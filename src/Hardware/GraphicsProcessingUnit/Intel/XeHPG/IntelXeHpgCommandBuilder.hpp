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

// Writing the fields of the generated command and structure tables (IntelXeHpgCommandTables.hpp) into dwords: a value is checked
// against its field before anything is written (too wide, a misaligned address, a field past the end of the command), so an encoder can
// set every field and test one flag at the end.
//
// XeHpgPacket<N> holds one command of N dwords on the stack, starts with its header and goes to an IntelMemCommandWriter whole or not at
// all. XeHpgFields works on any view (a structure inside a buffer, a variable-length command).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgCommandTables.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_xehpg {

class XeHpgFields {
 public:
  explicit XeHpgFields(ArrayView<uint32_t> dwords) : dw_(dwords) {}

  // Value, Fixed and Float fields: `value` below 2^width, placed at `lo`. InPlace fields (addresses, offsets): `value` keeps its bits,
  // so the bits below `lo` must be zero and the value must end below bit lo + width. A failure writes nothing and is remembered (ok()).
  bool set(Field f, uint64_t value) {
    uint64_t bits = value;
    if (f.kind == FieldKind::InPlace) {
      const uint64_t low = (uint64_t{1} << f.lo) - 1;
      if ((value & low) != 0) [[unlikely]] return fail();
      bits = value >> f.lo;
    }
    if (f.width < 64 && (bits >> f.width) != 0) [[unlikely]] return fail();
    return place(f, bits);
  }
  // Signed fields: two's complement in `width` bits; the value must lie in [-2^(width-1), 2^(width-1)).
  bool set_signed(Field f, int64_t value) {
    if (f.width == 0 || f.width > 64) [[unlikely]] return fail();
    if (f.width < 64) {
      const int64_t limit = int64_t{1} << (f.width - 1);
      if (value < -limit || value >= limit) [[unlikely]] return fail();
    }
    const uint64_t mask = f.width >= 64 ? ~uint64_t{0} : (uint64_t{1} << f.width) - 1;
    return place(f, static_cast<uint64_t>(value) & mask);
  }
  // A boolean field (one bit).
  bool flag(Field f, bool on) { return set(f, on ? 1u : 0u); }
  // The field as stored (InPlace fields shifted back to their address bits).
  uint64_t get(Field f) const {
    if (!fits(f)) return 0;
    uint64_t v = 0;
    uint32_t taken = 0, bit = f.lo, index = f.dword;
    while (taken < f.width) {
      const uint32_t n = (32 - bit) < (f.width - taken) ? (32 - bit) : (f.width - taken);
      const uint64_t part = (uint64_t{dw_[index]} >> bit) & ((uint64_t{1} << n) - 1);
      v |= part << taken;
      taken += n;
      bit = 0;
      ++index;
    }
    return f.kind == FieldKind::InPlace ? v << f.lo : v;
  }
  bool ok() const { return ok_; }
  ArrayView<uint32_t> dwords() const { return dw_; }

 private:
  bool fail() {
    ok_ = false;
    return false;
  }
  bool fits(Field f) const {
    if (f.width == 0 || f.width > 64 || f.lo >= 32) return false;
    const uint32_t last = f.dword + (f.lo + f.width - 1u) / 32u;
    return last < dw_.size();
  }
  bool place(Field f, uint64_t bits) {
    if (!fits(f)) [[unlikely]] return fail();
    uint32_t done = 0, bit = f.lo, index = f.dword;
    while (done < f.width) {
      const uint32_t n = (32 - bit) < (f.width - done) ? (32 - bit) : (f.width - done);
      const uint32_t mask = static_cast<uint32_t>(((uint64_t{1} << n) - 1) << bit);
      const uint32_t part = static_cast<uint32_t>(((bits >> done) << bit) & mask);
      dw_[index] = (dw_[index] & ~mask) | part;
      done += n;
      bit = 0;
      ++index;
    }
    return true;
  }

  ArrayView<uint32_t> dw_;
  bool ok_ = true;
};

template <uint32_t N>
class XeHpgPacket {
 public:
  explicit XeHpgPacket(uint32_t header) { dw_[0] = header; }
  XeHpgPacket(const XeHpgPacket&) = delete;   // fields_ views this object's own dwords
  XeHpgPacket& operator=(const XeHpgPacket&) = delete;
  XeHpgFields& fields() { return fields_; }
  bool set(Field f, uint64_t value) { return fields_.set(f, value); }
  bool set_signed(Field f, int64_t value) { return fields_.set_signed(f, value); }
  bool flag(Field f, bool on) { return fields_.flag(f, on); }
  // A field of a structure embedded at dword `at`.
  bool set_at(uint16_t at, Field f, uint64_t value) { return fields_.set(f.at(at), value); }
  bool ok() const { return fields_.ok(); }
  ArrayView<const uint32_t> view() const { return ArrayView<const uint32_t>(dw_, N); }
  uint32_t operator[](uint32_t i) const { return view()[i]; }
  // The whole command into the writer: false (nothing written) if a field failed or the writer has no room.
  [[nodiscard]] bool emit(intel_mem::IntelMemCommandWriter& w) const { return ok() && w.room(N) && w.emit(view()); }

 private:
  uint32_t dw_[N] = {};
  XeHpgFields fields_{ArrayView<uint32_t>(dw_, N)};
};

}  // namespace hardware::intel_xehpg
