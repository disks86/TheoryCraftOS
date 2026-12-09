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

#include "Proofing/English/EnglishGrammarChecker.hpp"
#include "ObjectContainer/List.hpp"
#include "Proofing/English/EnglishLexicon.hpp"
#include "Proofing/TextScanner.hpp"
#include "Proofing/WordGraph.hpp"

namespace proofing::english {

namespace {

constexpr uint32_t kNone = ~uint32_t{0};

constexpr StringView kMsgRepeatedSpace = "There is more than one space here.";
constexpr StringView kMsgSpaceBefore = "There should be no space before this punctuation mark.";
constexpr StringView kMsgMissingSpace = "A space is missing after this punctuation mark.";
constexpr StringView kMsgRepeatedMark = "This punctuation mark is repeated.";
constexpr StringView kMsgBracket = "This bracket has no partner.";
constexpr StringView kMsgSentenceStart = "A sentence begins with a capital letter.";
constexpr StringView kMsgPronounI = "The pronoun \"I\" is written with a capital letter.";
constexpr StringView kMsgRepeatedWord = "This word is repeated.";
constexpr StringView kMsgUseAn = "Use \"an\" before a vowel sound.";
constexpr StringView kMsgUseA = "Use \"a\" before a consonant sound.";
constexpr StringView kMsgDoubleArticle = "Two articles in a row: keep one.";
constexpr StringView kMsgModalOf = "Use \"have\" after this verb, not \"of\".";
constexpr StringView kMsgConfused = "These words are easily confused. Did you mean this?";
constexpr StringView kMsgAgreement = "The verb does not agree with its subject.";
constexpr StringView kMsgBaseForm = "Use the base form of the verb here.";
constexpr StringView kMsgParticiple = "Use the past participle after \"have\".";
constexpr StringView kMsgComparative = "This word is already a comparative: leave out \"more\" or \"most\".";
constexpr StringView kMsgApostrophe = "This contraction needs an apostrophe.";

template <uint64_t N>
bool in_list(StringView word, const StringView (&list)[N]) {
  for (StringView item : list)
    if (item == word) return true;
  return false;
}

constexpr StringView kModalsBeforeOf[] = {"could", "should", "would", "must", "might", "couldn't", "shouldn't", "wouldn't", "mustn't"};
// Words an article never stands before: after "a" they show it to be a letter ("points a and b").
constexpr StringView kNotAfterArticle[] = {"and", "or",  "to",   "is",  "was", "in",  "of",   "for",  "on",   "at",  "as",  "by",   "with",
                                           "are", "were", "than", "but", "if",  "not", "nor",  "from", "into", "then", "be", "has",  "have",
                                           "had", "will", "can",  "la",  "cappella", "capella", "priori", "posteriori", "fortiori"};
// What may follow "than": after one of these, a "then" behind a comparative is a slip ("better then me").
constexpr StringView kAfterThan[] = {"i",    "me",   "you",  "he",    "him",  "she",   "her",    "it",  "we",   "us",     "they",     "them",
                                     "the",  "a",    "an",   "my",    "your", "his",   "its",    "our", "their", "this",  "that",     "these",
                                     "those", "any", "anyone", "anything", "ever", "usual", "expected", "before", "most", "all", "what", "one",
                                     "half", "twice", "average", "normal", "necessary", "needed", "mine", "yours", "hers", "ours", "theirs"};
// Before "other", these make it a pronoun ("each other then left"), not a comparison ("other than").
constexpr StringView kBeforeOther[] = {"each", "the", "one", "an", "any", "some", "every", "no", "this", "that", "his", "her", "my", "our", "their", "your", "its"};
// Words that show the verb after a third-person pronoun is rightly in its base form ("does he have", "let it do", "that she have").
constexpr StringView kBaseFormTriggers[] = {"do",   "does", "did",  "don't", "doesn't", "didn't", "can",   "could", "will",  "would", "shall", "should",
                                            "may",  "might", "must", "let",  "lets",    "let's",  "make",  "makes", "made",  "help",  "helps", "helped",
                                            "see",  "saw",  "watch", "watched", "hear", "heard",  "have",  "has",   "had",   "that",  "to",    "than",
                                            "rather", "can't", "couldn't", "won't", "wouldn't", "shouldn't", "cannot", "having", "seen"};
// Nouns after which "I" is a numeral ("World War I is", "type I is").
constexpr StringView kNumeralNouns[] = {"type", "part", "class", "phase", "chapter", "section", "volume", "level", "grade", "stage", "act", "book",
                                        "category", "group", "tier", "schedule", "title", "war", "article", "appendix"};

constexpr bool is_opening_mark(uint16_t code) { return (code == '(') | (code == '[') | (code == '"') | (code == '\'') | (code == 0x201C) | (code == 0x2018); }
constexpr bool is_closing_mark(uint16_t code) {
  return (code == ')') | (code == ']') | (code == '}') | (code == '"') | (code == '\'') | (code == 0x201D) | (code == 0x2019);
}
constexpr bool is_stop(uint16_t code) { return (code == '.') | (code == '!') | (code == '?'); }

// One text being checked: its tokens, and what the rules need to ask of them.
struct Scan {
  StringView text;
  ArrayView<Token> tokens;
  RuleSet rules;
  IssueList* issues = nullptr;
  const WordGraph* words = nullptr;   // the language's word list, if the checker was given one
  bool failed = false;                // memory ran out while adding an issue

