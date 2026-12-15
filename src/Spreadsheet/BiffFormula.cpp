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

#include "Spreadsheet/BiffFormula.hpp"

#include "Script/Number.hpp"
#include "Utility/Utf16.hpp"

namespace spreadsheet {

namespace {

// The tokens. Those from 0x20 on come in three classes: a reference (as here), a value (+ 0x20) and an array (+ 0x40).
enum Token : uint8_t {
  kExp = 0x01, kAdd = 0x03, kSub, kMul, kDiv, kPower, kConcat, kLess, kLessEqual, kEqual, kGreaterEqual, kGreater, kNotEqual, kIntersect, kUnion, kRange, kPlus, kMinus, kPercent,
  kParen, kMissing, kString, kExtended, kAttribute, kError = 0x1C, kBool, kInt, kNumber,
  kArray = 0x20, kFunction, kFunctionVar, kName, kRef, kArea, kMemArea, kMemError, kMemNone, kMemFunction, kRefError, kAreaError, kRefRelative, kAreaRelative,
  kNameX = 0x39, kRef3d, kArea3d, kRef3dError, kArea3dError,
};
constexpr uint32_t kByName = 255;   // the "function" whose first argument is its name

struct Limits {
  uint32_t columns, rows;
};
Limits limits_of(Biff version) { return version == Biff::V12 ? Limits{16384, 1048576} : version == Biff::V8 ? Limits{256, 65536} : Limits{256, 16384}; }

class Reader {
 public:
  Reader(Biff version, ConstByteView tokens, ConstByteView extra, uint32_t column, uint32_t row, IBiffNames& names, allocators::IAllocator& allocator)
      : version_(version), limits_(limits_of(version)), in_(tokens), extra_(extra), column_(column), row_(row), names_(names), allocator_(allocator), out_(allocator) {}

  bool run(String* out) {
    while (!in_.at_end())
      if (!token() || !in_.ok()) return false;
    return out_.finish(out);
  }

 private:
  uint32_t row_field() { return version_ == Biff::V12 ? in_.le32() : in_.le16(); }
  // A corner's row and column with the flags that say which of them move. `offset`: they are distances from the cell.
  void corner(uint32_t row, uint32_t column, bool offset, uint32_t* r, bool* r_fixed, uint32_t* c, bool* c_fixed) {
    const uint32_t flags = version_ == Biff::V5 ? row : column;
    *c_fixed = (flags & 0x4000) == 0;
    *r_fixed = (flags & 0x8000) == 0;
    *r = row % limits_.rows;
    *c = column % limits_.columns;
    if (offset && !*r_fixed) *r = (*r + row_) % limits_.rows;
    if (offset && !*c_fixed) *c = (*c + column_) % limits_.columns;
  }
  Reference single(bool offset) {
    Reference ref;
    const uint32_t row = row_field(), column = version_ == Biff::V5 ? in_.u8() : in_.le16();
    corner(row, column, offset, &ref.r0, &ref.r0_fixed, &ref.c0, &ref.c0_fixed);
    ref.r1 = ref.r0, ref.c1 = ref.c0, ref.r1_fixed = ref.r0_fixed, ref.c1_fixed = ref.c0_fixed;
    return ref;
  }
  Reference area(bool offset) {
    Reference ref;
    const uint32_t r0 = row_field(), r1 = row_field();
    const uint32_t c0 = version_ == Biff::V5 ? in_.u8() : in_.le16(), c1 = version_ == Biff::V5 ? in_.u8() : in_.le16();
    corner(r0, c0, offset, &ref.r0, &ref.r0_fixed, &ref.c0, &ref.c0_fixed);
    corner(r1, c1, offset, &ref.r1, &ref.r1_fixed, &ref.c1, &ref.c1_fixed);
    ref.area = true;
    if (ref.r0 == 0 && ref.r1 == limits_.rows - 1) ref.whole_columns = true, ref.r1 = kRows - 1;
    else if (ref.c0 == 0 && ref.c1 == limits_.columns - 1) ref.whole_rows = true, ref.c1 = kColumns - 1;
    return ref;
  }
  // The sheet in front of a reference to another one.
  bool sheet(String* out) {
    if (version_ != Biff::V5) return names_.sheet_of(in_.le16(), out);
    const uint32_t link = in_.le16();
    in_.skip(8);
    const uint32_t first = in_.le16(), last = in_.le16();
    return link >= 0x8000 && names_.sheet_at(first, last, out);   // (positive: a sheet of another file)
  }
  uint32_t ref_size() const { return version_ == Biff::V12 ? 6 : version_ == Biff::V8 ? 4 : 3; }
  uint32_t area_size() const { return version_ == Biff::V12 ? 12 : version_ == Biff::V8 ? 8 : 6; }

