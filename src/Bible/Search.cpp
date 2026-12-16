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

#include "Bible/Search.hpp"
#include "WordProcessor/Bidi.hpp"
#include "WordProcessor/FormatCommon.hpp"

namespace bible {

namespace {

// The Greek letters with accents and breathings, as the letter alone: U+1F00 to U+1FFF in steps of eight (0: see below).
constexpr uint16_t kGreekExtended[32] = {0x3B1, 0x3B1, 0x3B5, 0x3B5, 0x3B7, 0x3B7, 0x3B9, 0x3B9, 0x3BF, 0x3BF, 0x3C5, 0x3C5, 0x3C9, 0x3C9, 0, 0,
                                         0x3B1, 0x3B1, 0x3B7, 0x3B7, 0x3C9, 0x3C9, 0x3B1, 0, 0x3B7, 0, 0x3B9, 0x3B9, 0x3C5, 0, 0x3C9, 0};

// A letter in lower case without its accents, or 0 for what stands between words. Marks are dropped before this is asked.
uint32_t fold(uint32_t cp) {
  if (cp < 0x80) return (cp >= 'A' && cp <= 'Z') ? cp + 32 : (cp >= 'a' && cp <= 'z') || (cp >= '0' && cp <= '9') ? cp : 0;
  if (cp < 0xC0) return cp == 0xAA || cp == 0xB5 || cp == 0xBA ? cp : 0;
  if (cp < 0x180) {
    // Latin with accents: the letter it is written with.
    constexpr char kLatin1[] = "aaaaaa\1ceeeeiiii\2nooooo\0ouuuuy\3\4aaaaaa\1ceeeeiiii\2nooooo\0ouuuuy\3y";
    constexpr char kExtended[] = "aaaaaaccccccccddddeeeeeeeeeegggggggghhhhiiiiiiiiiiiijjkkkllllllllllnnnnnnnnnoooooooorrrrrrssssssssttttttuuuuuuuuuuuuwwyyyzzzzzzs";
    if (cp >= 0x100) return static_cast<uint32_t>(kExtended[cp - 0x100]);
    const char c = kLatin1[cp - 0xC0];
    return c == 1 ? 0xE6 : c == 2 ? 0xF0 : c == 3 ? 0xFE : c == 4 ? 0xDF : static_cast<uint32_t>(c);
  }
  if (cp >= 0x370 && cp < 0x400) {
    switch (cp) {
      case 0x386: case 0x3AC: return 0x3B1;
      case 0x388: case 0x3AD: return 0x3B5;
      case 0x389: case 0x3AE: return 0x3B7;
      case 0x38A: case 0x3AF: case 0x3AA: case 0x3CA: case 0x390: return 0x3B9;
      case 0x38C: case 0x3CC: return 0x3BF;
      case 0x38E: case 0x3CD: case 0x3AB: case 0x3CB: case 0x3B0: return 0x3C5;
      case 0x38F: case 0x3CE: return 0x3C9;
      case 0x3C2: return 0x3C3;                           // the sigma at the end of a word
      case 0x37E: case 0x387: case 0x375: case 0x384: case 0x385: return 0;
      default: return cp >= 0x391 && cp <= 0x3A9 ? cp + 32 : cp;
    }
  }
  if (cp >= 0x1F00 && cp < 0x2000) {
    if (cp >= 0x1F70 && cp < 0x1F80) {
      constexpr uint16_t kGrave[8] = {0x3B1, 0x3B5, 0x3B7, 0x3B9, 0x3BF, 0x3C5, 0x3C9, 0x3C9};
      return kGrave[(cp - 0x1F70) / 2];
    }
    const uint32_t within = cp & 7, row = (cp - 0x1F00) / 8;
    if (row == 23) return within <= 4 ? (cp == 0x1FBD ? 0 : 0x3B1) : 0;                           // 1FB8
    if (row == 25) return within <= 1 ? 0x3B5 : within <= 4 ? 0x3B7 : 0;                          // 1FC8
    if (row == 24) return within <= 1 ? 0 : 0x3B7;                                                // 1FC0
    if (row == 27) return within <= 3 ? 0x3B9 : 0;                                                // 1FD8
    if (row == 28) return within == 4 || within == 5 ? 0x3C1 : 0x3C5;                             // 1FE0
    if (row == 29) return within <= 3 ? 0x3C5 : within == 4 ? 0x3C1 : 0;                          // 1FE8
    if (row == 31) return within <= 1 ? 0x3BF : within <= 4 ? 0x3C9 : 0;                          // 1FF8
    return kGreekExtended[row];
  }
  if (cp >= 0x410 && cp <= 0x42F) return cp + 32;
  if (cp >= 0x400 && cp <= 0x40F) return cp + 80;
  if (cp == 0x5BE || cp == 0x5C0 || cp == 0x5C3 || cp == 0x5C6 || cp == 0x5F3 || cp == 0x5F4) return 0;
  // The final forms of Hebrew letters stay: they are spelt that way in both places. General punctuation and symbols stand between words.
  return (cp >= 0x2000 && cp < 0x2C00) || (cp >= 0x3000 && cp < 0x3040) || cp == 0xFFFD ? 0 : cp;
}

// Gives the plain words to `text`, and the Strong's numbers to `strongs`.
class VerseSink final : public IMarkupSink {
 public:
  VerseSink(String* text, String* strongs) : plain_(text), strongs_(strongs) {}
  bool text(StringView text, const MarkStyle& style) override { return plain_.text(text, style); }
  bool link(StringView shown, LinkKind kind, StringView target, const Reference& reference, const MarkStyle& style) override {
    if (kind == LinkKind::Strong) return append_strong(target, strongs_);
    return plain_.link(shown, kind, target, reference, style);
  }
  bool line_break() override { return plain_.line_break(); }
  bool paragraph(const BlockStyle& style, bool always) override { return plain_.paragraph(style, always); }

