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

#include "Browser/Objects.hpp"

#include "Dom/Form.hpp"
#include "Browser/MseClip.hpp"
#include <initializer_list>
#include "Browser/Url.hpp"
#include "Media/ImageCodecs.hpp"

namespace browser {

namespace {

bool is_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }

int base64_value(char c) {
  if (c >= 'A' && c <= 'Z') return c - 'A';
  if (c >= 'a' && c <= 'z') return c - 'a' + 26;
  if (c >= '0' && c <= '9') return c - '0' + 52;
  if (c == '+' || c == '-') return 62;
  if (c == '/' || c == '_') return 63;
  return -1;
}

int hex_value(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

StringView attr(const dom::Node* n, const char* name) {
  StringView v;
  return dom::get_attribute(n, name, &v) ? v : StringView();
}

double parse_number(StringView text, bool* ok) {
  uint64_t i = 0;
  double whole = 0;
  bool any = false;
  while (i < text.size() && text[i] >= '0' && text[i] <= '9') {
    whole = whole * 10 + (text[i++] - '0');
    any = true;
  }
  if (i < text.size() && text[i] == '.') {
    ++i;
    double scale = 0.1;
    while (i < text.size() && text[i] >= '0' && text[i] <= '9') {
      whole += (text[i++] - '0') * scale;
      scale /= 10;
      any = true;
    }
  }
  *ok = any && i == text.size();
  return whole;
}

// Image types the codecs read.
bool supported_image_type(StringView type) {
  type = type.trimmed();
  if (type.empty()) return true;
  if (!type.starts_with("image/")) return false;
  const StringView sub = type.substr(6);
  for (const char* ok : {"png", "apng", "jpeg", "jpg", "pjpeg", "gif", "bmp", "x-bmp", "x-ms-bmp", "webp", "tiff", "x-tga", "x-targa", "qoi", "x-portable-pixmap", "x-portable-graymap", "x-portable-bitmap", "x-portable-anymap", "vnd.mozilla.apng", "svg+xml"})
    if (sub.equals_ignore_case(ok)) return true;
  return false;
}

bool supported_video_type(StringView type) {
  type = type.trimmed();
  if (type.empty()) return true;
  const uint64_t semi = type.find(';');
  if (semi != StringView::npos) type = type.first(semi).trimmed();
  for (const char* ok : {"video/mp4", "video/quicktime", "video/x-m4v", "video/x-msvideo", "video/avi", "video/msvideo", "video/webm", "video/x-matroska", "image/gif", "image/apng", "image/png", "image/webp", "video/x-yuv4mpeg", "application/dash+xml"})
    if (type.equals_ignore_case(ok)) return true;
  return false;
}

bool supported_audio_type(StringView type) {
  type = type.trimmed();
  if (type.empty()) return true;
  const uint64_t semi = type.find(';');
  if (semi != StringView::npos) type = type.first(semi).trimmed();
  for (const char* ok : {"audio/mpeg", "audio/mp3", "audio/mpeg3", "audio/x-mpeg", "audio/mp4", "audio/x-m4a", "audio/m4a", "audio/aac", "audio/aacp", "audio/ogg", "audio/vorbis",
                         "application/ogg", "audio/flac", "audio/x-flac", "audio/wav", "audio/wave", "audio/x-wav", "audio/vnd.wave", "audio/aiff", "audio/x-aiff", "audio/basic",
                         "audio/midi", "audio/x-midi", "audio/mid", "audio/sp-midi", "audio/webm", "audio/opus", "audio/x-matroska", "video/webm", "video/x-matroska"})
    if (type.equals_ignore_case(ok)) return true;
  return false;
}

// srcset: "a.png 1x, b.png 2x" or "s.png 400w, l.png 800w": the one for a display `viewport` pixels wide.
bool pick_srcset(StringView srcset, int32_t viewport, String* out) {
  struct Candidate {
    StringView url;
    double density;
    double width;
  };
  Candidate best{StringView(), 0, 0};
  bool have = false, use_width = false;
  uint64_t i = 0;
  Candidate candidate_storage[32];
  const ArrayView<Candidate> candidates(candidate_storage);
  uint32_t count = 0;
  while (i < srcset.size() && count < 32) {
    while (i < srcset.size() && (is_space(srcset[i]) || srcset[i] == ',')) ++i;
    const uint64_t start = i;
    while (i < srcset.size() && !is_space(srcset[i])) ++i;
    StringView url = srcset.substr(start, i - start);
    if (url.empty()) break;
    Candidate c{url, 1, 0};
    if (url.ends_with(',')) {
      while (url.ends_with(',')) url = url.first(url.size() - 1);
      c.url = url;
    } else {
      const uint64_t d0 = i;
      while (i < srcset.size() && srcset[i] != ',') ++i;
      const StringView desc = srcset.substr(d0, i - d0).trimmed();
      if (!desc.empty()) {
        bool ok;
        const double v = parse_number(desc.first(desc.size() - 1), &ok);
        if (ok && desc.ends_with('w')) {
          c.width = v;
          c.density = 0;
          use_width = true;
        } else if (ok && desc.ends_with('x')) {
          c.density = v;
        }
      }
    }
    if (!c.url.empty()) candidates[count++] = c;
  }
  for (uint32_t k = 0; k < count; ++k) {
    const Candidate& c = candidates[k];
    if (!have) {
      best = c;
      have = true;
      continue;
    }
    if (use_width) {
      const bool best_enough = best.width >= viewport, c_enough = c.width >= viewport;
      if (best_enough && c_enough ? c.width < best.width : (!best_enough && (c_enough || c.width > best.width))) best = c;
    } else {
      const bool best_enough = best.density >= 1, c_enough = c.density >= 1;
      if (best_enough && c_enough ? c.density < best.density : (!best_enough && (c_enough || c.density > best.density))) best = c;
    }
  }
  if (!have) return false;
  out->assign(best.url);
  return true;
}

// Scales a picture to w x h: the average of the source pixels that fall in a pixel when shrinking, bilinear when enlarging.
bool scale_pixels(const ImageSource& src, uint32_t w, uint32_t h, ArrayView<uint32_t> dst) {
  if (!src.valid() || w == 0 || h == 0 || dst.size() < uint64_t{w} * h) return false;
  const bool shrink_x = src.width > w, shrink_y = src.height > h;
  for (uint32_t j = 0; j < h; ++j) {
    const uint64_t y0 = uint64_t{j} * src.height / h;
    uint64_t y1 = (uint64_t{j + 1} * src.height + h - 1) / h;
    if (y1 <= y0) y1 = y0 + 1;
    for (uint32_t i = 0; i < w; ++i) {
      const uint64_t x0 = uint64_t{i} * src.width / w;
      uint64_t x1 = (uint64_t{i + 1} * src.width + w - 1) / w;
      if (x1 <= x0) x1 = x0 + 1;
      if (!shrink_x && !shrink_y) {
        // enlarging (or the same size): bilinear between the four nearest source pixels
        const double fx = (i + 0.5) * src.width / w - 0.5, fy = (j + 0.5) * src.height / h - 0.5;
        int64_t ix = static_cast<int64_t>(fx < 0 ? 0 : fx), iy = static_cast<int64_t>(fy < 0 ? 0 : fy);
        const double tx = fx < 0 ? 0 : fx - ix, ty = fy < 0 ? 0 : fy - iy;
        const int64_t ix1 = ix + 1 < src.width ? ix + 1 : ix, iy1 = iy + 1 < src.height ? iy + 1 : iy;
        const uint32_t p00 = src.pixels[static_cast<uint64_t>(iy) * src.pitch + static_cast<uint64_t>(ix)], p10 = src.pixels[static_cast<uint64_t>(iy) * src.pitch + static_cast<uint64_t>(ix1)];
        const uint32_t p01 = src.pixels[static_cast<uint64_t>(iy1) * src.pitch + static_cast<uint64_t>(ix)], p11 = src.pixels[static_cast<uint64_t>(iy1) * src.pitch + static_cast<uint64_t>(ix1)];
        if (p00 == p10 && p00 == p01 && p00 == p11) {
          dst[uint64_t{j} * w + i] = p00;
          continue;
        }
        const double w00 = (1 - tx) * (1 - ty), w10 = tx * (1 - ty), w01 = (1 - tx) * ty, w11 = tx * ty;
        const double a00 = (p00 >> 24) * w00, a10 = (p10 >> 24) * w10, a01 = (p01 >> 24) * w01, a11 = (p11 >> 24) * w11;
        const double a = a00 + a10 + a01 + a11;
        if (a < 0.5) {
          dst[uint64_t{j} * w + i] = 0;
          continue;
        }
        uint32_t out = static_cast<uint32_t>(a + 0.5) << 24;
        for (int shift = 16; shift >= 0; shift -= 8) {
          const double c = (((p00 >> shift) & 0xFF) * a00 + ((p10 >> shift) & 0xFF) * a10 + ((p01 >> shift) & 0xFF) * a01 + ((p11 >> shift) & 0xFF) * a11) / a;
          out |= static_cast<uint32_t>(c > 255 ? 255 : c + 0.5) << shift;
        }
        dst[uint64_t{j} * w + i] = out;
        continue;
      }
      uint64_t sa = 0, sr = 0, sg = 0, sb = 0, n = 0;
      for (uint64_t y = y0; y < y1 && y < src.height; ++y)
        for (uint64_t x = x0; x < x1 && x < src.width; ++x) {
          const uint32_t p = src.pixels[y * src.pitch + x];
          const uint32_t a = p >> 24;
          sa += a;
          sr += ((p >> 16) & 0xFF) * a;
          sg += ((p >> 8) & 0xFF) * a;
          sb += (p & 0xFF) * a;
          ++n;
        }
      if (n == 0 || sa == 0) {
        dst[uint64_t{j} * w + i] = 0;
        continue;
      }
      dst[uint64_t{j} * w + i] = (static_cast<uint32_t>((sa + n / 2) / n) << 24) | (static_cast<uint32_t>(sr / sa) << 16) | (static_cast<uint32_t>(sg / sa) << 8) | static_cast<uint32_t>(sb / sa);
    }
  }
  return true;
}

void format_time(double seconds, String* out) {
  const uint64_t s = seconds > 0 ? static_cast<uint64_t>(seconds) : 0;
  out->append_uint(s / 60);
  out->push_back(':');
  if (s % 60 < 10) out->push_back('0');
  out->append_uint(s % 60);
}

}  // namespace

bool decode_data_url(allocators::IAllocator& allocator, StringView url, ByteBuffer* out, String* media_type) {
  (void)allocator;
  if (!url.starts_with("data:")) return false;
  const uint64_t comma = url.find(',');
  if (comma == StringView::npos) return false;
  StringView head = url.substr(5, comma - 5);
  const StringView data = url.substr(comma + 1);
  bool base64 = false;
  const uint64_t semi = head.find(';');
  StringView type = semi == StringView::npos ? head : head.first(semi);
  if (semi != StringView::npos) {
    const StringView params = head.substr(semi + 1);
    base64 = params.equals_ignore_case("base64") || params.ends_with(";base64") || params.contains(";base64;") || params.starts_with("base64");
  }
  if (media_type) media_type->assign(type.empty() ? StringView("text/plain") : type);
  out->clear();
  if (base64) {
    uint32_t acc = 0;
    int bits = 0;
    for (uint64_t i = 0; i < data.size(); ++i) {
      char c = data[i];
      if (c == '=' || is_space(c)) continue;
      if (c == '%' && i + 2 < data.size() + 0 && hex_value(data[i + 1]) >= 0 && hex_value(data[i + 2]) >= 0) {
        c = static_cast<char>(hex_value(data[i + 1]) * 16 + hex_value(data[i + 2]));
        i += 2;
      }
      const int v = base64_value(c);
      if (v < 0) return false;
      acc = (acc << 6) | static_cast<uint32_t>(v);
      bits += 6;
      if (bits >= 8) {
        bits -= 8;
        if (!out->put8(static_cast<uint8_t>(acc >> bits))) return false;
        acc &= (1u << bits) - 1;
      }
    }
    return true;
  }
  for (uint64_t i = 0; i < data.size(); ++i) {
    uint8_t c = static_cast<uint8_t>(data[i]);
    if (c == '%' && i + 2 < data.size() + 0 && hex_value(data[i + 1]) >= 0 && hex_value(data[i + 2]) >= 0) {
      c = static_cast<uint8_t>(hex_value(data[i + 1]) * 16 + hex_value(data[i + 2]));
      i += 2;
    }
    if (!out->put8(c)) return false;
  }
  return true;
}

PageObjects::PageObjects(allocators::IAllocator& allocator)
    : allocator_(allocator), cache_(allocator), images_(allocator), videos_(allocator), canvases_(allocator), svgs_(allocator), css_images_(allocator), svg_pictures_(allocator), events_(allocator), mse_(allocator), eme_(allocator), blobs_(allocator) {}

PageObjects::~PageObjects() {
  for (uint64_t i = 0; i < images_.count(); ++i) release_scaled(&images_[i]->scaled);
  for (const auto& c : css_images_.view()) release_scaled(&c->scaled);
  for (uint64_t i = 0; i < videos_.count(); ++i) {
    release_scaled(&videos_[i]->scaled);
    release_scaled(&videos_[i]->poster_scaled);
    release_view(allocator_, videos_[i]->picture);
  }
}

void PageObjects::release_scaled(Scaled* s) {
  release_view(allocator_, s->pixels);
  s->width = s->height = 0;
  s->frame = 0xFFFFFFFFu;
}

PageObjects::ImageSlot* PageObjects::find_image(uint32_t serial) {
  for (uint64_t i = 0; i < images_.count(); ++i)
    if (images_[i]->serial == serial) return images_[i].get();
  return nullptr;
}
PageObjects::SvgSlot* PageObjects::find_svg(uint32_t serial) {
  for (uint64_t i = 0; i < svgs_.count(); ++i)
    if (svgs_[i]->serial == serial) return svgs_[i].get();
  return nullptr;
}

// The drawing an element is in, as a whole. One in a piece of the page in a drawing is a drawing of its own again.
static const dom::Node* outermost_svg(const dom::Node* n) {
  const dom::Node* outer = nullptr;
  for (const dom::Node* p = n; p; p = p->parent) {
    if (p->is_tag("foreignobject") && p != n) break;
    if (p->is_tag("svg")) outer = p;
  }
  return outer;
}

namespace {

// (only told apart from the one before: FNV-1a over where the parts are)
uint64_t part_places_hash(ArrayView<const DrawingPart> parts) {
  uint64_t h = 1469598103934665603ull;
  const auto mix = [&](uint64_t v) {
    h ^= v;
    h *= 1099511628211ull;
  };
  const auto bits = [](double d) { return __builtin_bit_cast(uint64_t, d); };
  for (const DrawingPart& p : parts) {
    mix(p.element), mix(bits(p.width)), mix(bits(p.height)), mix(uint64_t{p.clips} | uint64_t{p.drawing_clips} << 1);
    for (const double m : p.matrix) mix(bits(m));
  }
  return h;
}

}  // namespace

bool PageObjects::drawing_parts(const dom::Node* svg, List<DrawingPart>* out) {   // (asked when boxes are made, also before the drawing was shown once)
  Lock lock(*this);
  // where they are at this moment of the drawing's animations (an animated transform around one moves it)
  SvgSlot* slot = svg->owner && dom::is_connected(svg) ? drawing_of(*svg->owner, svg) : nullptr;
  slot = slot && slot->serial == svg->serial ? slot : nullptr;
  {
    const SvgMoment moment(allocator_, slot && !slot->motion.empty() ? &slot->motion : nullptr, styles_);
    if (!svg_parts(allocator_, svg, out, styles_, fonts_)) [[unlikely]] return false;
  }
  if (slot) {
    slot->has_parts = !out->empty();
    slot->part_places = part_places_hash(out->view());
  }
  return true;
}

class PageObjects::SvgPictures final : public ISvgPictures {
 public:
  SvgPictures(PageObjects& objects, IObjectEnvironment& env, StringView base) : objects_(objects), env_(env), base_(base) {}
  bool svg_picture(const dom::Node* element, StringView address, ImageSource* out) override { return objects_.svg_picture(element, address, env_, base_, out); }

