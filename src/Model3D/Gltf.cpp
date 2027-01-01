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

// glTF 2.0 (.gltf JSON and .glb binary container): export as a self-contained .gltf with an embedded base64
// buffer or as a .glb with a BIN chunk, and import with node hierarchies, TRS or matrix transforms, triangle /
// strip / fan primitives, accessors (including normalized integers, strides and sparse overrides), embedded data
// URIs, GLB buffers and external buffers through ResourceLoader. The file is untrusted: every count, offset,
// index and number is checked before use, and a damaged file is refused with a message and leaves the scene as it
// was.
#include "Model3D/FormatInternal.hpp"
#include "Math/FloatMath.hpp"

namespace model3d {

namespace {

using format_detail::BinaryReader;
using format_detail::fail;

constexpr double kPi = 3.14159265358979323846;
constexpr double kDegToRad = kPi / 180.0;
constexpr double kRadToDeg = 180.0 / kPi;
constexpr double kMaxCoordinate = 99999.0;
constexpr double kMaxTransform = 1.0e7;
constexpr uint64_t kMaxBufferBytes = 128ull * 1024 * 1024;
constexpr uint64_t kMaxJsonDepth = 64;
constexpr uint64_t kMaxJsonNodes = 400000;
constexpr uint64_t kMaxNodes = 100000;
constexpr uint64_t kNoIndex = ~uint64_t{0};

bool is_json_space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }
int hex_digit(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

// --- Small math helpers (no libm; fmath has sin, cos and atan only) -----------------------

double sqrt_d(double x) {
  if (!(x > 0)) return 0;
  return fmath::sqrt(x);
}

double asin_d(double x) {
  if (x >= 1.0) return kPi / 2.0;
  if (x <= -1.0) return -kPi / 2.0;
  const double s = sqrt_d(1.0 - x * x);
  if (s < 1e-12) return x > 0 ? kPi / 2.0 : -kPi / 2.0;
  return fmath::atan(x / s);
}

double atan2_d(double y, double x) {
  if (x > 0) return fmath::atan(y / x);
  if (x < 0) return fmath::atan(y / x) + (y >= 0 ? kPi : -kPi);
  if (y > 0) return kPi / 2.0;
  if (y < 0) return -kPi / 2.0;
  return 0;
}

double clamp_d(double v, double lo, double hi) { return v < lo ? lo : (v > hi ? hi : v); }
bool finite_d(double v) { return v == v && v <= 1.0e300 && v >= -1.0e300; }
bool finite_float(double v) { return finite_d(v) && v <= kMaxTransform && v >= -kMaxTransform; }
bool coordinate_ok(double v) { return finite_d(v) && v <= kMaxCoordinate && v >= -kMaxCoordinate; }

// Endian-neutral object representation copy for reading float bits (both are four bytes).
float float_from_bits(uint32_t bits) {
  float value = 0;
  const uint8_t* src = reinterpret_cast<const uint8_t*>(&bits);
  uint8_t* dst = reinterpret_cast<uint8_t*>(&value);
  for (uint32_t i = 0; i < 4; ++i) dst[i] = src[i];
  return value;
}

struct Quat {
  double x = 0, y = 0, z = 0, w = 1;
};

Quat quat_mul(const Quat& a, const Quat& b) {
  Quat r;
  r.w = a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z;
  r.x = a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y;
  r.y = a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x;
  r.z = a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w;
  return r;
}

Quat euler_to_quat(double rx, double ry, double rz) {
  const double hx = rx * kDegToRad * 0.5, hy = ry * kDegToRad * 0.5, hz = rz * kDegToRad * 0.5;
  const Quat qx{fmath::sin(hx), 0, 0, fmath::cos(hx)};
  const Quat qy{0, fmath::sin(hy), 0, fmath::cos(hy)};
  const Quat qz{0, 0, fmath::sin(hz), fmath::cos(hz)};
  // to_world() applies X, then Y, then Z, so the matrix is Rz * Ry * Rx.
  return quat_mul(qz, quat_mul(qy, qx));
}

struct Mat4 {
  double m[4][4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}};
};

Mat4 mat_mul(const Mat4& a, const Mat4& b) {
  Mat4 r;
  for (uint32_t row = 0; row < 4; ++row)
    for (uint32_t col = 0; col < 4; ++col) {
      double sum = 0;
      for (uint32_t k = 0; k < 4; ++k) sum += a.m[row][k] * b.m[k][col];
      r.m[row][col] = sum;
    }
  return r;
}

Mat4 trs_matrix(const Vec3& t, const Quat& q, const Vec3& s) {
  const double x = q.x, y = q.y, z = q.z, w = q.w;
  const double r00 = 1 - 2 * (y * y + z * z), r01 = 2 * (x * y - w * z), r02 = 2 * (x * z + w * y);
  const double r10 = 2 * (x * y + w * z), r11 = 1 - 2 * (x * x + z * z), r12 = 2 * (y * z - w * x);
  const double r20 = 2 * (x * z - w * y), r21 = 2 * (y * z + w * x), r22 = 1 - 2 * (x * x + y * y);
  Mat4 m;
  m.m[0][0] = r00 * static_cast<double>(s.x);
  m.m[0][1] = r01 * static_cast<double>(s.y);
  m.m[0][2] = r02 * static_cast<double>(s.z);
  m.m[0][3] = static_cast<double>(t.x);
  m.m[1][0] = r10 * static_cast<double>(s.x);
  m.m[1][1] = r11 * static_cast<double>(s.y);
  m.m[1][2] = r12 * static_cast<double>(s.z);
  m.m[1][3] = static_cast<double>(t.y);
  m.m[2][0] = r20 * static_cast<double>(s.x);
  m.m[2][1] = r21 * static_cast<double>(s.y);
  m.m[2][2] = r22 * static_cast<double>(s.z);
  m.m[2][3] = static_cast<double>(t.z);
  return m;
}

// Splits a world matrix into the editor's scale, Rz*Ry*Rx rotation and position. False if it is not a finite,
// usable affine transform.
bool decompose_matrix(const Mat4& mat, Vec3* position, Vec3* rotation, Vec3* scale) {
  for (uint32_t row = 0; row < 3; ++row)
    for (uint32_t col = 0; col < 4; ++col)
      if (!finite_d(mat.m[row][col])) return false;
  if (mat.m[0][3] < -kMaxTransform || mat.m[0][3] > kMaxTransform || mat.m[1][3] < -kMaxTransform || mat.m[1][3] > kMaxTransform ||
      mat.m[2][3] < -kMaxTransform || mat.m[2][3] > kMaxTransform)
    return false;
  double col[3][3];
  for (uint32_t c = 0; c < 3; ++c)
    for (uint32_t r = 0; r < 3; ++r) col[c][r] = mat.m[r][c];
  double len[3];
  for (uint32_t c = 0; c < 3; ++c) len[c] = sqrt_d(col[c][0] * col[c][0] + col[c][1] * col[c][1] + col[c][2] * col[c][2]);
  const double det = col[0][0] * (col[1][1] * col[2][2] - col[1][2] * col[2][1]) -
                     col[0][1] * (col[1][0] * col[2][2] - col[1][2] * col[2][0]) +
                     col[0][2] * (col[1][0] * col[2][1] - col[1][1] * col[2][0]);
  double s[3];
  for (uint32_t c = 0; c < 3; ++c) s[c] = len[c];
  if (det < 0) s[0] = -s[0];
  double r[3][3];
  for (uint32_t c = 0; c < 3; ++c) {
    if (len[c] > 1e-12) {
      for (uint32_t k = 0; k < 3; ++k) r[c][k] = col[c][k] / len[c];
    } else {
      r[c][0] = c == 0 ? 1 : 0;
      r[c][1] = c == 1 ? 1 : 0;
      r[c][2] = c == 2 ? 1 : 0;
    }
  }
  // Columns of r are the rotation basis; mat[r][c] entries are columns.
  const double m00 = r[0][0], m10 = r[0][1], m20 = r[0][2];
  const double m11 = r[1][1], m21 = r[1][2];
  const double m12 = r[2][1], m22 = r[2][2];
  const double sy = clamp_d(-m20, -1.0, 1.0);
  const double cy = sqrt_d(1.0 - sy * sy);
  double rx = 0, ry = 0, rz = 0;
  ry = asin_d(sy);
  if (cy > 1e-6) {
    rx = atan2_d(m21, m22);
    rz = atan2_d(m10, m00);
  } else {
    rx = atan2_d(-m12, m11);
    rz = 0;
  }
  const double deg_x = rx * kRadToDeg, deg_y = ry * kRadToDeg, deg_z = rz * kRadToDeg;
  if (!finite_float(deg_x) || !finite_float(deg_y) || !finite_float(deg_z) || !finite_float(s[0]) || !finite_float(s[1]) ||
      !finite_float(s[2]))
    return false;
  position->x = static_cast<float>(mat.m[0][3]);
  position->y = static_cast<float>(mat.m[1][3]);
  position->z = static_cast<float>(mat.m[2][3]);
  rotation->x = static_cast<float>(deg_x);
  rotation->y = static_cast<float>(deg_y);
  rotation->z = static_cast<float>(deg_z);
  scale->x = static_cast<float>(s[0]);
  scale->y = static_cast<float>(s[1]);
  scale->z = static_cast<float>(s[2]);
  return true;
}

// --- Base64 ----------------------------------------------------------------------------------

int base64_value(char c) {
  if (c >= 'A' && c <= 'Z') return c - 'A';
  if (c >= 'a' && c <= 'z') return c - 'a' + 26;
  if (c >= '0' && c <= '9') return c - '0' + 52;
  if (c == '+') return 62;
  if (c == '/') return 63;
  return -1;
}

bool base64_decode(StringView text, uint64_t max_bytes, String* out, StringView* reason) {
  uint64_t compact = 0;
  for (uint64_t i = 0; i < text.size(); ++i) {
    const char c = text.data()[i];
    if (c == ' ' || c == '\t' || c == '\r' || c == '\n') continue;
    ++compact;
  }
  if (compact == 0) {
    out->clear();
    return true;
  }
  if (compact % 4 != 0) {
    *reason = "The glTF file has a damaged data URI.";
    return false;
  }
  if (compact / 4 > max_bytes / 3 + 1) {
    *reason = "The glTF file is too large.";
    return false;
  }
  if (!out->reserve(compact / 4 * 3)) {
    *reason = "Not enough memory to open the glTF file.";
    return false;
  }
  out->clear();
  uint64_t at = 0;
  auto next = [&](char* c) -> bool {
    while (at < text.size()) {
      const char ch = text.data()[at++];
      if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') continue;
      *c = ch;
      return true;
    }
    return false;
  };
  bool ended = false;
  for (uint64_t group = 0; group < compact / 4; ++group) {
    char c[4] = {0, 0, 0, 0};
    for (uint32_t k = 0; k < 4; ++k) {
      if (!next(&c[k])) {
        *reason = "The glTF file has a damaged data URI.";
        return false;
      }
      if (ended && c[k] != '=') {
        *reason = "The glTF file has a damaged data URI.";
        return false;
      }
    }
    int v[4] = {0, 0, 0, 0};
    int pad = 0;
    for (uint32_t k = 0; k < 4; ++k) {
      if (c[k] == '=') {
        if (k < 2) {
          *reason = "The glTF file has a damaged data URI.";
          return false;
        }
        v[k] = 0;
        ++pad;
      } else {
        if (pad != 0) {
          *reason = "The glTF file has a damaged data URI.";
          return false;
        }
        v[k] = base64_value(c[k]);
        if (v[k] < 0) {
          *reason = "The glTF file has a damaged data URI.";
          return false;
        }
      }
    }
    if (pad == 1 && c[3] != '=') {
      *reason = "The glTF file has a damaged data URI.";
      return false;
    }
    if (pad == 2 && (c[2] != '=' || c[3] != '=')) {
      *reason = "The glTF file has a damaged data URI.";
      return false;
    }
    if (out->size() + 3 > max_bytes) {
      *reason = "The glTF file is too large.";
      return false;
    }
    const uint32_t triple = (static_cast<uint32_t>(v[0]) << 18) | (static_cast<uint32_t>(v[1]) << 12) | (static_cast<uint32_t>(v[2]) << 6) |
                            static_cast<uint32_t>(v[3]);
    if (!out->push_back(static_cast<char>((triple >> 16) & 0xFF))) {
      *reason = "Not enough memory to open the glTF file.";
      return false;
    }
    if (pad < 2 && !out->push_back(static_cast<char>((triple >> 8) & 0xFF))) {
      *reason = "Not enough memory to open the glTF file.";
      return false;
    }
    if (pad < 1 && !out->push_back(static_cast<char>(triple & 0xFF))) {
      *reason = "Not enough memory to open the glTF file.";
      return false;
    }
    if (pad > 0) ended = true;
  }
  if (out->size() > max_bytes) {
    *reason = "The glTF file is too large.";
    return false;
  }
  return true;
}

bool base64_encode(ConstByteView bytes, String* out) {
  static constexpr char kAlphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  const uint64_t groups = (bytes.size() + 2) / 3;
  if (!out->reserve(groups * 4)) return false;
  for (uint64_t i = 0; i < bytes.size(); i += 3) {
    const uint32_t b0 = bytes[i];
    const uint32_t b1 = i + 1 < bytes.size() ? bytes[i + 1] : 0;
    const uint32_t b2 = i + 2 < bytes.size() ? bytes[i + 2] : 0;
    const uint32_t triple = (b0 << 16) | (b1 << 8) | b2;
    if (!out->push_back(kAlphabet[(triple >> 18) & 0x3F]) || !out->push_back(kAlphabet[(triple >> 12) & 0x3F]) ||
        !out->push_back(i + 1 < bytes.size() ? kAlphabet[(triple >> 6) & 0x3F] : '=') ||
        !out->push_back(i + 2 < bytes.size() ? kAlphabet[triple & 0x3F] : '='))
      return false;
  }
  return true;
}

// --- JSON DOM --------------------------------------------------------------------------------

enum JsonKind : uint8_t { kJsonNull = 0, kJsonBool, kJsonNumber, kJsonString, kJsonArray, kJsonObject };

// A JSON value in a flat arena. Child values sit in a shared edge list, so a node holds no allocator-backed
// members and the whole tree can live in one List with every allocation failure reported.
struct JsonNode {
  uint8_t kind = kJsonNull;
  bool boolean = false;
  double number = 0;
  uint64_t str_at = 0, str_len = 0;
  uint64_t key_at = 0, key_len = 0;
  uint64_t edge_start = 0, edge_count = 0;
};

class JsonDoc {
 public:
  explicit JsonDoc(allocators::IAllocator& allocator) : allocator_(allocator), nodes_(allocator), edges_(allocator), pool_(allocator) {}

