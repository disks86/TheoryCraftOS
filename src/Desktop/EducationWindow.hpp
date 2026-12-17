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

// Education: courses from Kolibri's library - Khan Academy, PhET and others - with videos, exercises, interactive apps and books, for one or several learners. What
// was downloaded works without a network (docs/Education.md). Four pages:
//
//   Learn      what the learner was given by a teacher, and the courses on this computer, as folders: the list at the left has what is in the one that is open, the lesson itself is at the right. A search finds
//              lessons by their titles in all courses.
//   Library    the courses there are to get, by language. Adding one fetches its table of contents; then the whole, a topic or a single lesson can be downloaded.
//              Drives made with Kolibri can be imported.
//   Learners   who learns here, and how far each one is.
//   Classes    for teachers: lessons and quizzes for groups of learners, and reports (ClassesPanel.hpp).
//
// Lessons are shown by a WebBrowser in its viewer mode, which gets them from the files of the courses and from nowhere else, and PDF documents by a PdfView. The
// work is done by education::CourseService on threads of its own; this window shows its state. Every command is in the menu bar too.
#pragma once
#include "Desktop/ClassesPanel.hpp"
#include "Desktop/FileDialog.hpp"
#include "Desktop/HandlerThread.hpp"
#include "Desktop/WebBrowser.hpp"
#include "Education/CourseService.hpp"
#include "Gui/Controls/Button.hpp"
#include "Gui/Controls/ContextMenu.hpp"
#include "Gui/Controls/DropDown.hpp"
#include "Gui/Controls/Label.hpp"
#include "Gui/Controls/ListView.hpp"
#include "Gui/Controls/Menu.hpp"
#include "Gui/Controls/Panel.hpp"
#include "Gui/Controls/Paragraph.hpp"
#include "Gui/Controls/PdfView.hpp"
#include "Gui/Controls/ProgressBar.hpp"
#include "Gui/Controls/TabControl.hpp"
#include "Gui/Controls/TextBox.hpp"
#include "Gui/MessageDialog.hpp"
#include "Gui/NoticeDialog.hpp"
#include "Gui/Windows/Frame.hpp"

namespace desktop {

class EducationWindow : public gui::Frame, private IClassesHost {
 public:
  enum Page : int32_t { kLearn, kLibrary, kLearners, kClasses };

  explicit EducationWindow(allocators::IAllocator& allocator);
  ~EducationWindow();

  // What the courses are kept in and fetched with (its `changed` is taken by the window). Everything in it must outlive the window. Without files the window does
  // nothing.
  void set_host(const education::EducationHost& host);
  void set_file_dialog(FileDialog* dialog) { file_dialog_ = dialog; }
  void set_notices(gui::NoticeDialog* notices);
  void set_clock(const uint64_t* now_us);
  // Fired when a lesson leads to an address in the Internet (address_to_open()) and the user agreed to go there.
  void on_open_web(gui::Handler handler) { open_web_handler_ = handler; }
  StringView address_to_open() const { return leaving_address_; }
  // Called by the desktop's loop.
  void tick(uint64_t uptime_us);
  // Ends everything that is going on, for good; before what the host points to goes away.
  void shut_down();

  // The commands behind the controls. False: not possible now.
  bool go_home();                        // the list of the courses
  bool go_up();
  bool open_selected();                  // a course, a topic, or a lesson
  bool open_lesson(const education::Lesson& lesson);
  bool open_quiz(const education::Id& quiz);
  bool open_next();                      // the lesson behind the one that is shown, of those that are here
  bool search();                         // what is in the search box
  void clear_search();
  bool download_selected();              // asks first when it is a lot
  bool ask_delete_selected();
  bool finish_lesson();                  // "I have finished this"; again: it begins anew
  bool add_selected();                   // Library: the table of contents, or the newer version
  bool download_course();
  bool browse_course();                  // on the Learn page
  bool ask_delete_course();
  bool import_folder();                  // asks for a file in it
  bool refresh_list();
  void stop_download();
  bool resume_download();
  bool add_learner();                    // with the name in the box
  bool rename_learner();
  bool add_to_plan();                    // what is selected on the Learn page goes into the lesson or quiz that is selected on the Classes page
  bool choose_learner();                 // the one selected in the list
  bool ask_delete_learner();
  void show_page(Page page) { tabs_.select_page(page); }

  education::CourseService* service() { return service_.get(); }
  // Shows what is new. The window does so by itself while it is open.
  void refresh();
  // The same on the window's own thread; when it has been opened.
  void refresh_soon() { on_changed(this); }

