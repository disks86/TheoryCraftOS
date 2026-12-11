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

#include "Document/Xps/XpsRenderer.hpp"
#include "Document/Xps/XpsImage.hpp"
#include "Font/TrueType.hpp"
#include "Media/Image.hpp"
#include "Media/ImageCodecs.hpp"
#include "Utility/AllocatedView.hpp"

namespace document::xps {

namespace {

constexpr StringView kUnderstood[] = {kNsXps, kNsOxps, kNsXpsKey, kNsOxpsKey};

double clamp01(double v) { return !(v > 0) ? 0 : v > 1 ? 1 : v; }
int32_t floor_i(double v) {
  v = v < -2.0e9 ? -2.0e9 : v > 2.0e9 ? 2.0e9 : v;
  const int32_t i = static_cast<int32_t>(v);
  return static_cast<double>(i) > v ? i - 1 : i;
}
uint32_t div255(uint32_t v) {
  v += 128;
  return (v + (v >> 8)) >> 8;
}
// Premultiplied `src` scaled by k / 255.
uint32_t scale_px(uint32_t src, uint32_t k) {
  if (k >= 255) return src;
  const uint32_t rb = (src & 0x00FF00FFu) * k + 0x00800080u, ag = ((src >> 8) & 0x00FF00FFu) * k + 0x00800080u;
  return (((rb + ((rb >> 8) & 0x00FF00FFu)) >> 8) & 0x00FF00FFu) | ((ag + ((ag >> 8) & 0x00FF00FFu)) & 0xFF00FF00u);
}
// Premultiplied source over destination.
uint32_t over(uint32_t src, uint32_t dst) {
  const uint32_t inv = 255 - (src >> 24);
  if (inv == 0) return src;
  return src + scale_px(dst, inv);
}
uint32_t premultiply(uint32_t argb) {
  const uint32_t a = argb >> 24;
  if (a == 255) return argb;
  return (argb & 0xFF000000u) | (scale_px(argb | 0xFF000000u, a) & 0x00FFFFFFu);
}

bool is_property(StringView local) { return local.contains('.'); }

bool parse_bool(StringView v, bool* out) {
  v = v.trimmed();
  if (v.equals("true")) *out = true;
  else if (v.equals("false")) *out = false;
  else return false;
  return true;
}

bool parse_double(StringView v, double* out) {
  if (!parse_number(&v, out)) return false;
  return v.trimmed().empty();
}

bool parse_rect(StringView v, RectD* out) {
  double r[4];
  for (double& d : r)
    if (!parse_number(&v, &d)) return false;
  if (!v.trimmed().empty()) return false;
  *out = RectD{r[0], r[1], r[2], r[3]};
  return true;
}

// "{StaticResource key}" -> key.
bool static_resource(StringView v, StringView* key) {
  v = v.trimmed();
  if (!v.starts_with('{') || !v.ends_with('}')) return false;
  v = v.substr(1, v.size() - 2).trimmed();
  if (!v.starts_with("StaticResource ")) return false;
  *key = v.substr(15).trimmed();
  return !key->empty();
}

}  // namespace

// ---- The document's shared things -----------------------------------------------------------------------------------------------

struct XpsDocument::Font {
  explicit Font(allocators::IAllocator& a) : key(a), data(a), face(a) {}
  String key;
  ByteBuffer data;
  font::TrueTypeFont face;
  Status status = Status::Ok;
};

struct XpsDocument::Picture {
  explicit Picture(allocators::IAllocator& a) : key(a), image(a) {}
  String key;
  media::Image image;
  double dpi_x = 96, dpi_y = 96;
  Status status = Status::Ok;
  uint64_t bytes = 0;
};

struct XpsDocument::Profile {
  explicit Profile(allocators::IAllocator& a) : key(a), icc(a) {}
  String key;
  IccProfile icc;
  bool ok = false;
};

XpsDocument::XpsDocument(allocators::IAllocator& allocator)
    : allocator_(allocator), package_(allocator), fonts_(allocator), pictures_(allocator), profiles_(allocator) {}
XpsDocument::~XpsDocument() = default;

Status XpsDocument::open(ConstByteView bytes) { return package_.open(bytes); }

Status XpsDocument::job_ticket(PrintTicket* out) const {
  *out = PrintTicket();
  if (package_.job_ticket().empty()) return Status::Ok;
  ByteBuffer bytes(allocator_);
  Status s = package_.read_part(package_.job_ticket(), &bytes);
  if (s != Status::Ok) [[unlikely]] return s;
  return read_print_ticket(allocator_, bytes.view(), out);
}

Status XpsDocument::print_ticket(uint32_t page, PrintTicket* out) const {
  if (page >= page_count()) [[unlikely]] return Status::BadArgument;
  Status s = job_ticket(out);
  if (s != Status::Ok) [[unlikely]] return s;
  const PageInfo& info = package_.pages()[page];
  const StringView tickets[2] = {package_.documents()[info.document].ticket.view(), info.ticket.view()};
  for (const StringView t : tickets) {
    if (t.empty()) continue;
    ByteBuffer bytes(allocator_);
    s = package_.read_part(t, &bytes);
    if (s != Status::Ok) [[unlikely]] return s;
    s = read_print_ticket(allocator_, bytes.view(), out);
    if (s != Status::Ok) [[unlikely]] return s;
  }
  return Status::Ok;
}

Status XpsDocument::font(StringView part, const font::TrueTypeFont** out) {
  String key(allocator_), fragment(allocator_);
  if (!normalize_part_name(part, &key)) [[unlikely]] return Status::OutOfMemory;
  for (const UniquePointer<Font>& f : fonts_) {
    if (f->key.view().equals(key.view())) {
      *out = &f->face;
      return f->status;
    }
  }
  if (fonts_.count() >= kMaxFonts) [[unlikely]] return Status::TooLarge;
  UniquePointer<Font> f = UniquePointer<Font>::make(allocator_, allocator_);
  if (!f || !f->key.assign(key.view())) [[unlikely]] return Status::OutOfMemory;
  f->status = package_.read_part(part, &f->data);
  if (f->status == Status::Ok) {
    String type(allocator_);
    if (!package_.content_type(part, &type)) [[unlikely]] return Status::OutOfMemory;
    const bool obfuscated = type.view().equals("application/vnd.ms-package.obfuscated-opentype") || key.view().ends_with(".odttf");
    if (obfuscated && !deobfuscate_font(part, f->data.writable_view())) f->status = Status::Damaged;
  }
  if (f->status == Status::Ok) {
    const ConstByteView d = f->data.view();
    if (d.size() >= 4 && d[0] == 'O' && d[1] == 'T' && d[2] == 'T' && d[3] == 'O') f->status = Status::UnsupportedFont;
    else if (!f->face.parse(d, 0)) f->status = Status::Damaged;
  }
  *out = &f->face;
  const Status s = f->status;
  if (!fonts_.push_back(static_cast<UniquePointer<Font>&&>(f))) [[unlikely]] return Status::OutOfMemory;
  return s;
}

void XpsDocument::drop_pictures() {
  pictures_.clear();
  picture_bytes_ = 0;
}

Status XpsDocument::picture(StringView reference, const Picture** out) {
  // "{ColorConvertedBitmap image profile}": the image's colours are in the profile's space.
  StringView image_part = reference, profile_part;
  StringView r = reference.trimmed();
  if (r.starts_with('{') && r.ends_with('}')) {
    r = r.substr(1, r.size() - 2).trimmed();
    if (!r.starts_with("ColorConvertedBitmap ")) [[unlikely]] return Status::Damaged;
    r = r.substr(21).trimmed();
    const uint64_t sp = r.find(' ');
    if (sp == StringView::npos) [[unlikely]] return Status::Damaged;
    image_part = r.first(sp);
    profile_part = r.substr(sp + 1).trimmed();
  }
  String key(allocator_);
  if (!normalize_part_name(image_part, &key) || !key.append("|") || !key.append(profile_part)) [[unlikely]] return Status::OutOfMemory;
  for (const UniquePointer<Picture>& p : pictures_) {
    if (p->key.view().equals(key.view())) {
      *out = p.get();
      return p->status;
    }
  }
  if (picture_bytes_ > kMaxCachedImageBytes) drop_pictures();
  UniquePointer<Picture> p = UniquePointer<Picture>::make(allocator_, allocator_);
  if (!p || !p->key.assign(key.view())) [[unlikely]] return Status::OutOfMemory;
  ByteBuffer bytes(allocator_);
  p->status = package_.read_part(image_part, &bytes);
  if (p->status == Status::Ok) {
    String type(allocator_);
    if (!package_.content_type(image_part, &type)) [[unlikely]] return Status::OutOfMemory;
    p->status = decode_xps_image(bytes.view(), type.view(), &p->image, &p->dpi_x, &p->dpi_y);
  }
  if (p->status == Status::Ok && !profile_part.empty()) {
    const IccProfile* icc = profile(profile_part);
    if (!icc) {
      p->status = Status::Damaged;
    } else if (icc->channels() == 3 && icc->evaluable()) {
      for (uint32_t& px : p->image.frame(0)) {
        const double in[3] = {((px >> 16) & 255) / 255.0, ((px >> 8) & 255) / 255.0, (px & 255) / 255.0};
        const Color c = icc->to_srgb(in);
        px = (px & 0xFF000000u) | (uint32_t(c.r * 255 + 0.5) << 16) | (uint32_t(c.g * 255 + 0.5) << 8) | uint32_t(c.b * 255 + 0.5);
      }
    }
  }
  p->bytes = uint64_t{p->image.width()} * p->image.height() * 4;
  picture_bytes_ += p->bytes;
  *out = p.get();
  const Status s = p->status;
  if (!pictures_.push_back(static_cast<UniquePointer<Picture>&&>(p))) [[unlikely]] return Status::OutOfMemory;
  return s;
}

const IccProfile* XpsDocument::profile(StringView part) {
  String key(allocator_);
  if (!normalize_part_name(part, &key)) [[unlikely]] return nullptr;
  for (const UniquePointer<Profile>& p : profiles_)
    if (p->key.view().equals(key.view())) return p->ok ? &p->icc : nullptr;
  UniquePointer<Profile> p = UniquePointer<Profile>::make(allocator_, allocator_);
  if (!p || !p->key.assign(key.view())) [[unlikely]] return nullptr;
  ByteBuffer bytes(allocator_);
  p->ok = package_.read_part(part, &bytes) == Status::Ok && p->icc.parse(bytes.view());
  const IccProfile* result = p->ok ? &p->icc : nullptr;
  if (!profiles_.push_back(static_cast<UniquePointer<Profile>&&>(p))) [[unlikely]] return nullptr;
  return result;
}

// ---- The page ------------------------------------------------------------------------------------------------------------------

struct Ref {
  const XmlTree* tree = nullptr;
  uint32_t node = XmlTree::kNone;
  StringView part;   // the part the markup is in (relative URIs are resolved against it)
  bool valid() const { return tree && node != XmlTree::kNone; }
};

struct XpsPage::Impl {
  struct Remote {
    explicit Remote(allocators::IAllocator& a) : part(a), bytes(a), tree(a) {}
    String part;
    ByteBuffer bytes;
    XmlTree tree;
  };
  explicit Impl(allocators::IAllocator& a) : part(a), bytes(a), tree(a), remotes(a) {}
  String part;
  ByteBuffer bytes;
  XmlTree tree;
  List<UniquePointer<Remote>> remotes;

