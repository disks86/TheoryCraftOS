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

// What a laid out page looks like as a list of drawing operations in page coordinates (CSS pixels, the origin at the top left of the page, y down),
// in the order they are painted: backgrounds, borders, shadows, text, pictures, with the clips and opacity layers around them that overflow and
// opacity make. build_display_list() (PaintBuilder.hpp) makes it from a laid out box tree following the stacking order of CSS 2.1 appendix E;
// DisplayPainter (DisplayPainter.hpp) draws it. Every operation has the rectangle it covers, so a painter can skip what is off the screen.
// Transforms, filters, blurred shadows, clip paths and background pictures are operations too: groups (PushTransform / PushFilter) carry the
// bounds of what is inside, and the data that does not fit an Op (matrices, filter chains, shapes) lives in tables of the list.
#pragma once
#include "Dom/FrameSerial.hpp"
#include "Font/FontSet.hpp"
#include "Graphics/Graphics2D/IRenderer2D.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/SharedPointer.hpp"
#include "Utility/String.hpp"

namespace paint {

// A rectangle in whole pixels.
struct IRect {
  int32_t x = 0, y = 0, width = 0, height = 0;
  int32_t right() const { return x + width; }
  int32_t bottom() const { return y + height; }
  bool empty() const { return width <= 0 || height <= 0; }
  bool intersects(const IRect& o) const { return !empty() && !o.empty() && x < o.right() && o.x < right() && y < o.bottom() && o.y < bottom(); }
  IRect intersection(const IRect& o) const {
    const int32_t l = x > o.x ? x : o.x, t = y > o.y ? y : o.y;
    const int32_t r = right() < o.right() ? right() : o.right(), b = bottom() < o.bottom() ? bottom() : o.bottom();
    IRect out;
    out.x = l;
    out.y = t;
    out.width = r > l ? r - l : 0;
    out.height = b > t ? b - t : 0;
    return out;
  }
  bool contains(int32_t px, int32_t py) const { return px >= x && py >= y && px < right() && py < bottom(); }
};

enum class OpKind : uint8_t {
  FillRect,       // `rect` in `color` (rounded when `radii` is not all 0)
  Border,         // the border of `rect`: widths, colours and styles per side, rounded by `radii`
  Gradient,       // `rect` filled with gradient number `gradient`, rounded by `radii`
  Text,           // a run of text: see the text fields
  Object,         // a picture, video, canvas or svg of the element `node`, drawn by the object painter into `rect`
  PushClip,       // everything until the matching PopClip is clipped to `rect` (rounded by `radii`)
  PopClip,
  PushLayer,      // everything until the matching PopLayer is drawn as one group with `opacity` (0..255)
  PopLayer,
  Hit,            // nothing is drawn: the element `node` is under `rect` (what a click or the pointer finds), with the cursor it asks for
  PushTransform,  // everything until the matching PopTransform is drawn through the affine matrix `data` (page coordinates to page coordinates); `rect` bounds the content
  PopTransform,
  PushFilter,     // everything until the matching PopFilter is drawn as a group and run through the filter chain `data`; `rect` bounds the result
  PopFilter,
  PushClipPath,   // like PushClip, but to the shape `data` (its PopClip is a PopClip)
  Shadow,         // a box-shadow: the shadow `data` (blurred, clipped out under the box or inside it for an inset shadow)
  Image,          // a picture from the object painter (a url() background layer, a list marker): see ImageLayerData `data`, the url is the text of the op
  PushMask,       // like PushClip, but through the alpha of a url() picture laid out as the ImageLayerData `data` (mask-image; the url is the text of the op; its
                  // PopClip is a PopClip). A picture the object painter does not have hides everything until the PopClip.
};

// Border line styles (browser::BorderStyle's order).
enum class LineStyle : uint8_t { None, Hidden, Dotted, Dashed, Solid, Double, Groove, Ridge, Inset, Outset };

constexpr uint8_t kDecorationUnderline = 1, kDecorationStrike = 2, kDecorationOverline = 4;
enum class DecorationStyle : uint8_t { Solid, Double, Dotted, Dashed, Wavy };

// How a run of text follows the one before it (for reading the page as text).
enum class TextJoint : uint8_t {
  Break,       // on a line of its own, or in another block
  Space,       // a space is between them: the line was full, or the space is not drawn
  Same,        // nothing is
};

// A 2D affine matrix: (x, y) goes to (a x + c y + e, b x + d y + f).
struct Affine {
  double a = 1, b = 0, c = 0, d = 1, e = 0, f = 0;
  static Affine translation(double x, double y) {
    Affine m;
    m.e = x;
    m.f = y;
    return m;
  }
  double x_of(double x, double y) const { return a * x + c * y + e; }
  double y_of(double x, double y) const { return b * x + d * y + f; }
  // this after `o` (o is applied first)
  Affine operator*(const Affine& o) const {
    Affine m;
    m.a = a * o.a + c * o.b;
    m.b = b * o.a + d * o.b;
    m.c = a * o.c + c * o.d;
    m.d = b * o.c + d * o.d;
    m.e = a * o.e + c * o.f + e;
    m.f = b * o.e + d * o.f + f;
    return m;
  }
  double determinant() const { return a * d - b * c; }
  bool invert(Affine* out) const {
    const double det = determinant();
    if (!(det > 1e-12 || det < -1e-12)) return false;
    out->a = d / det;
    out->b = -b / det;
    out->c = -c / det;
    out->d = a / det;
    out->e = -(out->a * e + out->c * f);
    out->f = -(out->b * e + out->d * f);
    return true;
  }
  bool axis_aligned() const { return (b < 1e-9 && b > -1e-9) && (c < 1e-9 && c > -1e-9); }
  bool is_translation() const { return axis_aligned() && a > 1 - 1e-9 && a < 1 + 1e-9 && d > 1 - 1e-9 && d < 1 + 1e-9; }
};

// How far something is scrolled: the pixels that are off at the left and at the top.
struct ScrollOffset {
  int32_t x = 0, y = 0;
  bool operator==(const ScrollOffset&) const = default;
};

// The `data` of a PushTransform whose content is placed in the window and not on the page (position: fixed): it is drawn as far into the page as the page is scrolled.
constexpr uint32_t kWindowTransform = UINT32_MAX;

// One step of a filter chain (the filter property's functions).
struct FilterStep {
  enum Kind : uint8_t { Blur, Brightness, Contrast, Grayscale, HueRotate, Invert, Opacity, Saturate, Sepia, DropShadow };
  Kind kind = Blur;
  float amount = 0;                      // Blur: pixels; HueRotate: degrees; the others a factor (1 = 100%)
  float dx = 0, dy = 0, blur = 0;        // DropShadow: offset and blur radius in pixels
  uint32_t color = 0;                    // DropShadow: 0xAARRGGBB
};
constexpr uint32_t kMaxFilterSteps = 8;

// The boxes of an element, in page coordinates.
struct EffectBoxes {
  IRect border, padding, content;
  graphics::CornerRadii radii;   // of the border box
};

// What the <filter>, <clipPath> and <mask> elements that the style of a box names do to the box. It has all it needs in itself: a list is painted while the page goes on.
class IGroupEffect {
 public:
  IGroupEffect() = default;
  IGroupEffect(const IGroupEffect&) = delete;
  IGroupEffect& operator=(const IGroupEffect&) = delete;
  // Where something can show, in page coordinates, when the box draws in `content`.
  virtual IRect bounds(const IRect& content) const = 0;
  // Works on the picture of the box: the pixels (straight alpha, row after row) of `area` of the page. False if memory ran out.
  [[nodiscard]] virtual bool run(allocators::IAllocator& allocator, ArrayView<uint32_t> pixels, const IRect& area) const = 0;

