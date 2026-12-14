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

#include "WordProcessor/Doc.hpp"

#include "Media/CompoundFile.hpp"
#include "Media/CompoundFileWriter.hpp"
#include "Media/Zip.hpp"
#include "Utility/ByteStream.hpp"
#include "Utility/String.hpp"
#include "WordProcessor/FormatCommon.hpp"

namespace wordprocessor {

namespace {

// --- shared ---------------------------------------------------------------------------------------------------------------------------

constexpr uint16_t kWordIdent = 0xA5EC;
constexpr uint16_t kNfib97 = 0x00C1;
constexpr uint32_t kTextStart = 0x800;     // where the writer puts the text in WordDocument
constexpr uint32_t kPageBytes = 512;       // a formatted disk page (FKP)
constexpr uint16_t kNoStyle = 0x0FFF;

// FibRgFcLcb97: the pairs this reader and writer use, by their index.
enum FcLcb : uint32_t {
  kStshfOrig = 0, kStshf = 1, kPlcfSed = 6, kPlcfBteChpx = 12, kPlcfBtePapx = 13, kSttbfFfn = 15, kDop = 31, kClx = 33, kPlfLst = 73, kPlfLfo = 74,
  kFcLcb97Count = 93,
};

// The sprms (single property modifiers) used here ([MS-DOC] 2.6).
enum Sprm : uint16_t {
  // character
  kCFSpec = 0x0855, kCSymbol = 0x6A09, kCIstd = 0x4A30, kCPlain = 0x2A33, kCFBold = 0x0835, kCFItalic = 0x0836, kCFStrike = 0x0837, kCFVanish = 0x083C,
  kCKul = 0x2A3E, kCIco = 0x2A42, kCHps = 0x4A43, kCFtcDefault = 0x4A3D, kCRgFtc0 = 0x4A4F, kCRgFtc1 = 0x4A50, kCRgFtc2 = 0x4A51, kCFDStrike = 0x2A53,
  kCCv = 0x6870,
  // paragraph
  kPJc80 = 0x2403, kPFPageBreakBefore = 0x2407, kPIlvl = 0x260A, kPIlfo = 0x460B, kPDxaLeft80 = 0x840F, kPNest80 = 0x4610, kPDxaLeft180 = 0x8411,
  kPDyaLine = 0x6412, kPDyaAfter = 0xA414, kPChgTabs = 0xC615, kPFTtp = 0x2417, kPHugePapx = 0x6646, kPFInnerTtp = 0x244C, kPDxaLeft = 0x845E,
  kPNest = 0x465F, kPDxaLeft1 = 0x8460, kPJc = 0x2461,
  // table
  kTDefTable10 = 0xD606, kTDefTable = 0xD608,
  // section
  kSXaPage = 0xB01F, kSYaPage = 0xB020, kSDxaLeft = 0xB021, kSDxaRight = 0xB022, kSDyaTop = 0x9023, kSDyaBottom = 0x9024,
};

// The size of the operand of the sprm at the start of `rest` (the bytes after the sprm's own two), or false if it runs past the end.
bool operand_size(uint16_t sprm, ConstByteView rest, uint64_t* size) {
  uint8_t first = 0;
  switch (sprm >> 13) {   // spra
    case 0:
    case 1: *size = 1; break;
    case 2:
    case 4:
    case 5: *size = 2; break;
    case 3: *size = 4; break;
    case 7: *size = 3; break;
    default:
      if (sprm == kTDefTable || sprm == kTDefTable10) {
        // A 16-bit count of what follows, plus one.
        uint8_t high = 0;
        if (!rest.try_get(0, &first) || !rest.try_get(1, &high)) [[unlikely]] return false;
        const uint32_t count = first | (uint32_t{high} << 8);
        *size = 2 + (count ? count - 1 : 0);
      } else if (sprm == kPChgTabs) {
        if (!rest.try_get(0, &first)) [[unlikely]] return false;
        if (first != 255) {
          *size = 1 + uint64_t{first};
        } else {
          // PChgTabsDelClose (a count, deleted positions and their close zones) and PChgTabsAdd (a count, positions, kinds).
          uint8_t deleted = 0, added = 0;
          if (!rest.try_get(1, &deleted) || !rest.try_get(2 + 4 * uint64_t{deleted}, &added)) [[unlikely]] return false;
          *size = 3 + 4 * uint64_t{deleted} + 3 * uint64_t{added};
        }
      } else {
        if (!rest.try_get(0, &first)) [[unlikely]] return false;
        *size = 1 + uint64_t{first};
      }
      break;
  }
  return *size <= rest.size();
}

// Calls f(sprm, operand) for every sprm of a grpprl, up to the first one that does not fit.
template <typename F>
void for_each_sprm(ConstByteView grpprl, F&& f) {
  uint64_t at = 0;
  while (grpprl.size() - at >= 2) {
    const uint16_t sprm = static_cast<uint16_t>(grpprl[at] | (grpprl[at + 1] << 8));
    const ConstByteView rest = grpprl.subview(at + 2);
    uint64_t size = 0;
    if (!operand_size(sprm, rest, &size)) [[unlikely]] return;
    f(sprm, rest.first(size));
    at += 2 + size;
  }
}

uint32_t le16_at(ConstByteView bytes, uint64_t at) {
  uint8_t low = 0, high = 0;
  if (!bytes.try_get(at, &low) || !bytes.try_get(at + 1, &high)) return 0;
  return low | (uint32_t{high} << 8);
}

// --- reading --------------------------------------------------------------------------------------------------------------------------

// Remembers whether an allocation failed, so a failed read can tell a damaged file from memory running out (as Presentation/Pptx.cpp).
class NotingAllocator final : public allocators::IAllocator {
 public:
  explicit NotingAllocator(allocators::IAllocator& inner) : inner_(inner) {}
  void* allocate(uint64_t size) override { return noted(inner_.allocate(size), size); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override { return noted(inner_.allocate_aligned(size, alignment), size); }
  void deallocate(void* pointer) override { inner_.deallocate(pointer); }
  bool failed() const { return failed_; }

 private:
  void* noted(void* pointer, uint64_t size) {
    failed_ |= pointer == nullptr && size != 0;
    return pointer;
  }
  allocators::IAllocator& inner_;
  bool failed_ = false;
};

// Code page 1252's 0x80..0x9F (the rest is Latin-1): the characters of compressed pieces.
constexpr uint16_t kCp1252[32] = {0x20AC, 0xFFFD, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0xFFFD, 0x017D, 0xFFFD,
                                  0xFFFD, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0xFFFD, 0x017E, 0x0178};

// The 16 colours of sprmCIco (0 is "auto").
constexpr uint32_t kIcoColors[17] = {0xFF000000, 0xFF000000, 0xFF0000FF, 0xFF00FFFF, 0xFF00FF00, 0xFFFF00FF, 0xFFFF0000, 0xFFFFFF00, 0xFFFFFFFF,
                                     0xFF000080, 0xFF008080, 0xFF008000, 0xFF800080, 0xFF800000, 0xFF808000, 0xFF808080, 0xFFC0C0C0};

// Character properties as far as the model and the reader need them.
struct CharProps {
  uint32_t color = 0xFF000000;
  uint16_t hps = 20;          // half points (Word's default: 10 pt)
  uint16_t ftc = 0;
  uint16_t symbol = 0;        // sprmCSymbol's character
  bool bold = false, italic = false, underline = false, strike = false, dstrike = false, hidden = false, special = false;
};

struct ParaProps {
  int32_t left = 0, first = 0, after = 0;
  int32_t line = 240;
  bool multiple = true;
  uint8_t jc = 0;
  uint8_t ilvl = 0;
  uint16_t ilfo = 0;
  bool page_break = false;
  bool row_end = false;       // sprmPFTtp: the mark ends a table row
};

// What a sprm toggle operand makes of a property: 0 off, 1 on, 0x80 as the style has it, 0x81 the opposite.
void toggle(bool* value, uint8_t operand, bool style) {
  if (operand <= 1) *value = operand == 1;
  else if (operand == 0x80) *value = style;
  else if (operand == 0x81) *value = !style;
}

// A run of text (file offsets [start, end) in WordDocument) and its grpprl: a CHPX, or a PAPX's istd and grpprl.
struct PropRun {
  uint32_t start = 0, end = 0;
  uint32_t offset = 0;        // of the grpprl in WordDocument
  uint16_t size = 0;
};

struct Piece {
  uint32_t cp_start = 0, cp_end = 0;
  uint32_t position = 0;      // of its first character in WordDocument
  bool compressed = false;
};

struct Style {
  uint8_t stk = 0;            // 1 paragraph, 2 character, 3 table, 4 numbering
  uint8_t state = 0;          // 0 not resolved, 1 resolving (a loop in the istdBase chain), 2 resolved
  uint16_t base = kNoStyle;
  uint32_t papx_offset = 0, papx_size = 0;   // the grpprl of its paragraph UPX (after the istd), in the table stream
  uint32_t chpx_offset = 0, chpx_size = 0;
  CharProps chp;
  ParaProps pap;
};

struct ListDef {
  int32_t lsid = 0;
  uint8_t nfc[9] = {};
  uint32_t papx_offset[9] = {}, papx_size[9] = {};
};

struct Override {
  int32_t lsid = 0;
  int16_t nfc[9] = {-1, -1, -1, -1, -1, -1, -1, -1, -1};    // an LFOLVL's own level format, or -1
  uint32_t papx_offset[9] = {}, papx_size[9] = {};
};

class Reader {
 public:
  Reader(NotingAllocator& scratch, ConstByteView data, Document* out)
      : scratch_(scratch), data_(data), out_(*out), word_(scratch), table_(scratch), extra_(scratch), pieces_(scratch), chpx_(scratch), papx_(scratch),
        styles_(scratch), fonts_(scratch), lists_(scratch), overrides_(scratch), fields_(scratch), pending_(scratch) {}

