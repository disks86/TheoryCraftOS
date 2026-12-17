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

// The Knowledge Base: reads libraries that are kept on this computer - Wikipedia and other wikis, medical references, repair and survival guides, courses - so
// that they work without a network (docs/KnowledgeBase.md). Two pages:
//
//   Read       a box to search for words in one library or in all, what was found (or the bookmarks) at the left with a few lines of the chosen page, and the
//              page itself. Choosing something in the list shows it.
//   Library    the libraries that are here and those there are to get, by subject. A set downloads everything a subject needs at once; whatever else the Kiwix
//              project has can be looked for, and .zim files can be imported. A download can be stopped and goes on later.
//
// Pages are shown by a WebBrowser in its viewer mode which gets them from the archives and from nowhere else. The work is done by knowledge::KnowledgeService
// (src/Knowledge/KnowledgeService.hpp) on threads of its own; this window shows its state. Every command is in the menu bar too.
#pragma once
#include "Desktop/FileDialog.hpp"
#include "Desktop/HandlerThread.hpp"
#include "Desktop/WebBrowser.hpp"
#include "Gui/Controls/Button.hpp"
#include "Gui/Controls/ContextMenu.hpp"
#include "Gui/Controls/DropDown.hpp"
#include "Gui/Controls/Label.hpp"
#include "Gui/Controls/ListView.hpp"
#include "Gui/Controls/Menu.hpp"
#include "Gui/Controls/Panel.hpp"
#include "Gui/Controls/Paragraph.hpp"
#include "Gui/Controls/ProgressBar.hpp"
#include "Gui/Controls/TabControl.hpp"
#include "Gui/Controls/TextBox.hpp"
#include "Gui/MessageDialog.hpp"
#include "Gui/NoticeDialog.hpp"
#include "Gui/Windows/Frame.hpp"
#include "Knowledge/KnowledgeService.hpp"

namespace desktop {

class KnowledgeWindow : public gui::Frame {
 public:
  enum Page : int32_t { kRead, kLibrary };

  explicit KnowledgeWindow(allocators::IAllocator& allocator);
  ~KnowledgeWindow();

  // What the libraries are kept in and fetched with (its `changed` is taken by the window). Everything in it must outlive the window. Without files the window
  // does nothing.
  void set_host(const knowledge::KnowledgeHost& host);
  void set_file_dialog(FileDialog* dialog) { file_dialog_ = dialog; }
  void set_notices(gui::NoticeDialog* notices);
  void set_clock(const uint64_t* now_us);
  // Fired when a page leads to something another program shows: a document that was copied out of the library (file_to_open()), and, once the user has agreed, an
  // address in the Internet (address_to_open()).
  void on_open_file(gui::Handler handler) { open_file_handler_ = handler; }
  void on_open_web(gui::Handler handler) { open_web_handler_ = handler; }
  // Which files, by their names, the rest of the system can show; what it cannot is offered to be saved. Without it: none.
  void set_can_open(bool (*can_open)(StringView name)) { can_open_ = can_open; }
  StringView file_to_open() const { return leaving_file_; }
  StringView address_to_open() const { return leaving_address_; }
  // Called by the desktop's loop.
  void tick(uint64_t uptime_us) { reader_.tick(uptime_us); }
  // Ends everything that is going on, for good; before what the host points to goes away.
  void shut_down();

  // The commands behind the controls. False: not possible now.
  bool search();                         // what is in the search box
  void clear_search();
  bool show_bookmarks();                 // in the list at the left; again: no more
  bool open_listed(int32_t index);       // a page that was found, or a bookmark
  bool open_library(StringView file);    // its first page
  bool open_start_page();                // of the library that is read
  bool open_random_page();
  bool toggle_bookmark();                // the page that is shown
  bool remove_bookmark();                // the one chosen in the list
  bool copy_page_text();
  void set_dark(bool dark);
  bool open_selected();                  // the chosen library, on the Read page
  bool download_selected();
  bool ask_download_set();
  bool ask_delete();
  bool import_library();                 // asks for the file
  void import_file(StringView path);
  bool refresh_list();
  bool ask_kiwix();                      // for what is in the filter box
  void stop_download();
  void show_page(Page page) { tabs_.select_page(page); }

  knowledge::KnowledgeService* service() { return service_.get(); }
  // Shows what is new. The window does so by itself.
  void refresh();

