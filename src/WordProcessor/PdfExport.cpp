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

#include "WordProcessor/PdfExport.hpp"

#include "Document/Pdf/PdfWriter.hpp"
#include "Document/Pdf/TrueTypeSubset.hpp"
#include "Hardware/GraphicsProcessingUnit/Font8x16.hpp"
#include "ObjectContainer/Dictionary.hpp"
#include "Utility/UniquePointer.hpp"
#include "WordProcessor/FormatCommon.hpp"
#include "WordProcessor/PagePainter.hpp"

namespace wordprocessor {

namespace {

namespace pdf = document::pdf;
using pdf::Real;
using pdf::Tokens;

constexpr int64_t kMicro = 1000000;           // widths are kept in millionths of an em
constexpr uint32_t kType3Codes = 256;         // glyphs of one Type 3 font (single-byte codes)
constexpr uint32_t kMaxType3Glyphs = 1u << 16;
constexpr uint32_t kMaxMappings = 100;        // bfchar entries in one block of a CMap (its limit, 9.10.3 / Adobe TN 5411)
constexpr uint32_t kOutline = UINT32_MAX;     // a face drawn by Type 3 outlines (not embedded)

Status status_of(pdf::Status status) {
  switch (status) {
    case pdf::Status::Ok: return Status::Ok;
    case pdf::Status::OutOfMemory: return Status::OutOfMemory;
    case pdf::Status::TooLarge: return Status::TooLarge;
    case pdf::Status::InvalidData: return Status::InvalidData;
  }
  return Status::InvalidData;
}

// A resource name: a letter and a number ("F3").
struct ResourceName {
  char text[12];
  uint32_t length = 0;
  ResourceName(char letter, uint32_t number) {
    char digits[10];
    uint32_t count = 0;
    do {
      digits[count++] = static_cast<char>('0' + number % 10);
      number /= 10;
    } while (number != 0);
    text[length++] = letter;
    while (count != 0) text[length++] = digits[--count];
  }
  StringView view() const { return StringView(text, length); }
};

// The text a glyph stands for, kept in one pool.
struct Mapping {
  uint32_t text_at = 0, text_length = 0;
};

// A glyph of an embedded font.
struct GlyphUse {
  uint32_t glyph = 0;
  int64_t width = 0;   // millionths of an em
  Mapping text;
};

// A face embedded as a Type 0 font.
struct EmbeddedFont {
  explicit EmbeddedFont(allocators::IAllocator& allocator) : uses(allocator), index(allocator) {}
  uint32_t face = 0;
  uint32_t resource = 0;   // /F<resource>
  pdf::TrueTypeFacts facts;
  List<GlyphUse> uses;
  Dictionary<uint32_t, uint32_t> index;   // glyph -> place in `uses`
};

// A glyph of a Type 3 font: a special face's character, or a TrueType glyph drawn as its outline.
struct Type3Glyph {
  uint32_t face = 0, glyph = 0;
  int64_t width = 0;   // millionths of an em
  Mapping text;
};

// What a glyph is shown with.
struct Target {
  char kind = 'F';         // 'F': a Type 0 font (two-byte codes); 'T': a Type 3 font (one-byte codes)
  uint32_t resource = 0;
  uint32_t code = 0;
  int64_t width = 0;       // millionths of an em
};

int64_t round_div(int64_t numerator, int64_t denominator) {
  return numerator >= 0 ? (numerator + denominator / 2) / denominator : -((-numerator + denominator / 2) / denominator);
}

int64_t floor_div(int64_t numerator, int64_t denominator) { return numerator >= 0 ? numerator / denominator : -((-numerator + denominator - 1) / denominator); }

// Orders glyph uses by glyph number (heap sort: no allocation, no deep recursion).
void sort_by_glyph(ArrayView<GlyphUse> uses) {
  const uint64_t count = uses.size();
  auto sift = [&](uint64_t root, uint64_t end) {
    while (root * 2 + 1 < end) {
      uint64_t child = root * 2 + 1;
      if (child + 1 < end && uses[child].glyph < uses[child + 1].glyph) ++child;
      if (!(uses[root].glyph < uses[child].glyph)) return;
      const GlyphUse swap = uses[root];
      uses[root] = uses[child];
      uses[child] = swap;
      root = child;
    }
  };
  for (uint64_t start = count / 2; start-- > 0;) sift(start, count);
  for (uint64_t end = count; end > 1; --end) {
    const GlyphUse swap = uses[0];
    uses[0] = uses[end - 1];
    uses[end - 1] = swap;
    sift(0, end - 1);
  }
}

// UTF-16BE of UTF-8 text.
[[nodiscard]] bool append_utf16be(StringView text, ByteBuffer* out) {
  for (uint64_t at = 0; at < text.size();) {
    uint32_t code = next_code_point(text, &at);
    if (code >= 0x10000) {
      code -= 0x10000;
      const uint8_t units[4] = {static_cast<uint8_t>(0xD8 | (code >> 18)), static_cast<uint8_t>(code >> 10), static_cast<uint8_t>(0xDC | ((code >> 8) & 3)),
                                static_cast<uint8_t>(code)};
      if (!out->append(ConstByteView(units, 4))) [[unlikely]] return false;
    } else {
      const uint8_t unit[2] = {static_cast<uint8_t>(code >> 8), static_cast<uint8_t>(code)};
      if (!out->append(ConstByteView(unit, 2))) [[unlikely]] return false;
    }
  }
  return true;
}

// The bytes of the character that starts a glyph's text (the shaper gives one glyph per character: the text of a cluster is one).
StringView first_character(StringView text) {
  if (text.empty()) return text;
  const uint8_t lead = static_cast<uint8_t>(text[0]);
  const uint64_t length = lead < 0x80 ? 1 : (lead >> 5) == 6 ? 2 : (lead >> 4) == 14 ? 3 : (lead >> 3) == 30 ? 4 : 1;
  return text.first(length < text.size() ? length : text.size());
}

class Exporter;

// The content stream of one page: text objects of TJ arrays, and rectangles.
class PageSink final : public IPageSink {
 public:
  PageSink(Exporter& exporter, ByteBuffer& content, const PageSetup& page, allocators::IAllocator& allocator)
      : exporter_(exporter), tokens_(content), codes_(allocator), page_height_twips_(page.height) {}

