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

#include "Proofing/English/EnglishSpellChecker.hpp"
#include "ObjectContainer/List.hpp"
#include "Proofing/English/EnglishUsWords.hpp"
#include "Proofing/Sort.hpp"
#include "Utility/UniquePointer.hpp"

namespace proofing::english {

namespace {

constexpr StringView kUnknownWord = "This word is not in the dictionary.";
constexpr StringView kOrdinalSuffix = "The ending does not fit the number.";

// Prefixes English joins to a word with a hyphen ("non-trivial", "re-enter"): correct before a hyphen though they are not words.
constexpr StringView kHyphenPrefixes[] = {
    "anti",  "auto",  "bi",   "bio",   "co",    "counter", "cross", "cyber", "de",    "eco",   "ex",    "extra", "geo",  "hyper",
    "inter", "intra", "macro", "mega", "meta",  "micro",   "mid",   "mini",  "multi", "neo",   "non",   "over",  "post", "pre",
    "pro",   "proto", "pseudo", "quasi", "re",  "self",    "semi",  "sub",   "super", "tele",  "trans", "tri",   "ultra", "un",
    "under",
};

bool in_list(StringView word, ArrayView<const StringView> list) {
  for (StringView item : list)
    if (item == word) return true;
  return false;
}

// --- numbers with endings ("1st", "22nd")

enum class Ordinal : uint8_t { No, Right, Wrong };

// Whether `word` is digits followed by st, nd, rd or th, and if so whether the ending fits; *fixed gets the word with the ending
// that does.
Ordinal check_ordinal(const Word& word, Word* fixed) {
  uint32_t digits = 0;
  while (digits < word.size && is_ascii_digit(word[digits])) ++digits;
  if (digits == 0 || word.size != digits + 2) return Ordinal::No;
  const char ending[2] = {to_ascii_lower(word[digits]), to_ascii_lower(word[digits + 1])};
  static constexpr char kEndings[4][3] = {"th", "st", "nd", "rd"};
  bool is_ending = false;
  for (const char (&e)[3] : kEndings) is_ending |= (e[0] == ending[0]) & (e[1] == ending[1]);
  if (!is_ending) return Ordinal::No;
  // 1st 2nd 3rd, but 11th 12th 13th; everything else th.
  const uint32_t last = static_cast<uint32_t>(word[digits - 1] - '0');
  const bool teen = digits >= 2 && word[digits - 2] == '1';
  const uint32_t which = (last <= 3 && !teen) ? last : 0;
  if (kEndings[which][0] == ending[0] && kEndings[which][1] == ending[1]) return Ordinal::Right;
  *fixed = word;
  // (the ending in capitals if the writer used capitals)
  const bool upper = is_ascii_upper(word[digits]);
  fixed->text[digits] = upper ? to_ascii_upper(kEndings[which][0]) : kEndings[which][0];
  fixed->text[digits + 1] = upper ? to_ascii_upper(kEndings[which][1]) : kEndings[which][1];
  return Ordinal::Wrong;
}

bool has_digit(StringView word) {
  bool found = false;
  for (char c : word) found |= is_ascii_digit(c);
  return found;
}

// Without apostrophes at either end ("'tis" and "dogs'" arrive that way when a caller hands in a word of its own cutting).
StringView strip_apostrophes(StringView word) {
  while (word.starts_with('\'')) word = word.without_prefix(1);
  while (word.ends_with('\'')) word = word.without_suffix(1);
  return word;
}

// --- how likely a typed word was meant to be a listed one

// The keys next to each letter on a QWERTY keyboard.
constexpr StringView kNeighbours[26] = {
    "qwsz", "vghn", "xdfv", "serfcx", "wsdr", "drtgvc", "ftyhbv", "gyujnb", "ujko", "huikmn", "jiolm", "kop", "njk",
    "bhjm", "iklp", "ol",   "wa",     "edft", "awedxz", "rfgy",   "yhji",   "cfgb", "qase",   "zsdc",  "tghu", "asx",
};
constexpr uint32_t neighbour_mask(uint32_t letter) {
  uint32_t mask = 0;
  for (char c : kNeighbours[letter]) mask |= uint32_t{1} << (c - 'a');
  return mask;
}
struct NeighbourMasks {
  uint32_t of[26];
};
constexpr NeighbourMasks make_neighbour_masks() {
  NeighbourMasks masks{};
  for (uint32_t i = 0; i < 26; ++i) masks.of[i] = neighbour_mask(i);
  return masks;
}
constexpr NeighbourMasks kNeighbourMasks = make_neighbour_masks();

constexpr uint32_t kCostSwap = 75;         // two neighbouring letters in the wrong order: the commonest slip
constexpr uint32_t kCostDouble = 70;       // a letter doubled, or a double letter typed once
constexpr uint32_t kCostMark = 60;         // an apostrophe or hyphen left out or put in
constexpr uint32_t kCostNeighbour = 80;    // the key next to the right one
constexpr uint32_t kCostVowel = 85;        // one vowel for another
constexpr uint32_t kCostMissed = 90;       // a letter left out: the commonest slip after the swap
constexpr uint32_t kCostEdit = 100;        // any other letter added or changed
constexpr uint32_t kCostFirstLetter = 40;  // on top: people rarely get the first letter wrong
constexpr uint32_t kCostCapital = 5;       // on top: the listed word has a capital the typed one lacks ("paris")
constexpr uint32_t kBonusCommon = 15;      // off: one of the most common words
constexpr uint32_t kCostSoundAlike = 88;   // a spelling of the same sound ("fone"): likelier than a chance edit, not than a slip
constexpr uint32_t kCostSplit = 120;       // two words run together ("alot")
constexpr uint32_t kCostShortPart = 40;    // on top of kCostSplit: one of the two is a word of one or two letters

constexpr uint32_t change_cost(char typed, char meant) {
  if (typed == meant) return 0;
  const uint32_t a = static_cast<uint8_t>(typed - 'a'), b = static_cast<uint8_t>(meant - 'a');
  if (a < 26 && b < 26 && ((kNeighbourMasks.of[a] >> b) & 1)) return kCostNeighbour;
  return is_ascii_vowel(typed) && is_ascii_vowel(meant) ? kCostVowel : kCostEdit;
}
// The cost of the letter at `index` of `text` being there in one word and not in the other; `plain` is what an ordinary letter costs.
constexpr uint32_t gap_cost(StringView text, uint32_t index, uint32_t plain) {
  const char c = text[index];
  if ((c == '\'') | (c == '-')) return kCostMark;
  return index >= 1 && text[index - 1] == c ? kCostDouble : plain;
}

// What it takes to turn the typed word into the meant one, both in small letters: the edits of WordGraph::for_each_near, each weighed
// by how often people make it.
uint32_t typing_cost(StringView typed, StringView meant) {
  const uint32_t n = static_cast<uint32_t>(typed.size()), m = static_cast<uint32_t>(meant.size());
  uint16_t rows[3][kMaxWordBytes + 2];
  if (n > kMaxWordBytes || m > kMaxWordBytes) [[unlikely]] return ~uint32_t{0};
  ArrayView<uint16_t> two_up(rows[0]), up(rows[1]), row(rows[2]);
  up[0] = 0;
  for (uint32_t j = 1; j <= m; ++j) up[j] = static_cast<uint16_t>(up[j - 1] + gap_cost(meant, j - 1, kCostMissed));
  for (uint32_t i = 1; i <= n; ++i) {
    row[0] = static_cast<uint16_t>(up[0] + gap_cost(typed, i - 1, kCostEdit));
    for (uint32_t j = 1; j <= m; ++j) {
      const uint32_t change = up[j - 1] + change_cost(typed[i - 1], meant[j - 1]);
      const uint32_t extra = up[j] + gap_cost(typed, i - 1, kCostEdit);        // a letter typed that does not belong
      const uint32_t missed = row[j - 1] + gap_cost(meant, j - 1, kCostMissed);   // a letter that was not typed
      uint32_t cost = change < extra ? change : extra;
      cost = cost < missed ? cost : missed;
      if (i >= 2 && j >= 2 && typed[i - 1] == meant[j - 2] && typed[i - 2] == meant[j - 1]) {
        const uint32_t swap = two_up[j - 2] + kCostSwap;
        cost = cost < swap ? cost : swap;
      }
      row[j] = static_cast<uint16_t>(cost);
    }
    const ArrayView<uint16_t> spare = two_up;
    two_up = up;
    up = row;
    row = spare;
  }
  return up[m];
}

struct Candidate {
  Word text;
  uint32_t score = 0;
};

// The best candidates found so far, each word once.
class Candidates {
 public:
  static constexpr uint32_t kLimit = 64;
  explicit Candidates(List<Candidate>& list) : list_(list) {}

