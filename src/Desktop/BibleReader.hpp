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
// The Bible program: reads the modules of e-Sword (docs/Bible.md) - Bibles, commentaries, dictionaries, topic files and devotionals - and
// keeps study notes of the user's own. On the left the books and chapters, in the middle the chapter, and on the right what goes with it: the
// commentary, the dictionary, topics, the devotional of the day, the other Bibles, a search, the notes and the modules themselves. The
// pages about a verse follow the verse that is marked in the chapter (a click on it, or Up and Down). A link - a verse, a Strong's number, a note -
// is followed with a click, or with Left, Right and Enter.
//
// No Bible comes with the system: the user adds module files (File > Add Module, or opening one in the file explorer), which are copied to the
// program's folder. Notes are saved by themselves when another verse is chosen and when the window closes.
//
// Threads. The handlers of the window run one at a time on its handler lane. They read modules with `modules_lock_` held, which may be held while the
// UI lock is taken, never the other way round: what runs under the UI lock (keys, menus opening, a request to close) only posts handlers. The notes have
// `notes_lock_`, under which nothing else is locked, so that closing the window can save them. A search or a copy of a module runs on a thread of its own.
#pragma once
#include "Bible/Download.hpp"
#include "Bible/Library.hpp"
#include "Bible/Search.hpp"
#include "Desktop/FileDialog.hpp"
#include "Desktop/HandlerThread.hpp"
#include "Desktop/StackPanel.hpp"
#include "Font/FontSet.hpp"
#include "Gui/Controls/CheckBox.hpp"
#include "Gui/Controls/ContextMenu.hpp"
#include "Gui/Controls/DocumentView.hpp"
#include "Gui/Controls/ReadingView.hpp"
#include "Gui/Controls/SplitView.hpp"
#include "Gui/Controls/TabControl.hpp"
#include "Gui/Controls/ToolButton.hpp"
#include "Gui/Controls/TreeView.hpp"
#include "Gui/Date.hpp"

namespace desktop {

class BibleReader final : public gui::Frame, private bible::ISearchObserver, private bible::IImportObserver, private bible::IDownloadObserver {
 public:
  enum Page : int32_t { kCommentary, kDictionary, kTopics, kDevotions, kCompare, kSearch, kNotes, kModules, kPageCount };
  static constexpr uint32_t kMaxHits = 2000, kMaxHistory = 100;
  // Local time in minutes since 1970 (see CalendarStore.hpp); negative: not known.
  using TimeSource = int64_t (*)(void* context);

  explicit BibleReader(allocators::IAllocator& allocator);
  ~BibleReader();

  // The file system the modules are on (nullptr: none). Not with the UI lock held.
  void set_file_system(filesystem::IFileSystem* files);
  // Where modules are downloaded from (nullptr: no download; docs/Bible.md). It must outlive the reader, or be set back to null. Not with the UI lock held.
  void set_network(maps::IMapNetwork* network);
  void set_file_dialog(FileDialog* dialog) { file_dialog_ = dialog; }
  void set_notices(gui::NoticeDialog* notices) { notices_ = notices; }
  void set_clock(const uint64_t* now_us);
  void set_time_source(TimeSource source, void* context) { gui::UiGuard lock(this); time_ = source; time_context_ = context; }

  // The window was opened: reads the library, the settings and the place read last, once.
  void start() { fire({&call<&BibleReader::load>, this}); }

  // --- What the menus and buttons do. On the window's handler lane (or any thread that does not hold the UI lock).
  bool go_to(const bible::Reference& place, bool remember = true);
  bool go_to_text(StringView text);      // "John 3:16"; says so and returns false if that is no reference
  void go_back();
  void go_forward();
  void next_chapter() { step_chapter(1); }
  void previous_chapter() { step_chapter(-1); }
  void show_page(Page page);
  void look_up(StringView word);         // in the dictionary shown, else in the first one that has it
  void start_search();
  void stop_work() { __atomic_store_n(&cancel_, true, __ATOMIC_RELEASE); }
  bool save_note();
  void set_zoom(uint32_t percent);
  void ask_add_module();
  // Copies a module file into the library and shows it. A file of the same name is only replaced after a question.
  void add_module(StringView path);
  void ask_remove_module();
  void save_settings();

  bool note_modified() const { return note_.modified(); }
  // A search or a copy is under way.
  bool working() const { return __atomic_load_n(&working_, __ATOMIC_ACQUIRE); }
  // Stops what runs beside the window and waits for it. Not with the UI lock held.
  void shut_down();

