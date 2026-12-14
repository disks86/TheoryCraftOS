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

#include "WordProcessor/Docx.hpp"

#include "Media/Zip.hpp"
#include "Presentation/Xml.hpp"
#include "Utility/Move.hpp"
#include "WordProcessor/FormatCommon.hpp"

namespace wordprocessor {

namespace xml = presentation::xml;

namespace {

constexpr int64_t clamp(int64_t value, int64_t low, int64_t high) { return value < low ? low : value > high ? high : value; }

// Passes requests on and notes whether one was refused: what the reader and the writer build on the way is allocated through it, so that
// "a part could not be read" and "memory ran out" are told apart at the end, whichever container met the failure.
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

// --- the zip directory, read without allocating (looks_like_docx) --------------------------------------------------------------------

bool read_le(ConstByteView data, uint64_t at, uint32_t bytes, uint64_t* value) {
  ConstByteView field;
  if (!data.try_subview(at, bytes, &field)) return false;
  uint64_t result = 0;
  for (uint32_t i = bytes; i > 0; --i) result = (result << 8) | field[i - 1];
  *value = result;
  return true;
}

// The content types a main document part of the four kinds has.
constexpr StringView kMainTypes[] = {"application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml",
                                     "application/vnd.openxmlformats-officedocument.wordprocessingml.template.main+xml",
                                     "application/vnd.ms-word.document.macroEnabled.main+xml",
                                     "application/vnd.ms-word.template.macroEnabledTemplate.main+xml"};

// --- reading: values -------------------------------------------------------------------------------------------------------------------

// A length as WordprocessingML writes it: a number in the attribute's own unit, or (ST_UniversalMeasure, which ISO 29500 allows) a decimal
// with a unit of mm, cm, in, pt, pc or pi. `per_inch` is how many of the attribute's units make an inch (1440 twips, 144 half points).
bool parse_measure(StringView raw, int64_t per_inch, int64_t* out) {
  const StringView text = raw.trimmed();
  uint64_t at = 0;
  bool negative = false;
  if (at < text.size() && (text[at] == '-' || text[at] == '+')) {
    negative = text[at] == '-';
    ++at;
  }
  constexpr int64_t kCap = 10000000000;   // (larger values are clamped by every caller long before this)
  int64_t mantissa = 0, scale = 1;
  bool digits = false;
  while (at < text.size() && static_cast<uint8_t>(text[at] - '0') < 10) {
    if (mantissa < kCap) mantissa = mantissa * 10 + (text[at] - '0');
    digits = true;
    ++at;
  }
  if (at < text.size() && text[at] == '.') {
    ++at;
    while (at < text.size() && static_cast<uint8_t>(text[at] - '0') < 10) {
      if (scale < 1000000 && mantissa < kCap) {
        mantissa = mantissa * 10 + (text[at] - '0');
        scale *= 10;
      }
      digits = true;
      ++at;
    }
  }
  if (!digits) [[unlikely]] return false;
  struct Unit {
    StringView name;
    int64_t numerator, denominator;   // inches per unit
  };
  constexpr Unit kUnits[] = {{"in", 1, 1}, {"cm", 100, 254}, {"mm", 10, 254}, {"pt", 1, 72}, {"pc", 1, 6}, {"pi", 1, 6}};
  const StringView unit = text.substr(at);
  int64_t numerator = 0, denominator = 0;
  if (unit.empty()) {
    numerator = denominator = 1;
    per_inch = 1;
  }
  for (const Unit& known : kUnits) {
    if (unit.equals(known.name)) {
      numerator = known.numerator;
      denominator = known.denominator;
    }
  }
  if (denominator == 0) [[unlikely]] return false;
  const int64_t top = mantissa * per_inch * numerator, bottom = scale * denominator;
  const int64_t value = (top + bottom / 2) / bottom;
  *out = negative ? -value : value;
  return true;
}

// ST_OnOff: "0", "false" and "off" are off, anything else on.
bool on_off_value(StringView value) {
  value = value.trimmed();
  return !(value.equals("0") || value.equals("false") || value.equals("off"));
}

// An element of that type: with no w:val it is on.
bool on_off(const xml::Reader& reader) {
  StringView value;
  return !reader.attribute_local("val", &value) || on_off_value(value);
}

bool measure_attribute(const xml::Reader& reader, StringView name, int64_t per_inch, int64_t* out) {
  StringView value;
  return reader.attribute_local(name, &value) && parse_measure(value, per_inch, out);
}

bool parse_hex(StringView text, uint32_t* out) {
  text = text.trimmed();
  if (text.empty() || text.size() > 8) return false;
  uint32_t value = 0;
  for (char c : text) {
    const uint8_t u = static_cast<uint8_t>(c);
    const uint32_t digit = static_cast<uint8_t>(u - '0') < 10 ? u - '0' : static_cast<uint8_t>((u | 0x20) - 'a') < 6 ? (u | 0x20) - 'a' + 10 : 16;
    if (digit == 16) return false;
    value = (value << 4) | digit;
  }
  *out = value;
  return true;
}

// "heading 1" .. "heading 9" (Word's built-in names, in any case, with or without the blank: "Heading1" is the usual style id): 1..9, or 0.
uint32_t heading_level_of_name(StringView name) {
  name = name.trimmed();
  if (name.size() < 8 || !name.first(7).equals_ignore_case("heading")) return 0;
  StringView rest = name.substr(7);
  if (rest.starts_with(' ')) rest = rest.substr(1);
  return rest.size() == 1 && static_cast<uint8_t>(rest[0] - '1') < 9 ? static_cast<uint32_t>(rest[0] - '0') : 0;
}

// --- reading: properties ---------------------------------------------------------------------------------------------------------------

// Run properties as one level of the style hierarchy says them: only what `set` names was said.
struct RunProps {
  static constexpr uint16_t kFont = 1 << 0, kSize = 1 << 1, kBold = 1 << 2, kItalic = 1 << 3, kUnderline = 1 << 4, kStrike = 1 << 5,
                            kDoubleStrike = 1 << 6, kColor = 1 << 7, kHidden = 1 << 8;
  // The toggle properties (ECMA-376 17.7.3): in a style, "on" turns the value over; in direct formatting it is the value.
  static constexpr uint16_t kToggles = kBold | kItalic | kStrike | kDoubleStrike | kHidden;

