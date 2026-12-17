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

#include "Browser/RendererInternal.hpp"
#include "Dom/Directionality.hpp"

namespace browser {

bool is_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }

bool tag_in(const dom::Node* n, std::initializer_list<const char*> names) {
  for (const char* t : names)
    if (n->name.view().equals(t)) return true;
  return false;
}

StringView attr(const dom::Node* n, const char* name) {
  StringView v;
  return dom::get_attribute(n, name, &v) ? v : StringView();
}

namespace {

void set_borders(Style* s, int32_t width_px100, BorderStyle style, uint32_t color) {
  for (int i = 0; i < 4; ++i) {
    s->border_px100[i] = width_px100;
    s->border_style[i] = style;
    s->border_color[i] = color;
  }
}
void set_paddings(Style* s, int32_t top, int32_t right, int32_t bottom, int32_t left) {
  s->padding[0] = Length::px(top);
  s->padding[1] = Length::px(right);
  s->padding[2] = Length::px(bottom);
  s->padding[3] = Length::px(left);
}

constexpr uint32_t kControlInk = 0xFF000000u, kControlLine = 0xFF767676u, kControlLineOff = 0x4C767676u, kButtonFace = 0xFFEFEFEFu, kButtonFaceOff = 0x4CEFEFEFu, kButtonInkOff = 0x4C101010u,
                   kFieldFace = 0xFFFFFFFFu, kFieldInkOff = 0xFF545454u;

// The text in a control does not take after the text around it: its font, size and colour are its own unless the page says otherwise.
void control_text(Style* s, uint32_t ink) {
  const Style plain;
  s->color = plain.color;
  s->color_argb = ink;
  s->color_argb_set = true;
  s->color_text = TextRef();
  s->font_px = 13;
  s->font_weight = plain.font_weight;
  s->font_stretch_x10 = plain.font_stretch_x10;
  s->font_variant = plain.font_variant;
  s->font_kerning = plain.font_kerning;
  s->font_optical_sizing = plain.font_optical_sizing;
  s->font_features = s->font_variations = TextRef();
  s->font_family = TextRef();
  s->control_font = true;
  s->bold = s->italic = s->code = s->underline = s->strike = s->pre = s->justify = false;
  s->oblique_x10 = plain.oblique_x10;
  s->heading = 0;
  s->line_height_px100 = plain.line_height_px100;
  s->line_height_num_x1000 = plain.line_height_num_x1000;
  s->letter_spacing_px100 = s->word_spacing_px100 = 0;
  s->text_indent_px100 = 0;
  s->text_indent = Length();
  s->text_shadow = TextRef();
  s->transform = s->align = s->text_align_kw = s->white_space = 0;
}

}  // namespace

// What a button looks like without any style of the page's.
void button_defaults(Style* s, bool disabled) {
  control_text(s, disabled ? kButtonInkOff : kControlInk);
  s->align = 1;   // (it centres its label)
  s->cursor = Cursor::Default;
  set_paddings(s, 100, 600, 100, 600);
  set_borders(s, 200, BorderStyle::Outset, disabled ? kControlLineOff : kControlInk);
  s->background_argb = disabled ? kButtonFaceOff : kButtonFace;
  s->sizing = BoxSizing::BorderBox;
}

