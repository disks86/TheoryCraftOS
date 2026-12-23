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

// Field reads of one data table, bounded by the table's declared size (AtomBios.md 7.2: a robust driver checks that every field it reads lies
// inside the table and the image). A field that the declared size does not cover reads as absent (false), never from the bytes after the
// table. `base` moves the reader to a sub-structure (an array element) inside the same table.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomField.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"

namespace hardware::amd_atom {

class AtomTableReader {
 public:
  AtomTableReader(const AmdAtomImage& image, const AtomTable& table) : image_(&image), start_(table.offset), size_(table.size) {}
  // A reader of `bytes` bytes from image offset `start`, cut to the image (for structures a table reaches through offsets of its own).
  AtomTableReader(const AmdAtomImage& image, uint32_t start, uint32_t bytes) : image_(&image), start_(start), size_(0) {
    const uint64_t length = image.bytes().size();
    const uint64_t room = start < length ? length - start : 0;
    size_ = static_cast<uint32_t>(bytes < room ? bytes : room);
  }

  // A reader of the bytes from `base` (relative to this reader's base) to the end of the same table: offsets of its fields count from there.
  // Empty when `base` is beyond the table.
  AtomTableReader at(uint32_t base) const {
    AtomTableReader r = *this;
    const uint64_t moved = uint64_t{base_} + base;
    r.base_ = moved <= size_ ? static_cast<uint32_t>(moved) : size_;
    return r;
  }
  // The same reader, limited to its first `bytes` bytes (a record of declared size, one array element).
  AtomTableReader first(uint32_t bytes) const {
    AtomTableReader r = *this;
    if (bytes < remaining()) r.size_ = base_ + bytes;
    return r;
  }
  // Bytes from the base to the end of the table.
  uint32_t remaining() const { return size_ - base_; }
  bool covers(uint32_t offset, uint32_t bytes) const { return uint64_t{offset} + bytes <= remaining(); }
  bool covers(AtomField field) const { return covers(field.offset, field.bytes); }

  [[nodiscard]] bool u8(uint32_t offset, uint8_t* out) const {
    if (!covers(offset, 1)) [[unlikely]] return false;
    return image_->u8(start_ + base_ + offset, out);
  }
  [[nodiscard]] bool u16(uint32_t offset, uint16_t* out) const {
    if (!covers(offset, 2)) [[unlikely]] return false;
    return image_->u16(start_ + base_ + offset, out);
  }
  [[nodiscard]] bool u32(uint32_t offset, uint32_t* out) const {
    if (!covers(offset, 4)) [[unlikely]] return false;
    return image_->u32(start_ + base_ + offset, out);
  }
  // The field by its descriptor; its width must match the call.
  [[nodiscard]] bool u8(AtomField f, uint8_t* out) const { return f.bytes == 1 && u8(f.offset, out); }
  [[nodiscard]] bool u16(AtomField f, uint16_t* out) const { return f.bytes == 2 && u16(f.offset, out); }
  [[nodiscard]] bool u32(AtomField f, uint32_t* out) const { return f.bytes == 4 && u32(f.offset, out); }
  // Absent fields read as 0: for optional fields whose absence the caller treats like the value 0.
  uint8_t u8_or0(AtomField f) const { uint8_t v = 0; return u8(f, &v) ? v : 0; }
  uint16_t u16_or0(AtomField f) const { uint16_t v = 0; return u16(f, &v) ? v : 0; }
  uint32_t u32_or0(AtomField f) const { uint32_t v = 0; return u32(f, &v) ? v : 0; }

  // The image offset of `offset` inside the reader (for strings and views).
  uint32_t image_offset(uint32_t offset) const { return start_ + base_ + offset; }

 private:
  const AmdAtomImage* image_;   // non-owning, never null (a pointer so that readers can be reassigned while walking an array)
  uint32_t start_;
  uint32_t size_;
  uint32_t base_ = 0;
};

}  // namespace hardware::amd_atom
