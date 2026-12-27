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
#include "Crypto/Crypto.hpp"
#include "Desktop/AppMan/InstallFiles.hpp"
#include "FileSystem/Path.hpp"
#include "FileSystem/SystemLayout.hpp"
#include "Kernel/Thread.hpp"
#include "Math/FloatMath.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/Move.hpp"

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

namespace shared = desktop::appman;      // (the installers' helpers for folders and small files)

enum class Group : uint8_t { Always, Files, Applications, Web, ComfyUI };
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
    {"list_comfyui_workflows", Group::ComfyUI,
     R"({"name":"list_comfyui_workflows","description":"Searches the ready-made ComfyUI workflows of the ComfyUI template repository. Use it to find a workflow to download. All words of the query must occur in the name, title, description, category, models or tags.","parameters":{"type":"object","properties":{"query":{"type":"string","description":"Words to look for, for example: image z-image. Empty: the first ones"},"limit":{"type":"integer","description":"How many to show. Default: 25, at most 50"}}}})"},
    {"open_comfyui_workflow", Group::ComfyUI,
     R"({"name":"open_comfyui_workflow","description":"Opens a ComfyUI workflow file (a UI workflow or an API prompt saved by ComfyUI) and tells its prompts, node types and the model files it needs.","parameters":{"type":"object","properties":{"path":{"type":"string","description":"For example: /Desktop/Documents/ComfyUI/image_z_image_turbo.json"}},"required":["path"]}})"},
    {"download_comfyui_workflow", Group::ComfyUI,
     R"({"name":"download_comfyui_workflow","description":"Downloads one workflow template of the ComfyUI repository into /Desktop/Documents/ComfyUI, as ComfyUI's template browser does. Use list_comfyui_workflows first to find its name.","parameters":{"type":"object","properties":{"name":{"type":"string","description":"The template's name from list_comfyui_workflows, for example: image_z_image_turbo"}},"required":["name"]}})"},
    {"download_comfyui_model", Group::ComfyUI,
     R"({"name":"download_comfyui_model","description":"Downloads a model file that a ComfyUI workflow needs into ComfyUI's models/<directory>/ folder, as ComfyUI's model manager does. It is checked against the SHA-256 if one is given.","parameters":{"type":"object","properties":{"name":{"type":"string","description":"The file name, for example: qwen_3_4b.safetensors"},"directory":{"type":"string","description":"ComfyUI's model folder: checkpoints, loras, vae, diffusion_models, text_encoders, clip, clip_vision, controlnet, embeddings, upscale_models, ..."},"url":{"type":"string","description":"Where to get it, for example from the workflow's model list"},"sha256":{"type":"string","description":"The expected SHA-256 (64 hex digits), when known"}},"required":["name","directory","url"]}})"},
    {"run_comfyui_workflow", Group::ComfyUI,
           R"({"name":"run_comfyui_workflow","description":"Opens a ComfyUI workflow file, sends it to the local ComfyUI server (http://127.0.0.1:8188 by default), waits until it is done and saves the pictures, sounds or videos it makes in /Desktop/Pictures, /Desktop/Audio or /Desktop/Video. Pictures, videos and sounds that the workflow loads are uploaded first when they are in ComfyUI's input folder or in /Desktop.","parameters":{"type":"object","properties":{"path":{"type":"string","description":"The workflow file, for example: /Desktop/Documents/ComfyUI/image_z_image_turbo.json"}},"required":["path"]}})"},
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
                       : t.group == Group::Files ? choice.files && host_.files : t.group == Group::Applications ? choice.applications && host_.applications
                       : t.group == Group::ComfyUI ? choice.comfyui && host_.files && host_.network : choice.web && host_.network;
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
  if (tool->group == Group::ComfyUI) {
    if (name == "list_comfyui_workflows") return Ask::No;
    const auto plain_url = [](StringView url) {
      if (!url.starts_with("https://") && !url.starts_with("http://")) return false;
      for (const char c : url)
        if (static_cast<uint8_t>(c) <= ' ' || static_cast<uint8_t>(c) > 126) return false;
      return true;
    };
    if (name == "download_comfyui_workflow") {
      const StringView template_name = arguments.get("name").as_text();
      if (!comfy_valid_template_name(template_name)) return refuse("That is not a valid ComfyUI workflow name.");
      return question->append("Download this ComfyUI workflow from the ComfyUI repository?\n") && question->append(template_name) ? Ask::Yes : Ask::Refused;
    }
    if (name == "download_comfyui_model") {
      const StringView directory = arguments.get("directory").as_text(), file = arguments.get("name").as_text(), url = arguments.get("url").as_text();
      if (!comfy_valid_model_directory(directory)) return refuse("That is not a ComfyUI model folder (for example: checkpoints, loras, vae, diffusion_models, text_encoders).");
      if (!comfy_valid_model_name(file)) return refuse("That is not a valid model file name.");
      if (!plain_url(url)) return refuse("The model's address must start with https:// or http:// and have no spaces.");
      return question->append("Download this model file into ComfyUI's models folder?\n") && question->append(directory) && question->append("/") && question->append(file) && question->append("\n") && question->append(url) ? Ask::Yes : Ask::Refused;
    }
    const StringView given = arguments.get("path").as_text();
    String path(allocator_);
    if (!clean_path(given, &path)) return refuse("The path \"", given, "\" is not valid: it must be a whole path without \"..\".");
    if (is_within(path, layout::kAssistantFolder)) return refuse("The assistant's own files cannot be used.");
    filesystem::DirectoryEntry entry;
    if (host_.files->stat(path, &entry) != Status::Ok || entry.type == filesystem::NodeType::Directory) return refuse("There is no workflow file at ", path.view(), ".");
    if (name == "open_comfyui_workflow") {
      if (is_within(path, layout::kDesktop)) return Ask::No;
      return question->append("Open this workflow file, which is outside your own files?\n") && question->append(path) ? Ask::Yes : Ask::Refused;
    }
    String server(allocator_);
    if (!comfy_normalize_server(host_.comfyui_server, &server)) return refuse("The ComfyUI server address is not valid.");
    return question->append("Run this ComfyUI workflow on the ComfyUI server at ") && question->append(server.view()) && question->append("?\n") && question->append(path) ? Ask::Yes : Ask::Refused;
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
      {"press_keys", "Press ", "keys"}, {"read_web_page", "Read ", "url"}, {"list_comfyui_workflows", "Look for ComfyUI workflows: ", "query"},
      {"open_comfyui_workflow", "Open the ComfyUI workflow ", "path"}, {"download_comfyui_workflow", "Download the ComfyUI workflow ", "name"},
      {"download_comfyui_model", "Download the ComfyUI model ", "name"}, {"run_comfyui_workflow", "Run the ComfyUI workflow ", "path"}};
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
  if (const Tool* tool = tool_named(name); tool && tool->group == Group::ComfyUI) {
    if (name == "list_comfyui_workflows") return comfy_list(arguments, result);
    if (name == "open_comfyui_workflow") return comfy_open(arguments, result);
    if (name == "download_comfyui_workflow") return comfy_download_workflow(arguments, cancel, result);
    if (name == "download_comfyui_model") return comfy_download_model(arguments, cancel, result);
    return comfy_run(arguments, cancel, result);
  }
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

namespace {

struct DownloadFile {
  filesystem::IFile* file = nullptr;
  uint64_t at = 0;
  crypto::Hasher* hasher = nullptr;
  bool ok = true;
};

bool write_download(void* context, ConstByteView bytes) {
  DownloadFile& d = *static_cast<DownloadFile*>(context);
  if (!d.ok) return false;
  uint64_t done = 0;
  if (d.file->write(d.at, bytes, &done) != Status::Ok || done != bytes.size()) {
    d.ok = false;
    return false;
  }
  d.at += done;
  if (d.hasher) d.hasher->update(bytes);
  return true;
}

bool add_line(String* out, StringView line) {
  return out->append(line) && out->push_back('\n');
}

bool workflow_summary(allocators::IAllocator& allocator, const ComfyWorkflow& w, StringView path, String* out) {
  (void)allocator;
  out->clear();
  if (!(out->append("ComfyUI workflow: ") && out->append(path) && out->append("\nFormat: ") && out->append(w.api_format ? "API prompt" : "UI workflow") && out->append("\nNodes: ") &&
        out->append_uint(w.node_types.count())))
    return false;
  if (!w.prompts.empty()) {
    (void)out->append("\nPrompts:");
    uint64_t shown = 0;
    for (const String& p : w.prompts) {
      if (shown++ >= 6) {
        (void)out->append("\n- ...");
        break;
      }
      const StringView text = p.view();
      (void)out->append("\n- \"");
      (void)out->append(text.first(whole_characters(text, 240)));
      (void)out->append(text.size() > 240 ? "...\"" : "\"");
    }
  }
  if (!w.models.empty()) {
    (void)out->append("\nModels needed:");
    for (const ComfyModelFile& m : w.models) {
      (void)(out->append("\n- ") && out->append(m.directory.view()) && out->push_back('/') && out->append(m.name.view()));
      if (m.url.empty()) (void)out->append(" (the workflow has no download address)");
      else (void)out->append(" (downloadable)");
    }
  } else {
    (void)out->append("\nModels needed: none named by the workflow.");
  }
  return true;
}

bool plain_address(StringView url) {
  if (!url.starts_with("https://") && !url.starts_with("http://")) return false;
  for (const char c : url)
    if (static_cast<uint8_t>(c) <= ' ' || static_cast<uint8_t>(c) > 126) return false;
  return true;
}

// True when /object_info lists `value` among the choices of the node input; also true when the input is not a combo list (then the server
// accepts the name as it is).
bool server_lists_input(const Value& object_info, StringView type, StringView input, StringView value) {
  const Value& schema = object_info.get(type);
  if (!schema.is_object()) return true;      // (a missing node type is reported on its own)
  const Value& spec_value = schema.get("input").get("required").get(input);
  const Value& spec = spec_value.defined() ? spec_value : schema.get("input").get("optional").get(input);
  if (!spec.is_array() || spec.size() == 0) return true;
  const Value& first = spec.at(0);
  const Value& choices = first.is_array() ? first : (first.as_text() == StringView("COMBO") && spec.size() > 1 ? spec.at(1).get("options") : Value());
  if (!choices.is_array()) return true;
  for (uint64_t i = 0; i < choices.size(); ++i)
    if (choices.at(i).is_text() && choices.at(i).as_text() == value) return true;
  return false;
}

// Names what the ComfyUI server does not have for a workflow: missing node types, missing model files and missing input files.
bool missing_workflow_report(String* out, const List<ComfyMissing>& missing) {
  out->clear();
  bool any_node = false, any_model = false, any_input = false;
  for (const ComfyMissing& m : missing) {
    if (m.kind == ComfyMissingKind::NodeType) any_node = true;
    else if (m.kind == ComfyMissingKind::ModelFile) any_model = true;
    else any_input = true;
  }
  if (!out->append("The ComfyUI server does not have what this workflow needs.")) return false;
  if (any_node) {
    if (!out->append("\nMissing node types: ")) return false;
    bool first = true;
    for (const ComfyMissing& m : missing) {
      if (m.kind != ComfyMissingKind::NodeType) continue;
      if (!first && !out->append(", ")) return false;
      if (!out->append(m.node_type.view())) return false;
      first = false;
    }
    if (!out->push_back('.')) return false;
  }
  if (any_model) {
    if (!out->append("\nMissing model files: ")) return false;
    bool first = true;
    for (const ComfyMissing& m : missing) {
      if (m.kind != ComfyMissingKind::ModelFile) continue;
      if (!first && !out->append(", ")) return false;
      if (!m.folder.empty() && !(out->append(m.folder.view()) && out->push_back('/'))) return false;
      if (!out->append(m.name.view())) return false;
      if (!m.node_type.empty() && !(out->append(" (") && out->append(m.node_type.view()) && out->push_back(')'))) return false;
      first = false;
    }
    if (!out->push_back('.')) return false;
  }
  if (any_input) {
    if (!out->append("\nMissing input files: ")) return false;
    bool first = true;
    for (const ComfyMissing& m : missing) {
      if (m.kind != ComfyMissingKind::InputFile) continue;
      if (!first && !out->append(", ")) return false;
      if (!out->append(m.name.view())) return false;
      if (!m.node_type.empty() && !(out->append(" (") && out->append(m.node_type.view()) && out->push_back(')'))) return false;
      first = false;
    }
    if (!out->push_back('.')) return false;
  }
  return true;
}

}  // namespace

bool ToolBox::comfy_list(const Value& arguments, String* out) const {
  if (!host_.network) return out->append("There is no network."), false;
  String body(allocator_), error(allocator_);
  uint32_t status = 0;
  if (!host_.network->fetch(kComfyUITemplatesIndexUrl, "application/json", 32ull << 20, &body, &status))
    return failed(out, "Could not fetch", kComfyUITemplatesIndexUrl, host_.network->last_error());
  if (status == 0 || status >= 400) return out->append("The server answered with error ") && out->append_uint(status) && out->append(".");
  List<ComfyTemplate> all(allocator_);
  if (!parse_comfy_template_index(allocator_, body.view(), &all, &error))
    return out->append("Could not read the list of ComfyUI workflows: ") && out->append(error.view()) && out->append("."), false;
  const int64_t asked = arguments.get("limit").as_int(25);
  const uint64_t limit = asked < 1 ? 1 : asked > 50 ? 50 : static_cast<uint64_t>(asked);
  List<const ComfyTemplate*> found(allocator_);
  if (!search_comfy_templates(all, arguments.get("query").as_text(), limit, &found)) return out->append("There is not enough memory to look for workflows."), false;
  if (!found.count()) return all.count() ? out->append("No ComfyUI workflow matches those words.") : out->append("The list of ComfyUI workflows is empty.");
  for (const ComfyTemplate* t : found) {
    String line(allocator_);
    if (!(line.append(t->name.view()) && line.append(" - ") && line.append(t->title.view()))) return false;
    if (!t->category.empty()) (void)(line.append(" [") && line.append(t->category.view()) && line.push_back(']'));
    if (!t->models.empty()) (void)(line.append(" (models: ") && line.append(t->models.view()) && line.push_back(')'));
    const StringView shown = line.view().first(whole_characters(line.view(), 400));
    if (out->size() + shown.size() + 16 > max_result_) {
      (void)out->append("... and more\n");
      break;
    }
    (void)add_line(out, shown);
  }
  (void)(out->append("\n") && out->append_uint(all.count()) && out->append(" workflows in the repository."));
  return true;
}

bool ToolBox::comfy_open(const Value& arguments, String* out) const {
  if (!host_.files) return out->append("There are no files."), false;
  String path(allocator_), text(allocator_), error(allocator_);
  if (!clean_path(arguments.get("path").as_text(), &path)) return out->append("The path is not valid."), false;
  if (is_within(path, layout::kAssistantFolder)) return out->append("The assistant's own files cannot be used."), false;
  if (!shared::read_text_file(*host_.files, allocator_, path.view(), 64ull << 20, &text)) return failed(out, "Could not read", path.view(), "it does not exist or is too long");
  ComfyWorkflow workflow(allocator_);
  if (!parse_comfy_workflow(allocator_, text.view(), &workflow, &error)) return out->append("Could not open the ComfyUI workflow: ") && out->append(error.view()) && out->append("."), false;
  return workflow_summary(allocator_, workflow, path.view(), out);
}

bool ToolBox::comfy_download_workflow(const Value& arguments, const bool* cancel, String* out) const {
  if (!host_.files || !host_.network) return out->append("There is no network or file system."), false;
  (void)cancel;
  const StringView name = arguments.get("name").as_text();
  if (!comfy_valid_template_name(name)) return out->append("That is not a valid ComfyUI workflow name."), false;
  String url(allocator_), body(allocator_), error(allocator_);
  if (!(url.append(kComfyUITemplatesUrl) && url.append(name) && url.append(".json"))) return out->append("There is not enough memory."), false;
  uint32_t status = 0;
  if (!host_.network->fetch(url.view(), "application/json", 32ull << 20, &body, &status)) return failed(out, "Could not fetch", url.view(), host_.network->last_error());
  if (status == 0 || status >= 400) return out->append("The ComfyUI repository answered with error ") && out->append_uint(status) && out->append(" for ") && out->append(name) && out->append("."), false;
  ComfyWorkflow workflow(allocator_);
  if (!parse_comfy_workflow(allocator_, body.view(), &workflow, &error)) return out->append("What the repository sent is not a ComfyUI workflow: ") && out->append(error.view()) && out->append("."), false;
  String folder(allocator_), target(allocator_);
  if (!(folder.assign(layout::kComfyUIWorkflows) && shared::make_folders(*host_.files, folder.view()) && target.assign(folder.view()) && target.push_back('/') && target.append(name) && target.append(".json") &&
        shared::write_text_file(*host_.files, target.view(), body.view())))
    return out->append("Could not save the workflow in ") && out->append(layout::kComfyUIWorkflows) && out->append("."), false;
  out->clear();
  (void)(out->append("Downloaded the ComfyUI workflow \"") && out->append(name) && out->append("\" to ") && out->append(target.view()) && out->append(".\n\n"));
  String summary(allocator_);
  if (workflow_summary(allocator_, workflow, target.view(), &summary)) (void)out->append(summary.view());
  return true;
}

bool ToolBox::comfy_download_model(const Value& arguments, const bool* cancel, String* out) const {
  if (!host_.files || !host_.network) return out->append("There is no network or file system."), false;
  const StringView directory = arguments.get("directory").as_text(), name = arguments.get("name").as_text(), url = arguments.get("url").as_text();
  const StringView sha = arguments.get("sha256").as_text();
  if (!comfy_valid_model_directory(directory)) return out->append("That is not a ComfyUI model folder."), false;
  if (!comfy_valid_model_name(name)) return out->append("That is not a valid model file name."), false;
  if (!plain_address(url)) return out->append("The model's address must start with https:// or http://."), false;
  bool check_hash = !sha.empty();
  if (check_hash) {
    if (sha.size() != 64) return out->append("The SHA-256 must have 64 hex digits."), false;
    for (const char c : sha)
      if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))) return out->append("The SHA-256 must have 64 hex digits."), false;
  }
  String folder(allocator_), target(allocator_), parent(allocator_), temporary(allocator_);
  if (!(folder.assign(host_.comfyui_folder) && folder.append("/models/") && folder.append(directory) && target.assign(folder.view()) && target.push_back('/') && target.append(name) && temporary.assign(target.view()) &&
        temporary.append(".part")))
    return out->append("There is not enough memory."), false;
  parent.assign(target.view());
  const uint64_t slash = parent.view().rfind('/');
  if (slash != StringView::npos) parent.truncate(slash);
  if (!shared::make_folders(*host_.files, parent.view()) || !shared::make_folders(*host_.files, folder.view())) return out->append("Could not make the model's folder."), false;
  filesystem::DirectoryEntry entry;
  if (host_.files->stat(target.view(), &entry) == Status::Ok && entry.type == filesystem::NodeType::Directory) return out->append("There is a folder where the model file should go."), false;
  UniquePointer<filesystem::IFile> file;
  if (host_.files->open_file(temporary.view(), filesystem::OpenMode::CreateTruncate, &file) != Status::Ok) return out->append("Could not make the model file in ") && out->append(folder.view()) && out->append("."), false;
  crypto::Hasher hasher(crypto::HashKind::Sha256);
  DownloadFile sink{file.get(), 0, check_hash ? &hasher : nullptr, true};
  uint64_t start = 0;
  const bool arrived = host_.network->download(url, 0, &start, &write_download, &sink, cancel);
  const bool written = file->flush() == Status::Ok;
  const uint64_t size = sink.at;
  file.reset();
  if (!arrived || !sink.ok || !written || start != 0) {
    (void)host_.files->remove(temporary.view());
    if (cancel && __atomic_load_n(cancel, __ATOMIC_RELAXED)) return out->append("The download was stopped."), false;
    if (!arrived) return out->append("Could not download the model: ") && out->append(host_.network->last_error()) && out->append("."), false;
    return out->append("Could not save the model file (the disk may be full)."), false;
  }
  if (check_hash) {
    uint8_t digest[32] = {};
    hasher.finish(digest);
    constexpr const char* kHex = "0123456789abcdef";
    char hex[65] = {};
    for (uint32_t i = 0; i < 32; ++i) {
      hex[2 * i] = kHex[(digest[i] >> 4) & 15];
      hex[2 * i + 1] = kHex[digest[i] & 15];
    }
    if (!StringView(hex, 64).equals_ignore_case(sha)) {
      (void)host_.files->remove(temporary.view());
      return out->append("The downloaded file is not the right one: its SHA-256 does not match."), false;
    }
  }
  (void)host_.files->remove(target.view());
  if (host_.files->rename(temporary.view(), target.view()) != Status::Ok) {
    (void)host_.files->remove(temporary.view());
    return out->append("Could not put the model file in its place."), false;
  }
  out->clear();
  return out->append("Downloaded ") && out->append(name) && out->append(" to ") && out->append(target.view()) && out->append(" (") && say_size(size, out) && out->append(").");
}

