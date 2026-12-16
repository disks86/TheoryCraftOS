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

#include "Desktop/PdfViewer.hpp"

#include "Desktop/DocumentFrame.hpp"
#include "Desktop/Format.hpp"
#include "FileSystem/SystemLayout.hpp"
#include "Gui/Painter.hpp"
#include "Gui/Window.hpp"
#include "Hardware/Keyboard/KeyCodes.hpp"
#include "Utility/FileUri.hpp"

namespace desktop {

using namespace gui;
using document::pdf::Action;
using document::pdf::OutlineItem;
using document::pdf::PdfPages;
using Phase = PdfPages::State;      // (a Frame has a State of its own)
using Failure = PdfPages::Failure;

namespace {

constexpr int32_t kRow = 24, kGap = 6, kMenuBar = 24, kLabel = 20, kPageBox = 56, kZoomBox = 96, kLeastFind = 100, kMostFind = 260, kOutlineWidth = 220;
constexpr const char kOpenHint[] = "Choose File > Open to show a PDF document, or drop one here.";
constexpr const char kPasswordHint[] = "This document is protected by a password.\nChoose File > Enter Password to open it.";
constexpr uint32_t kZooms[] = {50, 75, 100, 125, 150, 200, 400};      // in the box, after the two that fit
constexpr int32_t kFitWidth = 0, kFitPage = 1, kFirstZoom = 2, kCustomZoom = kFirstZoom + static_cast<int32_t>(sizeof(kZooms) / sizeof(kZooms[0]));
constexpr FileDialog::Filter kFilters[] = {{"PDF Documents", "pdf"}, {"All Files", "*"}};

int32_t width_of(const Button& b) { return Button::standard_size_for(b.text()).width; }
int32_t width_of(const Label& l) { return Painter::text_width(l.text()) + kGap; }
Rect2D rect(int32_t x, int32_t y, int32_t w, int32_t h) { return {x, y, static_cast<uint32_t>(w > 0 ? w : 0), static_cast<uint32_t>(h > 0 ? h : 0)}; }
StringView name_in(StringView path) {
  const uint64_t slash = path.rfind('/');
  return slash == StringView::npos ? path : path.without_prefix(slash + 1);
}

// The file a link means: its name counts from the folder of the document that has the link.
[[nodiscard]] bool file_beside(StringView document, StringView link, String* out) {
  String name(out->allocator());
  if (link.starts_with("file:")) {
    if (!util::path_of_file_uri(link, &name)) return false;
  } else {
    for (const char c : link)
      if (!name.push_back(c == '\\' ? '/' : c)) [[unlikely]] return false;
  }
  const uint64_t slash = document.rfind('/');
  out->clear();
  if (!name.view().starts_with("/") && slash != StringView::npos && !out->append(document.first(slash))) [[unlikely]] return false;
  StringView rest = name;
  while (!rest.empty()) {
    const uint64_t end = rest.find('/');
    const StringView part = end == StringView::npos ? rest : rest.first(end);
    rest = end == StringView::npos ? StringView() : rest.without_prefix(end + 1);
    if (part.empty() || part == ".") continue;
    if (part == "..") {
      const uint64_t up = out->view().rfind('/');
      out->truncate(up == StringView::npos ? 0 : up);
      continue;
    }
    if (!out->push_back('/') || !out->append(part)) [[unlikely]] return false;
  }
  return !out->empty();
}

}  // namespace

bool PdfViewer::is_pdf_name(StringView path) { return path.size() > 4 && path.last(4).equals_ignore_case(".pdf"); }

PdfViewer::PdfViewer(allocators::IAllocator& allocator)
    : Frame(allocator), menu_(allocator), previous_(allocator), next_(allocator), page_label_(allocator), page_(allocator, {&call<&PdfViewer::run_page_typed>, this}), of_(allocator), zoom_label_(allocator), zoom_(allocator),
      find_label_(allocator), find_(allocator, {&call<&PdfViewer::run_find_next>, this}), find_next_(allocator), split_(allocator, Orientation::Horizontal), outline_(allocator), view_(allocator), status_(allocator),
      ask_(allocator), password_(allocator), path_(allocator), name_(allocator), message_(allocator), target_(allocator), preview_canvas_(allocator) {
  set_title("PDF Viewer");
  set_bounds({90, 30, 860, 620});
  set_padding(Insets::all(6));
  set_minimize_enabled(true);

  if (Menu* file = menu_.add_menu("File")) {
    open_item_ = file->add_item("Open...", {&call<&PdfViewer::run_open>, this}, "Ctrl+O");
    password_item_ = file->add_item("Enter Password...", {&call<&PdfViewer::run_password>, this});
    file->add_separator();
    print_item_ = file->add_item("Print...", {&call<&PdfViewer::run_print>, this}, "Ctrl+P");
    file->add_separator();
    file->add_item("Exit", {&call<&PdfViewer::run_exit>, this});
  }
  if (Menu* edit = menu_.add_menu("Edit")) {
    copy_item_ = edit->add_item("Copy", {&call<&PdfViewer::run_copy>, this}, "Ctrl+C");
    select_item_ = edit->add_item("Select All", {&call<&PdfViewer::run_select_all>, this}, "Ctrl+A");
    edit->add_separator();
    find_item_ = edit->add_item("Find...", {&call<&PdfViewer::run_find>, this}, "Ctrl+F");
    find_next_item_ = edit->add_item("Find Next", {&call<&PdfViewer::run_find_next>, this}, "F3");
    find_previous_item_ = edit->add_item("Find Previous", {&call<&PdfViewer::run_find_previous>, this}, "Shift+F3");
  }
  if (Menu* view = menu_.add_menu("View")) {
    outline_item_ = view->add_item("Outline", {&call<&PdfViewer::toggle_outline>, this}, "F9");
    view->add_separator();
    width_item_ = view->add_item("Fit Width", {&call<&PdfViewer::run_fit_width>, this}, "Ctrl+2");
    page_item_ = view->add_item("Fit Page", {&call<&PdfViewer::run_fit_page>, this}, "Ctrl+0");
    actual_item_ = view->add_item("Actual Size", {&call<&PdfViewer::run_actual_size>, this}, "Ctrl+1");
    view->add_separator();
    in_item_ = view->add_item("Zoom In", {&call<&PdfViewer::run_zoom_in>, this}, "Ctrl++");
    out_item_ = view->add_item("Zoom Out", {&call<&PdfViewer::run_zoom_out>, this}, "Ctrl+-");
    MenuItem* const zooms[] = {width_item_, page_item_, actual_item_};
    for (MenuItem* item : zooms)
      if (item) item->radio = true;
  }
  if (Menu* go = menu_.add_menu("Go")) {
    back_item_ = go->add_item("Back", {&call<&PdfViewer::run_back>, this}, "Alt+Left");
    forward_item_ = go->add_item("Forward", {&call<&PdfViewer::run_forward>, this}, "Alt+Right");
    go->add_separator();
    first_item_ = go->add_item("First Page", {&call<&PdfViewer::run_first>, this});
    previous_item_ = go->add_item("Previous Page", {&call<&PdfViewer::run_previous>, this}, "Ctrl+Page Up");
    next_item_ = go->add_item("Next Page", {&call<&PdfViewer::run_next>, this}, "Ctrl+Page Down");
    last_item_ = go->add_item("Last Page", {&call<&PdfViewer::run_last>, this});
    go->add_separator();
    go_item_ = go->add_item("Go to Page...", {&call<&PdfViewer::run_go_to_page>, this}, "Ctrl+G");
  }
  if (Menu* help = menu_.add_menu("Help")) {
    help->add_item("Help Topics", {&call<&PdfViewer::run_help>, this}, "F1");
    help->add_item("About PDF Viewer", {&call<&PdfViewer::run_about>, this});
  }

  previous_.set_text("Previous");
  previous_.on_click({&call<&PdfViewer::run_previous>, this});
  next_.set_text("Next");
  next_.on_click({&call<&PdfViewer::run_next>, this});
  page_label_.set_text("Page:");
  page_.set_max_length(32);
  zoom_label_.set_text("Zoom:");
  show_zoom();
  zoom_.on_selection_changed({&call<&PdfViewer::zoom_picked>, this});
  find_label_.set_text("Find:");
  find_.set_max_length(200);
  find_.on_changed({&call<&PdfViewer::show_controls>, this});
  find_next_.set_text("Find Next");
  find_next_.on_click({&call<&PdfViewer::run_find_next>, this});
  outline_.set_visible(false);
  outline_.on_selection_changed({&call<&PdfViewer::outline_picked>, this});
  outline_.on_activated({&call<&PdfViewer::outline_picked>, this});
  (void)split_.set_panes(&outline_, &view_);
  split_.set_position(kOutlineWidth);
  split_.set_minimums(100, 200);
  view_.set_hint(kOpenHint);
  view_.on_changed({&call<&PdfViewer::update>, this});
  view_.on_link({&call<&PdfViewer::follow>, this});
  ask_.on_result({&call<&PdfViewer::follow_answer>, this});
  Control* const all[] = {&menu_, &previous_, &next_, &page_label_, &page_, &of_, &zoom_label_, &zoom_, &find_label_, &find_, &find_next_, &split_, &status_};
  for (Control* c : all) add(c);      // (in reading order, which is the order Tab takes)
  show_controls();
}

void PdfViewer::set_file_system(filesystem::IFileSystem* files) {
  files_ = files;
  if (!files) view_.pages().close();
  update();
}

void PdfViewer::set_clock(const uint64_t* now_us) {
  view_.set_clock(now_us);
  outline_.set_clock(now_us);
}

void PdfViewer::notify(NoticeKind kind, StringView pattern, StringView first, StringView second) {
  String text(allocator());
  (void)format_message(&text, pattern, first, second);
  if (!NoticeDialog::post(notices_, manager(), kind, text)) say(text);
}

void PdfViewer::say(StringView text) {
  UiGuard lock(this);
  (void)message_.assign(text);
  show_status();
}

// --- The document -------------------------------------------------------------------------------------------------------------------------

bool PdfViewer::open_file(StringView path, uint32_t page) {
  if (!files_) return false;
  filesystem::DirectoryEntry entry;
  const bool known = files_->stat(path, &entry) == filesystem::Status::Ok;      // (if not, reading it says why)
  UiGuard lock(this);
  if (known && state_ == Phase::Ready && path_.view().equals(path) && entry.size == size_ && entry.modified == modified_) {
    if (page) (void)view_.go_to_page(page);
    return true;
  }
  String title(allocator());
  if (!path_.assign(path) || !name_.assign(name_in(path_)) || !format_message(&title, "%1 - PDF Viewer", name_)) [[unlikely]] return false;
  size_ = known ? entry.size : 0;
  modified_ = known ? entry.modified : 0;
  start_page_ = page;
  set_title(title);
  (void)message_.clear();
  if (!view_.pages().open(*files_, path_)) [[unlikely]] return false;
  update();
  return true;
}

void PdfViewer::window_closed(Window*) {
  // (what is drawn takes room, and a window that is opened again begins with nothing)
  view_.pages().close();
  path_.clear();
  name_.clear();
  message_.clear();
  set_title("PDF Viewer");
  find_.set_text(StringView());
  update();
}

void PdfViewer::update() {
  UiGuard lock(this);
  view_.update();
  const PdfPages::Status now = view_.pages().status();
  if (now.serial != serial_) {
    serial_ = now.serial;
    state_ = Phase::Empty;
    view_.set_hint(kOpenHint);
    refusals_ = 0;
    found_serial_ = view_.found().serial;
    page_shown_ = kStale;
    show_outline();
  }
  const bool refused = now.state == Phase::NeedsPassword && now.refusals != refusals_;
  if (now.state != state_ || refused) {
    state_ = now.state;
    refusals_ = now.refusals;
    switch (state_) {
      case Phase::Empty: break;
      case Phase::Reading: view_.set_hint("Reading the document..."); break;
      case Phase::NeedsPassword:
        view_.set_hint(kPasswordHint);
        (void)ask_password();
        break;
      case Phase::Ready: opened(); break;
      case Phase::Failed: failed(now); break;
    }
  }
  if (page_shown_ < view_.page_count() && page_shown_ != view_.current_page()) message_.clear();      // (what was said belongs to where the reader was)
  const PdfPages::Found found = view_.found();
  if (found.serial != found_serial_ && !found.running) {
    found_serial_ = found.serial;
    if (found.found) (void)message_.assign(found.wrapped ? StringView("The search went on from the other end of the document.") : StringView());
    else (void)message_.assign(found.any_text ? "The text was not found." : "This document has no text that can be searched. Its pages are pictures.");
  }
  if (view_.take_copy_cut()) (void)message_.assign("There was too much text to copy all of it. The beginning was copied.");
  show_controls();
  show_zoom();
  show_status();
}

void PdfViewer::opened() {
  show_outline();
  if (start_page_) (void)view_.go_to_page(start_page_, /*remember=*/false);
  start_page_ = 0;
  if (view_.info() && view_.info()->repaired) (void)message_.assign("This document is damaged. What could be read is shown.");
}

void PdfViewer::failed(const PdfPages::Status& status) {
  StringView why;
  switch (status.failure) {
    case Failure::None:
    case Failure::File: why = file_advice(status.file, /*saving=*/false); break;
    case Failure::TooLarge: why = "It is larger than the 2 GB that can be shown."; break;
    case Failure::NotPdf: why = "It is not a PDF document."; break;
    case Failure::Damaged: why = "It is damaged, and no page of it could be found. Get another copy of it."; break;
    case Failure::Security: why = "It is protected in a way that is not supported here."; break;
    case Failure::OutOfMemory: why = file_advice(filesystem::Status::OutOfMemory, /*saving=*/false); break;
  }
  String text(allocator());
  (void)format_message(&text, "\"%1\" could not be opened.\n%2", name_, why);
  view_.set_hint(text);
  notify(NoticeKind::Error, "\"%1\" could not be opened. %2", name_, why);
}

void PdfViewer::show_outline() {
  const PdfPages::Info* const info = view_.info();
  outline_.begin_update();
  outline_.clear();
  has_outline_ = false;
  if (info) {
    List<int32_t> parents(allocator());      // the node of each level above the next item
    uint32_t index = 0;
    for (const OutlineItem& item : info->outline) {
      while (parents.count() > item.level) parents.remove_at(parents.count() - 1);
      const int32_t node = outline_.add_node(parents.count() ? parents[parents.count() - 1] : -1, item.title.view().trimmed().empty() ? StringView("(No title)") : item.title.view().trimmed(), index++, ItemIcon::File);
      if (node < 0 || !parents.push_back(node)) [[unlikely]] break;
      outline_.set_activatable(node, true);
      outline_.set_expanded(node, item.open);
      has_outline_ = true;
    }
  }
  outline_.end_update();
  const bool visible = has_outline_ && outline_wanted_;
  if (outline_.visible() != visible) {
    if (!visible && outline_.focused() && window()) window()->set_focus(&view_);
    outline_.set_visible(visible);
    invalidate();
  }
}

void PdfViewer::toggle_outline() {
  UiGuard lock(this);
  if (!has_outline_) return;
  outline_wanted_ = !outline_wanted_;
  if (!outline_wanted_ && outline_.focused() && window()) window()->set_focus(&view_);
  outline_.set_visible(outline_wanted_);
  show_controls();
  invalidate();
}

void PdfViewer::outline_picked() {
  UiGuard lock(this);
  const int32_t node = outline_.selected();
  const PdfPages::Info* const info = view_.info();
  if (node < 0 || !info || outline_.node_tag(node) >= info->outline.count()) return;
  (void)view_.perform(info->outline[outline_.node_tag(node)].action);
}

// --- What the controls show ---------------------------------------------------------------------------------------------------------------

void PdfViewer::show_controls() {
  UiGuard lock(this);
  const uint32_t pages = view_.page_count(), page = view_.current_page();
  const bool any = pages != 0, words = any && !find_.text().empty();
  const PdfPages::Info* const info = view_.info();
  const auto enable = [](MenuItem* item, bool on) {
    if (item && item->enabled() != on) item->set_enabled(on);
  };
  enable(open_item_, files_ && file_dialog_);
  enable(password_item_, state_ == Phase::NeedsPassword);
  enable(print_item_, any && info->may_print && print_dialog_);
  enable(copy_item_, view_.can_copy());
  enable(select_item_, any);
  enable(find_item_, any);
  enable(find_next_item_, words);
  enable(find_previous_item_, words);
  enable(outline_item_, has_outline_);
  MenuItem* const always[] = {width_item_, page_item_, actual_item_, go_item_};
  for (MenuItem* item : always) enable(item, any);
  enable(in_item_, any && view_.zoom() < PdfView::kMostZoom);
  enable(out_item_, any && view_.zoom() > PdfView::kLeastZoom);
  enable(back_item_, view_.can_go_back());
  enable(forward_item_, view_.can_go_forward());
  enable(first_item_, any && page > 0);
  enable(previous_item_, any && page > 0);
  enable(next_item_, page + 1 < pages);
  enable(last_item_, page + 1 < pages);
  if (outline_item_) outline_item_->set_checked(outline_.visible());
  if (width_item_) width_item_->set_checked(view_.fit() == PdfView::Fit::Width);
  if (page_item_) page_item_->set_checked(view_.fit() == PdfView::Fit::Page);
  if (actual_item_) actual_item_->set_checked(view_.fit() == PdfView::Fit::None && view_.zoom() == 100);
  previous_.set_enabled(any && page > 0);
  next_.set_enabled(page + 1 < pages);
  page_.set_enabled(any);
  zoom_.set_enabled(any);
  find_.set_enabled(any);
  find_next_.set_enabled(words);
  const uint32_t shown = any ? page : PdfView::kNone;
  if (shown == page_shown_) return;
  page_shown_ = shown;
  String text(allocator()), number(allocator());
  (void)view_.page_name(page, &text);
  page_.set_text(text);
  text.clear();
  if (any && number.append_uint(pages)) (void)format_message(&text, "of %1", number);
  of_.set_text(text);
}

void PdfViewer::show_zoom() {
  const PdfView::Fit fit = view_.fit();
  int32_t percent = static_cast<int32_t>(view_.zoom() + 0.5), item = fit == PdfView::Fit::Width ? kFitWidth : fit == PdfView::Fit::Page ? kFitPage : kCustomZoom, custom = 0;
  if (item == kCustomZoom) {
    int32_t i = kFirstZoom;
    for (const uint32_t z : kZooms) {
      if (percent == static_cast<int32_t>(z)) item = i;
      ++i;
    }
    custom = item == kCustomZoom ? percent : 0;
  }
  if (zoom_shown_ != custom) {
    zoom_shown_ = custom;
    zoom_.clear_items();
    (void)zoom_.add_item("Fit Width");
    (void)zoom_.add_item("Fit Page");
    String text(allocator());
    const auto put = [&](uint32_t z) {
      text.clear();
      if (text.append_uint(z) && text.push_back('%')) (void)zoom_.add_item(text);
    };
    for (const uint32_t z : kZooms) put(z);
    if (custom) put(static_cast<uint32_t>(custom));
  }
  zoom_.set_selected_index(item);
}

void PdfViewer::zoom_picked() {
  UiGuard lock(this);
  const int32_t item = zoom_.selected_index();
  if (item == kFitWidth) view_.set_fit(PdfView::Fit::Width);
  else if (item == kFitPage) view_.set_fit(PdfView::Fit::Page);
  else if (item >= kFirstZoom && item < kCustomZoom && (view_.fit() != PdfView::Fit::None || static_cast<uint32_t>(view_.zoom() + 0.5) != kZooms[item - kFirstZoom])) view_.set_zoom(kZooms[item - kFirstZoom]);
}

void PdfViewer::show_status() {
  UiGuard lock(this);
  String text(allocator());
  const PdfPages::Status now = view_.pages().status();
  if (now.state == Phase::Reading) {
    String done(allocator()), all(allocator());
    if (now.size && format_size(now.read, &done) && format_size(now.size, &all)) (void)format_message(&text, "Reading %1 of %2...", done, all);
    else (void)text.assign("Reading the document...");
  } else if (!view_.pointed_address().empty()) {
    (void)text.assign(view_.pointed_address());
  } else if (view_.found().running) {
    String done(allocator()), all(allocator());
    if (done.append_uint(view_.found().pages_done) && all.append_uint(view_.page_count())) (void)format_message(&text, "Searching, %1 of %2 pages done...", done, all);
  } else if (!message_.empty()) {
    (void)text.assign(message_);
  } else if (view_.page_count()) {
    String name(allocator()), number(allocator()), all(allocator());
    const uint32_t page = view_.current_page();
    if (view_.page_name(page, &name) && number.append_uint(uint64_t{page} + 1) && all.append_uint(view_.page_count()))
      (void)(name.view().equals(number) ? format_message(&text, "Page %1 of %2", number, all) : format_message(&text, "Page %1 (%2 of %3)", name, number, all));
  }
  if (!status_.text().equals(text)) status_.set_text(text);
}

void PdfViewer::layout() {
  Frame::layout();
  const Rect2D area = client_rect();
  const int32_t left = area.x, right = area.x + static_cast<int32_t>(area.width), bottom = area.y + static_cast<int32_t>(area.height);
  place(menu_, rect(left, area.y, right - left, kMenuBar));
  menu_.layout();
  int32_t x = left, y = area.y + kMenuBar + kGap;
  // Groups that stay together; one that has no room goes to the next row.
  const auto begin = [&](int32_t width) {
    if (x == left || x + width <= right) return;
    x = left;
    y += kRow + kGap;
  };
  const auto put = [&](Control& c, int32_t width, int32_t gap) {
    place(c, rect(x, y, width, kRow));
    x += width + gap;
  };
  const int32_t of = Painter::text_width("of 00000") + kGap;
  put(previous_, width_of(previous_), kGap);
  put(next_, width_of(next_), 2 * kGap);
  begin(width_of(page_label_) + kPageBox + kGap + of);
  put(page_label_, width_of(page_label_), 0);
  put(page_, kPageBox, kGap);
  put(of_, of, kGap);
  begin(width_of(zoom_label_) + kZoomBox);
  put(zoom_label_, width_of(zoom_label_), 0);
  put(zoom_, kZoomBox, 2 * kGap);
  begin(width_of(find_label_) + kLeastFind + kGap + width_of(find_next_));
  put(find_label_, width_of(find_label_), 0);
  const int32_t room = right - x - kGap - width_of(find_next_);
  put(find_, room > kMostFind ? kMostFind : room, kGap);
  put(find_next_, width_of(find_next_), 0);
  y += kRow + kGap;
  place(split_, rect(left, y, right - left, bottom - kLabel - y));
  split_.layout();
  place(status_, rect(left, bottom - kLabel, right - left, kLabel));
}

// --- Commands -----------------------------------------------------------------------------------------------------------------------------

bool PdfViewer::ask_open() {
  if (!files_ || !file_dialog_ || !manager()) return false;
  if (file_dialog_->show(*manager(), FileDialog::Mode::Open, "Open", kFilters, 2, path_.empty() ? StringView(filesystem::layout::kDocuments) : path_.view(), {&call<&PdfViewer::open_picked>, this})) return true;
  say("The Open dialog is already open for another window.");
  return false;
}

void PdfViewer::open_picked() {
  if (!file_dialog_->accepted()) return;
  String path(allocator());
  if (path.assign(file_dialog_->selected_path())) (void)open_file(path);
}

bool PdfViewer::ask_password() {
  UiGuard lock(this);
  if (state_ != Phase::NeedsPassword || !manager() || password_.showing()) return false;
  return password_.show(*manager(), name_, refusals_ ? "That was not the right password. Type it again." : "Type the password to open the document.", {}, {&call<&PdfViewer::password_given>, this},
                        CredentialsDialog::Style::Document);
}

void PdfViewer::password_given() {
  if (password_.accepted()) (void)view_.pages().give_password(password_.password());
  password_.clear();
}

graphics::Surface PdfViewer::draw(uint32_t page, double side, document::pdf::Canvas* canvas) {
  PdfPages::PageSize size;
  {
    UiGuard lock(this);
    if (page >= view_.page_count()) return {};
    size = view_.info()->sizes[page];
  }
  const double longer = size.width > size.height ? size.width : size.height;
  graphics::Surface s;
  for (; side >= 200 && longer > 0; side /= 2) {
    const double scale = side / longer;
    if (!view_.pages().draw(page, scale, canvas)) continue;
    s.width = static_cast<uint32_t>(size.width * scale + 0.5);
    s.height = static_cast<uint32_t>(size.height * scale + 0.5);
    s.pitch = s.width;
    if (canvas->pixels().count() >= uint64_t{s.pitch} * s.height) s.pixels = canvas->pixels().view();
    break;
  }
  return s;
}

bool PdfViewer::ask_print() {
  uint32_t page = 0, pages = 0;
  {
    UiGuard lock(this);
    if (!view_.info() || !view_.info()->may_print || !print_dialog_ || !manager() || print_dialog_->showing()) return false;
    page = view_.current_page();
    pages = view_.page_count();
  }
  preview_ = draw(page, kPreviewSide, &preview_canvas_);
  print_dialog_->set_picture(preview_.valid() ? &preview_ : nullptr, pages);
  if (print_dialog_->show(*manager(), PrintDialog::Kind::Picture, "Print", {&call<&PdfViewer::print_picked>, this})) return true;
  say("The Print dialog is already open for another window.");
  return false;
}

void PdfViewer::print_picked() {
  print_dialog_->set_picture(nullptr);
  preview_ = graphics::Surface();
  if (!print_dialog_->accepted() || !print_dialog_->print_service()) return;
  String error(allocator()), name(allocator());
  if (!name.assign(name_)) [[unlikely]] return;
  Pages pages(*this);
  say("Sending the pages to the printer...");
  if (print_dialog_->print_service()->print_pages(print_dialog_->printer_index(), pages, name, print_dialog_->options(), &error)) {
    say("The document was sent to the printer.");
    return;
  }
  say(StringView());
  notify(NoticeKind::Error, "\"%1\" could not be printed. %2", name, error);
}

bool PdfViewer::find_next(bool backwards) {
  UiGuard lock(this);
  if (find_.text().empty() || view_.page_count() == 0) return false;
  message_.clear();
  const bool good = view_.find(find_.text(), backwards);
  update();
  return good;
}

void PdfViewer::run_find() {
  UiGuard lock(this);
  if (!find_.enabled() || !window()) return;
  window()->set_focus(&find_);
  find_.select_all();
}

void PdfViewer::run_go_to_page() {
  UiGuard lock(this);
  if (!page_.enabled() || !window()) return;
  window()->set_focus(&page_);
  page_.select_all();
}

bool PdfViewer::go_to_typed_page() {
  UiGuard lock(this);
  const uint32_t page = view_.page_named(page_.text());
  if (page == PdfView::kNone) {
    String text(allocator());
    (void)format_message(&text, "This document has no page \"%1\".", page_.text());
    say(text);
    page_.select_all();
    return false;
  }
  message_.clear();
  page_shown_ = kStale;      // (the box gets the page's own name)
  (void)view_.go_to_page(page);
  update();
  if (window()) window()->set_focus(&view_);
  return true;
}

void PdfViewer::run_select_all() {
  UiGuard lock(this);
  view_.select_all();
  show_controls();
}

void PdfViewer::run_previous() {
  UiGuard lock(this);
  if (view_.current_page() > 0) (void)view_.go_to_page(view_.current_page() - 1, /*remember=*/false);
}

void PdfViewer::run_next() {
  UiGuard lock(this);
  (void)view_.go_to_page(view_.current_page() + 1, /*remember=*/false);
}

void PdfViewer::run_help() {
  if (!NoticeDialog::post(notices_, manager(), NoticeKind::Information,
                          "Page Up and Page Down move by a screenful, Ctrl+Page Up and Ctrl+Page Down by a page. Type a page number in the Page box and press Enter to go there. "
                          "Drag over text to select it, and press Ctrl+C to copy it. Left and Right go from link to link, and Enter follows one; Alt+Left leads back. "
                          "Ctrl+F searches for text, and F3 finds the next place.",
                          "PDF Viewer Help"))
    say("Help could not be shown.");
}

void PdfViewer::run_about() {
  (void)NoticeDialog::post(notices_, manager(), NoticeKind::Information, "PDF Viewer shows, searches and prints PDF documents.", "About PDF Viewer");
}

// --- Links out of the document ------------------------------------------------------------------------------------------------------------

void PdfViewer::follow() {
  UiGuard lock(this);
  const Action& action = view_.followed();
  if (!manager() || ask_.showing()) return;
  target_is_file_ = action.kind == Action::Kind::File;
  target_page_ = target_is_file_ ? action.destination.page : 0;
  if (target_page_ == document::pdf::Destination::kNowhere) target_page_ = 0;
  if (target_is_file_) {
    if (!file_beside(path_, action.address, &target_)) return notify(NoticeKind::Warning, "The link leads to \"%1\", which cannot be opened here.", action.address);
    filesystem::DirectoryEntry entry;
    const filesystem::Status status = files_ ? files_->stat(target_, &entry) : filesystem::Status::NotFound;
    if (status != filesystem::Status::Ok) return notify(NoticeKind::Warning, "The link leads to the file \"%1\". %2", name_in(target_), file_advice(status, /*saving=*/false));
    if (!open_file_) return;
    ask_.set_texts("PDF Viewer", "The link leads to another file. Do you want to open it?", target_, "Open", "Cancel");
  } else {
    const uint64_t colon = action.address.view().find(':');
    const StringView scheme = colon == StringView::npos ? StringView() : action.address.view().first(colon);
    const bool web = scheme.equals_ignore_case("http") || scheme.equals_ignore_case("https");
    if (!target_.assign(scheme.empty() ? StringView("http://") : StringView()) || !target_.append(action.address)) [[unlikely]] return;
    if (!open_web_ || (!web && !scheme.empty())) return notify(NoticeKind::Warning, "The link leads to \"%1\", which cannot be opened here.", action.address);
    ask_.set_texts("PDF Viewer", "The link leads to a web page. Do you want to open it?", target_, "Open", "Cancel");
  }
  (void)ask_.show(*manager());
}

void PdfViewer::follow_answer() {
  if (ask_.accepted()) fire(target_is_file_ ? open_file_ : open_web_);
}

bool PdfViewer::accepts_drop(StringView text, int32_t, int32_t, const Control*) const { return files_ && !text.empty() && text[0] == '/' && is_pdf_name(text); }
void PdfViewer::on_drop(StringView text, int32_t, int32_t, const Control*) { (void)open_file(text); }

// --- Keys ---------------------------------------------------------------------------------------------------------------------------------

bool PdfViewer::EnterBox::on_key(const KeyArgs& args) {
  if ((args.usage == hardware::key::kEnter || args.usage == hardware::key::kKeypadEnter) && !args.modifiers) {
    fire(enter_);
    return true;
  }
  if (args.modifiers & (hardware::modifier::kLeftAlt | hardware::modifier::kRightAlt)) return false;      // (Alt+Left is the window's)
  return TextBox::on_key(args);
}

bool PdfViewer::on_key(const KeyArgs& args) {
  using namespace hardware;
  const bool alt = (args.modifiers & (modifier::kLeftAlt | modifier::kRightAlt)) != 0, control = (args.modifiers & modifier::kControl) != 0, shift = (args.modifiers & modifier::kShift) != 0;
  struct Shortcut {
    uint8_t usage;
    bool control, alt, shift;
    MenuItem* item;
    void (*run)(void*, Control&);
  };
  const auto letter = [](char c) { return static_cast<uint8_t>(key::kA + (c - 'a')); };
  const Shortcut shortcuts[] = {
      {letter('o'), true, false, false, open_item_, &call<&PdfViewer::run_open>},
      {letter('p'), true, false, false, print_item_, &call<&PdfViewer::run_print>},
      {letter('c'), true, false, false, copy_item_, &call<&PdfViewer::run_copy>},
      {letter('a'), true, false, false, select_item_, &call<&PdfViewer::run_select_all>},
      {letter('f'), true, false, false, find_item_, &call<&PdfViewer::run_find>},
      {letter('g'), true, false, false, go_item_, &call<&PdfViewer::run_go_to_page>},
      {key::kF1, false, false, false, nullptr, &call<&PdfViewer::run_help>},
      {key::kF1 + 2, false, false, false, find_next_item_, &call<&PdfViewer::run_find_next>},
      {key::kF1 + 2, false, false, true, find_previous_item_, &call<&PdfViewer::run_find_previous>},
      {key::kF1 + 8, false, false, false, outline_item_, &call<&PdfViewer::toggle_outline>},
      {0x1E, true, false, false, actual_item_, &call<&PdfViewer::run_actual_size>},      // 1
      {0x1F, true, false, false, width_item_, &call<&PdfViewer::run_fit_width>},         // 2
      {0x27, true, false, false, page_item_, &call<&PdfViewer::run_fit_page>},           // 0
      {0x2E, true, false, false, in_item_, &call<&PdfViewer::run_zoom_in>},              // + (the = key)
      {0x2E, true, false, true, in_item_, &call<&PdfViewer::run_zoom_in>},
      {0x57, true, false, false, in_item_, &call<&PdfViewer::run_zoom_in>},              // + on the numeric keypad
      {0x2D, true, false, false, out_item_, &call<&PdfViewer::run_zoom_out>},            // -
      {0x56, true, false, false, out_item_, &call<&PdfViewer::run_zoom_out>},            // - on the numeric keypad
      {key::kPageUp, true, false, false, previous_item_, &call<&PdfViewer::run_previous>},
      {key::kPageDown, true, false, false, next_item_, &call<&PdfViewer::run_next>},
      {key::kLeft, false, true, false, back_item_, &call<&PdfViewer::run_back>},
      {key::kRight, false, true, false, forward_item_, &call<&PdfViewer::run_forward>},
  };
  for (const Shortcut& s : shortcuts) {
    if (s.usage != args.usage || s.control != control || s.alt != alt || s.shift != shift) continue;
    if (s.item && !s.item->enabled()) break;
    fire({s.run, this});
    return true;
  }
  // F6: the outline, the pages, the search box
  if (args.usage == key::kF1 + 5 && !alt && !control && window()) {
    Control* const stops[] = {&outline_, &view_, &find_};
    uint32_t at = 1;
    for (uint32_t i = 0; i < 3; ++i)
      if (stops[i]->focused()) at = i;
    for (uint32_t n = 1; n <= 3; ++n) {
      Control* const next = stops[(at + (shift ? 3 - n : n)) % 3];
      if (!next->visible() || !next->enabled()) continue;
      window()->set_focus(next);
      break;
    }
    return true;
  }
  return Frame::on_key(args);
}

}  // namespace desktop
