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

// PDF Viewer: shows PDF documents (docs/PdfViewer.md). The pages are under each other in a gui::PdfView; at the left is the document's outline, if it has one;
// above are the page number, the zoom and a box to search in the text.
//
// A document that is protected asks for its password. A link to another place in the document is followed at once; one to a web page or another file asks
// first, and the desktop then opens it (on_open_web, on_open_file). Printing goes through the Print dialog, a page to a sheet.
#pragma once
#include "Desktop/CredentialsDialog.hpp"
#include "Desktop/FileDialog.hpp"
#include "Desktop/PrintDialog.hpp"
#include "Gui/Controls/Button.hpp"
#include "Gui/Controls/DropDown.hpp"
#include "Gui/Controls/Label.hpp"
#include "Gui/Controls/Menu.hpp"
#include "Gui/Controls/PdfView.hpp"
#include "Gui/Controls/SplitView.hpp"
#include "Gui/Controls/TextBox.hpp"
#include "Gui/Controls/TreeView.hpp"
#include "Gui/MessageDialog.hpp"
#include "Gui/NoticeDialog.hpp"
#include "Gui/Windows/Frame.hpp"

namespace desktop {

class PdfViewer : public gui::Frame {
 public:
  explicit PdfViewer(allocators::IAllocator& allocator);
  ~PdfViewer() { shut_down(); }

  static bool is_pdf_name(StringView path);

  // What it is given must outlive the window; without files nothing can be opened.
  void set_file_system(filesystem::IFileSystem* files);
  void set_notices(gui::NoticeDialog* notices) { notices_ = notices; }
  void set_file_dialog(FileDialog* dialog) { file_dialog_ = dialog; update(); }
  void set_print_dialog(PrintDialog* dialog) { print_dialog_ = dialog; update(); }
  void set_clock(const uint64_t* now_us);
  // A link that the user wants to follow leads out of the document: address_to_open(), or file_to_open() and the page of it.
  void on_open_web(gui::Handler handler) { open_web_ = handler; }
  void on_open_file(gui::Handler handler) { open_file_ = handler; }
  StringView address_to_open() const { return target_; }
  StringView file_to_open() const { return target_; }
  uint32_t page_to_open() const { return target_page_; }

  // Shows a file, from `page` on. One that is shown already is not read again unless it has changed. False: there are no files, or memory ran out; what else
  // can go wrong is told when the file has been read.
  bool open_file(StringView path, uint32_t page = 0);
  StringView path() const { return path_; }
  // Ends what is going on, for good; before the files go away.
  void shut_down() { view_.pages().shut_down(); }
  bool idle() { return view_.pages().idle(); }

  // The commands behind the controls. False: not possible now.
  bool ask_open();
  bool ask_password();
  bool ask_print();
  bool find_next(bool backwards = false);
  bool go_to_typed_page();
  void toggle_outline();

  gui::PdfView& view() { return view_; }
  gui::TreeView& outline() { return outline_; }
  gui::MenuBar& menu_bar() { return menu_; }
  gui::TextBox& page_box() { return page_; }
  gui::TextBox& find_box() { return find_; }
  gui::DropDown& zoom_box() { return zoom_; }
  gui::Button& previous_button() { return previous_; }
  gui::Button& next_button() { return next_; }
  gui::Button& find_button() { return find_next_; }
  gui::MessageDialog& question() { return ask_; }
  CredentialsDialog& password_dialog() { return password_; }
  StringView status() const { return status_.text(); }

  bool on_key(const gui::KeyArgs& args) override;
  void layout() override;
  gui::Control* initial_focus() override { return &view_; }
  void window_closed(gui::Window* window) override;
  bool accepts_drop(StringView text, int32_t x, int32_t y, const gui::Control* source) const override;
  void on_drop(StringView text, int32_t x, int32_t y, const gui::Control* source) override;

 private:
  // A box whose Enter carries something out.
  class EnterBox final : public gui::TextBox {
   public:
    EnterBox(allocators::IAllocator& allocator, gui::Handler enter) : TextBox(allocator), enter_(enter) {}
    bool on_key(const gui::KeyArgs& args) override;

   private:
    gui::Handler enter_;
  };
  // The pages as pictures, for the print service.
  class Pages final : public IPrintPages {
   public:
    explicit Pages(PdfViewer& owner) : owner_(owner), canvas_(owner.allocator()) {}
    uint32_t page_count() override { return owner_.view_.page_count(); }
    graphics::Surface page(uint32_t index) override { return owner_.draw(index, kPrintSide, &canvas_); }

