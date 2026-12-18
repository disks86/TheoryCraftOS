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

#include "Layout/BoxBuilder.hpp"
#include "Dom/Form.hpp"
#include "Layout/Table.hpp"
#include <initializer_list>

namespace browser {
// The style of an element given its parent's (Renderer.cpp: the defaults of its kind, then the cascade and the style attribute).
Style derive_style(const Style& parent, const dom::Node* n, const StyleSheet& sheet);
void button_defaults(Style* s, bool disabled);
}  // namespace browser

namespace layout {

using browser::BoxSizing;
using browser::Display;
using browser::Float;
using browser::Layout;
using browser::Length;
using browser::ObjectKind;
using browser::PseudoElement;
using browser::Overflow;
using browser::Position;
using browser::Style;

namespace {

bool is_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }

bool tag_in(const dom::Node* n, std::initializer_list<const char*> tags) {
  for (const char* t : tags)
    if (n->is_tag(t)) return true;
  return false;
}

// Elements that make nothing of their own: they are not content (script is run elsewhere, noscript is for browsers that run none).
bool makes_no_box(const dom::Node* n) { return tag_in(n, {"head", "script", "style", "template", "title", "meta", "link", "base", "noscript", "datalist"}); }

StringView attribute(const dom::Node* n, const char* name) {
  StringView v;
  return dom::get_attribute(n, name, &v) ? v : StringView();
}

// The text of a whole-number attribute (plain digits, as width="120" is written): false for anything else, including percentages.
bool pixel_attribute(const dom::Node* n, const char* name, int64_t* out) {
  StringView v;
  if (!dom::get_attribute(n, name, &v)) return false;
  v = v.trimmed();
  if (v.empty() || v.size() > 6) return false;
  int64_t value = 0;
  for (uint64_t i = 0; i < v.size(); ++i) {
    if (v[i] < '0' || v[i] > '9') return false;
    value = value * 10 + (v[i] - '0');
  }
  *out = value;
  return true;
}

// The size of the controls that are drawn as a whole, before anything else says.
bool control_size(const dom::Node* n, int64_t* w, int64_t* h, ControlLook* look) {
  const auto is = [&](ControlLook l, int64_t width, int64_t height) {
    *look = l;
    *w = width;
    *h = height;
    return true;
  };
  if (n->is_tag("progress")) return is(ControlLook::Progress, 160, 16);
  if (n->is_tag("meter")) return is(ControlLook::Meter, 80, 16);
  if (!n->is_tag("input")) return false;
  switch (dom::input_type(n)) {
    case dom::InputType::Checkbox: return is(ControlLook::Check, 13, 13);
    case dom::InputType::Radio: return is(ControlLook::Radio, 13, 13);
    case dom::InputType::Range: return is(ControlLook::Range, 129, 16);
    case dom::InputType::Color: return is(ControlLook::Color, 44, 23);   // (the edges come on top)
    default: return false;
  }
}

// What a field shows while it is empty: what a date or a time looks like when it is typed.
void format_roman(uint32_t v, bool upper, String* out) {
  static const struct { uint32_t v; const char* s; } kRoman[] = {{1000, "m"}, {900, "cm"}, {500, "d"}, {400, "cd"}, {100, "c"}, {90, "xc"}, {50, "l"},
                                                                  {40, "xl"}, {10, "x"}, {9, "ix"}, {5, "v"}, {4, "iv"}, {1, "i"}};
  for (const auto& r : kRoman)
    while (v >= r.v) {
      for (const char* c = r.s; *c; ++c) out->push_back(upper ? static_cast<char>(*c - 32) : *c);
      v -= r.v;
    }
}

// The marker of a list item: a bullet, or its number in the list's counting style, then a full stop and a space.
void marker_text(uint8_t type, bool ordered, int64_t number, String* out) {
  if (type == 0 || type == 1 || type == 2 || type == 8) type = ordered ? 3 : type;
  if (type == 8) return;
  if (!ordered || type < 3 || type == 8) {
    out->append(type == 1 ? "\xE2\x97\xA6" : type == 2 ? "\xE2\x96\xAA" : "\xE2\x80\xA2");   // circle, square, disc
    out->push_back(' ');
    return;
  }
  const uint64_t magnitude = static_cast<uint64_t>(number < 0 ? -number : number);
  if ((type == 4 || type == 5) && number > 0) {
    char letters[16];
    uint32_t n = 0;
    uint64_t v = magnitude;
    while (v > 0 && n < sizeof(letters)) {
      --v;
      letters[n++] = static_cast<char>((type == 4 ? 'a' : 'A') + v % 26);
      v /= 26;
    }
    while (n > 0) out->push_back(letters[--n]);
  } else if ((type == 6 || type == 7) && number > 0 && number < 4000) {
    format_roman(static_cast<uint32_t>(magnitude), type == 7, out);
  } else {
    if (number < 0) out->push_back('-');
    if (type == 9 && magnitude < 10) out->push_back('0');
    out->append_uint(magnitude);
  }
  out->append(". ");
}

class Builder final : public browser::IContainerSizes {
 public:
  Builder(dom::Document& doc, const browser::StyleSheet& sheet, const BuildOptions& options, BoxTree* tree) : doc_(doc), sheet_(sheet), options_(options), tree_(*tree) {}

  bool run() {
    tree_.clear();
    const dom::Node* html = doc_.document_element();
    if (!html) return false;
    const Style root_style;
    const BoxId root = tree_.create(BoxKind::Root, 0, root_style);
    if (root == kNoBox) return false;
    tree_.box(root).establishes_bfc = true;
    outer_sizes_ = sheet_.swap_container_sizes(this);
    build_node(html, root_style, root, 1);
    sheet_.swap_container_sizes(outer_sizes_);
    if (failed_) return false;
    // (the page as a whole runs as its root element does)
    for (const BoxId id : tree_.box(root).children)
      if (tree_.box(id).node == html->serial) tree_.box(root).style.direction = tree_.box(id).style.direction;
    finalize(root);
    find_holders(root, html->serial);
    return !failed_;
  }

