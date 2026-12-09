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

// The US English grammar checker: rules over the words and punctuation marks of a text (TextScanner) and the word tables of
// EnglishLexicon. There is no parser behind it, so each rule looks for a pattern that is a mistake wherever it occurs and keeps
// quiet otherwise: a checker that cries wolf gets turned off.
#pragma once
#include "Proofing/IGrammarChecker.hpp"
#include "Proofing/WordGraph.hpp"

namespace proofing::english {

class EnglishGrammarChecker final : public IGrammarChecker {
 public:
  // `allocator` is for the working memory of a call. `words` is the English word list if there is one (it must outlive the checker):
  // with it, the rules that go by a word's spelling keep to words they know and leave the names of programs and the like alone.
  explicit EnglishGrammarChecker(allocators::IAllocator& allocator, const WordGraph* words = nullptr) : allocator_(allocator), words_(words) {}

  StringView language() const override { return "en-US"; }
  bool has_rule(Rule rule) const override;
  [[nodiscard]] Status check(StringView text, const GrammarOptions& options, IssueList* issues) const override;

 private:
  allocators::IAllocator& allocator_;
  const WordGraph* words_;
};

}  // namespace proofing::english
