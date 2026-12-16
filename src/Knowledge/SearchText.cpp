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

#include "Knowledge/SearchText.hpp"
#include "Font/Shaper.hpp"
#include "Regex/UnicodeProperties.hpp"
#include "Script/UnicodeText.hpp"
#include "Utility/FixedString.hpp"
#include "Utility/Move.hpp"
#include "Utility/Utf8.hpp"

namespace knowledge {

namespace {

namespace unicode = regex::unicode;

template <uint64_t N>
bool in_ranges(const regex::Range (&table)[N], uint32_t c) {
  uint64_t low = 0, high = N;
  while (low < high) {
    const uint64_t middle = low + (high - low) / 2;
    if (table[middle].hi < c) low = middle + 1;
    else high = middle;
  }
  return low < N && table[low].lo <= c;
}

bool append_character(uint32_t c, String* out) {
  FixedString<8> text;
  return append_utf8(&text, c) && out->append(text.view());
}

constexpr bool ascii_digit(uint32_t c) { return c - '0' < 10; }
bool is_mark(uint32_t c) { return c >= 0x300 && in_ranges(unicode::k_M, c); }
bool is_digit(uint32_t c) { return ascii_digit(c) || (c >= 0x80 && in_ranges(unicode::k_Nd, c)); }
bool is_word_character(uint32_t c) {
  if (c < 0x80) return ascii_digit(c) || (c | 0x20) - 'a' < 26 || c == '_';
  return in_ranges(unicode::k_L, c) || in_ranges(unicode::k_M, c) || in_ranges(unicode::k_N, c) || in_ranges(unicode::k_Pc, c);
}
bool is_unbroken(uint32_t c) {
  return c >= 0x1100 && (in_ranges(unicode::k_sc_Han, c) || in_ranges(unicode::k_sc_Hiragana, c) || in_ranges(unicode::k_sc_Katakana, c) || in_ranges(unicode::k_sc_Hangul, c));
}

constexpr uint32_t kNothing = 0, kIgnored = 0xFFFFFFFFu;      // not part of a word; part of it, but left out
// A character between two parts of one word.
uint32_t infix(uint32_t c) {
  if (c == '\'' || c == '&' || c == 0xB7 || c == 0x5F4 || c == 0x2027) return c;
  if (c == 0x2019 || c == 0x201B) return '\'';
  return c == 0x200C || c == 0x200D || c == 0x2060 || c == 0xFEFF || c == 0xAD ? kIgnored : kNothing;
}
uint32_t digit_infix(uint32_t c) {
  static constexpr uint32_t kMarks[] = {',', '.', ';', 0x37E, 0x589, 0x60D, 0x7F8, 0x2044, 0xFE10, 0xFE13, 0xFE14};
  for (const uint32_t mark : kMarks)
    if (c == mark) return c;
  return (c >= 0x200B && c <= 0x200D) || c == 0x2060 || c == 0xFEFF ? kIgnored : kNothing;
}

class Characters {
 public:
  explicit Characters(StringView text) : text_(text) { advance(); }
  bool at_end() const { return at_end_; }
  uint32_t operator*() const { return value_; }      // 0 at the end
  void advance() {
    at_end_ = next_ >= text_.size();
    value_ = at_end_ ? 0 : font::decode_utf8(text_, &next_);
  }

