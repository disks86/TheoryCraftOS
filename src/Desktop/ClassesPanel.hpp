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
// The Classes page of the Education window, for teachers: classes of the learners on this computer; lessons (things of the courses, in an order) and quizzes
// (questions of exercises) for them; and how everybody did. What goes into a lesson is chosen on the Learn page: EducationWindow::add_to_plan().
#pragma once
#include "Education/CourseService.hpp"
#include "Gui/Controls/Button.hpp"
#include "Gui/Controls/DropDown.hpp"
#include "Gui/Controls/Label.hpp"
#include "Gui/Controls/ListView.hpp"
#include "Gui/Controls/Panel.hpp"
#include "Gui/Controls/Paragraph.hpp"
#include "Gui/Controls/TextBox.hpp"
#include "Gui/NoticeDialog.hpp"

namespace desktop {

// What the page needs of its window.
class IClassesHost {
 public:
  virtual void tell_about_classes(gui::NoticeKind kind, StringView text) = 0;
  // Asks whether to delete something; on yes ClassesPanel::delete_asked() is called.
  virtual void ask_to_delete(StringView line, StringView more) = 0;
  // Asks where to save a report, then calls ClassesPanel::write_report().
  virtual void ask_where_to_save(StringView name) = 0;
  // What is selected changed, or what can be done with it.
  virtual void classes_changed() = 0;

 protected:
  constexpr IClassesHost() = default;
  ~IClassesHost() = default;
};

class ClassesPanel final : public gui::Panel {
 public:
  ClassesPanel(allocators::IAllocator& allocator, IClassesHost& host);
  void set_service(education::CourseService* service, filesystem::IFileSystem* files) { service_ = service, files_ = files; }

  // Reads everything again; what stays as it is is not touched.
  void refresh();
  void layout() override;
  gui::Control* initial_focus();
  // F5 and the like are the window's; Delete deletes what the list with the focus has selected.
  bool delete_focused();

  // The commands behind the controls. False: not possible now.
  bool add_class();
  bool rename_class();
  bool ask_delete_class();
  bool toggle_member();
  bool new_lesson() { return new_plan(false); }
  bool new_quiz() { return new_plan(true); }
  bool rename_plan();
  bool ask_delete_plan();
  bool give_or_close();
  bool remove_part();
  bool part_up() { return move_part(false); }
  bool part_down() { return move_part(true); }
  bool save_report();
  // Adds to the lesson or quiz that is selected; *said: what to tell the user.
  bool add(const education::Lesson& what, String* said);

  void delete_asked();
  bool write_report(StringView path);

  // The lesson or quiz that is selected; null: none. (With the UI lock.)
  const education::PlanInfo* plan() const;
  bool can_give() const { return give_.enabled(); }
  bool can_save() const { return save_.enabled(); }
  StringView give_text() const { return give_.text(); }

  gui::DropDown& class_choice() { return class_; }
  gui::TextBox& class_name() { return class_name_; }
  gui::ListView& members() { return members_; }
  gui::ListView& plans() { return plans_; }
  gui::TextBox& plan_name() { return plan_name_; }
  gui::ListView& report() { return report_; }
  gui::DropDown& report_choice() { return show_; }
  gui::DropDown& question_count() { return count_; }
  gui::Button& give_button() { return give_; }
  gui::Button& member_button() { return member_; }
  StringView about() const { return about_.text(); }

 private:
  static constexpr uint32_t kColumns = 5;
  struct Line {
    explicit Line(allocators::IAllocator& a) : cells{String(a), String(a), String(a), String(a), String(a)} {}
    education::Id id;
    String cells[kColumns];
  };
  using Lines = List<UniquePointer<Line>>;
  enum class Asked : uint8_t { Nothing, Class, Plan };

  // Puts the lines into a list; the selection stays on what it was on, or goes to `mark`.
  void show_lines(gui::ListView& list, List<education::Id>& ids, const Lines& lines, uint32_t columns, const education::Id& mark);
  [[nodiscard]] static bool chosen(const gui::ListView& list, const List<education::Id>& ids, education::Id* id);
  [[nodiscard]] bool chosen_class(education::Id* id) const;
  [[nodiscard]] bool make_report(const education::Id& plan, bool by_learner, bool quiz, Lines* lines);
  bool new_plan(bool quiz);
  bool move_part(bool down);
  bool not_saved();      // says so; false
  void update();
  void class_picked();
  void plan_picked();
  void other_report();
  void count_picked();
  template <auto command>
  static void call(void* self, gui::Control&) { (void)(static_cast<ClassesPanel*>(self)->*command)(); }

  allocators::IAllocator& allocator_;
  IClassesHost& host_;
  education::CourseService* service_ = nullptr;
  filesystem::IFileSystem* files_ = nullptr;
  gui::Label class_label_, class_name_label_;
  gui::DropDown class_;
  gui::TextBox class_name_;
  gui::Button add_class_, rename_class_, drop_class_;
  gui::Label members_label_;
  gui::ListView members_;
  gui::Button member_;
  gui::Label plans_label_, plan_name_label_;
  gui::ListView plans_;
  gui::TextBox plan_name_;
  gui::Button lesson_, quiz_, rename_plan_, give_, drop_plan_;
  gui::Label count_label_, show_label_;
  gui::DropDown count_, show_;
  gui::Button save_;
  gui::Paragraph about_;
  gui::ListView report_;
  gui::Button remove_, up_, down_;

  // What is shown (guarded by the UI lock).
  List<education::Id> class_ids_, member_ids_, plan_ids_, part_ids_;
  education::PlanList plan_rows_;
  List<education::Id> inside_;           // of member_ids_, those in the class
  education::Id wanted_class_, wanted_plan_;      // to be selected when they are there
  education::Id asked_;
  Asked question_ = Asked::Nothing;
  bool filling_ = false;                 // the selection changes because of refresh()
};

}  // namespace desktop