  void glyph(const PageGlyph& glyph) override;
  void fill_rect(const graphics::Rect2D& rect, uint32_t color) override;
  // Ends what is open. The status of everything written.
  pdf::Status finish();

 private:
  // Points from the layout's pixels: x (26.6) and y (whole pixels, down from the top of the page).
  static Real x_points(int64_t fixed) { return Real{fixed * 75, int64_t{64} * kPdfZoom}; }
  Real y_points(int64_t pixels) const { return Real{int64_t{page_height_twips_} * kPdfZoom - pixels * 75 * 20, int64_t{20} * kPdfZoom}; }
  void set_color(uint32_t color);
  void flush_codes();
  void close_array();

  Exporter& exporter_;
  Tokens tokens_;
  ByteBuffer codes_;               // the codes of the glyphs not written yet into the open TJ array
  uint32_t page_height_twips_;
  bool in_text_ = false, array_open_ = false, positioned_ = false;
  bool have_font_ = false, have_color_ = false;
  char font_kind_ = 0;
  uint32_t font_resource_ = 0;
  font::Fixed font_size_ = 0;
  uint32_t color_ = 0;
  int32_t baseline_ = 0;
  int64_t pen_ = 0;                // where the reader's pen stands: 26.6 pixels times a million
};

class Exporter {
 public:
  Exporter(allocators::IAllocator& allocator, font::FontSet& fonts, const PdfExportOptions& options)
      : allocator_(allocator), fonts_(fonts), options_(options), embedded_(allocator), kinds_(allocator), type3_(allocator), type3_index_(allocator), texts_(allocator) {}

  pdf::Status status() const { return status_; }
  void fail(pdf::Status status) {
    if (status_ == pdf::Status::Ok) status_ = status;
  }
  // What the glyph is shown with (adds it to its font the first time). False if it cannot be (the status says why).
  [[nodiscard]] bool target(const PageGlyph& glyph, Target* out);
  // Writes the fonts and the resources dictionary that names them.
  void write_resources(pdf::Writer& writer, uint32_t resources);

 private:
  [[nodiscard]] bool kind_of(uint32_t face, uint32_t* kind);
  [[nodiscard]] bool remember(StringView text, Mapping* out);
  void write_embedded(pdf::Writer& writer, EmbeddedFont& font, uint32_t object);
  void write_type3(pdf::Writer& writer, uint32_t first, uint32_t count, uint32_t object);
  void write_to_unicode(pdf::Writer& writer, uint32_t object, bool two_byte, ArrayView<const uint32_t> codes, ArrayView<const Mapping> texts);
  void glyph_procedure(const Type3Glyph& glyph, Tokens& tokens, int64_t bounds[4]);

