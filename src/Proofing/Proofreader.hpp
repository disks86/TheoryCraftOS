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

// Spelling and grammar checking of one language behind one object: what a text control, an editor or the browser asks to proofread
// its text (docs/Proofing.md). Get the system's from the proofing service (Proofing/ProofingService.hpp):
//
//   const proofing::Proofreader* proofreader = proofing::service()->proofreader("en-US");
//   proofing::IssueList issues(allocator);
//   if (proofreader && proofreader->check(paragraph, proofing::ProofOptions(), &issues) == proofing::Status::Ok)
//     for (const proofing::Issue& issue : issues) underline(issue.range, issue.kind);
//
// Every method is safe to call from several threads at once.
#pragma once
#include "Proofing/IGrammarChecker.hpp"
#include "Proofing/ISpellChecker.hpp"

namespace proofing {

struct ProofOptions {
  bool spelling = true;
  bool grammar = true;
  SpellOptions spell;
  GrammarOptions rules;
};

class Proofreader {
 public:
  // (both must outlive the proofreader, and be checkers of one language)
  Proofreader(const ISpellChecker& speller, const IGrammarChecker& grammar) : speller_(speller), grammar_(grammar) {}

  StringView language() const { return speller_.language(); }
  const ISpellChecker& speller() const { return speller_; }
  const IGrammarChecker& grammar() const { return grammar_; }

  // Replaces `issues` with what is wrong with `text` (UTF-8), in the order of the text. A rule that is off in options.rules is not
  // run (Rule::UnknownWord and Rule::OrdinalSuffix turn the two spelling rules off). On failure `issues` is empty.
  [[nodiscard]] Status check(StringView text, const ProofOptions& options, IssueList* issues) const;

  // The replacements for one misspelled word (ISpellChecker::suggest).
  [[nodiscard]] Status suggest(StringView word, uint32_t maximum, WordList* out) const { return speller_.suggest(word, maximum, out); }

 private:
  const ISpellChecker& speller_;
  const IGrammarChecker& grammar_;
};

// Whether a BCP 47 language tag names `language` or a wider or narrower form of it: "en-US" is matched by "en-US", "en_us" and
// "en" (the language without a region), but not by "en-GB" or "de".
bool language_matches(StringView language, StringView tag);

}  // namespace proofing