namespace {

// Form controls, with the sizes and colours browsers have agreed on. (own_background and own_border stay false: the layout then gives them the look of a control.)
void control_defaults(const dom::Node* n, Style* s) {
  const bool input = n->is_tag("input"), disabled = dom::is_disabled(n);
  const dom::InputType type = input ? dom::input_type(n) : dom::InputType::Text;
  if (dom::is_button(n) && type != dom::InputType::Image) {
    button_defaults(s, disabled);
    if (input) s->white_space = 2, s->pre = true;
    return;
  }
  if (n->is_tag("fieldset")) {
    s->margin[1] = s->margin[3] = Length::px(200);
    set_paddings(s, s->font_px * 35, s->font_px * 75, s->font_px * 62, s->font_px * 75);
    set_borders(s, 200, BorderStyle::Groove, 0xFFC0C0C0u);
    s->min_width = Length::of(Length::MinContent);
    return;
  }
  if (n->is_tag("legend")) {
    set_paddings(s, 0, 200, 0, 200);
    return;
  }
  if (n->is_tag("progress") || n->is_tag("meter")) {
    s->sizing = BoxSizing::BorderBox;
    s->vertical_align = 6;
    s->vertical_shift = Length::px(-s->font_px * 20);
    return;
  }
  if (n->is_tag("option") || n->is_tag("optgroup")) {   // (in a list that shows; a closed one shows only its text)
    if (disabled) s->color_argb = kFieldInkOff, s->color_argb_set = true, s->color_text = TextRef();
    s->display = Display::Block;
    s->white_space = 1;
    set_paddings(s, 100, 200, 100, 200);
    if (n->is_tag("optgroup")) s->bold = true, s->font_weight = 700;
    return;
  }
  const bool area = n->is_tag("textarea"), select = n->is_tag("select");
  if (!input && !area && !select) return;
  control_text(s, disabled ? (select ? kButtonInkOff : kFieldInkOff) : kControlInk);
  const uint32_t line = disabled ? kControlLineOff : kControlLine, face = disabled ? kButtonFaceOff : kFieldFace;
  if (area) {
    s->resize = Resize::Both;
    s->code = true;
    s->cursor = Cursor::Text;
    s->white_space = 3;
    s->pre = true;
    set_paddings(s, 200, 200, 200, 200);
    set_borders(s, 100, BorderStyle::Solid, line);
    s->background_argb = face;
    return;
  }
  if (select) {
    s->cursor = Cursor::Default;
    s->white_space = dom::select_is_list(n) ? 1 : 2;
    set_borders(s, 100, BorderStyle::Solid, line);
    s->background_argb = face;
    s->sizing = BoxSizing::BorderBox;
    if (dom::select_is_list(n)) s->vertical_align = 3;
    return;
  }
  switch (type) {
    case dom::InputType::Hidden: s->display = Display::None; return;
    case dom::InputType::Checkbox:
      s->margin[0] = s->margin[1] = s->margin[2] = Length::px(300), s->margin[3] = Length::px(400);
      s->sizing = BoxSizing::BorderBox;
      s->cursor = Cursor::Default;
      return;
    case dom::InputType::Radio:
      s->margin[0] = s->margin[1] = Length::px(300), s->margin[2] = Length::px(0), s->margin[3] = Length::px(500);
      s->sizing = BoxSizing::BorderBox;
      s->cursor = Cursor::Default;
      return;
    case dom::InputType::Range:
      for (Length& m : s->margin) m = Length::px(200);
      s->cursor = Cursor::Default;
      return;
    case dom::InputType::Color:
      set_paddings(s, 100, 200, 100, 200);
      set_borders(s, 100, BorderStyle::Solid, line);
      s->background_argb = disabled ? kButtonFaceOff : kButtonFace;
      s->sizing = BoxSizing::BorderBox;
      s->cursor = Cursor::Default;
      return;
    case dom::InputType::File: s->white_space = 2, s->pre = true; return;
    case dom::InputType::Image: s->cursor = Cursor::Pointer; return;
    case dom::InputType::Date: case dom::InputType::Time: case dom::InputType::DateTimeLocal: case dom::InputType::Month: case dom::InputType::Week: s->code = true; break;
    case dom::InputType::Search: s->sizing = BoxSizing::BorderBox; break;
    default: break;
  }
  set_paddings(s, 100, 200, 100, 200);
  set_borders(s, 200, BorderStyle::Inset, line);
  s->background_argb = face;
  s->cursor = Cursor::Text;
  s->white_space = 2;
  s->pre = true;
}

// The defaults of an element's kind (what a browser's own style sheet and the page's old-style attributes say).
void ua_defaults(const dom::Node* n, Style* s) {
  StringView value;
  // The dir attribute, <bdi> and <bdo>. (What runs along the line below - the room for list markers - goes by the direction.)
  const dom::DirAttribute dir = dom::dir_attribute(n);
  const bool bdi = n->is_tag("bdi"), automatic = dir == dom::DirAttribute::Auto || (bdi && dir == dom::DirAttribute::None);
  if (automatic) s->direction = dom::auto_direction_is_rtl(n) ? Direction::Rtl : Direction::Ltr;
  else if (dir != dom::DirAttribute::None) s->direction = dir == dom::DirAttribute::Rtl ? Direction::Rtl : Direction::Ltr;
  else if (n->is_tag("input") && dom::input_type(n) == dom::InputType::Tel) s->direction = Direction::Ltr;
  if (dir != dom::DirAttribute::None || bdi || n->is_tag("output")) s->unicode_bidi = UnicodeBidi::Isolate;
  if (dir == dom::DirAttribute::Auto && (n->is_tag("pre") || dom::has_auto_direction_value(n))) s->unicode_bidi = UnicodeBidi::Plaintext;
  if (n->is_tag("bdo")) s->unicode_bidi = UnicodeBidi::IsolateOverride;
  const int line_start = s->direction == Direction::Rtl ? 1 : 3;   // the side: right or left
  if (tag_in(n, {"head", "title", "meta", "link", "base", "script", "style", "noscript", "template", "datalist", "object",
                 "area", "param", "source", "track", "noembed", "noframes"}))
    s->display = Display::None;
  if (tag_in(n, {"div", "section", "article", "header", "footer", "nav", "main", "aside", "address", "center", "details", "summary", "caption", "thead", "tbody",
                 "tfoot", "fieldset", "dt", "dd", "legend", "tr", "body", "html", "menu", "dir", "figcaption", "hgroup", "search", "optgroup"}))
    s->display = Display::Block;
  if (tag_in(n, {"p", "table", "form", "figure", "dl", "ul", "ol", "pre", "blockquote", "hr", "h1", "h2", "h3", "h4", "h5", "h6", "listing", "xmp"})) {
    s->display = Display::Block;
    s->margin[0] = s->margin[2] = Length::px(1600);   // (a line above and below)
  }
  if (n->is_tag("form")) s->margin[0] = Length::px(0), s->margin[2] = Length::px(n->owner && n->owner->quirks_mode ? 1600 : 0);   // (a line below in quirks mode only)
  if (n->is_tag("hr")) s->margin[0] = s->margin[2] = Length::px(800);
  if (tag_in(n, {"li"})) s->display = Display::ListItem;
  const StringView name = n->name.view();
  if (name.size() == 2 && name[0] == 'h' && name[1] >= '1' && name[1] <= '6') {
    s->heading = static_cast<uint8_t>(name[1] - '0');
    s->bold = true;
  }
  if (tag_in(n, {"ul", "ol", "menu", "dir"})) {
    if (s->in_list) s->margin[0] = s->margin[2] = Length::px(0);
    s->in_list = true;
    s->padding[line_start] = Length::px(2400);   // (three columns)
  }
  if (tag_in(n, {"blockquote", "dd"})) s->margin[line_start] = Length::px(3200);   // (four columns)
  if (tag_in(n, {"b", "strong", "th"})) s->bold = true;
  if (tag_in(n, {"code", "tt", "kbd", "samp", "pre", "listing", "xmp"})) {   // (whatever font the text around it has)
    s->code = true;
    s->font_family = TextRef();
  }
  if (tag_in(n, {"pre", "listing", "xmp"})) {
    s->pre = true;
    if (s->white_space == 0) s->white_space = 2;
  }
  if (tag_in(n, {"em", "i", "cite", "var", "dfn", "address"})) s->italic = true;
  if (n->is_tag("ol") && s->list_type == 0 && !s->list_none) s->list_type = 3;
  if (tag_in(n, {"ul", "menu", "dir"}) && s->list_type == 3) s->list_type = 0;
  if (n->is_tag("dialog") && !dom::has_attribute(n, "open")) s->display = Display::None;
  if (dom::has_attribute(n, "popover") && !(n->ui_state & dom::kUiPopoverOpen)) s->display = Display::None;   // (a popover shows only while it is open)
  if (n->is_tag("mark")) {
    s->own_background = true;
    s->own_background_color = 0xFFFF00;
    s->background_argb = 0xFFFFFF00;
  }
  if (n->is_tag("sub")) s->vertical_align = 4;
  if (n->is_tag("sup")) s->vertical_align = 5;
  if (tag_in(n, {"u", "ins"})) s->underline = true;
  if (tag_in(n, {"s", "strike", "del"})) s->strike = true;
  if (tag_in(n, {"center", "caption", "th"})) s->align = 1, s->text_align_kw = 0;
  if (tag_in(n, {"input", "button", "select", "textarea", "option", "optgroup", "fieldset", "legend", "progress", "meter"})) control_defaults(n, s);
  if (n->is_tag("table") && n->owner && n->owner->quirks_mode) s->align = 0, s->text_align_kw = 0;   // (in quirks mode a table does not pass on the text alignment it is in)
  if (tag_in(n, {"a"}) && dom::has_attribute(n, "href")) s->underline = true;
  if (dom::has_attribute(n, "hidden")) s->display = Display::None;
  if (dom::get_attribute(n, "align", &value)) {
    if (value.equals_ignore_case("center") || value.equals_ignore_case("middle")) s->align = 1, s->text_align_kw = 0;
    else if (value.equals_ignore_case("right")) s->align = 2, s->text_align_kw = 0;
    else if (value.equals_ignore_case("left")) s->align = 0, s->text_align_kw = 4;
  }
  uint32_t color;
  if (tag_in(n, {"font"}) && dom::get_attribute(n, "color", &value) && parse_css_color(value, &color) && color) {
    s->color = s->color_argb = color;
    s->color_argb_set = true;
    s->color_text = TextRef();
  }
  if (tag_in(n, {"body", "html", "table", "tr", "td", "th"}) && dom::get_attribute(n, "bgcolor", &value) && parse_css_color(value, &color)) {
    s->own_background = true;
    s->own_background_color = color;
    s->background_argb = color;
  }
  if (n->form_state & dom::kFormFocusRing) {   // (:focus-visible; a page that draws the focus its own way takes this away)
    s->outline_style = BorderStyle::Solid;
    s->outline_auto = true;
    s->outline_width_px100 = 200;
    s->outline_offset_px100 = 0;
  }
}

}  // namespace

