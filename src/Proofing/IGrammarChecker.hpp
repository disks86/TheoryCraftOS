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

// The grammar checker of one language, as applications use it (docs/Proofing.md): it finds mistakes of grammar, punctuation and
// capitalization that a dictionary cannot see. Get one from the proofing service (Proofing/ProofingService.hpp).
//
// Every method is safe to call from several threads at once.
#pragma once
#include <stdint.h>
#include "Proofing/ProofingTypes.hpp"
#include "Utility/StringView.hpp"

namespace proofing {

struct GrammarOptions {
  RuleSet rules = RuleSet::all();   // the rules that are on (the spelling rules mean nothing here)
};

class IGrammarChecker {
 public:
  // The language checked, as a BCP 47 tag ("en-US").
  virtual StringView language() const = 0;

  // Whether this checker has the rule at all.
  virtual bool has_rule(Rule rule) const = 0;

  // Adds an issue for every mistake found in `text` (UTF-8) to `issues`. A rule only speaks when it is sure: text it does not
  // understand (other languages, program code, lists) is left alone.
  [[nodiscard]] virtual Status check(StringView text, const GrammarOptions& options, IssueList* issues) const = 0;

 protected:
  constexpr IGrammarChecker() = default;
  ~IGrammarChecker() = default;
};

}  // namespace proofing
