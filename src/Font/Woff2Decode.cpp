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
#include "Font/WoffDecode.hpp"
#include "Media/Brotli.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ByteStream.hpp"

// WOFF File Format 2.0 (W3C): all tables in one Brotli stream, with glyf and loca (section 5.1 to 5.3) and hmtx (5.4) taken apart into streams that compress
// better. What comes out is a font with the same glyphs, not the same bytes: how glyf is written is the decoder's choice.
namespace font {

namespace {

constexpr uint32_t tag(const char (&t)[5]) {
  return (uint32_t{static_cast<uint8_t>(t[0])} << 24) | (uint32_t{static_cast<uint8_t>(t[1])} << 16) | (uint32_t{static_cast<uint8_t>(t[2])} << 8) | uint32_t{static_cast<uint8_t>(t[3])};
}
constexpr uint32_t kCollection = tag("ttcf"), kGlyf = tag("glyf"), kLoca = tag("loca"), kHmtx = tag("hmtx"), kHhea = tag("hhea"), kMaxp = tag("maxp"), kHead = tag("head");

// Section 4.1: the tables that have a number.
constexpr char kKnownTags[63][5] = {"cmap", "head", "hhea", "hmtx", "maxp", "name", "OS/2", "post", "cvt ", "fpgm", "glyf", "loca", "prep", "CFF ", "VORG", "EBDT",
                                    "EBLC", "gasp", "hdmx", "kern", "LTSH", "PCLT", "VDMX", "vhea", "vmtx", "BASE", "GDEF", "GPOS", "GSUB", "EBSC", "JSTF", "MATH",
                                    "CBDT", "CBLC", "COLR", "CPAL", "SVG ", "sbix", "acnt", "avar", "bdat", "bloc", "bsln", "cvar", "fdsc", "feat", "fmtx", "fvar",
                                    "gvar", "hsty", "just", "lcar", "mort", "morx", "opbd", "prop", "trak", "Zapf", "Silf", "Glat", "Gloc", "Feat", "Sill"};
constexpr uint32_t kMaxTables = 1024, kMaxFonts = 256, kMaxFontTables = 64;

struct Table {
  uint32_t tag = 0;
  uint32_t original = 0, stored = 0;        // sizes: in the font, in the Brotli stream
  uint32_t offset = 0;                      // in the Brotli stream's contents
  bool transformed = false;
  uint32_t out_offset = 0, out_size = 0;    // in the font that is made
  uint32_t checksum = 0;
};
struct Font {
  uint32_t flavor = 0;
  uint32_t first = 0, count = 0;            // in the list of table numbers
};

// Section 4.1 (UIntBase128): no more than five bytes, without zeros in front.
bool read_base128(ByteReader& r, uint32_t* out) {
  uint32_t value = 0;
  for (uint32_t i = 0; i < 5; ++i) {
    const uint8_t b = r.u8();
    if (!r.ok() || (i == 0 && b == 0x80) || (value & 0xFE000000u) != 0) [[unlikely]] return false;
    value = value << 7 | (b & 0x7F);
    if (!(b & 0x80)) {
      *out = value;
      return true;
    }
  }
  return false;
}
// Section 4.1 (255UInt16). A failure shows in the reader.
uint32_t read_short(ByteReader& r) {
  const uint8_t code = r.u8();
  if (code == 253) return r.be16();
  if (code == 254) return r.u8() + 506u;
  if (code == 255) return r.u8() + 253u;
  return code;
}

bool put_be16(ByteBuffer& out, uint32_t v) {
  const uint8_t bytes[2] = {static_cast<uint8_t>(v >> 8), static_cast<uint8_t>(v)};
  return out.append(ConstByteView(bytes, 2));
}
bool put_be32(ByteBuffer& out, uint32_t v) { return put_be16(out, v >> 16) && put_be16(out, v & 0xFFFF); }
bool pad4(ByteBuffer& out, uint64_t base) { return out.put_zeros((4 - ((out.size() - base) & 3)) & 3); }

struct Point {
  int32_t dx, dy;
  bool on_curve;
};

// Section 5.2: how far the next point is from the last one; the flag says how many bytes say it and what they mean.
Point read_point(uint8_t flag, ByteReader& r) {
  const auto sign = [](uint32_t bit, int32_t v) { return (bit & 1) ? v : -v; };
  Point p = {0, 0, (flag & 0x80) == 0};
  const uint32_t f = flag & 0x7F;
  const int32_t a = r.u8();
  if (f < 10) {
    p.dy = sign(f, static_cast<int32_t>((f & 14) << 7) + a);
  } else if (f < 20) {
    p.dx = sign(f, static_cast<int32_t>(((f - 10) & 14) << 7) + a);
  } else if (f < 84) {
    const int32_t b = static_cast<int32_t>(f) - 20;
    p.dx = sign(f, 1 + (b & 0x30) + (a >> 4));
    p.dy = sign(f >> 1, 1 + ((b & 0x0C) << 2) + (a & 0x0F));
  } else if (f < 120) {
    const int32_t b = static_cast<int32_t>(f) - 84;
    p.dx = sign(f, 1 + ((b / 12) << 8) + a);
    p.dy = sign(f >> 1, 1 + (((b % 12) >> 2) << 8) + r.u8());
  } else if (f < 124) {
    const int32_t b = r.u8();
    p.dx = sign(f, (a << 4) + (b >> 4));
    p.dy = sign(f >> 1, ((b & 0x0F) << 8) + r.u8());
  } else {
    p.dx = sign(f, (a << 8) + r.u8());
    const int32_t high = r.u8();
    p.dy = sign(f >> 1, (high << 8) + r.u8());
  }
  return p;
}

// Puts the glyf and loca tables together again (section 5.1), appended to `glyf` and `loca`.
class GlyphBuilder {
 public:
  GlyphBuilder(ByteBuffer& glyf, ByteBuffer& loca, uint64_t max_output) : glyf_(glyf), loca_(loca), base_(glyf.size()), max_output_(max_output), points_(glyf.allocator()), flags_(glyf.allocator()) {}