// The style of `n` given its parent's.
Style derive_style(const Style& parent, const dom::Node* n, const StyleSheet& sheet) {
  Style s = parent.inherit();
  ua_defaults(n, &s);
  if (n->animated.empty()) {
    sheet.apply(n, attr(n, "style"), parent, &s);
  } else {   // the style attribute, then what running animations set (they win over it, and lose to !important declarations of the sheets)
    String inline_and_animated(n->owner->allocator());
    inline_and_animated.append(attr(n, "style"));
    if (inline_and_animated.size() && inline_and_animated[inline_and_animated.size() - 1] != ';') inline_and_animated.push_back(';');
    inline_and_animated.append(n->animated.view());
    sheet.apply(n, inline_and_animated.view(), parent, &s);
  }
  const uint32_t indent = static_cast<uint32_t>(parent.indent) + s.margin_left + s.padding_left;
  s.indent = static_cast<uint8_t>(indent < kMaxIndent ? indent : kMaxIndent);
  return s;
}

namespace {

// The text of the document's style sheets in order: <style> elements and linked sheets that apply.
bool media_applies(const dom::Node* n, const MediaEnvironment& env) {
  StringView media;
  return !dom::get_attribute(n, "media", &media) || media_matches(media, env);
}

}  // namespace

namespace {

// The next whitespace separated word of a declaration value.
bool next_value_word(StringView text, uint64_t* at, StringView* word) {
  uint64_t i = *at;
  while (i < text.size() && is_space(text[i])) ++i;
  if (i >= text.size()) return false;
  const uint64_t start = i;
  while (i < text.size() && !is_space(text[i])) ++i;
  *word = text.substr(start, i - start);
  *at = i;
  return true;
}

bool word_int(StringView w, int64_t* out) {
  if (w.empty()) return false;
  uint64_t i = 0;
  bool negative = false;
  if (w[0] == '-' || w[0] == '+') negative = w[i++] == '-';
  if (i >= w.size()) return false;
  int64_t v = 0;
  for (; i < w.size(); ++i) {
    if (w[i] < '0' || w[i] > '9') return false;
    v = v * 10 + (w[i] - '0');
    if (v > 1000000) v = 1000000;
  }
  *out = negative ? -v : v;
  return true;
}

uint8_t counter_style_of(StringView name) {
  if (name.equals_ignore_case("lower-alpha") || name.equals_ignore_case("lower-latin")) return 4;
  if (name.equals_ignore_case("upper-alpha") || name.equals_ignore_case("upper-latin")) return 5;
  if (name.equals_ignore_case("lower-roman")) return 6;
  if (name.equals_ignore_case("upper-roman")) return 7;
  if (name.equals_ignore_case("decimal-leading-zero")) return 9;
  return 3;
}

}  // namespace