  Status run();

 private:
  // A place in the main document's text.
  struct Cursor {
    uint32_t piece = 0;
    uint32_t cp = 0;
  };

  Status load();
  bool read_stream(media::CompoundFile& file, StringView name, ByteBuffer* out, bool required);
  void read_pieces(uint32_t ccp_text, uint32_t fc_min, uint32_t fc_mac, ConstByteView clx);
  void read_bins(ConstByteView plc, bool paragraphs);
  void read_styles(uint64_t offset, ConstByteView stsh);
  void read_fonts(ConstByteView sttbf);
  void read_lists(ConstByteView plf_lst, uint64_t lvl_start, uint64_t lfo_offset, ConstByteView plf_lfo);
  static uint64_t read_level(ConstByteView table, uint64_t at, uint8_t* nfc, uint32_t* papx_offset, uint32_t* papx_size);
  void resolve(uint32_t istd, uint32_t depth);
  void apply_char(ConstByteView grpprl, CharProps* props, const CharProps& paragraph_style, uint32_t depth);
  void apply_char_style(uint32_t istd, CharProps* props, uint32_t depth);
  void apply_para(ConstByteView grpprl, ParaProps* props);
  bool next_char(Cursor* cursor, uint16_t* unit, uint32_t* fc) const;
  static const PropRun* find_run(const List<PropRun>& runs, uint32_t fc);
  ConstByteView grpprl_of(const PropRun& run) const { return word_.view().subview(run.offset, run.size); }
  ConstByteView table_bytes(uint32_t offset, uint32_t size) const { return table_.view().subview(offset, size); }
  void paragraph_props(uint32_t mark_fc, ParaProps* props, uint16_t* istd);
  ParagraphStyle paragraph_style(const ParaProps& props) const;
  TextStyle text_style(const CharProps& props) const;
  Status put(uint32_t code_point, const TextStyle& style);
  Status flush();
  Status end_paragraph(const ParaProps& props, const TextStyle& mark);
  Status read_text(uint32_t ccp_text);

