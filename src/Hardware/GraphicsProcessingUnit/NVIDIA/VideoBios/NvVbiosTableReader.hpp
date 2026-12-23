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

// Internal helpers of the NvVbios table parsers: reads relative to a table's start, and reads of an entry's fields that tell "the
// entry is too short for this field" (the field is absent) apart from "the entry runs past the image" (truncated).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosPerf.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosRom.hpp"

namespace hardware {
namespace nv_vbios {

class TableReader {
 public:
  TableReader(const NvVbiosRom& rom, uint64_t table) : rom_(rom), table_(table) {}
  [[nodiscard]] bool u8(uint32_t field, uint8_t* out) const { return rom_.rd8(table_ + field, out); }
  [[nodiscard]] bool u16(uint32_t field, uint16_t* out) const { return rom_.rd16(table_ + field, out); }
  [[nodiscard]] bool u32(uint32_t field, uint32_t* out) const { return rom_.rd32(table_ + field, out); }
  [[nodiscard]] bool s16(uint32_t field, int16_t* out) const { return rom_.rds16(table_ + field, out); }

 private:
  const NvVbiosRom& rom_;
  uint64_t table_;
};

class EntryReader {
 public:
  EntryReader(const NvVbiosRom& rom, uint64_t at, uint32_t length) : rom_(rom), at_(at), length_(length) {}
  // False when the field lies beyond the entry (absent) or outside the image (then truncated() turns true).
  [[nodiscard]] bool u8(uint32_t field, uint8_t* out) { return fits(field, 1) && check(rom_.rd8(at_ + field, out)); }
  [[nodiscard]] bool s8(uint32_t field, int8_t* out) { return fits(field, 1) && check(rom_.rds8(at_ + field, out)); }
  [[nodiscard]] bool u16(uint32_t field, uint16_t* out) { return fits(field, 2) && check(rom_.rd16(at_ + field, out)); }
  [[nodiscard]] bool s16(uint32_t field, int16_t* out) { return fits(field, 2) && check(rom_.rds16(at_ + field, out)); }
  [[nodiscard]] bool u32(uint32_t field, uint32_t* out) { return fits(field, 4) && check(rom_.rd32(at_ + field, out)); }
  [[nodiscard]] bool s32(uint32_t field, int32_t* out) {
    uint32_t value = 0;
    if (!u32(field, &value)) return false;
    *out = static_cast<int32_t>(value);
    return true;
  }
  bool truncated() const { return truncated_; }
  // The status of a required field that could not be read.
  NvVbiosTableStatus status() const { return truncated_ ? NvVbiosTableStatus::Truncated : NvVbiosTableStatus::Invalid; }

 private:
  bool fits(uint32_t field, uint32_t bytes) const { return uint64_t{field} + bytes <= length_; }
  bool check(bool ok) {
    if (!ok) [[unlikely]] truncated_ = true;
    return ok;
  }

  const NvVbiosRom& rom_;
  uint64_t at_;
  uint32_t length_;
  bool truncated_ = false;
};

}  // namespace nv_vbios
}  // namespace hardware