  [[nodiscard]] bool build(ConstByteView table, uint32_t loca_size) {
    ByteReader r(table);
    r.skip(2);
    const uint32_t options = r.be16(), glyphs = r.be16(), long_offsets = r.be16();
    uint32_t sizes[7];
    for (uint32_t& s : sizes) s = r.be32();
    if (!r.ok() || long_offsets > 1 || loca_size != (uint64_t{glyphs} + 1) * (long_offsets ? 4 : 2)) [[unlikely]] return false;
    contours_ = ByteReader(r.take(sizes[0]));
    counts_ = ByteReader(r.take(sizes[1]));
    point_flags_ = ByteReader(r.take(sizes[2]));
    glyph_ = ByteReader(r.take(sizes[3]));
    composites_ = ByteReader(r.take(sizes[4]));
    boxes_ = ByteReader(r.take(sizes[5]));
    instructions_ = ByteReader(r.take(sizes[6]));
    const ConstByteView overlaps = (options & 1) ? r.take((uint64_t{glyphs} + 7) / 8) : ConstByteView();
    const ConstByteView has_box = boxes_.take((uint64_t{glyphs} + 31) / 32 * 4);
    if (!r.ok() || !boxes_.ok()) [[unlikely]] return false;
    for (uint32_t g = 0; g <= glyphs; ++g) {
      const uint64_t at = glyf_.size() - base_;
      if (at > (long_offsets ? UINT32_MAX : 0x1FFFE) || at > max_output_) [[unlikely]] return false;
      if (!(long_offsets ? put_be32(loca_, static_cast<uint32_t>(at)) : put_be16(loca_, static_cast<uint32_t>(at / 2)))) [[unlikely]] return false;
      if (g == glyphs) break;
      const bool boxed = (has_box[g / 8] >> (7 - g % 8) & 1) != 0, overlapping = !overlaps.empty() && (overlaps[g / 8] >> (7 - g % 8) & 1) != 0;
      const int32_t contours = static_cast<int16_t>(contours_.be16());
      if (!contours_.ok() || contours < -1) [[unlikely]] return false;
      if (contours == 0) {
        if (boxed) [[unlikely]] return false;
        continue;
      }
      if (!(contours > 0 ? simple(static_cast<uint32_t>(contours), boxed, overlapping) : composite(boxed)) || !pad4(glyf_, base_)) [[unlikely]] return false;
    }
    return true;
  }