  uint32_t color = 0xFF000000u;
  int32_t char_style = -1;   // rStyle: index of a character style
  uint16_t set = 0;
  uint16_t on = 0;           // the value of the flags in `set`
  uint16_t size = 0;
  FontFamily family = FontFamily::Sans;
  bool mark_deleted = false; // (paragraph mark only) w:del or w:moveFrom: the paragraph runs on into the next one
};

void overlay(RunProps* to, const RunProps& from) {
  to->set |= from.set;
  to->on = static_cast<uint16_t>((to->on & ~from.set) | (from.on & from.set));
  if (from.set & RunProps::kFont) to->family = from.family;
  if (from.set & RunProps::kSize) to->size = from.size;
  if (from.set & RunProps::kColor) to->color = from.color;
}

// One level of the hierarchy (the paragraph style, the character style) on what is below it: toggles that are on turn the value over.
void apply_level(RunProps* to, const RunProps& level) {
  const uint16_t toggled = level.set & level.on & RunProps::kToggles;
  RunProps plain = level;
  plain.set = static_cast<uint16_t>(level.set & ~RunProps::kToggles);
  overlay(to, plain);
  to->on ^= toggled;
  to->set |= toggled;
}

TextStyle text_style_of(const RunProps& props) {
  TextStyle style;
  // (with nothing said anywhere Word sets 10 point Times New Roman)
  style.family = props.set & RunProps::kFont ? props.family : FontFamily::Serif;
  style.size = static_cast<uint16_t>(props.set & RunProps::kSize ? clamp(props.size, TextStyle::kMinSize, TextStyle::kMaxSize) : 20);
  style.color = props.set & RunProps::kColor ? props.color : 0xFF000000u;
  const uint16_t on = props.set & props.on;
  uint8_t flags = 0;
  flags |= on & RunProps::kBold ? TextStyle::kBold : 0;
  flags |= on & RunProps::kItalic ? TextStyle::kItalic : 0;
  flags |= on & RunProps::kUnderline ? TextStyle::kUnderline : 0;
  flags |= on & (RunProps::kStrike | RunProps::kDoubleStrike) ? TextStyle::kStrike : 0;
  style.flags = flags;
  return style;
}

enum class LineRule : uint8_t { Auto, Exact, AtLeast };

struct ParaProps {
  static constexpr uint16_t kAlign = 1 << 0, kLeft = 1 << 1, kFirst = 1 << 2, kLine = 1 << 3, kAfter = 1 << 4, kBreak = 1 << 5, kNumId = 1 << 6,
                            kLevel = 1 << 7;
  int32_t left = 0, first = 0;   // twips; first < 0: hanging
  int32_t line = 240, after = 0;
  int32_t num_id = 0;
  uint16_t set = 0;
  uint8_t level = 0;
  LineRule rule = LineRule::Auto;
  Alignment alignment = Alignment::Left;
  bool page_break = false;
};

void overlay(ParaProps* to, const ParaProps& from) {
  to->set |= from.set;
  if (from.set & ParaProps::kAlign) to->alignment = from.alignment;
  if (from.set & ParaProps::kLeft) to->left = from.left;
  if (from.set & ParaProps::kFirst) to->first = from.first;
  if (from.set & ParaProps::kLine) {
    to->line = from.line;
    to->rule = from.rule;
  }
  if (from.set & ParaProps::kAfter) to->after = from.after;
  if (from.set & ParaProps::kBreak) to->page_break = from.page_break;
  if (from.set & ParaProps::kNumId) to->num_id = from.num_id;
  if (from.set & ParaProps::kLevel) to->level = from.level;
}

// A level of a list definition: its kind and the indent its paragraphs get.
struct Level {
  int32_t left = 0, first = 0;
  uint16_t set = 0;   // ParaProps::kLeft, kFirst
  ListKind kind = ListKind::Number;
  bool present = false;
};
constexpr uint32_t kLevels = 9;

struct AbstractNum {
  explicit AbstractNum(allocators::IAllocator& allocator) : style_link(allocator) {}
  AbstractNum(AbstractNum&&) = default;
  AbstractNum& operator=(AbstractNum&&) = default;
  int64_t id = 0;
  Level levels[kLevels];
  String style_link;   // numStyleLink: the levels are those of the list this numbering style names
};

struct Num {
  int64_t id = 0;
  int64_t abstract_id = -1;
  Level overrides[kLevels];
};

enum class StyleType : uint8_t { Paragraph, Character, Table, Numbering };

struct Style {
  explicit Style(allocators::IAllocator& allocator) : id(allocator), based_on(allocator) {}
  Style(Style&&) = default;
  Style& operator=(Style&&) = default;
  String id, based_on;
  RunProps run, resolved_run;
  ParaProps para, resolved_para;
  StyleType type = StyleType::Paragraph;
  uint8_t heading = 0;
  bool is_default = false;
};

// Sorts `order` (indices) with `less`: an insertion sort, which is linear for what is already in order, as parts usually are.
template <class Less>
void sort_indices(List<uint32_t>& order, Less less) {
  ArrayView<uint32_t> items = order.view();
  for (uint64_t i = 1; i < items.size(); ++i) {
    const uint32_t value = items[i];
    uint64_t j = i;
    while (j > 0 && less(value, items[j - 1])) {
      items[j] = items[j - 1];
      --j;
    }
    items[j] = value;
  }
}

// The name of the part a relationship of `base` points at (see Pptx.cpp): relative to the part's folder, or with a leading '/' to the
// package; %-escapes decoded. False if memory ran out.
[[nodiscard]] bool resolve_target(StringView base, StringView target, String* out) {
  out->clear();
  if (!target.starts_with('/')) {
    const uint64_t slash = base.rfind('/');
    if (slash != StringView::npos && !out->append(base.first(slash))) [[unlikely]] return false;
  }
  while (!target.empty()) {
    StringView segment;
    if (!target.next_token('/', &segment)) break;
    if (segment.empty() || segment.equals(".")) continue;
    if (segment.equals("..")) {
      const uint64_t slash = out->view().rfind('/');
      out->truncate(slash == StringView::npos ? 0 : slash);
      continue;
    }
    if (!out->empty() && !out->push_back('/')) [[unlikely]] return false;
    for (uint64_t i = 0; i < segment.size(); ++i) {
      char c = segment[i];
      uint32_t code = 0;
      if (c == '%' && segment.size() - i >= 3 && parse_hex(segment.substr(i + 1, 2), &code) && code != 0) {
        c = static_cast<char>(code);
        i += 2;
      }
      if (!out->push_back(c)) [[unlikely]] return false;
    }
  }
  return true;
}

// The name of the part that holds the relationships of `part` ("word/document.xml" -> "word/_rels/document.xml.rels").
[[nodiscard]] bool relationships_name(StringView part, String* out) {
  out->clear();
  const uint64_t slash = part.rfind('/');
  const StringView folder = slash == StringView::npos ? StringView() : part.first(slash + 1);
  const StringView file = slash == StringView::npos ? part : part.substr(slash + 1);
  return out->append(folder) && out->append("_rels/") && out->append(file) && out->append(".rels");
}

// --- reading ----------------------------------------------------------------------------------------------------------------------------

// What is known of the paragraph being read.
struct ParaState {
  ParaProps direct;
  RunProps mark;               // the paragraph mark's own run properties (pPr/rPr)
  int32_t style = -1;          // pStyle (-1: the default paragraph style)
  RunProps base;               // the document defaults with the paragraph style's run properties: what every run starts from
  ParagraphStyle out;
  TextStyle mark_style;
  bool resolved = false;
  bool continued = false;      // a page break or a text box split it: the part being read is the rest of it
  bool section_break = false;  // a section of the kind that starts a page ends with this paragraph
};

struct RunState {
  RunProps direct;
  TextStyle style;
  bool hidden = false;
  bool resolved = false;
};

class DocxReader {
 public:
  DocxReader(NotingAllocator& scratch, ConstByteView data, Document* out)
      : scratch_(scratch), out_(*out), source_(data), zip_(scratch, source_), styles_(scratch), style_order_(scratch), abstracts_(scratch),
        abstract_order_(scratch), nums_(scratch), num_order_(scratch), pending_(scratch), text_(scratch), name_(scratch) {}

  Status run();

 private:
  // How many elements of the body may be looked through ahead of reading them, over the whole document (choosing a branch of alternate
  // content); past it the fallback is taken without a look.
  static constexpr uint64_t kProbeBudget = 1ull << 24;

  bool ok() const { return fatal_ == Status::Ok && !scratch_.failed(); }
  bool model(Status status) {
    if (status != Status::Ok && fatal_ == Status::Ok) [[unlikely]] fatal_ = status;
    return status == Status::Ok;
  }

  // --- the package
  const media::ZipEntry* find_part(StringView name) const;
  // The part, inflated; false if it is missing, larger than kDocxMaxPartBytes or damaged.
  [[nodiscard]] bool load_part(StringView name, ByteBuffer* out);
  // The targets of the first relationships of `part` whose types end in /<types[i]>. False if the part has no relationships.
  bool relationships(StringView part, const StringView* types, String* targets, uint32_t count);
  void read_theme(StringView part);
  void read_styles(StringView part);
  void read_style(xml::Reader& reader);
  void read_numbering(StringView part);
  void read_level(xml::Reader& reader, Level* level);
  void resolve_styles();

  // --- properties
  int32_t find_style(StringView raw_id, StyleType type);
  bool theme_family(StringView name, FontFamily* out) const;
  void parse_rpr(xml::Reader& reader, RunProps* out);
  void parse_ppr(xml::Reader& reader, ParaProps* out, RunProps* mark, int32_t* style, bool* section_break);
  const Level* list_level(int32_t num_id, uint32_t level);
  void resolve_paragraph(ParaState& para);
  void resolve_run(const ParaState& para, RunState& run) const;

  // --- the body
  void read_blocks(xml::Reader& reader, uint32_t depth);
  void read_paragraph(xml::Reader& reader);
  void read_inline(xml::Reader& reader, uint32_t depth, ParaState& para);
  void read_run_content(xml::Reader& reader, uint32_t depth, ParaState& para, RunState& run);
  void read_objects(xml::Reader& reader, uint32_t depth, ParaState& para);
  void read_text_box(xml::Reader& reader, ParaState& para);
  bool choose_branch(xml::Reader& reader);
  void field_char(StringView type);
  bool in_instruction() const;

  // --- building the document
  void add_text(StringView text, const RunState& run);
  void add_char(uint32_t code_point, const RunState& run);
  void flush();
  void finish_paragraph(ParaState& para);
  void page_break(ParaState& para);

  NotingAllocator& scratch_;
  Document& out_;
  media::MemoryZipSource source_;
  media::ZipReader zip_;

  FontFamily theme_fonts_[6] = {FontFamily::Sans, FontFamily::Sans, FontFamily::Sans, FontFamily::Sans, FontFamily::Sans, FontFamily::Sans};
  RunProps run_defaults_;
  ParaProps para_defaults_;
  List<Style> styles_;
  List<uint32_t> style_order_;   // styles_ by id
  int32_t default_paragraph_style_ = -1;
  bool styles_ready_ = false;
  List<AbstractNum> abstracts_;
  List<uint32_t> abstract_order_;
  List<Num> nums_;
  List<uint32_t> num_order_;