bool ToolBox::comfy_run(const Value& arguments, const bool* cancel, String* out) const {
  if (!host_.files || !host_.network) return out->append("There is no network or file system."), false;
  String path(allocator_), text(allocator_), server(allocator_), error(allocator_);
  if (!clean_path(arguments.get("path").as_text(), &path)) return out->append("The path is not valid."), false;
  if (is_within(path, layout::kAssistantFolder)) return out->append("The assistant's own files cannot be used."), false;
  if (!shared::read_text_file(*host_.files, allocator_, path.view(), 64ull << 20, &text)) return failed(out, "Could not read", path.view(), "it does not exist or is too long");
  ComfyWorkflow workflow(allocator_);
  if (!parse_comfy_workflow(allocator_, text.view(), &workflow, &error)) return out->append("Could not open the ComfyUI workflow: ") && out->append(error.view()) && out->append("."), false;
  if (!comfy_normalize_server(host_.comfyui_server, &server)) return out->append("The ComfyUI server address is not valid."), false;
  Value object_info;
  if (!comfy_fetch_object_info(*host_.network, allocator_, server.view(), &object_info, &error))
    return out->append("Could not talk to the ComfyUI server at ") && out->append(server.view()) && out->append(": ") && out->append(error.view()) && out->append(" Is ComfyUI running?"), false;
  // Check the workflow before anything is uploaded or queued: name every node type and model file the server does not have.
  List<ComfyMissing> missing(allocator_);
  Value prompt;
  if (!comfy_check_prompt(allocator_, workflow, object_info, &prompt, missing, &error))
    return out->append("Could not make a prompt from the workflow: ") && out->append(error.view()), false;
  // Pictures, videos and sounds that loader nodes name must be files on this computer (ComfyUI's input folder, or /Desktop by a full path or by
  // a name in the matching /Desktop folder) or files the server lists for that node input. Names found nowhere are reported by name.
  String input_folder(allocator_);
  if (!(input_folder.assign(host_.comfyui_folder) && input_folder.append("/input"))) return out->append("There is not enough memory."), false;
  const auto is_file = [&](StringView path) {
    filesystem::DirectoryEntry entry;
    return host_.files->stat(path, &entry) == Status::Ok && entry.type == filesystem::NodeType::File;
  };
  const auto media_folder = [](StringView type, StringView* field, StringView* desktop_folder) {
    if (type == "LoadImage" || type == "LoadImageMask") *field = "image", *desktop_folder = layout::kPictures;
    else if (type == "LoadVideo") *field = "file", *desktop_folder = layout::kVideo;
    else if (type == "VHS_LoadVideo") *field = "video", *desktop_folder = layout::kVideo;
    else if (type == "LoadAudio") *field = "audio", *desktop_folder = layout::kAudio;
    else return false;
    return true;
  };
  // 1 = file on this computer (in *source), 0 = not here, -1 = path not valid, -2 = path outside /Desktop and ComfyUI's input folder.
  const auto find_local = [&](StringView named, StringView desktop_folder, String* source) -> int {
    if (named.starts_with("/") || named.starts_with("~")) {
      if (!clean_path(named, source)) return -1;
      if (!is_within(source->view(), layout::kDesktop) && !is_within(source->view(), input_folder.view())) return -2;
      return is_file(source->view()) ? 1 : 0;
    }
    const auto find_in = [&](StringView base) {
      String joined(allocator_), cleaned(allocator_);
      if (!(joined.assign(base) && joined.push_back('/') && joined.append(named)) || !clean_path(joined.view(), &cleaned)) return false;
      if (!is_within(cleaned.view(), base) || !is_file(cleaned.view())) return false;
      *source = util::move(cleaned);
      return true;
    };
    return find_in(input_folder.view()) || find_in(desktop_folder) || find_in(layout::kDesktop) ? 1 : 0;
  };
  for (uint64_t i = 0; i < prompt.size(); ++i) {
    const Value& node = prompt.at(i);
    const StringView type = node.get("class_type").as_text();
    StringView field, desktop_folder;
    if (!media_folder(type, &field, &desktop_folder)) continue;
    const StringView named = node.get("inputs").get(field).as_text();
    if (named.empty() || named.find('\0') != StringView::npos) continue;
    String source(allocator_);
    const int local = find_local(named, desktop_folder, &source);
    if (local == -1) return out->append("The workflow names an input file with a path that is not valid."), false;
    if (local == -2)
      return out->append("The workflow names an input file outside your files and ComfyUI's input folder: ") && out->append(source.view()) && out->append("."), false;
    if (local == 1 || server_lists_input(object_info, type, field, named)) continue;
    bool seen = false;
    for (const ComfyMissing& m : missing)
      if (m.kind == ComfyMissingKind::InputFile && m.name == named) seen = true;
    if (seen) continue;
    ComfyMissing m(allocator_);
    m.kind = ComfyMissingKind::InputFile;
    if (!m.node_type.assign(type) || !m.name.assign(named) || !missing.push_back(util::move(m))) return out->append("There is not enough memory."), false;
  }
  if (!missing.empty()) return (void)missing_workflow_report(out, missing), false;
  // Files on this computer are uploaded before the prompt is queued.
  for (uint64_t i = 0; i < prompt.size(); ++i) {
    Value node = prompt.at(i);
    const StringView type = node.get("class_type").as_text();
    StringView field, desktop_folder;
    if (!media_folder(type, &field, &desktop_folder)) continue;
    const StringView named = node.get("inputs").get(field).as_text();
    if (named.empty() || named.find('\0') != StringView::npos) continue;
    String source(allocator_);
    if (find_local(named, desktop_folder, &source) != 1) continue;
    UniquePointer<filesystem::IFile> file;
    if (host_.files->open_file(source.view(), filesystem::OpenMode::Read, &file) != Status::Ok) return out->append("Could not read the file ") && out->append(source.view()) && out->append("."), false;
    const uint64_t size = file->size();
    if (size > (512ull << 20)) return out->append("The file ") && out->append(source.view()) && out->append(" is too large to upload."), false;
    ByteBuffer bytes(allocator_);
    if (!bytes.append_unwritten(size)) return out->append("There is not enough memory to upload the file."), false;
    uint64_t got = 0;
    if (file->read(0, bytes.writable_view(), &got) != Status::Ok || got != size) return out->append("Could not read the file ") && out->append(source.view()) && out->append("."), false;
    file.reset();
    String stored(allocator_);
    if (!comfy_upload_file(*host_.network, allocator_, server.view(), source.view(), bytes.view(), &stored, &error))
      return out->append("Could not upload the file to ComfyUI: ") && out->append(error.view()), false;
    Value inputs = node.get("inputs"), uploaded;
    if (!(uploaded = Value::text(allocator_, stored.view())).defined() || !inputs.set(field, uploaded) || !node.set("inputs", inputs))
      return out->append("There is not enough memory."), false;
  }
  String prompt_id(allocator_);
  if (!comfy_submit_prompt(*host_.network, allocator_, server.view(), prompt, &prompt_id, &error)) return out->append("ComfyUI did not take the workflow: ") && out->append(error.view()), false;
  constexpr uint32_t kMaxPolls = 18000;      // (an hour at 200 ms)
  Value entry;
  bool finished = false;
  for (uint32_t poll = 0; poll < kMaxPolls; ++poll) {
    if (cancel && __atomic_load_n(cancel, __ATOMIC_RELAXED)) {
      String stop_error(allocator_);
      if (!comfy_cancel_prompt(*host_.network, allocator_, server.view(), prompt_id.view(), &stop_error))
        return out->append("Stopped waiting for ComfyUI to run the workflow, but the job could not be stopped on the server: ") && out->append(stop_error.view()), false;
      return out->append("Stopped waiting for ComfyUI to run the workflow. ComfyUI was asked to stop the job."), false;
    }
    Value history;
    bool done = false, failed_flag = false;
    String why(allocator_);
    if (!comfy_get_history(*host_.network, allocator_, server.view(), prompt_id.view(), &history, &done, &failed_flag, &why))
      return out->append("Could not ask ComfyUI how the workflow is doing: ") && out->append(why.view()), false;
    if (failed_flag) return out->append(why.view().empty() ? StringView("ComfyUI could not run the workflow.") : why.view()), false;
    if (done) {
      entry = history;
      finished = true;
      break;
    }
    kernel::sleep_us(200000);
  }
  if (!finished) return out->append("ComfyUI did not finish the workflow in time. It is still queued as ") && out->append(prompt_id.view()) && out->append("."), false;
  // Saves what came out: pictures, sounds and videos, each in the user's folder for it.
  String saved(allocator_), failed_files(allocator_);
  uint32_t kept = 0;
  const Value& outputs = entry.get("outputs");
  const auto has_text = [](StringView text, StringView word) {
    if (word.empty() || word.size() > text.size()) return false;
    for (uint64_t i = 0; i + word.size() <= text.size(); ++i) {
      uint64_t j = 0;
      while (j < word.size() && lower(text[i + j]) == lower(word[j])) ++j;
      if (j == word.size()) return true;
    }
    return false;
  };
  const auto folder_for = [&](StringView key, StringView filename) {
    StringView ext;
    const uint64_t dot = filename.rfind('.');
    if (dot != StringView::npos && dot + 1 < filename.size() && filename.size() - dot <= 9) ext = filename.without_prefix(dot + 1);
    char low[9] = {};
    for (uint64_t i = 0; i < ext.size(); ++i) low[i] = lower(ext[i]);
    const StringView e(low, ext.size());
    const bool audio = has_text(key, "audio") || e == "mp3" || e == "wav" || e == "flac" || e == "ogg" || e == "m4a" || e == "aac" || e == "opus" || e == "aiff";
    const bool video = !audio && (has_text(key, "video") || e == "mp4" || e == "webm" || e == "mov" || e == "mkv" || e == "avi" || e == "m4v" || e == "mpeg" || e == "mpg");
    if (audio) return "Audio";
    if (video) return "Video";
    return "Pictures";
  };
  for (uint64_t o = 0; o < outputs.size(); ++o) {
    const Value& node = outputs.at(o);
    for (uint64_t k = 0; k < node.size(); ++k) {
      const StringView key = node.key_at(k);
      if (key == "input_images") continue;      // previews of what went in, not results
      const Value& files_here = node.at(k);
      for (uint64_t j = 0; files_here.is_array() && j < files_here.size(); ++j) {
        const Value& item = files_here.at(j);
        const StringView filename = item.get("filename").as_text();
        if (filename.empty()) continue;
        String name(allocator_);
        const uint64_t slash = filename.rfind('/');
        if (!name.assign(slash == StringView::npos ? filename : filename.without_prefix(slash + 1)) || !filesystem::valid_name(name.view()) || filesystem::is_dot(name.view())) continue;
        const uint64_t dot = name.view().rfind('.');
        StringView ext;
        if (dot != StringView::npos && dot + 1 < name.size() && name.size() - dot <= 9) ext = name.view().without_prefix(dot + 1);
        char low_ext[9] = {};
        for (uint64_t i = 0; i < ext.size(); ++i) low_ext[i] = lower(ext[i]);
        const StringView e(low_ext, ext.size());
        const bool known_media = e == "png" || e == "jpg" || e == "jpeg" || e == "webp" || e == "bmp" || e == "gif" || e == "tif" || e == "tiff" || e == "mp3" || e == "wav" || e == "flac" ||
                                 e == "ogg" || e == "m4a" || e == "aac" || e == "opus" || e == "aiff" || e == "mp4" || e == "webm" || e == "mov" || e == "mkv" || e == "avi" || e == "m4v" ||
                                 e == "mpeg" || e == "mpg";
        const bool known_key = key == "images" || key == "gifs" || key == "audio" || key == "video";
        if (!known_media && !known_key) continue;
        String url(allocator_), enc(allocator_);
        if (!(url.assign(server.view()) && url.append("/view?filename=") && comfy_url_encode(filename, &enc) && url.append(enc.view()) && url.append("&subfolder=") &&
              comfy_url_encode(item.get("subfolder").as_text(), &enc) && url.append(enc.view()) && url.append("&type=") &&
              comfy_url_encode(item.get("type").as_text().empty() ? StringView("output") : item.get("type").as_text(), &enc) && url.append(enc.view())))
          return out->append("There is not enough memory."), false;
        String bytes(allocator_);
        uint32_t status = 0;
        if (!host_.network->fetch(url.view(), "*/*", 512ull << 20, &bytes, &status) || status == 0 || status >= 400) {
          (void)(failed_files.append("\n  ") && failed_files.append(filename) && failed_files.append(" (could not be fetched from ComfyUI)"));
          continue;
        }
        String folder(allocator_);
        if (!(folder.assign(layout::kDesktop) && folder.push_back('/') && folder.append(folder_for(key, filename)) && shared::make_folders(*host_.files, folder.view()))) {
          (void)(failed_files.append("\n  ") && failed_files.append(filename) && failed_files.append(" (could not make the folder for it)"));
          continue;
        }
        const StringView stem = dot == StringView::npos || dot == 0 ? name.view() : name.view().first(dot);
        const StringView extension = dot == StringView::npos || dot == 0 ? StringView() : name.view().without_prefix(dot);
        String target(allocator_);
        filesystem::DirectoryEntry existing;
        for (uint32_t n = 0; n < 1000; ++n) {
          if (!(target.assign(folder.view()) && target.push_back('/') && target.append(stem) && (n == 0 || (target.push_back('-') && target.append_uint(n))) && target.append(extension))) return out->append("There is not enough memory."), false;
          if (host_.files->stat(target.view(), &existing) == Status::NotFound) break;
        }
        UniquePointer<filesystem::IFile> file;
        uint64_t done = 0;
        Status s = host_.files->open_file(target.view(), filesystem::OpenMode::CreateTruncate, &file);
        if (s == Status::Ok) s = file->write(0, ConstByteView(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size()), &done);
        if (s == Status::Ok && done != bytes.size()) s = Status::NoSpace;
        if (s == Status::Ok) s = file->flush();
        file.reset();
        if (s != Status::Ok) {
          (void)host_.files->remove(target.view());
          (void)(failed_files.append("\n  ") && failed_files.append(filename) && failed_files.append(" (could not be saved)"));
          continue;
        }
        ++kept;
        if (!(saved.append("\n  ") && saved.append(target.view()))) return out->append("There is not enough memory."), false;
      }
    }
  }
  out->clear();
  (void)(out->append("ComfyUI ran the workflow (job ") && out->append(prompt_id.view()) && out->append(")."));
  if (kept) (void)(out->append("\nSaved files:") && out->append(saved.view()));
  else (void)out->append("\nNo files came out of it.");
  if (!failed_files.empty()) (void)(out->append("\nNot saved:") && out->append(failed_files.view()));
  if (out->size() > max_result_) out->truncate(whole_characters(out->view(), max_result_));
  return true;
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