 private:
  StringView text_;
  uint64_t next_ = 0;
  uint32_t value_ = 0;
  bool at_end_ = false;
};

}  // namespace

bool fold_text(StringView text, String* out) {
  out->clear();
  bool ascii = true;
  for (const char c : text) ascii &= static_cast<uint8_t>(c) < 0x80;
  if (ascii) {
    if (!out->reserve(text.size())) [[unlikely]] return false;
    for (const char c : text)
      if (!out->push_back(static_cast<uint8_t>(c - 'A') < 26 ? static_cast<char>(c + 32) : c)) [[unlikely]] return false;
    return true;
  }
  allocators::IAllocator& allocator = out->allocator();
  List<uint32_t> given(allocator), small(allocator), apart(allocator), plain(allocator), together(allocator);
  for (Characters c(text); !c.at_end(); c.advance())
    if (!given.push_back(*c)) [[unlikely]] return false;
  namespace ut = script::unicode_text;
  ut::convert_case(given, /*upper=*/false, &small);
  if (!ut::normalize(small, /*NFD*/ 1, &apart, allocator)) [[unlikely]] return false;
  for (const uint32_t c : apart)
    if (!is_mark(c) && !plain.push_back(c)) [[unlikely]] return false;
  if (!ut::normalize(plain, /*NFC*/ 0, &together, allocator)) [[unlikely]] return false;
  for (const uint32_t c : together)
    if (!append_character(c, out)) [[unlikely]] return false;
  return true;
}

bool split_words(StringView folded, allocators::IAllocator& allocator, List<String>* out) {
  const auto add = [&](String* word) {
    return word->empty() || word->size() > kMaxWordBytes || out->push_back(util::move(*word));
  };
  Characters at(folded);
  while (!at.at_end()) {
    if (!is_word_character(*at)) {
      at.advance();
      continue;
    }
    String word(allocator);
    if (is_unbroken(*at)) {
      uint32_t before = 0;
      for (uint32_t run = 0; !at.at_end() && is_unbroken(*at); ++run) {
        const uint32_t c = *at;
        at.advance();
        const bool alone = run == 0 && (at.at_end() || !is_unbroken(*at));
        if (run > 0 || alone) {
          word = String(allocator);
          if ((run > 0 && !append_character(before, &word)) || !append_character(c, &word) || !add(&word)) [[unlikely]] return false;
        }
        before = c;
      }
      continue;
    }
    for (;;) {
      uint32_t last = 0;
      for (; !at.at_end() && is_word_character(*at) && !is_unbroken(*at); at.advance()) {
        if (!append_character(*at, &word)) [[unlikely]] return false;
        last = *at;
      }
      if (at.at_end() || is_unbroken(*at)) break;
      Characters next = at;
      next.advance();
      if (!is_word_character(*next)) break;
      const uint32_t between = is_digit(last) && is_digit(*next) ? digit_infix(*at) : infix(*at);
      if (between == kNothing) break;
      if (between != kIgnored && !append_character(between, &word)) [[unlikely]] return false;
      at = next;
      if (is_unbroken(*at)) break;
    }
    // "c++", "c#": up to three of these signs belong to the word, unless another word follows at once.
    const uint64_t length = word.size();
    uint32_t signs = 0;
    for (; *at == '+' || *at == '#'; at.advance(), ++signs)
      if (signs < 4 && !word.push_back(static_cast<char>(*at))) [[unlikely]] return false;
    if (signs > 3 || is_word_character(*at)) word.truncate(length);
    if (!add(&word)) [[unlikely]] return false;
  }
  return true;
}

bool is_english(StringView language) {
  const uint64_t end = language.find(',');
  const StringView first = (end == StringView::npos ? language : language.first(end)).trimmed();
  return first.equals_ignore_case("en") || first.equals_ignore_case("eng") || first.equals_ignore_case("english") || (first.size() > 2 && first.first(2).equals_ignore_case("en") && (first[2] == '-' || first[2] == '_'));
}

// ---- Porter2 ----------------------------------------------------------------------------------------------------------------------------------------

namespace {

constexpr bool is_vowel(char c) { return c == 'a' || c == 'e' || c == 'i' || c == 'o' || c == 'u' || c == 'y'; }

// The word while it is worked on. A 'Y' is a y that counts as a consonant.
class EnglishWord {
 public:
  explicit EnglishWord(StringView word) { (void)text_.append(word); }

  StringView view() const { return text_.view(); }
  uint64_t size() const { return text_.size(); }

  void run();