  [[nodiscard]] bool parse(StringView text, StringView* reason) {
    source_ = text;
    pos_ = 0;
    if (!nodes_.push_back(JsonNode())) {
      *reason = "Not enough memory to open the glTF file.";
      return false;
    }
    uint64_t root_index = 0;
    if (!parse_value(0, &root_index)) return false;
    skip_space();
    if (pos_ != source_.size()) {
      *reason = "The glTF file has trailing data after its JSON document.";
      return false;
    }
    root_ = root_index;
    return true;
  }

  const JsonNode& node(uint64_t index) const { return nodes_[index]; }
  uint64_t root() const { return root_; }
  uint64_t child_count(uint64_t index) const { return nodes_[index].edge_count; }
  uint64_t child(uint64_t index, uint64_t at) const { return edges_[nodes_[index].edge_start + at]; }
  StringView key_of(uint64_t child_index) const {
    const JsonNode& n = nodes_[child_index];
    return StringView(pool_.data() + n.key_at, n.key_len);
  }
  StringView string_of(uint64_t index) const {
    const JsonNode& n = nodes_[index];
    return StringView(pool_.data() + n.str_at, n.str_len);
  }
  uint64_t find(uint64_t obj, StringView key) const {
    if (obj == kNoIndex || nodes_[obj].kind != kJsonObject) return kNoIndex;
    const uint64_t count = nodes_[obj].edge_count;
    const uint64_t start = nodes_[obj].edge_start;
    for (uint64_t i = 0; i < count; ++i) {
      const uint64_t child_index = edges_[start + i];
      const JsonNode& n = nodes_[child_index];
      if (n.key_len == key.size() && (key.size() == 0 || pool_.view().substr(n.key_at, n.key_len).equals(key))) return child_index;
    }
    return kNoIndex;
  }

 private:
  void skip_space() {
    while (pos_ < source_.size() && is_json_space(source_.data()[pos_])) ++pos_;
  }

  bool parse_fail(StringView* reason, StringView message) {
    *reason = message;
    return false;
  }

  bool parse_value(uint64_t depth, uint64_t* out_index) {
    skip_space();
    if (pos_ >= source_.size()) return parse_fail(&reason_, "The glTF file has a damaged JSON document.");
    if (depth > kMaxJsonDepth) return parse_fail(&reason_, "The glTF file has a JSON document that is too deep.");
    if (nodes_.count() >= kMaxJsonNodes) return parse_fail(&reason_, "The glTF file is too large.");
    const uint64_t index = nodes_.count();
    if (!nodes_.push_back(JsonNode())) return parse_fail(&reason_, "Not enough memory to open the glTF file.");
    const char c = source_.data()[pos_];
    if (c == '{') {
      ++pos_;
      nodes_[index].kind = kJsonObject;
      if (!parse_children(depth, index, '}')) return false;
    } else if (c == '[') {
      ++pos_;
      nodes_[index].kind = kJsonArray;
      if (!parse_children(depth, index, ']')) return false;
    } else if (c == '"') {
      uint64_t at = 0, len = 0;
      if (!parse_string(&at, &len)) return false;
      nodes_[index].kind = kJsonString;
      nodes_[index].str_at = at;
      nodes_[index].str_len = len;
    } else if (c == 't') {
      if (!match_literal("true")) return false;
      nodes_[index].kind = kJsonBool;
      nodes_[index].boolean = true;
    } else if (c == 'f') {
      if (!match_literal("false")) return false;
      nodes_[index].kind = kJsonBool;
      nodes_[index].boolean = false;
    } else if (c == 'n') {
      if (!match_literal("null")) return false;
      nodes_[index].kind = kJsonNull;
    } else if (c == '-' || (c >= '0' && c <= '9')) {
      double value = 0;
      if (!parse_number(&value)) return false;
      nodes_[index].kind = kJsonNumber;
      nodes_[index].number = value;
    } else {
      return parse_fail(&reason_, "The glTF file has a damaged JSON document.");
    }
    *out_index = index;
    return true;
  }

  bool match_literal(StringView literal) {
    if (literal.size() > source_.size() - pos_) return parse_fail(&reason_, "The glTF file has a damaged JSON document.");
    if (!source_.substr(pos_, literal.size()).equals(literal)) return parse_fail(&reason_, "The glTF file has a damaged JSON document.");
    pos_ += literal.size();
    return true;
  }

  bool parse_children(uint64_t depth, uint64_t parent, char closing) {
    skip_space();
    if (pos_ < source_.size() && source_.data()[pos_] == closing) {
      ++pos_;
      return true;
    }
    List<uint64_t> kids(allocator_);
    const bool object = closing == '}';
    for (;;) {
      skip_space();
      if (pos_ >= source_.size()) return parse_fail(&reason_, "The glTF file has a damaged JSON document.");
      uint64_t key_at = 0, key_len = 0;
      if (object) {
        if (source_.data()[pos_] != '"') return parse_fail(&reason_, "The glTF file has a damaged JSON document.");
        if (!parse_string(&key_at, &key_len)) return false;
        skip_space();
        if (pos_ >= source_.size() || source_.data()[pos_] != ':') return parse_fail(&reason_, "The glTF file has a damaged JSON document.");
        ++pos_;
      }
      uint64_t child_index = 0;
      if (!parse_value(depth + 1, &child_index)) return false;
      nodes_[child_index].key_at = key_at;
      nodes_[child_index].key_len = key_len;
      if (!kids.push_back(child_index)) return parse_fail(&reason_, "Not enough memory to open the glTF file.");
      skip_space();
      if (pos_ >= source_.size()) return parse_fail(&reason_, "The glTF file has a damaged JSON document.");
      const char c = source_.data()[pos_];
      if (c == ',') {
        ++pos_;
        continue;
      }
      if (c == closing) {
        ++pos_;
        break;
      }
      return parse_fail(&reason_, "The glTF file has a damaged JSON document.");
    }
    const uint64_t start = edges_.count();
    for (uint64_t i = 0; i < kids.count(); ++i) {
      if (!edges_.push_back(kids[i])) return parse_fail(&reason_, "Not enough memory to open the glTF file.");
    }
    nodes_[parent].edge_start = start;
    nodes_[parent].edge_count = kids.count();
    return true;
  }