 protected:
  ~IGroupEffect() = default;   // (not virtual: the kernel has no operator delete; a SharedPointer destroys what it was made with)
};

struct FilterData {
  SharedPointer<const IGroupEffect> effect;   // instead of the steps
  uint32_t count = 0;
  FilterStep steps[kMaxFilterSteps];
};

// A box-shadow in page coordinates. `box` is the border box (outer shadow: the shadow is cut out under it) or the padding box (inset: the shadow is
// drawn inside it); `radii` round it. The offset, spread and blur are as the property gives them.
struct ShadowData {
  IRect box;
  graphics::CornerRadii radii;
  int32_t dx = 0, dy = 0, spread = 0;
  float blur = 0;
  uint32_t color = 0;
  bool inset = false;
};

// A clip-path shape in page coordinates: a rounded rectangle (an ellipse is one) or a polygon.
constexpr uint32_t kMaxClipPoints = 32;
struct ClipShape {
  bool polygon = false, evenodd = false;
  float x = 0, y = 0, width = 0, height = 0;      // rounded rectangle
  graphics::CornerRadii radii;
  uint32_t point_count = 0;
  graphics::Vec2 points[kMaxClipPoints];
};

// A background picture layer: the url (the op's text) drawn by the object painter into tiles. All lengths are resolved but the natural size of the picture,
// which only the object painter knows.
struct ImageLayerData {
  enum SizeMode : uint8_t { Auto, Cover, Contain, Explicit };
  IRect origin;                          // the positioning area
  IRect clip;                            // where the layer shows
  SizeMode size_mode = Auto;
  float size_w = -1, size_h = -1;        // Explicit: pixels, negative for auto
  int32_t pos_x_percent_x100 = 0, pos_x_px100 = 0, pos_y_percent_x100 = 0, pos_y_px100 = 0;
  uint8_t repeat_x = 0, repeat_y = 0;    // 0 repeat, 1 space, 2 round, 3 no-repeat
  float scale = 1;                       // the size of one pixel of the picture where its own size counts (DisplayList::zoom)
};

struct Op {
  OpKind kind = OpKind::FillRect;
  uint8_t opacity = 255;                 // PushLayer
  uint8_t decorations = 0;               // Text: kDecoration* bits
  uint8_t cursor = 0;                    // Hit: a browser::Cursor
  IRect rect;                            // where it draws (Text: the content area of the run, for hit testing and culling)
  uint32_t color = 0;                    // FillRect, Text: 0xAARRGGBB
  graphics::CornerRadii radii;           // FillRect, Border, Gradient, PushClip
  uint32_t node = 0;                     // Text, Object and Hit: the serial of the element it belongs to (0: none), with the frame it is in (dom::frame_tag_of; 0: none, the
                                         // page itself). Image, PushMask: only the frame means something. PushTransform: the <iframe> whose page is in it (0: it is no frame)
  uint32_t data = 0;                     // PushTransform, PushFilter, PushClipPath, Shadow, Image, PushMask: an index into the list's table of that kind

