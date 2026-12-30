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

// The fixed-length MFX command under construction that the decode (IntelGen7Mfx) and encode (IntelGen7Mfc) builders share: the
// dwords zeroed, the header with its length, each field placed only when its value fits, and the command written whole or not at all.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Layouts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_gen7::mfx_detail {

// The longest command built on the stack (JPEG_HUFF_TABLE_STATE: 53, AVC_WEIGHTOFFSET_STATE: 98).
inline constexpr uint32_t kMaxCommandWords = 128;

struct MfxCommand {
  uint32_t words[kMaxCommandWords] = {};
  uint32_t dwords = 0;
  bool fits = true;

  MfxCommand(uint32_t header, uint32_t length) : dwords(length) {
    if (length < 2 || length > kMaxCommandWords) [[unlikely]] {
      fits = false;
      dwords = 0;
      return;
    }
    words[0] = header | (length - 2u);
  }
  void put(const layout::Field& field, uint32_t value) {
    if (!field.fits(value) || field.dword >= dwords) [[unlikely]] {
      fits = false;
      return;
    }
    words[field.dword] |= field.place(value);
  }
  // A signed value in a two's-complement field.
  void put_signed(const layout::Field& field, int32_t value) {
    const int32_t lo = -(int32_t(1) << (field.bits - 1)), hi = (int32_t(1) << (field.bits - 1)) - 1;
    if (value < lo || value > hi || field.dword >= dwords) [[unlikely]] {
      fits = false;
      return;
    }
    words[field.dword] |= field.place(uint32_t(value) & ((1u << field.bits) - 1u));
  }
  // A whole dword (an address or an inline-data word).
  void set(uint32_t dword, uint32_t value) {
    if (dword >= dwords) [[unlikely]] {
      fits = false;
      return;
    }
    words[dword] = value;
  }
  [[nodiscard]] intel_mem::MemStatus emit(intel_mem::IntelMemCommandWriter& w) const {
    if (!fits) [[unlikely]] return intel_mem::MemStatus::BadArgument;
    if (!w.room(dwords)) [[unlikely]] return intel_mem::MemStatus::NoSpace;
    return w.emit(ArrayView<const uint32_t>(words, dwords)) ? intel_mem::MemStatus::Ok : intel_mem::MemStatus::NoSpace;
  }
};

}  // namespace hardware::intel_gen7::mfx_detail
