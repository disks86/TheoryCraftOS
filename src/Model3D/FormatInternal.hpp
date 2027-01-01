/*
 * TheoryCraftOS - a minimal UEFI x86_64 operating system.
 * Copyright (C) 2026 Christopher Schaefer
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Affero General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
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

// Helpers shared by the model format readers and writers (Stl.cpp, Ply.cpp, Gltf.cpp, Collada.cpp, X3d.cpp,
// ThreeMf.cpp, Formats.cpp). Header only so that each format file compiles on its own.
#pragma once
#include <stdint.h>
#include "Model3D/Scene.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/String.hpp"
#include "Utility/StringView.hpp"

namespace model3d::format_detail {

inline bool fail(String* error, StringView message) {
  if (error) {
    if (!error->assign(message)) return false;
  }
  return false;
}

inline bool is_space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }
inline char lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }

inline bool ends_with_ci(StringView path, StringView suffix) {
  if (path.size() < suffix.size()) return false;
  const uint64_t start = path.size() - suffix.size();
  for (uint64_t i = 0; i < suffix.size(); ++i)
    if (lower(path[start + i]) != lower(suffix[i])) return false;
  return true;
}

// The next space-separated token of `rest`, which is moved past it.
inline bool next_token(StringView* rest, StringView* token) {
  uint64_t i = 0;
  while (i < rest->size() && (rest->data()[i] == ' ' || rest->data()[i] == '\t')) ++i;
  if (i >= rest->size()) {
    *rest = StringView();
    return false;
  }
  const uint64_t start = i;
  while (i < rest->size() && rest->data()[i] != ' ' && rest->data()[i] != '\t') ++i;
  *token = StringView(rest->data() + start, i - start);
  *rest = StringView(rest->data() + i, rest->size() - i);
  return true;
}

// Trims spaces, tabs, CR and LF from both ends.
inline StringView trim(StringView text) {
  uint64_t begin = 0, end = text.size();
  while (begin < end && is_space(text.data()[begin])) ++begin;
  while (end > begin && is_space(text.data()[end - 1])) --end;
  return text.substr(begin, end - begin);
}

// Bounds-checked little- or big-endian reads from an untrusted byte view.
class BinaryReader {
 public:
  BinaryReader(ConstByteView data, bool big_endian = false) : data_(data), big_(big_endian) {}
  uint64_t size() const { return data_.size(); }
  uint64_t at() const { return at_; }
  bool big_endian() const { return big_; }
  bool seek(uint64_t offset) {
    if (offset > data_.size()) return false;
    at_ = offset;
    return true;
  }
  bool skip(uint64_t count) { return count <= data_.size() - at_ && ((at_ += count), true); }
  bool u8(uint8_t* out) {
    if (data_.size() - at_ < 1) return false;
    *out = data_.data()[at_++];
    return true;
  }
  bool u16(uint16_t* out) {
    uint8_t b[2];
    if (!bytes(2, b)) return false;
    *out = big_ ? static_cast<uint16_t>((b[0] << 8) | b[1]) : static_cast<uint16_t>(b[0] | (b[1] << 8));
    return true;
  }
  bool u32(uint32_t* out) {
    uint8_t b[4];
    if (!bytes(4, b)) return false;
    *out = big_ ? (static_cast<uint32_t>(b[0]) << 24) | (static_cast<uint32_t>(b[1]) << 16) | (static_cast<uint32_t>(b[2]) << 8) | b[3]
                : static_cast<uint32_t>(b[0]) | (static_cast<uint32_t>(b[1]) << 8) | (static_cast<uint32_t>(b[2]) << 16) | (static_cast<uint32_t>(b[3]) << 24);
    return true;
  }
  bool f32(float* out) {
    uint32_t bits = 0;
    if (!u32(&bits)) return false;
    float value = 0;
    for (uint32_t i = 0; i < 4; ++i) reinterpret_cast<uint8_t*>(&value)[i] = static_cast<uint8_t>(bits >> (8 * i));
    if (!(value == value)) return false;
    *out = value;
    return true;
  }
  bool bytes(uint64_t count, uint8_t* out) {
    ConstByteView piece;
    if (!data_.try_subview(at_, count, &piece)) return false;
    for (uint64_t i = 0; i < count; ++i) out[i] = piece[i];
    at_ += count;
    return true;
  }

 private:
  ConstByteView data_;
  bool big_ = false;
  uint64_t at_ = 0;
};

inline bool append_f32_le(String* out, float value) {
  uint32_t bits = 0;
  for (uint32_t i = 0; i < 4; ++i) bits |= static_cast<uint32_t>(reinterpret_cast<const uint8_t*>(&value)[i]) << (8 * i);
  return out->push_back(static_cast<char>(bits)) && out->push_back(static_cast<char>(bits >> 8)) && out->push_back(static_cast<char>(bits >> 16)) &&
         out->push_back(static_cast<char>(bits >> 24));
}

// Appends a float with enough precision for binary-format text (four decimals, like append_float).
inline bool appending_float(String* out, float value) { return append_float(out, value); }

// Names an imported object (unique among `objects`), trimming to kMaxNameBytes.
inline bool add_imported_object(List<UniquePointer<Object3D>>* objects, UniquePointer<Object3D>&& owned, int32_t* selected) {
  if (!owned) return false;
  if (objects->count() >= kMaxObjects) return false;
  Object3D* raw = owned.get();
  if (raw->name.empty() && !raw->name.assign(StringView("Object"))) return false;
  if (raw->name.size() > kMaxNameBytes) raw->name.truncate(kMaxNameBytes);
  // Make the name unique in the scene (the same suffix rule as Scene::unique_name).
  bool taken = true;
  uint32_t suffix = 0;
  while (taken) {
    taken = false;
    for (uint64_t i = 0; i < objects->count(); ++i) {
      if ((*objects)[i]->name.equals(raw->name.view())) {
        taken = true;
        break;
      }
    }
    if (!taken) break;
    if (++suffix >= 10000) return false;
    // strip a previous ".NNN" suffix
    const StringView view = raw->name.view();
    uint64_t base_len = view.size();
    if (base_len > 4 && view[base_len - 4] == '.') {
      bool digits = true;
      for (uint64_t k = 1; k <= 3; ++k)
        if (view[base_len - k] < '0' || view[base_len - k] > '9') digits = false;
      if (digits) base_len -= 4;
    }
    if (!raw->name.assign(view.substr(0, base_len)) || !raw->name.push_back('.')) return false;
    const char digits[3] = {static_cast<char>('0' + (suffix / 100) % 10), static_cast<char>('0' + (suffix / 10) % 10),
                            static_cast<char>('0' + suffix % 10)};
    if (!raw->name.append(StringView(digits, 3))) return false;
  }
  if (!objects->push_back(static_cast<UniquePointer<Object3D>&&>(owned))) return false;
  if (selected && *selected < 0) *selected = static_cast<int32_t>(objects->count()) - 1;
  return true;
}

// Appends an XML-escaped string (attribute or text) using the shared XML writer.
[[nodiscard]] bool append_xml(String* out, StringView text, bool attribute);

}  // namespace model3d::format_detail