 private:
  [[nodiscard]] bool simple(uint32_t contours, bool boxed, bool overlapping) {
    uint8_t header[10];
    ByteWriter w{ByteView(header, sizeof header)};
    w.be16(static_cast<uint16_t>(contours));
    if (boxed && !boxes_.read_into(ByteView(header, sizeof header).dropped(2))) [[unlikely]] return false;
    const uint64_t start = glyf_.size();
    if (!glyf_.append(ConstByteView(header, sizeof header))) [[unlikely]] return false;
    uint32_t total = 0;
    for (uint32_t c = 0; c < contours; ++c) {
      total += read_short(counts_);
      if (!counts_.ok() || total == 0 || total > 0xFFFF || !put_be16(glyf_, total - 1)) [[unlikely]] return false;
    }
    if (total > point_flags_.remaining()) [[unlikely]] return false;
    points_.clear();
    int64_t x = 0, y = 0, left = INT32_MAX, right = INT32_MIN, bottom = INT32_MAX, top = INT32_MIN;
    for (uint32_t i = 0; i < total; ++i) {
      const Point p = read_point(point_flags_.u8(), glyph_);
      x += p.dx;
      y += p.dy;
      left = x < left ? x : left;
      right = x > right ? x : right;
      bottom = y < bottom ? y : bottom;
      top = y > top ? y : top;
      if (!points_.push_back(p)) [[unlikely]] return false;
    }
    const uint32_t code_size = read_short(glyph_);
    const ConstByteView code = instructions_.take(code_size);
    if (!glyph_.ok() || !instructions_.ok() || left < INT16_MIN || right > INT16_MAX || bottom < INT16_MIN || top > INT16_MAX) [[unlikely]] return false;
    if (!boxed) {
      ByteWriter box{glyf_.writable_view().subview(start + 2, 8)};
      box.be16(static_cast<uint16_t>(left));
      box.be16(static_cast<uint16_t>(bottom));
      box.be16(static_cast<uint16_t>(right));
      box.be16(static_cast<uint16_t>(top));
    }
    if (!put_be16(glyf_, code_size) || !glyf_.append(code)) [[unlikely]] return false;

    // The flags (a run of equal ones as one and a count), then all x, then all y.
    const auto flag_of = [&](uint32_t i) {
      const Point& p = points_[i];
      const bool small_x = p.dx != 0 && p.dx > -256 && p.dx < 256, small_y = p.dy != 0 && p.dy > -256 && p.dy < 256;
      return static_cast<uint8_t>(p.on_curve | (i == 0 && overlapping) << 6 | small_x << 1 | small_y << 2 | (p.dx == 0 || (small_x && p.dx > 0)) << 4 | (p.dy == 0 || (small_y && p.dy > 0)) << 5);
    };
    flags_.clear();
    for (uint32_t i = 0; i < total; ++i)
      if (!flags_.put8(flag_of(i))) [[unlikely]] return false;
    const ConstByteView flags = flags_.view();
    for (uint32_t i = 0; i < total;) {
      uint32_t run = 1;
      while (i + run < total && run < 256 && flags[i + run] == flags[i]) ++run;
      const uint8_t pair[2] = {static_cast<uint8_t>(flags[i] | (run > 1 ? 8 : 0)), static_cast<uint8_t>(run - 1)};
      if (!glyf_.append(ConstByteView(pair, run > 1 ? 2 : 1))) [[unlikely]] return false;
      i += run;
    }
    const auto put = [&](int32_t d, bool small, bool same) {   // (nothing for a zero)
      if (small) return glyf_.put8(static_cast<uint8_t>(d < 0 ? -d : d));
      return same || put_be16(glyf_, static_cast<uint32_t>(d) & 0xFFFF);
    };
    for (uint32_t i = 0; i < total; ++i)
      if (!put(points_[i].dx, (flags[i] & 2) != 0, (flags[i] & 16) != 0)) [[unlikely]] return false;
    for (uint32_t i = 0; i < total; ++i)
      if (!put(points_[i].dy, (flags[i] & 4) != 0, (flags[i] & 32) != 0)) [[unlikely]] return false;
    return true;
  }

