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

// COLLADA 1.4/1.5 (.dae, the Khronos open XML schema) for the 3D Editor's scene. Reading handles the common
// COLLADA mesh geometry (sources and accessors, vertices, triangles, polylists, polygons, triangle strips and
// fans), node transforms (translate, rotate, scale, matrix), nested nodes, instance_node, Z_UP/Y_UP/X_UP, the
// asset unit and the diffuse colour of the material bound to an instance. Writing makes a valid 1.4.1 document
// with one geometry, effect, material and node per object, Z_UP, metre units, local mesh coordinates and the
// object's transform as translate, rotate (Z, Y, X), scale. Both treat the file as untrusted: every number,
// index, count and reference is checked, and a damaged file is refused with a message and leaves the scene as it was.
#include "Model3D/FormatInternal.hpp"
#include "Math/FloatMath.hpp"
#include "Presentation/Xml.hpp"

namespace model3d {

namespace {
namespace xml = presentation::xml;
using format_detail::fail;
using format_detail::is_space;

constexpr double kPi = 3.14159265358979323846;
constexpr double kDeg = 180.0 / kPi;
constexpr uint64_t kMaxSources = 4096;
constexpr uint64_t kMaxSourceFloats = 4000000;
constexpr uint64_t kMaxIndices = 4000000;
constexpr uint32_t kMaxNodeDepth = 64;

double deg_to_rad(double d) { return d * kPi / 180.0; }

double atan2d(double y, double x) {
  if (x > 0) return fmath::atan(y / x);
  if (x < 0) return y >= 0 ? fmath::atan(y / x) + kPi : fmath::atan(y / x) - kPi;
  if (y > 0) return kPi / 2;
  if (y < 0) return -kPi / 2;
  return 0;
}

double asind(double x) {
  if (x > 1) x = 1;
  if (x < -1) x = -1;
  return atan2d(x, fmath::sqrt(1.0 - x * x));
}

struct Mat4 {
  double m[4][4];
  static Mat4 identity() {
    Mat4 r{};
    for (int i = 0; i < 4; ++i) r.m[i][i] = 1;
    return r;
  }
  static Mat4 multiply(const Mat4& a, const Mat4& b) {
    Mat4 r{};
    for (int i = 0; i < 4; ++i)
      for (int j = 0; j < 4; ++j) {
        double sum = 0;
        for (int k = 0; k < 4; ++k) sum += a.m[i][k] * b.m[k][j];
        r.m[i][j] = sum;
      }
    return r;
  }
  static Mat4 translation(double x, double y, double z) {
    Mat4 r = identity();
    r.m[0][3] = x;
    r.m[1][3] = y;
    r.m[2][3] = z;
    return r;
  }
  static Mat4 scaling(double x, double y, double z) {
    Mat4 r = identity();
    r.m[0][0] = x;
    r.m[1][1] = y;
    r.m[2][2] = z;
    return r;
  }
  static Mat4 rotation(double ax, double ay, double az, double degrees) {
    const double len = fmath::sqrt(ax * ax + ay * ay + az * az);
    if (len <= 1e-12) return identity();
    ax /= len;
    ay /= len;
    az /= len;
    const double a = deg_to_rad(degrees);
    const double c = fmath::cos(a), s = fmath::sin(a), t = 1.0 - c;
    Mat4 r = identity();
    r.m[0][0] = t * ax * ax + c;
    r.m[0][1] = t * ax * ay - s * az;
    r.m[0][2] = t * ax * az + s * ay;
    r.m[1][0] = t * ax * ay + s * az;
    r.m[1][1] = t * ay * ay + c;
    r.m[1][2] = t * ay * az - s * ax;
    r.m[2][0] = t * ax * az - s * ay;
    r.m[2][1] = t * ay * az + s * ax;
    r.m[2][2] = t * az * az + c;
    return r;
  }
};

// Splits the whitespace-separated decimals of `text` into `out`; false on a bad number or too many.
bool parse_floats(StringView text, List<float>* out, uint64_t max_count) {
  uint64_t at = 0;
  while (at < text.size()) {
    while (at < text.size() && is_space(text.data()[at])) ++at;
    if (at >= text.size()) break;
    const uint64_t start = at;
    while (at < text.size() && !is_space(text.data()[at])) ++at;
    float value = 0;
    if (!parse_float(text.substr(start, at - start), &value)) return false;
    if (!(value == value) || value > 99999.0f || value < -99999.0f) return false;
    if (out->count() >= max_count) return false;
    if (!out->push_back(value)) return false;
  }
  return true;
}

bool parse_uints(StringView text, List<uint32_t>* out, uint64_t max_count, uint32_t max_value) {
  uint64_t at = 0;
  while (at < text.size()) {
    while (at < text.size() && is_space(text.data()[at])) ++at;
    if (at >= text.size()) break;
    const uint64_t start = at;
    while (at < text.size() && !is_space(text.data()[at])) ++at;
    const StringView token = text.substr(start, at - start);
    if (token.empty()) return false;
    uint64_t value = 0;
    for (uint64_t i = 0; i < token.size(); ++i) {
      const char c = token.data()[i];
      if (c < '0' || c > '9') return false;
      value = value * 10 + static_cast<uint64_t>(c - '0');
      if (value > max_value) return false;
    }
    if (out->count() >= max_count) return false;
    if (!out->push_back(static_cast<uint32_t>(value))) return false;
  }
  return true;
}

StringView strip_hash(StringView url) {
  const uint64_t hash = url.rfind('#');
  return hash != StringView::npos ? url.substr(hash + 1) : url;
}

class ColladaParser {
 public:
  ColladaParser(allocators::IAllocator& allocator, String* error)
      : allocator_(allocator), error_(error), geometries_(allocator), effects_(allocator), materials_(allocator), lib_nodes_(allocator), scene_nodes_(allocator) {}

  bool parse(StringView text, List<UniquePointer<Object3D>>* out, int32_t* selected) {
    xml::Reader r(text);
    while (r.next() != xml::Event::Start) {
      if (r.event() == xml::Event::Eof) return bad("This is not a COLLADA model.");
    }
    if (!r.is("COLLADA")) return bad("This is not a COLLADA model.");
    const uint32_t root = r.depth();
    while (r.next_child(root)) {
      if (r.is("asset")) {
        if (!parse_asset(r)) return false;
      } else if (r.is("library_geometries")) {
        if (!parse_geometries(r)) return false;
      } else if (r.is("library_effects")) {
        if (!parse_effects(r)) return false;
      } else if (r.is("library_materials")) {
        if (!parse_materials(r)) return false;
      } else if (r.is("library_nodes")) {
        if (!parse_library_nodes(r)) return false;
      } else if (r.is("library_visual_scenes")) {
        if (!parse_visual_scenes(r)) return false;
      }
    }
    if (r.event() != xml::Event::End || r.too_deep()) return bad("The COLLADA file is damaged.");
    return instantiate(out, selected);
  }

