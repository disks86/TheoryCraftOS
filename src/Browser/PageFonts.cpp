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

#include "Browser/PageFonts.hpp"
#include "Browser/Objects.hpp"
#include "Browser/Url.hpp"

namespace browser {

namespace {

// Formats the font system reads (not Embedded OpenType and SVG fonts). No format given: it is tried.
constexpr bool readable(FontFormat format) {
  return format == FontFormat::None || format == FontFormat::Woff || format == FontFormat::Woff2 || format == FontFormat::TrueType || format == FontFormat::OpenType || format == FontFormat::Collection;
}

font::FontStyle style_of(uint8_t css) { return css == 1 ? font::FontStyle::Italic : css == 2 ? font::FontStyle::Oblique : font::FontStyle::Normal; }

// A face like `from` without its file. Null if memory ran out.
SharedPointer<font::WebFontFace> copy_of(allocators::IAllocator& allocator, const font::WebFontFace& from) {
  SharedPointer<font::WebFontFace> face = SharedPointer<font::WebFontFace>::make(allocator, allocator);
  if (!face || !face->family.assign(from.family.view())) [[unlikely]] return SharedPointer<font::WebFontFace>();
  face->weight_min = from.weight_min;
  face->weight_max = from.weight_max;
  face->stretch_min = from.stretch_min;
  face->stretch_max = from.stretch_max;
  face->style = from.style;
  face->slant_min = from.slant_min;
  face->slant_max = from.slant_max;
  face->weight_auto = from.weight_auto;
  face->stretch_auto = from.stretch_auto;
  face->style_auto = from.style_auto;
  face->adjustment = from.adjustment;
  if (!face->features.append(from.features.view()) || !face->variations.append(from.variations.view())) [[unlikely]] return SharedPointer<font::WebFontFace>();
  for (const font::CodepointRange& r : from.ranges.view())
    if (!face->ranges.push_back(r)) [[unlikely]] return SharedPointer<font::WebFontFace>();
  return face;
}

constexpr bool is_css_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }
constexpr char lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; }
constexpr bool is_name_char(char c) {
  return (lower(c) >= 'a' && lower(c) <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '\\' || static_cast<uint8_t>(c) >= 0x80;
}

// Does `address` start with a scheme ("https:", "data:")?
bool has_scheme(StringView address) {
  uint64_t i = 0;
  while (i < address.size() && ((lower(address[i]) >= 'a' && lower(address[i]) <= 'z') || (i > 0 && ((address[i] >= '0' && address[i] <= '9') || address[i] == '+' || address[i] == '-' || address[i] == '.')))) ++i;
  return i > 0 && i < address.size() && address[i] == ':';
}

}  // namespace

bool PageFonts::make_face(StringView family, const FontFace& css, Face* out) {
  SharedPointer<font::WebFontFace> face = SharedPointer<font::WebFontFace>::make(allocator_, allocator_);
  if (!face || !face->family.assign(family)) [[unlikely]] return false;
  face->weight_min = css.weight_min;
  face->weight_max = css.weight_max;
  face->stretch_min = static_cast<uint16_t>(css.stretch_min_x10 / 10);
  face->stretch_max = static_cast<uint16_t>(css.stretch_max_x10 / 10);
  face->style = style_of(css.style);
  face->slant_min = static_cast<float>(css.oblique_min_x100) / 100;
  face->slant_max = static_cast<float>(css.oblique_max_x100) / 100;
  face->weight_auto = css.weight_auto;
  face->stretch_auto = css.stretch_auto;
  face->style_auto = css.style_auto;
  face->adjustment = css.adjustment;
  if (!font::add_variant_features(css.variant, &face->features)) [[unlikely]] return false;
  (void)font::parse_feature_settings(css.features, &face->features);
  (void)font::parse_variation_settings(css.variations, &face->variations);
  for (const UnicodeRange& r : css.unicode_ranges)
    if (!face->ranges.push_back({r.first, r.last})) [[unlikely]] return false;
  out->face = face;
  return true;
}

