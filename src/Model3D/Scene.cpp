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

#include "Model3D/Scene.hpp"
#include "Math/FloatMath.hpp"
#include "Presentation/Xml.hpp"

namespace model3d {

namespace xml = presentation::xml;

namespace {
constexpr double kPi = 3.14159265358979323846;
constexpr float kMaxCoordinate = 99999.0f;

bool fail(String* error, StringView message) {
  if (error) {
    if (!error->assign(message)) return false;
  }
  return false;
}

bool is_space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }
char lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }

bool ends_with_ci(StringView path, StringView suffix) {
  if (path.size() < suffix.size()) return false;
  const uint64_t start = path.size() - suffix.size();
  for (uint64_t i = 0; i < suffix.size(); ++i)
    if (lower(path[start + i]) != lower(suffix[i])) return false;
  return true;
}

// The next space-separated token of `rest`, which is moved past it.
bool next_token(StringView* rest, StringView* token) {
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

bool parse_uint_attr(const xml::Reader& r, StringView name, int64_t low, int64_t high, int64_t* out) {
  int64_t value = 0;
  if (!r.attribute_int(name, &value) || value < low || value > high) return false;
  *out = value;
  return true;
}

bool attr_float(const xml::Reader& r, StringView name, float* out) {
  StringView raw;
  return r.attribute_local(name, &raw) && parse_float(raw, out);
}

bool attr_text(const xml::Reader& r, StringView name, String* out, uint64_t max_bytes) {
  StringView raw;
  if (!r.attribute_local(name, &raw) || raw.empty()) return false;
  String fresh(out->allocator());
  if (!xml::append_decoded(&fresh, raw) || fresh.empty() || fresh.size() > max_bytes) return false;
  *out = static_cast<String&&>(fresh);
  return true;
}

bool attr_bool(const xml::Reader& r, StringView name, bool fallback, bool* out) {
  StringView raw;
  if (!r.attribute_local(name, &raw)) {
    *out = fallback;
    return true;
  }
  if (raw.equals("1") || raw.equals("true")) {
    *out = true;
    return true;
  }
  if (raw.equals("0") || raw.equals("false")) {
    *out = false;
    return true;
  }
  return false;
}

bool parse_index_token(StringView token, int64_t* out) {
  uint64_t i = 0;
  bool negative = false;
  if (i < token.size() && (token.data()[i] == '-' || token.data()[i] == '+')) {
    negative = token.data()[i] == '-';
    ++i;
  }
  const uint64_t start = i;
  int64_t value = 0;
  while (i < token.size() && token.data()[i] >= '0' && token.data()[i] <= '9') {
    if (value > 100000000) return false;
    value = value * 10 + (token.data()[i] - '0');
    ++i;
  }
  if (i == start) return false;
  if (i < token.size() && token.data()[i] != '/') return false;   // (anything after '/' is a texture or normal index: not needed)
  *out = negative ? -value : value;
  return true;
}

uint64_t total_undo_bytes(const List<String>& list) {
  uint64_t total = 0;
  for (uint64_t i = 0; i < list.count(); ++i) total += list[i].size();
  return total;
}

}  // namespace

// --- Number and colour text ---------------------------------------------------------------

bool append_float(String* out, float value) {
  if (!out) return false;
  if (!(value == value) || value > 99999.0f || value < -99999.0f) value = 0;
  const bool negative = value < 0;
  double magnitude = negative ? -static_cast<double>(value) : static_cast<double>(value);
  uint64_t scaled = static_cast<uint64_t>(magnitude * 10000.0 + 0.5);
  if (negative && scaled != 0)
    if (!out->push_back('-')) return false;
  if (!out->append_uint(scaled / 10000)) return false;
  if (!out->push_back('.')) return false;
  const uint64_t frac = scaled % 10000;
  char digits[4] = {static_cast<char>('0' + (frac / 1000) % 10), static_cast<char>('0' + (frac / 100) % 10), static_cast<char>('0' + (frac / 10) % 10),
                    static_cast<char>('0' + frac % 10)};
  return out->append(StringView(digits, 4));
}