  // Which boxes the positioned ones in them are placed against. (An inline box is none here: what is in it is placed against the box around it.)
  void find_holders(BoxId root, uint32_t html) {
    for (uint64_t i = 0; i < tree_.count(); ++i) {
      Box& b = tree_.box(static_cast<BoxId>(i));
      if (b.kind == BoxKind::Inline || b.kind == BoxKind::Text || b.kind == BoxKind::LineBreak || b.kind == BoxKind::Marker) continue;
      const bool filtered = b.node == html && (!b.style.filter.empty() || !b.style.backdrop_filter.empty());
      Style plain;   // (a filter on the root element is one on the canvas)
      if (filtered) plain = b.style, plain.filter = plain.backdrop_filter = browser::TextRef();
      b.holds_fixed = b.drawn || sheet_.holds_fixed(filtered ? plain : b.style);
      b.holds_absolutes = b.holds_fixed || b.style.position != Position::Static;
    }
    tree_.box(root).holds_absolutes = tree_.box(root).holds_fixed = true;
  }

  // @container: the nearest container among the boxes the builder is in (the flat tree: a shadow host, a slot), from their styles; the page's own answer for an
  // element that is not the one being styled or one of those (asking the page would work out every ancestor's style again, for every element).
  bool container_size(const dom::Node* element, StringView name, int32_t* width_px, int32_t* height_px) override {
    // (the element being styled is not open yet; a pseudo-element's element is, and it is the pseudo-element's container when it is one)
    const bool pseudo_of_open = open_count_ > 0 && open_[open_count_ - 1].node == element && !overflowed_;
    if (element != styling_ && !pseudo_of_open) return outer_sizes_ && outer_sizes_->container_size(element, name, width_px, height_px);
    for (uint32_t i = open_count_; i > 0; --i) {
      const Style& s = *open_[i - 1].style;
      if (s.container_type == 0) continue;
      if (!name.empty()) {
        bool named = false;
        const StringView names = sheet_.text(s.container_name);
        uint64_t at = 0;
        while (at < names.size()) {
          while (at < names.size() && names[at] == ' ') ++at;
          const uint64_t start = at;
          while (at < names.size() && names[at] != ' ') ++at;
          if (at > start && names.substr(start, at - start).equals(name)) named = true;
        }
        if (!named) continue;
      }
      if (s.width.kind == Length::Px && !s.width.has_percent()) *width_px = s.width.px100 / 100;
      if (s.height.kind == Length::Px && !s.height.has_percent()) *height_px = s.height.px100 / 100;
      return true;
    }
    return false;
  }

 private:
  // The elements whose boxes are being built, outermost first (deeper ones than kMaxOpen are not kept: their containers are looked up by the page).
  static constexpr uint32_t kMaxOpen = 256;
  struct Open {
    const dom::Node* node;
    const Style* style;
  };
  Open open_[kMaxOpen];
  uint32_t open_count_ = 0;
  const dom::Node* styling_ = nullptr;   // the element derive_style is working on
  browser::IContainerSizes* outer_sizes_ = nullptr;
  struct OpenScope {   // (n is open for as long as this lives)
    OpenScope(Builder& b, const dom::Node* n, const Style* s) : b_(b), pushed_(b.open_count_ < kMaxOpen) {
      if (pushed_) b_.open_[b_.open_count_++] = Open{n, s};
      else b_.overflowed_ = true;
    }
    ~OpenScope() {
      if (pushed_) --b_.open_count_;
    }
    Builder& b_;
    bool pushed_;
  };
  bool overflowed_ = false;

  Style derive(const Style& parent_style, const dom::Node* n) {
    const dom::Node* was = styling_;
    styling_ = overflowed_ ? nullptr : n;   // (with ancestors missing from the list, the page answers)
    Style s = browser::derive_style(parent_style, n, sheet_);
    styling_ = was;
    return s;
  }

  allocators::IAllocator& allocator() const { return tree_.allocator(); }

  // The nodes an element shows as its children: a shadow host shows its shadow tree, a slot the nodes assigned to it (or its own children).
  void effective_children(const dom::Node* container, List<const dom::Node*>* out, uint32_t depth) {
    const dom::Node* first = container->shadow ? container->shadow->first_child : container->first_child;
    for (const dom::Node* c = first; c && out->count() < 20000; c = c->next) {
      if (c->is_tag("slot") && depth < 8) {
        List<dom::Node*> assigned(allocator());
        if (dom::slot_assigned_nodes(c, &assigned) && assigned.count() > 0) {
          for (uint64_t i = 0; i < assigned.count(); ++i) failed_ |= !out->push_back(assigned[i]);
        } else {
          effective_children(c, out, depth + 1);
        }
        continue;
      }
      failed_ |= !out->push_back(c);
    }
  }

  void build_children(const dom::Node* n, const Style& style, BoxId parent, uint32_t depth) {
    List<const dom::Node*> kids(allocator());
    effective_children(n, &kids, 0);
    for (uint64_t i = 0; i < kids.count() && !failed_; ++i) build_node(kids[i], style, parent, depth);
  }

