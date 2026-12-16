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

#include "Document/Pdf/Reader/PdfContent.hpp"

#include "Document/Pdf/Reader/PdfText.hpp"

namespace document::pdf {

namespace {

constexpr double kTolerance = 0.15;   // pixels: how far a flattened curve may be from the real one

constexpr uint32_t operator_code(StringView s) {
  uint32_t v = 0;
  for (uint64_t i = 0; i < s.size() && i < 4; ++i) v = v << 8 | static_cast<uint8_t>(s[i]);
  return s.size() > 3 ? 0 : v;
}
constexpr uint32_t op(const char (&a)[2]) { return static_cast<uint8_t>(a[0]); }
constexpr uint32_t op(const char (&a)[3]) { return uint32_t{static_cast<uint8_t>(a[0])} << 8 | static_cast<uint8_t>(a[1]); }
constexpr uint32_t op(const char (&a)[4]) { return uint32_t{static_cast<uint8_t>(a[0])} << 16 | uint32_t{static_cast<uint8_t>(a[1])} << 8 | static_cast<uint8_t>(a[2]); }

int32_t floor_pixel(double v) {
  v = v < -1e8 ? -1e8 : v > 1e8 ? 1e8 : v;
  const int32_t i = static_cast<int32_t>(v);
  return i > v ? i - 1 : i;
}
double size_of(double v) { return v < 0 ? -v : v; }
bool usable(const Matrix& m) {
  const double d = m.determinant();
  return size_of(d) > 1e-12 && size_of(d) < 1e15 && size_of(m.dx) < 1e9 && size_of(m.dy) < 1e9;
}
bool upright(const Matrix& m) {
  const double most = m.max_scale() * 1e-4;
  return (size_of(m.m12) < most && size_of(m.m21) < most) || (size_of(m.m11) < most && size_of(m.m22) < most);
}

void bounds_of(const xps::Polygons& shape, Point* low, Point* high) {
  *low = *high = shape.points.count() ? shape.points[0] : Point();
  for (const Point& p : shape.points) {
    *low = {p.x < low->x ? p.x : low->x, p.y < low->y ? p.y : low->y};
    *high = {p.x > high->x ? p.x : high->x, p.y > high->y ? p.y : high->y};
  }
}

// The cell of a pattern, over and over.
struct TilePaint final : IPaint {
  const List<uint32_t>* pixels;
  int32_t width, height;
  Matrix from_device;   // to cells
  bool smooth;
  uint32_t at(int32_t x, int32_t y) const {
    x = x < 0 ? x + width : x >= width ? x - width : x;
    y = y < 0 ? y + height : y >= height ? y - height : y;
    return (*pixels)[static_cast<uint64_t>(y) * static_cast<uint64_t>(width) + static_cast<uint64_t>(x)];
  }
  void colors(int32_t y, int32_t x0, ArrayView<uint32_t> out) override {
    for (uint64_t i = 0; i < out.size(); ++i) {
      const Point p = from_device.apply({x0 + static_cast<double>(i) + 0.5, y + 0.5});
      const double u = (p.x - floor_pixel(p.x)) * width, v = (p.y - floor_pixel(p.y)) * height;
      if (!smooth) {
        const int32_t ix = static_cast<int32_t>(u), iy = static_cast<int32_t>(v);
        out[i] = at(ix < width ? ix : width - 1, iy < height ? iy : height - 1);
        continue;
      }
      const int32_t ix = floor_pixel(u - 0.5), iy = floor_pixel(v - 0.5);
      const uint32_t fx = static_cast<uint32_t>((u - 0.5 - ix) * 256), fy = static_cast<uint32_t>((v - 0.5 - iy) * 256);
      const uint32_t a = at(ix, iy), b = at(ix + 1, iy), c = at(ix, iy + 1), d = at(ix + 1, iy + 1);
      uint32_t r = 0;
      for (uint32_t shift = 0; shift < 32; shift += 8) {
        const uint32_t top = (a >> shift & 255) * (256 - fx) + (b >> shift & 255) * fx, bottom = (c >> shift & 255) * (256 - fx) + (d >> shift & 255) * fx;
        r |= ((top * (256 - fy) + bottom * fy + 32768) >> 16) << shift;
      }
      out[i] = r;
    }
  }
};

}  // namespace

// ---- What pages share

SharedPointer<Font> ContentCache::font(const Object& object) {
  const Object whole = file_.resolve(object);
  for (const FontEntry& e : fonts_)
    if (e.object.identity() == whole.identity()) return e.font;
  SharedPointer<Font> made = Font::load(file_, substitutes_, whole);
  if (made && whole.identity()) (void)fonts_.push_back({whole, made});
  return made;
}

ContentCache::Strike* ContentCache::strike(const Font* font, const Matrix& m) {
  const float want[4] = {static_cast<float>(m.m11), static_cast<float>(m.m12), static_cast<float>(m.m21), static_cast<float>(m.m22)};
  for (uint64_t i = strikes_.count(); i-- > 0;) {
    Strike& s = *strikes_[i];
    if (s.font == font && s.m[0] == want[0] && s.m[1] == want[1] && s.m[2] == want[2] && s.m[3] == want[3]) return &s;
  }
  if (strikes_.count() >= 256 || glyph_bytes_ > kMaxGlyphBytes) {
    strikes_.clear();
    glyph_bytes_ = 0;
  }
  UniquePointer<Strike> s = UniquePointer<Strike>::make(file_.allocator(), file_.allocator());
  if (!s) [[unlikely]] return nullptr;
  s->font = font;
  for (uint32_t i = 0; i < 4; ++i) s->m[i] = want[i];
  Strike* made = s.get();
  return strikes_.push_back(static_cast<UniquePointer<Strike>&&>(s)) ? made : nullptr;
}

void ContentCache::keep(Strike* strike, uint64_t key, const SharedPointer<Mask>& mask) {
  if (strike->glyphs.put(key, mask)) glyph_bytes_ += mask->coverage.count() + 128;
}

SharedPointer<Bitmap> ContentCache::image(const Object& object, const Dictionary* resources, uint32_t width, uint32_t height, bool* no_memory) {
  for (ImageEntry& e : images_)
    if (e.object.identity() == object.identity() && e.width == width && e.height == height) {
      e.used = ++clock_;
      return e.bitmap;
    }
  SharedPointer<Bitmap> made = load_image(file_, object, nullptr, resources, width, height, no_memory);
  if (*no_memory) return made;
  const uint64_t bytes = made ? made->pixels.count() * 4 : 0;
  while (images_.count() != 0 && (image_bytes_ + bytes > kMaxImageBytes || images_.count() >= 512)) {
    uint64_t oldest = 0;
    for (uint64_t i = 1; i < images_.count(); ++i)
      if (images_[i].used < images_[oldest].used) oldest = i;
    image_bytes_ -= images_[oldest].bitmap ? images_[oldest].bitmap->pixels.count() * 4 : 0;
    (void)images_.remove_at(oldest);
  }
  if (bytes <= kMaxImageBytes && images_.push_back({object, width, height, made, ++clock_})) image_bytes_ += bytes;
  return made;
}

// ---- Runners

ContentRunner::ContentRunner(File& file, ContentCache& cache, Canvas* canvas, ITextSink* text, IVisibility* visibility, const ICancel* cancel)
    : file_(file), cache_(cache), allocator_(file.allocator()), canvas_(canvas), text_(text), visibility_(visibility), cancel_(cancel), states_(allocator_), arguments_(allocator_), path_(allocator_),
      marks_(allocator_), actual_text_(allocator_), outline_(allocator_), shape_(allocator_) {
  if (canvas_) state_.clip.rect = canvas_->bounds();
  state_.fill.space = state_.stroke.space = ColorSpace::device(allocator_, 1);
}

Matrix ContentRunner::matrix_of(const Object& array) {
  const Array* a = array.as_array();
  if (!a || a->count() < 6) return {};
  return {file_.get(a, 0).as_number(), file_.get(a, 1).as_number(), file_.get(a, 2).as_number(), file_.get(a, 3).as_number(), file_.get(a, 4).as_number(), file_.get(a, 5).as_number()};
}

UniquePointer<ContentRunner> ContentRunner::child(const State& initial, const Object& resources, const Matrix& base) {
  UniquePointer<ContentRunner> c;
  if (depth_ >= kMaxDepth) return c;
  c = UniquePointer<ContentRunner>::make(allocator_, file_, cache_, canvas_, text_, visibility_, cancel_);
  if (!c || !c->state_.fill.space) [[unlikely]] {
    incomplete_ = true;
    c.reset();
    return c;
  }
  c->depth_ = depth_ + 1;
  c->state_ = initial;
  c->frame_.resources = resources.is_dictionary() ? resources : frame_.resources;
  c->frame_.base = base;
  c->colors_locked_ = colors_locked_;
  c->hidden_ = hidden_;
  c->in_actual_text_ = in_actual_text_;
  c->actual_text_given_ = true;   // (what surrounds the content has said it, or will with a glyph of its own)
  return c;
}

void ContentRunner::run_child(ContentRunner& c, const Object& stream) {
  ByteBuffer content(allocator_);
  if (!file_.decode(stream, &content)) [[unlikely]] {
    incomplete_ = true;
    return;
  }
  if (in_actual_text_ && !actual_text_given_) {
    c.actual_text_given_ = !c.actual_text_.assign(actual_text_.view());
    actual_text_given_ = true;
  }
  c.run(content.view(), c.frame_.resources);
  incomplete_ |= c.incomplete_;
  cancelled_ |= c.cancelled_;
}

void ContentRunner::run_page(const Object& contents, const Object& resources, const Matrix& m) {
  if (!state_.fill.space) [[unlikely]] {
    incomplete_ = true;
    return;
  }
  ByteBuffer all(allocator_);
  const Object whole = file_.resolve(contents);
  if (whole.is_stream()) {
    incomplete_ |= !file_.decode(whole, &all);
  } else if (const Array* a = whole.as_array()) {
    ByteBuffer part(allocator_);
    for (uint64_t i = 0; i < a->count(); ++i) {
      const Object stream = file_.get(a, i);
      part.clear();
      if (stream.is_stream() && (!file_.decode(stream, &part) || !all.append(part.view()) || !all.put8('\n'))) [[unlikely]] incomplete_ = true;
    }
  }
  state_.ctm = frame_.base = m;
  run(all.view(), file_.resolve(resources));
}

void ContentRunner::run_content(ConstByteView content, const Object& resources, const Matrix& m, Blend blend, double alpha) {
  if (!state_.fill.space) return;
  state_.ctm = frame_.base = m;
  state_.blend = blend;
  state_.fill_alpha = state_.stroke_alpha = alpha;
  run(content, resources);
}

void ContentRunner::run_appearance(const Object& form, const double (&rect)[4], const Matrix& m) {
  const Dictionary* d = form.as_dictionary();
  const Object box = file_.get(d, "BBox");
  const Array* b = box.as_array();
  if (!form.is_stream() || !b || b->count() < 4 || !state_.fill.space) return;
  const Matrix own = matrix_of(file_.get(d, "Matrix"));
  const double x0 = file_.get(b, 0).as_number(), y0 = file_.get(b, 1).as_number(), x1 = file_.get(b, 2).as_number(), y1 = file_.get(b, 3).as_number();
  Point low = own.apply({x0, y0}), high = low;
  for (uint32_t i = 1; i < 4; ++i) {
    const Point p = own.apply({i & 1 ? x1 : x0, i & 2 ? y1 : y0});
    low = {p.x < low.x ? p.x : low.x, p.y < low.y ? p.y : low.y};
    high = {p.x > high.x ? p.x : high.x, p.y > high.y ? p.y : high.y};
  }
  const double left = rect[0] < rect[2] ? rect[0] : rect[2], right = rect[0] + rect[2] - left, bottom = rect[1] < rect[3] ? rect[1] : rect[3], top = rect[1] + rect[3] - bottom;
  const double sx = high.x - low.x > 1e-9 ? (right - left) / (high.x - low.x) : 1, sy = high.y - low.y > 1e-9 ? (top - bottom) / (high.y - low.y) : 1;
  state_.ctm = frame_.base = Matrix{sx, 0, 0, sy, left - low.x * sx, bottom - low.y * sy}.then(m);
  draw_form(form);
}

void ContentRunner::run(ConstByteView content, const Object& resources) {
  frame_.resources = resources;
  Parser parser(allocator_, content);
  Object o;
  while (parser.next(&o, false)) {
    if (!o.is_keyword()) {
      if (arguments_.count() >= 256) (void)arguments_.remove_at(0);
      if (!arguments_.push_back(o)) [[unlikely]] {
        incomplete_ = true;
        return;
      }
      continue;
    }
    if (cancelled_ || (cancel_ && cancel_->cancelled())) {
      cancelled_ = true;
      return;
    }
    execute(o.text_view(), parser);
    arguments_.clear();
  }
  incomplete_ |= parser.failed();
}

Object ContentRunner::resource(StringView kind, StringView name) {
  const Object all = file_.get(frame_.resources.as_dictionary(), kind);
  return file_.get(all.as_dictionary(), name);
}

void ContentRunner::save() {
  if (states_.count() < kMaxStates && !states_.push_back(state_)) [[unlikely]] incomplete_ = true;
}
void ContentRunner::restore() {
  if (states_.count() == 0) return;
  state_ = static_cast<State&&>(states_[states_.count() - 1]);
  (void)states_.remove_at(states_.count() - 1);
}

// ---- Colours and the other parameters

void ContentRunner::set_space(Color* color, const Object& space) {
  color->space = ColorSpace::parse(file_, space, frame_.resources.as_dictionary());
  if (!color->space) color->space = ColorSpace::device(allocator_, 1);
  color->pattern = Object();
  if (!color->space) [[unlikely]] {
    incomplete_ = true;
    color->nothing = true;
    return;
  }
  color->space->initial(color->components);
  color->nothing = color->space->paints_nothing() || color->space->kind() == ColorSpace::Kind::Pattern;
  if (color->space->kind() != ColorSpace::Kind::Pattern) color->rgb = color->space->to_rgb(color->components);
}

void ContentRunner::set_device_color(Color* color, uint32_t components) {
  SharedPointer<ColorSpace>& space = frame_.device[components == 1 ? 0 : components == 3 ? 1 : 2];
  if (!space) {
    const Object name = Object::text(allocator_, Object::Kind::Name, StringView(components == 1 ? "DeviceGray" : components == 3 ? "DeviceRGB" : "DeviceCMYK").bytes());
    space = ColorSpace::parse(file_, name, frame_.resources.as_dictionary());
    if (!space) [[unlikely]] {
      incomplete_ = true;
      return;
    }
  }
  color->space = space;
  color->pattern = Object();
  set_color(color);
}

void ContentRunner::set_color(Color* color) {
  if (!color->space) return;
  const bool pattern = color->space->kind() == ColorSpace::Kind::Pattern;
  const ColorSpace* space = pattern ? color->space->base().get() : color->space.get();
  if (space) {
    for (uint32_t i = 0; i < space->components() && i < ColorSpace::kMaxComponents; ++i) color->components[i] = number(i);
    color->rgb = space->to_rgb(color->components);
  }
  color->nothing = color->space->paints_nothing();
  if (pattern) {
    const Object& name = argument(arguments_.count() - 1);
    color->pattern = name.is_name() ? resource("Pattern", name.text_view()) : Object();
    color->nothing = !color->pattern.is_dictionary();
  }
}

void ContentRunner::set_state(const Dictionary* d) {
  if (!d) return;
  const auto dash = [&](const Object& pattern, double phase) {
    const Array* a = pattern.as_array();
    state_.dash_count = 0;
    state_.dash_offset = phase;
    if (!a) return;
    double sum = 0;
    const uint64_t n = a->count();
    for (uint64_t i = 0; i < n && i < 32; ++i) {
      const double v = file_.get(a, i).as_number();
      state_.dashes[state_.dash_count++] = v > 0 ? v : 0;
      sum += v > 0 ? v : 0;
    }
    if (n % 2 != 0)   // an odd number goes round twice
      for (uint64_t i = 0; i < n && state_.dash_count < 32; ++i) {
        state_.dashes[state_.dash_count] = state_.dashes[i];
        ++state_.dash_count;
      }
    if (!(sum > 0)) state_.dash_count = 0;
  };
  for (const Dictionary::Entry& e : d->entries()) {
    const StringView key = e.key.text_view();
    const Object v = file_.resolve(e.value);
    if (key.equals("LW")) state_.line_width = v.as_number(1);
    else if (key.equals("LC")) state_.cap = v.as_int() == 1 ? xps::LineCap::Round : v.as_int() == 2 ? xps::LineCap::Square : xps::LineCap::Flat;
    else if (key.equals("LJ")) state_.join = v.as_int() == 1 ? xps::LineJoin::Round : v.as_int() == 2 ? xps::LineJoin::Bevel : xps::LineJoin::Miter;
    else if (key.equals("ML")) state_.miter_limit = v.as_number(10);
    else if (key.equals("D")) dash(file_.get(v.as_array(), 0), file_.get(v.as_array(), 1).as_number());
    else if (key.equals("Font")) {
      state_.font = cache_.font(file_.get(v.as_array(), 0));
      state_.font_size = file_.get(v.as_array(), 1).as_number(1);
    } else if (key.equals("BM")) state_.blend = blend_named(v.is_array() ? file_.get(v.as_array(), 0).text_view() : v.text_view());
    else if (key.equals("SMask")) set_soft_mask(v);
    else if (key.equals("CA")) state_.stroke_alpha = v.as_number(1);
    else if (key.equals("ca")) state_.fill_alpha = v.as_number(1);
  }
}

void ContentRunner::set_soft_mask(const Object& mask) {
  state_.soft_mask = nullptr;
  const Dictionary* d = mask.as_dictionary();
  if (!d || !canvas_) return;
  const Object form = file_.get(d, "G");
  const Dictionary* f = form.as_dictionary();
  if (!form.is_stream()) return;
  const bool luminosity = !file_.get(d, "S").is_name("Alpha");
  const Object group = file_.get(f, "Group");
  uint32_t backdrop = 0;
  if (luminosity) {
    const Object color = file_.get(d, "BC"), space = file_.get(group.as_dictionary(), "CS");
    const Array* a = color.as_array();
    SharedPointer<ColorSpace> s = a ? ColorSpace::parse(file_, space, frame_.resources.as_dictionary()) : SharedPointer<ColorSpace>();
    if (a && !s) s = ColorSpace::device(allocator_, a->count() == 4 ? 4 : a->count() == 3 ? 3 : 1);
    if (s) {
      double c[ColorSpace::kMaxComponents] = {};
      for (uint64_t i = 0; i < a->count() && i < ColorSpace::kMaxComponents; ++i) c[i] = file_.get(a, i).as_number();
      backdrop = s->to_rgb(c);
    }
  }
  uint8_t transfer[256];
  const SharedPointer<Function> f_transfer = file_.get(d, "TR").is_dictionary() ? Function::parse(file_, file_.get(d, "TR")) : SharedPointer<Function>();
  const bool has_transfer = f_transfer && f_transfer->inputs() == 1;
  if (has_transfer)
    for (uint32_t i = 0; i < 256; ++i) {
      const double in = i / 255.0;
      double out[Function::kMaxOutputs] = {};
      f_transfer->evaluate(&in, out);
      transfer[i] = static_cast<uint8_t>(out[0] <= 0 ? 0 : out[0] >= 1 ? 255 : out[0] * 255 + 0.5);
    }
  State inner;
  inner.ctm = matrix_of(file_.get(f, "Matrix")).then(state_.ctm);
  inner.clip.rect = state_.clip.rect;
  inner.fill.space = inner.stroke.space = ColorSpace::device(allocator_, 1);
  SharedPointer<Mask> made = SharedPointer<Mask>::make(allocator_, allocator_);
  if (!inner.fill.space || !made || !canvas_->push_group(state_.clip.rect, true, false)) [[unlikely]] {
    incomplete_ = true;
    return;
  }
  clip_box(&inner, file_.get(f, "BBox"));
  if (UniquePointer<ContentRunner> c = child(inner, file_.get(f, "Resources"), inner.ctm)) {
    c->text_ = nullptr;
    c->colors_locked_ = false;
    run_child(*c, form);
  }
  if (!canvas_->pop_mask(luminosity, backdrop, has_transfer ? ArrayView<const uint8_t>(transfer) : ArrayView<const uint8_t>(), made.get())) [[unlikely]] {
    incomplete_ = true;
    return;
  }
  state_.soft_mask = made;
}

// ---- Painting shapes

void ContentRunner::clip_box(State* state, const Object& box) {
  const Array* b = box.as_array();
  if (!b || b->count() < 4 || !canvas_) return;
  const double x0 = file_.get(b, 0).as_number(), y0 = file_.get(b, 1).as_number(), x1 = file_.get(b, 2).as_number(), y1 = file_.get(b, 3).as_number();
  const Point p[4] = {state->ctm.apply({x0, y0}), state->ctm.apply({x1, y0}), state->ctm.apply({x1, y1}), state->ctm.apply({x0, y1})};
  shape_.clear();
  if (!shape_.add_contour(p, 4) || !canvas_->clip(&state->clip, shape_, true)) [[unlikely]] incomplete_ = true;
}

SharedPointer<Shading> ContentRunner::shading_of(const Object& object) {
  const Object whole = file_.resolve(object);
  if (!whole.identity()) return {};
  if (shading_object_.identity() != whole.identity()) {
    shading_ = Shading::parse(file_, whole, frame_.resources.as_dictionary());
    shading_object_ = whole;
  }
  return shading_;
}

bool ContentRunner::clip_shading(const Shading& shading, const Matrix& m, Clip* clip) {
  Point low, high;
  if (!shading.box(&low, &high)) return true;
  const Point p[4] = {m.apply(low), m.apply({high.x, low.y}), m.apply(high), m.apply({low.x, high.y})};
  xps::Polygons box(allocator_);
  return box.add_contour(p, 4) && canvas_->clip(clip, box, true);
}

SharedPointer<Shading> ContentRunner::pattern_shading(const Color& color, Clip* clip) {
  const Dictionary* d = color.pattern.as_dictionary();
  const SharedPointer<Shading> s = shading_of(file_.get(d, "Shading"));
  if (!s) return s;
  const Matrix m = matrix_of(file_.get(d, "Matrix")).then(frame_.base);
  if (!clip_shading(*s, m, clip) || !s->prepare(file_, m, clip->rect)) [[unlikely]] {
    incomplete_ = true;
    return {};
  }
  s->use_background();
  return s;
}

void ContentRunner::paint(const xps::Polygons& shape, bool nonzero, const Color& color, double alpha) {
  if (color.nothing || hidden_ || !canvas_ || state_.clip.rect.empty()) return;
  PaintState how = painting(alpha);
  if (color.pattern.is_null()) {
    incomplete_ |= !canvas_->fill(shape, nonzero, how, color.rgb, nullptr);
    return;
  }
  if (is_shading(color)) {
    // (a mesh is drawn for the pixels that matter only)
    Point low, high;
    bounds_of(shape, &low, &high);
    how.clip.rect = how.clip.rect.intersect({floor_pixel(low.x), floor_pixel(low.y), floor_pixel(high.x) + 1, floor_pixel(high.y) + 1});
    if (how.clip.rect.empty()) return;
    if (const SharedPointer<Shading> s = pattern_shading(color, &how.clip)) incomplete_ |= !canvas_->fill(shape, nonzero, how, 0, s.get());
    return;
  }
  if (!canvas_->clip(&how.clip, shape, nonzero)) [[unlikely]] {
    incomplete_ = true;
    return;
  }
  paint_tiles(color, alpha, how.clip);
}

void ContentRunner::paint(const SharedPointer<Mask>& mask, int32_t x, int32_t y, const Color& color, double alpha) {
  if (color.nothing || hidden_ || !canvas_ || mask->rect.empty()) return;
  PaintState how = painting(alpha);
  if (color.pattern.is_null()) {
    incomplete_ |= !canvas_->fill_mask(*mask, x, y, how, color.rgb, nullptr);
    return;
  }
  how.clip.rect = how.clip.rect.intersect({x, y, x + mask->rect.x1 - mask->rect.x0, y + mask->rect.y1 - mask->rect.y0});
  if (how.clip.rect.empty()) return;
  if (is_shading(color)) {
    if (const SharedPointer<Shading> s = pattern_shading(color, &how.clip)) incomplete_ |= !canvas_->fill_mask(*mask, x, y, how, 0, s.get());
    return;
  }
  const SharedPointer<Mask> placed = SharedPointer<Mask>::make(allocator_, allocator_);
  if (!placed || !placed->reset({x, y, x + mask->rect.x1 - mask->rect.x0, y + mask->rect.y1 - mask->rect.y0}, 0)) [[unlikely]] {
    incomplete_ = true;
    return;
  }
  (void)placed->coverage.view().copy_from(ArrayView<const uint8_t>(mask->coverage.view()));
  if (!canvas_->clip(&how.clip, placed)) [[unlikely]] {
    incomplete_ = true;
    return;
  }
  paint_tiles(color, alpha, how.clip);
}

void ContentRunner::paint_tiles(const Color& color, double alpha, const Clip& clip) {
  const Object pattern = color.pattern;
  const Dictionary* d = pattern.as_dictionary();
  const Object box = file_.get(d, "BBox");
  const Array* b = box.as_array();
  if (clip.rect.empty() || !pattern.is_stream() || !b || b->count() < 4) return;
  const Matrix m = matrix_of(file_.get(d, "Matrix")).then(frame_.base);
  Matrix back;
  const double x0 = file_.get(b, 0).as_number(), y0 = file_.get(b, 1).as_number(), w = file_.get(b, 2).as_number() - x0, h = file_.get(b, 3).as_number() - y0;
  const double xs = size_of(file_.get(d, "XStep").as_number(w)), ys = size_of(file_.get(d, "YStep").as_number(h));
  if (!(w > 0 && h > 0 && xs > 1e-9 && ys > 1e-9) || !usable(m) || !m.invert(&back)) return;
  // Which cells can be seen.
  const Point c0{static_cast<double>(clip.rect.x0), static_cast<double>(clip.rect.y0)}, c1{static_cast<double>(clip.rect.x1), static_cast<double>(clip.rect.y1)};
  Point low = back.apply(c0), high = low;
  for (uint32_t i = 1; i < 4; ++i) {
    const Point p = back.apply({i & 1 ? c1.x : c0.x, i & 2 ? c1.y : c0.y});
    low = {p.x < low.x ? p.x : low.x, p.y < low.y ? p.y : low.y};
    high = {p.x > high.x ? p.x : high.x, p.y > high.y ? p.y : high.y};
  }
  const int64_t i0 = floor_pixel((low.x - x0 - w) / xs), i1 = floor_pixel((high.x - x0) / xs), j0 = floor_pixel((low.y - y0 - h) / ys), j1 = floor_pixel((high.y - y0) / ys);
  const int64_t cells = (i1 - i0 + 1) * (j1 - j0 + 1);
  if (i1 < i0 || j1 < j0) return;

  State inner;
  inner.fill = inner.stroke = color;
  inner.fill.pattern = inner.stroke.pattern = Object();
  const bool uncolored = file_.get(d, "PaintType").as_int(1) == 2;
  if (!uncolored) {
    inner.fill = inner.stroke = Color();
    inner.fill.space = inner.stroke.space = ColorSpace::device(allocator_, 1);
    if (!inner.fill.space) [[unlikely]] {
      incomplete_ = true;
      return;
    }
  }
  const Object resources = file_.get(d, "Resources");
  const auto draw = [&](Canvas* canvas, const Matrix& ctm, const Clip& limit) {
    State s = inner;
    s.ctm = ctm;
    s.clip = limit;
    Canvas* const mine = canvas_;
    canvas_ = canvas;
    clip_box(&s, box);
    if (!s.clip.rect.empty())
      if (UniquePointer<ContentRunner> c = child(s, resources, ctm)) {
        c->colors_locked_ = uncolored;
        c->text_ = nullptr;
        run_child(*c, pattern);
      }
    canvas_ = mine;
  };
  const double across = xps::xps_sqrt(m.m11 * m.m11 + m.m12 * m.m12) * xs, down = xps::xps_sqrt(m.m21 * m.m21 + m.m22 * m.m22) * ys;
  PaintState how{clip, state_.soft_mask, alpha, state_.blend};
  if (cells <= 16 || (across > 1000 && down > 1000 && cells < 1000)) {
    const bool group = alpha < 1 || state_.blend != Blend::Normal || state_.soft_mask;
    Clip limit = clip;
    if (group) {
      if (!canvas_->push_group(clip.rect, true, false)) [[unlikely]] {
        incomplete_ = true;
        return;
      }
      limit.mask = nullptr;
    }
    for (int64_t j = j0; j <= j1 && !cancelled_; ++j)
      for (int64_t i = i0; i <= i1 && !cancelled_; ++i) draw(canvas_, Matrix::translate(static_cast<double>(i) * xs, static_cast<double>(j) * ys).then(m), limit);
    if (group) incomplete_ |= !canvas_->pop_group(how);
    return;
  }
  // One cell, drawn once. What other cells reach into it with (a box bigger than the steps) is drawn too.
  const auto pixels = [](double v) { return v < 1 ? 1 : v > 2048 ? 2048 : static_cast<int32_t>(v + 0.5); };
  const int32_t cw = pixels(across), ch = pixels(down);
  UniquePointer<Canvas> cell = UniquePointer<Canvas>::make(allocator_, allocator_);
  if (!cell || !cell->begin(cw, ch, 0)) [[unlikely]] {
    incomplete_ = true;
    return;
  }
  const double over_x = w / xs, over_y = h / ys;
  const int32_t nx = over_x > 8 ? 8 : static_cast<int32_t>(over_x - 1e-6), ny = over_y > 8 ? 8 : static_cast<int32_t>(over_y - 1e-6);
  // (the cell keeps the pattern's own directions, and the paint below turns it)
  const Matrix to_cell{cw / xs, 0, 0, ch / ys, -x0 * cw / xs, -y0 * ch / ys};
  for (int32_t j = -ny; j <= 0; ++j)
    for (int32_t i = -nx; i <= 0; ++i) draw(cell.get(), Matrix::translate(i * xs, j * ys).then(to_cell), Clip{{0, 0, cw, ch}, {}});
  TilePaint paint;
  paint.pixels = &cell->pixels();
  paint.width = cw;
  paint.height = ch;
  paint.from_device = back.then(Matrix{1 / xs, 0, 0, 1 / ys, -x0 / xs, -y0 / ys});
  paint.smooth = !upright(m);
  incomplete_ |= !canvas_->fill_rect(clip.rect, how, 0, &paint);
}

void ContentRunner::paint_shading(const Object& object) {
  if (!canvas_ || hidden_ || state_.clip.rect.empty()) return;
  const SharedPointer<Shading> s = shading_of(object);
  if (!s) return;
  PaintState how = painting(state_.fill_alpha);
  if (!clip_shading(*s, state_.ctm, &how.clip) || !s->prepare(file_, state_.ctm, how.clip.rect) || !canvas_->fill_rect(how.clip.rect, how, 0, s.get())) [[unlikely]] incomplete_ = true;
}

void ContentRunner::fill_path(const xps::PathData& path, const Matrix& m, bool nonzero) {
  shape_.clear();
  if (!flatten(path, m, kTolerance, true, &shape_)) [[unlikely]] {
    incomplete_ = true;
    return;
  }
  // A rule thinner than a pixel is a line one pixel thick: spread over the two it lies between, it would hardly be seen.
  if (shape_.ends.count() == 1 && shape_.points.count() >= 2 && shape_.points.count() <= 5 && upright(m) && state_.fill.pattern.is_null() && !state_.fill.nothing && canvas_ && !hidden_) {
    Point low, high;
    bounds_of(shape_, &low, &high);
    const double w = high.x - low.x, h = high.y - low.y;
    bool box = true;
    for (const Point& p : shape_.points) box &= (p.x == low.x || p.x == high.x) && (p.y == low.y || p.y == high.y);
    if (box && (w < 1 || h < 1) && (w > 0 || h > 0)) {
      IRect r{floor_pixel(w < 1 ? (low.x + high.x) / 2 : low.x + 0.5), floor_pixel(h < 1 ? (low.y + high.y) / 2 : low.y + 0.5), floor_pixel(high.x + 0.5), floor_pixel(high.y + 0.5)};
      if (w < 1 || r.x1 <= r.x0) r.x1 = r.x0 + 1;
      if (h < 1 || r.y1 <= r.y0) r.y1 = r.y0 + 1;
      incomplete_ |= !canvas_->fill_rect(r, painting(state_.fill_alpha), state_.fill.rgb, nullptr);
      return;
    }
  }
  paint(shape_, nonzero, state_.fill, state_.fill_alpha);
}

bool ContentRunner::stroke_outline(const xps::PathData& path, const Matrix& path_to_user, xps::Polygons* out) {
  out->clear();
  const double scale = state_.ctm.max_scale();
  if (!usable(state_.ctm) || !(scale > 0)) return true;
  double wide = size_of(state_.line_width) * scale;   // in pixels; never less than one, or it would fade away
  wide = wide < 1 ? 1 : wide;
  xps::PathData own(allocator_);
  bool straight = upright(state_.ctm) && size_of(size_of(state_.ctm.determinant()) - scale * scale) < scale * scale * 1e-3 && wide < 4;
  for (const xps::PathData::Element& e : path.elements()) straight &= e.verb != xps::PathData::Verb::Cubic && e.verb != xps::PathData::Verb::Quad;
  Matrix back = state_.ctm;   // from the space it is stroked in to pixels
  double unit = scale;        // pixels of one unit there
  if (straight) {             // lines along the pixels are put on them, so that each is as dark as the next
    if (!own.append(path, path_to_user.then(state_.ctm))) [[unlikely]] return false;
    Point previous;
    bool first = true;
    for (const Point& p : own.points()) {
      straight &= first || size_of(p.x - previous.x) < 0.02 || size_of(p.y - previous.y) < 0.02;
      previous = p;
      first = false;
    }
    if (straight) {
      const double whole = floor_pixel(wide + 0.5), shift = static_cast<int32_t>(whole) % 2 != 0 ? 0.5 : 0;
      xps::PathData snapped(allocator_);
      uint64_t i = 0;
      bool ok = true;
      const auto snap = [&](Point p) { return Point{floor_pixel(p.x - shift + 0.5) + shift, floor_pixel(p.y - shift + 0.5) + shift}; };
      for (const xps::PathData::Element& e : own.elements()) {
        if (e.verb == xps::PathData::Verb::Close) ok = ok && snapped.close();
        else if (e.verb == xps::PathData::Verb::Move) ok = ok && snapped.move_to(snap(own.points()[i++]));
        else ok = ok && snapped.line_to(snap(own.points()[i++]));
      }
      own.clear();
      if (!ok || !own.append(snapped, Matrix())) [[unlikely]] return false;
      wide = whole;
      back = Matrix();
      unit = 1;
    } else {
      own.clear();
    }
  }
  if (!straight && !own.append(path, path_to_user)) [[unlikely]] return false;
  xps::Pen pen;
  pen.thickness = wide / unit;
  pen.start_cap = pen.end_cap = pen.dash_cap = state_.cap;
  pen.join = state_.join;
  pen.miter_limit = state_.miter_limit < 1 ? 1 : state_.miter_limit;
  pen.drop_long_miters = true;
  pen.only_round_dots = true;
  pen.dash_count = state_.dash_count;
  const double dash_unit = scale / wide;   // the dashes are in user space; the pen wants them in multiples of its thickness
  for (uint32_t i = 0; i < pen.dash_count; ++i) pen.dashes[i] = state_.dashes[i] * dash_unit;
  pen.dash_offset = state_.dash_offset * dash_unit;
  if (!xps::stroke_path(own, pen, kTolerance / unit, allocator_, out)) [[unlikely]] return false;
  for (Point& p : out->points) p = back.apply(p);
  return true;
}

void ContentRunner::stroke_path(const xps::PathData& path, const Matrix& path_to_user) {
  if (!canvas_ || hidden_ || state_.stroke.nothing || state_.clip.rect.empty()) return;
  xps::Polygons outline(allocator_);
  if (!stroke_outline(path, path_to_user, &outline)) [[unlikely]] {
    incomplete_ = true;
    return;
  }
  paint(outline, true, state_.stroke, state_.stroke_alpha);
}

void ContentRunner::end_path(bool fill, bool stroke, bool nonzero) {
  if (canvas_) {
    if (fill && !path_.empty() && !hidden_ && !state_.fill.nothing && !state_.clip.rect.empty()) fill_path(path_, state_.ctm, nonzero);
    if (stroke && !path_.empty()) stroke_path(path_, Matrix());
    if (clip_pending_) {
      shape_.clear();
      if (!flatten(path_, state_.ctm, kTolerance, true, &shape_) || !canvas_->clip(&state_.clip, shape_, clip_nonzero_)) [[unlikely]] incomplete_ = true;
    }
  }
  clip_pending_ = false;
  path_.clear();
}

// ---- XObjects

bool ContentRunner::blends(const Object& resources, uint32_t depth) {
  const Object states = file_.get(resources.as_dictionary(), "ExtGState");
  if (const Dictionary* all = states.as_dictionary())
    for (const Dictionary::Entry& e : all->entries()) {
      const Object state = file_.resolve(e.value), mode = file_.get(state.as_dictionary(), "BM");
      if (!mode.is_null() && blend_named(mode.is_array() ? file_.get(mode.as_array(), 0).text_view() : mode.text_view()) != Blend::Normal) return true;
    }
  if (depth == 0) return false;
  const Object objects = file_.get(resources.as_dictionary(), "XObject");
  if (const Dictionary* all = objects.as_dictionary())
    for (const Dictionary::Entry& e : all->entries()) {
      const Object o = file_.resolve(e.value);
      if (file_.get(o.as_dictionary(), "Subtype").is_name("Form") && blends(file_.get(o.as_dictionary(), "Resources"), depth - 1)) return true;
    }
  return false;
}

bool ContentRunner::needs_group(const Dictionary* group, const Object& resources) {
  if (!file_.get(group, "S").is_name("Transparency")) return false;
  if (state_.fill_alpha < 1 || state_.blend != Blend::Normal || state_.soft_mask || file_.get(group, "K").as_bool()) return true;
  return file_.get(group, "I").as_bool() && blends(resources, 2);
}

void ContentRunner::draw_form(const Object& form) {
  const Dictionary* d = form.as_dictionary();
  State inner = state_;
  inner.ctm = matrix_of(file_.get(d, "Matrix")).then(state_.ctm);
  clip_box(&inner, file_.get(d, "BBox"));
  if (canvas_ && inner.clip.rect.empty() && !text_) return;
  const Object resources = file_.get(d, "Resources"), group = file_.get(d, "Group");
  const bool grouped = canvas_ && !hidden_ && needs_group(group.as_dictionary(), resources);
  if (grouped) {
    if (!canvas_->push_group(inner.clip.rect, file_.get(group.as_dictionary(), "I").as_bool(), file_.get(group.as_dictionary(), "K").as_bool())) [[unlikely]] {
      incomplete_ = true;
      return;
    }
    inner.soft_mask = nullptr;
    inner.fill_alpha = inner.stroke_alpha = 1;
    inner.blend = Blend::Normal;
  }
  if (UniquePointer<ContentRunner> c = child(inner, resources, inner.ctm)) run_child(*c, form);
  if (grouped) incomplete_ |= !canvas_->pop_group(painting(state_.fill_alpha));
}

void ContentRunner::draw_image(const Object& object, const ConstByteView* raw) {
  if (!canvas_ || hidden_ || state_.clip.rect.empty() || !usable(state_.ctm)) return;
  // What cannot be seen need not be decoded.
  Point low = state_.ctm.apply({0, 0}), high = low;
  for (uint32_t i = 1; i < 4; ++i) {
    const Point p = state_.ctm.apply({static_cast<double>(i & 1), static_cast<double>(i >> 1)});
    low = {p.x < low.x ? p.x : low.x, p.y < low.y ? p.y : low.y};
    high = {p.x > high.x ? p.x : high.x, p.y > high.y ? p.y : high.y};
  }
  if (IRect{floor_pixel(low.x), floor_pixel(low.y), floor_pixel(high.x) + 1, floor_pixel(high.y) + 1}.intersect(state_.clip.rect).empty()) return;
  uint32_t width, height;
  size_on_device(state_.ctm, &width, &height);
  bool no_memory = false;
  const SharedPointer<Bitmap> bitmap = raw ? load_image(file_, object, raw, frame_.resources.as_dictionary(), width, height, &no_memory) : cache_.image(object, frame_.resources.as_dictionary(), width, height, &no_memory);
  incomplete_ |= no_memory;
  if (!bitmap) return;
  if (!bitmap->stencil) {
    incomplete_ |= !draw_bitmap(*canvas_, *bitmap, state_.ctm, painting(state_.fill_alpha), allocator_);
    return;
  }
  const SharedPointer<Mask> mask = SharedPointer<Mask>::make(allocator_, allocator_);
  if (!mask || !stencil_mask(*canvas_, *bitmap, state_.ctm, state_.clip, mask.get(), allocator_)) [[unlikely]] {
    incomplete_ = true;
    return;
  }
  paint(mask, mask->rect.x0, mask->rect.y0, state_.fill, state_.fill_alpha);
}

void ContentRunner::draw_xobject(const Object& object) {
  const Dictionary* d = object.as_dictionary();
  if (!object.is_stream()) return;
  const Object content = d->get("OC");
  if (!content.is_null() && visibility_ && !visibility_->visible(content)) return;
  const Object kind = file_.get(d, "Subtype");
  if (kind.is_name("Image")) draw_image(object, nullptr);
  else if (kind.is_name("Form")) draw_form(object);
}

void ContentRunner::inline_image(Parser& parser) {
  SharedPointer<Dictionary> d = SharedPointer<Dictionary>::make(allocator_, allocator_);
  if (!d) [[unlikely]] {
    incomplete_ = true;
    return;
  }
  Object key, value;
  while (parser.next(&key, false)) {
    if (key.is_keyword("ID")) break;
    if (key.is_keyword("EI")) return;
    if (!key.is_name()) continue;
    if (!parser.next(&value, false)) return;
    if (!d->set(key, value)) [[unlikely]] incomplete_ = true;
  }
  const ConstByteView all = parser.data();
  uint64_t at = parser.position();
  if (at < all.size() && is_space(all[at])) ++at;
  const Object picture = Object::dictionary(d);
  // How long the data is: as long as the samples are if they are not compressed, and otherwise until an EI that looks like the operator.
  uint64_t end = at;
  bool known = false;
  if (file_.get(d.get(), "Filter", "F").is_null()) {
    const int64_t w = file_.get(d.get(), "Width", "W").as_int(), h = file_.get(d.get(), "Height", "H").as_int();
    uint64_t bits = file_.get(d.get(), "ImageMask", "IM").as_bool() ? 1 : static_cast<uint64_t>(file_.get(d.get(), "BitsPerComponent", "BPC").as_int(8));
    if (!file_.get(d.get(), "ImageMask", "IM").as_bool()) {
      const SharedPointer<ColorSpace> space = ColorSpace::parse(file_, file_.get(d.get(), "ColorSpace", "CS"), frame_.resources.as_dictionary());
      bits *= space ? space->components() : 1;
    }
    if (w > 0 && h > 0 && w < 1 << 20 && h < 1 << 20 && bits <= 512) {
      const uint64_t size = (static_cast<uint64_t>(w) * bits + 7) / 8 * static_cast<uint64_t>(h);
      if (size <= all.size() - at) {
        uint64_t after = at + size;
        while (after < all.size() && is_space(all[after])) ++after;
        known = after + 1 < all.size() && all[after] == 'E' && all[after + 1] == 'I';
        end = at + size;
        if (known) parser.seek(after + 2);
      }
    }
  }
  if (!known) {
    const auto operator_there = [&](uint64_t i) {
      if (all[i] != 'E' || i + 1 >= all.size() || all[i + 1] != 'I' || (i + 2 < all.size() && !is_space(all[i + 2]))) return false;
      for (uint64_t k = i + 2; k < i + 12 && k < all.size(); ++k)
        if (all[k] >= 0x7F || (all[k] < 0x20 && !is_space(all[k]))) return false;
      return true;
    };
    end = at;
    while (end < all.size() && !(operator_there(end) && (end == at || is_space(all[end - 1]) || all[end - 1] == '>'))) ++end;
    parser.seek(end + 2);
  }
  const ConstByteView raw = all.subview(at, end - at);
  draw_image(picture, &raw);
}

// ---- Text

void ContentRunner::begin_text_clip() {
  if (text_clip_ || !canvas_) return;
  text_clip_ = SharedPointer<Mask>::make(allocator_, allocator_);
  if (!text_clip_ || !text_clip_->reset(state_.clip.rect, 0)) [[unlikely]] {
    text_clip_ = nullptr;
    incomplete_ = true;
  }
}

void ContentRunner::end_text() {
  if (text_clip_ && canvas_) incomplete_ |= !canvas_->clip(&state_.clip, text_clip_);
  text_clip_ = nullptr;
}

// The glyph's coverage, to be put at pixel (*x, *y). Null if it is too big to be worth keeping, or could not be made.
SharedPointer<Mask> ContentRunner::glyph_mask(const Font::Char& c, const Matrix& m, int32_t* x, int32_t* y) {
  if (m.max_scale() > 150) return {};
  ContentCache::Strike* strike = cache_.strike(state_.font.get(), m);
  if (!strike) [[unlikely]] return {};
  *x = floor_pixel(m.dx);
  *y = floor_pixel(m.dy);
  const uint32_t fx = static_cast<uint32_t>((m.dx - *x) * 4) & 3, fy = static_cast<uint32_t>((m.dy - *y) * 4) & 3;
  const uint64_t key = uint64_t{c.code} << 8 | c.bytes << 4 | fx << 2 | fy;
  SharedPointer<Mask> mask;
  if (const SharedPointer<Mask>* kept = strike->glyphs.find(key)) {
    mask = *kept;
  } else {
    (void)state_.font->outline(c, &outline_);
    shape_.clear();
    const Matrix place{m.m11, m.m12, m.m21, m.m22, fx / 4.0 + 0.125, fy / 4.0 + 0.125};
    mask = SharedPointer<Mask>::make(allocator_, allocator_);
    if (!mask || !flatten(outline_, place, kTolerance, true, &shape_)) [[unlikely]] return {};
    Point low, high;
    bounds_of(shape_, &low, &high);
    const IRect box{floor_pixel(low.x), floor_pixel(low.y), floor_pixel(high.x) + 1, floor_pixel(high.y) + 1};
    if (box.x1 - box.x0 > 2048 || box.y1 - box.y0 > 2048) return {};
    if (!mask->reset(shape_.points.count() ? box : IRect(), 0) || !canvas_->rasterize(shape_, true, mask.get())) [[unlikely]] return {};
    cache_.keep(strike, key, mask);
  }
  *x += mask->rect.x0;
  *y += mask->rect.y0;
  return mask;
}

void ContentRunner::show_glyph(const Font::Char& c, const Matrix& to_user) {
  const uint32_t mode = state_.text_mode & 3;
  const bool clips = state_.text_mode >= 4, fills = mode == 0 || mode == 2, strokes = mode == 1 || mode == 2;
  if (!canvas_ || (!clips && (hidden_ || (!fills && !strokes) || state_.clip.rect.empty()))) return;
  const Matrix to_device = to_user.then(state_.ctm);
  if (!usable(to_device)) return;
  if (fills || clips) {
    int32_t x = 0, y = 0;
    if (const SharedPointer<Mask> mask = glyph_mask(c, to_device, &x, &y)) {
      if (fills) paint(mask, x, y, state_.fill, state_.fill_alpha);
      if (!clips && !strokes) return;
    } else if (fills) {
      (void)state_.font->outline(c, &outline_);
      shape_.clear();
      if (!flatten(outline_, to_device, kTolerance, true, &shape_)) [[unlikely]] {
        incomplete_ = true;
        return;
      }
      paint(shape_, true, state_.fill, state_.fill_alpha);
    }
  }
  if (!strokes && !clips) return;
  (void)state_.font->outline(c, &outline_);
  if (strokes) stroke_path(outline_, to_user);
  if (clips) {
    begin_text_clip();
    xps::Polygons shape(allocator_);
    if (!text_clip_) return;
    if (mode == 1 ? !stroke_outline(outline_, to_user, &shape) : !flatten(outline_, to_device, kTolerance, true, &shape)) [[unlikely]] incomplete_ = true;
    incomplete_ |= !canvas_->rasterize(shape, true, text_clip_.get());
  }
}

void ContentRunner::show_type3(const Font::Char& c, const Matrix& text_to_user) {
  if (!canvas_ || hidden_ || state_.text_mode == 3 || state_.clip.rect.empty()) return;
  const double* f = state_.font->matrix();
  const Matrix m = Matrix{f[0], f[1], f[2], f[3], f[4], f[5]}.then(text_to_user).then(state_.ctm);
  if (!usable(m)) return;
  const int32_t x = floor_pixel(m.dx), y = floor_pixel(m.dy);
  const uint32_t fx = static_cast<uint32_t>((m.dx - x) * 4) & 3, fy = static_cast<uint32_t>((m.dy - y) * 4) & 3;
  const uint64_t key = uint64_t{c.code} << 4 | fx << 2 | fy;
  ContentCache::Strike* strike = cache_.strike(state_.font.get(), m);
  if (strike)
    if (const SharedPointer<Mask>* kept = strike->glyphs.find(key)) {
      const SharedPointer<Mask> mask = *kept;
      paint(mask, x + mask->rect.x0, y + mask->rect.y0, state_.fill, state_.fill_alpha);
      return;
    }
  const Object procedure = state_.font->char_procedure(c.code);
  if (!procedure.is_stream()) return;
  ByteBuffer content(allocator_);
  if (!file_.decode(procedure, &content)) [[unlikely]] {
    incomplete_ = true;
    return;
  }
  // d1 first means that the glyph is only a shape, and how big it is.
  double given[6] = {};
  uint32_t n = 0;
  bool shape_only = false;
  Parser parser(allocator_, content.view());
  Object o;
  while (parser.next(&o, false)) {
    if (o.is_number()) {
      if (n < 6) given[n++] = o.as_number();
      continue;
    }
    shape_only = o.is_keyword("d1") && n == 6;
    break;
  }
  State inner;
  inner.ctm = m;
  inner.clip = state_.clip;
  const Object resources = state_.font->resources();
  if (shape_only && strike) {
    const Matrix place{m.m11, m.m12, m.m21, m.m22, fx / 4.0 + 0.125, fy / 4.0 + 0.125};
    Point low = place.apply({given[2], given[3]}), high = low;
    for (uint32_t i = 1; i < 4; ++i) {
      const Point p = place.apply({given[i & 1 ? 4 : 2], given[i & 2 ? 5 : 3]});
      low = {p.x < low.x ? p.x : low.x, p.y < low.y ? p.y : low.y};
      high = {p.x > high.x ? p.x : high.x, p.y > high.y ? p.y : high.y};
    }
    const IRect box{floor_pixel(low.x) - 2, floor_pixel(low.y) - 2, floor_pixel(high.x) + 3, floor_pixel(high.y) + 3};
    const int32_t w = box.x1 - box.x0, h = box.y1 - box.y0;
    if (given[4] != given[2] && given[5] != given[3] && w <= 512 && h <= 512) {
      UniquePointer<Canvas> small = UniquePointer<Canvas>::make(allocator_, allocator_);
      SharedPointer<Mask> mask = SharedPointer<Mask>::make(allocator_, allocator_);
      inner.fill.space = inner.stroke.space = ColorSpace::device(allocator_, 1);
      if (!small || !mask || !inner.fill.space || !small->begin(w, h, 0) || !mask->reset(box, 0)) [[unlikely]] {
        incomplete_ = true;
        return;
      }
      inner.ctm = place.then(Matrix::translate(-box.x0, -box.y0));
      inner.clip = Clip{{0, 0, w, h}, {}};
      if (UniquePointer<ContentRunner> r = child(inner, resources, inner.ctm)) {
        r->canvas_ = small.get();
        r->text_ = nullptr;
        r->colors_locked_ = true;
        r->run(content.view(), r->frame_.resources);
        incomplete_ |= r->incomplete_;
        cancelled_ |= r->cancelled_;
      }
      for (uint64_t i = 0; i < mask->coverage.count(); ++i) mask->coverage[i] = static_cast<uint8_t>(small->pixels()[i] >> 24);
      // (a child may have emptied the strikes: what was found before is not used again)
      strike = cache_.strike(state_.font.get(), m);
      if (strike && !cancelled_) cache_.keep(strike, key, mask);
      paint(mask, x + box.x0, y + box.y0, state_.fill, state_.fill_alpha);
      return;
    }
  }
  inner = state_;
  inner.ctm = m;
  inner.stroke = inner.fill;
  inner.stroke_alpha = inner.fill_alpha;
  if (UniquePointer<ContentRunner> r = child(inner, resources, frame_.base)) {
    r->text_ = nullptr;
    r->colors_locked_ = colors_locked_ || shape_only;
    r->run(content.view(), r->frame_.resources);
    incomplete_ |= r->incomplete_;
    cancelled_ |= r->cancelled_;
  }
}

void ContentRunner::show(ConstByteView text) {
  const SharedPointer<Font> font = state_.font;
  if (!font) return;
  Font::Char c;
  String said(allocator_);
  const bool vertical = font->vertical();
  while (!cancelled_ && font->next(&text, &c)) {
    const Matrix to_user = Matrix{state_.font_size * state_.scale, 0, 0, state_.font_size, 0, state_.rise}.then(text_matrix_);
    if (text_ && hidden_ == 0) {
      said.clear();
      if (in_actual_text_) {
        if (!actual_text_given_) incomplete_ |= !said.append(actual_text_.view());
        actual_text_given_ = true;
      } else {
        incomplete_ |= !font->append_text(c, &said);
      }
      text_->character(said.view(), to_user.then(state_.ctm), c.advance, font->ascent(), font->descent(), vertical);
    }
    if (canvas_) {
      if (font->is_type3()) show_type3(c, to_user);
      else show_glyph(c, vertical ? Matrix::translate(-c.origin_x, -c.origin_y).then(to_user) : to_user);
    }
    const double extra = state_.character_space + (c.bytes == 1 && c.code == 32 ? state_.word_space : 0);
    const double tx = vertical ? 0 : (c.advance * state_.font_size + extra) * state_.scale, ty = vertical ? c.advance * state_.font_size + extra : 0;
    text_matrix_ = Matrix::translate(tx, ty).then(text_matrix_);
  }
}

// ---- Operators

void ContentRunner::execute(StringView name, Parser& parser) {
  const uint64_t n = arguments_.count();
  const auto next_line = [&](double x, double y) { text_matrix_ = line_matrix_ = Matrix::translate(x, y).then(line_matrix_); };
  bool ok = true;
  switch (operator_code(name)) {
    // Graphics state
    case op("q"): save(); break;
    case op("Q"): restore(); break;
    case op("cm"):
      if (n >= 6) state_.ctm = Matrix{number(0), number(1), number(2), number(3), number(4), number(5)}.then(state_.ctm);
      break;
    case op("w"): state_.line_width = number(0); break;
    case op("J"): state_.cap = number(0) == 1 ? xps::LineCap::Round : number(0) == 2 ? xps::LineCap::Square : xps::LineCap::Flat; break;
    case op("j"): state_.join = number(0) == 1 ? xps::LineJoin::Round : number(0) == 2 ? xps::LineJoin::Bevel : xps::LineJoin::Miter; break;
    case op("M"): state_.miter_limit = number(0); break;
    case op("d"): {
      SharedPointer<Array> pair = SharedPointer<Array>::make(allocator_, allocator_);
      SharedPointer<Dictionary> d = SharedPointer<Dictionary>::make(allocator_, allocator_);
      const Object key = Object::text(allocator_, Object::Kind::Name, StringView("D").bytes());
      if (!pair || !d || !pair->add(argument(0)) || !pair->add(argument(1)) || !d->set(key, Object::array(pair))) [[unlikely]] incomplete_ = true;
      else set_state(d.get());
      break;
    }
    case op("gs"): {
      const Object state = resource("ExtGState", argument(0).text_view());
      set_state(state.as_dictionary());
      break;
    }
    case op("ri"): case op("i"): break;   // how colours are fitted and how flat curves are: no choice to make here

    // Paths
    case op("m"): ok = path_.move_to({number(0), number(1)}); break;
    case op("l"): ok = path_.has_current() ? path_.line_to({number(0), number(1)}) : path_.move_to({number(0), number(1)}); break;
    case op("c"):
      ok = (path_.has_current() || path_.move_to({number(0), number(1)})) && path_.cubic_to({number(0), number(1)}, {number(2), number(3)}, {number(4), number(5)});
      break;
    case op("v"):
      ok = (path_.has_current() || path_.move_to({number(0), number(1)})) && path_.cubic_to(path_.current(), {number(0), number(1)}, {number(2), number(3)});
      break;
    case op("y"):
      ok = (path_.has_current() || path_.move_to({number(0), number(1)})) && path_.cubic_to({number(0), number(1)}, {number(2), number(3)}, {number(2), number(3)});
      break;
    case op("h"): ok = !path_.has_current() || path_.close(); break;
    case op("re"): {
      const double x = number(0), y = number(1), w = number(2), h = number(3);
      ok = path_.move_to({x, y}) && path_.line_to({x + w, y}) && path_.line_to({x + w, y + h}) && path_.line_to({x, y + h}) && path_.close();
      break;
    }
    case op("S"): end_path(false, true, true); break;
    case op("s"): ok = !path_.has_current() || path_.close(); end_path(false, true, true); break;
    case op("f"): case op("F"): end_path(true, false, true); break;
    case op("f*"): end_path(true, false, false); break;
    case op("B"): end_path(true, true, true); break;
    case op("B*"): end_path(true, true, false); break;
    case op("b"): ok = !path_.has_current() || path_.close(); end_path(true, true, true); break;
    case op("b*"): ok = !path_.has_current() || path_.close(); end_path(true, true, false); break;
    case op("n"): end_path(false, false, true); break;
    case op("W"): clip_pending_ = clip_nonzero_ = true; break;
    case op("W*"): clip_pending_ = true; clip_nonzero_ = false; break;

    // Colour
    case op("CS"): if (!colors_locked_) set_space(&state_.stroke, argument(0)); break;
    case op("cs"): if (!colors_locked_) set_space(&state_.fill, argument(0)); break;
    case op("SC"): case op("SCN"): if (!colors_locked_ && n != 0) set_color(&state_.stroke); break;
    case op("sc"): case op("scn"): if (!colors_locked_ && n != 0) set_color(&state_.fill); break;
    case op("G"): if (!colors_locked_) set_device_color(&state_.stroke, 1); break;
    case op("g"): if (!colors_locked_) set_device_color(&state_.fill, 1); break;
    case op("RG"): if (!colors_locked_) set_device_color(&state_.stroke, 3); break;
    case op("rg"): if (!colors_locked_) set_device_color(&state_.fill, 3); break;
    case op("K"): if (!colors_locked_) set_device_color(&state_.stroke, 4); break;
    case op("k"): if (!colors_locked_) set_device_color(&state_.fill, 4); break;
    case op("sh"): if (!colors_locked_) paint_shading(resource("Shading", argument(0).text_view())); break;

    // Objects
    case op("Do"): draw_xobject(resource("XObject", argument(0).text_view())); break;
    case op("BI"): inline_image(parser); break;

    // Text
    case op("BT"): text_matrix_ = line_matrix_ = Matrix(); break;
    case op("ET"): end_text(); break;
    case op("Tc"): state_.character_space = number(0); break;
    case op("Tw"): state_.word_space = number(0); break;
    case op("Tz"): state_.scale = number(0) / 100; break;
    case op("TL"): state_.leading = number(0); break;
    case op("Ts"): state_.rise = number(0); break;
    case op("Tr"): state_.text_mode = static_cast<uint32_t>(argument(0).as_int()) & 7; break;
    case op("Tf"): {
      const Object font = resource("Font", argument(0).text_view());
      state_.font = cache_.font(font);
      state_.font_size = number(1);
      if (!state_.font) [[unlikely]] incomplete_ = true;
      break;
    }
    case op("Td"): next_line(number(0), number(1)); break;
    case op("TD"): state_.leading = -number(1); next_line(number(0), number(1)); break;
    case op("Tm"): text_matrix_ = line_matrix_ = Matrix{number(0), number(1), number(2), number(3), number(4), number(5)}; break;
    case op("T*"): next_line(0, -state_.leading); break;
    case op("Tj"): show(argument(0).bytes()); break;
    case op("'"): next_line(0, -state_.leading); show(argument(0).bytes()); break;
    case op("\""):
      state_.word_space = number(0);
      state_.character_space = number(1);
      next_line(0, -state_.leading);
      show(argument(2).bytes());
      break;
    case op("TJ"): {
      const Object all = argument(0);
      const Array* a = all.as_array();
      for (uint64_t i = 0; a && i < a->count(); ++i) {
        const Object& item = (*a)[i];
        if (item.is_string()) show(item.bytes());
        else if (item.is_number()) {
          const double by = -item.as_number() / 1000 * state_.font_size;
          const bool vertical = state_.font && state_.font->vertical();
          text_matrix_ = Matrix::translate(vertical ? 0 : by * state_.scale, vertical ? by : 0).then(text_matrix_);
        }
      }
      break;
    }
    case op("d0"): case op("d1"): break;   // (seen to before the glyph was run)

    // Marked content
    case op("BMC"): case op("BDC"): {
      Mark mark;
      if (n >= 2) {
        const Object properties = argument(1).is_name() ? Object() : argument(1);
        const Object named_list = file_.get(frame_.resources.as_dictionary(), "Properties");
        const Object reference = argument(1).is_name() && named_list.is_dictionary() ? named_list.as_dictionary()->get(argument(1).text_view()) : Object();
        if (argument(0).is_name("OC")) mark.hides = visibility_ && !reference.is_null() && !visibility_->visible(reference);
        const Object whole = properties.is_null() ? file_.resolve(reference) : properties;
        const Object text = file_.get(whole.as_dictionary(), "ActualText");
        if (text.is_string() && !in_actual_text_ && text_) {
          mark.has_text = in_actual_text_ = true;
          actual_text_given_ = false;
          actual_text_.clear();
          incomplete_ |= !append_text_string(text.bytes(), &actual_text_);
        }
      }
      hidden_ += mark.hides;
      if (!marks_.push_back(mark)) [[unlikely]] incomplete_ = true;
      break;
    }
    case op("EMC"):
      if (marks_.count() != 0) {
        const Mark mark = marks_[marks_.count() - 1];
        (void)marks_.remove_at(marks_.count() - 1);
        hidden_ -= mark.hides;
        if (mark.has_text) in_actual_text_ = false;
      }
      break;
    default: break;   // MP, DP, BX, EX, and what a newer version or a broken program wrote
  }
  if (!ok) [[unlikely]] incomplete_ = true;
}

}  // namespace document::pdf