  // A string with its length in front: one byte of it in the tokens of BIFF5 and BIFF8, two elsewhere.
  bool string(ByteReader& in, bool short_length, String* out) {
    const uint32_t length = version_ == Biff::V5 || (version_ == Biff::V8 && short_length) ? in.u8() : in.le16();
    if (version_ == Biff::V5) {
      const ConstByteView bytes = in.take(length);
      return in.ok() && names_.text_of(bytes, out);
    }
    const bool wide = version_ == Biff::V12 || (in.u8() & 1);
    const ConstByteView bytes = in.take(uint64_t{length} * (wide ? 2 : 1));
    if (!in.ok()) return false;
    if (wide) return util::append_utf8_from_utf16le(out, bytes);
    return append_latin1(out, bytes);
  }
  static bool append_latin1(String* out, ConstByteView bytes) {
    for (const uint8_t b : bytes) {
      const char two[2] = {static_cast<char>(0xC0 | (b >> 6)), static_cast<char>(0x80 | (b & 0x3F))};
      if (b < 0x80 ? !out->push_back(static_cast<char>(b)) : !out->append(StringView(two, 2))) [[unlikely]] return false;
    }
    return true;
  }

  bool array() {
    (void)in_.skip(version_ == Biff::V12 ? 14 : 7);
    uint32_t columns, rows;
    if (version_ == Biff::V12) rows = extra_.le32(), columns = extra_.le32();
    else if (version_ == Biff::V8) columns = extra_.u8() + 1u, rows = extra_.le16() + 1u;
    else columns = extra_.u8(), columns = columns ? columns : 256, rows = extra_.le16();
    if (!extra_.ok() || rows == 0 || columns == 0 || rows > 65536 || columns > 16384) return false;
    String text(allocator_), item(allocator_);
    if (!text.push_back('{')) [[unlikely]] return false;
    for (uint32_t r = 0; r < rows; ++r)
      for (uint32_t c = 0; c < columns; ++c) {
        if ((r || c) && !text.push_back(c ? ',' : ';')) [[unlikely]] return false;
        const uint32_t kind = extra_.u8();
        item.clear();
        if (version_ == Biff::V12 ? kind == 0 : kind == 1) script::number_to_string(double_of(extra_.le64()), &item);
        else if (version_ == Biff::V12 ? kind == 1 : kind == 2) {
          if (!string(extra_, false, &item) || !text.push_back('"')) return false;
          for (const char ch : item.view())
            if ((ch == '"' && !text.push_back(ch)) || !text.push_back(ch)) [[unlikely]] return false;
          item.clear();
          if (!item.push_back('"')) [[unlikely]] return false;
        } else if (version_ == Biff::V12 ? kind == 2 : kind == 4) {
          if (!item.assign(extra_.u8() ? "TRUE" : "FALSE")) [[unlikely]] return false;
          if (version_ != Biff::V12) (void)extra_.skip(7);
        } else if (version_ == Biff::V12 ? kind == 4 : kind == 16) {
          if (!item.assign(Sheet::error_text(error_from_code(extra_.u8())))) [[unlikely]] return false;
          (void)extra_.skip(version_ == Biff::V12 ? 3 : 7);
        } else if (version_ != Biff::V12 && kind == 0) {   // nothing there
          (void)extra_.skip(8);
          if (!item.assign("\"\"")) [[unlikely]] return false;
        } else {
          return false;
        }
        if (!extra_.ok() || text.size() > FormulaPrinter::kMaxText || !text.append(item.view())) return false;
      }
    return text.push_back('}') && out_.operand(text.view());
  }