  uint32_t size() const { return static_cast<uint32_t>(tokens.size()); }
  bool on(Rule rule) const { return rules.has(rule); }
  bool is_kind(uint32_t i, TokenKind kind) const { return i < size() && tokens[i].kind == kind; }
  bool is_word(uint32_t i) const { return is_kind(i, TokenKind::Word); }
  bool is_wordlike(uint32_t i) const { return is_kind(i, TokenKind::Word) || is_kind(i, TokenKind::Number); }
  // A blank that does not end a paragraph.
  bool is_blank(uint32_t i) const {
    return is_kind(i, TokenKind::Space) || (is_kind(i, TokenKind::LineBreak) && !(tokens[i].flags & kTokenParagraphBreak));
  }
  bool is_gap(uint32_t i) const { return i >= size() || tokens[i].kind == TokenKind::Space || tokens[i].kind == TokenKind::LineBreak; }
  // The punctuation mark or symbol at i, 0 for anything else (and past the end).
  uint16_t code(uint32_t i) const {
    return i < size() && (tokens[i].kind == TokenKind::Punctuation || tokens[i].kind == TokenKind::Symbol) ? tokens[i].code : uint16_t{0};
  }
  uint8_t flags(uint32_t i) const { return i < size() ? tokens[i].flags : uint8_t{0}; }
  StringView raw(uint32_t i) const { return i < size() ? token_text(text, tokens[i]) : StringView(); }

  // The word at i in small letters as the lexicon takes it; empty if i is not a word of Latin letters.
  Word lower(uint32_t i) const {
    Word word;
    if (!is_word(i) || fold_word(raw(i), &word) != Fold::Ok) {
      word.clear();
      return word;
    }
    make_lower(&word);
    return word;
  }
  bool begins_with_capital(uint32_t i) const {
    const StringView written = raw(i);
    return !written.empty() && is_ascii_upper(written[0]);
  }
  // Whether `word` (folded) is an English word in some capitalization. Rules that judge a word by its spelling alone (which sound
  // it begins with, whether it should have a capital) leave names of programs and the like alone this way. Without a word list
  // every word counts as known.
  bool is_known(StringView word) const {
    if (!words || words->find(word).found) return true;
    Word lower;
    if (!lower.assign(word)) return false;
    make_lower(&lower);
    return words->find(lower.view()).found;
  }

  // A capitalized word inside a sentence: a name, which the word rules leave alone ("I have Drew here").
  bool is_name(uint32_t i) const { return begins_with_capital(i) && !(flags(i) & kTokenSentenceStart) && raw(i) != "I"; }

  // The word or number after i with only blanks between (kNone if a mark, a paragraph break or nothing follows).
  uint32_t next_word(uint32_t i) const {
    uint32_t j = i + 1;
    while (j < size() && is_blank(j)) ++j;
    return j > i + 1 && j <= i + 4 && is_wordlike(j) ? j : kNone;
  }
  uint32_t previous_word(uint32_t i) const {
    uint32_t j = i;
    while (j > 0 && is_blank(j - 1)) --j;
    return j < i && j + 3 >= i && j > 0 && is_wordlike(j - 1) ? j - 1 : kNone;
  }
  // As next_word, but also across one hyphen ("deep-seeded").
  uint32_t next_phrase_word(uint32_t i) const {
    const uint32_t next = next_word(i);
    if (next != kNone) return is_word(next) ? next : kNone;
    return code(i + 1) == '-' && is_word(i + 2) ? i + 2 : kNone;
  }
  // Joined to the next word with a hyphen ("so-called", "to-do").
  bool hyphenated_on(uint32_t i) const { return code(i + 1) == '-' && is_wordlike(i + 2); }

  // The word at i begins a clause: a sentence, or what follows a comma, a conjunction and the like. What stands there is the
  // clause's subject, not the object of what came before ("the gift we gave you was nice").
  bool at_clause_start(uint32_t i) const {
    if (flags(i) & kTokenSentenceStart) return true;
    uint32_t j = i;
    while (j > 0 && is_blank(j - 1)) --j;
    if (j == 0) return true;
    const uint32_t before = j - 1;
    if (is_word(before)) return is_clause_opener(lower(before).view());
    const uint16_t mark = code(before);
    return (mark == ',') | (mark == ';') | (mark == ':') | (mark == '-') | (mark == 0x2013) | (mark == 0x2014) | is_opening_mark(mark);
  }

