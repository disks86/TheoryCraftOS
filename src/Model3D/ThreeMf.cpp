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

// The 3MF file format (3D Manufacturing Format core specification 1.x): an Open Packaging Conventions ZIP archive
// that holds a 3D model part. The writer makes a package with [Content_Types].xml, _rels/.rels and
// 3D/3dmodel.model; the reader finds the model through the package relationships (or 3D/3dmodel.model) and reads
// mesh objects, component hierarchies, build transforms, units and colours from base materials and colour groups.
// The writer uses a colour group (the 3MF materials extension); the reader accepts both. The package is
// untrusted: the ZIP reader checks its sizes and CRCs, and every number, index, count and nesting depth is checked
// here.
#include "Model3D/FormatInternal.hpp"
#include "Math/FloatMath.hpp"
#include "Media/Zip.hpp"
#include "Presentation/Xml.hpp"

namespace model3d {

namespace xml = presentation::xml;
using format_detail::fail;

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr float kMaxCoordinate = 99999.0f;
constexpr uint64_t kMaxPartBytes = 64ull << 20;
constexpr uint32_t kMaxComponentDepth = 32;

// A 3MF transform: a 4 by 3 row-vector matrix. p' = [x y z 1] * M:
//   x' = x*m[0][0] + y*m[1][0] + z*m[2][0] + m[3][0], and so on.
struct Mat {
  double m[4][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}, {0, 0, 0}};
};

Mat multiply(const Mat& a, const Mat& b) {
  Mat out{};
  for (int r = 0; r < 3; ++r)
    for (int c = 0; c < 3; ++c) out.m[r][c] = a.m[r][0] * b.m[0][c] + a.m[r][1] * b.m[1][c] + a.m[r][2] * b.m[2][c];
  for (int c = 0; c < 3; ++c) out.m[3][c] = a.m[3][0] * b.m[0][c] + a.m[3][1] * b.m[1][c] + a.m[3][2] * b.m[2][c] + b.m[3][c];
  return out;
}

double dot3(const double a[3], const double b[3]) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

double asin_(double x) {
  if (x >= 1.0) return kPi / 2;
  if (x <= -1.0) return -kPi / 2;
  return fmath::atan(x / fmath::sqrt(1.0 - x * x));
}

double atan2_(double y, double x) {
  if (x > 0) return fmath::atan(y / x);
  if (x < 0) return y >= 0 ? fmath::atan(y / x) + kPi : fmath::atan(y / x) - kPi;
  if (y > 0) return kPi / 2;
  if (y < 0) return -kPi / 2;
  return 0;
}

bool finite_in_range(double v) { return v == v && v <= static_cast<double>(kMaxCoordinate) && v >= -static_cast<double>(kMaxCoordinate); }

// Splits an object transform into the editor's position, rotation (degrees around X, then Y, then Z) and scale.
// False when the matrix has a shear or a mirror, or a value out of range: the caller then bakes it into the mesh.
bool decompose(const Mat& m, double unit_scale, Vec3* position, Vec3* rotation, Vec3* scale) {
  double r[3][3];
  for (int row = 0; row < 3; ++row)
    for (int col = 0; col < 3; ++col) {
      r[row][col] = m.m[row][col];
      if (!(r[row][col] == r[row][col])) return false;
    }
  const double sx = fmath::sqrt(dot3(r[0], r[0]));
  const double sy = fmath::sqrt(dot3(r[1], r[1]));
  const double sz = fmath::sqrt(dot3(r[2], r[2]));
  if (!(sx > 1e-9) || !(sy > 1e-9) || !(sz > 1e-9)) return false;
  for (int row = 0; row < 3; ++row) {
    const double len = row == 0 ? sx : row == 1 ? sy : sz;
    for (int col = 0; col < 3; ++col) r[row][col] /= len;
  }
  // The rows must stay orthogonal and right-handed.
  if (dot3(r[0], r[1]) > 1e-2 || dot3(r[0], r[1]) < -1e-2 || dot3(r[0], r[2]) > 1e-2 || dot3(r[0], r[2]) < -1e-2 ||
      dot3(r[1], r[2]) > 1e-2 || dot3(r[1], r[2]) < -1e-2)
    return false;
  double cross[3] = {r[1][1] * r[2][2] - r[1][2] * r[2][1], r[1][2] * r[2][0] - r[1][0] * r[2][2],
                     r[1][0] * r[2][1] - r[1][1] * r[2][0]};
  if (dot3(r[0], cross) < 0.999) return false;
  // R = Rz * Ry * Rx (local X first, then Y, then Z), in row-vector form.
  const double sin_y = -r[0][2];
  double x = 0, y = 0, z = 0;
  if (sin_y > 1e-4 || sin_y < -1e-4) {
    const double cos_y = fmath::sqrt(1.0 - sin_y * sin_y);
    y = asin_(sin_y);
    if (cos_y > 1e-6) {
      x = atan2_(r[1][2], r[2][2]);
      z = atan2_(r[0][1], r[0][0]);
    } else if (sin_y > 0) {
      x = atan2_(r[1][0], r[1][1]);
    } else {
      x = atan2_(-r[1][0], r[1][1]);
    }
  } else {
    y = 0;
    x = atan2_(r[1][2], r[2][2]);
    z = atan2_(r[0][1], r[0][0]);
  }
  const double deg = 180.0 / kPi;
  const double px = m.m[3][0] * unit_scale, py = m.m[3][1] * unit_scale, pz = m.m[3][2] * unit_scale;
  if (!finite_in_range(px) || !finite_in_range(py) || !finite_in_range(pz) || !(x * deg == x * deg) || !(y * deg == y * deg) ||
      !(z * deg == z * deg) || !finite_in_range(sx) || !finite_in_range(sy) || !finite_in_range(sz))
    return false;
  *position = {static_cast<float>(px), static_cast<float>(py), static_cast<float>(pz)};
  *rotation = {static_cast<float>(x * deg), static_cast<float>(y * deg), static_cast<float>(z * deg)};
  *scale = {static_cast<float>(sx), static_cast<float>(sy), static_cast<float>(sz)};
  return true;
}

