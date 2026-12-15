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

#include "Document/Pdf/TrueTypeSubset.hpp"

#include "ObjectContainer/List.hpp"

namespace document::pdf {

namespace {

constexpr uint32_t tag_of(const char (&name)[5]) {
  return (uint32_t{static_cast<uint8_t>(name[0])} << 24) | (uint32_t{static_cast<uint8_t>(name[1])} << 16) | (uint32_t{static_cast<uint8_t>(name[2])} << 8) |
         uint32_t{static_cast<uint8_t>(name[3])};
}

constexpr uint32_t kMaxTables = 64;
constexpr uint32_t kMaxGlyphs = 65535;
constexpr uint32_t kMaxComponents = 1024;   // of one composite glyph

// Big-endian numbers at offsets of a table; a read outside it sets `failed` and gives 0.
class TableReader {
 public:
  explicit TableReader(ConstByteView data) : data_(data) {}
  bool failed() const { return failed_; }
  uint32_t size() const { return static_cast<uint32_t>(data_.size()); }
  uint32_t u8(uint64_t at) { return read(at, 1); }
  uint32_t u16(uint64_t at) { return read(at, 2); }
  int32_t s16(uint64_t at) { return static_cast<int16_t>(static_cast<uint16_t>(read(at, 2))); }
  uint32_t u32(uint64_t at) { return read(at, 4); }

 private:
  uint32_t read(uint64_t at, uint32_t bytes) {
    ConstByteView part;
    if (!data_.try_subview(at, bytes, &part)) [[unlikely]] {
      failed_ = true;
      return 0;
    }
    uint32_t value = 0;
    for (const uint8_t byte : part) value = (value << 8) | byte;
    return value;
  }
  ConstByteView data_;
  bool failed_ = false;
};

struct Table {
  uint32_t tag = 0;
  ConstByteView data;
};

// The table directory of a TrueType font (not a collection, not CFF outlines).
class Directory {
 public:
  [[nodiscard]] bool read(ConstByteView sfnt) {
    TableReader header(sfnt);
    const uint32_t version = header.u32(0);
    const uint32_t count = header.u16(4);
    if (header.failed() || (version != 0x00010000 && version != tag_of("true")) || count > kMaxTables) [[unlikely]] return false;
    for (uint32_t i = 0; i < count; ++i) {
      const uint64_t record = 12 + uint64_t{i} * 16;
      Table table;
      table.tag = header.u32(record);
      const uint32_t offset = header.u32(record + 8), length = header.u32(record + 12);
      if (header.failed() || !sfnt.try_subview(offset, length, &table.data)) [[unlikely]] return false;
      tables_[count_++] = table;
    }
    return true;
  }
  // The table, or an empty view when the font has none.
  ConstByteView find(uint32_t tag) const {
    for (uint32_t i = 0; i < count_; ++i)
      if (tables_[i].tag == tag) return tables_[i].data;
    return ConstByteView();
  }

 private:
  Table tables_[kMaxTables];
  uint32_t count_ = 0;
};

// Appends big-endian numbers to a buffer; a failed append sticks.
class TableWriter {
 public:
  explicit TableWriter(ByteBuffer& out) : out_(out) {}
  bool ok() const { return ok_; }
  void u16(uint32_t value) {
    const uint8_t bytes[2] = {static_cast<uint8_t>(value >> 8), static_cast<uint8_t>(value)};
    put(ConstByteView(bytes, 2));
  }
  void u32(uint32_t value) {
    const uint8_t bytes[4] = {static_cast<uint8_t>(value >> 24), static_cast<uint8_t>(value >> 16), static_cast<uint8_t>(value >> 8), static_cast<uint8_t>(value)};
    put(ConstByteView(bytes, 4));
  }
  void put(ConstByteView bytes) { ok_ = ok_ && out_.append(bytes); }
  void zeros(uint64_t count) { ok_ = ok_ && out_.put_zeros(count); }
  // Overwrites a big-endian number written before.
  void patch16(uint64_t at, uint32_t value) {
    ByteView whole = out_.writable_view();
    ByteView part;
    if (!ok_ || !whole.try_subview(at, 2, &part)) [[unlikely]] {
      ok_ = false;
      return;
    }
    part[0] = static_cast<uint8_t>(value >> 8);
    part[1] = static_cast<uint8_t>(value);
  }
  void patch32(uint64_t at, uint32_t value) {
    patch16(at, value >> 16);
    patch16(at + 2, value & 0xFFFF);
  }