 private:
  struct Source {
    explicit Source(allocators::IAllocator& a) : id(a), floats(a) {}
    String id;
    List<float> floats;
    uint64_t stride = 3, offset = 0, count = 0;
  };
  struct VertexDef {
    explicit VertexDef(allocators::IAllocator& a) : id(a), source(a) {}
    String id;
    String source;
  };
  struct Binding {
    explicit Binding(allocators::IAllocator& a) : symbol(a), target(a) {}
    String symbol;
    String target;
  };
  struct Node {
    explicit Node(allocators::IAllocator& a)
        : name(a), id(a), geometry_url(a), instance_name(a), instance_node_url(a), bindings(a), children(a) {
      for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j) m[i][j] = i == j ? 1 : 0;
    }
    String name, id;
    String geometry_url;
    String instance_name;
    String instance_node_url;
    List<UniquePointer<Binding>> bindings;
    List<UniquePointer<Node>> children;
    bool has_geometry = false;
    double m[4][4];
  };
  struct Geometry {
    explicit Geometry(allocators::IAllocator& a) : id(a), material(a), mesh(a) {}
    String id;
    String material;
    Mesh mesh;
  };
  struct Effect {
    explicit Effect(allocators::IAllocator& a) : id(a) {}
    String id;
    uint32_t color = 0xFFC0C0C0;
    bool has_color = false;
  };
  struct Material {
    explicit Material(allocators::IAllocator& a) : id(a), effect_id(a) {}
    String id;
    String effect_id;
  };
  struct RawPrim {
    enum Kind : uint8_t { Triangles, Polylist, Polygons, Strips, Fans };
    explicit RawPrim(allocators::IAllocator& a) : material(a), position_ref(a), p(a), vcount(a) {}
    Kind kind = Triangles;
    String material;
    String position_ref;
    bool position_is_vertex = false;
    bool have_position = false;
    uint32_t position_offset = 0;
    uint32_t max_offset = 0;
    bool have_input = false;
    bool has_count = false;
    uint64_t count = 0;
    List<uint32_t> p;
    List<uint32_t> vcount;
  };
  struct Remap {
    explicit Remap(allocators::IAllocator& a) : source(nullptr), map(a) {}
    const Source* source;
    List<int32_t> map;
  };
  struct Asset {
    bool y_up = false, x_up = false;
    double unit = 1.0;
  };

  bool bad(StringView message) {
    if (error_) (void)error_->assign(message);
    return false;
  }
  bool oom() { return bad("Not enough memory to open the COLLADA file."); }
  bool damaged() { return bad("The COLLADA file is damaged."); }
  bool missing_ref() { return bad("The COLLADA file refers to data that is not there."); }
  bool too_large() { return bad("The COLLADA file is too large."); }

  bool attr_text(xml::Reader& r, StringView name, String* out) {
    StringView raw;
    if (!r.attribute_local(name, &raw)) return false;
    String fresh(allocator_);
    if (!xml::append_decoded(&fresh, raw)) return oom();
    *out = static_cast<String&&>(fresh);
    return true;
  }
  bool attr_float(xml::Reader& r, StringView name, float* out) {
    StringView raw;
    if (!r.attribute_local(name, &raw)) return false;
    return parse_float(raw, out);
  }
  bool attr_uint(xml::Reader& r, StringView name, uint64_t* out) {
    StringView raw;
    if (!r.attribute_local(name, &raw)) return false;
    raw = format_detail::trim(raw);
    if (raw.empty()) return false;
    uint64_t value = 0;
    for (uint64_t i = 0; i < raw.size(); ++i) {
      const char c = raw.data()[i];
      if (c < '0' || c > '9') return false;
      value = value * 10 + static_cast<uint64_t>(c - '0');
      if (value > 100000000) return false;
    }
    *out = value;
    return true;
  }
  bool read_text(xml::Reader& r, String* out) {
    out->clear();
    return r.read_text(out);
  }

  bool parse_asset(xml::Reader& r) {
    const uint32_t d = r.depth();
    while (r.next_child(d)) {
      if (r.is("up_axis")) {
        String text(allocator_);
        if (!read_text(r, &text)) return oom();
        const StringView v = format_detail::trim(text.view());
        asset_.y_up = v.equals("Y_UP");
        asset_.x_up = v.equals("X_UP");
      } else if (r.is("unit")) {
        float meter = 1;
        if (attr_float(r, "meter", &meter) && meter > 0 && meter == meter && meter <= 99999.0f) asset_.unit = meter;
      }
    }
    return true;
  }

  bool parse_geometries(xml::Reader& r) {
    const uint32_t d = r.depth();
    while (r.next_child(d)) {
      if (!r.is("geometry")) continue;
      auto owned = UniquePointer<Geometry>::make(allocator_, allocator_);
      if (!owned) return oom();
      if (!attr_text(r, "id", &owned->id) || owned->id.empty()) return damaged();
      bool ok = true;
      const uint32_t gd = r.depth();
      while (r.next_child(gd)) {
        if (r.is("mesh") || r.is("convex_mesh")) {
          ok = parse_mesh(r, owned.get());
          break;
        }
      }
      if (!ok) return false;
      bool duplicate = false;
      for (uint64_t i = 0; i < geometries_.count(); ++i)
        if (geometries_[i]->id.equals(owned->id.view())) duplicate = true;
      if (duplicate) continue;
      if (geometries_.count() >= kMaxSources) return too_large();
      if (!geometries_.push_back(static_cast<UniquePointer<Geometry>&&>(owned))) return oom();
    }
    return true;
  }

  bool parse_source(xml::Reader& r, List<UniquePointer<Source>>* sources) {
    auto owned = UniquePointer<Source>::make(allocator_, allocator_);
    if (!owned) return oom();
    if (!attr_text(r, "id", &owned->id) || owned->id.empty()) return damaged();
    bool has_accessor = false, has_array = false;
    const uint32_t d = r.depth();
    while (r.next_child(d)) {
      if (r.is("float_array")) {
        String text(allocator_);
        if (!read_text(r, &text)) return oom();
        if (!parse_floats(text.view(), &owned->floats, kMaxSourceFloats))
          return owned->floats.count() >= kMaxSourceFloats ? too_large() : damaged();
        has_array = true;
      } else if (r.is("technique_common")) {
        const uint32_t td = r.depth();
        while (r.next_child(td)) {
          if (!r.is("accessor")) continue;
          uint64_t count = 0, offset = 0, stride = 0;
          const bool has_stride = attr_uint(r, "stride", &stride);
          (void)attr_uint(r, "count", &count);
          (void)attr_uint(r, "offset", &offset);
          uint64_t params = 0;
          const uint32_t ad = r.depth();
          while (r.next_child(ad)) {
            if (r.is("param")) ++params;
          }
          owned->count = count;
          owned->offset = offset;
          owned->stride = has_stride ? stride : (params ? params : 3);
          has_accessor = true;
        }
      }
    }
    if (!has_array && !has_accessor) return damaged();
    if (!has_accessor) {
      owned->stride = 3;
      owned->offset = 0;
      owned->count = owned->floats.count() / 3;
    }
    if (owned->stride == 0) return damaged();
    if (owned->count == 0) owned->count = owned->floats.count() / owned->stride;
    if (owned->count > 0) {
      if (owned->offset > owned->floats.count()) return damaged();
      const uint64_t last = owned->offset + (owned->count - 1) * owned->stride;
      if (last > owned->floats.count() || owned->floats.count() - last < 3) return damaged();
    }
    if (sources->count() >= kMaxSources) return too_large();
    if (!sources->push_back(static_cast<UniquePointer<Source>&&>(owned))) return oom();
    return true;
  }