bool parse_transform(StringView raw, Mat* out) {
  double values[12];
  uint64_t at = 0;
  int count = 0;
  while (at < raw.size()) {
    while (at < raw.size() && format_detail::is_space(raw.data()[at])) ++at;
    if (at >= raw.size()) break;
    const uint64_t start = at;
    while (at < raw.size() && !format_detail::is_space(raw.data()[at])) ++at;
    if (count >= 12) return false;
    float value = 0;
    if (!parse_float(raw.substr(start, at - start), &value)) return false;
    values[count++] = value;
  }
  if (count != 12) return false;
  Mat m{};
  for (int i = 0; i < 12; ++i) m.m[i / 3][i % 3] = values[i];
  *out = m;
  return true;
}

int hex_value(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

// 3MF displaycolor ("#RRGGBB" or "#RRGGBBAA", sRGB with alpha) to the editor's 0xAARRGGBB.
bool parse_display_color(StringView raw, uint32_t* out) {
  raw = format_detail::trim(raw);
  if (raw.size() != 7 && raw.size() != 9) return false;
  if (raw.data()[0] != '#') return false;
  const uint32_t channels = raw.size() == 7 ? 3 : 4;
  uint32_t parts[4] = {0, 0, 0, 255};
  for (uint32_t i = 0; i < channels; ++i) {
    const int hi = hex_value(raw[1 + i * 2]), lo = hex_value(raw[2 + i * 2]);
    if (hi < 0 || lo < 0) return false;
    parts[i] = static_cast<uint32_t>(hi * 16 + lo);
  }
  // #RRGGBB and #RRGGBBAA (sRGB) to the editor's 0xAARRGGBB.
  *out = (parts[3] << 24) | (parts[0] << 16) | (parts[1] << 8) | parts[2];
  return true;
}

bool append_display_color(String* out, uint32_t color) {
  static constexpr char kHex[] = "0123456789ABCDEF";
  const uint32_t channels[4] = {(color >> 16) & 0xFF, (color >> 8) & 0xFF, color & 0xFF, (color >> 24) & 0xFF};
  if (!out->push_back('#')) return false;
  for (uint32_t i = 0; i < 4; ++i) {
    const char digits[2] = {kHex[channels[i] >> 4], kHex[channels[i] & 0xF]};
    if (!out->append(StringView(digits, 2))) return false;
  }
  return true;
}

bool make_unique_name(List<UniquePointer<Object3D>>* objects, String* name) {
  if (name->empty()) {
    if (!name->assign(StringView("Object"))) return false;
  }
  if (name->size() > kMaxNameBytes) name->truncate(kMaxNameBytes);
  auto taken = [&](StringView candidate) {
    for (uint64_t i = 0; i < objects->count(); ++i)
      if ((*objects)[i]->name.equals(candidate)) return true;
    return false;
  };
  if (!taken(name->view())) return true;
  for (uint32_t n = 1; n < 10000; ++n) {
    const StringView view = name->view();
    uint64_t base_len = view.size();
    if (base_len > 4 && view[base_len - 4] == '.') {
      bool digits = true;
      for (uint64_t k = 1; k <= 3; ++k)
        if (view[base_len - k] < '0' || view[base_len - k] > '9') digits = false;
      if (digits) base_len -= 4;
    }
    if (!name->assign(view.substr(0, base_len)) || !name->push_back('.')) return false;
    const char digits[3] = {static_cast<char>('0' + (n / 100) % 10), static_cast<char>('0' + (n / 10) % 10), static_cast<char>('0' + n % 10)};
    if (!name->append(StringView(digits, 3))) return false;
    if (!taken(name->view())) return true;
  }
  return false;
}

// The 3MF object as read: its id, name, material reference, mesh in its own coordinates and its components.
struct Component {
  uint32_t object_id = 0;
  Mat transform;
};

struct ObjectDef {
  explicit ObjectDef(allocators::IAllocator& allocator) : name(allocator), mesh(allocator), components(allocator) {}
  uint32_t id = 0;
  String name;
  Mesh mesh;
  List<Component> components;
  bool has_mesh = false;
  bool has_components = false;
  int64_t pid = -1;
  int64_t pindex = 0;
  bool has_color = false;
  uint32_t color = 0xFFC0C0C0;
};

struct BuildItem {
  uint32_t object_id = 0;
  Mat transform;
};

struct Material {
  uint32_t id = 0;
  uint64_t start = 0;   // index into colors_
  uint64_t count = 0;
};

// Appends `src` to `dst`, changing each vertex by `matrix` (when not null) and then by `unit_scale`.
bool append_mesh(Mesh* dst, const Mesh& src, const Mat* matrix, double unit_scale, String* error) {
  if (src.vertex_count() > kMaxVertices - dst->vertex_count())
    return fail(error, "The 3MF file is too large.");
  if (src.face_count() > kMaxFaces - dst->face_count()) return fail(error, "The 3MF file is too large.");
  const uint64_t base = dst->vertex_count();
  for (uint64_t v = 0; v < src.vertex_count(); ++v) {
    const Vec3& p = src.vertices()[v];
    double x = p.x, y = p.y, z = p.z;
    if (matrix) {
      const Mat& m = *matrix;
      const double nx = x * m.m[0][0] + y * m.m[1][0] + z * m.m[2][0] + m.m[3][0];
      const double ny = x * m.m[0][1] + y * m.m[1][1] + z * m.m[2][1] + m.m[3][1];
      const double nz = x * m.m[0][2] + y * m.m[1][2] + z * m.m[2][2] + m.m[3][2];
      x = nx, y = ny, z = nz;
    }
    x *= unit_scale;
    y *= unit_scale;
    z *= unit_scale;
    if (!finite_in_range(x) || !finite_in_range(y) || !finite_in_range(z)) return fail(error, "The 3MF file has coordinates that are too large.");
    if (!dst->add_vertex(Vec3(static_cast<float>(x), static_cast<float>(y), static_cast<float>(z))))
      return fail(error, "Not enough memory to open the 3MF file.");
  }
  for (uint64_t f = 0; f < src.face_count(); ++f) {
    const Face& face = src.faces()[f];
    const uint32_t a = static_cast<uint32_t>(base + face.a);
    const uint32_t b = static_cast<uint32_t>(base + face.b);
    const uint32_t c = static_cast<uint32_t>(base + face.c);
    if (face.count == 4) {
      const uint32_t d = static_cast<uint32_t>(base + face.d);
      if (!dst->add_triangle(a, b, c) || !dst->add_triangle(a, c, d)) return fail(error, "Not enough memory to open the 3MF file.");
    } else if (!dst->add_triangle(a, b, c)) {
      return fail(error, "Not enough memory to open the 3MF file.");
    }
  }
  return true;
}

}  // namespace