 private:
  ByteBuffer& out_;
  bool ok_ = true;
};

// The checksum of a table (OpenType: the sum of its big-endian 32-bit words, the last one padded with zeros).
uint32_t checksum(ConstByteView data) {
  uint32_t sum = 0;
  const uint64_t whole = data.size() & ~uint64_t{3};
  for (uint64_t at = 0; at < whole; at += 4)
    sum += (uint32_t{data[at]} << 24) | (uint32_t{data[at + 1]} << 16) | (uint32_t{data[at + 2]} << 8) | data[at + 3];
  uint32_t last = 0;
  for (uint64_t at = whole; at < data.size(); ++at) last |= uint32_t{data[at]} << (24 - 8 * (at - whole));
  return sum + last;
}

// What subsetting needs of the font's own tables.
struct Font {
  ConstByteView head, hhea, maxp, hmtx, loca, glyf;
  uint32_t glyph_count = 0, metric_count = 0;
  bool long_loca = false;

  [[nodiscard]] bool read(const Directory& directory) {
    head = directory.find(tag_of("head"));
    hhea = directory.find(tag_of("hhea"));
    maxp = directory.find(tag_of("maxp"));
    hmtx = directory.find(tag_of("hmtx"));
    loca = directory.find(tag_of("loca"));
    glyf = directory.find(tag_of("glyf"));
    if (head.size() < 54 || hhea.size() < 36 || maxp.size() < 6 || loca.empty()) [[unlikely]] return false;
    TableReader h(head), hh(hhea), m(maxp);
    const uint32_t loca_format = h.u16(50);
    glyph_count = m.u16(4);
    metric_count = hh.u16(34);
    if (loca_format > 1 || glyph_count == 0 || metric_count == 0 || metric_count > glyph_count) [[unlikely]] return false;
    long_loca = loca_format == 1;
    // (loca has an offset for every glyph and one past the last; hmtx a long metric for the first metric_count, then a side bearing each)
    const uint64_t loca_needed = (uint64_t{glyph_count} + 1) * (long_loca ? 4 : 2);
    const uint64_t hmtx_needed = uint64_t{metric_count} * 4 + uint64_t{glyph_count - metric_count} * 2;
    return loca.size() >= loca_needed && hmtx.size() >= hmtx_needed;
  }

  // The bytes of a glyph's outline in glyf (empty for a glyph without one).
  [[nodiscard]] bool glyph(uint32_t index, ConstByteView* out) const {
    TableReader r(loca);
    const uint64_t start = long_loca ? r.u32(uint64_t{index} * 4) : uint64_t{r.u16(uint64_t{index} * 2)} * 2;
    const uint64_t end = long_loca ? r.u32(uint64_t{index + 1} * 4) : uint64_t{r.u16(uint64_t{index + 1} * 2)} * 2;
    if (r.failed() || end < start) [[unlikely]] return false;
    return glyf.try_subview(start, end - start, out);
  }