  bool parse_vertices(xml::Reader& r, List<UniquePointer<VertexDef>>* vertices) {
    auto owned = UniquePointer<VertexDef>::make(allocator_, allocator_);
    if (!owned) return oom();
    if (!attr_text(r, "id", &owned->id) || owned->id.empty()) return damaged();
    bool have = false;
    const uint32_t d = r.depth();
    while (r.next_child(d)) {
      if (!r.is("input")) continue;
      StringView semantic;
      if (!r.attribute_local("semantic", &semantic)) return damaged();
      if (!semantic.equals("POSITION")) continue;
      String source(allocator_);
      if (!attr_text(r, "source", &source)) return damaged();
      if (!owned->source.assign(strip_hash(source.view()))) return oom();
      have = true;
    }
    if (!have) return damaged();
    if (vertices->count() >= kMaxSources) return too_large();
    if (!vertices->push_back(static_cast<UniquePointer<VertexDef>&&>(owned))) return oom();
    return true;
  }

  bool parse_input(xml::Reader& r, RawPrim* prim) {
    StringView semantic;
    if (!r.attribute_local("semantic", &semantic)) return damaged();
    String source(allocator_);
    if (!attr_text(r, "source", &source)) return damaged();
    uint64_t offset = 0;
    StringView raw;
    if (r.attribute_local("offset", &raw)) {
      raw = format_detail::trim(raw);
      bool any = false;
      for (uint64_t i = 0; i < raw.size(); ++i) {
        if (raw.data()[i] < '0' || raw.data()[i] > '9') return damaged();
        any = true;
        offset = offset * 10 + static_cast<uint64_t>(raw.data()[i] - '0');
        if (offset > 64) return damaged();
      }
      if (!any) return damaged();
    }
    if (offset >= prim->max_offset) prim->max_offset = static_cast<uint32_t>(offset);
    prim->have_input = true;
    if (semantic.equals("VERTEX")) {
      if (!prim->have_position || !prim->position_is_vertex) {
        if (!prim->position_ref.assign(strip_hash(source.view()))) return oom();
        prim->position_is_vertex = true;
        prim->have_position = true;
        prim->position_offset = static_cast<uint32_t>(offset);
      }
    } else if (semantic.equals("POSITION")) {
      if (!prim->have_position) {
        if (!prim->position_ref.assign(strip_hash(source.view()))) return oom();
        prim->position_is_vertex = false;
        prim->have_position = true;
        prim->position_offset = static_cast<uint32_t>(offset);
      }
    }
    return true;
  }

  bool parse_primitive(xml::Reader& r, List<UniquePointer<RawPrim>>* prims) {
    auto owned = UniquePointer<RawPrim>::make(allocator_, allocator_);
    if (!owned) return oom();
    RawPrim* prim = owned.get();
    if (r.is("triangles")) prim->kind = RawPrim::Triangles;
    else if (r.is("polylist")) prim->kind = RawPrim::Polylist;
    else if (r.is("polygons")) prim->kind = RawPrim::Polygons;
    else if (r.is("tristrips")) prim->kind = RawPrim::Strips;
    else if (r.is("trifans")) prim->kind = RawPrim::Fans;
    String material(allocator_);
    if (attr_text(r, "material", &material)) prim->material = static_cast<String&&>(material);
    uint64_t count = 0;
    if (attr_uint(r, "count", &count)) {
      prim->has_count = true;
      prim->count = count;
    }
    const uint32_t d = r.depth();
    while (r.next_child(d)) {
      if (r.is("input")) {
        if (!parse_input(r, prim)) return false;
      } else if (r.is("p")) {
        const uint64_t before = prim->p.count();
        String text(allocator_);
        if (!read_text(r, &text)) return oom();
        if (!parse_uints(text.view(), &prim->p, kMaxIndices, 0x7FFFFFFFu))
          return prim->p.count() >= kMaxIndices ? too_large() : damaged();
        const uint64_t added = prim->p.count() - before;
        if (prim->kind == RawPrim::Polygons || prim->kind == RawPrim::Strips || prim->kind == RawPrim::Fans) {
          if (added > 0x7FFFFFFFu) return too_large();
          if (!prim->vcount.push_back(static_cast<uint32_t>(added))) return oom();
        }
      } else if (r.is("vcount")) {
        String text(allocator_);
        if (!read_text(r, &text)) return oom();
        if (!parse_uints(text.view(), &prim->vcount, kMaxIndices, 0x7FFFFFFFu))
          return prim->vcount.count() >= kMaxIndices ? too_large() : damaged();
      }
    }
    if (!prim->have_input || !prim->have_position) return damaged();
    if (prims->count() >= kMaxObjects) return too_large();
    if (!prims->push_back(static_cast<UniquePointer<RawPrim>&&>(owned))) return oom();
    return true;
  }

  Source* find_source(List<UniquePointer<Source>>* sources, StringView id) {
    for (uint64_t i = 0; i < sources->count(); ++i)
      if ((*sources)[i]->id.equals(id)) return (*sources)[i].get();
    return nullptr;
  }
  const VertexDef* find_vertices(List<UniquePointer<VertexDef>>* vertices, StringView id) {
    for (uint64_t i = 0; i < vertices->count(); ++i)
      if ((*vertices)[i]->id.equals(id)) return (*vertices)[i].get();
    return nullptr;
  }

  bool source_position(const Source& s, uint64_t index, Vec3* out) {
    if (index >= s.count) return false;
    if (s.offset > s.floats.count()) return false;
    const uint64_t base = s.offset + index * s.stride;
    if (base > s.floats.count() || s.floats.count() - base < 3) return false;
    out->x = s.floats[base];
    out->y = s.floats[base + 1];
    out->z = s.floats[base + 2];
    return true;
  }