  bool append_codepoint(uint32_t cp) {
    if (cp <= 0x7F) return pool_.push_back(static_cast<char>(cp));
    if (cp <= 0x7FF) {
      return pool_.push_back(static_cast<char>(0xC0 | (cp >> 6))) && pool_.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
    if (cp <= 0xFFFF) {
      return pool_.push_back(static_cast<char>(0xE0 | (cp >> 12))) && pool_.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F))) &&
             pool_.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
    return pool_.push_back(static_cast<char>(0xF0 | (cp >> 18))) && pool_.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F))) &&
           pool_.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F))) && pool_.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  }

  bool parse_hex4(uint32_t* out) {
    if (source_.size() - pos_ < 4) return false;
    uint32_t value = 0;
    for (uint32_t i = 0; i < 4; ++i) {
      const int d = hex_digit(source_.data()[pos_ + i]);
      if (d < 0) return false;
      value = (value << 4) | static_cast<uint32_t>(d);
    }
    pos_ += 4;
    *out = value;
    return true;
  }

  bool parse_string(uint64_t* out_at, uint64_t* out_len) {
    if (pos_ >= source_.size() || source_.data()[pos_] != '"') return parse_fail(&reason_, "The glTF file has a damaged JSON document.");
    ++pos_;
    const uint64_t start = pool_.size();
    for (;;) {
      if (pos_ >= source_.size()) return parse_fail(&reason_, "The glTF file has a damaged JSON document.");
      const unsigned char uc = static_cast<unsigned char>(source_.data()[pos_++]);
      if (uc == '"') break;
      if (uc < 0x20) return parse_fail(&reason_, "The glTF file has a damaged JSON document.");
      if (uc != '\\') {
        if (!pool_.push_back(static_cast<char>(uc))) return parse_fail(&reason_, "Not enough memory to open the glTF file.");
        continue;
      }
      if (pos_ >= source_.size()) return parse_fail(&reason_, "The glTF file has a damaged JSON document.");
      const char esc = source_.data()[pos_++];
      char plain = 0;
      switch (esc) {
        case '"': plain = '"'; break;
        case '\\': plain = '\\'; break;
        case '/': plain = '/'; break;
        case 'b': plain = '\b'; break;
        case 'f': plain = '\f'; break;
        case 'n': plain = '\n'; break;
        case 'r': plain = '\r'; break;
        case 't': plain = '\t'; break;
        case 'u': {
          uint32_t cp = 0;
          if (!parse_hex4(&cp)) return parse_fail(&reason_, "The glTF file has a damaged JSON document.");
          if (cp >= 0xD800 && cp <= 0xDBFF) {
            if (source_.size() - pos_ >= 2 && source_.data()[pos_] == '\\' && source_.data()[pos_ + 1] == 'u') {
              pos_ += 2;
              uint32_t low = 0;
              if (!parse_hex4(&low)) return parse_fail(&reason_, "The glTF file has a damaged JSON document.");
              if (low >= 0xDC00 && low <= 0xDFFF) cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
              else cp = 0xFFFD;
            } else {
              cp = 0xFFFD;
            }
          } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
            cp = 0xFFFD;
          }
          if (!append_codepoint(cp)) return parse_fail(&reason_, "Not enough memory to open the glTF file.");
          continue;
        }
        default: return parse_fail(&reason_, "The glTF file has a damaged JSON document.");
      }
      if (!pool_.push_back(plain)) return parse_fail(&reason_, "Not enough memory to open the glTF file.");
    }
    if (pool_.size() - start > (1ull << 30)) return parse_fail(&reason_, "The glTF file is too large.");
    *out_at = start;
    *out_len = pool_.size() - start;
    return true;
  }

  bool parse_number(double* out) {
    const uint64_t start = pos_;
    bool negative = false;
    if (source_.data()[pos_] == '-') {
      negative = true;
      ++pos_;
      if (pos_ >= source_.size()) return parse_fail(&reason_, "The glTF file has a damaged JSON document.");
    }
    const char first = source_.data()[pos_];
    int digits = 0;
    double mantissa = 0;
    if (first == '0') {
      ++pos_;
      digits = 1;
      if (pos_ < source_.size() && source_.data()[pos_] >= '0' && source_.data()[pos_] <= '9')
        return parse_fail(&reason_, "The glTF file has a damaged JSON document.");
    } else if (first >= '1' && first <= '9') {
      while (pos_ < source_.size() && source_.data()[pos_] >= '0' && source_.data()[pos_] <= '9') {
        mantissa = mantissa * 10.0 + static_cast<double>(source_.data()[pos_] - '0');
        ++digits;
        ++pos_;
        if (digits > 300) return parse_fail(&reason_, "The glTF file has a damaged JSON document.");
      }
    } else {
      return parse_fail(&reason_, "The glTF file has a damaged JSON document.");
    }
    int fraction_digits = 0;
    if (pos_ < source_.size() && source_.data()[pos_] == '.') {
      ++pos_;
      if (pos_ >= source_.size() || source_.data()[pos_] < '0' || source_.data()[pos_] > '9')
        return parse_fail(&reason_, "The glTF file has a damaged JSON document.");
      while (pos_ < source_.size() && source_.data()[pos_] >= '0' && source_.data()[pos_] <= '9') {
        mantissa = mantissa * 10.0 + static_cast<double>(source_.data()[pos_] - '0');
        ++fraction_digits;
        ++pos_;
        if (digits + fraction_digits > 300) return parse_fail(&reason_, "The glTF file has a damaged JSON document.");
      }
    }
    int exponent = 0;
    if (pos_ < source_.size() && (source_.data()[pos_] == 'e' || source_.data()[pos_] == 'E')) {
      ++pos_;
      bool exp_negative = false;
      if (pos_ < source_.size() && (source_.data()[pos_] == '-' || source_.data()[pos_] == '+')) {
        exp_negative = source_.data()[pos_] == '-';
        ++pos_;
      }
      if (pos_ >= source_.size() || source_.data()[pos_] < '0' || source_.data()[pos_] > '9')
        return parse_fail(&reason_, "The glTF file has a damaged JSON document.");
      int exp_digits = 0;
      while (pos_ < source_.size() && source_.data()[pos_] >= '0' && source_.data()[pos_] <= '9') {
        if (exponent < 10000) exponent = exponent * 10 + (source_.data()[pos_] - '0');
        ++exp_digits;
        ++pos_;
      }
      if (exp_negative) exponent = -exponent;
    }
    if (pos_ == start) return parse_fail(&reason_, "The glTF file has a damaged JSON document.");
    if (mantissa == 0) {
      *out = negative ? -0.0 : 0.0;
      return true;
    }
    int shift = exponent - fraction_digits;
    if (shift > 400) return parse_fail(&reason_, "The glTF file has a number out of range.");
    double value = mantissa;
    if (shift >= 0) {
      for (int i = 0; i < shift; ++i) value *= 10.0;
    } else {
      for (int i = 0; i < -shift; ++i) value /= 10.0;
    }
    if (negative) value = -value;
    if (!finite_d(value)) return parse_fail(&reason_, "The glTF file has a number out of range.");
    *out = value;
    return true;
  }

  allocators::IAllocator& allocator_;
  List<JsonNode> nodes_;
  List<uint64_t> edges_;
  String pool_;
  StringView source_;
  StringView reason_;
  uint64_t pos_ = 0;
  uint64_t root_ = 0;
};

// --- JSON value readers ----------------------------------------------------------------------

bool json_uint(const JsonDoc& doc, uint64_t index, uint64_t* out) {
  if (index == kNoIndex) return false;
  const JsonNode& n = doc.node(index);
  if (n.kind != kJsonNumber) return false;
  const double v = n.number;
  if (!(v >= 0) || v > 4294967295.0) return false;
  const uint64_t iv = static_cast<uint64_t>(v);
  if (static_cast<double>(iv) != v) return false;
  *out = iv;
  return true;
}

bool json_number(const JsonDoc& doc, uint64_t index, double* out) {
  if (index == kNoIndex) return false;
  const JsonNode& n = doc.node(index);
  if (n.kind != kJsonNumber) return false;
  *out = n.number;
  return true;
}

bool json_bool(const JsonDoc& doc, uint64_t obj, StringView key, bool fallback, bool* out) {
  if (obj == kNoIndex) {
    *out = fallback;
    return true;
  }
  const uint64_t index = doc.find(obj, key);
  if (index == kNoIndex) {
    *out = fallback;
    return true;
  }
  const JsonNode& n = doc.node(index);
  if (n.kind == kJsonBool) {
    *out = n.boolean;
    return true;
  }
  if (n.kind == kJsonNumber && (n.number == 0 || n.number == 1)) {
    *out = n.number == 1;
    return true;
  }
  return false;
}

bool read_number_array(const JsonDoc& doc, uint64_t index, uint32_t expected, double* out) {
  const JsonNode& n = doc.node(index);
  if (n.kind != kJsonArray || n.edge_count != expected) return false;
  for (uint32_t i = 0; i < expected; ++i) {
    if (!json_number(doc, doc.child(index, i), &out[i]) || !finite_d(out[i])) return false;
  }
  return true;
}

bool json_optional_uint(const JsonDoc& doc, uint64_t obj, StringView key, uint64_t fallback, uint64_t* out) {
  const uint64_t index = doc.find(obj, key);
  if (index == kNoIndex) {
    *out = fallback;
    return true;
  }
  return json_uint(doc, index, out);
}

bool json_required_uint(const JsonDoc& doc, uint64_t obj, StringView key, uint64_t* out) {
  const uint64_t index = doc.find(obj, key);
  return index != kNoIndex && json_uint(doc, index, out);
}

// --- glTF structures -------------------------------------------------------------------------

struct GltfBuffer {
  String bytes;
  explicit GltfBuffer(allocators::IAllocator& allocator) : bytes(allocator) {}
};

struct GltfView {
  uint64_t buffer = 0;
  uint64_t offset = 0;
  uint64_t length = 0;
  uint64_t stride = 0;
  bool has_stride = false;
};

struct GltfSparse {
  bool present = false;
  uint64_t count = 0;
  uint64_t indices_view = 0;
  uint64_t indices_offset = 0;
  uint32_t indices_type = 0;
  uint64_t values_view = 0;
  uint64_t values_offset = 0;
};

struct GltfAccessor {
  bool has_view = false;
  uint64_t buffer_view = 0;
  uint64_t offset = 0;
  uint64_t count = 0;
  uint32_t component_type = 0;
  uint32_t components = 0;
  bool normalized = false;
  GltfSparse sparse;
};

uint64_t component_size(uint32_t type) {
  switch (type) {
    case 5120:
    case 5121: return 1;
    case 5122:
    case 5123: return 2;
    case 5125:
    case 5126: return 4;
    default: return 0;
  }
}

uint32_t type_components(StringView type) {
  if (type.equals("SCALAR")) return 1;
  if (type.equals("VEC2")) return 2;
  if (type.equals("VEC3")) return 3;
  if (type.equals("VEC4")) return 4;
  if (type.equals("MAT2")) return 4;
  if (type.equals("MAT3")) return 9;
  if (type.equals("MAT4")) return 16;
  return 0;
}

ConstByteView string_bytes(const String& s) {
  // StringView and ConstByteView both address the same bytes; the byte view is only read while `s` lives.
  return ConstByteView(reinterpret_cast<const uint8_t*>(s.data()), s.size());
}

bool fetch_component(ConstByteView data, uint64_t offset, uint32_t type, bool normalized, double* out) {
  const uint64_t size = component_size(type);
  if (size == 0 || offset > data.size() || size > data.size() - offset) return false;
  const uint8_t* p = data.data() + offset;
  switch (type) {
    case 5120: {
      const int8_t v = static_cast<int8_t>(p[0]);
      *out = normalized ? (v < 0 ? static_cast<double>(v) / 128.0 : static_cast<double>(v) / 127.0) : static_cast<double>(v);
      return true;
    }
    case 5121:
      *out = normalized ? static_cast<double>(p[0]) / 255.0 : static_cast<double>(p[0]);
      return true;
    case 5122: {
      const int16_t v = static_cast<int16_t>(p[0] | (p[1] << 8));
      *out = normalized ? (v < 0 ? static_cast<double>(v) / 32768.0 : static_cast<double>(v) / 32767.0) : static_cast<double>(v);
      return true;
    }
    case 5123: {
      const uint16_t v = static_cast<uint16_t>(p[0] | (p[1] << 8));
      *out = normalized ? static_cast<double>(v) / 65535.0 : static_cast<double>(v);
      return true;
    }
    case 5125: {
      const uint32_t v = static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) | (static_cast<uint32_t>(p[2]) << 16) |
                         (static_cast<uint32_t>(p[3]) << 24);
      *out = static_cast<double>(v);
      return true;
    }
    case 5126: {
      const uint32_t bits = static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) | (static_cast<uint32_t>(p[2]) << 16) |
                            (static_cast<uint32_t>(p[3]) << 24);
      const float f = float_from_bits(bits);
      if (!(f == f) || f > 1.0e30f || f < -1.0e30f) return false;
      *out = static_cast<double>(f);
      return true;
    }
    default: return false;
  }
}

struct GltfFile {
  allocators::IAllocator& allocator;
  const JsonDoc& doc;
  List<UniquePointer<GltfBuffer>> buffers;
  List<GltfView> views;
  List<GltfAccessor> accessors;

  GltfFile(allocators::IAllocator& a, const JsonDoc& d) : allocator(a), doc(d), buffers(a), views(a), accessors(a) {}

  ConstByteView buffer_bytes(uint64_t index) const { return string_bytes(buffers[index]->bytes); }

  bool read_raw(const GltfView& view, uint64_t offset_in_view, uint32_t type, bool normalized, double* out) const {
    if (offset_in_view > view.length) return false;
    const ConstByteView data = buffer_bytes(view.buffer);
    if (view.offset > data.size() || view.length > data.size() - view.offset) return false;
    const uint64_t at = view.offset + offset_in_view;
    return fetch_component(data, at, type, normalized, out);
  }