  [[nodiscard]] bool composite(bool boxed) {
    if (!boxed) [[unlikely]] return false;   // (its box cannot be worked out here: the file must say it)
    const ConstByteView box = boxes_.take(8);
    if (!boxes_.ok() || !put_be16(glyf_, 0xFFFF) || !glyf_.append(box)) [[unlikely]] return false;
    bool instructed = false;
    for (bool more = true; more;) {
      ByteReader ahead = composites_;
      const uint32_t flags = ahead.be16();
      const uint64_t size = 4 + ((flags & 1) ? 4 : 2) + ((flags & 8) ? 2 : (flags & 0x40) ? 4 : (flags & 0x80) ? 8 : 0);
      const ConstByteView record = composites_.take(size);
      if (!composites_.ok() || !glyf_.append(record)) [[unlikely]] return false;
      instructed = instructed || (flags & 0x100) != 0;
      more = (flags & 0x20) != 0;
    }
    if (!instructed) return true;
    const uint32_t code_size = read_short(glyph_);
    const ConstByteView code = instructions_.take(code_size);
    return glyph_.ok() && instructions_.ok() && put_be16(glyf_, code_size) && glyf_.append(code);
  }

  ByteBuffer& glyf_;
  ByteBuffer& loca_;
  uint64_t base_, max_output_;
  ByteReader contours_, counts_, point_flags_, glyph_, composites_, boxes_, instructions_;
  List<Point> points_;
  ByteBuffer flags_;
};

// Section 5.4: hmtx without the side bearings that are the left edges of the glyphs. `glyf` and `loca` as they came out.
bool build_hmtx(ConstByteView table, uint32_t metrics, uint32_t glyphs, ConstByteView glyf, ConstByteView loca, ByteBuffer* out) {
  ByteReader r(table);
  const uint32_t flags = r.u8();
  if (!r.ok() || (flags & 0xFC) != 0 || (flags & 3) == 0 || metrics == 0 || metrics > glyphs) [[unlikely]] return false;
  const uint32_t width = loca.size() == (uint64_t{glyphs} + 1) * 4 ? 4 : 2;
  if (loca.size() < (uint64_t{glyphs} + 1) * width) [[unlikely]] return false;
  ByteReader advances(r.take(uint64_t{metrics} * 2));
  ByteReader bearings((flags & 1) ? ConstByteView() : r.take(uint64_t{metrics} * 2));
  ByteReader others((flags & 2) ? ConstByteView() : r.take(uint64_t{glyphs - metrics} * 2));
  if (!r.ok()) [[unlikely]] return false;
  const auto left_of = [&](uint32_t g) -> uint32_t {
    ByteReader at(loca.dropped(uint64_t{g} * width));
    const uint64_t from = width == 4 ? at.be32() : at.be16() * 2u, to = width == 4 ? at.be32() : at.be16() * 2u;
    ConstByteView data;
    if (to <= from || !glyf.try_subview(from, to - from, &data)) return 0;   // (no outline)
    ByteReader glyph(data);
    glyph.skip(2);
    return glyph.be16();
  };
  for (uint32_t g = 0; g < glyphs; ++g) {
    if (g < metrics && !put_be16(*out, advances.be16())) [[unlikely]] return false;
    const bool omitted = (flags & (g < metrics ? 1 : 2)) != 0;
    if (!put_be16(*out, omitted ? left_of(g) : g < metrics ? bearings.be16() : others.be16())) [[unlikely]] return false;
  }
  return true;
}

uint32_t checksum_of(ConstByteView data) {
  ByteReader r(data);
  uint32_t sum = 0;
  while (r.remaining() >= 4) sum += r.be32();
  for (uint32_t shift = 24; r.remaining() != 0; shift -= 8) sum += uint32_t{r.u8()} << shift;
  return sum;
}

}  // namespace

bool decode_woff2(ConstByteView woff, ByteBuffer* sfnt, uint64_t max_output) {
  allocators::IAllocator& allocator = sfnt->allocator();
  ByteReader r(woff);
  if (r.be32() != tag("wOF2")) return false;
  const uint32_t flavor = r.be32(), length = r.be32(), table_count = r.be16();
  r.skip(2);   // reserved
  r.skip(4);   // totalSfntSize: what the font had before, which need not be what comes out
  const uint32_t compressed = r.be32();
  r.skip(24);  // version, metadata and private data
  if (!r.ok() || length > woff.size() || table_count == 0 || table_count > kMaxTables) return false;
  const bool collection = flavor == kCollection;
  if (!collection && flavor != 0x00010000 && flavor != tag("true") && flavor != tag("OTTO")) return false;

  List<Table> tables(allocator);
  uint64_t stored = 0;
  for (uint32_t i = 0; i < table_count; ++i) {
    Table t;
    const uint8_t flags = r.u8();
    const uint32_t known = flags & 0x3F, version = flags >> 6;
    t.tag = known == 63 ? r.be32() : tag(kKnownTags[known]);
    if (!r.ok() || !read_base128(r, &t.original)) [[unlikely]] return false;
    const bool outlines = t.tag == kGlyf || t.tag == kLoca;
    t.transformed = outlines ? version == 0 : version != 0;
    t.stored = t.original;
    if (t.transformed) {
      // (version 0 is the one there is for glyf and loca, 1 the one for hmtx; nothing else has any)
      if ((!outlines && (t.tag != kHmtx || version != 1)) || !read_base128(r, &t.stored) || (t.tag == kLoca && t.stored != 0)) [[unlikely]] return false;
    } else if (version != 0 && !(outlines && version == 3)) [[unlikely]] {
      return false;
    }
    t.offset = static_cast<uint32_t>(stored);
    stored += t.stored;
    if (stored > max_output || !tables.push_back(t)) [[unlikely]] return false;
  }

  List<Font> fonts(allocator);
  List<uint16_t> members(allocator);   // numbers of tables
  uint32_t collection_version = 0;
  if (collection) {
    collection_version = r.be32();
    const uint32_t count = read_short(r);
    if (!r.ok() || (collection_version != 0x00010000 && collection_version != 0x00020000) || count == 0 || count > kMaxFonts) [[unlikely]] return false;
    for (uint32_t f = 0; f < count; ++f) {
      Font font;
      font.count = read_short(r);
      font.flavor = r.be32();
      font.first = static_cast<uint32_t>(members.count());
      if (!r.ok() || font.count == 0 || font.count > kMaxFontTables) [[unlikely]] return false;
      for (uint32_t i = 0; i < font.count; ++i) {
        const uint32_t index = read_short(r);
        if (!r.ok() || index >= table_count || !members.push_back(static_cast<uint16_t>(index))) [[unlikely]] return false;
      }
      if (!fonts.push_back(font)) [[unlikely]] return false;
    }
  } else {
    if (table_count > kMaxFontTables) [[unlikely]] return false;
    Font font;
    font.flavor = flavor;
    font.count = table_count;
    for (uint32_t i = 0; i < table_count; ++i)
      if (!members.push_back(static_cast<uint16_t>(i))) [[unlikely]] return false;
    if (!fonts.push_back(font)) [[unlikely]] return false;
  }
  for (const Font& f : fonts.view()) {   // in the order of their tags, as a font has them
    const ArrayView<uint16_t> own = members.view().subview(f.first, f.count);
    for (uint64_t i = 1; i < own.size(); ++i)
      for (uint64_t k = i; k > 0 && tables[own[k]].tag < tables[own[k - 1]].tag; --k) {
        const uint16_t swapped = own[k];
        own[k] = own[k - 1];
        own[k - 1] = swapped;
      }
    for (uint64_t i = 1; i < own.size(); ++i)
      if (tables[own[i]].tag == tables[own[i - 1]].tag) [[unlikely]] return false;
  }

  const ConstByteView stream = r.take(compressed);
  ByteBuffer contents(allocator);
  if (!r.ok() || !media::brotli_decompress(stream, &contents, stored) || contents.size() != stored) [[unlikely]] return false;

  // Room for the directories, then the tables, each once even if several fonts of a collection share it.
  const uint64_t base = sfnt->size();
  uint64_t directories = collection ? 12 + uint64_t{fonts.count()} * 4 + (collection_version == 0x00020000 ? 12 : 0) : 0;
  for (const Font& f : fonts.view()) directories += 12 + uint64_t{f.count} * 16;
  if (directories > max_output || !sfnt->put_zeros(directories)) [[unlikely]] return false;
  const auto begin_table = [&](Table& t) { t.out_offset = static_cast<uint32_t>(sfnt->size() - base); };
  const auto end_table = [&](Table& t) {
    const uint64_t end = sfnt->size() - base;
    if (end > max_output || end > UINT32_MAX - 3) [[unlikely]] return false;
    t.out_size = static_cast<uint32_t>(end - t.out_offset);
    t.checksum = checksum_of(sfnt->view().subview(base + t.out_offset, t.out_size));
    return pad4(*sfnt, base);
  };
  for (uint32_t i = 0; i < table_count; ++i) {
    Table& t = tables[i];
    if (t.transformed && t.tag != kGlyf) continue;   // (loca comes with its glyf, hmtx after all others)
    begin_table(t);
    if (!t.transformed) {
      if (!sfnt->append(contents.view().subview(t.offset, t.stored)) || !end_table(t)) [[unlikely]] return false;
      continue;
    }
    uint32_t l = i + 1;   // the loca table that belongs to it comes after it
    while (l < table_count && tables[l].tag != kLoca) ++l;
    if (l == table_count || !tables[l].transformed || tables[l].out_offset != 0) [[unlikely]] return false;
    ByteBuffer loca(allocator);
    if (!GlyphBuilder(*sfnt, loca, max_output).build(contents.view().subview(t.offset, t.stored), tables[l].original) || !end_table(t)) [[unlikely]] return false;
    begin_table(tables[l]);
    if (!sfnt->append(loca.view()) || !end_table(tables[l])) [[unlikely]] return false;
  }
  for (const Font& f : fonts.view()) {
    const ArrayView<const uint16_t> own = members.view().subview(f.first, f.count);
    const auto find = [&](uint32_t wanted) -> Table* {
      for (const uint16_t m : own)
        if (tables[m].tag == wanted) return &tables[m];
      return nullptr;
    };
    if (const Table* loca = find(kLoca); loca && loca->out_offset == 0) [[unlikely]] return false;   // (a transformed one without its glyf)
    Table* hmtx = find(kHmtx);
    if (!hmtx || !hmtx->transformed || hmtx->out_offset != 0) continue;
    const Table *hhea = find(kHhea), *maxp = find(kMaxp), *glyf = find(kGlyf), *loca = find(kLoca);
    if (!hhea || !maxp || !glyf || !loca) [[unlikely]] return false;
    ByteReader metrics(contents.view().subview(hhea->offset, hhea->stored)), glyphs(contents.view().subview(maxp->offset, maxp->stored));
    metrics.skip(34);
    glyphs.skip(4);
    const uint32_t metric_count = metrics.be16(), glyph_count = glyphs.be16();
    ByteBuffer built(allocator);
    const ConstByteView made = sfnt->view().dropped(base);
    if (!metrics.ok() || !glyphs.ok() || !build_hmtx(contents.view().subview(hmtx->offset, hmtx->stored), metric_count, glyph_count, made.subview(glyf->out_offset, glyf->out_size),
                                                     made.subview(loca->out_offset, loca->out_size), &built)) [[unlikely]] return false;
    begin_table(*hmtx);
    if (!sfnt->append(built.view()) || !end_table(*hmtx)) [[unlikely]] return false;
  }
  for (const Table& t : tables.view())
    if (t.out_offset == 0) [[unlikely]] return false;   // (one that no font of the collection has, and that could not be put together)

  ByteWriter w(sfnt->writable_view().subview(base, directories));
  uint64_t at = collection ? 12 + uint64_t{fonts.count()} * 4 + (collection_version == 0x00020000 ? 12 : 0) : 0;
  if (collection) {
    w.be32(kCollection);
    w.be32(collection_version);
    w.be32(static_cast<uint32_t>(fonts.count()));
    for (const Font& f : fonts.view()) {
      w.be32(static_cast<uint32_t>(at));
      at += 12 + uint64_t{f.count} * 16;
    }
    if (collection_version == 0x00020000)   // (no signature)
      for (uint32_t i = 0; i < 3; ++i) w.be32(0);
  }
  for (const Font& f : fonts.view()) {
    const uint32_t entry_selector = 31 - static_cast<uint32_t>(__builtin_clz(f.count)), search_range = 16u << entry_selector;
    w.be32(f.flavor);
    w.be16(static_cast<uint16_t>(f.count));
    w.be16(static_cast<uint16_t>(search_range));
    w.be16(static_cast<uint16_t>(entry_selector));
    w.be16(static_cast<uint16_t>(f.count * 16 - search_range));
    for (const uint16_t m : members.view().subview(f.first, f.count)) {
      const Table& t = tables[m];
      w.be32(t.tag);
      w.be32(t.checksum);
      w.be32(t.out_offset);
      w.be32(t.out_size);
    }
  }
  return w.ok();
}

}  // namespace font
