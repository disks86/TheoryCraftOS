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

#include "WordProcessor/Works.hpp"

#include "Media/CompoundFile.hpp"
#include "Media/CompoundFileWriter.hpp"
#include "Media/Zip.hpp"
#include "Utility/ByteStream.hpp"
#include "Utility/String.hpp"
#include "WordProcessor/FormatCommon.hpp"

namespace wordprocessor {

namespace {

// --- shared ---------------------------------------------------------------------------------------------------------------------------

constexpr uint32_t kNoProp = 0xFFFFFFFFu;

uint32_t le16_at(ConstByteView bytes, uint64_t at) {
  uint8_t low = 0, high = 0;
  if (!bytes.try_get(at, &low) || !bytes.try_get(at + 1, &high)) [[unlikely]] return 0;
  return low | (uint32_t{high} << 8);
}

uint32_t le32_at(ConstByteView bytes, uint64_t at) { return le16_at(bytes, at) | (le16_at(bytes, at + 2) << 16); }

// Twips are 1/1440 inch; Works 5-9 measures lengths in English Metric Units (914400 to the inch): 635 to the twip.
constexpr int32_t kEmuPerTwip = 635;
// Font sizes in EMU: 12700 to the point, 6350 to the half point.
constexpr int32_t kEmuPerHalfPoint = 6350;
// Line spacing (paragraph property 0x34): 1219200 is single spacing.
constexpr int32_t kEmuSingleLine = 1219200;

int32_t clamp32(int64_t value, int32_t low, int32_t high) { return static_cast<int32_t>(value < low ? low : value > high ? high : value); }

// A value divided and rounded to the nearest (half away from zero).
int64_t divide_rounded(int64_t value, int64_t divisor) { return value >= 0 ? (value + divisor / 2) / divisor : -((-value + divisor / 2) / divisor); }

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

// --- code pages -----------------------------------------------------------------------------------------------------------------------

// Code page 1252's 0x80..0x9F (the rest is Latin-1); the five places it leaves empty read as U+FFFD, as libwps reads them.
constexpr uint16_t kCp1252[32] = {0x20AC, 0xFFFD, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0xFFFD, 0x017D, 0xFFFD,
                                  0xFFFD, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0xFFFD, 0x017E, 0x0178};

// The DOS code pages' upper halves: 437 (the United States one, what Works for DOS writes unless its header names another) and 850.
constexpr uint16_t kCp437[128] = {
    0x00C7, 0x00FC, 0x00E9, 0x00E2, 0x00E4, 0x00E0, 0x00E5, 0x00E7, 0x00EA, 0x00EB, 0x00E8, 0x00EF, 0x00EE, 0x00EC, 0x00C4, 0x00C5,
    0x00C9, 0x00E6, 0x00C6, 0x00F4, 0x00F6, 0x00F2, 0x00FB, 0x00F9, 0x00FF, 0x00D6, 0x00DC, 0x00A2, 0x00A3, 0x00A5, 0x20A7, 0x0192,
    0x00E1, 0x00ED, 0x00F3, 0x00FA, 0x00F1, 0x00D1, 0x00AA, 0x00BA, 0x00BF, 0x2310, 0x00AC, 0x00BD, 0x00BC, 0x00A1, 0x00AB, 0x00BB,
    0x2591, 0x2592, 0x2593, 0x2502, 0x2524, 0x2561, 0x2562, 0x2556, 0x2555, 0x2563, 0x2551, 0x2557, 0x255D, 0x255C, 0x255B, 0x2510,
    0x2514, 0x2534, 0x252C, 0x251C, 0x2500, 0x253C, 0x255E, 0x255F, 0x255A, 0x2554, 0x2569, 0x2566, 0x2560, 0x2550, 0x256C, 0x2567,
    0x2568, 0x2564, 0x2565, 0x2559, 0x2558, 0x2552, 0x2553, 0x256B, 0x256A, 0x2518, 0x250C, 0x2588, 0x2584, 0x258C, 0x2590, 0x2580,
    0x03B1, 0x00DF, 0x0393, 0x03C0, 0x03A3, 0x03C3, 0x00B5, 0x03C4, 0x03A6, 0x0398, 0x03A9, 0x03B4, 0x221E, 0x03C6, 0x03B5, 0x2229,
    0x2261, 0x00B1, 0x2265, 0x2264, 0x2320, 0x2321, 0x00F7, 0x2248, 0x00B0, 0x2219, 0x00B7, 0x221A, 0x207F, 0x00B2, 0x25A0, 0x00A0,
};
constexpr uint16_t kCp850[128] = {
    0x00C7, 0x00FC, 0x00E9, 0x00E2, 0x00E4, 0x00E0, 0x00E5, 0x00E7, 0x00EA, 0x00EB, 0x00E8, 0x00EF, 0x00EE, 0x00EC, 0x00C4, 0x00C5,
    0x00C9, 0x00E6, 0x00C6, 0x00F4, 0x00F6, 0x00F2, 0x00FB, 0x00F9, 0x00FF, 0x00D6, 0x00DC, 0x00F8, 0x00A3, 0x00D8, 0x00D7, 0x0192,
    0x00E1, 0x00ED, 0x00F3, 0x00FA, 0x00F1, 0x00D1, 0x00AA, 0x00BA, 0x00BF, 0x00AE, 0x00AC, 0x00BD, 0x00BC, 0x00A1, 0x00AB, 0x00BB,
    0x2591, 0x2592, 0x2593, 0x2502, 0x2524, 0x00C1, 0x00C2, 0x00C0, 0x00A9, 0x2563, 0x2551, 0x2557, 0x255D, 0x00A2, 0x00A5, 0x2510,
    0x2514, 0x2534, 0x252C, 0x251C, 0x2500, 0x253C, 0x00E3, 0x00C3, 0x255A, 0x2554, 0x2569, 0x2566, 0x2560, 0x2550, 0x256C, 0x00A4,
    0x00F0, 0x00D0, 0x00CA, 0x00CB, 0x00C8, 0x0131, 0x00CD, 0x00CE, 0x00CF, 0x2518, 0x250C, 0x2588, 0x2584, 0x00A6, 0x00CC, 0x2580,
    0x00D3, 0x00DF, 0x00D4, 0x00D2, 0x00F5, 0x00D5, 0x00B5, 0x00FE, 0x00DE, 0x00DA, 0x00DB, 0x00D9, 0x00FD, 0x00DD, 0x00AF, 0x00B4,
    0x00AD, 0x00B1, 0x2017, 0x00BE, 0x00B6, 0x00A7, 0x00F7, 0x00B8, 0x00B0, 0x00A8, 0x00B7, 0x00B9, 0x00B3, 0x00B2, 0x25A0, 0x00A0,
};

enum class CodePage : uint8_t { Windows1252, Dos437, Dos850 };

uint32_t decode_byte(uint8_t byte, CodePage page) {
  if (byte < 0x80) return byte;
  if (page == CodePage::Dos437) return kCp437[byte - 0x80];
  if (page == CodePage::Dos850) return kCp850[byte - 0x80];
  return byte < 0xA0 ? kCp1252[byte - 0x80] : byte;
}

// --- Works 5-9 property lists ---------------------------------------------------------------------------------------------------------
//
// A property list (of a character or paragraph format, a style, the document) is a 16-bit word (zero) and then items in increasing order
// of their ids. Each item starts with a 16-bit word: the id in its low byte and the kind in its high byte. Kind 0x0n has no value (0x0A
// is "true" and 0x02 "false" of a flag); 0x1n a 16-bit value (0x12: one byte and a pad byte); 0x2n a 32-bit one (0x2A: four letters and
// a 32-bit number); 0x8n a nested list, its size (counting the item's first word) in the next word. Kinds with bit 0 or 2 set are not
// valid, and end the list.

struct Item {
  uint8_t id = 0;
  uint8_t kind = 0;          // the high byte, as stored
  int64_t value = 0;
  ConstByteView nested;      // a nested list's body: its zero word and its items
  // The kind as libwps compares it with what an id should have (a true flag counts as a flag).
  uint8_t compared() const { return kind == 0x0A ? 0x02 : kind; }
};

// Calls f(item) for the items of a property list (`block` starts at its zero word), up to the first that does not fit or is out of order.
template <typename F>
void for_each_item(ConstByteView block, F&& f) {
  uint64_t at = 2;
  int32_t previous = -1;
  while (at + 2 <= block.size()) {
    const uint32_t word = le16_at(block, at);
    Item item;
    item.id = static_cast<uint8_t>(word & 0xFF);
    item.kind = static_cast<uint8_t>(word >> 8);
    if (item.kind & 5) [[unlikely]] return;
    uint64_t size = 2;
    switch (item.kind >> 4) {
      case 0: break;
      case 1:
        if (at + 4 > block.size()) [[unlikely]] return;
        item.value = item.kind == 0x12 ? (le16_at(block, at + 2) & 0xFF) : le16_at(block, at + 2);
        size = 4;
        break;
      case 2:
        if (item.kind == 0x2A) {
          if (at + 10 > block.size()) [[unlikely]] return;
          item.value = static_cast<int32_t>(le32_at(block, at + 6));
          size = 10;
        } else {
          if (at + 6 > block.size()) [[unlikely]] return;
          item.value = static_cast<int32_t>(le32_at(block, at + 2));
          size = 6;
        }
        break;
      case 8: {
        if (at + 4 > block.size()) [[unlikely]] return;
        const uint64_t extra = le16_at(block, at + 2);
        if ((extra & 1) || extra < 2 || extra + 2 > block.size() - at) [[unlikely]] return;
        item.nested = block.subview(at + 4, extra - 2);
        size = 2 + extra;
        break;
      }
      default: return;
    }
    if (item.id < previous) [[unlikely]] return;
    previous = item.id;
    f(item);
    at += size;
  }
}

// The kinds libwps expects for the ids of character and paragraph properties (0: an id it does not read).
constexpr uint8_t kCharKinds[0x30] = {
    0x12, 0, 0x02, 0x02, 0x02, 0x02, 0, 0, 0, 0, 0, 0, 0x22, 0, 0, 0x12,                    // 0x00 special, 0x02..0x05 flags, 0x0C size, 0x0F position
    0x02, 0, 0x22, 0x02, 0x02, 0x02, 0x02, 0x02, 0x22, 0, 0x22, 0x22, 0, 0, 0x12, 0,       // 0x10 strike, 0x12 language, 0x1E underline
    0, 0, 0x22, 0x22, 0x8A, 0, 0, 0, 0, 0, 0, 0, 0, 0x02, 0x22, 0,                         // 0x22 field, 0x24 font, 0x2E colour
};
constexpr uint8_t kParagraphKinds[0x35] = {
    0, 0, 0x22, 0x1A, 0x12, 0, 0x22, 0, 0, 0, 0, 0, 0x22, 0x22, 0x22, 0,                    // 0x03 bullet, 0x04 alignment, 0x0C..0x0E indents
    0, 0, 0x22, 0x22, 0x22, 0x22, 0, 0x02, 0x02, 0x1A, 0, 0x02, 0x02, 0x02, 0x12, 0x22,     // 0x12/0x13 space, 0x14 list, 0x15 start
    0x12, 0x22, 0x22, 0x22, 0x22, 0x12, 0, 0, 0, 0, 0x12, 0, 0, 0, 0, 0,                    //
    0, 0x12, 0x82, 0x12, 0x22,                                                              // 0x32 tabs, 0x34 line spacing
};

template <uint64_t N>
bool kind_fits(const uint8_t (&kinds)[N], const Item& item) {
  return item.id < N && kinds[item.id] != 0 && kinds[item.id] == item.compared();
}

// --- reading --------------------------------------------------------------------------------------------------------------------------

// A formatting descriptor: from `pos` on (a file offset) the text has the properties `prop` (an index into the reader's lists, or kNoProp
// for the defaults).
struct Fod {
  uint32_t pos = 0;
  uint32_t prop = kNoProp;
};

// Character properties: the model's style, the code page (Works 2-4.5) and whether the character marks a note, a field or an object.
struct CharProps {
  TextStyle style;
  CodePage code_page = CodePage::Windows1252;
  uint8_t special = 0;
  int16_t link = -1;   // Works 2-4.5: the DOS file link a link character stands for (-1: none given)
};

// Works 5-9: a story of TEXT (its kind: 1 the main text, 2 footnotes, 3 endnotes, 5 tables and text boxes, 6 the header, 7 the
// footer) and whether its text was placed.
struct Zone {
  uint32_t begin = 0, end = 0;
  int64_t kind = -1;
  bool used = false;
};

// Works 5-9: an object (EOBJ) a 0xFFFC character stands for: 2 a picture, 3 a table; and its number.
struct Object {
  uint32_t pos = 0;
  int64_t type = -1;
  int64_t id = -1;
};

// Works 5-9: a frame (FRAM): its kind (6 the header, 7 the footer, 8 an object, 9 a text box, 12 a table), its page as libwps keeps it
// (the page number plus one, 0 for the first page, 1 when not given), its size, the object it shows, its story and its table.
struct Frame {
  int64_t kind = -1;
  int64_t page = 1;
  int64_t width = 0, height = 0;
  int64_t object = -1, story = -1, table = -1;
};

// Works 5-9: a table cell (MCLD): its box (top, left, bottom, right) and size (EMU).
struct Cell {
  int64_t box[4] = {};
  int64_t size[2] = {};
};

// Works 5-9: a table's number and its cells (cells_[first, first + count)).
struct Table {
  int64_t id = -1;
  uint32_t first = 0, count = 0;
};

// Works 5-9: the ends of the cells of a story's table (TCD): tcd_positions_[first, first + count).
struct CellEnds {
  uint32_t story = 0;
  uint32_t first = 0, count = 0;
};

// Works 2-4.5: a DOS file link (DLINK): where its name is in the file (begin == end: no name).
struct DosLink {
  uint32_t begin = 0, end = 0;
};

// A chunk of a Works 5-9 CONTENTS stream, as its index lists it.
struct Chunk {
  char name[4] = {};
  char type[4] = {};
  uint32_t id = 0;
  uint32_t begin = 0, length = 0;
  bool named(const char (&what)[5]) const { return name[0] == what[0] && name[1] == what[1] && name[2] == what[2] && name[3] == what[3]; }
  bool typed(const char (&what)[5]) const { return type[0] == what[0] && type[1] == what[1] && type[2] == what[2] && type[3] == what[3]; }
};

// Moves through a sorted list of descriptors as the text is read in order: the properties in effect at a position.
class FodCursor {
 public:
  explicit FodCursor(const List<Fod>& fods) : fods_(fods) {}
  uint32_t at(uint32_t pos) {
    while (next_ < fods_.count() && fods_[next_].pos <= pos) current_ = fods_[next_++].prop;
    return current_;
  }
  // Starts at `pos` (the descriptors are sorted): for a story read out of order.
  void skip_to(uint32_t pos) {
    uint64_t low = 0, high = fods_.count();
    while (low < high) {
      const uint64_t middle = low + (high - low) / 2;
      if (fods_[middle].pos <= pos) low = middle + 1;
      else high = middle;
    }
    next_ = low;
    current_ = low ? fods_[low - 1].prop : kNoProp;
  }