bool parse_float(StringView text, float* out) {
  if (!out) return false;
  uint64_t begin = 0, end = text.size();
  while (begin < end && is_space(text.data()[begin])) ++begin;
  while (end > begin && is_space(text.data()[end - 1])) --end;
  if (begin == end) return false;
  uint64_t i = begin;
  bool negative = false;
  if (text.data()[i] == '-' || text.data()[i] == '+') {
    negative = text.data()[i] == '-';
    ++i;
  }
  double mantissa = 0;
  int fraction_digits = 0;
  int total_digits = 0;
  bool after_dot = false;
  bool any = false;
  while (i < end) {
    const char c = text.data()[i];
    if (c >= '0' && c <= '9') {
      any = true;
      if (++total_digits > 18) return false;
      mantissa = mantissa * 10.0 + static_cast<double>(c - '0');
      if (after_dot) ++fraction_digits;
      ++i;
    } else if (c == '.' && !after_dot) {
      after_dot = true;
      ++i;
    } else {
      break;
    }
  }
  if (!any) return false;
  int exponent = 0;
  if (i < end && (text.data()[i] == 'e' || text.data()[i] == 'E')) {
    ++i;
    bool exp_negative = false;
    if (i < end && (text.data()[i] == '-' || text.data()[i] == '+')) {
      exp_negative = text.data()[i] == '-';
      ++i;
    }
    int digits = 0;
    while (i < end && text.data()[i] >= '0' && text.data()[i] <= '9') {
      if (++digits > 3) return false;
      exponent = exponent * 10 + (text.data()[i] - '0');
      ++i;
    }
    if (digits == 0) return false;
    if (exp_negative) exponent = -exponent;
  }
  if (i != end) return false;
  int shift = exponent - fraction_digits;
  if (shift > 30 || shift < -30) {
    if (mantissa == 0) shift = 0;
    else return false;
  }
  double value = mantissa;
  while (shift > 0) {
    value *= 10.0;
    --shift;
  }
  while (shift < 0) {
    value /= 10.0;
    ++shift;
  }
  if (negative) value = -value;
  if (!(value == value) || value > static_cast<double>(kMaxCoordinate) || value < -static_cast<double>(kMaxCoordinate)) return false;
  *out = static_cast<float>(value);
  return *out == *out;
}

bool append_color(String* out, uint32_t color) {
  static constexpr char kHex[] = "0123456789ABCDEF";
  if (!out) return false;
  char text[8];
  for (int i = 0; i < 8; ++i) text[i] = kHex[(color >> (28 - 4 * i)) & 0xF];
  return out->append(StringView(text, 8));
}

bool parse_color(StringView text, uint32_t* out) {
  if (!out) return false;
  uint64_t i = 0;
  if (i < text.size() && text.data()[i] == '#') ++i;
  const uint64_t digits = text.size() - i;
  if (digits != 6 && digits != 8) return false;
  uint32_t value = 0;
  for (; i < text.size(); ++i) {
    const char c = text.data()[i];
    uint32_t digit = 0;
    if (c >= '0' && c <= '9') digit = static_cast<uint32_t>(c - '0');
    else if (c >= 'a' && c <= 'f') digit = static_cast<uint32_t>(c - 'a' + 10);
    else if (c >= 'A' && c <= 'F') digit = static_cast<uint32_t>(c - 'A' + 10);
    else return false;
    value = (value << 4) | digit;
  }
  if (digits == 6) value |= 0xFF000000u;
  *out = value;
  return true;
}

// --- Object transforms --------------------------------------------------------------------

Vec3 Object3D::to_world(const Vec3& p) const {
  double x = static_cast<double>(p.x) * static_cast<double>(scale.x);
  double y = static_cast<double>(p.y) * static_cast<double>(scale.y);
  double z = static_cast<double>(p.z) * static_cast<double>(scale.z);
  const double rx = static_cast<double>(rotation.x) * kPi / 180.0;
  const double ry = static_cast<double>(rotation.y) * kPi / 180.0;
  const double rz = static_cast<double>(rotation.z) * kPi / 180.0;
  const double cx = fmath::cos(rx), sx = fmath::sin(rx);
  const double cy = fmath::cos(ry), sy = fmath::sin(ry);
  const double cz = fmath::cos(rz), sz = fmath::sin(rz);
  const double y1 = y * cx - z * sx, z1 = y * sx + z * cx;   // around X
  const double x2 = x * cy + z1 * sy, z2 = -x * sy + z1 * cy;   // around Y
  const double x3 = x2 * cz - y1 * sz, y3 = x2 * sz + y1 * cz;   // around Z
  return {static_cast<float>(x3) + position.x, static_cast<float>(y3) + position.y, static_cast<float>(z2) + position.z};
}

