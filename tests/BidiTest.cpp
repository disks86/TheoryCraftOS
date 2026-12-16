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
// Host-side tests for the Unicode Bidirectional Algorithm and the joining of letters (src/Font/Bidi.hpp): levels worked out by hand from the rules of
// UAX #9, the order of lines, random text (levels in range, an order that is a permutation, the same answer for a text whatever was resolved before).
#include <stdio.h>
#include <stdlib.h>
#include <initializer_list>
#include <string>
#include <vector>
#include "Font/Bidi.hpp"

using namespace font::bidi;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

struct TestAllocator final : allocators::IAllocator {
  int live = 0;
  int64_t left = -1;   // allocations until they fail (-1: never)
  void* allocate(uint64_t size) override {
    if (left == 0) return nullptr;
    left -= left > 0;
    ++live;
    return malloc(size);
  }
  void* allocate_aligned(uint64_t size, uint64_t) override { return allocate(size); }
  void deallocate(void* p) override { if (p) { --live; free(p); } }
};

// Text as the documents about the algorithm write it: capitals are Hebrew letters, lower-case ones Latin; the rest of the notation:
//   1..9 European digits   ^1..^9 Arabic digits   a..z L   A..M R   N..Z AL   ~ a mark   | a paragraph separator   _ a tab (S)
//   <RLE> and so on: the controls
static std::vector<uint32_t> text_of(const std::string& s) {
  struct Name { const char* name; uint32_t cp; };
  static const Name kNames[] = {{"LRE", 0x202A}, {"RLE", 0x202B}, {"PDF", 0x202C}, {"LRO", 0x202D}, {"RLO", 0x202E}, {"LRI", 0x2066}, {"RLI", 0x2067}, {"FSI", 0x2068}, {"PDI", 0x2069},
                                {"LRM", 0x200E}, {"RLM", 0x200F}, {"ALM", 0x061C}, {"BN", 0x200D}};
  std::vector<uint32_t> out;
  for (size_t i = 0; i < s.size(); ++i) {
    const char c = s[i];
    if (c == '<') {
      const size_t end = s.find('>', i);
      const std::string name = end == std::string::npos ? "" : s.substr(i + 1, end - i - 1);
      uint32_t cp = 0;
      for (const Name& n : kNames)
        if (name == n.name) cp = n.cp;
      if (cp) {
        out.push_back(cp);
        i = end;
        continue;
      }
    }
    if (c >= 'A' && c <= 'M') out.push_back(0x5D0 + uint32_t(c - 'A'));
    else if (c >= 'N' && c <= 'Z') out.push_back(0x628 + uint32_t(c - 'N'));
    else if (c == '^' && i + 1 < s.size()) out.push_back(0x660 + uint32_t(s[++i] - '0'));
    else if (c == '~') out.push_back(0x300);
    else if (c == '|') out.push_back(0x2029);
    else if (c == '_') out.push_back('\t');
    else out.push_back(uint8_t(c));
  }
  return out;
}

// The levels, a digit or letter for each character ('a' is 10).
static std::string levels(const std::string& s, Direction direction = Direction::Auto) {
  TestAllocator a;
  std::string out;
  {
    Paragraph p(a);
    const std::vector<uint32_t> text = text_of(s);
    if (!p.resolve(ArrayView<const uint32_t>(text.data(), text.size()), direction)) return "failed";
    for (const uint8_t l : p.levels()) out += char(l < 10 ? '0' + l : l < 36 ? 'a' + l - 10 : '?');
  }
  CHECK(a.live == 0);
  return out;
}

static void check_levels(int line, const std::string& text, const std::string& expected, Direction direction = Direction::Auto) {
  const std::string got = levels(text, direction);
  if (got == expected) return;
  printf("FAILED line %d: \"%s\": levels %s, not %s\n", line, text.c_str(), got.c_str(), expected.c_str());
  ++g_failed;
}
#define LEVELS(...) check_levels(__LINE__, __VA_ARGS__)
constexpr Direction kLtr = Direction::LeftToRight, kRtl = Direction::RightToLeft;

