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
//
// What a teacher puts together: classes of learners, lessons (things of the courses in an order of the teacher's) and quizzes (questions of exercises), as in
// Kolibri. Everything is on this computer, in one file; what a learner answered is in the learner's own file (Learners.hpp). Not for use from several threads at
// once: CourseService locks.
#pragma once
#include <stdint.h>
#include "Education/Channel.hpp"
#include "FileSystem/IFileSystem.hpp"
#include "Utility/UniquePointer.hpp"

namespace education {

// How far a learner is with a quiz: which questions have an answer, and which of those are right.
struct QuizTry {
  static constexpr uint32_t kMaxQuestions = 64;
  uint64_t answered = 0, right = 0;      // question n is bit n
  uint64_t begun = 0, finished = 0;      // seconds since 1970; 0: not (yet)
  bool handed_in = false;
  uint32_t answers() const { return static_cast<uint32_t>(__builtin_popcountll(answered)); }
  uint32_t score() const { return static_cast<uint32_t>(__builtin_popcountll(answered & right)); }
};

enum class Stage : uint8_t {
  Draft,       // only the teacher sees it
  Given,       // the class works on it
  Closed,      // a lesson is not shown any more, a quiz takes no more answers
};

// A thing in a lesson, or an exercise whose questions a quiz has. Its name stays readable when its course is deleted.
struct PlanPart {
  explicit PlanPart(allocators::IAllocator& a) : title(a) {}
  Id node, content;
  Kind kind = Kind::Other;
  String title;
};
struct QuizQuestion {
  explicit QuizQuestion(allocators::IAllocator& a) : item(a) {}
  uint32_t part = 0;       // the exercise it is from
  String item;             // its name there
};

// A lesson or a quiz.
struct Plan {
  static constexpr uint32_t kMaxParts = 300;
  explicit Plan(allocators::IAllocator& a) : title(a), parts(a), questions(a) {}
  Id id;
  String title;
  bool quiz = false;
  Stage stage = Stage::Draft;
  uint32_t wanted = 10;                             // how many questions a quiz is to have
  List<UniquePointer<PlanPart>> parts;
  List<UniquePointer<QuizQuestion>> questions;      // chosen when the quiz is given for the first time; they stay

  uint32_t all_questions() const { return questions.count() ? static_cast<uint32_t>(questions.count()) : wanted; }
  const PlanPart* find(const Id& node) const;
};

struct SchoolClass {
  static constexpr uint32_t kMaxPlans = 1000;
  explicit SchoolClass(allocators::IAllocator& a) : name(a), members(a), plans(a) {}
  Id id;
  String name;
  List<Id> members;
  List<UniquePointer<Plan>> plans;      // the newest last
  bool has(const Id& learner) const;
  Plan* plan(const Id& id);
};

class Classroom {
 public:
  static constexpr uint32_t kMaxClasses = 200, kMaxName = 80;
  explicit Classroom(allocators::IAllocator& a) : allocator_(a), classes_(a) {}
  List<UniquePointer<SchoolClass>>& classes() { return classes_; }
  const List<UniquePointer<SchoolClass>>& classes() const { return classes_; }
  SchoolClass* find(const Id& id);
  // The plan wherever it is; `of` (may be null) is its class.
  Plan* plan(const Id& id, SchoolClass** of);

  [[nodiscard]] bool write(String* text) const;
  // Takes what is readable of the text; what is not is left out.
  [[nodiscard]] bool read(StringView text);

 private:
  allocators::IAllocator& allocator_;
  List<UniquePointer<SchoolClass>> classes_;
};

// Without blanks around it, cut to kMaxName bytes between two characters. False if nothing is left.
[[nodiscard]] bool assign_name(StringView name, uint32_t most, String* out);

}  // namespace education