// --- Scene --------------------------------------------------------------------------------

Scene::Scene(allocators::IAllocator& allocator) : allocator_(allocator), objects_(allocator), undo_(allocator), redo_(allocator) {}

uint32_t Scene::primitive_color(Primitive kind) {
  switch (kind) {
    case Primitive::Plane: return 0xFFB0B0B0;
    case Primitive::Cube: return 0xFFD08050;
    case Primitive::Sphere: return 0xFF5090D0;
    case Primitive::Cylinder: return 0xFF60B060;
    case Primitive::Cone: return 0xFFD0B040;
    case Primitive::Torus: return 0xFFA070C0;
  }
  return 0xFFC0C0C0;
}

bool Scene::is_model_name(StringView path) { return ends_with_ci(path, ".tc3d") || ends_with_ci(path, ".obj"); }

void Scene::select(int32_t index) {
  if (index < 0 || static_cast<uint64_t>(index) >= objects_.count()) selected_ = -1;
  else selected_ = index;
}

bool Scene::name_taken(StringView name, int32_t except) const {
  for (uint64_t i = 0; i < objects_.count(); ++i) {
    if (except >= 0 && static_cast<uint64_t>(except) == i) continue;
    if (objects_[i]->name.equals(name)) return true;
  }
  return false;
}

bool Scene::unique_name(StringView base, String* out) const {
  if (!name_taken(base, -1)) return out->assign(base);
  String candidate(allocator_);
  for (uint32_t n = 1; n < 10000; ++n) {
    candidate.clear();
    if (!candidate.append(base) || !candidate.push_back('.')) return false;
    const uint64_t hundreds = (n / 100) % 10, tens = (n / 10) % 10, ones = n % 10;
    const char digits[3] = {static_cast<char>('0' + hundreds), static_cast<char>('0' + tens), static_cast<char>('0' + ones)};
    if (!candidate.append(StringView(digits, 3))) return false;
    if (!name_taken(candidate.view(), -1)) return out->assign(candidate.view());
  }
  return false;
}

bool Scene::record_undo() {
  String snapshot(allocator_);
  if (!to_text(&snapshot)) return false;
  if (snapshot.size() > kMaxUndoBytes) {   // (too big to keep: the edit goes on without undo for this step)
    undo_.clear();
    redo_.clear();
    return true;
  }
  while (undo_.count() >= kMaxUndo || (!undo_.empty() && total_undo_bytes(undo_) + snapshot.size() > kMaxUndoBytes)) {
    if (!undo_.remove_at(0)) break;
  }
  redo_.clear();
  return undo_.push_back(static_cast<String&&>(snapshot));
}

bool Scene::checkpoint() { return record_undo(); }

void Scene::clear() {
  objects_.clear();
  selected_ = -1;
  undo_.clear();
  redo_.clear();
}

bool Scene::add_primitive(Primitive kind) {
  if (objects_.count() >= kMaxObjects) return false;
  UniquePointer<Object3D> owned = UniquePointer<Object3D>::make(allocator_, allocator_);
  if (!owned) return false;
  if (!unique_name(primitive_name(kind), &owned->name)) return false;
  if (!build_primitive(kind, &owned->mesh)) return false;
  owned->color = primitive_color(kind);
  if (!record_undo()) return false;
  if (!objects_.push_back(static_cast<UniquePointer<Object3D>&&>(owned))) return false;
  selected_ = static_cast<int32_t>(objects_.count()) - 1;
  return true;
}

