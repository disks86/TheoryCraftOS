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

// The text inside e-Sword modules. A module holds its verses, comments and definitions as pieces of RTF without a header (the modules of
// e-Sword 9 and 10, whose names end in "x") or of HTML (the modules since version 11, whose names end in "i"). Both are read here by one
// walk each, which tells a sink what it finds: text in a style, links (verses, Strong's numbers, morphology codes, notes) and breaks.
// RichTextSink builds a document of the word processor with its links; PlainTextSink gives the words alone, for searching.
//
// Reading is lenient, as e-Sword is: unknown control words and tags are passed over, a piece cut short is read as far as it goes.
// See docs/Bible.md for what is recognised.
#pragma once
#include <stdint.h>

#include "Bible/BookNames.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/String.hpp"
#include "WordProcessor/Document.hpp"

namespace bible {

enum class MarkupKind : uint8_t { Rtf, Html, Osis };

enum class LinkKind : uint8_t {
  Verse,        // a verse or a passage; Link::reference says which
  Strong,       // a Strong's number: "G2316", "H430"
  Morphology,   // a code of a word's form: "V-AAI-3S"
  Note,         // a note of the Bible's own Notes table: "N1"
};

// How a piece of text is marked.
struct MarkStyle {
  bool bold = false, italic = false, underline = false, strike = false, superscript = false, hidden = false;
  bool red = false;            // the words of Jesus
  uint8_t heading = 0;         // 1 to 6
  uint16_t size = 0;           // half points, where the text says one
  uint32_t color = 0;          // 0xFFRRGGBB, or 0 where the text says none
  constexpr bool operator==(const MarkStyle&) const = default;
};

struct BlockStyle {
  wordprocessor::Alignment alignment = wordprocessor::Alignment::Left;
  wordprocessor::ListKind list = wordprocessor::ListKind::None;
  uint16_t indent = 0;         // twips
  constexpr bool operator==(const BlockStyle&) const = default;
};

// What a piece of markup says, in order. Every call returns false to stop (memory ran out).
class IMarkupSink {
 public:
  // UTF-8 without line breaks or control characters.
  [[nodiscard]] virtual bool text(StringView text, const MarkStyle& style) = 0;
  // `shown` is what the link reads as. For a verse `reference` is where it leads.
  [[nodiscard]] virtual bool link(StringView shown, LinkKind kind, StringView target, const Reference& reference, const MarkStyle& style) = 0;
  [[nodiscard]] virtual bool line_break() = 0;
  // Ends the paragraph. What follows stands in a paragraph of this style; without `always`, an empty paragraph is used for it.
  [[nodiscard]] virtual bool paragraph(const BlockStyle& style, bool always) = 0;

 protected:
  constexpr IMarkupSink() = default;
  ~IMarkupSink() = default;
};

// Reads a piece of markup into the sink. False if the sink stopped it or memory ran out.
[[nodiscard]] bool read_markup(allocators::IAllocator& allocator, StringView markup, MarkupKind kind, IMarkupSink& sink);

// The words of a piece, one space between them: without Strong's numbers, codes and note marks.
class PlainTextSink final : public IMarkupSink {
 public:
  explicit PlainTextSink(String* out) : out_(out) {}
  bool text(StringView text, const MarkStyle& style) override;
  bool link(StringView shown, LinkKind kind, StringView target, const Reference& reference, const MarkStyle& style) override;
  bool line_break() override { return space(); }
  bool paragraph(const BlockStyle&, bool) override { return space(); }

 private:
  bool space() { return out_->empty() || out_->view().ends_with(' ') || out_->push_back(' '); }
  String* out_;
};

struct Link {
  explicit Link(allocators::IAllocator& allocator) : target(allocator) {}
  wordprocessor::Range range;
  LinkKind kind = LinkKind::Verse;
  Reference reference;   // of a verse
  String target;
};

// How RichTextSink sets text.
struct RichTextStyle {
  uint16_t size = 24;                       // half points
  wordprocessor::FontFamily family = wordprocessor::FontFamily::Serif;
  uint32_t text = 0xFF000000, background = 0xFFFFFFFF;
  uint32_t link = 0xFF0000C0;
  uint32_t quiet = 0xFF606060;              // Strong's numbers, codes, note marks
  uint32_t red = 0xFFC00000;                // the words of Jesus
  bool red_letters = true;
  bool strongs = true;                      // Strong's numbers and codes are shown
  bool notes = true;                        // note marks are shown
  bool keep_sizes = false;                  // the sizes the text says are kept (for study notes)
};

// Adds pieces to the end of a document, and the links in them to a list.
class RichTextSink final : public IMarkupSink {
 public:
  RichTextSink(wordprocessor::Document* document, List<Link>* links, const RichTextStyle& style) : document_(document), links_(links), style_(style) {}

  bool text(StringView text, const MarkStyle& style) override;
  bool link(StringView shown, LinkKind kind, StringView target, const Reference& reference, const MarkStyle& style) override;
  bool line_break() override;
  bool paragraph(const BlockStyle& style, bool always) override;

  // Text of the caller's own, in a style of the document.
  [[nodiscard]] bool add(StringView text, const wordprocessor::TextStyle& style);
  [[nodiscard]] bool add_link(StringView shown, LinkKind kind, StringView target, const Reference& reference, const wordprocessor::TextStyle& style);
  // The space after the paragraphs that follow (twips).
  void set_space_after(uint16_t twips) { space_after_ = twips; }
  wordprocessor::TextStyle base_style() const;
  const RichTextStyle& style() const { return style_; }

 private:
  wordprocessor::TextStyle style_of(const MarkStyle& style) const;

  wordprocessor::Document* document_;
  List<Link>* links_;
  RichTextStyle style_;
  uint16_t space_after_ = 0;
};

// A colour as it can be read on a background: itself, or `fallback` where the two are too close.
uint32_t readable_color(uint32_t color, uint32_t background, uint32_t fallback);

// Writes a document as a piece of RTF for a module (study notes): bold, italic, underline, strikethrough, sizes other than the usual one,
// the sixteen colours, alignment, indents and lists. read_markup() reads it back. False if memory ran out.
[[nodiscard]] bool write_rtf_fragment(const wordprocessor::Document& document, String* out);

}  // namespace bible