  String pending_;               // text read but not yet in the document, all in pending_style_
  TextStyle pending_style_;
  String text_, name_;           // room for a run's text and for a name
  // Complex fields (fldChar): one bit per open field, set while its instruction is being read (begin..separate).
  uint64_t field_bits_ = 0;
  uint32_t field_depth_ = 0;
  uint64_t probe_budget_ = kProbeBudget;
  bool break_before_ = false;    // the next paragraph finished starts a page
  bool merged_ = false;          // the last paragraph's mark was deleted: the next paragraph's text joins it
  ParagraphStyle merged_style_;
  Status fatal_ = Status::Ok;
};

const media::ZipEntry* DocxReader::find_part(StringView name) const {
  if (const media::ZipEntry* entry = zip_.find(name)) return entry;
  for (const media::ZipEntry& entry : zip_.entries())   // (some writers do not keep the case of a name)
    if (entry.name.view().equals_ignore_case(name)) return &entry;
  return nullptr;
}

bool DocxReader::load_part(StringView name, ByteBuffer* out) {
  out->clear();
  const media::ZipEntry* entry = find_part(name);
  if (!entry || entry->size > kDocxMaxPartBytes) return false;
  if (!zip_.extract(*entry, kDocxMaxPartBytes, out)) {
    out->clear();
    return false;
  }
  return true;
}

bool DocxReader::relationships(StringView part, const StringView* types, String* targets, uint32_t count) {
  String name(scratch_), raw(scratch_);
  ByteBuffer bytes(scratch_);
  if (!relationships_name(part, &name) || !load_part(name.view(), &bytes)) return false;
  xml::Reader reader(bytes.view());
  while (reader.next() != xml::Event::Eof && ok()) {
    if (reader.event() != xml::Event::Start || !reader.is("Relationship")) continue;
    StringView target, type, mode;
    if (!reader.attribute("Target", &target) || !reader.attribute("Type", &type)) continue;
    if (reader.attribute("TargetMode", &mode) && mode.equals("External")) continue;
    const uint64_t slash = type.rfind('/');
    const StringView last = slash == StringView::npos ? type : type.substr(slash + 1);
    for (uint32_t i = 0; i < count; ++i) {
      if (!targets[i].empty() || !last.equals(types[i])) continue;
      raw.clear();
      if (!xml::append_decoded(&raw, target) || !resolve_target(part, raw.view(), &targets[i])) [[unlikely]] return true;
    }
  }
  return true;
}

// --- theme, styles, numbering

void DocxReader::read_theme(StringView part) {
  ByteBuffer bytes(scratch_);
  if (!load_part(part, &bytes)) return;
  xml::Reader reader(bytes.view());
  bool given[6] = {};
  while (reader.next() != xml::Event::Eof) {
    if (reader.event() != xml::Event::Start || !(reader.is("majorFont") || reader.is("minorFont"))) continue;
    const uint32_t base = reader.is("majorFont") ? 0 : 3;
    const uint32_t depth = reader.depth();
    while (reader.next_child(depth)) {
      const uint32_t slot = reader.is("latin") ? 0 : reader.is("ea") ? 1 : reader.is("cs") ? 2 : 3;
      StringView face;
      if (slot < 3 && reader.attribute_local("typeface", &face) && !face.trimmed().empty()) {
        theme_fonts_[base + slot] = family_for_font_name(face);
        given[base + slot] = true;
      }
    }
  }
  // (an East Asian or complex script face that is left empty is the Latin one)
  for (uint32_t slot = 0; slot < 6; ++slot)
    if (slot % 3 != 0 && !given[slot]) theme_fonts_[slot] = theme_fonts_[slot - slot % 3];
}

bool DocxReader::theme_family(StringView name, FontFamily* out) const {
  struct Known {
    StringView name;
    uint32_t slot;
  };
  constexpr Known kKnown[] = {{"majorAscii", 0}, {"majorHAnsi", 0}, {"majorEastAsia", 1}, {"majorBidi", 2},
                              {"minorAscii", 3}, {"minorHAnsi", 3}, {"minorEastAsia", 4}, {"minorBidi", 5}};
  name = name.trimmed();
  for (const Known& known : kKnown) {
    if (name.equals(known.name)) {
      *out = theme_fonts_[known.slot];
      return true;
    }
  }
  return false;
}

int32_t DocxReader::find_style(StringView raw_id, StyleType type) {
  if (!styles_ready_) return -1;
  name_.clear();
  if (!xml::append_decoded(&name_, raw_id)) [[unlikely]] return -1;
  const StringView id = name_.view();
  // (binary search for the first of that id, then the one of the right type)
  uint64_t low = 0, high = style_order_.count();
  while (low < high) {
    const uint64_t middle = low + (high - low) / 2;
    if (styles_[style_order_[middle]].id.view().compare(id) < 0) low = middle + 1;
    else high = middle;
  }
  for (uint64_t i = low; i < style_order_.count() && styles_[style_order_[i]].id.view().equals(id); ++i)
    if (styles_[style_order_[i]].type == type) return static_cast<int32_t>(style_order_[i]);
  return -1;
}

void DocxReader::parse_rpr(xml::Reader& reader, RunProps* out) {
  const uint32_t depth = reader.depth();
  while (reader.next_child(depth)) {
    StringView value;
    struct Toggle {
      StringView name;
      uint16_t bit;
    };
    constexpr Toggle kToggles[] = {{"b", RunProps::kBold}, {"i", RunProps::kItalic}, {"strike", RunProps::kStrike}, {"dstrike", RunProps::kDoubleStrike},
                                   {"vanish", RunProps::kHidden}};
    bool toggle = false;
    for (const Toggle& known : kToggles) {
      if (!reader.is(known.name)) continue;
      toggle = true;
      out->set |= known.bit;
      out->on = static_cast<uint16_t>(on_off(reader) ? out->on | known.bit : out->on & ~known.bit);
    }
    if (toggle) continue;
    if (reader.is("rStyle")) {
      if (reader.attribute_local("val", &value)) out->char_style = find_style(value, StyleType::Character);
    } else if (reader.is("rFonts")) {
      // The face of the ASCII range: a theme font comes before a name given beside it.
      FontFamily family = FontFamily::Sans;
      bool found = false;
      if (reader.attribute_local("asciiTheme", &value)) found = theme_family(value, &family);
      if (!found && reader.attribute_local("ascii", &value)) family = family_for_font_name(value), found = true;
      if (!found && reader.attribute_local("hAnsiTheme", &value)) found = theme_family(value, &family);
      if (!found && reader.attribute_local("hAnsi", &value)) family = family_for_font_name(value), found = true;
      if (found) {
        out->family = family;
        out->set |= RunProps::kFont;
      }
    } else if (reader.is("sz")) {
      int64_t size = 0;
      if (measure_attribute(reader, "val", 144, &size)) {
        out->size = static_cast<uint16_t>(clamp(size, TextStyle::kMinSize, TextStyle::kMaxSize));
        out->set |= RunProps::kSize;
      }
    } else if (reader.is("color")) {
      uint32_t color = 0;
      if (!reader.attribute_local("val", &value)) continue;
      if (value.trimmed().equals("auto")) color = 0xFF000000u;
      else if (!parse_hex_color(value.trimmed(), &color)) continue;
      out->color = color;
      out->set |= RunProps::kColor;
    } else if (reader.is("u")) {
      const bool underline = !(reader.attribute_local("val", &value) && value.trimmed().equals("none"));
      out->set |= RunProps::kUnderline;
      out->on = static_cast<uint16_t>(underline ? out->on | RunProps::kUnderline : out->on & ~RunProps::kUnderline);
    } else if (reader.is("del") || reader.is("moveFrom")) {
      out->mark_deleted = true;
    }
  }
}

void DocxReader::parse_ppr(xml::Reader& reader, ParaProps* out, RunProps* mark, int32_t* style, bool* section_break) {
  const uint32_t depth = reader.depth();
  while (reader.next_child(depth)) {
    StringView value;
    int64_t number = 0;
    if (reader.is("pStyle")) {
      if (style && reader.attribute_local("val", &value)) *style = find_style(value, StyleType::Paragraph);
    } else if (reader.is("jc")) {
      if (!reader.attribute_local("val", &value)) continue;
      value = value.trimmed();
      struct Known {
        StringView name;
        Alignment alignment;
      };
      constexpr Known kKnown[] = {{"left", Alignment::Left},         {"start", Alignment::Left},          {"center", Alignment::Center},
                                  {"right", Alignment::Right},       {"end", Alignment::Right},           {"both", Alignment::Justify},
                                  {"distribute", Alignment::Justify}, {"thaiDistribute", Alignment::Justify}, {"lowKashida", Alignment::Justify},
                                  {"mediumKashida", Alignment::Justify}, {"highKashida", Alignment::Justify}};
      for (const Known& known : kKnown) {
        if (!value.equals(known.name)) continue;
        out->alignment = known.alignment;
        out->set |= ParaProps::kAlign;
      }
    } else if (reader.is("ind")) {
      if (measure_attribute(reader, "start", 1440, &number) || measure_attribute(reader, "left", 1440, &number)) {
        out->left = static_cast<int32_t>(clamp(number, -0x7FFFFF, 0x7FFFFF));
        out->set |= ParaProps::kLeft;
      }
      // (a hanging indent wins over a first line one given beside it)
      if (measure_attribute(reader, "hanging", 1440, &number)) {
        out->first = static_cast<int32_t>(-clamp(number, -0x7FFFFF, 0x7FFFFF));
        out->set |= ParaProps::kFirst;
      } else if (measure_attribute(reader, "firstLine", 1440, &number)) {
        out->first = static_cast<int32_t>(clamp(number, -0x7FFFFF, 0x7FFFFF));
        out->set |= ParaProps::kFirst;
      }
    } else if (reader.is("spacing")) {
      if (reader.attribute_local("afterAutospacing", &value) && on_off_value(value)) {
        out->after = 280;   // (what Word gives "auto" spacing: 14 points)
        out->set |= ParaProps::kAfter;
      } else if (measure_attribute(reader, "afterLines", 1, &number)) {
        out->after = static_cast<int32_t>(clamp(number, 0, 0xFFFFFF) * 240 / 100);   // hundredths of a 12 point line
        out->set |= ParaProps::kAfter;
      } else if (measure_attribute(reader, "after", 1440, &number)) {
        out->after = static_cast<int32_t>(clamp(number, 0, 0xFFFFFF));
        out->set |= ParaProps::kAfter;
      }
      if (measure_attribute(reader, "line", 1440, &number)) {
        out->line = static_cast<int32_t>(clamp(number, -0xFFFFFF, 0xFFFFFF));
        out->rule = LineRule::Auto;
        if (reader.attribute_local("lineRule", &value)) {
          value = value.trimmed();
          out->rule = value.equals("exact") ? LineRule::Exact : value.equals("atLeast") ? LineRule::AtLeast : LineRule::Auto;
        }
        out->set |= ParaProps::kLine;
      }
    } else if (reader.is("pageBreakBefore")) {
      out->page_break = on_off(reader);
      out->set |= ParaProps::kBreak;
    } else if (reader.is("numPr")) {
      const uint32_t inner = reader.depth();
      while (reader.next_child(inner)) {
        if (!measure_attribute(reader, "val", 1, &number)) continue;
        if (reader.is("ilvl")) {
          out->level = static_cast<uint8_t>(clamp(number, 0, kLevels - 1));
          out->set |= ParaProps::kLevel;
        } else if (reader.is("numId")) {
          out->num_id = static_cast<int32_t>(clamp(number, -1, 0x7FFFFFFF));
          out->set |= ParaProps::kNumId;
        }
      }
    } else if (reader.is("rPr")) {
      if (mark) parse_rpr(reader, mark);
    } else if (reader.is("sectPr")) {
      // A section that is not continuous starts on a new page (nextPage is the kind when none is given).
      bool breaks = true;
      const uint32_t inner = reader.depth();
      while (reader.next_child(inner)) {
        if (reader.is("type") && reader.attribute_local("val", &value))
          breaks = !(value.trimmed().equals("continuous") || value.trimmed().equals("nextColumn"));
      }
      if (section_break) *section_break = breaks;
    }
  }
}

void DocxReader::read_style(xml::Reader& reader) {
  StringView value;
  Style style(scratch_);
  if (!reader.attribute_local("type", &value) || value.trimmed().equals("paragraph")) style.type = StyleType::Paragraph;
  else if (value.trimmed().equals("character")) style.type = StyleType::Character;
  else if (value.trimmed().equals("table")) style.type = StyleType::Table;
  else style.type = StyleType::Numbering;
  style.is_default = reader.attribute_local("default", &value) && on_off_value(value);
  if (reader.attribute_local("styleId", &value) && !xml::append_decoded(&style.id, value)) [[unlikely]] return;
  style.heading = static_cast<uint8_t>(heading_level_of_name(style.id.view()));
  const uint32_t depth = reader.depth();
  while (reader.next_child(depth) && ok()) {
    if (reader.is("name")) {
      if (reader.attribute_local("val", &value)) {
        const uint32_t level = heading_level_of_name(value);
        if (level != 0) style.heading = static_cast<uint8_t>(level);
      }
    } else if (reader.is("basedOn")) {
      if (reader.attribute_local("val", &value)) {
        style.based_on.clear();
        if (!xml::append_decoded(&style.based_on, value)) [[unlikely]] return;
      }
    } else if (reader.is("pPr")) {
      parse_ppr(reader, &style.para, nullptr, nullptr, nullptr);
    } else if (reader.is("rPr")) {
      parse_rpr(reader, &style.run);
    }
  }
  if (style.type != StyleType::Paragraph) style.heading = 0;
  if (style.heading != 0) {
    // Headings are bold text of heading_size() unless the style says otherwise.
    RunProps implied;
    implied.set = RunProps::kBold | RunProps::kSize;
    implied.on = RunProps::kBold;
    implied.size = heading_size(style.heading);
    overlay(&implied, style.run);
    style.run = implied;
  }
  style.run.char_style = -1;
  if (styles_.count() < kDocxMaxStyles) (void)styles_.push_back(util::move(style));
}

void DocxReader::read_styles(StringView part) {
  ByteBuffer bytes(scratch_);
  if (!load_part(part, &bytes)) return;
  xml::Reader reader(bytes.view());
  while (reader.next() != xml::Event::Eof && reader.event() != xml::Event::Start) {}
  if (reader.event() != xml::Event::Start || !reader.is("styles")) return;
  const uint32_t depth = reader.depth();
  while (reader.next_child(depth) && ok()) {
    if (reader.is("docDefaults")) {
      const uint32_t inner = reader.depth();
      while (reader.next_child(inner)) {
        const bool run = reader.is("rPrDefault");
        if (!run && !reader.is("pPrDefault")) continue;
        const uint32_t level = reader.depth();
        while (reader.next_child(level)) {
          if (run && reader.is("rPr")) parse_rpr(reader, &run_defaults_);
          else if (!run && reader.is("pPr")) parse_ppr(reader, &para_defaults_, nullptr, nullptr, nullptr);
        }
      }
      run_defaults_.char_style = -1;
    } else if (reader.is("style")) {
      read_style(reader);
    }
  }
  if (!ok()) return;
  // By id, for find_style().
  if (!style_order_.reserve(styles_.count())) [[unlikely]] return;
  for (uint32_t i = 0; i < styles_.count(); ++i) (void)style_order_.push_back(i);
  sort_indices(style_order_, [this](uint32_t a, uint32_t b) { return styles_[a].id.view().compare(styles_[b].id.view()) < 0; });
  styles_ready_ = true;
  resolve_styles();
}

void DocxReader::resolve_styles() {
  for (uint32_t i = 0; i < styles_.count(); ++i) {
    // The chain of basedOn links, this style first.
    uint32_t chain[kDocxMaxStyleDepth + 1];
    uint32_t length = 0;
    int32_t at = static_cast<int32_t>(i);
    while (at >= 0 && length <= kDocxMaxStyleDepth) {
      chain[length++] = static_cast<uint32_t>(at);
      const Style& style = styles_[static_cast<uint64_t>(at)];
      at = style.based_on.empty() ? -1 : find_style(style.based_on.view(), style.type);
      for (uint32_t k = 0; k < length && at >= 0; ++k) at = chain[k] == static_cast<uint32_t>(at) ? -1 : at;   // (a loop ends the chain)
    }
    RunProps run;
    ParaProps para;
    for (uint32_t k = length; k > 0; --k) {
      overlay(&run, styles_[chain[k - 1]].run);
      overlay(&para, styles_[chain[k - 1]].para);
    }
    Style& style = styles_[i];
    style.resolved_run = run;
    style.resolved_para = para;
    if (style.type == StyleType::Paragraph && style.is_default && default_paragraph_style_ < 0) default_paragraph_style_ = static_cast<int32_t>(i);
  }
}

void DocxReader::read_level(xml::Reader& reader, Level* level) {
  *level = Level();
  level->present = true;
  const uint32_t depth = reader.depth();
  while (reader.next_child(depth)) {
    StringView value;
    if (reader.is("numFmt")) {
      if (!reader.attribute_local("val", &value)) continue;
      value = value.trimmed();
      level->kind = value.equals("bullet") ? ListKind::Bullet : value.equals("none") ? ListKind::None : ListKind::Number;
    } else if (reader.is("pPr")) {
      ParaProps props;
      parse_ppr(reader, &props, nullptr, nullptr, nullptr);
      level->left = props.left;
      level->first = props.first;
      level->set = props.set & (ParaProps::kLeft | ParaProps::kFirst);
    }
  }
}

void DocxReader::read_numbering(StringView part) {
  ByteBuffer bytes(scratch_);
  if (!load_part(part, &bytes)) return;
  xml::Reader reader(bytes.view());
  while (reader.next() != xml::Event::Eof && reader.event() != xml::Event::Start) {}
  if (reader.event() != xml::Event::Start || !reader.is("numbering")) return;
  const uint32_t depth = reader.depth();
  while (reader.next_child(depth) && ok()) {
    int64_t number = 0;
    StringView value;
    if (reader.is("abstractNum")) {
      if (abstracts_.count() >= kDocxMaxNumberings || !measure_attribute(reader, "abstractNumId", 1, &number)) continue;
      AbstractNum abstract(scratch_);
      abstract.id = number;
      const uint32_t inner = reader.depth();
      while (reader.next_child(inner) && ok()) {
        if (reader.is("lvl")) {
          int64_t index = 0;
          if (measure_attribute(reader, "ilvl", 1, &index) && index >= 0 && index < kLevels) read_level(reader, &abstract.levels[index]);
        } else if (reader.is("numStyleLink") && reader.attribute_local("val", &value)) {
          abstract.style_link.clear();
          if (!xml::append_decoded(&abstract.style_link, value)) [[unlikely]] return;
        }
      }
      (void)abstracts_.push_back(util::move(abstract));
    } else if (reader.is("num")) {
      if (nums_.count() >= kDocxMaxNumberings || !measure_attribute(reader, "numId", 1, &number)) continue;
      Num num;
      num.id = number;
      const uint32_t inner = reader.depth();
      while (reader.next_child(inner)) {
        if (reader.is("abstractNumId")) {
          if (measure_attribute(reader, "val", 1, &number)) num.abstract_id = number;
        } else if (reader.is("lvlOverride")) {
          int64_t index = 0;
          if (!measure_attribute(reader, "ilvl", 1, &index) || index < 0 || index >= kLevels) continue;
          const uint32_t level = reader.depth();
          while (reader.next_child(level))
            if (reader.is("lvl")) read_level(reader, &num.overrides[index]);
        }
      }
      (void)nums_.push_back(num);
    }
  }
  if (!ok() || !abstract_order_.reserve(abstracts_.count()) || !num_order_.reserve(nums_.count())) [[unlikely]] return;
  for (uint32_t i = 0; i < abstracts_.count(); ++i) (void)abstract_order_.push_back(i);
  for (uint32_t i = 0; i < nums_.count(); ++i) (void)num_order_.push_back(i);
  sort_indices(abstract_order_, [this](uint32_t a, uint32_t b) { return abstracts_[a].id < abstracts_[b].id; });
  sort_indices(num_order_, [this](uint32_t a, uint32_t b) { return nums_[a].id < nums_[b].id; });
}

const Level* DocxReader::list_level(int32_t num_id, uint32_t level) {
  if (num_id <= 0 || level >= kLevels) return nullptr;   // (numId 0 takes a paragraph out of the list its style puts it in)
  for (uint32_t hop = 0; hop < 2; ++hop) {
    const auto find = [](const List<uint32_t>& order, auto id_of, int64_t id) -> int64_t {
      uint64_t low = 0, high = order.count();
      while (low < high) {
        const uint64_t middle = low + (high - low) / 2;
        if (id_of(order[middle]) < id) low = middle + 1;
        else high = middle;
      }
      return low < order.count() && id_of(order[low]) == id ? static_cast<int64_t>(order[low]) : -1;
    };
    const int64_t num = find(num_order_, [this](uint32_t i) { return nums_[i].id; }, num_id);
    if (num < 0) return nullptr;
    const Num& instance = nums_[static_cast<uint64_t>(num)];
    if (instance.overrides[level].present) return &instance.overrides[level];
    const int64_t abstract = find(abstract_order_, [this](uint32_t i) { return abstracts_[i].id; }, instance.abstract_id);
    if (abstract < 0) return nullptr;
    const AbstractNum& definition = abstracts_[static_cast<uint64_t>(abstract)];
    if (definition.levels[level].present || definition.style_link.empty()) return definition.levels[level].present ? &definition.levels[level] : nullptr;
    // numStyleLink: the levels are those of the list the numbering style puts its paragraphs in (one link is followed).
    const int32_t style = find_style(definition.style_link.view(), StyleType::Numbering);
    if (style < 0 || !(styles_[static_cast<uint64_t>(style)].resolved_para.set & ParaProps::kNumId)) return nullptr;
    num_id = styles_[static_cast<uint64_t>(style)].resolved_para.num_id;
  }
  return nullptr;
}

void DocxReader::resolve_paragraph(ParaState& para) {
  para.resolved = true;
  const int32_t index = para.style >= 0 ? para.style : default_paragraph_style_;
  const Style* style = index >= 0 ? &styles_[static_cast<uint64_t>(index)] : nullptr;
  const ParaProps none;
  const ParaProps& from_style = style ? style->resolved_para : none;

  // The list: numId and ilvl from the paragraph, or else from its style.
  const bool direct_list = para.direct.set & ParaProps::kNumId;
  const int32_t num_id = direct_list ? para.direct.num_id : from_style.set & ParaProps::kNumId ? from_style.num_id : 0;
  const uint32_t level_index = para.direct.set & ParaProps::kLevel ? para.direct.level : from_style.set & ParaProps::kLevel ? from_style.level : 0;
  const Level* level = list_level(num_id, level_index);
  ParaProps from_list;
  if (level) {
    from_list.set = level->set;
    from_list.left = level->left;
    from_list.first = level->first;
  }
  // The list's indents stand below the style's when the style put the paragraph in the list, above them when the paragraph did.
  ParaProps props = para_defaults_;
  if (direct_list) {
    overlay(&props, from_style);
    overlay(&props, from_list);
  } else {
    overlay(&props, from_list);
    overlay(&props, from_style);
  }
  overlay(&props, para.direct);

  para.base = run_defaults_;
  if (style) apply_level(&para.base, style->resolved_run);
  const TextStyle base_style = text_style_of(para.base);

  ParagraphStyle& out = para.out;
  out = ParagraphStyle();
  out.alignment = props.alignment;
  out.list = level ? level->kind : ListKind::None;
  if (out.list != ListKind::None) {
    // The bullet hangs before the text: the model keeps where the bullet stands.
    const int64_t bullet = int64_t{props.left} + (props.first < 0 ? props.first : 0);
    out.left_indent = static_cast<uint16_t>(clamp(bullet, 0, ParagraphStyle::kMaxIndent));
  } else {
    out.left_indent = static_cast<uint16_t>(clamp(props.left, 0, ParagraphStyle::kMaxIndent));
    out.first_indent = static_cast<int16_t>(clamp(props.first, -int64_t{ParagraphStyle::kMaxIndent}, ParagraphStyle::kMaxIndent));
  }
  int64_t percent = 100;
  if (props.rule == LineRule::Auto) {
    percent = (int64_t{props.line < 0 ? -props.line : props.line} * 100 + 120) / 240;
  } else {
    // An exact or least height, against the 1.2 times the font size a single line is.
    const int64_t natural = int64_t{base_style.size} * 12;
    percent = (int64_t{props.line < 0 ? -props.line : props.line} * 100 + natural / 2) / natural;
    if (props.rule == LineRule::AtLeast && percent < 100) percent = 100;
  }
  out.line_spacing = static_cast<uint16_t>(clamp(percent, ParagraphStyle::kMinLineSpacing, ParagraphStyle::kMaxLineSpacing));
  out.space_after = static_cast<uint16_t>(clamp(props.after, 0, ParagraphStyle::kMaxSpace));
  out.page_break_before = props.page_break;

  RunState mark;
  mark.direct = para.mark;
  resolve_run(para, mark);
  para.mark_style = mark.style;
}

void DocxReader::resolve_run(const ParaState& para, RunState& run) const {
  RunProps props = para.base;
  const int32_t character = run.direct.char_style;
  if (character >= 0) apply_level(&props, styles_[static_cast<uint64_t>(character)].resolved_run);
  overlay(&props, run.direct);
  run.style = text_style_of(props);
  run.hidden = props.set & props.on & RunProps::kHidden;
  run.resolved = true;
}

// --- the body

// At the Start of mc:AlternateContent: moves to the Start of the branch to read and returns true, or returns false at its End. The first
// mc:Choice is taken if it holds a text box (a wps shape: its text is the text box's), mc:Fallback otherwise, or the first choice if there
// is no fallback.
bool DocxReader::choose_branch(xml::Reader& reader) {
  const uint32_t depth = reader.depth();
  int32_t choice = -1, fallback = -1;
  bool choice_has_box = false;
  if (probe_budget_ != 0) {
    xml::Reader probe = reader;
    int32_t index = 0;
    while (probe.next_child(depth)) {
      if (probe.is("Choice") && choice < 0) {
        choice = index;
        const uint32_t inner = probe.depth();
        while (probe_budget_ != 0) {
          --probe_budget_;
          const xml::Event event = probe.next();
          if (event == xml::Event::Eof || (event == xml::Event::End && probe.depth() == inner)) break;
          choice_has_box |= event == xml::Event::Start && probe.is("txbxContent");
        }
      } else if (probe.is("Fallback") && fallback < 0) {
        fallback = index;
      }
      ++index;
    }
  }
  const int32_t chosen = choice >= 0 && (choice_has_box || fallback < 0) ? choice : fallback;
  int32_t index = 0;
  while (reader.next_child(depth)) {
    if (chosen < 0 && probe_budget_ == 0 && reader.is("Fallback")) return true;   // (no look was taken: the fallback)
    if (index++ == chosen) return true;
  }
  return false;
}

void DocxReader::read_blocks(xml::Reader& reader, uint32_t depth) {
  while (reader.next_child(depth) && ok()) {
    if (reader.is("p")) {
      read_paragraph(reader);
    } else if (reader.is("tbl") || reader.is("tr") || reader.is("tc") || reader.is("sdt") || reader.is("sdtContent") || reader.is("customXml") ||
               reader.is("ins") || reader.is("moveTo") || reader.is("txbxContent")) {
      // (a table's cells, row by row, become paragraphs; content controls, custom XML and inserted revisions keep what they hold)
      read_blocks(reader, reader.depth());
    } else if (reader.is("AlternateContent")) {
      const uint32_t outer = reader.depth();
      if (choose_branch(reader)) {
        read_blocks(reader, reader.depth());
        while (reader.next_child(outer)) {}
      }
    }
    // (anything else - w:del, w:moveFrom, w:sectPr, bookmarks, tblPr, tcPr - is passed over)
  }
}

void DocxReader::read_paragraph(xml::Reader& reader) {
  ParaState para;
  const uint32_t depth = reader.depth();
  while (reader.next_child(depth) && ok()) {
    if (reader.is("pPr")) {
      parse_ppr(reader, &para.direct, &para.mark, &para.style, &para.section_break);
      continue;
    }
    if (!para.resolved) resolve_paragraph(para);
    read_inline(reader, depth, para);
  }
  if (!ok()) return;
  if (!para.resolved) resolve_paragraph(para);
  if (para.mark.mark_deleted) {
    // The mark is deleted: the text runs on into the next paragraph, which gives the joined one its style.
    flush();
    ParagraphStyle style = para.out;
    if (para.continued && style.list != ListKind::None) {
      style.list = ListKind::None;
      style.left_indent = static_cast<uint16_t>(clamp(int64_t{style.left_indent} + kListHang, 0, ParagraphStyle::kMaxIndent));
    }
    merged_ = true;
    merged_style_ = style;
  } else {
    finish_paragraph(para);
  }
  if (para.section_break) break_before_ = true;
}

// One element directly inside a paragraph (or inside a container in it), which the reader stands at the Start of.
void DocxReader::read_inline(xml::Reader& reader, uint32_t, ParaState& para) {
  if (reader.is("r")) {
    RunState run;
    read_run_content(reader, reader.depth(), para, run);
  } else if (reader.is("hyperlink") || reader.is("smartTag") || reader.is("customXml") || reader.is("sdt") || reader.is("sdtContent") || reader.is("ins") ||
             reader.is("moveTo") || reader.is("fldSimple") || reader.is("dir") || reader.is("bdo")) {
    const uint32_t depth = reader.depth();
    while (reader.next_child(depth) && ok()) read_inline(reader, depth, para);
  } else if (reader.is("AlternateContent")) {
    const uint32_t outer = reader.depth();
    if (choose_branch(reader)) {
      const uint32_t depth = reader.depth();
      while (reader.next_child(depth) && ok()) read_inline(reader, depth, para);
      while (reader.next_child(outer)) {}
    }
  }
  // (w:del, w:moveFrom, math, bookmarks, comments, proofing marks: passed over)
}

void DocxReader::field_char(StringView type) {
  type = type.trimmed();
  if (type.equals("begin")) {
    if (field_depth_ < 64) field_bits_ |= uint64_t{1} << field_depth_;
    ++field_depth_;
  } else if (type.equals("separate")) {
    if (field_depth_ != 0 && field_depth_ <= 64) field_bits_ &= ~(uint64_t{1} << (field_depth_ - 1));
  } else if (type.equals("end")) {
    if (field_depth_ == 0) return;
    --field_depth_;
    if (field_depth_ < 64) field_bits_ &= ~(uint64_t{1} << field_depth_);
  }
}

bool DocxReader::in_instruction() const {
  if (field_depth_ > 64) return true;   // (fields nested this deep are not kept apart)
  const uint64_t open = field_depth_ == 64 ? ~uint64_t{0} : (uint64_t{1} << field_depth_) - 1;
  return (field_bits_ & open) != 0;
}

void DocxReader::read_run_content(xml::Reader& reader, uint32_t depth, ParaState& para, RunState& run) {
  while (reader.next_child(depth) && ok()) {
    if (reader.is("rPr")) {
      parse_rpr(reader, &run.direct);
      run.resolved = false;
      continue;
    }
    if (!run.resolved) resolve_run(para, run);
    StringView value;
    if (reader.is("t")) {
      text_.clear();
      if (!reader.read_text(&text_)) [[unlikely]] return;
      // (a line end in the text is a blank to Word)
      for (uint64_t i = 0; i < text_.size(); ++i)
        if (text_[i] == '\n' || text_[i] == '\r') text_.set(i, ' ');
      add_text(text_.view(), run);
    } else if (reader.is("tab") || reader.is("ptab")) {
      add_char('\t', run);
    } else if (reader.is("br")) {
      if (reader.attribute_local("type", &value) && value.trimmed().equals("page")) {
        if (!run.hidden && !in_instruction()) page_break(para);
      } else {
        add_char(kLineBreakCodePoint, run);
      }
    } else if (reader.is("cr")) {
      add_char(kLineBreakCodePoint, run);
    } else if (reader.is("noBreakHyphen")) {
      add_char(0x2011, run);
    } else if (reader.is("softHyphen")) {
      add_char(0x00AD, run);
    } else if (reader.is("sym")) {
      uint32_t code_point = 0;
      if (reader.attribute_local("char", &value) && parse_hex(value, &code_point) && code_point >= 0x20) add_char(code_point, run);
    } else if (reader.is("fldChar")) {
      if (reader.attribute_local("fldCharType", &value)) field_char(value);
    } else if (reader.is("drawing") || reader.is("pict")) {
      // Pictures are passed over; the text of a text box in them is kept.
      read_objects(reader, reader.depth(), para);
    } else if (reader.is("AlternateContent")) {
      const uint32_t outer = reader.depth();
      if (choose_branch(reader)) {
        read_run_content(reader, reader.depth(), para, run);
        while (reader.next_child(outer)) {}
      }
    } else if (reader.is("ruby")) {
      // The base text is the text; the reading above it (w:rt) is passed over.
      const uint32_t inner = reader.depth();
      while (reader.next_child(inner) && ok()) {
        if (!reader.is("rubyBase")) continue;
        const uint32_t base = reader.depth();
        while (reader.next_child(base) && ok()) read_inline(reader, base, para);
      }
    }
    // (w:delText, w:instrText, w:object, footnote and endnote references, w:lastRenderedPageBreak and the rest: passed over)
  }
}

void DocxReader::read_objects(xml::Reader& reader, uint32_t depth, ParaState& para) {
  while (reader.next_child(depth) && ok()) {
    if (reader.is("txbxContent")) {
      read_text_box(reader, para);
    } else if (reader.is("AlternateContent")) {
      const uint32_t outer = reader.depth();
      if (choose_branch(reader)) {
        read_objects(reader, reader.depth(), para);
        while (reader.next_child(outer)) {}
      }
    } else {
      read_objects(reader, reader.depth(), para);
    }
  }
}

void DocxReader::read_text_box(xml::Reader& reader, ParaState& para) {
  // The box's paragraphs stand apart from the one it is anchored in: what came before it is finished first.
  flush();
  if (out_.paragraph(out_.paragraph_count() - 1).size() != 0) finish_paragraph(para);
  // (the fields of the paragraph around it go on after it)
  const uint64_t bits = field_bits_;
  const uint32_t depth = field_depth_;
  field_bits_ = 0;
  field_depth_ = 0;
  read_blocks(reader, reader.depth());
  field_bits_ = bits;
  field_depth_ = depth;
}

void DocxReader::add_text(StringView text, const RunState& run) {
  if (run.hidden || in_instruction() || text.empty()) return;
  if (!pending_.empty() && !(pending_style_ == run.style)) flush();
  pending_style_ = run.style;
  if (!pending_.append(text)) [[unlikely]] return;
  if (pending_.size() >= 1u << 16) flush();
}

void DocxReader::add_char(uint32_t code_point, const RunState& run) {
  if (run.hidden || in_instruction()) return;
  if (!pending_.empty() && !(pending_style_ == run.style)) flush();
  pending_style_ = run.style;
  if (!append_code_point(&pending_, code_point)) [[unlikely]] return;
}

void DocxReader::flush() {
  if (pending_.empty() || !ok()) return;
  (void)model(out_.append_text(pending_.view(), pending_style_));
  pending_.clear();
}

void DocxReader::finish_paragraph(ParaState& para) {
  flush();
  if (!ok()) return;
  ParagraphStyle style = para.out;
  if (para.continued && style.list != ListKind::None) {
    // (the rest of a list item after a page break is not an item of its own: it stands where the item's text does)
    style.list = ListKind::None;
    style.left_indent = static_cast<uint16_t>(clamp(int64_t{style.left_indent} + kListHang, 0, ParagraphStyle::kMaxIndent));
  }
  style.page_break_before |= break_before_;
  break_before_ = false;
  merged_ = false;
  out_.set_last_paragraph_style(style);
  out_.set_last_empty_style(para.mark_style);
  (void)model(out_.append_paragraph(para.mark_style, ParagraphStyle()));
  para.continued = true;
}

void DocxReader::page_break(ParaState& para) {
  flush();
  if (out_.paragraph(out_.paragraph_count() - 1).size() != 0) finish_paragraph(para);
  break_before_ = true;
}

Status DocxReader::run() {
  if (!zip_.open()) return scratch_.failed() ? Status::OutOfMemory : Status::InvalidData;
  // The main part: the one the package's relationships name, or where it always is.
  String main(scratch_);
  {
    const StringView types[] = {"officeDocument"};
    String target(scratch_);
    (void)relationships(StringView(), types, &target, 1);
    if (!ok()) return Status::OutOfMemory;
    if (!(!target.empty() && find_part(target.view()) ? main.assign(target.view()) : main.assign("word/document.xml"))) [[unlikely]] return Status::OutOfMemory;
  }
  const media::ZipEntry* entry = find_part(main.view());
  if (!entry) return Status::InvalidData;
  if (entry->size > kDocxMaxPartBytes) return Status::TooLarge;

  // Its theme, styles and numbering (beside it where it has no relationships).
  {
    const StringView types[] = {"theme", "styles", "numbering"};
    String targets[3] = {String(scratch_), String(scratch_), String(scratch_)};
    if (!relationships(main.view(), types, targets, 3)) {
      constexpr StringView kUsual[] = {"theme/theme1.xml", "styles.xml", "numbering.xml"};
      for (uint32_t i = 0; i < 3; ++i)
        if (!resolve_target(main.view(), kUsual[i], &targets[i])) [[unlikely]] return Status::OutOfMemory;
    }
    if (!ok()) return Status::OutOfMemory;
    if (!targets[0].empty()) read_theme(targets[0].view());
    if (!targets[1].empty()) read_styles(targets[1].view());
    if (!targets[2].empty()) read_numbering(targets[2].view());
    if (!ok()) return Status::OutOfMemory;
  }

  ByteBuffer document(scratch_);
  if (!load_part(main.view(), &document)) return scratch_.failed() ? Status::OutOfMemory : Status::InvalidData;
  xml::Reader reader(document.view());
  while (reader.next() != xml::Event::Eof && reader.event() != xml::Event::Start) {}
  if (reader.event() != xml::Event::Start || !reader.is("document")) return Status::InvalidData;

  const Status reset = out_.reset(text_style_of(run_defaults_));
  if (reset != Status::Ok) [[unlikely]] return reset;
  const uint32_t root = reader.depth();
  while (reader.next_child(root) && ok())
    if (reader.is("body")) read_blocks(reader, reader.depth());
  flush();
  if (scratch_.failed()) return Status::OutOfMemory;
  if (fatal_ != Status::Ok) return fatal_;
  // The paragraph after the last one read; or, if the last one's mark was deleted, that text with the style it had.
  if (merged_ && out_.paragraph(out_.paragraph_count() - 1).size() != 0) out_.set_last_paragraph_style(merged_style_);
  else out_.drop_empty_last_paragraph();
  return Status::Ok;
}

// --- writing ----------------------------------------------------------------------------------------------------------------------------

constexpr StringView kXmlHead = "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\r\n";
constexpr StringView kMainNamespace = "xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\"";
constexpr StringView kRelationshipsHead = "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">";
constexpr StringView kOfficeRelationship = "http://schemas.openxmlformats.org/officeDocument/2006/relationships/";

// An XML part as it is written: appending goes on after a failure and does nothing, so only the end needs a look.
class Part {
 public:
  explicit Part(allocators::IAllocator& allocator) : text_(allocator) {}
  Part& raw(StringView text) {
    ok_ = ok_ && text_.append(text);
    return *this;
  }
  Part& num(int64_t value) {
    ok_ = ok_ && text_.append_int(value);
    return *this;
  }
  Part& esc(StringView text) {
    ok_ = ok_ && xml::append_escaped(&text_, text, false);
    return *this;
  }
  Part& att(StringView text) {
    ok_ = ok_ && xml::append_escaped(&text_, text, true);
    return *this;
  }
  Part& hex(uint32_t color) {
    ok_ = ok_ && append_hex_color(&text_, color);
    return *this;
  }
  void clear() { text_.clear(); }
  bool ok() const { return ok_; }
  uint64_t size() const { return text_.size(); }
  ConstByteView bytes() const { return text_.view().bytes(); }

