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

// The Unicode Bidirectional Algorithm (UAX #9, revision 46: Unicode 15): in which order the characters of a paragraph are seen when some of them run
// from right to left. Paragraph::resolve() does the rules P2 to I2 (explicit embeddings, overrides and isolates, numbers, bracket pairs, neutrals) and
// leaves a level per character - even: left to right, odd: right to left. The caller breaks the paragraph into lines, has the white space at each
// line's end put at the paragraph's level (L1, reset_line()), orders the pieces of a line with visual_order() (L2), and shows mirrored() characters in
// right-to-left runs (L4; FontSet::shape() does, and keeps marks behind their letter: L3).
#pragma once
#include "Allocators/IAllocator.hpp"
#include "Font/BidiClass.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"

namespace font::bidi {

constexpr uint8_t kMaxDepth = 125;   // the highest level an embedding can have

enum class Direction : uint8_t {
  LeftToRight,
  RightToLeft,
  Auto,   // that of the first strong character (P2, P3); left to right without one
};

// The level of the first strong character outside isolates (P2, P3): 0, 1, or `otherwise` if there is none.
uint8_t first_strong_level(ArrayView<const uint32_t> text, uint8_t otherwise);

class Paragraph {
 public:
  explicit Paragraph(allocators::IAllocator& allocator) : classes_(allocator), kinds_(allocator), levels_(allocator), match_(allocator), kept_(allocator), runs_(allocator), run_of_(allocator),
        sequence_(allocator), open_(allocator), pairs_(allocator) {}
  Paragraph(const Paragraph&) = delete;
  Paragraph& operator=(const Paragraph&) = delete;

  // Works out the levels of one paragraph, given as code points. (A paragraph separator in the middle gets the paragraph's level; splitting the text
  // there is the caller's.) False if memory ran out.
  [[nodiscard]] bool resolve(ArrayView<const uint32_t> text, Direction direction);

  uint8_t base_level() const { return base_; }
  // One level per character. Those the algorithm takes out (X9: the controls and other characters that are not seen) have the level of the one before.
  ArrayView<const uint8_t> levels() const { return levels_.view(); }
  // L1 for the line [from, to): separators, and white space before them and at the line's end, get the paragraph's level.
  void reset_line(uint64_t from, uint64_t to);

 private:
  static constexpr uint32_t kNone = 0xFFFFFFFFu;
  struct Run {
    uint32_t first, last;   // indexes into kept_, last inclusive
    uint8_t level;          // before I1 and I2
  };
  struct Pair {
    uint32_t open, close;   // indexes into sequence_
  };

  [[nodiscard]] bool match_isolates();
  void explicit_levels(ArrayView<const uint32_t> text);
  [[nodiscard]] bool resolve_sequences(ArrayView<const uint32_t> text);
  void resolve_weak(Class start);
  [[nodiscard]] bool resolve_brackets(ArrayView<const uint32_t> text, Class start, Class embedding);
  void resolve_neutrals(Class start, Class end, Class embedding);

  List<Class> classes_, kinds_;      // per character: as the tables say, and what the rules have made of it
  List<uint8_t> levels_;
  List<uint32_t> match_;             // per character: for an isolate initiator its PDI (kNone: to the end), for a PDI its initiator (kNone: it closes nothing)
  List<uint32_t> kept_;              // the characters rule X9 leaves, by index
  List<Run> runs_;                   // the level runs of kept_
  List<uint32_t> run_of_;            // per character: the run it starts (kNone: it starts none)
  List<uint32_t> sequence_;          // the characters of the isolating run sequence being resolved
  List<uint32_t> open_;              // isolates that are open (match_isolates)
  List<Pair> pairs_;
  uint8_t base_ = 0;
};

// L2: writes to `order` (as long as `levels`) which piece stands at each place of a line, from the left, given the pieces' levels in reading order.
void visual_order(ArrayView<const uint8_t> levels, ArrayView<uint32_t> order);

// How the letters of a text join (the Unicode Standard, section 9.2): per character kJoinsPrevious and kJoinsNext, 0 for one that does not join. Marks
// and other transparent characters are passed over and have neither.
constexpr uint8_t kJoinsPrevious = 1, kJoinsNext = 2;
// `before` and `after`: whether a letter outside the text would join at that end.
void joining_links(ArrayView<const uint32_t> text, bool before, bool after, ArrayView<uint8_t> links);

}  // namespace font::bidi
