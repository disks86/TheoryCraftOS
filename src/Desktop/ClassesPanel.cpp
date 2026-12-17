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
#include "Desktop/ClassesPanel.hpp"
#include "Desktop/Format.hpp"
#include "Utility/Move.hpp"

namespace desktop {

using namespace gui;
using namespace education;

namespace {

constexpr int32_t kGap = 6, kRowHeight = Painter::kControlHeight, kLabel = 20, kMembers = 230, kAboutLines = 2;
constexpr uint32_t kCounts[] = {5, 10, 15, 20, 30, 40, 50, 60};

Rect2D rect(int32_t x, int32_t y, int32_t width, int32_t height) { return {x, y, static_cast<uint32_t>(width > 0 ? width : 0), static_cast<uint32_t>(height > 0 ? height : 0)}; }
int32_t width_of(const Button& b) { return Button::standard_size_for(b.text()).width; }

bool format_numbers(String* out, StringView pattern, uint64_t a, uint64_t b = 0) {
  String first(out->allocator()), second(out->allocator());
  return first.append_uint(a) && second.append_uint(b) && format_message(out, pattern, first, second);
}
bool format_minutes(uint64_t seconds, String* out) {
  const uint64_t minutes = (seconds + 30) / 60;
  return minutes < 60 ? format_numbers(out, "%1 min", minutes) : format_numbers(out, "%1 h %2 min", minutes / 60, minutes % 60);
}

void enable(Control& c, bool on) {
  if (c.enabled() != on) c.set_enabled(on);
}

// A cell of a table: in quotation marks, those in it twice. A text that a spreadsheet would take for a formula gets an apostrophe in front.
bool append_cell(StringView text, bool last, String* out) {
  if (!out->push_back('"')) [[unlikely]] return false;
  if (!text.empty() && (text[0] == '=' || text[0] == '+' || text[0] == '-' || text[0] == '@') && !out->push_back('\'')) [[unlikely]] return false;
  for (const char c : text)
    if ((c == '"' && !out->push_back('"')) || !out->push_back(c)) [[unlikely]] return false;
  return out->append(last ? "\"\r\n" : "\",");
}

}  // namespace

ClassesPanel::ClassesPanel(allocators::IAllocator& a, IClassesHost& host)
    : Panel(a), allocator_(a), host_(host), class_label_(a), class_name_label_(a), class_(a), class_name_(a), add_class_(a), rename_class_(a), drop_class_(a), members_label_(a), members_(a), member_(a),
      plans_label_(a), plan_name_label_(a), plans_(a), plan_name_(a), lesson_(a), quiz_(a), rename_plan_(a), give_(a), drop_plan_(a), count_label_(a), show_label_(a), count_(a), show_(a), save_(a), about_(a),
      report_(a), remove_(a), up_(a), down_(a), class_ids_(a), member_ids_(a), plan_ids_(a), part_ids_(a), plan_rows_(a), inside_(a) {
  using P = ClassesPanel;
  set_style(PanelStyle::Transparent);
  const struct {
    Label* label;
    StringView text;
  } labels[] = {{&class_label_, "Class:"}, {&class_name_label_, "Name:"}, {&members_label_, "Learners:"}, {&plans_label_, "Lessons and quizzes of this class:"}, {&plan_name_label_, "Title:"},
                {&count_label_, "Questions:"}, {&show_label_, "Show by:"}};
  for (const auto& l : labels) l.label->set_text(l.text);
  const struct {
    Button* button;
    StringView text;
    void (*function)(void*, Control&);
  } commands[] = {{&add_class_, "Add", &call<&P::add_class>}, {&rename_class_, "Rename", &call<&P::rename_class>}, {&drop_class_, "Delete...", &call<&P::ask_delete_class>},
                  {&member_, "Add to Class", &call<&P::toggle_member>}, {&lesson_, "New Lesson", &call<&P::new_lesson>}, {&quiz_, "New Quiz", &call<&P::new_quiz>}, {&rename_plan_, "Rename", &call<&P::rename_plan>},
                  {&give_, "Give", &call<&P::give_or_close>}, {&drop_plan_, "Delete...", &call<&P::ask_delete_plan>}, {&save_, "Save Report...", &call<&P::save_report>},
                  {&remove_, "Remove", &call<&P::remove_part>}, {&up_, "Move Up", &call<&P::part_up>}, {&down_, "Move Down", &call<&P::part_down>}};
  for (const auto& c : commands) {
    c.button->set_text(c.text);
    c.button->on_click({c.function, this});
  }
  class_name_.set_max_length(Classroom::kMaxName);
  plan_name_.set_max_length(Classroom::kMaxName);
  class_name_.on_changed({&call<&P::update>, this});
  plan_name_.on_changed({&call<&P::update>, this});
  class_.on_selection_changed({&call<&P::class_picked>, this});
  (void)members_.add_column("Learner", 125);
  (void)members_.add_column("In class", 75);
  members_.set_view_mode(ViewMode::Details);
  members_.on_selection_changed({&call<&P::update>, this});
  members_.on_item_activated({&call<&P::toggle_member>, this});
  (void)plans_.add_column("Title", 250);
  (void)plans_.add_column("Kind", 70);
  (void)plans_.add_column("State", 110);
  (void)plans_.add_column("Finished by", 110);
  plans_.set_view_mode(ViewMode::Details);
  plans_.on_selection_changed({&call<&P::plan_picked>, this});
  (void)report_.add_column("Name", 205);
  (void)report_.add_column("Done", 110);
  (void)report_.add_column("Right", 75);
  (void)report_.add_column("Time", 75);
  (void)report_.add_column("Last time", 150);
  report_.set_view_mode(ViewMode::Details);
  report_.on_selection_changed({&call<&P::update>, this});
  (void)show_.add_item("Contents");
  (void)show_.add_item("Learner");
  show_.set_selected_index(0);
  show_.on_selection_changed({&call<&P::other_report>, this});
  for (const uint32_t n : kCounts) {
    String text(a);
    if (text.append_uint(n)) (void)count_.add_item(text);
  }
  count_.on_selection_changed({&call<&P::count_picked>, this});
  about_.set_lines(kAboutLines);
  Control* const all[] = {&class_label_, &class_, &class_name_label_, &class_name_, &add_class_, &rename_class_, &drop_class_, &members_label_, &members_, &member_, &plans_label_, &plans_, &about_,
                          &plan_name_label_, &plan_name_, &lesson_, &quiz_, &rename_plan_, &give_, &drop_plan_, &count_label_, &count_, &show_label_, &show_, &save_, &report_, &remove_, &up_, &down_};
  for (Control* c : all) Panel::add(c);      // (in reading order, which is the order Tab takes)
  update();
}

// --- Showing ----------------------------------------------------------------

bool ClassesPanel::chosen(const ListView& list, const List<Id>& ids, Id* id) {
  const int32_t i = list.selected_item();
  if (i < 0 || static_cast<uint64_t>(i) >= ids.count()) return false;
  *id = ids[static_cast<uint64_t>(i)];
  return true;
}
bool ClassesPanel::chosen_class(Id* id) const {
  const int32_t i = class_.selected_index();
  if (i < 0 || static_cast<uint64_t>(i) >= class_ids_.count()) return false;
  *id = class_ids_[static_cast<uint64_t>(i)];
  return true;
}
const PlanInfo* ClassesPanel::plan() const {
  const int32_t i = plans_.selected_item();
  return i >= 0 && static_cast<uint64_t>(i) < plan_rows_.count() ? plan_rows_[static_cast<uint64_t>(i)].get() : nullptr;
}

void ClassesPanel::show_lines(ListView& list, List<Id>& ids, const Lines& lines, uint32_t columns, const Id& mark) {
  Id selected = mark;
  if (selected.empty()) (void)chosen(list, ids, &selected);
  bool same = lines.count() == ids.count() && list.item_count() == lines.count();
  for (uint64_t i = 0; same && i < lines.count(); ++i) same = lines[i]->id == ids[i];
  int32_t select = same && mark.empty() ? list.selected_item() : -1;
  if (!same) list.clear_items(), ids.clear();
  for (uint32_t i = 0; i < lines.count(); ++i) {
    const Line& l = *lines[i];
    if (same) {
      String now(allocator_);
      for (uint32_t c = 0; c < columns; ++c)
        if (list.item_text(i, c, &now) && !(now == l.cells[c].view())) (void)list.set_item_text(i, c, l.cells[c]);
    } else {
      StringView cells[kColumns];
      for (uint32_t c = 0; c < columns; ++c) cells[c] = l.cells[c];
      if (list.add_item(cells, columns, ItemIcon::File) < 0 || !ids.push_back(l.id)) [[unlikely]] return;
    }
    if (select < 0 && l.id == selected) select = static_cast<int32_t>(i);
  }
  if (select < 0 && !lines.empty()) select = 0;
  if (list.selected_item() != select) list.select_item(select);
}

bool ClassesPanel::make_report(const Id& plan, bool by_learner, bool quiz, Lines* lines) {
  ReportList all(allocator_);
  if (!(by_learner ? service_->report_learners(plan, &all) : service_->report_parts(plan, &all))) return true;      // (it is gone)
  for (uint32_t i = 0; i < all.count(); ++i) {
    const ReportLine& r = *all[i];
    UniquePointer<Line> line = UniquePointer<Line>::make(allocator_, allocator_);
    if (!line) [[unlikely]] return false;
    line->id = r.id;
    const bool answers = quiz && (by_learner ? r.begun != 0 : r.kind == Kind::Exercise);
    bool good = !by_learner && quiz ? format_numbers(&line->cells[0], "%1. ", i + 1) && line->cells[0].append(r.name) : line->cells[0].assign(r.name);
    if (!quiz) good = good && format_numbers(&line->cells[1], "%1 of %2", r.done, r.of);
    else if (!by_learner) good = good && format_numbers(&line->cells[1], "%1 of %2", r.done, r.of);
    else good = good && (r.begun ? format_numbers(&line->cells[1], r.over ? "%1 of %2, over" : "%1 of %2", r.done, r.of) : line->cells[1].assign("Not begun"));
    if (answers) good = good && format_numbers(&line->cells[2], "%1 of %2", r.right, by_learner ? r.of : r.done);
    if (!quiz) good = good && format_minutes(r.seconds, &line->cells[3]);
    if (r.last) good = good && format_unix_time(r.last, &line->cells[4]);
    if (!good || !lines->push_back(util::move(line))) [[unlikely]] return false;
  }
  return true;
}

void ClassesPanel::refresh() {
  ClassList classes(allocator_);
  LearnerList learners(allocator_);
  if (!service_ || !service_->classes(&classes) || !service_->learners(&learners)) return;
  UiGuard lock(this);
  if (filling_) return;
  filling_ = true;
  // The classes
  Id now = wanted_class_;
  if (now.empty()) (void)chosen_class(&now);
  wanted_class_ = Id();
  bool same = classes.count() == class_ids_.count();
  for (uint32_t i = 0; same && i < classes.count(); ++i) same = classes[i]->id == class_ids_[i] && class_.item(static_cast<int32_t>(i)) == classes[i]->name.view();
  if (!same) {
    class_.clear_items();
    class_ids_.clear();
    for (const UniquePointer<ClassInfo>& c : classes.view())
      if (class_.add_item(c->name) < 0 || !class_ids_.push_back(c->id)) [[unlikely]] break;
  }
  int32_t at = classes.empty() ? -1 : 0;
  for (uint32_t i = 0; i < class_ids_.count(); ++i) at = class_ids_[i] == now ? static_cast<int32_t>(i) : at;
  const bool other = class_.selected_index() != at || !same;
  if (class_.selected_index() != at) class_.set_selected_index(at);
  Id current;
  const bool any = chosen_class(&current);
  if (other) (void)class_name_.set_text(class_.selected_text());
  // Its learners, its lessons and quizzes
  Lines lines(allocator_);
  inside_.clear();
  for (const UniquePointer<LearnerInfo>& l : learners.view()) {
    UniquePointer<Line> line = UniquePointer<Line>::make(allocator_, allocator_);
    const bool in = any && service_->is_member(current, l->id);
    if (!line || !line->cells[0].assign(l->name) || !line->cells[1].assign(in ? "Yes" : "No") || (in && !inside_.push_back(l->id))) [[unlikely]] break;
    line->id = l->id;
    if (!lines.push_back(util::move(line))) [[unlikely]] break;
  }
  show_lines(members_, member_ids_, lines, 2, Id());
  lines.clear();
  plan_rows_.clear();
  if (any) (void)service_->plans(current, &plan_rows_);
  for (const UniquePointer<PlanInfo>& p : plan_rows_.view()) {
    UniquePointer<Line> line = UniquePointer<Line>::make(allocator_, allocator_);
    const StringView stage = p->stage == Stage::Draft ? StringView("Draft") : p->stage == Stage::Closed ? StringView("Closed") : StringView("Given");
    if (!line || !line->cells[0].assign(p->title) || !line->cells[1].assign(p->quiz ? "Quiz" : "Lesson") || !line->cells[2].assign(stage) ||
        !(p->stage == Stage::Draft ? line->cells[3].assign("") : format_numbers(&line->cells[3], "%1 of %2", p->finished, p->members))) [[unlikely]] break;
    line->id = p->id;
    if (!lines.push_back(util::move(line))) [[unlikely]] break;
  }
  Id before;
  const bool had = chosen(plans_, plan_ids_, &before);
  show_lines(plans_, plan_ids_, lines, 4, wanted_plan_);
  wanted_plan_ = Id();
  lines.clear();
  if (const PlanInfo* p = plan()) {
    if (!had || !(before == p->id)) (void)plan_name_.set_text(p->title);
    (void)make_report(p->id, show_.selected_index() == 1, p->quiz, &lines);
    if (p->stage == Stage::Draft)      // (nobody has seen it: no numbers)
      for (UniquePointer<Line>& l : lines)
        for (uint32_t c = 1; c < kColumns; ++c) l->cells[c].clear();
    int32_t count = -1;
    for (uint32_t i = 0; i < sizeof kCounts / sizeof kCounts[0]; ++i) count = kCounts[i] == p->questions ? static_cast<int32_t>(i) : count;
    if (count_.selected_index() != count) count_.set_selected_index(count);
  }
  show_lines(report_, part_ids_, lines, kColumns, Id());
  filling_ = false;
  update();
}

void ClassesPanel::update() {
  UiGuard lock(this);
  if (filling_) return;
  Id id;
  const bool there = service_ != nullptr, any = there && chosen_class(&id), person = any && chosen(members_, member_ids_, &id);
  const bool named = !class_name_.text().trimmed().empty(), titled = !plan_name_.text().trimmed().empty();
  const PlanInfo* p = any ? plan() : nullptr;
  bool in = false;
  for (const Id& i : inside_.view()) in = in || (person && i == id);
  enable(add_class_, there && named);
  enable(rename_class_, any && named);
  enable(drop_class_, any);
  enable(member_, person);
  enable(plan_name_, any);
  enable(lesson_, any && titled);
  enable(quiz_, any && titled);
  enable(rename_plan_, p && titled);
  enable(drop_plan_, p);
  enable(give_, p && (p->parts || p->stage == Stage::Given));
  const bool change = p && !p->chosen;
  enable(count_, change && p->quiz);
  enable(show_, p);
  enable(save_, p && p->stage != Stage::Draft);
  const int32_t part = show_.selected_index() == 0 ? report_.selected_item() : -1;
  enable(remove_, change && part >= 0);
  enable(up_, change && part > 0);
  enable(down_, change && part >= 0 && static_cast<uint32_t>(part) + 1 < p->parts);
  const StringView member = in ? StringView("Remove from Class") : StringView("Add to Class");
  bool wider = member_.text() != member;
  if (wider) member_.set_text(member);
  const StringView give = p && p->stage == Stage::Given ? StringView("Close") : p && p->stage == Stage::Closed ? StringView("Open Again") : StringView("Give");
  if (give_.text() != give) {
    give_.set_text(give);
    wider = true;
  }
  if (wider && bounds().width) layout();
  StringView about = "Type a name and choose Add to make a class. Then add its learners.";
  if (p && p->stage == Stage::Draft && !p->parts)
    about = p->quiz ? StringView("This quiz is empty. On the Learn page select an exercise or a topic with exercises, then choose Add in the Class menu.")
                    : StringView("This lesson is empty. On the Learn page select a lesson or a topic, then choose Add in the Class menu.");
  else if (p && p->stage == Stage::Draft)
    about = p->quiz ? StringView("Give chooses the questions from these exercises. After that they stay as they are.") : StringView("Give shows this lesson to the learners of the class, on their Learn page.");
  else if (p && p->stage == Stage::Closed)
    about = p->quiz ? StringView("This quiz takes no more answers. Those who worked on it see their result.") : StringView("The class does not see this lesson any more.");
  else if (p)
    about = p->quiz ? StringView("The learners find this quiz on their Learn page. Close ends it for everybody.") : StringView("The learners find this lesson on their Learn page. Things can still be added to it.");
  else if (any)
    about = "Type a title and choose New Lesson or New Quiz. Then choose what is in it on the Learn page.";
  if (about_.text() != about) about_.set_text(about);
  if (service_) host_.classes_changed();      // (not while the window around it is being made)
}

void ClassesPanel::class_picked() {
  {
    UiGuard lock(this);
    if (filling_) return;
    (void)class_name_.set_text(class_.selected_text());
    (void)plan_name_.set_text({});
  }
  refresh();
}
void ClassesPanel::plan_picked() {
  {
    UiGuard lock(this);
    if (filling_) return;
    if (const PlanInfo* p = plan()) (void)plan_name_.set_text(p->title);
  }
  refresh();
}
void ClassesPanel::other_report() {
  if (!filling_) refresh();
}
void ClassesPanel::count_picked() {
  Id id;
  uint32_t count = 0;
  {
    UiGuard lock(this);
    const PlanInfo* p = plan();
    const int32_t i = count_.selected_index();
    if (filling_ || !service_ || !p || i < 0) return;
    id = p->id;
    count = kCounts[i];
  }
  if (!service_->set_questions(id, count)) (void)not_saved();
}

// --- Commands ---------------------------------------------------------------

bool ClassesPanel::not_saved() {
  host_.tell_about_classes(NoticeKind::Error, "This could not be saved. Check the free space on the disk, then try again.");
  return false;
}

bool ClassesPanel::add_class() {
  String name(allocator_);
  Id id;
  if (!service_ || !name.assign(class_name_.text().trimmed()) || name.empty()) return false;
  const bool good = service_->add_class(name, &id);
  {
    UiGuard lock(this);
    wanted_class_ = id;
  }
  refresh();
  return good || not_saved();
}

bool ClassesPanel::rename_class() {
  Id id;
  String name(allocator_);
  {
    UiGuard lock(this);
    if (!service_ || !chosen_class(&id) || !name.assign(class_name_.text().trimmed()) || name.empty()) return false;
  }
  return service_->rename_class(id, name) || not_saved();
}

bool ClassesPanel::ask_delete_class() {
  UiGuard lock(this);
  String line(allocator_);
  if (!service_ || !chosen_class(&asked_)) return false;
  question_ = Asked::Class;
  (void)format_message(&line, "Delete the class \"%1\"?", class_.selected_text());
  host_.ask_to_delete(line, "Its lessons and quizzes are deleted for good, and all answers to the quizzes. The learners stay, and what they learned.");
  return true;
}

bool ClassesPanel::toggle_member() {
  Id of, who;
  bool in = false;
  {
    UiGuard lock(this);
    if (!service_ || !chosen_class(&of) || !chosen(members_, member_ids_, &who)) return false;
    for (const Id& i : inside_.view()) in = in || i == who;
  }
  return service_->set_member(of, who, !in) || not_saved();
}

bool ClassesPanel::new_plan(bool quiz) {
  Id of, id;
  String title(allocator_);
  {
    UiGuard lock(this);
    if (!service_ || !chosen_class(&of) || !title.assign(plan_name_.text().trimmed()) || title.empty()) return false;
  }
  const bool good = service_->add_plan(of, title, quiz, &id);
  {
    UiGuard lock(this);
    wanted_plan_ = id;
  }
  refresh();
  return good || not_saved();
}

bool ClassesPanel::rename_plan() {
  Id id;
  String title(allocator_);
  {
    UiGuard lock(this);
    const PlanInfo* p = plan();
    if (!service_ || !p || !title.assign(plan_name_.text().trimmed()) || title.empty()) return false;
    id = p->id;
  }
  return service_->rename_plan(id, title) || not_saved();
}

bool ClassesPanel::ask_delete_plan() {
  UiGuard lock(this);
  const PlanInfo* p = plan();
  String line(allocator_);
  if (!service_ || !p) return false;
  asked_ = p->id;
  question_ = Asked::Plan;
  (void)format_message(&line, p->quiz ? "Delete the quiz \"%1\"?" : "Delete the lesson \"%1\"?", p->title);
  host_.ask_to_delete(line, p->quiz ? "All answers to it are deleted for good." : "What is in it stays in the courses, and the learners keep their progress.");
  return true;
}

void ClassesPanel::delete_asked() {
  const Asked what = question_;
  question_ = Asked::Nothing;
  if (!service_ || what == Asked::Nothing) return;
  if (!(what == Asked::Class ? service_->remove_class(asked_) : service_->remove_plan(asked_))) (void)not_saved();
}

bool ClassesPanel::give_or_close() {
  Id id;
  Stage stage;
  uint32_t wanted = 0;
  {
    UiGuard lock(this);
    const PlanInfo* p = plan();
    if (!service_ || !p) return false;
    id = p->id, stage = p->stage, wanted = p->quiz && !p->chosen ? p->questions : 0;
  }
  if (stage == Stage::Given) return service_->close_plan(id) || not_saved();
  switch (service_->give(id)) {
    case CourseService::Given::Ok: break;
    case CourseService::Given::NotSaved: return not_saved();
    case CourseService::Given::NoQuestions:
      host_.tell_about_classes(NoticeKind::Warning, "There are no questions for this quiz. Its exercises are not on this computer, or their answers cannot be checked here. Download them on the Learn page, or choose others.");
      return false;
    default: return false;
  }
  refresh();
  String text(allocator_);
  {
    UiGuard lock(this);
    const PlanInfo* p = plan();
    if (!p || !(p->id == id) || p->questions >= wanted) return true;
    (void)format_numbers(&text, p->questions == 1 ? "This quiz has only one question: the exercises have no more that can be checked here."
                                                   : "This quiz has only %1 questions: the exercises have no more that can be checked here.", p->questions);
  }
  host_.tell_about_classes(NoticeKind::Information, text);
  return true;
}

bool ClassesPanel::add(const Lesson& what, String* said) {
  Id id;
  String title(allocator_);
  bool quiz = false, fixed = false;
  {
    UiGuard lock(this);
    const PlanInfo* p = plan();
    if (!service_ || !p || !what.channel || !title.assign(p->title)) return false;
    id = p->id, quiz = p->quiz, fixed = p->chosen;
  }
  if (fixed) return said->assign("The questions of this quiz are chosen already. Make a new one on the Classes page."), false;
  uint32_t added = 0;
  if (!service_->add_to_plan(id, what, &added)) return not_saved();
  String number(allocator_);
  (void)number.append_uint(added);
  if (added) (void)format_message(said, added == 1 ? "Added to \"%2\"." : "%1 things were added to \"%2\".", number, title);
  else (void)format_message(said, quiz ? "Nothing was added to \"%1\": there is no exercise in it, or it has them already." : "Nothing was added to \"%1\": it has this already, or it is full.", title);
  return added != 0;
}

bool ClassesPanel::remove_part() {
  Id id;
  int32_t part;
  {
    UiGuard lock(this);
    const PlanInfo* p = plan();
    part = report_.selected_item();
    if (!service_ || !p || show_.selected_index() != 0 || part < 0) return false;
    id = p->id;
  }
  return service_->remove_part(id, static_cast<uint32_t>(part)) || not_saved();
}

bool ClassesPanel::move_part(bool down) {
  Id id;
  int32_t part;
  {
    UiGuard lock(this);
    const PlanInfo* p = plan();
    part = report_.selected_item();
    if (!service_ || !p || show_.selected_index() != 0 || part < 0) return false;
    id = p->id;
  }
  if (!service_->move_part(id, static_cast<uint32_t>(part), down)) return false;
  refresh();
  UiGuard lock(this);
  report_.select_item(down ? part + 1 : part - 1);      // (it goes with what was moved)
  return true;
}

bool ClassesPanel::save_report() {
  UiGuard lock(this);
  const PlanInfo* p = plan();
  String name(allocator_);
  if (!files_ || !p) return false;
  constexpr StringView kNotInNames = "/\\:*?\"<>|";
  for (const char c : p->title.view())
    if (!name.push_back(static_cast<uint8_t>(c) < 0x20 || kNotInNames.contains(c) ? '-' : c)) [[unlikely]] return false;
  if (!name.append(".csv")) [[unlikely]] return false;
  host_.ask_where_to_save(name);
  return true;
}

// Both tables, as text that a spreadsheet opens.
bool ClassesPanel::write_report(StringView path) {
  Id id;
  String text(allocator_);
  bool quiz = false;
  {
    UiGuard lock(this);
    const PlanInfo* p = plan();
    if (!service_ || !files_ || !p) return false;
    id = p->id, quiz = p->quiz;
    if (!append_cell("Class", false, &text) || !append_cell(class_.selected_text(), true, &text) || !append_cell(quiz ? "Quiz" : "Lesson", false, &text) || !append_cell(p->title, true, &text)) [[unlikely]] return false;
  }
  for (uint32_t table = 0; table < 2; ++table) {
    const bool by_learner = table == 0;
    Lines lines(allocator_);
    const StringView heads[kColumns] = {by_learner ? StringView("Learner") : quiz ? StringView("Question") : StringView("Contents"), "Done", "Right", "Time", "Last time"};
    if (!text.append("\r\n") || !make_report(id, by_learner, quiz, &lines)) [[unlikely]] return false;
    for (uint32_t c = 0; c < kColumns; ++c)
      if (!append_cell(heads[c], c + 1 == kColumns, &text)) [[unlikely]] return false;
    for (const UniquePointer<Line>& l : lines.view())
      for (uint32_t c = 0; c < kColumns; ++c)
        if (!append_cell(l->cells[c], c + 1 == kColumns, &text)) [[unlikely]] return false;
  }
  return save_text(*files_, allocator_, path, text) || not_saved();
}

bool ClassesPanel::delete_focused() {
  if (plans_.focused()) return ask_delete_plan();
  return report_.focused() && remove_.enabled() && remove_part();
}

Control* ClassesPanel::initial_focus() { return class_ids_.empty() ? static_cast<Control*>(&class_name_) : &plans_; }

// --- Layout -----------------------------------------------------------------

void ClassesPanel::layout() {
  const Rect2D all = client_rect();
  const int32_t left = all.x + kGap, right = all.x + static_cast<int32_t>(all.width) - kGap, top = all.y + kGap, bottom = all.y + static_cast<int32_t>(all.height) - kGap;
  const auto put = [](Control& c, int32_t x, int32_t y, int32_t width, int32_t height) {
    const Rect2D r = rect(x, y, width, height);
    place(c, r);
  };
  const auto label = [&](Label& l, int32_t x, int32_t y) {
    const int32_t w = Painter::text_width(l.text()) + kGap;
    put(l, x, y, w, kRowHeight);
    return x + w;
  };
  // A row of buttons that ends at `x`; gives where it begins.
  const auto buttons = [&](ArrayView<Button* const> row, int32_t x, int32_t y) {
    for (uint64_t i = row.size(); i-- > 0;) {
      const int32_t w = width_of(*row[i]);
      x -= w;
      put(*row[i], x, y, w, kRowHeight);
      x -= kGap;
    }
    return x;
  };
  Button* const naming[] = {&add_class_, &rename_class_, &drop_class_};
  int32_t end = buttons(naming, right, top), x = label(class_label_, left, top);
  const int32_t names = Painter::text_width(class_name_label_.text()) + kGap, half = (end - x - names - kGap) / 2;
  put(class_, x, top, half, kRowHeight);
  x = label(class_name_label_, x + half + kGap, top);
  put(class_name_, x, top, end - x, kRowHeight);

  const int32_t under = top + kRowHeight + kGap, side = kMembers < (right - left) / 3 ? kMembers : (right - left) / 3;
  put(members_label_, left, under, side, kLabel);
  put(members_, left, under + kLabel, side, bottom - kRowHeight - kGap - under - kLabel);
  members_.layout();
  put(member_, left, bottom - kRowHeight, width_of(member_), kRowHeight);

  const int32_t from = left + side + 2 * kGap, width = right - from, lines = Paragraph::height_of(kAboutLines);
  const int32_t rows = 3 * (kRowHeight + kGap) + kLabel + lines + 2 * kGap, room = bottom - under - rows, upper = room * 2 / 5;
  int32_t y = under;
  put(plans_label_, from, y, width, kLabel);
  y += kLabel;
  put(plans_, from, y, width, upper);
  plans_.layout();
  y += upper + kGap;
  put(about_, from, y, width, lines);
  y += lines + kGap;
  Button* const making[] = {&lesson_, &quiz_, &rename_plan_};
  end = buttons(making, right, y);
  x = label(plan_name_label_, from, y);
  put(plan_name_, x, y, end - x, kRowHeight);
  y += kRowHeight + kGap;
  x = from;
  Button* const doing[] = {&give_, &drop_plan_};
  for (Button* b : doing) {
    put(*b, x, y, width_of(*b), kRowHeight);
    x += width_of(*b) + kGap;
  }
  Button* const saving[] = {&save_};
  end = buttons(saving, right, y);
  x = label(count_label_, x, y);
  constexpr int32_t kCountWidth = 56;
  put(count_, x, y, kCountWidth, kRowHeight);
  x = label(show_label_, x + kCountWidth + kGap, y);
  put(show_, x, y, end - x, kRowHeight);
  y += kRowHeight + kGap;
  put(report_, from, y, width, bottom - kRowHeight - kGap - y);
  report_.layout();
  x = from;
  Button* const ordering[] = {&remove_, &up_, &down_};
  for (Button* b : ordering) {
    put(*b, x, bottom - kRowHeight, width_of(*b), kRowHeight);
    x += width_of(*b) + kGap;
  }
}

}  // namespace desktop