  void build_node(const dom::Node* n, const Style& parent_style, BoxId parent, uint32_t depth) {
    if (failed_) return;
    if (n->type == dom::NodeType::Text) {
      if (n->data.size() == 0) return;
      const BoxId id = tree_.create(BoxKind::Text, n->serial, parent_style.inherit());
      if (id == kNoBox) { failed_ = true; return; }
      tree_.box(id).text.assign(n->data.view());
      failed_ |= !tree_.append(parent, id);
      return;
    }
    if (!n->is_element() || makes_no_box(n)) return;
    Style s = derive(parent_style, n);
    if (s.display == Display::None) return;
    apply_table_presentation(n, parent_style, sheet_, &s);   // (<table>, <tr>, <td> ... are table boxes: TableFixup.cpp)
    OpenScope open(*this, n, &s);
    if (s.contents) {   // display: contents: no box of its own, its children are the parent's
      build_children(n, s, parent, depth);
      return;
    }
    if (depth >= options_.max_depth || tree_.count() >= options_.max_boxes) return;

    if (n->is_tag("br")) {
      const BoxId id = tree_.create(BoxKind::LineBreak, n->serial, s);
      if (id == kNoBox) { failed_ = true; return; }
      failed_ |= !tree_.append(parent, id);
      return;
    }
    if (n->is_tag("wbr")) {   // (a zero width space that breaks lines even in text that does not wrap)
      const BoxId id = tree_.create(BoxKind::Text, n->serial, s.inherit());
      if (id == kNoBox) { failed_ = true; return; }
      tree_.box(id).style.white_space = 0;
      tree_.box(id).style.pre = false;
      tree_.box(id).text.assign("\xE2\x80\x8B");
      failed_ |= !tree_.append(parent, id);
      return;
    }
    if (n->is_tag("input") && dom::input_type(n) == dom::InputType::Hidden) return;
    const uint64_t boxes = tree_.count();
    if (build_control(n, s, parent) || build_replaced(n, s, parent)) {
      if (n->is_tag("svg") && options_.objects && !failed_ && tree_.count() > boxes && tree_.box(static_cast<BoxId>(boxes)).kind == BoxKind::Replaced) build_drawing_parts(n, s, static_cast<BoxId>(boxes), depth);
      return;
    }

    const bool out_of_flow = s.position == Position::Absolute || s.position == Position::Fixed;
    const bool floated = s.float_side != Float::None && !out_of_flow;   // (a positioned box is not floated)
    BoxKind kind = BoxKind::Block;
    if (out_of_flow || floated) kind = BoxKind::Block;                      // (blockified)
    else if (s.inline_box || (n->is_tag("button") && s.display != Display::Block)) kind = BoxKind::InlineBlock;
    else if (s.display == Display::Inline) kind = BoxKind::Inline;
    const BoxId id = tree_.create(kind, n->serial, s);
    if (id == kNoBox) { failed_ = true; return; }
    Box& b = tree_.box(id);
    b.out_of_flow = out_of_flow;
    b.floated = floated;
    if (n->is_tag("button")) {
      b.center_content = true;
      give_look(&b, ControlLook::Button);
      if (kind == BoxKind::Block && b.style.width.is_auto() && !out_of_flow && !floated) b.style.width = Length::of(Length::FitContent);   // (a button does not fill its line)
    } else if (n->is_tag("fieldset")) {
      give_look(&b, ControlLook::Fieldset);
    }
    b.establishes_bfc = out_of_flow || floated || kind == BoxKind::InlineBlock || s.overflow_x != Overflow::Visible || s.overflow_y != Overflow::Visible ||
                        s.layout == Layout::Flex || s.layout == Layout::Grid || s.layout == Layout::Table || s.column_count > 0 || s.flow_root;
    failed_ |= !tree_.append(parent, id);
    read_table_attributes(n, &b);
    if (n->is_tag("hr")) {   // (the line of a rule: a box with a border and nothing in it)
      Style& hs = tree_.box(id).style;
      hs.display = Display::Block;
      tree_.box(id).kind = BoxKind::Block;
      if (hs.border_style[0] == browser::BorderStyle::None) {
        hs.border_px100[0] = hs.border_px100[2] = 100;
        hs.border_style[0] = hs.border_style[2] = browser::BorderStyle::Solid;
        hs.border_color[0] = hs.border_color[2] = 0xFF9A9A9Au;
      }
      if (hs.margin[0].px100 == 0) hs.margin[0] = hs.margin[2] = Length::px(800);
      return;
    }
    if (s.display == Display::ListItem && !s.list_none) add_marker(n, s, id);
    add_pseudo(n, s, id, PseudoElement::Before);
    build_children(n, s, id, depth + 1);
    add_pseudo(n, s, id, PseudoElement::After);
    if (n->is_tag("fieldset")) place_legend(id);
    finalize(id);
    failed_ |= !finish_table(tree_, id);
  }

  // The pieces of the page in a drawing (<foreignObject>): boxes in the one of the svg, moved to where the drawing has them.
  void build_drawing_parts(const dom::Node* svg, const Style& svg_style, BoxId drawing, uint32_t depth) {
    List<browser::DrawingPart> parts(allocator());
    if (!options_.objects->drawing_parts(svg, &parts)) [[unlikely]] {
      failed_ = true;
      return;
    }
    browser::ObjectInfo drawing_info;
    if (!parts.empty() && !options_.objects->object_info(svg, &drawing_info)) drawing_info = browser::ObjectInfo();
    for (const browser::DrawingPart& part : parts) {
      const dom::Node* n = doc_.by_serial(part.element);
      constexpr uint32_t kDeepest = 64;
      const dom::Node* chain[kDeepest];
      uint32_t count = 0;
      for (const dom::Node* p = n; p && p != svg && count < kDeepest; p = p->parent) chain[count++] = p;
      if (count == 0 || chain[count - 1]->parent != svg || depth + 1 >= options_.max_depth || tree_.count() >= options_.max_boxes) continue;
      Style s = svg_style;
      while (count > 0) s = derive(s, chain[--count]);
      if (s.display == Display::None) continue;
      OpenScope open(*this, n, &s);
      // (its place and size are the drawing's affair)
      const Length none = Length::px(0);
      s.display = Display::Block;
      s.inline_box = s.contents = false;
      if (s.layout != Layout::Flex && s.layout != Layout::Grid) s.layout = Layout::Flow;
      s.position = Position::Static;
      s.float_side = Float::None;
      for (int side = 0; side < 4; ++side) s.margin[side] = none, s.padding[side] = none, s.border_style[side] = browser::BorderStyle::None, s.border_px100[side] = 0;
      s.min_width = s.min_height = none;
      s.max_width = s.max_height = Length();
      s.transform_value = s.translate = s.rotate = s.scale = s.clip_path = s.mask_image = s.filter = browser::TextRef();
      s.opacity_x1000 = 1000;   // (the drawing draws it through its opacity, and that of the groups around it)
      s.overflow_x = s.overflow_y = part.clips ? Overflow::Hidden : Overflow::Visible;
      const auto unit = [](double v) { return static_cast<int32_t>((v < 0 ? 0 : v > 100000 ? 100000 : v) * 100 + 0.5); };
      s.width = Length::px(unit(part.width));
      s.height = Length::px(unit(part.height));
      s.sizing = browser::BoxSizing::ContentBox;
      const BoxId id = tree_.create(BoxKind::Block, n->serial, s);
      if (id == kNoBox || !tree_.append(drawing, id)) [[unlikely]] {
        failed_ = true;
        return;
      }
      Box& b = tree_.box(id);
      b.drawn = UniquePointer<Box::Drawn>::make(allocator());
      if (!b.drawn) [[unlikely]] {
        failed_ = true;
        return;
      }
      b.drawn->width = LayoutUnit::from_px100(s.width.px100);
      b.drawn->height = LayoutUnit::from_px100(s.height.px100);
      for (int i = 0; i < 6; ++i) b.drawn->natural[i] = part.matrix[i];
      b.drawn->view_width = drawing_info.width;
      b.drawn->view_height = drawing_info.height;
      b.establishes_bfc = b.holds_absolutes = b.holds_fixed = true;
      if (part.drawing_clips) tree_.box(drawing).style.overflow_x = tree_.box(drawing).style.overflow_y = Overflow::Hidden;
      add_pseudo(n, s, id, PseudoElement::Before);
      build_children(n, s, id, depth + 1);
      add_pseudo(n, s, id, PseudoElement::After);
      finalize(id);
      failed_ |= !finish_table(tree_, id);
    }
  }