static void test_classes() {
  CHECK(class_of('a') == Class::L && class_of(0x5D0) == Class::R && class_of(0x627) == Class::AL && class_of('1') == Class::EN && class_of(0x661) == Class::AN);
  CHECK(class_of(0x6F1) == Class::EN && class_of('+') == Class::ES && class_of('%') == Class::ET && class_of(',') == Class::CS && class_of(0x64E) == Class::NSM);
  CHECK(class_of(0x2029) == Class::B && class_of('\t') == Class::S && class_of(' ') == Class::WS && class_of('!') == Class::ON && class_of(0x10FFFF) == Class::BN);
  CHECK(class_of(0x7FFFFFFF) == Class::L && class_of(0x8A0) == Class::AL && class_of(0x10800) == Class::R && class_of(0x1EE00) == Class::AL);   // (planes of unassigned characters have classes too)
  CHECK(mirrored('(') == ')' && mirrored(']') == '[' && mirrored('a') == 'a' && mirrored(0xAB) == 0xBB && mirrored(0x2264) == 0x2265);
  CHECK(bracket_of('(') && bracket_of('(')->opens && bracket_of('(')->pair == ')' && bracket_of('}') && !bracket_of('}')->opens && !bracket_of('<') && !bracket_of(0));
  // The cheap test says yes to every character that is not plain left-to-right, and no to what most pages are made of.
  for (uint32_t cp = 0x80; cp < 0x11000 + 0x10000; ++cp) {
    if (cp >= 0xD800 && cp < 0xE000) continue;
    char b[4];
    uint64_t n = 0;
    if (cp < 0x800) { b[n++] = char(0xC0 | cp >> 6); }
    else if (cp < 0x10000) { b[n++] = char(0xE0 | cp >> 12); b[n++] = char(0x80 | (cp >> 6 & 63)); }
    else { b[n++] = char(0xF0 | cp >> 18); b[n++] = char(0x80 | (cp >> 12 & 63)); b[n++] = char(0x80 | (cp >> 6 & 63)); }
    b[n++] = char(0x80 | (cp & 63));
    const Class c = class_of(cp);
    const bool turns = c == Class::R || c == Class::AL || c == Class::AN || (c >= Class::LRE && c != Class::PDF && c != Class::PDI);
    if (turns && !may_run_right_to_left(StringView(b, n))) {
      printf("FAILED: U+%04X is missed\n", cp);
      ++g_failed;
      break;
    }
  }
  CHECK(!may_run_right_to_left("plain") && !may_run_right_to_left("") && !may_run_right_to_left("caf\xC3\xA9 \xE2\x80\x9Cquoted\xE2\x80\x9D \xE2\x82\xAC \xE4\xB8\xAD \xF0\x9F\x98\x80 \xCE\xB1 \xD0\xB6"));
  CHECK(may_run_right_to_left("a\xD7\x90") && may_run_right_to_left("\xD8") && !may_run_right_to_left("\xFF\xFE\x80"));   // (a broken end may say yes)
}

static void test_rules() {
  // P2, P3
  LEVELS("", "");
  LEVELS("abc", "000");
  LEVELS("123", "000");
  LEVELS("ABC", "111");
  LEVELS("1 A", "211");
  LEVELS("!a A", "0001");
  LEVELS("<RLI>A<PDI>a", "0100");
  LEVELS("<RLI>a<PDI>A", "1411");   // (the isolate is at level 3, Latin in it one up)
}