 private:
  struct Change {
    StringView ending, replacement;
  };
  bool ends(StringView ending) const { return view().ends_with(ending); }
  bool in_first(StringView ending) const { return size() - ending.size() >= first_; }       // the ending lies in the region R1
  bool in_second(StringView ending) const { return size() - ending.size() >= second_; }
  void cut(uint64_t count) { text_.truncate(size() - count); }
  void replace(StringView ending, StringView replacement) {
    cut(ending.size());
    (void)text_.append(replacement);
  }
  bool vowel_before(uint64_t end) const {
    for (const char c : view().first(end))
      if (is_vowel(c)) return true;
    return false;
  }
  // The last letters are consonant, vowel, consonant (not w, x, Y), or the word is a vowel and a consonant.
  bool ends_short(uint64_t length) const {
    const StringView w = view().first(length);
    if (length == 2) return is_vowel(w[0]) && !is_vowel(w[1]);
    if (length < 3) return false;
    const char last = w[length - 1];
    return !is_vowel(w[length - 3]) && is_vowel(w[length - 2]) && !is_vowel(last) && last != 'w' && last != 'x' && last != 'Y';
  }
  // The longest of the endings the word has, or null. (The tables list longer ones first.)
  const Change* ending_of(ArrayView<const Change> table) const {
    for (const Change& c : table)
      if (ends(c.ending)) return &c;
    return nullptr;
  }

  void mark_y();
  void mark_regions();
  void plurals();               // steps 0 and 1a
  void past_and_progress();     // step 1b
  void last_y();                // step 1c
  void long_endings();          // step 2
  void middle_endings();        // step 3
  void short_endings();         // step 4
  void last_letter();           // step 5