  bool token() {
    const uint32_t raw = in_.u8();
    const uint32_t id = raw < 0x20 ? raw : 0x20 | (raw & 0x1F);
    if (raw >= 0x80) return false;
    const bool after_union = after_union_;
    after_union_ = false;
    String text(allocator_);
    switch (id) {
      case kAdd: return out_.binary("+", 3);
      case kSub: return out_.binary("-", 3);
      case kMul: return out_.binary("*", 4);
      case kDiv: return out_.binary("/", 4);
      case kPower: return out_.binary("^", 5);
      case kConcat: return out_.binary("&", 2);
      case kLess: return out_.binary("<", 1);
      case kLessEqual: return out_.binary("<=", 1);
      case kEqual: return out_.binary("=", 1);
      case kGreaterEqual: return out_.binary(">=", 1);
      case kGreater: return out_.binary(">", 1);
      case kNotEqual: return out_.binary("<>", 1);
      case kIntersect: return out_.binary(" ", 8);
      case kRange: return out_.binary(":", 9);
      case kUnion:   // (always in brackets, which a paren token then need not repeat)
        after_union_ = true;
        return out_.binary(",", 0) && out_.group();
      case kPlus: return out_.unary('+');
      case kMinus: return out_.unary('-');
      case kPercent: return out_.percent();
      case kParen: return after_union || out_.group();
      case kMissing: return out_.operand(StringView());
      case kString: return string(in_, true, &text) && out_.text(text.view());
      case kAttribute: {
        const uint32_t flags = in_.u8(), data = in_.le16();
        after_union_ = after_union;
        if (flags & 0x04) (void)in_.skip((uint64_t{data} + 1) * 2);   // the jumps of CHOOSE
        return (flags & 0x10) == 0 || out_.function("SUM", 1);
      }
      case kExtended: {   // a table's columns
        if (version_ != Biff::V12 || in_.u8() != 0x19) return false;
        (void)in_.skip(2);
        const uint32_t flags = in_.le16(), table = in_.le32(), first = in_.le16(), last = in_.le16();
        return in_.ok() && names_.table_at(table, flags, first, last, row_, &text) && out_.operand(text.view());
      }
      case kError: return out_.operand(Sheet::error_text(error_from_code(in_.u8())));
      case kBool: return out_.operand(in_.u8() ? "TRUE" : "FALSE");
      case kInt: return out_.number(in_.le16());
      case kNumber: return out_.number(double_of(in_.le64()));
      case kArray: return array();
      case kFunction: {
        const FunctionInfo* f = find_function(uint32_t{in_.le16()});
        return f && out_.function(f->name, f->least);
      }
      case kFunctionVar: {
        const uint32_t count = in_.u8() & (version_ == Biff::V12 ? 0xFF : 0x7F), number = in_.le16() & 0x7FFF;
        if (number == kByName) return count > 0 && out_.call(count - 1);
        const FunctionInfo* f = find_function(number);
        return f && out_.function(f->name, count);
      }
      case kName: {
        const uint32_t index = version_ == Biff::V12 ? in_.le32() : in_.le16();
        (void)in_.skip(version_ == Biff::V5 ? 12 : version_ == Biff::V8 ? 2 : 0);
        return in_.ok() && names_.name_at(index, &text) && out_.operand(text.view());
      }
      case kNameX: {
        const uint32_t link = in_.le16();
        if (version_ == Biff::V5) (void)in_.skip(8);
        const uint32_t index = version_ == Biff::V12 ? in_.le32() : in_.le16();
        (void)in_.skip(version_ == Biff::V5 ? 12 : version_ == Biff::V8 ? 2 : 0);
        return in_.ok() && names_.extern_name(link, index, &text) && out_.operand(text.view());
      }
      case kRef: return out_.reference(single(false));
      case kRefRelative: return out_.reference(single(true));
      case kArea: return out_.reference(area(false));
      case kAreaRelative: return out_.reference(area(true));
      case kRef3d:
      case kArea3d: {
        if (!sheet(&text)) return false;
        Reference ref = id == kRef3d ? single(false) : area(false);
        ref.sheet = text.view();
        return out_.reference(ref);
      }
      case kRefError: return in_.skip(ref_size()) && out_.operand("#REF!");
      case kAreaError: return in_.skip(area_size()) && out_.operand("#REF!");
      case kRef3dError: return in_.skip((version_ == Biff::V5 ? 14 : 2) + ref_size()) && out_.operand("#REF!");
      case kArea3dError: return in_.skip((version_ == Biff::V5 ? 14 : 2) + area_size()) && out_.operand("#REF!");
      case kMemArea: {   // (what the tokens after it come to, worked out beforehand)
        (void)in_.skip(6);
        const uint64_t count = version_ == Biff::V12 ? extra_.le32() : extra_.le16();
        return extra_.skip(count * (version_ == Biff::V12 ? 16 : version_ == Biff::V8 ? 8 : 6));
      }
      case kMemError:
      case kMemNone: return in_.skip(6);
      case kMemFunction: return in_.skip(2);
      default: return false;
    }
  }

