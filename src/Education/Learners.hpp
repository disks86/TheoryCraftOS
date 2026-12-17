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

// Who learns on this computer, and how far each one is. Every learner has a file with one entry for each thing worked on, known by its content number, so that it
// counts wherever the same thing is (the same exercise in two courses, or in a newer version of one). Not for use from several threads at once: CourseService
// locks.
#pragma once
#include <stdint.h>
#include "Education/Channel.hpp"
#include "Education/Classroom.hpp"
#include "FileSystem/IFileSystem.hpp"
#include "ObjectContainer/Dictionary.hpp"
#include "Utility/UniquePointer.hpp"

namespace education {

// How far one thing is.
struct Study {
  static constexpr uint32_t kRecent = 64;
  static constexpr uint16_t kWhole = 1000;
  uint16_t part = 0;             // of kWhole
  bool complete = false;         // stays so, whatever comes after
  uint64_t recent = 0;           // the last answers, the newest in the lowest bit: 1 for a right one
  uint32_t answers = 0, right = 0;
  uint32_t seconds = 0;          // spent on it
  uint32_t place = 0;            // where to go on: a second of a video, a page
  uint64_t last = 0;             // when, in seconds since 1970; 0: not known

  uint32_t recent_count() const { return answers < kRecent ? answers : kRecent; }
  // An answer to a question of an exercise: the first try, right if it was right without help.
  void answer(bool correct, const Mastery& goal);
  // `seconds` more of a video or a recording that has `length` (0: not known) were played.
  void played(uint32_t more, uint32_t length);
  // `seen` of `pages` were read.
  void read(uint32_t seen, uint32_t pages);
  // Something without an end of its own: it counts as done after a while.
  void used(uint32_t more);
  void finish() { part = kWhole, complete = true; }

 private:
  void reach(uint64_t done, uint64_t of, uint64_t enough);
};

class Learner {
 public:
  static constexpr uint32_t kMaxName = 60, kMaxStudies = 200000, kMaxQuizzes = 20000;
  Learner(allocators::IAllocator& a, const Id& id) : allocator_(a), id_(id), name_(a), studies_(a), quizzes_(a) {}
  const Id& id() const { return id_; }
  StringView name() const { return name_; }
  // Without blanks around it, and not longer than kMaxName. False if nothing is left.
  [[nodiscard]] bool rename(StringView name);

  const Study* find(const Id& content) const { return studies_.find(content); }
  // A new one if there is none; null if memory ran out or there are too many.
  Study* study(const Id& content);
  uint64_t count() const { return studies_.count(); }
  template <class F>
  void for_each(F&& use) const {
    for (const auto& e : studies_) use(e.key, e.value);
  }
  void forget(const Id& content) { (void)studies_.remove(content); }

  // The quizzes of a teacher's, by their numbers.
  const QuizTry* find_quiz(const Id& quiz) const { return quizzes_.find(quiz); }
  // A new one if there is none; null if memory ran out or there are too many.
  QuizTry* quiz(const Id& id);
  // Whether there was one.
  bool forget_quiz(const Id& quiz) { return quizzes_.find(quiz) && quizzes_.remove(quiz); }

  // What is written into its file.
  [[nodiscard]] bool write(String* text) const;
  [[nodiscard]] bool load(filesystem::IFileSystem& files);
  [[nodiscard]] static bool path_of(const Id& id, String* out);

 private:
  allocators::IAllocator& allocator_;
  Id id_;
  String name_;
  Dictionary<Id, Study, IdHash> studies_;
  Dictionary<Id, QuizTry, IdHash> quizzes_;
};

// The numbers of all learners that have a file.
[[nodiscard]] bool list_learners(filesystem::IFileSystem& files, List<Id>* out);

}  // namespace education
