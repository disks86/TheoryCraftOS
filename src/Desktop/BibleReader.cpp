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
#include "Desktop/BibleReader.hpp"

#include <initializer_list>

#include "Desktop/CalendarStore.hpp"
#include "Desktop/Format.hpp"
#include "FileSystem/SystemLayout.hpp"
#include "Gui/Window.hpp"
#include "Hardware/Keyboard/KeyCodes.hpp"

namespace desktop {

using namespace gui;
using bible::LinkKind;
using bible::ModuleKind;
using bible::ModuleStatus;
using bible::Reference;
using bible::RichTextSink;
using wordprocessor::TextStyle;

namespace {

constexpr int32_t kRowHeight = 28, kGap = 4;
constexpr uint16_t kVerseSpace = 80, kHeadingSpace = 120;   // twips after a verse, and after a heading
// What the links of the program's own lead to (the others' targets are those of the modules, which never hold a blank).
constexpr StringView kAddModule = "add module", kStudyNote = "study note";

const FileDialog::Filter kModuleFilters[] = {
    {"e-Sword Modules", "bblx;bbli;cmtx;cmti;dctx;dcti;lexx;lexi;topx;topi;refx;refi;devx;devi;notx;noti;bbl;cmt;dct"},
    {"All Files", "*"},
};

const char* const kPageTitles[BibleReader::kPageCount] = {"Commentary", "Dictionary", "Topics", "Devotions", "Compare", "Search", "Notes", "Modules"};
const char* const kMonths[12] = {"January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December"};

// What a page says while there is no module for it.
const char* nothing_added(ModuleKind kind) {
  switch (kind) {
    case ModuleKind::Bible: return "No Bible has been added yet. Add the Bibles you have as e-Sword modules: files whose names end in .bblx or .bbli.";
    case ModuleKind::Commentary: return "No commentary has been added yet. The names of e-Sword's commentaries end in .cmtx or .cmti.";
    case ModuleKind::Dictionary: return "No dictionary has been added yet. The names of e-Sword's dictionaries end in .dctx, .dcti or .lexi.";
    case ModuleKind::Topics: return "No topic file has been added yet. The names of e-Sword's topic files and reference books end in .topx or .refi.";
    case ModuleKind::Devotions: return "No devotional has been added yet. The names of e-Sword's devotionals end in .devx or .devi.";
    default: return "";
  }
}

StringView leaf_of(StringView path) {
  const uint64_t slash = path.rfind('/');
  return slash == StringView::npos ? path : path.substr(slash + 1);
}

uint32_t tag_of(uint32_t book, uint32_t chapter) { return book << 16 | chapter; }

// The chapters a book has in a Bible, or (without one) in the usual division.
uint32_t chapters_of(const bible::Module* module, uint32_t book) {
  if (module) return module->chapter_count(book);
  const bible::BookInfo* info = bible::book_info(book);
  return info && book <= bible::kCanonicalBooks ? info->chapters : 0;
}

void set_button(Button& button, StringView text, Handler handler) {
  button.set_text(text);
  button.on_click(handler);
  button.set_size(Button::standard_size_for(text).width, 0);
}

void set_label(Label& label, StringView text) {
  label.set_text(text);
  label.set_size(Painter::text_width(text) + Painter::kGlyphWidth, 0);
}

bool is_enter(const KeyArgs& args) { return args.usage == hardware::key::kEnter || args.usage == hardware::key::kKeypadEnter; }

char lower_ascii(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; }

bool contains_ignore_case(StringView text, StringView needle) {
  if (needle.empty()) return true;
  if (needle.size() > text.size()) return false;
  for (uint64_t i = 0; i + needle.size() <= text.size(); ++i) {
    bool same = true;
    for (uint64_t j = 0; j < needle.size(); ++j)
      if (lower_ascii(text[i + j]) != lower_ascii(needle[j])) {
        same = false;
        break;
      }
    if (same) return true;
  }
  return false;
}

bool offer_matches(const bible::Offer& offer, StringView filter) {
  if (filter.empty()) return true;
  if (contains_ignore_case(offer.title.view(), filter) || contains_ignore_case(offer.caption.view(), filter) ||
      contains_ignore_case(offer.language.view(), filter))
    return true;
  for (const bible::ModuleFile& file : offer.files.view())
    if (contains_ignore_case(file.name.view(), filter)) return true;
  return false;
}

}  // namespace

BibleReader::BibleReader(allocators::IAllocator& allocator)
    : Frame(allocator),
      settings_(allocator),
      back_(allocator),
      forward_(allocator),
      verse_of_(allocator),
      menu_(allocator),
      content_(allocator),
      bar_(allocator),
      address_label_(allocator),
      address_(allocator),
      go_(allocator),
      previous_(allocator),
      next_(allocator),
      gap1_(allocator),
      gap2_(allocator),
      outer_(allocator, Orientation::Horizontal),
      inner_(allocator, Orientation::Horizontal),
      books_(allocator),
      tabs_(allocator),
      status_bar_(allocator),
      status_(allocator),
      fonts_(allocator),
      bible_(allocator, ModuleKind::Bible),
      commentary_(allocator, ModuleKind::Commentary),
      devotions_(allocator, ModuleKind::Devotions),
      compare_shelf_(allocator, ModuleKind::Bible),
      scripture_(allocator, fonts_, *this),
      commentary_pane_(allocator, fonts_, *this),
      devotion_pane_(allocator, fonts_, *this),
      compare_pane_(allocator, fonts_, *this),
      module_pane_(allocator, fonts_, *this),
      dictionary_(allocator, fonts_, *this, ModuleKind::Dictionary),
      topics_(allocator, fonts_, *this, ModuleKind::Topics),
      commentary_page_(allocator),
      devotions_page_(allocator),
      compare_page_(allocator),
      search_page_(allocator),
      notes_page_(allocator),
      modules_page_(allocator),
      day_row_(allocator),
      search_row_(allocator),
      search_options_(allocator),
      note_row_(allocator),
      module_row_(allocator),
      download_filter_row_(allocator),
      download_row_(allocator),
      previous_day_(allocator),
      today_(allocator),
      next_day_(allocator),
      day_(allocator),
      search_label_(allocator),
      range_label_(allocator),
      search_text_(allocator),
      search_go_(allocator),
      search_stop_(allocator),
      search_mode_(allocator),
      search_range_(allocator),
      whole_words_(allocator),
      hits_(allocator),
      hit_places_(allocator),
      note_label_(allocator),
      bold_(allocator, ToolGlyph::Bold),
      italic_(allocator, ToolGlyph::Italic),
      underline_(allocator, ToolGlyph::Underline),
      note_save_(allocator),
      note_(allocator, fonts_),
      module_list_(allocator),
      module_menu_(allocator),
      add_(allocator),
      remove_(allocator),
      download_label_(allocator),
      download_filter_(allocator),
      download_kind_(allocator),
      download_refresh_(allocator),
      download_list_(allocator),
      download_(allocator),
      download_stop_(allocator),
      download_hint_(allocator),
      ask_(allocator),
      question_file_(allocator),
      offers_(allocator),
      download_rows_(allocator),
      job_(allocator),
      worker_(allocator) {
  set_title("Bible");
  set_bounds({40, 24, 960, 660});
  set_padding(Insets::all(4));
  ask_.on_result({&BibleReader::on_answer, this});

  build_menus();

  // The bar: which Bible, and where in it.
  bar_.set_size(0, kRowHeight);
  bar_.set_padding({0, 2, 0, 2});
  set_label(bible_.label, "Bible:");
  bible_.box.set_size(220, 0);
  bible_.box.on_selection_changed({&call<&BibleReader::bible_picked>, this});
  set_label(address_label_, "Go to:");
  address_.set_size(150, 0);
  address_.set_max_length(80);
  set_button(go_, "Go", {&call<&BibleReader::address_entered>, this});
  set_button(previous_, "Previous Chapter", {&call<&BibleReader::previous_chapter>, this});
  set_button(next_, "Next Chapter", {&call<&BibleReader::next_chapter>, this});
  for (Panel* gap : {&gap1_, &gap2_}) {
    gap->set_style(PanelStyle::Transparent);
    gap->set_size(2 * kGap, 0);
  }
  Control* const bar[] = {&bible_.label, &bible_.box, &gap1_, &address_label_, &address_, &go_, &gap2_, &previous_, &next_};
  for (Control* part : bar) bar_.add(part);

  scripture_.view.set_paragraph_cursor(true);
  scripture_.view.on_paragraph_changed({&call<&BibleReader::verse_chosen>, this});
  scripture_.view.menu().add_separator();
  menu_copy_verse_ = scripture_.view.menu().add_item("Copy Verse with Reference", {&call<&BibleReader::copy_verse>, this});
  menu_look_up_ = scripture_.view.menu().add_item("Look Up in Dictionary", {&call<&BibleReader::look_up_selection>, this});
  scripture_.view.on_menu_opening(Handler::immediate(&call<&BibleReader::update_menus>, this));
  for (Pane* pane : {&scripture_, &commentary_pane_, &devotion_pane_, &compare_pane_, &module_pane_, &dictionary_.pane, &topics_.pane}) pane->view.on_link({&BibleReader::on_link, pane});

  books_.on_selection_changed({&call<&BibleReader::book_chosen>, this});
  books_.on_opened({&call<&BibleReader::chapters_wanted>, this});

  build_pages();
  tabs_.on_selection_changed({&call<&BibleReader::page_chosen>, this});

  inner_.set_panes(&scripture_.view, &tabs_);
  inner_.set_minimums(160, 200);
  inner_.set_position(400);
  inner_.set_proportional(true);
  outer_.set_panes(&books_, &inner_);
  outer_.set_minimums(90, 380);
  outer_.set_position(170);

  status_bar_.set_style(PanelStyle::Sunken);
  status_bar_.set_dock(DockStyle::Bottom);
  status_bar_.set_size(0, 22);
  status_.set_dock(DockStyle::Fill);
  status_bar_.add(&status_);
  content_.set_dock(DockStyle::Fill);
  outer_.set_dock(DockStyle::Fill);
  content_.add(&bar_);
  content_.add(&outer_);
  add(&menu_);
  add(&status_bar_);
  add(&content_);   // Fill goes last
  mark_stale();
  update_buttons();
}

BibleReader::~BibleReader() { shut_down(); }

void BibleReader::shut_down() {
  stop_work();
  while (!worker_.idle()) kernel::sleep_us(1000);
}

void BibleReader::build_menus() {
  menu_.set_dock(DockStyle::Top);
  menu_.set_size(0, 22);
  menu_.on_opening(Handler::immediate(&call<&BibleReader::update_menus>, this));
  if (Menu* file = menu_.add_menu("File")) {
    add_item_ = file->add_item("Add Module...", {&call<&BibleReader::ask_add_module>, this}, "Ctrl+O");
    file->add_item("Show Modules", {&call<&BibleReader::show_modules>, this});
    remove_item_ = file->add_item("Remove Module...", {&call<&BibleReader::ask_remove_module>, this});
    file->add_separator();
    save_note_item_ = file->add_item("Save Note", {&call<&BibleReader::save_note_now>, this}, "Ctrl+S");
    file->add_separator();
    file->add_item("Exit", {&call<&BibleReader::exit_now>, this});
  }
  if (Menu* edit = menu_.add_menu("Edit")) {
    copy_item_ = edit->add_item("Copy", {&call<&BibleReader::copy>, this}, "Ctrl+C");
    copy_verse_item_ = edit->add_item("Copy Verse with Reference", {&call<&BibleReader::copy_verse>, this}, "Ctrl+Shift+C");
    select_item_ = edit->add_item("Select All", {&call<&BibleReader::select_all>, this}, "Ctrl+A");
    edit->add_separator();
    edit->add_item("Find in Bible", {&call<&BibleReader::focus_search>, this}, "Ctrl+F");
    look_up_item_ = edit->add_item("Look Up in Dictionary", {&call<&BibleReader::look_up_selection>, this}, "Ctrl+D");
  }
  if (Menu* view = menu_.add_menu("View")) {
    static constexpr void (*kShow[kPageCount])(void*, Control&) = {
        [](void* self, Control&) { static_cast<BibleReader*>(self)->show_page(kCommentary); }, [](void* self, Control&) { static_cast<BibleReader*>(self)->show_page(kDictionary); },
        [](void* self, Control&) { static_cast<BibleReader*>(self)->show_page(kTopics); },     [](void* self, Control&) { static_cast<BibleReader*>(self)->show_page(kDevotions); },
        [](void* self, Control&) { static_cast<BibleReader*>(self)->show_page(kCompare); },    [](void* self, Control&) { static_cast<BibleReader*>(self)->show_page(kSearch); },
        [](void* self, Control&) { static_cast<BibleReader*>(self)->show_page(kNotes); },      [](void* self, Control&) { static_cast<BibleReader*>(self)->show_page(kModules); }};
    for (int32_t i = 0; i < kPageCount; ++i)
      if ((page_items_[i] = view->add_item(kPageTitles[i], {kShow[i], this}))) page_items_[i]->radio = true;
    view->add_separator();
    strongs_item_ = view->add_item("Strong's Numbers", {&call<&BibleReader::toggle_strongs>, this});
    notes_item_ = view->add_item("Note Marks", {&call<&BibleReader::toggle_notes>, this});
    red_item_ = view->add_item("Words of Jesus in Red", {&call<&BibleReader::toggle_red>, this});
    view->add_separator();
    zoom_in_item_ = view->add_item("Zoom In", {&call<&BibleReader::zoom_in>, this}, "Ctrl+=");
    zoom_out_item_ = view->add_item("Zoom Out", {&call<&BibleReader::zoom_out>, this}, "Ctrl+-");
    view->add_item("Actual Size", {&call<&BibleReader::zoom_actual>, this}, "Ctrl+0");
  }
  if (Menu* go = menu_.add_menu("Go")) {
    back_item_ = go->add_item("Back", {&call<&BibleReader::go_back>, this}, "Alt+Left");
    forward_item_ = go->add_item("Forward", {&call<&BibleReader::go_forward>, this}, "Alt+Right");
    go->add_separator();
    previous_item_ = go->add_item("Previous Chapter", {&call<&BibleReader::previous_chapter>, this}, "Ctrl+PgUp");
    next_item_ = go->add_item("Next Chapter", {&call<&BibleReader::next_chapter>, this}, "Ctrl+PgDn");
    go->add_separator();
    go->add_item("Go to Verse", {&call<&BibleReader::focus_address>, this}, "Ctrl+G");
  }
  if (Menu* help = menu_.add_menu("Help")) help->add_item("About Bible", {&call<&BibleReader::about>, this});
}

void BibleReader::add_row(StackRow& row, StackColumn& page) {
  row.set_size(0, kRowHeight);
  row.set_padding({0, 2, 0, 2});
  page.add(&row);
}

void BibleReader::build_pages() {
  // The row a page begins with: the module it shows.
  const auto module_row = [&](Shelf& shelf, StackColumn& page, StringView label, void (*picked)(void*, Control&)) {
    set_label(shelf.label, label);
    shelf.box.set_dock(DockStyle::Fill);
    shelf.box.on_selection_changed({picked, this});
    shelf.row.add(&shelf.label);
    shelf.row.add(&shelf.box);
    page.set_padding(Insets::all(kGap));
    add_row(shelf.row, page);
  };
  const auto fill_page = [](Control& control, StackColumn& page) {
    control.set_dock(DockStyle::Fill);
    page.add(&control);
  };

  module_row(commentary_, commentary_page_, "Commentary:", &call<&BibleReader::commentary_picked>);
  fill_page(commentary_pane_.view, commentary_page_);

  const auto lexicon_page = [&](Lexicon& lexicon, StringView label, void (*picked)(void*, Control&), void (*typed)(void*, Control&), void (*chosen)(void*, Control&),
                                void (*entered)(void*, Control&)) {
    module_row(lexicon.shelf, lexicon.page, label, picked);
    set_label(lexicon.label, "Look up:");
    lexicon.word.set_dock(DockStyle::Fill);
    lexicon.word.set_max_length(100);
    lexicon.word.on_changed({typed, this});
    set_button(lexicon.go, "Look Up", {entered, this});
    for (Control* part : {static_cast<Control*>(&lexicon.label), static_cast<Control*>(&lexicon.word), static_cast<Control*>(&lexicon.go)}) lexicon.row.add(part);
    add_row(lexicon.row, lexicon.page);
    lexicon.list.add_column("Entries", 360);
    lexicon.list.set_view_mode(ViewMode::Details);
    lexicon.list.set_size(0, 150);
    lexicon.list.on_selection_changed({chosen, this});
    lexicon.page.add(&lexicon.list);
    fill_page(lexicon.pane.view, lexicon.page);
  };
  lexicon_page(dictionary_, "Dictionary:", &call<&BibleReader::dictionary_module_picked>, &call<&BibleReader::dictionary_typed>, &call<&BibleReader::dictionary_picked>,
               &call<&BibleReader::dictionary_entered>);
  lexicon_page(topics_, "Topics:", &call<&BibleReader::topics_module_picked>, &call<&BibleReader::topics_typed>, &call<&BibleReader::topic_picked>, &call<&BibleReader::topic_entered>);

  module_row(devotions_, devotions_page_, "Devotional:", &call<&BibleReader::devotions_picked>);
  set_button(previous_day_, "Previous Day", {&call<&BibleReader::previous_day>, this});
  set_button(today_, "Today", {&call<&BibleReader::today>, this});
  set_button(next_day_, "Next Day", {&call<&BibleReader::next_day>, this});
  day_.set_dock(DockStyle::Fill);
  for (Control* part : {static_cast<Control*>(&previous_day_), static_cast<Control*>(&today_), static_cast<Control*>(&next_day_), static_cast<Control*>(&day_)}) day_row_.add(part);
  add_row(day_row_, devotions_page_);
  fill_page(devotion_pane_.view, devotions_page_);

  module_row(compare_shelf_, compare_page_, "Compare with:", &call<&BibleReader::compare_picked>);
  fill_page(compare_pane_.view, compare_page_);

  search_page_.set_padding(Insets::all(kGap));
  set_label(search_label_, "Search for:");
  search_text_.set_dock(DockStyle::Fill);
  search_text_.set_max_length(200);
  search_text_.on_changed(Handler::immediate(&call<&BibleReader::update_buttons>, this));
  set_button(search_go_, "Search", {&call<&BibleReader::start_search>, this});
  set_button(search_stop_, "Stop", Handler::immediate(&call<&BibleReader::stop_work>, this));
  for (Control* part : {static_cast<Control*>(&search_label_), static_cast<Control*>(&search_text_), static_cast<Control*>(&search_go_), static_cast<Control*>(&search_stop_)}) search_row_.add(part);
  add_row(search_row_, search_page_);
  for (const char* mode : {"All the words", "Any of the words", "The phrase"}) search_mode_.add_item(mode);
  search_mode_.set_selected_index(0);
  search_mode_.set_size(150, 0);
  set_label(range_label_, " in:");
  for (const char* range : {"Whole Bible", "Old Testament", "New Testament", "Apocrypha", "This book"}) search_range_.add_item(range);
  search_range_.set_selected_index(0);
  search_range_.set_size(130, 0);
  whole_words_.set_text("Whole words");
  whole_words_.set_checked(true);
  whole_words_.set_dock(DockStyle::Fill);
  for (Control* part : {static_cast<Control*>(&search_mode_), static_cast<Control*>(&range_label_), static_cast<Control*>(&search_range_), static_cast<Control*>(&whole_words_)}) search_options_.add(part);
  add_row(search_options_, search_page_);
  hits_.add_column("Verse", 130);
  hits_.add_column("Text", 560);
  hits_.set_view_mode(ViewMode::Details);
  hits_.on_selection_changed({&call<&BibleReader::hit_chosen>, this});
  hits_.on_item_activated({&call<&BibleReader::hit_chosen>, this});
  fill_page(hits_, search_page_);

  notes_page_.set_padding(Insets::all(kGap));
  note_label_.set_dock(DockStyle::Fill);
  bold_.on_click({&call<&BibleReader::bold>, this});
  italic_.on_click({&call<&BibleReader::italic>, this});
  underline_.on_click({&call<&BibleReader::underline>, this});
  for (ToolButton* tool : {&bold_, &italic_, &underline_}) {
    tool->set_size(ToolButton::kSize, 0);
    tool->on_hint_changed(Handler::immediate(&call<&BibleReader::note_tools>, this));
  }
  set_button(note_save_, "Save Note", {&call<&BibleReader::save_note_now>, this});
  for (Control* part : {static_cast<Control*>(&note_label_), static_cast<Control*>(&bold_), static_cast<Control*>(&italic_), static_cast<Control*>(&underline_), static_cast<Control*>(&note_save_)}) note_row_.add(part);
  add_row(note_row_, notes_page_);
  note_.set_fit_sheet(true);
  note_.on_changed(Handler::immediate(&call<&BibleReader::note_edited>, this));
  note_.on_caret_moved(Handler::immediate(&call<&BibleReader::note_edited>, this));
  fill_page(note_, notes_page_);

  modules_page_.set_padding(Insets::all(kGap));
  set_button(add_, "Add Module...", {&call<&BibleReader::ask_add_module>, this});
  set_button(remove_, "Remove Module...", {&call<&BibleReader::ask_remove_module>, this});
  module_row_.add(&add_);
  module_row_.add(&remove_);
  add_row(module_row_, modules_page_);
  module_list_.add_column("Module", 190);
  module_list_.add_column("Kind", 90);
  module_list_.add_column("File", 150);
  module_list_.set_view_mode(ViewMode::Details);
  module_list_.set_size(0, 180);
  module_list_.on_selection_changed({&call<&BibleReader::show_module_info>, this});
  (void)module_menu_.add_item("Add Module...", {&call<&BibleReader::ask_add_module>, this});
  menu_remove_ = module_menu_.add_item("Remove Module...", {&call<&BibleReader::ask_remove_module>, this});
  module_list_.set_context_menu(&module_menu_);
  modules_page_.add(&module_list_);
  set_label(download_label_, "Find:");
  download_filter_.set_dock(DockStyle::Fill);
  download_filter_.set_max_length(80);
  download_filter_.on_changed(Handler::immediate(&call<&BibleReader::download_filter_changed>, this));
  for (const char* kind : {"All kinds", "Bibles", "Commentaries", "Dictionaries", "Devotions", "Topics"}) download_kind_.add_item(kind);
  download_kind_.set_selected_index(0);
  download_kind_.set_size(110, 0);
  download_kind_.on_selection_changed({&call<&BibleReader::download_filter_changed>, this});
  set_button(download_refresh_, "Refresh List", {&call<&BibleReader::refresh_catalog>, this});
  for (Control* part : {static_cast<Control*>(&download_label_), static_cast<Control*>(&download_filter_), static_cast<Control*>(&download_kind_),
                        static_cast<Control*>(&download_refresh_)}) download_filter_row_.add(part);
  add_row(download_filter_row_, modules_page_);
  download_list_.add_column("Module", 180);
  download_list_.add_column("Kind", 85);
  download_list_.add_column("Language", 70);
  download_list_.add_column("Size", 65);
  download_list_.set_view_mode(ViewMode::Details);
  download_list_.set_size(0, 90);
  download_list_.on_selection_changed({&call<&BibleReader::download_picked>, this});
  download_list_.on_item_activated({&call<&BibleReader::ask_download_module>, this});
  modules_page_.add(&download_list_);
  set_button(download_, "Download Module", {&call<&BibleReader::ask_download_module>, this});
  set_button(download_stop_, "Stop", Handler::immediate(&call<&BibleReader::stop_work>, this));
  set_label(download_hint_, "Free modules only.");
  for (Control* part : {static_cast<Control*>(&download_), static_cast<Control*>(&download_stop_), static_cast<Control*>(&download_hint_)}) download_row_.add(part);
  add_row(download_row_, modules_page_);
  fill_page(module_pane_.view, modules_page_);

  Control* const pages[kPageCount] = {&commentary_page_, &dictionary_.page, &topics_.page, &devotions_page_, &compare_page_, &search_page_, &notes_page_, &modules_page_};
  for (int32_t i = 0; i < kPageCount; ++i) tabs_.add_page(kPageTitles[i], pages[i]);
}

ReadingView& BibleReader::page_view(Page page) {
  switch (page) {
    case kDictionary: return dictionary_.pane.view;
    case kTopics: return topics_.pane.view;
    case kDevotions: return devotion_pane_.view;
    case kCompare: return compare_pane_.view;
    case kModules: return module_pane_.view;
    default: return commentary_pane_.view;
  }
}

void BibleReader::set_clock(const uint64_t* now_us) {
  UiGuard lock(this);
  for (Pane* pane : {&scripture_, &commentary_pane_, &devotion_pane_, &compare_pane_, &module_pane_, &dictionary_.pane, &topics_.pane}) pane->view.set_clock(now_us);
  for (ListView* list : {&hits_, &module_list_, &dictionary_.list, &topics_.list}) list->set_clock(now_us);
  books_.set_clock(now_us);
  note_.set_clock(now_us);
}

void BibleReader::set_file_system(filesystem::IFileSystem* files) {
  shut_down();
  Guard modules(modules_lock_);
  (void)save_note();
  for (Shelf* shelf : {&bible_, &commentary_, &devotions_, &compare_shelf_, &dictionary_.shelf, &topics_.shelf}) {
    shelf->module = nullptr;
    shelf->open_file.clear();
  }
  UniquePointer<Store> made = files ? UniquePointer<Store>::make(allocator(), allocator(), *files) : UniquePointer<Store>();
  {
    Guard notes(notes_lock_);
    store_ = util::move(made);
  }
  files_ = files;
  const bool shown = loaded_;
  loaded_ = false;
  __atomic_store_n(&cancel_, false, __ATOMIC_RELEASE);
  if (shown) start();
}

// --- The library and the modules ------------------------------------------------------------------------------------------------------------

void BibleReader::load() {
  Guard modules(modules_lock_);
  if (loaded_) return;
  if (!store_) {
    show_message(scripture_, "Bibles cannot be read because no disk is ready.");
    return;
  }
  loaded_ = true;
  settings_.load(allocator(), store_->files);
  {
    UiGuard lock(this);
    place_ = settings_.place.valid() ? settings_.place : Reference::to(1, 1, 1);
  }
  set_zoom(settings_.zoom);
  load_library();
}

BibleReader::Shelf& BibleReader::shelf_of(ModuleKind kind) {
  switch (kind) {
    case ModuleKind::Commentary: return commentary_;
    case ModuleKind::Dictionary: return dictionary_.shelf;
    case ModuleKind::Topics: return topics_.shelf;
    case ModuleKind::Devotions: return devotions_;
    default: return bible_;
  }
}

// The setting that remembers the module of a shelf.
String& BibleReader::remembered(const Shelf& shelf) {
  if (&shelf == &compare_shelf_) return settings_.compare;
  switch (shelf.kind) {
    case ModuleKind::Commentary: return settings_.commentary;
    case ModuleKind::Dictionary: return settings_.dictionary;
    case ModuleKind::Topics: return settings_.topics;
    case ModuleKind::Devotions: return settings_.devotions;
    default: return settings_.bible;
  }
}

void BibleReader::load_library() {
  if (!store_->library.refresh()) [[unlikely]] say("There is not enough memory to list all the modules.");
  for (Shelf* shelf : {&bible_, &commentary_, &devotions_, &compare_shelf_, &dictionary_.shelf, &topics_.shelf}) load_shelf(*shelf);
  fill_books();
  list_modules();
  show_all();
}

// Lists the modules of a kind in the shelf's box and opens the one shown last, else the first.
void BibleReader::load_shelf(Shelf& shelf) {
  const bible::Library& library = store_->library;
  int32_t chosen = -1;
  {
    UiGuard lock(this);
    shelf.box.clear_items();
    shelf.files.clear();
    const auto add = [&](StringView title, StringView file) {
      String name(allocator());
      if (!name.assign(file) || !shelf.files.push_back(util::move(name))) [[unlikely]] return;
      if (shelf.box.add_item(title) < 0) [[unlikely]] (void)shelf.files.remove_at(shelf.files.count() - 1);
    };
    if (&shelf == &compare_shelf_) add("All Bibles", StringView());
    for (uint32_t i = 0; i < library.count(); ++i) {
      const bible::LibraryEntry& entry = library.entry(i);
      if (entry.kind == shelf.kind && entry.status == ModuleStatus::Ok) add(entry.title.view(), entry.file.view());
    }
    for (uint64_t i = 0; i < shelf.files.count(); ++i)
      if (shelf.files[i].view().equals(remembered(shelf).view())) chosen = static_cast<int32_t>(i);
    if (chosen < 0 && shelf.files.count() != 0) chosen = 0;
    shelf.box.set_selected_index(chosen);
    shelf.box.set_enabled(shelf.files.count() != 0);
  }
  open_module(shelf, chosen >= 0 ? shelf.files[static_cast<uint64_t>(chosen)].view() : StringView());
}

// Opens a module of the shelf (none, for an empty name) in place of the one that is open.
void BibleReader::open_module(Shelf& shelf, StringView file) {
  if (shelf.module && shelf.open_file.view().equals(file)) return;
  shelf.module = nullptr;
  shelf.status = ModuleStatus::Ok;
  if (!shelf.open_file.assign(file)) [[unlikely]] {
    shelf.open_file.clear();
    shelf.status = ModuleStatus::OutOfMemory;
    return;
  }
  if (file.empty()) return;
  shelf.module = store_->library.open(file, &shelf.status);
  if (shelf.module && shelf.kind == ModuleKind::Bible && !shelf.module->load_contents()) [[unlikely]] {
    shelf.module = nullptr;
    shelf.status = ModuleStatus::Damaged;
  }
  if (shelf.module) (void)remembered(shelf).assign(file);
}

// Another module was chosen in the shelf's box.
void BibleReader::pick(Shelf& shelf) {
  Guard modules(modules_lock_);
  if (!store_) return;
  String file(allocator());
  {
    UiGuard lock(this);
    const int32_t index = shelf.box.selected_index();
    if (index < 0 || static_cast<uint64_t>(index) >= shelf.files.count() || !file.assign(shelf.files[static_cast<uint64_t>(index)].view())) return;
  }
  // (the box is also set by the program: the module is then open already)
  if (file.view().equals(shelf.open_file.view()) && (shelf.module || file.empty())) return;
  open_module(shelf, file.view());
  if (&shelf == &compare_shelf_) (void)settings_.compare.assign(file.view());
  if (&shelf == &bible_) {
    fill_books();
    show_all();
    return;
  }
  if (&shelf == &dictionary_.shelf || &shelf == &topics_.shelf) (&shelf == &topics_.shelf ? topics_ : dictionary_).shown.clear();
  mark_stale();
  refresh_page();
}

// Lets go of a module whose file is about to be replaced or deleted.
void BibleReader::close_module(StringView file) {
  for (Shelf* shelf : {&bible_, &commentary_, &devotions_, &compare_shelf_, &dictionary_.shelf, &topics_.shelf}) {
    if (!shelf->open_file.view().equals(file)) continue;
    shelf->module = nullptr;
    shelf->open_file.clear();
  }
}

void BibleReader::list_modules() {
  const bible::Library& library = store_->library;
  UiGuard lock(this);
  module_list_.clear_items();
  for (uint32_t i = 0; i < library.count(); ++i) {
    const bible::LibraryEntry& entry = library.entry(i);
    const StringView cells[3] = {entry.title.empty() ? entry.file.view() : entry.title.view(), entry.status == ModuleStatus::Ok ? StringView(bible::module_kind_name(entry.kind)) : StringView("Not readable"),
                                 entry.file.view()};
    if (module_list_.add_item(cells, 3, ItemIcon::Database) < 0) [[unlikely]] break;
  }
  update_buttons();
}

void BibleReader::show_module_info() {
  Guard modules(modules_lock_);
  int32_t chosen = -1;
  {
    UiGuard lock(this);
    chosen = module_list_.selected_item();
    update_buttons();
  }
  if (!store_ || chosen < 0 || static_cast<uint32_t>(chosen) >= store_->library.count()) {
    show_message(module_pane_, store_ && store_->library.count() != 0 ? StringView("Choose a module to read what it says about itself.")
                                                                      : StringView("No modules have been added yet. Modules are files in the format of e-Sword: Bibles, commentaries, dictionaries, topic files and "
                                                                                   "devotionals."),
                 store_ ? StringView("Add a module...") : StringView());
    return;
  }
  const bible::LibraryEntry& entry = store_->library.entry(static_cast<uint32_t>(chosen));
  ModuleStatus status = entry.status;
  UniquePointer<bible::Module> module = status == ModuleStatus::Ok ? store_->library.open(entry.file.view(), &status) : UniquePointer<bible::Module>();
  if (!module) {
    show_message(module_pane_, bible::module_status_text(status));
    return;
  }
  show(module_pane_, [&](RichTextSink& sink, wordprocessor::Document&) {
    TextStyle heading = sink.base_style(), quiet = heading;
    heading.flags |= TextStyle::kBold;
    quiet.color = sink.style().quiet;
    sink.set_space_after(kHeadingSpace);
    const bible::ModuleDetails& details = module->details();
    if (!sink.add(details.title.view(), heading) || !sink.paragraph({}, true)) [[unlikely]] return false;
    if (!sink.add(bible::module_kind_name(module->kind()), quiet) || !sink.add(", ", quiet) || !sink.add(details.abbreviation.view(), quiet) || !sink.paragraph({}, true)) [[unlikely]] return false;
    return details.information.empty() || bible::read_markup(allocator(), details.information.view(), module->markup(), sink);
  });
}

// --- Showing --------------------------------------------------------------------------------------------------------------------------------

bible::RichTextStyle BibleReader::text_style() const {
  const Theme theme;   // (the desktop's colours: there is one theme)
  bible::RichTextStyle style;
  style.text = theme.text;
  style.background = theme.field;
  style.link = theme.information;
  style.quiet = bible::readable_color(theme.disabled_text, theme.field, theme.text);
  style.red = theme.error;
  style.red_letters = settings_.red_letters;
  style.strongs = settings_.strongs;
  style.notes = settings_.notes;
  return style;
}

// Empties a pane and lets `fill(sink, document)` write in it; it returns false if memory ran out.
template <typename Fill>
void BibleReader::show(Pane& pane, Fill&& fill) {
  UiGuard lock(this);
  pane.links.clear();
  wordprocessor::Document* document = pane.view.begin();
  if (document) {
    RichTextSink sink(document, &pane.links, text_style());
    if (!fill(sink, *document)) [[unlikely]] say("There is not enough memory to show all of the text.");
  }
  List<wordprocessor::Range> ranges(allocator());
  for (const bible::Link& link : pane.links.view())
    if (!ranges.push_back(link.range)) [[unlikely]] break;
  pane.view.show(ranges.view());
}

void BibleReader::show_message(Pane& pane, StringView text, StringView link) {
  pane.view.set_paragraph_cursor(false);   // (there is no verse to mark)
  show(pane, [&](RichTextSink& sink, wordprocessor::Document&) {
    sink.set_space_after(kHeadingSpace);
    if (!sink.add(text, sink.base_style())) [[unlikely]] return false;
    if (link.empty()) return true;
    TextStyle style = sink.base_style();
    style.color = sink.style().link;
    style.flags |= TextStyle::kUnderline;
    return sink.paragraph({}, true) && sink.add_link(link, LinkKind::Note, kAddModule, Reference(), style);
  });
}

void BibleReader::show_nothing_open(Pane& pane, const Shelf& shelf) {
  if (shelf.status != ModuleStatus::Ok) show_message(pane, bible::module_status_text(shelf.status));
  else show_message(pane, nothing_added(shelf.kind), "Add a module...");
}

void BibleReader::show_all() {
  show_chapter();
  show_place();
  mark_stale();
  refresh_page();
}

void BibleReader::show_chapter(bool keep_scroll) {
  note_mark_stale_ = false;
  if (!bible_.module) {
    chapter_on_view_ = Reference();
    verse_of_.clear();
    show_nothing_open(scripture_, bible_);
    return;
  }
  List<bible::VerseText> verses(allocator());
  List<uint16_t> noted(allocator());
  const Reference here = Reference::to(place_.book, place_.chapter);
  if (!bible_.module->chapter(here.book, here.chapter, &verses)) [[unlikely]] {
    chapter_on_view_ = Reference();
    verse_of_.clear();
    show_message(scripture_, "The chapter could not be read from the module. Its file may be damaged: remove the module and add it again.");
    return;
  }
  {
    Guard notes(notes_lock_);
    if (store_->notes.open()) (void)store_->notes.noted_verses(here.book, here.chapter, &noted);
  }
  String name(allocator());
  (void)bible::format_reference(here, &name);
  UiGuard lock(this);
  const int32_t scroll = scripture_.view.scroll_position();
  verse_of_.clear();
  show(scripture_, [&](RichTextSink& sink, wordprocessor::Document& document) {
    TextStyle number = sink.base_style(), heading = number, mark = number;
    heading.flags |= TextStyle::kBold;
    heading.size = static_cast<uint16_t>(heading.size + 8);
    number.color = mark.color = sink.style().quiet;
    number.size = mark.size = static_cast<uint16_t>(number.size * 3 / 4);
    mark.color = sink.style().link;
    const auto note_mark = [&](uint16_t verse) {
      for (const uint16_t n : noted.view())
        if (n == verse) return sink.add(" ", mark) && sink.add_link("[note]", LinkKind::Note, kStudyNote, Reference::to(here.book, here.chapter, verse), mark);
      return true;
    };
    const auto belongs_to = [&](uint32_t from, uint16_t verse) {
      while (verse_of_.count() < document.paragraph_count())
        if (!verse_of_.push_back(verse)) [[unlikely]] return false;
      for (uint64_t i = from; i < verse_of_.count(); ++i) verse_of_[i] = verse;
      return true;
    };
    sink.set_space_after(kHeadingSpace);
    if (!sink.add(name.view(), heading) || !note_mark(0) || !belongs_to(0, 0)) [[unlikely]] return false;
    sink.set_space_after(kVerseSpace);
    if (verses.count() == 0) return sink.paragraph({}, true) && sink.add("This Bible does not have the chapter.", sink.base_style()) && belongs_to(1, 0);
    String digits(allocator());
    for (const bible::VerseText& verse : verses.view()) {
      if (!sink.paragraph({}, false)) [[unlikely]] return false;
      const uint32_t first = document.paragraph_count() - 1;
      digits.clear();
      if (verse.verse != 0 && !(digits.append_uint(verse.verse) && digits.push_back(' ') && sink.add(digits.view(), number))) [[unlikely]] return false;
      if (!bible::read_markup(allocator(), verse.text.view(), bible_.module->markup(), sink)) [[unlikely]] return false;
      if (verse.verse != 0 && !note_mark(verse.verse)) [[unlikely]] return false;
      if (!belongs_to(first, verse.verse)) [[unlikely]] return false;
    }
    return true;
  });
  chapter_on_view_ = here;
  scripture_.view.set_paragraph_cursor(verses.count() != 0);
  if (keep_scroll) scripture_.view.set_scroll_position(scroll);
}

// Marks the verse and tells the rest of the window where the reader is.
void BibleReader::show_place() {
  String text(allocator()), chapter(allocator()), title(allocator());
  (void)bible::format_reference(place_, &text);
  (void)bible::format_reference(Reference::to(place_.book, place_.chapter), &chapter);
  UiGuard lock(this);
  const uint32_t current = scripture_.view.current_paragraph();
  if (current >= verse_of_.count() || verse_of_[current] != place_.verse) {
    // (the last verse before the one asked for, where the Bible does not have that)
    uint64_t at = 0;
    for (uint64_t i = 0; i < verse_of_.count(); ++i)
      if (verse_of_[i] <= place_.verse && (at == 0 || verse_of_[i] != verse_of_[at])) at = i;
    if (verse_of_.count() != 0) scripture_.view.set_current_paragraph(static_cast<uint32_t>(at));
  }
  address_.set_text(text.view());
  if (!chapter_on_view_.valid()) set_title("Bible");
  else if (format_message(&title, "%1 - Bible", chapter.view())) set_title(title.view());
  // The chapter in the tree.
  for (uint32_t b = 0; b < books_.child_count(-1); ++b) {
    const int32_t node = books_.child_at(-1, b);
    if (books_.node_tag(node) != tag_of(place_.book, 0)) continue;
    fill_chapters(node);
    for (uint32_t c = 0; c < books_.child_count(node); ++c) {
      const int32_t child = books_.child_at(node, c);
      if (books_.node_tag(child) == tag_of(place_.book, place_.chapter) && books_.selected() != child) books_.select(child);
    }
  }
  update_buttons();
}

void BibleReader::fill_books() {
  UiGuard lock(this);
  books_.clear();
  for (uint32_t book = 1; book <= bible::kBookCount; ++book) {
    if (!bible_.module || chapters_of(bible_.module.get(), book) == 0) continue;
    const int32_t node = books_.add_node(-1, bible::book_info(book)->name, tag_of(book, 0), ItemIcon::Folder);
    if (node < 0) [[unlikely]] return;
    books_.set_has_children(node, true);
  }
}

void BibleReader::fill_chapters(int32_t node) {
  if (node < 0 || books_.child_count(node) != 0) return;
  const uint32_t book = books_.node_tag(node) >> 16;
  String text(allocator());
  for (uint32_t c = 1; c <= chapters_of(bible_.module.get(), book); ++c) {
    if (!bible::format_reference(Reference::to(static_cast<uint8_t>(book), static_cast<uint16_t>(c)), &text) || books_.add_node(node, text.view(), tag_of(book, c)) < 0) [[unlikely]] return;
  }
}

void BibleReader::chapters_wanted() {
  Guard modules(modules_lock_);
  UiGuard lock(this);
  for (int32_t node = books_.unfilled_node(); node >= 0; node = books_.unfilled_node()) {
    fill_chapters(node);
    if (books_.child_count(node) == 0) books_.set_has_children(node, false);
  }
}

// Brings the page in front up to date.
void BibleReader::refresh_page() {
  Guard modules(modules_lock_);
  if (!store_ || !loaded_) return;
  const int32_t page = tabs_.selected_page();
  if (page < 0 || page >= kPageCount || !stale_[page]) return;
  stale_[page] = false;
  switch (page) {
    case kCommentary: show_commentary(); break;
    case kDictionary: show_topics(dictionary_); break;
    case kTopics: show_topics(topics_); break;
    case kDevotions: show_devotion(); break;
    case kCompare: show_comparison(); break;
    case kNotes: show_note(); break;
    case kModules: show_module_info(); break;
    default: break;
  }
}

void BibleReader::show_commentary() {
  if (!commentary_.module) {
    show_nothing_open(commentary_pane_, commentary_);
    return;
  }
  List<bible::Comment> comments(allocator());
  String text(allocator()), name(allocator());
  if (!commentary_.module->comments(place_, &comments)) [[unlikely]] {
    show_message(commentary_pane_, "The commentary could not be read. Its file may be damaged: remove the module and add it again.");
    return;
  }
  if (comments.count() == 0) {
    if (bible::format_reference(place_, &name) && format_message(&text, "This commentary says nothing about %1.", name.view())) show_message(commentary_pane_, text.view());
    return;
  }
  show(commentary_pane_, [&](RichTextSink& sink, wordprocessor::Document&) {
    TextStyle heading = sink.base_style();
    heading.flags |= TextStyle::kBold;
    sink.set_space_after(kVerseSpace);
    bool first = true;
    for (const bible::Comment& comment : comments.view()) {
      const bool whole_book = comment.reference.chapter == 0;
      const bible::BookInfo* info = bible::book_info(comment.reference.book);
      if (whole_book ? !(info && name.assign(info->name)) : !bible::format_reference(comment.reference, &name)) [[unlikely]] return false;
      if (!first && !sink.paragraph({}, true)) [[unlikely]] return false;
      first = false;
      if (!sink.add(name.view(), heading) || !sink.paragraph({}, true) || !bible::read_markup(allocator(), comment.text.view(), commentary_.module->markup(), sink)) [[unlikely]] return false;
    }
    return true;
  });
}

// The headwords that begin with what was typed.
void BibleReader::show_topics(Lexicon& lexicon) {
  if (!lexicon.shelf.module) {
    {
      UiGuard lock(this);
      lexicon.list.clear_items();
    }
    show_nothing_open(lexicon.pane, lexicon.shelf);
    return;
  }
  String prefix(allocator());
  {
    UiGuard lock(this);
    if (!prefix.assign(lexicon.word.text())) [[unlikely]] return;
  }
  List<String> topics(allocator());
  if (!lexicon.shelf.module->topics(prefix.view().trimmed(), &topics)) [[unlikely]] say("The entries could not be read. The module may be damaged.");
  {
    UiGuard lock(this);
    lexicon.list.clear_items();
    for (const String& topic : topics.view()) {
      const StringView cell = topic.view();
      if (lexicon.list.add_item(&cell, 1, ItemIcon::File) < 0) [[unlikely]] break;
    }
  }
  if (lexicon.shown.empty()) show_message(lexicon.pane, "Type the beginning of a word, or choose an entry in the list.");
}

void BibleReader::show_entry(Lexicon& lexicon, StringView word) {
  if (!lexicon.shelf.module) return;
  String text(allocator()), message(allocator());
  bool found = false;
  if (!lexicon.shelf.module->entry(word, &text, &found)) [[unlikely]] {
    show_message(lexicon.pane, "The entry could not be read. The module may be damaged: remove it and add it again.");
    return;
  }
  if (!found) {
    lexicon.shown.clear();
    if (format_message(&message, "There is no entry for \"%1\".", word)) show_message(lexicon.pane, message.view());
    return;
  }
  if (!lexicon.shown.assign(word)) [[unlikely]] lexicon.shown.clear();
  show(lexicon.pane, [&](RichTextSink& sink, wordprocessor::Document&) {
    TextStyle heading = sink.base_style();
    heading.flags |= TextStyle::kBold;
    sink.set_space_after(kVerseSpace);
    return sink.add(word, heading) && sink.paragraph({}, true) && bible::read_markup(allocator(), text.view(), lexicon.shelf.module->markup(), sink);
  });
}

void BibleReader::show_devotion() {
  if (!date_known_ && !read_today()) date_ = Date{2000, 1, 1};   // (no clock: the year is not shown)
  date_known_ = true;
  String text(allocator()), number(allocator()), day(allocator());
  (void)(number.append_int(date_.day) && format_message(&day, " %1 %2", kMonths[date_.month - 1], number.view()));
  {
    UiGuard lock(this);
    day_.set_text(day.view());
    for (Button* button : {&previous_day_, &today_, &next_day_}) button->set_enabled(devotions_.module != nullptr);
  }
  if (!devotions_.module) {
    show_nothing_open(devotion_pane_, devotions_);
    return;
  }
  if (!devotions_.module->devotion(static_cast<uint32_t>(date_.month), static_cast<uint32_t>(date_.day), &text)) [[unlikely]] {
    show_message(devotion_pane_, "The devotional could not be read. The module may be damaged: remove it and add it again.");
    return;
  }
  if (text.empty()) {
    show_message(devotion_pane_, "The devotional has nothing for this day.");
    return;
  }
  show(devotion_pane_, [&](RichTextSink& sink, wordprocessor::Document&) {
    sink.set_space_after(kVerseSpace);
    return bible::read_markup(allocator(), text.view(), devotions_.module->markup(), sink);
  });
}

// The verse in every Bible, or the chapter in the Bible that was chosen.
void BibleReader::show_comparison() {
  if (!bible_.module) {
    show_nothing_open(compare_pane_, bible_);
    return;
  }
  if (!compare_shelf_.module && compare_shelf_.status != ModuleStatus::Ok) {
    show_nothing_open(compare_pane_, compare_shelf_);
    return;
  }
  const bible::Library& library = store_->library;
  String name(allocator()), digits(allocator());
  (void)bible::format_reference(compare_shelf_.module ? Reference::to(place_.book, place_.chapter) : place_, &name);
  // What is to be shown is read first: the window stays alive while the files are.
  struct Version {
    explicit Version(allocators::IAllocator& a) : title(a), verses(a) {}
    String title;
    List<bible::VerseText> verses;
    bible::MarkupKind markup = bible::MarkupKind::Rtf;
  };
  List<UniquePointer<Version>> versions(allocator());
  const auto read = [&](bible::Module& module) {
    UniquePointer<Version> version = UniquePointer<Version>::make(allocator(), allocator());
    if (!version || !version->title.assign(module.details().title.view())) [[unlikely]] return false;
    version->markup = module.markup();
    if (!module.chapter(place_.book, place_.chapter, &version->verses)) [[unlikely]] version->verses.clear();   // (shown as a Bible without the verse)
    return versions.push_back(util::move(version));
  };
  bool complete = true;
  if (compare_shelf_.module) {
    complete = read(*compare_shelf_.module);
  } else {
    for (uint32_t i = 0; i < library.count() && complete; ++i) {
      const bible::LibraryEntry& entry = library.entry(i);
      if (entry.kind != ModuleKind::Bible || entry.status != ModuleStatus::Ok) continue;
      if (entry.file.view().equals(bible_.open_file.view())) {
        complete = read(*bible_.module);
        continue;
      }
      ModuleStatus status = ModuleStatus::Ok;
      UniquePointer<bible::Module> module = library.open(entry.file.view(), &status);
      if (module) complete = read(*module);
    }
  }
  const bool all = !compare_shelf_.module;
  show(compare_pane_, [&](RichTextSink& sink, wordprocessor::Document&) {
    TextStyle heading = sink.base_style(), number = heading;
    heading.flags |= TextStyle::kBold;
    number.color = sink.style().quiet;
    number.size = static_cast<uint16_t>(number.size * 3 / 4);
    sink.set_space_after(kVerseSpace);
    if (!sink.add(name.view(), heading)) [[unlikely]] return false;
    for (const UniquePointer<Version>& version : versions.view()) {
      if (!sink.paragraph({}, true) || !sink.add(version->title.view(), heading)) [[unlikely]] return false;
      bool any = false;
      for (const bible::VerseText& verse : version->verses.view()) {
        if (all && verse.verse != place_.verse) continue;
        any = true;
        digits.clear();
        if (!sink.paragraph({}, true)) [[unlikely]] return false;
        if (!all && verse.verse != 0 && !(digits.append_uint(verse.verse) && digits.push_back(' ') && sink.add(digits.view(), number))) [[unlikely]] return false;
        if (!bible::read_markup(allocator(), verse.text.view(), version->markup, sink)) [[unlikely]] return false;
      }
      if (!any && !(sink.paragraph({}, true) && sink.add(all ? StringView("This Bible does not have the verse.") : StringView("This Bible does not have the chapter."), number))) [[unlikely]] return false;
    }
    return complete;
  });
}

// --- Notes ----------------------------------------------------------------------------------------------------------------------------------

// Puts the note on the place into the editor. The note that was there has been saved.
void BibleReader::show_note() {
  if (note_place_ == place_ && note_place_.valid()) return;
  String rtf(allocator()), name(allocator()), label(allocator());
  bool readable = false;
  {
    Guard notes(notes_lock_);
    readable = store_->notes.open() && store_->notes.read(place_, &rtf);
  }
  (void)(bible::format_reference(place_, &name) && format_message(&label, "Note on %1", name.view()));
  struct Content {
    StringView rtf;
    allocators::IAllocator& allocator;
  } content{rtf.view(), allocator()};
  UiGuard lock(this);
  const DocumentView::Status loaded = note_.load(
      [](void* context, wordprocessor::Document* document) {
        const auto* c = static_cast<const Content*>(context);
        bible::RichTextStyle style;   // (on paper, like every document)
        style.size = TextStyle::kDefaultSize;
        style.family = wordprocessor::FontFamily::Sans;
        style.keep_sizes = true;
        List<bible::Link> links(c->allocator);
        RichTextSink sink(document, &links, style);
        return bible::read_markup(c->allocator, c->rtf, bible::MarkupKind::Rtf, sink);
      },
      &content);
  // (a note that could not be read is not offered for editing: saving would lose it)
  const bool usable = readable && loaded == DocumentView::Status::Ok;
  note_place_ = usable ? place_ : Reference();
  note_had_text_ = !rtf.empty();
  note_.set_enabled(usable);
  note_label_.set_text(usable ? label.view() : StringView("The notes cannot be read. The disk may be full or write-protected."));
  update_buttons();
}

bool BibleReader::save_note() {
  UiGuard lock(this);
  if (!note_.modified() || !note_place_.valid()) return true;
  String text(allocator()), rtf(allocator());
  if (!note_.document().text(&text)) [[unlikely]] return false;
  const bool has_text = !text.view().trimmed().empty();
  if (has_text && !bible::write_rtf_fragment(note_.document(), &rtf)) [[unlikely]] return false;
  {
    Guard notes(notes_lock_);
    if (!store_ || !store_->notes.write(note_place_, rtf.view())) [[unlikely]] return false;
  }
  note_.mark_saved();
  if (has_text != note_had_text_) note_mark_stale_ = true;
  note_had_text_ = has_text;
  update_buttons();
  return true;
}

void BibleReader::save_note_now() {
  Guard modules(modules_lock_);
  if (!save_note()) {
    notify(NoticeKind::Error, "The note could not be saved. The disk may be full or write-protected. Free some space and choose Save Note again.");
    return;
  }
  say("The note was saved.");
  if (note_mark_stale_) {
    show_chapter(true);
    show_place();
  }
}

void BibleReader::note_edited() {
  UiGuard lock(this);
  const TextStyle style = note_.text_style();
  bold_.set_checked(style.bold());
  italic_.set_checked(style.italic());
  underline_.set_checked(style.underline());
  update_buttons();
}

// A tool's picture alone does not say what it does: the status line names it.
void BibleReader::note_tools() {
  for (ToolButton* tool : {&bold_, &italic_, &underline_}) {
    if (!tool->wants_hint()) continue;
    say(tool->name());
    return;
  }
  say(StringView());
}

// --- Going about ----------------------------------------------------------------------------------------------------------------------------

bool BibleReader::go_to(const Reference& place, bool remember) {
  Guard modules(modules_lock_);
  return go_to_locked(place, remember);
}

bool BibleReader::go_to_locked(const Reference& place, bool remember) {
  if (!store_ || !loaded_ || !place.valid() || !bible::book_info(place.book) || place.chapter == 0 || place.chapter > bible::kMaxChapter || place.verse > bible::kMaxVerse) return false;
  const Reference target = Reference::to(place.book, place.chapter, place.verse);
  if (target == place_ && chapter_on_view_.valid()) {
    show_place();
    return true;
  }
  if (!save_note()) {
    notify(NoticeKind::Error, "The note could not be saved, so its verse stays open. The disk may be full or write-protected. Free some space and try again.");
    return false;
  }
  {
    UiGuard lock(this);
    if (remember) {
      if (back_.count() >= kMaxHistory) (void)back_.remove_at(0);
      (void)back_.push_back(place_);   // (without memory, Back goes one place less)
      forward_.clear();
    }
    place_ = target;
  }
  const bool same_chapter = chapter_on_view_.book == target.book && chapter_on_view_.chapter == target.chapter;
  if (!same_chapter || note_mark_stale_) show_chapter(same_chapter);
  show_place();
  stale_[kCommentary] = stale_[kCompare] = stale_[kNotes] = true;
  refresh_page();
  return true;
}

bool BibleReader::go_to_text(StringView text) {
  Reference place;
  if (!bible::parse_reference(text.trimmed(), &place)) {
    notify(NoticeKind::Information, "\"%1\" is not a place in the Bible. Type a book, a chapter and a verse, such as John 3:16.", text.trimmed().first(text.trimmed().size() < 40 ? text.trimmed().size() : 40));
    return false;
  }
  if (place.verse == 0) place.verse = 1;
  return go_to(place);
}

void BibleReader::address_entered() {
  String text(allocator());
  {
    UiGuard lock(this);
    if (!text.assign(address_.text())) [[unlikely]] return;
  }
  if (text.view().trimmed().empty() || !go_to_text(text.view())) return;
  UiGuard lock(this);
  if (Window* w = window()) w->set_focus(&scripture_.view);
}

void BibleReader::go_back() {
  Guard modules(modules_lock_);
  if (back_.count() == 0) return;
  const Reference here = place_, target = back_[back_.count() - 1];
  if (!go_to_locked(target, false)) return;
  UiGuard lock(this);
  (void)back_.remove_at(back_.count() - 1);
  (void)forward_.push_back(here);
  update_buttons();
}

void BibleReader::go_forward() {
  Guard modules(modules_lock_);
  if (forward_.count() == 0) return;
  const Reference here = place_, target = forward_[forward_.count() - 1];
  if (!go_to_locked(target, false)) return;
  UiGuard lock(this);
  (void)forward_.remove_at(forward_.count() - 1);
  (void)back_.push_back(here);
  update_buttons();
}

// The chapter after this one, or before it, also in the next book that the Bible has.
void BibleReader::step_chapter(int32_t step) {
  Guard modules(modules_lock_);
  int32_t book = place_.book, chapter = place_.chapter + step;
  if (chapter < 1 || static_cast<uint32_t>(chapter) > chapters_of(bible_.module.get(), static_cast<uint32_t>(book))) {
    for (book += step; book >= 1 && book <= bible::kBookCount && chapters_of(bible_.module.get(), static_cast<uint32_t>(book)) == 0;) book += step;
    if (book < 1 || book > bible::kBookCount) {
      say(step > 0 ? "This is the last chapter." : "This is the first chapter.");
      return;
    }
    chapter = step > 0 ? 1 : static_cast<int32_t>(chapters_of(bible_.module.get(), static_cast<uint32_t>(book)));
  }
  (void)go_to_locked(Reference::to(static_cast<uint8_t>(book), static_cast<uint16_t>(chapter), 1), true);
}

void BibleReader::verse_chosen() {
  Guard modules(modules_lock_);
  uint16_t verse = 0;
  {
    UiGuard lock(this);
    const uint32_t paragraph = scripture_.view.current_paragraph();
    if (paragraph >= verse_of_.count()) return;
    verse = verse_of_[paragraph];
  }
  if (verse == place_.verse) return;
  if (!go_to_locked(Reference::to(place_.book, place_.chapter, verse), false)) show_place();   // (the mark goes back to the verse that stays open)
}

void BibleReader::book_chosen() {
  uint32_t tag = 0;
  {
    UiGuard lock(this);
    tag = books_.node_tag(books_.selected());
  }
  const uint32_t book = tag >> 16, chapter = tag & 0xFFFF;
  if (chapter == 0) return;   // (a book opens and closes; its chapters are the places to go to)
  Guard modules(modules_lock_);
  if (book == place_.book && chapter == place_.chapter) return;
  (void)go_to_locked(Reference::to(static_cast<uint8_t>(book), static_cast<uint16_t>(chapter), 1), true);
}

void BibleReader::show_page(Page page) {
  {
    UiGuard lock(this);
    tabs_.select_page(page);
  }
  refresh_page();
  if (page == kModules) maybe_fetch_catalog();
}

void BibleReader::on_link(void* pane, Control&) {
  auto* p = static_cast<Pane*>(pane);
  BibleReader& reader = p->owner;
  bible::Link link(reader.allocator());
  {
    UiGuard lock(&reader);
    const uint32_t index = p->view.followed_link();
    if (index >= p->links.count()) return;
    const bible::Link& followed = p->links[index];
    link.kind = followed.kind;
    link.reference = followed.reference;
    if (!link.target.assign(followed.target.view())) [[unlikely]] return;
  }
  reader.follow(link);
}

void BibleReader::follow(const bible::Link& link) {
  switch (link.kind) {
    case LinkKind::Verse: {
      Reference place = link.reference;
      if (place.verse == 0) place.verse = 1;
      (void)go_to(place);
      break;
    }
    case LinkKind::Strong:
    case LinkKind::Morphology: look_up(link.target.view()); break;
    case LinkKind::Note:
      if (link.target.view().equals(kAddModule)) {
        ask_add_module();
      } else if (link.target.view().equals(kStudyNote)) {
        if (go_to(link.reference, false)) show_page(kNotes);
      } else {
        show_bible_note(link.target.view());
      }
      break;
  }
}

// A note of the Bible's own, on the chapter on view.
void BibleReader::show_bible_note(StringView id) {
  String markup(allocator()), text(allocator()), title(allocator()), name(allocator());
  {
    Guard modules(modules_lock_);
    if (!bible_.module || !bible_.module->note(place_.book, place_.chapter, id, &markup)) [[unlikely]] return;
    bible::PlainTextSink sink(&text);
    if (!bible::read_markup(allocator(), markup.view(), bible_.module->markup(), sink)) [[unlikely]] return;
    (void)(bible::format_reference(Reference::to(place_.book, place_.chapter), &name) && format_message(&title, "Note on %1", name.view()));
  }
  const StringView shown = text.view().trimmed().empty() ? StringView("The Bible has no text for this note.") : text.view().trimmed();
  if (!NoticeDialog::post(notices_, manager(), NoticeKind::Information, shown, title.view())) say(shown);
}

void BibleReader::look_up(StringView word) {
  Guard modules(modules_lock_);
  const StringView wanted = word.trimmed();
  if (!store_ || wanted.empty()) return;
  show_page(kDictionary);
  if (dictionary_.shelf.files.count() == 0) {
    show_nothing_open(dictionary_.pane, dictionary_.shelf);
    return;
  }
  String text(allocator());
  bool found = false;
  if (dictionary_.shelf.module && !dictionary_.shelf.module->entry(wanted, &text, &found)) [[unlikely]] found = false;
  for (uint64_t i = 0; i < dictionary_.shelf.files.count() && !found; ++i) {
    const StringView file = dictionary_.shelf.files[i].view();
    if (file.equals(dictionary_.shelf.open_file.view())) continue;
    ModuleStatus status = ModuleStatus::Ok;
    UniquePointer<bible::Module> other = store_->library.open(file, &status);
    if (!other || !other->entry(wanted, &text, &found) || !found) continue;
    other = nullptr;
    open_module(dictionary_.shelf, file);
    {
      UiGuard lock(this);
      dictionary_.shelf.box.set_selected_index(static_cast<int32_t>(i));
    }
    show_topics(dictionary_);
  }
  show_entry(dictionary_, wanted);
}

void BibleReader::look_up_selection() {
  String word(allocator());
  {
    UiGuard lock(this);
    if (!active_view().selected_text(&word)) return;
  }
  look_up(word.view());
}

void BibleReader::dictionary_typed() {
  Guard modules(modules_lock_);
  if (store_ && loaded_) show_topics(dictionary_);
}
void BibleReader::topics_typed() {
  Guard modules(modules_lock_);
  if (store_ && loaded_) show_topics(topics_);
}
void BibleReader::dictionary_picked() { topic_chosen(dictionary_); }
void BibleReader::topic_picked() { topic_chosen(topics_); }
void BibleReader::dictionary_entered() { word_entered(dictionary_); }
void BibleReader::topic_entered() { word_entered(topics_); }

void BibleReader::topic_chosen(Lexicon& lexicon) {
  Guard modules(modules_lock_);
  String topic(allocator());
  {
    UiGuard lock(this);
    const int32_t item = lexicon.list.selected_item();
    if (item < 0 || !lexicon.list.item_text(static_cast<uint32_t>(item), 0, &topic)) return;
  }
  if (!topic.view().equals(lexicon.shown.view())) show_entry(lexicon, topic.view());
}

// Enter, or Look Up: the entry of that name, else the first that begins so.
void BibleReader::word_entered(Lexicon& lexicon) {
  Guard modules(modules_lock_);
  String word(allocator()), text(allocator());
  {
    UiGuard lock(this);
    if (!word.assign(lexicon.word.text())) [[unlikely]] return;
  }
  const StringView wanted = word.view().trimmed();
  if (wanted.empty() || !lexicon.shelf.module) return;
  bool found = false;
  if (lexicon.shelf.module->entry(wanted, &text, &found) && !found) {
    List<String> topics(allocator());
    if (lexicon.shelf.module->topics(wanted, &topics) && topics.count() != 0) {
      show_entry(lexicon, topics[0].view());
      return;
    }
  }
  show_entry(lexicon, wanted);
}

// --- Devotions ------------------------------------------------------------------------------------------------------------------------------

bool BibleReader::read_today() {
  const int64_t now = time_ ? time_(time_context_) : -1;
  if (now < 0) return false;
  date_ = date_from_days(day_of(now));
  return true;
}

void BibleReader::today() {
  Guard modules(modules_lock_);
  if (!store_) return;
  if (!read_today()) {
    say("The date is not known: the clock of this computer is not set.");
    return;
  }
  date_known_ = true;
  show_devotion();
}

void BibleReader::step_day(int32_t days) {
  Guard modules(modules_lock_);
  if (!store_) return;
  date_ = add_days(date_, days);
  show_devotion();
}

// --- Searching, and adding modules: beside the window ----------------------------------------------------------------------------------------

bool BibleReader::begin_work() {
  if (__atomic_exchange_n(&working_, true, __ATOMIC_ACQ_REL)) {
    say("Wait until the search or the copy under way has finished, or stop it first.");
    return false;
  }
  __atomic_store_n(&cancel_, false, __ATOMIC_RELEASE);
  return true;
}

void BibleReader::end_work() {
  UiGuard lock(this);
  __atomic_store_n(&working_, false, __ATOMIC_RELEASE);
  update_buttons();
}

void BibleReader::start_search() {
  {
    Guard modules(modules_lock_);
    if (!store_ || !loaded_) return;
    if (!bible_.module) {
      say("There is no Bible to search. Add one with File > Add Module.");
      return;
    }
    UiGuard lock(this);
    if (search_text_.text().trimmed().empty() || !begin_work()) return;
    job_.mode = static_cast<bible::SearchMode>(search_mode_.selected_index() < 0 ? 0 : search_mode_.selected_index());
    job_.whole_words = whole_words_.checked();
    constexpr struct {
      uint32_t first, last;
    } kRanges[] = {{1, bible::kBookCount}, {1, bible::kFirstNewTestamentBook - 1}, {bible::kFirstNewTestamentBook, bible::kCanonicalBooks}, {bible::kCanonicalBooks + 1, bible::kBookCount}};
    const int32_t range = search_range_.selected_index();
    const bool this_book = range < 0 || range > 3;
    job_.first = this_book ? place_.book : kRanges[range].first;
    job_.last = this_book ? place_.book : kRanges[range].last;
    if (!job_.text.assign(search_text_.text()) || !store_->library.path_of(bible_.open_file.view(), &job_.path)) [[unlikely]] {
      end_work();
      say("There is not enough memory to search.");
      return;
    }
    hits_.clear_items();
    hit_places_.clear();
    update_buttons();
  }
  worker_.post({&call<&BibleReader::run_search>, this}, *this, false);
}

// On the worker: with a Module of its own, so that reading goes on meanwhile.
void BibleReader::run_search() {
  List<bible::SearchHit> found(allocator());
  bible::SearchQuery query(allocator());
  bible::SearchStatus status = bible::SearchStatus::Failed;
  {
    bible::Module module(allocator(), store_->registry, store_->files);
    if (module.open(job_.path.view()) == ModuleStatus::Ok && module.load_contents() && query.set(job_.text.view(), job_.mode, job_.whole_words))
      status = bible::search_bible(allocator(), module, query, job_.first, job_.last, kMaxHits, this, &found);
  }
  UiGuard lock(this);
  String name(allocator()), count(allocator()), message(allocator());
  for (const bible::SearchHit& hit : found.view()) {
    if (!bible::format_reference(hit.reference, &name) || !hit_places_.push_back(hit.reference)) [[unlikely]] break;
    const StringView cells[2] = {name.view(), hit.text.view()};
    if (hits_.add_item(cells, 2, ItemIcon::File) < 0) [[unlikely]] break;
  }
  (void)count.append_uint(found.count());
  switch (status) {
    case bible::SearchStatus::Ok:
      if (found.count() == 0) (void)message.assign("No verse was found.");
      else if (found.count() == 1) (void)message.assign("One verse was found.");
      else (void)format_message(&message, "%1 verses were found.", count.view());
      break;
    case bible::SearchStatus::TooMany: (void)format_message(&message, "More than %1 verses were found; the first of them are shown. Search for more words, or in one book.", count.view()); break;
    case bible::SearchStatus::Stopped: (void)format_message(&message, "The search was stopped. Verses found until then: %1.", count.view()); break;
    default: (void)message.assign("The search could not be finished: the Bible could not be read to its end."); break;
  }
  end_work();
  say(message.view());
}

bool BibleReader::on_book(uint32_t book, uint64_t found) {
  if (__atomic_load_n(&cancel_, __ATOMIC_ACQUIRE)) return false;
  String count(allocator()), message(allocator());
  const bible::BookInfo* info = bible::book_info(book);
  if (info && count.append_uint(found) && format_message(&message, "Searching %1. Verses found: %2.", info->name, count.view())) say(message.view());
  return true;
}

void BibleReader::hit_chosen() {
  Reference place;
  {
    UiGuard lock(this);
    const int32_t item = hits_.selected_item();
    if (item < 0 || static_cast<uint64_t>(item) >= hit_places_.count()) return;
    place = hit_places_[static_cast<uint64_t>(item)];
  }
  if (!(place == place_)) (void)go_to(place);
}

void BibleReader::set_network(maps::IMapNetwork* network) {
  shut_down();
  UiGuard lock(this);
  network_ = network;
  offers_.clear();
  download_rows_.clear();
  download_list_.clear_items();
  catalog_loaded_ = false;
  catalog_tried_ = false;
  update_buttons();
}

void BibleReader::ask_add_module() {
  WindowManager* m = manager();
  if (!file_dialog_ || !m || !store_) return;
  (void)file_dialog_->show(*m, FileDialog::Mode::Open, "Add Module", kModuleFilters, sizeof(kModuleFilters) / sizeof(kModuleFilters[0]), filesystem::layout::kDownloads, {&BibleReader::on_file_picked, this});
}

void BibleReader::on_file_picked(void* self, Control&) {
  auto* reader = static_cast<BibleReader*>(self);
  if (!reader->file_dialog_->accepted()) return;
  String path(reader->allocator());
  if (!path.assign(reader->file_dialog_->selected_path())) [[unlikely]] return;
  reader->add_module(path.view());
}

void BibleReader::add_module(StringView path) {
  load();   // (opened from the file explorer, the window may be new)
  Guard modules(modules_lock_);
  if (!store_ || !loaded_) return;
  const StringView leaf = leaf_of(path);
  const bible::LibraryEntry* there = store_->library.find(leaf);
  String own(allocator());
  if (store_->library.path_of(leaf, &own) && own.view().equals(path)) {
    // (one of the library's own files: it is only shown)
    if (!there) load_library();
    there = store_->library.find(leaf);
    if (!there || there->status != ModuleStatus::Ok) {
      notify(NoticeKind::Error, "\"%1\" could not be opened. %2", leaf, bible::module_status_text(there ? there->status : ModuleStatus::NotFound));
      return;
    }
    Shelf& shelf = shelf_of(there->kind);
    (void)remembered(shelf).assign(leaf);
    const ModuleKind kind = there->kind;
    load_library();
    if (kind != ModuleKind::Bible) show_page(kind == ModuleKind::Commentary ? kCommentary : kind == ModuleKind::Dictionary ? kDictionary : kind == ModuleKind::Topics ? kTopics : kDevotions);
    return;
  }
  if (there && manager()) {
    String line(allocator());
    if (!question_file_.assign(path) || !format_message(&line, "Replace \"%1\"?", leaf.first(leaf.size() < 32 ? leaf.size() : 32))) [[unlikely]] return;
    question_ = Question::Replace;
    ask_.set_texts("Add Module", line.view(), "A module with this file name is there already.", "Replace", "Cancel");
    ask_.set_default_choice(MessageDialog::Choice::Decline);
    if (!ask_.show(*manager())) question_ = Question::None;
    return;
  }
  start_import(path);
}

void BibleReader::start_import(StringView path) {
  if (!begin_work()) return;
  if (!job_.path.assign(path)) [[unlikely]] {
    end_work();
    return;
  }
  {
    UiGuard lock(this);
    update_buttons();
  }
  say("Reading the module.");
  worker_.post({&call<&BibleReader::run_import>, this}, *this, false);
}

// On the worker: the copy is made without any lock; then the library takes it in.
void BibleReader::run_import() {
  const StringView leaf = leaf_of(job_.path.view());
  ModuleStatus module = ModuleStatus::Ok;
  bible::ImportStatus status = store_->library.import(job_.path.view(), this, &module);
  ModuleKind kind = ModuleKind::None;
  {
    Guard modules(modules_lock_);
    if (status == bible::ImportStatus::Ok) {
      close_module(leaf);
      if (!store_->library.finish_import(leaf)) [[unlikely]] status = bible::ImportStatus::WriteFailed;
      (void)store_->library.refresh();
      const bible::LibraryEntry* entry = store_->library.find(leaf);
      if (entry && status == bible::ImportStatus::Ok) {
        kind = entry->kind;
        (void)remembered(shelf_of(kind)).assign(leaf);
      }
      load_library();   // (also after a failure: the module that was to be replaced is closed)
    }
    constexpr Page kPages[] = {kModules, kModules, kCommentary, kDictionary, kTopics, kDevotions};   // by kind
    if (kind != ModuleKind::None && kind != ModuleKind::Bible) show_page(kPages[static_cast<uint32_t>(kind)]);
  }
  String message(allocator());
  const char* problem = nullptr;
  switch (status) {
    case bible::ImportStatus::Ok: (void)format_message(&message, "\"%1\" was added.", leaf); break;
    case bible::ImportStatus::Stopped: (void)message.assign("The module was not added: the copy was stopped."); break;
    case bible::ImportStatus::Unreadable: problem = bible::module_status_text(module); break;
    case bible::ImportStatus::NoSpace: problem = "The disk is full. Free some space and try again."; break;
    case bible::ImportStatus::ReadFailed: problem = "The file could not be read to its end. Check the disk it is on."; break;
    case bible::ImportStatus::WriteFailed: problem = "It could not be written to the disk, which may be write-protected."; break;
    default: problem = "There is not enough memory. Close something you do not need and try again."; break;
  }
  if (problem) notify(NoticeKind::Error, "\"%1\" could not be added. %2", leaf, problem);
  end_work();
  say(problem ? StringView("No module was added.") : message.view());
}

bool BibleReader::on_copied(uint64_t done, uint64_t all) {
  if (__atomic_load_n(&cancel_, __ATOMIC_ACQUIRE)) return false;
  String percent(allocator()), message(allocator());
  if (percent.append_uint(all ? done * 100 / all : 100) && format_message(&message, "Copying the module: %1%%.", percent.view())) say(message.view());
  return true;
}

// --- Downloading from e-Sword's repository ---------------------------------------------------------------------------------------------------

void BibleReader::maybe_fetch_catalog() {
  Guard modules(modules_lock_);
  if (!store_ || !loaded_) return;
  {
    UiGuard lock(this);
    if (!network_ || catalog_loaded_ || catalog_tried_ || working()) return;
  }
  start_catalog();
}

void BibleReader::refresh_catalog() {
  Guard modules(modules_lock_);
  if (!store_ || !loaded_) return;
  {
    UiGuard lock(this);
    if (!network_) {
      say("No network connection is available to download modules.");
      return;
    }
  }
  start_catalog();
}

void BibleReader::start_catalog() {
  Guard modules(modules_lock_);
  if (!store_ || !loaded_) return;
  {
    UiGuard lock(this);
    if (!network_ || working()) return;
    worker_network_ = network_;
    catalog_tried_ = true;
    if (!begin_work()) return;
    update_buttons();
  }
  say("Reading the module list from e-Sword.");
  worker_.post({&call<&BibleReader::run_catalog>, this}, *this, false);
}

// On the worker: the network is read without any lock; the list is put in place under the UI lock.
void BibleReader::run_catalog() {
  String message(allocator()), error(allocator()), count(allocator());
  bible::Offers fetched(allocator());
  bible::DownloadStatus status = bible::DownloadStatus::Failed;
  if (worker_network_ && store_) {
    bible::Downloader downloader(allocator(), *worker_network_, store_->files);
    status = downloader.catalog(&cancel_, &fetched, &error);
  }
  uint32_t offered = 0;
  {
    UiGuard lock(this);
    if (status == bible::DownloadStatus::Ok) {
      if (offers_.swap(fetched)) {
        catalog_loaded_ = true;
        catalog_tried_ = true;
        update_download_list_locked();
        offered = static_cast<uint32_t>(offers_.count());
      } else {
        status = bible::DownloadStatus::OutOfMemory;
      }
    }
  }
  switch (status) {
    case bible::DownloadStatus::Ok:
      if (count.append_uint(offered) && format_message(&message, offered == 1 ? "One module is offered by e-Sword." : "%1 modules are offered by e-Sword.", count.view())) {}
      break;
    case bible::DownloadStatus::Stopped: (void)message.assign("The module list was not read: it was stopped."); break;
    case bible::DownloadStatus::OutOfMemory: (void)message.assign("There is not enough memory to read the module list."); break;
    default:
      if (!error.empty()) (void)format_message(&message, "The module list could not be read: %1.", error.view());
      else (void)message.assign("The module list could not be read.");
      break;
  }
  end_work();
  say(message.view());
}

void BibleReader::download_filter_changed() {
  {
    UiGuard lock(this);
    update_download_list_locked();
  }
  update_buttons();
}

void BibleReader::update_download_list_locked() {
  download_list_.clear_items();
  download_rows_.clear();
  if (offers_.count() == 0) return;
  String filter(allocator());
  if (!filter.assign(download_filter_.text().trimmed())) return;
  const int32_t chosen = download_kind_.selected_index();
  const ModuleKind wanted = chosen == 1   ? ModuleKind::Bible
                            : chosen == 2 ? ModuleKind::Commentary
                            : chosen == 3 ? ModuleKind::Dictionary
                            : chosen == 4 ? ModuleKind::Devotions
                            : chosen == 5 ? ModuleKind::Topics
                                          : ModuleKind::None;
  for (uint32_t i = 0; i < offers_.count(); ++i) {
    const bible::Offer& offer = *offers_[i];
    if (wanted != ModuleKind::None && offer.kind != wanted) continue;
    if (!offer_matches(offer, filter.view())) continue;
    String size(allocator());
    if (!format_size(offer.bytes, &size)) continue;
    const StringView cells[4] = {offer.title.view(), StringView(bible::module_kind_name(offer.kind)), offer.language.view(), size.view()};
    if (download_list_.add_item(cells, 4, ItemIcon::Database) < 0) break;
    if (!download_rows_.push_back(i)) {
      download_list_.clear_items();
      download_rows_.clear();
      break;
    }
  }
}

void BibleReader::rebuild_download_list() {
  UiGuard lock(this);
  update_download_list_locked();
  update_buttons();
}

void BibleReader::ask_download_module() {
  Guard modules(modules_lock_);
  WindowManager* m = manager();
  if (!store_ || !m || working()) return;
  show_page(kModules);
  String clash(allocator());
  uint32_t offer_index = 0;
  bool replace = false;
  {
    UiGuard lock(this);
    if (!network_) {
      say("No network connection is available to download modules.");
      return;
    }
    const int32_t row = download_list_.selected_item();
    if (row < 0 || static_cast<uint64_t>(row) >= download_rows_.count()) {
      say("Choose the module to download in the e-Sword list.");
      return;
    }
    offer_index = download_rows_[static_cast<uint64_t>(row)];
    if (offer_index >= offers_.count()) return;
    for (const bible::ModuleFile& file : offers_[offer_index]->files.view()) {
      if (!store_->library.find(file.name.view())) continue;
      if (!clash.assign(file.name.view())) return;
      replace = true;
      break;
    }
  }
  if (replace) {
    String line(allocator());
    if (!question_file_.assign(clash.view()) ||
        !format_message(&line, "Replace \"%1\"?", clash.view().first(clash.size() < 32 ? clash.size() : 32)))
      return;
    question_ = Question::ReplaceDownload;
    question_offer_ = offer_index;
    ask_.set_texts("Download Module", line.view(), "A module with this file name is there already. Downloading replaces it.", "Replace", "Cancel");
    ask_.set_default_choice(MessageDialog::Choice::Decline);
    if (!ask_.show(*m)) question_ = Question::None;
    return;
  }
  start_download(offer_index);
}

void BibleReader::start_download(uint32_t offer_index) {
  Guard modules(modules_lock_);
  if (!store_ || working()) return;
  {
    UiGuard lock(this);
    if (!network_ || offer_index >= offers_.count()) return;
    const bible::Offer& offer = *offers_[offer_index];
    if (offer.files.count() == 0) return;
    if (!begin_work()) return;
    job_.files.clear();
    bool ok = job_.title.assign(offer.title.view());
    for (const bible::ModuleFile& source : offer.files.view()) {
      if (!ok) break;
      bible::ModuleFile file(allocator());
      ok = file.url.assign(source.url.view()) && file.name.assign(source.name.view());
      file.bytes = source.bytes;
      if (ok) ok = job_.files.push_back(static_cast<bible::ModuleFile&&>(file));
    }
    if (!ok) {
      end_work();
      say("There is not enough memory to download the module.");
      return;
    }
    worker_network_ = network_;
    update_buttons();
  }
  say("Asking the server for the module.");
  worker_.post({&call<&BibleReader::run_download>, this}, *this, false);
}

// On the worker: each file streams into the modules folder, is checked, and takes its place under the modules lock.
void BibleReader::run_download() {
  const uint32_t count = static_cast<uint32_t>(job_.files.count());
  maps::IMapNetwork* network = worker_network_;
  String path(allocator()), error(allocator()), failed(allocator()), problem(allocator()), message(allocator());
  if (!network || !store_ || count == 0) {
    end_work();
    say("The module could not be downloaded.");
    return;
  }
  bible::Downloader downloader(allocator(), *network, store_->files);
  bible::DownloadStatus status = bible::DownloadStatus::Ok;
  bible::ImportStatus finish = bible::ImportStatus::Ok;
  ModuleStatus module_status = ModuleStatus::Ok;
  uint32_t added = 0, failed_at = count;
  for (uint32_t i = 0; i < count && status == bible::DownloadStatus::Ok; ++i) {
    const bible::ModuleFile& file = job_.files[i];
    if (!store_->library.staging_path(file.name.view(), &path)) {
      status = bible::DownloadStatus::OutOfMemory;
      failed_at = i;
      (void)failed.assign(file.name.view());
      break;
    }
    status = downloader.fetch(file, path.view(), i, count, &cancel_, this, &error);
    if (status != bible::DownloadStatus::Ok) {
      failed_at = i;
      (void)failed.assign(file.name.view());
      break;
    }
    Guard modules(modules_lock_);
    close_module(file.name.view());
    finish = store_->library.finish_download(file.name.view(), &module_status);
    if (finish != bible::ImportStatus::Ok) {
      failed_at = i;
      (void)failed.assign(file.name.view());
      break;
    }
    ++added;
    const bible::LibraryEntry* entry = store_->library.find(file.name.view());
    if (entry && entry->status == ModuleStatus::Ok) (void)remembered(shelf_of(entry->kind)).assign(file.name.view());
  }
  if (added > 0 || failed_at < count) {
    Guard modules(modules_lock_);
    load_library();
  }
  if (status == bible::DownloadStatus::Ok && finish == bible::ImportStatus::Ok && added == count) {
    String number(allocator());
    if (count == 1) (void)format_message(&message, "\"%1\" was downloaded and added.", job_.files[0].name.view());
    else if (number.append_uint(added)) (void)format_message(&message, "%1 modules were downloaded and added.", number.view());
    end_work();
    say(message.view());
    return;
  }
  if (status == bible::DownloadStatus::Stopped && finish == bible::ImportStatus::Ok) {
    if (added > 0) {
      String number(allocator());
      if (number.append_uint(added)) (void)format_message(&message, "The download was stopped. Modules added before that: %1.", number.view());
    } else {
      (void)message.assign("The download was stopped.");
    }
    end_work();
    say(message.view());
    return;
  }
  if (finish != bible::ImportStatus::Ok) {
    switch (finish) {
      case bible::ImportStatus::Unreadable: (void)problem.assign(bible::module_status_text(module_status)); break;
      case bible::ImportStatus::NoSpace: (void)problem.assign("The disk is full. Free some space and try again."); break;
      case bible::ImportStatus::WriteFailed: (void)problem.assign("It could not be written to the disk, which may be write-protected."); break;
      case bible::ImportStatus::Stopped: (void)problem.assign("The download was stopped."); break;
      default: (void)problem.assign("There is not enough memory. Close something you do not need and try again."); break;
    }
  } else {
    switch (status) {
      case bible::DownloadStatus::NoSpace: (void)problem.assign("There is not enough space for the file."); break;
      case bible::DownloadStatus::WriteFailed: (void)problem.assign("The file could not be written to the modules folder. The disk may be write-protected."); break;
      case bible::DownloadStatus::OutOfMemory: (void)problem.assign("There is not enough memory. Close something you do not need and try again."); break;
      case bible::DownloadStatus::Stopped: (void)problem.assign("The download was stopped."); break;
      default:
        if (!error.empty()) (void)format_message(&problem, "The server could not send it: %1.", error.view());
        else (void)problem.assign("The server could not send the file.");
        break;
    }
  }
  const StringView name = !failed.empty() ? failed.view() : failed_at < count ? job_.files[failed_at].name.view() : job_.files[0].name.view();
  String number(allocator());
  if (added > 0 && number.append_uint(added)) {
    (void)format_message(&message, "Some modules were downloaded before \"%1\" failed. Modules added: %2.", name, number.view());
  } else if (finish != bible::ImportStatus::Ok) {
    (void)format_message(&message, "\"%1\" could not be added.", name);
  } else {
    (void)format_message(&message, "\"%1\" could not be downloaded.", name);
  }
  end_work();
  if (finish != bible::ImportStatus::Ok) notify(NoticeKind::Error, "\"%1\" could not be added. %2", name, problem.view());
  else notify(NoticeKind::Error, "\"%1\" could not be downloaded. %2", name, problem.view());
  say(message.view());
}

bool BibleReader::on_downloaded(const bible::DownloadProgress& progress) {
  if (__atomic_load_n(&cancel_, __ATOMIC_ACQUIRE)) return false;
  String done(allocator()), total(allocator()), percent(allocator()), bits(allocator()), message(allocator());
  if (!format_size(progress.done, &done)) return true;
  if (progress.total) {
    if (!format_size(progress.total, &total)) return true;
    if (!percent.append_uint(progress.done > progress.total ? 100 : progress.done * 100 / progress.total)) return true;
    if (format_message(&bits, "%1 of %2", done.view(), total.view()) && format_message(&message, "Downloading %1: %2% (%3).", progress.file, percent.view(), bits.view())) say(message.view());
  } else if (format_message(&message, "Downloading %1: %2.", progress.file, done.view())) {
    say(message.view());
  }
  return true;
}

void BibleReader::ask_remove_module() {
  Guard modules(modules_lock_);
  WindowManager* m = manager();
  if (!store_ || !m || working()) return;
  show_page(kModules);
  UiGuard lock(this);
  const int32_t item = module_list_.selected_item();
  if (item < 0 || static_cast<uint32_t>(item) >= store_->library.count()) {
    say("Choose the module to remove in the list.");
    return;
  }
  String line(allocator());
  const StringView file = store_->library.entry(static_cast<uint32_t>(item)).file.view();
  if (!question_file_.assign(file) || !format_message(&line, "Remove \"%1\"?", file.first(file.size() < 32 ? file.size() : 32))) [[unlikely]] return;
  question_ = Question::Remove;
  ask_.set_texts("Remove Module", line.view(), "Its file is deleted from this computer.", "Remove", "Cancel");
  ask_.set_default_choice(MessageDialog::Choice::Decline);
  if (!ask_.show(*m)) question_ = Question::None;
}

void BibleReader::remove_module() {
  Guard modules(modules_lock_);
  if (!store_) return;
  close_module(question_file_.view());
  const bool removed = store_->library.remove(question_file_.view());
  load_library();
  if (removed) say("The module was removed.");
  else notify(NoticeKind::Error, "\"%1\" could not be removed. The disk may be write-protected.", question_file_.view());
}

void BibleReader::on_answer(void* self, Control&) {
  auto* reader = static_cast<BibleReader*>(self);
  const Question question = reader->question_;
  reader->question_ = Question::None;
  if (!reader->ask_.accepted()) return;
  switch (question) {
    case Question::Replace: reader->start_import(reader->question_file_.view()); break;
    case Question::ReplaceDownload: reader->start_download(reader->question_offer_); break;
    case Question::Remove: reader->remove_module(); break;
    case Question::CloseAnyway:
      reader->closing_ = true;
      reader->close();
      reader->closing_ = false;
      break;
    default: break;
  }
}

// --- The view -------------------------------------------------------------------------------------------------------------------------------

void BibleReader::set_zoom(uint32_t percent) {
  Guard modules(modules_lock_);
  settings_.zoom = percent < bible::Settings::kMinZoom ? bible::Settings::kMinZoom : percent > bible::Settings::kMaxZoom ? bible::Settings::kMaxZoom : percent;
  for (Pane* pane : {&scripture_, &commentary_pane_, &devotion_pane_, &compare_pane_, &module_pane_, &dictionary_.pane, &topics_.pane}) pane->view.set_zoom(settings_.zoom);
}

void BibleReader::toggle(bool& setting) {
  Guard modules(modules_lock_);
  {
    UiGuard lock(this);
    setting = !setting;
  }
  if (!store_ || !loaded_) return;
  show_chapter(true);
  show_place();
  mark_stale();
  for (Lexicon* lexicon : {&dictionary_, &topics_}) {
    String word(allocator());
    if (!lexicon->shown.empty() && word.assign(lexicon->shown.view())) show_entry(*lexicon, word.view());
  }
  refresh_page();
}

void BibleReader::focus_address() {
  UiGuard lock(this);
  address_.select_all();
  if (Window* w = window()) w->set_focus(&address_);
}

void BibleReader::focus_search() {
  show_page(kSearch);
  UiGuard lock(this);
  search_text_.select_all();
  if (Window* w = window()) w->set_focus(&search_text_);
}

// The text that Copy and Select All are about: the one with the focus, else the chapter.
ReadingView& BibleReader::active_view() {
  for (Pane* pane : {&commentary_pane_, &devotion_pane_, &compare_pane_, &module_pane_, &dictionary_.pane, &topics_.pane})
    if (pane->view.focused()) return pane->view;
  return scripture_.view;
}

void BibleReader::copy() {
  UiGuard lock(this);
  if (note_.focused()) (void)note_.copy_selection();
  else (void)active_view().copy();
}

void BibleReader::select_all() {
  UiGuard lock(this);
  if (note_.focused()) note_.select_all();
  else active_view().select_all();
}

// The verse's words with where they stand: "In the beginning ... (Genesis 1:1, KJV)"
void BibleReader::copy_verse() {
  Guard modules(modules_lock_);
  if (!bible_.module || place_.verse == 0) return;
  List<bible::VerseText> verses(allocator());
  String words(allocator()), name(allocator()), text(allocator());
  if (!bible_.module->chapter(place_.book, place_.chapter, &verses)) [[unlikely]] return;
  bible::PlainTextSink sink(&words);
  for (const bible::VerseText& verse : verses.view())
    if (verse.verse == place_.verse && !bible::read_markup(allocator(), verse.text.view(), bible_.module->markup(), sink)) [[unlikely]] return;
  if (!bible::format_reference(place_, &name) || !format_message(&text, "%1 (%2, %3)", words.view().trimmed(), name.view(), bible_.module->details().abbreviation.view())) [[unlikely]] return;
  UiGuard lock(this);
  kernel::Clipboard* shared = clipboard();
  if (shared && shared->set_text(text.view())) say("The verse was copied.");
}

void BibleReader::about() {
  constexpr StringView kAbout = "Bible reads the Bibles, commentaries, dictionaries, topic files and devotionals made for e-Sword, and keeps your study notes.";
  if (!NoticeDialog::post(notices_, manager(), NoticeKind::Information, kAbout, "About Bible")) say(kAbout);
}

void BibleReader::notify(NoticeKind kind, StringView pattern, StringView first, StringView second) {
  String message(allocator());
  if (!format_message(&message, pattern, first, second)) [[unlikely]] return;
  if (!NoticeDialog::post(notices_, manager(), kind, message.view(), "Bible")) say(message.view());
}

void BibleReader::exit_now() {
  if (close_requested()) close();
}

void BibleReader::save_settings() {
  Guard modules(modules_lock_);
  if (!store_ || !loaded_) return;
  settings_.place = place_;
  if (!bible::make_folders(store_->files) || !settings_.save(allocator(), store_->files)) [[unlikely]] say("The settings could not be saved. The disk may be full or write-protected.");
}

// (with the UI lock held: the note has a lock of its own, and the settings are left to the handler lane)
bool BibleReader::close_requested() {
  if (closing_) return true;
  if (ask_.showing()) return false;
  if (save_note()) {
    stop_work();
    post<&BibleReader::save_settings>();
    return true;
  }
  WindowManager* m = manager();
  if (!m) return true;
  question_ = Question::CloseAnyway;
  ask_.set_texts("Bible", "The note could not be saved.", "The disk may be full or write-protected.", "Close Without Saving", "Cancel");
  ask_.set_default_choice(MessageDialog::Choice::Decline);
  return !ask_.show(*m);
}

// What applies now. Reads only what the UI lock protects.
void BibleReader::update_buttons() {
  UiGuard lock(this);
  const bool busy = working(), reading = chapter_on_view_.valid();
  go_.set_enabled(reading);
  previous_.set_enabled(reading);
  next_.set_enabled(reading);
  search_go_.set_enabled(!busy && reading && !search_text_.text().trimmed().empty());
  search_stop_.set_enabled(busy);
  add_.set_enabled(!busy && files_);
  remove_.set_enabled(!busy && module_list_.selected_item() >= 0);
  if (menu_remove_) menu_remove_->set_enabled(remove_.enabled());
  const bool online = network_ != nullptr && files_ != nullptr;
  download_refresh_.set_enabled(!busy && online);
  download_filter_.set_enabled(online);
  download_kind_.set_enabled(online);
  download_.set_enabled(!busy && online && download_list_.selected_item() >= 0);
  download_stop_.set_enabled(busy);
  const bool writable = note_place_.valid();
  for (ToolButton* tool : {&bold_, &italic_, &underline_}) tool->set_enabled(writable);
  note_save_.set_enabled(writable && note_.modified());
}

void BibleReader::update_menus() {
  UiGuard lock(this);
  const bool busy = working(), reading = chapter_on_view_.valid();
  const ReadingView& view = active_view();
  const auto enable = [](MenuItem* item, bool enabled) {
    if (item) item->set_enabled(enabled);
  };
  const auto check = [](MenuItem* item, bool checked) {
    if (item) item->set_checked(checked);
  };
  enable(add_item_, !busy && files_);
  enable(remove_item_, !busy && module_list_.selected_item() >= 0);
  enable(save_note_item_, note_place_.valid() && note_.modified());
  enable(copy_item_, note_.focused() ? note_.has_selection() : view.can_copy());
  enable(select_item_, true);
  enable(copy_verse_item_, reading && place_.verse != 0);
  enable(menu_copy_verse_, reading && place_.verse != 0);
  enable(look_up_item_, view.has_selection());
  enable(menu_look_up_, scripture_.view.has_selection());
  enable(back_item_, back_.count() != 0);
  enable(forward_item_, forward_.count() != 0);
  enable(previous_item_, reading);
  enable(next_item_, reading);
  enable(zoom_in_item_, settings_.zoom < bible::Settings::kMaxZoom);
  enable(zoom_out_item_, settings_.zoom > bible::Settings::kMinZoom);
  check(strongs_item_, settings_.strongs);
  check(notes_item_, settings_.notes);
  check(red_item_, settings_.red_letters);
  for (int32_t i = 0; i < kPageCount; ++i) check(page_items_[i], tabs_.selected_page() == i);
}

// The keys of the menus, and Enter in the boxes. Runs with the UI lock held: everything is posted.
bool BibleReader::on_key(const KeyArgs& args) {
  namespace key = hardware::key;
  namespace modifier = hardware::modifier;
  constexpr uint8_t kPageUp = 0x4B, kPageDown = 0x4E;
  const bool ctrl = (args.modifiers & modifier::kControl) != 0, shift = (args.modifiers & modifier::kShift) != 0;
  const bool alt = (args.modifiers & (modifier::kLeftAlt | modifier::kRightAlt)) != 0;
  if (alt && !ctrl && !shift) {
    if (args.usage == key::kLeft) return post<&BibleReader::go_back>(), true;
    if (args.usage == key::kRight) return post<&BibleReader::go_forward>(), true;
  }
  if (ctrl && !alt) {
    switch (args.usage) {
      case key::kA + 2:                                                                             // C
        if (shift) return post<&BibleReader::copy_verse>(), true;
        break;
      case key::kA + 3: return post<&BibleReader::look_up_selection>(), true;                         // D
      case key::kA + 5: return post<&BibleReader::focus_search>(), true;                              // F
      case key::kA + 6: return post<&BibleReader::focus_address>(), true;                             // G
      case key::kA + 14: return post<&BibleReader::ask_add_module>(), true;                           // O
      case key::kA + 18: return post<&BibleReader::save_note_now>(), true;                            // S
      case kPageUp: return post<&BibleReader::previous_chapter>(), true;
      case kPageDown: return post<&BibleReader::next_chapter>(), true;
      case 0x2E: return post<&BibleReader::zoom_in>(), true;                                          // =
      case 0x2D: return post<&BibleReader::zoom_out>(), true;                                         // -
      case 0x27: return post<&BibleReader::zoom_actual>(), true;                                      // 0
      default: break;
    }
  }
  if (is_enter(args) && !ctrl && !alt) {
    if (address_.focused()) return post<&BibleReader::address_entered>(), true;
    if (search_text_.focused()) return search_go_.click(), true;
    if (dictionary_.word.focused()) return post<&BibleReader::dictionary_entered>(), true;
    if (topics_.word.focused()) return post<&BibleReader::topic_entered>(), true;
  }
  return Frame::on_key(args);
}

}  // namespace desktop