  Biff version_;
  Limits limits_;
  ByteReader in_, extra_;
  uint32_t column_, row_;
  IBiffNames& names_;
  allocators::IAllocator& allocator_;
  FormulaPrinter out_;
  bool after_union_ = false;
};

// --- Writing

struct NodeState {
  char want = 'V';          // the class its place asks for
  bool in_region = false;   // part of an expression of references
  bool region = false;      // the outermost operator of one
  bool item = false;        // in an array constant, which writes it
  uint32_t start = 0;       // where its tokens start
};

bool is_reference_operator(const FormulaNode& n) { return n.kind == NodeKind::Binary && (n.op == ':' || n.op == ',' || n.op == '_'); }

class Writer {
 public:
  Writer(Biff version, IBiffLinks& links, ByteBuffer* tokens, ByteBuffer* extra) : version_(version), limits_(limits_of(version)), links_(links), out_(tokens), extra_(extra) {}
  bool memory_ok() const { return out_.ok() && extra_.ok() && memory_; }

  bool run(const FormulaTree& tree, bool array) {
    allocators::IAllocator& allocator = out_.buffer().allocator();
    List<NodeState> states(allocator);
    const uint32_t count = tree.node_count();
    if (!states.resize(count)) [[unlikely]] return memory_ = false;
    // Every node is met before its children: each gives them the class it wants them in.
    states[count - 1].want = array ? 'A' : 'V';
    for (uint32_t i = count - 1; i > 0; --i) {
      const FormulaNode& n = tree.node(i);
      NodeState& s = states[i];
      const bool refs = is_reference_operator(n);
      s.region = refs && !s.in_region;
      const FunctionInfo* f = n.kind == NodeKind::Function ? find_function(n.text) : nullptr;
      uint32_t position = 0;
      for (uint32_t child = n.child; child != 0; child = tree.node(child).next, ++position) {
        NodeState& c = states[child];
        if (n.kind == NodeKind::Array) c.item = true;
        else if (refs) c.want = 'R', c.in_region = true;
        else if (n.kind == NodeKind::Group) c.want = s.want, c.in_region = s.in_region;
        else if (n.kind == NodeKind::Function) {
          c.want = f ? class_at(f->classes, position) : 'R';
          if (c.want == 'V' && s.want == 'A') c.want = 'A';
        } else c.want = s.want == 'A' ? 'A' : 'V';
      }
    }
    for (uint32_t i = 1; i < count; ++i) {
      const FormulaNode& n = tree.node(i);
      NodeState& s = states[i];
      s.start = n.child && n.kind != NodeKind::Array ? states[n.child].start : static_cast<uint32_t>(out_.size());
      if (s.item) continue;
      if (n.kind == NodeKind::Array ? !array_constant(tree, n, s.want) : !node(n, s)) return false;
      if (out_.size() > limit()) return false;
    }
    return memory_ok();
  }

 private:
  uint32_t limit() const { return version_ == Biff::V12 ? 16384 : 1800; }
  static char class_at(const char* classes, uint32_t position) {
    char last = 'V';
    for (uint32_t i = 0; classes[i] != 0; ++i) {
      last = classes[i];
      if (i == position) break;
    }
    return last;
  }
  static uint32_t classed(uint32_t token, char want) { return token + (want == 'V' ? 0x20 : want == 'A' ? 0x40 : 0); }

  void corner(uint32_t column, bool column_fixed, bool row_fixed) { out_.u16(column | (column_fixed ? 0 : 0x4000) | (row_fixed ? 0 : 0x8000)); }
  void row(uint32_t r) {
    if (version_ == Biff::V12) out_.u32(r);
    else out_.u16(r);
  }

  bool reference(Reference ref, char want) {
    ref.normalize();
    if (ref.whole_columns) ref.r0 = 0, ref.r1 = limits_.rows - 1;
    if (ref.whole_rows) ref.c0 = 0, ref.c1 = limits_.columns - 1;
    if (ref.c1 >= limits_.columns || ref.r1 >= limits_.rows) return false;
    const bool elsewhere = !ref.sheet.empty();
    uint32_t link = 0;
    if (elsewhere && !links_.link_sheet(ref.sheet, &link)) return false;
    out_.u8(classed(ref.area ? (elsewhere ? kArea3d : kArea) : (elsewhere ? kRef3d : kRef), want));
    if (elsewhere) out_.u16(link);
    row(ref.r0);
    if (ref.area) row(ref.r1);
    corner(ref.c0, ref.c0_fixed, ref.r0_fixed);
    if (ref.area) corner(ref.c1, ref.c1_fixed, ref.r1_fixed);
    return true;
  }