  const Remote* remote(StringView part_name) const {
    for (const UniquePointer<Remote>& r : remotes)
      if (r->part.view().equals_ignore_case(part_name)) return r.get();
    return nullptr;
  }
};

XpsPage::XpsPage(XpsDocument& document) : document_(document) {}
XpsPage::~XpsPage() = default;

Status XpsPage::load(uint32_t page) {
  if (page >= document_.page_count()) [[unlikely]] return Status::BadArgument;
  allocators::IAllocator& a = document_.allocator();
  impl_ = UniquePointer<Impl>::make(a, a);
  if (!impl_) [[unlikely]] return Status::OutOfMemory;
  Impl& im = *impl_;
  const PageInfo& info = document_.package().pages()[page];
  if (!im.part.assign(info.part.view())) [[unlikely]] return Status::OutOfMemory;
  Status s = document_.package().read_part(im.part.view(), &im.bytes);
  if (s != Status::Ok) [[unlikely]] return s;
  s = im.tree.parse(StringView(im.bytes.view()), true, ArrayView<const StringView>(kUnderstood));
  if (s != Status::Ok) [[unlikely]] return s;
  const uint32_t root = im.tree.root();
  if (!im.tree.is(root, "FixedPage")) [[unlikely]] return Status::Damaged;
  StringView v;
  if (!im.tree.attribute(root, "Width", &v) || !parse_double(v, &width_) || !(width_ >= 1)) [[unlikely]] return Status::Damaged;
  if (!im.tree.attribute(root, "Height", &v) || !parse_double(v, &height_) || !(height_ >= 1)) [[unlikely]] return Status::Damaged;
  if (width_ > 1e6 || height_ > 1e6) [[unlikely]] return Status::TooLarge;
  content_box_ = RectD{0, 0, width_, height_};
  bleed_box_ = RectD{0, 0, width_, height_};
  if (im.tree.attribute(root, "ContentBox", &v) && !parse_rect(v, &content_box_)) [[unlikely]] return Status::Damaged;
  if (im.tree.attribute(root, "BleedBox", &v) && !parse_rect(v, &bleed_box_)) [[unlikely]] return Status::Damaged;
  // Remote resource dictionaries.
  for (uint32_t n = 0; n < im.tree.node_count(); ++n) {
    if (!im.tree.is(n, "ResourceDictionary") || !im.tree.attribute(n, "Source", &v)) continue;
    String target(a);
    if (!resolve_part_uri(im.part.view(), v, &target)) [[unlikely]] return Status::Damaged;
    if (im.remote(target.view())) continue;
    UniquePointer<Impl::Remote> r = UniquePointer<Impl::Remote>::make(a, a);
    if (!r || !r->part.assign(target.view())) [[unlikely]] return Status::OutOfMemory;
    s = document_.package().read_part(target.view(), &r->bytes);
    if (s != Status::Ok) [[unlikely]] return s;
    s = r->tree.parse(StringView(r->bytes.view()), true, ArrayView<const StringView>(kUnderstood));
    if (s != Status::Ok) [[unlikely]] return s;
    if (!r->tree.is(r->tree.root(), "ResourceDictionary")) [[unlikely]] return Status::Damaged;
    if (!im.remotes.push_back(static_cast<UniquePointer<Impl::Remote>&&>(r))) [[unlikely]] return Status::OutOfMemory;
  }
  return Status::Ok;
}

namespace {

// A drawing surface: premultiplied pixels, and the part of it drawn on.
struct Surface {
  ArrayView<uint32_t> px;
  int32_t w = 0, h = 0, pitch = 0;
  IRect dirty{};
  void touch(int32_t y, int32_t x0, int32_t x1) {
    if (dirty.empty()) {
      dirty = IRect{x0, y, x1, y + 1};
      return;
    }
    dirty.x0 = x0 < dirty.x0 ? x0 : dirty.x0;
    dirty.x1 = x1 > dirty.x1 ? x1 : dirty.x1;
    dirty.y0 = y < dirty.y0 ? y : dirty.y0;
    dirty.y1 = y + 1 > dirty.y1 ? y + 1 : dirty.y1;
  }
};

struct Clip {
  ArrayView<uint8_t> mask;   // w x h of the painter's target
  IRect bounds;
};

enum class Tile : uint8_t { None, Tile, FlipX, FlipY, FlipXY };

// A brush ready to be sampled at device pixels.
struct Paint {
  enum class Kind : uint8_t { None, Solid, Linear, Radial, Image } kind = Kind::None;
  uint32_t solid = 0;
  Matrix inverse;   // device -> brush space
  // Gradients
  Point p0, p1;     // linear: start, end
  Point center, origin;
  double rx = 1, ry = 1;
  uint8_t spread = 0;   // 0 pad, 1 reflect, 2 repeat
  static constexpr uint32_t kLut = 512;
  uint32_t lut[kLut];
  // Images (and VisualBrush tiles)
  ArrayView<const uint32_t> image;
  int32_t iw = 0, ih = 0, ipitch = 0;
  bool image_premultiplied = false;
  RectD viewbox, viewport;   // viewbox in image pixels, viewport in brush space
  Tile tile = Tile::None;
  uint32_t opacity = 255;
  ArrayView<uint32_t> owned;   // a VisualBrush's tile
  allocators::IAllocator* owner = nullptr;

  Paint() = default;
  Paint(const Paint&) = delete;
  Paint& operator=(const Paint&) = delete;
  ~Paint() {
    if (owner) release_view(*owner, owned);
  }

