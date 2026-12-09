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

// A small XML reader for the parts of an Office Open XML package (Pptx.hpp), and the escaping its writer needs. The reader pulls one event
// at a time out of a document it does not own and allocates nothing: names, attribute values and text are views into the document, decoded
// only when asked. The document is untrusted and may be damaged: nothing is read outside it, every call moves on, and a document that is
// cut short (or nested deeper than kMaxDepth) simply ends. It is not a validating reader: tags are not matched by name, a DOCTYPE is passed
// over with its entities undeclared, and only UTF-8 is read.
#pragma once
#include <stdint.h>

#include "Utility/ArrayView.hpp"
#include "Utility/String.hpp"
#include "Utility/StringView.hpp"

namespace presentation::xml {

enum class Event : uint8_t {
  Start,   // <name ...> or <name .../>: name(), the attributes, self_closing()
  End,     // </name>; after an empty tag <name/> too, so that every Start has its End
  Text,    // character data between tags, or a CDATA section: raw_text(), append_text()
  Eof,     // the end of the document (also where it is cut short or too deep)
};

// The name without its namespace prefix ("a:off" -> "off").
StringView local_name(StringView qualified);

// Appends `raw` (character data or an attribute's value as it stands in the document) with its references resolved: &amp; &lt; &gt; &quot;
// &apos; and the numeric &#N; and &#xN; as UTF-8 (U+FFFD for a number that is no character). Anything else after a '&' stays as it is.
// False if memory ran out.
[[nodiscard]] bool append_decoded(String* out, StringView raw);

// Appends `text` as character data (& < > escaped) or, with `attribute`, as an attribute's value between double quotes (also " and the
// tab, line feed and carriage return that a reader would otherwise turn into spaces). Characters XML 1.0 has no way to hold (the control
// characters below U+0020 but tab, LF and CR) are left out. False if memory ran out.
[[nodiscard]] bool append_escaped(String* out, StringView text, bool attribute = false);

class Reader {
 public:
  static constexpr uint32_t kMaxDepth = 128;   // elements inside each other; a document deeper than this ends there

  explicit Reader(StringView document);
  explicit Reader(ConstByteView document) : Reader(StringView(document)) {}

  // Moves to the next event and returns it. Comments, processing instructions, the XML declaration and a DOCTYPE are passed over.
  Event next();
  Event event() const { return event_; }
  // How many elements are open, the one of this Start or End event counted (1 for the document's root). Text: of the element it is in.
  uint32_t depth() const { return depth_; }
  // True once the document ended because it was nested deeper than kMaxDepth.
  bool too_deep() const { return too_deep_; }

  // --- At a Start or an End event
  StringView name() const { return name_; }                            // as written: "a:off"
  StringView local() const { return xml::local_name(name_); }          // "off"
  bool is(StringView local_name) const { return local().equals(local_name); }
  // Start: the tag was an empty one (<name/>). The End event follows at once.
  bool self_closing() const { return self_closing_; }

  // --- At a Start event: the attributes. The value is as written (see append_decoded()); the first attribute of that name counts.
  // By its whole name ("r:id").
  bool attribute(StringView qualified_name, StringView* raw_value) const;
  // By its name without the prefix ("id" finds r:id; an attribute without a prefix is found first).
  bool attribute_local(StringView local_name, StringView* raw_value) const;
  // The attribute as a number: digits with an optional sign, nothing else. False if it is missing or is not one; values outside
  // +-2^62 are clamped.
  bool attribute_int(StringView local_name, int64_t* value) const;
  // The attributes in order. `*cursor` starts at 0 and is moved on; false when there are no more.
  bool next_attribute(uint64_t* cursor, StringView* qualified_name, StringView* raw_value) const;

  // --- At a Text event
  StringView raw_text() const { return text_; }
  bool cdata() const { return cdata_; }
  // The text with its references resolved (a CDATA section has none). False if memory ran out.
  [[nodiscard]] bool append_text(String* out) const;

  // --- Walking
  // At a Start event: moves to the End event of that element, passing over everything inside. Elsewhere it does nothing.
  void skip_element();
  // Moves to the next element directly inside the one that is `parent_depth` deep, wherever inside it the reader is, and returns true at
  // its Start; false at that element's End (or the document's). The usual loop over an element's children:
  //   const uint32_t depth = reader.depth();   // at the parent's Start
  //   while (reader.next_child(depth)) { if (reader.is("off")) ...; }   // a child that is not read through is passed over
  bool next_child(uint32_t parent_depth);
  // At a Start event: appends all the character data inside the element (that of the elements inside it too) and moves to its End.
  // False if memory ran out (the reader then stands somewhere inside).
  [[nodiscard]] bool read_text(String* out);

 private:
  StringView document_;
  uint64_t at_ = 0;
  StringView name_, attributes_, text_;
  uint32_t depth_ = 0;
  Event event_ = Event::Text;   // (before the first next(): an empty text)
  bool self_closing_ = false, cdata_ = false, too_deep_ = false;
};

}  // namespace presentation::xml