  bool failed() const { return failed_; }
  void add(StringView text, uint32_t score) {
    uint64_t worst = 0;
    for (uint64_t i = 0; i < list_.count(); ++i) {
      Candidate& have = list_[i];
      if (have.text.view() == text) {
        have.score = have.score < score ? have.score : score;
        return;
      }
      worst = list_[worst].score < have.score ? i : worst;
    }
    Candidate fresh;
    if (!fresh.text.assign(text)) return;
    fresh.score = score;
    if (list_.count() < kLimit) {
      failed_ |= !list_.push_back(fresh);
    } else if (score < list_[worst].score) {
      list_[worst] = fresh;
    }
  }

 private:
  List<Candidate>& list_;
  bool failed_ = false;
};

}  // namespace

bool EnglishSpellChecker::listed(StringView word, const SpellOptions& options) const {
  return words_.find(word).found || (user_ && user_->contains(word)) || (options.also_accept && options.also_accept->contains(word));
}

bool EnglishSpellChecker::listed_any_case(const Word& word, const SpellOptions& options) const {
  if (listed(word.view(), options)) return true;
  const Casing casing = casing_of(word.view());
  if (casing == Casing::Lower || casing == Casing::Mixed) return false;   // "paris" is not "Paris"; "iphone" is not "iPhone"
  Word lower = word;
  make_lower(&lower);
  if (listed(lower.view(), options)) return true;   // "Apple" or "APPLE" for "apple"
  if (casing != Casing::Upper) return false;
  // In capitals, any listed word: "PARIS" for "Paris", "IPHONE" for "iPhone".
  if (words_.find_ignoring_case(word.view()).found) return true;
  capitalize(&lower);
  return (user_ && user_->contains(lower.view())) || (options.also_accept && options.also_accept->contains(lower.view()));
}

bool EnglishSpellChecker::accepts(const Word& word, const SpellOptions& options) const {
  if (word.size == 0) return true;
  if (word.size == 1 && is_ascii_letter(word[0])) return true;   // a letter stands for itself ("plan B", "x and y")
  if (listed_any_case(word, options)) return true;
  // The possessive of a listed word that the list does not spell out (the user's own words, for one).
  const StringView view = word.view();
  if (view.size() > 2 && (view.ends_with("'s") || view.ends_with("'S"))) {
    Word owner;
    return owner.assign(view.without_suffix(2)) && listed_any_case(owner, options);
  }
  return false;
}

bool EnglishSpellChecker::is_correct(StringView word, const SpellOptions& options) const {
  // A compound is correct when each of its parts is ("well-known").
  if (word.contains('-')) {
    StringView rest = word, part;
    while (rest.next_token('-', &part))
      if (!part.empty() && !is_correct(part, options)) return false;
    return true;
  }
  Word folded;
  switch (fold_word(word, &folded)) {
    case Fold::Ok: break;
    case Fold::NotLatin: return true;
    case Fold::TooLong: return false;
  }
  Word stripped;
  (void)stripped.assign(strip_apostrophes(folded.view()));   // (shorter than what was folded: it fits)
  if (has_digit(stripped.view())) {
    Word fixed;
    const Ordinal ordinal = check_ordinal(stripped, &fixed);
    if (ordinal != Ordinal::No) return ordinal == Ordinal::Right;
    if (options.ignore_words_with_digits) return true;
  }
  if (options.ignore_uppercase && casing_of(stripped.view()) == Casing::Upper) return true;
  return accepts(stripped, options);
}

Status EnglishSpellChecker::suggest(StringView word, uint32_t maximum, WordList* out) const {
  out->clear();
  Word folded;
  if (maximum == 0 || fold_word(word, &folded) != Fold::Ok) return Status::Ok;   // (nothing to offer for what is not an English word)
  Word stripped;
  (void)stripped.assign(strip_apostrophes(folded.view()));
  return suggest_folded(stripped, maximum, out);
}

Status EnglishSpellChecker::suggest_folded(const Word& word, uint32_t maximum, WordList* out) const {
  out->clear();
  if (word.size == 0) return Status::Ok;
  Word fixed;
  const Ordinal ordinal = check_ordinal(word, &fixed);
  if (ordinal == Ordinal::Wrong) return out->add(fixed.view()) ? Status::Ok : Status::OutOfMemory;
  if (ordinal == Ordinal::Right || accepts(word, SpellOptions())) return Status::Ok;

  const Casing casing = casing_of(word.view());
  Word typed = word;
  make_lower(&typed);
  const StringView query = typed.view();

  List<Candidate> list(allocator_);
  if (!list.reserve(Candidates::kLimit)) [[unlikely]] return Status::OutOfMemory;
  Candidates candidates(list);

  // Listed words one or two edits away.
  auto scratch = UniquePointer<WordGraph::NearScratch>::make(allocator_);
  if (!scratch) [[unlikely]] return Status::OutOfMemory;
  const auto near = [&](uint32_t distance) {
    words_.for_each_near(query, distance, scratch.get(), [&](StringView spelled, uint32_t, WordGraph::Match match) {
      if (match.no_suggest) return;
      Word lower;
      if (!lower.assign(spelled)) return;
      make_lower(&lower);
      uint32_t score = typing_cost(query, lower.view());
      score += lower[0] != query[0] ? kCostFirstLetter : 0;
      // A capital in the listed word counts against it only when the writer typed none ("paris"); "Pariss" already has it.
      score += (casing == Casing::Lower && lower.view() != spelled) ? kCostCapital : 0;
      score = match.common ? (score > kBonusCommon ? score - kBonusCommon : 1) : score;
      candidates.add(spelled, score);
    });
  };
  const uint32_t reach = query.size() <= 4 ? 1 : 2;
  near(reach);
  if (reach == 1 && query.size() >= 3 && list.count() < 3) near(2);

  // The same sound spelled another way.
  for (const SoundAlike& alike : us_sound_alikes()) {
    for (uint64_t at = query.find(alike.written); at != StringView::npos; at = query.find(alike.written, at + 1)) {
      Word respelled;
      if (!respelled.assign(query.first(at)) || !respelled.append(alike.meant) || !respelled.append(query.without_prefix(at + alike.written.size())))
        continue;
      // (a respelling may be two words: each must be listed)
      bool all_listed = true;
      StringView rest = respelled.view(), part;
      while (rest.next_token(' ', &part)) {
        const WordGraph::Match match = words_.find(part);
        all_listed &= match.found & !match.no_suggest;
      }
      if (all_listed) candidates.add(respelled.view(), kCostSoundAlike);
    }
  }

  // Two words with the space left out.
  const auto word_part = [&](StringView part) {
    if (part.size() == 1 && part != "a") return false;   // ("I" is written with a capital, which the typed word lost)
    const WordGraph::Match match = words_.find(part);
    return match.found && !match.no_suggest;
  };
  for (uint64_t at = 1; at < query.size(); ++at) {
    const StringView left = query.first(at), right = query.without_prefix(at);
    if (!word_part(left) || !word_part(right)) continue;
    Word pair;
    if (!pair.assign(left) || !pair.push_back(' ') || !pair.append(right)) continue;
    const uint64_t shorter = left.size() < right.size() ? left.size() : right.size();
    candidates.add(pair.view(), kCostSplit + (shorter <= 2 ? kCostShortPart : 0));
  }
  if (candidates.failed()) [[unlikely]] return Status::OutOfMemory;

  // The likeliest first; among equals the one closest in length, then by spelling so the order is always the same.
  sort_in_place(list.view(), [&](const Candidate& a, const Candidate& b) {
    if (a.score != b.score) return a.score < b.score;
    const uint64_t off_a = a.text.size > query.size() ? a.text.size - query.size() : query.size() - a.text.size;
    const uint64_t off_b = b.text.size > query.size() ? b.text.size - query.size() : query.size() - b.text.size;
    if (off_a != off_b) return off_a < off_b;
    return a.text.view() < b.text.view();
  });
  for (const Candidate& candidate : list) {
    if (out->count() >= maximum) break;
    // Written the way the misspelled word was: "Teh" gets "The", "TEH" gets "THE".
    Word shown = candidate.text;
    if (casing == Casing::Capitalized) capitalize(&shown);
    if (casing == Casing::Upper) make_upper(&shown);
    // (each word once, whatever its capitals: "friend" before "Friend" leaves no room for the second)
    bool listed_already = false;
    for (uint32_t i = 0; i < out->count(); ++i) listed_already |= (*out)[i].equals_ignore_case(shown.view());
    if (listed_already) continue;
    if (!out->add(shown.view())) [[unlikely]] return Status::OutOfMemory;
  }
  return Status::Ok;
}

Status EnglishSpellChecker::check(StringView text, const SpellOptions& options, IssueList* issues) const {
  List<Token> tokens(allocator_);
  const Status cut = tokenize(text, &tokens);
  if (cut != Status::Ok) [[unlikely]] return cut;
  const ArrayView<const Token> all = tokens.view();
  WordList suggestions(allocator_);

  const auto is_break = [](const Token& token) { return (token.kind == TokenKind::Space) | (token.kind == TokenKind::LineBreak); };
  const auto is_wordlike = [](const Token& token) { return (token.kind == TokenKind::Word) | (token.kind == TokenKind::Number); };
  const auto symbol = [](const Token& token) { return token.kind == TokenKind::Word || token.kind == TokenKind::Number ? uint16_t{0} : token.code; };

  for (uint64_t first = 0; first < all.size();) {
    if (is_break(all[first])) {
      ++first;
      continue;
    }
    // A chunk: everything up to the next blank.
    uint64_t end = first;
    while (end < all.size() && !is_break(all[end])) ++end;
    const ArrayView<const Token> chunk = all.subview(first, end - first);
    first = end;

    // An internet address, a file name or path, an identifier, a #tag or @name: not prose.
    bool address = false;
    uint32_t slashes = 0;
    for (uint64_t i = 0; i < chunk.size(); ++i) {
      const uint16_t code = symbol(chunk[i]);
      const bool word_before = i > 0 && is_wordlike(chunk[i - 1]);
      const bool word_after = i + 1 < chunk.size() && is_wordlike(chunk[i + 1]);
      slashes += code == '/';
      address |= (code == '\\') | (code == '_');
      address |= (code == '@' || code == '#') && word_after;
      address |= (code == '/' || code == '~') && i == 0;
      address |= code == ':' && i + 2 < chunk.size() && symbol(chunk[i + 1]) == '/' && symbol(chunk[i + 2]) == '/';
      // "file.txt", "example.com": a point between two words of two letters or more (not "e.g." or "U.S.").
      address |= code == '.' && word_before && word_after && chunk[i - 1].length >= 2 && chunk[i + 1].length >= 2 &&
                 chunk[i + 1].kind == TokenKind::Word;
    }
    address |= slashes >= 2;
    if (address && options.ignore_internet_addresses) continue;

    for (uint64_t i = 0; i < chunk.size(); ++i) {
      const Token& token = chunk[i];
      if (token.kind != TokenKind::Word) continue;
      const StringView written = token_text(text, token);
      Word word;
      const Fold fold = fold_word(written, &word);
      if (fold == Fold::NotLatin) continue;
      StringView message = kUnknownWord;
      Rule rule = Rule::UnknownWord;
      bool wrong = true;
      suggestions.clear();
      if (fold == Fold::Ok) {
        Word fixed;
        const Ordinal ordinal = (token.flags & kTokenHasDigit) ? check_ordinal(word, &fixed) : Ordinal::No;
        if (ordinal == Ordinal::Wrong) {
          message = kOrdinalSuffix;
          rule = Rule::OrdinalSuffix;
          if (!suggestions.add(fixed.view())) [[unlikely]] return Status::OutOfMemory;
        } else {
          wrong = ordinal == Ordinal::No && !((token.flags & kTokenHasDigit) && options.ignore_words_with_digits) &&
                  !(options.ignore_uppercase && casing_of(word.view()) == Casing::Upper) && !accepts(word, options);
          // "non-trivial": a prefix joined to the next word with a hyphen.
          if (wrong && i + 2 < chunk.size() && symbol(chunk[i + 1]) == '-' && chunk[i + 2].kind == TokenKind::Word) {
            Word lower = word;
            make_lower(&lower);
            wrong = !in_list(lower.view(), ArrayView<const StringView>(kHyphenPrefixes));
          }
          if (wrong && options.suggestions != 0) {
            const Status found = suggest_folded(word, options.suggestions, &suggestions);
            if (found != Status::Ok) [[unlikely]] return found;
          }
        }
      }
      if (!wrong) continue;
      if (!issues->add(token.range(), rule, message)) [[unlikely]] return Status::OutOfMemory;
      for (uint32_t s = 0; s < suggestions.count(); ++s)
        if (!issues->add_replacement(suggestions[s])) [[unlikely]] return Status::OutOfMemory;
    }
  }
  return Status::Ok;
}

}  // namespace proofing::english