  // --- form controls
  // A control looks like one until the page gives it a background or a border of its own, or takes the look away (appearance: none). What browsers' own style sheets
  // say (renderer: control_defaults) then counts as any other style.
  void give_look(Box* b, ControlLook look) {
    Style& s = b->style;
    b->look = look;
    bool round = false;
    for (const browser::CornerRadius& r : s.radius) round = round || r.h.resolve(10000) != 0;
    const bool plain = look == ControlLook::Check || look == ControlLook::Radio || look == ControlLook::Range || (!s.own_background && !s.own_border && !round);
    const bool framed = look == ControlLook::Button || look == ControlLook::Field || look == ControlLook::Area || look == ControlLook::Menu || look == ControlLook::Options;
    const bool bare = framed && s.background_argb == 0 && s.border_style[0] == browser::BorderStyle::None;   // (all: unset)
    b->native = plain && !bare && !sheet_.text(s.appearance).equals_ignore_case("none");
    if (!b->native && !s.own_background && s.background_argb != 0) s.own_background = true;
  }

  // The height of one line of text in a control, in pixels x100.
  static int32_t control_line(const Style& s) { return s.line_height_px100 >= 0 ? s.line_height_px100 : (static_cast<int32_t>(s.font_px) * 115 + 99) / 100 * 100; }

  BoxId control_text(BoxId parent, uint32_t node, StringView text) {
    const BoxId id = tree_.create(BoxKind::Text, node, tree_.box(parent).style.inherit());
    if (id == kNoBox || !tree_.box(id).text.assign(text.empty() ? StringView("\xE2\x80\x8B") : text) || !tree_.append(parent, id)) [[unlikely]] failed_ = true;   // (an empty one still has a line)
    return id;
  }

  // The box of a control that has text in it.
  BoxId control_box(const dom::Node* n, const Style& s, BoxId parent, ControlLook look) {
    const bool out_of_flow = s.position == Position::Absolute || s.position == Position::Fixed;
    const bool floated = s.float_side != Float::None && !out_of_flow;
    const bool block = s.display == Display::Block && !s.inline_box && !out_of_flow && !floated;
    const BoxId id = tree_.create(out_of_flow || floated || block ? BoxKind::Block : BoxKind::InlineBlock, n->serial, s);
    if (id == kNoBox || !tree_.append(parent, id)) [[unlikely]] {
      failed_ = true;
      return kNoBox;
    }
    Box& b = tree_.box(id);
    b.out_of_flow = out_of_flow;
    b.floated = floated;
    b.establishes_bfc = true;
    b.center_content = true;
    b.style.layout = Layout::Flow;
    give_look(&b, look);
    if (block && b.style.width.is_auto()) b.style.width = Length::of(Length::FitContent);
    return id;
  }

  // Makes the content of the control `lines` lines high if the page does not say how high it is.
  static void control_height(Style* s, int32_t content_px100) {
    if (!s->height.is_auto() || s->height.has_percent()) return;
    const int32_t edges = s->sizing == BoxSizing::BorderBox ? s->border_px100[0] + s->border_px100[2] + s->padding[0].px100 + s->padding[2].px100 : 0;
    s->height = Length::px(content_px100 + edges);
  }

  static constexpr uint32_t kHintInk = 0xFF757575u;