  // "G0025" as "G25", with a blank on both sides.
  static bool append_strong(StringView number, String* out) {
    StringView digits = number.without_prefix(1);
    while (digits.size() > 1 && digits[0] == '0') digits = digits.without_prefix(1);
    if (out->empty() && !out->push_back(' ')) [[unlikely]] return false;
    return out->push_back(number[0] == 'g' ? 'G' : number[0] == 'h' ? 'H' : number[0]) && out->append(digits) && out->push_back(' ');
  }

 private:
  PlainTextSink plain_;
  String* strongs_;
};

bool is_strong_number(StringView word) {
  if (word.size() < 2 || word.size() > 6 || (word[0] != 'G' && word[0] != 'H' && word[0] != 'g' && word[0] != 'h')) return false;
  uint64_t number = 0;
  return word.without_prefix(1).parse_uint(&number) && number != 0;
}

}  // namespace

bool fold_text(StringView text, String* out) {
  out->clear();
  if (!out->push_back(' ')) [[unlikely]] return false;
  for (uint64_t at = 0; at < text.size();) {
    const uint32_t cp = wordprocessor::next_code_point(text, &at);
    // Points and accents go, and so does an apostrophe inside a word ("God's" is found as "Gods").
    if (cp == '\'' || cp == 0x2019 || wordprocessor::is_combining_mark(cp)) continue;
    const uint32_t letter = fold(cp);
    const bool ok = letter != 0 ? (letter < 0x80 ? out->push_back(static_cast<char>(letter)) : wordprocessor::append_code_point(out, letter))
                                : out->view().ends_with(' ') || out->push_back(' ');
    if (!ok) [[unlikely]] return false;
  }
  return out->view().ends_with(' ') || out->push_back(' ');
}

bool SearchQuery::set(StringView text, SearchMode mode, bool whole_words) {
  mode_ = mode;
  whole_words_ = whole_words;
  words_.clear();
  strongs_.clear();
  phrase_.clear();
  String rest(allocator_);
  StringView word;
  while (text.next_token(' ', &word)) {
    if (is_strong_number(word)) {
      String strong(allocator_);
      if (!VerseSink::append_strong(word, &strong) || !strongs_.push_back(static_cast<String&&>(strong))) [[unlikely]] return false;
    } else if (!rest.append(word) || !rest.push_back(' ')) [[unlikely]] {
      return false;
    }
  }
  if (!fold_text(rest.view(), &phrase_)) [[unlikely]] return false;
  StringView folded = phrase_.view();
  while (folded.next_token(' ', &word)) {
    if (word.empty()) continue;
    String part(allocator_);
    const bool ok = whole_words ? part.push_back(' ') && part.append(word) && part.push_back(' ') : part.append(word);
    if (!ok || !words_.push_back(static_cast<String&&>(part))) [[unlikely]] return false;
  }
  return true;
}

bool SearchQuery::matches(StringView text, StringView strongs) const {
  if (empty()) return false;
  const bool any = mode_ == SearchMode::AnyWord;
  for (const String& s : strongs_.view()) {
    const bool found = strongs.contains(s.view());
    if (found && any) return true;
    if (!found && !any) return false;
  }
  if (words_.count() == 0) return !any;
  if (mode_ == SearchMode::Phrase) return text.contains(whole_words_ ? phrase_.view() : phrase_.view().trimmed());
  for (const String& w : words_.view()) {
    const bool found = text.contains(w.view());
    if (found && any) return true;
    if (!found && !any) return false;
  }
  return !any;
}

SearchStatus search_bible(allocators::IAllocator& allocator, Module& module, const SearchQuery& query, uint32_t first_book, uint32_t last_book, uint64_t limit, ISearchObserver* observer,
                          List<SearchHit>* out) {
  if (!module.load_contents()) [[unlikely]] return SearchStatus::Failed;
  if (query.empty()) return SearchStatus::Ok;
  String plain(allocator), folded(allocator), strongs(allocator);
  SearchStatus status = SearchStatus::Ok;
  for (uint32_t book = first_book < 1 ? 1 : first_book; book <= last_book && book <= kBookCount && status == SearchStatus::Ok; ++book) {
    if (observer && !observer->on_book(book, out->count())) return SearchStatus::Stopped;
    const bool read = module.for_each_verse(book, [&](uint16_t chapter, uint16_t verse, StringView markup) {
      plain.clear();
      strongs.clear();
      VerseSink sink(&plain, &strongs);
      bool ok = read_markup(allocator, markup, module.markup(), sink) && fold_text(plain.view(), &folded);
      if (ok && query.matches(folded.view(), strongs.view())) {
        if (out->count() >= limit) {
          status = SearchStatus::TooMany;
          return false;
        }
        SearchHit hit(allocator);
        hit.reference = Reference::to(static_cast<uint8_t>(book), chapter, verse);
        ok = hit.text.assign(plain.view().trimmed()) && out->push_back(static_cast<SearchHit&&>(hit));
      }
      if (!ok) [[unlikely]] status = SearchStatus::Failed;
      return ok;
    });
    if (!read) [[unlikely]] return SearchStatus::Failed;
  }
  return status;
}

}  // namespace bible
