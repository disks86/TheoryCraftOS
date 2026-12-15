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

// json() and its relatives, and the tables json_each() and json_tree().
#include "Database/Sqlite/Engine.hpp"
#include "Database/Sqlite/Json.hpp"
#include "Database/Sqlite/Numeric.hpp"
#include "Database/Sqlite/Run.hpp"

namespace database::sqlite {

namespace {

bool malformed(Call& c) { return c.fail("malformed JSON"); }

// An argument that is JSON, in its binary form.
struct JsonArgument {
  explicit JsonArgument(allocators::IAllocator& allocator) : scratch(allocator), made(allocator) {}
  String scratch;
  ByteBuffer made;
  ConstByteView json;
  JsonNode root;
  bool extended = false;
  uint64_t error = 0;

  // False: not JSON (then there is no fault), or no memory (Code::NoMem).
  bool parse(const Value& v, Fault& fault) {
    if (v.is_blob() && json_is_binary(v.bytes())) {
      json = v.bytes();
      return json_node(json, 0, json.size(), &root);
    }
    StringView text;
    if (!value_text(v, &scratch, &text)) [[unlikely]] return fault.set(Code::NoMem);
    if (!json_parse(text, &made, &extended, &error)) return error == UINT64_MAX ? fault.set(Code::NoMem) : false;
    json = made.view();
    return json_node(json, 0, json.size(), &root);
  }
  bool load(Call& c, const Value& v) { return parse(v, c.fault) || (c.fault.any() ? false : malformed(c)); }
};

bool bad_path(Call& c, StringView path) { return c.fail("bad JSON path: '", path, "'"); }

// Sets the answer to a text with what the functions give: JSON text, or the binary form.
bool give_json(Call& c, ConstByteView json, const JsonNode& node, bool binary) {
  if (binary) return c.result.copy(c.allocator, ValueType::Blob, StringView(json.subview(node.start, node.end - node.start)));
  String s(c.allocator);
  if (!json_text(json, node, c.engine.stack(), &s)) return malformed(c);
  if (!c.give_text(s)) [[unlikely]] return false;
  c.result.mark_json(true);
  return true;
}
bool give_all(Call& c, ConstByteView json) {
  JsonNode root;
  return json_node(json, 0, json.size(), &root) ? give_json(c, json, root, c.info.flags & kBinaryJson) : malformed(c);
}

// The value of a node for SQL. Arrays and objects stay JSON.
bool to_value(allocators::IAllocator& allocator, const StackLimit& stack, ConstByteView json, const JsonNode& n, bool binary, Value* out) {
  const StringView s(json.subview(n.body, n.end - n.body));
  out->set_null();
  switch (n.kind) {
    case JsonKind::Null: return true;
    case JsonKind::True: out->set_integer(1); return true;
    case JsonKind::False: out->set_integer(0); return true;
    case JsonKind::Integer: {
      int64_t v;
      const IntegerText how = read_integer(s, &v);
      if (how == IntegerText::Whole) return out->set_integer(v), true;
      double r;
      (void)read_real(s, &r);
      return out->set_real(r), how != IntegerText::None;
    }
    case JsonKind::Integer5: {
      const bool minus = !s.empty() && s[0] == '-';
      uint64_t i = s.empty() ? 0 : (s[0] == '-' || s[0] == '+' ? 3 : 2), v = 0;
      bool big = false;
      double r = 0;
      for (; i < s.size(); ++i) {
        const int32_t h = hex_digit(s[i]);
        if (h < 0) return false;
        big |= (v >> 60) != 0;
        v = v << 4 | static_cast<uint32_t>(h);
        r = r * 16 + h;
      }
      if (big || v > static_cast<uint64_t>(INT64_MAX)) out->set_real(minus ? -r : r);
      else out->set_integer(minus ? -static_cast<int64_t>(v) : static_cast<int64_t>(v));
      return true;
    }
    case JsonKind::Real: case JsonKind::Real5: {
      double r;
      if (s.empty()) return false;
      (void)read_real(s, &r);
      return out->set_real(r), true;
    }
    case JsonKind::Text: case JsonKind::TextEscaped: case JsonKind::Text5: case JsonKind::TextRaw: {
      String text(allocator);
      return json_unescape(json, n, &text) && out->copy_text(allocator, text.view());
    }
    case JsonKind::Array: case JsonKind::Object: {
      if (binary) return out->copy(allocator, ValueType::Blob, StringView(json.subview(n.start, n.end - n.start)));
      String text(allocator);
      if (!json_text(json, n, stack, &text) || !out->copy_text(allocator, text.view())) return false;
      out->mark_json(true);
      return true;
    }
  }
  return false;
}

// A value of SQL in binary form.
bool append_value(Call& c, const Value& v, ByteBuffer* out) {
  switch (v.type()) {
    case ValueType::Null: return json_append(out, JsonKind::Null, ConstByteView());
    case ValueType::Integer: case ValueType::Real: {
      String s(c.allocator);
      if (v.type() == ValueType::Real && is_infinite(v.real())) return json_append(out, JsonKind::Real, StringView(v.real() < 0 ? "-9e999" : "9e999").bytes());
      return append_value_text(&s, v) && json_append(out, v.type() == ValueType::Integer ? JsonKind::Integer : JsonKind::Real, s.view().bytes());
    }
    case ValueType::Text: {
      if (!v.is_json()) return json_append(out, JsonKind::TextRaw, v.bytes());
      JsonArgument a(c.allocator);
      return a.load(c, v) && out->append(a.json);
    }
    case ValueType::Blob:
      if (!json_is_binary(v.bytes())) return c.fail("JSON cannot hold BLOB values");
      return out->append(v.bytes());
  }
  return false;
}

bool fn_json(Call& c) {
  if (c.arg(0).is_null()) return true;
  JsonArgument a(c.allocator);
  return a.load(c, c.arg(0)) && give_json(c, a.json, a.root, c.info.flags & kBinaryJson);
}

bool fn_json_array(Call& c) {
  String s(c.allocator);
  if (!s.push_back('[')) [[unlikely]] return false;
  for (uint64_t i = 0; i < c.count(); ++i)
    if ((i && !s.push_back(',')) || !append_json_value(c, c.arg(i), &s)) return false;
  if (!s.push_back(']')) [[unlikely]] return false;
  if (c.info.flags & kBinaryJson) return give_binary_json(c, s.view());
  if (!c.give_text(s)) [[unlikely]] return false;
  c.result.mark_json(true);
  return true;
}

bool fn_json_object(Call& c) {
  if (c.count() % 2) return c.fail("json_object() requires an even number of arguments");
  String s(c.allocator);
  if (!s.push_back('{')) [[unlikely]] return false;
  for (uint64_t i = 0; i < c.count(); i += 2) {
    if (!c.arg(i).is_text()) return c.fail("json_object() labels must be TEXT");
    if ((i && !s.push_back(',')) || !json_quote(c.arg(i).text(), &s) || !s.push_back(':') || !append_json_value(c, c.arg(i + 1), &s)) return false;
  }
  if (!s.push_back('}')) [[unlikely]] return false;
  if (c.info.flags & kBinaryJson) return give_binary_json(c, s.view());
  if (!c.give_text(s)) [[unlikely]] return false;
  c.result.mark_json(true);
  return true;
}

// The path that -> and ->> mean: a number or a name may stand for "$[number]" and "$.name".
bool full_path(Call& c, const Value& v, bool short_forms, String* scratch, StringView* out) {
  StringView text;
  String number(c.allocator);
  if (!value_text(v, &number, &text)) [[unlikely]] return false;
  if (!text.empty() && text[0] == '$') return scratch->assign(text.substr(1)) && (*out = scratch->view(), true);
  if (!short_forms) return bad_path(c, text);
  bool plain = !text.empty();
  for (char x : text) plain &= is_digit(x) || (lower(x) >= 'a' && lower(x) <= 'z');
  bool ok;
  if (v.type() == ValueType::Integer) ok = scratch->append(text[0] == '-' ? "[#" : "[") && scratch->append(text) && scratch->push_back(']');
  else if (plain) ok = scratch->push_back('.') && scratch->append(text);
  else if (text.size() >= 3 && text[0] == '[' && text[text.size() - 1] == ']') ok = scratch->append(text);
  else ok = scratch->append(".\"") && scratch->append(text) && scratch->push_back('"');
  *out = scratch->view();
  return ok;
}

enum : uint32_t { kExtract = 0, kArrow = 1, kArrowText = 2 };

bool fn_json_extract(Call& c) {
  if (c.count() < 2 || c.arg(0).is_null()) return true;
  const bool binary = c.info.flags & kBinaryJson;
  JsonArgument a(c.allocator);
  if (!a.load(c, c.arg(0))) return false;
  String s(c.allocator);
  ByteBuffer body(c.allocator);
  if (!s.push_back('[')) [[unlikely]] return false;
  for (uint64_t i = 1; i < c.count(); ++i) {
    if (c.arg(i).is_null()) return true;
    String scratch(c.allocator);
    StringView path;
    if (!full_path(c, c.arg(i), c.info.data != kExtract, &scratch, &path)) return false;
    JsonNode n;
    uint64_t label;
    const JsonFind how = json_find(a.json, a.root, path, &n, &label);
    if (how == JsonFind::Malformed) return malformed(c);
    if (how == JsonFind::BadPath) {
      String text(c.allocator);
      return append_value_text(&text, c.arg(i)) && bad_path(c, text.view());
    }
    if (c.count() == 2) {
      if (how == JsonFind::Missing) return true;
      if (c.info.data == kArrow) return give_json(c, a.json, n, false);
      if (!to_value(c.allocator, c.engine.stack(), a.json, n, binary, &c.result)) return malformed(c);
      if (c.info.data == kArrowText) c.result.mark_json(false);
      return true;
    }
    if (binary) {
      if (how == JsonFind::Missing ? !json_append(&body, JsonKind::Null, ConstByteView()) : !body.append(a.json.subview(n.start, n.end - n.start))) [[unlikely]] return false;
      continue;
    }
    if (i > 1 && !s.push_back(',')) [[unlikely]] return false;
    if (how == JsonFind::Missing ? !s.append("null") : !json_text(a.json, n, c.engine.stack(), &s)) return malformed(c);
  }
  if (binary) {
    ByteBuffer all(c.allocator);
    return json_append(&all, JsonKind::Array, body.view()) && c.result.copy(c.allocator, ValueType::Blob, StringView(all.view()));
  }
  if (!s.push_back(']') || !c.give_text(s)) [[unlikely]] return false;
  c.result.mark_json(true);
  return true;
}

bool fn_json_edit(Call& c) {
  const JsonEdit how = static_cast<JsonEdit>(c.info.data);
  if (c.count() == 0) return true;
  const bool removes = how == JsonEdit::Remove;
  if (!removes && c.count() % 2 == 0)
    return c.fail("json_", how == JsonEdit::Set ? "set" : how == JsonEdit::Insert ? "insert" : "replace", "() needs an odd number of arguments");
  if (c.arg(0).is_null()) return true;
  JsonArgument a(c.allocator);
  if (!a.load(c, c.arg(0))) return false;
  ByteBuffer first(c.allocator), second(c.allocator), value(c.allocator);
  ByteBuffer* out = &first;
  ByteBuffer* other = &second;
  ConstByteView json = a.json;
  for (uint64_t i = 1; i < c.count(); i += removes ? 1 : 2) {
    if (c.arg(i).is_null()) {
      if (removes) return true;
      continue;
    }
    String scratch(c.allocator);
    StringView path;
    if (!full_path(c, c.arg(i), false, &scratch, &path)) return false;
    if (removes && path.empty()) return true;
    value.clear();
    if (!removes && !append_value(c, c.arg(i + 1), &value)) return false;
    JsonFind result;
    if (!json_edit(json, path, how, value.view(), out, &result)) [[unlikely]] return false;
    if (result == JsonFind::Malformed) return malformed(c);
    if (result == JsonFind::BadPath) {
      String text(c.allocator);
      return append_value_text(&text, c.arg(i)) && bad_path(c, text.view());
    }
    json = out->view();
    ByteBuffer* t = out;
    out = other;
    other = t;
  }
  return give_all(c, json);
}

bool fn_json_patch(Call& c) {
  JsonArgument a(c.allocator), b(c.allocator);
  ByteBuffer out(c.allocator);
  if (c.arg(0).is_null()) return true;
  if (!a.load(c, c.arg(0))) return false;
  if (c.arg(1).is_null()) return true;
  if (!b.load(c, c.arg(1))) return false;
  return json_merge(a.json, &a.root, b.json, b.root, c.engine.stack(), &out) ? give_all(c, out.view()) : malformed(c);
}

constexpr const char* kKindNames[] = {"null", "true", "false", "integer", "integer", "real", "real", "text", "text", "text", "text", "array", "object"};

// json_type() and json_array_length(): data 1.
bool fn_json_look(Call& c) {
  for (const Value& v : c.arguments)
    if (v.is_null()) return true;
  JsonArgument a(c.allocator);
  if (!a.load(c, c.arg(0))) return false;
  JsonNode n = a.root;
  if (c.count() > 1) {
    String scratch(c.allocator);
    StringView path;
    uint64_t label;
    if (!full_path(c, c.arg(1), false, &scratch, &path)) return false;
    const JsonFind how = json_find(a.json, a.root, path, &n, &label);
    if (how == JsonFind::Missing) return true;
    if (how == JsonFind::Malformed) return malformed(c);
    if (how == JsonFind::BadPath) return bad_path(c, c.arg(1).is_text() ? c.arg(1).text() : scratch.view());
  }
  if (c.info.data == 0) return c.result.borrow(ValueType::Text, kKindNames[static_cast<uint8_t>(n.kind)]), true;
  uint64_t count = 0;
  if (n.kind == JsonKind::Array && !json_count(a.json, n, &count)) return malformed(c);
  c.result.set_integer(static_cast<int64_t>(count));
  return true;
}

bool fn_json_valid(Call& c) {
  int64_t flags = 1;
  if (c.count() > 1) {
    flags = value_integer(c.arg(1), c.engine.encoding());
    if (flags < 1 || flags > 15) return c.fail("FLAGS parameter to json_valid() must be between 1 and 15");
  }
  const Value& v = c.arg(0);
  if (v.is_null()) return true;
  if (v.is_blob() && json_is_binary(v.bytes())) {
    c.result.set_bool((flags & 4) || ((flags & 8) && json_is_valid_binary(v.bytes(), c.engine.stack())));
    return true;
  }
  if ((flags & 3) == 0) return c.result.set_integer(0), true;
  JsonArgument a(c.allocator);
  const bool ok = a.parse(v, c.fault);
  if (c.fault.any()) [[unlikely]] return false;
  c.result.set_bool(ok && ((flags & 2) || !a.extended));
  return true;
}

bool fn_json_error_position(Call& c) {
  const Value& v = c.arg(0);
  if (v.is_null()) return true;
  if (v.is_blob() && json_is_binary(v.bytes())) return c.result.set_integer(json_is_valid_binary(v.bytes(), c.engine.stack()) ? 0 : 1), true;
  JsonArgument a(c.allocator);
  if (a.parse(v, c.fault)) return c.result.set_integer(0), true;
  if (c.fault.any()) [[unlikely]] return false;
  String scratch(c.allocator);
  StringView text;
  if (!value_text(v, &scratch, &text)) [[unlikely]] return false;
  int64_t place = 1;   // in characters
  for (uint64_t i = 0; i < a.error && i < text.size(); ++i) place += (static_cast<uint8_t>(text[i]) & 0xC0) != 0x80;
  c.result.set_integer(place);
  return true;
}

bool fn_json_quote(Call& c) {
  String s(c.allocator);
  if (!append_json_value(c, c.arg(0), &s) || !c.give_text(s)) return false;
  c.result.mark_json(true);
  return true;
}

bool fn_json_pretty(Call& c) {
  if (c.arg(0).is_null()) return true;
  JsonArgument a(c.allocator);
  String scratch(c.allocator), s(c.allocator);
  StringView indent("    ");
  if (!a.load(c, c.arg(0))) return false;
  if (c.count() > 1 && !c.arg(1).is_null() && !value_text(c.arg(1), &scratch, &indent)) [[unlikely]] return false;
  return json_pretty(a.json, a.root, c.engine.stack(), indent, 0, &s) ? c.give_text(s) : malformed(c);
}

bool no_call(Call&) { return true; }

constexpr uint8_t kText = kSubtype, kBinary = kSubtype | kBinaryJson;
constexpr uint32_t edit(JsonEdit e) { return static_cast<uint32_t>(e); }
constexpr FunctionInfo kJson[] = {
    {"->", 2, 2, kText, Aggregate::None, fn_json_extract, kArrow},
    {"->>", 2, 2, 0, Aggregate::None, fn_json_extract, kArrowText},
    {"json", 1, 1, kText, Aggregate::None, fn_json, 0},
    {"json_array", 0, -1, kText, Aggregate::None, fn_json_array, 0},
    {"json_array_length", 1, 2, 0, Aggregate::None, fn_json_look, 1},
    {"json_error_position", 1, 1, 0, Aggregate::None, fn_json_error_position, 0},
    {"json_extract", 0, -1, kText, Aggregate::None, fn_json_extract, kExtract},
    {"json_group_array", 1, 1, kText, Aggregate::JsonArray, no_call, 0},
    {"json_group_object", 2, 2, kText, Aggregate::JsonObject, no_call, 0},
    {"json_insert", 0, -1, kText, Aggregate::None, fn_json_edit, edit(JsonEdit::Insert)},
    {"json_object", 0, -1, kText, Aggregate::None, fn_json_object, 0},
    {"json_patch", 2, 2, kText, Aggregate::None, fn_json_patch, 0},
    {"json_pretty", 1, 2, 0, Aggregate::None, fn_json_pretty, 0},
    {"json_quote", 1, 1, kText, Aggregate::None, fn_json_quote, 0},
    {"json_remove", 0, -1, kText, Aggregate::None, fn_json_edit, edit(JsonEdit::Remove)},
    {"json_replace", 0, -1, kText, Aggregate::None, fn_json_edit, edit(JsonEdit::Replace)},
    {"json_set", 0, -1, kText, Aggregate::None, fn_json_edit, edit(JsonEdit::Set)},
    {"json_type", 1, 2, 0, Aggregate::None, fn_json_look, 0},
    {"json_valid", 1, 2, 0, Aggregate::None, fn_json_valid, 0},
    {"jsonb", 1, 1, kBinary, Aggregate::None, fn_json, 0},
    {"jsonb_array", 0, -1, kBinary, Aggregate::None, fn_json_array, 0},
    {"jsonb_extract", 0, -1, kBinary, Aggregate::None, fn_json_extract, kExtract},
    {"jsonb_group_array", 1, 1, kBinary, Aggregate::JsonArray, no_call, 0},
    {"jsonb_group_object", 2, 2, kBinary, Aggregate::JsonObject, no_call, 0},
    {"jsonb_insert", 0, -1, kBinary, Aggregate::None, fn_json_edit, edit(JsonEdit::Insert)},
    {"jsonb_object", 0, -1, kBinary, Aggregate::None, fn_json_object, 0},
    {"jsonb_patch", 2, 2, kBinary, Aggregate::None, fn_json_patch, 0},
    {"jsonb_remove", 0, -1, kBinary, Aggregate::None, fn_json_edit, edit(JsonEdit::Remove)},
    {"jsonb_replace", 0, -1, kBinary, Aggregate::None, fn_json_edit, edit(JsonEdit::Replace)},
    {"jsonb_set", 0, -1, kBinary, Aggregate::None, fn_json_edit, edit(JsonEdit::Set)},
};

}  // namespace

ArrayView<const FunctionInfo> json_functions() { return ArrayView<const FunctionInfo>(kJson); }

bool append_json_value(Call& c, const Value& v, String* out) {
  switch (v.type()) {
    case ValueType::Null: return out->append("null");
    case ValueType::Integer: return append_value_text(out, v);
    case ValueType::Real:
      if (is_infinite(v.real())) return out->append(v.real() < 0 ? "-9.0e+999" : "9.0e+999");
      return append_value_text(out, v);
    case ValueType::Text: return v.is_json() ? out->append(v.text()) : json_quote(v.text(), out);
    case ValueType::Blob: {
      JsonNode root;
      if (!json_is_binary(v.bytes()) || !json_node(v.bytes(), 0, v.bytes().size(), &root)) return c.fail("JSON cannot hold BLOB values");
      return json_text(v.bytes(), root, c.engine.stack(), out) || malformed(c);
    }
  }
  return false;
}

bool give_binary_json(Call& c, StringView text) {
  ByteBuffer made(c.allocator);
  bool extended;
  uint64_t error;
  if (!json_parse(text, &made, &extended, &error)) return error == UINT64_MAX ? false : malformed(c);
  return c.result.copy(c.allocator, ValueType::Blob, StringView(made.view()));
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// json_each() and json_tree()

namespace {

class JsonRows {
 public:
  JsonRows(Frame& frame, bool tree, RowSink& sink) : frame_(frame), allocator_(frame.allocator()), argument_(frame.allocator()), path_(frame.allocator()), tree_(tree), sink_(sink) {}

  Flow run(ArrayView<const Value> arguments) {
    Fault& fault = frame_.fault();
    if (arguments.empty() || arguments[0].is_null()) return Flow::Go;
    json_value_ = &arguments[0];
    if (!argument_.parse(arguments[0], fault)) {
      if (!fault.any()) (void)fault.set(Code::Error, "malformed JSON");
      return Flow::Fail;
    }
    JsonNode start = argument_.root;
    uint64_t label = 0;
    String scratch(allocator_);
    StringView root("$");
    if (arguments.size() > 1) {
      if (arguments[1].is_null()) return Flow::Go;
      if (!value_text(arguments[1], &scratch, &root)) [[unlikely]] return Flow::Fail;
      const JsonFind how = root.empty() || root[0] != '$' ? JsonFind::BadPath : json_find(argument_.json, argument_.root, root.substr(1), &start, &label);
      if (how == JsonFind::Missing) return Flow::Go;
      if (how == JsonFind::BadPath) return fault.set(Code::Error, "bad JSON path: '", root, "'"), Flow::Fail;
      if (how == JsonFind::Malformed) return fault.set(Code::Error, "malformed JSON"), Flow::Fail;
    }
    if (!path_.assign(root)) [[unlikely]] return Flow::Fail;
    root_value_.borrow(ValueType::Text, root);
    if (!tree_ && start.kind >= JsonKind::Array) return children(start, start.start, false);
    // The first row is the value itself. Its name is the last step of the path.
    uint64_t parent = path_.size();
    Value key;
    if (tree_ && root.size() >= 2) {
      for (parent = root.size(); parent-- > 1;) {
        if (root[parent] != '[' && root[parent] != '.') continue;
        JsonNode above;
        uint64_t ignored;
        if (json_find(argument_.json, argument_.root, root.substr(1, parent - 1), &above, &ignored) != JsonFind::Found) continue;
        if (above.body == (label ? label : start.start)) break;   // (as SQLite looks for it: only the first member is found to belong to it)
      }
      if (parent == 0) parent = 1;
      const StringView last = root.substr(parent);
      int64_t number = 0;
      if (last.empty()) {
      } else if (last[0] == '[') {
        (void)read_integer(last.substr(1), &number);
        key.set_integer(number);
      } else if (last.size() > 1 && last[1] == '"') {
        if (!key.copy_text(allocator_, last.substr(2, last.size() > 3 ? last.size() - 3 : 0))) [[unlikely]] return Flow::Fail;
      } else if (!key.copy_text(allocator_, last.substr(1))) {
        return Flow::Fail;
      }
    }
    const uint64_t id = label ? label : start.start;
    const Flow flow = give(start, key, id, -1, path_.view(), path_.view().first(parent));
    return flow == Flow::Go && tree_ && start.kind >= JsonKind::Array ? children(start, id, true) : flow;
  }

 private:
  Flow malformed() { return frame_.fault().set(Code::Error, "malformed JSON"), Flow::Fail; }

  Flow give(const JsonNode& n, const Value& key, uint64_t id, int64_t parent, StringView full, StringView path) {
    Value row[10];
    row[0] = key;
    if (!to_value(allocator_, frame_.engine().stack(), argument_.json, n, false, &row[1])) return malformed();
    row[2].borrow(ValueType::Text, kKindNames[static_cast<uint8_t>(n.kind)]);
    if (n.kind < JsonKind::Array) row[3] = row[1];
    row[4].set_integer(static_cast<int64_t>(id));
    if (parent >= 0) row[5].set_integer(parent);
    row[6].borrow(ValueType::Text, full);
    row[7].borrow(ValueType::Text, path);
    row[8] = *json_value_;
    row[9] = root_value_;
    return sink_.row(ArrayView<const Value>(row, 10));
  }

  Flow children(const JsonNode& parent, uint64_t parent_id, bool deep) {
    if (!frame_.engine().stack().enough()) [[unlikely]] return malformed();
    const bool object = parent.kind == JsonKind::Object;
    const uint64_t length = path_.size();
    int64_t number = 0;
    for (uint64_t i = parent.body; i < parent.end; ++number) {
      JsonNode name, value;
      Value key;
      if (!json_node(argument_.json, i, parent.end, &value)) return malformed();
      const uint64_t id = i;
      if (object) {
        name = value;
        if (!is_json_text(name.kind) || !json_node(argument_.json, name.end, parent.end, &value)) return malformed();
        const StringView raw(argument_.json.subview(name.body, name.end - name.body));
        bool plain = !raw.empty();
        for (char c : raw) plain &= is_digit(c) || (lower(c) >= 'a' && lower(c) <= 'z');
        if (!to_value(allocator_, frame_.engine().stack(), argument_.json, name, false, &key)) return malformed();
        if (!path_.append(plain ? "." : ".\"") || !path_.append(raw) || (!plain && !path_.push_back('"'))) [[unlikely]] return Flow::Fail;
      } else {
        key.set_integer(number);
        if (!path_.push_back('[') || !path_.append_int(number) || !path_.push_back(']')) [[unlikely]] return Flow::Fail;
      }
      i = value.end;
      Flow flow = give(value, key, id, deep ? static_cast<int64_t>(parent_id) : -1, path_.view(), path_.view().first(length));
      if (flow == Flow::Go && deep && value.kind >= JsonKind::Array) flow = children(value, id, true);
      if (flow != Flow::Go) return flow;
      path_.truncate(length);
    }
    return Flow::Go;
  }

  Frame& frame_;
  allocators::IAllocator& allocator_;
  JsonArgument argument_;
  const Value* json_value_ = nullptr;
  Value root_value_;
  String path_;
  bool tree_;
  RowSink& sink_;
};

}  // namespace

Flow builtin_rows(Frame& frame, const Table* table, ArrayView<const Value> arguments, RowSink& sink) {
  if (table->builtin == Builtin::Pragma) {
    // The arguments are the pragma's own (if it takes one) and the database.
    const uint64_t hidden = arguments.size();
    const Value* argument = hidden > 1 ? &arguments[0] : nullptr;
    String scratch(frame.allocator());
    StringView schema;
    if (hidden && !arguments[hidden - 1].is_null() && !value_text(arguments[hidden - 1], &scratch, &schema)) [[unlikely]] return Flow::Fail;
    return frame.engine().pragma_rows(table->builtin_id, schema, argument && !argument->is_null() ? argument : nullptr, sink) ? Flow::Go : Flow::Fail;
  }
  UniquePointer<JsonRows> rows = UniquePointer<JsonRows>::make(frame.allocator(), frame, table->builtin == Builtin::JsonTree, sink);
  return rows ? rows->run(arguments) : Flow::Fail;
}

}  // namespace database::sqlite
