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

// X3D (.x3d, the ISO/IEC 19775 XML encoding, version 3.3) for the 3D Editor: one Transform per object with a Shape
// holding an Appearance (diffuseColor) and an IndexedFaceSet (Coordinate, coordIndex, Color and colorIndex), plus the
// X3D primitives Box, Sphere, Cylinder and Cone. The reader follows Scene, Transform/Group/StaticGroup/Switch/Collision/
// Anchor/Billboard nesting, Transform translation/rotation/scale/center/scaleOrientation, DEF/USE, Material colours,
// per-vertex and per-face Color/colorIndex colours and MetadataString object names. An IndexedFaceSet with several
// colours becomes one object per colour (each with the faces that use it). Unknown nodes are passed over. Rotation
// fields are axis-angle in radians; the accumulated matrix is split into the editor's scale, X-then-Y-then-Z Euler
// degrees and translation.
#include "Model3D/FormatInternal.hpp"
#include "Math/FloatMath.hpp"
#include "Presentation/Xml.hpp"

namespace model3d {

namespace {

namespace xml = presentation::xml;
using format_detail::BinaryReader;
using format_detail::fail;
using format_detail::is_space;

constexpr double kPi = 3.14159265358979323846;
constexpr double kMaxCoordinate = 99999.0;
constexpr uint64_t kMaxNodes = 200000;

// --- Matrices -------------------------------------------------------------------------------

struct Mat4 {
  double m[4][4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}};
};

Mat4 multiply(const Mat4& a, const Mat4& b) {
  Mat4 r;
  for (int i = 0; i < 4; ++i)
    for (int j = 0; j < 4; ++j) {
      double sum = 0;
      for (int k = 0; k < 4; ++k) sum += a.m[i][k] * b.m[k][j];
      r.m[i][j] = sum;
    }
  return r;
}

Mat4 translation(const Vec3& t) {
  Mat4 r;
  r.m[0][3] = t.x;
  r.m[1][3] = t.y;
  r.m[2][3] = t.z;
  return r;
}

Mat4 scaling(const Vec3& s) {
  Mat4 r;
  r.m[0][0] = s.x;
  r.m[1][1] = s.y;
  r.m[2][2] = s.z;
  return r;
}

Mat4 axis_angle(const Vec3& axis, double angle_radians) {
  Mat4 r;
  if (angle_radians == 0) return r;
  const double len = fmath::sqrt(static_cast<double>(axis.x) * axis.x + static_cast<double>(axis.y) * axis.y + static_cast<double>(axis.z) * axis.z);
  if (!(len > 1e-12)) return r;
  const double x = axis.x / len, y = axis.y / len, z = axis.z / len;
  const double c = fmath::cos(angle_radians), s = fmath::sin(angle_radians), t = 1.0 - c;
  r.m[0][0] = t * x * x + c;
  r.m[0][1] = t * x * y - s * z;
  r.m[0][2] = t * x * z + s * y;
  r.m[1][0] = t * x * y + s * z;
  r.m[1][1] = t * y * y + c;
  r.m[1][2] = t * y * z - s * x;
  r.m[2][0] = t * x * z - s * y;
  r.m[2][1] = t * y * z + s * x;
  r.m[2][2] = t * z * z + c;
  return r;
}

double atan2_approx(double y, double x) {
  if (x == 0 && y == 0) return 0;
  const double a = fmath::atan(y / x);
  if (x > 0) return a;
  if (x < 0) return y >= 0 ? a + kPi : a - kPi;
  return y > 0 ? kPi / 2 : -kPi / 2;
}

bool finite_double(double v) { return v == v && v < 1e300 && v > -1e300; }

// The editor's rotation about X then Y then Z in degrees: R = Rz * Ry * Rx.
Mat4 editor_rotation(const Vec3& degrees) {
  const double rx = static_cast<double>(degrees.x) * kPi / 180.0;
  const double ry = static_cast<double>(degrees.y) * kPi / 180.0;
  const double rz = static_cast<double>(degrees.z) * kPi / 180.0;
  const double cx = fmath::cos(rx), sx = fmath::sin(rx);
  const double cy = fmath::cos(ry), sy = fmath::sin(ry);
  const double cz = fmath::cos(rz), sz = fmath::sin(rz);
  Mat4 r;
  r.m[0][0] = cz * cy;
  r.m[0][1] = cz * sy * sx - sz * cx;
  r.m[0][2] = cz * sy * cx + sz * sx;
  r.m[1][0] = sz * cy;
  r.m[1][1] = sz * sy * sx + cz * cx;
  r.m[1][2] = sz * sy * cx - cz * sx;
  r.m[2][0] = -sy;
  r.m[2][1] = cy * sx;
  r.m[2][2] = cy * cx;
  return r;
}

// The axis and angle of a rotation matrix (angle in [0, pi]).
void matrix_axis_angle(const Mat4& r, Vec3* axis, double* angle) {
  const double trace = r.m[0][0] + r.m[1][1] + r.m[2][2];
  double c = (trace - 1.0) / 2.0;
  if (c > 1.0) c = 1.0;
  if (c < -1.0) c = -1.0;
  // Use atan2 of the skew part for accuracy near 0 and pi.
  const double vx = r.m[2][1] - r.m[1][2];
  const double vy = r.m[0][2] - r.m[2][0];
  const double vz = r.m[1][0] - r.m[0][1];
  const double s = fmath::sqrt(vx * vx + vy * vy + vz * vz) / 2.0;
  const double ang = atan2_approx(s, c);
  *angle = ang;
  if (ang < 1e-9) {
    *axis = {0, 0, 1};
    return;
  }
  if (ang > kPi - 1e-5) {
    // Near pi the skew part vanishes: take the axis from the diagonal.
    double ax = 0, ay = 0, az = 0;
    if (r.m[0][0] >= r.m[1][1] && r.m[0][0] >= r.m[2][2]) {
      ax = fmath::sqrt(r.m[0][0] * 0.5 + 0.5);
      ay = r.m[0][1] / (2.0 * ax);
      az = r.m[0][2] / (2.0 * ax);
    } else if (r.m[1][1] >= r.m[2][2]) {
      ay = fmath::sqrt(r.m[1][1] * 0.5 + 0.5);
      ax = r.m[0][1] / (2.0 * ay);
      az = r.m[1][2] / (2.0 * ay);
    } else {
      az = fmath::sqrt(r.m[2][2] * 0.5 + 0.5);
      ax = r.m[0][2] / (2.0 * az);
      ay = r.m[1][2] / (2.0 * az);
    }
    *axis = {static_cast<float>(ax), static_cast<float>(ay), static_cast<float>(az)};
    return;
  }
  const double inv = 1.0 / (2.0 * fmath::sin(ang));
  *axis = {static_cast<float>(vx * inv), static_cast<float>(vy * inv), static_cast<float>(vz * inv)};
}

// Splits a world matrix into an editor transform (scale, R = Rz*Ry*Rx degrees, translation).
bool decompose_transform(const Mat4& m, Object3D* out) {
  for (int i = 0; i < 3; ++i)
    for (int j = 0; j < 4; ++j)
      if (!finite_double(m.m[i][j])) return false;
  const double tx = m.m[0][3], ty = m.m[1][3], tz = m.m[2][3];
  if (tx > kMaxCoordinate || tx < -kMaxCoordinate || ty > kMaxCoordinate || ty < -kMaxCoordinate || tz > kMaxCoordinate || tz < -kMaxCoordinate)
    return false;
  double col[3][3] = {{m.m[0][0], m.m[1][0], m.m[2][0]}, {m.m[0][1], m.m[1][1], m.m[2][1]}, {m.m[0][2], m.m[1][2], m.m[2][2]}};
  double scale[3];
  for (int c = 0; c < 3; ++c) {
    const double len = fmath::sqrt(col[c][0] * col[c][0] + col[c][1] * col[c][1] + col[c][2] * col[c][2]);
    scale[c] = len;
    if (len > 1e-12) {
      col[c][0] /= len;
      col[c][1] /= len;
      col[c][2] /= len;
    } else {
      col[c][0] = c == 0 ? 1 : 0;
      col[c][1] = c == 1 ? 1 : 0;
      col[c][2] = c == 2 ? 1 : 0;
    }
  }
  // A mirrored transform: make the third axis negative so that the rotation stays proper.
  const double det = col[0][0] * (col[1][1] * col[2][2] - col[1][2] * col[2][1]) - col[0][1] * (col[1][0] * col[2][2] - col[1][2] * col[2][0]) +
                     col[0][2] * (col[1][0] * col[2][1] - col[1][1] * col[2][0]);
  if (det < 0) {
    scale[2] = -scale[2];
    for (int r = 0; r < 3; ++r) col[2][r] = -col[2][r];
  }
  for (int c = 0; c < 3; ++c)
    if (!finite_double(scale[c]) || scale[c] > kMaxCoordinate || scale[c] < -kMaxCoordinate) return false;
  // Rotation rows/columns: R[row][col] = col[col][row].
  double r[3][3];
  for (int i = 0; i < 3; ++i)
    for (int j = 0; j < 3; ++j) r[i][j] = col[j][i];
  double x = 0, y = 0, z = 0;
  const double sy = -r[2][0];
  if (sy > 1.0) {
    y = kPi / 2;
    x = atan2_approx(r[0][1], r[1][1]);
    z = 0;
  } else if (sy < -1.0) {
    y = -kPi / 2;
    x = atan2_approx(-r[0][1], r[1][1]);
    z = 0;
  } else {
    const double cy = fmath::sqrt(r[2][1] * r[2][1] + r[2][2] * r[2][2]);
    y = atan2_approx(sy, cy);
    x = atan2_approx(r[2][1], r[2][2]);
    z = atan2_approx(r[1][0], r[0][0]);
  }
  out->position = {static_cast<float>(tx), static_cast<float>(ty), static_cast<float>(tz)};
  out->rotation = {static_cast<float>(x * 180.0 / kPi), static_cast<float>(y * 180.0 / kPi), static_cast<float>(z * 180.0 / kPi)};
  out->scale = {static_cast<float>(scale[0]), static_cast<float>(scale[1]), static_cast<float>(scale[2])};
  return true;
}

// --- Export ---------------------------------------------------------------------------------

// A DEF identifier: letters, digits and '_' (another X3D file can USE it).
bool append_def_name(String* out, uint64_t index) {
  return out->append("Object_") && out->append_uint(index);
}

bool append_vec3(String* out, const Vec3& v) {
  return append_float(out, v.x) && out->push_back(' ') && append_float(out, v.y) && out->push_back(' ') && append_float(out, v.z);
}

uint8_t color_channel(uint32_t color, int shift) { return static_cast<uint8_t>((color >> shift) & 0xFF); }

bool append_normalized(String* out, uint8_t channel) {
  // append_float prints four decimal places; 0..255/255 fits.
  return append_float(out, static_cast<float>(channel) / 255.0f);
}

}  // namespace