bool PageFonts::next_source(StringView sources, uint64_t* at, StringView* source) {
  if (*at >= sources.size()) return false;
  uint64_t end = sources.find('\n', *at);
  if (end == StringView::npos) end = sources.size();
  *source = sources.substr(*at, end - *at);
  *at = end + 1;
  return true;
}

bool PageFonts::absolute(allocators::IAllocator& allocator, StringView base, StringView value, String* out) {
  if (value.starts_with("data:") || value.starts_with(kLocal) || value.starts_with(kBuffer)) return out->assign(value);
  return resolve_reference(allocator, base, value, out);
}

bool PageFonts::declare(const StyleSheet& sheet, StringView base) {
  css_faces_.clear();
  const uint32_t count = sheet.font_face_count();
  for (uint32_t i = 0; i < count; ++i) {
    FontFace css;
    if (!sheet.font_face(i, &css)) break;
    Face entry(allocator_);
    for (uint32_t k = 0; k < css.source_count; ++k) {
      const FontFaceSource& s = css.sources[k];
      if (!s.supported_tech || !readable(s.format)) continue;
      String address(allocator_);
      if (s.local) {
        if (!address.assign(kLocal) || !address.append(s.value)) [[unlikely]] return false;
      } else if (!absolute(allocator_, base, s.value, &address)) {
        continue;
      }
      if (address.view().find('\n') != StringView::npos) continue;
      if (!entry.sources.append(address.view()) || !entry.sources.push_back('\n')) [[unlikely]] return false;
    }
    bool changed;
    if (!make_face(css.family, css, &entry) || !settle(entry, &changed) || !css_faces_.push_back(util::move(entry))) [[unlikely]] return false;
  }
  return publish();
}

bool PageFonts::settle(Face& entry, bool* changed) {
  SharedPointer<const font::WebFontFile> data;
  bool open = false;
  StringView source;
  for (uint64_t at = 0; next_source(entry.sources.view(), &at, &source);) {
    const File* known = find(source);
    open = !known;
    if (known) data = known->data;
    if (open || data) break;   // (one that was tried before, without luck, is passed over)
  }
  const bool failed = !open && !data;
  *changed = data.get() != entry.face->file.get() || failed != entry.face->failed;
  if (!*changed) return true;
  SharedPointer<font::WebFontFace> face = copy_of(allocator_, *entry.face);
  if (!face) [[unlikely]] return false;
  face->file = data;
  face->failed = failed;
  entry.face = face;
  return true;
}

bool PageFonts::publish() {
  ++version_;
  list_ = SharedPointer<const font::WebFontList>();
  if (css_faces_.count() + script_faces_.count() == 0) return true;
  SharedPointer<font::WebFontList> list = SharedPointer<font::WebFontList>::make(allocator_, allocator_);
  if (!list) [[unlikely]] return false;
  for (const Face& f : css_faces_.view())
    if (!list->faces.push_back(f.face)) [[unlikely]] return false;
  for (const Face& f : script_faces_.view())
    if (!list->faces.push_back(f.face)) [[unlikely]] return false;
  list_ = list;
  return true;
}

const PageFonts::File* PageFonts::find(StringView address) const {
  for (const File& f : files_.view())
    if (f.address.view().equals(address)) return &f;
  return nullptr;
}

uint64_t PageFonts::room() const {
  const uint64_t left = loaded_bytes_ < kMaxTotalBytes ? kMaxTotalBytes - loaded_bytes_ : 0;
  return left < kMaxFileBytes ? left : kMaxFileBytes;
}

// Remembers what came of an address, in place of what was known of it. Null if memory ran out.
const PageFonts::File* PageFonts::keep(StringView address, SharedPointer<const font::WebFontFile> data) {
  const uint64_t size = data ? data->sfnt.size() : 0;
  for (File& f : files_) {
    if (!f.address.view().equals(address)) continue;
    loaded_bytes_ += size - (f.data ? f.data->sfnt.size() : 0);
    f.data = data;
    return &f;
  }
  File file(allocator_);
  file.data = data;
  if (!file.address.assign(address) || !files_.push_back(util::move(file))) [[unlikely]] return nullptr;
  loaded_bytes_ += size;
  return &files_[files_.count() - 1];
}

