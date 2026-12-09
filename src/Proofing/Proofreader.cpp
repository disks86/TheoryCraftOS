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

#include "Proofing/Proofreader.hpp"
#include "Proofing/TextScanner.hpp"

namespace proofing {

Status Proofreader::check(StringView text, const ProofOptions& options, IssueList* issues) const {
  issues->clear();
  Status status = Status::Ok;
  if (options.spelling) status = speller_.check(text, options.spell, issues);
  if (status == Status::Ok && options.grammar) status = grammar_.check(text, options.rules, issues);
  if (status != Status::Ok) [[unlikely]] {
    issues->clear();
    return status;
  }
  // The spelling rules are switched like any other: drop what an off rule found.
  if (!options.rules.rules.has(Rule::UnknownWord) || !options.rules.rules.has(Rule::OrdinalSuffix)) issues->keep_rules(options.rules.rules);
  issues->sort();
  issues->drop_shadowed_spelling();
  return Status::Ok;
}

bool language_matches(StringView language, StringView tag) {
  // Compared part by part ("en", "US"), ASCII case ignored, - and _ alike; the shorter of the two must be a prefix of the other.
  uint64_t i = 0;
  for (; i < language.size() && i < tag.size(); ++i) {
    const char a = language[i] == '_' ? '-' : to_ascii_lower(language[i]);
    const char b = tag[i] == '_' ? '-' : to_ascii_lower(tag[i]);
    if (a != b) return false;
  }
  if (language.empty() || tag.empty()) return false;
  if (language.size() == tag.size()) return true;
  const StringView longer = language.size() > tag.size() ? language : tag;
  return (longer[i] == '-') | (longer[i] == '_');
}

}  // namespace proofing