bool Scene::export_x3d(String* out) const {
  if (!out) return false;
  String text(allocator_);
  if (!text.append("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n")) return false;
  if (!text.append("<!DOCTYPE X3D PUBLIC \"ISO//Web3D//DTD X3D 3.3//EN\" \"http://www.web3d.org/specifications/x3d-3.3.dtd\">\n")) return false;
  if (!text.append("<X3D profile=\"Interchange\" version=\"3.3\" xmlns:xsd=\"http://www.w3.org/2001/XMLSchema-instance\" "
                   "xsi:noNamespaceSchemaLocation=\"http://www.web3d.org/specifications/x3d-3.3.xsd\">\n"))
    return false;
  if (!text.append("  <Scene>\n")) return false;
  for (uint64_t i = 0; i < objects_.count(); ++i) {
    const Object3D& o = *objects_[i];
    if (!text.append("    <Transform DEF=\"")) return false;
    if (!append_def_name(&text, i)) return false;
    if (!text.append("\" translation=\"")) return false;
    if (!append_vec3(&text, o.position)) return false;
    if (!text.append("\" rotation=\"")) return false;
    Vec3 axis;
    double angle = 0;
    matrix_axis_angle(editor_rotation(o.rotation), &axis, &angle);
    if (!append_vec3(&text, axis) || !text.push_back(' ') || !append_float(&text, static_cast<float>(angle))) return false;
    if (!text.append("\" scale=\"")) return false;
    if (!append_vec3(&text, o.scale)) return false;
    if (!text.append("\">\n")) return false;
    if (!text.append("      <MetadataString name=\"name\" value=\"")) return false;
    if (!format_detail::append_xml(&text, o.name.view(), true)) return false;
    if (!text.append("\"/>\n")) return false;
    if (!text.append("      <Shape>\n")) return false;
    if (!text.append("        <Appearance>\n          <Material diffuseColor=\"")) return false;
    if (!append_normalized(&text, color_channel(o.color, 16)) || !text.push_back(' ') || !append_normalized(&text, color_channel(o.color, 8)) || !text.push_back(' ') ||
        !append_normalized(&text, color_channel(o.color, 0)))
      return false;
    if (!text.append("\"/>\n        </Appearance>\n")) return false;
    if (!text.append("        <IndexedFaceSet solid=\"false\" coordIndex=\"")) return false;
    for (uint64_t f = 0; f < o.mesh.face_count(); ++f) {
      const Face& face = o.mesh.faces()[f];
      for (uint8_t k = 0; k < face.count; ++k) {
        if (!text.append_uint(face.index(k)) || !text.push_back(' ')) return false;
      }
      if (!text.append("-1 ")) return false;
    }
    if (!text.append("\" colorIndex=\"")) return false;
    for (uint64_t f = 0; f < o.mesh.face_count(); ++f) {
      const Face& face = o.mesh.faces()[f];
      for (uint8_t k = 0; k < face.count; ++k) {
        if (!text.append("0 ")) return false;
      }
      if (!text.append("-1 ")) return false;
    }
    if (!text.append("\">\n          <Color color=\"")) return false;
    if (!append_normalized(&text, color_channel(o.color, 16)) || !text.push_back(' ') || !append_normalized(&text, color_channel(o.color, 8)) || !text.push_back(' ') ||
        !append_normalized(&text, color_channel(o.color, 0)))
      return false;
    if (!text.append("\"/>\n          <Coordinate point=\"")) return false;
    for (uint64_t v = 0; v < o.mesh.vertex_count(); ++v) {
      const Vec3& p = o.mesh.vertices()[v];
      if (v != 0 && !text.append(", ")) return false;
      if (!append_float(&text, p.x) || !text.push_back(' ') || !append_float(&text, p.y) || !text.push_back(' ') || !append_float(&text, p.z)) return false;
    }
    if (!text.append("\"/>\n        </IndexedFaceSet>\n      </Shape>\n    </Transform>\n")) return false;
  }
  if (!text.append("  </Scene>\n</X3D>\n")) return false;
  return out->assign(text.view());
}