bool Scene::delete_selected() {
  if (selected_ < 0 || static_cast<uint64_t>(selected_) >= objects_.count()) return false;
  if (!record_undo()) return false;
  if (!objects_.remove_at(static_cast<uint64_t>(selected_))) return false;
  if (objects_.empty()) selected_ = -1;
  else if (static_cast<uint64_t>(selected_) >= objects_.count()) selected_ = static_cast<int32_t>(objects_.count()) - 1;
  return true;
}

bool Scene::duplicate_selected() {
  Object3D* source = selected_object();
  if (!source) return false;
  if (objects_.count() >= kMaxObjects) return false;
  UniquePointer<Object3D> owned = UniquePointer<Object3D>::make(allocator_, allocator_);
  if (!owned) return false;
  if (!unique_name(source->name.view(), &owned->name)) return false;
  if (!owned->mesh.copy_from(source->mesh)) return false;
  owned->position = source->position;
  owned->rotation = source->rotation;
  owned->scale = source->scale;
  owned->color = source->color;
  owned->visible = source->visible;
  if (!record_undo()) return false;
  const uint64_t at = static_cast<uint64_t>(selected_) + 1;
  if (!objects_.insert(at, static_cast<UniquePointer<Object3D>&&>(owned))) return false;
  selected_ = static_cast<int32_t>(at);
  return true;
}

bool Scene::reset_transform() {
  Object3D* object = selected_object();
  if (!object) return false;
  if (object->position.x == 0 && object->position.y == 0 && object->position.z == 0 && object->rotation.x == 0 && object->rotation.y == 0 &&
      object->rotation.z == 0 && object->scale.x == 1 && object->scale.y == 1 && object->scale.z == 1)
    return false;
  if (!record_undo()) return false;
  object->position = {0, 0, 0};
  object->rotation = {0, 0, 0};
  object->scale = {1, 1, 1};
  return true;
}

bool Scene::install(List<UniquePointer<Object3D>>* objects, int32_t selected, bool keep_history) {
  if (!objects_.swap(*objects)) return false;
  selected_ = selected >= 0 && static_cast<uint64_t>(selected) < objects_.count() ? selected : -1;
  if (!keep_history) {
    undo_.clear();
    redo_.clear();
  }
  return true;
}

bool Scene::undo() {
  if (undo_.empty()) return false;
  String current(allocator_);
  if (!to_text(&current)) return false;
  while (redo_.count() >= kMaxUndo) {
    if (!redo_.remove_at(0)) break;
  }
  if (!redo_.push_back(static_cast<String&&>(current))) return false;
  String previous(allocator_);
  previous = static_cast<String&&>(undo_[undo_.count() - 1]);
  if (!undo_.remove_at(undo_.count() - 1)) return false;
  List<UniquePointer<Object3D>> fresh(allocator_);
  int32_t selected = -1;
  String error(allocator_);
  if (!parse_document(previous.view(), &fresh, &selected, &error)) {
    (void)undo_.push_back(static_cast<String&&>(previous));
    return false;
  }
  return install(&fresh, selected, true);
}

bool Scene::redo() {
  if (redo_.empty()) return false;
  String current(allocator_);
  if (!to_text(&current)) return false;
  while (undo_.count() >= kMaxUndo) {
    if (!undo_.remove_at(0)) break;
  }
  if (!undo_.push_back(static_cast<String&&>(current))) return false;
  String next(allocator_);
  next = static_cast<String&&>(redo_[redo_.count() - 1]);
  if (!redo_.remove_at(redo_.count() - 1)) return false;
  List<UniquePointer<Object3D>> fresh(allocator_);
  int32_t selected = -1;
  String error(allocator_);
  if (!parse_document(next.view(), &fresh, &selected, &error)) {
    (void)redo_.push_back(static_cast<String&&>(next));
    return false;
  }
  return install(&fresh, selected, true);
}

// --- The .tc3d project format -------------------------------------------------------------