  gui::TabControl& tabs() { return tabs_; }
  WebBrowser& reader() { return reader_; }
  gui::TextBox& search_box() { return search_; }
  gui::DropDown& library_choice() { return choice_; }
  gui::ListView& results() { return results_; }
  gui::TextBox& filter_box() { return filter_; }
  gui::ListView& list() { return list_; }
  gui::Button& open_button() { return open_; }
  gui::Button& download_button() { return download_; }
  gui::Button& set_button() { return set_; }
  gui::Button& delete_button() { return delete_; }
  gui::Button& stop_button() { return stop_; }
  gui::Button& bookmark_button() { return bookmark_; }
  gui::Button& back_button() { return back_; }
  gui::ProgressBar& progress_bar() { return progress_; }
  gui::MenuBar& menu_bar() { return menu_; }
  gui::MessageDialog& question() { return ask_; }
  StringView status() const { return status_.text(); }
  StringView details() const { return details_.text(); }
  StringView excerpt() const { return excerpt_.text(); }

  bool on_key(const gui::KeyArgs& args) override;
  void layout() override;
  gui::Control* initial_focus() override;
  void window_closed(gui::Window* window) override;
  // .zim files from a file explorer.
  bool accepts_drop(StringView text, int32_t x, int32_t y, const gui::Control* source) const override;
  void on_drop(StringView text, int32_t x, int32_t y, const gui::Control* source) override;
  // Whether a file is a library, or the first part of one.
  static bool is_library_name(StringView name) { return name.ends_with(".zim") || name.ends_with(".zimaa"); }

 private:
  // One page: it asks the window to place what is on it.
  class PagePanel final : public gui::Panel {
   public:
    PagePanel(allocators::IAllocator& allocator, KnowledgeWindow& owner, void (KnowledgeWindow::*arrange)(const gui::Rect2D&)) : Panel(allocator), owner_(owner), arrange_(arrange) { set_style(gui::PanelStyle::Transparent); }
    void layout() override { (owner_.*arrange_)(client_rect()); }

   private:
    KnowledgeWindow& owner_;
    void (KnowledgeWindow::*arrange_)(const gui::Rect2D&);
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
  // A row of the list of libraries.
  struct Row {
    enum class Kind : uint8_t { Here, Damaged, Stopped, Offered };
    explicit Row(allocators::IAllocator& a) : file(a), offer(a), title(a), description(a), group(a) {}
    Kind kind = Kind::Offered;
    String file;                 // of a library that is here ("": an offer)
    String offer;                // BookOffer::id; "": a file of the user's
    String title, description;
    String group;                // the collection it is in, and
    knowledge::Tier tier = knowledge::Tier::None;      // the smallest set that has it
    bool newer = false;          // Here: there is a newer version
    bool busy = false;           // it is being downloaded, or waits for that
  };
  // What the list at the left has.
  enum class Listed : uint8_t { Nothing, Found, Bookmarks };
  struct Listing {
    explicit Listing(allocators::IAllocator& a) : address(a), excerpt(a) {}
    String address, excerpt;
  };
  enum class Question : uint8_t { None, Delete, Set, Web, Save };

  void arrange_read(const gui::Rect2D& area);
  void arrange_library(const gui::Rect2D& area);
  void show_list();
  void show_choice();                    // the libraries in the drop-down list
  void show_listing();                   // what was found, or the bookmarks
  void set_listed(Listed listed);
  void show_status();
  void show_details();
  void update_controls();
  const Row* chosen() const;             // the one row that is selected; null: none or several
  template <class F>
  void for_chosen(F&& use) const;        // every selected row
  static bool downloadable(const Row& r) { return !r.busy && !r.offer.empty() && (r.kind == Row::Kind::Stopped || r.kind == Row::Kind::Offered || r.newer); }
  bool current_library(String* file) const;      // the one the page shown is in, else the one chosen; false: none
  void ask(Question question, StringView title, StringView line, StringView more, StringView accept);
  // Whether the page view is to open an address; whatever it cannot show is handed on. On the page's thread.
  bool visit(StringView address);