 private:
  String text_;
  bool ok_ = true;
};

void put_run_properties(Part& part, const TextStyle& style) {
  const StringView font = font_name_for(style.family);
  part.raw("<w:rPr><w:rFonts w:ascii=\"").att(font).raw("\" w:hAnsi=\"").att(font).raw("\" w:eastAsia=\"").att(font).raw("\" w:cs=\"").att(font).raw("\"/>");
  if (style.bold()) part.raw("<w:b/><w:bCs/>");
  if (style.italic()) part.raw("<w:i/><w:iCs/>");
  if (style.strike()) part.raw("<w:strike/>");
  part.raw("<w:color w:val=\"").hex(style.color).raw("\"/><w:sz w:val=\"").num(style.size).raw("\"/><w:szCs w:val=\"").num(style.size).raw("\"/>");
  if (style.underline()) part.raw("<w:u w:val=\"single\"/>");
  part.raw("</w:rPr>");
}

void put_text(Part& part, StringView text) {
  if (text.empty()) return;
  // (blanks at either end, or two together, are kept only where the text says so)
  const bool preserve = text.front() == ' ' || text.back() == ' ' || text.contains("  ");
  part.raw(preserve ? "<w:t xml:space=\"preserve\">" : "<w:t>").esc(text).raw("</w:t>");
}

void put_runs(Part& part, const Paragraph& paragraph) {
  uint32_t start = 0;
  for (const Run& run : paragraph.runs()) {
    const StringView text = paragraph.text().substr(start, run.end - start);
    start = run.end;
    if (text.empty()) continue;
    part.raw("<w:r>");
    put_run_properties(part, run.style);
    uint64_t from = 0;
    for (uint64_t at = 0; at < text.size();) {
      uint64_t next = at;
      const uint32_t c = next_code_point(text, &next);
      if (c == '\t' || c == kLineBreakCodePoint) {
        put_text(part, text.substr(from, at - from));
        part.raw(c == '\t' ? "<w:tab/>" : "<w:br/>");
        from = next;
      }
      at = next;
    }
    put_text(part, text.substr(from));
    part.raw("</w:r>");
  }
}

// The numbering part: list 0 is the bullets, list 1 the decimal numbers, each with nine levels a quarter inch of hang apart by half
// inches; instance 1 is the bullets, instances 2.. one per run of numbered paragraphs, so that each starts again at 1 as the layout counts.
void put_numbering(Part& part, ArrayView<const uint8_t> levels) {
  part.raw(kXmlHead).raw("<w:numbering ").raw(kMainNamespace).raw(">");
  for (uint32_t list = 0; list < 2; ++list) {
    part.raw("<w:abstractNum w:abstractNumId=\"").num(list).raw("\"><w:multiLevelType w:val=\"hybridMultilevel\"/>");
    for (uint32_t level = 0; level < kLevels; ++level) {
      part.raw("<w:lvl w:ilvl=\"").num(level).raw("\"><w:start w:val=\"1\"/>");
      if (list == 0) part.raw("<w:numFmt w:val=\"bullet\"/><w:lvlText w:val=\"\xE2\x80\xA2\"/>");
      else part.raw("<w:numFmt w:val=\"decimal\"/><w:lvlText w:val=\"%").num(level + 1).raw(".\"/>");
      part.raw("<w:lvlJc w:val=\"left\"/><w:pPr><w:ind w:left=\"").num(int64_t{kListHang} + int64_t{ParagraphStyle::kIndentStep} * level)
          .raw("\" w:hanging=\"").num(kListHang).raw("\"/></w:pPr>");
      if (list == 0) part.raw("<w:rPr><w:rFonts w:ascii=\"Arial\" w:hAnsi=\"Arial\" w:cs=\"Arial\" w:hint=\"default\"/></w:rPr>");
      part.raw("</w:lvl>");
    }
    part.raw("</w:abstractNum>");
  }
  part.raw("<w:num w:numId=\"1\"><w:abstractNumId w:val=\"0\"/></w:num>");
  for (uint64_t i = 0; i < levels.size(); ++i) {
    part.raw("<w:num w:numId=\"").num(static_cast<int64_t>(i) + 2).raw("\"><w:abstractNumId w:val=\"1\"/><w:lvlOverride w:ilvl=\"").num(levels[i])
        .raw("\"><w:startOverride w:val=\"1\"/></w:lvlOverride></w:num>");
  }
  part.raw("</w:numbering>");
}

constexpr StringView kStyles =
    "<w:docDefaults><w:rPrDefault><w:rPr><w:rFonts w:ascii=\"Arial\" w:hAnsi=\"Arial\" w:eastAsia=\"Arial\" w:cs=\"Arial\"/><w:sz w:val=\"22\"/>"
    "<w:szCs w:val=\"22\"/><w:lang w:val=\"en-US\" w:eastAsia=\"en-US\" w:bidi=\"ar-SA\"/></w:rPr></w:rPrDefault><w:pPrDefault><w:pPr>"
    "<w:spacing w:after=\"0\" w:line=\"240\" w:lineRule=\"auto\"/></w:pPr></w:pPrDefault></w:docDefaults>"
    "<w:style w:type=\"paragraph\" w:default=\"1\" w:styleId=\"Normal\"><w:name w:val=\"Normal\"/><w:qFormat/></w:style>"
    "<w:style w:type=\"paragraph\" w:styleId=\"Heading1\"><w:name w:val=\"heading 1\"/><w:basedOn w:val=\"Normal\"/><w:next w:val=\"Normal\"/>"
    "<w:uiPriority w:val=\"9\"/><w:qFormat/><w:pPr><w:keepNext/><w:spacing w:before=\"240\" w:after=\"60\"/><w:outlineLvl w:val=\"0\"/></w:pPr>"
    "<w:rPr><w:b/><w:bCs/><w:sz w:val=\"32\"/><w:szCs w:val=\"32\"/></w:rPr></w:style>"
    "<w:style w:type=\"paragraph\" w:styleId=\"Heading2\"><w:name w:val=\"heading 2\"/><w:basedOn w:val=\"Normal\"/><w:next w:val=\"Normal\"/>"
    "<w:uiPriority w:val=\"9\"/><w:unhideWhenUsed/><w:qFormat/><w:pPr><w:keepNext/><w:spacing w:before=\"240\" w:after=\"60\"/><w:outlineLvl w:val=\"1\"/>"
    "</w:pPr><w:rPr><w:b/><w:bCs/><w:sz w:val=\"28\"/><w:szCs w:val=\"28\"/></w:rPr></w:style>"
    "<w:style w:type=\"paragraph\" w:styleId=\"Heading3\"><w:name w:val=\"heading 3\"/><w:basedOn w:val=\"Normal\"/><w:next w:val=\"Normal\"/>"
    "<w:uiPriority w:val=\"9\"/><w:unhideWhenUsed/><w:qFormat/><w:pPr><w:keepNext/><w:spacing w:before=\"240\" w:after=\"60\"/><w:outlineLvl w:val=\"2\"/>"
    "</w:pPr><w:rPr><w:b/><w:bCs/><w:sz w:val=\"26\"/><w:szCs w:val=\"26\"/></w:rPr></w:style>"
    "<w:style w:type=\"paragraph\" w:styleId=\"ListParagraph\"><w:name w:val=\"List Paragraph\"/><w:basedOn w:val=\"Normal\"/><w:uiPriority w:val=\"34\"/>"
    "<w:qFormat/><w:pPr><w:ind w:left=\"720\"/></w:pPr></w:style>"
    "<w:style w:type=\"character\" w:default=\"1\" w:styleId=\"DefaultParagraphFont\"><w:name w:val=\"Default Paragraph Font\"/><w:uiPriority w:val=\"1\"/>"
    "<w:semiHidden/><w:unhideWhenUsed/></w:style>"
    "<w:style w:type=\"table\" w:default=\"1\" w:styleId=\"TableNormal\"><w:name w:val=\"Normal Table\"/><w:uiPriority w:val=\"99\"/><w:semiHidden/>"
    "<w:unhideWhenUsed/><w:tblPr><w:tblInd w:w=\"0\" w:type=\"dxa\"/><w:tblCellMar><w:top w:w=\"0\" w:type=\"dxa\"/><w:left w:w=\"108\" w:type=\"dxa\"/>"
    "<w:bottom w:w=\"0\" w:type=\"dxa\"/><w:right w:w=\"108\" w:type=\"dxa\"/></w:tblCellMar></w:tblPr></w:style>"
    "<w:style w:type=\"numbering\" w:default=\"1\" w:styleId=\"NoList\"><w:name w:val=\"No List\"/><w:uiPriority w:val=\"99\"/><w:semiHidden/>"
    "<w:unhideWhenUsed/></w:style>";

constexpr StringView kSettings =
    "<w:zoom w:percent=\"100\"/><w:defaultTabStop w:val=\"720\"/><w:characterSpacingControl w:val=\"doNotCompress\"/><w:compat>"
    "<w:compatSetting w:name=\"compatibilityMode\" w:uri=\"http://schemas.microsoft.com/office/word\" w:val=\"15\"/></w:compat>";

constexpr StringView kFonts =
    "<w:font w:name=\"Arial\"><w:panose1 w:val=\"020B0604020202020204\"/><w:charset w:val=\"00\"/><w:family w:val=\"swiss\"/><w:pitch w:val=\"variable\"/></w:font>"
    "<w:font w:name=\"Times New Roman\"><w:panose1 w:val=\"02020603050405020304\"/><w:charset w:val=\"00\"/><w:family w:val=\"roman\"/>"
    "<w:pitch w:val=\"variable\"/></w:font>"
    "<w:font w:name=\"Courier New\"><w:panose1 w:val=\"02070309020205020404\"/><w:charset w:val=\"00\"/><w:family w:val=\"modern\"/><w:pitch w:val=\"fixed\"/>"
    "</w:font>";

// The page the word processor lays out (DocumentLayout.hpp's PageSetup): US Letter with one-inch margins.
constexpr StringView kSection =
    "<w:sectPr><w:pgSz w:w=\"12240\" w:h=\"15840\"/><w:pgMar w:top=\"1440\" w:right=\"1440\" w:bottom=\"1440\" w:left=\"1440\" w:header=\"720\""
    " w:footer=\"720\" w:gutter=\"0\"/><w:cols w:space=\"720\"/></w:sectPr>";

class DocxWriter {
 public:
  DocxWriter(NotingAllocator& scratch, const Document& document, DocxKind kind, ByteBuffer* out)
      : document_(document), kind_(kind), out_(*out), zip_(scratch, out), part_(scratch), body_(scratch), number_levels_(scratch) {}