static void test_more_rules() {
  // Examples of the standard's section on reordering: "car means CAR." and friends.
  LEVELS("car means CAR.", "00000000001110", kLtr);
  LEVELS("he said \"<RLI>car MEANS CAR<PDI>.\" \"<RLI>IT DOES<PDI>,\" she agreed.",
         std::string("0000000000") + "222" + "1111111111" + "00000" + "0" + "1111111" + "000" + "000000000000", kLtr);
  // W1: a mark is what it stands on; at the start it is the paragraph's.
  LEVELS("A~", "11", kLtr);
  LEVELS("~A", "01", kLtr);
  LEVELS("~", "1", kRtl);
  LEVELS("1~", "22", kRtl);
  LEVELS("A<RLI>a<PDI>~", "11411", kRtl);   // ... after a PDI it is neutral
  // W2, W3: digits after an Arabic letter.
  LEVELS("N1", "12");
  LEVELS("N1,2", "1222");          // (Arabic numbers then: a comma between two of them belongs to them)
  LEVELS("N1+2", "1212");          // ... a plus does not (W4)
  LEVELS("A1+2", "1222");
  LEVELS("a1N", "001", kLtr);
  // W4
  LEVELS("A1.2", "1222");
  LEVELS("A1..2", "12112");
  LEVELS("A^1,^2", "1222");
  LEVELS("A^1,2", "1212");
  // W5, W6
  LEVELS("A$$1", "1222");
  LEVELS("A1%%", "1222");
  LEVELS("N1%", "121");
  LEVELS("A%", "11");
  LEVELS("A$,1", "1112");
  // W7
  LEVELS("a 1", "000");
  LEVELS("a 1", "222", kRtl);
  LEVELS("A 1", "112");
  LEVELS("1", "2", kRtl);
  // N0: the examples of the standard: brackets take the embedding's direction if there is any strong character of it in them,
  LEVELS("a(A)b", "00100", kLtr);
  LEVELS("A(b)C", "11211", kRtl);
  LEVELS("A(bB)c", "112112", kRtl);
  LEVELS("a (b) A", "0000001", kLtr);
  LEVELS("A (B) c", "1111100", kLtr);          // ... the other one if that is also what comes before,
  LEVELS("a (A) B", "0001001", kLtr);          // (... but not here)
}

static void test_brackets() {
  // "smith (fabrikam ARABIC) HEBREW" in a right-to-left paragraph: the pair has L and R, R is the embedding's.
  LEVELS("a (b N) A", "211211111", kRtl);
  LEVELS("N(a)", "1121", kRtl);
  // A pair in a left-to-right paragraph with only right-to-left text in it after right-to-left text.
  LEVELS("A(B)", "1111", kLtr);
  LEVELS("a(B)", "0010", kLtr);
  // Nested pairs, unmatched ones, and pairs of different kinds that cross.
  LEVELS("A[(b)]", "111211", kRtl);
  LEVELS("a(A[B)C]", "00111010", kLtr);
  LEVELS("A(", "10", kLtr);
  LEVELS("A)B", "111", kLtr);
  // A mark behind a bracket follows it.
  LEVELS("A(B)~a", "111110", kLtr);
}

static void test_neutrals_and_controls() {
  // N1, N2
  LEVELS("A B", "111", kLtr);
  LEVELS("A b", "100", kLtr);
  LEVELS("A 1", "112", kLtr);
  LEVELS("a 1 b", "22222", kRtl);
  LEVELS("a B", "211", kRtl);
  // L1: white space at the end, and before a tab.
  LEVELS("a  ", "211", kRtl);
  LEVELS("A  ", "100", kLtr);
  LEVELS("A _B", "1001", kLtr);
  LEVELS("A_ B", "1011", kLtr);
  LEVELS("A |", "100", kLtr);
  // X2 to X7: embeddings and overrides (the controls have the level of what comes before).
  LEVELS("a<RLE>b<PDF>c", "00220", kLtr);
  LEVELS("a<RLO>b<PDF>c", "00110", kLtr);
  LEVELS("A<LRO>B<PDF>C", "11221", kRtl);
  LEVELS("<PDF>a", "00", kLtr);
  LEVELS("a<LRE>A<PDF>b", "00330", kLtr);
  LEVELS("1<LRE>AA<PDF>2", "003330", kLtr);   // (the number after the embedding sees level 2 before it, not the 3 of the letters)
  // X5 to X6: isolates.
  LEVELS("A<LRI>B<PDI>C", "11311", kRtl);
  LEVELS("a<FSI>A<PDI>b", "00100", kLtr);
  LEVELS("a<FSI>b<PDI>c", "00200", kLtr);
  LEVELS("a<RLO>b<RLI>c<PDI>d<PDF>", "00114110", kLtr);
  LEVELS("<RLI>a", "02", kLtr);      // never closed
  LEVELS("a<PDI>b", "000", kLtr);
  LEVELS("A<LRI><PDI>B", "1111", kRtl);
  // Text in an isolate does not change what is around it.
  LEVELS("A <LRI>b<PDI> 1", "1112112", kRtl);
}