  bool vertex_for(Geometry* geom, List<UniquePointer<Remap>>* remaps, const Source* source, uint32_t source_index, uint32_t* local_index) {
    Remap* entry = nullptr;
    for (uint64_t i = 0; i < remaps->count(); ++i)
      if ((*remaps)[i]->source == source) {
        entry = (*remaps)[i].get();
        break;
      }
    if (!entry) {
      auto owned = UniquePointer<Remap>::make(allocator_, allocator_);
      if (!owned) return oom();
      owned->source = source;
      if (source->count > kMaxVertices) return too_large();
      if (!owned->map.resize(source->count)) return oom();
      for (uint64_t i = 0; i < owned->map.count(); ++i) owned->map[i] = -1;
      entry = owned.get();
      if (!remaps->push_back(static_cast<UniquePointer<Remap>&&>(owned))) return oom();
    }
    if (static_cast<uint64_t>(source_index) >= entry->map.count()) return missing_ref();
    if (entry->map[source_index] < 0) {
      Vec3 p;
      if (!source_position(*source, source_index, &p)) return missing_ref();
      if (geom->mesh.vertex_count() >= kMaxVertices) return too_large();
      if (!geom->mesh.add_vertex(p)) return oom();
      entry->map[source_index] = static_cast<int32_t>(geom->mesh.vertex_count() - 1);
    }
    *local_index = static_cast<uint32_t>(entry->map[source_index]);
    return true;
  }

  bool add_triangle_checked(Geometry* geom, uint32_t a, uint32_t b, uint32_t c) {
    if (geom->mesh.face_count() >= kMaxFaces) return too_large();
    if (!geom->mesh.add_triangle(a, b, c)) return oom();
    return true;
  }
  bool add_quad_checked(Geometry* geom, uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
    if (geom->mesh.face_count() >= kMaxFaces) return too_large();
    if (!geom->mesh.add_quad(a, b, c, d)) return oom();
    return true;
  }
  bool add_polygon_checked(Geometry* geom, const List<uint32_t>& corners) {
    if (corners.count() < 3) return damaged();
    if (corners.count() == 3) return add_triangle_checked(geom, corners[0], corners[1], corners[2]);
    if (corners.count() == 4) return add_quad_checked(geom, corners[0], corners[1], corners[2], corners[3]);
    if (geom->mesh.face_count() > kMaxFaces - (corners.count() - 2)) return too_large();
    for (uint64_t i = 1; i + 1 < corners.count(); ++i)
      if (!geom->mesh.add_triangle(corners[0], corners[i], corners[i + 1])) return oom();
    return true;
  }

  bool resolve_primitive(Geometry* geom, List<UniquePointer<Source>>* sources, List<UniquePointer<VertexDef>>* vertices,
                         List<UniquePointer<RawPrim>>* prims, List<UniquePointer<Remap>>* remaps) {
    for (uint64_t pi = 0; pi < prims->count(); ++pi) {
      RawPrim& prim = *(*prims)[pi];
      String source_id(allocator_);
      if (prim.position_is_vertex) {
        const VertexDef* vd = find_vertices(vertices, prim.position_ref.view());
        if (!vd) return missing_ref();
        if (!source_id.assign(vd->source.view())) return oom();
      } else {
        if (!source_id.assign(prim.position_ref.view())) return oom();
      }
      Source* source = find_source(sources, source_id.view());
      if (!source) return missing_ref();
      const uint64_t stride = static_cast<uint64_t>(prim.max_offset) + 1;
      if (prim.position_offset >= stride) return damaged();
      if (prim.p.count() % stride != 0) return damaged();
      const uint64_t tuples = prim.p.count() / stride;
      auto corner = [&](uint64_t tuple, uint32_t* local) -> bool {
        const uint64_t at = tuple * stride + prim.position_offset;
        if (at >= prim.p.count()) return damaged();
        return vertex_for(geom, remaps, source, prim.p[at], local);
      };
      if (prim.kind == RawPrim::Triangles) {
        if (tuples % 3 != 0) return damaged();
        if (prim.has_count && tuples / 3 != prim.count) return damaged();
        for (uint64_t t = 0; t + 2 < tuples; t += 3) {
          uint32_t a = 0, b = 0, c = 0;
          if (!corner(t, &a) || !corner(t + 1, &b) || !corner(t + 2, &c)) return false;
          if (!add_triangle_checked(geom, a, b, c)) return false;
        }
      } else if (prim.kind == RawPrim::Polylist) {
        if (prim.vcount.empty()) return damaged();
        if (prim.has_count && prim.vcount.count() != prim.count) return damaged();
        uint64_t total = 0;
        for (uint64_t i = 0; i < prim.vcount.count(); ++i) total += prim.vcount[i];
        if (total != tuples) return damaged();
        List<uint32_t> corners(allocator_);
        uint64_t tuple = 0;
        for (uint64_t i = 0; i < prim.vcount.count(); ++i) {
          const uint64_t n = prim.vcount[i];
          if (n < 3 || n > 64) return damaged();
          corners.clear();
          for (uint64_t k = 0; k < n; ++k) {
            uint32_t local = 0;
            if (!corner(tuple++, &local)) return false;
            if (!corners.push_back(local)) return oom();
          }
          if (!add_polygon_checked(geom, corners)) return false;
        }
      } else if (prim.kind == RawPrim::Polygons) {
        uint64_t tuple = 0;
        for (uint64_t i = 0; i < prim.vcount.count(); ++i) {
          const uint64_t corners_added = prim.vcount[i];
          if (corners_added % stride != 0) return damaged();
          const uint64_t n = corners_added / stride;
          if (n < 3 || n > 64) return damaged();
          List<uint32_t> corners(allocator_);
          for (uint64_t k = 0; k < n; ++k) {
            uint32_t local = 0;
            if (!corner(tuple++, &local)) return false;
            if (!corners.push_back(local)) return oom();
          }
          if (!add_polygon_checked(geom, corners)) return false;
        }
        if (tuple != tuples) return damaged();
      } else {
        uint64_t tuple = 0;
        for (uint64_t i = 0; i < prim.vcount.count(); ++i) {
          const uint64_t corners_added = prim.vcount[i];
          if (corners_added % stride != 0) return damaged();
          const uint64_t n = corners_added / stride;
          if (n < 3 || n > 64) return damaged();
          List<uint32_t> v(allocator_);
          for (uint64_t k = 0; k < n; ++k) {
            uint32_t local = 0;
            if (!corner(tuple + k, &local)) return false;
            if (!v.push_back(local)) return oom();
          }
          if (prim.kind == RawPrim::Strips) {
            for (uint64_t k = 2; k < n; ++k) {
              const uint32_t a = (k % 2 == 0) ? v[k - 2] : v[k - 1];
              const uint32_t b = (k % 2 == 0) ? v[k - 1] : v[k - 2];
              if (!add_triangle_checked(geom, a, b, v[k])) return false;
            }
          } else {
            for (uint64_t k = 2; k < n; ++k)
              if (!add_triangle_checked(geom, v[0], v[k - 1], v[k])) return false;
          }
          tuple += n;
        }
        if (tuple != tuples) return damaged();
      }
    }
    return true;
  }

