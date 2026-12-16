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

#include "Maps/VectorTile.hpp"
#include "Maps/Varint.hpp"
#include "Utility/Move.hpp"

namespace maps {

namespace {

constexpr uint32_t kMaxPoints = 1u << 21;      // in one feature

// One field of a Protocol Buffers message.
struct Field {
  uint32_t number = 0, type = 0;      // type 0: a number, 1: eight bytes, 2: bytes, 5: four bytes
  uint64_t value = 0;
  ConstByteView bytes;
};

bool next_field(ByteReader& in, Field* out) {
  uint64_t tag = 0, length = 0;
  if (!read_varint(in, &tag) || tag > UINT32_MAX) [[unlikely]] return false;
  out->number = static_cast<uint32_t>(tag >> 3), out->type = static_cast<uint32_t>(tag & 7);
  switch (out->type) {
    case 0: return read_varint(in, &out->value);
    case 1: out->value = in.le64(); return in.ok();
    case 2:
      if (!read_varint(in, &length)) [[unlikely]] return false;
      out->bytes = in.take(length);
      return in.ok();
    case 5: out->value = in.le32(); return in.ok();
    default: return false;      // (groups: not in tiles)
  }
}

bool parse_value(ConstByteView bytes, TileValue* out) {
  ByteReader in(bytes);
  Field f;
  while (!in.at_end()) {
    if (!next_field(in, &f)) [[unlikely]] return false;
    out->kind = TileValue::Kind::Number;
    switch (f.number) {
      case 1:
        out->kind = TileValue::Kind::Text;
        out->text = StringView(f.bytes);
        break;
      case 2: out->number = __builtin_bit_cast(float, static_cast<uint32_t>(f.value)); break;
      case 3: out->number = __builtin_bit_cast(double, f.value); break;
      case 4: out->number = static_cast<double>(static_cast<int64_t>(f.value)); break;
      case 5: out->number = static_cast<double>(f.value); break;
      case 6: out->number = static_cast<double>(unzigzag(f.value)); break;
      case 7:
        out->kind = TileValue::Kind::Flag;
        out->number = f.value != 0;
        break;
      default: out->kind = TileValue::Kind::None; break;
    }
  }
  return true;
}

bool parse_feature(ConstByteView bytes, TileFeature* out) {
  ByteReader in(bytes);
  Field f;
  while (!in.at_end()) {
    if (!next_field(in, &f)) [[unlikely]] return false;
    if (f.number == 2 && f.type == 2) out->tags = f.bytes;
    else if (f.number == 3 && f.type == 0 && f.value <= 3) out->type = static_cast<ShapeType>(f.value);
    else if (f.number == 4 && f.type == 2) out->geometry = f.bytes;
  }
  return true;
}

}  // namespace

bool TileGeometry::unpack(const TileFeature& feature) {
  points.clear();
  ends.clear();
  ByteReader in(feature.geometry);
  int32_t x = 0, y = 0;      // (they wrap for nonsense, which then is drawn somewhere else)
  bool open = false;         // a part has been begun
  const auto end_part = [&] { return !open || ends.push_back(static_cast<uint32_t>(points.count())); };
  while (!in.at_end()) {
    uint64_t command = 0;
    if (!read_varint(in, &command)) [[unlikely]] return false;
    const uint32_t id = static_cast<uint32_t>(command & 7);
    const uint64_t count = command >> 3;
    if (id == 7) continue;      // (close the ring: a ring ends where the next begins)
    if ((id != 1 && id != 2) || (id == 2 && !open) || count > in.remaining() / 2 || points.count() + count > kMaxPoints) [[unlikely]] return false;
    for (uint64_t i = 0; i < count; ++i) {
      uint64_t dx = 0, dy = 0;
      if (!read_varint(in, &dx) || !read_varint(in, &dy)) [[unlikely]] return false;
      x = static_cast<int32_t>(static_cast<uint32_t>(x) + static_cast<uint32_t>(unzigzag(dx)));
      y = static_cast<int32_t>(static_cast<uint32_t>(y) + static_cast<uint32_t>(unzigzag(dy)));
      if (id == 1) {
        if (!end_part()) [[unlikely]] return false;
        open = true;
      }
      if (!points.push_back(TilePoint{x, y})) [[unlikely]] return false;
    }
  }
  return end_part();
}

int32_t TileLayer::key(StringView wanted) const {
  for (uint64_t i = 0; i < keys.count(); ++i)
    if (keys[i] == wanted) return static_cast<int32_t>(i);
  return -1;
}

TileValue TileLayer::value(const TileFeature& feature, int32_t key) const {
  if (key < 0) return {};
  ByteReader in(feature.tags);
  while (!in.at_end()) {
    uint64_t k = 0, v = 0;
    if (!read_varint(in, &k) || !read_varint(in, &v)) [[unlikely]] return {};
    if (k != static_cast<uint32_t>(key)) continue;
    const TileValue* found = values.get(v);
    return found ? *found : TileValue();
  }
  return {};
}

bool VectorTile::parse_layer(ConstByteView bytes) {
  UniquePointer<TileLayer> made = UniquePointer<TileLayer>::make(allocator_, allocator_);
  if (!made) [[unlikely]] return false;
  TileLayer& layer = *made;
  ByteReader in(bytes);
  Field f;
  while (!in.at_end()) {
    if (!next_field(in, &f)) [[unlikely]] return false;
    if (f.number == 5 && f.type == 0) {
      if (f.value == 0 || f.value > 1u << 20) [[unlikely]] return false;
      layer.extent = static_cast<uint32_t>(f.value);
    }
    if (f.type != 2) continue;
    if (f.number == 1) {
      layer.name = StringView(f.bytes);
    } else if (f.number == 2) {
      TileFeature feature;
      if (!parse_feature(f.bytes, &feature) || !layer.features.push_back(feature)) [[unlikely]] return false;
    } else if (f.number == 3) {
      if (!layer.keys.push_back(StringView(f.bytes))) [[unlikely]] return false;
    } else if (f.number == 4) {
      TileValue value;
      if (!parse_value(f.bytes, &value) || !layer.values.push_back(value)) [[unlikely]] return false;
    }
  }
  return layers_.push_back(util::move(made));
}

bool VectorTile::parse(ConstByteView bytes) {
  layers_.clear();
  bytes_.clear();
  if (!bytes_.append(bytes)) [[unlikely]] return false;
  ByteReader in(bytes_.view());
  Field f;
  while (!in.at_end()) {
    if (!next_field(in, &f) || (f.number == 3 && f.type == 2 && !parse_layer(f.bytes))) [[unlikely]] {
      layers_.clear();
      return false;
    }
  }
  return true;
}

const TileLayer* VectorTile::layer(StringView name) const {
  for (const UniquePointer<TileLayer>& l : layers_.view())
    if (l->name == name) return l.get();
  return nullptr;
}

uint64_t VectorTile::memory_bytes() const {
  uint64_t n = sizeof(*this) + bytes_.size();
  for (const UniquePointer<TileLayer>& l : layers_.view())
    n += sizeof(TileLayer) + l->keys.capacity() * sizeof(StringView) + l->values.capacity() * sizeof(TileValue) + l->features.capacity() * sizeof(TileFeature);
  return n;
}

}  // namespace maps
