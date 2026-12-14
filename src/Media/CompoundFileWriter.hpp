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

#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/StringView.hpp"

// A writer of compound files ([MS-CFB], "OLE2 structured storage", what Media/CompoundFile.hpp reads): version 3, 512-byte sectors, a root
// storage holding named streams. Streams shorter than the 4096-byte cutoff go into the mini stream (64-byte sectors chained by the mini
// allocation table), the others into sectors of their own; the allocation table grows DIFAT sectors when it needs more than the 109 sectors
// the header lists. The directory is a red-black tree ordered as the specification compares names (the shorter name first, then the code
// units upper-cased), balanced, its deepest level red. The output depends only on what was added: no time stamps, and every class id is
// zero unless one is given for the root.
namespace media {

enum class CompoundWriteStatus : uint8_t {
  Ok,
  OutOfMemory,
  TooLarge,     // more than kMaxStreams streams, or more than kMaxBytes of data
  BadName,      // empty, longer than 31 UTF-16 code units, not UTF-8, or holding '/', '\\', ':' or '!'
  Duplicate,    // a stream of the same name (as the specification compares names: case does not matter) was added before
};

class CompoundFileWriter {
 public:
  static constexpr uint32_t kMaxStreams = 4096;
  static constexpr uint64_t kMaxBytes = 0x7FFFFFFFull;      // all streams together (version 3 keeps 32-bit sizes)

  explicit CompoundFileWriter(allocators::IAllocator& allocator) : streams_(allocator), data_(allocator) {}

  // The class id the root storage carries (an application's CLSID, in its stored byte order). Zero by default.
  void set_root_class_id(const uint8_t (&class_id)[16]) { ArrayView<uint8_t>(root_class_).copy_from(ConstByteView(class_id)); }

  // Adds a stream to the root storage, copying `data`. The name is UTF-8 (a control character such as the "\x01" of "\x01CompObj" or the
  // "\x05" of "\x05SummaryInformation" is written as is).
  [[nodiscard]] CompoundWriteStatus add_stream(StringView name, ConstByteView data);

  // Replaces `*out` with the file. On failure `*out` is empty.
  [[nodiscard]] CompoundWriteStatus finish(ByteBuffer* out) const;

 private:
  struct Stream {
    uint16_t name[32] = {};
    uint32_t name_units = 0;
    uint64_t offset = 0;      // in data_
    uint64_t size = 0;
  };

  List<Stream> streams_;
  ByteBuffer data_;
  uint8_t root_class_[16] = {};
};

}  // namespace media