  NotingAllocator& scratch_;
  ConstByteView data_;
  Document& out_;
  ByteBuffer word_, table_, extra_;   // WordDocument, the table stream, the Data stream (read when a sprmPHugePapx needs it)
  bool extra_loaded_ = false;
  bool in_huge_papx_ = false;
  media::CompoundFile* file_ = nullptr;
  List<Piece> pieces_;
  List<PropRun> chpx_, papx_;
  List<Style> styles_;
  List<FontFamily> fonts_;
  List<ListDef> lists_;
  List<Override> overrides_;
  List<bool> fields_;                 // the fields open: true while in their instructions
  uint32_t instructions_ = 0;         // how many of them are
  uint32_t fields_too_deep_ = 0;
  uint16_t default_ftc_ = 0;
  String pending_;
  TextStyle pending_style_;
  uint32_t high_surrogate_ = 0;
  bool break_before_ = false;
};

bool Reader::read_stream(media::CompoundFile& file, StringView name, ByteBuffer* out, bool required) {
  uint16_t units[32];
  uint64_t count = 0;
  for (char c : name) units[count++] = static_cast<uint8_t>(c);
  const media::CompoundEntry* entry = file.find(ArrayView<const uint16_t>(units).first(count));
  if (!entry) return !required;
  if (entry->size > kDocMaxStreamBytes) [[unlikely]] return false;
  return file.read_stream(*entry, kDocMaxStreamBytes, out);
}

// The piece table (CLX): the text is made of pieces, each at its own place in WordDocument, compressed (one cp1252 byte a character) or
// UTF-16LE. Property groups (Prc) before it are passed over.
void Reader::read_pieces(uint32_t ccp_text, uint32_t fc_min, uint32_t fc_mac, ConstByteView clx) {
  ByteReader in(clx);
  while (in.ok() && !in.at_end()) {
    const uint8_t kind = in.u8();
    if (kind == 1) {
      const uint16_t size = in.le16();
      in.skip(size);
      continue;
    }
    if (kind != 2) break;
    const uint32_t size = in.le32();
    const ConstByteView plc = in.take(size);
    if (!in.ok() || size < 4) [[unlikely]] break;
    const uint64_t count = (size - 4) / 12;
    if (count > kDocMaxPieces || !pieces_.reserve(count)) [[unlikely]] break;
    for (uint64_t i = 0; i < count; ++i) {
      ByteReader cps(plc.subview(i * 4, 8));
      Piece piece;
      piece.cp_start = cps.le32();
      piece.cp_end = cps.le32();
      ByteReader pcd(plc.subview((count + 1) * 4 + i * 8, 8));
      pcd.skip(2);
      const uint32_t fc = pcd.le32();
      piece.compressed = (fc & 0x40000000u) != 0;
      piece.position = piece.compressed ? (fc & 0x3FFFFFFFu) / 2 : fc & 0x3FFFFFFFu;
      if (piece.cp_end <= piece.cp_start || (pieces_.count() != 0 && piece.cp_start < pieces_[pieces_.count() - 1].cp_end)) continue;
      (void)pieces_.push_back(piece);
    }
    return;
  }
  if (pieces_.count() != 0) return;
  // No piece table: the text stands between fcMin and fcMac in one piece (two bytes a character if that is what the span holds).
  Piece piece;
  piece.cp_end = ccp_text;
  piece.position = fc_min;
  piece.compressed = fc_mac < fc_min || uint64_t{fc_mac} - fc_min < uint64_t{ccp_text} * 2;
  (void)pieces_.push_back(piece);
}

// A bin table (PlcBteChpx or PlcBtePapx): the pages of formatting, each a ChpxFkp or a PapxFkp of runs and their properties.
void Reader::read_bins(ConstByteView plc, bool paragraphs) {
  if (plc.size() < 4) return;
  List<PropRun>& runs = paragraphs ? papx_ : chpx_;
  const uint64_t count = (plc.size() - 4) / 8;
  for (uint64_t i = 0; i < count; ++i) {
    const uint32_t pn = (le16_at(plc, (count + 1) * 4 + i * 4) | (le16_at(plc, (count + 1) * 4 + i * 4 + 2) << 16)) & 0x3FFFFF;
    ConstByteView page;
    if (!word_.view().try_subview(uint64_t{pn} * kPageBytes, kPageBytes, &page)) [[unlikely]] continue;
    const uint32_t entries = page[kPageBytes - 1];
    const uint32_t each = paragraphs ? 13 : 1;   // BxPap (an offset and a PHE) or the offset alone
    if (4 * (entries + 1) + each * entries > kPageBytes - 1) [[unlikely]] continue;
    for (uint32_t k = 0; k < entries; ++k) {
      PropRun run;
      run.start = le16_at(page, 4 * k) | (le16_at(page, 4 * k + 2) << 16);
      run.end = le16_at(page, 4 * (k + 1)) | (le16_at(page, 4 * (k + 1) + 2) << 16);
      if (run.end <= run.start) [[unlikely]] continue;
      const uint32_t at = uint32_t{page[4 * (entries + 1) + each * k]} * 2;
      if (at != 0) {
        uint32_t size = 0, from = at + 1;
        if (at >= kPageBytes - 1) [[unlikely]] continue;
        if (!paragraphs) {
          size = page[at];
        } else if (page[at] != 0) {
          size = 2u * page[at] - 1;
        } else {
          if (at + 1 >= kPageBytes - 1) [[unlikely]] continue;
          size = 2u * page[at + 1];
          ++from;
        }
        if (from + size > kPageBytes - 1) [[unlikely]] continue;
        run.offset = pn * kPageBytes + from;
        run.size = static_cast<uint16_t>(size);
      }
      if (!runs.push_back(run)) [[unlikely]] return;
    }
  }
  // (pages come in the order of the text; a file that has them otherwise is put in order, so runs can be looked up)
  for (uint64_t i = 1; i < runs.count(); ++i) {
    if (runs[i - 1].start <= runs[i].start) continue;
    const PropRun moving = runs[i];
    uint64_t at = i;
    while (at > 0 && runs[at - 1].start > moving.start) {
      runs[at] = runs[at - 1];
      --at;
    }
    runs[at] = moving;
  }
}

// The style sheet (STSH): its header (STSHI) and one STD for each istd, each with its UPXs (a paragraph style's paragraph and character
// properties, a character style's character properties).
void Reader::read_styles(uint64_t table_start, ConstByteView stsh) {
  ByteReader in(stsh);
  const uint16_t header_size = in.le16();
  const ConstByteView header = in.take(header_size);
  if (!in.ok() || header_size < 4) return;
  const uint32_t count = le16_at(header, 0), base_size = le16_at(header, 2);
  if (header_size >= 18) default_ftc_ = static_cast<uint16_t>(le16_at(header, 12));
  if (base_size < 10 || !styles_.reserve(count < kDocMaxStyles ? count : kDocMaxStyles)) [[unlikely]] return;
  for (uint32_t istd = 0; istd < count && istd < kDocMaxStyles; ++istd) {
    const uint16_t size = in.le16();
    const uint64_t std_start = table_start + in.position();
    const ConstByteView std = in.take(size);
    if (!in.ok()) break;
    Style style;
    if (size >= base_size) {
      const uint32_t second = le16_at(std, 2), third = le16_at(std, 4);
      style.stk = static_cast<uint8_t>(second & 0xF);
      style.base = static_cast<uint16_t>(second >> 4);
      const uint32_t upx_count = third & 0xF;
      // The name (an Xstz: a count, the characters and a terminating zero), then the UPXs, each starting at an even offset.
      uint64_t at = base_size + 2 + 2 * uint64_t{le16_at(std, base_size)} + 2;
      for (uint32_t u = 0; u < upx_count && at + 2 <= std.size(); ++u) {
        const uint32_t upx_size = le16_at(std, at);
        at += 2;
        if (upx_size > std.size() - at) break;
        const uint32_t offset = static_cast<uint32_t>(std_start + at);
        // Which UPX is which depends on the kind: paragraph (PAPX, CHPX), character (CHPX), table (TAPX, PAPX, CHPX), numbering (PAPX).
        const bool papx = (style.stk == 1 && u == 0) || (style.stk == 3 && u == 1) || (style.stk == 4 && u == 0);
        const bool chpx = (style.stk == 1 && u == 1) || (style.stk == 2 && u == 0) || (style.stk == 3 && u == 2);
        if (papx && upx_size >= 2) {
          style.papx_offset = offset + 2;   // (after the istd)
          style.papx_size = upx_size - 2;
        } else if (chpx) {
          style.chpx_offset = offset;
          style.chpx_size = upx_size;
        }
        at += upx_size + (upx_size & 1);
      }
    }
    (void)styles_.push_back(style);
  }
}

// The font table (SttbfFfn): an FFN for each font, its name (UTF-16, zero-terminated) after 39 bytes of metrics.
void Reader::read_fonts(ConstByteView sttbf) {
  ByteReader in(sttbf);
  uint32_t count = in.le16();
  if (count == 0xFFFF) count = in.le16();   // (the extended form's marker)
  in.skip(2);
  if (count > kDocMaxStyles) count = kDocMaxStyles;
  for (uint32_t i = 0; i < count && in.ok(); ++i) {
    const uint8_t size = in.u8();
    const ConstByteView ffn = in.take(size);
    if (!in.ok()) break;
    String name(scratch_);
    for (uint64_t at = 39; at + 1 < ffn.size(); at += 2) {
      const uint32_t unit = le16_at(ffn, at);
      if (unit == 0) break;
      if (!append_code_point(&name, unit - 0xD800 < 0x800 ? 0xFFFD : unit)) [[unlikely]] return;
    }
    FontFamily family = family_for_font_name(name.view());
    if (family == FontFamily::Sans && !ffn.empty()) {
      // A name the families do not know: the font's own class says whether it has serifs or a fixed pitch.
      const uint32_t pitch = ffn[0] & 3, kind = (ffn[0] >> 4) & 7;
      family = kind == 3 || pitch == 1 ? FontFamily::Mono : kind == 1 ? FontFamily::Serif : FontFamily::Sans;
    }
    if (!fonts_.push_back(family)) [[unlikely]] return;
  }
}

// One LVL: its LVLF (the number format at offset 4, the sizes of its two grpprls at 24 and 25), the paragraph grpprl, the character grpprl
// and the number text (an Xst). Returns where the next one starts, or 0 if it does not fit.
uint64_t Reader::read_level(ConstByteView table, uint64_t at, uint8_t* nfc, uint32_t* papx_offset, uint32_t* papx_size) {
  ConstByteView lvlf;
  if (!table.try_subview(at, 28, &lvlf)) [[unlikely]] return 0;
  *nfc = lvlf[4];
  const uint32_t chpx = lvlf[24], papx = lvlf[25];
  const uint64_t text = at + 28 + papx + chpx;
  if (text + 2 > table.size()) [[unlikely]] return 0;
  *papx_offset = static_cast<uint32_t>(at + 28);
  *papx_size = papx;
  const uint64_t end = text + 2 + 2 * uint64_t{le16_at(table, text)};
  return end <= table.size() ? end : 0;
}

// The list table (PlfLst: an LSTF for each list, then the lists' levels one after the other) and the overrides (PlfLfo: an LFO for each,
// then each one's LFOData, whose LFOLVLs may bring a level format of their own).
void Reader::read_lists(ConstByteView plf_lst, uint64_t lvl_start, uint64_t lfo_offset, ConstByteView plf_lfo) {
  const ConstByteView table = table_.view();
  if (plf_lst.size() >= 2) {
    uint32_t count = le16_at(plf_lst, 0);
    if (count > 0x7FFF || count > kDocMaxLists) count = 0;
    uint64_t at = lvl_start;
    if (!lists_.reserve(count)) [[unlikely]] return;
    for (uint32_t i = 0; i < count && 2 + 28 * (uint64_t{i} + 1) <= plf_lst.size(); ++i) {
      const ConstByteView lstf = plf_lst.subview(2 + 28 * uint64_t{i}, 28);
      ListDef list;
      list.lsid = static_cast<int32_t>(le16_at(lstf, 0) | (le16_at(lstf, 2) << 16));
      const uint32_t levels = (lstf[26] & 1) ? 1 : 9;   // fSimpleList
      for (uint32_t l = 0; l < levels && at != 0; ++l) at = read_level(table, at, &list.nfc[l], &list.papx_offset[l], &list.papx_size[l]);
      for (uint32_t l = levels; l < 9; ++l) list.nfc[l] = list.nfc[0];
      (void)lists_.push_back(list);
    }
  }
  if (plf_lfo.size() < 4) return;
  uint32_t count = le16_at(plf_lfo, 0) | (le16_at(plf_lfo, 2) << 16);
  if (count > kDocMaxLists || 4 + 16 * uint64_t{count} > plf_lfo.size()) count = 0;
  if (!overrides_.reserve(count)) [[unlikely]] return;
  uint64_t at = lfo_offset + 4 + 16 * uint64_t{count};
  for (uint32_t i = 0; i < count; ++i) {
    const ConstByteView lfo = plf_lfo.subview(4 + 16 * uint64_t{i}, 16);
    Override entry;
    entry.lsid = static_cast<int32_t>(le16_at(lfo, 0) | (le16_at(lfo, 2) << 16));
    const uint32_t levels = lfo[12];
    // LFOData: a CP (unused), then the LFOLVLs: a start number, then the level (4 bits), fStartAt and fFormatting.
    if (at != 0) at = at + 4 <= table.size() ? at + 4 : 0;
    for (uint32_t l = 0; l < levels && at != 0; ++l) {
      if (at + 8 > table.size()) {
        at = 0;
        break;
      }
      const uint32_t flags = table[at + 4];
      at += 8;
      if (flags & 0x20) {
        uint8_t nfc = 0;
        uint32_t offset = 0, size = 0;
        at = read_level(table, at, &nfc, &offset, &size);
        const uint32_t level = flags & 0xF;
        if (at != 0 && level < 9) {
          entry.nfc[level] = nfc;
          entry.papx_offset[level] = offset;
          entry.papx_size[level] = size;
        }
      }
    }
    (void)overrides_.push_back(entry);
  }
}

// A style's properties: its base style's with its own UPXs applied.
void Reader::resolve(uint32_t istd, uint32_t depth) {
  Style& style = styles_[istd];
  if (style.state == 2) return;
  style.state = 1;
  CharProps chp;
  chp.ftc = default_ftc_;
  ParaProps pap;
  if (style.base < styles_.count() && depth < 32 && styles_[style.base].state != 1) {
    resolve(style.base, depth + 1);
    chp = styles_[style.base].chp;
    pap = styles_[style.base].pap;
  }
  apply_para(table_bytes(style.papx_offset, style.papx_size), &pap);
  const CharProps base = chp;
  apply_char(table_bytes(style.chpx_offset, style.chpx_size), &chp, base, depth + 1);
  style.chp = chp;
  style.pap = pap;
  style.state = 2;
}

void Reader::apply_char_style(uint32_t istd, CharProps* props, uint32_t depth) {
  if (istd >= styles_.count() || depth > 32 || styles_[istd].stk != 2) return;
  const Style& style = styles_[istd];
  if (style.base != kNoStyle) apply_char_style(style.base, props, depth + 1);
  const CharProps base = *props;
  apply_char(table_bytes(style.chpx_offset, style.chpx_size), props, base, depth + 1);
}

void Reader::apply_char(ConstByteView grpprl, CharProps* props, const CharProps& paragraph_style, uint32_t depth) {
  CharProps style = paragraph_style;   // what the toggles are relative to: the paragraph style with the character style
  for_each_sprm(grpprl, [&](uint16_t sprm, ConstByteView operand) {
    const uint8_t byte = operand.empty() ? 0 : operand[0];
    const uint32_t word = le16_at(operand, 0);
    switch (sprm) {
      case kCIstd:
        *props = paragraph_style;
        apply_char_style(word, props, depth + 1);
        style = *props;
        break;
      case kCPlain: *props = paragraph_style; break;
      case kCFBold: toggle(&props->bold, byte, style.bold); break;
      case kCFItalic: toggle(&props->italic, byte, style.italic); break;
      case kCFStrike: toggle(&props->strike, byte, style.strike); break;
      case kCFDStrike: toggle(&props->dstrike, byte, style.dstrike); break;
      case kCFVanish: toggle(&props->hidden, byte, style.hidden); break;
      case kCFSpec: props->special = byte != 0; break;
      case kCKul: props->underline = byte != 0; break;
      case kCHps: props->hps = static_cast<uint16_t>(word); break;
      case kCRgFtc0:
      case kCFtcDefault: props->ftc = static_cast<uint16_t>(word); break;
      case kCIco: props->color = kIcoColors[byte <= 16 ? byte : 0]; break;
      case kCCv:
        // COLORREF: red, green, blue, and 0xFF for "auto".
        props->color = operand[3] == 0xFF ? 0xFF000000u : 0xFF000000u | (uint32_t{operand[0]} << 16) | (uint32_t{operand[1]} << 8) | operand[2];
        break;
      case kCSymbol: props->symbol = static_cast<uint16_t>(le16_at(operand, 2)); break;
      default: break;
    }
  });
}

void Reader::apply_para(ConstByteView grpprl, ParaProps* props) {
  for_each_sprm(grpprl, [&](uint16_t sprm, ConstByteView operand) {
    const uint8_t byte = operand.empty() ? 0 : operand[0];
    const int32_t value = static_cast<int16_t>(le16_at(operand, 0));
    switch (sprm) {
      case kPJc80:
      case kPJc: props->jc = byte; break;
      case kPDxaLeft80:
      case kPDxaLeft: props->left = value; break;
      case kPNest80:
      case kPNest: props->left += value; break;
      case kPDxaLeft180:
      case kPDxaLeft1: props->first = value; break;
      case kPDyaLine:
        props->line = value;
        props->multiple = le16_at(operand, 2) != 0;
        break;
      case kPDyaAfter: props->after = static_cast<int32_t>(le16_at(operand, 0)); break;
      case kPFPageBreakBefore: props->page_break = byte != 0; break;
      case kPIlvl: props->ilvl = byte; break;
      case kPIlfo: props->ilfo = static_cast<uint16_t>(le16_at(operand, 0)); break;
      case kPFTtp:
      case kPFInnerTtp: props->row_end = byte != 0; break;
      case kPHugePapx: {
        // The PAPX is too large for its page: it is in the Data stream (a 16-bit size, then the grpprl). One found there is not followed
        // into the Data stream again.
        if (in_huge_papx_) break;
        if (!extra_loaded_ && file_) {
          extra_loaded_ = true;
          (void)read_stream(*file_, "Data", &extra_, false);
        }
        const uint32_t at = le16_at(operand, 0) | (le16_at(operand, 2) << 16);
        ConstByteView huge;
        if (extra_.view().try_subview(uint64_t{at} + 2, le16_at(extra_.view(), at), &huge)) {
          in_huge_papx_ = true;
          apply_para(huge, props);
          in_huge_papx_ = false;
        }
        break;
      }
      default: break;
    }
  });
}

bool Reader::next_char(Cursor* cursor, uint16_t* unit, uint32_t* fc) const {
  while (cursor->piece < pieces_.count() && cursor->cp >= pieces_[cursor->piece].cp_end) ++cursor->piece;
  if (cursor->piece >= pieces_.count()) return false;
  const Piece& piece = pieces_[cursor->piece];
  if (cursor->cp < piece.cp_start) cursor->cp = piece.cp_start;
  const uint64_t index = cursor->cp - piece.cp_start;
  const uint64_t at = piece.position + (piece.compressed ? index : index * 2);
  const ConstByteView word = word_.view();
  if (piece.compressed) {
    uint8_t byte = 0;
    if (!word.try_get(at, &byte)) [[unlikely]] return false;
    *unit = byte - 0x80u < 32u ? kCp1252[byte - 0x80] : byte;
  } else {
    if (at + 2 > word.size()) [[unlikely]] return false;
    *unit = static_cast<uint16_t>(le16_at(word, at));
  }
  *fc = static_cast<uint32_t>(at);
  ++cursor->cp;
  return true;
}

const PropRun* Reader::find_run(const List<PropRun>& runs, uint32_t fc) {
  uint64_t low = 0, high = runs.count();
  while (low < high) {
    const uint64_t middle = low + (high - low) / 2;
    if (runs[middle].start <= fc) low = middle + 1;
    else high = middle;
  }
  if (low == 0) return nullptr;
  const PropRun& run = runs[low - 1];
  return fc < run.end ? &run : nullptr;
}

// A paragraph's properties: its style's, the list level's paragraph properties, then its own PAPX.
void Reader::paragraph_props(uint32_t mark_fc, ParaProps* props, uint16_t* istd) {
  const PropRun* run = find_run(papx_, mark_fc);
  ConstByteView grpprl;
  *istd = 0;
  if (run && run->size >= 2) {
    const ConstByteView papx = grpprl_of(*run);
    *istd = static_cast<uint16_t>(le16_at(papx, 0));
    grpprl = papx.subview(2);
  }
  ParaProps style;
  if (*istd < styles_.count()) {
    resolve(*istd, 0);
    style = styles_[*istd].pap;
  }
  *props = style;
  apply_para(grpprl, props);
  if (props->ilfo == 0 || props->ilfo > overrides_.count() || props->ilvl >= 9) return;
  const Override& entry = overrides_[props->ilfo - 1u];
  ConstByteView level;
  if (entry.nfc[props->ilvl] >= 0) {
    level = table_bytes(entry.papx_offset[props->ilvl], entry.papx_size[props->ilvl]);
  } else {
    for (const ListDef& list : lists_.view())
      if (list.lsid == entry.lsid) level = table_bytes(list.papx_offset[props->ilvl], list.papx_size[props->ilvl]);
  }
  if (level.empty()) return;
  const uint16_t ilfo = props->ilfo;
  const uint8_t ilvl = props->ilvl;
  *props = style;
  apply_para(level, props);
  apply_para(grpprl, props);
  props->ilfo = ilfo;
  props->ilvl = ilvl;
}

ParagraphStyle Reader::paragraph_style(const ParaProps& props) const {
  ParagraphStyle style;
  constexpr Alignment alignments[10] = {Alignment::Left,    Alignment::Center,  Alignment::Right,   Alignment::Justify, Alignment::Justify,
                                        Alignment::Justify, Alignment::Left,    Alignment::Justify, Alignment::Justify, Alignment::Justify};
  style.alignment = alignments[props.jc < 10 ? props.jc : 0];
  // The list kind: the override's (or its list's) level format: 23 is a bullet, 255 shows nothing.
  ListKind list = ListKind::None;
  if (props.ilfo != 0 && props.ilfo <= overrides_.count() && props.ilvl < 9) {
    const Override& entry = overrides_[props.ilfo - 1u];
    int32_t nfc = entry.nfc[props.ilvl];
    for (const ListDef& definition : lists_.view())
      if (nfc < 0 && definition.lsid == entry.lsid) nfc = definition.nfc[props.ilvl];
    if (nfc >= 0) list = nfc == 23 ? ListKind::Bullet : nfc == 255 ? ListKind::None : ListKind::Number;
  }
  style.list = list;
  int32_t left = props.left, first = props.first;
  if (list != ListKind::None && first < 0) {
    // The number hangs in front of the text; the model keeps where the number stands.
    left += first;
    first = 0;
  }
  const int32_t limit = ParagraphStyle::kMaxIndent;
  style.left_indent = static_cast<uint16_t>(left < 0 ? 0 : left > limit ? limit : left);
  style.first_indent = static_cast<int16_t>(first < -limit ? -limit : first > limit ? limit : first);
  if (props.multiple && props.line > 0) {
    const int32_t percent = (props.line * 100 + 120) / 240;   // (rounded: what the writer wrote as 240 * percent / 100 comes back)
    style.line_spacing = static_cast<uint16_t>(percent < ParagraphStyle::kMinLineSpacing ? ParagraphStyle::kMinLineSpacing
                                               : percent > ParagraphStyle::kMaxLineSpacing ? ParagraphStyle::kMaxLineSpacing : percent);
  }
  style.space_after = static_cast<uint16_t>(props.after < 0 ? 0 : props.after > ParagraphStyle::kMaxSpace ? ParagraphStyle::kMaxSpace : props.after);
  style.page_break_before = props.page_break;
  return style;
}

TextStyle Reader::text_style(const CharProps& props) const {
  TextStyle style;
  style.family = props.ftc < fonts_.count() ? fonts_[props.ftc] : FontFamily::Sans;
  style.size = static_cast<uint16_t>(props.hps < TextStyle::kMinSize ? TextStyle::kMinSize : props.hps > TextStyle::kMaxSize ? TextStyle::kMaxSize : props.hps);
  style.color = props.color | 0xFF000000u;
  style.flags = static_cast<uint8_t>((props.bold ? TextStyle::kBold : 0) | (props.italic ? TextStyle::kItalic : 0) | (props.underline ? TextStyle::kUnderline : 0) |
                                     (props.strike || props.dstrike ? TextStyle::kStrike : 0));
  return style;
}

Status Reader::flush() {
  if (pending_.empty()) return Status::Ok;
  const Status status = out_.append_text(pending_.view(), pending_style_);
  pending_.clear();
  return status;
}

Status Reader::put(uint32_t code_point, const TextStyle& style) {
  if (!pending_.empty() && !(pending_style_ == style)) {
    const Status flushed = flush();
    if (flushed != Status::Ok) [[unlikely]] return flushed;
  }
  pending_style_ = style;
  return append_code_point(&pending_, code_point) ? Status::Ok : Status::OutOfMemory;
}

Status Reader::end_paragraph(const ParaProps& props, const TextStyle& mark) {
  const Status flushed = flush();
  if (flushed != Status::Ok) [[unlikely]] return flushed;
  ParagraphStyle style = paragraph_style(props);
  style.page_break_before |= break_before_;
  break_before_ = false;
  out_.set_last_paragraph_style(style);
  out_.set_last_empty_style(mark);
  return out_.append_paragraph(mark, ParagraphStyle());
}

Status Reader::read_text(uint32_t ccp_text) {
  // (pieces may not overlap; a file whose pieces would have the same bytes read over and over is read no further than the stream is long)
  if (ccp_text > word_.size()) ccp_text = static_cast<uint32_t>(word_.size());
  Cursor cursor;
  while (cursor.cp < ccp_text) {
    // Where the paragraph ends: its mark has its properties.
    Cursor ahead = cursor;
    uint16_t unit = 0;
    uint32_t fc = 0, mark_fc = 0;
    bool any = false;
    while (ahead.cp < ccp_text && next_char(&ahead, &unit, &fc)) {
      mark_fc = fc;
      any = true;
      if (unit == 0x0D || unit == 0x07) break;
    }
    if (!any) break;
    ParaProps props;
    uint16_t istd = 0;
    paragraph_props(mark_fc, &props, &istd);
    CharProps paragraph_chp;
    paragraph_chp.ftc = default_ftc_;
    if (istd < styles_.count()) paragraph_chp = styles_[istd].chp;   // (resolved by paragraph_props)

    const PropRun* last_run = nullptr;
    bool have_props = false;
    CharProps chp;
    TextStyle style;
    while (cursor.cp < ahead.cp && next_char(&cursor, &unit, &fc)) {
      const PropRun* run = find_run(chpx_, fc);
      if (!have_props || run != last_run) {
        chp = paragraph_chp;
        if (run) apply_char(grpprl_of(*run), &chp, paragraph_chp, 0);
        style = text_style(chp);
        last_run = run;
        have_props = true;
      }
      Status status = Status::Ok;
      if (unit == 0x0D || unit == 0x07) {
        // A paragraph mark, a table cell's end, or a row's end (which has no text of its own).
        if (unit == 0x07 && props.row_end && pending_.empty() && out_.paragraph(out_.paragraph_count() - 1).size() == 0) continue;
        high_surrogate_ = 0;
        status = end_paragraph(props, style);
      } else if (unit == 0x13) {
        // A field: its instructions (up to 0x14) are not shown, its result (up to 0x15) is.
        if (fields_.count() >= 256 || !fields_.push_back(true)) ++fields_too_deep_;
        else ++instructions_;
      } else if (unit == 0x14) {
        if (fields_too_deep_ == 0 && fields_.count() != 0 && fields_[fields_.count() - 1]) {
          fields_[fields_.count() - 1] = false;
          --instructions_;
        }
      } else if (unit == 0x15) {
        if (fields_too_deep_ != 0) {
          --fields_too_deep_;
        } else if (fields_.count() != 0) {
          instructions_ -= fields_[fields_.count() - 1] ? 1 : 0;
          (void)fields_.remove_at(fields_.count() - 1);
        }
      } else if (unit == 0x0C) {
        // A page (or section) break: what follows starts a page.
        const Status flushed = flush();
        if (flushed != Status::Ok) [[unlikely]] return flushed;
        if (out_.paragraph(out_.paragraph_count() - 1).size() != 0) {
          ParaProps continued = props;
          status = end_paragraph(continued, style);
        }
        break_before_ = true;
      } else if (instructions_ != 0 || fields_too_deep_ != 0 || chp.hidden) {
        // (hidden text and field instructions)
      } else if (chp.special) {
        // Pictures (0x01), drawn objects (0x08), footnote and comment references: nothing to show; a symbol (0x28) is its character.
        if (unit == 0x28 && chp.symbol != 0) status = put(chp.symbol, style);
      } else if (unit < 0x20) {
        constexpr uint32_t controls[32] = {0, 0, 0, 0, 0, 0, 0, 0, 0, '\t', 0, kLineBreakCodePoint, 0, 0, 0, 0,
                                           0, 0, 0, 0, 0, 0, 0, 0, 0, 0,    0, 0,                   0, 0, 0x2011, 0x00AD};
        if (controls[unit] != 0) status = put(controls[unit], style);
      } else if (unit - 0xD800u < 0x400u) {
        high_surrogate_ = unit;
      } else if (unit - 0xDC00u < 0x400u) {
        status = put(high_surrogate_ ? 0x10000 + ((high_surrogate_ - 0xD800) << 10) + (unit - 0xDC00u) : 0xFFFD, style);
        high_surrogate_ = 0;
      } else {
        status = put(unit, style);
      }
      if (status != Status::Ok) [[unlikely]] return status;
    }
    if (cursor.cp < ahead.cp) break;   // (the text ran out inside a piece: what was read is kept)
  }
  return flush();
}

Status Reader::load() {
  media::MemoryZipSource source(data_);
  media::CompoundFile file(scratch_, source);
  auto damaged = [&] { return scratch_.failed() ? Status::OutOfMemory : Status::InvalidData; };
  if (!file.open() || !read_stream(file, "WordDocument", &word_, true)) return damaged();
  file_ = &file;

  // The FIB: FibBase, then csw 16-bit words (FibRgW97), cslw 32-bit ones (FibRgLw97), cbRgFcLcb pairs of an offset and a size (FibRgFcLcb97
  // and what later versions add after it), cswNew words. Word 6 and 95 (nFib up to 105) have a FIB of another shape and single-byte sprms.
  const ConstByteView word = word_.view();
  ByteReader fib(word);
  const uint16_t ident = fib.le16(), nfib = fib.le16();
  fib.skip(6);
  const uint16_t flags = fib.le16();
  fib.skip(12);
  const uint32_t fc_min = fib.le32(), fc_mac = fib.le32();
  const uint16_t csw = fib.le16();
  fib.skip(2 * uint64_t{csw});
  const uint16_t cslw = fib.le16();
  const ConstByteView lw = fib.take(4 * uint64_t{cslw});
  const uint16_t pairs = fib.le16();
  const ConstByteView fc_lcb = fib.take(8 * uint64_t{pairs});
  if (!fib.ok() || ident != kWordIdent || nfib < 0xC0 || cslw < 4) return Status::InvalidData;
  if (flags & 0x0100) return Status::InvalidData;   // fEncrypted: the text cannot be read without the password
  if (!read_stream(file, (flags & 0x0200) ? "1Table" : "0Table", &table_, true)) return damaged();
  const uint32_t ccp_text = le16_at(lw, 12) | (le16_at(lw, 14) << 16);
  // The structure of the table stream that pair `index` places (empty if it lies outside), and where it starts.
  auto part = [&](uint32_t index, uint64_t* offset = nullptr) {
    ConstByteView view;
    if (index >= pairs) return view;
    const uint32_t fc = le16_at(fc_lcb, 8 * index) | (le16_at(fc_lcb, 8 * index + 2) << 16);
    const uint32_t lcb = le16_at(fc_lcb, 8 * index + 4) | (le16_at(fc_lcb, 8 * index + 6) << 16);
    if (!table_.view().try_subview(fc, lcb, &view)) return ConstByteView();
    if (offset) *offset = fc;
    return view;
  };

  uint64_t stsh_offset = 0, lst_offset = 0, lfo_offset = 0;
  const ConstByteView stsh = part(kStshf, &stsh_offset);
  read_styles(stsh_offset, stsh);
  read_fonts(part(kSttbfFfn));
  const ConstByteView plf_lst = part(kPlfLst, &lst_offset);
  const ConstByteView plf_lfo = part(kPlfLfo, &lfo_offset);
  read_lists(plf_lst, plf_lst.empty() ? 0 : lst_offset + plf_lst.size(), lfo_offset, plf_lfo);
  read_pieces(ccp_text, fc_min, fc_mac, part(kClx));
  read_bins(part(kPlcfBteChpx), false);
  read_bins(part(kPlcfBtePapx), true);
  if (scratch_.failed()) [[unlikely]] return Status::OutOfMemory;
  const Status status = read_text(ccp_text);
  file_ = nullptr;
  return status;
}

Status Reader::run() {
  Status status = out_.reset();
  if (status != Status::Ok) [[unlikely]] return status;
  status = load();
  if (status == Status::Ok && scratch_.failed()) [[unlikely]] status = Status::OutOfMemory;
  if (status != Status::Ok) return status;
  out_.drop_empty_last_paragraph();
  return Status::Ok;
}

// --- writing --------------------------------------------------------------------------------------------------------------------------

// The fonts of the font table, one for each family (the index is the family's): their FFN's first byte (pitch, TrueType, family class) and
// PANOSE numbers.
struct FontEntry {
  uint8_t ffid;
  uint8_t panose[10];
};
constexpr FontEntry kFonts[3] = {
    {0x26, {0x02, 0x0B, 0x06, 0x04, 0x02, 0x02, 0x02, 0x02, 0x02, 0x04}},   // Arial: variable pitch, swiss
    {0x16, {0x02, 0x02, 0x06, 0x03, 0x05, 0x04, 0x05, 0x02, 0x03, 0x04}},   // Times New Roman: variable pitch, roman
    {0x35, {0x02, 0x07, 0x03, 0x09, 0x02, 0x02, 0x05, 0x02, 0x04, 0x04}},   // Courier New: fixed pitch, modern
};

// Word's class id {00020906-0000-0000-C000-000000000046}, as the root storage and the CompObj stream store it.
constexpr uint8_t kWordClassId[16] = {0x06, 0x09, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46};

constexpr uint32_t kMaxOverrides = 0x07FE;   // the largest ilfo

// A run of text whose properties are a grpprl in a pool.
struct WriteRun {
  uint32_t end = 0;           // file offset in WordDocument after its last character
  uint32_t offset = 0, size = 0;   // of the grpprl in the pool
};

class Writer {
 public:
  Writer(const Document& document, bool is_template)
      : document_(document), template_(is_template), allocator_(document.allocator()), word_(allocator_), table_(allocator_), pool_(allocator_),
        chpx_(allocator_), papx_(allocator_), chpx_pages_(allocator_), papx_pages_(allocator_), paragraph_lfo_(allocator_), list_kinds_(allocator_) {}