  // The advance and left side bearing of a glyph.
  void metrics(uint32_t index, uint32_t* advance, uint32_t* bearing) const {
    TableReader r(hmtx);
    const uint32_t last = metric_count - 1;
    *advance = r.u16(uint64_t{index < last ? index : last} * 4);
    *bearing = index < metric_count ? r.u16(uint64_t{index} * 4 + 2) : r.u16(uint64_t{metric_count} * 4 + uint64_t{index - metric_count} * 2);
  }
};

// The glyphs a composite glyph is made of (OpenType glyf: component flags), added to `wanted` and `pending` when they are new.
[[nodiscard]] Status add_components(ConstByteView data, uint32_t glyph_count, List<uint8_t>& wanted, List<uint32_t>& pending) {
  TableReader r(data);
  if (data.size() < 10 || r.s16(0) >= 0) return Status::Ok;   // empty or a simple glyph: nothing more
  uint64_t at = 10;
  for (uint32_t component = 0;; ++component) {
    const uint32_t flags = r.u16(at), index = r.u16(at + 2);
    if (r.failed() || component >= kMaxComponents || index >= glyph_count) [[unlikely]] return Status::InvalidData;
    at += 4 + ((flags & 0x0001) ? 4 : 2) + ((flags & 0x0008) ? 2 : (flags & 0x0040) ? 4 : (flags & 0x0080) ? 8 : 0);
    if (!wanted[index]) {
      wanted[index] = 1;
      if (!pending.push_back(index)) [[unlikely]] return Status::OutOfMemory;
    }
    if (!(flags & 0x0020)) return Status::Ok;   // MORE_COMPONENTS
  }
}

// tan(k degrees) for k = 0..89, 16.16 fixed point.
constexpr int64_t kTangent[90] = {
    0, 1144, 2289, 3435, 4583, 5734, 6888, 8047, 9210, 10380, 11556, 12739, 13930, 15130, 16340, 17560, 18792, 20036, 21294, 22566, 23853, 25157, 26478, 27818,
    29179, 30560, 31964, 33392, 34846, 36327, 37837, 39378, 40951, 42560, 44205, 45889, 47615, 49385, 51202, 53070, 54991, 56970, 59009, 61113, 63287, 65536,
    67865, 70279, 72785, 75391, 78103, 80930, 83882, 86969, 90203, 93595, 97161, 100917, 104880, 109070, 113512, 118230, 123255, 128622, 134369, 140542, 147196,
    154393, 162207, 170727, 180059, 190330, 201699, 214359, 228551, 244584, 262851, 283868, 308323, 337153, 371673, 413778, 466313, 533748, 623533, 749080,
    937208, 1250501, 1876705, 3754555};

// The angle of the caret's slope (hhea: rise over run) from the vertical, in degrees as 16.16 fixed point, negative when the text leans
// to the right as a post table's italicAngle is: the arctangent of run / rise from the table above, linear between whole degrees.
int32_t caret_angle(int32_t rise, int32_t run) {
  if (rise == 0 || run == 0) return 0;
  const int64_t ratio = (int64_t{run < 0 ? -run : run} << 16) / (rise < 0 ? -rise : rise);
  int64_t angle = int64_t{89} << 16;
  for (uint32_t k = 0; k + 1 < 90; ++k) {
    if (ratio < kTangent[k + 1]) {
      angle = (int64_t{k} << 16) + ((ratio - kTangent[k]) << 16) / (kTangent[k + 1] - kTangent[k]);
      break;
    }
  }
  return static_cast<int32_t>((rise > 0) == (run > 0) ? -angle : angle);
}

}  // namespace

Status read_truetype_facts(ConstByteView sfnt, TrueTypeFacts* out) {
  *out = TrueTypeFacts();
  Directory directory;
  if (!directory.read(sfnt)) [[unlikely]] return Status::InvalidData;
  Font font;
  if (!font.read(directory)) [[unlikely]] return Status::InvalidData;
  TableReader head(font.head), hhea(font.hhea);
  TrueTypeFacts facts;
  facts.units_per_em = head.u16(18);
  if (facts.units_per_em < 16 || facts.units_per_em > 16384) [[unlikely]] return Status::InvalidData;
  facts.glyph_count = font.glyph_count;
  facts.x_min = head.s16(36);
  facts.y_min = head.s16(38);
  facts.x_max = head.s16(40);
  facts.y_max = head.s16(42);
  const uint32_t mac_style = head.u16(44);
  facts.bold = mac_style & 1;
  facts.italic = (mac_style & 2) != 0;
  facts.ascent = hhea.s16(4);
  facts.descent = hhea.s16(6);
  if (const ConstByteView os2_data = directory.find(tag_of("OS/2")); !os2_data.empty()) {
    TableReader os2(os2_data);
    const uint32_t version = os2.u16(0);
    const uint32_t weight = os2.u16(4);
    const uint32_t fs_type = os2.u16(8);
    const uint32_t family_class = os2.u16(30) >> 8;
    const uint32_t panose_family = os2.u8(32), panose_serif = os2.u8(33), panose_proportion = os2.u8(35);
    if (!os2.failed()) {
      facts.weight = static_cast<uint16_t>(weight >= 1 && weight <= 1000 ? weight : 400);
      facts.fs_type = static_cast<uint16_t>(fs_type);
      // (IBM font classes 1 to 5 and 7 are the serif ones; PANOSE Latin Text with a serif style below 11, which are the sans ones)
      facts.serif = (family_class >= 1 && family_class <= 5) || family_class == 7 || (panose_family == 2 && panose_serif >= 2 && panose_serif <= 10);
      facts.fixed_pitch = panose_family == 2 && panose_proportion == 9;   // (PANOSE Latin Text, Monospaced)
    }
    if (version >= 2 && os2.size() >= 90) facts.cap_height = os2.s16(88);
  }
  if (const ConstByteView post_data = directory.find(tag_of("post")); post_data.size() >= 32) {
    TableReader post(post_data);
    facts.italic_angle = static_cast<int32_t>(post.u32(4));
    facts.fixed_pitch |= post.u32(12) != 0;
  } else {
    // No post table: the angle from the caret's slope, which italic fonts set to their slant.
    facts.italic_angle = caret_angle(hhea.s16(18), hhea.s16(20));
  }
  if (!facts.fixed_pitch) {
    // Every glyph that moves the pen moving it as far is a fixed pitch too, whatever the tables say.
    TableReader hmtx(font.hmtx);
    uint32_t pitch = 0;
    bool same = true;
    for (uint32_t i = 0; i < font.metric_count && same; ++i) {
      const uint32_t advance = hmtx.u16(uint64_t{i} * 4);
      if (advance == 0) continue;
      same = pitch == 0 || advance == pitch;
      pitch = advance;
    }
    facts.fixed_pitch = same && pitch != 0 && !hmtx.failed();
  }
  if (head.failed() || hhea.failed()) [[unlikely]] return Status::InvalidData;
  *out = facts;
  return Status::Ok;
}

Status subset_truetype(ConstByteView sfnt, ArrayView<const uint32_t> glyphs, allocators::IAllocator& allocator, ByteBuffer* out) {
  out->clear();
  Directory directory;
  Font font;
  if (!directory.read(sfnt) || !font.read(directory)) [[unlikely]] return Status::InvalidData;

  // Which glyphs stay: those asked for, .notdef, and what the composite ones among them are made of.
  List<uint8_t> wanted(allocator);
  List<uint32_t> pending(allocator);
  if (!wanted.resize(font.glyph_count) || !pending.reserve(glyphs.size() + 1)) [[unlikely]] return Status::OutOfMemory;
  wanted.view().fill(0);
  wanted[0] = 1;
  (void)pending.push_back(0);
  for (const uint32_t glyph : glyphs) {
    if (glyph >= font.glyph_count) [[unlikely]] return Status::InvalidData;
    if (!wanted[glyph]) {
      wanted[glyph] = 1;
      (void)pending.push_back(glyph);
    }
  }
  uint32_t last = 0;
  while (pending.count() != 0) {
    const uint32_t glyph = pending[pending.count() - 1];
    (void)pending.remove_at(pending.count() - 1);
    last = glyph > last ? glyph : last;
    ConstByteView data;
    if (!font.glyph(glyph, &data)) [[unlikely]] return Status::InvalidData;
    if (const Status status = add_components(data, font.glyph_count, wanted, pending); status != Status::Ok) [[unlikely]] return status;
  }
  const uint32_t count = last + 1;
  static_assert(kMaxGlyphs == 65535);

  // The tables, each built apart.
  struct Built {
    explicit Built(allocators::IAllocator& a) : data(a) {}
    uint32_t tag = 0;
    ByteBuffer data;
  };
  constexpr uint32_t kBuilt = 12;
  Built built[kBuilt] = {Built(allocator), Built(allocator), Built(allocator), Built(allocator), Built(allocator), Built(allocator),
                         Built(allocator), Built(allocator), Built(allocator), Built(allocator), Built(allocator), Built(allocator)};
  uint32_t built_count = 0;
  bool ok = true;
  auto add = [&](const char (&name)[5]) -> Built& {
    Built& table = built[built_count++];
    table.tag = tag_of(name);
    return table;
  };

  // glyf and loca (long offsets: every glyph starts on a four-byte boundary).
  {
    Built& glyf = add("glyf");
    Built& loca = add("loca");
    TableWriter g(glyf.data), l(loca.data);
    for (uint32_t glyph = 0; glyph < count; ++glyph) {
      if (glyf.data.size() > UINT32_MAX - 0x20000) [[unlikely]] return Status::TooLarge;
      l.u32(static_cast<uint32_t>(glyf.data.size()));
      if (!wanted[glyph]) continue;
      ConstByteView data;
      if (!font.glyph(glyph, &data)) [[unlikely]] return Status::InvalidData;
      g.put(data);
      g.zeros((4 - data.size() % 4) % 4);
    }
    l.u32(static_cast<uint32_t>(glyf.data.size()));
    ok = ok && g.ok() && l.ok();
  }
  // hmtx: a long metric for every glyph kept (zeros for the empty ones), so hhea's count of them is the glyph count.
  {
    Built& hmtx = add("hmtx");
    TableWriter w(hmtx.data);
    for (uint32_t glyph = 0; glyph < count; ++glyph) {
      uint32_t advance = 0, bearing = 0;
      if (wanted[glyph]) font.metrics(glyph, &advance, &bearing);
      w.u16(advance);
      w.u16(bearing);
    }
    ok = ok && w.ok();
  }
  // head, hhea and maxp: copies with the numbers that changed.
  {
    Built& head = add("head");
    TableWriter w(head.data);
    w.put(font.head);
    w.patch32(8, 0);    // checkSumAdjustment: set when the file is whole
    w.patch16(50, 1);   // indexToLocFormat: long
    Built& hhea = add("hhea");
    TableWriter h(hhea.data);
    h.put(font.hhea);
    h.patch16(34, count);   // numberOfHMetrics
    Built& maxp = add("maxp");
    TableWriter m(maxp.data);
    m.put(font.maxp);
    m.patch16(4, count);    // numGlyphs
    ok = ok && w.ok() && h.ok() && m.ok();
  }
  // The hinting programs and OS/2 as they are; post as version 3 (no glyph names, which would name glyphs that are gone).
  constexpr char kCopied[4][5] = {"cvt ", "fpgm", "prep", "OS/2"};
  for (const auto& name : kCopied) {
    const ConstByteView data = directory.find(tag_of(name));
    if (data.empty()) continue;
    Built& table = add(name);
    ok = ok && table.data.append(data);
  }
  if (const ConstByteView post = directory.find(tag_of("post")); post.size() >= 32) {
    Built& table = add("post");
    TableWriter w(table.data);
    w.put(post.first(32));
    w.patch32(0, 0x00030000);
    ok = ok && w.ok();
  }
  // cmap: one Windows Unicode subtable that maps nothing (format 4 with only the closing segment). A PDF finds the glyphs by number;
  // the table is there for the font readers that will not take a font without one.
  {
    Built& cmap = add("cmap");
    TableWriter w(cmap.data);
    w.u16(0);        // version
    w.u16(1);        // one encoding record
    w.u16(3);        // Windows
    w.u16(1);        // Unicode BMP
    w.u32(12);       // where the subtable starts
    w.u16(4);        // format 4
    w.u16(24);       // its length
    w.u16(0);        // language
    w.u16(2);        // segCountX2
    w.u16(2);        // searchRange
    w.u16(0);        // entrySelector
    w.u16(0);        // rangeShift
    w.u16(0xFFFF);   // endCode
    w.u16(0);        // reservedPad
    w.u16(0xFFFF);   // startCode
    w.u16(1);        // idDelta
    w.u16(0);        // idRangeOffset
    ok = ok && w.ok();
  }
  if (!ok) [[unlikely]] return Status::OutOfMemory;

  // In tag order, as the directory must be.
  uint32_t order[kBuilt];
  for (uint32_t i = 0; i < built_count; ++i) order[i] = i;
  for (uint32_t i = 1; i < built_count; ++i)
    for (uint32_t j = i; j > 0 && built[order[j]].tag < built[order[j - 1]].tag; --j) {
      const uint32_t swap = order[j];
      order[j] = order[j - 1];
      order[j - 1] = swap;
    }

  // The file: the offset table, the table records, then the tables, each padded to four bytes.
  uint32_t power = 1, log = 0;
  while (power * 2 <= built_count) {
    power *= 2;
    ++log;
  }
  TableWriter w(*out);
  w.u32(0x00010000);
  w.u16(built_count);
  w.u16(power * 16);
  w.u16(log);
  w.u16(built_count * 16 - power * 16);
  uint64_t offset = 12 + uint64_t{built_count} * 16;
  uint64_t head_offset = 0;
  for (uint32_t i = 0; i < built_count; ++i) {
    const Built& table = built[order[i]];
    if (offset > UINT32_MAX - table.data.size() - 3) [[unlikely]] {
      out->clear();
      return Status::TooLarge;
    }
    if (table.tag == tag_of("head")) head_offset = offset;
    w.u32(table.tag);
    w.u32(checksum(table.data.view()));
    w.u32(static_cast<uint32_t>(offset));
    w.u32(static_cast<uint32_t>(table.data.size()));
    offset += (table.data.size() + 3) & ~uint64_t{3};
  }
  for (uint32_t i = 0; i < built_count; ++i) {
    const Built& table = built[order[i]];
    w.put(table.data.view());
    w.zeros((4 - table.data.size() % 4) % 4);
  }
  // head.checkSumAdjustment: what makes the whole file sum to 0xB1B0AFBA.
  w.patch32(head_offset + 8, 0xB1B0AFBAu - checksum(out->view()));
  if (!w.ok()) [[unlikely]] {
    out->clear();
    return Status::OutOfMemory;
  }
  return Status::Ok;
}

}  // namespace document::pdf