bool Scene::to_text(String* out) const {
  if (!out) return false;
  String text(allocator_);
  if (!text.append("<tc3d version=\"1\" selected=\"")) return false;
  if (!text.append_int(selected_)) return false;
  if (!text.append("\">\n")) return false;
  for (uint64_t i = 0; i < objects_.count(); ++i) {
    const Object3D& o = *objects_[i];
    if (!text.append("  <object name=\"")) return false;
    if (!xml::append_escaped(&text, o.name.view(), true)) return false;
    if (!text.push_back('"')) return false;
    struct FloatAttr {
      const char* name;
      float value;
    };
    const FloatAttr attrs[] = {{"px", o.position.x}, {"py", o.position.y}, {"pz", o.position.z}, {"rx", o.rotation.x},
                               {"ry", o.rotation.y}, {"rz", o.rotation.z}, {"sx", o.scale.x},    {"sy", o.scale.y},
                               {"sz", o.scale.z}};
    for (const FloatAttr& a : attrs) {
      if (!text.push_back(' ') || !text.append(a.name) || !text.append("=\"")) return false;
      if (!append_float(&text, a.value)) return false;
      if (!text.push_back('"')) return false;
    }
    if (!text.append(" color=\"")) return false;
    if (!append_color(&text, o.color)) return false;
    if (!text.append("\" visible=\"")) return false;
    if (!text.push_back(o.visible ? '1' : '0')) return false;
    if (!text.append("\">\n")) return false;
    for (uint64_t v = 0; v < o.mesh.vertex_count(); ++v) {
      const Vec3& p = o.mesh.vertices()[v];
      if (!text.append("    <v x=\"")) return false;
      if (!append_float(&text, p.x)) return false;
      if (!text.append("\" y=\"")) return false;
      if (!append_float(&text, p.y)) return false;
      if (!text.append("\" z=\"")) return false;
      if (!append_float(&text, p.z)) return false;
      if (!text.append("\"/>\n")) return false;
    }
    for (uint64_t f = 0; f < o.mesh.face_count(); ++f) {
      const Face& face = o.mesh.faces()[f];
      if (!text.append("    <f a=\"")) return false;
      if (!text.append_uint(face.a)) return false;
      if (!text.append("\" b=\"")) return false;
      if (!text.append_uint(face.b)) return false;
      if (!text.append("\" c=\"")) return false;
      if (!text.append_uint(face.c)) return false;
      if (face.count == 4) {
        if (!text.append("\" d=\"")) return false;
        if (!text.append_uint(face.d)) return false;
      }
      if (!text.append("\"/>\n")) return false;
    }
    if (!text.append("  </object>\n")) return false;
  }
  if (!text.append("</tc3d>\n")) return false;
  return out->assign(text.view());
}