  Status run(ByteBuffer* out);

 private:
  struct Page {
    uint32_t first_fc;
    uint32_t pn;
  };

  bool sprm(uint16_t code, int32_t value);
  bool add_run(List<WriteRun>& runs, uint32_t end, uint64_t start_of_grpprl, bool join);
  bool character_grpprl(const TextStyle& style);
  bool paragraph_grpprl(const ParagraphStyle& style, uint32_t lfo);
  bool write_pages(const List<WriteRun>& runs, bool paragraphs, List<Page>* pages);
  bool write_styles();
  bool write_fonts();
  bool write_lists();
  [[nodiscard]] bool assign_lists();

  const Document& document_;
  bool template_;
  allocators::IAllocator& allocator_;
  ByteBuffer word_, table_, pool_;
  List<WriteRun> chpx_, papx_;
  List<Page> chpx_pages_, papx_pages_;
  List<uint16_t> paragraph_lfo_;      // per paragraph: its LFO (1-based) or 0
  List<uint8_t> list_kinds_;          // per list (and its LFO): 1 bullet, 2 numbered
  uint32_t fc_lcb_[kFcLcb97Count][2] = {};
};

bool Writer::sprm(uint16_t code, int32_t value) {
  bool ok = pool_.put16(code);
  switch (code >> 13) {
    case 0:
    case 1: ok = ok && pool_.put8(static_cast<uint8_t>(value)); break;
    case 3: ok = ok && pool_.put32(static_cast<uint32_t>(value)); break;
    default: ok = ok && pool_.put16(static_cast<uint32_t>(value) & 0xFFFF); break;
  }
  return ok;
}

// Ends a run at `end` with the grpprl the pool holds from `start` on. A run of characters with the same grpprl as the one before it joins
// it; paragraphs do not join (readers take a PAPX run's end for a paragraph's).
bool Writer::add_run(List<WriteRun>& runs, uint32_t end, uint64_t start, bool join) {
  const uint32_t size = static_cast<uint32_t>(pool_.size() - start);
  if (join && runs.count() != 0) {
    WriteRun& last = runs[runs.count() - 1];
    if (last.size == size && pool_.view().subview(last.offset, size).equals(pool_.view().subview(start, size))) {
      last.end = end;
      pool_.truncate(start);
      return true;
    }
  }
  return runs.push_back(WriteRun{end, static_cast<uint32_t>(start), size});
}

bool Writer::character_grpprl(const TextStyle& style) {
  const int32_t font = static_cast<int32_t>(style.family) % 3;
  bool ok = sprm(kCRgFtc0, font) && sprm(kCRgFtc1, font) && sprm(kCRgFtc2, font) && sprm(kCHps, style.size);
  if (style.bold()) ok = ok && sprm(kCFBold, 1);
  if (style.italic()) ok = ok && sprm(kCFItalic, 1);
  if (style.underline()) ok = ok && sprm(kCKul, 1);
  if (style.strike()) ok = ok && sprm(kCFStrike, 1);
  if ((style.color & 0xFFFFFF) != 0) {
    // The nearest of the 16 colours first, for readers that know only those (AbiWord), then the colour itself (COLORREF: red, green,
    // blue, 0), which Word and LibreOffice take.
    uint32_t nearest = 1, best = UINT32_MAX;
    for (uint32_t ico = 1; ico <= 16; ++ico) {
      const int32_t dr = static_cast<int32_t>((style.color >> 16) & 0xFF) - static_cast<int32_t>((kIcoColors[ico] >> 16) & 0xFF);
      const int32_t dg = static_cast<int32_t>((style.color >> 8) & 0xFF) - static_cast<int32_t>((kIcoColors[ico] >> 8) & 0xFF);
      const int32_t db = static_cast<int32_t>(style.color & 0xFF) - static_cast<int32_t>(kIcoColors[ico] & 0xFF);
      const uint32_t distance = static_cast<uint32_t>(dr * dr + dg * dg + db * db);
      nearest = distance < best ? ico : nearest;
      best = distance < best ? distance : best;
    }
    const uint32_t color = ((style.color >> 16) & 0xFF) | (style.color & 0xFF00) | ((style.color & 0xFF) << 16);
    ok = ok && sprm(kCIco, static_cast<int32_t>(nearest)) && sprm(kCCv, static_cast<int32_t>(color));
  }
  return ok;
}

bool Writer::paragraph_grpprl(const ParagraphStyle& style, uint32_t lfo) {
  bool ok = pool_.put16(0);   // istd: Normal
  if (style.alignment != Alignment::Left) {
    const int32_t jc = static_cast<int32_t>(style.alignment);
    ok = ok && sprm(kPJc80, jc) && sprm(kPJc, jc);
  }
  const bool listed = style.list != ListKind::None;
  // (a list item's number hangs a quarter inch before its text, as write_rtf writes it)
  const int32_t left = style.left_indent + (listed ? kListHang : 0), first = listed ? -int32_t{kListHang} : style.first_indent;
  if (left != 0) ok = ok && sprm(kPDxaLeft80, left) && sprm(kPDxaLeft, left);
  if (first != 0) ok = ok && sprm(kPDxaLeft180, first) && sprm(kPDxaLeft1, first);
  if (style.line_spacing != 100) ok = ok && sprm(kPDyaLine, static_cast<int32_t>((uint32_t{style.line_spacing} * 240 / 100) | (1u << 16)));
  if (style.space_after != 0) ok = ok && sprm(kPDyaAfter, style.space_after);
  if (style.page_break_before) ok = ok && sprm(kPFPageBreakBefore, 1);
  if (listed && lfo != 0) {
    const uint32_t level = style.left_indent / ParagraphStyle::kIndentStep;
    ok = ok && sprm(kPIlvl, static_cast<int32_t>(level < 8 ? level : 8)) && sprm(kPIlfo, static_cast<int32_t>(lfo));
  }
  return ok;
}

// Writes the runs into formatted disk pages (ChpxFkp or PapxFkp) at the end of WordDocument (which is at a page boundary): the runs' end
// offsets from the front, their grpprls from the back, the same grpprl kept once a page.
bool Writer::write_pages(const List<WriteRun>& runs, bool paragraphs, List<Page>* pages) {
  const uint32_t each = paragraphs ? 13 : 1;
  uint64_t i = 0;
  uint32_t start_fc = kTextStart;
  while (i < runs.count()) {
    uint8_t page[kPageBytes] = {};
    uint8_t offsets[128];
    uint64_t first = i;
    uint32_t count = 0, top = kPageBytes - 1;
    while (i < runs.count() && count < 120) {
      const WriteRun& run = runs[i];
      const ConstByteView grpprl = pool_.view().subview(run.offset, run.size);
      // The stored form: a CHPX is a size byte and the grpprl; a PAPX a count of words (2*cb-1 bytes follow) or, for an even size, a zero
      // and the count of words (2*cb bytes).
      const uint32_t stored = paragraphs ? (run.size & 1 ? 1 + run.size : 2 + run.size) : 1 + run.size;
      uint32_t at = 0;
      for (uint64_t k = first; k < i && at == 0; ++k) {
        const WriteRun& other = runs[k];
        if (other.size == run.size && pool_.view().subview(other.offset, other.size).equals(grpprl)) at = offsets[k - first] * 2u;
      }
      const uint32_t front = 4 * (count + 2) + each * (count + 1);
      if (at == 0) {
        const uint32_t placed = (top - stored) & ~1u;
        if (stored > top || placed < front) break;
        at = placed;
        ByteWriter writer(ByteView(page).subview(at, stored));
        if (paragraphs) {
          if (run.size & 1) {
            writer.u8(static_cast<uint8_t>((run.size + 1) / 2));
          } else {
            writer.u8(0);
            writer.u8(static_cast<uint8_t>(run.size / 2));
          }
        } else {
          writer.u8(static_cast<uint8_t>(run.size));
        }
        writer.bytes(grpprl);
        top = at;
      } else if (front > top) {
        break;
      }
      offsets[count] = static_cast<uint8_t>(at / 2);
      ++count;
      ++i;
    }
    ByteWriter front(ByteView(page).first(kPageBytes - 1));
    front.le32(start_fc);
    for (uint32_t k = 0; k < count; ++k) front.le32(runs[first + k].end);
    for (uint32_t k = 0; k < count; ++k) {
      front.u8(offsets[k]);
      if (paragraphs) front.zeros(12);   // (the PHE: no layout information)
    }
    page[kPageBytes - 1] = static_cast<uint8_t>(count);
    if (!pages->push_back(Page{start_fc, static_cast<uint32_t>(word_.size() / kPageBytes)}) || !word_.append(ConstByteView(page))) [[unlikely]] return false;
    start_fc = runs[first + count - 1].end;
  }
  return true;
}

// The style sheet: its header (STSHI) and the styles Word has at fixed places: Normal (0), Default Paragraph Font (10), Table Normal (11),
// No List (12); 1 to 9 (the headings) and 13 and 14 are empty.
bool Writer::write_styles() {
  ByteBuffer& t = table_;
  bool ok = t.put16(18) && t.put16(15) && t.put16(10) && t.put16(1) && t.put16(0x9B) && t.put16(15) && t.put16(0) && t.put16(0) && t.put16(0) && t.put16(0);
  struct Upx {
    const uint8_t* bytes;
    uint32_t size;
  };
  // Normal's character properties: Arial for all three scripts, 11 pt (the model's default).
  static constexpr uint8_t normal_chpx[] = {0x4F, 0x4A, 0, 0, 0x50, 0x4A, 0, 0, 0x51, 0x4A, 0, 0, 0x43, 0x4A, 22, 0};
  static constexpr uint8_t normal_papx[] = {0, 0};
  static constexpr uint8_t table_papx[] = {11, 0};
  static constexpr uint8_t list_papx[] = {12, 0};
  auto style = [&](uint32_t sti, uint32_t stk, uint32_t istd, uint32_t flags, StringView name, const Upx* upx, uint32_t upx_count) {
    uint32_t size = 10 + 2 + 2 * static_cast<uint32_t>(name.size()) + 2;
    for (uint32_t u = 0; u < upx_count; ++u) size += 2 + upx[u].size + (upx[u].size & 1);
    ok = ok && t.put16(size) && t.put16(sti) && t.put16(stk | (kNoStyle << 4)) && t.put16(upx_count | (istd << 4)) && t.put16(size) && t.put16(flags);
    ok = ok && t.put16(static_cast<uint32_t>(name.size()));
    for (char c : name) ok = ok && t.put16(static_cast<uint8_t>(c));
    ok = ok && t.put16(0);
    for (uint32_t u = 0; u < upx_count; ++u) {
      ok = ok && t.put16(upx[u].size) && t.append(ConstByteView(upx[u].bytes, upx[u].size));
      if (upx[u].size & 1) ok = ok && t.put8(0);
    }
  };
  const Upx normal[2] = {{normal_papx, 2}, {normal_chpx, sizeof(normal_chpx)}};
  const Upx empty_chpx[1] = {{nullptr, 0}};
  const Upx table[3] = {{nullptr, 0}, {table_papx, 2}, {nullptr, 0}};
  const Upx list[1] = {{list_papx, 2}};
  constexpr uint32_t kQuickFormat = 0x1000, kSemiHidden = 0x0100 | 0x0800;   // (fQFormat; fSemiHidden and fUnhideWhenUsed)
  style(0, 1, 0, kQuickFormat, "Normal", normal, 2);
  for (uint32_t i = 1; i <= 9; ++i) ok = ok && t.put16(0);
  style(65, 2, 10, kSemiHidden, "Default Paragraph Font", empty_chpx, 1);
  style(105, 3, 11, kSemiHidden, "Table Normal", table, 3);
  style(107, 4, 12, kSemiHidden, "No List", list, 1);
  return ok && t.put16(0) && t.put16(0);
}

bool Writer::write_fonts() {
  bool ok = table_.put16(3) && table_.put16(0);
  for (uint32_t i = 0; i < 3; ++i) {
    const StringView name = font_name_for(static_cast<FontFamily>(i));
    ok = ok && table_.put8(static_cast<uint8_t>(39 + 2 * (name.size() + 1))) && table_.put8(kFonts[i].ffid) && table_.put16(400) && table_.put8(0) && table_.put8(0) &&
         table_.append(ConstByteView(kFonts[i].panose)) && table_.put_zeros(24);   // (weight 400, ANSI, no alternative name; no FONTSIGNATURE)
    for (char c : name) ok = ok && table_.put16(static_cast<uint8_t>(c));
    ok = ok && table_.put16(0);
  }
  return ok;
}

// Which list each list paragraph belongs to: all bullets to one, each run of numbered paragraphs (consecutive, at one indent: what the
// layout numbers as one) to a list of its own, so its numbers start at 1 as the layout's do. Each list has one LFO, numbered as the lists.
bool Writer::assign_lists() {
  uint16_t bullet = 0, number = 0;
  uint16_t previous_indent = 0;
  bool previous_numbered = false;
  for (uint32_t p = 0; p < document_.paragraph_count(); ++p) {
    const ParagraphStyle& style = document_.paragraph(p).style();
    uint16_t lfo = 0;
    if (style.list == ListKind::Bullet) {
      if (bullet == 0 && list_kinds_.count() < kMaxOverrides) {
        if (!list_kinds_.push_back(1)) [[unlikely]] return false;
        bullet = static_cast<uint16_t>(list_kinds_.count());
      }
      lfo = bullet;
    } else if (style.list == ListKind::Number) {
      // (past the format's limit of LFOs, 2046, a run continues the last list)
      if (!(previous_numbered && previous_indent == style.left_indent) && list_kinds_.count() < kMaxOverrides) {
        if (!list_kinds_.push_back(2)) [[unlikely]] return false;
        number = static_cast<uint16_t>(list_kinds_.count());
      }
      lfo = number;
    }
    previous_numbered = style.list == ListKind::Number;
    previous_indent = style.left_indent;
    (void)paragraph_lfo_.push_back(lfo);   // (reserved by run())
  }
  return true;
}

// PlfLst (an LSTF for each list), the lists' nine levels each, and PlfLfo with one LFO for each list and its LFOData.
bool Writer::write_lists() {
  const uint32_t count = static_cast<uint32_t>(list_kinds_.count());
  if (count == 0) {
    fc_lcb_[kPlfLst][0] = fc_lcb_[kPlfLfo][0] = static_cast<uint32_t>(table_.size());
    return true;
  }
  fc_lcb_[kPlfLst][0] = static_cast<uint32_t>(table_.size());
  bool ok = table_.put16(count);
  for (uint32_t i = 0; i < count; ++i) {
    ok = ok && table_.put32(0x1000 + 16 * i) && table_.put32(0);   // lsid (apart by more than nine: AbiWord takes an lsid plus a level for a list id), tplc
    for (uint32_t l = 0; l < 9; ++l) ok = ok && table_.put16(kNoStyle);
    ok = ok && table_.put8(0) && table_.put8(0);
  }
  fc_lcb_[kPlfLst][1] = static_cast<uint32_t>(table_.size()) - fc_lcb_[kPlfLst][0];
  for (uint32_t i = 0; i < count; ++i) {
    const bool bullet = list_kinds_[i] == 1;
    for (uint32_t level = 0; level < 9; ++level) {
      // LVLF: starts at 1, a bullet (23) or a decimal number (0) whose placeholder is the first character of the text, a tab after it.
      ok = ok && table_.put32(1) && table_.put8(bullet ? 23 : 0) && table_.put8(0) && table_.put8(bullet ? 0 : 1) && table_.put_zeros(8) && table_.put8(0) &&
           table_.put32(0) && table_.put32(0) && table_.put8(bullet ? 12 : 0) && table_.put8(16) && table_.put8(0) && table_.put8(0);
      // The level's indents: the number at the level's step, the text a quarter inch to its right.
      const uint32_t left = level * ParagraphStyle::kIndentStep + kListHang;
      const uint32_t hang = 0x10000u - kListHang;
      ok = ok && table_.put16(kPDxaLeft80) && table_.put16(left) && table_.put16(kPDxaLeft) && table_.put16(left) && table_.put16(kPDxaLeft180) && table_.put16(hang) &&
           table_.put16(kPDxaLeft1) && table_.put16(hang);
      if (bullet) {
        // The bullet in Arial (font 0), which has U+2022.
        ok = ok && table_.put16(kCRgFtc0) && table_.put16(0) && table_.put16(kCRgFtc1) && table_.put16(0) && table_.put16(kCRgFtc2) && table_.put16(0);
        ok = ok && table_.put16(1) && table_.put16(0x2022);
      } else {
        ok = ok && table_.put16(2) && table_.put16(level) && table_.put16('.');
      }
    }
  }
  fc_lcb_[kPlfLfo][0] = static_cast<uint32_t>(table_.size());
  ok = ok && table_.put32(count);
  for (uint32_t i = 0; i < count; ++i) ok = ok && table_.put32(0x1000 + 16 * i) && table_.put_zeros(12);
  for (uint32_t i = 0; i < count; ++i) ok = ok && table_.put32(0xFFFFFFFFu);   // LFOData: no CP, no LFOLVLs
  fc_lcb_[kPlfLfo][1] = static_cast<uint32_t>(table_.size()) - fc_lcb_[kPlfLfo][0];
  return ok;
}

Status Writer::run(ByteBuffer* out) {
  if (!paragraph_lfo_.reserve(document_.paragraph_count()) || !assign_lists()) [[unlikely]] return Status::OutOfMemory;

  // WordDocument: the FIB (filled in last), the text at 0x800, the formatting pages, the section's properties.
  bool ok = word_.put_zeros(kTextStart);
  uint32_t ccp_text = 0;
  for (uint32_t p = 0; ok && p < document_.paragraph_count(); ++p) {
    const Paragraph& paragraph = document_.paragraph(p);
    uint32_t start = 0;
    for (const Run& run : paragraph.runs()) {
      const StringView text = paragraph.text().substr(start, run.end - start);
      for (uint64_t at = 0; ok && at < text.size();) {
        const uint32_t code_point = next_code_point(text, &at);
        if (code_point >= 0x10000) {
          ok = word_.put16(0xD800 + ((code_point - 0x10000) >> 10)) && word_.put16(0xDC00 + ((code_point - 0x10000) & 0x3FF));
          ccp_text += 2;
        } else if (code_point >= 0x20 || code_point == '\t') {
          ok = word_.put16(code_point == kLineBreakCodePoint ? 0x0B : code_point);
          ++ccp_text;
        }
      }
      start = run.end;
      if (run.end == paragraph.size()) continue;   // (the last run is joined by the mark below)
      const uint64_t grpprl = pool_.size();
      ok = ok && character_grpprl(run.style) && add_run(chpx_, static_cast<uint32_t>(word_.size()), grpprl, true);
    }
    // The paragraph mark, in the style of the paragraph's last characters.
    ok = ok && word_.put16(0x0D);
    ++ccp_text;
    const uint64_t grpprl = pool_.size();
    ok = ok && character_grpprl(paragraph.runs()[paragraph.runs().size() - 1].style) && add_run(chpx_, static_cast<uint32_t>(word_.size()), grpprl, true);
    const uint64_t papx = pool_.size();
    ok = ok && paragraph_grpprl(paragraph.style(), paragraph_lfo_[p]) && add_run(papx_, static_cast<uint32_t>(word_.size()), papx, false);
    if (word_.size() > kDocMaxStreamBytes) [[unlikely]] return Status::TooLarge;
  }
  const uint32_t text_end = static_cast<uint32_t>(word_.size());
  ok = ok && word_.put_zeros((kPageBytes - word_.size() % kPageBytes) % kPageBytes);
  ok = ok && write_pages(chpx_, false, &chpx_pages_) && write_pages(papx_, true, &papx_pages_);
  // The section: US Letter with margins of an inch.
  const uint32_t sepx = static_cast<uint32_t>(word_.size());
  ok = ok && word_.put16(36) && word_.put16(kSXaPage) && word_.put16(12240) && word_.put16(kSYaPage) && word_.put16(15840) && word_.put16(kSDxaLeft) &&
       word_.put16(1440) && word_.put16(kSDxaRight) && word_.put16(1440) && word_.put16(kSDyaTop) && word_.put16(1440) && word_.put16(kSDyaBottom) &&
       word_.put16(1440);
  if (!ok) [[unlikely]] return Status::OutOfMemory;
  if (word_.size() > kDocMaxStreamBytes) [[unlikely]] return Status::TooLarge;

  // The table stream.
  auto begin = [&](uint32_t index) { fc_lcb_[index][0] = static_cast<uint32_t>(table_.size()); };
  auto end = [&](uint32_t index) { fc_lcb_[index][1] = static_cast<uint32_t>(table_.size()) - fc_lcb_[index][0]; };
  begin(kStshf);
  ok = write_styles();
  end(kStshf);
  fc_lcb_[kStshfOrig][0] = fc_lcb_[kStshf][0];
  fc_lcb_[kStshfOrig][1] = fc_lcb_[kStshf][1];
  begin(kPlcfSed);
  ok = ok && table_.put32(0) && table_.put32(ccp_text) && table_.put16(0) && table_.put32(sepx) && table_.put16(0) && table_.put32(0xFFFFFFFFu);
  end(kPlcfSed);
  for (uint32_t which = 0; which < 2; ++which) {
    const List<Page>& pages = which == 0 ? chpx_pages_ : papx_pages_;
    begin(which == 0 ? kPlcfBteChpx : kPlcfBtePapx);
    for (const Page& page : pages.view()) ok = ok && table_.put32(page.first_fc);
    ok = ok && table_.put32(text_end);
    for (const Page& page : pages.view()) ok = ok && table_.put32(page.pn);
    end(which == 0 ? kPlcfBteChpx : kPlcfBtePapx);
  }
  begin(kSttbfFfn);
  ok = ok && write_fonts();
  end(kSttbfFfn);
  // Dop97 (500 bytes): footnotes and endnotes numbered from 1, tab stops every half inch, the hyphenation zone a quarter inch, Western
  // web pages in code page 1252; everything else as Word starts a document.
  begin(kDop);
  ok = ok && table_.put16(0) && table_.put16(1 << 2) && table_.put_zeros(6) && table_.put16(720) && table_.put16(1252) && table_.put16(360) &&
       table_.put_zeros(52 - 16) && table_.put16(1 << 2) && table_.put16(3) && table_.put_zeros(500 - 56);
  end(kDop);
  // The piece table: one piece of UTF-16LE text at 0x800.
  begin(kClx);
  ok = ok && table_.put8(2) && table_.put32(16) && table_.put32(0) && table_.put32(ccp_text) && table_.put16(0) && table_.put32(kTextStart) && table_.put16(0);
  end(kClx);
  ok = ok && write_lists();
  if (!ok) [[unlikely]] return Status::OutOfMemory;

  // The FIB.
  {
    ByteWriter fib(word_.writable_view().first(kTextStart));
    fib.le16(kWordIdent);
    fib.le16(kNfib97);
    fib.le16(0);
    fib.le16(0x0409);                                     // lid: English (United States)
    fib.le16(0);
    fib.le16((template_ ? 0x0001 : 0) | 0x0200 | 0x1000);   // fDot, fWhichTblStm (1Table), fExtChar
    fib.le16(0x00BF);                                     // nFibBack
    fib.le32(0);
    fib.u8(0);
    fib.u8(0);
    fib.le16(0);
    fib.le16(0);
    fib.le32(kTextStart);                                 // (where the text starts and ends, as Word still writes them)
    fib.le32(text_end);
    fib.le16(14);                                         // FibRgW97: reserved, then lidFE
    fib.zeros(26);
    fib.le16(0x0409);
    fib.le16(22);                                         // FibRgLw97
    fib.le32(static_cast<uint32_t>(word_.size()));        // cbMac
    fib.le32(0);
    fib.le32(0);
    fib.le32(ccp_text);
    for (uint32_t i = 4; i < 22; ++i) fib.le32(i == 11 || i == 14 || i == 17 ? 0x000FFFFF : 0);   // (no Word 6 bin table pages)
    fib.le16(kFcLcb97Count);
    for (const auto& pair : fc_lcb_) {
      fib.le32(pair[0]);
      fib.le32(pair[1]);
    }
    fib.le16(0);                                          // cswNew: none, as Word 97 writes
  }

  // CompObj: the class id, the user type, the clipboard format and the ProgID, then the (empty) Unicode forms.
  ByteBuffer comp_obj(allocator_);
  static constexpr uint8_t kCompObjHeader[12] = {0x01, 0x00, 0xFE, 0xFF, 0x03, 0x0A, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF};
  auto ansi = [&](StringView text) {
    return comp_obj.put32(static_cast<uint32_t>(text.size() + 1)) && comp_obj.append(text.bytes()) &&
           comp_obj.put8(0);
  };
  ok = comp_obj.append(ConstByteView(kCompObjHeader)) && comp_obj.append(ConstByteView(kWordClassId)) && ansi("Microsoft Word 97-2003 Document") &&
       ansi("MSWordDoc") && ansi("Word.Document.8") && comp_obj.put32(0x71B239F4) && comp_obj.put_zeros(12);
  if (!ok) [[unlikely]] return Status::OutOfMemory;

  media::CompoundFileWriter file(allocator_);
  file.set_root_class_id(kWordClassId);
  media::CompoundWriteStatus status = file.add_stream("WordDocument", word_.view());
  if (status == media::CompoundWriteStatus::Ok) status = file.add_stream("1Table", table_.view());
  if (status == media::CompoundWriteStatus::Ok) status = file.add_stream("\x01" "CompObj", comp_obj.view());
  if (status == media::CompoundWriteStatus::Ok) status = file.finish(out);
  return status == media::CompoundWriteStatus::Ok ? Status::Ok : status == media::CompoundWriteStatus::OutOfMemory ? Status::OutOfMemory : Status::TooLarge;
}

}  // namespace

bool looks_like_doc(ConstByteView data) {
  // A compound file with a stream entry named WordDocument: the name is looked for where directory entries can stand (every 128 bytes
  // after the header), as the directory holds it (UTF-16LE, its size in bytes at 64, the stream type at 66).
  constexpr uint8_t signature[8] = {0xD0, 0xCF, 0x11, 0xE0, 0xA1, 0xB1, 0x1A, 0xE1};
  if (data.size() < 512 || !data.first(8).equals(ConstByteView(signature))) return false;
  constexpr char name[] = "WordDocument";
  for (uint64_t at = 512; at + 128 <= data.size(); at += 128) {
    if (le16_at(data, at + 64) != 26) continue;
    bool same = true;
    for (uint32_t i = 0; i < 12; ++i) same &= le16_at(data, at + 2 * i) == static_cast<uint8_t>(name[i]);
    if (same && data[at + 66] == 2) return true;
  }
  return false;
}

Status read_doc(ConstByteView data, Document* out) {
  NotingAllocator scratch(out->allocator());
  Status status;
  {
    Reader reader(scratch, data, out);
    status = reader.run();
  }
  if (status != Status::Ok) (void)out->reset();
  return status;
}

Status write_doc(const Document& document, bool is_template, ByteBuffer* out) {
  out->clear();
  Status status;
  {
    Writer writer(document, is_template);
    status = writer.run(out);
  }
  if (status != Status::Ok) out->clear();
  return status;
}

}  // namespace wordprocessor
