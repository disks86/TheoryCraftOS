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

#include "Bible/BookNames.hpp"

namespace bible {

namespace {

constexpr BookInfo kBooks[kBookCount] = {
    {"Genesis", "Gen", 50}, {"Exodus", "Exo", 40}, {"Leviticus", "Lev", 27}, {"Numbers", "Num", 36}, {"Deuteronomy", "Deu", 34}, {"Joshua", "Jos", 24},
    {"Judges", "Jdg", 21}, {"Ruth", "Rth", 4}, {"1 Samuel", "1Sa", 31}, {"2 Samuel", "2Sa", 24}, {"1 Kings", "1Ki", 22}, {"2 Kings", "2Ki", 25},
    {"1 Chronicles", "1Ch", 29}, {"2 Chronicles", "2Ch", 36}, {"Ezra", "Ezr", 10}, {"Nehemiah", "Neh", 13}, {"Esther", "Est", 10}, {"Job", "Job", 42},
    {"Psalms", "Psa", 150}, {"Proverbs", "Pro", 31}, {"Ecclesiastes", "Ecc", 12}, {"Song of Solomon", "Son", 8}, {"Isaiah", "Isa", 66}, {"Jeremiah", "Jer", 52},
    {"Lamentations", "Lam", 5}, {"Ezekiel", "Eze", 48}, {"Daniel", "Dan", 12}, {"Hosea", "Hos", 14}, {"Joel", "Joe", 3}, {"Amos", "Amo", 9}, {"Obadiah", "Oba", 1},
    {"Jonah", "Jon", 4}, {"Micah", "Mic", 7}, {"Nahum", "Nah", 3}, {"Habakkuk", "Hab", 3}, {"Zephaniah", "Zep", 3}, {"Haggai", "Hag", 2}, {"Zechariah", "Zec", 14},
    {"Malachi", "Mal", 4}, {"Matthew", "Mat", 28}, {"Mark", "Mar", 16}, {"Luke", "Luk", 24}, {"John", "Joh", 21}, {"Acts", "Act", 28}, {"Romans", "Rom", 16},
    {"1 Corinthians", "1Co", 16}, {"2 Corinthians", "2Co", 13}, {"Galatians", "Gal", 6}, {"Ephesians", "Eph", 6}, {"Philippians", "Php", 4}, {"Colossians", "Col", 4},
    {"1 Thessalonians", "1Th", 5}, {"2 Thessalonians", "2Th", 3}, {"1 Timothy", "1Ti", 6}, {"2 Timothy", "2Ti", 4}, {"Titus", "Tit", 3}, {"Philemon", "Phm", 1},
    {"Hebrews", "Heb", 13}, {"James", "Jas", 5}, {"1 Peter", "1Pe", 5}, {"2 Peter", "2Pe", 3}, {"1 John", "1Jn", 5}, {"2 John", "2Jn", 1}, {"3 John", "3Jn", 1},
    {"Jude", "Jud", 1}, {"Revelation", "Rev", 22}, {"Tobit", "Tob", 14}, {"Judith", "Jdt", 16}, {"Wisdom of Solomon", "Wis", 19}, {"Sirach", "Sir", 51},
    {"Baruch", "Bar", 6}, {"1 Maccabees", "1Ma", 16}, {"2 Maccabees", "2Ma", 15}, {"1 Esdras", "1Es", 9}, {"2 Esdras", "2Es", 16}, {"3 Maccabees", "3Ma", 7},
    {"4 Maccabees", "4Ma", 18}, {"Prayer of Manasseh", "Man", 1},
};

// Abbreviations that are neither the beginning of the name nor e-Sword's. As the keys below are: lower case, no spaces.
struct Alias {
  const char* key;
  uint8_t book;
};
constexpr Alias kAliases[] = {
    {"gn", 1}, {"ge", 1}, {"ex", 2}, {"lv", 3}, {"nm", 4}, {"nb", 4}, {"nu", 4}, {"dt", 5}, {"jsh", 6}, {"jg", 7}, {"jdgs", 7}, {"ru", 8}, {"1sm", 9}, {"2sm", 10},
    {"1kgs", 11}, {"2kgs", 12}, {"1chr", 13}, {"2chr", 14}, {"ne", 16}, {"jb", 18}, {"ps", 19}, {"pss", 19}, {"psalm", 19}, {"pslm", 19}, {"psm", 19}, {"prv", 20}, {"pr", 20},
    {"qoh", 21}, {"qoheleth", 21}, {"sos", 22}, {"sg", 22}, {"ss", 22}, {"songofsongs", 22}, {"canticles", 22}, {"cant", 22}, {"canticleofcanticles", 22}, {"jr", 24}, {"ezk", 26},
    {"dn", 27}, {"jl", 29}, {"am", 30}, {"ob", 31}, {"jnh", 32}, {"mc", 33}, {"na", 34}, {"hb", 35}, {"zp", 36}, {"hg", 37}, {"zch", 38}, {"ml", 39}, {"mt", 40}, {"mk", 41},
    {"mrk", 41}, {"lk", 42}, {"jn", 43}, {"jhn", 43}, {"ac", 44}, {"ro", 45}, {"rm", 45}, {"php", 50}, {"pp", 50}, {"1thes", 52}, {"2thes", 53}, {"1tm", 54}, {"2tm", 55}, {"phlm", 57},
    {"pm", 57}, {"hbr", 58}, {"jm", 59}, {"1pt", 60}, {"2pt", 61}, {"1joh", 62}, {"2joh", 63}, {"3joh", 64}, {"jd", 65}, {"rv", 66}, {"apocalypse", 66}, {"apoc", 66}, {"tb", 67},
    {"jth", 68}, {"wisdom", 69}, {"ws", 69}, {"ecclesiasticus", 70}, {"ecclus", 70}, {"bensira", 70}, {"1mac", 72}, {"2mac", 73}, {"3mac", 76}, {"4mac", 77}, {"manasseh", 78},
    {"prmanasseh", 78}, {"pma", 78},
};

constexpr bool is_digit(char c) { return c >= '0' && c <= '9'; }
constexpr bool is_letter(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
constexpr char lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; }

// A name without what does not matter in it: at most as long as the longest name.
struct Key {
  static constexpr uint32_t kMax = 24;
  char text[kMax] = {};
  uint32_t size = 0;
  bool too_long = false;
  StringView view() const { return StringView(text, size); }
  void push(char c) {
    if (size == kMax) too_long = true;
    else text[size++] = c;
  }
};

Key key_of(StringView name) {
  Key key;
  for (const char c : name.chars())
    if (c != ' ' && c != '.' && c != '_' && c != '\t') key.push(lower(c));
  return key;
}

// "I John", "Second Kings", "1st Samuel": the number in front, as a digit (0: none), and what follows it.
char leading_number(StringView name, StringView* rest) {
  struct Ordinal {
    const char* word;
    char digit;
  };
  constexpr Ordinal kOrdinals[] = {{"iii", '3'}, {"ii", '2'}, {"i", '1'}, {"first", '1'}, {"second", '2'}, {"third", '3'}, {"fourth", '4'}, {"1st", '1'}, {"2nd", '2'}, {"3rd", '3'}, {"4th", '4'}, {"iv", '4'}};
  const uint64_t space = name.find(' ');
  if (space == StringView::npos) return 0;
  StringView word = name.first(space);
  if (word.ends_with('.')) word = word.without_suffix(1);
  for (const Ordinal& o : kOrdinals) {
    if (!word.equals_ignore_case(o.word)) continue;
    *rest = name.substr(space + 1);
    return o.digit;
  }
  return 0;
}

bool take_number(StringView* text, uint16_t limit, uint16_t* out) {
  uint32_t value = 0, digits = 0;
  while (digits < text->size() && is_digit((*text)[digits])) {
    if (digits == 4) return false;
    value = value * 10 + static_cast<uint32_t>((*text)[digits] - '0');
    ++digits;
  }
  if (digits == 0 || value == 0 || value > limit) return false;
  *text = text->without_prefix(digits);
  *out = static_cast<uint16_t>(value);
  return true;
}

void skip_blanks(StringView* text) {
  while (!text->empty() && (*text)[0] == ' ') *text = text->without_prefix(1);
}

// "-" or an en or em dash.
bool take_dash(StringView* text) {
  StringView after = *text;
  skip_blanks(&after);
  if (after.starts_with('-')) after = after.without_prefix(1);
  else if (after.starts_with("\xE2\x80\x93") || after.starts_with("\xE2\x80\x94")) after = after.without_prefix(3);
  else return false;
  skip_blanks(&after);
  *text = after;
  return true;
}

bool take_separator(StringView* text) {
  if (text->empty() || ((*text)[0] != ':' && (*text)[0] != '.')) return false;
  *text = text->without_prefix(1);
  return true;
}

// What follows "chapter:verse": "-18", "-4:2". False, with nothing taken, if it is no end of a range.
bool take_range_end(StringView* text, Reference* r) {
  StringView after = *text;
  uint16_t first = 0, second = 0;
  if (!take_dash(&after) || !take_number(&after, kMaxVerse, &first)) return false;
  Reference ended = *r;
  if (take_separator(&after)) {
    if (!take_number(&after, kMaxVerse, &second)) return false;
    ended.end_chapter = first;
    ended.end_verse = second;
  } else {
    ended.end_verse = first;
  }
  if (ended.end_chapter > kMaxChapter || ended.end_chapter < ended.chapter || (ended.end_chapter == ended.chapter && ended.end_verse < ended.verse)) return false;
  *r = ended;
  *text = after;
  return true;
}

}  // namespace

const BookInfo* book_info(uint32_t book) { return book >= 1 && book <= kBookCount ? &kBooks[book - 1] : nullptr; }

uint8_t find_book(StringView name) {
  name = name.trimmed();
  Key key;
  StringView rest;
  if (const char digit = leading_number(name, &rest)) {
    const Key tail = key_of(rest);
    key.push(digit);
    for (const char c : tail.view().chars()) key.push(c);
    key.too_long |= tail.too_long;
  } else {
    key = key_of(name);
  }
  if (key.too_long || key.size < 2) return 0;
  const StringView wanted = key.view();
  for (uint32_t i = 0; i < kBookCount; ++i)
    if (wanted.equals_ignore_case(kBooks[i].abbreviation)) return static_cast<uint8_t>(i + 1);
  for (const Alias& alias : kAliases)
    if (wanted.equals(alias.key)) return alias.book;
  for (uint32_t i = 0; i < kBookCount; ++i)
    if (key_of(kBooks[i].name).view().starts_with(wanted)) return static_cast<uint8_t>(i + 1);
  return 0;
}

bool parse_reference(StringView text, Reference* out) {
  text = text.trimmed();
  // The name ends where, after a letter, a number starts.
  uint64_t end = 0;
  bool letters = false;
  while (end < text.size()) {
    const char c = text[end];
    if (is_letter(c)) letters = true;
    else if (is_digit(c) ? letters : (c != ' ' && c != '.' && c != '_')) break;
    ++end;
  }
  // ("1st Samuel", "2nd Kings": the number belongs to the name)
  const uint8_t book = find_book(text.first(end));
  if (book == 0) return false;
  Reference r = Reference::to(book, 1);
  StringView rest = text.substr(end);
  if (!rest.empty()) {
    if (!take_number(&rest, kMaxVerse, &r.chapter)) return false;
    r.end_chapter = r.chapter;
    if (take_separator(&rest)) {
      skip_blanks(&rest);
      if (!take_number(&rest, kMaxVerse, &r.verse)) return false;
      r.end_verse = r.verse;
      (void)take_range_end(&rest, &r);
    } else if (kBooks[book - 1].chapters == 1 && r.chapter > 1) {
      r = Reference::to(book, 1, r.chapter);
      (void)take_range_end(&rest, &r);
    } else if (uint16_t last = 0; take_dash(&rest)) {   // whole chapters: shown from the first
      if (!take_number(&rest, kMaxChapter, &last) || last < r.chapter) return false;
      r.end_chapter = last;
    }
    skip_blanks(&rest);
    if (!rest.empty() && rest[0] != ',' && rest[0] != ';') return false;
    if (r.chapter > kMaxChapter) return false;
  }
  *out = r;
  return true;
}

bool format_reference(const Reference& r, String* out) {
  out->clear();
  const BookInfo* info = book_info(r.book);
  if (!info) return true;
  bool ok = out->append(info->name) && out->push_back(' ') && out->append_uint(r.chapter);
  if (r.verse != 0) ok = ok && out->push_back(':') && out->append_uint(r.verse);
  if (r.end_chapter == r.chapter && r.end_verse == r.verse) return ok;
  ok = ok && out->push_back('-');
  if (r.end_chapter != r.chapter || r.verse == 0) {
    ok = ok && out->append_uint(r.end_chapter);
    if (r.end_verse != 0) ok = ok && out->push_back(':');
  }
  return r.end_verse != 0 ? ok && out->append_uint(r.end_verse) : ok;
}

bool find_link(StringView text, uint64_t from, uint64_t* at, uint64_t* length, Reference* reference) {
  for (uint64_t bar = text.find('_', from); bar != StringView::npos; bar = text.find('_', bar + 1)) {
    uint64_t start = bar;
    while (start > from && is_letter(text[start - 1])) --start;
    if (bar - start < 2 || bar - start > 20) continue;
    if (start > from && text[start - 1] >= '1' && text[start - 1] <= '4' && (start - 1 == from || !is_digit(text[start - 2]))) --start;
    if (bar - start < 3) continue;
    const uint8_t book = find_book(text.substr(start, bar - start));
    if (book == 0) continue;
    StringView rest = text.substr(bar + 1);
    Reference r = Reference::to(book, 1);
    if (!take_number(&rest, kMaxChapter, &r.chapter)) continue;
    r.end_chapter = r.chapter;
    if (rest.starts_with(':')) {
      StringView verse = rest.without_prefix(1);
      if (!take_number(&verse, kMaxVerse, &r.verse)) continue;
      rest = verse;
      r.end_verse = r.verse;
      if (rest.starts_with('-')) (void)take_range_end(&rest, &r);
    }
    *at = start;
    *length = text.size() - rest.size() - start;
    *reference = r;
    return true;
  }
  return false;
}

}  // namespace bible
