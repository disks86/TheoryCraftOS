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

#include "Proofing/WordGraph.hpp"

namespace proofing {

uint32_t WordGraph::checksum(ArrayView<const uint32_t> edges) {
  uint32_t hash = 2166136261u;
  for (uint32_t edge : edges) {
    for (uint32_t shift = 0; shift < 32; shift += 8) hash = (hash ^ ((edge >> shift) & 0xFF)) * 16777619u;
  }
  return hash;
}

Status WordGraph::open(ArrayView<const uint32_t> data) {
  edges_ = ArrayView<const uint32_t>();
  root_ = word_count_ = longest_ = 0;

  // A header, the spare word at index 0 and one edge at least.
  if (data.size() < kHeaderWords + 2) [[unlikely]] return Status::InvalidData;
  const ArrayView<const uint32_t> header = data.first(kHeaderWords);
  const ArrayView<const uint32_t> edges = data.subview(kHeaderWords);
  const uint64_t count = edges.size();
  if (header[kHeaderMagic] != kMagic || header[kHeaderVersion] != kVersion || header[kHeaderEdges] != count ||
      count > (uint64_t{1} << (32 - kChildShift)) || header[kHeaderLongest] > kMaxWordBytes) [[unlikely]]
    return Status::InvalidData;
  const uint32_t root = header[kHeaderRoot];
  if (root == 0 || root >= count) [[unlikely]] return Status::InvalidData;
  if (header[kHeaderChecksum] != checksum(edges)) [[unlikely]] return Status::InvalidData;

  // A node starts right after the last edge of another (or at index 1).
  const auto starts_node = [&](uint32_t index) { return index == 1 || (edges[index - 1] & kEdgeLast) != 0; };
  if (!starts_node(root)) [[unlikely]] return Status::InvalidData;
  for (uint64_t i = 1; i < count; ++i) {
    const uint32_t edge = edges[i];
    const uint32_t child = child_of(edge);
    // Children lie below their parents, which is what makes every walk end; an edge that leads nowhere must end a word.
    if (child >= i || (child != 0 && !starts_node(child)) || (child == 0 && !(edge & kEdgeWord))) [[unlikely]] return Status::InvalidData;
    // A node's edges are sorted by byte, and its last edge is inside the array.
    if (!(edge & kEdgeLast) && (i + 1 >= count || byte_of(edges[i + 1]) <= byte_of(edge))) [[unlikely]] return Status::InvalidData;
  }

  edges_ = edges;
  root_ = root;
  word_count_ = header[kHeaderWordCount];
  longest_ = header[kHeaderLongest];
  return Status::Ok;
}

uint32_t WordGraph::edge_for(uint32_t node, uint8_t byte) const {
  for (uint32_t i = node;; ++i) {
    const uint32_t edge = edges_[i];
    const uint8_t have = byte_of(edge);
    if (have == byte) return i;
    if ((have > byte) | ((edge & kEdgeLast) != 0)) return 0;
  }
}

WordGraph::Match WordGraph::find(StringView word) const {
  if (root_ == 0 || word.empty()) return Match();
  uint32_t node = root_;
  const uint64_t last = word.size() - 1;
  for (uint64_t i = 0;; ++i) {
    const uint32_t at = edge_for(node, static_cast<uint8_t>(word[i]));
    if (at == 0) return Match();
    const uint32_t edge = edges_[at];
    if (i == last) return (edge & kEdgeWord) ? match_of(edge) : Match();
    node = child_of(edge);
    if (node == 0) return Match();
  }
}

bool WordGraph::find_folded(uint32_t node, StringView rest, Word* spelled, Match* out) const {
  const char letter = rest[0];
  // The letter as written first, then in its other case.
  const char other = is_ascii_lower(letter) ? to_ascii_upper(letter) : to_ascii_lower(letter);
  const char tries[2] = {letter, other};
  const uint32_t try_count = other == letter ? 1 : 2;
  const uint32_t depth = spelled->size;
  for (uint32_t t = 0; t < try_count; ++t) {
    const uint32_t at = edge_for(node, static_cast<uint8_t>(tries[t]));
    if (at == 0) continue;
    const uint32_t edge = edges_[at];
    spelled->size = static_cast<uint8_t>(depth);
    if (!spelled->push_back(tries[t])) [[unlikely]] return false;
    if (rest.size() == 1) {
      if (!(edge & kEdgeWord)) continue;
      *out = match_of(edge);
      return true;
    }
    const uint32_t child = child_of(edge);
    if (child != 0 && find_folded(child, rest.without_prefix(1), spelled, out)) return true;
  }
  spelled->size = static_cast<uint8_t>(depth);
  return false;
}

WordGraph::Match WordGraph::find_ignoring_case(StringView word, Word* spelled) const {
  Match match;
  Word path;
  // (the walk goes one call deep a letter, so its depth is bounded by the longest word)
  if (root_ == 0 || word.empty() || word.size() > kMaxWordBytes || !find_folded(root_, word, &path, &match)) return Match();
  if (spelled) *spelled = path;
  return match;
}

}  // namespace proofing