  gui::TabControl& tabs() { return tabs_; }
  WebBrowser& reader() { return reader_; }
  gui::PdfView& document() { return document_; }
  gui::TextBox& search_box() { return search_; }
  gui::DropDown& learner_choice() { return learner_; }
  gui::DropDown& language_choice() { return language_; }
  gui::ListView& contents() { return contents_; }
  gui::ListView& courses() { return courses_; }
  gui::ListView& people() { return people_; }
  ClassesPanel& classes() { return classes_; }
  gui::TextBox& filter_box() { return filter_; }
  gui::TextBox& name_box() { return name_; }
  gui::Button& open_button() { return open_; }
  gui::Button& next_button() { return next_; }
  gui::Button& download_button() { return download_; }
  gui::Button& add_button() { return add_; }
  gui::Button& stop_button() { return stop_; }
  gui::ProgressBar& progress_bar() { return progress_; }
  gui::MenuBar& menu_bar() { return menu_; }
  gui::MessageDialog& question() { return ask_; }
  StringView status() const { return status_.text(); }
  StringView path() const { return path_.text(); }
  StringView about() const { return about_.text(); }

  bool on_key(const gui::KeyArgs& args) override;
  void layout() override;
  gui::Control* initial_focus() override;
  void window_closed(gui::Window* window) override;
  // A folder or a drive that Kolibri wrote, from a file explorer.
  bool accepts_drop(StringView text, int32_t x, int32_t y, const gui::Control* source) const override;
  void on_drop(StringView text, int32_t x, int32_t y, const gui::Control* source) override;

 private:
  // One page: it asks the window to place what is on it.
  class PagePanel final : public gui::Panel {
   public:
    PagePanel(allocators::IAllocator& allocator, EducationWindow& owner, void (EducationWindow::*arrange)(const gui::Rect2D&)) : Panel(allocator), owner_(owner), arrange_(arrange) { set_style(gui::PanelStyle::Transparent); }
    void layout() override { (owner_.*arrange_)(client_rect()); }

   private:
    EducationWindow& owner_;
    void (EducationWindow::*arrange_)(const gui::Rect2D&);
  };
  // A text box whose Enter does what the button beside it does.
  class EnterBox final : public gui::TextBox {
   public:
    EnterBox(allocators::IAllocator& allocator, gui::Button& button, const gui::Handler& enter) : TextBox(allocator), button_(button), enter_(enter) {}
    bool on_key(const gui::KeyArgs& args) override;

   private:
    gui::Button& button_;
    gui::Handler enter_;
  };
  // A row of the list on the Learn page.
  struct Row {
    explicit Row(allocators::IAllocator& a) : title(a), kind(a), state(a), about(a) {}
    education::Id id;                    // of the node, or of the lesson or quiz
    education::Lesson lesson;            // the course itself, a topic, or a thing; no channel: a lesson or quiz that was given
    bool quiz = false;
    bool folder = false, here = false, busy = false;
    uint64_t missing = 0;                // bytes to download
    String title, kind, state, about;
  };
  using Rows = List<UniquePointer<Row>>;
  // A row of the Library page.
  struct Course {
    explicit Course(allocators::IAllocator& a) : name(a), about(a), language(a), size(a), things(a), state(a) {}
    education::Id id;
    bool here = false, newer = false, offered = false, busy = false;
    uint64_t missing = 0;
    String name, about, language, size, things, state;
  };
  using Courses = List<UniquePointer<Course>>;
  enum class Question : uint8_t { None, Download, DeleteFiles, DeleteCourse, DeleteLearner, DeleteInClass, Web };

  void arrange_learn(const gui::Rect2D& area);
  void arrange_library(const gui::Rect2D& area);
  void arrange_learners(const gui::Rect2D& area);
  // Works out what the list on the Learn page has (takes a moment for a large course: without the UI lock) and shows it.
  void show_contents();
  [[nodiscard]] bool make_rows(const SharedPointer<education::Channel>& channel, uint32_t topic, StringView words, Rows* rows);
  [[nodiscard]] bool make_row(const education::Lesson& lesson, bool full_path, Row* row);
  void show_courses();
  void show_languages();
  void show_learners();
  void show_status();
  void show_about();
  void update_controls();
  const Row* chosen() const;             // null: none
  const Course* chosen_course() const;
  bool chosen_learner(education::Id* id) const;
  void go_to(const SharedPointer<education::Channel>& channel, uint32_t topic, const education::Id& select, const education::Id& plan = {});
  [[nodiscard]] bool make_given_rows(Rows* rows);
  void tell_about_classes(gui::NoticeKind kind, StringView text) override { tell(kind, text); }
  void ask_to_delete(StringView line, StringView more) override { ask(Question::DeleteInClass, line, more, "Delete"); }
  void ask_where_to_save(StringView name) override;
  void classes_changed() override;
  bool start_download(const education::Lesson& what, uint64_t bytes);
  void leave_lesson();                   // the page and the document are closed
  void ask(Question question, StringView line, StringView more, StringView accept);
  void tell(gui::NoticeKind kind, StringView text);
  void note_pages();                     // how far the document was read
  // Whether the page view is to open an address. On the page's thread.
  bool visit(StringView address);