  bool read_element(const GltfAccessor& accessor, uint64_t element, uint32_t component, double* out) const {
    if (element >= accessor.count || component >= accessor.components) return false;
    *out = 0;
    if (accessor.has_view) {
      const GltfView& view = views[accessor.buffer_view];
      const uint64_t comp_size = component_size(accessor.component_type);
      const uint64_t elem_size = comp_size * accessor.components;
      const uint64_t stride = view.has_stride ? view.stride : elem_size;
      if (element > (kNoIndex - 1) / stride) return false;
      const uint64_t rel = accessor.offset + element * stride;
      if (component > (kNoIndex - 1) / comp_size) return false;
      const uint64_t at = rel + static_cast<uint64_t>(component) * comp_size;
      if (!read_raw(view, at, accessor.component_type, accessor.normalized, out)) return false;
    }
    if (accessor.sparse.present) {
      const GltfView& iview = views[accessor.sparse.indices_view];
      const GltfView& vview = views[accessor.sparse.values_view];
      const uint64_t icomp = component_size(accessor.sparse.indices_type);
      const uint64_t vcomp = component_size(accessor.component_type);
      const uint64_t elem_size = vcomp * accessor.components;
      for (uint64_t i = 0; i < accessor.sparse.count; ++i) {
        if (i > (kNoIndex - 1) / icomp) return false;
        const uint64_t ioff = accessor.sparse.indices_offset + i * icomp;
        double index_value = 0;
        if (!read_raw(iview, ioff, accessor.sparse.indices_type, false, &index_value)) return false;
        if (!(index_value >= 0) || index_value >= static_cast<double>(accessor.count)) return false;
        if (static_cast<uint64_t>(index_value) != element) continue;
        if (i > (kNoIndex - 1) / elem_size || component > (kNoIndex - 1) / vcomp) return false;
        const uint64_t voff = accessor.sparse.values_offset + i * elem_size + static_cast<uint64_t>(component) * vcomp;
        if (!read_raw(vview, voff, accessor.component_type, accessor.normalized, out)) return false;
      }
    }
    return true;
  }
};

bool parse_glb(StringView data, StringView* json_text, ConstByteView* bin_chunk, StringView* reason) {
  if (data.size() < 12) {
    *reason = "The GLB file is damaged.";
    return false;
  }
  ConstByteView bytes = data.bytes();
  BinaryReader r(bytes, false);
  uint32_t magic = 0, version = 0, length = 0;
  if (!r.u32(&magic) || magic != 0x46546C67u) {   // "glTF"
    *reason = "The GLB file is damaged.";
    return false;
  }
  if (!r.u32(&version) || version != 2) {
    *reason = "The GLB file is a version this editor cannot read.";
    return false;
  }
  if (!r.u32(&length) || length < 12 || length > data.size()) {
    *reason = "The GLB file is damaged.";
    return false;
  }
  bool have_json = false;
  bool have_bin = false;
  uint64_t at = 12;
  while (at < length) {
    if (length - at < 8) {
      *reason = "The GLB file is damaged.";
      return false;
    }
    if (!r.seek(at)) {
      *reason = "The GLB file is damaged.";
      return false;
    }
    uint32_t chunk_length = 0, chunk_type = 0;
    if (!r.u32(&chunk_length) || !r.u32(&chunk_type)) {
      *reason = "The GLB file is damaged.";
      return false;
    }
    at += 8;
    if (chunk_length > length - at) {
      *reason = "The GLB file is damaged.";
      return false;
    }
    ConstByteView piece;
    if (!bytes.try_subview(at, chunk_length, &piece)) {
      *reason = "The GLB file is damaged.";
      return false;
    }
    if (chunk_type == 0x4E4F534Au) {   // JSON
      if (have_json) {
        *reason = "The GLB file is damaged.";
        return false;
      }
      *json_text = StringView(piece);
      have_json = true;
    } else if (chunk_type == 0x004E4942u) {   // BIN
      if (!have_bin) {
        *bin_chunk = piece;
        have_bin = true;
      }
    }
    at += chunk_length;
    // Chunk padding to 4 bytes is part of chunk_length per spec; accept any extra alignment bytes.
    while (at < length && (length - at) >= 4 && at % 4 != 0) ++at;
  }
  if (!have_json) {
    *reason = "The GLB file is damaged.";
    return false;
  }
  return true;
}

bool percent_decode(StringView text, String* out) {
  out->clear();
  for (uint64_t i = 0; i < text.size(); ++i) {
    const char c = text.data()[i];
    if (c == '%' && i + 2 < text.size()) {
      const int hi = hex_digit(text.data()[i + 1]);
      const int lo = hex_digit(text.data()[i + 2]);
      if (hi >= 0 && lo >= 0) {
        if (!out->push_back(static_cast<char>((hi << 4) | lo))) return false;
        i += 2;
        continue;
      }
    }
    if (!out->push_back(c)) return false;
  }
  return true;
}

bool load_buffers(GltfFile* gltf, ConstByteView bin_chunk, bool have_glb, ResourceLoader* loader, StringView* reason) {
  const JsonDoc& doc = gltf->doc;
  const uint64_t buffers_index = doc.find(doc.root(), "buffers");
  if (buffers_index == kNoIndex) return true;
  if (doc.node(buffers_index).kind != kJsonArray) {
    *reason = "The glTF file is damaged.";
    return false;
  }
  const uint64_t count = doc.child_count(buffers_index);
  if (count > 64) {
    *reason = "The glTF file has too many buffers.";
    return false;
  }
  for (uint64_t i = 0; i < count; ++i) {
    const uint64_t entry = doc.child(buffers_index, i);
    if (doc.node(entry).kind != kJsonObject) {
      *reason = "The glTF file is damaged.";
      return false;
    }
    uint64_t byte_length = 0;
    if (!json_required_uint(doc, entry, "byteLength", &byte_length) || byte_length > kMaxBufferBytes) {
      *reason = byte_length > kMaxBufferBytes ? StringView("The glTF file is too large.") : StringView("The glTF file is damaged.");
      return false;
    }
    UniquePointer<GltfBuffer> buffer = UniquePointer<GltfBuffer>::make(gltf->allocator, gltf->allocator);
    if (!buffer) {
      *reason = "Not enough memory to open the glTF file.";
      return false;
    }
    const uint64_t uri_index = doc.find(entry, "uri");
    if (uri_index == kNoIndex) {
      if (have_glb && i == 0) {
        if (byte_length > bin_chunk.size()) {
          *reason = "The GLB file is damaged.";
          return false;
        }
        if (!buffer->bytes.reserve(byte_length) || !buffer->bytes.append(StringView(bin_chunk.first(byte_length)))) {
          *reason = "Not enough memory to open the glTF file.";
          return false;
        }
      } else {
        *reason = "The glTF file is missing buffer data.";
        return false;
      }
    } else {
      if (doc.node(uri_index).kind != kJsonString) {
        *reason = "The glTF file is damaged.";
        return false;
      }
      const StringView uri = doc.string_of(uri_index);
      if (uri.starts_with("data:")) {
        const uint64_t comma = uri.find(',');
        if (comma == StringView::npos) {
          *reason = "The glTF file has a damaged data URI.";
          return false;
        }
        const StringView header = uri.substr(0, comma);
        if (!header.ends_with(";base64")) {
          *reason = "The glTF file has a data URI the editor cannot read.";
          return false;
        }
        if (!base64_decode(uri.substr(comma + 1), kMaxBufferBytes, &buffer->bytes, reason)) return false;
        if (buffer->bytes.size() != byte_length) {
          *reason = "The glTF file is damaged.";
          return false;
        }
      } else {
        if (!loader) {
          *reason = "The glTF file needs another file that the editor cannot find.";
          return false;
        }
        String decoded(gltf->allocator);
        if (!percent_decode(uri, &decoded)) {
          *reason = "Not enough memory to open the glTF file.";
          return false;
        }
        if (!loader->load(decoded.view(), &buffer->bytes)) {
          *reason = "The glTF file needs another file that could not be read.";
          return false;
        }
        if (buffer->bytes.size() < byte_length || buffer->bytes.size() > kMaxBufferBytes) {
          *reason = buffer->bytes.size() > kMaxBufferBytes ? StringView("The glTF file is too large.") : StringView("The glTF file is damaged.");
          return false;
        }
      }
    }
    if (!gltf->buffers.push_back(static_cast<UniquePointer<GltfBuffer>&&>(buffer))) {
      *reason = "Not enough memory to open the glTF file.";
      return false;
    }
  }
  return true;
}

bool load_views(GltfFile* gltf, StringView* reason) {
  const JsonDoc& doc = gltf->doc;
  const uint64_t index = doc.find(doc.root(), "bufferViews");
  if (index == kNoIndex) return true;
  if (doc.node(index).kind != kJsonArray) {
    *reason = "The glTF file is damaged.";
    return false;
  }
  const uint64_t count = doc.child_count(index);
  if (count > 100000) {
    *reason = "The glTF file has too many buffer views.";
    return false;
  }
  if (!gltf->views.resize(count)) {
    *reason = "Not enough memory to open the glTF file.";
    return false;
  }
  for (uint64_t i = 0; i < count; ++i) {
    const uint64_t entry = doc.child(index, i);
    if (doc.node(entry).kind != kJsonObject) {
      *reason = "The glTF file is damaged.";
      return false;
    }
    GltfView view;
    if (!json_required_uint(doc, entry, "buffer", &view.buffer) || view.buffer >= gltf->buffers.count()) {
      *reason = "The glTF file is damaged.";
      return false;
    }
    if (!json_optional_uint(doc, entry, "byteOffset", 0, &view.offset) || !json_required_uint(doc, entry, "byteLength", &view.length)) {
      *reason = "The glTF file is damaged.";
      return false;
    }
    const uint64_t stride_index = doc.find(entry, "byteStride");
    if (stride_index != kNoIndex) {
      if (!json_uint(doc, stride_index, &view.stride) || view.stride < 4 || view.stride > 252) {
        *reason = "The glTF file is damaged.";
        return false;
      }
      view.has_stride = true;
    }
    const uint64_t buffer_size = gltf->buffers[view.buffer]->bytes.size();
    if (view.offset > buffer_size || view.length > buffer_size - view.offset) {
      *reason = "The glTF file is damaged.";
      return false;
    }
    gltf->views[i] = view;
  }
  return true;
}

