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

// A word list stored as a minimal word graph (a DAWG: a trie whose equal sub-trees are stored once), read in place. A language's
// dictionary is one of these: 167 000 English words take 560 KiB, a lookup walks one edge a letter, and the words near a misspelling
// are found by walking the graph with an edit-distance row instead of comparing against every word.
//
// The data is an array of 32-bit words, written by scripts/gen_spelling_dictionary.py (the format is described there): a header and
// then edges; a node is a run of edges sorted by their byte. open() checks the whole array once (every edge points below itself, so
// every walk ends; every node ends inside the array), after which no lookup can leave it, whatever the array held.
//
// A WordGraph does not change after open() and holds no state between calls: any number of threads may use one at the same time.
#pragma once
#include <stdint.h>
#include "Proofing/ProofingTypes.hpp"
#include "Proofing/TextScanner.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/StringView.hpp"

namespace proofing {

class WordGraph {
 public:
  static constexpr uint32_t kMagic = 0x47574354;   // "TCWG"
  static constexpr uint32_t kVersion = 1;
  static constexpr uint32_t kHeaderWords = 8;
  // Header words.
  enum : uint32_t { kHeaderMagic, kHeaderVersion, kHeaderEdges, kHeaderRoot, kHeaderWordCount, kHeaderLongest, kHeaderChecksum, kHeaderReserved };
  // Edge bits.
  static constexpr uint32_t kEdgeLast = 1u << 8;
  static constexpr uint32_t kEdgeWord = 1u << 9;
  static constexpr uint32_t kEdgeNoSuggest = 1u << 10;
  static constexpr uint32_t kEdgeCommon = 1u << 11;
  static constexpr uint32_t kChildShift = 12;

  // What is known about a word of the list.
  struct Match {
    bool found = false;
    bool no_suggest = false;   // a word that is accepted but never offered (hunspell's NOSUGGEST)
    bool common = false;       // one of the most common words
  };

  // The working memory of for_each_near(): the edit-distance row of every letter of the path walked so far. About 2.5 KiB, so a
  // caller on a small stack allocates it.
  struct NearScratch {
    uint8_t rows[kMaxWordBytes + 2][kMaxWordBytes + 1];
    uint32_t edges[kMaxWordBytes + 1];
    char path[kMaxWordBytes + 1];
  };

  constexpr WordGraph() = default;

  // Uses `data` (which must outlive the graph) after checking it. InvalidData, and the graph stays empty, if it is not a word graph.
  [[nodiscard]] Status open(ArrayView<const uint32_t> data);
  bool is_open() const { return !edges_.empty(); }
  uint32_t word_count() const { return word_count_; }
  uint32_t longest_word() const { return longest_; }

  // The word exactly as written.
  Match find(StringView word) const;
  // The word whatever its capitalization (ASCII letters): the first spelling the graph has, written to *spelled if given.
  Match find_ignoring_case(StringView word, Word* spelled = nullptr) const;

  // Calls visit(StringView spelled, uint32_t distance, Match) for every word within `max_distance` edits of `word`, where an edit
  // adds, drops or changes a letter or swaps two neighbours, and letters differing only in case count as equal. `word` is at most
  // kMaxWordBytes long (longer: nothing is visited). The view handed to visit is valid during the call only.
  template <class Visit>
  void for_each_near(StringView word, uint32_t max_distance, NearScratch* scratch, Visit&& visit) const;

  // Calls visit(StringView word, Match) for every word, in byte order.
  template <class Visit>
  void for_each_word(Visit&& visit) const;

  // FNV-1a over the little-endian bytes of the edges, as the header holds it.
  static uint32_t checksum(ArrayView<const uint32_t> edges);

 private:
  static constexpr uint8_t byte_of(uint32_t edge) { return static_cast<uint8_t>(edge); }
  static constexpr uint32_t child_of(uint32_t edge) { return edge >> kChildShift; }
  static constexpr Match match_of(uint32_t edge) {
    return Match{(edge & kEdgeWord) != 0, (edge & kEdgeNoSuggest) != 0, (edge & kEdgeCommon) != 0};
  }
  // The edge of the node at `node` that consumes `byte`, or 0 (which is never an edge: index 0 is a spare word).
  uint32_t edge_for(uint32_t node, uint8_t byte) const;
  bool find_folded(uint32_t node, StringView rest, Word* spelled, Match* out) const;