// counter-reset and counter-increment of an element that was just opened.
void DocumentRenderer::update_counters(const dom::Node* n, const Style& s) {
  (void)n;
  if (hidden() || stack_.count() == 0) return;
  const uint64_t depth = stack_.count() - 1;
  for (int pass = 0; pass < 2; ++pass) {
    const StringView text = sheet_.text(pass == 0 ? s.counter_reset : s.counter_increment);
    uint64_t at = 0;
    StringView word;
    bool have = next_value_word(text, &at, &word);
    while (have && !failed_) {
      if (word.equals_ignore_case("none")) {
        have = next_value_word(text, &at, &word);
        continue;
      }
      StringView name = word;
      int64_t amount = pass == 0 ? 0 : 1;
      have = next_value_word(text, &at, &word);
      int64_t parsed;
      if (have && word_int(word, &parsed)) {
        amount = parsed;
        have = next_value_word(text, &at, &word);
      }
      if (pass == 0) {
        if (counters_.count() > 200) continue;
        Counter c(out_.allocator());
        c.name.assign(name);
        c.value = amount;
        c.depth = depth;
        failed_ |= !counters_.push_back(util::move(c));
        continue;
      }
      int64_t found = -1;
      for (uint64_t i = counters_.count(); i > 0 && found < 0; --i)
        if (counters_[i - 1].name.view().equals(name)) found = static_cast<int64_t>(i - 1);
      if (found < 0) {
        if (counters_.count() > 200) continue;
        Counter c(out_.allocator());
        c.name.assign(name);
        c.depth = depth;
        failed_ |= !counters_.push_back(util::move(c));
        found = static_cast<int64_t>(counters_.count() - 1);
      }
      counters_[static_cast<uint64_t>(found)].value += amount;
    }
  }
}