static void test_depth() {
  // 125 levels, then controls that count but do nothing.
  std::vector<uint32_t> text(130, 0x202B);
  text.push_back('a');
  for (int i = 0; i < 130; ++i) text.push_back(0x202C);
  text.push_back('b');
  for (int i = 0; i < 80; ++i) text.push_back(0x2067);
  text.push_back(0x5D0);
  for (int i = 0; i < 80; ++i) text.push_back(0x2069);
  text.push_back(0x5D1);
  TestAllocator a;
  Paragraph p(a);
  CHECK(p.resolve(ArrayView<const uint32_t>(text.data(), text.size()), kLtr));
  CHECK(p.levels()[130] == 126);   // ('a' at level 125: one up)
  CHECK(p.levels()[261] == 0 && p.levels()[261 + 81] == 125 && p.levels()[text.size() - 1] == 1);
  // More brackets open than the rule follows: no pairs then.
  std::vector<uint32_t> deep(64, '(');
  deep.push_back('a');
  deep.insert(deep.end(), 64, ')');
  CHECK(p.resolve(ArrayView<const uint32_t>(deep.data(), deep.size()), kRtl) && p.levels()[0] == 1 && p.levels()[64] == 2);
}

static std::string ordered(const std::string& text, Direction direction) {
  TestAllocator a;
  const std::vector<uint32_t> cps = text_of(text);
  Paragraph p(a);
  std::vector<uint32_t> order(cps.size());
  std::string out;
  if (!p.resolve(ArrayView<const uint32_t>(cps.data(), cps.size()), direction)) return "failed";
  visual_order(p.levels(), ArrayView<uint32_t>(order.data(), order.size()));
  for (const uint32_t i : order) {
    if (is_isolate_start(class_of(cps[i])) || class_of(cps[i]) == Class::PDI) continue;
    out += text.find('<') == std::string::npos ? text[i] : char(cps[i] >= 0x5D0 && cps[i] < 0x5E0 ? 'A' + (cps[i] - 0x5D0) : cps[i]);
  }
  return out;
}

static void test_order() {
  CHECK(ordered("car means CAR.", kLtr) == "car means RAC.");
  CHECK(ordered("car MEANS CAR.", kRtl) == ".RAC SNAEM car");
  CHECK(ordered("he <RLI>a BCD e<PDI> she", kLtr) == "he e DCB a she");
  CHECK(ordered("ABC 12.5 DEF", kRtl) == "FED 12.5 CBA");
  CHECK(ordered("", kLtr).empty());
  const uint8_t l[] = {0, 1, 2, 2, 1, 0, 1};
  uint32_t o[7];
  visual_order(ArrayView<const uint8_t>(l), ArrayView<uint32_t>(o));
  CHECK(o[0] == 0 && o[1] == 4 && o[2] == 2 && o[3] == 3 && o[4] == 1 && o[5] == 5 && o[6] == 6);
}

static void test_joining() {
  const auto links = [](std::initializer_list<uint32_t> text, bool before = false, bool after = false) {
    std::vector<uint32_t> t(text);
    std::vector<uint8_t> l(t.size(), 9);
    joining_links(ArrayView<const uint32_t>(t.data(), t.size()), before, after, ArrayView<uint8_t>(l.data(), l.size()));
    std::string s;
    for (const uint8_t v : l) s += "ifIm?"[v < 4 ? v : 4];   // isolated, final, Initial, medial
    return s;
  };
  CHECK(links({0x628}) == "i" && links({0x628, 0x628}) == "If" && links({0x628, 0x628, 0x628}) == "Imf");
  CHECK(links({0x627, 0x628}) == "ii");                       // an alef joins only what comes before it
  CHECK(links({0x628, 0x627, 0x628}) == "Ifi");
  CHECK(links({0x628, 0x64E, 0x651, 0x628}) == "Iiif");       // marks are passed over
  CHECK(links({0x628, 0x200C, 0x628}) == "iii");              // ZWNJ
  CHECK(links({0x628, 0x200D}) == "If" && links({0x200D, 0x628, 0x200D})[1] == 'm');   // ZWJ
  CHECK(links({0x628, 0x640, 0x627}) == "Imf");               // tatweel
  CHECK(links({0x67E, 0x6A9, 0x6CC, 0x6D2}) == "Immf" && links({0x688, 0x6C1}) == "ii");   // peh keheh farsi-yeh yeh-barree; ddal heh-goal
  CHECK(links({0x621, 0x628}) == "ii" && links({0x628, ' ', 0x628}) == "iii" && links({0x628, 'a'}) == "ii");
  CHECK(links({0x628}, true, false) == "f" && links({0x628}, false, true) == "I" && links({0x628}, true, true) == "m" && links({0x627}, true, true) == "f" && links({0x64E}, true, true) == "i");
  CHECK(links({}) == "");
}

