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
#include "Education/Classroom.hpp"
#include "Ai/Value.hpp"
#include "Utility/Move.hpp"

namespace education {

namespace {

struct StageName {
  Stage stage;
  StringView name;
};
constexpr StageName kStages[] = {{Stage::Draft, "draft"}, {Stage::Given, "given"}, {Stage::Closed, "closed"}};

constexpr struct {
  Kind kind;
  StringView name;
} kKinds[] = {{Kind::Video, "video"}, {Kind::Audio, "audio"}, {Kind::Document, "document"}, {Kind::Exercise, "exercise"}, {Kind::App, "app"}, {Kind::Slideshow, "slideshow"}, {Kind::H5p, "h5p"}};

[[nodiscard]] bool set_id(ai::Value* v, StringView key, const Id& id, allocators::IAllocator& a) {
  String digits(a);
  return append_id(id, &digits) && v->set_text(key, digits);
}

}  // namespace

bool assign_name(StringView name, uint32_t most, String* out) {
  name = name.trimmed();
  if (name.size() > most) {
    uint64_t end = most;
    while (end > 0 && (static_cast<uint8_t>(name[end]) & 0xC0) == 0x80) --end;
    name = name.first(end).trimmed();
  }
  return !name.empty() && out->assign(name);
}

const PlanPart* Plan::find(const Id& node) const {
  for (const UniquePointer<PlanPart>& p : parts.view())
    if (p->node == node) return p.get();
  return nullptr;
}

bool SchoolClass::has(const Id& learner) const {
  for (const Id& m : members.view())
    if (m == learner) return true;
  return false;
}

Plan* SchoolClass::plan(const Id& wanted) {
  for (UniquePointer<Plan>& p : plans)
    if (p->id == wanted) return p.get();
  return nullptr;
}

SchoolClass* Classroom::find(const Id& id) {
  for (UniquePointer<SchoolClass>& c : classes_)
    if (c->id == id) return c.get();
  return nullptr;
}

Plan* Classroom::plan(const Id& id, SchoolClass** of) {
  for (UniquePointer<SchoolClass>& c : classes_)
    if (Plan* p = c->plan(id)) {
      if (of) *of = c.get();
      return p;
    }
  return nullptr;
}

bool Classroom::write(String* text) const {
  ai::Value all = ai::Value::array(allocator_);
  for (const UniquePointer<SchoolClass>& c : classes_.view()) {
    ai::Value one = ai::Value::object(allocator_), members = ai::Value::array(allocator_), plans = ai::Value::array(allocator_);
    for (const Id& m : c->members.view()) {
      String digits(allocator_);
      if (!append_id(m, &digits) || !members.push(ai::Value::text(allocator_, digits))) [[unlikely]] return false;
    }
    for (const UniquePointer<Plan>& p : c->plans.view()) {
      ai::Value plan = ai::Value::object(allocator_), parts = ai::Value::array(allocator_), questions = ai::Value::array(allocator_);
      for (const UniquePointer<PlanPart>& t : p->parts.view()) {
        ai::Value part = ai::Value::object(allocator_);
        if (!set_id(&part, "node", t->node, allocator_) || !set_id(&part, "content", t->content, allocator_) || !part.set_text("title", t->title)) [[unlikely]] return false;
        for (const auto& k : kKinds)
          if (k.kind == t->kind && !part.set_text("kind", k.name)) [[unlikely]] return false;
        if (!parts.push(part)) [[unlikely]] return false;
      }
      for (const UniquePointer<QuizQuestion>& q : p->questions.view()) {
        ai::Value question = ai::Value::object(allocator_);
        if (!question.set("part", ai::Value::integer(q->part)) || !question.set_text("item", q->item) || !questions.push(question)) [[unlikely]] return false;
      }
      if (!set_id(&plan, "id", p->id, allocator_) || !plan.set_text("title", p->title) || !plan.set("quiz", ai::Value::boolean(p->quiz)) || !plan.set("parts", parts)) [[unlikely]] return false;
      for (const StageName& s : kStages)
        if (s.stage == p->stage && !plan.set_text("stage", s.name)) [[unlikely]] return false;
      if (p->quiz && (!plan.set("wanted", ai::Value::integer(p->wanted)) || !plan.set("questions", questions))) [[unlikely]] return false;
      if (!plans.push(plan)) [[unlikely]] return false;
    }
    if (!set_id(&one, "id", c->id, allocator_) || !one.set_text("name", c->name) || !one.set("members", members) || !one.set("plans", plans) || !all.push(one)) [[unlikely]] return false;
  }
  ai::Value file = ai::Value::object(allocator_);
  return file.set("classes", all) && ai::write_json(file, ai::JsonStyle{}, text);
}

bool Classroom::read(StringView text) {
  classes_.clear();
  const ai::Value file = ai::parse_json(allocator_, text);
  const ai::Value& all = file.get("classes");
  for (uint64_t i = 0; i < all.size() && classes_.count() < kMaxClasses; ++i) {
    const ai::Value &v = all.at(i), &members = v.get("members"), &plans = v.get("plans");
    UniquePointer<SchoolClass> c = UniquePointer<SchoolClass>::make(allocator_, allocator_);
    if (!c) [[unlikely]] return false;
    if (!parse_id(v.get("id").as_text(), &c->id) || c->id.empty() || find(c->id) || !assign_name(v.get("name").as_text(), kMaxName, &c->name)) continue;
    for (uint64_t m = 0; m < members.size(); ++m) {
      Id id;
      if (parse_id(members.at(m).as_text(), &id) && !c->has(id) && !c->members.push_back(id)) [[unlikely]] return false;
    }
    for (uint64_t n = 0; n < plans.size() && c->plans.count() < SchoolClass::kMaxPlans; ++n) {
      const ai::Value &w = plans.at(n), &parts = w.get("parts"), &questions = w.get("questions");
      UniquePointer<Plan> p = UniquePointer<Plan>::make(allocator_, allocator_);
      if (!p) [[unlikely]] return false;
      if (!parse_id(w.get("id").as_text(), &p->id) || p->id.empty() || c->plan(p->id) || plan(p->id, nullptr) || !assign_name(w.get("title").as_text(), kMaxName, &p->title)) continue;
      p->quiz = w.get("quiz").as_bool();
      for (const StageName& s : kStages)
        if (w.get("stage").as_text() == s.name) p->stage = s.stage;
      const int64_t wanted = w.get("wanted").as_int(10);
      p->wanted = wanted >= 1 && wanted <= QuizTry::kMaxQuestions ? static_cast<uint32_t>(wanted) : 10;
      bool whole = true;      // (the questions say by number which part they are from)
      for (uint64_t t = 0; t < parts.size() && p->parts.count() < Plan::kMaxParts; ++t) {
        UniquePointer<PlanPart> part = UniquePointer<PlanPart>::make(allocator_, allocator_);
        if (!part || !part->title.assign(parts.at(t).get("title").as_text())) [[unlikely]] return false;
        if (!parse_id(parts.at(t).get("node").as_text(), &part->node) || !parse_id(parts.at(t).get("content").as_text(), &part->content)) {
          whole = false;
          continue;
        }
        for (const auto& k : kKinds)
          if (parts.at(t).get("kind").as_text() == k.name) part->kind = k.kind;
        if (!p->parts.push_back(util::move(part))) [[unlikely]] return false;
      }
      for (uint64_t q = 0; p->quiz && whole && q < questions.size() && q < QuizTry::kMaxQuestions; ++q) {
        const int64_t part = questions.at(q).get("part").as_int(-1);
        UniquePointer<QuizQuestion> question = UniquePointer<QuizQuestion>::make(allocator_, allocator_);
        if (!question || !question->item.assign(questions.at(q).get("item").as_text())) [[unlikely]] return false;
        whole = part >= 0 && static_cast<uint64_t>(part) < p->parts.count() && !question->item.empty();
        question->part = static_cast<uint32_t>(whole ? part : 0);
        if (whole && !p->questions.push_back(util::move(question))) [[unlikely]] return false;
      }
      if (!whole) p->questions.clear();
      if (p->quiz && p->questions.empty()) p->stage = Stage::Draft;      // (nothing that could be answered)
      if (!c->plans.push_back(util::move(p))) [[unlikely]] return false;
    }
    if (!classes_.push_back(util::move(c))) [[unlikely]] return false;
  }
  return true;
}

}  // namespace education