bool load_accessors(GltfFile* gltf, StringView* reason) {
  const JsonDoc& doc = gltf->doc;
  const uint64_t index = doc.find(doc.root(), "accessors");
  if (index == kNoIndex) return true;
  if (doc.node(index).kind != kJsonArray) {
    *reason = "The glTF file is damaged.";
    return false;
  }
  const uint64_t count = doc.child_count(index);
  if (count > 100000) {
    *reason = "The glTF file has too many accessors.";
    return false;
  }
  if (!gltf->accessors.resize(count)) {
    *reason = "Not enough memory to open the glTF file.";
    return false;
  }
  for (uint64_t i = 0; i < count; ++i) {
    const uint64_t entry = doc.child(index, i);
    if (doc.node(entry).kind != kJsonObject) {
      *reason = "The glTF file is damaged.";
      return false;
    }
    GltfAccessor a;
    const uint64_t view_index = doc.find(entry, "bufferView");
    if (view_index != kNoIndex) {
      if (!json_uint(doc, view_index, &a.buffer_view) || a.buffer_view >= gltf->views.count()) {
        *reason = "The glTF file is damaged.";
        return false;
      }
      a.has_view = true;
    }
    if (!json_optional_uint(doc, entry, "byteOffset", 0, &a.offset)) {
      *reason = "The glTF file is damaged.";
      return false;
    }
    uint64_t comp_type = 0;
    if (!json_required_uint(doc, entry, "componentType", &comp_type) || component_size(static_cast<uint32_t>(comp_type)) == 0) {
      *reason = "The glTF file is damaged.";
      return false;
    }
    a.component_type = static_cast<uint32_t>(comp_type);
    const uint64_t type_index = doc.find(entry, "type");
    if (type_index == kNoIndex || doc.node(type_index).kind != kJsonString) {
      *reason = "The glTF file is damaged.";
      return false;
    }
    a.components = type_components(doc.string_of(type_index));
    if (a.components == 0) {
      *reason = "The glTF file is damaged.";
      return false;
    }
    if (!json_required_uint(doc, entry, "count", &a.count) || a.count > (1ull << 24)) {
      *reason = a.count > (1ull << 24) ? StringView("The glTF file is too large.") : StringView("The glTF file is damaged.");
      return false;
    }
    if (!json_bool(doc, entry, "normalized", false, &a.normalized)) {
      *reason = "The glTF file is damaged.";
      return false;
    }
    const uint64_t comp_size = component_size(a.component_type);
    const uint64_t elem_size = comp_size * a.components;
    if (a.has_view) {
      const GltfView& view = gltf->views[a.buffer_view];
      const uint64_t stride = view.has_stride ? view.stride : elem_size;
      if (stride < elem_size) {
        *reason = "The glTF file is damaged.";
        return false;
      }
      if (a.count > 0) {
        if (a.count - 1 > (kNoIndex - elem_size) / stride) {
          *reason = "The glTF file is damaged.";
          return false;
        }
        const uint64_t last = (a.count - 1) * stride;
        if (a.offset > view.length || elem_size > view.length - a.offset || last > view.length - a.offset - elem_size) {
          *reason = "The glTF file is damaged.";
          return false;
        }
      }
    }
    const uint64_t sparse_index = doc.find(entry, "sparse");
    if (sparse_index != kNoIndex) {
      if (doc.node(sparse_index).kind != kJsonObject) {
        *reason = "The glTF file is damaged.";
        return false;
      }
      a.sparse.present = true;
      if (!json_required_uint(doc, sparse_index, "count", &a.sparse.count) || a.sparse.count > a.count) {
        *reason = "The glTF file is damaged.";
        return false;
      }
      const uint64_t indices_index = doc.find(sparse_index, "indices");
      const uint64_t values_index = doc.find(sparse_index, "values");
      if (indices_index == kNoIndex || values_index == kNoIndex || doc.node(indices_index).kind != kJsonObject ||
          doc.node(values_index).kind != kJsonObject) {
        *reason = "The glTF file is damaged.";
        return false;
      }
      uint64_t idx_type = 0;
      if (!json_required_uint(doc, indices_index, "bufferView", &a.sparse.indices_view) ||
          !json_optional_uint(doc, indices_index, "byteOffset", 0, &a.sparse.indices_offset) ||
          !json_required_uint(doc, indices_index, "componentType", &idx_type) ||
          (idx_type != 5121 && idx_type != 5123 && idx_type != 5125) || a.sparse.indices_view >= gltf->views.count()) {
        *reason = "The glTF file is damaged.";
        return false;
      }
      a.sparse.indices_type = static_cast<uint32_t>(idx_type);
      if (!json_required_uint(doc, values_index, "bufferView", &a.sparse.values_view) ||
          !json_optional_uint(doc, values_index, "byteOffset", 0, &a.sparse.values_offset) || a.sparse.values_view >= gltf->views.count()) {
        *reason = "The glTF file is damaged.";
        return false;
      }
      const uint64_t idx_comp = component_size(a.sparse.indices_type);
      const uint64_t iview_len = gltf->views[a.sparse.indices_view].length;
      const uint64_t vview_len = gltf->views[a.sparse.values_view].length;
      if (a.sparse.count > (kNoIndex - idx_comp) / idx_comp || a.sparse.indices_offset > iview_len ||
          a.sparse.count * idx_comp > iview_len - a.sparse.indices_offset) {
        *reason = "The glTF file is damaged.";
        return false;
      }
      if (a.sparse.count > (kNoIndex - elem_size) / elem_size || a.sparse.values_offset > vview_len ||
          a.sparse.count * elem_size > vview_len - a.sparse.values_offset) {
        *reason = "The glTF file is damaged.";
        return false;
      }
    }
    gltf->accessors[i] = a;
  }
  return true;
}

bool read_positions(const GltfFile& gltf, const GltfAccessor& accessor, List<float>* out, StringView* reason) {
  if (accessor.components != 3) {
    *reason = "The glTF file has a POSITION that is not a 3D vector.";
    return false;
  }
  if (accessor.count > kMaxVertices) {
    *reason = "The glTF file is too large.";
    return false;
  }
  if (accessor.count > (kNoIndex - 3) / 3) {
    *reason = "The glTF file is damaged.";
    return false;
  }
  if (!out->resize(accessor.count * 3)) {
    *reason = "Not enough memory to open the glTF file.";
    return false;
  }
  for (uint64_t e = 0; e < accessor.count; ++e) {
    for (uint32_t c = 0; c < 3; ++c) {
      double v = 0;
      if (!gltf.read_element(accessor, e, c, &v) || !coordinate_ok(v)) {
        *reason = "The glTF file has a damaged vertex.";
        return false;
      }
      (*out)[e * 3 + c] = static_cast<float>(v);
    }
  }
  return true;
}

bool read_indices(const GltfFile& gltf, const GltfAccessor& accessor, uint64_t max_index_count, List<uint32_t>* out, StringView* reason) {
  if (accessor.components != 1 || accessor.normalized ||
      (accessor.component_type != 5121 && accessor.component_type != 5123 && accessor.component_type != 5125)) {
    *reason = "The glTF file has damaged indices.";
    return false;
  }
  if (accessor.count > max_index_count || accessor.count > kMaxFaces * 3 + 3) {
    *reason = "The glTF file is too large.";
    return false;
  }
  if (!out->resize(accessor.count)) {
    *reason = "Not enough memory to open the glTF file.";
    return false;
  }
  for (uint64_t e = 0; e < accessor.count; ++e) {
    double v = 0;
    if (!gltf.read_element(accessor, e, 0, &v) || !(v >= 0) || v > 4294967295.0) {
      *reason = "The glTF file has damaged indices.";
      return false;
    }
    const uint64_t iv = static_cast<uint64_t>(v);
    if (static_cast<double>(iv) != v) {
      *reason = "The glTF file has damaged indices.";
      return false;
    }
    (*out)[e] = static_cast<uint32_t>(iv);
  }
  return true;
}

// Adds an imported object with a name unique in the scene (the same ".001" suffix rule as Scene).
bool add_named_object(List<UniquePointer<Object3D>>* objects, UniquePointer<Object3D>&& owned) {
  if (!owned || objects->count() >= kMaxObjects) return false;
  Object3D* raw = owned.get();
  if (raw->name.empty() && !raw->name.assign(StringView("Object"))) return false;
  if (raw->name.size() > kMaxNameBytes) raw->name.truncate(kMaxNameBytes);
  for (uint32_t suffix = 0; suffix < 10000; ++suffix) {
    bool taken = false;
    for (uint64_t i = 0; i < objects->count(); ++i) {
      if ((*objects)[i]->name.equals(raw->name.view())) {
        taken = true;
        break;
      }
    }
    if (!taken) return objects->push_back(static_cast<UniquePointer<Object3D>&&>(owned));
    if (suffix == 9999) return false;
    StringView view = raw->name.view();
    uint64_t base_len = view.size();
    if (base_len > 4 && view[base_len - 4] == '.') {
      bool digits = true;
      for (uint64_t k = 1; k <= 3; ++k)
        if (view[base_len - k] < '0' || view[base_len - k] > '9') digits = false;
      if (digits) base_len -= 4;
    }
    if (!raw->name.assign(view.substr(0, base_len)) || !raw->name.push_back('.')) return false;
    const uint32_t next = suffix + 1;
    const char suffix_text[3] = {static_cast<char>('0' + (next / 100) % 10), static_cast<char>('0' + (next / 10) % 10),
                                 static_cast<char>('0' + next % 10)};
    if (!raw->name.append(StringView(suffix_text, 3))) return false;
  }
  return false;
}

bool material_color(const GltfFile& gltf, uint64_t material_index, uint32_t* out) {
  const JsonDoc& doc = gltf.doc;
  const uint64_t materials = doc.find(doc.root(), "materials");
  if (materials == kNoIndex || doc.node(materials).kind != kJsonArray || material_index >= doc.child_count(materials)) return false;
  const uint64_t material = doc.child(materials, material_index);
  if (doc.node(material).kind != kJsonObject) return false;
  uint64_t factor_index = kNoIndex;
  const uint64_t pbr = doc.find(material, "pbrMetallicRoughness");
  if (pbr != kNoIndex && doc.node(pbr).kind == kJsonObject) factor_index = doc.find(pbr, "baseColorFactor");
  if (factor_index == kNoIndex) {
    const uint64_t ext = doc.find(material, "extensions");
    if (ext != kNoIndex && doc.node(ext).kind == kJsonObject) {
      const uint64_t spec = doc.find(ext, "KHR_materials_pbrSpecularGlossiness");
      if (spec != kNoIndex && doc.node(spec).kind == kJsonObject) factor_index = doc.find(spec, "diffuseFactor");
    }
  }
  double rgba[4] = {1, 1, 1, 1};
  if (factor_index != kNoIndex) {
    if (!read_number_array(doc, factor_index, 4, rgba)) return false;
  }
  uint32_t channel[4];
  for (uint32_t i = 0; i < 4; ++i) channel[i] = static_cast<uint32_t>(clamp_d(rgba[i], 0.0, 1.0) * 255.0 + 0.5);
  *out = (channel[3] << 24) | (channel[0] << 16) | (channel[1] << 8) | channel[2];
  return true;
}

bool read_node_matrix(const JsonDoc& doc, uint64_t node_index, Mat4* out, StringView* reason) {
  const uint64_t matrix_index = doc.find(node_index, "matrix");
  if (matrix_index != kNoIndex) {
    double values[16];
    if (!read_number_array(doc, matrix_index, 16, values)) {
      *reason = "The glTF file has a damaged node transform.";
      return false;
    }
    for (uint32_t i = 0; i < 16; ++i) {
      if (!finite_float(values[i])) {
        *reason = "The glTF file has a damaged node transform.";
        return false;
      }
    }
    Mat4 m;
    for (uint32_t col = 0; col < 4; ++col)
      for (uint32_t row = 0; row < 4; ++row) m.m[row][col] = values[col * 4 + row];
    *out = m;
    return true;
  }
  double translation[3] = {0, 0, 0};
  double rotation[4] = {0, 0, 0, 1};
  double scale[3] = {1, 1, 1};
  const uint64_t t_index = doc.find(node_index, "translation");
  if (t_index != kNoIndex && !read_number_array(doc, t_index, 3, translation)) {
    *reason = "The glTF file has a damaged node transform.";
    return false;
  }
  const uint64_t r_index = doc.find(node_index, "rotation");
  if (r_index != kNoIndex) {
    const JsonNode& n = doc.node(r_index);
    if (n.kind != kJsonArray || n.edge_count != 4 || !read_number_array(doc, r_index, 4, rotation)) {
      *reason = "The glTF file has a damaged node transform.";
      return false;
    }
  }
  const uint64_t s_index = doc.find(node_index, "scale");
  if (s_index != kNoIndex && !read_number_array(doc, s_index, 3, scale)) {
    *reason = "The glTF file has a damaged node transform.";
    return false;
  }
  for (uint32_t i = 0; i < 3; ++i) {
    if (!finite_float(translation[i]) || !finite_float(scale[i])) {
      *reason = "The glTF file has a damaged node transform.";
      return false;
    }
  }
  for (uint32_t i = 0; i < 4; ++i) {
    if (!finite_float(rotation[i])) {
      *reason = "The glTF file has a damaged node transform.";
      return false;
    }
  }
  const double norm = rotation[0] * rotation[0] + rotation[1] * rotation[1] + rotation[2] * rotation[2] + rotation[3] * rotation[3];
  if (norm < 1e-12) {
    *reason = "The glTF file has a damaged node rotation.";
    return false;
  }
  const double inv = 1.0 / sqrt_d(norm);
  Quat q;
  q.x = rotation[0] * inv;
  q.y = rotation[1] * inv;
  q.z = rotation[2] * inv;
  q.w = rotation[3] * inv;
  *out = trs_matrix({static_cast<float>(translation[0]), static_cast<float>(translation[1]), static_cast<float>(translation[2])}, q,
                    {static_cast<float>(scale[0]), static_cast<float>(scale[1]), static_cast<float>(scale[2])});
  return true;
}