  // A field, button, list or text area. False for anything else (<button> is a box like others, with what is in it).
  bool build_control(const dom::Node* n, const Style& s, BoxId parent) {
    if (n->is_tag("select")) {
      build_select(n, s, parent);
      return true;
    }
    const bool area = n->is_tag("textarea");
    if (!area && !n->is_tag("input")) return false;
    const dom::InputType type = area ? dom::InputType::Text : dom::input_type(n);
    String value(allocator());
    if (dom::is_button(n)) {
      if (browser::ObjectInfo info; type == dom::InputType::Image && options_.objects && dom::has_attribute(n, "src") && options_.objects->object_info(n, &info) && info.ready) return false;   // (its picture)
      StringView label = dom::has_attribute(n, "value") ? attribute(n, "value") : type == dom::InputType::Submit ? StringView("Submit") : type == dom::InputType::Reset ? StringView("Reset") : StringView();
      if (type == dom::InputType::Image) label = dom::has_attribute(n, "alt") ? attribute(n, "alt") : StringView("Submit");
      const BoxId id = control_box(n, s, parent, type == dom::InputType::Image ? ControlLook::None : ControlLook::Button);
      if (id == kNoBox) [[unlikely]] return true;
      control_text(id, n->serial, label);
      finalize(id);
      return true;
    }
    if (type == dom::InputType::File) {
      build_file_field(n, s, parent);
      return true;
    }
    if (!area && !dom::is_text_field(type)) return false;
    const BoxId id = control_box(n, s, parent, area ? ControlLook::Area : ControlLook::Field);
    if (id == kNoBox) [[unlikely]] return true;
    Box& b = tree_.box(id);
    const int32_t em = s.font_px;
    int64_t columns = 20, rows = 2;
    if (pixel_attribute(n, area ? "cols" : "size", &columns) && columns < 1) columns = 20;
    if (area && pixel_attribute(n, "rows", &rows) && rows < 1) rows = 2;
    columns = columns > 10000 ? 10000 : columns;
    rows = rows > 10000 ? 10000 : rows;
    String shown(allocator());
    const bool date = !area && dom::is_date_type(type);
    bool ok = !date || dom::date_shown(n, &shown);
    const int32_t wide = (em * 60 + 50) / 100, usual = (em * 58 + 50) / 100;   // (a character of a font whose characters are all as wide, and one of another)
    const int32_t character = s.code ? wide : usual;
    b.has_natural_width = true;
    if (date) b.natural_width = LayoutUnit::from_px(static_cast<int32_t>(shown.size() + 3) * wide);
    else if (area) b.natural_width = LayoutUnit::from_px(static_cast<int32_t>(columns) * character + 16);
    else b.natural_width = LayoutUnit::from_px(static_cast<int32_t>(columns) * usual + em * 4 / 3);
    const auto held_in = [](browser::Overflow* way, browser::Overflow by) { *way = *way == browser::Overflow::Visible ? by : *way; };
    if (area) {
      b.center_content = false;
      held_in(&b.style.overflow_x, browser::Overflow::Auto);
      held_in(&b.style.overflow_y, browser::Overflow::Auto);
      control_height(&b.style, static_cast<int32_t>(rows) * control_line(s));
    } else {
      b.style.overflow_x = b.style.overflow_y = browser::Overflow::Hidden;
    }
    dom::get_value(n, &value);
    const bool empty = !date && value.empty();
    if (date) ok = ok && !shown.empty();
    else if (empty) ok = shown.assign(attribute(n, "placeholder"));
    else if (type == dom::InputType::Password) for (const char c : value.view()) ok = ((static_cast<uint8_t>(c) & 0xC0) == 0x80 || shown.append("\xE2\x80\xA2")) && ok;
    else ok = shown.assign(value.view());
    if (shown.size() && shown[shown.size() - 1] == '\n') ok = shown.append("\xE2\x80\x8B") && ok;   // (the line the caret is on after the last line end)
    failed_ |= !ok;
    const BoxId text = control_text(id, n->serial, shown.view());
    if (text != kNoBox && empty) {
      Style& hint = tree_.box(text).style;
      hint.color_argb = kHintInk;
      hint.color_argb_set = true;
    }
    finalize(id);
    return true;
  }

  // A file field: its button, and the names of the files.
  void build_file_field(const dom::Node* n, const Style& s, BoxId parent) {
    const BoxId id = control_box(n, s, parent, ControlLook::File);
    if (id == kNoBox) [[unlikely]] return;
    {
      Box& b = tree_.box(id);
      b.has_natural_width = true;
      b.natural_width = LayoutUnit::from_px(static_cast<int32_t>(s.font_px) * 1946 / 100);
      b.style.overflow_x = b.style.overflow_y = browser::Overflow::Hidden;
    }
    Style face = tree_.box(id).style.inherit();
    browser::button_defaults(&face, dom::is_disabled(n));
    face.inline_box = true;
    const BoxId button = tree_.create(BoxKind::InlineBlock, n->serial, face);
    if (button == kNoBox || !tree_.append(id, button)) [[unlikely]] {
      failed_ = true;
      return;
    }
    give_look(&tree_.box(button), ControlLook::Button);
    tree_.box(button).establishes_bfc = true;
    const bool several = dom::has_attribute(n, "multiple");
    control_text(button, n->serial, several ? "Choose Files" : "Choose File");
    finalize(button);
    const uint32_t count = dom::file_count(n);
    String names(allocator());
    bool ok = names.push_back(' ');
    StringView name, type, bytes;
    if (count == 0) {
      ok = names.append(several ? "No files chosen" : "No file chosen") && ok;
    } else if (count == 1 && dom::file_at(n, 0, &name, &type, &bytes)) {
      ok = names.append(name) && ok;
    } else {
      names.append_uint(count);
      ok = names.append(" files") && ok;
    }
    failed_ |= !ok;
    control_text(id, n->serial, names.view());
    finalize(id);
  }

  void build_select(const dom::Node* n, const Style& s, BoxId parent) {
    const bool list = dom::select_is_list(n);
    const BoxId id = control_box(n, s, parent, list ? ControlLook::Options : ControlLook::Menu);
    if (id == kNoBox) [[unlikely]] return;
    List<dom::Node*> options(allocator());
    dom::select_options(n, &options);
    if (!list) {
      const int32_t chosen = dom::selected_index(n);
      String widest(allocator()), label(allocator()), shown(allocator());
      bool ok = true;
      for (uint64_t i = 0; i < options.count(); ++i) {
        label.clear();
        dom::option_text(options[i], &label);
        if (chosen >= 0 && i == static_cast<uint64_t>(chosen)) ok = shown.assign(label.view()) && ok;
        ok = widest.append(label.view()) && widest.push_back('\n') && ok;
      }
      Box& b = tree_.box(id);
      b.text = util::move(widest);
      b.style.overflow_x = b.style.overflow_y = browser::Overflow::Hidden;
      const bool arrow = !sheet_.text(s.appearance).equals_ignore_case("none");
      static constexpr int32_t kRoom[4] = {100, 2000, 100, 400};   // (around the text, beside the padding; the arrow is on the right)
      for (int i = 0; i < 4; ++i)
        if (b.style.padding[i].is_px() && !b.style.padding[i].has_percent()) b.style.padding[i].px100 += i == 1 && !arrow ? 0 : kRoom[i];
      failed_ |= !ok;
      control_text(id, n->serial, shown.view());
      finalize(id);
      return;
    }
    int64_t rows = 4;
    if (pixel_attribute(n, "size", &rows) && rows < 1) rows = 4;
    Box& b = tree_.box(id);
    b.center_content = false;
    b.style.overflow_x = browser::Overflow::Hidden;
    if (b.style.overflow_y == browser::Overflow::Visible) b.style.overflow_y = browser::Overflow::Auto;
    control_height(&b.style, static_cast<int32_t>(rows > 10000 ? 10000 : rows) * (control_line(s) + 200));
    OpenScope open(*this, n, &s);
    for (const dom::Node* c = n->first_child; c && !failed_; c = c->next) {
      if (c->is_tag("option")) {
        build_option(n, c, s, id, false);
      } else if (c->is_tag("optgroup")) {
        Style group = derive(s, c);
        if (group.display == Display::None) continue;
        OpenScope inside(*this, c, &group);
        const BoxId label = tree_.create(BoxKind::Block, 0, group);
        if (label == kNoBox || !tree_.append(id, label)) [[unlikely]] {
          failed_ = true;
          return;
        }
        control_text(label, 0, attribute(c, "label"));
        finalize(label);
        for (const dom::Node* o = c->first_child; o && !failed_; o = o->next)
          if (o->is_tag("option")) build_option(n, o, group, id, true);
      }
    }
    finalize(id);
  }

