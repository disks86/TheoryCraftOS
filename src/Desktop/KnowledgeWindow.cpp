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

#include "Desktop/KnowledgeWindow.hpp"
#include "Desktop/Format.hpp"
#include "FileSystem/SystemLayout.hpp"
#include "Gui/Window.hpp"
#include "Gui/Windows/WindowManager.hpp"
#include "Hardware/Keyboard/KeyCodes.hpp"
#include "Kernel/Clipboard.hpp"
#include "Kernel/Thread.hpp"
#include "Utility/Move.hpp"

namespace desktop {

using namespace gui;
using knowledge::BookOffer;
using knowledge::KnowledgeRecord;
using knowledge::KnowledgeService;
using knowledge::PageKind;
using knowledge::Tier;
using Phase = knowledge::Phase;

namespace {

constexpr int32_t kGap = 6, kRow = Painter::kControlHeight, kLabel = 20, kMenuBar = 22, kListWidth = 270, kExcerptLines = 5, kDetailLines = 3;
constexpr uint32_t kRefreshPauseUs = 100000;      // between two looks at the service while it is busy
constexpr uint64_t kMaxCopiedText = 4u << 20;
constexpr uint8_t kHomeKey = 0x4A;
// What a question has room for.
StringView shortened(StringView address) { return address.first(address.size() < 70 ? address.size() : 70); }

constexpr StringView kBlank =
    "<!DOCTYPE html><html><head><title></title></head><body><h1>Knowledge Base</h1>"
    "<p>Reads libraries that are kept on this computer. They work without a network.</p>"
    "<h2>To read</h2><ul><li>Choose a library in the list above the page to see its first page.</li>"
    "<li>Or type what you want to know in the Search box and press Enter. Choose a page in the list at the left.</li></ul>"
    "<p>Words in quotation marks are found as they stand: \"running water\". To find words on the page you are reading, press F3. Ctrl+Plus and Ctrl+Minus make the page larger and smaller.</p>"
    "<h2>To get a library</h2><ol><li>Choose the Library page.</li><li>Choose a library in the list, then choose Download. "
    "Download Set gets everything a subject needs at once.</li></ol>"
    "<p>Medical libraries are works of reference. They do not take the place of a doctor. In an emergency, call for help first.</p></body></html>";

Rect2D rect(int32_t x, int32_t y, int32_t width, int32_t height) { return {x, y, static_cast<uint32_t>(width > 0 ? width : 0), static_cast<uint32_t>(height > 0 ? height : 0)}; }
int32_t width_of(const Button& b) { return Button::standard_size_for(b.text()).width; }
KnowledgeWindow& window_of(void* self) { return *static_cast<KnowledgeWindow*>(self); }

bool contains_folded(StringView text, StringView wanted) {
  if (wanted.size() > text.size()) return false;
  for (uint64_t i = 0; i + wanted.size() <= text.size(); ++i)
    if (text.substr(i, wanted.size()).equals_ignore_case(wanted)) return true;
  return false;
}

StringView last_part(StringView path) {
  const uint64_t slash = path.rfind('/');
  return slash == StringView::npos ? path : path.without_prefix(slash + 1);
}

const BookOffer* find_offer(ArrayView<const UniquePointer<BookOffer>> offers, StringView id) {
  if (id.empty()) return nullptr;
  for (const UniquePointer<BookOffer>& o : offers)
    if (o->id == id) return o.get();
  return nullptr;
}

}  // namespace

KnowledgeWindow::KnowledgeWindow(allocators::IAllocator& allocator)
    : Frame(allocator), allocator_(allocator), menu_(allocator), tabs_(allocator), read_page_(allocator, *this, &KnowledgeWindow::arrange_read), library_page_(allocator, *this, &KnowledgeWindow::arrange_library),
      status_(allocator), search_label_(allocator), choice_label_(allocator), find_(allocator), clear_(allocator), search_(allocator, find_, {&KnowledgeWindow::on_search, this}), choice_(allocator), back_(allocator),
      forward_(allocator), start_(allocator), random_(allocator), bookmark_(allocator), bookmarks_(allocator), results_(allocator), results_menu_(allocator), page_menu_(allocator), excerpt_(allocator), reader_(allocator),
      filter_label_(allocator), kiwix_(allocator), filter_(allocator, kiwix_, {&KnowledgeWindow::on_kiwix, this}), list_(allocator), list_menu_(allocator), details_(allocator), open_(allocator), download_(allocator),
      set_(allocator), delete_(allocator), import_(allocator), stop_(allocator), progress_(allocator), ask_(allocator), asked_(allocator), asked_group_(allocator), leaving_file_(allocator), leaving_address_(allocator),
      saving_address_(allocator), shown_(allocator), rows_(allocator), choices_(allocator), listings_(allocator), kiwix_words_(allocator), chosen_file_(allocator), marked_address_(allocator), worker_(allocator) {
  set_title("Knowledge Base");
  set_bounds({70, 30, 920, 640});
  set_padding(Insets::all(6));
  set_minimize_enabled(true);

  if (Menu* file = menu_.add_menu("File")) {
    import_item_ = file->add_item("Import File...", {&KnowledgeWindow::on_import, this}, "Ctrl+O");
    file->add_separator();
    file->add_item("Exit", {&KnowledgeWindow::on_exit, this});
  }
  if (Menu* edit = menu_.add_menu("Edit")) {
    copy_selection_item_ = edit->add_item("Copy", {&KnowledgeWindow::on_copy, this}, "Ctrl+C");
    copy_item_ = edit->add_item("Copy Text of Page", {&KnowledgeWindow::on_copy_text, this});
    edit->add_separator();
    edit->add_item("Find in Libraries", {&KnowledgeWindow::on_find, this}, "Ctrl+F");
    clear_item_ = edit->add_item("Clear Search", {&KnowledgeWindow::on_clear, this});
    find_on_page_item_ = edit->add_item("Find on Page...", {&KnowledgeWindow::on_find_on_page, this}, "F3");
  }
  if (Menu* view = menu_.add_menu("View")) {
    zoom_in_item_ = view->add_item("Zoom In", {&KnowledgeWindow::on_zoom_in, this}, "Ctrl+Plus");
    zoom_out_item_ = view->add_item("Zoom Out", {&KnowledgeWindow::on_zoom_out, this}, "Ctrl+Minus");
    zoom_reset_item_ = view->add_item("Actual Size", {&KnowledgeWindow::on_zoom_reset, this}, "Ctrl+0");
    view->add_separator();
    dark_item_ = view->add_item("Dark Colors", {&KnowledgeWindow::on_dark, this});
  }
  if (Menu* go = menu_.add_menu("Go")) {
    back_item_ = go->add_item("Back", {&KnowledgeWindow::on_back, this}, "Alt+Left");
    forward_item_ = go->add_item("Forward", {&KnowledgeWindow::on_forward, this}, "Alt+Right");
    go->add_separator();
    start_item_ = go->add_item("Start Page", {&KnowledgeWindow::on_start_page, this}, "Alt+Home");
    random_item_ = go->add_item("Random Page", {&KnowledgeWindow::on_random, this});
  }
  if (Menu* marks = menu_.add_menu("Bookmarks")) {
    bookmark_item_ = marks->add_item("Bookmark This Page", {&KnowledgeWindow::on_bookmark, this}, "Ctrl+D");
    bookmarks_item_ = marks->add_item("Show Bookmarks", {&KnowledgeWindow::on_bookmarks, this}, "Ctrl+B");
    remove_item_ = marks->add_item("Remove Bookmark", {&KnowledgeWindow::on_remove_bookmark, this}, "Del");
  }
  if (Menu* library = menu_.add_menu("Library")) {
    open_item_ = library->add_item("Open", {&KnowledgeWindow::on_open, this});
    download_item_ = library->add_item("Download", {&KnowledgeWindow::on_download, this});
    set_item_ = library->add_item("Download Set...", {&KnowledgeWindow::on_set, this});
    stop_item_ = library->add_item("Stop Download", {&KnowledgeWindow::on_stop, this});
    delete_item_ = library->add_item("Delete...", {&KnowledgeWindow::on_delete, this}, "Del");
    library->add_separator();
    refresh_item_ = library->add_item("Refresh List", {&KnowledgeWindow::on_refresh_list, this}, "F5");
    kiwix_item_ = library->add_item("Search Kiwix", {&KnowledgeWindow::on_kiwix, this});
  }
  if (Menu* help = menu_.add_menu("Help")) {
    help->add_item("Help Topics", {&KnowledgeWindow::on_help, this}, "F1");
    help->add_separator();
    help->add_item("About Knowledge Base", {&KnowledgeWindow::on_about, this});
  }

  // Read
  search_label_.set_text("Search:");
  search_.set_max_length(200);
  choice_label_.set_text("In:");
  choice_.on_selection_changed({&KnowledgeWindow::on_choice, this});
  struct Command {
    Button* button;
    StringView text;
    void (*function)(void*, Control&);
  };
  const Command commands[] = {
      {&find_, "Find", &KnowledgeWindow::on_search},          {&clear_, "Clear", &KnowledgeWindow::on_clear},         {&back_, "Back", &KnowledgeWindow::on_back},
      {&forward_, "Forward", &KnowledgeWindow::on_forward},   {&start_, "Start Page", &KnowledgeWindow::on_start_page}, {&random_, "Random Page", &KnowledgeWindow::on_random},
      {&bookmark_, "Bookmark", &KnowledgeWindow::on_bookmark}, {&bookmarks_, "Show Bookmarks", &KnowledgeWindow::on_bookmarks}, {&open_, "Open", &KnowledgeWindow::on_open},
      {&download_, "Download", &KnowledgeWindow::on_download}, {&set_, "Download Set...", &KnowledgeWindow::on_set},  {&delete_, "Delete...", &KnowledgeWindow::on_delete},
      {&import_, "Import File...", &KnowledgeWindow::on_import}, {&stop_, "Stop Download", &KnowledgeWindow::on_stop}, {&kiwix_, "Search Kiwix", &KnowledgeWindow::on_kiwix},
  };
  for (const Command& c : commands) {
    c.button->set_text(c.text);
    c.button->on_click({c.function, this});
  }
  (void)results_.add_column("Page", 210);
  (void)results_.add_column("Library", 110);
  results_.set_view_mode(ViewMode::Details);
  results_.set_visible(false);
  results_.on_selection_changed({&KnowledgeWindow::on_listed, this});
  results_.on_item_activated({&KnowledgeWindow::on_listed, this});
  results_remove_item_ = results_menu_.add_item("Remove Bookmark", {&KnowledgeWindow::on_remove_bookmark, this});
  results_.set_context_menu(&results_menu_);
  excerpt_.set_lines(kExcerptLines);
  excerpt_.set_visible(false);
  WebBrowser::Viewer viewer;
  viewer.open = &KnowledgeWindow::on_visit;
  viewer.changed = &KnowledgeWindow::on_changed;
  viewer.context = this;
  viewer.blank = kBlank;
  reader_.set_viewer(viewer);
  page_copy_selection_item_ = page_menu_.add_item("Copy", {&KnowledgeWindow::on_copy, this});
  page_menu_.add_separator();
  page_back_item_ = page_menu_.add_item("Back", {&KnowledgeWindow::on_back, this});
  page_forward_item_ = page_menu_.add_item("Forward", {&KnowledgeWindow::on_forward, this});
  page_menu_.add_separator();
  page_bookmark_item_ = page_menu_.add_item("Bookmark This Page", {&KnowledgeWindow::on_bookmark, this});
  page_copy_item_ = page_menu_.add_item("Copy Text of Page", {&KnowledgeWindow::on_copy_text, this});
  reader_.page().set_context_menu(&page_menu_);
  Control* const on_read[] = {&search_label_, &search_, &choice_label_, &choice_, &find_, &clear_, &back_, &forward_, &start_, &random_, &bookmark_, &bookmarks_, &results_, &excerpt_};
  for (Control* c : on_read) read_page_.add(c);      // (in reading order, which is the order Tab takes)
  (void)embed(&reader_, &read_page_);

  // Library
  filter_label_.set_text("Search:");
  filter_.set_max_length(100);
  filter_.on_changed({&KnowledgeWindow::on_filter, this});
  (void)list_.add_column("Library", 270);
  (void)list_.add_column("Size", 130, Align::Right);
  (void)list_.add_column("Subject", 190);
  (void)list_.add_column("Set", 120);
  (void)list_.add_column("Status", 140);
  list_.set_view_mode(ViewMode::Details);
  list_.set_extended_selection(true);
  list_.on_selection_changed({&KnowledgeWindow::on_row, this});
  list_.on_item_activated({&KnowledgeWindow::on_row_activated, this});
  list_open_item_ = list_menu_.add_item("Open", {&KnowledgeWindow::on_open, this});
  list_download_item_ = list_menu_.add_item("Download", {&KnowledgeWindow::on_download, this});
  list_set_item_ = list_menu_.add_item("Download Set...", {&KnowledgeWindow::on_set, this});
  list_delete_item_ = list_menu_.add_item("Delete...", {&KnowledgeWindow::on_delete, this});
  list_.set_context_menu(&list_menu_);
  details_.set_lines(kDetailLines);
  progress_.set_maximum(1000);
  Control* const on_library[] = {&filter_label_, &filter_, &kiwix_, &list_, &details_, &open_, &download_, &set_, &delete_, &import_, &stop_, &progress_};
  for (Control* c : on_library) library_page_.add(c);

  (void)tabs_.add_page("Read", &read_page_);
  (void)tabs_.add_page("Library", &library_page_);
  add(&menu_);
  add(&tabs_);
  add(&status_);
  ask_.on_result({&KnowledgeWindow::on_answer, this});
  show_choice();
  show_status();
  show_details();
  update_controls();
}

KnowledgeWindow::~KnowledgeWindow() { shut_down(); }

void KnowledgeWindow::shut_down() {
  reader_.drop_page();      // (it asks the service for pages)
  worker_.stop();           // (no refresh any more, and none can be queued)
  service_.reset();
}

void KnowledgeWindow::set_notices(NoticeDialog* notices) {
  notices_ = notices;
  reader_.set_notices(notices);
}

void KnowledgeWindow::set_clock(const uint64_t* now_us) {
  results_.set_clock(now_us);
  list_.set_clock(now_us);
}

void KnowledgeWindow::set_host(const knowledge::KnowledgeHost& host) {
  if (service_ || !host.files) return;
  knowledge::KnowledgeHost mine = host;
  mine.changed = &KnowledgeWindow::on_changed;
  mine.context = this;
  UniquePointer<KnowledgeService> made = UniquePointer<KnowledgeService>::make(allocator_, allocator_, mine);
  if (!made) [[unlikely]] return;
  UniquePointer<knowledge::ArchivePages> pages = UniquePointer<knowledge::ArchivePages>::make(allocator_, *made, allocator_);
  if (!pages) [[unlikely]] return;
  made->start();
  bool any = false;
  made->with_books([&](ArrayView<const UniquePointer<KnowledgeRecord>> books) { any = !books.empty(); });
  const bool dark = made->dark();
  reader_.set_zoom(made->zoom());      // (before the service is there: what the reader says from then on is kept)
  {
    UiGuard lock(this);
    network_ = host.network != nullptr;
    service_ = util::move(made);
    pages_ = util::move(pages);
    if (!any) tabs_.select_page(kLibrary);      // (there is nothing to read yet)
  }
  reader_.set_page_loader(pages_.get());
  reader_.set_dark(dark);
  if (dark_item_) dark_item_->set_checked(dark);
  refresh();
}

// --- Pages ------------------------------------------------------------------

bool KnowledgeWindow::on_visit(void* self, StringView address) { return window_of(self).visit(address); }

bool KnowledgeWindow::visit(StringView address) {
  if (!service_) return false;
  SharedPointer<knowledge::Book> book;
  knowledge::ZimEntry entry(allocator_);
  const PageKind kind = knowledge::classify(*service_, allocator_, address, &book, &entry);
  String text(allocator_);
  switch (kind) {
    case PageKind::Page:
    case PageKind::Missing: return true;      // (a page says that it is missing)
    case PageKind::Picture:
      if (knowledge::picture_address(address, &text)) (void)reader_.navigate(text);
      return false;
    case PageKind::Document: {
      const StringView name = last_part(entry.path);
      if (can_open_ && can_open_(name) && open_file_handler_) {
        const knowledge::Result r = service_->export_entry(address, filesystem::layout::kKnowledgeOpened, /*replace=*/true, &text);
        if (r != knowledge::Result::Ok) {
          (void)NoticeDialog::post(notices_, manager(), NoticeKind::Error, knowledge::result_text(r), name);
          return false;
        }
        {
          UiGuard lock(this);
          if (!leaving_file_.assign(text)) [[unlikely]] return false;
        }
        fire(open_file_handler_);
        return false;
      }
      UiGuard lock(this);
      if (ask_.showing() || !saving_address_.assign(address)) return false;
      (void)format_message(&text, "No program on this computer can show \"%1\".", name);
      ask(Question::Save, "Knowledge Base", text, "A copy can be saved in the Documents folder, to be read on another device.", "Save Copy");
      return false;
    }
    case PageKind::Foreign: break;
  }
  UiGuard lock(this);
  if (ask_.showing()) return false;
  if (!open_web_handler_ || !(address.starts_with("http://") || address.starts_with("https://"))) {
    (void)format_message(&text, "This link leads to something that is not in the library: %1", shortened(address));
    (void)NoticeDialog::post(notices_, manager(), NoticeKind::Information, text, "Knowledge Base");
    return false;
  }
  if (!leaving_address_.assign(address)) [[unlikely]] return false;
  (void)format_message(&text, "This link leads to the Internet: %1", shortened(address));
  ask(Question::Web, "Knowledge Base", text, "It is not in the library. To open it, a network connection is needed.", "Open");
  return false;
}

bool KnowledgeWindow::current_library(String* file) const {
  if (!service_) return false;
  knowledge::ArchiveAddress address(allocator_);
  if (knowledge::parse_address(reader_.address(), &address))
    if (const SharedPointer<knowledge::Book> book = service_->book_by_host(address.host)) return file->assign(book->name());
  const int32_t i = choice_.selected_index();
  if (i > 0 && static_cast<uint64_t>(i) < choices_.count()) return file->assign(choices_[static_cast<uint64_t>(i)]);
  return choices_.count() == 2 && file->assign(choices_[1]);      // (the only one)
}

bool KnowledgeWindow::open_library(StringView file) {
  String address(allocator_);
  if (!service_ || !service_->main_page(file, &address)) return false;
  {
    UiGuard lock(this);
    tabs_.select_page(kRead);
  }
  return reader_.navigate(address);
}

bool KnowledgeWindow::open_start_page() {
  String file(allocator_);
  {
    UiGuard lock(this);
    if (!current_library(&file)) return false;
  }
  return open_library(file);
}

bool KnowledgeWindow::open_random_page() {
  String file(allocator_), address(allocator_);
  {
    UiGuard lock(this);
    if (!current_library(&file)) return false;
  }
  return service_->random_page(file, &address) && reader_.navigate(address);
}

bool KnowledgeWindow::toggle_bookmark() {
  String address(allocator_), title(allocator_);
  {
    UiGuard lock(this);
    if (!service_ || !address.assign(reader_.address()) || !title.assign(reader_.page_title()) || address.empty()) return false;
  }
  const bool good = service_->toggle_bookmark(title, address);
  if (!good) (void)NoticeDialog::post(notices_, manager(), NoticeKind::Error, "The bookmark could not be saved. Check the free space on the disk, then try again.", "Knowledge Base");
  return good;
}

bool KnowledgeWindow::remove_bookmark() {
  int32_t chosen = -1;
  {
    UiGuard lock(this);
    if (listed_ == Listed::Bookmarks) chosen = results_.selected_item();
  }
  return service_ && chosen >= 0 && service_->remove_bookmark(static_cast<uint64_t>(chosen));
}

bool KnowledgeWindow::copy_page_text() {
  ByteBuffer page(allocator_);
  String text(allocator_);
  return clipboard() && reader_.copy_page_source(&page, WebBrowser::kMaxFileBytes) && knowledge::page_text(StringView(page.view()), kMaxCopiedText, &text) && clipboard()->set_text(text);
}

void KnowledgeWindow::set_dark(bool dark) {
  reader_.set_dark(dark);
  if (dark_item_) dark_item_->set_checked(dark);
  if (service_) service_->set_dark(dark);
}

// --- Showing ----------------------------------------------------------------

void KnowledgeWindow::on_changed(void* self) {
  KnowledgeWindow& w = window_of(self);
  if (!w.service_) return;      // (the page view, while the window is being made)
  w.worker_.post({&KnowledgeWindow::run_refresh, &w}, w, true);
}

void KnowledgeWindow::run_refresh(void* self, Control&) {
  window_of(self).refresh();
  if (kernel::running()) kernel::sleep_us(kRefreshPauseUs);      // (what changes meanwhile is shown all at once)
}

void KnowledgeWindow::refresh() {
  if (!service_) return;
  knowledge::KnowledgeStatus now(allocator_);
  if (!service_->status(&now)) [[unlikely]] return;
  service_->set_zoom(reader_.zoom());      // (it can be changed from in the page too)
  UiGuard lock(this);
  const bool first = first_;
  first_ = false;
  const bool books = first || now.books_serial != shown_.books_serial;
  const bool rows = books || now.offers_serial != shown_.offers_serial || now.job_file != shown_.job_file.view() || now.waiting != shown_.waiting || (now.phase == Phase::Preparing) != (shown_.phase == Phase::Preparing);
  const bool listing = listed_ == Listed::Found ? now.found_serial != shown_.found_serial : listed_ == Listed::Bookmarks && (books || now.bookmarks_serial != shown_.bookmarks_serial);
  shown_ = util::move(now);
  if (books) show_choice();
  if (rows) show_list();
  if (listing) show_listing();
  show_status();
  show_details();
  update_controls();
}

void KnowledgeWindow::show_choice() {
  String file(allocator_);
  const int32_t before = choice_.selected_index();
  if (before > 0 && static_cast<uint64_t>(before) < choices_.count()) (void)file.assign(choices_[static_cast<uint64_t>(before)]);
  choice_.clear_items();
  choices_.clear();
  int32_t select = 0;
  const auto put = [&](StringView name, StringView title) {
    String copy(allocator_);
    if (!copy.assign(name) || choice_.add_item(title) < 0 || !choices_.push_back(util::move(copy))) [[unlikely]] return;
    if (!file.empty() && file == name) select = static_cast<int32_t>(choices_.count()) - 1;
  };
  put({}, "All libraries");
  if (service_)
    service_->with_books([&](ArrayView<const UniquePointer<KnowledgeRecord>> books) {
      for (const UniquePointer<KnowledgeRecord>& r : books)
        if (r->finished && !r->broken) put(r->file, r->title);
    });
  if (select == 0) chosen_file_.clear();
  choice_.set_selected_index(select);
}

void KnowledgeWindow::show_list() {
  // (what was chosen stays chosen, also when an offer has become a library)
  List<String> chosen_keys(allocator_);
  const auto key_of = [](const Row& r) { return r.offer.empty() ? r.file.view() : r.offer.view(); };
  for_chosen([&](const Row& r) {
    String key(allocator_);
    if (key.assign(key_of(r))) (void)chosen_keys.push_back(util::move(key));
  });
  list_.clear_items();
  rows_.clear();
  int32_t select = -1;
  const StringView wanted = filter_.text().trimmed();
  const auto put = [&](Row::Kind kind, StringView file, StringView offer, StringView title, StringView description, StringView group, Tier tier, uint64_t bytes, bool about, bool newer, bool busy, StringView status, bool always) {
    if (!always && !wanted.empty() && !contains_folded(title, wanted) && !contains_folded(description, wanted) && !contains_folded(group, wanted)) return;
    UniquePointer<Row> row = UniquePointer<Row>::make(allocator_, allocator_);
    String size(allocator_), whole(allocator_);
    if (bytes) (void)(format_size(bytes, &size) && format_message(&whole, about ? "about %1" : "%1", size));
    if (!row || !row->file.assign(file) || !row->offer.assign(offer) || !row->title.assign(title) || !row->description.assign(description) || !row->group.assign(group)) [[unlikely]] return;
    row->kind = kind, row->tier = tier, row->newer = newer, row->busy = busy;
    const StringView cells[] = {title, whole, group, knowledge::tier_name(tier), status};
    const StringView key = key_of(*row);
    for (const String& k : chosen_keys.view())
      if (k == key && select < 0) select = static_cast<int32_t>(rows_.count());
    if (list_.add_item(cells, 5, ItemIcon::File) < 0 || !rows_.push_back(util::move(row))) [[unlikely]] return;
  };
  service_->with_everything([&](ArrayView<const UniquePointer<KnowledgeRecord>> books, ArrayView<const UniquePointer<BookOffer>> offers, ArrayView<const UniquePointer<BookOffer>> library, const auto& waiting) {
    const char* const at_work = shown_.phase == Phase::Preparing ? "Preparing" : "Downloading";
    // First what is here, then what is on its way, then what there is to get.
    for (uint32_t pass = 0; pass < 2; ++pass)
      for (const UniquePointer<KnowledgeRecord>& r : books) {
        if (r->finished != (pass == 0)) continue;
        const BookOffer* offer = find_offer(offers, r->offer);
        if (!offer) offer = find_offer(library, r->offer);
        const bool newer = r->finished && offer && r->version.view() < offer->version.view(), busy = !r->offer.empty() && waiting(r->offer), now = shown_.job_file == r->file.view();
        const StringView group = offer ? offer->group.view() : r->group.empty() ? StringView("Imported file") : r->group.view();
        const StringView status = r->broken ? StringView("Damaged") : now || (busy && newer) ? StringView(now ? at_work : "Update waiting") : busy ? StringView("Waiting") : newer ? StringView("Update available") : r->finished ? StringView("On this computer") : StringView("Stopped");
        put(r->broken ? Row::Kind::Damaged : r->finished ? Row::Kind::Here : Row::Kind::Stopped, r->file, r->offer, r->title, r->description, group, offer ? offer->tier : Tier::None, r->finished || !r->bytes ? r->have : r->bytes, false, newer, busy, status, false);
      }
    const auto here = [&](StringView id) {
      for (const UniquePointer<KnowledgeRecord>& r : books)
        if (r->offer == id) return true;
      return false;
    };
    const bool answered = !kiwix_words_.empty() && kiwix_words_ == wanted;
    const auto offer = [&](const BookOffer& o, bool always) {
      if (here(o.id)) return;
      const bool busy = waiting(o.id), now = busy && shown_.job == o.title.view();
      put(Row::Kind::Offered, {}, o.id, o.title, o.description, o.group, o.tier, o.bytes, true, false, busy, now ? StringView(at_work) : busy ? StringView("Waiting") : StringView(), always);
    };
    for (const UniquePointer<BookOffer>& o : offers) offer(*o, false);
    for (const UniquePointer<BookOffer>& o : library)
      if (!find_offer(offers, o->id)) offer(*o, answered);
  });
  list_.select_item(select);
}

void KnowledgeWindow::set_listed(Listed listed) {
  listed_ = listed;
  const bool shown = listed != Listed::Nothing;
  if (bookmarks_item_) bookmarks_item_->set_checked(listed == Listed::Bookmarks);
  if (results_.visible() == shown) return;
  results_.set_visible(shown);
  excerpt_.set_visible(shown);
  if (read_page_.bounds().width) read_page_.layout();
}

void KnowledgeWindow::show_listing() {
  List<UniquePointer<Listing>> fresh(allocator_);
  List<String> titles(allocator_), libraries(allocator_);
  const auto put = [&](StringView title, StringView library, StringView address, StringView excerpt) {
    UniquePointer<Listing> l = UniquePointer<Listing>::make(allocator_, allocator_);
    String t(allocator_), b(allocator_);
    if (!l || !l->address.assign(address) || !l->excerpt.assign(excerpt) || !t.assign(title) || !b.assign(library)) [[unlikely]] return;
    if (!fresh.push_back(util::move(l)) || !titles.push_back(util::move(t)) || !libraries.push_back(util::move(b))) [[unlikely]] return;
  };
  if (listed_ == Listed::Found)
    service_->with_found([&](ArrayView<const UniquePointer<knowledge::FoundPage>> found) {
      for (const UniquePointer<knowledge::FoundPage>& p : found) put(p->title, p->library, p->address, p->excerpt);
    });
  else
    service_->with_bookmarks([&](ArrayView<const UniquePointer<knowledge::Bookmark>> marks) {
      for (const UniquePointer<knowledge::Bookmark>& b : marks) put(b->title, b->library, b->address, {});
    });
  // (only what the pages say has arrived: the list stays as it is)
  bool same = fresh.count() == listings_.count();
  for (uint64_t i = 0; same && i < fresh.count(); ++i) same = fresh[i]->address == listings_[i]->address.view();
  listings_.clear();
  for (UniquePointer<Listing>& l : fresh.view()) (void)listings_.push_back(util::move(l));
  if (!same) {
    const int32_t before = results_.selected_item();
    results_.clear_items();
    for (uint64_t i = 0; i < titles.count(); ++i) {
      const StringView cells[] = {titles[i], libraries[i]};
      if (results_.add_item(cells, 2, ItemIcon::File) < 0) [[unlikely]] break;
    }
    // The best answer is shown at once; of the bookmarks the one that takes the place of a removed one is only marked.
    const int32_t last = static_cast<int32_t>(listings_.count()) - 1;
    const int32_t select = listed_ == Listed::Found ? (last < 0 ? -1 : 0) : before > last ? last : before;
    if (select < 0 || !marked_address_.assign(listings_[static_cast<uint64_t>(select)]->address)) marked_address_.clear();
    results_.select_item(select);
    if (listed_ == Listed::Found && last >= 0) (void)open_listed(0);
  }
}

bool KnowledgeWindow::open_listed(int32_t index) {
  String address(allocator_);
  {
    UiGuard lock(this);
    if (!service_ || index < 0 || static_cast<uint64_t>(index) >= listings_.count()) return false;
    if (listed_ == Listed::Found) (void)address.assign(listings_[static_cast<uint64_t>(index)]->address);
    else if (!service_->bookmark_address(static_cast<uint64_t>(index), &address)) {
      (void)NoticeDialog::post(notices_, manager(), NoticeKind::Information, "The library this bookmark leads to is not on this computer any more. Download it again on the Library page.", "Knowledge Base");
      return false;
    }
  }
  return reader_.navigate(address);
}

void KnowledgeWindow::show_status() {
  const knowledge::KnowledgeStatus& s = shown_;
  String text(allocator_), a(allocator_), b(allocator_);
  const bool reading = tabs_.selected_page() == kRead;
  if (!service_) {
    (void)text.assign("The Knowledge Base needs a disk to keep the libraries on.");
  } else if (reading && s.searching) {
    (void)text.assign("Searching the libraries on this computer...");
  } else if (reading && reader_.loading()) {
    (void)text.assign("Opening the page...");
  } else if (reading && listed_ == Listed::Found) {
    const uint64_t shown = listings_.count(), all = s.text_matches > shown ? s.text_matches : shown;
    if (shown == 0) {
      if (s.more_unread) (void)text.assign("None of the pages looked at has these words in this order. Try more words in the quotation marks, or none.");
      else (void)text.assign("No page has these words. Try fewer or other words, or get more libraries on the Library page.");
    } else {
      (void)(a.append_uint(all) && b.append_uint(shown));
      (void)format_message(&text, all == 1 ? "1 page found." : all > shown ? "%1 pages found. The best %2 are listed." : "%1 pages found.", a, b);
      if (s.some_words) (void)text.append(" No page has all the words: these have some of them.");
      if (s.more_unread) (void)text.append(" There may be more: add words to find them.");
    }
  } else if (!s.job.empty()) {
    switch (s.phase) {
      case Phase::Checking: (void)format_message(&text, "%1: checking what is already here...", s.job); break;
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
      case Phase::Preparing:
        (void)a.append_uint(s.total ? (s.done < s.total ? s.done : s.total) * 100 / s.total : 0);
        (void)format_message(&text, "%1: preparing it for reading and searching, %2 % done", s.job, a);
        break;
      default: (void)format_message(&text, "%1: asking the server...", s.job); break;
    }
    if (s.waiting) {
      a.clear(), b.clear();
      (void)(a.append_uint(s.waiting) && format_message(&b, " (%1 more waiting)", a) && text.append(b));
    }
  } else if (s.asking) {
    (void)text.assign("Asking the Kiwix library...");
  } else if (!s.result.empty() && !reading) {
    (void)text.assign(s.result);
    if (!s.detail.empty()) (void)(text.append(" (") && text.append(s.detail) && text.push_back(')'));
  } else if (choices_.count() < 2) {
    (void)text.assign("No library on this computer yet. Choose one on the Library page.");
  } else {
    (void)text.assign("The libraries on this computer work without a network.");
  }
  status_.set_text(text);
  const bool counts = !s.job.empty() && s.total && (s.phase == Phase::Downloading || s.phase == Phase::Copying || s.phase == Phase::Checking || s.phase == Phase::Preparing);
  progress_.set_value(counts ? (s.done >= s.total ? 1000 : s.done / (s.total / 1000 + 1)) : 0);
  // What the chosen page says.
  const int32_t i = results_.selected_item();
  const bool chosen = listed_ != Listed::Nothing && i >= 0 && static_cast<uint64_t>(i) < listings_.count();
  excerpt_.set_text(chosen ? listings_[static_cast<uint64_t>(i)]->excerpt.view() : listed_ == Listed::Bookmarks && listings_.count() == 0 ? StringView("There are no bookmarks yet. Bookmark adds the page that is shown.") : StringView());
}

void KnowledgeWindow::show_details() {
  uint32_t many = 0;
  for_chosen([&](const Row&) { ++many; });
  const Row* row = chosen();
  String text(allocator_), count(allocator_);
  if (many > 1) {
    (void)(count.append_uint(many) && format_message(&text, "%1 libraries are selected.", count));
  } else if (!row) {
    (void)text.assign(network_ ? "Choose a library to keep on this computer. The sets have what is most useful about a subject: start with an Essential one." : "There is no network here: libraries can be imported from .zim files.");
  } else {
    (void)text.assign(row->description);
    if (!text.empty() && !text.view().ends_with('.')) (void)text.push_back('.');
    if (!text.empty()) (void)text.push_back(' ');
    switch (row->kind) {
      case Row::Kind::Here: (void)text.append(row->newer ? "There is a newer version: Download gets it and then removes this one." : "It is on this computer and works without a network."); break;
      case Row::Kind::Damaged: (void)text.append("The file cannot be read. Delete it, then download or import the library again."); break;
      case Row::Kind::Stopped: (void)text.append(row->busy ? "It can be read when all of it is here." : "The download stopped. Download goes on from where it was."); break;
      case Row::Kind::Offered: break;
    }
    if (row->group == "Medicine") (void)text.append(" Works of reference do not take the place of a doctor.");
  }
  if (details_.text() != text.view()) details_.set_text(text);
}

const KnowledgeWindow::Row* KnowledgeWindow::chosen() const {
  const int32_t i = list_.selected_item();
  return list_.selection_count() == 1 && i >= 0 && static_cast<uint64_t>(i) < rows_.count() && list_.is_selected(static_cast<uint32_t>(i)) ? rows_[static_cast<uint64_t>(i)].get() : nullptr;
}

template <class F>
void KnowledgeWindow::for_chosen(F&& use) const {
  for (uint64_t i = 0; i < rows_.count() && i < list_.item_count(); ++i)
    if (list_.is_selected(static_cast<uint32_t>(i))) use(*rows_[i]);
}

void KnowledgeWindow::update_controls() {
  const auto set = [](Button* b, MenuItem* item, MenuItem* other, bool on) {
    if (b && b->enabled() != on) b->set_enabled(on);
    if (item && item->enabled() != on) item->set_enabled(on);
    if (other && other->enabled() != on) other->set_enabled(on);
  };
  const bool there = service_.get() != nullptr, any_library = there && choices_.count() > 1;
  bool any = false, get = false;
  for_chosen([&](const Row& r) {
    any = any || r.kind != Row::Kind::Offered;
    get = get || downloadable(r);
  });
  const Row* row = chosen();
  String file(allocator_);
  const bool current = current_library(&file), page = there && !reader_.address().empty(), marked = page && service_->has_bookmark(reader_.address());
  const bool bookmark_chosen = listed_ == Listed::Bookmarks && results_.selected_item() >= 0;
  set(&find_, nullptr, nullptr, any_library);
  if (search_.enabled() != any_library) search_.set_enabled(any_library);
  if (choice_.enabled() != any_library) choice_.set_enabled(any_library);
  set(&clear_, clear_item_, nullptr, listed_ == Listed::Found);
  set(&back_, back_item_, page_back_item_, reader_.can_go_back());
  set(&forward_, forward_item_, page_forward_item_, reader_.can_go_forward());
  set(&start_, start_item_, nullptr, current);
  set(&random_, random_item_, nullptr, current);
  set(&bookmark_, bookmark_item_, page_bookmark_item_, page);
  if (bookmark_item_ && bookmark_item_->checked() != marked) bookmark_item_->set_checked(marked);
  if (page_bookmark_item_ && page_bookmark_item_->checked() != marked) page_bookmark_item_->set_checked(marked);
  set(&bookmarks_, bookmarks_item_, nullptr, there);
  set(nullptr, remove_item_, results_remove_item_, bookmark_chosen);
  set(nullptr, copy_item_, page_copy_item_, page);
  const bool reading = tabs_.selected_page() == kRead;
  set(nullptr, copy_selection_item_, page_copy_selection_item_, reading && reader_.page().has_selection());
  set(nullptr, find_on_page_item_, nullptr, reading);
  set(nullptr, zoom_in_item_, nullptr, reading && reader_.zoom() < PageView::kMaxZoom);
  set(nullptr, zoom_out_item_, nullptr, reading && reader_.zoom() > PageView::kMinZoom);
  set(nullptr, zoom_reset_item_, nullptr, reading && reader_.zoom() != 100);
  set(&import_, import_item_, nullptr, there && file_dialog_ != nullptr);
  set(&open_, open_item_, list_open_item_, row && row->kind == Row::Kind::Here);
  set(&download_, download_item_, list_download_item_, there && network_ && get);
  set(&set_, set_item_, list_set_item_, there && network_ && row && row->tier != Tier::None);
  set(&delete_, delete_item_, list_delete_item_, any);
  set(&stop_, stop_item_, nullptr, there && !shown_.job.empty());
  set(nullptr, refresh_item_, nullptr, there && network_);
  set(&kiwix_, kiwix_item_, nullptr, there && network_ && !filter_.text().trimmed().empty());
}

// --- Commands ---------------------------------------------------------------

bool KnowledgeWindow::search() {
  UiGuard lock(this);
  const StringView text = search_.text().trimmed();
  const int32_t i = choice_.selected_index();
  if (!service_ || text.empty()) return false;
  tabs_.select_page(kRead);
  listings_.clear();
  marked_address_.clear();
  results_.clear_items();
  set_listed(Listed::Found);
  return service_->search(text, i > 0 && static_cast<uint64_t>(i) < choices_.count() ? choices_[static_cast<uint64_t>(i)].view() : StringView());
}

void KnowledgeWindow::clear_search() {
  UiGuard lock(this);
  (void)search_.set_text({});
  if (service_) (void)service_->search({}, {});
  listings_.clear();
  marked_address_.clear();
  results_.clear_items();
  set_listed(Listed::Nothing);
  show_status();
  update_controls();
}

bool KnowledgeWindow::show_bookmarks() {
  UiGuard lock(this);
  if (!service_) return false;
  tabs_.select_page(kRead);
  listings_.clear();
  marked_address_.clear();
  results_.clear_items();
  set_listed(listed_ == Listed::Bookmarks ? Listed::Nothing : Listed::Bookmarks);
  if (listed_ == Listed::Bookmarks) show_listing();
  show_status();
  update_controls();
  return true;
}

bool KnowledgeWindow::open_selected() {
  String file(allocator_);
  {
    UiGuard lock(this);
    const Row* row = chosen();
    if (!service_ || !row || row->kind != Row::Kind::Here || !file.assign(row->file)) return false;
    for (uint64_t i = 0; i < choices_.count(); ++i)
      if (choices_[i] == file.view() && chosen_file_.assign(file)) choice_.set_selected_index(static_cast<int32_t>(i));
  }
  const bool opened = open_library(file);
  UiGuard lock(this);
  if (opened && window()) window()->set_focus(&reader_.page());
  return opened;
}

bool KnowledgeWindow::download_selected() {
  struct Wanted {
    explicit Wanted(allocators::IAllocator& a) : name(a) {}
    String name;
    bool resume = false;
  };
  List<UniquePointer<Wanted>> wanted(allocator_);
  {
    UiGuard lock(this);
    if (!service_ || !network_) return false;
    for_chosen([&](const Row& r) {
      UniquePointer<Wanted> w = downloadable(r) ? UniquePointer<Wanted>::make(allocator_, allocator_) : UniquePointer<Wanted>();
      if (!w) return;
      w->resume = r.kind == Row::Kind::Stopped;
      if (w->name.assign(w->resume ? r.file : r.offer)) (void)wanted.push_back(util::move(w));
    });
  }
  bool any = false;
  for (const UniquePointer<Wanted>& w : wanted.view()) any = (w->resume ? service_->resume(w->name) : service_->download(w->name)) || any;
  return any;
}

void KnowledgeWindow::ask(Question question, StringView title, StringView line, StringView more, StringView accept) {
  if (!manager() || ask_.showing()) return;
  question_ = question;
  ask_.set_texts(title, line, more, accept, "Cancel");
  ask_.set_default_choice(question == Question::Delete ? MessageDialog::Choice::Decline : MessageDialog::Choice::Accept);
  (void)ask_.show(*manager());
}

bool KnowledgeWindow::ask_download_set() {
  UiGuard lock(this);
  const Row* row = chosen();
  if (!service_ || !network_ || !row || row->tier == Tier::None || ask_.showing() || !asked_group_.assign(row->group)) return false;
  asked_tier_ = row->tier;
  uint32_t count = 0;
  const uint64_t bytes = service_->set_bytes(asked_group_, asked_tier_, &count);
  String line(allocator_), more(allocator_), number(allocator_), size(allocator_);
  if (count == 0) {
    (void)format_message(&line, "Everything in the %1 set of \"%2\" is on this computer already, or on its way.", knowledge::tier_name(asked_tier_), asked_group_);
    return NoticeDialog::post(notices_, manager(), NoticeKind::Information, line, "Knowledge Base");
  }
  (void)format_message(&line, "Download the %1 set of \"%2\"?", knowledge::tier_name(asked_tier_), asked_group_);
  (void)(number.append_uint(count) && format_size(bytes, &size) && format_message(&more, count == 1 ? "1 library is missing, about %2." : "%1 libraries are missing, about %2 together.", number, size));
  ask(Question::Set, "Knowledge Base", line, more, "Download");
  return true;
}

bool KnowledgeWindow::ask_delete() {
  UiGuard lock(this);
  if (!service_ || !manager() || ask_.showing()) return false;
  asked_.clear();
  String title(allocator_), line(allocator_), count(allocator_);
  for_chosen([&](const Row& r) {
    String name(allocator_);
    if (r.kind == Row::Kind::Offered || !name.assign(r.file) || !asked_.push_back(util::move(name))) return;
    (void)title.assign(r.title);
  });
  if (asked_.count() == 0) return false;
  if (asked_.count() == 1) (void)format_message(&line, "Delete the library \"%1\" from this computer?", title);
  else (void)(count.append_uint(asked_.count()) && format_message(&line, "Delete %1 libraries from this computer?", count));
  ask(Question::Delete, "Knowledge Base", line, "To read it again, it must be downloaded or imported again.", "Delete");
  return true;
}

bool KnowledgeWindow::import_library() {
  static constexpr FileDialog::Filter kFilters[] = {{"Libraries (*.zim)", "zim;zimaa"}, {"All files", ""}};
  return service_ && file_dialog_ && manager() && file_dialog_->show(*manager(), FileDialog::Mode::Open, "Import File", kFilters, 2, StringView(), {&KnowledgeWindow::on_import_chosen, this});
}

void KnowledgeWindow::import_file(StringView path) {
  if (!service_) return;
  tabs_.select_page(kLibrary);
  (void)service_->import_file(path);
}

bool KnowledgeWindow::refresh_list() { return service_ && network_ && service_->refresh_offers(); }

bool KnowledgeWindow::ask_kiwix() {
  UiGuard lock(this);
  const StringView words = filter_.text().trimmed();
  if (!service_ || !network_ || words.empty() || !kiwix_words_.assign(words)) return false;
  return service_->ask_library(words);
}

void KnowledgeWindow::stop_download() {
  if (service_) service_->cancel();
}

// --- Handlers ---------------------------------------------------------------

void KnowledgeWindow::on_search(void* self, Control&) { (void)window_of(self).search(); }
void KnowledgeWindow::on_clear(void* self, Control&) {
  KnowledgeWindow& w = window_of(self);
  w.clear_search();
  if (w.window()) w.window()->set_focus(&w.search_);
}
void KnowledgeWindow::on_choice(void* self, Control&) {
  KnowledgeWindow& w = window_of(self);
  String file(w.allocator_);
  {
    UiGuard lock(&w);
    const int32_t i = w.choice_.selected_index();
    if (i < 0 || static_cast<uint64_t>(i) >= w.choices_.count() || !file.assign(w.choices_[static_cast<uint64_t>(i)]) || file == w.chosen_file_.view() || !w.chosen_file_.assign(file) || i == 0) return;
  }
  (void)w.open_library(file);
}
void KnowledgeWindow::on_listed(void* self, Control&) {
  KnowledgeWindow& w = window_of(self);
  int32_t index = -1;
  {
    UiGuard lock(&w);
    index = w.results_.selected_item();
    const bool there = index >= 0 && static_cast<uint64_t>(index) < w.listings_.count();
    const StringView address = there ? w.listings_[static_cast<uint64_t>(index)]->address.view() : StringView();
    if (!there || w.marked_address_ == address || !w.marked_address_.assign(address)) index = -1;
    w.show_status();
    w.update_controls();
  }
  if (index >= 0) (void)w.open_listed(index);
}
void KnowledgeWindow::on_back(void* self, Control&) { (void)window_of(self).reader_.go_back(); }
void KnowledgeWindow::on_forward(void* self, Control&) { (void)window_of(self).reader_.go_forward(); }
void KnowledgeWindow::on_start_page(void* self, Control&) { (void)window_of(self).open_start_page(); }
void KnowledgeWindow::on_random(void* self, Control&) { (void)window_of(self).open_random_page(); }
void KnowledgeWindow::on_bookmark(void* self, Control&) { (void)window_of(self).toggle_bookmark(); }
void KnowledgeWindow::on_bookmarks(void* self, Control&) { (void)window_of(self).show_bookmarks(); }
void KnowledgeWindow::on_remove_bookmark(void* self, Control&) { (void)window_of(self).remove_bookmark(); }
void KnowledgeWindow::on_copy_text(void* self, Control&) { (void)window_of(self).copy_page_text(); }
void KnowledgeWindow::on_dark(void* self, Control&) {
  KnowledgeWindow& w = window_of(self);
  w.set_dark(!w.reader_.dark());
}
void KnowledgeWindow::on_copy(void* self, Control&) { (void)window_of(self).reader_.page().copy_selection(); }
void KnowledgeWindow::on_find_on_page(void* self, Control&) {
  KnowledgeWindow& w = window_of(self);
  if (w.tabs_.selected_page() == kRead) w.reader_.show_find();
}
void KnowledgeWindow::on_zoom_in(void* self, Control&) { window_of(self).reader_.zoom_step(true); }
void KnowledgeWindow::on_zoom_out(void* self, Control&) { window_of(self).reader_.zoom_step(false); }
void KnowledgeWindow::on_zoom_reset(void* self, Control&) { window_of(self).reader_.set_zoom(100); }
void KnowledgeWindow::on_find(void* self, Control&) {
  KnowledgeWindow& w = window_of(self);
  const bool read = w.tabs_.selected_page() == kRead;
  if (!w.window() || (read && !w.search_.enabled())) return;
  TextBox& box = read ? static_cast<TextBox&>(w.search_) : w.filter_;
  w.window()->set_focus(&box);
  box.select_all();
}
void KnowledgeWindow::on_filter(void* self, Control&) {
  KnowledgeWindow& w = window_of(self);
  UiGuard lock(&w);
  if (!w.service_) return;
  w.show_list();
  w.show_details();
  w.update_controls();
}
void KnowledgeWindow::on_row(void* self, Control&) {
  KnowledgeWindow& w = window_of(self);
  UiGuard lock(&w);
  w.show_details();
  w.update_controls();
}
void KnowledgeWindow::on_row_activated(void* self, Control&) {
  KnowledgeWindow& w = window_of(self);
  if (w.open_.enabled()) (void)w.open_selected();
  else if (w.download_.enabled()) (void)w.download_selected();
}
void KnowledgeWindow::on_open(void* self, Control&) { (void)window_of(self).open_selected(); }
void KnowledgeWindow::on_download(void* self, Control&) { (void)window_of(self).download_selected(); }
void KnowledgeWindow::on_set(void* self, Control&) { (void)window_of(self).ask_download_set(); }
void KnowledgeWindow::on_delete(void* self, Control&) { (void)window_of(self).ask_delete(); }
void KnowledgeWindow::on_answer(void* self, Control&) {
  KnowledgeWindow& w = window_of(self);
  const Question question = w.question_;
  w.question_ = Question::None;
  if (!w.ask_.accepted() || !w.service_) return;
  switch (question) {
    case Question::Delete:
      for (const String& file : w.asked_.view()) (void)w.service_->remove(file);
      break;
    case Question::Set: (void)w.service_->download_set(w.asked_group_, w.asked_tier_); break;
    case Question::Web: w.fire(w.open_web_handler_); break;
    case Question::Save: w.worker_.post({&KnowledgeWindow::run_save, &w}, w, true); break;
    case Question::None: break;
  }
}
void KnowledgeWindow::run_save(void* self, Control&) {
  KnowledgeWindow& w = window_of(self);
  String address(w.allocator_), path(w.allocator_), text(w.allocator_);
  {
    UiGuard lock(&w);
    if (!address.assign(w.saving_address_)) [[unlikely]] return;
  }
  const knowledge::Result r = w.service_->export_entry(address, filesystem::layout::kDocuments, /*replace=*/false, &path);
  if (r == knowledge::Result::Ok) (void)format_message(&text, "The copy was saved as %1.", path);
  else (void)text.assign(knowledge::result_text(r));
  (void)NoticeDialog::post(w.notices_, w.manager(), r == knowledge::Result::Ok ? NoticeKind::Information : NoticeKind::Error, text, "Knowledge Base");
}
void KnowledgeWindow::on_import(void* self, Control&) { (void)window_of(self).import_library(); }
void KnowledgeWindow::on_import_chosen(void* self, Control&) {
  KnowledgeWindow& w = window_of(self);
  if (w.file_dialog_->accepted()) w.import_file(w.file_dialog_->selected_path());
}
void KnowledgeWindow::on_refresh_list(void* self, Control&) { (void)window_of(self).refresh_list(); }
void KnowledgeWindow::on_kiwix(void* self, Control&) { (void)window_of(self).ask_kiwix(); }
void KnowledgeWindow::on_stop(void* self, Control&) { window_of(self).stop_download(); }
void KnowledgeWindow::on_exit(void* self, Control&) { window_of(self).close(); }
void KnowledgeWindow::on_help(void* self, Control&) {
  KnowledgeWindow& w = window_of(self);
  w.tabs_.select_page(kRead);
  w.reader_.close_page();      // (the page before the first one says how it works)
}
void KnowledgeWindow::on_about(void* self, Control&) {
  KnowledgeWindow& w = window_of(self);
  (void)NoticeDialog::post(w.notices_, w.manager(), NoticeKind::Information,
                           "The Knowledge Base reads ZIM archives, which the Kiwix project (kiwix.org) makes of Wikipedia and other free sources. The sets are the collections of Project N.O.M.A.D.", "About Knowledge Base");
}

// --- Keys, focus and files --------------------------------------------------

bool KnowledgeWindow::EnterBox::on_key(const KeyArgs& args) {
  if (args.usage == hardware::key::kEnter || args.usage == hardware::key::kKeypadEnter) {
    if (button_.enabled()) fire(enter_);
    return true;
  }
  const bool alt = args.modifiers & (hardware::modifier::kLeftAlt | hardware::modifier::kRightAlt);
  if (alt && (args.usage == hardware::key::kLeft || args.usage == hardware::key::kRight || args.usage == kHomeKey)) return false;      // (Back, Forward and Start Page)
  return TextBox::on_key(args);
}

bool KnowledgeWindow::on_key(const KeyArgs& args) {
  using namespace hardware;
  const bool alt = args.modifiers & (modifier::kLeftAlt | modifier::kRightAlt), control = args.modifiers & modifier::kControl;
  if (control && !alt) {
    const auto is = [&](char letter) { return args.usage == key::kA + (letter - 'a'); };
    if (is('f')) return fire({&KnowledgeWindow::on_find, this}), true;
    if (is('o') && import_.enabled()) return fire({&KnowledgeWindow::on_import, this}), true;
    if (is('d') && bookmark_.enabled()) return fire({&KnowledgeWindow::on_bookmark, this}), true;
    if (is('b') && bookmarks_.enabled()) return fire({&KnowledgeWindow::on_bookmarks, this}), true;
  }
  if (alt && !control) {
    if (args.usage == key::kLeft && back_.enabled()) return fire({&KnowledgeWindow::on_back, this}), true;
    if (args.usage == key::kRight && forward_.enabled()) return fire({&KnowledgeWindow::on_forward, this}), true;
    if (args.usage == kHomeKey && start_.enabled()) return fire({&KnowledgeWindow::on_start_page, this}), true;
  }
  if (tabs_.selected_page() == kRead && reader_.view_key(args)) return true;
  if (!alt && !control) {
    if (args.usage == key::kDelete && list_.focused() && delete_.enabled()) return fire({&KnowledgeWindow::on_delete, this}), true;
    if (args.usage == key::kDelete && results_.focused() && remove_item_ && remove_item_->enabled()) return fire({&KnowledgeWindow::on_remove_bookmark, this}), true;
    if (args.usage == key::kF1) return fire({&KnowledgeWindow::on_help, this}), true;
    if (args.usage == key::kF1 + 4 && refresh_item_ && refresh_item_->enabled()) return fire({&KnowledgeWindow::on_refresh_list, this}), true;
    // F6: the search box, the list, the page
    if (args.usage == key::kF1 + 5 && window() && tabs_.selected_page() == kRead) {
      Control* const next = search_.focused() && results_.visible() ? static_cast<Control*>(&results_) : search_.focused() || results_.focused() || !search_.enabled() ? static_cast<Control*>(&reader_.page()) : &search_;
      window()->set_focus(next);
      return true;
    }
  }
  return Frame::on_key(args);
}

Control* KnowledgeWindow::initial_focus() {
  if (tabs_.selected_page() == kLibrary) return &list_;
  return search_.enabled() ? static_cast<Control*>(&search_) : &tabs_;
}

// The page goes, and the sounds and scripts it runs with it.
void KnowledgeWindow::window_closed(Window*) { reader_.close_page(); }

bool KnowledgeWindow::accepts_drop(StringView text, int32_t, int32_t, const Control*) const {
  bool any = false;
  for (StringView line; text.next_token('\n', &line);) any |= line.starts_with('/') && is_library_name(line);
  return any && service_;
}

void KnowledgeWindow::on_drop(StringView text, int32_t, int32_t, const Control*) {
  for (StringView line; text.next_token('\n', &line);)
    if (line.starts_with('/') && is_library_name(line)) import_file(line);
}

// --- Layout -----------------------------------------------------------------

void KnowledgeWindow::layout() {
  Frame::layout();
  const Rect2D area = client_rect();
  const int32_t width = static_cast<int32_t>(area.width), height = static_cast<int32_t>(area.height);
  place(menu_, rect(area.x, area.y, width, kMenuBar));
  menu_.layout();
  place(status_, rect(area.x, area.y + height - kLabel, width, kLabel));
  place(tabs_, rect(area.x, area.y + kMenuBar + kGap, width, height - kMenuBar - kLabel - 2 * kGap));
  const Rect2D inside = tabs_.page_rect();
  PagePanel* const pages[] = {&read_page_, &library_page_};
  for (PagePanel* p : pages) {
    place(*p, inside);
    if (p->visible()) p->layout();
  }
}

void KnowledgeWindow::arrange_read(const Rect2D& all) {
  const int32_t left = all.x + kGap, right = all.x + static_cast<int32_t>(all.width) - kGap, bottom = all.y + static_cast<int32_t>(all.height) - kGap;
  int32_t y = all.y + kGap, x = right;
  Button* const beside[] = {&clear_, &find_};
  for (Button* b : beside) {      // (from the right)
    const int32_t w = width_of(*b);
    x -= w;
    place(*b, rect(x, y, w, kRow));
    x -= kGap;
  }
  const int32_t label = Painter::text_width(search_label_.text()) + kGap, in = Painter::text_width(choice_label_.text()) + kGap;
  const int32_t room = x - left - label - in - kGap, choice = room * 2 / 5;
  place(search_label_, rect(left, y, label, kRow));
  place(search_, rect(left + label, y, room - choice, kRow));
  place(choice_label_, rect(x - choice - in, y, in, kRow));
  place(choice_, rect(x - choice, y, choice, kRow));
  y += kRow + kGap;
  x = left;
  Button* const below[] = {&back_, &forward_, &start_, &random_, &bookmark_, &bookmarks_};
  for (Button* b : below) {
    const int32_t w = width_of(*b);
    place(*b, rect(x, y, w, kRow));
    x += w + kGap;
  }
  y += kRow + kGap;
  int32_t from = left;
  if (results_.visible()) {
    const int32_t most = (right - left) / 2, side = most < kListWidth ? most : kListWidth, lines = Paragraph::height_of(kExcerptLines);
    place(results_, rect(left, y, side, bottom - y - lines - kGap));
    results_.layout();
    place(excerpt_, rect(left, bottom - lines, side, lines));
    from += side + kGap;
  }
  place(reader_, rect(from, y, right - from, bottom - y));
  reader_.layout();
}

void KnowledgeWindow::arrange_library(const Rect2D& all) {
  const int32_t left = all.x + kGap, top = all.y + kGap, width = static_cast<int32_t>(all.width) - 2 * kGap, bottom = all.y + static_cast<int32_t>(all.height) - kGap;
  const int32_t label = Painter::text_width(filter_label_.text()) + kGap, ask = width_of(kiwix_);
  place(filter_label_, rect(left, top, label, kRow));
  place(filter_, rect(left + label, top, width - label - ask - kGap, kRow));
  place(kiwix_, rect(left + width - ask, top, ask, kRow));
  int32_t x = left, y = bottom - kRow;
  Button* const below[] = {&open_, &download_, &set_, &delete_, &import_, &stop_};
  for (Button* b : below) {
    const int32_t w = width_of(*b);
    place(*b, rect(x, y, w, kRow));
    x += w + kGap;
  }
  place(progress_, rect(x, y, left + width - x, kRow));
  const int32_t lines = Paragraph::height_of(kDetailLines);
  y -= kGap + lines;
  place(details_, rect(left, y, width, lines));
  place(list_, rect(left, top + kRow + kGap, width, y - top - kRow - 2 * kGap));
  list_.layout();
}

}  // namespace desktop