// --- Export ----------------------------------------------------------------------------------

bool append_json_number(String* out, double value) {
  if (!finite_d(value) || value > 1.0e12 || value < -1.0e12) value = 0;
  if (value < 0) {
    if (!out->push_back('-')) return false;
    value = -value;
  }
  const uint64_t scaled = static_cast<uint64_t>(value * 1000000.0 + 0.5);
  if (!out->append_uint(scaled / 1000000)) return false;
  if (!out->push_back('.')) return false;
  uint64_t frac = scaled % 1000000;
  char digits[6];
  for (int i = 5; i >= 0; --i) {
    digits[i] = static_cast<char>('0' + frac % 10);
    frac /= 10;
  }
  return out->append(StringView(digits, 6));
}

bool append_json_string(String* out, StringView text) {
  static constexpr char kHex[] = "0123456789ABCDEF";
  if (!out->push_back('"')) return false;
  for (char c : text) {
    const unsigned char uc = static_cast<unsigned char>(c);
    switch (c) {
      case '"':
        if (!out->append("\\\"")) return false;
        break;
      case '\\':
        if (!out->append("\\\\")) return false;
        break;
      case '\b':
        if (!out->append("\\b")) return false;
        break;
      case '\f':
        if (!out->append("\\f")) return false;
        break;
      case '\n':
        if (!out->append("\\n")) return false;
        break;
      case '\r':
        if (!out->append("\\r")) return false;
        break;
      case '\t':
        if (!out->append("\\t")) return false;
        break;
      default:
        if (uc < 0x20) {
          const char escape[6] = {'\\', 'u', '0', '0', kHex[uc >> 4], kHex[uc & 0xF]};
          if (!out->append(StringView(escape, 6))) return false;
        } else {
          if (!out->push_back(c)) return false;
        }
        break;
    }
  }
  return out->push_back('"');
}

bool append_u32_le(String* out, uint32_t value) {
  return out->push_back(static_cast<char>(value & 0xFF)) && out->push_back(static_cast<char>((value >> 8) & 0xFF)) &&
         out->push_back(static_cast<char>((value >> 16) & 0xFF)) && out->push_back(static_cast<char>((value >> 24) & 0xFF));
}

struct ExportEntry {
  uint64_t vertex_count = 0;
  uint64_t index_count = 0;
  uint64_t position_offset = 0;
  uint64_t index_offset = 0;
  bool has_mesh = false;
  float min_x = 0, min_y = 0, min_z = 0, max_x = 0, max_y = 0, max_z = 0;
};

// Builds the JSON text and binary buffer for both .gltf (embedded base64 URI) and .glb (no URI).
bool build_gltf(const Scene& scene, allocators::IAllocator& allocator, bool embed, String* json, String* bin, String* error) {
  if (!json || !bin) return fail(error, "Not enough memory to write the glTF file.");
  json->clear();
  bin->clear();
  const uint64_t object_count = scene.object_count();
  List<ExportEntry> entries(allocator);
  if (!entries.resize(object_count)) return fail(error, "Not enough memory to write the glTF file.");
  uint64_t mesh_count = 0;
  for (uint64_t i = 0; i < object_count; ++i) {
    const Object3D* object = scene.object(i);
    if (!object) continue;
    ExportEntry& e = entries[i];
    if (object->mesh.vertex_count() == 0 || object->mesh.face_count() == 0) continue;
    if (object->mesh.vertex_count() > kMaxVertices || object->mesh.face_count() > kMaxFaces)
      return fail(error, "The model is too large to write as glTF.");
    uint64_t triangles = 0;
    for (uint64_t f = 0; f < object->mesh.face_count(); ++f) triangles += object->mesh.faces()[f].count == 4 ? 2 : 1;
    e.vertex_count = object->mesh.vertex_count();
    e.index_count = triangles * 3;
    e.has_mesh = true;
    e.position_offset = bin->size();
    e.min_x = e.min_y = e.min_z = 0;
    e.max_x = e.max_y = e.max_z = 0;
    for (uint64_t v = 0; v < object->mesh.vertex_count(); ++v) {
      const Vec3& p = object->mesh.vertices()[v];
      if (!finite_d(p.x) || !finite_d(p.y) || !finite_d(p.z)) return fail(error, "The model has a value that glTF cannot hold.");
      if (v == 0) {
        e.min_x = e.max_x = p.x;
        e.min_y = e.max_y = p.y;
        e.min_z = e.max_z = p.z;
      } else {
        if (p.x < e.min_x) e.min_x = p.x;
        if (p.x > e.max_x) e.max_x = p.x;
        if (p.y < e.min_y) e.min_y = p.y;
        if (p.y > e.max_y) e.max_y = p.y;
        if (p.z < e.min_z) e.min_z = p.z;
        if (p.z > e.max_z) e.max_z = p.z;
      }
    }
    // Positions, aligned to 4 bytes.
    while (bin->size() % 4 != 0) {
      if (!bin->push_back('\0')) return fail(error, "Not enough memory to write the glTF file.");
    }
    e.position_offset = bin->size();
    for (uint64_t v = 0; v < object->mesh.vertex_count(); ++v) {
      const Vec3& p = object->mesh.vertices()[v];
      if (!format_detail::append_f32_le(bin, p.x) || !format_detail::append_f32_le(bin, p.y) || !format_detail::append_f32_le(bin, p.z))
        return fail(error, "Not enough memory to write the glTF file.");
    }
    while (bin->size() % 4 != 0) {
      if (!bin->push_back('\0')) return fail(error, "Not enough memory to write the glTF file.");
    }
    e.index_offset = bin->size();
    for (uint64_t f = 0; f < object->mesh.face_count(); ++f) {
      const Face& face = object->mesh.faces()[f];
      if (!append_u32_le(bin, face.a) || !append_u32_le(bin, face.b) || !append_u32_le(bin, face.c)) {
        return fail(error, "Not enough memory to write the glTF file.");
      }
      if (face.count == 4 && (!append_u32_le(bin, face.a) || !append_u32_le(bin, face.c) || !append_u32_le(bin, face.d))) {
        return fail(error, "Not enough memory to write the glTF file.");
      }
    }
    ++mesh_count;
  }
  const uint64_t bin_size = bin->size();

  String& t = *json;
  if (!t.append("{\"asset\":{\"version\":\"2.0\",\"generator\":\"TheoryCraftOS 3D Editor\"},\"scene\":0,\"scenes\":[{\"name\":\"Scene\",\"nodes\":["))
    return fail(error, "Not enough memory to write the glTF file.");
  bool first = true;
  for (uint64_t i = 0; i < object_count; ++i) {
    if (!first && !t.push_back(',')) return fail(error, "Not enough memory to write the glTF file.");
    first = false;
    if (!t.append_uint(i)) return fail(error, "Not enough memory to write the glTF file.");
  }
  if (!t.append("]}],\"nodes\":[")) return fail(error, "Not enough memory to write the glTF file.");
  uint64_t mesh_index = 0;
  for (uint64_t i = 0; i < object_count; ++i) {
    if (i != 0 && !t.push_back(',')) return fail(error, "Not enough memory to write the glTF file.");
    const Object3D* object = scene.object(i);
    if (!object) return fail(error, "The model changed while it was being written.");
    if (!t.append("{\"name\":")) return fail(error, "Not enough memory to write the glTF file.");
    if (!append_json_string(&t, object->name.view())) return fail(error, "Not enough memory to write the glTF file.");
    if (entries[i].has_mesh) {
      if (!t.append(",\"mesh\":")) return fail(error, "Not enough memory to write the glTF file.");
      if (!t.append_uint(mesh_index++)) return fail(error, "Not enough memory to write the glTF file.");
    }
    const Quat q = euler_to_quat(object->rotation.x, object->rotation.y, object->rotation.z);
    double qx = q.x, qy = q.y, qz = q.z, qw = q.w;
    if (qw < 0) {
      qx = -qx;
      qy = -qy;
      qz = -qz;
      qw = -qw;
    }
    if (!t.append(",\"translation\":[")) return fail(error, "Not enough memory to write the glTF file.");
    if (!append_json_number(&t, object->position.x) || !t.push_back(',') || !append_json_number(&t, object->position.y) || !t.push_back(',') ||
        !append_json_number(&t, object->position.z))
      return fail(error, "Not enough memory to write the glTF file.");
    if (!t.append("],\"rotation\":[")) return fail(error, "Not enough memory to write the glTF file.");
    if (!append_json_number(&t, qx) || !t.push_back(',') || !append_json_number(&t, qy) || !t.push_back(',') || !append_json_number(&t, qz) ||
        !t.push_back(',') || !append_json_number(&t, qw))
      return fail(error, "Not enough memory to write the glTF file.");
    if (!t.append("],\"scale\":[")) return fail(error, "Not enough memory to write the glTF file.");
    if (!append_json_number(&t, object->scale.x) || !t.push_back(',') || !append_json_number(&t, object->scale.y) || !t.push_back(',') ||
        !append_json_number(&t, object->scale.z))
      return fail(error, "Not enough memory to write the glTF file.");
    if (!t.append("]}")) return fail(error, "Not enough memory to write the glTF file.");
  }
  if (!t.append("],\"meshes\":[")) return fail(error, "Not enough memory to write the glTF file.");
  mesh_index = 0;
  for (uint64_t i = 0; i < object_count; ++i) {
    const Object3D* object = scene.object(i);
    if (!object || !entries[i].has_mesh) continue;
    if (mesh_index != 0 && !t.push_back(',')) return fail(error, "Not enough memory to write the glTF file.");
    if (!t.append("{\"name\":")) return fail(error, "Not enough memory to write the glTF file.");
    if (!append_json_string(&t, object->name.view())) return fail(error, "Not enough memory to write the glTF file.");
    if (!t.append(",\"primitives\":[{\"attributes\":{\"POSITION\":")) return fail(error, "Not enough memory to write the glTF file.");
    if (!t.append_uint(mesh_index * 2)) return fail(error, "Not enough memory to write the glTF file.");
    if (!t.append("},\"indices\":")) return fail(error, "Not enough memory to write the glTF file.");
    if (!t.append_uint(mesh_index * 2 + 1)) return fail(error, "Not enough memory to write the glTF file.");
    if (!t.append(",\"material\":")) return fail(error, "Not enough memory to write the glTF file.");
    if (!t.append_uint(mesh_index)) return fail(error, "Not enough memory to write the glTF file.");
    if (!t.append(",\"mode\":4}]}")) return fail(error, "Not enough memory to write the glTF file.");
    ++mesh_index;
  }
  if (!t.append("],\"materials\":[")) return fail(error, "Not enough memory to write the glTF file.");
  mesh_index = 0;
  for (uint64_t i = 0; i < object_count; ++i) {
    const Object3D* object = scene.object(i);
    if (!object || !entries[i].has_mesh) continue;
    if (mesh_index != 0 && !t.push_back(',')) return fail(error, "Not enough memory to write the glTF file.");
    const uint32_t color = object->color;
    const double r = static_cast<double>((color >> 16) & 0xFF) / 255.0;
    const double g = static_cast<double>((color >> 8) & 0xFF) / 255.0;
    const double b = static_cast<double>(color & 0xFF) / 255.0;
    const double a = static_cast<double>((color >> 24) & 0xFF) / 255.0;
    if (!t.append("{\"name\":")) return fail(error, "Not enough memory to write the glTF file.");
    if (!append_json_string(&t, object->name.view())) return fail(error, "Not enough memory to write the glTF file.");
    if (!t.append(",\"pbrMetallicRoughness\":{\"baseColorFactor\":[")) return fail(error, "Not enough memory to write the glTF file.");
    if (!append_json_number(&t, r) || !t.push_back(',') || !append_json_number(&t, g) || !t.push_back(',') || !append_json_number(&t, b) ||
        !t.push_back(',') || !append_json_number(&t, a))
      return fail(error, "Not enough memory to write the glTF file.");
    if (!t.append("],\"metallicFactor\":0.0,\"roughnessFactor\":0.8}}")) return fail(error, "Not enough memory to write the glTF file.");
    ++mesh_index;
  }
  if (!t.append("],\"accessors\":[")) return fail(error, "Not enough memory to write the glTF file.");
  mesh_index = 0;
  for (uint64_t i = 0; i < object_count; ++i) {
    if (!entries[i].has_mesh) continue;
    if (mesh_index != 0 && !t.push_back(',')) return fail(error, "Not enough memory to write the glTF file.");
    const ExportEntry& e = entries[i];
    if (!t.append("{\"bufferView\":")) return fail(error, "Not enough memory to write the glTF file.");
    if (!t.append_uint(mesh_index * 2)) return fail(error, "Not enough memory to write the glTF file.");
    if (!t.append(",\"componentType\":5126,\"count\":")) return fail(error, "Not enough memory to write the glTF file.");
    if (!t.append_uint(e.vertex_count)) return fail(error, "Not enough memory to write the glTF file.");
    if (!t.append(",\"type\":\"VEC3\",\"min\":[")) return fail(error, "Not enough memory to write the glTF file.");
    if (!append_json_number(&t, e.min_x) || !t.push_back(',') || !append_json_number(&t, e.min_y) || !t.push_back(',') ||
        !append_json_number(&t, e.min_z))
      return fail(error, "Not enough memory to write the glTF file.");
    if (!t.append("],\"max\":[")) return fail(error, "Not enough memory to write the glTF file.");
    if (!append_json_number(&t, e.max_x) || !t.push_back(',') || !append_json_number(&t, e.max_y) || !t.push_back(',') ||
        !append_json_number(&t, e.max_z))
      return fail(error, "Not enough memory to write the glTF file.");
    if (!t.append("]},{\"bufferView\":")) return fail(error, "Not enough memory to write the glTF file.");
    if (!t.append_uint(mesh_index * 2 + 1)) return fail(error, "Not enough memory to write the glTF file.");
    if (!t.append(",\"componentType\":5125,\"count\":")) return fail(error, "Not enough memory to write the glTF file.");
    if (!t.append_uint(e.index_count)) return fail(error, "Not enough memory to write the glTF file.");
    if (!t.append(",\"type\":\"SCALAR\"}")) return fail(error, "Not enough memory to write the glTF file.");
    ++mesh_index;
  }
  if (!t.append("],\"bufferViews\":[")) return fail(error, "Not enough memory to write the glTF file.");
  mesh_index = 0;
  for (uint64_t i = 0; i < object_count; ++i) {
    if (!entries[i].has_mesh) continue;
    if (mesh_index != 0 && !t.push_back(',')) return fail(error, "Not enough memory to write the glTF file.");
    const ExportEntry& e = entries[i];
    if (!t.append("{\"buffer\":0,\"byteOffset\":")) return fail(error, "Not enough memory to write the glTF file.");
    if (!t.append_uint(e.position_offset)) return fail(error, "Not enough memory to write the glTF file.");
    if (!t.append(",\"byteLength\":")) return fail(error, "Not enough memory to write the glTF file.");
    if (!t.append_uint(e.vertex_count * 12)) return fail(error, "Not enough memory to write the glTF file.");
    if (!t.append(",\"target\":34962},{\"buffer\":0,\"byteOffset\":")) return fail(error, "Not enough memory to write the glTF file.");
    if (!t.append_uint(e.index_offset)) return fail(error, "Not enough memory to write the glTF file.");
    if (!t.append(",\"byteLength\":")) return fail(error, "Not enough memory to write the glTF file.");
    if (!t.append_uint(e.index_count * 4)) return fail(error, "Not enough memory to write the glTF file.");
    if (!t.append(",\"target\":34963}")) return fail(error, "Not enough memory to write the glTF file.");
    ++mesh_index;
  }
  if (!t.append("],\"buffers\":[")) return fail(error, "Not enough memory to write the glTF file.");
  if (bin_size > 0) {
    if (!t.append("{\"byteLength\":")) return fail(error, "Not enough memory to write the glTF file.");
    if (!t.append_uint(bin_size)) return fail(error, "Not enough memory to write the glTF file.");
    if (embed) {
      if (!t.append(",\"uri\":\"data:application/octet-stream;base64,")) return fail(error, "Not enough memory to write the glTF file.");
      if (!base64_encode(string_bytes(*bin), &t)) return fail(error, "Not enough memory to write the glTF file.");
      if (!t.push_back('"')) return fail(error, "Not enough memory to write the glTF file.");
    }
    if (!t.push_back('}')) return fail(error, "Not enough memory to write the glTF file.");
  }
  if (!t.append("]}")) return fail(error, "Not enough memory to write the glTF file.");
  return true;
}

}  // namespace

