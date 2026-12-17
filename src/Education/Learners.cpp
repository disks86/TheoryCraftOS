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
#include "Education/Learners.hpp"
#include "Ai/Value.hpp"
#include "Education/CourseStore.hpp"
#include "FileSystem/SystemLayout.hpp"

namespace education {

namespace layout = filesystem::layout;
using filesystem::Status;

namespace {
constexpr uint64_t kMaxBytes = 128u << 20;
constexpr uint32_t kEnoughMinutes = 5;
constexpr StringView kEnding = ".json";

uint32_t small(const ai::Value& v) {
  const int64_t n = v.as_int();
  return n > 0 && n < int64_t{0xFFFFFFFF} ? static_cast<uint32_t>(n) : 0;
}
uint32_t add(uint32_t a, uint32_t b) { return b > 0xFFFFFFFFu - a ? 0xFFFFFFFFu : a + b; }
}  // namespace

void Study::reach(uint64_t done, uint64_t of, uint64_t enough) {
  const uint64_t now = done >= of ? kWhole : done * kWhole / of;
  part = now > part ? static_cast<uint16_t>(now) : part;
  if (done >= enough) finish();
}

void Study::answer(bool correct, const Mastery& goal) {
  recent = recent << 1 | correct;
  answers = add(answers, 1);
  right = add(right, correct);
  // (an exercise may ask for more than are remembered: then for all of those)
  const uint32_t wanted = goal.right ? goal.right : 1, of = goal.of > kRecent ? kRecent : goal.of < wanted ? wanted : goal.of, needed = wanted > of ? of : wanted;
  const uint32_t among = of < recent_count() ? of : recent_count();
  const uint64_t mask = among >= 64 ? ~uint64_t{0} : (uint64_t{1} << among) - 1;
  const uint32_t have = static_cast<uint32_t>(__builtin_popcountll(recent & mask));
  // What counts is how it stands now, not how it once stood: after wrong answers there is more to do.
  if (!complete) part = static_cast<uint16_t>(have >= needed ? kWhole : have * kWhole / needed);
  if (have >= needed) finish();
}

void Study::played(uint32_t more, uint32_t length) {
  seconds = add(seconds, more);
  if (length) reach(seconds, length, uint64_t{length} * 9 / 10);      // (titles and credits need not be seen)
}

void Study::read(uint32_t seen, uint32_t pages) {
  if (pages) reach(seen, pages, pages);
}

void Study::used(uint32_t more) {
  seconds = add(seconds, more);
  reach(seconds, kEnoughMinutes * 60, kEnoughMinutes * 60);
}

bool Learner::rename(StringView name) { return assign_name(name, kMaxName, &name_); }

Study* Learner::study(const Id& content) {
  if (Study* s = studies_.find(content)) return s;
  return studies_.count() < kMaxStudies && studies_.put(content, Study()) ? studies_.find(content) : nullptr;
}

QuizTry* Learner::quiz(const Id& id) {
  if (QuizTry* t = quizzes_.find(id)) return t;
  return quizzes_.count() < kMaxQuizzes && quizzes_.put(id, QuizTry()) ? quizzes_.find(id) : nullptr;
}

bool Learner::path_of(const Id& id, String* out) { return out->assign(layout::kEducationLearners) && out->push_back('/') && append_id(id, out) && out->append(kEnding); }

bool Learner::write(String* text) const {
  ai::Value all = ai::Value::object(allocator_), list = ai::Value::array(allocator_);
  String digits(allocator_);
  for (const auto& e : studies_) {
    const Study& s = e.value;
    ai::Value one = ai::Value::object(allocator_);
    digits.clear();
    if (!append_id(e.key, &digits) || !one.set_text("content", digits) || !one.set("part", ai::Value::integer(s.part)) || !one.set("complete", ai::Value::boolean(s.complete)) ||
        !one.set("seconds", ai::Value::integer(s.seconds)) || !one.set("place", ai::Value::integer(s.place)) || !one.set("last", ai::Value::integer(static_cast<int64_t>(s.last)))) [[unlikely]] return false;
    if (s.answers) {      // "1101": the newest at the end
      String recent(allocator_);
      for (uint32_t i = s.recent_count(); i-- > 0;)
        if (!recent.push_back(s.recent >> i & 1 ? '1' : '0')) [[unlikely]] return false;
      if (!one.set_text("recent", recent) || !one.set("answers", ai::Value::integer(s.answers)) || !one.set("right", ai::Value::integer(s.right))) [[unlikely]] return false;
    }
    if (!list.push(one)) [[unlikely]] return false;
  }
  ai::Value quizzes = ai::Value::array(allocator_);
  for (const auto& e : quizzes_) {      // "answers": "1-0", one for each question up to the last that has one: right, none, wrong
    const QuizTry& t = e.value;
    ai::Value one = ai::Value::object(allocator_);
    String marks(allocator_);
    digits.clear();
    for (uint32_t i = 0; i < QuizTry::kMaxQuestions && t.answered >> i; ++i)
      if (!marks.push_back(!(t.answered >> i & 1) ? '-' : t.right >> i & 1 ? '1' : '0')) [[unlikely]] return false;
    if (!append_id(e.key, &digits) || !one.set_text("quiz", digits) || !one.set_text("answers", marks) || !one.set("begun", ai::Value::integer(static_cast<int64_t>(t.begun))) ||
        !one.set("finished", ai::Value::integer(static_cast<int64_t>(t.finished))) || !one.set("handedIn", ai::Value::boolean(t.handed_in)) || !quizzes.push(one)) [[unlikely]] return false;
  }
  return all.set_text("name", name_) && all.set("studies", list) && all.set("quizzes", quizzes) && ai::write_json(all, ai::JsonStyle{}, text);
}

bool Learner::load(filesystem::IFileSystem& files) {
  String text(allocator_), path(allocator_);
  if (!path_of(id_, &path) || !load_text(files, allocator_, path, kMaxBytes, &text)) return false;
  const ai::Value all = ai::parse_json(allocator_, text);
  if (!rename(all.get("name").as_text())) return false;
  const ai::Value& list = all.get("studies");
  for (uint64_t i = 0; list.is_array() && i < list.size(); ++i) {
    const ai::Value& one = list.at(i);
    Id content;
    if (!parse_id(one.get("content").as_text(), &content)) continue;
    Study s;
    const uint32_t part = small(one.get("part"));
    s.part = static_cast<uint16_t>(part < Study::kWhole ? part : Study::kWhole);
    s.complete = one.get("complete").as_bool();
    s.seconds = small(one.get("seconds")), s.place = small(one.get("place")), s.answers = small(one.get("answers")), s.right = small(one.get("right"));
    const int64_t last = one.get("last").as_int();
    s.last = last > 0 ? static_cast<uint64_t>(last) : 0;
    const StringView recent = one.get("recent").as_text();
    for (const char c : recent) s.recent = s.recent << 1 | (c == '1');
    if (s.answers < recent.size()) s.answers = static_cast<uint32_t>(recent.size() < Study::kRecent ? recent.size() : Study::kRecent);
    if (s.right > s.answers) s.right = s.answers;
    Study* kept = study(content);
    if (!kept) [[unlikely]] return false;
    *kept = s;
  }
  const ai::Value& quizzes = all.get("quizzes");
  for (uint64_t i = 0; quizzes.is_array() && i < quizzes.size(); ++i) {
    const ai::Value& one = quizzes.at(i);
    Id id;
    if (!parse_id(one.get("quiz").as_text(), &id)) continue;
    QuizTry* t = quiz(id);
    if (!t) [[unlikely]] return false;
    *t = QuizTry();
    const StringView marks = one.get("answers").as_text();
    for (uint32_t q = 0; q < marks.size() && q < QuizTry::kMaxQuestions; ++q) {
      t->answered |= uint64_t{marks[q] == '0' || marks[q] == '1'} << q;
      t->right |= uint64_t{marks[q] == '1'} << q;
    }
    const int64_t begun = one.get("begun").as_int(), finished = one.get("finished").as_int();
    t->begun = begun > 0 ? static_cast<uint64_t>(begun) : 0, t->finished = finished > 0 ? static_cast<uint64_t>(finished) : 0;
    t->handed_in = one.get("handedIn").as_bool();
  }
  return true;
}

bool list_learners(filesystem::IFileSystem& files, List<Id>* out) {
  out->clear();
  UniquePointer<filesystem::IDirectory> directory;
  if (files.open_directory(layout::kEducationLearners, &directory) != Status::Ok) return true;
  filesystem::DirectoryEntry entry;
  while (directory->next(&entry) == Status::Ok) {
    Id id;
    StringView name = entry.name.view();
    if (name.ends_with(".new")) name = name.without_suffix(4);      // (a power cut came between putting one away and the other in its place)
    if (entry.type != filesystem::NodeType::File || !name.ends_with(kEnding) || !parse_id(name.without_suffix(kEnding.size()), &id)) continue;
    bool known = false;
    for (const Id& k : out->view()) known = known || k == id;
    if (!known && !out->push_back(id)) [[unlikely]] return false;
  }
  return true;
}

}  // namespace education
