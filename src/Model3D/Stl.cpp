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

// STL (.stl) for the 3D Editor: the public stereolithography format. export_stl() writes the binary form with every
// object's vertices transformed into the scene; import_stl() reads binary or ASCII STL, combines all facets into one
// mesh and rejects damaged input.
#include "Model3D/FormatInternal.hpp"

namespace model3d {

using format_detail::BinaryReader;
using format_detail::fail;

namespace {

bool finite_in_range(float v) { return v == v && v >= -99999.0f && v <= 99999.0f; }

bool keyword_is(StringView token, const char* word) {
  uint64_t i = 0;
  for (; word[i]; ++i) {
    if (i >= token.size() || format_detail::lower(token.data()[i]) != word[i]) return false;
  }
  return i == token.size();
}

// Keeps the vertices of the facets without duplicates (a hash table over the vertex coordinates).
class VertexSet {
 public:
  explicit VertexSet(Mesh* mesh) : mesh_(mesh), buckets_(mesh->allocator()) {}

  bool add(const Vec3& v, uint32_t* index) {
    if (buckets_.empty() && !rehash(1024)) return false;
    if ((mesh_->vertex_count() + 1) * 4 > buckets_.count() * 3) {
      if (!rehash(buckets_.count() * 2)) return false;
    }
    uint64_t at = hash(v) & (buckets_.count() - 1);
    while (buckets_[at] >= 0) {
      const int32_t existing = buckets_[at];
      const Vec3& other = mesh_->vertices()[static_cast<uint64_t>(existing)];
      if (other.x == v.x && other.y == v.y && other.z == v.z) {
        *index = static_cast<uint32_t>(existing);
        return true;
      }
      at = (at + 1) & (buckets_.count() - 1);
    }
    if (mesh_->vertex_count() >= kMaxVertices) return false;
    if (!mesh_->add_vertex(v)) return false;
    const uint32_t fresh = static_cast<uint32_t>(mesh_->vertex_count()) - 1;
    buckets_[at] = static_cast<int32_t>(fresh);
    *index = fresh;
    return true;
  }

 private:
  static uint32_t bits(float v) {
    uint32_t out = 0;
    for (uint32_t i = 0; i < 4; ++i) out |= static_cast<uint32_t>(reinterpret_cast<const uint8_t*>(&v)[i]) << (8 * i);
    return out;
  }
  static uint64_t hash(const Vec3& v) {
    uint64_t h = static_cast<uint64_t>(bits(v.x)) * 0x9E3779B97F4A7C15ull;
    h ^= static_cast<uint64_t>(bits(v.y)) * 0xC2B2AE3D27D4EB4Full;
    h ^= static_cast<uint64_t>(bits(v.z)) * 0x165667B19E3779F9ull;
    h ^= h >> 29;
    return h;
  }
  bool rehash(uint64_t size) {
    if (size > (1u << 24)) return false;
    if (!buckets_.resize(size)) return false;
    for (uint64_t i = 0; i < buckets_.count(); ++i) buckets_[i] = -1;
    for (uint64_t i = 0; i < mesh_->vertex_count(); ++i) {
      uint64_t at = hash(mesh_->vertices()[i]) & (buckets_.count() - 1);
      while (buckets_[at] >= 0) at = (at + 1) & (buckets_.count() - 1);
      buckets_[at] = static_cast<int32_t>(i);
    }
    return true;
  }