  bool parse_mesh(xml::Reader& r, Geometry* geom) {
    List<UniquePointer<Source>> sources(allocator_);
    List<UniquePointer<VertexDef>> vertices(allocator_);
    List<UniquePointer<RawPrim>> prims(allocator_);
    const uint32_t d = r.depth();
    while (r.next_child(d)) {
      if (r.is("source")) {
        if (!parse_source(r, &sources)) return false;
      } else if (r.is("vertices")) {
        if (!parse_vertices(r, &vertices)) return false;
      } else if (r.is("triangles") || r.is("polylist") || r.is("polygons") || r.is("tristrips") || r.is("trifans")) {
        if (!parse_primitive(r, &prims)) return false;
      }
    }
    List<UniquePointer<Remap>> remaps(allocator_);
    if (!resolve_primitive(geom, &sources, &vertices, &prims, &remaps)) return false;
    if (prims.count() > 0 && !geom->material.assign(prims[0]->material.view())) return oom();
    return true;
  }

  bool parse_effects(xml::Reader& r) {
    const uint32_t d = r.depth();
    while (r.next_child(d)) {
      if (!r.is("effect")) continue;
      auto owned = UniquePointer<Effect>::make(allocator_, allocator_);
      if (!owned) return oom();
      if (!attr_text(r, "id", &owned->id) || owned->id.empty()) return damaged();
      const uint32_t ed = r.depth();
      while (r.next_child(ed)) {
        if (!r.is("profile_COMMON")) continue;
        const uint32_t pd = r.depth();
        while (r.next_child(pd)) {
          if (!r.is("technique")) continue;
          const uint32_t td = r.depth();
          while (r.next_child(td)) {
            const uint32_t sd = r.depth();
            while (r.next_child(sd)) {
              if (!r.is("diffuse")) continue;
              const uint32_t dd = r.depth();
              while (r.next_child(dd)) {
                if (!r.is("color")) continue;
                String text(allocator_);
                if (!read_text(r, &text)) return oom();
                List<float> v(allocator_);
                if (!parse_floats(text.view(), &v, 8) || (v.count() != 3 && v.count() != 4)) return damaged();
                for (const float c : v)
                  if (c < 0 || c > 1) return damaged();
                const uint32_t rr = static_cast<uint32_t>(v[0] * 255.0f + 0.5f) & 0xFF;
                const uint32_t gg = static_cast<uint32_t>(v[1] * 255.0f + 0.5f) & 0xFF;
                const uint32_t bb = static_cast<uint32_t>(v[2] * 255.0f + 0.5f) & 0xFF;
                const uint32_t aa = v.count() == 4 ? static_cast<uint32_t>(v[3] * 255.0f + 0.5f) & 0xFF : 0xFF;
                owned->color = (aa << 24) | (rr << 16) | (gg << 8) | bb;
                owned->has_color = true;
              }
            }
          }
        }
      }
      bool duplicate = false;
      for (uint64_t i = 0; i < effects_.count(); ++i)
        if (effects_[i]->id.equals(owned->id.view())) duplicate = true;
      if (duplicate) continue;
      if (effects_.count() >= kMaxSources) return too_large();
      if (!effects_.push_back(static_cast<UniquePointer<Effect>&&>(owned))) return oom();
    }
    return true;
  }

  bool parse_materials(xml::Reader& r) {
    const uint32_t d = r.depth();
    while (r.next_child(d)) {
      if (!r.is("material")) continue;
      auto owned = UniquePointer<Material>::make(allocator_, allocator_);
      if (!owned) return oom();
      if (!attr_text(r, "id", &owned->id) || owned->id.empty()) return damaged();
      const uint32_t md = r.depth();
      while (r.next_child(md)) {
        if (!r.is("instance_effect")) continue;
        String url(allocator_);
        if (!attr_text(r, "url", &url)) return damaged();
        if (!owned->effect_id.assign(strip_hash(url.view()))) return oom();
      }
      bool duplicate = false;
      for (uint64_t i = 0; i < materials_.count(); ++i)
        if (materials_[i]->id.equals(owned->id.view())) duplicate = true;
      if (duplicate) continue;
      if (materials_.count() >= kMaxSources) return too_large();
      if (!materials_.push_back(static_cast<UniquePointer<Material>&&>(owned))) return oom();
    }
    return true;
  }

  bool parse_transform_floats(xml::Reader& r, List<float>* v, uint64_t expected) {
    String text(allocator_);
    if (!read_text(r, &text)) return oom();
    if (!parse_floats(text.view(), v, expected) || v->count() != expected) return damaged();
    return true;
  }
  bool parse_translate(xml::Reader& r, Mat4* m) {
    List<float> v(allocator_);
    if (!parse_transform_floats(r, &v, 3)) return false;
    *m = Mat4::multiply(*m, Mat4::translation(v[0], v[1], v[2]));
    return true;
  }
  bool parse_rotate(xml::Reader& r, Mat4* m) {
    List<float> v(allocator_);
    if (!parse_transform_floats(r, &v, 4)) return false;
    *m = Mat4::multiply(*m, Mat4::rotation(v[0], v[1], v[2], v[3]));
    return true;
  }
  bool parse_scale(xml::Reader& r, Mat4* m) {
    List<float> v(allocator_);
    if (!parse_transform_floats(r, &v, 3)) return false;
    *m = Mat4::multiply(*m, Mat4::scaling(v[0], v[1], v[2]));
    return true;
  }
  bool parse_matrix(xml::Reader& r, Mat4* m) {
    List<float> v(allocator_);
    if (!parse_transform_floats(r, &v, 16)) return false;
    Mat4 t{};
    for (int i = 0; i < 4; ++i)
      for (int j = 0; j < 4; ++j) t.m[i][j] = v[i * 4 + j];
    *m = Mat4::multiply(*m, t);
    return true;
  }

  bool parse_instance_geometry(xml::Reader& r, Node* node) {
    String url(allocator_);
    if (!attr_text(r, "url", &url) || strip_hash(url.view()).empty()) return damaged();
    if (!node->geometry_url.assign(strip_hash(url.view()))) return oom();
    node->has_geometry = true;
    String name(allocator_);
    if (attr_text(r, "name", &name)) node->instance_name = static_cast<String&&>(name);
    const uint32_t d = r.depth();
    while (r.next_child(d)) {
      if (!r.is("bind_material")) continue;
      const uint32_t bd = r.depth();
      while (r.next_child(bd)) {
        if (!r.is("technique_common")) continue;
        const uint32_t td = r.depth();
        while (r.next_child(td)) {
          if (!r.is("instance_material")) continue;
          auto binding = UniquePointer<Binding>::make(allocator_, allocator_);
          if (!binding) return oom();
          String symbol(allocator_), target(allocator_);
          if (!attr_text(r, "symbol", &symbol) || !attr_text(r, "target", &target)) return damaged();
          if (!binding->symbol.assign(symbol.view()) || !binding->target.assign(strip_hash(target.view()))) return oom();
          if (!node->bindings.push_back(static_cast<UniquePointer<Binding>&&>(binding))) return oom();
        }
      }
    }
    return true;
  }

