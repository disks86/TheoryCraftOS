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

// The GGUF model file: a head with named values (the model's shape, its tokenizer, its chat template) and the list of its tensors, then the tensors' data.
// Only the head is kept in memory; the data is read from the source when it is needed (WeightStore.hpp). Files are downloaded, so nothing in them is trusted.
#pragma once
#include "Ai/ModelSource.hpp"
#include "Ai/TensorType.hpp"
#include "ObjectContainer/Dictionary.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/String.hpp"

namespace ai {

struct TensorInfo {
  StringView name;
  TensorType type = TensorType::F32;
  uint64_t dimensions[4] = {1, 1, 1, 1};      // the first is the row length
  uint64_t offset = 0;                        // in the file
  uint64_t bytes = 0;
  uint64_t columns() const { return dimensions[0]; }
  uint64_t rows() const { return dimensions[1]; }
};

// An array among the named values, read from its start to its end.
class GgufArray {
 public:
  GgufArray() = default;
  GgufArray(uint32_t type, uint64_t count, ConstByteView data) : data_(data), count_(count), type_(type) {}
  uint64_t count() const { return count_; }
  bool holds_text() const { return type_ == 8; }
  // The next item; false at the end or if the items are of another kind.
  bool next_text(StringView* out);
  bool next_number(double* out);

 private:
  ConstByteView data_;
  uint64_t count_ = 0, at_ = 0;
  uint32_t type_ = 0;
};

class GgufFile {
 public:
  explicit GgufFile(allocators::IAllocator& allocator) : head_(allocator), values_(allocator), tensors_(allocator), names_(allocator) {}

  // Reads the head. `source` must outlive this. False with *error (plain words) if this is no GGUF file or a damaged one.
  [[nodiscard]] bool open(IModelSource& source, String* error);
  IModelSource& source() const { return *source_; }

  bool has(StringView key) const { return find(key) != nullptr; }
  StringView text(StringView key) const;                          // "" if it is not there
  uint64_t integer(StringView key, uint64_t fallback) const;      // (any number or truth value; of an array, the first item)
  double number(StringView key, double fallback) const;
  bool boolean(StringView key, bool fallback) const { return integer(key, fallback) != 0; }
  GgufArray array(StringView key) const;                          // an empty one if it is not there

  ArrayView<const TensorInfo> tensors() const { return tensors_.view(); }
  const TensorInfo* tensor(StringView name) const;                // nullptr if there is none
  uint64_t tensor_bytes() const { return tensor_bytes_; }         // of all together

 private:
  struct NamedValue {
    StringView key;
    uint32_t type = 0;
    uint64_t offset = 0;      // in head_
  };
  enum class Parsed : uint8_t { Ok, NeedsMore, Damaged };
  Parsed parse(uint64_t* data_start);
  const NamedValue* find(StringView key) const;

  IModelSource* source_ = nullptr;
  ByteBuffer head_;
  List<NamedValue> values_;
  List<TensorInfo> tensors_;
  Dictionary<uint64_t, uint32_t> names_;      // a hash of the name: the tensor's number (a clash makes the file refused)
  uint64_t tensor_bytes_ = 0;
};

// A hash of some text (FNV-1a), for tables keyed by text.
constexpr uint64_t hash_text(StringView text) {
  uint64_t h = 0xCBF29CE484222325ull;
  for (const char c : text) h = (h ^ static_cast<uint8_t>(c)) * 0x100000001B3ull;
  return h;
}

}  // namespace ai
