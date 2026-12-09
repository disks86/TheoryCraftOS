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

// Host test of the proofing module (src/Proofing): the tokenizer, the word graph (with truncated and damaged data), the US English
// spelling checker and its suggestions, every rule of the grammar checker with the cases it must leave alone, the user dictionary and the
// proofing service with a RAM file system. Run with tests/run_host_tests.sh ProofingTest (ASan and UBSan).

#include <stdio.h>
#include <stdlib.h>

#include <algorithm>
#include <map>
#include <string>
#include <vector>

#include "FileSystem/Ram/RamFileSystem.hpp"
#include "FileSystem/SystemLayout.hpp"
#include "Proofing/English/EnglishGrammarChecker.hpp"
#include "Proofing/English/EnglishSpellChecker.hpp"
#include "Proofing/English/EnglishUsWords.hpp"
#include "Proofing/ProofingService.hpp"
#include "Proofing/Proofreader.hpp"

using namespace proofing;

static int g_failed = 0;
#define CHECK(cond) do { if (!(cond)) { printf("FAILED line %d: %s\n", __LINE__, #cond); ++g_failed; } } while (0)

namespace {

// malloc with a switch that makes the n-th allocation from now (and every later one) fail.
struct TestAllocator final : allocators::IAllocator {
  int64_t left = -1;   // allocations that still succeed; -1: all of them
  bool take() {
    if (left < 0) return true;
    if (left == 0) return false;
    --left;
    return true;
  }
  void* allocate(uint64_t n) override { return n && take() ? malloc(n) : nullptr; }
  void* allocate_aligned(uint64_t n, uint64_t a) override {
    const uint64_t align = a < 16 ? 16 : a;
    return n && take() ? aligned_alloc(align, (n + align - 1) / align * align) : nullptr;
  }
  void deallocate(void* p) override { free(p); }
};

StringView sv(const std::string& s) { return StringView(s.data(), s.size()); }
std::string str(StringView v) { return std::string(v.data(), v.size()); }

// --- a word graph built here, in the format WordGraph reads -------------------------------------------------------------------------

struct TrieNode {
  std::map<uint8_t, TrieNode> next;
  uint32_t flags = 0;   // kEdgeWord and friends of the edge that leads here
};

uint32_t emit(const TrieNode& node, std::vector<uint32_t>* edges) {
  if (node.next.empty()) return 0;
  std::vector<uint32_t> children;
  for (const auto& [byte, child] : node.next) children.push_back(emit(child, edges));   // children first: they get the lower indices
  const uint32_t first = static_cast<uint32_t>(edges->size());
  size_t i = 0;
  for (const auto& [byte, child] : node.next) {
    const bool last = i + 1 == node.next.size();
    edges->push_back(byte | child.flags | (last ? WordGraph::kEdgeLast : 0) | (children[i] << WordGraph::kChildShift));
    ++i;
  }
  return first;
}

struct Entry {
  const char* word;
  uint32_t flags;
};

std::vector<uint32_t> build_graph(const std::vector<Entry>& words) {
  TrieNode root;
  uint32_t longest = 0;
  for (const Entry& entry : words) {
    TrieNode* node = &root;
    const std::string word = entry.word;
    for (char c : word) node = &node->next[static_cast<uint8_t>(c)];
    node->flags = WordGraph::kEdgeWord | entry.flags;
    longest = word.size() > longest ? static_cast<uint32_t>(word.size()) : longest;
  }
  std::vector<uint32_t> edges{0};   // index 0 is spare
  const uint32_t root_index = emit(root, &edges);
  std::vector<uint32_t> data(WordGraph::kHeaderWords);
  data[WordGraph::kHeaderMagic] = WordGraph::kMagic;
  data[WordGraph::kHeaderVersion] = WordGraph::kVersion;
  data[WordGraph::kHeaderEdges] = static_cast<uint32_t>(edges.size());
  data[WordGraph::kHeaderRoot] = root_index;
  data[WordGraph::kHeaderWordCount] = static_cast<uint32_t>(words.size());
  data[WordGraph::kHeaderLongest] = longest;
  data[WordGraph::kHeaderChecksum] = WordGraph::checksum(ArrayView<const uint32_t>(edges.data(), edges.size()));
  data.insert(data.end(), edges.begin(), edges.end());
  return data;
}

void seal(std::vector<uint32_t>* data) {
  (*data)[WordGraph::kHeaderEdges] = static_cast<uint32_t>(data->size() - WordGraph::kHeaderWords);
  (*data)[WordGraph::kHeaderChecksum] = WordGraph::checksum(ArrayView<const uint32_t>(data->data() + WordGraph::kHeaderWords, data->size() - WordGraph::kHeaderWords));
}

// Every walk over a graph that open() accepted must stay inside it and end.
void exercise(const WordGraph& graph) {
  uint64_t seen = 0;
  graph.for_each_word([&](StringView word, WordGraph::Match match) {
    seen += word.size() + match.found;
    CHECK(word.size() <= kMaxWordBytes);
  });
  WordGraph::NearScratch scratch;
  for (const char* word : {"an", "bee", "zebra", "q", "andante", ""}) {
    (void)graph.find(word);
    Word spelled;
    (void)graph.find_ignoring_case(word, &spelled);
    graph.for_each_near(word, 2, &scratch, [&](StringView near, uint32_t distance, WordGraph::Match) {
      seen += near.size();
      CHECK(distance <= 2);
    });
  }
  (void)seen;
}

const std::vector<Entry> kSmall = {{"a", WordGraph::kEdgeCommon}, {"an", WordGraph::kEdgeCommon}, {"and", WordGraph::kEdgeCommon}, {"ant", 0},
                                   {"Bob", 0},                     {"be", 0},                     {"bee", 0},                      {"damn", WordGraph::kEdgeNoSuggest},
                                   {"zebra", 0}};

// --- types ---------------------------------------------------------------------------------------------------------------------------

void test_types(TestAllocator& a) {
  for (uint32_t i = 0; i < kRuleCount; ++i) {
    const Rule rule = static_cast<Rule>(i);
    const StringView name = rule_name(rule);
    CHECK(!name.empty());
    Rule back = Rule::Count;
    CHECK(rule_from_name(name, &back) && back == rule);
    for (uint32_t j = 0; j < i; ++j) CHECK(rule_name(static_cast<Rule>(j)) != name);
  }
  Rule none = Rule::UnknownWord;
  CHECK(!rule_from_name("no-such-rule", &none));
  CHECK(!rule_from_name("", &none));
  CHECK(rule_name(Rule::Count).empty());
  CHECK(rule_name(Rule::ModalOf) == "modal-of");
  CHECK(rule_kind(Rule::UnknownWord) == IssueKind::Spelling);
  CHECK(rule_kind(Rule::OrdinalSuffix) == IssueKind::Spelling);
  CHECK(rule_kind(Rule::RepeatedSpace) == IssueKind::Punctuation);
  CHECK(rule_kind(Rule::SentenceStart) == IssueKind::Capitalization);
  CHECK(rule_kind(Rule::PronounI) == IssueKind::Capitalization);
  CHECK(rule_kind(Rule::ModalOf) == IssueKind::Grammar);

  RuleSet rules;
  CHECK(rules == RuleSet::all());
  for (uint32_t i = 0; i < kRuleCount; ++i) CHECK(rules.has(static_cast<Rule>(i)) && !RuleSet::none().has(static_cast<Rule>(i)));
  rules.set(Rule::ModalOf, false);
  CHECK(!rules.has(Rule::ModalOf) && rules.has(Rule::RepeatedWord) && rules != RuleSet::all());
  rules.set(Rule::ModalOf, true);
  CHECK(rules == RuleSet::all());

  WordList words(a);
  CHECK(words.empty() && !words.contains("x"));
  CHECK(words.add("one") && words.add("") && words.add("three"));
  CHECK(words.count() == 3 && words[0] == "one" && words[1].empty() && words[2] == "three");
  CHECK(words.contains("three") && !words.contains("two"));
  words.truncate(5);
  CHECK(words.count() == 3);
  words.truncate(1);
  CHECK(words.count() == 1 && words[0] == "one");
  CHECK(words.add("two") && words[1] == "two");
  words.clear();
  CHECK(words.empty());

  IssueList issues(a);
  CHECK(!issues.add_replacement("x"));   // nothing to add it to
  const StringView both[] = {"b1", "b2"};
  CHECK(issues.add(TextRange{20, 2}, Rule::ModalOf, "second", ArrayView<const StringView>(both)));
  CHECK(issues.add(TextRange{5, 3}, Rule::UnknownWord, "first"));
  CHECK(issues.add_replacement("f1") && issues.add_replacement("f2"));
  CHECK(issues.add(TextRange{5, 1}, Rule::RepeatedSpace, "shorter", " "));
  CHECK(issues.count() == 3);
  issues.sort();
  CHECK(issues[0].range.start == 5 && issues[1].range.start == 5 && issues[2].range.start == 20);
  for (const Issue& issue : issues) {
    if (issue.rule == Rule::ModalOf) {
      CHECK(issue.kind == IssueKind::Grammar && issue.replacement_count == 2 && issue.message == "second");
      CHECK(issues.replacement(issue, 0) == "b1" && issues.replacement(issue, 1) == "b2" && issues.replacement(issue, 2).empty());
    } else if (issue.rule == Rule::UnknownWord) {
      CHECK(issue.kind == IssueKind::Spelling && issue.replacement_count == 2);
      CHECK(issues.replacement(issue, 0) == "f1" && issues.replacement(issue, 1) == "f2");
    } else {
      CHECK(issue.rule == Rule::RepeatedSpace && issue.replacement_count == 1 && issues.replacement(issue, 0) == " ");
    }
  }
  RuleSet keep = RuleSet::none();
  keep.set(Rule::ModalOf, true);
  issues.keep_rules(keep);
  CHECK(issues.count() == 1 && issues[0].rule == Rule::ModalOf && issues.replacement(issues[0], 1) == "b2");
  issues.clear();
  CHECK(issues.empty());

  CHECK(language_matches("en-US", "en-US") && language_matches("en-US", "en") && language_matches("en-US", "EN_us") && language_matches("en", "en-GB"));
  CHECK(!language_matches("en-US", "en-GB") && !language_matches("en-US", "e") && !language_matches("en-US", "") && !language_matches("", "en") &&
        !language_matches("en-US", "de") && !language_matches("en-US", "en-USA") && !language_matches("en-US", "eng"));
}

// --- the tokenizer -------------------------------------------------------------------------------------------------------------------

void test_scanner(TestAllocator& a) {
  // UTF-8: every length, and the encodings that must not be accepted.
  struct Case {
    std::string bytes;
    bool valid;
    uint32_t value;
    uint8_t length;
  };
  const Case cases[] = {
      {"A", true, 'A', 1},
      {"\xC3\xA9", true, 0xE9, 2},
      {"\xE2\x80\x99", true, 0x2019, 3},
      {"\xF0\x9F\x98\x80", true, 0x1F600, 4},
      {"\xC3", false, 0, 1},                 // cut short
      {"\xE2\x80", false, 0, 1},
      {"\xF0\x9F\x98", false, 0, 1},
      {"\x80", false, 0, 1},                 // a continuation byte alone
      {"\xC0\x80", false, 0, 1},             // overlong
      {"\xE0\x80\x80", false, 0, 1},
      {"\xF0\x80\x80\x80", false, 0, 1},
      {"\xED\xA0\x80", false, 0, 1},         // a surrogate
      {"\xF4\x90\x80\x80", false, 0, 1},     // past U+10FFFF
      {"\xFF", false, 0, 1},
      {"\xC3\x41", false, 0, 1},             // not a continuation byte
  };
  for (const Case& c : cases) {
    const CodePoint got = decode_utf8(sv(c.bytes), 0);
    CHECK(got.valid == c.valid);
    CHECK(got.length == c.length);
    if (c.valid) CHECK(got.value == c.value);
  }
  CHECK(!decode_utf8("abc", 3).valid && !decode_utf8("abc", 99).valid);

  CHECK(casing_of("word") == Casing::Lower && casing_of("Word") == Casing::Capitalized && casing_of("WORD") == Casing::Upper);
  CHECK(casing_of("iPhone") == Casing::Mixed && casing_of("McDonald") == Casing::Mixed && casing_of("A") == Casing::Capitalized);
  CHECK(casing_of("123") == Casing::Lower && casing_of("") == Casing::Lower && casing_of("don't") == Casing::Lower && casing_of("O'NEIL") == Casing::Upper);

  Word word;
  CHECK(word.assign("mIxEd") && word.view() == "mIxEd");
  make_lower(&word);
  CHECK(word.view() == "mixed");
  capitalize(&word);
  CHECK(word.view() == "Mixed");
  make_upper(&word);
  CHECK(word.view() == "MIXED");
  const std::string longest(kMaxWordBytes, 'x');
  CHECK(word.assign(sv(longest)) && word.size == kMaxWordBytes && !word.push_back('y') && !word.append("z") && word.size == kMaxWordBytes);
  CHECK(!word.assign(sv(longest + "x")));

  CHECK(fold_word("plain", &word) == Fold::Ok && word.view() == "plain");
  CHECK(fold_word("caf\xC3\xA9", &word) == Fold::Ok && word.view() == "cafe");
  CHECK(fold_word("na\xC3\xAFve", &word) == Fold::Ok && word.view() == "naive");
  CHECK(fold_word("\xC3\x89lan", &word) == Fold::Ok && word.view() == "Elan");
  CHECK(fold_word("don\xE2\x80\x99t", &word) == Fold::Ok && word.view() == "don't");
  CHECK(fold_word("\xD0\x9F\xD1\x80\xD0\xB8\xD0\xB2\xD0\xB5\xD1\x82", &word) == Fold::NotLatin);
  CHECK(fold_word("\xE6\x97\xA5\xE6\x9C\xAC", &word) == Fold::NotLatin);
  CHECK(fold_word("bad\xFF", &word) == Fold::NotLatin);
  CHECK(fold_word("cut\xC3", &word) == Fold::NotLatin);
  CHECK(fold_word(sv(longest), &word) == Fold::Ok && fold_word(sv(longest + "x"), &word) == Fold::TooLong);

  struct Want {
    const char* text;
    TokenKind kind;
  };
  const std::string text = "Hello, world's 3,000.5 x86 3rd\n\nIt\xE2\x80\x99s caf\xC3\xA9 \xE2\x82\xAC";
  const Want want[] = {{"Hello", TokenKind::Word},  {",", TokenKind::Punctuation}, {" ", TokenKind::Space},       {"world's", TokenKind::Word},
                       {" ", TokenKind::Space},     {"3,000.5", TokenKind::Number}, {" ", TokenKind::Space},       {"x86", TokenKind::Word},
                       {" ", TokenKind::Space},     {"3rd", TokenKind::Word},       {"\n\n", TokenKind::LineBreak}, {"It\xE2\x80\x99s", TokenKind::Word},
                       {" ", TokenKind::Space},     {"caf\xC3\xA9", TokenKind::Word}, {" ", TokenKind::Space},     {"\xE2\x82\xAC", TokenKind::Symbol}};
  List<Token> tokens(a);
  CHECK(tokenize(sv(text), &tokens) == Status::Ok);
  CHECK(tokens.count() == sizeof(want) / sizeof(want[0]));
  uint32_t at = 0;
  for (uint64_t i = 0; i < tokens.count() && i < sizeof(want) / sizeof(want[0]); ++i) {
    CHECK(tokens[i].start == at);   // the tokens cover the text without gaps
    at = tokens[i].end();
    if (token_text(sv(text), tokens[i]) != want[i].text || tokens[i].kind != want[i].kind)
      printf("  token %llu: '%s' kind %d\n", static_cast<unsigned long long>(i), str(token_text(sv(text), tokens[i])).c_str(), static_cast<int>(tokens[i].kind));
    CHECK(token_text(sv(text), tokens[i]) == want[i].text);
    CHECK(tokens[i].kind == want[i].kind);
  }
  CHECK(at == text.size());
  if (tokens.count() == 16) {
    CHECK(tokens[1].code == ',' && tokens[15].code == 0x20AC);
    CHECK((tokens[7].flags & kTokenHasDigit) && (tokens[9].flags & kTokenHasDigit) && !(tokens[0].flags & kTokenHasDigit));
    CHECK((tokens[10].flags & kTokenParagraphBreak) != 0);
    CHECK((tokens[11].flags & kTokenNonAscii) && (tokens[13].flags & kTokenNonAscii) && !(tokens[3].flags & kTokenNonAscii));
  }
  tokens.clear();
  CHECK(tokenize("one\ntwo\r\nthree", &tokens) == Status::Ok && tokens.count() == 5);
  if (tokens.count() == 5) CHECK(tokens[1].kind == TokenKind::LineBreak && !(tokens[1].flags & kTokenParagraphBreak) && tokens[3].length == 2);
  tokens.clear();
  CHECK(tokenize("", &tokens) == Status::Ok && tokens.count() == 0);

  // Bytes that are not text: every one becomes part of some token, and nothing is read past the end.
  uint32_t seed = 12345;
  for (int round = 0; round < 300; ++round) {
    std::string noise;
    const uint32_t length = round % 97;
    for (uint32_t i = 0; i < length; ++i) {
      seed = seed * 1664525u + 1013904223u;
      noise.push_back(static_cast<char>(seed >> 24));
    }
    tokens.clear();
    CHECK(tokenize(sv(noise), &tokens) == Status::Ok);
    uint32_t end = 0;
    for (const Token& token : tokens) {
      CHECK(token.start == end && token.length != 0);
      end = token.end();
    }
    CHECK(end == noise.size());
  }
}

// --- the word graph ------------------------------------------------------------------------------------------------------------------

void test_graph() {
  const std::vector<uint32_t> data = build_graph(kSmall);
  WordGraph graph;
  CHECK(!graph.is_open() && !graph.find("a").found);
  exercise(graph);   // (a graph that is not open has no words)
  CHECK(graph.open(ArrayView<const uint32_t>(data.data(), data.size())) == Status::Ok);
  CHECK(graph.is_open() && graph.word_count() == kSmall.size() && graph.longest_word() == 5);
  for (const Entry& entry : kSmall) {
    const WordGraph::Match match = graph.find(entry.word);
    CHECK(match.found);
    CHECK(match.common == ((entry.flags & WordGraph::kEdgeCommon) != 0));
    CHECK(match.no_suggest == ((entry.flags & WordGraph::kEdgeNoSuggest) != 0));
  }
  for (const char* word : {"", "b", "B", "bo", "bob", "ants", "zebr", "zebras", "A", "\xC3\xA9"}) CHECK(!graph.find(word).found);
  Word spelled;
  CHECK(graph.find_ignoring_case("bob", &spelled).found && spelled.view() == "Bob");
  CHECK(graph.find_ignoring_case("BOB", &spelled).found && spelled.view() == "Bob");
  CHECK(graph.find_ignoring_case("ZeBrA", &spelled).found && spelled.view() == "zebra");
  CHECK(graph.find_ignoring_case("AND").found && !graph.find_ignoring_case("bo").found && !graph.find_ignoring_case("").found);

  std::vector<std::string> all;
  graph.for_each_word([&](StringView word, WordGraph::Match match) {
    CHECK(match.found);
    all.push_back(str(word));
  });
  CHECK(all.size() == kSmall.size());
  for (const Entry& entry : kSmall) CHECK(std::find(all.begin(), all.end(), std::string(entry.word)) != all.end());

  WordGraph::NearScratch scratch;
  std::map<std::string, uint32_t> near;
  graph.for_each_near("ane", 1, &scratch, [&](StringView word, uint32_t distance, WordGraph::Match) { near[str(word)] = distance; });
  CHECK(near.size() == 3 && near["an"] == 1 && near["and"] == 1 && near["ant"] == 1);
  near.clear();
  graph.for_each_near("na", 1, &scratch, [&](StringView word, uint32_t distance, WordGraph::Match) { near[str(word)] = distance; });
  CHECK(near.count("an") && near["an"] == 1 && near.count("a"));   // (a swap of neighbours is one step)
  near.clear();
  graph.for_each_near("BEE", 0, &scratch, [&](StringView word, uint32_t distance, WordGraph::Match) { near[str(word)] = distance; });
  CHECK(near.size() == 1 && near.count("bee") && near["bee"] == 0);   // (letters are compared without case)
  near.clear();
  const std::string too_long(kMaxWordBytes + 1, 'a');
  graph.for_each_near(sv(too_long), 2, &scratch, [&](StringView word, uint32_t, WordGraph::Match) { near[str(word)] = 0; });
  CHECK(near.empty());

  // Cut short at every length: never accepted as it is; with the header made to fit, accepted or refused but never read out of bounds.
  for (size_t length = 0; length < data.size(); ++length) {
    std::vector<uint32_t> cut(data.begin(), data.begin() + length);
    WordGraph damaged;
    CHECK(damaged.open(ArrayView<const uint32_t>(cut.data(), cut.size())) == Status::InvalidData);
    CHECK(!damaged.is_open());
    if (length > WordGraph::kHeaderWords) {
      seal(&cut);
      if (damaged.open(ArrayView<const uint32_t>(cut.data(), cut.size())) == Status::Ok) exercise(damaged);
    }
  }
  // One bit wrong: the checksum (or the header check) refuses it; with the checksum made to fit, what is accepted is still safe to walk.
  uint32_t accepted = 0;
  for (size_t index = 0; index < data.size(); ++index) {
    for (uint32_t bit = 0; bit < 32; ++bit) {
      std::vector<uint32_t> flipped = data;
      flipped[index] ^= uint32_t{1} << bit;
      WordGraph damaged;
      const Status status = damaged.open(ArrayView<const uint32_t>(flipped.data(), flipped.size()));
      const bool unguarded = index == WordGraph::kHeaderRoot || index == WordGraph::kHeaderWordCount || index == WordGraph::kHeaderLongest ||
                             index == WordGraph::kHeaderReserved;
      if (!unguarded) CHECK(status == Status::InvalidData);
      if (status == Status::Ok) exercise(damaged);
      if (index >= WordGraph::kHeaderWords) {
        const uint32_t count = flipped[WordGraph::kHeaderEdges];
        seal(&flipped);
        flipped[WordGraph::kHeaderEdges] = count;
        if (damaged.open(ArrayView<const uint32_t>(flipped.data(), flipped.size())) == Status::Ok) {
          ++accepted;
          exercise(damaged);
        }
      }
    }
  }
  CHECK(accepted != 0);   // (flipping a letter gives another valid graph: that path was walked)

  // Shapes open() must refuse even with a good checksum.
  const auto refused = [](std::vector<uint32_t> edges, uint32_t root) {
    std::vector<uint32_t> bad(WordGraph::kHeaderWords);
    bad[WordGraph::kHeaderMagic] = WordGraph::kMagic;
    bad[WordGraph::kHeaderVersion] = WordGraph::kVersion;
    bad[WordGraph::kHeaderRoot] = root;
    bad.insert(bad.end(), edges.begin(), edges.end());
    seal(&bad);
    WordGraph graph;
    return graph.open(ArrayView<const uint32_t>(bad.data(), bad.size())) == Status::InvalidData;
  };
  const uint32_t word_last = WordGraph::kEdgeWord | WordGraph::kEdgeLast;
  CHECK(!refused({0, 'a' | word_last}, 1));
  CHECK(refused({0, 'a' | word_last}, 0));                                              // no root
  CHECK(refused({0, 'a' | word_last}, 2));                                              // a root past the end
  CHECK(refused({0, 'a' | WordGraph::kEdgeLast}, 1));                                   // an edge that leads nowhere and ends no word
  CHECK(refused({0, 'a' | WordGraph::kEdgeWord}, 1));                                   // a node that runs off the end
  CHECK(refused({0, 'a' | word_last | (1u << WordGraph::kChildShift)}, 1));             // a child that is the node itself (a loop)
  CHECK(refused({0, 'a' | word_last, 'b' | word_last | (2u << WordGraph::kChildShift)}, 2));   // a child above its parent
  CHECK(refused({0, 'b' | WordGraph::kEdgeWord, 'a' | word_last}, 1));                  // edges out of order
  CHECK(refused({0, 'a' | WordGraph::kEdgeWord, 'a' | word_last}, 1));                  // the same letter twice
  CHECK(refused({0, 'a' | WordGraph::kEdgeWord, 'b' | word_last, 'c' | word_last | (2u << WordGraph::kChildShift)}, 3));   // a child inside a node
  CHECK(refused({0, 'a' | WordGraph::kEdgeWord, 'b' | word_last}, 2));                  // a root inside a node
  {
    std::vector<uint32_t> bad = data;
    bad[WordGraph::kHeaderLongest] = kMaxWordBytes + 1;
    WordGraph graph;
    CHECK(graph.open(ArrayView<const uint32_t>(bad.data(), bad.size())) == Status::InvalidData);
  }
  // A word longer than any walk follows: accepted (the chain is well formed), and the walks stop at kMaxWordBytes.
  {
    std::vector<uint32_t> edges{0};
    for (uint32_t i = 0; i < 80; ++i) edges.push_back('a' | word_last | (i == 0 ? 0 : (i << WordGraph::kChildShift)));
    std::vector<uint32_t> deep(WordGraph::kHeaderWords);
    deep[WordGraph::kHeaderMagic] = WordGraph::kMagic;
    deep[WordGraph::kHeaderVersion] = WordGraph::kVersion;
    deep[WordGraph::kHeaderRoot] = 80;
    deep.insert(deep.end(), edges.begin(), edges.end());
    seal(&deep);
    WordGraph graph;
    CHECK(graph.open(ArrayView<const uint32_t>(deep.data(), deep.size())) == Status::Ok);
    exercise(graph);
    const std::string as(60, 'a');
    CHECK(graph.find(sv(as)).found && !graph.find_ignoring_case(sv(as)).found);   // (no word of a text is that long)
    uint32_t count = 0;
    graph.for_each_word([&](StringView word, WordGraph::Match) { count += word.size() <= kMaxWordBytes; });
    CHECK(count == kMaxWordBytes);
  }
}

// The built-in US English list.
void test_english_words(const WordGraph& words) {
  const ArrayView<const uint32_t> data = english::us_word_graph();
  CHECK(words.word_count() > 150000 && words.longest_word() <= kMaxWordBytes && words.longest_word() >= 20);
  uint32_t counted = 0;
  uint32_t longest = 0;
  words.for_each_word([&](StringView word, WordGraph::Match) {
    ++counted;
    longest = word.size() > longest ? static_cast<uint32_t>(word.size()) : longest;
  });
  CHECK(counted == words.word_count() && longest == words.longest_word());
  CHECK(words.find("the").common && words.find("because").found && !words.find("becuase").found);
  CHECK(words.find("color").found && words.find("center").found && !words.find("colour").found && !words.find("centre").found);
  CHECK(words.find("Wednesday").found && !words.find("wednesday").found && words.find("NASA").found);

  std::vector<uint32_t> copy(data.begin(), data.end());
  for (size_t length : {size_t{0}, size_t{7}, size_t{8}, size_t{9}, copy.size() / 2, copy.size() - 1}) {
    WordGraph damaged;
    CHECK(damaged.open(ArrayView<const uint32_t>(copy.data(), length)) == Status::InvalidData);
  }
  uint32_t seed = 99;
  for (int round = 0; round < 40; ++round) {
    seed = seed * 1664525u + 1013904223u;
    const size_t index = WordGraph::kHeaderWords + (seed >> 8) % (copy.size() - WordGraph::kHeaderWords);
    const uint32_t bit = uint32_t{1} << (seed & 31);
    copy[index] ^= bit;
    WordGraph damaged;
    CHECK(damaged.open(ArrayView<const uint32_t>(copy.data(), copy.size())) == Status::InvalidData);
    copy[index] ^= bit;
  }
  for (const english::SoundAlike& pair : english::us_sound_alikes()) CHECK(!pair.written.empty() && pair.written != pair.meant);
  CHECK(english::us_sound_alikes().size() > 20);
}

// --- spelling ------------------------------------------------------------------------------------------------------------------------

struct Found {
  std::string text;
  Rule rule;
  std::vector<std::string> replacements;
  uint32_t start;
};

std::vector<Found> found_in(const IssueList& issues, const std::string& text) {
  std::vector<Found> out;
  for (const Issue& issue : issues) {
    Found found{text.substr(issue.range.start, issue.range.length), issue.rule, {}, issue.range.start};
    CHECK(issue.range.end() <= text.size() && issue.range.length != 0 && !issue.message.empty() && issue.kind == rule_kind(issue.rule));
    for (uint32_t i = 0; i < issue.replacement_count; ++i) found.replacements.push_back(str(issues.replacement(issue, i)));
    out.push_back(found);
  }
  return out;
}

void show(const std::string& text, const std::vector<Found>& found) {
  printf("  in \"%s\":\n", text.c_str());
  for (const Found& f : found)
    printf("    '%s' %s -> %s\n", f.text.c_str(), str(rule_name(f.rule)).c_str(), f.replacements.empty() ? "" : f.replacements[0].c_str());
}

void test_spelling(TestAllocator& a, const WordGraph& words) {
  UserDictionary user(a);
  const english::EnglishSpellChecker speller(a, words, &user);
  CHECK(speller.language() == "en-US");

  for (const char* word : {"hello",   "Hello",     "HELLO",   "the",        "The",     "Wednesday", "WEDNESDAY", "NASA",    "don't",    "Don't",  "DON'T",
                           "it's",    "children's", "boss's", "Linux's",    "dogs'",   "well-known", "co-operate", "re-read", "caf\xC3\xA9", "na\xC3\xAFve",
                           "don\xE2\x80\x99t", "I",  "a",      "x86",        "1st",     "22nd",      "3rd",       "11th",    "101st",    "kernel", "email",
                           "\xD0\x9F\xD1\x80\xD0\xB8\xD0\xB2\xD0\xB5\xD1\x82", "ok",    "OK",        "iPhone",    "USB",     "non-existent"}) {
    if (!speller.is_correct(word)) printf("  not accepted: %s\n", word);
    CHECK(speller.is_correct(word));
  }
  for (const char* word : {"teh", "Teh", "recieve", "wednesday", "nasa", "hELLO", "dont", "zzxqy", "colour", "wel-known", "helo's"}) {
    if (speller.is_correct(word)) printf("  accepted: %s\n", word);
    CHECK(!speller.is_correct(word));
  }
  SpellOptions strict;
  strict.ignore_uppercase = false;
  strict.ignore_words_with_digits = false;
  CHECK(speller.is_correct("QWRTP") && !speller.is_correct("QWRTP", strict));
  CHECK(speller.is_correct("abc123xyz") && !speller.is_correct("abc123xyz", strict));
  CHECK(speller.is_correct("3rd", strict) && !speller.is_correct("3th", strict) && !speller.is_correct("3th"));
  CHECK(speller.is_correct("HELLO", strict) && speller.is_correct("NASA", strict));
  const std::string very_long(200, 'a');
  CHECK(!speller.is_correct(sv(very_long)));   // (too long to be a word, and not one)
  CHECK(speller.is_correct(""));

  // What comes first for common slips.
  struct Fix {
    const char* wrong;
    const char* right;
  };
  const Fix fixes[] = {{"teh", "the"},           {"Teh", "The"},         {"TEH", "THE"},         {"recieve", "receive"},   {"seperate", "separate"},
                       {"definately", "definitely"}, {"becuase", "because"}, {"wich", "which"},      {"dont", "don't"},        {"adress", "address"},
                       {"occured", "occurred"},  {"untill", "until"},    {"freind", "friend"},   {"wierd", "weird"},       {"goverment", "government"},
                       {"tommorow", "tomorrow"}, {"acheive", "achieve"},  {"thier", "their"},     {"accomodate", "accommodate"}, {"wednesday", "Wednesday"},
                       {"nasa", "NASA"},         {"wich", "which"},      {"kernal", "kernel"},   {"speling", "spelling"},  {"grammer", "grammar"},
                       {"beleive", "believe"},   {"neccessary", "necessary"}, {"calandar", "calendar"}, {"begining", "beginning"}, {"enviroment", "environment"}};
  for (const Fix& fix : fixes) {
    WordList out(a);
    CHECK(speller.suggest(fix.wrong, 5, &out) == Status::Ok);
    if (out.empty() || out[0] != fix.right) printf("  %s -> %s (wanted %s)\n", fix.wrong, out.empty() ? "(nothing)" : str(out[0]).c_str(), fix.right);
    CHECK(!out.empty() && out[0] == fix.right);
    CHECK(out.count() <= 5);
    for (uint32_t i = 0; i < out.count(); ++i) {
      CHECK(speller.is_correct(out[i], strict) || out[i].contains(' '));
      for (uint32_t j = 0; j < i; ++j) CHECK(out[i] != out[j]);
    }
  }
  WordList out(a);
  CHECK(speller.suggest("teh", 0, &out) == Status::Ok && out.empty());
  CHECK(speller.suggest("teh", 1, &out) == Status::Ok && out.count() == 1);
  out.clear();
  CHECK(speller.suggest("zzxqykjw", 5, &out) == Status::Ok && out.empty());
  CHECK(speller.suggest("", 5, &out) == Status::Ok && out.empty());
  CHECK(speller.suggest(sv(very_long), 5, &out) == Status::Ok && out.empty());
  CHECK(speller.suggest("\xD0\x9F\xD1\x80\xD0\xB8", 5, &out) == Status::Ok && out.empty());
  CHECK(speller.suggest("wendsday", 8, &out) == Status::Ok && out.contains("Wednesday"));

  // A text: where the issues are, and what is left alone.
  const std::string text = "Teh quick brown fox recieve a 3th prize. NASA x86 http://exmple.com/foo me@exmple.org file.cpp #hashtg @usrname zzxqy";
  IssueList issues(a);
  SpellOptions options;
  options.suggestions = 3;
  CHECK(speller.check(sv(text), options, &issues) == Status::Ok);
  std::vector<Found> found = found_in(issues, text);
  if (found.size() != 4) show(text, found);
  CHECK(found.size() == 4);
  if (found.size() == 4) {
    CHECK(found[0].text == "Teh" && found[0].start == 0 && found[0].rule == Rule::UnknownWord && !found[0].replacements.empty() && found[0].replacements[0] == "The");
    CHECK(found[0].replacements.size() <= 3);
    CHECK(found[1].text == "recieve" && found[1].replacements[0] == "receive");
    CHECK(found[2].text == "3th" && found[2].rule == Rule::OrdinalSuffix && found[2].replacements.size() == 1 && found[2].replacements[0] == "3rd");
    CHECK(found[3].text == "zzxqy" && found[3].replacements.empty());
  }
  issues.clear();
  options.suggestions = 0;
  CHECK(speller.check(sv(text), options, &issues) == Status::Ok && issues.count() == 4);
  for (const Issue& issue : issues) CHECK(issue.rule == Rule::OrdinalSuffix || issue.replacement_count == 0);
  issues.clear();
  options.ignore_internet_addresses = false;
  CHECK(speller.check(sv(text), options, &issues) == Status::Ok && issues.count() > 4);
  issues.clear();

  // The same word twice is reported twice; typographic apostrophes and accents count as their plain forms.
  const std::string twice = "A wierd thing, a wierd day. It\xE2\x80\x99s a caf\xC3\xA9, isn\xE2\x80\x99t it? \xD0\x9F\xD1\x80\xD0\xB8\xD0\xB2\xD0\xB5\xD1\x82.";
  CHECK(speller.check(sv(twice), SpellOptions(), &issues) == Status::Ok);
  found = found_in(issues, twice);
  if (found.size() != 2) show(twice, found);
  CHECK(found.size() == 2 && found[0].text == "wierd" && found[1].text == "wierd" && found[0].start == 2 && found[1].start == 17);
  issues.clear();

  // The user's words, and a second list for one document.
  CHECK(!speller.is_correct("Zorblax") && !speller.is_correct("frobnicate"));
  CHECK(user.add("Zorblax") == Status::Ok && user.add("frobnicate") == Status::Ok);
  CHECK(speller.is_correct("Zorblax") && speller.is_correct("ZORBLAX", strict) && !speller.is_correct("zorblax"));   // (a name keeps its capital)
  CHECK(speller.is_correct("frobnicate") && speller.is_correct("Frobnicate") && speller.is_correct("FROBNICATE", strict) && speller.is_correct("Zorblax's"));
  UserDictionary document(a);
  CHECK(document.add("quuxify") == Status::Ok);
  SpellOptions with_document;
  with_document.also_accept = &document;
  CHECK(!speller.is_correct("quuxify") && speller.is_correct("quuxify", with_document));
  const std::string taught = "Zorblax will frobnicate and quuxify the blorptastic thing.";
  CHECK(speller.check(sv(taught), with_document, &issues) == Status::Ok);
  found = found_in(issues, taught);
  CHECK(found.size() == 1 && found[0].text == "blorptastic");
  issues.clear();
  CHECK(user.remove("Zorblax") == Status::Ok && !speller.is_correct("Zorblax"));

  // Text that is not text.
  uint32_t seed = 777;
  for (int round = 0; round < 200; ++round) {
    std::string noise;
    for (uint32_t i = 0; i < 64; ++i) {
      seed = seed * 1664525u + 1013904223u;
      noise.push_back(static_cast<char>((seed >> 24) % 3 == 0 ? (seed >> 16) : "a e't-.x9 "[(seed >> 16) % 10]));
    }
    issues.clear();
    options.suggestions = 2;
    CHECK(speller.check(sv(noise), options, &issues) == Status::Ok);
    (void)found_in(issues, noise);
  }
}

// --- grammar -------------------------------------------------------------------------------------------------------------------------

struct Expect {
  const char* text;
  Rule rule;
  const char* flagged;      // the part of the text the issue covers
  const char* replacement;  // its first replacement (nullptr: none is offered)
};

void test_grammar(TestAllocator& a, const WordGraph& words) {
  const english::EnglishSpellChecker speller(a, words);
  const english::EnglishGrammarChecker grammar(a, &words);
  const Proofreader proofreader(speller, grammar);
  CHECK(grammar.language() == "en-US" && proofreader.language() == "en-US");
  for (uint32_t i = 0; i < kRuleCount; ++i) {
    const Rule rule = static_cast<Rule>(i);
    CHECK(grammar.has_rule(rule) == (rule != Rule::UnknownWord && rule != Rule::OrdinalSuffix));
  }
  CHECK(!grammar.has_rule(Rule::Count));

  // Each of these has exactly one thing wrong.
  const Expect wrong[] = {
      {"There are two  spaces here.", Rule::RepeatedSpace, "  ", " "},
      {"A space before a comma , is wrong.", Rule::SpaceBeforePunctuation, " ", ""},
      {"Is this right ?", Rule::SpaceBeforePunctuation, " ", ""},
      {"There is no space.Next sentence.", Rule::MissingSpace, ".", ". "},
      {"First,second and third.", Rule::MissingSpace, ",", ", "},
      {"One,, two.", Rule::RepeatedPunctuation, ",,", ","},
      {"This is (not closed.", Rule::UnpairedBracket, "(", nullptr},
      {"This is not opened).", Rule::UnpairedBracket, ")", nullptr},
      {"This [is (mixed] up.", Rule::UnpairedBracket, "(", nullptr},
      {"It works. the next one starts small.", Rule::SentenceStart, "the", "The"},
      {"Is it done? yes it is.", Rule::SentenceStart, "yes", "Yes"},
      {"Then i went home.", Rule::PronounI, "i", "I"},
      {"I think i'm right.", Rule::PronounI, "i'm", "I'm"},
      {"I saw the the cat.", Rule::RepeatedWord, "the the", "the"},
      {"It is is done.", Rule::RepeatedWord, "is is", "is"},
      {"She ate a apple.", Rule::IndefiniteArticle, "a", "an"},
      {"He drove an car.", Rule::IndefiniteArticle, "an", "a"},
      {"We waited for a hour.", Rule::IndefiniteArticle, "a", "an"},
      {"It is an university.", Rule::IndefiniteArticle, "an", "a"},
      {"A elephant walked by.", Rule::IndefiniteArticle, "A", "An"},
      {"He found a the key.", Rule::DoubleArticle, "a the", "a"},
      {"He could of done it.", Rule::ModalOf, "of", "have"},
      {"You should of asked.", Rule::ModalOf, "of", "have"},
      {"They must of left.", Rule::ModalOf, "of", "have"},
      {"Your welcome.", Rule::ConfusedWords, "Your welcome", "You're welcome"},
      {"Their is a problem.", Rule::ConfusedWords, "Their is", "There is"},
      {"It is bigger then mine.", Rule::ConfusedWords, "then", "than"},
      {"He don't know.", Rule::SubjectVerbAgreement, "don't", "doesn't"},
      {"They was here.", Rule::SubjectVerbAgreement, "was", "were"},
      {"She have a dog.", Rule::SubjectVerbAgreement, "have", "has"},
      {"We was late.", Rule::SubjectVerbAgreement, "was", "were"},
      {"I is tired.", Rule::SubjectVerbAgreement, "is", "am"},
      {"She didn't saw it.", Rule::BaseVerbForm, "saw", "see"},
      {"He could went there.", Rule::BaseVerbForm, "went", "go"},
      {"Did you ate it?", Rule::BaseVerbForm, "ate", "eat"},
      {"We have went home.", Rule::PastParticiple, "went", "gone"},
      {"She has ate already.", Rule::PastParticiple, "ate", "eaten"},
      {"I had saw it before.", Rule::PastParticiple, "saw", "seen"},
      {"This is more better.", Rule::DoubleComparative, "more better", "better"},
      {"It is the most fastest one.", Rule::DoubleComparative, "most fastest", "fastest"},
      {"I cant go.", Rule::MissingApostrophe, "cant", "can't"},
      {"They wont listen.", Rule::MissingApostrophe, "wont", "won't"},
      {"It is more faster than mine.", Rule::DoubleComparative, "more faster", "faster"},
  };
  for (const Expect& expect : wrong) {
    const std::string text = expect.text;
    IssueList issues(a);
    ProofOptions options;
    options.spell.suggestions = 3;
    CHECK(proofreader.check(sv(text), options, &issues) == Status::Ok);
    const std::vector<Found> found = found_in(issues, text);
    const bool good = found.size() == 1 && found[0].rule == expect.rule && found[0].text == expect.flagged &&
                      (expect.replacement ? !found[0].replacements.empty() && found[0].replacements[0] == expect.replacement : found[0].replacements.empty());
    if (!good) show(text, found);
    CHECK(good);

    // With its rule off, the text is clean; with only its rule on, the issue is still found.
    options.rules.rules.set(expect.rule, false);
    issues.clear();
    CHECK(proofreader.check(sv(text), options, &issues) == Status::Ok);
    bool still = false;
    for (const Issue& issue : issues) still |= issue.rule == expect.rule;
    CHECK(!still);
    GrammarOptions only;
    only.rules = RuleSet::none();
    only.rules.set(expect.rule, true);
    issues.clear();
    CHECK(grammar.check(sv(text), only, &issues) == Status::Ok);
    CHECK(issues.count() == 1 && issues[0].rule == expect.rule);
  }

  // Nothing is wrong with any of these.
  const char* const right[] = {
      "This is a plain sentence. It has two parts, and a third; all of them are fine.",
      "She said \"hello\" (twice). It was fine... Really? Yes!",
      "An hour, a university, an MRI, a one-time fee, an honest user, a UFO, a European city and an umbrella.",
      "You and I are friends. The gift we gave you was nice.",
      "I think that that is true. He had had enough.",
      "He could have gone. She should have asked, and they must have left.",
      "The kind of thing he could of course do.",
      "You're welcome. There is a problem. It is bigger than mine, and then we left.",
      "He doesn't know. They were here. She has a dog. I am tired, and we were late.",
      "She didn't see it. He could go there. Did you eat it? We have gone home.",
      "This is better. It is the fastest one, and the more interesting of the two.",
      "I can't go, and he doesn't care. We sing a cant of our own.",
      "The children's toys, the boss's desk, Linux's kernel.",
      "Version 1.2.3 was released at 10:30 a.m. on Monday, e.g. the first day.",
      "Dr. Smith and Mr. Jones met at 5 p.m. today.",
      "The file is main.cpp, see https://example.com/a(b)c for more.",
      "Smile :) and wave :-( at them.",
      "1. first item\n2. second item\n- a bullet\n* another bullet\n",
      "The list:\n\n- starts small\n- stays small\n",
      "eBay and iPhone are names. iOS is one too.",
      "It costs $3,000.50 (about 1/3 of the price), i.e. a lot.",
      "\"What is it?\" he asked. \"Nothing,\" she said.",
      "Wait -- is that right? Yes; it is.",
      "\xD0\x9F\xD1\x80\xD0\xB8\xD0\xB2\xD0\xB5\xD1\x82 \xD0\xBC\xD0\xB8\xD1\x80. \xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E.",
      "He said that he was, in fact, an heir to an honor.",
      "If I were you, I would go. Everyone has a say.",
      "Did you read it? I didn't read it. Did he go? Everything I did made her angry.",
      "We need more smaller files, and then more faster disks.",
      "\"Stop!\" she shouted. \"Why?\" he asked.",
      "The people who live here have a garden.",
      "",
      " ",
      "\n\n\n",
  };
  for (const char* sample : right) {
    const std::string text = sample;
    IssueList issues(a);
    CHECK(proofreader.check(sv(text), ProofOptions(), &issues) == Status::Ok);
    if (!issues.empty()) show(text, found_in(issues, text));
    CHECK(issues.empty());
  }

  // Several issues in one text: all found, in the order of the text, and each kind can be switched off.
  const std::string mixed = "i think teh cat could of went, and  it are a apple.";
  IssueList issues(a);
  ProofOptions options;
  options.spell.suggestions = 1;
  CHECK(proofreader.check(sv(mixed), options, &issues) == Status::Ok);
  std::vector<Found> found = found_in(issues, mixed);
  bool spelling = false, pronoun = false, modal = false, space = false, article = false;
  uint32_t before = 0;
  for (const Found& f : found) {
    CHECK(f.start >= before);
    before = f.start;
    spelling |= f.rule == Rule::UnknownWord && f.text == "teh";
    pronoun |= f.rule == Rule::PronounI;
    modal |= f.rule == Rule::ModalOf;
    space |= f.rule == Rule::RepeatedSpace;
    article |= f.rule == Rule::IndefiniteArticle;
  }
  if (!(spelling && pronoun && modal && space && article)) show(mixed, found);
  CHECK(spelling && pronoun && modal && space && article);
  const uint32_t everything = issues.count();

  issues.clear();
  options.spelling = false;
  CHECK(proofreader.check(sv(mixed), options, &issues) == Status::Ok && issues.count() == everything - 1);
  for (const Issue& issue : issues) CHECK(issue.kind != IssueKind::Spelling);
  issues.clear();
  options.spelling = true;
  options.grammar = false;
  CHECK(proofreader.check(sv(mixed), options, &issues) == Status::Ok && issues.count() == 1 && issues[0].rule == Rule::UnknownWord);
  issues.clear();
  options.grammar = true;
  options.rules.rules.set(Rule::UnknownWord, false);
  CHECK(proofreader.check(sv(mixed), options, &issues) == Status::Ok && issues.count() == everything - 1);
  issues.clear();
  options.spelling = options.grammar = false;
  CHECK(proofreader.check(sv(mixed), options, &issues) == Status::Ok && issues.empty());
  WordList suggestions(a);
  CHECK(proofreader.suggest("teh", 3, &suggestions) == Status::Ok && suggestions.count() != 0 && suggestions[0] == "the");

  // Without a word list the checker still works (the rules that ask it whether a word exists decide without it).
  const english::EnglishGrammarChecker bare(a);
  issues.clear();
  CHECK(bare.check("He could of went. It are a apple.", GrammarOptions(), &issues) == Status::Ok && issues.count() >= 2);

  // Text that is not text: any bytes, and the marks the rules look at in every order.
  uint32_t seed = 4242;
  for (int round = 0; round < 400; ++round) {
    std::string noise;
    const uint32_t length = 1 + round % 80;
    for (uint32_t i = 0; i < length; ++i) {
      seed = seed * 1664525u + 1013904223u;
      const uint32_t pick = (seed >> 24) % 8;
      if (pick == 0) noise.push_back(static_cast<char>(seed >> 16));
      else if (pick < 4) noise += std::string(1, " .,;:!?()[]\"'-\n\xE2\x80"[(seed >> 16) % 17]);
      else noise += std::vector<const char*>{"a", "an", "the", "i", "of", "could", "went", "have", "more", "better", "he", "was", "cant", "3th", "A"}[(seed >> 16) % 15], noise += ' ';
    }
    issues.clear();
    CHECK(proofreader.check(sv(noise), ProofOptions(), &issues) == Status::Ok);
    (void)found_in(issues, noise);
  }
}

// --- the user dictionary -------------------------------------------------------------------------------------------------------------

void test_user_dictionary(TestAllocator& a) {
  UserDictionary user(a);
  CHECK(user.count() == 0 && !user.contains("word") && !user.contains(""));
  String saved(a);
  CHECK(user.save(&saved) && saved.view().empty());
  CHECK(user.remove("word") == Status::NotFound && user.clear() == Status::Ok);

  CHECK(user.add("mango") == Status::Ok && user.add("apple") == Status::Ok && user.add("Zed") == Status::Ok && user.add("banana") == Status::Ok);
  CHECK(user.add("apple") == Status::Ok && user.count() == 4);   // (once is enough)
  CHECK(user.contains("apple") && user.contains("banana") && user.contains("mango") && user.contains("Zed"));
  CHECK(!user.contains("Apple") && !user.contains("zed") && !user.contains("appl") && !user.contains("apples"));
  CHECK(user.add("caf\xC3\xA9") == Status::Ok && user.contains("cafe") && user.add("can\xE2\x80\x99t") == Status::Ok && user.contains("can't"));
  CHECK(user.add("") == Status::InvalidArgument && user.add("two words") == Status::InvalidArgument && user.add(" ") == Status::InvalidArgument);
  CHECK(user.add("\xD0\x9F\xD1\x80\xD0\xB8") == Status::InvalidArgument && user.add("bad\xFF") == Status::InvalidArgument);
  CHECK(user.add("line\nbreak") == Status::InvalidArgument);
  const std::string longest(kMaxWordBytes, 'q');
  CHECK(user.add(sv(longest)) == Status::Ok && user.contains(sv(longest)) && user.add(sv(longest + "q")) == Status::TooLong);
  CHECK(user.count() == 7);

  CHECK(user.save(&saved));
  std::string text = str(saved.view());
  CHECK(text == "Zed\napple\nbanana\ncafe\ncan't\nmango\n" + longest + "\n");
  CHECK(user.remove("banana") == Status::Ok && !user.contains("banana") && user.count() == 6 && user.remove("banana") == Status::NotFound);
  CHECK(user.remove("Zed") == Status::Ok && user.remove(sv(longest)) == Status::Ok && user.count() == 4 && user.contains("apple") && user.contains("mango"));
  CHECK(user.remove("two words") == Status::NotFound);

  // What was saved loads back; a file edited by hand is taken as far as it makes sense.
  UserDictionary second(a);
  CHECK(second.load(sv(text)) == Status::Ok && second.count() == 7 && second.contains("banana") && second.contains(sv(longest)));
  const std::string messy = "\r\n  pear  \r\nfig\n\nfig\ntwo words\n\xFF\xFE\nKiwi\n" + longest + "x\nlast";
  CHECK(second.load(sv(messy)) == Status::Ok && second.count() == 4);
  CHECK(second.contains("pear") && second.contains("fig") && second.contains("Kiwi") && second.contains("last") && !second.contains("banana"));
  CHECK(second.load("") == Status::Ok && second.count() == 0);
  CHECK(second.load(sv(text)) == Status::Ok && second.clear() == Status::Ok && second.count() == 0 && !second.contains("apple"));
  // Cut short and damaged: loads what is there, never more than was written.
  for (size_t length = 0; length <= text.size(); ++length) {
    CHECK(second.load(sv(text.substr(0, length))) == Status::Ok && second.count() <= 7);
  }
  for (size_t index = 0; index < text.size(); ++index) {
    for (uint32_t bit = 0; bit < 8; ++bit) {
      std::string flipped = text;
      flipped[index] = static_cast<char>(flipped[index] ^ (1 << bit));
      CHECK(second.load(sv(flipped)) == Status::Ok && second.count() <= 8);
      String again(a);
      CHECK(second.save(&again));
    }
  }

  // Many words: kept sorted, found by binary search, and full at kMaxWords.
  std::string many;
  for (uint32_t i = 0; i < UserDictionary::kMaxWords; ++i) {
    char name[16];
    uint32_t n = i * 2654435761u;   // (out of order)
    for (uint32_t k = 0; k < 8; ++k, n >>= 4) name[k] = static_cast<char>('a' + (n & 15));
    many.append(name, 8);
    many.push_back('\n');
  }
  UserDictionary big(a);
  CHECK(big.load(sv(many)) == Status::Ok && big.count() == UserDictionary::kMaxWords);
  CHECK(big.contains(sv(many.substr(0, 8))) && big.contains(sv(many.substr(9 * 40000, 8))) && !big.contains("zzzzzzzz"));
  CHECK(big.add("zzzzzzzz") == Status::TooLong && big.add(sv(many.substr(0, 8))) == Status::Ok);
  CHECK(big.remove(sv(many.substr(0, 8))) == Status::Ok && big.add("zzzzzzzz") == Status::Ok && big.contains("zzzzzzzz"));
  CHECK(big.save(&saved));
  StringView previous;
  uint32_t lines = 0;
  for (uint64_t at = 0; at + 9 <= saved.size(); at += 9, ++lines) {
    const StringView word = saved.view().substr(at, 8);
    CHECK(lines == 0 || previous < word);
    previous = word;
  }
  CHECK(lines == UserDictionary::kMaxWords);
  CHECK(big.load(sv(many + "oneMore\n")) == Status::TooLong && big.contains("zzzzzzzz"));   // (a failed load changes nothing)
}

// --- running out of memory -----------------------------------------------------------------------------------------------------------

// Runs `work` with the n-th allocation failing, for every n until it gets through: each run ends with Ok or OutOfMemory and leaks nothing.
template <class Work>
void starve(TestAllocator& a, const char* what, Work&& work) {
  bool finished = false;
  bool refused = false;
  for (int64_t n = 0; n < 5000 && !finished; ++n) {
    a.left = n;
    const Status status = work();
    a.left = -1;
    if (status != Status::Ok && status != Status::OutOfMemory) printf("  %s: status %d with %lld allocations\n", what, static_cast<int>(status), static_cast<long long>(n));
    CHECK(status == Status::Ok || status == Status::OutOfMemory);
    finished = status == Status::Ok;
    refused |= status == Status::OutOfMemory;
  }
  CHECK(finished);
  CHECK(refused);
}

void test_out_of_memory(TestAllocator& a, const WordGraph& words) {
  UserDictionary user(a);
  CHECK(user.add("Zorblax") == Status::Ok);
  const english::EnglishSpellChecker speller(a, words, &user);
  const english::EnglishGrammarChecker grammar(a, &words);
  const Proofreader proofreader(speller, grammar);
  const std::string text = "i think teh cat could of went, and  it are a apple (so they say. Zorblax recieve a 3th prize ,,and more better ones.";

  starve(a, "tokenize", [&] {
    List<Token> tokens(a);
    return tokenize(sv(text), &tokens);
  });
  starve(a, "proofread", [&] {
    IssueList issues(a);
    ProofOptions options;
    options.spell.suggestions = 4;
    const Status status = proofreader.check(sv(text), options, &issues);
    if (status == Status::Ok) CHECK(issues.count() >= 8);
    return status;
  });
  starve(a, "suggest", [&] {
    WordList out(a);
    const Status status = speller.suggest("recieve", 6, &out);
    if (status == Status::Ok) CHECK(out.count() != 0 && out[0] == "receive");
    return status;
  });
  starve(a, "add", [&] {
    const Status status = user.add("frobnicate");
    CHECK(user.contains("Zorblax") && user.contains("frobnicate") == (status == Status::Ok));
    return status;
  });
  starve(a, "remove", [&] {
    const Status status = user.remove("frobnicate");
    CHECK(user.contains("Zorblax") && user.contains("frobnicate") == (status != Status::Ok));
    return status;
  });
  starve(a, "load", [&] {
    const Status status = user.load("one\ntwo\nthree\n");
    CHECK(status == Status::Ok ? (user.count() == 3 && user.contains("two")) : (user.count() == 1 && user.contains("Zorblax")));
    if (status == Status::Ok) {
      a.left = -1;
      CHECK(user.load("Zorblax\n") == Status::Ok);
    }
    return status;
  });
  starve(a, "save", [&] {
    String out(a);
    return user.save(&out) ? Status::Ok : Status::OutOfMemory;
  });

  a.left = 0;
  WordList list(a);
  CHECK(!list.add("word") && list.empty());
  IssueList issues(a);
  CHECK(!issues.add(TextRange{0, 1}, Rule::ModalOf, "message", "replacement") && issues.empty());
  a.left = -1;
}

// --- the service ---------------------------------------------------------------------------------------------------------------------

void test_service(TestAllocator& a) {
  CHECK(service() == nullptr);
  ProofingService proofing_service(a);
  CHECK(!proofing_service.started() && proofing_service.default_proofreader() == nullptr && proofing_service.proofreader("en-US") == nullptr);
  CHECK(proofing_service.language_count() == 0 && proofing_service.language(0).empty() && proofing_service.word_count("en") == 0);
  CHECK(proofing_service.start() == Status::Ok && proofing_service.started());
  set_service(&proofing_service);
  CHECK(service() == &proofing_service);

  CHECK(proofing_service.language_count() == 1 && proofing_service.language(0) == "en-US" && proofing_service.language(1).empty());
  CHECK(proofing_service.word_count("en-US") > 150000 && proofing_service.word_count("de") == 0);
  const Proofreader* reader = service()->proofreader("en");
  CHECK(reader != nullptr && reader == proofing_service.default_proofreader() && proofing_service.proofreader("en_US") == reader);
  CHECK(proofing_service.proofreader("en-GB") == nullptr && proofing_service.proofreader("fr") == nullptr && proofing_service.proofreader("") == nullptr);
  if (!reader) return;

  const std::string text = "Zorblax could of went.";
  IssueList issues(a);
  CHECK(reader->check(sv(text), ProofOptions(), &issues) == Status::Ok && issues.count() == 2);   // the name and "of"

  // The user's words are kept in the layout's file and read back by another instance.
  filesystem::RamFileSystem files(a);
  CHECK(proofing_service.load_user_dictionary(files) == Status::NotFound);
  CHECK(proofing_service.add_word("Zorblax", &files) == Status::Ok && proofing_service.add_word("frobnicate", nullptr) == Status::Ok);
  CHECK(proofing_service.add_word("two words", &files) == Status::InvalidArgument);
  issues.clear();
  CHECK(reader->check(sv(text), ProofOptions(), &issues) == Status::Ok && issues.count() == 1 && issues[0].rule == Rule::ModalOf);
  filesystem::DirectoryEntry entry;
  CHECK(files.stat(StringView(filesystem::layout::kProofingFolder), &entry) == filesystem::Status::Ok);
  CHECK(files.stat(StringView(filesystem::layout::kUserDictionary), &entry) == filesystem::Status::Ok);
  CHECK(StringView(filesystem::layout::kUserDictionary) == "/AppStore/Proofing/user-words.txt");

  {
    ProofingService other(a);
    CHECK(other.start() == Status::Ok && other.load_user_dictionary(files) == Status::Ok);
    CHECK(other.user_dictionary().count() == 1 && other.user_dictionary().contains("Zorblax"));   // (frobnicate was not saved)
  }
  CHECK(proofing_service.save_user_dictionary(files) == Status::Ok);
  CHECK(proofing_service.remove_word("Zorblax", &files) == Status::Ok && proofing_service.remove_word("Zorblax", &files) == Status::NotFound);
  {
    ProofingService other(a);
    CHECK(other.start() == Status::Ok && other.load_user_dictionary(files) == Status::Ok);
    CHECK(other.user_dictionary().count() == 1 && other.user_dictionary().contains("frobnicate"));
  }
  // An empty file is an empty dictionary; one that is too large is refused and changes nothing.
  CHECK(proofing_service.remove_word("frobnicate", &files) == Status::Ok && proofing_service.load_user_dictionary(files) == Status::Ok);
  CHECK(proofing_service.user_dictionary().count() == 0);
  CHECK(proofing_service.add_word("keeper", nullptr) == Status::Ok);
  {
    UniquePointer<filesystem::IFile> file;
    CHECK(files.open_file(StringView(filesystem::layout::kUserDictionary), filesystem::OpenMode::CreateTruncate, &file) == filesystem::Status::Ok);
    const std::string large(ProofingService::kMaxUserDictionaryBytes + 1, 'a');
    uint64_t put = 0;
    CHECK(file && file->write(0, ConstByteView(reinterpret_cast<const uint8_t*>(large.data()), large.size()), &put) == filesystem::Status::Ok);
  }
  CHECK(proofing_service.load_user_dictionary(files) == Status::TooLong && proofing_service.user_dictionary().contains("keeper"));

  set_service(nullptr);
  CHECK(service() == nullptr);
}

}  // namespace

int main() {
  TestAllocator a;
  WordGraph words;
  CHECK(words.open(english::us_word_graph()) == Status::Ok);
  if (!words.is_open()) return 1;

  test_types(a);
  test_scanner(a);
  test_graph();
  test_english_words(words);
  test_spelling(a, words);
  test_grammar(a, words);
  test_user_dictionary(a);
  test_out_of_memory(a, words);
  test_service(a);

  if (g_failed) {
    printf("ProofingTest: %d checks FAILED\n", g_failed);
    return 1;
  }
  printf("ProofingTest: all checks passed\n");
  return 0;
}