  // Border
  uint32_t border_colors[4] = {0, 0, 0, 0};          // top, right, bottom, left
  uint16_t border_widths[4] = {0, 0, 0, 0};
  LineStyle border_styles[4] = {LineStyle::None, LineStyle::None, LineStyle::None, LineStyle::None};

  // Gradient
  uint32_t gradient = 0;                 // an index into DisplayList::gradient()

  // Text: the characters (a slice of the list's text pool), the font, and where the first glyph sits: x in 1/64 px, baseline in whole pixels
  uint32_t text_offset = 0, text_length = 0;
  uint32_t font = 0;                     // an index into DisplayList::font_spec(): fonts are described by value, so the painter can use a font set of its own
  int32_t text_x64 = 0, baseline = 0;
  int32_t letter_spacing64 = 0, word_spacing64 = 0;
  int32_t decoration_thickness = 1, decoration_offset = 0;   // underline: pixels below the baseline
  int32_t strike_offset = 0;             // line-through: pixels above the baseline (0: derived from decoration_offset)
  uint8_t decoration_style = 0;          // a DecorationStyle
  uint32_t decoration_color = 0;         // 0xAARRGGBB of the lines (0: the text colour)
  float blur = 0;                        // Text: > 0 for a text-shadow, the blur radius in pixels (the run is drawn blurred, `color` is the shadow colour)

  // Object
  uint8_t object_kind = 0;               // browser::ObjectKind
  // PushTransform: the group is what a <foreignObject> holds, which its drawing draws in its place among its shapes (1 + an index into the list's table of
  // drawing parts; 0: it is not). The painter leaves it out; the pointer still finds what is in it.
  uint32_t part = 0;

  TextJoint joint = TextJoint::Break;    // Text
  font::TextOrder order = font::TextOrder::LeftToRight;   // Text: which way the run goes; its first and last letters are joined to the runs before and after it
  bool join_before = false, join_after = false;

