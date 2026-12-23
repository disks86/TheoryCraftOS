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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaMidgardAsm.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaBits.hpp"

namespace hardware::mali_isa::midgard {

namespace {

constexpr uint32_t kMaxLine = 256;
constexpr uint32_t kMaxTokens = 32;

constexpr const char* kUnitNames[kAluUnits] = {"vmul", "sadd", "vadd", "smul", "vlut"};
constexpr const char* kExpandNames[8] = {"", "rlo", "rhi", "swap", "xlo", "xhi", "xlos", "xhis"};
constexpr const char* kLanes = "xyzw";

// ---- the key=value fields of load/store and texture words

enum class FieldKind : uint8_t { Number, Hex, Signed, Swizzle };

struct FieldSpec {
  const char* key;
  FieldKind kind;
  uint8_t width;   // bits of the field (Signed: two's complement)
};

constexpr FieldSpec kLoadStoreFields[] = {
    {"mask", FieldKind::Hex, 4},     {"swz", FieldKind::Swizzle, 8}, {"acomp", FieldKind::Number, 2}, {"areg", FieldKind::Number, 3},
    {"bt", FieldKind::Number, 1},    {"ifmt", FieldKind::Number, 2}, {"icomp", FieldKind::Number, 2}, {"ireg", FieldKind::Number, 3},
    {"shift", FieldKind::Number, 4}, {"off", FieldKind::Signed, 18},
};
constexpr uint32_t kLoadStoreFieldCount = sizeof(kLoadStoreFields) / sizeof(kLoadStoreFields[0]);

int64_t load_store_field(const LoadStoreWord& w, uint32_t i) {
  switch (i) {
    case 0: return w.mask;
    case 1: return w.swizzle;
    case 2: return w.arg_comp;
    case 3: return w.arg_reg;
    case 4: return w.bitsize_toggle ? 1 : 0;
    case 5: return w.index_format;
    case 6: return w.index_comp;
    case 7: return w.index_reg;
    case 8: return w.index_shift;
    default: return w.signed_offset;
  }
}

void set_load_store_field(LoadStoreWord& w, uint32_t i, int64_t v) {
  const uint8_t b = static_cast<uint8_t>(v);
  switch (i) {
    case 0: w.mask = b; break;
    case 1: w.swizzle = b; break;
    case 2: w.arg_comp = b; break;
    case 3: w.arg_reg = b; break;
    case 4: w.bitsize_toggle = v != 0; break;
    case 5: w.index_format = b; break;
    case 6: w.index_comp = b; break;
    case 7: w.index_reg = b; break;
    case 8: w.index_shift = b; break;
    default: w.signed_offset = static_cast<int32_t>(v); break;
  }
}

constexpr FieldSpec kTextureFields[] = {
    {"mode", FieldKind::Number, 4},  {"exec", FieldKind::Number, 2},    {"fmt", FieldKind::Number, 2},      {"sreg", FieldKind::Number, 1},
    {"treg", FieldKind::Number, 1},  {"lreg", FieldKind::Number, 1},    {"oreg", FieldKind::Number, 1},     {"infull", FieldKind::Number, 1},
    {"insel", FieldKind::Number, 1}, {"inup", FieldKind::Number, 1},    {"inswz", FieldKind::Swizzle, 8},   {"unk35", FieldKind::Number, 2},
    {"outfull", FieldKind::Number, 1}, {"stype", FieldKind::Number, 2}, {"outsel", FieldKind::Number, 1},   {"outup", FieldKind::Number, 1},
    {"mask", FieldKind::Hex, 4},     {"omod", FieldKind::Number, 2},    {"swz", FieldKind::Swizzle, 8},     {"ooo", FieldKind::Number, 4},
    {"unk60", FieldKind::Hex, 8},    {"off", FieldKind::Hex, 12},       {"bias", FieldKind::Hex, 8},        {"biasint", FieldKind::Signed, 8},
    {"sampler", FieldKind::Hex, 16}, {"texture", FieldKind::Hex, 16},
};
constexpr uint32_t kTextureFieldCount = sizeof(kTextureFields) / sizeof(kTextureFields[0]);

int64_t texture_field(const TextureWord& w, uint32_t i) {
  switch (i) {
    case 0: return w.mode;
    case 1: return w.exec;
    case 2: return w.format;
    case 3: return w.sampler_register;
    case 4: return w.texture_register;
    case 5: return w.lod_register;
    case 6: return w.offset_register;
    case 7: return w.in_reg_full;
    case 8: return w.in_reg_select;
    case 9: return w.in_reg_upper;
    case 10: return w.in_reg_swizzle;
    case 11: return w.unknown_35;
    case 12: return w.out_full;
    case 13: return w.sampler_type;
    case 14: return w.out_reg_select;
    case 15: return w.out_upper;
    case 16: return w.mask;
    case 17: return w.outmod;
    case 18: return w.swizzle;
    case 19: return w.out_of_order;
    case 20: return w.unknown_60;
    case 21: return w.offset;
    case 22: return w.bias;
    case 23: return w.bias_int;
    case 24: return w.sampler_handle;
    default: return w.texture_handle;
  }
}

void set_texture_field(TextureWord& w, uint32_t i, int64_t v) {
  const uint8_t b = static_cast<uint8_t>(v);
  const bool f = v != 0;
  switch (i) {
    case 0: w.mode = b; break;
    case 1: w.exec = b; break;
    case 2: w.format = b; break;
    case 3: w.sampler_register = f; break;
    case 4: w.texture_register = f; break;
    case 5: w.lod_register = f; break;
    case 6: w.offset_register = f; break;
    case 7: w.in_reg_full = f; break;
    case 8: w.in_reg_select = f; break;
    case 9: w.in_reg_upper = f; break;
    case 10: w.in_reg_swizzle = b; break;
    case 11: w.unknown_35 = b; break;
    case 12: w.out_full = f; break;
    case 13: w.sampler_type = b; break;
    case 14: w.out_reg_select = f; break;
    case 15: w.out_upper = f; break;
    case 16: w.mask = b; break;
    case 17: w.outmod = b; break;
    case 18: w.swizzle = b; break;
    case 19: w.out_of_order = b; break;
    case 20: w.unknown_60 = b; break;
    case 21: w.offset = static_cast<uint16_t>(v); break;
    case 22: w.bias = b; break;
    case 23: w.bias_int = static_cast<int8_t>(v); break;
    case 24: w.sampler_handle = static_cast<uint16_t>(v); break;
    default: w.texture_handle = static_cast<uint16_t>(v); break;
  }
}

// ---- writing

void put_swizzle(TextWriter& out, uint8_t swizzle) {
  for (uint32_t i = 0; i < 4; ++i) out.put(kLanes[(swizzle >> (2 * i)) & 3]);
}

void put_field(TextWriter& out, const FieldSpec& spec, int64_t value) {
  out.put(' ');
  out.put(spec.key);
  out.put('=');
  switch (spec.kind) {
    case FieldKind::Number: out.put_unsigned(static_cast<uint64_t>(value)); break;
    case FieldKind::Hex: out.put_unsigned(static_cast<uint64_t>(value), true); break;
    case FieldKind::Signed: out.put_signed(value); break;
    case FieldKind::Swizzle: put_swizzle(out, static_cast<uint8_t>(value)); break;
  }
}

void put_register(TextWriter& out, uint32_t reg) {
  out.put('r');
  out.put_unsigned(reg);
}

void put_vector_source(TextWriter& out, uint8_t reg, uint16_t bits) {
  const VectorSource s = unpack_vector_source(bits);
  put_register(out, reg);
  if (s.swizzle != kIdentitySwizzle) {
    out.put('.');
    put_swizzle(out, s.swizzle);
  }
  if (s.mod != 0) {
    out.put(":m");
    out.put_unsigned(s.mod);
  }
  if (s.expand != 0) {
    out.put(':');
    out.put(kExpandNames[s.expand & 7]);
  }
}

void put_scalar_component(TextWriter& out, bool full, uint8_t component) {
  out.put('.');
  if (full) {
    out.put(kLanes[(component >> 1) & 3]);
  } else {
    out.put('h');
    out.put_unsigned(component);
  }
}

void put_scalar_source(TextWriter& out, uint8_t reg, uint8_t bits) {
  const ScalarSource s = unpack_scalar_source(bits).value_or(ScalarSource{});
  put_register(out, reg);
  put_scalar_component(out, s.full, s.component);
  if (s.mod != 0) {
    out.put(":m");
    out.put_unsigned(s.mod);
  }
}

void put_alu_unit(TextWriter& out, const AluBundle& b, uint32_t u) {
  const RegisterWord& r = b.regs[u];
  out.put("  ");
  out.put(kUnitNames[u]);
  out.put(' ');
  if (is_vector_unit(u)) {
    const VectorAlu& a = b.vector[u];
    const AluOpcode* op = find_alu(a.op);
    out.put(op != nullptr ? op->name : "?");
    out.put('.');
    out.put_unsigned(8u << a.reg_mode);
    out.put(' ');
    put_register(out, r.out_reg);
    out.put(", ");
    put_vector_source(out, r.src1_reg, a.src1);
    out.put(", ");
    if (r.src2_imm) {
      out.put('#');
      out.put_unsigned(vector_immediate(r.src2_reg, a.src2), true);
      if ((a.src2 & 3) != 0) {
        out.put(":m");
        out.put_unsigned(a.src2 & 3u);
      }
    } else {
      put_vector_source(out, r.src2_reg, a.src2);
    }
    if (a.mask != 0xFF) {
      out.put(" mask=");
      out.put_unsigned(a.mask, true);
    }
    if (a.shrink_mode != shrink::kNone) out.put(a.shrink_mode == shrink::kLower ? " shrink=lo" : " shrink=hi");
    if (a.outmod != 0) {
      out.put(" omod=");
      out.put_unsigned(a.outmod);
    }
  } else {
    const ScalarAlu& a = b.scalar[u];
    const AluOpcode* op = find_alu(a.op);
    out.put(op != nullptr ? op->name : "?");
    out.put(' ');
    put_register(out, r.out_reg);
    put_scalar_component(out, a.output_full, a.output_component);
    out.put(", ");
    put_scalar_source(out, r.src1_reg, a.src1);
    out.put(", ");
    if (r.src2_imm) {
      out.put('#');
      out.put_unsigned(scalar_immediate(r.src2_reg, a.src2), true);
    } else {
      put_scalar_source(out, r.src2_reg, static_cast<uint8_t>(a.src2));
    }
    if (a.outmod != 0) {
      out.put(" omod=");
      out.put_unsigned(a.outmod);
    }
  }
  out.put('\n');
}

const char* branch_op_name(uint8_t op) {
  switch (op) {
    case branch_op::kUnconditional: return "jump";
    case branch_op::kConditional: return "cond";
    case branch_op::kDiscard: return "discard";
    case branch_op::kTileWait: return "tilewait";
    case branch_op::kWriteout: return "writeout";
    default: return "?";
  }
}

constexpr const char* kCondNames[4] = {"write0", "false", "true", "always"};

// `label`: the label number of the target, or -1 for a raw target.
void put_branch(TextWriter& out, const Branch& br, int64_t label) {
  out.put(br.extended ? "  branch.ext " : "  branch ");
  out.put(branch_op_name(br.op));
  if (label >= 0) {
    out.put(" @L");
    out.put_unsigned(static_cast<uint64_t>(label));
  } else {
    out.put(" tag=");
    out.put_unsigned(br.dest_tag);
    out.put(" off=");
    out.put_signed(br.offset);
  }
  if (br.extended) {
    out.put(" cond=");
    out.put_unsigned(br.cond, true);
  } else if (br.op != branch_op::kUnconditional) {
    out.put(" cond=");
    out.put(kCondNames[br.cond & 3]);
  }
  if (br.call_mode == call_mode::kCall) out.put(" call=call");
  if (br.call_mode == call_mode::kReturn) out.put(" call=return");
  out.put('\n');
}

void put_bundle(TextWriter& out, const Bundle& b, int64_t label) {
  switch (b.kind) {
    case BundleKind::Alu: {
      const AluBundle& a = b.alu;
      out.put(a.writeout ? "alu.wo\n" : "alu\n");
      for (uint32_t u = 0; u < kAluUnits; ++u) {
        if (a.present[u]) put_alu_unit(out, a, u);
      }
      if (a.has_branch) put_branch(out, a.branch, label);
      if (a.has_constants) {
        out.put("  k");
        for (uint32_t k : a.constants) {
          out.put(' ');
          out.put_unsigned(k, true);
        }
        out.put('\n');
      }
      return;
    }
    case BundleKind::LoadStore: {
      out.put("ldst\n");
      for (const LoadStoreWord& w : b.load_store.words) {
        const LoadStoreOpcode* op = find_load_store(w.op);
        out.put("  ");
        out.put(op != nullptr ? op->name : "?");
        const LoadStoreWord none;
        if (w.reg != 0) {
          out.put(' ');
          put_register(out, w.reg);
        }
        for (uint32_t i = 0; i < kLoadStoreFieldCount; ++i) {
          const int64_t v = load_store_field(w, i);
          if (v != load_store_field(none, i)) put_field(out, kLoadStoreFields[i], v);
        }
        out.put('\n');
      }
      return;
    }
    case BundleKind::Texture: {
      const TextureWord& w = b.texture;
      out.put(w.tag == 2 ? "tex.vt\n" : w.tag == 4 ? "tex.bar\n" : "tex\n");
      const TextureOpcode* op = find_texture(w.op);
      out.put("  ");
      out.put(op != nullptr ? op->name : "?");
      const TextureWord none;
      for (uint32_t i = 0; i < kTextureFieldCount; ++i) {
        const int64_t v = texture_field(w, i);
        if (v != texture_field(none, i)) put_field(out, kTextureFields[i], v);
      }
      out.put('\n');
      return;
    }
  }
}

// Quadwords of a bundle; 0 when it does not fit.
uint32_t bundle_quadwords(const Bundle& b) {
  if (b.kind != BundleKind::Alu) return 1;
  return alu_quadwords(b.alu).value_or(0);
}

// The bundle whose start is `quadword`, or -1.
int64_t bundle_at(ArrayView<const uint32_t> starts, int64_t quadword) {
  for (uint64_t i = 0; i < starts.size(); ++i) {
    if (starts[i] == quadword) return static_cast<int64_t>(i);
  }
  return -1;
}

bool labelled_branch(const Bundle& b) {
  return b.kind == BundleKind::Alu && b.alu.has_branch && (b.alu.branch.op == branch_op::kUnconditional || b.alu.branch.op == branch_op::kConditional);
}

// ---- reading

bool is_space(char c) { return c == ' ' || c == '\t' || c == '\r'; }

StringView trim(StringView text) {
  uint64_t a = 0, b = text.size();
  while (a < b && is_space(text[a])) ++a;
  while (b > a && is_space(text[b - 1])) --b;
  return text.substr(a, b - a);
}

bool is_identifier(StringView name) {
  if (name.empty()) return false;
  for (uint64_t i = 0; i < name.size(); ++i) {
    const char c = name[i];
    const bool letter = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
    const bool digit = c >= '0' && c <= '9';
    if (!(letter || (digit && i > 0))) return false;
  }
  return true;
}

bool parse_number(StringView text, int64_t* out) {
  bool negative = false;
  if (text.starts_with('-')) {
    negative = true;
    text = text.substr(1);
  }
  if (text.empty()) return false;
  uint64_t base = 10;
  if (text.size() > 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X')) {
    base = 16;
    text = text.substr(2);
  }
  uint64_t value = 0;
  for (const char c : text) {
    uint64_t d = 0;
    if (c >= '0' && c <= '9') {
      d = static_cast<uint64_t>(c - '0');
    } else if (base == 16 && c >= 'a' && c <= 'f') {
      d = static_cast<uint64_t>(c - 'a' + 10);
    } else if (base == 16 && c >= 'A' && c <= 'F') {
      d = static_cast<uint64_t>(c - 'A' + 10);
    } else {
      return false;
    }
    if (value > (uint64_t{1} << 40)) return false;   // far beyond any field
    value = value * base + d;
  }
  *out = negative ? -static_cast<int64_t>(value) : static_cast<int64_t>(value);
  return true;
}

bool parse_swizzle(StringView text, uint8_t* out) {
  if (text.size() != 4) return false;
  uint32_t v = 0;
  for (uint32_t i = 0; i < 4; ++i) {
    const char c = text[i];
    const uint32_t lane = c == 'x' ? 0 : c == 'y' ? 1 : c == 'z' ? 2 : c == 'w' ? 3 : 4;
    if (lane > 3) return false;
    v |= lane << (2 * i);
  }
  *out = static_cast<uint8_t>(v);
  return true;
}

bool parse_register(StringView text, uint8_t* out) {
  int64_t n = 0;
  if (text.size() < 2 || text[0] != 'r' || !parse_number(text.substr(1), &n) || n < 0 || n > 31 || text[1] == '-') return false;
  *out = static_cast<uint8_t>(n);
  return true;
}

// Splits at ':' into the base and up to three suffixes.
uint32_t split_suffixes(StringView text, StringView* parts, uint32_t capacity) {
  uint32_t n = 0;
  uint64_t start = 0;
  for (uint64_t i = 0; i <= text.size(); ++i) {
    if (i == text.size() || text[i] == ':') {
      if (n == capacity) return capacity + 1;
      parts[n++] = text.substr(start, i - start);
      start = i + 1;
    }
  }
  return n;
}

bool parse_mod(StringView text, uint8_t* mod) {
  int64_t v = 0;
  if (text.size() < 2 || text[0] != 'm' || !parse_number(text.substr(1), &v) || v < 0 || v > 3) return false;
  *mod = static_cast<uint8_t>(v);
  return true;
}

// A vector source: r<n>[.swz][:m<mod>][:<expand>]; with `immediate` allowed, #<imm>[:m<mod>].
bool parse_vector_source(StringView text, bool immediate_allowed, uint8_t* reg, uint16_t* bits, bool* immediate) {
  StringView parts[4];
  const uint32_t n = split_suffixes(text, parts, 3);
  if (n == 0 || n > 3) return false;
  uint8_t mod = 0, expand = 0;
  bool seen_mod = false, seen_expand = false;
  for (uint32_t i = 1; i < n; ++i) {
    if (!seen_mod && parse_mod(parts[i], &mod)) {
      seen_mod = true;
      continue;
    }
    bool found = false;
    for (uint8_t e = 1; e < 8 && !seen_expand; ++e) {
      if (parts[i] == kExpandNames[e]) {
        expand = e;
        found = true;
      }
    }
    if (!found) return false;
    seen_expand = true;
  }
  const StringView base = parts[0];
  if (base.starts_with('#')) {
    int64_t imm = 0;
    if (!immediate_allowed || seen_expand || !parse_number(base.substr(1), &imm) || imm < 0 || imm > 0xFFFF) return false;
    uint16_t field = 0;
    set_vector_immediate(static_cast<uint16_t>(imm), reg, &field);
    *bits = static_cast<uint16_t>(field | mod);
    *immediate = true;
    return true;
  }
  VectorSource s;
  s.mod = mod;
  s.expand = expand;
  const uint64_t dot = base.find('.');
  StringView reg_text = base;
  if (dot != StringView::npos) {
    reg_text = base.substr(0, dot);
    if (!parse_swizzle(base.substr(dot + 1), &s.swizzle)) return false;
  }
  if (!parse_register(reg_text, reg)) return false;
  const Optional<uint16_t> packed = pack_vector_source(s);
  if (!packed.has_value()) return false;
  *bits = packed.value();
  *immediate = false;
  return true;
}

// r<n>.<x|y|z|w> or r<n>.h<half>: the register, full flag and component (in halves).
bool parse_scalar_register(StringView text, uint8_t* reg, bool* full, uint8_t* component) {
  const uint64_t dot = text.find('.');
  if (dot == StringView::npos || !parse_register(text.substr(0, dot), reg)) return false;
  const StringView c = text.substr(dot + 1);
  if (c.size() == 1) {
    const char l = c[0];
    const uint32_t lane = l == 'x' ? 0 : l == 'y' ? 1 : l == 'z' ? 2 : l == 'w' ? 3 : 4;
    if (lane > 3) return false;
    *full = true;
    *component = static_cast<uint8_t>(lane * 2);
    return true;
  }
  int64_t h = 0;
  if (c.size() < 2 || c[0] != 'h' || !parse_number(c.substr(1), &h) || h < 0 || h > 7) return false;
  *full = false;
  *component = static_cast<uint8_t>(h);
  return true;
}

bool parse_scalar_source(StringView text, bool immediate_allowed, uint8_t* reg, uint16_t* bits, bool* immediate) {
  StringView parts[3];
  const uint32_t n = split_suffixes(text, parts, 2);
  if (n == 0 || n > 2) return false;
  if (parts[0].starts_with('#')) {
    int64_t imm = 0;
    if (!immediate_allowed || n != 1 || !parse_number(parts[0].substr(1), &imm) || imm < 0 || imm > 0xFFFF) return false;
    set_scalar_immediate(static_cast<uint16_t>(imm), reg, bits);
    *immediate = true;
    return true;
  }
  ScalarSource s;
  if (n == 2 && !parse_mod(parts[1], &s.mod)) return false;
  if (!parse_scalar_register(parts[0], reg, &s.full, &s.component)) return false;
  const Optional<uint8_t> packed = pack_scalar_source(s);
  if (!packed.has_value()) return false;
  *bits = packed.value();
  *immediate = false;
  return true;
}

// Splits a key=value token.
bool split_key(StringView token, StringView* key, StringView* value) {
  const uint64_t eq = token.find('=');
  if (eq == StringView::npos || eq == 0) return false;
  *key = token.substr(0, eq);
  *value = token.substr(eq + 1);
  return true;
}

bool parse_field_value(const FieldSpec& spec, StringView text, int64_t* out) {
  if (spec.kind == FieldKind::Swizzle) {
    uint8_t s = 0;
    if (!parse_swizzle(text, &s)) return false;
    *out = s;
    return true;
  }
  int64_t v = 0;
  if (!parse_number(text, &v)) return false;
  if (spec.kind == FieldKind::Signed ? !bits::fits_signed(v, spec.width) : !bits::fits_unsigned(v, spec.width)) return false;
  *out = v;
  return true;
}

struct LabelDef {
  StringView name;
  uint32_t bundle;
};

struct LabelRef {
  StringView name;
  uint32_t bundle;
  uint32_t line;
};

struct Pending {
  bool seen_unit[kAluUnits] = {};
  bool seen_branch = false, seen_constants = false;
  uint32_t words = 0;   // load/store or texture items
};

}  // namespace

const char* midgard_asm_error_name(MidgardAsmError error) {
  static constexpr const char* kNames[] = {"none",        "out of memory", "line too long",   "item before a bundle", "unknown opcode",
                                           "bad operand", "unit twice",    "word count",      "bad label",            "duplicate label",
                                           "unknown label", "label after the last bundle", "offset out of range", "not encodable"};
  const uint32_t i = static_cast<uint32_t>(error);
  return i < sizeof(kNames) / sizeof(kNames[0]) ? kNames[i] : "?";
}

MidgardAsmStatus assemble_program(allocators::IAllocator& allocator, StringView text, List<Bundle>& out) {
  MidgardAsmStatus status;
  out.clear();
  List<LabelDef> labels(allocator);
  List<LabelRef> refs(allocator);
  List<uint32_t> header_lines(allocator);
  Pending pending;
  auto fail = [&](MidgardAsmError error, uint32_t line) {
    status.error = error;
    status.line = line;
    out.clear();
    return status;
  };
  auto finish_bundle = [&]() -> bool {
    if (out.count() == 0) return true;
    const Bundle& b = out[out.count() - 1];
    if (b.kind == BundleKind::LoadStore) return pending.words == 2;
    if (b.kind == BundleKind::Texture) return pending.words == 1;
    return true;
  };

  uint32_t line_number = 0;
  StringView rest = text;
  while (!rest.empty()) {
    ++line_number;
    StringView line = rest;
    const uint64_t newline = rest.find('\n');
    if (newline == StringView::npos) {
      rest = StringView();
    } else {
      line = rest.substr(0, newline);
      rest = rest.substr(newline + 1);
    }
    for (uint64_t i = 0; i + 1 < line.size(); ++i) {
      if (line[i] == '/' && line[i + 1] == '/') {
        line = line.substr(0, i);
        break;
      }
    }
    line = trim(line);
    if (line.size() >= kMaxLine) [[unlikely]] return fail(MidgardAsmError::LineTooLong, line_number);
    // Labels: name the next bundle.
    for (;;) {
      uint64_t end = 0;
      while (end < line.size() && !is_space(line[end]) && line[end] != ':') ++end;
      if (end >= line.size() || line[end] != ':') break;
      const StringView name = line.substr(0, end);
      if (!is_identifier(name)) [[unlikely]] return fail(MidgardAsmError::BadLabel, line_number);
      for (const LabelDef& l : labels) {
        if (l.name == name) [[unlikely]] return fail(MidgardAsmError::DuplicateLabel, line_number);
      }
      if (!labels.push_back(LabelDef{name, static_cast<uint32_t>(out.count())})) [[unlikely]] return fail(MidgardAsmError::OutOfMemory, line_number);
      line = trim(line.substr(end + 1));
    }
    if (line.empty()) continue;

    // Tokens, separated by spaces and commas.
    StringView tokens[kMaxTokens];
    uint32_t count = 0;
    for (uint64_t i = 0; i < line.size();) {
      while (i < line.size() && (is_space(line[i]) || line[i] == ',')) ++i;
      if (i >= line.size()) break;
      uint64_t end = i;
      while (end < line.size() && !is_space(line[end]) && line[end] != ',') ++end;
      if (count == kMaxTokens) [[unlikely]] return fail(MidgardAsmError::BadOperand, line_number);
      tokens[count++] = line.substr(i, end - i);
      i = end;
    }

    // Bundle headers.
    const StringView head = tokens[0];
    Bundle header;
    bool is_header = true;
    if (head == "alu" || head == "alu.wo") {
      header.kind = BundleKind::Alu;
      header.alu.writeout = head == "alu.wo";
    } else if (head == "ldst") {
      header.kind = BundleKind::LoadStore;
    } else if (head == "tex" || head == "tex.vt" || head == "tex.bar") {
      header.kind = BundleKind::Texture;
      header.texture.tag = head == "tex.vt" ? 2 : head == "tex.bar" ? 4 : 3;
    } else {
      is_header = false;
    }
    if (is_header) {
      if (count != 1) [[unlikely]] return fail(MidgardAsmError::BadOperand, line_number);
      if (!finish_bundle()) [[unlikely]] return fail(MidgardAsmError::WordCount, header_lines.count() > 0 ? header_lines[header_lines.count() - 1] : line_number);
      pending = Pending{};
      if (!out.push_back(header) || !header_lines.push_back(line_number)) [[unlikely]] return fail(MidgardAsmError::OutOfMemory, line_number);
      continue;
    }
    if (out.count() == 0) [[unlikely]] return fail(MidgardAsmError::NoBundle, line_number);
    Bundle& b = out[out.count() - 1];
    const uint32_t bundle_index = static_cast<uint32_t>(out.count() - 1);

    if (b.kind == BundleKind::LoadStore) {
      if (pending.words >= 2) [[unlikely]] return fail(MidgardAsmError::WordCount, line_number);
      const LoadStoreOpcode* op = find_load_store(head);
      if (op == nullptr) [[unlikely]] return fail(MidgardAsmError::UnknownOpcode, line_number);
      LoadStoreWord w;
      w.op = op->opcode;
      uint32_t t = 1;
      if (t < count && tokens[t].starts_with('r') && tokens[t].find('=') == StringView::npos) {
        if (!parse_register(tokens[t], &w.reg)) [[unlikely]] return fail(MidgardAsmError::BadOperand, line_number);
        ++t;
      }
      bool seen[kLoadStoreFieldCount] = {};
      for (; t < count; ++t) {
        StringView key, value;
        if (!split_key(tokens[t], &key, &value)) [[unlikely]] return fail(MidgardAsmError::BadOperand, line_number);
        uint32_t f = 0;
        while (f < kLoadStoreFieldCount && key != kLoadStoreFields[f].key) ++f;
        int64_t v = 0;
        if (f == kLoadStoreFieldCount || seen[f] || !parse_field_value(kLoadStoreFields[f], value, &v)) [[unlikely]] {
          return fail(MidgardAsmError::BadOperand, line_number);
        }
        seen[f] = true;
        set_load_store_field(w, f, v);
      }
      b.load_store.words[pending.words++] = w;
      continue;
    }

    if (b.kind == BundleKind::Texture) {
      if (pending.words >= 1) [[unlikely]] return fail(MidgardAsmError::WordCount, line_number);
      const TextureOpcode* op = find_texture(head);
      if (op == nullptr) [[unlikely]] return fail(MidgardAsmError::UnknownOpcode, line_number);
      const uint8_t tag = b.texture.tag;
      TextureWord w;
      w.tag = tag;
      w.op = op->opcode;
      bool seen[kTextureFieldCount] = {};
      for (uint32_t t = 1; t < count; ++t) {
        StringView key, value;
        if (!split_key(tokens[t], &key, &value)) [[unlikely]] return fail(MidgardAsmError::BadOperand, line_number);
        uint32_t f = 0;
        while (f < kTextureFieldCount && key != kTextureFields[f].key) ++f;
        int64_t v = 0;
        if (f == kTextureFieldCount || seen[f] || !parse_field_value(kTextureFields[f], value, &v)) [[unlikely]] {
          return fail(MidgardAsmError::BadOperand, line_number);
        }
        seen[f] = true;
        set_texture_field(w, f, v);
      }
      b.texture = w;
      pending.words = 1;
      continue;
    }

    // ALU bundle items.
    AluBundle& a = b.alu;
    if (head == "k") {
      if (pending.seen_constants) [[unlikely]] return fail(MidgardAsmError::UnitTwice, line_number);
      if (count != 5) [[unlikely]] return fail(MidgardAsmError::BadOperand, line_number);
      for (uint32_t i = 0; i < 4; ++i) {
        int64_t v = 0;
        if (!parse_number(tokens[1 + i], &v) || !bits::fits_unsigned(v, 32)) [[unlikely]] return fail(MidgardAsmError::BadOperand, line_number);
        a.constants[i] = static_cast<uint32_t>(v);
      }
      a.has_constants = true;
      pending.seen_constants = true;
      continue;
    }
    if (head == "branch" || head == "branch.ext") {
      if (pending.seen_branch) [[unlikely]] return fail(MidgardAsmError::UnitTwice, line_number);
      if (count < 2) [[unlikely]] return fail(MidgardAsmError::BadOperand, line_number);
      Branch br;
      br.extended = head == "branch.ext";
      const StringView op = tokens[1];
      br.op = op == "jump" ? branch_op::kUnconditional
              : op == "cond" ? branch_op::kConditional
              : op == "discard" ? branch_op::kDiscard
              : op == "tilewait" ? branch_op::kTileWait
              : op == "writeout" ? branch_op::kWriteout
              : 0;
      if (br.op == 0) [[unlikely]] return fail(MidgardAsmError::UnknownOpcode, line_number);
      br.cond = br.extended ? 0 : cond::kAlways;
      bool seen_tag = false, seen_offset = false, seen_cond = false, seen_call = false, label = false;
      for (uint32_t t = 2; t < count; ++t) {
        const StringView token = tokens[t];
        if (token.starts_with('@')) {
          if (label || seen_tag || seen_offset || !is_identifier(token.substr(1))) [[unlikely]] return fail(MidgardAsmError::BadOperand, line_number);
          if (!refs.push_back(LabelRef{token.substr(1), bundle_index, line_number})) [[unlikely]] return fail(MidgardAsmError::OutOfMemory, line_number);
          label = true;
          continue;
        }
        StringView key, value;
        if (!split_key(token, &key, &value)) [[unlikely]] return fail(MidgardAsmError::BadOperand, line_number);
        int64_t v = 0;
        bool ok = true;
        if (key == "tag" && !seen_tag && !label) {
          ok = parse_number(value, &v) && v >= 0 && v <= 15;
          br.dest_tag = static_cast<uint8_t>(v);
          seen_tag = true;
        } else if (key == "off" && !seen_offset && !label) {
          ok = parse_number(value, &v) && bits::fits_signed(v, 23);
          br.offset = static_cast<int32_t>(v);
          seen_offset = true;
        } else if (key == "cond" && !seen_cond) {
          if (br.extended) {
            ok = parse_number(value, &v) && v >= 0 && v <= 0xFFFF;
            br.cond = static_cast<uint16_t>(v);
          } else {
            uint16_t c = 4;
            for (uint16_t i = 0; i < 4; ++i) c = value == kCondNames[i] ? i : c;
            ok = c < 4;
            br.cond = c;
          }
          seen_cond = true;
        } else if (key == "call" && !seen_call) {
          br.call_mode = value == "call" ? call_mode::kCall : value == "return" ? call_mode::kReturn : value == "jump" ? call_mode::kJump : 0;
          ok = br.call_mode != 0;
          seen_call = true;
        } else {
          ok = false;
        }
        if (!ok) [[unlikely]] return fail(MidgardAsmError::BadOperand, line_number);
      }
      if (!label && !(seen_tag && seen_offset)) [[unlikely]] return fail(MidgardAsmError::BadOperand, line_number);
      a.has_branch = true;
      a.branch = br;
      pending.seen_branch = true;
      continue;
    }
    uint32_t u = 0;
    while (u < kAluUnits && head != kUnitNames[u]) ++u;
    if (u == kAluUnits) [[unlikely]] return fail(MidgardAsmError::UnknownOpcode, line_number);
    if (pending.seen_unit[u]) [[unlikely]] return fail(MidgardAsmError::UnitTwice, line_number);
    if (count < 5) [[unlikely]] return fail(MidgardAsmError::BadOperand, line_number);
    RegisterWord r;
    StringView name = tokens[1];
    if (is_vector_unit(u)) {
      VectorAlu v;
      const uint64_t dot = name.find('.');
      if (dot == StringView::npos) [[unlikely]] return fail(MidgardAsmError::BadOperand, line_number);
      const StringView mode = name.substr(dot + 1);
      name = name.substr(0, dot);
      v.reg_mode = mode == "8" ? reg_mode::k8 : mode == "16" ? reg_mode::k16 : mode == "32" ? reg_mode::k32 : mode == "64" ? reg_mode::k64 : 4;
      if (v.reg_mode > 3) [[unlikely]] return fail(MidgardAsmError::BadOperand, line_number);
      const AluOpcode* op = find_alu(name);
      if (op == nullptr || (op->units & unit_bit(u)) == 0) [[unlikely]] return fail(MidgardAsmError::UnknownOpcode, line_number);
      v.op = op->opcode;
      bool imm1 = false, imm2 = false;
      if (!parse_register(tokens[2], &r.out_reg) || !parse_vector_source(tokens[3], false, &r.src1_reg, &v.src1, &imm1) ||
          !parse_vector_source(tokens[4], true, &r.src2_reg, &v.src2, &imm2)) [[unlikely]] {
        return fail(MidgardAsmError::BadOperand, line_number);
      }
      r.src2_imm = imm2;
      bool seen_mask = false, seen_shrink = false, seen_omod = false;
      for (uint32_t t = 5; t < count; ++t) {
        StringView key, value;
        int64_t n = 0;
        bool ok = split_key(tokens[t], &key, &value);
        if (ok && key == "mask" && !seen_mask) {
          ok = parse_number(value, &n) && bits::fits_unsigned(n, 8);
          v.mask = static_cast<uint8_t>(n);
          seen_mask = true;
        } else if (ok && key == "shrink" && !seen_shrink) {
          ok = value == "lo" || value == "hi";
          v.shrink_mode = value == "lo" ? shrink::kLower : shrink::kUpper;
          seen_shrink = true;
        } else if (ok && key == "omod" && !seen_omod) {
          ok = parse_number(value, &n) && bits::fits_unsigned(n, 2);
          v.outmod = static_cast<uint8_t>(n);
          seen_omod = true;
        } else {
          ok = false;
        }
        if (!ok) [[unlikely]] return fail(MidgardAsmError::BadOperand, line_number);
      }
      a.vector[u] = v;
    } else {
      ScalarAlu s;
      const AluOpcode* op = find_alu(name);
      if (op == nullptr || (op->units & unit_bit(u)) == 0) [[unlikely]] return fail(MidgardAsmError::UnknownOpcode, line_number);
      s.op = op->opcode;
      bool imm1 = false, imm2 = false;
      uint16_t src1 = 0;
      if (!parse_scalar_register(tokens[2], &r.out_reg, &s.output_full, &s.output_component) ||
          !parse_scalar_source(tokens[3], false, &r.src1_reg, &src1, &imm1) || !parse_scalar_source(tokens[4], true, &r.src2_reg, &s.src2, &imm2)) [[unlikely]] {
        return fail(MidgardAsmError::BadOperand, line_number);
      }
      s.src1 = static_cast<uint8_t>(src1);
      r.src2_imm = imm2;
      bool seen_omod = false;
      for (uint32_t t = 5; t < count; ++t) {
        StringView key, value;
        int64_t n = 0;
        const bool ok = split_key(tokens[t], &key, &value) && key == "omod" && !seen_omod && parse_number(value, &n) && bits::fits_unsigned(n, 2);
        if (!ok) [[unlikely]] return fail(MidgardAsmError::BadOperand, line_number);
        s.outmod = static_cast<uint8_t>(n);
        seen_omod = true;
      }
      a.scalar[u] = s;
    }
    a.regs[u] = r;
    a.present[u] = true;
    pending.seen_unit[u] = true;
  }
  if (!finish_bundle()) [[unlikely]] return fail(MidgardAsmError::WordCount, header_lines.count() > 0 ? header_lines[header_lines.count() - 1] : line_number);

  // Bundle sizes, then the label targets.
  List<uint32_t> starts(allocator);
  uint32_t position = 0;
  for (uint64_t i = 0; i < out.count(); ++i) {
    const uint32_t q = bundle_quadwords(out[i]);
    if (q == 0) [[unlikely]] return fail(MidgardAsmError::NotEncodable, header_lines[i]);
    if (!starts.push_back(position)) [[unlikely]] return fail(MidgardAsmError::OutOfMemory, 0);
    position += q;
  }
  for (const LabelRef& ref : refs) {
    const LabelDef* def = nullptr;
    for (const LabelDef& l : labels) def = l.name == ref.name ? &l : def;
    if (def == nullptr) [[unlikely]] return fail(MidgardAsmError::UnknownLabel, ref.line);
    if (def->bundle >= out.count()) [[unlikely]] return fail(MidgardAsmError::LabelTarget, ref.line);
    Branch& br = out[ref.bundle].alu.branch;
    const int64_t next = int64_t{starts[ref.bundle]} + bundle_quadwords(out[ref.bundle]);
    const int64_t offset = int64_t{starts[def->bundle]} - next;
    if (!bits::fits_signed(offset, br.extended ? 23 : 7)) [[unlikely]] return fail(MidgardAsmError::OffsetRange, ref.line);
    br.offset = static_cast<int32_t>(offset);
    br.dest_tag = bundle_tag(out[def->bundle]).value_or(0);
  }
  // Every bundle must pack.
  for (uint64_t i = 0; i < out.count(); ++i) {
    uint8_t buffer[kMaxBundleBytes];
    uint32_t bytes = 0;
    const Bundle& b = out[i];
    BundleError e = BundleError::None;
    if (b.kind == BundleKind::Alu) {
      e = pack_alu_bundle(b.alu, ArrayView<uint8_t>(buffer, kMaxBundleBytes), &bytes);
    } else if (b.kind == BundleKind::LoadStore) {
      e = pack_load_store_bundle(b.load_store, ArrayView<uint8_t>(buffer, kMaxBundleBytes));
    } else {
      e = pack_texture(b.texture, ArrayView<uint8_t>(buffer, kMaxBundleBytes));
    }
    if (e != BundleError::None) [[unlikely]] return fail(MidgardAsmError::NotEncodable, header_lines[i]);
  }
  return status;
}

bool disassemble_program(allocators::IAllocator& allocator, ArrayView<const Bundle> bundles, TextWriter& out) {
  List<uint32_t> starts(allocator);
  List<int64_t> label_of(allocator);   // per bundle: its label number, or -1
  uint32_t position = 0;
  for (const Bundle& b : bundles) {
    if (!starts.push_back(position) || !label_of.push_back(-1)) [[unlikely]] return false;
    position += bundle_quadwords(b);
  }
  // Which bundles a label names, then the numbers in address order.
  for (uint64_t i = 0; i < bundles.size(); ++i) {
    if (!labelled_branch(bundles[i])) continue;
    const int64_t target = int64_t{starts[i]} + bundle_quadwords(bundles[i]) + bundles[i].alu.branch.offset;
    const int64_t t = bundle_at(starts.view(), target);
    if (t >= 0 && bundle_tag(bundles[static_cast<uint64_t>(t)]).value_or(0) == bundles[i].alu.branch.dest_tag) label_of[static_cast<uint64_t>(t)] = 0;
  }
  int64_t next_label = 0;
  for (int64_t& l : label_of) l = l == 0 ? next_label++ : -1;
  for (uint64_t i = 0; i < bundles.size(); ++i) {
    if (label_of[i] >= 0) {
      out.put('L');
      out.put_unsigned(static_cast<uint64_t>(label_of[i]));
      out.put(":\n");
    }
    int64_t label = -1;
    if (labelled_branch(bundles[i])) {
      const int64_t target = int64_t{starts[i]} + bundle_quadwords(bundles[i]) + bundles[i].alu.branch.offset;
      const int64_t t = bundle_at(starts.view(), target);
      if (t >= 0 && bundle_tag(bundles[static_cast<uint64_t>(t)]).value_or(0) == bundles[i].alu.branch.dest_tag) label = label_of[static_cast<uint64_t>(t)];
    }
    put_bundle(out, bundles[i], label);
  }
  return !out.overflow();
}

bool disassemble_bytes(allocators::IAllocator& allocator, ArrayView<const uint8_t> bytes, TextWriter& out) {
  List<Bundle> bundles(allocator);
  const MidgardProgramResult r = decode_program(bytes, bundles);
  if (r.status != MidgardProgramStatus::Ok) [[unlikely]] return false;
  return disassemble_program(allocator, bundles.view(), out);
}

}  // namespace hardware::mali_isa::midgard