void DocumentRenderer::counter_text(StringView name, StringView style, StringView separator, bool all, String* out) const {
  const uint8_t type = counter_style_of(style);
  int64_t shown = 0;
  bool any = false;
  for (uint64_t i = 0; i < counters_.count(); ++i) {
    if (!counters_[i].name.view().equals(name)) continue;
    if (all) {
      if (any) out->append(separator);
      format_counter(counters_[i].value, type, out);
    }
    shown = counters_[i].value;
    any = true;
  }
  if (!all) format_counter(shown, type, out);
  else if (!any) format_counter(0, type, out);
}

// The text of a `content` value: strings, attr(), counter(), counters(), quotes.
bool DocumentRenderer::eval_content(const dom::Node* n, StringView content, String* out) {
  uint64_t i = 0;
  uint32_t guard = 0;
  while (i < content.size() && ++guard < 200) {
    while (i < content.size() && is_space(content[i])) ++i;
    if (i >= content.size()) break;
    const char c = content[i];
    if (c == '"' || c == '\'') {
      ++i;
      while (i < content.size() && content[i] != c) {
        if (content[i] != '\\') {
          out->push_back(content[i++]);
          continue;
        }
        ++i;
        if (i >= content.size()) break;
        uint32_t cp = 0, digits = 0;
        while (i < content.size() && digits < 6 && ((content[i] >= '0' && content[i] <= '9') || (content[i] >= 'a' && content[i] <= 'f') || (content[i] >= 'A' && content[i] <= 'F'))) {
          const char h = content[i++];
          cp = cp * 16 + static_cast<uint32_t>(h <= '9' ? h - '0' : (h | 32) - 'a' + 10);
          ++digits;
        }
        if (digits == 0) {
          if (content[i] == '\n') ++i;
          else out->push_back(content[i++]);
          continue;
        }
        if (i < content.size() && is_space(content[i])) ++i;
        if (cp == 0xA) out->push_back(' ');
        else if (cp < 0x80) out->push_back(static_cast<char>(cp));
        else if (const char* look = dom::ascii_look_alike(cp)) out->append(look);
        else out->push_back('?');
      }
      if (i < content.size()) ++i;
      continue;
    }
    if (c == '/') break;   // (alternative text for screen readers follows)
    uint64_t start = i;
    while (i < content.size() && !is_space(content[i]) && content[i] != '(') ++i;
    const StringView word = content.substr(start, i - start);
    if (i < content.size() && content[i] == '(') {
      ++i;
      const uint64_t arg_start = i;
      int depth = 1;
      char quote = 0;
      while (i < content.size() && depth > 0) {
        const char d = content[i];
        if (quote) {
          if (d == quote) quote = 0;
        } else if (d == '"' || d == '\'') {
          quote = d;
        } else if (d == '(') {
          ++depth;
        } else if (d == ')') {
          --depth;
        }
        ++i;
      }
      const StringView args = content.substr(arg_start, i - arg_start - (depth == 0 ? 1 : 0));
      // the comma separated arguments, quotes removed
      StringView parts[3];
      uint32_t count = 0;
      uint64_t k = 0, part_start = 0;
      quote = 0;
      for (; k <= args.size() && count < 3; ++k) {
        const char d = k < args.size() ? args[k] : ',';
        if (quote) {
          if (d == quote) quote = 0;
          continue;
        }
        if (d == '"' || d == '\'') quote = d;
        else if (d == ',') {
          StringView part = args.substr(part_start, k - part_start).trimmed();
          if (part.size() >= 2 && (part[0] == '"' || part[0] == '\'')) part = part.substr(1, part.size() - 2);
          parts[count++] = part;
          part_start = k + 1;
        }
      }
      if (word.equals_ignore_case("attr")) {
        StringView value;
        if (count > 0 && n && dom::get_attribute(n, parts[0], &value)) out->append(value);
      } else if (word.equals_ignore_case("counter")) {
        if (count > 0) counter_text(parts[0], count > 1 ? parts[1] : StringView(), StringView(), false, out);
      } else if (word.equals_ignore_case("counters")) {
        if (count > 1) counter_text(parts[0], count > 2 ? parts[2] : StringView(), parts[1], true, out);
      }
      continue;
    }
    if (word.equals_ignore_case("open-quote")) {
      out->push_back(quote_depth_ % 2 == 0 ? '"' : '\'');
      ++quote_depth_;
    } else if (word.equals_ignore_case("close-quote")) {
      if (quote_depth_ > 0) --quote_depth_;
      out->push_back(quote_depth_ % 2 == 0 ? '"' : '\'');
    } else if (word.equals_ignore_case("no-open-quote")) {
      ++quote_depth_;
    } else if (word.equals_ignore_case("no-close-quote")) {
      if (quote_depth_ > 0) --quote_depth_;
    }
    if (i == start) ++i;
  }
  return !out->empty() || content.size() > 0;
}