const PageFonts::File* PageFonts::fetch(StringView address, IFontSource& source) {
  if (const File* known = find(address)) return known;
  if (address.starts_with(kLocal)) return keep(address, font::load_local_font(allocator_, address.substr(kLocal.size()), room()));
  ByteBuffer bytes(allocator_);
  bool got;
  if (address.starts_with("data:")) {
    String type(allocator_);
    got = decode_data_url(allocator_, address, &bytes, &type);
  } else {
    got = source.fetch_font(address, kMaxFileBytes, &bytes);
  }
  return keep(address, got ? font::load_web_font(allocator_, bytes.view(), room()) : SharedPointer<const font::WebFontFile>());
}

bool PageFonts::load(ArrayView<const uint32_t> wanted, IFontSource& source, bool* changed) {
  *changed = false;
  for (const uint32_t w : wanted)   // (they download side by side)
    if (w < css_faces_.count()) {
      uint64_t at = 0;
      StringView address;
      if (next_source(css_faces_[w].sources.view(), &at, &address) && !address.starts_with("data:") && !address.starts_with(kLocal) && !find(address)) source.prefetch_font(address);
    }
  for (const uint32_t w : wanted) {
    if (w >= css_faces_.count()) {
      const uint32_t index = static_cast<uint32_t>(w - css_faces_.count());
      bool told = index >= script_faces_.count();
      for (const uint32_t a : asked_.view()) told = told || a == index;
      if (!told && !asked_.push_back(index)) [[unlikely]] return false;
      continue;
    }
    Face& face = css_faces_[w];
    StringView address;
    for (uint64_t at = 0; next_source(face.sources.view(), &at, &address);) {
      const File* file = fetch(address, source);
      if (!file) [[unlikely]] return false;
      if (file->data) break;
    }
    bool fresh;
    if (!settle(face, &fresh)) [[unlikely]] return false;
    *changed = *changed || fresh;
  }
  return !*changed || publish();
}

bool PageFonts::set_script_face(uint32_t index, StringView family, const FontFace& css, StringView sources, StringView base) {
  if (index > script_faces_.count() || index >= kMaxScriptFaces) [[unlikely]] return false;
  Face entry(allocator_);
  StringView value;
  for (uint64_t at = 0; next_source(sources, &at, &value);) {
    String source(allocator_);
    if (!absolute(allocator_, base, value, &source)) continue;
    if (!entry.sources.append(source.view()) || !entry.sources.push_back('\n')) [[unlikely]] return false;
  }
  bool changed;
  if (!make_face(family, css, &entry) || !settle(entry, &changed)) [[unlikely]] return false;
  if (index < script_faces_.count()) script_faces_[index] = util::move(entry);
  else if (!script_faces_.push_back(util::move(entry))) [[unlikely]] return false;
  return publish();
}

bool PageFonts::remove_script_face(uint32_t index) {
  if (index >= script_faces_.count()) [[unlikely]] return false;
  script_faces_.remove_at(index);
  asked_.clear();   // (the numbers are others now: what is still needed is asked for again)
  drop_unused_buffers();
  return publish();
}

void PageFonts::drop_unused_buffers() {
  for (uint64_t i = files_.count(); i-- > 0;) {
    if (!files_[i].address.view().starts_with(kBuffer)) continue;
    bool used = false;
    for (const Face& f : script_faces_.view()) {
      StringView source;
      for (uint64_t at = 0; next_source(f.sources.view(), &at, &source);) used = used || source.equals(files_[i].address.view());
    }
    if (used) continue;
    if (files_[i].data) loaded_bytes_ -= files_[i].data->sfnt.size();
    files_.remove_at(i);
  }
}