 private:
  PageObjects& objects_;
  IObjectEnvironment& env_;
  StringView base_;
};

bool PageObjects::svg_picture(const dom::Node* element, StringView address, IObjectEnvironment& env, StringView base, ImageSource* out) {
  String absolute(allocator_);
  bool failed = false;
  int32_t at = -1;
  if (address.starts_with("data:") || address.starts_with("blob:") ? absolute.assign(address) : resolve_reference(allocator_, base, address, &absolute)) at = load_image_url(env, absolute.view(), element->is_tag("image") ? cors_setting_of(element) : CorsSetting::None, &failed);
  else failed = absolute.assign(address);
  if (element->is_tag("image") && (at >= 0 || failed)) {   // (each address is told of once)
    SvgPicture* known = nullptr;
    for (SvgPicture& p : svg_pictures_) known = p.serial == element->serial ? &p : known;
    if (!known || !known->url.view().equals(absolute.view())) {
      if (!known) {
        SvgPicture fresh(allocator_);
        fresh.serial = element->serial;
        if (svg_pictures_.push_back(util::move(fresh))) known = &svg_pictures_[svg_pictures_.count() - 1];
      }
      if (known && known->url.assign(absolute.view())) queue(element->serial, at >= 0 ? "load" : "error");
    }
  }
  if (at < 0) return false;
  CachedImage& entry = *cache_[static_cast<uint64_t>(at)];
  if (entry.released && entry.held != 0 && make_room(entry.held, at)) {   // (given back while nothing drew it: the drawing wants it now)
    if (decode_entry(entry, env) && entry.held <= kMaxTotalImagePixels - image_pixels_) image_pixels_ += entry.held;
    else drop_pixels(entry);   // (not counted yet)
  }
  const media::Image& image = entry.image;
  *out = {image.frame(0), image.width(), image.height(), image.width()};
  return out->valid();
}

SharedPointer<const paint::IGroupEffect> PageObjects::group_effect(const dom::Node* element, const Style& style, const StyleSheet& sheet, const paint::EffectBoxes& boxes, const paint::IRect& drawn,
                                                                    ISvgStyles* styles, IObjectEnvironment& env, StringView base) {
  Lock lock(*this);
  SvgPictures pictures(*this, env, base);
  return make_group_effect(allocator_, element, style, sheet, boxes, drawn, styles, fonts_, &pictures);
}

// An <svg> of the page: drawn again whenever the document has changed.
void PageObjects::sync_svg(dom::Document& doc, dom::Node* n, ISvgStyles* styles, IObjectEnvironment& env, StringView base) {
  if (outermost_svg(n) != n) return;   // (inside another svg: that one draws it)
  if (!dom::is_connected(n)) return;
  SvgSlot* slot = find_svg(n->serial);
  if (!slot) {
    auto fresh = UniquePointer<SvgSlot>::make(allocator_, allocator_);
    if (!fresh || !svgs_.push_back(util::move(fresh))) return;
    slot = svgs_[svgs_.count() - 1].get();
    slot->serial = n->serial;
    slot->clock_ms = now_ms_;
  }
  slot->seen = true;
  const uint64_t fonts = fonts_ ? fonts_->fonts_version() : 0;
  const uint64_t parts = part_pictures_ ? part_pictures_->fingerprint(n) : 0;
  if (slot->version == doc.version() && slot->fonts == fonts && slot->parts == parts && slot->bitmap) return;
  uint32_t w, h;
  svg_natural_size(n, &w, &h);
  if (uint64_t{w} * h > 4u << 20) return;
  if (slot->motion_version != doc.version()) {
    if (!slot->motion.read(n)) [[unlikely]] return;
    slot->motion_version = doc.version();
  }
  move_svg(*slot);
  slot->fonts = fonts;
  slot->parts = parts;
  slot->width = w;
  slot->height = h;
  slot->version = doc.version();
  paint_svg(*slot, n, styles, env, base);
  dirty_ = true;
}

// Moves the animations of a drawing along to now, and has the page hear of what happened.
void PageObjects::move_svg(SvgSlot& slot) {
  const uint64_t gone = slot.clock_ms && now_ms_ > slot.clock_ms ? now_ms_ - slot.clock_ms : 0;
  slot.clock_ms = now_ms_;
  if (slot.motion.empty() && gone == 0) return;
  slot.motion.advance(slot.motion.time() + static_cast<double>(gone) / 1000);
  SvgMotion::News news;
  while (slot.motion.take_news(&news)) queue(news.serial, news.type);
}

void PageObjects::paint_svg(SvgSlot& slot, dom::Node* n, ISvgStyles* styles, IObjectEnvironment& env, StringView base) {
  auto bitmap = UniquePointer<CanvasBitmap>::make(allocator_, allocator_, slot.width, slot.height);
  if (!bitmap || !bitmap->valid()) return;
  SvgPictures pictures(*this, env, base);
  const SvgMoment moment(allocator_, &slot.motion, styles);
  draw_svg(n, bitmap.get(), styles, fonts_, &pictures, part_pictures_);
  slot.bitmap = util::move(bitmap);
  slot.due = slot.motion.next_change();
}

void PageObjects::animate(dom::Document& doc, ISvgStyles* styles, IObjectEnvironment& env, StringView base) {
  Lock lock(*this);
  for (const auto& slot : svgs_) {
    if (slot->motion.empty() || slot->version != doc.version()) continue;   // (a document that has changed is gone through as a whole: sync)
    dom::Node* n = doc.by_serial(slot->serial);
    if (!n || !n->is_tag("svg") || !dom::is_connected(n)) continue;
    move_svg(*slot);
    if (slot->motion.time() < slot->due) continue;
    paint_svg(*slot, n, styles, env, base);
    mark_changed(slot->serial);
    if (slot->has_parts && !parts_moved_) {   // (its <foreignObject>s: where the page laid them out may not be where they are now)
      List<DrawingPart> parts(allocator_);
      bool placed = false;
      {
        const SvgMoment moment(allocator_, &slot->motion, styles);
        placed = svg_parts(allocator_, n, &parts, styles, fonts_);
      }
      parts_moved_ = !placed || part_places_hash(parts.view()) != slot->part_places;
    }
  }
}

double PageObjects::motion_wait() {
  Lock lock(*this);
  double wait = -1;
  const auto next = [&](double seconds) {
    if (seconds >= SvgMotion::kNever / 2) return;
    const double ms = seconds > 0 ? seconds * 1000 : 0;
    wait = wait < 0 || ms < wait ? ms : wait;
  };
  for (const auto& slot : svgs_)
    if (!slot->motion.empty() && !slot->motion.paused()) next(slot->due >= SvgMotion::kNever ? slot->due : slot->due - slot->motion.time());
  for (const auto& s : images_) {
    if (s->state != 1 || s->cache < 0) continue;
    const CachedImage& c = *cache_[static_cast<uint64_t>(s->cache)];
    if (c.moving && c.moving->due() < SvgMotion::kNever) next(c.moving->due() - static_cast<double>(now_ms_ > c.started_ms ? now_ms_ - c.started_ms : 0) / 1000);
  }
  return wait;
}

PageObjects::SvgSlot* PageObjects::drawing_of(dom::Document& doc, const dom::Node* n) {
  const dom::Node* outer = nullptr;
  outer = outermost_svg(n);
  if (!outer || !dom::is_connected(outer)) return nullptr;
  SvgSlot* slot = find_svg(outer->serial);
  if (!slot) {   // (a script asks before the drawing was shown)
    auto fresh = UniquePointer<SvgSlot>::make(allocator_, allocator_);
    if (!fresh || !svgs_.push_back(util::move(fresh))) [[unlikely]] return nullptr;
    slot = svgs_[svgs_.count() - 1].get();
    slot->serial = outer->serial;
    slot->clock_ms = now_ms_;
  }
  if (slot->motion_version != doc.version()) {
    if (!slot->motion.read(doc.by_serial(outer->serial))) [[unlikely]] return nullptr;
    slot->motion_version = doc.version();
  }
  move_svg(*slot);
  return slot;
}

void PageObjects::heard(dom::Document& doc, const dom::Node* target, StringView type, bool bubbles, uint64_t now_ms) {
  Lock lock(*this);
  bool any = false;
  for (const auto& slot : svgs_) any = any || slot->motion.hears();
  if (!any) return;
  now_ms_ = now_ms > now_ms_ ? now_ms : now_ms_;
  for (const auto& slot : svgs_) {
    const dom::Node* n = doc.by_serial(slot->serial);
    if (!n || !n->is_tag("svg") || !slot->motion.hears() || !drawing_of(doc, n)) continue;
    slot->motion.heard(target, type, bubbles);
    slot->due = slot->motion.time();
  }
}

bool PageObjects::elements_in_svg(dom::Document& doc, uint32_t serial, double fx, double fy, ISvgStyles* styles, List<uint32_t>* out) {
  Lock lock(*this);
  dom::Node* n = doc.by_serial(serial);
  out->clear();
  if (!n || !n->is_tag("svg")) return true;
  SvgSlot* slot = drawing_of(doc, n);
  const SvgMoment moment(allocator_, slot ? &slot->motion : nullptr, styles);
  return svg_elements_at(allocator_, n, fx, fy, out, styles, fonts_);
}

bool PageObjects::place_in_svg(dom::Document& doc, const dom::Node* element, ISvgStyles* styles, SvgPlace* out) {
  Lock lock(*this);
  const dom::Node* outer = outermost_svg(element);
  if (!outer) return false;
  SvgSlot* slot = drawing_of(doc, element);
  const SvgMoment moment(allocator_, slot ? &slot->motion : nullptr, styles);
  out->drawing = outer->serial;
  return svg_place(allocator_, outer, element, out, styles, fonts_);
}

bool PageObjects::motion_call(dom::Document& doc, const dom::Node* element, MotionCall what, double argument, double* answer) {
  Lock lock(*this);
  SvgSlot* slot = drawing_of(doc, element);
  *answer = 0;
  if (!slot) return false;
  SvgMotion& motion = slot->motion;
  const SvgMotion::State state = what >= MotionCall::Begin ? motion.state_of(element->serial) : SvgMotion::State();
  if (what >= MotionCall::Begin && !state.known) return false;
  slot->due = what == MotionCall::SetTime || what == MotionCall::Resume || what == MotionCall::Begin || what == MotionCall::End ? 0 : slot->due;
  switch (what) {
    case MotionCall::Time: *answer = motion.time(); return true;
    case MotionCall::SetTime: motion.seek(argument); return true;
    case MotionCall::Pause: motion.pause(true); return true;
    case MotionCall::Resume: motion.pause(false); return true;
    case MotionCall::Paused: *answer = motion.paused(); return true;
    case MotionCall::Begin: return motion.begin_at(element->serial, motion.time() + argument);
    case MotionCall::End: return motion.end_at(element->serial, motion.time() + argument);
    case MotionCall::StartTime: *answer = state.begin; return state.begin < SvgMotion::kNever;
    case MotionCall::Duration: *answer = state.simple_duration; return state.simple_duration < SvgMotion::kNever;
    case MotionCall::Target: *answer = state.target ? state.target->serial : 0; return state.target != nullptr;
  }
  return false;
}

bool PageObjects::motion_value(dom::Document& doc, const dom::Node* element, StringView attribute, ISvgStyles* styles, String* out) {
  Lock lock(*this);
  SvgSlot* slot = drawing_of(doc, element);
  if (!slot || slot->motion.empty()) return false;
  for (const SvgMotion::Result& r : slot->motion.sample(styles))
    if (r.node == element && r.place != SvgMotion::Place::Motion && r.name.view().equals_ignore_case(attribute)) return out->assign(r.value.view());
  return false;
}

PageObjects::VideoSlot* PageObjects::find_video(uint32_t serial) {
  for (uint64_t i = 0; i < videos_.count(); ++i)
    if (videos_[i]->serial == serial) return videos_[i].get();
  return nullptr;
}
PageObjects::CanvasSlot* PageObjects::find_canvas(uint32_t serial) {
  for (uint64_t i = 0; i < canvases_.count(); ++i)
    if (canvases_[i]->serial == serial) return canvases_[i].get();
  return nullptr;
}

void PageObjects::queue(uint32_t serial, const char* type) {
  if (events_.count() < 512) events_.push_back(Event{serial, type});
}

bool PageObjects::take_event(Event* out) {
  Lock lock(*this);
  if (events_.count() == 0) {
    media::MseHub::Event e;
    if (!mse_.take_event(&e)) return false;
    *out = Event();
    out->type = e.type;
    out->source = e.source;
    return true;
  }
  *out = events_[0];
  events_.remove_at(0);
  return true;
}

int64_t PageObjects::mse_playhead(uint32_t source) {
  media::MseSource* s = mse_.find(source);
  if (!s || s->element == 0) return 0;
  VideoSlot* v = find_video(s->element);
  return v && v->clip ? v->clip->position_us() : 0;
}

bool PageObjects::take_dirty() {
  Lock lock(*this);
  const bool d = dirty_ || changed_count_ != 0;
  dirty_ = false;
  changed_count_ = 0;
  return d;
}

void PageObjects::mark_changed(uint32_t serial) {
  if (dirty_) return;   // (everything is drawn anyway)
  for (uint32_t i = 0; i < changed_count_; ++i)
    if (changed_[i] == serial) return;
  if (serial == 0 || changed_count_ == kMaxChanged) {
    dirty_ = true;
    return;
  }
  changed_[changed_count_++] = serial;
}

uint32_t PageObjects::take_changes(ArrayView<uint32_t> nodes) {
  Lock lock(*this);
  uint32_t result = 0;
  if (dirty_ || changed_count_ > nodes.size()) result = kChangedEverything;
  else {
    for (uint32_t i = 0; i < changed_count_; ++i) nodes[i] = changed_[i];
    result = changed_count_;
  }
  dirty_ = false;
  changed_count_ = 0;
  return result;
}

// --- Choosing and loading a picture --------------------------------------------------------------------------------------------

bool PageObjects::choose_source(const dom::Node* img, const MediaEnvironment& media, String* out) {
  const dom::Node* parent = img->parent;
  if (parent && parent->is_tag("picture")) {
    for (const dom::Node* c = parent->first_child; c && c != img; c = c->next) {
      if (!c->is_tag("source")) continue;
      StringView m;
      if (dom::get_attribute(c, "media", &m) && !media_matches(m, media)) continue;
      StringView type;
      if (dom::get_attribute(c, "type", &type) && !supported_image_type(type)) continue;
      const StringView set = attr(c, "srcset");
      if (!set.empty() && pick_srcset(set, media.width, out)) return true;
      const StringView src = attr(c, "src");
      if (!src.empty()) {
        out->assign(src);
        return true;
      }
    }
  }
  const StringView set = attr(img, "srcset");
  if (!set.empty() && pick_srcset(set, media.width, out)) return true;
  const StringView src = attr(img, "src");
  if (src.trimmed().empty()) return false;
  out->assign(src.trimmed());
  return true;
}

// The decoded picture at an address (fetched if it was not yet). The index in cache_, or -1.
bool PageObjects::register_blob(StringView url, ConstByteView bytes) {
  Lock lock(*this);
  if (blobs_.count() >= 256 || bytes.size() > kMaxBlobBytes - blob_bytes_) return false;
  auto entry = UniquePointer<BlobEntry>::make(allocator_, allocator_);
  if (!entry || !entry->url.assign(url) || !entry->data.append(bytes) || !blobs_.push_back(util::move(entry))) [[unlikely]] return false;
  blob_bytes_ += bytes.size();
  return true;
}

void PageObjects::revoke_blob(StringView url) {
  Lock lock(*this);
  for (uint64_t i = 0; i < blobs_.count(); ++i) {
    if (!blobs_[i]->url.view().equals(url)) continue;
    blob_bytes_ -= blobs_[i]->data.size();
    blobs_.remove_at(i);
    return;
  }
}

CorsSetting cors_setting_of(const dom::Node* element) {
  StringView value;
  if (!element || !dom::get_attribute(element, "crossorigin", &value)) return CorsSetting::None;
  return value.equals_ignore_case("use-credentials") ? CorsSetting::UseCredentials : CorsSetting::Anonymous;   // (the empty and the invalid value are anonymous)
}

bool PageObjects::fetch_blob(StringView url, ByteBuffer* out) {
  for (uint64_t i = 0; i < blobs_.count(); ++i)
    if (blobs_[i]->url.view().equals(url)) return out->append(blobs_[i]->data.view());
  return false;
}

int32_t PageObjects::load_image_url(IObjectEnvironment& env, StringView url, CorsSetting cors, bool* failed, bool lazy) {
  *failed = false;
  for (uint64_t i = 0; i < cache_.count(); ++i)
    if (cache_[i]->url.view().equals(url) && cache_[i]->cors == cors) {
      *failed = !cache_[i]->ok;
      return cache_[i]->ok ? static_cast<int32_t>(i) : -1;
    }
  // (those that wait until somebody comes near do not hold up the page: there may be many more of them)
  uint32_t& fetches = lazy ? lazy_fetches_ : fetched_images_;
  if (fetches >= (lazy ? kMaxLazyImages : kMaxImages * 2)) return -1;
  ++fetches;
  auto entry = UniquePointer<CachedImage>::make(allocator_, allocator_);
  if (!entry || !entry->url.assign(url)) [[unlikely]] return -1;
  entry->cors = cors;
  if (decode_entry(*entry, env)) {
    entry->ok = true;
    // (no room left for it even when the pictures far from the window give theirs back: it keeps its size, and is decoded when it is near and there is room)
    if (entry->held > kMaxTotalImagePixels - image_pixels_ && !make_room(entry->held, -1)) drop_pixels(*entry);
    else image_pixels_ += entry->held;
  }
  const bool ok = entry->ok;
  if (!cache_.push_back(util::move(entry))) [[unlikely]] return -1;
  *failed = !ok;
  return ok ? static_cast<int32_t>(cache_.count() - 1) : -1;
}

bool PageObjects::decode_entry(CachedImage& entry, IObjectEnvironment& env) {
  const StringView url = entry.url.view();
  UniquePointer<ByteBuffer> fetched;
  if (!entry.encoded) {   // (else it is decoded from the copy kept: nothing is fetched)
    fetched = UniquePointer<ByteBuffer>::make(allocator_, allocator_);
    if (!fetched) [[unlikely]] return false;
    bool got;
    if (url.starts_with("data:")) {   // (a data: address is CORS-same-origin, whatever page holds it)
      String type(allocator_);
      got = decode_data_url(allocator_, url, fetched.get(), &type);
      entry.cors_same_origin = true;
    } else if (url.starts_with("blob:")) {   // (only the page's own blobs are here: those it made with URL.createObjectURL)
      got = fetch_blob(url, fetched.get());
      entry.cors_same_origin = true;
    } else {
      ElementFetch request;
      request.address = url;
      request.cors = entry.cors;
      request.destination = "image";
      request.limit = kMaxImageBytes;
      bool clean = false;
      got = env.fetch_element(request, fetched.get(), &clean);
      entry.cors_same_origin = got && clean;   // (fetched again, the answer may come from elsewhere this time: it is what counts now)
    }
    if (!got) [[unlikely]] return false;
  }
  const ConstByteView bytes = entry.encoded ? entry.encoded->view() : fetched->view();
  entry.image.clear();
  bool decoded = media::decode_image(bytes, &entry.image);
  if (!decoded && looks_like_svg(StringView(bytes))) {   // (an SVG file is drawn at its own size: once, or as its animations go on)
    auto file = UniquePointer<SvgFile>::make(allocator_, allocator_);
    font::FontSet* const set = fonts_ ? fonts_->canvas_fonts() : nullptr;
    decoded = file && file->open(StringView(bytes), set);
    UniquePointer<SvgFileParts> parts;
    if (decoded && (parts = UniquePointer<SvgFileParts>::make(allocator_, allocator_, *file, set))) file->set_parts(parts.get());   // (the HTML in its <foreignObject>s)
    decoded = decoded && file->draw(0, &entry.image);
    if (decoded && file->moves() && !entry.moving) {
      entry.moving_parts = util::move(parts);
      entry.moving = util::move(file);
    }
  }
  if (!decoded) [[unlikely]] return false;
  const uint64_t pixels = uint64_t{entry.image.width()} * entry.image.height();
  if (pixels > kMaxImagePixels || entry.image.empty()) [[unlikely]] {
    entry.image.clear();
    return false;
  }
  while (entry.image.frame_count() > 1 && pixels * entry.image.frame_count() > kMaxImagePixels) entry.image.limit_frames(entry.image.frame_count() - 1);
  entry.width = entry.image.width();
  entry.height = entry.image.height();
  entry.frames = entry.image.frame_count();
  entry.held = pixels * entry.frames;
  entry.released = false;
  if (fetched && !entry.moving && !url.starts_with("data:")) keep_encoded(entry, util::move(fetched));   // (a moving drawing is never given back)
  return true;
}

void PageObjects::keep_encoded(CachedImage& entry, UniquePointer<ByteBuffer> bytes) {
  const uint64_t size = bytes->size();
  if (size > kMaxEncodedBytes) return;
  while (size > kMaxEncodedBytes - encoded_bytes_) {
    // (the copy of a picture on show goes first: it is not needed until that is far; then that of one far away; the oldest of either)
    CachedImage* victim = nullptr;
    for (const UniquePointer<CachedImage>& c : cache_) {
      if (!c->encoded || c.get() == &entry) continue;
      const bool better = !victim || (victim->released && !c->released) || (victim->released == c->released && c->encoded_order < victim->encoded_order);
      victim = better ? c.get() : victim;
    }
    if (!victim) return;
    encoded_bytes_ -= victim->encoded->size();
    victim->encoded.reset();
  }
  entry.encoded = util::move(bytes);
  entry.encoded_order = ++encoded_order_;
  encoded_bytes_ += size;
}

void PageObjects::release_entry(CachedImage& entry) {
  if (!entry.released) image_pixels_ -= entry.held <= image_pixels_ ? entry.held : image_pixels_;
  drop_pixels(entry);
}

void PageObjects::drop_pixels(CachedImage& entry) {
  entry.image.clear();
  entry.released = true;
}

// Is an entry wanted where it is drawn now: by an <img> near the window, a CSS picture, a poster, or a picture in a drawing?
bool PageObjects::entry_releasable(int32_t index) const {
  const CachedImage& c = *cache_[static_cast<uint64_t>(index)];
  if (!c.ok || c.released || c.moving) return false;
  for (const auto& s : images_.view())
    if (s->cache == index && s->state == 1 && !s->far) return false;
  for (const auto& css : css_images_.view())
    if (css->cache == index && css->state == 1) return false;
  for (const auto& v : videos_.view())
    if (v->poster_cache == index) return false;
  for (const SvgPicture& p : svg_pictures_.view())
    if (p.url.view().equals(c.url.view())) return false;
  return true;
}

bool PageObjects::make_room(uint64_t pixels, int32_t keep) {
  if (pixels > kMaxTotalImagePixels) [[unlikely]] return false;
  for (uint64_t i = 0; i < cache_.count() && pixels > kMaxTotalImagePixels - image_pixels_; ++i) {
    const int32_t index = static_cast<int32_t>(i);
    if (index == keep || !entry_releasable(index)) continue;
    release_entry(*cache_[i]);
    for (const auto& s : images_.view())   // (the copies in the size they are shown go too)
      if (s->cache == index) release_scaled(&s->scaled);
  }
  return pixels <= kMaxTotalImagePixels - image_pixels_;
}

void PageObjects::restore_pictures(IObjectEnvironment& env) {
  if (!restore_due_) return;
  restore_due_ = false;
  for (uint64_t i = 0; i < cache_.count(); ++i) {
    CachedImage& c = *cache_[i];
    const int32_t index = static_cast<int32_t>(i);
    if (!c.ok || !c.released || c.held == 0) continue;
    bool wanted = false;
    for (const auto& s : images_.view()) wanted = wanted || (s->cache == index && s->state == 1 && !s->far);
    for (const auto& css : css_images_.view()) wanted = wanted || (css->cache == index && css->state == 1);
    for (const auto& v : videos_.view()) wanted = wanted || v->poster_cache == index;
    if (!wanted || !make_room(c.held, index)) continue;
    // (fetched again: from the cache of the browser for most addresses. One that cannot be fetched or decoded any more stays blank, at its size)
    if (!decode_entry(c, env)) [[unlikely]] {
      c.image.clear();
      c.released = true;
      c.held = 0;
      continue;
    }
    if (c.held > kMaxTotalImagePixels - image_pixels_) [[unlikely]] {   // (it came back bigger than it was)
      drop_pixels(c);
      continue;
    }
    image_pixels_ += c.held;
    for (const auto& s : images_.view())
      if (s->cache == index) {
        release_scaled(&s->scaled);
        mark_changed(s->serial);
      }
    dirty_ = true;
  }
}

bool PageObjects::pictures_crowded() {
  Lock lock(*this);
  if (image_pixels_ > kMaxTotalImagePixels / 2) return true;
  for (const auto& c : cache_.view())
    if (c->released) return true;
  return false;
}

bool PageObjects::shown_images(List<uint32_t>* out) {
  Lock lock(*this);
  out->clear();
  for (const auto& s : images_.view())
    if (s->state == 1 && s->cache >= 0 && !out->push_back(s->serial)) [[unlikely]] return false;
  return true;
}

void PageObjects::set_image_far(uint32_t serial, bool far) {
  Lock lock(*this);
  ImageSlot* s = find_image(serial);
  if (!s || s->far == far) return;
  s->far = far;
  if (far) release_scaled(&s->scaled);   // (what it is drawn with in its size is made again when it is drawn)
  for (const auto& c : cache_.view())   // (room may have been made, or a picture is wanted again)
    restore_due_ = restore_due_ || c->released;
}

uint64_t PageObjects::image_pixels_held() {
  Lock lock(*this);
  return image_pixels_;
}

uint64_t PageObjects::encoded_bytes_held() {
  Lock lock(*this);
  return encoded_bytes_;
}

bool PageObjects::canvas_font(const CanvasState& state, StringView text, CanvasFont* out) {
  font::FontSet* set = fonts_ ? fonts_->canvas_fonts() : nullptr;
  if (!set) return false;
  CanvasFontSpec spec;
  if (state.font_text_length) (void)parse_canvas_font(StringView(state.font_text, state.font_text_length), 16, &spec);
  font::FontQuery query;
  query.families = spec.families;
  query.weight = spec.weight;
  query.stretch = spec.stretch;
  query.style = spec.italic ? font::FontStyle::Italic : font::FontStyle::Normal;
  query.size = canvas_font_size(state.font_size);
  *out = {set, set->match(query), state.font_size < kMostFontSize ? state.font_size : kMostFontSize};
  fonts_->want_glyphs(out->handle, text);
  return true;
}

void PageObjects::sync_image(dom::Node* n, IObjectEnvironment& env, StringView base, const MediaEnvironment& media, uint32_t* fetched) {
  (void)fetched;
  ImageSlot* slot = find_image(n->serial);
  String candidate(allocator_);
  if (!choose_source(n, media, &candidate)) {
    if (slot) {
      slot->url.clear();
      slot->source.clear();
      slot->next.clear();
      slot->waiting = slot->due = false;
      slot->state = 0;
      slot->cache = -1;
      slot->announced = false;
      release_scaled(&slot->scaled);
      slot->seen = true;
    }
    return;
  }
  if (!slot) {
    auto fresh = UniquePointer<ImageSlot>::make(allocator_, allocator_);
    if (!fresh || !images_.push_back(util::move(fresh))) return;
    slot = images_[images_.count() - 1].get();
    slot->serial = n->serial;
  }
  slot->seen = true;
  bool resolved = true;
  if (slot->next.empty() || !slot->source.view().equals(candidate.view())) {   // (a <base> or an address of the page that changes later is not for a picture that has its address)
    if (!slot->source.assign(candidate.view())) [[unlikely]] return;
    slot->next.clear();
    if (candidate.view().starts_with("data:") || candidate.view().starts_with("blob:")) resolved = slot->next.assign(candidate.view());
    else resolved = resolve_reference(allocator_, base, candidate.view(), &slot->next);
  }
  const CorsSetting cors = cors_setting_of(n);
  if (resolved && slot->url.view().equals(slot->next.view()) && slot->state != 0 && slot->cors == cors) {
    slot->waiting = slot->due = false;
    return;
  }
  if (!resolved) {
    slot->waiting = slot->due = false;
    slot->next.clear();
    if (slot->state == 2 && slot->url.view().equals(candidate.view())) return;   // (told already)
    slot->url.assign(candidate.view());
    slot->cache = -1;
    slot->state = 2;
    slot->announced = true;
    queue(n->serial, "error");
    return;
  }
  StringView loading;
  const bool lazy = lazy_images_ && n->is_tag("img") && dom::get_attribute(n, "loading", &loading) && loading.equals_ignore_case("lazy");
  if (lazy && !slot->due && !has_picture(slot->next.view())) {   // (a picture that is here already costs nothing: it is shown at once)
    slot->waiting = true;
    if (slot->state != 1) {   // (the one that was there before stays until the new one comes)
      slot->url.assign(slot->next.view());
      slot->cache = -1;
      slot->state = 0;
    }
    return;
  }
  slot->waiting = slot->due = false;
  slot->url.assign(slot->next.view());
  slot->cors = cors;
  release_scaled(&slot->scaled);
  slot->announced = false;
  bool failed;
  const int32_t idx = load_image_url(env, slot->url.view(), cors, &failed, lazy);
  if (idx >= 0) {
    slot->cache = idx;
    slot->state = 1;
    if (cache_[static_cast<uint64_t>(idx)]->started_ms == 0) cache_[static_cast<uint64_t>(idx)]->started_ms = now_ms_ ? now_ms_ : 1;
    slot->announced = true;
    queue(n->serial, "load");
    dirty_ = true;
  } else if (failed || lazy) {   // (a lazy one is not tried again and again, whatever the reason)
    slot->cache = -1;
    slot->state = 2;
    slot->announced = true;
    queue(n->serial, "error");
    dirty_ = true;
  }
}

bool PageObjects::has_picture(StringView url) const {
  for (const auto& c : cache_.view())
    if (c->ok && c->url.view().equals(url)) return true;
  return false;
}

bool PageObjects::waiting_images(List<uint32_t>* out) {
  Lock lock(*this);
  out->clear();
  for (const auto& i : images_.view())
    if (i->waiting && !i->due && !out->push_back(i->serial)) [[unlikely]] return false;
  return true;
}

void PageObjects::image_due(uint32_t serial) {
  Lock lock(*this);
  if (ImageSlot* slot = find_image(serial)) slot->due = slot->waiting;
}

bool PageObjects::images_due() {
  Lock lock(*this);
  if (restore_due_) return true;
  for (const auto& i : images_.view())
    if (i->due) return true;
  return false;
}

// --- Videos -----------------------------------------------------------------------------------------------------------------------

// Is the address a DASH manifest (a path that ends in .mpd)?
bool is_dash_address(StringView address) {
  uint64_t end = address.size();
  for (uint64_t i = 0; i < address.size(); ++i)
    if (address[i] == '?' || address[i] == '#') {
      end = i;
      break;
    }
  return address.first(end).ends_with(".mpd") || address.first(end).ends_with(".MPD");
}

// What a DASH client fetches through: the page's environment. A byte range is cut from the whole file, which is kept while the client asks for ranges of it.
class DashEnvironmentFetcher final : public media::IDashFetcher {
 public:
  DashEnvironmentFetcher(allocators::IAllocator& a, IObjectEnvironment* env, const uint64_t* clock, CorsSetting cors) : env_(env), clock_(clock), url_(a), whole_(a), cors_(cors) {}
  void set_environment(IObjectEnvironment* env) { env_ = env; }
  // Was every part fetched so far CORS-same-origin? (Once one was not, the pictures it brought are in the stream: it stays so.)
  bool cors_same_origin() const { return __atomic_load_n(&clean_, __ATOMIC_ACQUIRE); }
  bool fetch(StringView url, media::DashRange range, ByteBuffer* out) override {
    if (!env_) return false;
    if (url.starts_with("data:") || url.starts_with("blob:")) return false;
    if (!range.present) return get(url, out);
    if (!url_.view().equals(url)) {
      whole_.clear();
      url_.clear();
      if (!get(url, &whole_)) return false;
      url_.assign(url);
    }
    const ConstByteView all = whole_.view();
    if (range.first >= all.size()) return false;
    const uint64_t last = range.last >= all.size() ? all.size() - 1 : range.last;
    return out->append(all.subview(range.first, last - range.first + 1));
  }
  uint64_t now_ms() override { return *clock_; }
  int64_t wall_clock_s() override { return *clock_ > 1000000000000ull ? static_cast<int64_t>(*clock_ / 1000) : 0; }