 private:
  const List<Fod>& fods_;
  uint64_t next_ = 0;
  uint32_t current_ = kNoProp;
};

class Reader {
 public:
  Reader(NotingAllocator& scratch, ConstByteView data, Document* out)
      : scratch_(scratch), data_(data), out_(*out), stream_(scratch), char_fods_(scratch), para_fods_(scratch), chars_(scratch), paras_(scratch),
        chunks_(scratch), font_names_(scratch), zones_(scratch), objects_(scratch), frames_(scratch), cells_(scratch), tables_(scratch),
        cell_ends_(scratch), tcd_positions_(scratch), sending_(scratch), links_(scratch), boxes_(scratch), pending_(scratch) {}

  Status run();

 private:
  Status load();
  Status load_compound();

  // Works 2-4.5
  Status read_wps4(ConstByteView file);
  bool wps4_plc(ConstByteView file, uint32_t begin, uint32_t length, bool relative, List<uint32_t>* positions, List<int64_t>* values);
  void wps4_pages(ConstByteView file, uint32_t begin, uint32_t length, uint64_t by_hand_at, List<uint32_t>* pages);
  void wps4_pages_by_hand(ConstByteView file, uint64_t at, List<uint32_t>* pages);
  void wps4_fdp(ConstByteView file, uint32_t page, bool characters, uint32_t* last_limit);
  CharProps wps4_char(ConstByteView prop) const;
  ParagraphStyle wps4_paragraph(ConstByteView prop, bool* ok) const;
  Status wps4_text(ConstByteView file, uint32_t begin, uint32_t end);

  // Works 5-9
  Status read_wps8(ConstByteView contents);
  void wps8_index(ConstByteView contents);
  const Chunk* chunk(const char (&name)[5]) const;
  void wps8_fonts(ConstByteView contents);
  void wps8_pages(ConstByteView contents, bool characters, List<Chunk>* pages);
  void wps8_fdp(ConstByteView contents, const Chunk& page, bool characters, uint32_t* last_limit);
  CharProps wps8_char(ConstByteView block) const;
  ParagraphStyle wps8_paragraph(ConstByteView block) const;
  void wps8_zones(ConstByteView contents);
  void wps8_objects(ConstByteView contents);
  void wps8_cell_ends(ConstByteView contents);
  void wps8_frames(ConstByteView contents);
  void wps8_tables(ConstByteView contents);
  bool wps8_plc_positions(ConstByteView plc, uint32_t story, uint32_t count, List<uint32_t>* positions);
  Status wps8_text(ConstByteView contents, uint32_t begin, uint32_t end, uint32_t depth, bool main);
  Status wps8_story(ConstByteView contents, uint32_t story, uint32_t depth);
  Status wps8_object(ConstByteView contents, uint32_t pos, uint32_t depth);
  Status wps8_cell(ConstByteView contents, uint32_t story, uint32_t cell, uint32_t depth);
  bool wps8_cell_order(const Table& table, List<uint32_t>* order);
  Status wps8_page_boxes(ConstByteView contents, int64_t page, bool rest);

  // Objects, tables and text boxes: their paragraphs take the place of the anchoring character.
  Status begin_object();
  Status close_paragraph();
  Status empty_paragraph();

  // Building the document.
  void start_paragraph(uint32_t pos, FodCursor& paragraphs);
  Status put(uint32_t code_point, const TextStyle& style);
  Status flush();
  Status end_paragraph(const TextStyle& mark);
  Status page_break(const TextStyle& style);
  Status finish_text();
  Status wps4_link(ConstByteView file, const CharProps& props);
  bool paragraph_has_text() const { return !pending_.empty() || out_.paragraph(out_.paragraph_count() - 1).size() != 0; }

  NotingAllocator& scratch_;
  ConstByteView data_;
  Document& out_;
  ByteBuffer stream_;                 // the MN0 or CONTENTS stream of a compound file
  List<Fod> char_fods_, para_fods_;
  List<CharProps> chars_;
  List<ParagraphStyle> paras_;
  List<Chunk> chunks_;
  List<String> font_names_;           // Works 5-9's font table
  List<Zone> zones_;                  // Works 5-9's stories
  List<Object> objects_;
  List<Frame> frames_;
  List<Cell> cells_;
  List<Table> tables_;
  List<CellEnds> cell_ends_;
  List<uint32_t> tcd_positions_;
  List<int64_t> sending_;             // the tables being placed (a table inside itself is not placed again)
  List<DosLink> links_;               // Works 2-4.5's DOS file links
  bool object_paragraph_ = false;     // the paragraph being read held an object, which took its place
  uint64_t nested_budget_ = 0;        // the characters stories placed by objects and frames may still take
  List<uint32_t> boxes_;              // the frames of text boxes, by page
  uint64_t next_box_ = 0;             // the first not yet placed
  TextStyle last_style_;              // the style of the last character read
  uint32_t text_begin_ = 0, text_end_ = 0;   // the bounds of all text, which formatting descriptors must keep within

  // Works 2-4.5
  struct Wps4Font {
    FontFamily family = FontFamily::Sans;
    bool present = false;
  };
  Wps4Font wps4_fonts_[256];
  bool dos_ = false;                  // a file of Works for DOS (its colours are DOS's)
  bool old_ = false;                  // Works 2 and older: a DOS code page, Courier by default
  CodePage dos_code_page_ = CodePage::Dos437;

