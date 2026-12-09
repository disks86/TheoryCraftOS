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

#include "Proofing/ProofingTypes.hpp"
#include "Proofing/Sort.hpp"

namespace proofing {

namespace {

struct RuleInfo {
  StringView name;
  IssueKind kind;
};

// Indexed by Rule.
constexpr RuleInfo kRules[] = {
    {"unknown-word", IssueKind::Spelling},
    {"ordinal-suffix", IssueKind::Spelling},
    {"repeated-space", IssueKind::Punctuation},
    {"space-before-punctuation", IssueKind::Punctuation},
    {"missing-space", IssueKind::Punctuation},
    {"repeated-punctuation", IssueKind::Punctuation},
    {"unpaired-bracket", IssueKind::Punctuation},
    {"sentence-start", IssueKind::Capitalization},
    {"pronoun-i", IssueKind::Capitalization},
    {"repeated-word", IssueKind::Grammar},
    {"indefinite-article", IssueKind::Grammar},
    {"double-article", IssueKind::Grammar},
    {"modal-of", IssueKind::Grammar},
    {"confused-words", IssueKind::Grammar},
    {"subject-verb-agreement", IssueKind::Grammar},
    {"base-verb-form", IssueKind::Grammar},
    {"past-participle", IssueKind::Grammar},
    {"double-comparative", IssueKind::Grammar},
    {"missing-apostrophe", IssueKind::Grammar},
};
static_assert(sizeof(kRules) / sizeof(kRules[0]) == kRuleCount);

// Before/after in the order of the text.
constexpr bool comes_before(const Issue& a, const Issue& b) {
  if (a.range.start != b.range.start) return a.range.start < b.range.start;
  if (a.range.length != b.range.length) return a.range.length < b.range.length;
  return static_cast<uint32_t>(a.rule) < static_cast<uint32_t>(b.rule);
}

}  // namespace

StringView rule_name(Rule rule) {
  const uint32_t index = static_cast<uint32_t>(rule);
  return index < kRuleCount ? kRules[index].name : StringView();
}

bool rule_from_name(StringView name, Rule* out) {
  for (uint32_t i = 0; i < kRuleCount; ++i) {
    if (kRules[i].name == name) {
      *out = static_cast<Rule>(i);
      return true;
    }
  }
  return false;
}

IssueKind rule_kind(Rule rule) {
  const uint32_t index = static_cast<uint32_t>(rule);
  return index < kRuleCount ? kRules[index].kind : IssueKind::Grammar;
}

bool IssueList::add(TextRange range, Rule rule, StringView message, ArrayView<const StringView> replacements) {
  if (replacements.size() > 0xFFFF) [[unlikely]] return false;
  const uint32_t first = replacements_.count();
  for (StringView replacement : replacements) {
    if (!replacements_.add(replacement)) [[unlikely]] {
      replacements_.truncate(first);
      return false;
    }
  }
  Issue issue;
  issue.range = range;
  issue.kind = rule_kind(rule);
  issue.rule = rule;
  issue.replacement_count = static_cast<uint16_t>(replacements.size());
  issue.first_replacement = first;
  issue.message = message;
  if (!issues_.push_back(issue)) [[unlikely]] {
    replacements_.truncate(first);
    return false;
  }
  return true;
}

bool IssueList::add_replacement(StringView replacement) {
  if (issues_.count() == 0) [[unlikely]] return false;
  Issue& last = issues_[issues_.count() - 1];
  // (the replacements of the last issue are the last of the list, so one more goes right behind them)
  if (last.replacement_count == 0xFFFF || last.first_replacement + last.replacement_count != replacements_.count()) [[unlikely]] return false;
  if (!replacements_.add(replacement)) [[unlikely]] return false;
  ++last.replacement_count;
  return true;
}

void IssueList::keep_rules(RuleSet rules) {
  uint64_t kept = 0;
  for (uint64_t i = 0; i < issues_.count(); ++i) {
    if (!rules.has(issues_[i].rule)) continue;
    if (kept != i) issues_[kept] = issues_[i];
    ++kept;
  }
  // (the replacements of what was dropped stay in the list's text, unused, until clear())
  while (issues_.count() > kept) (void)issues_.remove_at(issues_.count() - 1);
}

void IssueList::sort() { sort_in_place(issues_.view(), comes_before); }

void IssueList::drop_shadowed_spelling() {
  // (sorted: issues of one range are neighbours, and the unknown-word rule, the first of the rules, comes first among them)
  uint64_t kept = 0;
  for (uint64_t i = 0; i < issues_.count(); ++i) {
    const bool shadowed = issues_[i].rule == Rule::UnknownWord && i + 1 < issues_.count() && issues_[i + 1].range == issues_[i].range;
    if (shadowed) continue;
    if (kept != i) issues_[kept] = issues_[i];
    ++kept;
  }
  while (issues_.count() > kept) (void)issues_.remove_at(issues_.count() - 1);
}

}  // namespace proofing
