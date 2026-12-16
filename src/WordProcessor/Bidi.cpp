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

#include "WordProcessor/Bidi.hpp"
#include "WordProcessor/FormatCommon.hpp"

namespace wordprocessor {

namespace {

enum class Class : uint8_t { L, R, AL, EN, AN, ES, ET, CS, NSM, BN, S, WS, ON };

struct ClassRange {
  uint32_t first, last;
  Class kind;
};

// In order of their code points; what is in no range is L.
constexpr ClassRange kRanges[] = {
    {0x0000, 0x0008, Class::BN},    {0x0009, 0x0009, Class::S},     {0x000A, 0x000D, Class::WS},    {0x000E, 0x001F, Class::BN},    {0x0020, 0x0020, Class::WS},
    {0x0021, 0x0022, Class::ON},    {0x0023, 0x0025, Class::ET},    {0x0026, 0x002A, Class::ON},    {0x002B, 0x002B, Class::ES},    {0x002C, 0x002C, Class::CS},
    {0x002D, 0x002D, Class::ES},    {0x002E, 0x002F, Class::CS},    {0x0030, 0x0039, Class::EN},    {0x003A, 0x003A, Class::CS},    {0x003B, 0x0040, Class::ON},
    {0x005B, 0x0060, Class::ON},    {0x007B, 0x007E, Class::ON},    {0x007F, 0x009F, Class::BN},    {0x00A0, 0x00A0, Class::CS},    {0x00A1, 0x00A1, Class::ON},
    {0x00A2, 0x00A5, Class::ET},    {0x00A6, 0x00A9, Class::ON},    {0x00AB, 0x00AC, Class::ON},    {0x00AD, 0x00AD, Class::BN},    {0x00AE, 0x00AF, Class::ON},
    {0x00B0, 0x00B1, Class::ET},    {0x00B2, 0x00B3, Class::EN},    {0x00B4, 0x00B4, Class::ON},    {0x00B6, 0x00B8, Class::ON},    {0x00B9, 0x00B9, Class::EN},
    {0x00BB, 0x00BF, Class::ON},    {0x00D7, 0x00D7, Class::ON},    {0x00F7, 0x00F7, Class::ON},    {0x02B9, 0x02BA, Class::ON},    {0x02C2, 0x02CF, Class::ON},
    {0x02D2, 0x02DF, Class::ON},    {0x0300, 0x036F, Class::NSM},   {0x0374, 0x0375, Class::ON},    {0x037E, 0x037E, Class::ON},    {0x0387, 0x0387, Class::ON},
    {0x0483, 0x0489, Class::NSM},   {0x0590, 0x0590, Class::R},     {0x0591, 0x05BD, Class::NSM},   {0x05BE, 0x05BE, Class::R},     {0x05BF, 0x05BF, Class::NSM},
    {0x05C0, 0x05C0, Class::R},     {0x05C1, 0x05C2, Class::NSM},   {0x05C3, 0x05C3, Class::R},     {0x05C4, 0x05C5, Class::NSM},   {0x05C6, 0x05C6, Class::R},
    {0x05C7, 0x05C7, Class::NSM},   {0x05C8, 0x05FF, Class::R},     {0x0600, 0x0605, Class::AN},    {0x0606, 0x0607, Class::ON},    {0x0608, 0x0608, Class::AL},
    {0x0609, 0x060A, Class::ET},    {0x060B, 0x060B, Class::AL},    {0x060C, 0x060C, Class::CS},    {0x060E, 0x060F, Class::ON},    {0x0610, 0x061A, Class::NSM},
    {0x061B, 0x064A, Class::AL},    {0x064B, 0x065F, Class::NSM},   {0x0660, 0x0669, Class::AN},    {0x066A, 0x066A, Class::ET},    {0x066B, 0x066C, Class::AN},
    {0x066D, 0x066F, Class::AL},    {0x0670, 0x0670, Class::NSM},   {0x0671, 0x06D5, Class::AL},    {0x06D6, 0x06DC, Class::NSM},   {0x06DD, 0x06DD, Class::AN},
    {0x06DE, 0x06DE, Class::ON},    {0x06DF, 0x06E4, Class::NSM},   {0x06E5, 0x06E6, Class::AL},    {0x06E7, 0x06E8, Class::NSM},   {0x06E9, 0x06E9, Class::ON},
    {0x06EA, 0x06ED, Class::NSM},   {0x06EE, 0x06EF, Class::AL},    {0x06F0, 0x06F9, Class::EN},    {0x06FA, 0x0710, Class::AL},    {0x0711, 0x0711, Class::NSM},
    {0x0712, 0x072F, Class::AL},    {0x0730, 0x074A, Class::NSM},   {0x074B, 0x07A5, Class::AL},    {0x07A6, 0x07B0, Class::NSM},   {0x07B1, 0x07BF, Class::AL},
    {0x07C0, 0x07EA, Class::R},     {0x07EB, 0x07F3, Class::NSM},   {0x07F4, 0x0815, Class::R},     {0x0816, 0x0819, Class::NSM},   {0x081A, 0x081A, Class::R},
    {0x081B, 0x0823, Class::NSM},   {0x0824, 0x0824, Class::R},     {0x0825, 0x0827, Class::NSM},   {0x0828, 0x0828, Class::R},     {0x0829, 0x082D, Class::NSM},
    {0x082E, 0x0858, Class::R},     {0x0859, 0x085B, Class::NSM},   {0x085C, 0x085F, Class::R},     {0x0860, 0x08C9, Class::AL},    {0x08CA, 0x08E1, Class::NSM},
    {0x08E2, 0x08E2, Class::AN},    {0x08E3, 0x0902, Class::NSM},   {0x1AB0, 0x1AFF, Class::NSM},   {0x1DC0, 0x1DFF, Class::NSM},   {0x1FBD, 0x1FBD, Class::ON},
    {0x1FBF, 0x1FC1, Class::ON},    {0x1FCD, 0x1FCF, Class::ON},    {0x1FDD, 0x1FDF, Class::ON},    {0x1FED, 0x1FEF, Class::ON},    {0x1FFD, 0x1FFE, Class::ON},
    {0x2000, 0x200A, Class::WS},    {0x200B, 0x200D, Class::BN},    {0x200F, 0x200F, Class::R},     {0x2010, 0x2027, Class::ON},    {0x2028, 0x2028, Class::S},
    {0x2029, 0x202E, Class::BN},    {0x202F, 0x202F, Class::CS},    {0x2030, 0x2034, Class::ET},    {0x2035, 0x2043, Class::ON},    {0x2044, 0x2044, Class::CS},
    {0x2045, 0x205E, Class::ON},    {0x205F, 0x205F, Class::WS},    {0x2060, 0x206F, Class::BN},    {0x2070, 0x2070, Class::EN},    {0x2074, 0x2079, Class::EN},
    {0x207A, 0x207B, Class::ES},    {0x207C, 0x207E, Class::ON},    {0x2080, 0x2089, Class::EN},    {0x208A, 0x208B, Class::ES},    {0x208C, 0x208E, Class::ON},
    {0x20A0, 0x20CF, Class::ET},    {0x20D0, 0x20FF, Class::NSM},   {0x2190, 0x2211, Class::ON},    {0x2212, 0x2212, Class::ES},    {0x2213, 0x2213, Class::ET},
    {0x2214, 0x2335, Class::ON},    {0x237B, 0x2394, Class::ON},    {0x2396, 0x2426, Class::ON},    {0x2440, 0x2487, Class::ON},    {0x2488, 0x249B, Class::EN},
    {0x24EA, 0x26AB, Class::ON},    {0x26AD, 0x27FF, Class::ON},    {0x2900, 0x2BFF, Class::ON},    {0x2E00, 0x2E7F, Class::ON},    {0x3000, 0x3000, Class::WS},
    {0x3001, 0x3004, Class::ON},    {0x3008, 0x3020, Class::ON},    {0xFB1D, 0xFB1D, Class::R},     {0xFB1E, 0xFB1E, Class::NSM},   {0xFB1F, 0xFB28, Class::R},
    {0xFB29, 0xFB29, Class::ES},    {0xFB2A, 0xFB4F, Class::R},     {0xFB50, 0xFD3D, Class::AL},    {0xFD3E, 0xFD4F, Class::ON},    {0xFD50, 0xFDFC, Class::AL},
    {0xFE00, 0xFE0F, Class::NSM},   {0xFE10, 0xFE19, Class::ON},    {0xFE20, 0xFE2F, Class::NSM},   {0xFE70, 0xFEFE, Class::AL},    {0xFEFF, 0xFEFF, Class::BN},
    {0xFF10, 0xFF19, Class::EN},    {0xFFF9, 0xFFFD, Class::ON},    {0x10800, 0x10CFF, Class::R},   {0x10D00, 0x10D3F, Class::AL},  {0x10D40, 0x10FFF, Class::R},
    {0x1E800, 0x1EC6F, Class::R},   {0x1EC70, 0x1ECBF, Class::AL},  {0x1ECC0, 0x1ECFF, Class::R},   {0x1ED00, 0x1ED4F, Class::AL},  {0x1ED50, 0x1EDFF, Class::R},
    {0x1EE00, 0x1EEFF, Class::AL},  {0x1EF00, 0x1EFFF, Class::R},   {0x1F000, 0x1F0FF, Class::ON},  {0x1F300, 0x1FAFF, Class::ON},  {0xE0001, 0xE007F, Class::BN},
    {0xE0100, 0xE01EF, Class::NSM},
};

constexpr uint32_t kRangeCount = sizeof(kRanges) / sizeof(kRanges[0]);

constexpr bool ranges_in_order() {
  for (uint32_t i = 0; i < kRangeCount; ++i) {
    if (kRanges[i].last < kRanges[i].first) return false;
    if (i != 0 && kRanges[i].first <= kRanges[i - 1].last) return false;
  }
  return true;
}
static_assert(ranges_in_order(), "the search below halves the table");

Class class_of(uint32_t cp) {
  uint32_t low = 0, high = kRangeCount;
  while (low < high) {
    const uint32_t middle = (low + high) / 2;
    if (kRanges[middle].last < cp) low = middle + 1;
    else high = middle;
  }
  return low < kRangeCount && cp >= kRanges[low].first ? kRanges[low].kind : Class::L;
}

struct Mirror {
  uint32_t open, close;
  bool bracket;   // a pair the algorithm keeps together (N0)
};
constexpr Mirror kMirrors[] = {
    {'(', ')', true},          {'[', ']', true},          {'{', '}', true},          {'<', '>', false},         {0xAB, 0xBB, false},       {0x2039, 0x203A, false},
    {0x2045, 0x2046, true},    {0x207D, 0x207E, true},    {0x208D, 0x208E, true},    {0x2264, 0x2265, false},   {0x2308, 0x2309, true},    {0x230A, 0x230B, true},
    {0x27E6, 0x27E7, true},    {0x27E8, 0x27E9, true},    {0x27EA, 0x27EB, true},    {0x2E22, 0x2E23, true},    {0x2E24, 0x2E25, true},    {0x3008, 0x3009, true},
    {0x300A, 0x300B, true},    {0x3010, 0x3011, true},
};

struct Character {
  uint32_t code_point;
  uint32_t end;         // the byte after it
  Class original, kind;
};

// What a class counts as beside neutrals: numbers are right to left there.
constexpr bool is_strong_or_number(Class c) { return c == Class::L || c == Class::R || c == Class::EN || c == Class::AN; }
constexpr Class direction(Class c) { return c == Class::L ? Class::L : Class::R; }
constexpr bool is_neutral(Class c) { return c == Class::S || c == Class::WS || c == Class::ON; }

// N0: a pair of brackets takes the direction of what it holds, or of what stands before it.
[[nodiscard]] bool resolve_brackets(allocators::IAllocator& allocator, ArrayView<Character> text, Class embedding) {
  constexpr uint32_t kMaxOpen = 63;   // (the algorithm gives up deeper)
  struct Pair {
    uint32_t open, close;
  };
  struct Open {
    uint32_t closing, at;
  };
  Open stack[kMaxOpen];
  uint32_t depth = 0;
  List<Pair> pairs(allocator);
  for (uint32_t i = 0; i < text.size(); ++i) {
    if (text[i].kind != Class::ON) continue;
    for (const Mirror& m : kMirrors) {
      if (!m.bracket) continue;
      if (text[i].code_point == m.open) {
        if (depth == kMaxOpen) return true;
        stack[depth++] = Open{m.close, i};
      } else if (text[i].code_point == m.close) {
        for (uint32_t d = depth; d-- > 0;) {
          if (stack[d].closing != m.close) continue;
          // (kept in the order the pairs open)
          const Pair pair{stack[d].at, i};
          uint64_t at = pairs.count();
          if (!pairs.push_back(pair)) [[unlikely]] return false;
          while (at > 0 && pairs[at - 1].open > pair.open) {
            pairs[at] = pairs[at - 1];
            --at;
          }
          pairs[at] = pair;
          depth = d;
          break;
        }
      }
    }
  }
  for (const Pair& pair : pairs.view()) {
    bool same = false, other = false;
    for (uint32_t i = pair.open + 1; i < pair.close && !same; ++i) {
      if (!is_strong_or_number(text[i].kind)) continue;
      const bool matches = direction(text[i].kind) == embedding;
      same |= matches;
      other |= !matches;
    }
    if (!same && !other) continue;
    Class chosen = embedding;
    if (!same) {
      Class before = embedding;
      for (uint32_t i = pair.open; i-- > 0;) {
        if (!is_strong_or_number(text[i].kind)) continue;
        before = direction(text[i].kind);
        break;
      }
      chosen = before;   // (the other direction if that is what came before, else the paragraph's)
    }
    const uint32_t ends[2] = {pair.open, pair.close};
    for (const uint32_t at : ends) {
      text[at].kind = chosen;
      // The marks on a bracket follow it.
      for (uint32_t i = at + 1; i < text.size() && text[i].original == Class::NSM; ++i) text[i].kind = chosen;
    }
  }
  return true;
}

}  // namespace

bool is_combining_mark(uint32_t code_point) { return class_of(code_point) == Class::NSM; }

MarkPlace hebrew_mark_place(uint32_t cp) {
  if (cp < 0x0591 || cp > 0x05C7 || class_of(cp) != Class::NSM) return cp == 0xFB1E ? MarkPlace::Above : MarkPlace::None;
  if (cp == 0x05BC) return MarkPlace::Centre;                     // dagesh, inside the letter
  if (cp == 0x05C1) return MarkPlace::Right;                      // shin dot
  if (cp == 0x05C2 || cp == 0x05B9 || cp == 0x05BA) return MarkPlace::Left;   // sin dot, holam
  const bool accent_below = cp == 0x0591 || cp == 0x0596 || cp == 0x059A || cp == 0x059B || (cp >= 0x05A2 && cp <= 0x05A7) || cp == 0x05AA || cp == 0x05AD;
  const bool point_below = (cp >= 0x05B0 && cp <= 0x05B8) || cp == 0x05BB || cp == 0x05BD || cp == 0x05C5 || cp == 0x05C7;
  return accent_below || point_below ? MarkPlace::Below : MarkPlace::Above;
}

uint32_t mirrored(uint32_t cp) {
  for (const Mirror& m : kMirrors) {
    if (cp == m.open) return m.close;
    if (cp == m.close) return m.open;
  }
  return cp;
}

bool has_right_to_left(StringView text) {
  uint64_t at = 0;
  while (at < text.size()) {
    // (every right-to-left character starts with a byte from 0xD6 on)
    if (static_cast<uint8_t>(text[at]) < 0xD6) {
      ++at;
      continue;
    }
    const Class c = class_of(next_code_point(text, &at));
    if (c == Class::R || c == Class::AL || c == Class::AN) return true;
  }
  return false;
}

bool resolve_levels(allocators::IAllocator& allocator, StringView text, ArrayView<uint8_t> levels, uint8_t* base) {
  *base = 0;
  levels.fill(0);
  List<Character> list(allocator);
  bool found = false;
  for (uint64_t at = 0; at < text.size();) {
    const uint32_t cp = next_code_point(text, &at);
    const Class c = class_of(cp);
    if (!list.push_back(Character{cp, static_cast<uint32_t>(at), c, c})) [[unlikely]] return false;
    if (!found && (c == Class::L || c == Class::R || c == Class::AL)) {
      found = true;
      *base = c != Class::L;
    }
  }
  const ArrayView<Character> all = list.view();
  const Class embedding = *base ? Class::R : Class::L;
  const uint32_t count = static_cast<uint32_t>(all.size());

  // W1 to W3. Characters that are not there (BN) are passed over by taking the class before them.
  Class previous = embedding, strong = embedding;
  for (Character& c : all) {
    if (c.kind == Class::NSM || c.kind == Class::BN) c.kind = previous;
    previous = c.kind;
    if (c.kind == Class::L || c.kind == Class::R || c.kind == Class::AL) strong = c.kind;
    if (c.kind == Class::EN && strong == Class::AL) c.kind = Class::AN;
  }
  for (Character& c : all)
    if (c.kind == Class::AL) c.kind = Class::R;
  // W4: one separator between two numbers of a kind belongs to them.
  for (uint32_t i = 1; i + 1 < count; ++i) {
    const Class before = all[i - 1].kind, after = all[i + 1].kind;
    if (before != after) continue;
    if (all[i].kind == Class::ES && before == Class::EN) all[i].kind = Class::EN;
    else if (all[i].kind == Class::CS && (before == Class::EN || before == Class::AN)) all[i].kind = before;
  }
  // W5: signs beside a European number belong to it. W6: what is left of them is neutral.
  for (uint32_t i = 0; i < count;) {
    if (all[i].kind != Class::ET) {
      ++i;
      continue;
    }
    uint32_t end = i;
    while (end < count && all[end].kind == Class::ET) ++end;
    const bool beside = (i > 0 && all[i - 1].kind == Class::EN) || (end < count && all[end].kind == Class::EN);
    for (; i < end; ++i) all[i].kind = beside ? Class::EN : Class::ON;
  }
  // W7: a European number in left-to-right text runs with it.
  strong = embedding;
  for (Character& c : all) {
    if (c.kind == Class::ES || c.kind == Class::CS) c.kind = Class::ON;
    if (c.kind == Class::L || c.kind == Class::R) strong = c.kind;
    if (c.kind == Class::EN && strong == Class::L) c.kind = Class::L;
  }
  if (!resolve_brackets(allocator, all, embedding)) [[unlikely]] return false;
  // N1, N2: neutrals between two of a direction take it, others the paragraph's.
  for (uint32_t i = 0; i < count;) {
    if (!is_neutral(all[i].kind)) {
      ++i;
      continue;
    }
    uint32_t end = i;
    while (end < count && is_neutral(all[end].kind)) ++end;
    const Class before = i > 0 ? direction(all[i - 1].kind) : embedding;
    const Class after = end < count ? direction(all[end].kind) : embedding;
    const Class chosen = before == after ? before : embedding;
    for (; i < end; ++i) all[i].kind = chosen;
  }
  // I1, I2; and L1 for separators.
  uint32_t start = 0;
  for (const Character& c : all) {
    const bool number = c.kind == Class::EN || c.kind == Class::AN;
    uint8_t level = number ? 2 : c.kind == Class::R ? 1 : (*base ? 2 : 0);
    if (c.original == Class::S) level = *base;
    for (uint32_t i = start; i < c.end; ++i) levels[i] = level;
    start = c.end;
  }
  return true;
}

}  // namespace wordprocessor
