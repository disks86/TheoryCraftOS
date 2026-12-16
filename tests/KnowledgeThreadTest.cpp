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
// The Knowledge Base with real threads (tests/HostThreads.cpp), checked with the address sanitizer and ThreadSanitizer: the service downloads, searches, reads
// pages and deletes while its state is read from elsewhere; and it ends in the middle of all that.
#include <stdlib.h>
#include <atomic>
#include <chrono>
#include <thread>
#include "FileSystem/Ram/RamFileSystem.hpp"
#include "Knowledge/ArchivePages.hpp"
#include "Knowledge/KnowledgeService.hpp"
#include "KnowledgeTestData.hpp"

using namespace knowledge;

namespace {

struct TestAllocator final : allocators::IAllocator {
  std::atomic<int> live{0};
  void* allocate(uint64_t size) override { ++live; return malloc(size ? size : 1); }
  void* allocate_aligned(uint64_t size, uint64_t) override { return allocate(size); }
  void deallocate(void* p) override { if (p) { --live; free(p); } }
} g_a;

std::atomic<int> g_failed{0}, g_checks{0};      // (counted by several threads)
#define CHECK(x) do { ++g_checks; if (!(x)) { ++g_failed; printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #x); } } while (0)

StringView view(const std::string& s) { return StringView(s.data(), s.size()); }

const Clock kClock{[](void*) { return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count()); },
                   [](void*, uint32_t ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms < 5 ? ms : 5)); }, nullptr};

bool wait(KnowledgeService& s, uint32_t seconds) {
  for (uint32_t i = 0; i < seconds * 100; ++i) {
    KnowledgeStatus now(g_a);
    if (s.status(&now) && now.job.empty() && now.waiting == 0 && !now.searching && !now.asking && i > 2) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return false;
}

uint64_t books(KnowledgeService& s) {
  uint64_t n = 0;
  s.with_books([&](ArrayView<const UniquePointer<KnowledgeRecord>> b) {
    for (const auto& r : b) n += r->finished;
  });
  return n;
}

void whole(bool cut_short) {
  filesystem::RamFileSystem files(g_a);
  for (const char* folder : {"/Desktop", "/Desktop/Documents", "/AppStore"}) CHECK(files.create_directory(folder) == filesystem::Status::Ok);
  map_test::Server server, lists;      // (each used by one thread of the service)
  std::vector<knowledge_test::Published> all;
  for (const char* id : {"first_en", "second_en", "third_en", "fourth_en"})
    all.push_back({id, "2026-01", id, knowledge_test::publish(g_a, server, id, "2026-01", id, knowledge_test::field_guide()), knowledge_test::field_guide().size()});
  server.during = [](uint64_t) { std::this_thread::sleep_for(std::chrono::microseconds(200)); };
  lists.files[kCollectionsUrl] = knowledge_test::collections("Medicine", all);
  lists.files[kWikipediaUrl] = "{\"options\":[{\"id\":\"top\",\"name\":\"Top\",\"description\":\"d\",\"size_mb\":300,\"url\":\"https://x.org/wikipedia_en_top_2026-02.zim\",\"version\":\"2026-02\"}]}";
  std::atomic<uint32_t> changes{0};
  KnowledgeHost host;
  host.files = &files, host.network = &server, host.lists = &lists, host.clock = kClock;
  host.changed = [](void* c) { ++*static_cast<std::atomic<uint32_t>*>(c); }, host.context = &changes;
  KnowledgeService s(g_a, host);
  s.start();
  CHECK(s.refresh_offers() && wait(s, 20) && s.download("first_en") && wait(s, 20) && books(s) == 1 && changes > 0);
  String burns(g_a);
  CHECK(s.search("burns", "") && wait(s, 20));
  s.with_found([&](ArrayView<const UniquePointer<FoundPage>> f) { CHECK(!f.empty() && burns.assign(f[0]->address)); });

  std::atomic<bool> stop{false};
  ArchivePages pages(s, g_a);
  std::thread reader([&] {      // the page view, which asks from several threads
    while (!stop) {
      browser::PageResult r(g_a);
      CHECK(pages.fetch(burns, &r) && (r.status == 200 || r.status == 410));
    }
  });
  std::thread window([&] {
    while (!stop) {
      KnowledgeStatus now(g_a);
      CHECK(s.status(&now));
      uint64_t length = 0;
      s.with_everything([&](auto here, auto offers, auto library, const auto& waiting) {
        for (const auto& r : here) length += r->title.size();
        for (const auto& o : offers) length += o->title.size() + waiting(o->id.view());
        length += library.size();
      });
      s.with_found([&](ArrayView<const UniquePointer<FoundPage>> f) {
        for (const auto& p : f) length += p->excerpt.size();
      });
      (void)s.has_bookmark(burns);
      std::this_thread::sleep_for(std::chrono::microseconds(500));
    }
  });
  CHECK(s.download_set("Medicine", Tier::Comprehensive) == 3);
  for (int i = 0; i < 60; ++i) {
    CHECK(s.search(i % 2 ? "burn water" : "tea leaves", i % 3 ? "" : "first_en_2026-01"));
    if (i % 9 == 0) (void)s.toggle_bookmark("Burns", burns);
    if (i % 20 == 5) CHECK(s.refresh_offers());
    if (i == 30) s.cancel();
    if (i == 40) (void)s.remove("first_en_2026-01");
    if (cut_short && i == 20) break;
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  if (!cut_short) {
    CHECK(wait(s, 60));
    for (const char* id : {"first_en", "second_en", "third_en", "fourth_en"}) (void)s.download(id);      // (the one that was cancelled goes on)
    CHECK(wait(s, 60) && books(s) == 4);
  }
  stop = true;
  reader.join(), window.join();
  if (cut_short) (void)s.download_set("Medicine", Tier::Comprehensive), (void)s.search("leaves", "");      // (and it ends with that going on)
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  whole(false);
  for (int i = 0; i < 5; ++i) whole(true);
  CHECK(g_a.live == 0);
  if (g_failed) return printf("KnowledgeThreadTest: %d of %d checks FAILED\n", g_failed.load(), g_checks.load()), 1;
  printf("KnowledgeThreadTest: all %d checks passed\n", g_checks.load());
  return 0;
}
