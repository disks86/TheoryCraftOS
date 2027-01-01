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

// PLY (.ply) for the 3D Editor: the public Stanford polygon format. export_ply() writes ASCII PLY with vertex colours
// and triangles/quads; import_ply() reads ASCII, binary little-endian and binary big-endian PLY, vertex positions,
// red/green/blue colours and face index lists (polygons with more than four corners are fan-triangulated).
#include "Model3D/FormatInternal.hpp"

namespace model3d {

using format_detail::BinaryReader;
using format_detail::fail;
using format_detail::is_space;

namespace {

enum class ScalarType : uint8_t { Int8, UInt8, Int16, UInt16, Int32, UInt32, Float32, Float64 };

bool parse_type(StringView name, ScalarType* out) {
  if (name.equals("char") || name.equals("int8")) *out = ScalarType::Int8;
  else if (name.equals("uchar") || name.equals("uint8")) *out = ScalarType::UInt8;
  else if (name.equals("short") || name.equals("int16")) *out = ScalarType::Int16;
  else if (name.equals("ushort") || name.equals("uint16")) *out = ScalarType::UInt16;
  else if (name.equals("int") || name.equals("int32")) *out = ScalarType::Int32;
  else if (name.equals("uint") || name.equals("uint32")) *out = ScalarType::UInt32;
  else if (name.equals("float") || name.equals("float32")) *out = ScalarType::Float32;
  else if (name.equals("double") || name.equals("float64")) *out = ScalarType::Float64;
  else return false;
  return true;
}

bool type_is_float(ScalarType t) { return t == ScalarType::Float32 || t == ScalarType::Float64; }

struct Property {
  String name;
  ScalarType type = ScalarType::Float32;
  ScalarType count_type = ScalarType::UInt8;
  bool is_list = false;
  explicit Property(allocators::IAllocator& a) : name(a) {}
};

struct Element {
  String name;
  uint64_t count = 0;
  List<UniquePointer<Property>> properties;
  explicit Element(allocators::IAllocator& a) : name(a), properties(a) {}
};

struct TokenReader {
  StringView rest;
  explicit TokenReader(StringView text) : rest(text) {}
  bool next(StringView* token) {
    uint64_t i = 0;
    while (i < rest.size() && is_space(rest.data()[i])) ++i;
    if (i >= rest.size()) {
      rest = StringView();
      return false;
    }
    const uint64_t start = i;
    while (i < rest.size() && !is_space(rest.data()[i])) ++i;
    *token = rest.substr(start, i - start);
    rest = rest.substr(i);
    return true;
  }
  bool more() const {
    for (uint64_t i = 0; i < rest.size(); ++i)
      if (!is_space(rest.data()[i])) return true;
    return false;
  }
};

bool ascii_integer(StringView token, bool* negative, uint64_t* magnitude) {
  uint64_t i = 0;
  bool neg = false;
  if (i < token.size() && (token.data()[i] == '-' || token.data()[i] == '+')) {
    neg = token.data()[i] == '-';
    ++i;
  }
  if (i == token.size()) return false;
  uint64_t value = 0;
  for (; i < token.size(); ++i) {
    const char c = token.data()[i];
    if (c < '0' || c > '9') return false;
    if (value > (UINT64_MAX - 9) / 10) return false;
    value = value * 10 + static_cast<uint64_t>(c - '0');
  }
  *negative = neg;
  *magnitude = value;
  return true;
}

struct Input {
  bool ascii = true;
  BinaryReader binary;
  TokenReader tokens;
  Input(ConstByteView data, bool is_ascii, bool big) : ascii(is_ascii), binary(data, big), tokens(StringView()) {}
};

bool read_scalar(Input& in, ScalarType type, double* out) {
  if (in.ascii) {
    StringView token;
    if (!in.tokens.next(&token)) return false;
    if (type_is_float(type)) {
      float value = 0;
      if (!parse_float(token, &value)) return false;
      *out = value;
      return true;
    }
    bool negative = false;
    uint64_t magnitude = 0;
    if (!ascii_integer(token, &negative, &magnitude)) return false;
    switch (type) {
      case ScalarType::Int8:
        if (magnitude > (negative ? 128ull : 127ull)) return false;
        break;
      case ScalarType::UInt8:
        if (negative || magnitude > 255ull) return false;
        break;
      case ScalarType::Int16:
        if (magnitude > (negative ? 32768ull : 32767ull)) return false;
        break;
      case ScalarType::UInt16:
        if (negative || magnitude > 65535ull) return false;
        break;
      case ScalarType::Int32:
        if (magnitude > (negative ? 2147483648ull : 2147483647ull)) return false;
        break;
      case ScalarType::UInt32:
        if (negative || magnitude > 4294967295ull) return false;
        break;
      default: return false;
    }
    *out = negative ? -static_cast<double>(magnitude) : static_cast<double>(magnitude);
    return true;
  }
  switch (type) {
    case ScalarType::Int8: {
      uint8_t v = 0;
      if (!in.binary.u8(&v)) return false;
      *out = static_cast<double>(static_cast<int8_t>(v));
      return true;
    }
    case ScalarType::UInt8: {
      uint8_t v = 0;
      if (!in.binary.u8(&v)) return false;
      *out = static_cast<double>(v);
      return true;
    }
    case ScalarType::Int16: {
      uint16_t v = 0;
      if (!in.binary.u16(&v)) return false;
      *out = static_cast<double>(static_cast<int16_t>(v));
      return true;
    }
    case ScalarType::UInt16: {
      uint16_t v = 0;
      if (!in.binary.u16(&v)) return false;
      *out = static_cast<double>(v);
      return true;
    }
    case ScalarType::Int32: {
      uint32_t v = 0;
      if (!in.binary.u32(&v)) return false;
      *out = static_cast<double>(static_cast<int32_t>(v));
      return true;
    }
    case ScalarType::UInt32: {
      uint32_t v = 0;
      if (!in.binary.u32(&v)) return false;
      *out = static_cast<double>(v);
      return true;
    }
    case ScalarType::Float32: {
      float v = 0;
      if (!in.binary.f32(&v)) return false;
      *out = v;
      return true;
    }
    case ScalarType::Float64: {
      uint8_t b[8];
      if (!in.binary.bytes(8, b)) return false;
      uint64_t bits = 0;
      for (uint32_t i = 0; i < 8; ++i)
        bits |= static_cast<uint64_t>(in.binary.big_endian() ? b[7 - i] : b[i]) << (8 * i);
      double v = 0;
      for (uint32_t i = 0; i < 8; ++i) reinterpret_cast<uint8_t*>(&v)[i] = static_cast<uint8_t>(bits >> (8 * i));
      if (!(v == v)) return false;
      *out = v;
      return true;
    }
  }
  return false;
}

// Reads a non-negative integer count from a scalar value.
bool as_integer(double value, uint64_t limit, uint64_t* out) {
  if (!(value >= 0) || value > static_cast<double>(limit)) return false;
  const uint64_t v = static_cast<uint64_t>(value);
  if (static_cast<double>(v) != value) return false;
  *out = v;
  return true;
}

bool read_property(Input& in, const Property& prop, double* out, uint64_t* list_count) {
  if (!prop.is_list) return read_scalar(in, prop.type, out);
  double count_value = 0;
  if (!read_scalar(in, prop.count_type, &count_value)) return false;
  uint64_t count = 0;
  if (!as_integer(count_value, 1000000, &count)) return false;
  *list_count = count;
  return true;
}

bool skip_item(Input& in, const Element& element) {
  for (uint64_t p = 0; p < element.properties.count(); ++p) {
    const Property& prop = *element.properties[p];
    double value = 0;
    uint64_t count = 0;
    if (!read_property(in, prop, &value, &count)) return false;
    if (prop.is_list) {
      for (uint64_t i = 0; i < count; ++i)
        if (!read_scalar(in, prop.type, &value)) return false;
    }
  }
  return true;
}

bool parse_header(StringView data, allocators::IAllocator& allocator, List<UniquePointer<Element>>* elements, bool* ascii, bool* big, uint64_t* data_offset, String* error) {
  uint64_t at = 0;
  bool first = true, have_format = false;
  while (at < data.size()) {
    uint64_t end = at;
    while (end < data.size() && data.data()[end] != '\n') ++end;
    StringView line = data.substr(at, end - at);
    at = end < data.size() ? end + 1 : end;
    if (!line.empty() && line.data()[line.size() - 1] == '\r') line = line.substr(0, line.size() - 1);
    TokenReader tokens(line);
    StringView keyword;
    if (!tokens.next(&keyword)) continue;
    if (first) {
      if (!keyword.equals("ply")) return fail(error, "This is not a PLY file.");
      first = false;
      continue;
    }
    if (keyword.equals("format")) {
      if (have_format) return fail(error, "The PLY file has a damaged header.");
      StringView format, version, extra;
      if (!tokens.next(&format) || !tokens.next(&version) || tokens.next(&extra)) return fail(error, "The PLY file has a damaged header.");
      if (!version.equals("1.0")) return fail(error, "The PLY file has a version the editor does not read.");
      if (format.equals("ascii")) *ascii = true, *big = false;
      else if (format.equals("binary_little_endian")) *ascii = false, *big = false;
      else if (format.equals("binary_big_endian")) *ascii = false, *big = true;
      else return fail(error, "The PLY file uses a format the editor does not read.");
      have_format = true;
    } else if (keyword.equals("comment") || keyword.equals("obj_info")) {
      // (free text to the end of the line)
    } else if (keyword.equals("element")) {
      StringView name, count_token, extra;
      if (!tokens.next(&name) || !tokens.next(&count_token) || tokens.next(&extra) || name.empty() || name.size() > 64)
        return fail(error, "The PLY file has a damaged header.");
      bool negative = false;
      uint64_t count = 0;
      if (!ascii_integer(count_token, &negative, &count) || negative) return fail(error, "The PLY file has a damaged header.");
      if (elements->count() >= 64) return fail(error, "The PLY file has a damaged header.");
      if (name.equals("vertex") && count > kMaxVertices) return fail(error, "The PLY file is too large.");
      if (name.equals("face") && count > kMaxFaces) return fail(error, "The PLY file is too large.");
      if (count > 10000000) return fail(error, "The PLY file is too large.");
      UniquePointer<Element> owned_element = UniquePointer<Element>::make(allocator, allocator);
      if (!owned_element) return fail(error, "Not enough memory to open the PLY file.");
      if (!owned_element->name.assign(name)) return fail(error, "Not enough memory to open the PLY file.");
      owned_element->count = count;
      if (!elements->push_back(static_cast<UniquePointer<Element>&&>(owned_element))) return fail(error, "Not enough memory to open the PLY file.");
    } else if (keyword.equals("property")) {
      if (elements->count() == 0) return fail(error, "The PLY file has a damaged header.");
      Element& element = *(*elements)[elements->count() - 1];
      if (element.properties.count() >= 128) return fail(error, "The PLY file has a damaged header.");
      StringView type_token;
      if (!tokens.next(&type_token)) return fail(error, "The PLY file has a damaged header.");
      UniquePointer<Property> owned_prop = UniquePointer<Property>::make(allocator, allocator);
      if (!owned_prop) return fail(error, "Not enough memory to open the PLY file.");
      Property& prop = *owned_prop;
      if (type_token.equals("list")) {
        StringView count_type_token, item_type_token, name;
        if (!tokens.next(&count_type_token) || !tokens.next(&item_type_token) || !tokens.next(&name) || name.empty() || name.size() > 64 ||
            !parse_type(count_type_token, &prop.count_type) || !parse_type(item_type_token, &prop.type) || type_is_float(prop.count_type))
          return fail(error, "The PLY file has a damaged header.");
        prop.is_list = true;
        if (!prop.name.assign(name)) return fail(error, "Not enough memory to open the PLY file.");
      } else {
        StringView name;
        if (!tokens.next(&name) || name.empty() || name.size() > 64 || !parse_type(type_token, &prop.type))
          return fail(error, "The PLY file has a damaged header.");
        if (!prop.name.assign(name)) return fail(error, "Not enough memory to open the PLY file.");
      }
      if (!element.properties.push_back(static_cast<UniquePointer<Property>&&>(owned_prop)))
        return fail(error, "Not enough memory to open the PLY file.");
    } else if (keyword.equals("end_header")) {
      if (!have_format || first) return fail(error, "The PLY file has a damaged header.");
      *data_offset = at;
      return true;
    } else {
      return fail(error, "The PLY file has a damaged header.");
    }
  }
  return fail(error, "The PLY file has a damaged or cut-short header.");
}

}  // namespace

bool Scene::export_ply(String* out) const {
  if (!out) return false;
  uint64_t vertices = 0, faces = 0;
  for (uint64_t i = 0; i < objects_.count(); ++i) {
    vertices += objects_[i]->mesh.vertex_count();
    faces += objects_[i]->mesh.face_count();
  }
  if (vertices == 0 || faces == 0) return false;
  String text(allocator_);
  if (!text.append("ply\nformat ascii 1.0\ncomment Created by TheoryCraftOS 3D Editor\nelement vertex ")) return false;
  if (!text.append_uint(vertices) || !text.append("\nproperty float x\nproperty float y\nproperty float z\nproperty uchar red\n"
                                                   "property uchar green\nproperty uchar blue\nelement face ")) return false;
  if (!text.append_uint(faces) || !text.append("\nproperty list uchar int vertex_indices\nend_header\n")) return false;
  for (uint64_t i = 0; i < objects_.count(); ++i) {
    const Object3D& o = *objects_[i];
    const uint64_t r = (o.color >> 16) & 0xFF, g = (o.color >> 8) & 0xFF, b = o.color & 0xFF;
    for (uint64_t v = 0; v < o.mesh.vertex_count(); ++v) {
      const Vec3 p = o.to_world(o.mesh.vertices()[v]);
      if (!append_float(&text, p.x) || !text.push_back(' ') || !append_float(&text, p.y) || !text.push_back(' ') || !append_float(&text, p.z) ||
          !text.push_back(' ') || !text.append_uint(r) || !text.push_back(' ') || !text.append_uint(g) || !text.push_back(' ') ||
          !text.append_uint(b) || !text.push_back('\n'))
        return false;
    }
  }
  uint64_t base = 0;
  for (uint64_t i = 0; i < objects_.count(); ++i) {
    const Object3D& o = *objects_[i];
    for (uint64_t f = 0; f < o.mesh.face_count(); ++f) {
      const Face& face = o.mesh.faces()[f];
      if (!text.append_uint(face.count)) return false;
      for (uint8_t k = 0; k < face.count; ++k) {
        if (!text.push_back(' ') || !text.append_uint(base + face.index(k))) return false;
      }
      if (!text.push_back('\n')) return false;
    }
    base += o.mesh.vertex_count();
  }
  return out->assign(text.view());
}

bool Scene::import_ply(StringView data, String* error) {
  List<UniquePointer<Element>> elements(allocator_);
  bool ascii = true, big = false;
  uint64_t offset = 0;
  if (!parse_header(data, allocator_, &elements, &ascii, &big, &offset, error)) return false;
  if (offset > data.size()) return fail(error, "The PLY file is damaged or cut short.");
  ConstByteView bytes(reinterpret_cast<const uint8_t*>(data.data()), data.size());
  Input in(ascii ? ConstByteView() : bytes.subview(offset, bytes.size() - offset), ascii, big);
  if (ascii) {
    in.tokens = TokenReader(data.substr(offset));
    in.binary = BinaryReader(ConstByteView(), false);
  }
  bool have_vertex = false;
  for (uint64_t e = 0; e < elements.count(); ++e) {
    if (elements[e]->name.equals("vertex")) {
      have_vertex = true;
      break;
    }
  }
  if (!have_vertex) return fail(error, "The PLY file has no vertices.");

  UniquePointer<Object3D> owned = UniquePointer<Object3D>::make(allocator_, allocator_);
  if (!owned) return fail(error, "Not enough memory to open the PLY file.");
  if (!owned->name.assign("PLY")) return fail(error, "Not enough memory to open the PLY file.");
  owned->color = palette_color(0);
  Mesh& mesh = owned->mesh;
  bool have_color = false;
  bool have_face = false;
  bool any_faces = false;

  for (uint64_t e = 0; e < elements.count(); ++e) {
    const Element& element = *elements[e];
    const bool is_vertex = element.name.equals("vertex");
    const bool is_face = element.name.equals("face");
    if (is_vertex) {
      int64_t xi = -1, yi = -1, zi = -1, ri = -1, gi = -1, bi = -1;
      for (uint64_t p = 0; p < element.properties.count(); ++p) {
        const Property& prop = *element.properties[p];
        if (prop.is_list) continue;
        if (prop.name.equals("x")) xi = static_cast<int64_t>(p);
        else if (prop.name.equals("y")) yi = static_cast<int64_t>(p);
        else if (prop.name.equals("z")) zi = static_cast<int64_t>(p);
        else if (prop.name.equals("red")) ri = static_cast<int64_t>(p);
        else if (prop.name.equals("green")) gi = static_cast<int64_t>(p);
        else if (prop.name.equals("blue")) bi = static_cast<int64_t>(p);
      }
      if (xi < 0 || yi < 0 || zi < 0) return fail(error, "The PLY file's vertices have no positions.");
      for (uint64_t item = 0; item < element.count; ++item) {
        double x = 0, y = 0, z = 0, r = 0, g = 0, b = 0;
        for (uint64_t p = 0; p < element.properties.count(); ++p) {
          const Property& prop = *element.properties[p];
          double value = 0;
          uint64_t count = 0;
          if (!read_property(in, prop, &value, &count)) return fail(error, "The PLY file is damaged or cut short.");
          if (prop.is_list) {
            for (uint64_t k = 0; k < count; ++k)
              if (!read_scalar(in, prop.type, &value)) return fail(error, "The PLY file is damaged or cut short.");
            continue;
          }
          const int64_t idx = static_cast<int64_t>(p);
          if (idx == xi) x = value;
          else if (idx == yi) y = value;
          else if (idx == zi) z = value;
          else if (idx == ri) r = value;
          else if (idx == gi) g = value;
          else if (idx == bi) b = value;
        }
        if (!(x == x) || !(y == y) || !(z == z) || x < -99999 || x > 99999 || y < -99999 || y > 99999 || z < -99999 || z > 99999)
          return fail(error, "The PLY file has a damaged vertex.");
        const Vec3 p(static_cast<float>(x), static_cast<float>(y), static_cast<float>(z));
        if (mesh.vertex_count() >= kMaxVertices) return fail(error, "The PLY file is too large.");
        if (!mesh.add_vertex(p)) return fail(error, "Not enough memory to open the PLY file.");
        if (!have_color && ri >= 0 && gi >= 0 && bi >= 0) {
          auto component = [](double v, ScalarType t) -> uint32_t {
            if (type_is_float(t) && v <= 1.0) v *= 255.0;
            if (!(v >= 0)) return 0;
            if (v >= 255) return 255;
            return static_cast<uint32_t>(v + 0.5);
          };
          const uint32_t rr = component(r, element.properties[static_cast<uint64_t>(ri)]->type);
          const uint32_t gg = component(g, element.properties[static_cast<uint64_t>(gi)]->type);
          const uint32_t bb = component(b, element.properties[static_cast<uint64_t>(bi)]->type);
          owned->color = 0xFF000000u | (rr << 16) | (gg << 8) | bb;
          have_color = true;
        }
      }
    } else if (is_face) {
      have_face = true;
      int64_t list_index = -1;
      for (uint64_t p = 0; p < element.properties.count(); ++p) {
        const Property& prop = *element.properties[p];
        if (prop.is_list && (prop.name.equals("vertex_indices") || prop.name.equals("vertex_index"))) list_index = static_cast<int64_t>(p);
      }
      if (list_index < 0) return fail(error, "The PLY file's faces have no vertex indices.");
      for (uint64_t item = 0; item < element.count; ++item) {
        uint32_t corners[64];
        uint64_t corner_count = 0;
        bool read_list = false;
        for (uint64_t p = 0; p < element.properties.count(); ++p) {
          const Property& prop = *element.properties[p];
          double value = 0;
          uint64_t count = 0;
          if (!read_property(in, prop, &value, &count)) return fail(error, "The PLY file is damaged or cut short.");
          if (!prop.is_list) continue;
          if (static_cast<int64_t>(p) == list_index) {
            if (count < 3 || count > 64) return fail(error, "The PLY file has a damaged face.");
            for (uint64_t k = 0; k < count; ++k) {
              double index = 0;
              if (!read_scalar(in, prop.type, &index)) return fail(error, "The PLY file is damaged or cut short.");
              uint64_t at = 0;
              if (!as_integer(index, kMaxVertices, &at) || at >= mesh.vertex_count())
                return fail(error, "The PLY file refers to vertices that are not there.");
              corners[k] = static_cast<uint32_t>(at);
            }
            corner_count = count;
            read_list = true;
          } else {
            for (uint64_t k = 0; k < count; ++k) {
              double ignored = 0;
              if (!read_scalar(in, prop.type, &ignored)) return fail(error, "The PLY file is damaged or cut short.");
            }
          }
        }
        if (!read_list || corner_count < 3) return fail(error, "The PLY file has a damaged face.");
        const uint64_t triangles = corner_count == 4 ? 1 : corner_count - 2;
        if (mesh.face_count() + triangles > kMaxFaces) return fail(error, "The PLY file is too large.");
        bool ok = true;
        if (corner_count == 4) ok = mesh.add_quad(corners[0], corners[1], corners[2], corners[3]);
        else
          for (uint64_t i = 1; i + 1 < corner_count && ok; ++i) ok = mesh.add_triangle(corners[0], corners[i], corners[i + 1]);
        if (!ok) return fail(error, "Not enough memory to open the PLY file.");
        any_faces = true;
      }
    } else {
      for (uint64_t item = 0; item < element.count; ++item)
        if (!skip_item(in, element)) return fail(error, "The PLY file is damaged or cut short.");
    }
  }
  if (!ascii) {
    if (in.binary.at() != in.binary.size()) return fail(error, "The PLY file has extra data after its mesh.");
  } else if (in.tokens.more()) {
    return fail(error, "The PLY file has extra data after its mesh.");
  }
  if (mesh.vertex_count() == 0) return fail(error, "The PLY file has no mesh in it.");
  if (!any_faces) return fail(error, "The PLY file has no faces.");
  (void)have_face;
  List<UniquePointer<Object3D>> fresh(allocator_);
  if (!fresh.push_back(static_cast<UniquePointer<Object3D>&&>(owned))) return fail(error, "Not enough memory to open the PLY file.");
  if (!install(&fresh, 0, false)) return fail(error, "Not enough memory to open the PLY file.");
  return true;
}

}  // namespace model3d
