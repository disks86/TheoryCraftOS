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

#include "VideoEditor/Render.hpp"

namespace videoedit {

namespace {

constexpr uint32_t kNoTransition = UINT32_MAX;
constexpr uint32_t kBlack = 0xFF000000;

// Brightness and contrast as one table for the three colours, and the saturation.
struct ColorTable {
  uint8_t lut[256];
  int32_t saturation = 100;
  bool identity = true;
};

void make_table(const Effects& fx, ColorTable* t) {
  const int32_t c = fx.contrast, b = fx.brightness * 255 / 100;
  // Contrast stretches the values away from (or towards) the middle: -100 makes everything grey, +100 ten times steeper.
  const int32_t factor = c >= 0 ? 256 * 100 / (100 - c * 9 / 10) : 256 * (100 + c) / 100;
  for (int32_t v = 0; v < 256; ++v) {
    int32_t x = (((v - 128) * factor) >> 8) + 128 + b;
    x = x < 0 ? 0 : x;
    x = x > 255 ? 255 : x;
    t->lut[v] = static_cast<uint8_t>(x);
  }
  t->saturation = fx.saturation;
  t->identity = c == 0 && b == 0 && fx.saturation == 100;
}

// The colours of one pixel through the table.
inline uint32_t recolor(uint32_t p, const ColorTable& t) {
  int32_t r = t.lut[(p >> 16) & 0xFF], g = t.lut[(p >> 8) & 0xFF], b = t.lut[p & 0xFF];
  const int32_t luma = (77 * r + 150 * g + 29 * b) >> 8;
  r = luma + (r - luma) * t.saturation / 100;
  g = luma + (g - luma) * t.saturation / 100;
  b = luma + (b - luma) * t.saturation / 100;
  r = r < 0 ? 0 : r > 255 ? 255 : r;
  g = g < 0 ? 0 : g > 255 ? 255 : g;
  b = b < 0 ? 0 : b > 255 ? 255 : b;
  return (p & 0xFF000000u) | static_cast<uint32_t>(r) << 16 | static_cast<uint32_t>(g) << 8 | static_cast<uint32_t>(b);
}

// a + (b - a) * f / 256 for the four bytes of two pixels at once (f 0 .. 256).
inline uint32_t lerp_pixel(uint32_t a, uint32_t b, uint32_t f) {
  const uint32_t g = 256 - f;
  const uint32_t rb = (((a & 0x00FF00FFu) * g + (b & 0x00FF00FFu) * f) >> 8) & 0x00FF00FFu;
  const uint32_t ag = (((a >> 8) & 0x00FF00FFu) * g + ((b >> 8) & 0x00FF00FFu) * f) & 0xFF00FF00u;
  return rb | ag;
}

// `s` over the opaque `d` with weight a (0 .. 256).
inline uint32_t blend(uint32_t d, uint32_t s, uint32_t a) {
  const uint32_t rb = (((s & 0x00FF00FFu) * a + (d & 0x00FF00FFu) * (256 - a)) >> 8) & 0x00FF00FFu;
  const uint32_t g = (((s & 0x0000FF00u) * a + (d & 0x0000FF00u) * (256 - a)) >> 8) & 0x0000FF00u;
  return 0xFF000000u | rb | g;
}

struct Box {
  int64_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;
  bool empty() const { return x1 <= x0 || y1 <= y0; }
};

Box intersect(Box a, Box b) { return {a.x0 > b.x0 ? a.x0 : b.x0, a.y0 > b.y0 ? a.y0 : b.y0, a.x1 < b.x1 ? a.x1 : b.x1, a.y1 < b.y1 ? a.y1 : b.y1}; }

// Where a source of sw x sh lands in a frame of w x h: fitted (its shape kept), then sized and moved by the effects.
Box place(uint32_t w, uint32_t h, uint32_t sw, uint32_t sh, const Effects& fx) {
  int64_t fw = 0, fh = 0;
  if (int64_t{w} * sh <= int64_t{h} * sw) {
    fw = w;
    fh = int64_t{sh} * w / sw;
  } else {
    fh = h;
    fw = int64_t{sw} * h / sh;
  }
  int64_t dw = fw * fx.scale / 100, dh = fh * fx.scale / 100;
  dw = dw < 1 ? 1 : dw;
  dh = dh < 1 ? 1 : dh;
  const int64_t x = (int64_t{w} - dw) / 2 + int64_t{fx.offset_x} * w / 100, y = (int64_t{h} - dh) / 2 + int64_t{fx.offset_y} * h / 100;
  return {x, y, x + dw, y + dh};
}

// Where in a source of `size` pixels the middle of the n-th of `span` destination pixels is, in 1/256 pixel (clamped to the source).
inline uint32_t source_at(int64_t n, int64_t span, uint32_t size) {
  int64_t u = ((2 * n + 1) * int64_t{size} * 128) / span - 128;
  const int64_t last = (int64_t{size} - 1) * 256;
  u = u < 0 ? 0 : u > last ? last : u;
  return static_cast<uint32_t>(u);
}

// Lays `src` on `dst` over `dest` (where all of the source goes, perhaps partly outside), only inside `cut`, with weight `alpha` (0 .. 256).
// Bilinear: each destination pixel is the mix of the four source pixels around its middle.
bool lay(const graphics::Surface& dst, const graphics::Surface& src, Box dest, Box cut, const ColorTable& table, uint32_t alpha, List<uint32_t>& map) {
  const Box area = intersect(intersect(dest, cut), {0, 0, dst.width, dst.height});
  if (area.empty() || alpha == 0 || !src.valid() || src.pixels.empty()) return true;
  const int64_t dw = dest.x1 - dest.x0, dh = dest.y1 - dest.y0;
  const uint64_t columns = static_cast<uint64_t>(area.x1 - area.x0);
  if (map.count() < columns && !map.resize(columns)) [[unlikely]] return false;
  ArrayView<uint32_t> xs = map.view().first(columns);
  for (uint64_t i = 0; i < columns; ++i) xs[i] = source_at(area.x0 + static_cast<int64_t>(i) - dest.x0, dw, src.width);
  const uint32_t last_x = src.width - 1;
  for (int64_t y = area.y0; y < area.y1; ++y) {
    const uint32_t v = source_at(y - dest.y0, dh, src.height);
    const uint32_t sy = v >> 8, fy = v & 0xFF;
    const uint32_t sy1 = sy + (sy < src.height - 1);
    ArrayView<const uint32_t> top = src.pixels.subview(uint64_t{sy} * src.pitch, src.width);
    ArrayView<const uint32_t> bottom = src.pixels.subview(uint64_t{sy1} * src.pitch, src.width);
    ArrayView<uint32_t> out = dst.pixels.subview(static_cast<uint64_t>(y) * dst.pitch + static_cast<uint64_t>(area.x0), columns);
    for (uint64_t i = 0; i < columns; ++i) {
      const uint32_t u = xs[i], sx = u >> 8, fx = u & 0xFF;
      const uint32_t sx1 = sx + (sx < last_x);
      uint32_t p = lerp_pixel(lerp_pixel(top[sx], top[sx1], fx), lerp_pixel(bottom[sx], bottom[sx1], fx), fy);
      if (!table.identity) p = recolor(p, table);
      const uint32_t a = (p >> 24) * alpha >> 8;
      out[i] = blend(out[i], p, a + (a >> 7));
    }
  }
  return true;
}

// A plain colour over `dest` inside `cut`.
void fill(const graphics::Surface& dst, Box dest, Box cut, uint32_t color, uint32_t alpha) {
  const Box area = intersect(intersect(dest, cut), {0, 0, dst.width, dst.height});
  const uint32_t a0 = (color >> 24) * alpha >> 8, a = a0 + (a0 >> 7);
  if (area.empty() || a == 0) return;
  for (int64_t y = area.y0; y < area.y1; ++y) {
    ArrayView<uint32_t> out = dst.pixels.subview(static_cast<uint64_t>(y) * dst.pitch + static_cast<uint64_t>(area.x0), static_cast<uint64_t>(area.x1 - area.x0));
    for (uint32_t& p : out) p = blend(p, color, a);
  }
}

// How far a clip is faded in or out at a frame (0 .. 256). As in Kdenlive, a fade of n frames goes from nothing on its first frame
// to all of the clip on its last (and the other way for a fade out): frame o of it shows o / (n - 1).
uint32_t fade_at(const Clip& c, int64_t frame) {
  const int64_t o = frame - c.position, left = c.length - 1 - o;
  int64_t f = 256;
  if (c.fx.fade_in > 0 && o < c.fx.fade_in) f = c.fx.fade_in > 1 ? o * 256 / (c.fx.fade_in - 1) : 0;
  if (c.fx.fade_out > 0 && left < c.fx.fade_out) {
    const int64_t out = c.fx.fade_out > 1 ? left * 256 / (c.fx.fade_out - 1) : 0;
    f = out < f ? out : f;
  }
  return static_cast<uint32_t>(f < 0 ? 0 : f);
}

uint64_t hash(uint64_t h, ConstByteView bytes) {
  for (const uint8_t b : bytes) h = (h ^ b) * 0x100000001b3ull;
  return h;
}

// Straight-alpha "over" of a colour with weight a (0 .. 255) onto a pixel of a transparent layer.
inline uint32_t over(uint32_t d, uint32_t color, uint32_t a) {
  const uint32_t da = d >> 24;
  const uint32_t oa = a + da * (255 - a) / 255;
  if (oa == 0) return 0;
  auto mix = [&](uint32_t shift) {
    const uint32_t c = (color >> shift) & 0xFF, dc = (d >> shift) & 0xFF;
    return (c * a + dc * da * (255 - a) / 255) / oa;
  };
  return oa << 24 | mix(16) << 16 | mix(8) << 8 | mix(0);
}

}  // namespace

int64_t sample_of_frame(const Project& project, int64_t frame) {
  const ProjectSettings& s = project.settings();
  return static_cast<int64_t>(static_cast<__int128>(frame) * s.fps_den * s.sample_rate / s.fps_num);
}

int64_t clip_media_us(const Project& project, const Clip& clip, int64_t frame) {
  const ProjectSettings& s = project.settings();
  // In 1/200 of a frame: where the clip starts in its media, and how far the start of this frame is from there at the clip's speed (as
  // MLT's timewarp counts: frame o shows the media at o x speed), and 1/200 of a frame more, so that a media frame that starts right
  // there is not missed by the rounding of its time (speeds are whole percents: the 1/200 never reaches the next frame).
  const __int128 steps = static_cast<__int128>(clip.in) * 200 + static_cast<__int128>(2 * (frame - clip.position)) * clip.speed + 1;
  return static_cast<int64_t>(steps * s.fps_den * 1000000 / (static_cast<__int128>(s.fps_num) * 200));
}

Renderer::Renderer(allocators::IAllocator& allocator, const MediaServices& services)
    : allocator_(allocator), pool_(allocator, services), titles_(allocator), map_x_(allocator), mix_(allocator), read_(allocator) {}

Renderer::~Renderer() = default;

void Renderer::forget(uint32_t media) {
  pool_.forget(media);
  for (uint64_t i = 0; i < titles_.count(); ++i) {
    if (titles_[i]->media == media) {
      static_cast<void>(titles_.remove_at(i));
      return;
    }
  }
}

bool Renderer::render_frame(const Project& project, int64_t frame, const graphics::Surface& target) {
  missing_ = 0;
  if (!target.valid() || target.pixels.empty()) [[unlikely]] return false;
  for (uint32_t y = 0; y < target.height; ++y) target.pixels.subview(uint64_t{y} * target.pitch, target.width).fill(kBlack);
  // From the bottom track up: the ones above are laid over the ones below.
  for (uint32_t i = project.track_count(); i-- > 0;) {
    const Track& t = project.track(i);
    if (t.kind != TrackKind::Video || t.hidden) continue;
    const Clip* c = project.clip_at(i, frame);
    if (!c) continue;
    const int64_t o = frame - c->position;
    if (c->transition_frames > 0 && o < c->transition_frames) {
      // (as Kdenlive's mixes go: MLT runs them to the first frame after them, so frame o of n shows o / (n + 1) of the new clip)
      const uint32_t progress = static_cast<uint32_t>(o * 256 / (c->transition_frames + 1));
      if (const Clip* before = project.adjoining_before(i, *c)) {
        if (!draw_clip(project, *before, frame, true, 256, kNoTransition, 0, target)) [[unlikely]] return false;
      }
      if (!draw_clip(project, *c, frame, false, 256, static_cast<uint32_t>(c->transition), progress, target)) [[unlikely]] return false;
    } else if (!draw_clip(project, *c, frame, false, 256, kNoTransition, 0, target)) [[unlikely]] {
      return false;
    }
  }
  return true;
}

bool Renderer::draw_clip(const Project& project, const Clip& clip, int64_t frame, bool extended, uint32_t extra_alpha, uint32_t transition, uint32_t progress,
                         const graphics::Surface& target) {
  const MediaItem* item = project.find_media(clip.media);
  if (!item) return true;
  const uint32_t w = target.width, h = target.height;
  uint32_t alpha = uint32_t{clip.fx.opacity} * 256 / 100;
  if (!extended) alpha = alpha * fade_at(clip, frame) >> 8;
  alpha = alpha * extra_alpha >> 8;
  Box cut{0, 0, w, h};
  const int64_t across = int64_t{w} * progress / 256, down = int64_t{h} * progress / 256;
  if (transition != kNoTransition) {
    switch (static_cast<TransitionKind>(transition)) {
      case TransitionKind::Dissolve: alpha = alpha * progress >> 8; break;
      case TransitionKind::WipeLeft: cut.x1 = across; break;
      case TransitionKind::WipeRight: cut.x0 = int64_t{w} - across; break;
      case TransitionKind::WipeUp: cut.y1 = down; break;
      case TransitionKind::WipeDown: cut.y0 = int64_t{h} - down; break;
      case TransitionKind::kCount: break;
    }
  }
  if (alpha == 0 || cut.empty()) return true;
  ColorTable table;
  make_table(clip.fx, &table);
  switch (item->kind) {
    case MediaKind::Color: {
      // (the colour of the table's effects too, so that brightness works on it like on a picture)
      const uint32_t color = table.identity ? item->color : recolor(item->color, table);
      fill(target, place(w, h, w, h, clip.fx), cut, color, alpha);
      return true;
    }
    case MediaKind::Title: {
      graphics::Surface layer;
      if (!title_picture(*item, w, h, &layer)) {
        ++missing_;
        return true;
      }
      return lay(target, layer, place(w, h, w, h, clip.fx), cut, table, alpha, map_x_);
    }
    case MediaKind::Video:
    case MediaKind::Picture: {
      MediaSource* source = pool_.get(*item);
      graphics::Surface picture;
      if (!source || !source->picture(clip_media_us(project, clip, frame), &picture)) {
        ++missing_;
        return true;
      }
      return lay(target, picture, place(w, h, picture.width, picture.height, clip.fx), cut, table, alpha, map_x_);
    }
    case MediaKind::Audio: return true;
  }
  return true;
}

font::FontHandle title_font(font::FontSet& fonts, const MediaItem& item, int32_t px) {
  font::FontQuery query;
  query.families = "sans-serif";
  query.default_generic = font::GenericFamily::SansSerif;
  query.weight = item.title.bold ? 700 : 400;
  query.size = font::fixed_from_px(px);
  return fonts.match(query);
}

TitleLayout layout_title(font::FontSet& fonts, const MediaItem& item, int64_t w, int64_t h) {
  TitleLayout l;
  int64_t px = int64_t{item.title.size} * h / 1080;
  l.px = static_cast<int32_t>(px < 4 ? 4 : px);
  const font::FontHandle handle = title_font(fonts, item, l.px);
  const font::ScaledMetrics metrics = fonts.metrics(handle);
  l.ascent = metrics.ascent / font::kFixedOne;
  l.line_height = metrics.line_spacing() / font::kFixedOne;
  l.line_height = l.line_height < 1 ? l.px : l.line_height;
  // The lines and their widths.
  const StringView text = item.text.view();
  uint32_t lines = 1;
  for (const char c : text) lines += c == '\n';
  StringView rest = text, line;
  while (rest.next_token('\n', &line)) {
    const int64_t width = fonts.measure(handle, line) / font::kFixedOne;
    l.widest = width > l.widest ? width : l.widest;
  }
  l.block = int64_t{lines} * l.line_height;
  l.margin_x = w * 5 / 100;
  const int64_t margin_y = h * 5 / 100;
  l.top = item.title.place == TextPlace::Top ? margin_y : item.title.place == TextPlace::Middle ? (h - l.block) / 2 : h - margin_y - l.block;
  const int64_t pad = l.px / 4;
  const int64_t x = item.title.align == TextAlign::Left ? l.margin_x : item.title.align == TextAlign::Center ? (w - l.widest) / 2 : w - l.margin_x - l.widest;
  l.box_x = x - pad;
  l.box_y = l.top - pad;
  l.box_w = l.widest + 2 * pad;
  l.box_h = l.block + 2 * pad;
  return l;
}

bool Renderer::title_picture(const MediaItem& item, uint32_t width, uint32_t height, graphics::Surface* out) {
  uint64_t key = hash(0xcbf29ce484222325ull, item.text.view().bytes());
  const uint32_t style[] = {item.title.color, item.title.box, item.title.size, item.title.bold, static_cast<uint32_t>(item.title.align), static_cast<uint32_t>(item.title.place)};
  for (const uint32_t v : style) {
    const uint8_t bytes[4] = {static_cast<uint8_t>(v), static_cast<uint8_t>(v >> 8), static_cast<uint8_t>(v >> 16), static_cast<uint8_t>(v >> 24)};
    key = hash(key, ConstByteView(bytes, 4));
  }
  TitleCache* cache = nullptr;
  for (UniquePointer<TitleCache>& t : titles_)
    if (t->media == item.id) cache = t.get();
  if (!cache) {
    UniquePointer<TitleCache> fresh = UniquePointer<TitleCache>::make(allocator_, allocator_);
    if (!fresh) [[unlikely]] return false;
    fresh->media = item.id;
    cache = fresh.get();
    if (!titles_.push_back(static_cast<UniquePointer<TitleCache>&&>(fresh))) [[unlikely]] return false;
  }
  const uint64_t pixels = uint64_t{width} * height;
  if (cache->key != key || cache->width != width || cache->height != height || cache->pixels.count() != pixels) {
    cache->key = 0;
    if (!cache->pixels.resize(pixels)) [[unlikely]] return false;
    cache->pixels.view().fill(0);
    cache->width = width;
    cache->height = height;
    out->pixels = cache->pixels.view();
    out->width = out->pitch = width;
    out->height = height;
    if (!draw_title_text(item, *out)) return false;
    cache->key = key;
  }
  out->pixels = cache->pixels.view();
  out->width = out->pitch = width;
  out->height = height;
  return true;
}

bool Renderer::draw_title_text(const MediaItem& item, const graphics::Surface& layer) {
  if (!fonts_) {
    fonts_ = UniquePointer<font::FontSet>::make(allocator_, allocator_);
    if (!fonts_ || !fonts_->add_bundled_fonts()) [[unlikely]] {
      fonts_.reset();
      return false;
    }
  }
  font::FontSet& fonts = *fonts_;
  const int64_t w = layer.width, h = layer.height;
  const TitleLayout l = layout_title(fonts, item, w, h);
  const font::FontHandle handle = title_font(fonts, item, l.px);
  const StringView text = item.text.view();
  font::GlyphRun run(allocator_);
  auto line_x = [&](int64_t width) {
    return item.title.align == TextAlign::Left ? l.margin_x : item.title.align == TextAlign::Center ? (w - width) / 2 : w - l.margin_x - width;
  };
  const Box all{0, 0, w, h};
  if (item.title.box >> 24) {
    const Box box = intersect({l.box_x, l.box_y, l.box_x + l.box_w, l.box_y + l.box_h}, all);
    for (int64_t y = box.y0; y < box.y1; ++y)
      for (int64_t x2 = box.x0; x2 < box.x1; ++x2) layer.pixels[static_cast<uint64_t>(y) * layer.pitch + static_cast<uint64_t>(x2)] = item.title.box;
  }
  const uint32_t color = item.title.color, color_alpha = color >> 24;
  StringView rest = text, line;
  for (uint32_t n = 0; rest.next_token('\n', &line); ++n) {
    if (!fonts.shape(handle, line, font::ShapeOptions(), &run)) [[unlikely]] return false;
    const int64_t baseline = l.top + int64_t{n} * l.line_height + l.ascent;
    font::Fixed pen = static_cast<font::Fixed>(line_x(run.width / font::kFixedOne) * font::kFixedOne);
    for (const font::ShapedGlyph& g : run.glyphs) {
      const font::Fixed at = pen + g.x_offset;
      pen += g.advance;
      if (g.face == font::FontSet::kFaceNone) continue;
      const font::GlyphBitmap* bitmap = fonts.glyph_bitmap(handle, g.face, g.glyph, static_cast<uint32_t>(at & 63) >> 4);
      if (!bitmap || bitmap->empty()) continue;
      const int64_t gx = (at >> 6) + bitmap->left, gy = baseline - g.y_offset / font::kFixedOne - bitmap->top;
      const Box area = intersect({gx, gy, gx + bitmap->width, gy + bitmap->height}, all);
      ConstByteView coverage = bitmap->pixels();
      for (int64_t y = area.y0; y < area.y1; ++y) {
        for (int64_t x = area.x0; x < area.x1; ++x) {
          const uint32_t cov = coverage[static_cast<uint64_t>(y - gy) * bitmap->pitch() + static_cast<uint64_t>(x - gx)];
          if (cov == 0) continue;
          uint32_t& p = layer.pixels[static_cast<uint64_t>(y) * layer.pitch + static_cast<uint64_t>(x)];
          p = over(p, color, cov * color_alpha / 255);
        }
      }
    }
  }
  return true;
}

// --- Sound

bool Renderer::render_sound(const Project& project, int64_t first, ArrayView<int16_t> out) {
  missing_ = 0;
  const uint64_t frames = out.size() / 2;
  if (frames == 0) return true;
  if (!mix_.resize(frames * 2)) [[unlikely]] return false;
  ArrayView<int32_t> acc = mix_.view().first(frames * 2);
  acc.fill(0);
  const int64_t last = first + static_cast<int64_t>(frames);
  for (uint32_t i = 0; i < project.track_count(); ++i) {
    const Track& t = project.track(i);
    if (t.muted) continue;
    for (const Clip& c : t.clips) {
      const int64_t start = sample_of_frame(project, c.position), end = sample_of_frame(project, c.end());
      if (start >= last) break;
      if (end <= first) continue;
      const MediaItem* item = project.find_media(c.media);
      if (!item || !item->has_audio || c.muted) continue;
      SoundTransition tr;
      tr.first = start;
      const Clip* before = nullptr;
      if (c.transition_frames > 0) {
        tr.samples = sample_of_frame(project, c.position + c.transition_frames) - start;
        tr.frames = c.transition_frames;
        before = project.adjoining_before(i, c);
        tr.mix = before != nullptr;
      }
      if (!mix_clip(project, c, first, start, end, tr, false, acc)) [[unlikely]] return false;
      // The clip before it plays on, going out, under the transition.
      if (before) {
        const MediaItem* before_item = project.find_media(before->media);
        if (before_item && before_item->has_audio && !before->muted && !mix_clip(project, *before, first, start, start + tr.samples, tr, true, acc)) [[unlikely]]
          return false;
      }
    }
  }
  for (uint64_t i = 0; i < frames * 2; ++i) {
    const int32_t v = acc[i];
    out[i] = static_cast<int16_t>(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
  }
  return true;
}

bool Renderer::mix_clip(const Project& project, const Clip& clip, int64_t window_first, int64_t span_first, int64_t span_end,
                        const SoundTransition& transition, bool outgoing, ArrayView<int32_t> acc) {
  const MediaItem* item = project.find_media(clip.media);
  MediaSource* source = item ? pool_.get(*item) : nullptr;
  if (!source || !source->has_sound()) {
    ++missing_;
    return true;
  }
  const ProjectSettings& s = project.settings();
  const int64_t window_end = window_first + static_cast<int64_t>(acc.size() / 2);
  int64_t from = span_first > window_first ? span_first : window_first;
  const int64_t to = span_end < window_end ? span_end : window_end;
  if (from >= to) return true;
  const int64_t clip_start = sample_of_frame(project, clip.position), clip_end = sample_of_frame(project, clip.end());
  const int64_t fade_in = clip.fx.fade_in ? sample_of_frame(project, clip.position + clip.fx.fade_in) - clip_start : 0;
  const int64_t fade_out = clip.fx.fade_out ? clip_end - sample_of_frame(project, clip.end() - clip.fx.fade_out) : 0;
  // Fades go as MLT's volume filter takes them (Kdenlive's fadein and fadeout): frame k of an n-frame fade is at k / (n - 1), and
  // the gain runs from one frame's value to the next over the frame's samples, so t samples in it is at (t - f) / (total - f), f being
  // a frame's samples: silent through the first frame, all there at the end of the last.
  const int64_t in_frame = clip.fx.fade_in ? fade_in / clip.fx.fade_in : 0, out_frame = clip.fx.fade_out ? fade_out / clip.fx.fade_out : 0;
  const int64_t fade_out_start = clip_end - fade_out;
  // A transition goes as MLT's mix does over Kdenlive's n + 1 frames (the sound of a transition over the tracks below is written to
  // go the same way): frame k is at k / (n + 1), reached from the frame before's value over the frame's samples, so t samples in it
  // is at (t - f) / (n + 1) f. A mix's new clip is still coming in through the frame after the transition (the clip before has
  // ended there), and is all there after it.
  const int64_t t_frame = transition.frames > 0 ? transition.samples / transition.frames : 0;
  const int64_t t_span = transition.samples + (transition.mix && !outgoing ? t_frame : 0), t_whole = transition.samples + t_frame;
  const uint64_t rate = source->sample_rate();
  // The place in the media of sample `n` of the timeline, in 1/2^32 media sample frames:
  //   (in * den * rate * 100 * project_rate + (n - clip_start) * speed * rate * num) * 2^32 / (num * 100 * project_rate)
  const __int128 denominator = static_cast<__int128>(s.fps_num) * 100 * s.sample_rate;
  const __int128 base = static_cast<__int128>(clip.in) * s.fps_den * rate * 100 * s.sample_rate;
  const __int128 per_sample = static_cast<__int128>(clip.speed) * rate * s.fps_num;
  const uint64_t step = static_cast<uint64_t>((static_cast<__int128>(clip.speed) * rate << 32) / (uint64_t{100} * s.sample_rate));
  const int64_t volume = int64_t{clip.fx.volume} * 65536 / 100;

  while (from < to) {
    // A piece at a time, so that what is read from the media stays small.
    int64_t count = to - from;
    count = count > 1024 ? 1024 : count;
    const uint64_t most = step ? (uint64_t{65536} << 32) / step : 1024;
    count = static_cast<int64_t>(static_cast<uint64_t>(count) > most ? (most ? most : 1) : static_cast<uint64_t>(count));
    const __int128 position = ((base + static_cast<__int128>(from - clip_start) * per_sample) << 32) / denominator;
    const int64_t src_first = static_cast<int64_t>(position >> 32);
    const uint64_t frac0 = static_cast<uint64_t>(position & 0xFFFFFFFFu);
    const uint64_t needed = ((frac0 + static_cast<uint64_t>(count - 1) * step) >> 32) + 2;
    if (read_.count() < needed * 2 && !read_.resize(needed * 2)) [[unlikely]] return false;
    ArrayView<int16_t> media = read_.view().first(needed * 2);
    const uint32_t got = src_first >= 0 ? source->read_sound(static_cast<uint64_t>(src_first), media) : 0;
    if (got < needed) media.subview(uint64_t{got} * 2).fill(0);
    for (int64_t j = 0; j < count; ++j) {
      const int64_t n = from + j;
      int64_t gain = volume;
      if (!outgoing) {
        if (n - clip_start < fade_in) {
          const int64_t t = n - clip_start - in_frame, span = fade_in - in_frame;
          gain = t <= 0 || span <= 0 ? 0 : gain * t / span;
        }
        if (n >= fade_out_start) {
          const int64_t t = n - fade_out_start - out_frame, span = fade_out - out_frame;
          gain = span <= 0 ? 0 : t <= 0 ? gain : gain * (span - t) / span;
        }
      }
      const int64_t into = n - transition.first;
      if (transition.samples > 0 && into >= 0 && into < t_span) {
        const int64_t p = into > t_frame ? (into - t_frame) * 65536 / t_whole : 0;
        gain = gain * (outgoing ? 65536 - p : p) >> 16;
      }
      if (gain <= 0) continue;
      const uint64_t rel = frac0 + static_cast<uint64_t>(j) * step;
      const uint64_t k = rel >> 32;
      const int64_t f = static_cast<int64_t>((rel >> 16) & 0xFFFF);
      const uint64_t at = static_cast<uint64_t>(n - window_first) * 2;
      for (uint64_t ch = 0; ch < 2; ++ch) {
        const int64_t a = media[k * 2 + ch], b = media[k * 2 + 2 + ch];
        const int64_t v = a + ((b - a) * f >> 16);
        acc[at + ch] += static_cast<int32_t>(v * gain >> 16);
      }
    }
    from += count;
  }
  return true;
}

}  // namespace videoedit