  // How its text is shaped: whoever draws it or looks for a place in it has to do it the same way.
  font::ShapeOptions shape_options() const {
    font::ShapeOptions options;
    options.letter_spacing = letter_spacing64;
    options.word_spacing = word_spacing64;
    options.order = order;
    options.join_before = join_before;
    options.join_after = join_after;
    return options;
  }
};

// A gradient fill ready to draw: a line (linear), an ellipse (radial) or a sweep around a point (conic) in page coordinates, and the stops. Stop offsets
// are along the line (0 at `from`, 1 at `to`), in radii (radial) or in turns (conic). Repeating gradients and gradients with colour hints are drawn
// pixel by pixel by the painter.
struct GradientData {
  enum Kind : uint8_t { Linear, Radial, Conic };
  Kind kind = Linear;
  bool repeating = false;
  graphics::Vec2 from, to;               // linear: the gradient line
  graphics::Vec2 center, radii;          // radial, conic (the centre)
  float start_angle = 0;                 // conic: radians clockwise from the top
  uint32_t stop_count = 0;
  graphics::GradientStop stops[graphics::kMaxGradientStops];
  float hints[graphics::kMaxGradientStops];   // the colour hint after stop i as a fraction 0..1 of the way to stop i+1 (negative: none)
  GradientData() {
    for (float& h : hints) h = -1.0f;
  }
};

// A font as the style asked for it (what FontSet::match() takes), with the family list kept here.
struct FontSpec {
  explicit FontSpec(allocators::IAllocator& allocator) : families(allocator), features(allocator), variations(allocator) {}
  String families, features, variations;
  uint16_t weight = 400;
  font::FontStyle style = font::FontStyle::Normal;
  uint16_t stretch = 100;
  font::Fixed size = 16 * font::kFixedOne;
  font::GenericFamily default_generic = font::GenericFamily::Serif;
  font::FontKerning kerning = font::FontKerning::Auto;
  bool optical_sizing = true;
  int16_t slant = 14;
  uint32_t variant = 0;
  uint16_t scope = 0;   // the page whose web fonts it can be (dom::frame_tag_of the serials of its elements)

  font::FontQuery query() const {
    font::FontQuery q;
    q.families = families.view();
    q.weight = weight;
    q.style = style;
    q.stretch = stretch;
    q.size = size;
    q.default_generic = default_generic;
    q.scope = scope;
    q.features = features.view();
    q.variations = variations.view();
    q.kerning = kerning;
    q.optical_sizing = optical_sizing;
    q.slant = slant;
    q.variant = variant;
    return q;
  }
  [[nodiscard]] bool assign(const font::FontQuery& q) {
    weight = q.weight;
    style = q.style;
    stretch = q.stretch;
    size = q.size;
    default_generic = q.default_generic;
    scope = q.scope;
    kerning = q.kerning;
    optical_sizing = q.optical_sizing;
    slant = q.slant;
    variant = q.variant;
    return families.assign(q.families) && features.assign(q.features) && variations.assign(q.variations);
  }
  bool is(const font::FontQuery& q) const {
    return weight == q.weight && style == q.style && stretch == q.stretch && size == q.size && default_generic == q.default_generic && scope == q.scope && kerning == q.kerning &&
           optical_sizing == q.optical_sizing && slant == q.slant && variant == q.variant && families.view().equals(q.families) && features.view().equals(q.features) &&
           variations.view().equals(q.variations);
  }
};

// What a <foreignObject> holds, as the list has it: the group of operations of the PushTransform whose `part` names this, and the box of the element in page
// coordinates before the drawing's transform (its corner is the corner of the picture of it).
struct DrawingPartPlace {
  uint32_t node = 0;   // the serial of the <foreignObject>
  IRect box;
  bool clips = true;   // what goes past the box is cut off (overflow)
  double natural[6] = {1, 0, 0, 1, 0, 0};   // takes its box (origin at the top left corner) to its drawing at the natural size ...
  double view_width = 0, view_height = 0;   // ... which is this large: only what falls in it can be seen (0: not known)
};

class DisplayList {
 public:
  explicit DisplayList(allocators::IAllocator& allocator) : allocator_(allocator), ops_(allocator), text_(allocator), gradients_(allocator), fonts_(allocator), transforms_(allocator), filters_(allocator),
        shadows_(allocator), shapes_(allocator), images_(allocator), parts_(allocator) {}
  DisplayList(const DisplayList&) = delete;
  DisplayList& operator=(const DisplayList&) = delete;

  void clear() {
    ops_.clear();
    text_.clear();
    gradients_.clear();
    fonts_.clear();
    transforms_.clear();
    filters_.clear();
    shadows_.clear();
    shapes_.clear();
    images_.clear();
    parts_.clear();
    width_ = height_ = left_ = 0;
    background_ = 0;
  }