 private:
  bool get(StringView url, ByteBuffer* out) {
    ElementFetch request;
    request.address = url;
    request.cors = cors_;
    request.destination = "video";
    request.limit = PageObjects::kMaxVideoBytes;
    bool clean = false;
    if (!env_->fetch_element(request, out, &clean)) return false;
    if (!clean) __atomic_store_n(&clean_, false, __ATOMIC_RELEASE);
    return true;
  }
  IObjectEnvironment* env_;
  const uint64_t* clock_;
  String url_;
  ByteBuffer whole_;
  CorsSetting cors_;
  bool clean_ = true;
};

void PageObjects::release_mse(VideoSlot& v) {
  if (v.mse_source == 0) return;
  v.clip = UniquePointer<IVideoClip>();   // (the clip lets go of its files)
  v.mse_clip = nullptr;
  v.dash = UniquePointer<media::DashClient>();
  mse_.detach(v.mse_source);
  if (v.dash_source != 0) mse_.drop_source(v.dash_source);   // (a source the page made for a manifest has no script object to keep it)
  v.dash_source = 0;
  v.dash_fetcher = UniquePointer<DashEnvironmentFetcher>();
  v.mse_source = 0;
  v.last_ready = 0;
  v.loaded_data = v.waiting_sent = false;
  v.last_duration_us = -2;
  v.last_progress = -1;
}

// The size of the picture buffer follows the picture of a clip that is fed while it plays (its first picture is not there at the start).
void PageObjects::ensure_picture(VideoSlot& v) {
  if (v.audio || !v.clip) return;
  const uint64_t w = v.clip->width() ? v.clip->width() : 1, h = v.clip->height() ? v.clip->height() : 1;
  if (v.picture.size() == w * h) return;
  release_view(allocator_, v.picture);
  v.picture = allocate_view<uint32_t>(allocator_, w * h);
  v.have_picture = false;
  v.picture_serial = 0xFFFFFFFFu;
  release_scaled(&v.scaled);
}

void PageObjects::attach_mse(VideoSlot& v, dom::Node* n, uint32_t source, StringView address, IObjectEnvironment& env) {
  release_mse(v);
  v.url.assign(address);
  v.clip = UniquePointer<IVideoClip>();
  v.have_picture = false;
  v.picture_serial = 0xFFFFFFFFu;
  v.ended = v.seeking = v.throttled = false;
  v.played_end_us = 0;
  v.error_code = 0;
  v.cors_same_origin = true;   // (what a media source plays the page's script put into it: it could read all of it)
  release_scaled(&v.scaled);
  if (!mse_.attach(source, n->serial)) {   // (it plays in another element already)
    v.state = 2;
    v.error_code = 4;
    v.wants_play = v.play_pending = false;
    queue(n->serial, "error");
    return;
  }
  auto clip = UniquePointer<MseClip>::make(allocator_, allocator_, mse_, source, &env);
  if (!clip) {
    mse_.detach(source);
    v.state = 2;
    v.error_code = 3;
    queue(n->serial, "error");
    return;
  }
  v.mse_clip = clip.get();
  if (media::ClearKeyStore* store = v.keys ? eme_.find(v.keys) : nullptr) clip->set_keys(store);
  v.mse_source = source;
  v.clip = util::move(clip);
  v.state = 1;
  v.last_ready = 0;
  v.loaded_data = v.waiting_sent = false;
  v.last_duration_us = -2;
  v.last_progress = -1;
  v.clip->set_volume(v.volume, v.muted);
  apply_rate(v);
  if (v.pending_seek_us >= 0) {
    v.clip->seek(v.pending_seek_us);
    v.pending_seek_us = -1;
  }
  ensure_picture(v);
  queue(n->serial, "loadstart");
  if (v.autoplay || v.wants_play) {
    const bool announced = v.play_pending;
    v.clip->play();
    v.was_playing = true;
    v.wants_play = true;
    reanchor(v);
    if (!announced) queue(n->serial, "play");
    v.play_pending = true;   // ("playing" comes when there is enough data)
  }
  dirty_ = true;
}

// What a clip that is fed while it plays says about itself, as the events of the media element algorithms.
void PageObjects::watch_dynamic(VideoSlot& v) {
  IVideoClip& c = *v.clip;
  const int64_t duration = c.duration_us();
  if (duration != v.last_duration_us) {
    if (!(v.last_duration_us == -2 && duration == -1)) queue(v.serial, "durationchange");
    v.last_duration_us = duration;
  }
  const uint8_t ready = c.ready_state();
  if (ready != v.last_ready) {
    const uint8_t before = v.last_ready;
    if (before < 1 && ready >= 1) queue(v.serial, "loadedmetadata");
    if (!v.loaded_data && ready >= 2) {
      queue(v.serial, "loadeddata");
      v.loaded_data = true;
    }
    if (before < 3 && ready >= 3) {
      queue(v.serial, "canplay");
      if (v.play_pending || v.waiting_sent) queue(v.serial, "playing");
      v.play_pending = v.waiting_sent = false;
    }
    if (before < 4 && ready >= 4) queue(v.serial, "canplaythrough");
    if (before >= 3 && ready < 3 && (v.wants_play || slot_playing(v)) && !v.ended && !v.seeking) {
      queue(v.serial, "waiting");
      v.waiting_sent = true;
    }
    v.last_ready = ready;
  }
  if (c.waiting_for_key()) {
    if (!v.waiting_key_sent) queue(v.serial, "waitingforkey");
    v.waiting_key_sent = true;
  } else {
    v.waiting_key_sent = false;
  }
  double pairs[VideoState::kMaxRanges * 2];
  const uint32_t count = c.buffered(ArrayView<double>(pairs, VideoState::kMaxRanges * 2));
  double signature = static_cast<double>(count);
  for (uint32_t i = 0; i < count; ++i) signature += pairs[i * 2] * 3 + pairs[i * 2 + 1];
  if (signature != v.last_progress) {
    if (count > 0) queue(v.serial, "progress");
    v.last_progress = signature;
  }
  ensure_picture(v);
}

PageObjects::VideoSlot* PageObjects::ensure_video(uint32_t serial) {
  if (VideoSlot* v = find_video(serial)) return v;
  if (videos_.count() >= kMaxVideos) return nullptr;
  auto fresh = UniquePointer<VideoSlot>::make(allocator_, allocator_);
  if (!fresh || !videos_.push_back(util::move(fresh))) [[unlikely]] return nullptr;
  VideoSlot* slot = videos_[videos_.count() - 1].get();
  slot->serial = serial;
  return slot;
}


// Plays a DASH manifest: a media source of the page's own is attached to the element, and a client feeds it segments as playback needs them (update()).
void PageObjects::start_dash(VideoSlot& v, dom::Node* n, StringView address, IObjectEnvironment& env) {
  release_mse(v);
  v.url.assign(address);
  v.clip = UniquePointer<IVideoClip>();
  v.error_code = 0;
  v.have_picture = false;
  v.picture_serial = 0xFFFFFFFFu;
  release_scaled(&v.scaled);
  auto manifest = UniquePointer<ByteBuffer>::make(allocator_, allocator_);
  ElementFetch request;
  request.address = address;
  request.cors = v.cors;
  request.destination = "video";
  request.limit = 8u << 20;
  bool manifest_clean = false;
  if (!manifest || !env.fetch_element(request, manifest.get(), &manifest_clean)) {
    v.state = 2;
    v.error_code = manifest ? 2 : 3;   // MEDIA_ERR_NETWORK
    v.wants_play = v.play_pending = false;
    queue(n->serial, "error");
    dirty_ = true;
    return;
  }
  const uint32_t source = mse_.create_source();
  if (source == 0) {
    v.state = 2;
    v.error_code = 3;
    queue(n->serial, "error");
    return;
  }
  attach_mse(v, n, source, address, env);
  if (v.mse_source != source) {   // (attaching failed: the error is queued)
    mse_.drop_source(source);
    return;
  }
  v.dash_source = source;
  v.cors_same_origin = manifest_clean;   // (and every segment: the fetcher says)
  v.dash_fetcher = UniquePointer<DashEnvironmentFetcher>::make(allocator_, allocator_, &env, &now_ms_, v.cors);
  v.dash = UniquePointer<media::DashClient>::make(allocator_, allocator_, mse_, source, *v.dash_fetcher);
  if (!v.dash_fetcher || !v.dash || !v.dash->start(address, manifest->view())) {
    const uint8_t code = v.dash ? v.dash->error() : 3;
    v.dash = UniquePointer<media::DashClient>();
    v.error_code = code ? code : 4;
    v.state = 2;
    v.wants_play = v.play_pending = false;
    queue(n->serial, "error");
    dirty_ = true;
    return;
  }
  v.dash_epoch = v.dash->quality_epoch();
  queue(n->serial, "__dash_init");
}

void PageObjects::sync_video(dom::Node* n, IObjectEnvironment& env, StringView base, const MediaEnvironment& media, uint32_t* fetched) {
  (void)media;
  VideoSlot* slot = ensure_video(n->serial);
  if (!slot) return;
  slot->seen = true;
  slot->audio = n->is_tag("audio");
  slot->controls = dom::has_attribute(n, "controls");
  slot->loop = dom::has_attribute(n, "loop");
  slot->autoplay = dom::has_attribute(n, "autoplay");
  {   // the <track> children: script is told when they come, go or change (it loads them and makes the text tracks)
    uint64_t signature = 0;
    for (dom::Node* child = n->first_child; child; child = child->next) {
      if (!child->is_tag("track")) continue;
      auto mix = [&signature](StringView text) {
        for (char c : text) signature = (signature ^ static_cast<uint8_t>(c)) * 1099511628211ull;
        signature = (signature ^ 0xFF) * 1099511628211ull;
      };
      signature = (signature ^ child->serial) * 1099511628211ull;
      for (const char* name : {"kind", "src", "srclang", "label", "default"}) {
        StringView value;
        mix(dom::get_attribute(child, name, &value) ? value : StringView("\x01"));
      }
    }
    if (signature != slot->track_signature) {
      slot->track_signature = signature;
      queue(n->serial, "__tt");
    }
  }
  if (dom::has_attribute(n, "muted")) slot->muted = slot->muted || slot->state == 0;
  // the poster
  const StringView poster = slot->audio ? StringView() : attr(n, "poster").trimmed();
  if (poster.empty()) {
    slot->poster.clear();
    slot->poster_cache = -1;
  } else {
    String abs(allocator_);
    if (poster.starts_with("data:") || poster.starts_with("blob:") ? abs.assign(poster) : resolve_reference(allocator_, base, poster, &abs)) {
      if (!slot->poster.view().equals(abs.view())) {
        slot->poster.assign(abs.view());
        bool failed;
        slot->poster_cache = load_image_url(env, abs.view(), CorsSetting::None, &failed);
        release_scaled(&slot->poster_scaled);
        dirty_ = true;
      }
    }
  }
  // the file: src, or the first <source> that is a type that can be played
  String candidate(allocator_);
  StringView src = attr(n, "src").trimmed();
  if (!src.empty()) {
    candidate.assign(src);
  } else {
    for (const dom::Node* c = n->first_child; c; c = c->next) {
      if (!c->is_tag("source")) continue;
      const StringView s = attr(c, "src").trimmed();
      if (s.empty() || !(slot->audio ? supported_audio_type(attr(c, "type")) : supported_video_type(attr(c, "type")))) continue;
      candidate.assign(s);
      break;
    }
  }
  slot->has_source = !candidate.empty();
  if (candidate.empty()) {
    if (slot->state != 0 || slot->clip) {
      if (slot->clip) queue(n->serial, "emptied");
      release_mse(*slot);
      slot->clip = UniquePointer<IVideoClip>();
      slot->state = 0;
      slot->url.clear();
      slot->have_picture = false;
      slot->error_code = 0;
      slot->ended = slot->seeking = slot->throttled = false;
    }
    return;
  }
  String absolute(allocator_);
  const bool resolved = candidate.view().starts_with("data:") || candidate.view().starts_with("blob:") ? absolute.assign(candidate.view()) : resolve_reference(allocator_, base, candidate.view(), &absolute);
  const CorsSetting cors = cors_setting_of(n);   // (another crossorigin is another request: the file is fetched again)
  const bool same_cors = slot->cors == cors;
  if (resolved && !slot->audio && is_dash_address(absolute.view())) {   // a DASH manifest: the page plays it through a media source of its own
    if (slot->dash && slot->url.view().equals(absolute.view()) && slot->state != 0 && same_cors) {
      if (slot->dash_fetcher) slot->dash_fetcher->set_environment(&env);
      if (slot->mse_clip) slot->mse_clip->set_environment(&env);
      return;
    }
    if (*fetched >= 4) return;
    ++*fetched;
    if (slot->clip) queue(n->serial, "emptied");
    if (slot->clip || slot->state != 0) slot->rate = slot->default_rate;
    slot->cors = cors;
    start_dash(*slot, n, absolute.view(), env);
    return;
  }
  if (resolved && absolute.view().starts_with("blob:")) {   // maybe a MediaSource
    const uint32_t source = mse_.source_for_url(absolute.view());
    if (source != 0 && !(slot->mse_source == source && slot->url.view().equals(absolute.view()) && slot->state != 0)) {
      if (slot->clip) queue(n->serial, "emptied");
      if (slot->clip || slot->state != 0) slot->rate = slot->default_rate;
      attach_mse(*slot, n, source, absolute.view(), env);
      return;
    }
  }
  if (resolved && slot->url.view().equals(absolute.view()) && slot->state != 0 && (same_cors || slot->mse_source != 0)) {
    if (slot->mse_clip) slot->mse_clip->set_environment(&env);
    if (slot->clip) slot->clip->set_looping(slot->loop);
    return;
  }
  if (*fetched >= 4) return;   // (a few big downloads per drawing of the page)
  ++*fetched;
  if (slot->clip) queue(n->serial, "emptied");
  release_mse(*slot);
  if (slot->clip || slot->state != 0) {   // (another file than the one it had: what the old one left is gone; a script's settings from before it was fetched stay)
    slot->ended = slot->seeking = slot->throttled = false;
    slot->played_end_us = 0;
    slot->rate = slot->default_rate;
  }
  slot->url.assign(resolved ? absolute.view() : candidate.view());
  slot->cors = cors;
  slot->cors_same_origin = false;
  slot->clip = UniquePointer<IVideoClip>();
  slot->error_code = 0;
  slot->have_picture = false;
  slot->picture_serial = 0xFFFFFFFFu;
  release_scaled(&slot->scaled);
  if (!resolved) {
    slot->state = 2;
    slot->error_code = 4;   // MEDIA_ERR_SRC_NOT_SUPPORTED
    slot->wants_play = slot->play_pending = false;
    queue(n->serial, "error");
    return;
  }
  // A loader that can read from where the file is does so while it plays; else the file is fetched whole.
  const bool inside = absolute.view().starts_with("data:") || absolute.view().starts_with("blob:");
  ElementFetch request;
  request.address = absolute.view();
  request.cors = cors;
  request.destination = slot->audio ? StringView("audio") : StringView("video");
  request.limit = kMaxVideoBytes;
  bool clean = false;
  UniquePointer<media::IByteSource> source = inside ? UniquePointer<media::IByteSource>() : env.open_element_source(request, &clean);
  const bool streamed = static_cast<bool>(source);
  if (streamed) slot->clip = slot->audio ? env.open_audio_source(util::move(source)) : env.open_video_source(util::move(source));
  auto bytes = streamed ? UniquePointer<ByteBuffer>() : UniquePointer<ByteBuffer>::make(allocator_, allocator_);
  bool got = false;
  if (bytes) {
    if (absolute.view().starts_with("data:")) {   // (data: and the page's own blobs are CORS-same-origin)
      String type(allocator_);
      got = decode_data_url(allocator_, absolute.view(), bytes.get(), &type);
      clean = true;
    } else if (absolute.view().starts_with("blob:")) {
      got = fetch_blob(absolute.view(), bytes.get());
      clean = true;
    } else {
      got = env.fetch_element(request, bytes.get(), &clean);   // (a CORS request the server refused fails here: the element gets an error)
    }
  }
  slot->cors_same_origin = clean;
  if (got) slot->clip = slot->audio ? env.open_audio(util::move(bytes)) : env.open_video(util::move(bytes));
  if (!slot->clip) {
    slot->state = 2;
    slot->error_code = 4;   // MEDIA_ERR_SRC_NOT_SUPPORTED
    slot->wants_play = slot->play_pending = false;
    queue(n->serial, "error");
    dirty_ = true;
    return;
  }
  slot->state = 1;
  slot->ended = false;
  slot->clip->set_looping(slot->loop);
  apply_volume(*slot);
  apply_rate(*slot);
  if (slot->pending_seek_us >= 0) {   // (currentTime was set before the file was there)
    const int64_t duration = slot->clip->duration_us();
    slot->clip->seek(duration > 0 && slot->pending_seek_us > duration ? duration : slot->pending_seek_us);
    slot->pending_seek_us = -1;
  }
  if (!slot->audio) {
    release_view(allocator_, slot->picture);
    slot->picture = allocate_view<uint32_t>(allocator_, uint64_t{slot->clip->width() ? slot->clip->width() : 1} * (slot->clip->height() ? slot->clip->height() : 1));
  }
  // (the whole file is in memory, or on this machine: it is buffered from the start, and nothing is left to wait for)
  queue(n->serial, "loadstart");
  if (slot->clip->duration_us() > 0) queue(n->serial, "durationchange");
  queue(n->serial, "loadedmetadata");
  queue(n->serial, "loadeddata");
  queue(n->serial, "progress");
  queue(n->serial, "canplay");
  queue(n->serial, "canplaythrough");
  queue(n->serial, "suspend");
  if (slot->autoplay || slot->wants_play) {
    const bool announced = slot->play_pending;   // ("play" was fired when play() was called)
    if (slot->clip->play()) {
      slot->was_playing = true;
      slot->wants_play = true;
      slot->play_pending = false;
      reanchor(*slot);
      if (!announced) queue(n->serial, "play");
      queue(n->serial, "playing");
    }
  }
  dirty_ = true;
}

// --- The page's side -------------------------------------------------------------------------------------------------------------

namespace {
// An <img>, or an <input type=image>, which shows its src the same way.
bool is_picture(const dom::Node* n) { return n->is_tag("img") || (n->is_tag("input") && dom::input_type(n) == dom::InputType::Image && dom::has_attribute(n, "src")); }
}  // namespace

void PageObjects::sync(dom::Document& doc, IObjectEnvironment& env, StringView base, const MediaEnvironment& media, ISvgStyles* styles) {
  Lock lock(*this);
  media_ = media;
  for (uint64_t i = 0; i < images_.count(); ++i) images_[i]->seen = false;
  for (uint64_t i = 0; i < videos_.count(); ++i) videos_[i]->seen = false;
  for (uint64_t i = 0; i < svgs_.count(); ++i) svgs_[i]->seen = false;
  uint32_t video_fetches = 0;
  for (uint32_t serial = 1; serial <= doc.node_count(); ++serial) {
    dom::Node* n = doc.by_serial(serial);
    if (!n || !n->is_element()) continue;
    if (is_picture(n)) sync_image(n, env, base, media, nullptr);
    else if (n->is_tag("video") || n->is_tag("audio")) sync_video(n, env, base, media, &video_fetches);
    else if (n->is_tag("svg")) sync_svg(doc, n, styles, env, base);
  }
  for (uint64_t i = svgs_.count(); i > 0; --i)
    if (!svgs_[i - 1]->seen) svgs_.remove_at(i - 1);
  for (uint64_t i = svg_pictures_.count(); i > 0; --i) {
    const dom::Node* n = doc.by_serial(svg_pictures_[i - 1].serial);
    if (!n || !dom::is_connected(n)) svg_pictures_.remove_at(i - 1);
  }
  for (uint64_t i = images_.count(); i > 0; --i) {
    if (images_[i - 1]->seen) continue;
    release_scaled(&images_[i - 1]->scaled);
    images_.remove_at(i - 1);
  }
  restore_pictures(env);
  for (uint64_t i = videos_.count(); i > 0; --i) {
    if (videos_[i - 1]->seen) continue;
    release_mse(*videos_[i - 1]);
    release_scaled(&videos_[i - 1]->scaled);
    release_scaled(&videos_[i - 1]->poster_scaled);
    release_view(allocator_, videos_[i - 1]->picture);
    videos_.remove_at(i - 1);
  }
}

// --- CSS pictures ----------------------------------------------------------------------------------------------------------------

PageObjects::CssImage* PageObjects::find_css_image(StringView url) {
  for (const auto& c : css_images_.view())
    if (c->url.view().equals(url)) return c.get();
  return nullptr;
}

void PageObjects::want_css_image(StringView url) {
  Lock lock(*this);
  if (url.empty() || find_css_image(url) || css_images_.count() >= kMaxCssImages) return;
  auto fresh = UniquePointer<CssImage>::make(allocator_, allocator_);
  if (!fresh) return;
  fresh->url.assign(url);
  css_images_.push_back(util::move(fresh));
}

void PageObjects::fetch_css_images(IObjectEnvironment& env, StringView base) {
  Lock lock(*this);
  for (const auto& c : css_images_.view()) {
    if (c->state != 0) continue;
    String absolute(allocator_);
    if (c->url.view().starts_with("data:") || c->url.view().starts_with("blob:")) absolute.assign(c->url.view());
    else if (!resolve_reference(allocator_, base, c->url.view(), &absolute)) {
      c->state = 2;
      continue;
    }
    bool failed;
    c->cache = load_image_url(env, absolute.view(), CorsSetting::None, &failed);
    c->state = c->cache >= 0 ? 1 : 2;
    if (c->state == 1 && cache_[static_cast<uint64_t>(c->cache)]->started_ms == 0) cache_[static_cast<uint64_t>(c->cache)]->started_ms = now_ms_ ? now_ms_ : 1;
    dirty_ = true;
  }
}

bool PageObjects::background_image_size(uint32_t, StringView url, int32_t* width, int32_t* height) {
  Lock lock(*this);
  const CssImage* c = find_css_image(url);
  if (!c || c->state != 1) return false;
  const CachedImage& image = *cache_[static_cast<uint64_t>(c->cache)];
  *width = static_cast<int32_t>(image.width);
  *height = static_cast<int32_t>(image.height);
  return true;
}

void PageObjects::paint_background_image(graphics::IRenderer2D& r, uint32_t, StringView url, int32_t x, int32_t y, uint32_t w, uint32_t h, const Rect2D& clip) {
  Lock lock(*this);
  CssImage* c = find_css_image(url);
  if (!c || c->state != 1) return;
  const CachedImage& cached = *cache_[static_cast<uint64_t>(c->cache)];
  const uint32_t frame = image_frame(cached);
  const ImageSource src = {cached.image.frame(frame), cached.image.width(), cached.image.height(), cached.image.width()};
  draw_scaled(r, c->scaled, src, image_key(cached), x, y, w, h, clip, false);
}

// (what is kept in another size is of this frame, or of this drawing of a file that moves)
uint32_t PageObjects::image_key(const CachedImage& c) const { return c.moving ? c.drawings & 0x7FFFFFFFu : image_frame(c); }

uint32_t PageObjects::image_frame(const CachedImage& c) const {
  if (c.image.frame_count() <= 1) return 0;
  const uint64_t total = c.image.total_duration_ms();
  if (total == 0) return 0;
  uint64_t t = now_ms_ > c.started_ms ? now_ms_ - c.started_ms : 0;
  const uint32_t loops = c.image.loop_count();
  if (loops != 0 && t >= total * loops) return c.image.frame_count() - 1;
  t %= total;
  for (uint32_t f = 0; f < c.image.frame_count(); ++f) {
    const uint32_t d = c.image.delay_ms(f) ? c.image.delay_ms(f) : 100;
    if (t < d) return f;
    t -= d;
  }
  return c.image.frame_count() - 1;
}

void PageObjects::update(uint64_t now_ms) {
  Lock lock(*this);
  now_ms_ = now_ms;
  for (uint64_t i = 0; i < images_.count(); ++i) {
    ImageSlot& s = *images_[i];
    if (s.state != 1 || s.cache < 0) continue;
    CachedImage& c = *cache_[static_cast<uint64_t>(s.cache)];
    if (c.released) continue;   // (far from the window: drawn again when it is near)
    if (c.moving && now_ms >= c.started_ms) {
      const double at = static_cast<double>(now_ms - c.started_ms) / 1000;
      if (at >= c.moving->due() && c.moving->draw(at, &c.image)) ++c.drawings;
    }
    if ((c.image.frame_count() > 1 || c.moving) && image_key(c) != s.scaled.frame) mark_changed(s.serial);
  }
  for (uint64_t i = 0; i < videos_.count(); ++i) {
    VideoSlot& v = *videos_[i];
    if (!v.clip) continue;
    v.clip->update();
    if (v.seeking && (!v.clip->dynamic() || v.clip->ready_state() >= 2)) {   // (the seek has been made: the clip had its turn to show the new place)
      v.seeking = false;
      queue(v.serial, "seeked");
      queue(v.serial, "timeupdate");
      mark_changed(v.serial);
    }
    if (v.dash && !v.dash->ended() && v.dash->error() == 0) v.dash->tick(v.clip->position_us());
    if (v.dash && v.dash->quality_epoch() != v.dash_epoch) {
      v.dash_epoch = v.dash->quality_epoch();
      queue(v.serial, "__dash_quality");
    }
    if (v.dash && v.dash->error() != 0 && !v.error_code) {
      v.error_code = v.dash->error();
      v.wants_play = v.play_pending = false;
      queue(v.serial, "error");
    }
    follow_clock(v);
    if (v.cues.count() != 0) {
      const double at = static_cast<double>(v.clip->position_us()) / 1e6;
      uint64_t signature = 1469598103934665603ull;
      for (uint64_t c = 0; c < v.cues.count(); ++c) {
        const media::VttCue& cue = v.cues[c]->cue;
        if (cue.start <= at && at < cue.end) signature = (signature ^ (c + 1)) * 1099511628211ull;
      }
      if (signature != v.active_signature) {
        v.active_signature = signature;
        queue(v.serial, "__tt");
        mark_changed(v.serial);
      }
    }
    if (v.clip->dynamic()) {
      watch_dynamic(v);
      if (const uint8_t code = v.clip->error()) {
        if (!v.error_code) {
          v.error_code = code;
          v.wants_play = v.play_pending = false;
          queue(v.serial, "error");
        }
      }
    }
    const bool playing = slot_playing(v);
    if (playing) {
      const int64_t at = v.clip->position_us();
      if (at > v.played_end_us) v.played_end_us = at;
      // (drawn again when it shows a new frame; a clip that does not count its frames, every time)
      uint64_t presented = 0, dropped = 0;
      if (!v.clip->frame_counts(&presented, &dropped) || presented != v.presented) mark_changed(v.serial);
      v.presented = presented;
      if (now_ms >= v.last_timeupdate_ms + 250) {
        v.last_timeupdate_ms = now_ms;
        queue(v.serial, "timeupdate");
      }
    }
    if (v.was_playing && !playing) {
      // it stopped by itself: the end
      const int64_t duration = v.clip->duration_us();
      if (duration <= 0 || v.clip->position_us() >= duration - 150000) {
        v.ended = true;
        v.wants_play = false;
        v.throttled = false;
        queue(v.serial, "timeupdate");
        queue(v.serial, "pause");
        queue(v.serial, "ended");
        dirty_ = true;
      }
    }
    v.was_playing = playing;
  }
}

bool PageObjects::animating() {
  Lock lock(*this);
  for (uint64_t i = 0; i < videos_.count(); ++i)
    if (slot_playing(*videos_[i])) return true;
  for (uint64_t i = 0; i < images_.count(); ++i)
    if (images_[i]->state == 1 && images_[i]->cache >= 0 && cache_[static_cast<uint64_t>(images_[i]->cache)]->image.frame_count() > 1) return true;
  return false;
}

// --- What the renderer asks ------------------------------------------------------------------------------------------------------

bool PageObjects::object_info(const dom::Node* element, ObjectInfo* out) {
  *out = ObjectInfo();
  if (!element->is_element()) return false;
  Lock lock(*this);
  if (is_picture(element)) {
    out->kind = ObjectKind::Image;
    const ImageSlot* s = find_image(element->serial);
    out->pending = s && s->waiting && s->state == 0;
    if (s && s->state == 1 && s->cache >= 0) {
      const CachedImage& im = *cache_[static_cast<uint64_t>(s->cache)];   // (its size, also while its pixels are given back)
      out->width = im.width;
      out->height = im.height;
      out->ready = true;
    }
    return true;
  }
  if (element->is_tag("video")) {
    out->kind = ObjectKind::Video;
    out->ready = true;
    const VideoSlot* v = find_video(element->serial);
    if (v && v->clip && v->state == 1) {
      out->width = v->clip->width();
      out->height = v->clip->height();
    } else if (v && v->poster_cache >= 0) {
      const CachedImage& im = *cache_[static_cast<uint64_t>(v->poster_cache)];
      out->width = im.width;
      out->height = im.height;
    } else {
      out->width = 300;
      out->height = 150;
    }
    return true;
  }
  if (element->is_tag("svg")) {
    out->kind = ObjectKind::Svg;
    out->ready = true;
    svg_natural_size(element, &out->width, &out->height, &out->shape_only);
    return true;
  }
  if (element->is_tag("audio")) {   // (without controls there is nothing to show)
    if (!dom::has_attribute(element, "controls")) return false;
    out->kind = ObjectKind::Audio;
    out->ready = true;
    out->width = 300;
    out->height = 32;
    return true;
  }
  if (element->is_tag("canvas")) {
    out->kind = ObjectKind::Canvas;
    out->ready = true;
    bool ok;
    out->width = 300;
    out->height = 150;
    StringView w = attr(element, "width").trimmed(), h = attr(element, "height").trimmed();
    uint64_t v;
    if (!w.empty() && w.parse_uint(&v) && v > 0 && v <= CanvasBitmap::kMaxDimension) out->width = static_cast<uint32_t>(v);
    if (!h.empty() && h.parse_uint(&v) && v > 0 && v <= CanvasBitmap::kMaxDimension) out->height = static_cast<uint32_t>(v);
    (void)ok;
    return true;
  }
  return false;
}

// --- Painting ---------------------------------------------------------------------------------------------------------------------

// Draws a picture w x h at (x, y), scaled from `src` (a copy at that size is kept until the picture, the size or the frame changes).
void PageObjects::draw_scaled(graphics::IRenderer2D& r, Scaled& cache, const ImageSource& src, uint32_t frame, int32_t x, int32_t y, uint32_t w, uint32_t h, const Rect2D& clip,
                              bool fit) {
  (void)fit;
  if (!src.valid() || w == 0 || h == 0) return;
  const int64_t vx0 = x > clip.x ? x : clip.x, vy0 = y > clip.y ? y : clip.y;
  const int64_t vx1 = int64_t{x} + w < int64_t{clip.x} + clip.width ? int64_t{x} + w : int64_t{clip.x} + clip.width;
  const int64_t vy1 = int64_t{y} + h < int64_t{clip.y} + clip.height ? int64_t{y} + h : int64_t{clip.y} + clip.height;
  if (vx1 <= vx0 || vy1 <= vy0) return;
  graphics::Surface s;
  if (src.width == w && src.height == h) {
    // (the surface type is mutable; drawing from it only reads)
    s.pixels = ArrayView<uint32_t>(const_cast<uint32_t*>(src.pixels.data()), src.pixels.size());
    s.pitch = src.pitch;
  } else {
    if (cache.pixels.empty() || cache.width != w || cache.height != h || cache.frame != frame) {
      release_scaled(&cache);
      if (uint64_t{w} * h > (64u << 20)) return;
      cache.pixels = allocate_view<uint32_t>(allocator_, uint64_t{w} * h);
      if (cache.pixels.empty()) return;
      if (!scale_pixels(src, w, h, cache.pixels)) {
        release_scaled(&cache);
        return;
      }
      cache.width = w;
      cache.height = h;
      cache.frame = frame;
    }
    s.pixels = cache.pixels;
    s.pitch = w;
  }
  s.width = w;
  s.height = h;
  r.set_blend(graphics::BlendMode::Alpha);
  r.draw_image(s, {static_cast<int32_t>(vx0 - x), static_cast<int32_t>(vy0 - y), static_cast<uint32_t>(vx1 - vx0), static_cast<uint32_t>(vy1 - vy0)}, static_cast<int32_t>(vx0),
               static_cast<int32_t>(vy0));
}

// The cues of the showing text tracks that are active now.
void PageObjects::draw_cues(graphics::IRenderer2D& r, VideoSlot& v, int32_t x, int32_t y, uint32_t w, uint32_t h) {
  const double at = static_cast<double>(v.clip->position_us()) / 1e6;
  List<const media::VttCue*> active(allocator_);
  for (const auto& c : v.cues.view())
    if (c->showing && c->cue.start <= at && at < c->cue.end && !active.push_back(&c->cue)) return;
  if (active.count() == 0) return;
  List<UniquePointer<media::VttDrawOp>> ops(allocator_);
  const bool bar = v.controls && w >= 80 && h >= 40;
  if (!media::layout_vtt_cues(allocator_, active.view(), w, h, bar ? 24 : 0, &ops)) return;
  for (const auto& op : ops.view()) {
    const int32_t ox = x + op->x, oy = y + op->y;
    if ((op->background >> 24) != 0 && op->width != 0) r.fill_rect({ox, oy, op->width, op->height}, op->background);
    if (op->text.empty()) continue;
    r.draw_text(ox, oy, op->text.c_str(), op->color);
    if (op->flags & media::VttDrawOp::Bold) r.draw_text(ox + 1, oy, op->text.c_str(), op->color);
    if (op->flags & media::VttDrawOp::Underline) r.fill_rect({ox, oy + 14, op->width, 1}, op->color);
  }
}

// A video frame fitted into w x h at (x, y), scaled by the GPU's texture unit: the frame goes up at its own size, not scaled by the CPU first (a frame
// is new every time, so a scaled copy would not be drawn twice). False if the renderer cannot (the caller scales it).
bool PageObjects::draw_frame_on_gpu(graphics::IRenderer2D& r, const ImageSource& src, int32_t x, int32_t y, uint32_t w, uint32_t h, const Rect2D& clip) {
  if (!src.valid() || src.width == 0 || src.height == 0) return false;
  uint32_t dw = w, dh = static_cast<uint32_t>(uint64_t{src.height} * w / src.width);
  if (dh > h) {
    dh = h;
    dw = static_cast<uint32_t>(uint64_t{src.width} * h / src.height);
  }
  if (dw == 0 || dh == 0) return true;
  graphics::Surface s;
  // (the surface type is mutable; drawing from it only reads)
  s.pixels = ArrayView<uint32_t>(const_cast<uint32_t*>(src.pixels.data()), src.pixels.size());
  s.width = src.width;
  s.height = src.height;
  s.pitch = src.pitch;
  graphics::Matrix2D m;
  m.a = static_cast<float>(dw) / static_cast<float>(src.width);
  m.d = static_cast<float>(dh) / static_cast<float>(src.height);
  m.e = static_cast<float>(x + static_cast<int32_t>((w - dw) / 2));
  m.f = static_cast<float>(y + static_cast<int32_t>((h - dh) / 2));
  if (!r.push_clip_rect(clip)) {
    r.pop_clip();
    return false;
  }
  r.set_blend(graphics::BlendMode::Alpha);
  const bool ok = r.draw_image_transformed(s, {0, 0, src.width, src.height}, m, graphics::ImageFilter::Bilinear);
  r.pop_clip();
  return ok;
}

void PageObjects::draw_video(graphics::IRenderer2D& r, VideoSlot& v, int32_t x, int32_t y, uint32_t w, uint32_t h, const Rect2D& clip, bool pip_view) {
  r.set_blend(graphics::BlendMode::Alpha);
  const int64_t vx0 = x > clip.x ? x : clip.x, vy0 = y > clip.y ? y : clip.y;
  const int64_t vx1 = int64_t{x} + w < int64_t{clip.x} + clip.width ? int64_t{x} + w : int64_t{clip.x} + clip.width;
  const int64_t vy1 = int64_t{y} + h < int64_t{clip.y} + clip.height ? int64_t{y} + h : int64_t{clip.y} + clip.height;
  if (vx1 <= vx0 || vy1 <= vy0) return;
  r.fill_rect({static_cast<int32_t>(vx0), static_cast<int32_t>(vy0), static_cast<uint32_t>(vx1 - vx0), static_cast<uint32_t>(vy1 - vy0)}, 0xFF000000u);
  if (!pip_view && v.serial == pip_serial_ && !v.audio) {   // the picture is in the window of its own
    const char* message = "Playing in picture-in-picture";
    const int32_t tw = static_cast<int32_t>(StringView(message).size()) * 8;
    if (static_cast<int32_t>(w) > tw && h >= 16) r.draw_text(x + (static_cast<int32_t>(w) - tw) / 2, y + (static_cast<int32_t>(h) - 16) / 2, message, 0xFFB0B0B0u);
    return;
  }
  auto fit_draw = [&](Scaled& cache, const ImageSource& src, uint32_t frame) {
    uint32_t dw = w, dh = static_cast<uint32_t>(uint64_t{src.height} * w / src.width);
    if (dh > h) {
      dh = h;
      dw = static_cast<uint32_t>(uint64_t{src.width} * h / src.height);
    }
    if (dw == 0) dw = 1;
    if (dh == 0) dh = 1;
    draw_scaled(r, cache, src, frame, x + static_cast<int32_t>((w - dw) / 2), y + static_cast<int32_t>((h - dh) / 2), dw, dh, clip, true);
  };
  bool drawn = v.audio;   // (no picture to look for)
  if (!v.audio && v.clip && v.state == 1 && !v.picture.empty()) {
    uint32_t serial = 0;
    const uint32_t cw = v.clip->width();
    if (cw && v.clip->copy_picture(v.picture, cw, &serial)) {
      v.have_picture = true;
      v.picture_serial = serial;
    }
    if (v.have_picture) {
      ImageSource src;
      src.pixels = v.picture;
      src.width = cw;
      src.height = v.clip->height();
      src.pitch = cw;
      if (!(r.accelerated() && draw_frame_on_gpu(r, src, x, y, w, h, clip))) fit_draw(v.scaled, src, v.picture_serial);
      drawn = true;
    }
  }
  if (!drawn && v.poster_cache >= 0) {
    const CachedImage& c = *cache_[static_cast<uint64_t>(v.poster_cache)];
    const ImageSource src = {c.image.frame(0), c.image.width(), c.image.height(), c.image.width()};
    fit_draw(v.poster_scaled, src, 0);
    drawn = true;
  }
  if (!drawn) {
    const char* message = v.state == 2 ? "This video cannot be played" : v.state == 0 && v.url.empty() ? "No video" : "Loading video...";
    const int32_t tw = static_cast<int32_t>(StringView(message).size()) * 8;
    if (static_cast<int32_t>(w) > tw && h >= 16) r.draw_text(x + (static_cast<int32_t>(w) - tw) / 2, y + (static_cast<int32_t>(h) - 16) / 2, message, 0xFFB0B0B0u);
  }
  if (!v.audio && v.clip && v.cues.count() != 0) draw_cues(r, v, x, y, w, h);
  if (v.controls && !pip_view && w >= 80 && (v.audio ? h >= 24 : h >= 40)) {
    const int32_t bar = v.audio ? static_cast<int32_t>(h - 24) / 2 : static_cast<int32_t>(h) - 24;
    r.fill_rect(v.audio ? Rect2D{x, y, w, h} : Rect2D{x, y + bar, w, 24}, v.audio ? 0xFF202020u : 0xC0101010u);
    const bool playing = slot_playing(v);
    if (playing) {
      r.fill_rect({x + 9, y + bar + 6, 4, 12}, 0xFFFFFFFFu);
      r.fill_rect({x + 16, y + bar + 6, 4, 12}, 0xFFFFFFFFu);
    } else {
      r.fill_triangle({static_cast<float>(x + 9), static_cast<float>(y + bar + 6)}, {static_cast<float>(x + 9), static_cast<float>(y + bar + 18)},
                      {static_cast<float>(x + 21), static_cast<float>(y + bar + 12)}, 0xFFFFFFFFu);
    }
    String text(allocator_);
    double duration = v.clip ? static_cast<double>(v.clip->duration_us()) / 1e6 : 0;
    if (duration < 0 || duration > 1e9) duration = 0;   // (not known, or a stream with no end)
    const double current = v.clip ? static_cast<double>(v.clip->position_us()) / 1e6 : 0;
    format_time(current, &text);
    text.append(" / ");
    format_time(duration, &text);
    const int32_t text_w = static_cast<int32_t>(text.size()) * 8;
    const bool show_time = static_cast<int32_t>(w) > 32 + text_w + 40;
    const int32_t track_x = x + 32, track_w = static_cast<int32_t>(w) - 40 - (show_time ? text_w + 8 : 0);
    if (track_w > 8) {
      r.fill_rect({track_x, y + bar + 11, static_cast<uint32_t>(track_w), 2}, 0xFF707070u);
      const double fraction = duration > 0 ? (current > duration ? 1 : current / duration) : 0;
      const int32_t played = static_cast<int32_t>(fraction * track_w);
      if (played > 0) r.fill_rect({track_x, y + bar + 11, static_cast<uint32_t>(played), 2}, 0xFFFFFFFFu);
      r.fill_rect({track_x + played - 2, y + bar + 7, 5, 10}, 0xFFFFFFFFu);
    }
    if (show_time) r.draw_text(x + static_cast<int32_t>(w) - text_w - 6, y + bar + 4, text.data(), 0xFFFFFFFFu);
  }
}

void PageObjects::paint_pip(graphics::IRenderer2D& r, uint32_t serial, int32_t x, int32_t y, uint32_t w, uint32_t h, const Rect2D& clip) {
  Lock lock(*this);
  accelerated_ = r.accelerated();
  VideoSlot* v = find_video(serial);
  if (v) draw_video(r, *v, x, y, w, h, clip, true);
  else r.fill_rect(clip, 0xFF000000u);
}

void PageObjects::video_toggle(uint32_t serial) {
  Lock lock(*this);
  VideoSlot* v = find_video(serial);
  if (!v) return;
  if (slot_playing(*v) || v->wants_play) pause_slot(*v);
  else play_slot(*v);
}

void PageObjects::paint_object(graphics::IRenderer2D& r, uint32_t node, ObjectKind kind, int32_t x, int32_t y, uint32_t w, uint32_t h, const Rect2D& clip) {
  Lock lock(*this);
  accelerated_ = r.accelerated();
  switch (kind) {
    case ObjectKind::Image: {
      ImageSlot* s = find_image(node);
      if (!s || s->state != 1 || s->cache < 0) return;
      CachedImage& c = *cache_[static_cast<uint64_t>(s->cache)];
      const uint32_t frame = image_frame(c);
      const ArrayView<uint32_t> px = c.image.frame(frame);
      const ImageSource src = {px, c.image.width(), c.image.height(), c.image.width()};
      draw_scaled(r, s->scaled, src, image_key(c), x, y, w, h, clip, false);
      break;
    }
    case ObjectKind::Video:
    case ObjectKind::Audio: {
      VideoSlot* v = find_video(node);
      if (v) draw_video(r, *v, x, y, w, h, clip);
      break;
    }
    case ObjectKind::Svg: {
      SvgSlot* s = find_svg(node);
      if (s && s->bitmap) s->bitmap->paint(r, x, y, w, h, clip);
      break;
    }
    case ObjectKind::Canvas: {
      CanvasSlot* c = find_canvas(node);
      if (c && c->bitmap) c->bitmap->paint(r, x, y, w, h, clip);
      break;
    }
    default: break;
  }
}

bool PageObjects::object_clicked(uint32_t serial, int32_t lx, int32_t ly, uint32_t w, uint32_t h) {
  Lock lock(*this);
  VideoSlot* v = find_video(serial);
  if (!v || !v->controls || !v->clip) return false;
  const bool on_bar = v->audio ? h >= 24 : h >= 40 && ly >= static_cast<int32_t>(h) - 24;
  if (on_bar && lx >= 32) {
    const int32_t track_w = static_cast<int32_t>(w) - 40 - 
        (static_cast<int32_t>(w) > 32 + 13 * 8 + 40 ? 13 * 8 + 8 : 0);
    if (track_w > 8 && lx <= 32 + track_w) {
      const double fraction = static_cast<double>(lx - 32) / track_w;
      const double duration = static_cast<double>(v->clip->duration_us());
      if (duration > 0 && duration < 9e15) seek_slot(*v, static_cast<int64_t>(fraction * duration));
      return true;
    }
    return false;
  }
  if (slot_playing(*v)) pause_slot(*v);
  else play_slot(*v);
  dirty_ = true;
  return true;
}

// --- Script side ----------------------------------------------------------------------------------------------------------------

void PageObjects::image_state(const dom::Node* img, ImageState* out) {
  Lock lock(*this);
  ImageSlot* s = find_image(img->serial);
  if (!s) return;
  out->known = true;
  out->current_source.assign(s->url.view());
  if (s->state == 1 && s->cache >= 0) {
    out->complete = !s->waiting;   // (another picture is to take its place)
    out->width = cache_[static_cast<uint64_t>(s->cache)]->width;
    out->height = cache_[static_cast<uint64_t>(s->cache)]->height;
  } else if (s->state == 2) {
    out->complete = true;
    out->broken = true;
  } else {
    out->complete = s->url.empty();
  }
  // (a script gave it another address since: that one is still to come, whatever is shown now)
  if (String wanted(allocator_); choose_source(img, media_, &wanted) && !wanted.view().equals(s->source.view())) out->complete = false;
}

bool PageObjects::image_pixels(uint32_t serial, ImageSource* out, bool* origin_clean) {
  Lock lock(*this);
  *origin_clean = false;
  ImageSlot* s = find_image(serial);
  if (!s || s->state != 1 || s->cache < 0) return false;
  const CachedImage& c = *cache_[static_cast<uint64_t>(s->cache)];
  *origin_clean = c.cors_same_origin;
  if (c.released) {   // (far from the window, its pixels given back: the next sync() decodes it again, as a script wants it)
    restore_due_ = restore_due_ || c.held != 0;
    s->far = false;
    return false;
  }
  const ArrayView<uint32_t> px = c.image.frame(image_frame(c));
  out->pixels = px;
  out->width = c.image.width();
  out->height = c.image.height();
  out->pitch = c.image.width();
  return true;
}

bool PageObjects::video_pixels(uint32_t serial, ImageSource* out, bool* origin_clean) {
  Lock lock(*this);
  *origin_clean = false;
  VideoSlot* v = find_video(serial);
  if (!v || !v->clip || v->picture.empty()) return false;
  // (a DASH stream is clean only while every part of it fetched so far was: a manifest may name segments on any server)
  *origin_clean = v->cors_same_origin && (!v->dash_fetcher || v->dash_fetcher->cors_same_origin());
  const uint32_t cw = v->clip->width();
  uint32_t picture_serial = 0;
  if (cw && v->clip->copy_picture(v->picture, cw, &picture_serial)) {
    v->have_picture = true;
    v->picture_serial = picture_serial;
  }
  if (!v->have_picture) return false;
  out->pixels = v->picture;
  out->width = cw;
  out->height = v->clip->height();
  out->pitch = cw;
  return true;
}

PageObjects::CanvasSlot* PageObjects::find_canvas_slot(uint32_t serial) { return find_canvas(serial); }

bool PageObjects::canvas_origin_clean(uint32_t serial) {
  Lock lock(*this);
  const CanvasSlot* s = find_canvas(serial);
  return !s || s->origin_clean;   // (a canvas with no slot has never been drawn on)
}

void PageObjects::taint_canvas(uint32_t serial) {
  Lock lock(*this);
  CanvasSlot* s = find_canvas(serial);
  if (!s) {   // (not drawn on yet, but it must stay tainted when it is: a slot without a bitmap keeps the flag)
    auto fresh = UniquePointer<CanvasSlot>::make(allocator_);
    if (!fresh || !canvases_.push_back(util::move(fresh))) [[unlikely]] return;
    s = canvases_[canvases_.count() - 1].get();
    s->serial = serial;
  }
  s->origin_clean = false;
}

void PageObjects::set_bitmap_renderer_origin_clean(uint32_t serial, bool clean) {
  if (!clean) {
    taint_canvas(serial);
    return;
  }
  Lock lock(*this);
  if (CanvasSlot* s = find_canvas(serial)) s->origin_clean = true;   // (no slot: never tainted)
}

CanvasBitmap* PageObjects::existing_canvas(uint32_t serial) {
  Lock lock(*this);
  CanvasSlot* s = find_canvas(serial);
  return s && s->bitmap ? s->bitmap.get() : nullptr;
}

CanvasBitmap* PageObjects::canvas(uint32_t serial, uint32_t width, uint32_t height) {
  Lock lock(*this);
  CanvasSlot* s = find_canvas(serial);
  if (s && s->bitmap && s->width == width && s->height == height) return s->bitmap.get();
  if (s && s->bitmap) {
    canvas_pixels_ -= uint64_t{s->width} * s->height;
    s->bitmap = UniquePointer<CanvasBitmap>();
  }
  if (canvas_pixels_ + uint64_t{width} * height > kMaxCanvasPixels) return nullptr;
  if (!s) {
    auto fresh = UniquePointer<CanvasSlot>::make(allocator_);
    if (!fresh || !canvases_.push_back(util::move(fresh))) [[unlikely]] return nullptr;
    s = canvases_[canvases_.count() - 1].get();
    s->serial = serial;
  }
  auto bitmap = UniquePointer<CanvasBitmap>::make(allocator_, allocator_, width, height);
  if (!bitmap || !bitmap->valid()) return nullptr;
  s->bitmap = util::move(bitmap);
  s->width = width;
  s->height = height;
  canvas_pixels_ += uint64_t{width} * height;
  dirty_ = true;
  return s->bitmap.get();
}

media::DashClient* PageObjects::video_dash(uint32_t serial, int64_t* playhead_us) {
  VideoSlot* v = find_video(serial);
  if (!v || !v->dash) return nullptr;
  *playhead_us = v->clip ? v->clip->position_us() : 0;
  return v->dash.get();
}

void PageObjects::video_set_cues(uint32_t serial, List<UniquePointer<TrackCue>>&& cues) {
  Lock lock(*this);
  VideoSlot* v = ensure_video(serial);
  if (!v) return;
  v->cues.clear();
  for (uint64_t i = 0; i < cues.count(); ++i)
    if (!v->cues.push_back(util::move(cues[i]))) break;
  v->active_signature = 0;   // (the next update() says which are active: script asks for that when it sets them)
  dirty_ = true;
}

void PageObjects::video_quality(uint32_t serial, uint64_t* presented, uint64_t* dropped) {
  Lock lock(*this);
  *presented = *dropped = 0;
  VideoSlot* v = find_video(serial);
  if (!v || !v->clip || !v->clip->frame_counts(presented, dropped)) *presented = *dropped = 0;
}

void PageObjects::video_state(uint32_t serial, VideoState* out) {
  Lock lock(*this);
  VideoSlot* v = find_video(serial);
  if (!v) return;
  out->known = true;
  out->ready = v->clip && v->state == 1;
  out->loop = v->loop;
  out->muted = v->muted;
  out->volume = v->volume;
  out->ended = v->ended;
  out->seeking = v->seeking;
  out->rate = v->rate;
  out->default_rate = v->default_rate;
  out->error_code = v->error_code;
  if (v->clip && v->state == 1 && v->clip->dynamic()) {   // a media source: what it says is what there is
    out->dynamic = true;
    out->ready_state = v->clip->ready_state();
    out->ready = out->ready_state >= 1;
    out->paused = !(v->wants_play || slot_playing(*v));
    out->current_time = static_cast<double>(v->clip->position_us()) / 1e6;
    const int64_t duration = v->clip->duration_us();
    out->duration = duration < 0 ? -1 : duration == INT64_MAX ? __builtin_huge_val() : static_cast<double>(duration) / 1e6;
    out->played_end = static_cast<double>(v->played_end_us) / 1e6;
    if (out->played_end < out->current_time) out->played_end = out->current_time;
    out->width = out->ready ? v->clip->width() : 0;
    out->height = out->ready ? v->clip->height() : 0;
    out->network_state = out->ready ? 1 : 2;
    if (const uint8_t code = v->clip->error()) out->error_code = code;
    double pairs[VideoState::kMaxRanges * 2];
    out->buffered_count = v->clip->buffered(ArrayView<double>(pairs, VideoState::kMaxRanges * 2));
    for (uint32_t i = 0; i < out->buffered_count * 2; ++i) out->buffered_ranges[i] = pairs[i];
    out->seekable_count = v->clip->seekable(ArrayView<double>(pairs, VideoState::kMaxRanges * 2));
    for (uint32_t i = 0; i < out->seekable_count * 2; ++i) out->seekable_ranges[i] = pairs[i];
  } else if (out->ready) {
    out->paused = !(v->wants_play || slot_playing(*v));
    out->current_time = static_cast<double>(v->clip->position_us()) / 1e6;
    out->duration = static_cast<double>(v->clip->duration_us()) / 1e6;
    out->buffered_end = out->duration;
    out->played_end = static_cast<double>(v->played_end_us) / 1e6;
    if (out->played_end < out->current_time) out->played_end = out->current_time;
    out->width = v->clip->width();
    out->height = v->clip->height();
    out->ready_state = 4;
    out->network_state = 1;
  } else {
    out->paused = !v->wants_play;
    if (v->pending_seek_us > 0) out->current_time = static_cast<double>(v->pending_seek_us) / 1e6;
    out->ready_state = 0;
    out->network_state = v->state == 2 ? 3 : v->has_source ? 2 : 0;
  }
}

// The speed the clip plays at, and the sound it makes while it is made to keep up by seeking (that would only crackle).
void PageObjects::apply_rate(VideoSlot& v) {
  if (!v.clip) return;
  v.emulate_rate = !v.clip->set_rate(v.rate);
  if (!v.emulate_rate && v.throttled) {
    v.throttled = false;
    v.clip->play();
  }
  apply_volume(v);
  reanchor(v);
}

void PageObjects::apply_volume(VideoSlot& v) {
  if (v.clip) v.clip->set_volume(v.volume, v.muted || (v.emulate_rate && v.rate != 1));
}

void PageObjects::reanchor(VideoSlot& v) {
  v.anchor_ms = now_ms_;
  v.anchor_us = v.clip ? v.clip->position_us() : 0;
}

// A clip that cannot play at the page's playbackRate is kept on time: where it should be is how far the host clock has gone since the anchor, times the
// rate. Ahead of that it waits (paused for a moment); behind it, it is moved on.
void PageObjects::follow_clock(VideoSlot& v) {
  if (!v.clip || !v.emulate_rate || !(v.wants_play || slot_playing(v)) || v.ended) return;
  if (v.anchor_ms == 0) {   // (nothing has told the clock yet)
    reanchor(v);
    return;
  }
  const int64_t elapsed_us = now_ms_ > v.anchor_ms ? static_cast<int64_t>(now_ms_ - v.anchor_ms) * 1000 : 0;
  int64_t target = v.anchor_us + static_cast<int64_t>(static_cast<double>(elapsed_us) * v.rate);
  const int64_t duration = v.clip->duration_us();
  if (duration > 0 && target >= duration) {
    if (v.loop) {
      target %= duration;
      v.anchor_us = target;
      v.anchor_ms = now_ms_;
      v.clip->seek(target);
    } else {   // the end: the clip stops there, which update() takes as the end of the file
      v.clip->seek(duration);
      v.clip->pause();
      v.throttled = false;
    }
    return;
  }
  const int64_t ahead = v.clip->position_us() - target;
  if (ahead > 40000) {
    if (!v.throttled && v.clip->playing()) {
      v.clip->pause();
      v.throttled = true;
    }
  } else {
    if (v.throttled) {
      v.throttled = false;
      v.clip->play();
    }
    if (ahead < -120000) v.clip->seek(target);
  }
}

bool PageObjects::play_slot(VideoSlot& v) {
  if (v.state == 2 || (!v.clip && !v.has_source)) return false;
  const bool was_paused = !v.wants_play && !slot_playing(v);
  v.wants_play = true;
  if (!v.clip) {   // still on its way: it plays as soon as it is there
    if (was_paused) {
      queue(v.serial, "play");
      queue(v.serial, "waiting");
      v.play_pending = true;
    }
    return true;
  }
  if (v.ended) seek_slot(v, 0);
  v.ended = false;
  if (!slot_playing(v)) {
    if (!v.clip->play()) {
      v.wants_play = false;
      return false;
    }
    if (was_paused) queue(v.serial, "play");
    if (v.clip->dynamic() && v.clip->ready_state() < 3) {
      queue(v.serial, "waiting");
      v.play_pending = true;   // ("playing" is fired by watch_dynamic() when there is data to play)
    } else {
      queue(v.serial, "playing");
    }
  }
  v.was_playing = true;
  reanchor(v);
  dirty_ = true;
  return true;
}

void PageObjects::pause_slot(VideoSlot& v) {
  const bool was_playing = v.wants_play || slot_playing(v);
  v.wants_play = false;
  v.was_playing = false;
  v.play_pending = false;
  v.throttled = false;
  if (v.clip && v.clip->playing()) v.clip->pause();
  if (was_playing) {
    queue(v.serial, "timeupdate");
    queue(v.serial, "pause");
    dirty_ = true;
  }
}

void PageObjects::seek_slot(VideoSlot& v, int64_t microseconds) {
  if (microseconds < 0) microseconds = 0;
  if (!v.clip) {
    v.pending_seek_us = microseconds;
    return;
  }
  const int64_t duration = v.clip->duration_us();
  if (duration > 0 && microseconds > duration) microseconds = duration;
  v.clip->seek(microseconds);
  v.ended = false;
  v.seeking = true;
  queue(v.serial, "seeking");
  reanchor(v);
  if (v.throttled) {   // (picks up again from the new place)
    v.throttled = false;
    v.clip->play();
  }
  dirty_ = true;
}

bool PageObjects::video_play(uint32_t serial, bool audio, bool has_source) {
  Lock lock(*this);
  VideoSlot* v = ensure_video(serial);
  if (!v) [[unlikely]] return false;
  v->audio = audio;
  if (has_source) v->has_source = true;
  return play_slot(*v);
}

void PageObjects::video_pause(uint32_t serial) {
  Lock lock(*this);
  VideoSlot* v = find_video(serial);
  if (v) pause_slot(*v);
}

void PageObjects::video_seek(uint32_t serial, double seconds) {
  Lock lock(*this);
  VideoSlot* v = ensure_video(serial);
  if (!v || seconds != seconds) return;
  // (kept inside what an int64_t of microseconds holds; seek_slot() clamps to the duration)
  if (seconds > 9e9) seconds = 9e9;
  seek_slot(*v, seconds < 0 ? 0 : static_cast<int64_t>(seconds * 1e6));
}

void PageObjects::video_set_keys(uint32_t serial, uint32_t keys) {
  Lock lock(*this);
  VideoSlot* v = ensure_video(serial);
  if (!v) return;
  v->keys = keys;
  if (v->mse_clip) v->mse_clip->set_keys(keys ? eme_.find(keys) : nullptr);
  v->waiting_key_sent = false;
  dirty_ = true;
}

void PageObjects::video_set_volume(uint32_t serial, double volume) {
  Lock lock(*this);
  VideoSlot* v = ensure_video(serial);
  if (!v) return;
  const double clamped = volume < 0 ? 0 : volume > 1 ? 1 : volume;
  if (clamped == v->volume) return;
  v->volume = clamped;
  apply_volume(*v);
  queue(serial, "volumechange");
}

void PageObjects::video_set_muted(uint32_t serial, bool muted) {
  Lock lock(*this);
  VideoSlot* v = ensure_video(serial);
  if (!v || v->muted == muted) return;
  v->muted = muted;
  apply_volume(*v);
  queue(serial, "volumechange");
}

void PageObjects::video_set_loop(uint32_t serial, bool loop) {
  Lock lock(*this);
  VideoSlot* v = find_video(serial);
  if (!v) return;
  v->loop = loop;
  if (v->clip) v->clip->set_looping(loop);
}

void PageObjects::video_set_rate(uint32_t serial, double rate) {
  Lock lock(*this);
  VideoSlot* v = ensure_video(serial);
  if (!v || rate != rate || rate < 0 || rate > 16 || rate == v->rate) return;
  v->rate = rate;
  apply_rate(*v);
  queue(serial, "ratechange");
}

void PageObjects::video_set_default_rate(uint32_t serial, double rate) {
  Lock lock(*this);
  VideoSlot* v = ensure_video(serial);
  if (!v || rate != rate || rate < 0 || rate > 16 || rate == v->default_rate) return;
  v->default_rate = rate;
  queue(serial, "ratechange");
}

void PageObjects::video_load(uint32_t serial) {
  Lock lock(*this);
  VideoSlot* v = find_video(serial);
  if (!v) return;
  if (v->clip || v->state != 0) queue(serial, "emptied");
  release_mse(*v);
  v->clip = UniquePointer<IVideoClip>();
  v->state = 0;
  v->url.clear();
  v->have_picture = false;
  v->ended = v->seeking = v->throttled = v->wants_play = v->was_playing = v->play_pending = false;
  v->error_code = 0;
  v->pending_seek_us = -1;
  v->played_end_us = 0;
  if (v->rate != v->default_rate) {
    v->rate = v->default_rate;
    queue(serial, "ratechange");
  }
  dirty_ = true;
}

}  // namespace browser