  // The text constant without its quotes; `limit` in UTF-16 units.
  bool string(BytesOut& out, StringView written, uint32_t limit, bool short_length) {
    ByteBuffer units(out.buffer().allocator());
    String plain(out.buffer().allocator());
    const StringView inner = written.substr(1, written.size() - 2);
    for (uint64_t i = 0; i < inner.size(); ++i) {
      if (!plain.push_back(inner[i])) [[unlikely]] return memory_ = false;
      i += inner[i] == '"';
    }
    if (!append_units(&units, plain.view())) [[unlikely]] return memory_ = false;
    if (units.size() / 2 > limit) return false;
    if (version_ == Biff::V8 && short_length) out.u8(static_cast<uint32_t>(units.size() / 2));
    else out.u16(static_cast<uint32_t>(units.size() / 2));
    if (version_ == Biff::V8) out.u8(1);
    out.bytes(units.view());
    return true;
  }

  bool array_constant(const FormulaTree& tree, const FormulaNode& n, char want) {
    uint32_t items = 0;
    for (uint32_t child = n.child; child != 0; child = tree.node(child).next) ++items;
    if (n.count == 0 || items % n.count != 0) return false;
    const uint32_t columns = n.count, rows = items / n.count;
    if (columns > limits_.columns || rows > limits_.rows) return false;
    out_.u8(classed(kArray, want == 'V' ? 'V' : 'A'));
    out_.zeros(version_ == Biff::V12 ? 14 : 7);
    const bool xlsb = version_ == Biff::V12;
    if (xlsb) extra_.u32(rows), extra_.u32(columns);
    else extra_.u8(columns - 1), extra_.u16(rows - 1);
    for (uint32_t child = n.child; child != 0; child = tree.node(child).next) {
      const FormulaNode& item = tree.node(child);
      if (item.kind == NodeKind::Number) {
        extra_.u8(xlsb ? 0 : 1);
        extra_.f64(item.number);
      } else if (item.kind == NodeKind::Text) {
        extra_.u8(xlsb ? 1 : 2);
        if (!string(extra_, item.text, 255, false)) return false;
      } else if (item.kind == NodeKind::Boolean) {
        extra_.u8(xlsb ? 2 : 4);
        extra_.u8(item.number != 0);
        if (!xlsb) extra_.zeros(7);
      } else {
        extra_.u8(xlsb ? 4 : 16);
        extra_.u8(error_code(item.error));
        extra_.zeros(xlsb ? 3 : 7);
      }
    }
    return extra_.size() < 60000;
  }

  // Puts bytes in before what was written from `at` on.
  void insert(uint32_t at, uint32_t token, uint32_t size) {
    out_.zeros(3);
    if (!out_.ok()) return;
    ByteView all = out_.buffer().writable_view();
    for (uint64_t i = all.size(); i > uint64_t{at} + 3; --i) all[i - 1] = all[i - 4];
    all[at] = static_cast<uint8_t>(token);
    all[at + 1] = static_cast<uint8_t>(size);
    all[at + 2] = static_cast<uint8_t>(size >> 8);
  }

  bool node(const FormulaNode& n, NodeState& s) {
    switch (n.kind) {
      case NodeKind::Number:
        if (n.number >= 0 && n.number <= 65535 && n.number == static_cast<double>(static_cast<uint32_t>(n.number))) {
          out_.u8(kInt);
          out_.u16(static_cast<uint32_t>(n.number));
        } else {
          out_.u8(kNumber);
          out_.f64(n.number);
        }
        return true;
      case NodeKind::Text: out_.u8(kString); return string(out_, n.text, 255, true);
      case NodeKind::Boolean:
        out_.u8(kBool);
        out_.u8(n.number != 0);
        return true;
      case NodeKind::Error:
        out_.u8(kError);
        out_.u8(error_code(n.error));
        return true;
      case NodeKind::Missing: out_.u8(kMissing); return true;
      case NodeKind::Reference: return reference(n.reference, s.want);
      case NodeKind::Name: {
        uint32_t number;
        if (!links_.link_name(n.text, false, &number)) return false;
        name(number, s.want);
        return true;
      }
      case NodeKind::Unary: out_.u8(n.op == '-' ? kMinus : kPlus); return true;
      case NodeKind::Percent: out_.u8(kPercent); return true;
      case NodeKind::Group: out_.u8(kParen); return true;
      case NodeKind::Binary: {
        static constexpr char kOperators[] = "+-*/^&<l=g>n_,:";
        uint32_t token = 0;
        for (uint32_t i = 0; i + 1 < sizeof kOperators; ++i)
          if (kOperators[i] == n.op) token = kAdd + i;
        if (token == 0) return false;
        out_.u8(token);
        if (s.region) insert(s.start, classed(kMemFunction, s.want), static_cast<uint32_t>(out_.size() - s.start));
        return true;
      }
      case NodeKind::Array: return false;   // (see array_constant)
      case NodeKind::Function: return function(n, s);
    }
    return false;
  }