static uint32_t g_seed = 12345;
static uint32_t rnd(uint32_t n) {
  g_seed = g_seed * 1103515245u + 12345u;
  return (g_seed >> 8) % n;
}

static void test_random() {
  static const uint32_t kPool[] = {'a', 'b', 0x5D0, 0x5D1, 0x627, 0x628, '1', '2', 0x661, 0x6F1, '+', ',', '$', '%', 0x300, 0x64E, ' ', '!', '(', ')', '[', ']', 0x2329, 0x3009, '\t', 0x2029,
                                   0x202A, 0x202B, 0x202C, 0x202D, 0x202E, 0x2066, 0x2067, 0x2068, 0x2069, 0x2069, 0xAD, 0x200D, 0x10FFFF, 0xFFFFFFFF};
  TestAllocator a;
  Paragraph kept(a);
  for (int round = 0; round < 20000; ++round) {
    std::vector<uint32_t> text(rnd(40));
    for (uint32_t& cp : text) cp = rnd(50) ? kPool[rnd(sizeof(kPool) / sizeof(kPool[0]))] : rnd(0x110000);
    const Direction d = static_cast<Direction>(rnd(3));
    const ArrayView<const uint32_t> view(text.data(), text.size());
    Paragraph fresh(a);
    CHECK(kept.resolve(view, d) && fresh.resolve(view, d) && kept.base_level() == fresh.base_level() && kept.levels().size() == text.size());
    std::vector<uint32_t> order(text.size(), 0xFFFFFFFF);
    const uint64_t from = text.empty() ? 0 : rnd(uint32_t(text.size())), to = from + rnd(50);
    kept.reset_line(from, to);
    visual_order(kept.levels(), ArrayView<uint32_t>(order.data(), order.size()));
    std::vector<bool> seen(text.size());
    for (const uint32_t i : order) {
      if (i >= text.size() || seen[i]) {
        CHECK(!"a permutation");
        return;
      }
      seen[i] = true;
    }
    for (const uint8_t l : fresh.levels()) CHECK(l >= fresh.base_level() && l <= kMaxDepth + 1);
    std::vector<uint8_t> links(text.size());
    joining_links(view, rnd(2), rnd(2), ArrayView<uint8_t>(links.data(), links.size()));
    if (g_failed) return;
  }
  // Every allocation failing in turn.
  const std::vector<uint32_t> text = text_of("a (B) <RLI>c [1] <PDI>~ N^1,2");
  bool done = false;
  for (int64_t n = 0; !done && n < 200; ++n) {
    TestAllocator poor;
    {
      Paragraph p(poor);
      poor.left = n;
      done = p.resolve(ArrayView<const uint32_t>(text.data(), text.size()), Direction::Auto);
    }
    CHECK(poor.live == 0);
  }
  CHECK(done);
}

int main(int argc, char** argv) {
  if (argc > 1) {   // one text (hexadecimal code points) and a direction (0 to 2) per line of the input: writes the levels (to compare with another implementation)
    TestAllocator a;
    Paragraph p(a);
    char line[4096];
    while (fgets(line, sizeof line, stdin)) {
      std::vector<uint32_t> text;
      char* at = line;
      const uint32_t d = uint32_t(strtoul(at, &at, 16));
      for (char* end; *at && *at != '\n'; at = end) {
        const uint32_t cp = uint32_t(strtoul(at, &end, 16));
        if (end == at) break;
        text.push_back(cp);
      }
      if (!p.resolve(ArrayView<const uint32_t>(text.data(), text.size()), static_cast<Direction>(d % 3))) return 1;
      for (const uint8_t l : p.levels()) printf("%u ", l);
      printf("\n");
    }
    return 0;
  }
  test_classes();
  test_rules();
  test_more_rules();
  test_brackets();
  test_neutrals_and_controls();
  test_depth();
  test_order();
  test_joining();
  test_random();
  if (g_failed) {
    printf("%d check(s) failed\n", g_failed);
    return 1;
  }
  printf("bidi tests passed\n");
  return 0;
}
