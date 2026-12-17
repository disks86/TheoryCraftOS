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
// Education with real threads (tests/HostThreads.cpp), checked with the address sanitizer and ThreadSanitizer: the service downloads while its state is read,
// pages are opened, answers are reported, learners come and go, and things are deleted; and it ends in the middle of all that and goes on the next time.
#include <stdlib.h>
#include <atomic>
#include <chrono>
#include <thread>
#include "EducationTestData.hpp"

using namespace education;
using namespace edutest;

namespace {

struct TestAllocator final : allocators::IAllocator {
  std::atomic<int> live{0};
  void* allocate(uint64_t size) override { ++live; return malloc(size ? size : 1); }
  void* allocate_aligned(uint64_t size, uint64_t) override { return allocate(size); }
  void deallocate(void* p) override { if (p) { --live; free(p); } }
} g_a;

std::atomic<int> g_failed{0}, g_checks{0};
#define CHECK(x) do { ++g_checks; if (!(x)) { ++g_failed; printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #x); } } while (0)

const Clock kClock{[](void*) { return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count()); },
                   [](void*, uint32_t ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms < 5 ? ms : 5)); }, nullptr};

EducationHost host(filesystem::IFileSystem& files, FakeStudio& studio, FakeStudio& lists, std::atomic<uint32_t>& told) {
  EducationHost h;
  h.files = &files;
  h.network = &studio;
  h.lists = &lists;
  h.clock = kClock;
  h.today = [](void*) { return uint64_t{1700000000}; };
  h.changed = [](void* c) { ++*static_cast<std::atomic<uint32_t>*>(c); };
  h.context = &told;
  return h;
}

bool wait(CourseService& s, uint32_t seconds) {
  for (uint32_t i = 0; i < seconds * 100; ++i) {
    EducationStatus now(g_a);
    if (s.status(&now) && now.job.empty() && (now.waiting == 0 || now.stopped) && !now.asking && i > 2) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return false;
}

void busy() {
  filesystem::RamFileSystem files(g_a);
  FakeStudio studio, lists;
  School school(g_a);
  std::atomic<uint32_t> told{0};
  school.serve(g_a, &studio);
  lists.put("/api/public/v1/channels", "[{\"id\": \"" + school.channel + "\", \"name\": \"School\", \"version\": 1}]");
  CourseService s(g_a, host(files, studio, lists, told));
  s.start();
  CoursePages pages(s, g_a);
  CHECK(wait(s, 20) && s.add_channel(parsed(school.channel), "School") && s.refresh_offers() && wait(s, 20) && s.channel(parsed(school.channel)));
  studio.slow_us = 200;
  std::atomic<bool> stop{false};
  std::thread reader([&] {
    while (!stop) {
      EducationStatus now(g_a);
      LearnerList people(g_a);
      List<Lesson> list(g_a);
      CHECK(s.status(&now) && s.learners(&people) && s.search("add", &list) && s.recent(&list));
      if (const auto c = s.channel(parsed(school.channel))) CHECK(s.amount(*c, 0).things == 8);
      s.with_offers([](ArrayView<const UniquePointer<ChannelOffer>> o) { CHECK(o.size() == 1); });
    }
  });
  std::thread learner([&] {
    const std::string exercise = "https://" + school.exercise + ".lesson.internal", attempt = exercise + "/attempt", page = exercise + "/", app = "https://" + school.app + ".app.internal/index.html", answer = R"({"correct": true})";
    while (!stop) {
      browser::NetRequest q;
      browser::NetResponse r(g_a);
      q.url = view(page);
      CHECK(pages.exchange(q, &r) && (r.status == 200 || r.status == 404));
      q.url = view(app);
      CHECK(pages.exchange(q, &r) && (r.status == 200 || r.status == 404));
      q.method = "POST", q.url = view(attempt), q.initiator = view(exercise), q.body = view(answer).bytes();
      CHECK(pages.exchange(q, &r) && r.status == 200);
    }
  });
  std::thread people([&] {
    while (!stop) {
      const Id first = s.learner();
      Id ann;
      CHECK(s.add_learner("Ann", &ann) && s.rename_learner(ann, "Anna") && s.choose_learner(first) && s.remove_learner(ann));
    }
  });
  std::thread teacher([&] {
    const auto c = s.channel(parsed(school.channel));
    while (!stop) {
      Id room, lesson, quiz;
      uint32_t added = 0;
      const Id who = s.learner();
      CHECK(s.add_class("Class", &room) && s.add_plan(room, "Lesson", false, &lesson) && s.add_plan(room, "Quiz", true, &quiz) && s.add_to_plan(lesson, {c, 0}, &added) && s.add_to_plan(quiz, {c, 0}, &added));
      (void)s.set_member(room, who, true);      // (somebody else may have been deleted meanwhile)
      CHECK(s.give(lesson) == CourseService::Given::Ok);
      (void)s.give(quiz);      // (its exercise may not be here)
      AssignedList given(g_a);
      PlanList plans(g_a);
      ReportList lines(g_a);
      CHECK(s.assigned(&given) && s.plans(room, &plans) && plans.count() == 2 && s.report_learners(lesson, &lines) && s.report_parts(quiz, &lines));
      (void)s.quiz_answer(quiz, 0, true);
      (void)s.quiz_finish(quiz);
      CHECK(s.remove_plan(quiz) && s.remove_class(room));
    }
  });
  const auto c = s.channel(parsed(school.channel));
  for (int round = 0; round < 6; ++round) {
    (void)s.download(*c, c->find(parsed(school.maths)));
    (void)s.download(*c, c->find(parsed(school.reading)));
    std::this_thread::sleep_for(std::chrono::milliseconds(15));
    if (round & 1) s.cancel();
    CHECK(wait(s, 30));
    pages.let_go();
    (void)s.remove(*c, c->find(parsed(school.maths)));
  }
  stop = true;
  reader.join(), learner.join(), people.join(), teacher.join();
  (void)s.download(*c, 0);
  CHECK(wait(s, 30) && s.amount(*c, 0).here == 8 && told > 0);
}

// The computer is switched off in the middle of a download, as often as it takes.
void endings() {
  filesystem::RamFileSystem files(g_a);
  FakeStudio studio, lists;
  School school(g_a);
  std::atomic<uint32_t> told{0};
  school.serve(g_a, &studio);
  studio.slow_us = 500;
  for (int round = 0; round < 200; ++round) {
    CourseService s(g_a, host(files, studio, lists, told));
    s.start();
    SharedPointer<Channel> c;
    for (int i = 0; i < 20 && !c; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(2)), c = s.channel(parsed(school.channel));      // (it is read on a thread)
    if (round == 0) CHECK(s.add_channel(parsed(school.channel), "School"));
    if (!s.resume() && c) (void)s.download(*c, 0);
    std::this_thread::sleep_for(std::chrono::milliseconds(round * 2));
    if (c && s.amount(*c, 0).here == 8) return;
  }
  CHECK(!"it never came to an end");
}

}  // namespace

int main() {
  busy();
  endings();
  for (int i = 0; i < 300 && g_a.live; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
  CHECK(ChannelMaker::failures == 0);
  CHECK(g_a.live == 0);
  printf("%d checks, %d failed\n", g_checks.load(), g_failed.load());
  return g_failed != 0;
}