bool Scene::export_gltf(String* out) const {
  if (!out) return false;
  String json(allocator_), bin(allocator_), error(allocator_);
  if (!build_gltf(*this, allocator_, true, &json, &bin, &error)) return false;
  return out->assign(json.view());
}

bool Scene::export_glb(String* out) const {
  if (!out) return false;
  String json(allocator_), bin(allocator_), error(allocator_);
  if (!build_gltf(*this, allocator_, false, &json, &bin, &error)) return false;
  while (json.size() % 4 != 0) {
    if (!json.push_back(' ')) return false;
  }
  while (bin.size() % 4 != 0) {
    if (!bin.push_back('\0')) return false;
  }
  String file(allocator_);
  const uint64_t total = 12 + 8 + json.size() + (bin.empty() ? 0 : 8 + bin.size());
  if (total > 0xFFFFFFFFull) return false;
  if (!file.append(StringView("glTF", 4))) return false;
  if (!append_u32_le(&file, 2) || !append_u32_le(&file, static_cast<uint32_t>(total))) return false;
  if (!append_u32_le(&file, static_cast<uint32_t>(json.size())) || !append_u32_le(&file, 0x4E4F534Au)) return false;
  if (!file.append(json.view())) return false;
  if (!bin.empty()) {
    if (!append_u32_le(&file, static_cast<uint32_t>(bin.size())) || !append_u32_le(&file, 0x004E4942u)) return false;
    if (!file.append(StringView(bin.data(), bin.size()))) return false;
  }
  return out->assign(StringView(file.data(), file.size()));
}

