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

// Where a model's bytes are read from. A model is one long file (GGUF) to everything that reads it, but is kept as several: the primary volume is FAT32,
// whose files end at 4 GiB (ModelStore.hpp).
#pragma once
#include <stdint.h>
#include "FileSystem/IFile.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Move.hpp"
#include "Utility/UniquePointer.hpp"

namespace ai {

class IModelSource {
 public:
  virtual uint64_t size() const = 0;
  // Fills `out` with the bytes at `offset`; false if they are not all there or could not be read. Safe from several threads at once.
  [[nodiscard]] virtual bool read(uint64_t offset, ByteView out) = 0;

 protected:
  constexpr IModelSource() = default;
  ~IModelSource() = default;
};

// Files joined end to end.
class SplitFileSource final : public IModelSource {
 public:
  explicit SplitFileSource(allocators::IAllocator& allocator) : parts_(allocator) {}
  [[nodiscard]] bool add(UniquePointer<filesystem::IFile>&& file) {
    if (!file) [[unlikely]] return false;
    Part part;
    part.start = size_;
    part.size = file->size();
    part.file = util::move(file);
    size_ += part.size;
    return parts_.push_back(util::move(part));
  }
  uint64_t size() const override { return size_; }
  bool read(uint64_t offset, ByteView out) override {
    if (offset > size_ || out.size() > size_ - offset) [[unlikely]] return false;
    for (Part& part : parts_.view()) {
      if (out.empty()) break;
      if (offset - part.start >= part.size) continue;      // (a part behind the offset or, as the difference wraps, ahead of it)
      const uint64_t here = offset - part.start;
      const ByteView piece = out.at_most(part.size - here);
      uint64_t done = 0;
      if (part.file->read(here, piece, &done) != filesystem::Status::Ok || done != piece.size()) [[unlikely]] return false;
      offset += piece.size();
      out = out.dropped(piece.size());
    }
    return out.empty();
  }

 private:
  struct Part {
    uint64_t start = 0, size = 0;
    UniquePointer<filesystem::IFile> file;
  };
  List<Part> parts_;
  uint64_t size_ = 0;
};

}  // namespace ai