// --- Import ---------------------------------------------------------------------------------

namespace {

struct XNode {
  StringView tag;
  StringView def, use;
  StringView translation, rotation, scale, center, scale_orientation;
  StringView point, coord_index, color, color_index, color_per_vertex, diffuse_color, transparency;
  StringView radius, height, size, bottom_radius;
  StringView meta_name, meta_value, which_choice;
  List<const XNode*> children;
  explicit XNode(allocators::IAllocator& allocator) : children(allocator) {}
};

StringView attr(const xml::Reader& r, StringView name) {
  StringView v;
  if (!r.attribute_local(name, &v)) return StringView();
  return v;
}

bool has(StringView v) { return v.data() != nullptr; }

struct ParseContext {
  allocators::IAllocator& allocator;
  List<UniquePointer<XNode>> nodes;
  uint64_t count = 0;
  enum class Problem : uint8_t { None, Bad, TooMany, Oom } problem = Problem::None;
  explicit ParseContext(allocators::IAllocator& a) : allocator(a), nodes(a) {}
};

const XNode* parse_node(xml::Reader& r, ParseContext& ctx) {
  if (ctx.count >= kMaxNodes) {
    ctx.problem = ParseContext::Problem::TooMany;
    return nullptr;
  }
  UniquePointer<XNode> owned = UniquePointer<XNode>::make(ctx.allocator, ctx.allocator);
  if (!owned) {
    ctx.problem = ParseContext::Problem::Oom;
    return nullptr;
  }
  XNode* node = owned.get();
  ++ctx.count;
  node->tag = r.local();
  node->def = attr(r, "DEF");
  node->use = attr(r, "USE");
  node->translation = attr(r, "translation");
  node->rotation = attr(r, "rotation");
  node->scale = attr(r, "scale");
  node->center = attr(r, "center");
  node->scale_orientation = attr(r, "scaleOrientation");
  node->point = attr(r, "point");
  node->coord_index = attr(r, "coordIndex");
  node->color = attr(r, "color");
  node->color_index = attr(r, "colorIndex");
  node->color_per_vertex = attr(r, "colorPerVertex");
  node->diffuse_color = attr(r, "diffuseColor");
  node->transparency = attr(r, "transparency");
  node->radius = attr(r, "radius");
  node->height = attr(r, "height");
  node->size = attr(r, "size");
  node->bottom_radius = attr(r, "bottomRadius");
  node->meta_name = attr(r, "name");
  node->meta_value = attr(r, "value");
  node->which_choice = attr(r, "whichChoice");
  if (!ctx.nodes.push_back(static_cast<UniquePointer<XNode>&&>(owned))) {
    ctx.problem = ParseContext::Problem::Oom;
    return nullptr;
  }
  const uint32_t depth = r.depth();
  while (r.next_child(depth)) {
    const XNode* child = parse_node(r, ctx);
    if (!child) return nullptr;
    if (!node->children.push_back(child)) {
      ctx.problem = ParseContext::Problem::Oom;
      return nullptr;
    }
  }
  if (r.too_deep()) {
    ctx.problem = ParseContext::Problem::Bad;
    return nullptr;
  }
  return node;
}

uint64_t hash_name(StringView s) {
  uint64_t h = 1469598103934665603ull;
  for (uint64_t i = 0; i < s.size(); ++i) {
    h ^= static_cast<uint8_t>(s[i]);
    h *= 1099511628211ull;
  }
  return h;
}

// DEF definitions, looked up by USE through an open-addressing hash table (raw attribute names).
class DefTable {
 public:
  explicit DefTable(allocators::IAllocator& a) : defs_(a), slots_(a) {}
  bool build(const List<UniquePointer<XNode>>& nodes) {
    for (uint64_t i = 0; i < nodes.count(); ++i) {
      const XNode* node = nodes[i].get();
      if (node && has(node->def) && node->def.size() > 0) {
        if (!defs_.push_back(node)) return false;
      }
    }
    uint64_t capacity = 8;
    while (capacity < defs_.count() * 2 + 1) {
      if (capacity > (1ull << 30)) return false;
      capacity <<= 1;
    }
    if (!slots_.resize(capacity)) return false;
    for (uint64_t i = 0; i < capacity; ++i) slots_[i] = -1;
    for (uint64_t i = 0; i < defs_.count(); ++i) {
      const uint64_t mask = capacity - 1;
      uint64_t at = hash_name(defs_[i]->def) & mask;
      while (slots_[at] >= 0) {
        if (defs_[static_cast<uint64_t>(slots_[at])]->def.equals(defs_[i]->def)) break;
        at = (at + 1) & mask;
      }
      if (slots_[at] < 0) slots_[at] = static_cast<int32_t>(i);
    }
    return true;
  }
  const XNode* find(StringView name) const {
    const uint64_t capacity = slots_.count();
    if (capacity == 0) return nullptr;
    const uint64_t mask = capacity - 1;
    uint64_t at = hash_name(name) & mask;
    for (uint64_t probes = 0; probes <= capacity; ++probes) {
      const int32_t index = slots_[at];
      if (index < 0) return nullptr;
      const XNode* node = defs_[static_cast<uint64_t>(index)];
      if (node->def.equals(name)) return node;
      at = (at + 1) & mask;
    }
    return nullptr;
  }