// ::before and ::after: the generated text is drawn in the style the rules for it give.
void DocumentRenderer::pseudo_content(const dom::Node* n, PseudoElement which) {
  if (!sheet_.has_pseudo(n, which)) return;
  Style ps = cur().inherit();
  sheet_.apply(n, StringView(), cur(), &ps, which);
  if (!ps.has_content || ps.display == Display::None) return;
  String text(out_.allocator());
  if (!eval_content(n, sheet_.text(ps.content), &text)) return;
  const bool blockish = ps.display != Display::Inline;
  if (text.empty() && !blockish) return;
  const uint32_t indent_here = static_cast<uint32_t>(cur().indent) + ps.margin_left + ps.padding_left;
  ps.indent = static_cast<uint8_t>(indent_here < kMaxIndent ? indent_here : kMaxIndent);
  if (ps.own_background) {
    ps.background = ps.own_background_color;
    ps.background_block = blockish;
  }
  Element e;
  e.style = ps;
  e.node = n;
  e.link = cur_link();
  failed_ |= !stack_.push_back(e);
  if (blockish) block(static_cast<uint8_t>(1 + ps.margin_top + ps.padding_top));
  if (!text.empty()) literal(text.view(), ps.indent);
  if (blockish) block(static_cast<uint8_t>(1 + ps.margin_bottom + ps.padding_bottom));
  stack_.remove_at(stack_.count() - 1);
}