  bool parse_node(xml::Reader& r, Node* node, uint32_t depth) {
    if (depth > kMaxNodeDepth) return damaged();
    String text(allocator_);
    if (attr_text(r, "name", &text)) node->name = static_cast<String&&>(text);
    if (attr_text(r, "id", &text)) node->id = static_cast<String&&>(text);
    Mat4 local = Mat4::identity();
    const uint32_t d = r.depth();
    while (r.next_child(d)) {
      if (r.is("translate")) {
        if (!parse_translate(r, &local)) return false;
      } else if (r.is("rotate")) {
        if (!parse_rotate(r, &local)) return false;
      } else if (r.is("scale")) {
        if (!parse_scale(r, &local)) return false;
      } else if (r.is("matrix")) {
        if (!parse_matrix(r, &local)) return false;
      } else if (r.is("instance_geometry")) {
        if (!parse_instance_geometry(r, node)) return false;
      } else if (r.is("instance_node")) {
        String url(allocator_);
        if (!attr_text(r, "url", &url) || strip_hash(url.view()).empty()) return damaged();
        if (!node->instance_node_url.assign(strip_hash(url.view()))) return oom();
      } else if (r.is("node")) {
        auto child = UniquePointer<Node>::make(allocator_, allocator_);
        if (!child) return oom();
        if (!parse_node(r, child.get(), depth + 1)) return false;
        if (!node->children.push_back(static_cast<UniquePointer<Node>&&>(child))) return oom();
      }
    }
    for (int i = 0; i < 4; ++i)
      for (int j = 0; j < 4; ++j) node->m[i][j] = local.m[i][j];
    return true;
  }

  bool parse_library_nodes(xml::Reader& r) {
    const uint32_t d = r.depth();
    while (r.next_child(d)) {
      if (!r.is("node")) continue;
      auto node = UniquePointer<Node>::make(allocator_, allocator_);
      if (!node) return oom();
      if (!parse_node(r, node.get(), 0)) return false;
      if (node->id.empty()) continue;
      if (lib_nodes_.count() >= kMaxObjects) return too_large();
      if (!lib_nodes_.push_back(static_cast<UniquePointer<Node>&&>(node))) return oom();
    }
    return true;
  }

  bool parse_visual_scenes(xml::Reader& r) {
    const uint32_t d = r.depth();
    while (r.next_child(d)) {
      if (!r.is("visual_scene")) continue;
      const uint32_t sd = r.depth();
      while (r.next_child(sd)) {
        if (!r.is("node")) continue;
        auto node = UniquePointer<Node>::make(allocator_, allocator_);
        if (!node) return oom();
        if (!parse_node(r, node.get(), 0)) return false;
        if (scene_nodes_.count() >= kMaxObjects) return too_large();
        if (!scene_nodes_.push_back(static_cast<UniquePointer<Node>&&>(node))) return oom();
      }
    }
    return true;
  }

  const Geometry* find_geometry(StringView id) {
    for (uint64_t i = 0; i < geometries_.count(); ++i)
      if (geometries_[i]->id.equals(id)) return geometries_[i].get();
    return nullptr;
  }
  const Node* find_lib_node(StringView id) {
    for (uint64_t i = 0; i < lib_nodes_.count(); ++i)
      if (lib_nodes_[i]->id.equals(id)) return lib_nodes_[i].get();
    return nullptr;
  }
  bool material_color(StringView material_id, uint32_t* out) {
    for (uint64_t i = 0; i < materials_.count(); ++i) {
      if (!materials_[i]->id.equals(material_id)) continue;
      for (uint64_t e = 0; e < effects_.count(); ++e) {
        if (effects_[e]->id.equals(materials_[i]->effect_id.view()) && effects_[e]->has_color) {
          *out = effects_[e]->color;
          return true;
        }
      }
    }
    return false;
  }
  bool node_color(const Node& node, const Geometry& geom, uint32_t* out) {
    for (uint64_t i = 0; i < node.bindings.count(); ++i)
      if (node.bindings[i]->symbol.equals(geom.material.view()) && material_color(node.bindings[i]->target.view(), out)) return true;
    for (uint64_t i = 0; i < node.bindings.count(); ++i)
      if (material_color(node.bindings[i]->target.view(), out)) return true;
    return false;
  }