 private:
  List<const XNode*> defs_;
  List<int32_t> slots_;
};

// A number token scanner over decoded attribute text: tokens are separated by blanks or commas.
struct NumberScanner {
  StringView text;
  uint64_t at = 0;
  explicit NumberScanner(StringView t) : text(t) {}
  void skip_separators() {
    while (at < text.size() && (is_space(text[at]) || text[at] == ',')) ++at;
  }
  bool next_token(StringView* token) {
    skip_separators();
    if (at >= text.size()) return false;
    const uint64_t start = at;
    while (at < text.size() && !is_space(text[at]) && text[at] != ',') ++at;
    *token = text.substr(start, at - start);
    return true;
  }
};

enum class NumResult : uint8_t { Ok, Bad, TooMany, Oom };

NumResult parse_float_list(StringView raw, String* scratch, List<float>* out, uint64_t max) {
  out->clear();
  scratch->clear();
  if (!xml::append_decoded(scratch, raw)) return NumResult::Oom;
  NumberScanner scanner(scratch->view());
  StringView token;
  while (scanner.next_token(&token)) {
    float v = 0;
    if (!parse_float(token, &v)) return NumResult::Bad;
    if (out->count() >= max) return NumResult::TooMany;
    if (!out->push_back(v)) return NumResult::Oom;
  }
  return NumResult::Ok;
}

bool parse_int_token(StringView token, int64_t* out);

NumResult parse_int_list(StringView raw, String* scratch, List<int64_t>* out, uint64_t max) {
  out->clear();
  scratch->clear();
  if (!xml::append_decoded(scratch, raw)) return NumResult::Oom;
  NumberScanner scanner(scratch->view());
  StringView token;
  while (scanner.next_token(&token)) {
    int64_t value = 0;
    if (!parse_int_token(token, &value)) return NumResult::Bad;
    if (out->count() >= max) return NumResult::TooMany;
    if (!out->push_back(value)) return NumResult::Oom;
  }
  return NumResult::Ok;
}

bool parse_int_token(StringView token, int64_t* out) {
  if (token.empty()) return false;
  uint64_t i = 0;
  bool negative = false;
  if (token[0] == '-' || token[0] == '+') {
    negative = token[0] == '-';
    ++i;
  }
  if (i >= token.size()) return false;
  int64_t value = 0;
  for (; i < token.size(); ++i) {
    const char c = token[i];
    if (c < '0' || c > '9') return false;
    value = value * 10 + (c - '0');
    if (value > 1000000000) return false;
  }
  *out = negative ? -value : value;
  return true;
}

uint32_t color_from_rgb(float r, float g, float b, float alpha) {
  auto channel = [](float v) -> uint32_t {
    if (!(v > 0)) v = 0;
    if (v > 1) v = 1;
    return static_cast<uint32_t>(v * 255.0f + 0.5f);
  };
  const uint32_t a = channel(alpha);
  return (a << 24) | (channel(r) << 16) | (channel(g) << 8) | channel(b);
}

struct TraverseContext {
  allocators::IAllocator& allocator;
  List<UniquePointer<Object3D>>* fresh;
  const DefTable* defs;
  int32_t selected = -1;
  uint64_t objects = 0;
  uint64_t budget = 400000;
  StringView message;
  bool failed = false;