  const bible::Reference& place() const { return place_; }
  StringView status() const { return status_.text(); }
  gui::MenuBar& menu_bar() { return menu_; }
  gui::ReadingView& scripture() { return scripture_.view; }
  gui::ReadingView& page_view(Page page);
  gui::DropDown& module_box(bible::ModuleKind kind) { return shelf_of(kind).box; }
  gui::DropDown& compare_box() { return compare_shelf_.box; }
  gui::TextBox& address_box() { return address_; }
  gui::TreeView& book_tree() { return books_; }
  gui::TabControl& pages() { return tabs_; }
  gui::TextBox& search_box() { return search_text_; }
  gui::DropDown& search_mode_box() { return search_mode_; }
  gui::DropDown& search_range_box() { return search_range_; }
  gui::CheckBox& whole_words_box() { return whole_words_; }
  gui::Button& search_button() { return search_go_; }
  gui::Button& stop_button() { return search_stop_; }
  gui::ListView& hit_list() { return hits_; }
  gui::TextBox& look_up_box(Page page) { return page == kTopics ? topics_.word : dictionary_.word; }
  gui::ListView& topic_list(Page page) { return page == kTopics ? topics_.list : dictionary_.list; }
  gui::DocumentView& note_editor() { return note_; }
  gui::ListView& module_list() { return module_list_; }
  gui::Button& remove_button() { return remove_; }
  gui::ListView& download_list() { return download_list_; }
  gui::Button& download_button() { return download_; }
  gui::Button& download_stop_button() { return download_stop_; }
  gui::Button& download_refresh_button() { return download_refresh_; }
  gui::TextBox& download_filter_box() { return download_filter_; }
  gui::DropDown& download_kind_box() { return download_kind_; }
  gui::MessageDialog& question() { return ask_; }

  bool on_key(const gui::KeyArgs& args) override;
  gui::Control* initial_focus() override { return &scripture_.view; }
  bool accepts_drop(StringView text, int32_t, int32_t, const gui::Control*) const override { return bible::is_module_name(text); }
  void on_drop(StringView text, int32_t, int32_t, const gui::Control*) override { add_module(text); }

 protected:
  bool close_requested() override;

 private:
  // A text with links.
  struct Pane {
    Pane(allocators::IAllocator& allocator, font::FontSet& fonts, BibleReader& reader) : view(allocator, fonts), links(allocator), owner(reader) {}
    gui::ReadingView view;
    List<bible::Link> links;
    BibleReader& owner;
  };
  // The modules of one kind, and the one that is open.
  struct Shelf {
    Shelf(allocators::IAllocator& allocator, bible::ModuleKind what) : kind(what), label(allocator), box(allocator), row(allocator), files(allocator), open_file(allocator) {}
    const bible::ModuleKind kind;
    gui::Label label;
    gui::DropDown box;
    StackRow row;
    List<String> files;                        // of the entries of the box
    String open_file;
    UniquePointer<bible::Module> module;       // null: none is open (`status` says why)
    bible::ModuleStatus status = bible::ModuleStatus::Ok;
  };
  // A page with headwords: the dictionary and the topics.
  struct Lexicon {
    Lexicon(allocators::IAllocator& allocator, font::FontSet& fonts, BibleReader& reader, bible::ModuleKind kind)
        : shelf(allocator, kind), page(allocator), row(allocator), label(allocator), word(allocator), go(allocator), list(allocator), pane(allocator, fonts, reader), shown(allocator) {}
    Shelf shelf;
    StackColumn page;
    StackRow row;
    gui::Label label;
    gui::TextBox word;
    gui::Button go;
    gui::ListView list;
    Pane pane;
    String shown;                              // the headword on view
  };
  // Everything that hangs on the file system.
  struct Store {
    Store(allocators::IAllocator& allocator, filesystem::IFileSystem& file_system)
        : files(file_system), registry(allocator), library(allocator, registry, file_system), notes(allocator, registry, file_system) {}
    filesystem::IFileSystem& files;
    database::sqlite::FileRegistry registry;
    bible::Library library;
    bible::StudyNotes notes;
  };
  class Guard {
   public:
    explicit Guard(kernel::RecursiveMutex& mutex) : mutex_(mutex) { mutex_.lock(); }
    ~Guard() { mutex_.unlock(); }
    Guard(const Guard&) = delete;
    Guard& operator=(const Guard&) = delete;

   private:
    kernel::RecursiveMutex& mutex_;
  };

  template <void (BibleReader::*Method)()>
  static void call(void* self, gui::Control&) { (static_cast<BibleReader*>(self)->*Method)(); }
  template <void (BibleReader::*Method)()>
  void post() { fire({&call<Method>, this}); }
  static void on_link(void* pane, gui::Control&);
  static void on_file_picked(void* self, gui::Control&);
  static void on_answer(void* self, gui::Control&);

