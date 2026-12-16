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

#include "Ai/Tools.hpp"
#include "FileSystem/Path.hpp"
#include "FileSystem/SystemLayout.hpp"
#include "Math/FloatMath.hpp"
#include "Utility/ByteBuffer.hpp"

namespace ai {

namespace {

// Rounding without the C library, which the kernel does not have. (Numbers from 2^52 on, infinities and NaN are what they are; the sign of -0 does not matter here.)
double whole_part(double x) { return __builtin_fabs(x) < 4503599627370496.0 ? static_cast<double>(static_cast<int64_t>(x)) : x; }
double round_down(double x) {
  const double whole = whole_part(x);
  return whole - (whole > x);
}
double round_up(double x) {
  const double whole = whole_part(x);
  return whole + (whole < x);
}

namespace layout = filesystem::layout;
using filesystem::Status;

enum class Group : uint8_t { Always, Files, Applications, Web };
struct Tool {
  StringView name;
  Group group;
  StringView definition;      // the "function" object
};
constexpr Tool kTools[] = {
    {"get_time", Group::Always, R"({"name":"get_time","description":"Tells the current local date, weekday and time.","parameters":{"type":"object","properties":{}}})"},
    {"calculate", Group::Always,
     R"({"name":"calculate","description":"Works out an arithmetic expression exactly. Use it for any calculation.","parameters":{"type":"object","properties":{"expression":{"type":"string","description":"For example: (12.5 + 3) * 4 ^ 2 or sqrt(2) * pi"}},"required":["expression"]}})"},
    {"get_system_information", Group::Always,
     R"({"name":"get_system_information","description":"Tells about this computer: processor, memory, graphics, and the operating system.","parameters":{"type":"object","properties":{}}})"},
    {"list_folder", Group::Files,
     R"({"name":"list_folder","description":"Lists the files and folders in a folder. The user's files are in /Desktop (with Documents, Downloads, Pictures, Video and Audio in it).","parameters":{"type":"object","properties":{"path":{"type":"string","description":"For example: /Desktop/Documents"}},"required":["path"]}})"},
    {"find_files", Group::Files,
     R"({"name":"find_files","description":"Looks for files and folders whose name contains a text, in a folder and everything below it.","parameters":{"type":"object","properties":{"name":{"type":"string","description":"A part of the name, for example: report or .txt"},"folder":{"type":"string","description":"Where to look. Default: /Desktop"}},"required":["name"]}})"},
    {"read_file", Group::Files,
     R"({"name":"read_file","description":"Reads a text file.","parameters":{"type":"object","properties":{"path":{"type":"string","description":"The whole path, for example: /Desktop/Documents/letter.txt"},"first_line":{"type":"integer","description":"The line to start at, for long files. Default: 1"}},"required":["path"]}})"},
    {"write_file", Group::Files,
     R"({"name":"write_file","description":"Writes a text file: makes a new one, replaces one, or adds to its end.","parameters":{"type":"object","properties":{"path":{"type":"string","description":"The whole path, for example: /Desktop/Documents/letter.txt"},"content":{"type":"string","description":"The text"},"append":{"type":"boolean","description":"true: add to the end of the file instead of replacing it"}},"required":["path","content"]}})"},
    {"create_folder", Group::Files,
     R"({"name":"create_folder","description":"Makes a new folder.","parameters":{"type":"object","properties":{"path":{"type":"string"}},"required":["path"]}})"},
    {"list_applications", Group::Applications,
     R"({"name":"list_applications","description":"Lists the applications of this computer that can be opened.","parameters":{"type":"object","properties":{}}})"},
    {"list_open_applications", Group::Applications,
     R"({"name":"list_open_applications","description":"Lists the windows that are open, with their numbers.","parameters":{"type":"object","properties":{}}})"},
    {"open_application", Group::Applications,
     R"({"name":"open_application","description":"Opens an application, for example Calculator, Text Editor, Calendar, Web Browser or File Explorer.","parameters":{"type":"object","properties":{"name":{"type":"string"}},"required":["name"]}})"},
    {"close_application", Group::Applications,
     R"({"name":"close_application","description":"Closes an open window.","parameters":{"type":"object","properties":{"window":{"type":"string","description":"Its number or title from list_open_applications"}},"required":["window"]}})"},
    {"list_controls", Group::Applications,
     R"({"name":"list_controls","description":"Lists the controls in an open window (buttons, text boxes, menus, lists) with their numbers and what they hold. With a control: all its properties and items.","parameters":{"type":"object","properties":{"window":{"type":"string","description":"Its number or title from list_open_applications"},"control":{"type":"string","description":"Its number or name from list_controls"},"start":{"type":"integer","description":"The line to start at, for long lists. Default: 1"}},"required":["window"]}})"},
    {"click_control", Group::Applications,
     R"({"name":"click_control","description":"Clicks a control in an open window, or an item in it (a menu item, a row, a tab).","parameters":{"type":"object","properties":{"window":{"type":"string","description":"Its number or title from list_open_applications"},"control":{"type":"string","description":"Its number or name from list_controls"},"item":{"type":"string","description":"The item in the control, for example: File > Save"},"button":{"type":"string","enum":["left","right","middle"]},"double":{"type":"boolean","description":"true: a double click"},"x":{"type":"integer","description":"Where on the control. Default: its middle"},"y":{"type":"integer"}},"required":["window"]}})"},
    {"type_text", Group::Applications,
     R"({"name":"type_text","description":"Types text into a control of an open window, as the keyboard does. A new line presses Enter.","parameters":{"type":"object","properties":{"window":{"type":"string","description":"Its number or title from list_open_applications"},"control":{"type":"string","description":"Its number or name from list_controls"},"text":{"type":"string"},"replace":{"type":"boolean","description":"true: in place of the text that is there"}},"required":["window","text"]}})"},
    {"press_keys", Group::Applications,
     R"({"name":"press_keys","description":"Presses keys in an open window, one after the other.","parameters":{"type":"object","properties":{"window":{"type":"string","description":"Its number or title from list_open_applications"},"control":{"type":"string","description":"Its number or name from list_controls"},"keys":{"type":"string","description":"For example: ctrl+s or down down enter"}},"required":["window","keys"]}})"},
    {"read_web_page", Group::Web,
     R"({"name":"read_web_page","description":"Fetches a page from the web and gives its text.","parameters":{"type":"object","properties":{"url":{"type":"string","description":"For example: https://en.wikipedia.org/wiki/Paris"}},"required":["url"]}})"},
};

const Tool* tool_named(StringView name) {
  for (const Tool& t : kTools)
    if (t.name == name) return &t;
  return nullptr;
}

// What a tool call says to do with an application. `numbers`: for a window or control given as a number instead of as text.
bool action_of(StringView name, const Value& arguments, String (&numbers)[3], ApplicationAction* out) {
  using Kind = ApplicationAction::Kind;
  uint32_t used = 0;
  const auto text = [&](const char* key) -> StringView {
    const Value& v = arguments.get(key);
    if (!v.is_int()) return v.as_text();
    String& number = numbers[used++];
    number.clear();
    return number.append_int(v.as_int()) ? number.view() : StringView();
  };
  out->window = text("window"), out->control = text("control"), out->item = text("item");
  out->kind = name == "close_application" ? Kind::Close : name == "click_control" ? Kind::Click : name == "type_text" ? Kind::Type : name == "press_keys" ? Kind::Press : Kind::Look;
  out->text = arguments.get(out->kind == Kind::Type ? "text" : "keys").as_text();
  const StringView button = arguments.get("button").as_text();
  out->button = button == "right" ? ApplicationAction::Button::Right : button == "middle" ? ApplicationAction::Button::Middle : ApplicationAction::Button::Left;
  out->twice = arguments.get("double").as_bool(), out->replace = arguments.get("replace").as_bool();
  out->has_point = arguments.get("x").is_number() && arguments.get("y").is_number();
  const auto within = [](int64_t v) { return static_cast<int32_t>(v < -1 ? -1 : v > INT32_MAX ? INT32_MAX : v); };
  out->x = within(arguments.get("x").as_int()), out->y = within(arguments.get("y").as_int());
  const int64_t start = arguments.get("start").as_int(1);
  out->start = start < 1 ? 1 : static_cast<uint64_t>(start);
  return name == "close_application" || name == "list_controls" || name == "click_control" || name == "type_text" || name == "press_keys";
}

constexpr uint32_t kMaxEntries = 200, kMaxFound = 50, kMaxLookedAt = 20000, kMaxDepth = 12;
constexpr uint64_t kMaxPage = 4 << 20, kMaxWritten = 4 << 20;

char lower(char c) { return static_cast<uint32_t>(c - 'A') < 26 ? static_cast<char>(c + 32) : c; }
// The most bytes up to `most` that end with a whole character.
uint64_t whole_characters(StringView text, uint64_t most) {
  if (text.size() <= most) return text.size();
  while (most > 0 && (static_cast<uint8_t>(text[most]) & 0xC0) == 0x80) --most;
  return most;
}
bool contains_any_case(StringView text, StringView part) {
  for (uint64_t i = 0; i + part.size() <= text.size(); ++i) {
    uint64_t n = 0;
    while (n < part.size() && lower(text[i + n]) == lower(part[n])) ++n;
    if (n == part.size()) return true;
  }
  return false;
}

// Whether `path` is `folder` or below it, as a file system that ignores case sees it.
bool is_within(StringView path, StringView folder) {
  if (path.size() < folder.size() || (path.size() > folder.size() && path[folder.size()] != '/')) return false;
  for (uint64_t i = 0; i < folder.size(); ++i)
    if (lower(path[i]) != lower(folder[i])) return false;
  return true;
}

bool say_size(uint64_t bytes, String* out) {
  if (bytes < 1024) return out->append_uint(bytes) && out->append(" bytes");
  if (bytes < (1 << 20)) return out->append_uint((bytes + 512) >> 10) && out->append(" KB");
  return out->append_uint((bytes + (1 << 19)) >> 20) && out->append(" MB");
}

StringView why(Status status) {
  switch (status) {
    case Status::NotFound: return "it does not exist";
    case Status::AlreadyExists: return "it exists already";
    case Status::ReadOnly: return "it is read-only";
    case Status::NoSpace: return "the disk is full";
    case Status::InvalidPath: return "the path is not valid";
    default: return "of a file system error";
  }
}
bool failed(String* out, StringView what, StringView path, StringView reason) {
  out->clear();
  (void)(out->append(what) && out->append(" ") && out->append(path) && out->append(" because ") && out->append(reason) && out->append("."));
  return false;
}

// --- Arithmetic -------------------------------------------------------------

class Calculation {
 public:
  explicit Calculation(StringView text) : rest_(text) {}
  bool run(double* out) {
    *out = sum();
    skip();
    return ok_ && rest_.empty() && *out - *out == 0;      // (neither infinite nor undefined)
  }

 private:
  static constexpr uint32_t kMaxNesting = 64;
  void skip() {
    while (!rest_.empty() && (rest_[0] == ' ' || rest_[0] == '\n' || rest_[0] == '\t')) rest_ = rest_.without_prefix(1);
  }
  bool take(StringView what) {
    skip();
    const bool there = rest_.starts_with(what);
    if (there) rest_ = rest_.without_prefix(what.size());
    return there;
  }
  double fail() {
    ok_ = false;
    return 0;
  }
  double sum() {
    double value = product();
    while (ok_) {
      if (take("+")) value += product();
      else if (take("-") || take("\xE2\x88\x92")) value -= product();
      else break;
    }
    return value;
  }
  double product() {
    double value = sign();
    while (ok_) {
      if (take("**")) return fail();      // (power() has taken those it could)
      if (take("*") || take("\xC3\x97")) value *= sign();
      else if (take("/") || take("\xC3\xB7")) {
        const double by = sign();
        if (by == 0) return fail();
        value /= by;
      } else if (take("%")) {
        const double by = sign();
        if (by == 0) return fail();
        value -= whole_part(value / by) * by;
      } else break;
    }
    return value;
  }
  double sign() {
    if (++depth_ > kMaxNesting) return fail();
    const double value = take("-") ? -sign() : take("+") ? sign() : power();
    --depth_;
    return value;
  }
  double power() {
    const double base = atom();
    if (!take("^") && !take("**")) return base;
    const double exponent = sign();      // (to the right first: 2 ^ 3 ^ 2 is 2 ^ 9)
    const double whole = whole_part(exponent);
    if (whole == exponent && whole >= -1024 && whole <= 1024) {      // exact for whole powers of whole numbers
      double value = 1, factor = base;
      for (uint32_t n = static_cast<uint32_t>(whole < 0 ? -whole : whole); n; n >>= 1, factor *= factor)
        if (n & 1) value *= factor;
      return whole < 0 ? (value == 0 ? fail() : 1 / value) : value;
    }
    return base < 0 ? fail() : fmath::pow(base, exponent);
  }
  double atom() {
    skip();
    if (take("(")) {
      if (++depth_ > kMaxNesting) return fail();
      const double value = sum();
      --depth_;
      return take(")") ? value : fail();
    }
    if (!rest_.empty() && (static_cast<uint32_t>(rest_[0] - '0') < 10 || rest_[0] == '.')) return number();
    uint64_t n = 0;
    while (n < rest_.size() && static_cast<uint32_t>(lower(rest_[n]) - 'a') < 26) ++n;
    const StringView name = rest_.first(n);
    rest_ = rest_.without_prefix(n);
    if (name == "pi") return 3.14159265358979323846;
    if (name == "e") return 2.71828182845904523536;
    if (n == 0 || !take("(") || ++depth_ > kMaxNesting) return fail();
    const double x = sum();
    --depth_;
    if (!take(")")) return fail();
    if (name == "sqrt") return x < 0 ? fail() : fmath::sqrt(x);
    if (name == "abs") return x < 0 ? -x : x;
    if (name == "ln") return x <= 0 ? fail() : fmath::ln(x);
    if (name == "log") return x <= 0 ? fail() : fmath::ln(x) / 2.302585092994045684;
    if (name == "exp") return fmath::exp(x);
    if (name == "sin") return fmath::sin(x);
    if (name == "cos") return fmath::cos(x);
    if (name == "tan") return fmath::tan(x);
    if (name == "floor") return round_down(x);
    if (name == "ceil") return round_up(x);
    if (name == "round") return round_down(x + 0.5);
    return fail();
  }
  double number() {      // (with commas between thousands, as people write them)
    double value = 0;
    uint64_t at = 0;
    const auto digit = [&](uint64_t i) { return i < rest_.size() && static_cast<uint32_t>(rest_[i] - '0') < 10; };
    while (digit(at) || (at && at < rest_.size() && rest_[at] == ',' && digit(at + 1) && digit(at + 2) && digit(at + 3) && !digit(at + 4))) {
      if (rest_[at] != ',') value = value * 10 + (rest_[at] - '0');
      ++at;
    }
    if (at < rest_.size() && rest_[at] == '.') {
      ++at;
      double digits = 0, unit = 1;
      for (; digit(at); ++at)
        if (unit < 1e18) digits = digits * 10 + (rest_[at] - '0'), unit *= 10;
      value += digits / unit;
    }
    if (at < rest_.size() && (rest_[at] == 'e' || rest_[at] == 'E') && (digit(at + 1) || (at + 1 < rest_.size() && (rest_[at + 1] == '-' || rest_[at + 1] == '+') && digit(at + 2)))) {
      const bool minus = rest_[at + 1] == '-';
      at += digit(at + 1) ? 1 : 2;
      uint32_t exponent = 0;
      for (; digit(at); ++at) exponent = exponent < 1000 ? exponent * 10 + static_cast<uint32_t>(rest_[at] - '0') : exponent;
      for (uint32_t i = 0; i < exponent && i < 400; ++i) value = minus ? value / 10 : value * 10;
    }
    rest_ = rest_.without_prefix(at);
    return value;
  }

  StringView rest_;
  uint32_t depth_ = 0;
  bool ok_ = true;
};

}  // namespace

bool calculate(StringView expression, double* out) { return Calculation(expression).run(out); }

bool clean_path(StringView path, String* out) {
  out->clear();
  for (const char c : path)
    if (static_cast<uint8_t>(c) < ' ') return false;      // (a line break could make the question the user is asked say something else)
  if (path.starts_with("~")) {
    if (!out->append(layout::kDesktop)) [[unlikely]] return false;
    path = path.without_prefix(1);
  }
  StringView component;
  while (filesystem::next_component(&path, &component)) {
    if (filesystem::is_dot(component)) continue;
    if (!filesystem::valid_name(component) || !out->push_back('/') || !out->append(component)) return false;
  }
  return !out->empty() || out->push_back('/');
}

bool page_text(StringView html, uint64_t limit, String* out) {
  out->clear();
  bool blank = true;       // (the output ends with a blank, or is empty)
  const auto put = [&](char c) {
    const bool space = c == ' ' || c == '\n' || c == '\t' || c == '\r';
    if (space && blank) return true;
    blank = space;
    return out->push_back(space ? (c == '\n' ? '\n' : ' ') : c);
  };
  while (!html.empty() && out->size() < limit) {
    if (html[0] == '<') {
      if (html.starts_with("<!--")) {
        const uint64_t end = html.find("-->");
        html = end == StringView::npos ? StringView() : html.without_prefix(end + 3);
        continue;
      }
      uint64_t n = 1;
      const bool closing = html.size() > 1 && html[1] == '/';
      n += closing;
      const uint64_t start = n;
      while (n < html.size() && (static_cast<uint32_t>(lower(html[n]) - 'a') < 26 || static_cast<uint32_t>(html[n] - '0') < 10)) ++n;
      char name[12] = {};
      for (uint64_t i = start; i < n && i - start < sizeof(name) - 1; ++i) name[i - start] = lower(html[i]);
      const StringView tag(name);
      const uint64_t end = html.find('>');
      html = end == StringView::npos ? StringView() : html.without_prefix(end + 1);
      if (!closing && (tag == "script" || tag == "style" || tag == "svg" || tag == "noscript" || tag == "head")) {      // skipped with everything in it
        char close[16] = "</";
        for (uint64_t i = 0; i < tag.size(); ++i) close[i + 2] = tag[i];
        while (!html.empty() && !(html[0] == '<' && contains_any_case(html.first(html.size() < tag.size() + 2 ? html.size() : tag.size() + 2), StringView(close)))) html = html.without_prefix(1);
        continue;
      }
      constexpr const char* kInline[] = {"a", "b", "i", "em", "strong", "span", "code", "sup", "sub", "u", "small", "font", "abbr", "cite", "q", "mark", "img", "bdi"};
      bool within_line = false;
      for (const char* const t : kInline) within_line |= tag == t;
      if (!within_line) {
        blank = blank && !out->empty() && out->view()[out->size() - 1] == '\n' ? true : out->empty();
        if (!put('\n')) [[unlikely]] return false;
      }
      continue;
    }
    if (html[0] == '&') {
      constexpr struct { const char *name, *text; } kEntities[] = {{"&amp;", "&"}, {"&lt;", "<"}, {"&gt;", ">"}, {"&quot;", "\""}, {"&#39;", "'"}, {"&apos;", "'"}, {"&nbsp;", " "}, {"&#160;", " "},
                                                                   {"&ndash;", "-"}, {"&mdash;", "-"}, {"&hellip;", "..."}, {"&rsquo;", "'"}, {"&lsquo;", "'"}, {"&ldquo;", "\""}, {"&rdquo;", "\""}};
      bool known = false;
      for (const auto& e : kEntities) {
        if (!html.starts_with(e.name)) continue;
        for (const char c : StringView(e.text))
          if (!put(c)) [[unlikely]] return false;
        html = html.without_prefix(StringView(e.name).size());
        known = true;
        break;
      }
      if (known) continue;
    }
    if (!put(html[0] == '\n' ? ' ' : html[0])) [[unlikely]] return false;
    html = html.without_prefix(1);
  }
  return true;
}

// --- ToolBox ----------------------------------------------------------------

Value ToolBox::definitions(const ToolChoice& choice) const {
  Value list = Value::array(allocator_);
  for (const Tool& t : kTools) {
    const bool there = t.name == "get_time" ? host_.now != nullptr : t.name == "get_system_information" ? host_.describe_system != nullptr : t.group == Group::Always ? true
                       : t.group == Group::Files ? choice.files && host_.files : t.group == Group::Applications ? choice.applications && host_.applications : choice.web && host_.network;
    if (!there) continue;
    Value tool = Value::object(allocator_), function = parse_json(allocator_, t.definition);
    if (!function.is_object() || !tool.set_text("type", "function") || !tool.set("function", function) || !list.push(tool)) [[unlikely]] return Value();
  }
  return list;
}

ToolBox::Ask ToolBox::check(const ToolChoice& choice, StringView name, const Value& arguments, String* question, ArrayView<const uint32_t> granted, uint32_t* grants) const {
  question->clear();
  if (grants) *grants = 0;
  const auto refuse = [&](StringView a, StringView b = StringView(), StringView c = StringView()) {
    question->clear();
    (void)(question->append(a) && question->append(b) && question->append(c));
    return Ask::Refused;
  };
  const Tool* tool = tool_named(name);
  const Value offered = definitions(choice);
  bool on_offer = false;
  for (uint64_t i = 0; i < offered.size(); ++i) on_offer |= offered.at(i).get("function").get("name").as_text() == name;
  if (!tool || !on_offer) return refuse("There is no tool called \"", name, "\".");
  const Value schema = parse_json(allocator_, tool->definition);
  const Value& required = schema.get("parameters").get("required");
  for (uint64_t i = 0; i < required.size(); ++i) {
    const StringView key = required.at(i).as_text();
    const Value& given = arguments.get(key);
    const bool may_be_empty = (name == "write_file" && key == "content") || (name == "type_text" && key == "text"), may_be_number = key == "window";
    if (given.as_text().empty() && !(may_be_empty && given.is_text()) && !(may_be_number && given.is_int()))
      return refuse("The argument \"", required.at(i).as_text(), "\" is missing.");
  }
  if (tool->group == Group::Web) {
    const StringView url = arguments.get("url").as_text();
    if (!url.starts_with("https://") && !url.starts_with("http://")) return refuse("Only addresses that start with https:// or http:// can be fetched.");
    for (const char c : url)
      if (static_cast<uint8_t>(c) <= ' ' || static_cast<uint8_t>(c) > 126) return refuse("That is not a valid address.");
    return question->append("Fetch this page from the web?\n") && question->append(url) ? Ask::Yes : Ask::Refused;
  }
  if (tool->group == Group::Applications) {
    String numbers[3] = {String(allocator_), String(allocator_), String(allocator_)};
    ApplicationAction action;
    if (!action_of(name, arguments, numbers, &action)) return Ask::No;
    uint32_t window = 0;
    const IApplications::Consent consent = host_.applications->check(action, granted, question, &window);
    if (grants) *grants = window;
    return consent == IApplications::Consent::NotNeeded ? (question->clear(), Ask::No) : consent == IApplications::Consent::Ask ? Ask::Yes : Ask::Refused;
  }
  if (tool->group != Group::Files) return Ask::No;
  const StringView given = name == "find_files" ? (arguments.get("folder").as_text().empty() ? StringView(layout::kDesktop) : arguments.get("folder").as_text()) : arguments.get("path").as_text();
  String path(allocator_);
  if (!clean_path(given, &path)) return refuse("The path \"", given, "\" is not valid: it must be a whole path without \"..\".");
  if (is_within(path, layout::kAssistantFolder)) return refuse("The assistant's own files cannot be used.");
  const bool changes = name == "write_file" || name == "create_folder";
  if (!changes && is_within(path, layout::kDesktop)) return Ask::No;
  filesystem::DirectoryEntry entry;
  const bool exists = host_.files->stat(path, &entry) == Status::Ok;
  const StringView what = name == "create_folder" ? "Make this folder?\n" : name == "write_file" ? (exists ? (arguments.get("append").as_bool() ? "Add text to the end of this file?\n" : "Replace everything in this file?\n") : "Write this new file?\n")
                          : name == "read_file" ? "Read this file, which is outside your own files?\n" : "Look through this folder, which is outside your own files?\n";
  return question->append(what) && question->append(path) ? Ask::Yes : Ask::Refused;
}

bool ToolBox::describe(StringView name, const Value& arguments, String* out) {
  constexpr struct { const char *name, *text, *argument; } kTexts[] = {
      {"get_time", "Look at the clock", ""}, {"calculate", "Calculate ", "expression"}, {"get_system_information", "Look at this computer", ""}, {"list_folder", "Look in ", "path"},
      {"find_files", "Look for files named ", "name"}, {"read_file", "Read ", "path"}, {"write_file", "Write ", "path"}, {"create_folder", "Make the folder ", "path"},
      {"open_application", "Open ", "name"}, {"list_applications", "Look which applications there are", ""}, {"list_open_applications", "Look which applications are open", ""},
      {"close_application", "Close ", "window"}, {"list_controls", "Look at ", "window"}, {"click_control", "Click ", "item"}, {"click_control", "Click ", "control"}, {"type_text", "Type ", "text"},
      {"press_keys", "Press ", "keys"}, {"read_web_page", "Read ", "url"}};
  out->clear();
  for (const auto& t : kTexts) {
    const StringView argument = arguments.get(t.argument).as_text();
    uint64_t number = 0;
    // (a window or control by its number, which tells the user nothing)
    if (name == t.name && name == "click_control" && argument.empty() && StringView(t.argument) == "item") continue;
    if (name == t.name && (StringView(t.argument) == "window" || StringView(t.argument) == "control") && (argument.empty() || argument.parse_uint(&number)))
      return out->append(t.text) && out->append(StringView(t.argument) == "window" ? "a window" : "in a window");
    if (name == t.name) return out->append(t.text) && out->append(name == "type_text" ? argument.first(whole_characters(argument, 200)) : argument);
  }
  return out->append("Use a tool");
}

bool ToolBox::run(StringView name, const Value& arguments, const bool* cancel, String* result) const {
  result->clear();
  const StringView path = arguments.get("path").as_text();
  if (name == "get_time") {
    TemplateClock t;
    if (!host_.now || !host_.now(host_.context, &t)) return result->append("The clock cannot be read."), false;
    constexpr const char* kDays[] = {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"};
    constexpr const char* kMonths[] = {"January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December"};
    return result->append(kDays[static_cast<uint32_t>(t.weekday) % 7]) && result->append(", ") && result->append(kMonths[static_cast<uint32_t>(t.month - 1) % 12]) && result->append(" ") && result->append_int(t.day) &&
           result->append(", ") && result->append_int(t.year) && result->append(", ") && result->append_int(t.hour) && result->append(t.minute < 10 ? ":0" : ":") && result->append_int(t.minute);
  }
  if (name == "calculate") {
    double value = 0;
    if (!calculate(arguments.get("expression").as_text(), &value)) return result->append("That expression has no value, or is not one this tool understands."), false;
    const double whole = whole_part(value);
    const Value number = whole == value && whole > -9e15 && whole < 9e15 ? Value::integer(static_cast<int64_t>(whole)) : Value::number(value);
    return write_json(number, JsonStyle{}, result);
  }
  if (name == "get_system_information") return host_.describe_system && host_.describe_system(host_.context, result);
  if (const Tool* tool = tool_named(name); tool && tool->group == Group::Applications) {
    if (!host_.applications) [[unlikely]] return false;
    if (name == "list_applications") return host_.applications->list_available(result);
    if (name == "list_open_applications") return host_.applications->list_open(result);
    if (name == "open_application") return host_.applications->open(arguments.get("name").as_text(), result);
    String numbers[3] = {String(allocator_), String(allocator_), String(allocator_)};
    ApplicationAction action;
    return action_of(name, arguments, numbers, &action) && host_.applications->run(action, max_result_, cancel, result);
  }
  if (name == "read_web_page") return fetch_page(arguments.get("url").as_text(), result);
  if (!host_.files) [[unlikely]] return false;
  String whole(allocator_);
  const StringView given = name == "find_files" ? (arguments.get("folder").as_text().empty() ? StringView(layout::kDesktop) : arguments.get("folder").as_text()) : path;
  if (!clean_path(given, &whole)) return result->append("The path is not valid."), false;
  if (name == "list_folder") return list_folder(whole, result);
  if (name == "read_file") return read_file(whole, arguments.get("first_line").as_int(1), result);
  if (name == "write_file") return write_file(whole, arguments.get("content").as_text(), arguments.get("append").as_bool(), result);
  if (name == "find_files") return find_files(whole, arguments.get("name").as_text(), cancel, result);
  if (name == "create_folder") {
    const Status s = host_.files->create_directory(whole);
    return s == Status::Ok ? result->append("The folder was made.") : failed(result, "Could not make", whole, why(s));
  }
  return false;
}

bool ToolBox::list_folder(StringView path, String* out) const {
  UniquePointer<filesystem::IDirectory> folder;
  Status s = host_.files->open_directory(path, &folder);
  if (s != Status::Ok) return failed(out, "Could not open", path, s == Status::NotADirectory ? StringView("it is not a folder") : why(s));
  filesystem::DirectoryEntry entry;
  uint32_t count = 0;
  while ((s = folder->next(&entry)) == Status::Ok) {
    const StringView name(entry.name.c_str());
    if (name == "." || name == "..") continue;
    if (++count > kMaxEntries || out->size() > max_result_) return out->append("... and more\n");
    const bool is_folder = entry.type == filesystem::NodeType::Directory;
    if (!out->append(name) || !(is_folder ? out->append("/") : out->append(" (") && say_size(entry.size, out) && out->append(")")) || !out->push_back('\n')) [[unlikely]] return false;
  }
  return count ? true : out->append("The folder is empty.");
}

bool ToolBox::read_file(StringView path, int64_t first_line, String* out) const {
  UniquePointer<filesystem::IFile> file;
  const Status s = host_.files->open_file(path, filesystem::OpenMode::Read, &file);
  if (s != Status::Ok) return failed(out, "Could not read", path, s == Status::IsADirectory ? StringView("it is a folder") : why(s));
  const uint64_t size = file->size();
  ByteBuffer block(allocator_);
  if (!block.append_unwritten(64 << 10)) [[unlikely]] return failed(out, "Could not read", path, "memory ran out");
  int64_t line = 1;
  bool more = false;
  for (uint64_t at = 0; at < size && !more;) {
    uint64_t got = 0;
    if (file->read(at, block.writable_view(), &got) != Status::Ok || got == 0) return failed(out, "Could not read", path, "of a file system error");
    for (const uint8_t b : block.view().first(got)) {
      if (b == 0) return failed(out, "Could not read", path, "it is not a text file");
      if (line >= first_line) {
        if (out->size() >= max_result_ && (b & 0xC0) != 0x80) {
          more = true;
          break;
        }
        if (!out->push_back(static_cast<char>(b))) [[unlikely]] return failed(out, "Could not read", path, "memory ran out");
      }
      line += b == '\n';
    }
    at += got;
  }
  if (more) return out->append("\n[There is more: the next part starts at line ") && out->append_int(line) && out->append(".]");
  return out->empty() ? out->append(size ? "The file has no such line." : "The file is empty.") : true;
}

bool ToolBox::write_file(StringView path, StringView text, bool append, String* out) const {
  if (text.size() > kMaxWritten) return failed(out, "Could not write", path, "the text is too long");
  filesystem::DirectoryEntry entry;
  const Status there = host_.files->stat(path, &entry);
  if (there == Status::Ok && entry.type == filesystem::NodeType::Directory) return failed(out, "Could not write", path, "it is a folder");
  // A new text is written next to the old one and put in its place when it is whole, so that a full disk does not cost the old one.
  String fresh(allocator_);
  if (!fresh.assign(path) || (!append && !fresh.append(".assistant-new"))) [[unlikely]] return failed(out, "Could not write", path, "memory ran out");
  UniquePointer<filesystem::IFile> file;
  Status s = host_.files->open_file(fresh, append ? filesystem::OpenMode::CreateOrOpen : filesystem::OpenMode::CreateTruncate, &file);
  uint64_t done = 0;
  if (s == Status::Ok) s = file->write(append ? file->size() : 0, ConstByteView(reinterpret_cast<const uint8_t*>(text.data()), text.size()), &done);      // (characters as bytes)
  if (s == Status::Ok && done != text.size()) s = Status::NoSpace;
  file.reset();
  if (!append) {
    if (s == Status::Ok && there == Status::Ok) s = host_.files->remove(path);
    if (s == Status::Ok) s = host_.files->rename(fresh, path);
    else (void)host_.files->remove(fresh);
  }
  if (s != Status::Ok) return failed(out, "Could not write", path, s == Status::NotFound ? StringView("its folder does not exist") : why(s));
  return out->append("Written: ") && out->append_uint(text.size()) && out->append(" bytes.");
}

bool ToolBox::search(StringView folder, StringView name, uint32_t depth, const bool* cancel, uint32_t* looked_at, uint32_t* found, String* out) const {
  UniquePointer<filesystem::IDirectory> directory;
  if (host_.files->open_directory(folder, &directory) != Status::Ok) return true;      // (what cannot be looked into is passed over)
  List<String> below(allocator_);
  filesystem::DirectoryEntry entry;
  while (directory->next(&entry) == Status::Ok) {
    const StringView n(entry.name.c_str());
    if (n == "." || n == "..") continue;
    if (++*looked_at > kMaxLookedAt || *found >= kMaxFound || (cancel && __atomic_load_n(cancel, __ATOMIC_RELAXED))) return true;
    String path(allocator_);
    if (!path.assign(folder == "/" ? StringView() : folder) || !path.push_back('/') || !path.append(n)) [[unlikely]] return false;
    const bool is_folder = entry.type == filesystem::NodeType::Directory;
    if (contains_any_case(n, name)) {
      ++*found;
      if (!out->append(path) || !out->append(is_folder ? "/\n" : "\n")) [[unlikely]] return false;
    }
    if (is_folder && !entry.is_symlink && depth < kMaxDepth && !is_within(path, layout::kAssistantFolder) && !below.push_back(util::move(path))) [[unlikely]] return false;
  }
  directory.reset();
  for (const String& path : below.view())
    if (!search(path, name, depth + 1, cancel, looked_at, found, out)) [[unlikely]] return false;
  return true;
}

bool ToolBox::find_files(StringView folder, StringView name, const bool* cancel, String* out) const {
  uint32_t looked_at = 0, found = 0;
  if (!search(folder, name, 0, cancel, &looked_at, &found, out)) [[unlikely]] return false;
  if (found == 0) return out->append("No file or folder of that name was found.");
  return found < kMaxFound && looked_at <= kMaxLookedAt ? true : out->append("... there may be more\n");
}

bool ToolBox::fetch_page(StringView url, String* out) const {
  String body(allocator_);
  uint32_t status = 0;
  if (!host_.network) [[unlikely]] return false;
  if (!host_.network->fetch(url, "text/html, text/plain, application/json;q=0.9, */*;q=0.5", kMaxPage, &body, &status)) return failed(out, "Could not fetch", url, host_.network->last_error());
  if (status >= 400 || status == 0) {
    (void)(out->append("The server answered with error ") && out->append_uint(status) && out->append("."));
    return false;
  }
  if (body.view().find('\0') != StringView::npos) return out->append("That is not a page of text."), false;
  const StringView start = body.view().first(body.size() < 2048 ? body.size() : 2048);
  const bool html = contains_any_case(start, "<html") || contains_any_case(start, "<!doctype") || contains_any_case(start, "<body") || contains_any_case(start, "<p>");
  if (html ? !page_text(body, max_result_, out) : !out->append(body.view().first(body.size() < max_result_ ? body.size() : max_result_))) [[unlikely]] return false;
  return out->empty() ? out->append("The page has no text (it may be made by a program that runs in a browser).") : true;
}

}  // namespace ai