  uint64_t count() const { return ops_.count(); }
  const Op& op(uint64_t index) const { return ops_[index]; }
  StringView text(const Op& op) const { return text_.view().substr(op.text_offset, op.text_length); }
  const GradientData& gradient(uint32_t index) const { return gradients_[index]; }
  uint64_t gradient_count() const { return gradients_.count(); }
  // The matrix of a PushTransform. `window`: how far the page is scrolled (in the pixels of the list), which is where kWindowTransform puts its content.
  Affine transform(uint32_t index, ScrollOffset window) const { return index == kWindowTransform ? Affine::translation(window.x, window.y) : transforms_[index]; }
  const FilterData& filter(uint32_t index) const { return filters_[index]; }
  FilterData& mutable_filter(uint32_t index) { return filters_[index]; }
  const ShadowData& shadow(uint32_t index) const { return shadows_[index]; }
  const ClipShape& shape(uint32_t index) const { return shapes_[index]; }
  const ImageLayerData& image(uint32_t index) const { return images_[index]; }

  // The builder patches the bounds of a group once it knows what is in it.
  Op& mutable_op(uint64_t index) { return ops_[index]; }
  // The index of the Pop that closes the Push at `begin` (count() if the list is not balanced).
  uint64_t group_end(uint64_t begin) const {
    uint64_t depth = 0;
    for (uint64_t i = begin; i < ops_.count(); ++i) {
      const OpKind k = ops_[i].kind;
      if (k == OpKind::PushClip || k == OpKind::PushLayer || k == OpKind::PushTransform || k == OpKind::PushFilter || k == OpKind::PushClipPath || k == OpKind::PushMask) {
        ++depth;
      } else if (k == OpKind::PopClip || k == OpKind::PopLayer || k == OpKind::PopTransform || k == OpKind::PopFilter) {
        if (depth <= 1) return i;
        --depth;
      }
    }
    return ops_.count();
  }

  // The size of the page's content in pixels and the colour of the page's canvas (0: none given).
  int32_t width() const { return width_; }
  int32_t height() const { return height_; }
  uint32_t background() const { return background_; }
  // Where the content starts: 0, or less for a page from right to left with something past its left edge. The width counts from 0.
  int32_t left() const { return left_; }
  void set_extent(int32_t width, int32_t height, int32_t left = 0) {
    width_ = width;
    height_ = height;
    left_ = left < 0 ? left : 0;
  }
  void set_background(uint32_t color) { background_ = color; }

  // Makes everything `percent` / 100 times as large (100: nothing changes): the page is drawn with letters of that size, not as a blown up picture.
  void zoom(uint32_t percent);

  uint64_t font_count() const { return fonts_.count(); }
  const FontSpec& font_spec(uint32_t index) const { return fonts_[index]; }
  // The index of the font `query` describes (added if the list does not have it yet); false if memory ran out.
  bool add_font(const font::FontQuery& query, uint32_t* index) {
    // (the fonts of a page are few: look at the last ones first, where a repeat usually is)
    for (uint64_t i = fonts_.count(); i > 0 && fonts_.count() - i < 16; --i) {
      if (fonts_[i - 1].is(query)) {
        *index = static_cast<uint32_t>(i - 1);
        return true;
      }
    }
    FontSpec spec(allocator_);
    if (!spec.assign(query)) [[unlikely]] return false;
    *index = static_cast<uint32_t>(fonts_.count());
    return fonts_.push_back(util::move(spec));
  }

  // Appending (false if memory ran out).
  bool add(const Op& op) { return ops_.push_back(op); }
  // Keeps `characters` in the text pool and returns where (for Op::text_offset); false if memory ran out.
  bool add_text(StringView characters, uint32_t* offset) {
    *offset = static_cast<uint32_t>(text_.size());
    return text_.append(characters);
  }
  bool add_gradient(const GradientData& g, uint32_t* index) {
    *index = static_cast<uint32_t>(gradients_.count());
    return gradients_.push_back(g);
  }
  bool add_transform(const Affine& m, uint32_t* index) {
    *index = static_cast<uint32_t>(transforms_.count());
    return transforms_.push_back(m);
  }
  bool add_filter(const FilterData& f, uint32_t* index) {
    *index = static_cast<uint32_t>(filters_.count());
    return filters_.push_back(f);
  }
  bool add_shadow(const ShadowData& sh, uint32_t* index) {
    *index = static_cast<uint32_t>(shadows_.count());
    return shadows_.push_back(sh);
  }
  bool add_shape(const ClipShape& shape, uint32_t* index) {
    *index = static_cast<uint32_t>(shapes_.count());
    return shapes_.push_back(shape);
  }
  bool add_part(const DrawingPartPlace& place, uint32_t* index) {
    *index = static_cast<uint32_t>(parts_.count());
    return parts_.push_back(place);
  }
  ArrayView<const DrawingPartPlace> parts() const { return parts_.view(); }
  bool add_image(const ImageLayerData& image, uint32_t* index) {
    *index = static_cast<uint32_t>(images_.count());
    return images_.push_back(image);
  }