  Status run();

 private:
  bool add(StringView name, const Part& part);
  bool write_body();

  const Document& document_;
  DocxKind kind_;
  ByteBuffer& out_;
  media::ZipWriter zip_;
  Part part_, body_;
  List<uint8_t> number_levels_;   // the level of each run of numbered paragraphs
  bool too_large_ = false;
};

bool DocxWriter::add(StringView name, const Part& part) {
  if (!part.ok()) [[unlikely]] return false;
  // (a member, its headers and the directory entry must fit in what a zip archive without ZIP64 holds)
  if (part.size() > media::ZipWriter::kMaxBytes - 1024 || out_.size() > media::ZipWriter::kMaxBytes - 1024 - part.size()) [[unlikely]] {
    too_large_ = true;
    return false;
  }
  return zip_.add(name, part.bytes());
}

bool DocxWriter::write_body() {
  Part& part = body_;
  part.raw(kXmlHead).raw("<w:document ").raw(kMainNamespace).raw(" xmlns:r=\"").raw(kOfficeRelationship.without_suffix(1)).raw("\"><w:body>");
  bool numbered = false;   // the paragraph before was numbered
  uint16_t number_indent = 0;
  for (uint32_t p = 0; p < document_.paragraph_count() && part.ok(); ++p) {
    const Paragraph& paragraph = document_.paragraph(p);
    const ParagraphStyle& style = paragraph.style();
    const bool listed = style.list != ListKind::None;
    const uint32_t heading = listed ? 0 : heading_level_of(paragraph);
    part.raw("<w:p><w:pPr>");
    if (heading != 0) part.raw("<w:pStyle w:val=\"Heading").num(heading).raw("\"/>");
    else if (listed) part.raw("<w:pStyle w:val=\"ListParagraph\"/>");
    if (style.page_break_before) part.raw("<w:pageBreakBefore/>");
    if (listed) {
      uint32_t num_id = 1;
      const int64_t level = clamp(style.left_indent / ParagraphStyle::kIndentStep, 0, kLevels - 1);
      if (style.list == ListKind::Number) {
        if (!(numbered && number_indent == style.left_indent) && !number_levels_.push_back(static_cast<uint8_t>(level))) [[unlikely]] return false;
        num_id = static_cast<uint32_t>(number_levels_.count()) + 1;
      }
      part.raw("<w:numPr><w:ilvl w:val=\"").num(level).raw("\"/><w:numId w:val=\"").num(num_id).raw("\"/></w:numPr>");
    }
    numbered = style.list == ListKind::Number;
    number_indent = style.left_indent;
    part.raw("<w:spacing w:before=\"0\" w:after=\"").num(style.space_after).raw("\" w:line=\"").num((int64_t{style.line_spacing} * 240 + 50) / 100)
        .raw("\" w:lineRule=\"auto\"/>");
    // (a list item's text stands kListHang right of its bullet, which hangs in the space before it)
    const int64_t left = int64_t{style.left_indent} + (listed ? kListHang : 0), first = listed ? -int64_t{kListHang} : style.first_indent;
    part.raw("<w:ind w:left=\"").num(left).raw(first < 0 ? "\" w:hanging=\"" : "\" w:firstLine=\"").num(first < 0 ? -first : first).raw("\"/>");
    constexpr StringView kAlignments[] = {"left", "center", "right", "both"};
    part.raw("<w:jc w:val=\"").raw(kAlignments[static_cast<uint32_t>(style.alignment) & 3]).raw("\"/>");
    // The paragraph mark has the style of the last character (of the paragraph, when it is empty): what is typed into it gets it.
    const ArrayView<const Run> runs = paragraph.runs();
    put_run_properties(part, runs[runs.size() - 1].style);
    part.raw("</w:pPr>");
    put_runs(part, paragraph);
    part.raw("</w:p>");
    if (part.size() > media::ZipWriter::kMaxBytes) [[unlikely]] {
      too_large_ = true;
      return false;
    }
  }
  part.raw(kSection).raw("</w:body></w:document>");
  return part.ok();
}

Status DocxWriter::run() {
  bool ok = write_body();
  constexpr StringView kKindTypes[] = {"application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml",
                                       "application/vnd.ms-word.document.macroEnabled.main+xml",
                                       "application/vnd.openxmlformats-officedocument.wordprocessingml.template.main+xml",
                                       "application/vnd.ms-word.template.macroEnabledTemplate.main+xml"};
  constexpr StringView kWordType = "application/vnd.openxmlformats-officedocument.wordprocessingml.";
  if (ok) {
    part_.clear();
    part_.raw(kXmlHead).raw("<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">")
        .raw("<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>")
        .raw("<Default Extension=\"xml\" ContentType=\"application/xml\"/>")
        .raw("<Override PartName=\"/word/document.xml\" ContentType=\"").raw(kKindTypes[static_cast<uint32_t>(kind_) & 3]).raw("\"/>");
    constexpr StringView kParts[] = {"styles", "numbering", "settings", "fontTable"};
    for (const StringView& name : kParts) part_.raw("<Override PartName=\"/word/").raw(name).raw(".xml\" ContentType=\"").raw(kWordType).raw(name).raw("+xml\"/>");
    part_.raw("<Override PartName=\"/docProps/core.xml\" ContentType=\"application/vnd.openxmlformats-package.core-properties+xml\"/>")
        .raw("<Override PartName=\"/docProps/app.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.extended-properties+xml\"/></Types>");
    ok = add("[Content_Types].xml", part_);
  }
  if (ok) {
    part_.clear();
    part_.raw(kXmlHead).raw(kRelationshipsHead)
        .raw("<Relationship Id=\"rId1\" Type=\"").raw(kOfficeRelationship).raw("officeDocument\" Target=\"word/document.xml\"/>")
        .raw("<Relationship Id=\"rId2\" Type=\"http://schemas.openxmlformats.org/package/2006/relationships/metadata/core-properties\" Target=\"docProps/core.xml\"/>")
        .raw("<Relationship Id=\"rId3\" Type=\"").raw(kOfficeRelationship).raw("extended-properties\" Target=\"docProps/app.xml\"/></Relationships>");
    ok = add("_rels/.rels", part_) && add("word/document.xml", body_);
  }
  if (ok) {
    part_.clear();
    part_.raw(kXmlHead).raw(kRelationshipsHead);
    constexpr StringView kTargets[] = {"styles", "numbering", "settings", "fontTable"};
    for (uint32_t i = 0; i < 4; ++i)
      part_.raw("<Relationship Id=\"rId").num(i + 1).raw("\" Type=\"").raw(kOfficeRelationship).raw(kTargets[i]).raw("\" Target=\"").raw(kTargets[i]).raw(".xml\"/>");
    part_.raw("</Relationships>");
    ok = add("word/_rels/document.xml.rels", part_);
  }
  if (ok) {
    part_.clear();
    part_.raw(kXmlHead).raw("<w:styles ").raw(kMainNamespace).raw(">").raw(kStyles).raw("</w:styles>");
    ok = add("word/styles.xml", part_);
  }
  if (ok) {
    part_.clear();
    put_numbering(part_, number_levels_.view());
    ok = add("word/numbering.xml", part_);
  }
  if (ok) {
    part_.clear();
    part_.raw(kXmlHead).raw("<w:settings ").raw(kMainNamespace).raw(">").raw(kSettings).raw("</w:settings>");
    ok = add("word/settings.xml", part_);
  }
  if (ok) {
    part_.clear();
    part_.raw(kXmlHead).raw("<w:fonts ").raw(kMainNamespace).raw(">").raw(kFonts).raw("</w:fonts>");
    ok = add("word/fontTable.xml", part_);
  }
  if (ok) {
    // (no dates: the same document gives the same bytes)
    part_.clear();
    part_.raw(kXmlHead).raw("<cp:coreProperties xmlns:cp=\"http://schemas.openxmlformats.org/package/2006/metadata/core-properties\""
                            " xmlns:dc=\"http://purl.org/dc/elements/1.1/\" xmlns:dcterms=\"http://purl.org/dc/terms/\""
                            " xmlns:dcmitype=\"http://purl.org/dc/dcmitype/\" xmlns:xsi=\"http://www.w3.org/2001/XMLSchema-instance\">"
                            "<cp:revision>1</cp:revision></cp:coreProperties>");
    ok = add("docProps/core.xml", part_);
  }
  if (ok) {
    uint64_t words = 0, characters = 0;
    document_.count(&words, &characters);
    part_.clear();
    part_.raw(kXmlHead).raw("<Properties xmlns=\"http://schemas.openxmlformats.org/officeDocument/2006/extended-properties\""
                            " xmlns:vt=\"http://schemas.openxmlformats.org/officeDocument/2006/docPropsVTypes\"><TotalTime>0</TotalTime><Words>")
        .num(static_cast<int64_t>(words)).raw("</Words><Characters>").num(static_cast<int64_t>(characters))
        .raw("</Characters><Application>TheoryCraftOS Word Processor</Application><DocSecurity>0</DocSecurity><Paragraphs>")
        .num(document_.paragraph_count()).raw("</Paragraphs><ScaleCrop>false</ScaleCrop><LinksUpToDate>false</LinksUpToDate>"
                                              "<SharedDoc>false</SharedDoc><HyperlinksChanged>false</HyperlinksChanged></Properties>");
    ok = add("docProps/app.xml", part_);
  }
  ok = ok && zip_.finish();
  if (ok) return Status::Ok;
  return too_large_ ? Status::TooLarge : Status::OutOfMemory;
}

}  // namespace

bool looks_like_docx(ConstByteView data) {
  const StringView head(data.first(data.size() < 4 ? data.size() : 4));
  if (!head.starts_with("PK\x03\x04") && !head.starts_with("PK\x05\x06")) return false;
  // The end of central directory record: within the last 64 KiB and 22 bytes (its comment may come after it).
  if (data.size() < 22) return false;
  uint64_t end = data.size() - 22, value = 0;
  const uint64_t lowest = data.size() - 22 > 0xFFFF ? data.size() - 22 - 0xFFFF : 0;
  for (;;) {
    if (read_le(data, end, 4, &value) && value == 0x06054b50) break;
    if (end == lowest) return false;
    --end;
  }
  uint64_t entries = 0, directory = 0;
  if (!read_le(data, end + 10, 2, &entries) || !read_le(data, end + 16, 4, &directory)) return false;
  if (entries == 0xFFFF || directory == 0xFFFFFFFF) {
    // ZIP64: the locator before the record says where the ZIP64 record is.
    uint64_t record = 0;
    if (end < 20 || !read_le(data, end - 20, 4, &value) || value != 0x07064b50 || !read_le(data, end - 20 + 8, 8, &record)) return false;
    if (!read_le(data, record, 4, &value) || value != 0x06064b50 || !read_le(data, record + 32, 8, &entries) || !read_le(data, record + 48, 8, &directory))
      return false;
  }
  uint64_t types_method = 1, types_size = 0, types_header = 0;
  bool types = false;
  uint64_t at = directory;
  for (uint64_t i = 0; i < entries && i < media::ZipReader::kMaxEntries; ++i) {
    uint64_t method = 0, compressed = 0, name_size = 0, extra = 0, comment = 0, header = 0;
    if (!read_le(data, at, 4, &value) || value != 0x02014b50 || !read_le(data, at + 10, 2, &method) || !read_le(data, at + 20, 4, &compressed) ||
        !read_le(data, at + 28, 2, &name_size) || !read_le(data, at + 30, 2, &extra) || !read_le(data, at + 32, 2, &comment) ||
        !read_le(data, at + 42, 4, &header))
      break;
    ConstByteView name_bytes;
    if (!data.try_subview(at + 46, name_size, &name_bytes)) break;
    const StringView name(name_bytes);
    if (name.equals_ignore_case("word/document.xml")) return true;
    if (name.equals("[Content_Types].xml")) {
      types = true;
      types_method = method;
      types_size = compressed;
      types_header = header;
    }
    at += 46 + name_size + extra + comment;
  }
  // A main part of another name: the content types say which it is (read where they are stored, not deflated).
  if (!types || types_method != 0) return false;
  uint64_t name_size = 0, extra = 0;
  ConstByteView content;
  if (!read_le(data, types_header, 4, &value) || value != 0x04034b50 || !read_le(data, types_header + 26, 2, &name_size) ||
      !read_le(data, types_header + 28, 2, &extra) || !data.try_subview(types_header + 30 + name_size + extra, types_size, &content))
    return false;
  const StringView text(content);
  for (const StringView& type : kMainTypes)
    if (text.contains(type)) return true;
  return false;
}

Status read_docx(ConstByteView data, Document* out) {
  Status status;
  {
    NotingAllocator scratch(out->allocator());
    DocxReader reader(scratch, data, out);
    status = reader.run();
    if (scratch.failed()) status = Status::OutOfMemory;
  }
  if (status != Status::Ok) (void)out->reset();
  return status;
}

Status write_docx(const Document& document, DocxKind kind, ByteBuffer* out) {
  Status status;
  {
    NotingAllocator scratch(out->allocator());
    DocxWriter writer(scratch, document, kind, out);
    status = writer.run();
    if (status == Status::Ok && scratch.failed()) status = Status::OutOfMemory;
  }
  if (status != Status::Ok) out->clear();
  return status;
}

}  // namespace wordprocessor