bool Scene::parse_document(StringView source, List<UniquePointer<Object3D>>* objects, int32_t* selected_out, String* error) {
  xml::Reader r(source);
  while (r.next() != xml::Event::Start) {
    if (r.event() == xml::Event::Eof) return fail(error, "This is not a 3D model project.");
  }
  if (!r.is("tc3d")) return fail(error, "This is not a 3D model project.");
  int64_t version = 0, selected = -1;
  if (!parse_uint_attr(r, "version", 1, 1, &version)) return fail(error, "The model file is damaged or from a newer version.");
  StringView raw_selected;
  if (r.attribute_local("selected", &raw_selected)) {
    int64_t value = 0;
    if (!parse_uint_attr(r, "selected", -1, static_cast<int64_t>(kMaxObjects), &value)) return fail(error, "The model file is damaged.");
    selected = value;
  }
  List<UniquePointer<Object3D>> fresh(allocator_);
  const uint32_t root = r.depth();
  while (r.next_child(root)) {
    if (!r.is("object")) continue;
    if (fresh.count() >= kMaxObjects) return fail(error, "The model has too many objects.");
    UniquePointer<Object3D> owned = UniquePointer<Object3D>::make(allocator_, allocator_);
    if (!owned) return fail(error, "Not enough memory to open the model.");
    Object3D& o = *owned;
    if (!attr_text(r, "name", &o.name, kMaxNameBytes)) return fail(error, "The model file is damaged.");
    if (!attr_float(r, "px", &o.position.x) || !attr_float(r, "py", &o.position.y) || !attr_float(r, "pz", &o.position.z) ||
        !attr_float(r, "rx", &o.rotation.x) || !attr_float(r, "ry", &o.rotation.y) || !attr_float(r, "rz", &o.rotation.z) ||
        !attr_float(r, "sx", &o.scale.x) || !attr_float(r, "sy", &o.scale.y) || !attr_float(r, "sz", &o.scale.z))
      return fail(error, "The model file is damaged.");
    StringView raw_color;
    if (r.attribute_local("color", &raw_color)) {
      if (!parse_color(raw_color, &o.color)) return fail(error, "The model file is damaged.");
    }
    if (!attr_bool(r, "visible", true, &o.visible)) return fail(error, "The model file is damaged.");
    const uint32_t object_depth = r.depth();
    while (r.next_child(object_depth)) {
      if (r.is("v")) {
        Vec3 p;
        if (!attr_float(r, "x", &p.x) || !attr_float(r, "y", &p.y) || !attr_float(r, "z", &p.z)) return fail(error, "The model file is damaged.");
        if (!o.mesh.add_vertex(p)) return fail(error, o.mesh.vertex_count() >= kMaxVertices ? "The model is too large." : "Not enough memory to open the model.");
      } else if (r.is("f")) {
        int64_t a = 0, b = 0, c = 0, d = -1;
        if (!parse_uint_attr(r, "a", 0, static_cast<int64_t>(kMaxVertices), &a) || !parse_uint_attr(r, "b", 0, static_cast<int64_t>(kMaxVertices), &b) ||
            !parse_uint_attr(r, "c", 0, static_cast<int64_t>(kMaxVertices), &c))
          return fail(error, "The model file is damaged.");
        StringView raw_d;
        const bool quad = r.attribute_local("d", &raw_d);
        if (quad && !parse_uint_attr(r, "d", 0, static_cast<int64_t>(kMaxVertices), &d)) return fail(error, "The model file is damaged.");
        const uint64_t vertices = o.mesh.vertex_count();
        if (static_cast<uint64_t>(a) >= vertices || static_cast<uint64_t>(b) >= vertices || static_cast<uint64_t>(c) >= vertices ||
            (quad && static_cast<uint64_t>(d) >= vertices))
          return fail(error, "The model file refers to vertices that are not there.");
        const bool ok = quad ? o.mesh.add_quad(static_cast<uint32_t>(a), static_cast<uint32_t>(b), static_cast<uint32_t>(c), static_cast<uint32_t>(d))
                             : o.mesh.add_triangle(static_cast<uint32_t>(a), static_cast<uint32_t>(b), static_cast<uint32_t>(c));
        if (!ok) return fail(error, o.mesh.face_count() >= kMaxFaces ? "The model is too large." : "Not enough memory to open the model.");
      }
    }
    if (o.mesh.vertex_count() == 0 || o.mesh.face_count() == 0) return fail(error, "The model file has an empty object.");
    if (!fresh.push_back(static_cast<UniquePointer<Object3D>&&>(owned))) return fail(error, "Not enough memory to open the model.");
  }
  if (r.event() != xml::Event::End || r.too_deep()) return fail(error, "The model file is damaged.");
  if (selected >= static_cast<int64_t>(fresh.count())) return fail(error, "The model file is damaged.");
  if (!objects->swap(fresh)) return fail(error, "Not enough memory to open the model.");
  *selected_out = static_cast<int32_t>(selected);
  return true;
}

bool Scene::from_text(StringView text, String* error) {
  List<UniquePointer<Object3D>> fresh(allocator_);
  int32_t selected = -1;
  if (!parse_document(text, &fresh, &selected, error)) return false;
  if (!install(&fresh, selected, false)) return fail(error, "Not enough memory to open the model.");
  return true;
}

// --- The .obj mesh format -----------------------------------------------------------------

