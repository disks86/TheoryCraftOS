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

// Host test of the proofing module on several threads: applications check text (spelling, grammar, suggestions) while others teach the
// shared user dictionary words and take them away again. The readers never block and must always see a whole dictionary: a word that is
// there for the whole run is found by every lookup, and a block a reader is still searching is not freed (RCU). Built twice by
// tests/run_host_tests.sh ProofingThreadTest: with the address sanitizer and with ThreadSanitizer.

#include <stdio.h>
#include <stdlib.h>

#include <atomic>
#include <string>
#include <thread>
#include <vector>

#include "Proofing/English/EnglishGrammarChecker.hpp"
#include "Proofing/English/EnglishSpellChecker.hpp"
#include "Proofing/English/EnglishUsWords.hpp"
#include "Proofing/Proofreader.hpp"

using namespace proofing;

static std::atomic<int> g_failed{0};
#define CHECK(cond) do { if (!(cond)) { printf("FAILED line %d: %s\n", __LINE__, #cond); ++g_failed; } } while (0)

[[noreturn]] void bounds_violation(const char* what, uint64_t index, uint64_t size) {
  printf("BOUNDS VIOLATION: %s (index %llu, size %llu)\n", what, static_cast<unsigned long long>(index), static_cast<unsigned long long>(size));
  abort();
}

// The scheduler is not part of this test: hand out a core number per thread, so readers spread over the RCU shards.
namespace {
std::atomic<uint32_t> g_next_core{1};
thread_local uint32_t t_core = ~uint32_t{0};
}  // namespace
uint32_t kernel::current_core() {
  if (t_core == ~uint32_t{0}) t_core = g_next_core++;
  return t_core;
}

namespace {

struct TestAllocator final : allocators::IAllocator {
  std::atomic<int64_t> live{0};
  void* allocate(uint64_t n) override {
    if (n == 0) return nullptr;
    ++live;
    return malloc(n);
  }
  void* allocate_aligned(uint64_t n, uint64_t a) override {
    if (n == 0) return nullptr;
    const uint64_t align = a < 16 ? 16 : a;
    ++live;
    return aligned_alloc(align, (n + align - 1) / align * align);
  }
  void deallocate(void* p) override {
    if (!p) return;
    --live;
    free(p);
  }
};

StringView sv(const std::string& s) { return StringView(s.data(), s.size()); }

std::string coined(uint32_t writer, uint32_t n) {
  std::string word = writer == 0 ? "zorb" : "quux";
  for (uint32_t k = 0; k < 3; ++k, n /= 26) word.push_back(static_cast<char>('a' + n % 26));
  return word;
}

}  // namespace

int main() {
  TestAllocator a;
  {
    WordGraph words;
    CHECK(words.open(english::us_word_graph()) == Status::Ok);
    if (!words.is_open()) return 1;
    UserDictionary user(a);
    const english::EnglishSpellChecker speller(a, words, &user);
    const english::EnglishGrammarChecker grammar(a, &words);
    const Proofreader proofreader(speller, grammar);

    // These stay for the whole run; the writers add and remove others around them.
    const char* const kept[] = {"Aardwolfian", "mmmiddle", "zzzlast"};
    for (const char* word : kept) CHECK(user.add(word) == Status::Ok);

    const uint32_t kReaders = 4, kWriters = 2, kRounds = 400;
    std::atomic<bool> done{false};
    std::atomic<uint64_t> checks{0};
    std::vector<std::thread> threads;

    for (uint32_t r = 0; r < kReaders; ++r) {
      threads.emplace_back([&, r] {
        const std::string text = "Aardwolfian could of went to mmmiddle and zzzlast, becuase teh zorbaaa is a apple.";
        uint64_t mine = 0;
        while (!done.load(std::memory_order_relaxed) || mine < 20) {
          for (const char* word : kept) CHECK(user.contains(word));
          CHECK(!user.contains("neverthere"));
          const uint32_t count = user.count();
          CHECK(count >= 3 && count <= 3 + kWriters * 8);

          IssueList issues(a);
          ProofOptions options;
          options.spell.suggestions = r & 1 ? 3 : 0;
          CHECK(proofreader.check(sv(text), options, &issues) == Status::Ok);
          bool becuase = false, teh = false, modal = false, article = false;
          for (const Issue& issue : issues) {
            const std::string flagged = text.substr(issue.range.start, issue.range.length);
            // (the words that stay are never reported, whatever the writers are doing)
            CHECK(flagged != "Aardwolfian" && flagged != "mmmiddle" && flagged != "zzzlast");
            becuase |= flagged == "becuase" && (options.spell.suggestions == 0 || issues.replacement(issue, 0) == "because");
            teh |= flagged == "teh";
            modal |= issue.rule == Rule::ModalOf;
            article |= issue.rule == Rule::IndefiniteArticle;
          }
          CHECK(becuase && teh && modal && article);

          String saved(a);
          CHECK(user.save(&saved));
          // A snapshot is whole: sorted lines, the kept words among them.
          StringView previous;
          uint32_t lines = 0, found = 0;
          uint64_t at = 0;
          const StringView all = saved.view();
          for (uint64_t i = 0; i < all.size(); ++i) {
            if (all[i] != '\n') continue;
            const StringView line = all.substr(at, i - at);
            CHECK(lines == 0 || previous < line);
            for (const char* word : kept) found += line == word;
            previous = line;
            at = i + 1;
            ++lines;
          }
          CHECK(at == all.size() && found == 3 && lines >= 3);
          ++mine;
        }
        checks += mine;
      });
    }
    for (uint32_t w = 0; w < kWriters; ++w) {
      threads.emplace_back([&, w] {
        for (uint32_t round = 0; round < kRounds; ++round) {
          // Up to eight words of this writer's are in at a time.
          const std::string added = coined(w, round);
          CHECK(user.add(sv(added)) == Status::Ok);
          CHECK(user.contains(sv(added)) && speller.is_correct(sv(added)));
          if (round >= 7) {
            const std::string removed = coined(w, round - 7);
            CHECK(user.remove(sv(removed)) == Status::Ok);
            CHECK(!user.contains(sv(removed)) && user.remove(sv(removed)) == Status::NotFound);
          }
        }
      });
    }
    for (uint32_t w = 0; w < kWriters; ++w) threads[kReaders + w].join();
    done = true;
    for (uint32_t r = 0; r < kReaders; ++r) threads[r].join();

    CHECK(checks.load() >= kReaders * 20);
    CHECK(user.count() == 3 + kWriters * 7);
    CHECK(user.clear() == Status::Ok && user.count() == 0);
  }
  // Every block that was retired has been freed by the time the dictionary is gone.
  CHECK(a.live.load() == 0);

  if (g_failed) {
    printf("ProofingThreadTest: %d checks FAILED\n", g_failed.load());
    return 1;
  }
  printf("ProofingThreadTest: all checks passed\n");
  return 0;
}
