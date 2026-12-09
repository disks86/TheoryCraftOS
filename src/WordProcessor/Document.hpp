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

// The document of the word processor (docs/WordProcessor.md): paragraphs of UTF-8 text, each divided into runs of one character style, with a
// paragraph style. No user interface, no fonts and no files: the layout (DocumentLayout.hpp), the file formats (Rtf.hpp) and the view
// (Gui/Controls/DocumentView.hpp) are built on it.
//
// Every change goes through the document and can be taken back: a change records the paragraphs it touches as they were, so undo and redo
// swap paragraphs in and out and cost what the change cost, not what the document weighs. A run of typing (or of erasing) is one step.
// A change that runs out of memory leaves the document as it was.
#pragma once
#include <stdint.h>

#include "Allocators/IAllocator.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/String.hpp"
#include "Utility/StringView.hpp"
#include "Utility/UniquePointer.hpp"

namespace wordprocessor {

enum class Status : uint8_t {
  Ok,
  OutOfMemory,
  TooLarge,     // the document, a paragraph or the number of paragraphs would pass its limit
  InvalidData,  // a file that is not what it should be
};

// The three font families the system has in regular, bold, italic and bold italic (Font/BundledFonts.hpp).
enum class FontFamily : uint8_t { Sans, Serif, Mono, Count };

// How characters look. Sizes are half points, as RTF counts them (24 is 12 pt).
struct TextStyle {
  static constexpr uint8_t kBold = 1 << 0, kItalic = 1 << 1, kUnderline = 1 << 2, kStrike = 1 << 3;
  static constexpr uint16_t kMinSize = 12, kMaxSize = 192, kDefaultSize = 22;

  uint32_t color = 0xFF000000;   // 0xAARRGGBB (always opaque)
  uint16_t size = kDefaultSize;
  FontFamily family = FontFamily::Sans;
  uint8_t flags = 0;

  constexpr bool bold() const { return flags & kBold; }
  constexpr bool italic() const { return flags & kItalic; }
  constexpr bool underline() const { return flags & kUnderline; }
  constexpr bool strike() const { return flags & kStrike; }
  constexpr bool operator==(const TextStyle&) const = default;
};
static_assert(sizeof(TextStyle) == 8);

// Which parts of a TextStyle a change sets (or, from common_style, which parts are the same over a range).
namespace text_mask {
inline constexpr uint32_t kFamily = 1 << 0, kSize = 1 << 1, kBold = 1 << 2, kItalic = 1 << 3, kUnderline = 1 << 4, kStrike = 1 << 5, kColor = 1 << 6;
inline constexpr uint32_t kAll = (1 << 7) - 1;
}  // namespace text_mask

enum class Alignment : uint8_t { Left, Center, Right, Justify };
enum class ListKind : uint8_t { None, Bullet, Number };

// How a paragraph is set. Lengths are twips (1/20 pt, 1440 to the inch), as RTF counts them.
struct ParagraphStyle {
  static constexpr uint16_t kIndentStep = 720, kMaxIndent = 720 * 12, kMaxSpace = 1440;
  static constexpr uint16_t kMinLineSpacing = 50, kMaxLineSpacing = 400;

  uint16_t left_indent = 0;
  int16_t first_indent = 0;       // of the first line, relative to left_indent (negative: hanging)
  uint16_t line_spacing = 100;    // percent of the font's line height
  uint16_t space_after = 0;
  Alignment alignment = Alignment::Left;
  ListKind list = ListKind::None;
  bool page_break_before = false;

  constexpr bool operator==(const ParagraphStyle&) const = default;
};

namespace paragraph_mask {
inline constexpr uint32_t kAlignment = 1 << 0, kList = 1 << 1, kLeftIndent = 1 << 2, kFirstIndent = 1 << 3, kLineSpacing = 1 << 4, kSpaceAfter = 1 << 5,
                          kPageBreak = 1 << 6;
inline constexpr uint32_t kAll = (1 << 7) - 1;
}  // namespace paragraph_mask

// A soft line break inside a paragraph (Shift+Enter, RTF's \line): U+2028 LINE SEPARATOR.
inline constexpr char kLineBreak[] = "\xE2\x80\xA8";
inline constexpr uint32_t kLineBreakCodePoint = 0x2028;

// A place in the text: before the byte `offset` of paragraph `paragraph` (always at the start of a character).
struct Position {
  uint32_t paragraph = 0;
  uint32_t offset = 0;
  constexpr bool operator==(const Position&) const = default;
  constexpr bool operator<(const Position& other) const { return paragraph != other.paragraph ? paragraph < other.paragraph : offset < other.offset; }
  constexpr bool operator<=(const Position& other) const { return !(other < *this); }
};

struct Range {
  Position start, end;
  constexpr bool empty() const { return start == end; }
};

// Characters [previous run's end, end) of a paragraph in one style.
struct Run {
  uint32_t end = 0;
  TextStyle style;
};

class Paragraph {
 public:
  explicit Paragraph(allocators::IAllocator& allocator) : text_(allocator), runs_(allocator) {}
  Paragraph(const Paragraph&) = delete;
  Paragraph& operator=(const Paragraph&) = delete;