bool Scene::export_obj(String* out) const {
  if (!out) return false;
  String text(allocator_);
  uint64_t base = 1;
  for (uint64_t i = 0; i < objects_.count(); ++i) {
    const Object3D& o = *objects_[i];
    if (i != 0 && !text.push_back('\n')) return false;
    if (!text.append("o ")) return false;
    for (uint64_t c = 0; c < o.name.size(); ++c) {
      const char ch = o.name[c];
      if (!text.push_back(ch == '\n' || ch == '\r' ? ' ' : ch)) return false;
    }
    if (!text.push_back('\n')) return false;
    for (uint64_t v = 0; v < o.mesh.vertex_count(); ++v) {
      const Vec3 p = o.to_world(o.mesh.vertices()[v]);
      if (!text.append("v ")) return false;
      if (!append_float(&text, p.x) || !text.push_back(' ') || !append_float(&text, p.y) || !text.push_back(' ') || !append_float(&text, p.z)) return false;
      if (!text.push_back('\n')) return false;
    }
    for (uint64_t f = 0; f < o.mesh.face_count(); ++f) {
      const Face& face = o.mesh.faces()[f];
      if (!text.append("f")) return false;
      for (uint8_t k = 0; k < face.count; ++k) {
        if (!text.push_back(' ') || !text.append_uint(base + face.index(k))) return false;
      }
      if (!text.push_back('\n')) return false;
    }
    base += o.mesh.vertex_count();
  }
  return out->assign(text.view());
}