  ArrayView<const uint32_t> edges_;   // (index 0 is unused, so a child index of 0 means "no children")
  uint32_t root_ = 0;
  uint32_t word_count_ = 0;
  uint32_t longest_ = 0;
};

template <class Visit>
void WordGraph::for_each_near(StringView word, uint32_t max_distance, NearScratch* scratch, Visit&& visit) const {
  const uint32_t length = static_cast<uint32_t>(word.size());
  if (root_ == 0 || word.size() > kMaxWordBytes) return;
  char lowered[kMaxWordBytes + 1];
  for (uint32_t i = 0; i < length; ++i) lowered[i] = to_ascii_lower(word[i]);
  const ArrayView<const char> target(lowered, length);

  for (uint32_t j = 0; j <= length; ++j) scratch->rows[0][j] = static_cast<uint8_t>(j);
  // A depth-first walk without recursion: `edge` is the edge being tried at `depth` letters, scratch->edges the ones taken above it.
  uint32_t depth = 0;
  uint32_t edge = root_;
  for (;;) {
    const uint32_t bits = edges_[edge];
    const char letter = static_cast<char>(byte_of(bits));
    const char lower = to_ascii_lower(letter);
    scratch->path[depth] = letter;
    const ArrayView<const uint8_t> above(scratch->rows[depth]);
    const ArrayView<uint8_t> row(scratch->rows[depth + 1]);
    row[0] = static_cast<uint8_t>(depth + 1);
    uint32_t best = row[0];
    for (uint32_t j = 1; j <= length; ++j) {
      const uint32_t change = above[j - 1] + (target[j - 1] != lower);
      const uint32_t drop = above[j] + 1u;
      const uint32_t add = row[j - 1] + 1u;
      uint32_t cost = change < drop ? change : drop;
      cost = cost < add ? cost : add;
      // Two neighbouring letters swapped.
      if (depth >= 1 && j >= 2 && target[j - 1] == to_ascii_lower(scratch->path[depth - 1]) && target[j - 2] == lower) {
        const uint32_t swap = scratch->rows[depth - 1][j - 2] + 1u;
        cost = cost < swap ? cost : swap;
      }
      row[j] = static_cast<uint8_t>(cost);
      best = best < cost ? best : cost;
    }
    if ((bits & kEdgeWord) && row[length] <= max_distance) visit(StringView(scratch->path, depth + 1), uint32_t{row[length]}, match_of(bits));

    const uint32_t child = child_of(bits);
    if (child != 0 && best <= max_distance && depth + 1 < kMaxWordBytes) {
      scratch->edges[depth] = edge;
      ++depth;
      edge = child;
      continue;
    }
    // The next edge of this node, or of the nearest node above that has one left.
    while (edges_[edge] & kEdgeLast) {
      if (depth == 0) return;
      --depth;
      edge = scratch->edges[depth];
    }
    ++edge;
  }
}

template <class Visit>
void WordGraph::for_each_word(Visit&& visit) const {
  if (root_ == 0) return;
  uint32_t taken[kMaxWordBytes + 1];
  char path[kMaxWordBytes + 1];
  uint32_t depth = 0;
  uint32_t edge = root_;
  for (;;) {
    const uint32_t bits = edges_[edge];
    path[depth] = static_cast<char>(byte_of(bits));
    if (bits & kEdgeWord) visit(StringView(path, depth + 1), match_of(bits));
    const uint32_t child = child_of(bits);
    if (child != 0 && depth + 1 < kMaxWordBytes) {
      taken[depth] = edge;
      ++depth;
      edge = child;
      continue;
    }
    while (edges_[edge] & kEdgeLast) {
      if (depth == 0) return;
      --depth;
      edge = taken[depth];
    }
    ++edge;
  }
}

}  // namespace proofing
