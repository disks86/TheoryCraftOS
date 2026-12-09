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

// The US English spelling checker: the built-in word list (EnglishUsWords), the user's dictionary, and the rules of how English words
// may be written (capitals, possessives, ordinal numbers, hyphenated prefixes).
#pragma once
#include "Proofing/ISpellChecker.hpp"
#include "Proofing/TextScanner.hpp"
#include "Proofing/WordGraph.hpp"

namespace proofing::english {

class EnglishSpellChecker final : public ISpellChecker {
 public:
  // `words` is the word list (opened; it must outlive the checker), `user` the user's dictionary if there is one. `allocator` is for
  // the working memory of a call.
  EnglishSpellChecker(allocators::IAllocator& allocator, const WordGraph& words, const UserDictionary* user = nullptr)
      : allocator_(allocator), words_(words), user_(user) {}

  StringView language() const override { return "en-US"; }
  bool is_correct(StringView word, const SpellOptions& options = SpellOptions()) const override;
  [[nodiscard]] Status suggest(StringView word, uint32_t maximum, WordList* out) const override;
  [[nodiscard]] Status check(StringView text, const SpellOptions& options, IssueList* issues) const override;

 private:
  // A word exactly as written: in the word list or one of the user's.
  bool listed(StringView word, const SpellOptions& options) const;
  // ... or in a capitalization English allows for a listed word ("Apple" and "APPLE" for "apple").
  bool listed_any_case(const Word& word, const SpellOptions& options) const;
  // A folded word (ASCII, straight apostrophes): listed, a possessive of a listed word, or a single letter.
  bool accepts(const Word& word, const SpellOptions& options) const;
  [[nodiscard]] Status suggest_folded(const Word& word, uint32_t maximum, WordList* out) const;

  allocators::IAllocator& allocator_;
  const WordGraph& words_;
  const UserDictionary* user_;
};

}  // namespace proofing::english