   private:
    PdfViewer& owner_;
    document::pdf::Canvas canvas_;
  };
  static constexpr double kPrintSide = 3300, kPreviewSide = 600;      // pixels along the longer side of a page

  template <void (PdfViewer::*Method)()>
  static void call(void* self, gui::Control&) { (static_cast<PdfViewer*>(self)->*Method)(); }

  void update();                       // all that is shown of the document's state
  void opened();
  void failed(const document::pdf::PdfPages::Status& status);
  void show_outline();
  void show_controls();
  void show_status();
  void show_zoom();
  void notify(gui::NoticeKind kind, StringView pattern, StringView first, StringView second = StringView());
  void say(StringView text);
  // The page as a picture, the longer side `side` pixels or what there is memory for. Not valid: it cannot be drawn.
  graphics::Surface draw(uint32_t page, double side, document::pdf::Canvas* canvas);

  void open_picked();
  void password_given();
  void print_picked();
  void follow();                       // a link out of the document
  void follow_answer();
  void outline_picked();
  void zoom_picked();
  void run_open() { (void)ask_open(); }
  void run_password() { (void)ask_password(); }
  void run_print() { (void)ask_print(); }
  void run_exit() { close(); }
  void run_copy() { (void)view_.copy(); }
  void run_select_all();
  void run_find();
  void run_find_next() { (void)find_next(false); }
  void run_find_previous() { (void)find_next(true); }
  void run_fit_width() { view_.set_fit(gui::PdfView::Fit::Width); }
  void run_fit_page() { view_.set_fit(gui::PdfView::Fit::Page); }
  void run_actual_size() { view_.set_zoom(100); }
  void run_zoom_in() { view_.zoom_step(1); }
  void run_zoom_out() { view_.zoom_step(-1); }
  void run_back() { (void)view_.go_back(); }
  void run_forward() { (void)view_.go_forward(); }
  void run_first() { (void)view_.go_to_page(0); }
  void run_last() { (void)view_.go_to_page(view_.page_count() - 1); }
  void run_previous();
  void run_next();
  void run_go_to_page();
  void run_page_typed() { (void)go_to_typed_page(); }
  void run_help();
  void run_about();

  filesystem::IFileSystem* files_ = nullptr;
  gui::NoticeDialog* notices_ = nullptr;
  FileDialog* file_dialog_ = nullptr;
  PrintDialog* print_dialog_ = nullptr;
  gui::Handler open_web_, open_file_;

  gui::MenuBar menu_;
  gui::MenuItem *open_item_ = nullptr, *password_item_ = nullptr, *print_item_ = nullptr, *copy_item_ = nullptr, *select_item_ = nullptr, *find_item_ = nullptr, *find_next_item_ = nullptr, *find_previous_item_ = nullptr,
                *outline_item_ = nullptr, *width_item_ = nullptr, *page_item_ = nullptr, *actual_item_ = nullptr, *in_item_ = nullptr, *out_item_ = nullptr, *back_item_ = nullptr, *forward_item_ = nullptr,
                *first_item_ = nullptr, *previous_item_ = nullptr, *next_item_ = nullptr, *last_item_ = nullptr, *go_item_ = nullptr;
  gui::Button previous_, next_;
  gui::Label page_label_;
  EnterBox page_;
  gui::Label of_, zoom_label_;
  gui::DropDown zoom_;
  gui::Label find_label_;
  EnterBox find_;
  gui::Button find_next_;
  gui::SplitView split_;
  gui::TreeView outline_;
  gui::PdfView view_;
  gui::Label status_;
  gui::MessageDialog ask_;
  CredentialsDialog password_;

  String path_, name_;                 // of the document
  uint64_t size_ = 0, modified_ = 0;   // of its file, when it was opened
  uint32_t start_page_ = 0;
  // What of the document's state has been dealt with.
  uint32_t serial_ = 0, refusals_ = 0, found_serial_ = 0;
  document::pdf::PdfPages::State state_ = document::pdf::PdfPages::State::Empty;
  bool outline_wanted_ = true, has_outline_ = false;
  static constexpr uint32_t kStale = gui::PdfView::kNone - 1;
  uint32_t page_shown_ = kStale;       // in the page box; kStale: it has to be filled anew
  int32_t zoom_shown_ = -1;            // what the last item of the zoom box says, in percent; 0: there is none
  String message_, target_;
  uint32_t target_page_ = 0;
  bool target_is_file_ = false;
  document::pdf::Canvas preview_canvas_;
  graphics::Surface preview_;
};

}  // namespace desktop