  FixedString<kMaxWordBytes + 8> text_;
  uint64_t first_ = 0, second_ = 0;      // where R1 and R2 begin
};

void EnglishWord::mark_y() {
  const FixedString<kMaxWordBytes + 8> given = text_;
  text_.truncate(0);
  char before = 'a';      // (a y at the start is one)
  for (const char c : given.view()) {
    const char marked = c == 'y' && is_vowel(before) ? 'Y' : c;
    (void)text_.push_back(marked);
    before = marked;
  }
}

void EnglishWord::mark_regions() {
  const StringView w = view();
  const auto after = [&w](uint64_t from) {      // behind the first consonant that follows a vowel
    for (uint64_t i = from + 1; i < w.size(); ++i)
      if (!is_vowel(w[i]) && is_vowel(w[i - 1])) return i + 1;
    return w.size();
  };
  static constexpr StringView kWhole[] = {"gener", "commun", "arsen"};
  first_ = 0;
  for (const StringView start : kWhole)
    if (w.starts_with(start)) first_ = start.size();
  if (first_ == 0) first_ = after(0);
  second_ = first_ < w.size() ? after(first_) : w.size();
}

void EnglishWord::plurals() {
  static constexpr StringView kPossessive[] = {"'s'", "'s", "'"};
  for (const StringView ending : kPossessive)
    if (ends(ending)) {
      cut(ending.size());
      break;
    }
  if (ends("sses")) {
    cut(2);
  } else if (ends("ied") || ends("ies")) {
    cut(size() > 4 ? 2 : 1);
  } else if (ends("us") || ends("ss")) {
    return;
  } else if (ends("s") && size() >= 2 && vowel_before(size() - 2)) {
    cut(1);
  }
}

void EnglishWord::past_and_progress() {
  static constexpr Change kFull[] = {{"eedly", "ee"}, {"eed", "ee"}};
  if (const Change* c = ending_of(kFull)) {
    if (in_first(c->ending)) replace(c->ending, c->replacement);
    return;
  }
  static constexpr StringView kEndings[] = {"ingly", "edly", "ing", "ed"};
  for (const StringView ending : kEndings) {
    if (!ends(ending)) continue;
    if (!vowel_before(size() - ending.size())) return;
    cut(ending.size());
    if (ends("at") || ends("bl") || ends("iz")) {
      (void)text_.push_back('e');
      return;
    }
    static constexpr StringView kDoubles[] = {"bb", "dd", "ff", "gg", "mm", "nn", "pp", "rr", "tt"};
    for (const StringView twice : kDoubles)
      if (ends(twice)) {
        cut(1);
        return;
      }
    if (first_ >= size() && ends_short(size())) (void)text_.push_back('e');      // a short word: "hoping" is "hope"
    return;
  }
}

void EnglishWord::last_y() {
  if (size() > 2 && (ends("y") || ends("Y")) && !is_vowel(view()[size() - 2])) replace("y", "i");
}

void EnglishWord::long_endings() {
  static constexpr Change kEndings[] = {
      {"ization", "ize"}, {"ational", "ate"}, {"fulness", "ful"}, {"ousness", "ous"}, {"iveness", "ive"}, {"tional", "tion"}, {"biliti", "ble"}, {"lessli", "less"},
      {"entli", "ent"},   {"ation", "ate"},   {"alism", "al"},    {"aliti", "al"},    {"ousli", "ous"},   {"iviti", "ive"},   {"fulli", "ful"},  {"enci", "ence"},
      {"anci", "ance"},   {"abli", "able"},   {"izer", "ize"},    {"ator", "ate"},    {"alli", "al"},     {"bli", "ble"},     {"ogi", "og"},     {"li", ""}};
  const Change* c = ending_of(kEndings);
  if (!c || !in_first(c->ending)) return;
  const uint64_t before = size() - c->ending.size();
  if (c->ending == "ogi" && (before == 0 || view()[before - 1] != 'l')) return;
  if (c->ending == "li" && (before == 0 || !StringView("cdeghkmnrt").contains(view()[before - 1]))) return;
  replace(c->ending, c->replacement);
}

void EnglishWord::middle_endings() {
  static constexpr Change kEndings[] = {{"ational", "ate"}, {"tional", "tion"}, {"alize", "al"}, {"icate", "ic"}, {"iciti", "ic"}, {"ative", ""}, {"ical", "ic"}, {"ness", ""}, {"ful", ""}};
  const Change* c = ending_of(kEndings);
  if (!c || !in_first(c->ending) || (c->ending == "ative" && !in_second(c->ending))) return;
  replace(c->ending, c->replacement);
}

void EnglishWord::short_endings() {
  static constexpr StringView kEndings[] = {"ement", "ance", "ence", "able", "ible", "ment", "ant", "ent", "ism", "ate", "iti", "ous", "ive", "ize", "ion", "al", "er", "ic"};
  for (const StringView ending : kEndings) {
    if (!ends(ending)) continue;
    const uint64_t before = size() - ending.size();
    if (in_second(ending) && (ending != "ion" || (before > 0 && (view()[before - 1] == 's' || view()[before - 1] == 't')))) cut(ending.size());
    return;
  }
}

void EnglishWord::last_letter() {
  if (ends("e")) {
    if (in_second("e") || (in_first("e") && !ends_short(size() - 1))) cut(1);
  } else if (ends("ll") && in_second("l")) {
    cut(1);
  }
}

void EnglishWord::run() {
  if (view().starts_with('\'')) {
    const FixedString<kMaxWordBytes + 8> given = text_;
    text_.truncate(0);
    (void)text_.append(given.view().without_prefix(1));
  }
  mark_y();
  mark_regions();
  plurals();
  static constexpr StringView kDone[] = {"inning", "outing", "canning", "herring", "earring", "proceed", "exceed", "succeed"};
  bool done = false;
  for (const StringView word : kDone) done |= view() == word;
  if (!done) {
    past_and_progress();
    last_y();
    long_endings();
    middle_endings();
    short_endings();
    last_letter();
  }
}

}  // namespace

bool stem_english(StringView word, String* out) {
  uint64_t characters = 0;
  for (const char c : word) characters += (static_cast<uint8_t>(c) & 0xC0) != 0x80;
  if (characters < 3 || word.size() > kMaxWordBytes) return out->assign(word);
  struct Exception {
    StringView word, stem;
  };
  static constexpr Exception kExceptions[] = {{"skis", "ski"},    {"skies", "sky"},    {"dying", "die"},  {"lying", "lie"},   {"tying", "tie"},     {"idly", "idl"},
                                              {"gently", "gentl"}, {"ugly", "ugli"},    {"early", "earli"}, {"only", "onli"},   {"singly", "singl"},  {"sky", "sky"},
                                              {"news", "news"},    {"howe", "howe"},    {"atlas", "atlas"}, {"cosmos", "cosmos"}, {"bias", "bias"},   {"andes", "andes"}};
  for (const Exception& e : kExceptions)
    if (word == e.word) return out->assign(e.stem);
  EnglishWord work(word);
  work.run();
  if (!out->assign(work.view())) [[unlikely]] return false;
  for (uint64_t i = 0; i < out->size(); ++i)
    if ((*out)[i] == 'Y') out->set(i, 'y');
  return true;
}

}  // namespace knowledge