bool collect_style_sheets(dom::Document& doc, const RenderOptions& options, StyleSheet* sheet) {
  if (!options.extra_css.empty() && !sheet->parse(options.extra_css, options.media)) return false;
  List<const dom::Node*> roots(doc.allocator());   // the document, then the shadow trees found in it (their style elements apply too)
  roots.push_back(doc.root());
  for (uint64_t r = 0; r < roots.count() && r < 200; ++r) {
  sheet->set_scope(r == 0 ? 0 : roots[r]->serial);   // (the styles of a shadow tree are for that tree)
  for (const dom::Node* n = roots[r]; n; n = dom::next_in_tree(n, roots[r])) {
    if (!n->is_element()) continue;
    if (n->shadow) roots.push_back(n->shadow);
    if (n->is_tag("style")) {
      StringView type;
      if (!media_applies(n, options.media)) continue;
      if (dom::get_attribute(n, "type", &type) && !type.empty() && !type.equals_ignore_case("text/css")) continue;
      String css(doc.allocator());
      dom::text_content(n, &css);
      if (!sheet->parse(css.view(), options.media)) return false;
    } else if (n->is_tag("link") && options.styles) {
      StringView rel;
      if (!dom::get_attribute(n, "rel", &rel) || !media_applies(n, options.media)) continue;
      bool stylesheet = false, alternate = false;
      uint64_t i = 0;
      while (i < rel.size()) {
        while (i < rel.size() && is_space(rel[i])) ++i;
        const uint64_t start = i;
        while (i < rel.size() && !is_space(rel[i])) ++i;
        const StringView word = rel.substr(start, i - start);
        stylesheet = stylesheet || word.equals_ignore_case("stylesheet");
        alternate = alternate || word.equals_ignore_case("alternate");
      }
      if (!stylesheet || alternate) continue;
      const StringView css = options.styles->linked(n);
      if (!css.empty() && !sheet->parse(css, options.media)) return false;
    }
  }
  }
  sheet->set_scope(0);
  return true;
}