void PageFonts::take_asked(List<uint32_t>* out) {
  out->clear();
  for (const uint32_t index : asked_.view()) out->push_back(index);
  asked_.clear();
}

PageFonts::SourceState PageFonts::state(StringView source) const {
  const File* known = find(source);
  return !known ? SourceState::Unknown : known->data ? SourceState::Loaded : SourceState::Failed;
}

bool PageFonts::store(StringView source, ConstByteView bytes) {
  const File* known = find(source);
  if (known && known->data) return true;
  SharedPointer<const font::WebFontFile> data = source.starts_with(kLocal) ? font::load_local_font(allocator_, source.substr(kLocal.size()), room())
                                                                          : font::load_web_font(allocator_, bytes, room());
  const bool usable = static_cast<bool>(data);
  if (!keep(source, util::move(data))) [[unlikely]] return false;
  bool changed = false, fresh;
  for (List<Face>* faces : {&css_faces_, &script_faces_})
    for (Face& f : *faces) {
      if (!settle(f, &fresh)) [[unlikely]] return false;
      changed = changed || fresh;
    }
  return (!changed || publish()) && usable;
}

bool rebase_css_urls(allocators::IAllocator& allocator, StringView css, StringView base, String* out) {
  uint64_t copied = 0;   // css[0..copied) is in `out`
  uint64_t i = 0;
  while (i < css.size()) {
    const char c = css[i];
    if (c == '/' && i + 1 < css.size() && css[i + 1] == '*') {
      const uint64_t end = css.find("*/", i + 2);
      i = end == StringView::npos ? css.size() : end + 2;
      continue;
    }
    if (c == '"' || c == '\'') {
      for (++i; i < css.size() && css[i] != c && css[i] != '\n'; ++i) i += css[i] == '\\';
      ++i;
      continue;
    }
    if (c == '\\') {
      i += 2;
      continue;
    }
    const bool url = lower(c) == 'u' && css.size() - i > 4 && lower(css[i + 1]) == 'r' && lower(css[i + 2]) == 'l' && css[i + 3] == '(' && (i == 0 || !is_name_char(css[i - 1]));
    if (!url) {
      ++i;
      continue;
    }
    uint64_t at = i + 4;
    while (at < css.size() && is_css_space(css[at])) ++at;
    const char quote = at < css.size() && (css[at] == '"' || css[at] == '\'') ? css[at] : '\0';
    at += quote != '\0';
    const uint64_t start = at;
    bool escaped = false;
    while (at < css.size() && (quote ? css[at] != quote && css[at] != '\n' : css[at] != ')' && !is_css_space(css[at]))) {
      escaped = escaped || css[at] == '\\';
      at += css[at] == '\\' ? 2 : 1;
    }
    if (at >= css.size()) break;   // (cut off: the rest is as it was)
    const StringView address = css.substr(start, at - start);
    uint64_t next = at + (quote != '\0');
    while (next < css.size() && is_css_space(css[next])) ++next;
    i = next;
    String absolute(allocator);
    // (one with escapes stays as it is: reading them here would need the parser; "#name" is a place in the page, not a file)
    if (escaped || next >= css.size() || css[next] != ')' || address.empty() || address[0] == '#' || has_scheme(address) || !resolve_reference(allocator, base, address, &absolute)) continue;
    const uint64_t hash = address.find('#');   // (dropped by resolve_reference: an SVG sprite needs it)
    if (absolute.view().find('"') != StringView::npos || absolute.view().find('\\') != StringView::npos) continue;
    if (!out->append(css.substr(copied, start - (quote != '\0') - copied)) || !out->push_back('"') || !out->append(absolute.view()) ||
        (hash != StringView::npos && !out->append(address.substr(hash))) || !out->push_back('"')) [[unlikely]] return false;
    copied = at + (quote != '\0');
  }
  return out->append(css.substr(copied));
}

}  // namespace browser
