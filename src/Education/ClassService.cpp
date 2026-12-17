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
// The part of CourseService that is for teachers: classes, the lessons and quizzes they are given, and how everybody did.
#include "Education/CourseService.hpp"
#include "FileSystem/SystemLayout.hpp"
#include "Utility/Move.hpp"

namespace education {

namespace layout = filesystem::layout;

namespace {
constexpr uint64_t kMaxClassesBytes = 64u << 20;
}

void CourseService::load_classes() {
  String text(allocator_);
  if (!load_text(*host_.files, allocator_, layout::kEducationClasses, kMaxClassesBytes, &text)) return;
  kernel::ScopedMutex guard(lock_);
  (void)classroom_.read(text);
}

bool CourseService::save_classes() {
  bool saved = false;
  {
    kernel::ScopedMutex one(save_lock_);
    String text(allocator_);
    {
      kernel::ScopedMutex guard(lock_);
      ++status_.classes_serial;
      saved = classroom_.write(&text);
    }
    saved = saved && save_text(*host_.files, allocator_, layout::kEducationClasses, text);
  }
  tell();
  return saved;
}

// --- Classes --------------------------------------------------------------------------------------------------------------------------------------------------

bool CourseService::classes(ClassList* out) const {
  out->clear();
  kernel::ScopedMutex guard(lock_);
  for (const UniquePointer<SchoolClass>& c : classroom_.classes().view()) {
    UniquePointer<ClassInfo> i = UniquePointer<ClassInfo>::make(allocator_, allocator_);
    if (!i || !i->name.assign(c->name)) [[unlikely]] return false;
    i->id = c->id;
    for (const Id& m : c->members.view()) i->members += learner_of(m) != nullptr;
    uint64_t at = out->count();
    while (at > 0 && comes_before(i->name, (*out)[at - 1]->name)) --at;
    if (!out->insert(at, util::move(i))) [[unlikely]] return false;
  }
  return true;
}

bool CourseService::add_class(StringView name, Id* id) {
  {
    kernel::ScopedMutex guard(lock_);
    UniquePointer<SchoolClass> one = UniquePointer<SchoolClass>::make(allocator_, allocator_);
    if (!one || classroom_.classes().count() >= Classroom::kMaxClasses || !assign_name(name, Classroom::kMaxName, &one->name)) return false;
    *id = one->id = fresh_id();
    if (!classroom_.classes().push_back(util::move(one))) [[unlikely]] return false;
  }
  return save_classes();
}

bool CourseService::rename_class(const Id& id, StringView name) {
  {
    kernel::ScopedMutex guard(lock_);
    SchoolClass* c = classroom_.find(id);
    if (!c || !assign_name(name, Classroom::kMaxName, &c->name)) return false;
  }
  return save_classes();
}

bool CourseService::remove_class(const Id& id) {
  List<Id> quizzes(allocator_);
  {
    kernel::ScopedMutex guard(lock_);
    List<UniquePointer<SchoolClass>>& all = classroom_.classes();
    for (uint64_t i = all.count(); i-- > 0;) {
      if (!(all[i]->id == id)) continue;
      for (const UniquePointer<Plan>& p : all[i]->plans.view())
        if (p->quiz && !quizzes.push_back(p->id)) [[unlikely]] return false;
      (void)all.remove_at(i);
    }
  }
  const bool saved = save_classes();
  return forget_quizzes(quizzes.view()) && saved;
}

// What was answered in quizzes that are gone.
bool CourseService::forget_quizzes(ArrayView<const Id> quizzes) {
  List<Id> changed(allocator_);
  {
    kernel::ScopedMutex guard(lock_);
    for (UniquePointer<Learner>& l : learners_) {
      bool any = false;
      for (const Id& q : quizzes) any = l->forget_quiz(q) || any;
      if (any && !changed.push_back(l->id())) [[unlikely]] return false;
    }
  }
  bool saved = true;
  for (const Id& who : changed.view()) saved = save_learner(who) && saved;
  return saved;
}

bool CourseService::is_member(const Id& of, const Id& who) const {
  kernel::ScopedMutex guard(lock_);
  for (const UniquePointer<SchoolClass>& c : classroom_.classes().view())
    if (c->id == of) return c->has(who);
  return false;
}

bool CourseService::set_member(const Id& of, const Id& who, bool on) {
  {
    kernel::ScopedMutex guard(lock_);
    SchoolClass* c = classroom_.find(of);
    if (!c || !learner_of(who)) return false;
    if (on == c->has(who)) return true;
    for (uint64_t i = c->members.count(); i-- > 0;)
      if (c->members[i] == who) (void)c->members.remove_at(i);
    if (on && !c->members.push_back(who)) [[unlikely]] return false;
  }
  return save_classes();
}

// --- Lessons and quizzes --------------------------------------------------------------------------------------------------------------------------------------

bool CourseService::plans(const Id& of, PlanList* out) const {
  out->clear();
  kernel::ScopedMutex guard(lock_);
  for (const UniquePointer<SchoolClass>& c : classroom_.classes().view()) {
    if (!(c->id == of)) continue;
    for (uint64_t n = c->plans.count(); n-- > 0;) {      // (the newest first)
      const Plan& p = *c->plans[n];
      UniquePointer<PlanInfo> i = UniquePointer<PlanInfo>::make(allocator_, allocator_);
      if (!i || !i->title.assign(p.title)) [[unlikely]] return false;
      i->id = p.id, i->quiz = p.quiz, i->stage = p.stage, i->parts = static_cast<uint32_t>(p.parts.count());
      i->questions = p.quiz ? p.all_questions() : 0, i->chosen = !p.questions.empty();
      for (const Id& m : c->members.view()) {
        const Learner* who = learner_of(m);
        if (!who) continue;
        ++i->members;
        i->finished += p.quiz ? is_over(p, *who) : parts_done(p, *who) == p.parts.count() && !p.parts.empty();
      }
      if (!out->push_back(util::move(i))) [[unlikely]] return false;
    }
  }
  return true;
}

uint32_t CourseService::parts_done(const Plan& plan, const Learner& who) {
  uint32_t done = 0;
  for (const UniquePointer<PlanPart>& p : plan.parts.view()) {
    const Study* s = who.find(p->content);
    done += s && s->complete;
  }
  return done;
}

bool CourseService::is_over(const Plan& plan, const Learner& who) {
  const QuizTry* t = who.find_quiz(plan.id);
  return t && (t->handed_in || plan.stage == Stage::Closed);
}

bool CourseService::add_plan(const Id& of, StringView title, bool quiz, Id* id) {
  {
    kernel::ScopedMutex guard(lock_);
    SchoolClass* c = classroom_.find(of);
    UniquePointer<Plan> one = UniquePointer<Plan>::make(allocator_, allocator_);
    if (!c || !one || c->plans.count() >= SchoolClass::kMaxPlans || !assign_name(title, Classroom::kMaxName, &one->title)) return false;
    one->quiz = quiz;
    *id = one->id = fresh_id();
    if (!c->plans.push_back(util::move(one))) [[unlikely]] return false;
  }
  return save_classes();
}

bool CourseService::rename_plan(const Id& id, StringView title) {
  {
    kernel::ScopedMutex guard(lock_);
    Plan* p = classroom_.plan(id, nullptr);
    if (!p || !assign_name(title, Classroom::kMaxName, &p->title)) return false;
  }
  return save_classes();
}

bool CourseService::remove_plan(const Id& id) {
  bool quiz = false;
  {
    kernel::ScopedMutex guard(lock_);
    SchoolClass* c = nullptr;
    const Plan* p = classroom_.plan(id, &c);
    if (!p) return false;
    quiz = p->quiz;
    for (uint64_t i = c->plans.count(); i-- > 0;)
      if (c->plans[i]->id == id) (void)c->plans.remove_at(i);
  }
  const bool saved = save_classes();
  return (!quiz || forget_quizzes({&id, 1})) && saved;
}

bool CourseService::add_to_plan(const Id& id, const Lesson& what, uint32_t* added) {
  *added = 0;
  const Channel& c = *what.channel;
  const uint32_t end = what.node().kind == Kind::Topic ? what.node().end : what.index + 1;
  List<uint32_t> wanted(allocator_);      // (found without the lock, which node_wanted() takes)
  for (uint32_t i = what.index; i < end; ++i)
    if (c.node(i).kind != Kind::Topic && node_wanted(c, i) && !wanted.push_back(i)) [[unlikely]] return false;
  {
    kernel::ScopedMutex guard(lock_);
    Plan* p = classroom_.plan(id, nullptr);
    if (!p || !may_change(*p)) return false;
    for (const uint32_t i : wanted.view()) {
      const Node& n = c.node(i);
      if (p->parts.count() >= Plan::kMaxParts) break;
      if ((p->quiz && n.kind != Kind::Exercise) || p->find(n.id)) continue;
      UniquePointer<PlanPart> part = UniquePointer<PlanPart>::make(allocator_, allocator_);
      if (!part || !part->title.assign(c.title(i))) [[unlikely]] return false;
      part->node = n.id, part->content = n.content, part->kind = n.kind;
      if (!p->parts.push_back(util::move(part))) [[unlikely]] return false;
      ++*added;
    }
  }
  return *added == 0 || save_classes();
}

bool CourseService::remove_part(const Id& id, uint32_t index) {
  {
    kernel::ScopedMutex guard(lock_);
    Plan* p = classroom_.plan(id, nullptr);
    if (!p || !may_change(*p) || index >= p->parts.count()) return false;
    (void)p->parts.remove_at(index);
  }
  return save_classes();
}

bool CourseService::move_part(const Id& id, uint32_t index, bool down) {
  {
    kernel::ScopedMutex guard(lock_);
    Plan* p = classroom_.plan(id, nullptr);
    if (!p || !may_change(*p) || index >= p->parts.count() || (down ? index + 1 >= p->parts.count() : index == 0)) return false;
    const uint32_t other = down ? index + 1 : index - 1;
    UniquePointer<PlanPart> held = util::move(p->parts[index]);
    p->parts[index] = util::move(p->parts[other]);
    p->parts[other] = util::move(held);
  }
  return save_classes();
}

bool CourseService::set_questions(const Id& id, uint32_t count) {
  {
    kernel::ScopedMutex guard(lock_);
    Plan* p = classroom_.plan(id, nullptr);
    if (!p || !p->quiz || !may_change(*p) || count == 0 || count > QuizTry::kMaxQuestions) return false;
    if (p->wanted == count) return true;
    p->wanted = count;
  }
  return save_classes();
}

// The questions: one of each exercise in turn until there are enough, taken by chance from those that can be checked here.
bool CourseService::choose_questions(ArrayView<const Id> exercises, uint32_t wanted, List<UniquePointer<QuizQuestion>>* out) {
  struct Source {
    explicit Source(allocators::IAllocator& a) : file(a), left(a) {}
    ExerciseFile file;
    List<uint32_t> left;      // of its questions
  };
  List<UniquePointer<Source>> sources(allocator_);
  uint64_t dice = mix_hash(host_.clock.now() + (host_.today ? host_.today(host_.context) : 0));
  for (const Id& node : exercises) {
    UniquePointer<Source> s = UniquePointer<Source>::make(allocator_, allocator_);
    Lesson lesson;
    if (!s) [[unlikely]] return false;
    if (this->lesson(node, &lesson) && s->file.open(store_, lesson))
      for (uint32_t i = 0; i < s->file.names().size(); ++i)
        if (!s->left.push_back(i)) [[unlikely]] return false;
    if (!sources.push_back(util::move(s))) [[unlikely]] return false;
  }
  List<uint32_t> places(allocator_);      // (of the question in its exercise's turn: sorted by exercise at the end)
  bool any = true;
  while (out->count() < wanted && any) {
    any = false;
    for (uint32_t e = 0; e < sources.count() && out->count() < wanted; ++e) {
      Source& s = *sources[e];
      while (!s.left.empty()) {
        dice = mix_hash(dice + 1);
        const uint64_t at = dice % s.left.count();
        const StringView name = s.file.names()[s.left[at]];
        const bool good = s.file.can_check(name);
        UniquePointer<QuizQuestion> q;
        if (good) {
          q = UniquePointer<QuizQuestion>::make(allocator_, allocator_);
          if (!q || !q->item.assign(name)) [[unlikely]] return false;
          q->part = e;
        }
        s.left[at] = s.left[s.left.count() - 1];
        (void)s.left.remove_at(s.left.count() - 1);
        if (!good) continue;
        uint64_t place = out->count();
        while (place > 0 && (*out)[place - 1]->part > e) --place;
        if (!out->insert(place, util::move(q))) [[unlikely]] return false;
        any = true;
        break;
      }
    }
  }
  return true;
}

CourseService::Given CourseService::give(const Id& id) {
  List<Id> exercises(allocator_);
  List<UniquePointer<QuizQuestion>> questions(allocator_);
  uint32_t wanted = 0;
  {
    kernel::ScopedMutex guard(lock_);
    Plan* p = classroom_.plan(id, nullptr);
    if (!p) return Given::NotThere;
    if (p->parts.empty()) return Given::Empty;
    if (p->quiz && p->questions.empty()) {
      wanted = p->wanted;
      for (const UniquePointer<PlanPart>& part : p->parts.view())
        if (!exercises.push_back(part->node)) [[unlikely]] return Given::NotSaved;
    }
  }
  if (wanted) {
    if (!choose_questions(exercises.view(), wanted, &questions)) [[unlikely]] return Given::NotSaved;
    if (questions.empty()) return Given::NoQuestions;
  }
  {
    kernel::ScopedMutex guard(lock_);
    Plan* p = classroom_.plan(id, nullptr);
    if (!p) return Given::NotThere;
    if (wanted && p->questions.empty()) {
      for (const UniquePointer<QuizQuestion>& q : questions.view())
        if (q->part >= p->parts.count() || !(p->parts[q->part]->node == exercises[q->part])) return Given::NotThere;      // (changed meanwhile)
      for (UniquePointer<QuizQuestion>& q : questions)
        if (!p->questions.push_back(util::move(q))) [[unlikely]] {
          p->questions.clear();
          return Given::NotSaved;
        }
    }
    p->stage = Stage::Given;
  }
  return save_classes() ? Given::Ok : Given::NotSaved;
}

bool CourseService::close_plan(const Id& id) {
  {
    kernel::ScopedMutex guard(lock_);
    Plan* p = classroom_.plan(id, nullptr);
    if (!p || p->stage != Stage::Given) return false;
    p->stage = Stage::Closed;
  }
  return save_classes();
}

// --- How everybody did ---------------------------------------------------------------------------------------------------------------------------------------

bool CourseService::report_parts(const Id& id, ReportList* out) const {
  out->clear();
  kernel::ScopedMutex guard(lock_);
  const SchoolClass* c = nullptr;
  const Plan* p = find_plan(id, &c);
  if (!p) return false;
  const bool questions = p->quiz && !p->questions.empty();
  for (uint32_t i = 0; i < (questions ? p->questions.count() : p->parts.count()); ++i) {
    const PlanPart& part = *p->parts[questions ? p->questions[i]->part : i];
    UniquePointer<ReportLine> line = UniquePointer<ReportLine>::make(allocator_, allocator_);
    if (!line || !line->name.assign(part.title)) [[unlikely]] return false;
    line->id = part.node;
    line->kind = part.kind;
    for (const Id& m : c->members.view()) {
      const Learner* who = learner_of(m);
      if (!who) continue;
      ++line->of;
      if (questions) {
        const QuizTry* t = who->find_quiz(p->id);
        const bool answered = t && (t->answered >> i & 1);
        line->done += answered;
        line->right += answered && (t->right >> i & 1);
      } else if (const Study* s = p->quiz ? nullptr : who->find(part.content)) {
        line->done += s->complete, line->begun += !s->complete, line->seconds += s->seconds;
        line->last = s->last > line->last ? s->last : line->last;
      }
    }
    if (!out->push_back(util::move(line))) [[unlikely]] return false;
  }
  return true;
}

bool CourseService::report_learners(const Id& id, ReportList* out) const {
  out->clear();
  kernel::ScopedMutex guard(lock_);
  const SchoolClass* c = nullptr;
  const Plan* p = find_plan(id, &c);
  if (!p) return false;
  for (const Id& m : c->members.view()) {
    const Learner* who = learner_of(m);
    if (!who) continue;
    UniquePointer<ReportLine> line = UniquePointer<ReportLine>::make(allocator_, allocator_);
    if (!line || !line->name.assign(who->name())) [[unlikely]] return false;
    line->id = m;
    if (p->quiz) {
      line->of = p->all_questions();
      if (const QuizTry* t = who->find_quiz(p->id)) {
        line->done = t->answers(), line->right = t->score(), line->begun = 1, line->over = is_over(*p, *who);
        line->last = t->finished ? t->finished : t->begun;
      }
    } else {
      line->of = static_cast<uint32_t>(p->parts.count());
      for (const UniquePointer<PlanPart>& part : p->parts.view())
        if (const Study* s = who->find(part->content)) {
          line->done += s->complete, line->begun += !s->complete, line->seconds += s->seconds;
          line->last = s->last > line->last ? s->last : line->last;
        }
      line->over = line->done == line->of && line->of;
    }
    uint64_t at = out->count();
    while (at > 0 && comes_before(line->name, (*out)[at - 1]->name)) --at;
    if (!out->insert(at, util::move(line))) [[unlikely]] return false;
  }
  return true;
}

// --- For the learner -----------------------------------------------------------------------------------------------------------------------------------------

const Plan* CourseService::find_plan(const Id& id, const SchoolClass** of) const {
  for (const UniquePointer<SchoolClass>& c : classroom_.classes().view())
    for (const UniquePointer<Plan>& p : c->plans.view())
      if (p->id == id) {
        *of = c.get();
        return p.get();
      }
  return nullptr;
}

bool CourseService::is_shown(const SchoolClass& of, const Plan& plan, const Learner& who) {
  return of.has(who.id()) && (plan.stage == Stage::Given || (plan.quiz && plan.stage == Stage::Closed && who.find_quiz(plan.id)));
}

bool CourseService::assigned(AssignedList* out) const {
  out->clear();
  kernel::ScopedMutex guard(lock_);
  const Learner* who = current();
  if (!who) return true;
  for (const UniquePointer<SchoolClass>& c : classroom_.classes().view())
    for (uint64_t n = c->plans.count(); n-- > 0;) {
      const Plan& p = *c->plans[n];
      if (!is_shown(*c, p, *who)) continue;
      UniquePointer<Assigned> a = UniquePointer<Assigned>::make(allocator_, allocator_);
      if (!a || !a->title.assign(p.title) || !a->from.assign(c->name)) [[unlikely]] return false;
      a->id = p.id, a->quiz = p.quiz;
      if (p.quiz) {
        a->of = p.all_questions();
        a->over = p.stage == Stage::Closed;
        if (const QuizTry* t = who->find_quiz(p.id)) a->tried = true, a->done = t->answers(), a->right = t->score(), a->over = a->over || t->handed_in;
      } else {
        a->of = static_cast<uint32_t>(p.parts.count());
        a->done = parts_done(p, *who);
        a->over = a->done == a->of;
      }
      if (!out->push_back(util::move(a))) [[unlikely]] return false;
    }
  return true;
}

bool CourseService::lessons_of(const Id& id, String* title, List<Lesson>* out) {
  out->clear();
  List<Id> nodes(allocator_);
  {
    kernel::ScopedMutex guard(lock_);
    const SchoolClass* c = nullptr;
    const Plan* p = find_plan(id, &c);
    const Learner* who = current();
    if (!p || p->quiz || !who || !is_shown(*c, *p, *who) || !title->assign(p->title)) return false;
    for (const UniquePointer<PlanPart>& part : p->parts.view())
      if (!nodes.push_back(part->node)) [[unlikely]] return false;
  }
  for (const Id& n : nodes.view()) {
    Lesson found;
    if (lesson(n, &found) && !out->push_back(util::move(found))) [[unlikely]] return false;
  }
  return true;
}

bool CourseService::quiz(const Id& id, Quiz* out) {
  kernel::ScopedMutex guard(lock_);
  const SchoolClass* c = nullptr;
  const Plan* p = find_plan(id, &c);
  const Learner* who = current();
  if (!p || !p->quiz || !who || !is_shown(*c, *p, *who) || !out->title.assign(p->title)) return false;
  out->questions.clear();
  for (const UniquePointer<QuizQuestion>& q : p->questions.view()) {
    UniquePointer<Quiz::Question> one = UniquePointer<Quiz::Question>::make(allocator_, allocator_);
    if (!one || !one->item.assign(q->item) || !one->title.assign(p->parts[q->part]->title)) [[unlikely]] return false;
    one->node = p->parts[q->part]->node;
    if (!out->questions.push_back(util::move(one))) [[unlikely]] return false;
  }
  const QuizTry* t = who->find_quiz(id);
  out->tried = t ? *t : QuizTry();
  out->over = is_over(*p, *who);
  return true;
}

bool CourseService::change_quiz(const Id& id, uint32_t question, bool right, bool finish) {
  Id saved;
  {
    kernel::ScopedMutex guard(lock_);
    const SchoolClass* c = nullptr;
    const Plan* p = find_plan(id, &c);
    Learner* who = current();
    // (what comes after the end does not count)
    if (!p || !p->quiz || p->stage != Stage::Given || !who || !c->has(who->id()) || is_over(*p, *who) || (!finish && question >= p->questions.count())) return false;
    QuizTry* t = who->quiz(id);
    if (!t) [[unlikely]] return false;
    const uint64_t now = host_.today ? host_.today(host_.context) : 0;
    if (!t->begun) t->begun = now;
    if (finish) {
      t->handed_in = true, t->finished = now;
    } else {
      const uint64_t bit = uint64_t{1} << question;
      t->answered |= bit;
      t->right = (t->right & ~bit) | (right ? bit : 0);
    }
    saved = who->id();
    ++status_.learners_serial;
  }
  const bool good = save_learner(saved);
  tell();
  return good;
}
bool CourseService::quiz_answer(const Id& id, uint32_t question, bool right) { return change_quiz(id, question, right, false); }
bool CourseService::quiz_finish(const Id& id) { return change_quiz(id, 0, false, true); }

}  // namespace education
