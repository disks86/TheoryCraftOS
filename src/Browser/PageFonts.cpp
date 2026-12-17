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

// Formats the font system reads. (WOFF 2 needs Brotli, which it does not have.) No format given: it is tried.
constexpr bool readable(FontFormat format) {
  return format == FontFormat::None || format == FontFormat::Woff || format == FontFormat::TrueType || format == FontFormat::OpenType || format == FontFormat::Collection;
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

bool PageFonts::declare(const StyleSheet& sheet, StringView base) {
  sources_.clear();
  faces_.clear();
  list_ = SharedPointer<const font::WebFontList>();
  const uint32_t count = sheet.font_face_count();
  if (count == 0) return true;
  SharedPointer<font::WebFontList> list = SharedPointer<font::WebFontList>::make(allocator_, allocator_);
  if (!list) [[unlikely]] return false;
  for (uint32_t i = 0; i < count; ++i) {
    FontFace css;
    if (!sheet.font_face(i, &css)) break;
    Face entry;
    entry.first_source = static_cast<uint32_t>(sources_.count());
    const File* loaded = nullptr;
    for (uint32_t k = 0; k < css.source_count; ++k) {
      const FontFaceSource& s = css.sources[k];
      // (local() names a font of the machine by its full name: this system has only its own families, which the family list finds without a rule)
      if (s.local || !s.supported_tech || !readable(s.format)) continue;
      String address(allocator_);
      if (s.value.starts_with("data:") ? !address.assign(s.value) : !resolve_reference(allocator_, base, s.value, &address)) continue;
      const File* known = find(address.view());
      if (known && known->data && !loaded && entry.source_count == 0) loaded = known;
      if (known && !known->data) continue;   // (tried before, without luck)
      if (!sources_.push_back(util::move(address))) [[unlikely]] return false;
      ++entry.source_count;
    }
    SharedPointer<font::WebFontFace> face = SharedPointer<font::WebFontFace>::make(allocator_, allocator_);
    if (!face || !face->family.assign(css.family)) [[unlikely]] return false;
    face->weight_min = css.weight_min;
    face->weight_max = css.weight_max;
    face->stretch_min = static_cast<uint16_t>(css.stretch_min_x10 / 10);
    face->stretch_max = static_cast<uint16_t>(css.stretch_max_x10 / 10);
    face->style = style_of(css.style);
    for (const UnicodeRange& r : css.unicode_ranges)
      if (!face->ranges.push_back({r.first, r.last})) [[unlikely]] return false;
    face->failed = entry.source_count == 0;
    if (loaded) face->file = loaded->data;
    if (!faces_.push_back(entry) || !list->faces.push_back(SharedPointer<const font::WebFontFace>(face))) [[unlikely]] return false;
  }
  list_ = list;
  return true;
}

const PageFonts::File* PageFonts::find(StringView address) const {
  for (const File& f : files_.view())
    if (f.address.view().equals(address)) return &f;
  return nullptr;
}

const PageFonts::File* PageFonts::fetch(StringView address, IFontSource& source) {
  if (const File* known = find(address)) return known;
  File file(allocator_);
  if (!file.address.assign(address)) [[unlikely]] return nullptr;
  ByteBuffer bytes(allocator_);
  bool got;
  if (address.starts_with("data:")) {
    String type(allocator_);
    got = decode_data_url(allocator_, address, &bytes, &type);
  } else {
    got = source.fetch_font(address, kMaxFileBytes, &bytes);
  }
  const uint64_t room = kMaxTotalBytes - loaded_bytes_;
  if (got) file.data = font::load_web_font(allocator_, bytes.view(), room < kMaxFileBytes ? room : kMaxFileBytes);
  if (file.data) loaded_bytes_ += file.data->sfnt.size();
  if (!files_.push_back(util::move(file))) [[unlikely]] return nullptr;
  return &files_[files_.count() - 1];
}

bool PageFonts::load(ArrayView<const uint32_t> wanted, IFontSource& source) {
  if (!list_ || wanted.size() == 0) return true;
  for (const uint32_t w : wanted)   // (they download side by side)
    if (w < faces_.count() && faces_[w].source_count != 0) {
      const StringView address = sources_[faces_[w].first_source].view();
      if (!address.starts_with("data:") && !find(address)) source.prefetch_font(address);
    }
  SharedPointer<font::WebFontList> list = SharedPointer<font::WebFontList>::make(allocator_, allocator_);
  if (!list) [[unlikely]] return false;
  for (const auto& face : list_->faces.view())
    if (!list->faces.push_back(face)) [[unlikely]] return false;
  for (const uint32_t w : wanted) {
    if (w >= faces_.count()) continue;
    SharedPointer<font::WebFontFace> face = copy_of(allocator_, *list_->faces[w]);
    if (!face) [[unlikely]] return false;
    for (uint32_t k = 0; k < faces_[w].source_count && !face->file; ++k) {
      const File* file = fetch(sources_[faces_[w].first_source + k].view(), source);
      if (!file) [[unlikely]] return false;
      face->file = file->data;
    }
    face->failed = !face->file;
    list->faces[w] = face;
  }
  list_ = list;
  return true;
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