  static bool on_visit(void* self, StringView address);
  static void on_changed(void* self);      // the service, or the page view
  static void run_refresh(void* self, gui::Control&);
  static void run_used(void* self, gui::Control&);
  static void on_answer(void* self, gui::Control&);
  static void on_import_chosen(void* self, gui::Control&);
  static void on_report_chosen(void* self, gui::Control&);
  void give_or_close() { (void)classes_.give_or_close(); }
  void delete_plan() { (void)classes_.ask_delete_plan(); }
  void save_report() { (void)classes_.save_report(); }
  void show_classes() { tabs_.select_page(kClasses); }
  template <auto command>
  static void call(void* self, gui::Control&) { (void)(static_cast<EducationWindow*>(self)->*command)(); }
  void content_selected();
  void learner_picked();
  void learner_selected();
  void filter_changed();
  void course_selected();
  void course_activated();
  void delete_chosen();
  void find();
  void zoom_in();
  void zoom_out();
  void zoom_reset();
  void zoom_by(int32_t direction);
  void toggle_small();
  void toggle_teaching();
  void show_help();
  void show_about_box();
  void leave() { close(); }

  allocators::IAllocator& allocator_;
  gui::MenuBar menu_;
  gui::MenuItem *import_item_ = nullptr, *zoom_in_item_ = nullptr, *zoom_out_item_ = nullptr, *teaching_item_ = nullptr, *home_item_ = nullptr, *up_item_ = nullptr, *open_item_ = nullptr, *next_item_ = nullptr,
                *finish_item_ = nullptr, *download_item_ = nullptr, *delete_item_ = nullptr, *add_item_ = nullptr, *course_item_ = nullptr, *browse_item_ = nullptr, *drop_item_ = nullptr, *refresh_item_ = nullptr,
                *stop_item_ = nullptr, *resume_item_ = nullptr, *small_item_ = nullptr, *list_open_item_ = nullptr, *list_download_item_ = nullptr, *list_delete_item_ = nullptr, *list_browse_item_ = nullptr,
                *list_add_item_ = nullptr, *list_course_item_ = nullptr, *list_drop_item_ = nullptr, *plan_item_ = nullptr, *list_plan_item_ = nullptr, *give_item_ = nullptr, *plan_drop_item_ = nullptr, *report_item_ = nullptr;
  gui::TabControl tabs_;
  PagePanel learn_page_, library_page_, learners_page_;
  gui::Label status_;
  // Learn
  gui::Label learner_label_, search_label_, path_;
  gui::DropDown learner_;
  gui::Button find_, clear_;
  EnterBox search_;
  gui::Button home_, up_, open_, next_, finish_, download_, delete_;
  gui::ListView contents_;
  gui::ContextMenu contents_menu_;
  gui::Paragraph about_;
  WebBrowser reader_;
  gui::PdfView document_;
  // Library
  gui::Label filter_label_, language_label_;
  gui::TextBox filter_;
  gui::DropDown language_;
  gui::ListView courses_;
  gui::ContextMenu courses_menu_;
  gui::Paragraph course_about_;
  gui::Button add_, course_, browse_, drop_, import_, stop_, resume_;
  gui::ProgressBar progress_;
  // Learners
  gui::ListView people_;
  gui::Label name_label_;
  gui::Button add_learner_;
  EnterBox name_;
  gui::Button choose_, rename_, remove_;
  gui::Paragraph people_about_;
  // Classes
  ClassesPanel classes_;

  gui::MessageDialog ask_;
  Question question_ = Question::None;
  education::Lesson asked_;              // what a question is about
  education::Id asked_id_;
  FileDialog* file_dialog_ = nullptr;
  gui::NoticeDialog* notices_ = nullptr;
  gui::Handler open_web_handler_;
  String leaving_address_;
  filesystem::IFileSystem* files_ = nullptr;

  // What is shown (guarded by the UI lock).
  education::EducationStatus shown_;
  SharedPointer<education::Channel> place_;      // the course whose topic is open; null: all courses
  uint32_t topic_ = 0;
  education::Id plan_;                   // the lesson of a teacher's that is open in place of a topic
  String words_;                         // what was searched for; "": the topic is listed
  education::Id select_;                 // what is to be selected when the list is made
  uint32_t contents_serial_ = 0;         // goes up with every other place, so that a list that comes too late is not shown
  Rows rows_;
  Courses course_rows_;
  List<String> language_codes_;          // of language_, the first is "" (all)
  List<education::Id> learner_ids_;      // of learner_
  List<education::Id> people_ids_;       // of people_
  education::Lesson lesson_;             // what is shown at the right; no channel: nothing
  education::Look look_ = education::Look::Nothing;
  education::Id quiz_;                   // the quiz that is shown instead
  String note_;                          // what the status line says until something else is selected
  uint32_t pages_seen_ = 0;              // of the document
  uint64_t tick_us_ = 0, used_us_ = 0;   // how long an app was used that was not told yet
  bool first_ = true, network_ = false, asked_list_ = false;
  HandlerThread worker_;                 // refreshes
  UniquePointer<education::CourseService> service_;
  UniquePointer<education::CoursePages> pages_;
};

}  // namespace desktop