  bool decompose(const Mat4& world, Vec3* position, Vec3* rotation, Vec3* scale) {
    const double col0[3] = {world.m[0][0], world.m[1][0], world.m[2][0]};
    const double col1[3] = {world.m[0][1], world.m[1][1], world.m[2][1]};
    const double col2[3] = {world.m[0][2], world.m[1][2], world.m[2][2]};
    double sx = fmath::sqrt(col0[0] * col0[0] + col0[1] * col0[1] + col0[2] * col0[2]);
    double sy = fmath::sqrt(col1[0] * col1[0] + col1[1] * col1[1] + col1[2] * col1[2]);
    double sz = fmath::sqrt(col2[0] * col2[0] + col2[1] * col2[1] + col2[2] * col2[2]);
    if (!(sx == sx) || !(sy == sy) || !(sz == sz)) return false;
    double r[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
    if (sx > 1e-12 && sy > 1e-12 && sz > 1e-12) {
      double n0[3] = {col0[0] / sx, col0[1] / sx, col0[2] / sx};
      const double n1[3] = {col1[0] / sy, col1[1] / sy, col1[2] / sy};
      const double n2[3] = {col2[0] / sz, col2[1] / sz, col2[2] / sz};
      const double det = n0[0] * (n1[1] * n2[2] - n1[2] * n2[1]) + n0[1] * (n1[2] * n2[0] - n1[0] * n2[2]) +
                         n0[2] * (n1[0] * n2[1] - n1[1] * n2[0]);
      if (det < 0) {
        sx = -sx;
        n0[0] = -n0[0];
        n0[1] = -n0[1];
        n0[2] = -n0[2];
      }
      for (int row = 0; row < 3; ++row) {
        r[row][0] = n0[row];
        r[row][1] = n1[row];
        r[row][2] = n2[row];
      }
    }
    double rx = 0, ry = 0, rz = 0;
    const double m20 = r[2][0];
    if (m20 > -0.999999 && m20 < 0.999999) {
      ry = asind(-m20);
      rx = atan2d(r[2][1], r[2][2]);
      rz = atan2d(r[1][0], r[0][0]);
    } else {
      ry = m20 <= -1 ? kPi / 2 : -kPi / 2;
      rx = atan2d(-r[1][2], r[1][1]);
      rz = 0;
    }
    position->x = static_cast<float>(world.m[0][3]);
    position->y = static_cast<float>(world.m[1][3]);
    position->z = static_cast<float>(world.m[2][3]);
    rotation->x = static_cast<float>(rx * kDeg);
    rotation->y = static_cast<float>(ry * kDeg);
    rotation->z = static_cast<float>(rz * kDeg);
    scale->x = static_cast<float>(sx);
    scale->y = static_cast<float>(sy);
    scale->z = static_cast<float>(sz);
    return true;
  }

  bool push_object(List<UniquePointer<Object3D>>* objects, UniquePointer<Object3D>&& owned, int32_t* selected) {
    if (objects->count() >= kMaxObjects) return too_large();
    Object3D* raw = owned.get();
    if (raw->name.empty() && !raw->name.assign(StringView("Object"))) return oom();
    if (raw->name.size() > kMaxNameBytes) raw->name.truncate(kMaxNameBytes);
    String base(allocator_);
    if (!base.assign(raw->name.view())) return oom();
    auto taken = [&](StringView name) {
      for (uint64_t i = 0; i < objects->count(); ++i)
        if ((*objects)[i]->name.equals(name)) return true;
      return false;
    };
    if (taken(base.view())) {
      String candidate(allocator_);
      bool found = false;
      for (uint32_t n = 1; n < 10000 && !found; ++n) {
        candidate.clear();
        if (!candidate.append(base.view().substr(0, base.size() > kMaxNameBytes - 4 ? kMaxNameBytes - 4 : base.size())) ||
            !candidate.push_back('.') || !candidate.push_back(static_cast<char>('0' + (n / 100) % 10)) ||
            !candidate.push_back(static_cast<char>('0' + (n / 10) % 10)) || !candidate.push_back(static_cast<char>('0' + n % 10)))
          return oom();
        if (!taken(candidate.view())) {
          if (!raw->name.assign(candidate.view())) return oom();
          found = true;
        }
      }
      if (!found) return too_large();
    }
    if (!objects->push_back(static_cast<UniquePointer<Object3D>&&>(owned))) return oom();
    if (selected && *selected < 0) *selected = static_cast<int32_t>(objects->count()) - 1;
    return true;
  }

  bool instantiate_node(const Node& node, const Mat4& parent, uint32_t depth, List<UniquePointer<Object3D>>* fresh, int32_t* selected) {
    if (depth > kMaxNodeDepth) return damaged();
    Mat4 local{};
    for (int i = 0; i < 4; ++i)
      for (int j = 0; j < 4; ++j) local.m[i][j] = node.m[i][j];
    const Mat4 world = Mat4::multiply(parent, local);
    if (node.has_geometry) {
      const Geometry* geom = find_geometry(node.geometry_url.view());
      if (!geom) return missing_ref();
      if (geom->mesh.vertex_count() == 0 || geom->mesh.face_count() == 0) return damaged();
      if (fresh->count() >= kMaxObjects) return too_large();
      auto owned = UniquePointer<Object3D>::make(allocator_, allocator_);
      if (!owned) return oom();
      if (!owned->mesh.copy_from(geom->mesh)) return oom();
      if (!decompose(world, &owned->position, &owned->rotation, &owned->scale)) return damaged();
      const StringView chosen_name = !node.name.empty() ? node.name.view()
                                     : !node.instance_name.empty() ? node.instance_name.view()
                                                                    : geom->id.view();
      if (!owned->name.assign(chosen_name)) return oom();
      uint32_t color = 0;
      if (node_color(node, *geom, &color)) owned->color = color;
      else owned->color = Scene::palette_color(fresh->count());
      if (!push_object(fresh, static_cast<UniquePointer<Object3D>&&>(owned), selected)) return false;
    }
    if (!node.instance_node_url.empty()) {
      const Node* referenced = find_lib_node(node.instance_node_url.view());
      if (!referenced) return missing_ref();
      if (!instantiate_node(*referenced, world, depth + 1, fresh, selected)) return false;
    }
    for (uint64_t i = 0; i < node.children.count(); ++i)
      if (!instantiate_node(*node.children[i], world, depth + 1, fresh, selected)) return false;
    return true;
  }

  bool instantiate(List<UniquePointer<Object3D>>* out, int32_t* selected) {
    Mat4 conversion = Mat4::identity();
    if (asset_.unit != 1.0) conversion = Mat4::multiply(conversion, Mat4::scaling(asset_.unit, asset_.unit, asset_.unit));
    if (asset_.y_up) conversion = Mat4::multiply(conversion, Mat4::rotation(1, 0, 0, 90));
    else if (asset_.x_up) conversion = Mat4::multiply(conversion, Mat4::rotation(0, 1, 0, -90));
    int32_t chosen = -1;
    if (!scene_nodes_.empty()) {
      for (uint64_t i = 0; i < scene_nodes_.count(); ++i)
        if (!instantiate_node(*scene_nodes_[i], conversion, 0, out, &chosen)) return false;
    } else {
      for (uint64_t i = 0; i < geometries_.count(); ++i) {
        const Geometry& geom = *geometries_[i];
        if (geom.mesh.vertex_count() == 0 || geom.mesh.face_count() == 0) continue;
        if (out->count() >= kMaxObjects) return too_large();
        auto owned = UniquePointer<Object3D>::make(allocator_, allocator_);
        if (!owned) return oom();
        if (!owned->mesh.copy_from(geom.mesh)) return oom();
        if (!owned->name.assign(geom.id.view())) return oom();
        owned->color = Scene::palette_color(out->count());
        if (!push_object(out, static_cast<UniquePointer<Object3D>&&>(owned), &chosen)) return false;
      }
    }
    if (out->empty()) return bad("The COLLADA file has no mesh in it.");
    if (selected) *selected = chosen;
    return true;
  }

  allocators::IAllocator& allocator_;
  String* error_;
  Asset asset_;
  List<UniquePointer<Geometry>> geometries_;
  List<UniquePointer<Effect>> effects_;
  List<UniquePointer<Material>> materials_;
  List<UniquePointer<Node>> lib_nodes_;
  List<UniquePointer<Node>> scene_nodes_;
};

}  // namespace

// --- Public API ----------------------------------------------------------------------------

bool Scene::export_dae(String* out) const {
  if (!out) return false;
  String text(allocator_);
  auto emit = [&](StringView s) -> bool { return text.append(s); };
  auto emit_float = [&](float v) -> bool { return append_float(&text, v); };

  if (!emit("<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
            "<COLLADA xmlns=\"http://www.collada.org/2005/11/COLLADASchema\" version=\"1.4.1\">\n"
            "  <asset>\n"
            "    <unit name=\"meter\" meter=\"1\"/>\n"
            "    <up_axis>Z_UP</up_axis>\n"
            "  </asset>\n"
            "  <library_effects>\n")) return false;
  for (uint64_t i = 0; i < objects_.count(); ++i) {
    const Object3D& o = *objects_[i];
    if (!emit("    <effect id=\"effect") || !text.append_uint(i) || !emit("\">\n"
              "      <profile_COMMON>\n"
              "        <technique sid=\"common\">\n"
              "          <lambert>\n"
              "            <diffuse>\n"
              "              <color>")) return false;
    const float r = static_cast<float>((o.color >> 16) & 0xFF) / 255.0f;
    const float g = static_cast<float>((o.color >> 8) & 0xFF) / 255.0f;
    const float b = static_cast<float>(o.color & 0xFF) / 255.0f;
    const float a = static_cast<float>((o.color >> 24) & 0xFF) / 255.0f;
    if (!emit_float(r) || !emit(" ") || !emit_float(g) || !emit(" ") || !emit_float(b) || !emit(" ") || !emit_float(a) ||
        !emit("</color>\n"
              "            </diffuse>\n"
              "          </lambert>\n"
              "        </technique>\n"
              "      </profile_COMMON>\n"
              "    </effect>\n")) return false;
  }
  if (!emit("  </library_effects>\n  <library_materials>\n")) return false;
  for (uint64_t i = 0; i < objects_.count(); ++i) {
    if (!emit("    <material id=\"material") || !text.append_uint(i) || !emit("\">\n      <instance_effect url=\"#effect") ||
        !text.append_uint(i) || !emit("\"/>\n    </material>\n")) return false;
  }
  if (!emit("  </library_materials>\n  <library_geometries>\n")) return false;
  for (uint64_t i = 0; i < objects_.count(); ++i) {
    const Object3D& o = *objects_[i];
    if (!emit("    <geometry id=\"geometry") || !text.append_uint(i) || !emit("\" name=\"") ||
        !format_detail::append_xml(&text, o.name.view(), true) || !emit("\">\n"
              "      <mesh>\n"
              "        <source id=\"geometry") || !text.append_uint(i) || !emit("_positions\">\n"
              "          <float_array id=\"geometry") || !text.append_uint(i) || !emit("_positions-array\" count=\"") ||
        !text.append_uint(o.mesh.vertex_count() * 3) || !emit("\">")) return false;
    for (uint64_t v = 0; v < o.mesh.vertex_count(); ++v) {
      const Vec3& p = o.mesh.vertices()[v];
      if (!emit_float(p.x) || !emit(" ") || !emit_float(p.y) || !emit(" ") || !emit_float(p.z) || !emit(" ")) return false;
    }
    if (!emit("</float_array>\n"
              "          <technique_common>\n"
              "            <accessor source=\"#geometry") || !text.append_uint(i) || !emit("_positions-array\" count=\"") ||
        !text.append_uint(o.mesh.vertex_count()) || !emit("\" stride=\"3\">\n"
              "              <param name=\"X\" type=\"float\"/>\n"
              "              <param name=\"Y\" type=\"float\"/>\n"
              "              <param name=\"Z\" type=\"float\"/>\n"
              "            </accessor>\n"
              "          </technique_common>\n"
              "        </source>\n"
              "        <vertices id=\"geometry") || !text.append_uint(i) || !emit("_vertices\">\n"
              "          <input semantic=\"POSITION\" source=\"#geometry") || !text.append_uint(i) || !emit("_positions\"/>\n"
              "        </vertices>\n")) return false;
    uint64_t triangles = 0, quads = 0;
    for (uint64_t f = 0; f < o.mesh.face_count(); ++f) {
      const Face& face = o.mesh.faces()[f];
      if (face.count == 3) ++triangles;
      else if (face.count == 4) ++quads;
    }
    if (triangles > 0) {
      if (!emit("        <triangles material=\"material") || !text.append_uint(i) || !emit("\" count=\"") || !text.append_uint(triangles) ||
          !emit("\">\n"
                "          <input semantic=\"VERTEX\" source=\"#geometry") || !text.append_uint(i) || !emit("_vertices\" offset=\"0\"/>\n"
                "          <p>")) return false;
      for (uint64_t f = 0; f < o.mesh.face_count(); ++f) {
        const Face& face = o.mesh.faces()[f];
        if (face.count != 3) continue;
        if (!text.append_uint(face.a) || !emit(" ") || !text.append_uint(face.b) || !emit(" ") || !text.append_uint(face.c) || !emit(" "))
          return false;
      }
      if (!emit("</p>\n        </triangles>\n")) return false;
    }
    if (quads > 0) {
      if (!emit("        <polylist material=\"material") || !text.append_uint(i) || !emit("\" count=\"") || !text.append_uint(quads) ||
          !emit("\">\n"
                "          <input semantic=\"VERTEX\" source=\"#geometry") || !text.append_uint(i) || !emit("_vertices\" offset=\"0\"/>\n"
                "          <vcount>")) return false;
      for (uint64_t f = 0; f < o.mesh.face_count(); ++f)
        if (o.mesh.faces()[f].count == 4 && !emit("4 ")) return false;
      if (!emit("</vcount>\n          <p>")) return false;
      for (uint64_t f = 0; f < o.mesh.face_count(); ++f) {
        const Face& face = o.mesh.faces()[f];
        if (face.count != 4) continue;
        if (!text.append_uint(face.a) || !emit(" ") || !text.append_uint(face.b) || !emit(" ") || !text.append_uint(face.c) ||
            !emit(" ") || !text.append_uint(face.d) || !emit(" ")) return false;
      }
      if (!emit("</p>\n        </polylist>\n")) return false;
    }
    if (!emit("      </mesh>\n    </geometry>\n")) return false;
  }
  if (!emit("  </library_geometries>\n  <library_visual_scenes>\n    <visual_scene id=\"Scene\" name=\"Scene\">\n")) return false;
  for (uint64_t i = 0; i < objects_.count(); ++i) {
    const Object3D& o = *objects_[i];
    if (!emit("      <node id=\"node") || !text.append_uint(i) || !emit("\" name=\"") ||
        !format_detail::append_xml(&text, o.name.view(), true) || !emit("\">\n        <translate>")) return false;
    if (!emit_float(o.position.x) || !emit(" ") || !emit_float(o.position.y) || !emit(" ") || !emit_float(o.position.z) ||
        !emit("</translate>\n        <rotate>0 0 1 ")) return false;
    if (!emit_float(o.rotation.z) || !emit("</rotate>\n        <rotate>0 1 0 ")) return false;
    if (!emit_float(o.rotation.y) || !emit("</rotate>\n        <rotate>1 0 0 ")) return false;
    if (!emit_float(o.rotation.x) || !emit("</rotate>\n        <scale>")) return false;
    if (!emit_float(o.scale.x) || !emit(" ") || !emit_float(o.scale.y) || !emit(" ") || !emit_float(o.scale.z) ||
        !emit("</scale>\n        <instance_geometry url=\"#geometry")) return false;
    if (!text.append_uint(i) || !emit("\">\n"
          "          <bind_material>\n"
          "            <technique_common>\n"
          "              <instance_material symbol=\"material") || !text.append_uint(i) || !emit("\" target=\"#material") ||
        !text.append_uint(i) || !emit("\"/>\n"
          "            </technique_common>\n"
          "          </bind_material>\n"
          "        </instance_geometry>\n"
          "      </node>\n")) return false;
  }
  if (!emit("    </visual_scene>\n  </library_visual_scenes>\n"
            "  <scene>\n    <instance_visual_scene url=\"#Scene\"/>\n  </scene>\n"
            "</COLLADA>\n")) return false;
  return out->assign(text.view());
}

bool Scene::import_dae(StringView text, String* error) {
  if (error) error->clear();
  List<UniquePointer<Object3D>> fresh(allocator_);
  int32_t selected = -1;
  ColladaParser parser(allocator_, error);
  if (!parser.parse(text, &fresh, &selected)) return false;
  if (!install(&fresh, selected, false)) return fail(error, "Not enough memory to open the COLLADA file.");
  return true;
}

}  // namespace model3d