  uint32_t gradient(double t) const {
    if (spread == 1) {
      t = t - 2 * floor_i(t / 2);
      if (t > 1) t = 2 - t;
    } else if (spread == 2) {
      t = t - floor_i(t);
    }
    t = clamp01(t);
    return lut[static_cast<uint32_t>(t * (kLut - 1) + 0.5)];
  }
  uint32_t texel(int32_t x, int32_t y) const {
    x = x < 0 ? 0 : x >= iw ? iw - 1 : x;
    y = y < 0 ? 0 : y >= ih ? ih - 1 : y;
    const uint32_t v = image[uint64_t(y) * uint64_t(ipitch) + uint64_t(x)];
    return image_premultiplied ? v : premultiply(v);
  }
  uint32_t sample_image(double u, double v) const {
    const double fu0 = (u - viewport.x) / viewport.width, fv0 = (v - viewport.y) / viewport.height;
    const int32_t tx = floor_i(fu0), ty = floor_i(fv0);
    if (tile == Tile::None && (tx != 0 || ty != 0)) return 0;
    double fu = fu0 - tx, fv = fv0 - ty;
    if ((tile == Tile::FlipX || tile == Tile::FlipXY) && (tx & 1)) fu = 1 - fu;
    if ((tile == Tile::FlipY || tile == Tile::FlipXY) && (ty & 1)) fv = 1 - fv;
    // Bilinear between texel centres.
    const double x = viewbox.x + fu * viewbox.width - 0.5, y = viewbox.y + fv * viewbox.height - 0.5;
    const int32_t ix = floor_i(x), iy = floor_i(y);
    const uint32_t wx = static_cast<uint32_t>((x - ix) * 256), wy = static_cast<uint32_t>((y - iy) * 256);
    const uint32_t a = texel(ix, iy), b = texel(ix + 1, iy), c = texel(ix, iy + 1), d = texel(ix + 1, iy + 1);
    uint32_t out = 0;
    for (int shift = 0; shift < 32; shift += 8) {
      const uint32_t top = ((a >> shift) & 255) * (256 - wx) + ((b >> shift) & 255) * wx;
      const uint32_t bottom = ((c >> shift) & 255) * (256 - wx) + ((d >> shift) & 255) * wx;
      out |= ((top * (256 - wy) + bottom * wy + 32768) >> 16) << shift;
    }
    return out;
  }
  uint32_t sample(double x, double y) const {
    if (kind == Kind::Solid) return solid;
    const Point p = inverse.apply(Point{x, y});
    uint32_t c = 0;
    if (kind == Kind::Linear) {
      const double dx = p1.x - p0.x, dy = p1.y - p0.y, l2 = dx * dx + dy * dy;
      const double t = l2 > 0 ? ((p.x - p0.x) * dx + (p.y - p0.y) * dy) / l2 : 1;
      c = gradient(t);
    } else if (kind == Kind::Radial) {
      // In the space where the ellipse is the unit circle: the origin f, the point q; t is how far along the ray from f through q the
      // point is, as a share of the distance to the circle.
      const double qx = (p.x - center.x) / rx, qy = (p.y - center.y) / ry;
      const double fx = (origin.x - center.x) / rx, fy = (origin.y - center.y) / ry;
      const double dx = qx - fx, dy = qy - fy, dd = dx * dx + dy * dy;
      double t = 0;
      if (dd > 1e-18) {
        const double b = fx * dx + fy * dy, cc = fx * fx + fy * fy - 1;
        const double disc = b * b - dd * cc;
        const double s = disc > 0 ? (-b + xps_sqrt(disc)) / dd : 0;
        t = s > 1e-12 ? 1 / s : 1e9;
      }
      c = gradient(t);
    } else if (kind == Kind::Image) {
      c = sample_image(p.x, p.y);
    }
    return scale_px(c, opacity);
  }
};

// Where polygons' coverage goes: the paint over the surface, through the clip.
struct FillSink final : ICoverageSink {
  Surface& s;
  const Paint& paint;
  const Clip* clip;
  uint32_t opacity;
  FillSink(Surface& surface, const Paint& p, const Clip* c, uint32_t o) : s(surface), paint(p), clip(c), opacity(o) {}
  void row(int32_t y, int32_t x0, int32_t x1, const uint8_t* coverage) override {
    uint32_t* dst = s.px.data() + uint64_t(y) * uint64_t(s.pitch);
    const uint8_t* m = clip ? clip->mask.data() + uint64_t(y) * uint64_t(s.w) : nullptr;
    const bool solid = paint.kind == Paint::Kind::Solid;
    const uint32_t color = scale_px(paint.solid, opacity);
    int32_t lo = x1, hi = x0;
    for (int32_t x = x0; x < x1; ++x) {
      uint32_t k = coverage[x - x0];
      if (m) k = div255(k * m[x]);
      if (k == 0) continue;
      const uint32_t src = solid ? color : scale_px(paint.sample(x + 0.5, y + 0.5), opacity);
      dst[x] = over(scale_px(src, k), dst[x]);
      lo = x < lo ? x : lo;
      hi = x + 1;
    }
    if (hi > lo) s.touch(y, lo, hi);
  }
};

// Coverage into a clip mask, multiplied by the clip it is inside.
struct ClipSink final : ICoverageSink {
  Clip& out;
  const Clip* parent;
  int32_t w;
  ClipSink(Clip& o, const Clip* p, int32_t width) : out(o), parent(p), w(width) {}
  void row(int32_t y, int32_t x0, int32_t x1, const uint8_t* coverage) override {
    uint8_t* d = out.mask.data() + uint64_t(y) * uint64_t(w);
    const uint8_t* pm = parent ? parent->mask.data() + uint64_t(y) * uint64_t(w) : nullptr;
    for (int32_t x = x0; x < x1; ++x) {
      const uint32_t k = coverage[x - x0];
      d[x] = static_cast<uint8_t>(pm ? div255(k * pm[x]) : k);
    }
    if (out.bounds.empty()) out.bounds = IRect{x0, y, x1, y + 1};
    out.bounds.x0 = x0 < out.bounds.x0 ? x0 : out.bounds.x0;
    out.bounds.x1 = x1 > out.bounds.x1 ? x1 : out.bounds.x1;
    out.bounds.y0 = y < out.bounds.y0 ? y : out.bounds.y0;
    out.bounds.y1 = y + 1 > out.bounds.y1 ? y + 1 : out.bounds.y1;
  }
};

struct ProfileSource final : IProfileSource {
  XpsDocument* doc;
  StringView base;
  const IccProfile* (*lookup)(XpsDocument*, StringView);
  const IccProfile* profile(StringView uri) override {
    String part(doc->allocator());
    if (!resolve_part_uri(base, uri, &part)) return nullptr;
    return lookup(doc, part.view());
  }
};

}  // namespace

// The drawing of one page (or one VisualBrush tile) onto one surface.
class Painter {
 public:
  Painter(XpsDocument& doc, const XpsPage::Impl& page, Surface& target, uint32_t visual_depth)
      : doc_(doc), a_(doc.allocator()), page_(page), target_(&target), raster_(a_), visual_depth_(visual_depth) {}

  Status draw_children(Ref parent, const Matrix& ctm) {
    for (uint32_t c = parent.tree->first_child(parent.node); c != XmlTree::kNone; c = parent.tree->next_sibling(c)) {
      const StringView local = parent.tree->local(c);
      if (is_property(local)) continue;
      const Status s = draw_element(Ref{parent.tree, c, parent.part}, ctm);
      if (s != Status::Ok) [[unlikely]] return s;
    }
    return Status::Ok;
  }

  Status draw_element(Ref e, const Matrix& outer);
  static const IccProfile* profile_of(XpsDocument* d, StringView part) { return d->profile(part); }

 private:
  struct Value {
    StringView text;
    Ref element;
    bool present = false;
  };

  // A property: the attribute (resolving {StaticResource}), or the property element <Owner.Name> with its one child.
  Status property(Ref e, StringView name, Value* out) {
    *out = Value();
    StringView v;
    if (e.tree->attribute(e.node, name, &v)) {
      StringView key;
      if (static_resource(v, &key)) {
        out->element = lookup(e, key);
        if (!out->element.valid()) [[unlikely]] return Status::Damaged;
      } else {
        out->text = v;
      }
      out->present = true;
      return Status::Ok;
    }
    const StringView owner = e.tree->local(e.node);
    for (uint32_t c = e.tree->first_child(e.node); c != XmlTree::kNone; c = e.tree->next_sibling(c)) {
      const StringView l = e.tree->local(c);
      if (l.size() != owner.size() + 1 + name.size() || !l.starts_with(owner) || l[owner.size()] != '.' || !l.ends_with(name)) continue;
      const uint32_t child = e.tree->first_child(c);
      if (child == XmlTree::kNone) [[unlikely]] return Status::Damaged;
      out->element = Ref{e.tree, child, e.part};
      out->present = true;
      return Status::Ok;
    }
    return Status::Ok;
  }

  Ref search_dictionary(const XmlTree* tree, uint32_t dict, StringView part, StringView key) {
    for (uint32_t c = tree->first_child(dict); c != XmlTree::kNone; c = tree->next_sibling(c)) {
      StringView k;
      if ((tree->attribute_ns(c, kNsXpsKey, "Key", &k) || tree->attribute_ns(c, kNsOxpsKey, "Key", &k)) && k.trimmed().equals(key)) return Ref{tree, c, part};
    }
    return Ref{};
  }

  // {StaticResource key}: the nearest dictionary up the tree that has the key.
  Ref lookup(Ref from, StringView key) {
    const XmlTree* tree = from.tree;
    for (uint32_t at = from.node; at != XmlTree::kNone; at = tree->parent(at)) {
      const StringView owner = tree->local(at);
      if (tree->is(at, "ResourceDictionary")) {   // (inside a remote dictionary: itself)
        const Ref r = search_dictionary(tree, at, from.part, key);
        if (r.valid()) return r;
      }
      for (uint32_t c = tree->first_child(at); c != XmlTree::kNone; c = tree->next_sibling(c)) {
        const StringView l = tree->local(c);
        if (!l.ends_with(".Resources") || l.size() != owner.size() + 10 || !l.starts_with(owner)) continue;
        const uint32_t dict = tree->child(c, "ResourceDictionary");
        if (dict == XmlTree::kNone) continue;
        StringView source;
        if (tree->attribute(dict, "Source", &source)) {
          String target(a_);
          if (!resolve_part_uri(from.part, source, &target)) continue;
          const XpsPage::Impl::Remote* r = page_.remote(target.view());
          if (!r) continue;
          const Ref found = search_dictionary(&r->tree, r->tree.root(), r->part.view(), key);
          if (found.valid()) return found;
        } else {
          const Ref found = search_dictionary(tree, dict, from.part, key);
          if (found.valid()) return found;
        }
      }
    }
    return Ref{};
  }

