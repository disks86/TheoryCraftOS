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

// What the proofing library (spelling and grammar checking, see docs/Proofing.md) hands back: the issues found in a text, each a range
// of the text, the rule that found it, a message for the user and the replacements that would fix it.
//
// Text is UTF-8. Positions are byte offsets into the text that was checked, so a caller that keeps its text in another form (UTF-16,
// code points) converts them once.
#pragma once
#include <stdint.h>
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/String.hpp"
#include "Utility/StringView.hpp"

namespace proofing {

enum class Status : uint8_t {
  Ok,
  OutOfMemory,
  TooLong,          // the text is longer than kMaxTextBytes, or a word longer than a dictionary word can be
  InvalidArgument,  // e.g. a word with a blank in it handed to a dictionary
  NotFound,
  InvalidData,      // a word list that is damaged
};

// The longest text one call checks: positions are 32-bit. An editor checks a paragraph at a time anyway.
inline constexpr uint64_t kMaxTextBytes = uint64_t{1} << 30;

// A piece of the checked text, in bytes.
struct TextRange {
  uint32_t start = 0;
  uint32_t length = 0;
  constexpr uint32_t end() const { return start + length; }
  constexpr bool operator==(const TextRange&) const = default;
};

// What kind of mistake it is: an editor draws each with its own underline.
enum class IssueKind : uint8_t {
  Spelling,
  Grammar,
  Punctuation,
  Capitalization,
};

// The rule that found an issue. The values are stable: an application stores the rules its user turned off by rule_name().
enum class Rule : uint8_t {
  // Spelling
  UnknownWord,            // not in the dictionary
  OrdinalSuffix,          // "3th"
  // Punctuation
  RepeatedSpace,          // two spaces between words
  SpaceBeforePunctuation, // "word ,"
  MissingSpace,           // "word,word"
  RepeatedPunctuation,    // ",,"
  UnpairedBracket,        // "(" without ")"
  // Capitalization
  SentenceStart,          // a sentence that begins with a small letter
  PronounI,               // "i think"
  // Grammar
  RepeatedWord,           // "the the"
  IndefiniteArticle,      // "a apple", "an car"
  DoubleArticle,          // "a the"
  ModalOf,                // "could of"
  ConfusedWords,          // "your welcome", "their is", "more then"
  SubjectVerbAgreement,   // "he don't", "they was"
  BaseVerbForm,           // "could went", "didn't saw"
  PastParticiple,         // "have went"
  DoubleComparative,      // "more better"
  MissingApostrophe,      // "I cant"
  Count,
};
inline constexpr uint32_t kRuleCount = static_cast<uint32_t>(Rule::Count);

// The name a rule is stored under ("repeated-word"); empty for a value that is not a rule.
StringView rule_name(Rule rule);
// The rule of that name. False if there is none.
[[nodiscard]] bool rule_from_name(StringView name, Rule* out);
IssueKind rule_kind(Rule rule);

// A set of rules (those that are on).
class RuleSet {
 public:
  constexpr RuleSet() = default;
  static constexpr RuleSet all() { return RuleSet((uint32_t{1} << kRuleCount) - 1); }
  static constexpr RuleSet none() { return RuleSet(0); }
  constexpr bool has(Rule rule) const { return (bits_ >> static_cast<uint32_t>(rule)) & 1; }
  constexpr void set(Rule rule, bool on) {
    const uint32_t bit = uint32_t{1} << static_cast<uint32_t>(rule);
    bits_ = on ? (bits_ | bit) : (bits_ & ~bit);
  }
  constexpr uint32_t bits() const { return bits_; }
  constexpr bool operator==(const RuleSet&) const = default;

 private:
  explicit constexpr RuleSet(uint32_t bits) : bits_(bits) {}
  uint32_t bits_ = (uint32_t{1} << kRuleCount) - 1;
};
static_assert(kRuleCount <= 31);

// Words, each a view into text the list owns: the suggestions for a misspelled word, the replacements of an issue.
class WordList {
 public:
  explicit WordList(allocators::IAllocator& allocator) : spans_(allocator), text_(allocator) {}

  uint32_t count() const { return static_cast<uint32_t>(spans_.count()); }
  bool empty() const { return spans_.count() == 0; }
  // (valid until the list changes)
  StringView operator[](uint32_t index) const {
    const TextRange span = spans_[index];
    return text_.view().substr(span.start, span.length);
  }
  bool contains(StringView word) const {
    for (uint32_t i = 0; i < count(); ++i)
      if ((*this)[i] == word) return true;
    return false;
  }
  [[nodiscard]] bool add(StringView word) {
    if (word.size() > kMaxTextBytes || text_.size() > kMaxTextBytes - word.size()) [[unlikely]] return false;
    const TextRange span{static_cast<uint32_t>(text_.size()), static_cast<uint32_t>(word.size())};
    if (!text_.append(word)) [[unlikely]] return false;
    if (!spans_.push_back(span)) [[unlikely]] {
      text_.truncate(span.start);
      return false;
    }
    return true;
  }
  void clear() {
    spans_.clear();
    text_.clear();
  }
  // Drops the words from `count` on.
  void truncate(uint32_t count) {
    if (count >= this->count()) return;
    text_.truncate(spans_[count].start);
    while (spans_.count() > count) (void)spans_.remove_at(spans_.count() - 1);
  }

 private:
  List<TextRange> spans_;
  String text_;
};

// One mistake. `message` is text of the library itself (it lives as long as the system does).
struct Issue {
  TextRange range;                  // what is wrong, and what a replacement replaces
  IssueKind kind = IssueKind::Spelling;
  Rule rule = Rule::UnknownWord;
  uint16_t replacement_count = 0;
  uint32_t first_replacement = 0;   // (index into the list's replacements: use IssueList::replacement)
  StringView message;
};

// The issues of one text, in the order they were found until sort() puts them in the order of the text.
class IssueList {
 public:
  explicit IssueList(allocators::IAllocator& allocator) : issues_(allocator), replacements_(allocator) {}

  uint32_t count() const { return static_cast<uint32_t>(issues_.count()); }
  bool empty() const { return issues_.count() == 0; }
  const Issue& operator[](uint32_t index) const { return issues_[index]; }
  ArrayView<const Issue> view() const { return issues_.view(); }
  const Issue* begin() const { return view().begin(); }
  const Issue* end() const { return view().end(); }

  // The index-th replacement of an issue of this list: the text to put in place of issue.range (empty: delete it).
  StringView replacement(const Issue& issue, uint32_t index) const {
    return index < issue.replacement_count ? replacements_[issue.first_replacement + index] : StringView();
  }

  // Adds an issue with its replacements (copied). False if memory ran out: the list is as it was.
  [[nodiscard]] bool add(TextRange range, Rule rule, StringView message, ArrayView<const StringView> replacements = ArrayView<const StringView>());
  [[nodiscard]] bool add(TextRange range, Rule rule, StringView message, StringView replacement) {
    return add(range, rule, message, ArrayView<const StringView>(&replacement, 1));
  }
  // Adds one more replacement to the issue added last.
  [[nodiscard]] bool add_replacement(StringView replacement);

  void clear() {
    issues_.clear();
    replacements_.clear();
  }
  // Drops the issues of rules that are not in `rules`.
  void keep_rules(RuleSet rules);
  // Orders the issues by where they start (then by length, then by rule).
  void sort();
  // After sort(): drops an unknown-word issue where another rule reports the very same range ("i'm" is the pronoun rule's to explain).
  void drop_shadowed_spelling();

 private:
  List<Issue> issues_;
  WordList replacements_;
};

}  // namespace proofing