  bool fail_with(StringView msg) {
    if (!failed) {
      failed = true;
      message = msg;
    }
    return false;
  }
};

const XNode* resolve_use(const DefTable& defs, const XNode* node, uint32_t depth) {
  for (uint32_t i = 0; i < 32 && node && has(node->use); ++i) {
    if (depth++ > 64) return nullptr;
    node = defs.find(node->use);
  }
  return node;
}

bool parse_float_components(StringView raw, uint32_t count, float* values, TraverseContext& t) {
  String scratch(t.allocator);
  StringView token;
  scratch.clear();
  if (!xml::append_decoded(&scratch, raw)) return t.fail_with("Not enough memory to open the X3D file.");
  NumberScanner scanner(scratch.view());
  uint32_t i = 0;
  while (scanner.next_token(&token)) {
    if (i >= count) return t.fail_with("The X3D file is damaged.");
    if (!parse_float(token, &values[i])) return t.fail_with("The X3D file is damaged.");
    ++i;
  }
  if (i != count) return t.fail_with("The X3D file is damaged.");
  return true;
}

bool decode_name(const XNode* node, String* scratch, StringView* out) {
  // Decodes node->meta_value (bounded) into scratch.
  scratch->clear();
  if (!has(node->meta_value)) return false;
  StringView raw = node->meta_value;
  if (raw.size() > 1024) raw = raw.first(1024);
  if (!xml::append_decoded(scratch, raw)) return false;
  if (scratch->size() > kMaxNameBytes) scratch->truncate(kMaxNameBytes);
  *out = scratch->view();
  return true;
}

bool push_object(TraverseContext& t, UniquePointer<Object3D>&& owned) {
  if (!owned) return t.fail_with("Not enough memory to open the X3D file.");
  if (t.fresh->count() >= kMaxObjects) return t.fail_with("The X3D file has too many objects.");
  Object3D* raw = owned.get();
  if (raw->name.empty()) {
    if (!raw->name.assign("Object")) return t.fail_with("Not enough memory to open the X3D file.");
  }
  if (raw->name.size() > kMaxNameBytes) raw->name.truncate(kMaxNameBytes);
  bool taken = true;
  uint32_t suffix = 0;
  while (taken) {
    taken = false;
    for (uint64_t i = 0; i < t.fresh->count(); ++i) {
      if ((*t.fresh)[i]->name.equals(raw->name.view())) {
        taken = true;
        break;
      }
    }
    if (!taken) break;
    if (++suffix >= 10000) return t.fail_with("The X3D file has too many objects with the same name.");
    const StringView view = raw->name.view();
    uint64_t base_len = view.size();
    if (base_len > 4 && view[base_len - 4] == '.') {
      bool digits = true;
      for (uint64_t k = 1; k <= 3; ++k)
        if (view[base_len - k] < '0' || view[base_len - k] > '9') digits = false;
      if (digits) base_len -= 4;
    }
    String base(t.allocator);
    if (!base.assign(view.substr(0, base_len)) || !raw->name.assign(base.view()) || !raw->name.push_back('.'))
      return t.fail_with("Not enough memory to open the X3D file.");
    const char digits[3] = {static_cast<char>('0' + (suffix / 100) % 10), static_cast<char>('0' + (suffix / 10) % 10),
                            static_cast<char>('0' + suffix % 10)};
    if (!raw->name.append(StringView(digits, 3))) return t.fail_with("Not enough memory to open the X3D file.");
  }
  if (!t.fresh->push_back(static_cast<UniquePointer<Object3D>&&>(owned))) return t.fail_with("Not enough memory to open the X3D file.");
  if (t.selected < 0) t.selected = static_cast<int32_t>(t.fresh->count()) - 1;
  return true;
}

bool emit_object(TraverseContext& t, UniquePointer<Object3D>&& owned, const Mat4& world, StringView name_hint) {
  if (!owned) return t.fail_with("Not enough memory to open the X3D file.");
  Object3D* object = owned.get();
  if (object->mesh.vertex_count() == 0 || object->mesh.face_count() == 0) return true;   // (empty geometry is skipped)
  if (!decompose_transform(world, object)) return t.fail_with("The X3D file has a transform that is too large.");
  if (has(name_hint) && !name_hint.empty()) {
    if (!object->name.assign(name_hint)) return t.fail_with("Not enough memory to open the X3D file.");
  } else if (!object->name.assign("Object")) {
    return t.fail_with("Not enough memory to open the X3D file.");
  }
  if (t.objects >= kMaxObjects) return t.fail_with("The X3D file has too many objects.");
  if (!push_object(t, static_cast<UniquePointer<Object3D>&&>(owned))) return false;
  ++t.objects;
  return true;
}

bool apply_material(TraverseContext& t, const XNode* material, uint32_t* color) {
  if (!material) return true;
  if (has(material->diffuse_color)) {
    float rgb[3];
    if (!parse_float_components(material->diffuse_color, 3, rgb, t)) return false;
    float alpha = 1.0f;
    if (has(material->transparency)) {
      if (!parse_float_components(material->transparency, 1, &alpha, t)) return false;
      alpha = 1.0f - alpha;
    }
    *color = color_from_rgb(rgb[0], rgb[1], rgb[2], alpha);
  }
  return true;
}

bool emit_indexed_face_set(TraverseContext& t, const XNode* geometry, uint32_t default_color, List<UniquePointer<Object3D>>* out) {
  const XNode* coordinate = nullptr;
  const XNode* color_node = nullptr;
  for (uint64_t i = 0; i < geometry->children.count(); ++i) {
    const XNode* child = geometry->children[i];
    if (!child) continue;
    if (child->tag.equals("Coordinate") && !coordinate) coordinate = child;
    else if (child->tag.equals("Color") && !color_node) color_node = child;
  }
  if (!coordinate || !has(coordinate->point)) return t.fail_with("The X3D file has an IndexedFaceSet without coordinates.");
  if (!has(geometry->coord_index)) return t.fail_with("The X3D file has an IndexedFaceSet without faces.");
  if (color_node) {
    color_node = resolve_use(*t.defs, color_node, 0);
    if (!color_node) return t.fail_with("The X3D file is damaged.");
  }
  bool color_per_vertex = true;
  if (has(geometry->color_per_vertex)) {
    const StringView raw = format_detail::trim(geometry->color_per_vertex);
    if (raw.equals("true") || raw.equals("1")) color_per_vertex = true;
    else if (raw.equals("false") || raw.equals("0")) color_per_vertex = false;
    else return t.fail_with("The X3D file is damaged.");
  }

  Mesh mesh(t.allocator);
  {
    List<float> coords(t.allocator);
    String scratch(t.allocator);
    const uint64_t max_floats = kMaxVertices * 3;
    const NumResult result = parse_float_list(coordinate->point, &scratch, &coords, max_floats > 3000000 ? max_floats : 3000000);
    if (result == NumResult::Bad) return t.fail_with("The X3D file has a damaged vertex.");
    if (result == NumResult::TooMany) return t.fail_with("The X3D file is too large.");
    if (result == NumResult::Oom) return t.fail_with("Not enough memory to open the X3D file.");
    if (coords.count() == 0 || coords.count() % 3 != 0 || coords.count() / 3 > kMaxVertices) return t.fail_with("The X3D file is too large.");
    for (uint64_t i = 0; i < coords.count(); i += 3)
      if (!mesh.add_vertex({coords[i], coords[i + 1], coords[i + 2]})) return t.fail_with("Not enough memory to open the X3D file.");
  }

  List<uint32_t> colors(t.allocator);
  if (color_node && has(color_node->color)) {
    List<float> rgb(t.allocator);
    String scratch(t.allocator);
    const NumResult result = parse_float_list(color_node->color, &scratch, &rgb, 3000000);
    if (result == NumResult::Bad) return t.fail_with("The X3D file is damaged.");
    if (result == NumResult::TooMany) return t.fail_with("The X3D file is too large.");
    if (result == NumResult::Oom) return t.fail_with("Not enough memory to open the X3D file.");
    if (rgb.count() < 3 || rgb.count() % 3 != 0) return t.fail_with("The X3D file is damaged.");
    for (uint64_t i = 0; i < rgb.count(); i += 3)
      if (!colors.push_back(color_from_rgb(rgb[i], rgb[i + 1], rgb[i + 2], 1.0f))) return t.fail_with("Not enough memory to open the X3D file.");
  }
  const bool have_colors = colors.count() > 0;
  List<uint32_t> flat_color_indices(t.allocator);
  if (has(geometry->color_index)) {
    if (!have_colors) return t.fail_with("The X3D file has a colour index without colours.");
    List<int64_t> parsed(t.allocator);
    String scratch(t.allocator);
    const NumResult result = parse_int_list(geometry->color_index, &scratch, &parsed, 3000000);
    if (result == NumResult::Bad) return t.fail_with("The X3D file has a damaged colour index.");
    if (result == NumResult::TooMany) return t.fail_with("The X3D file is too large.");
    if (result == NumResult::Oom) return t.fail_with("Not enough memory to open the X3D file.");
    for (uint64_t i = 0; i < parsed.count(); ++i) {
      const int64_t value = parsed[i];
      if (value == -1) continue;
      if (value < 0 || static_cast<uint64_t>(value) >= colors.count()) return t.fail_with("The X3D file refers to a colour that is not there.");
      if (!flat_color_indices.push_back(static_cast<uint32_t>(value))) return t.fail_with("Not enough memory to open the X3D file.");
    }
  }

  List<uint32_t> face_colors(t.allocator);
  {
    String scratch(t.allocator);
    if (!xml::append_decoded(&scratch, geometry->coord_index)) return t.fail_with("Not enough memory to open the X3D file.");
    NumberScanner scanner(scratch.view());
    StringView token;
    List<uint32_t> corners(t.allocator);
    const uint64_t vertex_count = mesh.vertex_count();
    const bool indexed_colors = has(geometry->color_index);
    uint64_t color_cursor = 0;
    uint64_t face_number = 0;
    uint32_t face_color = default_color;
    auto take_color = [&](uint64_t key, uint32_t* out_color) -> bool {
      if (!have_colors) {
        *out_color = default_color;
        return true;
      }
      if (indexed_colors) {
        if (color_cursor >= flat_color_indices.count()) return t.fail_with("The X3D file has a damaged colour index.");
        *out_color = colors[flat_color_indices[color_cursor++]];
      } else {
        if (key >= colors.count()) return t.fail_with("The X3D file refers to a colour that is not there.");
        *out_color = colors[key];
      }
      return true;
    };
    auto close_face = [&]() -> bool {
      const uint64_t n = corners.count();
      if (n == 0) return true;
      if (n < 3) return t.fail_with("The X3D file has a damaged face.");
      if (n == 4) {
        if (!mesh.add_quad(corners[0], corners[1], corners[2], corners[3]))
          return t.fail_with(mesh.face_count() >= kMaxFaces ? StringView("The X3D file is too large.") : StringView("Not enough memory to open the X3D file."));
        if (!face_colors.push_back(face_color)) return t.fail_with("Not enough memory to open the X3D file.");
      } else {
        for (uint64_t i = 1; i + 1 < n; ++i) {
          if (!mesh.add_triangle(corners[0], corners[i], corners[i + 1]))
            return t.fail_with(mesh.face_count() >= kMaxFaces ? StringView("The X3D file is too large.") : StringView("Not enough memory to open the X3D file."));
          if (!face_colors.push_back(face_color)) return t.fail_with("Not enough memory to open the X3D file.");
        }
      }
      corners.clear();
      ++face_number;
      return true;
    };
    while (scanner.next_token(&token)) {
      int64_t value = 0;
      if (!parse_int_token(token, &value)) return t.fail_with("The X3D file has a damaged face.");
      if (value == -1) {
        if (!close_face()) return false;
        continue;
      }
      if (value < 0 || static_cast<uint64_t>(value) >= vertex_count) return t.fail_with("The X3D file refers to vertices that are not there.");
      if (have_colors) {
        if (color_per_vertex) {
          uint32_t c = default_color;
          if (!take_color(static_cast<uint64_t>(value), &c)) return false;
          if (corners.empty()) face_color = c;
        } else if (corners.empty()) {
          if (!take_color(face_number, &face_color)) return false;
        }
      }
      if (corners.count() >= 65536) return t.fail_with("The X3D file is too large.");
      if (!corners.push_back(static_cast<uint32_t>(value))) return t.fail_with("Not enough memory to open the X3D file.");
    }
    if (!close_face()) return false;
    if (have_colors && indexed_colors && color_cursor != flat_color_indices.count())
      return t.fail_with("The X3D file has a damaged colour index.");
    if (mesh.face_count() == 0) return t.fail_with("The X3D file has an empty object.");
  }

  // The editor gives each object one colour: group the faces by colour, in the order the colours first appear.
  struct FaceGroup {
    FaceGroup(allocators::IAllocator& allocator, uint32_t c) : color(c), faces(allocator) {}
    uint32_t color;
    List<uint64_t> faces;
  };
  List<UniquePointer<FaceGroup>> groups(t.allocator);
  for (uint64_t f = 0; f < mesh.face_count(); ++f) {
    const uint32_t color = face_colors[f];
    FaceGroup* group = nullptr;
    for (uint64_t g = 0; g < groups.count(); ++g)
      if (groups[g]->color == color) {
        group = groups[g].get();
        break;
      }
    if (!group) {
      if (groups.count() >= kMaxObjects) return t.fail_with("The X3D file has too many objects.");
      UniquePointer<FaceGroup> owned = UniquePointer<FaceGroup>::make(t.allocator, t.allocator, color);
      if (!owned) return t.fail_with("Not enough memory to open the X3D file.");
      group = owned.get();
      if (!groups.push_back(static_cast<UniquePointer<FaceGroup>&&>(owned))) return t.fail_with("Not enough memory to open the X3D file.");
    }
    if (!group->faces.push_back(f)) return t.fail_with("Not enough memory to open the X3D file.");
  }
  for (uint64_t g = 0; g < groups.count(); ++g) {
    UniquePointer<Object3D> owned = UniquePointer<Object3D>::make(t.allocator, t.allocator);
    if (!owned) return t.fail_with("Not enough memory to open the X3D file.");
    owned->color = groups[g]->color;
    List<int32_t> remap(t.allocator);
    if (!remap.resize(mesh.vertex_count())) return t.fail_with("Not enough memory to open the X3D file.");
    for (uint64_t v = 0; v < remap.count(); ++v) remap[v] = -1;
    for (uint64_t f = 0; f < groups[g]->faces.count(); ++f) {
      const Face& face = mesh.faces()[groups[g]->faces[f]];
      uint32_t mapped[4] = {0, 0, 0, 0};
      for (uint8_t k = 0; k < face.count; ++k) {
        const uint32_t old = face.index(k);
        if (remap[old] < 0) {
          if (!owned->mesh.add_vertex(mesh.vertices()[old])) return t.fail_with("Not enough memory to open the X3D file.");
          remap[old] = static_cast<int32_t>(owned->mesh.vertex_count() - 1);
        }
        mapped[k] = static_cast<uint32_t>(remap[old]);
      }
      const bool added = face.count == 4 ? owned->mesh.add_quad(mapped[0], mapped[1], mapped[2], mapped[3])
                                         : owned->mesh.add_triangle(mapped[0], mapped[1], mapped[2]);
      if (!added) return t.fail_with("Not enough memory to open the X3D file.");
    }
    if (!out->push_back(static_cast<UniquePointer<Object3D>&&>(owned))) return t.fail_with("Not enough memory to open the X3D file.");
  }
  return true;
}

bool scale_vertices(Mesh* mesh, float sx, float sy, float sz, TraverseContext& t) {
  for (uint64_t i = 0; i < mesh->vertex_count(); ++i) {
    Vec3& v = mesh->vertices()[i];
    const double x = static_cast<double>(v.x) * sx, y = static_cast<double>(v.y) * sy, z = static_cast<double>(v.z) * sz;
    if (!finite_double(x) || !finite_double(y) || !finite_double(z) || x > kMaxCoordinate || x < -kMaxCoordinate || y > kMaxCoordinate ||
        y < -kMaxCoordinate || z > kMaxCoordinate || z < -kMaxCoordinate)
      return t.fail_with("The X3D file has a primitive that is too large.");
    v = {static_cast<float>(x), static_cast<float>(y), static_cast<float>(z)};
  }
  return true;
}

bool emit_primitive(TraverseContext& t, const XNode* geometry, Object3D* object) {
  Primitive kind = Primitive::Cube;
  if (geometry->tag.equals("Box")) kind = Primitive::Cube;
  else if (geometry->tag.equals("Sphere")) kind = Primitive::Sphere;
  else if (geometry->tag.equals("Cylinder")) kind = Primitive::Cylinder;
  else if (geometry->tag.equals("Cone")) kind = Primitive::Cone;
  else return false;
  if (!build_primitive(kind, &object->mesh)) return t.fail_with("Not enough memory to open the X3D file.");
  float sx = 1, sy = 1, sz = 1;
  if (kind == Primitive::Cube) {
    float dims[3] = {2, 2, 2};
    if (has(geometry->size) && !parse_float_components(geometry->size, 3, dims, t)) return false;
    if (!(dims[0] >= 0) || !(dims[1] >= 0) || !(dims[2] >= 0)) return t.fail_with("The X3D file is damaged.");
    sx = dims[0] / 2.0f;
    sy = dims[1] / 2.0f;
    sz = dims[2] / 2.0f;
  } else if (kind == Primitive::Sphere) {
    float radius = 1;
    if (has(geometry->radius) && !parse_float_components(geometry->radius, 1, &radius, t)) return false;
    if (!(radius >= 0)) return t.fail_with("The X3D file is damaged.");
    sx = sy = sz = radius;
  } else {
    float radius = 1;
    float height = 2;
    if (kind == Primitive::Cone) {
      if (has(geometry->bottom_radius) && !parse_float_components(geometry->bottom_radius, 1, &radius, t)) return false;
    } else {
      if (has(geometry->radius) && !parse_float_components(geometry->radius, 1, &radius, t)) return false;
    }
    if (has(geometry->height) && !parse_float_components(geometry->height, 1, &height, t)) return false;
    if (!(radius >= 0) || !(height >= 0)) return t.fail_with("The X3D file is damaged.");
    sx = sy = radius;
    sz = height / 2.0f;
  }
  if (!scale_vertices(&object->mesh, sx, sy, sz, t)) return false;
  return true;
}

bool emit_shape(TraverseContext& t, const XNode* shape, const Mat4& world, StringView hint) {
  const XNode* material = nullptr;
  const XNode* geometry = nullptr;
  for (uint64_t i = 0; i < shape->children.count(); ++i) {
    const XNode* child = shape->children[i];
    if (!child) continue;
    if (child->tag.equals("Appearance")) {
      for (uint64_t j = 0; j < child->children.count(); ++j) {
        const XNode* part = child->children[j];
        if (!part) continue;
        if (part->tag.equals("Material") && !material) material = part;
      }
    } else if (!geometry && (child->tag.equals("IndexedFaceSet") || child->tag.equals("Box") || child->tag.equals("Sphere") ||
                             child->tag.equals("Cylinder") || child->tag.equals("Cone"))) {
      geometry = child;
    }
  }
  if (!geometry) return true;   // (a shape with geometry the editor does not support)
  geometry = resolve_use(*t.defs, geometry, 0);
  if (!geometry) return t.fail_with("The X3D file is damaged.");
  material = material ? resolve_use(*t.defs, material, 0) : nullptr;
  uint32_t default_color = Scene::palette_color(t.objects);
  if (material && !apply_material(t, material, &default_color)) return false;
  StringView name = hint;
  if (has(shape->def) && !shape->def.empty()) name = shape->def;
  if (geometry->tag.equals("IndexedFaceSet")) {
    List<UniquePointer<Object3D>> built(t.allocator);
    if (!emit_indexed_face_set(t, geometry, default_color, &built)) return false;
    for (uint64_t i = 0; i < built.count(); ++i) {
      if (!emit_object(t, static_cast<UniquePointer<Object3D>&&>(built[i]), world, name)) return false;
    }
    return true;
  }
  UniquePointer<Object3D> owned = UniquePointer<Object3D>::make(t.allocator, t.allocator);
  if (!owned) return t.fail_with("Not enough memory to open the X3D file.");
  if (!emit_primitive(t, geometry, owned.get())) return false;
  owned->color = default_color;
  return emit_object(t, static_cast<UniquePointer<Object3D>&&>(owned), world, name);
}

bool traverse(TraverseContext& t, const XNode* node, const Mat4& parent, StringView hint, uint32_t depth) {
  if (t.failed) return false;
  if (!node) return true;
  if (depth > 64) return t.fail_with("The X3D file has too many nested nodes.");
  if (t.budget == 0) return t.fail_with("The X3D file is too large.");
  --t.budget;
  if (has(node->use)) {
    const XNode* target = resolve_use(*t.defs, node, 0);
    if (!target) return t.fail_with("The X3D file refers to a node that is not there.");
    return traverse(t, target, parent, hint, depth + 1);
  }
  const StringView tag = node->tag;
  if (tag.equals("Transform")) {
    float tr[3] = {0, 0, 0};
    if (has(node->translation) && !parse_float_components(node->translation, 3, tr, t)) return false;
    float rot[4] = {0, 0, 1, 0};
    if (has(node->rotation) && !parse_float_components(node->rotation, 4, rot, t)) return false;
    float sc[3] = {1, 1, 1};
    if (has(node->scale) && !parse_float_components(node->scale, 3, sc, t)) return false;
    float center[3] = {0, 0, 0};
    if (has(node->center) && !parse_float_components(node->center, 3, center, t)) return false;
    float so[4] = {0, 0, 1, 0};
    if (has(node->scale_orientation) && !parse_float_components(node->scale_orientation, 4, so, t)) return false;
    Mat4 local = translation({tr[0], tr[1], tr[2]});
    local = multiply(local, translation({center[0], center[1], center[2]}));
    local = multiply(local, axis_angle({rot[0], rot[1], rot[2]}, rot[3]));
    local = multiply(local, axis_angle({so[0], so[1], so[2]}, so[3]));
    local = multiply(local, scaling({sc[0], sc[1], sc[2]}));
    local = multiply(local, axis_angle({so[0], so[1], so[2]}, -so[3]));
    local = multiply(local, translation({-center[0], -center[1], -center[2]}));
    const Mat4 world = multiply(parent, local);
    String name_storage(t.allocator);
    StringView name_hint = hint;
    for (uint64_t i = 0; i < node->children.count(); ++i) {
      const XNode* child = node->children[i];
      if (!child || !child->tag.equals("MetadataString")) continue;
      if (has(child->meta_name) && child->meta_name.equals("name") && has(child->meta_value)) {
        String decoded(t.allocator);
        StringView value;
        if (!decode_name(child, &decoded, &value)) continue;
        if (!value.empty()) {
          if (!name_storage.assign(value)) return t.fail_with("Not enough memory to open the X3D file.");
          name_hint = name_storage.view();
        }
      }
    }
    if (name_hint.empty() && has(node->def) && !node->def.empty()) name_hint = node->def;
    for (uint64_t i = 0; i < node->children.count(); ++i) {
      const XNode* child = node->children[i];
      if (!child) continue;
      if (child->tag.equals("MetadataString")) continue;
      if (!traverse(t, child, world, name_hint, depth + 1)) return false;
    }
    return true;
  }
  if (tag.equals("Group") || tag.equals("StaticGroup") || tag.equals("Scene") || tag.equals("Collision") || tag.equals("Anchor") ||
      tag.equals("Billboard") || tag.equals("Switch")) {
    StringView child_hint = hint;
    if (has(node->def) && !node->def.empty()) child_hint = node->def;
    // Switch: follow whichChoice when it names a single child, else all children.
    int64_t which = 0;   // (Switch: whichChoice defaults to 0, the first child)
    const bool is_switch = tag.equals("Switch");
    if (is_switch && has(node->which_choice)) {
      if (!parse_int_token(node->which_choice, &which)) return t.fail_with("The X3D file is damaged.");
    }
    uint64_t seen = 0;
    for (uint64_t i = 0; i < node->children.count(); ++i) {
      const XNode* child = node->children[i];
      if (!child) continue;
      const uint64_t index = seen++;
      if (is_switch && (which < 0 || index != static_cast<uint64_t>(which))) continue;
      if (!traverse(t, child, parent, child_hint, depth + 1)) return false;
    }
    return true;
  }
  if (tag.equals("LOD")) {
    // The first child is the highest level of detail.
    for (uint64_t i = 0; i < node->children.count(); ++i) {
      const XNode* child = node->children[i];
      if (child) return traverse(t, child, parent, hint, depth + 1);
    }
    return true;
  }
  if (tag.equals("Shape")) return emit_shape(t, node, parent, hint);
  return true;   // unknown node: ignored
}

}  // namespace

