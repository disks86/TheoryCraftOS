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

// What the English grammar checker knows about words: the closed classes (pronouns, auxiliaries, conjunctions), the irregular verbs,
// which sound a word begins with, and the expressions people get wrong. All of it is tables; the rules that use them are in
// EnglishGrammarChecker.cpp.
//
// Every function takes a word in small ASCII letters with straight apostrophes (fold_word, then make_lower) unless it says otherwise.
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"
#include "Utility/StringView.hpp"

namespace proofing::english {

// --- pronouns and the verb forms that go with them

enum class Person : uint8_t {
  None,
  I,              // I
  You,            // you
  ThirdSingular,  // he, she, it
  Plural,         // we, they
  Demonstrative,  // these, those
};
Person person_of(StringView word);
// I, you, he, she, it, we, they.
inline bool is_subject_pronoun(StringView word) {
  const Person person = person_of(word);
  return person != Person::None && person != Person::Demonstrative;
}
// The form of be, have or do that goes with `subject` when `verb` is a form that does not ("he" + "don't" gives "doesn't"); empty
// when `verb` is fine or is no such verb.
StringView agreeing_verb(Person subject, StringView verb);

// --- word classes

// A word that begins a clause, so that what follows it is the clause's subject: and, but, if, when, because, ...
bool is_clause_opener(StringView word);
// An abbreviation written with a point that does not end a sentence: mr, dr, etc, vs, ...
bool is_abbreviation(StringView word);
// An adverb that may stand between an auxiliary and its verb: not, never, always, just, ...
bool is_mid_adverb(StringView word);
// could, would, should, must, shall, can't, won't, I'll, ...: always an auxiliary.
bool is_modal(StringView word);
// can, will, may, might: an auxiliary, but also a noun or a name ("a can", "his will", "in May").
bool is_ambiguous_modal(StringView word);
// have, has, had, having, haven't, I've, could've, ...
bool is_have_form(StringView word);
// don't, doesn't, didn't.
bool is_negated_do(StringView word);
// do, does, did.
bool is_do_form(StringView word);
// is, are, was, were, be, been, am, it's, that's, ... and "way" and "far", which take "too" the same way ("way too much").
bool is_be_form(StringView word);
// A word before which "a" is a letter or a label, not an article: "vitamin a", "plan a".
bool is_label_noun(StringView word);

// --- verbs

inline constexpr uint8_t kNotAfterModal = 1 << 0;   // the past form is a word that may follow a modal ("can saw", "will left-align")
inline constexpr uint8_t kNotAfterDo = 1 << 1;      // ... or "didn't"
inline constexpr uint8_t kNotAfterHave = 1 << 2;    // the past form is accepted after "have", or is a noun there ("has rose petals")

struct IrregularVerb {
  StringView base, past, participle;
  uint8_t flags = 0;
};
// The verb whose simple past is `word` and differs from its base form ("went"); nullptr if there is none.
const IrregularVerb* verb_with_past(StringView word);
// The verb whose past participle is `word` and differs from both its base form and its simple past ("gone").
const IrregularVerb* verb_with_participle(StringView word);
// The base form of an auxiliary's inflected form ("is" gives "be", "has" gives "have", "goes" gives "go"); empty for other words.
StringView auxiliary_base(StringView word);

// better, worse, easier, ...: comparatives that "more" is wrongly put before; best, worst, easiest, ... for "most".
bool is_plain_comparative(StringView word);
bool is_plain_superlative(StringView word);
// "bigger", "faster": after "more" a slip only where no noun follows ("more faster than", not "more smaller files").
bool is_measure_comparative(StringView word);
// more, less, better, rather, other, ...: words after which "then" should be "than" when a word follows.
bool takes_than(StringView word);
// much, many, late, ...: words before which "to" should be "too" after a form of be.
bool takes_too(StringView word);
// Pairs of the same word that are not a slip: "had had", "that that", "bye bye".
bool may_repeat(StringView word);

// --- sounds

enum class Sound : uint8_t {
  Unknown,    // cannot tell (an acronym that may be read as a word, a number such as 1800)
  Vowel,      // "an"
  Consonant,  // "a"
  Either,     // both are accepted ("a historic", "an historic")
};
// The sound `word` begins with when read aloud. `word` is as written (capitals kept, digits allowed): capitals tell an initialism,
// which is read letter by letter, from a word.
Sound first_sound(StringView word);

// --- expressions

enum class When : uint8_t {
  Always,
  BeforeWord,          // only when a word follows
  NotBeforeWord,       // only at the end of a clause
  AfterBe,             // only after a form of be
  AfterClauseSubject,  // only after a subject pronoun that begins a clause
};
struct Phrase {
  StringView wrong;        // words in small letters with one space between
  StringView right;
  StringView alternative = {};  // a second replacement, or empty
  When when = When::Always;
};
ArrayView<const Phrase> confused_phrases();

}  // namespace proofing::english