  // Appends the entries of `other`, the page of a frame of this one. `node_of` gives the number an element of it has in this list (never 0 for one that is not);
  // the tag in that also tells its fonts and its pictures from this page's. What is fixed to the window of that page goes where it is while it is
  // scrolled to `at`. False if memory ran out.
  template <class NodeOf>
  [[nodiscard]] bool append(const DisplayList& other, ScrollOffset at, NodeOf&& node_of) {
    if (other.text_.size() > UINT32_MAX - text_.size()) [[unlikely]] return false;
    const uint32_t texts = static_cast<uint32_t>(text_.size()), gradients = static_cast<uint32_t>(gradients_.count()), transforms = static_cast<uint32_t>(transforms_.count()),
                   filters = static_cast<uint32_t>(filters_.count()), shadows = static_cast<uint32_t>(shadows_.count()), shapes = static_cast<uint32_t>(shapes_.count()),
                   images = static_cast<uint32_t>(images_.count()), parts = static_cast<uint32_t>(parts_.count());
    bool ok = text_.append(other.text_.view());
    List<uint32_t> fonts(allocator_);
    for (const FontSpec& f : other.fonts_) {
      font::FontQuery q = f.query();
      q.scope = static_cast<uint16_t>(dom::frame_tag_of(node_of(dom::framed_serial(f.scope, 1))));
      uint32_t index = 0;
      ok = ok && add_font(q, &index) && fonts.push_back(index);
    }
    ok = ok && append_all(gradients_, other.gradients_) && append_all(transforms_, other.transforms_) && append_all(filters_, other.filters_) && append_all(shadows_, other.shadows_) &&
         append_all(shapes_, other.shapes_) && append_all(images_, other.images_);
    for (const DrawingPartPlace& place : other.parts_) {
      DrawingPartPlace moved = place;
      moved.node = node_of(place.node);
      ok = ok && parts_.push_back(moved);
    }
    uint32_t window = 0;
    if (!ok || !add_transform(Affine::translation(at.x, at.y), &window)) [[unlikely]] return false;
    for (const Op& from : other.ops_) {
      Op op = from;
      op.text_offset += texts;
      op.gradient += gradients;
      op.font = op.font < fonts.count() ? fonts[op.font] : 0;
      if (op.node) op.node = node_of(op.node);
      switch (op.kind) {
        case OpKind::PushTransform:
          op.data = op.data == kWindowTransform ? window : op.data + transforms;
          if (op.part) op.part += parts;
          break;
        case OpKind::PushFilter: op.data += filters; break;
        case OpKind::PushClipPath: op.data += shapes; break;
        case OpKind::Shadow: op.data += shadows; break;
        case OpKind::Image:
        case OpKind::PushMask:
          op.data += images;
          if (!from.node) op.node = node_of(1);   // (whose picture it is)
          break;
        default: break;
      }
      if (!ops_.push_back(op)) [[unlikely]] return false;
    }
    return true;
  }

 private:
  template <class T>
  [[nodiscard]] static bool append_all(List<T>& to, const List<T>& from) {
    for (const T& each : from)
      if (!to.push_back(each)) [[unlikely]] return false;
    return true;
  }

  allocators::IAllocator& allocator_;
  List<Op> ops_;
  String text_;
  List<GradientData> gradients_;
  List<FontSpec> fonts_;
  List<Affine> transforms_;
  List<FilterData> filters_;
  List<ShadowData> shadows_;
  List<ClipShape> shapes_;
  List<ImageLayerData> images_;
  List<DrawingPartPlace> parts_;
  int32_t width_ = 0, height_ = 0, left_ = 0;
  uint32_t background_ = 0;
};

}  // namespace paint