  void report(TextRange range, Rule rule, StringView message, ArrayView<const StringView> replacements) {
    if (failed) return;
    failed = !issues->add(range, rule, message, replacements);
  }
  void report(TextRange range, Rule rule, StringView message, StringView replacement) {
    report(range, rule, message, ArrayView<const StringView>(&replacement, 1));
  }
  TextRange span(uint32_t first, uint32_t last) const { return TextRange{tokens[first].start, tokens[last].end() - tokens[first].start}; }
};

// `replacement` written the way the text at `first` is: with a capital if that has one.
Word matching_case(const Scan& scan, uint32_t first, StringView replacement) {
  Word word;
  if (!word.assign(replacement)) word.clear();
  if (scan.begins_with_capital(first)) capitalize(&word);
  return word;
}

// --- sentences

// Whether the stop at i ends a sentence: a blank or the end of the text follows (after closing quotes and brackets), and a point
// is not that of an abbreviation, an initial or an ellipsis.
bool ends_sentence(const Scan& scan, uint32_t i) {
  uint32_t after = i + 1;
  while (scan.is_kind(after, TokenKind::Punctuation) && is_closing_mark(scan.code(after))) {
    // "(but not all!) architectures": a stop inside brackets ends what is in the brackets.
    if (scan.code(after) == ')' || scan.code(after) == ']') return false;
    ++after;
  }
  if (!scan.is_gap(after)) return false;
  // "What is it?" he asked: the question ends inside the quotes, the sentence around it goes on.
  if (after > i + 1 && scan.code(i) != '.' && scan.is_word(after + 1) && is_ascii_lower(scan.raw(after + 1)[0])) return false;
  if (i == 0 || is_opening_mark(scan.code(i - 1))) return false;   // (a mark in quotes is being named: the names "." and "..")
  if (scan.code(i) != '.') return !scan.is_gap(i - 1);   // ("the ! operator": a mark that stands alone is being talked about)
  if (scan.code(i - 1) == '.') return false;   // "..." trails off; what follows need not be a new sentence
  if (!scan.is_word(i - 1)) return true;
  const Word before = scan.lower(i - 1);
  if (before.size == 1) return scan.raw(i - 1) == "I";   // an initial ("J. Smith", "e.g.") unless it is the pronoun
  if (!is_abbreviation(before.view())) return true;
  // "No. 5" is an abbreviation; "I said no." is not.
  const uint32_t next = scan.next_word(i);
  return before.view() == "no" && (next == kNone || !scan.is_kind(next, TokenKind::Number));
}

// The token at i is the first thing on its line.
bool begins_line(const Scan& scan, uint32_t i) {
  if (i == 0) return true;
  if (scan.is_kind(i - 1, TokenKind::LineBreak)) return true;
  return scan.is_kind(i - 1, TokenKind::Space) && (i == 1 || scan.is_kind(i - 2, TokenKind::LineBreak));
}

// Sets kTokenSentenceStart on the first word of every sentence, with kTokenAfterStop where a sentence ended right before it.
void mark_sentences(Scan& scan) {
  bool start = true, after_stop = false, item = false;
  bool stopped = true;   // the text so far ends with a stop (or is empty)
  for (uint32_t i = 0; i < scan.size(); ++i) {
    Token& token = scan.tokens[i];
    if (token.kind != TokenKind::Space && token.kind != TokenKind::LineBreak && !is_closing_mark(scan.code(i))) stopped = is_stop(scan.code(i));
    switch (token.kind) {
      case TokenKind::Word:
      case TokenKind::Number:
        if (start) token.flags |= static_cast<uint8_t>(kTokenSentenceStart | (after_stop ? kTokenAfterStop : 0) | (item ? kTokenListItem : 0));
        start = after_stop = item = false;
        break;
      case TokenKind::LineBreak:
        if (token.flags & kTokenParagraphBreak) {
          start = true;
          after_stop = false;
          // A paragraph after one that did not end ("you can run", then a command on lines of its own) carries its sentence on.
          item = !stopped;
        }
        break;
      case TokenKind::Symbol:
        item |= start;   // "* item", "# heading", "> quote", "} return": what follows a symbol is not a sentence of prose
        break;
      case TokenKind::Punctuation:
        if ((token.code == '-') | (token.code == 0x2013) | (token.code == 0x2014)) item |= start;   // "- item", "-option"
        if (is_stop(token.code) && ends_sentence(scan, i)) {
          start = true;
          // "1. milk": the point of a list number begins an item, which need not be a sentence.
          const bool numbered = token.code == '.' && i > 0 && scan.is_wordlike(i - 1) && scan.tokens[i - 1].length <= 3 && begins_line(scan, i - 1);
          after_stop = !numbered;
          item = numbered;
        }
        break;
      default:
        break;
    }
  }
}

// --- capitalization

void check_sentence_start(Scan& scan, uint32_t i) {
  const Token& token = scan.tokens[i];
  const StringView written = scan.raw(i);
  if (!(token.flags & kTokenSentenceStart) || (token.flags & (kTokenHasDigit | kTokenListItem)) || !is_ascii_lower(written[0])) return;
  if (written == "i" || written.starts_with("i'")) return;   // (the pronoun has a rule of its own)
  // "iPhone", "eBay": the capital further in shows the small first letter is meant.
  for (char c : written)
    if (is_ascii_upper(c)) return;
  // A name of something technical ("example.com", "foo(bar)", "x=1"): a symbol, or a point or colon with no blank after it, follows.
  if (scan.is_kind(i + 1, TokenKind::Symbol)) return;
  const uint16_t next = scan.code(i + 1);
  if ((next == '.' || next == ':' || next == '(') && !scan.is_gap(i + 2)) return;
  if (next == ')' || (token.length == 1 && next == '.')) return;   // "a) first", "b. second": a list marker
  // Something stands right against it: "(see above)", 'update-rc.d', "$name". Only a blank or a double quote may come before.
  if (i > 0 && !scan.is_gap(i - 1) && scan.code(i - 1) != '"' && scan.code(i - 1) != 0x201C) return;
  Word folded;
  if (fold_word(written, &folded) != Fold::Ok || !scan.is_known(folded.view())) return;   // a program's name, a word of another language

  if (!(token.flags & kTokenAfterStop)) {
    // The first sentence of a paragraph: a heading, a list item or a search term is not a sentence. Only what has three words
    // and ends with a stop is taken for one.
    uint32_t words = 0, last = i;
    for (uint32_t j = i; j < scan.size(); ++j) {
      const Token& other = scan.tokens[j];
      if (j > i && (other.flags & kTokenSentenceStart)) break;
      if (other.kind == TokenKind::LineBreak && (other.flags & kTokenParagraphBreak)) break;
      words += other.kind == TokenKind::Word;
      if (other.kind != TokenKind::Space && other.kind != TokenKind::LineBreak && !is_closing_mark(scan.code(j))) last = j;
    }
    if (words < 3 || !is_stop(scan.code(last))) return;
  }
  Word fixed;
  if (!fixed.assign(written)) return;   // (a word too long to be one)
  capitalize(&fixed);
  scan.report(token.range(), Rule::SentenceStart, kMsgSentenceStart, fixed.view());
}

void check_pronoun_i(Scan& scan, uint32_t i, const Word& lower) {
  const StringView written = scan.raw(i);
  static constexpr StringView kForms[] = {"i", "i'm", "i'll", "i've", "i'd"};
  if (written[0] != 'i' || !in_list(lower.view(), kForms)) return;
  // Standing free: a blank or an opening quote before it, and a blank or a mark that can end a clause after it. That leaves out
  // "i.e.", "(i)", "i)" and the i of program code ("i++", "i < n").
  if (i > 0 && !scan.is_gap(i - 1) && !is_opening_mark(scan.code(i - 1))) return;
  const uint16_t after = scan.code(i + 1);
  const bool clause_mark = (after == ',') | (after == ';') | (after == '!') | (after == '?') | (after == '"') | (after == 0x201D);
  const bool final_point = after == '.' && scan.is_gap(i + 2) && !begins_line(scan, i);
  if (!scan.is_gap(i + 1) && !clause_mark && !final_point) return;
  // Not among symbols ("int i = 0", "i < n").
  uint32_t around = i + 1;
  while (scan.is_blank(around)) ++around;
  if (scan.is_kind(around, TokenKind::Symbol)) return;
  around = i;
  while (around > 0 && scan.is_blank(around - 1)) --around;
  if (around > 0 && scan.is_kind(around - 1, TokenKind::Symbol)) return;
  // Among words: a real word next to it on one side at least.
  const uint32_t before = scan.previous_word(i), next = scan.next_word(i);
  const bool word_before = before != kNone && scan.is_word(before) && scan.tokens[before].length >= 2;
  const bool word_next = next != kNone && scan.is_word(next) && scan.tokens[next].length >= 2;
  if (!word_before && !word_next) return;
  if (lower.size == 1 && word_before && word_next && scan.lower(before).view() == "for" && scan.lower(next).view() == "in") return;   // "for i in"
  Word fixed;
  if (!fixed.assign(written)) return;
  fixed.text[0] = 'I';
  scan.report(scan.tokens[i].range(), Rule::PronounI, kMsgPronounI, fixed.view());
}

// --- words

void check_repeated_word(Scan& scan, uint32_t i, const Word& lower) {
  const uint32_t next = scan.next_word(i);
  if (next == kNone || !scan.is_word(next) || lower.size == 0 || (scan.flags(i) & kTokenHasDigit)) return;
  if (scan.lower(next).view() != lower.view() || may_repeat(lower.view())) return;
  // A letter twice is a drawing or a formula ("v    v", "x x"), unless it is a word; so is a wide gap.
  if (lower.size == 1 && lower.view() != "a" && lower.view() != "i") return;
  if (scan.is_kind(i + 1, TokenKind::Space) && scan.tokens[i + 1].length > 2) return;
  // Part of a compound ("libtool libtool-bin"), a type and its variable ("Data data"), or a line of its own above the next
  // ("make" over "make install"): not a slip of the pen.
  if (scan.hyphenated_on(next) || (i > 0 && scan.code(i - 1) == '-')) return;
  if (scan.raw(i) != scan.raw(next) && !(scan.flags(i) & kTokenSentenceStart)) return;
  if (begins_line(scan, i) && scan.is_kind(i + 1, TokenKind::LineBreak)) return;
  if (scan.is_name(i) && scan.begins_with_capital(next)) return;   // "Walla Walla", "Sing Sing"
  scan.report(scan.span(i, next), Rule::RepeatedWord, kMsgRepeatedWord, scan.raw(i));
}

// "a" as a letter or a label rather than an article: a capital inside a sentence, a mark right against it, or a noun that takes
// a letter before it ("plan a").
bool article_is_letter(const Scan& scan, uint32_t i, const Word& lower) {
  if (lower.view() != "a") return false;
  if (scan.is_name(i)) return true;
  if (i > 0 && !scan.is_gap(i - 1) && !is_opening_mark(scan.code(i - 1))) return true;
  const uint32_t before = scan.previous_word(i);
  return before != kNone && scan.is_word(before) && is_label_noun(scan.lower(before).view());
}

void check_article(Scan& scan, uint32_t i, const Word& lower) {
  const bool is_an = lower.view() == "an";
  if (!is_an && lower.view() != "a") return;
  if (casing_of(scan.raw(i)) == Casing::Upper || (scan.begins_with_capital(i) && !(scan.flags(i) & kTokenSentenceStart))) return;
  if (!scan.is_blank(i + 1) || article_is_letter(scan, i, lower)) return;
  // What the article stands before, past an opening quote or bracket.
  uint32_t next = i + 1;
  while (next < scan.size() && next <= i + 3 && scan.is_blank(next)) ++next;
  if (scan.is_kind(next, TokenKind::Punctuation) && is_opening_mark(scan.code(next))) ++next;
  if (!scan.is_wordlike(next)) return;
  Word following;
  if (fold_word(scan.raw(next), &following) != Fold::Ok) return;
  Word following_lower = following;
  make_lower(&following_lower);
  if (in_list(following_lower.view(), kNotAfterArticle) || following_lower.view() == "a" || following_lower.view() == "an" || following_lower.view() == "the")
    return;
  const Sound sound = first_sound(following.view());
  if (sound != Sound::Vowel && sound != Sound::Consonant) return;
  // A word read as a word must be one the word list knows: "a udev rule" and "an ssh key" are for their writers to judge.
  const bool spelled_out = scan.is_kind(next, TokenKind::Number) || (scan.flags(next) & kTokenHasDigit) || casing_of(following.view()) == Casing::Upper ||
                           following.size == 1;
  if (!spelled_out && !scan.is_known(following.view())) return;
  const bool want_an = sound == Sound::Vowel;
  if (want_an == is_an) return;
  const Word fixed = matching_case(scan, i, want_an ? StringView("an") : StringView("a"));
  scan.report(scan.tokens[i].range(), Rule::IndefiniteArticle, want_an ? kMsgUseAn : kMsgUseA, fixed.view());
}

void check_double_article(Scan& scan, uint32_t i, const Word& lower) {
  static constexpr StringView kArticles[] = {"a", "an", "the"};
  if (!in_list(lower.view(), kArticles) || article_is_letter(scan, i, lower)) return;
  const uint32_t next = scan.next_word(i);
  if (next == kNone || !scan.is_word(next) || scan.begins_with_capital(next)) return;
  const Word second = scan.lower(next);
  if (!in_list(second.view(), kArticles) || second.view() == lower.view()) return;
  const Word second_cased = matching_case(scan, i, second.view());
  const StringView choices[2] = {scan.raw(i), second_cased.view()};
  scan.report(scan.span(i, next), Rule::DoubleArticle, kMsgDoubleArticle, ArrayView<const StringView>(choices));
}

void check_modal_of(Scan& scan, uint32_t i, const Word& lower) {
  if (!in_list(lower.view(), kModalsBeforeOf)) return;
  uint32_t next = scan.next_word(i);
  if (next != kNone && scan.lower(next).view() == "not") next = scan.next_word(next);
  if (next == kNone || scan.lower(next).view() != "of" || scan.begins_with_capital(next)) return;
  const uint32_t after = scan.next_word(next);
  if (after != kNone && scan.lower(after).view() == "course") return;   // "I could of course go"
  scan.report(scan.tokens[next].range(), Rule::ModalOf, kMsgModalOf, "have");
}

void check_confused(Scan& scan, uint32_t i, const Word& lower) {
  // "better then me"
  if (takes_than(lower.view())) {
    const uint32_t then = scan.next_word(i);
    const uint32_t after = then == kNone ? kNone : scan.next_word(then);
    const uint32_t before = scan.previous_word(i);
    const bool pronoun_other = lower.view() == "other" && before != kNone && in_list(scan.lower(before).view(), kBeforeOther);
    if (then != kNone && after != kNone && !pronoun_other && scan.raw(then) == "then" &&
        (scan.is_kind(after, TokenKind::Number) || in_list(scan.lower(after).view(), kAfterThan))) {
      scan.report(scan.tokens[then].range(), Rule::ConfusedWords, kMsgConfused, "than");
    }
  }
  // "is to much"
  if (lower.view() == "to" && !scan.begins_with_capital(i)) {
    const uint32_t before = scan.previous_word(i), next = scan.next_word(i);
    if (before != kNone && next != kNone && is_be_form(scan.lower(before).view()) && takes_too(scan.lower(next).view()) && !scan.hyphenated_on(next))
      scan.report(scan.tokens[i].range(), Rule::ConfusedWords, kMsgConfused, "too");
  }
  for (const Phrase& phrase : confused_phrases()) {
    StringView rest = phrase.wrong, part;
    if (!rest.next_token(' ', &part) || part != lower.view()) continue;
    uint32_t last = i;
    bool matched = true;
    while (matched && rest.next_token(' ', &part)) {
      last = scan.next_phrase_word(last);
      matched = last != kNone && scan.lower(last).view() == part;
    }
    if (!matched || scan.hyphenated_on(last)) continue;
    // "bring your A game": a capital letter standing alone is a label.
    if (last != i && scan.tokens[last].length == 1 && scan.begins_with_capital(last)) continue;
    const uint32_t before = scan.previous_word(i), after = scan.next_word(last);
    bool applies = true;
    switch (phrase.when) {
      case When::Always: break;
      case When::BeforeWord: applies = after != kNone && scan.is_word(after); break;
      case When::NotBeforeWord: applies = after == kNone; break;
      case When::AfterBe: applies = before != kNone && is_be_form(scan.lower(before).view()); break;
      case When::AfterClauseSubject:
        applies = before != kNone && is_subject_pronoun(scan.lower(before).view()) && scan.at_clause_start(before);
        break;
    }
    if (!applies) continue;
    const Word right = matching_case(scan, i, phrase.right), alternative = matching_case(scan, i, phrase.alternative);
    const StringView choices[2] = {right.view(), alternative.view()};
    scan.report(scan.span(i, last), Rule::ConfusedWords, kMsgConfused, ArrayView<const StringView>(choices).first(phrase.alternative.empty() ? 1 : 2));
    return;
  }
}

void check_agreement(Scan& scan, uint32_t i, const Word& lower) {
  const Person person = person_of(lower.view());
  if (person == Person::None) return;
  const uint32_t verb = scan.next_word(i);
  if (verb == kNone || !scan.is_word(verb) || scan.is_name(verb)) return;
  const Word verb_lower = scan.lower(verb);
  const StringView right = agreeing_verb(person, verb_lower.view());
  if (right.empty()) return;

  const uint32_t before = scan.previous_word(i);
  const Word before_lower = before == kNone ? Word() : scan.lower(before);
  // "you and I are", "neither he nor they are": the subject is the pair.
  if (before_lower.view() == "and" || before_lower.view() == "or" || before_lower.view() == "nor") return;
  // "you", "it", "these" and "those" are objects as often as subjects ("the gift we gave you was nice", "one of these is broken").
  const bool object_too = person == Person::You || person == Person::Demonstrative || lower.view() == "it";
  if (object_too && !scan.at_clause_start(i)) return;
  if (person == Person::I) {
    // The numeral: "World War I is", "type I is".
    if (scan.raw(i) != "I") return;
    if (before != kNone && (scan.is_name(before) || scan.is_kind(before, TokenKind::Number) || in_list(before_lower.view(), kNumeralNouns))) return;
  }
  if (person == Person::ThirdSingular && (verb_lower.view() == "have" || verb_lower.view() == "do" || verb_lower.view() == "don't" || verb_lower.view() == "haven't")) {
    // "does he have", "let it do", "I insist that she have": look back through the clause for what asks for the base form.
    uint32_t at = i;
    for (uint32_t steps = 0; steps < 6 && !(scan.flags(at) & kTokenSentenceStart); ++steps) {
      at = scan.previous_word(at);
      if (at == kNone) break;
      if (in_list(scan.lower(at).view(), kBaseFormTriggers)) return;
    }
  }
  const Word fixed = matching_case(scan, verb, right);
  scan.report(scan.tokens[verb].range(), Rule::SubjectVerbAgreement, kMsgAgreement, fixed.view());
}

// The verb an auxiliary at i governs: the next word, past one adverb ("could never went"); kNone if there is none.
uint32_t governed_verb(const Scan& scan, uint32_t i) {
  uint32_t next = scan.next_word(i);
  if (next != kNone && is_mid_adverb(scan.lower(next).view())) next = scan.next_word(next);
  if (next == kNone || !scan.is_word(next) || scan.is_name(next) || scan.hyphenated_on(next)) return kNone;
  return next;
}

void check_base_form(Scan& scan, uint32_t i, const Word& lower) {
  const uint32_t before = scan.previous_word(i);
  const Word before_lower = before == kNone ? Word() : scan.lower(before);
  bool after_do = false;
  uint32_t auxiliary = i;
  if (is_modal(lower.view())) {
    // always an auxiliary
  } else if (is_ambiguous_modal(lower.view())) {
    // "a can", "his will", "in May": an auxiliary for certain only right after a subject pronoun.
    if (!is_subject_pronoun(before_lower.view()) || scan.is_name(i)) return;
  } else if (is_negated_do(lower.view())) {
    after_do = true;
  } else if (is_do_form(lower.view())) {
    // "did not went"; a bare "did" is too often the main verb ("everything I did made her angry").
    // A question shows it too: "Did you went?"
    auxiliary = scan.next_word(i);
    if (auxiliary == kNone) return;
    const Word second = scan.lower(auxiliary);
    const bool question = (scan.tokens[i].flags & kTokenSentenceStart) && is_subject_pronoun(second.view());
    if (second.view() != "not" && !question) return;
    after_do = true;
  } else {
    return;
  }
  // "those who didn't went home": the verb belongs to the main clause.
  if (after_do && (before_lower.view() == "who" || before_lower.view() == "that" || before_lower.view() == "which")) return;
  const uint32_t verb = governed_verb(scan, auxiliary);
  if (verb == kNone) return;
  const Word verb_lower = scan.lower(verb);
  const StringView word = verb_lower.view();

  const StringView plain = auxiliary_base(word);
  if (!plain.empty() && !(after_do && plain == "be")) {
    scan.report(scan.tokens[verb].range(), Rule::BaseVerbForm, kMsgBaseForm, matching_case(scan, verb, plain).view());
    return;
  }
  const uint8_t excluded = after_do ? kNotAfterDo : kNotAfterModal;
  if (const IrregularVerb* past = verb_with_past(word); past && !(past->flags & excluded)) {
    scan.report(scan.tokens[verb].range(), Rule::BaseVerbForm, kMsgBaseForm, matching_case(scan, verb, past->base).view());
    return;
  }
  if (const IrregularVerb* participle = verb_with_participle(word); participle && !(participle->flags & excluded)) {
    // "could gone" lost its "have" as often as it mistook the form.
    Word with_have;
    const bool fits = with_have.assign("have ") && with_have.append(word);
    const Word base = matching_case(scan, verb, participle->base);
    const StringView choices[2] = {base.view(), with_have.view()};
    scan.report(scan.tokens[verb].range(), Rule::BaseVerbForm, kMsgBaseForm, ArrayView<const StringView>(choices).first(!after_do && fits ? 2 : 1));
  }
}

void check_participle(Scan& scan, uint32_t i, const Word& lower) {
  if (!is_have_form(lower.view())) return;
  // "the money I had went to rent": a relative clause ends at "had". A pronoun subject shows it by not beginning a clause.
  const uint32_t before = scan.previous_word(i);
  if (before != kNone && is_subject_pronoun(scan.lower(before).view()) && !scan.at_clause_start(before)) return;
  const uint32_t verb = governed_verb(scan, i);
  if (verb == kNone) return;
  const IrregularVerb* past = verb_with_past(scan.lower(verb).view());
  if (!past || past->past == past->participle || (past->flags & kNotAfterHave)) return;
  scan.report(scan.tokens[verb].range(), Rule::PastParticiple, kMsgParticiple, matching_case(scan, verb, past->participle).view());
}

void check_comparative(Scan& scan, uint32_t i, const Word& lower) {
  const bool more = lower.view() == "more", most = lower.view() == "most";
  if (!more && !most) return;
  const uint32_t next = scan.next_word(i);
  if (next == kNone || !scan.is_word(next)) return;
  const Word following = scan.lower(next);
  bool doubled = more ? is_plain_comparative(following.view()) : is_plain_superlative(following.view());
  if (more && !doubled && is_measure_comparative(following.view())) {
    // "more faster than", "it is more faster.": with a noun behind it "more" counts the nouns ("more smaller files").
    const uint32_t after = scan.next_word(next);
    doubled = after == kNone || !scan.is_word(after) || scan.lower(after).view() == "than" || !scan.is_gap(next + 1);
  }
  if (!doubled) return;
  scan.report(scan.span(i, next), Rule::DoubleComparative, kMsgComparative, matching_case(scan, i, following.view()).view());
}

void check_apostrophe(Scan& scan, uint32_t i, const Word& lower) {
  // "cant" and "wont" are words, so the spelling checker passes them; after a subject pronoun and before a word they are "can't" and "won't".
  const bool cant = lower.view() == "cant";
  if (!cant && lower.view() != "wont") return;
  const uint32_t before = scan.previous_word(i), next = scan.next_word(i);
  if (before == kNone || next == kNone || !scan.is_word(next) || !is_subject_pronoun(scan.lower(before).view())) return;
  scan.report(scan.tokens[i].range(), Rule::MissingApostrophe, kMsgApostrophe, matching_case(scan, i, cant ? StringView("can't") : StringView("won't")).view());
}

// --- punctuation

void check_space(Scan& scan, uint32_t i) {
  const Token& token = scan.tokens[i];
  // Two or three plain spaces between things on one line: not an indent, not a column of a table, not the end of a line.
  if (token.length < 2 || token.length > 3 || i == 0 || i + 1 >= scan.size()) return;
  for (char c : scan.raw(i))
    if (c != ' ') return;
  // Between two words of prose: after a stop two spaces are a typist's habit, and around symbols they are layout.
  if (!scan.is_word(i - 1) || !scan.is_word(i + 1) || ((scan.flags(i - 1) | scan.flags(i + 1)) & kTokenHasDigit)) return;
  if (i >= 2 && scan.is_kind(i - 2, TokenKind::Symbol)) return;
  if (scan.is_kind(i + 2, TokenKind::Symbol)) return;
  // A line with several wide gaps is a table or a drawing.
  uint32_t first = i, last = i;
  while (first > 0 && !scan.is_kind(first - 1, TokenKind::LineBreak)) --first;
  while (last + 1 < scan.size() && !scan.is_kind(last + 1, TokenKind::LineBreak)) ++last;
  uint32_t wide = 0;
  for (uint32_t j = first + 1; j < last; ++j) wide += scan.is_kind(j, TokenKind::Space) && scan.tokens[j].length >= 2;
  if (wide != 1) return;
  scan.report(token.range(), Rule::RepeatedSpace, kMsgRepeatedSpace, " ");
}

void check_mark(Scan& scan, uint32_t i) {
  const uint16_t mark = scan.code(i);
  const bool stop = is_stop(mark);
  const bool pause = (mark == ',') | (mark == ';');

  if (scan.on(Rule::SpaceBeforePunctuation) && (stop || pause || mark == ':') && i >= 2 && scan.is_kind(i - 1, TokenKind::Space)) {
    // "word ," - but not " .NET", " :)", " ..." or a mark that begins something of its own.
    const bool after_text = scan.is_word(i - 2);
    bool ends_there = scan.is_gap(i + 1) || (mark != ':' && mark != ';' && is_closing_mark(scan.code(i + 1)));
    // "and ! operators" names the mark; "Hello !" ends with it: a capital or nothing follows.
    const uint32_t following = scan.next_word(i);
    if ((mark == '!') | (mark == '?')) ends_there = ends_there && (following == kNone || scan.begins_with_capital(following));
    // "cmake . -DOPTION" names the current folder: after a point comes a new sentence or nothing.
    uint32_t behind = i + 1;
    while (scan.is_blank(behind)) ++behind;
    if (mark == '.') ends_there = ends_there && (scan.is_gap(behind) || (following != kNone && scan.begins_with_capital(following)));
    // (one plain space: tabs and runs are layout)
    if (after_text && ends_there && scan.raw(i - 1) == " ")
      scan.report(scan.tokens[i - 1].range(), Rule::SpaceBeforePunctuation, kMsgSpaceBefore, "");
  }

  if (scan.on(Rule::MissingSpace) && i >= 1 && scan.is_word(i - 1) && scan.is_word(i + 1) && !((scan.flags(i - 1) | scan.flags(i + 1)) & kTokenHasDigit)) {
    const StringView before = scan.raw(i - 1), after = scan.raw(i + 1);
    bool missing = false;
    if (pause) {
      // "one,two" standing free - not "{none,always,auto}", "a=1;b=2" or "&amp;text".
      const bool free_before = i < 2 || scan.is_gap(i - 2);
      const bool free_after = scan.is_gap(i + 2) || is_stop(scan.code(i + 2));
      missing = free_before && free_after && before.size() >= 2 && after.size() >= 2;
    } else if (stop) {
      // "the end.Then we" - a small word, a stop, a capitalized word, with blanks around: not "example.com" or "object.Method()".
      missing = before.size() >= 2 && after.size() >= 2 && casing_of(before) == Casing::Lower && casing_of(after) == Casing::Capitalized &&
                (i < 2 || scan.is_gap(i - 2)) && (scan.is_gap(i + 2) || scan.code(i + 2) == ',' || is_stop(scan.code(i + 2)));
    }
    if (missing) {
      const char fixed[2] = {static_cast<char>(mark), ' '};
      scan.report(scan.tokens[i].range(), Rule::MissingSpace, kMsgMissingSpace, StringView(fixed, 2));
    }
  }

  if (scan.on(Rule::RepeatedPunctuation) && i + 1 < scan.size() && scan.code(i + 1) == mark) {
    if (mark == ',' && (i == 0 || scan.code(i - 1) != ',')) {
      uint32_t last = i + 1;
      while (scan.code(last + 1) == ',') ++last;
      scan.report(scan.span(i, last), Rule::RepeatedPunctuation, kMsgRepeatedMark, ",");
    } else if (mark == '.' && i >= 1 && scan.is_word(i - 1) && !(scan.flags(i - 1) & kTokenHasDigit) && scan.code(i + 2) != '.' && scan.is_gap(i + 2)) {
      // Two points: one too many, or one too few for an ellipsis.
      static constexpr StringView kChoices[] = {".", "..."};
      scan.report(scan.span(i, i + 1), Rule::RepeatedPunctuation, kMsgRepeatedMark, ArrayView<const StringView>(kChoices));
    }
  }
}

// Round and square brackets that open and do not close, or close and never opened, within a paragraph. (Braces are left to the
// compilers.)
Status check_brackets(Scan& scan, allocators::IAllocator& allocator) {
  List<uint32_t> open(allocator), unpaired(allocator);
  bool code_like = false;   // the paragraph holds program text or markup: its brackets follow other rules
  bool failed = false;
  uint32_t smiles = 0;      // ":)" seen in the paragraph: each may be the face and the closing parenthesis at once
  const auto end_paragraph = [&] {
    for (uint64_t at = open.count(); at > 0; --at) {
      const uint32_t i = open[at - 1];
      if (smiles != 0 && scan.code(i) == '(') {
        --smiles;   // "(bad choice :-)"
        continue;
      }
      failed |= !unpaired.push_back(i);
    }
    smiles = 0;
    if (!code_like) {
      for (uint32_t i : unpaired) scan.report(scan.tokens[i].range(), Rule::UnpairedBracket, kMsgBracket, ArrayView<const StringView>());
    }
    open.clear();
    unpaired.clear();
    code_like = false;
  };
  for (uint32_t i = 0; i < scan.size(); ++i) {
    const Token& token = scan.tokens[i];
    if (token.kind == TokenKind::LineBreak && (token.flags & kTokenParagraphBreak)) end_paragraph();
    const uint16_t mark = scan.code(i);
    code_like |= (mark == '{') | (mark == '}') | (mark == '=') | (mark == '<') | (mark == '>') | (mark == '|') | (mark == '\\') | (mark == '`') | (mark == '$');
    const bool opens = (mark == '(') | (mark == '['), closes = (mark == ')') | (mark == ']');
    if (!opens && !closes) continue;
    // ":)", ";-(": a face, when it stands free.
    const uint16_t before = i > 0 ? scan.code(i - 1) : uint16_t{0};
    const uint32_t eyes_at = before == '-' && i > 1 ? i - 2 : i - 1;
    const uint16_t eyes = i > 0 ? scan.code(eyes_at) : uint16_t{0};
    if (((eyes == ':') | (eyes == ';')) && (eyes_at == 0 || scan.is_gap(eyes_at - 1)) && (mark == '(' || mark == ')')) {
      smiles += mark == ')';
      continue;
    }
    if (opens) {
      if (!open.push_back(i)) [[unlikely]] return Status::OutOfMemory;
      continue;
    }
    // The nearest opener of this kind closes; what was opened inside it and not closed has no partner.
    const uint16_t opener = mark == ')' ? '(' : '[';
    uint64_t match = open.count();
    while (match > 0 && scan.code(open[match - 1]) != opener) --match;
    if (match > 0) {
      while (open.count() > match) {
        failed |= !unpaired.push_back(open[open.count() - 1]);
        (void)open.remove_at(open.count() - 1);
      }
      (void)open.remove_at(match - 1);
      continue;
    }
    // "1)", "a)", "ii)": a list marker.
    if (mark == ')' && i > 0 && scan.is_wordlike(i - 1) && scan.tokens[i - 1].length <= 3 && (i == 1 || scan.is_gap(i - 2))) continue;
    failed |= !unpaired.push_back(i);
  }
  end_paragraph();
  return failed ? Status::OutOfMemory : Status::Ok;
}

}  // namespace

bool EnglishGrammarChecker::has_rule(Rule rule) const { return rule_kind(rule) != IssueKind::Spelling && rule != Rule::Count; }

Status EnglishGrammarChecker::check(StringView text, const GrammarOptions& options, IssueList* issues) const {
  List<Token> tokens(allocator_);
  const Status cut = tokenize(text, &tokens);
  if (cut != Status::Ok) [[unlikely]] return cut;
  Scan scan{text, tokens.view(), options.rules, issues, words_};
  mark_sentences(scan);

  for (uint32_t i = 0; i < scan.size(); ++i) {
    switch (scan.tokens[i].kind) {
      case TokenKind::Word: {
        if (scan.on(Rule::SentenceStart)) check_sentence_start(scan, i);
        const Word lower = scan.lower(i);
        if (lower.size == 0) break;   // not a word of Latin letters: not English
        if (scan.on(Rule::PronounI)) check_pronoun_i(scan, i, lower);
        if (scan.on(Rule::RepeatedWord)) check_repeated_word(scan, i, lower);
        if (scan.on(Rule::IndefiniteArticle)) check_article(scan, i, lower);
        if (scan.on(Rule::DoubleArticle)) check_double_article(scan, i, lower);
        if (scan.on(Rule::ModalOf)) check_modal_of(scan, i, lower);
        if (scan.on(Rule::ConfusedWords)) check_confused(scan, i, lower);
        if (scan.on(Rule::SubjectVerbAgreement)) check_agreement(scan, i, lower);
        if (scan.on(Rule::BaseVerbForm)) check_base_form(scan, i, lower);
        if (scan.on(Rule::PastParticiple)) check_participle(scan, i, lower);
        if (scan.on(Rule::DoubleComparative)) check_comparative(scan, i, lower);
        if (scan.on(Rule::MissingApostrophe)) check_apostrophe(scan, i, lower);
        break;
      }
      case TokenKind::Space:
        if (scan.on(Rule::RepeatedSpace)) check_space(scan, i);
        break;
      case TokenKind::Punctuation:
        check_mark(scan, i);
        break;
      default:
        break;
    }
    if (scan.failed) [[unlikely]] return Status::OutOfMemory;
  }
  if (scan.on(Rule::UnpairedBracket)) {
    const Status brackets = check_brackets(scan, allocator_);
    if (brackets != Status::Ok) [[unlikely]] return brackets;
  }
  return scan.failed ? Status::OutOfMemory : Status::Ok;
}

}  // namespace proofing::english