  allocators::IAllocator& allocator_;
  font::FontSet& fonts_;
  PdfExportOptions options_;
  pdf::Status status_ = pdf::Status::Ok;
  List<UniquePointer<EmbeddedFont>> embedded_;
  Dictionary<uint32_t, uint32_t> kinds_;          // face -> its place in embedded_, or kOutline
  List<Type3Glyph> type3_;
  Dictionary<uint64_t, uint32_t> type3_index_;    // face << 32 | glyph -> place in type3_
  String texts_;
};

// --- Choosing fonts ---------------------------------------------------------------------------------------------------------------------

bool Exporter::remember(StringView text, Mapping* out) {
  const StringView character = first_character(text);
  if (texts_.size() > UINT32_MAX - character.size()) [[unlikely]] {
    fail(pdf::Status::TooLarge);
    return false;
  }
  out->text_at = static_cast<uint32_t>(texts_.size());
  out->text_length = static_cast<uint32_t>(character.size());
  if (!texts_.append(character)) [[unlikely]] {
    fail(pdf::Status::OutOfMemory);
    return false;
  }
  return true;
}

bool Exporter::kind_of(uint32_t face, uint32_t* kind) {
  if (const uint32_t* known = kinds_.find(face)) {
    *kind = *known;
    return true;
  }
  // A face is embedded when it may be and its file can be subset; otherwise its glyphs are drawn as outlines.
  uint32_t chosen = kOutline;
  const ConstByteView sfnt = fonts_.sfnt_of(face);
  pdf::TrueTypeFacts facts;
  if (options_.embed_fonts && !sfnt.empty() && pdf::read_truetype_facts(sfnt, &facts) == pdf::Status::Ok && facts.may_embed()) {
    ByteBuffer trial(allocator_);
    const uint32_t none[1] = {0};
    const pdf::Status tried = pdf::subset_truetype(sfnt, ArrayView<const uint32_t>(none, 1), allocator_, &trial);
    if (tried == pdf::Status::OutOfMemory) [[unlikely]] {
      fail(tried);
      return false;
    }
    if (tried == pdf::Status::Ok) {
      UniquePointer<EmbeddedFont> font = UniquePointer<EmbeddedFont>::make(allocator_, allocator_);
      if (!font || !embedded_.push_back(static_cast<UniquePointer<EmbeddedFont>&&>(font))) [[unlikely]] {
        fail(pdf::Status::OutOfMemory);
        return false;
      }
      EmbeddedFont& added = *embedded_[embedded_.count() - 1];
      added.face = face;
      added.resource = static_cast<uint32_t>(embedded_.count());
      added.facts = facts;
      chosen = static_cast<uint32_t>(embedded_.count() - 1);
    }
  }
  if (!kinds_.put(face, chosen)) [[unlikely]] {
    fail(pdf::Status::OutOfMemory);
    return false;
  }
  *kind = chosen;
  return true;
}

bool Exporter::target(const PageGlyph& glyph, Target* out) {
  if (status_ != pdf::Status::Ok) [[unlikely]] return false;
  const bool special = glyph.face == font::FontSet::kFaceBitmap || glyph.face == font::FontSet::kFaceTofu;
  uint32_t kind = kOutline;
  if (!special && !kind_of(glyph.face, &kind)) [[unlikely]] return false;
  if (kind != kOutline) {
    EmbeddedFont& font = *embedded_[kind];
    out->kind = 'F';
    out->resource = font.resource;
    out->code = glyph.glyph;
    if (const uint32_t* place = font.index.find(glyph.glyph)) {
      out->width = font.uses[*place].width;
      return true;
    }
    const font::TrueTypeFont* parsed = fonts_.font_of(glyph.face);
    if (!parsed || glyph.glyph >= font.facts.glyph_count || glyph.glyph > 0xFFFF) [[unlikely]] {
      fail(pdf::Status::InvalidData);
      return false;
    }
    GlyphUse use;
    use.glyph = glyph.glyph;
    use.width = round_div(int64_t{parsed->advance_units(glyph.glyph)} * kMicro, font.facts.units_per_em);
    if (!remember(glyph.text, &use.text)) [[unlikely]] return false;
    if (!font.uses.push_back(use) || !font.index.put(glyph.glyph, static_cast<uint32_t>(font.uses.count() - 1))) [[unlikely]] {
      fail(pdf::Status::OutOfMemory);
      return false;
    }
    out->width = use.width;
    return true;
  }
  // A Type 3 glyph: one per face and glyph (for the special faces the glyph number is the character).
  const uint64_t key = (uint64_t{glyph.face} << 32) | glyph.glyph;
  uint32_t place;
  if (const uint32_t* found = type3_index_.find(key)) {
    place = *found;
  } else {
    if (type3_.count() >= kMaxType3Glyphs) [[unlikely]] {
      fail(pdf::Status::TooLarge);
      return false;
    }
    Type3Glyph added;
    added.face = glyph.face;
    added.glyph = glyph.glyph;
    if (glyph.face == font::FontSet::kFaceBitmap) {
      added.width = kMicro / 2;                // (FontSet::advance_of: 8 of 16 em)
    } else if (glyph.face == font::FontSet::kFaceTofu) {
      added.width = kMicro * 3 / 5;            // (0.6 em)
    } else {
      const font::TrueTypeFont* parsed = fonts_.font_of(glyph.face);
      if (!parsed) [[unlikely]] {
        fail(pdf::Status::InvalidData);
        return false;
      }
      added.width = round_div(int64_t{parsed->advance_units(glyph.glyph)} * kMicro, parsed->units_per_em());
    }
    if (!remember(glyph.text, &added.text)) [[unlikely]] return false;
    place = static_cast<uint32_t>(type3_.count());
    if (!type3_.push_back(added) || !type3_index_.put(key, place)) [[unlikely]] {
      fail(pdf::Status::OutOfMemory);
      return false;
    }
  }
  out->kind = 'T';
  out->resource = place / kType3Codes + 1;
  out->code = place % kType3Codes;
  out->width = type3_[place].width;
  return true;
}

// --- A page's content -------------------------------------------------------------------------------------------------------------------

void PageSink::flush_codes() {
  if (codes_.size() == 0) return;
  tokens_.hex_string(codes_.view());
  codes_.clear();
}

void PageSink::close_array() {
  if (!array_open_) return;
  flush_codes();
  tokens_.end_array();
  tokens_.keyword("TJ");
  tokens_.newline();
  array_open_ = false;
}

void PageSink::set_color(uint32_t color) {
  if (have_color_ && color == color_) return;
  close_array();
  tokens_.real(Real{(color >> 16) & 0xFF, 255});
  tokens_.real(Real{(color >> 8) & 0xFF, 255});
  tokens_.real(Real{color & 0xFF, 255});
  tokens_.keyword("rg");
  tokens_.newline();
  color_ = color;
  have_color_ = true;
}

void PageSink::glyph(const PageGlyph& glyph) {
  if (!tokens_.ok()) [[unlikely]] return;
  Target target;
  if (!exporter_.target(glyph, &target)) [[unlikely]] return;
  const font::Fixed size = glyph.font.size;
  if (size <= 0) [[unlikely]] return;
  if (!in_text_) {
    tokens_.keyword("BT");
    tokens_.newline();
    in_text_ = true;
    positioned_ = false;   // (a text object starts with the identity text matrix)
  }
  set_color(glyph.color);
  if (!have_font_ || target.kind != font_kind_ || target.resource != font_resource_ || size != font_size_) {
    close_array();
    tokens_.name(ResourceName(target.kind, target.resource).view());
    tokens_.real(Real{int64_t{size} * 75, int64_t{64} * kPdfZoom});
    tokens_.keyword("Tf");
    tokens_.newline();
    have_font_ = true;
    font_kind_ = target.kind;
    font_resource_ = target.resource;
    font_size_ = size;
  }
  const int64_t wanted = glyph.x * kMicro;
  // (a hundredth of a point, in the pen's units: the reader's pen is moved only when it would stand further than that from the layout's)
  constexpr int64_t kTolerance = kMicro * 64 * kPdfZoom / (75 * 100);
  const int64_t drift = wanted - pen_;
  const bool drifted = drift > kTolerance || drift < -kTolerance;
  if (array_open_ && glyph.baseline != baseline_) close_array();
  if (!array_open_) {
    // A new line, a new text object or a pen far off: the text matrix puts the pen on the glyph.
    if (!positioned_ || glyph.baseline != baseline_ || drifted) {
      tokens_.integer(1);
      tokens_.integer(0);
      tokens_.integer(0);
      tokens_.integer(1);
      tokens_.real(x_points(glyph.x));
      tokens_.real(y_points(glyph.baseline));
      tokens_.keyword("Tm");
      tokens_.newline();
      baseline_ = glyph.baseline;
      pen_ = wanted;
      positioned_ = true;
    }
    tokens_.begin_array();
    array_open_ = true;
  } else if (drifted) {
    // The layout's pen is elsewhere than the reader's: move it by the drift (in thousandths of the font size, against the writing direction).
    flush_codes();
    tokens_.real(Real{-drift, int64_t{size} * 1000});
    pen_ = wanted;
  }
  if (target.kind == 'F') {
    const uint8_t code[2] = {static_cast<uint8_t>(target.code >> 8), static_cast<uint8_t>(target.code)};
    if (!codes_.append(ConstByteView(code, 2))) [[unlikely]] tokens_.fail(pdf::Status::OutOfMemory);
  } else {
    const uint8_t code = static_cast<uint8_t>(target.code);
    if (!codes_.append(ConstByteView(&code, 1))) [[unlikely]] tokens_.fail(pdf::Status::OutOfMemory);
  }
  pen_ += target.width * size;
}

void PageSink::fill_rect(const graphics::Rect2D& rect, uint32_t color) {
  if (!tokens_.ok()) [[unlikely]] return;
  close_array();
  if (in_text_) {
    tokens_.keyword("ET");
    tokens_.newline();
    in_text_ = false;
  }
  set_color(color);
  tokens_.real(Real{int64_t{rect.x} * 75, kPdfZoom});
  tokens_.real(y_points(int64_t{rect.y} + rect.height));
  tokens_.real(Real{int64_t{rect.width} * 75, kPdfZoom});
  tokens_.real(Real{int64_t{rect.height} * 75, kPdfZoom});
  tokens_.keyword("re");
  tokens_.keyword("f");
  tokens_.newline();
}

pdf::Status PageSink::finish() {
  close_array();
  if (in_text_) {
    tokens_.keyword("ET");
    tokens_.newline();
    in_text_ = false;
  }
  return tokens_.status() != pdf::Status::Ok ? tokens_.status() : exporter_.status();
}

// --- Fonts ------------------------------------------------------------------------------------------------------------------------------

void Exporter::write_to_unicode(pdf::Writer& writer, uint32_t object, bool two_byte, ArrayView<const uint32_t> codes, ArrayView<const Mapping> texts) {
  ByteBuffer cmap(allocator_), utf16(allocator_);
  Tokens t(cmap);
  t.raw("/CIDInit /ProcSet findresource begin\n12 dict begin\nbegincmap\n/CIDSystemInfo << /Registry (Adobe) /Ordering (UCS) /Supplement 0 >> def\n"
        "/CMapName /Adobe-Identity-UCS def\n/CMapType 2 def\n1 begincodespacerange\n");
  t.raw(two_byte ? "<0000> <FFFF>\n" : "<00> <FF>\n");
  t.raw("endcodespacerange\n");
  // (only the glyphs that stand for text: blocks of at most a hundred)
  uint32_t mapped = 0;
  for (const Mapping& text : texts) mapped += text.text_length != 0;
  uint32_t written = 0;
  for (uint64_t i = 0; i < codes.size(); ++i) {
    if (texts[i].text_length == 0) continue;
    if (written % kMaxMappings == 0) {
      const uint32_t block = mapped - written < kMaxMappings ? mapped - written : kMaxMappings;
      t.integer(block);
      t.keyword("beginbfchar");
      t.newline();
    }
    const uint8_t code[2] = {static_cast<uint8_t>(codes[i] >> 8), static_cast<uint8_t>(codes[i])};
    t.hex_string(two_byte ? ConstByteView(code, 2) : ConstByteView(code + 1, 1));
    utf16.clear();
    if (!append_utf16be(texts_.view().substr(texts[i].text_at, texts[i].text_length), &utf16)) [[unlikely]] t.fail(pdf::Status::OutOfMemory);
    t.hex_string(utf16.view());
    t.newline();
    ++written;
    if (written % kMaxMappings == 0 || written == mapped) {
      t.keyword("endbfchar");
      t.newline();
    }
  }
  t.raw("endcmap\nCMapName currentdict /CMap defineresource pop\nend\nend\n");
  if (!t.ok()) [[unlikely]] {
    writer.tokens().fail(t.status());
    return;
  }
  writer.stream_object(object, cmap.view(), true);
}

void Exporter::write_embedded(pdf::Writer& writer, EmbeddedFont& font, uint32_t object) {
  Tokens& t = writer.tokens();
  sort_by_glyph(font.uses.view());
  const pdf::TrueTypeFacts& facts = font.facts;
  const font::TrueTypeFont* parsed = fonts_.font_of(font.face);
  const ConstByteView sfnt = fonts_.sfnt_of(font.face);
  if (!parsed || sfnt.empty()) [[unlikely]] {
    t.fail(pdf::Status::InvalidData);
    return;
  }

  // The font file: a subset (or the whole font, when its licence says it may only be embedded whole).
  List<uint32_t> glyphs(allocator_);
  List<Mapping> texts(allocator_);
  if (!glyphs.reserve(font.uses.count()) || !texts.reserve(font.uses.count())) [[unlikely]] {
    t.fail(pdf::Status::OutOfMemory);
    return;
  }
  for (const GlyphUse& use : font.uses) {
    (void)glyphs.push_back(use.glyph);
    (void)texts.push_back(use.text);
  }
  ByteBuffer file(allocator_);
  const bool subset = facts.may_subset();
  if (subset) {
    const pdf::Status made = pdf::subset_truetype(sfnt, glyphs.view(), allocator_, &file);
    if (made != pdf::Status::Ok) [[unlikely]] {
      t.fail(made);
      return;
    }
  } else if (!file.append(sfnt)) [[unlikely]] {
    t.fail(pdf::Status::OutOfMemory);
    return;
  }

  // Its name: the PostScript name (letters, digits and a few marks), after a tag of six capitals that names the subset (9.6.4).
  String name(allocator_);
  bool ok = true;
  if (subset) {
    ByteBuffer hashed(allocator_);
    ok = hashed.append(parsed->postscript_name().bytes());
    for (const uint32_t glyph : glyphs) ok = ok && hashed.put32(glyph);
    uint8_t hash[16];
    pdf::content_hash(hashed.view(), hash);
    uint64_t value = 0;
    for (uint32_t i = 0; i < 8; ++i) value = (value << 8) | hash[i];
    for (uint32_t i = 0; i < 6; ++i) {
      ok = ok && name.push_back(static_cast<char>('A' + value % 26));
      value /= 26;
    }
    ok = ok && name.push_back('+');
  }
  const uint64_t prefix = name.size();
  for (const char c : parsed->postscript_name()) {
    const bool plain = (c >= 'A' && c <= 'Z') | (c >= 'a' && c <= 'z') | (c >= '0' && c <= '9') | (c == '-') | (c == '_') | (c == '.');
    if (plain) ok = ok && name.push_back(c);
  }
  if (name.size() == prefix) {
    ok = ok && name.append("Font");
    ok = ok && name.append_uint(font.resource);
  }
  if (!ok) [[unlikely]] {
    t.fail(pdf::Status::OutOfMemory);
    return;
  }

  const uint32_t descendant = writer.new_object(), descriptor = writer.new_object(), file_object = writer.new_object(), to_unicode = writer.new_object();
  const int64_t em = facts.units_per_em;

  // The Type 0 font (9.7.6.1).
  writer.begin_object(object);
  t.begin_dictionary();
  t.name("Type");
  t.name("Font");
  t.name("Subtype");
  t.name("Type0");
  t.name("BaseFont");
  t.name(name.view());
  t.name("Encoding");
  t.name("Identity-H");
  t.name("DescendantFonts");
  t.begin_array();
  t.reference(descendant);
  t.end_array();
  t.name("ToUnicode");
  t.reference(to_unicode);
  t.end_dictionary();
  writer.end_object();

  // The CIDFont (9.7.4), with the widths of the glyphs used: runs of consecutive glyph numbers as "first [w w w]".
  writer.begin_object(descendant);
  t.begin_dictionary();
  t.name("Type");
  t.name("Font");
  t.name("Subtype");
  t.name("CIDFontType2");
  t.name("BaseFont");
  t.name(name.view());
  t.name("CIDSystemInfo");
  t.begin_dictionary();
  t.name("Registry");
  t.literal_string(StringView("Adobe").bytes());
  t.name("Ordering");
  t.literal_string(StringView("Identity").bytes());
  t.name("Supplement");
  t.integer(0);
  t.end_dictionary();
  t.name("FontDescriptor");
  t.reference(descriptor);
  t.name("W");
  t.begin_array();
  for (uint64_t i = 0; i < font.uses.count(); ++i) {
    if (i == 0 || font.uses[i].glyph != font.uses[i - 1].glyph + 1) {
      if (i != 0) t.end_array();
      t.integer(font.uses[i].glyph);
      t.begin_array();
    }
    t.real(Real{font.uses[i].width, 1000});
  }
  if (font.uses.count() != 0) t.end_array();
  t.end_array();
  t.name("CIDToGIDMap");
  t.name("Identity");
  t.end_dictionary();
  writer.end_object();

  // The font descriptor (9.8): its measurements in thousandths of an em.
  uint32_t flags = 4;   // Symbolic: the glyphs are found by number, not by a standard Latin encoding
  if (facts.fixed_pitch) flags |= 1;
  if (facts.serif) flags |= 2;
  if (facts.italic || facts.italic_angle != 0) flags |= 64;
  const int64_t cap_height = facts.cap_height > 0 ? facts.cap_height : facts.ascent;
  const int64_t stem = 10 + 220 * (int64_t{facts.weight} - 50) / 900;   // (TrueType does not say: an estimate from the weight, as is usual)
  writer.begin_object(descriptor);
  t.begin_dictionary();
  t.name("Type");
  t.name("FontDescriptor");
  t.name("FontName");
  t.name(name.view());
  t.name("Flags");
  t.integer(flags);
  t.name("FontBBox");
  t.begin_array();
  t.integer(floor_div(int64_t{facts.x_min} * 1000, em));
  t.integer(floor_div(int64_t{facts.y_min} * 1000, em));
  t.integer(-floor_div(-int64_t{facts.x_max} * 1000, em));
  t.integer(-floor_div(-int64_t{facts.y_max} * 1000, em));
  t.end_array();
  t.name("ItalicAngle");
  t.real(Real{facts.italic_angle, 65536});
  t.name("Ascent");
  t.real(Real{int64_t{facts.ascent} * 1000, em});
  t.name("Descent");
  t.real(Real{int64_t{facts.descent} * 1000, em});
  t.name("CapHeight");
  t.real(Real{cap_height * 1000, em});
  t.name("StemV");
  t.integer(stem > 0 ? stem : 10);
  t.name("FontFile2");
  t.reference(file_object);
  t.end_dictionary();
  writer.end_object();

  // The font file (9.9): /Length1 is its length before compression.
  writer.begin_object(file_object);
  t.begin_dictionary();
  t.name("Length1");
  t.integer(static_cast<int64_t>(file.size()));
  writer.stream_data(file.view(), true);
  writer.end_object();

  write_to_unicode(writer, to_unicode, true, glyphs.view(), texts.view());
}

// The drawing of a Type 3 glyph (9.6.5) in thousandths of an em: "width 0 box d1" and then its shape, filled in the colour the text is
// shown in. `bounds` grows to take in its box.
void Exporter::glyph_procedure(const Type3Glyph& glyph, Tokens& t, int64_t bounds[4]) {
  auto d1 = [&](int64_t left, int64_t bottom, int64_t right, int64_t top) {
    t.real(Real{glyph.width, 1000});
    t.integer(0);
    t.integer(left);
    t.integer(bottom);
    t.integer(right);
    t.integer(top);
    t.keyword("d1");
    t.newline();
    if (left < right && bottom < top) {
      bounds[0] = left < bounds[0] ? left : bounds[0];
      bounds[1] = bottom < bounds[1] ? bottom : bounds[1];
      bounds[2] = right > bounds[2] ? right : bounds[2];
      bounds[3] = top > bounds[3] ? top : bounds[3];
    }
  };
  if (glyph.face == font::FontSet::kFaceBitmap) {
    // The console font: 8 x 16 pixels to the em, its baseline 12 rows down; each run of set pixels in a row is a rectangle of
    // 62.5 thousandths of an em high.
    d1(0, -250, 500, 750);
    const ConstByteView rows = hardware::Font8x16::glyph(static_cast<char>(glyph.glyph < 0x80 ? glyph.glyph : '?'));
    for (uint32_t row = 0; row < 16 && row < rows.size(); ++row) {
      const uint8_t bits = rows[row];
      for (uint32_t column = 0; column < 8;) {
        if (!(bits & (0x80 >> column))) {
          ++column;
          continue;
        }
        uint32_t end = column;
        while (end < 8 && (bits & (0x80 >> end))) ++end;
        t.real(Real{int64_t{column} * 125, 2});
        t.real(Real{(int64_t{11} - row) * 125, 2});
        t.real(Real{int64_t{end - column} * 125, 2});
        t.real(Real{125, 2});
        t.keyword("re");
        column = end;
      }
    }
    t.keyword("f");
    return;
  }
  if (glyph.face == font::FontSet::kFaceTofu) {
    // The box of a character no font has: half an em wide, 0.7 em high, a twentieth of an em from the pen, its sides a sixteenth thick
    // (as FontSet draws it on the screen).
    d1(50, 0, 550, 700);
    t.raw("50 0 500 700 re 112.5 62.5 375 575 re f*");
    return;
  }
  // A TrueType glyph's outline: quadratic contours made cubic (control points two thirds of the way to the quadratic one). Coordinates
  // are doubled so the point between two off-curve points is a whole number.
  const font::TrueTypeFont* parsed = fonts_.font_of(glyph.face);
  font::Outline outline(allocator_);
  if (!parsed || !parsed->load_outline(glyph.glyph, &outline) || outline.points.count() == 0) {
    d1(0, 0, 0, 0);   // (a glyph with no outline - a space - or one whose outline is damaged: nothing, as on the screen)
    return;
  }
  const int64_t em = parsed->units_per_em();
  int64_t box[4] = {INT64_MAX, INT64_MAX, INT64_MIN, INT64_MIN};
  for (const font::OutlinePoint& point : outline.points) {
    box[0] = point.x < box[0] ? point.x : box[0];
    box[1] = point.y < box[1] ? point.y : box[1];
    box[2] = point.x > box[2] ? point.x : box[2];
    box[3] = point.y > box[3] ? point.y : box[3];
  }
  d1(floor_div(box[0] * 1000, em), floor_div(box[1] * 1000, em), -floor_div(-box[2] * 1000, em), -floor_div(-box[3] * 1000, em));
  struct Point {
    int64_t x, y;
  };
  auto point = [&](Point p) {   // (doubled font units to thousandths of an em)
    t.real(Real{p.x * 1000, 2 * em});
    t.real(Real{p.y * 1000, 2 * em});
  };
  auto quadratic = [&](Point from, Point control, Point to) {
    t.real(Real{(from.x + 2 * control.x) * 1000, 6 * em});
    t.real(Real{(from.y + 2 * control.y) * 1000, 6 * em});
    t.real(Real{(to.x + 2 * control.x) * 1000, 6 * em});
    t.real(Real{(to.y + 2 * control.y) * 1000, 6 * em});
    point(to);
    t.keyword("c");
  };
  uint32_t start = 0;
  for (const uint32_t last : outline.contour_ends) {
    if (last < start || last >= outline.points.count()) break;
    const uint32_t count = last - start + 1;
    auto at = [&](uint32_t i) -> Point {
      const font::OutlinePoint& p = outline.points[start + i % count];
      return Point{int64_t{p.x} * 2, int64_t{p.y} * 2};
    };
    auto on = [&](uint32_t i) { return outline.points[start + i % count].on_curve; };
    uint32_t first_on = count;
    for (uint32_t i = 0; i < count; ++i)
      if (on(i)) {
        first_on = i;
        break;
      }
    Point begin;
    uint32_t from;   // the points after `begin`, `count` of them (the last one is `begin` again when it is a point of the contour)
    if (first_on != count) {
      begin = at(first_on);
      from = first_on + 1;
    } else {
      const Point a = at(count - 1), b = at(0);
      begin = Point{(a.x + b.x) / 2, (a.y + b.y) / 2};
      from = 0;
    }
    point(begin);
    t.keyword("m");
    Point previous = begin, control{0, 0};
    bool pending = false;
    for (uint32_t step = 0; step < count; ++step) {
      const uint32_t i = from + step;
      const Point p = at(i);
      if (on(i)) {
        if (pending) quadratic(previous, control, p);
        else {
          point(p);
          t.keyword("l");
        }
        previous = p;
        pending = false;
      } else {
        if (pending) {
          const Point middle{(control.x + p.x) / 2, (control.y + p.y) / 2};
          quadratic(previous, control, middle);
          previous = middle;
        }
        control = p;
        pending = true;
      }
    }
    if (pending) quadratic(previous, control, begin);
    t.keyword("h");
    t.newline();
    start = last + 1;
  }
  t.keyword("f");
}

void Exporter::write_type3(pdf::Writer& writer, uint32_t first, uint32_t count, uint32_t object) {
  Tokens& t = writer.tokens();
  List<uint32_t> procedures(allocator_);
  List<uint32_t> codes(allocator_);
  List<Mapping> texts(allocator_);
  if (!procedures.reserve(count) || !codes.reserve(count) || !texts.reserve(count)) [[unlikely]] {
    t.fail(pdf::Status::OutOfMemory);
    return;
  }
  int64_t bounds[4] = {0, 0, 0, 0};
  ByteBuffer drawing(allocator_);
  for (uint32_t i = 0; i < count; ++i) {
    const Type3Glyph& glyph = type3_[first + i];
    drawing.clear();
    Tokens procedure(drawing);
    glyph_procedure(glyph, procedure, bounds);
    if (!procedure.ok()) [[unlikely]] {
      t.fail(procedure.status());
      return;
    }
    const uint32_t number = writer.new_object();
    writer.stream_object(number, drawing.view(), true);
    (void)procedures.push_back(number);
    (void)codes.push_back(i);
    (void)texts.push_back(glyph.text);
  }
  const uint32_t to_unicode = writer.new_object();
  writer.begin_object(object);
  t.begin_dictionary();
  t.name("Type");
  t.name("Font");
  t.name("Subtype");
  t.name("Type3");
  t.name("FontBBox");
  t.begin_array();
  for (const int64_t edge : bounds) t.integer(edge);
  t.end_array();
  t.name("FontMatrix");
  t.begin_array();
  t.real(Real{1, 1000});
  t.integer(0);
  t.integer(0);
  t.real(Real{1, 1000});
  t.integer(0);
  t.integer(0);
  t.end_array();
  t.name("CharProcs");
  t.begin_dictionary();
  for (uint32_t i = 0; i < count; ++i) {
    t.name(ResourceName('g', i).view());
    t.reference(procedures[i]);
  }
  t.end_dictionary();
  t.name("Encoding");
  t.begin_dictionary();
  t.name("Type");
  t.name("Encoding");
  t.name("Differences");
  t.begin_array();
  t.integer(0);
  for (uint32_t i = 0; i < count; ++i) t.name(ResourceName('g', i).view());
  t.end_array();
  t.end_dictionary();
  t.name("FirstChar");
  t.integer(0);
  t.name("LastChar");
  t.integer(count - 1);
  t.name("Widths");
  t.begin_array();
  for (uint32_t i = 0; i < count; ++i) t.real(Real{type3_[first + i].width, 1000});
  t.end_array();
  t.name("Resources");
  t.begin_dictionary();
  t.end_dictionary();
  t.name("ToUnicode");
  t.reference(to_unicode);
  t.end_dictionary();
  writer.end_object();
  write_to_unicode(writer, to_unicode, false, codes.view(), texts.view());
}

void Exporter::write_resources(pdf::Writer& writer, uint32_t resources) {
  Tokens& t = writer.tokens();
  const uint32_t type3_fonts = static_cast<uint32_t>((type3_.count() + kType3Codes - 1) / kType3Codes);
  List<uint32_t> objects(allocator_);
  if (!objects.reserve(embedded_.count() + type3_fonts)) [[unlikely]] {
    t.fail(pdf::Status::OutOfMemory);
    return;
  }
  for (UniquePointer<EmbeddedFont>& font : embedded_) {
    const uint32_t object = writer.new_object();
    (void)objects.push_back(object);
    write_embedded(writer, *font, object);
  }
  for (uint32_t i = 0; i < type3_fonts; ++i) {
    const uint32_t object = writer.new_object();
    (void)objects.push_back(object);
    const uint32_t first = i * kType3Codes;
    const uint32_t count = type3_.count() - first < kType3Codes ? static_cast<uint32_t>(type3_.count() - first) : kType3Codes;
    write_type3(writer, first, count, object);
  }
  writer.begin_object(resources);
  t.begin_dictionary();
  if (objects.count() != 0) {
    t.name("Font");
    t.begin_dictionary();
    for (uint32_t i = 0; i < embedded_.count(); ++i) {
      t.name(ResourceName('F', embedded_[i]->resource).view());
      t.reference(objects[i]);
    }
    for (uint32_t i = 0; i < type3_fonts; ++i) {
      t.name(ResourceName('T', i + 1).view());
      t.reference(objects[embedded_.count() + i]);
    }
    t.end_dictionary();
  }
  t.end_dictionary();
  writer.end_object();
}

Status export_into(const Document& document, FontMeasurer& measurer, const PageSetup& page, StringView title, ByteBuffer* out, const PdfExportOptions& options) {
  allocators::IAllocator& allocator = out->allocator();
  DocumentLayout layout(allocator);
  layout.set_page(page);
  layout.set_zoom(kPdfZoom);
  if (!layout.update(document, measurer)) [[unlikely]] return Status::OutOfMemory;
  // (the sheet as the layout took it: it keeps a page setup within its limits)
  const PageSetup& sheet = layout.page();

  pdf::Writer writer(allocator, out);
  Exporter exporter(allocator, measurer.fonts(), options);
  PagePainter painter(allocator, measurer);
  const uint32_t tree = writer.new_object(), resources = writer.new_object();
  List<uint32_t> pages(allocator);
  if (!pages.reserve(layout.page_count())) [[unlikely]] return Status::OutOfMemory;
  ByteBuffer content(allocator);
  for (uint32_t index = 0; index < layout.page_count(); ++index) {
    content.clear();
    PageSink sink(exporter, content, sheet, allocator);
    painter.paint(sink, document, layout, index, 0, 0, 0, layout.page_height(), PagePainter::Selection());
    if (const pdf::Status drawn = sink.finish(); drawn != pdf::Status::Ok) [[unlikely]] return status_of(drawn);
    const uint32_t page_object = writer.new_object(), content_object = writer.new_object();
    writer.stream_object(content_object, content.view(), true);
    writer.page(page_object, tree, Real{sheet.width, 20}, Real{sheet.height, 20}, resources, content_object);
    (void)pages.push_back(page_object);
    if (writer.status() != pdf::Status::Ok) [[unlikely]] return status_of(writer.status());
  }
  exporter.write_resources(writer, resources);
  writer.page_tree(tree, pages.view());
  const uint32_t root = writer.catalog(tree);
  const uint32_t info = writer.info(title, "Word Processor", "TheoryCraftOS");
  return status_of(writer.finish(root, info));
}

}  // namespace

Status export_pdf(const Document& document, FontMeasurer& measurer, const PageSetup& page, StringView title, ByteBuffer* out, const PdfExportOptions& options) {
  const Status status = export_into(document, measurer, page, title, out, options);
  if (status != Status::Ok) [[unlikely]] out->clear();
  return status;
}

}  // namespace wordprocessor