  StringView text() const { return text_.view(); }
  uint32_t size() const { return static_cast<uint32_t>(text_.size()); }
  // The runs: at least one, the last ends at size(); none is empty unless the paragraph is (then there is exactly one).
  ArrayView<const Run> runs() const { return runs_.view(); }
  const ParagraphStyle& style() const { return style_; }
  // Names this state of the paragraph: it changes with every change, and a copy (an undo step) has its original's. What is cached per
  // paragraph (its layout, its spelling) is cached under it.
  uint32_t revision() const { return revision_; }

  // The style of the character at `offset` (of the last one at the end, of the paragraph when it is empty).
  TextStyle style_at(uint32_t offset) const;
  // The style typing at `offset` continues: that of the character before it (of the first one at the start).
  TextStyle style_before(uint32_t offset) const { return style_at(offset ? offset - 1 : 0); }

 private:
  friend class Document;
  [[nodiscard]] bool init(const TextStyle& style);
  [[nodiscard]] bool copy_from(const Paragraph& other);
  [[nodiscard]] bool insert(uint32_t offset, StringView text, const TextStyle& style);
  // The characters [from, to) of `source`, with their styles, inserted at `offset`.
  [[nodiscard]] bool insert_slice(uint32_t offset, const Paragraph& source, uint32_t from, uint32_t to);
  void erase(uint32_t from, uint32_t to);
  [[nodiscard]] bool apply(uint32_t from, uint32_t to, uint32_t mask, const TextStyle& style);
  // A run boundary at `offset`; the index of the run that starts there (the count of runs at the end).
  [[nodiscard]] bool split_at(uint32_t offset, uint32_t* index);
  void normalize(const TextStyle& when_empty);

  String text_;
  List<Run> runs_;
  ParagraphStyle style_;
  uint32_t revision_ = 0;
};

// Why a change is made: neighbouring changes of the kinds Typing and Erasing join into one undo step.
enum class EditKind : uint8_t { Other, Typing, Erasing };

class Document {
 public:
  static constexpr uint64_t kMaxBytes = 16ull << 20;           // the text of all paragraphs
  static constexpr uint32_t kMaxParagraphs = 1u << 18;
  static constexpr uint32_t kMaxParagraphBytes = 1u << 20;
  static constexpr uint32_t kMaxUndoSteps = 200;
  static constexpr uint64_t kMaxUndoBytes = 32ull << 20;

  explicit Document(allocators::IAllocator& allocator);
  Document(const Document&) = delete;
  Document& operator=(const Document&) = delete;

  allocators::IAllocator& allocator() const { return allocator_; }

  // --- Reading
  uint32_t paragraph_count() const { return static_cast<uint32_t>(paragraphs_.count()); }
  const Paragraph& paragraph(uint32_t index) const { return *paragraphs_[index]; }
  uint64_t byte_count() const { return bytes_; }
  Position start() const { return Position(); }
  Position end() const { return Position{paragraph_count() - 1, paragraph(paragraph_count() - 1).size()}; }
  // `position` moved into the document and onto the start of a character.
  Position clamp(Position position) const;
  Range ordered(Range range) const;
  // The text of `range`, paragraphs separated by '\n'. False if memory ran out.
  [[nodiscard]] bool text_of(Range range, String* out) const;
  [[nodiscard]] bool text(String* out) const { return text_of(Range{start(), end()}, out); }
  // The style typing at `position` continues.
  TextStyle typing_style(Position position) const;
  // The style of the first character of `range`, and in `*same` the text_mask parts that every character of the range shares with it.
  TextStyle common_style(Range range, uint32_t* same) const;
  // The same for the paragraphs the range touches.
  ParagraphStyle common_paragraph_style(Range range, uint32_t* same) const;
  // Words (runs of letters, digits and apostrophes) and characters (code points) in the document.
  void count(uint64_t* words, uint64_t* characters) const;

  // --- Moving about (all results are clamped positions)
  Position next_character(Position position) const;
  Position previous_character(Position position) const;
  // The start of the next word / of this or the previous word, as Ctrl+Right and Ctrl+Left move.
  Position next_word(Position position) const;
  Position previous_word(Position position) const;
  // The word at `position` (a double click): empty if there is none there.
  Range word_at(Position position) const;
  // The next (or, backward, the previous) place `needle` is found from `from` on, wrapping around once. A needle does not span paragraphs.
  [[nodiscard]] bool find(StringView needle, Position from, bool forward, bool match_case, Range* found) const;