  void build_option(const dom::Node* select, const dom::Node* option, const Style& around, BoxId list, bool grouped) {
    Style s = derive(around, option);
    if (s.display == Display::None || tree_.count() >= options_.max_boxes) return;
    s.display = Display::Block;
    s.layout = Layout::Flow;
    if (grouped) {
      s.padding[3].px100 += 1600;
      s.bold = false;
      s.font_weight = 400;
    }
    s.padding[1].px100 += 1200;   // (room for the scroll bar)
    if (dom::is_checked(option)) {
      const bool focused = select->form_state & dom::kFormFocused;
      s.own_background = true;
      s.background_argb = focused ? 0xFF1967D2u : 0xFFCECECEu;
      if (focused) s.color_argb = 0xFFFFFFFFu, s.color_argb_set = true;
    }
    const BoxId id = tree_.create(BoxKind::Block, option->serial, s);
    if (id == kNoBox || !tree_.append(list, id)) [[unlikely]] {
      failed_ = true;
      return;
    }
    String label(allocator());
    dom::option_text(option, &label);
    control_text(id, option->serial, label.view());
    finalize(id);
  }

  // The first <legend> of a <fieldset> stands in its top border, as wide as what is in it; the rest comes below it. (The painter leaves the border out behind it.)
  void place_legend(BoxId fieldset) {
    Box& f = tree_.box(fieldset);
    for (const BoxId child : f.children.view()) {
      Box& c = tree_.box(child);
      const dom::Node* n = c.node ? doc_.by_serial(c.node) : nullptr;
      if (!n || !n->is_tag("legend") || n->parent->serial != f.node || c.out_of_flow || c.floated || c.kind != BoxKind::Block || f.style.layout != Layout::Flow) continue;
      const bool line = f.style.border_style[0] != browser::BorderStyle::None && f.style.border_style[0] != browser::BorderStyle::Hidden;
      const int32_t border = line ? f.style.border_px100[0] : 0, padding = f.style.padding[0].has_percent() ? 0 : f.style.padding[0].px100;
      f.establishes_bfc = true;
      c.look = ControlLook::Legend;
      if (c.style.width.is_auto()) c.style.width = Length::of(Length::FitContent);
      if (c.style.margin[0].is_px()) c.style.margin[0].px100 -= border + padding;
      if (c.style.margin[2].is_px()) c.style.margin[2].px100 += padding;
      move_first(&f, child);
      return;
    }
  }
  static void move_first(Box* parent, BoxId child) {
    uint64_t at = 0;
    while (at < parent->children.count() && parent->children[at] != child) ++at;
    for (; at > 0 && at < parent->children.count(); --at) parent->children[at] = parent->children[at - 1];
    if (parent->children.count()) parent->children[0] = child;
  }

  // A picture, video, canvas, svg, iframe or form control that is drawn as a whole: a box with a size of its own and nothing inside it. False for anything else.
  bool build_replaced(const dom::Node* n, const Style& s, BoxId parent) {
    ObjectKind kind = ObjectKind::None;
    int64_t natural_w = 0, natural_h = 0;
    bool has_w = false, has_h = false, shape_only = false;
    if ((tag_in(n, {"img", "video", "audio", "canvas", "svg"}) || n->is_tag("input")) && options_.objects) {
      browser::ObjectInfo info;
      if (options_.objects->object_info(n, &info) && info.kind != ObjectKind::None && (info.ready || info.kind != ObjectKind::Image)) {
        kind = info.kind;
        natural_w = info.width;
        natural_h = info.height;
        has_w = info.width != 0;
        has_h = info.height != 0;
        shape_only = info.shape_only;
      } else if (n->is_tag("img")) {   // a picture that is not there: its alternative text, if it has some and the page gives it no size (one it does keeps its box: YouTube
        StringView alt;                 // measures its thumbnails' before it picks which picture to load)
        if (!info.pending && s.width.is_auto() && s.height.is_auto() && dom::get_attribute(n, "alt", &alt) && !alt.empty()) {
          const BoxId id = tree_.create(BoxKind::Inline, n->serial, s);
          if (id == kNoBox) { failed_ = true; return true; }
          const BoxId text = tree_.create(BoxKind::Text, 0, s.inherit());
          if (text == kNoBox) { failed_ = true; return true; }
          tree_.box(text).text.assign(alt);
          failed_ |= !tree_.append(id, text) || !tree_.append(parent, id);
          tree_.box(id).inline_content = true;
          return true;
        }
        kind = ObjectKind::Image;   // (no alternative text: the size the page gives it is kept, empty)
      }
    }
    bool is_replaced = kind != ObjectKind::None || n->is_tag("img") || n->is_tag("iframe") || n->is_tag("embed") || n->is_tag("object");
    if (n->is_tag("iframe")) {
      natural_w = 300;
      natural_h = 150;
      has_w = has_h = true;
    }
    int64_t cw = 0, ch = 0;
    ControlLook look = ControlLook::None;
    if (control_size(n, &cw, &ch, &look)) {
      is_replaced = true;
      natural_w = cw;
      natural_h = ch;
      has_w = has_h = true;
    }
    if (!is_replaced) return false;
    const bool out_of_flow = s.position == Position::Absolute || s.position == Position::Fixed;
    const bool floated = s.float_side != Float::None && !out_of_flow;   // (a positioned box is not floated)
    const BoxId id = tree_.create(BoxKind::Replaced, n->serial, s);
    if (id == kNoBox) { failed_ = true; return true; }
    Box& b = tree_.box(id);
    b.out_of_flow = out_of_flow;
    b.floated = floated;
    b.establishes_bfc = true;
    b.object_kind = static_cast<uint8_t>(kind);
    if (look != ControlLook::None) give_look(&b, look);
    b.natural_width = LayoutUnit::from_px(natural_w);
    b.natural_height = LayoutUnit::from_px(natural_h);
    b.has_natural_width = has_w;
    b.has_natural_height = has_h;
    b.fill_width = shape_only;
    // The width and height attributes say what the style does not. Both together are also the shape of a picture that is not there yet, so that the page does not
    // move when it comes (HTML: they map to `aspect-ratio: auto width / height`).
    int64_t attr_w = 0, attr_h = 0;
    const bool with_w = pixel_attribute(n, "width", &attr_w), with_h = pixel_attribute(n, "height", &attr_h);
    attr_w = attr_w > 100000 ? 100000 : attr_w, attr_h = attr_h > 100000 ? 100000 : attr_h;
    if (!b.style.width_said && b.style.width.is_auto() && with_w) b.style.width = Length::px(static_cast<int32_t>(attr_w) * 100);
    if (!b.style.height_said && b.style.height.is_auto() && with_h) b.style.height = Length::px(static_cast<int32_t>(attr_h) * 100);
    if (attr_w > 0 && attr_h > 0 && tag_in(n, {"img", "video", "canvas"}) && b.style.aspect_ratio_x1000 == 0) {
      b.style.aspect_auto = true;
      b.style.aspect_w_x1000 = static_cast<uint32_t>(attr_w) * 1000, b.style.aspect_h_x1000 = static_cast<uint32_t>(attr_h) * 1000;
      const int64_t shape = attr_w * 1000 / attr_h;
      b.style.aspect_ratio_x1000 = static_cast<uint32_t>(shape > 0 ? shape : 1);
    }
    failed_ |= !tree_.append(parent, id);
    return true;
  }

