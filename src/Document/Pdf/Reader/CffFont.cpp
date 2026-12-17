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

#include "Document/Pdf/Reader/CharstringFont.hpp"
#include "Document/Pdf/Reader/FontNames.hpp"

namespace document::pdf {

namespace {

uint32_t be(ConstByteView v, uint64_t at, uint32_t bytes) {
  uint32_t r = 0;
  for (uint32_t i = 0; i < bytes; ++i) r = r << 8 | (at + i < v.size() ? v[at + i] : 0);
  return r;
}

// An outline into a path.
class PathSink final : public font::ICurveSink {
 public:
  explicit PathSink(xps::PathData& path) : path_(path) {}
  bool move_to(double x, double y) override { return path_.move_to({x, y}); }
  bool line_to(double x, double y) override { return path_.line_to({x, y}); }
  bool cubic_to(double x1, double y1, double x2, double y2, double x, double y) override { return path_.cubic_to({x1, y1}, {x2, y2}, {x, y}); }
  bool close() override { return path_.close(); }

 private:
  xps::PathData& path_;
};

}  // namespace

bool CffFont::parse(ConstByteView data) {
  data_ = data;
  if (data.size() < 4 || data[0] != 1 || !cff_.parse(data)) return false;   // (a PDF file has no CFF2)
  if (cff_.is_cid()) return true;
  if (const uint32_t which = cff_.charset_offset(); which == 1 || which == 2) {
    const ArrayView<const uint16_t> expert(font_names::kCffExpertCharset), subset(font_names::kCffExpertSubsetCharset);
    const ArrayView<const uint16_t>& names = which == 1 ? expert : subset;
    for (uint32_t g = 1; g < glyph_count(); ++g) cff_.set_charset(g, g < names.size() ? names[g] : 0);
  }
  return read_encoding(cff_.encoding_offset());
}

bool CffFont::read_encoding(uint32_t offset) {
  const ArrayView<const uint16_t> charset = cff_.charset();
  if (offset <= 1) {
    for (uint32_t code = 0; code < 256; ++code) {
      if (offset == 1) {
        const uint16_t sid = font_names::kCffExpertEncoding[code];
        for (uint32_t g = 1; sid && g < charset.size(); ++g)
          if (charset[g] == sid) encoding_[code] = static_cast<uint16_t>(g);
      } else if (const char* name = font_names::kStandard[code]) {
        const uint32_t g = glyph_named(name);
        encoding_[code] = g == kNoGlyph ? 0 : static_cast<uint16_t>(g);
      }
    }
    return true;
  }
  uint64_t at = offset;
  const uint32_t format = be(data_, at++, 1), count = be(data_, at++, 1);
  uint32_t glyph = 1;
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t first = be(data_, at++, 1), left = (format & 0x7F) == 1 ? be(data_, at++, 1) : 0;
    for (uint32_t k = 0; k <= left && first + k < 256; ++k, ++glyph)
      if (glyph < glyph_count()) encoding_[first + k] = static_cast<uint16_t>(glyph);
  }
  if (format & 0x80) {
    const uint32_t extra = be(data_, at++, 1);
    for (uint32_t i = 0; i < extra; ++i, at += 3) {
      const uint32_t code = be(data_, at, 1), sid = be(data_, at + 1, 2);
      for (uint32_t g = 1; g < charset.size(); ++g)
        if (charset[g] == sid) encoding_[code] = static_cast<uint16_t>(g);
    }
  }
  return true;
}

StringView CffFont::string(uint32_t sid) const {
  return sid < font::CffOutlines::kStandardStrings ? StringView(font_names::kCffStrings[sid]) : StringView(cff_.string(sid));
}

uint32_t CffFont::glyph_named(StringView name) const {
  const ArrayView<const uint16_t> charset = cff_.charset();
  if (cff_.is_cid()) return kNoGlyph;
  for (uint32_t g = 0; g < charset.size(); ++g)
    if (string(charset[g]).equals(name)) return g;
  return kNoGlyph;
}
uint32_t CffFont::glyph_for_cid(uint32_t cid) const {
  const ArrayView<const uint16_t> charset = cff_.charset();
  if (!cff_.is_cid()) return cid < glyph_count() ? cid : kNoGlyph;
  if (cid < charset.size() && charset[cid] == cid) return cid;
  for (uint32_t g = 0; g < charset.size(); ++g)
    if (charset[g] == cid) return g;
  return kNoGlyph;
}
uint32_t CffFont::glyph_encoded(uint8_t code) const { return encoding_[code] ? encoding_[code] : kNoGlyph; }
StringView CffFont::name_encoded(uint8_t code) const {
  const ArrayView<const uint16_t> charset = cff_.charset();
  return encoding_[code] && encoding_[code] < charset.size() && !cff_.is_cid() ? string(charset[encoding_[code]]) : StringView();
}

bool CffFont::outline(uint32_t glyph, xps::PathData* out) const {
  out->clear();
  out->nonzero = true;
  PathSink sink(*out);
  return cff_.outline(glyph, sink);
}
double CffFont::advance(uint32_t glyph) const { return cff_.advance(glyph); }

}  // namespace document::pdf