  Mesh* mesh_;
  List<int32_t> buckets_;
};

bool parse_ascii(StringView data, allocators::IAllocator& allocator, List<UniquePointer<Object3D>>* objects, String* error) {
  UniquePointer<Object3D> owned = UniquePointer<Object3D>::make(allocator, allocator);
  if (!owned) return fail(error, "Not enough memory to open the STL file.");
  if (!owned->name.assign("STL")) return fail(error, "Not enough memory to open the STL file.");
  owned->color = Scene::palette_color(0);
  Mesh& mesh = owned->mesh;
  VertexSet vertices(&mesh);
  StringView rest = data;
  bool any_solid = false;
  bool in_solid = false, in_facet = false, in_loop = false;
  uint32_t corners[3] = {0, 0, 0};
  uint32_t corner_count = 0;

  while (!rest.empty()) {
    uint64_t line_end = 0;
    while (line_end < rest.size() && rest.data()[line_end] != '\n') ++line_end;
    StringView line(rest.data(), line_end);
    rest = line_end < rest.size() ? StringView(rest.data() + line_end + 1, rest.size() - line_end - 1) : StringView();
    if (!line.empty() && line.data()[line.size() - 1] == '\r') line = line.substr(0, line.size() - 1);
    StringView tokens = format_detail::trim(line);
    if (tokens.empty()) continue;
    StringView keyword;
    if (!format_detail::next_token(&tokens, &keyword)) continue;
    // The rest of the line must hold nothing but spaces after a keyword.
    if (keyword_is(keyword, "solid")) {
      if (in_solid) return fail(error, "The STL file is damaged.");
      in_solid = true;
      any_solid = true;
    } else if (keyword_is(keyword, "endsolid")) {
      if (!in_solid || in_facet || in_loop) return fail(error, "The STL file is damaged.");
      in_solid = false;
    } else if (keyword_is(keyword, "facet")) {
      if (!in_solid || in_facet) return fail(error, "The STL file is damaged.");
      StringView normal_word, nx, ny, nz;
      if (!format_detail::next_token(&tokens, &normal_word) || !keyword_is(normal_word, "normal") || !format_detail::next_token(&tokens, &nx) ||
          !format_detail::next_token(&tokens, &ny) || !format_detail::next_token(&tokens, &nz))
        return fail(error, "The STL file has a damaged facet.");
      float ignore = 0;
      if (!parse_float(nx, &ignore) || !parse_float(ny, &ignore) || !parse_float(nz, &ignore)) return fail(error, "The STL file has a damaged facet.");
      StringView extra;
      if (format_detail::next_token(&tokens, &extra)) return fail(error, "The STL file has a damaged facet.");
      in_facet = true;
      corner_count = 0;
    } else if (keyword_is(keyword, "outer")) {
      StringView loop_word, extra;
      if (!in_facet || in_loop || !format_detail::next_token(&tokens, &loop_word) || !keyword_is(loop_word, "loop") ||
          format_detail::next_token(&tokens, &extra))
        return fail(error, "The STL file is damaged.");
      in_loop = true;
    } else if (keyword_is(keyword, "vertex")) {
      if (!in_loop || corner_count >= 3) return fail(error, "The STL file has a damaged facet.");
      StringView tx, ty, tz, extra;
      Vec3 p;
      if (!format_detail::next_token(&tokens, &tx) || !format_detail::next_token(&tokens, &ty) || !format_detail::next_token(&tokens, &tz) ||
          format_detail::next_token(&tokens, &extra) || !parse_float(tx, &p.x) || !parse_float(ty, &p.y) || !parse_float(tz, &p.z) ||
          !finite_in_range(p.x) || !finite_in_range(p.y) || !finite_in_range(p.z))
        return fail(error, "The STL file has a damaged vertex.");
      uint32_t index = 0;
      if (!vertices.add(p, &index))
        return fail(error, mesh.vertex_count() >= kMaxVertices ? "The STL file is too large." : "Not enough memory to open the STL file.");
      corners[corner_count++] = index;
    } else if (keyword_is(keyword, "endloop")) {
      if (!in_loop || corner_count != 3) return fail(error, "The STL file has a damaged facet.");
      StringView extra;
      if (format_detail::next_token(&tokens, &extra)) return fail(error, "The STL file has a damaged facet.");
      in_loop = false;
    } else if (keyword_is(keyword, "endfacet")) {
      if (!in_facet || in_loop || corner_count != 3) return fail(error, "The STL file has a damaged facet.");
      StringView extra;
      if (format_detail::next_token(&tokens, &extra)) return fail(error, "The STL file has a damaged facet.");
      if (mesh.face_count() >= kMaxFaces) return fail(error, "The STL file is too large.");
      if (!mesh.add_triangle(corners[0], corners[1], corners[2])) return fail(error, "Not enough memory to open the STL file.");
      in_facet = false;
      corner_count = 0;
    } else {
      return fail(error, "The STL file is damaged.");
    }
  }
  if (!any_solid || in_solid || in_facet || in_loop) return fail(error, "The STL file is damaged or cut short.");
  if (mesh.vertex_count() == 0 || mesh.face_count() == 0) return fail(error, "The STL file has no mesh in it.");
  if (!objects->push_back(static_cast<UniquePointer<Object3D>&&>(owned))) return fail(error, "Not enough memory to open the STL file.");
  return true;
}

bool parse_binary(StringView data, allocators::IAllocator& allocator, List<UniquePointer<Object3D>>* objects, String* error) {
  BinaryReader r(ConstByteView(reinterpret_cast<const uint8_t*>(data.data()), data.size()));
  if (!r.skip(80)) return fail(error, "The STL file is damaged or cut short.");
  uint32_t count = 0;
  if (!r.u32(&count)) return fail(error, "The STL file is damaged or cut short.");
  if (count == 0) return fail(error, "The STL file has no mesh in it.");
  if (static_cast<uint64_t>(count) > kMaxFaces) return fail(error, "The STL file is too large.");
  if (84 + static_cast<uint64_t>(count) * 50 > data.size()) return fail(error, "The STL file is damaged or cut short.");
  UniquePointer<Object3D> owned = UniquePointer<Object3D>::make(allocator, allocator);
  if (!owned) return fail(error, "Not enough memory to open the STL file.");
  if (!owned->name.assign("STL")) return fail(error, "Not enough memory to open the STL file.");
  owned->color = Scene::palette_color(0);
  Mesh& mesh = owned->mesh;
  VertexSet vertices(&mesh);
  for (uint32_t i = 0; i < count; ++i) {
    float ignored = 0;
    Vec3 p[3];
    if (!r.f32(&ignored) || !r.f32(&ignored) || !r.f32(&ignored) || !r.f32(&p[0].x) || !r.f32(&p[0].y) || !r.f32(&p[0].z) || !r.f32(&p[1].x) ||
        !r.f32(&p[1].y) || !r.f32(&p[1].z) || !r.f32(&p[2].x) || !r.f32(&p[2].y) || !r.f32(&p[2].z))
      return fail(error, "The STL file is damaged or cut short.");
    uint16_t attribute = 0;
    if (!r.u16(&attribute)) return fail(error, "The STL file is damaged or cut short.");
    for (const Vec3& v : p)
      if (!finite_in_range(v.x) || !finite_in_range(v.y) || !finite_in_range(v.z)) return fail(error, "The STL file has a damaged vertex.");
    uint32_t index[3];
    for (int k = 0; k < 3; ++k) {
      if (!vertices.add(p[k], &index[k]))
        return fail(error, mesh.vertex_count() >= kMaxVertices ? "The STL file is too large." : "Not enough memory to open the STL file.");
    }
    if (!mesh.add_triangle(index[0], index[1], index[2])) return fail(error, "Not enough memory to open the STL file.");
  }
  if (!objects->push_back(static_cast<UniquePointer<Object3D>&&>(owned))) return fail(error, "Not enough memory to open the STL file.");
  return true;
}

}  // namespace

bool Scene::export_stl(String* out) const {
  if (!out) return false;
  uint64_t triangles = 0;
  for (uint64_t i = 0; i < objects_.count(); ++i) {
    const Mesh& mesh = objects_[i]->mesh;
    for (uint64_t f = 0; f < mesh.face_count(); ++f) triangles += mesh.faces()[f].count == 4 ? 2 : 1;
  }
  if (triangles == 0) return false;
  if (triangles > 0xFFFFFFFFull) return false;
  String text(allocator_);
  if (!text.reserve(84 + triangles * 50)) return false;
  char header[80] = {};
  static constexpr char kMagic[] = "TheoryCraftOS 3D Editor binary STL";
  for (uint64_t i = 0; kMagic[i] && i < sizeof header; ++i) header[i] = kMagic[i];
  if (!text.append(StringView(header, sizeof header))) return false;
  const uint32_t count = static_cast<uint32_t>(triangles);
  if (!text.push_back(static_cast<char>(count)) || !text.push_back(static_cast<char>(count >> 8)) ||
      !text.push_back(static_cast<char>(count >> 16)) || !text.push_back(static_cast<char>(count >> 24)))
    return false;
  auto emit = [&](const Vec3& a, const Vec3& b, const Vec3& c) -> bool {
    Vec3 normal;
    if (!normalize(cross(b - a, c - a), &normal)) normal = {0, 0, 0};
    if (!(normal.x == normal.x) || !(normal.y == normal.y) || !(normal.z == normal.z)) normal = {0, 0, 0};
    if (!format_detail::append_f32_le(&text, normal.x) || !format_detail::append_f32_le(&text, normal.y) ||
        !format_detail::append_f32_le(&text, normal.z))
      return false;
    const Vec3 points[3] = {a, b, c};
    for (const Vec3& p : points) {
      if (!format_detail::append_f32_le(&text, p.x) || !format_detail::append_f32_le(&text, p.y) || !format_detail::append_f32_le(&text, p.z))
        return false;
    }
    return text.push_back(0) && text.push_back(0);
  };
  for (uint64_t i = 0; i < objects_.count(); ++i) {
    const Object3D& o = *objects_[i];
    for (uint64_t f = 0; f < o.mesh.face_count(); ++f) {
      const Face& face = o.mesh.faces()[f];
      const Vec3 p0 = o.to_world(o.mesh.vertices()[face.a]);
      const Vec3 p1 = o.to_world(o.mesh.vertices()[face.b]);
      const Vec3 p2 = o.to_world(o.mesh.vertices()[face.c]);
      if (!emit(p0, p1, p2)) return false;
      if (face.count == 4) {
        const Vec3 p3 = o.to_world(o.mesh.vertices()[face.d]);
        if (!emit(p0, p2, p3)) return false;
      }
    }
  }
  return out->assign(text.view());
}

bool Scene::import_stl(StringView data, String* error) {
  if (data.empty()) return fail(error, "The STL file is empty.");
  // Binary detection: the header, the triangle count and the 50 bytes per facet must fit a binary file; an ASCII
  // file starts with "solid" and has text lines instead.
  bool binary = false;
  if (data.size() >= 84) {
    BinaryReader probe(ConstByteView(reinterpret_cast<const uint8_t*>(data.data()), data.size()));
    uint32_t count = 0;
    if (probe.skip(80) && probe.u32(&count) && count > 0 && 84 + static_cast<uint64_t>(count) * 50 == data.size()) binary = true;
  }
  List<UniquePointer<Object3D>> fresh(allocator_);
  const bool ok = binary ? parse_binary(data, allocator_, &fresh, error) : parse_ascii(data, allocator_, &fresh, error);
  if (!ok) return false;
  if (!install(&fresh, 0, false)) return fail(error, "Not enough memory to open the STL file.");
  return true;
}

}  // namespace model3d