bool Scene::import_x3d(StringView text, String* error) {
  xml::Reader r(text);
  xml::Event event = r.event();
  while ((event = r.next()) != xml::Event::Start) {
    if (event == xml::Event::Eof) return fail(error, "This is not an X3D model.");
  }
  const XNode* root = nullptr;
  {
    ParseContext ctx(allocator_);
    if (!r.is("X3D") && !r.is("Scene")) return fail(error, "This is not an X3D model.");
    root = parse_node(r, ctx);
    if (!root) {
      switch (ctx.problem) {
        case ParseContext::Problem::Oom: return fail(error, "Not enough memory to open the X3D file.");
        case ParseContext::Problem::TooMany: return fail(error, "The X3D file is too large.");
        case ParseContext::Problem::Bad: return fail(error, "The X3D file is damaged.");
        case ParseContext::Problem::None: break;
      }
      return fail(error, "The X3D file is damaged.");
    }
    if (r.event() != xml::Event::End || r.too_deep()) return fail(error, "The X3D file is damaged.");
    // Root must be <X3D> (with a <Scene> child) or <Scene>.
    const XNode* scene_node = nullptr;
    if (root->tag.equals("Scene")) {
      scene_node = root;
    } else {
      for (uint64_t i = 0; i < root->children.count(); ++i) {
        const XNode* child = root->children[i];
        if (child && child->tag.equals("Scene")) {
          scene_node = child;
          break;
        }
      }
      if (!scene_node) return fail(error, "This is not an X3D model.");
    }
    DefTable defs(allocator_);
    if (!defs.build(ctx.nodes)) return fail(error, "Not enough memory to open the X3D file.");
    List<UniquePointer<Object3D>> fresh(allocator_);
    TraverseContext t{allocator_, &fresh, &defs, -1, 0, 400000, StringView(), false};
    if (!traverse(t, scene_node, Mat4(), StringView(), 0)) return fail(error, t.message.empty() ? StringView("The X3D file is damaged.") : t.message);
    if (fresh.empty()) return fail(error, "The X3D file has no mesh in it.");
    if (!install(&fresh, t.selected, false)) return fail(error, "Not enough memory to open the X3D file.");
  }
  return true;
}

}  // namespace model3d