  void name(uint32_t number, char want) {
    out_.u8(classed(kName, want));
    if (version_ == Biff::V12) out_.u32(number);
    else out_.u16(number), out_.u16(0);
  }

  bool function(const FormulaNode& n, NodeState& s) {
    const FunctionInfo* f = find_function(n.text);
    const bool add_in = f && f->id >= kFirstAddInFunctionId && f->id <= kLastAddInFunctionId;
    const uint32_t most = version_ == Biff::V12 ? 254 : 29;
    if (n.count > most) return false;
    if (f && (n.count < f->least || n.count > f->most)) return false;
    const char want = s.want == 'A' ? 'A' : f && f->result == 'R' && s.want == 'R' ? 'R' : f && f->result == 'A' && s.want == 'R' ? 'A' : 'V';
    if (f && (version_ == Biff::V12 || f->id < 380)) {
      if (f->least == f->most) {
        out_.u8(classed(kFunction, want));
      } else {
        out_.u8(classed(kFunctionVar, want));
        out_.u8(n.count);
      }
      out_.u16(f->id);
      return true;
    }
    // By its name, which goes in front of the arguments.
    const uint64_t end = out_.size();
    if (version_ == Biff::V8 && add_in) {
      uint32_t link, index;
      if (!links_.link_add_in(n.text, &link, &index)) return false;
      out_.u8(kNameX);
      out_.u16(link);
      out_.u16(index);
      out_.u16(0);
    } else {
      uint32_t number;
      if (!links_.link_name(n.text, true, &number)) return false;
      name(number, 'R');
    }
    if (!out_.ok()) return false;
    rotate(s.start, end);
    out_.u8(classed(kFunctionVar, want));
    out_.u8(n.count + 1);
    out_.u16(kByName);
    return true;
  }
  // Moves the bytes from `middle` on in front of those from `start` on.
  void rotate(uint64_t start, uint64_t middle) {
    ByteView all = out_.buffer().writable_view();
    auto reverse = [&](uint64_t from, uint64_t to) {
      while (from + 1 < to) {
        --to;
        const uint8_t t = all[from];
        all[from++] = all[to];
        all[to] = t;
      }
    };
    reverse(start, middle);
    reverse(middle, all.size());
    reverse(start, all.size());
  }

  Biff version_;
  Limits limits_;
  IBiffLinks& links_;
  BytesOut out_, extra_;
  bool memory_ = true;
};

}  // namespace

double number_of_rk(uint32_t rk) {
  const double value = rk & 2 ? static_cast<double>(static_cast<int32_t>(rk) >> 2) : double_of(uint64_t{rk & 0xFFFFFFFCu} << 32);
  return rk & 1 ? value / 100 : value;
}

bool read_biff_formula(Biff version, ConstByteView tokens, ConstByteView extra, uint32_t column, uint32_t row, IBiffNames& names, String* out) {
  if (tokens.size() == 0) return false;
  return Reader(version, tokens, extra, column, row, names, out->allocator()).run(out);
}

bool write_biff_formula(Biff version, StringView formula, bool array, IBiffLinks& links, ByteBuffer* tokens, ByteBuffer* extra, bool* failed) {
  *failed = false;
  tokens->clear();
  extra->clear();
  FormulaTree tree(tokens->allocator());
  if (!tree.parse(formula)) return false;
  Writer writer(version, links, tokens, extra);
  const bool done = writer.run(tree, array);
  *failed = !writer.memory_ok();
  return done && !*failed;
}

}  // namespace spreadsheet