  // The paragraph being read.
  String pending_;
  TextStyle pending_style_;
  ParagraphStyle paragraph_style_;
  bool started_ = false;
  bool break_before_ = false;
  uint32_t high_surrogate_ = 0;
};

// --- building the document

void Reader::start_paragraph(uint32_t pos, FodCursor& paragraphs) {
  if (started_) return;
  const uint32_t prop = paragraphs.at(pos);
  paragraph_style_ = prop < paras_.count() ? paras_[prop] : ParagraphStyle();
  started_ = true;
}

Status Reader::flush() {
  if (pending_.empty()) return Status::Ok;
  const Status status = out_.append_text(pending_.view(), pending_style_);
  pending_.clear();
  return status;
}

Status Reader::put(uint32_t code_point, const TextStyle& style) {
  object_paragraph_ = false;
  last_style_ = style;
  if (!pending_.empty() && !(pending_style_ == style)) {
    const Status flushed = flush();
    if (flushed != Status::Ok) [[unlikely]] return flushed;
  }
  pending_style_ = style;
  return append_code_point(&pending_, code_point) ? Status::Ok : Status::OutOfMemory;
}

Status Reader::end_paragraph(const TextStyle& mark) {
  const Status flushed = flush();
  if (flushed != Status::Ok) [[unlikely]] return flushed;
  last_style_ = mark;
  if (object_paragraph_ && !paragraph_has_text()) {
    // (the paragraph held only a table or text box, whose paragraphs stand for it)
    object_paragraph_ = false;
    started_ = false;
    return Status::Ok;
  }
  object_paragraph_ = false;
  ParagraphStyle style = paragraph_style_;
  style.page_break_before |= break_before_;
  break_before_ = false;
  started_ = false;
  high_surrogate_ = 0;
  out_.set_last_paragraph_style(style);
  out_.set_last_empty_style(mark);
  return out_.append_paragraph(mark, ParagraphStyle());
}

// A page break: what follows starts a page. Inside a paragraph's text it ends the paragraph (the model breaks pages between paragraphs).
Status Reader::page_break(const TextStyle& style) {
  if (paragraph_has_text()) {
    const Status status = end_paragraph(style);
    if (status != Status::Ok) [[unlikely]] return status;
  }
  break_before_ = true;
  return Status::Ok;
}

// Before an object's paragraphs: the text before it in its paragraph becomes a paragraph of its own.
Status Reader::begin_object() {
  const Status flushed = flush();
  if (flushed != Status::Ok) [[unlikely]] return flushed;
  if (paragraph_has_text()) {
    const Status status = end_paragraph(last_style_);
    if (status != Status::Ok) [[unlikely]] return status;
  }
  started_ = false;
  object_paragraph_ = false;
  return Status::Ok;
}

// At the end of a story or a cell: its last paragraph, if it has no paragraph mark, ends there.
Status Reader::close_paragraph() {
  const Status flushed = flush();
  if (flushed != Status::Ok) [[unlikely]] return flushed;
  high_surrogate_ = 0;
  if (paragraph_has_text()) return end_paragraph(last_style_);
  started_ = false;
  return Status::Ok;
}

// An empty paragraph (for an empty cell).
Status Reader::empty_paragraph() {
  const Status flushed = flush();
  if (flushed != Status::Ok) [[unlikely]] return flushed;
  if (!started_) paragraph_style_ = ParagraphStyle();
  object_paragraph_ = false;
  return end_paragraph(last_style_);
}

Status Reader::finish_text() {
  const Status status = flush();
  if (status != Status::Ok) [[unlikely]] return status;
  if (started_) {
    ParagraphStyle style = paragraph_style_;
    style.page_break_before |= break_before_;
    out_.set_last_paragraph_style(style);
  }
  return Status::Ok;
}

// --- Works 2-4.5 ----------------------------------------------------------------------------------------------------------------------
//
// The file (or the MN0 stream) begins with a 256-byte header: the version (1: DOS, 4: Works 3 for Windows, 6: Works 4), 0xFE, the OEM
// code page in the word at 0x10, the ends of the header, footer and main text at 0x1A (the text starts at 0x100), the end of the file at
// 0x2A, and from 0x2E the places (offset, length) of the bin tables of character and paragraph formats (BTEC, BTEP), the header and
// footer strings, the DOS file links, the footnotes' places and texts (FTNp, FTNd), the bookmarks and the font table. Formats are 128-byte
// pages: up to the last byte's count of runs, each a file offset where it starts, and the offset in the page of its properties.

// The colours of a format's colour index: Windows Works' 16, or Works for DOS's 7.
constexpr uint32_t kWps4Colors[16] = {0xFF000000, 0xFF000000, 0xFF0000FF, 0xFF00FFFF, 0xFF00FF00, 0xFFFF00FF, 0xFFFF0000, 0xFFFFFF00,
                                      0xFF808080, 0xFFFFFFFF, 0xFF000080, 0xFF008080, 0xFF008000, 0xFF800080, 0xFF800000, 0xFFC0C0C0};
constexpr uint32_t kWps4DosColors[7] = {0xFF000000, 0xFFFF0000, 0xFF00FF00, 0xFF0000FF, 0xFF00FFFF, 0xFFFF00FF, 0xFFFFFF00};

// The fonts of Works for DOS that a file's font table does not name, by number.
StringView dos_font_name(uint32_t id) {
  switch (id) {
    case 1: return "Courier PC";
    case 3: return "Univers_Scale";
    case 4: return "Universe";
    case 6: return "LinePrinterPC";
    case 7: return "LinePrinter";
    case 16: return "CGTimes_Scale";
    case 24: return "CGTimes";
    default: return "Courier";
  }
}

// A PLC of Works 2-4.5: text positions (file offsets, or with `relative` offsets from the start of the text) up to the end of the text,
// then a value of the same size after each but the last. False if it is not one.
bool Reader::wps4_plc(ConstByteView file, uint32_t begin, uint32_t length, bool relative, List<uint32_t>* positions, List<int64_t>* values) {
  positions->clear();
  values->clear();
  ConstByteView plc;
  if (begin == 0 || length < 8 || !file.try_subview(begin, length, &plc)) [[unlikely]] return false;
  uint32_t last = 0, count = 0;
  while (uint64_t{count} * 4 + 4 <= length) {
    uint64_t pos = le32_at(plc, uint64_t{count} * 4);
    if (relative) pos += text_begin_;
    if (pos < last || pos > text_end_) {
      // (a converter may have written the last one relative to the start of the file and the text)
      if (!(relative && pos == uint64_t{text_end_} + text_begin_)) [[unlikely]] return false;
      pos = text_end_;
    }
    if (!positions->push_back(static_cast<uint32_t>(pos))) [[unlikely]] return false;
    if (pos == text_end_) break;
    ++count;
    last = static_cast<uint32_t>(pos);
  }
  if (count < 1) [[unlikely]] return false;
  const uint64_t data_size = (length - 4ull * count - 4) / count;
  if (data_size > 100 || length != count * (4 + data_size) + 4) [[unlikely]] return false;
  const uint64_t data = 4ull * count + 4;
  for (uint32_t i = 0; i < count; ++i) {
    int64_t value = -1;
    if (data_size == 1) value = plc[data + i];
    else if (data_size == 2) value = le16_at(plc, data + 2ull * i);
    else if (data_size == 4) value = le32_at(plc, data + 4ull * i);
    else if (data_size == 0) value = 0;
    if (!values->push_back(value)) [[unlikely]] return false;
  }
  return true;
}

// The formatting pages a bin table (BTEC or BTEP) lists: its values are page numbers of 128 bytes.
void Reader::wps4_pages(ConstByteView file, uint32_t begin, uint32_t length, uint64_t by_hand_at, List<uint32_t>* pages) {
  pages->clear();
  List<uint32_t> positions(scratch_);
  List<int64_t> values(scratch_);
  if (length == 0 || !wps4_plc(file, begin, length, false, &positions, &values) || positions.count() != values.count() + 1) {
    wps4_pages_by_hand(file, by_hand_at, pages);
    return;
  }
  for (int64_t value : values) {
    const int64_t page = value * 0x80;
    if (page <= 0 || page > 0xFFFFFFFFll) [[unlikely]] {
      pages->clear();
      wps4_pages_by_hand(file, by_hand_at, pages);
      return;
    }
    if (!pages->push_back(static_cast<uint32_t>(page))) [[unlikely]] return;
  }
}

// Without a usable bin table: the character pages follow the text at the next multiple of 128, each linked to the next by its first and
// last positions, and the paragraph pages follow the last character page. (libwps finds them the same way.)
void Reader::wps4_pages_by_hand(ConstByteView file, uint64_t at, List<uint32_t>* pages) {
  static constexpr uint32_t kPage = 0x80;
  pages->clear();
  if (at == 0) [[unlikely]] return;
  uint32_t last = text_begin_;
  while (true) {
    ConstByteView page;
    if (!file.try_subview(at, kPage, &page)) [[unlikely]] return;
    const uint32_t count = page[kPage - 1];
    if (5 * count + 4 > kPage) [[unlikely]] return;
    if (le32_at(page, 0) != last) [[unlikely]] return;
    const uint32_t next = le32_at(page, count ? 4ull * count : 0);
    if (next < last || next > text_end_) [[unlikely]] return;
    if (!pages->push_back(static_cast<uint32_t>(at))) [[unlikely]] return;
    if (next == text_end_) return;
    last = next;
    at += kPage;
  }
}

// One page of character or paragraph formats: its runs become descriptors and its properties entries of chars_ or paras_. A page whose
// runs go backward, or past the text, or whose properties stand outside it, is passed over.
void Reader::wps4_fdp(ConstByteView file, uint32_t at, bool characters, uint32_t* last_limit) {
  static constexpr uint32_t kPage = 0x80;
  ConstByteView page;
  if (!file.try_subview(at, kPage, &page)) [[unlikely]] return;
  const uint32_t count = page[kPage - 1];
  if (4 + 5 * count > kPage) [[unlikely]] return;
  uint32_t limit = *last_limit;
  for (uint32_t i = 0; i <= count; ++i) {
    uint32_t pos = le32_at(page, 4ull * i);
    if (pos == 0) pos = text_begin_;
    if (pos > text_end_ || pos < limit) [[unlikely]] return;
    limit = pos;
  }
  for (uint32_t k = 0; k < count; ++k) {
    const uint32_t offset = page[4 * (count + 1) + k];
    if ((offset != 0 && offset < 4 + 5 * count) || offset > kPage - 1) [[unlikely]] return;
  }
  *last_limit = limit;
  uint32_t seen[kPage];
  for (uint32_t& entry : seen) entry = kNoProp;
  List<Fod>& fods = characters ? char_fods_ : para_fods_;
  for (uint32_t k = 0; k < count; ++k) {
    Fod fod;
    fod.pos = le32_at(page, 4ull * k);
    if (fod.pos == 0) fod.pos = text_begin_;
    const uint32_t offset = page[4 * (count + 1) + k];
    if (offset != 0 && seen[offset] != kNoProp) {
      fod.prop = seen[offset];
    } else if (offset != 0) {
      // A byte giving the size of what follows, then the properties.
      const uint32_t size = uint32_t{page[offset]} + 1;
      if (offset + size <= kPage - 1) {
        const ConstByteView prop = page.subview(offset + 1, size - 1);
        if (characters) {
          if (!chars_.push_back(wps4_char(prop))) [[unlikely]] return;
          fod.prop = static_cast<uint32_t>(chars_.count() - 1);
        } else {
          bool ok = true;
          const ParagraphStyle style = wps4_paragraph(prop, &ok);
          if (ok) {
            if (!paras_.push_back(style)) [[unlikely]] return;
            fod.prop = static_cast<uint32_t>(paras_.count() - 1);
          }
        }
        seen[offset] = fod.prop;
      }
    }
    if (!fods.push_back(fod)) [[unlikely]] return;
  }
}

// Character properties: flags (bold 1, italic 2, strikethrough 4), what is set, the font number, underline, the size in half points, the
// raised or lowered position, the background and text colour indexes, a DOS link number. Each byte is there only if those before it are.
CharProps Reader::wps4_char(ConstByteView prop) const {
  CharProps props;
  props.code_page = old_ ? dos_code_page_ : CodePage::Windows1252;
  props.style.family = old_ ? FontFamily::Mono : FontFamily::Serif;   // Courier for Works 2, Times New Roman after
  props.style.size = 24;
  uint8_t flags = 0, what = 0, font = 0, underline = 0, size = 0;
  if (prop.try_get(0, &flags)) {
    props.style.flags = static_cast<uint8_t>(((flags & 1) ? TextStyle::kBold : 0) | ((flags & 2) ? TextStyle::kItalic : 0) | ((flags & 4) ? TextStyle::kStrike : 0));
  }
  if (prop.try_get(1, &what)) props.special = (what & 2) ? 1 : 0;
  if (prop.try_get(2, &font)) {
    if (wps4_fonts_[font].present) props.style.family = wps4_fonts_[font].family;
    else if (old_) props.style.family = family_for_font_name(dos_font_name(font));
  }
  if (prop.try_get(3, &underline) && underline != 0) props.style.flags |= TextStyle::kUnderline;
  if (prop.try_get(4, &size) && size != 0) props.style.size = static_cast<uint16_t>(clamp32(size, TextStyle::kMinSize, TextStyle::kMaxSize));
  uint8_t background = 0, color = 0;
  if (prop.size() >= 8 && prop.try_get(6, &background) && prop.try_get(7, &color)) {
    if ((what & 0x80) || background || color) {
      if (dos_ && color < 7) props.style.color = kWps4DosColors[color];
      else if (!dos_ && color < 16) props.style.color = kWps4Colors[color];
    }
  }
  uint8_t link = 0;
  if (prop.size() >= 9 && prop.try_get(8, &link)) props.link = link;
  return props;
}

// Paragraph properties: three bytes, then codes each followed by its value: 0x05 alignment (0 left, 1 centre, 2 right, 3 justified),
// 0x0E a bullet, 0x11 the right indent, 0x12 (or 0x13) the left one, 0x14 the first line's (twips), 0x15 the line spacing (240 a line),
// 0x16 and 0x17 the space before and after (twips); 0x02, 0x07, 0x08, 0x09..0x0D, 0x10, 0x18, 0x1A and 0x1B one byte each (keeping
// together, borders, shading); 0x0F the tab stops. An unknown code ends the list.
ParagraphStyle Reader::wps4_paragraph(ConstByteView prop, bool* ok) const {
  ParagraphStyle style;
  *ok = true;
  if (prop.size() != 0 && prop.size() < 3) [[unlikely]] {
    *ok = false;
    return style;
  }
  int32_t left = 0, first = 0, after = 0, line = 100;
  bool bullet = false;
  uint64_t at = 3;
  while (at < prop.size()) {
    const uint8_t code = prop[at++];
    const uint64_t rest = prop.size() - at;
    bool known = true;
    switch (code) {
      case 0x02: case 0x07: case 0x08: case 0x09: case 0x0A: case 0x0B: case 0x0C: case 0x0D: case 0x10: case 0x18: case 0x1A: case 0x1B:
        if (rest < 1) [[unlikely]] known = false;
        else ++at;
        break;
      case 0x05: {
        if (rest < 1) [[unlikely]] { known = false; break; }
        constexpr Alignment kAlignments[4] = {Alignment::Left, Alignment::Center, Alignment::Right, Alignment::Justify};
        const uint8_t value = prop[at++];
        style.alignment = value < 4 ? kAlignments[value] : Alignment::Left;
        break;
      }
      case 0x0E:
        if (rest < 1) [[unlikely]] { known = false; break; }
        bullet = prop[at++] != 0;
        break;
      case 0x0F: {
        // A signed count of the bytes that follow it: a flag, the number of stops, their positions (two bytes each) and kinds.
        if (rest < 1) [[unlikely]] { known = false; break; }
        const int32_t size = static_cast<int8_t>(prop[at]);
        if (size < 2 || uint64_t(size) + 1 > rest) [[unlikely]] { known = false; break; }
        uint8_t stops = 0;
        (void)prop.try_get(at + 2, &stops);
        if (uint32_t(size) != 2 + 3u * stops) [[unlikely]] { known = false; break; }
        at += 1 + uint64_t(size);
        break;
      }
      case 0x11: case 0x12: case 0x13: case 0x14: case 0x15: case 0x16: case 0x17: {
        if (rest < 2) [[unlikely]] { known = false; break; }
        const int32_t value = static_cast<int16_t>(le16_at(prop, at));
        at += 2;
        if (code == 0x12 || code == 0x13) left = value;
        else if (code == 0x14) first = value;
        else if (code == 0x15) {
          // (lines of 240; libwps holds them between single and double)
          const int32_t percent = value ? static_cast<int32_t>(divide_rounded(int64_t{value} * 100, 240)) : 100;
          line = percent < 100 ? 100 : percent > 200 ? 200 : percent;
        } else if (code == 0x17) after = value;
        break;
      }
      default: known = false; break;
    }
    if (!known) break;
  }
  if (bullet) {
    style.list = ListKind::Bullet;
    // The bullet hangs where the first line starts; the model keeps that place.
    if (first < 0) {
      left += first;
      first = 0;
    }
  } else if (first + left < 0) {
    if (left < 0) left = 0;
    first = -left;
  }
  style.left_indent = static_cast<uint16_t>(clamp32(left, 0, ParagraphStyle::kMaxIndent));
  style.first_indent = static_cast<int16_t>(clamp32(first, -ParagraphStyle::kMaxIndent, ParagraphStyle::kMaxIndent));
  style.line_spacing = static_cast<uint16_t>(clamp32(line, ParagraphStyle::kMinLineSpacing, ParagraphStyle::kMaxLineSpacing));
  style.space_after = static_cast<uint16_t>(clamp32(after, 0, ParagraphStyle::kMaxSpace));
  return style;
}

// The main text, one byte a character: 0x0D 0x0A ends a paragraph (0x0D alone is passed over), 0x0B breaks a line, 0x0C a page, 0x09 is
// a tab, 0x11 a nonbreaking hyphen, 0x12 a nonbreaking space, 0x1F an optional hyphen (not shown); 0x01..0x08, 0x0E and 0x0F mark
// objects, fields, footnotes and links, which are passed over. Works 2 also has 0xCA for a nonbreaking space.
Status Reader::wps4_text(ConstByteView file, uint32_t begin, uint32_t end) {
  FodCursor characters(char_fods_), paragraphs(para_fods_);
  CharProps defaults;
  defaults.code_page = old_ ? dos_code_page_ : CodePage::Windows1252;
  defaults.style.family = old_ ? FontFamily::Mono : FontFamily::Serif;
  defaults.style.size = 24;
  if (end > file.size()) end = static_cast<uint32_t>(file.size());
  for (uint32_t pos = begin; pos < end; ++pos) {
    const uint8_t byte = file[pos];
    const uint32_t prop = characters.at(pos);
    const CharProps& props = prop < chars_.count() ? chars_[prop] : defaults;
    if (byte == 0x00 || byte == 0x0D) continue;
    start_paragraph(pos, paragraphs);
    Status status = Status::Ok;
    switch (byte) {
      case 0x0A: status = end_paragraph(props.style); break;
      case 0x0B: status = put(kLineBreakCodePoint, props.style); break;
      case 0x09: status = put('\t', props.style); break;
      case 0x0C: {
        const Status flushed = flush();
        if (flushed != Status::Ok) [[unlikely]] return flushed;
        status = page_break(props.style);
        break;
      }
      case 0x11: status = put(0x2011, props.style); break;
      case 0x12: status = put(0x00A0, props.style); break;
      case 0x01:   // a chart, a spreadsheet range or a picture of a DOS file link: libwps shows the link's name in a text box
      case 0x08:
      case 0x0E:
        if (props.special && !links_.empty() && (props.link < 0 || uint64_t(props.link) < links_.count())) {
          const Status flushed = flush();
          if (flushed != Status::Ok) [[unlikely]] return flushed;
          status = wps4_link(file, props);
        }
        break;
      default:
        if (byte < 0x20) break;   // (objects, fields, notes, links and other controls)
        if (old_ && byte == 0xCA) status = put(0x00A0, props.style);
        else status = put(decode_byte(byte, props.code_page), props.style);
        break;
    }
    if (status != Status::Ok) [[unlikely]] return status;
  }
  return finish_text();
}

// A DOS file link's name, as a paragraph of its own in the default style, "include <<NAME>>" (libwps puts that in a text box, then ends the
// paragraph).
Status Reader::wps4_link(ConstByteView file, const CharProps& props) {
  // (the names shown are limited to the size of the file, so that a file of link characters stays small)
  const DosLink link = links_[props.link < 0 ? 0 : uint64_t(props.link)];
  const uint64_t cost = 12 + (link.end > link.begin ? link.end - link.begin : 0);
  if (cost > nested_budget_) return Status::Ok;
  nested_budget_ -= cost;
  Status status = begin_object();
  if (status != Status::Ok) [[unlikely]] return status;
  TextStyle style;
  style.family = old_ ? FontFamily::Mono : FontFamily::Serif;
  style.size = 24;
  const CodePage code_page = old_ ? dos_code_page_ : CodePage::Windows1252;
  paragraph_style_ = ParagraphStyle();
  started_ = true;
  if (link.end <= link.begin) {
    status = put(' ', style);   // (a link without a name: libwps shows a space)
  } else {
    // "include <<name>>", as libwps (and Works) show a link
    for (char c : StringView("include ")) status = status == Status::Ok ? put(static_cast<uint8_t>(c), style) : status;
    if (status == Status::Ok) status = put(0x226A, style);
    for (uint32_t at = link.begin; status == Status::Ok && at < link.end; ++at) {
      const uint8_t byte = file[at];
      if (byte >= 0x20) status = put(decode_byte(byte, code_page), style);
    }
    if (status == Status::Ok) status = put(0x226B, style);
  }
  if (status != Status::Ok) [[unlikely]] return status;
  status = end_paragraph(style);
  started_ = false;
  return status;
}

Status Reader::read_wps4(ConstByteView file) {
  // libwps reads a header whose second byte is 0xFE and whose first is at most 7.
  if (file.size() < 0x100 || file[1] != 0xFE || file[0] > 7) [[unlikely]] return Status::InvalidData;
  const uint8_t version = file[0];
  dos_ = version == 1;
  old_ = version < 4;
  // The OEM code page a DOS file was written in (437 unless it says 850).
  dos_code_page_ = ((le16_at(file, 0x10) >> 4) & 0x7FF) == 850 ? CodePage::Dos850 : CodePage::Dos437;

  // The ends of the header, footer and main text; libwps keeps the main text as the zone after the first two, and when the limits do not
  // fit together, all of the text.
  int32_t limits[4];
  for (uint32_t i = 0; i < 4; ++i) limits[i] = static_cast<int32_t>(le32_at(file, 0x1A + 4ull * i));
  int64_t last = limits[0] < 0x100 ? 0x100 : limits[0];
  bool first = true, consistent = true;
  int64_t text_begin = 0, text_end = 0, main_begin = -1, main_end = -1;
  for (uint32_t i = 0; i < 3; ++i) {
    const int64_t zone_begin = last, zone_end = limits[i + 1];
    if (zone_end >= last) last = zone_end;
    if (zone_end <= zone_begin || zone_begin < 0x100) {
      if (zone_end != 0x100 && zone_end != -1) consistent = false;
      continue;
    }
    if (first) text_begin = zone_begin;
    first = false;
    text_end = zone_end;
    if (i == 2) {
      main_begin = zone_begin;
      main_end = zone_end;
    }
  }
  if (first) [[unlikely]] return Status::InvalidData;
  if (!consistent) {
    main_begin = text_begin;
    main_end = text_end;
  }
  if (main_begin < 0) [[unlikely]] return Status::InvalidData;
  uint64_t eof = le32_at(file, 0x2A);
  if (uint64_t(text_end) > eof) [[unlikely]] return Status::InvalidData;
  if (eof > file.size()) eof = file.size();
  if (uint64_t(text_end) > eof) [[unlikely]] return Status::InvalidData;
  text_begin_ = static_cast<uint32_t>(text_begin);
  text_end_ = static_cast<uint32_t>(text_end);

  // The table of places: BTEC, BTEP, SHdr, SFtr, DLINK, FTNp, FTNd, BKMK, FONT (an offset and a length each).
  struct Place {
    uint32_t begin = 0, length = 0;
  };
  Place places[9];
  for (uint32_t i = 0; i < 9; ++i) {
    const uint32_t begin = le32_at(file, 0x2E + 6ull * i), length = le16_at(file, 0x2E + 6ull * i + 4);
    if (length != 0 && uint64_t{begin} + length <= eof) places[i] = Place{begin, length};
  }
  const Place &btec = places[0], &btep = places[1], &ftnp = places[5], &ftnd = places[6], &fonts = places[8];

  nested_budget_ = file.size();
  // The DOS file links: records of 44 bytes, each of a kind (0x01 a chart, 0x40 a spreadsheet range, 0x81 a picture, which has its size
  // first) and a name ending with a zero.
  const Place& dlink = places[4];
  if (dlink.length != 0 && dlink.length % 44 == 0) {
    for (uint64_t at = dlink.begin; at + 44 <= uint64_t{dlink.begin} + dlink.length; at += 44) {
      const uint8_t kind = file[at + 10];
      DosLink link;
      const uint64_t name = kind == 0x81 ? at + 20 : at + 12;
      if (kind == 0x81 || kind == 0x40 || kind == 0x01) {
        uint64_t end = name;
        while (end < at + 44 && file[end] != 0) ++end;
        link.begin = static_cast<uint32_t>(name);
        link.end = static_cast<uint32_t>(end);
      }
      if (!links_.push_back(link)) [[unlikely]] return Status::OutOfMemory;
    }
  }

  // The font table: a number, a byte, the length of the name and the name (of which libwps keeps the characters ' ' to 'z').
  if (fonts.length != 0) {
    ConstByteView table = file.subview(fonts.begin, fonts.length);
    uint64_t at = 0;
    while (at + 3 <= table.size()) {
      const uint8_t number = table[at], length = table[at + 2];
      at += 3;
      if (length > table.size() - at) [[unlikely]] break;
      char name[256];
      uint32_t kept = 0;
      for (uint32_t i = 0; i < length; ++i) {
        const char c = static_cast<char>(table[at + i]);
        if (c >= ' ' && c <= 'z') name[kept++] = c;
      }
      at += length;
      if (wps4_fonts_[number].present) continue;
      wps4_fonts_[number].present = true;
      wps4_fonts_[number].family = family_for_font_name(StringView(name, kept));
    }
  }

  // The formats.
  List<uint32_t> pages(scratch_);
  const uint64_t after_text = (uint64_t{text_end_} + 0x7F) / 0x80 * 0x80;
  wps4_pages(file, btec.begin, btec.length, after_text, &pages);
  uint32_t limit = 0, last_char_page = 0;
  for (uint32_t page : pages) {
    wps4_fdp(file, page, true, &limit);
    last_char_page = page;
  }
  wps4_pages(file, btep.begin, btep.length, last_char_page ? uint64_t{last_char_page} + 0x80 : 0, &pages);
  limit = 0;
  for (uint32_t page : pages) wps4_fdp(file, page, false, &limit);
  if (scratch_.failed()) [[unlikely]] return Status::OutOfMemory;

  // Footnotes: their texts follow the main text, which ends where the first one starts.
  if (ftnp.length != 0 && ftnd.length != 0) {
    List<uint32_t> note_places(scratch_), definitions(scratch_);
    List<int64_t> values(scratch_);
    if (wps4_plc(file, ftnp.begin, ftnp.length, true, &note_places, &values) && wps4_plc(file, ftnd.begin, ftnd.length, true, &definitions, &values) &&
        note_places.count() == definitions.count() && definitions.count() > 1) {
      uint32_t earliest = definitions[0];
      for (uint64_t i = 0; i + 1 < definitions.count(); ++i) earliest = definitions[i] < earliest ? definitions[i] : earliest;
      if (earliest > uint64_t(main_begin) && earliest < uint64_t(main_end)) main_end = earliest;
    }
    if (scratch_.failed()) [[unlikely]] return Status::OutOfMemory;
  }
  return wps4_text(file, static_cast<uint32_t>(main_begin), static_cast<uint32_t>(main_end));
}

// --- Works 5-9 ------------------------------------------------------------------------------------------------------------------------
//
// CONTENTS begins with "CHNKWKS " (Works 6-9; "CHNKINK " for Works 5), the number of chunks at 0x0C, and from 0x18 the chunk index:
// blocks of a 16-bit word, the count of entries in the block, the offset of the next block (or 0xFFFFFFFF), then 24-byte entries: their
// size, a name, an id, two words, a type, the chunk's offset and length (longer entries end with a name).

void Reader::wps8_index(ConstByteView contents) {
  uint32_t remaining = le16_at(contents, 0x0C);
  uint64_t block = 0x18;
  for (uint32_t blocks = 0; remaining > 0 && blocks < kWorksMaxChunks; ++blocks) {
    if (block + 8 > contents.size()) [[unlikely]] return;
    uint32_t local = le16_at(contents, block + 2);
    const uint32_t next = le32_at(contents, block + 4);
    if (local > 0x20 || (next != 0xFFFFFFFFu && next < block)) [[unlikely]] return;
    uint64_t at = block + 8;
    while (remaining > 0 && local > 0) {
      const uint32_t size = le16_at(contents, at);
      if (at + size > contents.size() || size < 10) [[unlikely]] return;
      --remaining;
      --local;
      const uint64_t entry_start = at;
      at += size;
      if (size < 0x18) [[unlikely]] continue;
      Chunk chunk;
      bool good = true;
      for (uint32_t i = 0; i < 4; ++i) {
        const uint8_t c = contents[entry_start + 2 + i];
        good &= c == 0 || c == 0x20 || (c >= 41 && c <= 90);
        chunk.name[i] = static_cast<char>(c);
        chunk.type[i] = static_cast<char>(contents[entry_start + 12 + i]);
      }
      if (!good) [[unlikely]] continue;
      chunk.id = le16_at(contents, entry_start + 6);
      chunk.begin = le32_at(contents, entry_start + 16);
      chunk.length = le32_at(contents, entry_start + 20);
      if (uint64_t{chunk.begin} + chunk.length > contents.size()) [[unlikely]] continue;
      if (chunks_.count() >= kWorksMaxChunks || !chunks_.push_back(chunk)) [[unlikely]] return;
    }
    if (next == 0xFFFFFFFFu) return;
    block = next;
  }
}

// The first chunk of that name in the index (as libwps, which keeps them in a map by name, finds it).
const Chunk* Reader::chunk(const char (&name)[5]) const {
  for (const Chunk& entry : chunks_)
    if (entry.named(name)) return &entry;
  return nullptr;
}

// FONT: its size less 20, the number of fonts, two words, "\0ONT", then the offsets of the fonts (from 0x14) and the fonts: a count of
// UTF-16 units, the name, and four bytes (a word, the font's family and pitch).
void Reader::wps8_fonts(ConstByteView contents) {
  const Chunk* entry = chunk("FONT");
  if (!entry || !entry->typed("FONT") || entry->length < 20) return;
  const ConstByteView table = contents.subview(entry->begin, entry->length);
  const uint64_t size = le32_at(table, 0), count = le32_at(table, 4);
  if (count * 4 > size || size > entry->length - 20 || count > kWorksMaxFonts) [[unlikely]] return;
  uint64_t at = 20 + 4 * count;
  while (font_names_.count() < count) {
    if (at + 6 > table.size()) [[unlikely]] break;
    const uint64_t units = le16_at(table, at);
    if (at + 2 * units + 6 > table.size()) [[unlikely]] break;
    String name(scratch_);
    for (uint64_t i = 0; i < units; ++i) {
      const char c = static_cast<char>(le16_at(table, at + 2 + 2 * i) & 0xFF);
      if (!name.append(StringView(&c, 1))) [[unlikely]] return;
    }
    if (!font_names_.push_back(static_cast<String&&>(name))) [[unlikely]] return;
    at += 2 * units + 6;
  }
}

// The formatting pages of characters (FDPC) or paragraphs (FDPP): those the bin tables (BTEC, BTEP: PLCs of text positions and page
// offsets) list, or failing that every chunk of that name.
void Reader::wps8_pages(ConstByteView contents, bool characters, List<Chunk>* pages) {
  pages->clear();
  const char(&bin)[5] = characters ? "BTEC" : "BTEP";
  const char(&fdp)[5] = characters ? "FDPC" : "FDPP";
  List<const Chunk*> tables(scratch_);
  for (const Chunk& entry : chunks_) {
    if (!entry.named(bin) || !entry.typed("PLC ")) continue;
    // (in the order of their ids)
    uint64_t at = tables.count();
    while (at > 0 && tables[at - 1]->id > entry.id) --at;
    if (!tables.insert(at, &entry)) [[unlikely]] return;
  }
  bool ok = tables.count() != 0;
  for (uint64_t i = 1; i < tables.count(); ++i) ok &= tables[i - 1]->id != tables[i]->id;
  for (uint64_t t = 0; ok && t < tables.count(); ++t) {
    const Chunk& table = *tables[t];
    if (table.length < 16) [[unlikely]] {
      ok = false;
      break;
    }
    const ConstByteView plc = contents.subview(table.begin, table.length);
    const uint64_t count = le32_at(plc, 0), data_size = le32_at(plc, 4);
    // (the positions are not needed here: the pages hold their own; the offsets take 1, 2 or 4 bytes)
    const bool sized = data_size == 1 || data_size == 2 || data_size == 4;
    if (count == 0 || !sized || 4 * count + 16 + data_size * count != table.length) [[unlikely]] {
      ok = false;
      break;
    }
    const uint64_t values = 12 + 4 * (count + 1);
    for (uint64_t i = 0; i < count; ++i) {
      const uint32_t offset = data_size == 1 ? plc[values + i] : data_size == 2 ? le16_at(plc, values + 2 * i) : le32_at(plc, values + 4 * i);
      const Chunk* page = nullptr;
      for (const Chunk& entry : chunks_) {
        if (entry.named(fdp) && entry.begin == offset) {
          page = &entry;
          break;
        }
      }
      if (offset == 0 || !page) [[unlikely]] {
        ok = false;
        break;
      }
      if (!pages->push_back(*page)) [[unlikely]] return;
    }
  }
  if (ok) return;
  pages->clear();
  for (const Chunk& entry : chunks_)
    if (entry.named(fdp) && entry.typed(fdp) && !pages->push_back(entry)) [[unlikely]] return;
}

// A formatting page of Works 5-9: the count of runs, a word, the runs' starting offsets in CONTENTS (and the end of the last), then for
// each run the offset in the page of its properties: a word giving their size (counting itself) and a property list.
void Reader::wps8_fdp(ConstByteView contents, const Chunk& entry, bool characters, uint32_t* last_limit) {
  const ConstByteView page = contents.subview(entry.begin, entry.length);
  if (page.size() < 8) [[unlikely]] return;
  const uint64_t count = le16_at(page, 0);
  if (8 + 6 * count > page.size()) [[unlikely]] return;
  uint32_t limit = *last_limit;
  for (uint64_t i = 0; i <= count; ++i) {
    uint32_t pos = le32_at(page, 4 + 4 * i);
    if (pos == 0) pos = text_begin_;
    if (pos > text_end_ || pos < limit) [[unlikely]] return;
    limit = pos;
  }
  const uint64_t offsets = 4 + 4 * (count + 1);
  for (uint64_t k = 0; k < count; ++k) {
    const uint32_t offset = le16_at(page, offsets + 2 * k);
    if ((offset != 0 && offset < 8 + 6 * count) || offset > page.size()) [[unlikely]] return;
  }
  *last_limit = limit;
  List<Fod>& fods = characters ? char_fods_ : para_fods_;
  uint64_t first_new = fods.count();
  for (uint64_t k = 0; k < count; ++k) {
    Fod fod;
    fod.pos = le32_at(page, 4 + 4 * k);
    if (fod.pos == 0) fod.pos = text_begin_;
    const uint32_t offset = le16_at(page, offsets + 2 * k);
    // (runs of this page with the same properties share them)
    bool shared = false;
    for (uint64_t j = 0; j < k && offset != 0; ++j) {
      if (le16_at(page, offsets + 2 * j) == offset) {
        fod.prop = fods[first_new + j].prop;
        shared = true;
        break;
      }
    }
    if (!shared && offset != 0) {
      const uint32_t size = le16_at(page, offset);
      ConstByteView block;
      // libwps reads a list only when its size is even (and, for characters, not 1 or 2 short of anything).
      if (size >= 2 && page.try_subview(offset + 2, size - 2, &block) && (block.size() & 1) == 0) {
        if (characters) {
          if (!chars_.push_back(wps8_char(block))) [[unlikely]] return;
          fod.prop = static_cast<uint32_t>(chars_.count() - 1);
        } else {
          if (!paras_.push_back(wps8_paragraph(block))) [[unlikely]] return;
          fod.prop = static_cast<uint32_t>(paras_.count() - 1);
        }
      }
    }
    if (!fods.push_back(fod)) [[unlikely]] return;
  }
}

// Character properties: 0x00 what the character marks (3 a footnote, 4 an endnote, 5 a field, 2 an object), 0x02 bold, 0x03 italic, 0x0C
// the size (EMU), 0x10 strikethrough, 0x1E underline (its kind), 0x24 the font (a nested list whose first item is the font's number),
// 0x2E the colour (0x00BBGGRR). Without them a character is Times New Roman 10 pt.
CharProps Reader::wps8_char(ConstByteView block) const {
  CharProps props;
  props.style.family = FontFamily::Serif;
  props.style.size = 20;
  for_each_item(block, [&](const Item& item) {
    if (!kind_fits(kCharKinds, item)) return;
    switch (item.id) {
      case 0x00: props.special = static_cast<uint8_t>(item.value); break;
      case 0x02: if (item.kind == 0x0A) props.style.flags |= TextStyle::kBold; break;
      case 0x03: if (item.kind == 0x0A) props.style.flags |= TextStyle::kItalic; break;
      case 0x10: if (item.kind == 0x0A) props.style.flags |= TextStyle::kStrike; break;
      case 0x1E: props.style.flags |= TextStyle::kUnderline; break;
      case 0x0C:
        props.style.size = static_cast<uint16_t>(clamp32(divide_rounded(item.value, kEmuPerHalfPoint), TextStyle::kMinSize, TextStyle::kMaxSize));
        break;
      case 0x2E: {
        const uint32_t bgr = static_cast<uint32_t>(item.value);
        props.style.color = 0xFF000000u | ((bgr & 0xFF) << 16) | (bgr & 0xFF00) | ((bgr >> 16) & 0xFF);
        break;
      }
      case 0x24: {
        bool first = true;
        for_each_item(item.nested, [&](const Item& font) {
          if (first && font.kind == 0x18) {
            const uint32_t index = static_cast<uint8_t>(font.value);
            if (index < font_names_.count()) props.style.family = family_for_font_name(font_names_[index].view());
          }
          first = false;
        });
        break;
      }
      default: break;
    }
  });
  return props;
}

// Paragraph properties: 0x03 a bullet, 0x04 the alignment (0 left, 1 right, 2 centre, 3 justified), 0x0C the first line's indent, 0x0D
// the left one, 0x0E the right one, 0x12 and 0x13 the space before and after (EMU), 0x14 the numbering (its style in the low word: 2..6
// numbers, letters or roman numerals; 0 none) or the bullet's character, 0x15 the first number, 0x34 the line spacing.
ParagraphStyle Reader::wps8_paragraph(ConstByteView block) const {
  ParagraphStyle style;
  int64_t left = 0, first = 0, after = 0, line = 100;
  ListKind list = ListKind::None;
  for_each_item(block, [&](const Item& item) {
    if (!kind_fits(kParagraphKinds, item)) return;
    switch (item.id) {
      case 0x03:
        if (item.value == 1 || item.value == 2) list = ListKind::Bullet;
        break;
      case 0x04: {
        constexpr Alignment kAlignments[4] = {Alignment::Left, Alignment::Right, Alignment::Center, Alignment::Justify};
        style.alignment = item.value >= 0 && item.value < 4 ? kAlignments[item.value] : Alignment::Left;
        break;
      }
      case 0x0C: first = divide_rounded(item.value, kEmuPerTwip); break;
      case 0x0D: left = divide_rounded(item.value, kEmuPerTwip); break;
      case 0x13: after = divide_rounded(item.value, kEmuPerTwip); break;
      case 0x14: {
        const int64_t suffix = item.value >> 16, kind = item.value & 0xFFFF;
        if (item.value != 0 && suffix >= 0 && suffix < 5 && kind <= 6) list = kind == 0 ? ListKind::None : ListKind::Number;
        break;
      }
      case 0x32:   // (libwps then reads the tabs' list as a line spacing of one line)
        line = 100;
        break;
      case 0x34: {
        const int64_t percent = divide_rounded(item.value * 100, kEmuSingleLine);
        line = percent < 50 ? 100 : percent;
        break;
      }
      default: break;
    }
  });
  style.list = list;
  if (list != ListKind::None && first < 0) {
    // The bullet or number hangs where the first line starts; the model keeps that place.
    left += first;
    first = 0;
  }
  style.left_indent = static_cast<uint16_t>(clamp32(left, 0, ParagraphStyle::kMaxIndent));
  style.first_indent = static_cast<int16_t>(clamp32(first, -ParagraphStyle::kMaxIndent, ParagraphStyle::kMaxIndent));
  style.line_spacing = static_cast<uint16_t>(clamp32(line, ParagraphStyle::kMinLineSpacing, ParagraphStyle::kMaxLineSpacing));
  style.space_after = static_cast<uint16_t>(clamp32(after, 0, ParagraphStyle::kMaxSpace));
  return style;
}

// STRS, a PLC dividing TEXT into stories: for each its length in characters (from the previous one's end) and a property list whose item
// 0 is its kind (1 the main text, 2 footnotes, 3 endnotes, 5 tables and text boxes, 6 the header, 7 the footer; a story without one is
// of the kind before it). Without a usable STRS, all of TEXT is the main text (as libwps reads it).
void Reader::wps8_zones(ConstByteView contents) {
  zones_.clear();
  const Chunk* entry = chunk("STRS");
  bool ok = entry && entry->typed("PLC ") && entry->length >= 16;
  if (ok) {
    const ConstByteView plc = contents.subview(entry->begin, entry->length);
    const uint64_t count = le32_at(plc, 0);
    ok = count <= kWorksMaxChunks && 16 + 4 * count <= plc.size();
    uint64_t start = text_begin_;
    uint64_t at = 12 + 4 * (count + 1);
    int64_t kind = -1;
    for (uint64_t i = 0; ok && i < count; ++i) {
      const uint64_t zone_begin = start, zone_end = start + 2ull * le32_at(plc, 12 + 4 * i);
      start = zone_end;
      const uint32_t size = le16_at(plc, at);
      ConstByteView block;
      if (zone_end > text_end_ || size < 2 || !plc.try_subview(at + 2, size - 2, &block)) [[unlikely]] {
        ok = false;
        break;
      }
      at += size;
      for_each_item(block, [&](const Item& item) {
        if (item.id == 0 && item.kind == 0x22) kind = item.value;
      });
      Zone zone;
      zone.begin = static_cast<uint32_t>(zone_begin);
      zone.end = static_cast<uint32_t>(zone_end);
      zone.kind = kind;
      if (!zones_.push_back(zone)) [[unlikely]] return;
    }
  }
  bool has_main = false;
  for (const Zone& zone : zones_) has_main |= zone.kind == 1 && zone.end > zone.begin;
  if (ok && has_main) return;
  zones_.clear();
  Zone all;
  all.begin = text_begin_;
  all.end = text_end_;
  all.kind = 1;
  (void)zones_.push_back(all);
}

// The positions of a PLC whose positions count characters from the start of a story (or of all TEXT when there is no such story); one
// outside the story becomes 0, as libwps makes it. False if the PLC is too short for them.
bool Reader::wps8_plc_positions(ConstByteView plc, uint32_t story, uint32_t count, List<uint32_t>* positions) {
  positions->clear();
  uint64_t begin = text_begin_, end = text_end_;
  if (story < zones_.count()) {
    begin = zones_[story].begin;
    end = zones_[story].end;
  }
  if (12 + 4 * (uint64_t{count} + 1) > plc.size()) [[unlikely]] return false;
  for (uint64_t i = 0; i <= count; ++i) {
    const uint64_t pos = 2ull * le32_at(plc, 12 + 4 * i) + begin;
    if (!positions->push_back(pos >= begin && pos <= end ? static_cast<uint32_t>(pos) : 0)) [[unlikely]] return false;
  }
  return true;
}

// EOBJ, PLCs of the objects of a story (the chunk's id): at each position, a property list of the object's kind (item 0: 2 a picture, 3
// a table), size (1, 2) and number (3). An item left out keeps the value of the object before; the first object at a position counts.
void Reader::wps8_objects(ConstByteView contents) {
  for (const Chunk& entry : chunks_) {
    if (!entry.named("EOBJ") || !entry.typed("PLC ") || entry.length < 16) continue;
    const ConstByteView plc = contents.subview(entry.begin, entry.length);
    const uint64_t count = le32_at(plc, 0);
    if (count > kWorksMaxChunks || 4 * count + 16 > plc.size()) [[unlikely]] continue;
    List<uint32_t> positions(scratch_);
    if (!wps8_plc_positions(plc, entry.id, static_cast<uint32_t>(count), &positions)) [[unlikely]] continue;
    Object current;
    uint64_t at = 12 + 4 * (count + 1);
    for (uint64_t i = 0; i < count; ++i) {
      const uint32_t size = le16_at(plc, at);
      ConstByteView block;
      if (size < 2 || !plc.try_subview(at + 2, size - 2, &block)) [[unlikely]] break;
      at += size;
      for_each_item(block, [&](const Item& item) {
        if (item.id == 0 && item.kind == 0x1A) current.type = item.value;
        else if (item.id == 3 && item.kind == 0x22) current.id = item.value;
      });
      current.pos = positions[i];
      // (kept sorted by position; the first object at a position counts)
      uint64_t low = 0, high = objects_.count();
      while (low < high) {
        const uint64_t middle = low + (high - low) / 2;
        if (objects_[middle].pos < current.pos) low = middle + 1;
        else high = middle;
      }
      if (low < objects_.count() && objects_[low].pos == current.pos) continue;
      if (objects_.count() >= kWorksMaxChunks) [[unlikely]] return;
      if (!objects_.insert(low, current)) [[unlikely]] return;
    }
  }
}

// TCD, for the table of a story (the chunk's id), a PLC of the positions where its cells end.
void Reader::wps8_cell_ends(ConstByteView contents) {
  for (const Chunk& entry : chunks_) {
    if (!entry.named("TCD ") || !entry.typed("PLC ") || entry.length < 16) continue;
    const ConstByteView plc = contents.subview(entry.begin, entry.length);
    const uint64_t count = le32_at(plc, 0);
    uint64_t data_size = le32_at(plc, 4);
    if (count > kWorksMaxChunks) [[unlikely]] continue;
    if (4 * count + 16 + data_size * count != plc.size()) data_size = 0;
    if (4 * count + 16 + data_size * count > plc.size()) [[unlikely]] continue;
    List<uint32_t> positions(scratch_);
    if (!wps8_plc_positions(plc, entry.id, static_cast<uint32_t>(count), &positions)) [[unlikely]] continue;
    if (tcd_positions_.count() + positions.count() > (uint64_t{1} << 20)) [[unlikely]] return;
    CellEnds ends;
    ends.story = entry.id;
    ends.first = static_cast<uint32_t>(tcd_positions_.count());
    ends.count = static_cast<uint32_t>(positions.count());
    for (uint32_t position : positions)
      if (!tcd_positions_.push_back(position)) [[unlikely]] return;
    // (a later table of the same story replaces the earlier)
    bool replaced = false;
    for (CellEnds& other : cell_ends_) {
      if (other.story == ends.story) {
        other = ends;
        replaced = true;
      }
    }
    if (!replaced && !cell_ends_.push_back(ends)) [[unlikely]] return;
  }
}

// FRAM: the frames, each a property list: 0 its page, 1 its kind, 6 and 7 its size, 0x11 the object it shows (three numbers: the object,
// 0, 0), 0x18 its story (a story of tables and text boxes, or the header or footer it is), 0x2A its table.
void Reader::wps8_frames(ConstByteView contents) {
  static constexpr uint8_t kKinds[0x31] = {
      0x1A, 0x12, 0x12, 0x02, 0x22, 0x22, 0x22, 0x22, 0x22, 0x22, 0x22, 0, 0, 0, 0, 0,
      0x2A, 0x82, 0, 0x12, 0x12, 0, 0x2A, 0x02, 0x22, 0x22, 0x12, 0x22, 0, 0x22, 0x22, 0x22,
      0x22, 0, 0, 0, 0, 0, 0x22, 0, 0, 0, 0x22, 0, 0x1A, 0x1A, 0x22, 0x02, 0x22,
  };
  for (const Chunk& entry : chunks_) {
    if (!entry.named("FRAM") || !entry.typed("FRAM") || entry.length < 2) continue;
    const ConstByteView table = contents.subview(entry.begin, entry.length);
    const int32_t count = static_cast<int16_t>(le16_at(table, 0));
    if (count < 0 || uint64_t(count) * 2 > table.size()) [[unlikely]] continue;
    uint64_t at = 2;
    for (int32_t i = 0; i < count; ++i) {
      const int32_t size = static_cast<int16_t>(le16_at(table, at));
      ConstByteView block;
      if (at + 2 > table.size() || size < 2 || !table.try_subview(at + 2, uint64_t(size) - 2, &block)) [[unlikely]] break;
      at += uint64_t(size);
      Frame frame;
      for_each_item(block, [&](const Item& item) {
        if (item.id >= sizeof(kKinds) || kKinds[item.id] != item.compared()) return;
        switch (item.id) {
          case 0x00: {
            const int64_t page = static_cast<int16_t>(item.value);
            if (page <= 100) frame.page = page > 0 ? page + 1 : page;
            break;
          }
          case 0x01: frame.kind = item.value; break;
          case 0x06: frame.width = item.value; break;
          case 0x07: frame.height = item.value; break;
          case 0x11: {
            // (an array: a zero word, then 32-bit numbers)
            const ConstByteView values = item.nested;
            if (values.size() < 2 || (values.size() - 2) % 4 != 0) break;
            const bool can_have_id = frame.kind == 12 || frame.kind == 8;
            if (can_have_id && values.size() == 14 && le32_at(values, 6) == 0 && le32_at(values, 10) == 0)
              frame.object = static_cast<int32_t>(le32_at(values, 2));
            break;
          }
          case 0x18: {
            if (item.value < 0 || uint64_t(item.value) >= zones_.count()) break;
            const int64_t kind = zones_[item.value].kind;
            if ((kind == 6 && frame.kind == 6) || (kind == 7 && frame.kind == 7) || kind == 5) frame.story = item.value;
            break;
          }
          case 0x2A:
            if (frame.kind == 12) frame.table = static_cast<int16_t>(item.value);
            break;
          default: break;
        }
      });
      if (frames_.count() >= kWorksMaxChunks || !frames_.push_back(frame)) [[unlikely]] return;
    }
  }
}

// MCLD: the tables. Their count, their numbers, then for each a property list, the count of its cells (at most 100) and a property list
// for each cell: 0..3 its box (top, left, bottom, right), 4 and 5 its size in EMU.
void Reader::wps8_tables(ConstByteView contents) {
  for (const Chunk& entry : chunks_) {
    if (!entry.named("MCLD") || !entry.typed("MCLD") || entry.length < 24) continue;
    const ConstByteView chunk_bytes = contents.subview(entry.begin, entry.length);
    const int64_t count = static_cast<int32_t>(le32_at(chunk_bytes, 4));
    if ((6 + count) * 4 > int64_t(chunk_bytes.size())) [[unlikely]] continue;
    const uint64_t ids = 8;
    uint64_t at = 8 + 4 * uint64_t(count > 0 ? count : 0);
    for (int64_t number = 0; at != chunk_bytes.size(); ++number) {
      if (at + 16 > chunk_bytes.size()) [[unlikely]] break;
      const int32_t size = static_cast<int16_t>(le16_at(chunk_bytes, at));
      if (size < 2 || at + uint64_t(size) > chunk_bytes.size()) [[unlikely]] break;
      at += uint64_t(size);
      const int64_t cell_count = static_cast<int32_t>(le32_at(chunk_bytes, at));
      at += 4;
      if (cell_count < 0 || cell_count > 100) [[unlikely]] break;
      Table table;
      table.id = number < count ? static_cast<int32_t>(le32_at(chunk_bytes, ids + 4 * uint64_t(number))) : -1;
      table.first = static_cast<uint32_t>(cells_.count());
      bool ok = true;
      for (int64_t c = 0; c < cell_count; ++c) {
        const int32_t cell_size = static_cast<int16_t>(le16_at(chunk_bytes, at));
        ConstByteView block;
        if (cell_size < 2 || !chunk_bytes.try_subview(at + 2, uint64_t(cell_size) - 2, &block)) [[unlikely]] {
          ok = false;
          break;
        }
        at += uint64_t(cell_size);
        Cell cell;
        for_each_item(block, [&](const Item& item) {
          if (item.id <= 5 && item.kind == 0x22) {
            if (item.id < 4) cell.box[item.id] = item.value;
            else cell.size[item.id - 4] = item.value;
          }
        });
        if (cells_.count() >= (uint64_t{1} << 16) || !cells_.push_back(cell)) [[unlikely]] return;
      }
      if (!ok) break;
      table.count = static_cast<uint32_t>(cells_.count()) - table.first;
      if (table.id < 0) continue;
      bool replaced = false;
      for (Table& other : tables_) {
        if (other.id == table.id) {
          other = table;
          replaced = true;
        }
      }
      if (!replaced && (tables_.count() >= kWorksMaxChunks || !tables_.push_back(table))) [[unlikely]] return;
    }
  }
}

// The order cells are read in: row by row, as libwps lays them on a grid from their boxes (scaled by the ratio of their sizes to their
// boxes; edges within 2 points are one). False if they do not make a grid (overlapping, or out of it): libwps then reads them in their
// order in the file.
bool Reader::wps8_cell_order(const Table& table, List<uint32_t>* order) {
  order->clear();
  const uint32_t n = table.count;
  if (n == 0) return false;
  // The scale, in hundredths of a point per unit of the boxes: 72 * (sum of sizes in inches) / (sum of box sizes), or 1 point.
  int64_t real[2] = {0, 0}, data[2] = {0, 0};
  auto clamp_box = [](int64_t value) { return value < -(int64_t{1} << 24) ? -(int64_t{1} << 24) : value > (int64_t{1} << 24) ? (int64_t{1} << 24) : value; };
  for (uint32_t c = 0; c < n; ++c) {
    const Cell& cell = cells_[table.first + c];
    for (uint32_t d = 0; d < 2; ++d) {
      real[d] += cell.size[d];
      data[d] += clamp_box(cell.box[d == 0 ? 3 : 2]) - clamp_box(cell.box[d == 0 ? 1 : 0]);
    }
  }
  // (cells' minimum and maximum in each dimension: x is left/right, y top/bottom)
  auto scaled = [&](const Cell& cell, uint32_t d, bool max) {
    const int64_t value = clamp_box(cell.box[d == 0 ? (max ? 3 : 1) : (max ? 2 : 0)]);
    return data[d] > 0 ? value * (real[d] / 127) / data[d] : value * 100;
  };
  constexpr int64_t kNear = 200;   // 2 points
  List<int64_t> edges[2] = {List<int64_t>(scratch_), List<int64_t>(scratch_)};
  for (uint32_t d = 0; d < 2; ++d) {
    // The edges sorted: by position, then maxima before minima, then smaller cells first, then the cells' order.
    struct Point {
      int64_t pos, size;
      uint32_t which, cell;
    };
    List<Point> points(scratch_);
    for (uint32_t c = 0; c < n; ++c) {
      const Cell& cell = cells_[table.first + c];
      const int64_t low = scaled(cell, d, false), high = scaled(cell, d, true);
      if (!points.push_back(Point{low, high - low, 0, c}) || !points.push_back(Point{high, high - low, 1, c})) [[unlikely]] return false;
    }
    for (uint64_t i = 1; i < points.count(); ++i) {
      const Point point = points[i];
      uint64_t j = i;
      auto before = [](const Point& a, const Point& b) {
        if (a.pos != b.pos) return a.pos < b.pos;
        if (a.which != b.which) return a.which > b.which;
        if (a.size != b.size) return a.size < b.size;
        return a.cell < b.cell;
      };
      while (j > 0 && before(point, points[j - 1])) {
        points[j] = points[j - 1];
        --j;
      }
      points[j] = point;
    }
    int64_t max_possible = 0;
    bool first = true;
    for (const Point& point : points) {
      if (first || point.pos > max_possible) {
        first = false;
        if (!edges[d].push_back(point.pos)) [[unlikely]] return false;
        max_possible = point.pos + kNear;
      }
      if (point.which == 0 && point.pos - kNear < max_possible) max_possible = point.pos;
    }
  }
  const uint64_t columns = edges[0].count() - 1, rows = edges[1].count() - 1;
  if (columns == 0 || rows == 0 || columns * rows > 10000) return false;
  List<int32_t> grid(scratch_);
  for (uint64_t i = 0; i < columns * rows; ++i)
    if (!grid.push_back(-1)) [[unlikely]] return false;
  for (uint32_t c = 0; c < n; ++c) {
    const Cell& cell = cells_[table.first + c];
    uint64_t place[2], span[2];
    for (uint32_t d = 0; d < 2; ++d) {
      const List<int64_t>& pos = edges[d];
      const uint64_t count = pos.count();
      const int64_t low = scaled(cell, d, false), high = scaled(cell, d, true);
      uint64_t i = 0;
      while (i + 1 < count && pos[i + 1] < low) ++i;
      while (i + 1 < count && pos[i] + pos[i + 1] < 2 * low) ++i;
      place[d] = i;
      while (i + 1 < count && pos[i + 1] < high) ++i;
      if (i + 1 < count && pos[i] + pos[i + 1] < 2 * high) ++i;
      span[d] = i - place[d];
      if (span[d] == 0 && high != low) return false;
      for (uint32_t k = 0; k < 2; ++k) {
        if (span[d] > 1 && pos[place[d]] + kNear > pos[place[d] + 1]) {
          --span[d];
          ++place[d];
        }
      }
    }
    for (uint64_t x = place[0]; x < place[0] + span[0]; ++x) {
      if (x >= columns) return false;
      for (uint64_t y = place[1]; y < place[1] + span[1]; ++y) {
        if (y >= rows) return false;
        int32_t& slot = grid[y * columns + x];
        if (slot != -1) return false;
        slot = x == place[0] && y == place[1] ? static_cast<int32_t>(c) : -2;
      }
    }
  }
  for (int32_t slot : grid)
    if (slot >= 0 && !order->push_back(static_cast<uint32_t>(slot))) [[unlikely]] return false;
  return true;
}

// A story's text (a text box's, or a table's without its cells), its last paragraph ending with it.
Status Reader::wps8_story(ConstByteView contents, uint32_t story, uint32_t depth) {
  if (story >= zones_.count()) [[unlikely]] return Status::Ok;
  zones_[story].used = true;
  const Zone zone = zones_[story];
  const Status status = wps8_text(contents, zone.begin, zone.end, depth, false);
  if (status != Status::Ok) [[unlikely]] return status;
  return close_paragraph();
}

// A table's cell: its text between the end of the cell before (and the character marking it) and its own end; without cell ends, the
// first cell is the whole story. An empty cell is an empty paragraph.
Status Reader::wps8_cell(ConstByteView contents, uint32_t story, uint32_t cell, uint32_t depth) {
  if (story >= zones_.count()) [[unlikely]] return empty_paragraph();
  const CellEnds* ends = nullptr;
  for (const CellEnds& entry : cell_ends_)
    if (entry.story == story) ends = &entry;
  uint64_t begin = 0, end = 0;
  if (!ends) {
    if (cell == 0) {
      begin = zones_[story].begin;
      end = zones_[story].end;
      zones_[story].used = true;
    }
  } else if (cell < ends->count) {
    zones_[story].used = true;
    begin = cell ? uint64_t{tcd_positions_[ends->first + cell - 1]} + 2 : zones_[story].begin;
    end = tcd_positions_[ends->first + cell];
  }
  const uint32_t before = out_.paragraph_count();
  if (end > begin) {
    const Status status = wps8_text(contents, static_cast<uint32_t>(begin), static_cast<uint32_t>(end), depth, false);
    if (status != Status::Ok) [[unlikely]] return status;
    const Status closed = close_paragraph();
    if (closed != Status::Ok) [[unlikely]] return closed;
  }
  return out_.paragraph_count() == before ? empty_paragraph() : Status::Ok;
}

// The object a 0xFFFC character stands for: a table's cells (row by row) or, when its table is not described, its story as a text box.
// Pictures have no text. Which frame shows the object, and which story and table it has, come from FRAM (the last frame naming it).
Status Reader::wps8_object(ConstByteView contents, uint32_t pos, uint32_t depth) {
  uint64_t low = 0, high = objects_.count();
  while (low < high) {
    const uint64_t middle = low + (high - low) / 2;
    if (objects_[middle].pos < pos) low = middle + 1;
    else high = middle;
  }
  const Object* object = low < objects_.count() && objects_[low].pos == pos ? &objects_[low] : nullptr;
  if (!object || object->type != 3 || depth > 8) return Status::Ok;
  const int64_t id = object->id;
  for (int64_t sending : sending_)
    if (sending == id) return Status::Ok;
  const Frame* frame = nullptr;
  for (const Frame& entry : frames_)
    if (entry.object >= 0 && entry.object == id) frame = &entry;
  if (!frame || frame->story < 0) return Status::Ok;
  const uint32_t story = static_cast<uint32_t>(frame->story);
  const Table* table = nullptr;
  if (frame->table >= 0) {
    if (story == 0) return Status::Ok;
    for (const Table& entry : tables_)
      if (entry.id == frame->table) table = &entry;
  }
  Status status = begin_object();
  if (status != Status::Ok) [[unlikely]] return status;
  if (!sending_.push_back(id)) [[unlikely]] return Status::OutOfMemory;
  if (!table) {
    status = wps8_story(contents, story, depth + 1);
  } else {
    const Table copy = *table;
    List<uint32_t> order(scratch_);
    if (!wps8_cell_order(copy, &order)) {
      order.clear();
      for (uint32_t c = 0; c < copy.count; ++c)
        if (!order.push_back(c)) [[unlikely]] return Status::OutOfMemory;
    }
    for (uint32_t cell : order) {
      status = wps8_cell(contents, story, cell, depth + 1);
      if (status != Status::Ok) [[unlikely]] break;
    }
  }
  (void)sending_.remove_at(sending_.count() - 1);
  object_paragraph_ = true;
  return status;
}

// The text boxes of a page (or, with `rest`, of every page from it on): frames of text boxes with a story, a size and a page of their
// own, in the order of FRAM. libwps places them on their pages; here they come before the page's first paragraph. (boxes_ holds them by
// page, so each page break looks at its own.)
Status Reader::wps8_page_boxes(ConstByteView contents, int64_t page, bool rest) {
  while (next_box_ < boxes_.count()) {
    const Frame frame = frames_[boxes_[next_box_]];
    const int64_t index = frame.page <= 1 ? 0 : frame.page - 1;
    if (!rest && index > page) break;
    ++next_box_;
    const Status status = wps8_story(contents, static_cast<uint32_t>(frame.story), 1);
    if (status != Status::Ok) [[unlikely]] return status;
  }
  return Status::Ok;
}

// Text in UTF-16: 0x0D ends a paragraph, 0x0A breaks a line, 0x0C breaks a page, 0x0E a column (read as a page break: the model has one
// column), 0x09 is a tab, 0x1E a nonbreaking hyphen, 0x1F a nonbreaking space. A '#' in a character marked as a note or field stands for
// it and is passed over; 0xFFFC in a character marked as an object stands for a table, whose cells are read there. Other controls are
// dropped. In the main text, each page's text boxes come before its first paragraph.
Status Reader::wps8_text(ConstByteView contents, uint32_t begin, uint32_t end, uint32_t depth, bool main) {
  FodCursor characters(char_fods_), paragraphs(para_fods_);
  characters.skip_to(begin);
  paragraphs.skip_to(begin);
  CharProps defaults;
  defaults.style.family = FontFamily::Serif;
  defaults.style.size = 20;
  int64_t page = 0;
  // (what objects place is limited to the size of TEXT again, so that a file naming one story from many places stays small)
  if (depth > 0) {
    const uint64_t units = end > begin ? (end - begin) / 2 : 0;
    if (units > nested_budget_) return Status::Ok;
    nested_budget_ -= units;
  }
  high_surrogate_ = 0;
  for (uint32_t pos = begin; pos + 1 < end; pos += 2) {
    const uint32_t unit = le16_at(contents, pos);
    const uint32_t prop = characters.at(pos);
    const CharProps& props = prop < chars_.count() ? chars_[prop] : defaults;
    if (unit == 0) continue;
    start_paragraph(pos, paragraphs);
    Status status = Status::Ok;
    if (unit - 0xDC00u < 0x400u) {
      status = put(high_surrogate_ ? 0x10000 + ((high_surrogate_ - 0xD800) << 10) + (unit - 0xDC00u) : 0xFFFD, props.style);
      high_surrogate_ = 0;
    } else if (high_surrogate_ != 0) {
      // (a high surrogate without its low one)
      high_surrogate_ = 0;
      status = put(0xFFFD, props.style);
      pos -= 2;
    } else if (unit - 0xD800u < 0x400u) {
      high_surrogate_ = unit;
    } else {
      switch (unit) {
        case 0x0D: status = end_paragraph(props.style); break;
        case 0x0A: status = put(kLineBreakCodePoint, props.style); break;
        case 0x09: status = put('\t', props.style); break;
        case 0x0C:
        case 0x0E: {
          const Status flushed = flush();
          if (flushed != Status::Ok) [[unlikely]] return flushed;
          status = page_break(props.style);
          if (status == Status::Ok && main && unit == 0x0C) {
            started_ = false;
            status = wps8_page_boxes(contents, ++page, false);
          }
          break;
        }
        case 0x1E: status = put(0x2011, props.style); break;
        case 0x1F: status = put(0x00A0, props.style); break;
        case 0x23:
          if (props.special == 0) status = put('#', props.style);
          break;
        case 0xFFFC: {
          if (props.special != 2) break;
          const Status flushed = flush();
          if (flushed != Status::Ok) [[unlikely]] return flushed;
          status = wps8_object(contents, pos, depth);
          break;
        }
        default:
          if (unit >= 28) status = put(unit, props.style);
          break;
      }
    }
    if (status != Status::Ok) [[unlikely]] return status;
    if (scratch_.failed()) [[unlikely]] return Status::OutOfMemory;
  }
  if (main) return wps8_page_boxes(contents, page + 1, true);
  return Status::Ok;
}

Status Reader::read_wps8(ConstByteView contents) {
  wps8_index(contents);
  if (scratch_.failed()) [[unlikely]] return Status::OutOfMemory;
  const Chunk* text = chunk("TEXT");
  if (!text) [[unlikely]] return Status::InvalidData;
  text_begin_ = text->begin;
  text_end_ = text->begin + text->length;
  wps8_zones(contents);
  nested_budget_ = text->length / 2;
  wps8_fonts(contents);
  List<Chunk> pages(scratch_);
  for (uint32_t which = 0; which < 2; ++which) {
    const bool characters = which == 1;
    wps8_pages(contents, characters, &pages);
    uint32_t limit = 0;
    for (const Chunk& page : pages) wps8_fdp(contents, page, characters, &limit);
  }
  wps8_objects(contents);
  wps8_cell_ends(contents);
  wps8_frames(contents);
  wps8_tables(contents);
  if (scratch_.failed()) [[unlikely]] return Status::OutOfMemory;

  // The main text is the first story of its kind; the first header and footer (which the model does not keep) and the notes are not
  // read. The text boxes of the first page come first; stories that nothing placed follow the main text (as libwps places them).
  uint32_t main = 0;
  while (main < zones_.count() && !(zones_[main].kind == 1 && zones_[main].end > zones_[main].begin)) ++main;
  if (main == zones_.count()) [[unlikely]] return Status::InvalidData;
  bool header = false, footer = false;
  for (Zone& zone : zones_) {
    if (zone.kind == 6 && !header) zone.used = header = true;
    if (zone.kind == 7 && !footer) zone.used = footer = true;
  }
  zones_[main].used = true;
  // The text boxes, by page (in the order of FRAM within a page).
  for (uint32_t i = 0; i < frames_.count(); ++i) {
    const Frame& frame = frames_[i];
    if (frame.kind != 9 || frame.object != -1 || frame.page < 0 || frame.width <= 0 || frame.height <= 0 || frame.story < 0) continue;
    const int64_t index = frame.page <= 1 ? 0 : frame.page - 1;
    uint64_t at = boxes_.count();
    while (at > 0 && (frames_[boxes_[at - 1]].page <= 1 ? 0 : frames_[boxes_[at - 1]].page - 1) > index) --at;
    if (!boxes_.insert(at, i)) [[unlikely]] return Status::OutOfMemory;
  }
  Status status = wps8_page_boxes(contents, 0, false);
  if (status != Status::Ok) [[unlikely]] return status;
  status = wps8_text(contents, zones_[main].begin, zones_[main].end, 0, true);
  if (status != Status::Ok) [[unlikely]] return status;
  for (uint32_t z = 0; z < zones_.count(); ++z) {
    const Zone zone = zones_[z];
    if (zone.used || zone.kind == 2 || zone.kind == 3 || zone.end <= zone.begin) continue;
    status = close_paragraph();
    if (status == Status::Ok) status = wps8_story(contents, z, 1);
    if (status != Status::Ok) [[unlikely]] return status;
  }
  return finish_text();
}

// --- recognising ----------------------------------------------------------------------------------------------------------------------

bool read_named_stream(media::CompoundFile& file, StringView name, ByteBuffer* out, bool* present) {
  uint16_t units[32];
  uint64_t count = 0;
  for (char c : name) units[count++] = static_cast<uint8_t>(c);
  const media::CompoundEntry* entry = file.find(ArrayView<const uint16_t>(units).first(count));
  *present = entry != nullptr;
  if (!entry) return true;
  if (entry->size > kWorksMaxStreamBytes) [[unlikely]] return false;
  return file.read_stream(*entry, kWorksMaxStreamBytes, out);
}

Status Reader::load_compound() {
  media::MemoryZipSource source(data_);
  media::CompoundFile file(scratch_, source);
  auto damaged = [&] { return scratch_.failed() ? Status::OutOfMemory : Status::InvalidData; };
  if (!file.open()) [[unlikely]] return damaged();
  bool present = false;
  if (!read_named_stream(file, "MN0", &stream_, &present)) [[unlikely]] return damaged();
  if (present) {
    // Works 4 for the Macintosh keeps an MM stream whose first word is 0x4E44 (libwps does not read those); a database's MN0 begins
    // 0xFF 0x54, and a spreadsheet's has no 0xFE as its second byte (read_wps4 refuses it).
    ByteBuffer mm(scratch_);
    bool has_mm = false;
    if (!read_named_stream(file, "MM", &mm, &has_mm)) [[unlikely]] return damaged();
    if (has_mm && le16_at(mm.view(), 0) == 0x4E44) return Status::InvalidData;
    if (le16_at(stream_.view(), 0) == 0x54FF) return Status::InvalidData;
    return read_wps4(stream_.view());
  }
  if (!read_named_stream(file, "CONTENTS", &stream_, &present)) [[unlikely]] return damaged();
  if (!present) return Status::InvalidData;
  const ConstByteView contents = stream_.view();
  constexpr uint8_t kWks[7] = {'C', 'H', 'N', 'K', 'W', 'K', 'S'}, kInk[7] = {'C', 'H', 'N', 'K', 'I', 'N', 'K'};
  // (other programs keep a CONTENTS stream too: Publisher, Works' own spreadsheets and databases do not begin so)
  if (contents.size() < 0x18 || !(contents.first(7).equals(ConstByteView(kWks)) || contents.first(7).equals(ConstByteView(kInk)))) return Status::InvalidData;
  return read_wps8(contents);
}

Status Reader::load() {
  constexpr uint8_t signature[8] = {0xD0, 0xCF, 0x11, 0xE0, 0xA1, 0xB1, 0x1A, 0xE1};
  if (data_.size() >= 8 && data_.first(8).equals(ConstByteView(signature))) return load_compound();
  // A bare file: Works 2 for DOS and Windows begins with its version (below 6) and 0xFE. Works for DOS's spreadsheets and databases
  // (0xFF or 0x20, 0x54), other spreadsheets and Works for the Macintosh begin otherwise, and libwps reads them as other kinds or not at all.
  if (data_.size() > kWorksMaxStreamBytes) [[unlikely]] return Status::TooLarge;
  if (data_.size() < 2 || data_[0] >= 6 || data_[1] != 0xFE) return Status::InvalidData;
  return read_wps4(data_);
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
//
// The file is laid out as Works 6 lays out a new document: CONTENTS holds the header and chunk index in its first 512 bytes, TEXT from
// 0x200 (the main text, then the header's and the footer's empty paragraphs), the paragraph and character formatting pages (512 bytes
// each) at the next multiples of 512, then the style sheets, SYID, SGP, INK, the bin tables, the font table, the stories (STRS), the
// header and footer frames (FRAM), the title and the document properties (DOP), padded to a multiple of 512. The printer settings (PRNT)
// Works keeps are left out: they describe the printer of the machine that saved the file.

constexpr uint32_t kPageBytes = 0x200;
constexpr uint32_t kTextStart = 0x200;
constexpr uint32_t kIndexPerBlock = 20;            // entries in an index block (the first fills 0x18..0x200)
constexpr uint32_t kLanguage = 0x0409;             // English (United States), which Works gives every character

// Works' class id {0EA45AB2-9E0A-11D1-A407-00C04FB932BA} as stored, and its CompObj stream ("Quill96 Story Group Class").
constexpr uint8_t kWorksClassId[16] = {0xB2, 0x5A, 0xA4, 0x0E, 0x0A, 0x9E, 0xD1, 0x11, 0xA4, 0x07, 0x00, 0xC0, 0x4F, 0xB9, 0x32, 0xBA};
constexpr uint8_t kCompObj[86] = {
    0x01, 0x00, 0xFE, 0xFF, 0x03, 0x0A, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xB2, 0x5A, 0xA4, 0x0E, 0x0A, 0x9E, 0xD1, 0x11, 0xA4, 0x07,
    0x00, 0xC0, 0x4F, 0xB9, 0x32, 0xBA, 0x1A, 0x00, 0x00, 0x00, 'Q',  'u',  'i',  'l',  'l',  '9',  '6',  ' ',  'S',  't',  'o',  'r',
    'y',  ' ',  'G',  'r',  'o',  'u',  'p',  ' ',  'C',  'l',  'a',  's',  's',  0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0x01, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0xF4, 0x39, 0xB2, 0x71, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};

// The chunks every new document of Works 6 has, as it writes them: the style sheets (a string table holding no names, and the Normal
// style: Times New Roman 10 pt), the stories' ids (SYID), the default tab spacing (SGP), INK, the header and footer frames, the title
// "Untitled", and the page (8.5 by 11 inches, margins of 1.25 inches left and right, 1 inch top and bottom, portrait, United States
// English).
constexpr uint8_t kStshNames[30] = {0x0A, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0xB8, 0xE5, 0xE7, 0x64, 0x04, 0x00, 0x00,
                                    0x00, 0x00, 0x54, 0x53, 0x48, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF};
constexpr uint8_t kStshStyles[50] = {0x1E, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0xF4, 0xE5, 0xE7, 0x64, 0x00, 0x00, 0x00, 0x00, 0x00,
                                     0x54, 0x53, 0x48, 0x08, 0x00, 0x00, 0x00, 0x16, 0x00, 0x00, 0x00, 0x06, 0x00, 0x0A, 0x00, 0x00, 0x00,
                                     0x0C, 0x22, 0x18, 0xF0, 0x01, 0x00, 0x00, 0x00, 0x03, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00};
constexpr uint8_t kSyid[20] = {0x09, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00};
constexpr uint8_t kSgp[4] = {0x04, 0x00, 0x00, 0x00};
constexpr uint8_t kInk[4] = {0x74, 0x00, 0x74, 0x00};
constexpr uint8_t kFram[136] = {
    0x02, 0x00, 0x46, 0x00, 0x00, 0x00, 0x00, 0x1A, 0xFF, 0xFF, 0x01, 0x12, 0x07, 0xFF, 0x04, 0x22, 0x5C, 0xB2, 0x0F, 0x00, 0x05, 0x22, 0x80,
    0x1B, 0x91, 0x00, 0x06, 0x22, 0x00, 0xD1, 0x56, 0x00, 0x07, 0x22, 0x24, 0x63, 0x05, 0x00, 0x08, 0x22, 0xF0, 0x60, 0x13, 0x00, 0x09, 0x22,
    0xF0, 0x60, 0x13, 0x00, 0x13, 0x12, 0x16, 0x60, 0x18, 0x22, 0x01, 0x00, 0x00, 0x00, 0x1B, 0x22, 0x41, 0x00, 0x00, 0x00, 0x2E, 0x22, 0x01,
    0x00, 0x00, 0x00, 0x40, 0x00, 0x00, 0x00, 0x00, 0x1A, 0xFF, 0xFF, 0x01, 0x12, 0x06, 0xFF, 0x04, 0x22, 0x5C, 0xB2, 0x0F, 0x00, 0x05, 0x22,
    0xF0, 0xF9, 0x06, 0x00, 0x06, 0x22, 0x00, 0xD1, 0x56, 0x00, 0x07, 0x22, 0x24, 0x63, 0x05, 0x00, 0x08, 0x22, 0xF0, 0x60, 0x13, 0x00, 0x09,
    0x22, 0xF0, 0x60, 0x13, 0x00, 0x13, 0x12, 0x16, 0x60, 0x18, 0x22, 0x02, 0x00, 0x00, 0x00, 0x2E, 0x22, 0x02, 0x00, 0x00, 0x00,
};
constexpr uint8_t kTitle[18] = {'U', 0, 'n', 0, 't', 0, 'i', 0, 't', 0, 'l', 0, 'e', 0, 'd', 0, 0, 0};
constexpr uint8_t kDop[34] = {0x22, 0x00, 0x00, 0x00, 0x03, 0x22, 0xD8, 0x70, 0x11, 0x00, 0x05, 0x22, 0xD8, 0x70, 0x11, 0x00, 0x18,
                              0x12, 0x01, 0x70, 0x19, 0x0A, 0x28, 0x22, 0x09, 0x04, 0x00, 0x00, 0x29, 0x22, 0x01, 0x00, 0x00, 0x00};
// The header's and footer's paragraph format: tab stops at 3 inches (centred) and 6 inches (right).
constexpr uint8_t kHeaderFooterParagraph[40] = {0x28, 0x00, 0x00, 0x00, 0x32, 0x82, 0x22, 0x00, 0x00, 0x00, 0x27, 0x1A, 0x02, 0x00,
                                                0x28, 0x8A, 0x18, 0x00, 0x00, 0x00, 0x00, 0x20, 0xA0, 0xDB, 0x29, 0x00, 0x01, 0x10,
                                                0x02, 0xDB, 0x08, 0x20, 0x40, 0xB7, 0x53, 0x00, 0x09, 0x10, 0x01, 0xB7};

// The font table's fonts, one for each family (the index is the family's), with their family and pitch bytes (as LOGFONT has them).
constexpr uint8_t kFontPitch[3][2] = {{0x02, 0x02}, {0x01, 0x02}, {0x03, 0x01}};   // Arial: swiss, variable; Times New Roman: roman; Courier New: modern, fixed

// Paragraph property 0x14 for a bullet (Wingdings 0x9F, a small round bullet) and for numbers ("1." "2." ...: arabic numerals and a
// full stop).
constexpr int32_t kBulletCharacter = 0x9F;
constexpr int32_t kArabicWithPeriod = 0x00020002;

// A run of characters (UTF-16 units [start, end) of TEXT) or paragraphs, and its property list in the pool.
struct WriteRun {
  uint32_t start = 0, end = 0;
  uint32_t offset = 0, size = 0;
};

struct IndexEntry {
  char name[4];
  char type[4];
  uint32_t id;
  uint32_t offset, length;
};

class Writer {
 public:
  explicit Writer(const Document& document)
      : document_(document), allocator_(document.allocator()), text_(allocator_), pool_(allocator_), chars_(allocator_), paras_(allocator_),
        contents_(allocator_), index_(allocator_) {}

  Status run(ByteBuffer* out);

 private:
  bool begin_list(uint64_t* start) { *start = pool_.size(); return pool_.put16(0) && pool_.put16(0); }
  void end_list(uint64_t start) {
    const uint32_t size = static_cast<uint32_t>(pool_.size() - start);
    (void)pool_.patch8(start, static_cast<uint8_t>(size & 0xFF));
    (void)pool_.patch8(start + 1, static_cast<uint8_t>(size >> 8));
  }
  bool item32(uint8_t id, uint8_t kind, uint32_t value) { return pool_.put8(id) && pool_.put8(kind) && pool_.put32(value); }
  bool character_list(const TextStyle& style, bool plain, uint64_t* start);
  bool paragraph_list(const ParagraphStyle& style, bool list_starts, uint64_t* start);
  bool add_run(List<WriteRun>& runs, uint32_t start, uint32_t end, uint64_t list_start);
  bool unit(uint32_t value) { return text_.put16(value); }
  bool code_point(uint32_t value);
  bool write_pages(const List<WriteRun>& runs, bool characters, List<uint32_t>* page_offsets);
  bool add_chunk_entry(const char (&name)[5], const char (&type)[5], uint32_t id, uint32_t offset, uint32_t length);
  bool add_chunk(const char (&name)[5], const char (&type)[5], ConstByteView bytes) {
    return add_chunk_entry(name, type, 0, static_cast<uint32_t>(contents_.size()), static_cast<uint32_t>(bytes.size())) && contents_.append(bytes);
  }
  bool pad_to_page() { return contents_.put_zeros((kPageBytes - contents_.size() % kPageBytes) % kPageBytes); }
  bool bin_table(const List<uint32_t>& page_offsets, ByteBuffer* out) const;
  bool font_table(ByteBuffer* out) const;
  bool stories(uint32_t main_units, ByteBuffer* out) const;
  bool write_index();

  const Document& document_;
  allocators::IAllocator& allocator_;
  ByteBuffer text_;                   // UTF-16LE
  ByteBuffer pool_;                   // property lists
  List<WriteRun> chars_, paras_;
  ByteBuffer contents_;
  List<IndexEntry> index_;
};

// A character format: everything the model holds, written out every time (Works' defaults are another font and size), and the language.
bool Writer::character_list(const TextStyle& style, bool plain, uint64_t* start) {
  if (!begin_list(start)) [[unlikely]] return false;
  bool ok = true;
  if (!plain) {
    if (style.bold()) ok &= pool_.put16(0x0A02);
    if (style.italic()) ok &= pool_.put16(0x0A03);
    ok &= item32(0x0C, 0x22, uint32_t{style.size} * kEmuPerHalfPoint);
    if (style.strike()) ok &= pool_.put16(0x0A10);
  }
  ok &= item32(0x12, 0x22, kLanguage);
  if (!plain) {
    if (style.underline()) ok &= pool_.put16(0x121E) && pool_.put16(1);
    // The font: a nested list (8 bytes after its first word) whose item 0 (kind 0x18) is the font's number.
    ok &= pool_.put16(0x8A24) && pool_.put16(8) && pool_.put16(0) && pool_.put16(0x1800) && pool_.put16(static_cast<uint32_t>(style.family) % 3);
    const uint32_t bgr = ((style.color >> 16) & 0xFF) | (style.color & 0xFF00) | ((style.color & 0xFF) << 16);
    ok &= item32(0x2E, 0x22, bgr);
  }
  if (!ok) [[unlikely]] return false;
  end_list(*start);
  return true;
}

// A paragraph format: what differs from Works' defaults (left aligned, no indents, single spacing, no space after, no list).
bool Writer::paragraph_list(const ParagraphStyle& style, bool list_starts, uint64_t* start) {
  if (!begin_list(start)) [[unlikely]] return false;
  const bool listed = style.list != ListKind::None;
  const int32_t left = style.left_indent + (listed ? kListHang : 0), first = listed ? -int32_t{kListHang} : style.first_indent;
  bool ok = true;
  if (style.list == ListKind::Bullet) ok &= pool_.put16(0x1A03) && pool_.put16(1);
  if (style.alignment != Alignment::Left) {
    constexpr uint8_t kValues[4] = {0, 2, 1, 3};   // left, centre, right, justified as Works numbers them
    ok &= pool_.put16(0x1204) && pool_.put16(kValues[static_cast<uint32_t>(style.alignment) & 3]);
  }
  if (first != 0) ok &= item32(0x0C, 0x22, static_cast<uint32_t>(first * kEmuPerTwip));
  if (left != 0) ok &= item32(0x0D, 0x22, static_cast<uint32_t>(left * kEmuPerTwip));
  if (style.space_after != 0) ok &= item32(0x13, 0x22, uint32_t{style.space_after} * kEmuPerTwip);
  if (listed) ok &= item32(0x14, 0x22, static_cast<uint32_t>(style.list == ListKind::Bullet ? kBulletCharacter : kArabicWithPeriod));
  if (list_starts) ok &= item32(0x15, 0x22, 1);
  if (style.line_spacing != 100) ok &= item32(0x34, 0x22, uint32_t{style.line_spacing} * (kEmuSingleLine / 100));
  if (!ok) [[unlikely]] return false;
  end_list(*start);
  return true;
}

// Appends a run whose property list was just written at `list_start`, or joins it to the previous run when their lists are the same (the
// new list is then taken back). Paragraphs are never joined: Works gives each its own run, and libwps ends a list item where a run of
// paragraph formats does not start.
bool Writer::add_run(List<WriteRun>& runs, uint32_t start, uint32_t end, uint64_t list_start) {
  const uint32_t size = static_cast<uint32_t>(pool_.size() - list_start);
  if (runs.count() != 0 && &runs == &chars_) {
    WriteRun& last = runs[runs.count() - 1];
    if (last.end == start && last.size == size && pool_.view().subview(last.offset, size).equals(pool_.view().subview(list_start, size))) {
      last.end = end;
      pool_.truncate(list_start);
      return true;
    }
  }
  WriteRun run;
  run.start = start;
  run.end = end;
  run.offset = static_cast<uint32_t>(list_start);
  run.size = size;
  return runs.push_back(run);
}

bool Writer::code_point(uint32_t value) {
  if (value == kLineBreakCodePoint) return unit(0x0A);
  if (value < 0x10000) return unit(value);
  value -= 0x10000;
  return unit(0xD800 + (value >> 10)) && unit(0xDC00 + (value & 0x3FF));
}

// Formatting pages of 512 bytes: the count of runs, a word (1), the runs' starting offsets in CONTENTS and the end of the last, the offsets
// of their property lists in the page, and the lists, from the end of the page backward (runs of a page with the same list share it).
// The very first offset is written 0, as Works writes it (the start of the text). `page_offsets` gets where each page went.
bool Writer::write_pages(const List<WriteRun>& runs, bool characters, List<uint32_t>* page_offsets) {
  static constexpr uint32_t kMaxRuns = (kPageBytes - 8) / 6;
  uint64_t next = 0;
  uint32_t page_number = 0;
  while (next < runs.count()) {
    // The runs that fit, and their distinct lists.
    uint32_t list_of[kMaxRuns];        // for each run of the page, the index of its list among the distinct ones
    uint32_t distinct[kMaxRuns];       // the distinct lists (their first run's index in `runs`)
    uint32_t distinct_count = 0, list_bytes = 0, count = 0;
    while (next + count < runs.count() && count < kMaxRuns) {
      const WriteRun& run = runs[next + count];
      uint32_t found = kNoProp;
      for (uint32_t d = 0; d < distinct_count && found == kNoProp; ++d) {
        const WriteRun& other = runs[distinct[d]];
        if (other.size == run.size && pool_.view().subview(other.offset, other.size).equals(pool_.view().subview(run.offset, run.size))) found = d;
      }
      const uint32_t added = found == kNoProp ? run.size : 0;
      if (8 + 6 * (count + 1) + list_bytes + added > kPageBytes) break;
      if (found == kNoProp) {
        found = distinct_count;
        distinct[distinct_count++] = static_cast<uint32_t>(next + count);
        list_bytes += run.size;
      }
      list_of[count++] = found;
    }
    // (a property list is at most a few dozen bytes, so a page always takes at least one run)
    if (count == 0) [[unlikely]] return false;
    const uint64_t page_start = contents_.size();
    if (!contents_.put_zeros(kPageBytes) || !page_offsets->push_back(static_cast<uint32_t>(page_start))) [[unlikely]] return false;
    ByteView page = contents_.writable_view().subview(page_start, kPageBytes);
    ByteWriter header(page);
    header.le16(static_cast<uint16_t>(count));
    header.le16(1);
    for (uint32_t k = 0; k < count; ++k) {
      const uint32_t start = runs[next + k].start;
      header.le32(next + k == 0 ? 0 : kTextStart + 2 * start);
    }
    header.le32(kTextStart + 2 * runs[next + count - 1].end);
    uint32_t place[kMaxRuns];
    uint32_t end = kPageBytes;
    for (uint32_t d = 0; d < distinct_count; ++d) {
      const WriteRun& run = runs[distinct[d]];
      end -= run.size;
      place[d] = end;
      page.subview(end, run.size).copy_from(pool_.view().subview(run.offset, run.size));
    }
    for (uint32_t k = 0; k < count; ++k) header.le16(static_cast<uint16_t>(place[list_of[k]]));
    if (!header.ok()) [[unlikely]] return false;
    if (!add_chunk_entry(characters ? "FDPC" : "FDPP", characters ? "FDPC" : "FDPP", page_number++, static_cast<uint32_t>(page_start), kPageBytes)) [[unlikely]]
      return false;
    next += count;
  }
  return true;
}

bool Writer::add_chunk_entry(const char (&name)[5], const char (&type)[5], uint32_t id, uint32_t offset, uint32_t length) {
  IndexEntry entry;
  for (uint32_t i = 0; i < 4; ++i) {
    entry.name[i] = name[i];
    entry.type[i] = type[i];
  }
  entry.id = id;
  entry.offset = offset;
  entry.length = length;
  return index_.push_back(entry);
}

// A bin table (BTEC or BTEP): a PLC of the pages' first text positions (and the end of the text), each followed by its page's offset.
bool Writer::bin_table(const List<uint32_t>& page_offsets, ByteBuffer* out) const {
  const uint32_t count = static_cast<uint32_t>(page_offsets.count());
  bool ok = out->put32(count) && out->put32(4) && out->put32(0);
  for (uint32_t offset : page_offsets) {
    // (a page's first position, which it holds itself)
    ok &= out->put32(le32_at(contents_.view(), uint64_t{offset} + 4));
  }
  const uint32_t last = page_offsets[count - 1];
  ok &= out->put32(le32_at(contents_.view(), uint64_t{last} + 4 + 4 * uint64_t{le16_at(contents_.view(), last)}));
  for (uint32_t offset : page_offsets) ok &= out->put32(offset);
  return ok;
}

// FONT: its size less 20, the count, a word, 4, "\0ONT", the fonts' offsets from 0x14, and the fonts (a count of units, the name, a zero
// word, the family and the pitch).
bool Writer::font_table(ByteBuffer* out) const {
  bool ok = out->put32(0) && out->put32(3) && out->put32(0x64E7EA33) && out->put32(4) && out->put8(0) && out->append(StringView("ONT").bytes());
  uint32_t offset = 4 * 3;
  for (uint32_t family = 0; family < 3; ++family) {
    ok &= out->put32(offset);
    offset += 2 + 2 * static_cast<uint32_t>(font_name_for(static_cast<FontFamily>(family)).size()) + 4;
  }
  for (uint32_t family = 0; family < 3; ++family) {
    const StringView name = font_name_for(static_cast<FontFamily>(family));
    ok &= out->put16(static_cast<uint32_t>(name.size()));
    for (char c : name) ok &= out->put16(static_cast<uint8_t>(c));
    ok &= out->put16(0) && out->put8(kFontPitch[family][0]) && out->put8(kFontPitch[family][1]);
  }
  return ok && out->patch32(0, static_cast<uint32_t>(out->size() - 20));
}

// STRS: the main text, the footer and the header (ids 1, 7 and 6), as lengths in characters, each with its property list.
bool Writer::stories(uint32_t main_units, ByteBuffer* out) const {
  bool ok = out->put32(3) && out->put32(8) && out->put32(0xFF) && out->put32(main_units) && out->put32(1) && out->put32(1) && out->put32(0);
  constexpr uint32_t kKinds[3] = {1, 7, 6};
  for (uint32_t kind : kKinds) ok &= out->put16(10) && out->put16(0) && out->put16(0x2200) && out->put32(kind);
  return ok;
}

// The chunk index: the first block fills 0x18..0x200; further blocks (for a long text's many formatting pages) follow the chunks.
bool Writer::write_index() {
  const uint64_t count = index_.count();
  uint64_t done = 0;
  uint64_t block = 0x18;
  while (done < count) {
    const uint64_t here = count - done < kIndexPerBlock ? count - done : kIndexPerBlock;
    const bool more = done + here < count;
    const uint64_t next = more ? (contents_.size() + 1) / 2 * 2 : 0;
    if (more && (!contents_.put_zeros(next - contents_.size() + 8 + 24 * kIndexPerBlock))) [[unlikely]] return false;
    ByteWriter writer(contents_.writable_view().subview(block, 8 + 24 * here));
    writer.le16(0x1F8);
    writer.le16(static_cast<uint16_t>(here));
    writer.le32(more ? static_cast<uint32_t>(next) : 0xFFFFFFFFu);
    for (uint64_t i = 0; i < here; ++i) {
      const IndexEntry& entry = index_[done + i];
      writer.le16(0x18);
      for (char c : entry.name) writer.u8(static_cast<uint8_t>(c));
      writer.le16(static_cast<uint16_t>(entry.id));
      writer.le16(1);
      writer.le16(0);
      for (char c : entry.type) writer.u8(static_cast<uint8_t>(c));
      writer.le32(entry.offset);
      writer.le32(entry.length);
    }
    if (!writer.ok()) [[unlikely]] return false;
    done += here;
    block = next;
  }
  return true;
}

Status Writer::run(ByteBuffer* out) {
  // The text and its runs of character and paragraph formats.
  bool previous_numbered = false;
  uint16_t previous_indent = 0;
  for (uint32_t p = 0; p < document_.paragraph_count(); ++p) {
    const Paragraph& paragraph = document_.paragraph(p);
    const uint32_t paragraph_start = static_cast<uint32_t>(text_.size() / 2);
    uint64_t list = 0;
    if (paragraph.style().page_break_before) {
      if (!character_list(paragraph.style_at(0), false, &list) || !unit(0x0C) || !add_run(chars_, paragraph_start, paragraph_start + 1, list)) [[unlikely]]
        return Status::OutOfMemory;
    }
    uint32_t from = 0;
    const StringView text = paragraph.text();
    for (const Run& run : paragraph.runs()) {
      if (run.end == from) continue;
      const uint32_t start = static_cast<uint32_t>(text_.size() / 2);
      uint64_t at = from;
      while (at < run.end) {
        if (!code_point(next_code_point(text, &at))) [[unlikely]] return Status::OutOfMemory;
      }
      if (!character_list(run.style, false, &list) || !add_run(chars_, start, static_cast<uint32_t>(text_.size() / 2), list)) [[unlikely]]
        return Status::OutOfMemory;
      from = run.end;
    }
    const uint32_t mark = static_cast<uint32_t>(text_.size() / 2);
    if (!unit(0x0D) || !character_list(paragraph.style_at(paragraph.size()), false, &list) || !add_run(chars_, mark, mark + 1, list)) [[unlikely]]
      return Status::OutOfMemory;
    // (a numbered paragraph that does not continue the list before it starts at 1)
    const ParagraphStyle& style = paragraph.style();
    const bool list_starts = style.list == ListKind::Number && !(previous_numbered && previous_indent == style.left_indent);
    previous_numbered = style.list == ListKind::Number;
    previous_indent = style.left_indent;
    if (!paragraph_list(style, list_starts, &list) || !add_run(paras_, paragraph_start, mark + 1, list)) [[unlikely]] return Status::OutOfMemory;
    if (text_.size() > kWorksMaxStreamBytes / 2) [[unlikely]] return Status::TooLarge;
  }
  // The header's and the footer's paragraphs: empty, in the language alone, with their tab stops.
  const uint32_t main_units = static_cast<uint32_t>(text_.size() / 2);
  for (uint32_t i = 0; i < 2; ++i) {
    uint64_t list = 0;
    const uint64_t paragraph_list_start = pool_.size();
    if (!unit(0x0D) || !character_list(TextStyle(), true, &list) || !add_run(chars_, main_units + i, main_units + i + 1, list) ||
        !pool_.append(ConstByteView(kHeaderFooterParagraph)) || !add_run(paras_, main_units + i, main_units + i + 1, paragraph_list_start)) [[unlikely]]
      return Status::OutOfMemory;
  }

  // CONTENTS.
  List<uint32_t> fdpp(allocator_), fdpc(allocator_);
  ByteBuffer btep(allocator_), btec(allocator_), fonts(allocator_), strs(allocator_);
  bool ok = contents_.put_zeros(kTextStart) && add_chunk_entry("TEXT", "TEXT", 0, kTextStart, static_cast<uint32_t>(text_.size())) &&
            contents_.append(text_.view()) && pad_to_page() && write_pages(paras_, false, &fdpp) && write_pages(chars_, true, &fdpc) &&
            bin_table(fdpp, &btep) && bin_table(fdpc, &btec) && font_table(&fonts) && stories(main_units, &strs) &&
            add_chunk("STSH", "STSH", ConstByteView(kStshNames)) && add_chunk_entry("STSH", "STSH", 1, static_cast<uint32_t>(contents_.size()), sizeof(kStshStyles)) &&
            contents_.append(ConstByteView(kStshStyles)) && add_chunk("SYID", "SYID", ConstByteView(kSyid)) && add_chunk("SGP ", "SGP ", ConstByteView(kSgp)) &&
            add_chunk("INK ", "INK ", ConstByteView(kInk)) && add_chunk("BTEP", "PLC ", btep.view()) && add_chunk("BTEC", "PLC ", btec.view()) &&
            add_chunk("FONT", "FONT", fonts.view()) && add_chunk("STRS", "PLC ", strs.view()) && add_chunk("FRAM", "FRAM", ConstByteView(kFram)) &&
            add_chunk("TITL", "TITL", ConstByteView(kTitle)) && add_chunk("DOP ", "DOP ", ConstByteView(kDop)) && write_index() && pad_to_page();
  if (!ok) [[unlikely]] return Status::OutOfMemory;
  if (contents_.size() > kWorksMaxStreamBytes) [[unlikely]] return Status::TooLarge;
  // The header: "CHNKWKS ", 4, 8, the number of chunks, 0x300, the offset of the text and the size of the stream.
  ByteWriter header(contents_.writable_view().first(0x18));
  header.bytes(StringView("CHNKWKS ").bytes());
  header.le16(4);
  header.le16(8);
  header.le16(static_cast<uint16_t>(index_.count()));
  header.le16(0x300);
  header.le32(kTextStart);
  header.le32(static_cast<uint32_t>(contents_.size()));
  if (!header.ok() || index_.count() > 0xFFFF) [[unlikely]] return Status::TooLarge;

  media::CompoundFileWriter file(allocator_);
  file.set_root_class_id(kWorksClassId);
  media::CompoundWriteStatus status = file.add_stream("CONTENTS", contents_.view());
  if (status == media::CompoundWriteStatus::Ok) status = file.add_stream("\x01" "CompObj", ConstByteView(kCompObj));
  if (status == media::CompoundWriteStatus::Ok) status = file.finish(out);
  return status == media::CompoundWriteStatus::Ok ? Status::Ok : status == media::CompoundWriteStatus::OutOfMemory ? Status::OutOfMemory : Status::TooLarge;
}

}  // namespace

bool looks_like_works(ConstByteView data) {
  constexpr uint8_t signature[8] = {0xD0, 0xCF, 0x11, 0xE0, 0xA1, 0xB1, 0x1A, 0xE1};
  if (data.size() >= 8 && data.first(8).equals(ConstByteView(signature))) {
    // A compound file with a stream named MN0 or CONTENTS (looked for where directory entries can stand, as Doc.cpp looks for WordDocument).
    if (data.size() < 512) return false;
    for (uint64_t at = 512; at + 128 <= data.size(); at += 128) {
      if (data[at + 66] != 2) continue;
      const uint32_t bytes = le16_at(data, at + 64);
      auto named = [&](StringView name) {
        if (bytes != 2 * (name.size() + 1)) return false;
        bool same = true;
        for (uint64_t i = 0; i < name.size(); ++i) same &= le16_at(data, at + 2 * i) == static_cast<uint8_t>(name[i]);
        return same;
      };
      if (named("MN0") || named("CONTENTS")) return true;
    }
    return false;
  }
  // A bare Works 2 file (DOS or Windows): its version below 6, then 0xFE.
  return data.size() >= 0x100 && data[0] < 6 && data[1] == 0xFE;
}

Status read_works(ConstByteView data, Document* out) {
  NotingAllocator scratch(out->allocator());
  Status status;
  {
    Reader reader(scratch, data, out);
    status = reader.run();
  }
  if (status != Status::Ok) (void)out->reset();
  return status;
}

Status write_works(const Document& document, ByteBuffer* out) {
  out->clear();
  Status status;
  {
    Writer writer(document);
    status = writer.run(out);
  }
  if (status != Status::Ok) out->clear();
  return status;
}

}  // namespace wordprocessor