  Status transform_property(Ref e, StringView name, Matrix* out) {
    *out = Matrix{};
    Value v;
    Status s = property(e, name, &v);
    if (s != Status::Ok || !v.present) return s;
    if (!v.element.valid()) return parse_matrix(v.text, out) ? Status::Ok : Status::Damaged;
    if (!v.element.tree->is(v.element.node, "MatrixTransform")) [[unlikely]] return Status::Damaged;
    Value m;
    s = property(v.element, "Matrix", &m);
    if (s != Status::Ok) [[unlikely]] return s;
    if (!m.present) return Status::Ok;
    return parse_matrix(m.text, out) ? Status::Ok : Status::Damaged;
  }

  Status color_attribute(Ref e, StringView name, Color* out) {
    StringView v;
    if (!e.tree->attribute(e.node, name, &v)) [[unlikely]] return Status::Damaged;
    ProfileSource ps;
    ps.doc = &doc_;
    ps.base = e.part;
    ps.lookup = &Painter::profile_of;
    return parse_color(v, &ps, out);
  }

  Status geometry(Ref e, const Value& v, PathData* out);
  Status path_geometry(Ref g, PathData* out);
  Status make_paint(Ref e, const Value& brush, const Matrix& ctm, const Point& bmin, const Point& bmax, double opacity, Paint* out);
  Status gradient_stops(Ref brush, bool linear_light, Paint* out);
  Status fill(const Polygons& polys, bool nonzero, const Paint& paint, uint32_t opacity);
  Status push_clip(const PathData& clip, const Matrix& ctm, Clip* out);
  Status draw_path(Ref e, const Matrix& ctm, uint32_t opacity);
  Status draw_glyphs(Ref e, const Matrix& ctm, uint32_t opacity);
  Status visual_tile(Ref visual, const RectD& viewbox, const Matrix& brush_to_device, const RectD& viewport, Paint* out);
  Status draw_inside(Ref e, const Matrix& outer, bool canvas, bool path);
  Status composite(Ref e, bool path, const Matrix& ctm, const Value& mask_value, double opacity, const Surface& layer, Surface& parent);