  static bool on_visit(void* self, StringView address);
  static void on_changed(void* self);      // the service, or the page view
  static void run_refresh(void* self, gui::Control&);
  static void on_answer(void* self, gui::Control&);
  static void run_save(void* self, gui::Control&);
  static void on_import_chosen(void* self, gui::Control&);
  static void on_search(void* self, gui::Control&);
  static void on_clear(void* self, gui::Control&);
  static void on_choice(void* self, gui::Control&);
  static void on_listed(void* self, gui::Control&);
  static void on_back(void* self, gui::Control&);
  static void on_forward(void* self, gui::Control&);
  static void on_start_page(void* self, gui::Control&);
  static void on_random(void* self, gui::Control&);
  static void on_bookmark(void* self, gui::Control&);
  static void on_bookmarks(void* self, gui::Control&);
  static void on_remove_bookmark(void* self, gui::Control&);
  static void on_copy_text(void* self, gui::Control&);
  static void on_dark(void* self, gui::Control&);
  static void on_copy(void* self, gui::Control&);
  static void on_find_on_page(void* self, gui::Control&);
  static void on_zoom_in(void* self, gui::Control&);
  static void on_zoom_out(void* self, gui::Control&);
  static void on_zoom_reset(void* self, gui::Control&);
  static void on_find(void* self, gui::Control&);
  static void on_filter(void* self, gui::Control&);
  static void on_row(void* self, gui::Control&);
  static void on_row_activated(void* self, gui::Control&);
  static void on_open(void* self, gui::Control&);
  static void on_download(void* self, gui::Control&);
  static void on_set(void* self, gui::Control&);
  static void on_delete(void* self, gui::Control&);
  static void on_import(void* self, gui::Control&);
  static void on_refresh_list(void* self, gui::Control&);
  static void on_kiwix(void* self, gui::Control&);
  static void on_stop(void* self, gui::Control&);
  static void on_exit(void* self, gui::Control&);
  static void on_help(void* self, gui::Control&);
  static void on_about(void* self, gui::Control&);

  allocators::IAllocator& allocator_;
  gui::MenuBar menu_;
  gui::MenuItem *import_item_ = nullptr, *clear_item_ = nullptr, *copy_item_ = nullptr, *copy_selection_item_ = nullptr, *find_on_page_item_ = nullptr, *zoom_in_item_ = nullptr, *zoom_out_item_ = nullptr, *zoom_reset_item_ = nullptr, *page_copy_selection_item_ = nullptr, *dark_item_ = nullptr, *back_item_ = nullptr, *forward_item_ = nullptr, *start_item_ = nullptr, *random_item_ = nullptr,
                *bookmark_item_ = nullptr, *bookmarks_item_ = nullptr, *remove_item_ = nullptr, *open_item_ = nullptr, *download_item_ = nullptr, *set_item_ = nullptr, *stop_item_ = nullptr, *delete_item_ = nullptr,
                *refresh_item_ = nullptr, *kiwix_item_ = nullptr, *list_open_item_ = nullptr, *list_download_item_ = nullptr, *list_set_item_ = nullptr, *list_delete_item_ = nullptr, *page_back_item_ = nullptr,
                *page_forward_item_ = nullptr, *page_bookmark_item_ = nullptr, *page_copy_item_ = nullptr, *results_remove_item_ = nullptr;
  gui::TabControl tabs_;
  PagePanel read_page_, library_page_;
  gui::Label status_;
  // Read
  gui::Label search_label_, choice_label_;
  gui::Button find_, clear_;
  EnterBox search_;
  gui::DropDown choice_;
  gui::Button back_, forward_, start_, random_, bookmark_, bookmarks_;
  gui::ListView results_;
  gui::ContextMenu results_menu_, page_menu_;
  gui::Paragraph excerpt_;
  WebBrowser reader_;
  // Library
  gui::Label filter_label_;
  gui::Button kiwix_;
  EnterBox filter_;
  gui::ListView list_;
  gui::ContextMenu list_menu_;
  gui::Paragraph details_;
  gui::Button open_, download_, set_, delete_, import_, stop_;
  gui::ProgressBar progress_;

  gui::MessageDialog ask_;
  Question question_ = Question::None;
  List<String> asked_;                      // the files a question is about
  String asked_group_;                      // the set it is about
  knowledge::Tier asked_tier_ = knowledge::Tier::None;
  FileDialog* file_dialog_ = nullptr;
  gui::NoticeDialog* notices_ = nullptr;
  gui::Handler open_file_handler_, open_web_handler_;
  String leaving_file_, leaving_address_;
  String saving_address_;                   // of the document that is to be saved
  bool (*can_open_)(StringView name) = nullptr;

  // What is shown (guarded by the UI lock).
  knowledge::KnowledgeStatus shown_;
  List<UniquePointer<Row>> rows_;           // of list_
  List<String> choices_;                    // the files of choice_, the first is "" (all)
  List<UniquePointer<Listing>> listings_;   // of results_
  Listed listed_ = Listed::Nothing;
  String kiwix_words_;                      // what the Kiwix library was asked for last
  bool first_ = true, network_ = false;
  // What the two lists were last set to, by the program or by who was asked to open it. Their handlers run later, on a thread: one that finds this again has nothing to do.
  String chosen_file_, marked_address_;
  HandlerThread worker_;                    // refreshes
  UniquePointer<knowledge::KnowledgeService> service_;
  UniquePointer<knowledge::ArchivePages> pages_;
};

}  // namespace desktop
