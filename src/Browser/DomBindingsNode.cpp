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

// Nodes, elements and documents for scripts: the properties (through the host class of the wrappers) and the methods (on the prototypes).
#include <initializer_list>
#include "Browser/DomBindingsInternal.hpp"
#include "Browser/Objects.hpp"
#include "Browser/Renderer.hpp"
#include "Browser/Url.hpp"
#include "Dom/Entities.hpp"
#include "Dom/HtmlBuilder.hpp"
#include "Dom/LegacyEncodings.hpp"
#include "Dom/Selector.hpp"
#include "Utility/Move.hpp"

namespace browser {
namespace bind {

namespace {

#define NATIVE(name) bool name(Vm& vm, const Value& self, const Value* args, uint32_t argc, Value* result)
#define IS(text) k.equals(text)

char lower_char(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; }
bool is_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }

// The local name of an element: its qualified name without the prefix, as it was written (for elements made with createElementNS); else the lowercase tag.
StringView local_name_of(const dom::Node* n) {
  if (n->qname.empty()) return n->name.view();
  const uint64_t colon = n->qname.view().find(':');
  return colon == StringView::npos ? n->qname.view() : n->qname.view().substr(colon + 1);
}

Value upper_value(Vm& vm, StringView s);
// tagName / nodeName: the qualified name, in capitals for an element of HTML in a page of HTML.
Value tag_name_value(Vm& vm, const dom::Node* n) {
  const bool html = !n->ns_set || n->ns.view().equals("http://www.w3.org/1999/xhtml");
  if (!n->qname.empty()) return html && n->owner->content_type.empty() ? upper_value(vm, n->qname.view()) : Value::make_string(vm.new_string(n->qname.view()));
  return html && n->owner->content_type.empty() ? upper_value(vm, n->name.view()) : Value::make_string(vm.new_string(n->name.view()));
}

Value upper_value(Vm& vm, StringView s) {
  String u(vm.allocator());
  for (uint64_t i = 0; i < s.size(); ++i) u.push_back(s[i] >= 'a' && s[i] <= 'z' ? static_cast<char>(s[i] - 32) : s[i]);
  return str_value(vm, u.view());
}

// A <details> whose `open` attribute a script changes fires `toggle` (in a task of its own). Made before the change; told after it.
struct DetailsWatch {
  DomBindings::Impl& c;
  dom::Node* details;
  bool was_open;
  DetailsWatch(DomBindings::Impl& impl, dom::Node* n) : c(impl), details(n && n->is_tag("details") ? n : nullptr), was_open(details && dom::has_attribute(details, "open")) {}
  void changed() const {
    if (!details || dom::has_attribute(details, "open") == was_open) return;
    const DomBindings::HookArg args[2] = {DomBindings::HookArg::of(details), DomBindings::HookArg::of(was_open)};
    c.owner.schedule_hook("__details_toggled", args, 2);
  }
};

// The width of a border as it is drawn (none and hidden have none). side: 0 top, 1 right, 2 bottom, 3 left.
double border_px(const Style& s, int side) {
  return s.border_style[side] == BorderStyle::None || s.border_style[side] == BorderStyle::Hidden ? 0 : s.border_px100[side] / 100.0;
}

// element.offsetParent (CSSOM View): the nearest ancestor that is positioned - or, for an element that is not, a table cell or table - else the body. None for
// the root, the body, an element without a box and one that is fixed to the window. What holds the boxes in it as a positioned element does (one with a transform
// ...) counts as one; for a fixed element nothing else does.
dom::Node* offset_parent(DomBindings::Impl& c, dom::Node* n) {
  double box[8];
  Style style;
  if (!n->is_element() || n == c.doc.document_element() || n == c.doc.body() || !c.host.node_rect(n, box) || !c.host.computed_style(n, &style)) return nullptr;
  const bool positioned = style.position != Position::Static, fixed = style.position == Position::Fixed;
  const StyleSheet* sheet = c.host.computed_style_sheet();
  for (dom::Node* a = n->parent ? n->parent : n->shadow_host; a; a = a->parent ? a->parent : a->shadow_host) {
    if (!a->is_element()) continue;   // (a shadow root: on to its host)
    Style above;
    const bool styled = c.host.computed_style(a, &above);
    if (fixed) {
      if (styled && sheet && sheet->holds_fixed(above)) return a;
      continue;
    }
    if (a == c.doc.body()) return a;
    if (styled && (sheet ? sheet->holds_absolutes(above) : above.position != Position::Static)) return a;
    if (!positioned && (a->is_tag("td") || a->is_tag("th") || a->is_tag("table"))) return a;
  }
  return nullptr;
}

// --- innerText: the text as it is rendered ------------------------------------------------------------------------------
// HTML's "rendered text collection steps", without a layout: text of elements that are not shown is left out, white space collapses the way `white-space`
// says (across the borders of inline elements too), text-transform is applied, <br> is a line break, a block starts and ends a line, a paragraph has an
// empty line around it, table cells are separated by tabs and rows by line breaks.
struct RenderedText {
  String out;
  uint32_t required = 0;      // line breaks owed before the next text
  bool pending_space = false; // a collapsed space waiting for text to follow on the same line
  bool line_start = true;     // nothing on the current line yet (a space here is dropped)
  explicit RenderedText(allocators::IAllocator& a) : out(a) {}
  void need_breaks(uint32_t count) {
    pending_space = false;
    line_start = true;
    if (count > required) required = count;
  }
  void flush() {
    if (!out.empty())
      for (uint32_t i = 0; i < required; ++i) out.push_back('\n');
    required = 0;
  }
  void put(char ch) {
    flush();
    if (pending_space && !line_start) out.push_back(' ');
    pending_space = false;
    line_start = false;
    out.push_back(ch);
  }
  // Something in the line that is not text (an image, a control, an empty inline-block): the spaces on both sides of it stay.
  void atom() {
    flush();
    if (pending_space && !line_start) out.push_back(' ');
    pending_space = false;
    line_start = false;
  }
  void line_break() {
    flush();
    pending_space = false;
    line_start = true;
    out.push_back('\n');
  }
};

void collect_rendered_text(DomBindings::Impl& c, dom::Node* node, const Style& parent_style, RenderedText* r, uint32_t depth) {
  if (depth > 512) return;
  for (dom::Node* n = node->first_child; n; n = n->next) {
    if (n->is_text()) {
      if (parent_style.visibility != Visibility::Visible) continue;
      const StringView text = n->data.view();
      const uint8_t ws = parent_style.white_space;
      const bool collapse = ws == 0 || ws == 1 || ws == 4, keep_lines = ws == 4;
      bool word_start = true;
      for (uint64_t i = 0; i < text.size(); ++i) {
        char ch = text[i];
        const bool space = ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' || ch == '\f';
        if (collapse && space) {
          if (keep_lines && ch == '\n') r->line_break();
          else r->pending_space = true;
          word_start = true;
          continue;
        }
        if (!collapse && ch == '\n') {
          r->line_break();
          word_start = true;
          continue;
        }
        if (parent_style.transform == 1 || (parent_style.transform == 3 && word_start)) ch = ch >= 'a' && ch <= 'z' ? static_cast<char>(ch - 32) : ch;
        else if (parent_style.transform == 2) ch = ch >= 'A' && ch <= 'Z' ? static_cast<char>(ch + 32) : ch;
        word_start = space;
        r->put(ch);
      }
      continue;
    }
    if (!n->is_element()) continue;
    Style style;
    if (!c.host.computed_style(n, &style) || style.display == Display::None) continue;
    if (n->is_tag("br")) {
      r->line_break();
      continue;
    }
    if (n->is_tag("rp")) continue;
    if (n->is_tag("select")) {   // the options, one a line
      r->atom();
      for (dom::Node* d = n->first_child; d; d = dom::next_in_tree(d, n)) {
        if (!d->is_tag("option")) continue;
        String label(c.vm.allocator());
        dom::text_content(d, &label);
        r->need_breaks(1);
        for (uint64_t i = 0; i < label.size(); ++i) r->put(label[i]);
        r->need_breaks(1);
      }
      continue;
    }
    if (n->is_tag("textarea") || n->is_tag("input") || n->is_tag("img") || n->is_tag("canvas") || n->is_tag("video") || n->is_tag("audio") || n->is_tag("iframe") ||
        n->is_tag("object")) {   // (replaced and control content is not text of the page; a block one still breaks the line)
      const bool block = !style.inline_box && style.display != Display::Inline;
      if (block) r->need_breaks(1);
      else r->atom();
      continue;
    }
    const bool cell = style.layout == Layout::TableCell, row = style.layout == Layout::TableRow;
    const bool block = !style.inline_box && !cell && (style.display == Display::Block || style.display == Display::ListItem || style.flow_root || style.layout == Layout::TableCaption ||
                                                      row || style.float_side != Float::None || style.position == Position::Absolute || style.position == Position::Fixed);
    const bool paragraph = n->is_tag("p"), option = n->is_tag("option") || n->is_tag("optgroup");
    const uint32_t breaks = paragraph ? 2 : 1;
    if (block || paragraph || option) r->need_breaks(breaks);
    if (n->is_tag("details") && !dom::has_attribute(n, "open")) {   // closed: only its summary shows
      for (dom::Node* d = n->first_child; d; d = d->next)
        if (d->is_tag("summary")) {
          Style summary;
          if (c.host.computed_style(d, &summary) && summary.display != Display::None) collect_rendered_text(c, d, summary, r, depth + 1);
          break;
        }
      r->need_breaks(1);
      continue;
    }
    if (style.inline_box) {   // (an inline-block is a line of its own inside: its edge spaces go, the text around it stays separated)
      const bool had_space = r->pending_space;
      r->pending_space = false;
      RenderedText inner(c.vm.allocator());
      collect_rendered_text(c, n, style, &inner, depth + 1);
      if (!inner.out.empty()) {
        r->pending_space = had_space;
        for (uint64_t i = 0; i < inner.out.size(); ++i) {
          if (inner.out[i] == '\n') r->line_break();
          else r->put(inner.out[i]);
        }
      } else {
        r->pending_space = had_space;
        r->atom();
      }
    } else {
      collect_rendered_text(c, n, style, r, depth + 1);
    }
    if (block || paragraph || option) r->need_breaks(breaks);
    if (cell) {   // a tab after a cell that another follows, a line break after a row that another follows
      bool more = false;
      for (dom::Node* d = n->next; d && !more; d = d->next) more = d->is_element();
      if (more) {
        r->flush();
        r->pending_space = false;
        r->out.push_back('\t');
        r->line_start = true;
      }
    }
  }
}

// element.innerText. An element that is not rendered gives its textContent.
void rendered_text(DomBindings::Impl& c, dom::Node* n, String* out) {
  Style style;
  bool rendered = n->is_element() && dom::is_connected(n) && c.host.computed_style(n, &style);
  for (dom::Node* a = n; rendered && a && a->is_element(); a = a->parent) {   // (display: none here or above: not rendered)
    Style above;
    rendered = c.host.computed_style(a, &above) && above.display != Display::None;
  }
  if (!rendered) {
    dom::text_content(n, out);
    return;
  }
  out->clear();
  for (const char* tag : {"textarea", "iframe", "video", "audio", "canvas", "img", "input", "object"})
    if (n->is_tag(tag)) return;   // (their content is not text of the page)
  RenderedText r(c.vm.allocator());
  collect_rendered_text(c, n, style, &r, 0);
  out->assign(r.out.view());
}

// --- Reflected attributes --------------------------------------------------------------------------------------------

enum class Reflect : uint8_t { Str, Bool, Int, Url, NullableStr };   // (NullableStr: null while the content attribute is absent - role, crossOrigin; setting null removes it)
struct ReflectedAttribute {
  const char* js;
  const char* attribute;
  Reflect kind;
  const char* tags = nullptr;   // the elements that have it (names with spaces between); nullptr: every element
};

// True if `tags` (names with spaces between, or nullptr for all) lists the element.
bool tag_listed(const dom::Node* n, const char* tags) {
  if (!tags) return true;
  StringView rest(tags);
  while (!rest.empty()) {
    const uint64_t space = rest.find(' '), end = space == StringView::npos ? rest.size() : space;
    if (n->name.view().equals(rest.substr(0, end))) return true;
    rest = end < rest.size() ? rest.substr(end + 1) : StringView();
  }
  return false;
}
const ReflectedAttribute kReflected[] = {
    {"id", "id", Reflect::Str}, {"className", "class", Reflect::Str}, {"title", "title", Reflect::Str}, {"lang", "lang", Reflect::Str}, {"dir", "dir", Reflect::Str},
    {"hidden", "hidden", Reflect::Bool}, {"accessKey", "accesskey", Reflect::Str}, {"tabIndex", "tabindex", Reflect::Int}, {"href", "href", Reflect::Url},
    {"src", "src", Reflect::Url}, {"alt", "alt", Reflect::Str}, {"name", "name", Reflect::Str}, {"type", "type", Reflect::Str}, {"value", "value", Reflect::Str},
    {"placeholder", "placeholder", Reflect::Str}, {"target", "target", Reflect::Str}, {"rel", "rel", Reflect::Str}, {"download", "download", Reflect::Str},
    {"action", "action", Reflect::Url}, {"method", "method", Reflect::Str}, {"htmlFor", "for", Reflect::Str}, {"content", "content", Reflect::Str},
    {"charset", "charset", Reflect::Str}, {"disabled", "disabled", Reflect::Bool}, {"checked", "checked", Reflect::Bool}, {"selected", "selected", Reflect::Bool},
    {"readOnly", "readonly", Reflect::Bool}, {"required", "required", Reflect::Bool}, {"multiple", "multiple", Reflect::Bool}, {"autofocus", "autofocus", Reflect::Bool},
    {"open", "open", Reflect::Bool}, {"async", "async", Reflect::Bool}, {"defer", "defer", Reflect::Bool}, {"reversed", "reversed", Reflect::Bool},
    {"width", "width", Reflect::Int}, {"height", "height", Reflect::Int}, {"colSpan", "colspan", Reflect::Int}, {"rowSpan", "rowspan", Reflect::Int},
    {"maxLength", "maxlength", Reflect::Int}, {"size", "size", Reflect::Int}, {"cols", "cols", Reflect::Int}, {"rows", "rows", Reflect::Int}, {"start", "start", Reflect::Int},
    {"span", "span", Reflect::Int}, {"min", "min", Reflect::Str}, {"max", "max", Reflect::Str}, {"step", "step", Reflect::Str}, {"pattern", "pattern", Reflect::Str},
    {"autocomplete", "autocomplete", Reflect::Str}, {"media", "media", Reflect::Str}, {"role", "role", Reflect::NullableStr}, {"srcset", "srcset", Reflect::Str},
    {"label", "label", Reflect::Str}, {"scope", "scope", Reflect::Str}, {"headers", "headers", Reflect::Str}, {"enctype", "enctype", Reflect::Str},
    {"noValidate", "novalidate", Reflect::Bool}, {"srcdoc", "srcdoc", Reflect::Str}, {"sandbox", "sandbox", Reflect::Str}, {"allow", "allow", Reflect::Str}, {"useMap", "usemap", Reflect::Str}, {"loading", "loading", Reflect::Str}, {"crossOrigin", "crossorigin", Reflect::NullableStr},
    // attributes of particular elements (a property of this name on another element is the script's own)
    {"hreflang", "hreflang", Reflect::Str, "a link"}, {"ping", "ping", Reflect::Str, "a area"}, {"coords", "coords", Reflect::Str, "a area"}, {"shape", "shape", Reflect::Str, "a area"},
    {"rev", "rev", Reflect::Str, "a link"}, {"sizes", "sizes", Reflect::Str, "img source"}, {"integrity", "integrity", Reflect::Str, "link script"}, {"accept", "accept", Reflect::Str, "input"},
    {"dirName", "dirname", Reflect::Str, "input textarea"}, {"formTarget", "formtarget", Reflect::Str, "button input"}, {"imageSrcset", "imagesrcset", Reflect::Str, "link"},
    {"imageSizes", "imagesizes", Reflect::Str, "link"}, {"dateTime", "datetime", Reflect::Str, "time del ins"}, {"httpEquiv", "http-equiv", Reflect::Str, "meta"},
    {"acceptCharset", "accept-charset", Reflect::Str, "form"}, {"abbr", "abbr", Reflect::Str, "td th"}, {"vAlign", "valign", Reflect::Str, "td th tr col colgroup thead tbody tfoot"},
    {"align", "align", Reflect::Str, "div p h1 h2 h3 h4 h5 h6 img iframe table td th tr col colgroup thead tbody tfoot caption hr legend input object embed"},
    {"bgColor", "bgcolor", Reflect::Str, "body table td th tr"}, {"border", "border", Reflect::Str, "img table object"}, {"cellPadding", "cellpadding", Reflect::Str, "table"},
    {"cellSpacing", "cellspacing", Reflect::Str, "table"}, {"frameBorder", "frameborder", Reflect::Str, "iframe frame"}, {"scrolling", "scrolling", Reflect::Str, "iframe frame"},
    {"marginWidth", "marginwidth", Reflect::Str, "iframe frame"}, {"marginHeight", "marginheight", Reflect::Str, "iframe frame"}, {"srclang", "srclang", Reflect::Str, "track"},
    {"event", "event", Reflect::Str, "script"}, {"link", "link", Reflect::Str, "body"}, {"vLink", "vlink", Reflect::Str, "body"}, {"aLink", "alink", Reflect::Str, "body"},
    {"background", "background", Reflect::Str, "body"}, {"color", "color", Reflect::Str, "font basefont"}, {"face", "face", Reflect::Str, "font"}, {"summary", "summary", Reflect::Str, "table"},
    {"rules", "rules", Reflect::Str, "table"}, {"frame", "frame", Reflect::Str, "table"}, {"ch", "char", Reflect::Str, "td th tr col colgroup thead tbody tfoot"},
    {"chOff", "charoff", Reflect::Str, "td th tr col colgroup thead tbody tfoot"}, {"axis", "axis", Reflect::Str, "td th"}, {"clear", "clear", Reflect::Str, "br"},
    {"standby", "standby", Reflect::Str, "object"}, {"archive", "archive", Reflect::Str, "object"}, {"code", "code", Reflect::Str, "object"}, {"codeType", "codetype", Reflect::Str, "object"},
    {"version", "version", Reflect::Str, "html"}, {"scheme", "scheme", Reflect::Str, "meta"}, {"wrap", "wrap", Reflect::Str, "textarea"}, {"valueType", "valuetype", Reflect::Str, "param"},
    {"nonce", "nonce", Reflect::Str, "script style link"},
    {"isMap", "ismap", Reflect::Bool, "img"}, {"noModule", "nomodule", Reflect::Bool, "script"}, {"allowFullscreen", "allowfullscreen", Reflect::Bool, "iframe"},
    {"formNoValidate", "formnovalidate", Reflect::Bool, "button input"}, {"inert", "inert", Reflect::Bool}, {"noWrap", "nowrap", Reflect::Bool, "td th"},
    {"compact", "compact", Reflect::Bool, "dl ol ul menu dir"}, {"noResize", "noresize", Reflect::Bool, "frame"}, {"noShade", "noshade", Reflect::Bool, "hr"},
    {"noHref", "nohref", Reflect::Bool, "area"}, {"default", "default", Reflect::Bool, "track"}, {"playsInline", "playsinline", Reflect::Bool, "video"}, {"declare", "declare", Reflect::Bool, "object"},
    {"cite", "cite", Reflect::Url, "blockquote q del ins"}, {"longDesc", "longdesc", Reflect::Url, "img iframe frame"}, {"poster", "poster", Reflect::Url, "video"},
    {"codeBase", "codebase", Reflect::Url, "object"}, {"data", "data", Reflect::Url, "object"}, {"lowsrc", "lowsrc", Reflect::Url, "img"}, {"manifest", "manifest", Reflect::Url, "html"},
    {"hspace", "hspace", Reflect::Int, "img object"}, {"vspace", "vspace", Reflect::Int, "img object"},
};

// Enumerated attributes: the property is the keyword the attribute's value stands for (compared without case), `missing` while the attribute is absent
// (nullptr: null) and `invalid` for anything else.
struct EnumeratedAttribute {
  const char* js;
  const char* attribute;
  const char* tags;
  const char* keywords;
  const char* missing;
  const char* invalid;
};
#define TCOS_FORM_ENCODINGS "application/x-www-form-urlencoded multipart/form-data text/plain"
const EnumeratedAttribute kEnumerated[] = {
    {"dir", "dir", nullptr, "ltr rtl auto", "", ""},
    {"method", "method", "form", "get post dialog", "get", "get"},
    {"enctype", "enctype", "form", TCOS_FORM_ENCODINGS, "application/x-www-form-urlencoded", "application/x-www-form-urlencoded"},
    {"encoding", "enctype", "form", TCOS_FORM_ENCODINGS, "application/x-www-form-urlencoded", "application/x-www-form-urlencoded"},
    {"formMethod", "formmethod", "button input", "get post dialog", "", "get"},
    {"formEnctype", "formenctype", "button input", TCOS_FORM_ENCODINGS, "", "application/x-www-form-urlencoded"},
    {"crossOrigin", "crossorigin", nullptr, "anonymous use-credentials", nullptr, "anonymous"},
    {"referrerPolicy", "referrerpolicy", "a area img iframe link script",
     "no-referrer no-referrer-when-downgrade same-origin origin strict-origin origin-when-cross-origin strict-origin-when-cross-origin unsafe-url", "", ""},
    {"loading", "loading", "img iframe", "lazy eager", "eager", "eager"},
    {"decoding", "decoding", "img", "async sync auto", "auto", "auto"},
    {"fetchPriority", "fetchpriority", "img link script", "high low auto", "auto", "auto"},
    {"type", "type", "button", "submit reset button", "submit", "submit"},
    {"scope", "scope", "th", "row col rowgroup colgroup", "", ""},
    {"autocomplete", "autocomplete", "form", "on off", "on", "on"},
    {"inputMode", "inputmode", nullptr, "none text tel url email numeric decimal search", "", ""},
    {"enterKeyHint", "enterkeyhint", nullptr, "enter done go next previous search send", "", ""},
    {"popoverTargetAction", "popovertargetaction", "button input", "toggle show hide", "toggle", "toggle"},
    {"kind", "kind", "track", "subtitles captions descriptions chapters metadata", "subtitles", "metadata"},
    {"as", "as", "link", "fetch audio audioworklet document embed font frame iframe image json manifest object paintworklet report script serviceworker sharedworker style track video worker xslt", "", ""},
};
#undef TCOS_FORM_ENCODINGS

const EnumeratedAttribute* find_enumerated(const dom::Node* n, StringView js) {
  for (const EnumeratedAttribute& e : kEnumerated)
    if (js.equals(e.js) && tag_listed(n, e.tags)) return &e;
  return nullptr;
}

// The keyword of an enumerated attribute that `value` stands for (ASCII case does not matter), or nullptr.
StringView enumerated_keyword(const EnumeratedAttribute& e, StringView value) {
  StringView rest(e.keywords);
  while (!rest.empty()) {
    const uint64_t space = rest.find(' '), end = space == StringView::npos ? rest.size() : space;
    const StringView word = rest.substr(0, end);
    if (word.size() == value.size()) {
      bool same = true;
      for (uint64_t i = 0; i < word.size() && same; ++i) {
        const char ch = value[i];
        same = (ch >= 'A' && ch <= 'Z' ? static_cast<char>(ch + 32) : ch) == word[i];
      }
      if (same) return word;
    }
    rest = end < rest.size() ? rest.substr(end + 1) : StringView();
  }
  return StringView();
}

// HTML's "rules for parsing integers": white space, an optional sign, digits; anything after them is ignored. False when there is no number.
bool parse_html_integer(StringView text, double* out) {
  uint64_t i = 0;
  while (i < text.size() && (text[i] == ' ' || text[i] == '\t' || text[i] == '\n' || text[i] == '\f' || text[i] == '\r')) ++i;
  bool negative = false;
  if (i < text.size() && (text[i] == '-' || text[i] == '+')) negative = text[i++] == '-';
  if (i >= text.size() || text[i] < '0' || text[i] > '9') return false;
  double value = 0;
  for (; i < text.size() && text[i] >= '0' && text[i] <= '9'; ++i) value = value * 10 + (text[i] - '0');
  *out = negative ? -value : value;
  return true;
}

// What tabIndex is without a tabindex attribute: 0 for what takes the focus by itself, -1 for the rest.
bool focusable_by_default(const dom::Node* n) {
  if (n->is_tag("a") || n->is_tag("area")) return dom::has_attribute(n, "href");
  if (n->is_tag("summary")) return n->parent && n->parent->is_tag("details");
  if (n->is_tag("audio") || n->is_tag("video")) return dom::has_attribute(n, "controls");
  for (const char* tag : {"button", "input", "select", "textarea", "iframe", "frame", "object", "embed"})
    if (n->is_tag(tag)) return true;
  StringView editable;
  return dom::get_attribute(n, "contenteditable", &editable) && !editable.equals("false");
}

// The value of a reflected integer attribute, by the rules of its kind (limited to a range, with a default when it is missing or not a number).
double reflected_integer(const dom::Node* n, StringView js, bool present, StringView text) {
  double v = 0;
  const bool ok = present && parse_html_integer(text, &v) && v >= -2147483648.0 && v <= 2147483647.0;
  if (js.equals("tabIndex")) return ok ? v : focusable_by_default(n) ? 0 : -1;
  if (js.equals("maxLength") || js.equals("minLength")) return ok && v >= 0 ? v : -1;
  if (js.equals("colSpan") || js.equals("span")) return ok && v >= 1 ? (v > 1000 ? 1000 : v) : 1;
  if (js.equals("rowSpan")) return ok && v >= 0 ? (v > 65534 ? 65534 : v) : 1;
  if (js.equals("size")) return ok && v >= 1 ? v : n->is_tag("input") ? 20 : 0;
  if (js.equals("cols")) return ok && v >= 1 ? v : 20;
  if (js.equals("rows")) return ok && v >= 1 ? v : 2;
  if (js.equals("start")) return ok ? v : 1;
  return ok && v >= 0 ? v : 0;   // (width, height, hspace, vspace: not negative)
}

// width, height, size, cols and rows are numbers on the elements that are sized in pixels or characters (img, canvas, video, input, select, textarea)
// and the content attribute's text on the others that have them, where "50%" and "2*" are values.
bool size_is_text(const dom::Node* n, const char* property) {
  const StringView p(property);
  if (!p.equals("width") && !p.equals("height") && !p.equals("size") && !p.equals("cols") && !p.equals("rows")) return false;
  for (const char* tag : {"iframe", "embed", "object", "td", "th", "table", "col", "colgroup", "hr", "marquee", "font", "frameset"})
    if (n->is_tag(tag)) return true;
  return false;
}

// An element in the SVG namespace: some names are not the reflected attributes of HTML (className is an SVGAnimatedString there), the script's accessors answer.
bool in_svg_namespace(const dom::Node* n) { return n->is_element() && n->ns_set && n->ns.view().equals("http://www.w3.org/2000/svg"); }
bool svg_own_name(StringView js) { return js.equals("className") || js.equals("href") || js.equals("target") || js.equals("type") || js.equals("media") || js.equals("name") || js.equals("content") || js.equals("width") || js.equals("height") || js.equals("max") || js.equals("min") || js.equals("rel") || js.equals("download"); }

const ReflectedAttribute* find_reflected(const dom::Node* n, StringView js) {
  for (const ReflectedAttribute& r : kReflected)
    if (js.equals(r.js) && tag_listed(n, r.tags)) return &r;
  return nullptr;
}

// A prototype the page made says what its own names are: a custom element's class (Polymer elements have an async() method, a `name` or `disabled` property
// of their own), ShadyDOM's ShadyRoot (its firstChild and textContent are the logical tree's). Only the prototypes in front of the interfaces' are looked at.
bool defined_by_script(Vm& vm, JsObject* object, JsString* key) {
  for (JsObject* p = object->proto; p && !p->interface_proto; p = p->proto) {
    Value value;
    uint8_t flags;
    if (vm.own_property(p, key, &value, &flags)) return true;
  }
  return false;
}

// --- Small helpers -----------------------------------------------------------------------------------------------------

bool is_container(const dom::Node* n) { return n->type == dom::NodeType::Element || n->type == dom::NodeType::Document || n->type == dom::NodeType::Fragment; }

void children_of(const dom::Node* n, List<dom::Node*>* out, bool elements_only) {
  for (dom::Node* c = n->first_child; c; c = c->next)
    if (!elements_only || c->is_element()) out->push_back(c);
}

void descendants_with(const dom::Node* root, List<dom::Node*>* out, bool (*pred)(const dom::Node*, const void*), const void* data) {
  for (dom::Node* n = root->first_child; n; n = dom::next_in_tree(n, root))
    if (n->is_element() && pred(n, data)) out->push_back(n);
}

bool has_tag(const dom::Node* n, const void* data) { return static_cast<const StringView*>(data)->equals("*") || n->name.view().equals(*static_cast<const StringView*>(data)); }

bool is_control(const dom::Node* n) { return n->is_tag("input") || n->is_tag("select") || n->is_tag("textarea") || n->is_tag("button") || n->is_tag("fieldset") || n->is_tag("output"); }

JsObject* style_collection_empty(DomBindings::Impl& c) {
  List<dom::Node*> none(c.vm.allocator());
  return make_collection(c, none);
}

// Compiles `selector` and finds what matches below `root` (the first only unless `all`). Throws a SyntaxError for a bad selector (false).
bool select(Vm& vm, dom::Node* root, StringView selector, bool all, List<dom::Node*>* found) {
  dom::SelectorSet set(vm.allocator());
  uint32_t added = 0;
  if (!set.parse(selector, 0, &added, false)) [[unlikely]] {
    String message(vm.allocator());
    message.append("'");
    message.append(selector);
    message.append("' is not a valid selector.");
    return throw_dom(vm, "SyntaxError", message.view());
  }
  const dom::Node* scope = root->is_element() ? root : nullptr;
  for (dom::Node* n = root->first_child; n; n = dom::next_in_tree(n, root)) {
    if (!n->is_element() || !set.matches_any(n, scope)) continue;
    found->push_back(n);
    if (!all) break;
  }
  return true;
}

// The nodes made from the arguments of append() and the like: nodes as they are, anything else as text. Put in a fragment.
dom::Node* nodes_to_fragment(Vm& vm, const Value* args, uint32_t argc) {
  dom::Document& doc = impl(vm).doc;
  dom::Node* fragment = doc.create_fragment();
  if (!fragment) [[unlikely]] {
    throw_dom_error(vm, dom::DomError::OutOfMemory);
    return nullptr;
  }
  for (uint32_t i = 0; i < argc; ++i) {
    dom::Node* n = node_of(args[i]);
    if (n) {
      if (n->type == dom::NodeType::Document) {
        throw_dom(vm, "HierarchyRequestError", "A document cannot be inserted.");
        return nullptr;
      }
      if (dom::append_child(fragment, n) != dom::DomError::None) {
        throw_dom_error(vm, dom::DomError::HierarchyRequest);
        return nullptr;
      }
      continue;
    }
    JsString* text = nullptr;
    if (!vm.to_string(args[i], &text)) return nullptr;   // (null is "null")
    dom::Node* t = doc.create_text(text->view());
    if (!t || dom::append_child(fragment, t) != dom::DomError::None) {
      throw_dom_error(vm, dom::DomError::OutOfMemory);
      return nullptr;
    }
  }
  return fragment;
}

// --- Properties ----------------------------------------------------------------------------------------------------------

Value cached_object(Vm& vm, JsObject* o, const char* name, Value (*make)(DomBindings::Impl&, dom::Node*), dom::Node* n) {
  Value cached;
  JsString* key = vm.intern(name);
  if (vm.get_plain(o, key, &cached)) return cached;
  cached = make(impl(vm), n);
  vm.define(o, key, cached, 0);
  return cached;
}

// --- Live collections ---------------------------------------------------------------------------------------------------------------
// childNodes, children and the getElementsBy* lists show what the tree holds now: the object answers length and the indexes from a list of the nodes that is made
// again when the document has changed since (so a loop over it that changes the tree sees the change, and holding on to one works).

enum class LiveKind : uint8_t { ChildNodes, Children, Tag, Class, Name };

JsObject* live_cache(Vm& vm, JsObject* o) {
  DomBindings::Impl& c = impl(vm);
  dom::Node* root = static_cast<dom::Node*>(o->host_data);
  Value cached, stamp, kind_value, arg_value;
  JsString* cache_key = vm.intern("__lc");
  const double version = static_cast<double>(root->owner->version());
  if (vm.get_plain(o, cache_key, &cached) && cached.is_object() && vm.get_plain(o, vm.intern("__lv"), &stamp) && stamp.is_number() && stamp.u.number == version) return cached.as_object();
  vm.get_plain(o, vm.intern("__lk"), &kind_value);
  vm.get_plain(o, vm.intern("__la"), &arg_value);
  const LiveKind kind = static_cast<LiveKind>(static_cast<int>(kind_value.is_number() ? kind_value.u.number : 0));
  const StringView arg = arg_value.is_string() ? arg_value.as_string()->view() : StringView();
  JsObject* list = vm.new_array();
  auto add = [&](dom::Node* n) { vm.array_push(list, node_value(c, n)); };
  if (kind == LiveKind::ChildNodes || kind == LiveKind::Children) {
    for (dom::Node* d = root->first_child; d; d = d->next)
      if (kind == LiveKind::ChildNodes || d->is_element()) add(d);
  } else {
    for (dom::Node* d = root->first_child; d; d = dom::next_in_tree(d, root)) {
      if (!d->is_element()) continue;
      if (kind == LiveKind::Tag) {
        if (arg.equals("*") || d->name.view().equals(arg)) add(d);
      } else if (kind == LiveKind::Name) {
        StringView v;
        if (dom::get_attribute(d, "name", &v) && v.equals(arg)) add(d);
      } else {   // every class of the (space separated) argument
        bool any = false, all = true;
        uint64_t i = 0;
        while (i < arg.size()) {
          while (i < arg.size() && is_space(arg[i])) ++i;
          const uint64_t start = i;
          while (i < arg.size() && !is_space(arg[i])) ++i;
          if (i > start) {
            any = true;
            if (!dom::has_class(d, arg.substr(start, i - start))) all = false;
          }
        }
        if (any && all) add(d);
      }
    }
  }
  vm.define(o, cache_key, Value::make_object(list), 0);
  vm.define(o, vm.intern("__lv"), num_value(version), 0);
  return list;
}

bool live_get(Vm& vm, JsObject* o, JsString* key, Value* out) {
  const StringView k = key->view();
  if (k.empty() || (k.size() > 1 && k[0] == '_' && k[1] == '_')) return false;
  if (k.equals("length")) {
    *out = num_value(static_cast<double>(live_cache(vm, o)->length));
    return true;
  }
  if (k[0] >= '0' && k[0] <= '9') {
    uint64_t index = 0;
    if (k.parse_uint(&index)) {
      JsObject* list = live_cache(vm, o);
      *out = index < list->length ? list->items[index] : Value();
      return true;
    }
  }
  return false;
}

void live_keys(Vm& vm, JsObject* o, JsObject* keys) {
  const uint32_t n = live_cache(vm, o)->length;
  for (uint32_t i = 0; i < n; ++i) {
    String index(vm.allocator());
    index.append_uint(i);
    vm.array_push(keys, str_value(vm, index.view()));
  }
}

const HostClass kLiveClass = {"HTMLCollection", live_get, nullptr, nullptr, live_keys};

Value make_live(DomBindings::Impl& c, dom::Node* root, LiveKind kind, StringView arg, bool html_collection) {
  Vm& vm = c.vm;
  Value ctor, proto;
  JsObject* base = vm.array_proto();
  if (vm.get_named(Value::make_object(vm.global()), html_collection ? "HTMLCollection" : "NodeList", &ctor) && ctor.is_object() && vm.get_named(ctor, "prototype", &proto) && proto.is_object()) base = proto.as_object();
  JsObject* o = vm.new_host_object(base, &kLiveClass, root);
  vm.define(o, vm.intern("__lk"), num_value(static_cast<double>(kind)), 0);
  vm.define(o, vm.intern("__la"), str_value(vm, arg), 0);
  return Value::make_object(o);
}

Value attributes_value(DomBindings::Impl& c, dom::Node* n) {
  Vm& vm = c.vm;
  JsObject* list = vm.new_array(static_cast<uint32_t>(n->attrs.count()));
  for (uint64_t i = 0; i < n->attrs.count(); ++i) {
    JsObject* a = vm.new_plain();
    vm.define_named(a, "name", str_value(vm, n->attrs[i].name.view()));
    vm.define(a, vm.intern("__v"), str_value(vm, n->attrs[i].value.view()), kWritable);   // (Attr.prototype's value reads it; writing value sets the attribute)
    vm.define_named(a, "specified", bool_value(true));
    vm.define_named(a, "nodeType", num_value(2));
    vm.define_named(a, "nodeName", str_value(vm, n->attrs[i].name.view()));
    {   // namespaceURI, prefix, localName of the attribute
      const StringView full = n->attrs[i].name.view();
      const uint64_t colon = full.find(':');
      vm.define_named(a, "namespaceURI", n->attrs[i].ns.empty() ? Value::make_null() : str_value(vm, n->attrs[i].ns.view()));
      vm.define_named(a, "prefix", colon == StringView::npos ? Value::make_null() : str_value(vm, full.substr(0, colon)));
      vm.define_named(a, "localName", str_value(vm, colon == StringView::npos ? full : full.substr(colon + 1)));
    }
    vm.define_named(a, "ownerElement", node_value(c, n));
    set_interface(vm, a, "Attr");
    vm.array_push(list, Value::make_object(a));
  }
  Value item;
  vm.get_named(Value::make_object(vm.global()), "__collection_item", &item);
  vm.define_named(list, "item", item, kWritable);
  vm.define_named(list, "__owner", node_value(c, n), kWritable);   // (setNamedItem and removeNamedItem act on this element)
  set_interface(vm, list, "NamedNodeMap");
  // attributes["href"]: they can be had by name too, unless the name is one of NamedNodeMap's own ("length", "item").
  for (uint64_t i = 0; i < n->attrs.count(); ++i) {
    const StringView name = n->attrs[i].name.view();
    Value taken;
    if (name.empty() || static_cast<uint8_t>(name[0] - '0') < 10) continue;
    if (vm.get_named(Value::make_object(list), name, &taken) && !taken.is_undefined()) continue;
    vm.define(list, vm.intern(name), list->items[i], 0);
  }
  return Value::make_object(list);
}

// Scrolls an element (the root one: the page) to `x` and `y`; a null one stays. NaN and the infinities count as 0.
void scroll_element(DomBindings::Impl& c, dom::Node* n, const double* x, const double* y) {
  const auto whole = [](double v) { return v - v != 0 ? 0 : v > 100000000 ? 100000000 : v < -100000000 ? -100000000 : static_cast<int32_t>(v < 0 ? v - 0.5 : v + 0.5); };
  if (n == (c.doc.quirks_mode ? c.doc.body() : c.doc.document_element())) {
    if ((!x || whole(*x) == c.scroll_x) && (!y || whole(*y) == c.scroll_y)) return;
    return scroll_window(c, x ? *x : c.scroll_x, y ? *y : c.scroll_y);
  }
  IDomHost::ScrollBox at;
  c.host.scroll_box(n, &at);   // (one that is not laid out yet: from the start)
  c.host.scroll_box_to(n, x ? whole(*x) : at.x, y ? whole(*y) : at.y);
}

bool node_get(Vm& vm, JsObject* o, JsString* key, Value* out) {
  dom::Node* n = static_cast<dom::Node*>(o->host_data);
  DomBindings::Impl& c = impl(vm);
  const StringView k = key->view();
  if (k.size() < 2 || (k[0] == '_' && k[1] == '_')) return false;
  const bool element = n->is_element(), document = n->type == dom::NodeType::Document, container = is_container(n);
  // --- every node
  if (IS("nodeType")) { *out = num_value(n->dom_type ? n->dom_type : static_cast<int>(n->type)); return true; }
  if (IS("target") && n->dom_type == 7) { *out = str_value(vm, n->name.view()); return true; }
  if (n->dom_type == 10) {   // a doctype
    if (IS("name")) { *out = str_value(vm, n->name.view()); return true; }
    if (IS("publicId")) { *out = str_value(vm, n->data.view()); return true; }
    if (IS("systemId")) { *out = str_value(vm, n->qname.view()); return true; }
  }
  if (IS("nodeName")) {
    *out = element ? tag_name_value(vm, n) : str_value(vm, n->name.view());
    return true;
  }
  if (IS("nodeValue")) {
    *out = (n->is_text() || n->type == dom::NodeType::Comment) && n->dom_type != 10 ? str_value(vm, n->data.view()) : Value::make_null();
    return true;
  }
  if (IS("textContent")) {
    if (document || n->dom_type == 10) *out = Value::make_null();
    else {
      String text(vm.allocator());
      dom::text_content(n, &text);
      *out = str_value(vm, text.view());
    }
    return true;
  }
  if (IS("parentNode")) { *out = node_value(c, n->parent); return true; }
  if (IS("parentElement")) { *out = node_value(c, n->parent && n->parent->is_element() ? n->parent : nullptr); return true; }
  if (IS("firstChild")) { *out = node_value(c, n->first_child); return true; }
  if (IS("lastChild")) { *out = node_value(c, n->last_child); return true; }
  if (IS("previousSibling")) { *out = node_value(c, n->prev); return true; }
  if (IS("nextSibling")) { *out = node_value(c, n->next); return true; }
  if (IS("childNodes")) {
    JsString* key = vm.intern("__childNodes");   // (the same object every time)
    if (!vm.get_plain(o, key, out)) {
      *out = make_live(c, n, LiveKind::ChildNodes, StringView(), false);
      vm.define(o, key, *out, 0);
    }
    return true;
  }
  if (IS("ownerDocument")) {
    if (document) { *out = Value::make_null(); return true; }
    const dom::Node* top = n;
    while (top->parent) top = top->parent;
    if (top->type == dom::NodeType::Fragment && top->template_content) {   // what is inside a template belongs to a document of its own
      if (!c.inert_document) c.inert_document = c.host.parse_document(StringView());
      if (c.inert_document) { *out = node_value(c, c.inert_document->root()); return true; }
    }
    *out = node_value(c, n->owner->root());
    return true;
  }
  if (IS("isConnected")) { *out = bool_value(dom::is_connected(n)); return true; }
  if (IS("baseURI")) { *out = str_value(vm, n->owner == &c.doc ? c.host.base_address() : c.host.address()); return true; }
  if (container) {
    if (IS("children")) {
      JsString* key = vm.intern("__children");
      if (!vm.get_plain(o, key, out)) {
        *out = make_live(c, n, LiveKind::Children, StringView(), true);
        vm.define(o, key, *out, 0);
      }
      return true;
    }
    if (IS("firstElementChild")) { *out = node_value(c, dom::first_element_child(n)); return true; }
    if (IS("lastElementChild")) { *out = node_value(c, dom::last_element_child(n)); return true; }
    if (IS("childElementCount")) { *out = num_value(dom::child_element_count(n)); return true; }
  }
  if (element || n->is_text() || n->type == dom::NodeType::Comment) {
    if (IS("previousElementSibling")) { *out = node_value(c, dom::previous_element_sibling(n)); return true; }
    if (IS("nextElementSibling")) { *out = node_value(c, dom::next_element_sibling(n)); return true; }
  }
  if (element && IS("shadowRoot")) { *out = n->shadow && !n->shadow->shadow_closed ? node_value(c, n->shadow) : Value::make_null(); return true; }
  if (element && IS("slot")) {
    StringView slot;
    *out = str_value(vm, dom::get_attribute(n, "slot", &slot) ? slot : StringView());
    return true;
  }
  if (n->shadow_host) {   // a shadow root
    if (IS("host")) { *out = node_value(c, n->shadow_host); return true; }
    if (IS("activeElement")) {   // the focused element if it is in this tree (one in a tree inside it shows as that tree's host)
      dom::Node* focused = c.host.focused();
      for (;;) {
        dom::Node* top = focused;
        while (top && top->parent) top = top->parent;
        if (!focused || top == n) break;
        if (!top || !top->shadow_host) { focused = nullptr; break; }
        focused = top->shadow_host;
      }
      *out = node_value(c, focused);
      return true;
    }
    if (IS("mode")) { *out = str_value(vm, n->shadow_closed ? "closed" : "open"); return true; }
  }
  if (n->is_text() && IS("wholeText")) {   // the text of the run of adjacent text nodes around this one
    dom::Node* first = n;
    while (first->prev && first->prev->is_text()) first = first->prev;
    String all(vm.allocator());
    for (dom::Node* t = first; t && t->is_text(); t = t->next) all.append(t->data.view());
    *out = str_value(vm, all.view());
    return true;
  }
  if ((n->is_text() || n->type == dom::NodeType::Comment) && n->dom_type != 10 && IS("length")) { *out = num_value(static_cast<double>(utf16_length(n->data.view()))); return true; }
  if ((n->is_text() || n->type == dom::NodeType::Comment) && n->dom_type != 10 && IS("data")) { *out = str_value(vm, n->data.view()); return true; }
  // --- documents
  if (document) {
    if (IS("documentElement")) { *out = node_value(c, n->owner->document_element()); return true; }
    if (IS("head")) { *out = node_value(c, n->owner->head()); return true; }
    if (IS("body")) { *out = node_value(c, n->owner->body()); return true; }
    if (IS("title")) {
      String title(vm.allocator());
      document_title(*n->owner, &title);
      *out = str_value(vm, title.view());
      return true;
    }
    if (IS("URL") || IS("documentURI")) { *out = str_value(vm, c.host.address()); return true; }
    if (IS("domain")) {
      AddressParts parts(vm.allocator());
      split_address(c.host.address(), &parts);
      *out = str_value(vm, parts.hostname.view());
      return true;
    }
    if (IS("cookie")) {
      String jar(vm.allocator());
      c.host.cookie_get(&jar);
      *out = str_value(vm, jar.view());
      return true;
    }
    if (IS("characterSet") || IS("charset") || IS("inputEncoding")) { *out = str_value(vm, n->owner->character_set.view()); return true; }
    if (IS("contentType")) { *out = str_value(vm, n->owner->content_type.empty() ? StringView("text/html") : n->owner->content_type.view()); return true; }
    if (IS("compatMode")) { *out = str_value(vm, n->owner->quirks_mode ? "BackCompat" : "CSS1Compat"); return true; }
    if (IS("doctype")) {   // the doctype node among the children of the document
      *out = Value::make_null();
      for (dom::Node* d = n->first_child; d; d = d->next)
        if (d->dom_type == 10) { *out = node_value(c, d); break; }
      return true;
    }
    if (IS("defaultView")) { *out = n->owner == &c.doc ? Value::make_object(vm.global()) : Value::make_null(); return true; }   // (a document made by DOMParser or createHTMLDocument has no window)
    if (IS("location")) { *out = object_value(c.location); return true; }
    if (IS("activeElement")) {   // what has the focus, as seen from the page: an element inside a shadow tree shows up as the host
      dom::Node* focused = c.host.focused();
      if (!focused) focused = c.host.entered_frame();
      for (;;) {
        dom::Node* top = focused;
        while (top && top->parent) top = top->parent;
        if (!top || !top->shadow_host) break;
        focused = top->shadow_host;
      }
      *out = node_value(c, focused ? focused : n->owner->body());
      return true;
    }
    if (IS("scrollingElement")) { *out = node_value(c, n->owner->document_element()); return true; }
    if (IS("currentScript")) { *out = node_value(c, c.current_script); return true; }
    if (IS("hidden")) { *out = bool_value(c.page_hidden); return true; }
    if (IS("visibilityState")) { *out = str_value(vm, c.page_hidden ? "hidden" : "visible"); return true; }
    if (IS("referrer")) { *out = str_value(vm, c.host.referrer()); return true; }
    if (IS("lastModified")) { *out = str_value(vm, ""); return true; }
    if (IS("forms") || IS("images") || IS("links") || IS("scripts") || IS("anchors") || IS("embeds")) {
      List<dom::Node*> list(vm.allocator());
      for (dom::Node* d = n->first_child; d; d = dom::next_in_tree(d, n)) {
        if (!d->is_element()) continue;
        if ((IS("forms") && d->is_tag("form")) || (IS("images") && d->is_tag("img")) || (IS("scripts") && d->is_tag("script")) || (IS("embeds") && d->is_tag("embed")) ||
            (IS("links") && (d->is_tag("a") || d->is_tag("area")) && dom::has_attribute(d, "href")) || (IS("anchors") && d->is_tag("a") && dom::has_attribute(d, "name")))
          list.push_back(d);
      }
      *out = Value::make_object(make_collection(c, list));
      return true;
    }
    return false;
  }
  if (!element) return false;
  // --- elements
  if (IS("tagName")) { *out = tag_name_value(vm, n); return true; }
  if (IS("localName")) { *out = str_value(vm, local_name_of(n)); return true; }
  if (IS("namespaceURI")) {
    if (!n->ns_set) *out = str_value(vm, "http://www.w3.org/1999/xhtml");
    else *out = n->ns.empty() ? Value::make_null() : str_value(vm, n->ns.view());
    return true;
  }
  if (IS("prefix")) {
    const uint64_t colon = n->qname.view().find(':');
    *out = colon == StringView::npos ? Value::make_null() : str_value(vm, n->qname.view().substr(0, colon));
    return true;
  }
  if (IS("innerHTML")) {
    String html(vm.allocator());
    dom::inner_html(n, &html);
    *out = str_value(vm, html.view());
    return true;
  }
  if (IS("outerHTML")) {
    String html(vm.allocator());
    dom::outer_html(n, &html);
    *out = str_value(vm, html.view());
    return true;
  }
  if (IS("innerText") || IS("outerText")) {
    String text(vm.allocator());
    rendered_text(c, n, &text);
    *out = str_value(vm, text.view());
    return true;
  }
  if (IS("classList")) { *out = cached_object(vm, o, "__classList", make_token_list, n); return true; }
  if (IS("style")) { *out = cached_object(vm, o, "__style", make_style_object, n); return true; }
  if (IS("dataset")) { *out = cached_object(vm, o, "__dataset", make_dataset, n); return true; }
  if (IS("attributes")) { *out = attributes_value(c, n); return true; }
  if (IS("offsetWidth") || IS("offsetHeight") || IS("offsetLeft") || IS("offsetTop") || IS("clientWidth") || IS("clientHeight") || IS("clientLeft") || IS("clientTop") ||
      IS("scrollWidth") || IS("scrollHeight") || IS("scrollLeft") || IS("scrollTop")) {
    double box[8];
    *out = num_value(0);
    // The root element's client area is the viewport (CSSOM View; in quirks mode the body's is), whatever the size of its box: pages size things to the window by
    // document.documentElement.clientHeight (YouTube's player was made 240 pixels tall, the height of <html>'s box). Its scroll size is at least the viewport.
    const bool viewport_element = element && n == (c.doc.quirks_mode ? c.doc.body() : c.doc.document_element());
    if (viewport_element && (IS("clientWidth") || IS("clientHeight") || IS("scrollWidth") || IS("scrollHeight"))) {
      const MediaEnvironment& view = c.host.media();
      const bool width = IS("clientWidth") || IS("scrollWidth");
      double size = width ? view.width : view.height;
      int32_t across = 0, down = 0, before = 0;
      if ((IS("scrollWidth") || IS("scrollHeight")) && c.host.page_extent(&across, &down, &before) && (width ? across - before : down) > size) size = width ? across - before : down;
      *out = num_value(static_cast<double>(static_cast<int64_t>(size + 0.5)));
      return true;
    }
    IDomHost::ScrollBox scrolls;
    if (element && (IS("scrollWidth") || IS("scrollHeight")) && c.host.scroll_box(n, &scrolls)) {
      *out = num_value(IS("scrollWidth") ? scrolls.width + scrolls.max_x - scrolls.min_x : scrolls.height + scrolls.max_y);
      return true;
    }
    if (element && (IS("scrollTop") || IS("scrollLeft"))) {
      const bool down = IS("scrollTop");
      if (viewport_element) *out = num_value(down ? c.scroll_y : c.scroll_x);
      else if (c.host.scroll_box(n, &scrolls)) *out = num_value(down ? scrolls.y : scrolls.x);
      return true;
    }
    if (element && (IS("offsetWidth") || IS("offsetHeight") || IS("clientWidth") || IS("clientHeight") || IS("scrollWidth") || IS("scrollHeight")) && c.host.node_rect(n, box)) {
      const bool width = IS("offsetWidth") || IS("clientWidth") || IS("scrollWidth");
      double size = width ? box[2] : box[3];
      if (!IS("offsetWidth") && !IS("offsetHeight")) {   // the client and scroll sizes are of the padding box: without the borders (0 for an inline box)
        Style style;
        if (c.host.computed_style(n, &style)) {
          if (style.display == Display::Inline && !style.inline_box && box[4] == 0 && box[5] == 0) size = 0;
          else size -= width ? border_px(style, 3) + border_px(style, 1) : border_px(style, 0) + border_px(style, 2);
        }
      }
      *out = num_value(size < 0 ? 0 : static_cast<double>(static_cast<int64_t>(size + 0.5)));
    }
    if (element && (IS("clientLeft") || IS("clientTop")) && c.host.node_rect(n, box)) {   // the width of the left / top border
      Style style;
      if (c.host.computed_style(n, &style) && !(style.display == Display::Inline && !style.inline_box)) *out = num_value(static_cast<double>(static_cast<int64_t>(border_px(style, IS("clientLeft") ? 3 : 0) + 0.5)));
    }
    if (element && (IS("offsetLeft") || IS("offsetTop")) && c.host.node_rect(n, box)) {   // from the padding edge of the offset parent (the document without one)
      double x = box[0], y = box[1];
      double parent_box[8];
      if (dom::Node* parent = offset_parent(c, n); parent && c.host.node_rect(parent, parent_box)) {
        Style style;
        const bool styled = c.host.computed_style(parent, &style);
        // (a body that is not positioned stands for the page: the offsets are from the top left of the document, as every browser has them)
        if (parent == c.doc.body() && (!styled || style.position == Position::Static)) parent_box[0] = parent_box[1] = 0;
        x -= parent_box[0] + (styled ? border_px(style, 3) : 0);
        y -= parent_box[1] + (styled ? border_px(style, 0) : 0);
      } else if (Style style; !parent && c.host.computed_style(n, &style) && style.position == Position::Fixed) {
        x -= c.scroll_x;   // (from the top left of the window)
        y -= c.scroll_y;
      }
      const double v = IS("offsetLeft") ? x : y;
      *out = num_value(static_cast<double>(static_cast<int64_t>(v < 0 ? v - 0.5 : v + 0.5)));
    }
    return true;
  }
  if (IS("offsetParent")) { *out = element ? node_value(c, offset_parent(c, n)) : Value::make_null(); return true; }
  if (IS("isContentEditable")) {   // the nearest contenteditable attribute on the way up decides
    bool editable = false;
    for (const dom::Node* a = n; a && a->is_element(); a = a->parent) {
      StringView v;
      if (!dom::get_attribute(a, "contenteditable", &v)) continue;
      if (v.empty() || v.equals_ignore_case("true") || v.equals_ignore_case("plaintext-only")) editable = true;
      else if (!v.equals_ignore_case("false")) continue;   // (an unknown value inherits)
      break;
    }
    *out = bool_value(editable);
    return true;
  }
  if (IS("contentEditable")) {
    StringView v;
    const bool present = dom::get_attribute(n, "contenteditable", &v);
    *out = str_value(vm, !present ? "inherit" : v.empty() || v.equals_ignore_case("true") ? "true" : v.equals_ignore_case("false") ? "false" : v.equals_ignore_case("plaintext-only") ? "plaintext-only" : "inherit");
    return true;
  }
  if (IS("draggable")) {   // true / false as written, else what the element is by itself (images and links)
    StringView v;
    const bool present = dom::get_attribute(n, "draggable", &v);
    *out = bool_value(present && v.equals_ignore_case("true") ? true : present && v.equals_ignore_case("false") ? false : n->is_tag("img") || (n->is_tag("a") && dom::has_attribute(n, "href")));
    return true;
  }
  if (IS("spellcheck")) {
    bool on = true;
    for (const dom::Node* a = n; a && a->is_element(); a = a->parent) {
      StringView v;
      if (!dom::get_attribute(a, "spellcheck", &v)) continue;
      if (v.empty() || v.equals_ignore_case("true")) break;
      if (v.equals_ignore_case("false")) { on = false; break; }
    }
    *out = bool_value(on);
    return true;
  }
  if (IS("sheet")) {   // the CSSStyleSheet of a <style> or <link rel=stylesheet>: the built-in script makes it
    *out = Value::make_null();
    Value make;
    if (element && (n->is_tag("style") || n->is_tag("link")) && vm.get_named(Value::make_object(vm.global()), "__sheet_of", &make) && Vm::is_callable(make)) {
      const Value arg = node_value(c, n);
      if (!vm.call(make, Value(), &arg, 1, out)) {
        String ignored(vm.allocator());
        vm.take_exception(&ignored);
        *out = Value::make_null();
      }
    }
    return true;
  }
  if (element && IS("content") && n->is_tag("template")) {
    *out = node_value(c, dom::template_content(n));
    return true;
  }
  if (element && is_form_element(n) && form_get(c, n, k, out)) return true;
  if (IS("form")) {
    dom::Node* f = nullptr;
    if (is_control(n))
      for (dom::Node* p = n->parent; p && !f; p = p->parent)
        if (p->is_tag("form")) f = p;
    *out = node_value(c, f);
    return true;
  }
  if (IS("elements") && n->is_tag("form")) {
    List<dom::Node*> list(vm.allocator());
    for (dom::Node* d = n->first_child; d; d = dom::next_in_tree(d, n))
      if (d->is_element() && is_control(d)) list.push_back(d);
    *out = Value::make_object(make_collection(c, list));
    return true;
  }
  const bool section = n->is_tag("thead") || n->is_tag("tbody") || n->is_tag("tfoot");
  if (IS("rows") && (n->is_tag("table") || section)) {   // a table's rows: the head's, then the body's (and the table's own), then the foot's; a section's: its own
    List<dom::Node*> list(vm.allocator());
    auto rows_of = [&](dom::Node* parent) {
      for (dom::Node* d = parent->first_child; d; d = d->next)
        if (d->is_element() && d->is_tag("tr")) list.push_back(d);
    };
    if (section) {
      rows_of(n);
    } else {
      for (dom::Node* d = n->first_child; d; d = d->next)
        if (d->is_tag("thead")) rows_of(d);
      for (dom::Node* d = n->first_child; d; d = d->next) {
        if (d->is_tag("tr")) list.push_back(d);
        else if (d->is_tag("tbody")) rows_of(d);
      }
      for (dom::Node* d = n->first_child; d; d = d->next)
        if (d->is_tag("tfoot")) rows_of(d);
    }
    *out = Value::make_object(make_collection(c, list));
    return true;
  }
  if ((IS("options") && n->is_tag("select")) || (IS("cells") && n->is_tag("tr"))) {
    List<dom::Node*> list(vm.allocator());
    for (dom::Node* d = n->first_child; d; d = dom::next_in_tree(d, n)) {
      if (!d->is_element()) continue;
      if (IS("cells") && d->parent != n) continue;   // (a row's own cells, not those of a table inside one)
      if ((IS("options") && d->is_tag("option")) || (IS("cells") && (d->is_tag("td") || d->is_tag("th")))) list.push_back(d);
    }
    JsObject* collection = make_collection(c, list);
    if (IS("options")) {   // (an HTMLOptionsCollection acts on its select)
      set_interface(vm, collection, "HTMLOptionsCollection");
      vm.define_named(collection, "__owner", node_value(c, n), kWritable);
    }
    *out = Value::make_object(collection);
    return true;
  }
  if (IS("selectedIndex") && n->is_tag("select")) {
    int index = -1, i = 0;
    for (dom::Node* d = n->first_child; d; d = dom::next_in_tree(d, n)) {
      if (!d->is_tag("option")) continue;
      if (dom::has_attribute(d, "selected") && index < 0) index = i;
      ++i;
    }
    *out = num_value(index < 0 && i > 0 ? 0 : index);
    return true;
  }
  if (IS("text") && (n->is_tag("option") || n->is_tag("a") || n->is_tag("script") || n->is_tag("title"))) {
    String text(vm.allocator());
    dom::text_content(n, &text);
    *out = str_value(vm, text.view());
    return true;
  }
  if (IS("value") && n->is_tag("textarea")) {
    String text(vm.allocator());
    dom::text_content(n, &text);
    *out = str_value(vm, text.view());
    return true;
  }
  if (element && (n->is_tag("img") || n->is_tag("video") || n->is_tag("audio") || n->is_tag("canvas") || n->is_tag("track")) && media_get(c, n, k, out)) return true;
  if (IS("type") && !dom::has_attribute(n, "type")) {
    if (n->is_tag("input")) { *out = str_value(vm, "text"); return true; }
    if (n->is_tag("button")) { *out = str_value(vm, "submit"); return true; }
  }
  if ((IS("htmlFor") && n->is_tag("output")) || (IS("sandbox") && n->is_tag("iframe")) || (IS("disabled") && (n->is_tag("style") || n->is_tag("link")))) return false;   // (token lists, and the flag of a style sheet: the script's accessors)
  if (in_svg_namespace(n) && svg_own_name(k)) return false;
  if (const EnumeratedAttribute* e = element ? find_enumerated(n, k) : nullptr) {
    StringView v;
    if (!dom::get_attribute(n, e->attribute, &v)) {
      *out = e->missing ? str_value(vm, e->missing) : Value::make_null();
    } else {
      const StringView word = enumerated_keyword(*e, v);
      *out = str_value(vm, !word.empty() ? word : StringView(e->invalid));
    }
    return true;
  }
  if (const ReflectedAttribute* r = find_reflected(n, k)) {
    StringView v;
    const bool present = dom::get_attribute(n, r->attribute, &v);
    switch (IS("value") && n->is_tag("li") ? Reflect::Int : r->kind == Reflect::Int && size_is_text(n, r->js) ? Reflect::Str : r->kind) {   // (an <li>'s value is a number)
      case Reflect::Bool: *out = bool_value(present); return true;
      case Reflect::NullableStr: *out = present ? str_value(vm, v) : Value::make_null(); return true;
      case Reflect::Int:
        *out = num_value(reflected_integer(n, r->js, present, v));
        return true;
      case Reflect::Url: {
        if (!present) { *out = str_value(vm, ""); return true; }
        String resolved(vm.allocator());
        String recoded(vm.allocator());
        if (n->owner->character_encoding != 0 && dom::output_encoding(static_cast<dom::Encoding>(n->owner->character_encoding)) != dom::Encoding::Utf8) {   // a page in another encoding: the query is made in it
          const StringView written = v.trimmed();
          const uint64_t q = written.find('?');
          if (q != StringView::npos) {
            const uint64_t hash = written.find('#');
            const uint64_t end = hash == StringView::npos || hash < q ? written.size() : hash;
            if (hash == StringView::npos || hash > q) {
              const bool special = written.starts_with("http") || written.starts_with("ws") || written.starts_with("ftp") || written.starts_with("file") ||
                                   (!written.contains(':') && (c.host.base_address().starts_with("http") || c.host.base_address().starts_with("ws") || c.host.base_address().starts_with("ftp") || c.host.base_address().starts_with("file")));
              recoded.append(written.substr(0, q + 1));
              dom::encode_url_query(static_cast<dom::Encoding>(n->owner->character_encoding), written.substr(q + 1, end - q - 1), special, &recoded);
              recoded.append(written.substr(end));
              v = recoded.view();
            }
          }
        }
        String escaped(vm.allocator());
        bool non_ascii = false;
        for (uint64_t i = 0; i < v.size() && !non_ascii; ++i) non_ascii = static_cast<uint8_t>(v[i]) >= 0x80;
        if (non_ascii) {   // (an address with characters beyond ASCII is read as its UTF-8 bytes, percent-encoded)
          static const char kHex[] = "0123456789ABCDEF";
          for (const char ch : v) {
            const uint8_t byte = static_cast<uint8_t>(ch);
            if (byte < 0x80) escaped.push_back(ch);
            else { escaped.push_back('%'); escaped.push_back(kHex[byte >> 4]); escaped.push_back(kHex[byte & 15]); }
          }
          v = escaped.view();
        }
        if (!v.empty() && resolve_reference(vm.allocator(), c.host.base_address(), v, &resolved)) {
          const uint64_t hash = v.trimmed().find('#');   // (the address to fetch has no fragment; the property keeps the one that was written)
          if (hash != StringView::npos) {
            const uint64_t old = resolved.view().find('#');
            if (old != StringView::npos) resolved.truncate(old);
            resolved.append(v.trimmed().substr(hash));
          }
          *out = str_value(vm, resolved.view());
        } else {
          *out = str_value(vm, v);
        }
        return true;
      }
      default: *out = str_value(vm, present ? v : StringView()); return true;
    }
  }
  if (element && n->is_tag("form") && form_lookup_named(c, n, k, out)) return true;
  return false;
}

HostClass::Set node_set(Vm& vm, JsObject* o, JsString* key, const Value& value) {
  dom::Node* n = static_cast<dom::Node*>(o->host_data);
  DomBindings::Impl& c = impl(vm);
  const StringView k = key->view();
  if (k.size() < 2 || (k[0] == '_' && k[1] == '_')) return HostClass::Set::NotHandled;
  if (k.equals("onwheel")) c.doc.has_wheel_handler = c.doc.has_wheel_handler || Vm::is_callable(value);
  const bool element = n->is_element(), document = n->type == dom::NodeType::Document;
  String text(vm.allocator());
  auto done = [&](dom::DomError e) {
    if (e == dom::DomError::None) return HostClass::Set::Handled;
    throw_dom_error(vm, e);
    return HostClass::Set::Threw;
  };
  if (element && (n->is_tag("img") || n->is_tag("video") || n->is_tag("audio") || n->is_tag("canvas") || n->is_tag("track"))) {
    const HostClass::Set handled = media_set(c, n, k, value);
    if (handled != HostClass::Set::NotHandled) return handled;
  }
  if (element && is_form_element(n)) {
    const HostClass::Set handled = form_set(c, n, k, value);
    if (handled != HostClass::Set::NotHandled) return handled;
  }
  if (element && IS("innerText")) {   // the lines of the text become text nodes with <br> elements between them
    if (!arg_text(vm, value, &text)) [[unlikely]] return HostClass::Set::Threw;
    const StringView all = text.view();
    if (all.find('\n') == StringView::npos && all.find('\r') == StringView::npos) return done(dom::set_text_content(n, all));
    dom::DomError e = dom::set_text_content(n, StringView());
    for (uint64_t at = 0; e == dom::DomError::None && at <= all.size();) {
      uint64_t end = at;
      while (end < all.size() && all[end] != '\n' && all[end] != '\r') ++end;
      if (end > at) {
        dom::Node* line = n->owner->create_text(all.substr(at, end - at));
        e = line ? dom::append_child(n, line) : dom::DomError::OutOfMemory;
      }
      if (end >= all.size()) break;
      if (e == dom::DomError::None) {
        dom::Node* br = n->owner->create_element("br");
        e = br ? dom::append_child(n, br) : dom::DomError::OutOfMemory;
      }
      at = end + (all[end] == '\r' && end + 1 < all.size() && all[end + 1] == '\n' ? 2 : 1);
    }
    return done(e);
  }
  if (IS("textContent") || (element && IS("outerText"))) {
    if (document) return HostClass::Set::Handled;
    if (!arg_text(vm, value, &text)) [[unlikely]] return HostClass::Set::Threw;
    if (n->is_text() || n->type == dom::NodeType::Comment) return replace_data(c, n, 0, utf16_length(n->data.view()), text.view()) ? HostClass::Set::Handled : HostClass::Set::Threw;
    return done(dom::set_text_content(n, text.view()));
  }
  if (IS("nodeValue") || ((n->is_text() || n->type == dom::NodeType::Comment) && IS("data"))) {
    if (n->is_text() || n->type == dom::NodeType::Comment) {
      if (value.is_undefined() && IS("data")) text.append("undefined");   // (data takes null as "", anything else as its string; nodeValue takes undefined as null)
      else if (!arg_text(vm, value, &text)) [[unlikely]] return HostClass::Set::Threw;
      return replace_data(c, n, 0, utf16_length(n->data.view()), text.view()) ? HostClass::Set::Handled : HostClass::Set::Threw;
    }
    return HostClass::Set::Handled;
  }
  if (document) {
    if (IS("title")) {
      if (!arg_text(vm, value, &text)) [[unlikely]] return HostClass::Set::Threw;
      dom::Node* title = nullptr;
      for (dom::Node* d = n->first_child; d && !title; d = dom::next_in_tree(d, n))
        if (d->is_tag("title")) title = d;
      if (!title) {
        dom::Node* head = n->owner->head();
        if (!head) return HostClass::Set::Handled;
        title = n->owner->create_element("title");
        if (!title || dom::append_child(head, title) != dom::DomError::None) return done(dom::DomError::OutOfMemory);
      }
      return done(dom::set_text_content(title, text.view()));
    }
    if (IS("cookie")) {
      if (!arg_text(vm, value, &text)) [[unlikely]] return HostClass::Set::Threw;
      c.host.cookie_set(text.view());
      return HostClass::Set::Handled;
    }
    if (IS("location")) {
      if (!arg_text(vm, value, &text)) [[unlikely]] return HostClass::Set::Threw;
      c.host.navigate(text.view(), false);
      return HostClass::Set::Handled;
    }
    return HostClass::Set::NotHandled;
  }
  if (!element && n->shadow_host && IS("innerHTML")) {   // shadowRoot.innerHTML = ...
    if (!arg_text(vm, value, &text)) [[unlikely]] return HostClass::Set::Threw;
    return done(dom::set_inner_html(n, text.view()));
  }
  if (!element) return HostClass::Set::NotHandled;
  if (IS("slot")) {
    if (!arg_text(vm, value, &text)) [[unlikely]] return HostClass::Set::Threw;
    return done(dom::set_attribute(n, "slot", text.view()));
  }
  if (IS("innerHTML")) {
    if (!arg_text(vm, value, &text)) [[unlikely]] return HostClass::Set::Threw;
    return done(dom::set_inner_html(n, text.view()));
  }
  if (IS("outerHTML")) {
    if (!arg_text(vm, value, &text)) [[unlikely]] return HostClass::Set::Threw;
    dom::Node* parent = n->parent;
    if (!parent) return HostClass::Set::Handled;
    if (parent->type == dom::NodeType::Document) [[unlikely]] {
      throw_dom(vm, "NoModificationAllowedError", "Failed to set the 'outerHTML' property on 'Element': This element's parent is of type '#document', which is not an element node.");
      return HostClass::Set::Threw;
    }
    dom::Node* fragment = dom::parse_fragment(*n->owner, text.view(), parent);
    if (!fragment) return done(dom::DomError::OutOfMemory);
    return done(dom::replace_child(parent, fragment, n));
  }
  if (element && IS("contentEditable")) {
    if (!arg_string(vm, value, &text)) [[unlikely]] return HostClass::Set::Threw;
    const StringView v = text.view();
    if (v.equals_ignore_case("inherit")) {
      dom::remove_attribute(n, "contenteditable");
      return HostClass::Set::Handled;
    }
    if (!v.equals_ignore_case("true") && !v.equals_ignore_case("false") && !v.equals_ignore_case("plaintext-only")) [[unlikely]] {
      throw_dom(vm, "SyntaxError", "The value provided is not one of 'true', 'false', 'plaintext-only', or 'inherit'.");
      return HostClass::Set::Threw;
    }
    return done(dom::set_attribute(n, "contenteditable", v));
  }
  if (element && (IS("draggable") || IS("spellcheck"))) return done(dom::set_attribute(n, IS("draggable") ? "draggable" : "spellcheck", Vm::to_boolean(value) ? "true" : "false"));
  if (IS("style")) {   // style = "..." sets the style attribute
    if (!arg_text(vm, value, &text)) [[unlikely]] return HostClass::Set::Threw;
    return done(dom::set_attribute(n, "style", text.view()));
  }
  if (IS("scrollTop") || IS("scrollLeft")) {
    double to;
    if (!vm.to_number(value, &to)) [[unlikely]] return HostClass::Set::Threw;
    if (element) scroll_element(c, n, IS("scrollLeft") ? &to : nullptr, IS("scrollTop") ? &to : nullptr);
    return HostClass::Set::Handled;
  }
  if (IS("offsetWidth") || IS("offsetHeight") || IS("classList") || IS("dataset") || IS("attributes") || IS("tagName") || IS("children") ||
      IS("parentNode") || IS("childNodes") || IS("nodeType") || IS("nodeName"))
    return HostClass::Set::Handled;   // (read-only or without effect here)
  if (IS("value") && n->is_tag("textarea")) {
    if (!arg_text(vm, value, &text)) [[unlikely]] return HostClass::Set::Threw;
    return done(dom::set_text_content(n, text.view()));
  }
  if ((IS("htmlFor") && n->is_tag("output")) || (IS("sandbox") && n->is_tag("iframe")) || (IS("disabled") && (n->is_tag("style") || n->is_tag("link")))) return HostClass::Set::NotHandled;
  if (in_svg_namespace(n) && svg_own_name(k)) return HostClass::Set::NotHandled;
  if (const EnumeratedAttribute* e = element ? find_enumerated(n, k) : nullptr) {
    if (!e->missing && value.is_nullish()) {   // (a nullable one: null takes the attribute away)
      dom::remove_attribute(n, e->attribute);
      return HostClass::Set::Handled;
    }
    if (!arg_string(vm, value, &text)) [[unlikely]] return HostClass::Set::Threw;
    return done(dom::set_attribute(n, e->attribute, text.view()));
  }
  if (const ReflectedAttribute* r = find_reflected(n, k)) {
    switch (r->kind) {
      case Reflect::Bool: {
        const DetailsWatch watch(c, n);
        dom::DomError e = dom::DomError::None;
        if (Vm::to_boolean(value)) e = dom::set_attribute(n, r->attribute, "");
        else dom::remove_attribute(n, r->attribute);
        watch.changed();
        return done(e);
      }
      default:
        if (r->kind == Reflect::NullableStr && value.is_nullish()) {
          dom::remove_attribute(n, r->attribute);
          return HostClass::Set::Handled;
        }
        if (r->kind == Reflect::Int && !size_is_text(n, r->js)) {   // (a number: converted the way WebIDL converts to a long)
          double d = 0;
          if (!vm.to_number(value, &d)) [[unlikely]] return HostClass::Set::Threw;
          if (d != d || d - d != 0) d = 0;   // (NaN and the infinities are 0)
          d = d < 0 ? -static_cast<double>(static_cast<uint64_t>(-d)) : static_cast<double>(static_cast<uint64_t>(d));
          const StringView js(r->js);
          if ((js.equals("maxLength") || js.equals("minLength")) && d < 0) [[unlikely]] {
            throw_dom(vm, "IndexSizeError", "The value provided is negative.");
            return HostClass::Set::Threw;
          }
          const bool unsigned_kind = !js.equals("tabIndex") && !js.equals("start") && !js.equals("maxLength") && !js.equals("minLength");
          if (unsigned_kind && (d < 0 || d > 2147483647.0)) d = js.equals("colSpan") || js.equals("rowSpan") || js.equals("span") ? 1 : js.equals("size") || js.equals("cols") ? 20 : js.equals("rows") ? 2 : 0;
          if (unsigned_kind && d == 0 && (js.equals("size") || js.equals("cols") || js.equals("rows") || js.equals("span") || js.equals("colSpan"))) d = reflected_integer(n, js, false, StringView());
          String number(vm.allocator());
          if (d < 0) number.push_back('-');
          number.append_uint(static_cast<uint64_t>(d < 0 ? -d : d));
          return done(dom::set_attribute(n, r->attribute, number.view()));
        }
        if (!arg_string(vm, value, &text)) [[unlikely]] return HostClass::Set::Threw;
        return done(dom::set_attribute(n, r->attribute, text.view()));
    }
  }
  return HostClass::Set::NotHandled;
}

// --- Methods: nodes ------------------------------------------------------------------------------------------------------

// A node from another document brought into this one (appendChild, adoptNode ...): it is made again in the document's own memory, and the script's object for
// it (and for what is under it) is pointed at the new nodes, so that what a script holds on to stays the same node.
void adopt_moved(dom::Node* from, dom::Node* to, void* user) {
  Vm& vm = *static_cast<Vm*>(user);
  if (impl(vm).live.active()) {   // (a range in the node goes with it, and the document it is now in has to tell of its changes)
    impl(vm).live.node_moved(from, to);
    attach_live(impl(vm), to);
  }
  if (!from->script) return;
  JsObject* w = static_cast<JsObject*>(from->script);
  w->host_data = to;
  to->script = w;
  from->script = nullptr;
  for (const char* cached : {"__classList", "__style", "__dataset", "__childNodes", "__children", "__attributes"}) vm.delete_property(w, vm.intern(cached));   // (they point at the old node)
}

bool adopt_node(Vm& vm, dom::Node** node, dom::Document& target) {
  dom::Node* n = *node;
  if (n->owner == &target) return true;
  if (n->type == dom::NodeType::Document) [[unlikely]] return throw_dom(vm, "NotSupportedError", "A document cannot be adopted.");
  if (n->shadow_host) [[unlikely]] return throw_dom(vm, "HierarchyRequestError", "A shadow root cannot be adopted.");
  dom::detach(n);
  dom::Node* copy = dom::adopt_into(target, n, adopt_moved, &vm);
  if (!copy) [[unlikely]] return throw_dom_error(vm, dom::DomError::OutOfMemory);
  *node = copy;
  return true;
}

NATIVE(node_append_child) {
  dom::Node* parent = this_node(vm, self);
  dom::Node* child = arg_node(vm, args, argc, 0);
  if (!parent || !child || !adopt_node(vm, &child, *parent->owner)) return false;
  const dom::DomError e = dom::append_child(parent, child);
  if (e != dom::DomError::None) [[unlikely]] return throw_dom_error(vm, e);
  *result = args[0];
  return true;
}

NATIVE(node_insert_before) {
  dom::Node* parent = this_node(vm, self);
  dom::Node* child = arg_node(vm, args, argc, 0);
  if (!parent || !child) return false;
  dom::Node* ref = nullptr;
  if (!arg_at(args, argc, 1).is_nullish()) {
    ref = node_of(args[1]);
    if (!ref) [[unlikely]] return vm.throw_error(ErrorKind::TypeError, "parameter 2 is not of type 'Node'.");
  }
  if (!adopt_node(vm, &child, *parent->owner)) return false;
  const dom::DomError e = dom::insert_before(parent, child, ref);
  if (e != dom::DomError::None) [[unlikely]] return throw_dom_error(vm, e);
  *result = args[0];
  return true;
}

NATIVE(node_remove_child) {
  dom::Node* parent = this_node(vm, self);
  dom::Node* child = arg_node(vm, args, argc, 0);
  if (!parent || !child) return false;
  const dom::DomError e = dom::remove_child(parent, child);
  if (e != dom::DomError::None) [[unlikely]] return throw_dom_error(vm, e);
  *result = args[0];
  return true;
}

NATIVE(node_replace_child) {
  dom::Node* parent = this_node(vm, self);
  dom::Node* child = arg_node(vm, args, argc, 0);
  dom::Node* old_child = arg_node(vm, args, argc, 1);
  if (!parent || !child || !old_child || !adopt_node(vm, &child, *parent->owner)) return false;
  const dom::DomError e = dom::replace_child(parent, child, old_child);
  if (e != dom::DomError::None) [[unlikely]] return throw_dom_error(vm, e);
  *result = args[1];
  return true;
}

NATIVE(node_clone) {
  dom::Node* n = this_node(vm, self);
  if (!n) return false;
  if (n->type == dom::NodeType::Document) [[unlikely]] return throw_dom(vm, "NotSupportedError", "A document cannot be cloned.");
  dom::Node* copy = dom::clone_node(n, Vm::to_boolean(arg_at(args, argc, 0)));
  if (!copy) [[unlikely]] return throw_dom_error(vm, dom::DomError::OutOfMemory);
  *result = node_value(impl(vm), copy);
  return true;
}

NATIVE(node_contains) {
  dom::Node* n = this_node(vm, self);
  if (!n) return false;
  dom::Node* other = node_of(arg_at(args, argc, 0));
  *result = bool_value(other && dom::contains(n, other));
  return true;
}

NATIVE(node_has_child_nodes) {
  dom::Node* n = this_node(vm, self);
  if (!n) return false;
  *result = bool_value(n->first_child != nullptr);
  return true;
}

NATIVE(node_get_root) {
  dom::Node* n = this_node(vm, self);
  if (!n) return false;
  Value composed;   // getRootNode({ composed: true }): through the shadow roots to the top of the document's tree
  const Value options = arg_at(args, argc, 0);
  const bool through = options.is_object() && vm.get_named(options, "composed", &composed) && Vm::to_boolean(composed);
  while (n->parent || (through && n->shadow_host)) n = n->parent ? n->parent : n->shadow_host;
  *result = node_value(impl(vm), n);
  return true;
}

NATIVE(node_compare_position) {
  dom::Node* a = this_node(vm, self);
  dom::Node* b = arg_node(vm, args, argc, 0);
  if (!a || !b) return false;
  double mask = 0;
  const dom::Node* ra = a;
  const dom::Node* rb = b;
  while (ra->parent) ra = ra->parent;
  while (rb->parent) rb = rb->parent;
  if (a == b) mask = 0;
  else if (ra != rb) mask = 1 | 32 | (ra < rb ? 2 : 4);   // (disconnected: an order that is the same every time)
  else if (dom::contains(a, b)) mask = 16 | 4;
  else if (dom::contains(b, a)) mask = 8 | 2;
  else mask = dom::compare_order(a, b) < 0 ? 4 : 2;
  *result = num_value(mask);
  return true;
}

NATIVE(node_normalize) {
  dom::Node* n = this_node(vm, self);
  if (!n) return false;
  DomBindings::Impl& c = impl(vm);
  auto plain_text = [](const dom::Node* d) { return d && d->is_text() && d->dom_type == 0; };   // (an "exclusive Text node": not a CDATA section)
  for (dom::Node* d = dom::next_in_tree(n, n); d;) {
    if (!plain_text(d)) {
      d = dom::next_in_tree(d, n);
      continue;
    }
    dom::Node* after = d;   // (where to go on: the node after `d` and what is merged into it)
    if (d->data.empty()) {
      while (after && !after->next && after != n) after = after->parent;
      after = after && after != n ? after->next : nullptr;
      dom::detach(d);
      d = after;
      continue;
    }
    if (plain_text(d->next)) {
      String merged(vm.allocator());
      merged.append(d->data.view());
      uint64_t length = utf16_length(d->data.view());
      for (dom::Node* s = d->next; plain_text(s); s = s->next) {
        if (c.live.active()) c.live.text_merging(s, d, static_cast<uint32_t>(length));
        length += utf16_length(s->data.view());
        merged.append(s->data.view());
      }
      if (dom::set_text_content(d, merged.view()) != dom::DomError::None) [[unlikely]] return throw_dom_error(vm, dom::DomError::OutOfMemory);
      while (plain_text(d->next)) dom::detach(d->next);
    }
    d = dom::next_in_tree(d, n);
  }
  return true;
}

NATIVE(node_is_same) {
  dom::Node* n = this_node(vm, self);
  *result = bool_value(n && n == node_of(arg_at(args, argc, 0)));
  return n != nullptr;
}

NATIVE(node_to_string) {
  dom::Node* n = node_of(self);
  String text(vm.allocator());
  text.append("[object ");
  Value tag;   // (the interface the node is an object of names itself: "[object HTMLBodyElement]")
  if (self.is_object() && vm.get_named(self, "@@toStringTag", &tag) && tag.is_string() && tag.as_string()->length > 0) text.append(tag.as_string()->view());
  else if (!n) text.append("Object");
  else if (n->is_element()) text.append("HTMLElement");
  else if (n->is_text()) text.append("Text");
  else if (n->type == dom::NodeType::Comment) text.append("Comment");
  else if (n->type == dom::NodeType::Document) text.append("HTMLDocument");
  else text.append("DocumentFragment");
  text.push_back(']');
  *result = str_value(vm, text.view());
  return true;
}

// ChildNode / ParentNode
NATIVE(node_append) {
  dom::Node* n = this_node(vm, self);
  if (!n) return false;
  dom::Node* f = nodes_to_fragment(vm, args, argc);
  if (!f) return false;
  const dom::DomError e = dom::append_child(n, f);
  return e == dom::DomError::None ? true : throw_dom_error(vm, e);
}

NATIVE(node_prepend) {
  dom::Node* n = this_node(vm, self);
  if (!n) return false;
  dom::Node* f = nodes_to_fragment(vm, args, argc);
  if (!f) return false;
  const dom::DomError e = dom::insert_before(n, f, n->first_child);
  return e == dom::DomError::None ? true : throw_dom_error(vm, e);
}

NATIVE(node_replace_children) {
  dom::Node* n = this_node(vm, self);
  if (!n) return false;
  // (one node goes in as it is - if it is a child already, its leaving is part of the one record - several are gathered in a fragment first)
  dom::Node* f = argc == 1 && node_of(args[0]) && node_of(args[0])->type != dom::NodeType::Document && node_of(args[0])->owner == n->owner ? node_of(args[0]) : nodes_to_fragment(vm, args, argc);
  if (!f) return false;
  const dom::DomError e = dom::replace_children(n, f);
  return e == dom::DomError::None ? true : throw_dom_error(vm, e);
}

NATIVE(node_before) {
  dom::Node* n = this_node(vm, self);
  if (!n) return false;
  if (!n->parent) return true;
  dom::Node* f = nodes_to_fragment(vm, args, argc);
  if (!f) return false;
  const dom::DomError e = dom::insert_before(n->parent, f, n);
  return e == dom::DomError::None ? true : throw_dom_error(vm, e);
}

NATIVE(node_after) {
  dom::Node* n = this_node(vm, self);
  if (!n) return false;
  if (!n->parent) return true;
  dom::Node* f = nodes_to_fragment(vm, args, argc);
  if (!f) return false;
  const dom::DomError e = dom::insert_before(n->parent, f, n->next);
  return e == dom::DomError::None ? true : throw_dom_error(vm, e);
}

NATIVE(node_replace_with) {
  dom::Node* n = this_node(vm, self);
  if (!n) return false;
  if (!n->parent) return true;
  dom::Node* f = nodes_to_fragment(vm, args, argc);
  if (!f) return false;
  const dom::DomError e = dom::replace_child(n->parent, f, n);
  return e == dom::DomError::None ? true : throw_dom_error(vm, e);
}

NATIVE(node_remove) {
  dom::Node* n = this_node(vm, self);
  if (!n) return false;
  if (n->is_tag("select") && argc >= 1) {   // select.remove(index): the option at that index (nothing when there is none)
    double index = 0;
    if (!vm.to_number(args[0], &index)) return false;
    if (index != index || index < 0) return true;
    double at = 0;
    for (dom::Node* d = n->first_child; d; d = dom::next_in_tree(d, n)) {
      if (!d->is_tag("option")) continue;
      if (at++ == static_cast<double>(static_cast<uint64_t>(index))) { dom::detach(d); break; }
    }
    return true;
  }
  dom::detach(n);
  return true;
}

NATIVE(text_split) {
  dom::Node* n = this_node(vm, self);
  if (!n || !n->is_text()) [[unlikely]] return vm.throw_error(ErrorKind::TypeError, "Illegal invocation");
  double at = 0;
  if (!vm.to_number(arg_at(args, argc, 0), &at)) return false;
  if (at != at || at < 0 || at > static_cast<double>(utf16_length(n->data.view()))) [[unlikely]] return throw_dom(vm, "IndexSizeError", "The offset is larger than the node's length.");
  DomBindings::Impl& c = impl(vm);
  const uint64_t offset = static_cast<uint64_t>(at), length = utf16_length(n->data.view());
  const uint64_t i = utf16_to_byte(n->data.view(), offset);
  dom::Node* tail = n->owner->create_text(n->data.view().substr(i));
  if (!tail) [[unlikely]] return throw_dom_error(vm, dom::DomError::OutOfMemory);
  tail->dom_type = n->dom_type;   // (a CDATA section splits into CDATA sections)
  if (n->dom_type) tail->name.assign(n->name.view());
  if (n->parent) {   // ("split a Text node": the new node goes in, the ranges after the cut move into it, then the text is cut)
    dom::insert_before(n->parent, tail, n->next);
    if (c.live.active()) c.live.text_split(n, static_cast<uint32_t>(offset), tail);
  }
  *result = node_value(c, tail);
  return replace_data(c, n, offset, length - offset, StringView());
}

// --- Methods: elements -----------------------------------------------------------------------------------------------------

dom::Node* this_element(Vm& vm, const Value& self) {
  dom::Node* n = this_node(vm, self);
  if (n && !n->is_element()) {
    vm.throw_error(ErrorKind::TypeError, "Illegal invocation");
    return nullptr;
  }
  return n;
}

NATIVE(el_get_attribute) {
  dom::Node* n = this_element(vm, self);
  String name(vm.allocator());
  if (!n || !arg_text(vm, arg_at(args, argc, 0), &name)) return false;
  StringView v;
  *result = dom::get_attribute(n, name.view(), &v) ? str_value(vm, v) : Value::make_null();
  return true;
}

NATIVE(el_set_attribute) {
  dom::Node* n = this_element(vm, self);
  String name(vm.allocator()), value(vm.allocator());
  if (!n) return false;
  if (argc < 2) [[unlikely]] return vm.throw_error(ErrorKind::TypeError, "Failed to execute 'setAttribute' on 'Element': 2 arguments required.");
  if (!arg_string(vm, args[0], &name) || !arg_string(vm, args[1], &value)) return false;   // (null is "null", undefined "undefined": WebIDL's DOMString)
  for (uint64_t i = 0; i < name.size(); ++i) {
    const char ch = name[i];
    if (is_space(ch) || ch == '/' || ch == '=' || ch == '>' || ch == '"' || ch == '\'' || ch == '<') [[unlikely]] return throw_dom(vm, "InvalidCharacterError", "The attribute name is not valid.");
  }
  if (name.empty()) [[unlikely]] return throw_dom(vm, "InvalidCharacterError", "The attribute name is not valid.");
  const DetailsWatch watch(impl(vm), n);
  const dom::DomError e = dom::set_attribute(n, name.view(), value.view());
  watch.changed();
  return e == dom::DomError::None ? true : throw_dom_error(vm, e);
}

NATIVE(el_remove_attribute) {
  dom::Node* n = this_element(vm, self);
  String name(vm.allocator());
  if (!n || !arg_text(vm, arg_at(args, argc, 0), &name)) return false;
  const DetailsWatch watch(impl(vm), n);
  dom::remove_attribute(n, name.view());
  watch.changed();
  return true;
}

NATIVE(el_has_attribute) {
  dom::Node* n = this_element(vm, self);
  String name(vm.allocator());
  if (!n || !arg_text(vm, arg_at(args, argc, 0), &name)) return false;
  *result = bool_value(dom::has_attribute(n, name.view()));
  return true;
}

NATIVE(el_has_attributes) {
  dom::Node* n = this_element(vm, self);
  if (!n) return false;
  *result = bool_value(n->attrs.count() > 0);
  return true;
}

NATIVE(el_toggle_attribute) {
  dom::Node* n = this_element(vm, self);
  String name(vm.allocator());
  if (!n || !arg_text(vm, arg_at(args, argc, 0), &name)) return false;
  const bool present = dom::has_attribute(n, name.view());
  const bool want = argc > 1 && !args[1].is_undefined() ? Vm::to_boolean(args[1]) : !present;
  const DetailsWatch watch(impl(vm), n);
  if (want && !present) dom::set_attribute(n, name.view(), "");
  else if (!want && present) dom::remove_attribute(n, name.view());
  watch.changed();
  *result = bool_value(want);
  return true;
}

NATIVE(el_get_attribute_names) {
  dom::Node* n = this_element(vm, self);
  if (!n) return false;
  JsObject* list = vm.new_array();
  for (uint64_t i = 0; i < n->attrs.count(); ++i) vm.array_push(list, str_value(vm, n->attrs[i].name.view()));
  *result = Value::make_object(list);
  return true;
}

bool query_impl(Vm& vm, const Value& self, const Value* args, uint32_t argc, Value* result, bool all) {
  dom::Node* n = this_node(vm, self);
  String selector(vm.allocator());
  if (!n) return false;
  if (argc == 0) [[unlikely]] return vm.throw_error(ErrorKind::TypeError, "Failed to execute 'querySelector': 1 argument required, but only 0 present.");
  if (!arg_string(vm, args[0], &selector)) return false;   // (null and undefined are the selectors "null" and "undefined")
  List<dom::Node*> found(vm.allocator());
  if (!select(vm, n, selector.view(), all, &found)) return false;
  if (all) *result = Value::make_object(make_collection(impl(vm), found, false));
  else *result = found.count() ? node_value(impl(vm), found[0]) : Value::make_null();
  return true;
}
NATIVE(node_query_selector) { return query_impl(vm, self, args, argc, result, false); }
NATIVE(node_query_selector_all) { return query_impl(vm, self, args, argc, result, true); }

NATIVE(el_matches) {
  dom::Node* n = this_element(vm, self);
  String selector(vm.allocator());
  if (!n || !arg_text(vm, arg_at(args, argc, 0), &selector)) return false;
  dom::SelectorSet set(vm.allocator());
  uint32_t added = 0;
  if (!set.parse(selector.view(), 0, &added, false)) [[unlikely]] return throw_dom(vm, "SyntaxError", "The selector is not valid.");
  *result = bool_value(set.matches_any(n, n));
  return true;
}

NATIVE(el_closest) {
  dom::Node* n = this_element(vm, self);
  String selector(vm.allocator());
  if (!n || !arg_text(vm, arg_at(args, argc, 0), &selector)) return false;
  dom::SelectorSet set(vm.allocator());
  uint32_t added = 0;
  if (!set.parse(selector.view(), 0, &added, false)) [[unlikely]] return throw_dom(vm, "SyntaxError", "The selector is not valid.");
  for (dom::Node* p = n; p && p->is_element(); p = p->parent) {
    if (set.matches_any(p, n)) {
      *result = node_value(impl(vm), p);
      return true;
    }
  }
  *result = Value::make_null();
  return true;
}

NATIVE(node_get_by_tag) {
  dom::Node* n = this_node(vm, self);
  String tag(vm.allocator());
  if (!n || !arg_text(vm, arg_at(args, argc, 0), &tag)) return false;
  String lowered(vm.allocator());
  for (uint64_t i = 0; i < tag.size(); ++i) lowered.push_back(lower_char(tag[i]));
  *result = make_live(impl(vm), n, LiveKind::Tag, lowered.view(), true);
  return true;
}

NATIVE(node_get_by_class) {
  dom::Node* n = this_node(vm, self);
  String names(vm.allocator());
  if (!n || !arg_text(vm, arg_at(args, argc, 0), &names)) return false;
  *result = make_live(impl(vm), n, LiveKind::Class, names.view(), true);
  return true;
}

NATIVE(node_get_by_name) {
  dom::Node* n = this_node(vm, self);
  String name(vm.allocator());
  if (!n || !arg_text(vm, arg_at(args, argc, 0), &name)) return false;
  *result = make_live(impl(vm), n, LiveKind::Name, name.view(), false);
  return true;
}

NATIVE(el_insert_adjacent_html) {
  dom::Node* n = this_element(vm, self);
  String where(vm.allocator()), html(vm.allocator());
  if (!n || !arg_text(vm, arg_at(args, argc, 0), &where) || !arg_text(vm, arg_at(args, argc, 1), &html)) return false;
  const StringView w = where.view();
  dom::Node* parent = w.equals_ignore_case("beforebegin") || w.equals_ignore_case("afterend") ? n->parent : n;
  if (!parent) [[unlikely]] return throw_dom(vm, "NoModificationAllowedError", "The element has no parent.");
  dom::Node* f = dom::parse_fragment(*n->owner, html.view(), parent);
  if (!f) [[unlikely]] return throw_dom_error(vm, dom::DomError::OutOfMemory);
  dom::DomError e;
  if (w.equals_ignore_case("beforebegin")) e = dom::insert_before(parent, f, n);
  else if (w.equals_ignore_case("afterbegin")) e = dom::insert_before(n, f, n->first_child);
  else if (w.equals_ignore_case("beforeend")) e = dom::append_child(n, f);
  else if (w.equals_ignore_case("afterend")) e = dom::insert_before(parent, f, n->next);
  else return throw_dom(vm, "SyntaxError", "The value provided is not one of 'beforebegin', 'afterbegin', 'beforeend', or 'afterend'.");
  return e == dom::DomError::None ? true : throw_dom_error(vm, e);
}

NATIVE(el_insert_adjacent_element) {
  dom::Node* n = this_element(vm, self);
  String where(vm.allocator());
  dom::Node* e = arg_node(vm, args, argc, 1);
  if (!n || !e || !arg_text(vm, arg_at(args, argc, 0), &where)) return false;
  const StringView w = where.view();
  dom::DomError err;
  if (w.equals_ignore_case("beforebegin") && n->parent) err = dom::insert_before(n->parent, e, n);
  else if (w.equals_ignore_case("afterbegin")) err = dom::insert_before(n, e, n->first_child);
  else if (w.equals_ignore_case("beforeend")) err = dom::append_child(n, e);
  else if (w.equals_ignore_case("afterend") && n->parent) err = dom::insert_before(n->parent, e, n->next);
  else return throw_dom(vm, "SyntaxError", "The position is not valid.");
  if (err != dom::DomError::None) [[unlikely]] return throw_dom_error(vm, err);
  *result = args[1];
  return true;
}

NATIVE(el_insert_adjacent_text) {
  dom::Node* n = this_element(vm, self);
  String where(vm.allocator()), text(vm.allocator());
  if (!n || !arg_text(vm, arg_at(args, argc, 0), &where) || !arg_text(vm, arg_at(args, argc, 1), &text)) return false;
  dom::Node* t = n->owner->create_text(text.view());
  if (!t) [[unlikely]] return throw_dom_error(vm, dom::DomError::OutOfMemory);
  const StringView w = where.view();
  dom::DomError err;
  if (w.equals_ignore_case("beforebegin") && n->parent) err = dom::insert_before(n->parent, t, n);
  else if (w.equals_ignore_case("afterbegin")) err = dom::insert_before(n, t, n->first_child);
  else if (w.equals_ignore_case("beforeend")) err = dom::append_child(n, t);
  else if (w.equals_ignore_case("afterend") && n->parent) err = dom::insert_before(n->parent, t, n->next);
  else return throw_dom(vm, "SyntaxError", "The position is not valid.");
  return err == dom::DomError::None ? true : throw_dom_error(vm, err);
}

NATIVE(el_rect) {
  // (viewport coordinates: the box on the page minus where the page is scrolled to; an element with no box has an all-zero rectangle)
  IDomHost::NodeBox box;
  dom::Node* n = node_of(self);
  if (!n || !impl(vm).host.node_bounds(n, &box)) box = IDomHost::NodeBox();
  else box.x -= impl(vm).scroll_x, box.y -= impl(vm).scroll_y;
  JsObject* r = vm.new_plain();
  const double v[8] = {box.x, box.y, box.width, box.height, box.y, box.x, box.x + box.width, box.y + box.height};
  const char* names[8] = {"x", "y", "width", "height", "top", "left", "right", "bottom"};
  for (int i = 0; i < 8; ++i) vm.define_named(r, names[i], num_value(v[i]));
  *result = Value::make_object(r);
  return true;
}

// Rectangles of the page as an array of {x, y, width, height} in the window.
bool rect_list(Vm& vm, ArrayView<const IDomHost::NodeBox> boxes, Value* result) {
  JsObject* list = vm.new_array();
  *result = Value::make_object(list);
  for (const IDomHost::NodeBox& b : boxes) {
    JsObject* r = vm.new_plain();
    vm.array_push(list, Value::make_object(r));
    vm.define_named(r, "x", num_value(b.x - impl(vm).scroll_x));
    vm.define_named(r, "y", num_value(b.y - impl(vm).scroll_y));
    vm.define_named(r, "width", num_value(b.width));
    vm.define_named(r, "height", num_value(b.height));
  }
  return true;
}

// element.getClientRects(), as an array of {x, y, width, height} (the prelude makes a list of DOMRects of it)
NATIVE(el_client_rects) {
  (void)args; (void)argc;
  List<IDomHost::NodeBox> boxes(vm.allocator());
  dom::Node* n = node_of(self);
  if (n) (void)impl(vm).host.node_boxes(n, &boxes);
  return rect_list(vm, boxes.view(), result);
}

// __range_rects(start, start offset, end, end offset): where what is between two places of the document is (Range.getClientRects): the elements that are in it as
// a whole, but not those in such an element, and the pieces of all its text.
NATIVE(range_rects) {
  (void)self;
  dom::Node* from = node_of(arg_at(args, argc, 0));
  dom::Node* to = node_of(arg_at(args, argc, 2));
  double at = 0, until = 0;
  if (!from || !to || !vm.to_number(arg_at(args, argc, 1), &at) || !vm.to_number(arg_at(args, argc, 3), &until)) return false;
  IDomHost& host = impl(vm).host;
  dom::Node* top = from;
  while (top->parent) top = top->parent;
  const auto after = [&](dom::Node* n) {   // (what follows everything in it)
    while (n && !n->next) n = n->parent;
    return n ? n->next : nullptr;
  };
  const auto child_at = [&](dom::Node* n, double index) -> dom::Node* {
    dom::Node* c = n->first_child;
    for (; c && index >= 1; --index) c = c->next;
    return c ? c : after(n);
  };
  const bool text_start = from->is_text(), text_end = to->is_text();
  const dom::Node* end = text_end ? after(to) : child_at(to, until);
  const auto whole = [&](const dom::Node* n) { return n && n->is_element() && !dom::contains(n, from) && !dom::contains(n, to); };
  List<IDomHost::NodeBox> boxes(vm.allocator()), some(vm.allocator());
  bool ok = true;
  const dom::Node* outer = nullptr;   // the last element that is in it as a whole: what is in that one is not told of
  for (dom::Node* n = text_start ? from : child_at(from, at); n && n != end && ok; n = dom::next_in_tree(n, top)) {
    some.clear();
    if (n->is_text()) {
      const StringView text = n->data.view();
      const uint64_t first = n == from ? utf16_to_byte(text, static_cast<uint64_t>(at < 0 ? 0 : at)) : 0;
      const uint64_t last = n == to ? utf16_to_byte(text, static_cast<uint64_t>(until < 0 ? 0 : until)) : text.size();
      if (first < last || from == to) ok = host.text_boxes(n, static_cast<uint32_t>(first), static_cast<uint32_t>(last), &some);
    } else if (whole(n) && !(outer && dom::contains(outer, n))) {
      outer = n;
      (void)host.node_boxes(n, &some);
    }
    for (const IDomHost::NodeBox& b : some.view()) ok = boxes.push_back(b) && ok;
  }
  if (!ok) [[unlikely]] return vm.throw_error(ErrorKind::Error, "out of memory");
  return rect_list(vm, boxes.view(), result);
}

// __caret_at(x, y): the text node and the place in it (UTF-16) that are nearest to a point of the window, or null; over a form control it, the place in what is typed
// in it (-1: it is not typed in) and the caret there (x, y, height)
NATIVE(caret_at) {
  (void)self;
  double x = 0, y = 0;
  if (!vm.to_number(arg_at(args, argc, 0), &x) || !vm.to_number(arg_at(args, argc, 1), &y)) return false;
  dom::Node* text = nullptr;
  uint32_t at = 0;
  *result = Value::make_null();
  IDomHost::ControlPlace place;
  const bool control = impl(vm).host.control_at_point(x, y, &place);
  if (!control && !impl(vm).host.text_at_point(x, y, &text, &at)) return true;
  JsObject* pair = vm.new_array();
  *result = Value::make_object(pair);
  if (control) {
    vm.array_push(pair, node_value(impl(vm), place.control));
    const double numbers[] = {place.typed_in ? static_cast<double>(place.at) : -1.0, place.x, place.y, place.height};
    for (const double v : numbers) vm.array_push(pair, num_value(v));
    return true;
  }
  vm.array_push(pair, node_value(impl(vm), text));
  vm.array_push(pair, num_value(static_cast<double>(byte_to_utf16(text->data.view(), at))));
  return true;
}

// element.scrollTo(x, y) / scrollTo({left, top}), and scrollBy: what is not given stays.
bool scroll_element_by_args(Vm& vm, const Value& self, const Value* args, uint32_t argc, bool by) {
  DomBindings::Impl& c = impl(vm);
  dom::Node* n = node_of(self);
  if (!n || !n->is_element()) return true;
  double x = 0, y = 0;
  bool has_x = false, has_y = false;
  const Value a0 = arg_at(args, argc, 0);
  if (argc >= 2) {
    if (!vm.to_number(a0, &x) || !vm.to_number(args[1], &y)) return false;
    has_x = has_y = true;
  } else if (a0.is_object()) {
    Value v;
    if (!vm.get_named(a0, "left", &v)) return false;
    if (!v.is_undefined()) {
      if (!vm.to_number(v, &x)) return false;
      has_x = true;
    }
    if (!vm.get_named(a0, "top", &v)) return false;
    if (!v.is_undefined()) {
      if (!vm.to_number(v, &y)) return false;
      has_y = true;
    }
  }
  if (by) {
    IDomHost::ScrollBox at;
    const bool viewport = n == (c.doc.quirks_mode ? c.doc.body() : c.doc.document_element());
    if (!viewport && !c.host.scroll_box(n, &at)) return true;
    x += viewport ? c.scroll_x : at.x;
    y += viewport ? c.scroll_y : at.y;
  }
  scroll_element(c, n, has_x ? &x : nullptr, has_y ? &y : nullptr);
  return true;
}
NATIVE(el_scroll_to) { return scroll_element_by_args(vm, self, args, argc, false); }
NATIVE(el_scroll_by) { return scroll_element_by_args(vm, self, args, argc, true); }

NATIVE(el_scroll_into_view) {
  (void)args; (void)argc;
  dom::Node* n = node_of(self);
  if (n && n->is_element()) impl(vm).host.scroll_node_into_view(n);
  *result = Value();
  return true;
}

// document.elementFromPoint(x, y) / elementsFromPoint(x, y): what the last picture shows under a viewport position, front to back (null / [] outside the viewport)
bool elements_at(Vm& vm, const Value* args, uint32_t argc, List<dom::Node*>* found) {
  double x = 0, y = 0;
  if (!vm.to_number(arg_at(args, argc, 0), &x) || !vm.to_number(arg_at(args, argc, 1), &y)) return false;
  if (!impl(vm).host.elements_at_point(x, y, found)) found->clear();
  return true;
}

NATIVE(doc_element_from_point) {
  (void)self;
  List<dom::Node*> found(vm.allocator());
  if (!elements_at(vm, args, argc, &found)) return false;
  *result = found.count() > 0 ? node_value(impl(vm), found[0]) : Value::make_null();
  return true;
}

NATIVE(doc_elements_from_point) {
  (void)self;
  List<dom::Node*> found(vm.allocator());
  if (!elements_at(vm, args, argc, &found)) return false;
  JsObject* out = vm.new_array();
  for (dom::Node* n : found.view()) vm.array_push(out, node_value(impl(vm), n));
  *result = Value::make_object(out);
  return true;
}

NATIVE(el_true) {
  *result = bool_value(true);
  return true;
}

NATIVE(do_nothing) { return true; }


NATIVE(collection_item) {
  double d;
  if (!self.is_object() || self.as_object()->okind != ObjKind::Array || !vm.to_number(arg_at(args, argc, 0), &d)) {
    *result = Value::make_null();
    return true;
  }
  JsObject* a = self.as_object();
  *result = d >= 0 && d < a->length && d == static_cast<double>(static_cast<uint32_t>(d)) ? a->items[static_cast<uint32_t>(d)] : Value::make_null();
  return true;
}

NATIVE(collection_named) {
  String name(vm.allocator());
  *result = Value::make_null();
  if (!self.is_object() || self.as_object()->okind != ObjKind::Array || !arg_text(vm, arg_at(args, argc, 0), &name)) return true;
  JsObject* a = self.as_object();
  for (uint32_t i = 0; i < a->length; ++i) {
    dom::Node* n = node_of(a->items[i]);
    StringView v;
    if (n && n->is_element() && ((dom::get_attribute(n, "id", &v) && v.equals(name.view())) || (dom::get_attribute(n, "name", &v) && v.equals(name.view())))) {
      *result = a->items[i];
      return true;
    }
  }
  return true;
}

// --- Methods: documents ----------------------------------------------------------------------------------------------------

// The Name production of XML: what a name of an element or an attribute is made of (the start characters, then also digits, '-', '.', and the combining marks).
bool name_start_char(uint32_t c) {
  return c == ':' || (c >= 'A' && c <= 'Z') || c == '_' || (c >= 'a' && c <= 'z') || (c >= 0xC0 && c <= 0xD6) || (c >= 0xD8 && c <= 0xF6) || (c >= 0xF8 && c <= 0x2FF) ||
         (c >= 0x370 && c <= 0x37D) || (c >= 0x37F && c <= 0x1FFF) || (c >= 0x200C && c <= 0x200D) || (c >= 0x2070 && c <= 0x218F) || (c >= 0x2C00 && c <= 0x2FEF) ||
         (c >= 0x3001 && c <= 0xD7FF) || (c >= 0xF900 && c <= 0xFDCF) || (c >= 0xFDF0 && c <= 0xFFFD) || (c >= 0x10000 && c <= 0xEFFFF);
}
bool name_char(uint32_t c) { return name_start_char(c) || c == '-' || c == '.' || (c >= '0' && c <= '9') || c == 0xB7 || (c >= 0x300 && c <= 0x36F) || (c >= 0x203F && c <= 0x2040); }
bool valid_tag_name(StringView t) {
  if (t.empty()) return false;
  for (uint64_t i = 0; i < t.size();) {
    const bool first = i == 0;
    const uint32_t cp = dom::next_code_point(t, &i);
    if (first ? !name_start_char(cp) : !name_char(cp)) return false;
  }
  return true;
}

NATIVE(doc_create_element) {
  dom::Node* d = this_node(vm, self);
  String tag(vm.allocator());
  JsString* tag_text = nullptr;
  if (!d || !vm.to_string(arg_at(args, argc, 0), &tag_text)) return false;   // (null is "null" and undefined is "undefined": both are names)
  tag.assign(tag_text->view());
  if (!valid_tag_name(tag.view())) [[unlikely]] return throw_dom(vm, "InvalidCharacterError", "The tag name provided is not a valid name.");
  dom::Node* e = d->owner->create_element(tag.view());
  if (!e) [[unlikely]] return throw_dom_error(vm, dom::DomError::OutOfMemory);
  *result = node_value(impl(vm), e);
  return true;
}

NATIVE(doc_create_element_ns) {
  dom::Node* d = this_node(vm, self);
  String ns(vm.allocator()), qname(vm.allocator());
  if (!d || !arg_text(vm, arg_at(args, argc, 0), &ns) || !arg_text(vm, arg_at(args, argc, 1), &qname)) return false;
  const uint64_t colon = qname.view().find(':');
  const StringView local = colon == StringView::npos ? qname.view() : qname.view().substr(colon + 1);
  if (!valid_tag_name(local) || (colon != StringView::npos && !valid_tag_name(qname.view().substr(0, colon)))) [[unlikely]] return throw_dom(vm, "InvalidCharacterError", "The tag name provided is not a valid name.");
  const Value ns_arg = arg_at(args, argc, 0);
  const bool has_ns = !ns_arg.is_nullish() && !ns.empty();
  if (colon != StringView::npos && !has_ns) [[unlikely]] return throw_dom(vm, "NamespaceError", "The qualified name has a prefix but the namespace is null.");
  const StringView prefix = colon == StringView::npos ? StringView() : qname.view().substr(0, colon);
  if (prefix.equals("xml") && !ns.view().equals("http://www.w3.org/XML/1998/namespace")) [[unlikely]] return throw_dom(vm, "NamespaceError", "The prefix 'xml' is reserved for the XML namespace.");
  dom::Node* e = d->owner->create_element(local);
  if (!e) [[unlikely]] return throw_dom_error(vm, dom::DomError::OutOfMemory);
  const bool html = has_ns && ns.view().equals("http://www.w3.org/1999/xhtml");
  const bool xml_doc = !d->owner->content_type.empty();
  if (!html || xml_doc || colon != StringView::npos) {   // (an element of HTML in a page of HTML is the same as one made by createElement)
    e->ns_set = true;
    e->ns.assign(has_ns ? ns.view() : StringView());
  }
  if (colon != StringView::npos || xml_doc || !html) e->qname.assign(qname.view());
  *result = node_value(impl(vm), e);
  return true;
}

NATIVE(doc_create_text) {
  dom::Node* d = this_node(vm, self);
  String text(vm.allocator());
  if (!d || !arg_text(vm, arg_at(args, argc, 0), &text)) return false;
  dom::Node* t = d->owner->create_text(text.view());
  if (!t) [[unlikely]] return throw_dom_error(vm, dom::DomError::OutOfMemory);
  *result = node_value(impl(vm), t);
  return true;
}

NATIVE(doc_create_comment) {
  dom::Node* d = this_node(vm, self);
  String text(vm.allocator());
  if (!d || !arg_text(vm, arg_at(args, argc, 0), &text)) return false;
  dom::Node* t = d->owner->create_comment(text.view());
  if (!t) [[unlikely]] return throw_dom_error(vm, dom::DomError::OutOfMemory);
  *result = node_value(impl(vm), t);
  return true;
}

NATIVE(doc_create_fragment) {
  dom::Node* d = this_node(vm, self);
  if (!d) return false;
  dom::Node* f = d->owner->create_fragment();
  if (!f) [[unlikely]] return throw_dom_error(vm, dom::DomError::OutOfMemory);
  *result = node_value(impl(vm), f);
  return true;
}

NATIVE(doc_get_by_id) {
  dom::Node* d = this_node(vm, self);
  String id(vm.allocator());
  if (!d || !arg_text(vm, arg_at(args, argc, 0), &id)) return false;
  dom::Node* found = nullptr;
  if (d->type == dom::NodeType::Fragment) {   // (a fragment or a shadow root looks in itself)
    for (dom::Node* n = d->first_child; n && !found; n = dom::next_in_tree(n, d)) {
      StringView value;
      if (n->is_element() && dom::get_attribute(n, "id", &value) && value.equals(id.view())) found = n;
    }
  } else {
    found = d->owner->element_by_id(id.view());
  }
  *result = node_value(impl(vm), found);
  return true;
}

NATIVE(doc_import_node) {
  dom::Node* n = arg_node(vm, args, argc, 0);
  if (!n) return false;
  if (n->type == dom::NodeType::Document) [[unlikely]] return throw_dom(vm, "NotSupportedError", "A document cannot be imported.");
  dom::Node* target = this_node(vm, self);
  if (!target) return false;
  dom::Node* copy = dom::clone_into(*target->owner, n, Vm::to_boolean(arg_at(args, argc, 1)));
  if (!copy) [[unlikely]] return throw_dom_error(vm, dom::DomError::OutOfMemory);
  *result = node_value(impl(vm), copy);
  return true;
}

NATIVE(doc_adopt_node) {
  dom::Node* n = arg_node(vm, args, argc, 0);
  dom::Node* target = this_node(vm, self);
  if (!n || !target) return false;
  if (n->type == dom::NodeType::Document) [[unlikely]] return throw_dom(vm, "NotSupportedError", "A document cannot be adopted.");
  if (n->owner == target->owner) dom::detach(n);
  else if (!adopt_node(vm, &n, *target->owner)) return false;
  *result = args[0];
  return true;
}

// document.write: while the page is still being read the text goes into the page where the script is; afterwards it is added to the end of the body.
bool write_impl(Vm& vm, const Value* args, uint32_t argc, bool newline) {
  DomBindings::Impl& c = impl(vm);
  String text(vm.allocator());
  for (uint32_t i = 0; i < argc; ++i) {
    JsString* s;
    if (!vm.to_string(args[i], &s)) return false;
    text.append(s->view());
  }
  if (newline) text.push_back('\n');
  if (vm.host() && vm.host()->ignores_writes()) return true;
  Value state;
  JsString* ready = vm.intern("readyState");
  Value doc_value = node_value(c, c.doc.root());
  bool loading = true;
  if (vm.get_plain(values_of(vm, doc_value.as_object()), ready, &state) && state.is_string()) loading = state.as_string()->view().equals("loading");
  if (loading) {
    if (vm.host()) vm.host()->document_write(text.view(), false);
    return true;
  }
  dom::Node* body = c.doc.body();
  if (!body) return true;
  dom::Node* f = dom::parse_fragment(c.doc, text.view(), "body");
  if (!f) [[unlikely]] return throw_dom_error(vm, dom::DomError::OutOfMemory);
  return dom::append_child(body, f) == dom::DomError::None ? true : throw_dom_error(vm, dom::DomError::HierarchyRequest);
}
NATIVE(doc_write) { return write_impl(vm, args, argc, false); }
NATIVE(doc_writeln) { return write_impl(vm, args, argc, true); }

NATIVE(doc_has_focus) {
  *result = bool_value(true);
  return true;
}

NATIVE(illegal_constructor) { return vm.throw_error(ErrorKind::TypeError, "Illegal constructor"); }

// HTMLElement itself: `new` on it is illegal, but Reflect.construct(HTMLElement, [], Registered) (what the ES5 custom element adapters and Polymer do in place of super())
// reaches here with the element construct_element made for the registered class as `this`: that element is the result.
// While an element is being upgraded (`__upgrading`, set by the custom elements script around the constructor) the constructor of that element is the one that is
// running: HTMLElement answers with the element itself, not with a new one (the construction stack of the specification), so that what the constructor sets up
// ends up on the element that is in the document.
NATIVE(html_element_constructor) {
  dom::Node* n = self.is_object() ? node_of(self) : nullptr;
  if (!n || !n->is_element()) [[unlikely]] return vm.throw_error(ErrorKind::TypeError, "Illegal constructor");
  *result = self;
  Value upgrading;
  if (vm.get_named(Value::make_object(vm.global()), "__upgrading", &upgrading) && upgrading.is_object() && upgrading.as_object()->proto == self.as_object()->proto) {
    dom::Node* target = node_of(upgrading);
    if (target && target->is_element()) {
      vm.define_named(vm.global(), "__upgrading", Value(), 0);   // (taken: elements the constructor makes itself are new ones)
      *result = upgrading;
    }
  }
  return true;
}

// new EventTarget(): an object that has listeners and can be dispatched to (and the base of the script classes that are event targets).
NATIVE(event_target_constructor) {
  if (!self.is_object() || self.as_object() == vm.global() || node_of(self)) [[unlikely]] return vm.throw_error(ErrorKind::TypeError, "Failed to construct 'EventTarget': Please use the 'new' operator.");
  *result = self;
  return true;
}

// new Text(data), new Comment(data), new DocumentFragment(): nodes of the document of the page
NATIVE(text_constructor) {
  DomBindings::Impl& c = impl(vm);
  JsString* data = nullptr;
  if (argc > 0 && !args[0].is_undefined() && !vm.to_string(args[0], &data)) return false;
  dom::Node* t = c.doc.create_text(data ? data->view() : StringView());
  if (!t) [[unlikely]] return throw_dom_error(vm, dom::DomError::OutOfMemory);
  *result = node_value(c, t);
  return true;
}
NATIVE(comment_constructor) {
  DomBindings::Impl& c = impl(vm);
  JsString* data = nullptr;
  if (argc > 0 && !args[0].is_undefined() && !vm.to_string(args[0], &data)) return false;
  dom::Node* t = c.doc.create_comment(data ? data->view() : StringView());
  if (!t) [[unlikely]] return throw_dom_error(vm, dom::DomError::OutOfMemory);
  *result = node_value(c, t);
  return true;
}
NATIVE(fragment_constructor) {
  DomBindings::Impl& c = impl(vm);
  dom::Node* f = c.doc.create_fragment();
  if (!f) [[unlikely]] return throw_dom_error(vm, dom::DomError::OutOfMemory);
  *result = node_value(c, f);
  return true;
}

NATIVE(image_constructor) {
  DomBindings::Impl& c = impl(vm);
  dom::Node* img = c.doc.create_element("img");
  if (!img) [[unlikely]] return throw_dom_error(vm, dom::DomError::OutOfMemory);
  if (argc > 0 && args[0].is_number()) {
    String n(vm.allocator());
    n.append_uint(static_cast<uint64_t>(args[0].u.number));
    dom::set_attribute(img, "width", n.view());
  }
  if (argc > 1 && args[1].is_number()) {
    String n(vm.allocator());
    n.append_uint(static_cast<uint64_t>(args[1].u.number));
    dom::set_attribute(img, "height", n.view());
  }
  *result = node_value(c, img);
  return true;
}

NATIVE(audio_constructor) {
  DomBindings::Impl& c = impl(vm);
  dom::Node* audio = c.doc.create_element("audio");
  if (!audio) [[unlikely]] return throw_dom_error(vm, dom::DomError::OutOfMemory);
  if (argc > 0 && !args[0].is_undefined()) {
    String src(vm.allocator());
    if (!arg_text(vm, args[0], &src)) return false;
    dom::set_attribute(audio, "src", src.view());
  }
  dom::set_attribute(audio, "preload", "auto");
  *result = node_value(c, audio);
  return true;
}

NATIVE(dom_parser_parse) {
  DomBindings::Impl& c = impl(vm);
  String html(vm.allocator());
  if (!arg_text(vm, arg_at(args, argc, 0), &html)) return false;
  dom::Document* d = c.host.parse_document(html.view());
  if (!d) [[unlikely]] return throw_dom_error(vm, dom::DomError::OutOfMemory);
  *result = node_value(c, d->root());
  return true;
}

NATIVE(dom_parser_constructor) { return true; }

NATIVE(exception_constructor) {
  // DOMException(message, name)
  JsObject* e = self.is_object() ? self.as_object() : nullptr;
  if (!e) return true;
  String message(vm.allocator()), name(vm.allocator());
  arg_text(vm, arg_at(args, argc, 0), &message);
  if (argc > 1) arg_text(vm, args[1], &name);
  else name.assign("Error");
  vm.define_named(e, "message", str_value(vm, message.view()), kWritable);
  vm.define_named(e, "name", str_value(vm, name.view()), kWritable);
  vm.define_named(e, "code", num_value(dom_exception_code(name.view())), kWritable);
  *result = self;
  return true;
}

JsObject* make_class(DomBindings::Impl& c, const char* name, NativeFn ctor, JsObject* proto) {
  Vm& vm = c.vm;
  JsObject* f = vm.new_native(ctor, name, 0);
  vm.define(f, vm.prototype_name(), Value::make_object(proto), kNonConfigurable);
  vm.define(proto, vm.intern("constructor"), Value::make_object(f), kWritable);
  vm.define_named(vm.global(), name, Value::make_object(f), kWritable);
  return f;
}

}  // namespace

bool node_interface_get(Vm& vm, JsObject* o, JsString* key, Value* out) { return node_get(vm, o, key, out); }
HostClass::Set node_interface_set(Vm& vm, JsObject* o, JsString* key, const Value& value) { return node_set(vm, o, key, value); }

namespace {

// An ordinary property access: the interface answers unless a prototype of the page's comes first with the name.
bool node_get_property(Vm& vm, JsObject* o, JsString* key, Value* out) { return !defined_by_script(vm, o, key) && node_get(vm, o, key, out); }
HostClass::Set node_set_property(Vm& vm, JsObject* o, JsString* key, const Value& value) { return defined_by_script(vm, o, key) ? HostClass::Set::NotHandled : node_set(vm, o, key, value); }

}  // namespace

const HostClass kNodeHostClass = {"Node", node_get_property, node_set_property, nullptr, nullptr, true};

// --- Shadow trees

// element.attachShadow({ mode })
NATIVE(el_attach_shadow) {
  dom::Node* n = this_node(vm, self);
  if (!n || !n->is_element()) [[unlikely]] return vm.throw_error(ErrorKind::TypeError, "Illegal invocation");
  const Value init = arg_at(args, argc, 0);
  Value mode;
  if (!init.is_object() || !vm.get_named(init, "mode", &mode) || !mode.is_string() || !(mode.as_string()->view().equals("open") || mode.as_string()->view().equals("closed"))) [[unlikely]]
    return vm.throw_error(ErrorKind::TypeError, "Failed to execute 'attachShadow' on 'Element': The provided value is not a valid enum value of type ShadowRootMode.");
  if (n->shadow) [[unlikely]] return throw_dom(vm, "InvalidStateError", "Failed to execute 'attachShadow' on 'Element': Shadow root cannot be created on a host which already hosts a shadow tree.");
  dom::Node* root = n->owner->create_fragment();
  if (!root) [[unlikely]] return throw_dom_error(vm, dom::DomError::OutOfMemory);
  root->shadow_host = n;
  root->shadow_closed = mode.as_string()->view().equals("closed");
  n->shadow = root;
  n->owner->touch();
  *result = node_value(impl(vm), root);
  return true;
}

NATIVE(slot_assigned_nodes) {
  dom::Node* n = this_node(vm, self);
  if (!n) [[unlikely]] return vm.throw_error(ErrorKind::TypeError, "Illegal invocation");
  List<dom::Node*> nodes(vm.allocator());
  dom::slot_assigned_nodes(n, &nodes);
  JsObject* out = vm.new_array(static_cast<uint32_t>(nodes.count()));
  for (uint64_t i = 0; i < nodes.count(); ++i) vm.array_push(out, node_value(impl(vm), nodes[i]));
  *result = Value::make_object(out);
  return true;
}

NATIVE(slot_assigned_elements) {
  dom::Node* n = this_node(vm, self);
  if (!n) [[unlikely]] return vm.throw_error(ErrorKind::TypeError, "Illegal invocation");
  List<dom::Node*> nodes(vm.allocator());
  dom::slot_assigned_nodes(n, &nodes);
  JsObject* out = vm.new_array(static_cast<uint32_t>(nodes.count()));
  for (uint64_t i = 0; i < nodes.count(); ++i)
    if (nodes[i]->is_element()) vm.array_push(out, node_value(impl(vm), nodes[i]));
  *result = Value::make_object(out);
  return true;
}

// --- Mutation records and custom elements: the script side is in WebPrelude.cpp (the DOM script)

void mutation_hook(void* context) {
  DomBindings::Impl& c = *static_cast<DomBindings::Impl*>(context);
  Value fn;
  if (c.vm.get_named(Value::make_object(c.vm.global()), "__deliver_mutations", &fn) && Vm::is_callable(fn)) c.vm.enqueue_microtask(fn);
  c.vm.request_epilogue();   // (custom element reactions run as soon as the call that made the change is over)
}

// A <script> element was put in the tree by a script: its serial is kept for the epilogue, which hands the element to __script_inserted (the module and
// script loader in the module script, WebPrelude.cpp).
void script_inserted_hook(void* context, dom::Node* script) {
  DomBindings::Impl& c = *static_cast<DomBindings::Impl*>(context);
  if (c.pending_scripts.count() >= 256) return;
  c.pending_scripts.push_back(script->serial);
  c.vm.request_epilogue();
}

void mutation_epilogue(void* context) {
  DomBindings::Impl& c = *static_cast<DomBindings::Impl*>(context);
  Value fn;
  Value ignored;
  if (c.style_dirty) {
    c.style_dirty = false;
    if (c.vm.get_named(Value::make_object(c.vm.global()), "__style_dirty", &fn) && Vm::is_callable(fn)) c.vm.call(fn, Value(), nullptr, 0, &ignored);
  }
  while (c.pending_scripts.count() > 0) {
    const uint32_t serial = c.pending_scripts[0];
    c.pending_scripts.remove_at(0);
    dom::Node* node = c.doc.by_serial(serial);
    if (!node || node->script_started || !dom::is_connected(node)) continue;
    Value arg = node_value(c, node);
    if (c.vm.get_named(Value::make_object(c.vm.global()), "__script_inserted", &fn) && Vm::is_callable(fn)) c.vm.call(fn, Value(), &arg, 1, &ignored);
  }
  if (!c.doc.recording()) return;
  if (c.vm.get_named(Value::make_object(c.vm.global()), "__process_mutations", &fn) && Vm::is_callable(fn)) c.vm.call(fn, Value(), nullptr, 0, &ignored);
}

NATIVE(watch_node) {
  (void)self;
  (void)result;
  DomBindings::Impl& c = impl(vm);
  dom::Node* n = DomBindings::unwrap(arg_at(args, argc, 0));
  if (n) c.doc.watch(n);
  return true;
}

// __mutations_delivered(): the observers have been told of everything so far
NATIVE(mutations_delivered) {
  (void)self;
  (void)args;
  (void)argc;
  (void)result;
  impl(vm).doc.end_transient_watches();
  return true;
}

NATIVE(mutations_on) {
  (void)self;
  (void)args;
  (void)argc;
  (void)result;
  DomBindings::Impl& c = impl(vm);
  c.doc.set_recording(true, mutation_hook, &c);
  vm.set_epilogue(mutation_epilogue, &c);
  return true;
}

// __take_mutations(): the changes since the last call, as an array of { type, target, addedNodes, removedNodes, previousSibling, nextSibling, attributeName, oldValue }
NATIVE(take_mutations) {
  (void)self;
  (void)args;
  (void)argc;
  DomBindings::Impl& c = impl(vm);
  List<dom::Mutation>& log = c.doc.log();
  JsObject* out = vm.new_array(static_cast<uint32_t>(log.count()));
  *result = Value::make_object(out);
  auto node_or_null = [&](dom::Node* n) { return n ? node_value(c, n) : Value::make_null(); };
  for (uint64_t i = 0; i < log.count(); ++i) {
    const dom::Mutation& m = log[i];
    JsObject* r = vm.new_plain();
    const char* type = m.kind == dom::Mutation::Kind::ChildList ? "childList" : m.kind == dom::Mutation::Kind::Attributes ? "attributes" : "characterData";
    vm.define_named(r, "type", str_value(vm, type));
    vm.define_named(r, "target", node_or_null(m.target));
    JsObject* added = vm.new_array(1);
    JsObject* removed = vm.new_array(1);
    if (m.added) vm.array_push(added, node_or_null(m.added));
    if (m.removed) vm.array_push(removed, node_or_null(m.removed));
    vm.define_named(r, "addedNodes", Value::make_object(added));
    vm.define_named(r, "removedNodes", Value::make_object(removed));
    vm.define_named(r, "previousSibling", node_or_null(m.previous));
    vm.define_named(r, "nextSibling", node_or_null(m.next));
    vm.define_named(r, "attributeName", m.kind == dom::Mutation::Kind::Attributes ? str_value(vm, m.attribute.view()) : Value::make_null());
    vm.define_named(r, "attributeNamespace", Value::make_null());
    vm.define_named(r, "oldValue", m.had_old_value ? str_value(vm, m.old_value.view()) : Value::make_null());
    JsObject* watchers = vm.new_array(2);   // the observed nodes this happened in
    uint64_t at = 0;
    while (at < m.watchers.size()) {
      uint64_t end = at, serial = 0;
      while (end < m.watchers.size() && m.watchers[end] != ',') serial = serial * 10 + static_cast<uint64_t>(m.watchers[end++] - '0');
      if (dom::Node* w = c.doc.by_serial(static_cast<uint32_t>(serial))) vm.array_push(watchers, node_or_null(w));
      at = end + 1;
    }
    vm.define_named(r, "watchers", Value::make_object(watchers));
    if (m.group) vm.define_named(r, "group", num_value(m.group));
    vm.array_push(out, Value::make_object(r));
  }
  log.clear();
  return true;
}

// __register_tag(name, prototype): elements with that tag name get this prototype (a custom element)
NATIVE(register_tag) {
  (void)self;
  DomBindings::Impl& c = impl(vm);
  JsString* name;
  if (!vm.to_string(arg_at(args, argc, 0), &name) || !arg_at(args, argc, 1).is_object()) return false;
  vm.define(c.tag_protos, vm.intern(name->view()), args[1], 0);
  *result = Value();
  return true;
}

// __register_svg_tag(name, prototype): SVG elements with that local name get this prototype
NATIVE(register_svg_tag) {
  (void)self;
  DomBindings::Impl& c = impl(vm);
  JsString* name;
  if (!vm.to_string(arg_at(args, argc, 0), &name) || !arg_at(args, argc, 1).is_object()) return false;
  String key(vm.allocator());   // (the local name in lower case: the parser may have folded it)
  for (uint64_t i = 0; i < name->length; ++i) key.push_back(name->data()[i] >= 'A' && name->data()[i] <= 'Z' ? static_cast<char>(name->data()[i] + 32) : name->data()[i]);
  vm.define(c.svg_tag_protos, vm.intern(key.view()), args[1], 0);
  *result = Value();
  return true;
}

// __svg_motion(element, what, number): the animations of a drawing (PageObjects::motion_call). A number, the target element, or undefined where there is no answer.
NATIVE(svg_motion) {
  (void)self;
  dom::Node* n = node_of(arg_at(args, argc, 0));
  double what = 0, number = 0, answer = 0;
  if (!n || !n->is_element() || !vm.to_number(arg_at(args, argc, 1), &what) || !(what >= 0 && what <= 9)) [[unlikely]] return vm.throw_error(ErrorKind::TypeError, "__svg_motion: not an element");
  if (argc > 2 && !vm.to_number(args[2], &number)) return false;
  DomBindings::Impl& c = impl(vm);
  const auto call = static_cast<PageObjects::MotionCall>(static_cast<uint8_t>(what));
  if (!c.host.objects().motion_call(*n->owner, n, call, number, &answer)) *result = Value();
  else *result = call == PageObjects::MotionCall::Target ? node_value(c, n->owner->by_serial(static_cast<uint32_t>(answer))) : num_value(answer);
  return true;
}
// __svg_place(element, what): where an element of a drawing is: 0 its box [x, y, width, height], 1 the matrix [a, b, c, d, e, f] to its nearest viewport, 2 the one to
// the window. Undefined if it is not shown.
NATIVE(svg_place) {
  (void)self;
  dom::Node* n = node_of(arg_at(args, argc, 0));
  double what = 0;
  if (!n || !n->is_element() || !vm.to_number(arg_at(args, argc, 1), &what) || !(what >= 0 && what <= 2)) [[unlikely]] return vm.throw_error(ErrorKind::TypeError, "__svg_place: not an element");
  SvgPlace place;
  double screen[6];
  *result = Value();
  if (!impl(vm).host.svg_place(n, &place, what == 2 ? screen : nullptr)) return true;
  double values[6] = {place.x, place.y, place.box_width, place.box_height, 0, 0};
  if (what == 2) {
    screen[4] -= impl(vm).scroll_x, screen[5] -= impl(vm).scroll_y;
    for (int i = 0; i < 6; ++i) values[i] = screen[i];
  } else if (what == 1) {
    paint::Affine own, around, back;
    const double *m = place.matrix, *v = place.viewport;
    own.a = m[0], own.b = m[1], own.c = m[2], own.d = m[3], own.e = m[4], own.f = m[5];
    around.a = v[0], around.b = v[1], around.c = v[2], around.d = v[3], around.e = v[4], around.f = v[5];
    if (!around.invert(&back)) return true;
    const paint::Affine to = back * own;
    values[0] = to.a, values[1] = to.b, values[2] = to.c, values[3] = to.d, values[4] = to.e, values[5] = to.f;
  }
  JsObject* list = vm.new_array(6);
  *result = Value::make_object(list);
  for (int i = 0; i < (what == 0 ? 4 : 6); ++i) vm.array_push(list, num_value(values[i]));
  return true;
}
// __svg_animated(element, attribute): what animations make of it now, or undefined
NATIVE(svg_animated) {
  (void)self;
  dom::Node* n = node_of(arg_at(args, argc, 0));
  String name(vm.allocator()), value(vm.allocator());
  if (!n || !n->is_element() || !arg_text(vm, arg_at(args, argc, 1), &name)) [[unlikely]] return vm.throw_error(ErrorKind::TypeError, "__svg_animated: not an element");
  *result = impl(vm).host.motion_value(n, name.view(), &value) ? str_value(vm, value.view()) : Value();
  return true;
}

// __set_animated_style(element, declarations): what running animations put on an element ("" removes it); the page is styled again
NATIVE(set_animated_style) {
  (void)self;
  dom::Node* n = node_of(arg_at(args, argc, 0));
  String text(vm.allocator());
  if (!n || !n->is_element() || !arg_text(vm, arg_at(args, argc, 1), &text)) [[unlikely]] return vm.throw_error(ErrorKind::TypeError, "__set_animated_style: not an element");
  if (n->animated.view().equals(text.view())) {
    *result = Value();
    return true;
  }
  n->animated.assign(text.view());
  n->owner->touch_animated(n);
  *result = Value();
  return true;
}

// __style_version(): a number that changes when the page changes in a way that can change the style (not when animations only move their values)
NATIVE(style_version) {
  (void)self;
  (void)args;
  (void)argc;
  *result = Value::make_number(static_cast<double>(impl(vm).doc.style_version()));
  return true;
}

// __motion_in_use(): does a style sheet or a style attribute declare a transition or an animation?
NATIVE(motion_in_use) {
  (void)self;
  (void)args;
  (void)argc;
  DomBindings::Impl& c = impl(vm);
  bool used = false;
  if (const StyleSheet* sheet = c.host.computed_style_sheet()) used = sheet->uses_motion();
  for (const dom::Node* n = c.doc.root(); n && !used; n = dom::next_in_tree(n, c.doc.root())) {
    StringView style;
    if (n->is_element() && dom::get_attribute(n, "style", &style)) used = style.contains("transition") || style.contains("animation");
  }
  *result = Value::make_bool(used);
  return true;
}

// A list of CSS times as written, all zero ("0s", "0s, 0s" ...): a transition of this duration and delay does nothing.
static bool all_zero_seconds(StringView text) {
  if (text.empty()) return true;
  uint64_t at = 0;
  while (true) {
    if (at + 2 > text.size() || text[at] != '0' || text[at + 1] != 's') return false;
    at += 2;
    if (at == text.size()) return true;
    if (text[at] != ',') return false;
    ++at;
    while (at < text.size() && (text[at] == ' ' || text[at] == '\t' || text[at] == '\n')) ++at;
  }
}

// __motion_changed(clock, epoch, generation): what the built-in script for CSS transitions and animations has to look at again. The elements of the document
// (in tree order, as querySelectorAll('*') has them) whose style may have changed since the document's style clock and epoch and the style sheet's generation
// it was given, that declare an animation or a transition (or that the script keeps state for). [clock, epoch, generation, element ...]; -1s for "everything".
// (Looking at every element after every change, as the script did, read some 10 million computed properties a minute on YouTube.)
NATIVE(motion_changed) {
  (void)self;
  DomBindings::Impl& c = impl(vm);
  double since[3] = {-1, -1, -1};
  for (uint32_t i = 0; i < 3 && i < argc; ++i)
    if (args[i].is_number()) since[i] = args[i].u.number;
  const StyleSheet* sheet = c.host.computed_style_sheet();
  const double clock = static_cast<double>(c.doc.style_clock()), epoch = static_cast<double>(c.doc.style_epoch()), generation = sheet ? static_cast<double>(sheet->generation()) : 0;
  const bool siblings = sheet && sheet->uses_siblings();
  const bool everything = since[0] < 0 || since[1] != epoch || since[2] != generation || (sheet && sheet->uses_has() && since[0] != clock);
  const uint64_t after = since[0] < 0 ? 0 : static_cast<uint64_t>(since[0]);
  List<dom::Node*> found(vm.allocator());
  struct Step {
    dom::Node* node;
    uint64_t latest, latest_match;   // the latest change at the node's parent or above (any; one that can change what matches)
  };
  List<Step> stack(vm.allocator());
  if (dom::Node* html = c.doc.document_element()) stack.push_back({html, c.doc.root()->style_stamp, c.doc.root()->match_stamp});
  while (stack.count() > 0) {
    const Step step = stack[stack.count() - 1];
    stack.remove_at(stack.count() - 1);
    dom::Node* n = step.node;
    uint64_t latest = step.latest > n->style_stamp ? step.latest : n->style_stamp;
    uint64_t latest_match = step.latest_match > n->match_stamp ? step.latest_match : n->match_stamp;
    if (siblings && n->parent && n->parent->child_attribute_stamp > latest) latest = n->parent->child_attribute_stamp;
    if (siblings && n->parent && n->parent->child_attribute_stamp > latest_match) latest_match = n->parent->child_attribute_stamp;
    if (everything || latest > after) {
      Style s;
      bool motion = n->motion_tracked;
      // (the full style only for an element a rule or its style attribute could give a transition or an animation; which rules can is looked at again only when
      // something that changes what matches has changed: a new inline style on an ancestor does not)
      if (!motion && sheet && (everything || latest_match >= n->motion_checked)) {
        n->motion_rules = sheet->may_have_motion(n);
        n->motion_checked = static_cast<uint64_t>(clock) + 1;
      }
      StringView inline_style;
      const bool may = !motion && sheet && (n->motion_rules || (dom::get_attribute(n, "style", &inline_style) && (inline_style.contains("transition") || inline_style.contains("animation"))));
      if (may && c.host.computed_style(n, &s)) {
        const StringView name = sheet->text(s.animation_name);
        const StringView property = sheet->text(s.transition_property);
        const bool animation = !name.empty() && !name.equals("none");
        const bool transition = !property.equals("none") && !((property.empty() || property.equals("all")) && all_zero_seconds(sheet->text(s.transition_duration)) && all_zero_seconds(sheet->text(s.transition_delay)));
        motion = animation || transition;
      }
      if (motion && !found.push_back(n)) break;
    }
    // (the children go on the stack last first, so that they come off in tree order)
    for (dom::Node* k = n->last_child; k; k = k->prev)
      if (k->is_element() && !stack.push_back({k, latest, latest_match})) break;
  }
  JsObject* out = vm.new_array();
  vm.array_push(out, Value::make_number(clock));
  vm.array_push(out, Value::make_number(epoch));
  vm.array_push(out, Value::make_number(generation));
  for (dom::Node* n : found.view()) vm.array_push(out, node_value(c, n));
  *result = Value::make_object(out);
  return true;
}

// __motion_track(element, on): the built-in script keeps state for the element (it is looked at again when its style may have changed, even without motion).
NATIVE(motion_track) {
  (void)self;
  dom::Node* n = node_of(arg_at(args, argc, 0));
  if (n && n->is_element()) n->motion_tracked = argc > 1 && args[1].is_bool() && args[1].u.boolean;
  *result = Value();
  return true;
}

// The page changed: a script that follows the style (CSS transitions and animations) is told at the end of the call that did it.
void style_change_hook(void* context) {
  DomBindings::Impl& c = *static_cast<DomBindings::Impl*>(context);
  if (c.style_dirty) return;
  c.style_dirty = true;
  c.vm.request_epilogue();
}

// `new MyElement()` for a class that extends HTMLElement: a document node whose tag was registered for a prototype in the chain
JsObject* construct_element(void* user, JsObject* proto) {
  DomBindings::Impl& c = *static_cast<DomBindings::Impl*>(user);
  if (!c.tag_protos || !proto) return nullptr;
  for (JsObject* p = proto; p && p != c.html_proto; p = p->proto) {
    for (uint32_t i = 0; i < c.tag_protos->prop_count; ++i) {
      if (!c.tag_protos->props[i].value.is_object() || c.tag_protos->props[i].value.as_object() != p) continue;
      const StringView tag = c.tag_protos->props[i].key->view();
      if (tag.find('-') == StringView::npos) continue;
      dom::Node* e = c.doc.create_element(tag);
      if (!e) [[unlikely]] return nullptr;
      JsObject* w = c.owner.wrap(e);
      if (w) {
        c.vm.barrier(w);
        w->proto = proto;
        c.vm.define_named(w, "__ce", Value::make_number(1), 0);   // (the constructor that is about to run is the upgrade)
      }
      return w;
    }
  }
  return nullptr;
}

bool install_nodes(DomBindings::Impl& c) {
  Vm& vm = c.vm;
  JsObject* g = vm.global();
  vm.define_native(g, "__mutations_on", mutations_on, 0);
  vm.define_native(g, "__watch_node", watch_node, 1);
  vm.define_native(g, "__mutations_delivered", mutations_delivered, 0);
  vm.define_native(g, "__take_mutations", take_mutations, 0);
  vm.define_native(g, "__register_tag", register_tag, 2);
  vm.define_native(g, "__register_svg_tag", register_svg_tag, 2);
  vm.define_native(g, "__set_animated_style", set_animated_style, 2);
  vm.define_native(g, "__svg_motion", svg_motion, 3);
  vm.define_native(g, "__svg_place", svg_place, 2);
  vm.define_native(g, "__svg_animated", svg_animated, 2);
  vm.define_native(g, "__style_version", style_version, 0);
  vm.define_native(g, "__motion_in_use", motion_in_use, 0);
  vm.define_native(g, "__motion_changed", motion_changed, 3);
  vm.define_native(g, "__motion_track", motion_track, 2);
  c.doc.set_change_hook(style_change_hook, &c);
  vm.set_construct_hook(construct_element, &c);
  c.doc.set_insert_hook(script_inserted_hook, &c);
  vm.set_epilogue(mutation_epilogue, &c);
  vm.define_native(g, "__collection_item", collection_item, 1);
  vm.define_native(g, "__collection_named", collection_named, 1);
  {   // (they are used as values: kept, but not shown)
    Value v;
    vm.get_named(Value::make_object(g), "__collection_item", &v);
    vm.define_named(g, "__collection_item", v, 0);
    vm.get_named(Value::make_object(g), "__collection_named", &v);
    vm.define_named(g, "__collection_named", v, 0);
  }
  JsObject* event_target = vm.new_plain();
  c.node_proto = vm.new_object(event_target);
  c.element_proto = vm.new_object(c.node_proto);
  c.html_proto = vm.new_object(c.element_proto);
  c.character_data_proto = vm.new_object(c.node_proto);   // (CharacterData: what Text and Comment are)
  c.text_proto = vm.new_object(c.character_data_proto);
  c.comment_proto = vm.new_object(c.character_data_proto);
  c.document_type_proto = vm.new_object(c.node_proto);
  c.document_proto = vm.new_object(c.node_proto);
  c.fragment_proto = vm.new_object(c.node_proto);
  vm.define_named(g, "__event_target_proto", Value::make_object(event_target), 0);

  JsObject* np = c.node_proto;
  vm.define_native(np, "appendChild", node_append_child, 1);
  vm.define_native(np, "insertBefore", node_insert_before, 2);
  vm.define_native(np, "removeChild", node_remove_child, 1);
  vm.define_native(np, "replaceChild", node_replace_child, 2);
  vm.define_native(np, "cloneNode", node_clone, 1);
  vm.define_native(np, "contains", node_contains, 1);
  vm.define_native(np, "hasChildNodes", node_has_child_nodes, 0);
  vm.define_native(np, "getRootNode", node_get_root, 0);
  vm.define_native(np, "compareDocumentPosition", node_compare_position, 1);
  vm.define_native(np, "normalize", node_normalize, 0);
  vm.define_native(np, "isSameNode", node_is_same, 1);
  vm.define_native(np, "toString", node_to_string, 0);
  vm.define_native(np, "append", node_append, 1);
  vm.define_native(np, "prepend", node_prepend, 1);
  vm.define_native(np, "replaceChildren", node_replace_children, 1);
  vm.define_native(np, "querySelector", node_query_selector, 1);
  vm.define_native(np, "querySelectorAll", node_query_selector_all, 1);
  vm.define_native(np, "getElementsByTagName", node_get_by_tag, 1);
  vm.define_native(np, "getElementsByClassName", node_get_by_class, 1);
  vm.define_native(np, "before", node_before, 1);
  vm.define_native(np, "after", node_after, 1);
  vm.define_native(np, "replaceWith", node_replace_with, 1);
  vm.define_native(np, "remove", node_remove, 0);
  vm.define_native(c.text_proto, "splitText", text_split, 1);

  JsObject* ep = c.element_proto;
  vm.define_native(ep, "getAttribute", el_get_attribute, 1);
  vm.define_native(ep, "setAttribute", el_set_attribute, 2);
  vm.define_native(ep, "removeAttribute", el_remove_attribute, 1);
  vm.define_native(ep, "hasAttribute", el_has_attribute, 1);
  vm.define_native(ep, "hasAttributes", el_has_attributes, 0);
  vm.define_native(ep, "toggleAttribute", el_toggle_attribute, 1);
  vm.define_native(ep, "getAttributeNames", el_get_attribute_names, 0);
  vm.define_native(ep, "matches", el_matches, 1);
  vm.define_native(ep, "webkitMatchesSelector", el_matches, 1);
  vm.define_native(ep, "closest", el_closest, 1);
  vm.define_native(ep, "insertAdjacentHTML", el_insert_adjacent_html, 2);
  vm.define_native(ep, "insertAdjacentElement", el_insert_adjacent_element, 2);
  vm.define_native(ep, "insertAdjacentText", el_insert_adjacent_text, 2);
  vm.define_native(ep, "getBoundingClientRect", el_rect, 0);
  vm.define_native(ep, "getClientRects", el_client_rects, 0);
  vm.define_native(g, "__range_rects", range_rects, 4);
  vm.define_native(g, "__caret_at", caret_at, 2);
  vm.define_native(ep, "checkVisibility", el_true, 0);
  vm.define_native(ep, "focus", do_nothing, 0);
  vm.define_native(ep, "blur", do_nothing, 0);
  vm.define_native(ep, "scrollIntoView", el_scroll_into_view, 0);
  vm.define_native(ep, "scrollTo", el_scroll_to, 0);
  vm.define_native(ep, "scroll", el_scroll_to, 0);
  vm.define_native(ep, "scrollBy", el_scroll_by, 0);
  vm.define_native(ep, "getElementsByName", node_get_by_name, 1);

  JsObject* dp = c.document_proto;
  vm.define_native(dp, "createElement", doc_create_element, 1);
  vm.define_native(dp, "createElementNS", doc_create_element_ns, 2);
  vm.define_native(dp, "createTextNode", doc_create_text, 1);
  vm.define_native(dp, "createComment", doc_create_comment, 1);
  vm.define_native(dp, "createDocumentFragment", doc_create_fragment, 0);
  vm.define_native(dp, "getElementById", doc_get_by_id, 1);
  vm.define_native(dp, "getElementsByName", node_get_by_name, 1);
  vm.define_native(dp, "importNode", doc_import_node, 2);
  vm.define_native(dp, "adoptNode", doc_adopt_node, 1);
  vm.define_native(dp, "write", doc_write, 1);
  vm.define_native(dp, "writeln", doc_writeln, 1);
  vm.define_native(dp, "open", do_nothing, 0);
  vm.define_native(dp, "close", do_nothing, 0);
  vm.define_native(dp, "hasFocus", doc_has_focus, 0);
  vm.define_native(dp, "elementFromPoint", doc_element_from_point, 2);
  vm.define_native(dp, "elementsFromPoint", doc_elements_from_point, 2);
  vm.define_native(c.fragment_proto, "getElementById", doc_get_by_id, 1);

  // the constructors pages use for instanceof and constants
  JsObject* node_ctor = make_class(c, "Node", illegal_constructor, np);
  static const struct {
    const char* name;
    int value;
  } kConstants[] = {{"ELEMENT_NODE", 1}, {"ATTRIBUTE_NODE", 2}, {"TEXT_NODE", 3}, {"CDATA_SECTION_NODE", 4}, {"ENTITY_REFERENCE_NODE", 5}, {"ENTITY_NODE", 6}, {"PROCESSING_INSTRUCTION_NODE", 7}, {"COMMENT_NODE", 8},
                    {"DOCUMENT_NODE", 9}, {"DOCUMENT_TYPE_NODE", 10}, {"DOCUMENT_FRAGMENT_NODE", 11}, {"NOTATION_NODE", 12}, {"DOCUMENT_POSITION_DISCONNECTED", 1}, {"DOCUMENT_POSITION_PRECEDING", 2},
                    {"DOCUMENT_POSITION_FOLLOWING", 4}, {"DOCUMENT_POSITION_CONTAINS", 8}, {"DOCUMENT_POSITION_CONTAINED_BY", 16}, {"DOCUMENT_POSITION_IMPLEMENTATION_SPECIFIC", 32}};
  for (const auto& k : kConstants) {
    vm.define_named(node_ctor, k.name, num_value(k.value), 0);
    vm.define_named(np, k.name, num_value(k.value), 0);
  }
  make_class(c, "EventTarget", event_target_constructor, event_target);
  vm.define_native(ep, "attachShadow", el_attach_shadow, 1);
  make_class(c, "Element", illegal_constructor, ep);
  c.svg_proto = vm.new_object(ep);
  make_class(c, "SVGElement", illegal_constructor, c.svg_proto);
  c.svg_tag_protos = vm.new_plain();
  vm.define_named(g, "__svg_tag_protos", Value::make_object(c.svg_tag_protos), 0);
  make_class(c, "HTMLUnknownElement", illegal_constructor, vm.new_object(c.html_proto));
  {   // `window` is a Window, which is an EventTarget: addEventListener and the rest are inherited, as pages that patch Window.prototype expect
    JsObject* window_proto = vm.new_object(event_target);
    make_class(c, "Window", illegal_constructor, window_proto);
    vm.barrier(g);
    g->proto = window_proto;
  }
  make_class(c, "HTMLElement", html_element_constructor, c.html_proto);
  {   // one interface for each kind of element, so instanceof tells an <input> from a <div>
    static const struct {
      const char* interface;
      const char* tags;   // space separated
    } kInterfaces[] = {
        {"HTMLAnchorElement", "a"}, {"HTMLAreaElement", "area"}, {"HTMLBaseElement", "base"}, {"HTMLQuoteElement", "blockquote q"}, {"HTMLBodyElement", "body"},
        {"HTMLBRElement", "br"}, {"HTMLButtonElement", "button"}, {"HTMLCanvasElement", "canvas"}, {"HTMLDListElement", "dl"}, {"HTMLDataElement", "data"},
        {"HTMLDataListElement", "datalist"}, {"HTMLDetailsElement", "details"}, {"HTMLDialogElement", "dialog"}, {"HTMLDivElement", "div"}, {"HTMLEmbedElement", "embed"},
        {"HTMLFieldSetElement", "fieldset"}, {"HTMLFormElement", "form"}, {"HTMLHeadingElement", "h1 h2 h3 h4 h5 h6"}, {"HTMLHeadElement", "head"}, {"HTMLHRElement", "hr"},
        {"HTMLHtmlElement", "html"}, {"HTMLIFrameElement", "iframe"}, {"HTMLImageElement", "img"}, {"HTMLInputElement", "input"}, {"HTMLLabelElement", "label"},
        {"HTMLLegendElement", "legend"}, {"HTMLLIElement", "li"}, {"HTMLLinkElement", "link"}, {"HTMLMapElement", "map"}, {"HTMLMenuElement", "menu"},
        {"HTMLMetaElement", "meta"}, {"HTMLMeterElement", "meter"}, {"HTMLModElement", "ins del"}, {"HTMLObjectElement", "object"}, {"HTMLOListElement", "ol"},
        {"HTMLOptGroupElement", "optgroup"}, {"HTMLOptionElement", "option"}, {"HTMLOutputElement", "output"}, {"HTMLParagraphElement", "p"}, {"HTMLParamElement", "param"},
        {"HTMLPictureElement", "picture"}, {"HTMLPreElement", "pre"}, {"HTMLProgressElement", "progress"}, {"HTMLScriptElement", "script"}, {"HTMLSelectElement", "select"},
        {"HTMLSlotElement", "slot"}, {"HTMLSourceElement", "source"}, {"HTMLSpanElement", "span"}, {"HTMLStyleElement", "style"}, {"HTMLTableCaptionElement", "caption"},
        {"HTMLTableCellElement", "td th"}, {"HTMLTableColElement", "col colgroup"}, {"HTMLTableElement", "table"}, {"HTMLTableRowElement", "tr"},
        {"HTMLTableSectionElement", "tbody thead tfoot"}, {"HTMLTemplateElement", "template"}, {"HTMLTextAreaElement", "textarea"}, {"HTMLTimeElement", "time"},
        {"HTMLTitleElement", "title"}, {"HTMLTrackElement", "track"}, {"HTMLUListElement", "ul"}, {"HTMLDirectoryElement", "dir"}, {"HTMLFontElement", "font"},
        {"HTMLFrameElement", "frame"}, {"HTMLFrameSetElement", "frameset"}, {"HTMLMarqueeElement", "marquee"}};
    c.tag_protos = vm.new_plain();
    vm.define_named(g, "__tag_protos", Value::make_object(c.tag_protos), 0);   // (kept alive; also what the page cannot overwrite)
    JsObject* media = vm.new_object(c.html_proto);
    JsObject* media_class = make_class(c, "HTMLMediaElement", illegal_constructor, media);
    {   // HTMLMediaElement.NETWORK_EMPTY ... HAVE_ENOUGH_DATA (on the class and on every element)
      const struct { const char* name; uint32_t value; } kStates[] = {{"NETWORK_EMPTY", 0}, {"NETWORK_IDLE", 1}, {"NETWORK_LOADING", 2}, {"NETWORK_NO_SOURCE", 3},
                                                                     {"HAVE_NOTHING", 0}, {"HAVE_METADATA", 1}, {"HAVE_CURRENT_DATA", 2}, {"HAVE_FUTURE_DATA", 3},
                                                                     {"HAVE_ENOUGH_DATA", 4}};
      for (const auto& state : kStates) {
        vm.define_named(media_class, state.name, Value::make_number(state.value), 0);
        vm.define_named(media, state.name, Value::make_number(state.value), 0);
      }
    }
    for (const auto& k : kInterfaces) {
      JsObject* proto = vm.new_object(c.html_proto);
      make_class(c, k.interface, illegal_constructor, proto);
      const StringView tags(k.tags);
      uint64_t at = 0;
      while (at < tags.size()) {
        uint64_t end = at;
        while (end < tags.size() && tags[end] != ' ') ++end;
        vm.define(c.tag_protos, vm.intern(tags.substr(at, end - at)), Value::make_object(proto), 0);
        at = end + 1;
      }
    }
    {   // <slot>: assignedNodes() / assignedElements()
      Value slot;
      if (vm.get_plain(c.tag_protos, vm.intern("slot"), &slot) && slot.is_object()) {
        vm.define_native(slot.as_object(), "assignedNodes", slot_assigned_nodes, 1);
        vm.define_native(slot.as_object(), "assignedElements", slot_assigned_elements, 1);
      }
    }
    for (const char* tag : {"audio", "video"}) {
      JsObject* proto = vm.new_object(media);
      make_class(c, tag[0] == 'a' ? "HTMLAudioElement" : "HTMLVideoElement", illegal_constructor, proto);
      vm.define(c.tag_protos, vm.intern(tag), Value::make_object(proto), 0);
    }
  }
  make_class(c, "CharacterData", illegal_constructor, c.character_data_proto);
  make_class(c, "Text", text_constructor, c.text_proto);
  make_class(c, "CDATASection", illegal_constructor, vm.new_object(c.text_proto));
  make_class(c, "ProcessingInstruction", illegal_constructor, vm.new_object(c.character_data_proto));
  make_class(c, "Comment", comment_constructor, c.comment_proto);
  make_class(c, "DocumentType", illegal_constructor, c.document_type_proto);
  make_class(c, "Document", illegal_constructor, dp);
  make_class(c, "HTMLDocument", illegal_constructor, vm.new_object(dp));   // (the interface of the document of a page: it inherits from Document)
  make_class(c, "DocumentFragment", fragment_constructor, c.fragment_proto);
  c.shadow_root_proto = vm.new_object(c.fragment_proto);
  make_class(c, "ShadowRoot", illegal_constructor, c.shadow_root_proto);
  {
    JsObject* image = vm.new_native(image_constructor, "Image", 2);
    JsObject* image_proto = vm.new_object(c.html_proto);
    vm.define(image, vm.prototype_name(), Value::make_object(image_proto), kNonConfigurable);
    vm.define_named(g, "Image", Value::make_object(image), kWritable);
  }
  {   // new Audio(src)
    JsObject* audio = vm.new_native(audio_constructor, "Audio", 1);
    JsObject* audio_proto = vm.new_object(c.html_proto);
    vm.define(audio, vm.prototype_name(), Value::make_object(audio_proto), kNonConfigurable);
    vm.define_named(g, "Audio", Value::make_object(audio), kWritable);
  }
  {
    JsObject* parser_proto = vm.new_plain();
    vm.define_native(parser_proto, "parseFromString", dom_parser_parse, 2);
    make_class(c, "DOMParser", dom_parser_constructor, parser_proto);
  }
  {   // DOMException
    c.exception_proto = vm.new_object(vm.error_proto());
    vm.define_named(c.exception_proto, "name", str_value(vm, "Error"), kWritable);
    JsObject* f = make_class(c, "DOMException", exception_constructor, c.exception_proto);
    (void)f;
  }
  // the document and its wrapper
  vm.define_named(g, "document", node_value(c, c.doc.root()), kWritable);
  return !vm.halted();
}

}  // namespace bind
}  // namespace browser