bool Scene::import_obj(StringView text, String* error) {
  List<Vec3> all_vertices(allocator_);
  List<UniquePointer<RawObject>> temps(allocator_);
  RawObject* current = nullptr;
  uint64_t total_faces = 0;
  auto start_object = [&](StringView name) -> bool {
    UniquePointer<RawObject> owned = UniquePointer<RawObject>::make(allocator_, allocator_);
    if (!owned) return false;
    if (!owned->name.assign(name.empty() ? StringView("Object") : name)) return false;
    if (owned->name.size() > kMaxNameBytes) (void)owned->name.assign(name.substr(0, kMaxNameBytes));
    if (temps.count() >= kMaxObjects) return false;
    RawObject* raw = owned.get();
    if (!temps.push_back(static_cast<UniquePointer<RawObject>&&>(owned))) return false;
    current = raw;
    return true;
  };
  StringView rest = text;
  while (!rest.empty()) {
    uint64_t line_end = 0;
    while (line_end < rest.size() && rest.data()[line_end] != '\n') ++line_end;
    StringView line(rest.data(), line_end);
    rest = line_end < rest.size() ? StringView(rest.data() + line_end + 1, rest.size() - line_end - 1) : StringView();
    while (!line.empty() && is_space(line.data()[line.size() - 1])) line = line.substr(0, line.size() - 1);
    uint64_t start = 0;
    while (start < line.size() && (line.data()[start] == ' ' || line.data()[start] == '\t')) ++start;
    line = line.substr(start);
    if (line.empty() || line.data()[0] == '#') continue;
    StringView tokens = line, keyword;
    if (!next_token(&tokens, &keyword)) continue;
    if (keyword.equals("v")) {
      StringView tx, ty, tz;
      Vec3 p;
      if (!next_token(&tokens, &tx) || !next_token(&tokens, &ty) || !next_token(&tokens, &tz) || !parse_float(tx, &p.x) || !parse_float(ty, &p.y) ||
          !parse_float(tz, &p.z))
        return fail(error, "The OBJ file has a damaged vertex.");
      if (all_vertices.count() >= kMaxVertices) return fail(error, "The OBJ file is too large.");
      if (!all_vertices.push_back(p)) return fail(error, "Not enough memory to open the OBJ file.");
    } else if (keyword.equals("o")) {
      StringView name = tokens;
      while (!name.empty() && (name.data()[0] == ' ' || name.data()[0] == '\t')) name = name.substr(1);
      if (!current || !current->faces.empty()) {
        if (!start_object(name)) return fail(error, "Not enough memory to open the OBJ file.");
      } else {
        if (!current->name.assign(name.empty() ? StringView("Object") : name)) return fail(error, "Not enough memory to open the OBJ file.");
        if (current->name.size() > kMaxNameBytes) (void)current->name.assign(name.substr(0, kMaxNameBytes));
      }
    } else if (keyword.equals("f")) {
      if (!current && !start_object(StringView("Object"))) return fail(error, "Not enough memory to open the OBJ file.");
      List<uint32_t> indices(allocator_);
      StringView token;
      while (next_token(&tokens, &token)) {
        int64_t index = 0;
        if (!parse_index_token(token, &index) || index == 0) return fail(error, "The OBJ file has a damaged face.");
        if (index < 0) index = static_cast<int64_t>(all_vertices.count()) + index;
        else index -= 1;
        if (index < 0 || static_cast<uint64_t>(index) >= all_vertices.count()) return fail(error, "The OBJ file refers to vertices that are not there.");
        if (indices.count() >= 64) return fail(error, "The OBJ file has a face with too many corners.");
        if (!indices.push_back(static_cast<uint32_t>(index))) return fail(error, "Not enough memory to open the OBJ file.");
      }
      if (indices.count() < 3) return fail(error, "The OBJ file has a damaged face.");
      const uint64_t triangles = indices.count() == 4 ? 1 : indices.count() - 2;
      if (total_faces + triangles > kMaxFaces || current->faces.count() + triangles > kMaxFaces) return fail(error, "The OBJ file is too large.");
      auto add_face = [&](uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint8_t count) -> bool {
        RawFace face;
        face.index[0] = a, face.index[1] = b, face.index[2] = c, face.index[3] = d, face.count = count;
        return current->faces.push_back(face);
      };
      bool ok = true;
      if (indices.count() == 4) {
        ok = add_face(indices[0], indices[1], indices[2], indices[3], 4);
        ++total_faces;
      } else {
        for (uint64_t i = 1; i + 1 < indices.count() && ok; ++i, ++total_faces)
          ok = add_face(indices[0], indices[i], indices[i + 1], 0, 3);
      }
      if (!ok) return fail(error, "Not enough memory to open the OBJ file.");
    }
  }
  if (all_vertices.empty() || temps.empty()) return fail(error, "The OBJ file has no mesh in it.");
  List<UniquePointer<Object3D>> fresh(allocator_);
  List<int32_t> remap(allocator_);
  for (uint64_t t = 0; t < temps.count(); ++t) {
    RawObject& raw = *temps[t];
    if (raw.faces.empty()) continue;
    UniquePointer<Object3D> owned = UniquePointer<Object3D>::make(allocator_, allocator_);
    if (!owned) return fail(error, "Not enough memory to open the OBJ file.");
    Object3D& o = *owned;
    if (!o.name.assign(raw.name.view())) return fail(error, "Not enough memory to open the OBJ file.");
    o.color = primitive_color(static_cast<Primitive>(t % kPrimitiveCount));
    if (!remap.resize(all_vertices.count())) return fail(error, "Not enough memory to open the OBJ file.");
    for (uint64_t i = 0; i < remap.count(); ++i) remap[i] = -1;
    for (uint64_t f = 0; f < raw.faces.count(); ++f) {
      const RawFace& face = raw.faces[f];
      uint32_t local[4] = {0, 0, 0, 0};
      for (uint8_t k = 0; k < face.count; ++k) {
        const uint32_t global = face.index[k];
        if (remap[global] < 0) {
          if (!o.mesh.add_vertex(all_vertices[global])) {
            return fail(error, o.mesh.vertex_count() >= kMaxVertices ? "The OBJ file is too large." : "Not enough memory to open the OBJ file.");
          }
          remap[global] = static_cast<int32_t>(o.mesh.vertex_count()) - 1;
        }
        local[k] = static_cast<uint32_t>(remap[global]);
      }
      const bool ok = face.count == 4 ? o.mesh.add_quad(local[0], local[1], local[2], local[3]) : o.mesh.add_triangle(local[0], local[1], local[2]);
      if (!ok) return fail(error, o.mesh.face_count() >= kMaxFaces ? "The OBJ file is too large." : "Not enough memory to open the OBJ file.");
    }
    if (fresh.count() >= kMaxObjects) return fail(error, "The OBJ file has too many objects.");
    if (!fresh.push_back(static_cast<UniquePointer<Object3D>&&>(owned))) return fail(error, "Not enough memory to open the OBJ file.");
  }
  if (fresh.empty()) return fail(error, "The OBJ file has no mesh in it.");
  if (!install(&fresh, 0, false)) return fail(error, "Not enough memory to open the OBJ file.");
  return true;
}

}  // namespace model3d