  // The bullet or number of a list item: inside the item's first line (list-style-position: inside) or out in the margin.
  void add_marker(const dom::Node* li, const Style& s, BoxId item) {
    const dom::Node* list = li->parent;
    const bool ordered = list && list->is_tag("ol");
    int64_t number = 1;
    if (ordered) {
      int64_t first = 1;
      StringView start;
      if (dom::get_attribute(list, "start", &start)) {
        uint64_t v = 0;
        if (start.trimmed().parse_uint(&v)) first = static_cast<int64_t>(v);
      }
      int64_t index = 0;
      for (const dom::Node* c = list->first_child; c && c != li; c = c->next)
        if (c->is_tag("li")) ++index;
      number = dom::has_attribute(list, "reversed") ? first - index : first + index;
    }
    String text(allocator());
    marker_text(s.list_type, ordered, number, &text);
    if (text.size() == 0) return;
    const BoxId id = tree_.create(s.list_inside ? BoxKind::Text : BoxKind::Marker, 0, s.inherit());
    if (id == kNoBox) { failed_ = true; return; }
    tree_.box(id).text.assign(text.view());
    failed_ |= !tree_.append(item, id);
  }

  // The text `content` gives a ::before or ::after: strings (CSS escapes become the characters, in UTF-8) and attr(name). Counters and quotes add nothing yet.
  static void content_text(const dom::Node* n, StringView content, String* out) {
    uint64_t i = 0;
    for (uint32_t guard = 0; i < content.size() && guard < 200; ++guard) {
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
            if (content[i] != '\n') out->push_back(content[i]);
            ++i;
            continue;
          }
          if (i < content.size() && is_space(content[i])) ++i;
          if (cp == 0 || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) cp = 0xFFFD;
          if (cp < 0x80) {
            out->push_back(static_cast<char>(cp));
          } else if (cp < 0x800) {
            out->push_back(static_cast<char>(0xC0 | (cp >> 6)));
            out->push_back(static_cast<char>(0x80 | (cp & 0x3F)));
          } else if (cp < 0x10000) {
            out->push_back(static_cast<char>(0xE0 | (cp >> 12)));
            out->push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out->push_back(static_cast<char>(0x80 | (cp & 0x3F)));
          } else {
            out->push_back(static_cast<char>(0xF0 | (cp >> 18)));
            out->push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
            out->push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out->push_back(static_cast<char>(0x80 | (cp & 0x3F)));
          }
        }
        if (i < content.size()) ++i;
        continue;
      }
      if (c == '/') break;   // (alternative text for screen readers follows)
      const uint64_t start = i;
      while (i < content.size() && !is_space(content[i]) && content[i] != '(') ++i;
      const StringView word = content.substr(start, i - start);
      if (i < content.size() && content[i] == '(') {   // a function: attr() gives the attribute's value, the others nothing here
        const uint64_t open = ++i;
        int nesting = 1;
        while (i < content.size() && nesting > 0) {
          if (content[i] == '(') ++nesting;
          else if (content[i] == ')') --nesting;
          ++i;
        }
        const StringView argument = content.substr(open, (i > open ? i - 1 : open) - open).trimmed();
        StringView value;
        if (word.equals_ignore_case("attr") && dom::get_attribute(n, argument, &value)) out->append(value);
      }
    }
  }

  // ::before and ::after: a box in the style their rules give, holding the text of `content` (a box with only padding - YouTube's thumbnails get their height so).
  void add_pseudo(const dom::Node* n, const Style& s, BoxId parent, PseudoElement which) {
    if (failed_ || tree_.count() >= options_.max_boxes || !sheet_.has_pseudo(n, which)) return;
    Style ps = s.inherit();
    sheet_.apply(n, StringView(), s, &ps, which);
    if (!ps.has_content || ps.display == Display::None || ps.contents) return;
    String text(allocator());
    content_text(n, sheet_.text(ps.content), &text);
    const bool out_of_flow = ps.position == Position::Absolute || ps.position == Position::Fixed;
    const bool floated = ps.float_side != Float::None && !out_of_flow;
    BoxKind kind = BoxKind::Block;
    if (!out_of_flow && !floated) kind = ps.inline_box ? BoxKind::InlineBlock : ps.display == Display::Inline ? BoxKind::Inline : BoxKind::Block;
    if (kind == BoxKind::Inline && text.size() == 0) return;   // (an empty inline box takes no room)
    const BoxId id = tree_.create(kind, 0, ps);
    if (id == kNoBox) { failed_ = true; return; }
    Box& b = tree_.box(id);
    b.out_of_flow = out_of_flow;
    b.floated = floated;
    b.establishes_bfc = out_of_flow || floated || kind == BoxKind::InlineBlock || ps.overflow_x != Overflow::Visible || ps.overflow_y != Overflow::Visible ||
                        ps.layout == Layout::Flex || ps.layout == Layout::Grid || ps.column_count > 0 || ps.flow_root;
    failed_ |= !tree_.append(parent, id);
    if (text.size() > 0) {
      const BoxId t = tree_.create(BoxKind::Text, 0, ps.inherit());
      if (t == kNoBox) { failed_ = true; return; }
      tree_.box(t).text.assign(text.view());
      failed_ |= !tree_.append(id, t);
    }
    finalize(id);
  }

  static bool only_collapsible_space(const Box& b) {
    if (b.kind != BoxKind::Text || b.style.pre || b.style.white_space == 2 || b.style.white_space == 3 || b.style.white_space == 5) return false;
    for (uint64_t i = 0; i < b.text.size(); ++i)
      if (!is_space(b.text[i])) return false;
    return true;
  }

  // Arranges the children of a box that has all of them: block containers hold blocks or inline content, not both.
  void finalize(BoxId id) {
    List<BoxId> table_cells(allocator());   // anonymous cells made for loose content in a table (TableFixup.cpp)
    failed_ |= !fixup_table_parts(tree_, id, &table_cells);
    for (uint64_t i = 0; i < table_cells.count(); ++i) finalize(table_cells[i]);
    // The items of a flex container are blockified (an inline, inline-block or picture child is an item of its own; a float does not apply),
    // and text becomes anonymous items, so a flex container never lays out inline content itself.
    const bool flex = (tree_.box(id).style.layout == Layout::Flex || tree_.box(id).style.layout == Layout::Grid) && tree_.box(id).kind != BoxKind::Inline;   // (and a grid container's)
    if (flex) {
      for (uint64_t i = 0; i < tree_.box(id).children.count(); ++i) {
        Box& c = tree_.box(tree_.box(id).children[i]);
        if (c.kind == BoxKind::Marker || c.kind == BoxKind::Text || c.kind == BoxKind::LineBreak || c.out_of_flow) continue;
        c.floated = false;
        if (c.kind == BoxKind::Inline || c.kind == BoxKind::InlineBlock) c.kind = BoxKind::Block;
        if (c.kind == BoxKind::Replaced) c.style.display = Display::Block;
        c.establishes_bfc = true;
      }
    }
    bool has_block = false;
    for (uint64_t i = 0; i < tree_.box(id).children.count(); ++i) {
      const Box& c = tree_.box(tree_.box(id).children[i]);
      if (c.is_block_level() && !c.out_of_flow && !c.floated) has_block = true;
    }
    Box& b = tree_.box(id);
    if (!has_block && !flex) {
      b.inline_content = true;
      return;
    }
    if (b.kind == BoxKind::Inline) b.kind = BoxKind::Block;   // (an inline with blocks inside: see the note in BoxBuilder.hpp)
    b.inline_content = false;
    List<BoxId> arranged(allocator()), run(allocator());
    auto flush_run = [&]() {
      if (run.count() == 0) return;
      bool blank = true;
      for (uint64_t i = 0; i < run.count() && blank; ++i) blank = only_collapsible_space(tree_.box(run[i]));
      if (!blank) {
        const BoxId anon = tree_.create(BoxKind::Anonymous, 0, tree_.box(id).style.inherit());
        if (anon == kNoBox) { failed_ = true; return; }
        Style& as = tree_.box(anon).style;
        as.display = Display::Block;
        as.unicode_bidi = tree_.box(id).style.unicode_bidi;   // (not inherited, but this is still the text of the box it stands in)
        tree_.box(anon).inline_content = true;
        tree_.box(anon).establishes_bfc = flex;   // (an item of a flex or grid container)
        tree_.box(anon).parent = id;
        for (uint64_t i = 0; i < run.count(); ++i) failed_ |= !tree_.append(anon, run[i]);
        failed_ |= !arranged.push_back(anon);
      }
      run.clear();
    };
    for (uint64_t i = 0; i < tree_.box(id).children.count() && !failed_; ++i) {
      const BoxId cid = tree_.box(id).children[i];
      const Box& c = tree_.box(cid);
      if (c.kind == BoxKind::Marker) {
        failed_ |= !arranged.push_back(cid);
      } else if (c.is_block_level() && !c.out_of_flow && !c.floated) {
        flush_run();
        failed_ |= !arranged.push_back(cid);
      } else if (c.out_of_flow || c.floated) {
        if (run.count() > 0) failed_ |= !run.push_back(cid);
        else failed_ |= !arranged.push_back(cid);
      } else {
        failed_ |= !run.push_back(cid);
      }
    }
    flush_run();
    Box& again = tree_.box(id);
    again.children.clear();
    for (uint64_t i = 0; i < arranged.count(); ++i) {
      failed_ |= !again.children.push_back(arranged[i]);
      tree_.box(arranged[i]).parent = id;
    }
  }

  dom::Document& doc_;
  const browser::StyleSheet& sheet_;
  const BuildOptions& options_;
  BoxTree& tree_;
  bool failed_ = false;
};

}  // namespace

bool build_box_tree(dom::Document& doc, const browser::StyleSheet& sheet, const BuildOptions& options, BoxTree* out) {
  Builder builder(doc, sheet, options, out);
  return builder.run();
}

}  // namespace layout