  XpsDocument& doc_;
  allocators::IAllocator& a_;
  const XpsPage::Impl& page_;
  Surface* target_;
  const Clip* clip_ = nullptr;
  Rasterizer raster_;
  uint32_t layers_ = 0;
  uint32_t depth_ = 0;   // elements inside elements
  uint32_t visual_depth_;
};

Status Painter::path_geometry(Ref g, PathData* out) {
  const XmlTree& t = *g.tree;
  if (!t.is(g.node, "PathGeometry")) [[unlikely]] return Status::Damaged;
  PathData path(a_);
  StringView v;
  if (t.attribute(g.node, "FillRule", &v)) {
    v = v.trimmed();
    if (v.equals("NonZero")) path.nonzero = true;
    else if (!v.equals("EvenOdd")) [[unlikely]] return Status::Damaged;
  }
  Value figures;
  Status s = property(g, "Figures", &figures);
  if (s != Status::Ok) [[unlikely]] return s;
  if (figures.present && !figures.element.valid()) {
    const bool nz = path.nonzero;
    s = parse_path_data(figures.text, &path);
    path.nonzero = nz;   // (the FillRule attribute decides, not an F in the figures)
    if (s != Status::Ok) [[unlikely]] return s;
  }
  for (uint32_t f = t.first_child(g.node); f != XmlTree::kNone; f = t.next_sibling(f)) {
    if (!t.is(f, "PathFigure")) continue;
    Point start;
    bool closed = false, filled = true;
    if (!t.attribute(f, "StartPoint", &v) || !parse_point(v, &start)) [[unlikely]] return Status::Damaged;
    if (t.attribute(f, "IsClosed", &v) && !parse_bool(v, &closed)) [[unlikely]] return Status::Damaged;
    if (t.attribute(f, "IsFilled", &v) && !parse_bool(v, &filled)) [[unlikely]] return Status::Damaged;
    if (!path.move_to(start, filled)) [[unlikely]] return Status::OutOfMemory;
    for (uint32_t seg = t.first_child(f); seg != XmlTree::kNone; seg = t.next_sibling(seg)) {
      bool stroked = true;
      if (t.attribute(seg, "IsStroked", &v) && !parse_bool(v, &stroked)) [[unlikely]] return Status::Damaged;
      bool ok = true;
      if (t.is(seg, "ArcSegment")) {
        Point p, size;
        double rot = 0;
        bool large = false;
        if (!t.attribute(seg, "Point", &v) || !parse_point(v, &p)) [[unlikely]] return Status::Damaged;
        if (!t.attribute(seg, "Size", &v) || !parse_point(v, &size)) [[unlikely]] return Status::Damaged;
        if (t.attribute(seg, "RotationAngle", &v) && !parse_double(v, &rot)) [[unlikely]] return Status::Damaged;
        if (t.attribute(seg, "IsLargeArc", &v) && !parse_bool(v, &large)) [[unlikely]] return Status::Damaged;
        if (!t.attribute(seg, "SweepDirection", &v)) [[unlikely]] return Status::Damaged;
        v = v.trimmed();
        if (!v.equals("Clockwise") && !v.equals("Counterclockwise")) [[unlikely]] return Status::Damaged;
        ok = path.arc_to(size.x, size.y, rot, large, v.equals("Clockwise"), p, stroked);
      } else if (t.is(seg, "PolyLineSegment") || t.is(seg, "PolyBezierSegment") || t.is(seg, "PolyQuadraticBezierSegment")) {
        const uint32_t per = t.is(seg, "PolyLineSegment") ? 1 : t.is(seg, "PolyBezierSegment") ? 3 : 2;
        if (!t.attribute(seg, "Points", &v)) [[unlikely]] return Status::Damaged;
        Point pts[3];
        uint32_t n = 0, total = 0;
        double x, y;
        while (parse_number(&v, &x)) {
          if (!parse_number(&v, &y)) [[unlikely]] return Status::Damaged;
          pts[n++] = Point{x, y};
          ++total;
          if (n == per) {
            ok = per == 1 ? path.line_to(pts[0], stroked) : per == 2 ? path.quad_to(pts[0], pts[1], stroked) : path.cubic_to(pts[0], pts[1], pts[2], stroked);
            if (!ok) [[unlikely]] return Status::OutOfMemory;
            n = 0;
          }
        }
        if (n != 0 || total == 0 || !v.trimmed().empty()) [[unlikely]] return Status::Damaged;
      } else {
        continue;
      }
      if (!ok) [[unlikely]] return Status::OutOfMemory;
    }
    if (closed && !path.close()) [[unlikely]] return Status::OutOfMemory;
  }
  Matrix m;
  s = transform_property(g, "Transform", &m);
  if (s != Status::Ok) [[unlikely]] return s;
  path.transform(m);
  out->nonzero = path.nonzero;
  return out->append(path, Matrix{}) ? Status::Ok : Status::OutOfMemory;
}

Status Painter::geometry(Ref, const Value& v, PathData* out) {
  out->clear();
  if (!v.present) return Status::Ok;
  if (!v.element.valid()) return parse_path_data(v.text, out);
  return path_geometry(v.element, out);
}

Status Painter::gradient_stops(Ref brush, bool linear_light, Paint* out) {
  const XmlTree& t = *brush.tree;
  struct Stop {
    double offset;
    Color c;
  };
  Stop stops[64];
  uint32_t n = 0;
  Value list;
  Status s = property(brush, "GradientStops", &list);
  if (s != Status::Ok) [[unlikely]] return s;
  // The property element holds several GradientStop children: walk the property element itself.
  const StringView owner = t.local(brush.node);
  for (uint32_t c = t.first_child(brush.node); c != XmlTree::kNone; c = t.next_sibling(c)) {
    const StringView l = t.local(c);
    if (!l.starts_with(owner) || !l.ends_with(".GradientStops")) continue;
    for (uint32_t g = t.first_child(c); g != XmlTree::kNone; g = t.next_sibling(g)) {
      if (!t.is(g, "GradientStop")) continue;
      StringView ov;
      Stop stop;
      if (!t.attribute(g, "Offset", &ov) || !parse_double(ov, &stop.offset)) [[unlikely]] return Status::Damaged;
      s = color_attribute(Ref{brush.tree, g, brush.part}, "Color", &stop.c);
      if (s != Status::Ok) [[unlikely]] return s;
      if (n == 64) continue;
      // Stable insertion by offset (equal offsets keep their order: a hard step).
      uint32_t i = n++;
      while (i > 0 && stops[i - 1].offset > stop.offset) {
        stops[i] = stops[i - 1];
        --i;
      }
      stops[i] = stop;
    }
  }
  if (n == 0) [[unlikely]] return Status::Damaged;   // a gradient needs at least one stop
  for (uint32_t i = 0; i < Paint::kLut; ++i) {
    const double t = static_cast<double>(i) / (Paint::kLut - 1);
    uint32_t k = 0;
    while (k < n && stops[k].offset <= t) ++k;
    Color c;
    if (k == 0) c = stops[0].c;
    else if (k == n) c = stops[n - 1].c;
    else {
      const Stop& a = stops[k - 1];
      const Stop& b = stops[k];
      const double span = b.offset - a.offset, f = span > 0 ? (t - a.offset) / span : 0;
      c.a = a.c.a + (b.c.a - a.c.a) * f;
      if (linear_light) {
        c.r = linear_to_srgb(srgb_to_linear(a.c.r) + (srgb_to_linear(b.c.r) - srgb_to_linear(a.c.r)) * f);
        c.g = linear_to_srgb(srgb_to_linear(a.c.g) + (srgb_to_linear(b.c.g) - srgb_to_linear(a.c.g)) * f);
        c.b = linear_to_srgb(srgb_to_linear(a.c.b) + (srgb_to_linear(b.c.b) - srgb_to_linear(a.c.b)) * f);
      } else {
        c.r = a.c.r + (b.c.r - a.c.r) * f;
        c.g = a.c.g + (b.c.g - a.c.g) * f;
        c.b = a.c.b + (b.c.b - a.c.b) * f;
      }
    }
    out->lut[i] = premultiplied(c);
  }
  return Status::Ok;
}

Status Painter::make_paint(Ref e, const Value& value, const Matrix& ctm, const Point& bmin, const Point& bmax, double opacity, Paint* out) {
  out->kind = Paint::Kind::None;
  if (!value.present) return Status::Ok;
  if (!value.element.valid()) {   // a colour written as the attribute: a solid brush
    ProfileSource ps;
    ps.doc = &doc_;
    ps.base = e.part;
    ps.lookup = &Painter::profile_of;
    Color c;
    const Status s = parse_color(value.text, &ps, &c);
    if (s != Status::Ok) [[unlikely]] return s;
    out->kind = Paint::Kind::Solid;
    out->solid = premultiplied(c, opacity);
    return Status::Ok;
  }
  const Ref b = value.element;
  const XmlTree& t = *b.tree;
  StringView v;
  double brush_opacity = 1;
  if (t.attribute(b.node, "Opacity", &v) && !parse_double(v, &brush_opacity)) [[unlikely]] return Status::Damaged;
  opacity *= clamp01(brush_opacity);
  out->opacity = static_cast<uint32_t>(clamp01(opacity) * 255 + 0.5);
  if (t.is(b.node, "SolidColorBrush")) {
    Color c;
    const Status s = color_attribute(b, "Color", &c);
    if (s != Status::Ok) [[unlikely]] return s;
    out->kind = Paint::Kind::Solid;
    out->solid = premultiplied(c, opacity);
    return Status::Ok;
  }
  Matrix bt;
  Status s = transform_property(b, "Transform", &bt);
  if (s != Status::Ok) [[unlikely]] return s;
  const Matrix to_device = bt.then(ctm);
  Matrix inverse;
  if (!to_device.invert(&inverse)) return Status::Ok;   // a brush squashed flat paints nothing
  out->inverse = inverse;
  // RelativeToBoundingBox: the brush's coordinates are fractions of the element's box.
  auto relative = [&](StringView attribute, bool* rel) {
    *rel = false;
    StringView mode;
    if (!t.attribute(b.node, attribute, &mode)) return true;
    mode = mode.trimmed();
    if (mode.equals("RelativeToBoundingBox")) *rel = true;
    else if (!mode.equals("Absolute")) return false;
    return true;
  };
  auto box_point = [&](Point p) { return Point{bmin.x + p.x * (bmax.x - bmin.x), bmin.y + p.y * (bmax.y - bmin.y)}; };
  if (t.is(b.node, "LinearGradientBrush") || t.is(b.node, "RadialGradientBrush")) {
    const bool linear = t.is(b.node, "LinearGradientBrush");
    bool rel = false;
    if (!relative("MappingMode", &rel)) [[unlikely]] return Status::Damaged;
    if (t.attribute(b.node, "SpreadMethod", &v)) {
      v = v.trimmed();
      out->spread = v.equals("Reflect") ? 1 : v.equals("Repeat") ? 2 : 0;
      if (out->spread == 0 && !v.equals("Pad")) [[unlikely]] return Status::Damaged;
    }
    bool linear_light = false;
    if (t.attribute(b.node, "ColorInterpolationMode", &v)) {
      v = v.trimmed();
      linear_light = v.equals("ScRgbLinearInterpolation");
      if (!linear_light && !v.equals("SRgbLinearInterpolation")) [[unlikely]] return Status::Damaged;
    }
    s = gradient_stops(b, linear_light, out);
    if (s != Status::Ok) [[unlikely]] return s;
    if (linear) {
      if (!t.attribute(b.node, "StartPoint", &v) || !parse_point(v, &out->p0)) [[unlikely]] return Status::Damaged;
      if (!t.attribute(b.node, "EndPoint", &v) || !parse_point(v, &out->p1)) [[unlikely]] return Status::Damaged;
      if (rel) {
        out->p0 = box_point(out->p0);
        out->p1 = box_point(out->p1);
      }
      out->kind = Paint::Kind::Linear;
    } else {
      if (!t.attribute(b.node, "Center", &v) || !parse_point(v, &out->center)) [[unlikely]] return Status::Damaged;
      if (!t.attribute(b.node, "GradientOrigin", &v) || !parse_point(v, &out->origin)) [[unlikely]] return Status::Damaged;
      if (!t.attribute(b.node, "RadiusX", &v) || !parse_double(v, &out->rx)) [[unlikely]] return Status::Damaged;
      if (!t.attribute(b.node, "RadiusY", &v) || !parse_double(v, &out->ry)) [[unlikely]] return Status::Damaged;
      if (rel) {
        out->center = box_point(out->center);
        out->origin = box_point(out->origin);
        out->rx *= bmax.x - bmin.x;
        out->ry *= bmax.y - bmin.y;
      }
      if (!(out->rx > 0) || !(out->ry > 0)) {   // a degenerate ellipse: the last stop everywhere
        out->kind = Paint::Kind::Solid;
        out->solid = scale_px(out->lut[Paint::kLut - 1], out->opacity);
        return Status::Ok;
      }
      out->kind = Paint::Kind::Radial;
    }
    return Status::Ok;
  }
  const bool image = t.is(b.node, "ImageBrush");
  if (!image && !t.is(b.node, "VisualBrush")) [[unlikely]] return Status::Damaged;
  RectD viewbox, viewport;
  if (!t.attribute(b.node, "Viewbox", &v) || !parse_rect(v, &viewbox)) [[unlikely]] return Status::Damaged;
  if (!t.attribute(b.node, "Viewport", &v) || !parse_rect(v, &viewport)) [[unlikely]] return Status::Damaged;
  bool box_rel = false, port_rel = false;
  if (!relative("ViewboxUnits", &box_rel) || !relative("ViewportUnits", &port_rel)) [[unlikely]] return Status::Damaged;
  if (port_rel) {
    const Point p = box_point(Point{viewport.x, viewport.y});
    viewport = RectD{p.x, p.y, viewport.width * (bmax.x - bmin.x), viewport.height * (bmax.y - bmin.y)};
  }
  out->tile = Tile::None;
  if (t.attribute(b.node, "TileMode", &v)) {
    v = v.trimmed();
    if (v.equals("Tile")) out->tile = Tile::Tile;
    else if (v.equals("FlipX")) out->tile = Tile::FlipX;
    else if (v.equals("FlipY")) out->tile = Tile::FlipY;
    else if (v.equals("FlipXY")) out->tile = Tile::FlipXY;
    else if (!v.equals("None")) [[unlikely]] return Status::Damaged;
  }
  if (!(viewport.width > 0) || !(viewport.height > 0) || !(viewbox.width > 0) || !(viewbox.height > 0)) return Status::Ok;   // nothing shows
  out->viewport = viewport;
  if (image) {
    Value src;
    s = property(b, "ImageSource", &src);
    if (s != Status::Ok) [[unlikely]] return s;
    if (!src.present || src.element.valid()) [[unlikely]] return Status::Damaged;
    // "{ColorConvertedBitmap a b}" keeps both URIs relative to this part.
    String reference(a_);
    StringView text = src.text.trimmed();
    if (text.starts_with('{')) {
      StringView inner = text.substr(1, text.size() >= 2 ? text.size() - 2 : 0).trimmed();
      if (!inner.starts_with("ColorConvertedBitmap ")) [[unlikely]] return Status::Damaged;
      inner = inner.substr(21).trimmed();
      const uint64_t sp = inner.find(' ');
      if (sp == StringView::npos) [[unlikely]] return Status::Damaged;
      String ip(a_), pp(a_);
      if (!resolve_part_uri(b.part, inner.first(sp), &ip) || !resolve_part_uri(b.part, inner.substr(sp + 1).trimmed(), &pp)) [[unlikely]] return Status::Damaged;
      if (!reference.assign("{ColorConvertedBitmap ") || !reference.append(ip.view()) || !reference.append(" ") || !reference.append(pp.view()) ||
          !reference.append("}"))
        [[unlikely]] return Status::OutOfMemory;
    } else if (!resolve_part_uri(b.part, text, &reference)) [[unlikely]] {
      return Status::Damaged;
    }
    const XpsDocument::Picture* pic = nullptr;
    s = doc_.picture(reference.view(), &pic);
    if (s != Status::Ok) [[unlikely]] return s;
    // The viewbox is in the image's own units (1/96 inch at the image's resolution) unless it is relative.
    const double sx = box_rel ? pic->image.width() : pic->dpi_x / 96.0, sy = box_rel ? pic->image.height() : pic->dpi_y / 96.0;
    out->viewbox = RectD{viewbox.x * sx, viewbox.y * sy, viewbox.width * sx, viewbox.height * sy};
    out->image = pic->image.frame(0);
    out->iw = static_cast<int32_t>(pic->image.width());
    out->ih = static_cast<int32_t>(pic->image.height());
    out->ipitch = out->iw;
    out->image_premultiplied = false;
    if (out->iw <= 0 || out->ih <= 0) [[unlikely]] return Status::Damaged;
    out->kind = Paint::Kind::Image;
    return Status::Ok;
  }
  Value visual;
  s = property(b, "Visual", &visual);
  if (s != Status::Ok) [[unlikely]] return s;
  if (!visual.present || !visual.element.valid()) [[unlikely]] return Status::Damaged;
  return visual_tile(visual.element, viewbox, to_device, viewport, out);
}

Status Painter::visual_tile(Ref visual, const RectD& viewbox, const Matrix& brush_to_device, const RectD& viewport, Paint* out) {
  if (visual_depth_ >= XpsPage::kMaxVisualDepth) [[unlikely]] return Status::TooLarge;
  // The tile is drawn at the resolution the viewport has on the device.
  const double scale = brush_to_device.max_scale();
  double w = viewport.width * scale, h = viewport.height * scale;
  w = w < 1 ? 1 : w;
  h = h < 1 ? 1 : h;
  while (w * h > XpsPage::kMaxTilePixels) {
    w /= 2;
    h /= 2;
  }
  const int32_t tw = static_cast<int32_t>(w + 0.999), th = static_cast<int32_t>(h + 0.999);
  out->owned = allocate_view<uint32_t>(a_, uint64_t(tw) * uint64_t(th));
  if (out->owned.empty()) [[unlikely]] return Status::OutOfMemory;
  out->owner = &a_;
  out->owned.fill(0);
  Surface tile{out->owned, tw, th, tw, {}};
  Painter inner(doc_, page_, tile, visual_depth_ + 1);
  const Matrix m = Matrix::translate(-viewbox.x, -viewbox.y).then(Matrix::scale(tw / viewbox.width, th / viewbox.height));
  const Status s = inner.draw_element(visual, m);
  if (s != Status::Ok) [[unlikely]] return s;
  out->image = out->owned;
  out->iw = tw;
  out->ih = th;
  out->ipitch = tw;
  out->image_premultiplied = true;
  out->viewbox = RectD{0, 0, static_cast<double>(tw), static_cast<double>(th)};
  out->kind = Paint::Kind::Image;
  return Status::Ok;
}

Status Painter::fill(const Polygons& polys, bool nonzero, const Paint& paint, uint32_t opacity) {
  if (paint.kind == Paint::Kind::None || opacity == 0) return Status::Ok;
  IRect area{0, 0, target_->w, target_->h};
  if (clip_) area = area.intersect(clip_->bounds);
  if (area.empty()) return Status::Ok;
  FillSink sink(*target_, paint, clip_, opacity);
  return raster_.fill(polys, nonzero, area, sink) ? Status::Ok : Status::OutOfMemory;
}

Status Painter::push_clip(const PathData& clip, const Matrix& ctm, Clip* out) {
  out->mask = allocate_view<uint8_t>(a_, uint64_t(target_->w) * uint64_t(target_->h));
  if (out->mask.empty()) [[unlikely]] return Status::OutOfMemory;
  out->mask.fill(0);
  out->bounds = IRect{};
  Polygons polys(a_);
  if (!flatten(clip, ctm, 0.2, true, &polys)) [[unlikely]] return Status::OutOfMemory;
  IRect area{0, 0, target_->w, target_->h};
  if (clip_) area = area.intersect(clip_->bounds);
  if (area.empty()) return Status::Ok;
  ClipSink sink(*out, clip_, target_->w);
  return raster_.fill(polys, clip.nonzero, area, sink) ? Status::Ok : Status::OutOfMemory;
}

Status Painter::draw_path(Ref e, const Matrix& ctm, uint32_t opacity) {
  const XmlTree& t = *e.tree;
  Value data;
  Status s = property(e, "Data", &data);
  if (s != Status::Ok) [[unlikely]] return s;
  PathData path(a_);
  s = geometry(e, data, &path);
  if (s != Status::Ok) [[unlikely]] return s;
  if (path.empty()) return Status::Ok;
  Point bmin, bmax;
  (void)path.bounds(&bmin, &bmax);
  const double tolerance = 0.2;   // device pixels
  Value fill_value, stroke_value;
  if ((s = property(e, "Fill", &fill_value)) != Status::Ok || (s = property(e, "Stroke", &stroke_value)) != Status::Ok) [[unlikely]] return s;
  if (fill_value.present) {
    Paint paint;
    s = make_paint(e, fill_value, ctm, bmin, bmax, 1, &paint);
    if (s != Status::Ok) [[unlikely]] return s;
    Polygons polys(a_);
    if (!flatten(path, ctm, tolerance, true, &polys)) [[unlikely]] return Status::OutOfMemory;
    s = fill(polys, path.nonzero, paint, opacity);
    if (s != Status::Ok) [[unlikely]] return s;
  }
  if (stroke_value.present) {
    Pen pen;
    StringView v;
    if (t.attribute(e.node, "StrokeThickness", &v) && (!parse_double(v, &pen.thickness) || pen.thickness < 0)) [[unlikely]] return Status::Damaged;
    if (t.attribute(e.node, "StrokeMiterLimit", &v) && (!parse_double(v, &pen.miter_limit) || pen.miter_limit < 1)) [[unlikely]] return Status::Damaged;
    if (t.attribute(e.node, "StrokeDashOffset", &v) && !parse_double(v, &pen.dash_offset)) [[unlikely]] return Status::Damaged;
    auto cap = [&](StringView name, LineCap* out) {
      StringView c;
      if (!t.attribute(e.node, name, &c)) return true;
      c = c.trimmed();
      if (c.equals("Flat")) *out = LineCap::Flat;
      else if (c.equals("Round")) *out = LineCap::Round;
      else if (c.equals("Square")) *out = LineCap::Square;
      else if (c.equals("Triangle")) *out = LineCap::Triangle;
      else return false;
      return true;
    };
    if (!cap("StrokeStartLineCap", &pen.start_cap) || !cap("StrokeEndLineCap", &pen.end_cap) || !cap("StrokeDashCap", &pen.dash_cap)) [[unlikely]] return Status::Damaged;
    if (t.attribute(e.node, "StrokeLineJoin", &v)) {
      v = v.trimmed();
      if (v.equals("Miter")) pen.join = LineJoin::Miter;
      else if (v.equals("Bevel")) pen.join = LineJoin::Bevel;
      else if (v.equals("Round")) pen.join = LineJoin::Round;
      else [[unlikely]] return Status::Damaged;
    }
    if (t.attribute(e.node, "StrokeDashArray", &v)) {
      double d;
      while (parse_number(&v, &d)) {
        if (d < 0) [[unlikely]] return Status::Damaged;
        if (pen.dash_count < 32) pen.dashes[pen.dash_count++] = d;
      }
      if (!v.trimmed().empty()) [[unlikely]] return Status::Damaged;
    }
    Paint paint;
    const double half = pen.thickness / 2;
    s = make_paint(e, stroke_value, ctm, Point{bmin.x - half, bmin.y - half}, Point{bmax.x + half, bmax.y + half}, 1, &paint);
    if (s != Status::Ok) [[unlikely]] return s;
    const double scale = ctm.max_scale();
    Polygons outline(a_);
    if (!stroke_path(path, pen, tolerance / (scale > 1e-9 ? scale : 1e-9), a_, &outline)) [[unlikely]] return Status::OutOfMemory;
    for (Point& p : outline.points.view()) p = ctm.apply(p);
    s = fill(outline, true, paint, opacity);
    if (s != Status::Ok) [[unlikely]] return s;
  }
  return Status::Ok;
}

namespace {

// A glyph's outline (font units, y up) into `out`, through `m` (from font units).
bool add_outline(const font::Outline& o, const Matrix& m, PathData* out) {
  uint32_t first = 0;
  const ArrayView<const font::OutlinePoint> pts = o.points.view();
  for (const uint32_t last : o.contour_ends) {
    if (last >= pts.size() || last < first) return false;
    const uint32_t n = last - first + 1;
    auto at = [&](uint32_t i) {
      const font::OutlinePoint& p = pts[first + (i % n)];
      return m.apply(Point{static_cast<double>(p.x), static_cast<double>(p.y)});
    };
    auto on = [&](uint32_t i) { return pts[first + (i % n)].on_curve; };
    auto mid = [](Point a, Point b) { return Point{(a.x + b.x) / 2, (a.y + b.y) / 2}; };
    // Start at an on-curve point (or between two off-curve ones).
    uint32_t s = 0;
    while (s < n && !on(s)) ++s;
    Point start = s < n ? at(s) : mid(at(0), at(1));
    if (s == n) s = 0;
    if (n >= 2 || s < n) {
      if (!out->move_to(start)) return false;
      Point control{};
      bool pending = false;
      for (uint32_t k = 1; k <= n; ++k) {
        const uint32_t i = s + k;
        const Point p = at(i);
        if (on(i)) {
          if (pending ? !out->quad_to(control, p) : !out->line_to(p)) return false;
          pending = false;
        } else {
          if (pending && !out->quad_to(control, mid(control, p))) return false;
          control = p;
          pending = true;
        }
      }
      if (pending && !out->quad_to(control, start)) return false;
      if (!out->close()) return false;
    }
    first = last + 1;
  }
  return true;
}

bool decode_utf8(StringView s, List<uint32_t>* out) {
  for (uint64_t i = 0; i < s.size();) {
    const uint8_t c = static_cast<uint8_t>(s[i]);
    uint32_t cp = 0xFFFD, len = 1;
    if (c < 0x80) cp = c;
    else if ((c >> 5) == 6 && i + 1 < s.size()) cp = (c & 0x1F) << 6 | (static_cast<uint8_t>(s[i + 1]) & 0x3F), len = 2;
    else if ((c >> 4) == 14 && i + 2 < s.size()) cp = (c & 0x0F) << 12 | (static_cast<uint8_t>(s[i + 1]) & 0x3F) << 6 | (static_cast<uint8_t>(s[i + 2]) & 0x3F), len = 3;
    else if ((c >> 3) == 30 && i + 3 < s.size())
      cp = (c & 0x07) << 18 | (static_cast<uint8_t>(s[i + 1]) & 0x3F) << 12 | (static_cast<uint8_t>(s[i + 2]) & 0x3F) << 6 | (static_cast<uint8_t>(s[i + 3]) & 0x3F), len = 4;
    if (!out->push_back(cp)) return false;
    i += len;
  }
  return true;
}

}  // namespace

Status Painter::draw_glyphs(Ref e, const Matrix& ctm, uint32_t opacity) {
  const XmlTree& t = *e.tree;
  StringView v;
  double size = 0, ox = 0, oy = 0;
  if (!t.attribute(e.node, "FontRenderingEmSize", &v) || !parse_double(v, &size) || size < 0) [[unlikely]] return Status::Damaged;
  if (!t.attribute(e.node, "OriginX", &v) || !parse_double(v, &ox)) [[unlikely]] return Status::Damaged;
  if (!t.attribute(e.node, "OriginY", &v) || !parse_double(v, &oy)) [[unlikely]] return Status::Damaged;
  if (!t.attribute(e.node, "FontUri", &v)) [[unlikely]] return Status::Damaged;
  String font_part(a_), fragment(a_);
  if (!resolve_part_uri(e.part, v, &font_part, &fragment)) [[unlikely]] return Status::Damaged;
  int64_t bidi = 0;
  if (t.attribute(e.node, "BidiLevel", &v)) {
    double b;
    if (!parse_double(v, &b) || b < 0 || b > 61) [[unlikely]] return Status::Damaged;
    bidi = static_cast<int64_t>(b);
  }
  bool sideways = false, italic = false, bold = false;
  if (t.attribute(e.node, "IsSideways", &v) && !parse_bool(v, &sideways)) [[unlikely]] return Status::Damaged;
  if (t.attribute(e.node, "StyleSimulations", &v)) {
    v = v.trimmed();
    italic = v.equals("ItalicSimulation") || v.equals("BoldItalicSimulation");
    bold = v.equals("BoldSimulation") || v.equals("BoldItalicSimulation");
    if (!italic && !bold && !v.equals("None")) [[unlikely]] return Status::Damaged;
  }
  Value fill_value;
  Status s = property(e, "Fill", &fill_value);
  if (s != Status::Ok) [[unlikely]] return s;
  if (size == 0) return Status::Ok;
  const font::TrueTypeFont* face = nullptr;
  s = doc_.font(font_part.view(), &face);
  if (s != Status::Ok) [[unlikely]] return s;
  // The text.
  List<uint32_t> text(a_);
  if (t.attribute(e.node, "UnicodeString", &v)) {
    if (v.starts_with("{}")) v = v.substr(2);
    if (!decode_utf8(v, &text)) [[unlikely]] return Status::OutOfMemory;
  }
  StringView indices;
  const bool has_indices = t.attribute(e.node, "Indices", &indices);
  if (!has_indices && text.count() == 0) return Status::Ok;
  const double upem = face->units_per_em() ? face->units_per_em() : 1000;
  const double scale = size / upem;
  const struct {
    double ascent, descent;
  } metrics{static_cast<double>(face->metrics().ascent) * scale, static_cast<double>(face->metrics().descent) * scale};
  const bool rtl = (bidi & 1) != 0;
  PathData run(a_);
  run.nonzero = true;
  font::Outline outline(a_);
  double pen_x = ox;
  uint64_t char_at = 0;

  auto place = [&](uint32_t glyph, bool has_advance, double advance, double u, double vv) -> Status {
    const double natural = sideways ? metrics.ascent + metrics.descent : face->advance_units(glyph) * scale;
    const double adv = has_advance ? advance * size / 100 : natural;
    // Glyph space (font units, y up) to user space.
    Matrix g = Matrix::scale(scale, -scale);
    if (italic) g = g.then(Matrix{1, 0, -0.3639702, 1, 0, 0});   // 20 degrees to the right
    if (sideways) {
      // Turned a quarter counter-clockwise, its vertical middle on the baseline, its top at the pen.
      const double half = face->advance_units(glyph) * scale / 2;
      g = g.then(Matrix{0, -1, 1, 0, metrics.ascent, half});
    }
    const double x = rtl ? pen_x - adv - u * size / 100 : pen_x + u * size / 100;
    g = g.then(Matrix::translate(x, oy - vv * size / 100));
    outline.clear();
    if (!face->load_outline(glyph, &outline)) [[unlikely]] return Status::Damaged;
    if (!add_outline(outline, g, &run)) [[unlikely]] return Status::OutOfMemory;
    pen_x += rtl ? -adv : adv;
    return Status::Ok;
  };

  if (has_indices) {
    StringView rest = indices;
    StringView entry;
    uint32_t cluster_chars = 0, cluster_glyphs = 0, cluster_left = 0;
    uint64_t cluster_start = 0;
    while (rest.next_token(';', &entry)) {
      entry = entry.trimmed();
      if (entry.size() >= 1 && entry[0] == '(') {
        const uint64_t close = entry.find(')');
        if (close == StringView::npos) [[unlikely]] return Status::Damaged;
        StringView map = entry.substr(1, close - 1), cs, gs;
        double c = 1, g = 1;
        if (map.split_once(':', &cs, &gs)) {
          if (!parse_double(cs, &c) || !parse_double(gs, &g)) [[unlikely]] return Status::Damaged;
        } else if (!parse_double(map, &c)) [[unlikely]] {
          return Status::Damaged;
        }
        if (c < 1 || g < 1 || c > 65535 || g > 65535) [[unlikely]] return Status::Damaged;
        cluster_chars = static_cast<uint32_t>(c);
        cluster_glyphs = static_cast<uint32_t>(g);
        cluster_left = cluster_glyphs;
        cluster_start = char_at;
        entry = entry.substr(close + 1);
      }
      // GlyphIndex, AdvanceWidth, uOffset, vOffset - each may be empty.
      StringView fields[4];
      uint32_t nf = 0;
      StringView f = entry, token;
      while (nf < 4 && f.next_token(',', &token)) fields[nf++] = token.trimmed();
      if (!f.empty()) [[unlikely]] return Status::Damaged;
      uint32_t glyph = 0;
      bool has_glyph = false;
      if (nf > 0 && !fields[0].empty()) {
        uint64_t gi = 0;
        if (!fields[0].parse_uint(&gi) || gi > 0xFFFF) [[unlikely]] return Status::Damaged;
        glyph = static_cast<uint32_t>(gi);
        has_glyph = true;
      }
      double adv = 0, u = 0, vv = 0;
      const bool has_adv = nf > 1 && !fields[1].empty();
      if (has_adv && !parse_double(fields[1], &adv)) [[unlikely]] return Status::Damaged;
      if (nf > 2 && !fields[2].empty() && !parse_double(fields[2], &u)) [[unlikely]] return Status::Damaged;
      if (nf > 3 && !fields[3].empty() && !parse_double(fields[3], &vv)) [[unlikely]] return Status::Damaged;
      // The character this glyph shows, when no index is given.
      if (!has_glyph) {
        uint64_t ch = char_at;
        if (cluster_left) ch = cluster_start + (cluster_glyphs - cluster_left);
        if (ch >= text.count()) {
          if (entry.empty() && nf == 0) continue;   // (an empty entry past the text: nothing)
          [[unlikely]] return Status::Damaged;
        }
        glyph = face->glyph_for_codepoint(text[ch]);
      }
      s = place(glyph, has_adv, adv, u, vv);
      if (s != Status::Ok) [[unlikely]] return s;
      if (cluster_left) {
        if (--cluster_left == 0) char_at = cluster_start + cluster_chars;
      } else {
        ++char_at;
      }
    }
  }
  // Characters past the indices are shown one glyph each.
  for (; char_at < text.count(); ++char_at) {
    s = place(face->glyph_for_codepoint(text[char_at]), false, 0, 0, 0);
    if (s != Status::Ok) [[unlikely]] return s;
  }
  if (run.empty() || !fill_value.present) return Status::Ok;
  Point bmin, bmax;
  (void)run.bounds(&bmin, &bmax);
  Paint paint;
  s = make_paint(e, fill_value, ctm, bmin, bmax, 1, &paint);
  if (s != Status::Ok) [[unlikely]] return s;
  Polygons polys(a_);
  if (!flatten(run, ctm, 0.1, true, &polys)) [[unlikely]] return Status::OutOfMemory;
  s = fill(polys, true, paint, opacity);
  if (s != Status::Ok || !bold) return s;
  // Bold simulation: the outline widened by 1% of the em size on each side.
  Pen pen;
  pen.thickness = size * 0.02;
  pen.join = LineJoin::Round;
  Polygons outline_polys(a_);
  const double sc = ctm.max_scale();
  if (!stroke_path(run, pen, 0.1 / (sc > 1e-9 ? sc : 1e-9), a_, &outline_polys)) [[unlikely]] return Status::OutOfMemory;
  for (Point& p : outline_polys.points.view()) p = ctm.apply(p);
  return fill(outline_polys, true, paint, opacity);
}

// Puts a group's layer onto the surface below it, through its opacity and opacity mask. (Kept out of draw_element, which recurses: the
// mask's gradient table would otherwise sit in every level's stack frame.)
[[gnu::noinline]] Status Painter::composite(Ref e, bool path, const Matrix& ctm, const Value& mask_value, double opacity, const Surface& layer, Surface& parent) {
  Paint mask;
  if (mask_value.present) {
    // The mask brush's box is the element's: for a Path its geometry, else the unit square.
    Point bmin{0, 0}, bmax{1, 1};
    if (path) {
      Value data;
      PathData pd(a_);
      if (property(e, "Data", &data) == Status::Ok && geometry(e, data, &pd) == Status::Ok) (void)pd.bounds(&bmin, &bmax);
    }
    const Status s = make_paint(e, mask_value, ctm, bmin, bmax, 1, &mask);
    if (s != Status::Ok) [[unlikely]] return s;
  }
  const uint32_t k = static_cast<uint32_t>(opacity * 255 + 0.5);
  const bool masked = mask_value.present, mask_none = mask.kind == Paint::Kind::None;
  for (int32_t y = layer.dirty.y0; y < layer.dirty.y1; ++y) {
    const uint32_t* src = layer.px.data() + uint64_t(y) * uint64_t(layer.pitch);
    uint32_t* dst = parent.px.data() + uint64_t(y) * uint64_t(parent.pitch);
    int32_t lo = layer.dirty.x1, hi = layer.dirty.x0;
    for (int32_t x = layer.dirty.x0; x < layer.dirty.x1; ++x) {
      const uint32_t p = src[x];
      if (p == 0) continue;
      uint32_t f = k;
      if (masked) f = mask_none ? 0 : div255(f * (mask.sample(x + 0.5, y + 0.5) >> 24));
      if (f == 0) continue;
      dst[x] = over(scale_px(p, f), dst[x]);
      lo = x < lo ? x : lo;
      hi = x + 1;
    }
    if (hi > lo) parent.touch(y, lo, hi);
  }
  return Status::Ok;
}

Status Painter::draw_element(Ref e, const Matrix& outer) {
  const XmlTree& t = *e.tree;
  const bool canvas = t.is(e.node, "Canvas") || t.is(e.node, "FixedPage"), path = t.is(e.node, "Path"), glyphs = t.is(e.node, "Glyphs");
  if (!canvas && !path && !glyphs) return Status::Ok;   // (an element that draws nothing: a ResourceDictionary, a brush)
  if (depth_ >= XpsPage::kMaxNesting) [[unlikely]] return Status::TooLarge;
  ++depth_;
  const Status result = draw_inside(e, outer, canvas, path);
  --depth_;
  return result;
}

Status Painter::draw_inside(Ref e, const Matrix& outer, bool canvas, bool path) {
  const XmlTree& t = *e.tree;
  Matrix local;
  Status s = transform_property(e, "RenderTransform", &local);
  if (s != Status::Ok) [[unlikely]] return s;
  const Matrix ctm = local.then(outer);
  StringView v;
  double opacity = 1;
  if (t.attribute(e.node, "Opacity", &v) && !parse_double(v, &opacity)) [[unlikely]] return Status::Damaged;
  opacity = clamp01(opacity);
  if (opacity == 0) return Status::Ok;
  Value mask_value, clip_value;
  if ((s = property(e, "OpacityMask", &mask_value)) != Status::Ok || (s = property(e, "Clip", &clip_value)) != Status::Ok) [[unlikely]] return s;
  // The clip.
  Clip clip;
  const Clip* saved_clip = clip_;
  if (clip_value.present) {
    PathData geometry_path(a_);
    s = geometry(e, clip_value, &geometry_path);
    if (s != Status::Ok) [[unlikely]] return s;
    s = push_clip(geometry_path, ctm, &clip);
    if (s != Status::Ok) [[unlikely]] {
      release_view(a_, clip.mask);
      return s;
    }
    clip_ = &clip;
  }
  // A group when the opacity or a mask must apply to everything inside as one.
  bool fill_and_stroke = false;
  if (path) {
    Value f, st;
    if ((s = property(e, "Fill", &f)) != Status::Ok || (s = property(e, "Stroke", &st)) != Status::Ok) [[unlikely]] return s;
    fill_and_stroke = f.present && st.present;
  }
  const bool group = mask_value.present || (opacity < 1 && (canvas || fill_and_stroke));
  Surface layer;
  Surface* parent = target_;
  if (group) {
    if (layers_ >= XpsPage::kMaxLayers) [[unlikely]] {
      clip_ = saved_clip;
      release_view(a_, clip.mask);
      return Status::TooLarge;
    }
    layer.px = allocate_view<uint32_t>(a_, uint64_t(parent->w) * uint64_t(parent->h));
    if (layer.px.empty()) [[unlikely]] {
      clip_ = saved_clip;
      release_view(a_, clip.mask);
      return Status::OutOfMemory;
    }
    layer.px.fill(0);
    layer.w = parent->w;
    layer.h = parent->h;
    layer.pitch = parent->w;
    target_ = &layer;
    ++layers_;
  }
  const uint32_t element_opacity = group ? 255 : static_cast<uint32_t>(opacity * 255 + 0.5);
  if (canvas) s = draw_children(e, ctm);
  else if (path) s = draw_path(e, ctm, element_opacity);
  else s = draw_glyphs(e, ctm, element_opacity);
  if (group) {
    --layers_;
    target_ = parent;
    if (s == Status::Ok && !layer.dirty.empty()) s = composite(e, path, ctm, mask_value, opacity, layer, *parent);
    release_view(a_, layer.px);
  }
  clip_ = saved_clip;
  release_view(a_, clip.mask);
  return s;
}

Status XpsPage::render(const Matrix& page_to_device, const RenderTarget& target) {
  if (!impl_ || !target.valid()) [[unlikely]] return Status::BadArgument;
  if (target.width > 0x7FFFFFF || target.height > 0x7FFFFFF) [[unlikely]] return Status::TooLarge;
  Surface surface{target.pixels, static_cast<int32_t>(target.width), static_cast<int32_t>(target.height), static_cast<int32_t>(target.pitch), {}};
  Painter painter(document_, *impl_, surface, 0);
  return painter.draw_element(Ref{&impl_->tree, impl_->tree.root(), impl_->part.view()}, page_to_device);
}

}  // namespace document::xps