// --- Export ----------------------------------------------------------------------------------

bool Scene::export_3mf(String* out) const {
  if (!out) return false;

  // --- [Content_Types].xml
  String content_types(allocator_);
  if (!content_types.append(
          "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">\n"
          " <Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>\n"
          " <Default Extension=\"model\" ContentType=\"application/vnd.ms-package.3dmanufacturing-3dmodel+xml\"/>\n"
          "</Types>\n"))
    return false;

  // --- _rels/.rels
  String rels(allocator_);
  if (!rels.append(
          "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">\n"
          " <Relationship Target=\"/3D/3dmodel.model\" Id=\"rel0\" Type=\"http://schemas.microsoft.com/3dmanufacturing/2013/01/3dmodel\"/>\n"
          "</Relationships>\n"))
    return false;

  // --- 3D/3dmodel.model
  String model(allocator_);
  if (!model.append("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                    "<model unit=\"millimeter\" xml:lang=\"en-US\" xmlns=\"http://schemas.microsoft.com/3dmanufacturing/core/2015/02\" "
                    "xmlns:m=\"http://schemas.microsoft.com/3dmanufacturing/material/2015/02\">\n"
                    " <resources>\n"))
    return false;
  if (!model.append("  <m:colorgroup id=\"1\">\n")) return false;
  for (uint64_t i = 0; i < objects_.count(); ++i) {
    const Object3D& o = *objects_[i];
    if (!model.append("   <m:color color=\"")) return false;
    if (!append_display_color(&model, o.color)) return false;
    if (!model.append("\"/>\n")) return false;
  }
  if (!model.append("  </m:colorgroup>\n")) return false;

  const double deg = kPi / 180.0;
  for (uint64_t i = 0; i < objects_.count(); ++i) {
    const Object3D& o = *objects_[i];
    if (!model.append("  <object id=\"")) return false;
    if (!model.append_uint(2 + i)) return false;
    if (!model.append("\" type=\"model\" name=\"")) return false;
    if (!format_detail::append_xml(&model, o.name.view(), true)) return false;
    if (!model.append("\" pid=\"1\" pindex=\"")) return false;
    if (!model.append_uint(i)) return false;
    if (!model.append("\">\n   <mesh>\n    <vertices>\n")) return false;
    for (uint64_t v = 0; v < o.mesh.vertex_count(); ++v) {
      const Vec3& p = o.mesh.vertices()[v];
      if (!model.append("     <vertex x=\"")) return false;
      if (!append_float(&model, p.x)) return false;
      if (!model.append("\" y=\"")) return false;
      if (!append_float(&model, p.y)) return false;
      if (!model.append("\" z=\"")) return false;
      if (!append_float(&model, p.z)) return false;
      if (!model.append("\"/>\n")) return false;
    }
    if (!model.append("    </vertices>\n    <triangles>\n")) return false;
    for (uint64_t f = 0; f < o.mesh.face_count(); ++f) {
      const Face& face = o.mesh.faces()[f];
      if (!model.append("     <triangle v1=\"")) return false;
      if (!model.append_uint(face.a)) return false;
      if (!model.append("\" v2=\"")) return false;
      if (!model.append_uint(face.b)) return false;
      if (!model.append("\" v3=\"")) return false;
      if (!model.append_uint(face.c)) return false;
      if (!model.append("\"/>\n")) return false;
      if (face.count == 4) {
        if (!model.append("     <triangle v1=\"")) return false;
        if (!model.append_uint(face.a)) return false;
        if (!model.append("\" v2=\"")) return false;
        if (!model.append_uint(face.c)) return false;
        if (!model.append("\" v3=\"")) return false;
        if (!model.append_uint(face.d)) return false;
        if (!model.append("\"/>\n")) return false;
      }
    }
    if (!model.append("    </triangles>\n   </mesh>\n  </object>\n")) return false;
  }
  if (!model.append(" </resources>\n <build>\n")) return false;
  for (uint64_t i = 0; i < objects_.count(); ++i) {
    const Object3D& o = *objects_[i];
    const double rx = static_cast<double>(o.rotation.x) * deg;
    const double ry = static_cast<double>(o.rotation.y) * deg;
    const double rz = static_cast<double>(o.rotation.z) * deg;
    const double cx = fmath::cos(rx), sx = fmath::sin(rx);
    const double cy = fmath::cos(ry), sy = fmath::sin(ry);
    const double cz = fmath::cos(rz), sz = fmath::sin(rz);
    // Rows of the rotation matrix R = Rz * Ry * Rx (the images of the local X, Y and Z axes).
    const double r00 = cy * cz, r01 = cy * sz, r02 = -sy;
    const double r10 = sx * sy * cz - cx * sz, r11 = sx * sy * sz + cx * cz, r12 = sx * cy;
    const double r20 = cx * sy * cz + sx * sz, r21 = cx * sy * sz - sx * cz, r22 = cx * cy;
    const float values[12] = {static_cast<float>(r00 * o.scale.x), static_cast<float>(r01 * o.scale.x), static_cast<float>(r02 * o.scale.x),
                              static_cast<float>(r10 * o.scale.y), static_cast<float>(r11 * o.scale.y), static_cast<float>(r12 * o.scale.y),
                              static_cast<float>(r20 * o.scale.z), static_cast<float>(r21 * o.scale.z), static_cast<float>(r22 * o.scale.z),
                              o.position.x, o.position.y, o.position.z};
    if (!model.append("  <item objectid=\"")) return false;
    if (!model.append_uint(2 + i)) return false;
    if (!model.append("\" transform=\"")) return false;
    for (uint32_t k = 0; k < 12; ++k) {
      if (k != 0 && !model.push_back(' ')) return false;
      if (!append_float(&model, values[k])) return false;
    }
    if (!model.append("\"/>\n")) return false;
  }
  if (!model.append(" </build>\n</model>\n")) return false;

  ByteBuffer archive(allocator_);
  media::ZipWriter zip(allocator_, &archive);
  if (!zip.add(StringView("[Content_Types].xml"), content_types.view().bytes()) ||
      !zip.add(StringView("_rels/.rels"), rels.view().bytes()) ||
      !zip.add(StringView("3D/3dmodel.model"), model.view().bytes()) || !zip.finish())
    return false;
  const ConstByteView bytes = archive.view();
  return out->assign(StringView(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
}

// --- Import ----------------------------------------------------------------------------------

bool Scene::import_3mf(StringView data, String* error) {
  media::MemoryZipSource source(data.bytes());
  media::ZipReader zip(allocator_, source);
  if (!zip.open()) return fail(error, "This is not a 3MF model.");

  // Find the model part: the package relationship of type .../3dmodel, or the usual name.
  String model_name(allocator_);
  bool found_name = false;
  if (const media::ZipEntry* rels_entry = zip.find(StringView("_rels/.rels"))) {
    ByteBuffer rels(allocator_);
    if (!zip.extract(*rels_entry, 1u << 20, &rels)) return fail(error, "The 3MF package is damaged.");
    xml::Reader r(rels.view());
    bool got_root = false;
    while (r.next() != xml::Event::Start) {
      if (r.event() == xml::Event::Eof) break;
    }
    if (r.event() == xml::Event::Start && r.is("Relationships")) {
      got_root = true;
      const uint32_t root_depth = r.depth();
      while (r.next_child(root_depth)) {
        if (!r.is("Relationship")) continue;
        StringView type_raw, target_raw;
        String type(allocator_), target(allocator_);
        if (r.attribute_local("Type", &type_raw) && xml::append_decoded(&type, type_raw) &&
            r.attribute_local("Target", &target_raw) && xml::append_decoded(&target, target_raw)) {
          if (type.view().ends_with("/3dmodel")) {
            StringView t = target.view().trimmed();
            while (!t.empty() && t.data()[0] == '/') t = t.without_prefix(1);
            if (!t.empty() && zip.find(t)) {
              if (!model_name.assign(t)) return fail(error, "Not enough memory to open the 3MF file.");
              found_name = true;
              break;
            }
          }
        }
      }
    }
    (void)got_root;
  }
  if (!found_name) {
    static constexpr const char* kFallback[] = {"3D/3dmodel.model", "3d/3dmodel.model"};
    for (const char* candidate : kFallback) {
      if (zip.find(StringView(candidate))) {
        if (!model_name.assign(StringView(candidate))) return fail(error, "Not enough memory to open the 3MF file.");
        found_name = true;
        break;
      }
    }
  }
  if (!found_name) {
    // Last resort: any .model part that is not a relationship.
    for (const media::ZipEntry& entry : zip.entries()) {
      if (entry.directory()) continue;
      const StringView name = entry.name.view();
      if (format_detail::ends_with_ci(name, ".model") && !name.starts_with("_rels/")) {
        if (!model_name.assign(name)) return fail(error, "Not enough memory to open the 3MF file.");
        found_name = true;
        break;
      }
    }
  }
  if (!found_name) return fail(error, "The 3MF package has no 3D model part.");
  const media::ZipEntry* model_entry = zip.find(model_name.view());
  if (!model_entry) return fail(error, "The 3MF package has no 3D model part.");
  ByteBuffer model_bytes(allocator_);
  if (!zip.extract(*model_entry, kMaxPartBytes, &model_bytes)) return fail(error, "The 3MF model part is damaged or too large.");
  const StringView text(reinterpret_cast<const char*>(model_bytes.view().data()), model_bytes.size());
  if (text.empty()) return fail(error, "The 3MF model part is empty.");

  xml::Reader r(text);
  while (r.next() != xml::Event::Start) {
    if (r.event() == xml::Event::Eof) return fail(error, "This is not a 3MF model.");
  }
  if (!r.is("model")) return fail(error, "This is not a 3MF model.");
  double unit_scale = 1.0;
  {
    StringView unit_raw;
    if (r.attribute_local("unit", &unit_raw)) {
      String unit(allocator_);
      if (!xml::append_decoded(&unit, unit_raw)) return fail(error, "Not enough memory to open the 3MF file.");
      const StringView u = unit.view().trimmed();
      if (u.equals("micron")) unit_scale = 0.001;
      else if (u.equals("millimeter")) unit_scale = 1.0;
      else if (u.equals("centimeter")) unit_scale = 10.0;
      else if (u.equals("inch")) unit_scale = 25.4;
      else if (u.equals("foot")) unit_scale = 304.8;
      else if (u.equals("meter")) unit_scale = 1000.0;
      else return fail(error, "The 3MF file has an unknown unit.");
    }
  }

  List<UniquePointer<ObjectDef>> defs(allocator_);
  List<BuildItem> items(allocator_);
  List<Material> materials(allocator_);
  List<uint32_t> material_colors(allocator_);

  auto find_def = [&](uint32_t id) -> ObjectDef* {
    for (uint64_t i = 0; i < defs.count(); ++i)
      if (defs[i]->id == id) return defs[i].get();
    return nullptr;
  };

  auto parse_mesh = [&](ObjectDef* def) -> bool {
    const uint32_t mesh_depth = r.depth();
    while (r.next_child(mesh_depth)) {
      if (r.is("vertices")) {
        const uint32_t depth = r.depth();
        while (r.next_child(depth)) {
          if (!r.is("vertex")) continue;
          StringView raw_x, raw_y, raw_z;
          float x = 0, y = 0, z = 0;
          if (!r.attribute_local("x", &raw_x) || !r.attribute_local("y", &raw_y) || !r.attribute_local("z", &raw_z) || !parse_float(raw_x, &x) ||
              !parse_float(raw_y, &y) || !parse_float(raw_z, &z))
            return fail(error, "The 3MF file has a damaged vertex.");
          if (def->mesh.vertex_count() >= kMaxVertices) return fail(error, "The 3MF file is too large.");
          if (!def->mesh.add_vertex(Vec3(x, y, z))) return fail(error, "Not enough memory to open the 3MF file.");
        }
      } else if (r.is("triangles")) {
        const uint32_t depth = r.depth();
        while (r.next_child(depth)) {
          if (!r.is("triangle")) continue;
          StringView raw_v1, raw_v2, raw_v3;
          int64_t v1 = -1, v2 = -1, v3 = -1;
          if (!r.attribute_local("v1", &raw_v1) || !r.attribute_local("v2", &raw_v2) || !r.attribute_local("v3", &raw_v3) ||
              !r.attribute_int("v1", &v1) || !r.attribute_int("v2", &v2) || !r.attribute_int("v3", &v3))
            return fail(error, "The 3MF file has a damaged triangle.");
          const uint64_t count = def->mesh.vertex_count();
          if (v1 < 0 || v2 < 0 || v3 < 0 || static_cast<uint64_t>(v1) >= count || static_cast<uint64_t>(v2) >= count ||
              static_cast<uint64_t>(v3) >= count)
            return fail(error, "The 3MF file refers to vertices that are not there.");
          if (def->mesh.face_count() >= kMaxFaces) return fail(error, "The 3MF file is too large.");
          if (!def->mesh.add_triangle(static_cast<uint32_t>(v1), static_cast<uint32_t>(v2), static_cast<uint32_t>(v3)))
            return fail(error, "Not enough memory to open the 3MF file.");
        }
      }
    }
    return true;
  };

  auto parse_components = [&](ObjectDef* def) -> bool {
    const uint32_t depth = r.depth();
    while (r.next_child(depth)) {
      if (!r.is("component")) continue;
      StringView raw_id;
      if (!r.attribute_local("objectid", &raw_id)) return fail(error, "The 3MF file has a damaged component.");
      int64_t id = 0;
      if (!r.attribute_int("objectid", &id) || id <= 0 || id > 2000000000) return fail(error, "The 3MF file has a damaged component.");
      Component component;
      component.object_id = static_cast<uint32_t>(id);
      StringView raw_transform;
      if (r.attribute_local("transform", &raw_transform)) {
        if (!parse_transform(raw_transform, &component.transform)) return fail(error, "The 3MF file has a damaged transform.");
      }
      if (def->components.count() >= kMaxObjects) return fail(error, "The 3MF file is too large.");
      if (!def->components.push_back(component)) return fail(error, "Not enough memory to open the 3MF file.");
      def->has_components = true;
    }
    return true;
  };

  auto parse_object = [&]() -> bool {
    StringView raw_id;
    if (!r.attribute_local("id", &raw_id)) return fail(error, "The 3MF file has an object without an id.");
    int64_t id = 0;
    if (!r.attribute_int("id", &id) || id <= 0 || id > 2000000000) return fail(error, "The 3MF file has a damaged object id.");
    if (find_def(static_cast<uint32_t>(id))) return fail(error, "The 3MF file has two objects with the same id.");
    if (defs.count() >= kMaxObjects) return fail(error, "The 3MF file has too many objects.");
    UniquePointer<ObjectDef> owned = UniquePointer<ObjectDef>::make(allocator_, allocator_);
    if (!owned) return fail(error, "Not enough memory to open the 3MF file.");
    ObjectDef* def = owned.get();
    def->id = static_cast<uint32_t>(id);
    StringView raw_name;
    if (r.attribute_local("name", &raw_name)) {
      if (!xml::append_decoded(&def->name, raw_name)) return fail(error, "Not enough memory to open the 3MF file.");
      if (def->name.size() > kMaxNameBytes) def->name.truncate(kMaxNameBytes);
    }
    StringView raw_pid;
    if (r.attribute_local("pid", &raw_pid)) {
      int64_t pid = 0;
      if (!r.attribute_int("pid", &pid) || pid <= 0 || pid > 2000000000) return fail(error, "The 3MF file has a damaged material reference.");
      def->pid = pid;
      StringView raw_pindex;
      if (r.attribute_local("pindex", &raw_pindex)) {
        int64_t pindex = 0;
        if (!r.attribute_int("pindex", &pindex) || pindex < 0 || pindex > 1000000)
          return fail(error, "The 3MF file has a damaged material reference.");
        def->pindex = pindex;
      }
    }
    const uint32_t object_depth = r.depth();
    while (r.next_child(object_depth)) {
      if (r.is("mesh")) {
        def->has_mesh = true;
        if (!parse_mesh(def)) return false;
      } else if (r.is("components")) {
        if (!parse_components(def)) return false;
      }
    }
    if (!defs.push_back(static_cast<UniquePointer<ObjectDef>&&>(owned))) return fail(error, "Not enough memory to open the 3MF file.");
    return true;
  };

  // Reads a colour group: basematerials/base/displaycolor (core) or colorgroup/color/color (materials extension).
  auto parse_material_group = [&](StringView item_name, StringView color_attr) -> bool {
    StringView raw_id;
    if (!r.attribute_local("id", &raw_id)) return fail(error, "The 3MF file has a material group without an id.");
    int64_t id = 0;
    if (!r.attribute_int("id", &id) || id <= 0 || id > 2000000000) return fail(error, "The 3MF file has a damaged material group.");
    for (uint64_t i = 0; i < materials.count(); ++i)
      if (materials[i].id == static_cast<uint32_t>(id)) return fail(error, "The 3MF file has two material groups with the same id.");
    Material material;
    material.id = static_cast<uint32_t>(id);
    material.start = material_colors.count();
    material.count = 0;
    const uint32_t depth = r.depth();
    while (r.next_child(depth)) {
      if (!r.is(item_name)) continue;
      StringView raw_color;
      uint32_t color = 0xFFC0C0C0;
      if (!r.attribute_local(color_attr, &raw_color)) return fail(error, "The 3MF file has a material without a colour.");
      String decoded(allocator_);
      if (!xml::append_decoded(&decoded, raw_color)) return fail(error, "Not enough memory to open the 3MF file.");
      if (!parse_display_color(decoded.view(), &color)) return fail(error, "The 3MF file has a damaged material colour.");
      if (!material_colors.push_back(color)) return fail(error, "Not enough memory to open the 3MF file.");
      ++material.count;
    }
    if (!materials.push_back(material)) return fail(error, "Not enough memory to open the 3MF file.");
    return true;
  };

  auto parse_build = [&]() -> bool {
    const uint32_t depth = r.depth();
    while (r.next_child(depth)) {
      if (!r.is("item")) continue;
      StringView raw_id;
      if (!r.attribute_local("objectid", &raw_id)) return fail(error, "The 3MF file has a build item without an object.");
      int64_t id = 0;
      if (!r.attribute_int("objectid", &id) || id <= 0 || id > 2000000000) return fail(error, "The 3MF file has a damaged build item.");
      BuildItem item;
      item.object_id = static_cast<uint32_t>(id);
      StringView raw_transform;
      if (r.attribute_local("transform", &raw_transform)) {
        if (!parse_transform(raw_transform, &item.transform)) return fail(error, "The 3MF file has a damaged transform.");
      }
      if (items.count() >= kMaxObjects) return fail(error, "The 3MF file has too many objects.");
      if (!items.push_back(item)) return fail(error, "Not enough memory to open the 3MF file.");
    }
    return true;
  };

  const uint32_t model_depth = r.depth();
  while (r.next_child(model_depth)) {
    if (r.is("resources")) {
      const uint32_t depth = r.depth();
      while (r.next_child(depth)) {
        if (r.is("object")) {
          if (!parse_object()) return false;
        } else if (r.is("basematerials")) {
          if (!parse_material_group(StringView("base"), StringView("displaycolor"))) return false;
        } else if (r.is("colorgroup")) {
          if (!parse_material_group(StringView("color"), StringView("color"))) return false;
        }
      }
    } else if (r.is("build")) {
      if (!parse_build()) return false;
    }
  }
  if (r.event() != xml::Event::End || r.too_deep()) return fail(error, "The 3MF file is damaged.");

  // Resolve each object's material colour now that every resource has been read.
  for (uint64_t i = 0; i < defs.count(); ++i) {
    ObjectDef& def = *defs[i];
    if (def.pid < 0) continue;
    const Material* material = nullptr;
    for (uint64_t m = 0; m < materials.count(); ++m)
      if (materials[m].id == static_cast<uint32_t>(def.pid)) material = &materials[m];
    if (!material || def.pindex < 0 || static_cast<uint64_t>(def.pindex) >= material->count)
      return fail(error, "The 3MF file refers to a material that is not there.");
    def.color = material_colors[material->start + static_cast<uint64_t>(def.pindex)];
    def.has_color = true;
  }

  List<UniquePointer<Object3D>> fresh(allocator_);
  for (uint64_t item_index = 0; item_index < items.count(); ++item_index) {
    const BuildItem& item = items[item_index];
    ObjectDef* root = find_def(item.object_id);
    if (!root) return fail(error, "The 3MF file refers to an object that is not there.");

    // Collect the object's geometry (its own mesh and its components, recursively) in the object's coordinates.
    Mesh collected(allocator_);
    List<uint32_t> visiting(allocator_);
    struct Collector {
      Scene* scene;
      List<UniquePointer<ObjectDef>>* defs;
      List<uint32_t>* visiting;
      String* error;
      auto find(uint32_t id) -> ObjectDef* {
        for (uint64_t i = 0; i < defs->count(); ++i)
          if ((*defs)[i]->id == id) return (*defs)[i].get();
        return nullptr;
      }
      bool run(ObjectDef* def, const Mat* transform, Mesh* out, uint32_t depth) {
        if (depth > kMaxComponentDepth) return fail(error, "The 3MF file has components nested too deeply.");
        for (uint64_t i = 0; i < visiting->count(); ++i)
          if ((*visiting)[i] == def->id) return fail(error, "The 3MF file has a component that contains itself.");
        if (!visiting->push_back(def->id)) return fail(error, "Not enough memory to open the 3MF file.");
        if (def->has_mesh && !append_mesh(out, def->mesh, transform, 1.0, error)) return false;
        for (uint64_t c = 0; c < def->components.count(); ++c) {
          const Component& component = def->components[c];
          ObjectDef* child = find(component.object_id);
          if (!child) return fail(error, "The 3MF file refers to an object that is not there.");
          Mat combined = transform ? multiply(component.transform, *transform) : component.transform;
          if (!run(child, &combined, out, depth + 1)) return false;
        }
        if (visiting->count() > 0) (void)visiting->remove_at(visiting->count() - 1);
        return true;
      }
    };
    Collector collector{this, &defs, &visiting, error};
    if (!collector.run(root, nullptr, &collected, 0)) return false;
    if (collected.vertex_count() == 0 || collected.face_count() == 0) return fail(error, "The 3MF file has an empty object.");

    UniquePointer<Object3D> owned = UniquePointer<Object3D>::make(allocator_, allocator_);
    if (!owned) return fail(error, "Not enough memory to open the 3MF file.");
    Object3D& o = *owned;
    if (!o.name.assign(root->name.view())) return fail(error, "Not enough memory to open the 3MF file.");
    o.color = root->has_color ? root->color : Scene::palette_color(item_index);

    Vec3 position, rotation, scale;
    if (decompose(item.transform, unit_scale, &position, &rotation, &scale)) {
      o.position = position;
      o.rotation = rotation;
      o.scale = scale;
      if (!append_mesh(&o.mesh, collected, nullptr, unit_scale, error)) return false;
    } else {
      if (!append_mesh(&o.mesh, collected, &item.transform, unit_scale, error)) return false;
    }
    if (!make_unique_name(&fresh, &o.name)) return fail(error, "Not enough memory to open the 3MF file.");
    if (!fresh.push_back(static_cast<UniquePointer<Object3D>&&>(owned))) return fail(error, "Not enough memory to open the 3MF file.");
  }
  if (fresh.empty()) return fail(error, "The 3MF file has no mesh in it.");
  if (!install(&fresh, 0, false)) return fail(error, "Not enough memory to open the 3MF file.");
  return true;
}

}  // namespace model3d