uint64_t style_sources_fingerprint(dom::Document& doc, const RenderOptions& options) {
  uint64_t h = 1469598103934665603ull;
  auto mix = [&h](uint64_t v) { h = (h ^ v) * 1099511628211ull; };
  auto mix_text = [&](StringView t) {
    mix(t.size());
    for (uint64_t i = 0; i < t.size(); ++i) mix(static_cast<uint8_t>(t[i]));
  };
  mix_text(options.extra_css);
  List<const dom::Node*> roots(doc.allocator());
  roots.push_back(doc.root());
  for (uint64_t r = 0; r < roots.count() && r < 200; ++r) {
    mix(r == 0 ? 0 : roots[r]->serial);
    for (const dom::Node* n = roots[r]; n; n = dom::next_in_tree(n, roots[r])) {
      if (!n->is_element()) continue;
      if (n->shadow) roots.push_back(n->shadow);
      const bool style = n->is_tag("style"), link = n->is_tag("link") && options.styles;
      if (!style && !link) continue;
      mix(n->serial);
      for (const char* name : {"type", "media", "rel", "disabled"}) {
        StringView v;
        if (dom::get_attribute(n, name, &v)) mix_text(v);
        else mix(0xFFFFFFFFull);
      }
      if (style) {
        String css(doc.allocator());
        dom::text_content(n, &css);
        mix_text(css.view());
      } else {
        const StringView css = options.styles->linked(n);   // (a fetched sheet never changes: where it is and how long it is say which)
        mix(reinterpret_cast<uintptr_t>(css.data()));
        mix(css.size());
      }
    }
  }
  return h;
}

void document_title(const dom::Document& doc, String* out) {
  out->clear();
  for (const dom::Node* n = doc.root(); n; n = dom::next_in_tree(n, doc.root())) {
    if (!n->is_tag("title")) continue;
    String raw(doc.allocator());
    dom::text_content(n, &raw);
    bool space = true;
    for (uint64_t i = 0; i < raw.size();) {
      const char c = raw[i];
      if (is_space(c)) {
        if (!space) out->push_back(' ');
        space = true;
        ++i;
      } else if (static_cast<uint8_t>(c) < 0x80) {
        out->push_back(c >= 32 ? c : ' ');
        space = false;
        ++i;
      } else {
        const char* look = dom::ascii_look_alike(dom::next_code_point(raw.view(), &i));
        out->append(look ? StringView(look) : StringView("?"));
        space = false;
      }
    }
    while (out->size() && (*out)[out->size() - 1] == ' ') out->truncate(out->size() - 1);
    return;
  }
}

Style computed_style(const StyleSheet& sheet, const dom::Node* element) {
  const dom::Node* chain[512];
  uint32_t depth = 0;
  for (const dom::Node* n = element; n && n->is_element() && depth < 512; n = n->parent) chain[depth++] = n;
  Style s;
  for (uint32_t i = depth; i > 0; --i) {
    const dom::Node* n = chain[i - 1];
    s = derive_style(s, n, sheet);
    if (s.own_background) {
      s.background = s.own_background_color;
      s.background_block = s.display != Display::Inline;
    }
  }
  return s;
}

bool render_document(dom::Document& doc, const RenderOptions& options, HtmlDocument* out) {
  out->clear();
  StyleSheet sheet(doc.allocator());
  if (!collect_style_sheets(doc, options, &sheet)) return false;
  String title(doc.allocator());
  document_title(doc, &title);
  out->title_.assign(title.view());
  out->truncated_ = doc.full();
  DocumentRenderer renderer(*out, sheet, options);
  return renderer.run(doc);
}

}  // namespace browser
