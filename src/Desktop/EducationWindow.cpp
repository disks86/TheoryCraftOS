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
#include "Desktop/EducationWindow.hpp"
#include "Desktop/Format.hpp"
#include "FileSystem/SystemLayout.hpp"
#include "Gui/Window.hpp"
#include "Gui/Windows/WindowManager.hpp"
#include "Hardware/Keyboard/KeyCodes.hpp"
#include "Kernel/Thread.hpp"
#include "Utility/Move.hpp"

namespace desktop {

using namespace gui;
using namespace education;

namespace {

constexpr StringView kTitle = "Education";
constexpr int32_t kGap = 6, kRowHeight = Painter::kControlHeight, kLabel = 20, kMenuBar = 22, kListWidth = 360, kAboutLines = 6, kDetailLines = 3;
constexpr uint32_t kRefreshPauseUs = 150000;      // between two looks at the service while it is busy
constexpr uint64_t kAskBytes = 500u << 20;        // a larger download is asked about first
constexpr uint64_t kUsedUs = 15000000;            // how often the time in an app is written down
constexpr uint8_t kHomeKey = 0x4A;

constexpr StringView kBlank =
    "<!DOCTYPE html><html><head><title></title></head><body><h1>Education</h1>"
    "<p>Courses from Kolibri's free library: Khan Academy, PhET and many others. What you download works without a network.</p>"
    "<h2>To learn</h2><ul><li>Choose a course in the list at the left, then choose Open. Open a topic the same way until you see lessons.</li>"
    "<li>Open a lesson. Next goes on to the lesson after it.</li>"
    "<li>Your progress is kept for the learner chosen at the top. Each person can have a name of their own on the Learners page.</li></ul>"
    "<h2>To get a course</h2><ol><li>Choose the Library page, then a course in your language, then Add. This gets its table of contents, which is small.</li>"
    "<li>Download gets everything in the course. To get only a part, open the course, choose a topic or a lesson, then choose Download.</li></ol>"
    "<p>Courses can also be copied from a drive that was made with Kolibri: choose Import on the Library page.</p></body></html>";

Rect2D rect(int32_t x, int32_t y, int32_t width, int32_t height) { return {x, y, static_cast<uint32_t>(width > 0 ? width : 0), static_cast<uint32_t>(height > 0 ? height : 0)}; }
int32_t width_of(const Button& b) { return Button::standard_size_for(b.text()).width; }
StringView shortened(StringView address) { return address.first(address.size() < 70 ? address.size() : 70); }

bool contains_folded(StringView text, StringView wanted) {
  if (wanted.size() > text.size()) return false;
  for (uint64_t i = 0; i + wanted.size() <= text.size(); ++i)
    if (text.substr(i, wanted.size()).equals_ignore_case(wanted)) return true;
  return false;
}

// "%1 of %2" and the like with numbers
bool format_numbers(String* out, StringView pattern, uint64_t a, uint64_t b = 0) {
  String first(out->allocator()), second(out->allocator());
  return first.append_uint(a) && second.append_uint(b) && format_message(out, pattern, first, second);
}

// "3 h 20 min", "5 min"
bool format_time(uint64_t seconds, String* out) {
  const uint64_t minutes = (seconds + 30) / 60;
  return minutes < 60 ? format_numbers(out, "%1 min", minutes) : format_numbers(out, "%1 h %2 min", minutes / 60, minutes % 60);
}

void set(Button* b, MenuItem* item, MenuItem* other, bool on) {
  if (b && b->enabled() != on) b->set_enabled(on);
  if (item && item->enabled() != on) item->set_enabled(on);
  if (other && other->enabled() != on) other->set_enabled(on);
}

int32_t index_of(ArrayView<const Id> ids, const Id& wanted) {
  for (uint64_t i = 0; i < ids.size(); ++i)
    if (ids[i] == wanted) return static_cast<int32_t>(i);
  return -1;
}

}  // namespace

EducationWindow::EducationWindow(allocators::IAllocator& a)
    : Frame(a), allocator_(a), menu_(a), tabs_(a), learn_page_(a, *this, &EducationWindow::arrange_learn), library_page_(a, *this, &EducationWindow::arrange_library), learners_page_(a, *this, &EducationWindow::arrange_learners),
      status_(a), learner_label_(a), search_label_(a), path_(a), learner_(a), find_(a), clear_(a), search_(a, find_, {&call<&EducationWindow::search>, this}), home_(a), up_(a), open_(a), next_(a), finish_(a), download_(a),
      delete_(a), contents_(a), contents_menu_(a), about_(a), reader_(a), document_(a), filter_label_(a), language_label_(a), filter_(a), language_(a), courses_(a), courses_menu_(a), course_about_(a), add_(a), course_(a),
      browse_(a), drop_(a), import_(a), stop_(a), resume_(a), progress_(a), people_(a), name_label_(a), add_learner_(a), name_(a, add_learner_, {&call<&EducationWindow::add_learner>, this}), choose_(a), rename_(a),
      remove_(a), people_about_(a), classes_(a, *this), ask_(a), leaving_address_(a), shown_(a), words_(a), rows_(a), course_rows_(a), language_codes_(a), learner_ids_(a), people_ids_(a), note_(a), worker_(a) {
  using W = EducationWindow;
  set_title(kTitle);
  set_bounds({40, 20, 940, 650});
  set_padding(Insets::all(6));
  set_minimize_enabled(true);

  if (Menu* file = menu_.add_menu("File")) {
    import_item_ = file->add_item("Import...", {&call<&W::import_folder>, this}, "Ctrl+O");
    file->add_separator();
    file->add_item("Exit", {&call<&W::leave>, this});
  }
  if (Menu* edit = menu_.add_menu("Edit")) edit->add_item("Find", {&call<&W::find>, this}, "Ctrl+F");
  if (Menu* view = menu_.add_menu("View")) {
    zoom_in_item_ = view->add_item("Zoom In", {&call<&W::zoom_in>, this}, "Ctrl+Plus");
    zoom_out_item_ = view->add_item("Zoom Out", {&call<&W::zoom_out>, this}, "Ctrl+Minus");
    view->add_item("Actual Size", {&call<&W::zoom_reset>, this}, "Ctrl+0");
    view->add_separator();
    teaching_item_ = view->add_item("Materials for Teachers", {&call<&W::toggle_teaching>, this});
  }
  if (Menu* learn = menu_.add_menu("Learn")) {
    home_item_ = learn->add_item("All Courses", {&call<&W::go_home>, this}, "Alt+Home");
    up_item_ = learn->add_item("Up One Level", {&call<&W::go_up>, this}, "Alt+Up");
    open_item_ = learn->add_item("Open", {&call<&W::open_selected>, this});
    next_item_ = learn->add_item("Next Lesson", {&call<&W::open_next>, this}, "Ctrl+N");
    finish_item_ = learn->add_item("Finished", {&call<&W::finish_lesson>, this}, "Ctrl+D");
    learn->add_separator();
    download_item_ = learn->add_item("Download", {&call<&W::download_selected>, this});
    delete_item_ = learn->add_item("Delete...", {&call<&W::ask_delete_selected>, this}, "Del");
  }
  if (Menu* library = menu_.add_menu("Library")) {
    browse_item_ = library->add_item("Open Course", {&call<&W::browse_course>, this});
    add_item_ = library->add_item("Add Course", {&call<&W::add_selected>, this});
    course_item_ = library->add_item("Download Whole Course...", {&call<&W::download_course>, this});
    drop_item_ = library->add_item("Delete Course...", {&call<&W::ask_delete_course>, this}, "Del");
    library->add_separator();
    stop_item_ = library->add_item("Stop Download", {&call<&W::stop_download>, this});
    resume_item_ = library->add_item("Resume Downloads", {&call<&W::resume_download>, this});
    small_item_ = library->add_item("Download Small Videos", {&call<&W::toggle_small>, this});
    library->add_separator();
    refresh_item_ = library->add_item("Refresh List", {&call<&W::refresh_list>, this}, "F5");
  }
  if (Menu* teach = menu_.add_menu("Class")) {
    plan_item_ = teach->add_item("Add to Lesson or Quiz", {&call<&W::add_to_plan>, this}, "Ctrl+L");
    teach->add_separator();
    give_item_ = teach->add_item("Give to Class", {&call<&W::give_or_close>, this});
    plan_drop_item_ = teach->add_item("Delete Lesson or Quiz...", {&call<&W::delete_plan>, this});
    report_item_ = teach->add_item("Save Report...", {&call<&W::save_report>, this});
    teach->add_separator();
    teach->add_item("Show Classes", {&call<&W::show_classes>, this});
  }
  if (Menu* help = menu_.add_menu("Help")) {
    help->add_item("Help Topics", {&call<&W::show_help>, this}, "F1");
    help->add_separator();
    help->add_item("About Education", {&call<&W::show_about_box>, this});
  }

  struct Command {
    Button* button;
    StringView text;
    void (*function)(void*, Control&);
  };
  const Command commands[] = {
      {&find_, "Find", &call<&W::search>},          {&clear_, "Clear", &call<&W::clear_search>},    {&home_, "All Courses", &call<&W::go_home>},     {&up_, "Up", &call<&W::go_up>},
      {&open_, "Open", &call<&W::open_selected>},   {&next_, "Next", &call<&W::open_next>},         {&finish_, "Finished", &call<&W::finish_lesson>}, {&download_, "Download", &call<&W::download_selected>},
      {&delete_, "Delete...", &call<&W::ask_delete_selected>}, {&add_, "Add", &call<&W::add_selected>}, {&course_, "Download", &call<&W::download_course>}, {&browse_, "Open", &call<&W::browse_course>},
      {&drop_, "Delete...", &call<&W::ask_delete_course>}, {&import_, "Import...", &call<&W::import_folder>}, {&stop_, "Stop", &call<&W::stop_download>}, {&resume_, "Resume", &call<&W::resume_download>},
      {&add_learner_, "Add", &call<&W::add_learner>}, {&choose_, "Learn as This One", &call<&W::choose_learner>}, {&rename_, "Rename", &call<&W::rename_learner>}, {&remove_, "Delete...", &call<&W::ask_delete_learner>},
  };
  for (const Command& c : commands) {
    c.button->set_text(c.text);
    c.button->on_click({c.function, this});
  }

  // Learn
  learner_label_.set_text("Learner:");
  search_label_.set_text("Search:");
  search_.set_max_length(200);
  learner_.on_selection_changed({&call<&W::learner_picked>, this});
  (void)contents_.add_column("Title", 195);
  (void)contents_.add_column("State", 145);
  (void)contents_.add_column("Kind", 130);
  contents_.set_view_mode(ViewMode::Details);
  contents_.on_selection_changed({&call<&W::content_selected>, this});
  contents_.on_item_activated({&call<&W::open_selected>, this});
  list_open_item_ = contents_menu_.add_item("Open", {&call<&W::open_selected>, this});
  list_download_item_ = contents_menu_.add_item("Download", {&call<&W::download_selected>, this});
  list_delete_item_ = contents_menu_.add_item("Delete...", {&call<&W::ask_delete_selected>, this});
  list_plan_item_ = contents_menu_.add_item("Add to Lesson or Quiz", {&call<&W::add_to_plan>, this});
  contents_.set_context_menu(&contents_menu_);
  about_.set_lines(kAboutLines);
  WebBrowser::Viewer viewer;
  viewer.open = &W::on_visit;
  viewer.changed = &W::on_changed;
  viewer.context = this;
  viewer.blank = kBlank;
  reader_.set_viewer(viewer);
  document_.set_visible(false);
  document_.on_changed({&call<&W::note_pages>, this});
  Control* const on_learn[] = {&learner_label_, &learner_, &search_label_, &search_, &find_, &clear_, &home_, &up_, &open_, &next_, &finish_, &download_, &delete_, &path_, &contents_, &about_, &document_};
  for (Control* c : on_learn) learn_page_.add(c);      // (in reading order, which is the order Tab takes)
  (void)embed(&reader_, &learn_page_);

  // Library
  filter_label_.set_text("Search:");
  language_label_.set_text("Language:");
  filter_.set_max_length(100);
  filter_.on_changed({&call<&W::filter_changed>, this});
  language_.on_selection_changed({&call<&W::filter_changed>, this});
  (void)courses_.add_column("Course", 290);
  (void)courses_.add_column("Language", 150);
  (void)courses_.add_column("Size", 90, Align::Right);
  (void)courses_.add_column("Lessons", 80, Align::Right);
  (void)courses_.add_column("State", 220);
  courses_.set_view_mode(ViewMode::Details);
  courses_.on_selection_changed({&call<&W::course_selected>, this});
  courses_.on_item_activated({&call<&W::course_activated>, this});
  list_browse_item_ = courses_menu_.add_item("Open", {&call<&W::browse_course>, this});
  list_add_item_ = courses_menu_.add_item("Add", {&call<&W::add_selected>, this});
  list_course_item_ = courses_menu_.add_item("Download Whole Course...", {&call<&W::download_course>, this});
  list_drop_item_ = courses_menu_.add_item("Delete...", {&call<&W::ask_delete_course>, this});
  courses_.set_context_menu(&courses_menu_);
  course_about_.set_lines(kDetailLines);
  progress_.set_maximum(1000);
  Control* const on_library[] = {&filter_label_, &filter_, &language_label_, &language_, &courses_, &course_about_, &browse_, &add_, &course_, &drop_, &import_, &stop_, &resume_, &progress_};
  for (Control* c : on_library) library_page_.add(c);

  // Learners
  name_label_.set_text("Name:");
  name_.set_max_length(Learner::kMaxName);
  name_.on_changed({&call<&W::update_controls>, this});
  (void)people_.add_column("Learner", 250);
  (void)people_.add_column("Finished", 90, Align::Right);
  (void)people_.add_column("Begun", 90, Align::Right);
  (void)people_.add_column("Time", 110, Align::Right);
  (void)people_.add_column("Last time", 150);
  people_.set_view_mode(ViewMode::Details);
  people_.on_selection_changed({&call<&W::learner_selected>, this});
  people_.on_item_activated({&call<&W::choose_learner>, this});
  people_about_.set_lines(2);
  people_about_.set_text("Each learner has a progress of their own, kept on this computer only. To add one, type a name and choose Add. There are no passwords: everybody who uses this computer can see it.");
  Control* const on_learners[] = {&people_, &people_about_, &choose_, &remove_, &name_label_, &name_, &add_learner_, &rename_};
  for (Control* c : on_learners) learners_page_.add(c);

  (void)tabs_.add_page("Learn", &learn_page_);
  (void)tabs_.add_page("Library", &library_page_);
  (void)tabs_.add_page("Learners", &learners_page_);
  (void)tabs_.add_page("Classes", &classes_);
  tabs_.on_selection_changed({&call<&W::refresh>, this});
  add(&menu_);
  add(&tabs_);
  add(&status_);
  ask_.on_result({&W::on_answer, this});
  show_languages();
  show_status();
  show_about();
  update_controls();
}

EducationWindow::~EducationWindow() { shut_down(); }

void EducationWindow::shut_down() {
  reader_.drop_page();      // (it asks the service for pages)
  worker_.stop();           // (no refresh any more, and none can be queued)
  document_.pages().shut_down();
  service_.reset();
}

void EducationWindow::set_notices(NoticeDialog* notices) {
  notices_ = notices;
  reader_.set_notices(notices);
}

void EducationWindow::set_clock(const uint64_t* now_us) {
  contents_.set_clock(now_us);
  courses_.set_clock(now_us);
  people_.set_clock(now_us);
}

void EducationWindow::set_host(const EducationHost& host) {
  if (service_ || !host.files) return;
  EducationHost mine = host;
  mine.changed = &EducationWindow::on_changed;
  mine.context = this;
  UniquePointer<CourseService> made = UniquePointer<CourseService>::make(allocator_, allocator_, mine);
  if (!made) [[unlikely]] return;
  UniquePointer<CoursePages> pages = UniquePointer<CoursePages>::make(allocator_, static_cast<ICourses&>(*made), allocator_);
  List<Id> any(allocator_);
  if (!pages || !made->store().channels(&any)) [[unlikely]] return;
  CourseService& service = *made;
  {
    UiGuard lock(this);
    files_ = host.files;
    network_ = host.network != nullptr;
    service_ = util::move(made);
    pages_ = util::move(pages);
    classes_.set_service(service_.get(), host.files);
    if (any.empty()) tabs_.select_page(kLibrary);      // (there is nothing to learn from yet)
  }
  service.start();
  reader_.set_zoom(service.zoom());
  reader_.set_page_loader(pages_.get());
  if (small_item_) small_item_->set_checked(service.small_videos());
  if (teaching_item_) teaching_item_->set_checked(service.teaching());
  refresh_soon();
}

// --- Lessons ----------------------------------------------------------------

bool EducationWindow::on_visit(void* self, StringView address) { return static_cast<EducationWindow*>(self)->visit(address); }

bool EducationWindow::visit(StringView address) {
  Id node;
  String text(allocator_);
  if (!service_) return false;
  UiGuard lock(this);
  if (parse_quiz_address(allocator_, address, &node)) return node == quiz_;
  if (parse_address(allocator_, address, &node)) return lesson_.channel && lesson_.node().id == node;      // (a lesson leads to no other one)
  if (ask_.showing()) return false;
  if (!open_web_handler_ || !(address.starts_with("http://") || address.starts_with("https://"))) {
    (void)format_message(&text, "This link leads to something that is not in the course: %1", shortened(address));
    tell(NoticeKind::Information, text);
    return false;
  }
  if (!leaving_address_.assign(address)) [[unlikely]] return false;
  (void)format_message(&text, "This link leads to the Internet: %1", shortened(address));
  ask(Question::Web, text, "It is not in the course. To open it, a network connection is needed.", "Open");
  return false;
}

void EducationWindow::leave_lesson() {
  {
    UiGuard lock(this);
    lesson_ = Lesson();
    quiz_ = Id();
    look_ = Look::Nothing;
    used_us_ = 0;
    if (document_.visible()) document_.set_visible(false), reader_.set_visible(true);
  }
  document_.pages().close();
  reader_.close_page();
  if (pages_) pages_->let_go();
}

bool EducationWindow::open_lesson(const Lesson& lesson) {
  if (!service_ || !lesson.channel) return false;
  const ContentFile* file = nullptr;
  const Look look = look_of(service_->store(), lesson, &file);
  if (look == Look::Nothing) return false;
  String where(allocator_);
  if (look == Look::Pdf ? !CourseStore::file_path(file->md5, file->type, &where) : !lesson_address(lesson, &where)) [[unlikely]] return false;
  const uint32_t place = service_->study(lesson).place;
  {
    UiGuard lock(this);
    lesson_ = lesson;
    quiz_ = Id();
    look_ = look;
    used_us_ = 0;
    pages_seen_ = place;
    document_.set_visible(look == Look::Pdf);
    reader_.set_visible(look != Look::Pdf);
    tabs_.select_page(kLearn);
  }
  bool opened = false;
  if (look == Look::Pdf) {
    reader_.close_page();      // (a video that plays stops)
    document_.set_hint("Opening the document...");
    opened = document_.pages().open(*files_, where);
    document_.set_fit(PdfView::Fit::Width);
    document_.update();
  } else {
    document_.pages().close();
    opened = reader_.navigate(where);
  }
  UiGuard lock(this);
  if (learn_page_.bounds().width) learn_page_.layout();
  if (window()) window()->set_focus(look == Look::Pdf ? static_cast<Control*>(&document_) : &reader_.page());
  show_status();
  update_controls();
  return opened;
}

bool EducationWindow::open_quiz(const Id& quiz) {
  String where(allocator_);
  if (!service_ || !quiz_address(quiz, &where)) return false;
  leave_lesson();
  {
    UiGuard lock(this);
    quiz_ = quiz;
    look_ = Look::Page;
    tabs_.select_page(kLearn);
  }
  const bool opened = reader_.navigate(where);
  UiGuard lock(this);
  if (window()) window()->set_focus(&reader_.page());
  show_status();
  update_controls();
  return opened;
}

void EducationWindow::note_pages() {
  document_.update();
  Report report;
  Lesson lesson;
  {
    UiGuard lock(this);
    if (!service_ || look_ != Look::Pdf || !lesson_.channel) return;
    if (document_.pages().status().state == document::pdf::PdfPages::State::Failed) {
      document_.set_hint("This document cannot be read. Delete it and download it again.");
      return;
    }
    const uint32_t page = document_.current_page(), count = document_.page_count();
    if (count == 0 || page + 1 <= pages_seen_) return;
    pages_seen_ = page + 1;
    report.what = Report::What::Read;
    report.seen = report.place = page + 1;
    report.length = count;
    lesson = lesson_;
  }
  Study now;
  (void)service_->report(lesson, report, &now);
}

void EducationWindow::tick(uint64_t uptime_us) {
  reader_.tick(uptime_us);
  UiGuard lock(this);
  const uint64_t since = uptime_us > tick_us_ ? uptime_us - tick_us_ : 0;
  tick_us_ = uptime_us;
  const bool used = lesson_.channel && (lesson_.node().kind == Kind::App || lesson_.node().kind == Kind::H5p) && look_ == Look::Page && active() && tabs_.selected_page() == kLearn;
  constexpr uint64_t kPause = 2000000;      // (longer: the computer slept)
  if (!used || since > kPause) return;
  used_us_ += since;
  if (used_us_ >= kUsedUs) worker_.post({&EducationWindow::run_used, this}, *this, true);
}

void EducationWindow::run_used(void* self, Control&) {
  EducationWindow& w = *static_cast<EducationWindow*>(self);
  Lesson lesson;
  Report report;
  {
    UiGuard lock(&w);
    report.what = Report::What::Used;
    report.seconds = static_cast<uint32_t>(w.used_us_ / 1000000);
    w.used_us_ = 0;
    lesson = w.lesson_;
  }
  Study now;
  if (w.service_ && lesson.channel && report.seconds) (void)w.service_->report(lesson, report, &now);
}

// --- Showing ----------------------------------------------------------------

void EducationWindow::on_changed(void* self) {
  EducationWindow& w = *static_cast<EducationWindow*>(self);
  if (!w.service_) return;      // (the page view, while the window is being made)
  w.worker_.post({&EducationWindow::run_refresh, &w}, w, true);
}

void EducationWindow::run_refresh(void* self, Control&) {
  // A window that is not open has no lock that would guard what is shown; opening it asks for a refresh.
  EducationWindow& w = *static_cast<EducationWindow*>(self);
  if (!w.window()) return;
  w.refresh();
  if (kernel::running()) kernel::sleep_us(kRefreshPauseUs);      // (what changes meanwhile is shown all at once)
}

void EducationWindow::refresh() {
  EducationStatus now(allocator_);
  if (!service_ || !service_->status(&now)) return;
  if (service_->zoom() != reader_.zoom()) service_->set_zoom(reader_.zoom());      // (it can be changed from in the page too)
  bool courses = false, offers = false, learners = false, classes = false, contents = false, ask_list = false;
  {
    UiGuard lock(this);
    courses = first_ || now.courses_serial != shown_.courses_serial || now.job != shown_.job.view() || now.waiting != shown_.waiting || now.stopped != shown_.stopped;
    offers = first_ || now.offers_serial != shown_.offers_serial;
    learners = first_ || now.learners_serial != shown_.learners_serial;
    classes = learners || now.classes_serial != shown_.classes_serial;
    contents = courses || classes;
    first_ = false;
    shown_ = util::move(now);
    // The list is fetched by itself the first time somebody looks at the page and there is none.
    if (tabs_.selected_page() == kLibrary && network_ && !asked_list_) {
      service_->with_offers([&](ArrayView<const UniquePointer<ChannelOffer>> o) { ask_list = o.empty(); });
      asked_list_ = true;
    }
  }
  if (courses) {      // the course that is open may have a newer version, or be gone
    Id id, topic;
    {
      UiGuard lock(this);
      if (place_) id = place_->id(), topic = place_->node(topic_).id;
    }
    if (!id.empty()) {
      const SharedPointer<Channel> fresh = service_->channel(id);
      UiGuard lock(this);
      if (place_ && place_->id() == id && fresh.get() != place_.get()) {
        const uint32_t at = fresh ? fresh->find(topic) : kNoNode;
        place_ = fresh;
        topic_ = at == kNoNode ? 0 : at;
        ++contents_serial_;
      }
    }
  }
  if (offers) show_languages();
  if (courses || offers) show_courses();
  if (learners) show_learners();
  if (classes) classes_.refresh();
  if (contents) show_contents();
  {
    UiGuard lock(this);
    show_status();
    show_about();
    update_controls();
  }
  if (ask_list) (void)service_->refresh_offers();
}

bool EducationWindow::make_row(const Lesson& lesson, bool full_path, Row* row) {
  const Channel& c = *lesson.channel;
  const Node& n = lesson.node();
  String a(allocator_), b(allocator_);
  row->lesson = lesson;
  row->id = n.id;
  row->folder = n.kind == Kind::Topic;
  const Amount amount = service_->amount(c, lesson.index);
  row->missing = amount.missing;
  row->here = row->folder ? amount.here != 0 : service_->is_here(lesson);
  row->busy = service_->is_waiting(c.id(), n.id);
  if (!row->title.assign(c.title(lesson.index)) || !row->kind.assign(lesson.index == 0 ? StringView("Course") : kind_name(n.kind)) || !row->about.assign(c.text(n.description))) [[unlikely]] return false;
  if (row->title.empty() && !row->title.assign("(no title)")) [[unlikely]] return false;
  bool good = true;
  if (row->folder) {
    if (amount.things == 0) good = row->state.assign("Nothing to show");
    else if (amount.here == 0) good = row->state.assign(row->busy ? "Downloading" : "Not downloaded");
    else good = format_numbers(&row->state, row->busy ? "Downloading, %1 of %2 here" : amount.here < amount.things ? "%1 of %2 here" : "%1 of %2 finished", amount.here < amount.things || row->busy ? amount.here : amount.done, amount.things);
  } else if (!can_show(n.kind) || n.file_count == 0) {
    good = row->state.assign("Cannot be shown here");
  } else if (!row->here) {
    good = row->busy ? row->state.assign("Downloading") : format_size(amount.missing, &a) && format_message(&row->state, "Not here, %1", a);
  } else {
    const Study s = service_->study(lesson);
    good = s.complete ? row->state.assign("Finished") : !s.last ? row->state.assign("New") : format_numbers(&row->state, "%1 % done", s.part / 10);
  }
  if (!good) [[unlikely]] return false;
  // What the box under the list says: what it is, where it is from, how much there is to download.
  const auto sentence = [&](StringView text) { return (row->about.empty() || row->about.append(row->about.view().ends_with('.') ? " " : ". ")) && row->about.append(text); };
  if (full_path && !(format_message(&a, "In the course \"%1\".", c.name()) && sentence(a))) [[unlikely]] return false;
  if (n.kind == Kind::H5p && !can_show(n.kind) && !sentence("H5P activities need H5P's program library, which this build of the system does not have.")) [[unlikely]] return false;
  if (n.seconds && !(format_time(n.seconds, &b) && format_message(&a, "Length: %1.", b) && sentence(a))) [[unlikely]] return false;
  if (row->missing && !(format_size(row->missing, &b) && format_message(&a, row->folder && amount.here ? "Still to download: %1." : "To download: %1.", b) && sentence(a))) [[unlikely]] return false;
  if (amount.cannot_show && row->folder && !(format_numbers(&a, amount.cannot_show == 1 ? "1 thing in it cannot be shown on this system." : "%1 things in it cannot be shown on this system.", amount.cannot_show) && sentence(a))) [[unlikely]] return false;
  const StringView author = c.text(n.author).empty() ? c.author() : c.text(n.author), license = c.text(n.license);
  if (!row->folder && !author.empty() && !(format_message(&a, "By %1.", author) && sentence(a))) [[unlikely]] return false;
  return row->folder || license.empty() || (format_message(&a, "License: %1.", license) && sentence(a));
}

// The lessons and quizzes of teachers.
bool EducationWindow::make_given_rows(Rows* rows) {
  AssignedList given(allocator_);
  if (!service_->assigned(&given)) [[unlikely]] return false;
  for (const UniquePointer<Assigned>& g : given.view()) {
    UniquePointer<Row> row = UniquePointer<Row>::make(allocator_, allocator_);
    if (!row || !row->title.assign(g->title) || !row->kind.assign(g->quiz ? "Quiz" : "Lesson")) [[unlikely]] return false;
    row->id = g->id, row->quiz = g->quiz, row->folder = !g->quiz;
    const bool told = !g->quiz ? format_numbers(&row->state, "%1 of %2 finished", g->done, g->of)
                      : g->over ? format_numbers(&row->state, "%1 of %2 right", g->right, g->of)
                      : g->tried ? format_numbers(&row->state, "%1 of %2 answered", g->done, g->of) : row->state.assign("New");
    const StringView about = !g->quiz ? StringView("A lesson for the class \"%1\". Open it to see what is in it.")
                             : g->over ? StringView("A quiz of the class \"%1\". It is over: open it to see the result.")
                                       : StringView("A quiz for the class \"%1\". Open it to answer its questions. The result is shown when it is handed in.");
    if (!told || !format_message(&row->about, about, g->from) || !rows->push_back(util::move(row))) [[unlikely]] return false;
  }
  return true;
}

bool EducationWindow::make_rows(const SharedPointer<Channel>& channel, uint32_t topic, StringView words, Rows* rows) {
  const auto put = [&](const Lesson& lesson, bool full_path) {
    UniquePointer<Row> row = UniquePointer<Row>::make(allocator_, allocator_);
    return row && make_row(lesson, full_path, row.get()) && rows->push_back(util::move(row));
  };
  List<Lesson> found(allocator_);
  if (!words.empty()) {
    if (!service_->search(words, &found)) [[unlikely]] return false;
    for (const Lesson& l : found)
      if (!put(l, true)) [[unlikely]] return false;
    return true;
  }
  if (channel) {
    const bool teaching = service_->teaching();
    for (uint32_t i = channel->node(topic).child; i != kNoNode; i = channel->node(i).next)
      if ((teaching || !channel->node(i).for_teachers) && !put({channel, i}, false)) [[unlikely]] return false;
    return true;
  }
  // What a teacher gave, all courses, then what was begun.
  if (!make_given_rows(rows)) [[unlikely]] return false;
  CourseService::Channels all(allocator_);
  if (!service_->channels(&all) || !service_->recent(&found)) [[unlikely]] return false;
  for (const SharedPointer<Channel>& c : all.view())
    if (!put({c, 0}, false)) [[unlikely]] return false;
  for (const Lesson& l : found) {
    if (!put(l, true)) [[unlikely]] return false;
    Row& row = *(*rows)[rows->count() - 1];
    String state(allocator_);
    if (!format_message(&state, "Go on: %1", row.state) || !row.state.assign(state)) [[unlikely]] return false;
  }
  return true;
}

void EducationWindow::show_contents() {
  SharedPointer<Channel> channel;
  String words(allocator_), where(allocator_);
  uint32_t topic = 0, serial = 0;
  Id plan;
  {
    UiGuard lock(this);
    channel = place_;
    topic = topic_;
    serial = contents_serial_;
    plan = plan_;
    if (!words.assign(words_)) [[unlikely]] return;
  }
  Rows fresh(allocator_);
  if (!service_) [[unlikely]] return;
  if (!plan.empty() && words.empty()) {
    List<Lesson> lessons(allocator_);
    if (!service_->lessons_of(plan, &where, &lessons)) {      // (it was taken back, or another learner has it)
      UiGuard lock(this);
      if (plan_ == plan) plan_ = Id(), ++contents_serial_, serial = contents_serial_;
      plan = Id();
      where.clear();
    } else {
      for (const Lesson& l : lessons.view()) {
        UniquePointer<Row> row = UniquePointer<Row>::make(allocator_, allocator_);
        if (!row || !make_row(l, true, row.get()) || !fresh.push_back(util::move(row))) [[unlikely]] return;
      }
      if (lessons.empty()) (void)where.append(": the courses it is from are not on this computer.");
    }
  }
  const bool given = !plan.empty() && words.empty();
  if (!given && !make_rows(channel, topic, words, &fresh)) [[unlikely]] return;
  // "Course > Topic > Topic"
  if (given) {
    // (the title of the lesson)
  } else if (!words.empty()) {
    (void)format_message(&where, fresh.empty() ? "No lesson has the words \"%1\" in its title." : "Lessons with \"%1\" in the title:", words);
  } else if (!channel) {
    (void)where.assign(fresh.empty() ? "There is no course on this computer yet. Choose one on the Library page." : "All courses");
  } else {
    List<uint32_t> steps(allocator_);
    for (uint32_t at = topic; at != kNoNode && steps.push_back(at);) at = channel->node(at).parent;
    for (uint64_t i = steps.count(); i-- > 0;) (void)((where.empty() || where.append(" > ")) && where.append(channel->title(steps[i])));
  }

  UiGuard lock(this);
  if (serial != contents_serial_) return;      // (somewhere else by now: that list comes too)
  Id selected = select_;
  select_ = Id();
  if (selected.empty())
    if (const Row* r = chosen()) selected = r->id;
  path_.set_text(where);
  bool same = fresh.count() == rows_.count() && contents_.item_count() == fresh.count();
  for (uint64_t i = 0; same && i < fresh.count(); ++i) same = fresh[i]->id == rows_[i]->id && fresh[i]->title == rows_[i]->title.view();
  if (same) {      // (only how far things are: the list stays where it is)
    for (uint32_t i = 0; i < fresh.count(); ++i)
      if (!(fresh[i]->state == rows_[i]->state.view())) (void)contents_.set_item_text(i, 1, fresh[i]->state);
  } else {
    contents_.clear_items();
  }
  int32_t select = -1;
  rows_.clear();
  for (UniquePointer<Row>& r : fresh) {
    const StringView cells[] = {r->title, r->state, r->kind};
    if (!same && contents_.add_item(cells, 3, r->folder ? ItemIcon::Folder : ItemIcon::File) < 0) [[unlikely]] break;
    if (select < 0 && r->id == selected) select = static_cast<int32_t>(rows_.count());
    if (!rows_.push_back(util::move(r))) [[unlikely]] break;
  }
  if (!same || contents_.selected_item() != select) contents_.select_item(select < 0 && rows_.count() && !same ? 0 : select);
  show_about();
  update_controls();
}

void EducationWindow::show_languages() {
  // The languages the courses are in, by name.
  struct Language {
    explicit Language(allocators::IAllocator& a) : code(a), name(a) {}
    String code, name;
  };
  List<UniquePointer<Language>> all(allocator_);
  const auto put = [&](StringView code) {
    const uint64_t dash = code.find('-');
    code = dash == StringView::npos ? code : code.first(dash);
    if (code.empty()) return;
    for (const UniquePointer<Language>& l : all.view())
      if (l->code == code) return;
    UniquePointer<Language> l = UniquePointer<Language>::make(allocator_, allocator_);
    if (!l || !l->code.assign(code) || !append_language(code, &l->name)) [[unlikely]] return;
    uint64_t at = all.count();
    while (at > 0 && l->name.view() < all[at - 1]->name.view()) --at;
    (void)all.insert(at, util::move(l));
  };
  if (service_)
    service_->with_offers([&](ArrayView<const UniquePointer<ChannelOffer>> offers) {
      for (const UniquePointer<ChannelOffer>& o : offers) put(o->language);
    });
  UiGuard lock(this);
  String before(allocator_);
  const int32_t chosen = language_.selected_index();
  // (at first: the language of this system)
  if (chosen >= 0 && static_cast<uint64_t>(chosen) < language_codes_.count() && language_codes_.count() > 1) (void)before.assign(language_codes_[static_cast<uint64_t>(chosen)]);
  else (void)before.assign("en");
  language_.clear_items();
  language_codes_.clear();
  int32_t select = 0;
  (void)language_.add_item("All languages");
  (void)language_codes_.push_back(String(allocator_));
  for (UniquePointer<Language>& l : all) {
    if (l->code == before.view()) select = static_cast<int32_t>(language_codes_.count());
    if (language_.add_item(l->name) < 0 || !language_codes_.push_back(util::move(l->code))) [[unlikely]] break;
  }
  language_.set_selected_index(select);
}

void EducationWindow::show_courses() {
  Courses fresh(allocator_);
  CourseService::Channels here(allocator_);
  String wanted(allocator_), code(allocator_), number(allocator_);
  {
    UiGuard lock(this);
    const int32_t i = language_.selected_index();
    if (!service_ || !wanted.assign(filter_.text().trimmed()) || (i > 0 && static_cast<uint64_t>(i) < language_codes_.count() && !code.assign(language_codes_[static_cast<uint64_t>(i)]))) return;
  }
  if (!service_->channels(&here)) [[unlikely]] return;
  // First what is here, whatever is looked for in other languages.
  for (const SharedPointer<Channel>& c : here.view()) {
    UniquePointer<Course> row = UniquePointer<Course>::make(allocator_, allocator_);
    if (!wanted.empty() && !contains_folded(c->name(), wanted) && !contains_folded(c->description(), wanted)) continue;
    const Amount a = service_->amount(*c, 0);
    if (!row || !row->name.assign(c->name()) || !row->about.assign(c->description()) || !append_language(c->language(), &row->language) || !format_size(a.bytes, &row->size) || !row->things.append_uint(a.things)) [[unlikely]] return;
    row->id = c->id();
    row->here = true;
    row->missing = a.missing;
    service_->with_offers([&](ArrayView<const UniquePointer<ChannelOffer>> offers) {
      for (const UniquePointer<ChannelOffer>& o : offers)
        if (o->id == c->id()) row->offered = true, row->newer = o->version > c->version();
    });
    row->busy = service_->is_waiting(c->id());
    const bool good = row->busy ? format_numbers(&row->state, "Downloading, %1 of %2 here", a.here, a.things) : a.things == 0 ? row->state.assign("Nothing that can be shown here")
                      : row->newer ? row->state.assign("Newer version available") : a.here == 0 ? row->state.assign("Contents only: open it to choose") : a.here == a.things ? row->state.assign("Complete, works offline")
                      : format_numbers(&row->state, "%1 of %2 lessons here", a.here, a.things);
    if (!good || !fresh.push_back(util::move(row))) [[unlikely]] return;
  }
  service_->with_offers([&](ArrayView<const UniquePointer<ChannelOffer>> offers) {
    for (const UniquePointer<ChannelOffer>& o : offers) {
      bool known = false;
      for (const SharedPointer<Channel>& c : here.view()) known = known || c->id() == o->id;
      const uint64_t dash = o->language.view().find('-');
      const StringView language = dash == StringView::npos ? o->language.view() : o->language.view().first(dash);
      if (known || (!code.empty() && !(code == language) && language != "mul")) continue;
      if (!wanted.empty() && !contains_folded(o->name, wanted) && !contains_folded(o->description, wanted)) continue;
      UniquePointer<Course> row = UniquePointer<Course>::make(allocator_, allocator_);
      if (!row || !row->name.assign(o->name) || !row->about.assign(o->description) || !append_language(o->language, &row->language) || !format_size(o->bytes, &row->size) || !row->things.append_uint(o->things)) [[unlikely]] return;
      row->id = o->id;
      row->offered = true;
      if (!fresh.push_back(util::move(row))) [[unlikely]] return;
    }
  });
  for (UniquePointer<Course>& r : fresh) {      // (with_offers() holds the service's lock)
    if (r->here) continue;
    r->busy = service_->is_waiting(r->id);
    if (r->busy) (void)r->state.assign("Adding");
  }

  UiGuard lock(this);
  Id selected;
  if (const Course* c = chosen_course()) selected = c->id;
  bool same = fresh.count() == course_rows_.count() && courses_.item_count() == fresh.count();
  for (uint64_t i = 0; same && i < fresh.count(); ++i) same = fresh[i]->id == course_rows_[i]->id && fresh[i]->name == course_rows_[i]->name.view() && fresh[i]->size == course_rows_[i]->size.view() && fresh[i]->things == course_rows_[i]->things.view();
  if (same) {
    for (uint32_t i = 0; i < fresh.count(); ++i)
      if (!(fresh[i]->state == course_rows_[i]->state.view())) (void)courses_.set_item_text(i, 4, fresh[i]->state);
  } else {
    courses_.clear_items();
  }
  int32_t select = -1;
  course_rows_.clear();
  for (UniquePointer<Course>& r : fresh) {
    const StringView cells[] = {r->name, r->language, r->size, r->things, r->state};
    if (!same && courses_.add_item(cells, 5, r->here ? ItemIcon::Folder : ItemIcon::File) < 0) [[unlikely]] break;
    if (r->id == selected && !selected.empty()) select = static_cast<int32_t>(course_rows_.count());
    if (!course_rows_.push_back(util::move(r))) [[unlikely]] break;
  }
  if (!same) courses_.select_item(select);
}

void EducationWindow::show_learners() {
  LearnerList all(allocator_);
  if (!service_ || !service_->learners(&all)) return;
  const Id current = service_->learner();
  UiGuard lock(this);
  Id marked;
  if (!chosen_learner(&marked)) marked = current;
  // (nothing is touched that stays as it is: one of the lists may just be open)
  bool same = all.count() == learner_ids_.count();
  for (uint64_t i = 0; same && i < all.count(); ++i) {
    String shown(allocator_);
    same = all[i]->id == learner_ids_[i] && people_.item_text(static_cast<uint32_t>(i), 0, &shown) && shown == all[i]->name.view();
  }
  if (!same) {
    learner_.clear_items();
    people_.clear_items();
    learner_ids_.clear();
    people_ids_.clear();
  }
  for (uint32_t i = 0; i < all.count(); ++i) {
    const LearnerInfo& l = *all[i];
    String done(allocator_), begun(allocator_), time(allocator_), last(allocator_);
    if (!done.append_uint(l.done) || !begun.append_uint(l.begun) || !format_time(l.seconds, &time) || !format_unix_time(l.last, &last)) [[unlikely]] return;
    const StringView cells[] = {l.name, done, begun, time, last};
    if (same) {
      for (uint32_t c = 1; c < 5; ++c) (void)people_.set_item_text(i, c, cells[c]);
    } else if (learner_.add_item(l.name) < 0 || !learner_ids_.push_back(l.id) || people_.add_item(cells, 5, ItemIcon::File) < 0 || !people_ids_.push_back(l.id)) {
      return;
    }
  }
  if (const int32_t i = index_of(learner_ids_.view(), current); learner_.selected_index() != i) learner_.set_selected_index(i);
  if (!same) people_.select_item(index_of(people_ids_.view(), marked));
}

void EducationWindow::show_about() {
  const Row* row = chosen();
  const StringView text = row ? row->about.view() : StringView();
  if (about_.text() != text) about_.set_text(text);
  String line(allocator_);
  if (const Course* c = chosen_course()) {
    (void)line.assign(c->about);
    if (!line.empty()) (void)line.append(line.view().ends_with('.') ? " " : ". ");
    if (!c->here) (void)line.append(c->busy ? "Its table of contents is on its way." : "Add gets its table of contents, which is small. Then choose what to download.");
    else if (c->newer) (void)line.append("Update gets the newer version and fetches again what changed. Your progress stays.");
    else if (c->missing) {
      String size(allocator_), more(allocator_);
      (void)(format_size(c->missing, &size) && format_message(&more, "Download gets everything in it, %1. To get a part, open it and choose a topic or lesson.", size) && line.append(more));
    } else (void)line.append("All of it is on this computer and works without a network.");
  } else {
    (void)line.assign(network_ ? "Choose a course to keep on this computer." : "There is no network here: courses can be imported from a drive made with Kolibri.");
  }
  if (course_about_.text() != line.view()) course_about_.set_text(line);
}

void EducationWindow::show_status() {
  const EducationStatus& s = shown_;
  String text(allocator_), a(allocator_), b(allocator_);
  if (!service_) {
    (void)text.assign("Education needs a disk to keep the courses on.");
  } else if (!note_.empty()) {
    (void)text.assign(note_);
  } else if (tabs_.selected_page() == kLearn && (lesson_.channel || !quiz_.empty()) && look_ == Look::Page && reader_.loading()) {
    (void)text.assign("Opening the lesson...");
  } else if (!s.job.empty()) {
    switch (s.phase) {
      case Phase::Checking: (void)format_message(&text, "%1: checking what is there...", s.job); break;
      case Phase::Copying:
      case Phase::Downloading:
        (void)(format_size(s.done, &a) && format_size(s.total, &b));
        (void)format_message(&text, s.phase == Phase::Copying ? "%1: %2 of %3 copied" : s.total ? "%1: %2 of %3 downloaded" : "%1: %2 downloaded", s.job, a, b);
        if (s.speed && s.total > s.done) {
          const uint64_t seconds = (s.total - s.done) / s.speed, minutes = seconds / 60;
          String more(allocator_);
          b.clear();
          (void)(format_size(s.speed, &a) && b.append_uint(minutes ? minutes : seconds));
          (void)(format_message(&more, minutes ? ", %1 a second, about %2 min left" : ", %1 a second, about %2 s left", a, b) && text.append(more));
        }
        break;
      default: (void)format_message(&text, "%1: asking the server...", s.job); break;
    }
    if (s.waiting) (void)(format_numbers(&b, " (%1 more waiting)", s.waiting) && text.append(b));
  } else if (s.asking) {
    (void)text.assign("Getting the list of courses...");
  } else if (!s.result.empty() && (s.failed || tabs_.selected_page() == kLibrary)) {
    (void)text.assign(s.result);
    if (!s.detail.empty()) (void)(text.append(" (") && text.append(s.detail) && text.push_back(')'));
    if (s.stopped) (void)text.append(" Resume on the Library page goes on with it.");
  } else if (s.stopped) {
    (void)format_numbers(&text, s.waiting == 1 ? "1 download is not finished. Resume on the Library page goes on with it." : "%1 downloads are not finished. Resume on the Library page goes on with them.", s.waiting);
  } else {
    (void)text.assign("Courses on this computer work without a network.");
  }
  if (status_.text() != text.view()) status_.set_text(text);
  const bool counts = !s.job.empty() && s.total;
  progress_.set_visible(counts);
  progress_.set_value(counts ? (s.done >= s.total ? 1000 : s.done / (s.total / 1000 + 1)) : 0);
}

const EducationWindow::Row* EducationWindow::chosen() const {
  const int32_t i = contents_.selected_item();
  return i >= 0 && static_cast<uint64_t>(i) < rows_.count() && contents_.is_selected(static_cast<uint32_t>(i)) ? rows_[static_cast<uint64_t>(i)].get() : nullptr;
}
const EducationWindow::Course* EducationWindow::chosen_course() const {
  const int32_t i = courses_.selected_item();
  return i >= 0 && static_cast<uint64_t>(i) < course_rows_.count() && courses_.is_selected(static_cast<uint32_t>(i)) ? course_rows_[static_cast<uint64_t>(i)].get() : nullptr;
}
bool EducationWindow::chosen_learner(Id* id) const {
  const int32_t i = people_.selected_item();
  if (i < 0 || static_cast<uint64_t>(i) >= people_ids_.count()) return false;
  *id = people_ids_[static_cast<uint64_t>(i)];
  return true;
}

void EducationWindow::update_controls() {
  UiGuard lock(this);
  const bool there = service_.get() != nullptr, reading = tabs_.selected_page() == kLearn;
  const Row* row = chosen();
  const Course* course = chosen_course();
  const bool shown = there && lesson_.channel.get() != nullptr, finished = shown && service_->study(lesson_).complete;
  set(&find_, nullptr, nullptr, there && !search_.text().trimmed().empty());
  set(&clear_, nullptr, nullptr, !words_.empty());
  set(&home_, home_item_, nullptr, there && (place_ || !plan_.empty() || !words_.empty()));
  set(&up_, up_item_, nullptr, there && (place_ || !plan_.empty() || !words_.empty()));
  set(&open_, open_item_, list_open_item_, row && (row->folder || row->quiz || row->here));
  const PlanInfo* plan = classes_.plan();
  set(nullptr, plan_item_, list_plan_item_, there && reading && row && row->lesson.channel && plan);
  set(nullptr, give_item_, nullptr, there && classes_.can_give());
  set(nullptr, plan_drop_item_, nullptr, there && plan);
  set(nullptr, report_item_, nullptr, there && file_dialog_ && classes_.can_save());
  String add_to(allocator_);
  if (plan ? format_message(&add_to, "Add to \"%1\"", plan->title) : add_to.assign("Add to Lesson or Quiz")) {
    if (plan_item_ && !(plan_item_->text == add_to.view())) (void)plan_item_->text.assign(add_to);
    if (list_plan_item_ && !(list_plan_item_->text == add_to.view())) (void)list_plan_item_->text.assign(add_to);
  }
  if (give_item_ && !(give_item_->text == classes_.give_text())) (void)give_item_->text.assign(classes_.give_text());
  set(&next_, next_item_, nullptr, shown);
  set(&finish_, finish_item_, nullptr, shown);
  const StringView finish = finished ? StringView("Start Over") : StringView("Finished");
  if (finish_.text() != finish) {
    finish_.set_text(finish);
    if (finish_item_) (void)finish_item_->text.assign(finish);
    if (learn_page_.bounds().width) learn_page_.layout();
  }
  set(&download_, download_item_, list_download_item_, there && network_ && row && row->missing && !row->busy);
  set(&delete_, delete_item_, list_delete_item_, there && row && row->here && !row->busy);
  set(nullptr, zoom_in_item_, zoom_out_item_, reading);
  set(&browse_, browse_item_, list_browse_item_, course && course->here);
  set(&add_, add_item_, list_add_item_, there && network_ && course && !course->busy && (!course->here || course->newer));
  const StringView add = course && course->here ? StringView("Update") : StringView("Add");
  if (add_.text() != add) {
    add_.set_text(add);
    if (add_item_) (void)add_item_->text.assign(course && course->here ? "Update Course" : "Add Course");
    if (list_add_item_) (void)list_add_item_->text.assign(add);
    if (library_page_.bounds().width) library_page_.layout();
  }
  set(&course_, course_item_, list_course_item_, there && network_ && course && course->here && course->missing && !course->busy);
  set(&drop_, drop_item_, list_drop_item_, there && course && course->here && !course->busy);
  set(&import_, import_item_, nullptr, there && file_dialog_);
  set(&stop_, stop_item_, nullptr, there && (!shown_.job.empty() || shown_.stopped));
  set(&resume_, resume_item_, nullptr, there && network_ && shown_.stopped);
  set(nullptr, refresh_item_, nullptr, there && network_ && !shown_.asking);
  Id marked;
  const bool named = !name_.text().trimmed().empty(), person = there && chosen_learner(&marked);
  set(&add_learner_, nullptr, nullptr, there && named);
  set(&rename_, nullptr, nullptr, person && named);
  set(&choose_, nullptr, nullptr, person && !(marked == service_->learner()));
  set(&remove_, nullptr, nullptr, person && people_ids_.count() > 1);
}

// --- Commands: Learn --------------------------------------------------------

void EducationWindow::go_to(const SharedPointer<Channel>& channel, uint32_t topic, const Id& select, const Id& plan) {
  {
    UiGuard lock(this);
    place_ = channel;
    topic_ = topic;
    plan_ = plan;
    words_.clear();
    select_ = select;
    ++contents_serial_;
    contents_.clear_items();
    rows_.clear();
    tabs_.select_page(kLearn);
  }
  show_contents();
}

bool EducationWindow::go_home() {
  if (!service_) return false;
  Id from;
  {
    UiGuard lock(this);
    from = place_ ? place_->node(0).id : plan_;
    (void)search_.set_text({});
  }
  go_to({}, 0, from);
  return true;
}

bool EducationWindow::go_up() {
  SharedPointer<Channel> channel;
  uint32_t topic = 0;
  bool searching = false, given = false;
  {
    UiGuard lock(this);
    channel = place_;
    topic = topic_;
    searching = !words_.empty();
    given = !plan_.empty();
  }
  if (!service_) return false;
  if (searching) return clear_search(), true;
  if (!channel) return given && go_home();
  const uint32_t above = channel->node(topic).parent;
  if (above == kNoNode) return go_home();
  go_to(channel, above, channel->node(topic).id);
  return true;
}

bool EducationWindow::open_selected() {
  Lesson lesson;
  Id given;
  bool folder = false, here = false, quiz = false;
  {
    UiGuard lock(this);
    const Row* row = chosen();
    if (!service_ || !row) return false;
    lesson = row->lesson;
    folder = row->folder;
    here = row->here;
    quiz = row->quiz;
    if (!lesson.channel) given = row->id;
  }
  if (quiz) return open_quiz(given);
  if (!given.empty()) return go_to({}, 0, Id(), given), true;
  if (folder) {
    go_to(lesson.channel, lesson.index, Id());
    return true;
  }
  return here ? open_lesson(lesson) : download_selected();
}

bool EducationWindow::open_next() {
  Lesson lesson;
  Id plan;
  {
    UiGuard lock(this);
    if (!service_ || !lesson_.channel) return false;
    lesson = lesson_;
    plan = plan_;
  }
  // In a lesson of a teacher's: what comes next in it.
  String title(allocator_);
  List<Lesson> given(allocator_);
  if (!plan.empty() && service_->lessons_of(plan, &title, &given)) {
    bool behind = false, in = false;
    for (const Lesson& l : given.view()) {
      if (behind && service_->is_here(l)) {
        go_to({}, 0, l.node().id, plan);
        return open_lesson(l);
      }
      const bool it = l.node().id == lesson.node().id;
      behind = behind || it, in = in || it;
    }
    if (in) {
      tell(NoticeKind::Information, "This was the last thing in the lesson of your class.");
      return false;
    }
  }
  const bool teaching = service_->teaching();
  for (uint32_t i = lesson.index + 1; i < lesson.channel->nodes().size(); ++i) {
    const Node& n = lesson.channel->node(i);
    if (!can_show(n.kind) || (n.for_teachers && !teaching) || !service_->is_here({lesson.channel, i})) continue;
    go_to(lesson.channel, n.parent, n.id);
    return open_lesson({lesson.channel, i});
  }
  tell(NoticeKind::Information, "This was the last lesson of the course that is on this computer.");
  return false;
}

bool EducationWindow::search() {
  {
    UiGuard lock(this);
    const StringView text = search_.text().trimmed();
    if (!service_ || text.empty() || !words_.assign(text)) return false;
    ++contents_serial_;
    contents_.clear_items();
    rows_.clear();
    tabs_.select_page(kLearn);
  }
  show_contents();
  return true;
}

void EducationWindow::clear_search() {
  {
    UiGuard lock(this);
    (void)search_.set_text({});
    if (words_.empty()) return;
    words_.clear();
    ++contents_serial_;
    contents_.clear_items();
    rows_.clear();
    if (window()) window()->set_focus(&search_);      // (the button that was pressed is disabled now)
  }
  show_contents();
}

bool EducationWindow::start_download(const Lesson& what, uint64_t bytes) {
  if (bytes < kAskBytes) return service_->download(*what.channel, what.index);
  String line(allocator_), more(allocator_), size(allocator_);
  (void)(format_message(&line, "Download everything in \"%1\"?", what.title()) && format_size(bytes, &size) && format_message(&more, "That is %1. It goes on later if it is stopped. Smaller parts can be downloaded by opening it.", size));
  UiGuard lock(this);
  asked_ = what;
  ask(Question::Download, line, more, "Download");
  return true;
}

bool EducationWindow::download_selected() {
  Lesson lesson;
  uint64_t bytes = 0;
  {
    UiGuard lock(this);
    const Row* row = chosen();
    if (!service_ || !network_ || !row || !row->missing || row->busy) return false;
    lesson = row->lesson;
    bytes = row->missing;
  }
  return start_download(lesson, bytes);
}

bool EducationWindow::ask_delete_selected() {
  UiGuard lock(this);
  const Row* row = chosen();
  if (!service_ || !row || !row->here || ask_.showing()) return false;
  asked_ = row->lesson;
  String line(allocator_);
  (void)format_message(&line, row->folder ? "Delete the lessons of \"%1\" from this computer?" : "Delete the files of \"%1\" from this computer?", row->title);
  ask(Question::DeleteFiles, line, "What other lessons use too stays. Progress stays, and they can be downloaded again.", "Delete");
  return true;
}

bool EducationWindow::finish_lesson() {
  Lesson lesson;
  {
    UiGuard lock(this);
    if (!service_ || !lesson_.channel) return false;
    lesson = lesson_;
  }
  const bool over = service_->study(lesson).complete;
  const bool good = over ? service_->forget(lesson) : service_->finish(lesson);
  if (!good) tell(NoticeKind::Error, "The progress could not be saved. Check the free space on the disk, then try again.");
  if (over) (void)open_lesson(lesson);      // (from the start)
  return good;
}

bool EducationWindow::add_to_plan() {
  Lesson lesson;
  {
    UiGuard lock(this);
    const Row* row = chosen();
    if (!service_ || !row || !row->lesson.channel || !classes_.plan()) return false;
    lesson = row->lesson;
  }
  String said(allocator_);
  const bool added = classes_.add(lesson, &said);
  UiGuard lock(this);
  if (!said.empty()) (void)note_.assign(said);
  show_status();
  return added;
}

void EducationWindow::classes_changed() { update_controls(); }

void EducationWindow::ask_where_to_save(StringView name) {
  static constexpr FileDialog::Filter kFilters[] = {{"Tables (*.csv)", "csv"}};
  String path(allocator_);
  if (file_dialog_ && manager() && path.assign(filesystem::layout::kDocuments) && path.push_back('/') && path.append(name))
    (void)file_dialog_->show(*manager(), FileDialog::Mode::Save, "Save Report", kFilters, 1, path, {&EducationWindow::on_report_chosen, this});
}

void EducationWindow::on_report_chosen(void* self, Control&) {
  EducationWindow& w = *static_cast<EducationWindow*>(self);
  if (w.file_dialog_->accepted()) (void)w.classes_.write_report(w.file_dialog_->selected_path());
}

void EducationWindow::content_selected() {
  UiGuard lock(this);
  note_.clear();
  show_status();
  show_about();
  update_controls();
}

void EducationWindow::learner_picked() {
  Id id;
  Lesson lesson;
  bool quiz = false;
  {
    UiGuard lock(this);
    quiz = !quiz_.empty();
    const int32_t i = learner_.selected_index();
    if (!service_ || i < 0 || static_cast<uint64_t>(i) >= learner_ids_.count()) return;
    id = learner_ids_[static_cast<uint64_t>(i)];
    lesson = lesson_;
  }
  if (id == service_->learner() || !service_->choose_learner(id)) return;
  if (lesson.channel) (void)open_lesson(lesson);      // (with the progress of this one)
  else if (quiz) leave_lesson();
}

// --- Commands: Library ------------------------------------------------------

bool EducationWindow::add_selected() {
  Id id;
  String name(allocator_);
  {
    UiGuard lock(this);
    const Course* c = chosen_course();
    if (!service_ || !network_ || !c || !name.assign(c->name)) return false;
    id = c->id;
  }
  return service_->add_channel(id, name);
}

bool EducationWindow::download_course() {
  Lesson lesson;
  uint64_t bytes = 0;
  {
    UiGuard lock(this);
    const Course* c = chosen_course();
    if (!service_ || !network_ || !c || !c->here || !c->missing) return false;
    lesson.channel = service_->channel(c->id);
    bytes = c->missing;
  }
  return lesson.channel && start_download(lesson, bytes);
}

bool EducationWindow::browse_course() {
  SharedPointer<Channel> channel;
  {
    UiGuard lock(this);
    const Course* c = chosen_course();
    if (!service_ || !c || !c->here) return false;
    channel = service_->channel(c->id);
  }
  if (!channel) return false;
  go_to(channel, 0, Id());
  UiGuard lock(this);
  if (window()) window()->set_focus(&contents_);
  return true;
}

bool EducationWindow::ask_delete_course() {
  UiGuard lock(this);
  const Course* c = chosen_course();
  if (!service_ || !c || !c->here || ask_.showing()) return false;
  asked_id_ = c->id;
  String line(allocator_);
  (void)format_message(&line, "Delete the course \"%1\" from this computer?", c->name);
  ask(Question::DeleteCourse, line, "Progress stays. To use the course again, it must be downloaded or imported again.", "Delete");
  return true;
}

bool EducationWindow::import_folder() {
  static constexpr FileDialog::Filter kFilters[] = {{"Courses of Kolibri (*.sqlite3)", "sqlite3"}};
  return service_ && file_dialog_ && manager() &&
         file_dialog_->show(*manager(), FileDialog::Mode::Open, "Import: Choose a File in KOLIBRI_DATA/content/databases", kFilters, 1, StringView(), {&EducationWindow::on_import_chosen, this});
}

void EducationWindow::on_import_chosen(void* self, Control&) {
  EducationWindow& w = *static_cast<EducationWindow*>(self);
  if (!w.file_dialog_->accepted() || !w.service_) return;
  // ".../content/databases/<course>.sqlite3": all courses beside it are taken.
  StringView path = w.file_dialog_->selected_path();
  for (uint32_t i = 0; i < 2; ++i) path = path.first(path.rfind('/') == StringView::npos ? 0 : path.rfind('/'));
  if (path.empty() || !w.service_->import_folder(path)) w.tell(NoticeKind::Error, "This is not a folder that Kolibri wrote. Choose a file in the folder KOLIBRI_DATA/content/databases.");
}

bool EducationWindow::refresh_list() { return service_ && network_ && service_->refresh_offers(); }
void EducationWindow::stop_download() {
  if (service_) service_->cancel();
}
bool EducationWindow::resume_download() { return service_ && service_->resume(); }

void EducationWindow::filter_changed() {
  if (!service_) return;
  show_courses();
  UiGuard lock(this);
  show_about();
  update_controls();
}
void EducationWindow::course_selected() {
  UiGuard lock(this);
  show_about();
  update_controls();
}
void EducationWindow::course_activated() {
  if (browse_.enabled()) (void)browse_course();
  else if (add_.enabled()) (void)add_selected();
}

// --- Commands: Learners -----------------------------------------------------

bool EducationWindow::add_learner() {
  String name(allocator_);
  Id id;
  if (!service_ || !name.assign(name_.text().trimmed()) || name.empty()) return false;
  if (!service_->add_learner(name, &id)) {
    tell(NoticeKind::Error, "The learner could not be saved. Check the free space on the disk, then try again.");
    return false;
  }
  leave_lesson();      // (it shows the progress of another one)
  UiGuard lock(this);
  (void)name_.set_text({});
  update_controls();
  return true;
}

bool EducationWindow::rename_learner() {
  Id id;
  String name(allocator_);
  {
    UiGuard lock(this);
    if (!service_ || !chosen_learner(&id) || !name.assign(name_.text().trimmed()) || name.empty()) return false;
  }
  if (!service_->rename_learner(id, name)) {
    tell(NoticeKind::Error, "The name could not be saved. Check the free space on the disk, then try again.");
    return false;
  }
  return true;
}

bool EducationWindow::choose_learner() {
  Id id;
  bool open = false;
  {
    UiGuard lock(this);
    if (!service_ || !chosen_learner(&id)) return false;
    open = lesson_.channel || !quiz_.empty();
  }
  if (id == service_->learner() || !service_->choose_learner(id)) return false;
  if (open) leave_lesson();      // (it shows the progress of another one)
  refresh();
  return true;
}

bool EducationWindow::ask_delete_learner() {
  UiGuard lock(this);
  String name(allocator_), line(allocator_);
  if (!service_ || people_ids_.count() < 2 || !chosen_learner(&asked_id_) || ask_.showing() || !people_.item_text(static_cast<uint32_t>(people_.selected_item()), 0, &name)) return false;
  (void)format_message(&line, "Delete the learner \"%1\"?", name);
  ask(Question::DeleteLearner, line, "All progress of this learner is deleted for good.", "Delete");
  return true;
}

void EducationWindow::learner_selected() {
  UiGuard lock(this);
  String name(allocator_);
  const int32_t i = people_.selected_item();
  if (i >= 0 && people_.item_text(static_cast<uint32_t>(i), 0, &name)) (void)name_.set_text(name);
  update_controls();
}

// --- Other handlers ---------------------------------------------------------

void EducationWindow::ask(Question question, StringView line, StringView more, StringView accept) {
  if (!manager() || ask_.showing()) return;
  question_ = question;
  ask_.set_texts(kTitle, line, more, accept, "Cancel");
  ask_.set_default_choice(question == Question::Download || question == Question::Web ? MessageDialog::Choice::Accept : MessageDialog::Choice::Decline);
  (void)ask_.show(*manager());
}

void EducationWindow::tell(NoticeKind kind, StringView text) { (void)NoticeDialog::post(notices_, manager(), kind, text, kTitle); }

void EducationWindow::on_answer(void* self, Control&) {
  EducationWindow& w = *static_cast<EducationWindow*>(self);
  const Question question = w.question_;
  w.question_ = Question::None;
  const Lesson what = w.asked_;
  w.asked_ = Lesson();
  if (!w.ask_.accepted() || !w.service_) return;
  bool good = true;
  const StringView busy = "Not everything could be deleted: something is still in use. Stop the download or close the lesson, then try again.";
  Lesson shown;
  bool quiz = false;
  {
    UiGuard lock(&w);
    shown = w.lesson_;
    quiz = !w.quiz_.empty();
  }
  switch (question) {
    case Question::Download: (void)w.service_->download(*what.channel, what.index); break;
    case Question::DeleteFiles:
      if (shown.channel || quiz) w.leave_lesson();
      good = w.service_->remove(*what.channel, what.index);
      break;
    case Question::DeleteCourse:
      if (quiz || (shown.channel && shown.channel->id() == w.asked_id_)) w.leave_lesson();
      good = w.service_->remove_channel(w.asked_id_);
      break;
    case Question::DeleteLearner:
      if ((shown.channel || quiz) && w.asked_id_ == w.service_->learner()) w.leave_lesson();
      if (!w.service_->remove_learner(w.asked_id_)) w.tell(NoticeKind::Error, "The learner could not be deleted.");
      break;
    case Question::DeleteInClass:
      if (quiz) w.leave_lesson();
      w.classes_.delete_asked();
      break;
    case Question::Web: w.fire(w.open_web_handler_); break;
    case Question::None: break;
  }
  if (!good) w.tell(NoticeKind::Warning, busy);
}

void EducationWindow::delete_chosen() {
  if (contents_.focused()) (void)ask_delete_selected();
  else if (courses_.focused()) (void)ask_delete_course();
  else if (people_.focused()) (void)ask_delete_learner();
  else (void)classes_.delete_focused();
}

void EducationWindow::find() {
  UiGuard lock(this);
  if (!window()) return;
  const bool library = tabs_.selected_page() == kLibrary;
  if (!library) tabs_.select_page(kLearn);
  TextBox& box = library ? filter_ : static_cast<TextBox&>(search_);
  window()->set_focus(&box);
  box.select_all();
}

void EducationWindow::zoom_by(int32_t direction) {
  if (look_ == Look::Pdf) direction ? document_.zoom_step(direction) : document_.set_zoom(100);
  else if (direction) reader_.zoom_step(direction > 0);
  else reader_.set_zoom(100);
}
void EducationWindow::zoom_in() { zoom_by(1); }
void EducationWindow::zoom_out() { zoom_by(-1); }
void EducationWindow::zoom_reset() { zoom_by(0); }

void EducationWindow::toggle_small() {
  if (!service_) return;
  service_->set_small_videos(!service_->small_videos());
  if (small_item_) small_item_->set_checked(service_->small_videos());
}
void EducationWindow::toggle_teaching() {
  if (!service_) return;
  service_->set_teaching(!service_->teaching());
  if (teaching_item_) teaching_item_->set_checked(service_->teaching());
}

void EducationWindow::show_help() {
  leave_lesson();      // (the page before the first one says how it works)
  tabs_.select_page(kLearn);
  refresh();
}
void EducationWindow::show_about_box() {
  tell(NoticeKind::Information, "Education shows the courses of Kolibri's content library, which Learning Equality (learningequality.org) puts together from free sources. Each lesson says who made it and what its license is.");
}

// --- Keys, focus and files --------------------------------------------------

bool EducationWindow::EnterBox::on_key(const KeyArgs& args) {
  if (args.usage == hardware::key::kEnter || args.usage == hardware::key::kKeypadEnter) {
    if (!text().trimmed().empty()) fire(enter_);
    return true;
  }
  const bool alt = args.modifiers & (hardware::modifier::kLeftAlt | hardware::modifier::kRightAlt);
  if (alt && args.usage == kHomeKey) return false;      // (All Courses)
  return TextBox::on_key(args);
}

bool EducationWindow::on_key(const KeyArgs& args) {
  using namespace hardware;
  using W = EducationWindow;
  const bool alt = args.modifiers & (modifier::kLeftAlt | modifier::kRightAlt), control = args.modifiers & modifier::kControl, reading = tabs_.selected_page() == kLearn;
  if (control && !alt) {
    const auto is = [&](char letter) { return args.usage == key::kA + (letter - 'a'); };
    if (is('f')) return fire({&call<&W::find>, this}), true;
    if (is('o') && import_.enabled()) return fire({&call<&W::import_folder>, this}), true;
    if (is('n') && reading && next_.enabled()) return fire({&call<&W::open_next>, this}), true;
    if (is('l') && plan_item_ && plan_item_->enabled()) return fire({&call<&W::add_to_plan>, this}), true;
    if (is('d') && reading && finish_.enabled()) return fire({&call<&W::finish_lesson>, this}), true;
  }
  if (alt && !control && reading) {
    if (args.usage == key::kUp && up_.enabled()) return fire({&call<&W::go_up>, this}), true;
    if (args.usage == kHomeKey && home_.enabled()) return fire({&call<&W::go_home>, this}), true;
  }
  if (reading && look_ != Look::Pdf && reader_.view_key(args)) return true;
  if (reading && look_ == Look::Pdf && control && !alt) {
    if (args.usage == 0x2E || args.usage == 0x57) return zoom_by(1), true;      // = and +, and the keypad's +
    if (args.usage == 0x2D || args.usage == 0x56) return zoom_by(-1), true;
    if (args.usage == 0x27 || args.usage == 0x62) return zoom_by(0), true;
  }
  if (!alt && !control) {
    if (args.usage == key::kDelete && (contents_.focused() || courses_.focused() || people_.focused() || classes_.plans().focused() || classes_.report().focused())) return fire({&call<&W::delete_chosen>, this}), true;
    if (args.usage == key::kBackspace && contents_.focused() && up_.enabled()) return fire({&call<&W::go_up>, this}), true;
    if (args.usage == key::kF1) return fire({&call<&W::show_help>, this}), true;
    if (args.usage == key::kF1 + 4 && refresh_item_ && refresh_item_->enabled()) return fire({&call<&W::refresh_list>, this}), true;
    // F6: the search box, the list, the lesson
    if (args.usage == key::kF1 + 5 && window() && reading) {
      Control* const lesson = look_ == Look::Pdf ? static_cast<Control*>(&document_) : &reader_.page();
      window()->set_focus(search_.focused() ? static_cast<Control*>(&contents_) : contents_.focused() ? lesson : static_cast<Control*>(&search_));
      return true;
    }
  }
  return Frame::on_key(args);
}

Control* EducationWindow::initial_focus() {
  const int32_t page = tabs_.selected_page();
  return page == kLibrary ? &courses_ : page == kLearners ? &people_ : page == kClasses ? classes_.initial_focus() : &contents_;
}

// The lesson goes, and the sounds and scripts it runs with it.
void EducationWindow::window_closed(Window*) { leave_lesson(); }

bool EducationWindow::accepts_drop(StringView text, int32_t, int32_t, const Control*) const {
  StringView line;
  return service_ && text.next_token('\n', &line) && line.starts_with('/');
}
void EducationWindow::on_drop(StringView text, int32_t, int32_t, const Control*) {
  StringView line;
  while (service_ && text.next_token('\n', &line))
    if (line.starts_with('/')) (void)service_->import_folder(line);
}

// --- Layout -----------------------------------------------------------------

void EducationWindow::layout() {
  Frame::layout();
  const Rect2D area = client_rect();
  const int32_t width = static_cast<int32_t>(area.width), height = static_cast<int32_t>(area.height);
  place(menu_, rect(area.x, area.y, width, kMenuBar));
  menu_.layout();
  place(status_, rect(area.x, area.y + height - kLabel, width, kLabel));
  place(tabs_, rect(area.x, area.y + kMenuBar + kGap, width, height - kMenuBar - kLabel - 2 * kGap));
  const Rect2D inside = tabs_.page_rect();
  PagePanel* const pages[] = {&learn_page_, &library_page_, &learners_page_};
  place(classes_, inside);
  if (classes_.visible()) classes_.layout();
  for (PagePanel* p : pages) {
    place(*p, inside);
    if (p->visible()) p->layout();
  }
}

void EducationWindow::arrange_learn(const Rect2D& all) {
  const int32_t left = all.x + kGap, right = all.x + static_cast<int32_t>(all.width) - kGap, bottom = all.y + static_cast<int32_t>(all.height) - kGap;
  int32_t y = all.y + kGap, x = right;
  Button* const beside[] = {&clear_, &find_};
  for (Button* b : beside) {      // (from the right)
    const int32_t w = width_of(*b);
    x -= w;
    place(*b, rect(x, y, w, kRowHeight));
    x -= kGap;
  }
  const int32_t label = Painter::text_width(learner_label_.text()) + kGap, in = Painter::text_width(search_label_.text()) + kGap;
  const int32_t room = x - left - label - in - kGap, choice = room * 2 / 5;
  place(learner_label_, rect(left, y, label, kRowHeight));
  place(learner_, rect(left + label, y, choice, kRowHeight));
  place(search_label_, rect(left + label + choice + kGap, y, in, kRowHeight));
  place(search_, rect(left + label + choice + kGap + in, y, room - choice, kRowHeight));
  y += kRowHeight + kGap;
  x = left;
  Button* const below[] = {&home_, &up_, &open_, &next_, &finish_, &download_, &delete_};
  for (Button* b : below) {
    const int32_t w = width_of(*b);
    place(*b, rect(x, y, w, kRowHeight));
    x += w + kGap;
  }
  y += kRowHeight + kGap;
  place(path_, rect(left, y, right - left, kLabel));
  y += kLabel + kGap;
  const int32_t most = (right - left) / 2, side = most < kListWidth ? most : kListWidth, lines = Paragraph::height_of(kAboutLines);
  place(contents_, rect(left, y, side, bottom - y - lines - kGap));
  contents_.layout();
  place(about_, rect(left, bottom - lines, side, lines));
  const Rect2D lesson = rect(left + side + kGap, y, right - left - side - kGap, bottom - y);
  place(reader_, lesson);
  reader_.layout();
  place(document_, lesson);
  document_.layout();
}

void EducationWindow::arrange_library(const Rect2D& all) {
  const int32_t left = all.x + kGap, top = all.y + kGap, width = static_cast<int32_t>(all.width) - 2 * kGap, bottom = all.y + static_cast<int32_t>(all.height) - kGap;
  const int32_t label = Painter::text_width(filter_label_.text()) + kGap, in = Painter::text_width(language_label_.text()) + kGap, room = width - label - in - kGap, choice = room * 2 / 5;
  place(filter_label_, rect(left, top, label, kRowHeight));
  place(filter_, rect(left + label, top, room - choice, kRowHeight));
  place(language_label_, rect(left + width - choice - in, top, in, kRowHeight));
  place(language_, rect(left + width - choice, top, choice, kRowHeight));
  int32_t x = left, y = bottom - kRowHeight;
  Button* const below[] = {&browse_, &add_, &course_, &drop_, &import_, &stop_, &resume_};
  for (Button* b : below) {
    const int32_t w = width_of(*b);
    place(*b, rect(x, y, w, kRowHeight));
    x += w + kGap;
  }
  place(progress_, rect(x, y, left + width - x, kRowHeight));
  const int32_t lines = Paragraph::height_of(kDetailLines);
  y -= kGap + lines;
  place(course_about_, rect(left, y, width, lines));
  place(courses_, rect(left, top + kRowHeight + kGap, width, y - top - kRowHeight - 2 * kGap));
  courses_.layout();
}

void EducationWindow::arrange_learners(const Rect2D& all) {
  const int32_t left = all.x + kGap, top = all.y + kGap, width = static_cast<int32_t>(all.width) - 2 * kGap;
  int32_t y = all.y + static_cast<int32_t>(all.height) - kGap - kRowHeight, x = left;
  const int32_t label = Painter::text_width(name_label_.text()) + kGap, name = 260;
  place(name_label_, rect(x, y, label, kRowHeight));
  place(name_, rect(x + label, y, name, kRowHeight));
  x += label + name + kGap;
  Button* const naming[] = {&add_learner_, &rename_};
  for (Button* b : naming) {
    const int32_t w = width_of(*b);
    place(*b, rect(x, y, w, kRowHeight));
    x += w + kGap;
  }
  y -= kRowHeight + kGap;
  x = left;
  Button* const about_one[] = {&choose_, &remove_};
  for (Button* b : about_one) {
    const int32_t w = width_of(*b);
    place(*b, rect(x, y, w, kRowHeight));
    x += w + kGap;
  }
  const int32_t lines = Paragraph::height_of(2);
  y -= lines + kGap;
  place(people_about_, rect(left, y, width, lines));
  place(people_, rect(left, top, width, y - top - kGap));
  people_.layout();
}

}  // namespace desktop