  void build_menus();
  void build_pages();
  void add_row(StackRow& row, StackColumn& page);

  // --- The library and the modules (modules_lock_)
  void load();
  void load_library();
  void load_shelf(Shelf& shelf);
  Shelf& shelf_of(bible::ModuleKind kind);
  String& remembered(const Shelf& shelf);
  void open_module(Shelf& shelf, StringView file);
  void pick(Shelf& shelf);
  void close_module(StringView file);
  void list_modules();
  void show_module_info();

  // --- Showing (modules_lock_)
  bible::RichTextStyle text_style() const;
  template <typename Fill>
  void show(Pane& pane, Fill&& fill);
  void show_message(Pane& pane, StringView text, StringView link = StringView());
  void show_nothing_open(Pane& pane, const Shelf& shelf);
  void show_chapter(bool keep_scroll = false);
  void show_place();
  void fill_books();
  void fill_chapters(int32_t node);
  void refresh_page();
  void mark_stale() { for (bool& stale : stale_) stale = true; }
  void show_commentary();
  void show_topics(Lexicon& lexicon);
  void show_entry(Lexicon& lexicon, StringView word);
  void show_devotion();
  void show_comparison();
  void show_note();
  void show_all();
  void follow(const bible::Link& link);
  void show_bible_note(StringView id);

  void step_chapter(int32_t step);
  void verse_chosen();
  void book_chosen();
  void chapters_wanted();
  void address_entered();
  void page_chosen() { refresh_page(); maybe_fetch_catalog(); }
  void hit_chosen();
  void dictionary_typed();
  void topics_typed();
  void dictionary_picked();
  void topic_picked();
  void dictionary_entered();
  void topic_entered();
  void word_entered(Lexicon& lexicon);
  void topic_chosen(Lexicon& lexicon);
  void bible_picked() { pick(bible_); }
  void commentary_picked() { pick(commentary_); }
  void dictionary_module_picked() { pick(dictionary_.shelf); }
  void topics_module_picked() { pick(topics_.shelf); }
  void devotions_picked() { pick(devotions_); }
  void compare_picked() { pick(compare_shelf_); }
  void previous_day() { step_day(-1); }
  void next_day() { step_day(1); }
  void today();
  void step_day(int32_t days);
  bool read_today();
  void note_edited();
  void note_tools();
  void bold() { note_.toggle(wordprocessor::TextStyle::kBold); }
  void italic() { note_.toggle(wordprocessor::TextStyle::kItalic); }
  void underline() { note_.toggle(wordprocessor::TextStyle::kUnderline); }
  void save_note_now();
  void remove_module();
  void toggle_strongs() { toggle(settings_.strongs); }
  void toggle_notes() { toggle(settings_.notes); }
  void toggle_red() { toggle(settings_.red_letters); }
  void toggle(bool& setting);
  void zoom_in() { set_zoom(settings_.zoom + 10); }
  void zoom_out() { set_zoom(settings_.zoom > 10 ? settings_.zoom - 10 : 0); }
  void zoom_actual() { set_zoom(100); }
  void focus_address();
  void focus_search();
  void show_modules() { show_page(kModules); }
  void show_notes() { show_page(kNotes); }
  void look_up_selection();
  void copy();
  void copy_verse();
  void select_all();
  void about();
  void exit_now();
  void update_menus();
  gui::ReadingView& active_view();

  // --- Beside the window
  struct Job {
    explicit Job(allocators::IAllocator& allocator) : path(allocator), text(allocator), title(allocator), files(allocator) {}
    String path, text, title;                  // the module or staging path; what is searched for; the offer's title
    List<bible::ModuleFile> files;             // the files of a download
    bible::SearchMode mode = bible::SearchMode::AllWords;
    bool whole_words = true;
    uint32_t first = 1, last = bible::kBookCount;
  };
  bool begin_work();                           // false: something is under way (and the status line says so)
  void end_work();
  void run_search();
  void run_import();
  bool on_book(uint32_t book, uint64_t found) override;
  bool on_copied(uint64_t done, uint64_t all) override;
  void start_import(StringView path);
  // --- Downloading from CrossWire's SWORD repository (docs/Bible.md)
  void maybe_fetch_catalog();
  void refresh_catalog();
  void start_catalog();
  void run_catalog();
  void rebuild_download_list();
  void update_download_list_locked();
  void download_filter_changed();
  void download_picked() { update_buttons(); }
  void ask_download_module();
  void start_download(uint32_t offer_index);
  void run_download();
  bool on_downloaded(const bible::DownloadProgress& progress) override;
  bool go_to_locked(const bible::Reference& place, bool remember);
  void say(StringView text) { status_.set_text(text); }
  void notify(gui::NoticeKind kind, StringView pattern, StringView first = StringView(), StringView second = StringView());
  void update_buttons();