  // --- Changing. `end`, where given, is where the caret belongs afterwards.
  // Replaces `range` with `text` ('\n' starts a paragraph; other control characters are dropped, bytes that are not UTF-8 become U+FFFD).
  // The new text gets `style`, or with nullptr the style typing at the range's start continues.
  [[nodiscard]] Status replace(Range range, StringView text, const TextStyle* style, EditKind kind, Position* end);
  // Replaces `range` with the content of another document, with its character styles; its paragraphs after the first bring their
  // paragraph styles too.
  [[nodiscard]] Status replace_with(Range range, const Document& fragment, Position* end);
  // Replaces every occurrence of `needle` (as find() finds them) with `with`, each in the style of the text it replaces, as one undo
  // step. `with` is one line: InvalidData if it has a line break. `*count` is how many were replaced; `*end` the end of the last.
  [[nodiscard]] Status replace_all(StringView needle, StringView with, bool match_case, uint32_t* count, Position* end);
  // Makes `out` (emptied first) a copy of `range`.
  [[nodiscard]] Status copy_range(Range range, Document* out) const;
  [[nodiscard]] Status set_text_style(Range range, uint32_t mask, const TextStyle& style);
  // Sets the paragraphs the range touches.
  [[nodiscard]] Status set_paragraph_style(Range range, uint32_t mask, const ParagraphStyle& style);

  // --- Undo. `caret` gets where the change was.
  bool can_undo() const { return undo_.count() != 0; }
  bool can_redo() const { return redo_.count() != 0; }
  bool undo(Range* selection);
  bool redo(Range* selection);
  // The next change starts a step of its own (the caret moved, the document was saved).
  void break_typing() { joinable_ = false; }

  // --- The file
  bool modified() const { return state_ != saved_state_; }
  void mark_saved() {
    saved_state_ = state_;
    joinable_ = false;
  }

  // --- Building a document (reading a file): no undo steps; the history is emptied.
  // One empty paragraph in `style`.
  [[nodiscard]] Status reset(const TextStyle& style = TextStyle(), const ParagraphStyle& paragraph = ParagraphStyle());
  // Adds text to the last paragraph. The text must be valid: no line breaks or control characters (they are dropped as in replace()).
  [[nodiscard]] Status append_text(StringView text, const TextStyle& style);
  // Ends the last paragraph and starts a new one in the given styles.
  [[nodiscard]] Status append_paragraph(const TextStyle& style, const ParagraphStyle& paragraph);
  void set_last_paragraph_style(const ParagraphStyle& paragraph);
  // The style an empty last paragraph has (what is typed into it gets it).
  void set_last_empty_style(const TextStyle& style);
  // Drops the last paragraph if it is empty and not the only one (a file's final paragraph mark).
  void drop_empty_last_paragraph();

 private:
  // What a change replaced: `paragraphs` stood where `count` paragraphs stand now, from `first` on. Undo swaps them back (and the step
  // then holds what redo needs).
  struct Step {
    explicit Step(allocators::IAllocator& allocator) : paragraphs(allocator) {}
    List<UniquePointer<Paragraph>> paragraphs;
    uint32_t first = 0, count = 0;
    Range before, after;        // the selection to restore
    uint64_t state_before = 0, state_after = 0;
    uint64_t bytes = 0;         // of `paragraphs`
    EditKind kind = EditKind::Other;
  };

  UniquePointer<Paragraph> make_paragraph(const TextStyle& style, const ParagraphStyle& paragraph);
  UniquePointer<Paragraph> clone(const Paragraph& paragraph);
  void touch(Paragraph& paragraph) { paragraph.revision_ = ++revision_; }
  // Starts a step over the paragraphs [first, last]: they are copied. Null if memory ran out.
  Step* begin_step(uint32_t first, uint32_t last, EditKind kind, Range before);
  // The change is done: `count` paragraphs stand there now.
  void finish_step(Step* step, uint32_t count, Range after);
  // The change failed: the paragraphs are put back as they were.
  void abandon_step(Step* step);
  [[nodiscard]] bool swap_step(Step& step);
  void trim_history();
  void forget_history();
  [[nodiscard]] bool sanitize(StringView text, String* out) const;
  [[nodiscard]] Status erase_inside(Range range);
  [[nodiscard]] Status insert_lines(Position at, StringView text, const TextStyle& style, Position* end);
  [[nodiscard]] Status insert_fragment(Position at, const Document& fragment, Position* end);
  [[nodiscard]] Status split_paragraph(Position at);
  uint32_t boundary_before(const Paragraph& paragraph, uint32_t offset) const;

  allocators::IAllocator& allocator_;
  List<UniquePointer<Paragraph>> paragraphs_;
  List<UniquePointer<Step>> undo_, redo_;
  uint64_t bytes_ = 0;
  uint64_t state_ = 0, saved_state_ = 0, next_state_ = 0;
  uint64_t undo_bytes_ = 0;
  uint32_t revision_ = 0;
  bool joinable_ = false;   // the last step may take the next change of its kind
};

}  // namespace wordprocessor
