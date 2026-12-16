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

#include "Font/Bidi.hpp"

namespace font::bidi {

namespace {

// Rule X9 takes these out before the rules that follow.
constexpr bool is_removed(Class c) { return c == Class::RLE || c == Class::LRE || c == Class::RLO || c == Class::LRO || c == Class::PDF || c == Class::BN; }
// White space for rule L1 (what X9 took out does not stand in its way).
constexpr bool is_blank(Class c) { return c == Class::WS || is_isolate_start(c) || c == Class::PDI || is_removed(c); }
// What N1 and N2 resolve: neutrals and isolate formatting characters.
constexpr bool is_neutral(Class c) { return c == Class::B || c == Class::S || c == Class::WS || c == Class::ON || is_isolate_start(c) || c == Class::PDI; }
// A class as the rules for neutrals see it: numbers count as right to left.
constexpr bool counts_as_strong(Class c) { return c == Class::L || c == Class::R || c == Class::EN || c == Class::AN; }
constexpr Class side_of(Class c) { return c == Class::L ? Class::L : Class::R; }
constexpr Class class_of_level(uint8_t level) { return (level & 1) ? Class::R : Class::L; }

template <typename T>
[[nodiscard]] bool fill_list(List<T>* list, uint64_t count, T value) {
  list->clear();
  if (!list->reserve(count)) [[unlikely]] return false;
  for (uint64_t i = 0; i < count; ++i)
    if (!list->push_back(value)) [[unlikely]] return false;
  return true;
}

// The canonical form of a closing bracket: the two angle brackets that are the same (BD16).
constexpr uint32_t canonical(uint32_t bracket) { return bracket == 0x2329 ? 0x3008 : bracket == 0x232A ? 0x3009 : bracket; }

}  // namespace

uint8_t first_strong_level(ArrayView<const uint32_t> text, uint8_t otherwise) {
  uint64_t isolates = 0;
  for (const uint32_t cp : text) {
    const Class c = class_of(cp);
    if (is_isolate_start(c)) ++isolates;
    else if (c == Class::PDI) isolates -= isolates > 0;
    else if (c == Class::B) break;
    else if (isolates == 0 && is_strong(c)) return c != Class::L;
  }
  return otherwise;
}

// BD9: which PDI ends each isolate.
bool Paragraph::match_isolates() {
  open_.clear();
  for (uint64_t i = 0; i < classes_.count(); ++i) {
    if (is_isolate_start(classes_[i])) {
      if (!open_.push_back(static_cast<uint32_t>(i))) [[unlikely]] return false;
    } else if (classes_[i] == Class::PDI && open_.count() > 0) {
      const uint32_t start = open_[open_.count() - 1];
      open_.remove_at(open_.count() - 1);
      match_[start] = static_cast<uint32_t>(i);
      match_[i] = start;
    }
  }
  return true;
}

// X1 to X8, and X9 in the form of section 5.2: what is taken out stays in the list with the level around it, and the later rules pass over it.
void Paragraph::explicit_levels(ArrayView<const uint32_t> text) {
  struct Status {
    uint8_t level;
    Class override_to;   // ON: no override
    bool isolate;
  };
  Status stack[kMaxDepth + 2];
  uint32_t depth = 0;   // of the last entry
  stack[0] = Status{base_, Class::ON, false};
  uint64_t overflow_isolates = 0, overflow_embeddings = 0, valid_isolates = 0;
  for (uint64_t i = 0; i < classes_.count(); ++i) {
    Class c = classes_[i];
    const Status now = stack[depth];
    const auto enter = [&](bool rtl, Class override_to, bool isolate) {
      const uint32_t next = rtl ? (now.level + 1u) | 1u : (now.level + 2u) & ~1u;
      if (next <= kMaxDepth && overflow_isolates == 0 && overflow_embeddings == 0) {
        valid_isolates += isolate;
        stack[++depth] = Status{static_cast<uint8_t>(next), override_to, isolate};   // (every entry is a higher level, so there are at most kMaxDepth + 1 of them)
      } else if (isolate) {
        ++overflow_isolates;
      } else {
        overflow_embeddings += overflow_isolates == 0;
      }
    };
    levels_[i] = now.level;
    switch (c) {
      case Class::RLE: enter(true, Class::ON, false); break;
      case Class::LRE: enter(false, Class::ON, false); break;
      case Class::RLO: enter(true, Class::R, false); break;
      case Class::LRO: enter(false, Class::L, false); break;
      case Class::RLI:
      case Class::LRI:
      case Class::FSI: {
        if (c == Class::FSI) {   // X5c: the direction of what is in it
          const uint64_t end = match_[i] == kNone ? text.size() : match_[i];
          c = first_strong_level(text.subview(i + 1, end - i - 1), 0) ? Class::RLI : Class::LRI;
        }
        if (now.override_to != Class::ON) kinds_[i] = now.override_to;
        enter(c == Class::RLI, Class::ON, true);
        break;
      }
      case Class::PDI: {
        if (overflow_isolates > 0) {
          --overflow_isolates;
        } else if (valid_isolates > 0) {
          overflow_embeddings = 0;
          while (!stack[depth].isolate) --depth;   // (one is there: valid_isolates counts them)
          --depth;
          --valid_isolates;
        }
        levels_[i] = stack[depth].level;
        if (stack[depth].override_to != Class::ON) kinds_[i] = stack[depth].override_to;
        break;
      }
      case Class::PDF:
        if (overflow_isolates > 0) break;
        if (overflow_embeddings > 0) --overflow_embeddings;
        else if (!now.isolate && depth > 0) --depth;
        break;
      case Class::B: levels_[i] = base_; break;
      case Class::BN: break;
      default:
        if (now.override_to != Class::ON) kinds_[i] = now.override_to;
        break;
    }
  }
}

// W1 to W7 on the characters of sequence_; `start` is the sequence's sos.
void Paragraph::resolve_weak(Class start) {
  const ArrayView<const uint32_t> seq = sequence_.view();
  // W1 to W3 in one walk: a mark takes the class before it, a European number after an Arabic letter is an Arabic one, and Arabic letters are R.
  Class previous = start, strong = start;
  for (const uint32_t i : seq) {
    Class c = kinds_[i];
    if (c == Class::NSM) c = is_isolate_start(previous) || previous == Class::PDI ? Class::ON : previous;
    previous = c;   // (what the next mark sees: W1 comes before W2 and W3, which a mark goes through itself)
    if (is_strong(c)) strong = c;
    if (c == Class::EN && strong == Class::AL) c = Class::AN;
    kinds_[i] = c == Class::AL ? Class::R : c;
  }
  // W4: one separator between two numbers of a kind.
  for (uint64_t k = 1; k + 1 < seq.size(); ++k) {
    const Class c = kinds_[seq[k]], before = kinds_[seq[k - 1]], after = kinds_[seq[k + 1]];
    if (before != after) continue;
    if ((c == Class::ES || c == Class::CS) && before == Class::EN) kinds_[seq[k]] = Class::EN;
    else if (c == Class::CS && before == Class::AN) kinds_[seq[k]] = Class::AN;
  }
  // W5: terminators beside a European number belong to it; W6: what is left of separators and terminators is neutral.
  for (uint64_t k = 0; k < seq.size();) {
    const Class c = kinds_[seq[k]];
    if (c != Class::ET) {
      if (c == Class::ES || c == Class::CS) kinds_[seq[k]] = Class::ON;
      ++k;
      continue;
    }
    uint64_t end = k;
    while (end < seq.size() && kinds_[seq[end]] == Class::ET) ++end;
    const bool beside = (k > 0 && kinds_[seq[k - 1]] == Class::EN) || (end < seq.size() && kinds_[seq[end]] == Class::EN);
    for (; k < end; ++k) kinds_[seq[k]] = beside ? Class::EN : Class::ON;
  }
  // W7: a European number in left-to-right text runs with it.
  strong = start;
  for (const uint32_t i : seq) {
    if (kinds_[i] == Class::L || kinds_[i] == Class::R) strong = kinds_[i];
    if (kinds_[i] == Class::EN && strong == Class::L) kinds_[i] = Class::L;
  }
}

// N0: a pair of brackets takes the direction of what it holds, or else of what stands before it.
bool Paragraph::resolve_brackets(ArrayView<const uint32_t> text, Class start, Class embedding) {
  constexpr uint32_t kMaxOpen = 63;   // (BD16 gives up deeper)
  struct Open {
    uint32_t closing, at;
  };
  const ArrayView<const uint32_t> seq = sequence_.view();
  Open stack[kMaxOpen];
  uint32_t depth = 0;
  pairs_.clear();
  for (uint64_t k = 0; k < seq.size(); ++k) {
    if (kinds_[seq[k]] != Class::ON) continue;
    const Bracket* bracket = bracket_of(text[seq[k]]);
    if (!bracket) continue;
    if (bracket->opens) {
      if (depth == kMaxOpen) break;
      stack[depth++] = Open{canonical(bracket->pair), static_cast<uint32_t>(k)};
      continue;
    }
    for (uint32_t d = depth; d-- > 0;) {
      if (stack[d].closing != canonical(bracket->character)) continue;
      const Pair pair{stack[d].at, static_cast<uint32_t>(k)};
      depth = d;
      // (in the order they open: only pairs inside this one are moved, and those nest at most kMaxOpen deep in a row)
      if (!pairs_.push_back(pair)) [[unlikely]] return false;
      uint64_t at = pairs_.count() - 1;
      for (; at > 0 && pairs_[at - 1].open > pair.open; --at) pairs_[at] = pairs_[at - 1];
      pairs_[at] = pair;
      break;
    }
  }
  // Walking the pairs in order, `before` is the last strong class in front of the pair's opening bracket.
  Class before = start;
  uint64_t walked = 0;
  for (const Pair& pair : pairs_) {
    for (; walked < pair.open; ++walked) {
      const Class c = kinds_[seq[walked]];
      if (counts_as_strong(c)) before = side_of(c);
    }
    bool same = false, other = false;
    for (uint64_t k = uint64_t{pair.open} + 1; k < pair.close && !same; ++k) {
      const Class c = kinds_[seq[k]];
      if (!counts_as_strong(c)) continue;
      same = side_of(c) == embedding;
      other |= !same;
    }
    if (!same && !other) continue;
    const Class chosen = same || before == embedding ? embedding : side_of(before);
    const uint32_t ends[2] = {pair.open, pair.close};
    for (const uint32_t at : ends) {
      kinds_[seq[at]] = chosen;
      for (uint64_t k = uint64_t{at} + 1; k < seq.size() && classes_[seq[k]] == Class::NSM; ++k) kinds_[seq[k]] = chosen;   // (the marks on a bracket follow it)
    }
  }
  return true;
}

// N1: neutrals between two of one direction take it; N2: the others that of the embedding.
void Paragraph::resolve_neutrals(Class start, Class end, Class embedding) {
  const ArrayView<const uint32_t> seq = sequence_.view();
  for (uint64_t k = 0; k < seq.size();) {
    if (!is_neutral(kinds_[seq[k]])) {
      ++k;
      continue;
    }
    uint64_t stop = k;
    while (stop < seq.size() && is_neutral(kinds_[seq[stop]])) ++stop;
    const Class before = k > 0 ? side_of(kinds_[seq[k - 1]]) : start;
    const Class after = stop < seq.size() ? side_of(kinds_[seq[stop]]) : end;
    const Class chosen = before == after ? before : embedding;
    for (; k < stop; ++k) kinds_[seq[k]] = chosen;
  }
}

// X10: the level runs, joined across isolates into sequences, each resolved on its own.
bool Paragraph::resolve_sequences(ArrayView<const uint32_t> text) {
  kept_.clear();
  runs_.clear();
  for (uint64_t i = 0; i < classes_.count(); ++i) {
    if (is_removed(classes_[i])) continue;
    const uint32_t at = static_cast<uint32_t>(kept_.count());
    if (!kept_.push_back(static_cast<uint32_t>(i))) [[unlikely]] return false;
    if (at > 0 && levels_[kept_[at - 1]] == levels_[i]) {
      runs_[runs_.count() - 1].last = at;
      continue;
    }
    run_of_[i] = static_cast<uint32_t>(runs_.count());
    if (!runs_.push_back(Run{at, at, levels_[i]})) [[unlikely]] return false;
  }
  for (uint64_t r = 0; r < runs_.count(); ++r) {
    const Run& first = runs_[r];
    const uint32_t opening = kept_[first.first];
    if (classes_[opening] == Class::PDI && match_[opening] != kNone) continue;   // (it goes on from the run its isolate starts in)
    sequence_.clear();
    uint32_t last = kNone;
    uint64_t last_run = r;
    for (bool more = true; more;) {
      const Run& run = runs_[last_run];
      for (uint64_t k = run.first; k <= run.last; ++k)
        if (!sequence_.push_back(kept_[k])) [[unlikely]] return false;
      last = kept_[run.last];
      // (a PDI that ends an isolate starts a run, unless its isolate was empty or too deep to count: then it is in the same run)
      more = is_isolate_start(classes_[last]) && match_[last] != kNone && run_of_[match_[last]] != kNone;
      if (more) last_run = run_of_[match_[last]];
    }
    const uint8_t level = first.level;
    const uint8_t before = r > 0 ? runs_[r - 1].level : base_;
    const bool open_end = is_isolate_start(classes_[last]) || last_run + 1 >= runs_.count();   // (an isolate that nothing ends)
    const uint8_t after = open_end ? base_ : runs_[last_run + 1].level;
    const Class start = class_of_level(before > level ? before : level), end = class_of_level(after > level ? after : level);
    const Class embedding = class_of_level(level);
    resolve_weak(start);
    if (!resolve_brackets(text, start, embedding)) [[unlikely]] return false;
    resolve_neutrals(start, end, embedding);
    for (const uint32_t i : sequence_) {   // I1, I2
      const Class c = kinds_[i];
      const uint8_t up = (level & 1) ? (c == Class::L || c == Class::EN || c == Class::AN) : c == Class::R ? 1 : (c == Class::EN || c == Class::AN) ? 2 : 0;
      levels_[i] = static_cast<uint8_t>(level + up);
    }
  }
  return true;
}

bool Paragraph::resolve(ArrayView<const uint32_t> text, Direction direction) {
  base_ = direction == Direction::Auto ? first_strong_level(text, 0) : direction == Direction::RightToLeft;
  const uint64_t count = text.size();
  if (count >= kNone || !fill_list(&levels_, count, base_) || !fill_list(&match_, count, kNone) || !fill_list(&run_of_, count, kNone)) [[unlikely]] return false;
  classes_.clear();
  kinds_.clear();
  if (!classes_.reserve(count) || !kinds_.reserve(count)) [[unlikely]] return false;
  for (const uint32_t cp : text) {
    const Class c = class_of(cp);
    if (!classes_.push_back(c) || !kinds_.push_back(c)) [[unlikely]] return false;
  }
  if (!match_isolates()) [[unlikely]] return false;
  explicit_levels(text);
  if (!resolve_sequences(text)) [[unlikely]] return false;
  // What X9 took out goes with the character before it.
  uint8_t previous = base_;
  for (uint64_t i = 0; i < count; ++i) {
    if (is_removed(classes_[i])) levels_[i] = previous;
    previous = levels_[i];
  }
  reset_line(0, count);
  return true;
}

void Paragraph::reset_line(uint64_t from, uint64_t to) {
  const uint64_t end = to < levels_.count() ? to : levels_.count();
  bool trailing = true;   // nothing but white space stands between here and a separator or the line's end
  for (uint64_t i = end; i > from; --i) {
    const Class c = classes_[i - 1];
    trailing = c == Class::B || c == Class::S || (trailing && is_blank(c));
    if (trailing) levels_[i - 1] = base_;
  }
}

void visual_order(ArrayView<const uint8_t> levels, ArrayView<uint32_t> order) {
  const uint64_t count = levels.size() < order.size() ? levels.size() : order.size();
  uint8_t highest = 0, lowest_odd = 0xFF;
  for (uint64_t i = 0; i < count; ++i) {
    order[i] = static_cast<uint32_t>(i);
    highest = levels[i] > highest ? levels[i] : highest;
    const uint8_t odd = (levels[i] & 1) ? levels[i] : uint8_t{0xFF};
    lowest_odd = odd < lowest_odd ? odd : lowest_odd;
  }
  for (uint32_t level = highest; level >= lowest_odd; --level) {   // turn round every stretch of this level and above
    for (uint64_t i = 0; i < count;) {
      if (levels[order[i]] < level) {
        ++i;
        continue;
      }
      uint64_t end = i;
      while (end < count && levels[order[end]] >= level) ++end;
      for (uint64_t a = i, b = end - 1; a < b; ++a, --b) {
        const uint32_t held = order[a];
        order[a] = order[b];
        order[b] = held;
      }
      i = end;
    }
  }
}

void joining_links(ArrayView<const uint32_t> text, bool before, bool after, ArrayView<uint8_t> links) {
  links.fill(0);
  bool reaches = before;      // the character before joins towards this one
  uint64_t previous = text.size();   // where it is (the size: outside the text)
  for (uint64_t i = 0; i < text.size() && i < links.size(); ++i) {
    const Joining j = joining_of(text[i]);
    if (j == Joining::Transparent) continue;
    const bool takes = j == Joining::Dual || j == Joining::Right || j == Joining::Causing;
    if (reaches && takes) {
      links[i] = kJoinsPrevious;
      if (previous < text.size()) links[previous] |= kJoinsNext;
    }
    reaches = j == Joining::Dual || j == Joining::Left || j == Joining::Causing;
    previous = i;
  }
  if (after && reaches && previous < text.size()) links[previous] |= kJoinsNext;
}

}  // namespace font::bidi