  kernel::RecursiveMutex modules_lock_, notes_lock_;
  UniquePointer<Store> store_;                 // (changed with both locks held)
  filesystem::IFileSystem* files_ = nullptr;
  bible::Settings settings_;
  bool loaded_ = false;

  // Where the reader is. Changed with modules_lock_ and the UI lock held, so that either is enough to read it.
  bible::Reference place_ = bible::Reference::to(1, 1, 1);
  List<bible::Reference> back_, forward_;
  List<uint16_t> verse_of_;                    // per paragraph of the chapter on view
  bible::Reference chapter_on_view_;           // (no book: none)
  bool stale_[kPageCount] = {};
  bool note_mark_stale_ = false;               // a verse of the chapter got its first note, or lost it

  gui::MenuBar menu_;
  StackColumn content_;
  StackRow bar_;
  gui::Label address_label_;
  gui::TextBox address_;
  gui::Button go_, previous_, next_;
  gui::Panel gap1_, gap2_;
  gui::SplitView outer_, inner_;
  gui::TreeView books_;
  gui::TabControl tabs_;
  gui::Panel status_bar_;
  gui::Label status_;
  font::FontSet fonts_;                        // (the system's fonts; read when text is first shown)
  Shelf bible_, commentary_, devotions_, compare_shelf_;
  Pane scripture_, commentary_pane_, devotion_pane_, compare_pane_, module_pane_;
  Lexicon dictionary_, topics_;

  StackColumn commentary_page_, devotions_page_, compare_page_, search_page_, notes_page_, modules_page_;
  StackRow day_row_, search_row_, search_options_, note_row_, module_row_, download_filter_row_, download_row_;
  gui::Button previous_day_, today_, next_day_;
  gui::Label day_;
  gui::Date date_{2000, 1, 1};
  bool date_known_ = false;

  gui::Label search_label_, range_label_;
  gui::TextBox search_text_;
  gui::Button search_go_, search_stop_;
  gui::DropDown search_mode_, search_range_;
  gui::CheckBox whole_words_;
  gui::ListView hits_;
  List<bible::Reference> hit_places_;

  gui::Label note_label_;
  gui::ToolButton bold_, italic_, underline_;
  gui::Button note_save_;
  gui::DocumentView note_;
  bible::Reference note_place_;                // of the note in the editor (no book: none)
  bool note_had_text_ = false;

  gui::ListView module_list_;
  gui::ContextMenu module_menu_;
  gui::MenuItem* menu_remove_ = nullptr;   // (in module_menu_)
  gui::Button add_, remove_;
  gui::Label download_label_;
  gui::TextBox download_filter_;
  gui::DropDown download_kind_;
  gui::Button download_refresh_;
  gui::ListView download_list_;
  gui::Button download_, download_stop_;
  gui::Label download_hint_;

  FileDialog* file_dialog_ = nullptr;
  gui::NoticeDialog* notices_ = nullptr;
  enum class Question : uint8_t { None, Replace, ReplaceDownload, Remove, CloseAnyway };
  gui::MessageDialog ask_;
  Question question_ = Question::None;
  String question_file_;
  uint32_t question_offer_ = 0;
  maps::IMapNetwork* network_ = nullptr;          // (UI lock)
  maps::IMapNetwork* worker_network_ = nullptr;   // for the worker of the catalog or the download under way
  bible::Offers offers_;                       // the offers last read from CrossWire (UI lock)
  List<uint32_t> download_rows_;               // offer index of each row of download_list_ (UI lock)
  bool catalog_loaded_ = false, catalog_tried_ = false;
  TimeSource time_ = nullptr;
  void* time_context_ = nullptr;

  gui::MenuItem *copy_item_ = nullptr, *select_item_ = nullptr, *copy_verse_item_ = nullptr, *look_up_item_ = nullptr, *save_note_item_ = nullptr;
  gui::MenuItem *add_item_ = nullptr, *remove_item_ = nullptr, *back_item_ = nullptr, *forward_item_ = nullptr, *previous_item_ = nullptr, *next_item_ = nullptr;
  gui::MenuItem *strongs_item_ = nullptr, *notes_item_ = nullptr, *red_item_ = nullptr, *zoom_in_item_ = nullptr, *zoom_out_item_ = nullptr, *page_items_[kPageCount] = {};
  gui::MenuItem *menu_look_up_ = nullptr, *menu_copy_verse_ = nullptr;

  Job job_;
  bool working_ = false, cancel_ = false, closing_ = false;      // (the first two are atomic)
  HandlerThread worker_;                       // last: it stops before what it uses goes
};

}  // namespace desktop
