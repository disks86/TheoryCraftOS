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

// The 3D models the 3D Editor edits: a mesh of triangles and quads (its vertices and faces), the built-in primitive
// shapes (plane, cube, sphere, cylinder, cone and torus), and the objects that place a mesh in a scene with a
// position, a rotation around X, Y and Z in degrees, a scale and a colour. The meshes are flat lists of vertices and
// faces; the renderer and the file formats live next door (Scene.hpp, Scene.cpp). Every allocation goes through the
// allocator the mesh was made with, and every operation reports failure with false rather than throwing.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "ObjectContainer/List.hpp"

namespace model3d {

struct Vec3 {
  float x = 0, y = 0, z = 0;
  Vec3() = default;
  Vec3(float x_, float y_, float z_) : x(x_), y(y_), z(z_) {}
  Vec3 operator+(const Vec3& o) const { return {x + o.x, y + o.y, z + o.z}; }
  Vec3 operator-(const Vec3& o) const { return {x - o.x, y - o.y, z - o.z}; }
  Vec3 operator*(float s) const { return {x * s, y * s, z * s}; }
  Vec3 operator/(float s) const { return {x / s, y / s, z / s}; }
  Vec3& operator+=(const Vec3& o) { x += o.x; y += o.y; z += o.z; return *this; }
  Vec3& operator-=(const Vec3& o) { x -= o.x; y -= o.y; z -= o.z; return *this; }
};

Vec3 cross(const Vec3& a, const Vec3& b);
float dot(const Vec3& a, const Vec3& b);
float length(const Vec3& a);
bool normalize(const Vec3& v, Vec3* out);   // false for a zero or non-finite vector

// A triangle (count 3: a, b, c) or a quad (count 4: a, b, c, d), in counter-clockwise order seen from outside.
struct Face {
  uint32_t a = 0, b = 0, c = 0, d = 0;
  uint8_t count = 3;
  uint32_t index(uint8_t i) const { return i == 0 ? a : i == 1 ? b : i == 2 ? c : d; }
};

enum class Primitive : uint8_t { Plane, Cube, Sphere, Cylinder, Cone, Torus };
constexpr uint32_t kPrimitiveCount = 6;
const char* primitive_name(Primitive kind);

// The largest meshes the editor accepts, from its own operations and from files.
constexpr uint64_t kMaxVertices = 200000;
constexpr uint64_t kMaxFaces = 400000;

class Mesh {
 public:
  explicit Mesh(allocators::IAllocator& allocator) : allocator_(allocator), vertices_(allocator), faces_(allocator) {}
  allocators::IAllocator& allocator() const { return allocator_; }

  List<Vec3>& vertices() { return vertices_; }
  const List<Vec3>& vertices() const { return vertices_; }
  List<Face>& faces() { return faces_; }
  const List<Face>& faces() const { return faces_; }
  uint64_t vertex_count() const { return vertices_.count(); }
  uint64_t face_count() const { return faces_.count(); }
  bool empty() const { return vertices_.empty() && faces_.empty(); }
  void clear() { vertices_.clear(); faces_.clear(); }

  // Adds a vertex or a face; false if memory ran out, if a face's count is not 3 or 4, or if an index is not a vertex.
  [[nodiscard]] bool add_vertex(const Vec3& v);
  [[nodiscard]] bool add_triangle(uint32_t a, uint32_t b, uint32_t c);
  [[nodiscard]] bool add_quad(uint32_t a, uint32_t b, uint32_t c, uint32_t d);
  // The smallest box that holds all vertices; false for a mesh with no vertices.
  bool bounds(Vec3* min, Vec3* max) const;

  // The mesh becomes a copy of `other` (false, unchanged, if memory ran out).
  [[nodiscard]] bool copy_from(const Mesh& other);

 private:
  allocators::IAllocator& allocator_;
  List<Vec3> vertices_;
  List<Face> faces_;
};

// Fills `out` with a unit primitive centered at the origin (the plane lies in z = 0, 2 x 2 units; the cube is 2 units
// on a side; the sphere and the cylinder have radius 1; the cylinder and the cone are 2 units tall along z). False if
// memory ran out (out is then left empty). All faces wind counter-clockwise seen from outside.
[[nodiscard]] bool build_primitive(Primitive kind, Mesh* out);

}  // namespace model3d
