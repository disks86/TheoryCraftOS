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

// The spelling checker of one language, as applications use it (docs/Proofing.md). Get one from the proofing service
// (Proofing/ProofingService.hpp) rather than building it: the service's is shared, with the user's dictionary behind it.
//
// Every method is safe to call from several threads at once.
#pragma once
#include <stdint.h>
#include "Proofing/ProofingTypes.hpp"
#include "Proofing/UserDictionary.hpp"
#include "Utility/StringView.hpp"

namespace proofing {

struct SpellOptions {
  bool ignore_uppercase = true;            // WORDS IN CAPITALS (acronyms, headings)
  bool ignore_words_with_digits = true;    // "x86", "h264", "win32k"
  bool ignore_internet_addresses = true;   // URLs, e-mail addresses, file names and paths, #tags and @names
  // How many replacements each misspelling gets. Finding them costs far more than finding the misspelling, so an editor that only
  // underlines leaves this at 0 and calls suggest() for the word the user asks about.
  uint32_t suggestions = 0;
  // More words to accept, such as the words the user chose to ignore in this document.
  const UserDictionary* also_accept = nullptr;
};

class ISpellChecker {
 public:
  // The language checked, as a BCP 47 tag ("en-US").
  virtual StringView language() const = 0;

  // Whether one word (no blanks) is spelled correctly. A word that is not of this language's script counts as correct.
  virtual bool is_correct(StringView word, const SpellOptions& options = SpellOptions()) const = 0;

  // Replaces `out` with up to `maximum` correctly spelled words that `word` may have been meant to be, the likeliest first,
  // capitalized as `word` is. Nothing for a word that is correct already.
  [[nodiscard]] virtual Status suggest(StringView word, uint32_t maximum, WordList* out) const = 0;

  // Adds an issue for every misspelled word of `text` (UTF-8) to `issues`, in the order of the text.
  [[nodiscard]] virtual Status check(StringView text, const SpellOptions& options, IssueList* issues) const = 0;

 protected:
  constexpr ISpellChecker() = default;
  ~ISpellChecker() = default;
};

}  // namespace proofing
