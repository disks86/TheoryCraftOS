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

#include "Model3D/Mesh.hpp"
#include "Math/FloatMath.hpp"

namespace model3d {

namespace {
constexpr double kPi = 3.14159265358979323846;

bool finite(float v) { return v == v && v < 1e30f && v > -1e30f; }

Vec3 from_double(double x, double y, double z) { return {static_cast<float>(x), static_cast<float>(y), static_cast<float>(z)}; }

// A ring of vertices around the z axis, from angle `start` in steps of 2 pi / count. False if memory ran out.
bool add_ring(Mesh* mesh, uint32_t count, float radius, float z) {
  for (uint32_t i = 0; i < count; ++i) {
    const double angle = 2.0 * kPi * static_cast<double>(i) / static_cast<double>(count);
    if (!mesh->add_vertex(from_double(radius * fmath::cos(angle), radius * fmath::sin(angle), z))) return false;
  }
  return true;
}

bool make_plane(Mesh* m) {
  return m->add_vertex({-1, -1, 0}) && m->add_vertex({1, -1, 0}) && m->add_vertex({1, 1, 0}) && m->add_vertex({-1, 1, 0}) && m->add_quad(0, 1, 2, 3);
}

bool make_cube(Mesh* m) {
  static constexpr float kVerts[8][3] = {{-1, -1, -1}, {1, -1, -1}, {1, 1, -1}, {-1, 1, -1}, {-1, -1, 1}, {1, -1, 1}, {1, 1, 1}, {-1, 1, 1}};
  for (const auto& v : kVerts)
    if (!m->add_vertex({v[0], v[1], v[2]})) return false;
  static constexpr uint32_t kQuads[6][4] = {{0, 3, 2, 1}, {4, 5, 6, 7}, {0, 1, 5, 4}, {2, 3, 7, 6}, {0, 4, 7, 3}, {1, 2, 6, 5}};
  for (const auto& q : kQuads)
    if (!m->add_quad(q[0], q[1], q[2], q[3])) return false;
  return true;
}

// A UV sphere: `rings` rings of `segments` quads between two poles.
bool make_sphere(Mesh* m, uint32_t segments, uint32_t rings) {
  if (!m->add_vertex({0, 0, 1})) return false;                       // top pole: 0
  for (uint32_t i = 1; i < rings; ++i) {                              // ring i: 1 + (i - 1) * segments
    const double phi = kPi * static_cast<double>(i) / static_cast<double>(rings);
    if (!add_ring(m, segments, static_cast<float>(fmath::sin(phi)), static_cast<float>(fmath::cos(phi)))) return false;
  }
  const uint32_t bottom = static_cast<uint32_t>(m->vertex_count());
  if (!m->add_vertex({0, 0, -1})) return false;
  auto ring = [&](uint32_t i, uint32_t j) { return 1 + (i - 1) * segments + (j % segments); };
  for (uint32_t j = 0; j < segments; ++j)
    if (!m->add_triangle(0, ring(1, j), ring(1, j + 1))) return false;
  for (uint32_t i = 1; i + 1 < rings; ++i)
    for (uint32_t j = 0; j < segments; ++j)
      if (!m->add_quad(ring(i, j), ring(i + 1, j), ring(i + 1, j + 1), ring(i, j + 1))) return false;
  for (uint32_t j = 0; j < segments; ++j)
    if (!m->add_triangle(ring(rings - 1, j), bottom, ring(rings - 1, j + 1))) return false;
  return true;
}

bool make_cylinder(Mesh* m, uint32_t sides) {
  if (!add_ring(m, sides, 1, -1)) return false;                       // bottom ring: 0 .. sides - 1
  if (!add_ring(m, sides, 1, 1)) return false;                        // top ring: sides .. 2 * sides - 1
  const uint32_t top_center = static_cast<uint32_t>(m->vertex_count());
  if (!m->add_vertex({0, 0, 1})) return false;
  const uint32_t bottom_center = static_cast<uint32_t>(m->vertex_count());
  if (!m->add_vertex({0, 0, -1})) return false;
  for (uint32_t j = 0; j < sides; ++j) {
    const uint32_t j1 = (j + 1) % sides;
    if (!m->add_quad(j, j1, sides + j1, sides + j)) return false;
    if (!m->add_triangle(top_center, sides + j, sides + j1)) return false;
    if (!m->add_triangle(bottom_center, j1, j)) return false;
  }
  return true;
}

bool make_cone(Mesh* m, uint32_t sides) {
  if (!add_ring(m, sides, 1, -1)) return false;                       // base ring: 0 .. sides - 1
  const uint32_t apex = static_cast<uint32_t>(m->vertex_count());
  if (!m->add_vertex({0, 0, 1})) return false;
  const uint32_t base_center = static_cast<uint32_t>(m->vertex_count());
  if (!m->add_vertex({0, 0, -1})) return false;
  for (uint32_t j = 0; j < sides; ++j) {
    const uint32_t j1 = (j + 1) % sides;
    if (!m->add_triangle(j, j1, apex)) return false;
    if (!m->add_triangle(base_center, j1, j)) return false;
  }
  return true;
}

bool make_torus(Mesh* m, uint32_t segments, uint32_t sides, float major, float minor) {
  for (uint32_t i = 0; i < segments; ++i) {
    const double theta = 2.0 * kPi * static_cast<double>(i) / static_cast<double>(segments);
    for (uint32_t j = 0; j < sides; ++j) {
      const double phi = 2.0 * kPi * static_cast<double>(j) / static_cast<double>(sides);
      const double r = major + minor * fmath::cos(phi);
      if (!m->add_vertex(from_double(r * fmath::cos(theta), r * fmath::sin(theta), minor * fmath::sin(phi)))) return false;
    }
  }
  auto at = [&](uint32_t i, uint32_t j) { return (i % segments) * sides + (j % sides); };
  for (uint32_t i = 0; i < segments; ++i)
    for (uint32_t j = 0; j < sides; ++j)
      if (!m->add_quad(at(i, j), at(i + 1, j), at(i + 1, j + 1), at(i, j + 1))) return false;
  return true;
}

}  // namespace

const char* primitive_name(Primitive kind) {
  switch (kind) {
    case Primitive::Plane: return "Plane";
    case Primitive::Cube: return "Cube";
    case Primitive::Sphere: return "UV Sphere";
    case Primitive::Cylinder: return "Cylinder";
    case Primitive::Cone: return "Cone";
    case Primitive::Torus: return "Torus";
  }
  return "Object";
}

Vec3 cross(const Vec3& a, const Vec3& b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
float dot(const Vec3& a, const Vec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
float length(const Vec3& a) { return static_cast<float>(fmath::sqrt(static_cast<double>(dot(a, a)))); }
bool normalize(const Vec3& v, Vec3* out) {
  if (!finite(v.x) || !finite(v.y) || !finite(v.z)) return false;
  const float len = length(v);
  if (!(len > 1e-12f) || !finite(len)) return false;
  *out = v / len;
  return true;
}

bool Mesh::add_vertex(const Vec3& v) {
  if (vertices_.count() >= kMaxVertices || !finite(v.x) || !finite(v.y) || !finite(v.z)) return false;
  return vertices_.push_back(v);
}

bool Mesh::add_triangle(uint32_t a, uint32_t b, uint32_t c) {
  if (faces_.count() >= kMaxFaces || a >= vertices_.count() || b >= vertices_.count() || c >= vertices_.count()) return false;
  Face f;
  f.a = a, f.b = b, f.c = c, f.d = 0, f.count = 3;
  return faces_.push_back(f);
}

bool Mesh::add_quad(uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
  if (faces_.count() >= kMaxFaces || a >= vertices_.count() || b >= vertices_.count() || c >= vertices_.count() || d >= vertices_.count()) return false;
  Face f;
  f.a = a, f.b = b, f.c = c, f.d = d, f.count = 4;
  return faces_.push_back(f);
}

bool Mesh::bounds(Vec3* min, Vec3* max) const {
  if (vertices_.empty()) return false;
  Vec3 lo = vertices_[0], hi = lo;
  for (uint64_t i = 1; i < vertices_.count(); ++i) {
    const Vec3& v = vertices_[i];
    if (v.x < lo.x) lo.x = v.x;
    if (v.y < lo.y) lo.y = v.y;
    if (v.z < lo.z) lo.z = v.z;
    if (v.x > hi.x) hi.x = v.x;
    if (v.y > hi.y) hi.y = v.y;
    if (v.z > hi.z) hi.z = v.z;
  }
  *min = lo;
  *max = hi;
  return true;
}

bool Mesh::copy_from(const Mesh& other) {
  Mesh fresh(allocator_);
  if (!fresh.vertices_.reserve(other.vertices_.count()) || !fresh.faces_.reserve(other.faces_.count())) return false;
  for (uint32_t i = 0; i < other.vertices_.count(); ++i)
    if (!fresh.vertices_.push_back(other.vertices_[i])) return false;
  for (uint32_t i = 0; i < other.faces_.count(); ++i)
    if (!fresh.faces_.push_back(other.faces_[i])) return false;
  return vertices_.swap(fresh.vertices_) && faces_.swap(fresh.faces_);
}

bool build_primitive(Primitive kind, Mesh* out) {
  if (!out) return false;
  Mesh fresh(out->allocator());
  bool ok = false;
  switch (kind) {
    case Primitive::Plane: ok = make_plane(&fresh); break;
    case Primitive::Cube: ok = make_cube(&fresh); break;
    case Primitive::Sphere: ok = make_sphere(&fresh, 24, 16); break;
    case Primitive::Cylinder: ok = make_cylinder(&fresh, 24); break;
    case Primitive::Cone: ok = make_cone(&fresh, 24); break;
    case Primitive::Torus: ok = make_torus(&fresh, 24, 12, 1.0f, 0.35f); break;
  }
  if (!ok) return false;
  if (!out->vertices().swap(fresh.vertices()) || !out->faces().swap(fresh.faces())) return false;
  return true;
}

}  // namespace model3d