bool Scene::import_gltf(StringView data, String* error, ResourceLoader* loader) {
  StringView reason = "The glTF file is damaged.";
  StringView json_text;
  ConstByteView bin_chunk;
  bool have_glb = false;
  if (data.size() >= 4 && data.data()[0] == 'g' && data.data()[1] == 'l' && data.data()[2] == 'T' && data.data()[3] == 'F') {
    have_glb = true;
    if (!parse_glb(data, &json_text, &bin_chunk, &reason)) return fail(error, reason);
  } else {
    json_text = data;
  }
  JsonDoc doc(allocator_);
  if (!doc.parse(json_text, &reason)) return fail(error, reason);
  if (doc.node(doc.root()).kind != kJsonObject) return fail(error, "This is not a glTF file.");
  const uint64_t asset = doc.find(doc.root(), "asset");
  if (asset == kNoIndex || doc.node(asset).kind != kJsonObject) return fail(error, "This is not a glTF file.");
  const uint64_t version_index = doc.find(asset, "version");
  if (version_index == kNoIndex || doc.node(version_index).kind != kJsonString || !doc.string_of(version_index).starts_with("2."))
    return fail(error, "The glTF file is a version this editor cannot read.");

  GltfFile gltf(allocator_, doc);
  if (!load_buffers(&gltf, bin_chunk, have_glb, loader, &reason)) return fail(error, reason);
  if (!load_views(&gltf, &reason)) return fail(error, reason);
  if (!load_accessors(&gltf, &reason)) return fail(error, reason);

  const uint64_t nodes_index = doc.find(doc.root(), "nodes");
  if (nodes_index == kNoIndex) return fail(error, "The glTF file has no mesh in it.");
  if (doc.node(nodes_index).kind != kJsonArray) return fail(error, "The glTF file is damaged.");
  const uint64_t node_count = doc.child_count(nodes_index);
  if (node_count > kMaxNodes) return fail(error, "The glTF file has too many nodes.");

  List<UniquePointer<Object3D>> fresh(allocator_);
  List<uint8_t> state(allocator_);
  if (!state.resize(node_count)) return fail(error, "Not enough memory to open the glTF file.");

  // Returns false on error, with `reason` set.
  struct Traverser {
    Scene* scene;
    GltfFile* gltf;
    const JsonDoc* doc;
    List<UniquePointer<Object3D>>* fresh;
    List<uint8_t>* state;
    uint64_t nodes_index;
    uint64_t node_count;
    uint64_t traversed = 0;
    StringView reason = "The glTF file is damaged.";

    bool import_mesh(uint64_t node_ordinal, const Mat4& world, uint64_t mesh_index) {
      const JsonDoc& d = *doc;
      const uint64_t meshes = d.find(d.root(), "meshes");
      if (meshes == kNoIndex || d.node(meshes).kind != kJsonArray || mesh_index >= d.child_count(meshes)) {
        reason = "The glTF file is damaged.";
        return false;
      }
      const uint64_t mesh_node = d.child(meshes, mesh_index);
      if (d.node(mesh_node).kind != kJsonObject) {
        reason = "The glTF file is damaged.";
        return false;
      }
      const uint64_t node_node = d.child(nodes_index, node_ordinal);
      String name(gltf->allocator);
      const uint64_t node_name = d.find(node_node, "name");
      if (node_name != kNoIndex && d.node(node_name).kind == kJsonString) {
        if (!name.assign(d.string_of(node_name))) {
          reason = "Not enough memory to open the glTF file.";
          return false;
        }
      }
      if (name.empty()) {
        const uint64_t mesh_name = d.find(mesh_node, "name");
        if (mesh_name != kNoIndex && d.node(mesh_name).kind == kJsonString) {
          if (!name.assign(d.string_of(mesh_name))) {
            reason = "Not enough memory to open the glTF file.";
            return false;
          }
        }
      }
      UniquePointer<Object3D> owned = UniquePointer<Object3D>::make(gltf->allocator, gltf->allocator);
      if (!owned) {
        reason = "Not enough memory to open the glTF file.";
        return false;
      }
      Object3D& o = *owned;
      if (!name.empty() && !o.name.assign(name.view())) {
        reason = "Not enough memory to open the glTF file.";
        return false;
      }
      if (!decompose_matrix(world, &o.position, &o.rotation, &o.scale)) {
        reason = "The glTF file has a damaged node transform.";
        return false;
      }
      o.color = Scene::palette_color(fresh->count());
      bool have_color = false;
      const uint64_t primitives_index = d.find(mesh_node, "primitives");
      if (primitives_index == kNoIndex || d.node(primitives_index).kind != kJsonArray || d.child_count(primitives_index) == 0) {
        reason = "The glTF file is damaged.";
        return false;
      }
      const uint64_t primitive_count = d.child_count(primitives_index);
      for (uint64_t p = 0; p < primitive_count; ++p) {
        const uint64_t primitive = d.child(primitives_index, p);
        if (d.node(primitive).kind != kJsonObject) {
          reason = "The glTF file is damaged.";
          return false;
        }
        uint64_t mode = 4;
        const uint64_t mode_index = d.find(primitive, "mode");
        if (mode_index != kNoIndex && (!json_uint(d, mode_index, &mode) || mode > 6)) {
          reason = "The glTF file has a damaged primitive.";
          return false;
        }
        if (mode != 4 && mode != 5 && mode != 6) {
          reason = "The glTF file has primitives that are not triangles, so the editor cannot open it.";
          return false;
        }
        const uint64_t attributes = d.find(primitive, "attributes");
        if (attributes == kNoIndex || d.node(attributes).kind != kJsonObject) {
          reason = "The glTF file is damaged.";
          return false;
        }
        uint64_t position_accessor = 0;
        if (!json_required_uint(d, attributes, "POSITION", &position_accessor) || position_accessor >= gltf->accessors.count()) {
          reason = "The glTF file has a damaged primitive.";
          return false;
        }
            List<float> positions(gltf->allocator);
        if (!read_positions(*gltf, gltf->accessors[position_accessor], &positions, &reason)) return false;
        const uint64_t vertex_count = positions.count() / 3;
        if (vertex_count > kMaxVertices || o.mesh.vertex_count() + vertex_count > kMaxVertices) {
          reason = "The glTF file is too large.";
          return false;
        }
        const uint64_t base_vertex = o.mesh.vertex_count();
        for (uint64_t v = 0; v < vertex_count; ++v) {
          if (!o.mesh.add_vertex({positions[v * 3], positions[v * 3 + 1], positions[v * 3 + 2]})) {
            reason = o.mesh.vertex_count() >= kMaxVertices ? StringView("The glTF file is too large.")
                                                           : StringView("Not enough memory to open the glTF file.");
            return false;
          }
        }
        List<uint32_t> indices(gltf->allocator);
        const uint64_t indices_accessor = d.find(primitive, "indices");
        if (indices_accessor != kNoIndex) {
          uint64_t idx = 0;
          if (!json_uint(d, indices_accessor, &idx) || idx >= gltf->accessors.count()) {
            reason = "The glTF file has damaged indices.";
            return false;
          }
          if (!read_indices(*gltf, gltf->accessors[idx], kMaxFaces * 3 + 3, &indices, &reason)) return false;
          for (uint64_t i = 0; i < indices.count(); ++i) {
            if (indices[i] >= vertex_count) {
              reason = "The glTF file refers to vertices that are not there.";
              return false;
            }
          }
        } else {
          if (vertex_count > kMaxFaces * 3 + 3) {
            reason = "The glTF file is too large.";
            return false;
          }
          if (!indices.resize(vertex_count)) {
            reason = "Not enough memory to open the glTF file.";
            return false;
          }
          for (uint64_t i = 0; i < vertex_count; ++i) indices[i] = static_cast<uint32_t>(i);
        }
        uint64_t tri_count = 0;
        if (mode == 4) {
          if (indices.count() % 3 != 0) {
            reason = "The glTF file has a damaged triangle list.";
            return false;
          }
          tri_count = indices.count() / 3;
        } else {
          if (indices.count() < 3) {
            tri_count = 0;
          } else {
            tri_count = indices.count() - 2;
          }
        }
        if (tri_count > kMaxFaces || o.mesh.face_count() + tri_count > kMaxFaces) {
          reason = "The glTF file is too large.";
          return false;
        }
        for (uint64_t t = 0; t < tri_count; ++t) {
          uint32_t a = 0, b = 0, c = 0;
          if (mode == 4) {
            a = indices[t * 3], b = indices[t * 3 + 1], c = indices[t * 3 + 2];
          } else if (mode == 5) {
            if (t % 2 == 0) {
              a = indices[t], b = indices[t + 1], c = indices[t + 2];
            } else {
              a = indices[t + 1], b = indices[t], c = indices[t + 2];
            }
          } else {
            a = indices[0], b = indices[t + 1], c = indices[t + 2];
          }
          if (!o.mesh.add_triangle(static_cast<uint32_t>(base_vertex + a), static_cast<uint32_t>(base_vertex + b),
                                   static_cast<uint32_t>(base_vertex + c))) {
            reason = o.mesh.face_count() >= kMaxFaces ? StringView("The glTF file is too large.")
                                                      : StringView("Not enough memory to open the glTF file.");
            return false;
          }
        }
        if (!have_color) {
          const uint64_t material_index = d.find(primitive, "material");
          if (material_index != kNoIndex) {
            uint64_t material = 0;
            if (!json_uint(d, material_index, &material)) {
              reason = "The glTF file is damaged.";
              return false;
            }
            uint32_t color = 0;
            const uint64_t materials = d.find(d.root(), "materials");
            if (materials == kNoIndex || d.node(materials).kind != kJsonArray || material >= d.child_count(materials)) {
              reason = "The glTF file is damaged.";
              return false;
            }
            if (!material_color(*gltf, material, &color)) {
              reason = "The glTF file has a damaged material.";
              return false;
            }
            o.color = color;
            have_color = true;
          }
        }
      }
      if (o.mesh.vertex_count() == 0 || o.mesh.face_count() == 0) {
        reason = "The glTF file has an empty mesh.";
        return false;
      }
      if (fresh->count() >= kMaxObjects) {
        reason = "The glTF file has too many objects.";
        return false;
      }
      if (!add_named_object(fresh, static_cast<UniquePointer<Object3D>&&>(owned))) {
        reason = "Not enough memory to open the glTF file.";
        return false;
      }
      return true;
    }

    bool visit(uint64_t node_ordinal, const Mat4& parent, uint64_t depth) {
      if (depth > 128 || ++traversed > kMaxNodes * 4) {
        reason = "The glTF file has a damaged node hierarchy.";
        return false;
      }
      if (node_ordinal >= node_count) {
        reason = "The glTF file is damaged.";
        return false;
      }
      if ((*state)[node_ordinal] == 1) {
        reason = "The glTF file has a node hierarchy that loops.";
        return false;
      }
      if ((*state)[node_ordinal] == 2) return true;   // already imported (a shared node is placed once)
      (*state)[node_ordinal] = 1;
      const uint64_t node_node = doc->child(nodes_index, node_ordinal);
      if (doc->node(node_node).kind != kJsonObject) {
        reason = "The glTF file is damaged.";
        return false;
      }
      Mat4 local;
      if (!read_node_matrix(*doc, node_node, &local, &reason)) return false;
      const Mat4 world = mat_mul(parent, local);
      const uint64_t mesh_index = doc->find(node_node, "mesh");
      if (mesh_index != kNoIndex) {
        uint64_t mesh = 0;
        if (!json_uint(*doc, mesh_index, &mesh) || !import_mesh(node_ordinal, world, mesh)) return false;
      }
      const uint64_t children_index = doc->find(node_node, "children");
      if (children_index != kNoIndex) {
        if (doc->node(children_index).kind != kJsonArray) {
          reason = "The glTF file is damaged.";
          return false;
        }
        const uint64_t child_count = doc->child_count(children_index);
        for (uint64_t i = 0; i < child_count; ++i) {
          uint64_t child = 0;
          if (!json_uint(*doc, doc->child(children_index, i), &child) || child >= node_count) {
            reason = "The glTF file is damaged.";
            return false;
          }
          if (!visit(child, world, depth + 1)) return false;
        }
      }
      (*state)[node_ordinal] = 2;
      return true;
    }
  };

  Traverser trav;
  trav.scene = this;
  trav.gltf = &gltf;
  trav.doc = &doc;
  trav.fresh = &fresh;
  trav.state = &state;
  trav.nodes_index = nodes_index;
  trav.node_count = node_count;

  List<uint64_t> roots(allocator_);
  const uint64_t scenes_index = doc.find(doc.root(), "scenes");
  if (scenes_index != kNoIndex) {
    if (doc.node(scenes_index).kind != kJsonArray) return fail(error, "The glTF file is damaged.");
    const uint64_t scene_count = doc.child_count(scenes_index);
    if (scene_count > 0) {
      uint64_t scene_index = 0;
      const uint64_t scene_field = doc.find(doc.root(), "scene");
      if (scene_field != kNoIndex && !json_uint(doc, scene_field, &scene_index)) return fail(error, "The glTF file is damaged.");
      if (scene_index >= scene_count) return fail(error, "The glTF file is damaged.");
      const uint64_t scene_node = doc.child(scenes_index, scene_index);
      if (doc.node(scene_node).kind != kJsonObject) return fail(error, "The glTF file is damaged.");
      const uint64_t scene_roots = doc.find(scene_node, "nodes");
      if (scene_roots != kNoIndex) {
        if (doc.node(scene_roots).kind != kJsonArray) return fail(error, "The glTF file is damaged.");
        const uint64_t count = doc.child_count(scene_roots);
        for (uint64_t i = 0; i < count; ++i) {
          uint64_t root = 0;
          if (!json_uint(doc, doc.child(scene_roots, i), &root) || root >= node_count) return fail(error, "The glTF file is damaged.");
          if (!roots.push_back(root)) return fail(error, "Not enough memory to open the glTF file.");
        }
      }
    }
  }
  if (roots.empty()) {
    // No scene: the root nodes are the ones no other node lists as a child.
    List<uint8_t> is_child(allocator_);
    if (!is_child.resize(node_count)) return fail(error, "Not enough memory to open the glTF file.");
    for (uint64_t i = 0; i < node_count; ++i) {
      const uint64_t node_node = doc.child(nodes_index, i);
      if (doc.node(node_node).kind != kJsonObject) continue;
      const uint64_t children = doc.find(node_node, "children");
      if (children == kNoIndex || doc.node(children).kind != kJsonArray) continue;
      for (uint64_t c = 0; c < doc.child_count(children); ++c) {
        uint64_t child = 0;
        if (json_uint(doc, doc.child(children, c), &child) && child < node_count) is_child[child] = 1;
      }
    }
    for (uint64_t i = 0; i < node_count; ++i) {
      if (!is_child[i] && !roots.push_back(i)) return fail(error, "Not enough memory to open the glTF file.");
    }
    if (roots.empty()) {
      for (uint64_t i = 0; i < node_count; ++i) {
        if (!roots.push_back(i)) return fail(error, "Not enough memory to open the glTF file.");
      }
    }
  }
  Mat4 identity;
  for (uint64_t i = 0; i < roots.count(); ++i) {
    if (!trav.visit(roots[i], identity, 0)) return fail(error, trav.reason);
  }
  if (fresh.empty()) return fail(error, "The glTF file has no mesh in it.");
  if (!install(&fresh, 0, false)) return fail(error, "Not enough memory to open the glTF file.");
  return true;
}

}  // namespace model3d
